"""Shaders the host saved (DM_NVN_SHDUMP) enter the split through nvn_dumps. Synthetic bytes only."""
import contextlib
import io
import struct
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/fuzz'))
import fuzzlib
fuzzlib.import_shader_split()
import shader_glslc, shader_key, shader_program


def nvn2(stage=5, code=bytes(0x100)):
    """An NVN2 control section (0xd8 bytes: magic, version 0xc9, +0x40 c1 start, +0x44 code length, +0x56 stage, +0x58 thread group) and its code area"""
    ctl = bytearray(0xd8); ctl[:8] = shader_key.CTL_MAGIC + b'\xc9\0\0\0'
    struct.pack_into('<2I', ctl, 0x40, len(code), len(code)); ctl[0x56] = stage; struct.pack_into('<3I', ctl, 0x58, 32, 1, 1)
    return bytes(ctl), code


class NvnDumps(unittest.TestCase):
    def dumps(self, files):
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()) as log:
            for name, data in files.items(): (Path(t) / name).write_bytes(data)
            return shader_glslc.nvn_dumps(t), log.getvalue()

    def test_saved_shader_is_taken_under_its_key(self):
        ctl, code = nvn2(); k = shader_program.skey(ctl, code)
        out, log = self.dumps({k + '.ctl': ctl + bytes(0x880 - 0xd8), k + '.code': code})   # the host's copy is longer than the section
        self.assertEqual([(w, s, c, k2) for w, s, c, k2 in out], [(f'/nvn_shdump/{k}', 'cs', ctl, code)])
        self.assertNotIn('[RED]', log)

    def test_short_section_and_wrong_name_are_left_out(self):
        ctl, code = nvn2(); k = shader_program.skey(ctl, code)
        out, log = self.dumps({k + '.ctl': ctl[:0x48], k + '.code': code, '0123456789abcdef.ctl': ctl, '0123456789abcdef.code': code})
        self.assertEqual(out, [])
        self.assertIn('less than 0xd8 bytes', log); self.assertIn('do not hash to the file name', log)

    def test_program_of_an_unseen_start(self):
        """hle_glslc.c dm_glslc_save_program's file: each stage under its key, a program of several stages paired, a GLSLC output left to its own reader"""
        def saved(*stages):
            d = bytearray(0x48); d[:8] = b'\x91\x68\x86\x19NVNP'; struct.pack_into('<I', d, 8, len(stages))
            for i, (ctl, code) in enumerate(stages):
                struct.pack_into('<2I', d, 0xc + 8 * i, len(ctl), len(code)); d += ctl + code
            struct.pack_into('<I', d, 0x44, len(d)); return bytes(d)
        ctl, code = nvn2()
        self.assertEqual(shader_glslc.saved_program(saved((ctl, code)), '/glslc_capture/a'), [('/glslc_capture/a#GLSLC@0x0', 'cs', ctl, code)])
        self.assertIsNone(shader_glslc.saved_program(b'\x91\x68\x86\x19' + bytes(0x60), '/a'))
        with contextlib.redirect_stdout(io.StringIO()) as log:
            self.assertEqual(shader_glslc.saved_program(saved((ctl, code))[:-4], '/a'), [])
        self.assertIn('cut short', log.getvalue())
        stages = [(c, bytes(k)) for c, k in (nvn2(1), nvn2(2))]
        with unittest.mock.patch.object(shader_glslc, 'check', lambda *a: None), unittest.mock.patch.object(shader_glslc, 'glslc_stage', lambda c, k: {1: 'ps', 2: 'vs'}[c[0x56]]):
            two = shader_glslc.saved_program(saved(*stages), '/b')
        self.assertEqual(shader_program.var_pairs(two), {(shader_program.skey(*stages[1]), shader_program.skey(*stages[0]))})

    def test_no_folder(self):
        self.assertEqual(self.dumps({})[0], [])
        self.assertEqual(shader_glslc.nvn_dumps('/nonexistent/nvn_shdump'), [])


class TaskMesh(unittest.TestCase):
    """NVN2 task / mesh programs: their stage from control +0x56 (their SPH says vertex), their translator layout, the per-primitive values from the second header (checked against the paired pixel shader)"""
    def mesh(self):
        code = bytearray(0x100); code[0:4] = struct.pack('<I', 0x461)   # an SPH (at the code area's start in NVN2) that says vertex
        code[0x35] = 0xf0; code[0x36] = 0x03                                    # position x y z w, generic 0 components x y
        code[0x80:0x84] = struct.pack('<I', 0x1061); code[0x80 + 0x36] = 0x10    # the per-primitive header at +0x80: generic 1 x
        ctl, code = nvn2(7, bytes(code))
        ctl = bytearray(ctl); struct.pack_into('<HH', ctl, 0x58, 32, 256); struct.pack_into('<HH', ctl, 0x60, 128, 64); struct.pack_into('<I', ctl, 0x64, 0x80)
        ctl[0x5f] = 3   # triangles
        return bytes(ctl), code

    def test_mesh_primitive_id(self):
        ctl, code = self.mesh()
        code = bytearray(code)
        code[0x80 + 0x35] = 1
        def layout():
            return shader_program.mesh_facts('m', 'ms', ctl, bytes(code), {}, set()).get('mesh')
        self.assertEqual(layout(), [128, 64, 256, 0, 1, 2, 3, 4, 5, -1, -4, 8])
        code[0x80 + 0x36] = 0
        self.assertEqual(layout()[-2:], [-1, -4])
        with contextlib.redirect_stdout(io.StringIO()):
            for bit in (2, 4, 8):
                code[0x80 + 0x35] = 1 | bit
                self.assertIsNone(layout())

    def test_clip_distance_plane(self):   # clip distance 0 (byte 0x48 bit 0) after the generics, at a location nobody uses, as in Yoshi and the Mysterious Book
        ctl, code = self.mesh(); code = bytearray(code); code[0x48] = 0x01
        ps = bytearray(0x100); ps[0x19] = 0x01; ps[0x1a] = 0x02   # reads generic 1 x flat, generic 2 x (written by neither: padded)
        keys = {'p': ('/a', 'ps', b'', bytes(ps))}
        def layout(keys=keys):
            with contextlib.redirect_stdout(io.StringIO()) as log:
                return shader_program.mesh_facts('m', 'ms', ctl, bytes(code), keys, {('m', k, 'mesh') for k in keys}).get('mesh'), log.getvalue()
        mesh, log = layout()
        self.assertEqual(mesh, [128, 64, 256, 0, 1, 2, 3, 4, 5, 4 + 4 * 3, -1, 8, -2, 2]); self.assertIn('clip distance 0 not applied', log)
        code[0x48] = 0x03; code[0x80 + 0x35] = 1   # two of them share the location; PrimitiveId keeps its plane
        self.assertEqual(layout()[0], [128, 64, 256, 0, 1, 2, 3, 4, 5, 16, 17, -1, -4, 8, -2, 2])
        code[0x36 + 15] = 0x01; mesh, log = layout()   # generic 30: 31 is free, and lower ones for PrimitiveId
        self.assertIn(4 + 4 * 31, mesh)
        code[0x36:0x46] = b'\x11' * 15 + b'\x01'; mesh, log = layout({})   # generics 0 to 30 used: 31 for the clip leaves none for PrimitiveId
        self.assertIsNone(mesh); self.assertIn('find no free generic location', log)
        code[0x80 + 0x35] = 0; self.assertIsNotNone(layout({})[0])
        code[0x36 + 15] = 0x11; self.assertIsNone(layout({})[0])   # generic 31 used too
        code[0x36:0x46] = b'\x03' + bytes(15); code[0x46] = 0x01; mesh, log = layout()   # colours stay refused, and the bytes are named
        self.assertIsNone(mesh); self.assertIn('0x46..0x4f 01000300000000000000', log)

    def test_points(self):   # a points program (control +0x5f = 1) with the point size (byte 0x35 bit 3) before position, as Ocarina of Time's 28f82c129deea140
        ctl, code = self.mesh(); ctl, code = bytearray(ctl), bytearray(code)
        ctl[0x5f] = 1; code[0x35] = 0xf8; code[0x36] = 0; struct.pack_into('<I', ctl, 0x64, 0)
        f = shader_program.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set())
        self.assertEqual((f['mesh'], f['mesh_topology']), ([128, 64, 256, 132, 0, 1, 2, 3], 1))
        ctl[0x5f] = 3; self.assertNotIn('mesh_topology', shader_program.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set()))   # triangles, the default, are not written
        with contextlib.redirect_stdout(io.StringIO()) as log:
            ctl[0x5f] = 2; self.assertNotIn('mesh', shader_program.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set()))
        self.assertIn('neither points (1) nor triangles (3)', log.getvalue())

    def test_stage_byte(self):
        ctl, code = self.mesh()
        self.assertEqual(shader_program.nvn2_stage(ctl, code), 'ms')
        self.assertEqual(shader_program.nvn2_stage(nvn2(6)[0], code), 'ts')
        self.assertEqual(shader_program.nvn2_stage(nvn2(0)[0], code), 'vs')

    def test_mesh_partners_can_read_different_components(self):
        ctl, code = self.mesh()
        code = bytearray(code)
        def check(outputs, first, second):
            code[0x80 + 0x36] = outputs
            keys = {k: ('/a', 'ps', b'', bytes(0x18) + bytes([0x06, mask]) + bytes(30))
                    for k, mask in [('p', first), ('q', second)]}
            with contextlib.redirect_stdout(io.StringIO()) as log:
                f = shader_program.mesh_facts('m', 'ms', ctl, bytes(code), keys, {('m', k, 'mesh') for k in keys})
            return f['mesh'], log.getvalue()

        # Both partners read xyz flat. Only one reads w. Unused outputs retain their plane.
        layout = [128, 64, 256, 0, 1, 2, 3, 4, 5, -1, 8, 9, 10, 11]
        self.assertEqual(check(0xf0, 0x15, 0x55), (layout, ''))
        self.assertEqual(check(0xf0, 0x15, 0x15), (layout, ''))
        for outputs, first, second, expected in [(0x70, 0x15, 0x55, layout[:-1]),   # w missing
                                                  (0xf0, 0x55, 0x95, layout)]:       # w interpolated
            mesh, log = check(outputs, first, second)
            self.assertEqual(mesh, expected)
            self.assertIn('[RED] mesh program m', log)
            self.assertIn('pixel shader q', log)
            self.assertIn('[11]', log)

    def test_layout_and_per_primitive_values(self):
        ctl, code = self.mesh()
        ps = bytearray(0x100); ps[0x18] = 0x02 | 0x04   # generic 0: x perspective (2), y flat (1)
        ps[0x19] = 0x01                                   # generic 1: x flat
        ps[0x1a] = 0x02                                   # generic 2: x perspective, written by neither
        keys = {'m': ('/a', 'ms', ctl, code), 'p': ('/a', 'ps', b'', bytes(ps))}
        f = shader_program.mesh_facts('m', 'ms', ctl, code, keys, {('m', 'p', 'mesh')})
        # planes 0-3 position, 4 / 5 generic 0 x y; generic 0 y is written per vertex, so only generic 1 x is per primitive; generic 2 is padded
        self.assertEqual(f, {'local': [32, 1, 1], 'shared': 0, 'mesh': [128, 64, 256, 0, 1, 2, 3, 4, 5, -1, 8, -2, 2], 'pair': ['p']})
        with contextlib.redirect_stdout(io.StringIO()) as log:   # a pixel shader whose flat inputs are not the second header's values: a red line, the header's layout kept
            ps[0x19] = 0x02; g = shader_program.mesh_facts('m', 'ms', ctl, code, {**keys, 'p': ('/a', 'ps', b'', bytes(ps))}, {('m', 'p', 'mesh')})
        self.assertIn('[RED] mesh program m', log.getvalue()); self.assertEqual(g['mesh'][:11], f['mesh'][:11])
        t = shader_program.mesh_facts('t', 'ts', nvn2(6)[0], code, keys, {('t', 'm', 'task')})
        self.assertEqual(t['mesh'], [0, 0, 0]); self.assertEqual(t['pair'], ['m'])


if __name__ == '__main__':
    unittest.main()
