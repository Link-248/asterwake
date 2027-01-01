#include "fixture.h"
static int fail_alloc;
#define calloc(n,s) (fail_alloc ? NULL : calloc(n,s))
#include "vka_pso_parts.h"
#include <unistd.h>
#include <zlib.h>
static uint64_t now = 70000000000ull, avail = 4096, total;
static int reads, destroyed, loads, attempts, started, made, lookups, stores;
static void *live[4098];
static unsigned char blob = 9;
static int damaged;
static VkResult load(VkDevice dev, const VkPipelineCacheCreateInfo *i, const VkAllocationCallbacks *a, VkPipelineCache *cache) {
    *cache = (VkPipelineCache)(uintptr_t)++loads;
    return damaged && !(loads % 2) ? VK_ERROR_INITIALIZATION_FAILED : VK_SUCCESS;
}
static void destroy(VkDevice dev, VkPipeline p, const VkAllocationCallbacks *a) { destroyed++; }
static void drop(VkDevice dev, VkPipelineCache p, const VkAllocationCallbacks *a) {}
uint64_t now_ns(void) { return now; }
uint64_t vka_mem_total(void) { return total; }
static int link_parts(void) {
    if (!t_part_pc[0] && t_part_pc[1]) { made = 2; return 0; }
    return 1;
}
#define vka_shader_same(...) ((void)0)
#define vka_memu_fragment_slot(...) 0
#define gpl_made(...) made
#define gpl_shader_parts(...) link_parts()
// The index is already open. Supply its bytes without a store on disk.
#define pthread_once(...) ((void)0)
#define pread(fd, b, n, off) (memset(b, blob, n), (ssize_t)(n))
#define uncompress(b, n, z, len) (memset(b, 0, *(n)), Z_OK)
#include "vka_psoparts.c"
#undef gpl_made
#undef gpl_shader_parts
#undef pread
#undef uncompress
static void **slot_of(const void *key, uint64_t h) {
    assert(!memcmp(key, "key", 4) && h && h <= 4097);
    return &live[h];
}
static int install_part(void);
static uint64_t available(void) { reads++; return avail; }
#define mem_avail_mb available
#define km_slot(m,k,h) slot_of(k,h)
#define vka_compiler_thread(th,fn,slot) (++attempts == 1)
#define pthread_detach(th) (++started)
#define vka_shader_by_key(k) (++lookups, (vka_shader *)NULL)
#define vkla_prog_has(...) 0
#define vkla_prog_add(...) ((void)0)
#define vkla_last_get(...) NULL
#define pad_start_of(...) 1
#define binds_last(...) 0
#define part_layout_of(...) ((vka_layout){.id=1})
#define vka_layout_of(...) 1
#define vkla_guess(...) 0
#define parts_has(...) 1
#define unf_has(...) 0
int vka_free_parts;
int vka_depth_zero(void) { return 0; }
#define gettid() 0
// Stop at layout construction after publishing one speculative part.
#define pstate_fill(...) install_part()
#define pstate_free free
#define pc_host_sync() 0
#include "vka_psolib.c"
pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_rwlock_t g_pc_access = PTHREAD_RWLOCK_INITIALIZER;
VkPipelineCache g_pc;
int g_pw_room;
static int install_part(void) {
    int i = 1023 + ++stores;
    live[i] = LIB_BUSY;
    assert(lib_publish(&live[i], (VkPipeline)((uintptr_t)i << 8), PART_CACHED, L_PRE, "key", 4, i));
    return 0;
}
static void index_parts(pstate *p, vka_gkey *k, gpl_parts *g) {
    static uint32_t index[8];
    memset(index, 0, sizeof index);
    g_pt_slot = index; g_pt_cap = 8;
    for (int i = 0; i < 2; i++) {
        g_pt[i].id = pt_name(p, k, g, i);
        *pt_find(g_pt[i].id) = i+1;
    }
}
int main(int argc, char **argv) {
    V.gpl = 1;
    if (argc > 1 && !strcmp(argv[1], "compile")) {
        set_number("DM_VK_PSO_LIBS_AHEAD", 1);
        g_pt_raw = 512ull << 20;
        la_one(&(la_job){.n=1, .key={7}});
        assert(lookups == 1 && g_la_unres == 1 && !g_la_budget && !reads);
        return 0;
    }
    set_number("DM_VK_PARTS", 1);
    vk.vkCreatePipelineCache = load; vk.vkDestroyPipelineCache = drop; vk.vkDestroyPipeline = destroy;
    ptrec records[2] = {0};
    g_pt = records; g_pt_n = 2;
    for (int i = 0; i < 2; i++) {
        g_pt[i].len = 1; g_pt[i].raw = 100;
        g_pt[i].sum = vka_pw_fnv(&blob, 1, VKA_PW_FNV0);
    }
    int opt_ahead = argc > 1;
    if (opt_ahead) set_number("DM_VK_PSO_LIBS_AHEAD_MB", 512);   // restart-only switch, including an explicit 512
    uint64_t start = now;
    void *slot = LIB_BUSY;
    t_part_pc[0] = (VkPipelineCache)1; t_part_raw[0] = 100;
    lib_publish(&slot, NULL, PART_CACHED, L_PRE, "key", 4, 1);
    assert(!slot && !parts_bytes());
    slot = LIB_BUSY;
    lib_publish(&slot, NULL, 0, L_PRE, "key", 4, 1);
    assert(slot == LIB_REFUSED);
    slot = LIB_BUSY;
    lib_publish(&slot, (void *)3, 0, L_PRE, "key", 4, 1);
    assert(slot == (void *)3);
    slot = LIB_BUSY;
    lib_publish(&slot, (void *)4, PART_CACHED, L_FS, "key", 4, 1);
    assert(slot == (void *)4 && !g_pl_parts);
    slot = LIB_BUSY;
    lib_publish(&slot, (void *)5, PART_CACHED, L_PREFS, "key", 4, 1);
    assert(slot == (void *)5 && !g_pl_parts && !parts_bytes());
    // If there is no room for the tracking record, the caller must release the handle.
    slot = LIB_BUSY; fail_alloc = 1;
    assert(!lib_publish(&slot, (void *)6, PART_CACHED, L_PRE, "key", 4, 1));
    assert(!slot && !g_pl_parts && !parts_bytes());
    fail_alloc = 0;
    for (int i = 1; i <= 4096; i++) {
        now = i;
        live[i] = LIB_BUSY;
        lib_publish(&live[i], (void *)((uintptr_t)i << 8), PART_CACHED, L_PRE, "key", 4, i);
    }
    now = start;
    assert(g_pl_parts == 4096 && parts_bytes() == 409600);
    assert(!la_over_budget());
    la_sweep();
    assert(g_pl.n == 4096 && !destroyed && reads == 1);
    g_pt_raw = 448ull << 20; now += 1000000000;   // near the 512 MiB that may be loaded ahead, with memory to spare
    live[2] = (void *)7;   // a replacement in the same slot must survive
    la_sweep();
    assert(g_pl.n == 3840 && destroyed == 256 && !la_over_budget());
    assert(!live[1] && live[2] == (void *)7 && !live[256] && live[257]);
    live[2] = NULL;
    // Reload the same 256 evicted parts on demand. Repeated references add no second charge.
    g_pt_raw = 384000; destroyed = 0; reads = 1;
    for (int i = 1; i <= 256; i++) {
        void *lib = (void *)((uintptr_t)i << 8);
        live[i] = LIB_BUSY;
        lib_publish(&live[i], lib, PART_CACHED, L_PRE, "key", 4, i);
        // The work completed after a replacement took the slot. Neither a success nor a failure may displace it.
        lib_publish(&live[i], (void *)((uintptr_t)lib + 1), PART_CACHED, L_PRE, "key", 4, i);
        lib_publish(&live[i], NULL, PART_CACHED, L_PRE, "key", 4, i);
        assert(live[i] == lib);
    }
    t_part_pc[0] = NULL; t_part_raw[0] = 0;
    assert(g_pl_parts == 4096 && parts_bytes() == 409600);
    now += 1000000000; avail = 2047; la_sweep();
    assert(la_over_budget() && reads == 2 && g_pl.n == 4096 && !destroyed);   // nothing more is loaded, nothing goes back
    now += 1000000000; avail = 1535;
    la_sweep();
    assert(la_over_budget() && reads == 3 && g_pl.n == 3840 && destroyed == 256 && parts_bytes() == 384000);
    for (int i = 0; i < 10000; i++) la_sweep();
    assert(g_pl.n == 3840 && reads == 3);
    now += 1000000000; avail = 1663; la_sweep();
    assert(g_pl.n == 3584 && la_over_budget() && reads == 4);
    now += 1000000000; avail = 1664; la_sweep();
    assert(g_pl.n == 3584 && reads == 5);
    now += 1000000000; avail = 0; la_sweep();
    assert(g_pl.n == 3328 && !la_over_budget() && reads == 6);
    // Both a link and the time-limited frame load, each with the next memory reading overdue.
    dmsh_vk_entry e = {0}; vka_shader sh = {.chash=1, .e=&e}; pstate p = {.sh = {&sh, &sh}}; gpl_parts g = {0}; vka_gkey k = {0};
    index_parts(&p, &k, &g);
    // A transient thread failure must neither block demand loads nor permanently disable the sweeper.
    for (int i = 0; i < 10; i++) assert(parts_load(&p, &k, &g, i & 1));
    assert(attempts == 1 && !started);
    for (int i = 10; i < 1000; i++) { now += 1000000000; assert(parts_load(&p, &k, &g, i & 1)); }
    assert(loads == 2000 && reads == 6);
    assert(attempts == 2 && started == 1);   // even if no prefetch ever supplied a key
    p.sh[2] = &sh; index_parts(&p, &k, &g);
    assert(parts_load(&p, &k, &g, 1) && loads == 2002 && reads == 6);
    // An old store only has the pixel part. The frame defers the draw and the worker
    // still takes that part, without counting a usable cache as a state mismatch.
    *pt_find(g_pt[0].id) = 0;
    assert(!parts_load(&p, &k, &g, 1) && loads == 2002);
    assert(!parts_load(&p, &k, &g, 0) && loads == 2003 && made == 2);
    assert(g_pt_loads == 1002 && !g_pt_bad && !g_pt_other);
    // One valid cache and one damaged cache on the frame path. Neither becomes a library.
    *pt_find(g_pt[0].id) = 1; made = 0; damaged = 1;
    uint64_t held = parts_bytes();
    for (int i = 0; i < 50; i++) assert(!parts_load(&p, &k, &g, 1));
    assert(g_pt_bad == 50 && parts_bytes() == held);
    assert(!t_part_pc[0] && !t_part_pc[1] && !t_part_raw[0] && !t_part_raw[1]);
    // A concurrent winner can also leave the caller with no new libraries to charge.
    damaged = 0;
    assert(parts_load(&p, &k, &g, 0) && parts_bytes() == held);
    // Speculation must not materialize a shader for a load we already know we have to skip.
    la_job job = {.n = 1, .key = {7}};
    g_pt_raw = 0; now += 1000000000; avail = 2047;
    la_one(&job);
    assert(!lookups && g_la_budget == 1 && !g_la_unres && reads == 7);
    now += 1000000000; avail = 2048;
    la_one(&job);
    assert(lookups == 1 && g_la_unres == 1 && g_la_budget == 1 && reads == 8);
    now += 1000000000; g_pt_raw = 512ull << 20;
    la_one(&job);
    assert(lookups == 1 && g_la_budget == 2 && reads == 9);
    // Do not evict a library while a draw is linking. Retry on the next sweep.
    avail = 1024; g_pt_raw = held;
    assert(!pthread_rwlock_rdlock(&g_lib_use));
    now += 1000000000; la_sweep();
    assert(g_pl_parts == 3328 && parts_bytes() == held);
    assert(!pthread_rwlock_unlock(&g_lib_use));
    now += 1000000000; la_sweep();
    assert(g_pl_parts == 3072 && parts_bytes() == held - 25600);
    // Only limit speculation once a large set of whole pipelines is actually ready.
    avail = 4096; now += 1000000000;
    total = 7073 * VKTL_MIB;
    set_number("DM_VK_RAM_SAVER", 2);
    for (int i = 0; i < 2047; i++) la_prewarmed(VKA_PW_GFX, 1);
    la_prewarmed(VKA_PW_CS, 1);
    la_prewarmed(VKA_PW_GFX, 0);
    assert(!la_over_budget());
    g_pw_room = 1; assert(la_store_limit(NAN) == (opt_ahead ? 0 : 1024)); g_pw_room = 0;
    la_prewarmed(VKA_PW_GFX, 1); set_number("DM_VK_RAM_SAVER", 0);
    assert(!la_over_budget());
    set_number("DM_VK_RAM_SAVER", 1);
    if (opt_ahead) {
        assert(!la_over_budget());
        set_number("DM_VK_PARTS_KEEP", 0);
        for (int i = 0; i < 12; i++) { now += 1000000000; la_sweep(); }
        assert(!g_pl_parts && !parts_bytes());
        return 0;
    }
    assert(la_store_limit(NAN) == 1024 && la_over_budget());
    total = 0;
    assert(la_store_limit(NAN) == 2048);
    set_number("DM_VK_PARTS_KEEP", -1);
    assert(!la_over_budget());
    unsetenv("DM_VK_PARTS_KEEP"); vka_env_gen++;
    for (int i = 0; i < 5; i++) { now += 1000000000; la_sweep(); }
    assert(g_pl_parts == 1792 && !la_over_budget());
    total = 9ull << 30;
    assert(la_over_budget());
    set_number("DM_VK_PARTS_KEEP", 2048);
    assert(!la_over_budget());
    unsetenv("DM_VK_PARTS_KEEP"); vka_env_gen++;
    ++total;
    assert(!la_over_budget());
    set_number("DM_VK_RAM_SAVER", 2);
    assert(la_over_budget());
    la_one(&job);
    assert(lookups == 1 && g_la_budget == 3);
    // Even over the limit a draw can load a part. Recent loads survive ordinary sweeps.
    int before = loads;
    assert(parts_load(&p, &k, &g, 1) && loads == before + 2);
    t_part_pc[0] = (VkPipelineCache)1; t_part_raw[0] = 65536;
    live[4097] = LIB_BUSY;
    assert(lib_publish(&live[4097], (void *)0x100100, PART_CACHED, L_PRE, "key", 4, 4097));
    assert(live[4097] == (void *)0x100100 && g_pl_parts == 1793);
    avail = 1024;
    for (int i = 0; i < 9; i++) { now += 1000000000; la_sweep(); }
    assert(g_pl_parts == 512 && live[4097] == (void *)0x100100);
    set_number("DM_VK_PARTS_KEEP", 0);
    for (int i = 0; i < 2; i++) { now += 1000000000; la_sweep(); }
    assert(!g_pl_parts && !parts_bytes());
    // One stored shader, one missing stage supplied by the driver cache. A worker's
    // speculative library is reclaimable, but has no bytes in the store.
    set_number("DM_VK_RAM_SAVER", 0); unsetenv("DM_VK_PARTS_KEEP"); vka_env_gen++; avail = 4096; now += 1000000000;
    g_la_self = 1; t_part_pc[0] = NULL; t_part_raw[0] = 0;
    live[1] = LIB_BUSY;
    assert(lib_publish(&live[1], (void *)0x100, PART_CACHED, L_PRE, "key", 4, 1));
    assert(g_pl_parts == 1 && !parts_bytes());
    t_part_pc[0] = (VkPipelineCache)1; t_part_raw[0] = 100;
    for (int i = 2; i <= 1023; i++) {
        live[i] = LIB_BUSY;
        assert(lib_publish(&live[i], (void *)((uintptr_t)i << 8), PART_CACHED, L_PRE, "key", 4, i));
    }
    set_number("DM_VK_RAM_SAVER", 1); total = 7073 * VKTL_MIB;
    g_la_at[1] = &sh; g_la_at[2] = &sh;
    vka_shader *pixel[VKA_NSTAGE] = {NULL, &sh};
    la_alone(pixel, (uint64_t[5]){0, 1});
    assert(stores == 1 && g_pl_parts == 1024 && parts_bytes() == 102300);
    now += 61000000000ull; la_sweep();
    assert(!live[1] && !live[256] && live[257] && g_pl_parts == 768 && parts_bytes() == 76800);
    set_number("DM_VK_PARTS_KEEP", 0);
    for (int i = 0; i < 3; i++) { now += 1000000000; la_sweep(); }
    assert(!g_pl_parts && !parts_bytes());
}
