"""Drive the real surface handoff with a simulated clock and a busy present thread."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


def piece(code, begin, end):
    start = code.index(begin)
    return code[start:code.index(end, start)]


@unittest.skipUnless(shutil.which('cc'), 'no C compiler')
class AndroidWindow(unittest.TestCase):
    def test_ownership_and_deadline(self):
        source = (VK / 'vka_present.c').read_text()
        publish = piece(source, '// ---------- The window ----------', '// ---------- Swapchain ----------')
        take = piece(source, 'static void window_take(void)', '// ---------- The present queue ----------')
        # A callback can arrive while the present thread is in swap_destroy, before
        # the creator of that thread has even returned from pthread_create.
        take = take[:take.index('    swap_destroy(')] + '''
    if (detach_now) { detach_now = 0; delayed = 1; nxhost_set_window(NULL); }
    if (owned) ANativeWindow_release(owned);
    owned = w;
''' + take[take.index('    pthread_mutex_lock(&g_pmu);'):]
        program = r'''
#include <assert.h>
#include <time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
typedef struct { int refs; } ANativeWindow;
static ANativeWindow *owned;
static int detach_now, waiting, realtime, logged, queued, unexpected;
static uint64_t elapsed;
static int delayed;
static int enter(pthread_mutex_t *mu) {
    if (delayed) { delayed = 0; elapsed += 400000000; }
    return pthread_mutex_lock(mu);
}
#define pthread_mutex_lock enter
static void ANativeWindow_acquire(ANativeWindow *w) { ++w->refs; }
static void ANativeWindow_release(ANativeWindow *w) { assert(w->refs); --w->refs; }
static uint64_t plat_clock_ns(clockid_t clock) { assert(clock == CLOCK_MONOTONIC); return elapsed; }
static int waited(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *ts) {
    uint64_t remain = ts->tv_sec * 1000000000ull + ts->tv_nsec;
    if (remain + elapsed != 2000000000ull) ++unexpected;
    if (++waiting == 1) { elapsed += 700000000; return 0; }
    elapsed += remain;
    return 1;
}
#define plat_cond_timedwait_rel waited
#define pthread_cond_timedwait(cv, mu, ts) (++realtime)
#define LOG_ON(group) 0
#define VLOGQ(group, ...) ((void)0)
#define VRED(...) (++logged)
static void plat_after_ns(uint64_t n, void (*fn)(void *), void *p) { ++queued; fn(p); }
static void *selftest_main(void *p) { return p; }
''' + publish + take + r'''
static void take(void) {
    pthread_mutex_lock(&g_pmu);
    window_take();
    pthread_mutex_unlock(&g_pmu);
}
int main(void) {
    ANativeWindow a = {0}, b = {0};
    g_thread_up = 1;
    nxhost_set_window(&a);
    nxhost_set_window(&b);
    assert(!a.refs && b.refs == 1);
    nxhost_set_window(NULL);
    assert(!b.refs);
    int pending_wait = realtime + waiting;
    elapsed = waiting = realtime = queued = logged = 0;
    g_thread_up = 0;
    nxhost_set_window(&a);
    detach_now = 1;
    take();
    assert(owned == &a && a.refs == 1);
    take();
    assert(!owned && !a.refs);
    if (pending_wait || realtime || waiting != 2 || elapsed != 2000000000ull || unexpected || logged != 1 || queued != 1) {
        fprintf(stderr, "pending waited %d, realtime %d, owned waits %d, elapsed %llu, logged %d offloaded %d\n",
                pending_wait, realtime, waiting, (unsigned long long)elapsed, logged, queued);
        return 1;
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'window'
            subprocess.run(['cc', '-std=c11', '-pthread', '-I', str(VK), '-x', 'c', '-', '-o', str(exe)],
                           input=program, text=True, check=True)
            subprocess.run([exe], check=True, timeout=5)

    def test_fence_diagnostic_does_not_hold_window_mutex(self):
        source = (VK / 'vka_present.c').read_text()
        queue = piece(source, 'typedef struct { tex_t t;', 'static void pres_note(')
        fill = piece(source, 'static void present_fill(uint64_t tk, vka_img *window, const tex_t *t, double period_s, const int crop[4]) {',
                     'uint64_t vka_present_inline')
        program = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
enum { PQ = 8, PRING = 4 };
typedef struct { int held; } vka_img;
typedef struct { struct { int width, height; } d; } tex_t;
static struct { uint64_t n, ns; } g_filled[PRING];
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pcv = PTHREAD_COND_INITIALIZER;
static int g_thread_up = 1, checked, logged;
static _Atomic long vka_scene_px;
#define dm_auto_frame(...) ((void)0)
#define dm_touch_frame(...) ((void)0)
#define now_ns() 12
#define VKA_MLFG 0
#define vka_tex_drop(...) ((void)0)
#define vka_tick_queued() 11
#define vka_fence_queued() 10
#define vka_worker_on() 0
static void available(void) {
    assert(!pthread_mutex_trylock(&g_pmu));
    pthread_mutex_unlock(&g_pmu);
}
static uint64_t vka_fence_last(void) { available(); checked++; return 12; }
#define VLOG(...) do { available(); ++logged; } while (0)
''' + queue + fill + r'''
int main(void) {
    vka_img im = {0}; tex_t t = {0};
    present_fill(1, &im, &t, 0, NULL);
    assert(checked && logged && g_pq_fill == 1 && g_pq[0].fence == 11);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'fill'
            subprocess.run(['cc', '-std=c11', '-pthread', '-x', 'c', '-', '-o', str(exe)], input=program, text=True, check=True)
            subprocess.run([exe], check=True, timeout=5)
