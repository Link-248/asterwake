"""Integer saturation across source and destination signedness."""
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

# Hardware format uses two width bits and a separate signedness bit.
FORMATS = ('u8', 's8', 'u16', 's16', 'u32', 's32')
FORMS = (('R', 4), ('C', (3, 0)), ('I', -1))
EDGES = (0, 1, 127, 128, 255, 256, 32767, 32768, 65535, 65536, 0x7fffffff, 0x80000000,
         0xffff7fff, 0xffff8000, 0xffffff80, MASK, 0x80017fff, 0x7fff8001, 0xff807f00, 0x017f80ff)
INPUTS = [(x, 0, 0) for x in EDGES]


def bounds(fmt):
    width = int(fmt[1:])
    return (-(1 << (width-1)), (1 << (width-1))-1) if fmt[0] == 's' else (0, (1 << width)-1)


def can_saturate(src, dst):
    lo, hi = bounds(src)
    minimum, maximum = bounds(dst)
    return lo < minimum or hi > maximum


def encode(form, b, src, dst, lane=0, sat=True, d=0, skip=False, *, sm=50, neg=False, absolute=False):
    if src not in FORMATS or dst not in FORMATS or (sat and not can_saturate(src, dst)):
        raise ValueError('unsupported conversion')
    if lane not in range(0, 4, int(src[1:]) // 8):
        raise ValueError('misaligned source lane')
    op = {'R': 0x5ce0, 'I': 0x38e0, 'C': 0x4ce0}[form]
    fmt = (int(dst[1:]) // 8).bit_length()-1 | ((int(src[1:]) // 8).bit_length()-1) << 2
    fmt |= (dst[0] == 's') << 4 | (src[0] == 's') << 5
    word = sm50.instruction(sm, op, d, fmt, 0, invert=skip)
    if form == 'I':
        if not -(1 << 19) <= b < (1 << 19):
            raise ValueError('immediate out of range')
        operand = (b & 0x7ffff) << 20 | (b < 0) << 56
    else:
        if (form == 'C') != isinstance(b, tuple) or (form == 'C' and b[0] >= 18):
            raise ValueError('invalid register or buffer source')
        operand = sm50.operand_b(b)
    word |= operand | sm50.field(lane, 41, 2) | sm50.field(sat, 50, 1)
    word |= sm50.field(neg, 45, 1) | sm50.field(absolute, 49, 1)
    case = word, form, b, src, dst, lane, sat, d, skip
    return case + (neg, absolute) if neg or absolute else case


def pixel(word, form, b, src, dst, lane, sat, d, skip, neg=False, absolute=False):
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


def expected(words, word, form, b, src, dst, lane, sat, d, skip, neg=False, absolute=False):
    if skip:
        assert form != 'R' or d == b
        return words[0]
    value = (b & MASK) if form == 'I' else (0 if form == 'R' and b == RZ else words[0])
    raw = value.to_bytes(4, 'little')
    n = int(src[1:]) // 8
    x = int.from_bytes(raw[lane:lane+n], 'little', signed=src[0] == 's')
    if absolute:
        x = abs(x)
    if neg:
        x = -x
    lo, hi = bounds(dst)
    if sat:
        x = min(hi, max(lo, x))
    else:
        assert lo <= x <= hi
    return x & MASK


class Encoding(unittest.TestCase):
    def test_modifier_words(self):
        for sm in sm50.MODELS:
            self.assertEqual(encode('R', 6, 's16', 's16', sat=False, d=19, sm=sm, neg=True)[0],
                             0x5ce0200000673513)
            self.assertEqual(encode('R', 3, 's32', 's32', sat=False, d=7, sm=sm, neg=True, absolute=True)[0],
                             0x5ce2200000373a07)
            self.assertEqual(encode('C', (0, 0x1d0), 's32', 's32', sat=False, d=43, sm=sm,
                                    neg=True, absolute=True)[0], 0x4ce2200007473a2b)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('R', 4, 's8', 'u8', neg=True, sm=sm)

    def test_words(self):
        for word, form, b, src, dst, d in (
                (0x5ce4000001470910, 'R', 20, 'u32', 'u16', 16),
                (0x5ce4000000b7290b, 'R', 11, 's32', 'u16', 11),
                (0x5ce4000000972809, 'R', 9, 's32', 'u8', 9),
                (0x4ce4000005071908, 'C', (0, 0x140), 'u32', 's16', 8),
                (0x39e4007ffff72800, 'I', -1, 's32', 'u8', 0)):
            for sm in sm50.MODELS:
                self.assertEqual(encode(form, b, src, dst, d=d, sm=sm)[0], word)
            for sm in (35, 70, 86):
                with self.assertRaises(ValueError):
                    encode(form, b, src, dst, sm=sm)
        for args in (('I', -524289, 'u32', 's16'), ('I', 524288, 's32', 's8'),
                     ('C', (18, 0), 's32', 'u8'), ('C', (0, 2), 's32', 'u8'),
                     ('R', 256, 's32', 'u16'), ('R', 4, 's64', 'u32'), ('R', 4, 's32', 'u64'),
                     ('R', 4, 's16', 'u8', 1), ('R', 4, 'u32', 's32', 2), ('R', 4, 'u8', 's32')):
            with self.assertRaises(ValueError):
                encode(*args)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Convert(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs, 'sm50',
                          constants, uint_output=True)

    def test_negated_saturation(self):
        for form, b in (('R', 4), ('C', (3, 0)), ('I', 0x10101), ('I', -1)):
            self.check([encode(form, b, src, dst, lane, neg=True, absolute=absolute)
                        for src, lanes in (('s8', range(4)), ('s16', (0, 2))) for lane in lanes
                        for dst in ('u8', 'u16', 'u32') for absolute in (False, True)])

    def test_negated_word_magnitude(self):
        # The minimum signed word remains nonpositive under -abs.
        inputs = [(0x80000000, 0, 0), (0x80000001, 0, 0)] + INPUTS
        self.check([encode(form, b, 's32', dst, neg=True, absolute=True)
                    for form, values in (('R', (4, RZ)), ('C', ((3, 0), (17, 0xfffc))),
                                         ('I', (-524288, -1, 0, 1, 524287)))
                    for b in values for dst in ('u8', 'u16', 'u32')], inputs)
        self.check([encode(form, b, 's32', 'u32', d=4, skip=skip, neg=True, absolute=True)
                    for form, b in FORMS for skip in (False, True)], inputs)

    def test_negated_word_immediate(self):
        values = (-524288, -65537, -65536, -65535, -256, -255, -1, 0, 1, 255, 65535, 524287)
        self.check([encode('I', b, 's32', dst, neg=True)
                    for b in values for dst in ('u8', 'u16', 'u32')], INPUTS[:1])
        self.check([encode('I', b, 's32', 'u32', d=4, skip=skip, neg=True)
                    for b in (-524288, 1) for skip in (False, True)])

    def test_negated_aliases(self):
        self.check([encode(form, b, 's16', 'u8', d=4, skip=skip, neg=True, absolute=absolute)
                    for form, b in FORMS for skip in (False, True) for absolute in (False, True)])

    def test_formats(self):
        for form, b in FORMS:
            self.check([encode(form, b, src, dst, lane, can_saturate(src, dst))
                        for src in FORMATS for dst in FORMATS
                        for lane in range(0, 4, int(src[1:]) // 8)])

    def test_operands(self):
        for form, values in (('I', (-524288, -32769, -1, 0, 128, 32768, 65536, 524287)),
                             ('C', ((17, 0xfffc), (2, 0), (4, 0x8000))), ('R', (RZ,))):
            self.check([encode(form, b, src, dst) for b in values
                        for src, dst in (('s32', 'u8'), ('u32', 's16'), ('s16', 'u32'), ('u16', 's8'))])

    def test_aliases(self):
        self.check([encode(form, b, src, dst, d=4, skip=skip) for form, b in FORMS
                    for src, dst in (('s32', 'u8'), ('u32', 's32')) for skip in (False, True)])

    def test_random(self):
        self.check([encode(form, b, src, dst) for form, b in FORMS[:2]
                    for src in FORMATS for dst in FORMATS if can_saturate(src, dst)],
                   sm50.integer_vectors(1, seed=0x5ce4))


if __name__ == '__main__':
    unittest.main()
