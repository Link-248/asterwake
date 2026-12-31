"""Maxwell F16 and F32 to signed and unsigned integer conversions."""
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
ROUNDS = ('rn', 'rm', 'rp', 'rz')
FORMS = (('R', 4), ('C', (3, 0)), ('I', 0x4f800000))
FORMATS = ('u16', 's16')
EDGES = (0, 0x80000000, 0x00800000, 0x80800000, 0x3f000000, 0xbf000000, 0x3fc00000,
         0xbfc00000, 0x40200000, 0xc0200000, 0x46fffd00, 0x46fffe00, 0x46ffff00,
         0x47000000, 0xc6ffff00, 0xc7000000, 0xc7000080, 0x477ffe80, 0x477fff00,
         0x477fff80, 0x47800000, 0x4effffff, 0x4f000000, 0xcf000000, 0xcf000001,
         0x4f7fffff, 0x4f800000, 0x7f7fffff, 0xff7fffff)
INPUTS = [(x, 0, 0) for x in EDGES]


def encode(form, b, dst, rnd, d=0, skip=False, *, sm=50):
    if dst not in ('u8', 's8', 'u16', 's16', 'u32', 's32') or rnd not in ROUNDS:
        raise ValueError('unsupported conversion')
    op = {'R': 0x5cb0, 'I': 0x38b0, 'C': 0x4cb0}[form]
    fmt = 8 | {'8': 0, '16': 1, '32': 2}[dst[1:]] | (dst[0] == 's') << 4
    word = sm50.instruction(sm, op, d, fmt, 0, invert=skip)
    if form == 'I':
        if not 0 <= b <= MASK or b & 0xfff or b & 0x7f800000 == 0x7f800000:
            raise ValueError('requires a finite float immediate with twelve trailing zero bits')
        operand = ((b >> 12) & 0x7ffff) << 20 | (b >> 31) << 56
    else:
        if (form == 'C') != isinstance(b, tuple) or (form == 'C' and b[0] >= 18):
            raise ValueError('invalid register or buffer source')
        operand = sm50.operand_b(b)
    word |= operand | sm50.field(ROUNDS.index(rnd), 39, 2)
    return word, form, b, dst, rnd, d, skip


def modified(form, b, dst, rnd, mod, d=0, skip=False, *, sm=50):
    if form not in ('R', 'C') or mod not in ('abs', 'neg', 'neg_abs'):
        raise ValueError('requires a modified register or buffer source')
    word, *args = encode(form, b, dst, rnd, d, skip, sm=sm)
    word |= (mod != 'neg') << 49 | (mod != 'abs') << 45
    return word, *args, mod


def convert(form, b, dst, rnd, mod='', ftz=False, d=0, skip=False, *, sm=50):
    case = (modified(form, b, dst, rnd, mod, d, skip, sm=sm) if mod else
            encode(form, b, dst, rnd, d, skip, sm=sm))
    return case[0] | int(ftz) << 44, *case[1:]


def half_byte(form, b, dst, rnd, high, mod='', d=0, skip=False, *, sm=50):
    if form not in ('R', 'C') or dst not in ('s8', 'u8') or high not in (0, 1):
        raise ValueError('requires one half of a register or buffer and a byte destination')
    word, *args = convert(form, b, dst, rnd, mod, d=d, skip=skip, sm=sm)
    return (word & ~(3 << 10)) | 1 << 10 | high << 41, *args


def pixel(word, form, b, dst, rnd, d, skip, mod=''):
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


def narrow(bits, dst, rnd, half=False):
    # Recover the exact binary rational. Divide and round its magnitude as integers.
    mantissa, exp_bits = (10, 5) if half else (23, 8)
    exp_mask = (1 << exp_bits) - 1
    exponent = (bits >> mantissa) & exp_mask
    assert exponent != exp_mask
    negative = bool(bits >> (mantissa + exp_bits))
    significand = (bits & ((1 << mantissa) - 1)) | (int(bool(exponent)) << mantissa)
    shift = max(1, exponent) - (exp_mask >> 1) - mantissa
    divisor = 1 << max(-shift, 0)
    n, rem = divmod(significand << max(shift, 0), divisor)
    if rnd == 'rn':
        n += int(2*rem > divisor or (2*rem == divisor and n & 1))
    elif rem and ((rnd == 'rm' and negative) or (rnd == 'rp' and not negative)):
        n += 1
    n = -n if negative else n
    width = int(dst[1:])
    lo = -(1 << (width - 1)) if dst[0] == 's' else 0
    return min(max(n, lo), lo + (1 << width) - 1) & MASK


def expected(words, word, form, b, dst, rnd, d, skip, mod=''):
    if skip:
        assert form != 'R' or d == b
        return words[0]
    bits = b if form == 'I' else (0 if form == 'R' and b == RZ else words[0])
    half = ((word >> 10) & 3) == 1
    if half:
        assert not (word >> 44) & 1
        bits = (bits >> (16 * ((word >> 41) & 1))) & 0xffff
    elif (word >> 44) & 1 and (bits & 0x7fffffff) < 0x00800000:
        bits &= 0x80000000
    sign = 0x8000 if half else 0x80000000
    if mod == 'abs':
        bits &= ~sign
    elif mod == 'neg':
        bits ^= sign
    elif mod == 'neg_abs':
        bits |= sign
    return narrow(bits, dst, rnd, half)


class Encoding(unittest.TestCase):
    def test_words(self):
        for word, form, b, dst, rnd, d in (
                (0x5cb0000001371804, 'R', 19, 's8', 'rn', 4),
                (0x4cb0018006b7080c, 'C', (0, 0x1ac), 'u8', 'rz', 12),
                (0x39b000cf80071800, 'I', 0xcf800000, 's8', 'rm', 0),
                (0x5cb0000001371904, 'R', 19, 's16', 'rn', 4),
                (0x5cb0018000071a00, 'R', 0, 's32', 'rz', 0),
                (0x5cb0010000670a06, 'R', 6, 'u32', 'rp', 6),
                (0x4cb0018006b71a0c, 'C', (0, 0x1ac), 's32', 'rz', 12),
                (0x39b000cf80071900, 'I', 0xcf800000, 's16', 'rm', 0)):
            for sm in sm50.MODELS:
                self.assertEqual(encode(form, b, dst, rnd, d, sm=sm)[0], word)
            for sm in (35, 70, 86):
                with self.assertRaises(ValueError):
                    encode(form, b, dst, rnd, d, sm=sm)
        for args in (('I', 1), ('I', -4096), ('I', 1 << 32), ('I', 0x7f800000),
                     ('I', 0xffc00000), ('C', (18, 0)), ('C', (0, 2)), ('R', 256)):
            with self.assertRaises(ValueError):
                encode(*args, 'u16', 'rn')
        for args in (('s4', 'rn'), ('s64', 'rn'), ('s16', 'ri')):
            with self.assertRaises(ValueError):
                encode('R', 1, *args)

    def test_halves(self):
        for sm in sm50.MODELS:
            self.assertEqual(half_byte('R', 19, 's8', 'rn', 0, d=4, sm=sm)[0], 0x5cb0000001371404)
            self.assertEqual(half_byte('C', (3, 0), 'u8', 'rz', 1, sm=sm)[0], 0x4cb0038c00070400)
        for sm in (35, 70, 86):
            with self.assertRaises(ValueError):
                half_byte('R', 19, 's8', 'rn', 1, sm=sm)
        for form, high in (('I', 0), ('R', 2)):
            with self.assertRaises(ValueError):
                half_byte(form, 0, 'u8', 'rn', high)
        for high, answer in ((0, -2), (1, 127)):
            self.assertEqual(expected((0x7bffbe00,), *half_byte('R', 4, 's8', 'rn', high)), answer & MASK)

    def test_modifiers(self):
        self.assertEqual(modified('R', 18, 's32', 'rz', 'neg', 21)[0], 0x5cb0218001271a15)
        self.assertEqual(modified('C', (3, 0), 's8', 'rm', 'neg_abs')[0], 0x4cb2208c00071800)
        with self.assertRaises(ValueError):
            modified('I', 0, 's8', 'rp', 'neg')
        with self.assertRaises(ValueError):
            modified('R', 0, 's8', 'rp', 'abs', sm=86)
        for mod, want in (('abs', 2), ('neg', -1), ('neg_abs', -1)):
            case = modified('C', (3, 0), 's8', 'rp', mod)
            self.assertEqual(expected((0x3fc00000,), *case), want & MASK)

    def test_extrema(self):
        self.assertEqual(convert('R', 18, 'u32', 'rz', ftz=True, d=18)[0], 0x5cb0118001270a12)
        self.assertEqual(convert('R', 27, 'u32', 'rz', 'abs', True, 28)[0], 0x5cb2118001b70a1c)
        for x, signed, unsigned in (
                (0x4effffff, 0x7fffff80, 0x7fffff80), (0x4f000000, 0x7fffffff, 0x80000000),
                (0xcf000001, 0x80000000, 0), (0x4f7fffff, 0x7fffffff, 0xffffff00),
                (0x4f800000, 0x7fffffff, MASK), (0xff7fffff, 0x80000000, 0)):
            for rnd in ROUNDS:
                self.assertEqual(narrow(x, 's32', rnd), signed)
                self.assertEqual(narrow(x, 'u32', rnd), unsigned)
        for x, rnd, want in ((1, 'rp', 1), (0x807fffff, 'rm', MASK)):
            for ftz in (False, True):
                case = convert('R', 4, 's32', rnd, ftz=ftz)
                self.assertEqual(expected((x,), *case), 0 if ftz else want)

    def test_reference(self):
        for bits, dst, result in (
                (0xc3008000, 's8', (-128,)*4), (0x42fd0000, 's8', (126, 126, 127, 126)),
                (0x437e8000, 'u8', (254, 254, 255, 254)), (0x43800000, 'u8', (255,)*4),
                (0x3f000000, 's16', (0, 0, 1, 0)), (0xbfc00000, 's16', (-2, -2, -1, -1)),
                (0x40200000, 'u16', (2, 2, 3, 2)), (0x46fffd00, 's16', (32766, 32766, 32767, 32766)),
                (0x477ffe80, 'u16', (65534, 65534, 65535, 65534)),
                (0x7f7fffff, 'u16', (65535,)*4), (0xff7fffff, 'u16', (0,)*4),
                (0x4f000000, 's16', (32767,)*4), (0xcf000001, 's16', (-32768,)*4)):
            self.assertEqual(tuple(narrow(bits, dst, r) for r in ROUNDS), tuple(x & MASK for x in result))


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Convert(unittest.TestCase):
    def check(self, cases, inputs=INPUTS):
        video.Video.batch(self, [(case, None) for case in cases], pixel, expected, inputs, 'sm50',
                          constants, uint_output=True)

    def test_half_byte(self):
        # Pack distinct values to detect swapped halves, including subnormals and ties.
        halves = (0, 0x8000, 1, 0x8001, 0x03ff, 0x8400, 0x3800, 0xbe00, 0x4100, 0xc100,
                  0x57e8, 0x57f8, 0x5800, 0xd808, 0x5bf4, 0x5bfc, 0x5c00, 0x7bff, 0xfbff)
        inputs = [(a | b << 16, 0, 0) for a, b in zip(halves, halves[7:] + halves[:7])]
        for form, b in FORMS[:2]:
            for high in (0, 1):
                self.check([half_byte(form, b, dst, rnd, high, mod, d=4)
                            for dst in ('s8', 'u8') for rnd in ROUNDS
                            for mod in ('', 'abs', 'neg', 'neg_abs')], inputs)
                self.check([half_byte(form, b, 's8', 'rm', high, d=4, skip=True)], inputs)
        self.check([half_byte('C', (17, 0xfffc), 's8', 'rp', 1),
                    half_byte('R', RZ, 'u8', 'rm', 0)], inputs)

    def test_half_producer(self):
        def packed(word, *_):
            # F2F.F16.F32 R0, R0 followed immediately by the integer conversion.
            return add.fragment([fixture.maxwell_mov_c(0, 3, 0), 0x5ca8000000070900, word])

        # Each pair straddles a boundary in FP32 but rounds to one shared half.
        rounded = {0x3effffff: 0x3800, 0x3f000001: 0x3800,
                   0x3f7fffff: 0x3c00, 0x3f800001: 0x3c00,
                   0xbf7fffff: 0xbc00, 0xbf800001: 0xbc00}

        def reference(words, *case):
            return expected((rounded[words[0]],), *case)

        cases = [(half_byte('R', 0, dst, rnd, 0), None) for dst in ('s8', 'u8') for rnd in ROUNDS]
        video.Video.batch(self, cases, packed, reference, [(x, 0, 0) for x in rounded],
                          'sm50', constants, uint_output=True)

    def test_flush_before_rounding(self):
        # Model flush at FAbs or direct half-precision floor/ceil, including signed zero.
        for form, b in FORMS[:2]:
            cases = [(convert(form, b, 's32', 'rm', 'neg_abs', ftz), None) for ftz in (False, True)]
            inputs = [(x | sign,) for sign in (0, 1 << 31) for x in (0, 1, 0x7fffff, 0x800000)]
            video.Video.batch(self, cases, pixel, expected, inputs, 'sm50', constants,
                              uint_output=True, precision_loss='single')
            cases = [(half_byte(form, b, dst, rnd, high), None)
                     for dst, rnd in (('s8', 'rm'), ('s8', 'rp'), ('u8', 'rp')) for high in (0, 1)]
            inputs = [(x | x << 16,) for x in (0, 1, 0x3ff, 0x400, 0x8000, 0x8001, 0x83ff, 0x8400)]
            video.Video.batch(self, cases, pixel, expected, inputs, 'sm50', constants,
                              uint_output=True, precision_loss='half')

    def test_truncating_pack(self):
        def packed(word, *_):
            return add.fragment([fixture.maxwell_mov_c(0, 3, 0), 0x5ca8000000070900, word])

        # Includes half-way ties to even on both sides of the nearest byte boundary.
        rounded = {0x3f7fffff: 0x3c00, 0xbf7fffff: 0xbc00, 0x3f001000: 0x3800,
                   0x3f001001: 0x3801, 0x3fbff000: 0x3e00, 0x3fc01000: 0x3e00}

        def reference(words, *case):
            return expected((rounded[words[0]],), *case)

        cases = [(half_byte('R', 0, dst, rnd, 0), None) for dst in ('s8', 'u8') for rnd in ROUNDS]
        video.Video.batch(self, cases, packed, reference, [(x,) for x in rounded], 'sm50', constants,
                          uint_output=True, precision_loss='pack')

    def test_bytes(self):
        # Byte endpoints, halfway, aliases and the inverted predicate with a live destination.
        inputs = INPUTS + [(x, 0, 0) for x in (
            0xc3010000, 0xc3008000, 0xc3000000, 0xc2ff0000, 0xc2fd0000,
            0x42fd0000, 0x42fe0000, 0x42ff0000, 0x43000000,
            0x437e8000, 0x437f0000, 0x437f8000, 0x43800000)]
        for form, b in FORMS:
            self.check([encode(form, b, dst, rnd, d=4, skip=skip)
                        for dst in ('s8', 'u8') for rnd in ROUNDS for skip in (False, True)], inputs)
        self.check([encode('I', b, dst, rnd) for b in (0xbfc00000, 0x42fd0000, 0x437e8000, 0xc3010000)
                    for dst in ('s8', 'u8') for rnd in ROUNDS], INPUTS[:1])

    def test_modified_narrow(self):
        inputs = INPUTS + [(x, 0, 0) for x in (0xc3010000, 0x42fd0000, 0x43000000, 0xc3800000)]
        for form, b in FORMS[:2]:
            self.check([modified(form, b, dst, rnd, mod, d=4)
                        for dst in ('s8', 'u8', 's16', 'u16') for rnd in ROUNDS
                        for mod in ('abs', 'neg', 'neg_abs')], inputs)
            self.check([modified(form, b, 's8', 'rn', mod, d=4, skip=True)
                        for mod in ('abs', 'neg', 'neg_abs')], inputs)

    def test_nonpositive_word(self):
        inputs = INPUTS + [(x, 0, 0) for x in (
            0xceffffff, 0x4f000001, 0x4f800001, 1, 0x007fffff, 0x80000001, 0x807fffff)]
        for form, b in FORMS[:2]:
            for ftz in (False, True):
                self.check([convert(form, b, dst, rnd, 'neg_abs', ftz, d=4)
                            for dst in ('s32', 'u32') for rnd in ROUNDS], inputs)
            self.check([convert(form, b, dst, 'rz', 'neg_abs', True, d=4, skip=True)
                        for dst in ('s32', 'u32')], inputs)

    def test_full_immediate(self):
        for ftz in (False, True):
            self.check([convert('I', b, dst, rnd, ftz=ftz)
                        for b in (0x4f000000, 0xcf001000, 0x4f800000, 0xff7ff000,
                                  0x4efff000, 0x4f7ff000, 0x3fc00000, 0xbfc00000, 0x1000, 0x80001000)
                        for dst in ('s32', 'u32') for rnd in ROUNDS], INPUTS[:1])

    def test_narrow_ftz(self):
        inputs = INPUTS + [(x, 0, 0) for x in (1, 0x007fffff, 0x80000001, 0x807fffff)]
        for form, b in FORMS[:2]:
            self.check([convert(form, b, dst, rnd, mod, ftz=True)
                        for dst in ('s8', 'u8', 's16', 'u16') for rnd in ROUNDS
                        for mod in ('', 'abs', 'neg', 'neg_abs')], inputs)
        self.check([convert('I', b, dst, rnd, ftz=True)
                    for b in (0x1000, 0x80001000, 0x4f800000, 0xcf001000, 0x3fc00000)
                    for dst in ('s8', 'u8', 's16', 'u16') for rnd in ROUNDS], INPUTS[:1])

    def test_formats(self):
        self.check([encode(f, b, dst, rnd) for f, b in FORMS for dst in FORMATS for rnd in ROUNDS])

    def test_operands(self):
        for form, values in (('I', (0x7f7ff000, 0xff7ff000, 0x4f000000, 0xcf800000,
                                    0x3fc00000, 0xc0200000, 0x80000000, 0)),
                             ('C', ((17, 0xfffc), (2, 0), (4, 0x8000))), ('R', (RZ,))):
            self.check([encode(form, b, dst, rnd) for b in values for dst in FORMATS for rnd in ROUNDS])

    def test_aliases(self):
        self.check([encode(form, b, dst, rnd, d=4, skip=skip) for form, b in FORMS
                    for dst in FORMATS for rnd in ROUNDS for skip in (False, True)])

    def test_random(self):
        inputs = [(x,) for x, in sm50.integer_vectors(1, seed=0x5cb0) if 0 < (x >> 23 & 255) < 255]
        self.check([encode(f, b, dst, rnd) for f, b in FORMS[:2] for dst in FORMATS for rnd in ROUNDS],
                   inputs)


if __name__ == '__main__':
    unittest.main()
