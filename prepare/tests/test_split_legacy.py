"""Older controls keep their own section lengths but have a zero version word."""
import struct
import unittest
import zlib

from test_split_apart import replace
from test_split_pieces import block, chunks, deflate, g, scan, words
from test_split_tgp import archive, member


def stage(kind, tag, n=256, own=2176):
    ctl, code = g.nvn1(kind, tag, n, own)
    return replace(ctl, 4, 0), code


def packed(a, b):
    data = bytearray(words(2, 4) + bytes(16) + b'obj\0')
    for slot, (ctl, code) in enumerate((a, b)):
        at = len(data)
        struct.pack_into('<Q', data, 8 + slot * 8, at)
        data += words(slot, len(code), len(ctl), at + 16 + len(code)) + code + ctl
    return bytes(data)


class Legacy(unittest.TestCase):
    vertex = stage('vs', 12)
    pixel = stage('ps', 14)

    def exact(self, data, stages, indexed=False):
        found, pairs, extra, log = scan(data)
        keys = [g.shader_program.skey(*s) for s in stages]
        self.assertEqual(list(found.items()), list(zip(keys, stages)), log)
        self.assertEqual(pairs, {tuple(keys)} if indexed else set())
        self.assertEqual((extra, log), ({}, ''))

    def reject(self, data):
        found, pairs, _, log = scan(data)
        self.assertFalse(found or pairs)
        self.assertEqual(log.count('[RED]'), 1, log)
        self.assertIn('objects.bin', log)

    def test_adjacent_in_either_order(self):
        for kind, n in (('vs', 192), ('gs', 384), ('ps', 256), ('cs', 512)):
            a = stage(kind, 43, n, 2128)
            for body in (a[0] + a[1], a[1] + a[0]):
                with self.subTest(kind=kind, start=body[:4]):
                    self.exact(b'prefix!' + body + b'other', [a])
                    self.exact(zlib.compress(body), [a])
                    self.assertEqual(scan(body, '2'), ({}, set(), {}, ''))

    def test_neighbours_in_file_order_and_only_explicit_pairs(self):
        v, p = self.vertex, self.pixel
        self.exact(b''.join(v) + b'unrelated' + b''.join(p), [v, p])
        self.exact(packed(v, p), [v, p], indexed=True)
        self.reject(replace(packed(v, p), 28, 1))

    def test_control_first_across_pieces(self):
        raw = b''.join(self.pixel)
        for encode, layout in ((zlib.compress, 'size'), (g.zstd.compress, 'both'),
                               (block, 'both'), (deflate, 'table'), (bytes, 'table')):
            for cut in (2, 42, 750, len(self.pixel[0]), len(raw) - 12):
                with self.subTest(encode=encode, cut=cut):
                    data = chunks([raw[:cut], raw[cut:]], encode, layout)
                    self.exact(data, [self.pixel])
                    self.assertEqual(scan(data, '2'), ({}, set(), {}, ''))

    def test_split_control_needs_the_whole_program(self):
        ctl, code = self.pixel
        for body in (code[:-1], replace(code, 0x30, 0x1402)):
            self.reject(chunks([ctl[:42], ctl[42:] + body], zlib.compress, 'size'))
        other, _ = g.nvn1('ps', 23)
        found, pairs, extra, log = scan(chunks([ctl, code + other], zlib.compress, 'size'))
        self.assertEqual(found, {g.shader_program.skey(other, code): (other, code)})
        self.assertFalse(pairs or extra)
        self.assertEqual(log.count('[RED]'), 1, log)

    def test_split_damage_only_warns_for_the_selected_generation(self):
        ctl, code = self.pixel
        for parts in ([ctl[:42], ctl[42:] + bytes(len(code))], [ctl[:750], b'end']):
            with self.subTest(size=len(parts[0])):
                data = chunks(parts, zlib.compress, 'size')
                self.reject(data)
                self.assertEqual(scan(data, '2'), ({}, set(), {}, ''))

    def test_member_controls_without_a_version(self):
        stages = [self.vertex, self.pixel, stage('ps', 16)]
        keys = [g.shader_program.skey(*s) for s in stages]
        raw = member(stages)
        for name, data in (('scene.nhshd', raw), ('scene.arc', archive([(b'path/a.nhshd', raw)]))):
            with self.subTest(name=name):
                found, links, extra, log = scan(data, rel=name)
                self.assertEqual(list(found.items()), list(zip(keys, stages)), log)
                self.assertEqual(links, {(keys[0], k) for k in keys[1:]})
                self.assertEqual((extra, log), ({}, ''))
                self.assertEqual(scan(data, '2', name), ({}, set(), {}, ''))

    def test_member_still_requires_a_complete_program_header(self):
        ctl, code = self.pixel
        for bad in (replace(code, 0x30, 0x1401), replace(code, 0x30, 0x1461),
                    code[:-1], code + bytes(1)):
            with self.subTest(size=len(bad), header=bad[0x30:0x34]):
                self.reject(archive([(b'a.nhshd', member([self.vertex, (ctl, bad)]))]))

    def test_disputed_area_and_control_array(self):
        (a, b), (c, d) = self.vertex, self.pixel
        for raw in (b + a + d, a + b + c, a + c + b + d, a + b'\0' + b):
            with self.subTest(head=raw[:4], size=len(raw)): self.reject(raw)

    def test_control_and_code_must_agree(self):
        a, b = self.pixel
        for raw in (a + b[:-1], a + replace(b, 0x30, 0x1461), a + replace(b, 0x30, 0x1402),
                    replace(a, 0x700, 1) + b, replace(a, 0x700, len(b) + 1) + b):
            with self.subTest(size=len(raw)): self.reject(raw)
        ctl, code = stage('cs', 9, 512)
        self.reject(ctl + replace(code, 0x40, 1))
        self.reject(ctl + bytes(len(code)))
        self.reject(replace(ctl, 0x748, 0) + code)

    def test_ordinary_claim_wins(self):
        a, b = self.vertex
        other = g.nvn1('vs', 22)
        self.exact(a + b + other[0], [(other[0], b)])
