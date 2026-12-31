# MIT License
#
# Copyright © 2022 Collabora, Ltd.
#
# Permission is hereby granted, free of charge, to any person obtaining a
# copy of this software and associated documentation files (the "Software"),
# to deal in the Software without restriction, including without limitation
# the rights to use, copy, modify, merge, publish, distribute, sublicense,
# and/or sell copies of the Software, and to permit persons to whom the
# Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
# FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.
# SPDX-License-Identifier: MIT

"""Dense integer matrix multiplication on complete SM86 warps."""
from itertools import product, islice
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from ampere_uniform import input_rows
from test_dmsh_indexed_interp import ampere_inst, AMPERE_CTL, XLATE, DIS, VAL
import test_dmsh_indexed_interp as interp
from test_dmsh_ampere_bindless import pixel_header

# (m, k, width), n is always eight.
SIZES = {(8, 16, 8): 0, (8, 32, 4): 2, (16, 16, 8): 4,
         (16, 32, 8): 5, (16, 32, 4): 5, (16, 64, 4): 6}
MASK = 0xffffffff


def imma(shape, sa, sb, sat, regs=(0, 4, 8, 12), *, sm=86):
    if sm != 86 or shape not in SIZES:
        raise ValueError((sm, shape))
    d, a, b, c = regs
    size = SIZES[shape]
    return (AMPERE_CTL | 0x7237 | d << 16 | a << 24 | b << 32 | c << 64 |
            1 << 74 | (size & 1) << 75 | sa << 76 | sb << 78 | sat << 82 |
            (3 if shape[2] == 4 else 0) << 83 | (size >> 1) << 85)


def layout(shape, regs):
    m, k, width = shape
    d, a, b, c = regs
    registers = sorted({base+i for base, elements in ((a, m*k*width//1024),
                       (b, k*width//128), (c, m//4)) if base != 255 for i in range(elements)})
    return registers, list(range(d, d+m//4))


def compute(shape, regs, word, lanes):
    # Each invocation reads a distinct column of a register-major bank.
    reads, writes = layout(shape, regs)
    ops = [ampere_inst(0x919, rd=202, ra=0, fields=((72, 8, 33),)),  # TID.X
           ampere_inst(0x824, rd=203, ra=202, fields=((32, 32, 4), (64, 8, 255), (81, 3, 7)))]
    for i, r in enumerate(reads):
        ops.append(ampere_inst(0xb82, rd=r, ra=203, fields=(
            (38, 16, 4*lanes*i), (54, 5, 3), (73, 3, 4))))
    ops.append(word.to_bytes(16, 'little'))
    for i, r in enumerate(writes):
        ops.append(ampere_inst(0x388, rd=0, ra=203, fields=(
            (32, 8, r), (40, 24, 4*lanes*i), (73, 3, 4))))
    ops.append(ampere_inst(0x94d, fields=((87, 3, 7),)))
    return b''.join(ops)


def job(key, path, lanes, subgroup):
    return dict(key=key, stage='cs', arch='sm86', code=str(path), tex={}, img={}, attr={}, fout={},
                local=[lanes, 1, 1], shared=1024, ssbo_align=64, subgroup_size=subgroup,
                softfloat64=True, nvn2_cs=[0, 0, 0, 0x40, 0], debug=False)


def translate(code, lanes, subgroup):
    with tempfile.TemporaryDirectory() as d:
        path = Path(d)/'k.bin'
        path.write_bytes(code)
        jobs = Path(d)/'jobs.json'
        jobs.write_text(json.dumps([job('k', path, lanes, subgroup)]))
        r = subprocess.run([XLATE, str(jobs), d], capture_output=True, text=True)
        spv = path.with_suffix('.spv')
        if r.returncode or not spv.exists():
            raise AssertionError(r.stdout + r.stderr)
        subprocess.run([VAL, '--target-env', 'vulkan1.1', str(spv)], check=True)
        return subprocess.check_output([DIS, '--raw-id', str(spv)], text=True)


def signed(x, bits=32):
    return x - (1 << bits) if x >= 1 << (bits-1) else x


def expected(shape, signs, regs, lanes, data):
    """Scatter register packets into dense A, B and C, then calculate D = AB+C."""
    m, k, width = shape
    sa, sb, sat = signs
    _, ra, rb, rc = regs
    inputs, outputs = layout(shape, regs)
    bank = {r: data[i*lanes:(i+1)*lanes] for i, r in enumerate(inputs)}
    result = [None] * (lanes * len(outputs))

    def unpack(base, lane, words, is_signed):
        raw = sum(bank[base+i][lane] << (32*i) for i in range(words)) if base != 255 else 0
        for i in range(0, words*32, width):
            v = raw >> i & ((1 << width)-1)
            yield signed(v, width) if is_signed else v

    for warp in range(0, lanes, 32):
        a = [[None]*k for _ in range(m)]
        b = [[None]*k for _ in range(8)]
        packet = 32//width
        for lane in range(32):
            g, t = divmod(lane, 4)
            for i, v in enumerate(unpack(ra, warp+lane, m*k*width//1024, sa)):
                row = g + (8 if m == 16 and i//packet in (1, 3) else 0)
                a[row][t*packet + i%packet + (4*packet if i >= 2*packet else 0)] = v
            for i, v in enumerate(unpack(rb, warp+lane, k*width//128, sb)):
                b[g][t*packet + i%packet + (4*packet if i >= packet else 0)] = v
        for row, col in product(range(m), range(8)):
            lane = warp + 4*(row % 8) + col//2
            word = (row//8)*2 + col%2
            c = 0 if rc == 255 else signed(bank[rc+word][lane])
            total = c + sum(x*y for x, y in zip(a[row], b[col]))
            if sat:
                total = max(-(1 << 31), min((1 << 31)-1, total))
            result[word*lanes+lane] = total & MASK
    return result


def inputs(shape, regs, lanes, seed=86):
    """Use different data in each lane, then exercise both overflow boundaries."""
    reads, _ = layout(shape, regs)
    _, ra, rb, rc = regs
    rows = list(islice(input_rows(len(reads), seed=seed), lanes))
    yield [v for column in zip(*rows) for v in column]
    if ra == 4 and rb == 8 and rc == 12:
        for a, b in ((0x11111111, 0x11111111), (MASK, 0x11111111), (0x11111111, MASK)):
            yield [a if r < 8 else b if r < 12 else (0x7fffffff, 0x80000000)[i%2]
                   for r in reads for i in range(lanes)]


def evaluate(asm, lanes, subgroup, data):
    """Evaluate the straight-line compute fixture in lockstep through shared stores."""
    values, stores, pointers, builtins = {}, {}, {}, {}
    ids = list(range(lanes))
    for line in asm.splitlines():
        tok = line.split()
        if not tok or tok[0] == ';':
            continue
        if tok[0] == 'OpDecorate' and tok[2] == 'BuiltIn':
            builtins[tok[1]] = tok[3]
        if tok[0] == 'OpStore':
            dest, src = tok[1:]
            if dest in pointers:
                for index, value in zip(pointers[dest], values[src]):
                    assert index not in stores
                    stores[index] = value
            else:
                values[dest] = values[src]
            continue
        if not tok[0].startswith('%'):
            assert tok[0] not in ('OpBranch', 'OpBranchConditional')
            continue
        dst, _, op, *rest = tok
        if op.startswith('OpType') or op in ('OpFunction', 'OpLabel'):
            continue
        args = rest[1:]
        if op == 'OpConstant':
            values[dst] = [int(args[0]) & MASK] * lanes
        elif op == 'OpVariable':
            if builtins.get(dst) == 'SubgroupLocalInvocationId':
                values[dst] = [i % subgroup for i in ids]
        elif op == 'OpAccessChain':
            base, *indices = args
            if builtins.get(base) == 'LocalInvocationId':
                assert values[indices[0]] == [0]*lanes
                values[dst] = ids
            elif len(indices) == 3:
                s, block, word = map(values.get, indices)
                assert s == [0]*lanes
                values[dst] = [data[4*i+j] for i, j in zip(block, word)]
            else:
                assert len(indices) == 1 or (len(indices) == 2 and values[indices[0]] == [0]*lanes)
                pointers[dst] = values[indices[-1]]
        elif op in ('OpLoad', 'OpBitcast'):
            values[dst] = values[args[0]]
        elif op == 'OpGroupNonUniformShuffle':
            scope, src, index = map(values.get, args)
            assert scope == [3]*lanes
            assert all(j < subgroup and i%subgroup//32 == j//32 for i, j in enumerate(index))
            values[dst] = [src[i//subgroup*subgroup+j] for i, j in enumerate(index)]
        elif op == 'OpBitCount':
            values[dst] = [bin(v & MASK).count('1') for v in values[args[0]]]
        elif op == 'OpSelect':
            values[dst] = [x if cond else y for cond, x, y in zip(*map(values.get, args))]
        elif op in ('OpBitFieldSExtract', 'OpBitFieldUExtract'):
            src, offsets, bits = map(values.get, args)
            assert all(off+b <= 32 for off, b in zip(offsets, bits))
            out = [(v >> o) & ((1 << b)-1) for v, o, b in zip(src, offsets, bits)]
            values[dst] = [signed(v, b) & MASK for v, b in zip(out, bits)] if op == 'OpBitFieldSExtract' else out
        else:
            fn = {'OpIAdd': int.__add__, 'OpIMul': int.__mul__, 'OpShiftLeftLogical': int.__lshift__,
                  'OpShiftRightLogical': int.__rshift__, 'OpBitwiseAnd': int.__and__, 'OpBitwiseOr': int.__or__,
                  'OpBitwiseXor': int.__xor__, 'OpSLessThan': lambda a, b: int(signed(a) < signed(b))}[op]
            lhs, rhs = map(values.get, args)
            if op.startswith('OpShift'):
                assert max(rhs) < 32
            values[dst] = [fn(a, b) & MASK for a, b in zip(lhs, rhs)]
    return [stores[i] for i in range(len(stores))]


@unittest.skipUnless(XLATE and VAL and DIS, 'requires shader tools')
class IntegerMatrix(unittest.TestCase):
    def test_words(self):
        for shape, regs, signs, (hi, lo) in (
            ((8, 16, 8), (10, 11, 30, 30), (1, 0, 0), (0x000000000000141e, 0x0000001e0b0a7237)),
            ((8, 32, 4), (10, 11, 30, 30), (1, 1, 0), (0x000000000038541e, 0x0000001e0b0a7237)),
            ((16, 16, 8), (8, 26, 20, 8), (0, 0, 0), (0x0000000000400408, 0x000000141a087237)),
            ((16, 32, 8), (4, 68, 72, 4), (1, 1, 1), (0x0000000000445c04, 0x0000004844047237)),
            ((16, 32, 4), (36, 58, 58, 4), (1, 1, 0), (0x0000000000585c04, 0x0000003a3a247237)),
            ((16, 64, 4), (12, 12, 2, 28), (1, 1, 0), (0x000000000078541c, 0x000000020c0c7237))):
            word = imma(shape, *signs, regs)
            self.assertEqual(word, AMPERE_CTL | hi << 64 | lo)
            asm = translate(compute(shape, regs, word, 64), 64, 64)
            self.assertIn('OpGroupNonUniformShuffle', asm)
            self.check(asm, shape, signs, regs, 64, 64)

    def check(self, asm, shape, signs, regs, lanes, subgroup):
        self.assertNotIn('OpTypeFloat 64', asm)
        self.assertNotIn('OpTypeInt 64', asm)
        for data in inputs(shape, regs, lanes):
            got = evaluate(asm, lanes, subgroup, data)
            self.assertEqual(got, expected(shape, signs, regs, lanes, data))

    def test_dense(self):
        regs = (12, 4, 8, 12)
        for shape, sa, sb, sat, subgroup in product(SIZES, (0, 1), (0, 1), (0, 1), (32, 64)):
            signs = (sa, sb, sat)
            with self.subTest(shape=shape, signs=signs, subgroup=subgroup):
                word = imma(shape, *signs, regs)
                asm = translate(compute(shape, regs, word, 64), 64, subgroup)
                self.check(asm, shape, signs, regs, 64, subgroup)

    def test_two_row_products(self):
        shape, regs = (16, 64, 4), (12, 4, 8, 12)
        for sa, sb, sat in product((0, 1), repeat=3):
            signs = (sa, sb, sat)
            word = imma(shape, *signs, regs)
            asm = translate(compute(shape, regs, word, 64), 64, 64)
            # One multiplication for addressing and two per K, sharing both rows.
            self.assertEqual(asm.count('OpIMul '), 129)
            self.assertEqual(asm.count('OpGroupNonUniformShuffle '), 32)
            # The low dot may be negative without borrowing from the high dot.
            # A saturated result must clamp each row only after adding its own C.
            for lo, hi, b in ((8, 7, 7), (7, 8, 8), (15, 15, 15), (0, 8, 15)):
                data = [v * 0x11111111 for v in (lo, hi, lo, hi, b, b) for _ in range(64)]
                data += [0, 0x7fffffff, 0x80000000, MASK] * 64
                self.assertEqual(evaluate(asm, 64, 64, data), expected(shape, signs, regs, 64, data))

    def test_independent_warps(self):
        shape, regs, signs = (16, 32, 4), (0, 4, 8, 12), (1, 1, 1)
        word = imma(shape, *signs, regs)
        asm = translate(compute(shape, regs, word, 64), 64, 64)
        # Dropping the subgroup's high lane bits must be observable.
        broken = asm.replace(' -32\n', ' 0\n')
        self.assertNotEqual(broken, asm)
        with self.assertRaises(AssertionError):
            evaluate(broken, 64, 64, next(inputs(shape, regs, 64)))

    def test_alias(self):
        shape, signs = (16, 32, 8), (1, 0, 1)
        for regs in ((4, 4, 8, 12), (8, 4, 8, 12), (4, 4, 4, 4), (4, 4, 8, 255),
                     (0, 255, 8, 12), (0, 4, 255, 12), (248, 248, 252, 248)):
            with self.subTest(regs=regs):
                word = imma(shape, *signs, regs)
                asm = translate(compute(shape, regs, word, 32), 32, 64)
                self.check(asm, shape, signs, regs, 32, 64)

    def test_invalid(self):
        shape, regs = (16, 32, 8), (0, 4, 8, 12)
        word = imma(shape, 1, 1, 1, regs)
        with self.assertRaises(ValueError):
            imma(shape, 1, 0, 0, sm=75)
        for bit in (12, 40, 63, 72, 73, 74, 77, 79, 80, 81, 83, 84, 85, 86, 87, 91, 104):
            with self.subTest(bit=bit), self.assertRaisesRegex(AssertionError, 'IMMA shape or controls'):
                translate(compute(shape, regs, word ^ 1 << bit, 64), 64, 64)
        dead = translate(compute(shape, regs, word ^ 1 << 15, 64), 64, 64)
        self.assertNotIn('OpGroupNonUniformShuffle ', dead)
        pixel = pixel_header() + word.to_bytes(16, 'little') + ampere_inst(0x94d, fields=((87, 3, 7),))
        with self.assertRaisesRegex(AssertionError, 'complete compute warps'):
            interp.IndexedFragmentInterpolation.translate(self, pixel, 'sm86')
        for size in (0, 2, 4, 6):
            width = 4 if size in (0, 4) else 8
            invalid = (word & ~((1 << 75) | (15 << 83))) | (size >> 1) << 85 | (3 if width == 4 else 0) << 83
            with self.subTest(size=size), self.assertRaisesRegex(AssertionError, 'IMMA shape or controls'):
                translate(compute(shape, regs, invalid, 64), 64, 64)
        for op in (0x0000000000605504000008302c047237, word | 1 << 75 | 3 << 85):
            with self.assertRaisesRegex(AssertionError, 'IMMA shape or controls'):
                translate(compute(shape, regs, AMPERE_CTL | op, 64), 64, 64)
        for bit in (16, 24, 32, 64):
            with self.subTest(bit=bit), self.assertRaisesRegex(AssertionError, 'IMMA register group'):
                translate(compute(shape, regs, word ^ 1 << bit, 64), 64, 64)
        for fields in ((252, 4, 8, 12), (255, 4, 8, 12), (0, 252, 8, 12), (0, 4, 254, 12), (0, 4, 8, 252)):
            invalid = imma(shape, 0, 1, 0, fields)
            with self.subTest(fields=fields), self.assertRaisesRegex(AssertionError, 'IMMA register group'):
                translate(compute(shape, regs, invalid, 64), 64, 64)
        for lanes, subgroup in ((16, 32), (48, 64), (32, 16)):
            with self.subTest(lanes=lanes, subgroup=subgroup), self.assertRaisesRegex(AssertionError, 'complete compute warps'):
                translate(compute(shape, regs, word, lanes), lanes, subgroup)


if __name__ == '__main__':
    unittest.main()
