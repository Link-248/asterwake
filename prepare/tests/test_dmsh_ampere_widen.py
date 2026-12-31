"""SM86 exact widening to a low/high binary64 register pair."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_maxwell_video as video
import test_dmsh_ampere_dsetp as dp
from ampere_uniform import input_rows

fixture = dp.fixture
EDGES = (0, 1, 2, 3, 7, 8, 9, 0x3fffff, 0x400000, 0x400001, 0x7fffff,
         0x800000, 0x800001, 0x3f800000, 0x3f800001, 0x3f800007, 0x3f800008,
         0x40000000, 0x7f7fffff, 0x7f800000, 0x7f800001, 0x7fc00000, 0x7fffffff)
VALUES = tuple(v | s for v in EDGES for s in (0, 1 << 31))
ROWS = tuple((v, v ^ 0x80000000, VALUES[-1-i]) for i, v in enumerate(VALUES))


def encode(d=8, b=8, modifier=0, *, sm=86):
    if sm != 86:
        raise ValueError('expected SM86')
    if isinstance(b, tuple):
        bank, offset = b
        slot = 0xb10 | offset << 38 | bank << 54
    else:
        slot = 0x310 | b << 32
    return fixture.AMPERE_CTL | slot | 7 << 12 | d << 16 | modifier << 62 | 3 << 75 | 2 << 84


def pixel(word, high=False):
    inst = fixture.ampere_inst
    b, d = word >> 32 & 255, word >> 16 & 255
    read = inst(0xa02, rd=b, fields=((54, 5, 3), (72, 4, 15))) if word & 0xfff == 0x310 else b''
    return (dp.fragment.pixel_header() + read + word.to_bytes(16, 'little') +
            inst(0x202, rd=0, fields=((32, 8, d + high), (72, 4, 15))) +
            inst(0x94d, fields=((87, 3, 7),)))


def expected(row, word, high):
    value = row[0] if word & 0xfff == 0x310 else row[(word >> 40) & 3]
    if word & 0xfff == 0x310 and word >> 32 & 255 == 255:
        value = 0
    if word & 1 << 62:
        value &= 0x7fffffff
    if word & 1 << 63:
        value ^= 0x80000000
    single = struct.unpack('<f', value.to_bytes(4, 'little'))[0]
    # Arithmetic quiets a signaling input, even on hosts whose unpack preserves it.
    return struct.unpack('<II', struct.pack('<d', single * 1.0))[high]


def cases():
    for high in (False, True):
        for d, b in ((8, 8), (8, 9), (26, 15), (252, 255), (0, (3, 0)), (6, (3, 4)), (4, (3, 8))):
            for mod in (range(4) if b in (8, 15) else (0,)):
                yield encode(d, b, mod), high


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class Widen(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                encode(sm=sm)
        records = (
            ((8, 8), (0x000fea0000201800, 0x0000000800087310)),
            ((16, 16), (0x000fea0000201800, 0x0000001000107310)),
            ((26, 15), (0x000fea0000201800, 0x0000000f001a7310)),
            ((16, 28, 1), (0x000fea0000201800, 0x4000001c00107310)),
            ((10, 24, 2), (0x000fea0000201800, 0x80000018000a7310)),
            ((6, (0, 0x180)), (0x000fea0000201800, 0x0000600000067b10)),
            ((6, (0, 0x188)), (0x000fea0000201800, 0x0000620000067b10)))
        for args, (hi, lo) in records:
            word = encode(*args)
            self.assertEqual(word, hi << 64 | lo)
            bank, off = args[1] if isinstance(args[1], tuple) else (3, 0)
            for high in (False, True):
                asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word, high), 'sm86')
                self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert')
                for v in VALUES:
                    self.assertEqual(video.red_bits(asm, {(f'%fp_c{bank}', off): v}),
                                     expected((v, v, v), word, high))

    def test_pairs(self):
        video.Video.batch(self, [(c, None) for c in cases()], pixel, expected, ROWS,
                          'sm86', uint_output=True)

    def test_random(self):
        rows = tuple(input_rows(1, seed=334))
        video.Video.batch(self, [((encode(8, 9), lane), None) for lane in (0, 1)],
                          pixel, expected, rows, 'sm86', uint_output=True)

    def test_consumer(self):
        inst = fixture.ampere_inst
        pair = b''.join(inst(0xa02, rd=i, fields=((38, 16, 4 * (i - 9)), (54, 5, 3), (72, 4, 15)))
                        for i in (10, 11))
        compare = dp.pixel(dp.dsetp(2, a=8, b=10))[-48:]
        for b in (8, 9):
            word = encode(8, b)
            code = pixel(word)[:-32] + pair + compare
            asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
            self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert')
            for row in ROWS:
                lo, hi = (expected(row, word, i) for i in (0, 1))
                ordered = (row[0] & 0x7fffffff) <= 0x7f800000
                self.assertEqual(video.red_bits(asm, (row[0], lo, hi)), int(ordered))
                self.assertEqual(video.red_bits(asm, (row[0], lo ^ 1, hi)), 0)

    def test_invalid(self):
        invalid = []
        for b, pc in ((8, 16), ((3, 4), 0)):
            word = encode(8, b)
            reserved = list(range(24, 32)) + list(range(64, 105))
            reserved += list(range(40, 62)) if b == 8 else [*range(32, 40), *range(59, 64)]
            reason = f'Ampere {word & 0xfff:03x} at 0x{pc:x}: F2F.F64.F32 operand'
            invalid.extend(((word ^ 1 << bit,), reason) for bit in reserved)
            invalid.extend(((encode(d, b),), reason) for d in (1, 253, 254, 255))
        for form in (0, 2, 3, 4, 6, 7):
            word = encode() & ~(7 << 9) | form << 9
            invalid.append(((word,), f'Ampere {word & 0xfff:03x} at 0x0: F2F.F64.F32 operand'))
        # Other width pairs remain unsupported by this opcode.
        for src, dst in ((1, 3), (3, 1), (3, 3), (2, 2), (0, 3), (3, 0)):
            raw = (encode() & ~(3 << 75 | 3 << 84)) | dst << 75 | src << 84
            invalid.append(((raw,), 'Ampere 310 at 0x10: F2F.F64.F32 operand'))
        video.Video.batch(self, [case for case in invalid if not converts(case[0][0])], pixel, arch='sm86')
