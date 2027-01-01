"""Programs can bind just one of their stages. Exercise the native pair cache and request writer."""
from pathlib import Path
import tempfile
import unittest

from prepare.tests.vka_replay import VKA, run_replay


class LayerBind(unittest.TestCase):
    def test_ready_stage_of_incomplete_program(self):
        run_replay("state", "programs", sources=(VKA / "vka_bind.c",))

    def test_missing_vertex_program(self):
        lines = run_replay("state", "vertex", sources=(VKA / "vka_bind.c",), capture=True).splitlines()
        self.assertEqual(len(lines), 4)
        self.assertIn('vertex program 0', lines[0])
        self.assertIn('vertex program 22, 2 slots, keys 0x1, fragment program 33', lines[1])
        self.assertIn('keys 0x3, fragment program 22', lines[2])

    def test_invalid_stage_is_not_a_short_bind(self):
        run_replay("state", "invalid", sources=(VKA / "vka_bind.c",))

    def test_replace_and_retry(self):
        for case in ("rename", "allocation", "publish", "reject", "invalid", "race", "backoff"):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as tmp:
                run_replay("refresh", case, cwd=tmp, sources=(VKA / "vka_shlib.c",))

    def test_bound_stages(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_replay("layer", "off", cwd=tmp, sources=(VKA / "vka_shlib.c",))
            run_replay("layer", cwd=tmp, sources=(VKA / "vka_shlib.c",))
            req = Path(tmp) / "layer/req"
            self.assertEqual(sorted(p.stem for p in req.glob("*.ctl")), [f"{i:016x}" for i in range(1, 10)])
            for f in req.glob("*.ctl"):
                k = int(f.stem, 16)
                self.assertEqual(f.read_bytes(), bytes([k]))
                self.assertEqual(f.with_suffix(".code").read_bytes(), bytes([k + 16]))
            self.assertEqual((req / "pairs.tsv").read_text().splitlines(), [
                f"{v:016x}\t{p:016x}" + ("\tlink" if repair else "")
                for v, p, repair in ((1, 2, 0), (3, 2, 0), (4, 5, 1), (6, 7, 0), (1, 2, 1), (9, 8, 1), (6, 7, 1))])
