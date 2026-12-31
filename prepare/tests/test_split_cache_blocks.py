"""The frame boundary can land anywhere inside a code-first record."""
import unittest
import zlib

from test_split_pieces import g, scan, words


def rec(stage):
    ctl, code = stage
    return words(len(ctl), len(code), 0, 0) + code + ctl


def cache(data, version=13, delta=0):
    parts = [data[a:a + 32768] for a in range(0, len(data), 32768)]
    out = bytearray(words(version, len(parts)))
    for part in parts:
        block = zlib.compress(part)
        out += words(len(block))
        if version == 28: out += words(len(part) + delta)
        out += block
    return bytes(out)


class CacheBlocks(unittest.TestCase):
    stages = (g.nvn1('vs', 85), g.nvn1('ps', 86), g.nvn1('gs', 87))
    payload = b''.join(map(rec, stages))

    def check(self, data, stages, issue=False):
        found, pairs, _, log = scan(data, rel='startupshadercache.nx')
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)))
        self.assertEqual(pairs, set())
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('startupshadercache.nx', log)

    def test_cut(self):
        for version in (13, 28):
            for cut in (1, 16, 17, 128, 275, len(rec(self.stages[0]))):
                with self.subTest(version=version, cut=cut):
                    self.check(cache(bytes(32768 - cut) + self.payload, version), self.stages)

    def test_many_blocks(self):
        stage = g.nvn1('vs', 88, 140000)
        self.check(cache(rec(stage) + self.payload), (stage, *self.stages))

    def test_inconsistent_lengths(self):
        # The stream itself is complete even if the cache header understates its length.
        self.check(cache(self.payload, 28, -1), self.stages, True)
        self.check(cache(self.payload)[:-1], (), True)
        self.check(cache(rec(self.stages[0])[:-1]), (), True)
        self.check(cache(words(2200) + self.payload[4:]), self.stages[1:], True)

    def test_non_cache(self):
        for head in (words(28, 1), words(13, 0), words(24, 1)):
            self.check(head + b''.join(self.stages[0]), self.stages[:1])


if __name__ == '__main__':
    unittest.main()
