"""A virtual buffer has a GPU address even though Android cannot alias its pages for CPU reads."""
import unittest

from prepare.tests.vka_replay import REPO, run_replay


class SparseBuffers(unittest.TestCase):
    def test_remaps_and_cached_addresses(self):
        for case in ("protect", "walk", "table", "lookup", "windows"):
            with self.subTest(case=case):
                run_replay("ranges", case)

    def test_storage_views(self):
        lines = run_replay("geometry", "origin", capture=True).splitlines()
        self.assertEqual(len(lines), 1)
        self.assertIn("source sbuf_ubo reg 2 off 32 rw 1", lines[0])
        self.assertIn("0x8200", lines[0])
        self.assertIn("pool 0x8000+0x2000 deferred, tracked shader code", lines[0])

    def test_geometry_gaps_and_lifetime(self):
        for case in ("gaps", "lifetime"):
            with self.subTest(case=case):
                run_replay("geometry", case)

    def test_map_before_and_after_initialization(self):
        for args in ((), ("texture",)):
            with self.subTest(args=args):
                run_replay("mapping", *args, sources=(REPO / "runtime/gpu/nvn_tex.c",))

    def test_virtual_gpu_ranges(self):
        run_replay("buffers")
