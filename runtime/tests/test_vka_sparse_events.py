"""Replay the event records on the host with an inaccessible Android-style reservation."""
import unittest

from prepare.tests.vka_replay import HERE, run_replay


class SparseEvents(unittest.TestCase):
    def test_replay(self):
        for replay in ("events", "events_geom"):
            for case in ("signal", "report", "add", "order", "virtual", "physical_wait", "physical_signal",
                         "queued", "later", "remap", "backlog", "missing_signal", "missing_wait", "last", "ordinary", "unplaced", "off"):
                with self.subTest(replay=replay, case=case):
                    log = run_replay(replay, case, sources=(HERE / "event_worker.c",), capture=True)
                    self.assertEqual(log.count("[RED] "), int(case.startswith("missing_")), log)
