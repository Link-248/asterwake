"""Adjacent, size-prefixed and separated controls. Only explicit offsets can resolve ambiguous code."""
import contextlib
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import tracemalloc
import unittest
from unittest import mock
import zlib

sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: F401 (its folders)
import split_samples as g
from split_samples import nvn2, ps, replace, scan, vs, words
import scan_files, shader_exefs, shader_archives, shader_generic, shader_program, split_config, unmarked


def loose(a, first=False):
    ctl, code = a
    if first:
        k, c = 32, 32 + len(code) + 600
        return struct.pack('<4I', len(ctl), c, len(code), k) + bytes(16) + code + bytes(600) + ctl
    c, k = 32, 32 + len(ctl) + 600
    return struct.pack('<4I', len(ctl), c, len(code), k) + bytes(16) + ctl + bytes(600) + code


def hbh(a):
    ctl, code = a
    k, c = 32, 32 + len(code) + 600
    header = bytearray(64)
    header[:4] = b'HBH1'
    struct.pack_into('<2I', header, 0x24, len(header), c + len(ctl) + 8)
    return bytes(header) + struct.pack('<4s5I8x', b'NXGL', 1, k, len(code), c, len(ctl)) + code + bytes(600) + ctl + bytes(8)


def object_file(a, b):
    name = b'pair\0'
    data = bytearray(struct.pack('<IIQQ', 2, len(name), 0, 0) + name)
    for i, (ctl, code) in enumerate((b, a)):
        start = len(data)
        struct.pack_into('<Q', data, 8 + 8 * i, start)
        data += struct.pack('<4I', 1 - i, len(code), len(ctl), start + 16 + len(code) + 600)
        data += code + bytes(600) + ctl
    return bytes(data)


def primitive(a, b, gap=600):
    d = bytearray(16)
    for i, x in enumerate((a[0], b[0], a[1], b[1])):
        struct.pack_into('<I', d, i * 4, len(d))
        d += x
        if i != 3: d += bytes(gap)
    return bytes(d)


class Apart(unittest.TestCase):
    A, B = g.nvn1('vs', 1), g.nvn1('vs', 2)
    P = g.nvn1('ps', 3)

    def setUp(self):
        self.enterContext(mock.patch.object(split_config, 'GENERIC', True))
        self.enterContext(mock.patch.dict(os.environ, DM_SPLIT_NVN=''))

    def scan(self, d):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            p = Path(tmp) / 'a.bin'
            p.write_bytes(d)
            return scan_files.scan_file((str(p), p.name))

    def left_out(self, d, kept=(), *, leftovers=0):
        progs, short = shader_generic.generic_programs(d, '/a.bin')
        self.assertEqual(g.found_keys(progs), g.keys(kept))
        self.assertIsNotNone(short)
        _, keys, pairs, status = self.scan(d)
        self.assertEqual((set(keys), pairs), (g.keys(kept), set()))
        if leftovers:   # the old finder already left these out, with this note
            self.assertEqual(short, f'/a.bin: {leftovers} control section(s) with no code area the layout gives')
            self.assertEqual(status, {})
        else:
            self.assertEqual(status, ('unreadable', short))

    def test_equal_sides_even_when_only_one_is_aligned(self):
        a, b, z = self.A, self.B, bytes(5)
        self.left_out(b[1] + z + a[0] + z + a[1])
        self.left_out(b[1] + a[0] + a[1], leftovers=1)
        # A second unrelated stage cannot decide the tie.
        self.left_out(b[1] + a[0] + a[1] + bytes(601) + self.P[0] + self.P[1], [self.P])

    def test_equal_sides_with_only_a_program_header(self):
        for st, other in (('vs', 'ps'), ('ps', 'vs')):
            a, b, z = g.nvn2(st, 1), g.nvn2(st, 2), bytes(5)
            self.left_out(b[1] + z + a[0] + z + a[1])
            self.left_out(b[1] + z + a[0] + bytes(2) + a[1])
            # Here the control's stage byte rules out the other side.
            d = a[1] + z + a[0] + z + g.nvn2(other, 3)[1]
            progs, short = shader_generic.generic_programs(d, '/aligned')
            self.assertEqual(([p[2:] for p in progs], short), ([a], None))

    def test_an_exact_match_owns_its_code(self):
        a, b, z = self.A, self.B, bytes(5)
        self.left_out(a[0] + a[1] + z + b[0], [a])
        progs, short = shader_generic.generic_programs(a[0] + a[1] + z + b[0], '/known', known={shader_program.key_ctl(a[0])})
        self.assertEqual(progs, [])
        self.assertIsNotNone(short)
        self.left_out(a[0] + a[1] + b[0])   # two equal claims on one area

    def test_a_distant_record_does_not_break_a_tie_on_one_code_area(self):
        a, b, p = self.A, self.B, self.P
        for suffix in (p[0] + p[1], p[1] + p[0]):
            for run in (a[0] + a[1] + b[0], a[0] + a[1] + b[0] + b[1] + a[0]):
                self.left_out(run + bytes(601) + suffix, [p])
        # When both ends leave a unique assignment the old readers still get both.
        for run in (a[0] + a[1] + b[0] + b[1], a[1] + a[0] + b[1] + b[0]):
            progs, short = shader_generic.generic_programs(run, '/forced')
            self.assertEqual(([p[2:] for p in progs], short), ([a, b], None))

    def test_overlapping_code_areas(self):
        a, b = self.A, self.B
        # Two exact-length claims on different starts overlap for half of the code.
        self.left_out(a[0] + a[1][:128] + b[1] + b[0])

    def test_a_run_cannot_borrow_an_exact_neighbour(self):
        a, b, p = self.A, self.B, self.P
        # The sum of B and P's lengths reaches the start of A's code. Both program headers pass.
        d = a[0] + a[1] + p[1] + b[0] + p[0]
        self.left_out(d)
        progs, short = shader_generic.generic_programs(d, '/known', known={shader_program.key_ctl(a[0])})
        self.assertEqual(progs, [])
        self.assertIsNotNone(short)
        # With their own code areas, both stages of the run still belong together.
        self.assertEqual(g.found_keys(shader_generic.generic_programs(a[1] + a[0] + g.record([b, p]), '/ok')[0]), g.keys([b, p]))

    def test_a_run_cannot_borrow_a_readers_last_stage(self):
        from prepare.tests.split_samples import bnsh
        a, b, p = self.A, self.B, self.P
        # The apparent two-stage record starts with the last code area owned by the BNSH.
        d = bnsh(a, p) + b[1] + g.nvn1('ps', 4)[0] + b[0]
        _, keys, pairs, status = self.scan(d)
        self.assertEqual((set(keys), pairs), (g.keys([a, p]), {(shader_program.skey(*a), shader_program.skey(*p))}))
        self.assertEqual(status, ('unreadable', '/a.bin: 2 control section(s) with no code area the layout gives'))

    def test_the_header_and_size_cannot_tell_which_one(self):
        a, b = self.A, self.B
        self.assertEqual(shader_generic.gen_stage(a[0], a[1], False), shader_generic.gen_stage(a[0], b[1], False))
        self.assertNotEqual(shader_program.skey(*a), shader_program.skey(a[0], b[1]))
        self.left_out(a[0] + bytes(600) + b[1], leftovers=1)
        self.left_out(a[0] + bytes(600) + b[0] + bytes(600) + a[1] + b[1], leftovers=2)
        self.left_out(a[0] + bytes(600) + g.nvn1('vs', 1, n=0x500)[1], leftovers=1)
        self.left_out(a[0] + g.junk(1 << 20), leftovers=1)

    def test_ambiguous_areas_are_not_copied(self):
        ctl, code = g.nvn1('vs', 4, n=2048)
        d = (ctl * 42).ljust(263040 - 40 * len(code), b'\0') + code * 40
        self.assertEqual(len(d), 263040)
        tracemalloc.start()
        try:
            progs, short = shader_generic.generic_programs(d, '/ambiguous')
            peak = tracemalloc.get_traced_memory()[1]
        finally: tracemalloc.stop()
        self.assertFalse(progs)
        self.assertIsNotNone(short)
        self.assertLess(peak, 2 * len(d))

    def indexed(self, d, expect):
        for data in (d, zlib.compress(d)):
            with self.subTest(head=data[:16]):
                progs, short = shader_generic.generic_programs(data, '/a.bin')
                self.assertIsNone(short)
                self.assertEqual([v[2:] for v in progs], expect)
                _, keys, pairs, status = self.scan(data)
                self.assertEqual([v[2:4] for v in keys.values()], expect)
                self.assertEqual(pairs, {(shader_program.skey(*self.A), shader_program.skey(*self.P))} if len(expect) > 1 else set())
                self.assertEqual(status, {})

    def test_hbh1_offsets_are_relative_to_nxgl(self):
        self.indexed(hbh(self.A), [self.A])

    def test_loose_nvn_offsets_in_either_order(self):
        for first in (False, True):
            self.indexed(loose(self.A, first), [self.A])

    def test_glslcobj_keeps_the_two_slots_in_file_order(self):
        self.indexed(object_file(self.A, self.P), [self.P, self.A])
        # Both stage headers agree with their code but claim the same slot.
        self.left_out(replace(object_file(self.A, self.B), 29, 0))

    def test_primitive_offsets_select_the_two_stages(self):
        self.indexed(primitive(self.A, self.P), [self.A, self.P])

    def test_packed_table_does_not_give_the_vertex_code_to_the_pixel_control(self):
        a, p = self.A, self.P
        self.assertEqual(len(a[1]), len(p[1]))
        d = primitive(a, p, gap=0)
        for data in (d, zlib.compress(d)):
            _, keys, pairs, status = self.scan(data)
            self.assertEqual([v[2:4] for v in keys.values()], [a, p])
            self.assertEqual(pairs, {(shader_program.skey(*a), shader_program.skey(*p))})
            self.assertEqual(status, {})
        self.left_out(replace(d, 12, len(d) + 1))   # the table is damaged, the neighbours are still there
        self.left_out(replace(d, len(d) - len(p[1]) + 0x30, g.SPH1['vs']))

    def test_a_competing_exact_neighbour_cannot_override_an_index(self):
        a, b = self.A, self.B
        d = loose(a)
        end = 32 + len(a[0])
        self.left_out(d[:end] + b[1] + d[end + len(b[1]):])
        # When the table and the old layout agree, keep the original source and priority.
        for k in (end, (end + 255) & ~255):
            data = replace(d[:k] + a[1], 12, k)
            progs, short = shader_generic.generic_programs(data, '/aligned')
            self.assertEqual((progs, short), ([('/aligned#FOUND@0x20', 'vs', *a)], None))

    def cpk_member(self, data):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            path = Path(tmp) / 'a.cpk'
            path.write_bytes(shader_archives.CPK + bytes(12) + data)
            return scan_files.scan_file((str(path), path.name, [('a', 16, len(data), len(data))]))

    def test_nxgl_in_a_cpk_member(self):
        _, keys, pairs, extra = self.cpk_member(hbh(self.A))
        self.assertEqual(([v[2:4] for v in keys.values()], pairs, extra), ([self.A], set(), {}))

    def test_indexed_compute_requires_a_complete_padded_header(self):
        ctl, code = g.nvn1('cs', 7, n=0x120)
        self.indexed(loose((ctl, code)), [(ctl, code)])
        for prog in (g.nvn1('cs', 8), (ctl, replace(code, 0x30, 1)), (ctl, bytes(len(code)))):
            _, keys, pairs, status = self.cpk_member(hbh(prog))
            self.assertEqual((keys, pairs), ({}, set()))
            self.assertEqual(status[0], 'unreadable')
            self.assertIn('invalid HBH1 program', status[1])

    def test_cpk_ranges_and_loose_tables_share_their_limits(self):
        import cpk
        u = unmarked
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(cpk, 'read', side_effect=[hbh(self.A), hbh(self.B)]):
            path = Path(tmp) / 'a.cpk'
            path.write_bytes(shader_archives.CPK + bytes(12))
            with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(u, 'FILE_PROGRAMS', 1), u.search():
                one, two = [scan_files.scan_file((str(path), path.name, [(name,)])) for name in ('a', 'b')]
            self.assertEqual((set(one[1]), one[3]), (g.keys([self.A]), {}))
            self.assertEqual((two[1], two[3][0]), ({}, 'unreadable'))
            self.assertIn('budget', two[3][1])
        with mock.patch.object(u, 'SEARCH_PROGRAMS', 1), u.search():
            self.assertEqual(set(self.scan(loose(self.A))[1]), g.keys([self.A]))
            self.left_out(hbh(self.B))

    def test_table_inside_raw_deflate_and_the_generation_filter(self):
        a, p = self.A, self.P
        data = g.deflate(primitive(a, p))
        _, keys, pairs, extra = self.scan(data)
        self.assertEqual((set(keys), pairs, extra), (g.keys([a, p]), {(shader_program.skey(*a), shader_program.skey(*p))}, {}))
        with mock.patch.dict(os.environ, DM_SPLIT_NVN='2'):
            self.assertEqual(self.scan(data)[1:], ({}, set(), {}))
            self.assertEqual(self.scan(hbh(a))[1:], ({}, set(), {}))
            self.assertEqual(self.scan(hbh(a)[:-9])[1:], ({}, set(), {}))
            self.assertEqual(self.cpk_member(hbh(a))[1:], ({}, set(), {}))

    def test_offset_table_with_no_version_in_the_control(self):
        a = replace(self.A[0], 4, 0), self.A[1]
        self.assertEqual(set(self.scan(hbh(a))[1]), g.keys([a]))
        self.assertFalse(self.scan(a[1] + bytes(600) + a[0])[1])

    def test_already_read_aligned_record_keeps_its_label(self):
        ctl, code = self.A
        progs, short = shader_generic.generic_programs(code + bytes(5) + ctl, '/aligned')
        self.assertEqual((progs, short), ([('/aligned#FOUND@0x105', 'vs', ctl, code)], None))
        # New trials cannot infer a separation by rounding the position.
        packed = g.deflate(code + bytes(5) + ctl)
        self.left_out(packed)

    def test_index_cannot_reuse_an_exact_match(self):
        a, b = self.A, self.B
        d = struct.pack('<4I', len(b[0]), 16, len(a[1]), 16 + 2 * len(a[0]) + 600) + b[0] + bytes(600) + a[0] + a[1]
        self.left_out(d, [a], leftovers=1)

    def test_an_extra_control_prevents_an_indexed_claim(self):
        # Even a control without a version can belong to a table, so it must be accounted for.
        self.left_out(loose(self.A) + replace(self.B[0], 4, 0))

    def test_indexed_graphics_requires_an_unambiguous_program_header(self):
        ctl, code = self.A
        for word in (0x462, 0x481, 0x061):   # wrong type, other version, no explicit vertex slot
            with self.subTest(word=word):
                self.left_out(hbh((ctl, replace(code, 0x30, word))))

    def test_unrecognized_tables_leave_the_original_note(self):
        # No control at the offset, or no pair of stage offsets. There is no index to diagnose.
        self.left_out(replace(loose(self.A), 4, 0), leftovers=1)
        d = object_file(self.A, self.P)
        self.left_out(replace(d, 8, 0), leftovers=2)
        self.left_out(replace(d, 16, 0xffffffff), leftovers=2)

    def test_table_and_control_and_stage_must_agree(self):
        a, p = self.A, self.P
        for data, fields in (
            (hbh(a), ((0x24, 0x38), (0x28, 0xffffffff), (64, 0), (68, 2), (72, 16), (76, 0x110), (80, 40), (84, 0x870))),
            (loose(a), ((0, 0x860), (8, 0x110), (12, 0xffffffff))),
            (object_file(a, p), ((29, 0), (33, 0x110), (37, 0x860), (41, 0x20))),
            (primitive(a, p), ((4, 16), (8, 32), (12, 0xffffffff), (len(primitive(a, p)) - 0x100 + 0x30, g.SPH1['vs'])))):
            for at, v in fields:
                with self.subTest(head=data[:16], at=at): self.left_out(replace(data, at, v))
            self.left_out(data[:-9])
        for at, value in ((4, 3), (0x20, 0x890), (0x700, 0x101), (0x704, 0x108)):
            with self.subTest(control=at): self.left_out(hbh((replace(a[0], at, value), a[1])))
        for code in (bytes(256), replace(a[1], 0x30, 1 << 10), a[1][:0x34]):
            ctl = replace(a[0], 0x704, len(code))
            self.left_out(hbh((ctl, code)))

    def test_bad_index_does_not_escape_or_copy_its_sizes(self):
        for d, offsets in ((hbh(self.A), (0, 0x24, 0x28, 72, 76, 80, 84)), (primitive(self.A, self.P), range(0, 16, 4)),
                         (object_file(self.A, self.P), range(0, 24, 4)), (loose(self.A), range(0, 16, 4))):
            for n in range(min(len(d), 128)):
                self.assertFalse(shader_generic.generic_programs(d[:n], '/cut')[0])
            for off in offsets:
                self.assertFalse(shader_generic.generic_programs(replace(d, off, 0xffffffff), '/bad')[0])
        # The three offsets following the HBH1 magic are not index fields. Its offsets live at 0x24 and 0x28.
        for off in (4, 8, 12):
            self.assertEqual(g.found_keys(shader_generic.generic_programs(replace(hbh(self.A), off, 0xffffffff), '/a')[0]), g.keys([self.A]))


class AdjacentRawSplit(unittest.TestCase):
    def test_code_before_control_without_address_evidence(self):
        ctl, code = vs(1)
        for start in (0x20, 0x21):
            with self.subTest(start=start):
                data = bytes(start) + code + ctl
                expected = [(f'main#RAW@{start + len(code):#x}', 'vs', ctl, code)]
                self.assertEqual(shader_exefs.raw_shaders(data, 'main', set()), expected)

    def test_two_neighbors_are_ambiguous(self):
        ctl, code = vs(1)
        _, other = ps(2)
        data = bytes(0x21) + code + ctl + bytes(15) + other
        self.assertEqual(shader_exefs.raw_shaders(data, 'main', set()), [])

    def test_switch_2_programs_at_any_offset(self):
        a, b = nvn2('vs', 11), nvn2('ps', 12)
        data = bytes(0x21) + a[1] + a[0] + bytes(5) + b[1] + b[0] + bytes(0x40)
        with mock.patch.dict('os.environ', {'DM_SPLIT_NVN': '2'}):
            got = shader_exefs.raw_shaders(data, 'main', set())
            self.assertEqual([p[1:] for p in got], [('vs', *a), ('ps', *b)])
            self.assertEqual(shader_exefs.raw_shaders(data, 'main', {a[0], b[0]}), [])   # taken by another reader of main

    def test_both_generations_in_one_program(self):
        ctl, code = vs(1); two = nvn2('ps', 12)
        with mock.patch.dict('os.environ', {'DM_SPLIT_NVN': ''}):
            got = shader_exefs.raw_shaders(bytes(0x20) + code + ctl + bytes(0x100) + two[1] + two[0], 'main', set())
        self.assertCountEqual([p[1:] for p in got], [('vs', ctl, code), ('ps', *two)])


def sized(stage):
    ctl, code = stage
    return words(len(ctl)) + ctl + words(len(code)) + code


class Lengths(unittest.TestCase):
    def setUp(self):
        self.stage = g.nvn1('ps', 42)
        self.data = sized(self.stage)

    def exact(self, data, stage, path='objects.bin'):
        key = g.shader_program.skey(*stage)
        self.assertEqual(scan(data, rel=path), ({key: stage}, set(), {}, ''))

    def test_whole_program(self):
        for kind in ('vs', 'ps', 'gs', 'cs'):
            with self.subTest(kind=kind):
                stage = g.nvn1(kind, 12, n=0x200)
                self.exact(sized(stage), stage, 'shader.ncso')
                self.exact(sized(stage), stage)
                self.exact(zlib.compress(sized(stage)), stage)
        self.assertEqual(scan(self.data, '2'), ({}, set(), {}, ''))

    def test_declared_control_suffix(self):
        for extra in (4, 24):
            stage = g.nvn1('vs', 17, extra=extra)
            self.exact(sized(stage), stage)

    def test_invalid(self):
        ctl, code = self.stage
        at = len(ctl) + 4
        for bad in (self.data[:-1], self.data + b'\0', self.data[:at], self.data[:at + 2],
                    words(0xffffffff) + self.data[4:], words(len(ctl) - 4) + self.data[4:],
                    self.data[:at] + words(0xffffffff) + code, self.data[:at] + words(len(code) - 4) + code,
                    sized((ctl, bytes(len(code)))), sized((ctl, code + code)),
                    sized((ctl + bytes(4), code))):
            with self.subTest(size=len(bad), last=bad[-6:]):
                found, pairs, _, log = scan(bad)
                self.assertFalse(found or pairs)
                self.assertEqual(log.count('[RED]'), 1, log)
                self.assertIn('/objects.bin', log)

    def test_independent_adjacent_layout(self):
        ctl, code = self.stage
        self.exact(words(len(ctl)) + ctl + code, self.stage)
        self.exact(b'name' + ctl + code, self.stage)
        self.exact(ctl + code, self.stage)
        for n in (0x760, 0x884, 0x900, 0x1000, 0x4100):
            with self.subTest(n=n):
                self.exact(words(n) + ctl + code, self.stage)


if __name__ == '__main__':
    unittest.main()
