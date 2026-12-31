# MIT License
#
# Copyright © 2022 Collabora, Ltd.
# Copyright © 2023 Collabora, Ltd.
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

"""Both SM86 packed-half predicate outputs read the original accumulator."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_bindless as fragment

fixture = fragment.fixture
inst = fixture.ampere_inst


def hsetp2(*, cmp=4, op=0, src=0, inv=False, pd=0, qd=1, horizontal=False, ftz=False,
           ra=4, b=5, form=1, sm=86):
    if (sm != 86 or form not in (1, 2, 3, 7) or op not in (0, 1, 2) or cmp not in range(16)
            or any(i not in range(8) for i in (pd, qd, src))):
        raise ValueError((sm, form, op, cmp, pd, qd, src))
    return inst(0x034 | form << 9, 0, ra, (
        (32, 32, b), (69, 2, op), (71, 1, horizontal), (76, 4, cmp), (80, 1, ftz),
        (81, 3, pd), (84, 3, qd), (87, 3, src), (90, 1, inv), (91, 1, form == 7)))


def pixel(word, *, literal=True):
    bits = int.from_bytes(word, 'little')
    src, pd, qd = (bits >> bit & 7 for bit in (87, 81, 84))

    def load(r, offset):
        return inst(0xa02, r, 0, ((38, 16, offset), (54, 5, 3), (72, 4, 15)))

    if literal:
        # (0, 1) > (0, 0) isolates the incoming predicate in the upper lane with AND.
        operands = inst(0x802, 4, 0, ((32, 32, 0x3c000000), (72, 4, 15)))
    else:
        operands = load(4, 0) + load(5, 4)
    return b''.join((fragment.pixel_header(), operands, load(6, 8),
                     inst(0x804, 0, 6, ((32, 32, 1 << src),)), word,
                     inst(0x803, 0, 255, ((32, 32, (1 << pd) | (1 << qd)),)),
                     inst(0x94d, fields=((87, 3, 7),))))


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class PackedHalfPredicate(unittest.TestCase):
    def test_fields(self):
        word = hsetp2(ra=8, b=9, src=7, pd=1, qd=0)
        self.assertEqual(int.from_bytes(word, 'little'), fixture.AMPERE_CTL | 0x038240000000000908007234)
        with self.assertRaises(ValueError):
            hsetp2(sm=90)
        with self.assertRaises(ValueError):
            hsetp2(op=3)

    def check_pair(self, *, op=0, src=0, pd=0, inv=False, horizontal=False, cmp=4):
        word = hsetp2(op=op, src=src, pd=pd, inv=inv, horizontal=horizontal, cmp=cmp, b=255)
        asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
        for enabled in (False, True):
            first, second = ((False, True) if cmp == 4 else (True, False))
            if horizontal:
                first, second = False, True
            p = enabled != inv
            def combine(x):
                return (x and p, x or p, x != p)[op]
            expected = (int(combine(first)) << pd) | (int(combine(second)) << 1)
            self.assertEqual(fragment.evaluate_fragment(asm, (0, 0, int(enabled) << src)), (expected, []))

    def test_alias(self):
        for op, cmp in enumerate((4, 2, 2)):
            with self.subTest(op=op):
                self.check_pair(op=op, cmp=cmp, src=6, pd=6)
        self.check_pair(cmp=2, horizontal=True)

    def test_controls(self):
        self.check_pair(pd=2)
        self.check_pair(inv=True)
        self.check_pair(src=1)
