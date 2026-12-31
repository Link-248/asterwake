"""SM86 exact binary64 conversion from 32-bit integers."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from test_dmsh_ampere_convert import converts
import test_dmsh_ampere_widen as wide

fixture = wide.fixture
EDGES = (0, 1, 2, 3, 0x7ff, 0x800, 0x801, 0xffff, 0x10000, 0x7fffff, 0x800000,
         0xffffff, 0x1000000, 0x1000001, 0x1000003, 0x1ffffff, 0x7ffffffe, 0x7fffffff,
         0x80000000, 0x80000001, 0x800007ff, 0x80000800, 0x80000801, 0xbfffffff,
         0xff000001, 0xff7fffff, 0xff800001, 0xfffff7ff, 0xfffff800, 0xfffffffd,
         0xfffffffe, 0xffffffff)
ROWS = tuple((v, v ^ 0x80000000, EDGES[-i-1]) for i, v in enumerate(EDGES))


def encode(d=8, b=8, signed=True, *, sm=86):
    if sm != 86:
        raise ValueError('expected SM86')
    if isinstance(b, tuple):
        kind, value = b
        if kind == 'u':
            source = 0xd12 | value << 32 | 1 << 91
        elif kind == 'i':
            source = 0x912 | value << 32
        else:
            source = 0xb12 | kind << 54 | value << 38
    else:
        source = 0x312 | b << 32
    return (fixture.AMPERE_CTL | source | 7 << 12 | d << 16 | signed << 74 |
            3 << 75 | 2 << 84)


def pixel(word, high=False):
    inst = fixture.ampere_inst
    op, b, d = word & 4095, word >> 32 & 255, word >> 16 & 255
    read = b''
    if op == 0x312 and b != 255:
        read = inst(0xa02, rd=b, fields=((54, 5, 3), (72, 4, 15)))
    if op == 0xd12 and b & 63 != 63:
        read = inst(0xab9, rd=b & 63, fields=((54, 5, 3), (73, 3, 4)))
    return (wide.dp.fragment.pixel_header() + read + word.to_bytes(16, 'little') +
            inst(0x202, rd=0, fields=((32, 8, d+high), (72, 4, 15))) +
            inst(0x94d, fields=((87, 3, 7),)))


def value(row, word):
    op = word & 4095
    if op == 0x912:
        return word >> 32 & 0xffffffff
    if op == 0xb12:
        return row[word >> 40 & 3]
    if op == 0x312 and word >> 32 & 255 == 255 or op == 0xd12 and word >> 32 & 63 == 63:
        return 0
    return row[0]


def expected(row, word, high):
    x = value(row, word)
    if word >> 74 & 1 and x >= 1 << 31:
        x -= 1 << 32
    return struct.unpack('<II', struct.pack('<d', x))[high]


def cases():
    for signed in (False, True):
        for d, b in ((8, 8), (8, 9), (252, 254), (0, 255), (18, ('u', 4)),
                     (4, ('u', 62)), (8, ('u', 63)), (0, (3, 0)), (6, (3, 4)),
                     (4, (3, 8)), (20, ('i', 1)), (0, ('i', 0x1000001))):
            for high in (False, True):
                yield encode(d, b, signed), high


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class IntegerToDouble(unittest.TestCase):
    def test_words(self):
        for sm in (53, 75, 80, 90, 100):
            with self.assertRaises(ValueError):
                encode(sm=sm)
        records = (
            ((4, 10, True), 0x0000000000201c000000000a00047312),
            ((18, ('u', 4), True), 0x0000000008201c000000000400127d12),
            ((8, ('u', 4), False), 0x00000000082018000000000400087d12),
            ((6, (0, 0x1bc), False), 0x000000000020180000006f0000067b12),
            ((4, (0, 0x184), True), 0x0000000000201c000000610000047b12),
            ((20, ('i', 1), True), 0x0000000000201c000000000100147912))
        for args, raw in records:
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | raw)
            bank, offset = args[1] if word & 4095 == 0xb12 else (3, 0)
            for high in (False, True):
                asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word, high), 'sm86')
                self.assertNotRegex(asm, r'OpType(Float|Int) 64|OpFConvert|OpConvert[SU]ToF')
                for x in EDGES:
                    values = {(f'%fp_c{bank}', offset): x}
                    self.assertEqual(wide.video.red_bits(asm, values), expected((x,)*4, word, high))

    def test_pairs(self):
        wide.video.Video.batch(self, [(c, None) for c in cases()], pixel, expected, ROWS,
                               'sm86', uint_output=True)

    def test_seeded(self):
        items = [((encode(8, 8, s), hi), None) for s in (False, True) for hi in (False, True)]
        wide.video.Video.batch(self, items, pixel, expected, tuple(wide.input_rows(1, seed=345)),
                               'sm86', uint_output=True)

    def test_consumer(self):
        inst = fixture.ampere_inst
        pair = b''.join(inst(0xa02, rd=i, fields=((38, 16, 4*(i-9)), (54, 5, 3), (72, 4, 15)))
                        for i in (10, 11))
        compare = wide.dp.pixel(wide.dp.dsetp(2, a=8, b=10))[-48:]
        for signed in (False, True):
            for b in (8, 9):
                word = encode(8, b, signed)
                code = pixel(word)[:-32] + pair + compare
                asm = fixture.IndexedFragmentInterpolation.translate(self, code, 'sm86')
                for row in ROWS:
                    lo, hi = (expected(row, word, lane) for lane in (0, 1))
                    self.assertEqual(wide.video.red_bits(asm, (row[0], lo, hi)), 1)
                    self.assertEqual(wide.video.red_bits(asm, (row[0], lo ^ 1, hi)), 0)

    def test_invalid(self):
        bad = []
        for b, pc, fields in ((8, 16, range(40, 64)), (('u', 4), 16, range(38, 64)),
                              ((3, 4), 0, [*range(32, 40), *range(59, 64)]),
                              (('i', 1), 0, (60, 61))):
            word = encode(8, b)
            reason = f'Ampere {word & 4095:03x} at 0x{pc:x}: I2F.F64 operand'
            reserved = [*range(24, 32), *fields, *range(64, 74), *range(77, 84), *range(86, 105)]
            bad.extend(((word ^ 1 << bit,), reason) for bit in reserved)
            bad.extend(((encode(d, b),), reason) for d in (1, 253, 254, 255))
        for form in (0, 2, 3, 7):
            word = encode() & ~(7 << 9) | form << 9
            bad.append(((word,), f'Ampere {word & 4095:03x} at 0x0: I2F.F64 operand'))
        wide.video.Video.batch(self, [case for case in bad if not converts(case[0][0])], pixel, arch='sm86')
