"""Resource bundles, block indexes and file-level codec selection."""
import base64
import contextlib
import importlib.util
import io
import lzma
import os
import struct
import tempfile
import unittest
from unittest.mock import patch
import zlib
from pathlib import Path
from unittest import mock

import split_samples as g
from split_samples import bnsh, old_stage, ps, replace, vs, words
from app.tests.test_nup import write_nup
from prepare.tests.test_unity_text_glslc import glslc_output
import bundle_members
import decomp
import drp
import game_archives
import game_freak
import scan_cache
import scan_files
import scan_jobs
import shader_archives
import shader_blob
import shader_exefs
import shader_program
import shader_resources
import split_decoder


_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '010029B0118E8000'   # shader_split loads a profile at import; other tests expect no default game


def bundle(resources, compressed=True, version=3):
    """resources: [(id, type, [block 0 bytes, block 1 bytes, …])] → a bnd2 file: header, 0x50-byte entries, then each block's data area"""
    n, eoff = len(resources), 0x30
    areas = [b'', b'', b'', b'']; entries = []
    for rid, typ, blocks in resources:
        sizes, offs = [0] * 4, [0] * 4
        for k, raw in enumerate(blocks):
            if not raw: continue
            data = zlib.compress(raw) if compressed else raw
            offs[k] = len(areas[k]); sizes[k] = len(data) | 0x30000000   # the alignment in the top nibble
            areas[k] += data
        entries.append(struct.pack('<QQ4I4I4IIIHBB', rid, 0, *[len(b) for b in blocks] + [0] * (4 - len(blocks)), *sizes, *offs, 0, typ, 0, 0, 0) + bytes(4))   # 0x4c bytes of fields, padded to 0x50
    base = eoff + n * 0x50; datoff = []
    for a in areas: datoff.append(base); base += len(a)
    head = struct.pack('<4sIIIII4II', b'bnd2', version, 1, base, n, eoff, *datoff, 1 if compressed else 0) + bytes(4)
    return head + b''.join(entries) + b''.join(areas)


class Bnd2(unittest.TestCase):
    def test_version_two_uses_three_block_slots(self):
        for flags in (0xe, 0xf):
            with self.subTest(flags=flags):
                block = b'synthetic font or shader' * 8
                stored = zlib.compress(block) if flags & 1 else block
                start = 0x100 + 2 * 0x40
                data = bytearray(start)
                struct.pack_into('<4s9I', data, 0, b'bnd2', 2, 1, 0x30, 2, 0x100,
                                 start, start + len(stored), start + len(stored), flags)
                for row, slot in [(0, 0), (1, 2)]:
                    entry = 0x100 + row * 0x40
                    struct.pack_into('<Q', data, entry, 100 + row)
                    struct.pack_into('<I', data, entry + 0x10 + 4 * slot, len(block))
                    struct.pack_into('<I', data, entry + 0x1c + 4 * slot, len(stored) | 0x30000000)
                    struct.pack_into('<I', data, entry + 0x38, 5 + row)
                data.extend(stored * 2)
                self.assertEqual(bundle_members.bnd2_resources(data, '/V2'), [(100, 5, 0, block), (101, 6, 2, block)])
                struct.pack_into('<I', data, 0x140 + 0x1c + 8, 0)
                with self.assertRaisesRegex(SystemExit, 'block 2: declares .* none stored'):
                    bundle_members.bnd2_resources(data, '/V2')

    def test_resources_are_inflated_by_block(self):
        d = bundle([(0x888893, 4, [b'program']), (0xb281e6, 8, [b'header', b'gpu code' * 40])])
        got = bundle_members.bnd2_resources(d, '/SHADERS.BNDL')
        self.assertEqual(got, [(0x888893, 4, 0, b'program'), (0xb281e6, 8, 0, b'header'), (0xb281e6, 8, 1, b'gpu code' * 40)])

    def test_stored_bundle_is_read_as_is(self):
        d = bundle([(1, 8, [b'', b'raw block'])], compressed=False)
        self.assertEqual(bundle_members.bnd2_resources(d, '/A.BNDL'), [(1, 8, 1, b'raw block')])

    def test_unknown_version_is_named(self):
        with self.assertRaises(SystemExit) as e: bundle_members.bnd2_resources(bundle([(1, 8, [b'x'])], version=9), '/B.BNDL')
        self.assertIn('bnd2 version 9', str(e.exception.code))

    def test_no_glslc_output_finds_nothing(self):
        self.assertEqual(shader_resources.bnd2_shaders(bundle([(1, 8, [b'', b'no shader here'])]), '/C.BNDL'), [])

    def test_truncated_header_is_named(self):
        with self.assertRaisesRegex(SystemExit, '/bad: bnd2 header'):
            bundle_members.bnd2_resources(b'bnd2', '/bad')

    def test_invalid_table_and_blocks(self):
        data = bundle([(1, 8, [b'x'])], compressed=False)
        for offset, value, reason in (
            (0x14, 0x20, 'entries at 0x20 is not a layout'),
            (0x10, 0xffffffff, '4294967295 entries at 0x30 is not a layout'),
            (0x18, 0x30, 'inside the resource table'),
            (0x50, 0, 'declares 1 bytes and has none stored'),
            (0x40, 2, 'stored size differs'),
        ):
            with self.subTest(reason=reason), self.assertRaisesRegex(SystemExit, reason):
                bundle_members.bnd2_resources(replace(data, offset, value), '/bad')
        with self.assertRaisesRegex(SystemExit, 'block 0: .* lie outside'):
            bundle_members.bnd2_resources(data[:-1], '/bad')

    def test_damaged_zlib_stream_names_the_resource(self):
        d = bytearray(bundle([(1, 8, [b'x' * 100])]))
        d[-3] ^= 0xff
        with self.assertRaisesRegex(SystemExit, 'resource 0000000000000001 block 0: damaged zlib stream'):
            bundle_members.bnd2_resources(d, '/bad')

    def test_declared_size_bounds_inflation(self):
        data = bundle([(1, 8, [b'x' * 100])])
        for size in (1, 101):
            with self.subTest(size=size), self.assertRaisesRegex(SystemExit, 'decompressed size differs'):
                bundle_members.bnd2_resources(replace(data, 0x40, size), '/bad')

    def test_inflation_asks_for_no_more_than_the_declared_size(self):
        real = zlib.decompressobj(); asked = []
        class Spy:
            eof = property(lambda self: real.eof)
            def decompress(self, data, n):
                asked.append(n)
                return real.decompress(data, n)
        d = bundle([(1, 8, [b'x' * 100])])
        with mock.patch.object(zlib, 'decompressobj', Spy):
            bundle_members.bnd2_resources(d, '/ok')
        self.assertEqual(asked, [101])

    def test_incomplete_zlib_stream_is_rejected(self):
        d = bytearray(bundle([(1, 8, [b'x' * 100])]))
        n = struct.unpack_from('<I', d, 0x30 + 0x20)[0]
        struct.pack_into('<I', d, 0x30 + 0x20, n - 1)
        with self.assertRaisesRegex(SystemExit, 'incomplete zlib stream'):
            bundle_members.bnd2_resources(d, '/bad')

    def test_unpacked_size_alignment_nibble_is_not_length(self):
        d = bytearray(bundle([(1, 8, [b'content'])]))
        struct.pack_into('<I', d, 0x30 + 0x10, 0x40000007)
        self.assertEqual(bundle_members.bnd2_resources(d, '/ok'), [(1, 8, 0, b'content')])


_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '010029B0118E8000'   # shader_split loads a profile at import; other tests expect no default game


SECTOR, BLOCK = 0x800, 0x8000


PROPS = dict(id=lzma.FILTER_LZMA1, dict_size=1 << 16, lc=3, lp=0, pb=2)


def packed(d):
    """A compressed block: u32 stored length, the 5 property bytes (lc + 9 (lp + 5 pb), u32 dictionary size), the raw LZMA stream"""
    c = lzma.compress(d, format=lzma.FORMAT_RAW, filters=[PROPS])
    return struct.pack('<IBI', len(c), PROPS['lc'] + 9 * (PROPS['lp'] + 5 * PROPS['pb']), PROPS['dict_size']) + c


def iga(files, version=13, kind=2):
    """files = [(name, data, mode)]; mode 'stored': the file as it is (0xFFFFFFFF); else a string of 'c' / 'r' per 0x8000-byte block (compressed, raw).
    A file of more than 0x7F sectors takes its entries from the medium table, a smaller one from the small table"""
    body = bytearray(); recs = []; small = []; medium = []
    for name, data, mode in files:
        while len(body) % SECTOR: body.append(0xee)
        start = len(body)
        if mode == 'stored': body += data; recs.append((start, len(data), 0xFFFFFFFF)); continue
        tab, flag = (small, 0x80) if len(data) <= 0x7f * SECTOR else (medium, 0x8000)
        first = len(tab)
        for i, m in enumerate(mode):
            while len(body) % SECTOR: body.append(0xee)
            blk = data[i * BLOCK:(i + 1) * BLOCK]
            tab.append((len(body) - start) // SECTOR | (flag if m == 'c' else 0))
            body += packed(blk) if m == 'c' else blk
        tab.append((len(body) - start + SECTOR - 1) // SECTOR)   # the entry after the last block: where the file ends
        recs.append((start, len(data), kind << 28 | first))
    n = len(files)
    names = bytearray(4 * n)
    for i, (name, _, _) in enumerate(files):
        struct.pack_into('<I', names, 4 * i, len(names)); names += b'c:/build/' + name.encode() + b'\0' + name.encode() + b'\0'
    toc = 4 * n + 16 * n + 2 * len(medium) + len(small)
    data_at = (0x38 + toc + SECTOR - 1) // SECTOR * SECTOR
    name_at = data_at + len(body)
    out = bytearray(struct.pack('<4s9IQII', game_archives.IGA, version, toc, n, SECTOR, 1, 0, 0, len(medium), len(small), name_at, len(names), 1))
    out += bytes(4 * n)
    for i, (off, length, mode) in enumerate(recs): out += struct.pack('<4I', data_at + off, i, length, mode)
    out += struct.pack(f'<{len(medium)}H', *medium) + bytes(small)
    out += bytes(data_at - len(out)) + body + names
    return bytes(out)


def noise(n, seed=1):
    out = bytearray(); x = seed
    while len(out) < n: x = (x * 1103515245 + 12345) & 0x7fffffff; out += struct.pack('<I', x)
    return bytes(out[:n])


class Iga(unittest.TestCase):
    def read(self, d):
        f = io.BytesIO(d); sector, ents = game_archives.iga_entries(f)
        return {name: game_archives.iga_member(f, sector, off, length, blocks) for name, off, length, blocks in ents}

    def test_files_decode_from_the_small_and_the_medium_table(self):
        a, b, c = b'A' * 100, noise(BLOCK + 0x123), (b'xyz' * 0x30000)[:0x7f * SECTOR + 5]   # c: over 0x7F sectors, so the medium table
        got = self.read(iga([('shaders/a.igz', a, 'c'), ('raw.bin', b, 'stored'), ('maps/big.igz', c, 'c' * 8)]))
        self.assertEqual(got, {'shaders/a.igz': a, 'raw.bin': b, 'maps/big.igz': c})

    def test_a_raw_block_that_looks_like_a_length_is_read_raw(self):
        # an incompressible block is stored as it is; one that starts with a small u32 would pass for a compressed block's length (65 of the game's files have such a block)
        raw = struct.pack('<I', 0x1234) + noise(BLOCK - 4); tail = b'tail' * 100
        got = self.read(iga([('textures/n.igz', raw + tail, 'rc')]))
        self.assertEqual(got['textures/n.igz'], raw + tail)

    def test_other_files_and_versions(self):
        self.assertIsNone(game_archives.iga_entries(io.BytesIO(b'PAK\0' + bytes(0x40))))
        self.assertIsNone(game_archives.iga_entries(io.BytesIO(game_archives.IGA)))
        with self.assertRaises(SystemExit) as e: game_archives.iga_entries(io.BytesIO(iga([('a', b'x', 'c')], version=12)))
        self.assertIn('version 12', str(e.exception.code))
        with self.assertRaises(SystemExit) as e: game_archives.iga_entries(io.BytesIO(iga([('a', b'x', 'c')], kind=3)))
        self.assertIn('compression 3', str(e.exception.code))

    def test_a_damaged_block_stops_with_a_reason(self):
        d = bytearray(iga([('a.igz', noise(0x4000), 'c')]))
        f = io.BytesIO(bytes(d)); sector, ((_, off, length, blocks),) = game_archives.iga_entries(f)
        d[off + 9:off + 0x40] = bytes(0x37)   # the stream's first bytes
        with self.assertRaises(SystemExit) as e: game_archives.iga_member(io.BytesIO(bytes(d)), sector, off, length, blocks)
        self.assertIn('igArchive', str(e.exception.code))

    def test_only_files_with_a_glslc_output_are_scanned(self):
        seen = []
        real_open, real_glslc = shader_resources.open, shader_resources.glslc_shaders
        mag = b'\x91\x68\x86\x19'
        d = iga([('shaders/Standard.igz', b'igz' + mag + b'output', 'c'), ('textures/t.igz', b'pixels' * 50, 'c'), ('shaders/Stored.igz', mag + b'two', 'stored')])
        shader_resources.open = lambda path, mode='rb': io.BytesIO(d)
        shader_resources.glslc_shaders = lambda m, label, need=True, skip=(), sink=None: seen.append((m, label, need)) or [(label, 'ps', b'ctl', m)]
        try:
            found = []; shader_resources.iga_shaders('/x/archives/shaders_nx.pak', 'archives/shaders_nx.pak', found)
        finally: shader_resources.open, shader_resources.glslc_shaders = real_open, real_glslc
        self.assertEqual([(s[1], s[2]) for s in seen], [('/archives/shaders_nx.pak/shaders/Standard.igz', False), ('/archives/shaders_nx.pak/shaders/Stored.igz', False)])
        self.assertEqual(len(found), 2)


_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '010029B0118E8000'   # shader_split loads a profile at import; other tests expect no default game


def name(s, flags): return bytes([len(s)]) + s.encode() + bytes([flags])


def file_entry(s, pos, size, wide=False): return name(s, 2 if wide else 0) + (struct.pack('<d', pos) if wide else struct.pack('<i', pos)) + struct.pack('<iI', size, 0)


def folder(s, children): return name(s, 1) + struct.pack('<i', len(children)) + b''.join(children)


def pak(root, data, version=1):
    """'PAK', the version, the header size (which counts everything up to the data), the data size, version 1's 64-character hash, the entries, then 'DATA'"""
    body = (b'0' * 64 if version else b'') + root + b'DATA'
    return b'PAK' + bytes([version]) + struct.pack('<ii', 12 + len(body), len(data)) + body + data


class HeapsPak(unittest.TestCase):
    def test_files_are_listed_at_their_archive_offsets(self):
        for version in 0, 1:
            data = b'firstsecond!'
            d = pak(folder('', [file_entry('a.png', 0, 5), folder('sub', [file_entry('shaders.cache.nx', 5, 7, wide=True)])]), data, version)
            got = game_archives.heaps_pak_files(io.BytesIO(d))
            assert got is not None, 'a Heaps archive was not read as one'
            self.assertEqual([(n, s) for n, _, s in got], [('/a.png', 5), ('/sub/shaders.cache.nx', 7)])
            self.assertEqual(d[got[1][1]:got[1][1] + got[1][2]], b'second!')

    def test_other_files_are_not_heaps_archives(self):
        for d in (b'PAK', b'PAK\x09' + bytes(40), b'PACK' + bytes(40), b'PAK\0' + struct.pack('<ii', 0x7fffffff, 0) + bytes(40)):
            self.assertIsNone(game_archives.heaps_pak_files(io.BytesIO(d)))
        no_data = pak(folder('', [file_entry('a', 0, 1)]), b'x').replace(b'DATA', b'NOPE')
        self.assertIsNone(game_archives.heaps_pak_files(io.BytesIO(no_data)))
        too_many = pak(name('', 1) + struct.pack('<i', 100) + file_entry('a', 0, 1), b'x')   # a folder counting more children than the header holds
        self.assertIsNone(game_archives.heaps_pak_files(io.BytesIO(too_many)))


class HeapsCache(unittest.TestCase):
    def test_each_comment_is_decoded_and_scanned(self):
        seen = []
        real, shader_resources.glslc_shaders = shader_resources.glslc_shaders, lambda d, label, need=True, skip=(): seen.append((d, label, need)) or [(label, 'ps', b'c', d)]
        try:
            d = b'#version 140\nvoid main() {}\n//BIN=' + base64.b64encode(b'output one') + b'#\n\n\xff\0\0\0\0#version 140\n//BIN=' + base64.b64encode(b'output two!') + b'#\n\n'
            found = shader_resources.heaps_shaders(d, '/res.pak/shaders.cache.nx')
        finally: shader_resources.glslc_shaders = real
        self.assertEqual([s[0] for s in seen], [b'output one', b'output two!'])
        self.assertTrue(all(not s[2] for s in seen))
        self.assertEqual(len(found), 2)

    def test_no_output_is_named(self):
        with self.assertRaises(SystemExit) as e: shader_resources.heaps_shaders(b'#version 140\nvoid main() {}\n', '/x.pak/shaders.cache.nx')
        self.assertIn('//BIN=', str(e.exception.code))


class Trinity(unittest.TestCase):
    def test_zero_pack_leaves_the_next_pack_readable(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        arc = root / 'base/romfs/arc'
        arc.mkdir(parents=True)
        # Pack root, hash vector and file vector. The file table stores the length and data of one uncompressed member.
        pack = bytearray(96)
        struct.pack_into('<I4H3I', pack, 0, 12, 8, 12, 4, 8, 8, 12, 20)
        struct.pack_into('<IQ', pack, 28, 1, 0x22)
        struct.pack_into('<II', pack, 40, 1, 20)
        struct.pack_into('<7H', pack, 48, 14, 20, 0, 0, 0, 8, 16)
        struct.pack_into('<I4xQII3s', pack, 64, 16, 3, 4, 3, b'abc')
        # Unsorted offsets, with two index entries sharing the readable pack.
        offsets = (16 + len(pack), 16, 16 + len(pack))
        index = struct.pack('<I4H3I3Q', 12, 8, 8, 0, 4, 8, 4, len(offsets), *offsets)
        (arc / 'data.trpfs').write_bytes(game_freak.ONEPACK + struct.pack('<Q', 16 + 2 * len(pack)) + bytes(len(pack)) + pack + index)

        # Descriptor root with vectors of hashes, pack names, file infos and pack infos. Both pack infos share their size table.
        desc = bytearray(176)
        struct.pack_into('<I6H5I', desc, 0, 16, 12, 20, 4, 8, 12, 16, 12, 16, 32, 40, 48)
        struct.pack_into('<I2Q', desc, 36, 2, 0x11, 0x22)
        struct.pack_into('<3I', desc, 56, 2, 92 - 60, 104 - 64)
        struct.pack_into('<3I', desc, 68, 2, 128 - 72, 144 - 76)
        struct.pack_into('<3I', desc, 80, 2, 160 - 84, 160 - 88)
        struct.pack_into('<I3s', desc, 92, 3, b'bad')
        struct.pack_into('<I4s', desc, 104, 4, b'good')
        struct.pack_into('<3H', desc, 116, 6, 16, 8)
        for table, value in ((128, 0), (144, 1), (160, len(pack))):
            struct.pack_into('<I4xQ', desc, table, table - 116, value)
        (arc / 'data.trpfd').write_bytes(desc)
        dump = write_nup(root, root / 'Game.nup', '--raw')
        rel = 'arc/data.trpfs'
        path = f'{dump}:base/romfs/{rel}'
        jobs, taken = shader_archives.trpfs_jobs([(path, rel)])
        self.assertEqual(taken, {path, path[:-1] + 'd'})
        with patch.object(shader_archives, 'scan_blob', wraps=shader_blob.scan_blob) as scan:
            bad, *good = [scan_files.scan_file(job) for job in jobs]
        self.assertEqual(bad[3], ('unreadable', 'arc/data.trpfs: pack at 0x10: ValueError: missing file hashes'))
        self.assertEqual(good, [(rel, {}, set(), {})] * 2)
        self.assertEqual(scan.call_args.args[:2], (b'abc', '/arc/data.trpfs#good#0000000000000022'))
        self.assertEqual(scan.call_count, 2)
        again, _ = shader_archives.trpfs_jobs([(path, rel)])
        self.assertEqual(scan_cache.scan_digest([], jobs, sources=[]), scan_cache.scan_digest([], again, sources=[]))


class DrpSplit(unittest.TestCase):
    def test_encrypted_oodle_member(self):
        shader = glslc_output()
        packed = b'packed'
        payload = struct.pack('<I', drp.OODL_MAGIC) + packed
        table = bytes(range(0x80))
        tail = struct.pack('<I', 1) + table
        seed = zlib.crc32(tail)
        head = bytearray(struct.pack('<4I', drp.MAGIC, seed, drp.CHECK_MAGIC, drp.CRYPTO_BLOCK) + tail)
        drp.crypt(memoryview(head).cast('I'), 2, 5, drp.rng_state(seed, table))
        seed = zlib.crc32(shader)
        body = b'shader\0\0' + payload + bytes(-len(payload) % 4)
        chunk = bytearray(struct.pack('<6I', seed, drp.CHUNK_MAGIC, 24 + len(body), 0x2F6D9B0B,
                                      len(payload), len(shader)) + body)
        drp.crypt(memoryview(chunk).cast('I'), 1, len(chunk) // 4, drp.rng_state(seed, table))
        with tempfile.TemporaryDirectory() as tmp, patch.object(split_decoder, 'oodle', return_value=shader) as decode:
            path = Path(tmp) / 'shaders.drp'
            path.write_bytes(head + chunk)
            _, keys, _, extra = scan_files.scan_file((str(path), path.name))
        decode.assert_called_once_with(packed, len(shader))
        entry, = keys.values()
        self.assertEqual(entry[:2], ('/shaders.drp#shader.nushdb#GLSLC@0x0', 'vs'))
        self.assertEqual(extra, {})


def vfs3(shader):
    frame = decomp.zstd_mod().compress(shader)
    # A single-segment frame with a two-byte content size and one compressed block.
    assert frame[4] == 0x60
    block = int.from_bytes(frame[7:10], 'little')
    assert block & 7 == 5 and block >> 3 == len(frame) - 10
    stored = frame[10:]
    chunks = struct.pack('<3I', 8, 4, len(stored))
    dictionaries = bytes(8)
    names = struct.pack('<II', 1, 6) + b'a.vfxo' + struct.pack('<II', 1, 0)
    head = b'VFS3\x10\0\0\0\x01\0\0\0' + struct.pack('<I', 1) + bytes(28) + struct.pack('<I', 1)
    member = struct.pack('<QQQIIIhh', 0, len(stored), len(shader), 0, 0, 0, 3, -1)
    end = 0x70 + len(stored)
    index = struct.pack('<3Q', end, end + len(chunks), end + len(chunks) + len(dictionaries))
    return head + member + index + stored + chunks + dictionaries + names


class Level5Split(unittest.TestCase):
    def test_vfs3_rebuilds_zstd_frame(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'data.vfs'
            path.write_bytes(vfs3(glslc_output()))
            _, keys, _, extra = scan_files.scan_file((str(path), path.name))
        entry, = keys.values()
        self.assertEqual(entry[:2], ('/data.vfs/a.vfxo#GLSLC@0x0', 'vs'))
        self.assertEqual(extra, {})


def vbf(shader, packed):
    name = b'shaders/a.vs.bin\0'
    header_size = 16 + 64 + 4 + len(name) + 2
    return (struct.pack('<4sIQ', b'SRYK', header_size, 1) + bytes(32)
            + struct.pack('<IIQQQ', 0, 0, len(shader), header_size, 0)
            + struct.pack('<I', len(name) + 4) + name + struct.pack('<H', len(packed)) + packed)


class VbfSplit(unittest.TestCase):
    def test_both_codecs_find_the_shader(self):
        ctl, code = vs(1)
        shader = code + ctl
        # The final 256 bytes are zero. Copy 251 of them from the previous byte.
        literals = shader[:-256]
        count, rest = divmod(len(literals) - 15, 255)
        lz4 = b'\xff' * (count + 1) + bytes([rest]) + literals + b'\x01\x00\xe8\x50' + shader[-5:]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'data.vbf'
            for kind, packed in (('zlib', zlib.compress(shader)), ('lz4', lz4)):
                with self.subTest(kind=kind):
                    path.write_bytes(vbf(shader, packed))
                    _, keys, _, extra = scan_files.scan_file((str(path), path.name))
                    self.assertEqual(set(keys), {shader_program.skey(ctl, code)})
                    self.assertEqual(extra, {})


class DatSplit(unittest.TestCase):
    def test_rfpk_member(self):
        shader = bnsh(vs(1), ps(2))
        # Four literal zero bytes and a 244-byte match precede the shader's literal runs.
        packed = bytearray(b'\xe0\0\0\0\0\xc0\0\0\xef')
        for start in range(0, len(shader), 0x70):
            literals = shader[start:start + 0x70]
            packed.append(0xe0 + (len(literals) - 4) // 4)
            packed.extend(literals)
        packed.append(0xfc)
        raw_size = 248 + len(shader)
        member = b'RFPK' + struct.pack('<II', len(packed), raw_size) + packed
        names = b'\0shader.nnx_shaders\0'
        index = bytearray(struct.pack('>I8siIIII', 0, b'.CC40TAD', -11, 0, 1, 2, len(names)))
        index += names + struct.pack('>HHIHH', 1, 0, 0, 0, 0) + struct.pack('>HHIHH', 0, 0, 1, 0, 0)
        index += struct.pack('>IiIQII', 0, -11, 1, 8, len(member), raw_size | 0x80000000)
        struct.pack_into('>I', index, 0, len(index) - 4)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'archive.bin'
            path.write_bytes(struct.pack('<II', 8 + len(member), len(index) - 4) + member + index)
            jobs, loose = scan_jobs.scan_jobs([(str(path), path.name)])
            self.assertEqual(loose, [])
            job, = jobs
            _, keys, pairs, extra = scan_files.scan_file(job)
        self.assertEqual(set(keys), {shader_program.skey(*vs(1)), shader_program.skey(*ps(2))})
        self.assertEqual(len(pairs), 1)
        self.assertEqual(extra, {})


LZHAM = 0x04040404


def wrap(data):
    n = len(data) - 1
    check = (n ^ n >> 8 ^ n >> 16) & 255
    header = ((2 << 32 | n << 8 | check) << 6).to_bytes(5, 'big')
    return b'\x0e\x88' + header + data + b'\xc0' + zlib.adler32(data).to_bytes(4, 'big')


def datnx(items, *, marker=0x12345678, shift=0):
    body, directory = bytearray(), bytearray()
    for packed, size, flags in items:
        start = 16 + len(body) + shift if packed else 0
        directory.extend(struct.pack('<QIIII', start, marker, len(packed), size, flags))
        body.extend(packed)
    index = words(0xffffffff, len(items)) + directory + bytes(4 * len(items))
    return struct.pack('<QQ', 16 + len(body), len(index)) + body + index


class Datnx(g.ScanCase):
    vs = g.nvn1('vs', 38)
    ps = g.nvn1('ps', 39)
    data = b''.join(vs)
    stored = b''.join(ps)
    first = (wrap(data), len(data), LZHAM)
    last = (stored, len(stored), 0)
    # Independent encoding of g.nvn1('vs', 38), 15-bit dictionary, compression level 1.
    compressed = bytes.fromhex('0e4a41620d2d4341276980100ae16800800fd36fdfd53fdfd7ed4f'
                               'd4c00d51f80cdb8935dbc2b1a00091430820063583c2c0c054f603a4')
    path = 'volume.DATNX'

    def test_order_and_empty_entries(self):
        empty = bytes.fromhex('0e88c000000001')
        self.check(datnx([(empty, 0, LZHAM), self.first, (b'', 0, 0), self.last]), [self.vs, self.ps])

    def test_wrapper_and_bounds(self):
        stream, n, flags = self.first
        for i in (0, 1, 5, len(stream) - 1):
            bad = stream[:i] + bytes([stream[i] ^ 1]) + stream[i + 1:]
            with self.subTest(at=i):
                self.check(datnx([(bad, n, flags), self.last]), [self.ps], True)
        for packed, size in [(stream[:-1], n), (stream + b'junk', n), (stream, n + 1),
                             (stream, n - 1), (stream, 1 << 30)]:
            with self.subTest(size=size, stored=len(packed)):
                self.check(datnx([(packed, size, flags), self.last]), [self.ps], True)

    def test_compressed(self):
        self.check(datnx([(self.compressed, len(self.data), LZHAM), self.last]), [self.vs, self.ps])
        for end in range(2, len(self.compressed) - 4):
            packed = self.compressed[:end] + self.compressed[-4:]
            with self.subTest(end=end):
                self.check(datnx([(packed, len(self.data), LZHAM)]), [], True)

    def test_large_archive_runs_in_ranges(self):
        log = io.StringIO()
        with tempfile.TemporaryDirectory() as temp, contextlib.redirect_stdout(log), \
                patch.object(g.split_config, 'GENERIC', True), patch.dict(os.environ, DM_SPLIT_NVN='1'), \
                patch.object(g.split_config, 'WORKER_FILE', 1), patch.object(g.scan_files.unmarked, 'STREAM_BYTES', 4096):
            file = Path(temp) / 'volume.datnx'
            file.write_bytes(datnx([self.first, self.last]))
            big, loose = g.scan_jobs.scan_jobs([(str(file), file.name)])
            self.assertEqual((len(big), len(loose)), (2, 0))
            for job, stage in zip(big, [self.vs, self.ps]):
                _, found, pairs, extra = g.scan_files.scan_file(job)
                self.assertEqual(list(found), [g.shader_program.skey(*stage)])
                value = next(iter(found.values()))
                self.assertEqual((value[2], g.shader_program.entry_code(value)), stage)
                self.assertFalse(pairs or extra)
        self.assertNotIn('[RED]', log.getvalue())

    def test_stored_member_larger_than_the_decode_budget_is_mapped(self):
        with patch.object(g.scan_files.unmarked, 'STREAM_BYTES', 1024):
            self.check(datnx([self.last]), [self.ps])

    def test_bad_checksum_alone_cannot_fall_back_to_raw_bytes(self):
        body, n, flags = self.first
        self.check(datnx([(body[:-1] + bytes([body[-1] ^ 1]), n, flags)]), [], True)

    def test_unknown_layout_keeps_generic_search(self):
        self.check(self.data, [self.vs])
        self.check(datnx([self.last], marker=0), [self.ps], True)

    def test_untrusted_directory(self):
        compact = (self.compressed, len(self.data), LZHAM)
        for buf in (datnx([compact], shift=-1), datnx([compact], shift=1),
                    datnx([compact], marker=0), datnx([compact])[:-1],
                    datnx([(b'bad', 8, 0)]), datnx([(b'bad', 8, 9)])):
            with self.subTest(end=buf[-28:]):
                self.check(buf, [], True)


def doboz(data):
    tokens = []
    pos = 0
    while pos < len(data):
        run = 0
        while pos and run < 258 and pos + run < len(data) - 8 and data[pos + run] == data[pos - 1]:
            run += 1
        if run >= 4:
            tokens.append((1, words(1 << 11 | (run - 3) << 3 | 7)))
            pos += run
        else:
            tokens.append((0, data[pos:pos + 1]))
            pos += 1
    body = bytearray()
    for i in range(0, len(tokens), 31):
        part = tokens[i:i + 31]
        body += words(1 << 31 | sum(flag << j for j, (flag, _) in enumerate(part)))
        body += b''.join(value for _, value in part)
    return b'\x18' + words(len(data), 9 + len(body)) + body


def nx(tag, stage):
    ctl, code = stage
    return tag + words(64 + len(ctl) + len(code), 0, 64, len(ctl), 64 + len(ctl), len(code)) + bytes(36) + ctl + code


def mvgl(entries):
    start = 20 + 72 + 84 * len(entries)
    tree, names = bytearray(b'\xff' * 4 + bytes(4)), bytearray(64)
    index, body = bytearray(), bytearray()
    for i, (ext, raw, stored) in enumerate(entries):
        tree += struct.pack('<4H', 0, i, 0, i + 1)
        names += (ext + str(i).encode()).ljust(64, b'\0')
        index += words(len(body), len(raw), len(stored))
        body += stored
    n = len(entries)
    return struct.pack('<4sHHIII', b'MDB1', n + 1, n + 1, n, start, start + len(body)) + tree + names + index + body


def scan_mvgl(data):
    log = io.StringIO()
    with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(log), \
            patch.object(g.split_config, 'GENERIC', True), patch.dict(os.environ, DM_SPLIT_NVN='1'):
        p = Path(tmp) / 'index.mvgl'
        p.write_bytes(data)
        big, loose = g.scan_jobs.scan_jobs([(str(p), p.name)])
        found, pairs = {}, set()
        for job in big + loose:
            _, stages, links, _ = g.scan_files.scan_file(job)
            found.update(stages)
            pairs.update(links)
    return big, {k: (v[2], g.shader_program.entry_code(v)) for k, v in found.items()}, pairs, log.getvalue()


class NarrowMvgl(unittest.TestCase):
    vs, ps = old_stage('vs', 60), old_stage('ps', 61)
    cs = g.nvn1('cs', 62, n=512)
    other = g.nvn1('vs', 63)

    def check(self, data, stages, issue=False):
        big, found, pairs, log = scan_mvgl(data)
        self.assertEqual(list(found), [g.shader_program.skey(*s) for s in stages], log)
        self.assertEqual(list(found.values()), stages)
        self.assertFalse(pairs)
        self.assertEqual(log.count('[RED]'), int(issue), log)
        if issue: self.assertIn('index.mvgl', log)
        return big

    def test_mixed_entries_in_archive_order(self):
        a, b, c = nx(b'NXVS', self.vs), nx(b'NXFS', self.ps), nx(b'NXCS', self.cs)
        raw = b''.join(self.other)
        data = mvgl([(b'shad', a, a), (b'data', raw, raw), (b'shad', b, doboz(b)), (b'shad', c, doboz(c))])
        jobs = self.check(data, [self.vs, self.other, self.ps, self.cs])
        self.assertTrue(jobs)

    def test_bad_stored_or_compressed_member_keeps_its_neighbor(self):
        a, b = nx(b'NXVS', self.vs), nx(b'NXPS', self.ps)
        packed = doboz(a)
        bad = bytearray(a)
        bad[20:24] = words(100)
        for content in (b'NXPS' + a[4:], bytes(bad), packed[:1] + words(0xffffffff) + packed[5:], packed[:-1], packed + b'!'):
            self.check(mvgl([(b'shad', a, content), (b'shad', b, b)]), [self.ps], True)

    def test_tag_does_not_claim_an_independent_member(self):
        raw = b''.join(self.other)
        self.check(b'MDB1' + bytes(28) + raw, [self.other])
        self.check(b'MDB1' + bytes(range(28)) + raw, [self.other])
        self.check(mvgl([(b'bin ', raw, raw)]), [self.other])

    def test_large_ranges_are_split(self):
        a, b = nx(b'NXVS', self.vs), nx(b'NXPS', self.ps)
        with patch.object(g.split_config, 'WORKER_FILE', 2048):
            jobs = self.check(mvgl([(b'shad', a, a), (b'shad', b, b)]), [self.vs, self.ps])
        self.assertEqual(len(jobs), 2)

    def test_bad_directory_and_unrelated_extension(self):
        a = nx(b'NXVS', self.vs)
        data = mvgl([(b'shad', a, a)])
        for at, word in ((12, 22), (16, len(data) + 1), (30, 2), (164, len(data))):
            bad = bytearray(data)
            struct.pack_into('<I', bad, at, word)
            self.check(bad, [], True)
        self.check(b'AFS2' + b''.join(self.other), [self.other])


def nxvs(ctl, code):
    return (struct.pack('<4s6I', b'NXVS', 0x40 + len(ctl) + len(code), 0, 0x40, len(ctl), 0x40 + len(ctl), len(code))
            + bytes(0x40 - 0x1c) + ctl + code)


class WideMvglSplit(unittest.TestCase):
    def check_archive(self, layout, compress):
        ctl, code = vs(1)
        shader = nxvs(ctl, code)
        stored = compress(shader)
        start = 0x20 + 16 + 0x80 + struct.calcsize(layout)
        header = struct.pack('<4sIIIQQ', b'MDB1', 1, 1, 1, start, start + len(stored))
        tree = bytes(16)
        name = b'shadfolder\\a' + bytes(0x80 - len(b'shadfolder\\a'))
        entry = struct.pack(layout, 0, len(shader), len(stored))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'data.mvgl'
            path.write_bytes(header + tree + name + entry + stored)
            jobs, loose = scan_jobs.scan_jobs([(str(path), path.name)])
            self.assertEqual(loose, [])
            job, = jobs
            _, keys, _, extra = scan_files.scan_file(job)
        self.assertEqual(set(keys), {shader_program.skey(ctl, code)})
        self.assertEqual(keys[shader_program.skey(ctl, code)][:2], ('/data.mvgl/folder/a.shad', 'vs'))
        self.assertEqual(extra, {})

    def test_both_record_sizes(self):
        for layout in ('<QII', '<QQQ'):
            with self.subTest(layout=layout):
                self.check_archive(layout, bytes)

    @unittest.skipUnless(importlib.util.find_spec('lz4'), 'lz4 is unavailable')
    def test_compressed_member(self):
        from prepare.tests.split_samples import block
        self.check_archive('<QII', block)

    def test_nxvs_in_main_uses_its_offsets(self):
        ctl, code = vs(1)
        data = bytes(0x40) + nxvs(ctl, code)
        self.assertEqual(shader_exefs.raw_shaders(data, 'main', set()), [('main#NXSH@0x40', 'vs', ctl, code)])


if __name__ == '__main__':
    unittest.main()
