"""Half-word multiply-add, zero-product correction and extended accumulation."""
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
FORMS = (('R', 5, 6), ('I', 0xffff, 6), ('C', (3, 4), 6), ('Rc', 5, (3, 8)))
INPUTS = [(0, 0, 0), (0, MASK, 1), (MASK, 0, MASK), (MASK, MASK, MASK),
          (1, 1, MASK), (1, 1, MASK-1), (MASK, MASK, 0x1fffe), (MASK, MASK, 0x1ffff),
          (0x80008000, 0x80008000, 0), (0x7fff8000, 0x80007fff, 0x12345678),
          (0xffff0000, 0xffff, 0x80000000), (0x8000, 0x80000000, 0xdeadbeef),
          (0xdeadbeef, 0x11223344, 0x76543210), (0x10000, 0x10000, 0xffff)]
# sign and high masks use bit 0 for A and bit 1 for B.
FIXED = (
    (0x5b30019800570000, 'R', 5, 3, 0, 3, 4, True, False, False, False, 0, 0),
    (0x5b007fa800670910, 'R', 6, RZ, 0, 2, 0, False, True, False, False, 16, 9),
    (0x5b2f7f8800571805, 'R', 5, RZ, 3, 3, 3, False, False, False, False, 5, 24),
    (0x5b00ff8000c70105, 'R', 12, RZ, 0, 0, 0, False, False, False, True, 5, 1),
    (0x36047f9000170607, 'I', 1, RZ, 0, 0, 1, True, False, False, False, 7, 6),
    (0x362004c000170209, 'I', 1, 9, 0, 1, 0, False, False, True, False, 9, 2),
    (0x4e3f7f800577060b, 'C', (0, 0x15c), RZ, 3, 3, 3, False, False, False, False, 11, 6),
    (0x4f107f8000270005, 'C', (0, 8), RZ, 0, 2, 0, False, True, False, False, 5, 0),
    (0x4e00ff8005e70102, 'C', (0, 0x178), RZ, 0, 0, 0, False, False, False, True, 2, 1),
    (0x5100060006070706, 'Rc', 12, (0, 0x180), 0, 0, 0, False, False, False, False, 6, 7),
    (0x513f138006e7221d, 'Rc', 39, (0, 0x1b8), 3, 3, 3, False, False, False, False, 29, 34),
)


def instruction(form, b, c, sign, high, mode, psl, mrg, x, cc, d, a, *, sm=50, skip=False):
    if form not in ('R', 'I', 'C', 'Rc') or mode not in range(5 if form in ('R', 'I') else 4):
        raise ValueError('invalid form or addend mode')
    if (form == 'C') != isinstance(b, tuple) or (form == 'Rc') != isinstance(c, tuple):
        raise ValueError('invalid buffer position')
    if (form == 'Rc' and (psl or mrg)) or (form == 'I' and high & 2):
        raise ValueError('invalid product modifier')
    if form == 'Rc':
        b, c = c, b
    if isinstance(b, tuple) and b[0] >= 18:
        raise ValueError('invalid buffer slot')
    op = {'R': 0x5b00, 'I': 0x3600, 'C': 0x4e00, 'Rc': 0x5100}[form]
    word = sm50.instruction(sm, op, d, a, c, invert=skip)
    word |= sm50.field(b, 20, 16) if form == 'I' else sm50.operand_b(b)
    word |= sm50.field(sign, 48, 2) | mode << 50 | cc << 47
    sm50.field(high, 0, 2)
    word |= (high & 1) << 53
    if form in ('C', 'Rc'):
        return word | (high >> 1) << 52 | x << 54 | psl << 55 | mrg << 56
    return word | (high >> 1) << 35 | psl << 36 | mrg << 37 | x << 38


def encode(form, b, c, sign=0, high=0, mode=0, psl=False, mrg=False, x=False, cc=False, d=0, a=4, skip=False):
    word = instruction(form, b, c, sign, high, mode, psl, mrg, x, cc, d, a, skip=skip)
    return word, form, b, c, sign, high, mode, psl, mrg, x, cc, d, a, skip


def pixel(word, form, b, c, sign, high, mode, psl, mrg, x, cc, d, a, skip):
    mov = fixture.maxwell_mov_c
    code = []
    if x:
        # Supply carry from an independent XMAD of all three input words.
        code.extend(mov(20+i, 3, i) for i in range(3))
        code.append(instruction('R', 21, 22, 0, 0, 0, False, False, False, True, RZ, 20))
    if a != RZ:
        code.append(mov(a, 3, 0))
    if form in ('R', 'Rc') and b not in (RZ, a):
        code.append(mov(b, 3, 1))
    if form != 'Rc' and c not in (RZ, a) and not (form == 'R' and c == b):
        code.append(mov(c, 3, 2))
    code.append(word)
    if cc:
        # Consume carry with 0 * 0 + 0 + carry.
        code.append(instruction('R', RZ, RZ, 0, 0, 0, False, False, True, False, 0, RZ))
    elif d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return add.fragment(code)


def constants(words, word, form, b, c, *rest):
    data = {('%fp_c3', 4*i): v for i, v in enumerate(words)}
    for i, operand in enumerate((b, c), 1):
        if isinstance(operand, tuple):
            data[f'%fp_c{operand[0]}', operand[1]] = words[i]
    return data


def expected(words, word, form, b, c, sign, high, mode, psl, mrg, x, cc, d, a, skip):
    left = 0 if a == RZ else words[0]
    right = b if form == 'I' else words[1]
    if form in ('R', 'Rc'):
        right = {a: left, RZ: 0}.get(b, right)
    acc = {a: left, RZ: 0}.get(c, words[2])
    if form == 'R' and c == b:
        acc = right
    if skip:
        assert d == a and not cc
        return left

    def half(value, bit):
        start = 2 if high & bit else 0
        return int.from_bytes(value.to_bytes(4, 'little')[start:start+2], 'little', signed=bool(sign & bit))

    u, v = half(left, 1), half(right, 2)
    product = u*v
    if mode == 1:
        acc %= 65536
    elif mode == 2:
        acc //= 65536
    elif mode == 3 and u and v:
        acc -= ((u < 0) + (v < 0)) * 65536
    elif mode == 4:
        acc += right * 65536
    carry = x and (words[0] % 65536) * (words[1] % 65536) + words[2] > MASK
    total = ((product * (65536 if psl else 1)) & MASK) + (acc & MASK) + int(carry)
    if cc:
        return total >> 32
    if mrg:
        return (right % 65536) * 65536 + total % 65536
    return total & MASK


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, *args in FIXED:
            for sm in sm50.MODELS:
                self.assertEqual(instruction(*args, sm=sm), word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                instruction(*FIXED[0][1:], sm=sm)
        for args in [('I', 65536, 6), ('I', -1, 6), ('R', 256, 6), ('I', 2, 6, 0, 2),
                     ('C', (0, 0), 6, 0, 0, 4), ('Rc', 5, (0, 0), 0, 0, 0, True),
                     ('Rc', 5, (0, 0), 0, 0, 0, False, True), ('R', 5, 6, 0, 0, 5),
                     ('C', (18, 4), 6), ('Rc', 5, (2, 6)), ('C', (0, 0), (0, 4)),
                     ('R', (1, 0), 6), ('I', 0, (0, 0)), ('R', 5, 6, 4), ('R', 5, 6, 0, 4)]:
            with self.assertRaises(ValueError):
                encode(*args)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class MultiplyAdd(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs,
                          'sm50', constants, uint_output=True)

    def test_modifiers(self):
        for form, b, c in FORMS:
            self.check([encode(form, b, c, sign, high, mode, psl, mrg, x)
                        for sign in range(4) for high in range(2 if form == 'I' else 4)
                        for mode in range(5 if form in ('R', 'I') else 4)
                        for psl in range(1 if form == 'Rc' else 2)
                        for mrg in range(1 if form == 'Rc' else 2) for x in range(2)])

    def test_carry(self):
        self.check([encode(form, b, c, 0, high, x=x, cc=True) for form, b, c in FORMS
                    for high in range(2 if form == 'I' else 4) for x in range(2)])

    def test_aliases(self):
        self.check([encode('R', b, c, 3, 3, 3, x=x, d=d, a=a)
                    for d, a, b, c in ((4, 4, 5, 6), (5, 4, 5, 6), (6, 4, 5, 6),
                                       (0, 4, 4, 6), (0, 4, 5, 4), (0, 4, 5, 5),
                                       (0, RZ, 5, 6), (0, 4, RZ, 6), (0, 4, 5, RZ))
                    for x in range(2)])
        self.check([encode(*args, x=True, d=4, skip=True) for args in FORMS])

    def test_limits(self):
        self.check([encode(form, b, c, 3, 1, 3, x=x) for x in range(2) for form, b, c in (
            [('I', n, 6) for n in (0, 1, 32767, 32768, 65535)] +
            [('C', (bank, offset), 6) for bank, offset in ((2, 0), (17, 0xfffc))] +
            [('Rc', 5, (bank, offset)) for bank, offset in ((2, 0), (17, 0xfffc))])])

    def test_random(self):
        self.check([encode(form, b, c, sign, 1, mode, x=x) for form, b, c in FORMS
                    for mode in (0, 3) for sign in (0, 3) for x in range(2)],
                   sm50.integer_vectors(3, seed=0x5b00))


if __name__ == '__main__':
    unittest.main()
