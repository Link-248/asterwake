"""SM86 directed S32 and U32 to F32 conversion, including in-place operands."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_i2f64 as pair
import test_dmsh_maxwell_video as video

fixture = pair.fixture


def encode(d, b, signed, mode, *, sm=86):
    return pair.encode(d, b, signed, sm=sm) ^ (0x112 ^ 0x106) ^ (1 << 75) | mode << 78


def pair_form(word):
    # Reuse the source-load and output moves of a two-word conversion.
    return word ^ (0x112 ^ 0x106)


def pixel(word):
    code = pair.pixel(pair_form(word))
    return code[:-48] + word.to_bytes(16, 'little') + code[-32:]


def expected(row, word):
    n = pair.value(row, pair_form(word))
    if word >> 74 & 1 and n >= 2**31:
        n -= 2**32
    mode = word >> 78 & 3
    bits, = struct.unpack('<I', struct.pack('<f', n))
    nearest, = struct.unpack('<f', struct.pack('<I', bits))
    up = mode == 2 or mode == 3 and n < 0
    if up and nearest < n:
        bits += -1 if n < 0 else 1
    if not up and nearest > n:
        bits += 1 if n < 0 else -1
    return bits


def samples():
    values = (0, 1, 2**24-1, 2**24, 2**24+1, 2**24+3, 2**31-129, 2**31-128,
              2**31-127, 2**31-65, 2**31-64, 2**31-1, 2**31, 2**31+1, 2**31+63,
              2**31+64, 2**31+65, 2**32-257, 2**32-256, 2**32-255, 2**32-129,
              2**32-128, 2**32-127, 2**32-1)
    return tuple((x, x ^ 0xffffffff, 0) for x in values)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class DirectedInteger(unittest.TestCase):
    def test_sources(self):
        for d, b, signed, raw in (
                (0, 4, False, 0x002090000000000400007306),
                (4, 6, True, 0x002094000000000600047306),
                (0, ('u', 4), False, 0x082090000000000400007d06),
                (30, (3, 0), False, 0x0020900000c00000001e7b06),
                (7, ('i', 32), False, 0x002090000000002000077906)):
            self.assertEqual(encode(d, b, signed, 2), fixture.AMPERE_CTL | raw)
        with self.assertRaises(ValueError):
            encode(0, 4, False, 2, sm=53)

    def test_records(self):
        items = [((encode(d, b, signed, mode),), None)
                 for d, b in ((4, 4), (0, 4), (0, ('u', 4)), (30, (3, 0)), (4, (3, 4)),
                              (0, 255), (7, ('i', 0x7fffffff)), (7, ('i', 0xffffffff)))
                 for signed in (False, True) for mode in (1, 2, 3)]
        video.Video.batch(self, items, pixel, expected, samples(), 'sm86', uint_output=True)
