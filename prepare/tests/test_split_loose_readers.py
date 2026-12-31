"""Five faults of the shader split that reading it found (docs/reference/shaders.md "Shaders in a loose file that only an archive's reader was reached for" and the
entries after it): a loose file scan_blob reads was left out by the test in front of it, two readers never ended on a length of 0, a pak file's label had '\\' on
Windows, adrp_targets found no page before the adrp, and bahs_shaders stopped one entry short of the code region. Synthetic bytes only."""
import contextlib
import io
import struct
import tempfile
import threading
import unittest
import zlib
from pathlib import Path
from unittest import mock

from prepare.tests.test_split_gzip import fz
import bundle_members, kt_archive, scan_files, shader_blob, shader_exefs, shader_key, shader_nintendo, shader_objects, shader_retro, shader_unreal, split_config
from prepare.tests.test_split_viper import nvn2_stage


def scan(data, name):
    """scan_file's result for a loose RomFS file of these bytes"""
    with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()):
        path = Path(t) / 'source'; path.write_bytes(data)
        return scan_files.scan_file((str(path), name))


def ends(fn, *args, seconds=20):
    """fn(*args)'s SystemExit message, its result, or 'still running' after the time a reader that does not end is given"""
    got = {}
    def run():
        try: got['v'] = fn(*args)
        except SystemExit as e: got['v'] = str(e)
    t = threading.Thread(target=run, daemon=True); t.start(); t.join(seconds)
    return got.get('v', 'still running')


class LooseFiles(unittest.TestCase):
    def test_sead_primitive_drawer(self):   # four offsets, two NVN2 control sections, two code areas: no reader's magic
        (vc, vk), (pc, pk) = nvn2_stage(0x0461), nvn2_stage(0x1462)
        offs = [0x10, 0x10 + len(vc), 0x10 + len(vc) + len(pc), 0x10 + len(vc) + len(pc) + len(vk)]
        _, keys, _, extra = scan(struct.pack('<4I', *offs) + vc + pc + vk + pk, 'Lib/sead/primitive_renderer/primitive_drawer_nvn2_shader.bin')
        self.assertEqual(sorted(v[1] for v in keys.values()), ['ps', 'vs']); self.assertEqual(extra, {})

    def test_monogame_effect_of_a_switch_2_game(self):   # its code areas have no NVN header
        ctl, code = nvn2_stage(0x1462)
        shader = struct.pack('<I', len(ctl)) + ctl + struct.pack('<I', len(code)) + code
        effect = shader_objects.MGFX + bytes([8, 0]) + bytes(4) + bytes([0, 1, 0]) + struct.pack('<I', len(shader)) + shader + bytes(3) + bytes(2)
        self.assertEqual([(st, c, k) for _, st, c, k in shader_objects.mgfx_shaders(effect, 'main')], [('ps', ctl, code)])

    def test_platinum_shader_object(self):   # 'VSO\0', the lengths and offsets, the control section, the code area
        ctl, code = fz.VS
        _, keys, _, _ = scan(b'VSO\0' + bytes(4) + struct.pack('<4I', len(ctl), 0x18, len(code), 0x18 + len(ctl)) + ctl + code, 'shader/a.vso')
        self.assertEqual([v[1] for v in keys.values()], ['vs'])

    def test_no_control_section_is_not_searched(self):
        self.assertFalse(shader_blob.may_hold_shaders(b'RIFF' + bytes(0x1000)))
        self.assertEqual(scan(b'RIFF' + bytes(0x1000), 'sound/a.wav')[1:], ({}, set(), {}))

    def test_packed_containers_and_reader_magics_pass(self):   # their members' control sections are not in the file's own bytes
        for d in (b'SARC' + bytes(0x20) + b'Yaz0', b'NARC' + bytes(8), bundle_members.PACX4 + bytes(8), bundle_members.SUMO_MUX + bytes(8), b'XNB' + bytes(8) + shader_objects.MGFX):
            self.assertTrue(shader_blob.may_hold_shaders(d), d[:8])


class ZeroLengths(unittest.TestCase):
    def test_idrk_entry_of_no_length(self):
        d = kt_archive.IDRK + struct.pack('<QQQ', 0, 0, 0) + bytes(0x40)
        self.assertIn('IDRK entry at 0x0', ends(lambda: list(kt_archive.idrk_entries(d))))

    def test_idrk_stored_data_longer_than_the_entry(self):
        d = kt_archive.IDRK + struct.pack('<QQQ', 0x40, 0x20, 0) + bytes(0x40)
        self.assertIn('IDRK entry at 0x0', ends(lambda: list(kt_archive.idrk_entries(d))))

    def test_idrk_entries_read_as_before(self):
        e = kt_archive.IDRK + struct.pack('<QQQ', 0x38, 8, 8) + bytes(0xc) + struct.pack('<I', 0) + b'_S2Gdata'
        self.assertEqual(list(kt_archive.idrk_entries(e + e)), [(0x30, 0x38, 0, 8), (0x68, 0x70, 0, 8)])

    def test_snvn_control_section_of_no_length(self):
        ctl = bytearray(0x840); ctl[:4] = shader_key.CTL_MAGIC   # +0x20 (its own length) and +0x704 are 0
        z = zlib.compress(bytes(ctl))
        d = bytes(13) + struct.pack('>IIBI', 0, len(ctl), 0, len(z)) + z
        self.assertIn('says it is 0x0 bytes', ends(shader_retro.snvn_records, d, 0, len(d), 'x'))

    def test_snvn_record_reads_as_before(self):
        ctl, code = fz.VS
        z = zlib.compress(code + ctl + bytes(0x40 - len(ctl) % 0x40 if len(ctl) % 0x40 else 0))
        d = bytes(13) + struct.pack('>IIBI', len(code), len(ctl), 0, len(z)) + z
        self.assertEqual(shader_retro.snvn_records(d, 0, len(d), 'x'), [(26, [(ctl, code)])])


class PakPaths(unittest.TestCase):
    def test_slashes_on_every_system(self):
        self.assertEqual(shader_unreal.pak_path('../../../', 'Majesty/Content/Mat/M_A.uexp'), '../../../Majesty/Content/Mat/M_A.uexp')
        self.assertEqual(shader_unreal.pak_path('../../../Majesty/', './Content//M_A.uexp'), '../../../Majesty/Content/M_A.uexp')


class AdrpTargets(unittest.TestCase):
    def image(self, pc, target):
        img = bytearray(0x201000); imm = (((target & ~0xfff) - (pc & ~0xfff)) >> 12) & 0x1fffff
        struct.pack_into('<II', img, pc, 0x90000001 | (imm & 3) << 29 | (imm >> 2) << 5, 0x91000021 | (target & 0xfff) << 10)   # adrp x1; add x1, x1, #
        return bytes(img)

    def test_page_after_the_adrp(self):
        self.assertEqual(dict(shader_exefs.adrp_targets(self.image(0x1000, 0x200010), 0x200000, 0x201000)), {0x200010: [0x1004]})

    def test_page_before_the_adrp(self):
        self.assertEqual(dict(shader_exefs.adrp_targets(self.image(0x200000, 0x1010), 0, 0x2000)), {0x1010: [0x200004]})


class BahsLastEntry(unittest.TestCase):
    def test_entry_right_before_the_code_region(self):
        ctl, code = fz.VS; at, region = 0x20, 0x20 + len(ctl) + 16   # header, the control section, one entry, the code region
        d = bytearray(b'BAHS' + bytes(0x1c)); struct.pack_into('<II', d, 0x18, len(code), region)
        d += ctl + struct.pack('<IIIi', 0, 0, len(ctl), at - (region - 16)) + code
        self.assertEqual([(w, st) for w, st, _, _ in shader_nintendo.bahs_shaders(bytes(d), 'x')], [(f'x#BAHS@{region - 16:#x}', 'vs')])


class WholeTextures(unittest.TestCase):
    """A file that is one BNTX, by its magic and the size its header records, holds textures only: its bytes are not searched (they are most of what a game's search reads)"""
    def texture(self, body, size=None):
        size = 0x20 + len(body) if size is None else size
        return b'BNTX' + bytes(8) + b'\xff\xfe\x0c\x40' + bytes(12) + struct.pack('<I', size) + body

    def scan(self, data):
        with tempfile.TemporaryDirectory() as t, mock.patch.object(split_config, 'GENERIC', True), mock.patch.object(scan_files, 'may_hold_shaders', wraps=shader_blob.may_hold_shaders) as searched:
            path = Path(t) / 'a.bntx'; path.write_bytes(data)
            return scan_files.scan_file((str(path), 'a.bntx')), searched.called

    def test_one_whole_texture_file_is_not_searched(self):
        self.assertEqual(self.scan(self.texture(bytes(64))), (('a.bntx', {}, set(), {}), False))

    def test_shaders_behind_a_texture_are_found(self):
        shader = fz.glslc([fz.VS, fz.PS]); (_, keys, _, _), searched = self.scan(self.texture(bytes(64), 0x60) + shader)
        self.assertTrue(searched)
        self.assertEqual({v[1] for v in keys.values()}, {'vs', 'ps'})


if __name__ == '__main__':
    unittest.main()
