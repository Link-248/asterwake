"""SM86 arithmetic with the operands in different register files and slots."""
import itertools
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Case, Translated, MASK, amp, bits, fp, slots, uniform_inputs, vectors
from test_dmsh_maxwell_rules import PT, RZ, signed
from test_dmsh_prmt import expected as permute
from test_dmsh_value_integer import TRIPLES, WIDE, relation

FORMS = [(False, i) for i in range(1, 8)] + [(True, i) for i in (1, 2, 4)]


def inputs(u, form):
    return amp.load_uniform() if u else uniform_inputs() if form in (6, 7) else []


def read(u, n):
    return [amp.from_uniform(i, i) for i in range(n)] if u else []


def predicates(u, d, mask):
    if u:
        return [amp.inst(0x883, d, 63, [(32, 32, mask), (91, 1, 1)]), amp.from_uniform(d, d)]
    return [amp.inst(0x803, d, RZ, [(32, 32, mask)])]


def products():
    # The addend is a pair, even when only the high word of the sum survives.
    # Choose a positive immediate so its extension cannot affect the reference.
    immediate = 0x40000003
    for (u, form), sign, carry in itertools.product(FORMS, (0, 1), (0, 1)):
        code = inputs(u, form)
        src = slots(form, immediate)
        if form == 7:
            # Load the uniform pair UR12:13 together.
            code += [amp.inst(0xab9, 12, 0, [*amp.cbuf(2), (73, 3, 5)])]
            src = [(32, 6, 12), (64, 8, 5), (91, 1, 1)]
        fields = [*src, (73, 1, sign), (74, 1, carry), (87, 3, PT), (90, 1, 1 - carry), (91, 1, u)]
        code.append(amp.inst(form << 9 | (0xa5 if u else 0x25), 0, 4, fields + [(81, 3, 0)]))
        code += read(u, 2)
        if not u:
            code.append(amp.inst(form << 9 | 0x27, 3, 4, fields + [(81, 3, 1)]))
        code += predicates(u, 2, 1 if u else 3)

        want = []
        for a, b, low, high in WIDE + TRIPLES:
            factor = immediate if form == 4 else b
            acc = immediate if form == 2 else (high << 32) | low
            product = signed(a) * signed(factor) if sign else a * factor
            total = product % (1 << 64) + acc + carry
            upper = total >> 32
            flags = (total >> 64) * (1 if u else 3)
            want.append((total, upper, flags) if u else (total, upper, flags, upper))
        yield Case(f'IMAD.WIDE/HI uniform={u} form={form} signed={sign} carry={carry}', code, want)


def comparisons():
    # ISETP writes both polarities. Verify the two bits independently of
    # the selected values. Use opposite polarities to select both inputs.
    for (u, form), sign in itertools.product(FORMS, (0, 1)):
        literal = 0x80000001
        src = [*slots(form, literal, False), (91, 1, u)]
        code = inputs(u, form)
        code.append(amp.inst(form << 9 | (0x8c if u else 0x0c), 0, 4, src + [
            (73, 1, sign), (76, 3, 1), (81, 3, 0), (84, 3, 1), (87, 3, PT)]))
        code += [amp.inst(form << 9 | (0x87 if u else 7), p, 4, src + [(87, 3, p)]) for p in (0, 1)]
        code += read(u, 2) + predicates(u, 2, 3)
        if u:
            code += [amp.inst(form << 9 | 0x85, 3, 4, src + [(73, 1, sign), (87, 3, PT)]),
                     amp.from_uniform(3, 3)]
        want = []
        for a, b, *_ in TRIPLES:
            rhs = literal if form in (2, 4) else b
            low, high = sorted((a, rhs), key=signed if sign else None)
            expected = (low, high, 1 if low == a and a != rhs else 2)
            want.append((*expected, low) if u else expected)
        yield Case(f'ISETP/SEL uniform={u} form={form} signed={sign}', code, want)


def addresses():
    for (u, form), shift in itertools.product(FORMS, (0, 31)):
        src = [*slots(form, 0x80000001), (91, 1, u), (75, 5, shift), (87, 3, PT), (90, 1, 1)]
        code = inputs(u, form)
        code += [amp.inst(form << 9 | (0x91 if u else 0x11), i, 4, src + [(80, 1, i), (81, 3, i)])
                 for i in (0, 1)]
        code += read(u, 2) + predicates(u, 2, 3)
        want = []
        for a, b, c, _ in TRIPLES:
            pair = (a | (0x80000001 if form == 2 else c) << 32) << shift
            rhs = 0x80000001 if form == 4 else b
            lo = (pair & MASK) + rhs
            hi = ((pair >> 32) & MASK) + rhs
            want.append((lo, hi, (lo >> 32) + 2 * (hi >> 32)))
        yield Case(f'LEA halves uniform={u} form={form} shift={shift}', code, want)


def uniform():
    # Leave different values in R10 and UR10. Read over R10, then read the
    # uniform source again to detect a write into the wrong register file.
    code = uniform_inputs() + [amp.from_uniform(10, 10), amp.inst(0x202, 0, 0, [(32, 8, 10), (72, 4, 15)]),
                               amp.from_uniform(1, 10)]
    yield Case('MOV from UR over corresponding R', code, [(b, b) for _, b, *_ in TRIPLES])

    for form in (1, 2, 4):
        literal = 0x8000f180
        src = [*slots(form, literal), (91, 1, 1)]
        no_pred = [(81, 3, PT), (87, 3, PT), (90, 1, 1)]
        code = [amp.inst(form << 9 | 0xa4, 0, 4, src + no_pred),
                amp.inst(form << 9 | 0x92, 1, 4, src + no_pred + [(72, 8, 0x96)]),
                amp.inst(form << 9 | 0x96, 2, 4, src)]
        want = []
        for a, b, c, _ in TRIPLES:
            b = literal if form == 4 else b
            c = literal if form == 2 else c
            want.append((a*b+c, a ^ b ^ c, permute(a, c, b, 0)))
        yield Case(f'UIMAD ULOP3 UPRMT form={form}', amp.load_uniform() + code + read(True, 3), want)

        src = [*slots(form, 31, False), (91, 1, 1)]
        code = [amp.inst(form << 9 | 0x9a, i, 4, src + [(73, 1, i), (75, 1, 1)]) for i in (0, 1)]
        want = []
        for a, b, *_ in TRIPLES:
            n = b % 32 if form == 1 else 31
            want.append((a % (1 << n), signed(a, n) if n else 0))
        yield Case(f'USGXT.W form={form}', amp.load_uniform() + code + read(True, 2), want)

    literal = 0x8000000b
    fields = [(32, 32, literal), (91, 1, 1)]
    ops = [amp.inst(0x8bf, 0, 0, fields), amp.inst(0x8be, 1, 0, fields),
           amp.inst(0x8bd, 2, 0, fields + [(81, 3, PT)])]
    yield Case('UPOPC UBREV UFLO immediate', ops + read(True, 3), [(4, 0xd0000001, 31)] * len(TRIPLES))


# In the less common layouts there is no independent evidence here for
# which slot a unary operation reads. Put the same number in both. This
# checks the result, leaving slot selection for a hardware comparison.
MATCHED = [(0, bits(x), 0, 0) for x in (4, -4, 16, -2, 1, -1, 0.5, 0.25)]


def matching_sources():
    literal = bits(-2)
    for form in (2, 3, 7):
        load = uniform_inputs() if form == 7 else []
        if form == 2:
            load = [amp.inst(0x802, 14, 0, [(32, 32, literal), (72, 4, 15)])]
        source = slots(form, literal, False) + [(64, 8, 14 if form == 2 else 5)]
        inputs = [literal if form == 2 else b for _, b, _, _ in MATCHED]

        def ops(entries):
            return load + [amp.inst(form << 9 | op, i, 0, source + fields)
                           for i, (op, fields) in enumerate(entries)]

        code = ops([(0x13, []), (0x109, []), (0x101, []), (0x100, [(81, 3, PT)])])
        yield Case(f'IABS POPC BREV FLO matched form {form}', code,
                   [(abs(signed(x)), x.bit_count(), int(f'{x:032b}'[::-1], 2), x.bit_length() - 1) for x in inputs])

        f32 = [(84, 2, 2), (75, 2, 2)]
        code = ops([(0x02, [(72, 4, 15)]), (0x45, []), (0x106, f32 + [(74, 1, 1)]), (0x108, [(74, 6, 4)])])
        yield Case(f'MOV I2FP I2F MUFU.RCP matched form {form}', code,
                   [(x, bits(x), bits(signed(x)), bits(1 / fp(x))) for x in inputs])

        # F2F's size field is the third operand's sign bit, so it has no such form
        code = ops([(0x105, f32 + [(72, 1, 1)]), (0x107, f32)])
        yield Case(f'F2I FRND matched form {form}', code, [(round(fp(x)), bits(round(fp(x)))) for x in inputs])

    fields = [(32, 32, 0x8000000b), (91, 1, 1)]
    src = fields + [(64, 6, 14)]
    code = [amp.inst(0x882, 14, 0, fields), amp.inst(0x4bf, 0, 0, src), amp.inst(0x4be, 1, 0, src),
            amp.inst(0x4bd, 2, 0, src + [(81, 3, PT)])]
    yield Case('UPOPC UBREV UFLO matched form 2', code + read(True, 3), [(4, 0xd0000001, 31)] * len(MATCHED))


def carry_aliases():
    # Use the same pair of predicates as both sources and destinations
    # of .X. Observe them before and after, then consume the pair again.
    dest = [(81, 3, 0), (84, 3, 1)]
    consume = [(74, 1, 1), (87, 3, 0), (77, 3, 1)]
    for u in (False, True):
        zero, op = (63, 0x90) if u else (RZ, 0x10)
        for signs in itertools.product((0, 1), repeat=3):
            inversions = [(pos, 1, inv) for pos, inv in zip((72, 63, 75), signs)]
            code = inputs(u, 1)
            code += [amp.alu(op, zero, 5, 6, 7, *dest, *amp.NO_CARRY, uniform=u)]
            code += predicates(u, 1, 3)
            code += [amp.alu(op, 0, 4, 5, 6, *dest, *consume, *inversions, uniform=u)]
            code += predicates(u, 2, 3)
            code += [amp.alu(op, 3, zero, zero, zero, *amp.NO_PREDICATES, *consume, uniform=u)]
            if u:
                code += [amp.from_uniform(d, d) for d in (0, 3)]
            want = []
            for row in TRIPLES:
                incoming = sum(row[1:]) >> 32
                terms = (MASK - x if inv else x for x, inv in zip(row, signs))
                outgoing, word = divmod(incoming + sum(terms), 1 << 32)
                want.append((word, (1 << incoming) - 1, (1 << outgoing) - 1, outgoing))
            yield Case(f'IADD3.X predicate overlap uniform={u} complemented={signs}', code, want)


def comparison_aliases():
    # The low result and its complement occupy both destinations of the
    # high compare. Read the complement as the AND input in a second pass.
    for u, sign, cmp, low in itertools.product((False, True), (0, 1), range(1, 7), (0, 1)):
        op = 0x8c if u else 0x0c
        code = inputs(u, 1)
        for dst, acc in enumerate((PT, 1 - low)):
            code += [amp.alu(op, 0, 4, 6, 0, (76, 3, cmp), (81, 3, low), (84, 3, 1 - low),
                             (87, 3, PT), uniform=u),
                     amp.alu(op, 0, 5, 7, 0, (72, 1, 1), (73, 1, sign), (76, 3, cmp), (68, 3, low),
                             (81, 3, 0), (84, 3, 1), (87, 3, acc), uniform=u)]
            code += predicates(u, dst, 3)
        want = []
        for a, b, c, d in WIDE:
            left, right = (b << 32) | a, (d << 32) | c
            if sign:
                left, right = signed(left, 64), signed(right, 64)
            mask = 1 if relation(cmp, left, right) else 2
            want.append((mask, 0 if relation(cmp, a, c) else mask))
        yield Case(f'ISETP.EX overlap uniform={u} signed={sign} cmp={cmp} low=P{low}', code, want)


BYTES = [(0x81fe7f04, 0x76543210 + i, 0x4596e7a8, 0) for i in range(4)]


def permute_modes():
    # NVIDIA PTX prmt modes from test_dmsh_prmt. Distinct source bytes
    # make the window direction and the choice of input word observable.
    for (u, form), start in itertools.product(FORMS, (1, 4)):
        literal = 0x8acbdc23
        src = slots(form, literal) + [(91, 1, u)]
        modes = range(start, start + 3)
        code = inputs(u, form)
        code += [amp.inst(form << 9 | (0x96 if u else 0x16), i, 4, src + [(72, 3, m)])
                 for i, m in enumerate(modes)]
        code += read(u, 3)
        want = []
        for a, b, c, _ in BYTES:
            sel, other = literal if form == 4 else b, literal if form == 2 else c
            want.append(tuple(permute(a, other, sel, m) for m in modes))
        yield Case(f'PRMT uniform={u} form={form} modes={modes}', code, want)


class Operands(Translated):
    @vectors
    def test_carry_aliases():
        yield True, TRIPLES, carry_aliases()

    @vectors
    def test_comparison_aliases():
        yield True, WIDE, comparison_aliases()

    @vectors
    def test_permute_modes():
        yield True, BYTES, permute_modes()

    @vectors
    def test_products():
        yield True, WIDE + TRIPLES, products()

    @vectors
    def test_comparisons():
        yield True, TRIPLES, comparisons()

    @vectors
    def test_addresses():
        yield True, TRIPLES, addresses()

    @vectors
    def test_matching_sources():
        yield True, MATCHED, matching_sources()

    @vectors
    def test_uniform():
        yield True, TRIPLES, uniform()


if __name__ == '__main__':
    unittest.main()
