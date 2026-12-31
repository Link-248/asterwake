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

"""SM86 shared word atomics with a uniform base and a per-thread index."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
import test_dmsh_ampere_imma as matrix
from test_dmsh_ampere_imma import MASK, signed, ampere_inst, AMPERE_CTL

STRIDE = (1, 4, 8, 16)
OPS = ('IAdd', 'UMin', 'UMax', 'CompareExchange', 'CompareExchange',
       'And', 'Or', 'Xor', 'Exchange', 'IAdd', 'SMin', 'SMax')


def atoms(op, *, ra=4, rb=5, rd=6, ur=6, offset=0, stride=1, guard=7, sm=86):
    """Operations 0..8 use unsigned words or bits. 9..11 select signed add/min/max."""
    if sm != 86 or op not in range(12) or not -(1 << 23) <= offset < 1 << 23:
        raise ValueError((sm, op, offset))
    fields = ((guard, 12, 4), (rd, 16, 8), (ra, 24, 8), (rb, 32, 8),
              (offset & 0xffffff, 40, 24), (ur, 64, 6), (op//9, 73, 3),
              (STRIDE.index(stride), 78, 2), (op%9, 87, 4), (1, 91, 1))
    word = AMPERE_CTL | 0x98c
    for v, pos, size in fields:
        if not 0 <= v < 1 << size:
            raise ValueError((pos, v))
        word |= v << pos
    return word


def compute(word):
    # c3 = index, uniform base, operand, initial memory, initial Rd, spare, predicate limit.
    rd, ur = word >> 16 & 255, word >> 64 & 63

    def store(r, offset):
        return ampere_inst(0x388, rd=0, fields=((32, 8, r), (40, 24, offset), (73, 3, 4)))

    ops = [ampere_inst(0xa02, rd=r, fields=((38, 16, 4*i), (54, 5, 3), (72, 4, 15)))
           for i, r in ((0, 4), (2, 5), (3, 7), (4, 6))]
    if ur != 63:
        ops.append(ampere_inst(0xab9, rd=ur, fields=((38, 16, 4), (54, 5, 3), (73, 3, 4))))
    ops.append(store(7, 128))
    if (word >> 12 & 7) == 0:
        ops.append(0x000fda0003f0607000c0060005007a0c.to_bytes(16, 'little'))
    ops += [word.to_bytes(16, 'little'), store(rd, 512),
            ampere_inst(0x984, rd=8, fields=((32, 6, 63), (91, 1, 1), (40, 24, 128), (73, 3, 4))),
            store(8, 516), ampere_inst(0x94d, fields=((87, 3, 7),))]
    return b''.join(ops)


class UniformAtomics(unittest.TestCase):
    def test_words(self):
        recorded = [
            (0x000fea000a800006, 0x000000ffff17798c),
            (0x000fea000a000006, 0x000000ffff17798c),
            (0x000fea0009800006, 0x000000ffff17798c),
            (0x000fea0009000206, 0x000000ffff17798c),
            (0x000fea0008800206, 0x000000ffff17798c),
            (0x000fea0009000006, 0x000000ffff17798c),
            (0x000fea000b000006, 0x000000ffff17798c),
            (0x000fea000c000006, 0x000000ffff17798c),
            (0x000fea000b800006, 0x000000ffff17798c),
        ]
        for upper, lower in [
            (0x000fea000800020c, 0x00000405ffff098c),
            (0x000fea000800020c, 0x00000406ffff098c),
            (0x000fea000800020b, 0x00000403ffff098c),
            (0x000fea0008000006, 0x000000ffff17098c),
            (0x000fea0008000007, 0x000000ffff05098c),
            (0x000fea000800000c, 0x00000000ff07898c),
        ]:
            asm = matrix.translate(compute(upper << 64 | lower), 1, 64)
            self.assertIn('OpAtomicIAdd', asm)
            self.assertIn('OpBranchConditional', asm)
        for op, (upper, lower) in zip((5, 4, 3, 11, 10, 2, 6, 8, 7), recorded, strict=True):
            word = atoms(op, ra=255, rb=255, rd=23)
            self.assertEqual(word, upper << 64 | lower)
            asm = matrix.translate(compute(word), 1, 64)
            self.assertIn('OpAtomic' + OPS[op], asm)

    def test_arithmetic(self):
        for op, opcode in enumerate(OPS):
            execute = program(matrix.translate(compute(atoms(op)), 1, 64))
            cases = [(0, 0), (1, 0), (0, 1), (1, 1), (1, 2), (2, 1),
                     (0x80000000, 0x7fffffff), (0x7fffffff, 0x80000000),
                     (MASK, 1), (MASK, MASK), (0, MASK), (MASK-1, MASK)]
            for old, b in cases + list(matrix.input_rows(2)):
                output, events = execute([24, 104, b, old, 999, 0, 0])
                self.assertEqual(output, [old, expected(op, old, b)])
                self.assertEqual(events, (['IAdd'] if op in (3, 4) else []) + [opcode])
            if op in (3, 4):
                # A competing update between reading the counter and the first CAS.
                for other in (0, 3, 4, MASK):
                    output, events = execute([24, 104, 3, 2, 999, 0, 0], other)
                    self.assertEqual(output, [other, expected(op, other, 3)])
                    self.assertEqual(events, ['IAdd', 'CompareExchange'] * 2)

    def test_address_and_aliases(self):
        for stride in STRIDE:
            for offset in (-0x800000, -20, 0, 12, 0x7ffffc):
                word = atoms(8, stride=stride, offset=offset, rd=4)
                execute = program(matrix.translate(compute(word), 1, 64))
                for a in (0, 4, 0x80000004, MASK-3):
                    base = (128 - a*stride - offset) & MASK
                    self.assertEqual(execute([a, base, 3, 8])[0], [8, 3])
        for opts, want in [
            (dict(rd=5), [10, 13]), (dict(rd=255), [0, 13]),
            (dict(rb=255), [10, 10]), (dict(rb=4), [10, 26]),
            (dict(ur=63, offset=112), [10, 13]), (dict(ur=0), [10, 13]),
            (dict(ur=62), [10, 13]), (dict(ra=255, offset=16), [10, 13]),
            (dict(ra=255, ur=63, offset=128), [10, 13]),
        ]:
            execute = program(matrix.translate(compute(atoms(0, **opts)), 1, 64))
            self.assertEqual(execute([16, 112, 3, 10])[0], want)
        for op in range(12):
            base = atoms(op, ur=0, stride=4, offset=-4)
            reg = (base & ~(1 << 91) & ~0xfff) | 0x38c
            for word, a in ((base, 3), (reg, 33)):
                execute = program(matrix.translate(compute(word), 1, 64))
                self.assertEqual(execute([a, 120, 0x80000000, 5])[0],
                                 [5, expected(op, 5, 0x80000000)])

    def test_predicate(self):
        for op in (9, 3, 4):
            for pred in (0, 8):
                word = atoms(op, guard=pred, ra=255, ur=12, offset=4)
                execute = program(matrix.translate(compute(word), 1, 64))
                for limit in (2, 3, 4):
                    output, events = execute([0, 124, 3, 8, 999, 0, limit])
                    enabled = (3 >= limit) != bool(pred)
                    self.assertEqual(output, [8, expected(op, 8, 3)] if enabled else [999, 8])
                    self.assertEqual(bool(events), enabled)

    def test_refused(self):
        for sm in (70, 72, 73, 75, 80, 89, 90):
            with self.assertRaises(ValueError):
                atoms(0, sm=sm)
        invalid = [(atoms(0) | size << 73) ^ 1 << bit for size in (0, 3) for bit in
                   [70, 71, 72, 76, 77, *range(80, 87), 91, *range(92, 105)]]
        invalid.extend(atoms(0) | size << 73 | op << 87 for size in range(8)
                       for op in range(16) if op >= (9, 3, 0, 1, 0, 0, 0, 0)[size])
        invalid.append(0x000fea000c000406000000ffff0e798c)  # EXCH.64
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            jobs = []
            for i, word in enumerate(invalid):
                path = root / f'case{i}.bin'
                path.write_bytes(compute(word))
                jobs.append(matrix.job(path.stem, path, 1, 64))
            batch = root / 'jobs.json'
            batch.write_text(json.dumps(jobs))
            result = subprocess.run([matrix.XLATE, str(batch), directory], capture_output=True, text=True)
            self.assertEqual((result.stdout + result.stderr).count('ATOMS uniform address form'), len(invalid))
            self.assertFalse(list(root.glob('*.spv')))
        with self.assertRaisesRegex(AssertionError, 'ATOMS with a uniform register'):
            matrix.translate(compute(atoms(0) & ~0xfff | 0x38c), 1, 64)


def expected(op, old, b):
    return ((old + b) & MASK, min(old, b), max(old, b),
            0 if old >= b else old + 1, b if old == 0 or old > b else old - 1,
            old & b, old | b, old ^ b, b, (old + b) & MASK,
            min(old, b, key=signed), max(old, b, key=signed))[op]


def fp32_add(a, b):
    import struct
    x, y = struct.unpack('<ff', struct.pack('<II', a, b))
    try:
        return struct.unpack('<I', struct.pack('<f', x + y))[0]
    except OverflowError:
        return 0xff800000 if x + y < 0 else 0x7f800000


def program(asm, *, storage_word=None, wide=False):
    """Interpret the emitted single-invocation operations, including CAS retries. wide: the counter is 64 bits in two words, initial an int of 64 bits, interfere the
    additions of other invocations, one before each atomic operation; → [low result, high result, the counter]"""
    lines = [s.split() for s in asm.splitlines() if s.strip() and not s.startswith(';')]
    constants = {t[0]: int(t[4]) & MASK for t in lines if 'OpConstant' in t}
    pointers = {t[0]: t[4] for t in lines if 'OpVariable' in t}
    paired_cas = not wide and (storage_word is not None or 'OpFAdd' in asm)
    if storage_word is not None:
        counter = ('StorageBuffer', storage_word)
        target = next(t[1] for t in lines if t[0] == 'OpName' and t[2] == '"cp_s0"')
        pointers[target] = 'StorageBuffer'
    labels = {t[0]: i for i, t in enumerate(lines) if 'OpLabel' in t}
    entry = next(i+1 for i, t in enumerate(lines) if 'OpFunction' in t)
    fences = {t[1] for t in lines if t[0] == 'OpName' and t[2] == '"dmsh_tg_fence"'}
    instructions = {
        'OpBitcast': lambda a: a, 'OpLogicalNot': lambda a: not a,
        'OpLogicalOr': lambda a, b: a or b, 'OpIEqual': lambda a, b: a == b,
        'OpINotEqual': lambda a, b: a != b, 'OpFAdd': fp32_add,
        'OpISub': lambda a, b: a-b, 'OpBitwiseAnd': lambda a, b: a & b,
        'OpIAdd': lambda a, b: a+b, 'OpShiftLeftLogical': lambda a, b: a << b,
        'OpShiftRightLogical': lambda a, b: a >> b, 'OpSelect': lambda c, x, y: x if c else y,
        'OpULessThan': lambda a, b: a < b, 'OpUGreaterThan': lambda a, b: a > b, 'OpUGreaterThanEqual': lambda a, b: a >= b,
    }
    update = {'IAdd': lambda a, b: a+b, 'UMin': min, 'UMax': max,
              'And': lambda a, b: a & b, 'Or': lambda a, b: a | b, 'Xor': lambda a, b: a ^ b,
              'Exchange': lambda a, b: b, 'SMin': lambda a, b: min(signed(a), signed(b)),
              'SMax': lambda a, b: max(signed(a), signed(b))}

    def run(c3, interfere=None, *, initial=None):
        values, mem, events = dict(constants), {}, []
        if storage_word is not None:
            assert initial is not None
            mem[counter] = initial & MASK if wide else initial
            if wide: mem[counter[0], storage_word + 1] = initial >> 32
        collisions = iter(interfere if isinstance(interfere, tuple) else (interfere,))
        pc = entry
        for _ in range(500):
            tokens = lines[pc]
            pc += 1
            if tokens[0] == 'OpReturn':
                if wide:
                    return [mem['Private', 0], mem['Private', 1], mem[counter] | mem[counter[0], storage_word + 1] << 32], events
                if storage_word is not None:
                    return [mem['Private', 0], mem[counter]], events
                dst = 'StorageBuffer' if 'StorageBuffer' in pointers.values() else 'Workgroup'
                return [mem[dst, i] for i in ((0, 1) if dst == 'StorageBuffer' else (128, 129))], events
            if tokens[0] == 'OpBranch':
                pc = labels[tokens[1]]
            elif tokens[0] == 'OpBranchConditional':
                pc = labels[tokens[2] if values[tokens[1]] else tokens[3]]
            elif tokens[0] == 'OpStore':
                mem[values[tokens[1]]] = values[tokens[2]]
            elif tokens[0] not in ('OpLoopMerge', 'OpSelectionMerge'):
                dst, _, op, *args = tokens
                if op == 'OpLabel':
                    continue
                if op == 'OpVariable':
                    values[dst] = dst
                elif op == 'OpFunctionCall':
                    assert args[1] in fences
                elif op == 'OpAccessChain':
                    kind = pointers[args[1]]
                    path = [values[a] for a in args[2:]]
                    values[dst] = kind, path[-1] + (path[1]*4 if kind == 'Uniform' else 0)
                elif op == 'OpLoad':
                    ptr = values[args[1]]
                    values[dst] = c3[ptr[1]] if ptr[0] == 'Uniform' else mem[ptr]
                elif op.startswith('OpAtomic'):
                    name = op[8:]
                    ptr, scope, order, *data = (values[a] for a in args[1:])
                    if wide:
                        assert ptr in (counter, (counter[0], storage_word + 1)) and scope == 1 and order == 0
                        whole = (mem[counter] | mem[counter[0], storage_word + 1] << 32) + (next(collisions, None) or 0)
                        mem[counter], mem[counter[0], storage_word + 1] = whole & MASK, whole >> 32 & MASK
                    elif storage_word is not None:
                        assert ptr == counter and scope == 1 and order == 0
                    else:
                        assert ptr == ('Workgroup', 32) and scope in (1, 2) and order == 0
                    if paired_cas:
                        assert name == 'CompareExchange'
                        if len(events) % 2 == 0:
                            assert data == [0, 0, 0]
                            events.append('Seed')
                            values[dst] = mem[ptr]
                            continue
                    events.append(name)
                    if name == 'CompareExchange':
                        unequal, new, compare = data
                        assert unequal == 0
                        other = next(collisions, None)
                        if other is not None:
                            mem[ptr] = other
                        values[dst] = mem[ptr]
                        if mem[ptr] == compare:
                            mem[ptr] = new
                    else:
                        values[dst] = mem[ptr]
                        mem[ptr] = update[name](mem[ptr], *data) & MASK
                else:
                    values[dst] = instructions[op](*(values[a] for a in args[1:])) & MASK
        raise AssertionError('counter did not converge')
    return run


if __name__ == '__main__':
    unittest.main()
