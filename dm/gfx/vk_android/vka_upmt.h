// Large texture uploads deswizzled on several threads, and whole first uploads beside the recording: vka_tex.c's parts, jobs and helper threads (included there once, and by
// dm/gfx/tests/t_upmt.c and t_upjob.c)
#include <sched.h>
typedef struct { const nvn_texdesc *d; const uint8_t *src; uint8_t *dst; size_t pitch; uint32_t lv, ly, y0, y1; _Atomic int *bad; } up_part;   // bad: its piece's flag
// Refcounted batch pool for lock-free work-stealing: helpers claim chunks with a single relaxed atomic_fetch_add
// instead of acquiring UP.mu on every 64 KiB part. A late helper that wakes up after the batch completed still
// holds its reference to that batch slot, observes next >= n, and exits without touching the retired array or a newer batch.
enum { UP_BATCH_SLOTS = 16 };
typedef struct {
    up_part *p;
    uint32_t n;
    _Atomic uint32_t next, done, refs;
    _Atomic int fail;
} up_batch;
static up_batch UP_POOL[UP_BATCH_SLOTS];
static struct { pthread_mutex_t mu; pthread_cond_t cv, done_cv; up_batch *cur; uint64_t gen; int nth; } UP = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER};
static pthread_mutex_t g_up_one = PTHREAD_MUTEX_INITIALIZER;   // one parallel upload at a time (another thread's upload runs on its own thread)
static _Atomic uint64_t g_upmt_wait_ns;   // the caller's wait for the helpers' last parts (up_parallel)
// A helper that claimed a part and then lost its core holds the caller up for as long as it stays off (Mario Kart: up to 62 ms for under 2 MB, no page faults), and the caller
// cannot redo the part: the late helper could write into staging that was given out again. After a wait above DM_VK_UPLOAD_MT_LATE_US, uploads under UPMT_SMALL bytes
// (a few ms on one thread at most) stay on the calling thread for UPMT_BACKOFF_NS; larger ones, a load's, are still spread
#define UPMT_BACKOFF_NS 250000000ull
#define UPMT_SMALL (4u << 20)
static _Atomic uint64_t g_upmt_off_until, g_upmt_backed;   // now_ns until which small uploads stay here; uploads kept here
static struct { uint64_t wait, part, cpu; int helper; } g_upmt_worst;   // this frame's longest wait and longest part with its CPU time (under UP.mu)
static uint64_t up_cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void up_run(int helper, up_batch *b) {   // lock-free work-stealing until no part is left in batch b
    struct rusage a;
    int timed = 0;
    const uint32_t n = b->n;
    for (;;) {
        uint32_t idx = atomic_fetch_add_explicit(&b->next, 1, memory_order_relaxed);
        if (idx >= n) break;
        up_part *q = &b->p[idx];
        // A claimed part keeps the caller in up_parallel and g_touch fixed until done. Count a helper
        // only if it takes work, once per run of parts. Replay already counts its own faults.
        if (helper && !timed && touch_active()) timed = !getrusage(RUSAGE_THREAD, &a);
        uint64_t t0 = now_ns(), c0 = up_cpu_ns();
        if (nvn_deswizzle_rows(q->d, q->lv, q->ly, q->src, q->dst, q->pitch, q->y0, q->y1)) {
            atomic_store_explicit(&b->fail, 1, memory_order_relaxed);
            if (q->bad) atomic_store_explicit(q->bad, 1, memory_order_relaxed);
        }
        uint64_t c1 = up_cpu_ns(), t1 = now_ns();
        if (t1 - t0 > 1000000) {   // (before the count: the caller may retire the batch right after it)
            pthread_mutex_lock(&UP.mu);
            if (t1 - t0 > g_upmt_worst.part) { g_upmt_worst.part = t1 - t0; g_upmt_worst.cpu = c1 - c0; g_upmt_worst.helper = helper; }
            pthread_mutex_unlock(&UP.mu);
        }
        if (atomic_fetch_add_explicit(&b->done, 1, memory_order_acq_rel) + 1 == n) {
            pthread_mutex_lock(&UP.mu);
            pthread_cond_broadcast(&UP.done_cv);
            pthread_mutex_unlock(&UP.mu);
        }
    }
    struct rusage b_ru;
    if (timed && !getrusage(RUSAGE_THREAD, &b_ru)) {
        atomic_fetch_add_explicit(&g_ra_helper_maj, b_ru.ru_majflt - a.ru_majflt, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_ra_helper_min, b_ru.ru_minflt - a.ru_minflt, memory_order_relaxed);
    }
}
// ---- Whole uploads beside the calling thread (DM_VK_UPLOAD_ASYNC) ----
// A new texture's upload is: write-protect its storage, read it, deswizzle it into staging. The replay thread did all of it before it went on recording. Each protection takes
// the process's memory map lock for writing, and while a game streams, other threads hold that lock for their page faults: 0.2 to 0.7 ms a texture (Ocarina of Time on an
// Adreno 740: 6 to 21 ms of protection and 8 to 20 ms of copying in single frames of 51 to 75 ms). The copy commands only need the staging filled when the upload batch goes to
// the queue, so a helper does the whole job, in the same order (protect, then read: a write after the protection is seen, one before it is in what is read), and vka_up_flush
// waits for the jobs of its batch (up_batch_wait). A pool's Finalize waits for them too (vka_tex_uploads_done): its memory may be unmapped afterwards. The image keeps a
// reference for the edge hashes, which are taken in the job too (up_settle)
typedef struct up_job {
    struct up_job *next; nvn_texdesc d; const uint8_t *mem; size_t len; const void *span; uint64_t stamp;   // d: a copy, the texture object may go before the job runs
    up_part *p; uint32_t n;
    int edges, chain, edged, bad, refs, done; uint64_t edge_h[2];   // edges: hash them (edge_take); refs and done under UP.mu
    int guarded; size_t bytes;                                      // guarded: the caller protected the storage (up_rows_add); bytes: its parts' texels
} up_job;
static struct { up_job *head, *tail; uint32_t open; uint64_t work; } UJ;   // under UP.mu: jobs not taken yet; those not done; the time the helpers spent on this batch's
static struct { uint32_t n; uint64_t work, wait; } g_uj_frame;             // the long-frame line's (under UP.mu)
static void up_job_drop_locked(up_job *j) { if (!--j->refs) { free(j->p); free(j); } }
static void up_job_drop(up_job *j) { pthread_mutex_lock(&UP.mu); up_job_drop_locked(j); pthread_mutex_unlock(&UP.mu); }
static void up_job_run(up_job *j) {
    if (!j->guarded) nvn_dirty_protect(j->mem, j->len);
    // As the replay thread's own uploads (unmapped_content): storage the guest unmapped meanwhile reads as zeros
    uint8_t *c = NULL;
    if (dm_guest_unmapped((uintptr_t)j->mem, j->len)) { if ((c = malloc(j->len))) dm_guest_read_mapped(c, (uintptr_t)j->mem, j->len); else j->bad = 1; }
    if (!j->bad) for (uint32_t i = 0; i < j->n; i++) { up_part *q = &j->p[i]; if (nvn_deswizzle_rows(q->d, q->lv, q->ly, c ? c : q->src, q->dst, q->pitch, q->y0, q->y1)) j->bad = 1; }
    free(c);
    if (j->bad) VRED_ONCE("a texture's upload beside the recording failed (%zu bytes at %p)", j->len, (const void *)j->mem);
    if (j->edges && !j->bad) j->edged = edge_take(j->mem, j->len, j->span, j->stamp, j->chain, j->edge_h);
}
static int up_job_next_locked(int helper) {   // runs the oldest job not taken yet; 0 = none. Called and returns with UP.mu held
    up_job *j = UJ.head; if (!j) return 0;
    if (!(UJ.head = j->next)) UJ.tail = NULL;
    pthread_mutex_unlock(&UP.mu);
    uint64_t t0 = now_ns(); up_job_run(j); t0 = now_ns() - t0;
    pthread_mutex_lock(&UP.mu);
    if (helper) UJ.work += t0;
    g_uj_frame.work += t0; j->done = 1; UJ.open--;
    free(j->p); j->p = NULL;   // (the image may keep the job for its hashes)
    up_job_drop_locked(j);
    pthread_cond_broadcast(&UP.done_cv);
    return 1;
}
static void *up_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-upload"); vka_fp_host("vk-upload");
    uint64_t seen = 0;
    for (;;) {
        pthread_mutex_lock(&UP.mu);
        while (UP.gen == seen) if (!up_job_next_locked(1)) pthread_cond_wait(&UP.cv, &UP.mu);   // (a parallel upload goes first: its caller stands still)
        seen = UP.gen;
        up_batch *b = UP.cur;
        if (b) atomic_fetch_add_explicit(&b->refs, 1, memory_order_relaxed);   // under UP.mu: caller still holds a ref while UP.cur == b
        pthread_mutex_unlock(&UP.mu);
        if (b) {
            up_run(1, b);
            atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel);
        }
    }
    return NULL;
}
static int up_helpers(int want) {   // g_up_one held: starts what is missing; how many run
    if (want > 6) want = 6;
    while (UP.nth < want) { pthread_t th; if (pthread_create(&th, NULL, up_main, NULL)) break; pthread_detach(th); UP.nth++; }
    return UP.nth;
}
// The job to the helpers, with the caller's reference and the queue's. 0 = no helper, or they were late a moment ago (the caller uploads as before)
static int up_job_ready(void) {
    int want = VKA_ENV("DM_VK_UPLOAD_MT", 3); if (want <= 0 || now_ns() < atomic_load_explicit(&g_upmt_off_until, memory_order_relaxed)) return 0;
    if (pthread_mutex_trylock(&g_up_one)) return 0;
    int n = up_helpers(want); pthread_mutex_unlock(&g_up_one);
    return n > 0;
}
static void up_job_queue(up_job *j) {
    pthread_mutex_lock(&UP.mu);
    j->refs = 2; j->next = NULL;
    if (UJ.tail) UJ.tail->next = j; else UJ.head = j;
    UJ.tail = j; UJ.open++; g_uj_frame.n++;
    pthread_cond_signal(&UP.cv);
    pthread_mutex_unlock(&UP.mu);
}
// Rows of a texture whose storage the caller has protected (a re-upload of what the CPU wrote, DM_VK_REUP_ASYNC): gathered into jobs of UPRUN_JOB bytes that the helpers take
// one each. up_rows_end sends the last one, or copies here what is less than `least` in all: not worth a helper. One thread at a time (g_tmu)
#define UPRUN_JOB (1u << 20)
static struct { up_job *j; int sent; } g_uprun;
static void up_rows_send(void) { up_job *j = g_uprun.j; g_uprun.j = NULL; g_uprun.sent = 1; up_job_queue(j); up_job_drop(j); }
static int up_rows_add(const nvn_texdesc *d, const uint8_t *mem, size_t len, uint32_t lv, uint32_t ly, uint8_t *dst, size_t pitch, uint32_t y0, uint32_t y1) {   // 0 = no memory: the caller copies them all itself
    uint32_t per = pitch < UPRUN_JOB ? (uint32_t)(UPRUN_JOB / pitch) : 1;
    for (uint32_t y = y0, e; y < y1; y = e) {
        e = y1 - y > per ? y + per : y1;
        up_job *j = g_uprun.j;
        if (!j) { if (!(j = calloc(1, sizeof *j))) return 0; j->d = *d; j->mem = mem; j->len = len; j->guarded = 1; g_uprun.j = j; }
        if (!(j->n & (j->n - 1))) { up_part *p = realloc(j->p, (j->n ? 2 * j->n : 1) * sizeof *p); if (!p) return 0; j->p = p; }   // (room for the next power of two)
        j->p[j->n++] = (up_part){&j->d, mem, dst, pitch, lv, ly, y, e, NULL};
        if ((j->bytes += (size_t)(e - y) * pitch) >= UPRUN_JOB) up_rows_send();
    }
    return 1;
}
static void up_rows_end(size_t least) {
    up_job *j = g_uprun.j;
    if (j && (g_uprun.sent || j->bytes >= least)) up_rows_send();
    else if (j) { g_uprun.j = NULL; up_job_run(j); free(j->p); free(j); }
    g_uprun.sent = 0;
}
// Until job j is done, or with NULL every job queued so far; help: the caller runs those no helper has begun. The time it stood still
static uint64_t up_jobs_wait(const up_job *j, int help) {
    uint64_t w = 0;
    pthread_mutex_lock(&UP.mu);
    while (j ? !j->done : UJ.open != 0) {
        if (help && up_job_next_locked(0)) continue;
        uint64_t t0 = now_ns(); pthread_cond_wait(&UP.done_cv, &UP.mu); w += now_ns() - t0;
    }
    pthread_mutex_unlock(&UP.mu);
    return w;
}
// Before the upload batch goes to the queue. Waiting for a helper that lost its core is worth it only while the helpers took more off the caller than it now waits: else
// uploads stay on the calling thread for UPMT_BACKOFF_NS, as after a late part
static void up_batch_wait(void) {
    uint64_t w = up_jobs_wait(NULL, 1); int late_us = VKA_ENV("DM_VK_UPLOAD_MT_LATE_US", 2000);
    pthread_mutex_lock(&UP.mu); uint64_t work = UJ.work; UJ.work = 0; g_uj_frame.wait += w; pthread_mutex_unlock(&UP.mu);
    if (late_us > 0 && w > (uint64_t)late_us * 1000 && w > work) atomic_store_explicit(&g_upmt_off_until, now_ns() + UPMT_BACKOFF_NS, memory_order_relaxed);
}
// 1 = done in parallel (fail: a piece could not be deswizzled); 0 = not here (the caller does it piece by piece)
static up_batch *up_batch_alloc(void) {
    static unsigned rr;
    for (;;) {
        for (unsigned k = 0; k < UP_BATCH_SLOTS; k++) {
            up_batch *b = &UP_POOL[(rr + k) % UP_BATCH_SLOTS];
            if (atomic_load_explicit(&b->refs, memory_order_acquire) == 0) {
                rr = (rr + k + 1) % UP_BATCH_SLOTS;
                return b;
            }
        }
        sched_yield();
    }
}
static int up_parallel(up_part *p, uint32_t n, uint64_t bytes, int *fail) {
    int want = VKA_ENV("DM_VK_UPLOAD_MT", 3); if (want <= 0 || n < 2) return 0;
    int late_us = VKA_ENV("DM_VK_UPLOAD_MT_LATE_US", 2000);
    if (late_us > 0 && bytes < UPMT_SMALL && now_ns() < atomic_load_explicit(&g_upmt_off_until, memory_order_relaxed)) { atomic_fetch_add_explicit(&g_upmt_backed, 1, memory_order_relaxed); return 0; }
    if (pthread_mutex_trylock(&g_up_one)) return 0;
    if (!up_helpers(want)) { pthread_mutex_unlock(&g_up_one); return 0; }
    up_batch *b = up_batch_alloc();
    b->p = p; b->n = n;
    atomic_store_explicit(&b->next, 0, memory_order_relaxed);
    atomic_store_explicit(&b->done, 0, memory_order_relaxed);
    atomic_store_explicit(&b->fail, 0, memory_order_relaxed);
    atomic_store_explicit(&b->refs, 1, memory_order_relaxed);   // caller's reference
    pthread_mutex_lock(&UP.mu);
    UP.cur = b; UP.gen++;
    pthread_cond_broadcast(&UP.cv);
    pthread_mutex_unlock(&UP.mu);
    up_run(0, b);   // this thread takes parts too, lock-free
    uint64_t w0 = now_ns();
    pthread_mutex_lock(&UP.mu);
    while (atomic_load_explicit(&b->done, memory_order_acquire) < n) pthread_cond_wait(&UP.done_cv, &UP.mu);
    UP.cur = NULL;
    uint64_t w1 = now_ns(), w = w1 - w0; if (w > g_upmt_worst.wait) g_upmt_worst.wait = w;
    pthread_mutex_unlock(&UP.mu);
    if (late_us > 0 && w > (uint64_t)late_us * 1000) atomic_store_explicit(&g_upmt_off_until, w1 + UPMT_BACKOFF_NS, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_upmt_wait_ns, w, memory_order_relaxed);   // (the long-frame line: the caller waiting for the helpers' last parts)
    *fail = atomic_load_explicit(&b->fail, memory_order_relaxed);
    atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel);
    pthread_mutex_unlock(&g_up_one);
    return 1;
}
// The long-frame line's detail, read (and cleared) every frame: a longest part with little CPU time is a thread that had no core, not a slow copy
void vka_tex_mt_frame(char *out, size_t n) {
    static uint64_t backed0;
    pthread_mutex_lock(&UP.mu); uint64_t w = g_upmt_worst.wait, p = g_upmt_worst.part, c = g_upmt_worst.cpu; int h = g_upmt_worst.helper; g_upmt_worst.wait = g_upmt_worst.part = 0;
    uint32_t jn = g_uj_frame.n; uint64_t jw = g_uj_frame.work, jt = g_uj_frame.wait; g_uj_frame.n = 0; g_uj_frame.work = g_uj_frame.wait = 0; pthread_mutex_unlock(&UP.mu);
    uint64_t b = atomic_load_explicit(&g_upmt_backed, memory_order_relaxed), k = b - backed0; backed0 = b;
    if (n) snprintf(out, n, "; parallel deswizzle: longest wait %.1f, longest part over 1 ms %.1f (%s, %.1f on a core), kept on one thread %llu; whole uploads beside the recording %u (%.1f ms of work, waited for %.1f)", w / 1e6, p / 1e6, p ? h ? "helper" : "caller" : "none", p ? c / 1e6 : 0.0, (unsigned long long)k, jn, jw / 1e6, jt / 1e6);
}
