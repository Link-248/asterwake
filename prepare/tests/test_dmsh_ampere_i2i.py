"""SM86 scalar signed saturation through a full-width fragment output."""
from itertools import islice
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
import test_dmsh_ampere_dsetp as dp
import test_dmsh_maxwell_video as video

fixture = dp.fixture
RZ = 255
LIMITS = {0: (0, 255), 2: (0, 65535), 3: (-32768, 32767)}

# SM86 control and instruction words before scheduling.
RECORDS = (
    ((2, 10, 10), (0x0000000000002000, 0x0000000a000a7238)),
    ((2, 7, 7), (0x0000000000002000, 0x0000000700077238)),
    ((2, 7, 6), (0x0000000000002000, 0x0000000600077238)),
    ((3, 10, 10), (0x0000000000003000, 0x0000000a000a7238)),
    ((0, 14, 14), (0x0000000000000000, 0x0000000e000e7238)),
    ((0, 6, 6, 0), (0x0000000000000000, 0x0000000600060238)),
)


def inputs():
    edges = (-2**31, -65536, -32768, -256, -128, 0, 127, 255, 32767, 65535, 2**31-1)
    rows = [((x+i) & 0xffffffff, 0xba5eba11, 0xdeadbeef) for x in edges for i in (-1, 0, 1)]
    return rows + list(islice(dp.input_rows(3, seed=378), 96-len(rows)))


def encode(mode, d, b, guard=7, *, sm=86):
    if sm != 86:
        raise ValueError('expected SM86')
    raw = fixture.ampere_inst(0x238, rd=d, ra=0, fields=((32, 8, b), (76, 2, mode)))
    return int.from_bytes(raw, 'little') ^ ((7 ^ guard) << 12)


def pixel(word, active=True):
    inst = fixture.ampere_inst
    d, b = (word >> bit & 255 for bit in (16, 32))
    code = [dp.fragment.pixel_header()]
    seen = {RZ}
    for n, r in ((0, b), (2, d)):
        if r not in seen:
            code.append(inst(0xa02, rd=r, fields=((38, 16, 4*n), (54, 5, 3), (72, 4, 15))))
            seen.add(r)
    pred = word >> 12 & 15
    if pred != 7:
        code.append(dp.set_predicate(pred & 7, active != bool(pred & 8)))
    code += [word.to_bytes(16, 'little'), inst(0x202, rd=0, fields=((32, 8, d), (72, 4, 15))),
             inst(0x94d, fields=((87, 3, 7),))]
    return b''.join(code)


def convert(x, mode):
    signed = int.from_bytes(x.to_bytes(4, 'little'), 'little', signed=True)
    lo, hi = LIMITS[mode]
    return min(hi, max(lo, signed)) & 0xffffffff


def expected(row, word, active=True):
    d, b = (word >> bit & 255 for bit in (16, 32))
    if d == RZ:
        return 0
    if not active:
        return row[0] if d == b else row[2]
    return convert(0 if b == RZ else row[0], word >> 76 & 3)


def cases():
    for mode in LIMITS:
        for d, b in ((10, 10), (7, 6), (254, 253), (6, RZ), (RZ, 5), (7, 7)):
            yield encode(mode, d, b), True
        for active in (False, True):
            yield encode(mode, 6, 6, 0), active
            yield encode(mode, 7, 6, 9), active


@unittest.skipUnless(fixture.XLATE and fixture.VAL and fixture.DIS, 'requires shader tools')
class ScalarSat(unittest.TestCase):
    def test_records(self):
        for sm in (53, 75, 80, 90):
            with self.assertRaises(ValueError):
                encode(2, 10, 10, sm=sm)
        for args, (hi, lo) in RECORDS:
            word = encode(*args)
            self.assertEqual(word, fixture.AMPERE_CTL | (hi << 64) | lo)
            asm = fixture.IndexedFragmentInterpolation.translate(self, pixel(word), 'sm86')
            for x in (0xffffffff, 0x80000000, 0x10000, 0x80):
                self.assertEqual(video.red_bits(asm, (x, 0, 0)), convert(x, args[0]))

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
        word = encode(0, 14, 14)
        rejected = [word ^ 1 << bit for bit in (*range(24, 32), *range(40, 76), *range(78, 105))]
        video.Video.batch(self, [((w,), 'Ampere 238 at 0x10: I2I') for w in rejected],
                          pixel, arch='sm86', uint_output=True)
