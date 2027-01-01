"""A busy pipeline may be skipped only for targets the game redraws."""
import unittest

from prepare.tests.vka_replay import run_replay


class KeptPipeline(unittest.TestCase):
    def test_same_pipeline_across_targets(self):
        self.run_modes(('normal', 'static', 'blend', 'opaque', 'ready', 'publish', 'refused',
                        'worker-failure', 'worker-hit', 'feedback', 'synchronous'))

    def test_queue_order(self):
        self.run_modes(('tail', 'middle', 'head', 'aged', 'blend', 'fifo', 'prewarm', 'redraw', 'inflight'), queued=True)

    def run_modes(self, modes, queued=False):
        for mode in modes:
            with self.subTest(mode=mode):
                run_replay("kept", mode, *(("queue",) if queued else ()))
