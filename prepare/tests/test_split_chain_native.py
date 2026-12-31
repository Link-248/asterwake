"""The optional length search can reject a buffer only when the portable readers reject it too."""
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

import test_split_pieces as p
import piece_lengths
import raw_pieces
import shader_containers
import shader_generic
import unmarked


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
            data = b'\xff' * (unmarked.BACK - n - 4) + p.words(8) + first + p.words(2) + b'ef'
            with self.subTest(bytes_in_prefix=n): self.assertTrue(self.same(data))

    def test_plain_block_larger_than_raw_limit(self):
        for n in ((4 << 20) + 1, 24 << 20):
            data = bytearray(n + 10)
            data[:8] = p.words(n) + raw_pieces.GLSLC
            data[n + 4:] = p.words(2) + b'ef'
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

    def test_unaligned_tables_and_runs(self):
        rng = random.Random(51)
        parts = [raw_pieces.GLSLC[:1], raw_pieces.GLSLC[1:] + b'z' * 70, rng.randbytes(321)]
        for layout, encode in (('size', p.deflate), ('both', p.deflate), ('reverse', p.block), ('table', p.block),
                               ('table', p.g.zstd.compress), ('size', bytes), ('both', bytes)):
            body = p.chunks(parts, encode, layout)[2048:]
            for i in range(32):
                with self.subTest(layout=layout, encode=encode, offset=i):
                    data = rng.randbytes(i) + body
                    self.assertTrue(self.same(data))
                    self.same(data[:-1])
                    self.same(data + b'\xff')

    def test_small_words_and_more_hits_than_the_fast_path_keeps(self):
        rng = random.Random(112)
        for n in range(180):
            self.same(p.words(*rng.choices((0, 0, 1, 2, 3, 4, 11, 66, 200, 1024), k=n)) + rng.randbytes(n % 5))
        d = raw_pieces.GLSLC * 300 + p.words(8) + raw_pieces.GLSLC * 2 + p.words(8) + b'abcdefgh'
        self.assertTrue(self.same(d))


if __name__ == '__main__':
    unittest.main()
