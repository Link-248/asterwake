// vka_upmt.h "Whole uploads beside the calling thread", with the real write tracker (nvn_dirty.c): a new texture's storage is protected and read by a helper while the caller
// goes on. Whatever the game writes meanwhile, afterwards either the staging holds what the storage holds, or the storage counts as written since the upload's stamp.
//   make GAME=<id> t_upjob && ./t_upjob
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include "gpu/nvn_dirty.h"
#include "base/dm.h"
module_t *g_mod;
int g_nmod;
module_t *module_of(const void *p) { (void)p; return NULL; }
void crash_install(void);
#ifndef RUSAGE_THREAD
#define RUSAGE_THREAD RUSAGE_SELF
#endif
#ifdef __APPLE__
#define pthread_setname_np(t, s) ((void)(t), pthread_setname_np(s))
#endif
typedef struct { size_t row; } nvn_texdesc;
#define VKA_ENV(key, def) (def)
#define VRED_ONCE(...) (printf(__VA_ARGS__), puts(""))
#define now_ns test_now_ns
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int touch_active(void) { return 0; }
static void vka_fp_host(const char *s) { (void)s; }
static _Atomic uint64_t g_ra_helper_maj, g_ra_helper_min;
static pthread_t g_caller; static _Atomic uint32_t g_by_helper, g_by_caller; static _Atomic int g_slow_us, g_unmapped, g_write_after;
static uint64_t test_unmapped(uintptr_t a, size_t n) { (void)a; (void)n; return (uint64_t)atomic_load(&g_unmapped); }
static size_t test_read_mapped(void *d, uintptr_t a, size_t n) { (void)a; memset(d, 0, n); return n; }
#define dm_guest_unmapped test_unmapped
#define dm_guest_read_mapped test_read_mapped
static int nvn_deswizzle_rows(const nvn_texdesc *d, uint32_t lv, uint32_t ly, const uint8_t *src, uint8_t *dst, size_t pitch, uint32_t y0, uint32_t y1) {
    (void)lv; (void)ly;
    atomic_fetch_add(pthread_equal(pthread_self(), g_caller) ? &g_by_caller : &g_by_helper, 1);
    int us = atomic_load(&g_slow_us); if (us) usleep((useconds_t)us);
    for (uint32_t y = y0; y < y1; y++) memcpy(dst + (size_t)y * pitch, src + (size_t)y * d->row, d->row);
    if (atomic_load(&g_write_after)) ((volatile uint8_t *)src)[(size_t)y0 * d->row]++;   // the game writes what was just read
    return 0;
}
static int edge_take(const uint8_t *mem, size_t len, const void *span, uint64_t stamp, int chain, uint64_t h[2]) {   // (the renderer's hashes pages; here a sum, with the same rule)
    (void)chain; uint64_t s = 0; for (size_t i = 0; i < len; i++) s += mem[i];
    h[0] = s; h[1] = 0;
    return !nvn_dirty_since_span(span, mem, len, stamp);
}
#include "vulkan/vka_upmt.h"

enum { NT = 24, ROWS = 8 };
static uint8_t *g_pool, *g_stage; static size_t g_tex, g_pg; static _Atomic int g_stop; static _Atomic uint64_t g_writes;
static up_job *queue(int k, int edges) {   // as upload_beside and upload_mt: stamp, parts, queue
    up_job *j = calloc(1, sizeof *j); assert(j);
    j->d.row = g_tex / ROWS; j->mem = g_pool + (size_t)k * g_tex; j->len = g_tex; j->span = nvn_dirty_span(j->mem, g_tex); j->edges = edges;
    assert(j->span);
    j->stamp = nvn_dirty_now();
    j->p = calloc(2, sizeof *j->p); j->n = 2;
    for (int i = 0; i < 2; i++) j->p[i] = (up_part){&j->d, j->mem, g_stage + (size_t)k * g_tex, g_tex / ROWS, 0, 0, (uint32_t)i * ROWS / 2, (uint32_t)(i + 1) * ROWS / 2, NULL};
    up_job_queue(j);
    return j;
}
static void *writer(void *a) {   // the game: writes anywhere in the pool, at any moment
    unsigned s = (unsigned)(uintptr_t)a;
    while (!atomic_load(&g_stop)) { s = s * 1103515245u + 12345u; __atomic_store_n(&g_pool[(s >> 4) % (NT * g_tex)], (uint8_t)(s >> 20), __ATOMIC_RELAXED); atomic_fetch_add(&g_writes, 1); usleep(30); }
    return NULL;
}
int main(int argc, char **argv) {   // any argument: without the racing writers (for the thread sanitizer, which reports the game's own races)
    (void)argv; crash_install();
    g_caller = pthread_self(); g_pg = (size_t)getpagesize(); g_tex = 2 * g_pg;
    g_pool = mmap(NULL, NT * g_tex, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); g_stage = malloc(NT * g_tex); assert(g_pool != MAP_FAILED && g_stage);
    nvn_dirty_add_range(g_pool, NT * g_tex);
    assert(up_job_ready());
    // Quiet: every job's staging and edge hash are the storage's, the pages are followed afterwards
    memset(g_pool, 7, NT * g_tex); up_job *j[NT];
    for (int k = 0; k < NT; k++) j[k] = queue(k, 1);
    up_batch_wait();
    for (int k = 0; k < NT; k++) { assert(j[k]->done && j[k]->edged && j[k]->edge_h[0] == 7 * g_tex && !memcmp(g_stage + (size_t)k * g_tex, j[k]->mem, g_tex) && !nvn_dirty_since_span(j[k]->span, j[k]->mem, g_tex, j[k]->stamp)); }
    g_pool[3 * g_tex + 5] = 9; assert(nvn_dirty_since_span(j[3]->span, j[3]->mem, g_tex, j[3]->stamp));
    for (int k = 0; k < NT; k++) up_job_drop(j[k]);
    // One job's end can be waited for while others go on, and an image may go before its job ran (its reference dropped first)
    atomic_store(&g_slow_us, 2000);
    for (int k = 0; k < NT; k++) j[k] = queue(k, 0);
    for (int k = 1; k < NT; k++) up_job_drop(j[k]);
    up_jobs_wait(j[0], 1); assert(j[0]->done); up_job_drop(j[0]);
    up_batch_wait(); assert(!UJ.open && !UJ.head && atomic_load(&g_by_helper) && atomic_load(&g_by_caller));   // the caller helps instead of standing still
    atomic_store(&g_slow_us, 0);
    char b[400]; vka_tex_mt_frame(b, sizeof b); puts(b); assert(strstr(b, "beside the recording 48 ("));
    // Protected before it is read: a write right after the read is seen
    memset(g_pool, 3, NT * g_tex);   // (every page writable again)
    atomic_store(&g_write_after, 1);
    for (int k = 0; k < NT; k++) j[k] = queue(k, 1);
    up_batch_wait(); atomic_store(&g_write_after, 0);
    for (int k = 0; k < NT; k++) { assert(nvn_dirty_since_span(j[k]->span, j[k]->mem, g_tex, j[k]->stamp) && !j[k]->edged); up_job_drop(j[k]); }
    // A pool's end: the game's thread waits for the jobs and leaves them to the helpers
    atomic_store(&g_slow_us, 500); atomic_store(&g_by_caller, 0);
    for (int k = 0; k < NT; k++) j[k] = queue(k, 0);
    up_jobs_wait(NULL, 0); assert(!UJ.open && !atomic_load(&g_by_caller));
    nvn_dirty_remove_range(g_pool); assert(!mprotect(g_pool, NT * g_tex, PROT_NONE)); usleep(2000); assert(!mprotect(g_pool, NT * g_tex, PROT_READ | PROT_WRITE));
    nvn_dirty_add_range(g_pool, NT * g_tex); atomic_store(&g_slow_us, 0);
    for (int k = 0; k < NT; k++) up_job_drop(j[k]);
    // Storage the guest unmapped before the helper came to it: zeros
    atomic_store(&g_unmapped, 1); memset(g_pool, 5, g_tex); j[0] = queue(0, 1); up_batch_wait(); assert(!g_stage[0] && !g_stage[g_tex - 1]); up_job_drop(j[0]); atomic_store(&g_unmapped, 0);
    // A changed texture's rows (up_rows_add), its storage protected by the caller: in jobs of UPRUN_JOB for the helpers, or copied here when they are few
    {
        enum { ROW = 4096 }; size_t len = 5 * UPRUN_JOB + 3 * ROW; uint32_t n = (uint32_t)(len / ROW);
        uint8_t *src = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), *dst = calloc(1, len); assert(src != MAP_FAILED && dst);
        nvn_dirty_add_range(src, len);
        for (size_t i = 0; i < len; i++) src[i] = (uint8_t)(i * 31 >> 3);
        const void *span = nvn_dirty_span(src, len); uint64_t stamp = nvn_dirty_now(); nvn_dirty_protect(src, len);
        nvn_texdesc d = {ROW}; vka_tex_mt_frame(b, sizeof b); atomic_store(&g_slow_us, 200); atomic_store(&g_by_helper, 0);
        for (uint32_t y = 0; y < n; y += 7) assert(up_rows_add(&d, src, len, 0, 0, dst, ROW, y, y + 7 < n ? y + 7 : n));   // many short runs
        up_rows_end(UPRUN_JOB); d.row = 0;   // (the jobs have a copy of the layout)
        assert(!g_uprun.j && !g_uprun.sent && g_uj_frame.n == 5);
        up_batch_wait(); assert(!memcmp(dst, src, len) && atomic_load(&g_by_helper) && !nvn_dirty_since_span(span, src, len, stamp));
        d.row = ROW; memset(dst, 0, len); assert(up_rows_add(&d, src, len, 0, 0, dst, ROW, 0, n)); up_rows_end(0);   // one long run
        up_batch_wait(); assert(!memcmp(dst, src, len) && g_uj_frame.n == 11);
        memset(dst, 0, len); atomic_store(&g_by_helper, 0); assert(up_rows_add(&d, src, len, 0, 0, dst, ROW, 8, 16)); up_rows_end(256 << 10);
        assert(!UJ.open && !g_uprun.j && !atomic_load(&g_by_helper) && !memcmp(dst + 8 * ROW, src + 8 * ROW, 8 * ROW) && !dst[16 * ROW + 9]);
        src[len / 2]++; assert(nvn_dirty_since_span(span, src, len, stamp));
        atomic_store(&g_slow_us, 0); nvn_dirty_remove_range(src); munmap(src, len); free(dst);
    }
    if (argc > 1) { puts("PASS (no racing writers)"); return 0; }
    // A game writing all the while: what a job missed is seen as written
    pthread_t w[2]; for (uintptr_t i = 0; i < 2; i++) pthread_create(&w[i], NULL, writer, (void *)(i * 77 + 1));
    uint32_t same = 0, seen = 0;
    for (int r = 0; r < 1500; r++) {
        for (int k = 0; k < NT; k++) j[k] = queue(k, r & 1);
        up_batch_wait();
        for (int k = 0; k < NT; k++) {
            int eq = !memcmp(g_stage + (size_t)k * g_tex, j[k]->mem, g_tex), d = nvn_dirty_since_span(j[k]->span, j[k]->mem, g_tex, j[k]->stamp);   // (compare first: a write after it is seen by the check)
            if (!eq && !d) { printf("FAIL: round %d texture %d differs from its storage and counts as clean\n", r, k); return 1; }
            same += eq && !d; seen += d;
            up_job_drop(j[k]);
        }
    }
    atomic_store(&g_stop, 1); for (int i = 0; i < 2; i++) pthread_join(w[i], NULL);
    printf("%u uploads followed and equal, %u seen as written, %llu writes\n", same, seen, (unsigned long long)atomic_load(&g_writes));
    assert(same && seen);
    puts("PASS"); return 0;
}
