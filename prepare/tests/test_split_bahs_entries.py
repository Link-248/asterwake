"""shader_split: bahs_shaders finds an agl BAHS file's program entries (code offset, 0, control length, control distance) by scanning its table area, and a control section's own
words can read as one. An NVN2 section's +0x38..+0x47 (instruction length, c1 start and end, code length, here 0x100, 0, 0x100, 0x100) is such an entry: its control distance lands on
the next program's control section, its offset on that program's code, and the shader it made paired one program's control with whatever code lay there. Ocarina of Time's
agl_common.sharcb@0x357f0 gave a compute control and a vertex shader's code, whose SPH the translator read as an instruction ("Ampere instruction 481 at 0x0"); six such entries in
its agl and terrain files, none ever loaded. The terrain file's lowest one also kept bahs_variations from finding the binary array, so tera_common gave no variation pairs. No game files."""
import struct
import sys
import unittest
from unittest.mock import patch
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/fuzz'))
import fuzz_shader_split as fz   # shader_split with a profile
import shader_key, shader_nintendo, shader_program, split_config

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


if __name__ == '__main__':
    unittest.main()
