"""A specialization number belongs to one variant in one cache file."""
import struct
import unittest

from test_split_pieces import g, scan, words


def frame(key, stage, change=0):
    ctl, code = stage
    data = bytes.fromhex('91688619') + bytes(64) + words(80 + len(ctl) + len(code)) + bytes(8) + ctl + code
    packed = g.zstd.compress(data)
    return words(key, len(packed), 1, len(data) + change) + packed + bytes(-len(packed) % 4)


def variant(*frames):
    return b'GRSC' + words(2) + b'NVNC' + words(2) + b''.join(frames)


def cache(*parts):
    return b'GDSC' + words(4, len(parts)) + b''.join(words(len(p)) + p for p in parts)


def pack(*caches):
    table = bytearray(words(len(caches)))
    data = bytearray(112)
    for j, blob in enumerate(caches):
        name = f'res://.godot/shader_cache/{j}.nvn.cache\0'.encode()
        table += words(len(name)) + name + struct.pack('<QQ16xI', len(data) - 112, len(blob), 0)
        data += blob
    data[:40] = b'GDPC' + words(3, 4, 6, 2, 2) + struct.pack('<QQ', 112, len(data))
    return bytes(data + table)


class Pck(unittest.TestCase):
    vs, ps, vs2, ps2 = (g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 31))

    def check(self, data, stages, indices, issue=False):
        actual, pairs, _, log = scan(data)
        keys = [g.shader_program.skey(*v) for v in stages]
        self.assertEqual(list(actual.items()), list(zip(keys, stages)))
        self.assertEqual(pairs, {(keys[a], keys[b]) for a, b in indices})
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('objects.bin', log)

    def test_reordered(self):
        stages = self.vs, self.vs2, self.ps2, self.ps
        body = variant(*(frame(i, s) for i, s in zip((9, 7, 7, 9), stages)))
        self.check(pack(cache(b'', body)), stages, [(0, 3), (1, 2)])

    def test_local_scope(self):
        stages = self.vs, self.ps, self.vs2, self.ps2
        separate = [variant(frame(1, s)) for s in stages]
        self.check(pack(cache(*separate[:2]), cache(separate[2]), cache(separate[3])), stages, [])

    def test_ambiguous(self):
        stages = self.vs, self.vs2, self.ps
        self.check(pack(cache(variant(*(frame(8, s) for s in stages)))), stages, [], True)

    def test_bad_span_keeps_independent_stages(self):
        stages = self.vs, self.ps
        for change in (0, 1):
            data = pack(cache(variant(frame(3, self.vs, change), frame(3, self.ps))))
            if not change: data = data[:-28] + struct.pack('<Q', len(data)) + data[-20:]
            self.check(data, stages, [], True)


if __name__ == '__main__':
    unittest.main()
