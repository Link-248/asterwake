#define DM_VK_SPARSE_GEOMETRY 1
#define LATE_MAX_NS 1000000000ull
#include <time.h>
#include <setjmp.h>
#include <pthread.h>
#include <stdint.h>
#include <assert.h>
static uint64_t now;
static int wall_back, logged;
uint64_t now_ns(void) { return now; }
static int test_clock(clockid_t clock, struct timespec *t) {
    assert(clock == CLOCK_REALTIME || clock == CLOCK_MONOTONIC);
    t->tv_sec = now / 1000000000 + (clock == CLOCK_REALTIME ? wall_back : 0);
    t->tv_nsec = now % 1000000000; return 0;
}
static int test_wait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);

#define clock_gettime test_clock
#include "memory_host.h"
#include "gpu/nvn_mtl.h"
#define VK_KHR_ANDROID_SURFACE_EXTENSION_NAME "VK_KHR_android_surface"
#ifdef __APPLE__
#define RUSAGE_THREAD RUSAGE_SELF
#endif
#undef VLOG
#define VLOG(...) ((void)++logged)
#define dm_cond_wait_until test_wait
static int lock(pthread_mutex_t *m);
#define pthread_mutex_lock lock
// Execute the hang shutdown on this subprocess's main thread.
#define pthread_create(t, attr, fn, arg) ((void)(fn)(arg), 1)
#include "vka_dev.c"
#undef clock_gettime
#undef pthread_create
#undef pthread_mutex_lock
#undef dm_cond_wait_until

// Stop when completion_main returns to the top of its loop, after running
// the callbacks outside the fence lock.
static jmp_buf finished;
static uint64_t until_tick;
static int lock(pthread_mutex_t *m) {
    if (m == &g_fmu && until_tick && g_tick >= until_tick) longjmp(finished, 1);
    return pthread_mutex_lock(m);
}
static VkResult wait_gpu(VkDevice d, const VkSemaphoreWaitInfo *info, uint64_t timeout) {
    return VK_SUCCESS;
}
static void step(void) {
    assert(g_post[(g_tick + 1) % POST_RING].tick == g_tick + 1);
    until_tick = g_tick + 1;
    if (!setjmp(finished)) completion_main(NULL);
    until_tick = 0;
}
static void complete(uint64_t f) {
    vka_tick_post(g_tick + 1, f, NULL, 0, NULL);
    step();
}
void vka_perf_thread(int nice) {}
void vka_late_check(uint64_t f) {}
void vka_late_gate(uint64_t g) {}
void vka_exec_hang_report(uint64_t fence) {}
void vka_exec_hang_parts(void) {}
extern int expect_exit;
static VkResult signal_gate(VkDevice d, const VkSemaphoreSignalInfo *info) { return VK_SUCCESS; }
static int writes, seen;
static void effect(void *data, int n) { assert(!data); writes += n; }
static void observe(void *data) { seen = writes; }
static pthread_t th;
static struct replay { uint64_t fence, record, submit, complete; } replay;
static void *finish(void *data) { vka_fence_cpu(*(uint64_t *)data, NULL, 1, effect); return NULL; }
static int parallel, entered;
static pthread_cond_t barrier = PTHREAD_COND_INITIALIZER;
static void *waiter(void *p) { assert(!wait_done(*(uint64_t *)p, 300000000, VKA_WAIT_SYNC)); return NULL; }
static void advance(int expected, uint64_t t) {
    pthread_mutex_lock(&g_fmu);
    while (entered < expected) pthread_cond_wait(&barrier, &g_fmu);
    now = t; pthread_cond_broadcast(&barrier);
    pthread_mutex_unlock(&g_fmu);
}
static unsigned gate_waits, open_at;
static uint64_t budget;
static void deadline(uint64_t timeout, uint64_t delay, int pending, unsigned signal, unsigned count, int left) {
    g_gate_up = 1; gate_waits = g_gate_out = 0; g_gate_in = pending; open_at = signal;
    uint64_t start = 999900000;   // first wait may cross a second
    now = start + delay; budget = start + timeout;
    assert(vka_gate_drain(start, timeout) == left && gate_waits == count);
}
static void deadlines(void) {
    deadline(30000000, 30000001, 1, 0, 0, 1);  // preempted while releasing the queue
    deadline(30000000, 30000000, 1, 0, 0, 1);
    deadline(150000000, 149999999, 1, 0, 1, 1);
    deadline(30000000, 0, 1, 3, 3, 0);         // signalled
    deadline(30000000, 0, 1, 0, 60, 1);        // timeout with a pending gate
    deadline(0, 0, 1, 0, 0, 1);               // configured off
    deadline(30000000, 0, 0, 0, 0, 0);         // no pending work
}

static int test_wait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *dl) {
    if (cv == &g_gidle) {
        uint64_t end = (uint64_t)dl->tv_sec * 1000000000 + dl->tv_nsec;
        assert(mu == &g_gmu && end > now && end <= budget && end - now <= 500000);
        now = end;
        if (++gate_waits == open_at) g_gate_out++;
        return 0;
    }
    assert(cv == &g_fcv && mu == &g_fmu);
    uint64_t until = (uint64_t)dl->tv_sec * 1000000000 + dl->tv_nsec;
    assert(until > now);
    if (parallel) {
        entered++; pthread_cond_broadcast(&barrier);
        while (now < until) pthread_cond_wait(&barrier, mu);
        return ETIMEDOUT;
    }
    // A complete recording can begin and end between successive checks.
    if (replay.complete) {
        pthread_mutex_unlock(mu);
        if (now < replay.record && replay.record <= until) { now = replay.record; vka_recording(replay.fence); }
        if (now < replay.submit && replay.submit <= until) { now = replay.submit; vka_recording(0); }
        pthread_mutex_lock(mu);
    }
    now = until;
    if (!replay.complete) return ETIMEDOUT;
    if (now < replay.complete) return ETIMEDOUT;
    // Complete on a separate thread. It needs g_fmu and must wake this waiter.
    now = replay.complete; replay.complete = 0;
    assert(!pthread_create(&th, NULL, finish, &replay.fence));
    while (!vka_fence_ended(replay.fence)) assert(!pthread_cond_wait(cv, mu));
    return 0;
}
static void commits(void) {
    // The wall clock drops an hour between making the deadline and
    // entering the wait. No thread will signal this fence.
    wall_back = 3600;
    assert(!wait_done(1, 2000000, VKA_WAIT_SYNC));
    assert(now == 2000000);
    wall_back = 0;
    for (int mode = 0; mode <= 1; mode++) for (int at = 0; at <= 1; at++) {
        uint64_t t = V.tl_queued = g_submitted = g_tick = at ? POST_RING - 2 : 0, f = g_done = g_sent = at ? POST_RING - 3 : 0;
        memset(g_ended, 0, sizeof g_ended); memset(g_handed, 0, sizeof g_handed); writes = seen = 0; set_number("DM_VK_DONE_LAST", mode);
        // Queue A's submission (fence 1) is cut at a wait; B's (fence 2) runs meanwhile; then A's rest, and fence 3
        vka_tick_post(t + 1, 0, NULL, 1, effect); vka_tick_post(t + 2, f + 2, NULL, 10, effect);
        vka_after(f + 1, observe, NULL);
        assert(vka_fence_queued() == f);
        if (!mode) { step(); assert(writes == 1 && vka_tick_done() == t + 1 && !vka_fence_ended(f + 1)); }   // the part's effects land before its fence ends
        step(); assert(writes == 11 && vka_tick_done() == t + 2);
        assert(vka_fence_ended(f + 2) && !vka_fence_ended(f + 1) && vka_done() == f && !seen);           // B is done, A is not, nothing A holds is let go
        assert(wait_done(f + 2, 1000, VKA_WAIT_SYNC) && !wait_done(f + 2, 1000, VKA_WAIT_ALL) && !wait_done(f + 1, 1000, VKA_WAIT_ACQ));
        vka_tick_post(t + 3, f + 1, NULL, 100, effect); assert(vka_fence_queued() == f + 2);
        step(); assert(vka_done() == f + 2 && seen == 111 && wait_done(f + 2, 0, VKA_WAIT_ALL));
        vka_fence_cpu(f + 3, NULL, 1000, effect); assert(vka_done() == f + 3 && writes == 1111);              // without the GPU
        // After a hang every post is drained in order
        V.tl_queued = t + 3; vka_tick_post(++V.tl_queued, f + 5, NULL, 1, effect); vka_hang_declared = 1;
        vka_fence_cpu(f + 4, NULL, 1, effect); assert(V.tl_queued == t + 5 && writes == 1111);
        step(); assert(vka_done() == f + 5 && writes == 1113 && vka_tick_done() == t + 5); vka_hang_declared = 0;
        for (int i = 0; i < POST_RING; i++) assert(!g_post[i].tick);
    }
    // A game's limit of 0.3 s counts from when the GPU has the work: recorded for 0.7 s, ended 0.2 s after that
    uint64_t f = vka_done() + 1, t = now_ns();
    vka_recording(f - 1); replay = (struct replay){f, t + 300000000, t + 700000000, t + 900000000};
    assert(wait_done(f, 300000000, VKA_WAIT_SYNC) && logged == 1); t = now_ns() - t; assert(t > 850000000 && t < 1500000000); pthread_join(th, NULL);
    // Parked, or behind the one being recorded: the limit stands. So do a poll's, and a wait of ours for everything
    for (int k = 0; k < 4; k++) {
        vka_recording(k == 1 ? f + 2 : k ? f + 1 : 0); t = now_ns();
        uint64_t limit = k == 2 ? 200000000 : 300000000;
        assert(!wait_done(f + 1, limit, k == 3 ? VKA_WAIT_ALL : VKA_WAIT_SYNC)); t = now_ns() - t; assert(t == limit);
    }
    assert(logged == 1);
    // The driver has fence b whole while the older a, parked before, is recorded: b is timed by the GPU alone
    uint64_t a = vka_done() + 1, b = a + 1;
    vka_tick_post(++V.tl_queued, b, NULL, 1, effect); vka_recording(a); t = now_ns();
    assert(vka_fence_queued() < b && !wait_done(b, 300000000, VKA_WAIT_SYNC)); t = now_ns() - t; assert(t == 300000000);
    vka_recording(0); step(); assert(vka_fence_ended(b) && !vka_fence_ended(a) && logged == 1);
    // A replay that never gets done with one submission: the wait ends with the game's own answer (after a minute; here a second)
    vka_recording(b + 1); t = now_ns(); assert(!wait_done(b + 1, 300000000, VKA_WAIT_SYNC) && logged == 2); t = now_ns() - t; assert(t > 1000000000 && t < 2000000000);
    // One that gets on, slowly: waited for, however long it takes in all
    f = b + 3; vka_recording(f - 1); t = now_ns();
    replay = (struct replay){f, t + 800000000, t + 1600000000, t + 1600000000};
    assert(wait_done(f, 300000000, VKA_WAIT_SYNC)); t = now_ns() - t; assert(t > 1500000000 && t < 2500000000); pthread_join(th, NULL);
    // Both fences left the worker input and parked. Only the first one resumes.
    a = f + 1; b = a + 1; vka_taken_fence = b; vka_recording(a); t = now_ns();
    assert(!wait_done(b, 300000000, VKA_WAIT_SYNC));
    uint64_t parked = now_ns() - t;
    // The 95 ms recording ends before the first 100 ms check, then the GPU needs another 200 ms.
    f = b + 1; vka_taken_fence = f; vka_recording(f); t = now_ns();
    replay = (struct replay){f, t, t + 95000000, t + 295000000};
    int ready = wait_done(f, 250000000, VKA_WAIT_ACQ);
    if (ready) pthread_join(th, NULL);
    if (parked != 300000000 || !ready) fprintf(stderr, "parked %llu ms, 295 ms completion %s at %llu ms\n",
        (unsigned long long)(parked / 1000000), ready ? "observed" : "missed", (unsigned long long)((now_ns() - t) / 1000000));
    assert(parked == 300000000 && ready && now_ns() - t == 295000000);
    // Only recording time counts. This wait stands parked for 30 ms, records for 65, then times out after 315 ms.
    f++; vka_taken_fence = f; t = now_ns(); replay = (struct replay){f, t + 30000000, t + 95000000, t + 400000000};
    assert(!wait_done(f, 250000000, VKA_WAIT_SYNC) && now_ns() - t == 315000000);
    // Two simultaneous waits. B stays parked, A records, then hands off while the worker is still in commit.
    pthread_t wa, wb; parallel = 1; a = f + 1; b = a + 1; vka_taken_fence = b; vka_recording(a); t = now_ns();
    assert(!pthread_create(&wb, NULL, waiter, &b)); advance(1, t);
    assert(!pthread_create(&wa, NULL, waiter, &a));
    advance(2, t + 100000000); advance(4, t + 200000000); advance(6, t + 300000000);
    pthread_join(wb, NULL);
    vka_tick_post(++V.tl_queued, a, NULL, 1, effect);
    advance(7, t + 400000000); advance(8, t + 500000000); advance(9, t + 600000000);
    pthread_join(wa, NULL);
    assert(!g_record_waits && !g_watching); vka_recording(0); step();
}

static struct obj { uint64_t fence; int at; } o[40]; static int freed;
static void drop(void *p) { struct obj *b = p; assert(g_done >= b->fence && !b->at); b->at = ++freed; }
static void objects(void) {
    for (int i = 0; i < 40; i++) { o[i].fence = 1 + (uint64_t)i / 10; vka_after(o[i].fence, drop, &o[i]); }
    assert(!freed);
    for (int f = 1; f <= 4; f++) { complete((uint64_t)f); assert(freed == 10 * f); }
    for (int i = 0; i < 40; i++) assert(o[i].at == i + 1);
    struct obj late = {4}; vka_after(4, drop, &late); assert(late.at == 41);   // already done: at once

}
void enable_waits(void);
static void *brief_wait(void *which) {
    int how = *(int *)which;
    int was = vka_worker_cpu_wait(17, how);
    assert(vka_worker_cpu_blocked() == (how == VKA_WAIT_ALL ? 17 : 0));
    assert(vka_worker_cpu_blocked_gate() == (how == VKA_WAIT_SYNC ? 16 : 17));
    vka_worker_cpu_wait_end(was);
    return NULL;
}
static void *acquire(void *p) {
    _Atomic int *stage = p;
    int was = vka_worker_cpu_wait(12, VKA_WAIT_ACQ);
    atomic_store(stage, 1);
    while (atomic_load(stage) != 2) sched_yield();
    assert(vka_worker_cpu_blocked_gate() == 12 && !vka_worker_cpu_blocked());
    vka_worker_cpu_wait_end(was);
    return NULL;
}
static void overlap(void) {
    now = 1;
    enable_waits();
    for (int how = VKA_WAIT_ALL; how <= VKA_WAIT_ACQ; how++) {
        uint32_t word = 0;
        g_gate[0] = (gate_t){.fence = 10, .w = &word, .value = 1};
        g_gate_in = 1; g_gate_out = 0;
        int was = vka_worker_cpu_wait(10, VKA_WAIT_SYNC);
        pthread_t t;
        assert(!pthread_create(&t, NULL, brief_wait, &how));
        assert(!pthread_join(t, NULL));
        // The larger wait ended. SyncWait(10) alone must not open its own gate.
        gate_poll_locked(); now += 3000000; gate_poll_locked();
        assert(!g_gate_out && !vka_worker_cpu_blocked() && vka_worker_cpu_blocked_gate() == 9);
        word = 1; gate_poll_locked(); assert(g_gate_out == 1);
        vka_worker_cpu_wait_end(was);
        assert(!vka_worker_cpu_blocked_gate() && !vka_worker_cpu_blocked());
    }
    // The oldest waiter can leave first. Its park release must disappear
    // while the acquire still holds the larger gate threshold.
    _Atomic int stage = 0; pthread_t t;
    int was = vka_worker_cpu_wait(7, VKA_WAIT_ALL);
    assert(!pthread_create(&t, NULL, acquire, &stage));
    while (!atomic_load(&stage)) sched_yield();
    assert(vka_worker_cpu_blocked() == 7 && vka_worker_cpu_blocked_gate() == 12);
    vka_worker_cpu_wait_end(was);
    atomic_store(&stage, 2);
    assert(!pthread_join(t, NULL));
    assert(!vka_worker_cpu_blocked_gate() && !vka_worker_cpu_blocked());
}

static int calls, wait_first;
static VkResult result;
static VkResult bind_view(VkQueue q, uint32_t n, const VkBindSparseInfo *b, VkFence f) {
    calls++;
    return result;
}
static VkResult before(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    calls++;
    return result;
}

static void sparse(void) {
    vk.vkQueueBindSparse = bind_view;
    vk.vkQueueSubmit = before;
    geo_order = (VkSemaphore)1;
    VkSparseMemoryBind page = {.size = 4096};
    result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(!vka_geometry_queue((VkBuffer)1, &page, 1) && !vka_hang_declared && !geo_value);
    result = VK_SUCCESS;
    assert(vka_geometry_queue((VkBuffer)1, &page, 1) && geo_value == 1);
    result = VK_ERROR_DEVICE_LOST;
    for (wait_first = 0; wait_first < 2; wait_first++) {
        set_number("DM_VK_GEO_WAIT", wait_first);
        calls = vka_hang_declared = 0;
        assert(!vka_geometry_queue((VkBuffer)1, &page, 1));
        assert(vka_hang_declared == 1 && geo_value == 1);
        assert(!vka_geometry_queue((VkBuffer)1, &page, 1) && calls == 1);
    }
}


void vks_queue_locked(uint32_t *nw, VkSemaphore *ws, uint64_t *wv, VkPipelineStageFlags *st) {}
_Atomic int vka_crash_active;
void vka_crash_submit(VkCommandBuffer cb, VkResult r, int entering) { abort(); }
static VkResult queue(VkQueue q, uint32_t n, const VkSubmitInfo *info, VkFence f) {
    const VkTimelineSemaphoreSubmitInfo *ti = info->pNext;
    assert(!vka_hung() && !info->commandBufferCount && n == 1);
    if (!calls) assert(ti->waitSemaphoreValueCount == 1 && *ti->pWaitSemaphoreValues == 9);
    else assert(!ti->waitSemaphoreValueCount);
    calls++;
    return result;
}
static void recovery(void) {
    vk.vkQueueSubmit = queue;
    g_gate_up = 1;
    g_gate_sem = (VkSemaphore)1;
    V.tl_queued = g_tick = 6;
    g_done = g_sent = 1;
    assert(vka_fence_recover(2, 9, NULL, 2, effect) == 7 && calls == 1);
    assert(vka_fence_recover(0, 0, NULL, 2, effect) == 8 && calls == 2);
    result = VK_ERROR_OUT_OF_HOST_MEMORY;
    assert(vka_fence_recover(3, 0, NULL, 2, effect) == 9 && calls == 3 && vka_hung() && !vka_is_lost());
    assert(vka_fence_recover(4, 0, NULL, 2, effect) == 10 && calls == 3);
    vka_hang_declared = 0;
    result = VK_ERROR_DEVICE_LOST;
    assert(vka_fence_recover(5, 0, NULL, 2, effect) == 11 && calls == 4 && vka_is_lost() && !writes);
    step();
    assert(writes == 10 && g_done == 5 && g_tick == 11);
}

void staging(const char *which, const char *mode);
void affinity(void);
void use_worker(int on);
void init_texture(vka_img *im);
void vka_rp_sub_begin(void) { assert(vka_fence_last() == 1); }
uint64_t vka_rp_sub_commit(uint64_t f) { assert(!f); return vka_fence_next(); }
uint64_t vka_place_seq(void) { return 0; }
void vka_place_wait(uint64_t seq) {}
uint64_t vka_frame(void) { return 4; }
static int queued, destroyed;
static vka_img img;
static void retire_pre(void *arg) { assert(arg == &img); queued++; }
static void retire_img(void *arg) { assert(arg == &img); destroyed++; }
static void *other(void *arg) {
    vka_img local = {0};
    assert(vka_tex_ref(&local)->last_fence == 1);
    return NULL;
}

static void retirement(int hot, int worker_up) {
    init_texture(&img);
    V.replay_hot = hot;
    use_worker(worker_up);
    assert(vka_fence_next() == 1);
    complete(1);
    mtl_sub_begin();
    for (int i=0; i<8; i++) {
        pthread_t thread;
        assert(!pthread_create(&thread,NULL,other,NULL));
        assert(!pthread_join(thread,NULL));
    }
    if (worker_up) assert(mtl_sub_commit() == 2);
    assert(vka_tex_acquire(1) == &img && img.refs == 1 && img.holds == 1);
    vka_after(vka_fence_use(),retire_pre,&img);
    assert(!queued);
    if (!worker_up) {
        assert(vka_fence_last() == 1);
        assert(mtl_sub_commit() == 2);
    }
    vka_after(img.last_fence,retire_img,&img);
    assert(!destroyed && g_after && g_after->fence == 2);
    vka_img outside = {0};
    assert(vka_tex_ref(&outside)->last_fence == 2);
    complete(2);
    assert(queued == 1 && destroyed == 1 && !g_after);
    img.last_fence = 3;  // A pending copy owns a later fence.
    assert(vka_tex_ref(&img)->last_fence == 3);
    assert(vka_tex_acquire(1)->last_fence == 3);

}

#include "scratch.inc"

int main(int argc, char **argv) {
    if (!strcmp(argv[1], "deadline")) { deadlines(); return 0; }
    if (!strcmp(argv[1], "affinity")) { vka_env_gen = 0; affinity(); return 0; }
    if (!strcmp(argv[1], "staging")) { staging(argv[2], argv[3]); return 0; }
    set_number("DM_VK_HANG_EXIT", 0);
    vk.vkWaitSemaphores = wait_gpu;
    vk.vkSignalSemaphore = signal_gate;
    if (!strcmp(argv[1], "scratch")) { scratch(); return 0; }
    if (!strcmp(argv[1], "shutdown")) {
        set_number("DM_VK_HANG_EXIT", 1);
        expect_exit = argc > 2;
        vka_replay_failed("replay", expect_exit ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY);
        abort();  // dm_host_shutdown exits the process
    }
    if (!strcmp(argv[1], "recover")) { recovery(); return 0; }
    if (!strcmp(argv[1], "commits")) commits();
    else if (!strcmp(argv[1], "objects")) objects();
    else if (!strcmp(argv[1], "overlap")) overlap();
    else if (!strcmp(argv[1], "sparse")) sparse();
    else if (!strcmp(argv[1], "retirement")) retirement(argc > 2, argc > 3);
    else abort();
}
