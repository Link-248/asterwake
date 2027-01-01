// Guest memory, one part: pools backed by a file, so untouched pages can leave memory (DM_MEM_FILEBACK), and copies that keep fresh pages out of it
#if defined(__ANDROID__)
#include "vka_mem_parts.h"
// ---------- File-backed pools (DM_MEM_FILEBACK; vka_fileback.h) ----------
// From Anka Native (EddizEge's MIT fork, v0.2.2; NOTICE.md). DM_MEM_FILEBACK (read once; default 1, every game; 0 turns it off): a memory pool of the kinds
// DM_MEM_FILEBACK_KINDS names (default "shader,texture" with RAM saver, "shader" otherwise; 16 GB since 2026-12-11, smaller devices since 2026-12-31: Ocarina of Time's 14-minute route wrote 46 GB to flash, 0.6 GB
// with texture pools in RAM, and its worst frame fell from 90 to 67 ms on 16 GB; "shader" = shader code only, the launcher's Advanced › Textures in storage Off) becomes, at
// nvnMemoryPoolInitialize (hle_nvn.c, after mtl_pool_add), a MAP_SHARED mapping of an unlinked sparse file in TMPDIR (the app's cache folder) instead of private anonymous
// memory, by the swap the placements use: the range read-only (writers wait in the fault hook and the pre-write hook), the pages that hold data copied into the file's
// mapping elsewhere, that mapping moved over the range with mremap, the protections put back. Why: a pool the GPU is not given is written once and read rarely on the CPU
// (the host hashes shader code, vka_tex.c reads texture storage to make its images), and as anonymous memory under pressure it sits in zram, which keeps ~0.6-0.7 of each
// byte in RAM; as clean file pages the kernel drops it and reads it back from flash when touched. Only pools the GPU has not been given: one placed later (mtl_pool_need)
// has its pages replaced by the placed map as any pool's (the bytes copied first), and that part of the file is punched out (fb_placed). At nvnMemoryPoolFinalize
// (mtl_pool_del) what is still the file's goes back to anonymous memory with its bytes (the file's data extents) and the file range is punched; a release of guest memory
// under it (vka_mem_release) drops it (the host maps fresh pages there next). Kinds: shader = NVN_MEMORY_POOL_FLAGS_SHADER_CODE; texture = any other pool of
// DM_MEM_FILEBACK_MB (64) MiB or more that is neither virtual, physical nor compressible (a game's large texture pools: each area load writes what it streams into them to
// flash). Texture pools were a per-game choice until 2026-12-08; as anonymous memory they went to zram: Mario Kart World on the AYN Thor, 12 min in its menus, 4.6 GiB anonymous
// and 0.85 GiB swapped, against 3.1 GiB and none with them in the file (2.5 GiB of pools), frame times the same (docs/reference/memory.md). The shader kind needs a shader-code pool that stays unplaced: nvn_pools.c "Shader-code pools" (DM_VK_PLACE_SHADER_POOLS=0, the default)
// places one only for a command that hands the GPU data in it, not for the program addresses the game takes; with DM_VK_PLACE_SHADER_POOLS=1 its address places it and
// punches it out of the file at once, so the kind is off then (the copy and the flash writes would be for nothing). Shader code is written once per load and read on the
// CPU only (keys_hash), so its flash writes are about the game's shader code a boot. A failure
// leaves the range anonymous with its bytes ([RED] line), never half moved. Logged: each pool moved and given back (the first 8, then every 64th), the MiB moved and read
// back, the file's blocks on disk, the process's write_bytes since the first move (all of its writes to storage, not only these), the failures
pthread_mutex_t g_fbmu = PTHREAD_MUTEX_INITIALIZER;   // the table and the file's size; lock order g_pl, then g_fbmu (never held across a swap)
vkfb_tab g_fb;
static _Atomic int g_fb_n;            // pieces still mapped from the file (g_fb_n: their count, read without the lock)
// Experimental storage for fully new alias pages on Strong. Unlinked, bounded, single-use extents. A placement or a
// release replaces the VMA normally. Nothing can reclaim or recycle a live file offset.
// Called under the SVC mapping lock. No storage reservation under the renderer lock.
static int fresh_alias_fd(void) {
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir) return -1;
    char tmp[512];
    int len = snprintf(tmp, sizeof tmp, "%s/aw-alias-XXXXXX", dir);
    if (len <= 0 || (size_t)len >= sizeof tmp) return -1;
    int fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) return -1;
    struct statvfs st;
    if (unlink(tmp) || fstatvfs(fd, &st) || (uint64_t)st.f_bavail * st.f_frsize < (8ull << 30)) {
        close(fd);
        return -1;
    }
    return fd;
}
int dm_gfx_fresh_alias(uintptr_t lo, size_t n) {
    static int fd = -2;
    static uint64_t reserved, next;
    const uint64_t limit = 1280ull << 20;
    if (n < 65536 || n > limit - next || ((lo | n) & 4095) || lo < g_give_region[1].lo ||
        lo >= g_give_region[1].hi || n > g_give_region[1].hi - lo || !vka_ok()) return 0;
    if (fd == -2) fd = fresh_alias_fd();
    if (fd < 0) return 0;
    uint64_t t = mono_ns();
    if (next + n > reserved) {
        uint64_t block = 16ull << 20;
        uint64_t end = (next + n + block - 1) & ~(block - 1);
        if (vkfb_alloc(fd, &reserved, end - reserved) < 0) {
            close(fd); fd = -1;
            atomic_fetch_add(&fresh_failed, 1);
            return 0;
        }
    }
    uintptr_t hi = lo + n;
    pthread_mutex_lock(&g_pl);
    // A detached placement can still be publishing bytes, even with synchronous give-back.
    give_map_wait(lo, hi, 0);
    int si = sg_find(hi - 1);
    pthread_mutex_lock(&g_fbmu);
    int busy = (si >= 0 && g_sg[si].hi > lo) || vkfb_overlaps(&g_fb, lo, hi);
    pthread_mutex_unlock(&g_fbmu);
    int opened = 0;
    if (!busy) {
        void *p = mmap((void *)lo, n, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED, fd, (off_t)next);
        if (p == (void *)lo) {
            next += n;
            atomic_fetch_add(&fresh_committed, n);
            atomic_fetch_add(&fresh_calls, 1);
            opened = 1;
        } else {
            // MAP_FIXED failure may leave a hole. Only uncommitted host pages qualify.
            atomic_fetch_add(&fresh_failed, 1);
            close(fd); fd = -1;
            p = mmap((void *)lo, n, PROT_READ | PROT_WRITE, PLAT_GUEST_MAP | MAP_FIXED, -1, 0);
            opened = p == (void *)lo ? 1 : -1;
            if (opened > 0) plat_mem_name_guest(p, n);
        }
        if (opened > 0) dm_prot_known(lo, n, PROT_READ | PROT_WRITE);
    }
    int err = errno;
    pthread_mutex_unlock(&g_pl);
    atomic_fetch_add(&fresh_wait, mono_ns() - t);
    if (opened < 0) errno = err;
    return opened;
}
static vkfb_pages g_fb_pages;   // published with the first g_fb_n, for the memcpy counters only
static void fr_report(void);
static void fb_copy_init(void) {
    uint8_t *gb; size_t gs; void svc_guest_range(uint8_t **base, size_t *size); svc_guest_range(&gb, &gs);
    g_fb_pages.bits = calloc((gs / VKFB_PG + 63) / 64, sizeof *g_fb_pages.bits);
    if (g_fb_pages.bits) { g_fb_pages.lo = (uintptr_t)gb; g_fb_pages.hi = (uintptr_t)gb + gs; }
    else VRED("file-backed pools: no memory for the source and small copy counters");
}
vkfb_tab g_fbk;   // with DM_MEM_KEEP: each moved pool's file range [lo, hi) and its kind in off (1 shader, 2 texture); file offsets are never reused (under g_fbmu)
static vkfb_notes g_fb_notes;   // under g_fbmu
int g_fb_fd = -2, g_fb_pm = -2, g_fb_err;
static uint64_t g_fb_next;
static struct { uint64_t pools, moved, kept, back, cut, fails, back_fails, gone; int64_t wb0; } g_fbs;   // kept: of moved, bytes left in memory at the move (fb_keep)
static int g_fb_follow;   // the texture kind follows RAM saver (nothing else was asked for)
static int fb_kinds(void) {   // bit 1 shader, bit 2 texture; 0 off
    static int v = -1;
    const char *rs = getenv("DM_VK_RAM_SAVER"); int saver = rs && atoi(rs) > 0;
    if (v >= 0) return g_fb_follow && saver ? v | 2 : v;   // (RAM saver came on by itself, DM_VK_RAM_SAVER_AUTO: the pools made from then on go to the file)
    const char *e = getenv("DM_MEM_FILEBACK"), *k = getenv("DM_MEM_FILEBACK_KINDS");
    int on = e && *e ? atoi(e) > 0 : 1; v = 0;   // (default on: both kinds)
    // pagemap and mincore count kernel pages. A fixed move of part of one could also replace neighbouring guest bytes.
    if (on && sysconf(_SC_PAGESIZE) != VKFB_PG) {
        VLOG("file-backed pools: need %d-byte host pages, keeping pools in memory", VKFB_PG);
        return 0;
    }
    g_fb_follow = on && !(k && *k);   // (the texture kind with RAM saver only: a game that streams into these pools wrote 130 to 300 GB an hour to flash)
    if (on) { const char *ks = k && *k ? k : saver ? "shader,texture" : "shader"; v = (strstr(ks, "shader") ? 1 : 0) | (strstr(ks, "texture") ? 2 : 0);
              if ((v & 1) && !nvn_shader_pools_deferred()) { v &= ~1; VLOG("file-backed pools: shader kind off: DM_VK_PLACE_SHADER_POOLS=1 places shader-code pools for their address"); }
              if (v) VLOGQ(mem, "file-backed pools (DM_MEM_FILEBACK): %s%s%s (DM_MEM_FILEBACK_KINDS=%s), an unlinked file in %s", v & 1 ? "shader-code pools" : "", v == 3 ? " and " : "",
                   v & 2 ? "texture pools (large: flash writes at every area load)" : "", ks, getenv("TMPDIR") ? getenv("TMPDIR") : "(no TMPDIR: off)");
              if (!v && !strstr(ks, "shader") && !strstr(ks, "texture")) VRED("DM_MEM_FILEBACK_KINDS=%s names no kind (shader, texture): file-backed pools stay off", ks); }
    return v;
}
// A large texture pool on a device of 8 GB or less that would leave under 2 GiB available in memory, nothing chosen for RAM saver: it comes on now and the pool goes to
// the file. At 350 MiB (vklr_auto) the pool would long be in memory
static int fb_saver(uint64_t size) {
    const char *rs = getenv("DM_VK_RAM_SAVER");
    if (!g_fb_follow || (rs && *rs) || VKA_ENV("DM_VK_RAM_SAVER_AUTO", 1) <= 0 || !vktl_8gb(vka_mem_total())) return 0;
    int64_t avail = rk_avail_mb();
    if (vkrk_keep_at_move(avail, size, 2048) || setenv("DM_VK_RAM_SAVER", "1", 1)) return 0;
    atomic_fetch_add(&vka_env_gen, 1);
    VLOGQ(mem, "RAM saver: on by itself for the rest of this run, a texture pool of %.0f MiB with MemAvailable %lld MiB (DM_VK_RAM_SAVER_AUTO)", size / 1048576.0, (long long)avail);
    return 1;
}
static int64_t proc_write_bytes(void) {   // /proc/self/io write_bytes, -1 unknown
    FILE *f = fopen("/proc/self/io", "re"); if (!f) return -1;
    char ln[128]; long long v = -1; while (fgets(ln, sizeof ln, f)) if (sscanf(ln, "write_bytes: %lld", &v) == 1) break;
    fclose(f); return v;
}
static void fb_line(char *b, size_t n) {   // (caller holds g_fbmu) the state for the log lines
    int64_t d = g_fb_fd >= 0 ? vkfb_disk(g_fb_fd) : -1, wb = proc_write_bytes();
    snprintf(b, n, "%d pieces, %.1f MiB file-backed; moved %.1f MiB in %llu pools (%.1f MiB of it kept in memory), read back %.1f MiB, %.1f MiB cut by placements or releases; file blocks %.1f MiB (reserved at each move, written or not); process write_bytes %.1f MiB since the first; %llu failures",
             g_fb.n, vkfb_tab_bytes(&g_fb) / 1048576.0, g_fbs.moved / 1048576.0, (unsigned long long)g_fbs.pools, g_fbs.kept / 1048576.0, g_fbs.back / 1048576.0, g_fbs.cut / 1048576.0, d >= 0 ? d / 1048576.0 : -1.0,
             wb >= 0 && g_fbs.wb0 >= 0 ? (wb - g_fbs.wb0) / 1048576.0 : -1.0, (unsigned long long)(g_fbs.fails + g_fbs.back_fails));
}
int dm_gfx_fileback_line(char *b, size_t n) {   // hle_nvn.c shp_report: the totals line (0: no pool was moved and none failed)
    pthread_mutex_lock(&g_fbmu);
    int any = g_fbs.pools || g_fbs.fails; if (any) fb_line(b, n);
    pthread_mutex_unlock(&g_fbmu);
    if (any) fr_report();   // also when all the copies were small or only read from the file
    return any;
}
// The file-backed pools' bytes, for the texture cache's RAM rule (vka_tex.c img_limit_update, under g_tmu): a trylock, so no lock order with g_fbmu is made; a busy table
// answers with the last value
uint64_t vka_fileback_bytes(void) {
    static _Atomic uint64_t last;
    if (!pthread_mutex_trylock(&g_fbmu)) { atomic_store(&last, vkfb_tab_bytes(&g_fb)); pthread_mutex_unlock(&g_fbmu); }
    return atomic_load(&last);
}
// The readable runs of a range (vka_fileback.h's copies): 0 = a run is not mapped or the runs were not read (not moved then)
static int fb_runs(uintptr_t lo, uintptr_t hi, prun *pr, int *npr, vkfb_run *rr, int *nrr) {
    *npr = prot_runs(lo, hi, pr, MAXRUN); *nrr = 0;
    if (!prot_known(pr, npr, lo, hi)) return 0;
    for (int i = 0; i < *npr; i++) if (pr[i].prot & PROT_READ) rr[(*nrr)++] = (vkfb_run){pr[i].lo, pr[i].hi};
    return 1;
}
// DM_MEM_FILEBACK_KEEP_MB (read once; default 2048; 0 = never, every move writes its pages out and drops them as before 2026-11-24): a pool moved to the file keeps its
// pages in memory when MemAvailable, less the pool's size (the file's copy stands beside the pool's own pages until the move), is at least this many MiB
// (vka_reskeep.h vkrk_keep_at_move). The drop was there for the RAM the copy doubled (vka_fileback.h vkfb_to_file) and it cost the move a wait for flash on the game's
// thread (Ocarina of Time on the AYN Thor: 217 MiB of a 232 MiB pool in 430 ms, and 1-16 ms for a shader-code pool of under a MiB) and every later reader a read back
// from flash: 506 of the 607 MiB moved in one session were placed afterwards (the placement's copy took them through major faults: 6,808 in the frame that placed a
// 214 MiB piece), and an image's first upload read the rest on the replay thread. Kept pages are clean file pages once written back, so the kernel still drops them
// when it needs the room, which is what the file is for. MemAvailable is read at most once a second (caller holds g_pl)
static int fb_keep(uint64_t size, int64_t *avail_out) {
    static int64_t mb = -1, avail = -1; static uint64_t t_read;
    if (mb < 0) { const char *e = getenv("DM_MEM_FILEBACK_KEEP_MB"); mb = e && *e && atoll(e) >= 0 ? atoll(e) : 2048; }
    uint64_t now = mono_ns();
    if (mb > 0 && (!t_read || now - t_read >= 1000000000ull)) { avail = rk_avail_mb(); t_read = now; }
    *avail_out = avail;
    return vkrk_keep_at_move(avail, size, mb);
}
// Whether the storage holds size bytes more and FB_FREE for the rest of the phone (a game's save too). Unknown: the file's own growth decides
#define FB_FREE (512ull << 20)
#define FB_PART (64ull << 20)   // the smallest part a pool is halved to
static int fb_room(uint64_t size) {
    struct statvfs v;
    return fstatvfs(g_fb_fd, &v) || (uint64_t)v.f_bavail * v.f_frsize >= size + FB_FREE;
}
static void fb_stays(uintptr_t lo, uint64_t size, const char *what, int placed, int over, int no_slot, int err) {   // the log line for a pool that did not go to the file
    if (g_fb_fd >= 0 && (placed || over)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(mem, "file-backed pools: pool %#lx+%#llx (%s) %s: stays as it is", (unsigned long)lo, (unsigned long long)size, what,
                                                                                 placed ? "is placed memory already" : "may overlap a file-backed piece"); }
    else if (no_slot) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("file-backed pools: no room in the table: pool stays anonymous"); }
    else if (g_fb_fd >= 0) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("file-backed pools: pool %#lx+%#llx (%s): the file did not grow (%s): stays anonymous memory", (unsigned long)lo, (unsigned long long)size, what, strerror(err)); }
}
// Nearly full storage: as much of a pool as fits goes to the file, not all or nothing (2.4 GiB of textures stayed in memory on full 8 GB phones)
void dm_gfx_pool_fileback(const void *mem, uint64_t size, int kind);
static void fb_halves(const void *mem, uint64_t size, int kind) {
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 2) VLOGQ(mem, "file-backed pools: pool %p+%#llx is larger than the free storage: moved by parts as far as they fit", mem, (unsigned long long)size);
    uint64_t half = size / 2 & ~(uint64_t)(VKFB_PG - 1);
    dm_gfx_pool_fileback(mem, half, kind);
    dm_gfx_pool_fileback((const char *)mem + half, size - half, kind);
}
void dm_gfx_pool_fileback(const void *mem, uint64_t size, int kind) {   // hle_nvn.c nvnMemoryPoolInitialize, after mtl_pool_add; kind 1 shader code, 2 other
    int k = fb_kinds(); if (!size || (!(k & kind) && kind != 2)) return;
    if (kind == 2) { static int64_t mb = -1; if (mb < 0) { const char *e = getenv("DM_MEM_FILEBACK_MB"); mb = e && *e ? atoll(e) : 64; } if (size < (uint64_t)mb << 20 || (!(k & 2) && !fb_saver(size))) return; }
    uintptr_t lo = (uintptr_t)mem, hi = lo + size; const char *what = kind == 1 ? "shader code" : "texture";
    if ((lo | size) & (VKFB_PG - 1)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOGQ(mem, "file-backed pools: pool %#lx+%#llx is not page aligned: stays anonymous", (unsigned long)lo, (unsigned long long)size); return; }
    uint64_t t0 = mono_ns();
    pthread_mutex_lock(&g_pl);   // no placement over it meanwhile
    if (give_async()) give_map_wait(lo, hi, 0);
    int si = sg_find(hi - 1), placed = si >= 0 && g_sg[si].hi > lo;   // (the last segment starting below hi: segments are disjoint and sorted)
    pthread_mutex_lock(&g_fbmu);
    if (vkfb_noted(&g_fb_notes, lo, hi)) {   // (a pool here was moved and then placed: vkfb_notes)
        static uint64_t n; uint64_t c = ++n; pthread_mutex_unlock(&g_fbmu); pthread_mutex_unlock(&g_pl);
        if (c <= 4 || !(c & (c - 1))) VLOGQ(mem, "file-backed pools: pool %#lx+%#llx (%s) stays anonymous, one here was placed after its move (%llu so far)", (unsigned long)lo, (unsigned long long)size, what, (unsigned long long)c);
        return;
    }
    int over = vkfb_overlaps(&g_fb, lo, hi);
    if (g_fb_fd == -2) {
        fb_copy_init();
        const char *dir = getenv("TMPDIR"); g_fb_fd = dir && *dir ? vkfb_open(dir, &g_fb_err) : (g_fb_err = ENOENT, -1);
        g_fb_pm = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC); g_fbs.wb0 = proc_write_bytes();
        if (g_fb_fd < 0) VRED("file-backed pools: no unlinked file in TMPDIR %s (%s): pools stay anonymous memory", dir ? dir : "(unset)", strerror(g_fb_err));
        else VLOGQ(mem, "file-backed pools: unlinked file in %s (descriptor %d)%s", dir, g_fb_fd, g_fb_pm < 0 ? "; /proc/self/pagemap not readable: every readable page of a pool is looked at (zero pages still skipped)" : "");
    }
    // Reserve the entry before touching guest bytes. An allocation failure
    // from the staging mmap leaves the original range intact and the file empty.
    int no_slot = g_fb_fd >= 0 && !placed && !over && !vkfb_tab_room(&g_fb, 1);
    int64_t off = g_fb_fd < 0 || placed || over || no_slot ? -1 : !fb_room(size) ? -ENOSPC : vkfb_alloc(g_fb_fd, &g_fb_next, size);
    int halve = off == -ENOSPC && size >= 2 * FB_PART;
    if (off >= 0) g_fb.reserved = 1;
    else if (g_fb_fd >= 0 && !placed && !over && !halve) g_fbs.fails++;
    pthread_mutex_unlock(&g_fbmu);
    if (off < 0) {
        pthread_mutex_unlock(&g_pl);
        if (halve) fb_halves(mem, size, kind);
        else fb_stays(lo, size, what, placed, over, no_slot, (int)-off);
        return;
    }
    nvn_dirty_hold(mem, size);   // (as place: the tracker's protections must not change under the swap)
    prun pr[MAXRUN]; vkfb_run rr[MAXRUN]; int npr, nrr, r = -EFAULT, lost = 0; uint64_t copied = 0;
    int known = fb_runs(lo, hi, pr, &npr, rr, &nrr), exact = known; int64_t avail = -1; int keep = known && fb_keep(size, &avail);
    if (known) {
        swap_begin(lo, hi);
        prot_readonly(pr, npr);   // writers wait in the fault hook from here
        // A clean, reclaimed file page may have neither the present nor the swap bit.
        // Preserve the data even if the trial stopped reserving storage earlier.
        int trial = atomic_load(&fresh_committed) && lo < g_give_region[1].hi && hi > g_give_region[1].lo;
        r = vkfb_to_file(g_fb_fd, (uint64_t)off, lo, size, rr, nrr, trial ? -1 : g_fb_pm, keep, &copied, &lost);
        if (lost > 0) plat_mem_name_guest((void *)lo, size);   // (mapped again as anonymous memory from the copy)
        if (!r || lost > 0) prot_apply(pr, npr);   // the new mapping is read-write: the protections the range had
        else if (!lost) for (int i = 0; i < npr; i++) sw_mprotect(pr[i].lo, pr[i].hi - pr[i].lo, pr[i].prot);   // not moved: the old pages, their protections back
        swap_end_ok(exact && !lost);
        swap_end();
    }
    // Publish before allowing a placement to replace these pages.
    pthread_mutex_lock(&g_fbmu);
    g_fb.reserved = 0;
    if (!r) {
        vkfb_tab_insert(&g_fb, lo, hi, (uint64_t)off);
        vkfb_moved(&g_fb_notes, lo, hi, (uint64_t)off);
        vkfb_mark(&g_fb_pages, lo, hi, 1);
    }
    int nlog = 0; if (!r) { g_fbs.pools++; g_fbs.moved += copied; if (keep) g_fbs.kept += copied; atomic_store(&g_fb_n, g_fb.n); nlog = g_fbs.pools <= 8 || !(g_fbs.pools & 63); } else g_fbs.fails++;
    if (!r && rk_on()) vkfb_tab_add(&g_fbk, (uintptr_t)off, (uintptr_t)off + size, (uint64_t)kind);   // (the keeper's log by kind; a table that cannot grow only loses the kind)
    if (r && lost >= 0) vkfb_punch(g_fb_fd, (uint64_t)off, size);
    pthread_mutex_unlock(&g_fbmu);
    nvn_dirty_unhold();
    pthread_mutex_unlock(&g_pl);
    char st[400];
    if (r || nlog) { pthread_mutex_lock(&g_fbmu); fb_line(st, sizeof st); pthread_mutex_unlock(&g_fbmu); }
    if (lost < 0) VRED("file-backed pools: guest range %#lx+%#llx unmapped after failed recovery (%s), file extent retained at %#llx",
                       (unsigned long)lo, (unsigned long long)size, strerror(-r), (unsigned long long)off);
    else if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8)
        VRED("file-backed pools: pool %#lx+%#llx (%s) not moved: %s%s; it stays anonymous memory with its bytes. %s", (unsigned long)lo, (unsigned long long)size, what,
             known ? strerror(-r) : "its protections were not read or a page of it is not mapped", lost ? " (the range was taken down by the failed mremap and mapped again from the copy)" : "", st); }
    else if (nlog) VLOGQ(mem, "file-backed pools: pool %#lx+%.1f MiB (%s): %.1f MiB of data moved to the file (%.1f ms; %s, MemAvailable %lld MiB); %s", (unsigned long)lo, size / 1048576.0, what, copied / 1048576.0, (mono_ns() - t0) / 1e6,
                   keep ? "its pages kept in memory" : "its pages written out and dropped", (long long)avail, st);
    if (!r) sync_file_range(g_fb_fd, off, (off64_t)size, SYNC_FILE_RANGE_WRITE);   // its dirty pages start to go to flash now (no wait), so they are clean, and droppable, sooner
    if (!r) rk_start();
}
// Remove one piece at a time under g_fbmu. A release cannot depend on
// allocating a list of old mappings: the guest can reuse these addresses.
// Pieces cut out of the file on a thread of their own (vk-cut). The kernel waits there until the pages still going to flash are written: 8 to 20 ms a pool on the game's
// thread, with every other placement waiting for g_pl (EVERSPACE 2, Sparking! Zero; 2026-12-25). A range of the file is never given out again (g_fb_next), so late is as good.
// The wait comes first and by itself: the cut holds the file's lock, which a fault in another piece needs. Full, or no thread: cut here
static struct { uint64_t off, n; } g_cut[256];
static int g_ncut, g_cut_on;   // under g_cutmu; g_cut_on: 1 running, -1 the thread did not start
static pthread_mutex_t g_cutmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cutcv = PTHREAD_COND_INITIALIZER;
static void *cut_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-cut");
    for (;;) {
        pthread_mutex_lock(&g_cutmu);
        while (!g_ncut) pthread_cond_wait(&g_cutcv, &g_cutmu);
        uint64_t off = g_cut[g_ncut - 1].off, n = g_cut[g_ncut - 1].n; g_ncut--;
        pthread_mutex_unlock(&g_cutmu);
        sync_file_range(g_fb_fd, (off64_t)off, (off64_t)n, SYNC_FILE_RANGE_WAIT_BEFORE);
        vkfb_punch(g_fb_fd, off, n);
    }
    return NULL;
}
static void fb_cut(uint64_t off, uint64_t n) {   // caller holds g_fbmu
    pthread_mutex_lock(&g_cutmu);
    if (!g_cut_on) { pthread_t th; g_cut_on = pthread_create(&th, NULL, cut_main, NULL) ? -1 : 1; if (g_cut_on > 0) pthread_detach(th); }
    int queued = g_cut_on > 0 && g_ncut < (int)(sizeof g_cut / sizeof *g_cut);
    if (queued) { g_cut[g_ncut].off = off; g_cut[g_ncut++].n = n; pthread_cond_signal(&g_cutcv); }
    pthread_mutex_unlock(&g_cutmu);
    if (!queued) vkfb_punch(g_fb_fd, off, n);
}
static int fb_take(uintptr_t lo, uintptr_t hi, int back, vkfb_piece *piece) {
    uintptr_t end;
    int r = vkfb_take(&g_fb, lo, hi, back, piece, &end);
    if (r <= 0) return r;
    vkfb_mark(&g_fb_pages, piece->lo, end, 0);
    if (end > piece->hi) VRED("file-backed pools: split allocation failed, tail %#lx-%#lx remains mapped but untracked",
                              (unsigned long)piece->hi, (unsigned long)end);
    if (!back) {
        fb_cut(piece->off, piece->hi - piece->lo);
        g_fbs.cut += piece->hi - piece->lo;
    }
    return 1;
}
void fb_forget(uintptr_t lo, uintptr_t hi) {
    pthread_mutex_lock(&g_fbmu);
    vkfb_forget(&g_fb_notes, lo, hi);
    pthread_mutex_unlock(&g_fbmu);
}
// A placement replaced [lo, hi) (caller holds g_pl).
void fb_placed(uintptr_t lo, uintptr_t hi) {
    if (!atomic_load_explicit(&g_fb_n, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_fbmu);
    vkfb_piece piece; int k = 0;
    while (fb_take(lo, hi, 0, &piece) > 0) {
        k++;
        vkfb_placed(&g_fb_notes, piece.lo, piece.hi, piece.off);
    }
    atomic_store(&g_fb_n, g_fb.n);
    pthread_mutex_unlock(&g_fbmu);
    if (k) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(mem, "file-backed pools: placement %#lx-%#lx took %d file-backed piece%s (punched out of the file)", (unsigned long)lo, (unsigned long)hi, k, k == 1 ? "" : "s"); }
}
// [lo, hi) finalized (back: its pieces go back to anonymous memory, with their bytes) or released by the host (back 0: dropped, the host maps fresh pages there)
void fb_gone(uintptr_t lo, uintptr_t hi, int back) {
    if (!atomic_load_explicit(&g_fb_n, memory_order_relaxed) || hi <= lo) return;
    uint64_t t0 = mono_ns(), rb = 0;
    int k = 0, failed = 0, lostn = 0, unmapped = 0;
    if (back) pthread_mutex_lock(&g_pl);
    pthread_mutex_lock(&g_fbmu);
    // A release, even of an already placed prefix, ends this pool's lifetime.
    if (lo < g_fb_notes.end && hi > g_fb_notes.start) g_fb_notes.end = 0;
    uintptr_t cursor = lo;
    vkfb_piece piece;
    while (cursor < hi) {
        int taken = fb_take(cursor, hi, back, &piece);
        if (taken < 0) {
            g_fbs.back_fails++;
            VRED("file-backed pools: no slot to restore %#lx-%#lx, remaining pieces stay file-backed", (unsigned long)cursor, (unsigned long)hi);
            break;
        }
        if (!taken) break;
        k++;
        cursor = piece.hi;   // never retry a failed move in this pass
        if (!back) continue;
        atomic_store(&g_fb_n, g_fb.n);
        pthread_mutex_unlock(&g_fbmu);
        uintptr_t a = piece.lo, e = piece.hi; prun pr[MAXRUN]; vkfb_run rr[MAXRUN]; int npr, nrr, l = 0, r = -EFAULT; uint64_t c = 0;
        int known = fb_runs(a, e, pr, &npr, rr, &nrr);
        if (known) {
            swap_begin(a, e); prot_readonly(pr, npr);
            r = vkfb_to_anon(g_fb_fd, piece.off, a, e - a, rr, nrr, &c, &l);
            if (!r || l > 0) plat_mem_name_guest((void *)a, e - a);   // (named as the guest block again, as sw_mmap_fixed does: it merges with its neighbours)
            if (!r || l > 0) prot_apply(pr, npr); else if (!l) for (int j = 0; j < npr; j++) sw_mprotect(pr[j].lo, pr[j].hi - pr[j].lo, pr[j].prot);
            swap_end_ok(!r && !l); swap_end();
        }
        pthread_mutex_lock(&g_fbmu);
        g_fb.reserved--;
        if (l < 0) { unmapped++; VRED("file-backed pools: guest range %#lx-%#lx unmapped after failed recovery (%s), file extent retained at %#llx",
                        (unsigned long)a, (unsigned long)e, strerror(-r), (unsigned long long)piece.off); }
        else if (!r || l > 0) { fb_cut(piece.off, e - a); rb += c; lostn += l; }
        else { failed++; vkfb_tab_insert(&g_fb, a, e, piece.off); vkfb_mark(&g_fb_pages, a, e, 1); }
    }
    atomic_store(&g_fb_n, g_fb.n);
    pthread_mutex_unlock(&g_fbmu);
    if (back) pthread_mutex_unlock(&g_pl);
    if (!k) return;
    char st[400]; pthread_mutex_lock(&g_fbmu); g_fbs.back += rb; g_fbs.back_fails += (uint64_t)(failed + unmapped); g_fbs.gone++; uint64_t ng = g_fbs.gone; fb_line(st, sizeof st); pthread_mutex_unlock(&g_fbmu);
    if (failed) VRED("file-backed pools: %#lx-%#lx: %d of %d pieces did not go back to anonymous memory (a mapping or the protections failed): they stay file-backed with their bytes. %s", (unsigned long)lo, (unsigned long)hi, failed, k, st);
    else if (!unmapped && (ng <= 8 || !(ng & 63) || lostn)) VLOGQ(mem, "file-backed pools: %#lx-%#lx %s: %d piece%s, %.1f MiB read back (%.1f ms)%s; %s", (unsigned long)lo, (unsigned long)hi, back ? "finalized, back to anonymous memory" : "released (dropped)",
                                                  k, k == 1 ? "" : "s", rb / 1048576.0, (mono_ns() - t0) / 1e6, lostn ? " (a failed mremap took a range down: mapped again from the copy)" : "", st);
}

// ---------- Fresh writes (DM_MEM_FILEBACK_FRESH) ----------
// A game that streams textures copies each over an old one's bytes. Where the kernel had dropped those pages, the copy's faults first read the old bytes back from flash, with
// up to 512 KiB around each (read_ahead_kb), only to overwrite them: Ocarina of Time in what an 8 GB phone has re-read 36 GB of file pages in 4 minutes, half of the page faults
// were the game's texture thread in memcpy, and Android ended the game for the stall (2026-12-11). So the game's memcpy is bound to this one (loader.c bind_sym): for a copy of
// FR_MIN bytes or more into a file-backed piece, the whole pages it covers that are not in memory become unwritten file blocks first (vkfb_fresh), and the faults read nothing
enum { FR_MIN = 32 << 10 };
typedef struct { _Atomic uint64_t n, bytes; } fr_count;
static struct { _Atomic uint64_t n, bytes, fresh, ns; fr_count src, small, runs; } g_fr;
static inline void fr_add(fr_count *c, size_t bytes) {
    if (!bytes) return;
    atomic_fetch_add_explicit(&c->bytes, bytes, memory_order_relaxed);
    atomic_fetch_add_explicit(&c->n, 1, memory_order_relaxed);
}
static void fr_report(void) {
    if (!atomic_load(&g_fr.n) && !atomic_load(&g_fr.src.n) && !atomic_load(&g_fr.small.n)) return;
    VLOGQ(mem, "fresh writes: %llu copies, %.1f MiB into file-backed pools, %.1f MiB of it not read back first; %.1f ms; source %llu copies %llu bytes, <32 KiB %llu copies %llu bytes, runs <4 pages %llu copies %llu bytes",
          (unsigned long long)atomic_load(&g_fr.n), atomic_load(&g_fr.bytes) / 1048576.0, atomic_load(&g_fr.fresh) / 1048576.0, atomic_load(&g_fr.ns) / 1e6,
          (unsigned long long)atomic_load(&g_fr.src.n), (unsigned long long)atomic_load(&g_fr.src.bytes),
          (unsigned long long)atomic_load(&g_fr.small.n), (unsigned long long)atomic_load(&g_fr.small.bytes),
          (unsigned long long)atomic_load(&g_fr.runs.n), (unsigned long long)atomic_load(&g_fr.runs.bytes));
}
static void fb_fresh(uintptr_t d, uintptr_t s, size_t n) {
    const uintptr_t end = d + n;
    if (end <= d || (s < end && s + n > d)) return;
    size_t skipped = 0, covered = 0;
    uint64_t t0 = 0, f = 0;
    for (uintptr_t at = d; at < end;) {
        // Pieces are sorted and disjoint. Look up each by address because a
        // release can change the table while mincore runs outside the lock.
        pthread_mutex_lock(&g_fbmu);
        int lo = 0, hi = g_fb.n;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (g_fb.p[mid].hi <= at) lo = mid + 1;
            else hi = mid;
        }
        if (lo == g_fb.n || g_fb.p[lo].lo >= end) {
            pthread_mutex_unlock(&g_fbmu);
            if (at == d) return;
            break;
        }
        vkfb_piece p = g_fb.p[lo];
        int more = lo + 1 < g_fb.n && g_fb.p[lo + 1].lo < end;
        pthread_mutex_unlock(&g_fbmu);
        if (at == d) t0 = mono_ns();
        // Count every destination byte in this piece, even on partially written pages.
        covered += (p.hi < end ? p.hi : end) - (p.lo > at ? p.lo : at);
        f += vkfb_fresh(g_fb_fd, &p, at, s + (at - d), end - at, &skipped);
        if (!more) break;
        at = p.hi;
    }
    atomic_fetch_add(&g_fr.bytes, covered); atomic_fetch_add(&g_fr.fresh, f); atomic_fetch_add(&g_fr.ns, mono_ns() - t0);
    fr_add(&g_fr.runs, skipped);   // once per copy even if several short runs were left alone
    uint64_t k = atomic_fetch_add(&g_fr.n, 1) + 1;
    if (k <= 4 || !(k & 1023)) fr_report();
}
// Games move text inside one buffer with memcpy (a character dropped: everything behind it one byte to the left). The console's copies forward and gets that right; a phone's memcpy need
// not: the Thor's gave wrong bytes from 17 bytes on (2026-12-24: "grup of commpanies" in Red Dead Redemption)
static _Atomic uint64_t g_overlaps;
static __attribute__((noinline)) void *overlap_copy(void *d, const void *s, size_t n) {
    uint64_t k = atomic_fetch_add_explicit(&g_overlaps, 1, memory_order_relaxed) + 1;
    if (k <= 8 || !(k & (k - 1))) VLOG("the game's memcpy inside one buffer #%llu: %zu bytes from %p to %p", (unsigned long long)k, n, s, d);
    return memmove(d, s, n);
}
static void *guest_copy(void *d, const void *s, size_t n) {
    return (uintptr_t)d - (uintptr_t)s < n || (uintptr_t)s - (uintptr_t)d < n ? overlap_copy(d, s, n) : memcpy(d, s, n);
}
static void *fresh_memcpy(void *d, const void *s, size_t n) {
    if (atomic_load_explicit(&g_fb_n, memory_order_acquire)) {
        // No mincore on the source or small writes: that would add a system call to the copies we only count.
        fr_add(&g_fr.src, vkfb_covered(&g_fb_pages, (uintptr_t)s, n));
        if (__builtin_expect(n >= FR_MIN, 0)) fb_fresh((uintptr_t)d, (uintptr_t)s, n);
        else fr_add(&g_fr.small, vkfb_covered(&g_fb_pages, (uintptr_t)d, n));
    }
    return guest_copy(d, s, n);
}
// Trace of whole-tile guest memcpy relocations. Size is a candidate filter,
// not a texture ID. Join on addresses, timestamps and the raw upload source hash.
enum { GRID_CPU_BYTES = 0x34600, GRID_CPU_LIMIT = 4096 };
typedef struct { uint64_t hash; int nz; } grid_cpu_digest;

static grid_cpu_digest grid_cpu_sample(const void *p) {
    // Don't dereference guest pointers, hold pool locks, or wait on another copier.
    // An inaccessible/short read (-1) or busy scratch (-2) is never a zero tile.
    static struct { _Atomic int busy; uint64_t words[GRID_CPU_BYTES / 8]; } slots[2];
    for (unsigned i = 0; i < 2; ++i) {
        if (atomic_exchange_explicit(&slots[i].busy, 1, memory_order_acquire)) continue;
        grid_cpu_digest out = {0, -1};
        if (!plat_mem_read((uintptr_t)p, slots[i].words, GRID_CPU_BYTES)) {
            uint64_t any = 0, h = 0x43b0d7e5u;
            for (size_t j = 0; j < GRID_CPU_BYTES / 8; ++j) {
                uint64_t x = slots[i].words[j];
                any |= x;
                h = (h ^ x) * 0x100000001b3ull;
            }
            out = (grid_cpu_digest){h, !!any};
        }
        atomic_store_explicit(&slots[i].busy, 0, memory_order_release);
        return out;
    }
    return (grid_cpu_digest){0, -2};
}

static __attribute__((noinline)) void *grid_cpu_copy(void *d, const void *s, size_t n, void *pc) {
    static _Atomic uint64_t issued;
    uint64_t seq = atomic_fetch_add_explicit(&issued, 1, memory_order_relaxed) + 1;
    if (seq > GRID_CPU_LIMIT) return fresh_memcpy(d, s, n);
    int saved = errno;
    uint64_t start = mono_ns();
    grid_cpu_digest src = grid_cpu_sample(s);
    errno = saved;
    void *ret = fresh_memcpy(d, s, n);
    saved = errno;
    grid_cpu_digest dst = grid_cpu_sample(d);
    VLOG("gridcpu seq=%llu ns=%llu end=%llu pc=%p src=%p dst=%p n=%#zx snz=%d dnz=%d srcHash=%016llx dstHash=%016llx",
         (unsigned long long)seq, (unsigned long long)start, (unsigned long long)mono_ns(), pc, (void *)s, d, n,
         src.nz, dst.nz, (unsigned long long)src.hash, (unsigned long long)dst.hash);
    if (seq == GRID_CPU_LIMIT) VLOG("gridcpu limit reached (%d)", GRID_CPU_LIMIT);
    errno = saved;
    return ret;
}

static void *grid_cpu_memcpy(void *d, const void *s, size_t n) {
    if (__builtin_expect(n == GRID_CPU_BYTES || n == 0x35000, 0))
        return grid_cpu_copy(d, s, n, __builtin_return_address(0));
    return fresh_memcpy(d, s, n);
}

void *dm_gfx_guest_memcpy(void) {
    const char *e = getenv("DM_MEM_FILEBACK_FRESH");
    if (e && *e && !atoi(e)) return NULL;   // the SDK's
    const char *mode = getenv("DM_VK_GRID_TRACE");
    if (mode && atoi(mode) == 2) {
        static _Atomic int announced;
        if (!atomic_exchange(&announced, 1)) VLOG("gridcpu armed bytes=%#x rounded=0x35000 limit=%d", GRID_CPU_BYTES, GRID_CPU_LIMIT);
        return (void *)grid_cpu_memcpy;
    }
    return (void *)fresh_memcpy;
}
#endif
