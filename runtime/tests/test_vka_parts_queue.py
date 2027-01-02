"""Shader parts, optimizer order and crash records across process exits."""
from pathlib import Path
import tempfile
import unittest

from prepare.tests.vka_replay import VKA, run_replay


class PartsQueue(unittest.TestCase):
    def test_lost_group_then_one_compile(self):
        with tempfile.TemporaryDirectory() as d:
            for i in range(3):
                run_replay("pso_crash", str(i), cwd=d)
            self.assertFalse(Path(d, 'cache.busy').exists())

    def test_slot_reused_during_map_count(self):
        with tempfile.TemporaryDirectory() as d:
            run_replay("pso_crash", cwd=d)

    def test_each_pair_once_and_named_by_the_record(self):
        for n, workers, stop in ((1, 1, -1), (3, 8, -1), (2000, 1, -1), (2000, 7, -1), (2000, 8, 700)):
            with self.subTest(n=n, workers=workers, stop=stop):
                run_replay("parts", str(n), str(workers), str(stop), sources=(VKA / "vka_shader.c",), tsan=True)

    def test_library_read_once_on_all_workers(self):
        for n, workers in ((0, 7), (1, 7), (20000, 0), (20000, 1), (20000, 7)):
            with self.subTest(n=n, workers=workers), tempfile.TemporaryDirectory() as d:
                run_replay("load", str(n), str(workers), cwd=d, tsan=True)

    def test_store_progress_space_and_optimizer_order(self):
        with tempfile.TemporaryDirectory() as d:
            run_replay("parts", cwd=d, sources=(VKA / "vka_shader.c",))

    def test_link_keeps_stored_part_during_another_probe(self):
        for case in ("pixel", "vertex", "hit", "mismatch", "unstored"):
            with self.subTest(case=case):
                run_replay("part_link", case)

    def test_loaded_library_budgets(self):
        for args in ((), ("explicit",), ("compile",)):
            with self.subTest(args=args):
                run_replay("live", *args)
