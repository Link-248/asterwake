"""SM86 unsigned four-byte absolute difference with zero merge or accumulator."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_bindless as fragment
from ampere_uniform import input_rows

fixture = fragment.fixture
RZ = 255

# High and low halves before scheduling metadata, destination, A, B, predicate, ACC.
RECORDS = (
    ((0x00000000000e08ff, 0x0000001b121c7215), 28, 18, 27, 7, True),
    ((0x00000000000e08ff, 0x00000006111e7215), 30, 17, 6, 7, True),
    ((0x00000000000e08ff, 0x0000000813207215), 32, 19, 8, 7, True),
    ((0x00000000000e08ff, 0x0000000b14229215), 34, 20, 11, 9, True),
    ((0x00000000000e08ff, 0x0000000415029215), 2, 21, 4, 9, True),
    ((0x00000000000e00ff, 0x0000000304087215), 8, 4, 3, 7, False),
)
EDGES = [(0, 0), (0, 0xffffffff), (0xffffffff, 0), (0xff01807f, 0x007f80ff),
         (0x0080ff01, 0xfe7f0080), (0xf00faa55, 0xf00faa55)]
EDGES += [(255 << (8 * i), 1 << (8 * ((i + 1) % 4))) for i in range(4)]


def encode(d=0, a=4, b=5, guard=7, acc=False, *, sm=86):
    if sm != 86 or not 0 <= guard < 16 or any(not 0 <= r <= RZ for r in (d, a, b)):
        raise ValueError((sm, d, a, b, guard))
    return (0x215 | guard << 12 | d << 16 | a << 24 | b << 32 |
            RZ << 64 | int(acc) << 75 | 7 << 81)


def pixel(word, pred=False):
    inst = fixture.ampere_inst
    code = [fragment.pixel_header()]
    guard, d, a, b = (word >> 12 & 15, word >> 16 & 255, word >> 24 & 255, word >> 32 & 255)
    for i, reg in enumerate((a, b, d)):
        if reg == RZ or reg in (a, b)[:i] or (i == 2 and guard == 7):
            continue
        code.append(inst(0xa02, rd=reg, fields=((38, 16, 4*i), (54, 5, 3), (72, 4, 15))))
    if guard != 7:
        code.append(inst(0x20c, fields=((32, 8, RZ), (68, 3, 7), (76, 3, 7 * pred),
                                        (81, 3, guard & 7), (84, 3, 7), (87, 3, 7))))
    code.append((fixture.AMPERE_CTL | word).to_bytes(16, 'little'))
    if d:
        code.append(inst(0x202, rd=0, fields=((32, 8, d), (72, 4, 15))))
    code.append(inst(0x94d, fields=((87, 3, 7),)))
    return b''.join(code)


def expected(a, b, acc):
    diffs = bytes(abs(x - y) for x, y in zip(a.to_bytes(4, 'little'), b.to_bytes(4, 'little')))
    return sum(diffs) if acc else int.from_bytes(diffs, 'little')


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class Packed(unittest.TestCase):
    def translate(self, word, pred=False):
        return fixture.IndexedFragmentInterpolation.translate(self, pixel(word, pred), 'sm86')

    def check(self, asm, pair, want):
        got = fragment.evaluate_fragment(asm, (*pair, 0x12345678))
        self.assertEqual(got, (want, []), pair)

    def test_records(self):
        for (hi, lo), d, a, b, guard, acc in RECORDS:
            word = hi << 64 | lo
            self.assertEqual(encode(d, a, b, guard, acc), word)
            for pred in ((False, True) if guard == 9 else (False,)):
                asm = self.translate(word, pred)
                for pair in EDGES:
                    self.check(asm, pair, 0x12345678 if pred else expected(*pair, acc))

    def test_alias(self):
        for acc in (False, True):
            for d, a, b in ((0, 4, 5), (4, 4, 5), (5, 4, 5), (4, 4, 4),
                            (0, RZ, 5), (0, 4, RZ), (0, RZ, RZ), (RZ, 4, 5)):
                asm = self.translate(encode(d, a, b, acc=acc))
                for x, y in EDGES + list(input_rows(2, seed=291)):
                    regs = {b: y, a: x, RZ: 0}
                    self.check(asm, (x, y), 0 if d == RZ else expected(regs[a], regs[b], acc))

    def test_invalid(self):
        for sm in (70, 80, 90):
            with self.assertRaises(ValueError):
                encode(sm=sm)
        for bit in range(40, 105):
            if bit == 75:
                continue
            with self.subTest(bit=bit), self.assertRaisesRegex(AssertionError, 'VABSDIFF4 modifier'):
                self.translate(encode() ^ (1 << bit))
        for form in (0, 2, 3, 4, 5, 6, 7):
            opcode = form << 9 | 0x15
            with self.subTest(form=form), self.assertRaisesRegex(AssertionError, f'Ampere instruction {opcode:03x}'):
                self.translate((encode() & ~0xfff) | opcode)


if __name__ == '__main__':
    unittest.main()
