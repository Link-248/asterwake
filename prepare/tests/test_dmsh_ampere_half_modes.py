"""SM86 unsigned NTZ half conversions with directed or nearest rounding."""
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_half_narrow as half

fixture = half.fixture
pixel = half.pixel
pair = half.pair


def encode(d, b, bits, high, rounding, *, sm=86):
    if (bits, high, rounding) not in forms():
        raise ValueError('expected unsigned narrow floor or unsigned byte nearest')
    return (half.encode(d, b, bits, high, sm=sm) & ~(3 << 78)) | rounding << 78


def forms():
    return tuple((bits, high, mode) for bits, mode in ((16, 1), (8, 1), (8, 0)) for high in (0, 1))


def expected(row, word):
    x = 0 if (word >> 32 & 255) == 255 else row[0]
    value = struct.unpack('<ee', x.to_bytes(4, 'little'))[word >> 60 & 1]
    maximum = 65535 if word >> 75 & 1 else 255
    if not math.isfinite(value):
        return maximum if value > 0 else 0
    result = math.floor(value) if word >> 78 & 3 else round(value)
    return min(maximum, max(0, result))


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class UnsignedHalfModes(unittest.TestCase):
    def test_words(self):
        floor32 = encode(19, 2, 8, 0, 1) ^ (3 << 84 | 2 << 75)
        self.assertEqual(floor32, fixture.AMPERE_CTL | 0x002070000000000200137305)
        nearest8 = encode(15, 15, 8, 0, 0) ^ (3 << 84)
        self.assertEqual(nearest8, fixture.AMPERE_CTL | 0x002020000000000f000f7305)
        for bits, high, mode, sm in ((16, 0, 0, 86), (8, 1, 2, 86), (8, 2, 1, 86),
                                     (8, 1, 1, 80), (8, 1, 1, 90)):
            with self.assertRaises(ValueError):
                encode(2, 8, bits, high, mode, sm=sm)

    def test_results(self):
        samples = [(x, 0, 0) for x in (0x7e00fc01, 0x7fff3c00, 0x40007c01, 0x5bf45bf8,
                                       0x3fff7bff, 0xbc005bf7, 0x7bffff00, 0x80000000,
                                       0x000183ff, 0xf4003800, 0x43003bff, 0x41003e00,
                                       0x38013dff, 0x37ff3e01, 0x7c007c00)]
        for shape in forms():
            for d, b in ((2, 8), (12, 12), (254, 253), (0, 255)):
                with self.subTest(shape=shape, registers=(d, b)):
                    word = encode(d, b, *shape)
                    asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
                    for row in samples:
                        self.assertEqual(half.video.red_bits(asm, row), expected(row, word))
