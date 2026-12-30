"""Commands place their own ranges until they name data in enough live SHADER_CODE pools (nvn_pools.c, Shader-code pools)."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import take
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

NVN = Path(__file__).resolve().parents[2] / 'runtime/nvn'
PROGRAM = r"""
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "gpu/nvn_pools.h"
#define LOG(...)
#define LOGQ(...)
#define dm_guest_unmapped(a, n) 0
static struct { const void *p; uint64_t n; } placed[16]; static int nplaced;
static void mtl_pool_need(const void *p, uint64_t n, const char *why) { (void)why; placed[nplaced].p = p; placed[nplaced++].n = n; }
%s
int main(int argc, char **argv) {
    static uint8_t m[203][4096]; pool_t p[203];
    int live = atoi(argv[1]), named = atoi(argv[2]);
    g_shp_place = 0;
    for (int i = 0; i <= live; i++) p[i] = (pool_t){.mem = m[i], .size = sizeof m[i], .flags = NVN_MEMORY_POOL_FLAGS_SHADER_CODE};
    for (int i = 0; i < live; i++) shp_add(&p[i], i + 1);
    uint64_t a = (uintptr_t)m[0], b = (uintptr_t)m[1];
    // Neither program addresses nor textures count, even a texture in every pool.
    assert(shp_skip(SHK_ADDR, a, sizeof m[0]) && shp_skip(SHK_BUFOBJ, b + 256, 256));
    for (int i = 0; i < live; i++) assert(!shp_skip(SHK_TEX, (uintptr_t)m[i], sizeof m[i]));
    assert(!g_shp_data && shp_skip(SHK_ADDR, a, sizeof m[0]) && !nplaced);
    shp_bind_slow(SHK_SSBO, (uintptr_t)m[live], 16); assert(!nplaced && !g_shp_data);
    if (live == 8) {
        // Only the command's range goes in. The uniform bind in this pool still counts it just once.
        shp_bind_slow(SHK_REPORT, b + 512, 16);
        assert(nplaced == 1 && placed[0].p == m[1] + 512 && placed[0].n == 16);
    }
    for (int i = 0; i < named; i++) shp_bind_slow(SHK_UBO, (uintptr_t)m[i], 256);
    if (live == 7) { assert(g_shp_data && !shp_skip(SHK_ADDR, a, sizeof m[0])); return 0; }   // four of seven
    assert(!g_shp_data && shp_skip(SHK_ADDR, a, sizeof m[0]));
    if (live != 8) return 0;
    assert(nplaced == 5 && shp_skip(SHK_ADDR, (uintptr_t)m[6], sizeof m[6]));
    // Finalize takes one named pool out. Its replacement starts unnamed, so still four of eight.
    shp_del(&p[3]); shp_add(&p[8], 9);
    shp_bind_slow(SHK_COPY, (uintptr_t)m[4], 64);
    assert(!g_shp_data && nplaced == 6);
    // Four of seven after Finalize, but another command in a named pool does not recount.
    shp_del(&p[7]); shp_bind_slow(SHK_SSBO, b, 64); assert(!g_shp_data && nplaced == 7);
    shp_add(&p[7], 10);
    // Five of eight: every address taken, whole (including the buffer object), then the command's range.
    shp_bind_slow(SHK_MAP, (uintptr_t)m[8] + 128, 64);
    assert(g_shp_data && nplaced == 11 && placed[10].p == m[8] + 128 && placed[10].n == 64);
    assert(placed[7].p == m[0] && placed[8].p == m[1] && placed[9].p == m[6]);
    for (int i = 7; i < 10; i++) assert(placed[i].n == sizeof m[0]);
    // From now on every such pool goes in for its address, a new one too. The others are not placed again.
    shp_add(&p[3], 11); assert(!shp_skip(SHK_ADDR, (uintptr_t)m[3], sizeof m[3]) && !shp_skip(SHK_BUFOBJ, (uintptr_t)m[2], 64));
    shp_bind_slow(SHK_UBO, a, 256); assert(nplaced == 12 && placed[11].n == 256);
    return 0;
}
"""


class ShaderPools(unittest.TestCase):
    def test_pools_of_a_game_that_keeps_data_in_them(self):
        pools = (NVN.parent / "gpu/nvn_pools.c").read_text()
        part = pools[pools.index("_Atomic uint64_t g_shp_lo"):pools.index("// ---------- Descriptor pools")]
        part += take('runtime/nvn/hle_nvn.c', 'g_shk_name g_shk_n nvn_shader_code_readable SHP_COMMANDS shp_mixed shp_use shp_skip shp_bind_slow')
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d) / "pools.c", Path(d) / "pools"
            c.write_text(PROGRAM.replace("%s", part))
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined", "-pthread", *INCLUDES, "-I", NVN, "-I", Path(__file__).resolve().parents[2] / 'runtime/gpu', c, "-o", exe], check=True)
            for named, live in ((1, 202), (1, 2), (3, 3), (4, 7), (4, 8)):
                with self.subTest(named=named, live=live):
                    subprocess.run([exe, str(live), str(named)], check=True)


if __name__ == "__main__":
    unittest.main()
