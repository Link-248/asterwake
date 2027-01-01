"""Run the production encoder ring and its publish, sleep and wake handshake."""
import unittest

from prepare.tests.vka_replay import run_replay


class EncoderWait(unittest.TestCase):
    def test_ring_sleep_flush_and_wrap(self):
        run_replay("encoder")
