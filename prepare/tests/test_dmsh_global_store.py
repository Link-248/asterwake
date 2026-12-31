# MIT License
#
# Copyright © 2022, 2023 Collabora, Ltd.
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

"""Packed global stores must merge concurrent updates using the compare-exchange result."""
from functools import lru_cache
from itertools import product
import unittest

from ampere_uniform import input_rows
from test_dmsh_shared_store import MASK, EXIT, ampere_inst, matrix, mov, oracle, maxwell_mov_c, maxwell_pack
from test_dmsh_maxwell_cas import mov as immediate

FORMS = ('maxwell', 'sm86', 'sm86_ur')
MODES = ('direct', 'raw')


def code(form, mode, size, *, offset=0, data=8):
    if (form not in FORMS or mode not in MODES or size not in range(7)
            or not -(1 << 23) <= offset < 1 << 23 or data not in (4, 8, 255)):
        raise ValueError((form, mode, size, offset, data))
    raw = mode == 'raw'
    if form == 'maxwell':
        words = [immediate(4, 128), immediate(5, 9)] if raw else [
            maxwell_mov_c(4, 0, 0x44), maxwell_mov_c(5, 0, 0x45)]
        words.extend(maxwell_mov_c(8+i, 3, 2+i) for i in range(4))
        word = 0xeed8200000070400 | size << 48 | (offset & 0xffffff) << 20 | data
        return maxwell_pack([*words, word, 0xe30000000007000f])
    words = ([ampere_inst(0x802, rd=4+i, fields=((32, 32, v), (72, 4, 15)))
              for i, v in enumerate((128, 9))] if raw else [mov(4, 0), mov(5, 4)])
    words.extend(mov(8+i, 8+4*i) for i in range(4))
    fields = [(32, 8, data), (40, 24, offset), (72, 1, 1), (73, 3, size), (77, 4, 7), (84, 3, 1)]
    if form == 'sm86_ur':
        fields.extend([(64, 6, 63), (90, 1, 1), (91, 1, 1)])
    words.extend([ampere_inst(0x986 if form == 'sm86_ur' else 0x386, rd=0, ra=4, fields=fields), EXIT])
    return b''.join(words)


@lru_cache(None)
def compile_store(form, mode, size, **kwargs):
    from test_dmsh_shared_store import store_job
    import json, subprocess, tempfile
    from pathlib import Path
    with tempfile.TemporaryDirectory() as d:
        path = Path(d)/'s.bin'
        path.write_bytes(code(form, mode, size, **kwargs))
        jobs = path.with_suffix('.json')
        jobs.write_text(json.dumps([store_job(form, 's', path)]))
        subprocess.run([matrix.XLATE, str(jobs), d], check=True, capture_output=True)
        spv = path.with_suffix('.spv')
        subprocess.run([matrix.VAL, '--target-env', 'vulkan1.1', str(spv)], check=True)
        return subprocess.check_output([matrix.DIS, '--raw-id', str(spv)], text=True)


def program(asm):
    """Execute the generated main and helper against a single synthetic target word."""
    lines = [s.split() for s in asm.splitlines() if s.strip() and not s.startswith(';')]
    names = {t[1]: t[2].strip('"') for t in lines if t[0] == 'OpName'}
    values = {t[0]: int(t[4]) & MASK for t in lines if 'OpConstant' in t}
    values.update({t[0]: 0 for t in lines if 'OpConstantFalse' in t or 'OpConstantNull' in t})
    private = {t[0]: 0 for t in lines if 'OpVariable' in t and 'Private' in t and len(t) == 6}
    inputs = [t[1] for t in lines if t[0] == 'OpDecorate' and t[-1] == 'LocalInvocationIndex']
    labels = {t[0]: i for i, t in enumerate(lines) if 'OpLabel' in t or 'OpFunction' in t}
    entry = next(i+1 for i, t in enumerate(lines) if 'OpFunction' in t)
    raw = 'OpConvertUToPtr' in asm
    calc = {
        'OpIAdd': lambda a, b: a+b, 'OpISub': lambda a, b: a-b, 'OpIMul': lambda a, b: a*b,
        'OpBitwiseAnd': lambda a, b: a & b, 'OpBitwiseOr': lambda a, b: a | b,
        'OpShiftLeftLogical': lambda a, b: a << b, 'OpShiftRightLogical': lambda a, b: a >> b,
        'OpULessThan': lambda a, b: a < b, 'OpULessThanEqual': lambda a, b: a <= b,
        'OpIEqual': lambda a, b: a == b, 'OpINotEqual': lambda a, b: a != b,
        'OpLogicalAnd': lambda a, b: a and b, 'OpLogicalOr': lambda a, b: a or b,
        'OpLogicalNot': lambda a: not a, 'OpSelect': lambda p, a, b: a if p else b,
        'OpBitFieldInsert': lambda a, b, i, n: a ^ ((a ^ (b << i)) & (((1 << n)-1) << i)),
    }

    def run(base, data, addr, initial, collisions=(), *, lane=0):
        target = ('physical', (addr & ~3) + (11 << 32) - 4) if raw else ('cp_s0', addr >> 2)
        memory = {target: initial, ('cp_c0', 68): base, ('cp_c3', 0): base, ('cp_c3', 2): data, **private}
        if raw:
            # One 2 MiB range starting at 9:0, a matching hint, and a delta with low-word carry.
            for i, x in enumerate([0, 9, 1 << 21, 9, MASK-3, 1]):
                memory['cp_s0', 8+i] = x
            memory['cp_s0', (9 << 11) % 8192 * 8 + 6] = (9 << 24) | 1
            memory['cp_s0', 0] = memory['cp_s0', 1] = 0
            memory['cp_s0', 2] = memory['cp_s0', 3] = 0
            memory['cp_s1', 0] = 0
        v = {**values, **{x: x for x in private}}
        for name in inputs:
            v[name] = name
            memory[name] = lane
        events, interfere = [], iter(collisions)
        pc, caller = entry, None
        for step in range(1, 2000):
            t = lines[pc]
            pc += 1
            if t[0] == 'OpReturn':
                if caller is None:
                    if raw:
                        assert memory['cp_s1', 0] == 2
                    return memory[target], events, step
                pc, caller = caller, None
            elif t[0] == 'OpBranch':
                pc = labels[t[1]]
            elif t[0] == 'OpBranchConditional':
                pc = labels[t[2] if v[t[1]] else t[3]]
            elif t[0] == 'OpStore':
                memory[v[t[1]]] = v[t[2]]
            elif t[0] not in ('OpSelectionMerge', 'OpLoopMerge'):
                dst, _, op, *a = t
                if op == 'OpLabel':
                    continue
                if op == 'OpVariable':
                    v[dst] = dst
                elif op == 'OpFunctionCall':
                    assert caller is None
                    caller, pc = pc, labels[a[1]]+1
                    args = iter(v[x] for x in a[2:])
                elif op == 'OpFunctionParameter':
                    v[dst] = next(args)
                elif op == 'OpAccessChain':
                    v[dst] = names[a[1]], (4*v[a[-2]] if len(a) == 5 else 0) + v[a[-1]]
                elif op == 'OpLoad':
                    p = v[a[1]]
                    if p == target:
                        events.append('plain')
                    v[dst] = memory[p]
                elif op == 'OpBitcast':
                    v[dst] = v[a[1]]
                elif op == 'OpCompositeConstruct':
                    v[dst] = v[a[1]] | v[a[2]] << 32
                elif op == 'OpConvertUToPtr':
                    v[dst] = 'physical', v[a[1]]
                elif op.startswith('OpAtomic'):
                    p, scope, order, *rest = (v[x] for x in a[1:])
                    assert scope == 1 and order == 0
                    if op == 'OpAtomicOr':
                        assert p == ('cp_s1', 0) and rest == [2]
                        v[dst] = memory[p]
                        memory[p] |= rest[0]
                    elif op == 'OpAtomicIAdd':
                        assert p == target and rest == [0]
                        v[dst] = memory[p]
                        events.append('seed')
                    else:
                        assert op == 'OpAtomicCompareExchange' and p == target and rest[0] == 0
                        _, new, expected = rest
                        memory[p] = next(interfere, memory[p])
                        v[dst] = memory[p]
                        events.append(expected)
                        if memory[p] == expected:
                            memory[p] = new
                else:
                    v[dst] = calc[op](*(v[x] for x in a[1:])) & MASK
        raise AssertionError('global store failed to converge')
    return run


class GlobalStore(unittest.TestCase):
    def test_seed(self):
        for form, mode, size in product(FORMS, MODES, range(4)):
            with self.subTest(form=form, mode=mode, size=size):
                run = program(compile_store(form, mode, size))
                self.assertEqual(run(128, 0x1234, 128 if mode == 'raw' else 0, 0)[1], ['seed', 0])

    def test_retry(self):
        for form, mode, size in product(FORMS, MODES, range(4)):
            with self.subTest(form=form, mode=mode, size=size):
                run = program(compile_store(form, mode, size))
                other = (0x99665544, 0x77335544, 0xaa335544)
                addr = 128 if mode == 'raw' else 0
                word, events, _ = run(128, 0x1234, addr, 0x55665544, other)
                self.assertEqual(word, oracle(other[-1], addr, size, 0x1234))
                self.assertEqual(events[1:], [0x55665544, *other])

    def test_fields(self):
        for form, mode, size in product(FORMS, MODES, range(4)):
            width = 1 + size // 2
            for i in range(0, 4, width):
                run = program(compile_store(form, mode, size, offset=i))
                addr = 128+i if mode == 'raw' else 12+i
                neighbor = (addr % 4) ^ 2
                for j, (old, data) in enumerate(input_rows(2)):
                    other = old ^ (1 << (8*neighbor + j % 8))
                    word, events, _ = run(140, data, addr, old, (other,))
                    self.assertEqual((word, events), (oracle(other, addr, size, data), ['seed', old, other]))

    def test_aliases(self):
        for form, mode, size, reg in product(FORMS, MODES, range(4), (4, 255)):
            run = program(compile_store(form, mode, size, offset=-6, data=reg))
            addr = 122 if mode == 'raw' else 56
            data = 0 if reg == 255 else (128 if mode == 'raw' else 190)
            word, events, _ = run(190, 42, addr, MASK, (0, 7))
            self.assertEqual((word, events), (oracle(7, addr, size, data), ['seed', MASK, 0, 7]))

    def test_neighbors(self):
        for form, mode, size in product(FORMS, MODES, (4, 5, 6)):
            asm = compile_store(form, mode, size)
            self.assertNotIn('OpAtomicIAdd', asm)
            self.assertNotIn('OpAtomicCompareExchange', asm)
        for bad in (('sm70', 'raw', 0), ('sm86', 'local', 1), ('maxwell', 'raw', 7)):
            self.assertRaises(ValueError, code, *bad)
        self.assertRaises(ValueError, code, 'sm86_ur', 'direct', 0, offset=1 << 23)


if __name__ == '__main__':
    unittest.main()
