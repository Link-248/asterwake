"""An indexed LZ4 block. Stage links belong to one member only."""
import tracemalloc
import unittest
from unittest.mock import patch
import zlib

import split_samples as g
from split_samples import block, scan, words
import unmarked


def member(stages):
    return b''.join(ctl + code for ctl, code in stages)


def archive(entries):
    directory = bytearray()
    data = bytearray()
    for path, body in entries:
        directory += path.ljust(96, b'\0') + words(len(data), len(body), 0, 0)
        data += body
    return b'TGP0' + words(0x20003, len(entries), len(data)) + bytes(directory) + block(bytes(data))


def changed(d, at, value):
    return d[:at] + words(value) + d[at + 4:]


class Archive(unittest.TestCase):
    def setUp(self):
        self.a = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'ps'), 1)]
        self.b = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps'), 4)]
        self.entries = [(b'model\\a.nhshd', member(self.a)), (b'b.nhshd', member(self.b))]

    def exact(self, data, stages, links, path='graphics.arc'):
        keys = [g.shader_program.skey(*s) for s in stages]
        found, pairs, extra, log = scan(data, rel=path)
        self.assertEqual(list(found), keys, log)
        self.assertEqual(list(found.values()), stages)
        self.assertEqual(pairs, {(keys[v], keys[p]) for v, p in links})
        self.assertFalse(extra or log, log)

    def test_member_pairs(self):
        links = [(0, 1), (0, 2)]
        self.exact(archive(self.entries[:1]), self.a, links)
        self.exact(member(self.a), self.a, links, 'folder/a.nhshd')
        self.exact(member(self.a), self.a, [], 'folder/a.bin')
        self.exact(archive(self.entries), self.a + self.b, links + [(3, 4)])
        self.assertEqual(scan(archive(self.entries), '2'), ({}, set(), {}, ''))

    def test_geometry(self):
        stages = [self.a[0], g.nvn1('gs', 10), *self.a[1:]]
        self.exact(archive([(b'g.NHSHD', member(stages))]), stages, [(0, 2), (0, 3)])

    def test_unpaired_valid_stages(self):
        for stages in (self.a[1:], self.a + self.b, self.a[::-1], [g.nvn1('cs', 17, n=0x200)]):
            with self.subTest(n=len(stages)):
                self.exact(member(stages), stages, [], 'extra.nhshd')

    def test_dictionary_crosses_unselected_member(self):
        filler = g.junk(300000) + member(self.a)
        data = archive([(b'scene', filler), *self.entries, (b'end', filler)])
        self.exact(data, self.a + self.b, [(0, 1), (0, 2), (3, 4)])

    def test_memory_tracks_the_largest_selected_member(self):
        # Leave an unselected match much larger than any shader with history on both sides.
        filler = g.junk(32000) * 192
        data = archive([self.entries[0], (b'data', filler), self.entries[1]])
        tracemalloc.start()
        try:
            self.exact(data, self.a + self.b, [(0, 1), (0, 2), (3, 4)])
            self.assertLess(tracemalloc.get_traced_memory()[1], len(filler) // 2)
        finally:
            tracemalloc.stop()

    def refused(self, data, name='graphics.arc'):
        found, pairs, _, log = scan(data, rel=name)
        self.assertFalse(found or pairs)
        self.assertEqual(log.count('[RED]'), 1, log)
        self.assertIn(name, log)

    def test_reject(self):
        d = archive(self.entries)
        raw = sum(len(b) for _, b in self.entries)
        for bad in (b'TGP0' + bytes(128), d[:15], d[:120], d[:-1], d + b'x',
                    changed(d, 8, 0xffffffff), changed(d, 12, raw + 1), changed(d, 12, raw - 1),
                    changed(d, 12, 0xffffffff), changed(d, 116, 0xffffffff), changed(d, 224, 1),
                    changed(d, 224, len(self.entries[0][1]) + 1)):
            with self.subTest(length=len(bad), header=bad[:16]):
                self.refused(bad)
        with patch.object(unmarked, 'STREAM_BYTES', len(self.entries[0][1]) - 1):
            self.refused(d)

    def test_wrong_member(self):
        for bad in (member(self.a)[:-1], member(self.a) + bytes(2), b'prefix' + member(self.b)):
            self.refused(archive([(b'a.nhshd', bad)]))
        found, pairs, extra, log = scan(member(self.a)[:-1], rel='a.nhshd')
        self.assertFalse(found or pairs)
        self.assertEqual(extra[0], 'unreadable')
        self.assertEqual(log.count('[RED]'), 1, log)
        self.assertIn('a.nhshd', log)

    def test_loose_name_does_not_claim_other_layouts(self):
        raw = member(self.a)
        for data in (b'prefix' + raw, raw + bytes(2), zlib.compress(raw)):
            with self.subTest(size=len(data)):
                self.exact(data, self.a, [], 'a.nhshd')

    def test_member_path_cannot_claim_a_pair(self):
        mixed = self.a + self.b
        self.exact(archive([(b'folder#var/a.nhshd', member(mixed))]), mixed, [])
        self.exact(member(mixed), mixed, [], 'folder#var/a.nhshd')

    def test_unmapped_directory(self):
        with patch.object(g.scan_files, 'map_file', side_effect=OSError('no mapping')):
            self.refused(b'TGP0' + bytes(128), 'graphics.pak')
            self.refused(b'TGP0' + words(0x20003, 5, 44) + bytes(140), 'graphics.pak')

    def test_valid_sibling(self):
        d = archive([(b'bad.nhshd', member(self.a)[:-1]), self.entries[1]])
        found, pairs, _, log = scan(d)
        self.assertEqual(list(found.values()), self.b)
        self.assertEqual(pairs, {tuple(found)})
        self.assertEqual(log.count('[RED]'), 1)
        self.assertIn('bad.nhshd', log)


if __name__ == '__main__':
    unittest.main()
