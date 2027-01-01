"""ZIP members, local headers, VZIP chains and gzip sources."""
import contextlib
import gzip
import io
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile
import zlib
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
import split_samples as g
from split_samples import deflate, nvn2_stage, program, replace, scan, scan_zip, words
import decomp
import game_archives
import scan_files
import shader_objects
import shader_split
import shader_zip
import split_decoder


def zip_member(data, separator=b'\\', method=zipfile.ZIP_DEFLATED):
    name = 'shaders/main.bin'
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w', method) as z:
        z.writestr(name, data)
    return buf.getvalue().replace(name.encode(), name.encode().replace(b'/', separator), 1)


class ZipNames(unittest.TestCase):
    stages = g.nvn1('vs', 164), g.nvn1('ps', 165)
    body = program(stages)

    def test_separator(self):
        keys = [g.shader_program.skey(*s) for s in self.stages]
        for method in (zipfile.ZIP_DEFLATED, zipfile.ZIP_STORED):
            found, pairs, _, log = scan_zip(zip_member(self.body, method=method))
            self.assertEqual(list(found.items()), list(zip(keys, self.stages)))
            self.assertEqual(pairs, {tuple(keys)})
            self.assertEqual(log, '')

    def test_crc_and_distinct_name(self):
        data = bytearray(zip_member(self.body, method=zipfile.ZIP_STORED))
        data[data.index(self.body) + 19] ^= 1
        for bad in (data, zip_member(self.body, b'-')):
            found, pairs, extra, log = scan_zip(bad)
            self.assertFalse(found or pairs)
            self.assertEqual(extra[0], 'unreadable')
            self.assertEqual(log.count('[RED]'), 1, log)
            self.assertIn('shaders/main.bin', log)


def cpck(items):
    table, body = bytearray(), bytearray()
    for i, (packed, data) in enumerate(items):
        table += words(i, len(data) | (0x8c000000 if packed else 0), 16 + len(body))
        body += data
    return b'CPCK' + words(10, len(items), len(body) + 16) + body + table


def literals(raw):
    return words(len(raw)) + b''.join(b'\xff' + raw[i:i + 8] for i in range(0, len(raw), 8))


class Cpck(g.ScanCase):
    stages = [g.nvn1(t, tag) for t, tag in (('vs', 171), ('ps', 172))]
    data = [b'\1\1' + bytes(106) + code + ctl for ctl, code in stages]

    def test_inside_and_outside_zip(self):
        body = cpck([(True, literals(self.data[0])), (False, self.data[1])])
        self.assert_records(scan(body), self.stages)
        self.assert_records(scan_zip(zip_member(body)), self.stages)

    def test_seed_and_overlap(self):
        from shader_cpck import expand
        # Read three spaces from the initialized dictionary, write an x, then copy it five times.
        self.assertEqual(expand(b'\2\0\0x\xf1\xf2', 9), b'   xxxxxx')

    def test_damage(self):
        for bad in (literals(self.data[0])[:-1], words(1 << 30), words(1) + b'\0\0\0'):
            self.assert_records(scan(cpck([(True, bad), (True, literals(self.data[1]))])), self.stages[1:], True)
        body = cpck([(True, literals(self.data[0]))])
        self.assert_records(scan(body[:-4] + words(8)), [], True)


def sdc(payload, pad=bytes(7)):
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


class Sdc(g.ScanCase):
    stages = [g.nvn1(t, tag) for t, tag in (('vs', 181), ('ps', 182))]

    def check(self, data, stages, issue=False):
        self.assert_records(scan_zip(data), stages, issue, 'compiled.SDC')

    def test_both_tables(self):
        a, b = self.stages
        for wrapper in (indexed([record(a), record(b)]), combined(b'pre' + record(a) + record(b))):
            for pad in (b'', bytes(7)):
                self.check(sdc(wrapper, pad), self.stages)
        ctl, code = b
        self.check(sdc(indexed([record(b, bytes(24))])), [(ctl + bytes(24), code)])

    def test_suffix_is_not_a_signature(self):
        found, _, _, log = scan_zip(sdc(program(self.stages), b''))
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
        found, pairs, _, log = scan_zip(sdc(indexed([record(s) for s in stages])), '2')
        self.assertEqual(list(found.values()), stages)
        self.assertFalse(pairs)
        self.assertEqual(log, '')

    def test_bad_fields(self):
        raw = record(self.stages[0])
        index, block = bytearray(indexed([raw])), bytearray(combined(raw))
        index[20:24] = words(2)
        block[8:12] = words(len(raw) - 1)
        for data in (sdc(index), sdc(block), sdc(indexed([raw]), b'\0x'), sdc(combined(raw)[:-1])):
            self.check(data, [], True)

    def test_broken_member(self):
        a, b = self.stages
        data = sdc(indexed([record(a, delta=4), record(b)]))
        self.check(data, [b], True)
        data[data.index(b'PK\1\2') + 16] ^= 1
        self.check(data, [], True)


def octane(records, count=None):
    f = io.BytesIO()
    with zipfile.ZipFile(f, 'w', zipfile.ZIP_DEFLATED) as z:
        for i, (ctl, code) in enumerate(records):
            z.writestr('entry%d' % i, struct.pack('<Q', len(ctl)) + ctl + code)
    n = len(records)
    return b'PK\xff\xff' + words(n if count is None else count) + bytes(n * 8) + f.getvalue()


def scan_directory(data):
    with tempfile.TemporaryDirectory() as root, patch.object(g.split_config, 'GENERIC', True), \
            patch.dict(os.environ, DM_SPLIT_NVN='1', DM_SPLIT_GENERIC='1'):
        path = Path(root) / 'data.bin'
        path.write_bytes(data)
        found, pairs = {}, set()
        with contextlib.redirect_stdout(io.StringIO()) as log:
            jobs, regular = g.scan_jobs.scan_jobs([(str(path), path.name)])
            for job in [*jobs, *regular]:
                _, keys, links, _ = g.scan_files.scan_file(job)
                found.update((k, (v[2], g.shader_program.entry_code(v))) for k, v in keys.items())
                pairs |= links
        return bool(jobs), found, pairs, log.getvalue()


class Octane(unittest.TestCase):
    stages = [g.nvn1(t, i) for i, t in enumerate(('vs', 'ps'), 190)]

    def test_range_jobs(self):
        jobs, found, pairs, log = scan_directory(octane(self.stages))
        self.assertTrue(jobs)
        self.assertEqual(list(found.values()), self.stages)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in self.stages])
        self.assertFalse(pairs)
        self.assertEqual(log, '')

    def test_headerless_compute_in_complete_member(self):
        ctl, code = g.nvn1('cs', 193, n=512, own=0x838)
        ctl = ctl[:4] + bytes(4) + ctl[8:]
        code = words(0xe22007f0) + code[4:]
        jobs, found, pairs, log = scan_directory(octane([(ctl, code)]))
        self.assertTrue(jobs)
        self.assertEqual(list(found.values()), [(ctl, code)])
        self.assertFalse(pairs)
        self.assertEqual(log, '')
        jobs, found, _, log = scan_directory(octane([(ctl, bytes(len(code)))]))
        self.assertTrue(jobs)
        self.assertFalse(found)
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_count(self):
        jobs, _, _, log = scan_directory(octane(self.stages, 1))
        self.assertFalse(jobs)
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_short_code(self):
        a, b = self.stages
        jobs, found, pairs, log = scan_directory(octane([(a[0], a[1][:-1]), b]))
        self.assertTrue(jobs)
        self.assertEqual(list(found.values()), [b])
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), 1, log)
        self.assertIn('entry0', log)


def entry(stage, kind=0, *, method=8, extra=b'', data=None):
    ctl, code = stage
    raw = words(0xc69e1ce8, kind, len(ctl), len(code), 0, 0) + ctl + code
    payload = data if data is not None else deflate(raw)
    name = (b'VS', b'HS', b'DS', b'GS', b'PS', b'CS')[kind] + b'.1212121212121212.shader'
    header = struct.pack('<4sHHH4xIIIHH', b'PK\x03\x04', 20, 0, method, zlib.crc32(raw), len(payload),
                         len(raw), len(name), len(extra))
    return header + name + extra + payload


class LocalZip(g.ScanCase):
    a = g.nvn1('vs', 82)
    b = g.nvn1('ps', 15)
    c = g.nvn1('cs', 94, n=512)
    path = '00'

    def check(self, data, stages, issue=False, rel=None):
        extra, log = super().check(data, stages, issue, rel)
        if not issue:
            self.assertEqual((extra, log), ({}, ''))

    def test_store_main_and_unrelated_bytes(self):
        body = bytes(58) + entry(self.a, extra=b'ignored') + bytes(391) + entry(self.b, 4) + entry(self.c, 5)
        for name in ('9B', 'path/00', 'main'):
            self.check(body, [self.a, self.b, self.c], rel=name)
        self.check(b''.join(self.a) + entry(self.b, 4), [self.a, self.b], rel='main')
        self.check(bytes(58) + b'PK\x03\x04' + bytes(500), [])

    def test_wrapped_members_in_a_complete_directory(self):
        file = io.BytesIO()
        with zipfile.ZipFile(file, 'w', zipfile.ZIP_DEFLATED) as z:
            for s, t in [(self.a, 0), (self.b, 4)]:
                local = entry(s, t)
                z.writestr(local[30:56].decode('ascii'), zlib.decompress(local[56:], -15))
        jobs, found, pairs, log = scan_directory(file.getvalue())
        self.assertTrue(jobs)
        self.assertEqual(list(found.items()), [(g.shader_program.skey(*s), s) for s in [self.a, self.b]], log)
        self.assertEqual((pairs, log), (set(), ''))

    def test_directory_follows_an_independent_entry(self):
        local = entry(self.a)
        file = io.BytesIO()
        with zipfile.ZipFile(file, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr('ordinary', g.record([self.c]))
        jobs, found, pairs, log = scan_directory(local + file.getvalue())
        self.assertTrue(jobs)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in [self.c, self.a]])
        self.assertEqual((pairs, log), (set(), ''))

    def test_local_only_reports_a_bad_record_once(self):
        for body, n, errors in [(entry(self.a), 1, 0), (entry(self.a)[:-1], 0, 1)]:
            with self.subTest(errors=errors):
                _, found, pairs, log = scan_directory(body)
                self.assertEqual(len(found), n)
                self.assertFalse(pairs)
                self.assertEqual(log.count('[RED]'), errors, log)

    def test_older_control_and_unavailable_decoder(self):
        stage = replace(self.a[0][:2001], 0x20, 2001), self.a[1]
        self.check(bytes(58) + entry(stage), [stage])
        with patch.object(split_decoder, 'oodle', side_effect=SystemExit('[RED] unavailable')):
            self.check(bytes(58) + entry(self.a, method=27) + entry(self.b, 4), [self.b], True)

    def test_checksums_extents_and_neighbours(self):
        ok = entry(self.a)
        n = len(ok) - 56
        for broken in (replace(ok, 14, 1), replace(ok, 18, n + 1), replace(ok, 22, 0xffffffff),
                       ok.replace(b'VS.', b'PS.'), entry(self.a, 4), entry(self.a, method=7),
                       entry((replace(self.c[0], 0x754, 0xffffffff), self.c[1]), 5),
                       entry((self.a[0], self.a[1][:4])), entry((replace(self.c[0], 0x748, 0), self.c[1]), 5)):
            self.check(bytes(58) + broken + bytes(8) + entry(self.b, 4), [self.b], True)
        self.check(bytes(58) + ok[:-1], [], True)

    def test_total_decode_is_bounded_and_short_entries_are_reported(self):
        from shader_local_zip import unmarked
        with patch.object(unmarked, 'FILE_BYTES', 24 + sum(map(len, self.a))):
            self.check(bytes(58) + entry(self.a) + entry(self.b, 4), [self.a], True)
        with patch.object(unmarked, 'FILE_TRIES', 1):
            self.check(bytes(58) + entry(self.a) + entry(self.b, 4), [self.a], True)

    def test_decoder_uses_authoritative_size_and_still_checks_crc(self):
        ok = entry(self.a, method=27, data=b'opaque')
        raw = zlib.decompress(entry(self.a)[56:], -15)
        with patch.object(split_decoder, 'oodle', return_value=raw) as decode:
            self.check(bytes(58) + ok, [self.a])
            decode.assert_called_once_with(b'opaque', len(raw))
            self.check(bytes(58) + replace(ok, 14, 0), [], True)

    def test_store_without_index_keeps_ordinary_programs(self):
        with patch.object(g.split_config, 'WORKER_FILE', 64):
            self.check(bytes(58) + entry(self.a) + bytes(99) + b''.join(self.b), [self.b, self.a], rel='2B')

    def test_local_header_owned_by_one_range(self):
        body = bytes(58) + entry(self.a) + bytes(75) + entry(self.b, 4)
        with tempfile.TemporaryDirectory() as tmp, patch.object(g.split_config, 'GENERIC', True), \
                patch.object(g.split_config, 'WORKER_FILE', 64), patch.dict(os.environ, DM_SPLIT_NVN='1'):
            path = Path(tmp) / '2B'
            path.write_bytes(body)
            index = Path(tmp) / '0A'
            index.write_bytes(bytes.fromhex('bf b3 00 aa') + bytes(64))
            files = [(str(p), p.name) for p in (path, index)]
            jobs, small = g.scan_jobs.scan_jobs(files, {path.name})
            self.assertFalse(list(small))
            self.assertGreater(len(jobs), 1)
            keys = []
            for job in jobs:
                with contextlib.redirect_stdout(io.StringIO()) as log:
                    _, found, pairs, extra = g.scan_files.scan_file(job)
                self.assertEqual((pairs, extra, log.getvalue()), (set(), {}, ''))
                keys.extend((k, v[2], g.shader_program.entry_code(v)) for k, v in found.items())
            self.assertEqual(keys, [(g.shader_program.skey(*s), *s) for s in (self.a, self.b)])


CHUNK = 0x10000


def viper(ctl, code):   # the engine's shader binary: magic, code length, control length, 0, a 64-bit hash, code, control
    return b'\x91\x68\x86\x19' + struct.pack('<IIIQ', len(code), len(ctl), 0, 0x1234567887654321) + code + ctl


def chained(data):
    """The member as the engine stores it: [u32 length][LZ4 block] per 64 KB chunk, each block compressed against the previous chunk; a chunk that would not shrink is stored raw"""
    out, prev = bytearray(), b''
    for at in range(0, len(data), CHUNK):
        chunk = data[at:at + CHUNK]
        block = g.block(chunk, dict=prev) if prev else g.block(chunk)
        if len(block) >= len(chunk): block = chunk
        out += struct.pack('<I', len(block)) + block; prev = chunk
    return bytes(out)


def vzip(members, preamble=0x40):
    """A zip with a VZIP preamble: members = [(name, bytes on disk, file size, CRC of the data, method)]"""
    out = bytearray(b'VZIP' + bytes(preamble - 4)); central = bytearray()
    for name, disk, size, crc, method in members:
        nm = name.encode(); at = len(out)
        out += struct.pack('<4sHHHHHIIIHH', b'PK\x03\x04', 45, 0, method, 0, 0, crc, len(disk), size, len(nm), 0) + nm + disk
        central += struct.pack('<4sHHHHHHIIIHHHHHII', b'PK\x01\x02', 45, 45, 0, method, 0, 0, crc, len(disk), size, len(nm), 0, 0, 0, 0, 0, at) + nm
    cd = len(out); out += central
    out += struct.pack('<4sHHHHIIH', b'PK\x05\x06', 0, 0, len(members), len(members), len(central), cd, 0)
    return bytes(out)


def member(name, data, chain=True):
    disk = chained(data) if chain else data
    return (name, disk, len(data), zlib.crc32(data) & 0xffffffff, 0)


class ViperZip(unittest.TestCase):
    def scan(self, data, names, rel='data.zip'):
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()) as log:
            path = Path(t) / 'data.zip'; path.write_bytes(data)
            jobs, zips = shader_zip.zip_jobs([(str(path), rel)])
            self.assertEqual(zips, {str(path)}); self.assertEqual(sorted(n for _, _, (_, ns) in jobs for n in ns), sorted(names))
            result = scan_files.scan_file((str(path), rel, (game_archives.ZIP, tuple(names))))
        return result, log.getvalue()

    def test_chained_members_hold_the_shaders(self):
        vs, ps = viper(*nvn2_stage(0x0461)), viper(*nvn2_stage(0x1462))
        big = viper(*nvn2_stage(0x0461, code_words=CHUNK // 4))   # over three chunks: the second and third decode against their predecessors
        self.assertGreater(len(big), 2 * CHUNK)
        data = vzip([member('8a2c93ccb633872a', vs), member('f34d11d5e85cc264', big), member('aa31b510cc6cebaa', ps, chain=False), member('d723ca0f3b93c5c0', b'{\n\t"segments": []\n}')])
        (rel, keys, pairs, extra), log = self.scan(data, ['8a2c93ccb633872a', 'f34d11d5e85cc264', 'aa31b510cc6cebaa', 'd723ca0f3b93c5c0'])
        self.assertEqual(log, ''); self.assertEqual(extra, {})
        self.assertEqual(sorted(v[1] for v in keys.values()), ['ps', 'vs', 'vs'])
        self.assertTrue(all('#VIPER' in v[0] for v in keys.values()))
        self.assertEqual({v[0].rsplit('/', 1)[1].split('#')[0] for v in keys.values()}, {'8a2c93ccb633872a', 'f34d11d5e85cc264', 'aa31b510cc6cebaa'})
        self.assertEqual(pairs, set())   # single-stage programs pair at draw time
        self.assertEqual(shader_split.group('/data.zip/8a2c93ccb633872a'), shader_split.group('/data.zip/x'))

    def test_a_damaged_chunk_is_a_red_line_not_an_exception(self):
        disk = bytearray(chained(viper(*nvn2_stage(0x0461)))); disk[8] ^= 0xff
        data = vzip([('8a2c93ccb633872a', bytes(disk), len(viper(*nvn2_stage(0x0461))), 0, 0), member('aa31b510cc6cebaa', viper(*nvn2_stage(0x1462)))])
        (rel, keys, pairs, extra), log = self.scan(data, ['8a2c93ccb633872a', 'aa31b510cc6cebaa'])
        self.assertEqual([v[1] for v in keys.values()], ['ps'])   # the damaged member costs itself, not the others of its range
        self.assertEqual(extra[0], 'unreadable'); self.assertIn('8a2c93ccb633872a', log); self.assertIn('[RED]', log)

    def test_a_newer_zip_version_is_no_stop(self):
        data = vzip([member('a', b'text')]).replace(struct.pack('<4sHH', b'PK\x01\x02', 45, 45), struct.pack('<4sHH', b'PK\x01\x02', 64, 64))
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()) as log:
            path = Path(t) / 'a.pak'; path.write_bytes(data)
            self.assertEqual(shader_zip.zip_jobs([(str(path), 'a.pak')]), ([], set()))
        self.assertIn('zip file version 6.4', log.getvalue())

    def test_a_shader_binary_that_does_not_add_up_is_not_one(self):
        ctl, code = nvn2_stage(0x1462)
        self.assertIsNone(shader_objects.viper_shader(viper(ctl, code) + b'\0', 'x'))   # a trailing byte: the lengths do not add up
        self.assertIsNone(shader_objects.viper_shader(viper(ctl[:0x20], code), 'x'))   # too short a control section
        self.assertEqual([(s, len(c), len(k)) for _, s, c, k in shader_objects.viper_shader(viper(ctl, code), 'x')], [('ps', len(ctl), len(code))])

    def test_cli_counts_the_members(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); rom = root / 'RomFS'; rom.mkdir(); main = root / 'main'; main.write_bytes(b'NSO0' + bytes(0xfc))
            (rom / 'data.zip').write_bytes(vzip([member('8a2c93ccb633872a', viper(*nvn2_stage(0x0461))), member('aa31b510cc6cebaa', viper(*nvn2_stage(0x1462)))]))
            dest = root / 'out'; dest.mkdir(); outputs = [dest / n for n in ('pkg', 'map.tsv', 'facts.tsv', 'pairs.tsv', 'pso.tsv')]
            proc = subprocess.run([sys.executable, REPO / 'prepare/shaders/shader_split.py', rom, main, *outputs], capture_output=True, text=True, env=dict(os.environ, DM_GAME='0400E88025B1A000', J='2'))
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr); self.assertNotIn('[RED]', proc.stdout + proc.stderr)
            self.assertIn('shaders: 2 (', proc.stdout)
            self.assertIn('/data.zip/8a2c93ccb633872a#VIPER', (dest / 'map.tsv').read_text())


def u8_archive():
    """One synthetic GLSLC program in a Wii U8 archive, as in Shaders/Shaders.arc.gz."""
    shader = program([g.vs(15), g.ps(15)]); names = b'\0program.glslc\0'; data_offset = 0x60
    header = struct.pack('>4I', 0x55aa382d, 0x20, 24 + len(names), data_offset) + bytes(16)
    nodes = struct.pack('>6I', 0x01000000, 0, 2, 1, data_offset, len(shader)) + names
    return header + nodes + bytes(data_offset - len(header) - len(nodes)) + shader


class GzipSources(unittest.TestCase):
    def scan(self, data, name='Shaders/Shaders.arc.gz'):
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()) as log:
            path = Path(t) / 'source'; path.write_bytes(data)
            result = scan_files.scan_file((str(path), name))
        return result, log.getvalue()

    def test_magic_not_filename_selects_gzip(self):
        raw = u8_archive(); (rel, keys, pairs, extra), log = self.scan(raw)
        self.assertEqual({value[1] for value in keys.values()}, {'vs', 'ps'})
        self.assertEqual(len(keys), 2); self.assertEqual(len(pairs), 1); self.assertEqual(log, '')
        for name in (rel, 'Shaders/opaque.bin'):
            with self.subTest(name=name):
                (got_rel, got_keys, got_pairs, got_extra), log = self.scan(gzip.compress(raw), name)
                self.assertEqual(got_rel, name); self.assertEqual(log, '')
                self.assertEqual({k: v[1:] for k, v in got_keys.items()}, {k: v[1:] for k, v in keys.items()})
                self.assertEqual(got_pairs, pairs); self.assertEqual(got_extra, extra)

    def test_gzip_timestamp_is_not_an_inner_compression_header(self):
        raw = u8_archive(); expected = self.scan(raw)
        for magic in (decomp.ZSTD_MAGIC, decomp.LZ4_FRAME_MAGIC):
            with self.subTest(timestamp=magic.hex()):
                self.assertEqual(self.scan(gzip.compress(raw, mtime=int.from_bytes(magic, 'little'))), expected)

    def test_concatenated_members_form_one_shader_source(self):
        raw = u8_archive(); cut = len(raw) // 2
        compressed = gzip.compress(raw[:cut]) + gzip.compress(raw[cut:])
        self.assertEqual(self.scan(compressed), self.scan(raw))

    def test_damaged_members_are_named_without_partial_shaders(self):
        raw = u8_archive(); packed = gzip.compress(raw); bad_crc = bytearray(packed); bad_crc[-8] ^= 1
        for label, data in [('CRC', bytes(bad_crc)), ('footer', packed[:-4]), ('later member', packed + bytes(bad_crc)), ('trailing garbage', packed + b'garbage')]:
            with self.subTest(damage=label):
                (rel, keys, pairs, extra), log = self.scan(data)
                self.assertEqual((keys, pairs), ({}, set()))
                self.assertIsInstance(extra, tuple); self.assertEqual(extra[0], 'unreadable')
                self.assertIn('invalid gzip stream', extra[1]); self.assertIn(rel, extra[1])
                self.assertTrue(log.startswith('[RED] /Shaders/Shaders.arc.gz: invalid gzip stream'))

    def test_compressible_file_without_shaders_is_not_unreadable(self):
        data = gzip.compress(bytes(4 << 20))   # about 1000x, far beyond NEST times the file: an unreadable file would stop a registered game's build
        self.assertGreater(4 << 20, decomp.NEST * len(data))
        (_, keys, pairs, extra), log = self.scan(data)
        self.assertEqual((keys, pairs, extra, log), ({}, set(), {}, ''))

    def test_decoded_byte_budget_allows_exact_limit(self):
        with mock.patch.object(decomp, 'GZIP_FLOOR', 1 << 20):
            (_, keys, pairs, extra), log = self.scan(gzip.compress(bytes(1 << 20)))
        self.assertEqual((keys, pairs, extra, log), ({}, set(), {}, ''))

    def test_decoded_byte_budget_counts_all_members(self):
        for data in [gzip.compress(bytes((1 << 20) + 1)), gzip.compress(bytes(1 << 20)) + gzip.compress(b'x')]:
            with self.subTest(members=len(data)), mock.patch.object(decomp, 'GZIP_FLOOR', 1 << 20):
                (_, keys, pairs, extra), log = self.scan(data)
                self.assertEqual((keys, pairs), ({}, set())); self.assertIsInstance(extra, tuple); self.assertEqual(extra[0], 'unreadable')
                self.assertIn('expands beyond', extra[1]); self.assertIn('0x100000', log)

    def test_cli_matches_uncompressed_archive_outputs(self):
        with tempfile.TemporaryDirectory() as t:
            root = Path(t); rom = root / 'RomFS'; (rom / 'Shaders').mkdir(parents=True)
            source = rom / 'Shaders/Shaders.arc.gz'; main = root / 'main'; main.write_bytes(b'NSO0' + bytes(0xfc))
            results = []
            for label, data in [('plain', u8_archive()), ('gzip', gzip.compress(u8_archive()))]:
                source.write_bytes(data); dest = root / label; dest.mkdir()
                out = [dest / n for n in ('pkg', 'map.tsv', 'facts.tsv', 'pairs.tsv', 'pso.tsv')]
                proc = subprocess.run([sys.executable, REPO / 'prepare/shaders/shader_split.py', rom, main, *out], capture_output=True, text=True,
                                      env=dict(os.environ, DM_GAME='0100C1F0051B6000', J='2'))
                self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr); self.assertNotIn('[RED]', proc.stdout + proc.stderr)
                self.assertIn('shaders: 2 (', proc.stdout)
                results.append({str(p.relative_to(dest)): p.read_bytes() for p in dest.rglob('*') if p.is_file()})
            self.assertEqual(results[0], results[1])


_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '0100199023B2E000'   # shader_split loads a profile at import; other tests expect no default game


def chunked(data, size=0x4000):
    out = b''
    for o in range(0, len(data), size):
        z = zlib.compress(data[o:o + size]); out += struct.pack('<I', len(z)) + z
    return out + bytes(4)


class GustGz(unittest.TestCase):
    def test_chunks_are_joined(self):
        data = bytes(range(256)) * 200   # 51,200 bytes: three full chunks and a short one
        self.assertEqual(decomp.gust_gz(chunked(data)), data)

    def test_other_forms_are_left_alone(self):
        data = b'CRAE' + bytes(60)
        self.assertIsNone(decomp.gust_gz(data))                              # a stored CRAE archive
        self.assertIsNone(decomp.gust_gz(b'\x1f\x8b\x08\x00' + bytes(60)))   # a gzip file
        self.assertIsNone(decomp.gust_gz(chunked(data)[:-4]))                # no zero length at the end
        self.assertIsNone(decomp.gust_gz(chunked(data) + b'more'))           # bytes after the zero length
        z = zlib.compress(data); self.assertIsNone(decomp.gust_gz(struct.pack('<I', len(z) + 4) + z + b'junk' + bytes(4)))   # a chunk that is not one whole zlib stream

    def test_scan_reads_the_inflated_file(self):
        inner = b'archive ' + b'\x91\x68\x86\x19' + bytes(64)
        seen = []
        real = scan_files.glslc_shaders
        scan_files.glslc_shaders = lambda d, label, need=True, skip=(): seen.append(bytes(d)) or []
        try:
            with tempfile.TemporaryDirectory() as t:
                p = os.path.join(t, 'pe_pack.elixir.gz')
                with open(p, 'wb') as f: f.write(chunked(inner))
                scan_files.scan_file_in((p, 'Data/NX/PostEffect/pe_pack.elixir.gz'))
        finally: scan_files.glslc_shaders = real
        self.assertEqual(seen, [inner])


if __name__ == '__main__':
    unittest.main()
