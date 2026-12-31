"""Run the Android motion scheduler with a fake DSP and the real present condition variable."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
FLOW = (SRC / "lsfg_hexagon.inc").read_text()
PRESENT = (SRC / "vka_present.c").read_text()
FRAME = (SRC / "vka_framegen.c").read_text()


def part(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]


@unittest.skipUnless(shutil.which("cc"), "needs a C compiler")
class MotionTest(unittest.TestCase):
    def run_c(self, program):
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / 'test'
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-pthread", "-I", SRC.parent, "-x", "c", "-", "-o", str(exe)],
                           input=program, text=True, check=True)
            subprocess.run([str(exe)], check=True, timeout=8)

    def test_short_present_diagnostics(self):
        trace = part(PRESENT, "    if (gw_left && LOG_ON(present))", "    g_fr[k].held = im;")
        self.assertIn("pthread_mutex_unlock(&V.qmu); }\n" + trace, PRESENT)   # (the lock is given back in vkQueuePresentKHR or here: vka_present_handoff.h)
        self.run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
static unsigned lines;
static char line[512];
#define LOG_ON(group) enabled
#define VLOG(...) do { ++lines; snprintf(line, sizeof line, __VA_ARGS__); } while (0)
static void event(int enabled, int gw_left, int gw_restore, int generated, int accepted) {
    const struct { uint64_t ticket, fence; } item = {generated ? 0 : 19, 47}, *it = &item;
    uint64_t gw_wait = 1234567, wv[2] = {0, 42};
""" + trace + r"""
}
int main(void) {
    for (int i = 0; i < 10; i++) { event(0, 1, 1, 0, 1); event(1, 0, 0, 0, 1); }
    assert(!lines);
    for (int i = 0; i < 10; i++) event(1, 3, 0, 1, 1);
    assert(lines == 4 && strstr(line, "generated ticket=0"));
    for (int i = 0; i < 10; i++) event(1, 3, 0, 0, 0);
    assert(lines == 5 && strstr(line, "rejected ticket=19"));
    lines = 0;
    for (int i = 0; i < 10; i++) event(1, 3, i & 1, 0, 1);
    assert(lines == 4);
    assert(strstr(line, "game ticket=19 pending=3 wait_us=1234 frame_fence=47 submit_wait=42 restored=1"));
}
""")

    def test_present_gate_deadline(self):
        device = (SRC / "vka_dev.c").read_text()
        self.run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <time.h>
static int g_gate_up = 1, g_gmu, g_gidle;
static struct { int qmu; } V;
static uint64_t g_gate_in, g_gate_out, clock_ns, preempt_ns, budget;
static unsigned waits, open_at;
static int locked;
static double present_gate_wait_ms(void) { return budget / 1e6; }
static uint64_t now_ns(void) { return clock_ns; }
static int vka_gate_pending(void) { return g_gate_in > g_gate_out; }
static int vka_hung(void) { return 0; }
static void pthread_mutex_lock(int *m) { assert(!locked); locked = m == &V.qmu ? 1 : 2; }
static void pthread_mutex_unlock(int *m) {
    assert(locked == (m == &V.qmu ? 1 : 2)); locked = 0;
    if (m == &V.qmu) { clock_ns += preempt_ns; preempt_ns = 0; }
}
static int fake_clock(int id, struct timespec *p) {
    assert(id == CLOCK_MONOTONIC); p->tv_sec = 0; p->tv_nsec = 999900000; return 0;
}
#define clock_gettime fake_clock
static int dm_cond_wait_until(int *c, int *m, const struct timespec *t) {
    assert(c == &g_gidle && m == &g_gmu && locked == 2);
    uint64_t dt = t->tv_sec * 1000000000ull + t->tv_nsec - 999900000;
    assert(clock_ns < budget && dt && dt <= budget - clock_ns && dt <= 500000);
    clock_ns += dt;
    if (++waits == open_at) g_gate_out++;
    return 0;
}
""" + part(device, "int vka_gate_drain(", "\n\n// ---------- GPU hangs") + r"""
static void check(uint64_t timeout, uint64_t delay, int pending, unsigned signal, unsigned count, int left) {
    clock_ns = waits = g_gate_out = 0; g_gate_in = pending; budget = timeout; preempt_ns = delay; open_at = signal;
""" + part(PRESENT, "    uint64_t gw_ns =", "    { static uint64_t n, nw, nl, sum, mx;") + r"""
    assert(locked == 1 && waits == count && gw_left == left);
    assert(gw_had == !!(timeout && pending));
    pthread_mutex_unlock(&V.qmu);
}
int main(void) {
    check(30000000, 30000001, 1, 0, 0, 1);  // preempted while releasing the queue
    check(30000000, 30000000, 1, 0, 0, 1);
    check(150000000, 149999999, 1, 0, 1, 1);
    check(30000000, 0, 1, 3, 3, 0);         // signalled
    check(30000000, 0, 1, 0, 60, 1);        // timeout with a pending gate
    check(0, 0, 1, 0, 0, 1);               // configured off
    check(30000000, 0, 0, 0, 0, 0);         // no pending work
}
""")


    def test_present_deadline_and_source_release(self):
        self.run_c(r"""
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <time.h>
#include "base/cond_wait.h"
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pcv = PTHREAD_COND_INITIALIZER;
static uint64_t g_win_ack, g_win_gen, g_pq_read, g_pq_fill, g_pq_in, g_pq_done, g_pq_released;
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
""" + part(PRESENT, "void vka_present_motion_ready(", "#endif") +
                   part(PRESENT, "void mtl_present_wait(", "// The acquire sync") + r"""
static atomic_int answered, flushed;
static int ready(void) { return answered; }
static void *respond(void *arg) {
    mtl_present_wait(1);
    assert(g_pq_done == 0);
    answered = 1;
    vka_present_motion_ready();
    return NULL;
}
static void *flush(void *arg) { mtl_present_flush(); flushed = 1; return NULL; }
static void *supersede(void *arg) {
    mtl_present_wait(2);
    pthread_mutex_lock(&g_pmu);
    g_pq_fill++;
    pthread_cond_broadcast(&g_pcv);
    pthread_mutex_unlock(&g_pmu);
    return NULL;
}
int main(void) {
    pthread_t a, b;
    g_pq_fill = g_pq_in = g_pq_read = 1;
    assert(!pthread_create(&b, NULL, flush, NULL));
    assert(!pthread_create(&a, NULL, respond, NULL));
    assert(vka_present_motion(1, now_ns()+500000000, ready));
    pthread_join(a, NULL);
    assert(!flushed && g_pq_released == 1 && g_pq_done == 0);
    pthread_mutex_lock(&g_pmu);
    g_pq_done = 1;
    pthread_cond_broadcast(&g_pcv);
    pthread_mutex_unlock(&g_pmu);
    pthread_join(b, NULL);
    assert(flushed);
    g_pq_fill = g_pq_in = g_pq_read = 2;
    assert(!vka_present_motion(0, now_ns()-1, ready)); // expired, even if ready
    assert(g_pq_released == 1);
    g_win_gen++;
    assert(!vka_present_motion(0, now_ns()+500000000, ready));
    g_win_ack = g_win_gen;
    answered = 0;
    assert(!pthread_create(&a, NULL, supersede, NULL));
    assert(!vka_present_motion(1, now_ns()+500000000, ready));
    pthread_join(a, NULL);
    answered = 1;
    assert(!vka_present_motion(0, now_ns()+500000000, ready)); // pressure wins a tie
    g_pq_read = 3;
    assert(!vka_present_motion(1, 0, ready) && g_pq_released == 3);
    answered = 0;
    assert(!vka_present_motion(0, now_ns()+1000000, ready)); // timeout
}
""")

    def test_worker_history_and_budget(self):
        self.run_c(r"""
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#define VLOG(...) ((void)0)
typedef struct { struct { int history; } done; int sets; double ms[4]; } lsfg_npu_answer;
static struct {
    int enabled, ready, async, pending, gap, shared, expected;
    unsigned missed;
    unsigned posted, completed, released, busy, late, streak, slow, generated, direct;
    double input_ms, motion_ms;
    struct { int mot_direct; } x;
} H;
static struct { struct { double smoothed_interval; } pacer; unsigned warm_streak; } F;
static int flow_pipe = 1, flow_over_budget, flow_async_stopped, posted, joined, released, closed;
static uint64_t now = 2000000000;
static int answered, fail, slow, sets = 1, history = 3;
static uint64_t now_ns(void) { return now; }
static int lsfg_npu_pipe_answered(int pipe) { return answered; }
static void lsfg_npu_pipe_post(int pipe, uint64_t token, uint64_t count, void *x, int wait, int limit, int early, int ng) {
    assert(!H.pending && posted == released && token == (H.async ? 3 : 0));
    assert(limit == 32 && wait == (H.async ? 100 : 32) && ng == 1);
    posted++;
}
static int lsfg_npu_pipe_join(int pipe, lsfg_npu_answer *a) {
    assert(H.pending && joined < posted);
    *a = (lsfg_npu_answer){ {history}, sets, {22.0, 0.1, slow ? 20.0 : 2.1, 0.1} };
    joined++;
    return !fail;
}
static void lsfg_npu_pipe_mot_release(int pipe, uint64_t token) { assert(++released == joined); }
static void lsfg_npu_pipe_close(int pipe) { assert(!H.pending && posted == joined); closed++; }
static int vka_present_motion(int release, uint64_t deadline, int (*ready)(void)) {
    assert(release);
    return deadline > now && ready();
}
""" + part(FLOW, "static int flow_ready(", "// Only after queue idle") +
                   part(FLOW, "static int flow_take(", "// Every readback follows") + r"""
static int request(int ng, double game_t) {
    lsfg_npu_answer a;
    return flow_request(2, posted, ng, now-22000000, game_t, H.async, &a);
}
int main(void) {
    F.pacer.smoothed_interval = .032;
    H.shared = H.async = H.enabled = answered = 1;
    for (int i = 0; i < 2; i++) {
        assert(!request(1, 1.975) && H.pending && flow_reap());
    }
    for (int i = 0; i < 24; i++) assert(request(1, 1.975) && !H.pending && !H.slow);
    assert(H.x.mot_direct);
    assert(!request(0, 1.975) && H.pending && flow_reap() && !H.late);
    assert(!request(1, 1.900) && H.pending && H.late == 1 && flow_reap()); // stale backlog
    sets = 0;
    assert(!request(1, 1.975) && !H.pending);
    sets = 1; history = 2;
    assert(!request(1, 1.975) && !H.pending);
    history = 3; answered = 0;
    assert(!request(1, 1.975) && H.pending && H.late == 2);
    for (int i = 0; i < 5; i++) assert(!flow_reap() && joined == posted-1);
    answered = 1;
    assert(flow_reap() && H.streak == 0 && H.busy == 5);
    assert(!request(1, 1.975) && H.pending);
    flow_stop();
    assert(closed == 1 && !H.enabled && joined == released);
    H.enabled = 1;
    fail = 1;
    assert(!request(1, 1.975) && flow_reap() && !H.enabled && closed == 2);
    fail = 0;
    for (int async = 0; async < 2; async++) {
        H.async = slow = async;
        H.streak = 3; H.enabled = 1; H.slow = flow_over_budget = 0;
        for (int i = 0; i < 4; i++) assert(request(1, 1.975));
        assert(!request(1, 1.975) && flow_over_budget && !H.enabled);
    }
    slow = flow_over_budget = 0;
    for (int busy = 0; busy <= 1; busy++) {
        H.streak = busy ? 0 : 3;
        H.enabled = 1;
        H.missed = flow_async_stopped = 0;
        for (unsigned i = 1; i <= 5; i++) {
            answered = !busy;
            assert(!request(1, busy ? 1.975 : 1.900) && H.pending);
            if (busy) assert(!flow_reap() && !flow_reap());
            answered = 1;
            assert(flow_reap() && H.missed == i && H.enabled == (i < 5));
        }
        assert(flow_async_stopped);
    }
    flow_async_stopped = 0;
    H.enabled = 1;
    flow_disconnect();
    assert(!flow_async_stopped && posted == joined && joined == released);
}
""")

    def test_busy_pacing_and_stop(self):
        self.run_c(r"""
#include <assert.h>
#include <stdatomic.h>
static struct { int chain, out[1], quality, warm_streak, gens, out_period; struct { int issued; } pacer; } F;
static int retired, freed, errors, flow_async_stopped, busy, ticks, status;
static atomic_int g_state;
static int vka_queue_idle(void) { return retired; }
static void unavailable(const char *fmt, const char *msg) { errors++; }
static int flow_reap(void) { return !busy; }
#define lsfg_pacer_plan(...) (++ticks)
#define reason(...) ((void)0)
#define vka_fps_fg(s,m) (status=(s))
""" + part(FRAME, "static int teardown(void)", "    for (int i = 0; i < NFG; i++) if (F.fr[i].held)") + r"""
    F.chain = 0;
    freed++;
    return 1;
}
static int step(int quality, int *out_period) {
""" + part(FRAME, "    if (!flow_reap()) {", "#else") + r"""
    return 1;
}
int main(void) {
    int period = 0;
    F.chain = F.pacer.issued = F.warm_streak = busy = 1;
    F.out_period = 17;
    assert(!step(0, &period) && period == 17 && ticks == 1 && !F.pacer.issued && !F.warm_streak);
    busy = 0;
    flow_async_stopped = 1;
    assert(!step(0, &period) && status == -1 && errors == 1 && F.chain && !freed);
    retired = 1;
    assert(!step(0, &period) && !step(0, &period) && freed == 1 && ticks == 1);
    assert(step(1, &period));
}
""")

    def test_shared_layout(self):
        self.run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define LSFG_NPU_LEVELS 7
#define LSFG_NPU_IMAGES 3
typedef struct { uint32_t off, w, h, ch, bytes; char name[12]; } lsfg_npu_region;
typedef struct { uint64_t mem_size; int nmotion; lsfg_npu_region mip[7],motion[3]; } lsfg_npu_msg;
static struct { struct { uint32_t w[7],h[7],ow,oh; } x; uint64_t mip_off[7],motion_off[3]; } H;
static int lsfg_npu_motion_place(const char *name, int channels, int *img, int *ch) {
    *ch = 0; *img = name[0]-'0'; return 1;
}
""" + part(FLOW, "static int flow_layout(", "static int flow_import(") + r"""
int main(void) {
    lsfg_npu_msg l = {.mem_size = 4096, .nmotion = 3};
    H.x.ow = H.x.oh = 4;
    for (int i = 0; i < 7; i++) {
        H.x.w[i] = H.x.h[i] = 16;
        l.mip[i] = (lsfg_npu_region){256*i,16,16,1,1};
    }
    for (int i = 0; i < 3; i++) l.motion[i] = (lsfg_npu_region){2048+128*i,4,4,4,2,{'2'-i,0}};
    assert(flow_layout(&l) && H.motion_off[0] == 2304);
    l.motion[0].name[0] = '1'; assert(!flow_layout(&l));
    l.motion[0].name[0] = '2';
    l.motion[0].off = 4096; assert(!flow_layout(&l));
    l.motion[0].off = 2049; assert(!flow_layout(&l));
    l.motion[0].off = 256; assert(!flow_layout(&l));
    l.motion[0].off = 2048; l.motion[0].ch = 2; assert(!flow_layout(&l));
    l.motion[0].ch = 4; l.mip[0].w++; assert(!flow_layout(&l));
    l.mip[0].w--; l.mip[1].bytes = 2; assert(!flow_layout(&l));
}
""")


    def test_mlfg_refresh_request_survives_a_capped_pair(self):
        ml = (SRC / "vka_fsr4_fg.c").read_text()
        self.run_c(r"""
#include <assert.h>
#include <stdint.h>
#include <math.h>
#define VKA_ENV(k, d) (d)
static uint64_t vka_refresh_ns(void) { return 16666667; }
static struct { double interval; } G;
int main(void) {
    int pair = 1;
    double period = 1./60, value = 0, *out_period = &value;
""" + part(ml, "    double spacing = fmax(period,", "    if (!prepare(window,") + r"""
    assert(!pair);
""" + part(ml, "    *out_period = requested;", "    if (verdict == SEED)") + r"""
    assert(value == 1./120);
}
""")

if __name__ == '__main__':
    unittest.main()
