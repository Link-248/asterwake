#!/usr/bin/env python3
"""An LSLG record with either control section: the Switch 1 one names the code length at +0x704, the Switch 2 one (NVN2, version 0xc9) at +0x44. uepak.lslg reads the record,
shader_split takes it from a cooked package and leaves a ray tracing record out alone. Synthetic records."""
import contextlib
import io
import struct
import sys
import unittest
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/fuzz'))
import fuzz_shader_split  # noqa: F401 (the preparation's folders, and shader_split with a profile)
import shader_unreal, uepak
uepak = uepak
PIXEL = struct.pack('<I', 0x1462) + bytes(0xfc)   # a code area that starts with a pixel shader's SPH


def record(version, at, size, code, tag=b'SP', stage=0, tail=bytes(24)):
    ctl = bytearray(size); struct.pack_into('<2I', ctl, 0, 0x98761234, version); struct.pack_into('<I', ctl, at, len(code)); ctl[0x56] = stage
    return b'LSLG' + tag + bytes(40) + struct.pack('<I', len(code)) + code + struct.pack('<I', size) + bytes(ctl) + tail, bytes(ctl)


def table(*modules):   # what follows the control area of a Switch 2 record: 0, the module count, {control offset, code offset, control length, code length} per module, and five words
    return struct.pack(f'<{7 + 4 * len(modules)}I', 0, len(modules), *(x for m in modules for x in m), 0xffffffff, 0, 0, 0, 4)


def nvn2(code, tag=b'SP', stage=0, size=0xe8): return record(0xc9, 0x44, size, code, tag, stage, table((0, 0, size, len(code))))


def hit_group(ctl, code=0x380, modules=((0, 0, 0x100, 0x200), (0x100, 0x200, 0xe8, 0x180))):   # one code area for all modules, and a control section per module
    return b'LSLGS1' + bytes(40) + struct.pack('<I', code) + bytes(code) + struct.pack('<I', len(ctl)) + ctl + table(*modules)


TWO = nvn2(bytes(0x200), stage=8, size=0x100)[1] + nvn2(bytes(0x180), stage=8)[1]


class Lslg(unittest.TestCase):
    def test_switch_1(self):
        s, ctl = record(0x3c, 0x704, 0x880, b'\x11' * 0x90)
        self.assertEqual(uepak.lslg(s), ('SP', ctl, b'\x11' * 0x90))

    def test_switch_2(self):
        s, ctl = nvn2(b'\x22' * 0x100)
        self.assertEqual(uepak.lslg(s), ('SP', ctl, b'\x22' * 0x100))

    def test_wrong_length(self):
        s, _ = nvn2(b'\x22' * 0x100); s = bytearray(s); s[s.index(uepak.CTL_NVN2) + 0x44] ^= 1
        self.assertIsNone(uepak.lslg(bytes(s)))

    def test_cut(self):
        s, _ = nvn2(b'\x22' * 0x100)
        self.assertIsNone(uepak.lslg(s[:s.index(uepak.CTL_NVN2) + 0x40]))


    def test_what_only_tries_a_record_gets_main_s_answer(self):   # it asks lslg or sage_record, and main's sage_record reads every NVN2 record that lslg now reads
        s, ctl = nvn2(PIXEL)
        self.assertEqual(uepak.sage_record(s)[1:], (ctl, PIXEL))
        for at in range(len(s)):
            cut, other = s[:at], s[:at] + bytes([s[at] ^ 0xff]) + s[at + 1:]
            for t in (cut, other):
                if rec := uepak.lslg(t): self.assertEqual(uepak.sage_record(t)[1:], rec[1:])


class Split(unittest.TestCase):
    def inline(self, *records, pack=bytes):
        out, log = [], io.StringIO()
        with contextlib.redirect_stdout(log): shader_unreal.ue_inline_shaders(bytes(16) + b''.join(struct.pack('<I', len(s)) + s for s in map(pack, records)), 'Global', out)
        return out, log.getvalue()

    def test_a_ray_tracing_record_is_left_out_alone(self):
        (pixel, ctl), (ray, _) = nvn2(PIXEL), nvn2(bytes(0x100), b'S1', 8)
        out, log = self.inline(ray, pixel)
        self.assertEqual([o[1:] for o in out], [('ps', ctl, PIXEL)])
        self.assertRegex(log, r'^\[RED\] Global: unsupported NVN2 ray tracing shader at 0x14 \(tag S1\), left out\n$')

    def test_a_hit_group_of_two_modules_is_left_out_alone(self):
        out, log = self.inline(hit_group(TWO), nvn2(PIXEL)[0], pack=zlib.compress)
        self.assertEqual(([o[1] for o in out], log.count('left out')), (['ps'], 1))

    def test_a_hit_group_with_a_module_out_of_place_stops_its_file(self):
        def put(at, word, ctl=TWO): return ctl[:at] + struct.pack('<I', word) + ctl[at + 4:]
        first, second = (0, 0, 0x100, 0x200), (0x100, 0x200, 0xe8, 0x180)
        bad = {"the second section's version damaged, and the whole code length in the first": hit_group(put(0x44, 0x380, put(0x104, 0xc8))),
               "the second section's version damaged": hit_group(put(0x104, 0xc8)), "the second section's stage byte": hit_group(put(0x154, 0)),
               "the second section's code length": hit_group(put(0x144, 0x100)), 'bytes left over after the last section': hit_group(TWO + bytes(16)),
               'bytes between the sections': hit_group(TWO[:0x100] + bytes(16) + TWO[0x100:]), 'a section the table does not name': hit_group(TWO, modules=(first,)),
               'a gap in the control area': hit_group(TWO[:0x100] + bytes(16) + TWO[0x100:], modules=(first, (0x110, *second[1:]))),
               'a gap in the code area': hit_group(TWO, 0x390, (first, (0x100, 0x210, *second[2:]))), "a code area longer than its modules'": hit_group(TWO, 0x390),
               'a module past the end': hit_group(TWO, modules=(first, second, (0x1e8, 0x380, 0xe8, 0x180))), 'no module': hit_group(TWO, modules=()), 'a cut table': hit_group(TWO)[:-0x18]}
        for what, s in bad.items():
            with self.subTest(what), self.assertRaisesRegex(SystemExit, 'not an LSLG record of the known layout|has stage tag S1'): self.inline(s, pack=zlib.compress)

    def test_a_hit_group_with_a_word_before_the_module_count_stops_its_file(self):   # it is 0 in every record of Persona 3 Reload looked at
        s = hit_group(TWO); end = s.index(TWO) + len(TWO); bad = s[:end] + struct.pack('<I', 1) + s[end + 4:]
        self.assertEqual((s[end:end + 4], uepak.lslg_ray(s), uepak.lslg_ray(bad)), (bytes(4), True, False))
        with self.assertRaisesRegex(SystemExit, 'not an LSLG record of the known layout'): self.inline(bad, pack=zlib.compress)

    def test_a_malformed_ray_tracing_record_stops_its_file(self):
        ray, _ = nvn2(bytes(0x100), b'S1', 8); k = ray.index(uepak.CTL_NVN2)
        bad = {'a mark at another place': ray[:16] + uepak.CTL_NVN2 + ray[24:], 'a cut record': ray[:k + 0x60], 'another stage byte': nvn2(bytes(0x100), b'S1', 5)[0],
               'a Switch 1 section and a mark after it': record(0x3c, 0x704, 0x880, bytes(0x100), b'S1')[0] + uepak.CTL_NVN2}
        for what, s in bad.items():
            with self.subTest(what), self.assertRaisesRegex(SystemExit, 'not an LSLG record of the known layout|has stage tag S1'): self.inline(s, pack=zlib.compress)

    def test_bytes_that_only_resemble_a_stored_record_are_passed_over(self):
        for tag in (b'SP', b'S1'):
            s, _ = nvn2(PIXEL, tag, 8); k = s.index(uepak.CTL_NVN2)
            for bad in (s[:16] + uepak.CTL_NVN2 + s[24:], s[:k + 0x60], s[:k + 0x44] + bytes(4) + s[k + 0x48:]):
                self.assertEqual(self.inline(bad), ([], ''))

    def test_a_tag_the_control_section_contradicts_stops(self):
        with self.assertRaisesRegex(SystemExit, 'says cs'): self.inline(nvn2(PIXEL, b'SP', 5)[0])

    def test_an_archive_goes_by_frequency_and_control_section(self):   # ue_record: UE 5 numbers mesh 1, and frequencies 6 to 9 are ray modules, which are left out
        with contextlib.redirect_stdout(io.StringIO()) as log:
            self.assertIsNone(shader_unreal.ue_record('Archive', 3, 8, nvn2(bytes(0x100), b'S1', 8)[0]))
        self.assertIn('ray hit group', log.getvalue())
        self.assertEqual(shader_unreal.ue_record('Archive', 4, 1, nvn2(bytes(0x100), b'SH', 7)[0])[1], 'ms')


if __name__ == '__main__': unittest.main()
