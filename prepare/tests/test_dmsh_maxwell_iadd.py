"""IADD.CC and IADD.X propagation across 32-bit limbs."""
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
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import dmsh_sm50 as sm50
import test_dmsh_maxwell_video as video

fixture = video.fixture
RZ = sm50.RZ
MASK = video.MASK
CONDITIONS = {'z': 10, 'n': 21, 'c': 22, 'v': 23}
# Only one source may be modified. Immediate constants are encoded directly.
FORMS = (('R', 5), ('C', (3, 4)), ('I', -1), ('32i', 0x80000000))
FIXED = (
    (0x5c10800000770007, 'R', 7, 0, False, True, 7, 0),
    (0x5c1008000087ff08, 'R', 8, 0, True, False, 8, RZ),
    (0x5c1180000157ff15, 'R', 21, 1, False, True, 21, RZ),
    (0x1c1fffffffd710ff, '32i', -3, 0, False, True, RZ, 16),
    (0x1c2ffffffff71b1b, '32i', -1, 0, True, False, 27, 27),
    (0x4c118000054700ff, 'C', (0, 0x150), 1, False, True, RZ, 0),
    (0x4c10080005170503, 'C', (0, 0x144), 0, True, False, 3, 5),
    (0x4c1280000027ffff, 'C', (0, 8), 2, False, True, RZ, RZ),
    (0x4c10880c0007ff10, 'C', (3, 0), 0, True, True, 16, RZ),
)
EDGES = (0, 1, 2, 0x7fffffff, 0x80000000, MASK-1, MASK)
INPUTS = [(a, b, seed) for a in EDGES for b in EDGES for seed in (0, 1, MASK, 0x80000000)]


def instruction(form, b, mod, extended, cc, d, a, *, sm=50, skip=False):
    if mod not in (0, 1, 2) or (form in ('I', '32i') and mod == 1):
        raise ValueError('unsupported modifier combination')
    op = {'R': 0x5c10, 'C': 0x4c10, 'I': 0x3810, '32i': 0x1c00}[form]
    word = sm50.instruction(sm, op, d, a, 0, invert=skip)
    if form == '32i':
        if not -(1 << 31) <= b <= MASK:
            raise ValueError('immediate out of range')
        return word | (b & MASK) << 20 | cc << 52 | extended << 53 | mod << 55
    if form == 'I':
        if not -(1 << 19) <= b < (1 << 19):
            raise ValueError('immediate out of range')
        operand = (b & 0x7ffff) << 20 | (b < 0) << 56
    else:
        if (form == 'C') != isinstance(b, tuple) or (form == 'C' and b[0] >= 18):
            raise ValueError('invalid register or buffer source')
        operand = sm50.operand_b(b)
    return word | operand | extended << 43 | cc << 47 | mod << 48


def modes(form):
    return (0, 2) if form in ('I', '32i') else (0, 1, 2)


def encode(form, b, mod, extended, sink, d=0, a=4, skip=False):
    if sink != 'sum':
        d = RZ  # The flags must survive a discarded result.
    word = instruction(form, b, mod, extended, sink != 'sum', d, a, skip=skip)
    return word, form, b, mod, extended, sink, d, a, skip


def fragment(code):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    struct.pack_into('<I', header, 18 * 4, 1)
    return bytes(header) + fixture.maxwell_pack([*code, 0xe30000000007000f])


def pixel(word, form, b, mod, extended, sink, d, a, skip):
    code = [fixture.maxwell_mov_c(a, 3, 0)] if a != RZ else []
    if form == 'R' and b not in (a, RZ):
        code.append(fixture.maxwell_mov_c(b, 3, 1))
    if extended:
        # Double the third input to supply both possible incoming C and Z values.
        code.append(fixture.maxwell_mov_c(6, 3, 2))
        code.append(instruction('R', 6, 0, False, True, RZ, 6))
    code.append(word)
    if sink == 'chain':
        code.append(instruction('R', RZ, 0, True, False, 0, RZ))
    elif sink in CONDITIONS:
        code.append(0x5098000000000000 | 7 << 39 | 7 << 16 | CONDITIONS[sink] << 8)
    elif d:
        code.append(0x5c98000000000000 | 15 << 39 | d << 20 | 7 << 16)
    return fragment(code)


def constants(words, word, form, b, *args):
    data = {('%fp_c3', 4*i): x for i, x in enumerate(words)}
    if form == 'C':
        data[f'%fp_c{b[0]}', b[1]] = words[1]
    return data


def expected(words, word, form, b, mod, extended, sink, d, a, skip):
    x = 0 if a == RZ else words[0]
    y = words[1] if form in ('R', 'C') else b & MASK
    if form == 'R':
        y = {RZ: 0, a: x}.get(b, y)
    if skip:
        assert d == a and sink == 'sum'
        return x

    def signed(u):
        return int.from_bytes(u.to_bytes(4, 'little'), 'little', signed=True)

    # Use unbounded signed subtraction with a borrow, independently of complement logic.
    cin = words[2] >> 31 if extended else 0
    if mod:
        left, right = (y, x) if mod == 2 else (x, y)
        borrow = 1-cin if extended else 0
        value = left - right - borrow
        mathematical = signed(left) - signed(right) - borrow
        carry = value >= 0
    else:
        value = x + y + cin
        mathematical = signed(x) + signed(y) + cin
        carry = value > MASK
    if sink == 'sum':
        return value & MASK
    if sink == 'chain':
        return int(carry)
    flags = {'z': value & MASK == 0 and (not extended or (2*words[2] & MASK) == 0),
             'c': carry, 'n': value & (1 << 31), 'v': not -(1 << 31) <= mathematical < (1 << 31)}
    return MASK if flags[sink] else 0


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, *args in FIXED:
            for sm in sm50.MODELS:
                self.assertEqual(instruction(*args, sm=sm), word)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                instruction('R', 5, 1, True, True, 0, 4, sm=sm)
        for form, b, mod in (('I', 1 << 19, 0), ('I', -(1 << 19) - 1, 0), ('32i', 1 << 32, 0),
                             ('R', 256, 1), ('C', (18, 0), 1), ('C', (1, 2), 0),
                             ('R', 5, 3), ('32i', 5, 1)):
            with self.assertRaises(ValueError):
                instruction(form, b, mod, False, True, 0, 4)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Add(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs, 'sm50',
                          constants, uint_output=True)

    def test_flags(self):
        self.check([encode(form, b, mod, x, sink) for form, b in FORMS for mod in modes(form)
                    for x in (False, True) for sink in ('sum', 'chain', *CONDITIONS)])

    def test_endpoints(self):
        cases = []
        for form, values in (('C', ((2, 0), (17, 0xfffc), (7, 0x8000))),
                             ('I', (0, 1, -7, -(1 << 19), (1 << 19)-1)),
                             ('32i', (0, 1, 0x7fffffff, 0x81234567, MASK))):
            cases.extend(encode(form, b, mod, x, sink) for mod in modes(form)
                         for x in (False, True) for b in values for sink in ('sum', 'chain'))
        self.check(cases, [(a, a ^ MASK, seed) for a in EDGES for seed in (0, MASK)])

    def test_register(self):
        cases = []
        for mod in modes('R'):
            for x in (False, True):
                for d, a, b in ((4, 4, 5), (5, 4, 5), (0, 4, 4), (0, 4, RZ), (0, RZ, 5)):
                    cases.append(encode('R', b, mod, x, 'sum', d, a))
                cases.append(encode('R', 5, mod, x, 'sum', 4, 4, True))
        self.check(cases)

    def test_two_limbs(self):
        def program(word, mod, carry):
            code = [fixture.maxwell_mov_c(i + 4, 3, i) for i in range(4)]
            code.append(instruction('R', 6, mod, False, True, 4, 4))
            code.append(word)
            if carry:
                code.append(instruction('R', RZ, 0, True, False, 0, RZ))
            return fragment(code)

        def reference(words, word, mod, carry):
            x = words[0] | words[1] << 32
            y = words[2] | words[3] << 32
            value = (x + y, x - y, y - x)[mod]
            if carry:
                return int(value >= 0 if mod else value >= 1 << 64)
            return value >> 32 & MASK

        cases = [((instruction('R', 7, mod, True, carry, 0, 5), mod, carry), None)
                 for mod in modes('R') for carry in (False, True)]
        inputs = [(x, y, z, w) for x in EDGES for y in EDGES for z in EDGES for w in EDGES]
        video.Video.batch(self, cases, program, reference, inputs, 'sm50', uint_output=True)

    def test_mixed_inputs(self):
        for x in (False, True):
            cases = [encode(form, b, mod, x, sink) for form, b in FORMS
                     for mod in modes(form) for sink in ('sum', 'chain')]
            self.check(cases, sm50.integer_vectors(3 if x else 2, seed=0x5c10))


if __name__ == '__main__':
    unittest.main()
