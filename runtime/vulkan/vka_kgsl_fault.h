// What the Adreno kernel driver (KGSL) says after a GPU fault, and going on after it. Pure over the ioctl it is given (runtime/tests/test_vk_kgsl_fault.py runs it on a
// made-up kernel). After most faults (a hang the chip reports itself, a bad address, a preemption that did not end) the kernel resets the GPU, marks the failed job as
// done and keeps the context: the next submission or wait of that context returns -EPROTO once, AFTER it was queued or had ended ("-EPROTO is a 'success' error": kgsl.c
// kgsl_ioctl_gpu_command, adreno.c adreno_waittimestamp). Turnip takes it for a lost device, so the game closed although the kernel had already recovered. Here the call
// succeeds. A context the kernel gave up (-EDEADLK: a job over its time limit, or more than 3 faults in 2 s) stays lost, so a fault in every frame still ends the game
#pragma once
#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
struct kgf_cmd { uint64_t flags, cmdlist; uint32_t cmdsize, numcmds; uint64_t objlist; uint32_t objsize, numobjs; uint64_t synclist; uint32_t syncsize, numsyncs, context_id, timestamp; };
struct kgf_aux { uint64_t flags, cmdlist; uint32_t cmdsize, numcmds; uint64_t synclist; uint32_t syncsize, numsyncs, context_id, timestamp; };
struct kgf_wait { uint32_t context_id, timestamp, timeout; };
struct kgf_read { uint32_t context_id, type, timestamp; };
struct kgf_page { uint64_t addr, reserved[2]; uint32_t type, pad; };
struct kgf_list { uint64_t fault; uint32_t type, count, size, pad; };
struct kgf_report { uint64_t list; uint32_t n, size, context_id, pad; };
#define KGF_CMD _IOWR(0x09, 0x4A, struct kgf_cmd)
#define KGF_AUX _IOWR(0x09, 0x57, struct kgf_aux)
#define KGF_WAIT _IOW(0x09, 0x07, struct kgf_wait)
#define KGF_READ _IOWR(0x09, 0x16, struct kgf_read)
#define KGF_REPORT _IOWR(0x09, 0x5E, struct kgf_report)
enum { KGF_CONTEXT_FAULT_INFO = 0x40000000, KGF_QUEUED = 3, KGF_PAGES = 4 };
typedef int (*kgf_fn)(int, int, ...);
typedef struct { int err, went_on; unsigned ctx; } kgf_ev;   // err: 0 no fault, EPROTO recovered, EDEADLK the context is lost

// A later loss is more useful than the first few recoveries. Bound repeated errors from a dead context.
static inline int kgf_log(unsigned n, int err, _Atomic int *lost) {
    int first_loss = err == EDEADLK && !atomic_exchange(lost, 1);
    return first_loss || n <= 16 || n % 256 == 0;
}

static inline int kgf_ioctl(kgf_fn io, int fd, unsigned req, void *arg, int go_on, kgf_ev *ev) {
    memset(ev, 0, sizeof *ev);
    int r = io(fd, (int)req, arg), e = errno;
    if (r >= 0 || !arg || (e != EPROTO && e != EDEADLK)) return r;
    uint32_t *ts = NULL;   // where the kernel would have put the submission's timestamp: it copies nothing back with an error
    if (req == (unsigned)KGF_CMD) { struct kgf_cmd *c = arg; ev->ctx = c->context_id; ts = &c->timestamp; }
    else if (req == (unsigned)KGF_AUX) { struct kgf_aux *c = arg; ev->ctx = c->context_id; ts = &c->timestamp; }
    else if (req == (unsigned)KGF_WAIT) ev->ctx = ((struct kgf_wait *)arg)->context_id;
    else { errno = e; return r; }
    ev->err = e;
    if (e == EPROTO && go_on) {
        struct kgf_read q = {ev->ctx, KGF_QUEUED, 0}; int q_ok = !ts;
        if (ts) { int k; do k = io(fd, (int)KGF_READ, &q); while (k < 0 && (errno == EINTR || errno == EAGAIN)); q_ok = k >= 0; }
        if (q_ok) { if (ts) *ts = q.timestamp; ev->went_on = 1; return 0; }
    }
    errno = e;
    return r;
}
// The bad addresses of a context the kernel gave up, made with KGF_CONTEXT_FAULT_INFO: how many of p are filled
static inline int kgf_pages(kgf_fn io, int fd, unsigned ctx, struct kgf_page p[KGF_PAGES]) {
    struct kgf_list l = {0}; struct kgf_report q = {(uint64_t)(uintptr_t)&l, 1, sizeof l, ctx, 0};
    if (io(fd, (int)KGF_REPORT, &q) < 0 || l.type != 1 || !l.count) return 0;   // (1: page faults, the only kind it lists)
    memset(p, 0, KGF_PAGES * sizeof *p);
    if (l.count > KGF_PAGES) l.count = KGF_PAGES;
    l.fault = (uint64_t)(uintptr_t)p; l.size = sizeof *p;
    return io(fd, (int)KGF_REPORT, &q) < 0 ? 0 : (int)l.count;
}
