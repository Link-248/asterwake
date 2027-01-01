"""Program libraries, permutation tables, shared code pools and multi-volume groups."""
import base64
import contextlib
import io
import os
import struct
import tempfile
import unittest
from unittest.mock import patch
import zlib
from pathlib import Path

import split_samples as g
from split_samples import block, deflate, legacy_stage as stage, old_stage, scan, words
from shader_generic import gen_more
from shader_objects import nndx_shader
import shader_blob, shader_program, shader_dbx
from split_samples import vs
import unmarked


def sbc(kind, stage):
    ctl, code = stage
    return words(kind, len(ctl), len(code), 0) + code + ctl


def bpak(records):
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


class Bpak(g.ScanCase):
    stages = [old_stage('vs', 75), old_stage('ps', 76), g.nvn1('cs', 77, n=512)]
    path = 'library.bpak'

    def test_all_stages(self):
        data = bpak([sbc(t, s) for t, s in zip((0, 1, 5), self.stages)])
        self.check(data, self.stages)
        self.assertFalse(scan(data, '2')[0])

    def test_bad_sbc_leaves_other_members(self):
        a, b, c = self.stages
        ctl, code = c
        for bad in (sbc(0, b), sbc(1, b)[:-1], sbc(1, b) + b'\0', sbc(42, b),
                    sbc(5, (ctl[:0x748] + bytes(4) + ctl[0x74c:], code)),
                    sbc(5, g.nvn1('cs', 78))):
            with self.subTest(size=len(bad)):
                self.check(bpak([sbc(0, a), bad, sbc(5, c)]), [a, c], True)

    def test_index_and_member_bounds(self):
        data = bpak([sbc(0, self.stages[0]), sbc(1, self.stages[1])])
        for at, bad in ((-8, 0), (-8, len(data)), (16, 1), (20, 0xffffffff), (-24, 0xffffffff)):
            broken = bytearray(data)
            struct.pack_into('<I', broken, at, bad)
            self.check(broken, [], True)
        self.check(data[:-1], [], True)

    def test_other_prefix_allows_independent_program(self):
        stage = g.nvn1('vs', 79)
        self.check(b'BPAK' + words(2) + b''.join(stage), [stage])


def dbx(stages, count=2):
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


class Dbx(g.ScanCase):
    stages = [old_stage(t, i) for i, t in enumerate(('vs', 'ps', 'vs', 'ps'), 12)]

    def test_program_order_and_uniform_tables(self):
        for count in (0, 1, 3):
            self.check(dbx(self.stages, count), self.stages)
        mixed = self.stages[:2] + [g.nvn1('vs', 63), g.nvn1('ps', 64)]
        self.check(dbx(mixed), mixed)

    @patch.dict(os.environ, DM_SPLIT_NVN='1')
    def test_separate_stages_keep_their_inferred_pairs(self):
        programs = g.shader_program
        stages = [g.nvn1(kind, i) for i, kind in enumerate(('vs', 'ps', 'vs', 'ps'), 1)]
        keys = [programs.skey(*s) for s in stages]
        expected = {(v, p) for v in keys[::2] for p in keys[1::2]}
        for count in (0, 1, 2):
            with self.subTest(uniforms=count):
                found = programs.Shaders()
                shader_dbx.dbx(dbx(stages, count), '/shaders.dat.nx', found)
                self.assertEqual(list(found.uniq), keys)
                self.assertFalse(programs.var_pairs(found))
                self.assertEqual(programs.fitting_pairs(found.uniq), expected)

    def test_stage_disagreement_loses_only_that_entry(self):
        data = dbx(self.stages)
        self.check(data[:-5] + b'\1' + data[-4:], self.stages[1:], True)

    def test_invalid_directory(self):
        data = dbx(self.stages)
        for offset, value in ((-29, 99), (-21, 8), (-13, 16), (9, 0xffffffff)):
            broken = bytearray(data)
            struct.pack_into('<I', broken, offset, value)
            self.check(broken, [], True)
        self.check(data[:-1], [], True)

    def test_prefix_alone_cannot_certify_a_stage(self):
        self.check(b'SHAD' + b''.join(self.stages[0]), [], True)
        self.check(b'SHAD' + b''.join(self.stages[0][::-1]), [], True)


def payload(stage, triples=2):
    ctl, code = stage
    return bytes(8) + words(len(code), len(ctl)) + bytes(28) + words(triples) + code + ctl + b'xyz' * triples


def static(records, version=5, count=None):
    n = len(records) if count is None else count
    if version == 8:
        return (b'cache' + b''.join(bytes(8) + words(len(r)) + r for r in records)
                + words(0, n, 0, 0) + b'RDHS' + words(8, 0, 0))
    return (b''.join(bytes(16) + words(len(r)) + r for r in records)
            + words(n) + bytes(range(16)) + b'RDHS' + words(5))


def material(records, version=5, offset=0):
    if version == 5:
        data = b''.join(bytes(8) + b'\1' + words(len(r), len(p)) + p for r, p in records)
        size = len(data) + offset
        return data + b'index' + struct.pack('<Q8xQ', size, size) + b'RDHS' + words(5)
    data = b''.join(bytes(16) + words(len(r)) + r for r in records)
    return data + b'index' + struct.pack('<8xQ24x', len(data) + offset) + b'RDHS' + words(10)


class Rdhs(unittest.TestCase):
    def setUp(self):
        self.stages = [g.nvn2(stage, tag) for tag, stage in enumerate(('vs', 'cs', 'ps'), 1)]
        self.records = [payload(s, n) for n, s in enumerate(self.stages)]
        self.packed = [(r, zlib.compress(r)) for r in self.records]

    def test_records(self):
        for data in (static(self.records), static(self.records, 8), material(self.packed), material(self.records, 10)):
            with self.subTest(footer=data[-16:]):
                found, pairs, extra, log = scan(data, '2')
                self.assertEqual(list(found), [g.shader_program.skey(*s) for s in self.stages], log)
                self.assertEqual(list(found.values()), self.stages)
                self.assertFalse(pairs or extra or log)
                self.assertEqual(scan(data, '1'), ({}, set(), {}, ''))

    def refuse(self, data):
        """The reader names the file and adds nothing. The general search may still find whole graphics programs, never the compute one"""
        found, _, extra, log = scan(data, '2')
        self.assertNotIn(self.stages[1], found.values())
        self.assertTrue(all(s in self.stages for s in found.values()))
        self.assertRegex(log.splitlines()[0], r'\[RED\] /objects\.bin.*RDHS')
        self.assertEqual(extra[0], 'unreadable')
        return list(found.values())

    def test_descriptor(self):
        raw = self.records[1]
        for at, bad in ((8, 1), (12, 0), (44, 0xffffffff), (48 + 512, 0), (48 + 512 + 0x30, 0),
                        (48 + 512 + 0x44, 1), (48 + 512 + 0x58, 0)):
            with self.subTest(at=at):
                self.refuse(static([raw[:at] + words(bad) + raw[at + 4:]]))
        for truncated in (b'', raw[:47], raw[:-1], raw + b'x'):
            self.refuse(material([self.records[0], truncated], 10))

    def test_a_damaged_record_costs_only_itself(self):
        raw = self.records[1]
        data = static([self.records[0], raw[:12] + words(0) + raw[16:], self.records[-1]])
        self.assertEqual(self.refuse(data), [self.stages[0], self.stages[-1]])

    def test_index_and_count(self):
        for version in (5, 8):
            self.refuse(static(self.records, version, 1))
            self.refuse(static(self.records, version, 0xffffffff))
        for offset in (-1, 1, 6):
            self.refuse(material(self.packed, offset=offset))
            self.refuse(material(self.records, 10, offset))

    def test_compressed_extent(self):
        raw, packed = self.packed[1]
        for row in ((raw, packed[:-1]), (raw, packed + b'x'), (raw[:-1], packed), (raw, b'other')):
            self.refuse(material([row]))
        with patch.object(unmarked, 'STREAM_BYTES', len(raw) - 1):
            self.refuse(material([(raw, packed)]))

    def test_loose_compute_is_still_strict(self):
        ctl, code = self.stages[1]
        found, pairs, _, log = scan(b'unknown' + code + ctl + b'xyz', '2')
        self.assertFalse(found or pairs)
        self.assertIn('[RED]', log)

    def test_other_records_survive_stage_eight(self):
        ctl, code = self.stages[1]
        ray = ctl[:0x56] + b'\x08' + ctl[0x57:]
        data = static([self.records[0], payload((ray, code)), self.records[-1]])
        found, pairs, _, log = scan(data, '2')
        loose, _, _, loose_log = scan(code + ray, '2')
        self.assertEqual(list(found.values()), [self.stages[0], *loose.values(), self.stages[-1]], log)
        self.assertFalse(pairs)
        self.assertEqual('stage byte 8' in log, 'stage byte 8' in loose_log)


def frame(key, stage, change=0):
    ctl, code = stage
    data = bytes.fromhex('91688619') + bytes(64) + words(80 + len(ctl) + len(code)) + bytes(8) + ctl + code
    packed = g.zstd.compress(data)
    return words(key, len(packed), 1, len(data) + change) + packed + bytes(-len(packed) % 4)


def variant(*frames):
    return b'GRSC' + words(2) + b'NVNC' + words(2) + b''.join(frames)


def cache(*parts):
    return b'GDSC' + words(4, len(parts)) + b''.join(words(len(p)) + p for p in parts)


def godot_pack(*caches):
    table = bytearray(words(len(caches)))
    data = bytearray(112)
    for j, blob in enumerate(caches):
        name = f'res://.godot/shader_cache/{j}.nvn.cache\0'.encode()
        table += words(len(name)) + name + struct.pack('<QQ16xI', len(data) - 112, len(blob), 0)
        data += blob
    data[:40] = b'GDPC' + words(3, 4, 6, 2, 2) + struct.pack('<QQ', 112, len(data))
    return bytes(data + table)


class Godot(g.ScanCase):
    vs, ps, vs2, ps2 = (g.nvn1(st, i) for i, st in enumerate(('vs', 'ps', 'vs', 'ps'), 31))

    def check(self, data, stages, indices, issue=False):
        self.assert_records(scan(data), stages, issue, links=indices)

    def test_reordered(self):
        stages = self.vs, self.vs2, self.ps2, self.ps
        body = variant(*(frame(i, s) for i, s in zip((9, 7, 7, 9), stages)))
        self.check(godot_pack(cache(b'', body)), stages, [(0, 3), (1, 2)])

    def test_local_scope(self):
        stages = self.vs, self.ps, self.vs2, self.ps2
        separate = [variant(frame(1, s)) for s in stages]
        self.check(godot_pack(cache(*separate[:2]), cache(separate[2]), cache(separate[3])), stages, [])

    def test_ambiguous(self):
        stages = self.vs, self.vs2, self.ps
        self.check(godot_pack(cache(variant(*(frame(8, s) for s in stages)))), stages, [], True)

    def test_bad_span_keeps_independent_stages(self):
        stages = self.vs, self.ps
        for change in (0, 1):
            data = godot_pack(cache(variant(frame(3, self.vs, change), frame(3, self.ps))))
            if not change: data = data[:-28] + struct.pack('<Q', len(data)) + data[-20:]
            self.check(data, stages, [], True)


def item(stage, tail=b'\x01\x01r\0', delta=0):
    ctl, code = stage
    raw = words(len(ctl)) + ctl + words(len(code) + delta) + code + tail
    text = base64.b64encode(raw, altchars=b'%:').rstrip(b'=')
    return b's%d:' % len(text) + text


class Haxe(g.ScanCase):
    stages = g.nvn1('vs', 142), g.nvn1('ps', 143)
    data = b'prefix' + item(stages[0], b'\xff\xff\xff') + item(stages[1], b'\xfe\xfe') + b'\0end'
    path = 'main'

    def test_main(self):
        self.check(self.data, self.stages)

    def test_executable_scan(self):
        with patch.dict(os.environ, DM_SPLIT_NVN='1'), contextlib.redirect_stdout(io.StringIO()) as buf:
            found = gen_more([], self.data, 'main@partition', loose=False)
        self.assertEqual([(ctl, code) for _, _, ctl, code in found], list(self.stages))
        self.assertEqual(buf.getvalue(), '')

    def test_bad_sizes(self):
        a, b = self.stages
        self.check(item(a, delta=1000) + b'\0' + item(b), (b,), True)
        self.check(item(a)[:-100], (), True)
        self.check(b's100:AAAA' + bytes(96), ())


def obj(tag, ctl, code):
    head = bytearray(160)
    head[:16] = b'NNDXDHSC' + words(1, tag)
    struct.pack_into('<4I', head, 0x48, len(head), len(code), len(head) + len(code) + 16, len(ctl))
    return bytes(head) + code + bytes(16) + ctl + b'metadata'


class NndxStages(unittest.TestCase):
    def test_nndx_is_a_single_stage_program(self):
        ctl, code = vs(1)
        head = bytearray(0x80)
        head[:8] = b'NNDXDHSC'
        struct.pack_into('<II', head, 8, 1, 1)
        struct.pack_into('<4I', head, 0x48, len(head), len(code), len(head) + len(code), len(ctl))
        found = []
        shader_blob.scan_blob(bytes(head) + code + ctl, '/shader.bin', found)
        self.assertEqual(found, [('/shader.bin#NNDX', 'vs', ctl, code)])
        self.assertIn('#NNDX', shader_program.SINGLE_STAGE)

    def test_nvn2_graphics(self):
        for tag, st, sph in [(1, 'vs', 0x461), (2, 'ps', 0x1462), (3, 'gs', 0x1061), (2, 'ps', 0x1482)]:
            ctl, code = g.nvn2('vs', 64 + tag, 256, 224)
            code = words(sph) + code[4:]
            data = obj(tag, ctl, code)
            with self.subTest(tag=tag, sph=sph):
                self.assertEqual(nndx_shader(data, 'stage'), ('stage#NNDX', st, ctl, code))
                self.assertEqual(scan(data, '2'), ({g.shader_program.skey(ctl, code): (ctl, code)}, set(), {}, ''))

    def test_code_header_at_wrong_offset_or_wrong_slot(self):
        ctl, code = g.nvn2('ps', 40)
        for tag, body in [(1, code), (3, code), (2, bytes(48) + code[:-48]), (2, words(0x1461) + code[4:])]:
            with self.subTest(tag=tag), self.assertRaisesRegex(SystemExit, 'stage.dat'):
                nndx_shader(obj(tag, ctl, body), 'stage.dat')

    def test_existing_generation_and_compute(self):
        for ctl, code in (g.nvn1('ps', 16), g.nvn2('cs', 42)):
            st = g.shader_program.glslc_stage(ctl, code)
            self.assertEqual(nndx_shader(obj(2 if st == 'ps' else 6, ctl, code), 'stage'),
                             ('stage#NNDX', st, ctl, code))


def nxsd(stages, order, code_order):
    n, table = len(stages), 80
    controls = table + 24 * n
    start = controls + n * 0x880
    data = bytearray(start)
    offsets = {}
    for i in code_order:
        offsets[i] = len(data) - start
        data += stages[i][1]
    data[:32] = b'NXSD' + words(256, len(data), start, 0, n, start - controls, len(data) - start)
    data[40:64] = struct.pack('<3Q', table, controls, start)
    for i, index in enumerate(order):
        data[table + 24 * i:table + 24 * (i + 1)] = words(index * 2176, 0, offsets[index], 0, 0, 0)
        data[controls + 2176 * i:controls + 2176 * (i + 1)] = stages[i][0]
    return data


class IndexedStages(g.ScanCase):
    def check(self, data, stages, issue=False):
        extra, _ = super().check(data, stages, issue)
        if issue:
            self.assertEqual(extra[0], 'unreadable')


class Nxsd(IndexedStages):
    stages = [stage('vs', 36), stage('ps', 37), stage('cs', 38, 512)]
    order = (2, 0, 1)

    def test_permutation(self):
        data = nxsd(self.stages, self.order, (1, 2, 0))
        self.check(data, [self.stages[i] for i in self.order])
        self.assertEqual(scan(data, '2'), ({}, set(), {}, ''))

    def test_versioned_invalid_index(self):
        stages = [g.nvn1('vs', 36, 256, 2176), g.nvn1('ps', 37, 256, 2176)]
        self.check(nxsd(stages, (1, 0), (0, 1)), stages[::-1])
        data = nxsd(stages, (1, 0), (0, 1))
        data[88:92] = words(0)
        self.check(data, [], True)

    def test_unrelated_record_after_marker(self):
        stage = g.nvn1('vs', 36, 256, 2176)
        self.check(b'NXSD' + bytes(60) + b''.join(stage), [stage], True)

    def test_invalid_table(self):
        for at, wrong in ((4, 128), (8, 16), (12, 64), (20, 0xffffffff), (24, 3), (28, 1),
                          (40, 48), (48, 9), (56, 32), (80, 0), (88, 1), (104, 2048), (112, 0)):
            data = nxsd(self.stages, self.order, (1, 2, 0))
            data[at:at + 4] = words(wrong)
            with self.subTest(at=at): self.check(data, [], True)

    def test_bad_compute(self):
        ctl, code = self.stages[-1]
        stages = self.stages[:2] + [(ctl[:0x748] + bytes(12) + ctl[0x754:], code)]
        self.check(nxsd(stages, self.order, (1, 2, 0)), stages[:2], True)


def chunked(d, n=293):
    frames = [g.zstd.compress(bytes(d[i:i + n])) for i in range(0, len(d), n)]
    return b''.join(words(4 + len(frame)) + frame for frame in frames)


def pools(stages):
    main = bytearray(64 + 2 * 132)
    codes = bytearray()
    main[:4] = words(0x1cecf981)
    main[40:48] = words(64 - 40, 196 - 44)
    main[64:72] = words(1, 2)
    main[196:200] = words(1)
    # The vertex and pixel entries use code in reverse order.
    for k in (1, 0, 2):
        at = (72, 80, 200)[k]
        ctl, code = stages[k]
        main[at:at + 8] = words(len(codes), len(main) - at - 4)
        main += ctl
        codes += code
    main[4:8] = words(len(codes))
    return bytes(main), bytes(codes)


class Pools(g.ScanCase):
    stages = [g.nvn1(t, i, n=512 if t == 'cs' else 256) for i, t in enumerate(('vs', 'ps', 'cs'), 209)]

    def check(self, data, stages, issue=False):
        self.assert_records(scan(data), stages, issue, links=[(0, 1)] if stages else [])

    def test_stored_and_chunked(self):
        main, code = pools(self.stages)
        self.check(main + code, self.stages)
        self.check(chunked(main) + chunked(code), self.stages)

    def test_first_frame_with_equal_lengths(self):
        main, code = pools(self.stages)
        # A stored size equal to the raw size looks like a single size-prefixed frame.
        n = next(n for n in range(12, 80) if n == len(chunked(main[:n])))
        self.check(chunked(main[:n]) + chunked(main[n:]) + chunked(code), self.stages)

    def test_bad_compute_preserves_graphics(self):
        ctl, code = self.stages[2]
        ctl = ctl[:0x748] + bytes(12) + ctl[0x754:]
        main, pool = pools(self.stages[:2] + [(ctl, code)])
        self.check(chunked(main) + chunked(pool), self.stages[:2], True)

    def test_pool_boundary_is_not_a_whole_record(self):
        # The last control has the same size and stage as the first code, but references a different slot.
        first, second = g.nvn1('vs', 230), g.nvn1('vs', 231)
        main, code = pools([first, second, g.nvn1('vs', 232)])
        main = main[:72] + words(1) + main[76:]
        self.check(main + code, [], True)
        self.check(chunked(main + code, len(main) + len(code) - 2) + chunked(code), [], True)

    def test_unrelated_record_after_marker(self):
        stage = self.stages[0]
        found, pairs, extra, log = scan(words(0x1cecf981) + bytes(60) + b''.join(stage))
        self.assertEqual(list(found.values()), [stage], log)
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), 1, log)
        self.assertEqual(extra[0], 'unreadable')

    def test_bad_range(self):
        main, code = pools(self.stages)
        for at, value in ((4, len(code) + 1), (44, 20), (72, 1), (76, 0), (200, len(code))):
            bad = bytearray(main)
            struct.pack_into('<I', bad, at, value)
            with self.subTest(at=at): self.check(chunked(bad) + chunked(code), [], True)
        self.check((chunked(main) + chunked(code))[:-1], [], True)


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


class Phyre(IndexedStages):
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


def tiger_library(stage, version, metadata=b''):
    ctl, code = stage
    n = 24 + len(metadata) + len(code) + len(ctl)
    record = words(0xbaadf00d, n, 0, 0, len(code) << 16, len(ctl) | 0x2000000) + metadata + code + ctl
    table = words(12) if version == 1 else words(24, 0xffffffff, 24, 0xffffffff)
    return words(version, len(table), len(table) + n + 8) + table + record


def tiger_pack(data):
    left, right = data[:73], data[73:]
    compressed = zlib.compress(right)
    table = words(len(left) << 8 | 1, len(left), len(right) << 8 | 2, len(compressed))
    return b'CDRM' + words(0, 2, 0) + table + left + bytes(-len(left) % 16) + compressed


def parts(a, b, extra=b''):
    refs = words(9 << 24, 2049, len(a), 0, 9 << 24 | 1, 6145, len(b), 0) + extra
    n = len(refs) // 16
    directory = words(22, 4, 2, 0, 0, 0, n, 0) + bytes(20 * n) + b'path\0\0' + refs
    index = b'TAFS' + words(3, 2, 1, 0) + b'nx-dev'.ljust(32, b'\0') + words(0, 0, len(directory), 2048)
    return {'data.000.tiger': index.ljust(2048, b'\0') + directory,
            'data.001.tiger': (bytes(2048) + a).ljust(6144, b'\0') + b}


def scan_parts(files, want=None):
    with tempfile.TemporaryDirectory() as root, patch.object(g.split_config, 'GENERIC', True), \
            patch.dict(os.environ, DM_SPLIT_NVN='1', DM_SPLIT_GENERIC='1'):
        items, found, pairs = [], {}, set()
        for rel, data in files.items():
            path = Path(root) / rel
            path.write_bytes(data)
            items.append((str(path), rel))
        with contextlib.redirect_stdout(io.StringIO()) as log:
            jobs, rest = g.scan_jobs.scan_jobs(items, want=want)
            for job in [*jobs, *rest]:
                _, shaders, links, _ = g.scan_files.scan_file(job)
                found.update((k, (v[2], g.shader_program.entry_code(v))) for k, v in shaders.items())
                pairs |= links
        return [j[1] for j in jobs], found, pairs, log.getvalue()


class Tiger(g.ScanCase):
    stages = [g.nvn1(st, k) for k, st in enumerate(('ps', 'vs'), 203)]
    first, second = tiger_library(stages[0], 1), tiger_library(stages[1], 2, b'attributes')

    def check(self, files, stages, issue=False, want=None):
        jobs, found, pairs, log = scan_parts(files, want)
        self.assert_records((found, pairs, {}, log), stages, issue, 'data.001.tiger')
        return jobs

    def test_multiple_parts_and_repeated_references(self):
        a, b = tiger_pack(self.first), tiger_pack(self.second)
        files = parts(a, b, words(9 << 24, 2049, len(a), 0))
        self.assertEqual(self.check(files, self.stages), ['data.001.tiger'] * 2)
        self.check(files, self.stages, want={'data.001.tiger'})
        self.check(files, [], want={'data.000.tiger'})

    def test_damaged_library_preserves_its_neighbour(self):
        bad = self.first[:12] + words(16) + self.first[16:]
        tiny = self.first[:32] + words(1 << 16) + self.first[36:]
        for body in (tiger_pack(self.first)[:-1], tiger_pack(self.first) + b'x', tiger_pack(bad), tiger_pack(tiny)):
            self.check(parts(body, tiger_pack(self.second)), self.stages[1:], True)

    def test_non_index_still_scanned(self):
        self.check({'data.000.tiger': b'other' + b''.join(self.stages[0])}, self.stages[:1])


def index(*names):
    return b''.join(bytes([len(name)]) + name for name in names)


def files(raw, cut):
    return {'b.mt': raw[cut:], 'part.mt.index': index(b'a.mt', b'b.mt'), 'a.mt': raw[:cut]}


class MtVolumes(g.ScanCase):
    def check(self, data, stages=(), bad=False, want=None):
        jobs, found, pairs, log = scan_parts(data, want=want)
        self.assert_records((found, pairs, {}, log), stages, bad, '.mt')
        return jobs

    def test_cuts(self):
        for data in package(), deflate(package()):
            for at in (1, 4, 12, 19, len(data) // 2, len(data) - 1):
                with self.subTest(at=at, size=len(data)):
                    self.assertEqual(self.check(files(data, at), shaders()), ['part.mt.index'])

    def test_single_and_targeted(self):
        d = deflate(package())
        self.check({'single.mt': d}, shaders())
        self.check(files(d, 3), shaders(), want={'part.mt.index'})
        self.check(files(d, 3), want={'other.mt'})
        stage = g.nvn1('vs', 57)
        self.check({'other.mt': b''.join(stage)}, [stage])

    def test_unsafe_or_missing_names(self):
        for names in ((b'../a.mt',), (b'b\\c.mt',), (b'\xff.mt',), (b'a.mt', b'a.mt'), (b'absent.mt',), (b'a.mt\0',)):
            with self.subTest(names=names):
                self.check({'part.mt.index': index(*names), 'a.mt': bytes(5)}, bad=True)
        self.check({'part.mt.index': b'\x08a.mt'}, bad=True)

    def test_incomplete_frame_and_limits(self):
        d = deflate(package())
        for bad in (d[:-1], d + b'x', d + d, bytes(35), d[:11]):
            with self.subTest(n=len(bad)): self.check(files(bad, 4), bad=True)
        with patch.object(unmarked, 'STREAM_BYTES', len(package()) - 1):
            self.check(files(d, 8), bad=True)
        with patch.object(unmarked, 'FILE_INPUT', len(d) - 1):
            self.check(files(d, 8), bad=True)

    def test_invalid_loose_deflate(self):
        d = deflate(package())
        for bad in d[:-1], d + b'extra':
            with self.subTest(n=len(bad)): self.check({'a.mt': bad}, bad=True)

    def test_many_output_chunks(self):
        d = deflate(package())
        with patch('shader_mt.STEP', 23):
            self.check(files(d, 3), shaders())

    def test_standalone_follows_index(self):
        a = files(deflate(package()), 3)
        b = g.nvn1('vs', 58)
        a['other.mt'] = b''.join(b)
        self.check(a, [*shaders(), b])


if __name__ == '__main__':
    unittest.main()
