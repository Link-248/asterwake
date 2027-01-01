"""A concurrent import publishes progress only after the workers finish."""
import errno
import tempfile
import unittest

from prepare.tests.vka_replay import HERE, run_replay, shader_sources


class ComputeImport(unittest.TestCase):
    def test_parallel_import_drains_before_checkpoint(self):
        cases = [(0, 0, mode) for mode in range(5)]
        cases += [(101, 0, 0), (104, 0, 0), (105, 0, 0), (0, 1, 0), (0, errno.ENOSPC, 0), (0, errno.ENOSPC, 4)]
        for args in cases:
            with self.subTest(args=args), tempfile.TemporaryDirectory() as folder:
                run_replay("import", "progress", *map(str, args), cwd=folder,
                           sources=(HERE / "import_driver.c", *shader_sources))


class ComputeWait(unittest.TestCase):
    def test_waits_then_skips(self):
        run_replay("compute_wait", "waits")

    def test_slow_and_stalled_workers(self):
        run_replay("compute_wait", "timing")

    def test_refused_integer_pipeline_keeps_its_type(self):
        run_replay("compute_wait", "refused")
