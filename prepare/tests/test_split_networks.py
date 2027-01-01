"""NVN2 compute networks following a local NDSR pack, or named by an extent table."""
import contextlib
import io
import struct
import unittest

from split_samples import replace
import split_samples as g
from split_samples import scan, words
from split_samples import sarc
import shader_blob
import unmarked


def pack(stage):
    ctl, code = stage
    return b'NDSR' + bytes(12) + words(64, len(ctl) << 4 | 6, 64 + len(ctl), len(code) << 4 | 7) + bytes(32) + ctl + code


def table(stages):
    first = (1 + len(stages)) * 16
    directory = words(len(stages), 1, first, 0)
    body = b''
    for ctl, code in stages:
        directory += words(first + len(body), len(ctl), len(code), 0)
        body += ctl + code
    return directory + body


class Networks(unittest.TestCase):
    a = g.nvn2('cs', 2, n=256, own=224)
    b = g.nvn2('cs', 5, n=512, own=1904)
    c = g.nvn2('cs', 6, n=128, own=3864)
    data = pack(a)
    nets = b''.join(b) + bytes(16) + b''.join(c)

    def movie(self, body):
        return b'NDVE' + words(0x0ff00005, 0, len(self.data), len(body), 2) + bytes(16) + self.data + body

    def exact(self, data, stages, tag):
        found, pairs, extra, log = scan(data, '2')
        self.assertEqual(list(found.items()), [(g.shader_program.skey(*s), s) for s in stages], log)
        self.assertEqual((pairs, extra, log), (set(), {}, ''))
        rows = []
        shader_blob.scan_blob(data, 'movie', rows)
        self.assertEqual([(ctl, code) for _, _, ctl, code in rows], stages)
        self.assertEqual(sum(tag in where for where, *_ in rows), 2)

    def test_one_pack_and_separate_networks(self):
        self.exact(self.movie(self.nets), [self.a, self.b, self.c], '#NDVE@')
        self.exact(b'ROUL' + words(0x0ff00001, len(self.data)) + self.data + self.nets, [self.a, self.b, self.c], '#ROUL@')

    def test_network_table_without_a_wrapper(self):
        self.exact(table([self.b, self.c]), [self.b, self.c], '#ROUL@')

    def test_nested_table_and_budget(self):
        body = table([self.b, self.c])
        self.exact(sarc([(b'data', body), (b'pack', self.data)]), [self.b, self.c, self.a], '#ROUL@')
        with unmarked.for_file('packed') as budget, contextlib.redirect_stdout(io.StringIO()) as log:
            budget.programs = 1
            out = []
            shader_blob.scan_blob(body, 'packed', out)
            self.assertEqual(out, [])
            self.assertIn('packed', budget.issue)
            self.assertEqual(log.getvalue().count('[RED]'), 1)

    def test_outside_directory_and_missing_groups(self):
        packet = self.movie(self.nets)
        for bad in (replace(packet, 16, 1), replace(packet, 20, 3), self.movie(replace(b''.join(self.b), 0x58, 0)),
                    self.movie(replace(b''.join(self.b), 0x44, 0xffffffff))):
            found, pairs, _, log = scan(bad, '2')
            self.assertEqual((list(found.values()), pairs), ([self.a], set()))
            self.assertEqual(log.count('[RED]'), 1, log)

    def test_table_is_checked_before_any_record(self):
        valid = table([self.b, self.c])
        for bad in (replace(valid, 20, 224), replace(valid, 32, 48), replace(valid, 40, 144), valid[:-1]):
            found, pairs, _, log = scan(bad, '2')
            self.assertEqual((found, pairs), ({}, set()))
            self.assertEqual(log.count('[RED]'), 1, log)

    def test_ray_stage_cannot_become_compute(self):
        data = bytearray(table([self.b, self.c]))
        struct.pack_into('B', data, 48 + 0x56, 8)
        found = []
        shader_blob.scan_blob(bytes(data), 'movie', found)
        self.assertEqual(found, [])
