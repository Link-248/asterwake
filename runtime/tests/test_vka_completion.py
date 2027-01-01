"""Android replay: a fence ends with its own commit, after that commit's effects, whatever other queues wait for."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.', 'third_party/vulkan-headers/include')]


VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


class CompletionOrder(unittest.TestCase):
    def test_hang_report_identifies_the_pending_work(self):
        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vulkan/vka_hangparts.h"
static struct { unsigned barriers; } vk;
#define vkCmdPipelineBarrier(...) barriers++
#define vka_hung() 0
#define vka_crumbs_level() 2
#define watch_copy(...) ((void)0)
#define fill_range(...) ((void)0)
#define VKA_ENV(k, d) (d)
#define VLOG(...) ((void)0)
#define vka_rp_zstats(...) ((void)0)
#define vka_gbar_settle(cb) ((void)0)
#define part_moves_take() 0
#define gate_take() 0
#define now_ns() 1
static struct { int n; } *g_drops;
static struct { uint64_t serial; } S;
static unsigned g_slot_i = 1, g_slot_parts[] = {1}, g_part_draws[1][2];
static uint64_t g_frame, g_stat_draws, g_chunk_d0;
static VkCommandBuffer g_cb = (VkCommandBuffer)1, next = (VkCommandBuffer)2;
enum { QPS = 4, NCHUNK = 1 };
"""
        code += take(VK / 'vka.h', 'VKA_NSLOT CR_PART_BEGIN')
        code += take(VK / 'vka_exec_parts.h', 'NSLOT NHREC hrec_state')
        code += take(VK / 'vka_gputime.c', 'g_hrec g_visibility g_last_visibility record_visibility')
        replay = VK / 'vka_exec.c'
        code += take(replay, 'part_arg g_cur_fence g_next_fence vka_rp_prep_fence g_job_frame g_job_frame_set vka_rp_frame')
        code += take(VK / 'vka_crumbs.c', 'CRUMB_N crumb_t g_crumb g_crumb_id g_crumb_fence g_crumb_lv vka_crumb')
        chunk = take(replay, 'chunk')
        commit = take(replay, 'sub_commit')
        report = take(VK / 'vka_gputime.c', 'vka_exec_hang_report')
        code += r"""
static char line[192];
static uint64_t g_slot_frame[] = {19}, g_slot_started[1];
static uint64_t g_cal_prev[1][4] = {{50, 60}};
static unsigned g_part_seen, g_slot_ts[NSLOT] = {1};
static struct { uint64_t fence; } g_slot[1];
#define VRED(...) snprintf(line, sizeof line, __VA_ARGS__)
#define g_ts_ok 1
#define vka_is_lost() 0
#define vka_device_lost(...) assert(0)
static VkResult get(VkDevice d, VkQueryPool p, unsigned i, unsigned n, size_t s, void *out, VkDeviceSize z, VkQueryResultFlags f) {
    uint64_t *r = out; r[0] = 50 + 10 * i; r[1] = 1; return VK_SUCCESS;
}
static struct { PFN_vkGetQueryPoolResults get; } qf = {get};
static VkQueryPool g_qp;
static struct { VkDevice dev; } V;
""" + take(VK / 'vka_gputime.c', 'vka_exec_hang_parts') + r"""
static void show_splits(void) {
""" + report[report.index('unsigned k ='):report.index('vka_qtrace_dump()')] + r"""
}
int main(void) {
    g_frame = 20; g_job_frame_set = 1; g_job_frame = 19;
    g_crumb_fence = 11;   // The last commit was on a different queue.
    g_prep_fence = 12; S.serial = 2;
    vka_crumb(g_cb, CR_PART_BEGIN, 0);
    assert(g_crumb[1].fence == 12 && g_crumb[1].part == 1);
    g_cur_fence = 12;
    unsigned k = 0;
""" + chunk[chunk.index('uint32_t part ='):chunk.index('vka_up_flush()')] + r"""
    vka_crumb(next, CR_PART_BEGIN, 0);
    assert(g_crumb[2].kind == CR_PART_END && g_crumb[2].part == 1 && g_crumb[3].part == 2);
    assert(vk.barriers == 6);
    uint64_t g_sub_draws0 = 0, g_stat_ops = 0, g_sub_ops0 = 0, g_stat_skipped = 0, g_sub_skip0 = 0, g_sub_t0 = 0;
    unsigned g_oq_head = 1, g_sub_queries0 = 0, g_rc_paths = 1;
    for (unsigned fence = 12; fence < 12 + NSLOT; ++fence) {
""" + commit[commit.index('g_hrec[fence %'):commit.index('if (g_rc_paths &')] + r"""
    }
    assert(g_hrec[12 % NHREC].fence == 12 && g_hrec[12 % NHREC].frame == g_crumb[1].frame);
    assert(g_visibility[12 % NHREC] >> 19 == 12);
    g_slot_started[0] = 1;  // Waiting to reuse the oldest slot. Its timestamps are still live.
    show_splits(); assert(!*line);
    g_slot_parts[0] = 1;
    vka_exec_hang_parts(); assert(strstr(line, "previous use"));
    g_cal_prev[0][0] = g_cal_prev[0][1] = 0;
    vka_exec_hang_parts(); assert(strstr(line, "1 of 1"));
    g_slot_parts[0] = 2;
    g_slot_started[0] = 0;  // The encoder need not have submitted the part yet.
    show_splits(); assert(strstr(line, "splits recorded 1") && !strstr(line, "handed"));
}
"""
        self.run_fixture(code)

    def test_lost_device_exit_request(self):
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>
#define __ANDROID__ 1
#define pthread_setname_np(...) ((void)0)
#define LOG(...) ((void)0)
#define now_ns() 0
static int lost, protected, watchdog, message, running;
// Once a hang is declared even an unsubmitted batch can report device loss.
static _Atomic int vka_hang_declared;
static int vka_is_lost(void) { return lost || vka_hang_declared; }
static pthread_mutex_t g_tlsmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_tlsfcv = PTHREAD_COND_INITIALIZER, g_tlscv = PTHREAD_COND_INITIALIZER;
#define VKA_ENV(k, d) (d)
#define VRED(...) ((void)0)
#define vka_exec_hang_report(...) ((void)0)
#define vka_gate_hang_report() ((void)0)
#define vka_exec_hang_parts() assert(!lost)
#define fault_report() assert(lost)
#define pthread_create(th, attr, fn, arg) (fn(arg), 0)
#define pthread_detach(th) ((void)0)
static void plat_after_ns(uint64_t ns, void (*f)(void *), void *p) { watchdog = ns == 1500000000; }
static int written;
static void hlecount_flush(void) {}
void dm_rec_finish(void) {}
void dm_cheats_exit(void) { assert(watchdog && !running && !message); written = 1; }   // on disk before the game may use up the watchdog
void dm_audio_suspend(int on) {
    assert(written && !running && message == (lost && protected ? 4 : 0));
}
void dm_gfx_suspend(int on) { assert(!running); }
void vka_pso_clean_exit(void) {}
void vka_sup_report(void) {}
void nxin_release(void) {}
enum { MSG_EXIT = 4, LC_EXIT_BEGIN = 11, LC_EXIT_END };
static void lifecycle_post(int ev) { running = ev == LC_EXIT_BEGIN; }
static void mq_push(uint32_t m);
"""
        code += take('runtime/services/hle_oe.c', 'g_exit_section dm_exit_section dm_exit_request')
        code += r"""
static void mq_push(uint32_t m) {
    assert(watchdog && running && !message);
    message = m;
    assert(!dm_exit_request(0));  // Stop overlaps after the game took the message.
    g_exit_section = 0;   // The game finished its save.
}
"""
        code += take('runtime/shell/launcher.c', 'nxhost_lifecycle')
        code += take('runtime/shell/hle_lifecycle.c', 'shutdown_late dm_host_shutdown')
        code += take(VK / 'vka_dev.c', 'hang_exit_main hang_declare')
        code += r"""
void vka_atlas_report(void) {}
int main(void) {
    for (lost = 0; lost < 2; ++lost) for (protected = 0; protected < 2; ++protected) {
        pid_t p = fork(); assert(p >= 0);
        if (!p) { g_exit_section = protected; hang_declare(2, 1, 0, lost ? "submit returned -4" : "no progress"); _exit(1); }
        int s; assert(waitpid(p, &s, 0) == p && WIFEXITED(s) && WEXITSTATUS(s) == 0);
    }
}
"""
        self.run_fixture(code)

    def test_sparse_buffer_queue_loss(self):
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <vulkan/vulkan_core.h>
static struct { VkDevice dev; VkQueue q; pthread_mutex_t qmu; } V = {.qmu = PTHREAD_MUTEX_INITIALIZER};
static int calls, lost, wait_first;
static VkResult result;
#define VKA_ENV(k, d) wait_first
#define VRED_ONCE(...) ((void)0)
static int vka_hung(void) { return lost; }
static void vka_device_lost(const char *what) { lost++; }
static VkResult bind_view(VkQueue q, uint32_t n, const VkBindSparseInfo *b, VkFence f) {
    calls++;
    return result;
}
static VkResult before(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    calls++;
    return result;
}
static struct {
    PFN_vkCreateSemaphore vkCreateSemaphore;
    PFN_vkQueueBindSparse vkQueueBindSparse;
    PFN_vkQueueSubmit vkQueueSubmit;
} vk = {NULL, bind_view, before};
"""
        code += take(VK / "vka_dev.c", "geo_order geo_value vka_geometry_queue")
        code += r"""
int main(void) {
    geo_order = (VkSemaphore)1;
    VkSparseMemoryBind page = {.size = 4096};
    result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(!vka_geometry_queue((VkBuffer)1, &page, 1) && !lost && !geo_value);
    result = VK_SUCCESS;
    assert(vka_geometry_queue((VkBuffer)1, &page, 1) && geo_value == 1);
    result = VK_ERROR_DEVICE_LOST;
    for (wait_first = 0; wait_first < 2; wait_first++) {
        calls = lost = 0;
        assert(!vka_geometry_queue((VkBuffer)1, &page, 1));
        assert(lost == 1 && geo_value == 1);
        assert(!vka_geometry_queue((VkBuffer)1, &page, 1) && calls == 1);
    }
}
"""
        self.run_fixture(code)

    def test_overlapping_fence_waits(self):
        worker = (VK / "vka_worker.c").read_text()
        code = r"""
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <sched.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#define vka_qtrace(...) ((void)0)
#define vka_gate_cpu_wait(f) ((void)0)
#define vka_hung() 0
#define vka_tick_done() 1
#define VKA_ENVF(name, def) (def)
#define VLOGQ(...) ((void)0)
#define VRED(...) ((void)0)
typedef int VkEvent;
enum { NGATE = 1, VKA_WAIT_ALL = 1, VKA_WAIT_SYNC, VKA_WAIT_ACQ };
static int g_qs_on = 1;
static _Atomic int g_gate_hold;
static uint64_t now = 1;
static uint64_t now_ns(void) { return now; }
"""
        code += take(VK / 'vka_worker.c', 'g_mu g_kick t_worker g_cpu_want')
        code += worker[worker.index('uint64_t vka_worker_cpu_blocked('):worker.index('static void qs_step(')]
        code += take(VK / 'vka_dev.c', 'gate_t g_gate gate_pred')
        code += 'static void gate_open_locked(int why) { g_gate_out++; }\n'
        code += take(VK / 'vka_dev.c', 'gate_poll_locked')
        code += r"""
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
int main(void) {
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
"""
        self.run_fixture(code)

    def test_each_commit(self):
        dev = (VK / "vka_dev.c").read_text()

        def part(first, end):
            a = dev.index(first)
            return dev[a:dev.index(end, a)]

        code = r"""
#define LATE_MAX_NS 1000000000ull
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
enum { VKA_WAIT_ALL = 1, VKA_WAIT_SYNC, VKA_WAIT_ACQ };
static int last, hung;
static struct { uint64_t tl_queued; pthread_mutex_t qmu; } V = {.qmu = PTHREAD_MUTEX_INITIALIZER};
#define VKA_ENV(key, def) last
#define vka_late_check(v) ((void)0)
#define vka_hung() hung
static int vka_worker_cpu_wait(uint64_t f, int how) { return 0; }
static void vka_worker_cpu_wait_end(int was) {}
#define VLOG(...) logged++
static int logged;
// Measure the deadlines requested by wait_done. A descheduled test process can
// take arbitrarily long to return from even a single 100 ms timed wait.
static uint64_t now;
static int wall_back;
static uint64_t ns(void) { return now; }
static uint64_t now_ns(void) { return now; }
static int test_clock(clockid_t clock, struct timespec *t) {
    assert(clock == CLOCK_REALTIME || clock == CLOCK_MONOTONIC);
    t->tv_sec = now / 1000000000 + (clock == CLOCK_REALTIME ? wall_back : 0);
    t->tv_nsec = now % 1000000000; return 0;
}
static int test_wait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
"""
        code += part("enum { POST_RING =", "uint64_t vka_fence_last(")
        code += '#define clock_gettime test_clock\n#include "base/cond_wait.h"\n#define dm_cond_wait_until test_wait\n'
        code += part("void vka_tick_post(", "extern _Thread_local void *vka_cw_site;")
        code += "#undef dm_cond_wait_until\n#undef clock_gettime\n"
        code += part("void vka_after(", "// ---------- Gates")
        # Complete exactly the requested value, as on a successful timeline wait.
        code += "static void step(void) { pthread_mutex_lock(&g_fmu);\n    assert(g_post[(g_tick + 1) % POST_RING].tick == g_tick + 1);\n"
        code += part("uint64_t done = g_tick, sub = done + 1;", "uint64_t v = 0;")
        code += "uint64_t v = want;\n"
        code += part("if (vka_hung()) v = sub;", "\n    }\n    return NULL;")
        code += r"""
}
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
static int test_wait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *dl) {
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
int main(void) {
    // The wall clock drops an hour between making the deadline and
    // entering the wait. No thread will signal this fence.
    wall_back = 3600;
    assert(!wait_done(1, 2000000, VKA_WAIT_SYNC));
    assert(now == 2000000);
    wall_back = 0;
    for (int mode = 0; mode <= 1; mode++) for (int at = 0; at <= 1; at++) {
        uint64_t t = V.tl_queued = g_submitted = g_tick = at ? POST_RING - 2 : 0, f = g_done = g_sent = at ? POST_RING - 3 : 0;
        memset(g_ended, 0, sizeof g_ended); memset(g_handed, 0, sizeof g_handed); writes = seen = 0; last = mode;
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
        V.tl_queued = t + 3; vka_tick_post(++V.tl_queued, f + 5, NULL, 1, effect); hung = 1;
        vka_fence_cpu(f + 4, NULL, 1, effect); assert(V.tl_queued == t + 5 && writes == 1111);
        step(); assert(vka_done() == f + 5 && writes == 1113 && vka_tick_done() == t + 5); hung = 0;
        for (int i = 0; i < POST_RING; i++) assert(!g_post[i].tick);
    }
    // A game's limit of 0.3 s counts from when the GPU has the work: recorded for 0.7 s, ended 0.2 s after that
    uint64_t f = vka_done() + 1, t = ns();
    vka_recording(f - 1); replay = (struct replay){f, t + 300000000, t + 700000000, t + 900000000};
    assert(wait_done(f, 300000000, VKA_WAIT_SYNC) && logged == 1); t = ns() - t; assert(t > 850000000 && t < 1500000000); pthread_join(th, NULL);
    // Parked, or behind the one being recorded: the limit stands. So do a poll's, and a wait of ours for everything
    for (int k = 0; k < 4; k++) {
        vka_recording(k == 1 ? f + 2 : k ? f + 1 : 0); t = ns();
        uint64_t limit = k == 2 ? 200000000 : 300000000;
        assert(!wait_done(f + 1, limit, k == 3 ? VKA_WAIT_ALL : VKA_WAIT_SYNC)); t = ns() - t; assert(t == limit);
    }
    assert(logged == 1);
    // The driver has fence b whole while the older a, parked before, is recorded: b is timed by the GPU alone
    uint64_t a = vka_done() + 1, b = a + 1;
    vka_tick_post(++V.tl_queued, b, NULL, 1, effect); vka_recording(a); t = ns();
    assert(vka_fence_queued() < b && !wait_done(b, 300000000, VKA_WAIT_SYNC)); t = ns() - t; assert(t == 300000000);
    vka_recording(0); step(); assert(vka_fence_ended(b) && !vka_fence_ended(a) && logged == 1);
    // A replay that never gets done with one submission: the wait ends with the game's own answer (after a minute; here a second)
    vka_recording(b + 1); t = ns(); assert(!wait_done(b + 1, 300000000, VKA_WAIT_SYNC) && logged == 2); t = ns() - t; assert(t > 1000000000 && t < 2000000000);
    // One that gets on, slowly: waited for, however long it takes in all
    f = b + 3; vka_recording(f - 1); t = ns();
    replay = (struct replay){f, t + 800000000, t + 1600000000, t + 1600000000};
    assert(wait_done(f, 300000000, VKA_WAIT_SYNC)); t = ns() - t; assert(t > 1500000000 && t < 2500000000); pthread_join(th, NULL);
    // Both fences left the worker input and parked. Only the first one resumes.
    a = f + 1; b = a + 1; vka_taken_fence = b; vka_recording(a); t = ns();
    assert(!wait_done(b, 300000000, VKA_WAIT_SYNC));
    uint64_t parked = ns() - t;
    // The 95 ms recording ends before the first 100 ms check, then the GPU needs another 200 ms.
    f = b + 1; vka_taken_fence = f; vka_recording(f); t = ns();
    replay = (struct replay){f, t, t + 95000000, t + 295000000};
    int ready = wait_done(f, 250000000, VKA_WAIT_ACQ);
    if (ready) pthread_join(th, NULL);
    if (parked != 300000000 || !ready) fprintf(stderr, "parked %llu ms, 295 ms completion %s at %llu ms\n",
        (unsigned long long)(parked / 1000000), ready ? "observed" : "missed", (unsigned long long)((ns() - t) / 1000000));
    assert(parked == 300000000 && ready && ns() - t == 295000000);
    // Only recording time counts. This wait stands parked for 30 ms, records for 65, then times out after 315 ms.
    f++; vka_taken_fence = f; t = ns(); replay = (struct replay){f, t + 30000000, t + 95000000, t + 400000000};
    assert(!wait_done(f, 250000000, VKA_WAIT_SYNC) && ns() - t == 315000000);
    // Two simultaneous waits. B stays parked, A records, then hands off while the worker is still in commit.
    pthread_t wa, wb; parallel = 1; a = f + 1; b = a + 1; vka_taken_fence = b; vka_recording(a); t = ns();
    assert(!pthread_create(&wb, NULL, waiter, &b)); advance(1, t);
    assert(!pthread_create(&wa, NULL, waiter, &a));
    advance(2, t + 100000000); advance(4, t + 200000000); advance(6, t + 300000000);
    pthread_join(wb, NULL);
    vka_tick_post(++V.tl_queued, a, NULL, 1, effect);
    advance(7, t + 400000000); advance(8, t + 500000000); advance(9, t + 600000000);
    pthread_join(wa, NULL);
    assert(!g_record_waits && !g_watching); vka_recording(0); step();
}
"""
        self.run_fixture(code)

    def test_replayed_sync_and_loss_after_submit(self):
        exe = whole(VK / "vka_exec.c")
        a = exe.index("case OP_FENCE_SYNC:   // inline"); sync = exe[a:exe.index("case OP_RENDER_COND:", a)]
        a = exe.index("cpu_effects:"); lost = exe[a:exe.index("\n}", a)]
        self.run_fixture(r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef struct { uint32_t magic, fenced; uint64_t fence; } sync_t;
enum { OP_FENCE_SYNC = 1 };
static uint64_t g_cur_fence, g_last_tick, posted; static int g_cb, cpu;
static uint64_t vka_fence_last(void) { return 20; }
static void abandon_recording(void) {}
static void post_run(void *p, int n) {}
static void vka_tick_post(uint64_t t, uint64_t f, void *p, int n, void (*fn)(void *, int)) { assert(f == 11 && fn == post_run); posted = t; }
static void vka_fence_cpu(uint64_t f, void *p, int n, void (*fn)(void *, int)) { cpu++; }
static void replay(sync_t *s) { const void *a = &s; switch (OP_FENCE_SYNC) { """ + sync + r""" } }
static uint64_t loss(void) { uint64_t fence = 11, ends = 11; void *ops = 0; int n = 0; goto cpu_effects;
""" + lost + r"""
}
int main(void) {
    sync_t s = {0, 1, 11}; g_cur_fence = 10; replay(&s); assert(s.fence == 11);    // submission 11 fenced it while 10 was still to be replayed
    s.fenced = 0; replay(&s); assert(!s.fenced);                                   // made anew by the game meanwhile
    g_cur_fence = 0; replay(&s); assert(s.fenced && s.fence == 21);                // inline: the fence to come
    g_last_tick = 7; assert(loss() == 11 && posted == 7 && !cpu);                  // submitted, then the device was lost: tick 7 is posted
    g_last_tick = 0; assert(loss() == 11 && cpu == 1);
}
""")

    def test_failed_replay_stops_before_later_parts(self):
        exe = whole(VK / "vka_exec.c")
        present = (VK / "vka_present.c").read_text()

        def part(first, end):
            start = exe.index(first)
            return exe[start:exe.index(end, start)]

        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int VkResult, VkCommandBuffer, VkSemaphore, VkPipelineStageFlags;
enum { VK_NULL_HANDLE, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ERROR_DEVICE_LOST = -4 };
static int hung, end_error, submit_error, ended, submitted, cpu, posted, recovered, retired, g_cb;
static _Atomic int g_device_lost;
static uint64_t g_last_tick;
#define vka_hung() hung
#define vka_done() 6
#define VRED(...) ((void)0)
#define vka_qtrace(...) ((void)0)
static void hang_declare(uint64_t want, uint64_t at, double s, const char *why) {
    assert(at == 6 && want == 7 && !hung);
    hung = 1;
}
static VkResult end(int cb) { assert(cb && !hung); ended++; return end_error; }
static struct { VkResult (*vkEndCommandBuffer)(int); } vk = {end};
static struct { void (*write)(int, int, int, uint32_t); } qf;
enum { VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qp };
#define cal_submit(...) ((void)0)
#define vka_gate_sem() 1
static VkResult submit(int cb, uint64_t *tick, uint64_t gate) {
    assert(cb && !hung && gate == 9);
    submitted++;
    if (!submit_error && tick) *tick = 12;
    return submit_error;
}
#define vka_submit(cb, tick, n, sem, val, stage, bin) submit(cb, tick, *(val))
#define vka_submit_gate submit
#define vka_gate_unsignalled(g) 0
"""
        code += take(VK / 'vka_dev.c', 'vka_device_lost vka_replay_failed')
        code += take('runtime/vulkan/vka_exec.c', 'g_part_moves vka_rp_image_move part_moves_take')
        code += take('runtime/vulkan/vka_exec.c', 'part_arg g_gate_next gate_take vka_rp_gate_pending vka_rp_gate_last part_submit')
        # Stop at the first access to the swapchain.
        start = present.index("static int present_one(")
        code += "typedef int pq_item; static int g_surf = 1;\n"
        code += present[start:present.index("    { static int rw =", start)] + "    return 1;\n}\n"
        code += r"""
#define NSLOT 1
#define NHREC 1
static struct { uint64_t sub_ns; } g_hrec[1];
static struct { uint64_t fence, tick; int sent; } g_slot[1];
static int g_slot_i = 1, g_slot_ts[1], g_slot_started[1], g_cal_on[1], g_cal_sig[1], g_t_cm_sub, g_sub_t0;
#define now_ns() 1
static int grid, g_mlfg_recorded, mlfg;
#define VKA_MLFG 1
#define vka_mlfg_commit(t) (assert(mlfg == -1), mlfg = (t))
#define vka_grid_enabled 1
#define vka_grid_commit(f) (grid = (f))
#define vka_nan_on() 0
#define vka_texstats_on() 0
#define vka_nan_commit(f) ((void)0)
#define vka_scratch_retire(f) (retired++)
#define vka_memu_retire(f) ((void)0)
static int pipelines;
#define vka_pso_retire() (assert(retired == 1 && !posted && !recovered), pipelines++)
#define vka_fence_recover(f, g, ...) (assert(!hung && (f) == ends && (g) == 9), recovered++, 13)
#define abandon_recording() (g_cb = 0)
#define vka_tick_post(t,f,...) (assert((t) == 12 && (f) == ends), posted++)
#define vka_fence_cpu(f,...) (assert(hung && (f) == ends), cpu++)
static uint64_t commit(uint64_t ends) {
    uint64_t fence = 7, tc1 = 0; unsigned ks = 0;
    g_gate_next = 9; g_last_tick = 0; g_cb = 1; g_mlfg_recorded = 1; mlfg = -1;
""" + part("    if (vka_hung()) goto cpu_effects;", "    unsigned k = (g_slot_i") + part(
            "    int moves = part_moves_take();", "    g_rec_ns +=") + part(
            "    uint64_t gt = gate_take();", "    if (atomic_load_explicit(&g_synclog") + r"""
    return fence;
""" + part("cpu_effects:", "uint64_t mtl_last_fence(") + r"""
static part_arg split_part(void) {
    unsigned k = 0, part = 1, ts = 0, next = 2;
    enum { QPS = 8 };
    g_cb = 1; g_gate_next = 9;
""" + part("    part_arg pe =", "\n") + r"""
    assert(!pb.moves && !g_part_moves);
    return pe;
}
int main(void) {
    const int errors[] = {0, -1, -2, VK_ERROR_DEVICE_LOST};
    for (int move = 0; move <= 1; move++) for (int final = 0; final <= 1; final++)
    for (int split = 1; split >= 0; split--) for (int submit = 0; submit <= 1; submit++)
    for (unsigned i = 0; i < sizeof errors / sizeof *errors; i++) {
        int error = errors[i], stop = error && (move || error == VK_ERROR_DEVICE_LOST);
        hung = g_device_lost = ended = submitted = cpu = posted = recovered = retired = pipelines = 0;
        grid = -1; g_slot_ts[0] = g_sub_t0 = 1;
        g_slot_started[0] = g_hrec[0].sub_ns = g_slot[0].sent = 0;
        end_error = submit ? 0 : error;
        submit_error = submit ? error : 0;
        if (move) { vka_rp_image_move(); vka_rp_image_move(); }
        part_arg later = {0};
        if (split) {
            part_arg pa = split_part();
            later = split_part();   // already recorded before the encoder sees pa
            assert(pa.moves == move && !later.moves);
            part_submit(&pa);
        } else assert(commit(final ? 7 : 0) == 7);
        assert(!g_part_moves && ended == 1 && submitted == !end_error);
        assert(hung == stop && g_device_lost == (error == VK_ERROR_DEVICE_LOST));
        assert(cpu == (!split && stop) && posted == (!split && !error));
        assert(recovered == (!split && error && !stop) && retired == posted + recovered && pipelines == retired);
        assert(g_slot_started[0] == posted && g_hrec[0].sub_ns == posted);
        assert(g_slot[0].sent == retired && grid == (retired ? (error ? 0 : 7) : -1));
        if (retired) assert(g_slot[0].tick == (error ? 13 : 12));
        if (!split) assert(!g_mlfg_recorded && mlfg == (error ? 0 : 12));
        assert(present_one(NULL, 0) == !stop);
        if (stop) {
            part_submit(&later);
            if (split) assert(commit(7) == 7 && cpu == 1 && !posted && !retired);
            assert(ended == 1 && submitted == !end_error);
        } else if (split) {
            end_error = submit ? 0 : -1; submit_error = -1;
            part_submit(&later);
            assert(ended == 2 && !hung);
            assert(commit(7) == 7 && !hung && recovered == 1 && !posted && retired == 1);
        }
    }
}
"""
        self.run_fixture(code)

    def test_recover(self):
        dev = (VK / "vka_dev.c").read_text()
        start = dev.index("uint64_t vka_fence_recover(")
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define VK_NULL_HANDLE 0
typedef int VkResult;
static int lost, error, submits, posts, stops, effects;
static uint64_t next = 6, dependency;
static int vka_hung(void) { return lost; }
static uint64_t vka_done(void) { return 1; }
static uint64_t tick_lost(void) { assert(lost); return ++next; }
static VkResult vka_submit_gate(int cb, uint64_t *tick, uint64_t gate) {
    assert(!cb && !lost);
    submits++;
    dependency=gate;
    if (error == -4) lost=1;
    *tick = error ? 0 : ++next;
    return error;
}
static void hang_declare(uint64_t want, uint64_t at, double s, const char *why) {
    assert(want==3 && at==1 && error && !lost);
    stops++;
    lost=1;
}
static void effect(void *p, int n) { effects++; }
static void vka_tick_post(uint64_t tick, uint64_t fence, void *ops, int n, void (*run)(void *, int)) {
    assert(tick==next && ops==&effects && n==2 && run==effect);
    posts++;
}
"""
        code += dev[start:dev.index("\n}", start)+2]
        code += r"""
int main(void) {
    assert(vka_fence_recover(2,9,&effects,2,effect)==7 && submits==1 && posts==1 && dependency==9);
    assert(vka_fence_recover(0,0,&effects,2,effect)==8 && submits==2 && posts==2);   // the part before a wait: a tick, no fence
    error=-1;
    assert(vka_fence_recover(3,0,&effects,2,effect)==9 && submits==3 && posts==3 && lost && stops==1);
    assert(vka_fence_recover(4,0,&effects,2,effect)==10 && submits==3 && posts==4 && stops==1);
    lost=0; error=-4;
    assert(vka_fence_recover(5,0,&effects,2,effect)==11 && submits==4 && posts==5 && lost && stops==1 && !effects);
}
"""
        self.run_fixture(code)

    def test_objects_freed_after_their_fence(self):
        """vka_after: never before the object's fence, and in the order let go"""
        dev = (VK / "vka_dev.c").read_text()

        def part(first, end):
            a = dev.index(first)
            return dev[a:dev.index(end, a)]

        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static uint64_t g_done; static pthread_mutex_t g_fmu = PTHREAD_MUTEX_INITIALIZER;
"""
        code += part("typedef struct after_rec", "static uint64_t g_fence,") + part("void vka_after(", "// ---------- Gates")
        code += "static void complete(uint64_t f) { pthread_mutex_lock(&g_fmu); g_done = f;\n"
        code += part("after_rec *run = NULL, **pp = &g_after;", "pthread_cond_broadcast(&g_fcv);") + "pthread_mutex_unlock(&g_fmu);\n"
        code += part("while (run) { after_rec *a = run;", "\n") + "}\n"
        code += r"""
static struct obj { uint64_t fence; int at; } o[40]; static int freed;
static void drop(void *p) { struct obj *b = p; assert(g_done >= b->fence && !b->at); b->at = ++freed; }
int main(void) {
    for (int i = 0; i < 40; i++) { o[i].fence = 1 + (uint64_t)i / 10; vka_after(o[i].fence, drop, &o[i]); }
    assert(!freed);
    for (int f = 1; f <= 4; f++) { complete((uint64_t)f); assert(freed == 10 * f); }
    for (int i = 0; i < 40; i++) assert(o[i].at == i + 1);
    struct obj late = {4}; vka_after(4, drop, &late); assert(late.at == 41);   // already done: at once
}
"""
        self.run_fixture(code)

    def run_fixture(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "completion"
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-pthread",
                            "-fsanitize=address,undefined", *INCLUDES, "-I", VK, "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
