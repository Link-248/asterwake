"""The next shader block starts on a 16-byte boundary inside one indexed member."""
import struct
import unittest
import zlib

from test_split_pieces import g, program, scan, words


def packed(data, stored=()):
    out = bytearray()
    for i, pos in enumerate(range(0, len(data), 16384)):
        part = data[pos:pos + 16384]
        block = part if i in stored else zlib.compress(part)
        out += words(len(block) + (0 if i in stored else 32768)) + block
        out += bytes(-len(out) % 16)
    return bytes(out)


def archive(*items):
    index, body = bytearray(), bytearray()
    for n, block, flags in items:
        index += struct.pack('<4Q', 256 + len(body), n, len(block), flags)
        body += block + bytes(-len(block) % 256)
    return (struct.pack('<8s3Q', b'b000', len(items), 256 + len(body), 256) + index).ljust(256, b'\0') + body


class Lnk(unittest.TestCase):
    stages = g.nvn1('vs', 42), g.nvn1('ps', 43)

    def check(self, data, stages, issue=False):
        found, pairs, _, log = scan(data, rel='index.lnk')
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)))
        self.assertEqual(pairs, {tuple(keys)} if keys else set())
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('index.lnk', log)

    def test_cut(self):
        for cut in (2, 55, 645, 2841):
            for stored in ((), (0,), (1,)):
                data = b'tdpack'.ljust(16384 - cut, b'.') + program(self.stages)
                with self.subTest(cut=cut, stored=stored):
                    self.check(archive((len(data), packed(data, stored), 1)), self.stages)

    def test_invalid_entry(self):
        data = b'_S2G3000' + program(self.stages)
        n = len(data)
        for bad in ((n, data, 2), (n + 3, packed(data), 1), (n, packed(data)[:-1], 1)):
            self.check(archive(bad, (n, data, 0)), self.stages, True)
        # Only the alignment padding is truncated. The independent output survives.
        self.check(archive((n, data, 0))[:-1], self.stages, True)


if __name__ == '__main__':
    unittest.main()
