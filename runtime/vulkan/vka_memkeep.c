// Guest memory, one part: keeps the pages the game uses resident (DM_MEM_KEEP)
#if defined(__ANDROID__)
#include "vka_mem_parts.h"

// ---------- Resident keeper (DM_MEM_KEEP; vka_reskeep.h) ----------
// A page of a file-backed pool the kernel dropped while it was cold, or a page of the guest's anonymous memory it swapped to zram, comes back synchronously on the thread
// that touches it next: after Ocarina of Time stood still for 9 minutes on the AYN Thor, the first steps were five frames of 93-126 ms, each with 16,000-21,500 major faults
// while the game's thread waited (docs/reference/memory.md "Evicted pool and guest pages read back on the game's threads"). The keeper brings such pages back off the game's
// threads: one thread, vk-keep, started at the first moved pool, every RK_TICK_MS looks at up to RK_SCAN bytes in RK_WIN windows, round robin, first the
// file-backed pieces (vka_reskeep.h's cursor over a copy of g_fb), then the guest block (svc_guest_range). mincore says which pages are not in memory; a page is wanted back
// only when it holds something: in a piece, when the file has data there (SEEK_DATA: a never-written part reads as zero pages, no read saved); in the guest block, when
// pagemap says swapped (bit 62: mincore reads 0 for an untouched page too, and a piece's pages there are neither). For each run of wanted pages madvise(MADV_WILLNEED), in
// calls of at most RK_CALL (it holds the address space's lock for reading while zram decompresses): asynchronous readahead for the file, swap-in into the swap cache for
// anonymous memory (a piece's runs are asked through the file instead, after the lock: rk_piece). At most DM_MEM_KEEP_MB (8) MiB a second; nothing is asked while MemAvailable (read at most once a second) is under DM_MEM_KEEP_FLOOR_MB (4096; 1024 until 2026-11-24: in a play session of Ocarina of Time on the AYN Thor the keeper asked 5.2 GiB back in 5 minutes for 3.0 GiB of file-backed pools, at its cap for the last three with 3.4-3.7 GiB available, so the kernel took the same pages again, while with 4.7 GiB and more what it asked back stayed: 18-150 MiB in 40 s), so the
// keeper never pushes the phone toward the low-memory killer, and it does not look then. Below DM_MEM_COOL_BELOW_MB (0 off) the keeper starts writeback and marks
// file-backed texture pages cold, up to DM_MEM_COOL_MB (256) MiB a second. Its floor for asking back is at least the cooling threshold. DM_MEM_KEEP (read once; default
// 1 on Android; 0 off: no thread, nothing recorded). Logged every RK_LOG_S seconds when something was missing or held off; the [longframe] line has the last pass's MiB
enum { RK_WIN = 8 << 20, RK_TICK_MS = 250, RK_SCAN = 256 << 20, RK_CALL = 1 << 20, RK_LOG_S = 5, RK_RUNS = 64 };
static int g_rk_mb = 8, g_rk_floor = 4096;
static _Atomic uint64_t g_rk_last = UINT64_MAX;   // bytes found missing in the last pass; UINT64_MAX while no keeper runs, or it is held off
uint64_t vka_mem_keep_last(void) { return atomic_load_explicit(&g_rk_last, memory_order_relaxed); }   // vka_perf.c mtl_frame_extra ([longframe])
typedef struct { uint64_t miss[3], asked, res, wins, held, ticks, cooled, cool_wins, cool_ns; } rkst;   // miss by kind: 0 guest (swapped), 1 shader pools, 2 texture pools
int rk_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("DM_MEM_KEEP"); v = e && *e ? atoi(e) > 0 : 1;
                 const char *m = getenv("DM_MEM_KEEP_MB"), *f = getenv("DM_MEM_KEEP_FLOOR_MB");
                 if (m && *m && atoi(m) > 0) g_rk_mb = atoi(m);
                 if (f && *f && atoi(f) >= 0) g_rk_floor = atoi(f); }
    return v;
}
static int fbk_kind(uint64_t off) {   // (caller holds g_fbmu) the kind of the pool whose file range holds off; 0 when not known
    int a = 0, b = g_fbk.n - 1;
    while (a <= b) { int m = (a + b) / 2; if (g_fbk.p[m].hi <= off) a = m + 1; else if (g_fbk.p[m].lo > off) b = m - 1; else return (int)g_fbk.p[m].off; }
    return 0;
}
// Copy the next live texture window. Try the placement lock because a placement may have replaced a map before removing its file-backed piece.
// 1 = found, 0 = no more windows, -1 = busy. Both locks are released before any advice or writeback.
static int rk_texture_window(uintptr_t cur, uintptr_t end, size_t win, vkfb_piece *out) {
    if (pthread_mutex_trylock(&g_pl)) return -1;
    if (pthread_mutex_trylock(&g_fbmu)) {
        pthread_mutex_unlock(&g_pl);
        return -1;
    }
    int found = 0;
    for (int i = 0; i < g_fb.n && g_fb.p[i].lo < end; i++) {
        vkfb_piece p = g_fb.p[i];
        if (p.hi <= cur || fbk_kind(p.off) != 2) continue;
        uintptr_t lo = p.lo > cur ? p.lo : cur, hi = p.hi < end ? p.hi : end;
        if (hi - lo > win) hi = lo + win;
        if (in_swap(lo, hi)) continue;
        *out = (vkfb_piece){lo, hi, p.off + (lo - p.lo)};
        found = 1;
        break;
    }
    pthread_mutex_unlock(&g_fbmu);
    pthread_mutex_unlock(&g_pl);
    return found;
}
static void rk_cool(uintptr_t *cur, size_t budget, rkst *s) {
    uintptr_t start = *cur, end = UINTPTR_MAX;
    while (budget && *cur < end) {
        vkfb_piece w;
        int found = rk_texture_window(*cur, end, budget < RK_WIN ? budget : RK_WIN, &w);
        if (found < 0) break;
        if (!found) {
            if (end != UINTPTR_MAX || !start) break;
            end = start; *cur = 0;   // wrap at most once and visit each byte at most once per pass
            continue;
        }
        size_t len = w.hi - w.lo;
        *cur = w.hi;
        budget -= len;
        s->cool_wins++;
        uint64_t t = mono_ns();
        sync_file_range(g_fb_fd, (off64_t)w.off, (off64_t)len, SYNC_FILE_RANGE_WRITE);
        s->cool_ns += mono_ns() - t;
        // Writeback may take time. Recheck the whole window and its file offset before advising the address.
        vkfb_piece live;
        if (rk_texture_window(w.lo, w.hi, len, &live) != 1 || live.lo != w.lo || live.hi != w.hi || live.off != w.off) continue;
        t = mono_ns();
        if (!madvise((void *)w.lo, len, MADV_COLD)) s->cooled += len;
        s->cool_ns += mono_ns() - t;
    }
}
static void rk_holes(uint64_t off, size_t npg, unsigned char *v) {   // pages of the file's [off, off + npg pages) with no data: not wanted (bit 0 set)
    uint64_t end = off + (uint64_t)npg * VKFB_PG, o = off;
    while (o < end) {
        off_t d = lseek(g_fb_fd, (off_t)o, SEEK_DATA);
        if (d < 0 && errno != ENXIO) return;   // (SEEK_DATA not known: every page counts)
        uint64_t de = d < 0 || (uint64_t)d > end ? end : (uint64_t)d & ~(uint64_t)(VKFB_PG - 1);
        for (uint64_t q = o; q < de; q += VKFB_PG) v[(q - off) / VKFB_PG] |= 1;
        if (de >= end) return;
        off_t h = lseek(g_fb_fd, (off_t)de, SEEK_HOLE);
        o = h < 0 ? end : ((uint64_t)h + VKFB_PG - 1) & ~(uint64_t)(VKFB_PG - 1);
    }
}
static void rk_swapped(int pm, uintptr_t lo, size_t npg, unsigned char *v) {   // pages not in memory and not swapped (untouched, a piece's, a placed map's): not wanted
    uint64_t e[512];
    for (size_t i = 0; i < npg; i += 512) {
        size_t m = npg - i < 512 ? npg - i : 512, j = 0;
        for (; j < m && (v[i + j] & 1); j++) {}
        if (j == m) continue;   // (all in memory: no read)
        if (pread(pm, e, m * 8, (off_t)((lo / VKFB_PG + i) * 8)) != (ssize_t)(m * 8)) { memset(v + i, 1, m); continue; }
        for (j = 0; j < m; j++) if (!((e[j] >> 62) & 1)) v[i + j] |= 1;
    }
}
static size_t rk_ask(const unsigned char *v, size_t npg, uintptr_t lo, size_t budget, int ask, uintptr_t *stop) {   // the runs, asked back unless held off; bytes missing
    vkrk_run r[RK_RUNS]; int n;
    size_t miss = vkrk_runs(v, npg, lo, budget, ask ? r : NULL, RK_RUNS, &n, stop);
    for (int i = 0; ask && i < n; i++) for (uintptr_t a = r[i].lo; a < r[i].hi; a += RK_CALL) madvise((void *)a, r[i].hi - a < RK_CALL ? r[i].hi - a : RK_CALL, MADV_WILLNEED);
    return miss;
}
static uint64_t rk_resident(const unsigned char *v, size_t npg) { uint64_t k = 0; for (size_t i = 0; i < npg; i++) k += v[i] & 1; return k * VKFB_PG; }
// Snapshot the file offset and kind under g_fbmu, then check residency and ask for readahead outside the lock.
// File offsets grow monotonically for the life of the file. A concurrent cut or hole punch can only make the advice unnecessary.
static size_t rk_piece(uintptr_t lo, uintptr_t hi, size_t budget, int ask, unsigned char *v, rkst *s, uintptr_t *stop) {
    *stop = hi;
    pthread_mutex_lock(&g_fbmu);
    int i = 0;
    while (i < g_fb.n && g_fb.p[i].hi <= lo) i++;
    if (i == g_fb.n || g_fb.p[i].lo > lo) {
        pthread_mutex_unlock(&g_fbmu);
        return 0;
    }
    vkfb_piece p = g_fb.p[i];
    int kind = fbk_kind(p.off) == 1 ? 1 : 2;
    pthread_mutex_unlock(&g_fbmu);

    if (hi > p.hi) hi = p.hi;
    *stop = hi;
    if (in_swap(lo, hi) || mincore((void *)lo, hi - lo, v)) return 0;
    size_t npg = (hi - lo) / VKFB_PG;
    s->res += rk_resident(v, npg);
    uint64_t foff = p.off + (lo - p.lo);
    rk_holes(foff, npg, v);

    vkrk_run runs[RK_RUNS];
    int count;
    size_t miss = vkrk_runs(v, npg, lo, budget, ask ? runs : NULL, RK_RUNS, &count, stop);
    s->miss[kind] += miss;
    for (int k = 0; ask && k < count; k++)
        posix_fadvise(g_fb_fd, (off_t)(foff + (runs[k].lo - lo)),
                      (off_t)(runs[k].hi - runs[k].lo), POSIX_FADV_WILLNEED);
    return miss;
}
static size_t rk_guest(int pm, uintptr_t lo, uintptr_t hi, size_t budget, int ask, unsigned char *v, rkst *s, uintptr_t *stop) {   // one window of the guest block
    size_t npg = (hi - lo) / VKFB_PG; *stop = hi;
    if (pm < 0 || in_swap(lo, hi) || mincore((void *)lo, hi - lo, v)) return 0;   // (ENOMEM: a hole in the block's maps: skipped)
    s->res += rk_resident(v, npg); rk_swapped(pm, lo, npg, v);
    size_t miss = rk_ask(v, npg, lo, budget, ask, stop); s->miss[0] += miss;
    return miss;
}
// One pass over at most scan bytes of the regions from *cur (pm -2: the file-backed pieces); *budget: bytes left to ask; *looked: bytes looked at. Bytes missing
static uint64_t rk_walk(const vkrk_reg *rg, int n, int pm, uintptr_t *cur, size_t scan, size_t *budget, int ask, unsigned char *v, rkst *s, size_t *looked) {
    uint64_t tot = 0, miss = 0; size_t done = 0; for (int i = 0; i < n; i++) tot += rg[i].hi - rg[i].lo;
    if (scan > tot) scan = (size_t)tot;   // (a pass looks at each byte once at most)
    while (done < scan && (!ask || *budget)) {
        uintptr_t lo, hi, stop; if (vkrk_window(rg, n, *cur, RK_WIN, &lo, &hi) < 0) break;
        size_t m = pm == -2 ? rk_piece(lo, hi, *budget, ask, v, s, &stop) : rk_guest(pm, lo, hi, *budget, ask, v, s, &stop);
        miss += m; if (ask) { *budget -= m; s->asked += m; }
        s->wins++; done += stop > lo ? stop - lo : VKFB_PG; *cur = stop > lo ? stop : hi;
    }
    *looked = done; return miss;
}
static void rk_log(rkst *s, double secs, int64_t avail, int floor, int cool_below) {
    if (!s->miss[0] && !s->miss[1] && !s->miss[2] && !s->held) return;
    char cold[160] = "";
    if (cool_below) snprintf(cold, sizeof cold, "; %.1f MiB advised cold (%llu cooling windows, %.1f ms in writeback and advice)",
                            s->cooled / 1048576.0, (unsigned long long)s->cool_wins, s->cool_ns / 1e6);
    VLOGQ(mem, "resident keeper: %.1f MiB of texture pools, %.1f MiB of shader pools and %.1f MiB of swapped guest memory were found not in memory in the last %.0f s; %.1f MiB asked back in the background (%llu windows scanned, %.1f MiB resident, held off %llu of %llu passes for low memory: MemAvailable %lld MiB, floor %d MiB, DM_MEM_KEEP)%s",
         s->miss[2] / 1048576.0, s->miss[1] / 1048576.0, s->miss[0] / 1048576.0, secs, s->asked / 1048576.0, (unsigned long long)s->wins, s->res / 1048576.0,
         (unsigned long long)s->held, (unsigned long long)s->ticks, (long long)avail, floor, cold);
    memset(s, 0, sizeof *s);
}
static void *rk_main(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk-keep");
    // (at the process's own priority: its work is a few ms a second, and a thread at nice 19 that holds g_fbmu or the address space's lock keeps every thread that wants it waiting)
    static unsigned char v[RK_WIN / VKFB_PG];
    uint8_t *gb; size_t gs; void svc_guest_range(uint8_t **base, size_t *size); svc_guest_range(&gb, &gs);
    vkrk_reg guest = {((uintptr_t)gb + VKFB_PG - 1) & ~(uintptr_t)(VKFB_PG - 1), ((uintptr_t)gb + gs) & ~(uintptr_t)(VKFB_PG - 1)};
    int pm = gb && gs ? open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC) : -1;
    const char *cb = getenv("DM_MEM_COOL_BELOW_MB"), *cm = getenv("DM_MEM_COOL_MB");
    int cool_below = cb && *cb ? atoi(cb) : 0, cool_mb = cm && *cm ? atoi(cm) : 256;
    if (cool_below < 0) cool_below = 0;
    if (cool_mb < 0) cool_mb = 256;
    int floor = cool_below > g_rk_floor ? cool_below : g_rk_floor, cooling = 0;
    size_t cool_budget = vkrk_cool_budget((unsigned)cool_mb, 1000 / RK_TICK_MS);
    VLOGQ(mem, "resident keeper (DM_MEM_KEEP): on, up to %d MiB a second asked back (DM_MEM_KEEP_MB), none while MemAvailable is under %d MiB (DM_MEM_KEEP_FLOOR_MB%s); file-backed pools%s",
         g_rk_mb, floor, floor > g_rk_floor ? ", raised by DM_MEM_COOL_BELOW_MB" : "", pm >= 0 ? " and the guest block's swapped pages" : " only (no guest block or /proc/self/pagemap not readable)");
    vkrk_reg *rg = NULL; int cap = 0; uintptr_t cur_f = 0, cur_g = 0; rkst s = {{0}};
    uintptr_t cur_cool = 0;
    uint64_t t_log = mono_ns(), t_mem = 0; int64_t avail = -1; size_t tick_budget = (size_t)g_rk_mb * (1u << 20) / (1000 / RK_TICK_MS);
    for (;;) {
        usleep(RK_TICK_MS * 1000);
        uint64_t now = mono_ns();
        if (now - t_mem >= 1000000000ull) { avail = rk_avail_mb(); t_mem = now; }
        int cool = vkrk_cool_active(avail, cool_below);
        if (cool != cooling) {
            cooling = cool;
            VLOGQ(mem, "resident keeper: texture pool cooling %s (MemAvailable %lld MiB, threshold %d MiB, up to %d MiB a second)",
                 cooling ? "on" : "off", (long long)avail, cool_below, cool_mb);
        }
        int ask = avail >= floor;   // (MemAvailable not read: held off)
        s.ticks++; if (!ask) s.held++;
        uint64_t miss = UINT64_MAX;
        if (ask) {   // (held off, a look could ask for nothing: on a 12 GB device each took ~50 ms of CPU, with the address space's lock held in turn)
            pthread_mutex_lock(&g_fbmu);   // the pieces' ranges, copied (each window checks its piece again under the lock)
            int n = g_fb.n;
            if (n > cap) { void *q = realloc(rg, (size_t)n * sizeof *rg); if (q) { rg = q; cap = n; } }
            if (n > cap) n = cap;
            for (int i = 0; i < n; i++) rg[i] = (vkrk_reg){g_fb.p[i].lo, g_fb.p[i].hi};
            pthread_mutex_unlock(&g_fbmu);
            size_t budget = tick_budget, looked = 0, gl;
            miss = rk_walk(rg, n, -2, &cur_f, RK_SCAN / 2, &budget, 1, v, &s, &looked);   // the pieces first, half the pass at most; the guest block the rest
            if (pm >= 0) miss += rk_walk(&guest, 1, pm, &cur_g, RK_SCAN - looked, &budget, 1, v, &s, &gl);
        }
        atomic_store_explicit(&g_rk_last, miss, memory_order_relaxed);
        if (cooling) rk_cool(&cur_cool, cool_budget, &s);
        if (now - t_log >= RK_LOG_S * 1000000000ull) { rk_log(&s, (now - t_log) / 1e9, avail, floor, cool_below); t_log = now; }
    }
    return NULL;
}
static void rk_start_once(void) {
    if (!rk_on()) { VLOG("DM_MEM_KEEP=0: no resident keeper (evicted pool and guest pages come back on the thread that touches them)"); return; }
    pthread_t th; if (pthread_create(&th, NULL, rk_main, NULL)) { VRED("resident keeper: the thread did not start"); return; }
    pthread_detach(th);
}
void rk_start(void) { static pthread_once_t o = PTHREAD_ONCE_INIT; pthread_once(&o, rk_start_once); }
#endif
