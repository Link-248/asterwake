"""Replay NVN DLSS evaluations and verify backend selection and history."""
import unittest

if __package__:
    from .vka_replay import run_replay
else:
    from vka_replay import run_replay


class DlssReplay(unittest.TestCase):
    def test_contiguous_history(self):
        run_replay("dlss")
