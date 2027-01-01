"""The optimizer yields to links and Strong's reserve and retires replaced executables."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

ROOT = Path(__file__).resolve().parents[2]
SRC = whole(ROOT / 'runtime/vulkan/vka_pso.c')

STUB = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
static uint64_t t = 5000000000ull, stop; static int ms = 100;
static uint64_t now_ns(void) { return t; }
static void usleep(int us);
#define VKA_ENV(name, fallback) ms
@CODE@
static void usleep(int us) { t += us * 1000ull; if (t < stop) atomic_store(&g_opt_burst, t); }   // until stop the recording thread makes one all the time
static uint64_t waited(uint64_t last, uint64_t busy) { uint64_t t0 = t; atomic_store(&g_opt_burst, last ? t0 - last : 0); stop = t0 + busy; opt_calm(); return (t - t0) / 1000000; }
int main(void) {
    assert(waited(0, 0) == 0);                 // none made yet
    assert(waited(200000000, 0) == 0);         // the last one long ago
    assert(waited(1, 0) == 100);               // just now
    assert(waited(1, 300000000) == 390);       // a burst of 0.3 s, then calm
    assert(waited(1, 9000000000ull) == 1000);  // all the time: a second a job
    ms = 0; assert(waited(1, 300000000) == 0);
    return 0;
}
'''


MEM = r'''
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include "vulkan/vka_lowram.h"
#include "vulkan/vka_psogate.h"
#include "vulkan/vka_psoguard.h"
static _Atomic int g_prep;
static int saver, floor_mb = 2048, busy, reads, logs;
static uint64_t avail, after;
#define VKA_ENV(name, fallback) (!strcmp(name, "DM_VK_RAM_SAVER") ? saver : floor_mb)
#define VLOGQ(...) logs++
static uint64_t fraction;
void vka_ram_now(uint64_t *total, uint64_t *available) {
    reads++; *total = 8ull << 30; *available = (avail << 20) + fraction;
}
static int gate_enter(int frame, int heavy, int *cached) { assert(!frame && !busy && !cached); busy++; return heavy; }
static uint64_t gate_hold(int tok, uint64_t key) { assert(tok == 1 && key == 7); avail = after; return 0; }
static void gate_leave(int tok) { assert(tok == 1 && busy == 1); busy--; }
@CODE@
#include <stdlib.h>
typedef int VkPipeline, pstate;
typedef struct { uint64_t key; } vka_shader;
typedef struct { VkPipeline p; int linked; } gval;
typedef int vka_layout, vka_gkey;
#define VKA_NSTAGE 8
@JOB@
static int built = 42, original = 13, hung, no_mem, destroyed[16];
static void (*finish)(void *);
static opt_job *pending;
static uint64_t vka_fence_last(void) { return 17; }   // earlier work on another queue may have a higher fence
static int vka_after_copy(uint64_t fence, void (*fn)(void *), const void *arg, size_t n) {
    assert(fence == 17 && n == sizeof pending && !finish);
    if (no_mem) return 0;
    finish = fn; memcpy(&pending, arg, n); return 1;
}
static void destroy(int device, VkPipeline p, void *unused) {
    assert(device == 1 && !unused && p >= 13 && p < 16 && !destroyed[p]++);
}
static struct { int dev; } V = {1};
static struct { void (*vkDestroyPipeline)(int, VkPipeline, void *); } vk = {destroy};
#define vka_hung() hung
@RETIRE@
static int g_opt_waiting, g_nopt, compiling;
#define unf_has(k) 0
#define gate_heavy(...) 1
#define pstate_fill(...) 1
#define full_pipeline(...) built
#define VK_NULL_HANDLE 0
#define spec_begin(k) (++compiling)
#define spec_end(k) (--compiling)
#define now_ns() 1
#define pthread_mutex_lock(m) ((void)0)
#define pthread_mutex_unlock(m) ((void)0)
#define pstate_free free
static void worker(uint64_t before, uint64_t at_build, int replace) {
    vka_shader sh = {7};
    gval g = {original, 1};
    opt_job *j = calloc(1, sizeof *j);
    j->g = &g; j->sh[0] = &sh;
    avail = before; after = at_build; g_opt_waiting = 1; g_nopt = 0;
    uint64_t worked;
@WORK@
    assert(worked == 0 && !busy && !compiling && !g_opt_waiting);
    assert(g.p == (replace ? 42 : original) && g.linked == !replace && g_nopt == replace);
}
static int attempt(uint64_t before, uint64_t at_build) {
    avail = before; after = at_build;
    int tok, ok = opt_enter(7, 1, &tok);
    if (ok) gate_leave(tok);
    assert(!busy);
    return ok;
}
int main(void) {
    assert(attempt(702, 400));
    saver = 1; assert(attempt(702, 400));
    saver = 2; g_prep = 1; assert(attempt(702, 400));
    g_prep = 0; floor_mb = 0; assert(attempt(702, 400));
    assert(!reads && !logs);
    floor_mb = 2048;
    assert(!attempt(702, 2500) && reads == 1 && logs == 1);
    assert(!attempt(2500, 967) && logs == 2);   // lost the room while waiting, returned the slot
    assert(attempt(2048, 2048) && attempt(0, 0));
    worker(702, 2500, 0); worker(2500, 967, 0);
    built = 0; worker(2500, 2500, 0); built = 42;
    vka_pso_retire(); assert(!finish);       // skipped or failed, the linked pipeline stays live
    worker(2500, 2500, 1);
    original = 14; saver = 1; worker(702, 400, 1); saver = 2;
    assert(!finish && !destroyed[13] && !destroyed[14]);   // inline replay has no fence yet
    no_mem = 1; vka_pso_retire(); assert(!finish); no_mem = 0;
    vka_pso_retire(); assert(finish && !destroyed[13] && !destroyed[14]);
    vka_pso_retire();   // no double queue
    finish(&pending); finish = NULL;
    assert(destroyed[13] == 1 && destroyed[14] == 1 && g_opt_freed == 2);
    original = 15; saver = 0; worker(702, 400, 1); saver = 2;
    vka_pso_retire(); assert(finish); hung = 1; finish(&pending); assert(!destroyed[15]);
    floor_mb = 512; assert(attempt(702, 512) && !attempt(702, 511));
    fraction = 512 * 1024;   // 512 KiB must still stop work before and after the wait
    assert(!attempt(0, 702) && !attempt(702, 0));
    assert(attempt(512, 512) && !attempt(511, 512));
    return 0;
}
'''


class OptCalm(unittest.TestCase):
    def check_code(self, stub, code):
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d, 't.c'), Path(d, 't')
            c.write_text(stub.replace('@CODE@', code), encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', *INCLUDES, '-I', ROOT / 'runtime/vulkan', '-o', exe, c], check=True)
            subprocess.run([exe], check=True)

    def test_waits_for_a_burst_and_no_longer(self):
        self.check_code(STUB, take('runtime/vulkan/vka_pso.c', 'g_opt_burst opt_calm'))

    def test_memory_before_and_after_the_gate(self):
        main = SRC.index('static void *opt_main(')
        start = SRC.index('const vka_shader *pre =', main)
        end = SRC.index('\n    }\n    return NULL;', start)
        path = 'runtime/vulkan/vka_pso.c'
        retire = take(path, 'g_replaced g_opt_freed opt_defer opt_destroy vka_pso_retire')
        stub = MEM.replace('@JOB@', take(path, 'opt_job')).replace('@RETIRE@', retire)
        self.check_code(stub.replace('@WORK@', SRC[start:end]), take(path, 'mem_avail_mb opt_low_memory opt_enter'))


if __name__ == '__main__':
    unittest.main()
