#include "fixture.h"
#include "vka_pso_parts.h"
#include "vka_draw_ctx.h"
#include "vka_tf.h"
#include <setjmp.h>
#include <sys/resource.h>
#include "vka_pass.c"

static gval entry;
static int late, waits, lookups, publish;
static jmp_buf next;
static as_job jobs[17];
static gval others[17];
static int taken, pos = -1, first = -1;
static uint64_t now = 400;
uint64_t vka_frame(void) { return 9; }
uint64_t now_ns(void) { return now; }
int vka_shader_from_layer(const vka_shader *s) { return late && s; }
static int wait_pipeline(pthread_cond_t *, pthread_mutex_t *);
static void release_job(void *);
#define gettid() 0
#define vka_compiler_thread(...) 1
#define vka_fp_host(...) ((void)0)
#define setpriority(...) ((void)0)
#define pthread_cond_wait wait_pipeline
#define pause_point() ((void)0)
#define km_get(m,k,h) (++lookups, (void *)&entry)
#define pw_used(...) ((void)0)
// No driver compilation. Jobs still go through dequeue, publication and accounting.
#define calloc(n, s) NULL
#define free release_job
#define gate_enter(...) 0
#define gate_leave(t) (now += 60)
#define gate_hold(...) ((void)0)
#define gpl_on() 0
#define pc_open() ((void)0)
#define pw_slots(sh,s,k) (*(k) = 0)
#define pw_explain(...) ((void)0)
#define la_on() 0
#define cs_build(...) VK_SUCCESS
#define __atomic_load_n(addr, order) ({ \
    __auto_type result = __atomic_load_n((addr), (order)); \
    if (publish && (const void *)(addr) == &entry.p) { \
        publish = 0; \
        __atomic_store_n(&entry.p, (VkPipeline)81, __ATOMIC_RELEASE); \
        __atomic_store_n(&entry.busy, 0, __ATOMIC_RELEASE); \
    } \
    result; \
})
#include "vka_pso.c"
#undef free
#undef calloc
#undef pthread_cond_wait
#undef __atomic_load_n

_Atomic uint64_t g_pw_wait_ns;
static void release_job(void *data) {
    if (!data) return;
    as_job *j = data;
    assert(j >= jobs && j < jobs + 17);
    if (!taken) first = j - jobs;
    if (j->g == &entry) pos = taken;
    taken++;
    longjmp(next, 1);
}
static void take_one(void) {
    now = 400;
    if (!setjmp(next)) as_main(NULL);
}
static int wait_pipeline(pthread_cond_t *cv, pthread_mutex_t *mu) {
    assert(cv == &g_busy_cv && mu == &g_mu);
    waits++;
    pthread_mutex_unlock(mu);
    while (g_as_head && pos < 0) take_one();
    pthread_mutex_lock(mu);
    entry.p = (VkPipeline)81;
    entry.busy = 0;
    return 0;
}

static int hit(int argc, char **argv) {
    assert(argc == 2);
    const char *mode = argv[1];
    vka_shader vs = {0}, *sh[VKA_NSTAGE] = {&vs};
    vka_layout layout = {.layout=(VkPipelineLayout)1};
    vka_gkey key = {.vin_static = !strcmp(mode, "static")};
    vka_img recent = {.wr_prev=7}, kept = {.wr_prev=6}, *targets[] = {&recent, &kept};
    g_lb_n = late = !strcmp(mode, "blend") || !strcmp(mode, "opaque");
    g_as_n = !late;
    pass_redrawn(targets, 1);
    assert(vka_pso_redrawn && !vka_pso_kept_im);
    if (!strcmp(mode, "ready")) {
        entry.p = (VkPipeline)10;
        assert(vka_gfx_pipeline(sh, &layout, &key) == (VkPipeline)10);
        pass_redrawn(targets, 2);
        entry.p = (VkPipeline)81;
        assert(vka_gfx_pipeline(sh, &layout, &key) == (VkPipeline)81);
        assert(lookups == 1 && !waits && !g_as_skips && !vka_pso_wait);
        return 0;
    }
    if (!strcmp(mode, "refused")) {
        assert(!vka_gfx_pipeline(sh, &layout, &key) && !vka_pso_wait && !g_as_skips);
        return 0;
    }
    entry.busy = 1;
    if (!strcmp(mode, "feedback") || !strcmp(mode, "synchronous")) {
        if (!strcmp(mode, "feedback")) {
            static const dmsh_vk_entry e = {0};
            vs.e = &e; vs.own_mod = 1; vs.key = VKA_TF_KEY_XOR;
        }
        else g_as_n = 0;
        assert(vka_gfx_pipeline(sh, &layout, &key) == (VkPipeline)81);
        assert(waits == 1 && !vka_pso_wait && !g_as_skips);
        return 0;
    }
    if (!strcmp(mode, "publish")) {
        publish = 1;
        assert(vka_gfx_pipeline(sh, &layout, &key) == (VkPipeline)81);
        assert(!waits && !vka_pso_wait && !g_as_skips);
        return 0;
    }
    for (int i = 0; i < 2; i++) assert(!vka_gfx_pipeline(sh, &layout, &key) && vka_pso_wait);
    assert(!waits && g_as_skips == 2 && lookups == 1);
    if (!strcmp(mode, "worker-failure") || !strcmp(mode, "worker-hit")) {
        if (!strcmp(mode, "worker-failure")) entry.busy = 0;
        else publish = 1;
        VkPipeline p = vka_gfx_pipeline(sh, &layout, &key);
        assert(p == entry.p && !vka_pso_wait && g_as_skips == 2 && !waits && lookups == 1);
        return 0;
    }
    if (!strcmp(mode, "opaque")) late = 0;
    else { pass_redrawn(targets, 2); assert(!vka_pso_redrawn && vka_pso_kept_im == &kept); }   // (the wait is counted for the target that asks for it)
    assert(vka_gfx_pipeline(sh, &layout, &key) == (VkPipeline)81);
    assert(waits == 1 && lookups == 2 && !vka_pso_wait && g_as_skips == 2);
    assert(vka_gfx_pipeline(sh, &layout, &key) == (VkPipeline)81 && waits == 1 && lookups == 2);
    return 0;
}

int main(int argc, char **argv) {

    const char *mode = argv[1];
    int slot = !strcmp(mode, "middle") ? 8 : !strcmp(mode, "head") ? 0 : 16;
    int running = !strcmp(mode, "inflight"), fifo = !strcmp(mode, "fifo"), pw = !strcmp(mode, "prewarm");
    int redraw = !strcmp(mode, "redraw"), blend = !strcmp(mode, "blend"), aged = !strcmp(mode, "aged");
    as_threads();  // initialize the queue before selecting the test policy
    g_as_order = 1; g_as_fair_ns = 500;
    if (argc == 2) return hit(argc, argv);
    if (aged) g_as_fair_ns = 10;
    if (fifo) g_as_order = 0;
    for (int i = 0; i < 17; ++i) {
        as_job *j = &jobs[i];
        j->g = i == slot && !running && !pw ? &entry : &others[i];
        j->t0 = 100 + i;
        j->cost = i == slot ? 1000 : 100 - i;
        j->cs = i != slot && !(i & 1);
        *g_as_tail = j;
        g_as_tail = &j->next;
    }
    g_as_n = !blend;
    late = g_lb_n = blend;
    vka_shader vs = {0}, *sh[VKA_NSTAGE] = {&vs};
    vka_layout layout = {.layout=(VkPipelineLayout)1};
    vka_gkey key = {0};
    vka_img recent = {.wr_prev=8}, kept = {.wr_prev=1}, *targets[] = {&recent, &kept};
    entry.busy = 1;
    entry.pw = pw;
    pass_redrawn(targets, 1);
    assert(!vka_gfx_pipeline(sh, &layout, &key) && vka_pso_wait && !waits);
    if (!redraw) {
        pass_redrawn(targets, 2);
        assert(vka_gfx_pipeline(sh, &layout, &key) == (VkPipeline)81 && !vka_pso_wait && waits == 1);
    }
    assert(!g_as_needed);
    if (pos == 0) assert(!g_as_credit);
    as_threads();  // initialize the queue before selecting the test policy
    g_as_order = 1; g_as_fair_ns = 500;
    if (argc == 2) return hit(argc, argv);
    if (aged) assert(g_as_credit == -60 && g_as_old_n == 1);
    while (g_as_head) take_one();
    assert(taken == 17 && g_as_tail == &g_as_head && g_as_skips == 1);
    assert(g_as_cheap_n + g_as_old_n + g_as_needed_n == 17);
    if (running || pw) assert(pos == -1 && first == 15 && !g_as_needed_n);
    else if (fifo) assert(pos == 16 && first == 0 && !g_as_needed_n);
    else if (redraw) assert(pos == 16 && first == 15 && !g_as_needed_n);
    else if (aged) assert(pos == 1 && first == 0 && g_as_needed_n == 1);
    else assert(pos == 0 && first == slot && g_as_needed_n == 1);
}
_Atomic uint64_t g_hy_draws;
