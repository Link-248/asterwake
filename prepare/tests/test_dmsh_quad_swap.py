"""A pixel's read of a neighbour in its own 2x2 quad is a quad operation on Vulkan, which keeps the helper pixels alive."""
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import unittest

from test_dmsh_indexed_interp import DIS, PT, RZ, VAL, XLATE, ampere_inst, maxwell_ipa, maxwell_pack

IDX, UP, DOWN, BFLY = range(4)
QUAD, WARP = 0x1c03, 0x001f


def maxwell(lane, mask, mode, add=None):
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    header[0x18] = 0xaa
    struct.pack_into('<I', header, 18 * 4, 1)
    shfl = 0xef10000000000000 | PT << 48 | mask << 34 | mode << 30 | 3 << 28 | lane << 20 | PT << 16
    if add is None:
        return bytes(header) + maxwell_pack([maxwell_ipa(0, 0x80), shfl, 0xe30000000007000f])
    fswzadd = 0x50f8000000000000 | add << 28 | 1 << 20 | PT << 16   # the neighbour's value, then the pixel's own
    return bytes(header) + maxwell_pack([maxwell_ipa(1, 0x80), shfl | 1 << 8, fswzadd, 0xe30000000007000f])


def ampere(lane, mask, mode, add=None):
    header = bytearray(0x80)
    struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
    header[0x18] = 0xaa
    struct.pack_into('<I', header, 18 * 4, 1)
    op, at = (0x589, (32, 8, RZ)) if lane == RZ else (0xf89, (53, 5, lane))   # lane 0 is often written as the zero register
    own = 0 if add is None else 1
    return bytes(header) + b''.join([
        ampere_inst(0x326, fields=((64, 8, 0x80 >> 2),), rd=own),
        ampere_inst(op, rd=0, ra=own, fields=((40, 13, mask), at, (58, 2, mode), (81, 3, PT))),
        *([] if add is None else [ampere_inst(0x822, rd=0, ra=0, fields=((64, 8, own), (32, 8, add)))]),
        ampere_inst(0x94d, fields=((87, 3, PT),))])


@unittest.skipUnless(XLATE and DIS and VAL, 'requires DMSH_TEST_XLATE and SPIRV-Tools')
class QuadSwap(unittest.TestCase):
    def translate(self, make, *shuffle, subgroup=128):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            (work / 'ps.bin').write_bytes(make(*shuffle))
            job = dict(key='ps', stage='ps', code=str(work / 'ps.bin'), tex={}, img={}, attr={}, fout={}, debug=False,
                       ssbo_align=64, subgroup_size=subgroup, **({'arch': 'sm86'} if make is ampere else {}))
            (work / 'jobs.json').write_text(json.dumps([job]))
            r = subprocess.run([XLATE, str(work / 'jobs.json'), directory], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            v = subprocess.run([VAL, '--target-env', 'vulkan1.1', str(work / 'ps.spv')], capture_output=True, text=True)
            self.assertEqual(v.returncode, 0, v.stdout + v.stderr)
            return subprocess.check_output([DIS, str(work / 'ps.spv')], text=True)

    def swaps(self, text):
        return [int(d) for d in re.findall(r'OpGroupNonUniformQuadSwap %float %uint_3 %\S+ %uint_(\d)', text)]

    def test_neighbours_in_the_quad(self):
        for make in (maxwell, ampere):
            for lane in (1, 2, 3):   # horizontal, vertical, diagonal
                for mask in (QUAD, 0x1c1f):
                    with self.subTest(shader=make.__name__, lane=lane, mask=hex(mask)):
                        text = self.translate(make, lane, mask, BFLY)
                        self.assertEqual(self.swaps(text), [lane - 1])
                        self.assertNotIn('OpGroupNonUniformShuffle ', text)

    def test_other_reads_stay_shuffles(self):
        for make in (maxwell, ampere):
            for shuffle in ((4, QUAD, BFLY), (1, WARP, BFLY), (1, 0x1c01, BFLY), (4, QUAD, IDX), (1, WARP, IDX), (1, QUAD, UP), (1, QUAD, DOWN)):
                with self.subTest(shader=make.__name__, shuffle=shuffle):
                    text = self.translate(make, *shuffle)
                    self.assertEqual(self.swaps(text), [])
                    self.assertIn('OpGroupNonUniformShuffle ', text)
            for mode in (BFLY, IDX):
                self.assertNotIn('GroupNonUniformQuad', self.translate(make, 1, QUAD, mode, subgroup=32))

    def test_named_pixel_of_the_quad(self):
        for make, lanes in ((maxwell, (0, 1, 2, 3)), (ampere, (0, 1, 2, 3, RZ))):
            for lane in lanes:
                with self.subTest(shader=make.__name__, lane=lane):
                    text = self.translate(make, lane, QUAD, IDX)
                    self.assertRegex(text, rf'OpGroupNonUniformQuadBroadcast %float %uint_3 %\S+ %uint_{0 if lane == RZ else lane}\n')
                    self.assertNotIn('OpGroupNonUniformShuffle ', text)

    def test_sum_of_each_pixel(self):
        """0 a + b, 1 a - b, 2 b - a, 3 b: Maxwell has the first pixel's two bits lowest, Ampere highest."""
        def factors(text):
            tables = [[float(c.replace('n', '-')) for c in re.findall(r'%float_(\S+)', line)]
                      for line in re.findall(r'OpConstantComposite %v4float (.+)', text)]
            mask = int(re.search(r'OpShiftRightLogical %uint %uint_(\d+) ', text)[1])
            return [tuple(t[mask >> 2 * pixel & 3] for t in tables) for pixel in range(4)]

        total, a_less_b, b_less_a, only_b = (1, 1), (1, -1), (-1, 1), (0, 1)
        self.assertEqual(factors(self.translate(maxwell, 0, QUAD, IDX, 0x27)), [only_b, a_less_b, b_less_a, total])
        self.assertEqual(factors(self.translate(ampere, 0, QUAD, IDX, 0x27)), [total, b_less_a, a_less_b, only_b])
        self.assertEqual(factors(self.translate(ampere, RZ, QUAD, IDX, 0xeb)), [only_b, b_less_a, b_less_a, only_b])

    def test_difference_with_the_neighbour_is_a_fine_derivative(self):
        for make, across, down in ((maxwell, 0x99, 0xa5), (ampere, 0x66, 0x5a)):
            for lane, mask, name in ((1, across, 'OpDPdxFine '), (2, down, 'OpDPdyFine ')):
                with self.subTest(shader=make.__name__, name=name):
                    text = self.translate(make, lane, QUAD, BFLY, mask)
                    self.assertIn(name, text)
                    self.assertNotIn('OpGroupNonUniform', text)


if __name__ == '__main__':
    unittest.main()
