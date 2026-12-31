"""Race an alias release and a normal placement against the pending restore worker."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


VKA = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


class PoolRelease(unittest.TestCase):
    def test_only_drop_untracked_pages_on_committed_release(self):
        src = whole(VKA / "vka_mem.c")

        def section(first, end):
            start = src.index(first)
            return src[start:src.index(end, start)]

        # Use the real decision, wait, publication and retirement paths. Stand in
        # for the GPU with an arena and force both waiters into the pending list.
        code = r"""
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "vulkan/vka_lowram.h"
#define VKFB_PG 4096
#define VKA_ENV(key,d) saver
#define VLOGQ(kind,...) do { if (verbose) fprintf(stderr, __VA_ARGS__); } while (0)
#define VRED(...) ((void)0)
#define die(...) abort()
#define close(fd) ((void)0)
typedef struct { uintptr_t lo, hi, head; int fd_alias, join_fd, mem, buf; } seg_t;
typedef struct { seg_t *s; int n, cap; } segvec;
static seg_t g_sg[1], *g_pend;
static int g_nsg, g_npend, g_pendcap;
static _Atomic uint64_t g_sg_gen, g_placed_bytes;
static seg_t g_give_region[2], seg;
static const seg_t *g_give_ready;
static _Atomic int g_give_visible;
static int verbose, saver, waiting, pending, tracked, published, retired, syncs;
static size_t copied;
static unsigned char arena[65536], stage_bytes[65536];
static pthread_mutex_t g_pendmu = PTHREAD_MUTEX_INITIALIZER, g_pl = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static uint64_t mono_ns(void) { return 0; }
static int pend_overlaps(uintptr_t a, uintptr_t b) { return pending && a < seg.hi && seg.lo < b; }
static void give_pend_wait(uintptr_t a, uintptr_t b) {
    waiting++;
    pthread_cond_broadcast(&cv);
    while (pend_overlaps(a, b)) pthread_cond_wait(&cv, &g_pendmu);
    pthread_mutex_unlock(&g_pendmu);
}
static void pend_done(uintptr_t a, uintptr_t b) {
    pthread_mutex_lock(&g_pendmu);
    pending = 0;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&g_pendmu);
}
static void *give_stage(const seg_t *s) { return memset(stage_bytes, 0, sizeof stage_bytes); }
static void release_memory(int dev, int mem, void *alloc) {
    assert(!pending && published == 1);
    assert(g_placed_bytes == sizeof arena + seg.head);
    retired++;
}
static void unmap(int dev, int mem) {}
static void destroy(int dev, int buf, void *alloc) {}
static struct { int dev; } V;
static struct {
    void (*vkUnmapMemory)(int, int);
    void (*vkDestroyBuffer)(int, int, void *);
    void (*vkFreeMemory)(int, int, void *);
} vk = {unmap, destroy, release_memory};
#define vka_hung() 0
#define nvn_dirty_give_hold(p,n) (!tracked)
#define nvn_dirty_give_unhold(u) assert((u) == !tracked)
#define swap_begin(a,b) assert(g_give_visible)
#define swap_end_ok(x) assert(published)
#define swap_end() ((void)0)
#define sw_mprotect(a,n,p) 0
static size_t vkg_copy(void *d, const void *s, size_t n) {
    assert(!(n % VKFB_PG));
    copied += n;
    memcpy(d, s, n);
    return n / VKFB_PG;
}
static void *vkg_publish(void *p, size_t n, uintptr_t lo) {
    published++;
    return memcpy((void *)lo, p, n);
}
"""
        code += section("static void detach(", "void unplace_after(")
        code += r"""
static void unplace_after(const seg_t *s, uint64_t fence, int waited, int worker) {
    assert(!waited && worker);
    unplace_free(s, waited, fence);
    syncs++;
}
"""
        code += section("static struct { uintptr_t lo, hi; } g_give_drop;", "int dm_gfx_guest_open(")
        code += section("typedef struct { uint64_t start, locked, copied, published;", "static void *give_stage(")
        code += section("static void give_segment(", "static void *give_main(")
        code += r"""
static size_t left, right, extra;
static void *waiter(void *arg) {
    int release = arg != NULL;
    pthread_mutex_lock(&g_pl);
    uintptr_t lo = left ? seg.lo + left : seg.lo - extra;
    uintptr_t hi = right ? seg.hi - right : seg.hi + extra;
    give_map_wait(release ? lo : seg.lo, release ? hi : seg.hi, release);
    pthread_mutex_unlock(&g_pl);
    return NULL;
}
static void test(int level, int alias, int live, int partial, int fence, int release) {
    saver = level;
    tracked = live;
    left = (partial & 1) ? 16384 : 0;
    right = (partial & 2) ? 16384 : 0;
    extra = (partial & 4) ? 16384 : 0;   // the unmap can cross multiple segments
    waiting = published = retired = syncs = 0;
    copied = 0;
    pending = 1;
    for (size_t i = 0; i < sizeof arena; i++) arena[i] = 1 + i / VKFB_PG;
    seg = (seg_t){(uintptr_t)arena, (uintptr_t)arena + sizeof arena, .head = 4096, .fd_alias = 1};
    g_placed_bytes = sizeof arena + seg.head;
    g_sg[0] = seg; g_nsg = 1; g_npend = 0;
    segvec v = {0};
    detach(0, &v);
    assert(v.n == 1 && !g_nsg && g_placed_bytes == sizeof arena + seg.head);
    g_give_region[1] = alias ? (seg_t){seg.lo - extra, seg.hi + extra} : (seg_t){0};
    pthread_t a, b;
    assert(!pthread_create(&a, NULL, waiter, release ? arena : NULL));
    pthread_mutex_lock(&g_pendmu);
    while (!waiting) pthread_cond_wait(&cv, &g_pendmu);
    assert(!pthread_create(&b, NULL, waiter, NULL));
    while (waiting != 2) pthread_cond_wait(&cv, &g_pendmu);
    pthread_mutex_unlock(&g_pendmu);
    give_segment(v.s, 1, fence);
    free(v.s);
    assert(g_placed_bytes == (fence ? 0 : sizeof arena + seg.head));
    assert(!pthread_join(a, NULL));
    assert(!pthread_join(b, NULL));
    assert(!g_give_drop.hi && !g_give_visible && !g_give_ready);
    int drop = level > 0 && alias && !live && fence && release;
    assert(copied == (drop ? left + right : fence ? sizeof arena : 0));
    assert(published == fence && retired == fence && syncs == !fence);
    for (size_t i = 0; i < sizeof arena; i++) {
        int gone = drop && i >= left && i < sizeof arena - right;
        assert(arena[i] == (gone ? 0 : 1 + i / VKFB_PG));
    }
}
int main(void) {
    for (int level = 0; level <= 2; level++)
        for (int i = 0; i < 128; i++)
            test(level, i & 1, i & 2, (i >> 2) & 7, !!(i & 32), i & 64);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "release.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                            "-pthread", *INCLUDES, "-I", VKA, source, "-o", exe], check=True)
            subprocess.run([exe], check=True, timeout=30)
