"""Scaled integer addresses and their condition codes."""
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
import test_dmsh_maxwell_iadd as add

fixture = add.fixture
RZ = add.RZ
MASK = add.MASK
FORMS = add.FORMS
INPUTS = [(a, b) for a in add.EDGES for b in add.EDGES]
FIXED = (
    (0x16ec080000070304, '32i', -0x3f800000, 0, 23, False, 4, 3),
    (0x1701000000072020, '32i', 0x10000000, 0, 24, False, 32, 32),
    (0x5c1a0b8000570005, 'R', 5, 2, 23, False, 5, 0),
    (0x5c18830000470702, 'R', 4, 0, 6, True, 2, 7),
    (0x5c19008000570005, 'R', 5, 1, 1, False, 5, 0),
    (0x3918027fff076262, 'I', -16, 0, 4, False, 98, 98),
    (0x3818810040070303, 'I', 0x400, 0, 2, True, 3, 3),
    (0x381a028002070809, 'I', 0x20, 2, 5, False, 9, 8),
    (0x4c18810006470014, 'C', (0, 0x190), 0, 2, True, 20, 0),
    (0x4c1a028000270a06, 'C', (0, 8), 2, 5, False, 6, 10),
    (0x4c19010005570202, 'C', (0, 0x154), 1, 2, False, 2, 2),
)


def modes(form):
    return (0,) if form == '32i' else add.modes(form)


def instruction(form, b, mod, shift, cc, d, a, *, sm=50, skip=False):
    if mod not in modes(form):
        raise ValueError('invalid scaled modifier')
    # The short forms share IADD fields and place the scale in bits 39..43.
    word = add.instruction(form, b, mod, False, cc, d, a, sm=sm, skip=skip)
    if form == '32i':
        return 0x1400 << 48 | add.sm50.field(shift, 53, 5) | (word & ((1 << 53)-1))
    return word | 1 << 51 | add.sm50.field(shift, 39, 5)


def encode(form, b, mod, shift, sink, d=0, a=4, skip=False):
    if sink != 'sum':
        d = RZ
    word = instruction(form, b, mod, shift, sink != 'sum', d, a, skip=skip)
    return word, form, b, mod, shift, sink, d, a, skip


def pixel(word, form, b, mod, shift, *tail):
    return add.pixel(word, form, b, mod, False, *tail)


def expected(words, word, form, b, mod, shift, sink, d, a, skip):
    x = 0 if a == RZ else words[0]
    if skip:
        assert d == a and sink == 'sum'
        return x
    y = words[1] if form in ('R', 'C') else b & MASK
    if form == 'R':
        y = {RZ: 0, a: x}.get(b, y)
    scale = x * (2 ** shift) % (2 ** 32)
    # Compare against an unbounded difference. Negating a word first would lose borrow.
    left, right = (y, scale) if mod == 2 else (scale, y)
    value = left - right if mod else left + right
    carry = value >= 0 if mod else value > MASK
    if sink == 'sum':
        return value & MASK
    if sink == 'chain':
        return int(carry)

    def signed(v):
        return v - (1 << 32) if v >= 1 << 31 else v

    exact = signed(left) - signed(right) if mod else signed(left) + signed(right)
    flags = {'c': carry, 'z': value & MASK == 0, 'n': signed(value & MASK) < 0,
             'v': exact != signed(value & MASK)}
    return MASK if flags[sink] else 0


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, *args in FIXED:
            for sm in add.sm50.MODELS:
                self.assertEqual(instruction(*args, sm=sm), word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                instruction('R', 5, 1, 3, True, 0, 4, sm=sm)
        for form, b in FORMS:
            for shift in (-1, 32):
                with self.assertRaises(ValueError):
                    instruction(form, b, 0, shift, False, 0, 4)
            with self.assertRaises(ValueError):
                instruction(form, b, 1 if form in ('I', '32i') else 3, 1, False, 0, 4)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class ScaledAdd(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        add.video.Video.batch(self, [(c, None) for c in cases], pixel, expected, inputs, 'sm50',
                              add.constants, uint_output=True)

    def test_shift(self):
        for form, b in FORMS:
            self.check([encode(form, b, mod, shift, sink) for mod in modes(form)
                        for shift in range(32) for sink in ('sum', 'chain')])

    def test_flags(self):
        self.check([encode(form, b, mod, shift, sink) for form, b in FORMS for mod in modes(form)
                    for shift in (0, 1, 16, 31) for sink in add.CONDITIONS])

    def test_endpoints(self):
        cases = []
        for form, values in (('C', ((2, 0), (17, 0xfffc), (7, 0x8000))),
                             ('I', (0, 1, -(1 << 19), (1 << 19)-1)),
                             ('32i', (0, 1, 0x7fffffff, 0x81234567, MASK))):
            cases.extend(encode(form, b, mod, 3, sink) for mod in modes(form)
                         for b in values for sink in ('sum', 'chain'))
        self.check(cases)

    def test_aliases(self):
        cases = []
        for mod in modes('R'):
            for d, a, b in ((4, 4, 5), (5, 4, 5), (0, 4, 4), (0, 4, RZ), (0, RZ, 5)):
                cases.append(encode('R', b, mod, 2, 'sum', d, a))
            cases.append(encode('R', 5, mod, 2, 'sum', 4, 4, True))
        self.check(cases)

    def test_mixed_inputs(self):
        cases = [encode(form, b, mod, shift, sink) for form, b in FORMS for mod in modes(form)
                 for shift in (2, 17, 30) for sink in ('sum', 'chain')]
        self.check(cases, add.sm50.integer_vectors(2, seed=0x5c18))


if __name__ == '__main__':
    unittest.main()
