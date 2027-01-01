#include "fixture.h"
#include "vka_pso_parts.h"
#include "vka_draw_ctx.h"
#define gettid() 0
#include "vka_pso.c"

static int module_ok = 1, said_made, base_calls, wait_ms = 5000, simulated;
static _Atomic int built;
static uint64_t now;
_Atomic int vka_hang_declared;
_Thread_local uint64_t g_pw_build_hash;
uint64_t g_probe_hit, g_probe_miss, g_probe_miss_ns;
_Atomic uint64_t g_pw_wait_ns;
uint64_t vka_fp_host(const char *name) { return 0; }
uint64_t now_ns(void) {
    if (simulated) return now;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
}
static struct timespec deadline(uint64_t ns) {
    if (!simulated) return dm_wait_deadline(ns);
    uint64_t t = now + ns;
    return (struct timespec){.tv_sec=t / 1000000000u, .tv_nsec=t % 1000000000u};
}
static int test_wait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
#define dm_wait_deadline deadline
#define dm_cond_wait_until(cv,m,t) (simulated ? test_wait(cv,m,t) : dm_cond_wait_until(cv,m,t))
#undef VLOGQ
#define VLOGQ(group, fmt, ...) do { if (strstr(fmt, " made in ") && !strstr(fmt, "not made in ")) said_made++; } while (0)
#undef VKA_ENV
#define VKA_ENV(name, d) (!strcmp(name, "DM_VK_CS_WAIT_MS") && wait_ms != -2 ? wait_ms : (d))
#define as_threads() 1
#define as_cost(...) 0
#define pw_used(...) ((void)0)
#define vka_shader_img_ok(...) module_ok
#include "compute_host.h"

struct wk_state g_wk;
int raw_classes(int st) { return 0; }
int vka_tex_id_class_rec(int id) { return id; }
int vka_tex_id_is_buffer(int id) { return 1; }
#define vka_cs_pipeline_frame(...) (base_calls++, (VkPipeline)7)
#include "vka_draw.c"

static VkResult create(VkDevice dev, VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo *info,
                       const VkAllocationCallbacks *alloc, VkPipeline *out) {
    if (info->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) return VK_PIPELINE_COMPILE_REQUIRED;
    vka_shader *s = (vka_shader *)((uintptr_t)info->stage.module & ~1ull);
    usleep((s->key % 1000) * 1000);
    built++;
    if (s->key >= 1000000) return VK_ERROR_FEATURE_NOT_PRESENT;
    *out = (VkPipeline)s->key;
    return VK_SUCCESS;
}
static void *consumer(void *unused) {
    for (int i = 0; i < 2; i++) {
        pthread_mutex_lock(&g_as_mu);
        while (!g_as_head) pthread_cond_wait(&g_as_cv, &g_as_mu);
        as_job *j = g_as_head;
        if (!(g_as_head = j->next)) g_as_tail = &g_as_head;
        pthread_mutex_unlock(&g_as_mu);
        cs_build(j->g, j->sh[5], &j->lay, j->umask, j->smask, 0, 1);
        free(j);
    }
    return NULL;
}
static void publish(vka_shader *s, uint64_t smask, gval *g) {
    ckey k = {.cs=s, .smask=smask};
    km_put(&g_cs, &k, fnv(&k, sizeof k, 1469598103934665603ull), g);
}
static void *fetched(void *a) { usleep(100000); ca_now(2, 0); return NULL; }

static const dmsh_vk_entry E; static vka_layout L = {0};
static vka_shader S[] = {{.key=1030, .e=&E}, {.key=2100, .e=&E}, {.key=1000020, .e=&E}, {.key=3400, .e=&E}, {.key=4400, .e=&E}, {.key=5400, .e=&E}, {.key=6050, .e=&E}, {.key=7300, .e=&E}, {.key=8010, .e=&E}, {.key=9010, .e=&E}, {.key=10010, .e=&E}};
static int by_index(int i) { int made; return (int)(uintptr_t)cs_obtain(&S[i], &L, 0, &made, 0, 0, 1); }
static int waits(void) {
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, consumer, NULL));
    wait_ms = 3000;
    assert(by_index(0) == 1030 && !vka_pso_wait && built == 1 && by_index(0) == 1030 && built == 1);
    // one that another thread is making is waited for too
    gval *g = calloc(1, sizeof *g); g->busy = 1; publish(&S[1], 0, g); assert(csw_start(g, &S[1], &L, 0, 0));
    assert(by_index(1) == 2100 && !vka_pso_wait);
    // a refused one is skipped at once from then on, and is no pipeline still being made
    assert(!by_index(2) && !vka_pso_wait); uint64_t t = now_ns(); assert(!by_index(2) && !vka_pso_wait && now_ns() - t < 10000000);
    assert(g_csw_n == 3 && !g_csw_late && !g_as_skips && !g_as_queued);
    // past the limit: skipped, and the next dispatches of it don't wait again
    wait_ms = 50; assert(!by_index(3) && vka_pso_wait == 1 && g_csw_late == 1);
    t = now_ns(); assert(!by_index(3) && vka_pso_wait == 1 && now_ns() - t < 10000000 && g_as_skips == 2);
    // two compiles have outlived their wait: a further miss goes to the queue, and is waited for all the same
    assert(!by_index(4)); wait_ms = 3000; assert(by_index(6) == 6050 && g_as_queued == 1 && !vka_pso_wait);
    usleep(500000); assert(by_index(3) == 3400 && by_index(4) == 4400 && !g_csw_run);
    // DM_VK_CS_WAIT_MS=0: as ever, skipped until made
    wait_ms = 0; t = now_ns(); assert(!by_index(7) && vka_pso_wait == 1 && g_as_queued == 2 && now_ns() - t < 10000000);
    usleep(400000); assert(by_index(7) == 7300);
    // one being fetched ahead is waited for; a fetch that outlives the limit is waited for once, and its program is there when it ends
    wait_ms = 3000; g_ca_busy = 1; g_ca_now[2] = 8010; pthread_t th; pthread_create(&th, NULL, fetched, NULL);
    t = now_ns(); assert(by_index(8) == 8010 && now_ns() - t > 80000000); pthread_join(th, NULL);
    wait_ms = 50; g_ca_now[2] = 9010; t = now_ns(); assert(!by_index(9) && vka_pso_wait == 1 && now_ns() - t > 40000000 && now_ns() - t < 1000000000);
    t = now_ns(); assert(!by_index(9) && vka_pso_wait == 1 && now_ns() - t < 10000000);
    // two that outlive it: each is waited for once, also when they take turns
    ca_now(3, 10010); t = now_ns(); assert(!by_index(10) && now_ns() - t > 40000000);
    t = now_ns(); assert(!by_index(9) && !by_index(10) && !by_index(9) && now_ns() - t < 20000000); ca_now(3, 0);
    ca_now(2, 0); assert(by_index(9) == 9010 && !vka_pso_wait);
    // made, and its fetch not signed off yet: used, not skipped
    wait_ms = 0; ca_now(2, 9010); assert(by_index(9) == 9010 && !vka_pso_wait);
    // and without a wait, with a limit as without one (a caller off the frame path, which waits for as long as it takes)
    wait_ms = 3000; t = now_ns(); int made; assert(by_index(9) == 9010 && cs_obtain(&S[9], &L, 0, &made, 0, 0, 0) == (VkPipeline)9010 && now_ns() - t < 100000000); ca_now(2, 0);
    pthread_join(worker, NULL);
    return 0;
}
enum { MS = 1000000, COMPILER = 11, FETCH = 22 };
static vka_shader shader = {.key = 99}, other = {.key = 100}; static vka_layout layout = {0};
static gval pipeline, ready = {.p = (VkPipeline)100};
static uint64_t fetched_at, compiled_at, stop_at;
static int working, stopped, fails;
uint64_t vka_thread_cpu_ns(int tid) { return tid == working ? now : 1; }
static int test_wait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *t) {
    int ca = cv == &g_ca_done;
    assert(ca ? mu == &g_ca_mu : cv == &g_busy_cv && mu == &g_mu);
    uint64_t until = (uint64_t)t->tv_sec * 1000000000 + t->tv_nsec;
    assert(until >= now && until < 12000ull * MS);
    if (stop_at && stop_at <= until) {
        now = stop_at; stop_at = 0; if (stopped == 1) vka_hang_declared = 1; else g_pso_paused = 1; return 0;
    }
    if (ca && fetched_at && fetched_at <= until) {
        now = fetched_at; g_ca_now[2] = 0;
        publish(&shader, 0, &pipeline);
        if (!compiled_at) { pipeline.p = (VkPipeline)99; pipeline.busy = 0; }
        return 0;
    }
    if (!ca && compiled_at && compiled_at <= until) {
        now = compiled_at; pipeline.p = (VkPipeline)99; pipeline.busy = 0; return 0;
    }
    now = until; return ETIMEDOUT;
}

static void check(int line, int ok) { if (!ok) { fails++; fprintf(stderr, "line %d at %llu ms, got pipeline %d, waiting %d\n", line, (unsigned long long)(now / MS), (int)(uintptr_t)pipeline.p, vka_pso_wait); } }
#define CHECK(x) check(__LINE__, (x))
static int dispatch(vka_shader *s) { int made; return (int)(uintptr_t)cs_obtain(s, &layout, 0, &made, 0, 0, 1); }
static void start(int owner, int ahead, int compile) {
    now = 1; fetched_at = (uint64_t)ahead * MS; compiled_at = (uint64_t)compile * MS;
    working = owner; wait_ms = -2;   // Use the configured default.
    vka_hang_declared = g_pso_paused = 0;
    pipeline = (gval){.busy = 1, .tid = COMPILER};
    g_ca_busy = !!ahead; g_ca_now[2] = ahead ? shader.key : 0; g_ca_late[2] = 0; g_ca_tid[2] = FETCH;
    for (size_t i = 0; i < g_cs.cap; i++) free(g_cs.e[i].key);
    free(g_cs.e); g_cs = (kmap){.klen=sizeof(ckey)};
    publish(&other, 0, &ready);
    if (!ahead) publish(&shader, 0, &pipeline);
}
static int timing(void) {
    simulated = 1;
    start(COMPILER, 0, 6200); CHECK(dispatch(&shader) == 99 && !vka_pso_wait && now / MS == 6200);
    start(FETCH, 6200, 0); CHECK(dispatch(&shader) == 99 && !vka_pso_wait && now / MS == 6200);
    // One budget, even if ownership changes. An unrelated busy thread earns nothing.
    start(33, 4200, 8000); CHECK(!dispatch(&shader) && vka_pso_wait && now / MS == 5000);
    uint64_t at = now; CHECK(!dispatch(&shader) && now == at); CHECK(dispatch(&other) == 100 && !vka_pso_wait && now == at);
    pipeline.p = (VkPipeline)99; pipeline.busy = 0; CHECK(dispatch(&shader) == 99 && now == at);
    // Even a busy spin cannot extend the combined limit. A published build wins over an unfinished cache query.
    start(COMPILER, 0, 0); CHECK(!dispatch(&shader) && vka_pso_wait && now / MS == 10000);
    start(FETCH, 11000, 0); CHECK(!dispatch(&shader) && vka_pso_wait && now / MS == 10000);
    start(0, 9000, 200); publish(&shader, 0, &pipeline); CHECK(dispatch(&shader) == 99 && now / MS == 200);
    // A device loss or pause must not use the remaining budget, or mark the next live wait as late.
    for (stopped = 1; stopped <= 2; stopped++) for (int ca = 0; ca <= 1; ca++) {
        start(COMPILER, ca * 1400, 1600); stop_at = 1000ull * MS;
        CHECK(!dispatch(&shader) && now / MS == 1000 && !pipeline.late && !g_ca_late[2]);
        vka_hang_declared = g_pso_paused = 0; CHECK(dispatch(&shader) == 99 && now / MS == 1600);
    }
    for (int ms = 0; ms >= -1; ms--) {
        start(0, 1000, 0); wait_ms = ms; CHECK(!dispatch(&shader) && now == 1 && !g_ca_late[2]);
        wait_ms = 5000; CHECK(dispatch(&shader) == 99 && now / MS == 1000);
    }
    return !!fails;
}

static int refused(void) {
    dmsh_vk_entry e = {0}; vka_layout l = {0};
    vka_shader first = {.key=1000020, .e=&e}, second = {.key=2010, .e=&e}, third = {.key=3010, .e=&e}, fourth = {.key=4010, .e=&e};
    wait_ms = 5000;
    g_wk.n[5] = 1;
    vka_res *r = g_wk.r[5]; *r = (vka_res){.tid = 1, .binding = 2, .desc = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, .what = VKA_R_IMG};
    // The typed module exists. The driver rejects the pipeline and a later visit uses the same entry.
    int a = (int)(uintptr_t)cs_pipe(&first, &l), b = (int)(uintptr_t)cs_pipe(&first, &l);
    if (a || b || vka_pso_wait || base_calls || said_made || built != 1 || r->dim || g_cs_typed) {
        fprintf(stderr, "refused pipeline returned %d then %d, requested base %d times, reported success %d times\n", a, b, base_calls, said_made);
        return 1;
    }
    // Another dispatch still runs. Only a successful pipeline changes the resource's class.
    assert(cs_pipe(&second, &l) == (VkPipeline)2010 && g_cs_typed && r->dim == DMSH_VK_DIM_UINT && !vka_pso_wait && !base_calls);
    r->dim = 0; r->tid = 2;
    assert(cs_pipe(&third, &l) == (VkPipeline)3010 && g_cs_typed && r->dim == DMSH_VK_DIM_SINT && !vka_pso_wait && !base_calls);
    r->dim = 0; module_ok = 0;
    int made; assert(!cs_obtain(&fourth, &l, 1, &made, 0, 4, 0) && !made);   // prewarm cannot use a missing module
    assert(cs_pipe(&fourth, &l) == (VkPipeline)7 && base_calls == 1 && !g_cs_typed && !r->dim);
    gval waiting = {.busy = 1}; publish(&fourth, 4, &waiting);
    module_ok = 1; wait_ms = 0;
    assert(!cs_pipe(&fourth, &l) && vka_pso_wait && base_calls == 1 && !g_cs_typed && !r->dim);
    waiting.p = (VkPipeline)4010; waiting.busy = 0; wait_ms = 5000;
    assert(cs_pipe(&fourth, &l) == (VkPipeline)4010 && !vka_pso_wait && g_cs_typed && r->dim == DMSH_VK_DIM_SINT);
    return 0;
}

int main(int argc, char **argv) {
    V.cache_ctl = 1;
    vk.vkCreateComputePipelines = create;
    if (!strcmp(argv[1], "timing")) return timing();
    if (!strcmp(argv[1], "refused")) return refused();
    return waits();
}
