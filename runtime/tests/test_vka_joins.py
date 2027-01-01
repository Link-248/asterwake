"""Place virtual and ordinary pools, then join overlapping requests at queue idle."""
import tempfile
import unittest

from prepare.tests.vka_replay import run_replay


class JoinQueue(unittest.TestCase):
    def test_adjacent_buffers(self):
        for case in ("adjacent", "cap"):
            with self.subTest(case=case):
                run_replay("joins", case)

    def test_exported_tail(self):
        for case in ("tails", "small"):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as tmp:
                run_replay("joins", case, cwd=tmp)

    def test_virtual_backing_and_background_placement(self):
        run_replay("joins", "virtual")
