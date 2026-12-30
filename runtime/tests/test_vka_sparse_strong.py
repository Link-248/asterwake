"""RAM saver Strong keeps sampled sparse textures dense and capped; GPU-written ones stay tiles."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.parts import whole

GFX = Path(__file__).resolve().parents[1]

HEAD = r"""
#include <assert.h>
#include <stdint.h>
#define VKA_ENV(n, d) (saver)
#define VKA_ENVF(n, d) (n[13] == 'D' ? cap : 32.0)   /* DM_VK_SPARSE_DENSE_MB, DM_VK_SPARSE_RES_MB */
enum { NVN_TEXTURE_TARGET_2D = 1, NVN_TEXTURE_TARGET_2D_ARRAY = 4 };
typedef struct { int target; uint32_t samples; } nvn_texdesc;
typedef struct { nvn_texdesc d; struct { uint64_t layer_size; uint32_t layers; } L; int gpu; } tex_t;
typedef int vka_fmt;
static int saver; static double cap = 128;
static int vklr_strong(int s) { return s >= 2; }
static int vks_on(void) { return 1; }
static int sparse_sampled(const tex_t *t, const vka_fmt *f) { return !t->gpu; }
static int sparse_gpu(const tex_t *t, const vka_fmt *f) { return t->gpu; }
static int nvn_tex_sparse_tiles(const nvn_texdesc *d, uint32_t *w, uint32_t *h, uint32_t *z) { *w = *h = 512; *z = 1; return 5; }
static uint64_t nvn_tex_level_offset(const nvn_texdesc *d, uint32_t l) { return 0; }
"""
MAIN = r"""
int main(void) {
    tex_t t = {{4, 1}, {64 << 20, 4}, 0}, g = {{1, 1}, {341 << 20, 1}, 1}; vka_fmt f = 0;
    for (saver = 0; saver < 2; saver++) assert(res_candidate(&t, &f, 0) && res_candidate(&g, &f, 0));
    assert(!res_candidate(&t, &f, 0) && res_candidate(&g, &f, 0));
    cap = 0; assert(res_candidate(&t, &f, 0));   /* no cap: a dense image would be whole */
}
"""


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class SparseStrong(unittest.TestCase):
    def test_only_sampled_ones_go_dense(self):
        s = whole(GFX / 'vulkan/vka_tex.c')
        i = s.index('static int res_candidate(')
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / 't.c'
            f.write_text(HEAD + s[i:s.index('\n}\n', i) + 3] + MAIN)
            subprocess.run(['cc', '-std=gnu11', '-w', str(f), '-o', 't'], cwd=tmp, check=True)
            subprocess.run(['./t'], cwd=tmp, check=True)

    def test_off_by_default_on_the_adreno_740_with_turnip(self):
        s = (GFX / 'vulkan/vka_sparse.c').read_text()
        line = next(l for l in s.splitlines() if l.startswith('static int vks_default('))
        code = ('#include <assert.h>\n#include <stdint.h>\ntypedef int VkDriverId; enum { VK_DRIVER_ID_QUALCOMM_PROPRIETARY = 8, VK_DRIVER_ID_MESA_TURNIP = 18 };\n' + line +
                '\nint main(void) { assert(!vks_default(VK_DRIVER_ID_MESA_TURNIP, 0x43050a01)); assert(vks_default(VK_DRIVER_ID_MESA_TURNIP, 0x43051401));'
                ' assert(vks_default(VK_DRIVER_ID_QUALCOMM_PROPRIETARY, 0x43050a01)); }\n')
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d, 't.c'), Path(d, 't'); c.write_text(code)
            subprocess.run(['cc', '-Werror', '-o', exe, c], check=True)
            subprocess.run([exe], check=True)


if __name__ == '__main__':
    unittest.main()
