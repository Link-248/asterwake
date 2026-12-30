// Guest memory, one part: watches how many mappings and how much memory the process has, and joins maps before the system's limit
#if defined(__ANDROID__)
#include "vka_mem_parts.h"
// Moves the view's page version forward over changes that all missed it
// DM_VK_GEO_REMAKE=N (live, default 0, a test): no view is used again N frames after it was made, as if its pages had changed. Shows whether making views is what goes wrong
uint64_t vka_frame(void);

// ---------- The process's memory maps ----------
// Linux lets a process have vm.max_map_count mappings (65,530); past it every mmap, mprotect or munmap that needs one more fails with ENOMEM, in any thread: the alias
// region's MapPhysicalMemory (hle_svc.c: FATAL SVC 0x2c mprotect … errno=12), scudo, the garbage collector. The dirty-page tracker's write protections split placed
// memory, and the GPU driver's mappings (kgsl) never merge again: each split stays until the segment goes. Blocks (nvn_dirty.c, DM_DIRTY_BLOCK_KB) bound the splits
// to a placed pool's bytes / 64 KiB, which is still more than the limit for a game with gigabytes of placed texture pools that it writes over a long session (Mario Kart
// World: 34-36k maps at its title, the limit after about seven minutes of racing). So a thread reads the count every DM_VK_MAPS_PERIOD_S seconds (5), with the pieces of
// each placed segment (vka_mapbudget.h vkmb_line), and
// - makes the tracker coarser as the count climbs (vkmb_block: blocks from 40 % of the limit, 4 times larger at 50, 60 and 70 %): new splits land on fewer boundaries;
// - past DM_VK_MAPS_BUDGET percent (75) makes the CPU map of the segments with the most pieces again in one piece (compact), down to 55 %. That is a swap like a
//   placement's: the tracker is held over the segment (its protected pages released and stamped: their textures upload again), the CPU map is taken down and the
//   same memory mapped placed again at the same address, faulted in before any protection splits it (see prefault), the range's other protections put back. The
//   memory, its buffer and its GPU address stay: the GPU does not see it. Threads that touch the range meanwhile wait in the swap's fault hook. At most every 20 s
//   and DM_VK_MAPS_COMPACT_N segments (8) a round. DM_VK_MAPS_COMPACT=0 turns it off; DM_VK_MAPS=0 the whole thread.
// Open: between the unmap and the placed map (microseconds) a system call that reads or writes the range (not through the host's pre-write hook) fails with EFAULT
// instead of waiting, as during a give-back (unplace)
typedef struct { long total, guest, placed, out_kgsl, adj_same, adj_touch; } mscan;   // adj_*: neighbours inside the guest block that touch (end = start) / that touch and have the same permissions and name (the kernel would have merged them but for their flags or offsets)
static uint64_t *g_ms_lo, *g_ms_hi;
static int *g_ms_pc, *g_ms_fa, g_ms_cap;   // the segments as the scan saw them, their pieces, exported alias or not (the maps thread's own)
static vkmb_hist g_ms_ghist;   // the maps inside the guest block by (name, permissions, size), with g_ms_hist (the maps thread's own)
static vkmb_hist g_ms_hist;   // the maps outside the guest block by (name, permissions, size), when DM_VK_MAPS_HIST is on (the maps thread's own)
static int maps_scan(mscan *o, int nseg, uintptr_t glo, uintptr_t ghi, vkmb_hist *hist, vkmb_hist *ghist) {
    memset(o, 0, sizeof *o); if (nseg) memset(g_ms_pc, 0, (size_t)nseg * sizeof *g_ms_pc);
    if (hist) vkmb_hist_reset(hist);
    if (ghist) vkmb_hist_reset(ghist);
    uint64_t pv_hi = 0; char pv_perms[5] = ""; char pv_name[VKMB_NAME] = "";   // the previous map of the guest block
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC); if (fd < 0) return 0;
    static char b[131072]; size_t have = 0; ssize_t k = 0;
    for (;;) {
        if (have == sizeof b) { k = -1; break; }   // a line longer than the buffer: not the maps' text
        if ((k = read(fd, b + have, sizeof b - have)) <= 0) break;
        have += (size_t)k; size_t s = 0;
        for (size_t i = 0; i < have; i++) if (b[i] == '\n') {
            uint64_t a; int kg;
            if (vkmb_line(b + s, i - s, &a, &kg)) {
                o->total++;
                if (a >= glo && a < ghi) { o->guest++; int g = vkmb_seg(g_ms_lo, g_ms_hi, nseg, a); if (g >= 0) { o->placed++; g_ms_pc[g]++; }
                    if (ghist) {
                        vkmb_hist_add(ghist, b + s, i - s);
                        uint64_t lo, hi; char pm[5]; const char *nm; size_t nl; char key[VKMB_NAME];
                        if (vkmb_fields(b + s, i - s, &lo, &hi, pm, &nm, &nl)) {
                            vkmb_norm(nm, nl, key);
                            if (pv_hi == lo) { o->adj_touch++; if (!strcmp(pm, pv_perms) && !strcmp(key, pv_name)) o->adj_same++; }
                            pv_hi = hi; memcpy(pv_perms, pm, 5); memcpy(pv_name, key, VKMB_NAME);
                        }
                    } }
                else { o->out_kgsl += kg; if (hist) vkmb_hist_add(hist, b + s, i - s); }
            }
            s = i + 1;
        }
        memmove(b, b + s, have - s); have -= s;
    }
    close(fd);
    return k == 0;
}
// One segment's CPU map made again in one piece (see above). Caller holds g_pl. 1 = done, 0 = the segment is no longer there as the scan saw it
static int compact(uintptr_t lo, uintptr_t hi) {
    int k = sg_find(lo); if (k < 0 || g_sg[k].lo != lo || g_sg[k].hi != hi) return 0;   // given back (or placed again) since the scan
    // An exported alias (vka_fd_alias.h) is the host's own mmap of the memory's fd, and the driver's map of it lives elsewhere: unmap_placed would take that map
    // down and a placed map is not what the alias is (on a driver without placed maps it lands elsewhere and the host stops). The maps thread never picks one
    if (g_sg[k].fd_alias) return 0;
    VkDeviceMemory mem = g_sg[k].mem; size_t n = hi - lo;
    nvn_dirty_hold((const void *)lo, n);   // (as place: no protection of the tracker's in the range until the swap ends)
    prun pr[MAXRUN]; int npr = prot_runs(lo, hi, pr, MAXRUN), exact = prot_known(pr, &npr, lo, hi);
    swap_begin(lo, hi);
    unmap_placed(mem);   // (the bytes stay in the memory: nothing to copy, and a write before this is not lost)
    sw_hole_check(lo, n, 0, "compacting pool memory");
    int ok = 0; VkResult r = VK_SUCCESS;
    for (int t = 0; t < 2 && !ok; t++) {
        VkMemoryMapPlacedInfoEXT pi = {VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = (void *)lo};
        VkMemoryMapInfoKHR mi = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, .pNext = &pi, .flags = VK_MEMORY_MAP_PLACED_BIT_EXT, .memory = mem, .offset = 0, .size = V.placed_range ? n : VK_WHOLE_SIZE};
        void *q = NULL;
        if (!(r = vk.vkMapMemory2KHR(V.dev, &mi, &q)) && q == (void *)lo) ok = 1;
        else if (!r) unmap_placed(mem);
    }
    // The memory was mapped at this address before; without its map the GPU and the CPU would see different bytes (the segment's lookups still name it)
    if (!ok) die("compacting pool memory %#lx+%#zx: the placed map at the same address failed (%d)", (unsigned long)lo, n, r);
    prefault(lo, hi);   // before any protection splits it (see prefault)
    prot_apply(pr, npr);
    swap_end_ok(exact);
    swap_end();
    nvn_dirty_unhold();
    return 1;
}
// The largest groups of maps outside the guest block (vka_mapbudget.h vkmb_hist), from DM_VK_MAPS_HIST percent of vm.max_map_count (40, the share where the dirty
// tracker starts coarsening; 0 off): when the count climbs past it, at each further 10 % step, and every 30 s while it stays over. The count falls and climbs again
// in cycles, so each climb past the share gets its own lines
static void maps_hist_log(const mscan *m, int pct, int step, int hist_pct, uint64_t now) {
    static int armed = 1, last_step = -1; static uint64_t last_ns;
    if (hist_pct <= 0) return;
    if (pct < hist_pct) { armed = 1; last_step = -1; return; }
    if (!armed && step <= last_step && now - last_ns < 30000000000ull) return;
    const vkmb_hist *h = &g_ms_hist; int idx[10], n = vkmb_hist_top(h, idx, 10), groups = 0;
    for (int i = 0; i < VKMB_HCAP; i++) groups += h->e[i].used;
    VLOGQ(mem, "memory maps outside the guest block: %ld of %ld in all (%d %% of the limit), %.0f MiB, in %d groups of (name, permissions, size)%s; the largest by maps (DM_VK_MAPS_HIST):",
         m->total - m->guest, m->total, pct, h->bytes / 1048576.0, groups, h->dropped ? ", some not sorted: the table is full" : "");
    for (int j = 0; j < n; j++) {
        const vkmb_hent *e = &h->e[idx[j]];
        VLOGQ(mem, "  maps outside #%d: %ld maps (%.1f %%), %.1f MiB: %s %s %s", j + 1, e->n, h->lines ? e->n * 100.0 / h->lines : 0.0, e->bytes / 1048576.0,
             e->perms, vkmb_bucket_name[e->bucket], e->name);
    }
    if (h->dropped) VLOGQ(mem, "  maps outside: %ld maps not sorted (more than %d groups)", h->dropped, VKMB_HCAP);
    {   // the guest block's own: what its maps are (a split from a protection, a fixed map of another flag set, a kgsl piece) and how many neighbours touch
        const vkmb_hist *g = &g_ms_ghist; int gi[10], gn = vkmb_hist_top(g, gi, 10);
        VLOGQ(mem, "memory maps inside the guest block: %ld, %.0f MiB; %ld touch the map before them, %ld of those with the same permissions and name (the kernel merges such neighbours unless their flags or file offsets differ); the largest by maps:",
             m->guest, g->bytes / 1048576.0, m->adj_touch, m->adj_same);
        for (int j = 0; j < gn; j++) {
            const vkmb_hent *e = &g->e[gi[j]];
            VLOGQ(mem, "  maps inside #%d: %ld maps (%.1f %%), %.1f MiB: %s %s %s", j + 1, e->n, g->lines ? e->n * 100.0 / g->lines : 0.0, e->bytes / 1048576.0, e->perms, vkmb_bucket_name[e->bucket], e->name);
        }
        if (g->dropped) VLOGQ(mem, "  maps inside: %ld maps not sorted (more than %d groups)", g->dropped, VKMB_HCAP);
    }
    void vka_pso_builds_log(void); vka_pso_builds_log();   // the compiles running now (the driver's compiler is the suspect for the scudo secondary maps)
    armed = 0; last_step = step; last_ns = now;
}
// hle_svc.c, at the limit: the tracker's protections go, so the pieces they made of the guest's anonymous memory join again (their textures upload again)
void dm_gfx_maps_relief(void) { nvn_dirty_block_at_least((size_t)4 << 20); nvn_dirty_release_all(); }
// Always in the log, once at each further 10 % from 60 % up while the count climbs: how near the limit is, and whose maps they are
static void maps_warn(const mscan *m, int mx, int step, int sorted) {
    static int warned;
    if (step < 6) { if (step < 5) warned = 0; return; }
    if (step <= warned) return;
    warned = step;
    char b[900]; size_t o = 0; b[0] = 0; int idx[5];
    const vkmb_hist *h[2] = {&g_ms_hist, &g_ms_ghist};
    for (int k = 0; k < 2 && sorted; k++) for (int j = 0, n = vkmb_hist_top(h[k], idx, 5); j < n && o < sizeof b; j++) {
        const vkmb_hent *e = &h[k]->e[idx[j]];
        o += (size_t)snprintf(b + o, sizeof b - o, "%s%s%ld %s %s %s", o ? ", " : "; ", k && !j ? "in guest memory " : "", e->n, e->perms, vkmb_bucket_name[e->bucket], e->name);
    }
    VRED("memory maps: %ld of %d, the app ends when it needs one more than that: %ld in placed memory, %ld more in the guest block, %ld outside it%s",
         m->total, mx, m->placed, m->guest - m->placed, m->total - m->guest, b);
}
static int maps_tick(int *line_due) {   // -> the share of the limit in percent
    static uint64_t last_compact_ns, last_line_ns; static int last_step = -1, nred_read, nred_cover;
    int mx = 0; plat_maps_count(&mx);   // (vm.max_map_count, read once)
    uint8_t *gb; size_t gs; void svc_guest_range(uint8_t **base, size_t *size); svc_guest_range(&gb, &gs);
    pthread_rwlock_rdlock(&g_rw);
    int nseg = g_nsg;
    if (nseg > g_ms_cap) { int c = nseg + nseg / 2 + 64; g_ms_lo = realloc(g_ms_lo, (size_t)c * 8); g_ms_hi = realloc(g_ms_hi, (size_t)c * 8); g_ms_pc = realloc(g_ms_pc, (size_t)c * sizeof *g_ms_pc); g_ms_fa = realloc(g_ms_fa, (size_t)c * sizeof *g_ms_fa); g_ms_cap = c; }
    for (int i = 0; i < nseg; i++) { g_ms_lo[i] = g_sg[i].lo; g_ms_hi[i] = g_sg[i].hi; g_ms_fa[i] = g_sg[i].fd_alias; }
    pthread_rwlock_unlock(&g_rw);
    int hist_pct = VKA_ENV("DM_VK_MAPS_HIST", 40);
    mscan m; uint64_t t0 = mono_ns();
    if (!maps_scan(&m, nseg, (uintptr_t)gb, (uintptr_t)gb + gs, hist_pct > 0 ? &g_ms_hist : NULL, hist_pct > 0 ? &g_ms_ghist : NULL) || !m.total) { if (!nred_read++) VRED("memory maps: /proc/self/maps could not be read: the maps budget is off"); return 0; }
    double scan_ms = (mono_ns() - t0) / 1e6;
    atomic_store(&g_maps_n, (int)m.total); atomic_store(&g_maps_max, mx);
    int pct = (int)(m.total * 100 / mx), step = pct / 10, act = 0;
    maps_warn(&m, mx, step, hist_pct > 0);
    size_t want = vkmb_block(m.total, mx, 64 << 10), had = nvn_dirty_block_bytes();
    if (want > had) { nvn_dirty_block_at_least(want); act = 1; }
    long shed = vkmb_shed(m.total, mx, VKA_ENV("DM_VK_MAPS_BUDGET", VKMB_BUDGET_PCT), VKMB_TARGET_PCT);
    int npieced = 0; long inseg = 0; for (int i = 0; i < nseg; i++) if (g_ms_pc[i] > 1) { npieced++; inseg += g_ms_pc[i] - 1; }
    if (shed > 0 && VKA_ENV("DM_VK_MAPS_COMPACT", 1) && mono_ns() - last_compact_ns >= 20000000000ull) {
        int maxn = VKA_ENV("DM_VK_MAPS_COMPACT_N", 8); if (maxn < 1) maxn = 1; if (maxn > 256) maxn = 256;
        int idx[256]; long covered = 0, shed_done = 0; int k = vkmb_pick(g_ms_pc, g_ms_fa, nseg, shed, idx, maxn, &covered), done = 0;
        uint64_t c0 = mono_ns(), bytes = 0;
        for (int j = 0; j < k; j++) {
            pthread_mutex_lock(&g_pl);
            if (compact((uintptr_t)g_ms_lo[idx[j]], (uintptr_t)g_ms_hi[idx[j]])) { done++; shed_done += g_ms_pc[idx[j]] - 1; bytes += g_ms_hi[idx[j]] - g_ms_lo[idx[j]]; }
            pthread_mutex_unlock(&g_pl);
        }
        last_compact_ns = mono_ns(); act = 1;
        VLOGQ(mem, "memory maps: %ld of %d (%d %%), over the budget: %d placed segments (%.0f MiB) made one piece each again, about %ld maps fewer, %.1f ms (their textures upload again)",
             m.total, mx, pct, done, bytes / 1048576.0, shed_done, (mono_ns() - c0) / 1e6);
        if (covered < shed && nred_cover < 4) { nred_cover++;
            VRED("memory maps: %ld of %d, %ld over the target: placed memory's pieces cover only %ld of them (%ld maps in placed memory, %ld more in the guest block, %ld outside it)",
                 m.total, mx, shed, covered, m.placed, m.guest - m.placed, m.total - m.guest); }
        if (covered < shed && (m.guest - m.placed) > 2000) {
            nvn_dirty_release_all();
            act = 1;
            VLOGQ(mem, "memory maps: released dirty tracking protections across all pools to merge %ld guest anonymous maps", m.guest - m.placed);
        }
    }
    uint64_t now = mono_ns();
    if (*line_due || act || step != last_step || now - last_line_ns >= 60000000000ull) {
        VLOGQ(mem, "memory maps: %ld of %d (vm.max_map_count, %d %%): placed memory %ld in %d segments (%d split, %ld pieces more than one each), guest block anonymous %ld, outside the guest block %ld (%ld of them kgsl); dirty tracking by %s%zu KiB; read in %.1f ms (DM_VK_MAPS); the driver's CPU maps kept after vkUnmapMemory %llu of %llu",
             m.total, mx, pct, m.placed, nseg, npieced, inseg, m.guest - m.placed, m.total - m.guest, m.out_kgsl,
             nvn_dirty_block_bytes() ? "blocks of " : "pages of ", nvn_dirty_block_bytes() ? nvn_dirty_block_bytes() >> 10 : (size_t)getpagesize() >> 10, scan_ms,
             (unsigned long long)atomic_load(&g_um_kept), (unsigned long long)atomic_load(&g_um_n));
        void vka_hostmem_log(void); vka_hostmem_log();   // the live Vulkan objects and the heap beside the maps (vka_hostmem.c): who holds the scudo blocks and kgsl maps
        last_line_ns = now; last_step = step; *line_due = 0;
    }
    maps_hist_log(&m, pct, step, hist_pct, now);
    return pct;
}
// As at the end of the boot hold, ask the allocator for whole free pages. A
// purge need not change fordblks. Wait for another rise from its low point
// before trying again. Only the maps thread, outside the renderer's locks.
static void heap_pressure(void) {
    static uint64_t base, last;
    if (!vka_strong_pressed() || !vklr_strong(VKA_ENV("DM_VK_RAM_SAVER", 0))) return;
    int mb = VKA_ENV("DM_VK_MALLOC_PURGE_MB", 64);
    if (mb <= 0) return;
    struct mallinfo mi = mallinfo();
    if (mi.fordblks < base) base = mi.fordblks;
    if (mi.fordblks - base < ((uint64_t)mb << 20)) return;
    uint64_t t = mono_ns();
    if (last && t - last < 30000000000ull) return;
    base = mi.fordblks; last = t;
    uint64_t a, w, a1, w1;
    int before = vkrs_status(&a, &w);
    t = mono_ns();
    int ok = mallopt(M_PURGE, 0);
    double ms = (mono_ns() - t) / 1e6;
    int after = vkrs_status(&a1, &w1);
    VLOGQ(mem, "Strong: malloc purge %d, %.1f MiB free, %.1f MiB live, RssAnon %.1f -> %.1f MiB, VmSwap %.1f -> %.1f MiB, %.2f ms",
          ok, mi.fordblks / 1048576.0, mi.uordblks / 1048576.0, before ? a / 1048576.0 : -1, after ? a1 / 1048576.0 : -1,
          before ? w / 1048576.0 : -1, after ? w1 / 1048576.0 : -1, ms);
}
static void *maps_main(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk-maps");
    int line_due = 1, pct = 0;
    for (;;) {
        int s = VKA_ENV("DM_VK_MAPS_PERIOD_S", 5); if (s < 1 || pct >= 50) s = 1;   // (an area load took 15,000 in under 5 s)
        sleep((unsigned)s);
        pct = maps_tick(&line_due);
        heap_pressure();
    }
    return NULL;
}
static void maps_start_once(void) {
    if (!VKA_ENV("DM_VK_MAPS", 1)) { VLOG("DM_VK_MAPS=0: the memory maps are not counted (no budget for the dirty tracker, no compaction)"); return; }
    pthread_t th; if (pthread_create(&th, NULL, maps_main, NULL)) { VRED("memory maps: the counting thread did not start"); return; }
    pthread_detach(th);
}
void maps_start(void) { static pthread_once_t o = PTHREAD_ONCE_INIT; pthread_once(&o, maps_start_once); }

// The `[mem] rss:` line (vka_rsslog.h; docs/reference/memory.md "A per-category RSS line"): where the process's RAM is, by category, every DM_MEM_RSSLOG seconds (off unless set)
// and at the first frame the game presents. Its own thread, never the render thread: /proc/self/smaps costs tens of ms with tens of thousands of maps and holds the
// address space's lock for each read, so it is read once a minute, in one pass of 128 KiB reads with no allocation
static void rss_slurp(const char *path, char *b, size_t n) {
    b[0] = 0; int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) return;
    size_t have = 0; ssize_t k; while (have + 1 < n && (k = read(fd, b + have, n - 1 - have)) > 0) have += (size_t)k;
    close(fd); b[have] = 0;
}
_Atomic uint64_t fresh_committed, fresh_calls, fresh_wait, fresh_failed;
static void rss_log(const char *why) {
    uint8_t *gb; size_t gs; void svc_guest_range(uint8_t **base, size_t *size); svc_guest_range(&gb, &gs);
    static char buf[131072], roll[2048], mi[4096], line[1536];
    vkrs_t st; vkrs_init(&st);
    int fd = open("/proc/self/smaps", O_RDONLY | O_CLOEXEC); if (fd < 0) return;
    size_t have = 0; ssize_t k; uint64_t t0 = mono_ns();
    for (;;) {
        if (have == sizeof buf) have = 0;   // a line longer than the buffer is not smaps' text: dropped
        if ((k = read(fd, buf + have, sizeof buf - have)) <= 0) break;
        have += (size_t)k; size_t s = 0;
        for (size_t i = 0; i < have; i++) if (buf[i] == '\n') { vkrs_line(&st, (uint64_t)(uintptr_t)gb, (uint64_t)(uintptr_t)gb + gs, buf + s, i - s); s = i + 1; }
        memmove(buf, buf + s, have - s); have -= s;
    }
    close(fd);
    double ms = (mono_ns() - t0) / 1e6;
    rss_slurp("/proc/self/smaps_rollup", roll, sizeof roll); rss_slurp("/proc/meminfo", mi, sizeof mi);
    vkrs_format(line, sizeof line, &st, roll, mi);
    LOGQ(mem, "[mem] rss: %s; read in %.0f ms (%s, DM_MEM_RSSLOG)", line, ms, why);
    if (atomic_load(&fresh_committed) || atomic_load(&fresh_failed))
        LOGQ(mem, "[mem] alias trial cumulative %llu KiB in %llu mappings, %llu failures, %.1f ms setup",
             (unsigned long long)atomic_load(&fresh_committed) / 1024, (unsigned long long)atomic_load(&fresh_calls),
             (unsigned long long)atomic_load(&fresh_failed), atomic_load(&fresh_wait) / 1e6);
}
static void *rss_main(void *arg) {
    int period = (int)(intptr_t)arg;
    pthread_setname_np(pthread_self(), "vk-rss");
    uint64_t vka_frame(void); int first = 0; uint64_t last = mono_ns();
    for (;;) {
        sleep(1);
        uint64_t now = mono_ns();
        if (!first && vka_frame() > 0) { first = 1; last = now; rss_log("first frame"); }
        else if (now - last >= (uint64_t)period * 1000000000ull) { last = now; rss_log("periodic"); }
    }
    return NULL;
}
static void rss_start_once(void) {
    const char *e = getenv("DM_MEM_RSSLOG");
    int period = e ? atoi(e) : 0;
    if (period <= 0) return;
    pthread_t th;
    if (!pthread_create(&th, NULL, rss_main, (void *)(intptr_t)period)) pthread_detach(th);
}
void rss_start(void) { static pthread_once_t o = PTHREAD_ONCE_INIT; pthread_once(&o, rss_start_once); }

// The hook hle_svc.c calls when it gives guest memory back (weak no-op there; its region and open hooks stay the weak no-ops)
int dm_gfx_guest_release(uintptr_t lo, uintptr_t hi, int (*replace)(uintptr_t, uintptr_t)) {
    if (vka_mem_release(lo, hi)) return 1;
    if (!give_async()) return replace(lo, hi);
    pthread_mutex_lock(&g_pl);
    give_map_wait(lo, hi, 0);
    int r = replace(lo, hi);
    pthread_mutex_unlock(&g_pl);
    return r;
}
// A guest code address as module and offset (log lines; vka_draw.c's dispatch census): 0 = in no module
int vka_mod_off(uint64_t addr, const char **name, uint64_t *off) {
    module_t *m = addr ? module_of((const void *)(uintptr_t)addr) : NULL;
    if (!m) return 0;
    *name = m->name; *off = addr - (uint64_t)(uintptr_t)m->base; return 1;
}
#endif
