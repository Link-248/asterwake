"""Floating results, rounded once, checked as raw words including the sign of zero."""
from fractions import Fraction
import itertools
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Case, Translated, NAN32, amp, bits, fp, halves, slots, uniform_inputs, vectors
from test_dmsh_ampere_convert import decode, encode, to_integer
from test_dmsh_maxwell_rules import PT, i20, signed, word


def immediate(x):
    raw = bits(x)
    assert raw & 4095 == 0
    return i20(signed(raw) >> 12)


def half(raw, mode):
    value, negative = decode(raw, 2)
    return encode(value, negative, 1, mode)


# Both sides of halfway, the first subnormal, the transition to normal, and
# overflow. Mesa NAK's 65536 -> 0x7bff toward zero is in InstEmitAmpereAlu.cs.
HALF_INPUTS = [0, 1, 0x33000000 - 1, 0x33000000, 0x33000001, bits(2**-24),
               bits(2**-14 - 2**-25), bits(2**-14), 0x3f800fff, 0x3f801000, 0x3f801001,
               0x3f803000, bits(65504), bits(65519), bits(65520), bits(65536), 0x7f800000]
NARROW = [(0x12345678, x | sign, 0, 0) for x in HALF_INPUTS for sign in (0, 1 << 31)]
INTS = [(0, x, 0, 0) for x in (0, 1, 2049, 65504, 65520, 65536, 0x1000001, 0x1000003,
                                0x7fffffff, 0x80000000, 0x80000001, 0xfeffffff, 0xffffffff)]
FRACTIONS = [(0, bits(s * x), 0, 0) for x in (1.25, 1.5, 2.5, 3.75, 126.5, 127.5, 255.5, 32767.5,
                                              65535.5, 2**23 - 0.5) for s in (1, -1)]


def narrow(sm86):
    for mode in range(4):
        want = [half(b, mode) for _, b, _, _ in NARROW]
        if sm86:
            for form in (1, 4, 5, 6):
                lit = bits(-1 - 2**-11)
                fields = slots(form, lit, False) + [(75, 2, 1), (84, 2, 2), (78, 2, mode)]
                code = uniform_inputs() + [amp.inst(form << 9 | 0x104, 0, 0, fields)]
                yield Case(f'F2F half form {form} mode {mode}', code,
                           [half(lit, mode)] * len(want) if form == 4 else want)
        else:
            for name, op, src in [('R', 0x5ca8, [(20, 8, 5)]), ('C', 0x4ca8, [(34, 5, 3), (20, 14, 1)])]:
                yield Case(f'F2F.{name} half mode {mode}', [word(op, 0, 9, *src, (39, 2, mode))], want)
            for x in (-1 - 2**-11, 1 + 3 * 2**-11, 65536.0, -2**-25):
                op = word(0x38a8, 0, 9, *immediate(x), (39, 2, mode))
                yield Case(f'F2F.I half {x} mode {mode}', [op], [half(bits(x), mode)] * len(want))


def integers():
    for form, mode in itertools.product((1, 4, 5, 6), range(4)):
        lit = 0xfeffffff
        src = slots(form, lit, False) + [(84, 2, 2), (78, 2, mode)]
        kinds = [(size, sign) for size in (1, 2) for sign in (0, 1)]
        code = [amp.inst(form << 9 | 0x106, d, 0, src + [(75, 2, size), (74, 1, sign)])
                for d, (size, sign) in enumerate(kinds)]
        want = []
        for _, b, _, _ in INTS:
            u = lit if form == 4 else b
            want.append(tuple(encode(Fraction(signed(u) if sign else u), int(sign and signed(u) < 0), size, mode)
                              for size, sign in kinds))
        yield Case(f'I2F signed/unsigned half/single form {form} mode {mode}', uniform_inputs() + code, want)


def integral():
    # Observe the floating and integer results separately. In particular
    # rounding a negative fraction down differs from rounding it toward zero.
    for form, mode in itertools.product((1, 4, 5, 6), range(4)):
        lit = bits(-127.5)
        src = slots(form, lit, False) + [(84, 2, 2), (78, 2, mode)]
        code = [amp.inst(form << 9 | 0x107, 0, 0, src + [(75, 2, 2)])]
        code += [amp.inst(form << 9 | 0x105, 1 + k, 0, src + [(75, 2, k), (72, 1, 1)]) for k in range(3)]
        want = []
        for _, b, _, _ in FRACTIONS:
            number = to_integer(decode(lit if form == 4 else b, 2)[0], mode)
            want.append((bits(number), *(min(n - 1, max(-n, number)) for n in (128, 32768, 1 << 31))))
        yield Case(f'FRND and F2I.S8/S16/S32 form {form} mode {mode}', uniform_inputs() + code, want)


def value(x):
    return NAN32 if math.isnan(x) else bits(x)


INF = 0x7f800000
NUMBERS = [(bits(3.5), bits(-2.0), bits(0.75)), (bits(-0.25), bits(4), bits(-1.25)),
           (0x3f800001, 0x3f7ffffe, bits(-1)), (0, INF, bits(2)), (INF, 0, bits(-2)),
           (0x80000000, bits(-4), bits(1)), (0, 0, bits(1)), (0x80000000, 0x80000000, bits(1)),
           (0x7fc00001, 0, bits(1)), (0, 0xffc12345, bits(-1)), (INF, INF | 1 << 31, 0),
           (1, 0x80000001, 0), (0x00800000, 0x807fffff, 0), (0x007fffff, bits(2), 0)]


def fused(a, b, c):
    # (1 + 2^-23)(1 - 2^-23) - 1 is -2^-46. Rounding the
    # product before adding would return zero.
    if all(map(math.isfinite, (a, b, c))) and a * b and c:
        return encode(Fraction(a) * Fraction(b) + Fraction(c), int(a * b + c < 0), 2, 0)
    return value(a * b + c)


def maxwell():
    for name, base, src in [('R', 0x5c00, [(20, 8, 5)]), ('C', 0x4c00, [(34, 5, 3), (20, 14, 1)]),
                            ('I', 0x3800, immediate(-1.5))]:
        rows = [(fp(a), -1.5 if name == 'I' else fp(b), fp(c)) for a, b, c in NUMBERS]
        fma = {'I': 0x3280, 'R': 0x5980, 'C': 0x4980}[name]
        ops = [word(base | 0x58, 0, 4, *src), word(base | 0x58, 1, 4, *src, (49, 1, 1), (48, 1, 1)),
               word(fma, 2, 4, *src, (39, 8, 6))]
        yield Case(f'FADD FFMA.{name}', ops,
                   [(value(a + b), value(-a + abs(b)), fused(a, b, c)) for a, b, c in rows])
    yield Case('FADD32I', [word(0x0800, 0, 4, (20, 32, 0x3f800001))],
               [value(fp(a) + fp(0x3f800001)) for a, b, c in NUMBERS])


def ampere():
    for form in range(1, 8):
        lit = bits(-1.5)
        two = slots(form, lit, False)
        three = slots(form, lit)
        code = [amp.inst(form << 9 | 0x21, 0, 4, two),
                amp.inst(form << 9 | 0x20, 1, 4, two + [(84, 3, 4)]),
                amp.inst(form << 9 | 0x23, 2, 4, three),
                amp.inst(form << 9 | 0x23, 3, 4, three + [(76, 1, 1)])]
        want = []
        for x, y, z in NUMBERS:
            a, b, c = fp(x), fp(lit if form == 4 else y), fp(lit if form == 2 else z)
            rhs = fp(lit) if form == 2 else b
            fma = fused(a, b, c)
            # Direct3D 9 zero product, cited in InstEmitAmpereAlu.cs, EmitFmz.
            want.append((value(a + rhs), value(a * rhs), fma, bits(c) if a == 0 or b == 0 else fma))
        yield Case(f'FADD FMUL FFMA and FFMA.FMZ form {form}', uniform_inputs() + code, want)


ORDER = [(bits(a), bits(b)) for a, b in [(0, -1), (-1, 0), (3, 3), (-3, -2), (2, 1),
                                         (math.inf, 1), (-math.inf, math.inf), (-0., 1)]]


def minmax(sm86):
    for i in (range(1, 8) if sm86 else ('R', 'C', 'I')):
        lit = bits(-1.5)
        if sm86:
            fields = slots(i, lit, False) + [(87, 3, PT)]
            ops = uniform_inputs() + [amp.inst(i << 9 | 9, d, 4, fields + [(90, 1, d)]) for d in (0, 1)]
        else:
            op, src = {'R': (0x5c60, [(20, 8, 5)]), 'I': (0x3860, immediate(-1.5)),
                       'C': (0x4c60, [(34, 5, 3), (20, 14, 1)])}[i]
            ops = [word(op, d, 4, *src, (39, 3, PT), (42, 1, d)) for d in (0, 1)]
        yield Case(f'FMNMX {i}', ops,
                   [tuple(sorted([x, lit if i in (2, 4, 'I') else y], key=fp)) for x, y in ORDER])


PAIRS = [(halves(a, b), halves(c, d), halves(e, f), bits(k))
         for a, b, c, d, e, f, k in [(1, -2, 3, 4, -5, 1, 1.5), (-3, 0.25, 0.5, -2, 4, 3, -1.25),
                                      (2**-14, 2**-24, 1.5, 1, 0, 0, 2), (1, 3, 2**-11, 2**-10, 1, -2, -3)]]
LITERAL = halves(2, -0.5)


def pair(raw):
    return struct.unpack('<ee', raw.to_bytes(4, 'little'))


def packed(a, b, c):
    return (halves(*(x + y for x, y in zip(a, b))), halves(*(x * y for x, y in zip(a, b))),
            halves(*(x * y + z for x, y, z in zip(a, b, c))))


def maxwell_halves():
    b = [(20, 8, 5)]
    c = [(34, 5, 3), (20, 14, 3)]
    imm = [(20, 10, (LITERAL >> 6) & 1023), (30, 9, (LITERAL >> 22) & 511), (56, 1, LITERAL >> 31)]
    for name, src, add, mul, fma in [('R', b, 0x5d10, 0x5d08, 0x5d00), ('I', imm, 0x7a00, 0x7800, 0x7000),
                                     ('C', c, 0x7a80, 0x7880, 0x7080)]:
        ops = [word(add, 0, 4, *src), word(mul, 1, 4, *src), word(fma, 2, 4, *src, (39, 8, 6))]
        want = []
        for x, y, z, k in PAIRS:
            right = {'R': pair(y), 'I': pair(LITERAL), 'C': (fp(k),) * 2}[name]
            want.append(packed(pair(x), right, pair(z)))
        yield Case(f'HADD2 HMUL2 HFMA2.{name}', ops, want)
    yield Case('HFMA2.Rc', [word(0x6080, 0, 4, *c, (39, 8, 5))],
               [packed(pair(x), pair(y), (fp(k),) * 2)[2] for x, y, z, k in PAIRS])
    yield Case('HADD2 HMUL2 32I', [word(op, d, 4, (20, 32, LITERAL)) for d, op in enumerate((0x2c00, 0x2a00))],
               [packed(pair(x), pair(LITERAL), pair(z))[:2] for x, y, z, k in PAIRS])


def ampere_halves():
    for form in range(1, 8):
        ops = [amp.inst(form << 9 | op, d, 4, slots(form, LITERAL, d >= 2))
               for d, op in enumerate((0x30, 0x32, 0x31, 0x35))]
        want = []
        for x, y, z, _ in PAIRS:
            a, b, c = pair(x), pair(y), pair(z)
            two = packed(a, pair(LITERAL) if form in (2, 4) else b, c)
            three = packed(a, pair(LITERAL) if form == 4 else b, pair(LITERAL) if form == 2 else c)
            want.append((*two[:2], three[2], three[2]))
        yield Case(f'HADD2 HMUL2 HFMA2 HFMA2.MMA form {form}', uniform_inputs() + ops, want)


# Exact powers of two only. Check the sign and exponent, without choosing
# a tolerance for an approximate result or requiring a particular NaN payload.
POWERS = [(bits(2.0**n), bits(2.0**n), bits(n), halves(2.0**n, 2.0**-n))
          for n in (-8, -4, -2, 0, 2, 4, 8)]


def functions(sm86):
    for form in ((1, 4, 5, 6) if sm86 else (1,)):
        code, want = [], []
        for d, mode in enumerate((3, 4, 5, 8)):  # log2, reciprocal, reciprocal sqrt, sqrt
            if sm86:
                fields = slots(form, bits(4), False) + [(74, 6, mode)]
                code += [amp.inst(form << 9 | 0x108, d, 0, fields)]
            else:
                code += [word(0x5080, d, 5, (20, 4, mode))]
        for _, _, exponent, _ in POWERS:
            n = 2 if form == 4 else int(fp(exponent))
            want.append(tuple(map(bits, (n, 2.0**-n, 2.0**(-n//2), 2.0**(n//2)))))
        yield Case(f'MUFU form {form}', (uniform_inputs() if sm86 else []) + code, want)

    exp = amp.inst(0x308, 0, 0, [(32, 8, 6), (74, 6, 2)]) if sm86 else word(0x5080, 0, 6, (20, 4, 2))
    yield Case('MUFU.EX2', [exp], [row[0] for row in POWERS])
    if sm86:
        code = [amp.inst(0x308, high, 0, [(32, 8, 7), (60, 2, high), (73, 1, 1), (74, 6, 4)])
                for high in (0, 1)]
        yield Case('MUFU.RCP.F16 H0/H1', code, [(pair >> 16, pair & 65535) for *_, pair in POWERS])


def compare():
    for form in range(1, 8):
        lit = bits(-1.5)
        for mode in (range(16) if form == 1 else (1, 5, 10, 13)):
            src = slots(form, lit, False)
            fields = src + [(76, 4, mode), (87, 3, PT)]
            code = [amp.inst(form << 9 | 0x0a, 0, 4, fields),
                    amp.inst(form << 9 | 0x0b, 0, 4, fields + [(81, 3, 0), (84, 3, 1)]),
                    amp.inst(0x803, 1, 255, [(32, 32, 3)]),
                    amp.inst(form << 9 | 8, 2, 4, src + [(87, 3, 0)])]
            want = []
            for x, y, _ in NUMBERS:
                a, b = fp(x), fp(lit if form in (2, 4) else y)
                # The unordered tests also succeed when either argument is NaN.
                if math.isnan(a) or math.isnan(b):
                    result = mode >= 8
                else:
                    result = (False, a < b, a == b, a <= b, a > b, a != b, a >= b, True)[mode % 8]
                want.append((bits(result), 1 if result else 2, value(a if result else b)))
            yield Case(f'FSET FSETP FSEL form={form} comparison={mode}', uniform_inputs() + code, want)


def half_compare():
    # HSET2 writes two masks or two half-precision 1s. HSETP2 writes
    # either one predicate per component, or the AND and its complement.
    for form, horizontal in itertools.product(range(1, 8), (0, 1)):
        src = slots(form, LITERAL, False)
        cond = src + [(71, 1, horizontal), (76, 4, 1), (87, 3, PT)]
        code = [amp.inst(form << 9 | 0x33, 0, 4, cond),
                amp.inst(form << 9 | 0x34, 0, 4, cond + [(81, 3, 0), (84, 3, 1)]),
                amp.inst(0x803, 1, 255, [(32, 32, 3)])]
        code += [amp.inst(form << 9 | 0x40, 2 + inv, 4, src + [(87, 3, PT), (90, 1, inv)]) for inv in (0, 1)]
        want = []
        for x, y, *_ in PAIRS:
            sides = list(zip(pair(x), pair(LITERAL if form in (2, 4) else y)))
            lower, upper = (a < b for a, b in sides)
            mask = (0x3c00 if horizontal else 65535) * (lower + (upper << 16))
            predicates = (1 if lower and upper else 2) if horizontal else lower + 2 * upper
            want.append((mask, predicates, halves(*map(min, sides)), halves(*map(max, sides))))
        yield Case(f'HSET2 HSETP2 HMNMX2 form={form} horizontal={horizontal}', uniform_inputs() + code, want)


PACK = [(bits(a), bits(b), 0x7bff8001, 0) for a, b in
        [(0., -0.), (1.25, -3), (-1 - 2**-11, 1 + 3 * 2**-11), (65536, -65536), (2**-25, -2**-25)]]


def pack():
    # Mesa NAK OpF2FP (InstEmitAmpereAlu.cs). The two inputs are deliberately
    # different even when their nearest halves would round to zero.
    literal = bits(-1 - 2**-11)
    for u in (False, True):
        for form in ((1, 2, 4) if u else range(1, 8)):
            src = slots(form, literal, False)
            code = amp.load_uniform() if u else uniform_inputs()
            if u:
                src += [(75, 2, 1), (84, 2, 2), (91, 1, 1)]
            code += [amp.inst(form << 9 | (0xba if u else 0x3e), m, 4, src + [(79, 2, m)]) for m in range(4)]
            if u:
                code += [amp.from_uniform(i, i) for i in range(4)]
            want = []
            for a, b, *_ in PACK:
                right = literal if form in (2, 4) else b
                want.append(tuple((half(a, m) << 16) | half(right, m) for m in range(4)))
            yield Case(f'F2FP uniform={u} form={form}', code, want)
    for form in (1, 4, 5, 6):
        src = slots(form, literal) + [(78, 1, 1)]
        code = [amp.inst(form << 9 | 0x3e, i, 255, src + [(72, 1, i)]) for i in (0, 1)]
        want = []
        for _, b, c, _ in PACK:
            low = half(literal if form == 4 else b, 0)
            want.append((c << 16 | low, (c & 0xffff0000) | low))
        yield Case(f'F2FP.MERGE_C H0/H1 form={form}', uniform_inputs() + code, want)


def int_pack():
    literal = 0x80000081
    for form in (1, 4, 5, 6):
        src = slots(form, literal, False)
        ops = [amp.inst(form << 9 | 0x45, i, 0, src + [(74, 1, i)]) for i in (0, 1)]
        want = []
        for _, b, *_ in INTS:
            x = literal if form == 4 else b
            want.append((bits(x), bits(signed(x))))
        yield Case(f'I2FP.U32/S32 form={form}', uniform_inputs() + ops, want)


# Positive binary32 values on either side of a word boundary and the
# largest representable one below 2^64. All truncations fit in two words.
U64 = [(0, bits(x), 0, 0) for x in (0, 0.75, 1.75, 2**32 - 256, 2**32, 2**32 + 512,
                                   2**56 + 2**33, 2**63, 2**64 - 2**40)]


def truncate_pair():
    for form in (1, 4, 5, 6):   # in forms 2, 3 and 7 the third operand's sign bit is the size field; no compiler emits them
        # The F32 -> U64 truncation path (AF2i64) precedes the more
        # restrictive wide conversion decoder.
        lit = bits(2**32 + 512)
        code = uniform_inputs()
        src = slots(form, lit, False)
        code.append(amp.inst(form << 9 | 0x111, 0, 0, src + [(84, 2, 2), (75, 2, 3), (78, 2, 3)]))
        inputs = [lit if form == 4 else b for _, b, _, _ in U64]
        want = [(int(fp(x)), int(fp(x)) >> 32) for x in inputs]
        yield Case(f'F2I.U64.F32.TRUNC form={form}', code, want)


def double_words(x):
    return struct.unpack('<II', struct.pack('<d', x))


EXACT = [(1, 0.5, -0.5), (-2.5, 4.25, 3), (2**-40, 1., 2**-48), (2**20, -1.5, 2**-18)]
DOUBLES = [tuple(v for x in row for v in double_words(x)) for row in EXACT]


def doubles():
    # All arithmetic below is exact in binary64, including the sum after
    # multiplication. Immediate doubles supply the upper 32 bits.
    k = -1.5
    for form in range(1, 8):
        src = {1: [(32, 8, 6), (64, 8, 8)], 2: [(32, 32, double_words(k)[1]), (64, 8, 6)],
               3: [*amp.cbuf(4), (64, 8, 6)], 4: [(32, 32, double_words(k)[1]), (64, 8, 8)],
               5: [*amp.cbuf(2), (64, 8, 8)], 6: [(32, 6, 6), (64, 8, 8), (91, 1, 1)],
               7: [(32, 6, 8), (64, 8, 6), (91, 1, 1)]}[form]
        add = form in (1, 2, 3, 7)
        code = amp.load_uniform(6) if form >= 6 else []
        code += [amp.inst(form << 9 | 0x2b, 0, 4, src), amp.inst(form << 9 | (0x29 if add else 0x28), 2, 4, src)]
        want = []
        for a, b, c in EXACT:
            b = k if form == 4 else b
            c = k if form == 2 else c
            want.append((*double_words(a*b+c), *double_words(a+c if add else a*b)))
        yield Case(f'DFMA and {"DADD" if add else "DMUL"} form={form}', code, want)

    # Use equal B and C in the other layouts. The result stays defined
    # without assuming a source preference for the swapped encodings.
    for form in (2, 3, 4, 5, 6, 7):
        if form in (2, 4):
            src = [(32, 32, double_words(k)[1]), (64, 8, 12)]
            code = [amp.inst(0x802, 12 + i, 0, [(32, 32, v), (72, 4, 15)]) for i, v in enumerate(double_words(k))]
        else:
            src = [*(amp.cbuf(2) if form in (3, 5) else [(32, 6, 6), (91, 1, 1)]), (64, 8, 6)]
            code = amp.load_uniform(4) if form >= 6 else []
        code += [amp.inst(form << 9 | 0x29, 0, 4, src), amp.inst(form << 9 | 0x28, 2, 4, src)]
        want = []
        for a, b, _ in EXACT:
            rhs = k if form in (2, 4) else b
            want.append((*double_words(a + rhs), *double_words(a * rhs)))
        yield Case(f'DADD DMUL matched form {form}', code, want)

    for x in (-2.5, 1.5):
        src = [(32, 32, double_words(x)[1]), (75, 2, 3), (84, 2, 3)]
        for base in (0, 2):
            code = [amp.inst(0x913, 2*i, 0, src + [(78, 2, base + i)]) for i in (0, 1)]
            values = (round(x), math.floor(x), math.ceil(x), math.trunc(x))
            want = tuple(w for n in values[base:base+2] for w in double_words(n))
            yield Case(f'FRND.F64 immediate={x} modes={base},{base+1}', code, [want] * len(DOUBLES))


class Floating(Translated):
    @vectors
    def test_compare():
        yield True, NUMBERS, compare()

    @vectors
    def test_half_compare():
        yield True, PAIRS, half_compare()

    @vectors
    def test_pack():
        yield True, PACK, pack()

    @vectors
    def test_int_pack():
        yield True, INTS, int_pack()

    @vectors
    def test_truncate_pair():
        yield True, U64, truncate_pair()

    @vectors
    def test_doubles():
        yield True, DOUBLES, doubles()

    @vectors
    def test_functions():
        for sm86 in (False, True):
            yield sm86, POWERS, functions(sm86)

    @vectors
    def test_narrow():
        for sm86 in (False, True):
            yield sm86, NARROW, narrow(sm86)

    @vectors
    def test_integer_to_float():
        yield True, INTS, integers()

    @vectors
    def test_round_integer():
        yield True, FRACTIONS, integral()

    @vectors
    def test_specials():
        yield False, NUMBERS, maxwell()
        yield True, NUMBERS, ampere()

    @vectors
    def test_minmax():
        for sm86 in (False, True):
            yield sm86, ORDER, minmax(sm86)

    @vectors
    def test_halves():
        yield False, PAIRS, maxwell_halves()
        yield True, PAIRS, ampere_halves()


if __name__ == '__main__':
    unittest.main()
