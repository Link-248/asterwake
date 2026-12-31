"""The material program offsets are relative to the body following the resource header."""
import struct
import unittest

from test_split_pieces import block, g, scan, words


def mate(stage, delta=0):
    ctl, code = stage
    header = words(len(code), len(ctl), 144 + len(code) + delta).ljust(144, b'\0')
    record = header + code + ctl
    table = words(0xf0f1f2f3, 0, 0, 0, 96, len(record)).ljust(80, b'\0')
    body = words(0, 0, 1, 16) + table + record
    return words(16, len(body), 0, 0) + body


def archive(entries, delta=0):
    index, meta, data = bytearray(), bytearray(), bytearray()
    for i, (raw, compressed) in enumerate(entries):
        payload = block(raw) if compressed else raw
        base = 25 + 48 * len(entries)
        index += struct.pack('<QQI', i, base + len(data) + delta, len(payload) if compressed else 0)
        meta += b'ETAM' + words(4, 0, len(raw), 0, 0, i)
        data += payload
    return b'2KPR\1' + bytes(8) + words(len(entries), len(index), len(meta)) + index + meta + data


class Rpkg(unittest.TestCase):
    vertex = g.nvn2('vs', 15, 256, 224)
    pixel = g.nvn2('ps', 17, 256, 224)

    def verify(self, data, stages, issue=False):
        found, pairs, _, log = scan(data, '2')
        self.assertEqual(list(found.items()), [(g.shader_program.skey(*v), v) for v in stages])
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('objects.bin', log)

    def test_stored_and_lz4(self):
        self.verify(archive([(mate(self.vertex), False), (mate(self.pixel), True)]), [self.vertex, self.pixel])

    def test_index_and_program_lengths(self):
        entries = [(mate(self.pixel), True)]
        for delta in (-1, 1):
            self.verify(archive(entries, delta), [], True)
            self.verify(archive([(mate(self.vertex, delta), True), *entries]), [self.pixel], True)


if __name__ == '__main__':
    unittest.main()
