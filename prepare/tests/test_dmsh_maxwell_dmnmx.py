"""Maxwell DMNMX checks each binary64 output word on the software fallback."""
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
import test_dmsh_maxwell_video as video
import dmsh_sm50 as sm50
import test_dmsh_maxwell_iadd as add

fixture = video.fixture
import math
import struct

# SM50 encoding constraints adapted from Mesa NAK sm50.rs OpDMnMx,
# 3330365c239819d7be054920f5d0485bed909b89. DMNMX.I carries high bits only.
OPS = {'R': 0x5c50, 'I': 0x3850, 'C': 0x4c50}
FORMS = (('R', 6), ('C', (3, 0)), ('I', 0x3ff00000))


def encode(form, b, maximum, lane, close=False, a=4, d=4, mods=0, *, sm=50):
    if (form == 'C') != isinstance(b, tuple):
        raise ValueError('unexpected constant buffer')
    regs = [d, a] + ([b] if form == 'R' else [])
    if any(r != sm50.RZ and not (0 <= r <= 252 and r % 2 == 0) for r in regs):
        raise ValueError('unpaired register')
    word = sm50.instruction(sm, OPS[form], d, a, sm50.PT)
    word |= sm50.field(maximum, 42, 1)
    sm50.field(lane, 0, 1)
    sm50.field(mods, 0, 2 if form == 'I' else 4)
    for i, shift in enumerate((46, 48, 49, 45)):
        word |= ((mods >> i) & 1) << shift
    if form == 'I':
        if not 0 <= b < 1 << 32 or b & 0xfff:
            raise ValueError('immediate must have twelve trailing zero bits')
        word |= (b >> 12 & 0x7ffff) << 20 | (b >> 31) << 56
    else:
        if isinstance(b, tuple) and (b[0] >= 18 or b[1] & 7):
            raise ValueError('invalid buffer pair')
        word |= sm50.operand_b(b)
    return word, form, b, maximum, lane, close, a, d, mods


def pixel(word, form, b, maximum, lane, close, a, d, mods):
    # Use shared high words for adjacent numbers and shared low words for
    # independently signed operands. The immediate uses the first two inputs.
    indices = (0, 1) if form == 'I' else (2, 1) if close else (0, 2)
    code = [fixture.maxwell_mov_c(i+4, 3, j) for i, j in enumerate((*indices, 0, 1))]
    return add.fragment([*code, word, 0x5c98000000000000 | 15 << 39 | (d+lane) << 20 | 7 << 16])


def inputs():
    for hi in (0, 1, 0xfffff, 0x100000, 0x3fefffff, 0x3ff00000, 0x7fefffff):
        for sign in (0, 0x80000000):
            for lo, other in ((1, 2), (0xffffffff, 0), (0x7fffffff, 0x80000000),
                              (0, sign ^ 0x80000000)):
                yield lo, hi | sign, other
    for hi in (0x7ff00000, 0xfff00000, 0x7ff80000, 0xfff80000):
        for lo in (0, 1):
            if not lo and hi & 0x7fffffff == 0x7ff00000:
                yield lo, hi, 0x3ff00000
            yield lo, 0xbff00000, hi
    yield 1, 0x7ff00000, 0
    yield 1, 0xfff00000, 0
    yield from [v for v in sm50.integer_vectors(3, seed=346) if v[1] & 0x7fffffff < 0x7ff00000][:32]


def operands(words, form, b, close, a, mods):
    def prepare(val, flags):
        if flags & 1:
            val &= (1 << 63) - 1
        return val ^ ((flags >> 1 & 1) << 63)
    pair = words[1] << 32 | words[0]
    x = pair if form == 'I' else (words[1] << 32 | words[2]) if close else (words[2] << 32 | words[0])
    y = b << 32 if form == 'I' else 0 if b == sm50.RZ else pair
    return prepare(0 if a == sm50.RZ else x, mods), prepare(y, mods >> 2)


def expected(words, word, form, b, maximum, lane, close, a, d, mods):
    pair = operands(words, form, b, close, a, mods)
    values = [struct.unpack('<d', v.to_bytes(8, 'little'))[0] for v in pair]
    choices = [i for i in (0, 1) if not math.isnan(values[i])]
    if not choices:
        raise ValueError('both NaN, no portable payload')
    winner = (max if maximum else min)(choices, key=lambda i: (values[i], math.copysign(1, values[i])))
    return pair[winner] >> (32*lane) & 0xffffffff


def cases():
    for form, b in FORMS:
        for maximum in (0, 1):
            for lane in (0, 1):
                for close in (False, True):
                    value = b ^ 0x80000000 if form == 'I' and close else b
                    yield encode(form, value, maximum, lane, close)


class Encoding(unittest.TestCase):
    def test_words(self):
        for sm in sm50.MODELS:
            for args, word in [
                (('R', 6, 0, 0), 0x5c50038000670404),
                (('C', (3, 0), 1, 0), 0x4c50078c00070404),
                (('I', 0xbff00000, 0, 1), 0x395003bff0070404),
            ]:
                self.assertEqual(encode(*args, sm=sm)[0], word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('R', 6, 1, 0, sm=sm)
        for args in [('I', 1, 1, 0), ('C', (3, 4), 1, 0), ('C', (18, 0), 0, 0),
                     ('R', 5, 1, 0), ('R', 254, 1, 0), ('R', (3, 8), 0, 0),
                     ('C', 6, 0, 0), ('I', 0, 1, 0, False, 4, 4, 4)]:
            with self.assertRaises(ValueError):
                encode(*args)

    def test_adjacent(self):
        for form, b in FORMS:
            for maximum in (0, 1):
                words = (1, 0x3ff00000, 2)
                want = maximum if form == 'I' else 1 + maximum
                self.assertEqual(expected(words, *encode(form, b, maximum, 0, True)), want)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Dmnmx(unittest.TestCase):
    def test_selection(self):
        video.Video.batch(self, [(case, None) for case in cases()], pixel, expected,
                          list(inputs()), 'sm50', uint_output=True)


if __name__ == '__main__':
    unittest.main()
