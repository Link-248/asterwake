"""Maxwell integer conversion to binary32 with directed rounding."""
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
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import dmsh_sm50 as sm50
import test_dmsh_maxwell_video as video
import test_dmsh_maxwell_iadd as add

fixture = video.fixture
RZ = sm50.RZ
MASK = add.MASK

ROUNDS = ('rn', 'rm', 'rp', 'rz')
FORMS = (('R', 4), ('C', (3, 0)), ('I', -1))
FORMATS = ('u8', 's8', 'u16', 's16', 'u32', 's32')
EDGES = (0, 1, 0xffff, 0xff80007f, 0x80017fff, 0x7fff8001, 0xffffff00, 0xffffff7f,
         0xffffff80, 0xffffff81, MASK, 0x7fffffff, 0x80000000, 0x80000001,
         0x1000000, 0x1000001, 0x1000003, 0xfeffffff, 0xfefffffd, 0x2000002, 0x2000003)
INPUTS = [(x, 0, 0) for x in EDGES]


def encode(form, b, src, rnd, lane=0, d=0, skip=False, *, sm=50):
    if src not in FORMATS or rnd not in ROUNDS:
        raise ValueError('unsupported conversion')
    if lane not in range(0, 4, int(src[1:]) // 8):
        raise ValueError('misaligned source lane')
    op = {'R': 0x5cb8, 'I': 0x38b8, 'C': 0x4cb8}[form]
    fmt = 2 | ((int(src[1:]) // 8).bit_length()-1) << 2 | (src[0] == 's') << 5
    word = sm50.instruction(sm, op, d, fmt, 0, invert=skip)
    if form == 'I':
        if not -(1 << 19) <= b < (1 << 19):
            raise ValueError('immediate out of range')
        operand = (b & 0x7ffff) << 20 | (b < 0) << 56
    else:
        if (form == 'C') != isinstance(b, tuple) or (form == 'C' and b[0] >= 18):
            raise ValueError('invalid register or buffer source')
        operand = sm50.operand_b(b)
    word |= operand | sm50.field(lane, 41, 2) | sm50.field(ROUNDS.index(rnd), 39, 2)
    return word, form, b, src, rnd, lane, d, skip


def pixel(word, form, b, src, rnd, lane, d, skip):
    code = [fixture.maxwell_mov_c(b, 3, 0)] if form == 'R' and b != RZ else []
    if skip and form != 'R':
        code.append(fixture.maxwell_mov_c(d, 3, 0))
    code.append(word)
    if d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return add.fragment(code)


def constants(words, word, form, b, *args):
    data = {('%fp_c3', 0): words[0]}
    if form == 'C':
        data[f'%fp_c{b[0]}', b[1]] = words[0]
    return data


def binary32(x, rnd):
    # Round the exact integer significand. A carry promotes the exponent.
    if x == 0:
        return 0
    exponent = abs(x).bit_length() - 1
    unit = 1 << max(exponent - 23, 0)
    sig, remainder = divmod(abs(x), unit)
    if rnd == 'rn':
        up = 2*remainder > unit or (2*remainder == unit and sig & 1)
    else:
        up = remainder != 0 and ((rnd == 'rp' and x > 0) or (rnd == 'rm' and x < 0))
    sig = (sig + int(up)) << max(23 - exponent, 0)
    return ((x < 0) << 31) | (((exponent + 126) << 23) + sig)


def expected(words, word, form, b, src, rnd, lane, d, skip):
    if skip:
        assert form != 'R' or d == b
        return words[0]
    value = (b & MASK) if form == 'I' else (0 if form == 'R' and b == RZ else words[0])
    raw = value.to_bytes(4, 'little')
    n = int(src[1:]) // 8
    x = int.from_bytes(raw[lane:lane+n], 'little', signed=src[0] == 's')
    return binary32(x, rnd)


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, form, b, src, rnd, lane, d in (
                (0x5cb8010000470a08, 'R', 4, 'u32', 'rp', 0, 8),
                (0x5cb8020001f7221f, 'R', 31, 's8', 'rn', 1, 31),
                (0x5cb8040002c7263a, 'R', 44, 's16', 'rn', 2, 58),
                (0x4cb8010005c70a02, 'C', (0, 0x170), 'u32', 'rp', 0, 2),
                (0x38b8010002070a06, 'I', 32, 'u32', 'rp', 0, 6)):
            for sm in sm50.MODELS:
                self.assertEqual(encode(form, b, src, rnd, lane, d, sm=sm)[0], word)
            for sm in (35, 70, 86):
                with self.assertRaises(ValueError):
                    encode(form, b, src, rnd, lane, d, sm=sm)
        for args in (('I', -524289, 'u32', 'rp'), ('I', 524288, 's32', 'rm'),
                     ('C', (18, 0), 's32', 'rn'), ('C', (0, 2), 's32', 'rn'),
                     ('R', 256, 's32', 'rp'), ('R', 4, 's64', 'rn'), ('R', 4, 'u32', 'ri'),
                     ('R', 4, 's16', 'rp', 1), ('R', 4, 'u32', 'rn', 2)):
            with self.assertRaises(ValueError):
                encode(*args)

    def test_reference(self):
        for value, bits in ((0, (0,)*4), (1, (0x3f800000,)*4),
                            (-128, (0xc3000000,)*4), (0x80000000, (0x4f000000,)*4),
                            (MASK, (0x4f800000, 0x4f7fffff, 0x4f800000, 0x4f7fffff)),
                            (-16777217, (0xcb800000, 0xcb800001, 0xcb800000, 0xcb800000)),
                            (16777219, (0x4b800002, 0x4b800001, 0x4b800002, 0x4b800001))):
            self.assertEqual(tuple(binary32(value, rnd) for rnd in ROUNDS), bits)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Convert(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs, 'sm50',
                          constants, uint_output=True)

    def test_formats(self):
        for form, b in FORMS:
            self.check([encode(form, b, src, rnd, lane)
                        for src in FORMATS for rnd in ROUNDS
                        for lane in range(0, 4, int(src[1:]) // 8)])

    def test_operands(self):
        for form, values in (('I', (-524288, -524287, -257, -256, -255, -128, -1, 0, 524287)),
                             ('C', ((17, 0xfffc), (2, 0), (4, 0x8000))), ('R', (RZ,))):
            self.check([encode(form, b, src, rnd) for b in values
                        for src in ('s32', 'u32') for rnd in ROUNDS])

    def test_aliases(self):
        self.check([encode(form, b, src, rnd, d=4, skip=skip) for form, b in FORMS
                    for src in ('s32', 'u32') for rnd in ROUNDS for skip in (False, True)])

    def test_random(self):
        self.check([encode(form, b, src, rnd) for form, b in FORMS[:2]
                    for src in ('s32', 'u32') for rnd in ROUNDS],
                   sm50.integer_vectors(1, seed=0x5cb8))


if __name__ == '__main__':
    unittest.main()
