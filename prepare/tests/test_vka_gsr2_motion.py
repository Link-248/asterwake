"""Check the velocity read of the two GSR2 conversion shaders shipped with the host."""
from pathlib import Path
import re
import shutil
import struct
import subprocess
import unittest

if __package__:
    from . import spv_mesh_run as spv
else:
    import spv_mesh_run as spv


class MotionRead(Exception):
    """The conversion's read from binding 2."""


class Conversion(spv.Lane):
    def gv(self, vid):
        if self.mod.gvars[vid][1] == 'PushConstant':
            return spv.Ptr('push', vid, ())
        return super().gv(vid)

    def load(self, p, tid):
        if p.mem == 'in':
            return (*self.at, 0)
        if p.mem == 'push':
            return self.constants[p.path[0]]
        return super().load(p, tid)

    def exec(self, op, a):
        if op == 'OpAny':
            return any(self.v(a[1]))
        if op == 'OpImage':
            return self.v(a[1])
        if op == 'OpExtInst' and a[2] == 'SClamp':
            return tuple(max(y, min(spv.s32(x), z)) for x, y, z in zip(*map(self.v, a[3:])))
        if op == 'OpImageFetch':
            if ['Binding', '2'] in self.mod.deco[self.v(a[1])[1]]:
                raise MotionRead(self.v(a[2]))
            return (0, 0, 0, 0)
        return super().exec(op, a)

    def motion(self, at, render, grid, base):
        self.at = at
        self.constants = {0: tuple(map(spv.f2b, render)), 10: (3, 5), 11: base,
                          12: tuple(spv.f2b(o / i) for o, i in zip(grid, render))}
        try:
            list(self.run())
        except MotionRead as read:
            return read.args[0]


@unittest.skipUnless(shutil.which('spirv-dis'), 'requires spirv-dis')
class MotionGrid(unittest.TestCase):
    def test_motion_texel(self):
        source = Path(__file__).resolve().parents[2] / 'runtime/vulkan/gsr2/vka_gsr2_spv.h'
        render, base = (13, 6), (4, 9)
        for suffix, grid in [('', render), ('_output', (26, 12)), ('_output', (41, 17))]:
            words = source.read_text().split('vka_gsr2_convert' + suffix + '[] = {')[1].split('}')[0]
            data = b''.join(struct.pack('<I', int(x, 16)) for x in re.findall(r'0x[0-9a-f]+', words))
            text = subprocess.check_output(['spirv-dis', '--raw-id', '-'], input=data)
            lane = Conversion(spv.Env(spv.Module(text.decode()), 0, 0, {}, {}), 0)
            for y in range(render[1]):
                for x in range(render[0]):
                    at = x, y
                    want = tuple(b + (2 * p + 1) * o // (2 * i) for p, b, o, i in zip(at, base, grid, render))
                    self.assertEqual(lane.motion(at, render, grid, base), want)
            self.assertIsNone(lane.motion(render, render, grid, base))
