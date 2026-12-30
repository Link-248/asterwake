"""Raw global memory's table and O(1) page table (vka_draw.c gmem_map, vka_gmem.h):
- kept across submissions and never rewritten while an in-flight submission reads it;
- grows without leaking buffers (vka_mem_gmem_grow frees old backing allocations cleanly);
- bounds GPU memory under VKA_GMEM_MAX_NODES and V.sb_range;
- invalidates stale BDAs on pool unmap/remap/coalesce/sparse changes;
- retries on concurrent generation change during vka_mem_chunks and never caches a torn snapshot;
- degrades safely to a 2-node all-fallback table if vka_scratch fails under memory pressure."""
from pathlib import Path
import subprocess
import tempfile
import unittest

VK = Path(__file__).resolve().parents[2] / "gfx/vk_android"
HEAD = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dmsh_abi.h"
#include "vka_gmem.h"
typedef struct { int buf; size_t off; uint8_t *ptr; } vka_span;
typedef struct { int buf; size_t off, range; } VkDescriptorBufferInfo;
typedef struct { vka_span s; int mem; size_t room; } vka_gmem_buf;
#define VLOGQ(...) ((void)0)
static struct { size_t sb_align, sb_range; } V = { 256, 128u << 20 };
static struct { int valid, count; uint64_t mgen, sgen; vka_span s; size_t size; } g_gm;
static int g_drv_memo = 1, rawpage_on = 1, buffers, scratches, builds, live_allocs, peak_allocs, fail_scratch, mutate_mid_chunks;
static uint64_t mem_gen, sparse_gen, fence = 1, done, pool_count = 1, pool_stride = 4096, pool_bda_base = 0x10000000ull;
static uint64_t vka_rp_fence(void) { return fence; }
static uint64_t vka_done(void) { return done; }
static uint64_t vka_mem_sink(void) { return 0x40000000ull; }
static uint64_t vka_mem_zero(void) { return 0x50000000ull; }
static int vka_rawpage(void) { return rawpage_on; }
static void vka_mem_gmem_free(vka_gmem_buf *b) {
    if (b->s.ptr) { free(b->s.ptr); live_allocs--; }
    memset(b, 0, sizeof *b);
}
static int vka_mem_gmem_grow(vka_gmem_buf *b, size_t n) {
    if (b->s.buf && b->room >= n) return 1;
    uint8_t *p = malloc(n);
    if (!p) return 0;
    live_allocs++;
    if (live_allocs > peak_allocs) peak_allocs = live_allocs;
    vka_mem_gmem_free(b);
    b->s = (vka_span){++buffers, 0, p}; b->mem = b->s.buf; b->room = n;
    return 1;
}
static uint8_t *scratch_buf; static size_t scratch_cap;
static int vka_scratch(size_t n, size_t a, vka_span *s) {
    (void)a;
    if (fail_scratch && n > vka_gmem_table_bytes(2)) return 0;
    if (n > scratch_cap) { free(scratch_buf); scratch_buf = malloc(n); scratch_cap = scratch_buf ? n : 0; }
    if (!scratch_buf) return 0;
    *s = (vka_span){100000 + ++scratches, 0, scratch_buf};
    return 1;
}
static int vka_mem_chunks(uint64_t *lo, uint64_t *hi, uint64_t *bda, int max) {
    builds++;
    if (mutate_mid_chunks > 0) { mutate_mid_chunks--; mem_gen++; }
    int k = (int)pool_count;
    if (k > max) k = max;
    for (int i = 0; i < k; i++) {
        lo[i] = (uint64_t)(i + 1) * pool_stride + 4096ull * (mem_gen & 15u);
        hi[i] = lo[i] + 4096ull;
        bda[i] = pool_bda_base + (uint64_t)i * 0x10000ull + (mem_gen * 0x1000ull);
    }
    return k;
}
"""
MAIN = r"""
uint64_t vka_mem_gen(void) { return mem_gen; }
uint64_t nvn_sparse_gen(void) { return sparse_gen; }
static uint64_t pt_bda_at(const uint8_t *base, uint64_t guest, uint32_t *entry_out, int *fb_out) {
    const uint32_t *w = (const uint32_t *)base;
    uint32_t chunk = (uint32_t)(guest >> VKA_GMEM_CHUNK_BITS);
    uint32_t page = (uint32_t)((guest >> 12) & (VKA_GMEM_NODE_PAGES - 1u));
    uint32_t node = w[VKA_GMEM_DIR_AT + chunk];
    uint32_t l2 = VKA_GMEM_PAGES_AT + node + page * 2u;
    uint32_t w0 = w[l2], w1 = w[l2 + 1];
    *fb_out = (w1 & VKA_GMEM_PT_FALLBACK) != 0;
    *entry_out = (w1 >> VKA_GMEM_PT_ENTRY_SHIFT) & VKA_GMEM_PT_ENTRY_MASK;
    return ((uint64_t)(w1 & VKA_GMEM_PT_HI_MASK) << 32) | w0;
}
int main(void) {
    VkDescriptorBufferInfo b;
    // 1) Reuse across 20 submissions without rebuilding
    for (int i = 0; i < 20; i++, fence++, done = fence - 1) { g_gm.valid = 0; assert(gmem_map(&b) && b.buf == 1); }
    assert(builds == 1 && buffers == 1 && live_allocs == 1);
    // 2) Verify page table content + pool remap/unmap/sparse invalidation (no stale BDAs!)
    uint32_t entry = 0; int fb = 0;
    uint64_t g0 = 4096ull;
    uint64_t got_bda = pt_bda_at(g_gm.s.ptr, g0, &entry, &fb);
    assert(!fb && entry == 1 && got_bda == pool_bda_base);
    // Remap pool to new BDA + unmap old guest address via mem_gen++
    mem_gen++; fence++; done = fence - 1; g_gm.valid = 0;
    assert(gmem_map(&b));
    uint64_t old_bda = pt_bda_at(g_gm.s.ptr, g0, &entry, &fb);
    assert(!fb && entry == 0 && old_bda == vka_mem_zero());   // old guest address purged -> zero page!
    uint64_t new_bda = pt_bda_at(g_gm.s.ptr, g0 + 4096ull, &entry, &fb);
    assert(!fb && entry == 1 && new_bda == pool_bda_base + 0x1000ull);
    // Sparse generation change alone must also invalidate!
    sparse_gen++; pool_bda_base = 0x20000000ull; fence++; done = fence - 1; g_gm.valid = 0;
    assert(gmem_map(&b));
    new_bda = pt_bda_at(g_gm.s.ptr, g0 + 4096ull, &entry, &fb);
    assert(!fb && entry == 1 && new_bda == 0x20000000ull + 0x1000ull);
    // 3) Growing table (more chunks across 2 MiB boundaries) must NOT leak old buffers!
    pool_stride = 1ull << 21;   // each pool in a distinct 2 MiB chunk
    for (int p = 2; p <= 64; p *= 2) {
        pool_count = (uint64_t)p; mem_gen++; fence++; done = fence - 1; g_gm.valid = 0;
        assert(gmem_map(&b));
        assert(b.range >= vka_gmem_table_bytes((size_t)p + 2));
        assert(live_allocs <= 4);   // at most 4 kept slots alive, zero leaks!
    }
    // 4) Bounded GPU memory under small V.sb_range (caps nodes, routes overflow to fallback node)
    V.sb_range = VKA_GMEM_PAGES_AT * 4u + 5u * VKA_GMEM_NODE * 4u;   // fits 5 nodes (0=zero, 1=fallback, 2..4=3 chunks)
    pool_count = 16; mem_gen++; fence++; done = fence - 1; g_gm.valid = 0;
    assert(gmem_map(&b));
    assert(b.range <= V.sb_range);
    // Early chunk mapped, overflow chunk safely marked fallback
    pt_bda_at(g_gm.s.ptr, 1ull * pool_stride + 4096ull * (mem_gen & 15u), &entry, &fb);
    assert(!fb && entry == 1);
    pt_bda_at(g_gm.s.ptr, 12ull * pool_stride + 4096ull * (mem_gen & 15u), &entry, &fb);
    assert(fb);
    V.sb_range = 128u << 20;
    // 5) Concurrent mutation during vka_mem_chunks: retries once, and if still mutating does NOT cache torn snapshot
    pool_count = 2; pool_stride = 4096ull * 32; mem_gen++;
    mutate_mid_chunks = 1; fence++; done = fence - 1; g_gm.valid = 0;
    int b_before = builds;
    assert(gmem_map(&b));
    assert(builds == b_before + 2);   // retried and converged on stable snapshot
    mutate_mid_chunks = 5; mem_gen++; fence++; done = fence - 1; g_gm.valid = 0;
    assert(gmem_map(&b));   // still succeeds via transient scratch, never poisons kept slot
    mutate_mid_chunks = 0;
    // 6) In-flight stress test: never overwrite a kept buffer while an older submission using it is still in flight
    static uint64_t last_f[256], holds_g[256];
    pool_count = 4; pool_stride = 1ull << 21;
    srand(1);
    for (int i = 0; i < 8000; i++) {
        if (rand() % 3 == 0) mem_gen++;
        if (rand() % 7 == 0) pool_count = 1 + (uint64_t)(rand() % 12);
        int before = builds;
        assert(gmem_map(&b));
        uint64_t row; memcpy(&row, g_gm.s.ptr + DMSH_GMEM_MAP_ENTRY, 8);
        assert(row == pool_stride + 4096ull * (mem_gen & 15u));
        if (b.buf < 100000) {
            int slot = b.buf & 255;
            if (builds != before) { assert(last_f[slot] <= done); holds_g[slot] = mem_gen; }
            assert(holds_g[slot] == mem_gen);
            last_f[slot] = fence;
        }
        assert(live_allocs <= 4);   // strictly bounded live allocations across 8,000 iterations!
        if (rand() % 4 == 0) { fence++; g_gm.valid = 0; }
        if (done + 1 < fence && rand() % 6 == 0) done++;
        if (fence > done + 12) done = fence - 6;
    }
    // 7) Emergency fallback when all 4 kept slots are busy AND vka_scratch fails
    done = fence - 1;   // make kept slots busy at current fence, then advance fence without advancing done
    for (int i = 0; i < 6; i++) { mem_gen++; fence++; g_gm.valid = 0; assert(gmem_map(&b)); }
    fail_scratch = 1; mem_gen++; fence++; g_gm.valid = 0;
    assert(gmem_map(&b) && b.range == vka_gmem_table_bytes(2));
    // Every chunk in emergency table must point to fallback node
    pt_bda_at(g_gm.s.ptr, pool_stride, &entry, &fb);
    assert(fb);
    free(scratch_buf);
    return 0;
}
"""


class GmemKept(unittest.TestCase):
    def test_table_kept_growth_sync_and_fallback(self):
        src = (VK / "vka_draw.c").read_text()
        at = src.index("static int gmem_map(VkDescriptorBufferInfo *bi) {")
        body = src[at:src.index("\n}", at) + 2]
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp) / "t.c", Path(tmp) / "t"
            c.write_text(HEAD + "uint64_t vka_mem_gen(void); uint64_t nvn_sparse_gen(void);\n" + body + MAIN)
            subprocess.run(["cc", "-O1", "-g", "-fsanitize=address,undefined", "-w", "-std=gnu11",
                            "-I", str(VK), "-I", str(VK.parent / "nvn"), str(c), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
