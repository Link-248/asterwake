"""Unreal shader libraries, export tables and shared groups in PAK and IoStore files."""
import contextlib
import io
import os
import shutil
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import Mock, patch

from split_packages import (PackageCase, archive, hashes, inline, packed, pak_file, pixel, sage,
                            shader_table, shared, unpacked, zen)
from test_uepak_iostore import LIB, GROUP, OTHER, chunk_id, container, library
import split_android, romfs, scan_cache, scan_jobs
import shader_program, shader_shared, shader_split, shader_unreal
import split_config, split_decoder, uepak


class Libraries(PackageCase):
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
        from split_samples import bnsh, vs, ps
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
        from split_samples import bnsh, vs, ps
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
        from prepare.tests.split_samples import block
        raw = pixel(1)
        stored = block(raw)
        self.assertEqual((len(stored), len(raw)), (52, 2450))
        container(self.rom, 'Game.utoc', [(LIB, library([(GROUP, raw, stored)])), (GROUP, stored)])
        self.assertEqual([r[3] for r in self.publish()], ['39bded2c92589b48'])
        self.decode.assert_not_called()


class ExportTables(PackageCase):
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
        # Repeated small counts in mesh data must not trigger table probes.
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


if __name__ == '__main__':
    unittest.main()
