"""A BPAK shader archive indexes compressed, code-first SBC records at the end."""
import struct
import unittest

from test_split_dbx import old_stage
from test_split_pieces import block, g, scan, words


def sbc(kind, stage):
    ctl, code = stage
    return words(kind, len(ctl), len(code), 0) + code + ctl


def packed(records):
    payload = bytearray()
    entries = []
    for i, record in enumerate(records):
        stored = block(record)
        name = f'program{i}.sbc'.encode()
        entries.append(b'\0' + words(len(name)) + name
                       + struct.pack('<2I8xQ', len(record), len(stored), len(payload)))
        payload += stored
    index = b''.join(entries)
    return b'BPAK' + words(1, 2, 1, len(records), len(index)) + payload + index


class CompressedPrograms(unittest.TestCase):
    stages = [old_stage('vs', 75), old_stage('ps', 76), g.nvn1('cs', 77, n=512)]

    def check(self, data, stages, issue=False):
        found, pairs, _, log = scan(data, rel='library.bpak')
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages], log)
        self.assertEqual(list(found.values()), stages)
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('library.bpak', log)

    def test_all_stages(self):
        data = packed([sbc(t, s) for t, s in zip((0, 1, 5), self.stages)])
        self.check(data, self.stages)
        self.assertFalse(scan(data, '2')[0])

    def test_bad_sbc_leaves_other_members(self):
        a, b, c = self.stages
        ctl, code = c
        for bad in (sbc(0, b), sbc(1, b)[:-1], sbc(1, b) + b'\0', sbc(42, b),
                    sbc(5, (ctl[:0x748] + bytes(4) + ctl[0x74c:], code)),
                    sbc(5, g.nvn1('cs', 78))):
            with self.subTest(size=len(bad)):
                self.check(packed([sbc(0, a), bad, sbc(5, c)]), [a, c], True)

    def test_index_and_member_bounds(self):
        data = packed([sbc(0, self.stages[0]), sbc(1, self.stages[1])])
        for at, bad in ((-8, 0), (-8, len(data)), (16, 1), (20, 0xffffffff), (-24, 0xffffffff)):
            broken = bytearray(data)
            struct.pack_into('<I', broken, at, bad)
            self.check(broken, [], True)
        self.check(data[:-1], [], True)

    def test_other_prefix_allows_independent_program(self):
        stage = g.nvn1('vs', 79)
        self.check(b'BPAK' + words(2) + b''.join(stage), [stage])
