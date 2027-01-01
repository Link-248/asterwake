"""The boot hold, import checkpoints and deletion of obsolete pipeline guesses."""
from pathlib import Path
import tempfile
import unittest

from prepare.tests.vka_replay import run_replay, shader_sources


class Hold(unittest.TestCase):
    def test_prepare_limits_and_partial_parts(self):
        run_replay('hold_limits')

    def test_import_logged_yields_without_closing_the_record(self):
        run_replay('hold_logged')

    def test_hold_compute_asks_the_saved_cache(self):
        with tempfile.TemporaryDirectory() as td:
            run_replay('hold_saved', cwd=td)

    def test_hold(self):
        with tempfile.TemporaryDirectory() as td:
            for mode in ('50', '900', 'forced', 'list', 'all', 'filtered', 'fail', 'mergefail',
                         'savefail', 'stop_save', 'stop', 'floor', 'resume', 'reuse', 'lowmem',
                         'interrupted', 'upgrade', 'limit'):
                with self.subTest(mode=mode):
                    args = [] if mode in ('50', '900', 'forced') else [mode + '.progress']
                    run_replay('hold', mode, *args, cwd=td, sources=shader_sources)

    def test_old_guesses_are_deleted(self):
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            own, other = 'vk_pipelines_turnip.bin', 'vk_pipelines_qcom.bin'
            gone = [c + e for c in (own, other) for e in ('.pstore', '.progs', '.pred.busy', '.pred.unfinished')]
            kept = [c + e for c in (own, other) for e in ('', '.keys', '.parts', '.parts.idx', '.heavy', '.busy', '.unfinished')] + ['save.progs']
            for n in gone + kept:
                (d / n).write_bytes(b'x' * 10)
            run_replay('hold_limits', d / own, cwd=td)
            self.assertEqual(sorted(p.name for p in d.iterdir()), sorted(kept))
