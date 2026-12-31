"""Maxwell software binary64 comparison results and paired predicates."""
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

# Mesa NAK 3330365c239819d7be054920f5d0485bed909b89, SM50 OpDSetP.
# Envytools f102b82381f3f11cee113d16374c87091db039d9, gm107.c also documents
# direct constant operands and the separate DSET modifier positions.
OPS = {'Dsetp': {'R': 0x5b80, 'C': 0x4b80, 'I': 0x3680},
       'Dset': {'R': 0x5900, 'C': 0x4900, 'I': 0x3200}}
FORMS = (('R', 6), ('C', (3, 0)), ('I', 0x3ff00000))


def encode(op, form, b, cond, close=False, bf=0, mods=0, logic=0, inv=0, a=4, *, sm=50, d=None):
    pred = op == 'Dsetp'
    if d is None:
        d = 1 if pred else 4
    if pred and (bf or d >= 64):
        raise ValueError('invalid predicate output')
    if (form == 'C') != isinstance(b, tuple) or logic not in range(3):
        raise ValueError('unexpected source or logic operation')
    if any(r != sm50.RZ and not (0 <= r <= 252 and r % 2 == 0)
           for r in ([a, b] if form == 'R' else [a])):
        raise ValueError('unpaired register')
    word = sm50.instruction(sm, OPS[op][form], d, a, sm50.PT)
    word |= sm50.field(cond, 48, 4) | sm50.field(bf, 52, 1)
    word |= sm50.field(logic, 45, 2) | sm50.field(inv, 42, 1)
    sm50.field(mods, 0, 2 if form == 'I' else 4)
    for i, shift in enumerate((7 if pred else 54, 43, 44, 6 if pred else 53)):
        word |= ((mods >> i) & 1) << shift
    if form == 'I':
        if not 0 <= b < 1 << 32 or b & 0xfff:
            raise ValueError('expected F20 immediate')
        word |= (b >> 12 & 0x7ffff) << 20 | (b >> 31) << 56
    else:
        if isinstance(b, tuple) and (b[0] >= 18 or b[1] & 7):
            raise ValueError('invalid buffer pair')
        word |= sm50.operand_b(b)
    return word, op, form, b, cond, close, bf, mods, logic, inv, a, d


def pixel(word, op, form, b, cond, close, bf, mods, logic, inv, a, d):
    indices = (0, 1) if form == 'I' else (2, 1) if close else (0, 2)
    code = [fixture.maxwell_mov_c(i+4, 3, j) for i, j in enumerate((*indices, 0, 1))]
    code.append(word)
    if op == 'Dsetp':
        assert d == 1
        code.extend([0x38a004000017ff00, 0x38a004800027ff01, 0x5c10000000170000])
    else:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return add.fragment(code)


def inputs():
    for hi in (0, 0xfffff, 0x100000, 0x3fefffff, 0x3ff00000, 0x7fefffff, 0x7ff00000, 0x7ff80000):
        for sign in (0, 0x80000000):
            for lo, other in ((1, 2), (0xffffffff, 0), (0x7fffffff, 0x80000000), (0, sign ^ 0x80000000)):
                yield lo, hi | sign, other
    yield from sm50.integer_vectors(3, seed=352)[:36]


def operands(words, form, b, close, a, mods):
    def prepare(bits, flags):
        value = struct.unpack('<d', bits.to_bytes(8, 'little'))[0]
        if flags & 1:
            value = abs(value)
        return -value if flags & 2 else value
    pair = words[1] << 32 | words[0]
    x = pair if form == 'I' else (words[1] << 32 | words[2]) if close else (words[2] << 32 | words[0])
    y = b << 32 if form == 'I' else 0 if b == sm50.RZ else pair
    return prepare(0 if a == sm50.RZ else x, mods), prepare(y, mods >> 2)


def expected(words, word, op, form, b, cond, close, bf, mods, logic, inv, a, d):
    x, y = operands(words, form, b, close, a, mods)
    outcome = 8 if math.isnan(x) or math.isnan(y) else 1 if x < y else 2 if x == y else 4
    truth = int(bool(cond & outcome))
    def combine(bit):
        acc = 1 - inv
        return (bit & acc, bit | acc, bit ^ acc)[logic]
    if op == 'Dsetp':
        return combine(truth) | combine(1-truth) << 1
    return (0x3f800000 if bf else 0xffffffff) if combine(truth) else 0


def cases():
    for op in OPS:
        for form, b in FORMS:
            for close in (False, True):
                for cond in (1, 2, 13):
                    value = b ^ 0x80000000 if form == 'I' and close else b
                    yield encode(op, form, value, cond, close, int(op == 'Dset' and cond == 2))


class Encoding(unittest.TestCase):
    def test_words(self):
        for sm in sm50.MODELS:
            for a, b, cond, word in [(4, 255, 13, 6596932877726188551), (4, 2, 14, 6597214352437609479),
                                      (4, 6, 12, 6596651402488382471)]:
                self.assertEqual(encode('Dsetp', 'R', b, cond, a=a, d=7, sm=sm)[0], word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('Dsetp', 'R', 6, 1, sm=sm)
        for form, b in [('C', (3, 4)), ('I', 1), ('R', 5), ('R', 254), ('R', (3, 0))]:
            with self.assertRaises(ValueError):
                encode('Dsetp', form, b, 1)
        for args in [dict(bf=1), dict(logic=3), dict(mods=4)]:
            with self.assertRaises(ValueError):
                encode('Dsetp', 'I', 0, 1, **args)

    def test_adjacent(self):
        for op in OPS:
            for form, b in FORMS:
                self.assertEqual(expected((1, 0x3ff00000, 2), *encode(op, form, b, 2, True)),
                                 2 if op == 'Dsetp' else 0)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Dset(unittest.TestCase):
    def test_compare(self):
        video.Video.batch(self, [(case, None) for case in cases()], pixel, expected,
                          list(inputs()), 'sm50', uint_output=True)


if __name__ == '__main__':
    unittest.main()
