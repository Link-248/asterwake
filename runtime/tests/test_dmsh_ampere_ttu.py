#!/usr/bin/env python3
"""Ampere's ray instructions (TTUOPEN, TTUST, TTUGO, TTULD; InstEmitAmpereTtu.cs, RayQuery.cs) in compute programs made here, no game code. The encoders are nxnative 319ec4b's
(MIT). The structure's address comes from c0[0x900 + 8 * slot] and the host's structure from the link in its header, so no binding is added. t_vk_nvn's group "rays" runs
trace() against real structures (--header writes it). Needs DMSH_TEST_XLATE, spirv-val and spirv-dis."""
import ast, json, os, shutil, struct, subprocess, sys, tempfile, unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
PT, RZ = 7, 255
NO_BARRIER = 7 << 46 | 7 << 49


def enc(op, rd=0, ra=0, rb=0, rc=0, lo=0, hi=0): return struct.pack('<QQ', op | PT << 12 | rd << 16 | ra << 24 | rb << 32 | lo, rc | NO_BARRIER | hi)
def mov(rd, v): return enc(0x802, rd, lo=(v & 0xffffffff) << 32, hi=0xf << 8)
def ldc(rd, offset, size=5): return enc(0xb82, rd, RZ, lo=offset << 38, hi=size << 9)                        # LDC Rd, c0[offset]; size 5: 64 bits
def ldg(rd, ra, offset, size=6): return enc(0x381, rd, ra, lo=offset << 40, hi=size << 9 | 1 << 8)           # LDG.E Rd, [Ra + offset]; size 6: 128 bits
def stg(ra, rb, offset, size=6): return enc(0x386, 0, ra, rb, lo=offset << 40, hi=size << 9 | 1 << 8)
def ttust(slot, rc, rb): return enc(0x3d1, rb=rb, rc=rc, lo=slot << 40)                                      # the four words Rc, Rc + 1, Rb, Rb + 1
def ttuld(slot, rd, rc, close=0): return enc(0x3d2, rd, rc=rc, lo=slot << 40, hi=close << 10)
OPEN, MACRO, GO, WARPSYNC, EXIT = enc(0x3d0), enc(0x9d4, lo=6 << 32), enc(0x3d3), enc(0x348, rb=10), enc(0x94d, hi=PT << 23)
LAYOUT = [0, 1, 0, 0x28, 0, 0, 0, 0, 0, 1]   # one storage buffer at 0x10, one structure at 0x20


def trace():
    """Storage buffer 0. In: 0x80 flags and masks, 0x90 origin and tmin, 0xa0 direction and tmax, 0xb0 the triangle's states, 0xc0 tmax for going on, 0xc8 a triangle's handle.
    Out: 0 the hit (0x300), 0x10 its instance (0x320), 0x18 whether there is more (0x380), 0x20 and 0x30 the same after going on, 0x40 to 0x64 the corners behind the handle"""
    ray = ttust(0x000, 12, 14) + ttust(0x040, 16, 18) + ttust(0x050, 20, 22) + ttust(0x080, 24, 26)
    get = lambda at: ttuld(0x300, 32, 34) + ttuld(0x320, 36, RZ) + ttuld(0x380, 38, RZ, 1) + stg(2, 32, at) + stg(2, 36, at + 16)
    go_on = OPEN + mov(22, 0xbf800000) + ldg(23, 2, 0xc0, 4) + ttust(0x050, 20, 22) + ttust(0x100, 38, RZ) + GO + get(0x20)
    corners = ldg(44, 2, 0xc8, 5) + OPEN + ttust(0x280, 44, RZ) + GO + ttuld(0x340, 48, 50) + ttuld(0x350, 52, 54) + ttuld(0x360, 56, RZ, 1) + stg(2, 48, 0x40) + stg(2, 52, 0x50) + stg(2, 56, 0x60, 4)
    return (ldc(2, 0x10) + ldc(4, 0x20) + mov(10, -1) + WARPSYNC + ldg(12, 2, 0x80) + ldg(16, 2, 0x90) + ldg(20, 2, 0xa0) + ldg(24, 2, 0xb0)
            + OPEN + MACRO + ray + ttust(0x200, 4, 14) + GO + get(0) + go_on + corners + EXIT)


def plain(): return ldc(2, 0x10) + ldg(12, 2, 0x80) + stg(2, 12, 0) + EXIT


def translate(program, layout):
    with tempfile.TemporaryDirectory(prefix='ttu_') as d:
        Path(d, 'k.bin').write_bytes(program)
        job = dict(key='k', stage='cs', arch='sm86', code=d + '/k.bin', tex={}, img={}, attr={}, fout={}, local=[1, 1, 1], debug=False, reduced=True, nvn2_cs=layout, subgroup_size=64, ssbo_align=64, gs_passthrough=False)
        Path(d, 'jobs.json').write_text(json.dumps([job])); r = subprocess.run([os.environ['DMSH_TEST_XLATE'], d + '/jobs.json', d], capture_output=True, text=True)
        assert not r.returncode, r.stdout + r.stderr
        return Path(d, 'k.spv').read_bytes(), json.loads(Path(d, 'k.res.json').read_text())


def disassemble(spv):
    v = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', '-'], input=spv, capture_output=True); assert not v.returncode, v.stderr.decode()
    return subprocess.run(['spirv-dis', '--raw-id', '-'], input=spv, capture_output=True, check=True).stdout.decode()


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE') and shutil.which('spirv-val') and shutil.which('spirv-dis'), 'set DMSH_TEST_XLATE; needs spirv-val and spirv-dis')
class Rays(unittest.TestCase):
    def test_a_traced_ray_is_a_valid_ray_query_without_a_binding(self):
        spv, res = translate(trace(), LAYOUT); dis = disassemble(spv)
        for op in ('OpCapability RayQueryKHR', 'OpConvertUToAccelerationStructureKHR', 'OpRayQueryInitializeKHR', 'OpRayQueryProceedKHR', 'OpRayQueryConfirmIntersectionKHR'): self.assertIn(op, dis)
        self.assertNotIn('ccelerationStructure', json.dumps(res)); self.assertNotIn('OpTypePointer UniformConstant', dis)

    def test_a_program_without_rays_asks_for_nothing_new(self):
        dis = disassemble(translate(plain(), LAYOUT)[0])
        for word in ('RayQuery', 'ray_query', 'AccelerationStructure'): self.assertNotIn(word, dis)

    def test_an_unknown_slot_is_refused(self):
        with self.assertRaises(AssertionError): translate(OPEN + ttust(0x777, 4, 14) + GO + EXIT, LAYOUT)


class Jobs(unittest.TestCase):
    def job(self, name, images, structures):   # the translator's job for an NVN2 shader with these counts in its control section
        tools = Path(__file__).resolve().parents[2] / 'prepare/shaders'; import dmsh_ampere, shader_job
        ctl = bytearray(0xc0); struct.pack_into('<II', ctl, 0, dmsh_ampere.CTL_MAGIC, dmsh_ampere.CTL_VERSION); struct.pack_into('<I', ctl, 0x38, 16); struct.pack_into('<II', ctl, 0x40, 16, 16)
        ctl[0xb2], ctl[0xb6], ctl[0xb7] = 1, images, structures; struct.pack_into('<H', ctl, 0xba, 0x28)
        with tempfile.TemporaryDirectory() as d: return shader_job.job_for('k', name, bytes(0x38) + EXIT + ctl, d, {})[0]

    def test_only_a_program_with_structures_names_them(self):
        self.assertEqual(self.job('cs_k', 2, 1)['nvn2_cs'], [0, 1, 0, 0x28, 0, 0, 0, 0, 2, 1])
        self.assertEqual(self.job('cs_k', 2, 0)['nvn2_cs'], [0, 1, 0, 0x28, 0, 0, 0, 0]); self.assertNotIn('stage_bank', self.job('cs_k', 2, 0))
        self.assertEqual(self.job('ps_k', 2, 0)['stage_bank'], 29); self.assertNotIn('nvn2_cs', self.job('ps_k', 2, 0))


if __name__ == '__main__':
    if sys.argv[1:2] == ['--header']:   # for t_vk_nvn_rays.h
        spv = translate(trace(), LAYOUT)[0]; disassemble(spv)
        Path(sys.argv[2]).write_text('static const uint32_t spv_ray[] = {' + ','.join(map(hex, struct.unpack(f'<{len(spv) // 4}I', spv))) + '};\n'); sys.exit()
    unittest.main()
