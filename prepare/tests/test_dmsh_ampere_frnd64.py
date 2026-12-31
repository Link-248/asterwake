"""SM86 binary64 integral rounding to a binary64 register pair."""
from pathlib import Path
import math
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_ampere_dsetp as dp
import test_dmsh_maxwell_video as video

fixture = dp.fixture
RECORDS = (
    ((14, 4, 0), (0x0000000000301800, 0x00000004000e7313)),
    ((22, 2, 3), (0x000000000030d800, 0x0000000200167313)),
    ((4, 4, 1), (0x0000000000305800, 0x0000000400047313)),
    ((8, (0, 0x178), 3), (0x000000000030d800, 0x00005e0000087b13)),
)


def edges():
    values = [0, 1, 0xfffffffffffff, 0x10000000000000, 0x7fefffffffffffff,
              0x7ff0000000000000, 0x7ff0000000000001, 0x7ff8000000000000,
              0x7ff34567deadbeef, 0x7fffffffffffffff]
    for n in (0.5, 1, 1.5, 2, 2.5, 3.5, 2**19-0.5, 2**19+0.5, 2**20-0.5, 2**20+0.5,
              2**20+1.5, 2**21-0.5, 2**21+0.5, 2**24+0.5, 2**31+0.5, 2**32-0.5,
              2**32+0.5, 2**51+0.5, 2**52-0.5, 2**52, 2**53, 2**63, 2**64):
        bits = int.from_bytes(struct.pack('<d', n), 'little')
        values.extend((bits - 1, bits, bits + 1))
    return tuple((v & 0xffffffff, v >> 32 | sign, 0) for v in values for sign in (0, 1 << 31))


ROWS = edges()


def encode(d, b, mode, *, sm=86):
    if sm != 86:
        raise ValueError('expected SM86')
    op = 0x313
    src = b
    if isinstance(b, tuple):
        op = 0xb13
        src = b[0] << 22 | b[1] << 6
    return (fixture.AMPERE_CTL | op | 7 << 12 | d << 16 | src << 32 |
            3 << 75 | mode << 78 | 3 << 84)


def pixel(word, high=False):
    inst = fixture.ampere_inst
    code = [dp.fragment.pixel_header()]
    b = word >> 32 & 255
    if word & 4095 != 0xb13 and b != 255:
        for i in (0, 1):
            code.append(inst(0xa02, rd=b+i, fields=((38, 16, 4*i), (54, 5, 3), (72, 4, 15))))
    d = word >> 16 & 255
    code += [word.to_bytes(16, 'little'), inst(0x202, rd=0, fields=((32, 8, d+high), (72, 4, 15))),
             inst(0x94d, fields=((87, 3, 7),))]
    return b''.join(code)


def expected(row, word, high):
    if word & 4095 == 0x313 and word >> 32 & 255 == 255:
        return 0
    f = struct.unpack('<d', struct.pack('<II', *row[:2]))[0]
    if math.isnan(f):
        return row[high] | (0x80000 if high else 0)
    if math.isinf(f):
        return row[high]
    mode = word >> 78 & 3
    rounded = {0: round, 1: math.floor, 2: math.ceil, 3: math.trunc}[mode](f)
    result = math.copysign(float(rounded), f)
    return struct.unpack('<II', struct.pack('<d', result))[high]


def cases():
    for mode in range(4):
        for d, b in ((4, 4), (14, 2), (252, 252)):
            for high in (False, True):
                yield encode(d, b, mode), high
        for b in ((3, 0), 255):
            for high in (False, True):
                yield encode(8, b, mode), high


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class IntegralDouble(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90):
            with self.assertRaises(ValueError):
                encode(14, 4, 0, sm=sm)
        for args, (hi, lo) in RECORDS:
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | hi << 64 | lo)
            bank, off = args[1] if isinstance(args[1], tuple) else (3, 0)
            for high in (False, True):
                asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word, high), 'sm86')
                self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert')
                for row in ROWS:
                    data = {(f'%fp_c{bank}', off+i*4): row[i] for i in (0, 1)}
                    self.assertEqual(video.red_bits(asm, data), expected(row, word, high), (args, row, high))

    def test_pairs(self):
        video.Video.batch(self, [(c, None) for c in cases()], pixel, expected, ROWS,
                          'sm86', uint_output=True)

    def test_seeded(self):
        items = [((encode(8, 8, mode), high), None)
                 for mode in range(4) for high in (True, False)]
        video.Video.batch(self, items, pixel, expected, tuple(dp.input_rows(3, seed=381)),
                          'sm86', uint_output=True)

    def test_invalid(self):
        bad = []
        for b, pc, fields in ((8, 32, [32, *range(40, 64)]), ((3, 0), 0, [*range(32, 41), *range(59, 64)])):
            word = encode(8, b, 3)
            reason = f'Ampere {word & 4095:03x} at 0x{pc:x}: FRND.F64'
            reserved = [*range(24, 32), *fields, *range(64, 78), *range(80, 105)]
            bad.extend(((word ^ 1 << bit,), reason) for bit in reserved)
            bad.extend(((encode(d, b, 3),), reason) for d in (1, 253, 254, 255))
            for mode in range(3):
                for flag in (62, 63, 80, 91):
                    bad.append(((encode(8, b, mode) ^ 1 << flag,), reason))
        bad.append(((encode(8, 254, 3),), 'Ampere 313 at 0x20: FRND.F64'))
        for form in (0, 2, 3, 4, 6, 7):
            op = (encode(8, 8, 0) & ~0xe00) | form << 9
            bad.append(((op,), f'Ampere {op & 4095:03x} at 0x20: FRND.F64'))
        video.Video.batch(self, [case for case in bad if not converts(case[0][0])], pixel, arch='sm86', uint_output=True)
