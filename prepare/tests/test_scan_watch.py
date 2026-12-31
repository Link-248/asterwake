"""scan_watch.py: a search that stands still names the file it is reading; one that moves on says nothing."""
import contextlib
import io
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO)]; import prepare  # noqa: F401 (its folders)
with patch.dict(os.environ, DM_GAME='0400486024DEC000'):
    import prepare_split
import scan_files, scan_watch


class Watch(unittest.TestCase):
    def looks(self, *hands):
        said, seen = io.StringIO(), {}
        with contextlib.redirect_stdout(said):
            for hand in hands: seen = scan_watch.look(hand, seen)
        return said.getvalue().splitlines()

    def test_only_what_stays_is_named_and_ever_more_rarely(self):
        stays, moves = [('/none/a.pak', 'a.pak')], [[('/none/b', str(i))] for i in range(9)]
        said = self.looks(*([stays, m] for m in moves))
        self.assertEqual(said, [f'split: reading for over {n} min: a.pak' for n in (1, 2, 4, 8)])

    def test_a_batch_names_its_largest_files(self):
        with tempfile.TemporaryDirectory() as d:
            jobs = [(str(Path(d) / n), 'Model/' + n) for n in 'abcd']
            for i, (path, _) in enumerate(jobs):
                with open(path, 'wb') as f: f.truncate(i << 20)
            self.assertEqual(scan_watch.text(jobs), 'one of 4 files: 3 MiB Model/d, 2 MiB Model/c, 1 MiB Model/b, ...')

    def test_the_file_in_hand_is_named_while_the_search_waits_for_it(self):
        scan, said = prepare_split.PrepareScan(None, 1, None), io.StringIO()
        def slow(job, raw):
            if job[1] == 'slow.arc':
                limit = time.monotonic() + 10
                while 'slow.arc' not in said.getvalue() and time.monotonic() < limit: time.sleep(0.01)
            return job[1], {}, set(), {}
        threads = threading.active_count()
        with patch.object(scan_watch, 'EVERY', 0.05), patch.object(scan_files, 'scan_file', slow), contextlib.redirect_stdout(said), scan_watch.watching(scan.in_hand):
            scan.batch([('/none/' + n, n) for n in ('quick.arc', 'slow.arc', 'last.arc')])
        self.assertIn('slow.arc', said.getvalue())
        self.assertNotIn('last.arc', said.getvalue())
        self.assertEqual((scan.in_hand(), threading.active_count()), ([], threads))


if __name__ == '__main__':
    unittest.main()
