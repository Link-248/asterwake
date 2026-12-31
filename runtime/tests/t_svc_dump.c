// A live thread enters a wait just after the full dump looked for its gate frame.
#include "base/dm.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdarg.h>

static void after_load(const volatile void *p);
static uint64_t regs[100], words[160];
static module_t module = {.name = "guest", .base = (uint8_t *)0x1000, .text_end = 16};
static module_t *test_module(const void *p) { return p == module.base + 4 ? &module : NULL; }

static int snapshots;
static int capture(FILE *f, const char *format, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(line, sizeof line, format, ap);
    va_end(ap);
    if (strstr(line, "guest stack: [8]guest+0x4 | x19=0x7b ")) snapshots++;
    return n;
}

#define fprintf capture
#undef atomic_load
#define atomic_load(p) ({ __auto_type value_ = atomic_load_explicit((p), memory_order_seq_cst); after_load(p); value_; })
#define module_of test_module
#define plat_threads(list, n) (-1)  // no host threads in this test
#include "guest/hle_thread.c"

static void after_load(const volatile void *p) {
    if (p == &g_all->svc_regs && !g_all->wkind) {
        atomic_store(&g_all->svc_regs, regs);
        g_all->wkind = 3;
    }
}

int main(void) {
    thr_t thread = {.handle = 1, .started = 1, .entered = 1};
    g_all = &thread;
    regs[99] = (uintptr_t)words;
    regs[19] = 123;
    words[1] = (uintptr_t)module.base + 4;
    svc_thread_dump();   // the first read saw no saved registers
    assert(thread.wkind == 3);
    svc_thread_dump();   // the wait is now stable
    assert(snapshots == 1);
    assert(svc_thread_stall_dump());
    atomic_store(&thread.svc_regs, (uint64_t *)1);   // a gate frame that is no longer readable
    svc_thread_dump();
    assert(snapshots == 1);
    puts("SVC register snapshot passed");
}
