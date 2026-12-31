"""Sums, shifts, fields and conditions observed at the output of translated programs."""
import itertools
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Case, Translated, MASK, amp, fixture, slots, uniform_inputs, vectors
import test_dmsh_maxwell_bitfield as field
import test_dmsh_maxwell_flo as leading
from test_dmsh_maxwell_iadd import instruction as add
from test_dmsh_maxwell_iadd_sat import encode as sat_add
from test_dmsh_maxwell_rules import PT, RZ, i20, select, signed, word
from test_dmsh_maxwell_shf import encode as funnel
from test_dmsh_prmt import expected as permute

M = MASK
H = 1 << 31
EDGES = (0, 1, H - 1, H, M - 1, M)
PAIRS = [(a, b, a ^ b, b ^ H) for a, b in itertools.product(EDGES, repeat=2)]
# Two little-endian pairs. Include equality at both ends, carry into a zero high
# word, a low word that breaks a tie, and both directions of signed overflow.
WIDE = [(M, M, 1, 0), (M, H - 1, 1, 0), (0, H, 1, 0), (0, H, 0, H),
        (1, H, 0, H), (0, M, 1, M), (M, 0, 1, 0), (0, 0, 0, 0),
        (1, 0, M, M), (0, H - 1, M, H), (M, M, M, M), (0, 0, 0, H)]
COUNTS = (0, 1, 7, 8, 15, 16, 30, 31, 32, 33, 63, 64, 65, 255)
FIELDS = [(x, pos | width << 8, 0x5aa55aa5, 0)
          for pos, width, x in itertools.product(COUNTS, COUNTS, (0x81234567, 0x7fff0001))]
SHIFTS = [(x, k, hi, 0) for x, hi in ((0x81234567, 0x87654321), (0x40000001, 0x12345678), (M, 0))
          for k in (*COUNTS, H, M)]
MASKS = [(pos, width, 0, 0) for pos, width in itertools.product((0, 1, 17, 31, 32, 33, M), (*COUNTS, H, M))]


def flag(dest, cc):
    return word(0x5098, dest, cc, (39, 3, PT))


def limbs(a, b, subtract):
    """One unbounded sum or difference. Z includes both words. C on subtraction means no borrow."""
    value = a - b if subtract else a + b
    sv = signed(a, 64) + (-1 if subtract else 1) * signed(b, 64)
    return (value, value >> 32, -int(value >= (0 if subtract else 1 << 64)),
            -int(value % (1 << 64) == 0), -int(value >> 63 & 1), -int(not -(1 << 63) <= sv < (1 << 63)))


def maxwell_carries():
    for sub in (0, 1):
        results = [limbs(x | y << 32, z | w << 32, sub) for x, y, z, w in WIDE]
        for form, lo, hi in [('R', 6, 7), ('C', (3, 8), (3, 12))]:
            code = [add(form, lo, sub, False, True, 0, 4), add(form, hi, sub, True, True, 1, 5)]
            yield Case(f'IADD.{form}.CC + X.CC sub={sub}', code + [flag(2, 22), flag(3, 10)],
                       [v[:4] for v in results])
            yield Case(f'IADD.{form}.CC + X.CC flags sub={sub}', code + [flag(2, 21), flag(3, 23)],
                       [(v[0], v[1], *v[4:]) for v in results])

    for name, opcode, operand in [('I', 0x36d0, i20(-1)), ('C', 0x4bd0, ((34, 5, 3), (20, 14, 1)))]:
        for n in (0, 1, 31):
            ins = word(opcode, 0, 4, *operand, (39, 5, n), (47, 1, 1), (48, 3, PT))
            sums = [((a << n) & M) + (M if name == 'I' else b) for a, b, _, _ in WIDE]
            yield Case(f'LEA.{name}.CC shift={n}', [ins, flag(1, 22)], [(v, -(v >> 32)) for v in sums])


# Double each seed to establish CF, ZF and OF before doing the clamped
# operation. Every operand pair runs with both values of each flag.
SATURATION = [(a, b, seed, 0) for a, b in (
    (H-1, 1), (H, M), (H, 1), (H-1, M), (0, H), (1, H), (M, H-1),
    (H, H), (H-1, H-1), (M, 1), (0, 0), (1, 0), (H+1, M), (H-2, 1))
    for seed in (0, H, H-1, M)]


def saturation():
    for form, rhs in [('R', 5), ('C', (3, 4)), ('I', 1), ('I', -2), ('32i', H), ('32i', H-1)]:
        for mode in ((0, 1, 2) if form in ('R', 'C') else (0, 2)):
            code = [add('R', 6, 0, False, True, RZ, 6), sat_add(form, rhs, mode)[0],
                    flag(2, 10), flag(3, 23), add('R', RZ, 0, True, False, 1, RZ)]
            want = []
            for x, y, seed, _ in SATURATION:
                a, b = signed(x), signed(y if form in ('R', 'C') else rhs)
                result = (a + b, a - b, b - a)[mode]
                carry, low = divmod(2 * seed, 1 << 32)
                overflow = not -H <= 2 * signed(seed) < H
                want.append((min(H - 1, max(-H, result)), carry, -int(low == 0), -int(overflow)))
            yield Case(f'IADD.SAT.{form} operand={rhs} mode={mode} flag preservation', code, want)


def ampere_carries():
    # Mesa NAK OpIAdd3, referenced in InstEmitAmpereAlu.cs. Consume *both*
    # predicates on the next word, then check them separately as well.
    for u in (False, True):
        for form in ((1, 2, 4) if u else range(1, 8)):
            zero, op = (63, 0x90) if u else (RZ, 0x10)
            setup = amp.load_uniform() if u else uniform_inputs()
            lo = amp.inst(form << 9 | op, 0, 4, [*slots(form, M), (91, 1, u), (81, 3, 0), (84, 3, 1), *amp.NO_CARRY])
            hi = amp.alu(op, 1, 7, zero, zero, (74, 1, 1), (87, 3, 0), (77, 3, 1), *amp.NO_PREDICATES, uniform=u)
            if u:
                observe = [amp.from_uniform(0, 0), amp.from_uniform(1, 1),
                           amp.inst(0x883, 2, 63, [(32, 32, 3), (91, 1, 1)]), amp.from_uniform(2, 2)]
            else:
                observe = [amp.inst(0x803, 2, RZ, [(32, 32, 3)])]
            want = []
            for a, b, c, d in TRIPLES:
                total = a + (M if form == 4 else b) + (M if form == 2 else c)
                carry, low = divmod(total, 1 << 32)
                want.append((low, d + carry, (0, 1, 3)[carry]))
            yield Case(f'{"U" if u else ""}IADD3 + X form {form}', setup + [lo, hi] + observe, want)


TRIPLES = [(0, 0, 0, M), (M, 0, 1, 0), (M, M, 1, 0), (M, M, 2, M), (M, M, M, H),
           (H, 1, H - 1, 42), (1, 2, 4, 8), (0x80000001, 0x12345678, 0x76543210, 0)]


def maxwell_fields():
    # Inserting and extracting each range in one program also checks which
    # bits of the original base survive. Counts and offsets are unsigned bytes.
    for reverse in (0, 1):
        values = []
        for x, control, base, _ in FIELDS:
            offset, width = control & 255, control >> 8
            source = int(f'{x:032b}'[::-1], 2) if reverse else x
            limit = (1 << width) - 1
            field = (source >> offset) & limit
            sign_field = (signed(source) >> offset) & limit
            merged = (base & ~(limit << offset)) | ((x & limit) << offset)
            values.append((field, signed(sign_field, width) if width else 0, merged))
        yield Case(f'BFE.U/S reverse={reverse} and BFI',
                   [word(0x5c00, s, 4, (20, 8, 5), (40, 1, reverse), (48, 1, s)) for s in (0, 1)] +
                   [word(0x5bf0, 2, 4, (20, 8, 5), (39, 8, 6))], values)


def with_codes(label, setup, ins, values):
    # Compare the written word and the flags it gives to the next two CSETs.
    code = [*setup, ins | 1 << 47, flag(1, 10), flag(2, 21)]
    return Case(label, code, [(x, -int((x & M) == 0), -int(bool(x & H))) for x in values])


FIELD_CODES = [(x, control, base) for x, base in ((0, M), (H + 1, 0), (H - 1, H), (M, 1))
               for control in (0, 0x11f, 0x120, 0x21f, 0x1f01, 0x2000, 0xff00, 0xffff)]


def field_codes():
    # Alias the destination to A. Also replace the control or the base
    # itself, so computing flags from a re-read source cannot pass.
    for mode, reverse in field.MODES:
        for form, b in [('R', 5), ('C', (3, 4)), ('I', 0x11f), ('I', 0x2000)]:
            args = field.encode(mode, reverse, form, b, 6 if mode == 'insert' else None, a=0)
            yield with_codes(f'{mode}.{form}.CC reverse={reverse} range={b}', [fixture.maxwell_mov_c(0, 3, 0)],
                             args[0], (field.expected(row, *args) for row in FIELD_CODES))
    for form, b, base, alias in [('Rc', 0, (3, 8), 1), ('R', 5, 0, 2), ('C', (3, 4), 0, 2)]:
        args = field.encode('insert', False, form, b, base)
        yield with_codes(f'BFI.{form}.CC alias {alias}', [fixture.maxwell_mov_c(0, 3, alias)], args[0],
                         (field.expected(row, *args) for row in FIELD_CODES))


LEADING = [(x,) for x in (0, 1, 2, 3, 0x40000000, H - 1, H, H + 1, M - 1, M)]


def leading_codes():
    for form, b in [('R', 0), ('C', (3, 0)), ('I', -2), ('I', 1), ('I', 0)]:
        for sign, shift, invert in itertools.product((0, 1), (0, 1), (0,) if form == 'I' else (0, 1)):
            args = leading.encode(form, b, sign, shift, invert)
            setup = [fixture.maxwell_mov_c(0, 3, 0)] if form == 'R' else []
            yield with_codes(f'FLO.{form}.CC source={b} sign={sign} shift={shift} inv={invert}', setup, args[0],
                             (leading.expected(row, *args) for row in LEADING))


def ampere_fields():
    # PTX bmsk (InstEmitAmpereAlu.cs). The immediate and uniform source
    # layouts must apply the same endpoint rule as the register layout.
    for form, wrap in itertools.product(range(1, 8), (0, 1)):
        count = 32 if form == 2 else 33
        src = slots(form, count, third=False)
        code = uniform_inputs() + [amp.inst(form << 9 | 0x1b, 0, 4, src + [(75, 1, wrap)])]
        results = []
        for a, b, _, _ in MASKS:
            n = count if form in (2, 4) else b
            start, size = (a % 32, n % 32) if wrap else (a, n)
            results.append(sum(1 << i for i in range(32) if start <= i < start + size))
        yield Case(f'BMSK form {form} wrap={wrap}', code, results)


def shifts(sm86):
    # Recover the two halves of a shifted 64-bit value independently. A shift
    # of exactly 64 differs from a shift by zero unless wrapping is requested.
    for right, wrap in itertools.product((0, 1), repeat=2):
        if sm86:
            ops = [amp.alu(0x19, d, 4, 5, 6, (73, 2, 1), (75, 1, wrap), (76, 1, right), (80, 1, d))
                   for d in (0, 1)]
        else:
            low = word(0x5cf8, 0, 4, (20, 8, 5), (37, 2, 2), (39, 8, 6), (50, 1, wrap))
            high = word(0x5bf8, 1, 4, (20, 8, 5), (37, 2, 2), (39, 8, 6), (50, 1, wrap))
            # The unshifted end is zero. SHF.R.HI on Maxwell selects a
            # different control mode, so use an ordinary funnel for both.
            ops = [low, word(0x5cf8, 1, 6, (20, 8, 5), (37, 2, 2), (39, 8, RZ), (50, 1, wrap))] if right else [
                word(0x5bf8, 0, RZ, (20, 8, 5), (37, 2, 2), (39, 8, 4), (50, 1, wrap)), high]
        want = []
        for a, k, b, _ in SHIFTS:
            n = k % 64 if wrap else min(k, 64)
            pair = a | b << 32
            result = pair >> n if right else pair << n
            want.append((result, result >> 32))
        yield Case(f'SHF.U64 right={right} wrap={wrap}', ops, want)

    for wrap in (0, 1):
        if sm86:
            ops = [amp.alu(0x19, 0, 4, 5, RZ, (73, 2, 3), (75, 1, wrap)),
                   amp.alu(0x19, 1, 4, 5, RZ, (73, 2, 3), (75, 1, wrap), (76, 1, 1)),
                   amp.alu(0x19, 2, RZ, 5, 4, (73, 2, 2), (75, 1, wrap), (76, 1, 1), (80, 1, 1))]
        else:
            ops = [word(op, d, 4, (20, 8, 5), (39, 1, wrap)) for d, op in enumerate((0x5c48, 0x5c28, 0x5c29))]
        values = []
        for a, k, _, _ in SHIFTS:
            n = k % 32 if wrap else min(k, 32)
            values.append((a << n, a >> n, signed(a) >> n))
        yield Case(f'word shifts wrap={wrap}', ops, values)


def shift_codes():
    # The condition codes describe the selected word, including when the
    # other half is nonzero. Use zero and sign as two separate outputs.
    for direction, wrap, imm in itertools.product(('left', 'right', 'right_hi'), (0, 1), (None, 31, 32, 63)):
        kind = 'u64' if direction == 'left' else 's64'
        instruction, *_ = funnel(direction, kind, wrap, imm)
        code = [instruction | 1 << 47, flag(1, 10), flag(2, 21)]
        want = []
        for a, count, c, _ in SHIFTS:
            raw = count if imm is None else imm
            n = raw % 64 if wrap else min(raw, 64)
            pair = a | c << 32
            shifted = pair << n if direction == 'left' else signed(pair, 64) >> n
            word = (shifted if direction == 'right' else shifted >> 32) & M
            want.append((word, -int(word == 0), -int(word >= H)))
        yield Case(f'SHF.CC {direction} wrap={wrap} immediate={imm}', code, want)


def maxwell_logic():
    for name, prefix, arg in [('R', 0x5c00, ((20, 8, 5),)), ('I', 0x3800, i20(-17)),
                              ('C', 0x4c00, ((20, 14, 1), (34, 5, 3)))]:
        inputs = [(a, M - 16 if name == 'I' else b) for a, b, _, _ in PAIRS]
        for inv in (0, 1):
            yield Case(f'POPC.{name} invert={inv}', [word(prefix | 8, 0, 0, *arg, (40, 1, inv))],
                       [(b ^ (M if inv else 0)).bit_count() for a, b in inputs])
        for mode, f in enumerate((int.__and__, int.__or__, int.__xor__, lambda x, y: y)):
            op = word(prefix | 0x40, 0, 4, *arg, (41, 2, mode), (44, 2, 3), (48, 3, 0), (40, 1, 1))
            results = [f(a, b ^ M) for a, b in inputs]
            yield Case(f'LOP.{name} mode={mode} !B NZ', [op, *select(0, 1)], [(x, int(x != 0)) for x in results])

    # A full immediate crosses the normal opcode and flag fields.
    literal = 0x89abcdef
    for inv_a, inv_b in itertools.product((0, 1), repeat=2):
        code = [word(0x0400, d, 4, (20, 32, literal), (53, 2, d), (55, 1, inv_a), (56, 1, inv_b))
                for d in range(4)]
        values = []
        for x, *_ in PAIRS:
            a, b = x ^ (M if inv_a else 0), literal ^ (M if inv_b else 0)
            values.append((a & b, a | b, a ^ b, b))
        yield Case(f'LOP32I invert A={inv_a} B={inv_b}', code, values)


def ampere_integer():
    for form in range(1, 8):
        src = slots(form, 0x80001032)
        start = uniform_inputs()
        triples = [(a, 0x80001032 if form == 4 else b, 0x80001032 if form == 2 else c) for a, b, c, _ in TRIPLES]
        for op, mod, fn, label in [
                (0x24, [(81, 3, PT), (87, 3, PT), (90, 1, 1)], lambda a, b, c: a*b+c, 'IMAD'),
                (0x12, [(72, 8, 0x96), (81, 3, PT), (87, 3, PT), (90, 1, 1)], lambda a, b, c: a ^ b ^ c, 'LOP3'),
                (0x16, [], lambda a, b, c: permute(a, c, b, 0), 'PRMT')]:
            yield Case(f'{label} form {form}', start + [amp.inst(form << 9 | op, 0, 4, src + mod)],
                       [fn(*v) for v in triples])
        # IMNMX uses just the two sources. Both signs of the same bits must
        # choose different words, even when the select predicate is inverted.
        for sign, inv in itertools.product((0, 1), repeat=2):
            f = max if inv else min
            operands = slots(form, H, third=False)
            op = amp.inst(form << 9 | 0x17, 0, 4, operands + [(73, 1, sign), (87, 3, PT), (90, 1, inv)])
            yield Case(f'IMNMX form {form} signed={sign} max={inv}', start + [op],
                       [f(a, H if form in (2, 4) else b, key=signed if sign else None) for a, b, _, _ in TRIPLES])


def ampere_bits():
    for form in (1, 4, 5, 6):
        src = slots(form, 0x80000011, third=False)
        ops = [amp.inst(form << 9 | op, i, RZ, src + extra)
               for i, (op, extra) in enumerate([(0x13, []), (0x109, []), (0x101, []), (0x100, [(81, 3, PT)])])]
        inputs = [0x80000011 if form == 4 else b for _, b, _, _ in PAIRS]
        yield Case(f'IABS POPC BREV FLO form {form}', uniform_inputs() + ops,
                   [(abs(signed(v)), v.bit_count(), int(f'{v:032b}'[::-1], 2), v.bit_length() - 1) for v in inputs])
    for form in range(1, 8):
        src = slots(form, 31, third=False)
        ops = [amp.inst(form << 9 | 0x1a, s, 4, src + [(73, 1, s)]) for s in (0, 1)]
        values = []
        for a, b, _, _ in PAIRS:
            n = 31 if form in (2, 4) else min(b, 32)
            values.append((a % (1 << n), signed(a, n) if n else 0))
        yield Case(f'SGXT signed and unsigned form {form}', uniform_inputs() + ops, values)


def relation(i, a, b):
    return (False, a < b, a == b, a <= b, a > b, a != b, a >= b, True)[i]


def maxwell_compare():
    forms = [('R', 0x5b00, ((20, 8, 5),)), ('I', 0x3600, i20(-1)), ('C', 0x4b00, ((20, 14, 1), (34, 5, 3)))]
    for name, prefix, arg in forms:
        inputs = [(a, M if name == 'I' else b, c) for a, b, c, _ in PAIRS]
        for sign, cmp in itertools.product((0, 1), range(8)):
            key = signed if sign else int
            fields = (*arg, (48, 1, sign), (49, 3, cmp))
            cond = (39, 3, PT)
            code = [word(prefix | 0x40, 0, 4, *fields, (39, 8, 6)),
                    word(prefix | 0x50, 1, 4, *fields, cond),
                    word(prefix | 0x60, 1, 4, *fields, cond), *select(0, 2), *select(1, 3)]
            want = []
            for a, b, c in inputs:
                yes = int(relation(cmp, key(a), key(b)))
                want.append((a if relation(cmp, key(c), 0) else b, -yes, yes, 1 - yes))
            yield Case(f'ICMP/ISET/ISETP.{name} signed={sign} cmp={cmp}', code, want)
        for sign in (0, 1):
            code = [word(dict(R=0x5c20, I=0x3820, C=0x4c20)[name], inv, 4, *arg, (48, 1, sign), (39, 3, PT),
                         (42, 1, inv)) for inv in (0, 1)]
            yield Case(f'IMNMX.{name} signed={sign}', code, [tuple(sorted((a, b), key=signed if sign else None))
                                                           for a, b, _ in inputs])
    yield Case('ICMP.Rc signed C < 0', [word(0x5340, 0, 4, (20, 14, 2), (34, 5, 3), (39, 8, 5),
                                             (48, 1, 1), (49, 3, 1))],
               [a if signed(c) < 0 else b for a, b, c, _ in PAIRS])


def wide_compare(sm86):
    for sign, cmp in itertools.product((0, 1), range(1, 7)):
        want = []
        for x, y, z, w in WIDE:
            a, b = x | y << 32, z | w << 32
            test = relation(cmp, signed(a, 64), signed(b, 64)) if sign else relation(cmp, a, b)
            want.append((int(test), int(not test)))
        if sm86:
            # ISETP.EX reads P0 from the low half before overwriting it.
            code = [amp.alu(0xc, 0, 4, 6, 0, (76, 3, cmp), (81, 3, 0), (84, 3, PT), (87, 3, PT)),
                    amp.alu(0xc, 0, 5, 7, 0, (72, 1, 1), (73, 1, sign), (76, 3, cmp),
                            (68, 3, 0), (81, 3, 0), (84, 3, 1), (87, 3, PT)),
                    amp.predicate(0, 0), amp.predicate(1, 1)]
        else:
            code = [add('R', 6, 1, False, True, RZ, 4),
                    word(0x5b60, 1, 5, (20, 8, 7), (39, 3, PT), (43, 1, 1), (48, 1, sign), (49, 3, cmp)),
                    *select(0, 0), *select(1, 1)]
        yield Case(f'ISETP wide signed={sign} cmp={cmp}', code, want)


def plop():
    # Majority and parity with both outputs overlapping inputs. Every bit
    # pattern for P0..2 occurs, including those that change the first result.
    for u in (0, 1):
        setup = amp.load_uniform() if u else []
        for i in range(3):
            setup.append(amp.alu(0x8c if u else 0x0c, 0, 4 + i, 63 if u else RZ, 0, (76, 3, 5),
                                 (81, 3, i), (84, 3, PT), (87, 3, PT), uniform=u))
        op = amp.inst(0x89c if u else 0x81c, 0x96, 0, [(64, 3, 0), (72, 5, 0x1d), (68, 3, 2),
                      (77, 3, 1), (87, 3, 0), (81, 3, 0), (84, 3, 1), (91, 1, u)])
        read = [amp.inst(0x883, 9, 63, [(32, 32, 3), (91, 1, 1)]), amp.from_uniform(0, 9)] if u else [
            amp.inst(0x803, 0, RZ, [(32, 32, 3)])]
        yield Case(f'PLOP3 two results uniform={u}', setup + [op] + read,
                   [int(sum(row) >= 2) + 2 * (sum(row) % 2) for row in BOOLS])


BOOLS = list(itertools.product(range(2), repeat=3))


class Integer(Translated):
    @vectors
    def test_maxwell_carries():
        yield False, WIDE, maxwell_carries()
        yield False, SATURATION, saturation()

    @vectors
    def test_ampere_carries():
        yield True, TRIPLES, ampere_carries()

    @vectors
    def test_maxwell_fields():
        yield False, FIELDS, maxwell_fields()

    @vectors
    def test_field_codes():
        yield False, FIELD_CODES, field_codes()
        yield False, LEADING, leading_codes()

    @vectors
    def test_ampere_fields():
        yield True, MASKS, ampere_fields()

    @vectors
    def test_shifts():
        for sm86 in (False, True):
            yield sm86, SHIFTS, shifts(sm86)

    @vectors
    def test_shift_codes():
        yield False, SHIFTS, shift_codes()

    @vectors
    def test_ampere_bits():
        yield True, PAIRS, ampere_bits()

    @vectors
    def test_logic():
        yield False, PAIRS, maxwell_logic()

    @vectors
    def test_ampere_integer():
        yield True, TRIPLES, ampere_integer()

    @vectors
    def test_maxwell_compare():
        yield False, PAIRS, maxwell_compare()

    @vectors
    def test_wide_compare():
        for sm86 in (False, True):
            yield sm86, WIDE, wide_compare(sm86)

    @vectors
    def test_plop():
        yield True, BOOLS, plop()

    @vectors
    def test_disabled_add():
        # @!PT must leave the previous sum and every observed flag intact.
        # Encode the same destination for both adds, with unrelated addends.
        code = [add('R', 5, 0, False, True, 0, 4), add('R', 7, 0, False, True, 0, 6, skip=True),
                flag(1, 22), flag(2, 10), flag(3, 23)]
        want = []
        for a, b, *_ in PAIRS:
            carry, low = divmod(a + b, 1 << 32)
            overflow = not -H <= signed(a) + signed(b) < H
            want.append((low, -carry, -int(low == 0), -int(overflow)))
        yield False, PAIRS, [Case('IADD.CC @!PT', code, want)]

        dest = [(81, 3, 0), (84, 3, 1)]
        skipped = amp.alu(0x10, 0, 6, 7, 5, *dest, *amp.NO_CARRY, (15, 1, 1))
        code = [amp.alu(0x10, 0, 4, 5, 6, *dest, *amp.NO_CARRY), skipped,
                amp.inst(0x803, 1, RZ, [(32, 32, 3)]),
                amp.alu(0x10, 2, RZ, RZ, RZ, *amp.NO_PREDICATES, (74, 1, 1), (87, 3, 0), (77, 3, 1))]
        want = []
        for a, b, c, _ in TRIPLES:
            carry, low = divmod(a + b + c, 1 << 32)
            want.append((low, (1 << carry) - 1, carry))
        yield True, TRIPLES, [Case('IADD3 @!PT', code, want)]


if __name__ == '__main__':
    unittest.main()
