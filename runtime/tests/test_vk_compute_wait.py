"""A dispatch waits for its compute pipeline, whoever makes it, and is skipped only after the limit (vka_pso.c cs_obtain, csw_wait; DM_VK_CS_WAIT_MS)"""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import take, whole

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'

STUBS = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#define pthread_setname_np(...)
#define gettid() 0
static int said_made;
#define VLOGQ(group, fmt, ...) do { if (strstr(fmt, " made in ") && !strstr(fmt, "not made in ")) said_made++; } while (0)
#define VK_NULL_HANDLE 0
#define VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT 1
#define VKA_ENV(name, d) (!strcmp(name, "DM_VK_CS_WAIT_MS") ? wait_ms : (d))
typedef int VkPipeline, VkPipelineCache, VkPipelineCreateFlags;
typedef struct { uint32_t shared; } entry; typedef struct { uint64_t key; const entry *e; } vka_shader; typedef struct { int layout; } vka_layout;
typedef struct { const void *cs; int layout; uint64_t umask, smask; } ckey;
typedef struct { int p, fb, result; } cs_result;
typedef struct gval { VkPipeline p; uint8_t linked, busy, pw, late; pid_t tid; uint32_t drawn; uint64_t pw_hash; } gval;
static struct { struct { struct { uint32_t maxComputeSharedMemorySize; } limits; } props; int cache_ctl, tex_raw; } V = {.cache_ctl = 1};
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_busy_cv = PTHREAD_COND_INITIALIZER;
static _Atomic int g_csw_run; static _Atomic uint64_t g_csw_n, g_csw_late, g_csw_ns, g_as_skips;
static uint64_t g_pw_build_hash, g_create_ns, g_ncs, g_made, g_frame_made, g_probe_hit, g_probe_miss, g_probe_miss_ns; static double g_create_ms;
static int g_pc, vka_pso_wait, wait_ms, built, queued; enum { CS_FRAME };
static int hung; static _Atomic int g_pso_paused;
#define vka_hung() hung
static struct { const void *cs; gval *g; } g_cs[16];
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
static uint64_t fnv(const void *p, size_t n, uint64_t h) { return h; }
static gval *km_get(void *m, const ckey *k, uint64_t h) { for (int i = 0; i < 16; i++) if (g_cs[i].cs == k->cs) return g_cs[i].g; return NULL; }
static void km_put(void *m, const ckey *k, uint64_t h, gval *g) { int i = 0; while (g_cs[i].cs) i++; g_cs[i].cs = k->cs; g_cs[i].g = g; }
static int vka_is_ndve_key(uint64_t k) { return 0; }
static int module_ok = 1;
static int vka_shader_img_ok(vka_shader *s, uint64_t a, uint64_t b) { return module_ok; }
static int cs_async_on(void) { return 1; }
static void pc_open(void) {} static void pw_used(gval *g) {} static void vka_fp_host(const char *n) {}
static void pw_note_cs(vka_shader *s, uint64_t a, uint64_t b, uint64_t ns) {} static void cs_measure(int a, int b, int c, uint64_t d, int e) {}
static cs_result cs_create(int c, int f, vka_shader *cs, const vka_layout *l, uint64_t a, uint64_t b, int t) { return (cs_result){0}; }   // the driver's cache lacks every one
static void busy_wait(gval *g) { while (g->busy) pthread_cond_wait(&g_busy_cv, &g_mu); }
static int vka_compiler_thread(pthread_t *t, void *(*f)(void *), void *a) { return pthread_create(t, NULL, f, a); }
// A key's last three digits are its compile time in ms; one from 1000000 on is refused
static void cs_build(gval *g, vka_shader *cs, const vka_layout *l, uint64_t a, uint64_t b, int prewarm, int async) {
    usleep((useconds_t)(cs->key % 1000) * 1000);
    pthread_mutex_lock(&g_mu); built++; g->p = cs->key < 1000000 ? (int)cs->key : 0; g->busy = 0; pthread_cond_broadcast(&g_busy_cv); pthread_mutex_unlock(&g_mu);
}
// The prepared programs fetched ahead (vka_psocs.c): the keys in work
enum { CA_MAX = 8 }; static pthread_mutex_t g_ca_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_ca_done = PTHREAD_COND_INITIALIZER;
static pid_t g_ca_tid[CA_MAX];
static uint64_t g_ca_now[CA_MAX], g_ca_late[CA_MAX]; static _Atomic int g_ca_busy; static _Atomic uint64_t g_ca_waits, g_ca_wait_ns, g_pw_wait_ns;
static void ca_now(int slot, uint64_t key) { pthread_mutex_lock(&g_ca_mu); g_ca_now[slot] = key; g_ca_late[slot] = 0; pthread_cond_broadcast(&g_ca_done); pthread_mutex_unlock(&g_ca_mu); }
static void *fetched(void *a) { usleep(100000); ca_now(2, 0); return NULL; }
typedef struct { gval *g; vka_shader *cs; } job;
static void *run(void *a) { job j = *(job *)a; free(a); cs_build(j.g, j.cs, NULL, 0, 0, 0, 1); return NULL; }
static void beside(gval *g, vka_shader *cs) { job *j = malloc(sizeof *j); *j = (job){g, cs}; pthread_t t; pthread_create(&t, NULL, run, j); pthread_detach(t); }
static void cs_queue(gval *g, vka_shader *cs, const vka_layout *l, uint64_t a, uint64_t b) { queued++; beside(g, cs); }
'''

MAIN = r'''
static const entry E; static vka_layout L = {1};
static vka_shader S[] = {{1030, &E}, {2100, &E}, {1000020, &E}, {3400, &E}, {4400, &E}, {5400, &E}, {6050, &E}, {7300, &E}, {8010, &E}, {9010, &E}, {10010, &E}};
static int dispatch(int i) { int made; return cs_obtain(&S[i], &L, 0, &made, 0, 0, 1); }
int main(void) {
    wait_ms = 3000;
    assert(dispatch(0) == 1030 && !vka_pso_wait && built == 1 && dispatch(0) == 1030 && built == 1);
    // one that another thread is making is waited for too
    gval *g = calloc(1, sizeof *g); g->busy = 1; ckey k = {.cs = &S[1]}; km_put(g_cs, &k, 0, g); beside(g, &S[1]);
    assert(dispatch(1) == 2100 && !vka_pso_wait);
    // a refused one is skipped at once from then on, and is no pipeline still being made
    assert(!dispatch(2) && !vka_pso_wait); uint64_t t = now_ns(); assert(!dispatch(2) && !vka_pso_wait && now_ns() - t < 10000000);
    assert(g_csw_n == 3 && !g_csw_late && !g_as_skips && !queued);
    // past the limit: skipped, and the next dispatches of it don't wait again
    wait_ms = 50; assert(!dispatch(3) && vka_pso_wait == 1 && g_csw_late == 1);
    t = now_ns(); assert(!dispatch(3) && vka_pso_wait == 1 && now_ns() - t < 10000000 && g_as_skips == 2);
    // two compiles have outlived their wait: a further miss goes to the queue, and is waited for all the same
    assert(!dispatch(4)); wait_ms = 3000; assert(dispatch(6) == 6050 && queued == 1 && !vka_pso_wait);
    usleep(500000); assert(dispatch(3) == 3400 && dispatch(4) == 4400 && !g_csw_run);
    // DM_VK_CS_WAIT_MS=0: as ever, skipped until made
    wait_ms = 0; t = now_ns(); assert(!dispatch(7) && vka_pso_wait == 1 && queued == 2 && now_ns() - t < 10000000);
    usleep(400000); assert(dispatch(7) == 7300);
    // one being fetched ahead is waited for; a fetch that outlives the limit is waited for once, and its program is there when it ends
    wait_ms = 3000; g_ca_busy = 1; g_ca_now[2] = 8010; pthread_t th; pthread_create(&th, NULL, fetched, NULL);
    t = now_ns(); assert(dispatch(8) == 8010 && now_ns() - t > 80000000); pthread_join(th, NULL);
    wait_ms = 50; g_ca_now[2] = 9010; t = now_ns(); assert(!dispatch(9) && vka_pso_wait == 1 && now_ns() - t > 40000000 && now_ns() - t < 1000000000);
    t = now_ns(); assert(!dispatch(9) && vka_pso_wait == 1 && now_ns() - t < 10000000);
    // two that outlive it: each is waited for once, also when they take turns
    ca_now(3, 10010); t = now_ns(); assert(!dispatch(10) && now_ns() - t > 40000000);
    t = now_ns(); assert(!dispatch(9) && !dispatch(10) && !dispatch(9) && now_ns() - t < 20000000); ca_now(3, 0);
    ca_now(2, 0); assert(dispatch(9) == 9010 && !vka_pso_wait);
    // made, and its fetch not signed off yet: used, not skipped
    wait_ms = 0; ca_now(2, 9010); assert(dispatch(9) == 9010 && !vka_pso_wait);
    // and without a wait, with a limit as without one (a caller off the frame path, which waits for as long as it takes)
    wait_ms = 3000; t = now_ns(); int made; assert(dispatch(9) == 9010 && cs_obtain(&S[9], &L, 0, &made, 0, 0, 0) == 9010 && now_ns() - t < 100000000); ca_now(2, 0);
    return 0;
}
'''

# The two waits use different condition variables. Drive their deadlines with a
# virtual clock so we can check the full production limits without sleeping.
CLOCK = r'''
enum { MS = 1000000, COMPILER = 11, FETCH = 22 };
static vka_shader shader = {.key = 99}, other = {.key = 100}; static vka_layout layout = {1};
static gval pipeline, ready = {.p = 100};
static uint64_t now, fetched_at, compiled_at, stop_at;
static int working, stopped, fails;
static uint64_t vka_thread_cpu_ns(int tid) { return tid == working ? now : 1; }
#define now_ns() now
static int test_clock(clockid_t c, struct timespec *t) {
    assert(c == CLOCK_MONOTONIC); t->tv_sec = now / 1000000000; t->tv_nsec = now % 1000000000; return 0;
}
#define clock_gettime test_clock
static int test_wait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *t) {
    int ca = cv == &g_ca_done;
    assert(ca ? mu == &g_ca_mu : cv == &g_busy_cv && mu == &g_mu);
    uint64_t until = (uint64_t)t->tv_sec * 1000000000 + t->tv_nsec;
    assert(until >= now && until < 12000ull * MS);
    if (stop_at && stop_at <= until) {
        now = stop_at; stop_at = 0; if (stopped == 1) hung = 1; else g_pso_paused = 1; return 0;
    }
    if (ca && fetched_at && fetched_at <= until) {
        now = fetched_at; g_ca_now[2] = 0;
        g_cs[1].cs = &shader; g_cs[1].g = &pipeline;
        if (!compiled_at) { pipeline.p = 99; pipeline.busy = 0; }
        return 0;
    }
    if (!ca && compiled_at && compiled_at <= until) {
        now = compiled_at; pipeline.p = 99; pipeline.busy = 0; return 0;
    }
    now = until; return ETIMEDOUT;
}
#define pthread_cond_wait(cv, mu) abort()
'''
TIMING = r'''
static void check(int line, int ok) { if (!ok) { fails++; fprintf(stderr, "line %d at %llu ms, got pipeline %d, waiting %d\n", line, (unsigned long long)(now / MS), pipeline.p, vka_pso_wait); } }
#define CHECK(x) check(__LINE__, (x))
static int dispatch(vka_shader *s) { int made; return cs_obtain(s, &layout, 0, &made, 0, 0, 1); }
static void start(int owner, int ahead, int compile) {
    now = 1; fetched_at = (uint64_t)ahead * MS; compiled_at = (uint64_t)compile * MS;
    working = owner; wait_ms = 5000; hung = g_pso_paused = 0;
    pipeline = (gval){.busy = 1, .tid = COMPILER};
    g_ca_busy = !!ahead; g_ca_now[2] = ahead ? shader.key : 0; g_ca_late[2] = 0; g_ca_tid[2] = FETCH;
    g_cs[0].cs = &other; g_cs[0].g = &ready;
    g_cs[1].cs = ahead ? NULL : &shader; g_cs[1].g = &pipeline;
}
int main(void) {
    start(COMPILER, 0, 6200); CHECK(dispatch(&shader) == 99 && !vka_pso_wait && now / MS == 6200);
    start(FETCH, 6200, 0); CHECK(dispatch(&shader) == 99 && !vka_pso_wait && now / MS == 6200);
    // One budget, even if ownership changes. An unrelated busy thread earns nothing.
    start(33, 4200, 8000); CHECK(!dispatch(&shader) && vka_pso_wait && now / MS == 5000);
    uint64_t at = now; CHECK(!dispatch(&shader) && now == at); CHECK(dispatch(&other) == 100 && !vka_pso_wait && now == at);
    pipeline.p = 99; pipeline.busy = 0; CHECK(dispatch(&shader) == 99 && now == at);
    // Even a busy spin cannot extend the combined limit. A published build wins over an unfinished cache query.
    start(COMPILER, 0, 0); CHECK(!dispatch(&shader) && vka_pso_wait && now / MS == 10000);
    start(FETCH, 11000, 0); CHECK(!dispatch(&shader) && vka_pso_wait && now / MS == 10000);
    start(0, 9000, 200); g_cs[1].cs = &shader; CHECK(dispatch(&shader) == 99 && now / MS == 200);
    // A device loss or pause must not use the remaining budget, or mark the next live wait as late.
    for (stopped = 1; stopped <= 2; stopped++) for (int ca = 0; ca <= 1; ca++) {
        start(COMPILER, ca * 1400, 1600); stop_at = 1000ull * MS;
        CHECK(!dispatch(&shader) && now / MS == 1000 && !pipeline.late && !g_ca_late[2]);
        hung = g_pso_paused = 0; CHECK(dispatch(&shader) == 99 && now / MS == 1600);
    }
    for (int ms = 0; ms >= -1; ms--) {
        start(0, 1000, 0); wait_ms = ms; CHECK(!dispatch(&shader) && now == 1 && !g_ca_late[2]);
        wait_ms = 5000; CHECK(dispatch(&shader) == 99 && now / MS == 1000);
    }
    return !!fails;
}
'''


RETYPE = r'''
enum { DMSH_VK_DIM_UINT = 1, DMSH_VK_DIM_SINT = 2, VKA_R_IMG, VKA_R_TEX,
       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER };
typedef struct { int tid, binding, dim, desc, elem, what; } vka_res;
static struct { int n[6]; vka_res r[6][1]; } g_wk;
static int raw_classes(int stage) { return 0; }
static int vka_tex_id_class_rec(int tid) { return tid; }
static int vka_tex_id_is_buffer(int tid) { return 1; }
static int base_calls;
static VkPipeline vka_cs_pipeline_frame(vka_shader *s, const vka_layout *l) {
    base_calls++; vka_pso_wait = 0; return 7;
}
'''

REFUSED = r'''
int main(void) {
    entry e = {0}; vka_layout l = {1};
    vka_shader first = {1000020, &e}, second = {2010, &e}, third = {3010, &e}, fourth = {4010, &e};
    wait_ms = 5000;
    g_wk.n[5] = 1;
    vka_res *r = g_wk.r[5]; *r = (vka_res){.tid = 1, .binding = 2, .desc = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, .what = VKA_R_IMG};
    // The typed module exists. The driver rejects the pipeline and a later visit uses the same entry.
    int a = cs_pipe(&first, &l), b = cs_pipe(&first, &l);
    if (a || b || vka_pso_wait || base_calls || said_made || built != 1 || r->dim || g_cs_typed) {
        fprintf(stderr, "refused pipeline returned %d then %d, requested base %d times, reported success %d times\n", a, b, base_calls, said_made);
        return 1;
    }
    // Another dispatch still runs. Only a successful pipeline changes the resource's class.
    assert(cs_pipe(&second, &l) == 2010 && g_cs_typed && r->dim == DMSH_VK_DIM_UINT && !vka_pso_wait && !base_calls);
    r->dim = 0; r->tid = 2;
    assert(cs_pipe(&third, &l) == 3010 && g_cs_typed && r->dim == DMSH_VK_DIM_SINT && !vka_pso_wait && !base_calls);
    r->dim = 0; module_ok = 0;
    int made; assert(!cs_obtain(&fourth, &l, 1, &made, 0, 4, 0) && !made);   // prewarm cannot use a missing module
    assert(cs_pipe(&fourth, &l) == 7 && base_calls == 1 && !g_cs_typed && !r->dim);
    gval waiting = {.busy = 1}; ckey key = {.cs = &fourth}; km_put(g_cs, &key, 0, &waiting);
    module_ok = 1; wait_ms = 0;
    assert(!cs_pipe(&fourth, &l) && vka_pso_wait && base_calls == 1 && !g_cs_typed && !r->dim);
    waiting.p = 4010; waiting.busy = 0; wait_ms = 5000;
    assert(cs_pipe(&fourth, &l) == 4010 && !vka_pso_wait && g_cs_typed && r->dim == DMSH_VK_DIM_SINT);
    return 0;
}
'''

class ComputeWait(unittest.TestCase):
    def run_fixture(self, clock, main):
        wait = take('runtime/vulkan/vka_pso.c', 'CSW_RUN_MAX csw_budget csw_sleep csw_job csw_main csw_start csw_wait')
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d) / 't.c', Path(d) / 't'
            cond = '#include "base/cond_wait.h"\n'
            if clock == CLOCK: cond += '#define dm_cond_wait_until test_wait\n'
            c.write_text(STUBS + clock + cond + wait + take('runtime/vulkan/vka_pso.c', 'ca_wait cs_obtain') + main)
            subprocess.run(['cc', '-std=gnu11', '-g', '-fsanitize=address,undefined', '-Werror', '-I', VK.parent, '-o', exe, c, '-pthread'], check=True)
            subprocess.run([exe], check=True, timeout=60)

    def test_waits_then_skips(self):
        self.run_fixture('static uint64_t vka_thread_cpu_ns(int tid) { return 0; }\n', MAIN)

    def test_slow_and_stalled_workers(self):
        self.run_fixture(CLOCK, TIMING)

    def test_refused_integer_pipeline_keeps_its_type(self):
        self.run_fixture('static uint64_t vka_thread_cpu_ns(int tid) { return 0; }\n',
                         RETYPE + take('runtime/vulkan/vka_pso.c', 'vka_cs_pipeline_img') + take('runtime/vulkan/vka_draw.c', 'g_cs_typed cs_pipe') + REFUSED)

    def test_the_limit_is_for_a_compile_that_never_ends(self):
        n = re.search(r'X\(DM_VK_CS_WAIT_MS,\s*(\d+)', (VK / 'vka_switches.h').read_text())
        self.assertGreater(int(n[1]), 4400, 'the slowest compute program known took 4.4 s')
        self.assertIn(f'"DM_VK_CS_WAIT_MS", {n[1]})', whole(VK / 'vka_pso.c'))


if __name__ == '__main__':
    unittest.main()
