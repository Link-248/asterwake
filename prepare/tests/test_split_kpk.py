"""Aligned KPK entries, interleaved aPLib tags and executable data."""
import contextlib
import io
import os
import struct
import unittest
from unittest.mock import patch

from test_split_pieces import g, program, scan
from shader_generic import gen_more


def literals(raw):
    # A zero bit copies the next byte. 110 with distance zero ends a block.
    data = bytearray(raw[:1])
    if len(raw) == 1: return data + b'\xc0\0'
    for i in range(1, len(raw), 8):
        group = raw[i:i + 8]
        data.append(0xc0 >> len(group))
        data += group
    if len(group) == 8: data.append(0xc0)
    elif len(group) == 7: data.append(0x80)
    elif len(group) == 6: data.append(0)
    return data + b'\0'


def archive(items, order='<', chunk=0x100):
    data, index = bytearray(32), bytearray()
    for raw, encode in items:
        data += bytes(-len(data) % 16)
        index += struct.pack(order + 'II', len(index), len(data) // 16)
        blocks = [encode(raw[k:k + chunk]) for k in range(0, len(raw), chunk)] if encode else []
        data += struct.pack(order + f'{2 + len(blocks)}I', len(raw), len(blocks), *map(len, blocks))
        data += b''.join(blocks) if blocks else raw
    magic = b'KPKl' if order == '<' else b'bKPK'
    data[:32] = struct.pack(order + '4sIIIQQ', magic, 0, 16, chunk, len(data), 0)
    return bytes(data) + struct.pack(order + 'I', len(items)) + index


class Kpk(unittest.TestCase):
    stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 181)]
    first, second = program(stages[:2]), program(stages[2:])

    def check(self, data, stages, issue=False, rel='objects.bin'):
        actual, pairs, _, log = scan(data, rel=rel)
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(actual.items()), list(zip(keys, stages)), log)
        self.assertEqual(pairs, set(zip(keys[::2], keys[1::2])))
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn(rel, log)

    def test_orders_and_storage(self):
        for order in '<>':
            with self.subTest(order=order):
                self.check(archive([(self.first, literals), (self.second, None)], order), self.stages)

    def test_embedded(self):
        data = b'KPKl\0bKPK\0' + bytes(32) + archive([(self.first, literals)]) + b'\0end'
        self.check(data, self.stages[:2], rel='main')
        with patch.dict(os.environ, DM_SPLIT_NVN='1'), contextlib.redirect_stdout(io.StringIO()) as buf:
            found = gen_more([], data, 'main@partition', loose=False)
        self.assertEqual([(ctl, code) for _, _, ctl, code in found], self.stages[:2])
        self.assertEqual(buf.getvalue(), '')

    def test_bad_block_preserves_next_member(self):
        for corrupt in (lambda raw: literals(raw)[:-1], lambda raw: literals(raw) + b'x', lambda raw: b'A\xd8\x09\0'):
            self.check(archive([(self.first, corrupt), (self.second, literals)]), self.stages[2:], True)

    def test_overlap_and_truncated_index(self):
        data = archive([(self.first, literals), (self.second, literals)])
        self.check(data[:-4] + data[-12:-8], [], True)
        self.check(data[:-1], [], True)

    def test_long_match_then_repeat_and_single_bytes(self):
        from shader_kpk import unpack
        # Distance one, four bytes. One literal, reuse distance one, copy one byte, insert zero.
        self.assertEqual(unpack(bytes.fromhex('41 a1 01 42 07 2e 18 00'), 10), b'AAAAABBBB\0')

    def test_short_reference(self):
        from shader_kpk import unpack
        self.assertEqual(unpack(b'A\xd8\x03\0', 4), b'AAAA')
        for size in (3, 5):
            with self.assertRaises(ValueError): unpack(b'A\xd8\x03\0', size)


if __name__ == '__main__':
    unittest.main()
