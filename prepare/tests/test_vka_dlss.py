"""Replay NVN DLSS evaluations and verify backend selection and history."""
import unittest

if __package__:
    from .vka_replay import HERE, run_replay
else:
    from vka_replay import HERE, run_replay


class DlssReplay(unittest.TestCase):
    def test_contiguous_history(self):
        run_replay("dlss")

    def test_output_rounding_and_flags(self):
        run_replay("markers", "dlss")

    def test_resize_transaction(self):
        run_replay("reconstruct", sources=(HERE / "fsr_history.c",))

    def test_history_follows_the_current_frame(self):
        for backend in ("fsr", "gsr"):
            with self.subTest(backend=backend):
                run_replay("reconstruct", backend, sources=(HERE / "fsr_history.c",))
