"""SM86 binary64 register pair to signed/unsigned 64-bit integer with four rounding modes."""
from pathlib import Path
import math
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_ampere_f64i32 as i32

fixture = i32.fixture
video = i32.video


def edges():
    values = [0, 1, (1 << 52) - 1, 1 << 52, 0x7fefffffffffffff,
              0x7ff0000000000000, 0x7ff0000000000001, 0x7ff8000000000000, 0x7fffffffffffffff]
    for n in (0.5, 1, 1.5, 2, 2.5, 3.5, 2**24 + 1, 2**30 + 0.5, 2**31 - 0.5, 2**31,
              2**32 - 1.5, 2**32 - 0.5, 2**32, 2**32 + 0.5, 2**32 + 1, 2**32 + 1.5,
              2**51 + 0.5, 2**52 - 0.5, 2**52, 2**53, 2**62, 2**63, 2**64):
        bits = int.from_bytes(struct.pack('<d', n), 'little')
        values.extend((bits - 1, bits, bits + 1))
    return tuple((v & 0xffffffff, v >> 32 | s, 0) for v in values for s in (0, 1 << 31))


ROWS = edges()
MODES = ((True, False), (False, True), (True, True), (False, False))


def encode(d, b, signed, pred=7, *, trunc=False, sm=86):
    return i32.encode(d, b, signed, trunc, pred, sm=sm) | 1 << 75


def directed(d, b, signed, mode, pred=7, *, sm=86):
    return i32.directed(d, b, signed, mode, pred, sm=sm) | 1 << 75


def pixel(word, high=False):
    d = word >> 16 & 255
    move = fixture.ampere_inst(0x202, rd=0, fields=((32, 8, d+high), (72, 4, 15)))
    code = i32.pixel(word)
    return code[:-32] + move + code[-16:]


def expected(row, word, high):
    if word >> 32 & 255 == 255:
        return 0
    f = struct.unpack('<d', struct.pack('<II', *row[:2]))[0]
    signed = word >> 72 & 1
    if math.isnan(f):
        value = 2**63
    else:
        lo, hi = (-2**63, 2**63 - 1) if signed else (0, 2**64 - 1)
        f = min(hi, max(lo, f))
        value = (round, math.floor, math.ceil, int)[word >> 78 & 3](f)
    return value >> (32*high) & 0xffffffff


def cases():
    for signed, mode in ((True, 0), (False, 3), (True, 3), (False, 0),
                         (True, 1), (True, 2), (False, 1), (False, 2)):
        for d, b in ((4, 4), (20, 6), (0, 8), (252, 252), (0, 255)):
            word = (directed(d, b, signed, mode) if mode in (1, 2)
                    else encode(d, b, signed, trunc=mode == 3))
            for high in (False, True):
                yield word, high


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class DoubleToLong(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                encode(4, 4, True, sm=sm)
        for args, raw in (((4, 4, True), 0x00000000003019000000000400047311),
                          ((20, 6, False), 0x000000000030d8000000000600147311)):
            word = encode(*args, trunc=not args[2])
            self.assertEqual(word, fixture.AMPERE_CTL | raw)
            for high in (False, True):
                asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word, high), 'sm86')
                self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert|OpConvertFTo[SU]')
                for row in ROWS:
                    self.assertEqual(video.red_bits(asm, row), expected(row, word, high))

    def test_pairs(self):
        video.Video.batch(self, [(c, None) for c in cases()], pixel, expected,
                          ROWS, 'sm86', uint_output=True)

    def test_seeded(self):
        items = [((encode(8, 8, signed, trunc=trunc), high), None)
                 for signed, trunc in MODES for high in (True, False)]
        items.extend(((directed(8, 8, signed, mode), high), None)
                     for signed in (True, False) for mode in (1, 2) for high in (True, False))
        video.Video.batch(self, items, pixel, expected, tuple(i32.wide.input_rows(3, seed=364)),
                          'sm86', uint_output=True)

    def test_precision(self):
        for signed in (True, False):
            word = encode(8, 8, signed, trunc=not signed)
            lanes = [fixture.IndexedFragmentInterpolation.translate(self, pixel(word, i), 'sm86')
                     for i in (0, 1)]
            for bits, value in ((0x7ff0000000000001, 1 << 63), (0xfff8000000000000, 1 << 63),
                                (0x7ff0000000000000, (1 << (63 if signed else 64)) - 1),
                                (0xfff0000000000000, 1 << 63 if signed else 0),
                                (0x3fe0000000000001, int(signed)),
                                (0x41effffffff00000, 2**32 if signed else 2**32-1)):
                row = bits & 0xffffffff, bits >> 32, 0
                got = sum(video.red_bits(asm, row) << (32*i) for i, asm in enumerate(lanes))
                self.assertEqual(got, value)

    def test_signed_truncation(self):
        word = encode(4, 4, True, trunc=True)
        self.assertEqual(word, fixture.AMPERE_CTL | 0x000000000030d9000000000400047311)
        lanes = [fixture.IndexedFragmentInterpolation.translate(self, pixel(word, i), 'sm86')
                 for i in (0, 1)]
        for bits, value in ((0xbfefffffffffffff, 0), (0xbff8000000000000, -1),
                            (0x41effffffff00000, 2**32-1), (0xc1effffffff00000, 1-2**32),
                            (0xc1f0000000080000, -2**32), (0x43dfffffffffffff, 2**63-1024),
                            (0xc3dfffffffffffff, 1024-2**63), (0x43e0000000000000, 2**63-1),
                            (0xc3e0000000000000, -2**63), (0xfff0000000000001, -2**63)):
            row = bits & 0xffffffff, bits >> 32, 0
            got = sum(video.red_bits(asm, row) << (32*i) for i, asm in enumerate(lanes))
            self.assertEqual(got, value & 0xffffffffffffffff, hex(bits))

    def test_unsigned_nearest(self):
        word = encode(20, 6, False)
        self.assertEqual(word, fixture.AMPERE_CTL | 0x00000000003018000000000600147311)
        lanes = [fixture.IndexedFragmentInterpolation.translate(self, pixel(word, i), 'sm86')
                 for i in (0, 1)]
        for bits, value in ((0x3fe0000000000000, 0), (0x3fe0000000000001, 1),
                            (0x3ff8000000000000, 2), (0x4004000000000000, 2),
                            (0x41efffffffefffff, 2**32-1), (0x41effffffff00000, 2**32),
                            (0x43dfffffffffffff, 2**63-1024), (0x43e0000000000000, 2**63),
                            (0x43e0000000000001, 2**63+2048), (0x43efffffffffffff, 2**64-2048),
                            (0x43f0000000000000, 2**64-1), (0xc3e0000000000001, 0),
                            (0x7ff0000000000000, 2**64-1), (0xfff0000000000000, 0),
                            (0xfff0000000000001, 2**63), (0x7ff8000000000000, 2**63)):
            row = bits & 0xffffffff, bits >> 32, 0
            got = sum(video.red_bits(asm, row) << (32*i) for i, asm in enumerate(lanes))
            self.assertEqual(got, value, hex(bits))

    def test_directed(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                directed(4, 4, True, 1, sm=sm)
        words = [directed(4, 4, signed, mode) for signed in (True, False) for mode in (1, 2)]
        self.assertEqual(words, [fixture.AMPERE_CTL | raw for raw in (
            0x00000000003059000000000400047311, 0x00000000003099000000000400047311,
            0x00000000003058000000000400047311, 0x00000000003098000000000400047311)])
        modules = [[fixture.IndexedFragmentInterpolation.translate(self, pixel(w, i), 'sm86')
                    for i in (0, 1)] for w in words]
        carry = 1 << 32
        for bits, values in (
                (0x8000000000000000, (0, 0, 0, 0)),
                (0x0000000000000001, (0, 1, 0, 1)),
                (0x8000000000000001, (-1, 0, 0, 0)),
                (0xbff0000000000001, (-2, -1, 0, 0)),
                (0x41efffffffffffff, (carry - 1, carry, carry - 1, carry)),
                (0xc1efffffffffffff, (-carry, 1 - carry, 0, 0)),
                (0xc1f0000000000001, (-carry - 1, -carry, 0, 0)),
                (0x43efffffffffffff, (2**63 - 1,) * 2 + (2**64 - 2048,) * 2),
                (0x43f0000000000000, (2**63 - 1,) * 2 + (2**64 - 1,) * 2),
                (0xfff0000000000001, (2**63,) * 4)):
            row = bits & 0xffffffff, bits >> 32, 0
            for pair, value in zip(modules, values):
                got = sum(video.red_bits(asm, row) << (32*i) for i, asm in enumerate(pair))
                self.assertEqual(got, value % (1 << 64), hex(bits))

    def test_invalid(self):
        bad = []
        reason = 'Ampere 311 at 0x20: F2I from F64 operand'
        for signed in (True, False):
            for mode in range(4):
                word = encode(4, 8, signed) | mode << 78
                bad.extend(((word ^ 1 << bit, False), reason)
                           for bit in (*range(24, 32), 32, *range(40, 72), 73, 74, 77,
                                       *range(80, 84), *range(86, 105)))
                bad.append(((word | 254 << 32, False), reason))
                bad.extend(((word & ~(255 << 16) | d << 16, False), reason) for d in (1, 253, 254, 255))
                for form in (0, 2, 3, 4, 5, 6, 7):
                    other = word & ~(7 << 9) | form << 9
                    bad.append(((other, False), f'Ampere {other & 0xfff:03x} at 0x0: F2I from F64 operand'))
        video.Video.batch(self, [case for case in bad if not converts(case[0][0])], pixel, arch='sm86')
