"""SM86 scalar narrow integer conversion of F32 with NTZ set."""
from pathlib import Path
import math
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_i2f64 as pair
import test_dmsh_maxwell_video as video

fixture = pair.fixture


def encode(d, b, bits, signed, mode, *, sm=86):
    if sm != 86 or bits not in (8, 16):
        raise ValueError('expected SM86 narrow destination')
    return (fixture.AMPERE_CTL | 0x7305 | d << 16 | b << 32 | signed << 72 |
            (bits == 16) << 75 | 1 << 77 | mode << 78 | 2 << 84)


def pixel(word):
    code = pair.pixel(word ^ (0x305 ^ 0x312))
    return code[:-48] + word.to_bytes(16, 'little') + code[-32:]


def expected(row, word):
    x = 0 if word >> 32 & 255 == 255 else row[0]
    value, = struct.unpack('<f', x.to_bytes(4, 'little'))
    if math.isnan(value):
        return 0
    bits = 16 if word >> 75 & 1 else 8
    signed = word >> 72 & 1
    lo = -2**(bits-1) if signed else 0
    hi = 2**(bits-signed)-1
    rounded = (round, math.floor, math.ceil, math.trunc)[word >> 78 & 3]
    return rounded(min(hi, max(lo, value))) & 0xffffffff


def samples():
    values = [0, 1, 0x7fffff, 0x800000, 0x7f7fffff, 0x7f800001, 0x7fc00000]
    for x in (0.5, 1.5, 2.5, 126.5, 127, 127.5, 128, 254.5, 255, 32767, 32768, 65535, 2**31, 2**32):
        u, = struct.unpack('<I', struct.pack('<f', x))
        values.extend((u-1, u, u+1))
    return tuple((v | s, 0, 0) for v in values for s in (0, 1 << 31))


def forms():
    return ((8, True, 3), (8, False, 0), (8, False, 1), (8, False, 3), (16, False, 1), (16, False, 3))


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class NarrowInteger(unittest.TestCase):
    def test_sources(self):
        for d, b, bits, signed, raw in (
                (0, 18, 16, True, 0x002029000000001200007305),
                (83, 35, 8, True, 0x002021000000002300537305),
                (15, 15, 8, False, 0x002020000000000f000f7305)):
            self.assertEqual(encode(d, b, bits, signed, 0), fixture.AMPERE_CTL | raw)
        with self.assertRaises(ValueError):
            encode(0, 4, 8, False, 2, sm=53)

    def test_results(self):
        items = [((encode(d, b, *shape),), None)
                 for d, b in ((15, 15), (0, 18), (83, 35), (253, 254), (0, 255))
                 for shape in forms()]
        video.Video.batch(self, items, pixel, expected, samples(), 'sm86', uint_output=True)
