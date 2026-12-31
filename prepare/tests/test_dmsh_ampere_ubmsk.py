"""SM86 uniform bit masks in a fragment shader, checked at the red output."""
from itertools import product
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_bindless as fragment
from ampere_uniform import encode_uniform_binary, input_rows

fixture = fragment.fixture
URZ = 63
EDGES = (0, 1, 2, 15, 16, 30, 31, 32, 33, 63, 64, 0x80000000, 0xffffffff)


def ubmsk(wrap, *, dst=0, a=4, b=5, imm=None, guard=7):
    word = encode_uniform_binary(0x09b, dst, a, b if imm is None else imm,
                                 immediate=imm is not None, guard=guard)
    return word | wrap << 75


def pixel(word, *, a=4, b=5, dst=0, prefix=b''):
    inst = fixture.ampere_inst
    code = [fragment.pixel_header()]
    for i, reg in enumerate((a, b)):
        if reg != URZ and (i == 0 or a != b):
            code.append(inst(0xab9, rd=reg, fields=((38, 16, i * 4), (54, 5, 3), (73, 3, 4))))
    code += [prefix, word.to_bytes(16, 'little'), inst(0xc02, rd=0, fields=((32, 6, dst),)),
             inst(0x94d, fields=((87, 3, 7),))]
    return b''.join(code)


def mask(start, width, wrap):
    if wrap:
        start, width = start % 32, width % 32
    return sum(1 << i for i in range(32) if start <= i < start + width)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader translator and tools')
class UniformBitMask(unittest.TestCase):
    def translate(self, word, **kwargs):
        return fixture.IndexedFragmentInterpolation.translate(self, pixel(word, **kwargs), 'sm86')

    def test_words(self):
        # UBMSK UR0, UR4, UR5 and UBMSK.W UR0, UR4, 0x80000001.
        for wrap, imm, literal in ((False, None, (0x000fea0008000000, 0x000000050400729b)),
                                   (True, 0x80000001, (0x000fea0008000800, 0x800000010400789b))):
            with self.subTest(imm=imm):
                high, low = literal
                word = ubmsk(wrap, imm=imm)
                self.assertEqual(word.to_bytes(16, 'little'), struct.pack('<QQ', low, high))
                asm = self.translate(word)
                self.assertEqual(fragment.evaluate_fragment(asm, (2, 3)), (4 if wrap else 28, []))

    def test_register(self):
        rows = list(product(EDGES, repeat=2)) + list(input_rows(2, narrow=(0, 1)))
        for wrap, (d, a, b) in product((False, True), ((0, 4, 5), (4, 4, 5), (5, 4, 5),
                                                        (62, 62, 62), (31, URZ, 32),
                                                        (32, 31, URZ), (URZ, 4, 5))):
            with self.subTest(wrap=wrap, d=d, a=a, b=b):
                word = ubmsk(wrap, dst=d, a=a, b=b)
                asm = self.translate(word, dst=d, a=a, b=b)
                for row in rows:
                    regs = {URZ: 0}
                    regs.setdefault(a, row[0])
                    regs.setdefault(b, row[1])
                    expected = 0 if d == URZ else mask(regs[a], regs[b], wrap)
                    self.assertEqual(fragment.evaluate_fragment(asm, row), (expected, []), row)

    def test_immediate(self):
        for wrap, width in product((False, True), EDGES):
            with self.subTest(wrap=wrap, width=width):
                asm = self.translate(ubmsk(wrap, dst=4, imm=width), dst=4)
                for start in EDGES:
                    self.assertEqual(fragment.evaluate_fragment(asm, (start, 0)),
                                     (mask(start, width, wrap), []), start)

    def test_folded_masks(self):
        for wrap, expected in ((False, 0xffffffff), (True, 0x7fffffff)):
            asm = self.translate(ubmsk(wrap, a=URZ, imm=0xffffffff), a=URZ)
            self.assertEqual(fragment.evaluate_fragment(asm, (0, 0)), (expected, []))

    def test_predicate(self):
        def set_predicate(uniform, value):
            zero = URZ if uniform else 255
            return fixture.ampere_inst(0x28c if uniform else 0x20c, ra=zero,
                                       fields=((32, 8, zero), (68, 3, 7), (76, 3, 7 * value),
                                               (84, 3, 7), (87, 3, 7), (91, 1, uniform)))

        for up, inv, imm in product((False, True), (False, True), (None, 33)):
            # UP0 and P0 disagree. A skipped write must preserve UR4.
            prefix = set_predicate(False, not up) + set_predicate(True, up)
            word = ubmsk(True, dst=4, imm=imm, guard=inv << 3)
            asm = self.translate(word, dst=4, prefix=prefix)
            result = 28 if imm is None else 4
            self.assertEqual(fragment.evaluate_fragment(asm, (2, 3)), (result if up != inv else 2, []))

    def test_bad_fields(self):
        for arg in (dict(sm=70), dict(sm=100), dict(guard=16)):
            with self.assertRaises(ValueError):
                encode_uniform_binary(0x9b, 4, 5, 6, **arg)
        for d, a, b in ((64, 0, 0), (0, 64, 0), (0, 0, 64)):
            with self.assertRaises(ValueError):
                encode_uniform_binary(0x9b, d, a, b)

    def test_rejected(self):
        word = ubmsk(False)
        for form in (0, 2, 3, 5, 6, 7):
            with self.subTest(form=form), self.assertRaisesRegex(AssertionError, 'UBMSK operand'):
                self.translate((word & ~(7 << 9)) | form << 9)
        for imm in (None, 0xffffffff):
            word = ubmsk(True, imm=imm)
            for bit in (22, 23, 30, 31, 64, 71, 72, 73, 74, 76, 90, 91, 92, 104):
                with self.subTest(bit=bit, imm=imm), self.assertRaisesRegex(AssertionError, 'UBMSK operand'):
                    self.translate(word ^ (1 << bit))
        for bit in (38, 39, 62, 63):
            with self.subTest(bit=bit), self.assertRaisesRegex(AssertionError, 'UBMSK operand'):
                self.translate(ubmsk(False) ^ (1 << bit))


if __name__ == '__main__':
    unittest.main()
