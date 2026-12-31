"""Consecutive stored and zlib pieces have a type byte outside their contents."""
import hashlib
import struct
import unittest
import zlib

from test_split_pieces import g, scan, words


def record(stage):
    control, code = stage
    body = words(5, len(control), len(code) + 12, len(code), 4) + code + control
    return b'BTCDBTCD' + words(1, len(body), 36, 36, 36 + len(body), 0, 0) + body


def shader(stages):
    body = b''.join(map(record, stages))
    return b'SHADSHAD' + words(len(stages), 0xffffffff, 28, 28, 28 + len(body)) + body


def pack(data, n, digest=True):
    payload, table = bytearray(), bytearray()
    for i, pos in enumerate(range(0, len(data), n)):
        part = data[pos:pos + n]
        block = b'Z' + zlib.compress(part) if i % 2 else b'N' + part
        table += struct.pack('>II', len(block), len(part))
        table += hashlib.md5(block, usedforsecurity=False).digest() if digest else bytes(16)
        payload += block
    return b'BLTE' + struct.pack('>II', 12 + len(table), 0x0f000000 + len(table) // 24) + table + payload


class Blte(unittest.TestCase):
    stages = (g.nvn1('vs', 90), g.nvn1('ps', 91))
    data = shader(stages)

    def check(self, data, stages, error=False):
        found, pairs, _, log = scan(data)
        self.assertEqual(list(found.values()), list(stages))
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages])
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(error), log)
        if error: self.assertIn('objects.bin', log)

    def test_pieces(self):
        for n in (4, 64, 80, 88, 97, 856):
            with self.subTest(block=n): self.check(pack(self.data, n, n != 64), self.stages)

    def test_bad_directory(self):
        data = pack(self.data, 64)
        for bad in (data[:-1], data + b'x', data[:12] + bytes(4) + data[16:], data[:20] + bytes(8) + data[28:]):
            with self.subTest(size=len(bad)): self.check(bad, (), True)

    def test_damaged_record(self):
        self.check(pack(self.data[:68] + words(3000) + self.data[72:], 64), self.stages[1:], True)


if __name__ == '__main__':
    unittest.main()
