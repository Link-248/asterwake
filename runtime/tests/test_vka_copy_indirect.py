"""Indirect argument caches and layered texture transfers."""
import unittest

from prepare.tests.vka_replay import VKA, run_replay


class ReplaySwitches(unittest.TestCase):
    def test_indirect_cache_after_writer_barrier(self):
        run_replay("indirect", "writer", sources=(VKA / "vka_drawmesh.c",))

    def test_indirect_writer_keeps_pass_until_barrier(self):
        run_replay("indirect", "keep", sources=(VKA / "vka_drawmesh.c",))

    def test_indirect_cache_rollover(self):
        run_replay("indirect", "rollover", sources=(VKA / "vka_drawmesh.c",))

    def test_copy_slice_ranges_and_depth_offsets(self):
        run_replay("transfer", "ranges")

    def test_layered_conversion_and_scratch_extents(self):
        run_replay("transfer", "conversion")
