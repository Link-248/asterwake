"""Going on after a GPU fault the Adreno kernel driver recovered from (runtime/vulkan/vka_kgsl_fault.h, DM_VK_KGSL_RECOVER), on a made-up kernel that answers as
Qualcomm's source does: -EPROTO once, after the submission was queued and with nothing copied back; -EDEADLK for a context it gave up."""
from pathlib import Path
from tools.parts import take
import shutil
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VKA = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
TOOL = r'''#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include "vulkan/vka_kgsl_fault.h"
static uint32_t queued = 40; static int fault, dead, no_read;   // the kernel's side
static int fail(int e) { errno = e; return -1; }
static int kernel(int fd, int req, ...) {
    va_list ap; va_start(ap, req); void *a = va_arg(ap, void *); va_end(ap); unsigned r = (unsigned)req; (void)fd;
    if (r == (unsigned)KGF_CMD || r == (unsigned)KGF_AUX) {
        if (dead) return fail(EDEADLK);
        queued++;
        if (fault) { fault = 0; return fail(EPROTO); }
        if (r == (unsigned)KGF_CMD) ((struct kgf_cmd *)a)->timestamp = queued; else ((struct kgf_aux *)a)->timestamp = queued;
        return 0;
    }
    if (r == (unsigned)KGF_WAIT) { if (dead) return fail(EDEADLK); if (fault) { fault = 0; return fail(EPROTO); } return 0; }
    if (r == (unsigned)KGF_READ) { struct kgf_read *q = a; if (no_read) return fail(EINVAL); assert(q->type == KGF_QUEUED && q->context_id == 7); q->timestamp = queued; return 0; }
    if (r == (unsigned)KGF_REPORT) {
        struct kgf_report *q = a; struct kgf_list *l = (void *)(uintptr_t)q->list; assert(dead && q->context_id == 7 && q->n == 1);
        if (!l->fault) { l->type = 1; l->count = 9; return 0; }
        assert(l->count <= KGF_PAGES); struct kgf_page *p = (void *)(uintptr_t)l->fault;
        for (uint32_t i = 0; i < l->count; i++) p[i] = (struct kgf_page){.addr = 0x1000 + i, .type = 2};
        return 0;
    }
    return fail(EPROTO);   // another call's EPROTO is its own matter
}
int main(void) {
    // A long sequence of recovered resets must never hide the first lost context.
    _Atomic int lost = 0;
    for (unsigned i = 1; i <= 17; i++) assert(kgf_log(i, EPROTO, &lost) == (i <= 16));
    assert(kgf_log(18, EDEADLK, &lost));
    assert(!kgf_log(19, EDEADLK, &lost));
    assert(kgf_log(256, EDEADLK, &lost));
    lost = 0;
    assert(kgf_log(1, EDEADLK, &lost) && !kgf_log(17, EDEADLK, &lost));
    kgf_ev ev; struct kgf_cmd c = {.context_id = 7}; struct kgf_aux x = {.context_id = 7}; struct kgf_wait w = {7, 41, 0};
    assert(!kgf_ioctl(kernel, 3, KGF_CMD, &c, 1, &ev) && c.timestamp == 41 && !ev.err);
    fault = 1; assert(!kgf_ioctl(kernel, 3, KGF_CMD, &c, 1, &ev) && c.timestamp == 42 && ev.err == EPROTO && ev.went_on && ev.ctx == 7 && queued == 42);   // queued once, its own timestamp
    fault = 1; assert(!kgf_ioctl(kernel, 3, KGF_AUX, &x, 1, &ev) && x.timestamp == 43 && ev.went_on);
    fault = 1; assert(!kgf_ioctl(kernel, 3, KGF_WAIT, &w, 1, &ev) && ev.went_on && w.timestamp == 41);
    assert(!kgf_ioctl(kernel, 3, KGF_CMD, &c, 1, &ev) && c.timestamp == 44 && !ev.err);
    fault = 1; assert(kgf_ioctl(kernel, 3, KGF_CMD, &c, 0, &ev) < 0 && errno == EPROTO && ev.err == EPROTO && !ev.went_on);   // switched off
    fault = no_read = 1; assert(kgf_ioctl(kernel, 3, KGF_CMD, &c, 1, &ev) < 0 && errno == EPROTO && !ev.went_on);   // no timestamp: the driver is told
    assert(kgf_ioctl(kernel, 3, 0x1234, &c, 1, &ev) < 0 && errno == EPROTO && !ev.err);
    dead = 1; assert(kgf_ioctl(kernel, 3, KGF_CMD, &c, 1, &ev) < 0 && errno == EDEADLK && ev.err == EDEADLK && !ev.went_on);
    assert(kgf_ioctl(kernel, 3, KGF_WAIT, &w, 1, &ev) < 0 && errno == EDEADLK && !ev.went_on);
    struct kgf_page p[KGF_PAGES]; assert(kgf_pages(kernel, 3, 7, p) == KGF_PAGES && p[3].addr == 0x1003 && p[0].type == 2);
    assert(sizeof(struct kgf_cmd) == 64 && sizeof(struct kgf_aux) == 48 && sizeof(struct kgf_page) == 32 && sizeof(struct kgf_list) == 24 && sizeof(struct kgf_report) == 24);
    return puts("ok"), 0;
}
'''
QUERY = (VKA / 'vka_query.c').read_text()
HEADER = (VKA / 'vka.h').read_text()
CTL = (VKA / 'vka_ctl.c').read_text()
PRESENT = (VKA / 'vka_present.c').read_text()
CONDITIONS = r'''#include <assert.h>
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include "vulkan/vka_auto.h"
enum { VK_DRIVER_ID_MESA_TURNIP = 18 };
static struct { int driver_id, adreno; struct { uint32_t deviceID; } props; } V = {18, 740, {0x43050a01}};
static uint64_t done; static uint64_t vka_done(void) { return done; }
#define VRED(...) ((void)0)
static int copies;
static void rcg_flush(void) { copies++; }
static const char *setting;
static int str_get(const char *key, char *out, size_t n) {
    if (!setting || strcmp(key, "DM_VK_RC_GPU")) return 0;
    snprintf(out, n, "%s", setting);
    return 1;
}
#define sw_check(k,d) ((void)0)
_Atomic uint32_t vka_env_gen = 1;
''' + HEADER[HEADER.index('typedef struct { _Atomic uint32_t gen;'):HEADER.index('// Candidate full-size')] + CTL[
    CTL.index('double vka_env_slow('):CTL.index('void dm_gfx_ctl_env(')
] + QUERY[QUERY.index('_Atomic uint64_t g_rcg_fence;'):QUERY.index('struct g_state G;')] + QUERY[
    QUERY.index('void vka_rcg_results('):QUERY.index('void rcg_resolve(')
] + PRESENT[PRESENT.index('static double present_gate_wait_ms('):PRESENT.index('static _Atomic uint64_t g_last_game_present')] + r'''
static int enabled(void) { copies = 0; vka_rcg_results(); return copies; }
static void fault_at(uint64_t predicated, uint64_t finished) { atomic_store(&g_rcg_fence, predicated); done = finished; vka_rcg_gpu_fault(); }
int main(void) {
    fault_at(100, 99); assert(enabled());   // an Adreno 740 keeps them
    V.adreno = 850; V.props.deviceID = 0x44050001; vka_env_gen++; assert(!enabled());
    V.adreno = 830; vka_env_gen++; assert(enabled());
    fault_at(0, 99); assert(enabled());     // none was ever used
    fault_at(100, 500); assert(enabled());  // not lately
    assert(present_gate_wait_ms() == 150);
    fault_at(100, 99);                    // both call sites have cached their switches
    assert(!enabled());
    assert(present_gate_wait_ms() == 30);
    setting = "1"; vka_env_gen++; assert(enabled() && present_gate_wait_ms() == 150);
    setting = NULL; vka_env_gen++; assert(!enabled() && present_gate_wait_ms() == 30);
    return puts("ok"), 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class KgslFault(unittest.TestCase):
    def test_goes_on_after_a_recovered_fault_only(self):
        self.run_c(TOOL)

    def test_a_fault_on_an_adreno_8xx_turns_gpu_render_conditions_off(self):
        self.run_c(CONDITIONS)

    def test_page_report_uses_live_device_addresses(self):
        dev = (VKA / 'vka_dev.c').read_text()
        self.run_c(TOOL[:TOOL.index('int main(')] + r'''
#include <pthread.h>
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
typedef struct { uint64_t lo, hi, bda; } seg_t;
seg_t g_sg[] = {{0x1000, 0x2000, 0x9000}, {0x3000, 0x3002, 0x1000}, {0x4000, 0x8000, 0}};
int g_nsg = 3;
#define g_kf_ioctl kernel
#define vka_done() 0
#define vka_fence_queued() 1
#define now_ns() 1
#define vka_rcg_gpu_fault() ((void)0)
#define pthread_getname_np(...) ((void)0)
static char logline[6][256]; static int count;
#define VRED(...) snprintf(logline[count++], 256, __VA_ARGS__)
''' + take('runtime/vulkan/vka_mem.c', 'vka_mem_gpu_range') + dev[
    dev.index('static _Atomic int g_kg_lost;'):dev.index('static int kg_ioctl_sys(')
] + r'''
int main(void) {
    struct kgf_wait wait = {7};
    dead = 1;
    assert(kg_call(3, KGF_WAIT, &wait, 1) < 0 && errno == EDEADLK);
    assert(strstr(logline[2], "guest 0x3001"));
    assert(strstr(logline[3], "outside 2 live placed GPU ranges") && strstr(logline[3], "guest range"));
    pthread_rwlock_wrlock(&g_rw);
    count = 0; kg_call(3, KGF_WAIT, &wait, 1);
    assert(strstr(logline[1], "busy"));
    pthread_rwlock_unlock(&g_rw);
    count = 0; kg_call(3, KGF_WAIT, &wait, 0);
    assert(!strstr(logline[1], "guest"));
    return puts("ok"), 0;
}
''')

    def run_c(self, source):
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d, 't.c'), Path(d, 't')
            src.write_text(source)
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', *INCLUDES, '-I', VKA, src, '-o', exe], check=True)
            run = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
