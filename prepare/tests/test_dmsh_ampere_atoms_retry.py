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

"""SM86 register-addressed unsigned INC/DEC, including contended counters."""
from itertools import product
import unittest
from test_dmsh_ampere_atoms import MASK, STRIDE, atoms, compute, matrix, program
from test_dmsh_ampere_atoms_cas import isolated


def counter(op, **kwargs):
    if op not in (3, 4):
        raise ValueError(op)
    return (atoms(op, ur=0, **kwargs) & ~(1 << 91) & ~0xfff) | 0x38c


def operation(op, *, deferred=False, **kwargs):
    code = compute(counter(op, **kwargs))
    if deferred:
        # Set barrier zero on the atomic and wait for it before reading the result.
        word = int.from_bytes(code[-80:-64], 'little') & ~(7 << 110)
        wait = int.from_bytes(code[-64:-48], 'little') | 1 << 116
        code = code[:-80] + word.to_bytes(16, 'little') + wait.to_bytes(16, 'little') + code[-48:]
    return program(matrix.translate(code, 1, 32))


def limit_step(op, current, limit):
    if op == 3:
        return current + 1 if current < limit else 0
    return current - 1 if 1 <= current <= limit else limit


class CounterRetry(unittest.TestCase):
    def test_atomic_only(self):
        for op, rd in product((3, 4), (6, 255)):
            with self.subTest(op=op, rd=rd):
                asm = matrix.translate(isolated(counter(op, rd=rd)), 32, 32)
                lines = [x.split() for x in asm.splitlines() if x.strip()]
                ptr = next(t[0] for t in lines if 'OpVariable' in t and t[-1] == 'Workgroup')
                addresses = {t[0] for t in lines if 'OpAccessChain' in t and t[4] == ptr}
                uses = [t for t in lines if addresses.intersection(t[1:])]
                self.assertEqual([t[2] for t in uses], ['OpAtomicIAdd', 'OpAtomicCompareExchange'])
                self.assertEqual(asm.count('OpLoopMerge'), 1)
                self.assertEqual('OpAtomicIAdd' in asm.split('OpLoopMerge')[1], rd == 255)
                self.assertNotIn('OpControlBarrier', asm)

    def test_retries(self):
        # Each injection happens immediately before a CAS. Some schedules revisit an earlier value.
        schedules = [(), (0,), (3,), (MASK,), (0, 1), (0, 4, 0), (1, 2, 1, MASK, 0)]
        for op, rd, deferred in product((3, 4), (4, 5, 6, 255), (False, True)):
            run = operation(op, rd=rd, deferred=deferred)
            for limit, schedule in product((0, 3, 0x80000000, MASK), schedules):
                with self.subTest(op=op, rd=rd, deferred=deferred, limit=limit, schedule=schedule):
                    old = schedule[-1] if schedule else 2
                    count = len(schedule)+1
                    result, events = run([128, 0, limit, 2, 99], schedule)
                    self.assertEqual(result, [old if rd != 255 else 0, limit_step(op, old, limit)])
                    expected = (['IAdd', 'CompareExchange']*count if rd == 255
                                else ['IAdd'] + ['CompareExchange']*count)
                    self.assertEqual(events, expected)

    def test_boundary(self):
        endpoints = (0, 1, 2, 0x7fffffff, 0x80000000, MASK-1, MASK)
        for op in (3, 4):
            run = operation(op)
            for old, limit in list(product(endpoints, repeat=2)) + list(matrix.input_rows(2)):
                result, events = run([128, 0, limit, old, 99])
                self.assertEqual(result, [old, limit_step(op, old, limit)])
                self.assertEqual(events, ['IAdd', 'CompareExchange'])

    def test_address(self):
        for op, stride, offset in product((3, 4), STRIDE, (-0x800000, -16, 0, 0x7ffff0)):
            index = ((128-offset)//stride) & MASK
            run = operation(op, stride=stride, offset=offset, rd=4)
            self.assertEqual(run([index, 0, 7, 2, 99], (9, 6))[0], [6, limit_step(op, 6, 7)])
        for op, opts, limit in product((3, 4), ({'ra': 255, 'offset': 128}, {'rb': 255}), (0, 7)):
            run = operation(op, **opts)
            want = limit_step(op, 4, 0 if 'rb' in opts else limit)
            self.assertEqual(run([128, 0, limit, 2, 99], 4)[0], [4, want])

    def test_predicates(self):
        for op, guard, deferred in product((3, 4), (0, 8), (False, True)):
            run = operation(op, guard=guard, deferred=deferred)
            for threshold in (2, 3, 4):
                data = [128, 0, 3, 8, 99, 0, threshold]
                if (3 >= threshold) != bool(guard):
                    self.assertEqual(run(data, 1), ([1, limit_step(op, 1, 3)],
                                                    ['IAdd', 'CompareExchange', 'CompareExchange']))
                else:
                    self.assertEqual(run(data, 1), ([99, 8], []))

    def test_controls(self):
        for op in (3, 4):
            with self.assertRaisesRegex(AssertionError, 'ATOMS with a uniform register'):
                matrix.translate(isolated(counter(op) | 1 << 91), 32, 32)
            for sm in (70, 75, 80, 89, 90, 100):
                with self.assertRaises(ValueError):
                    counter(op, sm=sm)


if __name__ == '__main__':
    unittest.main()
