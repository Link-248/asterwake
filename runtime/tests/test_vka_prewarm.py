"""Preparation progress, starter lists and background pipeline optimization."""
import tempfile
import unittest

from prepare.tests.vka_replay import run_replay


class Prewarm(unittest.TestCase):
    def test_checked_usable_memory_and_completion(self):
        run_replay("progress")

    def test_real_load_observe_save(self):
        for mode in range(8):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as folder:
                run_replay("starters", str(mode), cwd=folder)

    def test_waits_for_a_burst_and_no_longer(self):
        run_replay("opt", "calm")

    def test_memory_before_and_after_the_gate(self):
        run_replay("opt")
