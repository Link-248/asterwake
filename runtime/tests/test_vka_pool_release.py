"""Restore detached pages synchronously or race the worker against a committed unmap."""
import unittest

from prepare.tests.vka_replay import run_replay


class PoolRelease(unittest.TestCase):
    def test_returned_pages(self):
        run_replay("give")

    def test_only_drop_untracked_pages_on_committed_release(self):
        run_replay("give", "worker")
