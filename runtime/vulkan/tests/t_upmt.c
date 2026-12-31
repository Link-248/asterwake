// vka_upmt.h: a helper that loses its core while it holds a part holds the caller up once, not for every upload after it.
//   make t_upmt && ./t_upmt
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#ifndef RUSAGE_THREAD
#define RUSAGE_THREAD RUSAGE_SELF
#endif
#ifdef __APPLE__
#define pthread_setname_np(t, s) ((void)(t), pthread_setname_np(s))
#endif
typedef int nvn_texdesc;
static int g_late_us = 2000;
#define VKA_ENV(key, def) (!strcmp(key, "DM_VK_UPLOAD_MT_LATE_US") ? g_late_us : (def))
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int touch_active(void) { return 0; }
static void vka_fp_host(const char *s) { (void)s; }
static _Atomic uint64_t g_ra_helper_maj, g_ra_helper_min;
static pthread_t g_caller; static _Atomic int g_stall, g_ran, g_helped;
static int nvn_deswizzle_rows(const nvn_texdesc *d, uint32_t lv, uint32_t ly, const uint8_t *src, uint8_t *dst, size_t pitch, uint32_t y0, uint32_t y1) {
    (void)d; (void)lv; (void)ly; (void)src; (void)dst; (void)pitch; (void)y0; (void)y1;
    int helper = !pthread_equal(pthread_self(), g_caller);
    atomic_fetch_add(&g_ran, 1);
    if (helper) { atomic_store(&g_helped, 1); if (atomic_exchange(&g_stall, 0)) usleep(30000); }
    else for (int i = 0; i < 1000 && !atomic_load(&g_helped); i++) usleep(1000);   // (the caller leaves a helper the time to take a part)
    return 0;
}
// (whole uploads beside the caller: t_upjob.c)
#include <stdlib.h>
#define VRED_ONCE(...) (void)0
static void nvn_dirty_protect(const void *a, size_t n) { (void)a; (void)n; }
static uint64_t dm_guest_unmapped(uintptr_t a, size_t n) { (void)a; (void)n; return 0; }
static size_t dm_guest_read_mapped(void *d, uintptr_t a, size_t n) { (void)d; (void)a; return n; }
static int edge_take(const uint8_t *m, size_t n, const void *sp, uint64_t st, int ch, uint64_t h[2]) { (void)m; (void)n; (void)sp; (void)st; (void)ch; (void)h; return 0; }
#include "vulkan/vka_upmt.h"
static int run(uint64_t bytes, int stall) {
    up_part p[8] = {0}; _Atomic int bad = 0; int fail = 0;
    for (int i = 0; i < 8; i++) p[i].bad = &bad;
    atomic_store(&g_ran, 0); atomic_store(&g_helped, 0); atomic_store(&g_stall, stall);
    int r = up_parallel(p, 8, bytes, &fail);
    assert(!fail && atomic_load(&g_ran) == (r ? 8 : 0));   // every part once, or none
    return r;
}
int main(void) {
    (void)up_job_ready; (void)up_job_queue; (void)up_batch_wait; (void)up_job_drop; (void)up_rows_add; (void)up_rows_end;
    char b[300]; g_caller = pthread_self();
    g_late_us = 0;
    assert(run(1 << 20, 1) && run(1 << 20, 0));   // off: a late helper changes nothing
    g_late_us = 2000; vka_tex_mt_frame(b, sizeof b);
    assert(run(1 << 20, 1));                       // the late one itself
    assert(!run(1 << 20, 0) && !run(1 << 20, 0));  // small uploads now stay on the caller
    assert(run(16 << 20, 0));                      // a large one is still spread
    vka_tex_mt_frame(b, sizeof b); puts(b);
    assert(strstr(b, "(helper, 0.") && strstr(b, "kept on one thread 2"));
    vka_tex_mt_frame(b, sizeof b); assert(strstr(b, "longest wait 0.0") && strstr(b, "one thread 0"));   // read once
    usleep(UPMT_BACKOFF_NS / 1000 + 300000);
    assert(run(1 << 20, 0));                       // and it ends
    puts("PASS"); return 0;
}
