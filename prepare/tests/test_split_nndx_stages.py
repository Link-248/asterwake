"""One stage named by the NNDX directory, with the graphics header at the generation's offset."""
import struct
import unittest

import split_samples as g
from split_samples import scan, words
from shader_objects import nndx_shader


def obj(tag, ctl, code):
    head = bytearray(160)
    head[:16] = b'NNDXDHSC' + words(1, tag)
    struct.pack_into('<4I', head, 0x48, len(head), len(code), len(head) + len(code) + 16, len(ctl))
    return bytes(head) + code + bytes(16) + ctl + b'metadata'


class NndxStages(unittest.TestCase):
    def test_nvn2_graphics(self):
        for tag, st, sph in [(1, 'vs', 0x461), (2, 'ps', 0x1462), (3, 'gs', 0x1061), (2, 'ps', 0x1482)]:
            ctl, code = g.nvn2('vs', 64 + tag, 256, 224)
            code = words(sph) + code[4:]
            data = obj(tag, ctl, code)
            with self.subTest(tag=tag, sph=sph):
                self.assertEqual(nndx_shader(data, 'stage'), ('stage#NNDX', st, ctl, code))
                self.assertEqual(scan(data, '2'), ({g.shader_program.skey(ctl, code): (ctl, code)}, set(), {}, ''))

    def test_code_header_at_wrong_offset_or_wrong_slot(self):
        ctl, code = g.nvn2('ps', 40)
        for tag, body in [(1, code), (3, code), (2, bytes(48) + code[:-48]), (2, words(0x1461) + code[4:])]:
            with self.subTest(tag=tag), self.assertRaisesRegex(SystemExit, 'stage.dat'):
                nndx_shader(obj(tag, ctl, body), 'stage.dat')

    def test_existing_generation_and_compute(self):
        for ctl, code in (g.nvn1('ps', 16), g.nvn2('cs', 42)):
            st = g.shader_program.glslc_stage(ctl, code)
            self.assertEqual(nndx_shader(obj(2 if st == 'ps' else 6, ctl, code), 'stage'),
                             ('stage#NNDX', st, ctl, code))
