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

"""SM86 relative branches that read a uniform predicate alongside the lane guard."""
from itertools import product
import unittest

from ampere_uniform import input_rows
import test_dmsh_ampere_bindless as fragment

fixture = fragment.fixture


def branch(skip, condition=0, guard=7, *, sm=86):
    """Translate a signed distance from the following instruction into 32-bit words."""
    if (sm != 86 or condition not in range(16) or condition & 7 == 7 or
            guard not in range(15) or not -(1 << 45) <= skip < 1 << 45):
        raise ValueError((skip, condition, guard, sm))
    return (fixture.AMPERE_CTL | 0x547 | guard << 12 | condition << 24 | 1 << 32 |
            ((4*skip) & ((1 << 48)-1)) << 34 | 7 << 87 | 1 << 91)


inst = fixture.ampere_inst
LOAD_UNIFORM = inst(0xab9, rd=4, fields=((38, 16, 4), (54, 5, 3), (73, 3, 4)))
EXIT = inst(0x94d, fields=((87, 3, 7),))


def ordinary(skip, condition=7, guard=7, flag=False):
    return (fixture.AMPERE_CTL | 0x947 | guard << 12 | flag << 32 |
            ((4*skip) & ((1 << 48)-1)) << 34 | condition << 87)


def compare(uniform, pred, reg=4):
    zero = 63 if uniform else 255
    return inst(0x28c if uniform else 0x20c, ra=reg, fields=(
        (32, 8, zero), (68, 3, 7), (76, 3, 5), (81, 3, pred),
        (84, 3, 7), (87, 3, 7), (91, 1, uniform)))


def pixel(word, span=1):
    def mov(rd, offset):
        return inst(0xa02, rd=rd, fields=((38, 16, offset), (54, 5, 3), (72, 4, 15)))

    # Lane guard from c3[0], independent branch predicate from c3[4].
    uniform = word & 0xfff == 0x547
    guard = word >> 12 & 7
    cond = word >> (24 if uniform else 87) & 7
    return b''.join([fragment.pixel_header(), mov(4, 0), LOAD_UNIFORM if uniform else mov(5, 4),
                     compare(False, guard) if guard != 7 else b'',
                     compare(uniform, cond, 4 if uniform else 5) if cond != 7 else b'',
                     mov(0, 8), word.to_bytes(16, 'little'), mov(0, 0)*span, EXIT])


def loop():
    # A nonzero input executes the body twice. The second iteration must return zero.
    return b''.join([fragment.pixel_header(), LOAD_UNIFORM, inst(0xc02, rd=0, fields=((32, 6, 4),)),
                     compare(True, 0), inst(0x882, rd=4, fields=((32, 32, 0),)),
                     branch(-4).to_bytes(16, 'little'), EXIT])


def expected(a, b, selector, condition, guard):
    enabled = guard == 7 or bool(a) != bool(guard & 8)
    taken = enabled and bool(b) != bool(condition & 8)
    return selector if taken else a


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires translator and shader tools')
class PixelCovered(unittest.TestCase):
    def translate(self, code):
        return fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')

    def test_word(self):
        hi, lo = (0x000fea000b800000, 0x0000001100007547)
        self.assertEqual(branch(1), hi << 64 | lo)
        asm = self.translate(pixel(branch(1)))
        self.assertEqual(fragment.evaluate_fragment(asm, [0, 1, 12]), (12, []))
        self.assertEqual(fragment.evaluate_fragment(asm, [1, 0, 12]), (1, []))

    def test_predicates(self):
        rows = [(a, b, 0x80000002) for a, b in product((0, 1, 0xffffffff), repeat=2)]
        rows += [(a, b, 0x40906082) for a, b in input_rows(2)]
        for cond, guard in ((0, 7), (8, 7), (0, 0), (8, 0), (6, 14), (14, 14), (12, 3)):
            with self.subTest(cond=cond, guard=guard):
                asm = self.translate(pixel(branch(1, cond, guard)))
                for row in rows:
                    self.assertEqual(fragment.evaluate_fragment(asm, row),
                                     (expected(*row, cond, guard), []))

    def test_distance(self):
        # Independent ordinary-branch payloads, scheduling normalized.
        for skip, guard, flag, word in ((-1, 7, False, 0x000000000383fffffffffff000007947),
                                        (2, 8, False, 0x00000000038000000000002000008947),
                                        (62, 9, True, 0x0000000003800000000003e100009947)):
            self.assertEqual(ordinary(skip, guard=guard, flag=flag), fixture.AMPERE_CTL | word)
        for skip in (0, 2, 62):
            for op in (branch, ordinary):
                asm = self.translate(pixel(op(skip, 1, 8), span=max(1, skip)))
                for a, b in product((0, 1), repeat=2):
                    want = 99 if skip and not a and b else a
                    self.assertEqual(fragment.evaluate_fragment(asm, [a, b, 99]), (want, []))

    def test_loop(self):
        asm = self.translate(loop())
        self.assertEqual(asm.count('OpLoopMerge'), 1)
        self.assertEqual(asm.count('OpBranchConditional'), 1)
        # Repeat the validated loop block once for the forward interpreter.
        header = next(t for t in asm.splitlines() if 'OpBranchConditional' in t).split()[2]
        start = asm.index(header + ' = OpLabel')
        end = asm.index('\n', asm.index('OpBranchConditional', start))
        expanded = asm[:start] + (asm[start:end] + '\n') * 2 + asm[end:]
        for b in (0, 1, 0x80000000, 0xffffffff):
            self.assertEqual(fragment.evaluate_fragment(expanded, [0, b, 0]), (0, []))

    def test_rejected(self):
        for sm in (50, 70, 75, 80, 89, 90, 100):
            with self.assertRaises(ValueError):
                branch(1, sm=sm)
        for params in ((1, 7), (1, 15), (1, 16), (1, 0, 15), (1 << 45,), (-(1 << 45)-1,)):
            with self.assertRaises(ValueError):
                branch(*params)
        for flip in [1 << n for n in (*range(16, 24), *range(28, 36), *range(82, 105))] + [7 << 24, 15 << 24]:
            with self.subTest(flip=hex(flip)), self.assertRaisesRegex(AssertionError, 'Ampere 547 .*BRA.U form'):
                self.translate(pixel(branch(1) ^ flip))


if __name__ == '__main__':
    unittest.main()
