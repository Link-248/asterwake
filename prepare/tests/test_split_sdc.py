"""SDC records inside ZIPs with padding counted only in the stored length."""
import io
import struct
import unittest
import zipfile
import zlib

from test_split_pieces import g, program, words
from test_split_zip_names import scan_zip


def archive(payload, pad=bytes(7)):
    buf = io.BytesIO()
    name = r'cache\compiled.SDC'
    with zipfile.ZipFile(buf, 'w') as z:
        z.writestr(name, payload + pad)
    data = bytearray(buf.getvalue())
    for pos in (14, data.index(b'PK\1\2') + 16):
        struct.pack_into('<3I', data, pos, zlib.crc32(payload), len(payload + pad), len(payload))
    return data


def record(stage, tail=b'', delta=0):
    ctl, code = stage
    ctl += tail
    return struct.pack('<4Q', 32, len(ctl), len(code), 32 + len(ctl) + delta) + ctl + code


def combined(raw):
    packed = zlib.compress(raw)
    return words(20230112, len(packed), len(raw)) + packed


def indexed(records):
    table, chunks = bytearray(), bytearray()
    for i, data in enumerate(records):
        packed = zlib.compress(data)
        table += words(len(packed), 1, i, len(data), 3) + b'tag'
        chunks += packed
    return words(len(records), len(records), len(chunks), 28) + table + chunks


class Sdc(unittest.TestCase):
    stages = [g.nvn1(t, tag) for t, tag in (('vs', 181), ('ps', 182))]

    def check(self, data, stages, issue=False):
        found, pairs, _, log = scan_zip(data)
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)))
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('compiled.SDC', log)

    def test_both_tables(self):
        a, b = self.stages
        for wrapper in (indexed([record(a), record(b)]), combined(b'pre' + record(a) + record(b))):
            for pad in (b'', bytes(7)):
                self.check(archive(wrapper, pad), self.stages)
        ctl, code = b
        self.check(archive(indexed([record(b, bytes(24))])), [(ctl + bytes(24), code)])

    def test_suffix_is_not_a_signature(self):
        found, _, _, log = scan_zip(archive(program(self.stages), b''))
        self.assertEqual(list(found.values()), self.stages)
        self.assertEqual(log, '')

    def test_indexed_second_generation(self):
        stages = []
        for tag, sph in ((0, 0x020c0481), (4, 0x000c5482)):
            code, ctl = words(sph) + bytes(124), bytearray(0xe0)
            ctl[:8] = words(0x98761234, 0xc9)
            ctl[0x30:0x34] = words(len(ctl))
            ctl[0x44:0x48] = words(len(code))
            ctl[0x56] = tag
            stages.append((bytes(ctl), code))
        found, pairs, _, log = scan_zip(archive(indexed([record(s) for s in stages])), '2')
        self.assertEqual(list(found.values()), stages)
        self.assertFalse(pairs)
        self.assertEqual(log, '')

    def test_bad_fields(self):
        raw = record(self.stages[0])
        index, block = bytearray(indexed([raw])), bytearray(combined(raw))
        index[20:24] = words(2)
        block[8:12] = words(len(raw) - 1)
        for data in (archive(index), archive(block), archive(indexed([raw]), b'\0x'), archive(combined(raw)[:-1])):
            self.check(data, [], True)

    def test_broken_member(self):
        a, b = self.stages
        data = archive(indexed([record(a, delta=4), record(b)]))
        self.check(data, [b], True)
        data[data.index(b'PK\1\2') + 16] ^= 1
        self.check(data, [], True)


if __name__ == '__main__':
    unittest.main()
