"""Mesh draws through compute (runtime/vulkan/vka_memu*.c; docs/reference/rendering.md "Mesh draws through compute"): the generated headers are what their sources give
(the helper passes' SPIR-V from memu/*.comp, the test fixtures from runtime/tests/memu/*.spvasm; skipped without glslangValidator / spirv-as), the record words the C header and
the GLSL passes share are one set, and the switches are documented. The SPIR-V conversion itself is checked by runtime/tests t_android_memu."""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
import unittest
from tools.parts import take, whole

REPO = Path(__file__).resolve().parents[2]
VKA = REPO / 'runtime/vulkan'


class Memu(unittest.TestCase):
    def regen(self, script, out):
        with tempfile.TemporaryDirectory() as td:
            copy = Path(td) / 'before.h'
            shutil.copy(out, copy)
            try:
                subprocess.run([sys.executable, str(script)], check=True, capture_output=True)
                self.assertEqual(out.read_text(), copy.read_text(), '%s is not what %s makes: run it and commit the header' % (out.name, script.name))
            finally:
                shutil.copy(copy, out)

    @unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs glslangValidator and spirv-val')
    def test_helper_header_current(self):
        self.regen(VKA / 'memu/spv.py', VKA / 'vka_memu_helpers_spv.h')

    @unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'needs spirv-as and spirv-val')
    def test_fixture_header_current(self):
        self.regen(REPO / 'runtime/tests/memu/gen.py', REPO / 'runtime/tests/memu/memu_fixtures.h')

    def test_record_words(self):
        # Every record word has its own index below the record size, and the GLSL passes use only names the header defines
        abi = dict(re.findall(r'^#define (VKA_MEMU_\w+) (\d+)', (VKA / 'vka_memu_abi.h').read_text(), re.M))
        words = {k: int(v) for k, v in abi.items() if k.startswith('VKA_MEMU_R_')}
        size = int(abi['VKA_MEMU_REC_WORDS'])
        spans = {'VKA_MEMU_R_TASK_X': 3, 'VKA_MEMU_R_MESH_X': 3, 'VKA_MEMU_R_DRAW': 5, 'VKA_MEMU_R_MESH_XA': 3}
        # (the dispatch arguments Turnip loads as constants straight from the record: each at a 16-byte boundary of it, the record a multiple of 16 bytes)
        for k in ('VKA_MEMU_R_TASK_X', 'VKA_MEMU_R_MESH_XA'):
            self.assertEqual(words[k] * 4 % 16, 0, k)
        self.assertEqual(size * 4 % 16, 0)
        taken = {}
        for k, v in words.items():
            for w in range(v, v + spans.get(k, 1)):
                self.assertLess(w, size, k)
                self.assertNotIn(w, taken, '%s overlaps %s' % (k, taken.get(w)))
                taken[w] = k
        for src in (VKA / 'memu').glob('*'):
            if src.suffix in ('.comp', '.glsl'):
                for name in re.findall(r'VKA_MEMU_\w+', src.read_text()):
                    self.assertIn(name, abi, '%s uses %s' % (src.name, name))

    @unittest.skipUnless(shutil.which('c++'), 'needs a C++ compiler')
    def test_bad_count_leaves_the_others_room(self):
        # memu_common.glsl's place and memu_setup.comp's body as C++, on one batch: good draws around counts that are none (Adreno 850, Qualcomm's driver)
        common = (VKA / 'memu/memu_common.glsl').read_text()
        body = common[common.index('// words arena words'):]
        setup = (VKA / 'memu/memu_setup.comp').read_text()
        setup = setup[setup.index('void main()'):].replace('void main()', 'void setup(uint id)').replace('gl_GlobalInvocationID.x', 'id')
        code = f"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include "{VKA / 'vka_memu_abi.h'}"
using std::min; using std::max; typedef unsigned uint;
static uint r[8 * VKA_MEMU_REC_WORDS + 256], ctl[16]; static struct {{ uint first, n, cap, most; }} pc;
static uint atomicAdd(uint &w, uint v) {{ uint o = w; w += v; return o; }}
static void atomicMax(uint &w, uint v) {{ w = max(w, v); }}
static void umulExtended(uint a, uint b, uint &hi, uint &lo) {{ uint64_t p = (uint64_t)a * b; hi = (uint)(p >> 32); lo = (uint)p; }}
{body}
{setup}
static uint *rec(int i, uint count, uint flags) {{   // 64 vertices of 4 words, 126 triangles
    uint *R = r + i * VKA_MEMU_REC_WORDS; R[VKA_MEMU_R_COUNT] = count; R[VKA_MEMU_R_FLAGS] = flags; R[VKA_MEMU_R_WT] = 1500; R[VKA_MEMU_R_MAXG] = 65535;
    R[VKA_MEMU_R_VSTRIDE] = 256; R[VKA_MEMU_R_PSTRIDE] = 378; R[VKA_MEMU_R_VW] = 4; R[VKA_MEMU_R_DRAWV] = 378; R[VKA_MEMU_R_MAXV] = 64; return R; }}
int main() {{
    pc = {{0, 5, 4u << 20, 64u << 20}};   // 16 MiB, at most 256
    uint *good = rec(0, 100, 0), *wild = rec(1, 0x3f800000u, 0), *large = rec(2, 200000, 0), *tasks = rec(3, 0x3f800000u, VKA_MEMU_F_TASK), *last = rec(4, 200, 0);
    for (uint i = 0; i < 5; i++) setup(i);
    printf("%u %u %u %u %u wild %u single %u asked %u\\n", good[VKA_MEMU_R_TOTAL], wild[VKA_MEMU_R_TOTAL], large[VKA_MEMU_R_TOTAL], tasks[VKA_MEMU_R_NTASK],
           last[VKA_MEMU_R_TOTAL], ctl[VKA_MEMU_CTL_WILD], ctl[VKA_MEMU_CTL_SINGLE], ctl[VKA_MEMU_CTL_ASKED]);
}}
"""
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / 'place.cpp'; src.write_text(code)
            subprocess.run(['c++', '-std=c++17', '-w', '-o', str(Path(td) / 'place'), str(src)], check=True)
            out = subprocess.run([str(Path(td) / 'place')], check=True, capture_output=True, text=True).stdout.strip()
        self.assertEqual(out, '100 0 0 0 200 wild 3 single 0 asked %d' % (300 * (256 + 378) + 2 * 3))

    def test_arena_loss_distinguishes_a_clipped_draw_from_a_full_batch(self):
        code = r"""
#include "vka_memu_size.h"
#include "vka_memu_abi.h"
#include <stdatomic.h>
#include <stdio.h>
typedef uint64_t VkBuffer, VkDeviceMemory;
#define VRED(...) printf(__VA_ARGS__), puts("")
#define VLOG VRED
#define VLOGQ(...) ((void)0)
#define VKA_ENV(k, d) (d)
#define hint_save() ((void)0)
""" + take(VKA / 'vka_memu.c', 'g_bcap g_wg_mesh NARENA arena g_ar g_grow g_dem g_lost_sub wild_note harvest') + r"""
int main(void) {
    enum { MB = 1 << 18 };
    uint32_t words[3][16] = {{0}};
    for (int i = 0; i < 3; i++) g_ar[i] = (arena){.cp = words[i], .words = 8 * MB, .slot = i};
    words[0][VKA_MEMU_CTL_ASKED] = 12 * MB;
    words[1][VKA_MEMU_CTL_ASKED] = 8 * MB;
    words[1][VKA_MEMU_CTL_SINGLE] = 12 * MB;
    words[1][VKA_MEMU_CTL_TASK_WG] = 7;
    words[2][VKA_MEMU_CTL_ASKED] = 8 * MB;
    harvest(0, 8 * MB, 64 * MB, 1, "limit");
}
"""
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'harvest'
            subprocess.run(['cc', '-std=gnu11', '-I', VKA, '-x', 'c', '-', '-o', exe], input=code, text=True, check=True)
            lines = subprocess.check_output([exe], text=True).splitlines()
        self.assertEqual(len(lines), 2)
        self.assertIn('batch peak 12.0 MiB, largest clipped draw 0.0 MiB, task groups 0', lines[0])
        self.assertIn('batch peak 8.0 MiB, largest clipped draw 12.0 MiB, task groups 7', lines[1])

    def test_switches_documented(self):
        env = (REPO / 'docs/env_switches.tsv').read_text()
        for name in ('DM_VK_MESH_EMU', 'DM_VK_MESH_EMU_MB', 'DM_VK_MESH_EMU_START_MB', 'DM_VK_MESH_EMU_PREDICT', 'DM_VK_MESH_EMU_COND', 'DM_VK_MESH_EMU_SOA',
                     'DM_VK_MESH_EMU_SEARCH', 'DM_VK_MESH_EMU_RESET', 'DM_VK_MESH_EMU_BATCH', 'DM_VK_MESH_OCCLUSION'):
            self.assertRegex(env, r'(?m)^%s\t' % name)

    def test_flags_and_control_words(self):
        # The record flags are distinct bits; the control words (the helper passes' counter and room, the converted modules' workgroup counts) fit the 64-byte
        # control buffer, distinct; the converted modules' four bindings (the occlusion test's on task modules only) are distinct and past the library's
        abi = {k: int(v) for k, v in re.findall(r'^#define (VKA_MEMU_\w+) (\d+)', (VKA / 'vka_memu_abi.h').read_text(), re.M)}
        flags = [v for k, v in abi.items() if k.startswith('VKA_MEMU_F_')]
        self.assertTrue(all(f and not f & (f - 1) for f in flags), flags)
        self.assertEqual(len(flags), len(set(flags)))
        ctl = [v for k, v in abi.items() if k.startswith('VKA_MEMU_CTL_') and k != 'VKA_MEMU_CTL_BINDING']
        self.assertEqual(len(ctl), len(set(ctl)))
        self.assertTrue(all(0 <= w < 16 for w in ctl), ctl)
        binds = [abi['VKA_MEMU_CTL_BINDING'], abi['VKA_MEMU_ARENA_BINDING'], abi['VKA_MEMU_REC_BINDING'], abi['VKA_MEMU_OCC_BINDING']]
        self.assertEqual(len(set(binds)), 4)
        # the batch reads these switches live, once at its start (off by default until each is verified in motion on a device)
        draw = whole(VKA / 'vka_draw.c')
        for name in ('DM_VK_MESH_EMU_SOA', 'DM_VK_MESH_EMU_SEARCH', 'DM_VK_MESH_OCCLUSION'):
            self.assertIn('VKA_ENV("%s", 0)' % name, draw)


if __name__ == '__main__':
    unittest.main()
