// Guest memory, one part: page protection and mappings changed while the game's threads run (swaps), and the threads that meet a page in between
#if defined(__ANDROID__)
#include "vka_mem_parts.h"

// ---------- Swaps and the threads that meet them ----------
// The range being swapped (lo < hi while one runs) and the last few finished ones with their end times. Read in the fault handler: atomics, clock_gettime and sched_yield only.
// A fault taken during a swap can reach the hook just after the swap ended; a fault in a range that finished less than RECENT_NS ago is retried. The cost of a wrong claim
// (a page another hook owns, a real bad access) is at most RECENT_NS of retrying before that hook or the crash report sees it
enum { NRECENT = 8 };
static const uint64_t RECENT_NS = 50000000ull;
_Atomic uintptr_t g_sw_lo, g_sw_hi;
static struct { _Atomic uintptr_t lo, hi; _Atomic uint64_t end; } g_recent[NRECENT];
static _Atomic unsigned g_nrecent;
static pthread_mutex_t g_swmu = PTHREAD_MUTEX_INITIALIZER;   // one swap at a time
static _Atomic long g_sw_owner;   // the thread that runs the swap (gettid), 0 when none
// A fault the swap's own thread takes in its range is not a writer to hold back: nothing would end the swap, and the thread (with g_pl, the dirty tracker's hold and the swap's
// lock) would spin here for ever while every other thread that needs them stops too. It goes to the next hook and, unhandled, is a crash with a backtrace
static int swap_fault(void *addr, int is_write, void *uc) {
    (void)is_write; (void)uc; uintptr_t a = (uintptr_t)addr;
    if (in_swap(a, a + 1)) { if (atomic_load(&g_sw_owner) == (long)gettid()) return 0; while (in_swap(a, a + 1)) sched_yield(); return 1; }
    uint64_t t = mono_ns();
    for (int i = 0; i < NRECENT; i++) { uint64_t e = atomic_load(&g_recent[i].end); if (e && t - e < RECENT_NS && a >= atomic_load(&g_recent[i].lo) && a < atomic_load(&g_recent[i].hi)) return 1; }
    return 0;
}
void swap_prep(void *addr, size_t len) { uintptr_t a = (uintptr_t)addr; if (atomic_load(&g_sw_owner) == (long)gettid()) return; while (len && in_swap(a, a + len)) sched_yield(); }
static uint64_t g_sw_reads;   // g_snap_reads at the swap's start (under g_swmu)
static void swap_nomark_begin(void);
// The swap's hooks go in before nvn_dirty's (hooks run in the order they were registered): mtl_pool_add registers them, and hle_nvn.c tracks a pool only after mtl_pool_add.
// A pool is no longer placed at mtl_pool_add (DM_VK_PLACE_LAZY), so the first swap can come long after the tracker's hooks
// The last swaps for the crash report (fault_explain): range, end time and the function that ran it (under g_swmu; read without a lock by the crash report only)
enum { NHIST = 64 };
static struct { uintptr_t lo, hi; uint64_t end; void *by; } g_swhist[NHIST];
static unsigned g_nswhist;
static void *g_sw_by;
static void fault_explain(void *addr);
static _Atomic int g_give_async;
int give_async(void) { return atomic_load_explicit(&g_give_async, memory_order_relaxed); }
static void swap_hooks_once(void) {
    int async = vka_ok() && V.fd_alias && VKA_ENV("DM_VK_UNPLACE_ASYNC", V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
    dm_fault_hook_register(swap_fault);
    dm_guest_write_prep_register(async ? give_prep : swap_prep);
    dm_fault_explain_register(fault_explain);
    atomic_store_explicit(&g_give_async, async, memory_order_relaxed);
}
void swap_hooks(void) { static pthread_once_t o = PTHREAD_ONCE_INIT; pthread_once(&o, swap_hooks_once); }   // (every caller returns after they are in)
__attribute__((noinline)) void swap_begin(uintptr_t lo, uintptr_t hi) {
    swap_hooks();
    pthread_mutex_lock(&g_swmu); atomic_store(&g_sw_hi, 0); atomic_store(&g_sw_lo, lo); atomic_store(&g_sw_owner, (long)gettid()); atomic_store(&g_sw_hi, hi);
    g_sw_by = __builtin_return_address(0);
    swap_nomark_begin();
}
static void swap_nomark_end(uintptr_t lo, uintptr_t hi, int exact);
void swap_end_ok(int exact) { swap_nomark_end(atomic_load(&g_sw_lo), atomic_load(&g_sw_hi), exact); }
void swap_end(void) {
    unsigned k = atomic_fetch_add(&g_nrecent, 1) % NRECENT;
    atomic_store(&g_recent[k].end, 0); atomic_store(&g_recent[k].lo, atomic_load(&g_sw_lo)); atomic_store(&g_recent[k].hi, atomic_load(&g_sw_hi)); atomic_store(&g_recent[k].end, mono_ns());
    { unsigned h = g_nswhist++ % NHIST; g_swhist[h].lo = atomic_load(&g_sw_lo); g_swhist[h].hi = atomic_load(&g_sw_hi); g_swhist[h].end = mono_ns(); g_swhist[h].by = g_sw_by; }
    atomic_store(&g_sw_hi, 0); atomic_store(&g_sw_lo, 0); atomic_store(&g_sw_owner, 0);
    pthread_mutex_unlock(&g_swmu);
}
// A kernel page report gives a GPU address. The table is sorted by guest address and bda includes the segment's head.
// Only a snapshot at reset. The driver may hold a queue lock here, so never wait for a writer.
const char *vka_mem_gpu_range(uint64_t addr, char *out, size_t n) {
    if (pthread_rwlock_tryrdlock(&g_rw)) return ", placed ranges busy";
    uint64_t gap = UINT64_MAX, base = 0, bytes = 0, guest = 0;
    int known = 0, raw = 0;
    for (int i = 0; i < g_nsg; i++) {
        const seg_t *s = &g_sg[i];
        if (s->lo <= addr && addr < s->hi) raw = 1;
        if (!s->bda) continue;
        known++;
        uint64_t size = s->hi - s->lo, off = addr - s->bda;
        uint64_t distance = addr < s->bda ? s->bda - addr : off < size ? 0 : off - size + 1;
        if (distance < gap) { gap = distance; base = s->bda; bytes = size; guest = s->lo; }
        if (!gap) break;
    }
    pthread_rwlock_unlock(&g_rw);
    if (!known) return ", no live placed GPU addresses";
    if (!gap) snprintf(out, n, ", in live placed GPU range %#llx+%#llx, guest %#llx", (unsigned long long)base, (unsigned long long)bytes, (unsigned long long)(guest + (addr - base)));
    else snprintf(out, n, ", outside %d live placed GPU ranges, nearest %#llx+%#llx%s", known, (unsigned long long)base, (unsigned long long)bytes, raw ? ", matches a guest range" : "");
    return out;
}
// For the crash report: the placed segment holding the address, and the recorded swaps over it (newest first), each with the function that ran it as an offset in this
// library (llvm-addr2line on libnxhost.so names it). Read without locks: the process is ending
static void fault_explain(void *addr) {
    uintptr_t a = (uintptr_t)addr; int k = sg_find(a);
    if (k >= 0 && a < g_sg[k].hi) fprintf(stderr, "[dm] fault placed: segment %#lx-%#lx (%.1f MiB), %d references%s; %d segments\n", (unsigned long)g_sg[k].lo, (unsigned long)g_sg[k].hi,
                                          (g_sg[k].hi - g_sg[k].lo) / 1048576.0, g_sg[k].refs, g_sg[k].fd_alias ? ", exported alias" : "", g_nsg);
    else fprintf(stderr, "[dm] fault placed: in no placed segment (%d segments)\n", g_nsg);
    uint64_t now = mono_ns(); unsigned n = g_nswhist, shown = 0;
    for (unsigned i = 0; i < NHIST && i < n; i++) {
        unsigned h = (n - 1 - i) % NHIST;
        if (a < g_swhist[h].lo || a >= g_swhist[h].hi) continue;
        Dl_info di; uintptr_t off = 0; if (g_swhist[h].by && dladdr(g_swhist[h].by, &di) && di.dli_fbase) off = (uintptr_t)g_swhist[h].by - (uintptr_t)di.dli_fbase;
        fprintf(stderr, "[dm] fault placed: swap %u of the last %u over it: %#lx-%#lx, %.1f s ago, run from libnxhost+%#lx\n", i + 1, n < NHIST ? n : NHIST,
                (unsigned long)g_swhist[h].lo, (unsigned long)g_swhist[h].hi, (now - g_swhist[h].end) / 1e9, (unsigned long)off);
        if (++shown >= 6) break;
    }
    if (!shown) fprintf(stderr, "[dm] fault placed: none of the last %u swaps (of %u) covered it\n", n < NHIST ? n : NHIST, n);
}
static _Atomic uint64_t g_pgen = 1;
static int g_psub;   // immutable after g_pblk is published
static _Atomic(_Atomic uint64_t *) g_pblk;
static uintptr_t g_pg_lo, g_pg_hi, g_pgmask;   // generation and dirty bits (one a 4 KiB page) per 64 KiB block (allocated on the first read)
// Per 4 KiB page, what its last change left: the protection the dirty tracker or the game's own memory mapping gave it (0x80 | prot: dm_prot_known), or why that is not known
// (a PK_*; 0 = nothing changed it). A pool in memory the game mapped since the snapshot read the whole text when it was placed, 25 ms with 30,000 maps, under the tracker's
// lock, and the replay thread's protections waited behind it (360 reads in 12 minutes of Ocarina of Time, 2026-12-10)
static _Atomic uint8_t *g_pkn;
enum { PK_SWAP = PLAT_MREMAP + 1, PK_N, PK_KNOWN = 0x80 };   // (the PLAT_* calls of plat.h first)
// Snapshot reads begun and ended (+1 each: odd while one runs)
static _Atomic uint64_t g_snap_reads;
static uint64_t prot_submask(uintptr_t lo, uintptr_t hi) {
    const uintptr_t mask = ((uintptr_t)1 << PBLK_SHIFT) - 1;
    unsigned first = (lo & mask) >> PSUB_SHIFT, last = ((hi - 1) & mask) >> PSUB_SHIFT;
    return ((UINT64_C(1) << (last + 1)) - 1) ^ ((UINT64_C(1) << first) - 1);
}
static void prot_mark(uintptr_t a, size_t n, int why) {   // async-signal-safe (the dirty tracker unprotects in its fault handler): atomics only
    _Atomic uint64_t *b = atomic_load_explicit(&g_pblk, memory_order_acquire);
    if (!b || !n) return;
    uintptr_t lo = a > g_pg_lo ? a : g_pg_lo, end = (a + n + g_pgmask) & ~g_pgmask, hi = end < g_pg_hi ? end : g_pg_hi;   // (the call rounded its length up to whole pages)
    if (lo >= hi) return;
    if (g_pkn) memset((void *)(g_pkn + ((lo - g_pg_lo) >> PSUB_SHIFT)), why, ((hi - 1 - g_pg_lo) >> PSUB_SHIFT) - ((lo - g_pg_lo) >> PSUB_SHIFT) + 1);
    if (g_psub) {
        // The RMW orders this mark with snapshot start. Same-epoch writers merge their bits.
        uint64_t epoch = atomic_fetch_or_explicit(&g_pgen, 0, memory_order_acq_rel);
        for (uintptr_t x = lo; x < hi;) {
            uintptr_t edge = ((x >> PBLK_SHIFT) + 1) << PBLK_SHIFT;
            uint64_t bits = prot_submask(x, hi < edge ? hi : edge);
            _Atomic uint64_t *entry = &b[(x - g_pg_lo) >> PBLK_SHIFT];
            uint64_t seen = atomic_load_explicit(entry, memory_order_relaxed);
            while ((seen >> PSUB_BITS) <= epoch) {
                uint64_t next = (epoch << PSUB_BITS) | bits;
                if ((seen >> PSUB_BITS) == epoch) next |= seen;
                if (seen == next || atomic_compare_exchange_weak_explicit(entry, &seen, next, memory_order_release, memory_order_relaxed)) break;
            }
            x = edge;
        }
        return;
    }
    uint64_t g = atomic_fetch_add_explicit(&g_pgen, 1, memory_order_acq_rel) + 1;
    for (uintptr_t x = lo; x < hi; x = ((x >> PBLK_SHIFT) + 1) << PBLK_SHIFT) {
        _Atomic uint64_t *e = &b[(x - g_pg_lo) >> PBLK_SHIFT]; uint64_t o = atomic_load_explicit(e, memory_order_relaxed);
        while (o < g && !atomic_compare_exchange_weak_explicit(e, &o, g, memory_order_release, memory_order_relaxed)) {}
    }
}
// The swap's own memory calls (under g_swmu): the system calls without the mark. A failed one (a protection not put back, a range not mapped) sets g_sw_fail, and the swap
// marks its range at its end
static int g_sw_fail;
long sw_mprotect(uintptr_t a, size_t n, int prot) { long r = syscall(__NR_mprotect, a, n, prot); if (r) g_sw_fail = 1; return r; }
// Anonymous pages over [a, a + n) of the guest block with the block's flags and name (plat_guestmap.h): they merge with their neighbours. Without MAP_NORESERVE the map had
// VM_ACCOUNT and no VM_NORESERVE, so every give-back left a mapping of its own for the process's life
void *sw_mmap_fixed(uintptr_t a, size_t n) { long r = syscall(__NR_mmap, a, n, PROT_READ | PROT_WRITE, PLAT_GUEST_MAP | MAP_FIXED, -1, 0); if (r == -1 || r != (long)a) { g_sw_fail = 1; return MAP_FAILED; } plat_mem_name_guest((void *)r, n); return (void *)r; }
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
static void maps_line_of(uintptr_t a, char *out, int n) {   // the line of the text that holds a, or ""
    out[0] = 0; FILE *f = fopen("/proc/self/maps", "re"); if (!f) return;
    char ln[512]; int err = 0;
    while (maps_line(f, ln, sizeof ln, &err)) { unsigned long x, y; if (sscanf(ln, "%lx-%lx", &x, &y) == 2 && a >= x && a < y) { snprintf(out, (size_t)n, "%s", ln); break; } }
    fclose(f); char *nl = strchr(out, '\n'); if (nl) *nl = 0;
}
enum { RESV_LEARN = 4 };
static int g_resv = -1, g_resv_n;   // the driver after a free: -1 not known yet, 0 takes the range down, 1 keeps its reservation (under g_swmu)
void sw_hole_check(uintptr_t lo, size_t n, int freed, const char *what) {
    const int freed_in = freed;   // the caller's: the Vulkan memory was freed (freed is cleared below once the driver is known to keep its reservations)
    long r = syscall(__NR_mmap, lo, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (r == (long)lo) {
        if (freed && g_resv < 0) { g_resv = 0; VLOGQ(mem, "placed memory: the driver's vkFreeMemory takes a pool's range down: each give-back checks the range against the text when it finds it occupied"); }
        return;
    }
    if (r != -1) { syscall(__NR_munmap, r, n); return; }   // a kernel before 4.17 took the flag as a hint
    if (freed && g_resv == 1) freed = 0;   // the driver keeps its reservations: no hole after a free
    if (errno != EEXIST || (!freed && !msync((void *)lo, n, MS_ASYNC))) return;
    prun pr[MAXRUN]; int k = prot_runs_text(lo, lo + n, pr, MAXRUN), i = 0;
    while (i < k && pr[i].prot == (freed ? PROT_NONE : pr[i].prot) && pr[i].prot >= 0) i++;   // the first piece that is not the expected mapping
    if (k && i == k) {
        if (freed && g_resv < 0 && k == 1 && ++g_resv_n >= RESV_LEARN) {
            char ln[512]; maps_line_of(lo, ln, sizeof ln); g_resv = 1;
            VLOGQ(mem, "placed memory: the driver keeps a pool's range reserved after vkFreeMemory (%d give-backs; its line: %s): no hole can open, the range is no longer checked against the text", RESV_LEARN, ln);
        }
        return;
    }
    g_sw_fail = 1;
    // An intruder after a free, seen while still learning the driver: the run keeps the text check (a later run of whole-range reservations must not turn it off).
    // Only a give-back after vkFreeMemory whose text read gave the range's pieces (k > 0) counts: the not-freed paths (place's failure path, a give-back whose wait
    // failed, DM_VK_UNPLACE_REMAP) and a failed text read say nothing about what the driver leaves after a free
    if (freed_in && k > 0 && g_resv < 0) {
        g_resv = 0; VLOGQ(mem, "placed memory: another mapping was found in a pool's range after vkFreeMemory while learning the driver: each give-back keeps checking the range against the text");
    }
    static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8)
        VRED("%s %#lx+%#zx: the range is not as the driver left it (another mapping took all or part of it while it was not mapped; first odd piece %#lx-%#lx prot %d, %d pieces): the guest's pages replace it",
             what, (unsigned long)lo, n, i < k ? (unsigned long)pr[i].lo : 0ul, i < k ? (unsigned long)pr[i].hi : 0ul, i < k ? pr[i].prot : -2, k);
}
static void swap_nomark_begin(void) { g_sw_reads = atomic_load(&g_snap_reads); g_sw_fail = 0; }
// exact = the swap knows the range's protections and put them all back. Marked otherwise, when a call failed, or when a snapshot read ran during any part of the swap
// (it may hold the swap's passing read-only state): one began or ended meanwhile (the count moved), or one runs now (odd: it began before the swap and is still reading)
static void swap_nomark_end(uintptr_t lo, uintptr_t hi, int exact) {
    uint64_t r = atomic_load(&g_snap_reads);
    if (!exact || g_sw_fail || r != g_sw_reads || (r & 1)) prot_mark(lo, hi - lo, PK_SWAP);
}
void plat_mem_changed(uintptr_t a, size_t n, int call) { prot_mark(a, n, call); }   // every memory call of this library (plat.h)
// The protection of [a, a + n) is in place, from the dirty tracker (nvn_dirty.c mp, its pages BUSY: no other change of its own to them meanwhile) or the game mapping memory
// (dm_gfx_guest_open). Any other change marks the pages not known again, after its call. A pool the tracker also holds is released before its protections are used
// (nvn_dirty_hold), so neither can hide the other's. Async-signal-safe
void dm_prot_known(uintptr_t a, size_t n, int prot) {
    if (!atomic_load_explicit(&g_pblk, memory_order_acquire) || !g_pkn || !n || a < g_pg_lo || a + n > g_pg_hi) return;
    memset((void *)(g_pkn + ((a - g_pg_lo) >> PSUB_SHIFT)), PK_KNOWN | prot, ((a + n - 1 - g_pg_lo) >> PSUB_SHIFT) - ((a - g_pg_lo) >> PSUB_SHIFT) + 1);
}
uint64_t g_maps_lines;   // lines of /proc/self/maps read (placement phases, below)
static struct { prun *r; int n, cap; uint64_t gen; int ok, off; } g_snap;   // under g_snapmu
static pthread_mutex_t g_snapmu = PTHREAD_MUTEX_INITIALIZER;
// One line of /proc/self/maps into ln (a line longer than ln: its start, the rest skipped); 0 at the end or on an error (*err)
int maps_line(FILE *f, char *ln, int n, int *err) {
    if (!fgets(ln, n, f)) { *err = ferror(f) != 0; return 0; }
    if (!strchr(ln, '\n')) { int c; while ((c = getc(f)) != EOF && c != '\n') {} if (ferror(f)) { *err = 1; return 0; } }
    return 1;
}
int maps_range(const char *line, prun *range) {
    char *end;
    unsigned long lo = strtoul(line, &end, 16);
    if (end == line || *end != '-') return 0;
    const char *upper = end + 1;
    unsigned long hi = strtoul(upper, &end, 16);
    if (end == upper || *end != ' ') return 0;
    end += strspn(end, " \t");
    if (!end[0] || !end[1] || !end[2]) return 0;
    int prot = (end[0] == 'r' ? PROT_READ : 0) | (end[1] == 'w' ? PROT_WRITE : 0) | (end[2] == 'x' ? PROT_EXEC : 0);
    *range = (prun){lo, hi, prot};
    return 1;
}
static int snap_read(void) {   // the guest block's runs from the text; caller holds g_snapmu. 0 = no snapshot (none is used until a read succeeds)
    g_snap.ok = 0;
    if (!atomic_load(&g_pblk)) {
        uint8_t *gb; size_t gs; void svc_guest_range(uint8_t **base, size_t *size); svc_guest_range(&gb, &gs);
        if (!gb || !gs) return 0;
        g_pg_lo = (uintptr_t)gb & ~(((uintptr_t)1 << PBLK_SHIFT) - 1); g_pg_hi = (uintptr_t)gb + gs; g_pgmask = (uintptr_t)getpagesize() - 1;
        _Atomic uint64_t *b = calloc(((g_pg_hi - g_pg_lo) >> PBLK_SHIFT) + 1, sizeof *b); if (!b) return 0;
        g_psub = VKA_ENV("DM_VK_MAPS_SUBBLOCK", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) != 0;   // every game: a snapshot read grows with the process's mappings, whichever game made them
        if (g_psub && VKA_ENV("DM_VK_MAPS_KNOWN", 1)) g_pkn = calloc((g_pg_hi - g_pg_lo) >> PSUB_SHIFT, 1);
        atomic_store_explicit(&g_pblk, b, memory_order_release);
    }
    atomic_fetch_add(&g_snap_reads, 1);
    uint64_t g0 = g_psub ? atomic_fetch_add_explicit(&g_pgen, 1, memory_order_acq_rel)
                        : atomic_load_explicit(&g_pgen, memory_order_acquire);
    FILE *f = fopen("/proc/self/maps", "re"); if (!f) { atomic_fetch_add(&g_snap_reads, 1); return 0; }
    char ln[512]; int err = 0, ok = 1; g_snap.n = 0;
    while (maps_line(f, ln, sizeof ln, &err)) {
        prun range;
        if (!maps_range(ln, &range) || range.hi <= g_pg_lo) continue;
        uintptr_t a = range.lo, b = range.hi;
        if (a >= g_pg_hi) break;
        int p = range.prot;
        if (g_snap.n && g_snap.r[g_snap.n - 1].prot == p && g_snap.r[g_snap.n - 1].hi == a) { g_snap.r[g_snap.n - 1].hi = b; continue; }
        if (g_snap.n == g_snap.cap) { int nc = g_snap.cap ? 2 * g_snap.cap : 4096; prun *nr = realloc(g_snap.r, (size_t)nc * sizeof *nr); if (!nr) { ok = 0; break; } g_snap.r = nr; g_snap.cap = nc; }
        g_snap.r[g_snap.n++] = (prun){a, b, p};
    }
    fclose(f);
    atomic_fetch_add(&g_snap_reads, 1);
    if (!ok || err) { g_snap.n = 0; return 0; }   // a truncated snapshot would answer "unmapped" for the rest (and the copy would zero those bytes)
    // Marks run after the mapping syscall. The new epoch distinguishes marks after this read began.
    // With per-operation generations, only marks that took their number after g0 can invalidate the read.
    g_snap.gen = g0 + 1; g_snap.ok = 1;
    return 1;
}
static int snap_valid(uintptr_t lo, uintptr_t hi) {
    _Atomic uint64_t *b = atomic_load_explicit(&g_pblk, memory_order_acquire);
    if (!g_snap.ok || !b || lo < g_pg_lo || hi > g_pg_hi) return 0;
    for (uintptr_t x = lo; x < hi;) {
        uintptr_t edge = ((x >> PBLK_SHIFT) + 1) << PBLK_SHIFT;
        uint64_t seen = atomic_load_explicit(&b[(x - g_pg_lo) >> PBLK_SHIFT], memory_order_acquire);
        if (!g_psub) {
            if (seen >= g_snap.gen) return 0;
        } else if ((seen >> PSUB_BITS) >= g_snap.gen) {
            if ((seen & PSUB_MASK) & prot_submask(x, hi < edge ? hi : edge)) return 0;
        }
        x = edge;
    }
    return 1;
}
static int snap_runs(uintptr_t lo, uintptr_t hi, prun *out, int max) {   // [lo, hi) from the snapshot; 0 = more than max runs
    int a = 0, z = g_snap.n;   // the first run ending after lo
    while (a < z) { int m = (a + z) / 2; if (g_snap.r[m].hi <= lo) a = m + 1; else z = m; }
    int n = 0; uintptr_t at = lo;
    for (int i = a; i < g_snap.n && at < hi; i++) {
        const prun *r = &g_snap.r[i]; if (r->lo >= hi) break;
        if (r->lo > at) { if (n == max) return 0; out[n++] = (prun){at, r->lo, -1}; at = r->lo; }
        uintptr_t e = r->hi < hi ? r->hi : hi;
        if (n && out[n - 1].prot == r->prot && out[n - 1].hi == at) out[n - 1].hi = e; else { if (n == max) return 0; out[n++] = (prun){at, e, r->prot}; }
        at = e;
    }
    if (at < hi) { if (n == max) return 0; out[n++] = (prun){at, hi, -1}; }
    return n;
}
// [lo, hi) where the snapshot is out of date: a page changed since it has the protection dm_prot_known was told, the others the snapshot's. 0 = another call changed
// one of them (*why: its PK_*), or more than max runs
static int snap_runs_known(uintptr_t lo, uintptr_t hi, prun *out, int max, int *why) {
    _Atomic uint64_t *b = atomic_load_explicit(&g_pblk, memory_order_acquire); *why = 0;
    if (!g_snap.ok || !b || !g_pkn || lo < g_pg_lo || hi > g_pg_hi || ((lo | hi) & (((uintptr_t)1 << PSUB_SHIFT) - 1))) return 0;
    int a = 0, z = g_snap.n, n = 0;
    while (a < z) { int m = (a + z) / 2; if (g_snap.r[m].hi <= lo) a = m + 1; else z = m; }
    for (uintptr_t x = lo; x < hi; x += (uintptr_t)1 << PSUB_SHIFT) {
        uint64_t seen = atomic_load_explicit(&b[(x - g_pg_lo) >> PBLK_SHIFT], memory_order_acquire); int p;
        if ((seen >> PSUB_BITS) >= g_snap.gen && (seen >> ((x >> PSUB_SHIFT) & (PSUB_BITS - 1)) & 1)) {
            uint8_t k = atomic_load_explicit(&g_pkn[(x - g_pg_lo) >> PSUB_SHIFT], memory_order_acquire);
            if (!(k & PK_KNOWN)) { *why = k < PK_N ? k : 0; return 0; }
            p = k & ~PK_KNOWN;
        } else {
            while (a < g_snap.n && g_snap.r[a].hi <= x) a++;
            p = a < g_snap.n && g_snap.r[a].lo <= x ? g_snap.r[a].prot : -1;
        }
        if (n && out[n - 1].prot == p) out[n - 1].hi = x + ((uintptr_t)1 << PSUB_SHIFT);
        else { if (n == max) return 0; out[n++] = (prun){x, x + ((uintptr_t)1 << PSUB_SHIFT), p}; }
    }
    return n;
}
static uint64_t g_snap_nread, g_snap_why[PK_N];   // reads of the text, and why (a PK_*); under g_snapmu
static int snap_refresh(int why) {   // the snapshot, read again: 1 if it was. Caller holds g_snapmu
    static int nfail;
    g_snap_why[why]++;
    if (snap_read()) { g_snap_nread++; nfail = 0; return 1; }
    if (++nfail >= 8) { g_snap.off = 1; VRED("placed memory: the protections snapshot could not be read 8 times in a row: read from the text from now on"); }   // (else every answer reads the text twice)
    return 0;
}
int prot_runs(uintptr_t lo, uintptr_t hi, prun *out, int max) {
    if (!VKA_ENV("DM_VK_MAPS_CACHE", 1)) return prot_runs_text(lo, hi, out, max);
    pthread_mutex_lock(&g_snapmu);
    static uint64_t nuse, nhit, nknown;
    if (g_snap.off) { pthread_mutex_unlock(&g_snapmu); return prot_runs_text(lo, hi, out, max); }
    int hit = 1, why = 0, n = 0;
    const int known = !snap_valid(lo, hi) && (n = snap_runs_known(lo, hi, out, max, &why)) > 0;
    if (known) nknown++;
    else if (!snap_valid(lo, hi)) {
        if (!snap_refresh(why) || !snap_valid(lo, hi)) { pthread_mutex_unlock(&g_snapmu); return prot_runs_text(lo, hi, out, max); }
        hit = 0;
    }
    if (!known) n = snap_runs(lo, hi, out, max);
    nuse++;
    // The check against the text, on hits only (a fresh read cannot be stale): the first 16 (and the first 16 with known changes), then every 8,192nd (each reads the whole text, 8-25 ms). A difference is looked at up to 3 more times, 50 us apart:
    // another thread's call can be in the text before its mark (nvn_dirty's mprotect, then prot_mark); a later look finds it marked (snap_valid fails), which is no fault
    if (hit && (++nhit <= 16 || (known && (nknown <= 16 || VKA_ENV("DM_VK_MAPS_KNOWN", 1) == 2)) || !(nhit & 8191))) {
        prun o2[MAXRUN_]; int n2 = 0, d = 0, differs = 0;
        for (int pass = 0; pass < 4; pass++) {
            if (pass) { struct timespec ts = {0, 50000}; nanosleep(&ts, NULL); if (known && !(n = snap_runs_known(lo, hi, out, max, &why))) { n2 = 0; break; } }
            n2 = prot_runs_text(lo, hi, o2, MAXRUN_);
            d = 0; while (d < n && d < n2 && out[d].lo == o2[d].lo && out[d].hi == o2[d].hi && out[d].prot == o2[d].prot) d++;   // the first run that differs (by field: prun has padding)
            differs = n2 && (d < n || d < n2);
            if (!differs || (!known && !snap_valid(lo, hi))) break;
        }
        if (n == 0 || (differs && !known && !snap_valid(lo, hi))) { n2 = n2 ? n2 : prot_runs_text(lo, hi, o2, MAXRUN_); memcpy(out, o2, (size_t)n2 * sizeof *out); n = n2; }   // changed meanwhile: the text's answer
        else if (differs) {
            g_snap.off = 1;
            VRED("placed memory: the protections snapshot of %#lx-%#lx (%d runs) differs from /proc/self/maps (%d runs) from run %d on: snapshot %#lx-%#lx prot %d, text %#lx-%#lx prot %d; read from the text from now on",
                 (unsigned long)lo, (unsigned long)hi, n, n2, d, d < n ? (unsigned long)out[d].lo : 0ul, d < n ? (unsigned long)out[d].hi : 0ul, d < n ? out[d].prot : -2,
                 d < n2 ? (unsigned long)o2[d].lo : 0ul, d < n2 ? (unsigned long)o2[d].hi : 0ul, d < n2 ? o2[d].prot : -2);
            memcpy(out, o2, (size_t)n2 * sizeof *out); n = n2;
        }
    }
    if (nuse == 64 || !(nuse & 4095)) VLOGQ(mem, "placed memory: protections from the snapshot, %llu reads of the text for %llu answers (%llu hits, %llu with known changes; read after another's mmap %llu, munmap %llu, mprotect %llu, mremap %llu, swap %llu, not known %llu)",
                                             (unsigned long long)g_snap_nread, (unsigned long long)nuse, (unsigned long long)nhit, (unsigned long long)nknown, (unsigned long long)g_snap_why[PLAT_MMAP], (unsigned long long)g_snap_why[PLAT_MUNMAP],
                                             (unsigned long long)g_snap_why[PLAT_MPROTECT], (unsigned long long)g_snap_why[PLAT_MREMAP], (unsigned long long)g_snap_why[PK_SWAP], (unsigned long long)g_snap_why[0]);
    pthread_mutex_unlock(&g_snapmu);
    return n;
}
// Before a swap takes the tracker's lock (nvn_dirty_hold): a text read its protections need is made here, outside that lock. What the hold itself releases is known after it.
// No check against the text here: outside the lock the tracker may change the range at any time, and a difference would turn the snapshot off
void prot_warm(uintptr_t lo, uintptr_t hi) {
    prun r[MAXRUN]; int why;
    if (!VKA_ENV("DM_VK_MAPS_CACHE", 1)) return;
    pthread_mutex_lock(&g_snapmu);
    if (!g_snap.off && !snap_valid(lo, hi) && !snap_runs_known(lo, hi, r, MAXRUN, &why)) snap_refresh(why);
    pthread_mutex_unlock(&g_snapmu);
}
int prot_runs_text(uintptr_t lo, uintptr_t hi, prun *out, int max) {
    FILE *f = fopen("/proc/self/maps", "re"); if (!f) return 0;
    char ln[512]; int n = 0, err = 0; uintptr_t at = lo;
    while (at < hi && maps_line(f, ln, sizeof ln, &err)) {
        g_maps_lines++;
        prun range;
        if (!maps_range(ln, &range) || range.hi <= at) continue;
        uintptr_t a = range.lo, b = range.hi;
        if (a >= hi) break;
        if (a > at) { if (n == max) break; out[n++] = (prun){at, a, -1}; at = a; }
        int p = range.prot;
        uintptr_t e = b < hi ? b : hi;
        if (n && out[n - 1].prot == p && out[n - 1].hi == at) out[n - 1].hi = e; else { if (n == max) break; out[n++] = (prun){at, e, p}; }
        at = e;
    }
    fclose(f);
    if (err) return 0;
    if (at < hi && n < max) out[n++] = (prun){at, hi, -1};
    return at >= hi || (n && out[n - 1].hi == hi) ? n : 0;
}
#endif
