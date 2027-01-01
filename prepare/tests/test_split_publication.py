"""Preparing mounted sources, publishing completed surveys and reusing verified entries."""
import time
import contextlib
import io
import os
import shutil
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

from split_packages import PackageCase, archive, inline, packed, pak_file, pixel, shader_table, shared, unpacked
from test_nup import npdm
from test_uepak_iostore import LIB, GROUP, OTHER, chunk_id, container, library
import prepare_shaders as prep
import split_android, archive_fields, scan_cache, scan_files
import shader_exefs, shader_program, shader_shared, shader_split, shader_unreal
import split_config, split_decoder, unmarked, uepak


class Publication(PackageCase):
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

    def test_byte_progress_has_a_fixed_total_and_moves_between_blocks(self):
        pak = self.rom / 'Game.pak'
        global_shader = inline(pixel(1))
        pak_file(pak, [('Engine/GlobalShaderCache-GLSL_SWITCH.bin', global_shader)])
        chunk = inline(pixel(2)).ljust(6 * 4096, b'\0')
        container(self.rom, 'pakchunk1-Switch.utoc', [(chunk_id(1, uepak.IO_EXPORT_BUNDLE), chunk)], compressed=True, block_size=4096)
        container(self.rom, 'pakchunk2-Switch.utoc', [(chunk_id(2, uepak.IO_EXPORT_BUNDLE), chunk)], compressed=True, block_size=4096)
        now, emitted = 0.0, []

        def decode(data, _):
            nonlocal now
            now += 0.25
            return zlib.decompress(data)

        class Output(io.StringIO):
            def write(self, text):
                if text.startswith('progress ') and ' archives ' in text:
                    emitted.append((now, text.split(maxsplit=6)))
                return super().write(text)

        with patch.object(sys, 'argv', self.argv), patch.object(time, 'monotonic', side_effect=lambda: now), \
             patch.object(split_decoder, 'oodle', side_effect=decode), contextlib.redirect_stdout(Output()):
            split_android.main()
        total = len(global_shader) + 2 * len(chunk)
        values = [int(line[1]) for _, line in emitted]
        self.assertEqual({int(line[2]) for _, line in emitted}, {total})
        self.assertEqual(values, sorted(values))
        self.assertEqual(values[-1], total)
        self.assertTrue(all(b - a >= 0.5 for (a, _), (b, _) in zip(emitted, emitted[1:])))
        first = [int(line[1]) for _, line in emitted if line[-1] == 'pakchunk1-Switch.utoc']
        self.assertTrue(all(line[4:6] == ['2', '3'] for _, line in emitted if line[-1] == 'pakchunk1-Switch.utoc'))
        self.assertGreaterEqual(sum(len(global_shader) < n < len(global_shader) + len(chunk) for n in first), 2)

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
        with patch.dict(os.environ, env), self.assertRaisesRegex(ValueError, why):
            self.publish()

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
        import split_samples as g
        a, b = g.nvn1('vs', 1), g.nvn1('ps', 2)
        (self.rom / 'a').write_bytes(g.record([a]))
        (self.rom / 'b').write_bytes(g.deflate(g.record([b])))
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

    @patch.object(split_config, 'GENERIC', True)
    def test_resume_inside_loose_batch_after_archive_scan(self):
        import prepare_split
        import split_samples as g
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

    def test_full_storage_is_no_unreadable_shader(self):
        pak_file(self.rom / 'Game.pak', [('Shaders/X.ushaderbytecode', archive(pixel(1)))])
        with patch.dict(os.environ, DM_SPLIT_INCOMPLETE='1'), patch.object(uepak.Pak, 'copy_to', side_effect=OSError(28, 'No space left on device')):
            with self.assertRaisesRegex(OSError, 'No space left'): self.publish()
        self.assertFalse(self.marker.exists())


class MountedSources(PackageCase):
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


class StrictEntries(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.pkg = self.root / 'pkg'
        self.pkg.mkdir()
        self.game = type(split_config.GAME)(split_config.GAME.dir)
        self.game.dir = self.root / 'tables'
        self.game.dir.mkdir()
        self.game.rows = [('shader_versions', ['v0'])]
        self.enterContext(patch.object(split_config, 'GAME', self.game))
        self.enterContext(patch.object(split_config, 'KEY_SKIP', (0x770, 4)))
        self.marker = self.pkg / '.split-source'
        self.marker.write_text('a'*64)
        self.index = self.root / 'shader-index' / self.game.id
        self.keys = []
        rows = []
        for stage in ('vs', 'ps', 'cs'):
            ctl = bytearray(0x880)
            struct.pack_into('<I', ctl, 0x20, len(ctl))
            code = stage.encode() + b'XYZ123'
            key = shader_program.skey(bytes(ctl), code)
            name = stage + '.bin'
            (self.pkg / name).write_bytes(shader_program.package_record(ctl, code))
            rows.append(f'{name}\t0\t{stage}\t{key}\tsrc\n')
            self.keys.append(key)
        self.game.table('shader_map.tsv').write_text(''.join(rows))
        self.game.table('shader_pairs.tsv').write_text(' '.join(self.keys[:2]) + '\n')
        self.hashes = dict(zip(self.keys, ('1'*16, '2'*16, '3'*16)))
        self.out = self.root / 'out'
        self.out.mkdir()
        (self.out / 'dmsh_vk.lib').write_bytes(b'complete library')
        self.roots = str(self.root / 'older')
        self.enterContext(patch.dict(os.environ, dict(DM_GAMES_FIRST='1', DM_SPLIT_SELECTED='0',
              DM_SPLIT_TARGETED='0', DMSH_VK_REQUIRE_ALL='1', DMSH_VK_RESULTS=str(self.root/'job'),
              DMSH_VK_DELTA_FROM=self.roots), clear=True))

    def test_interrupted_version_retains_only_equivalent_split_scope(self):
        def scope():
            with patch.object(sys, 'argv', ['wrapper', '--target', 'vulkan', str(self.pkg), str(self.out)]):
                return prep.split_resume('cache', self.marker, self.marker.read_text())[1]
        before = scope()
        self.assertTrue(before)
        with patch.object(prep.versions, 'CODE', '000000000000'):
            self.assertEqual(scope(), before)
        self.marker.write_text('b'*64)
        self.assertNotEqual(scope(), before)
        self.marker.write_text('a'*64)
        with patch.object(prep.versions, 'SHADERS', '000000000000'):
            self.assertNotEqual(scope(), before)
        with patch.dict(os.environ, XLATE_DEBUG='0'):
            self.assertNotEqual(scope(), before)
        self.game.table('shader_pairs.tsv').write_text('')
        self.assertNotEqual(scope(), before)

    def build(self, version, effect=None):
        index = self.index / f'{self.game.id}-{version}-{"d"*64}.tsv'
        os.environ['DMSH_VK_PREPARE_INDEX'] = str(index)
        argv = ['tool', str(self.root/'cache'), '--target', 'vulkan', str(self.pkg), str(self.out)]
        self.game.rows[0] = ('shader_versions', ['v'+str(version)])
        def run(*args, init_globals=None, **kwargs):
            self.allowed = (init_globals or {}).get('PREPARE_HASHES') or {}
            self.paths = os.environ['DMSH_VK_DELTA_FROM']
            if effect:
                effect()
            return dict(out=self.out, RAW=False, _hashes=self.hashes.copy(), FAILED=getattr(self, 'failed', set()),
                        keys=self.keys, REUSED=set(self.allowed))
        with patch.object(sys, 'argv', argv), patch.object(prep.runpy, 'run_path', run):
            prep.main()
        self.assertEqual(os.environ['DMSH_VK_DELTA_FROM'], self.roots)
        return index

    def test_real_records_and_title_update(self):
        old = self.build(1)
        self.assertEqual((self.allowed, self.paths), ({}, os.devnull))
        self.assertTrue(old.is_file(), 'missing per-entry receipts for a completed split')
        self.marker.write_text('b'*64)
        with patch.object(prep.versions, 'CODE', '000000000000'):
            self.build(2)
        self.assertEqual((self.allowed, self.paths), (self.hashes, self.roots))

    def test_control_change_invalidates_pixel_and_vertex_only(self):
        self.build(1)
        path = self.pkg / 'ps.bin'
        record = bytearray(path.read_bytes())
        record[0x38+8+0x770] ^= 1
        path.write_bytes(record)
        self.assertEqual(shader_program.skey(record[0x38+8:], record[0x38:0x38+8]), self.keys[1])
        self.marker.write_text('b'*64)
        self.build(2)
        self.assertEqual(self.allowed, {self.keys[2]: '3'*16})

    def test_new_compiler_forces_clean_build(self):
        self.build(1)
        with patch.object(prep.versions, 'SHADERS', '000000000000'):
            self.build(2)
        self.assertEqual((self.allowed, self.paths), ({}, os.devnull))

    def test_untrusted_jobs_do_not_use_or_publish_receipts(self):
        self.build(1)
        for key, value in [('DMSH_VK_LOOSE','1'), ('DMSH_VK_RAW','1'), ('DMSH_VK_REQUIRE_ALL','0'),
                           ('DM_SPLIT_TARGETED','1'), ('DM_SPLIT_SELECTED','1'), ('DM_GAMES_FIRST','')]:
            with self.subTest(key=key), patch.dict(os.environ, {key:value}):
                self.assertFalse(self.build(2).exists())
                self.assertEqual((self.allowed, self.paths), ({}, os.devnull))

    def test_marker_change_and_cut_build_cannot_prime(self):
        with self.assertRaisesRegex(SystemExit, 'package changed'):
            self.build(1, lambda: self.marker.write_text('b'*64))
        self.assertFalse(self.index.exists())
        with self.assertRaisesRegex(SystemExit, 'incomplete'):
            self.build(1, lambda: self.hashes.pop(self.keys[0]))
        self.assertFalse(self.index.exists())
        self.assertFalse((self.out / '.split-source').is_file())

    def test_a_recorded_failure_leaves_receipts_of_the_rest(self):
        self.failed = {self.keys[1]}   # the pixel shader did not build, and the build said so: its vertex shader was padded without it, so only the compute shader is evidence
        index = self.build(1, lambda: self.hashes.pop(self.keys[1]))
        self.assertEqual(index.read_text().split('\t')[0], self.keys[2])
        self.assertEqual(len(index.read_text().splitlines()), 1)
        self.assertTrue((self.out / '.split-source').is_file())

    def test_reused_hash_is_verified_before_new_receipt(self):
        prior = self.build(1).read_bytes()
        with self.assertRaisesRegex(SystemExit, 'inconsistent'):
            self.build(2, lambda: self.hashes.update({self.keys[2]: '0'*16}))
        self.assertEqual([p.read_bytes() for p in self.index.glob('*.tsv')], [prior])

    def test_unavailable_cache_does_not_break_preparation(self):
        with patch.object(prep, 'save_index', side_effect=OSError('no space')):
            self.assertFalse(self.build(1).exists())
        self.assertTrue((self.out / '.split-source').is_file())


if __name__ == '__main__':
    unittest.main()
