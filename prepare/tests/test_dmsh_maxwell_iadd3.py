"""Three-input integer sums and extraction of the full shifted intermediate."""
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
FORMS = (('R', 5), ('I', -1), ('C', (3, 4)))
FULL = (0, 0, 0)
INPUTS = [(0, 0, 0), (1, MASK, 0), (MASK, 0, 1), (MASK, MASK, MASK),
          (0x80000000, 0x80000000, 0), (MASK, 0x10000, MASK),
          (0x7fffffff, 0x80000000, 0x7fffffff), (0, 0x10000, 0),
          (0xffff0000, 0xffff, 0x80000000), (0xdeadbeef, 0x11223344, 0x76543210)]
FIXED = (
    (0x5cc0042001570b15, 'R', 21, 0, 1, FULL, 21, 11, 8),
    (0x5cc0015280770206, 'R', 7, 0, 2, (2, 1, 1), 6, 2, 2),
    (0x5cc07fb000770207, 'R', 7, 0, 1, (2, 0, 0), 7, 2, RZ),
    (0x5cc41b0000570304, 'R', 5, 2, 0, FULL, 4, 3, 54),
    (0x38c2018007f70000, 'I', 127, 1, 0, FULL, 0, 0, 3),
    (0x39c88dfffff71210, 'I', -1, 4, 0, FULL, 16, 18, 27, True, False),
    (0x39c90ffffff71312, 'I', -1, 4, 0, FULL, 18, 19, 31, False, True),
    (0x5cc0820000a70909, 'R', 10, 0, 0, FULL, 9, 9, 4, True, False),
    (0x5cc17f800027ff02, 'R', 2, 0, 0, FULL, 2, RZ, RZ, False, True),
    (0x4cc082800507120e, 'C', (0, 0x140), 0, 0, FULL, 14, 18, 5, True, False),
    (0x4cc102000517100f, 'C', (0, 0x144), 0, 0, FULL, 15, 16, 4, False, True),
)


def instruction(form, b, neg, shift, parts, d, a, c, cc=False, x=False, *, sm=50, skip=False):
    if form not in dict(FORMS) or shift not in (0, 1, 2) or len(parts) != 3 or any(p not in (0, 1, 2) for p in parts):
        raise ValueError('invalid sum mode')
    if form != 'R' and (shift or parts != FULL):
        raise ValueError('shift and half selection require register form')
    op = {'R': 0x5cc0, 'I': 0x38c0, 'C': 0x4cc0}[form]
    word = sm50.instruction(sm, op, d, a, c, invert=skip)
    if form == 'I':
        if not -(1 << 19) <= b < 1 << 19:
            raise ValueError('immediate out of range')
        operand = (b & 0x7ffff) << 20 | (b < 0) << 56
    else:
        if (form == 'C') != isinstance(b, tuple) or (form == 'C' and b[0] >= 18):
            raise ValueError('invalid register or buffer')
        operand = sm50.operand_b(b)
    return (word | operand | sm50.field(neg, 49, 3) | cc << 47 | x << 48 | shift << 37 |
            parts[0] << 35 | parts[1] << 33 | parts[2] << 31)


def encode(form, b, neg, shift=0, parts=FULL, d=0, a=4, c=6, skip=False):
    word = instruction(form, b, neg, shift, parts, d, a, c, skip=skip)
    return word, form, b, neg, shift, parts, d, a, c, skip


def pixel(word, form, b, neg, shift, parts, d, a, c, skip):
    mov = fixture.maxwell_mov_c
    code = [mov(a, 3, 0)] if a != RZ else []
    if form == 'R' and b not in (a, RZ):
        code.append(mov(b, 3, 1))
    if c not in (RZ, a) and not (form == 'R' and c == b):
        code.append(mov(c, 3, 2))
    code.append(word)
    if d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return add.fragment(code)


def expected(words, word, form, b, neg, shift, parts, d, a, c, skip):
    x = 0 if a == RZ else words[0]
    y = b & MASK if form == 'I' else words[1]
    if form == 'R':
        y = {a: x, RZ: 0}.get(b, y)
    z = 0 if c == RZ else x if c == a else y if form == 'R' and c == b else words[2]
    if skip:
        assert d == a
        return x

    def source(v, part, sign):
        if part:
            v = (v >> (16 * (part-1))) & 0xffff
        return (-v if sign else v) & MASK

    u, v, w = [source(n, p, neg & bit) for n, p, bit in zip((x, y, z), parts, (4, 2, 1))]
    pair = u + v
    if shift == 1:
        pair //= 65536
    elif shift == 2:
        pair *= 65536
    return (pair + w) & MASK


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, *args in FIXED:
            for sm in sm50.MODELS:
                self.assertEqual(instruction(*args, sm=sm), word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                instruction('R', 5, 0, 1, FULL, 0, 4, 6, sm=sm)
        for form, b, shift, parts in (('R', 5, 3, FULL), ('R', 5, 1, (0, 3, 0)),
                                     ('I', 1, 1, FULL), ('C', (1, 0), 0, (1, 0, 0)),
                                     ('I', 1 << 19, 0, FULL), ('I', -(1 << 19)-1, 0, FULL),
                                     ('C', (18, 0), 0, FULL), ('C', (1, 2), 0, FULL), ('R', 256, 0, FULL)):
            with self.assertRaises(ValueError):
                instruction(form, b, 0, shift, parts, 0, 4, 6)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Addition(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs,
                          'sm50', add.constants, uint_output=True)

    def test_intermediate(self):
        from itertools import product
        self.check([encode('R', 5, neg, shift, parts)
                    for parts in product(range(3), repeat=3) for shift in range(3) for neg in range(8)])

    def test_boundaries(self):
        self.check([encode(form, b, neg) for form, sources in (
            ('C', ((2, 0), (7, 0x8000), (17, 0xfffc))),
            ('I', (-(1 << 19), -1, 0, 1, (1 << 19)-1))) for b in sources for neg in range(8)])

    def test_aliases(self):
        self.check([encode('R', b, neg, 1, FULL, d, a, c) for d, a, b, c in (
            (4, 4, 5, 6), (5, 4, 5, 6), (6, 4, 5, 6), (0, 4, 4, 6), (0, 4, 5, 4), (0, 4, 5, 5),
            (0, RZ, 5, 6), (0, 4, RZ, 6), (0, 4, 5, RZ)) for neg in (0, 1, 2, 4)])
        self.check([encode(form, b, 0, d=4, skip=True) for form, b in FORMS])

    def test_mixed(self):
        self.check([encode(form, b, neg, shift) for form, b in FORMS
                    for shift in (range(3) if form == 'R' else (0,)) for neg in range(8)],
                   sm50.integer_vectors(3, seed=0x5cc0))


if __name__ == '__main__':
    unittest.main()
