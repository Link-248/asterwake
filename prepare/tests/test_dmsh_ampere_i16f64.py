"""SM86 uniform halfword to binary64 conversion via the ordinary GPR datapath."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_ampere_i2f64 as i32

fixture = i32.fixture
video = i32.wide.video
HALVES = (0, 1, 2, 3, 7, 8, 0x7f, 0x80, 0xff, 0x100, 0x1ff, 0x200, 0x3ff, 0x400, 0x7ff, 0x800,
          0xfff, 0x1000, 0x1fff, 0x2000, 0x3fff, 0x4000, 0x4001, 0x7ffe, 0x7fff, 0x8000,
          0x8001, 0x8002, 0xabcd, 0xfffd, 0xfffe, 0xffff)
ROWS = tuple((v | HALVES[-i-1] << 16, 0, 0) for i, v in enumerate(HALVES))


def encode(d=4, b=4, signed=True, upper=True, *, sm=86):
    word = i32.encode(d, ('u', b), signed, sm=sm)
    return (word ^ 3 << 84) | upper << 60


def expected(row, word, high):
    source = 0 if word >> 32 & 63 == 63 else row[0]
    fmt = '<hh' if word >> 74 & 1 else '<HH'
    value = struct.unpack(fmt, source.to_bytes(4, 'little'))[word >> 60 & 1]
    return struct.unpack('<II', struct.pack('<d', value))[high]


def cases():
    for signed in (False, True):
        for upper in (False, True):
            for d, b in ((4, 4), (2, 4), (0, 0), (252, 62), (8, 63)):
                for high in (False, True):
                    yield encode(d, b, signed, upper), high


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class HalfwordToDouble(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                encode(sm=sm)
        for args, raw in (
                ((4, 4, True, True), 0x0000000008101c001000000400047d12),
                ((2, 4, True, False), 0x0000000008101c000000000400027d12),
                ((2, 4, False, False), 0x00000000081018000000000400027d12)):
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | raw)
            for high in (False, True):
                asm = fixture.IndexedFragmentInterpolation.translate(self, i32.pixel(word, high), 'sm86')
                self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert|OpConvert[SU]ToF')
                if not high:
                    self.assertNotIn('FindUMsb', asm)
                for row in ROWS:
                    self.assertEqual(video.red_bits(asm, row), expected(row, word, high))

    def test_pairs(self):
        video.Video.batch(self, [(c, None) for c in cases()], i32.pixel, expected, ROWS,
                          'sm86', uint_output=True)

    def test_seeded(self):
        items = [((encode(4, 4, signed, upper), True), None)
                 for signed in (False, True) for upper in (False, True)]
        video.Video.batch(self, items, i32.pixel, expected, tuple(i32.wide.input_rows(1, seed=353)),
                          'sm86', uint_output=True)

    def test_consumer(self):
        inst = fixture.ampere_inst
        pair = b''.join(inst(0xa02, rd=i, fields=((38, 16, 4*(i-9)), (54, 5, 3), (72, 4, 15)))
                        for i in (10, 11))
        compare = i32.wide.dp.pixel(i32.wide.dp.dsetp(2, a=8, b=10))[-48:]
        for signed in (False, True):
            for upper in (False, True):
                word = encode(8, 8, signed, upper)
                code = i32.pixel(word)[:-32] + pair + compare
                asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
                for row in ROWS:
                    hi = expected(row, word, True)
                    self.assertEqual(video.red_bits(asm, (row[0], 0, hi)), 1)
                    self.assertEqual(video.red_bits(asm, (row[0], 1, hi)), 0)
                    self.assertEqual(video.red_bits(asm, (row[0], 0, hi ^ 1)), 0)

    def test_invalid(self):
        bad = []
        for upper in (False, True):
            word = encode(upper=upper)
            reason = 'Ampere d12 at 0x10: I2F.F64 operand'
            reserved = [*range(24, 32), *range(38, 60), *range(61, 74), *range(77, 84),
                        *range(86, 105)]
            bad.extend(((word ^ 1 << bit,), reason) for bit in reserved)
            bad.extend(((encode(d, upper=upper),), reason) for d in (1, 253, 254, 255))
            for b in (8, ('i', 1), (3, 0)):
                other = (i32.encode(8, b) ^ 3 << 84) | upper << 60
                pc = 16 if b == 8 else 0
                bad.append(((other,), f'Ampere {other & 4095:03x} at 0x{pc:x}: I2F from 64 bits'))
        video.Video.batch(self, [case for case in bad if not converts(case[0][0])], i32.pixel, arch='sm86')
