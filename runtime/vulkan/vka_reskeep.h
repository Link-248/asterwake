// The resident keeper's walk (vka_mem.c "Resident keeper", DM_MEM_KEEP): which window of which region to look at next, and the runs of pages a residency vector (mincore's:
// one byte a page, bit 0 = in memory; the caller also sets it for pages it does not want back) says are missing, within a byte budget. Plain C, no Vulkan and no system
// calls, so the unit test (runtime/tests/t_android_reskeep.c) feeds it vectors. The cursor is an address, not a region index: regions come and go between passes (a pool
// finalized, a placement over a file-backed piece), and the walk resumes in the first region that ends past the cursor, or wraps to the first region, so a removed region
// is never looked at again and the others keep their place
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { VKRK_PG = 4096 };
// A pool moved to the file keeps its pages in memory (vka_mem.c dm_gfx_pool_fileback, DM_MEM_FILEBACK_KEEP_MB) when, with the file's copy of all its bytes held beside the
// pool's own until the move, at least keep_mb MiB would still be available: avail_mb is MemAvailable (-1 unknown: not kept), keep_mb 0 = never (written out and dropped,
// as before 2026-11-24)
static inline int vkrk_keep_at_move(int64_t avail_mb, uint64_t bytes, int64_t keep_mb) {
    return keep_mb > 0 && avail_mb >= 0 && avail_mb - (int64_t)((bytes + (1u << 20) - 1) >> 20) >= keep_mb;
}
static inline int vkrk_cool_active(int64_t avail_mb, int64_t below_mb) {
    return below_mb > 0 && avail_mb >= 0 && avail_mb < below_mb;
}
// Divide the second's budget across its passes, in whole pages.
static inline size_t vkrk_cool_budget(unsigned mb, unsigned passes_per_sec) {
    return (size_t)(((uint64_t)mb << 20) / passes_per_sec) & ~(size_t)(VKRK_PG - 1);
}
typedef struct { uintptr_t lo, hi; } vkrk_reg;   // a region to keep resident (page aligned; a list of them sorted by lo and disjoint)
typedef struct { uintptr_t lo, hi; } vkrk_run;   // a run of pages that are not in memory

// The window to look at next from cursor cur: in the first non-empty region that ends past cur, from cur (or the region's start), at most win bytes and not past the
// region's end; no such region: the first non-empty one from its start. The region's index, -1 when there is none
static inline int vkrk_window(const vkrk_reg *r, int n, uintptr_t cur, size_t win, uintptr_t *lo, uintptr_t *hi) {
    win &= ~(size_t)(VKRK_PG - 1);
    if (n <= 0 || !win) return -1;
    for (int pass = 0; pass < 2; pass++, cur = 0)
        for (int i = 0; i < n; i++) {
            if (r[i].hi <= r[i].lo || r[i].hi <= cur) continue;
            uintptr_t a = cur > r[i].lo ? cur & ~(uintptr_t)(VKRK_PG - 1) : r[i].lo;
            if (a < r[i].lo) a = r[i].lo;
            *lo = a; *hi = r[i].hi - a > win ? a + win : r[i].hi;
            return i;
        }
    return -1;
}
// The runs of missing pages (vec bit 0 clear) in the window of npg pages at lo. Pages go into runs until budget bytes are taken (a run is cut there) or max runs are
// written; out NULL: counted only (no budget, no limit). *stop: where the next look at this region resumes: the window's end when the window was taken whole, else the
// first missing page not taken. Returns the bytes in the runs
static inline size_t vkrk_runs(const unsigned char *vec, size_t npg, uintptr_t lo, size_t budget, vkrk_run *out, int max, int *nout, uintptr_t *stop) {
    size_t took = 0, i = 0; int k = 0;
    while (i < npg) {
        if (vec[i] & 1) { i++; continue; }
        if (out && (k >= max || took + VKRK_PG > budget)) break;
        size_t j = i;
        while (j < npg && !(vec[j] & 1) && (!out || took + (j - i + 1) * VKRK_PG <= budget)) j++;
        if (out) out[k] = (vkrk_run){lo + i * VKRK_PG, lo + j * VKRK_PG};
        k++; took += (j - i) * VKRK_PG; i = j;
    }
    *nout = k; *stop = lo + i * VKRK_PG;
    return took;
}
