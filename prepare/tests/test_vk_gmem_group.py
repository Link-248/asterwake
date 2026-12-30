"""The Android renderer's vka_spv_rawgroup (runtime/vulkan/vka_spv_rawgroup.c, DM_VK_RAWGROUP): the raw global memory loads of a block checked and read in groups.

The fixture is test_vk_gmem_direct's main as a fragment shader (wide loads, runs of four and two words, the wide helper's words read after a load and once more later), as the
library hands it over (promote_locals, loop_pool_search, cache_raw_loads), then vka_spv_rawload and vka_spv_rawgroup in both modes, as csm_rl runs them. test_vk_gmem_cache's
interpreter runs it before and after over a table of 300 pools: every address of a group in one pool, in two, at a pool's start, end and middle, leaving a pool, running
into the one that touches it, in no pool. The outputs are the same every time, and nothing is read but what the original read, a pool's bytes or the sink's."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
VKA = HERE.parents[1] / 'runtime/vulkan'
sys.path[:0] = [str(Path(__file__).resolve().parents[2]), str(Path(__file__).resolve().parents[2] / 'prepare/tests')]; import prepare  # noqa: E702 (its folders)
from spv_gmem import loop_pool_search
from spv_loads import cache_raw_loads
from spv_locals import promote_locals
from spv_module import Module, OP_ACCESS_CHAIN, OP_CONVERT_U_TO_PTR, OP_TYPE_POINTER, OP_TYPE_VECTOR
from test_vk_gmem_direct import SHADER, outputs  # noqa: E402
from test_vk_gmem_helpers import pool_table  # noqa: E402
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

M = 0xffffffff
FIRST = '    uint t = gwide(io.w[0], io.w[1]); if (io.w[4] > 2u) t += g_w[1];\n'   # A's entry is the one kept when the group is checked: its loads run without a lookup, or some leave it
TOOL = '''#include <stdio.h>
#include <stdlib.h>
#include "vulkan/vka_spvpatch.h"
int main(int c, char **v) {   // <in.spv> <out.spv> <mode>: groups, calls
    static uint32_t w[1 << 18]; FILE *f = fopen(v[1], "rb"); size_t n = fread(w, 4, 1 << 18, f), on = 0, gn = 0; fclose(f);
    char e[200] = ""; int k = 0, g = 0; uint32_t *o = vka_spv_rawload(w, n, 1, &on, &k, e, sizeof e); if (!o) return puts(e), 1;
    uint32_t *z = vka_spv_rawgroup(o, on, atoi(v[3]), &gn, &g, &k); if (!z) return puts("nothing grouped"), 1;
    f = fopen(v[2], "wb"); fwrite(z, 4, gn, f); fclose(f); free(o); free(z); printf("%d %d", g, k); return 0;
}
'''


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val') and shutil.which('cc'), 'needs glslang, SPIRV-Tools and a C compiler')
class GmemGroup(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            def do(*a):
                r = subprocess.run([str(x) for x in a], capture_output=True, text=True)
                assert r.returncode == 0, r.stdout + r.stderr
                return r.stdout
            (d / 's.frag').write_text(SHADER.replace('@MORE@', '    o3 += t;\n').replace('@IO@', 'readonly').replace('@PRE@', FIRST).replace('gwide(uint lo, uint hi)', 'gwide(const uint lo, const uint hi)'))   # (by value, as the translator's)
            do('glslangValidator', '-V', '--target-env', 'vulkan1.2', d / 's.frag', '-o', d / 's.spv')
            m = Module((d / 's.spv').read_bytes())
            promote_locals(m); loop_pool_search(m)
            cache_raw_loads(m, {next(v['id'] for v in m.resources() if v['binding'] == 0)})
            # the wide load through a pointer to the uvec4 itself, as the translator's, not to a block that holds it
            for c in [x for x in m.ins if x[0] & 0xffff == OP_ACCESS_CHAIN]:
                p = next((x for x in m.ins if x[0] & 0xffff == OP_CONVERT_U_TO_PTR and x[2] == c[3]), None)
                if not p or m.op(next(x[3] for x in m.ins if x[0] & 0xffff == OP_TYPE_POINTER and x[1] == c[1])) != OP_TYPE_VECTOR: continue
                p[1], p[2] = c[1], c[2]; m.ins.remove(c)
            cls.before = Module(m.data()); (d / 'b.spv').write_bytes(m.data())
            (d / 't.c').write_text(TOOL)
            do('cc', '-g', '-fsanitize=address,undefined', *INCLUDES, f'-I{VKA}', f'-I{Path(__file__).resolve().parents[2] / 'runtime'}', '-o', d / 't', d / 't.c', *VKA.glob('vka_spv*.c'))
            cls.after, cls.n = {}, {}
            for mode in (1, 2):
                cls.n[mode] = tuple(map(int, do(d / 't', d / 'b.spv', d / f'{mode}.spv', mode).split()))
                do('spirv-val', '--target-env', 'vulkan1.3', d / f'{mode}.spv')
                cls.after[mode] = Module((d / f'{mode}.spv').read_bytes())

    def test_shape(self):
        for mode in (1, 2):
            groups, grouped = self.n[mode]
            self.assertGreaterEqual(groups, 1); self.assertGreaterEqual(grouped, 4, 'the wide loads are read together')
        self.assertGreater(len(self.after[2].ins), len(self.after[1].ins), 'mode 2 also tries the hints before a search')

    def test_same_outputs(self):
        table, pools, sink = pool_table(300)
        s151, _, d151 = pools[150]; e2 = pools[151][0]   # two pools that touch
        table[151 * 8 + 2:151 * 8 + 4] = [e2 & M, e2 >> 32]; pools[150] = (s151, e2, d151)
        cases = []   # (A, B, x)
        for p in (1, 64, 151, 152, 300):
            s_, e_, _ = pools[p - 1]; mid = (s_ + e_) // 2 & ~3; far = pools[(p * 7) % 300][0] + 64
            cases += [(s_, s_ + 0x2000, 0), (s_ + 0x100, mid, 5), (mid, far, 3), (far, mid, 0), (e_ - 16, mid, 0), (e_ - 160, far, 0), (e_ - 208, mid, 0), (mid, e_ - 48, 0),
                      (far, e_ - 44, 0), (mid, e_ - 24, 0), (mid, e_ - 8, 0), (e_ - 12, mid, 0), (mid, e_, 1), (s_ - 4, mid, 0), (far, s_ - 4, 0), (s_, mid, (e_ - s_) // 48 + 9)]
        s_, e_, _ = pools[99]; mid = (s_ + e_) // 2 & ~3
        cases += [(0, mid, 0), (mid, 0, 0), (0, 0, 0), (sink, mid, 0), (0xf_ffff_fff0, mid, 0), (M << 32 | 0xfffffff4, mid, 0), (mid, mid, M - 1), (s_, mid, 0x05555556)]
        for a, b, x in cases:
            io = {0: a & M, 1: a >> 32, 2: b & M, 3: b >> 32, 4: x}; r0 = []
            want = outputs(self.before, table, io, r0); seen = set(r0)
            for mode, m in self.after.items():
                what = f'mode {mode}, A {a:#x}, B {b:#x}, x {x:#x}'; r1 = []
                self.assertEqual(outputs(m, table, io, r1), want, what)
                for addr, n in r1:
                    self.assertTrue((addr, n) in seen or sink <= addr and addr + n <= sink + 8192 or any(s_ + dl <= addr and addr + n <= e_ + dl for s_, e_, dl in pools),
                                    f'{what}: {n} bytes read at {addr:#x}')

    def test_one_round(self):
        """addresses in one pool, found once: no lookup but the first, so the table is read less than by the loads one by one"""
        table, pools, _ = pool_table(300)
        class Counted(list):
            def __getitem__(self, i): self.n += 1; return list.__getitem__(self, i)
        a = (pools[9][0] + pools[9][1]) // 2 & ~3; io = {0: a & M, 1: a >> 32, 2: a & M, 3: a >> 32, 4: 0}; n = {}
        for k, m in (('one by one', self.before), ('grouped', self.after[1])):
            t = Counted(table); t.n = 0; outputs(m, t, io); n[k] = t.n
        self.assertLess(n['grouped'], n['one by one'])


if __name__ == '__main__':
    unittest.main()
