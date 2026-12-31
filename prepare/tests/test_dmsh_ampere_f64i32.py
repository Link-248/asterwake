"""SM86 binary64 pair to signed or unsigned 32-bit integer."""
from pathlib import Path
import math
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_ampere_narrow as narrow

wide = narrow.wide
fixture = narrow.fixture
video = wide.video
MODES = ((True, False), (True, True), (False, True), (False, False))


def edges():
    values = [0, 1, 0xfffffffffffff, 1 << 52, 0x7fefffffffffffff,
              0x7ff0000000000000, 0x7ff0000000000001, 0x7ff8000000000000, 0x7fffffffffffffff]
    for anchor in (0.5, 1, 1.5, 2, 2.5, 3.5, 2**24 + 1, 2**30 + 0.5, 2**31 - 1.5,
                   2**31 - 1, 2**31 - 0.5, 2**31, 2**31 + 0.5, 2**31 + 1.5,
                   2**32 - 2.5, 2**32 - 1.5, 2**32 - 1, 2**32 - 0.5, 2**32):
        bits = int.from_bytes(struct.pack('<d', anchor), 'little')
        values.extend((bits - 1, bits, bits + 1))
    return tuple((n & 0xffffffff, n >> 32 | s, 0) for n in values for s in (0, 1 << 31))


ROWS = edges()


def encode(d, b, signed, trunc, pred=7, *, sm=86):
    if sm != 86:
        raise ValueError('expected SM86')
    return (fixture.AMPERE_CTL | 0x311 | pred << 12 | d << 16 | b << 32 |
            signed << 72 | 2 << 75 | (3 if trunc else 0) << 78 | 3 << 84)


def directed(d, b, signed, mode, pred=7, *, sm=86):
    if mode not in (1, 2):
        raise ValueError('expected floor or ceiling')
    return encode(d, b, signed, False, pred, sm=sm) | mode << 78


def pixel(word):
    # Reuse the binary64 pair loader and scalar result readback.
    code = narrow.pixel(word & ~1)
    return code[:-48] + word.to_bytes(16, 'little') + code[-32:]


def expected(row, word):
    if word >> 32 & 255 == 255 or word >> 16 & 255 == 255:
        return 0
    f = struct.unpack('<d', struct.pack('<II', *row[:2]))[0]
    if math.isnan(f):
        return 0x80000000
    lo, hi = (-2**31, 2**31 - 1) if word >> 72 & 1 else (0, 2**32 - 1)
    f = min(hi, max(lo, f))
    return (round, math.floor, math.ceil, int)[word >> 78 & 3](f) & 0xffffffff


def cases():
    for mode in MODES:
        for d, b in ((0, 8), (31, 2), (8, 8), (9, 8), (254, 252), (0, 255), (255, 8)):
            yield encode(d, b, *mode)
    for signed in (True, False):
        for mode in (1, 2):
            for d, b in ((0, 8), (31, 2), (8, 8), (9, 8), (254, 252), (0, 255), (255, 8)):
                yield directed(d, b, signed, mode)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class DoubleToInteger(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                encode(0, 8, True, True, sm=sm)
        records = (
            ((31, 2, False, True), 0x000000000030d00000000002001f7311),
            ((19, 16, True, True, 10), 0x000000000030d100000000100013a311),
            ((19, 16, True, True, 8), 0x000000000030d1000000001000138311),
            ((0, 8, True, False), 0x00000000003011000000000800007311))
        for args, raw in records:
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | raw)
            asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
            self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert|OpConvertFTo[SU]')
            if word >> 12 & 15 == 7:
                for row in ROWS:
                    self.assertEqual(video.red_bits(asm, row), expected(row, word))

    def test_pairs(self):
        video.Video.batch(self, [((w,), None) for w in cases()], pixel, expected,
                          ROWS, 'sm86', uint_output=True)

    def test_seeded(self):
        items = [((encode(9, 8, *mode),), None) for mode in MODES]
        items.extend(((directed(9, 8, signed, mode),), None)
                     for signed in (True, False) for mode in (1, 2))
        video.Video.batch(self, items, pixel, expected, tuple(wide.input_rows(3, seed=355)),
                          'sm86', uint_output=True)

    def test_precision(self):
        for mode in MODES:
            word = encode(9, 8, *mode)
            asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
            # The next double above 0.5 rounds up, the prior double below 1 truncates to zero.
            bits = 0x3fefffffffffffff if mode[1] else 0x3fe0000000000001
            row = bits & 0xffffffff, bits >> 32, 0
            f = struct.unpack('<d', struct.pack('<Q', bits))[0]
            narrowed = struct.unpack('<f', struct.pack('<f', f))[0]
            got = video.red_bits(asm, row)
            self.assertEqual(got, 0 if mode[1] else 1)
            self.assertNotEqual(got, int(narrowed) if mode[1] else round(narrowed))
            self.assertEqual(video.red_bits(asm, (1, 0x7ff00000, 0)), 0x80000000)
            self.assertEqual(video.red_bits(asm, (0, 0x7ff00000, 0)),
                             0x7fffffff if mode[0] else 0xffffffff)

    def test_unsigned_nearest(self):
        word = encode(31, 2, False, False)
        self.assertEqual(word, fixture.AMPERE_CTL | 0x000000000030100000000002001f7311)
        asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
        for bits, want in ((0x41dfffffffdfffff, 0x7fffffff), (0x41dfffffffe00000, 0x80000000),
                           (0x41e0000000100000, 0x80000000), (0x41e0000000100001, 0x80000001),
                           (0x41e00000002fffff, 0x80000001), (0x41e0000000300000, 0x80000002),
                           (0x41efffffffd00000, 0xfffffffe), (0x41efffffffd00001, 0xffffffff),
                           (0x41efffffffefffff, 0xffffffff), (0x41effffffff00000, 0xffffffff),
                           (0x41effffffff00001, 0xffffffff), (0x41f0000000000000, 0xffffffff),
                           (0xc1effffffff00000, 0), (0xfff0000000000001, 0x80000000)):
            row = bits & 0xffffffff, bits >> 32, 0
            self.assertEqual(video.red_bits(asm, row), want, hex(bits))

    def test_directed(self):
        # Signed floor, signed ceiling, unsigned floor, unsigned ceiling.
        words = [directed(0, 8, signed, mode) for signed in (True, False) for mode in (1, 2)]
        self.assertEqual(words, [fixture.AMPERE_CTL | raw for raw in (
            0x00000000003051000000000800007311, 0x00000000003091000000000800007311,
            0x00000000003050000000000800007311, 0x00000000003090000000000800007311)])
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                directed(0, 8, True, 1, sm=sm)
        for mode in (0, 3, 4):
            with self.assertRaises(ValueError):
                directed(0, 8, False, mode)
        modules = [fixture.IndexedFragmentInterpolation.translate(self, pixel(w), 'sm86') for w in words]
        for bits, expected_words in (
                (0x8000000000000000, (0, 0, 0, 0)),
                (0x0000000000000001, (0, 1, 0, 1)),
                (0x8000000000000001, (-1, 0, 0, 0)),
                (0x3ff0000000000001, (1, 2, 1, 2)),
                (0xbff0000000000001, (-2, -1, 0, 0)),
                (0x41dfffffffc00001, (0x7fffffff, 0x7fffffff, 0x7fffffff, 0x80000000)),
                (0xc1dfffffffc00001, (-0x80000000, -0x7fffffff, 0, 0)),
                (0x41efffffffe00001, (0x7fffffff, 0x7fffffff, 0xffffffff, 0xffffffff)),
                (0xfff0000000000001, (0x80000000,) * 4)):
            row = bits & 0xffffffff, bits >> 32, 0
            self.assertEqual(tuple(video.red_bits(asm, row) for asm in modules),
                             tuple(w & 0xffffffff for w in expected_words), hex(bits))

    def test_invalid(self):
        bad = []
        for word in cases():
            if word >> 16 & 255 or word >> 32 & 255 != 8:
                continue
            reason = 'Ampere 311 at 0x20: F2I from F64 operand'
            bad.extend(((word ^ 1 << bit,), reason)
                       for bit in (*range(24, 32), 32, *range(40, 72), 73, 74, 77,
                                   *range(80, 84), *range(86, 105)))
            bad.append((((word & ~(255 << 32)) | 254 << 32,), reason))
        for form in (0, 2, 3, 4, 5, 6, 7):
            word = encode(0, 8, True, True) & ~(7 << 9) | form << 9
            bad.append(((word,), f'Ampere {word & 0xfff:03x} at 0x0: F2I from F64 operand'))
        video.Video.batch(self, [case for case in bad if not converts(case[0][0])], pixel, arch='sm86')
