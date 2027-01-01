"""The material program offsets are relative to the body following the resource header."""
import struct
import unittest

import split_samples as g
from split_samples import block, words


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


class Rpkg(g.ScanCase):
    vertex = g.nvn2('vs', 15, 256, 224)
    pixel = g.nvn2('ps', 17, 256, 224)
    generation = '2'

    def test_stored_and_lz4(self):
        self.check(archive([(mate(self.vertex), False), (mate(self.pixel), True)]), [self.vertex, self.pixel])

    def test_index_and_program_lengths(self):
        entries = [(mate(self.pixel), True)]
        for delta in (-1, 1):
            self.check(archive(entries, delta), [], True)
            self.check(archive([(mate(self.vertex, delta), True), *entries]), [self.pixel], True)


if __name__ == '__main__':
    unittest.main()
