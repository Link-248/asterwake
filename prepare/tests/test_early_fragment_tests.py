"""Early fragment tests come from control +0x718 of a pixel shader, unless its SPH writes depth (shader_job.py early_fragment_tests)."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from shader_job import early_fragment_tests as early   # noqa: E402


def control(flag, size=0x880):
    c = bytearray(size); c[:4] = bytes.fromhex('34127698')
    if size > 0x718: c[0x718] = flag
    return bytes(c)


def sph(word19=0):
    return struct.pack('<20I', *([0] * 19 + [word19])) + bytes(0x40)   # the SPH, then instructions


class EarlyFragmentTests(unittest.TestCase):
    def test_flag_set(self):
        self.assertTrue(early(control(1), sph()))

    def test_flag_clear(self):
        self.assertFalse(early(control(0), sph()))

    def test_short_control_section(self):   # 0x850 (SDK 10's 3D World) still holds +0x718
        self.assertTrue(early(control(1, 0x850), sph()))
        self.assertFalse(early(control(1, 0x700), sph()))

    def test_depth_writer_left_late(self):   # SPH word 19 bit 1: OmapDepth
        self.assertFalse(early(control(1), sph(2)))
        self.assertTrue(early(control(1), sph(1)))   # bit 0, the sample mask output, does not matter

    def test_no_sph(self):
        self.assertFalse(early(control(1), bytes(0x20)))


if __name__ == '__main__':
    unittest.main()
