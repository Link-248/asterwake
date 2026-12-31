"""Exercise the store loader and the sweep with a counted memory reader and a stand-in driver."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import take
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


MODEL = r'''
#include <stdlib.h>
static int fail_alloc;
static void *test_calloc(size_t n, size_t size) { return fail_alloc ? NULL : calloc(n, size); }
#define calloc test_calloc
#include "vulkan/vka_partslive.h"
#undef calloc
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
static int opt_saver, opt_ahead;
static double opt_keep = NAN;
static int g_pw_room;
enum { VKA_PW_GFX = 1, VKA_PW_CS };
static int vka_env_str(const char *k, char *buf, size_t n) {
    assert(!strcmp(k, "DM_VK_PSO_LIBS_AHEAD_MB"));
    return opt_ahead;
}
#include "vulkan/vka_lowram.h"
static uint64_t total;
uint64_t vka_mem_total(void) { return total; }
#define VLOG(...) ((void)0)
#define VKA_ENV(k,d) (!strcmp(k, "DM_VK_RAM_SAVER") ? opt_saver : (d))
#define VKA_ENVF(k,d) (!strcmp(k, "DM_VK_PARTS_KEEP") ? opt_keep : (d))
#define VK_SUCCESS 0
#define VK_NULL_HANDLE NULL
typedef void *VkPipeline;
static uint64_t now = 70000000000ull, avail = 4096;
static int reads, destroyed, loads;
static uint64_t now_ns(void) { return now; }
static uint64_t mem_avail_mb(void) { reads++; return avail; }
static int compiling;
static int la_compile(void) { return compiling; }
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t g_lib_use = PTHREAD_RWLOCK_INITIALIZER, g_pc_access = PTHREAD_RWLOCK_INITIALIZER;
static int g_pc, g_lib[4];
static _Thread_local int g_la_self;
static _Atomic uint64_t g_la_made_pre, g_la_made_fs;
static int pc_host_sync(void) { return 0; }
static struct { int dev; } V;
static void destroy(int dev, void *p, void *a) { destroyed++; }
static void drop(int dev, void *p, void *a) {}
static struct { int (*vkGetPipelineCacheData)(int, int, size_t *, void *); void (*vkDestroyPipeline)(int,void*,void*), (*vkDestroyPipelineCache)(int,void*,void*); } vk = {NULL, destroy, drop};
static void *live[4098];
static void **km_slot(int *lib, const void *k, uint64_t h) {
    assert(lib == &g_lib[1] && !memcmp(k, "key", 4) && h && h <= 4097);
    return &live[h];
}
typedef struct { int chash; struct { int stage; } *e; } vka_shader;
typedef struct { vka_shader *sh[5]; struct { int id; } fs_lay, pre_lay; int picked[2]; } pstate;
typedef struct { int len, raw; } ptrec;
typedef int gpl_parts, vka_gkey;
static pthread_once_t g_pt_open = PTHREAD_ONCE_INIT;
static void pt_open_play(void) {}
static int parts_on(void) { return 1; }
static int made;
static int gpl_made(gpl_parts *g) { return made; }
static ptrec g_pt[2] = {{1, 100}, {1, 100}};
static uint32_t g_pt_n = 2, slots[] = {1, 2};
static uint32_t *pt_find(int id) { return slots + id; }
#define pt_name(p, k, g, i) (i)
static const ptrec *fail;
static void *pt_cache(const ptrec *r) { loads++; return r == fail ? NULL : (void *)r; }
static void *t_part_pc[2];
static uint32_t t_part_raw[2];
static _Atomic int g_la_up;
static int attempts, started;
static int la_threads(void) { return 1; }
static void *la_main(void *slot) { abort(); }
static int vka_compiler_thread(pthread_t *th, void *(*fn)(void *), void *slot) {
    assert(fn == la_main && !slot);
    *th = pthread_self();
    return ++attempts == 1;
}
#define pthread_detach(th) do { assert(pthread_equal((th), pthread_self())); started++; } while (0)
#define VRED(...) ((void)0)
enum { L_PRE = 1, L_FS, L_PREFS };
#define LIB_REFUSED ((void *)(uintptr_t)1)
#define LIB_BUSY ((void *)(uintptr_t)2)
enum { LATE_ABSENT, LATE_TIME, LATE_OTHER, PART_CACHED, PT_WINDOW_NS = 16000000 };
static _Atomic uint64_t g_late[3], g_pt_raw, g_pt_loads, g_pt_bad, g_pt_other, g_pt_max, g_pt_ns;
static int gpl_shader_parts(pstate *p, gpl_parts *g, VkPipeline *part, uint32_t *n, int mode) {
    if (!t_part_pc[0] && t_part_pc[1]) { made = 2; return 0; }
    return mode == PART_CACHED;
}
'''


class PartsLive(unittest.TestCase):
    def test_memory(self):
        code = MODEL + take('runtime/vulkan/vka_pso.c', 'parts_bytes parts_kept parts_freed')
        code += take('runtime/vulkan/vka_pso.c', 'g_pl g_pl_freed g_pl_parts g_pl_ready la_prewarmed la_memory la_keep_setting la_store_limit la_over_budget lib_publish')
        code += take('runtime/vulkan/vka_pso.c', 'la_sweep la_start parts_load')
        # Run the worker through shader lookup, stopping before it needs the real layouts and driver.
        code += take('runtime/vulkan/vka_pso.c', 'la_job')
        code += r'''
#define VKA_NSTAGE 6
static _Atomic uint64_t g_la_gpl, g_la_unres, g_la_other, g_la_budget;
static int lookups;
static int gpl_on(void) { return 1; }
static int vka_nvn_stage(int stage) { return stage; }
static vka_shader *vka_shader_by_key(uint64_t key) { lookups++; return NULL; }
// Two descriptor starts for the same pixel shader. Each worker lookup makes one library.
enum { PT_STARTS = 3 };
typedef struct { int id; } vka_layout;
static pthread_mutex_t g_la_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic(vka_shader *) g_la_at[PT_STARTS];
static _Atomic uint64_t g_la_known;
static int stores;
#define vkla_prog_has(...) 0
#define vkla_prog_add(...) ((void)0)
#define vkla_last_get(...) NULL
#define pad_start_of(...) 1
#define part_layout_of(...) ((vka_layout){1})
#define vka_layout_of(...) 1
#define vkla_guess(s, vs, fs, dyn, k) (*(k) = 1)
#define la_plain(k) (*(k) = 0)
#define parts_has(...) 1
static void la_first_start(void) {}
static void la_store(vka_shader **q, vka_layout *lay, vka_gkey k) {
    int i = 1023 + ++stores;
    live[i] = LIB_BUSY;
    assert(lib_publish(&live[i], (void *)((uintptr_t)i << 8), PART_CACHED, L_PRE, "key", 4, i));
}
'''
        code += take('runtime/vulkan/vka_pso.c', 'la_alone')
        worker = take('runtime/vulkan/vka_pso.c', 'la_one')
        code += worker[:worker.index('    uint64_t k5[')] + '}\n'
        code += r'''
int main(int argc, char **argv) {
    opt_ahead = argc > 1;   // restart-only switch, including an explicit 512
    uint64_t start = now;
    void *slot = LIB_BUSY;
    t_part_pc[0] = &g_pt[0]; t_part_raw[0] = 100;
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
    vka_shader sh = {1}; pstate p = {.sh = {&sh, &sh}}; gpl_parts g = 0; vka_gkey k = 0;
    // A transient thread failure must neither block demand loads nor permanently disable the sweeper.
    for (int i = 0; i < 10; i++) assert(parts_load(&p, &k, &g, i & 1));
    assert(attempts == 1 && !started);
    for (int i = 10; i < 1000; i++) { now += 1000000000; assert(parts_load(&p, &k, &g, i & 1)); }
    assert(loads == 2000 && reads == 6);
    assert(attempts == 2 && started == 1);   // even if no prefetch ever supplied a key
    p.sh[2] = &sh;
    assert(parts_load(&p, &k, &g, 1) && loads == 2002 && reads == 6);
    // An old store only has the pixel part. The frame defers the draw and the worker
    // still takes that part, without counting a usable cache as a state mismatch.
    slots[0] = 0;
    assert(!parts_load(&p, &k, &g, 1) && loads == 2002);
    assert(!parts_load(&p, &k, &g, 0) && loads == 2003 && made == 2);
    assert(g_pt_loads == 1002 && !g_pt_bad && !g_pt_other);
    // One valid cache and one damaged cache on the frame path. Neither becomes a library.
    slots[0] = 1; made = 0; fail = &g_pt[1];
    uint64_t held = parts_bytes();
    for (int i = 0; i < 50; i++) assert(!parts_load(&p, &k, &g, 1));
    assert(g_pt_bad == 50 && parts_bytes() == held);
    assert(!t_part_pc[0] && !t_part_pc[1] && !t_part_raw[0] && !t_part_raw[1]);
    // A concurrent winner can also leave the caller with no new libraries to charge.
    fail = NULL;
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
    // Optional compilation uses the driver's pipeline cache, independent of the parts store.
    compiling = 1; now += 1000000000;
    la_one(&job);
    assert(lookups == 2 && g_la_unres == 2 && g_la_budget == 2 && reads == 9);
    // Do not evict a library while a draw is linking. Retry on the next sweep.
    avail = 1024; g_pt_raw = held;
    assert(!pthread_rwlock_rdlock(&g_lib_use));
    now += 1000000000; la_sweep();
    assert(g_pl_parts == 3328 && parts_bytes() == held);
    assert(!pthread_rwlock_unlock(&g_lib_use));
    now += 1000000000; la_sweep();
    assert(g_pl_parts == 3072 && parts_bytes() == held - 25600);
    // Only limit speculation once a large set of whole pipelines is actually ready.
    compiling = 0; avail = 4096; now += 1000000000;
    total = 7073 * VKTL_MIB;
    opt_saver = 2;
    for (int i = 0; i < 2047; i++) la_prewarmed(VKA_PW_GFX, 1);
    la_prewarmed(VKA_PW_CS, 1);
    la_prewarmed(VKA_PW_GFX, 0);
    assert(!la_over_budget());
    g_pw_room = 1; assert(la_store_limit(NAN) == (opt_ahead ? 0 : 1024)); g_pw_room = 0;
    la_prewarmed(VKA_PW_GFX, 1); opt_saver = 0;
    assert(!la_over_budget());
    opt_saver = 1;
    if (opt_ahead) {
        assert(!la_over_budget());
        opt_keep = 0;
        for (int i = 0; i < 12; i++) { now += 1000000000; la_sweep(); }
        assert(!g_pl_parts && !parts_bytes());
        return 0;
    }
    assert(la_store_limit(NAN) == 1024 && la_over_budget());
    total = 0;
    assert(la_store_limit(NAN) == 2048);
    opt_keep = -1;
    assert(!la_over_budget());
    opt_keep = NAN;
    for (int i = 0; i < 5; i++) { now += 1000000000; la_sweep(); }
    assert(g_pl_parts == 1792 && !la_over_budget());
    total = 9ull << 30;
    assert(la_over_budget());
    opt_keep = 2048;
    assert(!la_over_budget());
    opt_keep = NAN;
    ++total;
    assert(!la_over_budget());
    opt_saver = 2;
    assert(la_over_budget());
    la_one(&job);
    assert(lookups == 2 && g_la_budget == 3);
    // Even over the limit a draw can load a part. Recent loads survive ordinary sweeps.
    int before = loads;
    assert(parts_load(&p, &k, &g, 1) && loads == before + 2);
    t_part_pc[0] = &g_pt[0]; t_part_raw[0] = 65536;
    live[4097] = LIB_BUSY;
    assert(lib_publish(&live[4097], (void *)0x100100, PART_CACHED, L_PRE, "key", 4, 4097));
    assert(live[4097] == (void *)0x100100 && g_pl_parts == 1793);
    avail = 1024;
    for (int i = 0; i < 9; i++) { now += 1000000000; la_sweep(); }
    assert(g_pl_parts == 512 && live[4097] == (void *)0x100100);
    opt_keep = 0;
    for (int i = 0; i < 2; i++) { now += 1000000000; la_sweep(); }
    assert(!g_pl_parts && !parts_bytes());
    // One stored shader, one missing stage supplied by the driver cache. A worker's
    // speculative library is reclaimable, but has no bytes in the store.
    opt_saver = 0; opt_keep = NAN; avail = 4096; now += 1000000000;
    g_la_self = 1; t_part_pc[0] = NULL; t_part_raw[0] = 0;
    live[1] = LIB_BUSY;
    assert(lib_publish(&live[1], (void *)0x100, PART_CACHED, L_PRE, "key", 4, 1));
    assert(g_pl_parts == 1 && !parts_bytes());
    t_part_pc[0] = &g_pt[0]; t_part_raw[0] = 100;
    for (int i = 2; i <= 1023; i++) {
        live[i] = LIB_BUSY;
        assert(lib_publish(&live[i], (void *)((uintptr_t)i << 8), PART_CACHED, L_PRE, "key", 4, i));
    }
    opt_saver = 1; total = 7073 * VKTL_MIB;
    g_la_at[1] = &sh; g_la_at[2] = &sh;
    vka_shader *pixel[VKA_NSTAGE] = {NULL, &sh};
    la_alone(pixel, (uint64_t[5]){0, 1});
    assert(stores == 1 && g_pl_parts == 1024 && parts_bytes() == 102300);
    now += 61000000000ull; la_sweep();
    assert(!live[1] && !live[256] && live[257] && g_pl_parts == 768 && parts_bytes() == 76800);
    opt_keep = 0;
    for (int i = 0; i < 3; i++) { now += 1000000000; la_sweep(); }
    assert(!g_pl_parts && !parts_bytes());
}
'''
        with tempfile.TemporaryDirectory() as d:
            c, x = Path(d) / 't.c', Path(d) / 't'
            c.write_text(code)
            subprocess.run(['clang', '-O1', '-Wall', '-Werror', '-fsanitize=address,undefined', *INCLUDES, '-I', str(VK), str(c), '-o', str(x)], check=True)
            subprocess.run([str(x)], check=True, timeout=30)
            subprocess.run([str(x), 'explicit'], check=True, timeout=30)


if __name__ == '__main__':
    unittest.main()
