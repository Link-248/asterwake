// Write-protect dirty-page tracking for guest memory: pool pages of packaged textures (CPU writes, GPU reads) are set read-only after upload, and as soon as the game writes it faults -> mark dirty, unprotect;
// before use, check the write generation of the covered pages and re-upload if newer than at upload time. NVN semantics: a texture descriptor points to pool memory, and the GPU reads the current content every time
// (measured: the game writes streamed assets into texture storage that is still being sampled, without re-registering).
// Signal handler constraint: the page-fault path uses only atomic operations and mprotect, no allocation, no locks.
#include "nvn_dirty.h"
#include "../../host/dm.h"
#include <stdatomic.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ANDROID__
#define DIRTY_BLOCK_KB 64
#else
#define DIRTY_BLOCK_KB 0
#endif

// Order of page state and mprotect: the side changing protection first sets the state to BUSY and sets the final state only after mprotect has landed; other threads wait when they see BUSY.
//   set read-only: NONE -> BUSY -> mprotect(read-only) -> PROT; unprotect: PROT -> BUSY -> mprotect(writable) -> NONE.
// Invariant: a page whose state is NONE is always writable, one whose state is PROT is always read-only. Setting read-only used to be "record PROT, then mprotect"; in between, another thread's unprotect-before-write
// (the movie decoder thread writing a frame into texture storage, a disk read into a guest buffer) could set the state back to NONE, then the mprotect landed => the page read-only with state NONE: a game thread writing it got only
// "re-execute" from the fault handler and spun forever; a host system call reading into it saw NONE in prep_write, skipped, and failed with EFAULT (reproduced by t_dirty_race).
// BUSY lasts at most one mprotect (plus a few atomic writes when setting read-only). The wait is capped at BUSY_WAIT_MS and reports red beyond it: in the fault handler it then returns "not our page" so the crash handler reports truthfully
enum { PG_NONE = 0, PG_PROT = 1, PG_BUSY = 2 };
enum { BUSY_WAIT_MS = 2000 };
// Tracked ranges = the memory pools (registered by MemoryPoolInitialize). After a pool is destroyed its live=0 slot is reused; the signal handler scans without locks.
// The table grows in blocks of 1,024 slots, up to 262,144; a block is never moved or freed, so the signal handler reads it without locks. A pool past the end goes untracked: its textures count
// as dirty and are re-uploaded at every use. The table was a fixed 256 slots (Zelda has about 300 pools at the title), then a fixed 4,096, and Breath of the Wild reaches 4,006 pools in its first
// shrine. The scans only cover slots in use, so the capacity itself costs nothing
enum { BLK_SHIFT = 10, BLK = 1 << BLK_SHIFT, NBLK = 256, MAX_RANGE = BLK * NBLK };
// Ranges are rounded to host pages (16 KB) but guest memory pools are only 4 KB aligned: adjacent pools share their first / last pages, so one address can fall in several registered ranges.
// So: "is this texture tracked" looks for a range that holds its whole span; a fault / host pre-write unprotects and stamps every range covering that page; pool destruction identifies its range by the pool's exact start mem.
// (Previously the first range containing the address was always taken: two SMBW ASTC 6x5 textures whose pool's first page is shared with a small preceding pool were judged untracked and re-uploaded on every use, about 6 MB per frame)
// born: the clock when the range was registered. A page's generation starts at 0 then, so a stamp taken before that (content checked in a pool this memory held before, or while
// it was in no pool) could not see a write made in between: the old pool's pages were made writable when it was destroyed, and the game wrote the next pool's data into them
// without a fault. A stamp older than born therefore counts as written (nvn_dirty_since_span, nvn_dirty_bounds_since). Atomic: a reader through a kept handle may read it while
// the slot is registered again; it then sees either value, and the next check, after the release store of live, sees the new one
typedef struct { uintptr_t base, end, mem; _Atomic uint8_t *state; _Atomic uint64_t *gen, *top; uint8_t *ever; size_t cap; _Atomic int live, red; _Atomic uint64_t born; } range_t;   // red: a write protection in it failed (logged once)
// top[g] is at least the newest generation of any page of group g (GROUP pages), so a check reads one word for a group nothing was written to since its stamp instead of
// each of its pages: every write fault makes the next submission check all live textures, thousands of them over a gigabyte. Raised before the page's own generation, and
// never lowered while the range lives (a page whose protection failed and later held only costs its group the short way)
enum { GROUP_SHIFT = 6, GROUP = 1 << GROUP_SHIFT };
static _Atomic(range_t *) g_blk[NBLK];
static inline range_t *rg(int i) { return &atomic_load_explicit(&g_blk[i >> BLK_SHIFT], memory_order_acquire)[i & (BLK - 1)]; }
static _Atomic int g_nr;
static int g_free_min;   // lowest potentially-free range slot (under g_slot_mu)
// Async-signal-safe, wait-free sorted augmented interval index over live ranges.
// Entries are sorted by (base ASC, slot ASC) with prefix max_end = max_{k <= i} e[k].end, giving O(log N + K)
// lock-free lookup in on_fault, prep_write, and find_span instead of scanning 4k-5k pools linearly.
// Split-refcount reclamation: g_idx_pub packs (active_slot << 48) | acquire_count; readers pin a snapshot with
// a single wait-free fetch_add(1, acquire) and release it with fetch_add(1, release) on that snapshot's counter.
typedef struct {
    uintptr_t base, end, max_end;
    range_t *r;
    int slot;
} idx_ent_t;
enum { IDX_SNAP_N = 64 };
typedef struct {
    idx_ent_t *e;
    int n, cap;
    _Atomic uint64_t released;
    uint64_t acquired;
    int retired;
} idx_snap_t;
static idx_snap_t g_snaps[IDX_SNAP_N];
static _Atomic uint64_t g_idx_pub;

static inline idx_snap_t *snap_acquire(void) {
    uint64_t v = atomic_fetch_add_explicit(&g_idx_pub, 1, memory_order_acquire);
    return &g_snaps[v >> 48];
}
static inline void snap_release(idx_snap_t *s) {
    atomic_fetch_add_explicit(&s->released, 1, memory_order_release);
}
static inline int idx_ent_less(uintptr_t ab, int as, uintptr_t bb, int bs) {
    return ab < bb || (ab == bb && as < bs);
}
static idx_snap_t *idx_pick_slot_locked(int cur, int *out_idx) {
    for (;;) {
        for (int k = 0; k < IDX_SNAP_N; k++) {
            if (k == cur) continue;
            idx_snap_t *s = &g_snaps[k];
            if (!s->retired || atomic_load_explicit(&s->released, memory_order_acquire) == s->acquired) {
                *out_idx = k;
                return s;
            }
        }
        sched_yield();
    }
}
static void idx_ensure_cap(idx_snap_t *s, int need) {
    if (need <= s->cap) return;
    int cap = s->cap ? s->cap * 2 : 64;
    while (cap < need) cap *= 2;
    idx_ent_t *ne = realloc(s->e, (size_t)cap * sizeof *ne);
    if (!ne) die("dirty-page tracking index allocation failed (%d entries)", cap);
    s->e = ne;
    s->cap = cap;
}
static void idx_recompute_max(idx_ent_t *e, int n) {
    uintptr_t mx = 0;
    for (int i = 0; i < n; i++) {
        if (e[i].end > mx) mx = e[i].end;
        e[i].max_end = mx;
    }
}
static void idx_commit_locked(int dst_idx, idx_snap_t *dst) {
    atomic_store_explicit(&dst->released, 0, memory_order_relaxed);
    dst->acquired = 0;
    dst->retired = 0;
    uint64_t prev = atomic_exchange_explicit(&g_idx_pub, (uint64_t)dst_idx << 48, memory_order_acq_rel);
    int prev_idx = (int)(prev >> 48);
    g_snaps[prev_idx].acquired = prev & ((1ull << 48) - 1);
    g_snaps[prev_idx].retired = 1;
}
static void idx_publish_insert_locked(range_t *r, int slot) {
    int cur_idx = (int)(atomic_load_explicit(&g_idx_pub, memory_order_relaxed) >> 48);
    const idx_snap_t *cur = &g_snaps[cur_idx];
    int dst_idx = 0;
    idx_snap_t *dst = idx_pick_slot_locked(cur_idx, &dst_idx);
    int n = cur->n;
    idx_ensure_cap(dst, n + 1);
    // Binary search sorted insertion point by (base ASC, slot ASC).
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + ((hi - lo) >> 1);
        if (idx_ent_less(cur->e[mid].base, cur->e[mid].slot, r->base, slot)) lo = mid + 1;
        else hi = mid;
    }
    if (lo > 0) memcpy(dst->e, cur->e, (size_t)lo * sizeof *dst->e);
    dst->e[lo] = (idx_ent_t){ r->base, r->end, r->end, r, slot };
    if (lo < n) memcpy(dst->e + lo + 1, cur->e + lo, (size_t)(n - lo) * sizeof *dst->e);
    dst->n = n + 1;
    idx_recompute_max(dst->e, dst->n);
    idx_commit_locked(dst_idx, dst);
}
static void idx_publish_remove_locked(uintptr_t base, int slot) {
    int cur_idx = (int)(atomic_load_explicit(&g_idx_pub, memory_order_relaxed) >> 48);
    const idx_snap_t *cur = &g_snaps[cur_idx];
    int n = cur->n;
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + ((hi - lo) >> 1);
        if (idx_ent_less(cur->e[mid].base, cur->e[mid].slot, base, slot)) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= n || cur->e[lo].slot != slot) return;
    int dst_idx = 0;
    idx_snap_t *dst = idx_pick_slot_locked(cur_idx, &dst_idx);
    idx_ensure_cap(dst, n > 1 ? n - 1 : 1);
    if (lo > 0) memcpy(dst->e, cur->e, (size_t)lo * sizeof *dst->e);
    if (lo + 1 < n) memcpy(dst->e + lo, cur->e + lo + 1, (size_t)(n - lo - 1) * sizeof *dst->e);
    dst->n = n - 1;
    idx_recompute_max(dst->e, dst->n);
    idx_commit_locked(dst_idx, dst);
}
static uintptr_t g_pg, g_shift;
// Protection changes in blocks of this many bytes, aligned to it, less one (DM_DIRTY_BLOCK_KB; 0 = by the page). Android's GPU memory is mapped by the kernel driver, and such maps never merge
// again once mprotect has split them: page-by-page tracking left a mapping per page ever protected, and Mario Kart World reached the system's limit of 65,530 mappings a process
// (39,726 of them single pages of /kgsl-3d0), after which any allocation in the process fails. In blocks, splits only land on block boundaries. The cost is on the safe side: a write
// stamps the whole block, so a texture beside the written one may upload again, so it starts only under pressure: when DM_DIRTY_BLOCK_AT separate regions have been protected for the first time. Regions, not pages:
// a large texture is many pages and one split, and Donkey Kong Bananza passes 16,384 pages at its title with 4,000 textures. Games that never get there stay page by page, with no extra uploads
static _Atomic uintptr_t g_bmask;
static uintptr_t g_bwant; static uint64_t g_ever, g_block_at;   // the block mask to use; regions first protected (under g_slot_mu), and the count where blocks start
static _Atomic uint64_t g_now = 1;
static _Atomic uint64_t g_faults, g_preps;
static _Atomic uint64_t g_adds_total;
static _Atomic int g_live, g_live_peak;   // number of registered pools and peak (for the memory readout line)
void nvn_dirty_stat(int *live, int *peak, int *cap) { *live = atomic_load(&g_live); *peak = atomic_load(&g_live_peak); *cap = MAX_RANGE; }
static _Atomic int g_overflow_logged;
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;   // Pool creation, retirement and protection serialize descriptor lifetime; the page-fault path does not touch this mutex
// The page ranges held by swaps in progress (nvn_dirty_hold), under g_slot_mu; hi 0 = a free slot. Swaps are serial (vka_mem.c g_swmu) and the give-back worker and the video
// decoder hold one each, so a few slots do; a holder that finds none waits
#define MAX_HELD 8
static struct { uintptr_t lo, hi; } g_held[MAX_HELD];
static pthread_cond_t g_held_cv = PTHREAD_COND_INITIALIZER;
static _Thread_local int t_held;   // this thread's slot + 1; 0 = none, or its hold kept g_slot_mu itself (DM_DIRTY_HOLD_RANGE=0)
static int g_hold_range = 1;
static _Atomic uint64_t g_prot_wait;   // time nvn_dirty_protect waited for g_slot_mu or a held range (timebase ticks)
static int held_overlaps(uintptr_t lo, uintptr_t hi) {
    for (int k = 0; k < MAX_HELD; k++) if (g_held[k].hi && lo < g_held[k].hi && g_held[k].lo < hi) return 1;
    return 0;
}
static _Atomic uint64_t g_mp_calls, g_mp_pages, g_mp_ticks;   // This module's mprotect: call count, pages covered, time spent (mach timebase, safe in the page-fault path too)
// Failed mprotect calls: counted, with the last one's errno, address, length and protection (nvn_dirty_mp_fail, nvn_dirty_debug). A page's state follows what mprotect did, not
// what was asked: a protection that failed leaves the page NONE (writable) and GEN_UNPROT, an unprotection that failed leaves it PROT. Until 2026-11-09 a failure was only counted
// and the pages were marked PROT anyway: a page left writable never faulted, every later CPU write into it was missed and its textures kept their first upload
// (docs/reference/memory.md "A failed write protection hid CPU writes")
static _Atomic uint64_t g_mp_fail; static _Atomic int g_mp_errno, g_mp_fail_prot; static _Atomic uintptr_t g_mp_fail_a; static _Atomic size_t g_mp_fail_n;
// 0 = done, else the errno. errno is put back as it was: this runs in the page-fault handler too, and the interrupted code may be reading it
static int mp(uintptr_t a, size_t len, int prot) {
    int saved = errno, err = 0;
    uint64_t t = plat_abs_time();
    if (mprotect((void *)a, len, prot)) {
        err = errno ? errno : -1;
        atomic_store(&g_mp_errno, err); atomic_store(&g_mp_fail_a, a); atomic_store(&g_mp_fail_n, len); atomic_store(&g_mp_fail_prot, prot); atomic_fetch_add(&g_mp_fail, 1);
    }
#if defined(__ANDROID__)
    else { void dm_prot_known(uintptr_t a, size_t n, int prot); dm_prot_known(a, len, prot); }   // (vka_mem.c: the placement of pools need not read the protection back)
#endif
    atomic_fetch_add(&g_mp_ticks, plat_abs_time() - t); atomic_fetch_add(&g_mp_calls, 1); atomic_fetch_add(&g_mp_pages, len >> g_shift);
    errno = saved;
    return err;
}
// The generation of a page whose write protection failed: writable and never faulting, so no write to it can be seen. It is above every stamp, so each texture over it counts as
// written at every check (uploaded again, as an untracked texture is) until a later protection of the page succeeds and stamps it
#define GEN_UNPROT UINT64_MAX

static plat_timebase_t g_tb;   // obtained when the first pool is registered (the fault path only multiplies and divides)
static _Atomic int g_busy_red;
// Wait for this page to leave BUSY. Returns 1 = it has left; 0 = waited past the limit (reported red once). Usable in a signal handler: only atomic reads, mach_absolute_time and sched_yield
static int busy_wait(range_t *r, uintptr_t p) {
    uint64_t t0 = 0;
    for (unsigned n = 1; atomic_load(&r->state[p]) == PG_BUSY; n++) {
        if (n & 0x3ff) continue;
        uint64_t now = plat_abs_time(); if (!t0) t0 = now;
        if ((now - t0) * g_tb.numer / g_tb.denom > (uint64_t)BUSY_WAIT_MS * 1000000ull) {
            if (!atomic_exchange(&g_busy_red, 1)) LOG("[RED] dirty-page tracking: page %p stuck 'busy' for over %d ms (the thread changing its protection has not finished), no longer waiting", (void *)(r->base + (p << g_shift)), BUSY_WAIT_MS);
            return 0; }
        sched_yield();
    }
    return 1;
}
static int live_at(int i) { return atomic_load_explicit(&rg(i)->live, memory_order_acquire); }
// The first registered range that holds all of [a, a+len) (used for a texture's tracking / protection / dirty check). The first, not any: host-page rounding can make
// several ranges hold one span, and only the one that was protected has its writes stamped. A scan of Mario Kart World's 5,000 pools per look is a large share of its
// submit thread's time, so each thread keeps its last SPAN_CACHE selections, each with the bounds that made every earlier live range fail that lookup: a hit must keep
// failing them too, so it is the scan's own answer. Registration and retirement bracket their changes with an odd epoch, which drops every thread's cached selections.
// Only descriptors are cached, never page generations or clean/dirty answers (nxnative a2c731e3)
static _Atomic uint64_t g_range_epoch;
typedef struct { range_t *r; uintptr_t base, end, start_ub, end_lb; uint64_t epoch; } span_cache_t;   // start_ub / end_lb: exclusive bounds from the earlier ranges
enum { SPAN_CACHE = 8, SPAN_CACHE_MASK = SPAN_CACHE - 1 };   // a power of two, so the insertion counter wraps
static range_t *find_span(uintptr_t a, size_t len) {
    static _Thread_local span_cache_t sc[SPAN_CACHE]; static _Thread_local unsigned next;
    uintptr_t e = a + len;
    uint64_t ep = atomic_load_explicit(&g_range_epoch, memory_order_acquire);
    if (!(ep & 1))
        for (unsigned k = 0; k < SPAN_CACHE; k++) {   // newest first: lookups come in runs over one pool
            const span_cache_t *c = &sc[(next - 1 - k) & SPAN_CACHE_MASK];
            if (!c->r || c->epoch != ep || a < c->base || e > c->end) continue;
            if (a >= c->start_ub || e <= c->end_lb) continue;   // an earlier range would hold this span
            if (atomic_load_explicit(&g_range_epoch, memory_order_acquire) == ep) return c->r;
        }
    idx_snap_t *s = snap_acquire();
    int n = s->n;
    const idx_ent_t *ev = s->e;
    // Upper bound for base <= a: every containing range lies in [0, hi).
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + ((hi - lo) >> 1);
        if (ev[mid].base <= a) lo = mid + 1;
        else hi = mid;
    }
    range_t *best_r = NULL;
    uintptr_t best_base = 0, best_end = 0;
    int best_slot = INT32_MAX;
    for (int i = lo - 1; i >= 0 && ev[i].max_end >= e; i--) {
        if (ev[i].end < e) continue;
        if (ev[i].slot < best_slot && atomic_load_explicit(&ev[i].r->live, memory_order_acquire)) {
            best_slot = ev[i].slot;
            best_r = ev[i].r;
            best_base = ev[i].base;
            best_end = ev[i].end;
        }
    }
    if (best_r && !(ep & 1)) {
        // Compute tight exclusion bounds from earlier-slot ranges overlapping [best_base, best_end).
        uintptr_t start_ub = UINTPTR_MAX, end_lb = 0;
        int olo = 0, ohi = n;
        while (olo < ohi) {
            int mid = olo + ((ohi - olo) >> 1);
            if (ev[mid].base < best_end) olo = mid + 1;
            else ohi = mid;
        }
        for (int i = olo - 1; i >= 0 && ev[i].max_end > best_base; i--) {
            if (ev[i].end <= best_base || ev[i].slot >= best_slot) continue;
            if (a < ev[i].base) { if (ev[i].base < start_ub) start_ub = ev[i].base; }
            else if (e > ev[i].end) { if (ev[i].end > end_lb) end_lb = ev[i].end; }
        }
        if (atomic_load_explicit(&g_range_epoch, memory_order_acquire) == ep)
            sc[next++ & SPAN_CACHE_MASK] = (span_cache_t){ best_r, best_base, best_end, start_ub, end_lb, ep };
    }
    snap_release(s);
    return best_r;
}
// Pages p..q widened to their blocks, within [rb, re)
static void block_bounds_rng(uintptr_t rb, uintptr_t re, uintptr_t *p, uintptr_t *q) {
    uintptr_t bm = atomic_load_explicit(&g_bmask, memory_order_relaxed);
    uintptr_t a = (rb + (*p << g_shift)) & ~bm, b = (rb + (*q << g_shift)) | bm;
    if (a < rb) a = rb;
    if (b >= re) b = re - 1;
    *p = (a - rb) >> g_shift; *q = (b - rb) >> g_shift;
}
static void block_bounds(const range_t *r, uintptr_t *p, uintptr_t *q) {
    block_bounds_rng(r->base, r->end, p, q);
}
static void set_gen(range_t *r, uintptr_t p, uint64_t gen) {
    _Atomic uint64_t *t = &r->top[p >> GROUP_SHIFT]; uint64_t o = atomic_load(t);
    while (o < gen && !atomic_compare_exchange_weak(t, &o, gen)) {}   // (faults on two pages of a group may finish in either order)
    atomic_store(&r->gen[p], gen);
}
// The first page of p..q written after stamp, or q + 1
int nvn_dirty_groups = 1;   // DM_VK_DIRTY_GROUPS (live, set at each submission: vka_draw.c drv_memo_reset, which defaults to 0); 0: every page's own word is read
static inline uintptr_t first_written(range_t *r, uintptr_t p, uintptr_t q, uint64_t stamp) {
    for (uintptr_t i = p; i <= q;) {
        uintptr_t e = i | (GROUP - 1); if (e > q) e = q;
        if (nvn_dirty_groups && atomic_load(&r->top[i >> GROUP_SHIFT]) <= stamp) { i = e + 1; continue; }
        for (; i <= e; i++) if (atomic_load(&r->gen[i]) > stamp) return i;   // The generation of the last write before upload is <= the stamp; any later write must be > the stamp
    }
    return q + 1;
}
// The last page of p..q written after stamp (caller guarantees at least page p was written after stamp), scanning backward from tail q for immediate O(1) exit on whole-range writes
static inline uintptr_t last_written(range_t *r, uintptr_t p, uintptr_t q, uint64_t stamp) {
    for (uintptr_t i = q; ; ) {
        uintptr_t s = i & ~(uintptr_t)(GROUP - 1);
        if (s < p) s = p;
        if (nvn_dirty_groups && atomic_load(&r->top[i >> GROUP_SHIFT]) <= stamp) {
            if (s == p) return p;
            i = s - 1;
            continue;
        }
        for (uintptr_t k = i; ; k--) {
            if (atomic_load(&r->gen[k]) > stamp) return k;
            if (k == s) break;
        }
        if (s == p) return p;
        i = s - 1;
    }
}
static void stamp_page(range_t *r, uintptr_t p) {
    set_gen(r, p, atomic_fetch_add(&g_now, 1) + 1);
    // Publish completion after the generation: a checker may have cached "clean" using the incremented clock before the generation store. Both fault and host-write paths
    // must invalidate that cached clock, as the page stays writable until the next upload protects it again.
    atomic_fetch_add(&g_now, 1);
}
// Stamp a contiguous run [run, end) of unprotected pages with a single shared generation: 1 pre-bump + per-64-page-group top raise + gen stores + 1 post-bump
// (cuts up to 1,024 global g_now atomic RMWs per fault run down to 2 while preserving the two-step publication invariant verified by t_dirty_race).
static void stamp_run(range_t *r, uintptr_t run, uintptr_t end) {
    if (run >= end) return;
    uint64_t gen = atomic_fetch_add(&g_now, 1) + 1;
    uintptr_t g0 = run >> GROUP_SHIFT, g1 = (end - 1) >> GROUP_SHIFT;
    for (uintptr_t g = g0; g <= g1; g++) {
        _Atomic uint64_t *t = &r->top[g]; uint64_t o = atomic_load(t);
        while (o < gen && !atomic_compare_exchange_weak(t, &o, gen)) {}
    }
    for (uintptr_t k = run; k < end; k++) atomic_store(&r->gen[k], gen);
    atomic_fetch_add(&g_now, 1);
    for (uintptr_t k = run; k < end; k++) atomic_store(&r->state[k], PG_NONE);
}
// The caller has already changed the state from PROT to BUSY. 0 = done; else the errno: the page is still read-only, so it stays PROT (NONE is always writable) and the caller
// reports it as not released (a fault on it then reaches the crash handler, which says what it is, instead of re-executing the write forever)
static int unprotect_page(range_t *r, uintptr_t p) {
    if (mp(r->base + (p << g_shift), g_pg, PROT_READ | PROT_WRITE)) { atomic_store(&r->state[p], PG_PROT); return 1; }
    stamp_page(r, p);
    atomic_store(&r->state[p], PG_NONE);
    return 0;
}
// Unprotect one page of a range: if protected, unprotect and stamp it; if another thread is changing its protection, wait for it to finish and look again -- if the other side was setting read-only, the page is PROT after the wait and still has to be unprotected
// (an unprotect-before-write never reaches the fault handler, so it must be done here). Returns 1 = this page is managed by this module; 0 = it is not, the wait on BUSY timed out, or it could not be made writable
static int release_page(range_t *r, uintptr_t p, _Atomic uint64_t *count) {
    for (;;) {
        uint8_t st = PG_PROT;
        if (atomic_compare_exchange_strong(&r->state[p], &st, PG_BUSY)) { if (unprotect_page(r, p)) return 0; if (count) atomic_fetch_add(count, 1); return 1; }
        if (st != PG_BUSY) return atomic_load(&r->gen[p]) != 0;   // already NONE: just unprotected by another thread (the fault happened before the unprotect) -> re-execute; pages never protected are not ours
        if (!busy_wait(r, p)) return 0;
    }
}
static void release_pages(range_t *r, uintptr_t p, uintptr_t q, _Atomic uint64_t *count);
// A write fault releases the run of protected pages around the faulting page (up to g_frun pages each way, DM_DIRTY_FAULT_RUN_KB, default 1024), in one mprotect, not
// the page alone. Placed GPU memory is mapped by the kernel driver (/dev/kgsl-3d0), and its maps never merge again once split: a page made writable in the middle of a
// read-only stretch left two more maps. Kirby and the Forgotten Land overwrites hundreds of MiB of protected texture storage when it loads an area (60,864 write faults
// in about 10 s, 2026-11-13); page by page that passed vm.max_map_count (65,530) between two looks of the maps budget (vka_mem.c maps_tick, every 5 s), and from then on
// every mmap, mprotect and thread creation in the process failed with ENOMEM: an unprotect failed and the write crashed the game, placed maps failed, MapMemory stopped
// the host, Java could not start a thread. A whole run is one protection call's stretch (one texture's pages, nvn_dirty_protect), so releasing it splits nothing; the
// cap bounds what a write next to many textures stamps. The textures over the run upload again at their next use, as the pages the game is overwriting would anyway
static uintptr_t g_frun = 256;
static void fault_run_rng(range_t *r, uintptr_t rb, uintptr_t re, uintptr_t *p, uintptr_t *q) {
    size_t np = (re - rb) >> g_shift; uintptr_t s = *p, e = *q;
    while (s > 0 && *p - s < g_frun && atomic_load(&r->state[s - 1]) == PG_PROT) s--;
    while (e + 1 < np && e - *q < g_frun && atomic_load(&r->state[e + 1]) == PG_PROT) e++;
    *p = s; *q = e;
}
static int on_fault(void *addr, int is_write, void *uc) {
    (void)uc;
    if (!is_write) return 0;
    uintptr_t a = (uintptr_t)addr; int ours = 0;
    idx_snap_t *s = snap_acquire();
    const idx_ent_t *ev = s->e;
    int lo = 0, hi = s->n;
    while (lo < hi) {
        int mid = lo + ((hi - lo) >> 1);
        if (ev[mid].base <= a) lo = mid + 1;
        else hi = mid;
    }
    for (int i = lo - 1; i >= 0 && ev[i].max_end > a; i--) {   // Every range sharing the page must be released: releasing only one leaves the other range's state at "protected", and later writes no longer fault and are missed
        if (ev[i].end <= a) continue;
        range_t *r = ev[i].r;
        if (!atomic_load_explicit(&r->live, memory_order_acquire)) continue;
        uintptr_t rb = ev[i].base, re = ev[i].end;
        uintptr_t f = (a - rb) >> g_shift, p = f, q = f;
        if (atomic_load(&r->state[f]) == PG_PROT) {   // (a page this range never protected releases nothing around it)
            if (g_bmask) block_bounds_rng(rb, re, &p, &q);
            fault_run_rng(r, rb, re, &p, &q);
            release_pages(r, p, q, &g_faults);   // (the faulting page among them, in one mprotect with its run)
        }
        ours |= release_page(r, f, &g_faults);   // its state now: NONE (released above or by another thread) claims it; still PROT tries the page alone
    }
    snap_release(s);
    return ours;
}
// Unprotect pages p..q of a range with one mprotect per run of protected pages (a host write over a whole texture, e.g. WriteTexels, used to make one system call per 16 KB page:
// Link's Awakening, about 275 a frame). Pages another thread is changing are handled one by one after the run so far is finished, so no BUSY page is held while waiting
static void release_pages(range_t *r, uintptr_t p, uintptr_t q, _Atomic uint64_t *count) {
    uintptr_t run = 0; int open = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_PROT; int took = i <= q && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took) { if (!open) { run = i; open = 1; } continue; }
        if (open) {
            if (mp(r->base + (run << g_shift), (i - run) << g_shift, PROT_READ | PROT_WRITE)) {
                // Linux changes protection mapping by mapping, so part of the run may have become writable: page by page, each page's state as it ends up
                for (uintptr_t k = run; k < i; k++) {
                    if (mp(r->base + (k << g_shift), g_pg, PROT_READ | PROT_WRITE)) { atomic_store(&r->state[k], PG_PROT); continue; }   // still read-only: the write faults and is reported
                    stamp_page(r, k); atomic_store(&r->state[k], PG_NONE); if (count) atomic_fetch_add(count, 1);
                }
            } else {
                stamp_run(r, run, i);
                if (count) atomic_fetch_add(count, i - run);
            }
            open = 0;
        }
        if (i <= q && st == PG_BUSY) release_page(r, i, count);   // another thread is changing it: wait, then unprotect it if it ended up protected
    }
}
static void prep_write(void *addr, size_t len) {
    if (!len) return;
    uintptr_t a = (uintptr_t)addr, e = a + len;
    idx_snap_t *s = snap_acquire();
    const idx_ent_t *ev = s->e;
    int lo = 0, hi = s->n;
    while (lo < hi) {
        int mid = lo + ((hi - lo) >> 1);
        if (ev[mid].base < e) lo = mid + 1;
        else hi = mid;
    }
    for (int i = lo - 1; i >= 0 && ev[i].max_end > a; i--) {
        if (ev[i].end <= a) continue;
        range_t *r = ev[i].r;
        if (!atomic_load_explicit(&r->live, memory_order_acquire)) continue;
        uintptr_t rb = ev[i].base, re = ev[i].end;
        uintptr_t rlo = a > rb ? a : rb, rhi = e < re ? e : re;
        uintptr_t p = (rlo - rb) >> g_shift, q = (rhi - 1 - rb) >> g_shift;
        if (g_bmask) block_bounds_rng(rb, re, &p, &q);
        release_pages(r, p, q, &g_preps);
    }
    snap_release(s);
}

// For the crash report (a write fault no hook claimed): every range, live or retired, that covers the address, with the page's state, generation and whether it was ever
// protected. A read-only page that no live range holds as PROT is a protection nobody owns (Kirby, 2026-11-13: writes into placed pool memory left r--s)
static void explain(void *addr) {
    uintptr_t a = (uintptr_t)addr; int n = atomic_load(&g_nr), k = 0;
    for (int i = 0; i < n; i++) {
        range_t *r = rg(i);
        if (a < r->base || a >= r->end) continue;
        uintptr_t p = (a - r->base) >> g_shift; uint64_t g = r->gen ? atomic_load(&r->gen[p]) : 0;
        fprintf(stderr, "[dm] fault dirty: range %d %s pool %#lx (%#lx-%#lx): page state %d (0 none, 1 protected, 2 busy), generation %llu (clock %llu), ever protected %d\n",
                i, live_at(i) ? "live" : "retired", (unsigned long)r->mem, (unsigned long)r->base, (unsigned long)r->end, r->state ? atomic_load(&r->state[p]) : -1,
                (unsigned long long)g, (unsigned long long)atomic_load(&g_now), r->ever ? r->ever[p] : -1);
        if (++k >= 8) break;
    }
    fprintf(stderr, "[dm] fault dirty: %d ranges cover it; blocks of %zu KiB; mprotect failures %llu, the last errno %d (%s) on %#lx+%#zx to prot %d\n", k, g_bmask ? (size_t)(g_bmask + 1) >> 10 : 0,
            (unsigned long long)atomic_load(&g_mp_fail), atomic_load(&g_mp_errno), strerror(atomic_load(&g_mp_errno) > 0 ? atomic_load(&g_mp_errno) : 0),
            (unsigned long)atomic_load(&g_mp_fail_a), atomic_load(&g_mp_fail_n), atomic_load(&g_mp_fail_prot));
}
// Page geometry, the timebase and the hooks (page fault, host pre-write, crash explanation) are set when the host loads, on one thread before main: every pool registration,
// fault and host pre-write sees them complete. They were set by the first nvn_dirty_add_range behind a plain flag, published before the geometry and the hooks and with no lock:
// a pool registered on another thread at that moment could get zero geometry or return before the hooks existed, and a host write into guest memory (hle_fs.c reading a file on a
// game thread) read crash.c's hook table while it grew (upstream PR #2225). With no pool registered the hooks scan an empty table, so a game that never makes one pays nothing for them
__attribute__((constructor)) static void dirty_init(void) {
    g_pg = (uintptr_t)getpagesize(); g_shift = __builtin_ctzl(g_pg); plat_timebase(&g_tb);
    dm_fault_explain_register(explain); dm_fault_hook_register(on_fault); dm_guest_write_prep_register(prep_write);
}
// The switches are read at the first registration, not at load: the launcher's settings may reach the environment after the host library is loaded
static void dirty_env(void) {
    const char *e = getenv("DM_DIRTY_BLOCK_KB"); size_t kb = e ? strtoul(e, NULL, 0) : DIRTY_BLOCK_KB; size_t b = kb << 10;   // a power of two of at least a page, else by the page
    g_bwant = b > g_pg && !(b & (b - 1)) ? b - 1 : 0;
    e = getenv("DM_DIRTY_BLOCK_AT"); g_block_at = e ? strtoull(e, NULL, 0) : 8192;
    if (!g_block_at) g_bmask = g_bwant;
    e = getenv("DM_DIRTY_FAULT_RUN_KB"); { size_t kb2 = e ? strtoul(e, NULL, 0) : 1024; g_frun = (kb2 << 10) >> g_shift; }
    e = getenv("DM_DIRTY_HOLD_RANGE"); g_hold_range = !e || atoi(e);
}
void nvn_dirty_add_range(const void *mem, size_t size) {
    static pthread_once_t env_once = PTHREAD_ONCE_INIT;
    pthread_once(&env_once, dirty_env);   // before the range is published (the release store of live), so a fault in it sees the block settings
    atomic_fetch_add(&g_adds_total, 1);
    pthread_mutex_lock(&g_slot_mu);
    uintptr_t base = (uintptr_t)mem & ~(g_pg - 1), end = ((uintptr_t)mem + size + g_pg - 1) & ~(g_pg - 1);
    while (held_overlaps(base, end)) pthread_cond_wait(&g_held_cv, &g_slot_mu);
    int n = atomic_load(&g_nr);
    int slot = -1;
    for (int i = g_free_min; i < n; i++) if (!live_at(i)) { slot = i; break; }
    if (slot < 0) {
        if (n >= MAX_RANGE) {
            int expected = 0;
            if (atomic_compare_exchange_strong(&g_overflow_logged, &expected, 1)) LOG("[RED] dirty-page tracking ranges are full (%d), pool %p not tracked", MAX_RANGE, mem);
            pthread_mutex_unlock(&g_slot_mu); return;
        }
        slot = n;
        if (!atomic_load_explicit(&g_blk[n >> BLK_SHIFT], memory_order_acquire)) {   // published before g_nr counts the slot (the scans read g_nr first)
            range_t *b = calloc(BLK, sizeof *b); if (!b) die("dirty-page tracking range table allocation failed (block %d)", n >> BLK_SHIFT);
            atomic_store_explicit(&g_blk[n >> BLK_SHIFT], b, memory_order_release);
        }
    }
    g_free_min = slot + 1;
    atomic_fetch_add(&g_range_epoch, 1);   // odd while the registry changes: find_span's cached selections are dropped
    { int lv = atomic_fetch_add(&g_live, 1) + 1, pk = atomic_load(&g_live_peak); while (lv > pk && !atomic_compare_exchange_weak(&g_live_peak, &pk, lv)) {} }
    range_t *r = rg(slot);
    size_t np = (end - base) >> g_shift;
    _Atomic uint8_t *state = r->state;
    _Atomic uint64_t *gen = r->gen, *top = r->top;
    size_t ng = (np + GROUP - 1) >> GROUP_SHIFT;
    uint8_t *ever = r->ever;
    if (r->cap < np) {
        state = calloc(np, 1); gen = calloc(np, sizeof *gen); ever = calloc(np, 1); top = calloc(ng, sizeof *top);
        if (!state || !gen || !ever || !top) die("dirty-page table allocation failed (%zu pages)", np);
        // The old array is not freed: the signal handler may still have a very brief stale reader; leak = 9 bytes per page.
        r->cap = np;
    } else {
        memset((void *)state, 0, np); memset((void *)gen, 0, np * sizeof *gen); memset(ever, 0, np); memset((void *)top, 0, ng * sizeof *top);
    }
    r->base = base; r->end = end; r->mem = (uintptr_t)mem; r->state = state; r->gen = gen; r->top = top; r->ever = ever; atomic_store(&r->red, 0);
    atomic_store_explicit(&r->born, atomic_fetch_add(&g_now, 1) + 1, memory_order_relaxed); atomic_fetch_add(&g_now, 1);   // published by the release store of live below; stamps taken from now on are past it
    if (slot == n) atomic_store(&g_nr, n + 1);
    atomic_store_explicit(&r->live, 1, memory_order_release);
    idx_publish_insert_locked(r, slot);
    atomic_fetch_add(&g_range_epoch, 1);
    pthread_mutex_unlock(&g_slot_mu);
}
// Pool destruction: first restore still-protected pages to writable (the pool memory may be reused for something else once returned to the game), then mark invalid
void nvn_dirty_remove_range(const void *mem) {
    pthread_mutex_lock(&g_slot_mu);
    uintptr_t m = (uintptr_t)mem, b = m & ~(g_pg - 1);
    range_t *r;
    int slot = -1;
    for (;;) {
        r = NULL; slot = -1;
        int cur_idx = (int)(atomic_load_explicit(&g_idx_pub, memory_order_relaxed) >> 48);
        const idx_snap_t *cur = &g_snaps[cur_idx];
        int lo = 0, hi = cur->n;
        while (lo < hi) {
            int mid = lo + ((hi - lo) >> 1);
            if (cur->e[mid].base < b) lo = mid + 1;
            else hi = mid;
        }
        for (int i = lo; i < cur->n && cur->e[i].base == b; i++) {
            if (cur->e[i].r->mem == m) { r = cur->e[i].r; slot = cur->e[i].slot; break; }   // Match by the pool's exact start: an adjacent pool sharing a page may have the same rounded base
        }
        if (!r || !held_overlaps(r->base, r->end)) break;
        pthread_cond_wait(&g_held_cv, &g_slot_mu);   // a swap of its pages: the slot may be another range's afterwards, so look again
    }
    if (r) {
        uintptr_t rb = r->base;
        atomic_fetch_add(&g_range_epoch, 1);
        prep_write((void *)rb, r->end - rb);
        atomic_store_explicit(&r->live, 0, memory_order_release);
        idx_publish_remove_locked(rb, slot);
        if (slot < g_free_min) g_free_min = slot;
        atomic_fetch_sub(&g_live, 1);
        atomic_fetch_add(&g_range_epoch, 1);
    }
    pthread_mutex_unlock(&g_slot_mu);
}
int nvn_dirty_tracked(const void *addr, size_t len) {
    return find_span((uintptr_t)addr, len) != NULL;
}
// The tracked range holding [addr, addr+len), as a handle a caller keeps (packaged textures: the scan over every range ran twice per texture lookup). NULL = untracked
const void *nvn_dirty_span(const void *addr, size_t len) { return len ? find_span((uintptr_t)addr, len) : NULL; }
// Set read-only: mark the pages BUSY first and mark them PROT only after mprotect has landed (for the order and the invariant see the state notes at the top of the file)
void nvn_dirty_protect(const void *addr, size_t len) {
    // Keep this descriptor live through the last mprotect. Retirement restores
    // RW under this same mutex; it must not finish between lookup and PG_BUSY.
    uint64_t t0 = 0;
    if (pthread_mutex_trylock(&g_slot_mu)) { t0 = plat_abs_time(); pthread_mutex_lock(&g_slot_mu); }
    range_t *r; uintptr_t a = (uintptr_t)addr, p = 0, q = 0;
    for (;;) {
        r = len ? find_span(a, len) : NULL;
        if (!r) break;
        p = (a - r->base) >> g_shift; q = (a + len - 1 - r->base) >> g_shift;
        if (g_bmask) block_bounds(r, &p, &q);
        if (!held_overlaps(r->base + (p << g_shift), r->base + ((q + 1) << g_shift))) break;
        if (!t0) t0 = plat_abs_time();
        pthread_cond_wait(&g_held_cv, &g_slot_mu);   // a swap of these pages: afterwards the range may be gone, so look it up again
    }
    if (t0) atomic_fetch_add(&g_prot_wait, plat_abs_time() - t0);
    if (!r) { pthread_mutex_unlock(&g_slot_mu); return; }
    // Consecutive pages are merged into one mprotect (per-page calls reach thousands per frame on the first upload of large textures; character select page startup frame 5: 4888 calls).
    // Pages already PROT / BUSY break the consecutive run: do not protect again, and do not touch pages another thread is changing.
    // A BUSY page is waited out (the run so far is protected first, so none of ours is BUSY meanwhile) and looked at again: an unprotect in progress leaves the page writable
    // with a generation the caller's stamp may cover, so skipped, its later writes never faulted and the texture stayed stale (MacNativeGames a166602)
    // A run whose mprotect fails is not protected (vm.max_map_count reached: ENOMEM; see the note at mp). Linux may have made part of it read-only before failing, so the run is
    // made writable again, and its pages stay NONE with GEN_UNPROT: the textures over them count as written at every check instead of keeping their first upload. The clock
    // moves, so the next check runs (vka_tex_prepare scans only when it moved). A page that cannot be made writable again either stays PROT (GEN_UNPROT too): NONE would
    // break the invariant, and its first write faults into unprotect_page. A later protection of such a page that succeeds stamps it (one more upload, then tracked as any
    // other). The failure is logged once per range, after the mutex is let go (a log line takes stderr's lock)
    uintptr_t run = 0, fa = 0; size_t fn = 0; int open = 0, fresh = 0, nfail = 0, ferr = 0, nstuck = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_NONE;
        int took = i <= q && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took && !r->ever[i]) { r->ever[i] = 1; if (!fresh) { fresh = 1; if (++g_ever == g_block_at && g_bwant && g_bmask != g_bwant) { g_bmask = g_bwant; LOGQ(mem, "dirty-page tracking: %llu regions protected so far, from now on in blocks of %zu KiB", (unsigned long long)g_ever, (size_t)((g_bwant + 1) >> 10)); } } }
        else fresh = 0;
        if (took && !open) { run = i; open = 1; }
        if (!took && open) {
            uintptr_t ra = r->base + (run << g_shift); size_t rn = (i - run) << g_shift; int err = mp(ra, rn, PROT_READ);
            if (!err) { for (uintptr_t k = run; k < i; k++) { if (atomic_load(&r->gen[k]) == GEN_UNPROT) stamp_page(r, k); atomic_store(&r->state[k], PG_PROT); } }
            else {
                int rerr = mp(ra, rn, PROT_READ | PROT_WRITE);
                for (uintptr_t k = run; k < i; k++) {
                    int w = !rerr || !mp(r->base + (k << g_shift), g_pg, PROT_READ | PROT_WRITE);
                    set_gen(r, k, GEN_UNPROT); atomic_store(&r->state[k], w ? PG_NONE : PG_PROT); nstuck += !w;
                }
                atomic_fetch_add(&g_now, 1);
                if (!nfail++) { fa = ra; fn = rn; ferr = err; }
            }
            open = 0;
        }
        if (!took && i <= q && st == PG_BUSY && busy_wait(r, i)) i--;   // this page again
    }
    int red = nfail && !atomic_exchange(&r->red, 1); uintptr_t rb = r->base, re = r->end, rm = r->mem;
    pthread_mutex_unlock(&g_slot_mu);
    if (red) {
        long maps = -1, maxc = -1;
#if defined(__linux__)
        {   // the process's mappings and their limit: each protection splits a mapping, and past vm.max_map_count mprotect answers ENOMEM
            FILE *f = fopen("/proc/self/maps", "re"); if (f) { int c; maps = 0; while ((c = getc(f)) != EOF) maps += c == '\n'; fclose(f); }
            f = fopen("/proc/sys/vm/max_map_count", "re"); if (f) { if (fscanf(f, "%ld", &maxc) != 1) maxc = -1; fclose(f); }
        }
#endif
        LOG("[RED] dirty-page tracking: mprotect(read-only) of %#lx+%#zx failed (errno %d: %s; %d runs in this call, %llu mprotect failures so far) in pool %#lx (range %#lx-%#lx); "
            "process mappings %ld, vm.max_map_count %ld: those pages stay writable and their textures upload again at every check%s",
            (unsigned long)fa, fn, ferr, strerror(ferr > 0 ? ferr : 0), nfail, (unsigned long long)atomic_load(&g_mp_fail), (unsigned long)rm, (unsigned long)rb, (unsigned long)re, maps, maxc,
            nstuck ? "; some could not be made writable again and stay protected (their first write faults and unprotects them)" : "");
    }
}
// A swap of guest pages under the tracker (the Vulkan replay placing a pool whose textures it already tracks, vka_mem.c place): the swap reads the range's protections,
// copies the pages and puts the protections back on the new ones, so a page this module protected or unprotected meanwhile would come out with the wrong protection for
// its state (read-only and NONE: a writer spins forever; writable and PROT: its writes are missed). So the swap holds its range (nvn_dirty_hold): every protected page of it is
// released first, as a host write would (stamped: its textures upload again), and nvn_dirty_protect, a registration and a retirement that touch a page of it wait until the
// swap ends. With no page of the range protected, the fault and pre-write paths change nothing there. Other ranges go on: until 2026-12-23 the swap kept g_slot_mu, so a new
// texture anywhere waited for it on the replay thread (DM_DIRTY_HOLD_RANGE=0 does that still). The holder must not wait for anything that waits on nvn_dirty_protect's callers,
// and ends its hold on the thread that took it
// Coarser blocks from now on (the Vulkan replay's memory maps budget, vka_mem.c maps_tick): a power of two of at least a page; the block size only grows. Blocks start at
// once whatever DM_DIRTY_BLOCK_AT says. A boundary of the coarser block is also one of every finer block, so no split made before lies where the new blocks would not
// have made one: from here on new splits land only on the coarse boundaries. Pages already protected stay as they are; the next protection or release of a block takes
// the whole coarse block. Returns the block size in force (0 = by the page: the tracker has not started)
size_t nvn_dirty_block_at_least(size_t bytes) {
    pthread_mutex_lock(&g_slot_mu);
    size_t cur = g_bmask ? (size_t)g_bmask + 1 : 0;
    if (g_pg && bytes > cur && bytes > g_pg && !(bytes & (bytes - 1))) {
        g_bwant = bytes - 1; atomic_store(&g_bmask, (uintptr_t)(bytes - 1)); cur = bytes;
        LOGQ(mem, "dirty-page tracking: in blocks of %zu KiB from now on (%llu regions protected so far)", bytes >> 10, (unsigned long long)g_ever);
    }
    pthread_mutex_unlock(&g_slot_mu);
    return cur;
}
size_t nvn_dirty_block_bytes(void) { uintptr_t m = atomic_load(&g_bmask); return m ? (size_t)m + 1 : 0; }
// The caller holds g_slot_mu: it is let go, and [lo, hi) stays with this thread until its unhold
static void hold_pin(uintptr_t lo, uintptr_t hi) {
    int k = 0;
    while (g_held[k].hi) k++;   // (held_wait_free left one free)
    g_held[k].lo = lo; g_held[k].hi = hi; t_held = k + 1;
    pthread_mutex_unlock(&g_slot_mu);
}
// Waits until no other swap holds a page of [lo, hi) and a slot is free
static void held_wait_free(uintptr_t lo, uintptr_t hi) {
    for (;;) {
        int k = 0;
        while (k < MAX_HELD && g_held[k].hi) k++;
        if (k < MAX_HELD && !held_overlaps(lo, hi)) return;
        pthread_cond_wait(&g_held_cv, &g_slot_mu);
    }
}
void nvn_dirty_hold(const void *addr, size_t len) {
    uintptr_t lo = (uintptr_t)addr & ~(g_pg - 1), hi = ((uintptr_t)addr + len + g_pg - 1) & ~(g_pg - 1);
    pthread_mutex_lock(&g_slot_mu);
    held_wait_free(lo, hi);
    prep_write((void *)addr, len);
    if (g_hold_range) hold_pin(lo, hi);
}
void nvn_dirty_unhold(void) {
    if (t_held) {
        pthread_mutex_lock(&g_slot_mu);
        g_held[t_held - 1].lo = g_held[t_held - 1].hi = 0; t_held = 0;
        pthread_cond_broadcast(&g_held_cv);
    }
    pthread_mutex_unlock(&g_slot_mu);
}
#if defined(__ANDROID__)
// The give-back worker's hold. Detached segments normally have no live tracked range: that fact is pinned for the range (nvn_dirty_add_range waits), whatever the switch says.
// 1 = untracked; 0 = a shared fringe: its pages were released and the hold is a placement's
int nvn_dirty_give_hold(const void *addr, size_t len) {
    uintptr_t lo = (uintptr_t)addr & ~(g_pg - 1), hi = ((uintptr_t)addr + len + g_pg - 1) & ~(g_pg - 1);
    int tracked = 0;
    pthread_mutex_lock(&g_slot_mu);
    held_wait_free(lo, hi);
    {
        int cur_idx = (int)(atomic_load_explicit(&g_idx_pub, memory_order_relaxed) >> 48);
        const idx_snap_t *cur = &g_snaps[cur_idx];
        int l = 0, h = cur->n;
        while (l < h) {
            int mid = l + ((h - l) >> 1);
            if (cur->e[mid].base < hi) l = mid + 1;
            else h = mid;
        }
        for (int i = l - 1; i >= 0 && cur->e[i].max_end > lo && !tracked; i--)
            if (cur->e[i].end > lo) tracked = 1;
    }
    if (tracked) prep_write((void *)addr, len);
    if (!tracked || g_hold_range) hold_pin(lo, hi);
    return !tracked;
}
void nvn_dirty_give_unhold(int untracked) { (void)untracked; nvn_dirty_unhold(); }
#endif
void nvn_dirty_release_all(void) {
    pthread_mutex_lock(&g_slot_mu);
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) {
        if (!live_at(i)) continue;
        range_t *r = rg(i);
        size_t np = (r->end - r->base) >> g_shift;
        if (np > 0) release_pages(r, 0, np - 1, NULL);
    }
    pthread_mutex_unlock(&g_slot_mu);
}
uint64_t nvn_dirty_now(void) { return atomic_load(&g_now); }
int nvn_dirty_since_span(const void *span, const void *addr, size_t len, uint64_t stamp) {
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a0 = (uintptr_t)addr;   // the kept handle still holds the span (a slot reused by another pool over the same memory holds it too, and a stamp older than that pool's registration then counts as written: born): no scan
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a0 < r->base || a0 + len > r->end) r = find_span(a0, len);
    if (!r) return 1;   // When untracked, conservatively treat as dirty: better to upload more than to show stale content
    if (stamp < atomic_load_explicit(&r->born, memory_order_relaxed)) return 1;   // checked before this pool was registered over the memory: what was written there in between left no generation (born)
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    return first_written(r, p, q, stamp) <= q;
}
// The written part of [addr, addr+len) since stamp, by pages: [*lo, *hi) as offsets from addr (clipped to the span). 0 = nothing written; untracked = all of it
int nvn_dirty_bounds_since(const void *span, const void *addr, size_t len, uint64_t stamp, size_t *lo, size_t *hi) {
    *lo = 0; *hi = len;
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a = (uintptr_t)addr;
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a < r->base || a + len > r->end) r = find_span(a, len);
    if (!r) return 1;
    if (stamp < atomic_load_explicit(&r->born, memory_order_relaxed)) return 1;   // all of it: checked before this pool was registered over the memory (born)
    uintptr_t p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift, f = first_written(r, p, q, stamp);
    if (f > q) return 0;
    uintptr_t l = last_written(r, f, q, stamp);
    uintptr_t b0 = r->base + (f << g_shift), b1 = r->base + ((l + 1) << g_shift);
    *lo = b0 > a ? b0 - a : 0; *hi = b1 - a < len ? b1 - a : len;
    return 1;
}
void nvn_dirty_debug(const void *span, const void *addr, size_t len, uint64_t stamp, char *out, size_t n) {   // diagnostics (DM_VK_NANSCAN): the kept range, the range now, page states and generations
    range_t *k = (range_t *)span, *r = find_span((uintptr_t)addr, len);
    int live = k && atomic_load(&k->live), np = 0, nn = 0, nb = 0, nl = 0; uint64_t mg = 0;
    if (r) { uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
        for (uintptr_t i = p; i <= q; i++) { uint8_t st = atomic_load(&r->state[i]); np += st == PG_PROT; nn += st == PG_NONE; nb += st == PG_BUSY; uint64_t g = atomic_load(&r->gen[i]); if (g > mg) mg = g; nl++; } }
    int nu = 0; if (r) { uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift; for (uintptr_t i = p; i <= q; i++) nu += atomic_load(&r->gen[i]) == GEN_UNPROT; }
    size_t o0 = (size_t)snprintf(out, n, "mprotect failures %llu (errno %d, last %#lx+%#zx prot %d); %d pages whose protection failed; ", (unsigned long long)atomic_load(&g_mp_fail), atomic_load(&g_mp_errno),
                                 (unsigned long)atomic_load(&g_mp_fail_a), (size_t)atomic_load(&g_mp_fail_n), atomic_load(&g_mp_fail_prot), nu);
    if (o0 >= n) return;
    out += o0; n -= o0;
    snprintf(out, n, "kept range %p (%s, %#lx-%#lx), range now %p (%#lx-%#lx, base mem %#lx); %d pages: %d protected, %d writable, %d busy; newest page generation %llu, stamp %llu, clock %llu",
             span, live ? "live" : "dead", k ? (unsigned long)k->base : 0ul, k ? (unsigned long)k->end : 0ul, (void *)r, r ? (unsigned long)r->base : 0ul, r ? (unsigned long)r->end : 0ul, r ? (unsigned long)r->mem : 0ul,
             nl, np, nn, nb, (unsigned long long)mg, (unsigned long long)stamp, (unsigned long long)atomic_load(&g_now));
}
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp) { return nvn_dirty_since_span(NULL, addr, len, stamp); }
void nvn_dirty_slot_stats(int *live, int *used_slots, uint64_t *adds_total) {
    int n = atomic_load(&g_nr), active = 0;
    for (int i = 0; i < n; i++) active += live_at(i) != 0;
    *live = active; *used_slots = n; *adds_total = atomic_load(&g_adds_total);
}
void nvn_dirty_stats(uint64_t *faults, uint64_t *preps) { *faults = atomic_load(&g_faults); *preps = atomic_load(&g_preps); }
uint64_t nvn_dirty_protect_wait_ns(void) { return atomic_load(&g_prot_wait) * g_tb.numer / g_tb.denom; }
void nvn_dirty_mp_fail(uint64_t *fails, int *err) { *fails = atomic_load(&g_mp_fail); *err = atomic_load(&g_mp_errno); }
void nvn_dirty_mp_stats(uint64_t *calls, uint64_t *pages, uint64_t *ns) {
    static plat_timebase_t tb; if (!tb.denom) plat_timebase(&tb);
    *calls = atomic_load(&g_mp_calls); *pages = atomic_load(&g_mp_pages); *ns = atomic_load(&g_mp_ticks) * tb.numer / tb.denom;
}
