#define DM_VK_GEOM_TRIAL 1
#define DM_VK_SPARSE_GEOMETRY 1
#include "memory_host.h"
#include "vka_mem_parts.h"
static int probes;
static int shader_find(uint64_t a, uint64_t n, uint64_t *lo, uint64_t *hi) {
    probes++; *lo = 0x8000; *hi = 0xa000; return 1;
}

#define shp_find shader_find
#include "vka_memgeo.c"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "vka_drawbind.c"
#undef shp_find

pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
pool_ent *g_pool;
int g_npool;
static void origin(void) {
    pool_ent pools[] = {{.mem=0x8000, .size=0x2000, .lazy=1}, {.mem=0x9000, .size=0x1000, .lazy=1}};
    g_pool = pools;
    g_npool = 2;
    V.null_desc = 1;
    dmsh_vk_entry e = {.bind_count = 1};
    dmsh_vk_bind b = {.set = DMSH_VK_SET_DRAW, .binding = 4, .desc = 7, .kind = DMSH_VK_KIND_SBUF_UBO, .reg = 2, .off = 32};
    vka_shader s = {.key=1, .e=&e, .b=&b};
    vka_res r = {.binding = 4, .desc = 7, .addr = 0x8200, .flags = DMSH_VK_BF_RW};
    ssbo_origin(&s, 5, &r);
    ssbo_origin(&s, 5, &r);
    assert(probes == 1);
    char pool[112];
    vka_storage_pool(0x9000, pool, sizeof pool);
    assert(!strcmp(pool, "overlapping pools"));
    vka_storage_pool(0xa000, pool, sizeof pool);
    assert(!strcmp(pool, "no pool"));
}

enum { PG = 4096, PAGES = 256, BUFS = 40000 };
static uint64_t frame;
static seg_t segment[] = {{.lo=0x1000, .hi=0x1000 + 65536ull * PG, .buf=(VkBuffer)1, .mem=(VkDeviceMemory)5, .allocation=65536ull * PG, .serial=1}};
seg_t *g_sg = segment;
int g_nsg = 1;
int sg_find(uintptr_t a) {
    int k = -1;
    while (k + 1 < g_nsg && g_sg[k + 1].lo <= a) k++;
    return k;
}
uint64_t vka_frame(void) { return frame; }
static const uint64_t BASE = 1ull << 40;
static uint64_t gen = 1, seg = 1, fin = 1, fence = 1, done, va, page[PAGES], log_[65536];   // log_: the page each change touched
static struct { uint64_t lo, n, used, serial, page[PAGES]; int live; } B[BUFS];
static unsigned made, live;
static struct { uint64_t f; void (*fn)(void *); char d[64]; } Q[4096]; static int nq;
uint64_t vka_mem_gen(void) { return seg; }
uint64_t nvn_sparse_gen(void) { return gen; }
uint64_t nvn_pool_fin(void) { return fin; }
uint64_t vka_rp_fence(void) { return fence; }
uint64_t vka_rp_prep_fence(void) { return fence; }
uint64_t vka_fence_last(void) { return fence; }
uint64_t vka_done(void) { return done; }
uint64_t nvn_sparse_index_remaining(uint64_t a) { return BASE + PAGES * PG - a; }
int vks_va_take(uint64_t n) { if (va + n > V.props.limits.sparseAddressSpaceSize) return 0; va += n; return 1; }
void vks_va_give(uint64_t n) { assert(va >= n); va -= n; }
uint64_t vks_va_free(void) { return V.props.limits.sparseAddressSpaceSize - va; }
int vka_after_copy(uint64_t f, void (*fn)(void *), const void *d, size_t n) { assert(nq < 4096 && n <= 64); Q[nq].f = f; Q[nq].fn = fn; memcpy(Q[nq++].d, d, n); return 1; }
int vka_geometry_queue(VkBuffer b, const VkSparseMemoryBind *s, unsigned n) { (void)s; return B[(uintptr_t)b].live && n; }
int nvn_geometry_walk(uint64_t a, uint64_t n, uint64_t (*r)[3], unsigned cap, uint64_t *m) { *m = n;
    // each page's row carries its content's version in the physical address (one segment covers them all)
    unsigned k = 0; for (uint64_t i = 0; i < n; i += PG) { uint64_t p = 0x1000 + (page[(a - BASE + i) / PG] % 65536) * PG;
        if (k && r[k - 1][1] + r[k - 1][2] == p) r[k - 1][2] += PG; else { assert(k < cap); r[k][0] = i; r[k][1] = p; r[k++][2] = PG; } }
    return (int)k; }
int nvn_geometry_disjoint(uint64_t lo, uint64_t hi, uint64_t *v) {
    if (gen - *v > 64) return 0;
    for (uint64_t g = *v + 1; g <= gen; g++) if (BASE + log_[g] * PG >= lo && BASE + log_[g] * PG < hi) return 0;
    *v = gen; return 1;
}
static int churn;   // 1: memory is placed, 2: a pool is freed while a view is made
int nvn_sparse_buffer_candidate(uint64_t a) { return a >= BASE; }
int vka_geometry_capable(void) { return 1; }
void nvn_geometry_retry(int on) { (void)on; }
static VkResult create(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *x, VkBuffer *b) { (void)d; (void)x; seg += churn == 1; fin += churn == 2; *b = (VkBuffer)(uintptr_t)++made; assert(made < BUFS); B[made].n = i->size; B[made].live = 1; live++; return 0; }
static void destroy(VkDevice d, VkBuffer b, const VkAllocationCallbacks *x) { (void)d; (void)x; assert(B[(uintptr_t)b].live && B[(uintptr_t)b].used <= done); B[(uintptr_t)b].live = 0; live--; }
static void needs(VkDevice d, VkBuffer b, VkMemoryRequirements *m) { (void)d; *m = (VkMemoryRequirements){B[(uintptr_t)b].n, 4096, 1}; }
static VkBuffer use(unsigned p, unsigned n) {   // a view of n pages at p, checked against the memory of this moment
    VkBuffer b; VkDeviceSize o; unsigned was = made;
    int r = geo_resolve(BASE + p * PG, n * PG, 1, GEO_STORAGE, &b, &o, fence, fin); if (r != 1) return 0;
    assert(B[(uintptr_t)b].live);
    if (made != was) { B[(uintptr_t)b].lo = p - o / PG; memcpy(B[(uintptr_t)b].page, page, sizeof page); B[(uintptr_t)b].serial = g_sg[0].serial; }
    assert(B[(uintptr_t)b].serial == g_sg[0].serial && B[(uintptr_t)b].lo * PG + o == p * PG && o + n * PG <= B[(uintptr_t)b].n);
    for (unsigned i = p; i < p + n; i++) assert(B[(uintptr_t)b].page[i] == page[i]);
    B[(uintptr_t)b].used = fence; return b;
}
static void finish(uint64_t f) {   // the GPU is through with fence f
    int k = 0; done = f; int n = nq; nq = 0;
    for (; k < n; k++) if (Q[k].f <= f) Q[k].fn(Q[k].d); else Q[nq++] = Q[k];
}
static void place(void) { g_sg[0].serial = ++seg; }
static void remap(unsigned p) { log_[++gen] = p; page[p] = gen; }
static void lifetime(void) {
    vk.vkCreateBuffer = create;
    vk.vkDestroyBuffer = destroy;
    vk.vkGetBufferMemoryRequirements = needs;
    V.props.limits.sparseAddressSpaceSize = 4096 * PG;
    VkBuffer a = use(10, 4); assert(a);
    finish(fence++); assert(use(10, 4) == a);              // the GPU caught up: the view is still there
    finish(fence++); remap(100); assert(use(10, 4) == a);  // a change elsewhere
    remap(12); VkBuffer b = use(10, 4); assert(b && b != a && B[(uintptr_t)a].live);   // one inside it, while the GPU still reads the old view
    finish(fence++); assert(!B[(uintptr_t)a].live && B[(uintptr_t)b].live);
    set_number("DM_VK_GEO_REMAKE", 3); frame = 2; assert(use(10, 4) == b);         // DM_VK_GEO_REMAKE: not old enough yet
    fence++; frame = 3; VkBuffer c = use(10, 4); assert(c && c != b && B[(uintptr_t)b].live);   // remade though its pages stand, while the GPU still reads the old one
    finish(fence++); assert(!B[(uintptr_t)b].live && B[(uintptr_t)c].live); frame = 5; assert(use(10, 4) == c); finish(fence++); set_number("DM_VK_GEO_REMAKE", 0); frame = 99; assert(use(10, 4) == c); finish(fence++); b = c;
    seg++; assert(use(10, 4) == b); fin++; assert(use(10, 4) == b); finish(fence++); assert(B[(uintptr_t)b].live && geo_kept);   // memory placed or freed elsewhere, a pool finalized: still the same memory
    set_number("DM_VK_GEO_SAME", 0); seg++; c = use(10, 4); assert(c != b); finish(fence++); assert(!B[(uintptr_t)b].live); set_number("DM_VK_GEO_SAME", 1); b = c;            // DM_VK_GEO_SAME=0: made again
    pthread_rwlock_wrlock(&g_rw); assert(geo_same(&(geo_view){.lo = BASE, .hi = BASE + PG}, 1) == -1); pthread_rwlock_unlock(&g_rw);   // the table is busy: not waited for
    place(); assert(use(10, 4) != b); finish(fence++); assert(!B[(uintptr_t)b].live && geo_differs);   // its own memory went, and came back at the same address with the same handle
    place(); vka_geometry_stats(0); assert(!live && !va);                    // no use since: nothing stays pinned
    for (unsigned i = 0; i < 100; i++) { assert(use(i, 1 + i % 3)); finish(fence++); assert(live <= 32); }
    set_number("DM_VK_GEO_SAME", 0); for (churn = 1; churn < 3; churn++) {                  // something changes during every try: a whole view all the same, for this use alone
        VkBuffer s, t; VkDeviceSize o; assert(vka_geometry_view(BASE + 10 * PG, 4 * PG, 1, GEO_STORAGE, &s, &o) == 1 && B[(uintptr_t)s].live && B[(uintptr_t)s].n >= 4 * PG && !o); B[(uintptr_t)s].used = fence;
        assert(!vka_geometry_view(BASE + 10 * PG, 4 * PG, 1, 0, &t, &o));   // vertex views keep their rule
        finish(fence++); vka_geometry_stats(0); assert(!B[(uintptr_t)s].live);
    }
    churn = 0; set_number("DM_VK_GEO_SAME", 1);
    vka_geometry_stats(0); V.props.limits.sparseAddressSpaceSize = va; V.props.limits.sparseAddressSpaceSize += 8 * PG;
    assert(use(0, 200) == 0 && !live && !va);              // short of address space: idle views go first (this one never fits)
    V.props.limits.sparseAddressSpaceSize = 100 * PG;
    assert(use(0, 40)); finish(fence++); assert(live); assert(use(100, 30)); finish(fence++); assert(!live);   // over half of it: left to sparse images
    V.props.limits.sparseAddressSpaceSize = 600 * PG; srand(1);
    for (int i = 0; i < 60000; i++) {
        int k = rand() % 100;
        if (k < 70) { unsigned p = rand() % 24 * 8; use(p, 8 + rand() % 3 * 8); }
        else if (k < 80) { fence++; if (nq > 3000) finish(fence - 1); }
        else if (k < 95) { if (fence - 1 > done) finish(done + 1 + rand() % (fence - 1 - done)); }
        else if (k < 98) { if (gen < 65535) remap(rand() % PAGES); }
        else if (k == 98) { if (!(rand() % 4)) { if (rand() % 4) seg++; else place(); } } else if (!(rand() % 8)) fin++;
        assert(va <= 600 * PG && live <= 64 + geo_untracked);
    }
    finish(fence++); place(); vka_geometry_stats(0); assert(!live && !va && !geo_active && !geo_active_bytes);
    assert(geo_shared > 1000 && made > 100 && geo_kept > 100 && geo_differs > 10);
}
static void gaps(void) {
    seg_t two[] = {{.lo=0x10000, .hi=0x12000, .buf=(VkBuffer)1, .mem=(VkDeviceMemory)5, .allocation=0x2000},
                   {.lo=0x20000, .hi=0x21000, .buf=(VkBuffer)1, .mem=(VkDeviceMemory)6, .allocation=0x1000}};
    g_sg = two;
    g_nsg = 2;
    seg = 3;
    // 0x10000 to 0x21000 is placed at both ends only. Storage keeps both ends at their own offsets; geometry refuses the view.
    uint64_t rows[1][3] = {{0x4000, 0x10000, 0x12000}}, gen;
    VkSparseMemoryBind b[8];
    unsigned n = 0; const char *why; int gaps = 0; uint64_t key;
    assert(!geo_translate(rows, 1, b, &n, &why, &gen, NULL, &key, 0) && !strcmp(why, "segment-gap"));
    n = 0;
    assert(geo_translate(rows, 1, b, &n, &why, &gen, &gaps, &key, 0) && gaps && n == 2 && gen == 3);
    assert(b[0].resourceOffset == 0x4000 && b[0].size == 0x2000 && b[0].memory == (VkDeviceMemory)5);
    assert(b[1].resourceOffset == 0x14000 && b[1].size == 0x1000 && b[1].memory == (VkDeviceMemory)6);
}

int main(int argc, char **argv) {
    if (!strcmp(argv[1], "gaps")) gaps();
    else if (!strcmp(argv[1], "origin")) origin();
    else if (!strcmp(argv[1], "lifetime")) lifetime();
    else abort();
}
