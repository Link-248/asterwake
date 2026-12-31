"""SM86 F2I truncation of unsigned narrow results from half operands."""
import math
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_i2f64 as pair
import test_dmsh_maxwell_video as video

fixture = pair.fixture


def encode(d, b, bits, high, *, sm=86):
    if sm != 86 or bits not in (8, 16) or high not in (0, 1):
        raise ValueError('expected SM86 unsigned narrow conversion and H0 or H1')
    return (fixture.AMPERE_CTL | 0x7305 | d << 16 | b << 32 | high << 60 |
            (bits == 16) << 75 | 1 << 77 | 3 << 78 | 1 << 84)


def pixel(word):
    code = pair.pixel(word ^ (0x305 ^ 0x312))
    return code[:-48] + word.to_bytes(16, 'little') + code[-32:]


def expected(row, word):
    x = 0 if (word >> 32 & 255) == 255 else row[0]
    value = struct.unpack('<ee', x.to_bytes(4, 'little'))[word >> 60 & 1]
    maximum = 65535 if word >> 75 & 1 else 255
    return 0 if math.isnan(value) else int(min(maximum, max(0, value)))


def forms():
    return ((16, 0), (16, 1), (8, 0), (8, 1))


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class UnsignedHalfTrunc(unittest.TestCase):
    def test_forms(self):
        self.assertEqual(encode(2, 8, 16, 0), fixture.AMPERE_CTL | 0x0010e8000000000800027305)
        for high in (0, 1):
            wide = encode(12, 12, 16, high) ^ (1 << 72 | 3 << 75)
            self.assertEqual(wide, fixture.AMPERE_CTL | 0x0010f1000000000c000c7305 | high << 60)
        for sm in (53, 80, 90):
            with self.assertRaises(ValueError):
                encode(2, 8, 16, 0, sm=sm)
        with self.assertRaises(ValueError):
            encode(2, 8, 16, 2)

    def test_outputs(self):
        samples = [(x, 0, 0) for x in (0x7e00fc01, 0x7fff3c00, 0x40007c01, 0x5c005bf8,
                                       0x3fff7bff, 0xbc005bf7, 0x7bffff00, 0x80000000,
                                       0x000183ff, 0xf4003800, 0x43003bff)]
        for shape in forms():
            for d, b in ((2, 8), (12, 12), (254, 253), (0, 255)):
                with self.subTest(shape=shape, registers=(d, b)):
                    word = encode(d, b, *shape)
                    asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
                    for row in samples:
                        self.assertEqual(video.red_bits(asm, row), expected(row, word))
