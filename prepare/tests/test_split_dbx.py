"""Uniform tables and unversioned graphics programs in SHADERS records."""
import os
import struct
from unittest.mock import patch

import split_samples as g
from split_samples import words
import shader_dbx


from split_samples import old_stage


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


class Database(g.ScanCase):
    stages = [old_stage(t, i) for i, t in enumerate(('vs', 'ps', 'vs', 'ps'), 12)]

    def test_program_order_and_uniform_tables(self):
        for count in (0, 1, 3):
            self.check(library(self.stages, count), self.stages)
        mixed = self.stages[:2] + [g.nvn1('vs', 63), g.nvn1('ps', 64)]
        self.check(library(mixed), mixed)

    @patch.dict(os.environ, DM_SPLIT_NVN='1')
    def test_separate_stages_keep_their_inferred_pairs(self):
        programs = g.shader_program
        stages = [g.nvn1(kind, i) for i, kind in enumerate(('vs', 'ps', 'vs', 'ps'), 1)]
        keys = [programs.skey(*s) for s in stages]
        expected = {(v, p) for v in keys[::2] for p in keys[1::2]}
        for count in (0, 1, 2):
            with self.subTest(uniforms=count):
                found = programs.Shaders()
                shader_dbx.dbx(library(stages, count), '/shaders.dat.nx', found)
                self.assertEqual(list(found.uniq), keys)
                self.assertFalse(programs.var_pairs(found))
                self.assertEqual(programs.fitting_pairs(found.uniq), expected)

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
