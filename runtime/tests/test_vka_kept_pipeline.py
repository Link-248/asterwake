"""Run the pass and same-key pipeline decisions with one mocked cache entry."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


def source(queued=False):
    draw = whole(VK / 'vka_draw.c')
    pso = whole(VK / 'vka_pso.c')
    state = take('runtime/vulkan/vka_pso.c', 'gval gkey_full g_as_needed')
    redraw = draw.index('static void pass_redrawn(')
    classify = draw[redraw:draw.index('\n}\n', redraw) + 3]
    start = pso.rindex('gval *gfx_obtain(')
    hit = pso[start:pso.index('    g = calloc(', start)] + '    abort();\n}\n'
    use = take('runtime/vulkan/vka_pso.c', 'vka_pso_wait gval_use vka_gfx_pipeline')
    if queued:
        return TYPES + state + queue_worker(pso) + classify + hit + use + QUEUE
    return TYPES + state + MOCK + classify + hit + use + RUN


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class KeptPipeline(unittest.TestCase):
    def test_same_pipeline_across_targets(self):
        self.run_modes(('normal', 'static', 'blend', 'opaque', 'ready', 'publish', 'refused',
                        'worker-failure', 'worker-hit', 'feedback', 'synchronous'))

    def test_queue_order(self):
        self.run_modes(('tail', 'middle', 'head', 'aged', 'blend', 'fifo', 'prewarm', 'redraw', 'inflight'), queued=True)

    def run_modes(self, modes, queued=False):
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / 'hit.c'
            f.write_text(source(queued))
            subprocess.run(['cc', '-std=gnu11', '-pthread', '-O2', '-Wall', '-Werror', *INCLUDES, '-I', VK, str(f), '-o', 'hit'],
                           cwd=tmp, check=True)
            for mode in modes:
                with self.subTest(mode=mode):
                    subprocess.run(['./hit', mode], cwd=tmp, check=True)


TYPES = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#define VKA_NSTAGE 8
#define VK_NULL_HANDLE 0
typedef uintptr_t VkPipeline, VkPipelineLayout;
typedef struct { int slot; } vka_shader;
#include "vulkan/vka_gkey.h"
typedef struct { VkPipelineLayout layout; } vka_layout;
typedef struct { uint64_t wr_prev; } vka_img;
static vka_img *vka_pso_kept_im; static int vka_pso_defer;
"""

MOCK = r"""
static _Atomic uint64_t g_as_skips, g_as_kept, g_hy_draws;
static _Atomic int g_lb_n;
static int workers, late, waits, lookups, publish, vka_pso_redrawn, g_gfx;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static gval entry;
uint64_t vka_frame(void) { return 9; }
static int as_threads(void) { return workers; }
static int lb_threads(void) { return g_lb_n; }
static int vka_tf_shader(vka_shader *vs) { return vs && vs->slot; }
static int late_draw(vka_shader *const *sh, const vka_gkey *k) { return late; }
static uint64_t fnv(const void *p, size_t n, uint64_t h) { return h; }
static gval *km_get(int *map, const gkey_full *key, uint64_t h) { lookups++; return &entry; }
static void pw_used(gval *g) {}
static uint64_t now_ns(void) { return 400; }
static void kept_time(uint64_t t0) {}
static void busy_wait(gval *g) { waits++; g->p = 81; g->busy = 0; }
// Finish the worker's publication immediately after the reader sees an empty handle.
#define __atomic_load_n(addr, order) ({ \
    __auto_type result = __atomic_load_n((addr), (order)); \
    if (publish && (const void *)(addr) == &entry.p) { \
        publish = 0; \
        __atomic_store_n(&entry.p, 81, __ATOMIC_RELEASE); \
        __atomic_store_n(&entry.busy, 0, __ATOMIC_RELEASE); \
    } \
    result; \
})
"""

RUN = r"""
int main(int argc, char **argv) {
    assert(argc == 2);
    const char *mode = argv[1];
    vka_shader vs = {0}, *sh[VKA_NSTAGE] = {&vs};
    vka_layout layout = {1};
    vka_gkey key = {.vin_static = !strcmp(mode, "static")};
    vka_img recent = {7}, kept = {6}, *targets[] = {&recent, &kept};
    g_lb_n = late = !strcmp(mode, "blend") || !strcmp(mode, "opaque");
    workers = !late;
    pass_redrawn(targets, 1);
    assert(vka_pso_redrawn && !vka_pso_kept_im);
    if (!strcmp(mode, "ready")) {
        entry.p = 10;
        assert(vka_gfx_pipeline(sh, &layout, &key) == 10);
        pass_redrawn(targets, 2);
        entry.p = 81;
        assert(vka_gfx_pipeline(sh, &layout, &key) == 81);
        assert(lookups == 1 && !waits && !g_as_skips && !vka_pso_wait);
        return 0;
    }
    if (!strcmp(mode, "refused")) {
        assert(!vka_gfx_pipeline(sh, &layout, &key) && !vka_pso_wait && !g_as_skips);
        return 0;
    }
    entry.busy = 1;
    if (!strcmp(mode, "feedback") || !strcmp(mode, "synchronous")) {
        if (!strcmp(mode, "feedback")) vs.slot = 1;
        else workers = 0;
        assert(vka_gfx_pipeline(sh, &layout, &key) == 81);
        assert(waits == 1 && !vka_pso_wait && !g_as_skips);
        return 0;
    }
    if (!strcmp(mode, "publish")) {
        publish = 1;
        assert(vka_gfx_pipeline(sh, &layout, &key) == 81);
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
    assert(vka_gfx_pipeline(sh, &layout, &key) == 81);
    assert(waits == 1 && lookups == 2 && !vka_pso_wait && g_as_skips == 2);
    assert(vka_gfx_pipeline(sh, &layout, &key) == 81 && waits == 1 && lookups == 2);
}
"""


def queue_worker(pso):
    start = pso.index('static void *as_main(')
    job = take('runtime/vulkan/vka_pso.c', 'as_job g_as_head g_as_mu g_as_cv')
    taking = pso[pso.index('        pthread_mutex_lock(&g_as_mu);', start):pso.index('        const vka_shader *pre = j->cs', start)]
    account = pso[pso.index('        if (!needed) {', pso.index('        gate_leave(tok);', start)):]
    return MOCK.split('static void busy_wait(')[0].replace('lookups, publish,', 'lookups,') + job + r"""
#include "vulkan/vka_psogate.h"
static int g_as_order = 1;
static uint64_t g_as_fair_ns = 500, g_as_needed_n, g_as_old_n, g_as_cheap_n, g_as_lat_cheap_ns, g_as_lat_old_ns;
static int64_t g_as_credit;
static as_job jobs[17];
static gval others[17];
static int taken, pos = -1, first = -1;
static void take_one(void) {
""" + taking + r"""
        uint64_t t0 = 400, t1 = 460, lat = t1 - j->t0;
""" + account[:account.index('        pthread_mutex_unlock(&g_as_mu);')] + r"""
        if (!taken) first = j - jobs;
        if (j->g == &entry) pos = taken;
        taken++;
}
static void busy_wait(gval *g) {
    waits++;
    while (g_as_head && pos < 0) take_one();
    g->p = 81;
    g->busy = 0;
}
"""


QUEUE = r"""
int main(int argc, char **argv) {
    assert(argc == 2);
    const char *mode = argv[1];
    int slot = !strcmp(mode, "middle") ? 8 : !strcmp(mode, "head") ? 0 : 16;
    int running = !strcmp(mode, "inflight"), fifo = !strcmp(mode, "fifo"), pw = !strcmp(mode, "prewarm");
    int redraw = !strcmp(mode, "redraw"), blend = !strcmp(mode, "blend"), aged = !strcmp(mode, "aged");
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
    workers = !blend;
    late = g_lb_n = blend;
    vka_shader vs = {0}, *sh[VKA_NSTAGE] = {&vs};
    vka_layout layout = {1};
    vka_gkey key = {0};
    vka_img recent = {8}, kept = {1}, *targets[] = {&recent, &kept};
    entry.busy = 1;
    entry.pw = pw;
    pass_redrawn(targets, 1);
    assert(!vka_gfx_pipeline(sh, &layout, &key) && vka_pso_wait && !waits);
    if (!redraw) {
        pass_redrawn(targets, 2);
        assert(vka_gfx_pipeline(sh, &layout, &key) == 81 && !vka_pso_wait && waits == 1);
    }
    assert(!g_as_needed);
    if (pos == 0) assert(!g_as_credit);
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
"""
