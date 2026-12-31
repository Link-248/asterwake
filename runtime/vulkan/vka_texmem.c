// Textures, one part: how much memory images take, and which go when it is short
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
uint64_t vka_frame(void);
VkResult vka_imem_bind_kind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, int kind, vka_imem *m);   // (vka_imgmem.c)
// GPU-only images lost to the limit prune. Keep the reason with the same bounded, one-use note as for supersede. Neither rule learns from the other's regrets.
enum { GPU_LOAD = 1, GPU_GATE };
uint64_t vka_frame(void);
static uint64_t g_load_end_ns;
void img_first_use(vka_img *im, const tex_t *t, VkCommandBuffer cb, int mode) {
    if (idlog_serial(t->serial)) VLOG("id log: frame %llu serial %llu image made: first content %s", (unsigned long long)vka_frame(), (unsigned long long)t->serial,
                                      mode == ST_ZERO ? "zeros (GPU content)" : mode == ST_FILL ? "its storage, uploaded once" : mode == ST_TRACK ? "its storage, tracked" : "its sparse pages");
    vka_img_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    im->inited = 1; im->first_fence = vka_rp_fence();   // (its first content is recorded below, into this part or an upload batch sent before it)
    if (mode != ST_ZERO) im->from_mem = 1;
    if (mode == ST_TRACK && im->d.flags == NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT && im->levels > 1) im->mip_pgen = im->pgen;
    im->mode = (uint8_t)mode;
    if (im->rs && mode == ST_ZERO && sparse_gpu(t, &im->f)) { im->vbind = 1; sparse_bind(im, cb, 1); }   // (a GPU-written sparse texture: its tiles bound before the clear below)
    // (an upload into the upload batch may send it and go on in the next one: vka_up_cur is where it ended; NULL: none could be begun after a GPU hang)
    if (mode == ST_TRACK) { im->track = 1; im->follow = g_follow; im->span = nvn_dirty_span(t->mem, t->L.size); upload_tracked(im, t, cb, 1); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }
    if (mode == ST_SPARSE) { im->vtrack = 1; upload_sparse(im, cb, 1); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }
    if (mode == ST_FILL) { upload_fill(im, t, cb); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }   // the copy before the draw or copy that reads it
    g_st_up[ST_ZERO]++;
    if (im->m.zb) { vka_barrier(cb); return; }   // (all of it reads zeros already: img_zero_bound)
    VkImageSubresourceRange rg = {im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (im->f.kind >= 3) { VkClearDepthStencilValue z = {0, 0}; vk.vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    else if (!compressed(&im->f)) { VkClearColorValue z = {{0}}; vk.vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    else if (t->mem) { im->from_mem = 1; upload_fill(im, t, cb); cb = vka_up_cur(cb); }   // a compressed texture with no data yet: its storage (zeros) is a valid block pattern; Vulkan cannot clear it
    if (cb) vka_barrier(cb);
}

void img_evict_(vka_img *im, int ids, int reason) {   // ids 0: the caller wrote its texture IDs again itself (vka_tex_prune_locked's gathered IDs)
    if (!im) return;
    if (rc_on()) {
        im->rc_reason = reason + 1;
        if (im->smap_n != 1 || im->refs != 1) im->rc_repeat = 0;
    }
    if (ids) redirty_ids(im);
    if (park_drop_locked(im)) return;   // (a parked image: no serial maps it, so vksm_release_image would let nothing go)
    if (V.descriptor_join) memo_flush();
    vksm_release_image(&g_smap, im, unref_locked);
}
static void img_evict_locked(vka_img *im) { img_evict_(im, 1, RC_AGE); }
// The texture cache's limit (vka_texlimit.h): measured from the device every 60 frames (15 under memory pressure), or DM_VK_IMG_LIMIT_MB. Images over it are evicted least recently
// used first, never one used in this frame or the last, and never one of the working set (the scene's own images, which evicting only makes the next frames upload again); a working
// set larger than the limit stays (logged), as uploading it again every frame costs far more than the memory
static uint64_t g_img_lim, g_lim_frame, g_prune_dry, g_img_ws, g_img_keep, g_img_keep_fr;   // g_img_ws: the working set at the last limit update (vktl_in ws_bytes); g_img_keep, g_img_keep_fr: what the prune keeps, in bytes and frames (vktl_keep_set, vktl_keep_frames)
static uint64_t g_img_base_lim;   // the ordinary limit also governs eviction of GPU-written images
uint64_t g_atlas_lim;      // the same without DM_VK_IMG_CAP_MB: light atlases are made ahead by what the device holds, a cap must not make them late
struct img_saver_state g_img_saver;   // the saver policy and its last limit update's sample (g_tmu)
vktl_gone g_age_gone[VKTL_GONE_N];     // textures that went by their age with RAM to spare (vktl_aged; g_tmu)
vktl_gone g_saver_gone[VKTL_GONE_N];   // textures the saver alone evicted, and when (vka_texlimit.h vktl_gone_*; g_tmu)
// DM_VK_RAM_SAVER_DIAG: follow the actual one-use notes, including address reuse. No extra
// image references, guest reads or per-victim logging. All under g_tmu. A collision loses
// the old note in both tables, so repeat is a lower bound even with the diagnostic always on.
typedef struct { rc_key id; uint64_t frame; uint8_t rule, age, eligible; } saver_loss;
static saver_loss g_loss[VKTL_GONE_N];
struct sd_state g_sd;
static void saver_diag_note(vktl_gone *slot, rc_key id, uint64_t age, int saver, int room, int eligible) {
    saver_loss *p = &g_loss[slot - g_saver_gone];
    if (id.serial && id.gen && !memcmp(&p->id, &id, sizeof id)) g_sd.repeat++;
    *p = (saver_loss){id, slot->frame, saver ? (room ? 2 : 1) : 0, age <= 12 ? 0 : age < 30 ? 1 : age <= 60 ? 2 : 3, eligible};
    g_sd.cut[p->rule]++; g_sd.eligible += eligible;
}
// Called only on a successful take, which clears the key but leaves the eviction frame.
int saver_diag_back(vktl_gone *slot, rc_key id, uint64_t frame) {
    const saver_loss *p = &g_loss[slot - g_saver_gone];
    if (!p->frame || p->frame != slot->frame) { g_sd.unknown++; return 0; }
    g_sd.back[p->rule]++; g_sd.age[p->age]++; g_sd.soon += frame - p->frame <= 60;
    if (!id.serial || !id.gen || !p->id.serial || !p->id.gen) g_sd.unknown++;
    else if (memcmp(&p->id, &id, sizeof id)) g_sd.different++;
    else if (p->eligible) { g_sd.same++; return 2; }
    return 1;
}
static void saver_diag_log(void) {
    VLOG("Strong images: frame %llu, room/cap/both cut=%u/%u/%u back=%u/%u/%u, back age=%u/%u/%u/%u soon=%u repeat=%u different=%u unknown=%u, "
         "back %.1f MiB upload %.1f MiB new %.1f ms major=%llu, eligible=%u same=%u (%.1f MiB %.1f ms) kept=%u, sampled peaks total/cache %.1f/%.1f MiB",
         (unsigned long long)vka_frame(), g_sd.cut[0], g_sd.cut[1], g_sd.cut[2], g_sd.back[0], g_sd.back[1], g_sd.back[2],
         g_sd.age[0], g_sd.age[1], g_sd.age[2], g_sd.age[3], g_sd.soon, g_sd.repeat, g_sd.different, g_sd.unknown,
         g_sd.bytes / 1048576.0, g_sd.up / 1048576.0, g_sd.ns / 1e6, (unsigned long long)g_sd.maj,
         g_sd.eligible, g_sd.same, g_sd.same_bytes / 1048576.0, g_sd.same_ns / 1e6, g_sd.kept, g_sd.high_total / 1048576.0, g_sd.high_cache / 1048576.0);
}
static vktl_psi g_psi;   // the pressure policy across updates (vktl_psi_update: hysteresis, so a spike does not flap the limit)
// /proc/pressure/memory: the share of the last 10 s that some (full: every) task stalled on memory, in percent (-1 = not known). Android's lmkd decides by these, not by MemAvailable
static void psi_read(double *some, double *full) {   // either may be NULL
    if (some) *some = -1;
    if (full) *full = -1;
    int fd = open("/proc/pressure/memory", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char b[256]; ssize_t n = read(fd, b, sizeof b - 1); close(fd);
    if (n <= 0) return;
    b[n] = 0;
    double sv = vktl_psi_field(b, VKTL_PSI_SOME), fv = vktl_psi_field(b, VKTL_PSI_FULL);
    if (some && sv >= 0.0) *some = sv;
    if (full && fv >= 0.0) *full = fv;
}
// Bytes used within `frames`: the working set (VKTL_WS_FRAMES) or the longer keep window for the file-backed deficit or the RAM saver.
static uint64_t img_used_bytes(uint64_t cur_frame, uint64_t frames) {   // caller holds g_tmu
    if (!cur_frame) return 0;
    uint64_t b = 0;
    for (int i = 0; i < g_nlive; i++) {
        const vka_img *im = g_live[i];
        if (im->last_frame && cur_frame >= im->last_frame && cur_frame - im->last_frame <= frames) b += im->bytes;
    }
    return b;
}
// What DM_VK_IMG_CAP_MB leaves alone: images used within `frames`, GPU-written ones, whose content is nowhere else, and light atlases, which no draw names (pool_keep in vka_tex_prune_locked keeps them: evicted, they came back black)
static uint64_t img_stay_bytes(uint64_t cur_frame, uint64_t frames) {   // caller holds g_tmu
    uint64_t b = 0;
    for (int i = 0; i < g_nlive; i++) if (g_live[i]->gpu_owned || g_live[i]->atlas_bytes || vktl_skip_keep(frames, cur_frame, g_live[i]->last_frame)) b += g_live[i]->bytes;
    return b;
}
static uint64_t img_ws_bytes(uint64_t cur_frame) { return img_used_bytes(cur_frame, VKTL_WS_FRAMES); }
static int g_img_tight;   // RAM saver Strong out of RAM at the last limit update (vklr_tight)
static _Atomic int g_kind_due;   // DM_VK_IMG_DIAG with Strong out of RAM: the breakdown of the images at the next frame
int img_pressed(void) { return g_psi.pressed || g_img_tight; }
void vka_tex_diag_frame(void) {   // (vka_exec.c, at a frame's end)
    grid_frame();
    if (atomic_exchange(&g_kind_due, 0)) vka_tex_kind_log();
    if (vka_sup_diag()) {
        static uint64_t last;
        uint64_t f = vka_frame(); atomic_store(&g_sup_frame, f);
        if (f - last >= 1800) { last = f; vka_sup_report(); }
    }
}
static int img_keep_frames_env(void) { int f = vklr_keep_window(VKA_ENVF("DM_VK_IMG_KEEP_FRAMES", NAN), VKA_ENV("DM_VK_RAM_SAVER", 0), g_img_tight, 300); return f > 0 ? f : 0; }   // (RAM saver Strong: 60)
// The profile's low-RAM keys (vka_lowram.h): decided once, from MemTotal, which does not change. One line says whether they apply, for a profile that sets them
int vka_low_ram(void) {
    static _Atomic int on = -1;
    int r = atomic_load(&on);
    if (r >= 0) return r;
    int has = DM_GAME_LOW_RAM_PLACE_PART_MB || DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB || DM_GAME_LOW_RAM_APP_POOL_MB, force = VKA_ENV("DM_VK_LOW_RAM", -1);
    uint64_t total = 0;
    if (has) total = vka_mem_total();
    r = vklr_applies(has, total, force);
    int exp = -1;
    if (atomic_compare_exchange_strong(&on, &exp, r) && has)
        VLOGQ(mem, "low-RAM profile keys %s: MemTotal %.0f MiB%s (placed parts from %d MiB, image cache at most %d MiB, reported memory total %d MiB; DM_VK_LOW_RAM=0 / 1 overrides)", r ? "apply" : "do not apply",
             total / 1048576.0, force >= 0 ? (force ? ", DM_VK_LOW_RAM=1" : ", DM_VK_LOW_RAM=0") : total && total <= VKLR_MEM_TOTAL_MAX ? ", 12 GiB or less" : ", over 12 GiB",
             DM_GAME_LOW_RAM_PLACE_PART_MB, DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB, DM_GAME_LOW_RAM_APP_POOL_MB);
    return atomic_load(&on);
}
int vka_low_ram_place_part_mb(void) { return vklr_place_part_mb(DM_GAME_LOW_RAM_PLACE_PART_MB && vka_low_ram() ? DM_GAME_LOW_RAM_PLACE_PART_MB : 0, VKA_ENV("DM_VK_RAM_SAVER", 0)); }   // (or RAM saver Strong's)
// Read by hle_svc.c at the SDK's start, before the Vulkan device: vka_low_ram needs only /proc/meminfo, the switches (vka_ctl.c, getenv until the control thread sets one) and LOG
int vka_low_ram_app_pool_mb(void) { return DM_GAME_LOW_RAM_APP_POOL_MB && vka_low_ram() ? DM_GAME_LOW_RAM_APP_POOL_MB : 0; }
// The `image cache pressure` line (DM_VK_IMG_DIAG seconds, 0 = off): the numbers the eviction policy decides on, and what it has cost so far. The `ctl stats` line prints the same
// state on demand, so a run needs this only to see it over time
static void img_diag(const vktl_in *in, uint64_t lim, uint64_t imgs, const vktl_cfg *c, int pressed) {   // caller holds g_tmu
    double secs = VKA_ENVF("DM_VK_IMG_DIAG", 0.0);
    if (secs <= 0) return;
    static uint64_t next; static uint64_t last_n, last_b, last_en, last_eb;
    uint64_t now = now_ns();
    if (now < next) return;
    next = now + (uint64_t)(secs * 1e9);
    double full = -1; if (c->psi) { double some = in->psi_some10; psi_read(&some, &full); }
    VLOG("image cache pressure: limit %.0f MiB, images %.0f MiB (working set %.0f MiB in %d frames), MemAvailable %.0f MiB of %.0f MiB (reserve %.0f; file-backed pools %.0f MiB, %s), PSI some avg10 %.1f %% / full %.1f %%; %s; since the last line made %llu images (%.0f MiB), evicted %llu (%.0f MiB); GPU since start load=%llu gate=%llu regret=%llu",
         lim / 1048576.0, imgs / 1048576.0, in->ws_bytes / 1048576.0, VKTL_WS_FRAMES, in->mem_avail / 1048576.0, in->mem_total / 1048576.0, vktl_reserve(in->mem_total, c, pressed) / 1048576.0,
         in->fb_bytes / 1048576.0, vktl_fb_counted(in, c) ? "counted out" : "counted as free",
         in->psi_some10 < 0 ? 0 : in->psi_some10, full < 0 ? 0 : full, !c->psi ? "pressure term off (DM_VK_IMG_PSI=0)" : pressed ? "under memory pressure: an eighth of RAM reserved, what is not the working set given back from the shrink mark" : "no memory pressure: the RAM rule",
         (unsigned long long)(g_img_made_n - last_n), (g_img_made_b - last_b) / 1048576.0, (unsigned long long)(g_img_evict_n - last_en), (g_img_evict_b - last_eb) / 1048576.0,
         (unsigned long long)g_gpu_evicted[GPU_LOAD], (unsigned long long)g_gpu_evicted[GPU_GATE], (unsigned long long)atomic_load(&g_gpu_regret));
    last_n = g_img_made_n; last_b = g_img_made_b; last_en = g_img_evict_n; last_eb = g_img_evict_b;
    if (vklr_strong(c->saver) && VKA_ENV("DM_VK_RAM_SAVER_DIAG", 0)) saver_diag_log();
    if (g_img_tight) atomic_store(&g_kind_due, 1);
}
int vka_kgsl_counter(const char *counter, uint64_t *bytes) {
    char path[96];
    snprintf(path, sizeof path, "/sys/class/kgsl/kgsl/proc/%d/%s", getpid(), counter);
    FILE *f = fopen(path, "re");
    if (!f) return 0;
    unsigned long long value;
    int ok = fscanf(f, "%llu", &value) == 1;
    fclose(f);
    if (ok) *bytes = value;
    return ok;
}
// img_limit_update limits these to one per 30 s of play. Reports retain the last one before the failure.
static void img_saver_log(void) {   // caller holds g_tmu
    char avail[32] = "n/a", psi[32] = "n/a";
    if (g_ram_avail) snprintf(avail, sizeof avail, "%.0f MiB", g_ram_avail / (double)VKTL_MIB);
    if (g_img_saver.psi_some10 >= 0) snprintf(psi, sizeof psi, "%.2f%%", g_img_saver.psi_some10);
    VLOG("RAM saver: budget %.0f MiB, total %.1f MiB (anon %.1f, swap %.1f, GPU %.1f MiB via %s%s), allocated cache %.1f MiB, cap %.1f MiB, bound %s, "
         "sample frame %llu, base limit %.0f MiB, keep %.0f MiB (%d frames), MemAvailable %s, PSI some10 %s, total evicted %.1f MiB, "
         "working set %.0f MiB, soft threshold %s, %llu soft textures (%.1f MiB omitted), "
         "%.1f MiB free in blocks, %.1f MiB spare, %.1f MiB scratch, drain freed %.1f MiB of live images, "
         "saver evicted %llu images (%.1f MiB), %llu (%.1f MiB) made again within %d frames, %.1f MiB of placed pools",
         g_img_saver.budget / (double)VKTL_MIB, (g_img_saver.anon + g_img_saver.swap + g_img_saver.gpu + g_img_saver.placed) / (double)VKTL_MIB,
         g_img_saver.anon / (double)VKTL_MIB, g_img_saver.swap / (double)VKTL_MIB, g_img_saver.gpu / (double)VKTL_MIB,
         g_img_saver.gpu_source, g_img_saver.cpu_known ? "" : ", /proc/self/status unavailable", g_img_saver.cache / (double)VKTL_MIB,
         g_img_saver.cap / (double)VKTL_MIB, g_img_lim < g_img_base_lim ? "yes" : "no",
         (unsigned long long)g_lim_frame, g_img_base_lim / (double)VKTL_MIB, g_img_saver.keep / (double)VKTL_MIB, g_img_saver.keep_frames, avail, psi, g_img_evict_b / (double)VKTL_MIB,
         g_img_ws / (double)VKTL_MIB, g_soft_auto ? "yes" : "no", (unsigned long long)g_soft_n, g_soft_bytes / (double)VKTL_MIB,
         (g_img_saver.slack - g_img_saver.spares) / (double)VKTL_MIB, g_img_saver.spares / (double)VKTL_MIB, vka_scratch_bytes(NULL) / (double)VKTL_MIB,
         g_img_saver.drain_freed / (double)VKTL_MIB, (unsigned long long)g_img_saver.evicted, g_img_saver.evicted_bytes / (double)VKTL_MIB,
         (unsigned long long)g_img_saver.remade, g_img_saver.remade_bytes / (double)VKTL_MIB, VKTL_SHIELD_WINDOW, g_img_saver.placed / (double)VKTL_MIB);
}
static void img_limit_update(uint64_t cur_frame, vktl_cfg cfg);
void vka_tex_cache_stats(char *b, size_t n) {   // the `ctl stats` line's texture-cache state (vka_ctl.c): the same numbers as img_diag, plus the counters since start
    vktl_cfg c = img_cfg();
    pthread_mutex_lock(&g_tmu);
    if (c.saver > 0) {
        if (g_img_saver.cap) img_saver_log();
        else img_limit_update(vka_frame(), c);   // the first limit update logs its sample
        if (vklr_strong(c.saver) && VKA_ENV("DM_VK_RAM_SAVER_DIAG", 0)) saver_diag_log();
    }
    vktl_in in = {.img_bytes = g_img_bytes + vka_imem_zbytes(), .ws_bytes = g_img_ws, .fb_bytes = img_fb_bytes()};
    vka_ram_now(&in.mem_total, &in.mem_avail);
    double full = -1; if (c.psi) psi_read(&in.psi_some10, &full);
    int pressed = g_psi.pressed;
    snprintf(b, n, "texture cache: limit %.0f MiB, images %.0f MiB in %d (working set %.0f MiB, kept %.0f MiB), MemAvailable %.0f of %.0f MiB (reserve %.0f, %s; file-backed pools %.0f MiB, %s), PSI some avg10 %.1f %% / full %.1f %% (%s); made %llu images (%.0f MiB), evicted %llu (%.0f MiB); GPU since start load=%llu gate=%llu regret=%llu",
             g_img_lim / 1048576.0, in.img_bytes / 1048576.0, g_nlive, g_img_ws / 1048576.0, g_img_keep / 1048576.0, in.mem_avail / 1048576.0, in.mem_total / 1048576.0,
             vktl_reserve(in.mem_total, &c, pressed) / 1048576.0, c.mb > 0 ? "DM_VK_IMG_RESERVE_MB" : !c.psi ? "an eighth: no pressure term" : pressed ? "an eighth: under pressure" : "a 32nd: no pressure",
             in.fb_bytes / 1048576.0, vktl_fb_counted(&in, &c) ? "counted out" : "counted as free",
             in.psi_some10 < 0 ? 0 : in.psi_some10, full < 0 ? 0 : full, c.psi == 0 ? "pressure term off" : pressed ? "pressed" : "the RAM rule",
             (unsigned long long)g_img_made_n, g_img_made_b / 1048576.0, (unsigned long long)g_img_evict_n, g_img_evict_b / 1048576.0,
             (unsigned long long)g_gpu_evicted[GPU_LOAD], (unsigned long long)g_gpu_evicted[GPU_GATE], (unsigned long long)atomic_load(&g_gpu_regret));
    pthread_mutex_unlock(&g_tmu);
}
void vka_ram_now(uint64_t *total, uint64_t *avail) {
    *total = *avail = 0;
    int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC); if (fd < 0) return;
    char buf[2048]; ssize_t n = read(fd, buf, sizeof buf - 1); close(fd);
    if (n > 0) {
        buf[n] = 0;
        *total = vkrs_kb(buf, "MemTotal") << 10;
        int64_t bytes = vkrs_bytes(buf, "MemAvailable");
        // The memory controls reserve zero for an unknown reading. Keep a measured zero under pressure.
        if (bytes >= 0) *avail = bytes ? (uint64_t)bytes : 1;
    }
    mem_pretend(total, avail);
}
// MemTotal in bytes, read once (it does not change): the RAM saver's budget needs it on every path, also with DM_VK_IMG_LIMIT_MB, which skips the meminfo read below; 0 = not known
uint64_t vka_mem_total(void) {
    static _Atomic uint64_t total;
    uint64_t t = atomic_load(&total);
    if (t) return t;
    uint64_t avail; vka_ram_now(&t, &avail);
    atomic_store(&total, t);
    return t;
}
// Preserve a previous NEEDS until Reset to defaults. A later peak above half cancels a FITS
// note even if the game has not reached the budget. Zero restores the launcher's normal defaults.
static int mem_note(int need) {
    if (mem_pretend_limit(NULL)) return 0;   // a simulated device must not teach the next real start
    const char *f = getenv("DM_AUTO_FILE");
    char p[1100];
    if (!f || !*f || snprintf(p, sizeof p, "%s.mem", f) >= (int)sizeof p) return 0;
    int was = 0;
    FILE *o = fopen(p, "re");
    if (o) {
        if (fscanf(o, "%d", &was) != 1) was = 0;
        int failed = ferror(o);
        fclose(o);
        if (failed) return 0;
    } else if (errno != ENOENT) return 0;
    if (was == VKLR_NEEDS || was == need || (!need && was != VKLR_FITS)) return 0;
    o = fopen(p, "we");
    if (!o) return 0;
    int written = fprintf(o, "%d\n", need);
    return !fclose(o) && written > 0;
}
// Sample every 10 s. Only time between complete readings counts as play. The first high
// reading still turns on protection immediately, even after a gap. Caller holds g_tmu.
static int mem_need(uint64_t mem_total) {
    static uint64_t last, peak;
    static double secs;
    static int valid, decision = -1;
    uint64_t now = now_ns(), map = 0, unmap = 0, anon = 0, swap = 0;
    // A manual setting can defer activation until the player switches back to Auto.
    if (decision == VKLR_NEEDS) return 1;
    if (mem_total > VKLR_MEM_TOTAL_MAX) return 0;
    if (!mem_total) { valid = 0; return 0; }
    if (last && now - last < 10000000000ull) return 0;
    double dt = valid ? (now - last) / 1e9 : 0;
    last = now;
    valid = vka_kgsl_counter("gpumem_mapped", &map) && vka_kgsl_counter("gpumem_unmapped", &unmap) && vkrs_status(&anon, &swap);
    if (!valid) return 0;
    if (dt < 30) secs += dt;
    uint64_t t = anon + swap + map + unmap + vka_mem_placed_nolock(); if (t > peak) peak = t;
    int need = vklr_need(peak, mem_total, secs);
    if (need == decision || (!need && peak <= mem_total / 2)) return 0;
    decision = need;
    if (mem_note(need)) {
        const char *choice = need == VKLR_NEEDS ? "needs RAM saver" : need == VKLR_FITS ? "fits easily" : "no longer fits under half of RAM";
        VLOGQ(mem, "RAM saver: the game %s (peak %.0f of %.0f MiB in %.0f s measured), noted for the next start", choice, peak / 1048576.0, mem_total / 1048576.0, secs);
    }
    return need == VKLR_NEEDS;
}
static void img_limit_update(uint64_t cur_frame, vktl_cfg cfg) {   // caller holds g_tmu
    int env = VKA_ENV("DM_VK_IMG_LIMIT_MB", 0);
    g_img_pinned = env > 0;
    // DM_VK_IMG_UPDATE_MS=<ms> (live, default 0 = off): also measured again once that much time went by, whatever the frame count (60 frames at 9 fps are 6.6 s, in which a
    // scene that makes 170 MiB of images a second ran MemAvailable down before the limit and the GPU-written gate saw it)
    static uint64_t lim_ns, saver_log_ns;
    int ums = VKA_ENV("DM_VK_IMG_UPDATE_MS", 0), saver = cfg.saver > 0;
    uint64_t tnow = ums > 0 || saver ? now_ns() : 0;
    int saver_log_due = saver && (!saver_log_ns || tnow - saver_log_ns >= 30000000000ull);
    if (g_img_lim && !saver_log_due && saver == (g_img_saver.cap != 0) && cur_frame < g_lim_frame + (g_psi.pressed || g_img_load.frame ? 15 : 60)
        && !(ums > 0 && tnow - lim_ns >= (uint64_t)ums * 1000000ull)) return;
    g_lim_frame = cur_frame; lim_ns = tnow;
    uint64_t imgs = g_img_bytes + vka_imem_zbytes();
    vktl_in in = {.img_bytes = imgs, .psi_some10 = -1};
    int keep_frames = 0;
    uint64_t gpu_bytes = 0;
    const char *gpu_source = NULL;
    if (saver) {
        uint64_t mapped = 0, unmapped = 0;
        int ok = vka_kgsl_counter("gpumem_mapped", &mapped) && vka_kgsl_counter("gpumem_unmapped", &unmapped);
        if (vktl_kgsl_update(&g_img_saver.kgsl, ok, mapped + unmapped)) {
            gpu_bytes = g_img_saver.kgsl.bytes;
            gpu_source = ok ? "KGSL" : "last KGSL sample";
        }
    }
    if (env <= 0) {
        vka_ram_now(&in.mem_total, &in.mem_avail);
        const char *rs = getenv("DM_VK_RAM_SAVER");
        int need = mem_need(in.mem_total);
        if (vklr_auto(VKA_ENV("DM_VK_RAM_SAVER_AUTO", 1), rs && *rs, need ? 1 : in.mem_avail) && !setenv("DM_VK_RAM_SAVER", "1", 1)) {
            atomic_fetch_add(&vka_env_gen, 1);
            VLOGQ(mem, "RAM saver: on by itself for the rest of this run, %sMemAvailable %.0f of %.0f MiB (DM_VK_RAM_SAVER_AUTO)", need ? "the game reached its budget, " : "", in.mem_avail / 1048576.0, in.mem_total / 1048576.0);
        }
        in.fb_bytes = img_fb_bytes();   // (vktl_fb_counted: off MemAvailable in the RAM rule only)
        // Memory pressure (vktl_pressure_limit): /proc/pressure/memory, read before the limit so the reserve rule and the pressure term decide on the same state
        if (cfg.psi) psi_read(&in.psi_some10, NULL);
    }
    if (env <= 0 || (saver && !gpu_source)) {
        uint32_t heap = V.local_type < V.memp.memoryTypeCount ? V.memp.memoryTypes[V.local_type].heapIndex : 0;
        if (heap < V.memp.memoryHeapCount) in.heap_size = V.memp.memoryHeaps[heap].size;
        static PFN_vkGetPhysicalDeviceMemoryProperties2 gmp2;
        if (V.mem_budget && !gmp2) gmp2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)vk.vkGetInstanceProcAddr(V.inst, "vkGetPhysicalDeviceMemoryProperties2");
        if (V.mem_budget && gmp2 && heap < VK_MAX_MEMORY_HEAPS) {
            VkPhysicalDeviceMemoryBudgetPropertiesEXT bp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
            VkPhysicalDeviceMemoryProperties2 mp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, .pNext = &bp};
            gmp2(V.pd, &mp); in.heap_budget = bp.heapBudget[heap]; in.heap_usage = bp.heapUsage[heap];
            if (saver && !gpu_source) {
                for (uint32_t h = 0; h < mp.memoryProperties.memoryHeapCount; h++)
                    if (mp.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) gpu_bytes += bp.heapUsage[h];
                if (gpu_bytes) gpu_source = "VK_EXT_memory_budget";
            }
        }
    }
    if (env <= 0 || saver) in.ws_bytes = img_ws_bytes(cur_frame);
    int loaded = g_img_load.on, load = vktl_load_update(&g_img_load, env <= 0 && saver && VKA_ENV("DM_VK_IMG_LOAD_DROP", 1), cur_frame, imgs, in.ws_bytes, g_img_made_b);
    stage_update(&g_img_load, g_img_made_b, saver ? tnow : now_ns());
    int tight = vklr_tight(cfg.saver, g_img_tight, in.mem_avail);
    g_ram_total = in.mem_total; g_ram_avail = in.mem_avail;
    if (tight != g_img_tight) {
        static _Atomic int nt; g_img_tight = tight;
        if (atomic_fetch_add(&nt, 1) < 32) VLOGQ(tex, "image cache: RAM saver Strong %s (MemAvailable %.0f MiB, images %.0f MiB, working set %.0f MiB)", tight ? "out of RAM: only what the last frames drew stays" : "has RAM again", in.mem_avail / 1048576.0, imgs / 1048576.0, in.ws_bytes / 1048576.0);
    }
    if (env <= 0) {
        keep_frames = vktl_load_keep_frames(&g_img_load, cur_frame, img_keep_frames_env());
        in.recent_bytes = img_used_bytes(cur_frame, (uint64_t)keep_frames);
    }
    if (env > 0) g_psi.pressed = 0;   // (DM_VK_IMG_LIMIT_MB replaces the limit: pressure is not measured, so its state must not stay pressed: 15-frame updates, no margin)
    int was = g_psi.pressed, pressed = env <= 0 ? vktl_psi_update(&g_psi, &cfg, in.psi_some10, in.mem_total, in.mem_avail) : 0;
    vka_scratch_pressure(vklr_strong(cfg.saver) && pressed, vktl_load_quiet(&g_img_load, cur_frame, cfg.saver, pressed) ? g_img_load.frame : 0);
    uint64_t lim = env > 0 ? (uint64_t)env << 20 : vktl_limit(&in, &cfg, pressed), old = g_img_lim;
    // DM_VK_IMG_HOLD=1 (live, default 0 = off): while MemAvailable is under the reserve the limit does not rise above the last one (never under the working set). Under the
    // reserve the limit is the cache's own bytes (less half the shortfall with DM_VK_IMG_DEFICIT=1), so a cache that grew by a scene's load grew its limit with it: Ocarina of
    // Time at Lon Lon Ranch on an Odin 2 made 1 GiB of images in 10 s, the limit went 988 -> 1418 MiB with images at 1675 and a working set of 716, 72 MiB was evicted, and lmkd ended the game
    if (env <= 0 && VKA_ENV("DM_VK_IMG_HOLD", 0) && g_img_base_lim && in.mem_avail && in.mem_avail < vktl_reserve(in.mem_total, &cfg, pressed) && lim > g_img_base_lim) {
        uint64_t held = g_img_base_lim > in.ws_bytes ? g_img_base_lim : in.ws_bytes;
        if (held < lim) lim = held;
    }
    // The profile's low-RAM ceiling (low_ram_img_cache_max_mb, vka_lowram.h): on top of the measured limit, which still acts below it; DM_VK_IMG_LIMIT_MB replaces both
    uint64_t measured = lim, ceil_mb = env <= 0 && DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB && vka_low_ram() ? DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB : 0;
    lim = g_img_base_lim = vklr_ceiling(lim, ceil_mb << 20);
    g_img_keep = env <= 0 ? vktl_keep_set(&in, &cfg) : 0;
    if (load && vktl_keep_bytes(g_img_keep) < lim) lim = g_img_base_lim = vktl_keep_bytes(g_img_keep);
    if (load != loaded) {
        static _Atomic int n; static uint64_t eb;
        if (load && VKA_ENV("DM_VK_ATLAS_OBSERVE", 0)) atlas_start(g_img_load.frame);
        if (load) { eb = g_img_evict_b; g_load_end_ns = 0; }
        else g_load_end_ns = now_ns();
        if (atomic_load(&n) < 64 && vka_load_staging())
            VLOGQ(tex, "RAM saver load staging: %s, %.1f MiB in image spares", load ? "start" : "tail", vka_imem_spare_bytes() / 1048576.0);
        if (atomic_fetch_add(&n, 1) < 64) VLOGQ(tex, "image cache: %s (images %.0f MiB, working set %.0f MiB, %.0f MiB evicted meanwhile)", load ? "an area loads, the last one's images go (DM_VK_IMG_LOAD_DROP)" : "the area is loaded",
                                                imgs / 1048576.0, in.ws_bytes / 1048576.0, load ? 0.0 : (g_img_evict_b - eb) / 1048576.0);
    }
    g_img_keep_fr = vktl_keep_frames(&in, &cfg, keep_frames);
    // DM_VK_IMG_CAP_MB=<MiB> (live, default 0 = off): at most that many MiB of images kept, however much memory is free. RAM saver has its own ceiling and leaves this one out
    uint64_t uncapped = lim, cap = env <= 0 && !saver && !load ? (uint64_t)(VKA_ENV("DM_VK_IMG_CAP_MB", 0) > 0 ? VKA_ENV("DM_VK_IMG_CAP_MB", 0) : 0) << 20 : 0;
    g_atlas_lim = uncapped;
    if (cap && cap < lim) {
        uint64_t fr = keep_frames > VKTL_WS_FRAMES ? (uint64_t)keep_frames : 300, stay = img_stay_bytes(cur_frame, fr);
        lim = g_img_base_lim = vktl_image_cap(lim, cap, stay);
        if (lim < uncapped) { g_img_keep_fr = fr; if (stay > g_img_keep) g_img_keep = stay; }
    }
    if (saver) {
        static int source_logged;
        int frames = vktl_saver_keep_frames(vklr_keep_window(VKA_ENVF("DM_VK_RAM_SAVER_KEEP_FRAMES", NAN), cfg.saver, g_img_tight, VKTL_SAVER_KEEP_FRAMES));
        if (frames != keep_frames) in.recent_bytes = img_used_bytes(cur_frame, (uint64_t)frames);
        g_img_saver.keep_frames = frames;
        g_img_saver.keep = vktl_saver_keep(&in);
        g_img_saver.dry_bytes = 0;
        g_img_saver.anon = g_img_saver.swap = 0;
        g_img_saver.cpu_known = vkrs_status(&g_img_saver.anon, &g_img_saver.swap);
        in.saver_budget = vktl_saver_budget(&cfg, VKA_ENV("DM_VK_RAM_BUDGET_MB", 0), vka_mem_total());
        in.cache_allocated = vka_imem_cache_bytes(&g_img_saver.slack, &g_img_saver.spares);
        uint64_t cpu_bytes = g_img_saver.anon + g_img_saver.swap;
        // KGSL already excludes anonymous images. Other estimates can include both kinds of backing.
        uint64_t own = g_img_saver.cpu_known && !g_img_saver.kgsl.known ? vka_imem_own_bytes() : 0;
        in.process_total = vktl_saver_total(cpu_bytes, gpu_bytes, gpu_source != NULL, in.cache_allocated, own);
        g_img_saver.budget = in.saver_budget;
        g_img_saver.gpu = in.process_total - cpu_bytes;
        g_img_saver.placed = vktl_saver_total_placed(0, vka_mem_placed_nolock(), VKA_ENV("DM_VK_RAM_BUDGET_PLACED", 1) != 0);
        in.process_total = vktl_saver_total_placed(in.process_total, g_img_saver.placed, 1);
        g_img_saver.gpu_source = gpu_source ? gpu_source : "cache allocation estimate";
        g_img_saver.cache = in.cache_allocated;
        g_img_saver.made = g_img_made_b;
        g_img_saver.psi_some10 = in.psi_some10;
        if (vklr_strong(cfg.saver) && VKA_ENV("DM_VK_RAM_SAVER_DIAG", 0)) {
            if (in.process_total > g_sd.high_total) g_sd.high_total = in.process_total;
            if (in.cache_allocated > g_sd.high_cache) g_sd.high_cache = in.cache_allocated;
        }
        g_img_saver.cap = vktl_saver_cap(&in);
        lim = vktl_saver_limit(lim, vktl_saver_live_limit(g_img_saver.cap, g_img_saver.slack, g_img_saver.keep));
        if (!source_logged) { source_logged = 1; VLOG("RAM saver GPU memory source: %s", g_img_saver.gpu_source); }
    } else { g_img_saver.cap = 0; saver_log_ns = 0; }
    // The state vktl_pressure_limit gives RAM back in, and so the one vktl_evictable may take a GPU-written image in: the policy's own shrink mark, not a literal. With the
    // pressure term off there is no such state, so the gate stays shut, as the build before this rule had it
    // DM_VK_IMG_GPU_AVAIL_MB=<MiB> (live, default 0 = off): MemAvailable under that many MiB opens the gate as well (vktl_gpu_gate)
    int ga = VKA_ENV("DM_VK_IMG_GPU_AVAIL_MB", 0), gate_was = g_psi_shrink;
    g_psi_shrink = env <= 0 && vktl_gpu_gate(&cfg, pressed, in.psi_some10, in.mem_avail, ga > 0 ? (uint64_t)ga << 20 : 0);
    if (g_psi_shrink != gate_was) {
        static _Atomic int ngt;
        if (atomic_fetch_add(&ngt, 1) < 512) VLOGQ(tex, "image cache: GPU-written images %s (MemAvailable %.0f MiB, DM_VK_IMG_GPU_AVAIL_MB %d, PSI some avg10 %.1f %%, %llu GPU-written evicted so far)",
                                                    g_psi_shrink ? "may go after 120 unused frames" : "kept again", in.mem_avail / 1048576.0, ga, in.psi_some10 < 0 ? 0 : in.psi_some10, (unsigned long long)(g_gpu_evicted[GPU_GATE] + g_gpu_evicted[GPU_LOAD]));
    }
    if (pressed != was) {
        static _Atomic int np;
        if (atomic_fetch_add(&np, 1) < 32) VLOGQ(tex, "image cache: memory pressure %.1f %% (some avg10): %s, limit %llu MiB, images %.0f MiB (working set %.0f MiB, MemAvailable %.0f MiB, reserve %.0f MiB)", in.psi_some10 < 0 ? 0 : in.psi_some10,
                                                 pressed ? (in.psi_some10 >= cfg.shrink ? "shrinking" : "holding") : "eased, the RAM rule again", (unsigned long long)(lim >> 20), imgs / 1048576.0,
                                                 in.ws_bytes / 1048576.0, in.mem_avail / 1048576.0, vktl_reserve(in.mem_total, &cfg, pressed) / 1048576.0);
    }
    g_img_lim = lim; g_img_ws = in.ws_bytes;
    // A scene change trims old images even with RAM to spare. Its temporary limit can't predict what will fit next.
    if (load || !VKA_ENV("DM_VK_TEX_SOFT_AUTO", 1)) g_soft_tight = 0;
    else if (!g_soft_auto) {
        uint64_t room = cap ? uncapped : lim;
        g_soft_tight = vksoft_auto(g_soft_tight, in.ws_bytes, room);
        if (g_soft_tight >= VKSOFT_AUTO_RUN) {
            g_soft_auto = 1;
            VLOGQ(tex, "soft textures: Automatic threshold reached, the scene's images take %.0f MiB of the %.0f MiB cache limit (DM_VK_TEX_SOFT_AUTO)", in.ws_bytes / 1048576.0, room / 1048576.0);
        }
    }
    if (saver_log_due) { saver_log_ns = tnow; img_saver_log(); }
    uint64_t d = lim > old ? lim - old : old - lim;
    static _Atomic int nl;
    if ((!old || d >= 512 * VKTL_MIB) && atomic_fetch_add(&nl, 1) < 16) {
        if (env > 0) VLOG("image cache limit %llu MiB (DM_VK_IMG_LIMIT_MB; images %.0f MiB)", (unsigned long long)(lim >> 20), imgs / 1048576.0);
        else if (lim == g_img_base_lim && lim < measured) VLOGQ(tex, "image cache limit %llu MiB: a ceiling (DM_VK_IMG_CAP_MB, or the profile's low_ram_img_cache_max_mb on a low-RAM device; measured %llu MiB): images %.0f MiB, MemTotal %.0f MiB, MemAvailable %.0f MiB",
                                      (unsigned long long)(lim >> 20), (unsigned long long)(measured >> 20), imgs / 1048576.0, in.mem_total / 1048576.0, in.mem_avail / 1048576.0);
        else VLOGQ(tex, "image cache limit %llu MiB: images %.0f MiB, MemTotal %.0f MiB, MemAvailable %.0f MiB (reserve %.0f), image heap %.0f MiB, budget %.0f MiB, usage %.0f MiB%s",
                  (unsigned long long)(lim >> 20), imgs / 1048576.0, in.mem_total / 1048576.0, in.mem_avail / 1048576.0, vktl_reserve(in.mem_total, &cfg, pressed) / 1048576.0,
                  in.heap_size / 1048576.0, in.heap_budget / 1048576.0, in.heap_usage / 1048576.0, V.mem_budget ? "" : " (no VK_EXT_memory_budget)");
    }
    img_diag(&in, lim, imgs, &cfg, pressed);
}
// DM_VK_IMG_DIAG: the bytes each rule kept from the last prune pass (first rule that applies), by frames since the image was drawn: 0-8, 9-29, 30-119, 120 or more
enum { PB_SLOT, PB_PARENT, PB_WINDOW, PB_GPU, PB_USE, PB_LEFT, PB_N };
static int64_t g_pblk[PB_N][4];
static inline int prune_age_b(uint64_t cur, uint64_t last) { uint64_t a = cur > last ? cur - last : 0; return a < 9 ? 0 : a < 30 ? 1 : a < 120 ? 2 : 3; }
// DM_VK_RECREATE_DIAG. A victim is the last reference going away, never a park, a child or a descriptor
// refresh. Only the first new allocation can match. Nothing here decides whether content can be reused.
static rc_ring g_rc;
typedef struct {
    unsigned gone, made, hit, why[RC_REASONS], age[4], same, dirty, repeat, pairs, saved, induced, cap, censored;
    uint64_t bytes, ns, same_ns, dirty_ns, saved_ns, charge_ns;
} rc_stats;
static rc_stats g_rs;

// The CPU tracker alone cannot rule out GPU stores during an absence. Fold completed writes into a bounded
// table of 1 MiB regions. A hash collision can only move a match to unknown. Pending writes: probe_gpu.
enum { RC_REGIONS = 8192 };
static uint64_t g_rc_write[RC_REGIONS];
uint64_t rc_writes(uint64_t lo, uint64_t hi, uint64_t seq) {
    uint64_t newest = 0;
    for (uint64_t i = lo >> 20; i <= (hi - 1) >> 20 && i - (lo >> 20) < RC_REGIONS; i++) {
        uint64_t *w = &g_rc_write[i % RC_REGIONS];
        if (*w < seq) *w = seq;
        if (*w > newest) newest = *w;
    }
    return newest;
}
static int rc_tracked(const vka_img *im) {
    return im->mode == ST_TRACK && im->from_mem && im->pgen && !im->pdead && probe_cpu(im);
}

// The displaced image stays live in reality. Its last_frame includes memo hits. A hit closes the swap:
// pay for the cold image once, giving up the kept image if it has not returned yet. If the real cache
// releases the cold allocation first, the swap would exceed the new byte cap and earns no credit.
static void rc_charge(vka_img *im, int leaving) {
    if (!im->rc_pair) return;
    rc_victim *v = &g_rc.v[im->rc_pair - 1];
    if (v->cold != im->serial) { im->rc_pair = 0; return; }
    if (im->last_frame >= v->frame) { g_rs.induced++; g_rs.charge_ns += v->cold_ns; }
    else if (!leaving) return;
    else if (v->key.serial) g_rs.cap++;
    v->cold = 0; im->rc_pair = 0;
}
static void rc_check(rc_victim *v, int wrap) {
    if (!v->cold) return;
    smap_ent *e = map_get(v->cold);
    vka_img *im = e ? e->im : NULL;
    if (im && im->rc_pair == v - g_rc.v + 1) {
        rc_charge(im, 0);
        if (!wrap || !v->cold) return;
        im->rc_pair = 0;
    }
    // The observation window ended or the serial left the map. Charge any credit already taken.
    if (v->credited) g_rs.charge_ns += v->cold_ns;
    g_rs.censored++; v->cold = 0;
}
static int rc_replaceable(const vka_img *im, uint64_t frame, uint64_t done) {
    return im->rc_ns && im->bytes && !im->m.z && !im->m.spare && !im->rs && !im->par && !im->nkids && !im->holds &&
           im->last_frame && frame > im->last_frame + VKTL_WS_FRAMES && im->last_fence <= done && im->first_fence <= done &&
           im->pool_frame != frame && !im->pfb_frame && rc_tracked(im);
}
void rc_note(vka_img *im) {
    rc_charge(im, 1);
    if (!im->inited || !im->serial || !im->mem || !im->L.size) return;
    int why = im->rc_reason ? im->rc_reason - 1 : RC_RELEASE;
    rc_victim v = {.key = rc_identity(im), .frame = vka_frame(), .bytes = im->bytes, .ns = im->rc_ns,
                   .stamp = im->stamp, .gw = g_gwseq - 1, .reason = why, .tracked = rc_tracked(im)};
    if (why <= RC_SAVER && im->rc_repeat && img_pressed() && rc_replaceable(im, v.frame, vka_done())) {
        v.repeat = 1; v.blk = (uintptr_t)im->m.blk;
    }
    rc_check(&g_rc.v[g_rc.at], 1);
    rc_put(&g_rc, v); g_rs.gone++;
}
void rc_made(vka_img *im, uint64_t ns) {
    g_rs.made++; im->rc_ns = ns;
    rc_victim *v = rc_take(&g_rc, rc_identity(im));
    if (!v) return;
    rc_check(v, 0);
    uint64_t frame = vka_frame();
    g_rs.hit++; g_rs.why[v->reason]++; g_rs.age[prune_age_b(frame, v->frame)]++;
    g_rs.ns += ns; g_rs.bytes += v->bytes;
    uintptr_t a = (uintptr_t)im->mem;
    if (!v->tracked || !rc_tracked(im) || rc_writes(a, a + im->L.size, 0) > v->gw) return;
    if (nvn_dirty_since_span(im->span, im->mem, im->L.size, v->stamp)) { g_rs.dirty++; g_rs.dirty_ns += ns; return; }
    g_rs.same++; g_rs.same_ns += ns;
    im->rc_repeat = frame - v->frame <= VKTL_SHIELD_WINDOW;
    if (v->cold) { v->credited = 1; g_rs.saved++; g_rs.saved_ns += ns; }
}
// Only survivors of this prune, including the soft age margin beyond the working set. One cold allocation
// per victim, in the same block (or both dedicated), at least as large and cheaper per byte. No real moves.
static void rc_shadow(unsigned start, uint64_t frame, uint64_t done) {
    int marked = 0;
    for (unsigned i = start; i != g_rc.at; i = (i + 1) % RC_N) {
        rc_victim *v = &g_rc.v[i];
        if (!v->repeat || !v->key.serial) continue;
        g_rs.repeat++;
        if (!marked) { rc_slots(); marked = 1; }
        vka_img *cold = NULL;
        double best = (double)v->ns / v->bytes;
        for (int j = 0; j < g_nlive; j++) {
            vka_img *im = g_live[j];
            if (im->rc_pair || im->rc_repeat || im->rc_named || im->refs != 1 || im->smap_n != 1 ||
                (uintptr_t)im->m.blk != v->blk || im->bytes < v->bytes || (double)im->rc_ns >= best * im->bytes) continue;
            if (!rc_replaceable(im, frame, done)) continue;
            smap_ent *e = map_get(im->serial);
            if (!e || e->im != im || nvn_pool_live(im->pool, NULL, NULL) != im->pgen) continue;
            if (nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) continue;
            cold = im; best = (double)im->rc_ns / im->bytes;
        }
        if (cold) { cold->rc_pair = i + 1; v->cold = cold->serial; v->cold_ns = cold->rc_ns; g_rs.pairs++; }
    }
}

// Ten-second deltas. Victims and open swaps live across the boundary, so a charge can follow its saving
// in another window. Take the snapshots under the texture lock and format the lines outside it.
void probe_frame(void) {
    static uint64_t last;
    static int prev;
    int flags = !!rc_on() | (!!VKA_ENV("DM_VK_EDGE_LATE_SKIP", 1) << 1) | (ahead_mode() << 2);
    if (!flags && !prev) return;
    uint64_t now = now_ns();
    if (!prev) { prev = flags; last = now; return; }
    if (flags == prev && now - last < 10000000000ULL) return;
    double sec = (now - last) / 1e9;
    unsigned long long f = vka_frame();
    pthread_mutex_lock(&g_tmu);
    if (prev & 1) for (int i = 0; i < RC_N; i++) if (g_rc.v[i].cold) rc_check(&g_rc.v[i], !(flags & 1));
    rc_stats r = g_rs; g_rs = (rc_stats){0};
    unsigned collisions = g_rc.collisions, drops = g_rc.drops;
    g_rc.collisions = g_rc.drops = 0;
    if ((prev & 1) && !(flags & 1)) {
        memset(&g_rc, 0, sizeof g_rc);
        for (int i = 0; i < g_nlive; i++) {
            vka_img *im = g_live[i];
            im->rc_reason = im->rc_repeat = im->rc_pair = 0; im->rc_ns = 0;
        }
    }
    edge_stats e = g_edge; g_edge = (edge_stats){0};
    ra_stats a = g_as; g_as = (ra_stats){0};
    unsigned stale = atomic_exchange(&g_ra_stale, 0);
    uint64_t hmaj = atomic_exchange(&g_ra_helper_maj, 0), hmin = atomic_exchange(&g_ra_helper_min, 0);
    pthread_mutex_unlock(&g_tmu);
    if (prev & 1) VLOG("recreate diag: frame=%llu sec=%.2f gone=%u made=%u hit=%u MiB=%.2f why=%u/%u/%u/%u/%u/%u age=%u/%u/%u/%u same=%u dirty=%u unknown=%u "
                       "first_ms=%.2f same_ms=%.2f dirty_ms=%.2f collisions=%u drops=%u repeat=%u pairs=%u saved=%u induced=%u saved_ms=%.2f charge_ms=%.2f net_ms=%.2f cap=%u censored=%u",
                       f, sec, r.gone, r.made, r.hit, r.bytes / 1048576.0, r.why[0], r.why[1], r.why[2], r.why[3], r.why[4], r.why[5],
                       r.age[0], r.age[1], r.age[2], r.age[3], r.same, r.dirty, r.hit - r.same - r.dirty, r.ns / 1e6, r.same_ns / 1e6, r.dirty_ns / 1e6,
                       collisions, drops, r.repeat, r.pairs, r.saved, r.induced, r.saved_ns / 1e6, r.charge_ns / 1e6, ((double)r.saved_ns - r.charge_ns) / 1e6, r.cap, r.censored);
    if (prev & 2) VLOG("edge late: frame=%llu sec=%.2f skipped=%u dirty=%u dirty_ms=%.2f extra_max=%u extra_max_ms=%.2f",
                       f, sec, e.skip, e.dirty, e.ns / 1e6, e.edge, e.edge_ns / 1e6);
    if (prev >> 2) VLOG("ahead group: frame=%llu sec=%.2f groups=%u ids=%u eligible=%u queued=%u MiB=%.2f dup=%u suppressed=%u cap=%u drops=%u stale=%u "
                       "reads=%u covered=%u started=%u lead_ms=%.3f issue_ms=%.3f major=%llu minor=%llu helper_major=%llu helper_minor=%llu upload_ms=%.2f covered_ms=%.2f mode=%d",
                       f, sec, a.groups, a.ids, a.eligible, a.queued, a.bytes / 1048576.0, a.dup, a.suppressed, a.cap, a.drop, stale,
                       a.reads, a.covered, a.started, a.covered ? a.lead / 1e6 / a.covered : 0., a.started ? a.issue / 1e6 / a.started : 0.,
                       (unsigned long long)a.maj, (unsigned long long)a.min, (unsigned long long)hmaj, (unsigned long long)hmin, a.ns / 1e6, a.covered_ns / 1e6, prev >> 2);
    last = now; prev = flags;
}

static void prune_blk_log(uint64_t cur_frame, uint64_t total, uint64_t target, uint64_t freed) {
    static uint64_t at; static _Atomic int n;
    if (at && cur_frame - at < 120) return;
    at = cur_frame;
    if (atomic_fetch_add(&n, 1) >= 256) return;
    char r[PB_N][48];
    for (int k = 0; k < PB_N; k++) snprintf(r[k], sizeof r[k], "%.0f/%.0f/%.0f/%.0f", g_pblk[k][0] / 1048576.0, g_pblk[k][1] / 1048576.0, g_pblk[k][2] / 1048576.0, g_pblk[k][3] / 1048576.0);
    VLOGQ(tex, "image cache keeps, MiB by frames since drawn 0-8/9-29/30-119/120+ (frame %llu): a live pool slot names it %s, a level parent %s, keep window %s, GPU-written %s, "
               "in use (holds, fence, video) %s, candidates left %s; evicted %.0f MiB, %.0f MiB left over a target of %.0f MiB; keep %d frames (RAM saver %d), out of RAM %d",
          (unsigned long long)cur_frame, r[PB_SLOT], r[PB_PARENT], r[PB_WINDOW], r[PB_GPU], r[PB_USE], r[PB_LEFT], freed / 1048576.0, total / 1048576.0, target / 1048576.0,
          (int)g_img_keep_fr, (int)g_img_saver.keep_frames, g_img_tight);
}
static int prune_cmp(const void *a, const void *b) { const prune_ent *x = a, *y = b; return vktl_order(x->gpu, x->last, y->gpu, y->last); }
// Age-out (DM_VK_IMG_AGE, live): at most every 60 frames, images unused for that many frames go, a few a pass, so the cache does not carry the areas the player left until an
// area change pushes it over (Ocarina of Time on a 15 GB Thor: 1.9 of 3.3 GiB of images were of areas left, with 1.4 GiB of RAM available, and Android ended the launcher
// on the second screen for it). Default -1: while RAM is short (vktl_age_auto), and else only what was shown for a short time (vktl_aged); <frames> = always; 0 = off. Only images the
// prune could take and that can be uploaded again: never a GPU-written one (it would come back empty), a held one, a playing video's, one whose submission is not done, a level child's parent, or one that something besides its serials holds
// (vksm_cache_only), nor an atlas made ahead (DM_VK_ATLAS_PREFETCH: write_tex would make it again at once). One the GPU read through the pool stays ten times as long: its
// slot reads 0 for a frame when it is read again. Off with DM_VK_EAGER_TEX=1:
// an image only a pool slot names never moves its last_frame, so it would go and be made again at every pass (vka_tex_prune_locked's pool_keep)
int atlas_prefetch(void) { return VKA_ENV("DM_VK_ATLAS_PREFETCH", 1); }
rd_pair *g_rdp;
uint32_t g_nrdp, g_rdcap;
static int rdp_cmp(const void *a, const void *b) { const rd_pair *x = a, *y = b; return x->k != y->k ? (x->k > y->k) - (x->k < y->k) : (x->id > y->id) - (x->id < y->id); }
int prune_ids_gather(const prune_ent *c, int nc) {
    int ok = 1;
    for (int k = 0; k < nc; k++) c[k].im->pk = (uint32_t)k + 1;
    g_nrdp = 0;
    for (int id = 1; id < g_ntreg && ok; id++) {
        if (!g_treg[id].t.serial) continue;
        smap_ent *e = map_get(g_treg[id].t.serial);
        if (!e || !e->im || !e->im->pk) continue;
        if (g_nrdp == g_rdcap) { uint32_t nc2 = g_rdcap ? g_rdcap * 2 : 1024; rd_pair *n2 = realloc(g_rdp, nc2 * sizeof *n2); if (!n2) { ok = 0; break; } g_rdp = n2; g_rdcap = nc2; }
        g_rdp[g_nrdp++] = (rd_pair){e->im->pk - 1, (uint32_t)id};
    }
    for (int k = 0; k < nc; k++) c[k].im->pk = 0;
    if (ok) qsort(g_rdp, g_nrdp, sizeof *g_rdp, rdp_cmp);
    return ok;
}
static void img_age_out(uint64_t cur_frame) {
    enum { AGE_PASS = 64 };   // (images a pass: a whole area's at once took tens of ms of the replay thread)
    int age = VKA_ENV("DM_VK_IMG_AGE", -1), self = age < 0; static uint64_t last; static prune_ent c[AGE_PASS];
    if (self) age = vktl_age_auto(g_ram_total, g_ram_avail);
    int spare = self && !age && g_ram_total && g_ram_avail;   // (RAM is there: only what was shown for a short time, vktl_aged)
    if (spare) age = 3600;
    if (age <= 0 || cur_frame - last < 60 || VKA_ENV("DM_VK_EAGER_TEX", 0)) return;
    last = cur_frame;
    uint64_t done_fence = vka_done(); int video = dm_movie_playing(), nc = 0;
    for (int i = 0; i < g_nlive && nc < AGE_PASS; i++) {
        vka_img *im = g_live[i];
        if (im->nkids || im->gpu_owned || im->atlas_bytes || !im->last_frame || !vktl_aged(cur_frame, im->made_frame, im->last_frame, spare ? 0 : age, im->age_back)) continue;
        if (im->pfb_frame && cur_frame - im->pfb_frame < (uint64_t)age * 10) continue;
        if (vktl_evictable(cur_frame, im->last_frame, im->holds, 0, im->is_video && video, im->last_fence && done_fence < im->last_fence, 0) && vksm_cache_only(im, im->refs)) c[nc++] = (prune_ent){.im = im, .last = im->last_frame};
    }
    if (!nc) return;
    uint64_t before = g_img_bytes + vka_imem_zbytes(); int rd = prune_ids_gather(c, nc); uint32_t at = 0;
    for (int k = 0; k < nc; k++) {
        if (rd) { while (at < g_nrdp && g_rdp[at].k < (uint32_t)k) at++; for (; at < g_nrdp && g_rdp[at].k == (uint32_t)k; at++) redirty_id((int)g_rdp[at].id); }
        if (spare) vktl_gone_note(g_age_gone, vktl_gone_key(c[k].im->mem, c[k].im->d.width, c[k].im->d.height, c[k].im->d.format), cur_frame);
        img_evict_(c[k].im, !rd, RC_AGE);
    }
    uint64_t after = g_img_bytes + vka_imem_zbytes(), freed = before > after ? before - after : 0;
    g_img_evict_n += (uint64_t)nc; g_img_evict_b += freed;
    static _Atomic int n;
    if (atomic_fetch_add(&n, 1) < 128) VLOG("image cache age-out: evicted %d images unused for %d+ frames (%.1f MiB freed, %d live remaining, %.1f MiB; %sDM_VK_IMG_AGE)", nc, age, freed / 1048576.0, g_nlive, after / 1048576.0, spare ? "shown for a short time only, " : self ? "RAM is short, " : "");
}
// Small depth levels can be read thousands of frames after another target
// covered their entire address range. Leave these to normal image retirement.
static int overwrite_writer(const vka_img *im, vka_img **w, int nw, int from, int one2d) {   // from: vktl_sweep
    if (im->f.vk == VK_FORMAT_R32_SFLOAT && im->levels == 1 && im->layers == 1 && im->depth <= 1) {
        if (im->L.size <= VKTL_MIB) return nw;
        // A later use or delayed pool feedback can belong to a larger depth
        // level still needed after several partial writes to its storage.
        if (im->last_frame > im->wr_frame) one2d = 0;
    }
    uintptr_t lo = (uintptr_t)im->mem, end = lo + im->L.size;
    uint64_t last = im->wr_frame > im->last_frame ? im->wr_frame : im->last_frame;
    for (int j = from; j < nw && (uintptr_t)w[j]->mem < end; j++) {
        const vka_img *a = w[j];
        // Binding advances wr_frame even when no command writes the target.
        if (a == im || !a->gpu_first) continue;
        if (a->mem == im->mem && a->d.width == im->d.width && a->d.height == im->d.height) continue;
        if (vktl_overwritten(lo, im->L.size, last, one2d, (uintptr_t)a->mem, a->L.size, a->wr_frame)) return j;
    }
    return nw;
}
static void img_overwritten_out(uint64_t cur) {
    enum { EVERY = 10, MOST = 256, SMALL = 2 * VKTL_MIB };   // SMALL: they free next to nothing, and games do read them again (half and quarter size targets, up to 1600x896 of one byte)
    static uint64_t last, *wend; static vka_img **w; static int wcap;   // wend: vktl_sweep
    int unused = cur - last < EVERY ? 0 : supersede_frames();
    if (!unused || VKA_ENV("DM_VK_EAGER_TEX", 0)) return;
    last = cur;
    if (wcap < g_nlive) {
        int n = g_nlive + 256; vka_img **a = realloc(w, (size_t)n * sizeof *a); if (!a) return; w = a;
        uint64_t *e = realloc(wend, (size_t)n * sizeof *e); if (!e) return; wend = e; wcap = n;
    }
    int nw = 0, nc = 0, from = 0; prune_ent c[MOST]; uint64_t done = vka_done();
    if (!by_sorted()) return;   // this optional pruning pass can wait
    for (int i = 0; i < g_nby; i++) { vka_img *im = g_by[i]; if (im->gpu_owned && !im->rs && im->mode != ST_SPARSE && !im->par && !im->nkids) w[nw++] = im; }
    for (int i = 0; i < nw; i++) { uint64_t e = (uint64_t)(uintptr_t)w[i]->mem + w[i]->L.size; wend[i] = i && wend[i - 1] > e ? wend[i - 1] : e; }
    for (int i = 0; i < nw && nc < MOST; i++) {
        vka_img *im = w[i];
        if (im->L.size < SMALL || !im->last_frame || cur - im->last_frame < (uint64_t)unused || im->is_video || sup_kept(im->d.width, im->d.height, im->d.format, 0) || !vktl_evictable(cur, im->last_frame, im->holds, 0, 0, im->last_fence && done < im->last_fence, 0)) continue;
        // (one the game went on reading after its last write, vktl_park_keep, is drawn once and its content nowhere else: Ocarina's floor maps. Only all of it overwritten counts)
        int one2d = im->levels == 1 && im->layers == 1 && im->depth <= 1 && !vktl_park_keep(im->last_frame, im->wr_frame, VKTL_KEEP_FRAMES) && pfb_avail();
        from = vktl_sweep(wend, nw, from, (uint64_t)(uintptr_t)im->mem);
        int j = overwrite_writer(im, w, nw, from, one2d);
        if (j < nw && vksm_cache_only(im, im->refs)) {
            c[nc++] = (prune_ent){.im = im, .last = im->last_frame, .gpu = 1};
            if (vka_sup_diag()) sup_note(im, w, nw, j, one2d, cur);
        }
    }
    if (!nc) return;
    int rd = prune_ids_gather(c, nc);
    if (rd) for (uint32_t r = 0; r < g_nrdp; r++) redirty_id((int)g_rdp[r].id);
    for (int k = 0; k < nc; k++) {
        vka_img *im = c[k].im;
        g_sup_n++; g_sup_b += im->bytes; vktl_gone_note(g_sup_gone, vktl_gone_key(im->mem, im->d.width, im->d.height, im->d.format), cur);
        img_evict_(im, !rd, RC_OVERWRITE);
    }
}
VkResult image_create_view(const vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t level, uint32_t nlevels,
                                  uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz, VkImageView *out) {
    // A view in a format without storage use (an sRGB twin, or the image's own format when its storage use comes through a listed format: EXTENDED_USAGE, img_create)
    // leaves storage out; a view in another format that has it (R32_UINT over RGB9E5, R11G11B10 or RGBA8, bound as a shader image) keeps it (vka_fmtlist.h vkfl_view_usage)
    _Static_assert(VKFL_USAGE_STORAGE == VK_IMAGE_USAGE_STORAGE_BIT && VKFL_FEAT_STORAGE_IMAGE == VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, "vka_fmtlist.h usage bits");
    VkImageViewUsageCreateInfo vu = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = vkfl_view_usage(im->usage, feats(fmt))};
    if (fmt == VK_FORMAT_R64_UINT) vu.usage &= VK_IMAGE_USAGE_STORAGE_BIT;   // the atomic view needs no sampling or attachment support
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .pNext = vu.usage != im->usage ? &vu : NULL, .image = im->img, .viewType = type, .format = fmt, .components = *swz, .subresourceRange = {asp, level, nlevels, layer, nlayers}};
    return vk.vkCreateImageView(V.dev, &ci, NULL, out);
}

// Block drain (DM_VK_IMG_DRAIN_MB=<MiB>, live, default 256; 0 = off). Small images share 64 MiB blocks (vka_imgmem.c), and a block's memory goes back only with its last
// image, so evicting an image whose block keeps others frees no RAM: neither the limit's prune nor the age-out shrank the blocks. Ocarina of Time's grew to 2,048-2,240 MiB
// over a route, 807-1,496 MiB of it free space (2026-12-08), the GPU memory climb that pushed its file-backed pools out of the page cache and the game toward lmkd.
// At most every 60 frames, while the blocks' free space is over the cap, the blocks whose every image may go now and be uploaded again (img_age_out's rule, unused for
// DM_VK_IMG_KEEP_FRAMES) are emptied, the emptiest first, up to DRAIN_STEP_MB of images a pass. An image comes back in the fullest block it fits when the game binds it
// again (DM_VK_IMGMEM_FIT). A block that keeps an image in use, a GPU-written one (its content is nowhere else), a held one or one read through the texture pool in the
// last ten keeps (pfb_frame) is left as it is (counted in the log line).
// Moves (DM_VK_IMG_MOVE_MB=<MiB>, live, default 32; 0 = off): on Ocarina of Time's route no block qualified: every block over half free kept an image in use, read through the
// pool or GPU-written (aw359, 2026-12-08). So the pass runs at a submission's start (vka_tex_prepare, with cb: nothing recorded in it has used an image yet), and a block over
// half free whose images may each go or be moved (img_movable) is emptied too: the ones that may go evicted, the others moved with their content (img_move) into other
// blocks, up to DM_VK_IMG_MOVE_MB of moved images a pass. Without cb (DM_VK_IMG_MOVE_MB=0) only evictions, as before
typedef struct { const void *blk; vka_img *im; uint8_t cls; } drain_ent;   // cls: 0 may go, 1 in use, held or read through the pool, 2 GPU-written, 3 to be moved
typedef struct { int at, n; vka_imem_blkinfo b; } drain_blk;
enum { LOAD_IMAGES = 24, LOAD_VIEWS = 64 };
typedef struct {
    uint64_t start, last, returned, packed, logged, copied;
    unsigned no_fit, skipped, slot, create, budget, incomplete, busy;
    int changed;
} drain_stats;
static drain_stats g_load_drain;
static int drain_cmp(const void *a, const void *b) { uintptr_t x = (uintptr_t)((const drain_ent *)a)->blk, y = (uintptr_t)((const drain_ent *)b)->blk; return (x > y) - (x < y); }
static int drain_size_cmp(const void *a, const void *b) {
    uint64_t x = ((const drain_ent *)a)->im->bytes, y = ((const drain_ent *)b)->im->bytes;
    return (x < y) - (x > y);
}
static int drain_blk_cmp(const void *a, const void *b) { uint64_t x = ((const drain_blk *)a)->b.room, y = ((const drain_blk *)b)->b.room; return (x < y) - (x > y); }   // emptiest first
enum { MV_NWHY = 10 };
static const char *const g_mv_why[MV_NWHY] = {"held from outside recording", "an old zero-shared image", "a level child or parent", "never written", "sparse", "soft", "video",
                                             "over 16 levels", "multisampled", "the old image of a put-off slot write"};
static int img_unmovable(const vka_img *im) {
    return im->holds ? 0 : im->zold ? 1 : im->par || im->nkids ? 2 : !im->inited ? 3 : im->rs ? 4 : im->soft ? 5 : im->is_video ? 6 : im->levels > 16 ? 7
         : im->samples != 1 ? 8 : late_names(im->serial) ? 9 : -1;
}
static int img_movable(const vka_img *im) { return im->img && !im->m.z && img_unmovable(im) < 0; }
// A move preserves the image's creation parameters and does not count as load traffic.
// Packing reserves the run separately and needs every cached view. The ordinary drain
// can recreate unbound views on demand, as before.
static vka_img *move_create(const vka_img *im, const vka_imem *plan, drain_slots *slots) {
    vka_img *n = calloc(1, sizeof *n);
    if (!n) return NULL;
    VkImage img;
    if (image_create_handle(im, &img)) { free(n); return NULL; }
    n->img = img; n->usage = im->usage;
    if (plan) {
        if (!vka_imem_bind_move(img, plan)) goto fail;
    } else {
        VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, img, &mr);
        if (mr.size != im->bytes) goto fail;
        uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        if (mt == UINT32_MAX) mt = vka_mem_type(mr.memoryTypeBits, 0, 0);
        if (mt == UINT32_MAX || vka_imem_bind_kind(img, mt, &mr, im->gpu_owned || im->mode == ST_ZERO, &n->m)) goto fail;
    }
    view_ent **tail = &VIEWS(n);
    for (view_ent *v = im->views; v; v = v->next) {
        if (!plan) {
            int named = drain_view(slots, im->serial, v->v, VK_NULL_HANDLE);
            if (named < 0) goto fail;
            if (!named) continue;
        }
        view_ent *w = malloc(sizeof *w);
        if (!w) goto fail;
        *w = *v; w->next = NULL;
        if (image_create_view(n, v->f, v->t, v->asp, v->l0, v->nl, v->a0, v->na, &v->swz, &w->v)) { free(w); goto fail; }
        *tail = w; tail = &w->next;
    }
    return n;
fail:
    img_destroy(n);
    return NULL;
}
// A load pass reserves every destination and duplicates every cached view before it
// records anything for this block. Do not run image policy again (mip floor, usage,
// learned formats), count a move as new load traffic or create a fresh allocation.
static int load_reserve(drain_ent *e, int count, vka_img **dst, load_budget *left, drain_stats *stats, int idle) {
    const vka_imem *src[LOAD_IMAGES];
    vka_imem plan[LOAD_IMAGES] = {0};
    int views = 0;
    if (count > left->images) { stats->budget++; return 0; }
    for (int i = 0; i < count; i++) {
        src[i] = &e[i].im->m;
        for (view_ent *v = e[i].im->views; v; v = v->next)
            if (++views > left->views) { stats->budget++; return 0; }
    }
    // Reject a pass over its slot budget before reserving. Cancelling a
    // reservation caches a failed fit, which would also suppress the next load.
    if (left->bounded) for (int i = 0; i < count; i++) {
        move_slots_result result = move_slots(e[i].im, NULL, left);
        if (result == MOVE_SLOTS_OK) continue;
        if (result == MOVE_SLOTS_BUDGET) stats->budget++; else stats->slot++;
        return 0;
    }
    int fit = vka_imem_plan(src, plan, (uint32_t)count);
    if (fit <= 0) {
        if (fit < 0) stats->skipped++; else stats->no_fit++;
        return 0;
    }
    if (!left->bounded) for (int i = 0; i < count; i++) if (move_slots(e[i].im, NULL, NULL) != MOVE_SLOTS_OK) {
        stats->slot++;
        vka_imem_finish(src[0], plan, (uint32_t)count, VKA_PACK_CANCEL);
        return 0;
    }
    // Charge attempts too, even if creating a later image or view fails.
    left->images -= count; left->views -= views;
    for (int i = 0; i < count; i++) {
        dst[i] = move_create(e[i].im, &plan[i], NULL);
        if (dst[i]) continue;
        stats->create++;
        for (int j = 0; j < i; j++) img_destroy(dst[j]);
        vka_imem_finish(src[0], plan, (uint32_t)count, VKA_PACK_CANCEL);
        return 0;
    }
    vka_imem_finish(src[0], plan, (uint32_t)count, idle ? VKA_PACK_IDLE : VKA_PACK_LOAD);
    for (int i = 0; i < count; i++) dst[i]->m = plan[i];
    return 1;
}
int g_slots_incomplete;
static int drain_slots_ok(drain_slots *slots, const drain_ent *e, int count) {
    for (int i = 0; i < count; i++) if (e[i].cls == 3)
        for (view_ent *v = e[i].im->views; v; v = v->next)
            if (drain_view(slots, e[i].im->serial, v->v, VK_NULL_HANDLE) < 0) return 0;
    return 1;
}
// At submission start under g_tmu, copy every level and layer. Swap in place so
// all serials follow the move. The caller barriers the copies and invalidates
// the recording memo before any draws. Keep both allocations through the copy.
static int img_move(vka_img *im, VkCommandBuffer cb, vka_img *reserved, drain_slots *slots) {
    vka_img *n = reserved ? reserved : move_create(im, NULL, slots);
    if (!n) return 0;
    vka_img_barrier(cb, n->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkImageCopy c[16]; uint32_t nc = 0;
    for (uint32_t lv = 0; lv < im->levels && nc < 16; lv++) {
        VkImageSubresourceLayers sr = {im->aspect, lv, 0, im->layers};
        c[nc++] = (VkImageCopy){sr, {0, 0, 0}, sr, {0, 0, 0}, {im->w >> lv ? im->w >> lv : 1, im->h >> lv ? im->h >> lv : 1, im->depth >> lv ? im->depth >> lv : 1}};
    }
    vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, n->img, VK_IMAGE_LAYOUT_GENERAL, nc, c);
    vka_rp_image_move();
    VkImage oi = im->img; vka_imem od = im->m; void *ov = im->views; uint64_t ob = im->bytes;
    uint64_t pf = vka_rp_prep_fence();
    if (reserved) move_slots(im, n, NULL);
    else {
        // The new list has just the views with slots, in the old list's order.
        view_ent *w = n->views;
        for (view_ent *v = im->views; v && w; v = v->next)
            if (drain_view(slots, im->serial, v->v, w->v) > 0) w = w->next;
    }
    im->img = n->img; im->m = n->m; im->views = n->views; im->first_fence = pf;
    if (im->last_fence < pf) im->last_fence = pf;   // even a cold destination is in use until this copy finishes
    n->img = oi; n->m = od; n->views = ov; n->bytes = ob;
    vka_after(reserved ? pf : vka_fence_last() + 1, img_retired, n);
    return 1;
}
// Follow the cache's load edges, including three seconds after the working set
// returns. Count actual releases (including normal retirement) separately from
// copies recorded. g_tmu serializes this with the load detector.
static int load_drain_tick(int enabled, int early, uint64_t now, uint64_t frame) {
    if (g_load_end_ns && now - g_load_end_ns >= VKTL_LOAD_TAIL_NS) g_load_end_ns = 0;
    int on = enabled && (early || g_img_load.on || g_load_end_ns);
    if (!on && !g_load_drain.start) return 0;
    uint64_t packed, returned = vka_imem_returns(&packed, NULL);
    if (!g_load_drain.start) {
        if (early) VLOGQ(tex, "Strong: packing before load confirmation at frame %llu, %.1f MiB free in blocks", (unsigned long long)frame, vka_imem_slack() / 1048576.0);
        g_load_drain.start = now; g_load_drain.logged = returned; g_load_drain.returned = returned; g_load_drain.packed = packed;
    }
    int due = !on || !g_load_drain.last || now - g_load_drain.last >= 1000000000ull;
    if (due && (g_load_drain.changed || returned != g_load_drain.logged)) {
        VLOGQ(tex, "image load drain: frame %llu +%.2f s, %.0f MiB returned in blocks (%.0f MiB by moves), %.1f MiB copied, %.1f MiB free in blocks, "
                   "blocks refused: no fit %u, cached or unavailable %u, ambiguous slot %u, create/bind/view %u, budget %u; prepares skipped: incomplete slots %u, busy %u",
              (unsigned long long)frame, (now - g_load_drain.start) / 1e9, (returned - g_load_drain.returned) / 1048576.0,
              (packed - g_load_drain.packed) / 1048576.0, g_load_drain.copied / 1048576.0, vka_imem_slack() / 1048576.0,
              g_load_drain.no_fit, g_load_drain.skipped, g_load_drain.slot, g_load_drain.create, g_load_drain.budget, g_load_drain.incomplete, g_load_drain.busy);
        g_load_drain.changed = 0;
        g_load_drain.last = now; g_load_drain.logged = returned;
    }
    if (!on) memset(&g_load_drain, 0, sizeof g_load_drain);
    return on;
}
// Moves wait for a prepare at which every submission before the one being recorded (its fence from the replay worker: vka_rp_prep_fence) is done (up to DRAIN_IDLE_WAIT frames; then the pass evicts only). A moved image's
// texture IDs name its new image at once, and every part handed to the GPU reads the pool set when it runs (slot_late_locked): one still on the GPU would sample the new
// image before the copy. Putting the slot write off instead leaves the part being recorded reading the old image while its draws write the new one
static uint64_t g_drain_mv_pass, g_drain_mv_timeout;
void img_drain_blocks(uint64_t cur_frame, VkCommandBuffer cb) {   // caller holds g_tmu; cb: the submission's, at its start (vka_tex_prepare), for moves
    enum { DRAIN_STEP_MB = 64, DRAIN_IDLE_WAIT = 60, DRAIN_MOVE_MAX = 128 };   // DRAIN_MOVE_MAX: images moved a pass (each one an image made, bound and copied on this thread)
    int cap = VKA_ENV("DM_VK_IMG_DRAIN_MB", 256), mmb = cb ? VKA_ENV("DM_VK_IMG_MOVE_MB", 32) : 0; static uint64_t last;
    int enabled = cap > 0 && cur_frame && !VKA_ENV("DM_VK_EAGER_TEX", 0);
    // A later submission may have run before this one on another replay queue.
    // The contiguous done fence alone cannot tell whether that work is still live.
    static uint64_t highest;
    uint64_t pf = vka_rp_prep_fence();
    if (pf > highest) highest = pf;
    int was = g_load_drain.start != 0;
    int early = g_img_load.frame && !g_load_end_ns && vktl_load_quiet(&g_img_load, cur_frame, VKA_ENV("DM_VK_RAM_SAVER", 0), g_psi.pressed)
                && enabled && mmb > 0 && g_nlive <= 4096 && VKA_ENV("DM_VK_IMG_LOAD_PACK", 1) && VKA_ENV("DM_VK_IMG_LOAD_DRAIN", 1);
    // Allow one fence recheck three frames after a busy GPU refused a pass.
    // Keep the 15-frame limit on work and all other refusals.
    static uint64_t checked;
    static int retry_busy;
    int retry = early && cur_frame - checked < 15;
    if (early) {
        if (retry && (!retry_busy || cur_frame - checked < 3)) return;
        if (!retry) checked = cur_frame;
        // Above the cap leave the ordinary drain and its timeout in charge.
        early = vka_imem_slack() <= ((uint64_t)cap << 20);
    }
    retry_busy = 0;
    int load = (was || early || g_img_load.on || g_load_end_ns) && load_drain_tick(enabled && mmb > 0 && VKA_ENV("DM_VK_IMG_LOAD_DRAIN", 1), early, now_ns(), cur_frame);
    if (!enabled) return;
    if (load) {
        // Before confirmation, move at most once per pressure update.
        if (was && cur_frame - last < (early ? 15 : 3)) return;
        if (early && mmb > 4) mmb = 4;
        if (g_slots_incomplete) { g_load_drain.incomplete++; g_load_drain.changed = 1; return; }
    } else if (cur_frame - last < 60) return;
    // A CPU wait can also restart prepare at the same fence while its first part still runs.
    if (mmb > 0 && (!pf || pf < highest || g_slots_incomplete || vka_done() + 1 != pf || vka_tick_done() < vka_tick_queued())) {
        if (load) { retry_busy = early && !retry; g_load_drain.busy++; g_load_drain.changed = 1; return; }
        if (cur_frame - last < 60 + DRAIN_IDLE_WAIT) return;
        mmb = 0; g_drain_mv_timeout++;
    } else if (mmb > 0) g_drain_mv_pass++;
    if (early) checked = cur_frame;
    last = cur_frame;
    uint64_t t_pass = now_ns(), slack = vka_imem_slack(), capb = load ? ((early ? 32ull : 8ull) << 20) - 1 : (uint64_t)cap << 20;
    // Between loads use only the otherwise idle 60-frame pass. No waiting, new memory blocks or evictions.
    // Reserve all the views and ranges before recording. Limit the work to one block, 1 MiB, four images and eight views.
    int idle = !load && !g_img_load.on && !g_img_load.frame && !g_load_end_ns && slack <= capb && g_nlive <= 4096
               && VKA_ENV("DM_VK_IMG_IDLE_PACK", 1) && VKA_ENV("DM_VK_IMG_LOAD_DROP", 1) && VKA_ENV("DM_VK_IMG_LIMIT_MB", 0) <= 0
               && vktl_idle_pack(VKA_ENV("DM_VK_RAM_SAVER", 0), slack, mmb, g_slots_incomplete, pf, highest);
    if (!idle && slack <= capb) return;
    if (idle) capb = (8ull << 20) - 1;
    int pack = load || idle;
    drain_stats pass = {0}, *stats = idle ? &pass : &g_load_drain;
    static drain_ent *e; static drain_blk *g; static prune_ent *sel; static int ecap;
    if (!g_nlive) return;
    if (ecap < g_nlive) {
        int n = g_nlive + 256; drain_ent *a = realloc(e, (size_t)n * sizeof *a); if (!a) return; e = a;
        drain_blk *b = realloc(g, (size_t)n * sizeof *b); if (!b) return; g = b;
        prune_ent *c = realloc(sel, (size_t)n * sizeof *c); if (!c) return; sel = c; ecap = n;
    }
    enum { DRAIN_MIN_FRAMES = 300, DRAIN_POOL_MULT = 10 };   // (never colder than DRAIN_MIN_FRAMES, whatever DM_VK_IMG_KEEP_FRAMES says: a working-set image would go and come back each pass)
    uint64_t done_fence = vka_done(), keep = (uint64_t)img_keep_frames_env(); int video = dm_movie_playing(), ne = 0;
    if (keep < DRAIN_MIN_FRAMES) keep = DRAIN_MIN_FRAMES;
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i];
        if (!im->m.blk || im->m.z) continue;
        int gpu = im->gpu_owned;
        // pfb_frame: a texture the GPU read through the pool gets the null view when evicted and reads 0 for a frame when it is read again ("Texture pool reads"), so one
        // read that way stays until DRAIN_POOL_MULT times the keep went by since (a lightmap of an area left long ago no longer holds its block for good).
        int pool_hot = im->pfb_frame && cur_frame - im->pfb_frame <= keep * DRAIN_POOL_MULT;
        int go = !pack && !gpu && !im->nkids && !pool_hot && im->last_frame && cur_frame - im->last_frame > keep && im->refs == (int)im->smap_n   // (vksm_cache_only)
                 && vktl_evictable(cur_frame, im->last_frame, im->holds, 0, im->is_video && video, im->last_fence && done_fence < im->last_fence, 0);
        e[ne++] = (drain_ent){im->m.blk, im, (uint8_t)(go ? 0 : mmb > 0 && img_movable(im) ? 3 : gpu ? 2 : 1)};
    }
    qsort(e, (size_t)ne, sizeof *e, drain_cmp);
    int ng = 0, nblk = 0, by_gpu = 0, by_use = 0;   // blocks over half free that stay: one keeps a GPU-written image, or only images in use, held or read through the pool (none movable)
    // Why those stay: by_runs blocks hold runs of no image in the cache (runs_out: parked images, or memory freed and waiting for its fence); why[]: their images that may
    // not move, by img_unmovable's reason; busy: images not moved because this pass waited out an idle GPU (DRAIN_IDLE_WAIT)
    int by_runs = 0, why[MV_NWHY] = {0}, busy = 0; uint32_t runs_out = 0;
    for (int i = 0; i < ne;) {
        int j = i, ngo = 0, nmv = 0, ngpu = 0;
        for (; j < ne && e[j].blk == e[i].blk; j++) ngo += !e[j].cls, nmv += e[j].cls == 3, ngpu += e[j].cls == 2;
        vka_imem_blkinfo bi; vka_imem_blk_info(&e[i].im->m, &bi);
        nblk++;
        // (runs over n: another image of the block, not in the cache, or one whose memory is not back yet; a block with moves only when over half free: the copy is worth it)
        int worth = idle ? bi.used <= (1ull << 20) && bi.used + bi.room <= slack : pack ? bi.room && bi.used + bi.room <= slack : !nmv || bi.room > bi.used;
        if (worth && ngo + nmv == j - i && bi.runs == (uint32_t)(j - i)) g[ng++] = (drain_blk){i, j - i, bi};
        else if (bi.room > bi.used) {
            if (ngpu) by_gpu++; else by_use++;
            if (bi.runs != (uint32_t)(j - i)) { by_runs++; runs_out += bi.runs > (uint32_t)(j - i) ? bi.runs - (uint32_t)(j - i) : 0; }
            for (int q = i; q < j; q++) if (e[q].cls == 1 || e[q].cls == 2) { int w = mmb > 0 ? img_unmovable(e[q].im) : -1; if (w >= 0) why[w]++; else busy++; }
        }
        i = j;
    }
    qsort(g, (size_t)ng, sizeof *g, drain_blk_cmp);
    // On a packing pass every selected image moves. A block that will not fit
    // entirely in existing holes stays intact. There is no eviction timeout.
    // left: the free space once this pass's blocks are emptied. A freed block takes its room out of it; the memory type's kept empty block (the first emptied of a type
    // with none, vka_imem_free) stays, and adds its images' bytes to it
    // mv_b: the bytes of the images moved this pass (DM_VK_IMG_MOVE_MB); a block whose moves would pass it waits for a later pass. sel[k].gpu: 1 = to be moved
    // av: the blocks moved images must not go to: every block this pass empties, and the ones waiting for the move budget (a moved image put there would move again)
    // A freed block takes its room and the moved bytes (placed in other blocks' free space) out of left; the kept empty block adds its evicted bytes
    int ns = 0, nb = 0, nav = 0, over = 0, mv_n = 0; uint64_t img_b = 0, mv_b = 0, left = slack, mvcap = (uint64_t)(mmb > 0 ? mmb : 0) << 20; uint8_t spare[VK_MAX_MEMORY_TYPES] = {0};
    drain_slots slots = {0};
    enum { NAV = 64 };
    const void *av[NAV]; vka_img *reserved[LOAD_IMAGES];
    // A pending load can be a menu. Keep the idle limits on decisions, views and descriptor work until confirmation.
    load_budget budget = idle || (load && early) ? (load_budget){4, 8, 262144, 8, 1} : (load_budget){LOAD_IMAGES, LOAD_VIEWS, 0, 0, 0};
    static int idle_next;   // sorted rank only, under g_tmu
    vktl_drain_span span = vktl_drain_scan(budget.bounded, ng, &idle_next);
    for (int k = span.first; k < span.end && img_b < (uint64_t)DRAIN_STEP_MB << 20 && left > capb; k++) {
        uint64_t bm = 0; int bn = 0; for (int q = g[k].at; q < g[k].at + g[k].n; q++) if (e[q].cls == 3) bm += e[q].im->bytes, bn++;
        if (pack) {
            // Empty whole blocks only. Try the largest runs first.
            stats->changed = 1;
            if (mv_b + bm > mvcap || bn > budget.images || g[k].b.used + g[k].b.room > left) { stats->budget++; continue; }
            qsort(e + g[k].at, (size_t)bn, sizeof *e, drain_size_cmp);
            if (!load_reserve(e + g[k].at, bn, reserved + ns, &budget, stats, idle)) continue;
        } else if (bm) {
            if (mv_b + bm > mvcap || mv_n + bn > DRAIN_MOVE_MAX || nav == NAV) { over++; if (nav < NAV) av[nav++] = e[g[k].at].blk; continue; }
            if (!drain_slots_ok(&slots, e + g[k].at, g[k].n)) continue;
        }
        if (!pack && nav < NAV) av[nav++] = e[g[k].at].blk;
        mv_b += bm; mv_n += bn; nb++;
        for (int q = g[k].at; q < g[k].at + g[k].n; q++) { sel[ns++] = (prune_ent){.im = e[q].im, .last = e[q].im->last_frame, .gpu = e[q].cls == 3}; img_b += e[q].im->bytes; }
        uint32_t t = g[k].b.type < VK_MAX_MEMORY_TYPES ? g[k].b.type : 0;
        if (budget.bounded) idle_next = 0;
        if (idle) break;
        if (pack) left -= g[k].b.room + g[k].b.used;
        else if (g[k].b.spare || spare[t]) left = left > g[k].b.room + bm ? left - g[k].b.room - bm : 0;
        else { spare[t] = 1; left += g[k].b.used > bm ? g[k].b.used - bm : 0; }
    }
    if (pack && !ns) {
        if (idle && ng) VLOGQ(tex, "image idle pack skipped: %d blocks, no fit %u, cached %u, slots %u, create %u, budget %u",
                             ng, stats->no_fit, stats->skipped, stats->slot, stats->create, stats->budget);
        return;
    }
    enum { DRAIN_LOG_MAX = 1000 };   // (a pass every 60 frames or more: about 300 lines in a 7-minute route)
    static _Atomic int nlog;
    char wb[512]; int wl = 0; wb[0] = 0;
    for (int w = 0; w < MV_NWHY && wl < (int)sizeof wb; w++) if (why[w]) wl += snprintf(wb + wl, sizeof wb - (size_t)wl, "%s%d %s", wl ? ", " : "", why[w], g_mv_why[w]);
    if (!ns) {
        free(slots.links[0]); free(slots.links[2]);
        if (atomic_fetch_add(&nlog, 1) < DRAIN_LOG_MAX)
            VLOGQ(tex, "image memory blocks: %.0f MiB free in %d blocks, none can be emptied now (over half free and kept: %d by a GPU-written image, %d by images in use, held or read through the pool; "
                       "%d of them hold %u runs of no image in the cache; images there that may not move: %s; %d not moved for want of an idle GPU; %d waiting for the move budget; pass %.2f ms; "
                       "DM_VK_IMG_DRAIN_MB %d, DM_VK_IMG_MOVE_MB %d)", slack / 1048576.0, nblk, by_gpu, by_use, by_runs, runs_out, wl ? wb : "none", busy, over, (now_ns() - t_pass) / 1e6, cap, mmb);
        return;
    }
    uint64_t before = g_img_bytes, moved_b = 0, t0 = now_ns(); int nmoved = 0, nmfail = 0, nev = 0;
    if (nav) vka_imem_avoid(av, nav);
    // Moved views follow their actual slots. Only evictions need the current registrations.
    int rd = ns > mv_n && prune_ids_gather(sel, ns); uint32_t rd_at = 0;
    for (int k = 0; k < ns; k++) {
        if (!sel[k].gpu) {
            if (rd) { while (rd_at < g_nrdp && g_rdp[rd_at].k < (uint32_t)k) rd_at++; for (; rd_at < g_nrdp && g_rdp[rd_at].k == (uint32_t)k; rd_at++) redirty_id((int)g_rdp[rd_at].id); }
            img_evict_(sel[k].im, !rd, RC_DRAIN); nev++; continue;
        }
        uint64_t b = sel[k].im->bytes;
        if (img_move(sel[k].im, cb, pack ? reserved[k] : NULL, &slots)) { nmoved++; moved_b += b; } else nmfail++;
    }
    free(slots.links[0]); free(slots.links[2]);
    if (nav) vka_imem_avoid(NULL, 0);
    uint64_t dt = now_ns() - t0;
    if (nmoved) { vka_barrier(cb); memo_flush(); }   // (the copies before anything later in the submission writes or reads the
    // new images; views made of the old ones are gone: the recording memo is made again)
    if (idle) {
        uint64_t retired; vka_imem_returns(NULL, &retired);
        VLOGQ(tex, "image idle pack: frame %llu, %d images, %.2f MiB copied, %.1f MiB free before, %.2f ms, %.0f MiB returned by earlier idle moves",
              (unsigned long long)cur_frame, nmoved, moved_b / 1048576.0, slack / 1048576.0, (now_ns() - t_pass) / 1e6, retired / 1048576.0);
        return;
    }
    if (load) { stats->copied += moved_b; return; }
    uint64_t freed = before > g_img_bytes ? before - g_img_bytes : 0;   // (only evictions change the live bytes)
    if (g_img_saver.cap) g_img_saver.drain_freed += freed;
    g_img_evict_n += (uint64_t)nev; g_img_evict_b += freed;
    if (atomic_fetch_add(&nlog, 1) < DRAIN_LOG_MAX) VLOGQ(tex, "image memory blocks drained: %d blocks emptied: %d images evicted (%.1f MiB, unused for %llu+ frames), %d moved with their content (%.1f MiB copied, "
                                               "%d could not be: their blocks stay; %.2f ms; passes with moves %llu, %llu without them for want of an idle GPU), %.0f MiB free in %d blocks before (over half free and kept: %d by a GPU-written image, %d by images in use, held or read "
                                               "through the pool; %d of them hold %u runs of no image in the cache; images there that may not move: %s; %d not moved for want of an idle GPU; "
                                               "%d waiting for the move budget; pass %.2f ms; DM_VK_IMG_DRAIN_MB %d, DM_VK_IMG_MOVE_MB %d)",
                                               nb, nev, freed / 1048576.0, (unsigned long long)keep, nmoved, moved_b / 1048576.0, nmfail, dt / 1e6, (unsigned long long)g_drain_mv_pass, (unsigned long long)g_drain_mv_timeout, slack / 1048576.0, nblk, by_gpu, by_use, by_runs, runs_out, wl ? wb : "none", busy, over,
                                               (now_ns() - t_pass) / 1e6, cap, mmb);
}
void vka_tex_prune_locked(uint64_t request) {   // bytes about to be made, 0 at prepare
    uint64_t cur_frame = vka_frame();
    if (!cur_frame) return;
    park_expire(cur_frame);
    vktl_cfg cfg = img_cfg();
    img_limit_update(cur_frame, cfg);
    // Spares go at once under pressure, and while Strong is out of RAM: MemAvailable can be under its reserve with PSI under the pressed threshold (e8zb, 2026-12-11: 9 small
    // spares, 87 MiB, held into the last area load, where Strong ran out of RAM at 187 MiB). Each prune frees what came back since the last, so an image evicted for a new one
    // still hands its memory on within the frame
    vka_imem_spare_tick(g_psi.pressed || g_img_tight);
    img_age_out(cur_frame);
    img_overwritten_out(cur_frame);
    int pressed = g_psi.pressed;
    uint64_t total_bytes = g_img_bytes + vka_imem_zbytes();
    // DM_VK_PRUNE_MS=<ms> (0, the default: all at once): the most replay-thread time a frame gives to evictions. A prune takes the cache from its limit down a sixteenth,
    // about 900 images in Mario Kart World at a 2300 MiB limit, and that took 0.8-1.2 s in one frame on Turnip (Adreno 740; each race lap met one). With a budget the
    // evictions go on in the next frames until the target is reached; the cache is over its limit by what was made meanwhile
    static uint64_t prune_frame, prune_ns; static int base_more, saver_more;
    uint64_t budget_ns = (uint64_t)VKA_ENV("DM_VK_PRUNE_MS", 0) * 1000000ull, t_prune = 0;
    if (!budget_ns) base_more = saver_more = 0;
    uint64_t base_target = vktl_target(g_img_base_lim, g_img_keep, &cfg, pressed);
    int base_due = vktl_prune_due(total_bytes, g_img_base_lim, base_target, base_more);
    // Strong can reclaim uploads outside the working set even when the ordinary prune has a lower
    // target but must keep those uploads. Stop using this shorter window once the new image fits.
    static uint64_t room_dry;
    uint64_t room_floor = vktl_keep_bytes(g_img_ws);
    uint64_t room_request = vklr_room(cfg.saver, request);
    uint64_t room_target = vklr_room_target(total_bytes, room_request, room_floor);
    int room_due = room_request && g_img_base_lim && room_target < total_bytes && room_dry != cur_frame;
    uint64_t saver_keep = g_img_saver.keep, saver_limit = 0, saver_target = 0;
    if (g_img_saver.cap) {
        saver_limit = vktl_saver_live_limit(g_img_saver.cap, vka_imem_slack() + vka_imem_spare_bytes(), saver_keep);
        saver_target = vktl_target(saver_limit, saver_keep, &cfg, pressed);
        if (total_bytes <= saver_limit) g_img_saver.dry_bytes = 0;
    }
    uint64_t limit_bytes = vktl_saver_limit(g_img_base_lim, saver_limit);
    int saver_due = saver_limit && saver_limit < g_img_base_lim && g_img_saver.dry_frame != cur_frame + 1 &&
                    vktl_saver_prune_due(total_bytes, saver_limit, saver_target, saver_more, g_img_saver.dry_bytes);
    if (!base_due) base_more = 0;
    if (!saver_due) saver_more = 0;
    if (!room_due && (g_prune_dry == cur_frame || (!base_due && !saver_due))) return;
    uint64_t limit_target = base_due ? base_target : total_bytes;
    if (saver_due && saver_target < limit_target) limit_target = saver_target;
    uint64_t target = room_due && room_target < limit_target ? room_target : limit_target;
    if (budget_ns) {
        if (prune_frame != cur_frame) { prune_frame = cur_frame; prune_ns = 0; }
        if (prune_ns >= budget_ns) return;
        t_prune = now_ns();
    }
    static prune_ent *c; static int ccap; int nc = 0;
    if (ccap < g_nlive) {
        int n = g_nlive + 256; prune_ent *p = realloc(c, (size_t)n * sizeof *p);
        if (!p) return;
        c = p; ccap = n;
    }
    uint64_t done_fence = vka_done(); int video = dm_movie_playing();
    // A texture a shader reads only through the pool (a bindless handle from a record in a storage buffer: Ocarina of Time's lightmaps) is never bound by a draw,
    // so its last_frame does not move: evicting it rewrote its slot (redirty_ids), write_tex made it again at the next submission, and the cache evicted and
    // remade thousands of images a second (Turnip under 1 fps, a crash in Qualcomm's driver). An image a live pool slot names is in use: it stays, and a working
    // set over the limit is kept (logged below). Only with DM_VK_EAGER_TEX=1 (default 0): without it no image is made for a slot alone, so nothing to keep
    // Atlases made at their slot write are such images too (DM_VK_ATLAS_PREFETCH; Ocarina's baked lighting): evicted after 300 frames unread and made again one frame later,
    // up to 187 MB of them in one frame every 301 frames in Zora's Domain (frames of 100-355 ms under the RAM saver)
    int eager = VKA_ENV("DM_VK_EAGER_TEX", 0), pool_keep = eager || (atlas_prefetch() && g_atlas_bytes), npool = 0;
    if (pool_keep)
        for (int id = 1; id < g_ntreg; id++) {
            const treg_ent *te = &g_treg[id];
            if (!eager && !light_atlas(te)) continue;
            if (!te->t.serial || (te->t.pool && te->pgen && nvn_pool_live(te->t.pool, NULL, NULL) != te->pgen)) continue;   // (a finalized pool's slot has the null view: treg_dead)
            smap_ent *se = map_get(te->t.serial);
            if (se && se->im && (eager || se->im->atlas_bytes) && se->im->pool_frame != cur_frame) { se->im->pool_frame = cur_frame; npool++; }
        }
    uint64_t gpu_kept = 0; int ngpu_kept = 0;
    // The shipped pressure policy (DM_VK_IMG_PSI=1) also keeps the working set out of the candidates: the target is never under it, but the array order is the LRU order and
    // a GPU-only image is protected for 120 frames, so the oldest candidate can be one the scene used 3 frames ago (and g_img_ws is up to 60 frames stale). With the pressure
    // term off (DM_VK_IMG_PSI=0) there is none of that: the cache is the build before this rule. A pinned limit replaces the rule, and this guard with it
    int pinned = g_img_pinned > 0;
    // DM_VK_IMG_DIAG: what keeps each image from this pass, by the first rule that keeps it and frames since it was drawn (prune_blk_log). Since 484 (e8v, 2026-12-11:
    // 469 MiB counted evictable at death, but the light atlases a pool slot names never are)
    int once_pf = g_park_once_bytes && vktl_park_once_pressure(cfg.saver, g_img_tight, saver_due) ? park_frames() : 0;
    unsigned rc_start = g_rc.at;
    int dg = VKA_ENVF("DM_VK_IMG_DIAG", 0.0) > 0;
    if (dg) memset(g_pblk, 0, sizeof g_pblk);
#define PBLK(k, im) do { if (dg) g_pblk[k][prune_age_b(cur_frame, (im)->last_frame)] += (im)->bytes; } while (0)
    static const void *hot[VKLR_HOT_BLOCKS];
    int sd = vklr_strong(cfg.saver) && VKA_ENV("DM_VK_RAM_SAVER_DIAG", 0);
    int room_keep = room_due && vklr_strong(cfg.saver) && VKA_ENV("DM_VK_RAM_SAVER_ROOM_KEEP", 1);
    // Leave the reserve after the full request and everything made since the sample. A run of large
    // misses in one frame must not spend the same MemAvailable on each of them.
    int room_frames = 0;
    if (room_due && (room_keep || sd) && vktl_ws_active(&cfg, pinned) && !pressed && !g_img_tight &&
        !g_psi_shrink && !g_img_load.frame && !g_load_end_ns &&
        vktl_sub(vktl_sub(g_ram_avail, g_img_made_b - g_img_saver.made), room_request) >= vktl_reserve(g_ram_total, &cfg, 0)) {
        room_frames = vklr_keep_frames(cfg.saver, 0, g_img_saver.keep_frames);
        memset(hot, 0, sizeof hot);
    }
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i];
        if (room_frames && im->m.blk && !im->m.z && vktl_keep_ws(cur_frame, im->last_frame)) hot[vklr_block_slot(im->m.blk)] = im->m.blk;
        if (pool_keep && im->pool_frame == cur_frame) { PBLK(PB_SLOT, im); continue; }
        if (im->nkids) { PBLK(PB_PARENT, im); continue; }   // (a level child's parent: its children see its image)
        // Only unreferenced, parked images can use the exception. Keep the saver's age and recurrence guards and the GPU fence and grace below.
        int once = once_pf && !im->refs && im->gpu_owned && !im->holds && !im->is_video && im->last_fence <= done_fence &&
                   !vktl_skip_keep(g_img_saver.keep_frames, cur_frame, im->last_frame) && !img_pool_dead(im) && park_once_stale(im, cur_frame, once_pf);
        int base = !once && base_due && !vktl_skip_ws(&cfg, pinned, cur_frame, im->last_frame) && !vktl_skip_keep(g_img_keep_fr, cur_frame, im->last_frame);
        // Apart from these keeps only uploadable images can go to meet the process budget. The ordinary prune keeps its own eligibility and target.
        int saver = saver_due && vktl_saver_candidate((uint64_t)g_img_saver.keep_frames, cur_frame, im->last_frame, im->bytes, im->holds, im->gpu_owned && !once, im->is_video, im->saver_recurs);
        int room = room_due && vktl_saver_candidate(VKTL_WS_FRAMES, cur_frame, im->last_frame, im->bytes, im->holds, im->gpu_owned, im->is_video, im->saver_recurs);
        if (!base && !saver && !room) {   // (an image past the saver's own window that it still refuses is GPU-written or in use: vktl_saver_candidate)
            uint64_t sk = im->saver_recurs && (uint64_t)g_img_saver.keep_frames < VKTL_SHIELD_WINDOW ? VKTL_SHIELD_WINDOW : (uint64_t)g_img_saver.keep_frames;
            int aged = saver_due && !vktl_skip_keep(sk, cur_frame, im->last_frame);
            PBLK(!aged ? PB_WINDOW : im->gpu_owned ? PB_GPU : PB_USE, im); continue;
        }
        int gpu = im->gpu_owned;
        if (gpu && !once && !gpu_redrawn(im)) { PBLK(PB_GPU, im); gpu_kept += im->bytes; ngpu_kept++; continue; }   // (its content is nowhere else: vktl_gpu_redrawn)
        if (vktl_evictable(cur_frame, im->last_frame, im->holds, gpu, im->is_video && video, im->last_fence && done_fence < im->last_fence, once || (gpu && gpu_allowed(im)))) {
            PBLK(PB_LEFT, im); c[nc++] = (prune_ent){im, im->last_frame, once ? VKTL_ONCE_FIRST : gpu, base, saver, room};
        } else if (im->gpu_owned) { PBLK(PB_GPU, im); gpu_kept += im->bytes; ngpu_kept++; }
        else PBLK(PB_USE, im);
    }
#undef PBLK
    qsort(c, (size_t)nc, sizeof *c, prune_cmp);
    uint64_t bytes_freed = 0; int pruned = 0;
    // An eviction is whole images, so one of them can cross what the target respects: refused when what would be left is under what the policy keeps. A zero-shared image
    // (im->bytes 0, its bytes the shared allocation's, counted once in total_bytes and released with the last image of its create info) is not predicted here: it is never
    // in the working set either (that exclusion ran above), and the working set is what this guard protects. The prerequisite is vktl_sub's: a lone image is the whole cache
    uint64_t last_age = 0;
    int cut = 0, rd = 0; uint32_t rd_at = 0;   // rd: the candidates' IDs gathered (1), not yet (0), or no memory for them (-1: redirty_ids per image)
    for (int k = 0; k < nc && total_bytes > target; k++) {
        int base = c[k].base && total_bytes > base_target, saver = c[k].saver && total_bytes > saver_target;
        int room = c[k].room && total_bytes > room_target;
        if (!base && !saver && !room) continue;
        if (budget_ns && vktl_budget_spent(budget_ns, k, prune_ns + (now_ns() - t_prune))) { cut = 1; break; }
        uint64_t bytes = c[k].im->bytes;
        int base_ok = base && !vktl_guard_ws(&cfg, pinned, total_bytes, bytes, g_img_keep);
        int saver_ok = saver && vktl_sub(total_bytes, bytes) >= saver_keep;
        int room_ok = room && vktl_sub(total_bytes, bytes) >= room_floor;
        if (!base_ok && !saver_ok && !room_ok) continue;
        if (!vksm_cache_only(c[k].im, c[k].im->refs)) continue;
        // Making a hole beside a working-set image cannot return the block. Only spare a recent
        // upload the room request alone would take. Charge it to that request and its floor so
        // neither a replacement victim nor an image crossing the original floor pays for it.
        int eligible = 0;
        if (room_frames && room_ok && !base && !saver && vktl_skip_keep(room_frames, cur_frame, c[k].last)) {
            const void *blk = c[k].im->m.blk;
            eligible = blk && !c[k].im->m.z && hot[vklr_block_slot(blk)] == blk;
            if (eligible && room_keep) {
                if (sd) g_sd.kept++;
                room_target += bytes; room_floor += bytes;
                target = room_target < limit_target ? room_target : limit_target;
                continue;
            }
        }
        uint64_t before = g_img_bytes + vka_imem_zbytes();
        if (c[k].gpu == VKTL_ONCE_FIRST) g_park_pressure++;
        else if (c[k].gpu) gpu_gone(c[k].im, cur_frame, g_psi_shrink ? GPU_GATE : GPU_LOAD);
        if (!rd) rd = prune_ids_gather(c, nc) ? 1 : -1;
        if (rd > 0) { while (rd_at < g_nrdp && g_rdp[rd_at].k < (uint32_t)k) rd_at++; for (; rd_at < g_nrdp && g_rdp[rd_at].k == (uint32_t)k; rd_at++) redirty_id((int)g_rdp[rd_at].id); }
        if (!base_ok) {   // (the saver alone took it)
            uint64_t key = vktl_gone_key(c[k].im->mem, c[k].im->d.width, c[k].im->d.height, c[k].im->d.format);
            vktl_gone_note(g_saver_gone, key, cur_frame);
            if (sd) saver_diag_note(vktl_gone_slot(g_saver_gone, key), rc_identity(c[k].im), cur_frame - c[k].last, saver_ok, room_ok, eligible);
            g_img_saver.evicted++; g_img_saver.evicted_bytes += bytes;
        }
        if (dg) g_pblk[PB_LEFT][prune_age_b(cur_frame, c[k].last)] -= bytes;
        img_evict_(c[k].im, rd < 0, base_ok ? RC_BASE : RC_SAVER);
        uint64_t after = g_img_bytes + vka_imem_zbytes(), b = before > after ? before - after : 0;
        pruned++; bytes_freed += b; total_bytes = after; last_age = cur_frame - c[k].last;   // (skipped candidates break the array's order: not c[pruned - 1])
    }
    if (budget_ns) {
        prune_ns += now_ns() - t_prune;
        base_more = cut && base_due && total_bytes > base_target;
        saver_more = cut && saver_due && total_bytes > saver_target;
    }
    // A completed pass can leave only protected images, or no image small enough for the floor's remaining headroom.
    // dry_frame: no saver pass again this frame (an area load's hundreds of misses would each rescan and sort the live images for nothing)
    if (saver_due && !cut && total_bytes > saver_target) { g_img_saver.dry_bytes = total_bytes; g_img_saver.dry_frame = cur_frame + 1; }
    if (dg && (g_img_tight || g_img_saver.dry_frame == cur_frame + 1)) prune_blk_log(cur_frame, total_bytes, target, bytes_freed);
    if (pruned && rc_on()) rc_shadow(rc_start, cur_frame, done_fence);
    g_img_evict_n += (uint64_t)pruned; g_img_evict_b += bytes_freed;
    if (pruned) {
        static _Atomic int n; static int was_cut;   // (a prune spread over frames is one line, its first)
        int quiet = was_cut; was_cut = cut;
        if (!quiet && atomic_fetch_add(&n, 1) < 128)
            VLOGQ(tex, "image cache pruned: evicted %d images unused for %llu+ frames (%.1f MiB freed, %d live remaining, %.1f MiB, limit %.0f MiB)%s",
                 pruned, (unsigned long long)last_age, bytes_freed / 1048576.0, g_nlive, total_bytes / 1048576.0, limit_bytes / 1048576.0,
                 cut ? "; the frame's budget is spent, the rest in the next frames (DM_VK_PRUNE_MS)" : "");
    }
    if (total_bytes > g_img_base_lim && !cut) g_prune_dry = cur_frame;
    if (room_due && !cut && total_bytes > room_target) room_dry = cur_frame;
    if (total_bytes > limit_bytes && !cut) {   // what is left is in use: kept over the limit (logged when the excess first appears and each time it grows by 256 MiB)
        static uint64_t logged; static _Atomic int n;
        if (total_bytes >= logged + 256 * VKTL_MIB && atomic_fetch_add(&n, 1) < 8) {
            logged = total_bytes;
            VLOGQ(tex, "image cache over its limit: %.0f MiB of images, limit %.0f MiB; the rest was used in the last %d frames, is held, is named by a texture pool slot (%d images) or is GPU-written (%d images, %.0f MiB: its content cannot be uploaded again), so it stays",
                 total_bytes / 1048576.0, limit_bytes / 1048576.0, VKTL_KEEP_FRAMES, npool, ngpu_kept, gpu_kept / 1048576.0);
        }
    }
}
// DM_VK_IMG_WATCH=<serial>[,<serial>…] (diagnostic, live): every frame's GPU writes to those images, with the write's site (who writes a GPU-baked image when it should not)
extern _Atomic uint32_t vka_env_gen;
#endif
