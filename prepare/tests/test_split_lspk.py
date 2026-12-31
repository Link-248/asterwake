"""The inner stage table owns pairs. The outer file table owns the compressed bytes."""
import struct
import unittest
import zlib

from test_split_pieces import block, g, program, scan, words


def bshd(stages, compressed=True, delta=0):
    data = bytearray(b'\xff' * 4 + bytes((1, len(stages))))
    offset = 6 + 9 * len(stages)
    body = bytearray()
    for tag, stage in stages:
        part = program([stage])
        data += struct.pack('<BII', tag, offset + len(body) + delta, len(part))
        body += part
    data.extend(body)
    return struct.pack('>I', len(data) | (int(compressed) << 31)) + (zlib.compress(data) if compressed else data)


def package(entries):
    body, table = bytearray(), bytearray()
    for i, (raw, method) in enumerate(entries):
        stored = (bytes, zlib.compress, block)[method](raw)
        table += f'{i}.bshd'.encode().ljust(256, b'\0') + words(len(body), len(stored), len(raw) if method else 0, 0, method, 0)
        body += stored
    packed = words(len(entries)) + block(bytes(table))
    return bytes(body) + packed + words(13, len(body), len(packed), 0x20001) + bytes(16) + words(40) + b'LSPK'


class Package(unittest.TestCase):
    stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 101)]

    def verify(self, data, stages, issue=False):
        found, pairs, _, log = scan(data, rel='archive.pak')
        keys = [g.shader_program.skey(*v) for v in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)))
        self.assertEqual(pairs, set(zip(keys[::2], keys[1::2])))
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('archive.pak', log)

    def test_pairs_with_independent_codecs(self):
        for method in (0, 1, 2):
            entries = [(bshd(list(zip([1, 3], self.stages[i:i + 2])), not i), method) for i in (0, 2)]
            with self.subTest(method=method): self.verify(package(entries), self.stages)

    def test_wrong_stage_and_bad_range_leave_neighbour(self):
        for tag, delta in [(3, 0), (1, 1), (1, -1)]:
            bad = bshd([(tag, self.stages[0])], delta=delta)
            good = bshd([(1, self.stages[2]), (3, self.stages[3])])
            self.verify(package([(bad, 2), (good, 2)]), self.stages[2:], True)

    def test_bad_table_offset(self):
        data = package([(bshd([(1, self.stages[0])]), 2)])
        self.verify(data[:-36] + words(len(data)) + data[-32:], self.stages[:1], True)   # the ordinary search finds it without the table


if __name__ == '__main__':
    unittest.main()
