"""Exact NVN2 records and their outer extents through the file scanner."""
import struct
import unittest
import zlib
from unittest.mock import patch

import split_samples as g
from split_samples import scan, words
import unmarked


def payload(stage, triples=2):
    ctl, code = stage
    return bytes(8) + words(len(code), len(ctl)) + bytes(28) + words(triples) + code + ctl + b'xyz' * triples


def static(records, version=5, count=None):
    n = len(records) if count is None else count
    if version == 8:
        return (b'cache' + b''.join(bytes(8) + words(len(r)) + r for r in records)
                + words(0, n, 0, 0) + b'RDHS' + words(8, 0, 0))
    return (b''.join(bytes(16) + words(len(r)) + r for r in records)
            + words(n) + bytes(range(16)) + b'RDHS' + words(5))


def material(records, version=5, offset=0):
    if version == 5:
        data = b''.join(bytes(8) + b'\1' + words(len(r), len(p)) + p for r, p in records)
        size = len(data) + offset
        return data + b'index' + struct.pack('<Q8xQ', size, size) + b'RDHS' + words(5)
    data = b''.join(bytes(16) + words(len(r)) + r for r in records)
    return data + b'index' + struct.pack('<8xQ24x', len(data) + offset) + b'RDHS' + words(10)


class Cache(unittest.TestCase):
    def setUp(self):
        self.stages = [g.nvn2(stage, tag) for tag, stage in enumerate(('vs', 'cs', 'ps'), 1)]
        self.records = [payload(s, n) for n, s in enumerate(self.stages)]
        self.packed = [(r, zlib.compress(r)) for r in self.records]

    def test_records(self):
        for data in (static(self.records), static(self.records, 8), material(self.packed), material(self.records, 10)):
            with self.subTest(footer=data[-16:]):
                found, pairs, extra, log = scan(data, '2')
                self.assertEqual(list(found), [g.shader_program.skey(*s) for s in self.stages], log)
                self.assertEqual(list(found.values()), self.stages)
                self.assertFalse(pairs or extra or log)
                self.assertEqual(scan(data, '1'), ({}, set(), {}, ''))

    def refuse(self, data):
        """The reader names the file and adds nothing. The general search may still find whole graphics programs, never the compute one"""
        found, _, extra, log = scan(data, '2')
        self.assertNotIn(self.stages[1], found.values())
        self.assertTrue(all(s in self.stages for s in found.values()))
        self.assertRegex(log.splitlines()[0], r'\[RED\] /objects\.bin.*RDHS')
        self.assertEqual(extra[0], 'unreadable')
        return list(found.values())

    def test_descriptor(self):
        raw = self.records[1]
        for at, bad in ((8, 1), (12, 0), (44, 0xffffffff), (48 + 512, 0), (48 + 512 + 0x30, 0),
                        (48 + 512 + 0x44, 1), (48 + 512 + 0x58, 0)):
            with self.subTest(at=at):
                self.refuse(static([raw[:at] + words(bad) + raw[at + 4:]]))
        for truncated in (b'', raw[:47], raw[:-1], raw + b'x'):
            self.refuse(material([self.records[0], truncated], 10))

    def test_a_damaged_record_costs_only_itself(self):
        raw = self.records[1]
        data = static([self.records[0], raw[:12] + words(0) + raw[16:], self.records[-1]])
        self.assertEqual(self.refuse(data), [self.stages[0], self.stages[-1]])

    def test_index_and_count(self):
        for version in (5, 8):
            self.refuse(static(self.records, version, 1))
            self.refuse(static(self.records, version, 0xffffffff))
        for offset in (-1, 1, 6):
            self.refuse(material(self.packed, offset=offset))
            self.refuse(material(self.records, 10, offset))

    def test_compressed_extent(self):
        raw, packed = self.packed[1]
        for row in ((raw, packed[:-1]), (raw, packed + b'x'), (raw[:-1], packed), (raw, b'other')):
            self.refuse(material([row]))
        with patch.object(unmarked, 'STREAM_BYTES', len(raw) - 1):
            self.refuse(material([(raw, packed)]))

    def test_loose_compute_is_still_strict(self):
        ctl, code = self.stages[1]
        found, pairs, _, log = scan(b'unknown' + code + ctl + b'xyz', '2')
        self.assertFalse(found or pairs)
        self.assertIn('[RED]', log)

    def test_other_records_survive_stage_eight(self):
        ctl, code = self.stages[1]
        ray = ctl[:0x56] + b'\x08' + ctl[0x57:]
        data = static([self.records[0], payload((ray, code)), self.records[-1]])
        found, pairs, _, log = scan(data, '2')
        loose, _, _, loose_log = scan(code + ray, '2')
        self.assertEqual(list(found.values()), [self.stages[0], *loose.values(), self.stages[-1]], log)
        self.assertFalse(pairs)
        self.assertEqual('stage byte 8' in log, 'stage byte 8' in loose_log)


if __name__ == '__main__':
    unittest.main()
