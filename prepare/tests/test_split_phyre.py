"""Phyre instance lists can put the control blob before each code area."""
import struct
import unittest
from unittest.mock import patch

from test_split_legacy import stage
from test_split_pieces import g, scan, words
import unmarked


def cluster(lists):
    classes, strings, entries, body = (bytearray() for _ in range(4))
    for cid, (kind, items) in enumerate(lists, 1):
        stride = 23 + cid
        classes += words(0, stride | 1 << 28, len(strings)) + bytes(24)
        strings += b'PShader' + kind + b'Program\0'
        objects, data = bytearray(), bytearray()
        for ctl, code in items:
            objects += (words(len(ctl)) + b'\0' + words(len(code))).ljust(stride, b'\0')
            for blob in (ctl, code): data += blob + bytes(-len(blob) % 16)
        entries += words(cid, len(items), len(objects + data), len(objects), len(data)) + bytes(16)
        body += objects + data
    ns = words(0x01020304, 0, 2, len(lists), 1, len(strings)) + bytes(16) + classes + bytes(24) + strings
    head = b'RYHP' + words(92, len(ns)) + b' NVN' + words(len(lists))
    return bytes(head.ljust(92, b'\0') + ns + entries + body)


def shaders():
    a, b = stage('vs', 52, 259), stage('ps', 53)
    ctl, _ = stage('cs', 54, 64)
    return a, b, (ctl, bytes(range(64)))


def package():
    a, b, c = shaders()
    return cluster([(b'Vertex', [(a[0] + bytes(33), a[1])]), (b'Fragment', [b])]) + cluster([(b'Compute', [c])])


class Clusters(unittest.TestCase):
    def check(self, data, stages, bad=False):
        found, pairs, extra, log = scan(data)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages], log)
        self.assertEqual(list(found.values()), list(stages))
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(bad), log)
        if bad:
            self.assertIn('objects.bin', log)
            self.assertEqual(extra[0], 'unreadable')

    def test_multiple_clusters_and_padding(self):
        self.check(package(), shaders())
        self.assertEqual(scan(package(), '2'), ({}, set(), {}, ''))

    def test_same_stage_is_never_swapped(self):
        pair = [g.nvn1('vs', 22), g.nvn1('vs', 23)]
        self.check(cluster([(b'Vertex', pair)]), pair)

    def test_bad_stage_preserves_other_lists(self):
        a, b, (ctl, code) = shaders()
        for bad in [b, (ctl[:0x748] + bytes(12) + ctl[0x754:], code)]:
            self.check(cluster([(b'Vertex', [a]), (b'Compute', [bad]), (b'Fragment', [b])]), [a, b], True)

    def test_malformed_directory_and_blobs(self):
        data = cluster([(b'Vertex', [shaders()[0]])])
        ilist = 92 + struct.unpack_from('<I', data, 8)[0]
        for at in (4, 8, 16, 100, 104, 112, 136, 140, ilist, ilist + 8, ilist + 12, ilist + 16, ilist + 36, ilist + 41):
            with self.subTest(at=at):
                self.check(data[:at] + words(0xffffffff) + data[at + 4:], [], True)
        self.check(data[:-1], [], True)
        with patch.object(unmarked, 'FILE_RECORD_BYTES', 2048):
            self.check(data, [], True)

    def test_original_code_first(self):
        a = g.nvn1('vs', 22)
        self.check(b'RYHP' + bytes(20) + a[1] + a[0], [a])
        self.check(cluster([(b'Effect', [(a[1], a[0])])]), [a])
        self.check(cluster([(b'Vertex', [(a[1], a[0])])]), [a])
