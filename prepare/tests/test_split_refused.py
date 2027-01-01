"""A rejected directory is never a licence to join unrelated pieces."""
import unittest

from test_split_cache_blocks import cache, rec
import split_samples as g
from split_samples import chunks, program, scan, words


class Refused(unittest.TestCase):
    stages = [g.nvn1('vs', 65), g.nvn1('ps', 66)]

    def test_independent_frames(self):
        source = program(self.stages)
        raw = chunks([source[:320], source[320:]], g.zstd.compress, 'fzlc')
        found, pairs, extra, log = scan(raw[:20] + words(37) + raw[24:])
        keys = [g.shader_program.skey(*stage) for stage in self.stages]
        self.assertEqual(list(found.items()), list(zip(keys, self.stages)))
        self.assertEqual(pairs, {tuple(keys)})
        self.assertEqual(extra[0], 'unreadable')
        self.assertIn('wrong piece end', log)
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_wrong_end_with_gap(self):
        first, second = program(self.stages), program(self.stages[1:])
        raw = chunks([first[:2100], first[2100:] + second], g.zstd.compress, 'fzlc')
        end = int.from_bytes(raw[20:24], 'little')
        data = raw[:20] + words(end + 16) + raw[24:end] + bytes(16) + raw[end:]
        found, pairs, extra, log = scan(data)
        self.assertEqual(list(found.values()), self.stages[1:], log)
        self.assertFalse(pairs)
        self.assertEqual(extra[0], 'unreadable')
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_truncated_stream_with_complete_neighbour(self):
        first, second = self.stages
        data = cache(bytes(32768 - len(rec(first))) + rec(first) + rec(second))[:-2]
        found, pairs, extra, log = scan(data, rel='startupshadercache.nx')
        self.assertEqual(list(found.values()), [first])
        self.assertFalse(pairs)
        self.assertEqual(extra[0], 'unreadable')
        self.assertEqual(log.count('[RED]'), 1, log)
