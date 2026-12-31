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
# SPDX-License-Identifier: MIT

"""Maxwell register, predicate, logic, multiply, video and half comparison rules, checked on values at the fragment output."""
import itertools
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_sm50 import integer_vectors
from test_dmsh_maxwell_iadd import fragment
import test_dmsh_maxwell_video as video
from test_dmsh_maxwell_video import MASK
from spv_mesh_run import ext1, r32
import test_dmsh_indexed_interp as fixture

PT, RZ = 7, 255
FLOATS = (0, 0x80000000, 0x3f800000, 0xbf800000, 0x40490fdb, 0xc2280000, 0x00800000, 0x7f7fffff)


def signed(x, bits=32):
    x &= (1 << bits) - 1
    return x - (1 << bits) if x >> bits - 1 else x


def word(op, d=0, a=4, *fields):
    v = op << 48 | PT << 16 | a << 8 | d
    for pos, size, value in fields:
        assert 0 <= value < 1 << size, (pos, size, value)
        v |= value << pos
    return v


def i20(value):
    """The signed 20-bit immediate: bits 20..38 and its sign at 56."""
    assert -(1 << 19) <= value < 1 << 19
    return (20, 19, value & 0x7ffff), (56, 1, value >> 19 & 1)


def shader(*code):
    """R4, R5, R6, R7 = c3's first words; the code leaves its result in R0."""
    return fragment([fixture.maxwell_mov_c(4 + i, 3, i) for i in range(4)] + list(code))


def unpack_predicates(reg):
    """P0..P6 = the low bits of a register, through ISETP.NE on a shifted mask, independent of R2P."""
    code = []
    for i in range(7):
        code.append(word(0x3840, 9, reg, *i20(1 << i), (48, 3, PT)))                                   # LOP.AND R9, reg, 1 << i
        code.append(word(0x3660, 7 | i << 3, 9, (20, 19, 0), (39, 3, PT), (49, 3, 5)))     # ISETP.NE.AND Pi, PT, R9, 0, PT
    return code


def select(pred, d=0):
    """Rd = pred ? 1 : 0"""
    return [word(0x0100, 8, 0, (20, 32, 1)), word(0x5ca0, d, 8, (20, 8, RZ), (39, 3, pred))]


def bits_of(value, i):
    return value >> i & 1


# R0 = NaN ? all ones : R0, on the bits: the payload of a NaN result is free
CANONICAL = [word(0x0400, 9, 0, (20, 32, 0x7fffffff)), word(0x0100, 10, 0, (20, 32, 0x7f800000)),
             word(0x5b60, 7, 9, (20, 8, 10), (39, 3, PT), (49, 3, 4)),   # P0 = the magnitude is above infinity's
             word(0x0100, 10, 0, (20, 32, 0xffffffff)), word(0x5ca0, 0, 10, (20, 8, 0), (39, 3, 0))]


def boolean(op, a, b):
    return (a & b, a | b, a ^ b)[op]


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Checks(unittest.TestCase):
    def check(self, cases, reference, vectors):
        """cases: (instruction words, arguments of reference); every case runs on every vector."""
        cases = list(cases)
        video.Video.batch(self, [((code, args), None) for code, args in cases], lambda code, args: shader(*code),
                  lambda w, code, args: reference(w, *args) & MASK, vectors, uint_output=True)


class Rules(Checks):
    def test_mov(self):
        self.check([([word(0x5c98, 0, 0, (20, 8, 5), (39, 4, 15))], ()),
                    ([word(0x4c98, 0, 0, (20, 14, 1), (34, 5, 3), (39, 4, 15))], ())], lambda w: w[1], integer_vectors(4, seed=1)[:16])
        values = (0, 1, 0x7ffff, -1, -2, -(1 << 19), 0x12345)
        self.check([([word(0x3898, 0, 0, *i20(v), (39, 4, 15))], (v,)) for v in values], lambda w, v: v, [(0, 0, 0, 0)])
        self.check([([word(0x0100, 0, 0, (20, 32, v), (12, 4, 15))], (v,)) for v in (0, 1, MASK, 0x80000000, 0xdeadbeef)],
                   lambda w, v: v, [(0, 0, 0, 0)])

    def test_sel(self):
        forms = [(0x5ca0, ((20, 8, 5),), None), (0x4ca0, ((20, 14, 1), (34, 5, 3)), None), (0x38a0, i20(-77), -77)]
        cases = [(unpack_predicates(6) + [word(op, 0, 4, *b, (39, 3, p), (42, 1, inv))], (imm, p, inv))
                 for (op, b, imm), p, inv in itertools.product(forms, (0, 3, 6, PT), (0, 1))]
        self.check(cases, lambda w, imm, p, inv: w[0] if (bits_of(w[2], p) if p < 7 else 1) ^ inv else (w[1] if imm is None else imm),
                   integer_vectors(4, seed=2)[:24])

    def test_lop3(self):
        def reference(w, table, imm=None):
            b = w[1] if imm is None else imm & MASK
            r = 0
            for i in range(8):
                x, y, z = (v if i >> n & 1 else ~v for v, n in ((w[0], 2), (b, 1), (w[2], 0)))
                r |= x & y & z if table >> i & 1 else 0
            return r

        cases = [([word(0x5be0, 0, 4, (20, 8, 5), (28, 8, t), (39, 8, 6), (48, 3, PT))], (t,)) for t in range(256)]
        some = (0x00, 0x1b, 0x80, 0x96, 0xe8, 0xff)
        cases += [([word(0x0200, 0, 4, (20, 14, 1), (34, 5, 3), (39, 8, 6), (48, 8, t))], (t,)) for t in some]
        cases += [([word(0x3c00, 0, 4, *i20(v), (39, 8, 6), (48, 8, t))], (t, v)) for t in some for v in (-3, 0x7ff)]
        self.check(cases, reference, integer_vectors(4, seed=3)[:12])

    def test_lop3_predicate(self):
        cases = [([word(0x5be0, 10, 4, (20, 8, 5), (28, 8, 0xc0), (36, 2, op), (39, 8, 6), (48, 3, 2))] + select(2), (op,)) for op in range(4)]
        self.check(cases, lambda w, op: (0, 1, w[0] & w[1] == 0, w[0] & w[1] != 0)[op],
                   integer_vectors(4, seed=4)[:24] + [(1, 2, 0, 0), (0, 0, 0, 0)])

    def test_imul(self):
        def reference(w, sa, sb, high, imm=None):
            b = w[1] if imm is None else imm & MASK
            r = (signed(w[0]) if sa else w[0]) * (signed(b) if sb else b)
            return r >> 32 if high else r

        flags = list(itertools.product((0, 1), repeat=3))
        cases = [([word(op, 0, 4, *b, (39, 1, h), (40, 1, sa), (41, 1, sb))], (sa, sb, h) + ((imm,) if imm else ()))
                 for sa, sb, h in flags
                 for op, b, imm in ((0x5c38, ((20, 8, 5),), None), (0x4c38, ((20, 14, 1), (34, 5, 3)), None), (0x3838, i20(-70000), -70000))]
        cases += [([word(0x1f00, 0, 4, (20, 32, v), (53, 1, h), (54, 1, sa), (55, 1, sb))], (sa, sb, h, v))
                  for sa, sb, h in flags for v in (3, 0x89abcdef)]
        self.check(cases, reference, integer_vectors(4, seed=5)[:24])

    def test_predicate_registers(self):
        """P2R packs P0..P6 into a byte of Ra under a mask; R2P does the reverse. The flags' form has four bits: Z, S, C, O."""
        def p2r(w, byte, mask, flags=False):
            m = (w[1] if mask is None else mask) & 0xff
            m <<= byte * 8
            return w[0] & ~m | (w[2] & 0x7f) << byte * 8 & m

        cases = [(unpack_predicates(6) + [word(op, 0, 4, *b, (41, 2, byte))], (byte, m)) for byte in range(4)
                 for op, b, m in ((0x5ce8, ((20, 8, 5),), None), (0x4ce8, ((20, 14, 1), (34, 5, 3)), None), (0x38e8, i20(0x7f), 0x7f), (0x38e8, i20(0x15), 0x15))]
        self.check(cases, p2r, integer_vectors(4, seed=6)[:16])

        def r2p(w, byte, mask, pred):
            m = w[1] if mask is None else mask
            return bits_of(w[0], byte * 8 + pred) if bits_of(m, pred) else bits_of(w[2], pred)

        cases = [(unpack_predicates(6) + [word(op, 0, 4, *b, (41, 2, byte))] + select(p), (byte, m, p)) for byte in range(4) for p in (0, 4, 6)
                 for op, b, m in ((0x5cf0, ((20, 8, 5),), None), (0x4cf0, ((20, 14, 1), (34, 5, 3)), None), (0x38f0, i20(0x15), 0x15))]
        self.check(cases, r2p, integer_vectors(4, seed=7)[:16])

    def test_pset(self):
        vectors = [(0, 0, n, 0) for n in range(8)]

        def value(w, ab, c, na, nb, nc, inverse=0):
            a, b, p = (bits_of(w[2], i) ^ n for i, n in enumerate((na, nb, nc)))
            return boolean(c, boolean(ab, a ^ inverse, b), p)   # PSETP's second result inverts the first source (Mesa NAK, checked on hardware)

        combos = list(itertools.product(range(3), range(3), (0, 1), (0, 1), (0, 1)))
        fields = lambda ab, c, na, nb, nc: ((12, 3, 0), (15, 1, na), (24, 2, ab), (29, 3, 1), (32, 1, nb), (39, 3, 2), (42, 1, nc), (45, 2, c))
        self.check([(unpack_predicates(6) + [word(0x5088, 0, 0, *fields(*k), (44, 1, bf))], (bf,) + k) for k in combos for bf in (0, 1)],
                   lambda w, bf, *k: (0x3f800000 if bf else MASK) if value(w, *k) else 0, vectors)
        self.check([(unpack_predicates(6) + [word(0x5090, 3 << 3 | 4, 0, *fields(*k))] + select(3 + inv), k + (inv,)) for k in combos for inv in (0, 1)],
                   lambda w, *k: value(w, *k), vectors)

    def test_cset(self):
        """Condition codes of a 32-bit addition: Z, S, C and O of R4 + R5."""
        add = word(0x5c10, 9, 4, (20, 8, 5), (47, 1, 1))   # IADD.CC

        def condition(w, cc):
            r = (w[0] + w[1]) & MASK
            z, s, c = r == 0, bool(r >> 31), w[0] + w[1] > MASK
            o = signed(w[0]) + signed(w[1]) != signed(r)
            return {0: False, 1: (s and not z) != o, 2: z and not s, 3: s != (z or o), 4: not (s != o or z), 5: not z, 6: s == o, 7: not (s and z),
                    8: s and z, 9: s != o, 10: z, 11: s != o or z, 12: (not s) != (o or z), 13: s or not z, 14: (not s or z) != o, 15: True,
                    16: not o, 17: not c, 18: not s, 19: z or not c, 20: c and not z, 21: s, 22: c, 23: o, 30: s or z, 31: not (s or z)}[cc]

        codes = (*range(24), 30, 31)
        vectors = integer_vectors(4, seed=8)[:24] + [(1, MASK, 0, 0), (0, 0, 0, 0), (0x7fffffff, 1, 0, 0), (0x80000000, 0x80000000, 0, 0)]
        self.check([([add, word(0x5098, 0, cc, (39, 3, PT), (44, 1, bf))], (cc, bf)) for cc in codes for bf in (0, 1)],
                   lambda w, cc, bf: (0x3f800000 if bf else MASK) if condition(w, cc) else 0, vectors)
        self.check([([add] + unpack_predicates(6) + [word(0x50a0, 3 << 3 | 4, cc, (39, 3, 1), (42, 1, 1), (45, 2, op))] + select(3 + inv), (cc, op, inv))
                    for cc in codes for op in range(3) for inv in (0, 1)],
                   lambda w, cc, op, inv: boolean(op, condition(w, cc) ^ inv, 1 - bits_of(w[2], 1)), vectors[:12] + vectors[-4:])

    def test_cset_writes_codes(self):
        """CSET.CC and PSET.CC write Z and S of their result, which a following CSET reads."""
        read = lambda cc: word(0x5098, 0, cc, (39, 3, PT))
        self.check([(unpack_predicates(6) + [word(0x5088, 9, 0, (12, 3, 0), (29, 3, PT), (39, 3, PT), (47, 1, 1)),
                                             word(0x5098, 10, 5, (39, 3, 1), (47, 1, 1)), read(cc)], (cc,)) for cc in (5, 10)],
                   lambda w, cc: MASK if (cc == 5) == bool(w[2] & 3 == 3) else 0, [(0, 0, n, 0) for n in range(4)])


class FloatRules(Checks):
    INF, NAN, ONE = 0x7f800000, 0x7fc00000, 0x3f800000
    WORDS = [(0x40490fdb, 0xc2280000, 0x3e800000, 0), (0xbf800000, 0x3f000000, 0x40000000, 0), (0, INF, 0x3f000000, 0), (0x80000000, NAN, 0x3e800000, 0),
             (INF, 0, 0xbf000000, 0), (NAN, 0x80000000, 0x40000000, 0), (INF, ONE, 0x3e800000, 0), (0x3e000000, 0x3f000000, 0x3e800000, 0)]

    @staticmethod
    def value(fmz, sat, a, b, c=0):
        """a * b + c as binary32: with FMZ a zero factor makes the product zero; saturation sends NaN to 0."""
        zero = fmz and (a & 0x7fffffff == 0 or b & 0x7fffffff == 0)
        r = c if zero else ext1('Fma', [a, b, c]) if c else r32(single(a) * single(b))
        r = ext1('NClamp', [r, 0, 0x3f800000]) if sat else r
        return MASK if r & 0x7fffffff > 0x7f800000 else r

    def compare(self, cases, reference):
        self.check([(code + CANONICAL, args) for code, args in cases], reference, self.WORDS)

    def test_fmul(self):
        flags = list(itertools.product((0, 1, 2), (0, 1), (0, 1)))
        cases = [([word(op, 0, 4, *b, (44, 2, fmz), (48, 1, neg), (50, 1, sat))], (fmz, sat, neg, imm)) for fmz, sat, neg in flags
                 for op, b, imm in ((0x5c68, ((20, 8, 5),), None), (0x4c68, ((20, 14, 1), (34, 5, 3)), None), (0x3868, i20(0), 0))]
        self.compare(cases, lambda w, fmz, sat, neg, imm: self.value(fmz == 2, sat, w[0], (w[1] if imm is None else imm) ^ neg << 31))
        cases = [([word(0x1e00, 0, 4, (20, 32, imm), (53, 2, fmz), (55, 1, sat))], (fmz, sat, imm)) for fmz in range(3) for sat in (0, 1) for imm in (0, self.INF, 0x40200001)]
        self.compare(cases, lambda w, fmz, sat, imm: self.value(fmz == 2, sat, w[0], imm))

    def test_ffma(self):
        cases = [([word(op, 0, 4, *f, (48, 1, na), (49, 1, nc), (50, 1, sat), (53, 2, fmz))], (fmz, sat, na, nc)) for fmz, sat, na, nc in itertools.product((0, 1, 2), (0, 1), (0, 1), (0, 1))
                 for op, f in ((0x5980, ((20, 8, 5), (39, 8, 6))), (0x4980, ((20, 14, 1), (34, 5, 3), (39, 8, 6))), (0x5180, ((39, 8, 5), (20, 14, 2), (34, 5, 3))))]
        self.compare(cases, lambda w, fmz, sat, na, nc: self.value(fmz == 2, sat, w[0], w[1] ^ na << 31, w[2] ^ nc << 31))
        cases = [([word(0x0c00, 6, 4, (20, 32, imm), (53, 2, fmz), (55, 1, sat), (56, 1, na), (57, 1, nc)), word(0x5c98, 0, 0, (20, 8, 6), (39, 4, 15))], (fmz, sat, na, nc, imm))
                 for fmz, sat, na, nc in itertools.product((0, 1, 2), (0, 1), (0, 1), (0, 1)) for imm in (0, self.INF, 0x40200001)]
        self.compare(cases, lambda w, fmz, sat, na, nc, imm: self.value(fmz == 2, sat, w[0], imm ^ na << 31, w[2] ^ nc << 31))


LANES = (*range(7), *range(8, 15))
VIDEO = [(0x807f8021, 0x6ac5abed, 0x4687d561, 0), (0x7fee4567, 0x4f273105, 0xaa440127, 0), (MASK, MASK, MASK, 0), (0x80000000, MASK, 0x7fffffff, 0),
         (MASK, 0x80000000, 0x80000000, 0), (0x7fffffff, 1, MASK, 0), (MASK, 5, 0, 0), (5, MASK, 0, 0), (10, 1, 3, 0), (0x7f, 0x80, 0x87654321, 0), (0, 0, 0x12345678, 0)]


def lane(value, n):
    i = n & 7
    v, bits = (value >> i * 8 & 0xff, 8) if i < 4 else (value >> (i - 4) * 16 & 0xffff, 16) if i < 6 else (value, 32)
    return signed(v, bits) if n >= 8 else v


def clamp(value, low, high):
    return max(low, min(high, value))


def video_fields(a, b, imm=None):
    lanes = (36, 3, a & 7), (48, 1, a >> 3), (49, 1, b >> 3), (39, 8, 6)
    return lanes + (((20, 16, imm & 0xffff),) if imm is not None else ((20, 8, 5), (28, 3, b & 7), (50, 1, 1)))


class VideoRules(Checks):
    def test_vmad(self):
        """PTX vmad: ta * tb, one operand negated or one added, shifted right by 0, 7 or 15, saturated to the sign the operands give it."""
        def reference(w, a, b, avg, scale, sat, imm=None):
            x = lane(w[0], a)
            y = lane(w[1], b) if imm is None else imm if b >= 8 else imm & 0xffff
            is_signed = a >= 8 or b >= 8 or avg in (1, 2)
            c = signed(w[2]) if is_signed else w[2]
            r = (x * y * (-1 if avg == 2 else 1) + (-c if avg == 1 else c) + (avg == 3)) >> (0, 7, 15)[scale]
            return clamp(r, -(1 << 31), (1 << 31) - 1) if sat and is_signed else clamp(r, 0, MASK) if sat else r

        def code(a, b, avg, scale, sat, imm=None):
            return [word(0x5f00, 0, 4, *video_fields(a, b, imm), (51, 2, scale), (53, 2, avg), (55, 1, sat))]

        modes = list(itertools.product(range(4), range(3), (0, 1)))
        some = [(6, 6), (14, 14), (6, 14), (12, 1), (4, 5)]
        cases = [(a, b, *m) for (a, b), m in itertools.product(some, modes)] + [(a, b, 0, 0, 0) for a in LANES for b in LANES[a % 3::3]]
        cases += [(14, 14, *m, -300) for m in modes] + [(4, 6, *m, -300) for m in modes[::5]]
        for i in range(0, len(cases), 96):
            self.check([(code(*c), c) for c in cases[i:i+96]], reference, VIDEO)

    def test_vmnmx(self):
        """PTX vmin / vmax: the smaller or larger of two lanes as integers, saturated to the destination's type, then the secondary operation."""
        def reference(w, a, b, maximum, dsigned, sat, op, imm=None):
            x = lane(w[0], a)
            y = lane(w[1], b) if imm is None else imm if b >= 8 else imm & 0xffff
            r = max(x, y) if maximum else min(x, y)
            bits = 16 if op < 2 else 8 if op < 4 else 32
            if sat:
                bound = 1 << bits - dsigned
                r = clamp(r, -bound if dsigned else 0, bound - 1)
            if op < 4:
                pos, field = (16, 0, 0, 16)[op], (1 << bits) - 1
                return w[2] & ~(field << pos) | (r & field) << pos
            c = signed(w[2]) if dsigned else w[2]
            return (r + c, min(r, c), max(r, c), r)[op - 4]

        def code(a, b, maximum, dsigned, sat, op, imm=None):
            return [word(0x3a00, 0, 4, *video_fields(a, b, imm), (51, 3, op), (54, 1, dsigned), (55, 1, sat), (56, 1, maximum))]

        some = [(14, 14), (6, 14), (12, 1)]
        cases = [(a, b, *m) for (a, b), m in itertools.product(some, itertools.product((0, 1), (0, 1), (0, 1), range(8)))]
        cases += [(a, b, m, 1, 0, 7) for a in LANES for b in LANES[a % 3::3] for m in (0, 1)]
        cases += [(a, b, m, 1, 0, 7, -300) for a in (6, 14, 4) for b in (6, 14) for m in (0, 1)]
        for i in range(0, len(cases), 96):
            self.check([(code(*c), c) for c in cases[i:i+96]], reference, VIDEO)


def half(bits):
    return struct.unpack('<e', struct.pack('<H', bits))[0]


def single(bits):
    return struct.unpack('<f', struct.pack('<I', bits))[0]


class HalfRules(Checks):
    HALVES = [(0x3c004000, 0x40003c00, 5, 0), (0x3c003c00, 0xbc003c00, 2, 0), (0x3f800000, 0x3f800000, 7, 0), (0xc000c200, 0x4200c000, 0, 0), (0, 0x80000000, 1, 0)]

    @staticmethod
    def pair(value, swizzle, absolute, negative):
        lo, hi = half(value & 0xffff), half(value >> 16)
        pair = ((lo, hi), (single(value),) * 2, (lo, lo), (hi, hi))[swizzle]
        return [(-1 if negative else 1) * (abs(v) if absolute else v) for v in pair]

    @staticmethod
    def compare(cmp, a, b):   # no NaN in the vectors: the ordered and unordered forms agree
        return (False, a < b, a == b, a <= b, a > b, a != b, a >= b, True, False)[cmp & 7 if cmp not in (8, 15) else (8 if cmp == 8 else 7)]

    def fields(self, form, cmp, swa, swb, absolute, negative, mode, flag, imm=None):
        common = (39, 3, 1), (45, 2, mode), (47, 2, swa), (44, 1, absolute), (43, 1, negative)
        if form == 'r':
            return common + ((20, 8, 5), (28, 2, swb), (35, 4, cmp), (49, 1, flag))
        if form == 'c':
            return common + ((20, 14, 1), (34, 5, 3), (49, 4, cmp), (53, 1, flag))
        h0, h1 = imm
        return common + ((20, 10, h0), (30, 9, h1 & 0x1ff), (56, 1, h1 >> 9), (49, 4, cmp), (53, 1, flag))

    def test_half_comparisons(self):
        imm = (0x3c00 >> 6, 0xc000 >> 6)   # 1, -2
        combos = [(f, c, swa, swb, ab, ng, mode, flag) for f in 'rci' for c in (*range(9), 9, 12, 14, 15)
                  for swa, swb, ab, ng, mode, flag in ((0, 0, 0, 0, 0, 0), (0, 2, 1, 0, 1, 1), (3, 0, 0, 1, 2, 0), (1, 1, 0, 0, 0, 1))]

        def lanes(w, f, c, swa, swb, ab, ng):
            a = self.pair(w[0], swa, ab, ng)
            b = self.pair(w[1], swb if f == 'r' else 1, 0, 0) if f != 'i' else [half(v << 6) for v in imm]
            return [self.compare(c, x, y) for x, y in zip(a, b, strict=True)]

        def hset2(w, f, c, swa, swb, ab, ng, mode, flag):
            r = [boolean(mode, x, bits_of(w[2], 1)) for x in lanes(w, f, c, swa, swb, ab, ng)]
            one = 0x3c00 if flag else 0xffff
            return (one if r[0] else 0) | (one if r[1] else 0) << 16

        def hsetp2(w, f, c, swa, swb, ab, ng, mode, flag, second):
            p, q = lanes(w, f, c, swa, swb, ab, ng)
            if flag:
                p, q = p and q, not (p and q)
            return boolean(mode, q if second else p, bits_of(w[2], 1))

        self.check([(unpack_predicates(6) + [word({'r': 0x5d18, 'c': 0x7c80, 'i': 0x7c00}[k[0]], 0, 4, *self.fields(*k, imm=imm))], k) for k in combos],
                   hset2, self.HALVES)
        self.check([(unpack_predicates(6) + [word({'r': 0x5d20, 'c': 0x7e80, 'i': 0x7e00}[k[0]], 3 << 3 | 4, 4, *self.fields(*k, imm=imm))] + select(3 + s), k + (s,))
                    for k in combos for s in (0, 1)], hsetp2, self.HALVES)



if __name__ == '__main__':
    unittest.main()
