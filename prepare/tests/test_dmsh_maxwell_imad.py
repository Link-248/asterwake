"""Word multiply-add and signed saturation of the high word plus the addend."""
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

# A and B signedness use mask bits 0 and 1. Mode 1 subtracts C, mode 2 the product.
FORMS = (('R', 5, 6), ('I', -524288, 6), ('C', (3, 4), 6), ('Rc', 5, (3, 8)),
         ('32i', 0x80000001, 0))
MIN, MAX = 0x80000000, 0x7fffffff
INPUTS = [(0, 0, 0), (0, MASK, 1), (MASK, 0, MASK), (MASK, MASK, MASK),
          (1, MASK, MIN), (1, 1, MASK), (MIN, MIN, MAX), (MIN, MAX, MIN),
          (MAX, MIN, MIN), (MAX, MAX, MAX), (MIN, 2, MIN), (MIN, MASK, 0),
          (MIN, MIN, 0x3fffffff), (MIN, MIN, 0x40000000),
          (MIN, MAX, 0xc0000000), (MIN, MAX, 0xbfffffff),
          (0xdeadbeef, 0x11223344, 0x76543210), (0x10000, 0x10000, 0xffff)]


def instruction(form, b, c, sign, high, mode, sat, d, a, *, sm=50, skip=False):
    if form not in ('R', 'I', 'C', 'Rc', '32i') or mode not in (0, 1, 2):
        raise ValueError('invalid form or modifier')
    if (form == 'C') != isinstance(b, tuple) or (form == 'Rc') != isinstance(c, tuple):
        raise ValueError('invalid buffer position')
    if sat and (form == '32i' or not high or sign != 3 or mode):
        raise ValueError('requires plain signed high multiply-add')
    sm50.field(sign, 0, 2)
    sm50.field(high, 0, 1)
    if form == '32i':
        if c != d or not -(1 << 31) <= b <= MASK:
            raise ValueError('requires destination addend and full immediate')
        word = sm50.instruction(sm, 0x1000, d, a, 0, invert=skip)
        return word | (b & MASK) << 20 | high << 53 | (sign & 1) << 54 | mode << 55 | (sign >> 1) << 57
    if form == 'Rc':
        b, c = c, b
    if isinstance(b, tuple) and b[0] >= 18:
        raise ValueError('invalid buffer slot')
    op = {'R': 0x5a00, 'I': 0x3400, 'C': 0x4a00, 'Rc': 0x5200}[form]
    word = sm50.instruction(sm, op, d, a, c, invert=skip)
    if form == 'I':
        if not -(1 << 19) <= b < (1 << 19):
            raise ValueError('requires signed 20-bit immediate')
        word |= (b & 0x7ffff) << 20 | (b < 0) << 56
    else:
        word |= sm50.operand_b(b)
    return word | (sign & 1) << 48 | sat << 50 | mode << 51 | (sign >> 1) << 53 | high << 54


def encode(form, b, c, sign=0, high=False, mode=0, sat=False, d=0, a=4, skip=False):
    word = instruction(form, b, c, sign, high, mode, sat, d, a, skip=skip)
    return word, form, b, c, sign, high, mode, sat, d, a, skip


def pixel(word, form, b, c, sign, high, mode, sat, d, a, skip):
    mov = fixture.maxwell_mov_c
    code = []
    if a != RZ:
        code.append(mov(a, 3, 0))
    if form in ('R', 'Rc') and b not in (RZ, a):
        code.append(mov(b, 3, 1))
    if form != 'Rc' and c not in (RZ, a) and not (form == 'R' and c == b):
        code.append(mov(c, 3, 2))
    code.append(word)
    if d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return add.fragment(code)


def constants(words, word, form, b, c, *rest):
    data = {('%fp_c3', 4*i): v for i, v in enumerate(words)}
    for i, operand in enumerate((b, c), 1):
        if isinstance(operand, tuple):
            data[f'%fp_c{operand[0]}', operand[1]] = words[i]
    return data


def expected(words, word, form, b, c, sign, high, mode, sat, d, a, skip):
    left = 0 if a == RZ else words[0]
    right = b & MASK if form in ('I', '32i') else words[1]
    if form in ('R', 'Rc'):
        right = {a: left, RZ: 0}.get(b, right)
    acc = {a: left, RZ: 0}.get(c, words[2])
    if form == 'R' and c == b:
        acc = right
    if skip:
        assert d == a
        return left

    def number(x, signed):
        return int.from_bytes(x.to_bytes(4, 'little'), 'little', signed=bool(signed))

    value = number(left, sign & 1) * number(right, sign & 2)
    if high:
        assert mode == 0
        value //= 1 << 32
    acc = number(acc, sat)
    result = (-value if mode == 2 else value) + (-acc if mode == 1 else acc)
    if sat:
        result = min(MAX, max(-MIN, result))
    return result & MASK


class Encoding(unittest.TestCase):
    def test_words(self):
        for sm in sm50.MODELS:
            for form, word in zip(FORMS, (0x5a65030000570400, 0x3565030000070400,
                                          0x4a65030c00170400, 0x5265028c00270400,
                                          0x1268000000170400)):
                self.assertEqual(instruction(*form, 3, True, 0, form != FORMS[-1], 0, 4, sm=sm), word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                instruction('R', 5, 6, 3, True, 0, True, 0, 4, sm=sm)
        for args in [('I', 524288, 6), ('I', -524289, 6), ('R', 256, 6), ('R', 5, 256),
                     ('C', (18, 4), 6), ('Rc', 5, (2, 6)), ('C', (0, 0), (0, 4)),
                     ('R', (1, 0), 6), ('I', 0, (0, 0)), ('R', 5, 6, 4), ('R', 5, 6, 0, 2),
                     ('32i', -MIN-1, 0), ('32i', MASK+1, 0), ('32i', 1, 6), ('R', 5, 6, 0, 0, 3),
                     ('R', 5, 6, 3, 0, 0, True), ('R', 5, 6, 1, 1, 0, True),
                     ('R', 5, 6, 3, 1, 1, True), ('32i', 1, 0, 3, 1, 0, True)]:
            with self.assertRaises(ValueError):
                encode(*args)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class MultiplyAdd(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs,
                          'sm50', constants, uint_output=True)

    def test_modifiers(self):
        self.check([encode(*f, sign, high, mode) for f in FORMS for sign in range(4)
                    for high in range(2) for mode in range(1 if high else 3)])

    def test_saturation(self):
        self.check([encode(*f, 3, True, sat=True) for f in FORMS[:-1]] +
                   [encode('I', b, 6, 3, True, sat=True) for b in (-1, 0, 1, 524287)])

    def test_aliases(self):
        self.check([encode('R', b, c, 3, True, sat=sat, d=d, a=a)
                    for d, a, b, c in ((4, 4, 5, 6), (5, 4, 5, 6), (6, 4, 5, 6),
                                       (0, 4, 4, 6), (0, 4, 5, 4), (0, 4, 5, 5),
                                       (0, RZ, 5, 6), (0, 4, RZ, 6), (0, 4, 5, RZ))
                    for sat in range(2)])
        self.check([encode(*f, 3, True, sat=True, d=4, skip=True) for f in FORMS[:-1]] +
                   [encode('32i', MASK, 4, 3, True, d=4, skip=skip) for skip in (False, True)])

    def test_limits(self):
        self.check([encode(*f, 3, high, sat=sat) for high, sat in ((0, 0), (1, 0), (1, 1))
                    for f in ([('I', n, 6) for n in (-524288, -1, 0, 1, 524287)] +
                              [('C', (bank, offset), 6) for bank, offset in ((2, 0), (17, 0xfffc))] +
                              [('Rc', 5, (bank, offset)) for bank, offset in ((2, 0), (17, 0xfffc))])])
        self.check([encode('32i', n, 0, sign, high) for n in (-MIN, -1, 0, 1, MAX, MIN, MASK)
                    for sign in range(4) for high in range(2)])

    def test_random(self):
        self.check([encode(*f, sign, high) for f in FORMS for sign in range(4) for high in range(2)] +
                   [encode(*f, 3, True, sat=True) for f in FORMS[:-1]],
                   sm50.integer_vectors(3, seed=0x5a00))


if __name__ == '__main__':
    unittest.main()
