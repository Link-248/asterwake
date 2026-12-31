"""A bounded asset directory can occur between two data ranges."""
import struct
import unittest
import zlib

from test_split_pieces import block, g, program, scan, words


def check(data):
    value = 2166136261
    for byte in data: value = (value ^ byte) * 16777619 % (1 << 32)
    return words(value)


def asset(stages):
    data = program(stages)
    return words(1, len(data), 0, len(data), 0, len(data) - 16) + data


def archive(items, split=1, delta=0):
    entries, data = bytearray(), bytearray()
    index = 60
    for i, (raw, codec) in enumerate(items):
        payload = {0: bytes, 1: zlib.compress, 5: block}[codec](raw)
        start = 60 + len(data)
        if i < split: index += len(payload)
        else: start += 22 * len(items)
        entries += b'x\0' + words(start + delta, len(raw), len(payload)) + check(raw) + struct.pack('<HH', 32, codec)
        data += payload
    h = b'FPUV' + words(7, index, len(items), len(entries)) + check(entries) + b'Switch'.ljust(32, b'\0')
    return h + check(h) + data[:index - 60] + entries + data[index - 60:]


class Apf(unittest.TestCase):
    stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 41)]

    def assert_scan(self, data, stages, issue=False):
        found, pairs, _, log = scan(data)
        keys = [g.shader_program.skey(*v) for v in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)))
        self.assertEqual(pairs, set(zip(keys[::2], keys[1::2])))
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('objects.bin', log)

    def test_mixed_and_amended(self):
        for codec in (0, 1, 5):
            data = archive([(asset(self.stages[:2]), codec), (asset(self.stages[2:]), 5)])
            with self.subTest(codec=codec): self.assert_scan(data, self.stages)

    def test_reject_bad_directory_before_decoding(self):
        items = [(asset(self.stages), 5)]
        data = archive(items)
        for bad in (data[:-1], data[:55] + b'x' + data[56:], data[:-1] + b'y', archive(items, delta=1)):
            with self.subTest(length=len(bad)): self.assert_scan(bad, [], True)

    def test_one_bad_member(self):
        data = bytearray(archive([(asset(self.stages[:2]), 0), (asset(self.stages[2:]), 5)]))
        data[60] ^= 1
        self.assert_scan(data, self.stages[2:], True)


if __name__ == '__main__':
    unittest.main()
