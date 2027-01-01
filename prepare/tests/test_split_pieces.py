"""Programs across independently compressed blocks, through the whole file scan."""
import io
import mmap
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

import split_samples as g


import piece_lengths, raw_pieces, shader_containers, shader_generic, unmarked
from split_samples import block, chunks, deflate, program, scan, words


class Pieces(g.ScanCase):
    paired = True

    def setUp(self):
        self.stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 1)]
        self.first, self.second = program(self.stages[:2]), program(self.stages[2:])
        self.data = self.first + self.second
        self.keys = [g.shader_program.skey(*s) for s in self.stages]

    def exact(self, data):
        extra, _ = self.check(data, self.stages)
        self.assertFalse(extra)

    def test_frames(self):
        for encode in (zlib.compress, g.zstd.compress):
            for layout in ('direct', 'size', 'both', 'reverse', 'table'):
                for cut in (1, 3, 27, 660, 2680, len(self.first), len(self.first) + 290):
                    with self.subTest(encode=encode, layout=layout, cut=cut):
                        self.exact(chunks([self.data[:cut], self.data[cut:]], encode, layout))

    def test_no_join_over_unrelated_bytes(self):
        a, b = self.first[:2500], self.first[2500:]
        data = g.junk(400) + zlib.compress(a) + words(9, 11) + zlib.compress(b + self.second)
        found, pairs, _, log = scan(data)
        self.assertNotIn(self.keys[0], found)
        self.assertIn(tuple(self.keys[2:]), pairs)
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_partial_magic_after_complete_program(self):
        for n in (1, 2, 3):
            with self.subTest(n=n):
                cut = len(self.first) + n
                self.exact(chunks([self.data[:cut], self.data[cut:]], zlib.compress, 'direct'))

    def test_raw_chain_without_mapping(self):
        data = chunks([self.data[:3000], self.data[3000:]], deflate, 'both')
        with patch.object(g.scan_files, 'map_file', side_effect=OSError('no mapping')):
            found, pairs, extra, log = scan(data, rel='objects.pak')
        self.assertEqual(list(found), self.keys, log)
        self.assertEqual(list(found.values()), self.stages)
        self.assertEqual(pairs, {tuple(self.keys[:2]), tuple(self.keys[2:])})
        self.assertFalse(extra)

    def test_unmarked(self):
        for encode in (deflate, block):
            for layout in ('both', 'reverse', 'table'):
                with self.subTest(encode=encode, layout=layout):
                    self.exact(chunks([self.data[i:i + 3000] for i in range(0, len(self.data), 3000)], encode, layout))

    def test_unmarked_loose_control_span(self):
        stage = self.stages[1]
        data = b''.join(stage)
        for encode in (deflate, block):
            with self.subTest(encode=encode):
                found, pairs, extra, log = scan(chunks([data[:750], data[750:]], encode, 'both'))
                self.assertEqual(list(found), [self.keys[1]], log)
                self.assertEqual(list(found.values()), [stage])
                self.assertFalse(pairs or extra)

    def test_deflate_short_block_stops_at_its_own_end(self):
        for cuts in ((4, 4558), (3379, 3380)):
            with self.subTest(cuts=cuts):
                a, b = cuts
                self.exact(chunks([self.data[:a], self.data[a:b], self.data[b:]], deflate, 'both'))

    def test_table_with_plain_and_compressed_pieces(self):
        parts = [self.data[:50], self.data[50:2900], self.data[2900:8100], self.data[8100:]]
        for layout in ('table', 'fzlc'):
            with self.subTest(layout=layout):
                self.exact(chunks(parts, lambda b: b if b in parts[::2] else g.zstd.compress(b), layout))

    def test_plain_pieces_with_both_lengths(self):
        parts = [self.data[:660], self.data[660:5700], self.data[5700:]]
        self.exact(chunks(parts, bytes, 'both'))

    def test_split_first_magic(self):
        for encode, layout in ((bytes, 'both'), (bytes, 'size'), (deflate, 'size'), (deflate, 'direct')):
            for cut in (1, 2, 3):
                with self.subTest(encode=encode, layout=layout, cut=cut):
                    parts = [self.data[:cut], self.data[cut:]]
                    if layout == 'direct': self.exact(b''.join(map(encode, parts)))
                    else: self.exact(chunks(parts, encode, layout))

    def test_pieces_with_only_a_stored_length(self):
        parts = [self.data[:660], self.data[660:5700], self.data[5700:]]
        for encode in (bytes, deflate):
            with self.subTest(encode=encode):
                self.exact(chunks(parts, encode, 'size'))

    def test_consecutive_deflate(self):
        for cuts in ((660, 5700), (2286, 2288, 6000), (len(self.first),)):
            edges = (0, *cuts, len(self.data))
            parts = [self.data[a:b] for a, b in zip(edges, edges[1:])]
            with self.subTest(cuts=cuts):
                self.exact(b''.join(map(deflate, parts)))

    def test_control_first_without_compiler_header(self):
        for generation, make in (('1', g.nvn1), ('2', g.nvn2)):
            stage = make('ps', 5)
            data = b''.join(stage)
            for cut in (2, 42, len(stage[0]) - 2, len(stage[0]) + 180):
                with self.subTest(generation=generation, cut=cut):
                    found, pairs, extra, log = scan(chunks([data[:cut], data[cut:]], zlib.compress, 'size'), generation)
                    self.assertEqual(list(found), [g.shader_program.skey(*stage)], log)
                    self.assertEqual(list(found.values()), [stage])
                    self.assertFalse(pairs or extra)
                    self.assertNotIn('[RED]', log)

    def test_complete_frame_ending_in_first_byte_of_magic(self):
        stage = g.nvn1('vs', 0x91000000)
        data = chunks([b''.join(stage), b'other'], zlib.compress, 'direct')
        found, pairs, extra, log = scan(data)
        self.assertEqual(list(found.values()), [stage], log)
        self.assertFalse(pairs or extra)

    def test_fzlc_late_header(self):
        parts = [bytes(70000) + self.data[:400], self.data[400:6000], self.data[6000:]]
        self.exact(chunks(parts, g.zstd.compress, 'fzlc'))
        self.exact(b''.join(parts))

    def test_raw_size_before_literals(self):
        data = g.junk(400) + words(len(self.data)) + block(self.data)
        found, _, extra, log = scan(data)
        self.assertEqual(list(found), self.keys, log)
        self.assertEqual(list(found.values()), self.stages)
        self.assertFalse(extra)

    def test_wrong_table_end(self):
        data = bytearray(chunks([self.data[:400], self.data[400:]], g.zstd.compress, 'fzlc'))
        data[20:24] = words(35)
        extra, log = self.check(data, self.stages, issue=True)
        self.assertIn('wrong piece end', log)
        self.assertEqual(extra[0], 'unreadable')


class Chains(unittest.TestCase):
    def empty(self, data):
        stream = io.BytesIO(data)
        with patch.object(g.split_config, 'GENERIC', True), patch.object(g.split_config, 'COMMON', None), \
                patch.object(g.scan_files.os.path, 'getsize', return_value=len(data)):
            return g.scan_files.stream_empty(stream, stream.read(16), 'blob.pak')

    def test_no_header_checks_before_a_chain_reaches_eof(self):
        data = words(20, 28) * 1000 + b'\xff' * 200
        with patch.object(raw_pieces, 'maybe_deflate', return_value=False) as header:
            self.assertEqual(list(raw_pieces.candidates(data, unmarked.Budget())), [])
        self.assertEqual(header.call_count, 0)

    def test_single_plausible_word_cannot_force_a_whole_read(self):
        first = deflate(b'a' * 15)
        for head in (words(len(first)), words(len(first), 15), words(15, len(first))):
            with self.subTest(head=head):
                self.assertTrue(self.empty(b'\xfe' * 257 + head + first + b'\xfe' * 200000))

    def test_tiny_direct_frame_needs_a_continuation(self):
        # An opening brace and newline also spell a complete one-byte DEFLATE frame.
        self.assertTrue(self.empty(b'{\n    "records"' + b' ' * 100000))
        for n in (1, 2, 3):
            frame = deflate(raw_pieces.GLSLC[:n])
            rest = deflate(raw_pieces.GLSLC[n:] + bytes(range(128)))
            with self.subTest(length=n):
                self.assertIn(0, unmarked.offsets(frame + rest))
                self.assertIn(0, unmarked.offsets(frame + deflate(b'') + rest))
                self.assertFalse(self.empty(frame + rest))

    def test_follow_lengths_beyond_the_prefix(self):
        # A stored deflate block followed by a fixed Huffman block in one stream.
        large = 65535
        first = b'\x00\xff\xff\x00\x00' + b'A' * large + deflate(b'bc')
        second = deflate(b'xyz')
        for header in (lambda b, n: words(len(b)), lambda b, n: words(len(b), n), lambda b, n: words(n, len(b))):
            data = b'\xfe' * 257 + header(first, large + 2) + first + header(second, 3) + second
            with self.subTest(header=header(first, large + 2)):
                self.assertFalse(self.empty(data))
                self.assertTrue(self.empty(data + b'\xfe'))
                self.assertTrue(self.empty(data[:-1]))

    def test_table_with_data_past_the_prefix(self):
        a, b = b'A' * unmarked.BACK, deflate(b'B' * 300)
        data = b'\xfe' * 211 + words(2, len(a), len(a), len(b), 300) + a + b
        self.assertFalse(self.empty(data))
        self.assertTrue(self.empty(data + b'\xfe'))

    def test_seeks_do_not_move_the_next_scan_window(self):
        first = b'\x00\xff\xff\x00\x00' + b'A' * 65535 + deflate(b'bc')
        second = deflate(b'xyz')
        data = words(len(first)) + first + words(len(second)) + second
        for extra in (b'', b'!'):
            with self.subTest(extra=extra):
                stream = io.BytesIO(data + extra)
                prefix = stream.read(unmarked.BACK)
                self.assertEqual(raw_pieces.possible(prefix, len(data + extra), stream), not extra)
                self.assertEqual(stream.tell(), len(prefix))

    def test_lengths_behind_dense_numbers(self):
        first = deflate(raw_pieces.GLSLC[:1])
        rest = deflate(raw_pieces.GLSLC[1:] + b'A' * 300)
        data = words(20, 28) * 4000 + words(1, len(first)) + first + words(303, len(rest)) + rest
        stream = io.BytesIO(data)
        self.assertTrue(raw_pieces.possible(stream.read(unmarked.BACK), len(data), stream))

    def test_split_plain_marker_without_a_contiguous_literal(self):
        rest = raw_pieces.GLSLC[1:] + b'\xfe' * 90000
        for header in (words, lambda n: words(n, n)):
            data = b'\xfe' * 255 + header(1) + raw_pieces.GLSLC[:1] + header(len(rest)) + rest
            with self.subTest(stride=len(header(1))):
                self.assertFalse(self.empty(data))
                self.assertTrue(self.empty(data[:-1]))


@unittest.skipUnless(sys.platform == 'darwin', 'requires a Mac')
class HostChains(unittest.TestCase):
    def setUp(self):
        self.addCleanup(piece_lengths.native.cache_clear)
        piece_lengths.native.cache_clear()

    def test_source_checkout_uses_filter_once(self):
        try:
            subprocess.run(['/usr/bin/xcode-select', '-p'], capture_output=True, timeout=5, check=True)
        except (OSError, subprocess.SubprocessError):
            self.skipTest('requires developer tools')
        with patch.dict(os.environ):
            os.environ.pop('DM_AES_LIB', None)
            function = piece_lengths.native()
            self.assertIsNotNone(function)
            self.assertIs(function, piece_lengths.native())

    def test_missing_override_uses_portable_reader(self):
        with patch.dict(os.environ, DM_AES_LIB='/missing/lengths.dylib'):
            self.assertIsNone(piece_lengths.native())

    def test_no_developer_tools_uses_portable_reader(self):
        with patch.dict(os.environ), patch('subprocess.run', side_effect=OSError('no developer tools')):
            os.environ.pop('DM_AES_LIB', None)
            self.assertIsNone(piece_lengths.native())


def ranges(d):
    return (raw_pieces.framed_or_plain(d),
            list(raw_pieces.candidates(d, unmarked.Budget())))


@unittest.skipUnless(sys.byteorder == 'little' and sys.platform in ('darwin', 'linux') and shutil.which('cc'), 'requires cc')
class NativeChains(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if sys.platform == 'darwin':
            try:
                subprocess.run(['/usr/bin/xcode-select', '-p'], capture_output=True, timeout=5, check=True)
            except (OSError, subprocess.SubprocessError):
                raise unittest.SkipTest('requires developer tools') from None
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        lib = Path(tmp.name) / 'pieces.so'
        src = Path(piece_lengths.__file__).with_suffix('.c')
        subprocess.run(['cc', '-dynamiclib' if sys.platform == 'darwin' else '-shared',
                        '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror', '-o', lib, src], check=True)
        env = patch.dict(os.environ, DM_AES_LIB=str(lib))
        env.start()
        cls.addClassCleanup(env.stop)
        piece_lengths.native.cache_clear()
        cls.addClassCleanup(piece_lengths.native.cache_clear)
        if piece_lengths.native() is None: raise AssertionError('missing native length filter')

    def same(self, data):
        with patch.object(piece_lengths, 'native', return_value=None):
            expected = ranges(data)
        self.assertEqual(ranges(data), expected)
        return any(expected)

    def test_literal_straddles_search_boundary(self):
        first = raw_pieces.GLSLC + b'abcd'
        for n in (1, 2, 3, 4):
            data = b'\xff' * (unmarked.BACK - n - 4) + words(8) + first + words(2) + b'ef'
            with self.subTest(bytes_in_prefix=n): self.assertTrue(self.same(data))

    def test_plain_block_larger_than_raw_limit(self):
        for n in ((4 << 20) + 1, 24 << 20):
            data = bytearray(n + 10)
            data[:8] = words(n) + raw_pieces.GLSLC
            data[n + 4:] = words(2) + b'ef'
            with self.subTest(length=n): self.assertTrue(self.same(data))
            del data

    def test_read_only_mapping_uses_filter_and_releases_view(self):
        with tempfile.TemporaryFile() as f:
            f.write(b'\xff' * unmarked.BACK)
            f.flush()
            with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as mapping:
                self.assertFalse(piece_lengths.Source(mapping).possible(raw_pieces.GLSLC, unmarked.BACK))
                self.assertFalse(self.same(mapping))

    def test_single_search_for_both_readers(self):
        data = b'\xff' * unmarked.BACK
        with patch.object(piece_lengths, 'search', wraps=piece_lengths.search) as search:
            with unmarked.Budget() as budget:
                self.assertIs(shader_containers.chunked(data, 'file', None), NotImplemented)
                self.assertFalse(list(raw_pieces.candidates(data, budget)))
                self.assertEqual(search.call_count, 1)
            self.assertFalse(list(raw_pieces.candidates(data, budget)))
            self.assertEqual(search.call_count, 2)

    def test_frame_search_covers_window_boundaries_and_falls_back_on_overflow(self):
        frames = (b'\x28\xb5\x2f\xfd', b'\x04\x22\x4d\x18', b'\x1f\x8b\x08',
                  b'x\x01', b'x\x5e', b'x\x9c', b'x\xda')
        inputs = [b'\xff' * pre + magic[:n] for magic in frames for pre in range(32) for n in range(1, len(magic) + 1)]
        inputs += [b''.join(frames) * 70, random.Random(37).randbytes(32000)]
        for data in inputs:
            windows = [(0, len(data) - 1), (len(data) - 1, len(data))]
            with patch.object(shader_generic, 'search_windows', return_value=windows):
                with patch.object(piece_lengths, 'native', return_value=None):
                    expected = list(shader_generic.gen_stream_starts(data))
                self.assertEqual(list(shader_generic.gen_stream_starts(data)), expected)
        with patch.object(shader_generic.heapq, 'merge', wraps=shader_generic.heapq.merge) as merge:
            self.assertEqual(len(list(shader_generic.gen_stream_starts(b''.join(frames)))), len(frames))
            self.assertFalse(merge.called)

    def test_sparse_streams_do_not_search_an_entire_file_twice(self):
        # About one chance zlib prefix per 16 KiB. More than the native result
        # array in total, with unaligned frame signatures among them.
        data = bytearray(8 << 20)
        for i in range(0, len(data), 16384):
            data[i + 5:i + 7] = b'x\xda'
        for i in range(1, 4):
            pos = (i << 21) - i
            data[pos:pos + 4] = b'\x28\xb5\x2f\xfd'
        expected = sorted(m.start() for rx in shader_generic.GEN_STREAMS for m in rx.finditer(data))
        with patch.object(shader_generic.heapq, 'merge', wraps=shader_generic.heapq.merge) as merge:
            self.assertEqual(list(shader_generic.gen_stream_starts(data)), expected)
            self.assertFalse(merge.called)

    def test_dense_streams_continue_without_skips_or_duplicates(self):
        markers = (b'x\x01', b'\x04\x22\x4d\x18', b'\x1f\x8b\x08', b'\x28\xb5\x2f\xfd')
        for count in (255, 256, 257, 512, 513, 2049):
            data = b''.join(markers[i % 4] for i in range(count))
            with patch.object(piece_lengths, 'native', return_value=None):
                expected = list(shader_generic.gen_stream_starts(data))
            with patch.object(shader_generic.heapq, 'merge', wraps=shader_generic.heapq.merge) as merge:
                self.assertEqual(list(shader_generic.gen_stream_starts(data)), expected)
                self.assertFalse(merge.called)

    def test_native_search_stops_after_the_first_batch(self):
        data = b'x\x9c' * 513
        # The portable reader must resume at the first unsearched byte, even
        # if the helper disappears between batches or an old one reports -1.
        original = piece_lengths.search
        def first(find, data, start, *args):
            return original(find, data, start, *args) if start == 0 else -1
        with patch.object(piece_lengths, 'search', side_effect=first) as call:
            self.assertEqual(list(shader_generic.gen_stream_starts(data)), list(range(0, len(data), 2)))
            self.assertEqual([item.args[2] for item in call.call_args_list], [0, 511])

    def test_unaligned_tables_and_runs(self):
        rng = random.Random(51)
        parts = [raw_pieces.GLSLC[:1], raw_pieces.GLSLC[1:] + b'z' * 70, rng.randbytes(321)]
        for layout, encode in (('size', deflate), ('both', deflate), ('reverse', block), ('table', block),
                               ('table', g.zstd.compress), ('size', bytes), ('both', bytes)):
            body = chunks(parts, encode, layout)[2048:]
            for i in range(32):
                with self.subTest(layout=layout, encode=encode, offset=i):
                    data = rng.randbytes(i) + body
                    self.assertTrue(self.same(data))
                    self.same(data[:-1])
                    self.same(data + b'\xff')

    def test_small_words_and_more_hits_than_the_fast_path_keeps(self):
        rng = random.Random(112)
        for n in range(180):
            self.same(words(*rng.choices((0, 0, 1, 2, 3, 4, 11, 66, 200, 1024), k=n)) + rng.randbytes(n % 5))
        d = raw_pieces.GLSLC * 300 + words(8) + raw_pieces.GLSLC * 2 + words(8) + b'abcdefgh'
        self.assertTrue(self.same(d))


if __name__ == '__main__':
    unittest.main()
