"""Address relocation, partial frame rejection and texture readback."""
import tempfile
import unittest

from prepare.tests.vka_replay import REPO, run_replay


def capture(*args):
    with tempfile.TemporaryDirectory() as tmp:
        run_replay("capture", *args, cwd=tmp, sources=(REPO / "runtime/gpu/nvn_capture.c",))


class Capture(unittest.TestCase):
    def test_region_bounds_and_incomplete_frames(self):
        capture()

    def test_replay_leaves_zero_pages_untouched(self):
        capture("pages")

    def test_contents_of_textures_outside_the_captured_pools_are_read_back(self):
        capture("textures")
