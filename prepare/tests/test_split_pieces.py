"""Programs across independently compressed blocks, through the whole file scan."""
import unittest
from unittest.mock import patch
import zlib

import split_samples as g


from split_samples import block, chunks, deflate, program, scan, words


class Pieces(unittest.TestCase):
    def setUp(self):
        self.stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 1)]
        self.first, self.second = program(self.stages[:2]), program(self.stages[2:])
        self.data = self.first + self.second
        self.keys = [g.shader_program.skey(*s) for s in self.stages]

    def exact(self, data):
        found, pairs, extra, log = scan(data)
        self.assertEqual(list(found), self.keys, log)
        self.assertEqual(list(found.values()), self.stages)
        self.assertEqual(pairs, {tuple(self.keys[:2]), tuple(self.keys[2:])})
        self.assertFalse(extra)
        self.assertNotIn('[RED]', log)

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
        found, pairs, extra, log = scan(data)
        self.assertEqual(list(found.items()), list(zip(self.keys, self.stages)))
        self.assertEqual(pairs, {tuple(self.keys[:2]), tuple(self.keys[2:])})
        self.assertIn('wrong piece end', log)
        self.assertEqual(extra[0], 'unreadable')
        self.assertEqual(log.count('[RED]'), 1, log)
        self.assertIn('objects.bin', log)
