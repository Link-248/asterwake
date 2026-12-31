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


"""SM86 shift counts must stay within the emitted 32-bit word at every step."""
from itertools import product
from pathlib import Path
from random import Random
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_bindless as fragment

fixture = fragment.fixture
EDGES = (0, 1, 2, 30, 31, 32, 33, 62, 63, 64, 65, 127, 128, 0x80000000, 0xffffffff)


def modes(sm=86):
    """All four integer widths/sign choices, directions, wrap and half controls."""
    if sm != 86:
        raise ValueError('expected SM86')
    for i in range(32):
        yield ((3, 2, 1, 0)[i & 3], bool(i & 4), bool(i & 8), bool(i & 16))


def rows(n=900):
    rng = Random(86)
    for _ in range(n):
        yield rng.getrandbits(32), rng.getrandbits(7), rng.getrandbits(32)


def shf(mode, uniform=False, *, form=1, imm=0, dst=0):
    kind, right, wrap, high = mode
    if form not in ((1, 2, 4) if uniform else range(1, 8)):
        raise ValueError(form)
    shift, upper = 5, 6
    second, third = (upper, shift) if form in (2, 3, 7) else (shift, upper)
    if form in (2, 4):
        second = imm
    elif form in (3, 5):
        second = 3 << 22 | (8 if form == 3 else 4) << 6
    marker = uniform or form in (6, 7)
    opcode = 0x099 if uniform else 0x019
    return (fixture.AMPERE_CTL | opcode | form << 9 | 7 << 12 | dst << 16 | 4 << 24 |
            second << 32 | third << 64 | kind << 73 | wrap << 75 | right << 76 |
            high << 80 | marker << 91)


def pixel(word):
    inst = fixture.ampere_inst
    uniform = bool(word & 128)
    form = word >> 9 & 7
    code = [fragment.pixel_header()]
    for i in range(3):
        if (i == 1 and form in (4, 5)) or (i == 2 and form in (2, 3)):
            continue
        if uniform or (i == 1 and form == 6) or (i == 2 and form == 7):
            code.append(inst(0xab9, rd=4+i, fields=((38, 16, 4*i), (54, 5, 3), (73, 3, 4))))
        else:
            code.append(inst(0xa02, rd=4+i, fields=((38, 16, 4*i), (54, 5, 3), (72, 4, 15))))
    code.append(word.to_bytes(16, 'little'))
    dst = word >> 16 & 255
    if uniform:
        code.append(inst(0xc02, rd=0, fields=((32, 6, dst),)))
    elif dst:
        code.append(inst(0x202, rd=0, fields=((32, 8, dst), (72, 4, 15))))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    return b''.join(code)


def expected(mode, low, count, upper):
    kind, right, wrap, high = mode
    limit = 64 if kind < 2 else 32
    amount = count % limit if wrap else min(count, limit)
    pair = low + (upper << 32)
    if right and kind in (0, 2) and upper >= 1 << 31:
        pair -= 1 << 64
    value = pair >> amount if right else pair << amount
    return (value >> (32 if high else 0)) & 0xffffffff


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class FunnelShift(unittest.TestCase):
    def translate(self, word):
        return fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')

    def check(self, asm, mode, row):
        got = fragment.evaluate_fragment(asm, row)
        self.assertEqual(got, (expected(mode, *row), []), (mode, row))

    def test_endpoints(self):
        for mode, uniform, literal in (
                ((3, False, False, True), False, (0x000fea0000010606, 0x0000000504007219)),
                ((0, True, False, False), True, (0x000fea0008001006, 0x0000000504007299))):
            word = shf(mode, uniform)
            hi, lo = literal
            self.assertEqual(word.to_bytes(16, 'little'), struct.pack('<QQ', lo, hi))
            asm = self.translate(word)
            for count in (0, 1, 31, 32, 33, 63, 64):
                with self.subTest(uniform=uniform, count=count):
                    self.check(asm, mode, (0x81234567, count, 0xfedcba98))

    def test_modes(self):
        data = [(lo, n, hi) for n in EDGES for lo, hi in
                ((0x80000001, 0x7fffffff), (0x01234567, 0xfedcba98))] + list(rows())
        for mode, uniform in product(modes(), (False, True)):
            with self.subTest(mode=mode, uniform=uniform):
                asm = self.translate(shf(mode, uniform))
                for row in data:
                    self.check(asm, mode, row)

    def test_sources(self):
        for uniform in (False, True):
            for form in ((1, 2, 4) if uniform else range(1, 8)):
                for high in (True, False):
                    mode = (0, not high, False, high)
                    imm = 64 if form == 4 else 0x98765432
                    with self.subTest(uniform=uniform, form=form, high=high):
                        asm = self.translate(shf(mode, uniform, form=form, imm=imm, dst=5))
                        for count in EDGES:
                            self.check(asm, mode, (0x12345678, imm if form == 4 else count,
                                                   imm if form == 2 else 0xfedcba98))

    def test_invalid(self):
        with self.assertRaises(ValueError):
            list(modes(70))
        for uniform in (False, True):
            word = shf((3, False, False, True), uniform) & ~(7 << 9)
            for form in ((0, 3, 5, 6, 7) if uniform else (0,)):
                with self.subTest(form=form, uniform=uniform), self.assertRaisesRegex(AssertionError, 'ALU form'):
                    self.translate(word | form << 9)


if __name__ == '__main__':
    unittest.main()
