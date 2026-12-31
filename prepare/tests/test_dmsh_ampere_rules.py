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

"""Ampere (SM86) register, float, logic, integer, uniform and predicate rules, run on values: each program is translated as a pixel shader and its SPIR-V interpreted."""
import itertools
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_indexed_interp as fixture
from test_dmsh_maxwell_rules import FLOATS, MASK, PT, RZ, signed
import test_dmsh_maxwell_run as run
from test_dmsh_maxwell_run import half, spirv, to_half
from dmsh_sm50 import integer_vectors

inst = fixture.ampere_inst
F = spirv.f2b
EXIT = inst(0x94d, 0, 0, [(87, 3, 7)])
WORDS = 4   # R4.. and UR4.. = c3[0..3]


def cbuf(index, bank=3):
    return (38, 16, index * 4), (54, 5, bank)


def alu(op, d=0, a=4, b=5, c=RZ, *fields, form=1, uniform=False):
    """An instruction of the common shape: a in 24..31; form 1: b in 32..39, c in 64..71; 4 / 5: b is an immediate / c3 word; 2 / 3: c is, and b is in 64..71"""
    slots = {1: ((32, 8, b), (64, 8, c)), 4: ((32, 32, b), (64, 8, c)), 5: (*cbuf(b), (64, 8, c)), 2: ((64, 8, b), (32, 32, c)), 3: ((64, 8, b), *cbuf(c)),
             6: ((32, 6, b), (64, 8, c))}[form]
    return inst(form << 9 | op, d, a, [*slots, (91, 1, uniform or form == 6), *fields])


NO_PREDICATES = (81, 3, PT), (84, 3, PT)
NO_CARRY = (87, 3, PT), (90, 1, 1), (77, 3, PT), (80, 1, 1)


def load(n=WORDS, first=4):
    return [inst(0xa02, first + i, 0, [*cbuf(i), (72, 4, 15)]) for i in range(n)]


def load_uniform(n=WORDS):
    return [inst(0xab9, 4 + i, 0, [(38, 16, 4 * i), (54, 5, 3), (73, 3, 4)]) for i in range(n)]


def from_uniform(d, u):
    return inst(0xc02, d, 0, [(32, 6, u), (72, 4, 15), (91, 1, 1)])


def to_predicates(reg=6):
    """P0..P6 = the low bits of R[reg], by ISETP.NE on each bit"""
    return [x for i in range(7) for x in (alu(0x12, 9, reg, 1 << i, RZ, (72, 8, 0xc0), (81, 3, PT), (87, 3, PT), (90, 1, 1), form=4),
                                         alu(0x0c, 0, 9, RZ, RZ, (76, 3, 5), (68, 3, PT), (81, 3, i), (84, 3, PT), (87, 3, PT)))]


def predicate(p, d=1):
    """Rd = P[p] ? 1 : 0"""
    return alu(0x07, d, RZ, 1, RZ, (87, 3, p), (90, 1, 1), form=4)


def carry_free(v): return v & MASK, v >> 32


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Checks(unittest.TestCase):
    def check(self, cases, reference, vectors, close=False, floats=False):
        """cases: (instructions after R4..R7 are loaded, arguments of reference); reference(words, *arguments) → R0.. (one value or a list)"""
        cases = list(cases)
        header = bytearray(0x80)
        struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
        header[0x48] = 15
        clear = [inst(0x802, i, 0, [(32, 32, 0), (72, 4, 15)]) for i in range(4)]
        modules, log = run.translate([bytes(header) + b''.join(clear + load() + code + [EXIT]) for code, _ in cases], 'ps', arch='sm86', fout={'0': 'uint'})
        for (code, args), (mod, _) in zip(cases, modules):
            for words in vectors:
                with self.subTest(args=args, words=[hex(w) for w in words]):
                    env = run.Env(mod, {(b, i): w for b in ('c3',) for i, w in enumerate(words)})
                    for _ in run.Lane(env, 0).run(): pass
                    got = {}
                    for _, path, v in env.out: got.update({path[0]: v} if path else dict(enumerate(v)))
                    want = reference(words, *args)
                    want = [w & MASK for w in (want if isinstance(want, (list, tuple)) else [want])]
                    for i, w in enumerate(want):
                        if floats and spirv.isnan_b(w): self.assertTrue(spirv.isnan_b(got[i]), hex(got[i]))
                        elif close: self.assertAlmostEqual(spirv.b2f(got[i]), spirv.b2f(w), delta=1e-5 * max(1, abs(spirv.b2f(w))))
                        else: self.assertEqual(hex(got[i]), hex(w))


INTS = integer_vectors(4, seed=5)[:20]
SINGLES = [(a, b, c, 0) for a, b, c in zip(FLOATS, FLOATS[3:] + FLOATS[:3], FLOATS[5:] + FLOATS[:5])] + [(0x7f800000, 0, F(1.0), 0), (0x7fc00000, F(2.0), F(-3.0), 0), (0, 0xff800000, F(5.0), 0)]


def source(v, negative=0, absolute=0):
    if absolute: v &= 0x7fffffff
    return v ^ 0x80000000 if negative else v


def saturate(v):
    return spirv.nmin(spirv.nmax(v, 0), F(1.0))


class Float(Checks):
    def test_fadd_fmul_ffma(self):
        add, mul, fma = spirv.BIN['OpFAdd'], spirv.BIN['OpFMul'], lambda a, b, c: spirv.ext1('Fma', [a, b, c])
        cases = [([alu(0x21, 0, 4, 5, RZ, (72, 1, na), (73, 1, aa), (63, 1, nb), (62, 1, ab), (77, 1, sat))], ('add', na, aa, nb, ab, sat))
                 for na, aa, nb, ab, sat in itertools.product((0, 1), repeat=5)]
        cases += [([alu(0x21, 0, 4, RZ, F(1.5), form=2)], ('add imm',)), ([alu(0x21, 0, 4, RZ, 1, form=3)], ('add', 0, 0, 0, 0, 0)), ([alu(0x21, 0, 4, F(1.5), form=4)], ('add imm',))]
        cases += [([alu(0x20, 0, 4, 5, RZ, (72, 1, na), (73, 1, aa), (63, 1, nb), (76, 1, dnz), (77, 1, sat), (84, 3, div))], ('mul', na, aa, nb, dnz, sat, div))
                  for na, aa, nb, dnz, sat, div in itertools.product((0, 1), (0, 1), (0, 1), (0, 1), (0, 1), (1, 4, 7))]
        cases += [([alu(0x23, 0, 4, 5, 6, (72, 1, 0), (63, 1, nb), (75, 1, nc), (76, 1, dnz), (77, 1, sat), form=1)], ('fma', nb, nc, dnz, sat)) for nb, nc, dnz, sat in itertools.product((0, 1), repeat=4)]
        cases += [([alu(0x23, 0, 4, 1, 6, form=5)], ('fma', 0, 0, 0, 0)), ([alu(0x23, 0, 4, 5, 2, form=3)], ('fma', 0, 0, 0, 0)), ([alu(0x23, 0, 4, F(1.5), 6, form=4)], ('fma imm',))]

        def reference(w, op, *m):
            if op == 'add imm': return add(w[0], F(1.5))
            if op == 'fma imm': return fma(w[0], F(1.5), w[2])
            if op == 'fma':
                nb, nc, dnz, sat = m
                r = fma(w[0], source(w[1], nb), source(w[2], nc)) if not (dnz and 0 in (w[0] & 0x7fffffff, w[1] & 0x7fffffff)) else source(w[2], nc)
                return saturate(r) if sat else r
            a, b = source(w[0], m[0], m[1]), source(w[1], m[2], m[3] if op == 'add' else 0)
            if op == 'add': r = add(a, b)
            else: r = 0 if m[3] and 0 in (a & 0x7fffffff, b & 0x7fffffff) else mul(a, b)
            if op == 'mul' and m[5] != 4: r = mul(r, F(2.0 ** (m[5] - 4)))
            return saturate(r) if (m[4]) else r

        self.check(cases, reference, SINGLES, floats=True)

    def test_minimum_select_compare(self):
        compare = {1: lambda a, b: a < b, 2: lambda a, b: a == b, 3: lambda a, b: a <= b, 4: lambda a, b: a > b, 5: lambda a, b: a < b or a > b, 6: lambda a, b: a >= b,
                   7: lambda a, b: a == a and b == b, 8: lambda a, b: a != a or b != b, 9: lambda a, b: not a >= b, 10: lambda a, b: not (a < b or a > b), 11: lambda a, b: not a > b,
                   12: lambda a, b: not a <= b, 13: lambda a, b: a != b, 14: lambda a, b: not a < b}
        cases = [(to_predicates(7) + [alu(0x09, 0, 4, 5, RZ, (87, 3, p), (90, 1, inv), (72, 1, neg))], ('minmax', p, inv, neg)) for p, inv, neg in itertools.product((0, PT), (0, 1), (0, 1))]
        cases += [(to_predicates(7) + [alu(0x08, 0, 4, 5, RZ, (87, 3, p), (90, 1, inv), (63, 1, neg))], ('sel', p, inv, neg)) for p, inv, neg in itertools.product((1, PT), (0, 1), (0, 1))]
        cases += [([alu(0x0a, 0, 4, 5, RZ, (76, 4, c), (87, 3, PT))], ('set', c, 0, 0)) for c in compare]
        cases += [(to_predicates(7) + [alu(0x0b, 0, 4, 5, RZ, (76, 4, c), (74, 2, logic), (81, 3, 2), (84, 3, 3), (87, 3, 0)), predicate(2, 0), predicate(3)], ('setp', c, logic, 0))
                  for c in compare for logic in (0, 1, 2)]

        def reference(w, op, p, inv, neg):
            f = [spirv.b2f(v) for v in w]
            if op in ('minmax', 'sel'):
                holds = (w[3] >> p & 1 if p < 7 else 1) ^ inv
                if op == 'sel': return w[0] if holds else source(w[1], neg)
                return (spirv.nmin if holds else spirv.nmax)(source(w[0], neg), w[1])
            c = compare[p](f[0], f[1])
            if op == 'set': return F(1.0) if c else 0
            combine = (lambda a, b: a and b, lambda a, b: a or b, lambda a, b: a != b)[inv]
            return [int(combine(c, bool(w[3] & 1))), int(combine(not c, bool(w[3] & 1)))]

        self.check(cases, reference, [w[:3] + (p,) for w, p in zip(SINGLES, itertools.cycle((0, 1, 2, 3)))], floats=True)

    def test_minimum_modes(self):
        """.NAN: a NaN in either source gives the canonical one. .XORSIGN: the sign is the exclusive or of the sources' own, before their modifiers"""
        def mode(a, b, least, nan, xorsign, absolute, canonical):
            x, y = source(a, 0, absolute), b
            bad = [spirv.isnan_b(v) for v in (x, y)]
            if all(bad) or (nan and any(bad)): return canonical
            r = (spirv.nmin if least else spirv.nmax)(x, y)
            return r & 0x7fffffff | (a ^ b) & 0x80000000 if xorsign else r

        def reference(w, op, *m):
            if op == 'fmnmx': return mode(w[0], w[1], *m, 0x7fffffff)
            lanes = [to_half(mode(half(w[0] >> s & 0xffff), half(w[1] >> s & 0xffff), *m, 0x7fffffff)) for s in (0, 16)]
            return lanes[0] | lanes[1] << 16

        modes = list(itertools.product((0, 1), repeat=4))
        fields = lambda least, nan, xorsign, absolute: ((87, 3, PT), (90, 1, 1 - least), (81, 1, nan), (82, 1, xorsign), (73, 1, absolute))
        words = [w for w in SINGLES if w[0] | w[1] << 1 and (w[0] | w[1]) & 0x7fffffff] + [(0xffc00001, 0x7fc00002, 0, 0), (F(-9.0), F(2.0), 0, 0), (F(1.0), 0xffc00000, 0, 0)]
        self.check([([alu(0x09, 0, 4, 5, RZ, *fields(*m))], ('fmnmx', *m)) for m in modes], reference, words, floats=True)
        halves = [(0xc2003800, 0x4000c400, 0, 0), (0x3c00bc00, 0xc200c200, 0, 0), (0x7e00c000, 0x4200fe00, 0, 0)]
        self.check([([alu(0x40, 0, 4, 5, RZ, *fields(*m))], ('hmnmx', *m)) for m in modes], reference, halves)

    def test_mufu(self):
        functions = {0: lambda x: math.cos(2 * math.pi * x), 1: lambda x: math.sin(2 * math.pi * x), 2: lambda x: 2.0 ** x, 3: math.log2, 4: lambda x: 1 / x, 5: lambda x: x ** -0.5, 8: math.sqrt}
        self.check([([alu(0x108, 0, RZ, 4, RZ, (74, 6, op), (63, 1, neg), (62, 1, 1))], (op, neg)) for op in functions for neg in (0, 1) if op in (0, 1, 2, 4) or not neg],
                   lambda w, op, neg: F(functions[op](spirv.b2f(w[0] & 0x7fffffff) * (-1 if neg else 1))), [(F(v), 0, 0, 0) for v in (0.125, 1.0, 3.5, -7.25)], close=True)

    def test_guard_band_cull(self):
        # The end of a vertex shader's position: with no predicate result it does nothing, and as an EXIT's guard it never drops the vertex (P0 was true)
        header = struct.pack('<I', 1 | 3 << 5 | 1 << 10) + bytes(0x7c)
        cull = lambda immediate, predicate: inst(0x80d, 0, RZ, [(32, 32, immediate), (76, 3, 6), (81, 3, predicate), (84, 3, PT), (87, 3, PT)])
        attribute = lambda register, word: inst(0x322, 0, RZ, [(32, 8, register), (40, 10, 0x80 + 4 * word), (64, 8, RZ)])
        code = to_predicates(4) + [cull(0xc4321111, PT), predicate(0, 0), attribute(0, 0), cull(0x80000000, 0), (int.from_bytes(EXIT, 'little') & ~(7 << 12)).to_bytes(16, 'little'), predicate(0, 1), attribute(1, 1), EXIT]
        ((mod, _),), _ = run.translate([header + b''.join(load(1) + code)], 'vs', arch='sm86')
        env = run.Env(mod, run.c3([1]))
        for _ in run.Lane(env, 0).run(): pass
        got = {path[-1]: v for _, path, v in env.out if path and len(path) == 1}
        self.assertEqual((got.get(0), got.get(1)), (1, 0), env.out)

    def test_integer_to_float(self):
        self.check([([alu(0x45 if u else 0x106, 0, RZ, 4, RZ, (74, 1, s), (75, 2, 2), (84, 2, 2), form=1)], (s,)) for s in (0, 1) for u in (0, 1)],
                   lambda w, s: spirv.r32(float(signed(w[0]) if s else w[0])), INTS)

    def test_halves(self):
        lanes = lambda v, swizzle: ((v & 0xffff, v >> 16), None, (v & 0xffff,) * 2, (v >> 16,) * 2)[swizzle]
        values = [(0x3c004000, 0x4200c000, 0, 0), (0x7bff0400, 0x7bff8400, 0, 0), (0xc2008000, 0x3555b800, 0, 0)]
        ops = {0x30: lambda a, b: spirv.BIN['OpFAdd'](a, b), 0x32: lambda a, b: spirv.BIN['OpFMul'](a, b)}
        cases = [([alu(op, 0, 4, 5, RZ, (74, 2, sa), (60, 2, sb), (72, 1, na), (77, 1, sat))], (op, sa, sb, na, sat)) for op in ops for sa in (0, 2, 3) for sb in (0, 3) for na in (0, 1) for sat in (0, 1)]

        def reference(w, op, sa, sb, na, sat):
            r = [ops[op](source(half(x), na), half(y)) for x, y in zip(lanes(w[0], sa), lanes(w[1], sb))]
            return sum(to_half(saturate(v) if sat else v) << 16 * i for i, v in enumerate(r))

        self.check(cases, reference, values)


    def test_half_compare_and_minimum(self):
        halves = [(0x3c004000, 0x4200c000, 0, p) for p in (0, 1)] + [(0x7bff0000, 0x7bff8000, 0, 1), (0xc2008400, 0x7e00b800, 0, 1), (0xc2008400, 0xc200b800, 0, 0)]
        compare = {1: lambda a, b: a < b, 2: lambda a, b: a == b, 4: lambda a, b: a > b, 6: lambda a, b: a >= b, 8: lambda a, b: a != a or b != b, 13: lambda a, b: a != b, 9: lambda a, b: not a >= b}
        cases = [(to_predicates(7) + [alu(0x33, 0, 4, 5, 0, (76, 4, c), (69, 2, logic), (71, 1, bf), (87, 3, 0))], ('hset', c, logic, bf)) for c in compare for logic in (0, 1, 2) for bf in (0, 1)]
        cases += [(to_predicates(7) + [alu(0x40, 0, 4, 5, RZ, (87, 3, 0), (90, 1, inv))], ('hmnmx', inv, 0, 0)) for inv in (0, 1)]

        def reference(w, op, c, logic, bf):
            p, out = w[3] & 1, 0
            for shift in (0, 16):
                a, b = half(w[0] >> shift & 0xffff), half(w[1] >> shift & 0xffff)
                if op == 'hmnmx': v = to_half((spirv.nmin if p ^ c else spirv.nmax)(a, b))
                else:
                    v = int(compare[c](spirv.b2f(a), spirv.b2f(b)))
                    v = (v & p, v | p, v ^ p)[logic] * (0x3c00 if bf else 0xffff)
                out |= v << shift
            return out

        self.check(cases, reference, halves)


class Integer(Checks):
    """Each rule in the common registers and, where the encoding has one, in the uniform registers (the opcode with 0x80 set)"""
    def pairs(self, op, uniform_op, *argument_fields, forms=(1,), d=0, a=4, b=5, c=RZ, after=()):
        """[(code, arguments)] for each (arguments, fields)"""
        out = []
        for args, fields in argument_fields:
            for form in forms: out.append(([*to_predicates(7), alu(op, d, a, {1: b, 4: 0x8765, 5: 1, 2: b, 3: b}[form], {2: 0x4321, 3: 2}.get(form, c), *fields, form=form), *after], (form,) + args))
            if uniform_op is not None:
                u = lambda r: 63 if r == RZ else r
                out.append((load_uniform() + [alu(uniform_op, 8, u(a), u(b), u(c), *fields, uniform=True), from_uniform(0, 8)], (1,) + args))
        return out

    @staticmethod
    def operands(w, form):
        return (w[0], {4: 0x8765}.get(form, w[1]), {2: 0x4321}.get(form, w[2]))

    def test_iadd3(self):
        signs = list(itertools.product((0, 1), repeat=3))
        cases = self.pairs(0x10, 0x90, *((n, ((72, 1, n[0]), (63, 1, n[1]), (75, 1, n[2]), *NO_PREDICATES, *NO_CARRY)) for n in signs if not (n[0] and n[1])), c=6)
        cases += self.pairs(0x10, None, ((0, 0, 0), (*NO_PREDICATES, *NO_CARRY)), forms=(4, 5, 2, 3), c=6)

        def reference(w, form, *n):
            return sum(-v if s else v for v, s in zip(self.operands(w, form), n))

        self.check(cases, reference, INTS)
        # The carries, and .X adding two of them
        n = lambda v, s: ~v & MASK if s else v
        cases = [(to_predicates(7) + [alu(0x10, 0, 4, 5, 6, (72, 1, na), (75, 1, nc), (74, 1, x), (81, 3, 2), (84, 3, 3), (87, 3, 0), (90, 1, not x), (77, 3, 1), (80, 1, not x)), predicate(2, 1), predicate(3, 2)],
                  (na, nc, x)) for na, nc, x in itertools.product((0, 1), repeat=3)]


        def carries(w, na, nc, x):
            total = n(w[0], na) + w[1] + n(w[2], nc) + ((w[3] & 1) + (w[3] >> 1 & 1) if x else na + nc)
            return [total, int(total >> 32 >= 1), int(total >> 32 >= 2)]

        self.check([c for c in cases if c[1][2]], carries, INTS)
        self.check([([alu(0x10, 0, 4, 5, 6, (72, 1, na), (75, 1, nc), *NO_CARRY, (81, 3, 2), (84, 3, 3)), predicate(2, 1), predicate(3, 2)], (na, nc, 0)) for na, nc in ((0, 0), (1, 0), (1, 1))],
                   carries, INTS + [(0, 0, 0, 0), (0, MASK, 0, 0)])

    def test_imad(self):
        low = lambda w, form, s, neg: self.operands(w, form)[0] * self.operands(w, form)[1] + (-1 if neg else 1) * self.operands(w, form)[2]
        fields = [((s, neg), ((73, 1, s), (75, 1, neg), (81, 3, PT), (87, 3, PT), (90, 1, 1))) for s in (0, 1) for neg in (0, 1)]
        self.check(self.pairs(0x24, 0xa4, *fields, c=6) + self.pairs(0x24, None, *fields[:3:2], forms=(4, 5, 2, 3), c=6), low, INTS)

        def wide(w, s, neg):
            product = signed(w[0]) * signed(w[1]) if s else w[0] * w[1]
            total = product + (w[2] | w[3] << 32)
            return [total, total >> 32]

        self.check([([alu(0x25, 0, 4, 5, 6, (73, 1, s), (81, 3, PT), (87, 3, PT), (90, 1, 1))], (s, 0)) for s in (0, 1)], wide, INTS)
        # IMAD.HI: the high word of a * b + c, c a 64-bit pair as WIDE's
        self.check([([alu(0x27, 0, 4, 5, 6, (73, 1, s), (81, 3, PT), (87, 3, PT), (90, 1, 1))], (s, 0)) for s in (0, 1)], lambda w, s, neg: wide(w, s, neg)[1], INTS)
        # A negated addend: the 64-bit negation, or with .X (74) the pair's bitwise not plus the carry in
        less = lambda w, s, x: wide([w[0], w[1], *carry_free(-(w[2] | w[3] << 32) - (x and not w[2] & 1) & (1 << 64) - 1)], s, 0)
        for op, pick in ((0x25, lambda v: v), (0x27, lambda v: v[1])):
            self.check([(to_predicates(6) * x + [alu(op, 0, 4, 5, 6, (73, 1, s), (75, 1, 1), (74, 1, x), (81, 3, PT), (87, 3, 0 if x else PT), (90, 1, 1 - x))], (s, x)) for s in (0, 1) for x in (0, 1)],
                       lambda w, s, x: pick(less(w, s, x)), INTS + [(3, 5, 0, 7), (0, 0, 0, 0), (1, 1, 1, 0)])

    def test_lop3(self):
        def reference(w, form, table):
            a, b, c = self.operands(w, form)
            return sum(1 << bit for bit in range(32) if table >> ((a >> bit & 1) << 2 | (b >> bit & 1) << 1 | (c >> bit & 1)) & 1)

        fields = [((t,), ((72, 8, t), (81, 3, PT), (87, 3, PT), (90, 1, 1))) for t in (*range(0, 256, 5), 0x96, 0xe8, 0xc0)]
        self.check(self.pairs(0x12, 0x92, *fields, c=6) + self.pairs(0x12, None, *fields[-2:], forms=(4, 5, 2, 3), c=6), reference, INTS[:6])
        # The predicate: whether any bit is set
        self.check([([alu(0x12, 0, 4, 5, 6, (72, 8, 0xc0), (81, 3, 2), (87, 3, PT), (90, 1, 1)), predicate(2)], ())], lambda w: [w[0] & w[1], int(w[0] & w[1] != 0)], INTS + [(1, 2, 0, 0)])

    def test_lea(self):
        shifts = (0, 1, 7, 31)

        def reference(w, high, x, shift, ni, nb, carry=False):
            t = (w[2] << 32 | w[0]) >> 32 - shift & MASK if high else w[0] << shift & MASK
            total = (t ^ (MASK if ni else 0)) + (w[1] ^ (MASK if nb else 0)) + ((w[3] & 1) if x else ni + nb)
            return [total] + [int(total >> 32 != 0)] * carry

        cases = [(to_predicates(7) + [alu(0x11, 0, 4, 5, 6, (75, 5, s), (80, 1, h), (74, 1, x), (72, 1, ni), (63, 1, nb), (81, 3, 2), (87, 3, 0 if x else PT), (90, 1, not x)), predicate(2)], (h, x, s, ni, nb, True))
                 for h, x, s, ni, nb in itertools.product((0, 1), (0, 1), shifts, (0, 1), (0, 1)) if not (ni and nb)]
        cases += [(load_uniform() + [alu(0x91, 8, 4, 5, 6, (75, 5, s), (80, 1, h), (72, 1, ni), (81, 3, PT), (87, 3, PT), (90, 1, 1), uniform=True), from_uniform(0, 8)], (h, 0, s, ni, 0))
                  for h, s, ni in itertools.product((0, 1), shifts, (0, 1))]
        self.check(cases, reference, INTS[:12])

    def test_unary(self):
        def find(v, s, shift):
            if s and v >> 31: v ^= MASK
            return MASK if v == 0 else (31 - (v.bit_length() - 1) if shift else v.bit_length() - 1)

        invert = lambda v, n: v ^ MASK if n else v
        cases = [([alu(0x13, 0, RZ, 4)], ('abs', 0, 0, 0)), ([alu(0x101, 0, RZ, 4)], ('brev', 0, 0, 0))] + [([alu(0x109, 0, RZ, 4, RZ, (63, 1, n))], ('popc', n, 0, 0)) for n in (0, 1)]
        cases += [([alu(0x100, 0, RZ, 4, RZ, (63, 1, n), (73, 1, s), (74, 1, sh), (81, 3, PT))], ('flo', n, s, sh)) for n, s, sh in itertools.product((0, 1), repeat=3)]
        uniform = lambda op, *f: load_uniform() + [alu(op, 8, 63, 4, 63, *f, uniform=True), from_uniform(0, 8)]
        cases += [(uniform(0xbe), ('brev', 0, 0, 0)), (uniform(0xbf, (63, 1, 1)), ('popc', 1, 0, 0)), (uniform(0xbf), ('popc', 0, 0, 0))]
        cases += [(uniform(0xbd, (73, 1, s), (74, 1, sh), (81, 3, PT)), ('flo', 0, s, sh)) for s in (0, 1) for sh in (0, 1)]
        self.check(cases, lambda w, op, n, s, sh: {'abs': abs(signed(w[0])), 'brev': int(f'{w[0]:032b}'[::-1], 2), 'popc': bin(invert(w[0], n)).count('1'), 'flo': find(invert(w[0], n), s, sh)}[op],
                   INTS + [(0, 0, 0, 0), (MASK, 0, 0, 0), (1, 0, 0, 0), (0x80000000, 0, 0, 0)])

    def test_fields(self):
        def reference(w, op, s, wrap):
            a, b = w[0], w[1]
            if op == 'bmsk':
                if wrap: a, b = a & 31, b & 31
                return ((1 << min(b, 64)) - 1) << min(a, 64)
            b = b & 31 if wrap else min(b, 32)
            return signed(a, b) if s and b else a & (1 << b) - 1

        cases = [([alu(0x1b, 0, 4, 5, RZ, (75, 1, wrap))], ('bmsk', 0, wrap)) for wrap in (0, 1)]
        cases += [([alu(0x1a, 0, 4, 5, RZ, (73, 1, s), (75, 1, wrap))], ('sgxt', s, wrap)) for s in (0, 1) for wrap in (0, 1)]
        cases += [(load_uniform() + [alu(op, 8, 4, 5, 0, (73, 1, s), (75, 1, wrap), uniform=True), from_uniform(0, 8)], (name, s, wrap))
                  for op, name in ((0x9b, 'bmsk'), (0x9a, 'sgxt')) for s in (0, 1) for wrap in (0, 1) if not (s and name == 'bmsk')]
        self.check(cases, reference, [(a, b, 0, 0) for a in (0, 5, 31, 32, 40, 0xdeadbeef, 0x80) for b in (0, 1, 8, 27, 31, 32, 33, 64, 0xffffffff)])

    def test_minimum_and_moves(self):
        cases = [(load_uniform() + to_predicates(7) + [alu(0x07, 0, 4, 5, RZ, (87, 3, p), (90, 1, inv))], ('sel', p, inv)) for p in (0, 3, PT) for inv in (0, 1)]
        cases += [(load_uniform() + [alu(0x87, 8, 4, 5, 0, (87, 3, PT), (90, 1, inv), uniform=True), from_uniform(0, 8)], ('sel', PT, inv)) for inv in (0, 1)]
        cases += [([inst(0x802, 0, 0, [(32, 32, 0xdeadbeef), (72, 4, 15)])], ('constant', 0, 0)), ([inst(0x202, 0, 0, [(32, 8, 5), (72, 4, 15)])], ('b', 0, 0)), ([inst(0xa02, 0, 0, [*cbuf(1), (72, 4, 15)])], ('b', 0, 0)),
                  ([inst(0x882, 8, 0, [(32, 32, 0xdeadbeef), (91, 1, 1)]), from_uniform(0, 8)], ('constant', 0, 0)),
                  (load_uniform() + [inst(0xc82, 8, 0, [(32, 6, 5), (91, 1, 1)]), from_uniform(0, 8)], ('b', 0, 0)),
                  ([inst(0x3c2, 8, 5, [(81, 3, PT)]), from_uniform(0, 8)], ('b', 0, 0))]
        cases += [(load_uniform() + [alu(0x85, 8, 4, 5, 0, (87, 3, PT), (90, 1, inv), (73, 1, s), uniform=True), from_uniform(0, 8)], ('max' if inv else 'min', s, 0)) for inv in (0, 1) for s in (0, 1)]
        # ULDC from c3[UR9 + offset], and AL2P: Ra plus the attribute's address
        cases += [([inst(0x882, 9, 0, [(32, 32, 8), (91, 1, 1)]), inst(0xabb, 8, 9, [(38, 16, offset & 0xffff), (54, 5, 3), (73, 3, 4), (91, 1, 1)]), from_uniform(0, 8)], ('word', 2 + offset // 4, 0)) for offset in (0, 4, -8)]
        cases += [([inst(0x920, 0, 4, [(40, 10, 0x84), (74, 2, 0)])], ('al2p', 0, 0))]
        extreme = lambda f, w, s: f(w[:2], key=signed if s else None)
        self.check(cases, lambda w, op, p, inv: extreme(min, w, p) if op == 'min' else extreme(max, w, p) if op == 'max' else w[p] if op == 'word' else w[0] + 0x84 if op == 'al2p' else {'constant': 0xdeadbeef, 'b': w[1], 'sel': w[0] if (w[3] >> p & 1 if p < 7 else 1) ^ inv else w[1]}[op], INTS)

    def test_kill_call_and_return(self):
        # KILL drops the pixel only when its condition predicate (87..90, inverted by 90) and its guard hold; CALL.REL runs a function that writes R0 and returns
        header = bytearray(0x80)
        struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
        header[0x48] = 15
        set_r0 = inst(0x802, 0, 0, [(32, 32, 77), (72, 4, 15)])
        kills = [(p, inv) for p in (0, PT) for inv in (0, 1)]
        setup = load() + to_predicates(4)
        call = [*load(1), None, inst(0x210, 0, 0, [(32, 8, RZ), (64, 8, 4), *NO_CARRY, *NO_PREDICATES]), EXIT, set_r0, inst(0x950, 0, 20, [(87, 3, PT)])]
        call[1] = inst(0x944, 0, 0, [(34, 48, (4 - 2) * 4), (87, 3, PT)])   # from instruction 2, forward to 4
        programs = [[*setup, inst(0x95b, 0, 0, [(87, 3, p), (90, 1, inv)]), set_r0, EXIT] for p, inv in kills] + [call]
        modules, _ = run.translate([bytes(header) + b''.join(x) for x in programs], 'ps', arch='sm86', fout={'0': 'uint'})
        for (mod, _), case in zip(modules, kills + [None]):
            for value in (0, 1):
                with self.subTest(case=case or 'call', value=value):
                    env = run.Env(mod, {('c3', 0): value})
                    for _ in run.Lane(env, 0).run(): pass
                    if case: self.assertEqual(bool(env.out), not ((value if case[0] == 0 else 1) ^ case[1]))
                    else: self.assertEqual([v[0] if not path else v for _, path, v in env.out][0], 77 + value)

    def test_predicate_registers(self):
        # R2P sets the masked predicates from a byte of Ra; P2R puts the masked ones in a byte of Ra
        cases = [(to_predicates(7) + [inst(0x804, 0, 4, [(32, 32, mask), (76, 2, byte)])] + [x for i in range(4) for x in [predicate(i, i)]], ('r2p', mask, byte)) for mask in (0x7f, 5) for byte in range(4)]
        cases += [(to_predicates(7) + [inst(0x803, 0, 4, [(32, 32, mask), (76, 2, byte)])], ('p2r', mask, byte)) for mask in (0x7f, 5, 0x22) for byte in range(4)]
        cases += [(to_predicates(7) + [inst(0x203, 0, 4, [(32, 8, 5), (76, 2, 0)])], ('p2r', None, 0)), (to_predicates(7) + [inst(0x204, 0, 4, [(32, 8, 5), (76, 2, 1)])] + [predicate(i, i) for i in range(4)], ('r2p', None, 1))]

        # UP2UR, from uniform predicates 0..6 that ISETP (uniform) set from UR6's bits
        uniform = lambda reg: [x for i in range(7) for x in (alu(0x92, 9, reg, 1 << i, 63, (72, 8, 0xc0), (81, 3, PT), (87, 3, PT), (90, 1, 1), form=4, uniform=True),
                                                              alu(0x8c, 0, 9, 63, 63, (76, 3, 5), (68, 3, PT), (81, 3, i), (84, 3, PT), (87, 3, PT), uniform=True))]
        cases += [(load_uniform() + uniform(7) + [inst(0x883, 8, 4, [(32, 32, mask), (76, 2, byte), (91, 1, 1)]), from_uniform(0, 8)], ('p2r', mask, byte)) for mask in (0x7f, 5) for byte in range(4)]

        def reference(w, op, mask, byte):
            mask = w[1] & 0xff if mask is None else mask   # bit 7, PT's place: P2R writes 0 there
            if op == 'r2p': return [(w[0] >> 8 * byte if mask >> i & 1 else w[3]) >> i & 1 for i in range(4)]
            return w[0] & ~(mask << 8 * byte) | (w[3] & mask & 0x7f) << 8 * byte

        self.check(cases, reference, INTS)


if __name__ == '__main__':
    unittest.main()
