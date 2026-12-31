"""Uniform tables and unversioned graphics programs in SHADERS records."""
import struct
import unittest

from test_split_pieces import g, scan, words


def old_stage(kind, tag):
    ctl, code = g.nvn1(kind, tag)
    # Older records also declare the stage and both lengths outside the NVN program.
    word = (1 if kind == 'vs' else 5) << 10 | 1
    return ctl[:4] + bytes(4) + ctl[8:], code[:48] + words(word) + code[52:]


def library(stages, count=2):
    payload = bytearray()
    table = []
    for i, (ctl, code) in enumerate(stages):
        prefix = words(len(code), len(ctl), count, 16 * count, 0) + bytes(count * 127)
        size = len(prefix) + len(code) + len(ctl)
        table.append(struct.pack('<6IBI', 0, 2, count * i, count, len(payload), size, i % 2, i))
        payload += prefix + code + ctl
        payload += bytes(-len(payload) % 16)
    n = count * len(table)
    head = b'SHADERS\0\1' + words(4) + b'a\0b\0' + words(n) + bytes(127 * n)
    return head + words(len(payload)) + payload + words(len(table)) + b''.join(reversed(table))


class Database(unittest.TestCase):
    stages = [old_stage(t, i) for i, t in enumerate(('vs', 'ps', 'vs', 'ps'), 12)]

    def check(self, data, expected, issue=False):
        found, pairs, _, log = scan(data)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in expected], log)
        self.assertEqual(list(found.values()), expected)
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('objects.bin', log)

    def test_program_order_and_uniform_tables(self):
        for count in (0, 1, 3):
            self.check(library(self.stages, count), self.stages)
        mixed = self.stages[:2] + [g.nvn1('vs', 63), g.nvn1('ps', 64)]
        self.check(library(mixed), mixed)

    def test_stage_disagreement_loses_only_that_entry(self):
        data = library(self.stages)
        self.check(data[:-5] + b'\1' + data[-4:], self.stages[1:], True)

    def test_invalid_directory(self):
        data = library(self.stages)
        for offset, value in ((-29, 99), (-21, 8), (-13, 16), (9, 0xffffffff)):
            broken = bytearray(data)
            struct.pack_into('<I', broken, offset, value)
            self.check(broken, [], True)
        self.check(data[:-1], [], True)

    def test_prefix_alone_cannot_certify_a_stage(self):
        self.check(b'SHAD' + b''.join(self.stages[0]), [], True)
        self.check(b'SHAD' + b''.join(self.stages[0][::-1]), [], True)
