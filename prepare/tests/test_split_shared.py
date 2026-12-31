"""Prepare publication and resume using synthetic mounted shader libraries."""
import contextlib
import hashlib
import io
import os
import shutil
import socket
import threading
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch
import weakref
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO), str(REPO / 'prepare/tests'), str(REPO / 'app/tests')]; import prepare  # noqa: F401 (its folders)
from test_nup import npdm
from test_uepak_iostore import LIB, GROUP, OTHER, chunk_id, container, library
import split_android
import android_oodle
with patch.dict(os.environ, DM_GAME='0400245021D2C000'):
    import archive_fields, romfs, scan_cache, scan_files, scan_jobs, shader_exefs, shader_key, shader_program, shader_shared, shader_split, shader_unreal, split_config, split_decoder, ue3, unmarked
import uepak


def pixel(seed):
    ctl = bytearray(0x880)
    ctl[:4] = shader_key.CTL_MAGIC
    code = shader_program.GFX_MAGIC + bytes([seed]) * 256
    struct.pack_into('<I', ctl, 0x704, len(code))
    return b'LSLGSP' + struct.pack('<I', len(code)) + code + struct.pack('<I', len(ctl)) + ctl


def sage(stage, code=bytes(256)):
    ctl = bytearray(0xd8)
    ctl[:8] = uepak.CTL_NVN2
    struct.pack_into('<I', ctl, 0x44, len(code))
    ctl[0x56] = stage
    if stage == 5: struct.pack_into('<3I', ctl, 0x58, 32, 1, 1)
    return b'Global/Test\0' + inline(code) + inline(ctl)


def archive(raw):
    return (struct.pack('<III', 2, 0, 1) + bytes(20) + struct.pack('<II', 0, 1) +
            struct.pack('<QIIBII', 0, len(raw), len(raw), 3, 0, 0) + raw)


def shared(root, name, lib, raw, compressed=False):
    stored = zlib.compress(raw) if compressed else raw
    return container(root, name, [(lib, library([(GROUP, raw, stored)])), (GROUP, stored)], compressed=compressed)


def pak_file(path, entries, *, mount=b'../../../', listed=None, key=None, compressed=()):
    # Stored version-11 members, a full directory and the encoded index.
    def u32(*v): return struct.pack(f'<{len(v)}I', *v)
    def string(v): return u32(len(v) + 1) + v + b'\0'
    def block(v):
        if key is None: return v
        from test_uepak_key import aes_encrypt
        return aes_encrypt(key, v + bytes(-len(v) % 16))
    data, encoded = bytearray(), bytearray()
    directory = u32(1) + string(b'') + u32(len(entries) if listed is None else listed)
    for name, body in entries:
        directory += string(name.encode()) + u32(len(encoded))
        enc = int(key is not None) << 22
        if name in compressed:
            packed = zlib.compress(body)
            encoded += u32(7 << 29 | 1 << 23 | enc | 1 << 6, len(data), len(body), len(packed))
            if enc: encoded += u32(len(packed))
            data += bytes(73) + block(packed)
        else:
            encoded += u32(3 << 30 | enc, len(data), len(body))
            data += bytes(53) + block(body)
    doff = len(data)
    data += block(directory)
    index = (string(mount) + u32(len(entries)) + bytes(8) + u32(0, 1) + struct.pack('<QQ', doff, len(directory))
             + bytes(20) + u32(len(encoded)) + encoded + u32(0))
    footer = bytes(16) + bytes([int(key is not None)]) + u32(uepak.PAK_MAGIC, 11) + struct.pack('<QQ', len(data), len(index))
    path.write_bytes(data + block(index) + footer + bytes(20) + b'Oodle' + bytes(155))


def inline(raw): return struct.pack('<I', len(raw)) + raw


def hashes(n): return hashlib.sha1(b'shader').digest() * n   # (a table of zeros is no table: uepak.shader_map_entries)


def shader_table(rows):
    count = struct.pack('<I', len(rows))
    return count + hashes(len(rows)) + count + b''.join(
        inline(code) + struct.pack('<IB', len(raw), *(fr or [3])) for code, raw, *fr in rows)


def packed(raw, kind=6):
    """A made-up Oodle stream: the block and quantum headers of a real one (uepak.oodle_stream), around zlib data"""
    data = zlib.compress(raw)
    return bytes((0x8c, kind)) + (len(data) - 1).to_bytes(3, 'big') + bytes(3 * (kind >> 7)) + data


def unpacked(code): return zlib.decompress(code[8 if code[1] >> 7 else 5:])


def zen(cls, payload, declared=None):
    head = bytearray(144)
    struct.pack_into('<II', head, 0, 0, len(head))
    struct.pack_into('<5I', head, 24, 48, 48, 48, 120, 136)
    class_id = 1 << 62 | uepak.city64(('/script/engine/' + cls).encode('utf-16-le')) & ((1 << 62) - 1)
    struct.pack_into('<Q', head, 56, len(payload) if declared is None else declared)
    struct.pack_into('<Q', head, 80, class_id)
    struct.pack_into('<4I', head, 120, 0, 0, 0, 1)
    return head + payload


class PrepareShared(unittest.TestCase):
    def setUp(self):
        stack = self.enterContext(contextlib.ExitStack())
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        self.rom = self.root / 'romfs'
        self.rom.mkdir()
        exe = self.root / 'exefs'
        exe.mkdir()
        self.main = exe / 'main'
        self.main.write_bytes(b'NSO0' + bytes(252))
        title = '0100ACED00001000'
        (exe / 'main.npdm').write_bytes(npdm(int(title, 16)))
        self.profile = self.root / 'games' / title
        self.profile.mkdir(parents=True)
        bid = '00' * 16
        (self.profile / 'game.tsv').write_text(
            f'title_id\t{title}\nprovisional\t1\nsource_build\tmain={bid}\nbuild\tv0\t1.0.0\tmain={bid}\n'
            f'survey_revision\t{split_android.android_profile.generator_revision()}\n'
            'modules\tmain\ngraphics\tunknown\nshader_groups\t\nshader_note\tsynthetic\n')
        stack.enter_context(patch.dict(os.environ, J='1', DM_GAME=title, DM_GAMES_FIRST='1',
                                      DM_GAMES_DIR=str(self.profile.parent), DM_SPLIT_RESUME=str(self.root / 'resume'),
                                      DM_UE_SHADERS=str(self.root / 'ue_shaders'), NX_PACK_VERSION='0', DM_SPLIT_DUMP=''))
        stack.enter_context(patch.object(split_config, 'GAME', split_android.game.load()))
        stack.enter_context(patch.object(sys, 'platform', 'android'))
        stack.enter_context(patch.object(split_decoder, '_PROBE_DECODER', True, create=True))
        self.strict_decode = split_decoder.oodle
        self.decode = stack.enter_context(patch.object(split_decoder, 'oodle', side_effect=lambda data, n: zlib.decompress(data)))
        self.pkg = self.root / 'pkg'
        self.argv = ['split_android.py', str(self.rom), str(self.main), str(self.pkg),
                     *[str(self.root / n) for n in split_android.TABLES]]
        self.marker = self.profile / 'split.tsv'

    def publish(self, dlc=None):
        with patch.object(sys, 'argv', self.argv + ([str(dlc)] if dlc else [])), contextlib.redirect_stdout(io.StringIO()) as self.log:
            split_android.main()
        return list(split_android.records(self.profile / 'shader_map.tsv'))[1:]

    def test_program_image_released_before_reading_archive_tables(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1))
        released, checks = [], []
        class Image(bytes):
            def __del__(self): released.append(True)
        read, scan = shader_exefs.nso_image, shader_shared.shared_shaders
        def check(*args):
            checks.append(bool(released))
            return scan(*args)
        with patch.object(shader_split, 'nso_image', lambda p: Image(read(p))), patch.object(shader_split, 'shared_shaders', check):
            self.assertEqual(len(self.publish()), 1)
        self.assertEqual(checks, [True])

    def test_last_archive_closed_before_file_workers(self):
        import prepare_split
        self.global_and_inline()
        (self.rom / 'loose.bin').write_bytes(b'plain')
        scan = prepare_split.PrepareScan(None, 1, None)
        still_open = []
        def workers(files, common, zdicts):
            still_open.append(len(shader_unreal._PAKS))
        with patch.object(split_config, 'PREPARE_SCAN', scan), patch.object(scan, 'file_workers', workers):
            self.assertEqual(len(self.publish()), 2)
        self.assertEqual(still_open, [0])

    def test_recognized_broken_patch_blocks_base_publication(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1))
        bad = shared(self.rom, 'Game_0_P.utoc', LIB, pixel(2))
        header = bytearray(bad.read_bytes())
        struct.pack_into('<I', header, 32, 13)
        bad.write_bytes(header)
        with self.assertRaisesRegex(SystemExit, r'Game_0_P.utoc.*13 bytes'): self.publish()
        self.assertFalse(self.marker.exists())
        bad.unlink()
        pak = self.rom / 'Game_0_P.pak'
        pak.write_bytes(b'\0' + struct.pack('<IIQQ', uepak.PAK_MAGIC, 4, 12345, 1) + bytes(20))
        with self.assertRaisesRegex(SystemExit, r'Game_0_P.pak.*past the end'): self.publish()
        self.assertFalse(self.marker.exists())
        pak.write_bytes(b'unrelated format')
        self.assertEqual(len(self.publish()), 1)

    def test_scan_without_shaders_names_what_it_read(self):   # an unknown container: the player's log is all there is to learn its format from
        (self.rom / 'data').mkdir()
        (self.rom / 'data/a.xyz').write_bytes(b'XYZ1' + bytes(996)); (self.rom / 'data/b.xyz').write_bytes(b'XYZ1' + bytes(996)); (self.rom / 'list').write_bytes(b'')
        log = io.StringIO()
        with patch.dict(os.environ, DM_PACKER_COMMIT='old', NX_SPLIT_READER='1234567890abcdef'), patch.object(sys, 'argv', self.argv), contextlib.redirect_stdout(log):
            split_android.main()
        self.assertIn("no shaders: 2 .xyz files from 58595a31 b'XYZ1', 0.0 MB\nno shaders: 1 (no extension) files from  b'', 0.0 MB\n", log.getvalue())
        # the game is not lost: it starts with no library, the shader layer builds what it asks for, and an app with the reader searches again ("unreadable")
        stamp = dict(ln.split('\t', 1) for ln in self.marker.read_text().splitlines())
        self.assertEqual((stamp['count'], stamp['unreadable']), ('0', '1')); self.assertNotIn('none', stamp)
        self.assertEqual(stamp['reader'], 'empty-1234567890abcdef')
        g = split_android.game.load()
        self.assertEqual(stamp['inputs'], split_android.dmsh_chain.inputs(g)); self.assertEqual(g.get('graphics'), 'nvn')   # the host refuses 'unknown'
        self.assertEqual(self.publish_after_reader(), 1)

    def none_found(self, why, **env):
        with patch.dict(os.environ, env), patch.object(sys, 'argv', self.argv), contextlib.redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, why): split_android.main()

    def test_zero_keys_with_omissions_or_without_a_reader_version(self):
        (self.rom / 'data.txt').write_bytes(b'nothing here')
        with patch.dict(os.environ, DM_PACKER_COMMIT='old', NX_SPLIT_READER=''):
            self.assertEqual(self.publish(), [])
            self.assertIn('reader\told\n', self.marker.read_text())
        with patch.dict(os.environ, DM_PACKER_COMMIT='old', NX_SPLIT_READER='1234567890abcdef'):
            split_android.publish(split_android.game.load(), self.pkg, [Path(p) for p in self.argv[4:8]], unreadable=1)
            self.assertIn('reader\told\n', self.marker.read_text())

    def test_scan_without_shaders_names_the_files_inside_the_picked_package(self):
        import romfs
        from test_nup import write_nup
        dump = self.root / 'dump/base'
        (self.rom / 'data').mkdir()
        for name in ('a', 'b'): (self.rom / f'data/{name}.xyz').write_bytes(b'XYZ1' + bytes(996))
        shutil.copytree(self.rom, dump / 'romfs')
        shutil.copytree(self.main.parent, dump / 'exefs')
        package = write_nup(dump.parent, self.root / 'Game.nup', '--raw')
        picked = self.root / 'picked.nup'
        self.argv[1:3] = [f'{picked}:base/romfs', f'{picked}:base/exefs/main']
        addon = self.root / 'addon'
        addon.mkdir(); (addon / 'list.abc').write_bytes(b'ABCD')
        group = "no shaders: 2 .xyz files from 58595a31 b'XYZ1', 0.0 MB"
        with package.open('rb') as fd, patch.dict(os.environ, DM_NUP_FD=f'{fd.fileno()}:{picked}', DM_PREPARE_HEADS=str(self.root / 'heads')):
            self.assertEqual(self.publish(addon), [])
            self.assertIn(group, self.log.getvalue())
            self.assertIn("no shaders: 1 .abc files from 41424344 b'ABCD'", self.log.getvalue())
            romfs.save_heads(self.argv[1], {f'data/{name}.xyz': (1000, (b'XYZ1' + bytes(28)).hex()) for name in ('a', 'b')})
            with patch.object(romfs, 'open', side_effect=AssertionError('reread surveyed file')), contextlib.redirect_stdout(io.StringIO()) as log:
                split_android.census([self.argv[1]])
            self.assertIn(group, log.getvalue())
        self.assertIn('count\t0\nunreadable\t1\n', self.marker.read_text())

    def test_no_shader_in_a_file_that_did_not_read_stops(self):   # its shaders may all lie in it (an SD card's EIO, a cut copy)
        (self.rom / 'big.pak').write_bytes(b'XYZ1' + bytes(996))
        real = scan_files.scan_open
        def broken(args, *rest):
            if args[1] == 'big.pak': raise OSError(5, 'Input/output error')
            return real(args, *rest)
        with patch.object(scan_files, 'scan_open', broken): self.none_found(r'1 file\(s\) could not be read, first: .*big.pak.*Errno 5', DM_SPLIT_INCOMPLETE='1')
        self.assertFalse(self.marker.exists())
        def unknown(args, *rest):
            if args[1] == 'big.pak': archive_fields.red('/big.pak: version 9 is not known')
            return real(args, *rest)
        with patch.object(scan_files, 'scan_open', unknown), patch.object(split_config, 'GENERIC', False), patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'): self.assertEqual(self.publish(), [])
        self.assertIn('unreadable\t1', self.marker.read_text())   # read, of an unknown format: the game starts without a library

    def test_no_shader_in_a_damaged_nup_stops(self):
        (self.rom / 'big.pak').write_bytes(b'XYZ1' + bytes(996))
        with patch.object(split_android, 'damaged_file', lambda paths: 'game.nup:romfs/big.pak'), patch.object(split_android, 'census', side_effect=OSError('card removed')):
            self.none_found('The .nup is damaged: game.nup:romfs/big.pak')
        self.assertFalse(self.marker.exists())

    def test_a_search_that_finds_nothing_leaves_an_earlier_result(self):
        toc = shared(self.rom, 'Game.utoc', LIB, pixel(1))
        rows = self.publish(); before = self.marker.read_bytes()
        toc.unlink(); toc.with_suffix('.ucas').unlink(missing_ok=True); (self.rom / 'a.xyz').write_bytes(b'XYZ1' + bytes(996))
        with patch.object(split_android, 'census', side_effect=OSError('card removed')):
            self.none_found('an earlier search')
        self.assertEqual(self.marker.read_bytes(), before)
        self.assertEqual(list(split_android.records(self.profile / 'shader_map.tsv'))[1:], rows)
        (self.profile / 'shader_map.tsv').write_text(split_android.MAP_HEADER); self.marker.unlink()   # a new survey emptied the list (android_profile.discover)
        self.none_found('an earlier search')
        (self.profile / split_android.FOUND).unlink()   # prepared by an app without the note: the pack's library tells (PackService)
        self.none_found('an earlier search', DM_SPLIT_HAD='1')
        self.assertFalse(self.marker.exists())

    def test_a_repeated_search_leaves_the_result_until_it_has_its_own(self):   # without it the game could not be played meanwhile
        shared(self.rom, 'Game.utoc', LIB, pixel(1))
        self.publish(); before = self.marker.read_bytes()
        self.assertIn(f'search\t{split_android.versions.SEARCH}\n'.encode(), before)
        def stopped(**_):
            self.assertEqual(self.marker.read_bytes(), before)
            raise SystemExit('stopped')
        with patch.object(shader_split, 'main', stopped), self.assertRaisesRegex(SystemExit, 'stopped'): self.publish()
        self.assertEqual(self.marker.read_bytes(), before)

    def publish_after_reader(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1))
        rows = self.publish()
        self.assertNotIn('unreadable', self.marker.read_text())
        return len(rows)

    @patch.object(split_config, 'GENERIC', True)
    def test_unmarked_limit_survives_publication_and_retries(self):
        import test_split_generic as g
        a, b = g.nvn1('vs', 1), g.nvn1('ps', 2)
        (self.rom / 'a').write_bytes(g.record([a]))
        z = zlib.compressobj(wbits=-15)
        (self.rom / 'b').write_bytes(z.compress(g.record([b])) + z.flush())
        with patch.object(unmarked, 'FILE_BYTES', 128):   # no program before the limit: named, and no stop
            self.assertEqual({r[3] for r in self.publish()}, g.keys([a]))
        self.assertIn('1 file(s) not searched to the end for unmarked shaders, none found in them, first: /b: unmarked stream budget exhausted (', self.log.getvalue())
        self.assertNotIn('unreadable', self.marker.read_text())
        self.marker.unlink()
        def after_one(budget, *args):   # a program was found, then the limit: more may follow, so the file counts as unreadable
            budget.programs -= 1
            raise unmarked.Limit('file tries')
        with patch.object(unmarked.Budget, 'begin', after_one): self.lost_shader(g.keys([a]), 'shader budget exhausted')
        self.assertEqual({r[3] for r in self.publish()}, g.keys([a, b]))
        self.assertNotIn('unreadable', self.marker.read_text())

    def predecode(self, root, out):
        work = self.root / 'desktop'
        entries, n = uepak.job(str(root), str(self.main), str(work), decode=lambda data, n: zlib.decompress(data))
        self.assertEqual(n, 0)
        uepak.finish(str(work), str(out))
        return entries

    @patch.object(split_config, 'GENERIC', True)
    def test_resume_inside_loose_batch_after_archive_scan(self):
        import prepare_split
        import test_split_generic as g
        self.global_and_inline()
        z = zlib.compressobj(level=0, wbits=-15)
        plain = z.compress(b'x' * 128) + z.flush()
        names = ['a.pak', 'b.ucas', 'c.ucas']
        # Two unpaired controls in the file itself accompany the exhausted marker search.
        (self.rom / names[0]).write_bytes(b'x' * 127 + b'\0' + shader_program.GFX_MAGIC + bytes(512) + g.nvn1('vs', 7)[0] * 2)
        (self.rom / names[1]).write_bytes(plain)
        (self.rom / names[2]).write_bytes(g.record([g.nvn1('vs', 3)]))
        resume = self.root / 'resume'
        read, scanned = scan_files.scan_file, []
        def scan(job, raw=None):
            if len(job) == 2 and job[1] in names:
                scanned.append(job[1])
                if job[1] == stop:
                    # Only the files on disk at the next read survive a process exit.
                    shutil.copytree(resume, self.root / 'saved')
                    raise KeyboardInterrupt
            return read(job, raw)
        def tables(): return [(self.profile / name).read_bytes() for name in split_android.TABLES]
        with patch.object(unmarked, 'FILE_LENGTHS', 0), patch.object(unmarked, 'FILE_INPUT', 1), \
             patch.object(scan_cache.ScanCache, 'EVERY', 0), patch.object(scan_files, 'scan_file', scan):
            for i, stop in enumerate([*names[1:], None]):
                scanned.clear()
                with patch.object(split_config, 'PREPARE_SCAN', prepare_split.PrepareScan(None, 1, None)):
                    if stop:
                        with self.assertRaises(KeyboardInterrupt): self.publish()
                        if i == 0: self.assertIn('(file LZ4 lengths); /a.pak: 2 control section(s) with no code area', self.log.getvalue())
                        else: self.assertIn('/b.ucas: unmarked stream budget exhausted (file input)', self.log.getvalue())
                        self.assertFalse(self.marker.exists())
                        shutil.rmtree(resume)
                        (self.root / 'saved').rename(resume)
                    else:
                        self.assertEqual(len(self.publish()), 3)
                        self.assertIn('2 file(s) not searched to the end for unmarked shaders', self.log.getvalue())
                        self.assertNotIn('unreadable', self.marker.read_text())
                self.assertEqual(scanned, names[i:i + 2])
            resumed = tables()
            with patch.dict(os.environ, DM_SPLIT_RESUME=str(self.root / 'fresh')), patch.object(split_config, 'PREPARE_SCAN', prepare_split.PrepareScan(None, 1, None)):
                self.publish()
            self.assertEqual(tables(), resumed)

    def test_partial_and_complete_predecoded_set(self):
        second = chunk_id(4, uepak.IO_SHADER_LIBRARY)
        raw1, raw2 = pixel(1), pixel(2)
        container(self.rom, 'Game.utoc', [(LIB, library([(GROUP, raw1, raw1)])), (GROUP, raw1),
                                         (second, library([(OTHER, raw2, raw2)])), (OTHER, raw2)], compressed=True)
        copies = self.root / 'ue_shaders'
        self.predecode(self.rom, copies)
        name = lambda identity: 'ShaderArchive-IoStore-' + identity[:8].hex() + '.ushaderbytecode'
        second_copy = (copies / name(second)).read_bytes()
        (copies / name(second)).unlink()
        self.assertEqual({r[4] for r in self.publish()}, {f'/ue_shaders/{name(k)}#UE0' for k in (LIB, second)})
        self.assertIn('count\t2\n', self.marker.read_text())
        self.assertEqual(self.decode.call_count, 2)
        (copies / name(second)).write_bytes(second_copy)
        self.decode.reset_mock()
        self.assertEqual(len(self.publish()), 2)
        self.decode.assert_not_called()

    def test_paired_program_reads_both_mounts(self):
        base = self.root / 'base' / 'romfs'
        shared(base, 'Game.utoc', LIB, pixel(1))
        shared(self.rom, 'Game.utoc', LIB, pixel(2))
        self.argv[1] = str(base)
        self.assertEqual(len(self.publish()), 1)   # program zero does not pick up siblings
        title = '0100ACED00001001'
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace(self.profile.name, title))
        self.profile = self.profile.rename(self.profile.with_name(title))
        self.marker = self.profile / 'split.tsv'
        self.main.with_name('main.npdm').write_bytes(npdm(int(title, 16)))
        os.environ['DM_GAME'] = title
        split_config.GAME = split_android.game.load()
        # A flattened program with a data-only update uses its base executable, but only the update's data.
        self.assertEqual(len(self.publish()), 1)
        # Paired program, selected by the same folder lookup as the packer.
        paired = self.root / 'base/program/1'
        paired.mkdir(parents=True)
        self.rom = self.rom.rename(paired / 'romfs')
        self.main = self.main.parent.rename(paired / 'exefs') / 'main'
        self.argv[2] = str(self.main)
        (base.parent / 'exefs').mkdir()
        (base.parent / 'exefs/main.npdm').write_bytes(npdm(int(title, 16) - 1))
        (base.parent / 'exefs/main').write_bytes(self.main.read_bytes())
        os.environ['DM_SPLIT_DUMP'] = str(self.root)
        self.assertEqual({r[4].split('ShaderArchive')[0] for r in self.publish()},
                         {'/ue_shaders/', '/program/1/ue_shaders/'})
        self.assertEqual({r[3] for r in self.publish()}, {'39bded2c92589b48', 'e90e3cb8c17e5da5'})
        self.argv[1] = str(self.rom)
        self.assertEqual(len(self.publish()), 1)   # flattened dump

    def test_paired_program_nup(self):
        from test_nup import two_bases, EDITION, VER
        archive = two_bases(self.root / 'pair', reverse=True)
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace(self.profile.name, f'{EDITION:016X}'))
        split_config.GAME = split_android.game.load()
        stand = self.root / 'picked/game.nup'
        stand.parent.mkdir()
        with archive.open('rb') as backing, patch.dict(os.environ, DM_SPLIT_DUMP=str(stand), DM_NUP_FD=f'{backing.fileno()}:{stand}'):
            base = f'{stand}:update/{VER}/romfs'
            own = f'{stand}:program/1/romfs'
            main = f'{stand}:program/1/exefs/main'
            self.assertEqual(shader_split.program_romfs([base], [main]), {own: 'program/1'})
            self.assertEqual(shader_split.program_romfs([base, own], [main]), {})
            self.assertEqual(shader_split.program_romfs([base], [f'{stand}:base/exefs/main']), {})

    def test_addon_has_its_own_mount_and_source_prefix(self):
        addon = self.root / 'dlc' / 'addon1'
        shared(self.rom, 'Game.utoc', LIB, pixel(1))
        shared(addon, 'Game_10_P.utoc', LIB, pixel(2), compressed=True)
        self.assertEqual({r[4].split('ShaderArchive')[0] for r in self.publish(addon)},
                         {'/ue_shaders/', '/aoc/addon1/ue_shaders/'})
        self.assertIn('count\t2\n', self.marker.read_text())
        self.assertEqual(self.decode.call_count, 3)
        copies = addon.parent / 'ue_shaders'
        self.predecode(addon, copies)
        self.decode.reset_mock()
        self.assertEqual(len(self.publish(addon)), 2)
        self.decode.assert_not_called()

    def test_missing_decoder_summary_blocks_publication(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1), compressed=True)
        for verified in (False, True):
            client, host = socket.socketpair()
            calls = []
            # Start the peer only when the retry actually opens a new decoder.
            thread = None
            def start_client(p, game, main, log, stage, library=''):
                nonlocal thread
                p.sock, p.log, p.stage = client, log, stage   # noqa: B023  # called within this iteration
                p.requests, p.refused, p.shown, p.gone, p.last_log = 0, 0, 0, False, None
                def serve():
                    with host, host.makefile('rb') as src:   # noqa: B023  # called within this iteration
                        while head := src.read(16):
                            size, raw = struct.unpack('<QQ', head)
                            host.sendall(struct.pack('<Q', raw) + zlib.decompress(src.read(size)))   # noqa: B023  # called within this iteration
                            calls.append(raw)   # noqa: B023  # called within this iteration
                        if verified:   # noqa: B023  # called within this iteration
                            log.write(f'[dm] DM_OODLE_SERVE: {len(calls)} requests, 0 failed\n'.encode())   # noqa: B023  # called within this iteration
                            log.flush()
                thread = threading.Thread(target=serve)
                thread.start()
            with client, host, patch.object(split_decoder, 'oodle', self.strict_decode), patch.object(android_oodle.Decoder, '__init__', start_client):
                if verified:
                    self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
                else:
                    with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'summary for 3 requests, 0 refused'): self.publish()
                    self.assertFalse(self.marker.exists())
                    self.assertFalse(self.pkg.exists())
            if thread: thread.join(2)
            self.assertEqual(len(calls), 3, 'Retry must reissue the unverified requests')

    def test_kill_after_last_checkpoint_requires_fresh_session(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1), compressed=True)
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace('graphics\tunknown', 'graphics\tnvn'))
        expected = self.publish()
        # On disk at the kill point: every part persisted, session started, no final handshake.
        (self.root / 'resume/decoder.active').touch()
        self.decode.reset_mock()
        class Tables(dict): pass
        previous, sort = [], shader_split.split_tables
        def check(*args, **kwargs):
            if previous: self.assertIsNone(previous[-1](), 'unverified shader tables still live during retry')
            tables = Tables(sort(*args, **kwargs))
            previous.append(weakref.ref(tables))
            return tables
        with patch.object(shader_split, 'split_tables', check):
            self.assertEqual(self.publish(), expected)
        self.assertEqual(len(previous), 2)
        self.assertEqual(self.decode.call_count, 3)

    def decoder_replies(self, replies):
        """One socket pair and host log per service. None cuts the stream in the middle of its reply."""
        services = []
        def connect(proc, game, main, log, stage, library=""):
            responses = replies[len(services)]
            proc.sock, host = socket.socketpair()
            self.addCleanup(host.close)
            self.addCleanup(proc.sock.close)
            proc.log, proc.stage, proc.gone, proc.last_log = log, stage, False, None
            proc.requests, proc.refused, proc.shown = 0, 0, 0
            services.append(proc)
            for reply in responses:
                if reply == 'killed':   # by Android: half a reply, and no word from the host
                    host.sendall(b'\x01')
                    log.write(b'host started\n')
                    break
                if reply is None:
                    host.sendall(b'\x01')
                    log.write(b'host started\n' + b'loading modules\n' * 150 + f'game called nn::diag abort (service {len(services)})\n'.encode()
                              + b'thread dump\n' * 400 + b'end of dump\n')
                    break
                host.sendall(struct.pack('<Q', len(reply)) + reply)
            else:
                log.write(f'[dm] DM_OODLE_SERVE: {len(responses)} requests, 0 failed\n'.encode())
            log.flush()
            host.shutdown(socket.SHUT_WR)
        self.enterContext(patch.object(android_oodle.Decoder, '__init__', connect))
        self.enterContext(patch.object(split_decoder, 'oodle', self.strict_decode))
        return services

    def test_verify_before_loose_scan_reuses_only_matching_archive_checkpoints(self):
        import prepare_split
        a, b = inline(pixel(1)), inline(pixel(2))
        services = self.decoder_replies([[a], [a], [b]])
        archive = self.rom / 'Game.pak'
        pak_file(archive, [('A.uexp', a)], compressed=['A.uexp'])
        (self.rom / 'loose.bin').write_bytes(b'plain')
        scan = prepare_split.PrepareScan(None, 1, None)
        with patch.object(split_config, 'PREPARE_SCAN', scan), patch.dict(os.environ, DM_PACKER_COMMIT='first'):
            with patch.object(scan, 'file_workers', side_effect=KeyboardInterrupt):
                for version, expected in [('first', 1), ('first', 1), ('second', 2), ('second', 3)]:
                    os.environ['DM_PACKER_COMMIT'] = version
                    if expected == 3: pak_file(archive, [('A.uexp', b)], compressed=['A.uexp'])
                    with self.assertRaises(KeyboardInterrupt): self.publish()
                    self.assertFalse(self.marker.exists())
                    self.assertFalse(list((self.root / 'resume').glob('decoder.*')))
                    self.assertEqual([p.requests for p in services], [1] * expected)
            self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
        self.assertEqual(len(services), 3)

    def test_verify_before_loose_scan_rejects_an_extra_reply(self):
        import prepare_split
        a, b = inline(pixel(1)), inline(pixel(2))
        pak_file(self.rom / 'Game.pak', [('A.uexp', a)], compressed=['A.uexp'])
        # The loose package needs the decoder again after the archive is verified.
        (self.rom / 'Cache.xxx').write_bytes(ue3.UE3_TAG + struct.pack('<I', 1) + ue3.UE3_TAG + struct.pack('<5I', 16, 3, 8, 3, 8) + b'zip')
        services = self.decoder_replies([[a, a], [b], [bytes(8)]])
        scan = prepare_split.PrepareScan(None, 1, None)
        with patch.object(split_config, 'PREPARE_SCAN', scan):
            with patch.object(scan, 'file_workers', wraps=scan.file_workers) as workers:
                with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'unexpected data'): self.publish()
                workers.assert_not_called()
            self.assertFalse(self.marker.exists())
            self.assertTrue((self.root / 'resume/decoder.pending').exists())
            self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
        self.assertEqual([p.requests for p in services], [1, 1, 1])
        self.assertTrue(all(p.log.closed for p in services))

    def test_decoder_exit_then_a_fresh_service(self):
        raw = inline(pixel(2))
        container(self.rom, 'PJ045-Sage.utoc', [(chunk_id(1, 1), inline(pixel(1))), (chunk_id(2, 1), raw)], compressed=True, names=['A.uexp', 'B.uexp'])
        services = self.decoder_replies([[None], [None], [raw]])
        with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'exited or sent an incomplete reply') as failure:
            self.publish()
        self.assertFalse(self.marker.exists())
        self.assertTrue(split_android.reading)
        self.assertIn('host started', str(failure.exception))
        self.assertIn('game called nn::diag abort (service 1)', str(failure.exception))
        self.assertIn('\n...\n', str(failure.exception))
        self.assertIn('end of dump', str(failure.exception))
        resume = self.root / 'resume'
        self.assertTrue((resume / 'decoder.pending').exists())

        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'), patch.object(sys, 'argv', self.argv), contextlib.redirect_stdout(io.StringIO()) as out:
            split_android.main()
        self.assertFalse(split_android.reading)
        self.assertEqual([row[3] for row in list(split_android.records(self.profile / 'shader_map.tsv'))[1:]], ['e90e3cb8c17e5da5'])
        self.assertIn('unreadable\t1\n', self.marker.read_text())
        log = out.getvalue()
        self.assertIn('unreadable: /PJ045-Sage.utoc#A.uexp:', log)
        self.assertIn('game called nn::diag abort (service 2)', log)
        summary = '[RED] The split left out 1 unreadable file or part.'
        self.assertEqual(log.count(summary), 1)
        self.assertLess(log.index(summary), log.index('shaders: published'))
        self.assertEqual([p.gone for p in services], [True, True, False])
        self.assertTrue(all(p.log.closed and p.sock.fileno() == -1 for p in services))
        self.assertIsNone(services[-1].last_log)
        self.assertIsNone(split_decoder._OODLE)
        self.assertEqual(list(resume.iterdir()), [])

    def test_retry_rescans_checkpoints_from_the_exited_decoder(self):
        a, b, replacement = [inline(pixel(i)) for i in (1, 2, 3)]
        entries = [('A.uexp', a), ('B.uexp', b)]
        pak_file(self.rom / 'Game.pak', entries, compressed=dict(entries))
        services = self.decoder_replies([[a, None], [replacement, b]])
        with self.assertRaises(split_decoder.DecoderServiceError): self.publish()
        self.assertTrue(list((self.root / 'resume/full').glob('*.pkl')))
        self.assertEqual([r[3] for r in self.publish()], ['4fe2c422709c7437', 'e90e3cb8c17e5da5'])
        self.assertEqual([proc.requests for proc in services], [1, 2])

    def test_last_decoder_stream_can_be_left_out(self):
        pak_file(self.rom / 'Game.pak', [('A.uexp', inline(pixel(1)))])
        # A loose Unreal 3 package with one compressed block reaches scan_file after the pak job.
        (self.rom / 'Cache.xxx').write_bytes(ue3.UE3_TAG + struct.pack('<I', 1) + ue3.UE3_TAG + struct.pack('<5I', 16, 3, 8, 3, 8) + b'zip')
        services = self.decoder_replies([[None]])
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1', DM_PACKER_COMMIT='old', NX_SPLIT_READER='1234567890abcdef'), patch.object(split_config, 'GENERIC', True):
            self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        self.assertEqual(len(services), 1)
        self.assertIn('unreadable\t1\nreader\told\n', self.marker.read_text())
        self.assertEqual(list((self.root / 'resume').iterdir()), [])

    def test_a_killed_decoder_costs_no_file(self):
        a, b = inline(pixel(1)), inline(pixel(2))
        entries = [('A.uexp', a), ('B.uexp', b)]
        pak_file(self.rom / 'Game.pak', entries, compressed=dict(entries))
        services = self.decoder_replies([['killed'], [a, 'killed'], [b]])
        with self.assertRaisesRegex(split_decoder.DecoderServiceError, 'exited or sent an incomplete reply'): self.publish()
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'):
            self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48', 'e90e3cb8c17e5da5'])
        self.assertEqual([p.requests for p in services], [0, 1, 1])
        self.assertNotIn('unreadable', self.marker.read_text())

    def test_native_decoder_for_a_game_without_one(self):
        a = inline(pixel(1))
        pak_file(self.rom / 'Game.pak', [('A.uexp', a)], compressed=['A.uexp'])
        libraries = []
        self.decoder_replies([[a], [a]])
        connect = android_oodle.Decoder.__init__
        def record(proc, game, main, log, stage, library=''):
            libraries.append(library)
            connect(proc, game, main, log, stage, library)
        with patch.object(android_oodle.Decoder, '__init__', record), patch.dict(os.environ, DM_OODLE_OOZ_LIB='libunoodle.so'):
            for own in (False, True):
                with patch.object(split_decoder, 'possible_decoder', return_value=own): self.publish()
        self.assertEqual(libraries, ['libunoodle.so', ''])

    def test_decoder_restart_limit(self):
        limit = split_decoder.DECODER_RESTART_LIMIT
        entries = [(f'{i}.uexp', inline(pixel(i))) for i in range(limit + 2)]
        pak_file(self.rom / 'Game.pak', entries, compressed=dict(entries))
        services = self.decoder_replies([[None]] * (limit + 1))
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'), self.assertRaises(split_decoder.DecoderServiceError) as failure:
            self.publish()
        self.assertIn(f'game called nn::diag abort (service {limit + 1})', str(failure.exception))
        self.assertEqual(len(services), limit + 1)
        self.assertIsNone(split_decoder._OODLE)
        self.assertFalse(self.marker.exists())
        self.assertTrue((self.root / 'resume/decoder.pending').exists())

    def test_damaged_shared_group_keeps_the_next_group(self):
        raw = pixel(2)
        groups = [(GROUP, pixel(1), b'bad'), (OTHER, raw, b'good')]
        container(self.rom, 'Game.utoc', [(LIB, library(groups)), (GROUP, b'bad'), (OTHER, b'good')])
        self.decoder_replies([[None], [raw]])
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'):
            self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
        self.assertIn('unreadable\t1\n', self.marker.read_text())

    def test_sage_ray_modules_keep_archive_indices_and_required_siblings(self):
        vertex = sage(0, struct.pack('<I', 0x461) + bytes(252))
        rows = [(0, vertex)] + [(f, sage(8)) for f in range(6, 10)] + [(5, sage(5))]
        n = len(rows)
        data = struct.pack('<III', 2, 0, n) + bytes(20 * n) + struct.pack('<II', 0, n)
        payload = bytearray()
        for fr, raw in rows:
            data += struct.pack('<QIIB', len(payload), len(raw), len(raw), fr)
            payload += raw
        data += bytes(8) + payload
        with contextlib.redirect_stdout(io.StringIO()) as log:
            kept = shader_unreal.ue_shaders(data, 'Global')
        self.assertEqual([r[:2] for r in kept], [('Global#UE0', 'vs'), ('Global#UE5', 'cs')])
        self.assertEqual(log.getvalue().count('[RED]'), 4)
        self.assertRegex(log.getvalue(), r'Global: shader 3.*ray.*frequency 8.*left out')
        pak_file(self.rom / 'Game.pak', [('Global.ushaderbytecode', data)])
        self.assertEqual({r[4].split('#')[-1] for r in self.publish()}, {'UE0', 'UE5'})

    def test_sage_ray_module_in_iostore_and_inline_shader_map(self):
        ray, compute = sage(8), sage(5)
        raw = ray + compute
        data = struct.pack('<III', 1, 0, 2) + bytes(40) + struct.pack('<I', 1) + GROUP
        data += struct.pack('<II2Q', 0, 2, 8, 5 | len(ray) << 34)
        data += struct.pack('<8I', 1, 0, 2, len(raw), len(raw), 2, 0, 1)
        container(self.rom, 'Game.utoc', [(LIB, data), (GROUP, raw)])
        self.assertEqual([r[4].split('#')[-1] for r in self.publish()], ['UE1'])
        table = struct.pack('<I', 2) + hashes(2) + struct.pack('<I', 2)
        table += inline(ray) + struct.pack('<IB', len(ray), 8) + inline(compute) + struct.pack('<IB', len(compute), 5)
        kept = []
        with contextlib.redirect_stdout(io.StringIO()) as log:
            shader_unreal.ue_inline_shaders(table, 'Global', kept, 'global')
        self.assertEqual([r[1] for r in kept], ['cs'])
        self.assertRegex(log.getvalue(), r'Global: shader at 0x34.*frequency 8.*left out')

    def test_sage_archive_pixel_and_compute_with_shifted_frequencies(self):
        pixel_code = struct.pack('<I', 0x1462) + bytes(252)
        rows = [(2, 5, sage(1, pixel_code)), (3, 7, sage(5)), (4, 7, sage(8)), (5, 5, sage(5))]
        with contextlib.redirect_stdout(io.StringIO()) as log:
            kept = list(shader_unreal.ue_entries('Global', rows))
        self.assertEqual([(i, r[1]) for i, r in kept], [(2, 'ps'), (3, 'cs'), (5, 'cs')])
        self.assertIn('ray miss', log.getvalue())
        for fr, raw in [(5, sage(0, pixel_code)), (5, sage(1, struct.pack('<I', 0x461) + bytes(252))), (7, sage(5, b''))]:
            with self.assertRaises(SystemExit):
                shader_unreal.ue_record('Global', 1, fr, raw)

    def test_sage_ray_module_requires_consistent_frequency_and_control(self):
        # UE frequencies 1 and 2 use NVN2 stage bytes 7 and 6. Both remain required.
        self.assertEqual(shader_unreal.ue_record('Global', 1, 1, sage(7))[1], 'ms')
        self.assertEqual(shader_unreal.ue_record('Global', 2, 2, sage(6))[1], 'ts')
        # Even a plausible pixel SPH cannot override the ray control byte.
        ray = sage(8, struct.pack('<I', 0x1462) + bytes(252))
        for fr, raw in [(8, pixel(1)), (8, sage(5)), (8, sage(9)), (8, sage(8, b'')),
                        (3, ray[:-1]), (3, ray), (10, ray), (5, sage(7)), (3, sage(1))]:
            with self.subTest(fr=fr, size=len(raw)), self.assertRaises(SystemExit):
                shader_unreal.ue_record('Global', 3, fr, raw)

    @patch.object(split_config, 'GENERIC', True)  # The test imports split before installing the provisional profile.
    def test_compute_layouts_survive_interleaved_groups_and_resume(self):
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace('graphics\tunknown', 'graphics\tnvn'))
        first = sage(5)
        ctl = len(first) - 0xd8
        def change(offset, value):
            i = ctl + offset
            return first[:i] + bytes([value]) + first[i+1:]
        driver, one = change(0xb5, 16), change(0x58, 1)
        # Two layouts in group 0. Group 1 contains another and a later copy of
        # the first. The last occurrence wins separately for each layout.
        size = len(first)
        data = struct.pack('<III', 1, 0, 4) + bytes(80) + struct.pack('<I', 2) + GROUP + OTHER
        data += struct.pack('<II4Q', 0, 4, 5, 5 | 1 << 4, 5 | size << 34, 5 | 1 << 4 | size << 34)
        data += struct.pack('<I8I', 2, 0, 2, size * 2, size * 2, 2, 2, size * 2, size * 2)
        data += struct.pack('<5I', 4, 0, 2, 1, 3)
        container(self.rom, 'Game.utoc', [(LIB, data), (GROUP, first + driver), (OTHER, one + first)])
        read = uepak.Toc.read
        def pause(toc, index, decode):
            if toc.ids[index] == OTHER: raise KeyboardInterrupt
            return read(toc, index, decode)
        with patch.object(uepak.Toc, 'read', pause), self.assertRaises(KeyboardInterrupt): self.publish()
        self.assertFalse(self.marker.exists())
        with patch.object(uepak.Toc, 'read', autospec=True, side_effect=read) as fetch:
            rows = self.publish()
            self.assertEqual([t.ids[i] for t, i, _ in (c.args for c in fetch.call_args_list)], [OTHER])
            fetch.reset_mock()
            self.assertEqual(self.publish(), rows)
            fetch.assert_not_called()
        expected = {}
        for i, blob in enumerate((first, one, driver, first)):
            where, _, control, code = shader_unreal.ue_record('Global', i, 5, blob)
            expected[shader_program.skey(control, code, True)] = where.split('#')[-1]
        self.assertEqual(len(rows), 3)
        self.assertEqual({r[3]: r[4].split('#')[-1] for r in rows}, expected)
        self.assertEqual(sum(p.read_bytes().count(b'BTCDBTCDCSL1') for p in self.pkg.glob('*.bin')), 3)

    def test_interleaved_groups_reduce_before_reading_next_group(self):
        raw = pixel(1)
        # Group zero owns indices 0 and 2. Group one owns index 1, another copy of the same shader.
        n = 3
        data = struct.pack('<III', 1, 0, n) + bytes(20 * n) + struct.pack('<I', 2) + GROUP + OTHER
        data += struct.pack('<II3Q', 0, n, 3, 3 | 1 << 4, 3 | len(raw) << 34)
        data += struct.pack('<I8I', 2, 0, 2, 2 * len(raw), 2 * len(raw), 2, 1, len(raw), len(raw))
        data += struct.pack('<4I', 3, 0, 2, 1)
        container(self.rom, 'Game.utoc', [(LIB, data), (GROUP, raw * 2), (OTHER, raw)])
        read = uepak.Toc.read
        with patch.object(split_config, 'KEEP', set()), patch.object(shader_shared, 'entry', wraps=shader_program.entry) as reduce:
            def inspect(toc, index, decode):
                if toc.ids[index] == OTHER:
                    self.assertGreater(reduce.call_count, 0, 'previous group still held as unreduced records')
                return read(toc, index, decode)
            with patch.object(uepak.Toc, 'read', inspect):
                rows = self.publish()
            self.assertEqual([r[4].split('#')[-1] for r in rows], ['UE2'])
            self.assertEqual((self.pkg / rows[0][0]).read_bytes(), shader_program.EMPTY_RECORD)

    def test_resume_skips_completed_groups_and_invalidates_changed_supplier(self):
        # Hold the profile input fixed across publication (an unknown profile is promoted to NVN).
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace('graphics\tunknown', 'graphics\tnvn'))
        first, second = pixel(1), pixel(2)
        patch_toc = container(self.rom, 'Patch_10_P.utoc', [(LIB, library([(GROUP, first, first), (OTHER, second, second)]))])
        base = container(self.rom, 'Base.utoc', [(GROUP, first), (OTHER, second)], compressed=True)
        read = uepak.Toc.read
        def pause(toc, i, decode):
            if toc.ids[i] == OTHER: raise KeyboardInterrupt
            return read(toc, i, decode)
        with patch.object(uepak.Toc, 'read', pause), self.assertRaises(KeyboardInterrupt): self.publish()
        self.assertFalse(self.marker.exists())
        self.decode.reset_mock()
        with patch.object(uepak.Toc, 'read', autospec=True, side_effect=read) as fetch:
            rows = self.publish()
            self.assertEqual([(Path(t.path), t.ids[i]) for t, i, _ in (c.args for c in fetch.call_args_list)], [(base, OTHER)])
            fetch.reset_mock()
            self.assertEqual(self.publish(), rows)
            fetch.assert_not_called()
        self.assertEqual(self.decode.call_count, 1)
        # The winning library TOC stays byte-identical. Only its base group's data supplier changes.
        old = patch_toc.read_bytes()
        container(self.rom, 'Base.utoc', [(GROUP, pixel(3)), (OTHER, second)], compressed=True)
        self.assertNotEqual(self.publish(), rows)
        self.assertEqual(patch_toc.read_bytes(), old)
        self.assertEqual(self.decode.call_count, 3)

    def test_shared_mount_releases_replaced_readers_and_closes_on_errors(self):
        for i in range(37):
            pak_file(self.rom / f'Game_{i}_P.pak', [('Content/Global.ushaderbytecode', archive(pixel(i)))])
        readers, peaks, original = [], [], uepak.open
        def track(path, *a, **kw):
            f = original(path, *a, **kw)
            if str(path).endswith('.pak'):
                readers.append(f)
                peaks.append(sum(not r.closed for r in readers))
            return f
        with patch.object(uepak, 'open', track):
            self.assertEqual(len(self.publish()), 1)
            self.assertLessEqual(max(peaks), 3)   # current and replacing archive, plus an optional probe
            self.assertTrue(all(f.closed for f in readers))
            listing, _ = uepak.job(str(self.rom), str(self.main), str(self.root / 'job'))
            self.assertEqual(len(listing), 1)
            self.assertLessEqual(max(peaks), 3)
            self.assertTrue(all(f.closed for f in readers))
            (self.rom / 'Bad.pak').write_bytes(bytes(64))
            with patch.object(uepak.Pak, 'copy_to', side_effect=ValueError('synthetic stop')):
                with self.assertRaisesRegex(ValueError, 'synthetic stop'):
                    uepak.job(str(self.rom), str(self.main), str(self.root / 'fail'))
            self.assertTrue(all(f.closed for f in readers))

    def test_same_mounted_pak_member_uses_patch_ten_on_both_paths(self):
        paths = [str(self.rom / f'Game_{n}_P.pak') for n in (10, 2)]
        pak_file(Path(paths[0]), [('Content/Global.ushaderbytecode', archive(pixel(10)))])
        pak_file(Path(paths[1]), [('Global.ushaderbytecode', archive(pixel(2)))], mount=b'../../../Content/')
        entries, requests = uepak.job(str(self.rom), str(self.main), str(self.root / 'job'))
        self.assertEqual(([e['pak'] for e in entries], requests), (['Game_10_P.pak'], 0))
        data = (self.root / 'job/archives/Global.ushaderbytecode').read_bytes()
        self.assertEqual(data, archive(pixel(10)))
        self.assertEqual([r[3] for r in self.publish()], [shader_program.skey(*shader_unreal.ue_shaders(data, 'desktop')[0][2:])])
        # Give the independent inline reader the same overridden mounted path.
        pak_file(Path(paths[0]), [('Content/M.uexp', inline(pixel(10)))])
        pak_file(Path(paths[1]), [('M.uexp', inline(pixel(2)))], mount=b'../../../Content/')
        jobs, _ = shader_unreal.ue_legacy_jobs([(p, Path(p).name) for p in paths])
        self.assertEqual([p for p, _, _ in jobs], paths[:1])

    def test_mixed_shared_pak_preserves_bnsh_offsets_and_pair(self):
        from test_split_targeted import bnsh, vs, ps
        code = archive(pixel(1))
        name = 'ShaderArchive-Global.ushaderbytecode'
        pak_file(self.rom / 'Game.pak', [('Game/' + name, code), ('FX/PluginShaders.bnsh', bnsh(vs(1), ps(2)))])
        self.predecode(self.rom, self.root / 'ue_shaders')
        rows = self.publish()
        self.assertEqual(len(rows), 3)
        pair = {r[2]: r[3] for r in rows if r[4] == '/Game.pak#BNSH@0xa3d#var0'}
        pairs = list(split_android.records(self.profile / 'shader_pairs.tsv'))
        self.assertIn([pair['vertex'], pair['pixel']], pairs)
        self.decode.assert_not_called()

    def test_mixed_shared_ucas_keeps_other_chunks(self):
        from test_split_targeted import bnsh, vs, ps
        raw = pixel(1)
        shader = bnsh(vs(1), ps(2))
        lib = library([(GROUP, raw, raw)])
        offset = (1 << 16) - 3   # BNSH magic straddles a page boundary
        pad = bytes(offset - len(lib) - len(raw))
        container(self.rom, 'Game.utoc', [(LIB, lib), (GROUP, raw), (chunk_id(7, 2), pad + shader)])
        original = romfs.open
        def bounded(path, *args, **kwargs):
            f = original(path, *args, **kwargs)
            if str(path).endswith('.ucas'):
                read = f.read
                def limited(n=-1):
                    self.assertTrue(0 <= n <= 65536, f'partition read({n})')
                    return read(n)
                f.read = limited
            return f
        with patch.object(shader_shared, 'open', bounded), patch.object(uepak, 'open', bounded):
            rows = self.publish()
        self.assertEqual(len(rows), 3)
        self.assertEqual(sum(r[4] == f'/Game.ucas#STORED@0x0#BNSH@{offset:#x}#var0' for r in rows), 2)
        self.decode.assert_not_called()

    def test_incomplete_directory_blocks_base(self):
        name = 'Game/ShaderArchive-Global.ushaderbytecode'
        pak_file(self.rom / 'Game.pak', [(name, archive(pixel(1)))])
        pak_file(self.rom / 'Game_10_P.pak', [(name, archive(pixel(2)))], listed=0)
        with self.assertRaisesRegex(SystemExit, r'Game_10_P.pak.*directory'): self.publish()
        self.assertFalse(self.marker.exists())

    def global_and_inline(self):
        pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', inline(pixel(1)))])
        return container(self.rom, 'Game.utoc', [(chunk_id(7, 1), inline(pixel(2)))])

    def test_short_inline_export_blocks_global(self):
        self.global_and_inline().with_suffix('.ucas').write_bytes(b'')
        with self.assertRaisesRegex(SystemExit, r'unreadable.*Game.utoc'): self.publish()
        self.assertFalse(self.marker.exists())

    def test_missing_inline_key_blocks_global(self):
        self.global_and_inline()
        container(self.rom, 'Game.utoc', [(chunk_id(7, 1), inline(pixel(2)))], encrypted=True)
        with self.assertRaisesRegex(SystemExit, r'Game.utoc.*encrypted'): self.publish()
        self.assertFalse(self.marker.exists())

    def test_stale_base_predecode_loses_to_winning_patch(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1))
        copies = self.root / 'ue_shaders'
        self.predecode(self.rom, copies)
        self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        shared(self.rom, 'Game_10_P.utoc', LIB, pixel(2))
        self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
        (copies / 'sources.json').unlink()
        self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])

    def test_predecode_verifies_copy_and_cross_container_group(self):
        raw = pixel(1)
        container(self.rom, 'Library.utoc', [(LIB, library([(GROUP, raw, raw)]))])
        base = container(self.rom, 'Groups.utoc', [(GROUP, raw)])
        copies = self.root / 'ue_shaders'
        [entry] = self.predecode(self.rom, copies)
        path = copies / entry['name']
        good = path.read_bytes()
        path.write_bytes(archive(pixel(2)))
        self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        path.write_bytes(good)
        self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        supplier = base.with_suffix('.ucas')
        stamp = supplier.stat()
        supplier.write_bytes(pixel(3))
        os.utime(supplier, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        self.assertEqual([r[3] for r in self.publish()], ['4fe2c422709c7437'])

    def test_inline_partition_invalidates_resume(self):
        data = self.global_and_inline().with_suffix('.ucas')
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace('graphics\tunknown', 'graphics\tnvn'))
        self.assertIn('e90e3cb8c17e5da5', {r[3] for r in self.publish()})
        jobs, todo = scan_jobs.scan_jobs([(str(p), p.name) for p in self.rom.iterdir()], {'Game.utoc'}, [str(self.main)])
        before = scan_cache.scan_digest([], jobs + todo, sources=[])
        st = data.stat()
        data.write_bytes(inline(pixel(3)))
        os.utime(data, ns=(st.st_atime_ns, st.st_mtime_ns))
        self.assertNotEqual(scan_cache.scan_digest([], jobs + todo, sources=[]), before)
        warm = self.publish()
        self.assertEqual({r[3] for r in warm}, {'39bded2c92589b48', '4fe2c422709c7437'})
        shutil.rmtree(self.root / 'resume')
        self.assertEqual(self.publish(), warm)

    def test_lz4_shared_group(self):
        import lz4.block
        raw = pixel(1)
        stored = lz4.block.compress(raw, store_size=False)
        self.assertEqual((len(stored), len(raw)), (52, 2450))
        container(self.rom, 'Game.utoc', [(LIB, library([(GROUP, raw, stored)])), (GROUP, stored)])
        self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        self.decode.assert_not_called()

    def mark_decoder(self):
        from test_nup import module
        main = module(b'OodleLZ_Decompress\0')
        self.main.write_bytes(main)
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace('00' * 16, main[0x40:0x50].hex()))

    def test_metadata_in_stored_pak_never_probes_decoder(self):
        self.mark_decoder()
        metadata = struct.pack('<I', 1) + bytes(20) + struct.pack('<IIQQ', 1, 8, 0xb8c, 30650)
        pak_file(self.rom / 'Game.pak', [('Content/Material.uexp', inline(pixel(1))), ('Data/Table.bin', metadata)])
        with patch.object(split_decoder, 'oodle_ask', return_value=(None, False)) as asks:
            self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
            asks.assert_not_called()

    def test_addon_dump_id_in_shared_sources(self):
        ids = ('0100ACED00002001', '0100ACED00002002')
        for folder in ('dlc', 'addons'):
            roots = [self.root / folder / tid / '0/romfs' for tid in ids]
            for j, root in enumerate(roots): shared(root, 'Game.utoc', LIB, pixel(j + 1))
            rows = self.publish(shader_split.LIST_SEP.join(map(str, roots)))
            self.assertEqual({r[4].split('/')[2] for r in rows}, set(ids))

    def test_distinct_mounted_plugin_libraries(self):
        members = [(f'{plugin}/Shaders/Global.ushaderbytecode', archive(pixel(i)))
                   for i, plugin in enumerate(('PluginA', 'PluginB'), 1)]
        pak_file(self.rom / 'Game.pak', members)
        copies = self.root / 'ue_shaders'
        entries = self.predecode(self.rom, copies)
        names = {e['name'] for e in entries}
        self.assertEqual(len(names), 2)
        self.assertEqual({(copies / n).read_bytes() for n in names}, {b for _, b in members})
        self.assertEqual({r[4] for r in self.publish()}, {f'/ue_shaders/{n}#UE0' for n in names})

    def test_extensible_and_incompletely_accounted_exports(self):
        self.global_and_inline()
        for cls, extra, declared in [('datatable', 0, None), ('texture2d', 16, 16)]:
            with self.subTest(cls=cls):
                chunk = zen(cls, bytes(extra) + inline(pixel(2)), declared)
                container(self.rom, 'Game.utoc', [(chunk_id(7, 1), chunk)])
                rows = self.publish()
                self.assertEqual([r[4].split('#')[-1] for r in rows if r[3] == 'e90e3cb8c17e5da5'],
                                 [f'UE{0x94 + extra:x}'])
        chunk = zen('texture2d', inline(pixel(2)))
        struct.pack_into('<I', chunk, 124, 2)   # invalid command in place of Create
        container(self.rom, 'Game.utoc', [(chunk_id(7, 1), chunk)])
        self.assertIn('e90e3cb8c17e5da5', {r[3] for r in self.publish()})
        self.decode.assert_not_called()

    def test_stored_first_row_then_compressed(self):
        self.mark_decoder()
        a, b = pixel(1), pixel(2)
        for rows in ([(a, a), (packed(b), b)], [(packed(b), b), (a, a)]):
            pak_file(self.rom / 'Game.pak', [('Content/M.uexp', shader_table(rows))])
            with patch.object(split_decoder, 'oodle_ask', return_value=(b, False)) as ask:
                self.assertEqual({r[3] for r in self.publish()}, {'39bded2c92589b48', 'e90e3cb8c17e5da5'})
                ask.assert_called_once_with(packed(b), len(b))

    def test_small_global_cache_probe_never_reaches_the_guest(self):
        self.mark_decoder()
        raw = pixel(1)
        bogus = bytes(range(256))
        real = packed(raw)
        cache = shader_table([(bogus, bytes(259))]) + shader_table([(real, raw)])
        pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', cache)])
        def decode(code, size):
            return (None, True) if code == bogus else (raw, False)
        with patch.object(split_decoder, 'oodle_ask', side_effect=decode) as ask:
            self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
            ask.assert_called_once_with(real, len(raw))

    def test_ray_shader_of_an_unknown_layout_is_left_out_by_its_frequency(self):
        # The archive's own table says ray tracing. The host runs none, so its record's layout does not matter.
        for fr in range(6, 10):
            with contextlib.redirect_stdout(io.StringIO()) as log: self.assertIsNone(shader_unreal.ue_record('Global', 1084, fr, sage(8)[:-1]))
            self.assertRegex(log.getvalue(), rf'shader 1084: unsupported .* left out \(frequency {fr}, .* bytes from 476c6f62616c2f54')

    def lost_shader(self, reads, name):
        """One shader (seed 1) reads, and name does not: refused as a whole, and published short of that one alone where that is asked for."""
        with self.assertRaisesRegex(SystemExit, 'complete shader survey: 1 unreadable.*' + name): self.publish()
        self.assertFalse(self.marker.exists())
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'): self.assertEqual({r[3] for r in self.publish()}, reads)
        self.assertIn('unreadable\t1\n', self.marker.read_text())
        self.marker.unlink()

    def test_one_unknown_archive_record_costs_itself(self):
        a, c = '39bded2c92589b48', '4fe2c422709c7437'
        rows = [pixel(1), b'no known record' * 20, pixel(3)]
        table = (struct.pack('<III', 2, 0, 3) + bytes(60) + struct.pack('<II', 0, 3) +
                 b''.join(struct.pack('<QIIB', sum(map(len, rows[:i])), len(r), len(r), 3) for i, r in enumerate(rows)) + struct.pack('<II', 0, 0))
        pak_file(self.rom / 'Game.pak', [('Shaders/X.ushaderbytecode', table + b''.join(rows))])
        self.lost_shader({a, c}, r'shader 1 is neither .*frequency 3, 300 bytes from 6e6f206b6e6f776e')
        # The same shader in an IoStore group of its own.
        (self.rom / 'Game.pak').unlink()
        third = chunk_id(9, uepak.IO_SHADER_CODE)
        groups = [(GROUP, rows[0], rows[0]), (OTHER, rows[1], rows[1]), (third, rows[2], rows[2])]
        container(self.rom, 'Game.utoc', [(LIB, library(groups))] + [(g, stored) for g, _, stored in groups])
        self.lost_shader({a, c}, 'shader 1 is neither')

    def test_one_unknown_shader_of_a_global_cache_costs_itself(self):
        self.mark_decoder()
        bad = b'no known record' * 20
        for rows in ([(bad, bad), (pixel(1), pixel(1))], [(pixel(1), pixel(1)), (packed(bad), bad)], [(packed(bad), bad), (packed(pixel(1)), pixel(1))]):
            pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', shader_table(rows))])
            with patch.object(split_decoder, 'oodle_ask', side_effect=lambda code, n: (unpacked(code), False)):
                self.lost_shader({'39bded2c92589b48'}, 'GlobalShaderCache-X.bin.* shader ')

    def test_ray_shader_of_an_unknown_layout_costs_no_global_cache(self):
        self.mark_decoder()
        ray, raw = sage(8)[:-1], pixel(1)
        for rows in ([(packed(ray), ray, 8), (packed(raw), raw)], [(ray, ray, 8), (packed(raw), raw)], [(packed(raw), raw), (packed(ray), ray, 8)]):
            pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', shader_table(rows))])
            with patch.object(split_decoder, 'oodle_ask', side_effect=lambda code, n: (unpacked(code), False)):
                self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
            self.assertNotIn('unreadable', self.marker.read_text())

    def test_one_broken_container_costs_itself(self):
        shared(self.rom, 'Game.utoc', LIB, pixel(1))
        bad = shared(self.rom, 'Game_0_P.utoc', chunk_id(4, uepak.IO_SHADER_LIBRARY), pixel(2))
        header = bytearray(bad.read_bytes()); struct.pack_into('<I', header, 32, 13); bad.write_bytes(header)
        self.lost_shader({'39bded2c92589b48'}, 'Game_0_P.utoc.*13 bytes')

    def test_full_storage_is_no_unreadable_shader(self):
        pak_file(self.rom / 'Game.pak', [('Shaders/X.ushaderbytecode', archive(pixel(1)))])
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'), patch.object(uepak.Pak, 'copy_to', side_effect=OSError(28, 'No space left on device')):
            with self.assertRaisesRegex(OSError, 'No space left'): self.publish()
        self.assertFalse(self.marker.exists())

    def test_the_decoder_gets_only_whole_streams(self):
        # Rows the game's decoder aborted on (Yoshi, Orbitals), in each place a table is looked for, and an Oodle magic far inside a package of a game without a decoder (EVERSPACE 2).
        small = [(bytes(range(256)), bytes(n)) for n in (259, 511, 512, 768, 38144)]
        marked = [(b'\x8c' + bytes((kind,)) + bytes(range(1, 255)), bytes(n)) for kind in (6, 10, 12, 0x86) for n in (768, 0x40000, 0x40001, 0x90000)]
        real = packed(pixel(1))
        for name in ('Engine/GlobalShaderCache-X.bin', 'Content/M.uexp', 'Content/M.uasset'):
            rows = small if 'Global' in name else small + marked
            data = b'field' + b''.join(shader_table([row]) for row in rows)
            for decoder in (True, False):
                with self.subTest(name=name, decoder=decoder), patch.object(sys, 'platform', 'android'), patch.object(split_decoder, '_PROBE_DECODER', decoder), \
                        patch.object(split_decoder, 'oodle_ask', side_effect=lambda code, n: (unpacked(code), False)) as ask:
                    out = []
                    shader_unreal.ue_inline_shaders(data + (shader_table([(real, pixel(1))]) if decoder else b''), name, out, shader_unreal.ue_member_kind(name))
                    self.assertEqual([shader_program.skey(*r[2:]) for r in out], ['39bded2c92589b48'] * decoder)
                    self.assertEqual([c.args[0] for c in ask.call_args_list], [real] * decoder)

    def test_oodle_stream_headers(self):
        block = lambda n, kind=6, first=0x8c: bytes((first, kind)) + (n - 1).to_bytes(3, 'big') + bytes(3 * (kind >> 7)) + bytes(n)
        fill = b'\x8c\x06\x07\xff\xff\0'
        for raw, *good in ((900, block(700), block(700, 0x8a), block(900, 12), fill, b'\xcc\x06' + bytes(900)),
                           (0x40001, block(700) + b'\x4c\x06\0', fill + block(1, first=0x0c)), (0x80000, fill * 2, block(700) + block(0x3fff0, first=0x0c))):
            for b in good:
                with self.subTest(raw=raw, size=len(b), head=b[:5].hex()):
                    self.assertTrue(uepak.oodle_stream(b, raw))
                    for bad in (b[:-1], b + b'\0', b'\0' + b, b'\x0c' + b[1:], b[:1] + b'\x0b' + b[2:]): self.assertFalse(uepak.oodle_stream(bad, raw))
        self.assertFalse(uepak.oodle_stream(block(901), 900))

    def test_short_marked_stream_is_not_discarded(self):
        self.mark_decoder()
        tiny = (b'\x8c\x06' + bytes(254), bytes(259))
        raw = pixel(1)
        cache = b'cache' + shader_table([tiny]) + shader_table([(raw, raw)])
        pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', cache)])
        with patch.object(split_decoder, 'oodle_ask', return_value=(None, False)):
            with self.assertRaisesRegex(SystemExit, 'no whole stream of a known compression'):
                self.publish()
            self.assertFalse(self.marker.exists())

    def test_shader_decoder_error_keeps_location_on_first_line(self):
        self.mark_decoder()
        raw = pixel(1)
        cache = shader_table([(packed(raw), raw)])
        pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', cache)])
        err = split_decoder.DecoderServiceError('[RED] decoder stopped\ntrace')
        with patch.object(split_decoder, 'oodle_supposed', side_effect=err):
            with self.assertRaisesRegex(split_decoder.DecoderServiceError, r'decoder stopped.*GlobalShaderCache-X.bin.*0x[0-9a-f]+\)\ntrace'):
                self.publish()
            self.assertFalse(self.marker.exists())

    def test_small_row_in_proven_table_is_still_an_error(self):
        self.mark_decoder()
        raw = pixel(1)
        tiny = (bytes(range(256)), bytes(259))
        for rows in ([tiny, (raw, raw)], [(raw, raw), tiny]):
            pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', shader_table(rows))])
            with patch.object(split_decoder, 'oodle_ask', return_value=(None, False)):
                with self.assertRaisesRegex(SystemExit, 'unreadable'):
                    self.publish()
                self.assertFalse(self.marker.exists())

    def test_inline_table_lookalikes_do_not_hide_shaders(self):
        self.mark_decoder()
        a, b = pixel(1), pixel(2)
        cache_code = packed(a, 0x86)
        table = shader_table([(cache_code, a)])
        metadata_row = shader_table([(b'field', bytes(1024))])
        cache = metadata_row + shader_table([(table, table)])   # a byte array around the real table
        pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', cache)])
        metadata = b'export' + struct.pack('<I', 2) + bytes(40) + struct.pack('<II', 2, 0xffff) + b'\x8c\x06'
        package = zen('levelsequence', metadata + shader_table([(packed(b), b)]))
        container(self.rom, 'Game.utoc', [(chunk_id(7, 1), package)], names=['Content/Sequence.uasset'])
        def decode(code, n): return unpacked(code), False
        with patch.object(split_decoder, 'oodle_ask', side_effect=decode) as ask:
            rows = self.publish()
        self.assertEqual({r[3]: r[4].split('#')[-1] for r in rows},
                         {'39bded2c92589b48': f'UE{cache.index(cache_code):x}', 'e90e3cb8c17e5da5': f'UE{package.index(packed(b)):x}'})
        self.assertEqual(ask.call_count, 2)

    def test_global_table_decodes_each_proven_row(self):
        self.mark_decoder()
        a, b = pixel(1), pixel(2)
        first, second = packed(a), packed(b, 0x86)
        table = shader_table([(first, a), (second, b)])
        cache = 'Engine/GlobalShaderCache-X.bin'
        pak_file(self.rom / 'Game.pak', [(cache, b'cache' + table)])
        with patch.object(split_decoder, 'oodle_ask', side_effect=[(a, False), (b, False)]) as ask:
            self.assertEqual({r[3] for r in self.publish()}, {'39bded2c92589b48', 'e90e3cb8c17e5da5'})
            self.assertEqual([call.args for call in ask.call_args_list], [(first, len(a)), (second, len(b))])
        pak_file(self.rom / 'Game.pak', [(cache, b'cache' + table[:-1])])
        with patch.object(split_decoder, 'oodle_ask', return_value=(a, False)):
            with self.assertRaisesRegex(SystemExit, 'incomplete shader table.*1 of 2'): self.publish()
        self.assertIn('count\t2\n', self.marker.read_text())   # the earlier search stands

    def test_only_try_anyway_publishes_with_a_refused_declared_shader(self):
        self.mark_decoder()
        raw = pixel(2)
        table = shader_table([(packed(raw), raw)])
        for name in ('Engine/GlobalShaderCache-X.bin', 'Plugin/Shaders/Library.bin'):
            with self.subTest(name=name):
                pak_file(self.rom / 'Game.pak', [('Content/M.uexp', inline(pixel(1))), (name, table)])
                self.marker.unlink(missing_ok=True)
                with patch.object(split_decoder, 'oodle_ask', return_value=(None, False)):
                    with self.assertRaisesRegex(SystemExit, 'unreadable.*' + name): self.publish()
                    self.assertFalse(self.marker.exists())
                    with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'):
                        self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
                    self.assertIn('unreadable\t1\n', self.marker.read_text())

    def test_refused_export_candidate_leaves_its_payload_searchable(self):
        self.mark_decoder()
        raw = pixel(1)
        real = packed(raw)
        candidate = shader_table([(real, raw)]); candidate = b'\x8c\x06' + (len(candidate) - 1).to_bytes(3, 'big') + candidate
        other = b'other field'
        table = shader_table([(candidate, bytes(2048)), (other, bytes(1024))])
        package = zen('geometrycollection', table)
        container(self.rom, 'Game.utoc', [(chunk_id(7, 1), package)], names=['Content/Geometry.uasset'])
        for reply in (None, bytes(2048)):
            with self.subTest(refused=reply is None), patch.object(
                    split_decoder, 'oodle_ask', side_effect=[(reply, False), (raw, False)]) as ask:
                rows = self.publish()
                self.assertEqual([(r[3], r[4].split('#')[-1]) for r in rows],
                                 [('39bded2c92589b48', f'UE{package.index(real):x}')])
                self.assertEqual([c.args for c in ask.call_args_list], [(candidate, 2048), (real, len(raw))])

    def test_export_with_one_unfamiliar_compressed_row(self):
        self.mark_decoder()
        raw = pixel(2)
        stored = packed(raw, 0x86)
        pak_file(self.rom / 'Game.pak', [('Content/M.uexp', shader_table([(stored, raw)]))])
        with patch.object(split_decoder, 'oodle_ask', return_value=(raw, False)) as ask:
            self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
            ask.assert_called_once_with(stored, len(raw))

    def test_later_export_row_proves_a_damaged_table(self):
        self.mark_decoder()
        raw = pixel(2)
        bad, good = packed(pixel(1)), packed(raw)
        table = shader_table([(bad, bytes(2048)), (good, raw)])
        pak_file(self.rom / 'Game.pak', [('Content/M.uexp', table), ('Content/N.uexp', inline(pixel(1)))])
        with patch.object(split_decoder, 'oodle_ask', side_effect=[(None, False), (raw, False)]) as ask:
            with self.assertRaisesRegex(SystemExit, f'Content/M.uexp: .*{table.index(bad):#x}'): self.publish()
            self.assertEqual([c.args for c in ask.call_args_list], [(bad, 2048), (good, len(raw))])
        self.assertFalse(self.marker.exists())

    def test_implausible_export_sizes_never_reach_decoder(self):
        self.mark_decoder()
        sizes = [(1682, 133496832), (2691, 335360), (1683, 731136), (1678, 121044992),
                 (3206, 235601920), (1678, 39845888)]
        counts = struct.pack('<I', 1) + hashes(1) + struct.pack('<I', 1)
        tables = bytearray()
        for n, raw in sizes:
            stored = b'\x8c\x06' + bytes(n - 2)
            tables += counts + inline(stored) + struct.pack('<IB', raw, 3)
        cache = counts + inline(b'x') + struct.pack('<IB', 13631488, 3) + inline(pixel(2))
        pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', cache), ('Content/M.uexp', tables)])
        with patch.object(split_decoder, 'oodle_ask', return_value=(None, False)) as ask:
            self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])
            ask.assert_not_called()   # not even the three a stream of fills could reach

    def test_small_integers_are_no_shader_tables(self):
        # Mesh and map data repeat small counts, which passed for tables by the million (EVERSPACE: 35 minutes for a third of the game on the phone).
        row = struct.pack('<IIIIII', 1, 7, 0, 3, 0, 5) + struct.pack('<II', 1, 4) + b'xxxx' + struct.pack('<IB', 4096, 3)
        noise = b''.join(struct.pack('<5I', 1, 2, i % 9, 0, 1) for i in range(4000)) + row * 500
        table = shader_table([(pixel(3), pixel(3)), (packed(pixel(1)), pixel(1))])
        seen = []
        for shift in range(4):
            data = bytes(shift) + noise + table + noise
            rows = uepak.shader_map_entries(data, lambda r: seen.append(r) or any(raw == len(pixel(1)) for _, _, raw, _ in r))
            self.assertEqual([data[at:at + n] for at, n, _, _ in rows], [pixel(3), packed(pixel(1))])
        self.assertEqual(len(seen), 4)

    def test_established_export_with_refused_row_blocks_publication(self):
        self.mark_decoder()
        raw = pixel(1)
        bad = b'\x8c\x06\0\0\x1d' + b'x' * 30
        table = shader_table([(packed(raw), raw), (bad, bytes(1682))])
        pak_file(self.rom / 'Game.pak', [('Content/M.uexp', table)])
        with patch.object(split_decoder, 'oodle_ask', side_effect=[(raw, False), (None, False)]) as ask:
            with self.assertRaisesRegex(SystemExit, 'Content/M.uexp: decoder refused shader'): self.publish()
            self.assertEqual([c.args for c in ask.call_args_list], [(packed(raw), len(raw)), (bad, 1682)])
        self.assertFalse(self.marker.exists())

    def test_mixed_shared_and_inline_sources(self):
        pak_file(self.rom / 'Game.pak', [('Shaders/X.ushaderbytecode', archive(pixel(1))),
                                         ('Content/M.uexp', inline(pixel(2)))])
        self.assertEqual({r[3] for r in self.publish()}, {'39bded2c92589b48', 'e90e3cb8c17e5da5'})

    def test_shared_global_and_export_tocs(self):
        self.global_and_inline()
        shared(self.rom, 'Shared.utoc', LIB, pixel(3))
        self.assertEqual({r[3] for r in self.publish()}, {'39bded2c92589b48', 'e90e3cb8c17e5da5', '4fe2c422709c7437'})
        container(self.rom, 'Game.utoc', [(chunk_id(7, 1), inline(pixel(2)))], encrypted=True)
        with self.assertRaisesRegex(SystemExit, 'Game.utoc.*encrypted'): self.publish()

    def test_plugin_and_opaque_shader_tables(self):
        self.mark_decoder()
        raw = pixel(2)
        for member in ('Plugin/Shaders/PixelLibrary.bin', 'Plugin/Objects/Unknown.bin'):
            with self.subTest(member=member):
                pak_file(self.rom / 'Game.pak', [('Content/M.uexp', inline(pixel(1))),
                                                 (member, shader_table([(packed(raw), raw)]))])
                with patch.object(split_decoder, 'oodle_ask', return_value=(raw, False)) as ask:
                    self.assertEqual({r[3] for r in self.publish()}, {'39bded2c92589b48', 'e90e3cb8c17e5da5'})
                    ask.assert_called_once_with(packed(raw), len(raw))
                self.decode.assert_not_called()

    def test_compressed_config_does_not_start_helper(self):
        from types import SimpleNamespace
        config = 'Config/Settings.json'
        pak_file(self.rom / 'Game.pak', [('Content/M.uexp', inline(pixel(1))), (config, b'{"enabled": true}')],
                 compressed=[config])
        bridge = Mock(side_effect=AssertionError('unexpected decoder service start'))
        with patch.object(split_decoder, 'oodle', self.strict_decode), patch.dict(sys.modules, _dm_pack=SimpleNamespace(start_oodle=bridge)), \
                patch.dict(os.environ, DM_OODLE_SOCKET='review', NX_OODLE_BUILD='v0'):
            self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        bridge.assert_not_called()

    def test_removed_last_supplier(self):
        toc = shared(self.rom, 'Shared.utoc', LIB, pixel(1))
        self.predecode(self.rom, self.root / 'ue_shaders')
        toc.unlink()
        toc.with_suffix('.ucas').unlink()
        pak_file(self.rom / 'Game.pak', [('Content/M.uexp', inline(pixel(2)))])
        self.assertEqual([r[3] for r in self.publish()], ['e90e3cb8c17e5da5'])

    def test_same_size_shared_partition_invalidates_resume(self):
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace('graphics\tunknown', 'graphics\tnvn'))
        path = shared(self.rom, 'Game.utoc', LIB, pixel(1)).with_suffix('.ucas')
        self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        st = path.stat()
        path.write_bytes(path.read_bytes().replace(pixel(1), pixel(2)))
        os.utime(path, ns=(st.st_atime_ns, st.st_mtime_ns))
        warm = self.publish()
        self.assertEqual([r[3] for r in warm], ['e90e3cb8c17e5da5'])
        shutil.rmtree(self.root / 'resume')
        self.assertEqual(self.publish(), warm)

    def test_short_compressed_pak_blocks_publication(self):
        path, name = self.rom / 'Game.pak', 'Content/N.uexp'
        pak_file(path, [('Content/M.uexp', inline(pixel(1))), (name, bytes(2048))], compressed=[name])
        data = bytearray(path.read_bytes())
        pak = uepak.Pak(str(path))
        pak.f.close()
        off = data.index(pak.enc) + pak.files[name]
        data[off] |= 1   # one 2048-byte block
        struct.pack_into('<I', data, off + 8, 4096)
        path.write_bytes(data)
        with self.assertRaisesRegex(SystemExit, 'unreadable.*Content/N.uexp'): self.publish()
        self.assertFalse(self.marker.exists())

    def test_mixed_zen_package_skips_only_non_shader_export_blocks(self):
        # Export-map order is material, texture. Their serialization order is reversed.
        header = bytearray(256)
        struct.pack_into('<II', header, 0, 0, len(header))
        struct.pack_into('<5I', header, 24, 48, 48, 48, 192, 224)
        raw = inline(pixel(1))
        texture = bytes(768)
        def script_id(name):
            return 1 << 62 | uepak.city64(('/script/engine/' + name).encode('utf-16-le')) & ((1 << 62) - 1)
        for at, data, cls in ((48, raw, 'materialinstanceconstant'), (120, texture, 'texture2d')):
            struct.pack_into('<Q', header, at + 8, len(data))
            struct.pack_into('<Q', header, at + 32, script_id(cls))
        struct.pack_into('<8I', header, 192, 1, 0, 0, 0, 1, 1, 0, 1)
        path = container(self.rom, 'Game.utoc', [(chunk_id(7, 1), header + texture + raw)], compressed=True, block_size=256)
        # The generic scanner must still find the shader at its original package offset.
        pak_file(self.rom / 'Game.pak', [('Engine/GlobalShaderCache-X.bin', inline(pixel(2)))])
        physical = uepak.Toc.stored_block
        with patch.object(uepak.Toc, 'stored_block', autospec=True, side_effect=physical) as fetch:
            rows = self.publish()
        self.assertTrue(any(r[4].endswith('#UE404') for r in rows))
        self.assertEqual([c.args[1] for c in fetch.call_args_list if c.args[0].path == str(path)],
                         [0, *range(4, 4 + (len(raw) + 255) // 256)])

    @unittest.skipUnless(sys.platform == 'darwin', 'synthetic CommonCrypto encryption')
    def test_picked_nup_global_and_encrypted_zen_exports(self):
        import hashlib
        import shutil
        from test_nup import module, write_nup
        key = bytes(range(64, 96))
        main = bytearray(module(b'OodleLZ_Decompress\0'))
        off, _, size = struct.unpack_from('<III', main, 0x20)
        main[off:off + 32] = key
        main[0xc0:0xe0] = hashlib.sha256(main[off:off + size]).digest()
        self.main.write_bytes(main)
        profile = self.profile / 'game.tsv'
        profile.write_text(profile.read_text().replace('00' * 16, main[0x40:0x50].hex()))
        def table(i):
            raw = pixel(i)
            return shader_table([(packed(raw), raw)])
        def package(cls, payload):
            # UE5.1 FZenPackageSummary and one 72-byte FExportMapEntry with a script class.
            head = bytearray(128)
            struct.pack_into('<II', head, 0, 0, len(head))
            struct.pack_into('<5I', head, 24, 48, 48, 48, 120, 128)
            class_id = uepak.city64(('/script/engine/' + cls).encode('utf-16-le')) & ((1 << 62) - 1)
            struct.pack_into('<QQ', head, 48, 0, len(payload))
            struct.pack_into('<Q', head, 80, (1 << 62) | class_id)
            return head + payload
        paks = self.rom / 'Game/Content/Paks'
        paks.mkdir(parents=True)
        cache = 'Engine/GlobalShaderCache-GLSL_SWITCH.bin'
        audio = 'Game/Content/Music.awb'
        pak_file(paks / 'pakchunk0-Switch.pak', [(cache, table(1)), (audio, bytes(2000))], key=key, compressed=[audio])
        shader_names = ('Game/Content/M_Base.uasset', 'Game/Content/MI_Permutation.uasset')
        for j in range(18):
            if j: pak_file(paks / f'pakchunk{j}-Switch.pak', [], mount=b'/', key=key)
            chunks = [(chunk_id(100 + j, 1), package('animsequence', bytes(1200)))]
            names = ['Game/Content/Animation/Walk.uasset']
            if j < 2:
                chunks += [(chunk_id(200 + j, 1), package(('material', 'materialinstanceconstant')[j], table(j + 2)))]
                names += [shader_names[j]]
            container(paks, f'pakchunk{j}-Switch.utoc', chunks, compressed=True, block_size=256, key=key, names=names)
        dump = self.root / 'dump/base'
        shutil.copytree(self.rom, dump / 'romfs')
        shutil.copytree(self.main.parent, dump / 'exefs')
        nup = write_nup(dump.parent, self.root / 'picked.nup', '--raw')
        stand = self.root / 'picker.nup'
        self.argv[1:3] = [f'{stand}:base/romfs', f'{stand}:base/exefs/main']
        with nup.open('rb') as fd, patch.dict(os.environ, DM_NUP_FD=f'{fd.fileno()}:{stand}'), \
                patch.object(split_decoder, 'oodle_ask', side_effect=lambda b, n: (unpacked(b), False)) as inner:
            rows = self.publish()
        self.assertEqual({r[3] for r in rows}, {'39bded2c92589b48', 'e90e3cb8c17e5da5', '4fe2c422709c7437'})
        self.assertTrue(all(any(name in r[4] for r in rows) for name in (cache, *shader_names)))
        self.assertEqual(inner.call_count, 3)
        self.assertEqual(self.decode.call_count, 110)   # no complete command tables: 18 six-block animations + two materials

    def test_streamed_nup_unpacks_a_container_in_hash_order_once(self):
        # Shader groups and packages lie in the .ucas in another order than the library and the container list them, inside one outer zstd frame.
        import nup
        from test_nup import have_zstd, write_nup
        if not have_zstd(): self.skipTest('no zstd')
        n, m = 40, 6
        groups = [(chunk_id(100 + i * 7 % n, uepak.IO_SHADER_CODE), pixel(i), pixel(i)) for i in range(n)]
        packages = [(chunk_id(200 + i, uepak.IO_EXPORT_BUNDLE), inline(pixel(n + i))) for i in range(m)]
        path = container(self.rom, 'Game.utoc', [(LIB, library(groups)), *[(g, raw) for g, raw, _ in sorted(groups)], *packages], block_size=1 << 16)
        toc, data = bytearray(path.read_bytes()), path.with_suffix('.ucas').read_bytes()
        t = uepak.Toc(str(path)); at = 144 + 22 * len(t.ids); moved = bytearray()   # the blocks' places in the file, reversed
        for k in reversed(range(len(t.blocks))):
            off, size = t.blocks[k][:2]
            toc[at + 12 * k:at + 12 * k + 5] = len(moved).to_bytes(5, 'little'); moved += data[off:off + size]
        path.write_bytes(toc); path.with_suffix('.ucas').write_bytes(moved)
        plain = self.publish()
        self.assertEqual(len(plain), n + m)
        dump = self.root / 'dump/base'
        shutil.copytree(self.rom, dump / 'romfs'); shutil.copytree(self.main.parent, dump / 'exefs')
        file = write_nup(dump.parent, self.root / 'Game.nup')
        self.argv[1:3] = [f'{file}:base/romfs', f'{file}:base/exefs/main']
        z, pack = nup.zstd(), nup.open_nup(file)
        start = pack.record(pack.node('base/romfs/Game.ucas'))[1]
        for free, limit in ((1 << 40, 4), (0, 3 + m)):   # unpacked once by each of the two readers; without room, one pass for the groups and one for each job
            shutil.rmtree(self.root / 'resume', ignore_errors=True); shutil.rmtree(self.pkg, ignore_errors=True)
            with self.subTest(free=free), patch.object(nup, 'SMALL', 1), patch.object(uepak.shutil, 'disk_usage') as usage, \
                    patch.object(z, 'ZstdFile', wraps=z.ZstdFile) as streams:
                usage.return_value.free = free
                rows = self.publish()
                self.assertEqual(rows, plain)
                began = sum(c.args[0].start == start for c in streams.call_args_list)
                self.assertLessEqual(began, limit)


if __name__ == '__main__': unittest.main()
