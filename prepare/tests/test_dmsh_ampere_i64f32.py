"""SM86 integer pairs to binary32 with a single rounding step."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_ampere_i64f64 as pair

fixture = pair.fixture
video = pair.video


def edges():
    values = [0, 1, 3, 2**24 - 1, 2**31, 2**32 - 1, 2**32, 2**32 + 1,
              2**63 - 1, 2**63, 2**64 - 1]
    for e in (24, 31, 32, 55, 62, 63):
        step = 1 << (e - 23)
        for base in (1 << e, (1 << e) + step, (1 << (e + 1)) - step):
            mid = base + step // 2
            values.extend((mid - 1, mid, mid + 1))
    return tuple((n & 0xffffffff, n >> 32 & 0xffffffff, 0)
                 for x in values for n in (x, -x))


ROWS = edges()


def encode(d=6, b=4, signed=False, mode=2, pred=7, *, sm=86):
    word = pair.encode(d, b, signed, sm=sm) ^ (1 << 75)
    return word & ~(15 << 12) | pred << 12 | mode << 78


def pixel(word):
    code = pair.pixel(word)
    b = word >> 32 & 63
    if word & 4095 == 0xd12 and b < 62:
        upper = fixture.ampere_inst(0xab9, rd=b+1, fields=((38, 16, 4), (54, 5, 3), (73, 3, 4)))
        code = code[:-48] + upper + code[-48:]
    return code


def expected(row, word):
    if word >> 16 & 255 == 255:
        return 0
    if word & 4095 == 0x312 and word >> 32 & 255 == 255:
        return 0
    if word & 4095 == 0xd12 and word >> 32 & 63 == 63:
        return 0
    x = int.from_bytes(struct.pack('<II', *row[:2]), 'little', signed=bool(word >> 74 & 1))
    sign = int(x < 0) << 31
    n = abs(x)
    center = int.from_bytes(struct.pack('<f', n), 'little')
    if n < 2**24:
        return sign | center

    # A binary64 intermediate can lose the bit that breaks an exact tie.
    # Choose among adjacent binary32 values using exact integer distances instead.
    mode = word >> 78 & 3
    candidates = [(int(struct.unpack('<f', struct.pack('<I', i))[0]), i)
                  for i in (center-1, center, center+1)]
    if mode == 0:
        _, bits = min(candidates, key=lambda p: (abs(n-p[0]), p[1] & 1))
    elif mode == (1 if x < 0 else 2):
        _, bits = min(p for p in candidates if p[0] >= n)
    else:
        _, bits = max(p for p in candidates if p[0] <= n)
    return sign | bits


def cases():
    for signed, mode in ((True, 0), (False, 2)):
        for b in (('u', 4), ('u', 60), ('u', 63)):
            yield encode(0, b, signed, mode)
    yield encode(0, (3, 0), True, 0)


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class LongToSingle(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                encode(sm=sm)
        records = (
            ((22, ('u', 4), False, 2), 0x00000000083090000000000400167d12),
            ((24, ('u', 4), False, 2), 0x00000000083090000000000400187d12),
            ((18, ('u', 8), False, 2), 0x00000000083090000000000800127d12),
            ((3, ('u', 4), True, 0, 1), 0x00000000083014000000000400031d12),
            ((9, (0, 0x1b0), True, 0), 0x000000000030140000006c0000097b12))
        for args, raw in records:
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | raw)
            asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
            self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert|OpConvert[SU]ToF')
            if word >> 12 & 15 != 7:
                continue
            bank, off = args[1] if word & 4095 == 0xb12 else (3, 0)
            for row in ROWS:
                data = {(f'%fp_c{bank}', off+4*i): row[i] for i in (0, 1)}
                self.assertEqual(video.red_bits(asm, data), expected(row, word), row)

    def test_pairs(self):
        items = [((w,), None) for w in cases()]
        video.Video.batch(self, items, pixel, expected, ROWS, 'sm86', uint_output=True)

    def test_seeded(self):
        items = [((w,), None) for w in cases()]
        video.Video.batch(self, items, pixel, expected, tuple(pair.i32.wide.input_rows(3, seed=361)),
                          'sm86', uint_output=True)

    def test_invalid(self):
        bad = []
        for b, pc, fields in ((('u', 4), 32, [32, *range(38, 64)]),
                              ((3, 0), 0, [*range(32, 41), *range(59, 64)])):
            word = encode(6, b, True, 0)
            reason = f'Ampere {word & 4095:03x} at 0x{pc:x}: I2F from 64 bits'
            reserved = [*range(24, 32), *fields, *range(64, 74), *range(77, 84), *range(86, 105)]
            bad.extend(((word ^ 1 << bit,), reason) for bit in reserved)
            for signed in (True, False):
                for mode in range(4):
                    if (signed and mode == 0) or (not signed and mode == 2 and b[0] == 'u'):
                        continue
                    bad.append(((encode(6, b, signed, mode),), reason))
        bad.append(((encode(6, ('u', 62)),), 'Ampere d12 at 0x10: I2F from 64 bits'))
        for form in (0, 2, 3, 4, 7):
            word = encode() & ~(7 << 9) | form << 9
            bad.append(((word,), f'Ampere {word & 4095:03x} at 0x0: I2F from 64 bits'))
        video.Video.batch(self, [case for case in bad if not converts(case[0][0])], pixel, arch='sm86')
