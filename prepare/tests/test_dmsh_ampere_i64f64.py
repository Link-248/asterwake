"""SM86 64-bit integers to nearest-even binary64 from paired registers or direct banks."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_ampere_i2f64 as i32

fixture = i32.fixture
video = i32.wide.video


def edges():
    values = [0, 1, 2, 3, 2**31 - 1, 2**31, 2**32 - 1, 2**32, 2**32 + 1,
              2**52 - 1, 2**52, 2**53 - 1, 2**53, 2**63 - 1, 2**63, 2**64 - 1]
    for e in (53, 54, 62, 63):
        ulp = 1 << (e - 52)
        for base in (1 << e, (1 << e) + ulp, (1 << (e + 1)) - ulp):
            tie = base + ulp // 2
            values.extend((tie - 1, tie, tie + 1))
    return tuple((n & 0xffffffff, n >> 32 & 0xffffffff, 0)
                 for x in values for n in (x, -x))


ROWS = edges()


def encode(d=8, b=8, signed=True, *, sm=86):
    return i32.encode(d, b, signed, sm=sm) | 1 << 84


def pixel(word, high=False):
    code = i32.pixel(word, high)
    b = word >> 32 & 255
    if word & 4095 == 0x312 and b != 255:
        upper = fixture.ampere_inst(0xa02, rd=b+1, fields=((38, 16, 4), (54, 5, 3), (72, 4, 15)))
        code = code[:-48] + upper + code[-48:]
    return code


def expected(row, word, high):
    raw = struct.pack('<II', *row[:2])
    if word & 4095 == 0x312 and word >> 32 & 255 == 255:
        return 0
    value = int.from_bytes(raw, 'little', signed=bool(word >> 74 & 1))
    return struct.unpack('<II', struct.pack('<d', float(value)))[high]


def cases():
    for signed in (False, True):
        for d, b in ((2, 4 if signed else 10), (8, 8), (252, 252), (0, 255), (8, (3, 0))):
            for high in (False, True):
                yield encode(d, b, signed), high


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class LongToDouble(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                encode(sm=sm)
        records = (
            ((2, 10, False), 0x00000000003018000000000a00027312),
            ((2, 4, True), 0x0000000000301c000000000400027312),
            ((2, (0, 0x198), True), 0x0000000000301c000000660000027b12),
            ((2, (0, 0x198), False), 0x00000000003018000000660000027b12))
        for args, raw in records:
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | raw)
            bank, off = args[1] if isinstance(args[1], tuple) else (3, 0)
            for high in (False, True):
                asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word, high), 'sm86')
                self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert|OpConvert[SU]ToF')
                for row in ROWS:
                    data = {(f'%fp_c{bank}', off+i*4): row[i] for i in (0, 1)}
                    self.assertEqual(video.red_bits(asm, data), expected(row, word, high), row)

    def test_pairs(self):
        video.Video.batch(self, [(c, None) for c in cases()], pixel, expected, ROWS,
                          'sm86', uint_output=True)

    def test_seeded(self):
        items = [((encode(8, 8, signed), high), None)
                 for signed in (True, False) for high in (True, False)]
        video.Video.batch(self, items, pixel, expected, tuple(i32.wide.input_rows(3, seed=358)),
                          'sm86', uint_output=True)

    def test_consumers(self):
        pair = b''.join(fixture.ampere_inst(0xa02, rd=i, fields=((38, 16, 4*(i-8)), (54, 5, 3), (72, 4, 15)))
                        for i in (10, 11))
        dp = i32.wide.dp
        compare = dp.pixel(dp.dsetp(2, a=8, b=10))[-48:]
        for signed in (False, True):
            for b in (8, (3, 0)):
                word = encode(8, b, signed)
                code = pixel(word)[:-32] + pair + compare
                asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
                for row in ROWS:
                    lo, hi = (expected(row, word, lane) for lane in (0, 1))
                    values = row[:2] + (lo, hi)
                    self.assertEqual(video.red_bits(asm, values), 1)
                    self.assertEqual(video.red_bits(asm, row[:2] + (lo ^ 1, hi)), 0)
                    self.assertEqual(video.red_bits(asm, row[:2] + (lo, hi ^ 1)), 0)

    def test_invalid(self):
        bad = []
        for b, pc, fields in ((8, 32, [32, *range(40, 64)]), ((3, 0), 0, [*range(32, 41), *range(59, 64)])):
            word = encode(8, b)
            reason = f'Ampere {word & 4095:03x} at 0x{pc:x}: I2F.F64 from integer pair'
            reserved = [*range(24, 32), *fields, *range(64, 74), *range(77, 84), *range(86, 105)]
            bad.extend(((word ^ 1 << bit,), reason) for bit in reserved)
            bad.extend(((encode(d, b),), reason) for d in (1, 253, 254, 255))
        bad.append(((encode(8, 254),), 'Ampere 312 at 0x20: I2F.F64 from integer pair'))
        for form in (0, 2, 3, 4, 6, 7):
            word = encode() & ~(7 << 9) | form << 9
            pc = 16 if form == 6 else 0
            bad.append(((word,), f'Ampere {word & 4095:03x} at 0x{pc:x}: I2F.F64 from integer pair'))
        video.Video.batch(self, [case for case in bad if not converts(case[0][0])], pixel, arch='sm86')
