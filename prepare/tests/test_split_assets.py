"""Asset directories with stored, compressed or amended entries and damaged neighbours."""
import contextlib
import hashlib
import io
import lzma
import os
import struct
import unittest
from unittest.mock import patch
import zlib

import split_samples as g
from split_samples import block, chunks, program, replace, scan, words
from shader_generic import gen_more
from shader_generic import gen_sign
import tracemalloc, unmarked
from split_samples import deflate, legacy_stage


def apf_checksum(data):
    value = 2166136261
    for byte in data: value = (value ^ byte) * 16777619 % (1 << 32)
    return words(value)


def asset(stages):
    data = program(stages)
    return words(1, len(data), 0, len(data), 0, len(data) - 16) + data


def apf(items, split=1, delta=0):
    entries, data = bytearray(), bytearray()
    index = 60
    for i, (raw, codec) in enumerate(items):
        payload = {0: bytes, 1: zlib.compress, 5: block}[codec](raw)
        start = 60 + len(data)
        if i < split: index += len(payload)
        else: start += 22 * len(items)
        entries += b'x\0' + words(start + delta, len(raw), len(payload)) + apf_checksum(raw) + struct.pack('<HH', 32, codec)
        data += payload
    h = b'FPUV' + words(7, index, len(items), len(entries)) + apf_checksum(entries) + b'Switch'.ljust(32, b'\0')
    return h + apf_checksum(h) + data[:index - 60] + entries + data[index - 60:]


class Apf(g.ScanCase):
    stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 41)]
    paired = True

    def test_mixed_and_amended(self):
        for codec in (0, 1, 5):
            data = apf([(asset(self.stages[:2]), codec), (asset(self.stages[2:]), 5)])
            with self.subTest(codec=codec): self.check(data, self.stages)

    def test_reject_bad_directory_before_decoding(self):
        items = [(asset(self.stages), 5)]
        data = apf(items)
        for bad in (data[:-1], data[:55] + b'x' + data[56:], data[:-1] + b'y', apf(items, delta=1)):
            with self.subTest(length=len(bad)): self.check(bad, [], True)

    def test_one_bad_member(self):
        data = bytearray(apf([(asset(self.stages[:2]), 0), (asset(self.stages[2:]), 5)]))
        data[60] ^= 1
        self.check(data, self.stages[2:], True)


def bshd(stages, compressed=True, delta=0):
    data = bytearray(b'\xff' * 4 + bytes((1, len(stages))))
    offset = 6 + 9 * len(stages)
    body = bytearray()
    for tag, stage in stages:
        part = program([stage])
        data += struct.pack('<BII', tag, offset + len(body) + delta, len(part))
        body += part
    data.extend(body)
    return struct.pack('>I', len(data) | (int(compressed) << 31)) + (zlib.compress(data) if compressed else data)


def lspk(entries):
    body, table = bytearray(), bytearray()
    for i, (raw, method) in enumerate(entries):
        stored = (bytes, zlib.compress, block)[method](raw)
        table += f'{i}.bshd'.encode().ljust(256, b'\0') + words(len(body), len(stored), len(raw) if method else 0, 0, method, 0)
        body += stored
    packed = words(len(entries)) + block(bytes(table))
    return bytes(body) + packed + words(13, len(body), len(packed), 0x20001) + bytes(16) + words(40) + b'LSPK'


class Lspk(g.ScanCase):
    stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 101)]
    path = 'archive.pak'
    paired = True

    def test_pairs_with_independent_codecs(self):
        for method in (0, 1, 2):
            entries = [(bshd(list(zip([1, 3], self.stages[i:i + 2])), not i), method) for i in (0, 2)]
            with self.subTest(method=method): self.check(lspk(entries), self.stages)

    def test_wrong_stage_and_bad_range_leave_neighbour(self):
        for tag, delta in [(3, 0), (1, 1), (1, -1)]:
            bad = bshd([(tag, self.stages[0])], delta=delta)
            good = bshd([(1, self.stages[2]), (3, self.stages[3])])
            self.check(lspk([(bad, 2), (good, 2)]), self.stages[2:], True)

    def test_bad_table_offset(self):
        data = lspk([(bshd([(1, self.stages[0])]), 2)])
        self.check(data[:-36] + words(len(data)) + data[-32:], self.stages[:1], True)   # the ordinary search finds it without the table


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


def kpk(items, order='<', chunk=0x100):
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


class Kpk(g.ScanCase):
    stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 181)]
    first, second = program(stages[:2]), program(stages[2:])
    path = 'objects.bin'
    paired = True

    def test_orders_and_storage(self):
        for order in '<>':
            with self.subTest(order=order):
                self.check(kpk([(self.first, literals), (self.second, None)], order), self.stages)

    def test_embedded(self):
        data = b'KPKl\0bKPK\0' + bytes(32) + kpk([(self.first, literals)]) + b'\0end'
        self.check(data, self.stages[:2], rel='main')
        with patch.dict(os.environ, DM_SPLIT_NVN='1'), contextlib.redirect_stdout(io.StringIO()) as buf:
            found = gen_more([], data, 'main@partition', loose=False)
        self.assertEqual([(ctl, code) for _, _, ctl, code in found], self.stages[:2])
        self.assertEqual(buf.getvalue(), '')

    def test_bad_block_preserves_next_member(self):
        for corrupt in (lambda raw: literals(raw)[:-1], lambda raw: literals(raw) + b'x', lambda raw: b'A\xd8\x09\0'):
            self.check(kpk([(self.first, corrupt), (self.second, literals)]), self.stages[2:], True)

    def test_overlap_and_truncated_index(self):
        data = kpk([(self.first, literals), (self.second, literals)])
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


def lnk_member(data, stored=()):
    out = bytearray()
    for i, pos in enumerate(range(0, len(data), 16384)):
        part = data[pos:pos + 16384]
        block = part if i in stored else zlib.compress(part)
        out += words(len(block) + (0 if i in stored else 32768)) + block
        out += bytes(-len(out) % 16)
    return bytes(out)


def lnk(*items):
    index, body = bytearray(), bytearray()
    for n, payload, flags in items:
        index += struct.pack('<4Q', 256 + len(body), n, len(payload), flags)
        body += payload + bytes(-len(payload) % 256)
    return (struct.pack('<8s3Q', b'b000', len(items), 256 + len(body), 256) + index).ljust(256, b'\0') + body


class Lnk(g.ScanCase):
    stages = g.nvn1('vs', 42), g.nvn1('ps', 43)
    path = 'index.lnk'
    paired = True

    def test_cut(self):
        for cut in (2, 55, 645, 2841):
            for stored in ((), (0,), (1,)):
                data = b'tdpack'.ljust(16384 - cut, b'.') + program(self.stages)
                with self.subTest(cut=cut, stored=stored):
                    self.check(lnk((len(data), lnk_member(data, stored), 1)), self.stages)

    def test_invalid_entry(self):
        data = b'_S2G3000' + program(self.stages)
        n = len(data)
        for bad in ((n, data, 2), (n + 3, lnk_member(data), 1), (n, lnk_member(data)[:-1], 1)):
            self.check(lnk(bad, (n, data, 0)), self.stages, True)
        # Only the alignment padding is truncated. The independent output survives.
        self.check(lnk((n, data, 0))[:-1], self.stages, True)


def parc_member(raw, order='<', payload=None):
    if payload is None:
        tokens = bytearray()
        for i, ch in enumerate(raw):
            if i == 0 or i % 8 == 7: tokens.append(0)
            tokens.append(ch)
        payload = bytes(tokens)
    return b'SLLZ' + bytes([order == '>', 1]) + struct.pack(order + 'HII', 16, len(raw), len(payload) + 16) + payload


def parc(items, order='<'):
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


class Parc(g.ScanCase):
    stages = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 151)]
    first, second = program(stages[:2]), program(stages[2:])
    paired = True

    def test_endian_and_storage(self):
        for order in ('<', '>'):
            data = parc([(len(self.first), parc_member(self.first, order), True), (len(self.second), self.second, False)], order)
            with self.subTest(order=order): self.check(data, self.stages)

    def test_overlapping_reference_and_literal(self):
        raw = self.first + b'\0' * 10
        # Seven literals, a copy of nine from distance one, then the rest of the record.
        payload = b'\1' + raw[:7] + b'\0\6\0' + raw[16:23] + b''.join(b'\0' + raw[i:i + 8] for i in range(23, len(raw), 8))
        self.check(parc([(len(raw), parc_member(raw, payload=payload), True)]), self.stages[:2])

    def test_bad_distance_bad_sizes_and_truncation(self):
        broken = parc_member(self.first, payload=b'\x80\0\0' + bytes(len(self.first)))
        for body in (broken, parc_member(self.first)[:-1], parc_member(self.first) + b'x'):
            data = parc([(len(self.first), body, True), (len(self.second), parc_member(self.second), True)])
            self.check(data, self.stages[2:], True)
            self.check(data[:-1], [], True)


def mate(stage, delta=0):
    ctl, code = stage
    header = words(len(code), len(ctl), 144 + len(code) + delta).ljust(144, b'\0')
    record = header + code + ctl
    table = words(0xf0f1f2f3, 0, 0, 0, 96, len(record)).ljust(80, b'\0')
    body = words(0, 0, 1, 16) + table + record
    return words(16, len(body), 0, 0) + body


def rpkg(entries, delta=0):
    index, meta, data = bytearray(), bytearray(), bytearray()
    for i, (raw, compressed) in enumerate(entries):
        payload = block(raw) if compressed else raw
        base = 25 + 48 * len(entries)
        index += struct.pack('<QQI', i, base + len(data) + delta, len(payload) if compressed else 0)
        meta += b'ETAM' + words(4, 0, len(raw), 0, 0, i)
        data += payload
    return b'2KPR\1' + bytes(8) + words(len(entries), len(index), len(meta)) + index + meta + data


class Rpkg(g.ScanCase):
    vertex = g.nvn2('vs', 15, 256, 224)
    pixel = g.nvn2('ps', 17, 256, 224)
    generation = '2'

    def test_stored_and_lz4(self):
        self.check(rpkg([(mate(self.vertex), False), (mate(self.pixel), True)]), [self.vertex, self.pixel])

    def test_index_and_program_lengths(self):
        entries = [(mate(self.pixel), True)]
        for delta in (-1, 1):
            self.check(rpkg(entries, delta), [], True)
            self.check(rpkg([(mate(self.vertex, delta), True), *entries]), [self.pixel], True)


def compress(data):
    spec = dict(id=lzma.FILTER_LZMA1, dict_size=65536, lc=3, lp=0, pb=2)
    return b'\x5d' + words(65536) + lzma.compress(data, format=lzma.FORMAT_RAW, filters=[spec])


def sharc(*members):
    head = b'RAHS' + words(11, 0, 0, 44, 1, len(members), 1, 0, 0, 0)
    table = struct.pack('<IH18x', 3, 2)
    table += b''.join(words(len(d), 1, 2, 0, 0, 0, 0, 1) for d in members)
    data = b''.join(d + bytes(37) + b'\0\3one' for d in members)
    return head + table + bytes(20) + bytes(13) + data


class Sharc(g.ScanCase):
    stages = (g.nvn1('vs', 64), g.nvn1('ps', 65))
    output = program(stages)
    paired = True

    def test_with_and_without_end_marker(self):
        for n in (0, 4):
            data = compress(self.output)
            self.check(sharc(data[:len(data) - n]), self.stages)

    def test_bad_index(self):
        good = compress(self.output)
        data = sharc(good)
        for bad in (data[:-1], data[:43], data[:20] + words(0xffffffff) + data[24:]):
            self.check(bad, (), True)

    def test_bad_member(self):
        for bad in (b'\xff' + bytes(20), compress(self.output[:-16]), compress(b'unrelated')):
            self.check(sharc(bad, compress(self.output)), self.stages, True)


def resource(data, stored=False):
    block = data if stored else zlib.compress(data)
    return b'RSC0' + words(len(block), len(data), int(not stored)) + bytes(16) + block


class Resource(unittest.TestCase):
    def test_nested(self):
        stages = g.nvn1('vs', 80), g.nvn1('ps', 81)
        keys = [g.shader_program.skey(*s) for s in stages]
        for stored in (True, False):
            data = zlib.compress(resource(b'none')) + zlib.compress(resource(program(stages), stored))
            with self.subTest(stored=stored):
                self.assertEqual(scan(data), (dict(zip(keys, stages)), {tuple(keys)}, {}, ''))

    def test_skip_false_markers(self):
        for bad in [b'RSC0', b'RSC0' + bytes(40), b'RSC0' + words(10, 15, 1) + bytes(26)]:
            self.assertFalse(gen_sign(bad))


def record(stage):
    control, code = stage
    body = words(5, len(control), len(code) + 12, len(code), 4) + code + control
    return b'BTCDBTCD' + words(1, len(body), 36, 36, 36 + len(body), 0, 0) + body


def shader(stages):
    body = b''.join(map(record, stages))
    return b'SHADSHAD' + words(len(stages), 0xffffffff, 28, 28, 28 + len(body)) + body


def blte(data, n, digest=True):
    payload, table = bytearray(), bytearray()
    for i, pos in enumerate(range(0, len(data), n)):
        part = data[pos:pos + n]
        block = b'Z' + zlib.compress(part) if i % 2 else b'N' + part
        table += struct.pack('>II', len(block), len(part))
        table += hashlib.md5(block, usedforsecurity=False).digest() if digest else bytes(16)
        payload += block
    return b'BLTE' + struct.pack('>II', 12 + len(table), 0x0f000000 + len(table) // 24) + table + payload


class Blte(g.ScanCase):
    stages = (g.nvn1('vs', 90), g.nvn1('ps', 91))
    data = shader(stages)

    def test_pieces(self):
        for n in (4, 64, 80, 88, 97, 856):
            with self.subTest(block=n): self.check(blte(self.data, n, n != 64), self.stages)

    def test_bad_directory(self):
        data = blte(self.data, 64)
        for bad in (data[:-1], data + b'x', data[:12] + bytes(4) + data[16:], data[:20] + bytes(8) + data[28:]):
            with self.subTest(size=len(bad)): self.check(bad, (), True)

    def test_damaged_record(self):
        self.check(blte(self.data[:68] + words(3000) + self.data[72:], 64), self.stages[1:], True)


def rec(stage):
    ctl, code = stage
    return words(len(ctl), len(code), 0, 0) + code + ctl


def cache(data, version=13, delta=0):
    parts = [data[a:a + 32768] for a in range(0, len(data), 32768)]
    out = bytearray(words(version, len(parts)))
    for part in parts:
        block = zlib.compress(part)
        out += words(len(block))
        if version == 28: out += words(len(part) + delta)
        out += block
    return bytes(out)


class CacheBlocks(g.ScanCase):
    stages = (g.nvn1('vs', 85), g.nvn1('ps', 86), g.nvn1('gs', 87))
    payload = b''.join(map(rec, stages))
    path = 'startupshadercache.nx'

    def test_cut(self):
        for version in (13, 28):
            for cut in (1, 16, 17, 128, 275, len(rec(self.stages[0]))):
                with self.subTest(version=version, cut=cut):
                    self.check(cache(bytes(32768 - cut) + self.payload, version), self.stages)

    def test_many_blocks(self):
        stage = g.nvn1('vs', 88, 140000)
        self.check(cache(rec(stage) + self.payload), (stage, *self.stages))

    def test_inconsistent_lengths(self):
        # The stream itself is complete even if the cache header understates its length.
        self.check(cache(self.payload, 28, -1), self.stages, True)
        self.check(cache(self.payload)[:-1], (), True)
        self.check(cache(rec(self.stages[0])[:-1]), (), True)
        self.check(cache(words(2200) + self.payload[4:]), self.stages[1:], True)

    def test_non_cache(self):
        for head in (words(28, 1), words(13, 0), words(24, 1)):
            self.check(head + b''.join(self.stages[0]), self.stages[:1])


class Refused(unittest.TestCase):
    stages = [g.nvn1('vs', 65), g.nvn1('ps', 66)]

    def test_wrong_end_with_gap(self):
        first, second = program(self.stages), program(self.stages[1:])
        raw = chunks([first[:2100], first[2100:] + second], g.zstd.compress, 'fzlc')
        end = int.from_bytes(raw[20:24], 'little')
        data = raw[:20] + words(end + 16) + raw[24:end] + bytes(16) + raw[end:]
        found, pairs, extra, log = scan(data)
        self.assertEqual(list(found.values()), self.stages[1:], log)
        self.assertFalse(pairs)
        self.assertEqual(extra[0], 'unreadable')
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_truncated_stream_with_complete_neighbour(self):
        first, second = self.stages
        data = cache(bytes(32768 - len(rec(first))) + rec(first) + rec(second))[:-2]
        found, pairs, extra, log = scan(data, rel='startupshadercache.nx')
        self.assertEqual(list(found.values()), [first])
        self.assertFalse(pairs)
        self.assertEqual(extra[0], 'unreadable')
        self.assertEqual(log.count('[RED]'), 1, log)


def member(stages):
    return b''.join(ctl + code for ctl, code in stages)


def tgp(entries):
    directory = bytearray()
    data = bytearray()
    for path, body in entries:
        directory += path.ljust(96, b'\0') + words(len(data), len(body), 0, 0)
        data += body
    return b'TGP0' + words(0x20003, len(entries), len(data)) + bytes(directory) + block(bytes(data))


class Tgp(g.ScanCase):
    def setUp(self):
        self.a = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'ps'), 1)]
        self.b = [g.nvn1(st, i) for i, st in enumerate(('vs', 'ps'), 4)]
        self.entries = [(b'model\\a.nhshd', member(self.a)), (b'b.nhshd', member(self.b))]

    def exact(self, data, stages, links, path='graphics.arc'):
        result = scan(data, rel=path)
        self.assert_records(result, stages, links=links)
        self.assertEqual(result[2:], ({}, ''))

    def test_member_pairs(self):
        links = [(0, 1), (0, 2)]
        self.exact(tgp(self.entries[:1]), self.a, links)
        self.exact(member(self.a), self.a, links, 'folder/a.nhshd')
        self.exact(member(self.a), self.a, [], 'folder/a.bin')
        self.exact(tgp(self.entries), self.a + self.b, links + [(3, 4)])
        self.assertEqual(scan(tgp(self.entries), '2'), ({}, set(), {}, ''))

    def test_geometry(self):
        stages = [self.a[0], g.nvn1('gs', 10), *self.a[1:]]
        self.exact(tgp([(b'g.NHSHD', member(stages))]), stages, [(0, 2), (0, 3)])

    def test_unpaired_valid_stages(self):
        for stages in (self.a[1:], self.a + self.b, self.a[::-1], [g.nvn1('cs', 17, n=0x200)]):
            with self.subTest(n=len(stages)):
                self.exact(member(stages), stages, [], 'extra.nhshd')

    def test_dictionary_crosses_unselected_member(self):
        filler = g.junk(300000) + member(self.a)
        data = tgp([(b'scene', filler), *self.entries, (b'end', filler)])
        self.exact(data, self.a + self.b, [(0, 1), (0, 2), (3, 4)])

    def test_memory_tracks_the_largest_selected_member(self):
        # Leave an unselected match much larger than any shader with history on both sides.
        filler = g.junk(32000) * 192
        data = tgp([self.entries[0], (b'data', filler), self.entries[1]])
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
        d = tgp(self.entries)
        raw = sum(len(b) for _, b in self.entries)
        for bad in (b'TGP0' + bytes(128), d[:15], d[:120], d[:-1], d + b'x',
                    replace(d, 8, 0xffffffff), replace(d, 12, raw + 1), replace(d, 12, raw - 1),
                    replace(d, 12, 0xffffffff), replace(d, 116, 0xffffffff), replace(d, 224, 1),
                    replace(d, 224, len(self.entries[0][1]) + 1)):
            with self.subTest(length=len(bad), header=bad[:16]):
                self.refused(bad)
        with patch.object(unmarked, 'STREAM_BYTES', len(self.entries[0][1]) - 1):
            self.refused(d)

    def test_wrong_member(self):
        for bad in (member(self.a)[:-1], member(self.a) + bytes(2), b'prefix' + member(self.b)):
            self.refused(tgp([(b'a.nhshd', bad)]))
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
        self.exact(tgp([(b'folder#var/a.nhshd', member(mixed))]), mixed, [])
        self.exact(member(mixed), mixed, [], 'folder#var/a.nhshd')

    def test_unmapped_directory(self):
        with patch.object(g.scan_files, 'map_file', side_effect=OSError('no mapping')):
            self.refused(b'TGP0' + bytes(128), 'graphics.pak')
            self.refused(b'TGP0' + words(0x20003, 5, 44) + bytes(140), 'graphics.pak')

    def test_valid_sibling(self):
        d = tgp([(b'bad.nhshd', member(self.a)[:-1]), self.entries[1]])
        found, pairs, _, log = scan(d)
        self.assertEqual(list(found.values()), self.b)
        self.assertEqual(pairs, {tuple(found)})
        self.assertEqual(log.count('[RED]'), 1)
        self.assertIn('bad.nhshd', log)


def packed(a, b):
    data = bytearray(words(2, 4) + bytes(16) + b'obj\0')
    for slot, (ctl, code) in enumerate((a, b)):
        at = len(data)
        struct.pack_into('<Q', data, 8 + slot * 8, at)
        data += words(slot, len(code), len(ctl), at + 16 + len(code)) + code + ctl
    return bytes(data)


class Legacy(g.ScanCase):
    vertex = legacy_stage('vs', 12)
    pixel = legacy_stage('ps', 14)

    def exact(self, data, stages, indexed=False):
        result = scan(data)
        self.assert_records(result, stages, links=[(0, 1)] if indexed else [])
        self.assertEqual(result[2:], ({}, ''))

    def reject(self, data):
        self.check(data, [], issue=True)

    def test_adjacent_in_either_order(self):
        for kind, n in (('vs', 192), ('gs', 384), ('ps', 256), ('cs', 512)):
            a = legacy_stage(kind, 43, n, 2128)
            for body in (a[0] + a[1], a[1] + a[0]):
                with self.subTest(kind=kind, start=body[:4]):
                    self.exact(b'prefix!' + body + b'other', [a])
                    self.exact(zlib.compress(body), [a])
                    self.assertEqual(scan(body, '2'), ({}, set(), {}, ''))

    def test_neighbours_in_file_order_and_only_explicit_pairs(self):
        v, p = self.vertex, self.pixel
        self.exact(b''.join(v) + b'unrelated' + b''.join(p), [v, p])
        self.exact(packed(v, p), [v, p], indexed=True)
        self.reject(replace(packed(v, p), 28, 1))

    def test_control_first_across_pieces(self):
        raw = b''.join(self.pixel)
        for encode, layout in ((zlib.compress, 'size'), (g.zstd.compress, 'both'),
                               (block, 'both'), (deflate, 'table'), (bytes, 'table')):
            for cut in (2, 42, 750, len(self.pixel[0]), len(raw) - 12):
                with self.subTest(encode=encode, cut=cut):
                    data = chunks([raw[:cut], raw[cut:]], encode, layout)
                    self.exact(data, [self.pixel])
                    self.assertEqual(scan(data, '2'), ({}, set(), {}, ''))

    def test_split_control_needs_the_whole_program(self):
        ctl, code = self.pixel
        for body in (code[:-1], replace(code, 0x30, 0x1402)):
            self.reject(chunks([ctl[:42], ctl[42:] + body], zlib.compress, 'size'))
        other, _ = g.nvn1('ps', 23)
        found, pairs, extra, log = scan(chunks([ctl, code + other], zlib.compress, 'size'))
        self.assertEqual(found, {g.shader_program.skey(other, code): (other, code)})
        self.assertFalse(pairs or extra)
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_split_damage_only_warns_for_the_selected_generation(self):
        ctl, code = self.pixel
        for parts in ([ctl[:42], ctl[42:] + bytes(len(code))], [ctl[:750], b'end']):
            with self.subTest(size=len(parts[0])):
                data = chunks(parts, zlib.compress, 'size')
                self.reject(data)
                self.assertEqual(scan(data, '2'), ({}, set(), {}, ''))

    def test_member_controls_without_a_version(self):
        stages = [self.vertex, self.pixel, legacy_stage('ps', 16)]
        keys = [g.shader_program.skey(*s) for s in stages]
        raw = member(stages)
        for name, data in (('scene.nhshd', raw), ('scene.arc', tgp([(b'path/a.nhshd', raw)]))):
            with self.subTest(name=name):
                found, links, extra, log = scan(data, rel=name)
                self.assertEqual(list(found.items()), list(zip(keys, stages)), log)
                self.assertEqual(links, {(keys[0], k) for k in keys[1:]})
                self.assertEqual((extra, log), ({}, ''))
                self.assertEqual(scan(data, '2', name), ({}, set(), {}, ''))

    def test_member_still_requires_a_complete_program_header(self):
        ctl, code = self.pixel
        for bad in (replace(code, 0x30, 0x1401), replace(code, 0x30, 0x1461),
                    code[:-1], code + bytes(1)):
            with self.subTest(size=len(bad), header=bad[0x30:0x34]):
                self.reject(tgp([(b'a.nhshd', member([self.vertex, (ctl, bad)]))]))

    def test_disputed_area_and_control_array(self):
        (a, b), (c, d) = self.vertex, self.pixel
        for raw in (b + a + d, a + b + c, a + c + b + d, a + b'\0' + b):
            with self.subTest(head=raw[:4], size=len(raw)): self.reject(raw)

    def test_control_and_code_must_agree(self):
        a, b = self.pixel
        for raw in (a + b[:-1], a + replace(b, 0x30, 0x1461), a + replace(b, 0x30, 0x1402),
                    replace(a, 0x700, 1) + b, replace(a, 0x700, len(b) + 1) + b):
            with self.subTest(size=len(raw)): self.reject(raw)
        ctl, code = legacy_stage('cs', 9, 512)
        self.reject(ctl + replace(code, 0x40, 1))
        self.reject(ctl + bytes(len(code)))
        self.reject(replace(ctl, 0x748, 0) + code)

    def test_ordinary_claim_wins(self):
        a, b = self.vertex
        other = g.nvn1('vs', 22)
        self.exact(a + b + other[0], [(other[0], b)])


if __name__ == '__main__':
    unittest.main()
