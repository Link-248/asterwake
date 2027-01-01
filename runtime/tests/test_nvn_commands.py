"""NVN command records, markers and pool placement."""
import unittest

from prepare.tests.vka_replay import REPO, run_replay


class Commands(unittest.TestCase):
    def test_game_labels(self):
        run_replay("markers")

    def test_storage_classes(self):
        run_replay("pools")

    def test_shader_pools(self):
        for named, live in ((1, 202), (1, 2), (3, 3), (4, 7), (4, 8)):
            with self.subTest(named=named, live=live):
                run_replay("pools", str(live), str(named))

    def test_recording(self):
        gpu = REPO / "runtime/gpu"
        for case in ("linear", "mirror", "control", "clear", "handles"):
            with self.subTest(case=case):
                run_replay("commands", case, sources=(gpu / "nvn_tex.c", gpu / "nvn_deswizzle.c"))

    def test_dispatch_preserves_slot_wrappers(self):
        run_replay("lookup")
        run_replay("lookup", "count")
