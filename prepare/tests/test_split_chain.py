"""An unmarked piece needs an exact chain, both in memory and behind a failed mapping."""
import io
import unittest
from unittest.mock import patch

import test_split_pieces as p
import raw_pieces
import unmarked


class Chains(unittest.TestCase):
    def empty(self, data):
        stream = io.BytesIO(data)
        with patch.object(p.g.split_config, 'GENERIC', True), patch.object(p.g.split_config, 'COMMON', None), \
                patch.object(p.g.scan_files.os.path, 'getsize', return_value=len(data)):
            return p.g.scan_files.stream_empty(stream, stream.read(16), 'blob.pak')

    def test_no_header_checks_before_a_chain_reaches_eof(self):
        data = p.words(20, 28) * 1000 + b'\xff' * 200
        with patch.object(raw_pieces, 'maybe_deflate', return_value=False) as header:
            self.assertEqual(list(raw_pieces.candidates(data, unmarked.Budget())), [])
        self.assertEqual(header.call_count, 0)

    def test_single_plausible_word_cannot_force_a_whole_read(self):
        first = p.deflate(b'a' * 15)
        for head in (p.words(len(first)), p.words(len(first), 15), p.words(15, len(first))):
            with self.subTest(head=head):
                self.assertTrue(self.empty(b'\xfe' * 257 + head + first + b'\xfe' * 200000))

    def test_tiny_direct_frame_needs_a_continuation(self):
        # An opening brace and newline also spell a complete one-byte DEFLATE frame.
        self.assertTrue(self.empty(b'{\n    "records"' + b' ' * 100000))
        for n in (1, 2, 3):
            frame = p.deflate(raw_pieces.GLSLC[:n])
            rest = p.deflate(raw_pieces.GLSLC[n:] + bytes(range(128)))
            with self.subTest(length=n):
                self.assertIn(0, unmarked.offsets(frame + rest))
                self.assertIn(0, unmarked.offsets(frame + p.deflate(b'') + rest))
                self.assertFalse(self.empty(frame + rest))

    def test_follow_lengths_beyond_the_prefix(self):
        # A stored deflate block followed by a fixed Huffman block in one stream.
        large = 65535
        first = b'\x00\xff\xff\x00\x00' + b'A' * large + p.deflate(b'bc')
        second = p.deflate(b'xyz')
        for words in (lambda b, n: p.words(len(b)), lambda b, n: p.words(len(b), n), lambda b, n: p.words(n, len(b))):
            data = b'\xfe' * 257 + words(first, large + 2) + first + words(second, 3) + second
            with self.subTest(header=words(first, large + 2)):
                self.assertFalse(self.empty(data))
                self.assertTrue(self.empty(data + b'\xfe'))
                self.assertTrue(self.empty(data[:-1]))

    def test_table_with_data_past_the_prefix(self):
        a, b = b'A' * unmarked.BACK, p.deflate(b'B' * 300)
        data = b'\xfe' * 211 + p.words(2, len(a), len(a), len(b), 300) + a + b
        self.assertFalse(self.empty(data))
        self.assertTrue(self.empty(data + b'\xfe'))

    def test_seeks_do_not_move_the_next_scan_window(self):
        first = b'\x00\xff\xff\x00\x00' + b'A' * 65535 + p.deflate(b'bc')
        second = p.deflate(b'xyz')
        data = p.words(len(first)) + first + p.words(len(second)) + second
        for extra in (b'', b'!'):
            with self.subTest(extra=extra):
                stream = io.BytesIO(data + extra)
                prefix = stream.read(unmarked.BACK)
                self.assertEqual(raw_pieces.possible(prefix, len(data + extra), stream), not extra)
                self.assertEqual(stream.tell(), len(prefix))

    def test_lengths_behind_dense_numbers(self):
        first = p.deflate(raw_pieces.GLSLC[:1])
        rest = p.deflate(raw_pieces.GLSLC[1:] + b'A' * 300)
        data = p.words(20, 28) * 4000 + p.words(1, len(first)) + first + p.words(303, len(rest)) + rest
        stream = io.BytesIO(data)
        self.assertTrue(raw_pieces.possible(stream.read(unmarked.BACK), len(data), stream))

    def test_split_plain_marker_without_a_contiguous_literal(self):
        rest = raw_pieces.GLSLC[1:] + b'\xfe' * 90000
        for words in (p.words, lambda n: p.words(n, n)):
            data = b'\xfe' * 255 + words(1) + raw_pieces.GLSLC[:1] + words(len(rest)) + rest
            with self.subTest(stride=len(words(1))):
                self.assertFalse(self.empty(data))
                self.assertTrue(self.empty(data[:-1]))


if __name__ == '__main__':
    unittest.main()
