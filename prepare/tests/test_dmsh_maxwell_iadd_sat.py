"""Signed saturating integer addition and subtraction."""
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

MIN, MAX = 0x80000000, 0x7fffffff
FORMS = (('R', 5), ('C', (3, 4)), ('I', -524288), ('32i', MIN))
EDGES = (0, 1, 2, MAX-1, MAX, MIN, MIN+1, MIN+2, MASK-1, MASK)
INPUTS = [(0, MIN, 0), (0, MAX, MASK), (1, MIN, 1), (1, MAX, MIN), (MASK, 0, MASK),
          (MASK, MIN, 0), (MIN, MIN, MIN), (MIN, MAX, 0), (MIN, MASK, MASK), (MIN, 0, 1),
          (MIN, 1, 0), (MAX, MIN, MIN), (MAX, MAX, MASK), (MAX, MASK, MAX), (MAX, 0, 0),
          (MAX, 1, 1), (MAX-1, 1, MIN), (MIN+1, MASK, MAX), (0xdeadbeef, 0x11223344, MASK)]


def encode(form, b, mod, sat=True, d=0, a=4, skip=False, *, sm=50):
    word = add.instruction(form, b, mod, False, False, d, a, sm=sm, skip=skip)
    word |= sm50.field(sat, 54 if form == '32i' else 50, 1)
    return word, form, b, mod, sat, d, a, skip


def pixel(word, form, b, mod, sat, d, a, skip):
    return add.pixel(word, form, b, mod, False, 'sum', d, a, skip)


def expected(words, word, form, b, mod, sat, d, a, skip):
    def signed(u):
        return int.from_bytes(u.to_bytes(4, 'little'), 'little', signed=True)

    x = 0 if a == RZ else words[0]
    y = words[1] if form in ('R', 'C') else b & MASK
    if form == 'R':
        y = {RZ: 0, a: x}.get(b, y)
    if skip:
        assert d == a
        return x
    x, y = signed(x), signed(y)
    # Clamp the mathematical difference, including 0 - INT_MIN.
    value = (x + y, x - y, y - x)[mod]
    return (min(MAX, max(-MIN, value)) if sat else value) & MASK


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, form, b, mod in ((0x5c15000000570400, 'R', 5, 1), (0x4c16000c00170400, 'C', (3, 4), 2),
                                   (0x3914000000070400, 'I', -524288, 0), (0x1d48000000070400, '32i', MIN, 2)):
            for sm in sm50.MODELS:
                self.assertEqual(encode(form, b, mod, sm=sm)[0], word)
            for sm in (35, 70, 86):
                with self.assertRaises(ValueError):
                    encode(form, b, mod, sm=sm)
        for form, b, mod in (('R', 5, 3), ('C', (17, 5), 0), ('I', -524289, 0), ('I', 524288, 2),
                             ('I', 0, 1), ('32i', 0, 1), ('32i', MASK+1, 0), ('32i', -MIN-1, 2)):
            with self.assertRaises(ValueError):
                encode(form, b, mod)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Saturate(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs, 'sm50',
                          add.constants, uint_output=True)

    def test_limits(self):
        self.check([encode(form, b, mod, sat) for form, b in FORMS for mod in add.modes(form)
                    for sat in (False, True)], [(a, b, 0) for a in EDGES for b in EDGES])

    def test_operands(self):
        for form, values in (('C', ((2, 0), (17, 0xfffc), (7, 0x8000))),
                             ('I', (0, -1, 1, -524288, 524287)),
                             ('32i', (0, -1, 1, MIN, MAX, 0x87654321, 0x76543210))):
            self.check([encode(form, b, mod) for b in values for mod in add.modes(form)])

    def test_aliases(self):
        cases = [encode(form, b, mod, d=4, skip=skip) for form, b in FORMS
                 for mod in add.modes(form) for skip in (False, True)]
        cases.extend(encode('R', b, mod, d=d, a=a) for mod in add.modes('R')
                     for d, a, b in ((5, 4, 5), (0, 4, 4), (0, 4, RZ), (0, RZ, 5)))
        self.check(cases)

    def test_random(self):
        self.check([encode(form, b, mod) for form, b in FORMS for mod in add.modes(form)],
                   sm50.integer_vectors(2, seed=0x5c14))


if __name__ == '__main__':
    unittest.main()
