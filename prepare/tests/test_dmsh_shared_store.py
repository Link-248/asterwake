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

"""Packed shared stores must preserve competing writes to neighboring fields."""
from functools import lru_cache
from itertools import product
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

from ampere_uniform import input_rows
from test_dmsh_ampere_atoms_cas import EXIT, STRIDE, ampere_inst, matrix, mov
from test_dmsh_indexed_interp import maxwell_mov_c, maxwell_pack

FORMS = ('maxwell', 'sm86', 'sm86_ur')
MASK = (1 << 32) - 1


def packed(form, size, *, ra=4, data=5, offset=0, stride=1, ur=63):
    """Compute, PT, normal shared access. The SM86 register-only form is a legacy control."""
    if (form not in FORMS or size not in range(7) or not -(1 << 23) <= offset < 1 << 23 or
            ra not in (4, 255) or data not in (4, 5, 255) or ur not in range(64) or
            (form != 'sm86_ur' and ur != 63) or (form == 'maxwell' and stride != 1)):
        raise ValueError((form, size, ra, data, offset, stride, ur))
    if form == 'maxwell':
        word = (0xef58000000070000 | data | ra << 8 | (offset & 0xffffff) << 20 | size << 48)
        return maxwell_pack([maxwell_mov_c(4, 3, 0), maxwell_mov_c(5, 3, 1), word, 0xe30000000007000f])
    ops = [mov(4, 0), mov(5, 4)]
    fields = [(32, 8, data), (40, 24, offset), (73, 3, size), (78, 2, STRIDE.index(stride))]
    if form == 'sm86_ur':
        fields.extend([(64, 6, ur), (91, 1, 1)])
        if ur != 63:
            ops.append(ampere_inst(0xab9, rd=ur, fields=((38, 16, 8), (54, 5, 3), (73, 3, 4))))
    ops.extend([ampere_inst(0x988 if form == 'sm86_ur' else 0x388, rd=0, ra=ra, fields=fields), EXIT])
    return b''.join(ops)


def store_job(form, key, path):
    job = matrix.job(key, path, 32, 32)
    if form == 'maxwell':
        del job['arch'], job['nvn2_cs']
    return job


@lru_cache(None)
def compile_store(form, size, **kwargs):
    with tempfile.TemporaryDirectory() as d:
        path = Path(d)/'s.bin'
        path.write_bytes(packed(form, size, **kwargs))
        jobs = path.with_suffix('.json')
        jobs.write_text(json.dumps([store_job(form, 's', path)]))
        subprocess.run([matrix.XLATE, str(jobs), d], check=True, capture_output=True)
        spv = path.with_suffix('.spv')
        subprocess.run([matrix.VAL, '--target-env', 'vulkan1.1', str(spv)], check=True)
        return subprocess.check_output([matrix.DIS, '--raw-id', str(spv)], text=True)


def program(asm):
    """Run the emitted caller and helper. Interfere immediately before specified exchanges."""
    lines = [s.split() for s in asm.splitlines() if s.strip() and not s.startswith(';')]
    values = {t[0]: int(t[4]) & MASK for t in lines if 'OpConstant' in t}
    pointers = {t[0]: t[4] for t in lines if 'OpVariable' in t}
    labels = {t[0]: i for i, t in enumerate(lines) if 'OpLabel' in t or 'OpFunction' in t}
    entry = next(i+1 for i, t in enumerate(lines) if 'OpFunction' in t)
    calc = {'OpBitcast': lambda a: a, 'OpINotEqual': lambda a, b: a != b,
            'OpIAdd': lambda a, b: a+b, 'OpBitwiseAnd': lambda a, b: a & b,
            'OpShiftLeftLogical': lambda a, b: a << b, 'OpShiftRightLogical': lambda a, b: a >> b,
            'OpBitFieldInsert': lambda a, b, i, n: a ^ ((a ^ (b << i)) & (((1 << n)-1) << i))}

    def run(c3, index, initial, collisions=()):
        word = ('Workgroup', index)
        v, memory, events = dict(values), {word: initial}, []
        interfere = iter(collisions)
        pc, caller = entry, None
        for _ in range(500):
            t = lines[pc]
            pc += 1
            if t[0] == 'OpReturn':
                if caller is None:
                    return memory[word], events
                pc, caller = caller, None
            elif t[0] == 'OpBranch':
                pc = labels[t[1]]
            elif t[0] == 'OpBranchConditional':
                pc = labels[t[2] if v[t[1]] else t[3]]
            elif t[0] == 'OpStore':
                memory[v[t[1]]] = v[t[2]]
            elif t[0] not in ('OpLoopMerge', 'OpSelectionMerge'):
                dst, _, op, *a = t
                if op == 'OpLabel':
                    continue
                if op == 'OpVariable':
                    v[dst] = dst
                elif op == 'OpFunctionCall':
                    assert caller is None and len(a) == 4
                    caller, pc = pc, labels[a[1]] + 1
                    args = iter([v[a[2]], v[a[3]]])
                elif op == 'OpFunctionParameter':
                    v[dst] = next(args)
                elif op == 'OpAccessChain':
                    v[dst] = pointers[a[1]], v[a[-1]]
                elif op == 'OpLoad':
                    ptr = v[a[1]]
                    if ptr == word:
                        events.append('Load')
                    v[dst] = c3[ptr[1]] if ptr[0] == 'Uniform' else memory[ptr]
                elif op.startswith('OpAtomic'):
                    ptr, scope, ordering, *args_data = (v[x] for x in a[1:])
                    assert ptr == word and scope == 1 and ordering == 0
                    if op == 'OpAtomicIAdd':
                        assert args_data == [0]
                        events.append('Seed')
                        v[dst] = memory[word]
                    else:
                        assert op == 'OpAtomicCompareExchange'
                        unequal, new, expected = args_data
                        assert unequal == 0
                        memory[word] = next(interfere, memory[word])
                        v[dst] = memory[word]
                        events.append(expected)
                        if memory[word] == expected:
                            memory[word] = new
                else:
                    v[dst] = calc[op](*(v[x] for x in a[1:])) & MASK
        raise AssertionError('shared store failed to converge')
    return run


def oracle(word, address, size, data):
    raw = bytearray(word.to_bytes(4, 'little'))
    start, n = address % 4, 1 + size // 2
    assert start % n == 0
    raw[start:start+n] = data.to_bytes(4, 'little')[:n]
    return int.from_bytes(raw, 'little')


class SharedStore(unittest.TestCase):
    def test_seed(self):
        for form, size in product(FORMS, range(4)):
            with self.subTest(form=form, size=size):
                asm = compile_store(form, size)
                self.assertIn(f'"dmsh_shared_store{8 + 8*(size//2)}_0"', asm)
                run = program(asm)
                self.assertEqual(run([128, 0x4201], 32, 0)[1], ['Seed', 0])

    def test_retry(self):
        for form, size in product(FORMS, range(4)):
            with self.subTest(form=form, size=size):
                run = program(compile_store(form, size))
                initial, other = 0x12345678, (0x99345678, 0x88995678)
                result, events = run([128, 0xabcdef01], 32, initial, other)
                self.assertEqual(result, oracle(other[-1], 128, size, 0xabcdef01))
                self.assertEqual(events[1:], [initial, *other])

    def test_packed_fields(self):
        for form, size in product(FORMS, range(4)):
            run = program(compile_store(form, size))
            for i, (old, value) in enumerate(input_rows(2)):
                addr = 124 + (i % 4 if size < 2 else 2*(i % 2))
                neighbor = (addr % 4) ^ 2
                other = old ^ (1 << (8*neighbor + i % 8))
                actual = run([addr, value], 31, old, (other,))
                self.assertEqual(actual, (oracle(other, addr, size, value), ['Seed', old, other]))

    def test_aliases(self):
        for form, size, reg in product(FORMS, range(4), (4, 255)):
            run = program(compile_store(form, size, offset=-6, data=reg))
            data = 128 if reg == 4 else 0
            self.assertEqual(run([128, 17], 30, 7, (8,)), (oracle(8, 122, size, data), ['Seed', 7, 8]))
            run = program(compile_store(form, size, ra=255, offset=1022))
            self.assertEqual(run([0, 17], 255, 7), (oracle(7, 1022, size, 17), ['Seed', 7]))

    def test_uniform(self):
        for stride, size in product(STRIDE, range(4)):
            run = program(compile_store('sm86_ur', size, ur=6, offset=-2, stride=stride))
            addr = 4*stride + 62
            self.assertEqual(run([4, MASK, 64], addr//4, 2, (3,)),
                             (oracle(3, addr, size, MASK), ['Seed', 2, 3]))

    def test_other_widths(self):
        for form, size in product(FORMS, (4, 5, 6)):
            asm = compile_store(form, size, data=4)
            self.assertNotIn('dmsh_shared_store', asm)
            self.assertNotIn('OpAtomic', asm)

    def test_encoder_limits(self):
        for form, size, flags in [('sm70', 0, {}), ('maxwell', 1, dict(stride=4)),
                                  ('sm86', 2, dict(ur=4)), ('sm86_ur', 7, {}),
                                  ('sm86_ur', 3, dict(offset=1 << 23))]:
            self.assertRaises(ValueError, packed, form, size, **flags)


if __name__ == '__main__':
    unittest.main()
