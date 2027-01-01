#define DM_VK_GEOM_TRIAL 1
#define DM_VK_SPARSE_GEOMETRY 1
#include "fixture.h"
#include "gpu/nvn_sparse.c"
#include "hle_nvn_parts.h"
#define mtl_pool_del(p) abort()
#include "hle_nvnstate.c"
#undef mtl_pool_del
static int reds;
#undef VRED_ONCE
#define VRED_ONCE(...) ((void)++reds)
#include "memory_host.h"
#ifdef __APPLE__
// Darwin does not keep a thread ID in the Android thread pointer register.
#define __builtin_thread_pointer() ((void *)pthread_self())
#endif
#include "vka_mem.c"

static uint8_t backing[16384];
static int calls;
void nvn_dirty_protect(const void *p, size_t n) {
    if (!(calls++ % 2)) assert(p == backing && n == 4096);
    else assert(p == backing + 8192 && n == 8192);
}
int nvn_dirty_since(const void *p, size_t n, uint64_t stamp) { return stamp == 0; }
static void protect_remap(void) {
    vpte *leaf = NULL;
    pool_t vp = {0};
    struct vpool v = {.base=backing, .size=sizeof backing, .len=sizeof backing, .pool=&vp, .pt=&leaf}, *list = &v;
    g_vp = &list;
    g_nvp = 1;
    vpt_set(&v, 0, sizeof backing, backing);
    uint64_t before = nvn_sparse_gen();
    vpt_set(&v, 4096, 4096, NULL);
    uint64_t after = nvn_sparse_gen();
    uint64_t a=(uintptr_t)backing;
    assert(nvn_sparse_protect_since(&vp,a,sizeof backing,before) && calls==2);
    assert(!nvn_sparse_protect_since(&vp,a,sizeof backing,after) && calls==4);
    nvn_sparse_protect(&vp,a,sizeof backing); assert(calls==6);
    assert(nvn_sparse_since(&vp,a,sizeof backing,before,1));
    assert(!nvn_sparse_since(&vp,a,sizeof backing,after,1));
    assert(nvn_sparse_since(&vp,a,sizeof backing,after,0));
    assert(nvn_sparse_any(&vp,a,sizeof backing) && !nvn_sparse_any(&vp,a+4096,4096));
    assert(nvn_sparse_mapped(&vp,a,4096) && !nvn_sparse_mapped(&vp,a,sizeof backing));
    // Presence needs only the first backed page, even if a physical run continues.
    assert(nvn_sparse_any(&vp,a+4095,2));
    assert(nvn_sparse_any(&vp,a+4096,12288));
    assert(!nvn_sparse_any(&vp,a+4096,4096));
    assert(nvn_sparse_any(&vp,a+4096,4097));
    assert(nvn_sparse_any(NULL,a,sizeof backing)); // looked up by address
    assert(!nvn_sparse_any(&vp,a+sizeof backing,1));
    assert(nvn_sparse_since(&vp,a+sizeof backing,1,3,1));
    assert(nvn_sparse_protect_since(&vp,a+sizeof backing,1,3) && calls==6);
    assert(!nvn_sparse_any(&vp,a+1,0));
    free(leaf);
}

enum { WALK_PAGES = 4 * VPT_LEAF + 37, ROWS = WALK_PAGES };   // the pool ends inside a leaf
#define BASE 0x40000000ull
static uint64_t want[WALK_PAGES], rows[ROWS][3], got[WALK_PAGES];
static void spread(int n, uint64_t base) {   // rows back to one physical address per page
    memset(got, 0, sizeof got);
    for (int i = 0; i < n; i++) {
        if (i) assert(rows[i][0] > rows[i - 1][0] + rows[i - 1][2] || rows[i][1] != rows[i - 1][1] + rows[i - 1][2] || rows[i][0] != rows[i - 1][0] + rows[i - 1][2]);   // runs are whole
        for (uint64_t o = 0; o < rows[i][2]; o += 4096) got[(rows[i][0] - base + o) >> 12] = rows[i][1] + o;
    }
}
static void page_walk(void) {
    static vpte *leaves[WALK_PAGES / VPT_LEAF + 1];
    struct vpool v = {.base = (uint8_t *)(uintptr_t)BASE, .len = WALK_PAGES * 4096ull, .size = WALK_PAGES * 4096ull, .pt = leaves}, *list = &v;
    g_vp = &list; g_nvp = 1; srand(781);
    for (int round = 0; round < 400; round++) {
        int at = rand() % WALK_PAGES, n = 1 + rand() % (round % 3 ? 40 : WALK_PAGES - at); if (n > WALK_PAGES - at) n = WALK_PAGES - at;
        uint64_t to = rand() % 4 ? 0x100000000ull + (uint64_t)(rand() % 3 ? at : rand() % WALK_PAGES) * 4096 : 0;   // often the pages next to what is there already
        vpt_set(&v, at * 4096ull, n * 4096ull, (uint8_t *)(uintptr_t)to);
        for (int i = 0; i < n; i++) want[at + i] = to ? to + i * 4096ull : 0;
        int k = nvn_sparse_runs(rows, ROWS); assert(k <= ROWS); spread(k, BASE); assert(!memcmp(got, want, sizeof got));
        int lo = rand() % WALK_PAGES, len = 1 + rand() % (WALK_PAGES - lo); uint64_t mapped, count = 0;
        k = nvn_geometry_walk(BASE + lo * 4096ull, len * 4096ull, rows, ROWS, &mapped); assert(k >= 0); spread(k, 0);
        for (int i = 0; i < len; i++) { assert(got[i] == want[lo + i]); count += want[lo + i] != 0; }
        assert(mapped == count * 4096);
        for (int j = 0; j < 40; j++) {
            uint64_t o = (uint64_t)rand() % (WALK_PAGES * 4096ull), ask = 1 + (uint64_t)rand() % (WALK_PAGES * 4096ull), p = 0, off = o & 4095;
            uint64_t run = sparse_run(BASE + o, ask, &p, BUF_REPLAY), full = 0;
            for (uint64_t i = o >> 12; i < WALK_PAGES && want[i] && want[i] == want[o >> 12] + (i - (o >> 12)) * 4096; i++) full += 4096;
            full = full ? full - off : 0; if (full > ask) full = ask;
            assert(run == full && (!run || p == want[o >> 12] + off));
        }
    }
    for (int i = 0; i <= WALK_PAGES / VPT_LEAF; i++) free(leaves[i]);
}

#undef BASE
static uint64_t lo[16], hi[16], bda[16];
static uint64_t device(uint64_t a, int n) { for (int i = 0; i < n; i++) if (a >= lo[i] && a < hi[i]) return bda[i] + (a - lo[i]); return 0; }
static void pointer_table(void) {
    static seg_t segments[3];
    g_sg = segments;
    g_nsg = 3;
    // Two physical pools placed at 0x100000 (4 pages) and 0x104000 (2 pages, another device address), a third above the reservations.
    g_sg[0] = (seg_t){0x100000, 0x104000, .bda=0xA0000000};
    g_sg[1] = (seg_t){0x104000, 0x106000, .bda=0xB0000000};
    g_sg[2] = (seg_t){0x90000000, 0x90001000, .bda=0xC0000000};
    static vpte *pages[2][8];
    struct vpool v[2] = {{0}, {0}};
    for (int k = 0; k < 2; k++) {
        v[k].base = (uint8_t *)(uintptr_t)(0x40000000 + 0x10000000ull * k); v[k].len = v[k].size = 0x1000000; v[k].pt = pages[k];
    }
    g_vp = (struct vpool *[]){&v[0], &v[1]}; g_nvp = 2;
    uint64_t a = 0x40000000, b = 0x50000000;
    assert(vka_mem_chunks(lo, hi, bda, 15) == 3 && !device(a, 3));   // nothing mapped: the placed segments alone
    vpt_set(&v[0], 0x1000, 0x5000, (uint8_t *)0x101000);     // across both segments
    vpt_set(&v[0], 0x400000, 0x1000, (uint8_t *)0x100000);   // a second address of a placed page, after an absent leaf
    vpt_set(&v[1], 0x0, 0x3000, (uint8_t *)0x105000);        // one page placed, two not yet
    int n = vka_mem_chunks(lo, hi, bda, 15);
    assert(n == 7);
    for (int i = 1; i < n; i++) assert(hi[i - 1] <= lo[i]);   // sorted and disjoint: the shader searches it
    assert(device(0x100040, n) == 0xA0000040 && device(0x90000000, n) == 0xC0000000);
    assert(!device(a, n) && device(a + 0x1000, n) == 0xA0001000 && device(a + 0x3ffc, n) == 0xA0003ffc);
    assert(device(a + 0x4000, n) == 0xB0000000 && device(a + 0x5fff, n) == 0xB0001fff && !device(a + 0x6000, n));
    assert(device(a + 0x400010, n) == 0xA0000010);
    assert(device(b + 8, n) == 0xB0001008 && !device(b + 0x1000, n) && !device(b + 0x2000, n));
    vpt_set(&v[0], 0x2000, 0x1000, NULL);   // an unmapped page leads nowhere
    n = vka_mem_chunks(lo, hi, bda, 15);
    assert(!device(a + 0x2000, n) && device(a + 0x3000, n) == 0xA0003000);
    // Out of entries: every placed segment stays, some virtual runs do not, and it is reported.
    n = vka_mem_chunks(lo, hi, bda, 4);
    assert(n == 4 && reds && device(0x100000, n) && device(0x104000, n) && device(0x90000000, n));
    for (int i = 0; i < 2; i++) for (int j = 0; j < 8; j++) free(pages[i][j]);
}

enum { PAGES = 96, SLOTS = 48 };
#define PHYS 0x500000000ull   // 48 slots of 1 MiB that a segment may take, never read
#define MB (1ull << 20)
static uint8_t *reservation;   // where every virtual pool is reserved, one after another
static pool_t pool;
static uint64_t next_buf = 1;
static void pool_open(void) {
    struct vpool *v = calloc(1, sizeof *v);
    void *a = mmap(reservation, PAGES * 4096, PROT_NONE, MAP_ANON | MAP_PRIVATE | (reservation ? MAP_FIXED : 0), -1, 0); assert(a != MAP_FAILED);
    reservation = a; *v = (struct vpool){.base = reservation, .len = PAGES * 4096, .size = PAGES * 4096, .pt = calloc(1, sizeof(vpte *))};
    pthread_mutex_lock(&g_vp_mu);
    if (!g_vp) g_vp = malloc(sizeof *g_vp);
    g_vp[0] = v; g_nvp = 1; pool.vp = v;
    pthread_mutex_unlock(&g_vp_mu);
}
static void map(int at, int n, uint64_t to) { pthread_mutex_lock(&g_vp_mu); if (pool.vp) vpt_set(pool.vp, at * 4096ull, n * 4096ull, (const uint8_t *)(uintptr_t)to); pthread_mutex_unlock(&g_vp_mu); }
static void seg_add(int slot, uint64_t bytes) {
    seg_t s = {.lo = PHYS + slot * MB, .hi = PHYS + slot * MB + bytes, .buf = (VkBuffer)(uintptr_t)next_buf++, .head = slot * 16};
    pthread_rwlock_wrlock(&g_rw); sg_insert(&s); pthread_rwlock_unlock(&g_rw);
}
static void seg_del(int slot) {   // as detach
    pthread_rwlock_wrlock(&g_rw); int i = sg_find(PHYS + slot * MB);
    if (i >= 0 && g_sg[i].lo == PHYS + slot * MB) { atomic_fetch_add(&g_sg_gen, 1); memmove(&g_sg[i], &g_sg[i + 1], (size_t)(g_nsg - i - 1) * sizeof *g_sg); g_nsg--; }
    pthread_rwlock_unlock(&g_rw);
}
static uint64_t truth(uint64_t a, uint64_t n, VkBuffer *buf, uint64_t *off, uint64_t *p) {   // from the tables alone
    *p = a;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < g_nsg; i++) if (*p >= g_sg[i].lo && *p < g_sg[i].hi) { *buf = g_sg[i].buf; *off = *p - g_sg[i].lo + g_sg[i].head; return n < g_sg[i].hi - *p ? n : g_sg[i].hi - *p; }
        if (pass || !(n = nvn_sparse_buffer_run(a, n, p))) return 0;
    }
    return 0;
}
static void check(uint64_t a, uint64_t n) {
    VkBuffer b = NULL, wb = NULL; uint64_t o = 0, p = 0, wo = 0, wp = 0, want = truth(a, n, &wb, &wo, &wp), got = vka_buffer_run(a, n, &b, &o, &p);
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
static void lookups(void) {
    int keep = 1;
    vka_mem_rec_thread(); srand(788); pool_open();
    int have[SLOTS] = {0};
    for (int i = 0; i < 60000; i++) {
        switch (rand() % 12) {
        case 0: case 1: { int s = rand() % SLOTS; if (have[s]) seg_del(s); else seg_add(s, (1 + rand() % 256) * 4096ull); have[s] ^= 1; break; }
        case 2: { int at = rand() % PAGES, n = 1 + rand() % (PAGES - at); map(at, n, rand() % 4 ? PHYS + (rand() % SLOTS) * MB + (rand() % 8) * 4096ull : 0); break; }
        case 3: if (rand() % 8 == 0) { if (pool.vp) { vpool_release(&pool); } else pool_open(); } break;   // finalized, and a new pool at the same address with nothing mapped
        case 4: if (rand() % 64 == 0) { keep = !keep; set_number("DM_VK_LOOKUP_KEEP", keep); vka_mem_rec_thread(); } break;   // switched while the game runs
        }
        for (int k = 0; k < 6; k++) {   // few addresses, so that most repeat
            check((uintptr_t)reservation + (rand() % 12) * 8192ull + (rand() % 2) * 256, (1 + rand() % 3) * 4096ull);
            check(PHYS + (rand() % SLOTS) * MB + (rand() % 4) * 128 * 1024ull, 65536);
        }
    }
    keep = 1; set_number("DM_VK_LOOKUP_KEEP", keep); vka_mem_rec_thread();
    // With nothing changing, a repeat takes no lock and walks no page table
    if (!pool.vp) pool_open();
    if (!have[3]) seg_add(3, MB); map(5, 1, PHYS + 3 * MB);
    uint64_t s0, w0, s1, w1, o; VkBuffer b;
    assert(vka_buffer_run((uintptr_t)reservation + 5 * 4096, 256, &b, &o, NULL) == 256); vka_mem_lookup_counts(&s0, &w0);
    for (int i = 0; i < 100; i++) assert(vka_buffer_run((uintptr_t)reservation + 5 * 4096, 256, &b, &o, NULL) == 256);
    vka_mem_lookup_counts(&s1, &w1); assert(s1 == s0 && w1 == w0);
    keep = 0; set_number("DM_VK_LOOKUP_KEEP", keep); vka_mem_rec_thread();
    for (int i = 0; i < 100; i++) assert(vka_buffer_run((uintptr_t)reservation + 5 * 4096, 256, &b, &o, NULL) == 256);
    vka_mem_lookup_counts(&s1, &w1); assert(s1 >= s0 + 100 && w1 == w0 + 100);
    keep = 1; set_number("DM_VK_LOOKUP_KEEP", keep); vka_mem_rec_thread();
    // Another thread changes the tables meanwhile
    for (int s = 0; s < SLOTS; s++) seg_del(s);
    seg_add(2, 4096); seg_add(1, 4096); map(0, 1, PHYS + MB);
    pthread_t t; assert(!pthread_create(&t, NULL, flip, NULL));
    while (!atomic_load(&stop)) {
        uint64_t before = atomic_load(&seq), p = 0, n = vka_buffer_run((uintptr_t)reservation, 256, &b, &o, &p), direct = vka_addr_run(PHYS + MB, 16, &b, &o);
        if (before & 1 || atomic_load(&seq) != before) continue;
        int first = !(before / 2 & 1); stable++;
        assert(n == 256 && p == PHYS + (first ? 1 : 2) * MB && direct == (first ? 16 : 0));
    }
    pthread_join(t, NULL); assert(stable > 100);
}

static uint64_t base = 1ull << 40, size, asked, bytes;
int vka_geometry_view(uint64_t a, uint64_t n, unsigned w, int kind, VkBuffer *b, VkDeviceSize *o) {
    assert(kind == GEO_STORAGE && n <= 1ull << 30); asked = a; bytes = n; *b = (VkBuffer)9; *o = 0; return 1;
}
static void windows(void) {
    V.sb_range = 1 << 27;
    struct vpool v = {.base = (uint8_t *)(uintptr_t)base}, *list = &v;
    g_vp = &list;
    g_nvp = 1;
    // Neighbours share a window, each with a whole range behind it, up to the reservation's end.
    VkBuffer buf; VkDeviceSize off; uint64_t r = V.sb_range, first;
    v.len = v.size = size = 5 * r;
    assert(vka_storage_view(base + r + 0x140, r, &buf, &off) == r && off == 0x140 && asked == base + r && bytes == 2 * r);
    first = asked;
    assert(vka_storage_view(base + 2 * r - 16, r, &buf, &off) == r && asked == first && off == r - 16);
    assert(vka_storage_view(base + size - 64, r, &buf, &off) == 64 && asked + bytes == base + size);
    assert(!vka_storage_view(base + size, r, &buf, &off) && !vka_storage_view(base, 0, &buf, &off));
    V.sb_range = 1ull << 32; v.len = v.size = size = 3ull << 30;  // a driver with a 4 GiB range: the view stays within 1 GiB
    assert(vka_storage_view(base + 64, 1ull << 32, &buf, &off) == (1ull << 30) - 64);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "walk")) page_walk();
    else if (!strcmp(argv[1], "protect")) protect_remap();
    else if (!strcmp(argv[1], "table")) pointer_table();
    else if (!strcmp(argv[1], "lookup")) lookups();
    else if (!strcmp(argv[1], "windows")) windows();
    else abort();
}
