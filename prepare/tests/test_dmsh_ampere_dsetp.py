"""SM86 binary64 comparisons checked through a fragment output."""
from itertools import product
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_bindless as fragment
from ampere_uniform import input_rows

fixture = fragment.fixture
RZ, URZ, PT = 255, 63, 7
EDGES = (0, 1, 2, 0x000fffffffffffff, 0x0010000000000000, 0x3ff0000000000000,
         0x3ff0000000000001, 0x7fefffffffffffff, 0x7ff0000000000000,
         0x7ff0000000000001, 0x7ff8000000000000)
VALUES = tuple(x | sign << 63 for sign, x in product(range(2), EDGES))


def dsetp(cmp, form=1, *, a=4, b=None, am=0, bm=0, logic=0, pd=0, acc=PT, guard=PT):
    if b is None:
        b = {1: 6, 2: 0x3ff00000, 3: (3, 8), 7: 4}[form]
    if form == 3:
        bank, offset = b
        b = bank << 22 | offset << 6
    return (fixture.AMPERE_CTL | 0x02a | form << 9 | guard << 12 | a << 24 | b << 32 |
            bm << 62 | am << 72 | logic << 74 | cmp << 76 | pd << 81 | PT << 84 |
            acc << 87 | (form == 7) << 91)


def set_predicate(p, value):
    return fixture.ampere_inst(0x20c, ra=RZ,
                               fields=((32, 8, RZ), (68, 3, PT), (76, 3, PT * value),
                                       (81, 3, p), (84, 3, PT), (87, 3, PT)))


def pixel(word, *, prefix=b''):
    inst = fixture.ampere_inst
    code = [fragment.pixel_header()]
    form = (word >> 9) & 7
    a, b = (word >> 24) & 255, (word >> 32) & 255

    def pair(reg, offset):
        if reg <= 252 and reg % 2 == 0:
            for i in range(2):
                code.append(inst(0xa02, rd=reg+i,
                                 fields=((38, 16, offset+4*i), (54, 5, 3), (72, 4, 15))))

    pair(a, 0)
    if form == 1 and b != a:
        pair(b, 8)
    elif form == 7 and b <= 60 and b % 2 == 0:
        code.append(inst(0xab9, rd=b, fields=((38, 16, 8), (54, 5, 3), (73, 3, 5))))
    pd = (word >> 81) & 7
    code += [prefix, word.to_bytes(16, 'little'),
             inst(0x807, rd=0, ra=RZ, fields=((32, 32, 1), (87, 3, pd), (90, 1, 1))),
             inst(0x94d, fields=((87, 3, PT),))]
    return b''.join(code)


def numeric(bits, neg, absolute):
    value = struct.unpack('<d', bits.to_bytes(8, 'little'))[0]
    if absolute:
        value = abs(value)
    return -value if neg else value


def expected(word, x, y):
    a, b = (word >> 24) & 255, (word >> 32) & 255
    form = word >> 9 & 7
    if a == RZ:
        x = 0
    if form == 1:
        y = 0 if b == RZ else x if b == a else y
    elif form == 2:
        y = word & 0xffffffff00000000
    elif form == 7 and b == URZ:
        y = 0
    a = numeric(x, word >> 72 & 1, word >> 73 & 1)
    b = numeric(y, form != 2 and word >> 63 & 1, form != 2 and word >> 62 & 1)
    op = word >> 76 & 15
    if math.isnan(a) or math.isnan(b):
        return op >= 8
    return (False, a < b, a == b, a <= b, a > b, a != b, a >= b, True)[op % 8]


def output(asm, x, y):
    words = struct.unpack('<4I', struct.pack('<2Q', x, y))
    return fragment.evaluate_fragment(asm, words)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class DoublePredicate(unittest.TestCase):
    def translate(self, word, **kwargs):
        asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word, **kwargs), 'sm86')
        self.assertNotRegex(asm, 'OpType(Float|Int) 64|OpF(Ord|Unord)')
        return asm

    def test_words(self):
        # Four SM86 instruction payloads with the fixture's schedule.
        for word, literal in (
                (dsetp(14, a=2, b=4), (0x000fea0003f0e000, 0x000000040200722a)),
                (dsetp(2, 2, pd=2), (0x000fea0003f42000, 0x3ff000000400742a)),
                (dsetp(6, 3, a=2, b=(2, 8), pd=2), (0x000fea0003f46000, 0x008002000200762a)),
                (dsetp(1, 7), (0x000fea000bf01000, 0x0000000404007e2a))):
            with self.subTest(form=(word >> 9) & 7):
                hi, lo = literal
                self.assertEqual(word.to_bytes(16, 'little'), struct.pack('<QQ', lo, hi))
                self.translate(word)

    def compare(self, word, rows):
        asm = self.translate(word)
        for x, y in rows:
            self.assertEqual(output(asm, x, y), (expected(word, x, y), []), (hex(word), hex(x), hex(y)))

    def test_comparisons(self):
        rows = list(product(VALUES, repeat=2))
        rows += [(a | b << 32, c | d << 32) for a, b, c, d in input_rows(4)]
        for op in range(1, 15):
            with self.subTest(op=op):
                self.compare(dsetp(op), rows)

    def test_sources(self):
        for form in (2, 3, 7):
            for op in range(1, 15):
                with self.subTest(op=op, form=form):
                    rows = product(VALUES, (0,)) if form == 2 else product(VALUES, repeat=2)
                    self.compare(dsetp(op, form), rows)
        for hi in (0, 0x80000000, 0x00000001, 0x7ff00000, 0xfff00000, 0x7ff80000,
                   0x40000000, 0xc0080000, 0xffffffff):
            self.compare(dsetp(9, 2, b=hi), product(VALUES, (0,)))

    def test_modifiers(self):
        for form, am, bm in product((1, 3, 7), range(4), range(4)):
            with self.subTest(form=form, am=am, bm=bm):
                self.compare(dsetp(1, form, am=am, bm=bm), product(VALUES[::4], VALUES[::4]))

    def test_aliases(self):
        for a, form, b in ((0, 1, 0), (252, 1, 252), (RZ, 1, 4), (4, 1, RZ),
                           (RZ, 1, RZ), (4, 7, 4), (4, 7, URZ), (252, 7, 60)):
            self.compare(dsetp(13, form, a=a, b=b), product(VALUES, repeat=2))

    def test_guards(self):
        for logic, before, invert in product(range(3), (False, True), (False, True)):
            # P0 is both the accumulating source and destination.
            word = dsetp(2, logic=logic, acc=invert << 3)
            asm = self.translate(word, prefix=set_predicate(0, before))
            for x, y in ((0, 0), (0, 1)):
                compare = x == y
                predicate = before != invert
                want = (compare and predicate, compare or predicate, compare != predicate)[logic]
                self.assertEqual(output(asm, x, y), (want, []))

        for guard, invert in product((False, True), repeat=2):
            # P0 is the guard and destination, and the uniform predicate would disagree.
            word = dsetp(2, 7, guard=invert << 3)
            up = fixture.ampere_inst(0x28c, ra=URZ, fields=((32, 8, URZ), (68, 3, PT),
                                    (76, 3, 0 if guard else PT), (84, 3, PT), (87, 3, PT), (91, 1, 1)))
            asm = self.translate(word, prefix=set_predicate(0, guard) + up)
            for x, y in ((0, 0), (0, 1)):
                want = (x == y) if guard != invert else guard
                self.assertEqual(output(asm, x, y), (want, []))

    def test_rejected(self):
        word = dsetp(2)
        words = [(word & ~(7 << 9)) | form << 9 for form in (0, 4, 5, 6)]
        words += [dsetp(0), dsetp(15), dsetp(2, logic=3), dsetp(2, a=3), dsetp(2, a=254),
                  dsetp(2, b=7), dsetp(2, b=254), dsetp(2, 7, b=5), dsetp(2, 7, b=62)]
        words += [word ^ 1 << bit for bit in (16, 23, 40, 61, 64, 71, 80, 84, 91, 92, 104)]
        words += [dsetp(2, 7) ^ 1 << bit for bit in (38, 39, 91)]
        words += [dsetp(2, 3) ^ 1 << bit for bit in (32, 38, 40, 59, 61, 91)]
        for word in words:
            with self.subTest(word=hex(word)), self.assertRaisesRegex(AssertionError, 'DSETP operand'):
                self.translate(word)


if __name__ == '__main__':
    unittest.main()
