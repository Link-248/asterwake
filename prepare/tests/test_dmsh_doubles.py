"""Double add, multiply and fused multiply-add of both architectures on a host without FP64, against exact fractions rounded once in each mode."""
from fractions import Fraction
import itertools
from pathlib import Path
from random import Random
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_rules as ampere
import test_dmsh_indexed_interp as fixture
from test_dmsh_maxwell_rules import RZ, word
import test_dmsh_maxwell_run as run

NEAREST, DOWN, UP, ZERO = range(4)
SIGN, INFINITY, NAN = 1 << 63, 0x7ff << 52, 0x7ff8 << 48
LARGEST = INFINITY - 1


def bits(x): return struct.unpack('<Q', struct.pack('<d', x))[0]
def words(v): return v & 0xffffffff, v >> 32
def is_nan(v): return v & ~SIGN > INFINITY
def is_infinite(v): return v & ~SIGN == INFINITY


def fraction(v):
    exponent, significand = v >> 52 & 0x7ff, v & (1 << 52) - 1
    f = Fraction(significand | (1 << 52 if exponent else 0)) * Fraction(2) ** (max(exponent, 1) - 1075)
    return -f if v & SIGN else f


def rounded(f, mode):
    """The binary64 nearest a non-zero fraction in the given direction"""
    sign, f = (SIGN, -f) if f < 0 else (0, f)
    away = mode == (DOWN if sign else UP)
    exponent = max(f.numerator.bit_length() - f.denominator.bit_length(), -1022)
    while exponent > -1022 and f < Fraction(2) ** exponent: exponent -= 1
    while f >= Fraction(2) ** (exponent + 1): exponent += 1
    scaled = f / Fraction(2) ** (exponent - 52)
    n, rest = divmod(scaled.numerator, scaled.denominator)
    rest = Fraction(rest, scaled.denominator)
    if (rest > Fraction(1, 2) or rest == Fraction(1, 2) and n & 1) if mode == NEAREST else rest and away: n += 1
    v = (exponent + 1022 << 52) + n if n >> 52 else n
    if v >= INFINITY: v = INFINITY if mode == NEAREST or away else LARGEST
    return v | sign


def multiply_add(a, b, c, mode):
    product = (a ^ b) & SIGN
    zero = 0 in (a & ~SIGN, b & ~SIGN)
    infinite = is_infinite(a) or is_infinite(b)
    if any(map(is_nan, (a, b, c))) or infinite and (zero or is_infinite(c) and product != c & SIGN): return NAN
    if infinite: return product | INFINITY
    if is_infinite(c): return c
    exact = fraction(a) * fraction(b) + fraction(c)
    if exact: return rounded(exact, mode)
    return product if product == c & SIGN else SIGN if mode == DOWN else 0


def reference(op, a, b, c, mode):
    if op == 'add': return multiply_add(a, bits(1.0), b, mode)
    if op == 'mul': return multiply_add(a, b, (a ^ b) & SIGN, mode)
    return multiply_add(a, b, c, mode)


def vectors(count):
    random = Random(7)
    edges = [0, SIGN, bits(1.0), bits(-1.0), bits(1.5), 1, SIGN | 1, 0xfffff << 32, (1 << 52) - 1, 1 << 52, LARGEST, SIGN | LARGEST, INFINITY, SIGN | INFINITY, NAN, INFINITY | 1,
             bits(1.0) + 1, bits(1.0) - 1, bits(2.0 ** 53), bits(3.0), bits(1 / 3), 1 << 31, 1 << 32, 0x8000000000000 | SIGN]
    out = [tuple(random.choice(edges) for _ in range(3)) for _ in range(count)]
    out += [(bits(1.0) + 1, bits(1.0) + 1, SIGN | bits(1.0) + 2), (bits(3.0), bits(1 / 3), bits(-1.0)), (bits(1.0), bits(1.0), bits(-1.0)), (1, 1, 0), (1, bits(0.5), 0), (3, bits(0.5), 0), (LARGEST, bits(2.0), SIGN | LARGEST)]
    for _ in range(count):   # near one another's scale, where the sums cancel, tie and carry
        exponent = random.choice((1, 60, 1023, 1500, 2040))
        near = lambda base, spread: random.getrandbits(1) << 63 | min(max(base + random.randint(-spread, spread), 0), 2046) << 52 | random.choice((random.getrandbits(52), random.getrandbits(6), random.getrandbits(6) << 46, (1 << 52) - 1 - random.getrandbits(4)))
        a, b = near(exponent, 3), near(1023, 3)
        out.append((a, b, near((a >> 52 & 0x7ff) + (b >> 52 & 0x7ff) - 1023, random.choice((1, 60, 120)))))
        out.append((a, near(a >> 52 & 0x7ff, 2) if random.getrandbits(1) else near(exponent, 60), near(exponent, 3)))
    # every fraction bit random, c near the product: the low halves' products and their carries reach the result (the vectors above mostly have empty low words)
    for _ in range(2 * count):
        a, b = (random.getrandbits(1) << 63 | random.randint(900, 1150) << 52 | random.getrandbits(52) for _ in range(2))
        spread = random.choice((0, 1, 3, 40))
        out.append((a, b, random.getrandbits(1) << 63 | (a >> 52 & 0x7ff) + (b >> 52 & 0x7ff) - 1023 + random.randint(-spread, spread) << 52 | random.getrandbits(52)))
    # a product less nearly itself
    out += [(a, b, multiply_add(a, b, 0, ZERO) ^ SIGN) for a, b, _ in out[count:]]
    return [tuple(NAN if is_nan(v) else v for v in vector) for vector in out]


def immediate(v): return v & 0xffffffff00000000


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires dmsh_xlate and SPIR-V Tools')
class Doubles(unittest.TestCase):

    def compare(self, got, want, **labels):
        with self.subTest(**labels): self.assertEqual(hex(got), hex(want))

    def test_maxwell(self):
        """a, b, c in R4, R6, R8 and c3[0..5]"""
        k = bits(-1.5)
        imm = (20, 19, k >> 44 & 0x7ffff), (56, 1, k >> 63)
        reg, cb, rc = (20, 8, 6), ((20, 14, 2), (34, 5, 3)), (39, 8, 8)
        cases = []
        for mode in range(4):
            for name, opcode, second in (('add', 0x5c70, (reg,)), ('add', 0x4c70, cb), ('add k', 0x3870, imm)):
                for na, aa, nb, ab in itertools.product((0, 1), repeat=4) if second == (reg,) else ((1, 0, 0, 0),):
                    cases.append((name, mode, (na, aa, nb, ab, 0), word(opcode, 0, 4, *second, (39, 2, mode), (48, 1, na), (46, 1, aa), (45, 1, nb), (49, 1, ab), (47, 1, 1))))
            for name, opcode, second in (('mul', 0x5c80, (reg,)), ('mul', 0x4c80, cb), ('mul k', 0x3880, imm)):
                for nb in (0, 1): cases.append((name, mode, (0, 0, nb, 0, 0), word(opcode, 0, 4, *second, (39, 2, mode), (48, 1, nb), (47, 1, 1))))
            for name, opcode, rest in (('fma', 0x5b70, (reg, rc)), ('fma', 0x4b70, (*cb, rc)), ('fma k', 0x3670, (*imm, rc)), ('fma', 0x5370, ((20, 14, 4), (34, 5, 3), (39, 8, 6)))):
                for nb, nc in itertools.product((0, 1), repeat=2): cases.append((name, mode, (0, 0, nb, 0, nc), word(opcode, 0, 4, *rest, (50, 2, mode), (48, 1, nb), (49, 1, nc), (47, 1, 1))))
        # CSET Rd on the zero and the negative flag: a result that is not a number sets both
        flag = lambda d, code: word(0x5098, d, code, (39, 3, 7))
        modules, log = run.translate([run.load_c3(6) + [code, flag(2, 10), flag(3, 21)] + [run.sts(i, run.SINK + i) for i in range(4)] + [run.EXIT] for *_, code in cases])
        self.assertNotIn('Invalid', log)
        pool = vectors(8)
        for (name, mode, mods, _), (module, asm) in zip(cases, modules):
            self.assertNotIn('OpTypeFloat 64', asm)
            for vector in pool if not any(mods) else pool[mode::4]:
                shared, *_ = run.execute(module, run.c3([w for v in vector for w in words(v)]))
                a, b, c = vector
                if name.endswith(' k'): b = k
                na, aa, nb, ab, nc = mods
                a, b, c = source(a, na, aa), source(b, nb, ab), source(c, nc)
                want = reference(name.split()[0], a, b, c, mode)
                labels = dict(op=name, mode=mode, mods=mods, a=hex(a), b=hex(b), c=hex(c))
                self.compare(shared[run.SINK] | shared[run.SINK + 1] << 32, want, **labels)
                self.compare(shared[run.SINK + 2] & 1, int(want & ~SIGN == 0 or is_nan(want)), flag='zero', **labels)
                self.compare(shared[run.SINK + 3] & 1, int(want > SIGN or is_nan(want)), flag='negative', **labels)

    def test_ampere(self):
        k = bits(-1.5)
        alu, inst = ampere.alu, fixture.ampere_inst
        cases = []
        for mode in range(4):
            rounding = 78, 2, mode
            for na, aa, nc, ac in itertools.product((0, 1), repeat=4):
                cases.append(('add', mode, (na, aa, nc, ac, 0), alu(0x29, 0, 4, RZ, 6, rounding, (72, 1, na), (73, 1, aa), (75, 1, nc), (74, 1, ac))))
            cases.append(('add', mode, (0, 0, 1, 0, 0), alu(0x29, 0, 4, 0, 2, rounding, (63, 1, 1), form=3)))
            cases.append(('add k', mode, (0,) * 5, alu(0x29, 0, 4, 0, k >> 32, rounding, form=2)))
            cases.append(('mul', mode, (0, 0, 1, 0, 0), alu(0x28, 0, 4, 6, RZ, rounding, (63, 1, 1))))
            cases.append(('mul', mode, (0,) * 5, alu(0x28, 0, 4, 2, RZ, rounding, form=5)))
            cases.append(('mul k', mode, (0,) * 5, alu(0x28, 0, 4, k >> 32, RZ, rounding, form=4)))
            for nb, nc in itertools.product((0, 1), repeat=2): cases.append(('fma', mode, (0, 0, nb, 0, nc), alu(0x2b, 0, 4, 6, 8, rounding, (63, 1, nb), (75, 1, nc))))
            cases.append(('fma', mode, (0,) * 5, alu(0x2b, 0, 4, 2, 8, rounding, form=5)))
            cases.append(('fma', mode, (0,) * 5, alu(0x2b, 0, 4, 6, 4, rounding, form=3)))
            cases.append(('fma k', mode, (0,) * 5, alu(0x2b, 0, 4, k >> 32, 8, rounding, form=4)))
        header = bytearray(0x80)
        struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
        header[0x48] = 15
        clear = [inst(0x802, i, 0, [(32, 32, 0), (72, 4, 15)]) for i in range(4)]
        modules, _ = run.translate([bytes(header) + b''.join(clear + ampere.load(6) + [code, ampere.EXIT]) for *_, code in cases], 'ps', arch='sm86', fout={'0': 'uint'})
        pool = vectors(12)
        for (name, mode, mods, _), (module, asm) in zip(cases, modules):
            self.assertNotIn('OpTypeFloat 64', asm)
            for vector in pool if name == 'fma' and not any(mods) else pool[mode::4]:
                env = run.Env(module, {('c3', i): w for i, w in enumerate(w for v in vector for w in words(v))})
                for _ in run.Lane(env, 0).run(): pass
                got = {}
                for _, path, v in env.out: got.update({path[0]: v} if path else dict(enumerate(v)))
                a, b, c = vector
                if name.endswith(' k'): b = k
                na, aa, nb, ab, nc = mods
                a, b, c = source(a, na, aa), source(b, nb, ab), source(c, nc)
                self.compare(got[0] | got[1] << 32, reference(name.split()[0], a, b, c, mode), op=name, mode=mode, mods=mods, a=hex(a), b=hex(b), c=hex(c))


def source(v, negative=0, absolute=0):
    if absolute: v &= ~SIGN
    return v ^ SIGN if negative else v


class Reference(unittest.TestCase):
    def test_against_the_host(self):
        """The reference's nearest mode is the host's own arithmetic"""
        for a, b, _ in vectors(40):
            if INFINITY in (a & ~SIGN, b & ~SIGN) or is_nan(a) or is_nan(b): continue
            x, y = (struct.unpack('<d', struct.pack('<Q', v))[0] for v in (a, b))
            self.assertEqual(reference('add', a, b, 0, NEAREST), bits(x + y))
            self.assertEqual(reference('mul', a, b, 0, NEAREST), bits(x * y))


if __name__ == '__main__':
    unittest.main()
