"""SM86 F2F.F32.F64 register-pair and aligned direct constant operands."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_ampere_widen as wide

fixture = wide.fixture
EDGES = (0, 1, 0x000fffffffffffff, 0x0010000000000000,
         0x368fffffffffffff, 0x3690000000000000, 0x3690000000000001,
         0x36a0000000000000, 0x36a8000000000000, 0x3800000000000000,
         0x380fffffdfffffff, 0x380fffffe0000000, 0x380fffffe0000001, 0x3810000000000000,
         0x3ff0000000000000, 0x3ff000000fffffff, 0x3ff0000010000000, 0x3ff0000010000001,
         0x3ff0000030000000, 0x3ffffffff0000000, 0x47efffffe0000000,
         0x47efffffefffffff, 0x47effffff0000000, 0x47effffff0000001, 0x47f0000000000000,
         0x7fefffffffffffff, 0x7ff0000000000000, 0x7ff0000000000001, 0x7ff8000000000000,
         0x7fffffffffffffff)
ROWS = tuple((n & 0xffffffff, n >> 32 | s, 0) for n in EDGES for s in (0, 1 << 31))


def encode(d=8, b=8, rz=False, modifier=0, pred=7, *, sm=86):
    if sm != 86:
        raise ValueError('expected SM86')
    if isinstance(b, tuple):
        bank, offset = b
        source = 0xb10 | offset << 38 | bank << 54
    else:
        source = 0x310 | b << 32
    return (fixture.AMPERE_CTL | source | pred << 12 | d << 16 | modifier << 62 |
            2 << 75 | (3 if rz else 0) << 78 | 3 << 84)


def pixel(word):
    inst = fixture.ampere_inst
    b, d = word >> 32 & 255, word >> 16 & 255
    read = b''
    if word & 0xfff == 0x310 and b < 255:
        read = b''.join(inst(0xa02, rd=b+i, fields=((38, 16, 4*i), (54, 5, 3), (72, 4, 15)))
                        for i in (0, 1))
    return (wide.dp.fragment.pixel_header() + read + word.to_bytes(16, 'little') +
            inst(0x202, rd=0, fields=((32, 8, d), (72, 4, 15))) +
            inst(0x94d, fields=((87, 3, 7),)))


def expected(row, word):
    lo, hi, _ = row
    if word & 0xfff == 0x310 and word >> 32 & 255 == 255:
        lo = hi = 0
    if word & 1 << 62:
        hi &= 0x7fffffff
    if word & 1 << 63:
        hi ^= 0x80000000
    value = struct.unpack('<d', struct.pack('<II', lo, hi))[0]
    if value != value:
        return (hi & 0x80000000) | 0x7fc00000 | ((hi & 0xfffff) << 3) | (lo >> 29)
    try:
        rounded = struct.pack('<f', value)
    except OverflowError:
        rounded = struct.pack('<f', float('-inf') if value < 0 else float('inf'))
    bits = int.from_bytes(rounded, 'little')
    if word >> 78 & 3 and abs(struct.unpack('<f', rounded)[0]) > abs(value):
        bits -= 1
    return bits


def cases():
    for rz in (False, True):
        for d, b in ((8, 8), (9, 8), (15, 2), (254, 252), (0, 255), (6, (3, 0))):
            for modifier in (range(4) if d == 8 else (0,)):
                yield encode(d, b, rz, modifier)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class Narrow(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                encode(sm=sm)
        records = (
            ((15, 2), 0x000000000030100000000002000f7310),
            ((15, 14, False, 0, 10), 0x00000000003010000000000e000fa310),
            ((42, (0, 0x180)), 0x000000000030100000006000002a7b10),
            ((36, (0, 0x180)), 0x00000000003010000000600000247b10),
            ((62, (0, 0x298), True), 0x000000000030d0000000a600003e7b10),
            ((61, (0, 0x1e0), True, 0, 9), 0x000000000030d00000007800003d9b10))
        for args, raw in records:
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | raw)
            asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
            self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert')
            if word >> 12 & 15 != 7:
                continue  # Predicate value unknown. The raw encoding is checked above.
            bank, off = args[1] if isinstance(args[1], tuple) else (3, 0)
            for row in ROWS:
                values = {(f'%fp_c{bank}', off+i*4): row[i] for i in (0, 1)}
                self.assertEqual(wide.video.red_bits(asm, values), expected(row, word))

    def test_pairs(self):
        wide.video.Video.batch(self, [((w,), None) for w in cases()], pixel, expected,
                               ROWS, 'sm86', uint_output=True)

    def test_seeded(self):
        items = [((encode(9, 8, rz),), None) for rz in (False, True)]
        wide.video.Video.batch(self, items, pixel, expected, tuple(wide.input_rows(3, seed=342)),
                               'sm86', uint_output=True)

    def test_invalid(self):
        bad = []
        for b, pc in ((8, 32), ((3, 0), 0)):
            word = encode(8, b)
            reason = f'Ampere {word & 0xfff:03x} at 0x{pc:x}: F2F.F32.F64 operand'
            reserved = list(range(24, 32)) + [k for k in range(64, 105) if k not in (75, 76, 84, 85)]
            reserved += [32, *range(40, 62)] if b == 8 else [*range(32, 41), *range(59, 64)]
            bad.extend(((word ^ 1 << bit,), reason) for bit in reserved)
        bad.append(((encode(8, 254),), 'Ampere 310 at 0x20: F2F.F32.F64 operand'))
        for form in (0, 2, 3, 4, 6, 7):
            word = encode() & ~(7 << 9) | form << 9
            bad.append(((word,), f'Ampere {word & 0xfff:03x} at 0x0: F2F.F32.F64 operand'))
        wide.video.Video.batch(self, [case for case in bad if not converts(case[0][0])], pixel, arch='sm86')
