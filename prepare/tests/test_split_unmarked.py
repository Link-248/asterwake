"""shader_split in LZ4 blocks without a frame and deflate streams without a header (gen_unmarked). Made-up programs only."""
import contextlib
import gzip
import io
import os
import random
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import split_samples as g
import scan_cache, scan_files, scan_pool, shader_generic, shader_key, shader_program, shader_split, split_config, unmarked
from split_samples import raw_deflate, sized_block, body, compressible_stage as prog, block as pack


class Unmarked(unittest.TestCase):
    def found(self, d): return g.found_keys(shader_generic.generic_programs(d, '/a.bin')[0])

    def test_blocks_behind_their_length(self):
        for p in (g.NVN_PAIR, g.NVN2_PAIR):
            raw = g.record(p); z = pack(raw)
            for name, head in (('stored', struct.pack('<I', len(z))), ('big-endian', struct.pack('>I', len(z))), ('raw, stored', struct.pack('<II', len(raw), len(z))),
                               ('stored, raw', struct.pack('<II', len(z), len(raw))), ('four words', struct.pack('<4I', len(z), len(raw), 7, 0))):
                with self.subTest(name): self.assertEqual(self.found(g.junk(900) + head + z + g.junk(700, 2)), g.keys(p))

    def test_many_members(self):
        progs = [[prog('vs', 10 + 2 * i), prog('ps', 11 + 2 * i)] for i in range(60)]
        d = g.junk(64)
        for p in progs: z = pack(g.record(p)); d += struct.pack('<II', len(z), 1) + z + g.junk(40, len(z))
        self.assertEqual(self.found(d), set().union(*map(g.keys, progs)))

    def test_a_chain_of_dependent_blocks(self):   # 64 KB blocks that refer back to the ones before, the program across two of them
        raw = body(0xf800, 5) + g.record(g.NVN_PAIR) + body(0x9000, 6); d = b''; c = 0x10000
        for i in range(0, len(raw), c):
            z = pack(raw[i:i + c], dict=raw[max(0, i - 0x10000):i]); d += struct.pack('<I', len(z)) + z
        self.assertEqual(self.found(g.junk(80) + d), g.keys(g.NVN_PAIR))

    def test_deflate_named_by_the_header(self):
        z = raw_deflate(g.record(g.NVN_PAIR))
        self.assertEqual(self.found(b'#EMZ' + bytes(4) + struct.pack('<II', 9, 0x20) + bytes(16) + z), g.keys(g.NVN_PAIR))
        self.assertEqual(self.found(z), g.keys(g.NVN_PAIR))

    def test_stored_fixed_and_dynamic_deflate(self):
        seen = set()
        for level in (0, 1, 9):
            for strategy in (zlib.Z_FIXED, zlib.Z_DEFAULT_STRATEGY):
                plain = g.record(g.NVN_PAIR) + bytes(65536)
                z = zlib.compressobj(level, zlib.DEFLATED, -15, 8, strategy)
                d = z.compress(plain) + z.flush()
                seen.add(d[0] >> 1 & 3)
                self.assertTrue(unmarked.deflate_start(d, 0))
                self.assertEqual(unmarked.inflate(d, 0, unmarked.Budget()), (plain, len(d)))
        self.assertEqual(seen, {0, 1, 2})

    def test_wrapped_siblings_share_the_outer_allowance(self):
        import lz4.frame
        a, b = g.nvn1('vs', 10), g.nvn1('ps', 11)
        for wrap in (zlib.compress, gzip.compress, g.zstd.compress, lz4.frame.compress):
            inner = (wrap(g.record([a])) + wrap(g.record([b]))) * 2
            d = raw_deflate(inner)
            with self.subTest(wrap=wrap):
                progs, short = shader_generic.generic_programs(d, '/nested')
                self.assertIsNone(short)
                self.assertEqual([p[2:] for p in progs], [a, b, a, b])
                allowance = len(inner) + len(g.record([a])) + 200
                with mock.patch.object(unmarked, 'FILE_BYTES', allowance):
                    progs, short = shader_generic.generic_programs(d, '/nested')
                self.assertEqual([p[2:] for p in progs], [a])
                self.assertIn('budget', short)

    def test_unmarked_inside_a_complete_frame_is_scanned_once(self):
        import lz4.frame
        a = g.nvn1('vs', 19)
        for wrap in (zlib.compress, gzip.compress, g.zstd.compress, lz4.frame.compress):
            for inner in (raw_deflate, sized_block):
                with self.subTest(wrap=wrap, inner=inner):
                    progs, short = shader_generic.generic_programs(wrap(inner(g.record([a]))), '/wrapped')
                    self.assertEqual(([p[2:] for p in progs], short), ([a], None))
        b = g.nvn1('ps', 20)
        last = zlib.compress(raw_deflate(g.record([b])))
        with mock.patch.object(unmarked, 'FILE_BYTES', 300):
            progs, short = shader_generic.generic_programs(last, '/wrapped')
        self.assertEqual(progs, [])
        self.assertIn('budget', short)
        with mock.patch.object(unmarked, 'FILE_TRIES', 0):
            progs, short = shader_generic.generic_programs(g.record([a]) + last, '/old')
        self.assertEqual(([p[2:] for p in progs], short), ([a], None))

    def test_an_archive_of_many_small_streams_finishes(self):
        r = random.Random(3)
        d = b''.join(zlib.compress(raw_deflate(b"%040d" % r.getrandbits(99))[:-3]) for _ in range(1200))   # each could start raw deflate
        self.assertEqual(shader_generic.generic_programs(d, '/pak'), ([], None))

    def test_random_and_damaged_bytes_give_nothing(self):
        r = random.Random(9); d = bytearray(r.randbytes(4 << 20))
        for _ in range(400): d[(i := r.randrange(len(d) - 8)):i + 4] = r.choice((shader_key.CTL_MAGIC, shader_program.GFX_MAGIC, shader_program.CS_MAGIC))   # markers with no program behind them
        for _ in range(4000): d[(i := r.randrange(len(d) - 8)):i + 4] = struct.pack('<I', r.randrange(16, 0x20000))   # and what read as lengths
        progs, short = shader_generic.generic_programs(bytes(d), '/r.bin')
        self.assertEqual(progs, [])
        self.assertIn('budget', short)
        z = pack(g.record(g.NVN_PAIR)); self.assertEqual(self.found(struct.pack('<I', len(z)) + z[:-9]), set())   # a block cut short
        z = raw_deflate(g.record(g.NVN_PAIR)); self.assertEqual(self.found(z[:-9]), set())


    def test_unmarked_only_after_the_old_readers(self):
        a, b = g.nvn1('vs', 17), g.nvn2('ps', 19)
        d = sized_block(g.record([a])) + g.junk(8) + zlib.compress(g.record([b]))
        self.assertEqual(g.found_keys(shader_generic.generic_programs(d, '/old')[0]), g.keys([b]))
        self.assertEqual(shader_generic.generic_programs(sized_block(g.record([a])), '/old', known={shader_program.key_ctl(b[0])}), ([], None))
        with mock.patch.dict(os.environ, DM_SPLIT_NVN='2'):
            self.assertFalse(shader_generic.generic_programs(raw_deflate(g.record([a])), '/other')[0])

    def test_part_does_not_get_ahead_of_a_later_ordinary_record(self):
        a, b = g.nvn1('vs', 101), g.nvn1('ps', 102)
        d = g.rfrm(b'MTRL', [(b'NVN2', raw_deflate(g.record([a]))), (b'NVN2', g.zstd.compress(g.record([b])))])
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(split_config, 'GENERIC', True):
            p = Path(tmp) / 'a'; p.write_bytes(d)
            _, keys, _, extra = scan_files.scan_file((str(p), 'a'))
        self.assertEqual((set(keys), extra), (g.keys([b]), {}))

    def test_hostile_lengths_and_truncations(self):
        for data in (sized_block(g.record([g.nvn2('vs', 2)])), raw_deflate(g.record([g.nvn1('ps', 1)]))):
            for n in range(len(data)):
                with self.subTest(n=n): self.assertFalse(shader_generic.generic_programs(data[:n], '/cut')[0])
        for n in (0, 1, 15, 0x400001, 0xffffffff):
            d = struct.pack('<I', n) + b'\xf0' + b'\xff' * 65536 + shader_key.CTL_MAGIC
            self.assertFalse(shader_generic.generic_programs(d, '/bad')[0])

    def test_compute_candidates_have_the_bytes_the_translator_needs(self):
        short = g.nvn2('cs', 9, own=0x68)
        ctl, code = g.nvn1('cs', 9, n=512)
        damaged = code[:0x80] + b'!' + code[0x81:]
        for a in (short, (ctl, damaged), g.nvn1('cs', 0)):
            with self.subTest(length=len(a[0])), contextlib.redirect_stdout(io.StringIO()):
                out, why = shader_generic.generic_programs(raw_deflate(g.record([a])), '/bad')
                self.assertEqual(out, [])
                self.assertIsNotNone(why)
        good = [(ctl, code), g.nvn2('cs', 9)]
        for a in good:
            out, why = shader_generic.generic_programs(raw_deflate(g.record([a])), '/good')
            self.assertEqual(([p[2:] for p in out], why), ([a], None))


class Prepare(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(mock.patch.object(split_config, 'GENERIC', True))
        self.enterContext(mock.patch.dict(os.environ, DM_GAME='010012101468C000', DM_SPLIT_GENERIC='1', DM_SPLIT_NVN=''))
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))

    def job(self, name, data):
        path = self.tmp / name
        path.write_bytes(data)
        return str(path), name

    def test_one_search_in_processes_and_interpreters(self):
        import prepare_split
        a, b = g.nvn2('cs', 5, n=256), g.nvn2('cs', 6, n=256)
        jobs = [self.job('a', raw_deflate(g.record([a])))] + [self.job(str(i), b'data') for i in range(130)] + [self.job('b', sized_block(g.record([b])))]
        for j, width in ((1, 1), (2, 1), (1, 2)):
            scan = prepare_split.PrepareScan(None, width, None)
            with self.subTest(j=j, width=width), mock.patch.object(sys, 'argv', ['split', str(self.tmp)]), mock.patch.object(split_config, 'PREPARE_SCAN', scan if j == 1 else None), \
                 mock.patch.object(unmarked, 'SEARCH_TRIES', 1):
                t = shader_split.split_tables([], [], jobs, [], j, None, {}, None)
                self.assertEqual(set(t['keys']), g.keys([a]))
                self.assertEqual(len(t['bad']), 1)
                self.assertIn('search tries', t['bad'][0])

    def test_files_tried_in_the_workers_spend_the_allowance_in_file_order(self):
        import prepare_split
        r = random.Random(7)
        jobs = []
        for i in range(140):
            data = (b'plain', b'\3' + r.randbytes(900), raw_deflate(g.record([g.nvn2('cs', i, n=256)])), sized_block(g.record([prog('vs', i), prog('ps', 1000 + i)])),
                    raw_deflate(b'text ' * 500) + r.randbytes(40))[i % 5]
            jobs.append(self.job(str(i), data))
        again = [(jobs[i][0], f'again {i}') for i in (2, 3)]   # a second job for a file spends what the first left
        def scan(width, **limits):
            one, here = prepare_split.PrepareScan(None, width, None), []
            batch = one.batch
            with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(sys, 'argv', ['split', str(self.tmp)]), mock.patch.multiple(unmarked, **limits), \
                 mock.patch.object(split_config, 'PREPARE_SCAN', one), mock.patch.object(one, 'batch', lambda j, *a: here.extend(j) or batch(j, *a)), unmarked.search() as split:
                with one.file_workers(jobs, None, {}) or scan_pool.InProcess(split_config._pool_init, (None, {})) as ex:
                    results = scan_pool.pooled(ex, jobs + again, 142, chunk=16)
                spent = {p: {k: v for k, v in vars(b).items() if isinstance(v, int)} for p, b in split.files.items()}
                return results, {k: getattr(split, k) for k in unmarked.SHARED}, spent, here
        for limits in ({'SEARCH_TRIES': unmarked.SEARCH_TRIES}, {'SEARCH_TRIES': 60}, {'SEARCH_INPUT': 20000}, {'SEARCH_BYTES': unmarked.FILE_BYTES + 60000}, {'SEARCH_BYTES': 60000}, {'SEARCH_PROGRAMS': 31}, {'SEARCH_RECORD_BYTES': 90000}, {'SEARCH_FILES': 30}):
            with self.subTest(**limits):
                expected, left, files, _ = scan(1, **limits)
                results, now, spent, here = scan(2, **limits)
                self.assertTrue(results == expected)   # a difference would print every shader
                self.assertEqual((now, spent), (left, files))
                if limits == {'SEARCH_TRIES': unmarked.SEARCH_TRIES}: self.assertEqual(here, again)   # the main interpreter scans no other file
                elif limits.get('SEARCH_BYTES', 0) < unmarked.FILE_BYTES: self.assertTrue(any(isinstance(x[3], tuple) and 'search' in x[3][1] for x in results))

    def test_exhausted_probe_budget_is_unreadable(self):
        job = self.job('packed', raw_deflate(g.record(g.NVN_PAIR)))
        with mock.patch.object(unmarked, 'FILE_TRIES', 0):
            _, keys, pairs, extra = scan_files.scan_file(job)
        self.assertEqual((keys, pairs, extra), ({}, set(), ('unreadable', '/packed: unmarked stream budget exhausted (file tries)')))

    def test_a_decoded_area_cannot_serve_two_controls(self):
        a, b, p = g.nvn1('vs', 1), g.nvn1('vs', 2), g.nvn1('ps', 3)
        data = a[0] + a[1] + b[0] + bytes(601) + p[0] + p[1]
        _, keys, pairs, extra = scan_files.scan_file(self.job('packed', raw_deflate(data)))
        self.assertEqual((set(keys), pairs), (g.keys([p]), set()))
        self.assertEqual(extra, ('unreadable', '/packed: 2 control section(s) with no code area the layout gives'))

    def test_limit_is_unreadable_and_not_cached(self):
        import prepare_split
        data = raw_deflate(g.record(g.NVN_PAIR))
        jobs = [self.job(name, data) for name in ('first', 'last')]
        folder = str(self.tmp / 'resume')
        scan = prepare_split.PrepareScan(None, 1, self.tmp / 'empty')
        scan.may_hold(jobs, None, {})
        with mock.patch.object(split_config, 'PREPARE_SCAN', scan), mock.patch.object(unmarked, 'SEARCH_BYTES', len(g.record(g.NVN_PAIR)) + 1):
            res = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 2, cache=scan_cache.ScanCache(folder, 'same'))
        self.assertEqual(res[0][3], {})
        self.assertEqual(res[1][3][0], 'unreadable')
        self.assertIn('search bytes', res[1][3][1])
        scan.remember(jobs, res)
        self.assertEqual(scan.may_hold(jobs, None, {}), jobs)
        cache = scan_cache.ScanCache(folder, 'same')
        self.assertEqual(list(cache.have), [0])
        again = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 2, cache=cache)
        self.assertEqual([set(r[1]) for r in again], [g.keys(g.NVN_PAIR)] * 2)

    def test_file_limit_is_neither_an_empty_file_nor_a_result_for_another_search(self):
        import prepare_split
        jobs = [self.job('compressed', raw_deflate(g.record(g.NVN_PAIR)))]
        scan = prepare_split.PrepareScan(None, 1, self.tmp / 'empty')
        scan.may_hold(jobs, None, {})
        folder, names = str(self.tmp / 'resume'), ['compressed']
        cache = scan_cache.ScanCache(folder, 'same', jobs=names)
        with mock.patch.object(split_config, 'PREPARE_SCAN', scan), mock.patch.object(unmarked, 'FILE_INPUT', 1):
            results = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 1, cache=cache)
        self.assertEqual(scan_cache.ScanCache(folder, 'same').have, {0: results[0]})
        scan.remember(jobs, results)
        self.assertEqual(scan.may_hold(jobs, None, {}), jobs)
        with mock.patch.dict(os.environ, DM_SPLIT_MISSING='1'):
            cache = scan_cache.ScanCache(folder, 'changed', jobs=names)
        self.assertFalse(cache.have)
        again = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 1, cache=cache)
        self.assertEqual(set(again[0][1]), g.keys(g.NVN_PAIR))

    def test_retry_after_a_file_limit_has_its_own_search_allowance(self):
        import prepare_split
        z = zlib.compressobj(level=0, wbits=-15)
        stage = [g.nvn2('cs', 5, n=256)]
        jobs = [self.job('first', z.compress(b'x' * 1024) + z.flush()), self.job('last', raw_deflate(g.record(stage)))]
        folder = str(self.tmp / 'resume')
        def search():
            return scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 2, chunk=16, cache=scan_cache.ScanCache(folder, 'same'))
        # The first file spends 512 bytes. Its next piece exceeds its own allowance.
        with mock.patch.object(split_config, 'PREPARE_SCAN', prepare_split.PrepareScan(None, 1, None)), \
             mock.patch.object(unmarked, 'FILE_INPUT', 512), mock.patch.object(unmarked, 'SEARCH_INPUT', 513):
            first, last = search()
            self.assertEqual(first[3], ('file-limit', '/first: unmarked stream budget exhausted (file input)'))
            self.assertEqual(last[3], ('unreadable', '/last: unmarked stream budget exhausted (search input)'))
            with mock.patch.object(scan_files, 'scan_file', wraps=scan_files.scan_file) as read:
                saved, recovered = search()
            read.assert_called_once_with(jobs[1], None)
            self.assertEqual(saved, first)
            self.assertEqual(set(recovered[1]), g.keys(stage))

    def test_a_second_job_for_the_same_file_spends_what_remains(self):
        a, b = g.nvn2('cs', 1, n=256), g.nvn2('cs', 2, n=256)
        first = self.job('a', raw_deflate(g.record([a])))
        other = self.job('b', raw_deflate(g.record([b])))
        with mock.patch.object(unmarked, 'FILE_TRIES', 1):
            results = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), [first, other, first], 3)
        self.assertEqual([set(r[1]) for r in results], [g.keys([a]), g.keys([b]), set()])
        self.assertIn('file tries', results[2][3][1])

    def test_the_path_limit_only_counts_files_that_need_a_trial(self):
        data = raw_deflate(g.record(g.NVN_PAIR))
        jobs = [self.job(str(i), d) for i, d in enumerate((bytes(64), data, data))]
        with mock.patch.object(unmarked, 'SEARCH_FILES', 1):
            results = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 3)
        self.assertEqual([set(r[1]) for r in results], [set(), g.keys(g.NVN_PAIR), set()])
        self.assertEqual(results[2][3][0], 'unreadable')
        self.assertIn('search files', results[2][3][1])

    def test_old_copy_wins_even_when_the_new_one_is_earlier(self):
        ctl, code = g.nvn1('vs', 42, own=0x900)
        key = shader_program.skey(ctl, code)
        old = self.job('b', code + ctl)
        late = self.job('a', raw_deflate(code + ctl[:-1] + b'!'))
        for jobs in ([old, late], [late, old]):
            t = shader_split.split_tables([], [], jobs, [], 1, None, {}, None)
            self.assertEqual(t['keys'][key][:4], ('/b#FOUND@0x100', 'vs', ctl, code))

    def test_a_filename_is_not_a_discovery_tag(self):
        ctl, code = g.nvn1('vs', 27)
        for suffix in ('#indexed', '#unmarked'):
            jobs = [(name, shader_program.uniq_keys([(name, 'vs', ctl, code)]), set(), {}) for name in ('/first' + suffix, '/second')]
            self.assertEqual(shader_split.prefer_existing(jobs, []), jobs)

    def test_curated_profile_does_not_probe(self):
        job = self.job('a', raw_deflate(g.record(g.NVN_PAIR)))
        with mock.patch.object(split_config, 'GENERIC', False), mock.patch.object(unmarked, 'inflate', side_effect=AssertionError):
            self.assertEqual(scan_files.scan_file(job), ('a', {}, set(), {}))


if __name__ == '__main__':
    unittest.main()
