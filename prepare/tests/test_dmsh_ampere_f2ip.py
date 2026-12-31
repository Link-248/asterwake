"""SM86 signed 8-bit conversion and packing through a fragment output."""
import math
import struct
from itertools import islice
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_dsetp as dp
import test_dmsh_maxwell_video as video

fixture = dp.fixture
RZ = 255


def byte(bits):
    x, = struct.unpack('<f', bits.to_bytes(4, 'little'))
    return 0 if math.isnan(x) else round(min(127, max(-128, x))) & 255


def inputs():
    edge = [0, 1, 0x7fffff, 0x800000, 0x7f7fffff, 0x7f800000, 0x7fc00000, 0x7fffffff]
    for v in (0.5, 1.5, 2.5, 3.5, 62.5, 125.5, 126.5, 127, 127.5, 128, 128.5, 129, 255, 2**31):
        edge.append(int.from_bytes(struct.pack('<f', v), 'little'))
    values = sorted({(x + d) | s for x in edge for d in (-1, 0, 1) if 0 <= x+d <= 0x7fffffff
                     for s in (0, 1 << 31)})
    both = [(x, values[(i+29) % len(values)], 0xdeadbeef) for i, x in enumerate(values)]
    return both + list(islice(dp.input_rows(3, seed=373), 160-len(both)))


def encode(d, a, b, guard=7, *, sm=86):
    if sm != 86:
        raise ValueError('expected SM86')
    return (fixture.AMPERE_CTL | 0x243 | guard << 12 | d << 16 | a << 24 | b << 32 |
            RZ << 64 | 1 << 74 | 1 << 76)


def pixel(word, active=True):
    inst = fixture.ampere_inst
    d, a, b = (word >> bit & 255 for bit in (16, 24, 32))
    code = [dp.fragment.pixel_header()]
    seen = {RZ}
    for n, r in enumerate((a, b, d)):
        if r not in seen:
            code.append(inst(0xa02, rd=r, fields=((38, 16, 4*n), (54, 5, 3), (72, 4, 15))))
            seen.add(r)
    pred = word >> 12 & 15
    if pred != 7:
        code.append(dp.set_predicate(pred & 7, active != bool(pred & 8)))
    code += [word.to_bytes(16, 'little'), inst(0x202, rd=0, fields=((32, 8, d), (72, 4, 15))),
             inst(0x94d, fields=((87, 3, 7),))]
    return b''.join(code)


def sources(row, word):
    a, b = (word >> bit & 255 for bit in (24, 32))
    return (0 if a == RZ else row[0], 0 if b == RZ else row[b != a])


def expected(row, word, active=True):
    d, a, b = (word >> bit & 255 for bit in (16, 24, 32))
    x, y = sources(row, word)
    if d == RZ:
        return 0
    if not active:
        return x if d == a else y if d == b else row[2]
    return byte(x) << 8 | byte(y)


def cases():
    for d, a, b in ((7, 64, 7), (4, 65, 4), (29, 26, 19), (4, 4, 5), (5, 4, 5),
                    (4, 4, 4), (6, 4, RZ), (6, RZ, 4), (254, 253, 254), (RZ, 4, 5)):
        yield encode(d, a, b), True
    for active in (False, True):
        yield encode(5, 4, 42, 0), active
        yield encode(4, 4, 5, 9), active
        yield encode(5, 4, 5, 1), active


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class SignedBytePack(unittest.TestCase):
    def test_records(self):
        for sm in (53, 75, 80, 90):
            with self.assertRaises(ValueError):
                encode(7, 64, 7, sm=sm)
        for args, raw in (((7, 64, 7), 0x00000000000014ff0000000740077243),
                          ((4, 65, 4), 0x00000000000014ff0000000441047243)):
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | raw)
            asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
            for a, b, want in ((0xc0200000, 0x40600000, 0xfe04), (0x7f800000, 0xff800000, 0x7f80),
                               (0xff800001, 0xbf800000, 0x00ff), (0xc3010000, 0x7fc00000, 0x8000)):
                self.assertEqual(video.red_bits(asm, (a, b, 0)), want)

    def test_outputs(self):
        video.Video.batch(self, [(c, None) for c in cases() if c[0] >> 12 & 15 == 7], pixel, expected, inputs(),
                          'sm86', uint_output=True)

    def test_predicates(self):
        for word, active in cases():
            if word >> 12 & 15 == 7:
                continue
            asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word, active), 'sm86')
            guard = asm.split('OpBranchConditional ')[1].split()[0]
            if word >> 15 & 1:
                self.assertIn(guard + ' = OpLogicalNot %bool %' + str(not active).lower(), asm)
            else:
                self.assertEqual(guard, '%' + str(active).lower())

    def test_controls(self):
        word = encode(7, 64, 7)
        rejected = [word ^ 1 << bit for bit in (*range(40, 76), 77, *range(80, 105))]
        rejected.extend([fixture.AMPERE_CTL | 0x0000000000001404000000060f067243,
                         fixture.AMPERE_CTL | 0x0000000000001cff0000001207077243])
        video.Video.batch(self, [((w,), 'Ampere 243 at 0x20: F2IP') for w in rejected],
                          pixel, arch='sm86', uint_output=True)

    def test_unsigned(self):
        word = encode(21, RZ, 21) ^ 1 << 76
        self.assertEqual(word, fixture.AMPERE_CTL | 0x00000000000004ff00000015ff157243)
        for mode in range(4):
            asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word | mode << 78), 'sm86')
            self.assertIn('OpConvertFToU', asm)

    def test_unsigned_ntz_before_conversion(self):
        # Some implementations preserve NaNs through both floating-point min and max.
        # The unsigned cast must only receive a finite, in-range operand.
        for mode in (0, 1, 3):
            for d, a, b in ((21, RZ, 21), (7, 8, 7), (4, 4, 5)):
                with self.subTest(mode=mode, registers=(d, a, b)):
                    word = (encode(d, a, b) ^ 1 << 76) | mode << 78
                    asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
                    for x, y in ((0x7fc01234, 0xff800001), (0x7fc01234, 0x427e0000),
                                 (0x437f0000, 0xff800001),
                                 (0x3fc00000, 0x40200000), (0x437e8000, 0x437e8001),
                                 (0x7f7fffff, 0xff7fffff), (0x807fffff, 0x007fffff)):
                        def lane(bits):
                            value, = struct.unpack('<f', bits.to_bytes(4, 'little'))
                            if math.isnan(value):
                                return 0
                            return min(255, max(0, (round, math.floor, math.ceil, math.trunc)[mode](value)))

                        expected = (0 if a == RZ else lane(x) << 8) | lane(y)
                        self.assertEqual(video.red_bits(asm, (x, y, 0)), expected)
