"""shader_split in LZ4 blocks without a frame and deflate streams without a header (gen_unmarked). Made-up programs only."""
import contextlib
import gzip
import io
import mmap
import os
import random
import re
import struct
import sys
import tempfile
import tracemalloc
import unittest
import zlib
from pathlib import Path
from unittest import mock

import lz4.block

sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import test_split_generic as g
import decomp, scan_cache, scan_files, scan_pool, scan_windows, shader_generic, shader_key, shader_program, shader_split, split_config, unmarked


def body(n, seed):   # bytes that pack about as well as shader code does
    r = random.Random(seed); words = [r.randbytes(8) for _ in range(300)]
    return b''.join(r.choice(words) for _ in range(n // 8))


def prog(st, tag, nvn=g.nvn1, n=0x900):
    ctl, code = nvn(st, tag, n=n); k = 0x80
    return ctl, code[:k] + body(n - k - 8, tag) + code[-8:]


def pack(b, **k): return lz4.block.compress(b, store_size=False, **k)


def raw_deflate(b): c = zlib.compressobj(9, zlib.DEFLATED, -15); return c.compress(b) + c.flush()


class Unmarked(unittest.TestCase):
    ONE = [prog('vs', 1), prog('ps', 2)]
    TWO = [prog('vs', 3, g.nvn2), prog('ps', 4, g.nvn2)]

    def found(self, d): return g.found_keys(shader_generic.generic_programs(d, '/a.bin')[0])

    def test_blocks_behind_their_length(self):
        for p in (self.ONE, self.TWO):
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
        raw = body(0xf800, 5) + g.record(self.ONE) + body(0x9000, 6); d = b''; c = 0x10000
        for i in range(0, len(raw), c):
            z = pack(raw[i:i + c], dict=raw[max(0, i - 0x10000):i]); d += struct.pack('<I', len(z)) + z
        self.assertEqual(self.found(g.junk(80) + d), g.keys(self.ONE))

    def test_deflate_named_by_the_header(self):
        z = raw_deflate(g.record(self.ONE))
        self.assertEqual(self.found(b'#EMZ' + bytes(4) + struct.pack('<II', 9, 0x20) + bytes(16) + z), g.keys(self.ONE))
        self.assertEqual(self.found(z), g.keys(self.ONE))

    def test_stored_fixed_and_dynamic_deflate(self):
        seen = set()
        for level in (0, 1, 9):
            for strategy in (zlib.Z_FIXED, zlib.Z_DEFAULT_STRATEGY):
                plain = g.record(self.ONE) + bytes(65536)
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
            for inner in (raw_deflate, block):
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
        z = pack(g.record(self.ONE)); self.assertEqual(self.found(struct.pack('<I', len(z)) + z[:-9]), set())   # a block cut short
        z = raw_deflate(g.record(self.ONE)); self.assertEqual(self.found(z[:-9]), set())


def block(data):
    z = pack(data)
    return struct.pack('<I', len(z)) + z


def repeated_starts():
    # 502 plausible starts for a single marker in the original search. A literal, then a reference to it.
    return (struct.pack('<I', 65536) + b'\x10X\x01\x00' + b'\xee' * 24) * 494 + shader_program.GFX_MAGIC + b'\xee' * 65536


class Bounds(unittest.TestCase):
    def test_output_and_attempts_are_shared_even_when_nothing_decodes(self):
        u = unmarked
        bad = b'\x03\xff' + bytes(64)
        with mock.patch.object(u, 'SEARCH_TRIES', 2), u.search() as search, mock.patch.object(u.zlib, 'decompressobj', wraps=zlib.decompressobj) as starts:
            for _ in range(2): self.assertIsNone(u.inflate(bad, 0, u.Budget()))
            with self.assertRaisesRegex(u.Limit, 'search tries'): u.inflate(bad, 0, u.Budget())
            self.assertEqual(starts.call_count, 2)
            self.assertEqual((search.tries, search.left), (0, u.SEARCH_BYTES - 1024))

    def test_incompressible_input_and_record_limits(self):
        u = unmarked
        for name, limit in (('FILE_INPUT', 8), ('SEARCH_INPUT', 8), ('FILE_PROGRAMS', 1), ('SEARCH_PROGRAMS', 1),
                            ('FILE_RECORD_BYTES', 128), ('SEARCH_RECORD_BYTES', 128)):
            with self.subTest(name=name), mock.patch.object(u, name, limit):
                progs, short = shader_generic.generic_programs(raw_deflate(g.record(Unmarked.ONE)), '/cap')
                self.assertEqual(progs, [])
                self.assertIn('budget', short)

    def test_length_search_and_lz4_token_limits_are_not_a_clean_miss(self):
        data = block(g.record(Unmarked.ONE))
        for name in ('FILE_LOOK', 'FILE_LENGTHS', 'FILE_SEQUENCES'):
            with self.subTest(name=name), mock.patch.object(unmarked, name, 0):
                progs, short = shader_generic.generic_programs(data, '/cap')
                self.assertEqual(progs, [])
                self.assertIn('budget', short)

    def test_one_marker_many_attempts_one_byte_left(self):
        u = unmarked
        with mock.patch.object(shader_generic, 'GEN_SPACE', 0), mock.patch.object(shader_generic, 'GEN_FLOOR', 1), mock.patch.object(u, 'lz4_chain', wraps=u.lz4_chain) as chain:
            progs, short = shader_generic.generic_programs(repeated_starts(), '/a')
        self.assertEqual(chain.call_count, 1)
        self.assertFalse(progs)
        self.assertIn('budget', short)

    def test_nested_window_limit_and_unavailable_decoder(self):
        frame = g.zstd.compress(g.record([g.nvn1('vs', 1)]))
        self.assertNotIn(decomp.ZSTD_MAGIC, raw_deflate(frame))   # a stored deflate block exposes the frame to the existing reader
        with mock.patch.object(unmarked, 'WINDOW_LOG', 10):
            out, why = shader_generic.generic_programs(raw_deflate(frame), '/large-window')
        self.assertEqual(out, [])
        self.assertIn('zstd window', why)
        with mock.patch.object(shader_generic, 'zstd_mod', side_effect=SystemExit('missing decoder')):
            out, why = shader_generic.generic_programs(raw_deflate(frame), '/missing')
        self.assertEqual(out, [])
        self.assertIn('missing decoder', why)

    def test_each_failed_candidate_costs_a_try(self):
        u = unmarked
        with mock.patch.object(u, 'FILE_TRIES', 7), mock.patch.object(u, 'lz4_append', return_value=False) as miss:
            progs, short = shader_generic.generic_programs(repeated_starts(), '/a')
        self.assertEqual((progs, miss.call_count), ([], 7))
        self.assertIn('file tries', short)

    def test_marker_limit_does_not_hide_an_ordinary_record(self):
        ctl, code = g.nvn1('vs', 9)
        with mock.patch.object(unmarked, 'FILE_MARKS', 1):
            data = shader_program.GFX_MAGIC * 512 + code + ctl
            progs, short = shader_generic.generic_programs(data, '/marks')
            self.assertEqual(([p[2:] for p in progs], short), ([(ctl, code)], None))
            # The first block skips the second marker. There may be unexamined blocks after it.
            data = block(g.record(Unmarked.ONE)) + bytes(32) + block(g.record(Unmarked.TWO))
            progs, short = shader_generic.generic_programs(data, '/blocks')
            self.assertEqual(g.found_keys(progs), g.keys(Unmarked.ONE))
            self.assertIn('budget', short)

    def test_sparse_dense_and_windowed_markers(self):
        page = mmap.PAGESIZE
        # The code magic and control magic can share two bytes. Cross a page before and after the dense prefix.
        shared = shader_program.GFX_MAGIC + shader_key.CTL_MAGIC[2:]
        d = bytearray(g.junk(4 * page))
        d[page - 3:page + 3] = shared
        d[page + 10:page + 138] = b'\x34\x12' * 64
        d[page + 138:page + 142] = shader_program.CS_MAGIC
        d[2 * page - 1:2 * page + 5] = shared
        d[3 * page - 2:3 * page + 2] = shader_program.CS_MAGIC
        expect = sorted((m.start(), tag == shader_key.CTL_MAGIC) for tag in (shader_key.CTL_MAGIC, shader_program.GFX_MAGIC, shader_program.CS_MAGIC) for m in re.finditer(tag, d))
        with tempfile.TemporaryFile() as f, mock.patch.object(split_config, 'LARGE_FILE', page), mock.patch.object(scan_windows, 'SCAN_WINDOW', page):
            f.write(d); f.flush()
            with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
                self.assertEqual(list(shader_generic.gen_markers(data)), expect)

    def test_buffer_view_and_ordinary_bytes_agree(self):
        data = block(g.record(Unmarked.ONE))
        self.assertEqual(shader_generic.generic_programs(memoryview(data), '/part'), shader_generic.generic_programs(data, '/part'))

    def test_first_literal_cannot_run_into_the_next_block(self):
        start = unmarked.lz4_start
        self.assertFalse(start(b'\xf0' + b'\xff' * 100000, 0, 2))
        self.assertFalse(start(b'\x20xy\x01\x00end', 0, 2))
        self.assertFalse(start(b'\x20xy\x01\x00end', 0, 4))
        self.assertTrue(start(b'\x20xy\x01\x00end', 0, 8))

    def test_nested_deflate_under_one_allowance(self):
        # The outer stream yields 65,643 bytes here, the inner 67,968. Together they don't fit.
        a = g.nvn1('vs', 39)
        plain = g.junk(65536) + g.record([a])
        for wrap in (raw_deflate, zlib.compress):
            d = raw_deflate(wrap(plain))
            with self.subTest(wrap=wrap), mock.patch.object(shader_generic, 'GEN_SPACE', 0), mock.patch.object(shader_generic, 'GEN_FLOOR', 70000):
                progs, short = shader_generic.generic_programs(d, '/nested')
                self.assertFalse(progs)
                self.assertIn('budget', short)
            self.assertEqual(g.found_keys(shader_generic.generic_programs(d, '/nested')[0]), g.keys([a]))

    def test_no_refund_on_a_cut_or_failed_stream(self):
        u = unmarked
        data = raw_deflate(bytes(1 << 20))
        budget = u.Budget()
        self.assertIsNone(u.inflate(data[:-2], 0, budget))
        self.assertGreater(u.FILE_BYTES - budget.left, 1 << 19)
        before = budget.left
        self.assertIsNone(u.inflate(b'\xff' * 16, 0, budget))
        self.assertLess(budget.left, before)   # the failing zlib call does not tell how far it got
        before = budget.left
        broken = b'\xc0' + bytes(12) + b'\x01\0\x70Z'
        self.assertEqual(u.lz4_chain(struct.pack('<I', len(broken)) + broken, 0, 'little', 4, budget), (b'', 0))
        self.assertEqual(before - budget.left, 16)   # twelve literals, four copied, then a truncated literal
        self.assertEqual(budget.search.left - budget.left, u.SEARCH_BYTES - u.FILE_BYTES)

    def test_cap_does_not_overshoot_by_one_block(self):
        u = unmarked
        a = g.record(Unmarked.ONE)
        for d in (block(a[:1000]) + block(a[1000:]), raw_deflate(a)):
            with self.subTest(n=len(d)), mock.patch.object(u, 'STREAM_BYTES', 1200), u.search() as search:
                progs, short = shader_generic.generic_programs(d, '/cap')
                self.assertEqual(progs, [])
                self.assertIn('budget', short)
                self.assertLessEqual(u.SEARCH_BYTES - search.left, 1200)

    def test_deflate_has_output_left_after_the_last_input_byte(self):
        # zlib can consume the last byte in the same call that hits max_length, with no unconsumed_tail.
        u = unmarked
        for size in (4096, 65536, u.STREAM_BYTES):
            with self.subTest(size=size), mock.patch.object(u, 'STREAM_BYTES', size):
                self.assertEqual(shader_generic.generic_programs(raw_deflate(bytes(size)), '/exact'), ([], None))
                progs, short = shader_generic.generic_programs(raw_deflate(bytes(size + 1)), '/long')
                self.assertEqual(progs, [])
                self.assertIn('stream bytes', short)

    def test_failed_probe_at_cap_spends_the_file(self):
        u = unmarked
        raw = raw_deflate(bytes(1 << 20))
        d = struct.pack('<16I', 64, 64 + len(raw), *([0] * 14)) + raw + raw_deflate(g.record(Unmarked.ONE))
        with mock.patch.object(u, 'FILE_BYTES', 4096), u.search() as search:
            progs, short = shader_generic.generic_programs(d, '/cap')
        self.assertEqual(progs, [])
        self.assertIn('file bytes', short)
        self.assertEqual(u.SEARCH_BYTES - search.left, 4096)

    def test_budget_covers_every_part_and_the_fallback(self):
        u = unmarked
        raw = raw_deflate(g.record(Unmarked.ONE))
        d = g.rfrm(b'MTRL', [(b'NVN2', raw), (b'NVN2', raw)])
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(split_config, 'GENERIC', True), mock.patch.object(u, 'FILE_BYTES', len(g.record(Unmarked.ONE)) + 500):
            p = Path(tmp) / 'a'; p.write_bytes(d)
            with contextlib.redirect_stdout(io.StringIO()): _, keys, _, extra = scan_files.scan_file((str(p), 'a'))
        self.assertEqual(set(keys), g.keys(Unmarked.ONE))
        self.assertEqual(extra[0], 'unreadable')
        self.assertIn('budget', extra[1])

    def test_one_output_buffer(self):
        size = 8 << 20
        raw = raw_deflate(bytes(size))
        linked = block(shader_program.GFX_MAGIC + bytes((size >> 1) - 4)) + block(bytes(size >> 1))
        for d in (raw, linked):
            with self.subTest(n=len(d)):
                tracemalloc.start()
                try:
                    self.assertFalse(shader_generic.generic_programs(d, '/memory')[0])
                    peak = tracemalloc.get_traced_memory()[1]
                finally: tracemalloc.stop()
                self.assertLess(peak, size * 3 // 2)

    def test_checking_a_large_shader_does_not_assemble_a_second_record(self):
        a = g.nvn1('vs', 86, n=8 << 20)
        data = raw_deflate(g.record([a]))
        tracemalloc.start()
        try:
            progs, why = shader_generic.generic_programs(data, '/large')
            peak = tracemalloc.get_traced_memory()[1]
        finally: tracemalloc.stop()
        self.assertEqual(([p[2:] for p in progs], why), ([a], None))
        self.assertLess(peak, len(a[1]) * 5 // 2)   # the stream and the one retained shader

    def test_unmarked_only_after_the_old_readers(self):
        a, b = g.nvn1('vs', 17), g.nvn2('ps', 19)
        d = block(g.record([a])) + g.junk(8) + zlib.compress(g.record([b]))
        self.assertEqual(g.found_keys(shader_generic.generic_programs(d, '/old')[0]), g.keys([b]))
        self.assertEqual(shader_generic.generic_programs(block(g.record([a])), '/old', known={shader_program.key_ctl(b[0])}), ([], None))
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
        for data in (block(g.record([g.nvn2('vs', 2)])), raw_deflate(g.record([g.nvn1('ps', 1)]))):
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
        jobs = [self.job('a', raw_deflate(g.record([a])))] + [self.job(str(i), b'data') for i in range(130)] + [self.job('b', block(g.record([b])))]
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
            data = (b'plain', b'\3' + r.randbytes(900), raw_deflate(g.record([g.nvn2('cs', i, n=256)])), block(g.record([prog('vs', i), prog('ps', 1000 + i)])),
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
        job = self.job('packed', raw_deflate(g.record(Unmarked.ONE)))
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
        data = raw_deflate(g.record(Unmarked.ONE))
        jobs = [self.job(name, data) for name in ('first', 'last')]
        folder = str(self.tmp / 'resume')
        scan = prepare_split.PrepareScan(None, 1, self.tmp / 'empty')
        scan.may_hold(jobs, None, {})
        with mock.patch.object(split_config, 'PREPARE_SCAN', scan), mock.patch.object(unmarked, 'SEARCH_BYTES', len(g.record(Unmarked.ONE)) + 1):
            res = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 2, cache=scan_cache.ScanCache(folder, 'same'))
        self.assertEqual(res[0][3], {})
        self.assertEqual(res[1][3][0], 'unreadable')
        self.assertIn('search bytes', res[1][3][1])
        scan.remember(jobs, res)
        self.assertEqual(scan.may_hold(jobs, None, {}), jobs)
        cache = scan_cache.ScanCache(folder, 'same')
        self.assertEqual(list(cache.have), [0])
        again = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 2, cache=cache)
        self.assertEqual([set(r[1]) for r in again], [g.keys(Unmarked.ONE)] * 2)

    def test_file_limit_is_neither_an_empty_file_nor_a_result_for_another_search(self):
        import prepare_split
        jobs = [self.job('compressed', raw_deflate(g.record(Unmarked.ONE)))]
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
        self.assertEqual(set(again[0][1]), g.keys(Unmarked.ONE))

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
        data = raw_deflate(g.record(Unmarked.ONE))
        jobs = [self.job(str(i), d) for i, d in enumerate((bytes(64), data, data))]
        with mock.patch.object(unmarked, 'SEARCH_FILES', 1):
            results = scan_pool.pooled(scan_pool.InProcess(split_config._pool_init, (None, {})), jobs, 3)
        self.assertEqual([set(r[1]) for r in results], [set(), g.keys(Unmarked.ONE), set()])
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
        job = self.job('a', raw_deflate(g.record(Unmarked.ONE)))
        with mock.patch.object(split_config, 'GENERIC', False), mock.patch.object(unmarked, 'inflate', side_effect=AssertionError):
            self.assertEqual(scan_files.scan_file(job), ('a', {}, set(), {}))


if __name__ == '__main__': unittest.main()
