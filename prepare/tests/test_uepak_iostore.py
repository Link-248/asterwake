"""IoStore shader resolution using synthetic TOCs, libraries and shader groups; no game files or keys."""
import json
from pathlib import Path
import struct
import sys
import tempfile
import tracemalloc
import unittest
from unittest.mock import patch
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import uepak


def chunk_id(n, kind):
    return struct.pack('<QHBB', n, 0, 0, kind)


LIB = chunk_id(1, uepak.IO_SHADER_LIBRARY)
GROUP = chunk_id(2, uepak.IO_SHADER_CODE)
OTHER = chunk_id(3, uepak.IO_SHADER_CODE)


def library(groups):
    """One shader per group: (chunk ID, decoded bytes, stored bytes), frequency pixel."""
    n = len(groups)
    b = struct.pack('<II', 1, 1) + bytes(20) + struct.pack('<I', n) + bytes(20 * n)
    b += struct.pack('<I', n) + b''.join(gid for gid, _, _ in groups)
    b += struct.pack('<III', 1, 0, n) + struct.pack('<I', n)
    b += b''.join(struct.pack('<Q', 3 | i << 4) for i in range(n))
    b += struct.pack('<I', n)
    b += b''.join(struct.pack('<IIII', i, 1, len(raw), len(stored)) for i, (_, raw, stored) in enumerate(groups))
    return b + struct.pack(f'<I{n}I', n, *range(n))


def container(root, name, chunks, encrypted=False, compressed=False, version=8, block_size=None, key=None, names=(), method=b'Oodle'):
    """A minimal TOC with each chunk in a separate 4 KB block. Oodle's test stand-in is zlib."""
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    head = bytearray(144); head[:16] = uepak.TOC_MAGIC; head[16] = version
    block_size = block_size or max([4096] + [len(raw) for _, raw in chunks])
    def physical(d):
        if not key: return d
        from test_uepak_key import aes_encrypt
        return aes_encrypt(key, d + bytes(-len(d) % 16))
    directory = b''
    if names:
        def string(s): return struct.pack('<I', len(s) + 1) + s.encode() + b'\0'
        none = 0xffffffff
        directory = string('../../../') + struct.pack('<6I', 1, none, none, none, 0, len(names))
        for i in range(len(names)):
            directory += struct.pack('<3I', i, i + 1 if i + 1 < len(names) else none, i)
        directory += struct.pack('<I', len(names)) + b''.join(map(string, names))
    directory = physical(directory)
    head[80] = (2 if encrypted or key else 0) | (8 if names else 0)
    ids, ranges, blocks, data = bytearray(), bytearray(), bytearray(), bytearray()
    for gid, raw in chunks:
        ids += gid
        ranges += (len(blocks) // 12 * block_size).to_bytes(5, 'big') + len(raw).to_bytes(5, 'big')
        for at in range(0, len(raw), block_size):
            part = raw[at:at + block_size]
            if compressed and method.lower() == b'lz4':
                import lz4.block
                stored = lz4.block.compress(part, store_size=False)
            else:
                stored = zlib.compress(part) if compressed else part
            blocks += len(data).to_bytes(5, 'little') + len(stored).to_bytes(3, 'little') + len(part).to_bytes(3, 'little') + bytes([int(compressed)])
            data += physical(stored)
    struct.pack_into('<9I', head, 20, 144, len(chunks), len(blocks) // 12, 12, int(compressed), 32, block_size, len(directory), 1)
    path.write_bytes(head + ids + ranges + blocks + (method.ljust(32, b'\0') if compressed else b'') + directory)
    path.with_suffix('.ucas').write_bytes(data)
    return path


class StoredBlocks(unittest.TestCase):
    """The search of a .ucas reads only what its index calls stored; without an index it reads the whole file."""
    def test_only_stored_blocks_are_searched(self):
        from unittest import mock
        with mock.patch.dict('os.environ', DM_GAME='01007BB017812000'):
            import scan_files, shader_program, split_config
            from prepare.tests.test_split_generic import nvn2, record
        pair = [nvn2('vs', 1), nvn2('ps', 2)]
        want, program = {shader_program.skey(*p) for p in pair}, record(pair)
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(split_config, 'GENERIC', True):
            root = Path(tmp)
            for name, compressed, encrypted, found in ('plain', False, False, want), ('packed', True, False, set()), ('locked', False, True, set()):
                with self.subTest(name):
                    ucas = container(root, name + '.utoc', [(OTHER, program)], encrypted=encrypted, compressed=compressed).with_suffix('.ucas')
                    if compressed: ucas.write_bytes(program)   # the index alone decides
                    self.assertEqual(set(scan_files.scan_file((str(ucas), ucas.name))[1]), found)
                    ucas.with_suffix('.utoc').unlink()
                    if name != 'locked': self.assertEqual(set(scan_files.scan_file((str(ucas), ucas.name))[1]), want)

    def test_ranges_join_neighbours_and_follow_partitions(self):
        toc = uepak.Toc.__new__(uepak.Toc)
        rows = [(0, 100, 100, 0), (112, 50, 50, 0), (176, 40, 90, 1), (224, 64, 64, 0), (4096, 80, 80, 0)]
        toc.blocks = uepak._IoBlocks(b''.join(a.to_bytes(5, 'little') + s.to_bytes(3, 'little') + r.to_bytes(3, 'little') + bytes([m]) for a, s, r, m in rows))
        toc.encrypted, toc.part_size = 0, 4096
        self.assertEqual((toc.stored(0), toc.stored(1)), ([[0, 162], [224, 288]], [[0, 80]]))


class IoStore(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(); self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name); self.romfs = self.root / 'RomFS'; self.romfs.mkdir()
        self.work = self.root / 'work'

    def run_job(self, decode=None):
        # The NSO and pak paths are outside this test's scope; TOC parsing, resolution and archive writing are real.
        with patch.object(uepak, 'nso_image', return_value=(b'', 0, 0)), patch.object(uepak, 'unreal_paks', return_value=[]):
            return uepak.job(str(self.romfs), 'unused-main', str(self.work), decode=decode or (lambda data, size: data))

    def shaders(self, entry):
        b = (self.work / 'archives' / entry['name']).read_bytes(); a: dict = uepak.archive(b)
        self.assertEqual(a['maps'], [(0, len(a['shaders']))])
        self.assertEqual(a['indices'], list(range(len(a['shaders']))))
        self.assertTrue(all(e[1] == e[2] and e[3] == 3 for e in a['shaders']))
        return [b[a['code'] + e[0]:a['code'] + e[0] + e[1]] for e in a['shaders']]

    def test_single_container_and_finish(self):
        raw = b'LSLG-single-container'
        container(self.romfs, 'Game.utoc', [(LIB, library([(GROUP, raw, raw)])), (GROUP, raw)])
        entries, records = self.run_job()
        self.assertEqual((len(entries), records), (1, 0)); self.assertEqual(self.shaders(entries[0]), [raw])
        out = self.root / 'finished'; self.assertEqual(uepak.finish(str(self.work), str(out)), [entries[0]['name']])
        self.assertEqual((out / entries[0]['name']).read_bytes(), (self.work / 'archives' / entries[0]['name']).read_bytes())
        self.assertEqual(json.loads((self.work / 'job.json').read_text())['records'], [])

    def test_patch_library_uses_base_and_patch_groups(self):
        base, updated = b'LSLG-unchanged', b'LSLG-updated'
        container(self.romfs, 'Game.utoc', [(LIB, library([(GROUP, base, base)])), (GROUP, base)])
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, base, base), (OTHER, updated, updated)])), (OTHER, updated)])
        entries, records = self.run_job()
        self.assertEqual((len(entries), records), (1, 0))
        self.assertEqual(entries[0]['pak'], 'Game_0_P.utoc'); self.assertEqual(self.shaders(entries[0]), [base, updated])

    def test_numeric_patch_priority_and_group_only_override(self):
        raw = b'LSLG-new'
        # Deliberately create in a different order from mount order; 10 must beat 2.
        container(self.romfs, 'Game_10_P.utoc', [(GROUP, raw)])
        container(self.romfs, 'Game_2_P.utoc', [(LIB, library([(GROUP, raw, raw)])), (GROUP, b'LSLG-old')])
        container(self.romfs, 'Game.utoc', [(LIB, library([(OTHER, b'obsolete', b'obsolete')]))])
        entries, _ = self.run_job()
        self.assertEqual(len(entries), 1); self.assertEqual(self.shaders(entries[0]), [raw])
        self.assertEqual(entries[0]['pak'], 'Game_2_P.utoc')

    def test_unnumbered_and_lowercase_patch_priority(self):
        for name in ('A_P.utoc', 'A_p.utoc'):
            with self.subTest(name=name), tempfile.TemporaryDirectory(dir=self.romfs) as td:
                root = Path(td); raw = b'LSLG-patch'
                container(root, 'Z.utoc', [(LIB, library([(GROUP, b'LSLG-base!', b'LSLG-base!')])), (GROUP, b'LSLG-base!')])
                container(root, name, [(LIB, library([(GROUP, raw, raw)])), (GROUP, raw)])
                entries, _ = self.run_job()
                self.assertEqual(self.shaders(entries[0]), [raw])

    def test_compression_names_ignore_case(self):
        raw = b'LSLG' * 64
        for i, method in enumerate((b'oodle', b'OODLE', b'zLiB', b'lz4')):
            with self.subTest(method=method):
                path = container(self.romfs, f'Game{i}.utoc', [(GROUP, raw)], compressed=True, method=method)
                toc = uepak.Toc(str(path))
                self.addCleanup(uepak.close_partitions, [toc])
                if method in (b'zLiB', b'lz4'):
                    self.assertEqual(toc.read(0), raw)
                else:
                    with self.assertRaisesRegex(ValueError, 'no decoder was given'):
                        toc.read(0)
                    self.assertEqual(toc.read(0, lambda data, n: zlib.decompress(data)), raw)

    def test_unknown_compression_keeps_original_name(self):
        path = container(self.romfs, 'Game.utoc', [(GROUP, b'data')], compressed=True, method=b'OodleX')
        toc = uepak.Toc(str(path))
        self.addCleanup(uepak.close_partitions, [toc])
        with self.assertRaisesRegex(ValueError, 'compression method OodleX is not read'):
            toc.read(0, lambda data, n: self.fail('unexpected decoder call'))

    def test_two_compression_layers_across_containers(self):
        raw = b'LSLG' + b'compressed shader' * 50; stored = zlib.compress(raw)
        self.assertLess(len(stored), len(raw))
        container(self.romfs, 'Game.utoc', [(GROUP, stored)], compressed=True)
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, raw, stored)]))], compressed=True)
        calls = []
        def decode(data, size):
            out = zlib.decompress(data); self.assertEqual(len(out), size); calls.append(size); return out
        entries, _ = self.run_job(decode)
        self.assertEqual(self.shaders(entries[0]), [raw]); self.assertEqual(len(calls), 3)

    def test_read_group_decodes_both_layers_without_constructing_an_archive(self):
        raw = b'LSLG' + b'pixel' * 80
        stored = zlib.compress(raw)
        container(self.romfs, 'Game.utoc', [(GROUP, stored)], compressed=True)
        container(self.romfs, 'Game_2_P.utoc', [(LIB, library([(GROUP, raw, stored)]))], compressed=True)
        sizes = []
        def decode(b, n):
            s = zlib.decompress(b)
            self.assertEqual(len(s), n)
            sizes.append(n)
            return s
        [(lib, i, lookup)] = uepak.io_libraries(uepak.io_tocs(str(self.romfs)))
        _, _, _, ents, idx, groups = uepak.io_tables(lib, i, lib.read(i, decode))
        self.assertEqual(list(uepak.io_group(lib, 0, groups[0], ents, idx, decode, lookup)), [(0, 3, raw)])
        self.assertEqual(len(sizes), 3)


    def test_missing_group_names_library_and_chunk(self):
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, b'missing', b'missing')]))])
        with self.assertRaisesRegex(ValueError, rf'Game_0_P.utoc: shader group 0 \({GROUP.hex()}\).*no container'):
            self.run_job()

    def test_large_block_table_stays_packed(self):
        # One large, mostly uninteresting container beside a shader library.
        path = container(self.romfs, 'Game.utoc', [(GROUP, b'1234')])
        b = bytearray(path.read_bytes())
        count = 16384
        struct.pack_into('<I', b, 28, count)
        block = bytes.fromhex('0123456789 103254 98badc fe')
        path.write_bytes(b + block * (count - 1))
        if not tracemalloc.is_tracing():
            tracemalloc.start()
            self.addCleanup(tracemalloc.stop)
        before = tracemalloc.get_traced_memory()[0]
        toc = uepak.Toc(str(path))
        retained = tracemalloc.get_traced_memory()[0] - before
        self.assertLess(retained, 2 * path.stat().st_size)
        self.assertEqual(len(toc.blocks), count)
        self.addCleanup(uepak.close_partitions, [toc])
        self.assertEqual(toc.read(0), b'1234')
        self.assertEqual(toc.blocks[count - 1], (0x8967452301, 0x543210, 0xdcba98, 0xfe))
        self.assertEqual(toc.blocks[-1], toc.blocks[count - 1])
        with self.assertRaises(IndexError): _ = toc.blocks[count]
        with self.assertRaises(IndexError): _ = toc.blocks[-count - 1]

    def test_mixed_container_does_not_expand_every_chunk_and_block(self):
        raw = b'LSLG-group'
        chunks = [(LIB, library([(GROUP, raw, raw)])), (GROUP, raw)]
        chunks.extend((chunk_id(i, uepak.IO_EXPORT_BUNDLE), b'export') for i in range(8192))
        path = container(self.romfs, 'Mixed.utoc', chunks, compressed=True, method=b'zlib', block_size=1 << 20)
        if not tracemalloc.is_tracing():
            tracemalloc.start()
            self.addCleanup(tracemalloc.stop)
        tracemalloc.reset_peak()
        before = tracemalloc.get_traced_memory()[0]
        toc = uepak.Toc(str(path))
        self.addCleanup(uepak.close_partitions, [toc])
        self.assertEqual(toc.stored(0), [])
        [(owner, i, lookup)] = uepak.io_libraries([toc])
        self.assertTrue(uepak.io_archive(owner, i, None, lookup).endswith(raw))
        self.assertEqual(toc.read(len(chunks) - 1), b'export')   # offset above 4 GiB
        self.assertLess(tracemalloc.get_traced_memory()[1] - before, 3 * path.stat().st_size)

    def test_block_and_chunk_lengths_are_independent(self):
        toc = container(self.romfs, 'Game.utoc', [(GROUP, b'1234')], compressed=True)
        t = uepak.Toc(str(toc))
        with self.assertRaisesRegex(ValueError, 'block 0 produced 3 bytes'):
            t.read(0, lambda data, n: b'123')
        t.ranges = [(2, 3)]
        with self.assertRaisesRegex(ValueError, 'chunk 0 needs 5'):
            t.read(0, lambda data, n: b'1234')

    def test_encrypted_group_is_refused_before_data_read(self):
        raw = b'LSLG-encrypted'
        container(self.romfs, 'Game.utoc', [(GROUP, raw)], encrypted=True)
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, raw, raw)]))])
        with patch.object(uepak, 'aes_decrypt', side_effect=AssertionError('must not decrypt with a dummy key')) as aes:
            with self.assertRaisesRegex(ValueError, 'Game.utoc:.*encrypted.*no key'):
                self.run_job()
            aes.assert_not_called()

    def test_encrypted_library_is_detected_but_refused_on_read(self):
        container(self.romfs, 'Game.utoc', [(LIB, library([]))], encrypted=True)
        self.assertEqual(uepak.io_shader_tocs(str(self.romfs)), [str(self.romfs / 'Game.utoc')])
        with self.assertRaisesRegex(ValueError, 'Game.utoc:.*encrypted.*no key'):
            self.run_job()

    def test_superseded_encrypted_library_is_not_read(self):
        raw = b'LSLG-patch'
        container(self.romfs, 'Game.utoc', [(LIB, library([]))], encrypted=True)
        container(self.romfs, 'Game_0_P.utoc', [(LIB, library([(GROUP, raw, raw)])), (GROUP, raw)])
        entries, _ = self.run_job()
        self.assertEqual(len(entries), 1); self.assertEqual(self.shaders(entries[0]), [raw])

    def test_irrelevant_encrypted_and_ue4_containers_are_not_read(self):
        container(self.romfs, 'unrelated.utoc', [(OTHER, b'unrelated')], encrypted=True)
        container(self.romfs, 'ue4.utoc', [(LIB, b'not a UE5 library')], version=2)
        (self.romfs / 'not-a-toc.utoc').write_bytes(b'not a toc')
        self.assertEqual(uepak.io_shader_tocs(str(self.romfs)), [])
        self.assertEqual(self.run_job(), ([], 0))


if __name__ == '__main__': unittest.main()
