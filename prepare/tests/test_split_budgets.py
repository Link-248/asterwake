"""Decoded bytes, search attempts and nested archive expansion."""
import contextlib
import gzip
import io
import mmap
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

sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import split_samples as g
import decomp, scan_files, scan_windows, shader_generic, shader_key, shader_program, split_config, unmarked
from split_samples import raw_deflate, sized_block
import time
import sarc, shader_blob
from split_samples import junk, nvn1, record, zstd

REPO = Path(__file__).resolve().parents[2]


class StreamBounds(unittest.TestCase):
    def check_stream_peak(self, pack):
        size = 12 << 20
        data = record([nvn1('vs', 21), nvn1('ps', 22)]).ljust(size, b'\0')
        packed = pack(data)
        for cap in (size, size - 13):
            with self.subTest(codec=pack.__module__, cap=cap):
                tracemalloc.start()
                try:
                    decoded, n = shader_generic.gen_decode(memoryview(packed + b'tail'), cap)
                    peak = tracemalloc.get_traced_memory()[1]
                finally: tracemalloc.stop()
                self.assertIs(type(decoded), bytes)
                self.assertEqual((decoded, n), (data[:cap], len(packed) if cap == size else None))
                self.assertLess(peak, size * 3 // 2)

    def test_stream_peak(self):
        for pack in (zlib.compress, gzip.compress, zstd.compress): self.check_stream_peak(pack)

    @unittest.skipUnless(__import__('importlib').util.find_spec('lz4'), 'no lz4 module')
    def test_linked_frame_peak(self):
        import lz4.frame
        self.check_stream_peak(lz4.frame.compress)

    def test_cut_stream_reuses_the_decoded_prefix(self):
        d = b'data' + zlib.compress(shader_key.CTL_MAGIC + bytes(3 << 20))[:-1]
        state = shader_generic.GenState(len(d), False)
        with mock.patch.object(shader_generic, 'gen_feed', wraps=shader_generic.gen_feed) as feed:
            self.assertFalse(shader_generic.gen_streams(d, '/data', state, 0))
        self.assertEqual(state.short, ['/data@0x4: a stream that ends before its end'])
        self.assertEqual(feed.call_count, 2)   # the sniff and the full attempt

    def test_cut_deflate_drains_the_last_match(self):
        data = record([nvn1('vs', 4), nvn1('ps', 5)]).ljust((1 << 20) + 1, b'0')
        packed = gzip.compress(data)[:-9]
        expected = zlib.decompressobj(31).decompress(packed)
        self.assertEqual(shader_generic.gen_decode(memoryview(packed), len(data)), (expected, None))

    def test_budget(self):
        d = zstd.compress(shader_key.CTL_MAGIC + bytes(8 << 20))   # a sign at its start, then 8 MiB of zeros from a few hundred bytes
        with mock.patch.object(shader_generic, 'GEN_FLOOR', 1 << 20), mock.patch.object(shader_generic, 'GEN_SPACE', 1):
            progs, short = shader_generic.generic_programs(d, '/h.bin')
        self.assertEqual(progs, []); self.assertIn('decode to more than 1 times the file', short)

    def test_largest_stream(self):
        with mock.patch.object(shader_generic, 'GEN_STREAM', 1 << 20):
            _, short = shader_generic.generic_programs(zstd.compress(shader_key.CTL_MAGIC + bytes(2 << 20)), '/i.bin')
        self.assertIn('decodes to more than 1 MiB', short)

    def test_streams_over_the_cap_spend_the_budget(self):
        # each stream larger than GEN_STREAM is charged what it decoded: the file's budget ends the scan, not one full decode per stream
        d = b''.join(zstd.compress(shader_key.CTL_MAGIC + bytes(5000)) for _ in range(5))
        with mock.patch.object(shader_generic, 'GEN_SNIFF', 64), mock.patch.object(shader_generic, 'GEN_STREAM', 4096), mock.patch.object(shader_generic, 'GEN_SPACE', 0), \
             mock.patch.object(shader_generic, 'GEN_FLOOR', 10000), mock.patch.object(shader_generic, 'gen_decode', wraps=shader_generic.gen_decode) as dec:
            progs, short = shader_generic.generic_programs(d, '/r.bin')
        self.assertEqual(progs, []); self.assertIn('decode to more than 0 times the file', short)
        self.assertEqual(sum(c.args[1] > 64 for c in dec.call_args_list), 3)

    def test_frame_with_a_dictionary_this_split_lacks(self):
        d = junk(40) + decomp.ZSTD_MAGIC + bytes([0x01, 0x58, 7]) + junk(200, 8)   # a frame header: a 1-byte dictionary ID (7) after the window descriptor
        with mock.patch.object(decomp, 'ZDICTS', {}):
            self.assertIn('naming dictionary 7', shader_generic.generic_programs(d, '/z.bin')[1])

    def test_chance_frame_naming_a_dictionary_is_not_a_stream(self):
        # zstd's magic by chance in compressed bytes (a large material archive): its "first block" has the reserved type 3, so no frame is there
        d = junk(40) + decomp.ZSTD_MAGIC + bytes([0x01, 0x58, 7]) + bytes([0x06, 0, 0]) + junk(200, 8)
        with mock.patch.object(decomp, 'ZDICTS', {}):
            self.assertEqual(shader_generic.generic_programs(d, '/z.bin'), ([], None))

    def test_nesting(self):
        for encode, stages in ((zstd.compress, g.NVN2_PAIR), (raw_deflate, g.NVN_PAIR)):
            with self.subTest(codec=encode.__name__):
                data = record(stages)
                for _ in range(shader_generic.GEN_NEST):
                    data = encode(data)
                found, short = shader_generic.generic_programs(data, '/j.bin')
                self.assertEqual((g.found_keys(found), short), (g.keys(stages), None))
                found, short = shader_generic.generic_programs(encode(data), '/j.bin')
                self.assertEqual(found, [])
                self.assertIn('nested more than', short)


def repeated_starts():
    # 502 plausible starts for a single marker in the original search. A literal, then a reference to it.
    return (struct.pack('<I', 65536) + b'\x10X\x01\x00' + b'\xee' * 24) * 494 + shader_program.GFX_MAGIC + b'\xee' * 65536


class UnmarkedBounds(unittest.TestCase):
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
                progs, short = shader_generic.generic_programs(raw_deflate(g.record(g.NVN_PAIR)), '/cap')
                self.assertEqual(progs, [])
                self.assertIn('budget', short)

    def test_length_search_and_lz4_token_limits_are_not_a_clean_miss(self):
        data = sized_block(g.record(g.NVN_PAIR))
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
            data = sized_block(g.record(g.NVN_PAIR)) + bytes(32) + sized_block(g.record(g.NVN2_PAIR))
            progs, short = shader_generic.generic_programs(data, '/blocks')
            self.assertEqual(g.found_keys(progs), g.keys(g.NVN_PAIR))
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
        data = sized_block(g.record(g.NVN_PAIR))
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
        a = g.record(g.NVN_PAIR)
        for d in (sized_block(a[:1000]) + sized_block(a[1000:]), raw_deflate(a)):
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
        d = struct.pack('<16I', 64, 64 + len(raw), *([0] * 14)) + raw + raw_deflate(g.record(g.NVN_PAIR))
        with mock.patch.object(u, 'FILE_BYTES', 4096), u.search() as search:
            progs, short = shader_generic.generic_programs(d, '/cap')
        self.assertEqual(progs, [])
        self.assertIn('file bytes', short)
        self.assertEqual(u.SEARCH_BYTES - search.left, 4096)

    def test_budget_covers_every_part_and_the_fallback(self):
        u = unmarked
        raw = raw_deflate(g.record(g.NVN_PAIR))
        d = g.rfrm(b'MTRL', [(b'NVN2', raw), (b'NVN2', raw)])
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(split_config, 'GENERIC', True), mock.patch.object(u, 'FILE_BYTES', len(g.record(g.NVN_PAIR)) + 500):
            p = Path(tmp) / 'a'; p.write_bytes(d)
            with contextlib.redirect_stdout(io.StringIO()): _, keys, _, extra = scan_files.scan_file((str(p), 'a'))
        self.assertEqual(set(keys), g.keys(g.NVN_PAIR))
        self.assertEqual(extra[0], 'unreadable')
        self.assertIn('budget', extra[1])

    def test_one_output_buffer(self):
        size = 8 << 20
        raw = raw_deflate(bytes(size))
        linked = sized_block(shader_program.GFX_MAGIC + bytes((size >> 1) - 4)) + sized_block(bytes(size >> 1))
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

def yaz0(b):
    """Yaz0 that writes each run of one byte as back-references of distance 1 (at most 0x111 bytes each) and the rest as literals"""
    out = bytearray(b'Yaz0' + len(b).to_bytes(4, 'big') + bytes(8)); i = 0
    while i < len(b):
        head = len(out); out.append(0)
        for bit in range(8):
            if i >= len(b): break
            run = 0
            while i and i + run < len(b) and run < 0x111 and b[i + run] == b[i - 1]: run += 1
            if run >= 0x12: out += bytes([0, 0, run - 0x12])
            elif run >= 3: out += bytes([(run - 2) << 4, 0])
            else: out[head] |= 0x80 >> bit; out.append(b[i]); run = 1
            i += run
    return bytes(out)


def fanout(member, n=8, pad=0):
    """A SARC whose n members all span the same bytes, then pad zero bytes"""
    head = 0x14 + 0xc + 16 * n + 8; doff = (head + 0xff) & ~0xff
    d = b'SARC' + struct.pack('<HHII', 0x14, 0xfeff, doff + len(member) + pad, doff) + bytes(4) + b'SFAT' + struct.pack('<HHI', 0xc, n, 0x65)
    d += struct.pack('<IIII', 0, 0, 0, len(member)) * n + b'SFNT' + struct.pack('<HH', 8, 0)
    return d + bytes(doff - len(d)) + member + bytes(pad)


class Nesting(unittest.TestCase):
    def scan(self, d):
        out = []
        with mock.patch.object(shader_blob, 'scan_blob', wraps=shader_blob.scan_blob) as calls: shader_blob.scan_blob(d, '/UI/EUde/race.sarc', out)
        return out, calls.call_count

    def test_compressed_member_is_not_overlap(self):
        # race.sarc's shape: one Yaz0 layout archive that expands about 9 times the file, its members as large as it; they added up to about 18 times the file
        inner = g.sarc([(b'shader.bnsh', g.bnsh(g.vs(15), g.ps(15)))] + [(b'lyt%d.bflyt' % i, bytes(0x4000)) for i in range(8)])
        packed = yaz0(inner)
        outer = g.sarc([(b'rc_L_Rank_00.szs', packed), (b'pad.bin', b'\1' * (len(inner) // 9 - len(packed)))])
        self.assertTrue(8 * len(outer) < len(inner) < 10 * len(outer))
        out, _ = self.scan(outer)
        self.assertEqual({w.split('#')[0] for w, *_ in out}, {'/UI/EUde/race.sarc/rc_L_Rank_00.szs/shader.bnsh'})

    def test_overlapping_members_are_stopped(self):
        d = (REPO / 'tools/fuzz/corpus/shader_split/sarc-fanout.bin').read_bytes()
        with self.assertRaisesRegex(SystemExit, r'members add up to more than 16 times the file \(members that overlap\)'): self.scan(d)

    def test_compressed_overlapping_members_are_stopped(self):
        # every level 8 members spanning one Yaz0 of the next, padded to expand far: 8^6 scans without the budgets
        d = bytes(0x4000)
        for _ in range(6): d = fanout(yaz0(d), pad=0x4000)
        calls = []
        with self.assertRaisesRegex(SystemExit, 'more than 16 times the file'):
            with mock.patch.object(shader_blob, 'scan_blob', wraps=shader_blob.scan_blob) as m:
                try: shader_blob.scan_blob(d, '/fanout', [])
                finally: calls.append(m.call_count)
        self.assertLess(calls[0], 200)

    def test_yaz0_groups_of_every_kind(self):
        r = random.Random(1)
        body, raw, ends = bytearray(), bytearray(), []
        for i in range(600):   # every group header, then random ones
            flags = i if i < 256 else r.randrange(256)
            if not raw: flags |= 0x80
            body.append(flags)
            for bit in range(7, -1, -1):
                if flags >> bit & 1: raw.append(r.randrange(256)); body.append(raw[-1]); continue
                far, n = r.randint(1, min(len(raw), 0x1000)), r.choice((3, 17, 18, 0x111))
                body += (far - 1 | (n - 2 << 12 if n < 18 else 0)).to_bytes(2, 'big') + (bytes([n - 18]) if n > 17 else b'')
                for _ in range(n): raw.append(raw[-far])
            ends.append(len(body))
        def packed(body, n): return b'Yaz0' + n.to_bytes(4, 'big') + bytes(8) + body
        self.assertEqual(decomp.yaz0(packed(body, len(raw))), raw)
        for n in (1, 7, len(raw) // 2, len(raw) - 5): self.assertEqual(decomp.yaz0(packed(body, n)), raw[:n])
        for end in (1, 40, ends[300], len(body) - 1):
            with self.assertRaisesRegex(ValueError, 'the Yaz0 stream ends at'): decomp.yaz0(packed(body[:end], len(raw)))
        with self.assertRaisesRegex(ValueError, 'reaches 0x1 bytes before the start'): decomp.yaz0(packed(bytes(40), 0x4000))

    def test_yaz0_expansion_is_charged_before_it_is_decoded(self):
        # one member, no overlap, that expands about 87 times: the second budget stops it from its header, without decoding it
        d = g.sarc([(b'bomb.szs', yaz0(bytes(4 << 20)))])
        with mock.patch.object(shader_blob, 'yaz0', wraps=decomp.yaz0) as dec, self.assertRaisesRegex(SystemExit, 'Yaz0 archive members expand to more than 16 times the file'):
            shader_blob.scan_blob(d, '/bomb.sarc', [])
        self.assertEqual(dec.call_count, 0)


class MemberNames(unittest.TestCase):
    def test_names_and_time(self):
        members = [(b'tex%04d.bntx' % i, bytes(0x4000)) for i in range(800)]
        archive = g.sarc(members)   # built outside the timing: only the member reading is measured (about 1 ms here, 47 s with the per-member split)
        t = time.monotonic(); got = list(sarc.sarc_members(archive)); took = time.monotonic() - t
        self.assertEqual(got, [(n.decode(), m) for n, m in members])
        self.assertLess(took, 1.0)


if __name__ == '__main__':
    unittest.main()
