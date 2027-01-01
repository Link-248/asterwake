"""Patch and sample state from NVN recording through graphics pipeline libraries."""
import unittest

from prepare.tests.vka_replay import HERE, VKA, run_replay


def pipeline(*args):
    run_replay("tess", *args, sources=(HERE / "tess_state.c", HERE / "tess_lib.c", VKA / "vka_bind.c",
                                      VKA / "vka_fixed.c", VKA.parent / "gpu/nvn_capture.c"))


class PatchPipelines(unittest.TestCase):
    def test_patch_state(self):
        pipeline()

    def test_which_parts_have_their_own_layout(self):
        pipeline("layouts")
