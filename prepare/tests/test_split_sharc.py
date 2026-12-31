"""Read the metadata, shader and hierarchy tables before decoding an indexed LZMA member."""
import lzma
import struct
import unittest

from test_split_pieces import g, program, scan, words


def compress(data):
    spec = dict(id=lzma.FILTER_LZMA1, dict_size=65536, lc=3, lp=0, pb=2)
    return b'\x5d' + words(65536) + lzma.compress(data, format=lzma.FORMAT_RAW, filters=[spec])


def archive(*members):
    head = b'RAHS' + words(11, 0, 0, 44, 1, len(members), 1, 0, 0, 0)
    table = struct.pack('<IH18x', 3, 2)
    table += b''.join(words(len(d), 1, 2, 0, 0, 0, 0, 1) for d in members)
    data = b''.join(d + bytes(37) + b'\0\3one' for d in members)
    return head + table + bytes(20) + bytes(13) + data


class Sharc(unittest.TestCase):
    stages = (g.nvn1('vs', 64), g.nvn1('ps', 65))
    output = program(stages)

    def check(self, data, stages, issue=False):
        found, pairs, _, log = scan(data)
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)))
        self.assertEqual(pairs, {tuple(keys)} if keys else set())
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('objects.bin', log)

    def test_with_and_without_end_marker(self):
        for n in (0, 4):
            data = compress(self.output)
            self.check(archive(data[:len(data) - n]), self.stages)

    def test_bad_index(self):
        good = compress(self.output)
        data = archive(good)
        for bad in (data[:-1], data[:43], data[:20] + words(0xffffffff) + data[24:]):
            self.check(bad, (), True)

    def test_bad_member(self):
        for bad in (b'\xff' + bytes(20), compress(self.output[:-16]), compress(b'unrelated')):
            self.check(archive(bad, compress(self.output)), self.stages, True)


if __name__ == '__main__':
    unittest.main()
