"""Stage directories, network packs, material resources and loose object detection."""
import contextlib
import io
import os
import struct
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
import zlib
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
import split_samples as g
from split_samples import nvn1, found_keys, junk, keys, mtrl_pak, rfrm, snvn_chunk
from split_samples import nvn2, nvn2_stage, replace, sarc, scan, words, zstd
sys.path.insert(0, str(REPO / 'tools/fuzz'))
import fuzz_shader_split as fz
import bundle_members
import kt_archive
import scan_files
import shader_blob
import shader_exefs
import shader_key
import shader_monolith
import shader_nintendo
import shader_objects
import shader_program
import shader_retro
import shader_unreal
import split_config
import unmarked


REGION, CODE = 0x400, 0x100   # the code region's start; each program's code area length


def nvn2_ctl(stage):
    """An NVN2 control section (0xe0 bytes): magic, version 0xc9, +0x38 instruction length, +0x40 / +0x44 c1 start and end (= the code area's length), +0x56 the stage byte"""
    c = bytearray(0xe0); c[:4] = shader_key.CTL_MAGIC; c[4:8] = b'\xc9\0\0\0'
    struct.pack_into('<4I', c, 0x38, CODE, 0, CODE, CODE); c[0x56] = stage
    return c


def bahs():
    """Two vertex programs: entries at 0x100 and 0x238, each with its control 0x68 after it (0x168, 0x2a0), code at the region's +0 and +0x100. A's control words at
    0x1a0 read (0x100, 0, 0x100, 0x100): an entry whose control is B's (0x1a0 + 0x100) and whose code is B's"""
    d = bytearray(REGION + 2 * CODE)
    struct.pack_into('<II', d, 0x18, 2 * CODE, REGION)   # code region length, its start
    for entry, off in ((0x100, 0), (0x238, CODE)):
        struct.pack_into('<IIIi', d, entry, off, 0, 0xe0, 0x68)
        d[entry + 0x68:entry + 0x68 + 0xe0] = nvn2_ctl(0)
        code = bytearray(CODE); struct.pack_into('<I', code, 0, 0x000c0481 + off)   # an SPH, vertex (word 0: type 1, stage 1 in bits 10..13), told apart by its offset
        d[REGION + off:REGION + off + CODE] = code
    assert struct.unpack_from('<IIIi', d, 0x1a0) == (CODE, 0, CODE, CODE) and 0x1a0 + CODE == 0x2a0
    return bytes(d)


class ControlWordsAreNoEntry(unittest.TestCase):
    def test_only_the_two_programs(self):
        got = shader_nintendo.bahs_shaders(bahs(), 'f.sharcb')
        self.assertEqual([w for w, *_ in got], ['f.sharcb#BAHS@0x100', 'f.sharcb#BAHS@0x238'])
        self.assertEqual([st for _, st, _, _ in got], ['vs', 'vs'])

    def test_the_false_entry_is_a_candidate_without_the_rule(self):   # the scan's own checks take it: the rule is what leaves it out
        d = bahs()
        off, z, csz, rel = struct.unpack_from('<IIIi', d, 0x1a0)
        c = 0x1a0 + rel
        self.assertTrue(shader_key.nvn2_ctl(d[c:c + csz]) and not z and off % 0x100 == 0 and shader_program.check('f', 'vs', d[c:c + csz], d[REGION + off:REGION + off + CODE]) is None)


def nv_archive():
    """One mesh and one compute record. Words late in the mesh record also point to the compute control but start at the mesh code."""
    d = bytearray(REGION + 2 * CODE)
    d[:4] = b'BAHS'
    struct.pack_into('<II', d, 0x18, 2 * CODE, REGION)
    struct.pack_into('<II', d, 0x28, 0x308, 2)
    for rec, kind, stage, off in ((0x30, 5, 7, 0), (0x1b0, 3, 5, CODE)):
        struct.pack_into('<II', d, rec, 0x180, kind)
        struct.pack_into('<IIIi', d, rec + 0x10, off, 0, 0xe0, 0x20)
        d[rec + 0x30:rec + 0x110] = nvn2_ctl(stage)
    struct.pack_into('<IIIi', d, 0x184, 0, 0, 0x150, 0x1e0 - 0x184)
    struct.pack_into('<II', d, 0x330, 40, 2)
    struct.pack_into('<4I', d, 0x338, 16, 0, 32, 0)
    struct.pack_into('<4I', d, 0x348, 16, 0, 8, 1)
    struct.pack_into('<I', d, REGION, 0x000c0481)
    return d


class BinaryRecords(unittest.TestCase):
    def scan(self, d, generic=True):
        with patch.object(split_config, 'GENERIC', generic), patch.dict(shader_program.BAHS_VAR):
            return [(w, st) for w, st, _, _ in shader_nintendo.bahs_shaders(d, 'drive')]

    def test_generated_scan_keeps_only_record_entries(self):
        self.assertEqual(self.scan(nv_archive()), [('drive#BAHS@0x40', 'ms'), ('drive#BAHS@0x1c0', 'cs')])

    def test_curated_map_stays_reproducible(self):
        self.assertEqual(self.scan(nv_archive(), False), [('drive#BAHS@0x40', 'ms'), ('drive#BAHS@0x184', 'cs'), ('drive#BAHS@0x1c0', 'cs')])

    def test_incomplete_tables_keep_the_scan(self):
        for field, value in ((0x28, 0x304), (0x330, 36), (0x344, 1), (0x1c4, 1)):
            with self.subTest(field=field):
                d = nv_archive()
                struct.pack_into('<I', d, field, value)   # binary size, program size, first binary or unreadable second entry
                self.assertIn(('drive#BAHS@0x184', 'cs'), self.scan(d))

    def test_no_filter_outside_binary_array(self):
        d = nv_archive()
        d[0x184:0x194] = bytes(16)
        struct.pack_into('<IIIi', d, 0x360, 0, 0, 0x150, 0x1e0 - 0x360)
        self.assertIn(('drive#BAHS@0x360', 'cs'), self.scan(d))

    def test_switch_one_variation(self):
        with patch.object(split_config, 'GENERIC', True), patch.dict(shader_program.BAHS_VAR):
            found = shader_nintendo.bahs_shaders(fz.bahs(), 'pair')
            self.assertEqual([st for _, st, _, _ in found], ['vs', 'ps'])
            self.assertEqual(shader_program.var_pairs(found), {(shader_program.skey(*fz.VS), shader_program.skey(*fz.PS), 'bahs')})

    def test_geometry_record_joins_its_variation(self):
        d = bytearray(fz.bahs())
        gs = fz.stage(0x1061)
        region = 0x100 + 2 * 0x880
        d[region:region] = gs[0]
        d += gs[1] + bytes(0x100 - len(gs[1]))
        struct.pack_into('<II', d, 0x18, 0x300, region + len(gs[0]))
        struct.pack_into('<II', d, 0x40, 8 + 3 * 0x20, 3)
        d[0xa8:0xc0] = d[0x88:0xa0]
        struct.pack_into('<8I', d, 0x88, 0x20, 2, 0, 0, 0x200, 0, len(gs[0]), region - 0x98)
        with patch.dict(shader_program.BAHS_VAR):
            found = shader_nintendo.bahs_shaders(bytes(d), 'shaders')
            v, f, g = (shader_program.skey(*s) for s in (fz.VS, fz.PS, gs))
            self.assertEqual(shader_program.var_pairs(found), {(v, f, 'bahs'), (v, g, '0', '0', f)})


class ShorterThanItsSection(unittest.TestCase):
    """Tears of the Kingdom's AglShader.sharcb@0x46bc: a row of another table (0, 0, 0xa0, 0x26c) whose distance lands on compute shader 0x48c8's control section. The section gives
    the length of its fixed part at +0xc4 (0xd0 there); the row's 0xa0 is less, so it is no entry. Taken as one, it paired that section with the code at offset 0, and dmsh_build.py
    job_for stopped with an IndexError past the 0xa0 bytes"""
    def setUp(self):
        d = bytearray(bahs()); struct.pack_into('<I', d, 0x2a0 + 0xc4, 0xe0); d[0x2a0 + 0x56] = 5   # B's section says its length, and that it is a compute shader's
        self.entry = 0x250; struct.pack_into('<IIIi', d, self.entry, 0, 0, 0xa0, 0x2a0 - self.entry)   # the other table's row, code offset 0
        self.d = d

    def test_no_entry(self):
        self.assertEqual([w for w, *_ in shader_nintendo.bahs_shaders(bytes(self.d), 'f.sharcb')], ['f.sharcb#BAHS@0x100', 'f.sharcb#BAHS@0x238'])

    def test_an_entry_as_long_as_its_section_stays(self):
        struct.pack_into('<I', self.d, self.entry + 8, 0xe0)
        self.assertIn(f'f.sharcb#BAHS@{self.entry:#x}', [w for w, *_ in shader_nintendo.bahs_shaders(bytes(self.d), 'f.sharcb')])

    def test_the_words_inside_the_section_stay_no_entry(self):   # only the short row points at the first section, whose words at 0x1a0 read as an entry: they stay left out with the row
        d = bytearray(bahs()); struct.pack_into('<I', d, 0x168 + 0xc4, 0xe0); d[0x168 + 0x56] = 5
        struct.pack_into('<IIIi', d, 0x100, 0, 0, 0xa0, 0x68)
        self.assertEqual([w for w, *_ in shader_nintendo.bahs_shaders(bytes(d), 'f.sharcb')], ['f.sharcb#BAHS@0x238'])


def ndsr(start, stages):
    """Both supported header layouts, followed by a zero record and minimal NVN2 shaders."""
    data = bytearray(0x40); data[:4] = b'NDSR'
    shaders = []
    for i, sph in enumerate(stages):
        ctl = bytearray(0x48); ctl[:8] = bytes.fromhex('34127698c9000000')
        code = struct.pack('<I', sph) + bytes(0x7c)
        struct.pack_into('<I', ctl, 0x44, len(code))
        offset = len(data)
        struct.pack_into('<4I', data, start + 16 * i, offset, len(ctl) << 4, offset + len(ctl), len(code) << 4)
        data += ctl + code
        shaders.append((offset, bytes(ctl), code))
    return bytes(data), shaders


class NdsrRecords(unittest.TestCase):
    def tearDown(self):
        shader_program.BAHS_VAR.clear()

    def test_short_empty_packs_do_not_raise_on_partial_records(self):
        for size in range(4, 0x125):
            with self.subTest(size=size):
                self.assertEqual(shader_nintendo.ndsr_shaders(b'NDSR' + bytes(size - 4), '/empty'), [])

    def test_short_shader_is_kept_for_both_record_starts(self):
        for start in (0x10, 0x14):
            data, [(offset, ctl, code)] = ndsr(start, [0x0461])
            self.assertEqual(len(data), 0x108)
            for tail in range(16):
                with self.subTest(start=start, tail=tail):
                    self.assertEqual(shader_nintendo.ndsr_shaders(data + bytes(tail), '/short'),
                                     [(f'/short#NDSR@{offset:#x}', 'vs', ctl, code)])

    def test_vertex_pixel_pair_is_preserved_for_both_record_starts(self):
        for start in (0x10, 0x14):
            with self.subTest(start=start):
                data, shaders = ndsr(start, [0x0461, 0x1462])
                found = shader_nintendo.ndsr_shaders(data, '/pair')
                self.assertEqual(found, [(f'/pair#NDSR@{offset:#x}', stage, ctl, code)
                                         for stage, (offset, ctl, code) in zip(('vs', 'ps'), shaders)])
                self.assertEqual(shader_program.BAHS_VAR, {'/pair#NDSR@0x40': '/pair#NDSR#0x40',
                                              '/pair#NDSR@0x108': '/pair#NDSR#0x40'})

    def test_lone_data_entry_between_shaders(self):
        # Ocarina of Time's agl_ndsr_vr*.pck: 8-byte entries, and one data entry alone between two compute shaders (d17eefaff4f0bc23 was the second)
        data = bytearray(0x80); data[:4] = b'NDSR'
        shaders, entries = [], []
        for i in range(2):
            ctl = bytearray(0xe0); ctl[:8] = bytes.fromhex("34127698c9000000"); ctl[0x56] = 5   # compute, the 0xe0 bytes of the packs
            code = bytes(0x100)
            struct.pack_into('<I', ctl, 0x44, len(code))
            offset = len(data); data += ctl + code
            entries += [(offset, len(ctl) << 4 | 6), (offset + len(ctl), len(code) // 16 << 8 | 7)]
            if not i: entries.append((0x70, 4 << 4 | 9))   # constant data (4 bytes at +0x70), alone
            shaders.append((offset, bytes(ctl), code))
        data += bytes(16)
        for j, e in enumerate(entries): struct.pack_into('<2I', data, 0x14 + 8 * j, *e)
        found = shader_nintendo.ndsr_shaders(bytes(data), '/vr')
        self.assertEqual([(w, c, k) for w, _, c, k in found], [(f'/vr#NDSR@{o:#x}', c, k) for o, c, k in shaders])

    def test_pack_as_decoded_archive_member_is_scanned(self):
        # Monolith's archives (Xenoblade Chronicles X's stso.ard) hold ndsr.pck as an XBC1 member: its decoded bytes reach monolith_shaders
        data, _ = ndsr(0x10, [0x0461, 0x1462]); out = []
        shader_monolith.monolith_shaders(data, '/stso.ard#XBC1@0x0', out)
        self.assertEqual(out, shader_nintendo.ndsr_shaders(data, '/stso.ard#XBC1@0x0'))
        self.assertEqual(len(out), 2)

    def test_archive_member_without_ndsr_shaders_keeps_the_other_scans(self):
        # A member that starts with NDSR and gives no shader is searched as any other: here for an XBC1 stream inside it
        data, _ = ndsr(0x10, [0x0461, 0x1462]); out = []
        shader_monolith.monolith_shaders(b'NDSR' + bytes(0x3c) + b'xbc1' + struct.pack('<3I', 0, len(data), len(data)) + bytes(32) + data, '/a.ard', out)
        self.assertEqual(out, shader_nintendo.ndsr_shaders(data, '/a.ard#XBC1@0x40'))
        self.assertEqual(len(out), 2)

    def test_loose_pack_file_is_scanned(self):
        # Kirby and the Forgotten Land - Nintendo Switch 2 Edition's add-on: ndsr/lower_left.ndsr, an NDSR pack as a file of its own (not inside a SARC or VIPR),
        # which the file filter in scan_file_in passes to the readers by its magic
        import tempfile, os
        data, shaders = ndsr(0x10, [0x0461, 0x1462])
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, 'lower_left.ndsr')
            with open(p, 'wb') as f: f.write(data)
            rel, keys, pairs, _ = scan_files.scan_file_in((p, 'ndsr/lower_left.ndsr'))
        self.assertEqual(set(keys), {shader_program.skey(ctl, code) for _, ctl, code in shaders})
        self.assertEqual(len(pairs), 1)


def network_pack(stage):
    ctl, code = stage
    return b'NDSR' + bytes(12) + words(64, len(ctl) << 4 | 6, 64 + len(ctl), len(code) << 4 | 7) + bytes(32) + ctl + code


def network_table(stages):
    first = (1 + len(stages)) * 16
    directory = words(len(stages), 1, first, 0)
    body = b''
    for ctl, code in stages:
        directory += words(first + len(body), len(ctl), len(code), 0)
        body += ctl + code
    return directory + body


class Networks(unittest.TestCase):
    a = g.nvn2('cs', 2, n=256, own=224)
    b = g.nvn2('cs', 5, n=512, own=1904)
    c = g.nvn2('cs', 6, n=128, own=3864)
    data = network_pack(a)
    nets = b''.join(b) + bytes(16) + b''.join(c)

    def movie(self, body):
        return b'NDVE' + words(0x0ff00005, 0, len(self.data), len(body), 2) + bytes(16) + self.data + body

    def exact(self, data, stages, tag):
        found, pairs, extra, log = scan(data, '2')
        self.assertEqual(list(found.items()), [(g.shader_program.skey(*s), s) for s in stages], log)
        self.assertEqual((pairs, extra, log), (set(), {}, ''))
        rows = []
        shader_blob.scan_blob(data, 'movie', rows)
        self.assertEqual([(ctl, code) for _, _, ctl, code in rows], stages)
        self.assertEqual(sum(tag in where for where, *_ in rows), 2)

    def test_one_pack_and_separate_networks(self):
        self.exact(self.movie(self.nets), [self.a, self.b, self.c], '#NDVE@')
        self.exact(b'ROUL' + words(0x0ff00001, len(self.data)) + self.data + self.nets, [self.a, self.b, self.c], '#ROUL@')

    def test_network_table_without_a_wrapper(self):
        self.exact(network_table([self.b, self.c]), [self.b, self.c], '#ROUL@')

    def test_nested_table_and_budget(self):
        body = network_table([self.b, self.c])
        self.exact(sarc([(b'data', body), (b'pack', self.data)]), [self.b, self.c, self.a], '#ROUL@')
        with unmarked.for_file('packed') as budget, contextlib.redirect_stdout(io.StringIO()) as log:
            budget.programs = 1
            out = []
            shader_blob.scan_blob(body, 'packed', out)
            self.assertEqual(out, [])
            self.assertIn('packed', budget.issue)
            self.assertEqual(log.getvalue().count('[RED]'), 1)

    def test_outside_directory_and_missing_groups(self):
        packet = self.movie(self.nets)
        for bad in (replace(packet, 16, 1), replace(packet, 20, 3), self.movie(replace(b''.join(self.b), 0x58, 0)),
                    self.movie(replace(b''.join(self.b), 0x44, 0xffffffff))):
            found, pairs, _, log = scan(bad, '2')
            self.assertEqual((list(found.values()), pairs), ([self.a], set()))
            self.assertEqual(log.count('[RED]'), 1, log)

    def test_table_is_checked_before_any_record(self):
        valid = network_table([self.b, self.c])
        for bad in (replace(valid, 20, 224), replace(valid, 32, 48), replace(valid, 40, 144), valid[:-1]):
            found, pairs, _, log = scan(bad, '2')
            self.assertEqual((found, pairs), ({}, set()))
            self.assertEqual(log.count('[RED]'), 1, log)

    def test_ray_stage_cannot_become_compute(self):
        data = bytearray(network_table([self.b, self.c]))
        struct.pack_into('B', data, 48 + 0x56, 8)
        found = []
        shader_blob.scan_blob(bytes(data), 'movie', found)
        self.assertEqual(found, [])


def scan_loose(data, name):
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
        _, keys, _, extra = scan_loose(struct.pack('<4I', *offs) + vc + pc + vk + pk, 'Lib/sead/primitive_renderer/primitive_drawer_nvn2_shader.bin')
        self.assertEqual(sorted(v[1] for v in keys.values()), ['ps', 'vs']); self.assertEqual(extra, {})

    def test_monogame_effect_of_a_switch_2_game(self):   # its code areas have no NVN header
        ctl, code = nvn2_stage(0x1462)
        shader = struct.pack('<I', len(ctl)) + ctl + struct.pack('<I', len(code)) + code
        effect = shader_objects.MGFX + bytes([8, 0]) + bytes(4) + bytes([0, 1, 0]) + struct.pack('<I', len(shader)) + shader + bytes(3) + bytes(2)
        self.assertEqual([(st, c, k) for _, st, c, k in shader_objects.mgfx_shaders(effect, 'main')], [('ps', ctl, code)])

    def test_platinum_shader_object(self):   # 'VSO\0', the lengths and offsets, the control section, the code area
        ctl, code = fz.VS
        _, keys, _, _ = scan_loose(b'VSO\0' + bytes(4) + struct.pack('<4I', len(ctl), 0x18, len(code), 0x18 + len(ctl)) + ctl + code, 'shader/a.vso')
        self.assertEqual([v[1] for v in keys.values()], ['vs'])

    def test_no_control_section_is_not_searched(self):
        self.assertFalse(shader_blob.may_hold_shaders(b'RIFF' + bytes(0x1000)))
        self.assertEqual(scan_loose(b'RIFF' + bytes(0x1000), 'sound/a.wav')[1:], ({}, set(), {}))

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
        shader = g.program([fz.VS, fz.PS]); (_, keys, _, _), searched = self.scan(self.texture(bytes(64), 0x60) + shader)
        self.assertTrue(searched)
        self.assertEqual({v[1] for v in keys.values()}, {'vs', 'ps'})


_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '010012101468C000'   # shader_split loads a profile at import; other tests expect no default game


def form(kind):
    """An RFRM form without chunks: fourcc, u64 data length 0, 8 zero bytes, the form type, two versions"""
    return b'RFRM' + bytes(16) + kind + struct.pack('<II', 1, 1)


def pak(entries, size=60):
    """A little-endian PACK whose first form is a TOCC holding the ADIR chunk, then the resources. entries: [(fourcc, 16-byte GUID, data, stored length or None)]"""
    head = 0x20 + 0x20 + 0x18 + 4 + size * len(entries)
    table, res = b'', b''
    for t, guid, data, stored in entries:
        off = head + len(res)
        if size == 36: table += t + guid + struct.pack('<QQ', off, len(data))
        elif size < 52: table += bytes(size)
        else:
            table += t + guid + struct.pack('<IIQQQ', 10, 10, off, len(data), len(data) if stored is None else stored)
            table += bytes(size - 52)
        res += data
    # the chunk's data starts at +0x18 with the count: fourcc, u64 length, then three u32 (1, 0, 0)
    adir = b'ADIR' + struct.pack('<Q', 4 + len(table)) + struct.pack('<III', 1, 0, 0) + struct.pack('<I', len(entries)) + table
    tocc = b'RFRM' + struct.pack('<Q', 0) + bytes(8) + b'TOCC' + struct.pack('<II', 4, 4)
    return form(b'PACK') + tocc + adir + res


class Retro(unittest.TestCase):
    ONE, TWO = [nvn1('vs', 30), nvn1('ps', 31)], [nvn2('vs', 32), nvn2('ps', 33)]
    FORM = rfrm(b'MTRL', [(b'SDX ', zstd.compress(b'DXBC' + bytes(60))), (b'NVN2', snvn_chunk([TWO])), (b'SNVN', snvn_chunk([ONE]))])

    def test_material_archive_of_zstd_records(self):
        with mock.patch.object(split_config, 'GENERIC', True), mock.patch.dict(os.environ, {'DM_SPLIT_NVN': ''}):
            self.assertEqual(found_keys(shader_retro.rfrm_shaders(self.FORM, '/MaterialArchive.arc')), keys(self.ONE + self.TWO))

    def test_curated_profile_reads_as_before(self):
        with mock.patch.object(split_config, 'GENERIC', False): self.assertEqual(shader_retro.rfrm_shaders(self.FORM, '/MaterialArchive.arc'), [])

    def test_pak_material_in_a_zstd_frame(self):
        # MTRL resources in a PAK have the 0x20-byte header, then one zstd frame of an EXPT chunk and the MTRL form. Read as it was stored, the
        # frame's literal 'SNVN' was taken for a chunk and its last bytes for a cut stream
        expt = b'EXPT' + struct.pack('<QIII', 0x40, 1, 0, 0) + junk(0x40, 5)
        res = b'RFRM' + bytes(16) + b'MTRL' + struct.pack('<II', 219, 219) + zstd.compress(expt + self.FORM)
        with mock.patch.object(split_config, 'GENERIC', True), mock.patch.dict(os.environ, {'DM_SPLIT_NVN': ''}):
            self.assertEqual(found_keys(shader_retro.rfrm_shaders(mtrl_pak(res), '/Preload/DuplicateData.pak')), keys(self.ONE + self.TWO))


class RetroPak(unittest.TestCase):
    MTRL = form(b'MTRL')   # an MTRL form without an SNVN chunk: no shaders

    def entries(self, stored=None):
        return [(b'ENUM', bytes(range(16)), form(b'ENUM'), None), (b'MTRL', bytes(range(16, 32)), self.MTRL, stored)]

    def test_entry_sizes_36_52_60_are_read(self):
        for size in (36, 52, 60):
            with self.subTest(size=size):
                self.assertEqual(shader_retro.rfrm_shaders(pak(self.entries(), size), '/t.pak'), [])

    def test_60_byte_entry_fields_are_found(self):
        # offset, length and stored length are read where the 52-byte layout has them: a stored length below the length is reported for that resource
        with self.assertRaisesRegex(SystemExit, r'MTRL resource 101112131415161718191a1b1c1d1e1f is stored compressed'):
            shader_retro.rfrm_shaders(pak(self.entries(len(self.MTRL) - 1), 60), '/t.pak')

    def test_other_entry_sizes_are_refused(self):
        with self.assertRaisesRegex(SystemExit, 'none of 36, 52 or 60 bytes each'):
            shader_retro.rfrm_shaders(pak(self.entries(), 44), '/t.pak')


def nvn(tag):
    ctl = bytearray(0x880); ctl[:4] = shader_key.CTL_MAGIC
    code = shader_program.GFX_MAGIC + bytes(0x2c) + struct.pack('<I', 0x461) + bytes(0x4c) + bytes([tag]) * 0x100
    struct.pack_into('<I', ctl, 4, 1); struct.pack_into('<I', ctl, 0x20, len(ctl)); struct.pack_into('<I', ctl, 0x704, len(code))
    return bytes(ctl), code


def record(raw, codec=0xc6):
    body = zstd.compress(raw) if codec == 0xc6 else zlib.compress(raw)
    return struct.pack('<5I', 0xabcd0000 | codec, 0, 0, len(raw), len(body)) + body


def slice_of(*records): return b'BERG' + bytes(29) + b'\x07'.join(records) + bytes(5)


class Snowdrop(unittest.TestCase):
    def setUp(self):
        self.dir = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(mock.patch.dict(os.environ, DM_SPLIT_NVN='2'))

    def scan(self, data):
        path = self.dir / 'a.sdfdata'; path.write_bytes(data)
        with contextlib.redirect_stdout(io.StringIO()) as log: r = scan_files.scan_file((str(path), path.name))
        return set(r[1]), r[3], log.getvalue()

    def test_both_generations(self):
        reflection = b'reflection data'
        for name, stages, gen in (('nvn', [nvn(1), nvn(2)], '1'), ('nvn2', [nvn2(s, i) for i, s in enumerate(('vs', 'ps', 'cs'), 1)], '2')):
            for codec in (0xc5, 0xc6):
                with self.subTest(name, codec=codec), mock.patch.dict(os.environ, DM_SPLIT_NVN=gen):
                    want = {shader_program.skey(c, k) for c, k in stages}
                    one_each = slice_of(*(record(reflection + c + k, codec) for c, k in stages))
                    together = slice_of(record(reflection + b''.join(c + k + b'xyz' for c, k in stages), codec))
                    nested = slice_of(zstd.compress(record(reflection + b''.join(c + k for c, k in stages), codec)))
                    for data in (one_each, together, nested):
                        keys, extra, _ = self.scan(data)
                        self.assertEqual((keys, extra), (want, {}))

    def test_code_area_elsewhere_in_the_record(self):
        # Not the known layout, but one the generic finder pairs: the code area before its section, or at the next 256 bytes.
        stages = [nvn2('vs', 1), nvn2('ps', 2)]
        want = {shader_program.skey(c, k) for c, k in stages}
        for name, records in (('before', [k + c for c, k in stages]), ('aligned', [c + bytes(-len(c) % 256) + k for c, k in stages])):
            with self.subTest(name):
                keys, extra, _ = self.scan(slice_of(*map(record, records)))
                self.assertEqual((keys, extra), (want, {}))

    def test_other_generation_is_not_lost(self):
        with mock.patch.dict(os.environ, DM_SPLIT_NVN='1'):
            keys, extra, _ = self.scan(slice_of(record(b''.join(nvn2('vs', 1))), record(b''.join(nvn(2)))))
            self.assertEqual((keys, extra), ({shader_program.skey(*nvn(2))}, {}))

    def test_section_without_its_own_length(self):
        ctl, code = nvn2('vs', 4)
        ctl = ctl[:0x30] + bytes(4) + ctl[0x34:]
        self.assertEqual(self.scan(slice_of(record(ctl + code)))[0], {shader_program.skey(ctl, code)})

    def test_ray_module_costs_only_itself(self):
        ctl, code = nvn2('vs', 5); ray = bytearray(ctl); ray[0x56] = 8
        keys, extra, log = self.scan(slice_of(record(bytes(ray) + code), record(ctl + code)))
        self.assertEqual((keys, extra), ({shader_program.skey(ctl, code)}, {}))
        self.assertRegex(log, r'\[RED\].*ray tracing.*left out')

    def test_unknown_layout_is_reported(self):
        # The code area does not follow its control section: an SPH check fails, and the slice must not pass for one without shaders.
        ctl, code = nvn2('ps', 6)
        for generic in (False, True):
            with self.subTest(generic=generic), mock.patch.object(split_config, 'GENERIC', generic):
                keys, extra, log = self.scan(slice_of(record(bytes(64) + ctl + bytes(len(code)))))
                self.assertEqual((keys, extra[0]), (set(), 'unreadable'))
                self.assertRegex(extra[1], r'1 control section\(s\) with no code area')
                self.assertIn(extra[1], log)


if __name__ == '__main__':
    unittest.main()
