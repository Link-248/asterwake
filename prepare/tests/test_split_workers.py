"""prepare_split.py's file workers (the phone's shader search): what several interpreters find is what one finds, in the same order."""
import contextlib
import importlib.util
import io
import itertools
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import tracemalloc
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
with patch.dict(os.environ, DM_GAME='0400486024DEC000'):
    import prepare_split
from split_samples import bnsh, ps, vs
import decomp, scan_cache, scan_errors, scan_files, scan_pool, split_config, split_decoder


class FileProgress(unittest.TestCase):
    def test_retry_counts_each_file_inside_the_remaining_batches(self):
        # Automatic retry after a process exit uses a single interpreter with complete batches from the earlier attempt.
        files = [('path', str(i)) for i in range(355)]
        expected = [(rel, {}, set(), {}) for _, rel in files]
        cache = scan_cache.ScanCache(None)
        cache.have = {10 + i: r for i, r in enumerate(expected) if not 16 <= i < 48}
        scan = prepare_split.PrepareScan(None, 1, None)
        said, seen = io.StringIO(), []
        def read(job, raw):
            seen.append(int(job[1]))
            return expected[seen[-1]]
        serial = scan_pool.InProcess(lambda: None, ())
        with patch.object(split_config, 'PREPARE_SCAN', scan), contextlib.redirect_stdout(said), patch.object(scan_files, 'scan_file', read):
            with patch.object(scan_pool, 'time', monotonic=lambda: len(seen)):
                results = scan_pool.pooled(serial, files, 365, start=10, chunk=16, cache=cache, after_archives=True)
        self.assertEqual(results, expected)
        self.assertEqual(seen, list(range(16, 48)))
        self.assertEqual(said.getvalue().splitlines(), [f'progress {i} 355 archive-files' for i in range(323, 356)])


@unittest.skipUnless(hasattr(prepare_split.concurrent.futures, 'InterpreterPoolExecutor'), 'needs interpreters (Python 3.14)')
class Workers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        root = cls.rom = Path(tmp.name) / 'romfs'
        root.mkdir()
        cls.samples = []
        for i in range(prepare_split.MIN_FILES + 5):
            data = bnsh(vs(i), ps(i))
            if i % 2: data = decomp.zstd_mod().compress(data)
            name = f'{i:03}.bnsh' + '.zs' * (i % 2)
            (root / name).write_bytes(data)
            cls.samples.append((str(root / name), name))
        (root / 'zz.bin').write_bytes(bytes(4 << 20))   # over DM_SPLIT_LARGE below: the main interpreter reads it
        cls.samples.append((str(root / 'zz.bin'), 'zz.bin'))

    def setUp(self):
        # The common RomFS stays read-only. Damaged inputs and caches belong to one scan.
        self.work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.cache = self.work / 'cache'
        self.files = self.samples.copy()
        root = self.rom
        env = patch.dict(os.environ, DM_GAME='0400486024DEC000', DM_SPLIT_LARGE=str(2 << 20))
        argv = patch.object(sys, 'argv', ['shader_split.py', str(root), 'main'])
        for p in (env, argv): p.start(); self.addCleanup(p.stop)

    def scan(self, width, files=None):
        files = files or self.files
        scan = prepare_split.PrepareScan(None, width, self.cache)
        said = io.StringIO()
        with patch.object(split_config, 'PREPARE_SCAN', scan), contextlib.redirect_stdout(said):
            serial = scan_pool.InProcess(split_config._pool_init, (None, {}, {}))
            workers = scan.file_workers(files, None, {})
            self.assertEqual(workers is not None, width > 1)
            with workers or serial as ex:
                results = scan_pool.pooled(ex, files, len(files), chunk=16)
        return results, scan, said.getvalue()

    def test_same_results_in_the_same_order(self):
        one, _, _ = self.scan(1)
        many, scan, said = self.scan(3)
        self.assertEqual(many, one)
        self.assertTrue(all(r[1] for r in many[:-1]))
        self.assertIn(f'progress: {len(self.files)}/{len(self.files)}', said)
        self.assertGreater(scan.decoded, 0)
        again, scan, _ = self.scan(3)
        self.assertEqual((again, scan.hits), (one, scan.decoded))   # every decoded package from the cache the workers share
        self.assertFalse(list(self.cache.glob('*.tmp')))

    def test_files_finished_in_a_partial_batch_count_before_the_large_files(self):
        for fast in (False, True):
            with self.subTest(fast=fast): self.check_file_progress(fast)

    def test_large_files_go_to_as_many_workers_as_there_is_memory_for(self):
        data = Path(self.files[0][0]).read_bytes()
        for i in (3, 9, 20):
            path = self.work / f'{i}.big'
            path.write_bytes(data + bytes((2 << 20) + i))
            self.files[i] = str(path), path.name
        self.files.pop()
        expected, _, _ = self.scan(1)
        gib, starts, batch = 1 << 30, [], prepare_split.PrepareScan.batch
        class Pool(prepare_split.concurrent.futures.InterpreterPoolExecutor):
            def __init__(self, n, **k): starts.append(n); super().__init__(n, **k)
            def submit(self, f, jobs, ahead): asked.append(ahead); return super().submit(f, jobs, ahead)
        # Memory unknown (a PC), plenty, none for two large files, and short from the start.
        for free, pools, here in ((None, [2, 2], 0), (12 * gib, [2, 2], 0), (4 * gib, [2], 3), (gib, [2], 3)):
            starts.clear(); asked, left = [], []
            with self.subTest(free=free), patch.dict(os.environ, DM_SPLIT_LARGE=str(8 << 20)), patch.object(split_config, 'WORKER_FILE', 2 << 20), \
                 patch.object(prepare_split, 'free_memory', lambda free=free: free), patch.object(prepare_split.concurrent.futures, 'InterpreterPoolExecutor', Pool), \
                 patch.object(prepare_split.PrepareScan, 'batch', lambda scan, jobs, *a, left=left: left.extend(jobs) or batch(scan, jobs, *a)):
                many, _, _ = self.scan(2)
                self.assertTrue(many == expected)   # whatever the memory
                self.assertEqual((starts, len(left)), (pools, here))
                self.assertEqual(set(asked), {free != gib})

    def test_worker_handoff_saves_the_first_large_file_before_the_second(self):
        files = list(self.files)
        files[2] = files[4] = files.pop()
        expected, _, _ = self.scan(1, files)
        scan = prepare_split.PrepareScan(None, 2, None)
        batch, folder = scan.batch, str(self.cache / 'resume')
        saved = []
        def here(jobs):
            saved.append(scan_cache.ScanCache(folder, 'same'))
            return batch(jobs)
        # No timed write during the workers. Each large file then takes one save interval.
        with patch.object(split_config, 'PREPARE_SCAN', scan), contextlib.redirect_stdout(io.StringIO()), \
             patch.object(scan_pool, 'time', monotonic=lambda: len(saved) * scan_cache.ScanCache.EVERY) as clock, patch.object(scan_cache, 'time', clock):
            with scan.file_workers(files, None, {}) as ex, patch.object(scan, 'batch', here):
                got = scan_pool.pooled(ex, files, len(files), chunk=16, cache=scan_cache.ScanCache(folder, 'same'))
            self.assertEqual(got, expected)
            self.assertEqual([set(range(len(files))) - c.have.keys() for c in saved], [{2, 4}, {4}])
            self.assertEqual([c.seq for c in saved], [1, 2])
            with patch.object(scan_files, 'scan_file', wraps=scan_files.scan_file) as read:
                again = scan_pool.pooled(scan_pool.InProcess(lambda: None, ()), files, len(files), chunk=16, cache=saved[1])
            read.assert_called_once_with(files[4], None)
            self.assertEqual(again, expected)

    def check_file_progress(self, fast):
        # Two batches each need the main interpreter. The other 29 files in them are already done.
        large = {16, 17, 32}
        files = [(self.files[-1 if i in large else 0][0], str(i)) for i in range(355)]
        scan = prepare_split.PrepareScan(None, 2, None)
        said, before, batch = io.StringIO(), [], scan.batch
        def counts():
            return [int(line.split()[1]) for line in said.getvalue().splitlines() if line.endswith(' 355 archive-files')]
        def here(jobs):
            before.append((int(jobs[0][1]), counts()[-1]))
            return batch(jobs)
        with patch.object(split_config, 'PREPARE_SCAN', scan), contextlib.redirect_stdout(said), scan.file_workers(files, None, {}) as ex:
            # Fast workers finish within a single display interval, then each large file takes a second.
            tick = (lambda: len(before)) if fast else itertools.count().__next__
            with patch.object(scan_pool, 'time', monotonic=tick), patch.object(scan, 'batch', here):
                results = scan_pool.pooled(ex, files, 365, start=10, chunk=16, after_archives=True)
        self.assertEqual(before, [(16, 352), (17, 353), (32, 354)])
        self.assertEqual([r[0] for r in results], [rel for _, rel in files])
        self.assertEqual(counts(), sorted(counts()))
        self.assertEqual(counts()[-1], len(files))

    @unittest.skipUnless(importlib.util.find_spec('lz4'), 'no lz4 module')
    def test_a_file_with_lz4_goes_to_the_main_interpreter(self):
        # lz4's C module does not load in a second interpreter, and the generic finder took that for a Python without it: the file's programs were lost
        import lz4.frame
        from split_samples import junk, nvn2, record
        path = self.work / 'packed.dat'
        path.write_bytes(junk(50) + lz4.frame.compress(record([nvn2('vs', 62), nvn2('ps', 63)])) + junk(50))
        files = self.files + [(str(path), path.name)]
        with patch.object(split_config, 'GENERIC', True):
            one, _, _ = self.scan(1, files)
            many, _, said = self.scan(3, files)
        self.assertEqual(len(one[-1][1]), 2)
        self.assertEqual(many, one)
        self.assertNotIn('lz4', said)
        self.assertNotIn('the file workers stopped', said)

    def test_large_packs_of_materials_are_not_held_twice(self):
        # The parent must keep only one copy of the programs shared by all six packs.
        from split_samples import mtrl_pak, nvn2, rfrm, snvn_chunk
        folder = self.work
        programs = [[nvn2('vs', 1000 + i, 0x40000), nvn2('ps', 2000 + i, 0x40000)] for i in range(16)]   # 8 MB of shaders
        res = b'RFRM' + bytes(16) + b'MTRL' + bytes(8) + decomp.zstd_mod().compress(rfrm(b'MTRL', [(b'NVN2', snvn_chunk(programs))]))
        files = list(self.files)
        for i in range(6):   # the same materials in every pack
            path = folder / f'pack{i}.pak.patch'
            path.write_bytes(mtrl_pak(res) + bytes(2 << 20))
            files.append((str(path), path.name))
        seen = []
        real = scan_files.scan_file
        with patch.object(split_config, 'GENERIC', True), patch.object(scan_files, 'scan_file', lambda a, d=None: (seen.append(a[1]), real(a, d))[1]):
            many, _, said = self.scan(3, files)
        self.assertNotIn('the file workers stopped', said)
        self.assertEqual([n for n in seen if n.startswith('pack')], [f'pack{i}.pak.patch' for i in range(6)])   # searched here, by one
        one, two = (r[1] for r in many[-2:])
        self.assertEqual(len(one), 32)
        self.assertTrue(all(one[k][3] is two[k][3] and one[k][2] is two[k][2] for k in one))
        with patch.object(split_config, 'GENERIC', True), patch.object(split_config, 'PREPARE_SCAN', prepare_split.PrepareScan(None, 1, None)):
            tracemalloc.start()
            try: scan_pool.scan_batch(files[-6:]); peak = tracemalloc.get_traced_memory()[1]
            finally: tracemalloc.stop()
        self.assertLess(peak, 40 << 20)   # six packs held file by file: 48 MB before anything is copied

    def test_unreadable_file_is_named_once(self):
        bad = self.work / self.files[1][1]
        self.files[1] = str(bad), bad.name
        bad.write_bytes(decomp.zstd_mod().compress(b'BNSH' + bytes(64))[:-9])
        one, _, said_one = self.scan(1)
        many, _, said = self.scan(3)
        self.assertEqual(many, one)
        self.assertEqual([l for l in said.splitlines() if '[RED]' in l], [l for l in said_one.splitlines() if '[RED]' in l])

    def test_worker_failures_retry_in_the_parent(self):
        one, _, _ = self.scan(1)
        for name, value in (('WORKER_SETUP', 'raise ImportError("no such module here")'),
                            ('scan_in_worker', threading.Lock())):  # cannot pass a lock to another interpreter
            with self.subTest(name=name), patch.object(prepare_split, name, value):
                many, _, said = self.scan(3)
                self.assertEqual(many, one)
                self.assertIn('split: the file workers stopped', said)
                self.assertLess(max(map(len, said.splitlines())), 400)

    def test_workers_start_as_on_the_phone(self):
        # There prepare_split.py is __main__ and runs split_android.py, which takes that name: the workers' function must be found by a name that stays
        tmp = self.work
        (tmp / 'stand_in.py').write_text(
            'import sys, scan_pool, split_config\n'
            f'files = {self.files!r}\n'
            'split_config._pool_init(None, {}, {})\n'
            'one = scan_pool.scan_batch(files)\n'
            'with split_config.PREPARE_SCAN.file_workers(files, None, {}) as ex: many = scan_pool.pooled(ex, files, len(files), chunk=16)\n'
            'print("SAME" if many == one else "DIFFERENT")\n')
        (tmp / 'phone.py').write_text(
            'import runpy, sys\n'
            'real = runpy.run_path\n'
            f'runpy.run_path = lambda path, **k: real({str(tmp / "stand_in.py")!r}, **k)\n'
            f'sys.argv = ["prepare_split.py", "3", "", "split_android.py", {str(self.rom)!r}, "main", {str(tmp)!r}]\n'
            f'real({prepare_split.__file__!r}, run_name="__main__")\n')
        ran = subprocess.run([sys.executable, '-B', tmp / 'phone.py'], capture_output=True, text=True)
        self.assertIn('SAME', ran.stdout, ran.stderr[-600:])
        self.assertNotIn('the file workers stopped', ran.stdout)

    def test_a_stop_drops_the_batches_not_begun(self):
        class Stop(Exception): pass
        scan = prepare_split.PrepareScan(None, 2, None)
        with self.assertRaises(Stop), patch.object(split_config, 'PREPARE_SCAN', scan), scan.file_workers(self.files, None, {}) as ex:
            for got in ex.scan([(i, [f]) for i, f in enumerate(self.files * 20)]):
                if got: raise Stop
        self.assertTrue(ex.ex._work_queue.empty() or ex.ex._work_queue.get_nowait() is None)

    def test_the_games_decoder_is_never_opened_in_a_worker(self):
        with patch.object(split_config, 'IN_WORKER', True), self.assertRaises(split_decoder.ForParent):
            with scan_errors.Lost().part('entry'): split_decoder.oodle_ask(b'stream', 9)


def fake_scan(job):   # stands in for scan_file: a result that names its job, with a set (ResultUnpickler must build it)
    return job[1], {job[1]: ('w', 'vs', b'c' * 1000, b'k')}, {('a', 'b')}, {}


class Spill(unittest.TestCase):
    def setUp(self):
        self.tmp = self.enterContext(tempfile.TemporaryDirectory())
        self.jobs = [(f'/rom/f{i}', f'f{i}') for i in range(5)]

    def roundtrip(self, spill):
        with patch.object(scan_files, 'scan_file', side_effect=fake_scan), patch.object(split_config, 'SPILL', spill), \
             patch.object(tempfile, 'tempdir', self.tmp):
            v = scan_pool.scan_batch_spilled(self.jobs)
            return v, scan_pool.unspill(v)

    def test_result_transport_and_cleanup(self):
        for threshold, kind in ((1 << 30, 'b'), (0, 'f')):
            with self.subTest(kind=kind):
                stored, result = self.roundtrip(threshold)
                self.assertEqual(stored[0], kind)
                self.assertEqual(result, [fake_scan(job) for job in self.jobs])
                if kind == 'f':
                    self.assertFalse(os.path.exists(stored[1]))
                self.assertEqual(os.listdir(self.tmp), [])

    def test_pool_uses_the_file_path(self):   # real worker processes; DM_SPLIT_SPILL=0 makes every result go through a file
        jobs = [(str(REPO / 'README.md'), 'README.md')]
        with patch.dict(os.environ, {'DM_SPLIT_SPILL': '0', 'DM_GAME': '01007BB017812000'}), patch.object(split_config, 'SPILL', 0), contextlib.redirect_stdout(io.StringIO()):
            with scan_pool.pool(1, None, {}, {}) as ex: want = scan_pool.pooled(ex, jobs, 1)
            with scan_pool.pool(2, None, {}, {}) as ex: got = scan_pool.pooled(ex, jobs, 1)
        self.assertEqual(got, want)


if __name__ == '__main__':
    unittest.main()
