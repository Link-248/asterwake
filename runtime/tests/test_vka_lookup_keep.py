"""Address lookups that keep what they found (DM_VK_LOOKUP_KEEP) answer as a search of the tables does, whatever comes and goes between them."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import take

GFX = Path(__file__).resolve().parents[1]


def cut(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]


def function(source, start):
    return cut(source, start, "\n}") + "\n}\n"


class LookupKeep(unittest.TestCase):
    def test_nothing_stale(self):
        header = (GFX / "gpu/nvn_sparse.h").read_text()
        sparse = (GFX / "gpu/nvn_sparse.c").read_text()
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#define die(...) abort()
#define __ANDROID__ 1
struct vpool;
#define __builtin_thread_pointer() ((void *)pthread_self())   // (the Mac keeps no thread pointer in the register the builtin reads)
typedef struct { struct vpool *vp; } pool_t;
typedef uint64_t VkBuffer, VkDeviceSize, VkDeviceAddress;
typedef struct { uintptr_t lo, hi; void *mem; VkBuffer buf; VkDeviceAddress bda; int refs; uint32_t head; } seg_t;
static seg_t *g_sg; static int g_nsg, g_sgcap;
static _Atomic uint64_t g_sg_gen = 1, g_lkw_rec_ns, g_lkw_oth_ns;
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
uint64_t vka_mem_gen(void) { return atomic_load(&g_sg_gen); }
static uint64_t mono_ns(void) { return 0; }
static int keep = 1;
#define VKA_ENV(name, value) (!strcmp(name, "DM_VK_LOOKUP_KEEP") ? keep : (value))
static void mtl_pool_del(const void *p) {}
"""
        code += cut(header, "enum { NVRUN =", "extern struct vpool **g_vp;")
        code += cut(sparse, "struct vpool **g_vp;", "int nvn_sparse_copies(")
        code += take('runtime/nvn/hle_nvn.c', 'vpool_drop vpool_release')
        code += cut(sparse, "static const vpte *vpt_get(", "int vpool_map(")
        code += function(sparse, "static struct vpool *vpool_at(")
        code += cut(header, "enum { BUF_REPLAY", "uint64_t sparse_run(") + function(sparse, "uint64_t sparse_run(")
        code += function(header, "static inline uint64_t sparse_buffer_run(")
        code += function(sparse, "uint64_t nvn_sparse_buffer_run(")
        code += "uint64_t nvn_sparse_gen(void) { return atomic_load(&g_vp_gen); }\n"
        code += take('runtime/vulkan/vka_mem.c', 'sg_find sg_insert')
        code += take('runtime/vulkan/vka_mem.c', 'NLC seg_view lcache t_lc g_lc_key lc_free lc_key_init lc_new g_rlc g_rlc_tp g_lk_keep g_lk_search vka_mem_lookup_counts lookup_keep vka_mem_rec_thread '
                    'lookup vka_addr vka_mem_describe vka_addr_run vka_buffer_run')
        code += r"""
enum { PAGES = 96, SLOTS = 48 };
#define PHYS 0x500000000ull   // 48 slots of 1 MiB that a segment may take, never read
#define MB (1ull << 20)
static uint8_t *place;   // where every virtual pool is reserved, one after another
static pool_t pool;
static uint64_t next_buf = 1;
static void pool_open(void) {
    struct vpool *v = calloc(1, sizeof *v);
    void *a = mmap(place, PAGES * 4096, PROT_NONE, MAP_ANON | MAP_PRIVATE | (place ? MAP_FIXED : 0), -1, 0); assert(a != MAP_FAILED);
    place = a; *v = (struct vpool){.base = place, .len = PAGES * 4096, .size = PAGES * 4096, .pt = calloc(1, sizeof(vpte *))};
    pthread_mutex_lock(&g_vp_mu);
    if (!g_vp) g_vp = malloc(sizeof *g_vp);
    g_vp[0] = v; g_nvp = 1; pool.vp = v;
    pthread_mutex_unlock(&g_vp_mu);
}
static void map(int at, int n, uint64_t to) { pthread_mutex_lock(&g_vp_mu); if (pool.vp) vpt_set(pool.vp, at * 4096ull, n * 4096ull, (const uint8_t *)(uintptr_t)to); pthread_mutex_unlock(&g_vp_mu); }
static void seg_add(int slot, uint64_t bytes) {
    seg_t s = {.lo = PHYS + slot * MB, .hi = PHYS + slot * MB + bytes, .buf = next_buf++, .head = slot * 16};
    pthread_rwlock_wrlock(&g_rw); sg_insert(&s); pthread_rwlock_unlock(&g_rw);
}
static void seg_del(int slot) {   // as detach
    pthread_rwlock_wrlock(&g_rw); int i = sg_find(PHYS + slot * MB);
    if (i >= 0 && g_sg[i].lo == PHYS + slot * MB) { atomic_fetch_add(&g_sg_gen, 1); memmove(&g_sg[i], &g_sg[i + 1], (size_t)(g_nsg - i - 1) * sizeof *g_sg); g_nsg--; }
    pthread_rwlock_unlock(&g_rw);
}
static uint64_t truth(uint64_t a, uint64_t n, uint64_t *buf, uint64_t *off, uint64_t *p) {   // from the tables alone
    *p = a;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < g_nsg; i++) if (*p >= g_sg[i].lo && *p < g_sg[i].hi) { *buf = g_sg[i].buf; *off = *p - g_sg[i].lo + g_sg[i].head; return n < g_sg[i].hi - *p ? n : g_sg[i].hi - *p; }
        if (pass || !(n = nvn_sparse_buffer_run(a, n, p))) return 0;
    }
    return 0;
}
static void check(uint64_t a, uint64_t n) {
    uint64_t b = 0, o = 0, p = 0, wb = 0, wo = 0, wp = 0, want = truth(a, n, &wb, &wo, &wp), got = vka_buffer_run(a, n, &b, &o, &p);
    assert(got == want && (!got || (b == wb && o == wo && p == wp)));
}
// Two states in turn: the page at 0 on slot 1 or slot 2, and slot 1's segment only in the first. A reader that saw no change around its lookup must have the state's answer
static _Atomic uint64_t seq, stable; static _Atomic int stop;
static void *flip(void *x) {
    for (int i = 0; i < 20000 || atomic_load(&stable) <= 100; i++) {   // on a busy machine until the reader had its turns too
        atomic_fetch_add(&seq, 1);   // odd: changing
        if (i & 1) { seg_add(1, 4096); map(0, 1, PHYS + MB); } else { map(0, 1, PHYS + 2 * MB); seg_del(1); }
        atomic_fetch_add(&seq, 1);
        for (int w = 0; w < 200; w++) atomic_load(&seq);
    }
    atomic_store(&stop, 1); return NULL;
}
int main(void) {
    vka_mem_rec_thread(); srand(788); pool_open();
    int have[SLOTS] = {0};
    for (int i = 0; i < 60000; i++) {
        switch (rand() % 12) {
        case 0: case 1: { int s = rand() % SLOTS; if (have[s]) seg_del(s); else seg_add(s, (1 + rand() % 256) * 4096ull); have[s] ^= 1; break; }
        case 2: { int at = rand() % PAGES, n = 1 + rand() % (PAGES - at); map(at, n, rand() % 4 ? PHYS + (rand() % SLOTS) * MB + (rand() % 8) * 4096ull : 0); break; }
        case 3: if (rand() % 8 == 0) { if (pool.vp) { vpool_release(&pool); g_nvp = 0; } else pool_open(); } break;   // finalized, and a new pool at the same address with nothing mapped
        case 4: if (rand() % 64 == 0) { keep = !keep; vka_mem_rec_thread(); } break;   // switched while the game runs
        }
        for (int k = 0; k < 6; k++) {   // few addresses, so that most repeat
            check((uintptr_t)place + (rand() % 12) * 8192ull + (rand() % 2) * 256, (1 + rand() % 3) * 4096ull);
            check(PHYS + (rand() % SLOTS) * MB + (rand() % 4) * 128 * 1024ull, 65536);
        }
    }
    keep = 1; vka_mem_rec_thread();
    // With nothing changing, a repeat takes no lock and walks no page table
    if (!pool.vp) pool_open();
    if (!have[3]) seg_add(3, MB); map(5, 1, PHYS + 3 * MB);
    uint64_t s0, w0, s1, w1, b, o;
    assert(vka_buffer_run((uintptr_t)place + 5 * 4096, 256, &b, &o, NULL) == 256); vka_mem_lookup_counts(&s0, &w0);
    for (int i = 0; i < 100; i++) assert(vka_buffer_run((uintptr_t)place + 5 * 4096, 256, &b, &o, NULL) == 256);
    vka_mem_lookup_counts(&s1, &w1); assert(s1 == s0 && w1 == w0);
    keep = 0; vka_mem_rec_thread();
    for (int i = 0; i < 100; i++) assert(vka_buffer_run((uintptr_t)place + 5 * 4096, 256, &b, &o, NULL) == 256);
    vka_mem_lookup_counts(&s1, &w1); assert(s1 >= s0 + 100 && w1 == w0 + 100);
    keep = 1; vka_mem_rec_thread();
    // Another thread changes the tables meanwhile
    for (int s = 0; s < SLOTS; s++) seg_del(s);
    seg_add(2, 4096); seg_add(1, 4096); map(0, 1, PHYS + MB);
    pthread_t t; assert(!pthread_create(&t, NULL, flip, NULL));
    while (!atomic_load(&stop)) {
        uint64_t before = atomic_load(&seq), p = 0, n = vka_buffer_run((uintptr_t)place, 256, &b, &o, &p), direct = vka_addr_run(PHYS + MB, 16, &b, &o);
        if (before & 1 || atomic_load(&seq) != before) continue;
        int first = !(before / 2 & 1); stable++;
        assert(n == 256 && p == PHYS + (first ? 1 : 2) * MB && direct == (first ? 16 : 0));
    }
    pthread_join(t, NULL); assert(stable > 100);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "keep.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined", "-pthread", source, "-o", exe], check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
