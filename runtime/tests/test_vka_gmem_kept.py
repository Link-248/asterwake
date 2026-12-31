"""Raw global memory's table is kept across submissions, and never rewritten while a submission that read it still runs."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
HEAD = r"""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gpu/dmsh_abi.h"
typedef struct { int buf; size_t off; uint8_t *ptr; } vka_span;
typedef struct { int buf; size_t off, range; } VkDescriptorBufferInfo;
static struct { size_t sb_align; } V;
static struct { int valid, count; uint64_t gen; vka_span s; } g_gm;
static int g_drv_memo = 1, buffers, scratches, builds; static uint64_t mem_gen, fence = 1, done;
static uint64_t vka_rp_fence(void) { return fence; }
static uint64_t vka_done(void) { return done; }
static uint64_t vka_mem_sink(void) { return 0; }
static int vka_static(size_t n, size_t a, vka_span *s) { *s = (vka_span){++buffers, 0, malloc(n)}; return 1; }
static int vka_scratch(size_t n, size_t a, vka_span *s) { static uint8_t *b; if (!b) b = malloc(n); *s = (vka_span){1000 + ++scratches, 0, b}; return 1; }
static int vka_mem_chunks(uint64_t *lo, uint64_t *hi, uint64_t *bda, int max) { builds++; lo[0] = 4096 * (mem_gen + 1); hi[0] = lo[0] + 4096; bda[0] = lo[0]; return 1; }
static void vka_gmem_hints(uint8_t *p, const uint64_t *lo, const uint64_t *hi, int k) {}
"""
MAIN = r"""
uint64_t vka_mem_gen(void) { return mem_gen; }
uint64_t nvn_sparse_gen(void) { return 0; }
int main(void) {
    VkDescriptorBufferInfo b; uint64_t last[8] = {0}, holds[8] = {0};   // by buffer: the last fence that read it, the generation it holds
    for (int i = 0; i < 20; i++, fence++, done = fence - 1) { g_gm.valid = 0; assert(gmem_map(&b) && b.buf == 1); }
    assert(builds == 1 && buffers == 1);   // twenty submissions, one table
    srand(1);
    for (int i = 0; i < 20000; i++) {
        if (rand() % 3 == 0) mem_gen++;
        int before = builds; assert(gmem_map(&b));
        uint64_t row; memcpy(&row, g_gm.s.ptr + DMSH_GMEM_MAP_ENTRY, 8); assert(row == 4096 * (mem_gen + 1));
        if (b.buf < 1000) { if (builds != before) { assert(last[b.buf] <= done); holds[b.buf] = mem_gen; } assert(holds[b.buf] == mem_gen); last[b.buf] = fence; }
        if (rand() % 4 == 0) { fence++; g_gm.valid = 0; }
        if (done + 1 < fence && rand() % 6 == 0) done++;
        if (fence > done + 12) done = fence - 6;
    }
    assert(buffers == 4 && scratches);
}
"""


class GmemKept(unittest.TestCase):
    def test_table_kept_and_never_written_while_read(self):
        src = whole(VK / "vka_draw.c")
        at = src.index("static int gmem_map(VkDescriptorBufferInfo *bi) {")
        body = src[at:src.index("\n}", at) + 2]
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp) / "t.c", Path(tmp) / "t"
            c.write_text(HEAD + "uint64_t vka_mem_gen(void); uint64_t nvn_sparse_gen(void);\n" + body + MAIN)
            subprocess.run(["cc", "-O1", "-w", "-std=gnu11", *INCLUDES, "-I", str(Path(__file__).resolve().parents[2] / 'runtime/nvn'), str(c), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
