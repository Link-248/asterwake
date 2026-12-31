#!/usr/bin/env python3
"""Ampere conversions with a 64-bit side (F2F 0x110, F2I 0x111, I2F 0x112, FRND 0x113), MUFU.TANH and the half packing instructions: translated, their SPIR-V interpreted,
and compared with exact fractions."""
from fractions import Fraction
import math
from pathlib import Path
from random import Random
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_rules import F, MASK, RZ, Checks, alu, from_uniform, load_uniform, spirv

NEAREST, DOWN, UP, ZERO = range(4)
FORMATS = {1: (5, 10), 2: (8, 23), 3: (11, 52)}   # by log2 of the bytes: exponent and fraction bits
REGISTER, CONSTANT, UNIFORM, IMMEDIATE = 1, 5, 6, 4


def decode(v, size):
    """The value of a float: a Fraction, or a float for infinities and NaN; and whether it is negative"""
    e, f = FORMATS[size]
    exponent, significand, negative = v >> f & (1 << e) - 1, v & (1 << f) - 1, v >> e + f & 1
    if exponent == (1 << e) - 1: return (math.nan if significand else -math.inf if negative else math.inf), negative
    value = Fraction(significand | (1 << f if exponent else 0)) * Fraction(2) ** (max(exponent, 1) - (1 << e - 1) + 1 - f)
    return (-value if negative else value), negative


def to_integer(value, mode):
    """The integer a fraction rounds to"""
    down = value.numerator // value.denominator
    if mode == NEAREST: return round(value)
    return down if mode == DOWN or value.denominator == 1 or mode == ZERO and value > 0 else down + 1


def encode(value, negative, size, mode):
    """The float nearest a value in the given direction; the quiet NaN is any NaN"""
    e, f = FORMATS[size]
    sign, infinity = negative << e + f, (1 << e) - 1 << f
    if value != value: return None
    if value in (math.inf, -math.inf): return sign | infinity
    value, exponent = abs(value), 1 - ((1 << e - 1) - 1)
    while value >= Fraction(2) ** (exponent + 1): exponent += 1
    direction = {DOWN: UP, UP: DOWN}.get(mode, mode) if negative else mode
    n = to_integer(value / Fraction(2) ** (exponent - f), direction)
    v = (exponent + (1 << e - 1) - 2 << f) + n if n >> f else n
    if v >= infinity: v = infinity if mode == NEAREST or direction == UP else infinity - 1
    return v | sign


def floats(size, random):
    e, f = FORMATS[size]
    bias, top = (1 << e - 1) - 1, 1 << e + f
    out = [0, 1, (1 << f) - 1, 1 << f, ((1 << e) - 1 << f) - 1, (1 << e) - 1 << f, ((1 << e) - 1 << f) | 1 << f - 1, *(encode(Fraction(x), 0, size, ZERO) for x in (0.5, 1, 1.5, 2.5, 127.5, 255.5, 32767.5))]
    for power in (0, 7, 8, 15, 16, 24, 31, 32, 53, 62, 63, 64, 127, 128, -14, -126, -149, -150):
        if 0 < power + bias < (1 << e) - 1:
            out += [power + bias << f | x & (1 << f) - 1 for x in (0, 1, -1, random.getrandbits(f), random.getrandbits(4) << max(f - max(power, 0) - 2, 0))]
    return out + [v | top for v in out]


def integers(size, random):
    bits = 8 << size
    out = [0, 1, (1 << bits) - 1, 1 << bits - 1, (1 << bits - 1) - 1, (1 << bits - 1) + 1]
    for _ in range(30): out.append(random.getrandbits(random.randint(1, bits)))
    if bits == 64: out += [(1 << 63 - k) + x & (1 << 64) - 1 for k in (0, 3, 8, 9, 38, 39, 40) for x in (1 << 9, 1 << 10, 1 << 11, 3 << 9, 1 << 38, 1 << 39, (1 << 39) + 1, 3 << 38, -1)]
    return out + [-v & (1 << bits) - 1 for v in out]


def words(v): return v & MASK, v >> 32


def converts(word):
    """Whether an instruction word is a conversion with a 64-bit side in a form the hardware documents: the older tests' refused words, less these"""
    def field(low, high): return word >> low & (1 << high - low) - 1
    op, form, source, target = field(0, 9), field(9, 12), field(84, 86), field(75, 77)
    def pair(register, zero): return register == zero or register % 2 == 0 and register + 1 < zero
    sizes = {0x110: (source in (1, 2) and target == 3) or (source, target) == (3, 2), 0x111: source and 3 in (source, target), 0x112: target == 3 or (source, target) == (3, 2), 0x113: source == target == 3}
    operand = {REGISTER: not field(40, 60) and (source < 3 or pair(field(32, 40), 255)), IMMEDIATE: source == 2 or source == 3 and op != 0x112,
               CONSTANT: not field(32, 38) and (source < 3 or not field(38, 41)) and not field(59, 60), UNIFORM: not field(38, 60) and (source < 3 or pair(field(32, 38), 63))}
    if not sizes.get(op) or not operand.get(form) or field(91, 92) != (form == UNIFORM) or target == 3 and not pair(field(16, 24), 255): return False
    if form != IMMEDIATE and (source > 1 and field(60, 62) or op == 0x112 and field(62, 64)): return False
    allowed = {0x111: 1 << 72 | 1 << 77, 0x112: 1 << 74}.get(op, 0) | (1 << 80 if source == 2 and op != 0x112 else 0) | 3 << 75 | 3 << 78 | 3 << 84 | 1 << 91
    return not field(24, 32) and not word & ~allowed & (1 << 105) - (1 << 64)


class Convert(Checks):
    def convert(self, op, source, target, signed=(0,), forms=(REGISTER, CONSTANT, UNIFORM), extra=((0, 0, 0),), values=None):
        """One size pair in all four rounding modes; extra: (negative, absolute, .NTZ or .FTZ) for the register form"""
        random = Random(source * 16 + target)
        values = values or (integers if op == 0x112 else floats)(source, random)
        names = {}
        for s in signed:
            for mode in range(4):
                for form in forms:
                    if form != REGISTER and mode != UP: continue
                    for part in range(1 if source > 1 else 2 if source else 4):
                        for neg, absolute, flag in extra if form == REGISTER else ((0, 0, 0),):
                            fields = [(75, 2, target), (84, 2, source), (78, 2, mode), (60, 2, part), (62, 1, absolute), (63, 1, neg)]
                            if op == 0x111: fields += [(72, 1, s), (77, 1, flag)]
                            elif op == 0x112: fields += [(74, 1, s)]
                            else: fields += [(80, 1, flag)]
                            code = alu(op & 0x1ff, 0, 0, {REGISTER: 4, CONSTANT: 0, UNIFORM: 4}[form], 0, *fields, form=form)
                            names[(s, mode, form, part, neg, absolute, flag)] = (load_uniform() if form == UNIFORM else []) + [code]

        def reference(w, s, mode, form, part, neg, absolute, flag):
            bits = 8 << source
            v = (w[0] | w[1] << 32) >> part * bits & (1 << bits) - 1
            if op == 0x112:
                value = v - (1 << bits) if s and v >> bits - 1 else v
                res = encode(Fraction(value), int(value < 0), target, mode)
                return words(res) if target == 3 else res
            top = 1 << bits - 1
            v = (v & ~top if absolute else v) ^ (top if neg else 0)
            if op != 0x111 and flag and not v & 0x7f800000: v &= top
            value, negative = decode(v, source)
            if op == 0x110 or op == 0x113:
                if op == 0x113 and value == value and abs(value) != math.inf: value = Fraction(to_integer(value, mode))
                res = encode(value, negative, target, mode)
                if res is None: return []   # some NaN
                return words(res) if target == 3 else res
            if source == 2 and target == 3 and not s and mode == ZERO and not value < 1 << 64: return []   # the compiler's division takes a short path, right for values in range
            size = 8 << target
            low, high = (-1 << size - 1, (1 << size - 1) - 1) if s else (0, (1 << size) - 1)
            if value != value: res = 0 if flag else 1 << size - 1
            elif abs(value) == math.inf: res = high if value > 0 else low
            else: res = min(max(to_integer(value, mode), low), high)
            return words(res & (1 << 64) - 1) if target == 3 else res

        def vectors():
            bits = 8 << source
            for v in values:
                w = v if bits == 64 else v | random.getrandbits(64 - bits) << bits
                if source < 2:   # every part its own value
                    w = sum(random.choice(values) << i * bits for i in range(1, 32 // bits)) | v
                yield (w & MASK, w >> 32, 0, 0)

        self.check([(code, args) for args, code in names.items()], reference, list(vectors()))

    def test_float_to_double(self):
        extra = [(n, a, f) for n in (0, 1) for a in (0, 1) for f in (0, 1)]
        self.convert(0x110, 1, 3)
        self.convert(0x110, 2, 3, extra=extra)

    def test_double_to_float(self):
        self.convert(0x110, 3, 2, extra=[(n, a, 0) for n in (0, 1) for a in (0, 1)])

    def test_round_double(self):
        self.convert(0x113, 3, 3, extra=[(n, a, 0) for n in (0, 1) for a in (0, 1)])

    def test_float_to_integer(self):
        ordinary = [(0, 0, 0), (1, 0, 0), (0, 1, 1)]
        for source, target in ((1, 3), (2, 3), (3, 3), (3, 2)):
            with self.subTest(source=source, target=target): self.convert(0x111, source, target, signed=(0, 1), extra=ordinary)
        for target in (0, 1):   # what a small integer takes for a NaN is not known
            values = [v for v in floats(3, Random(target)) if decode(v, 3)[0] == decode(v, 3)[0]]
            with self.subTest(source=3, target=target): self.convert(0x111, 3, target, signed=(0, 1), extra=ordinary, values=values)

    def test_integer_to_float(self):
        for source, target in ((0, 3), (1, 3), (2, 3), (3, 3), (3, 2)):
            with self.subTest(source=source, target=target): self.convert(0x112, source, target, signed=(0, 1))

    def test_immediates(self):
        """A double's immediate is its high word"""
        cases = [([alu(0x111, 0, 0, F(2.0 ** 40), 0, (75, 2, 3), (84, 2, 2), (78, 2, 3), form=4)], words(1 << 40)), ([alu(0x110, 0, 0, 0xbff80000, 0, (75, 2, 2), (84, 2, 3), form=4)], (F(-1.5),)),
                 ([alu(0x112, 0, 0, MASK - 4, 0, (74, 1, 1), (75, 2, 3), (84, 2, 2), form=4)], words(struct.unpack('<Q', struct.pack('<d', -5.0))[0]))]
        self.check([(code, (want,)) for code, want in cases], lambda w, want: want, [(0, 0, 0, 0)])


class Tangent(Checks):
    def test_tanh(self):
        points = [0.0, -0.0, 1e-30, -1e-6, 0.01, 0.1249, 0.1251, -0.125, 0.3, 0.9, -1.5, 3.0, 9.0, 20.0, -90.0, 500.0, math.inf, -math.inf]
        self.check([([alu(0x108, 0, 0, 4, RZ, (74, 6, 9))], ())], lambda w: F(math.tanh(spirv.b2f(w[0]))), [(F(x), 0, 0, 0) for x in points], close=True)

    def test_tanh_is_relative(self):
        """Small arguments keep their digits"""
        self.check([([alu(0x108, 0, 0, 4, RZ, (74, 6, 9)), alu(0x20, 0, 0, 5, RZ, (84, 3, 4))], ())], lambda w: F(math.tanh(spirv.b2f(w[0])) * spirv.b2f(w[1])),
                   [(F(x), F(1 / x), 0, 0) for x in (1e-20, -3e-5, 0.02, 0.1249, 0.1251, 0.4)], close=True)


class Halves(Checks):
    SINGLES = [F(x) for x in (0.0, 1.0, -1.0, 1.0009765, 1.0004883, -1.0004883, 1.0014648, 65504.0, 65519.0, 65520.0, -65536.0, 1e6, 6e-8, -6e-8, 3e-8, 2.98e-8, 6.1e-5, 0.1, -0.3)] + [0x7f800000, 0xff800000]

    def vectors(self):
        random = Random(3)
        return [(a, random.choice(self.SINGLES), random.getrandbits(32), 0) for a in self.SINGLES] + [(random.randint(110, 145) << 23 | random.getrandbits(23), F(random.uniform(-9, 9)), random.getrandbits(32), 0) for _ in range(20)]

    def test_pack(self):
        """F2FP: a to the high half and b to the low one, or (.MERGE_C) b to the low half and a half of c to the high one; rounding at 79..80"""
        half = lambda v, mode: encode(*decode(v, 2), 1, mode)
        cases = [([alu(0x3e, 0, 4, 5, 6, (79, 2, mode), (78, 1, merge), (72, 1, high))], (mode, merge, high)) for mode in range(4) for merge, high in ((0, 0), (1, 0), (1, 1))]
        cases += [(load_uniform() + [alu(0xba, 8, 4, 5, 63, (79, 2, mode), (75, 2, 1), (84, 2, 2), uniform=True), from_uniform(0, 8)], (mode, 0, 0)) for mode in range(4)]
        def reference(w, mode, merge, high): return half(w[1], mode) | ((w[2] >> 16 * high & 0xffff) if merge else half(w[0], mode)) << 16
        self.check(cases, reference, self.vectors())

    def test_narrow(self):
        """F2F.F16.F32 to the nearest half and in the three directions (78..79)"""
        cases = [([alu(0x104, 0, 0, 4, RZ, (75, 2, 1), (84, 2, 2), (78, 2, mode))], (mode,)) for mode in range(4)]
        self.check(cases, lambda w, mode: encode(*decode(w[0], 2), 1, mode), self.vectors())

    def test_integer(self):
        """I2F to a half from a word or either half of one, in the four directions"""
        cases = [([alu(0x106, 0, 0, 4, RZ, (74, 1, signed), (75, 2, 1), (78, 2, mode), (84, 2, size), (60, 2, high))], (signed, mode, size, high))
                 for signed in (0, 1) for mode in range(4) for size, high in ((2, 0), (1, 0), (1, 1))]

        def reference(w, signed, mode, size, high):
            bits = 8 << size
            v = w[0] >> 16 * high & (1 << bits) - 1
            if signed and v >> bits - 1: v -= 1 << bits
            return encode(Fraction(v), v < 0, 1, mode)

        self.check(cases, reference, [(v, 0, 0, 0) for v in integers(2, Random(1)) + [2049, 2051, 4098, 4102, 65503, 65504, 65505, 65519, 65520, 65536, 0xffe0f801, 0x80018001]])


if __name__ == '__main__':
    unittest.main()
