"""PARC file and directory tables. SLLZ reloads flags before token eight."""
import struct
import unittest

from test_split_pieces import g, program, scan


def packed(raw, order='<', payload=None):
    if payload is None:
        tokens = bytearray()
        for i, ch in enumerate(raw):
            if i == 0 or i % 8 == 7: tokens.append(0)
            tokens.append(ch)
        payload = bytes(tokens)
    return b'SLLZ' + bytes([order == '>', 1]) + struct.pack(order + 'HII', 16, len(raw), len(payload) + 16) + payload


def archive(items, order='<'):
    count = len(items)
    directories = 96 + count * 64
    files = directories + 32
    head = b'PARC' + bytes([2, order == '>', 0, 0]) + struct.pack(order + '6I', 0x20001, 0, 1, directories, count, files)
    names, table, blob = bytearray(64), bytearray(), bytearray()
    for i, (size, data, encoded) in enumerate(items):
        names += (b'object%d.FXO' % i).ljust(64, b'\0')
        pos = files + 32 * count + len(blob)
        table += struct.pack(order + '8I', encoded << 31, size, len(data), pos, 0, 0, 0, 0)
        blob += data
    return head + names + bytes(32) + table + blob


class Parc(unittest.TestCase):
    stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 151)]
    first, second = program(stages[:2]), program(stages[2:])

    def check(self, data, stages, issue=False):
        found, pairs, _, log = scan(data)
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)))
        self.assertEqual(pairs, set(zip(keys[::2], keys[1::2])))
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('objects.bin', log)

    def test_endian_and_storage(self):
        for order in ('<', '>'):
            data = archive([(len(self.first), packed(self.first, order), True), (len(self.second), self.second, False)], order)
            with self.subTest(order=order): self.check(data, self.stages)

    def test_overlapping_reference_and_literal(self):
        raw = self.first + b'\0' * 10
        # Seven literals, a copy of nine from distance one, then the rest of the record.
        payload = b'\1' + raw[:7] + b'\0\6\0' + raw[16:23] + b''.join(b'\0' + raw[i:i + 8] for i in range(23, len(raw), 8))
        self.check(archive([(len(raw), packed(raw, payload=payload), True)]), self.stages[:2])

    def test_bad_distance_bad_sizes_and_truncation(self):
        broken = packed(self.first, payload=b'\x80\0\0' + bytes(len(self.first)))
        for body in (broken, packed(self.first)[:-1], packed(self.first) + b'x'):
            data = archive([(len(self.first), body, True), (len(self.second), packed(self.second), True)])
            self.check(data, self.stages[2:], True)
            self.check(data[:-1], [], True)


if __name__ == '__main__':
    unittest.main()
