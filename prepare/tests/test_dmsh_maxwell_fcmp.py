"""Maxwell FCMP compares the selector and copies the chosen payload bits."""
# MIT License
#
# Copyright 2014 Red Hat Inc.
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
OPS = {'R': 0x5ba0, 'I': 0x36a0, 'C': 0x4ba0, 'Rc': 0x53a0}
FORMS = (('R', 5, 6), ('I', 0x80001000, 6), ('C', (3, 4), 6), ('Rc', 5, (3, 8)))


def encode(form, b, c, ftz, cond=6, a=4, d=4, *, sm=50):
    if (form == 'Rc') != isinstance(c, tuple) or (form == 'C') != isinstance(b, tuple):
        raise ValueError('unexpected constant-buffer source')
    reg, other = (b, c) if form == 'Rc' else (c, b)
    word = sm50.instruction(sm, OPS[form], d, a, reg)
    word |= sm50.field(cond, 48, 4) | sm50.field(ftz, 47, 1)
    if form == 'I':
        if not 0 <= b < 1 << 32 or b & 0xfff:
            raise ValueError('expected float immediate with twelve trailing zero bits')
        word |= (b >> 12 & 0x7ffff) << 20 | (b >> 31) << 56
    else:
        if isinstance(other, tuple) and other[0] >= 18:
            raise ValueError('unexpected constant buffer')
        word |= sm50.operand_b(other)
    return word, form, b, c, ftz, cond, a, d


def pixel(word, form, b, c, ftz, cond, a, d):
    code = [fixture.maxwell_mov_c(i+4, 3, i) for i in range(3)]
    return add.fragment([*code, word, 0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16])


def inputs():
    for mag in (0, 1, 0xfff, 0x1000, 0x7fefff, 0x7fffff, 0x800000, 0x800001,
                0x3f800000, 0x7f7fffff, 0x7f800000, 0x7fc00123, 0x7f800001):
        for sign in (0, 0x80000000):
            z = mag | sign
            yield 1, 0x807fffff, z
            yield 0xffc12345, 0x7f800001, z
            yield 0x80000000, 0x7fffffff, z
    yield from sm50.integer_vectors(3, seed=333)[:18]


def expected(words, word, form, b, c, ftz, cond, a, d):
    first = 0 if a == sm50.RZ else words[0]
    second = b if form == 'I' else 0 if b == sm50.RZ else words[1]
    selector = 0 if c == sm50.RZ else words[2]
    mag = selector & 0x7fffffff
    if mag > 0x7f800000:
        bit = 8
    elif mag == 0 or ftz and mag < 0x800000:
        bit = 2
    else:
        bit = 1 if selector >> 31 else 4
    return first if cond & bit else second


def cases(ftz):
    for form, b, c in FORMS:
        for cond in (6, 13):
            yield encode(form, b, c, ftz, cond)


class Encoding(unittest.TestCase):
    def test_words(self):
        for sm in (50, 52, 53, 60, 61, 62):
            for args, word in [
                (('R', 6, 4, 1, 1, 7, 7), 0x5ba1820000670707),
                (('I', 0x3f800000, 4, 1, 13, 4, 12), 0x36ad823f8007040c),
                (('C', (2, 12), 4, 0, 2, 2, 2), 0x4ba2020800370202),
            ]:
                self.assertEqual(encode(*args, sm=sm)[0], word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                encode('R', 5, 6, 1, sm=sm)
        for form, b, c in [('I', 1, 6), ('Rc', 5, (3, 2)), ('C', (18, 0), 6),
                           ('R', 256, 6), ('Rc', (3, 8), 5), ('C', 5, (3, 8))]:
            with self.assertRaises(ValueError):
                encode(form, b, c, 0)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Fcmp(unittest.TestCase):
    def check(self, ftz):
        video.Video.batch(self, [(case, None) for case in cases(ftz)], pixel, expected,
                          list(inputs()), 'sm50', uint_output=True)

    def test_preserve(self):
        self.check(0)

    def test_flush(self):
        self.check(1)


if __name__ == '__main__':
    unittest.main()
