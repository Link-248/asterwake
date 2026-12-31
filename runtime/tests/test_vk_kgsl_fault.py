"""Going on after a GPU fault the Adreno kernel driver recovered from (runtime/vulkan/vka_kgsl_fault.h, DM_VK_KGSL_RECOVER), on a made-up kernel that answers as
Qualcomm's source does: -EPROTO once, after the submission was queued and with nothing copied back; -EDEADLK for a context it gave up."""
from pathlib import Path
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


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class KgslFault(unittest.TestCase):
    def test_goes_on_after_a_recovered_fault_only(self):
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d, 't.c'), Path(d, 't')
            src.write_text(TOOL)
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', *INCLUDES, '-I', VKA, src, '-o', exe], check=True)
            self.assertEqual(subprocess.run([exe], capture_output=True, text=True).stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
