// Guest memory, one part: placed memory goes back to the game when it unmaps or reuses the range
#if defined(__ANDROID__)
#include "vka_mem_parts.h"

// The pre-fence FIFO owns the detached segment vectors. The host pre-write hook
// sees only the ready FIFO's single active segment: vk-give stages and restores
// one segment at a time, and publishes it here only after its fence is done.
enum { GIVE_N = 1024, GIVE_BYTES = 256 << 20 };   // (64 segments ran full at area changes, and the thread that let the pool go waited up to 60 ms for the GPU)
typedef struct { segvec segs; uint64_t fence, queued; size_t bytes; } give_batch;
static give_batch g_give_pre[GIVE_N];   // under g_pendmu, including the batch being processed
static uint64_t g_give_in, g_give_out;
static size_t g_give_nseg, g_give_bytes;
// Register a scheduler wait only when a placement or mapping caller is actually blocked.
// A waiter also depends on the earlier batches ahead of its range in the worker's FIFO.
// Admission wakes g_pendcv for a waiter that found the detach before it was queued.
void give_pend_wait(uintptr_t lo, uintptr_t hi) {
    uint64_t want = 0;
    int cw = 0;
    while (pend_overlaps(lo, hi)) {
        uint64_t fence = 0, prefix = 0;
        for (uint64_t i = g_give_out; i != g_give_in; i++) {
            const give_batch *b = &g_give_pre[i % GIVE_N];
            if (b->fence > prefix) prefix = b->fence;
            for (int k = 0; k < b->segs.n; k++) {
                const seg_t *s = &b->segs.s[k];
                if (s->lo < hi && lo < s->hi) { fence = prefix; break; }
            }
        }
        if (fence > want && fence > vka_done()) {
            pthread_mutex_unlock(&g_pendmu);
            vka_worker_cpu_wait_end(cw);
            cw = vka_worker_cpu_wait(fence, VKA_WAIT_ALL);
            want = fence;
            pthread_mutex_lock(&g_pendmu);
        } else pthread_cond_wait(&g_pendcv, &g_pendmu);
    }
    pthread_mutex_unlock(&g_pendmu);
    vka_worker_cpu_wait_end(cw);
}
// Only an UnmapPhysicalMemory already committed under the guest mapping lock can
// discard bytes. Publish the exact host pages to its worker while the SVC waits.
// Other waiters (including new placements) cannot authorize or cancel a discard.
static struct { uintptr_t lo, hi; } g_give_drop;   // under g_pendmu

// Caller holds g_pl but not g_rw. Holding g_pl through a mapping change prevents a new
// detach from racing it. Wait for a give-back already detached, including one preparing
// to enter the FIFO. The worker needs neither g_pl nor the guest SVC's mapping lock.
void give_map_wait(uintptr_t lo, uintptr_t hi, int release) {
    // The alias bitmap is already clear. The SVC has excluded host pages
    // with a live neighbour and holds the guest mapping lock until we finish.
    int drop = release && lo >= g_give_region[1].lo && hi <= g_give_region[1].hi &&
               VKA_ENV("DM_VK_RAM_SAVER", 0) > 0;
    for (;;) {
        pthread_mutex_lock(&g_pendmu);
        if (!pend_overlaps(lo, hi)) {
            if (drop) g_give_drop.lo = g_give_drop.hi = 0;
            pthread_mutex_unlock(&g_pendmu);
            return;
        }
        if (drop) { g_give_drop.lo = lo; g_give_drop.hi = hi; }
        pthread_mutex_unlock(&g_pl);
        give_pend_wait(lo, hi);
        pthread_mutex_lock(&g_pl);
    }
}
int dm_gfx_guest_open(void *lo, size_t len) {
    const int async = give_async();
    if (async) { pthread_mutex_lock(&g_pl); give_map_wait((uintptr_t)lo, (uintptr_t)lo + len, 0); }
    int r = mprotect(lo, len, PROT_READ | PROT_WRITE);
    if (!r) dm_prot_known((uintptr_t)lo, len, PROT_READ | PROT_WRITE);   // (the game's pools go into memory it just mapped: their placement need not read it back)
    if (async) pthread_mutex_unlock(&g_pl);
    return r;
}

typedef struct { uint64_t start, locked, copied, published; size_t pages; int dropped; } give_times;
static give_times give_restore(const seg_t *s, void *stage, uintptr_t lo, uintptr_t hi) {
    size_t n = s->hi - s->lo;
    uint64_t t0 = mono_ns();
    // No fence waits under either lock. The tracker can neither open a write-protected
    // page nor add a new protection over this range while its bytes are copied.
    int untracked = nvn_dirty_give_hold((void *)s->lo, n);
    swap_begin(s->lo, s->hi);
    uint64_t locked = mono_ns();
    if (sw_mprotect(s->lo, n, PROT_READ))
        die("async pool give-back %#lx+%#zx: could not freeze writers (errno %d)", (unsigned long)s->lo, n, errno);
    // Only the intersection with the committed unmap is dead. Keep the live
    // ends at their original offsets and publish the entire segment at once.
    int dropped = untracked && lo < hi;
    size_t copied = 0;
    if (!dropped) copied = vkg_copy(stage, (const void *)s->lo, n);
    else {
        if (s->lo < lo) copied = vkg_copy(stage, (const void *)s->lo, lo - s->lo);
        if (hi < s->hi) copied += vkg_copy((uint8_t *)stage + (hi - s->lo), (const void *)hi, s->hi - hi);
    }
    uint64_t copy = mono_ns();
    // The exported fd alias is independent of the driver's CPU map. Replace the
    // read-only alias with the filled mapping in one syscall, without a driver hole.
    if (vkg_publish(stage, n, s->lo) == MAP_FAILED)
        die("async pool give-back %#lx+%#zx: could not publish staged bytes (errno %d)", (unsigned long)s->lo, n, errno);
    swap_end_ok(1);
    swap_end();
    nvn_dirty_give_unhold(untracked);
    return (give_times){t0, locked, copy, mono_ns(), copied, dropped};
}
static void *give_stage(const seg_t *s) {
    size_t n = s->hi - s->lo;
    if (!s->fd_alias) return MAP_FAILED;
    uintptr_t mask = (uintptr_t)getpagesize() - 1;
    if ((s->lo | s->hi) & mask) return MAP_FAILED;
    // Admit only a guest range that can move as one writable VMA. The pending entry
    // excludes permission SVCs, placements and file-backing from here through the move.
    prun pr[MAXRUN];
    if (prot_runs(s->lo, s->hi, pr, MAXRUN) != 1 || pr[0].prot != (PROT_READ | PROT_WRITE)) return MAP_FAILED;
    void *stage = vkfb_mmap(NULL, n, PLAT_GUEST_MAP, -1, 0);
    if (stage != MAP_FAILED) plat_mem_name_guest(stage, n);
    return stage;
}
static void give_segment(const seg_t *s, uint64_t fence, int waited) {
    uint64_t t0 = mono_ns();
    size_t n = s->hi - s->lo;
    void *stage = waited ? give_stage(s) : MAP_FAILED;
    uint64_t staged = mono_ns();
    if (stage == MAP_FAILED) {
        // A timeout or hang follows the old restore, which keeps the VkDeviceMemory
        // and buffer alive. The range never enters the host pre-write FIFO in this case.
        unplace_after(s, fence, waited, 1);
        pend_done(s->lo, s->hi);
        VLOGQ(mem, "async pool give-back %#lx+%#zx: setup %.1f ms, synchronous restore on worker %.1f ms, waited %d",
              (unsigned long)s->lo, n, (staged - t0) / 1e6, (mono_ns() - staged) / 1e6, waited);
        return;
    }

    pthread_mutex_lock(&g_pendmu);
    uintptr_t lo = s->lo > g_give_drop.lo ? s->lo : g_give_drop.lo;
    uintptr_t hi = s->hi < g_give_drop.hi ? s->hi : g_give_drop.hi;
    g_give_ready = s;
    atomic_store(&g_give_visible, 1);
    pthread_mutex_unlock(&g_pendmu);
    give_times t = give_restore(s, stage, lo, hi);
    pthread_mutex_lock(&g_pendmu);
    g_give_ready = NULL;
    atomic_store(&g_give_visible, 0);
    pthread_mutex_unlock(&g_pendmu);
    pend_done(s->lo, s->hi);   // also wakes the host pre-write callers
    // Destroying the independent driver map cannot take down the new guest map.
    uint64_t retire = mono_ns();
    unplace_free(s, !vka_hung(), fence);
    VLOGQ(mem, "async pool give-back %#lx+%#zx: setup %.1f ms, locks %.1f ms, protect and copy %.1f ms, publish %.1f ms, driver retire %.1f ms, skipped %zu of %zu pages, decommit %d",
          (unsigned long)s->lo, n, (staged - t0) / 1e6, (t.locked - t.start) / 1e6, (t.copied - t.locked) / 1e6,
          (t.published - t.copied) / 1e6, (mono_ns() - retire) / 1e6, n / VKFB_PG - t.pages, n / VKFB_PG, t.dropped);
}
static void *give_main(void *unused) {
    (void)unused; pthread_setname_np(pthread_self(), "vk-give");
    for (;;) {
        pthread_mutex_lock(&g_pendmu);
        while (g_give_in == g_give_out) pthread_cond_wait(&g_pendcv, &g_pendmu);
        give_batch b = g_give_pre[g_give_out % GIVE_N];
        pthread_mutex_unlock(&g_pendmu);

        // The reserved fence may still be recording. Replay and the encoder do not
        // place pools or change guest mappings, and completion writes the old map.
        // No segment-table, pending, swap or dirty-tracker lock is held here.
        uint64_t t0 = mono_ns();
        int waited = vka_wait_done_passive(b.fence, vka_hang_ns()) && !vka_hung();
        VLOGQ(mem, "pool give-back worker: fence %llu in %.1f ms, queue %.1f ms, waited %d, %d segments",
              (unsigned long long)b.fence, (mono_ns() - t0) / 1e6, (t0 - b.queued) / 1e6, waited, b.segs.n);
        for (int i = 0; i < b.segs.n; i++) give_segment(&b.segs.s[i], b.fence, waited && !vka_hung());

        pthread_mutex_lock(&g_pendmu);
        g_give_out++;
        g_give_nseg -= (size_t)b.segs.n;
        g_give_bytes -= b.bytes;
        pthread_mutex_unlock(&g_pendmu);
        free(b.segs.s);
    }
    return NULL;   // like vk-keep, the worker and device live until process exit
}
static int g_give_started;
static void give_start(void) {
    pthread_t th;
    if (!pthread_create(&th, NULL, give_main, NULL)) { pthread_detach(th); g_give_started = 1; }
}
// NULL transfers the entire batch. A reason leaves it with the caller for inline restore.
static const char *give_enqueue(segvec *v, uint64_t fence) {
    if (v->n > GIVE_N) return "batch exceeds queue limit";
    size_t bytes = 0;
    for (int i = 0; i < v->n; i++) {
        const seg_t *s = &v->s[i];
        if (!s->fd_alias) return "ordinary memory";   // (its free takes the guest's mapping down for a moment, so the thread that lets the pool go does it, as with the switch off)
        // The heap and alias SVCs wait for pend. Other storage can be unmapped
        // directly after mtl_pool_del, as the Vulkan selftest does.
        if (!((s->lo >= g_give_region[0].lo && s->hi <= g_give_region[0].hi) ||
              (s->lo >= g_give_region[1].lo && s->hi <= g_give_region[1].hi))) return "mapping outside heap/alias";
        size_t n = s->hi - s->lo;
        if (n > GIVE_BYTES - bytes) return "batch exceeds queue limit";
        bytes += n;
    }
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, give_start);
    if (!g_give_started) return "worker unavailable";

    pthread_mutex_lock(&g_pendmu);
    int room = (size_t)v->n <= GIVE_N - g_give_nseg && bytes <= GIVE_BYTES - g_give_bytes;
    if (room) {
        g_give_pre[g_give_in++ % GIVE_N] = (give_batch){*v, fence, mono_ns(), bytes};
        g_give_nseg += (size_t)v->n;
        g_give_bytes += bytes;
        *v = (segvec){0};
        pthread_cond_broadcast(&g_pendcv);
    }
    pthread_mutex_unlock(&g_pendmu);
    return room ? NULL : "queue full";
}
void give_all(segvec *v, uint64_t start) {
    int total = v->n;
    uint64_t fence = vka_fence_last();
    const char *inline_reason = give_enqueue(v, fence);
    uint64_t dispatched = mono_ns(), done = dispatched;
    if (inline_reason) {
        int waited = vka_wait_done(fence, vka_hang_ns()) && !vka_hung();
        done = mono_ns();
        for (int i = 0; i < v->n; i++) {
            const seg_t *s = &v->s[i];
            unplace_after(s, fence, waited, 0);
            pend_done(s->lo, s->hi);
        }
        free(v->s); *v = (segvec){0};
    }
    uint64_t end = mono_ns();
    VLOGQ(mem, "pool give-back on tid %ld: guest %.1f ms, detach and dispatch %.1f ms, fence %llu in %.1f ms, synchronous restore %.1f ms, %d of %d segments queued%s%s",
          (long)gettid(), (end - start) / 1e6, (dispatched - start) / 1e6, (unsigned long long)fence,
          (done - dispatched) / 1e6, (end - done) / 1e6, inline_reason ? 0 : total, total,
          inline_reason ? ", inline: " : "", inline_reason ? inline_reason : "");
}
#endif
