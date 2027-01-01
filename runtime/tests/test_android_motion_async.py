"""Motion history, deadlines and worker ownership during presentation."""
import unittest

from prepare.tests.vka_replay import run_replay


class MotionTest(unittest.TestCase):
    def test_present_deadline_and_source_release(self):
        run_replay("present", "motion")

    def test_worker_history_and_budget(self):
        run_replay("motion", "worker")

    def test_busy_pacing_and_stop(self):
        run_replay("motion", "busy")

    def test_shared_layout(self):
        run_replay("motion", "layout")
