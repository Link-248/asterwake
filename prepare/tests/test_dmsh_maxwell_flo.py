"""Find the leading non-sign bit or its left shift distance."""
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
from pathlib import Path
from random import Random
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import dmsh_sm50 as sm50
import test_dmsh_maxwell_video as video
import test_dmsh_maxwell_iadd as add

fixture = add.fixture
MASK = add.MASK
RZ = sm50.RZ
SOURCES = (('R', 4), ('C', (3, 0)))
FIXED = (
    (0x5c30000002270022, 'R', 34, False, False, False, 34),
    (0x5c30020000070000, 'R', 0, False, True, False, 0),
    (0x5c30010000b70014, 'R', 11, False, False, True, 20),
    (0x4c3000000507000f, 'C', (0, 0x140), False, False, False, 15),
    (0x4c30010005770015, 'C', (0, 0x15c), False, False, True, 21),
    (0x4c30000c00070013, 'C', (3, 0), False, False, False, 19),
)


def encode(form, b, signed, sh, invert=False, d=0, skip=False, *, sm=50):
    opcode = {'R': 0x5c30, 'C': 0x4c30, 'I': 0x3830}[form]
    word = sm50.instruction(sm, opcode, d, 0, 0, invert=skip)
    if form == 'I':
        if invert or not -(1 << 19) <= b < (1 << 19):
            raise ValueError('invalid immediate')
        operand = (b & 0x7ffff) << 20 | (b < 0) << 56
    else:
        if (form == 'C') != isinstance(b, tuple) or (form == 'C' and b[0] >= 18):
            raise ValueError('invalid register or buffer source')
        operand = sm50.operand_b(b)
    word |= operand | signed << 48 | sh << 41 | invert << 40
    return word, form, b, signed, sh, invert, d, skip


def pixel(word, form, b, signed, sh, invert, d, skip):
    code = []
    if form == 'R' and b != RZ:
        code.append(fixture.maxwell_mov_c(b, 3, 0))
    code.append(word)
    if d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return add.fragment(code)


def constants(words, word, form, b, *args):
    bank, offset = b if form == 'C' else (3, 0)
    return {(f'%fp_c{bank}', offset): words[0]}


def expected(words, word, form, b, signed, sh, invert, d, skip):
    if skip:
        assert form == 'R' and d == b
        return words[0]
    x = b & MASK if form == 'I' else 0 if form == 'R' and b == RZ else words[0]
    if invert:
        x ^= MASK
    # Count down from the high end until the first bit unlike the sign.
    sign = x >> 31 if signed else 0
    for i in range(31, -1, -1):
        if ((x >> i) & 1) != sign:
            return 31-i if sh else i
    return MASK


def dynamic():
    return [encode(form, b, signed, sh, invert) for form, b in SOURCES
            for signed in (False, True) for sh in (False, True) for invert in (False, True)]


def mixed_inputs():
    rng = Random(0x5c30)
    inputs = []
    for _ in range(100):
        bits = rng.getrandbits(36)
        value = bits & MASK
        if bits >> 32 & 1 and value >> 31:
            value -= 1 << 32
        inputs.append(((value >> (bits >> 33)) & MASK,))
    return inputs


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, *args in FIXED:
            for sm in sm50.MODELS:
                self.assertEqual(encode(*args, sm=sm)[0], word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('R', 5, True, True, sm=sm)
        for form, b, inv in (('I', 1 << 19, False), ('I', -(1 << 19)-1, False), ('I', 0, True),
                             ('C', (18, 0), False), ('C', (1, 3), True), ('R', 256, True)):
            with self.assertRaises(ValueError):
                encode(form, b, False, True, inv)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Flo(unittest.TestCase):
    def check(self, cases, inputs):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs,
                              'sm50', constants, uint_output=True)

    def test_zero(self):
        self.check(dynamic(), [(0,)])

    def test_all_ones(self):
        self.check(dynamic(), [(MASK,)])

    def test_signed_shift(self):
        self.check([c for c in dynamic() if c[3] and c[4]],
                   [(0x80000000,), (0xfffff000,), (MASK-1,), (1,)])

    def test_bit_positions(self):
        inputs = [((1 << bit) ^ inv,) for bit in range(32) for inv in (0, MASK)]
        self.check(dynamic(), inputs + mixed_inputs())

    def test_immediate(self):
        self.check([encode('I', b, signed, sh) for signed in (False, True)
                    for sh in (False, True) for b in (-(1 << 19), -256, -2, -1, 0, 1, 3, (1 << 19)-1)], [(0,)])

    def test_endpoints(self):
        cases = []
        for signed in (False, True):
            for sh in (False, True):
                for inv in (False, True):
                    cases.extend(encode('C', b, signed, sh, inv) for b in ((0, 0), (17, 0xfffc), (4, 0x8000)))
                    cases.append(encode('R', RZ, signed, sh, inv))
                    cases.append(encode('R', 4, signed, sh, inv, 4))
                    cases.append(encode('R', 4, signed, sh, inv, 4, True))
        self.check(cases, [(v,) for v in add.EDGES])


if __name__ == '__main__':
    unittest.main()
