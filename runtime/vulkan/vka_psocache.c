// Pipelines, one part: the driver's pipeline cache on the device's storage
#if defined(__ANDROID__)
#include "vka_pso_parts.h"

// ---------- The pipeline cache ----------
// DM_VK_PCACHE (restart): unset = $DM_TEMP/vk_pipelines[-<driver>]-fp0.bin (-fp0: the cache's generation, vka_fpenv.h VKA_PCACHE_GEN); a path = that file, as named; 0 = no
// file (the run starts empty and keeps nothing: a cold run). DM_VK_GUEST_FPCR=1 keeps no file either: its pipelines are compiled with the game's FPCR, and no later run
// may read them (vka_fpenv.h). The files of the generation before (vk_pipelines[-<driver>].bin, pipelines compiled with the game's flush-to-zero FPCR before 2026-11-08)
// are removed when the default file is opened, with their stamps. Before 2026-11-03 "0"
// was taken as a file named 0 in the working folder, so a second "cold" run read the first one's pipelines back (stutter-agent cold2gpl: 10 MB read, warm)
// The file is kept for one shader library at a time: its stamp <file>.lib (vka_pckeep.h; written with each save) names the library it was saved with (vka_shader_lib_id) and
// lists the shaders whose pipelines it holds with their entry hashes. A file of another library is read when its shaders are mostly byte for byte the same in this one
// (a restamped library, a delta update): the stale shaders it holds (changed or dropped since) may be at most DM_VK_PCACHE_KEEP percent (restart; default 50; 0 = a file of
// another library is never read) of the live ones, counted over every update the file was carried across; otherwise, or with no stamp, the run starts empty and its first
// save replaces the file. Before 2026-11-08 the file kept the shaders of every library ever played, and a driver that deserializes and uploads every shader of a cache when
// it is opened (Mesa's vk_pipeline_cache_load; Turnip gives each its code and private memory) paid for all of them: Ocarina of Time's 72 MB Turnip cache held 1,791 shaders,
// two of them from libraries before the HMMA spill fix with 80 and 54 KB of private memory a fiber, and opening it committed 5.2 GB of GPU memory, after which the game
// was killed by lmkd at its first 3D frames (docs/reference/memory.md "Pipeline cache of earlier shader libraries"). From then until the stamp listed its shaders, every
// library update started empty, and the first start after one waited minutes for its pipelines (docs/reference/memory.md "A shader library update that threw the
// pipeline cache away")
uint64_t g_pc_lib;   // the library this run's cache file is stamped with (0: none known; no stamp written)
int g_pc_persisted;   // under g_save_mu after startup
_Atomic size_t g_pc_size;     // what the driver reported for the cache when its file was last read or written (0: not known), as g_pc_persisted: save_now skips a cache that did not grow
vka_pck_stamp g_pck;   // the shaders the file was read with that this library has the same, and the stale estimate (the stamp's; written again with this run's)
static uint64_t pck_hash_of(void *ctx, uint64_t key) { (void)ctx; return vka_shader_content(key); }
VkPipelineCache g_pc;
char g_pc_path[1024], g_pw_path[1100], g_pw_shared[1100];
_Atomic uint64_t g_made, g_save_ns, g_saved_at;
double g_create_ms;
uint64_t g_ngfx, g_ncs, g_nfail, g_ncs_over, g_create_ns, g_frame_made;   // all pipelines made (frame path, background and prewarm); g_frame_made / g_create_ns: on the frame path only
uint64_t g_probe_hit, g_probe_miss, g_probe_miss_ns;          // GPL: the cache-only try before a link (VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT)
_Atomic uint64_t g_save_ns_total, g_hy_draws, g_pw_wait_ns;
static void *saver_main(void *a);
pthread_mutex_t g_save_mu = PTHREAD_MUTEX_INITIALIZER;   // one save at a time (the saver thread, a forced save)
// Mesa's Android API 35 build hides maintenance8. Without synchronized merge,
// exclude all other host access to g_pc during vkMergePipelineCaches. Compiles
// and the library budget query share the read lock. Saves already hold g_save_mu,
// and the opening query precedes pw_start.
pthread_rwlock_t g_pc_access = PTHREAD_RWLOCK_INITIALIZER;
// Writers first: the default (readers first) can keep the one merge waiting for as long as compile workers overlap during the hold
__attribute__((constructor)) static void pc_access_init(void) {
    pthread_rwlockattr_t a; pthread_rwlockattr_init(&a);
#ifdef __ANDROID__
    pthread_rwlockattr_setkind_np(&a, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);   // (bionic; the Mac tests that build this part keep the default)
#endif
    pthread_rwlock_init(&g_pc_access, &a); pthread_rwlockattr_destroy(&a);
}
VkResult pc_graphics(VkPipelineCache cache, const VkGraphicsPipelineCreateInfo *ci, VkPipeline *p) {
    int sync = cache && cache == g_pc && pc_host_sync();
    if (sync) pthread_rwlock_rdlock(&g_pc_access);
    VkResult r = vk.vkCreateGraphicsPipelines(V.dev, cache, 1, ci, NULL, p);
    if (sync) pthread_rwlock_unlock(&g_pc_access);
    return r;
}
vka_save_queue g_save_queue = VKA_SAVE_QUEUE_INIT;
int g_sv_up;
const void *g_pc_map;
size_t g_pc_map_len;
// A by-reference merge can keep any of these distinct snapshot inodes alive.
struct pc_compute_state g_pc_compute[HC_MAP_MAX];
unsigned g_pc_compute_n;   // under g_save_mu after startup
// The mapped file's pages out of memory once read (the load walks every entry, a save copies every entry still in the file): an entry a pipeline asks for later is read
// again from flash, a few KB
static void pc_map_release(void) {
    if (g_pc_map) madvise((void *)g_pc_map, g_pc_map_len, MADV_PAGEOUT);
    for (unsigned i = 0; i < g_pc_compute_n; i++) madvise(g_pc_compute[i].data, g_pc_compute[i].len, MADV_PAGEOUT);
}
// Before a save's copy: the file read in order on the saver's thread. The copy (vkGetPipelineCacheData) holds the driver's cache lock while it reads every entry still in
// the file, in its hash order: from flash that is hundreds of MB of scattered faults with every pipeline lookup waiting on the lock; read here first, it copies from memory
static void pc_prefetch(const void *map, size_t len) {
    if (!map) return;
    madvise((void *)map, len, MADV_WILLNEED);
    volatile uint8_t sink = 0; const volatile uint8_t *p = map;
    for (size_t o = 0; o < len; o += 4096) sink ^= p[o];
    (void)sink;
}
static void pc_map_prefetch(void) {
    pc_prefetch(g_pc_map, g_pc_map_len);
    for (unsigned i = 0; i < g_pc_compute_n; i++) pc_prefetch(g_pc_compute[i].data, g_pc_compute[i].len);
}
void pc_name(char *path, size_t size) {   // the cache's file, "" = none is kept
    const char *e = getenv("DM_VK_PCACHE"), *t = getenv("DM_TEMP"), *home = getenv("HOME");
    path[0] = 0;
    if ((e && !strcmp(e, "0")) || vka_fp_guest()) return;
    if (e && *e) snprintf(path, size, "%s", e);
    else if ((t && *t) || (home && *home)) vka_pcache_name(path, size, t && *t ? t : home, vka_driver_tag(), vka_pcache_gen(V.sysmem_cache));
}
static void pc_open_once(void) {
    const char *e = getenv("DM_VK_PCACHE"), *t = getenv("DM_TEMP"), *home = getenv("HOME");
    pc_name(g_pc_path, sizeof g_pc_path);
    if (g_pc_path[0] && !(e && *e)) {   // a custom driver (DM_VK_DRIVER) keeps its own file, so switching drivers leaves the system driver's cache alone
        const char *dt = vka_driver_tag(), *dir = t && *t ? t : home;
        char old[1024], olds[1100]; vka_pcache_name(old, sizeof old, dir, dt, "");   // the generation before: never read again
        snprintf(olds, sizeof olds, "%s.lib", old);
        if (!unlink(old)) VLOGQ(pso, "pipeline cache %s of the generation before " VKA_PCACHE_GEN " (compiled with the game's FPCR) removed", old);
        unlink(olds);
    }
    if (g_pc_path[0]) {   // a killed hold may have left its transfer file behind
        char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.hold.snapshot", g_pc_path); unlink(tmp);
    }
    // The prewarm list (pw_*): the pipeline keys of earlier runs on this driver, a file per driver as the cache (vka_fpenv.h vka_pwlist_name), so a profile's seed can be
    // made from one driver's runs; the game's lists of its other drivers are taken as starters (game_list_next). DM_VK_PREWARM_FILE overrides; with DM_VK_PCACHE, <that file>.keys
    const char *pf = getenv("DM_VK_PREWARM_FILE");
    g_pw_shared[0] = 0;
    if (pf && *pf) snprintf(g_pw_path, sizeof g_pw_path, "%s", pf);
    else if (e && *e && strcmp(e, "0")) snprintf(g_pw_path, sizeof g_pw_path, "%s.keys", e);
    else if ((t && *t) || (home && *home)) {
        const char *dir = t && *t ? t : home;
        vka_pwlist_name(g_pw_path, sizeof g_pw_path, dir, vka_driver_tag());
        snprintf(g_pw_shared, sizeof g_pw_shared, "%s/" VKA_PWLIST_SHARED, dir);   // (every driver's list before 2026-11-18: pw_load takes it once)
    }
    g_pc_lib = g_pc_path[0] ? vka_shader_lib_id() : 0;
    if (g_pc_path[0] && vka_pck_take_back(g_pc_path, g_pc_lib)) VLOG("pipeline cache %s: the one of this shader library was set aside by a start on another, and is taken back", g_pc_path);
    size_t mapped = 0;
    const void *data = g_pc_path[0] ? vka_cache_map(g_pc_path, &mapped) : NULL;
    size_t n = mapped;
    if (data) {
        // The header names the device: a cache of another driver is dropped here (the driver would ignore it too)
        if (!vka_cache_header_matches(data, n, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, V.props.vendorID, V.props.deviceID, V.props.pipelineCacheUUID)) { VLOGQ(pso, "pipeline cache %s has an incompatible header: started empty", g_pc_path); n = 0; }
    }
    memset(&g_pck, 0, sizeof g_pck);
    if (n && g_pc_lib) {   // the stamp: the library the file was saved with and the shaders it holds
        char sp[1100]; snprintf(sp, sizeof sp, "%s.lib", g_pc_path);
        char *sb = NULL; long sl = 0; FILE *sf = fopen(sp, "rb");
        if (sf) { fseek(sf, 0, SEEK_END); sl = ftell(sf); fseek(sf, 0, SEEK_SET); if (sl > 0 && sl < (64l << 20) && (sb = malloc((size_t)sl)) && fread(sb, 1, (size_t)sl, sf) != (size_t)sl) sl = 0; fclose(sf); }
        vka_pck_stamp old; vka_pck_parse(sb ? sb : "", sb ? (size_t)sl : 0, &old); free(sb);
        int keep = VKA_ENV("DM_VK_PCACHE_KEEP", 50); size_t live, changed; uint64_t dead; uint64_t t0 = now_ns();
        int d = vka_pck_decide(&old, g_pc_lib, keep, pck_hash_of, NULL, &g_pck, &live, &changed, &dead);
        double ms = (now_ns() - t0) / 1e6;
        switch (d) {
        case VKA_PCK_CARRIED:
            VLOGQ(pso, "pipeline cache %s (%zu bytes) is of another shader library: kept, %zu of the %zu shaders it lists are byte for byte the same in this one (%zu changed or dropped: "
                 "their pipelines are made again), %llu stale shaders in the file in all, at most %d%% of the kept ones allowed (DM_VK_PCACHE_KEEP; %.0f ms)", g_pc_path, n, live, old.n, changed,
                 (unsigned long long)dead, keep, ms); break;
        case VKA_PCK_UNVERIFIED:
            VLOGQ(pso, "pipeline cache %s (%zu bytes) is of another shader library: kept, its stamp (an older host's) names one library but lists no shaders; they are counted from this "
                 "run on", g_pc_path, n); break;
        case VKA_PCK_STALE:
            VLOGQ(pso, "pipeline cache %s (%zu bytes) is of another shader library: started empty, %zu of the %zu shaders it lists are the same in this one, %llu stale (changed or "
                 "dropped by this and earlier updates), over DM_VK_PCACHE_KEEP=%d%% of them (%.0f ms)", g_pc_path, n, live, old.n,
                 (unsigned long long)(old.dead + changed), keep, ms); n = 0; break;
        case VKA_PCK_OFF:
            VLOG("pipeline cache %s (%zu bytes) is of another shader library: started empty (DM_VK_PCACHE_KEEP=0; the next save replaces it)", g_pc_path, n); n = 0; break;
        case VKA_PCK_NO_STAMP:
            VLOGQ(pso, "pipeline cache %s (%zu bytes) is not stamped with its shader library: started empty (it may hold every library's shaders, which would all be loaded; the next "
                 "save replaces it)", g_pc_path, n); n = 0; break;
        default: break;
        }
        if (!vka_pck_reads(d)) vka_pck_free(&g_pck);
        if (d == VKA_PCK_STALE && vka_pck_aside(g_pc_path)) VLOG("pipeline cache %s: the other library's is set aside for a start on it, until this one's preparation is complete", g_pc_path);
        vka_pck_free(&old);
    }
    vka_pc_ref ref = {VKA_PC_REF_STYPE, NULL, 1, 0};
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .pNext = n && V.driver_id == VK_DRIVER_ID_MESA_TURNIP ? &ref : NULL,
                                    .flags = V.pc_merge ? VK_PIPELINE_CACHE_CREATE_INTERNALLY_SYNCHRONIZED_MERGE_BIT_KHR : 0,
                                    .initialDataSize = n, .pInitialData = n ? data : NULL};
    VkResult r = vk.vkCreatePipelineCache(V.dev, &ci, NULL, &g_pc);
    int by_ref = data && !r && n && ref.honoured;
    if (by_ref) { g_pc_map = data; g_pc_map_len = mapped; pc_map_release(); }   // (kept for the process: the driver's entries point into it)
    else if (data) munmap((void *)data, mapped);   // (the driver holds its own copy now: the file's pages are not needed this run)
    if (data) vka_cache_drop_file(g_pc_path);
    if (r && n) { ci.initialDataSize = 0; ci.pInitialData = NULL; r = vk.vkCreatePipelineCache(V.dev, &ci, NULL, &g_pc); vka_pck_free(&g_pck); n = 0; }   // (started empty after all)
    if (r) { g_pc = VK_NULL_HANDLE; VRED("vkCreatePipelineCache %d: pipelines are built without a cache", r); }
    else VLOGQ(pso, "pipeline cache %s: %zu bytes read (its stamp lists %zu shaders, %llu stale)%s", g_pc_path[0] ? g_pc_path : e && !strcmp(e, "0") ? "(none: DM_VK_PCACHE=0)" : vka_fp_guest() ? "(none: DM_VK_GUEST_FPCR=1)" : "(not kept: no DM_TEMP or HOME)", n,
              g_pck.n, (unsigned long long)g_pck.dead, by_ref ? "; its entries stay in the mapped file until a pipeline asks for them" : n ? "; the driver copied every entry" : "");
    if (!r && n) atomic_store(&g_save_ns, now_ns());   // the loaded snapshot already covers startup; an ordinary save is due after its interval
    g_pc_persisted = !r && n && g_pc_lib;
    if (g_pc_persisted) {   // (a size query copies nothing: Mesa adds up its objects' sizes)
        uint64_t t0 = now_ns(); size_t q = 0;
        if (vk.vkGetPipelineCacheData(V.dev, g_pc, &q, NULL) == VK_SUCCESS) g_pc_size = q;
        VLOGQ(pso, "pipeline cache: the driver reports %zu bytes for what it read (%.0f ms); it is written again only once it has grown", g_pc_size, (now_ns() - t0) / 1e6);
    }
    unf_load();
    pw_load();
    g_sv_up = vka_save_start(&g_save_queue, saver_main);
    pw_start(VKA_ENV("DM_VK_PREWARM", V.qcom_old ? 0 : 4), VKA_ENV("DM_VK_PREPARE", 1) ? VKA_ENV("DM_VK_PREPARE_SLOTS", VKPG_CAP_MAX) : 0);
}
void pc_open(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, pc_open_once); }   // (the prewarm threads it starts call it too: they wait for it)
// The cache and the prewarm list to their files. vkGetPipelineCacheData runs without g_mu (the cache is internally synchronized): holding it there kept the replay thread's
// pipeline lookups waiting for a 17 MB copy once a minute
int save_now(void) {
    uint64_t t = now_ns();
    int keys = pw_save();
    // Recipes are CPU-owned. A device loss can race a save queued by the previous frame.
    if (vka_hung()) {
        if (keys > 0) VLOG("prewarm list: %d pipeline recipes saved after device loss", keys);
        return 0;
    }
    uint64_t made = atomic_load_explicit(&g_made, memory_order_relaxed);
    size_t n = 0, written = 0;
    vka_cache_snapshot snapshot = {.fd = -1};
    int unchanged = 0;
    int published = 0;
    int same = 0;
    if (g_pc && g_pc_path[0] && made != g_saved_at) {
        // Pipelines the driver made from its cache count as made too, so a warm start that compiled nothing was due a save, and the save copied and wrote the whole
        // cache again (Kirby Air Riders: 1.3 GB twelve seconds after it was read, at the start's lowest free memory). The driver's cache only gains objects, so one
        // that reports the size it had when the file was read or last written holds what the file holds: no snapshot (vka_cache_same_size)
        size_t q0 = 0;
        same = g_pc_persisted && g_pc_size && vk.vkGetPipelineCacheData(V.dev, g_pc, &q0, NULL) == VK_SUCCESS && vka_cache_same_size(1, g_pc_size, q0);   // (asked only when it can match)
        g_pc_persisted = 0;
        // The cache grows between the size query and the copy while prewarm and optimizer threads add pipelines: the copy then answers VK_INCOMPLETE with a partial
        // blob. Retry with a quarter more room after an incomplete copy.
        VkResult gr = same ? VK_SUCCESS : VK_INCOMPLETE;
        if (!same) pc_map_prefetch();
        for (int tr = 0; tr < 3 && gr == VK_INCOMPLETE && !vka_hung(); tr++) {
            size_t q = 0;
            gr = vk.vkGetPipelineCacheData(V.dev, g_pc, &q, NULL);
            if (gr != VK_SUCCESS || vka_hung()) break;
            if (!q) { gr = VK_ERROR_UNKNOWN; break; }
            vka_cache_snapshot_close(&snapshot);
            size_t capacity = tr && q <= SIZE_MAX - q / 4 ? q + q / 4 : q;
            if (!vka_cache_snapshot_open(&snapshot, g_pc_path, capacity)) break;
            if (vka_hung()) break;
            n = capacity;
            gr = vk.vkGetPipelineCacheData(V.dev, g_pc, &n, snapshot.data);
            if (gr == VK_SUCCESS && (n > capacity || !vka_cache_header_matches(snapshot.data, n, VK_PIPELINE_CACHE_HEADER_VERSION_ONE,
                                            V.props.vendorID, V.props.deviceID, V.props.pipelineCacheUUID))) gr = VK_ERROR_UNKNOWN;
        }
        if (gr == VK_ERROR_DEVICE_LOST) vka_device_lost("pipeline cache read");
        if (same) published = 2;   // (the file is the cache already; its stamp below is still brought up to date)
        else if (gr == VK_SUCCESS && snapshot.data && !vka_hung()) {
            published = snapshot.fd >= 0 ? vka_cache_snapshot_publish(&snapshot, g_pc_path, n, vka_hung)
                                         : vka_cache_publish(g_pc_path, snapshot.data, n, 1, vka_hung);
        }
        vka_cache_snapshot_close(&snapshot);
        if (!same) pc_map_release();   // (the copy read the entries still in the mapped file)
        if (!published && vka_hung()) return 0;
        if (snapshot.failure) {
            static _Atomic int k;
            if (atomic_fetch_add(&k, 1) < 4) VRED("pipeline cache snapshot of %zu bytes failed at %s (errno %d, %s), retaining the prior cache",
                                                   snapshot.capacity, snapshot.failure, snapshot.error, strerror(snapshot.error));
        } else if (gr != VK_SUCCESS) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("pipeline cache not saved: vkGetPipelineCacheData %d; the next save tries again", (int)gr); }
        else {
            if (published) {
                unchanged = published == 2;
                written = unchanged ? 0 : n;
                if (!same) g_pc_size = n;
                // Its stamp after it: the shaders it was read with that this library keeps, and those this run made. Written whole or not at all (a stamp that
                // cannot be written is removed, and the next run starts empty)
                char sp[1100]; snprintf(sp, sizeof sp, "%s.lib", g_pc_path);
                size_t nr = 0, tl = 0; vka_pck_ent *run = g_pc_lib ? vka_shader_made(&nr) : NULL;
                char *txt = g_pc_lib ? vka_pck_format(g_pc_lib, g_pck.dead, g_pck.ent, g_pck.n, run, nr, &tl) : NULL; free(run);
                g_pc_persisted = txt && vka_cache_replace(sp, txt, tl);
                if (!g_pc_persisted) unlink(sp);
                if (g_pc_persisted || !g_pc_lib) g_saved_at = made;
                free(txt);
            }
            else { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 2) VRED("pipeline cache not written to %s", g_pc_path); }
        }
    }
    uint64_t dt = now_ns() - t; atomic_fetch_add(&g_save_ns_total, dt);
    if (published || keys > 0) VLOGQ(pso, "pipeline cache: %zu bytes written to %s (%llu pipelines made this run), prewarm list %d keys, %.0f ms (cache unchanged %d%s)", written, g_pc_path[0] ? g_pc_path : "(none)",
                            (unsigned long long)made, keys, dt / 1e6, unchanged, same ? ": the driver's cache has not grown, not copied" : "");
    return g_pc_persisted && keys >= 0;
}
static void *saver_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-pcache"); vka_fp_host("vk-pcache");
    guesses_drop();
    for (;;) {
        enum vka_save_work work = vka_save_next(&g_save_queue);
        if (work == VKA_SAVE_CRASH) spec_crashed();
        pthread_mutex_lock(&g_save_mu);
        if (work >= VKA_SAVE_ALL) save_now();
        else {
            int keys = pw_save();
            if (keys > 0) VLOGQ(pso, "prewarm list: %d pipeline recipes saved independently of the driver cache", keys);
        }
        pthread_mutex_unlock(&g_save_mu);
        if (work == VKA_SAVE_CRASH) atomic_store(&g_save_queue.crash_saved, 1);
    }
    return NULL;
}
// From the replay thread at each submission, and after a pipeline that took over 1 s on the frame path (a cold first 3D frame is one submission of a minute or more of
// pipelines, and a run stopped in it saved none of them, so every run started cold again: Ocarina of Time, 2026-11-08): a save is due DM_VK_PCACHE_SAVE_S seconds (default
// 20) after the last one when pipelines were made since; it runs on the saver thread. force 1 (the end of the run, the shader library check): now, on the caller's thread.
// force 2 (a pipeline that took over 1 s): due DM_VK_PCACHE_SAVE_SLOW_S (default 3) after the last save, on the saver thread. With the 20 s rule a slow one made in the last
// 20 s of a run was lost when the process was stopped or killed, and the next run made it again on the frame path: Ocarina of Time's compute pipeline 3d0d6d61bb9076e7,
// 3.1 s in run p-sys1 five seconds after its last save, 2.3 s again in the warm run after it (2026-11-08). A cache over 32 MiB outside the boot hold follows vka_save_wait_s
// instead: not saved on a schedule in play (DM_VK_PCACHE_SAVE_BIG_S 0), only at suspend, at Stop and in the hold; the boot hold makes from the recipes what a lost save would have kept
void vka_pso_save(int force) {
    if (!g_pc) return;
    if (force == 1) vka_compute_report_log();
    uint64_t t = now_ns();
    if (force != 1) {
        uint64_t made = atomic_load_explicit(&g_made, memory_order_relaxed), saved = g_saved_at;
        if (made <= saved) return;
        static _Atomic uint64_t g_quiet_made, g_quiet_ns;   // the pipeline count the last check saw and when it last changed (vka_save_wait_s quiet_s)
        int big = g_pc_size > (32u << 20) && !atomic_load_explicit(&g_prep, memory_order_relaxed);
        if (big && atomic_exchange(&g_quiet_made, made) != made) atomic_store(&g_quiet_ns, t);   // (a new pipeline since the last look: the quiet starts again)
        int s = vka_save_wait_s(force, big, (t - atomic_load(&g_quiet_ns)) / 1e9, VKA_ENV("DM_VK_PCACHE_SAVE_S", 20), VKA_ENV("DM_VK_PCACHE_SAVE_SLOW_S", 3),
                                VKA_ENV("DM_VK_PCACHE_SAVE_BIG_S", 0), VKA_ENV("DM_VK_PCACHE_SAVE_CALM_S", 10));
        if (s < 0) return;
        uint64_t last = atomic_load(&g_save_ns);
        if (t <= last || t - last < (uint64_t)s * 1000000000ull || !atomic_compare_exchange_strong(&g_save_ns, &last, t)) return;
        if (g_sv_up) { vka_save_request(&g_save_queue, VKA_SAVE_ALL); return; }
    } else atomic_store(&g_save_ns, t);
    pthread_mutex_lock(&g_save_mu); save_now(); pthread_mutex_unlock(&g_save_mu);
}
// Import must distinguish compiled pipelines from a cache that was actually persisted.
// Include the shader library and the driver's pipeline-cache UUID in import checkpoints.
uint64_t vka_compute_cache_id(int *accepted) {
    pc_open();
    pthread_mutex_lock(&g_save_mu);
    *accepted = g_pc_persisted;
    pthread_mutex_unlock(&g_save_mu);
    // Version 2 includes the bindless pool in offline pipeline layouts. The older
    // cursor may say every shader was made with only set 0. Keep the driver blob:
    // it can still contain valid entries built by earlier game runs.
    uint32_t plan[] = {2, vka_bindless_layout() != VK_NULL_HANDLE, vka_pfb_layout() != VK_NULL_HANDLE,
                       vka_tex_pfb_flags(), vka_shader_sg_pin(DMSH_VK_STAGE_CS)};
    uint64_t id = fnv(plan, sizeof plan, fnv(V.props.pipelineCacheUUID, VK_UUID_SIZE, g_pc_lib));
    if (vka_tbuf_direct_on()) id = fnv(VKA_LIST_CODE, sizeof VKA_LIST_CODE, id);   // (on without its switch too: those made before are found missing)
    const uint64_t driver = vkpt_tu_debug(getenv("TU_DEBUG"));
    if (driver) id = fnv(&driver, sizeof driver, id);
    char set[2048]; size_t n = vka_build_switches(set, sizeof set, 1);
    return n ? fnv(set, n, id) : id;   // (none set: the id of records made before this was part of it)
}
int vka_pso_checkpoint(void) {
    if (!g_pc) return 0;
    pthread_mutex_lock(&g_save_mu);
    int saved = save_now();
    pthread_mutex_unlock(&g_save_mu);
    return saved;
}
void mtl_pso_line(char *out, size_t n) {
    if (!n) return;
    int k = snprintf(out, n, "%llu graphics + %llu compute pipelines (%llu failed, %llu compute (program, layout) pairs not made for shared memory, %llu on the frame path), %llu set layouts, %.0f ms creating", (unsigned long long)g_ngfx, (unsigned long long)g_ncs,
                     (unsigned long long)g_nfail, (unsigned long long)g_ncs_over, (unsigned long long)g_frame_made, (unsigned long long)g_nlayouts, g_create_ms);
    if (k > 0 && (size_t)k < n) k += parts_line(out + k, n - (size_t)k);
    if (k > 0 && (size_t)k < n) k += ca_line(out + k, n - (size_t)k);
    if (V.gpl && k > 0 && (size_t)k + 3 < n) { memcpy(out + k, "; ", 3); vka_gpl_line(out + k + 2, n - (size_t)k - 2); }
    size_t o = strlen(out); char a[1200]; vka_pso_async_line(a, sizeof a);
    if (a[0] && o + 2 < n) snprintf(out + o, n - o, "; %s", a);
}

// The long-frame log's counters (hle_nvn.c): pipelines made on the frame path and the time it took, cumulative (it takes each frame's difference). Background and prewarm
// pipelines are not the frame's. Shader modules are made with the shader (vka_shader_make), not counted here
void mtl_create_stats(uint64_t *lib, uint64_t *pso) { pthread_mutex_lock(&g_mu); if (lib) *lib = 0; if (pso) *pso = g_frame_made; pthread_mutex_unlock(&g_mu); }
void mtl_create_ns(uint64_t *lib_ns, uint64_t *pso_ns) { pthread_mutex_lock(&g_mu); if (lib_ns) *lib_ns = 0; if (pso_ns) *pso_ns = g_create_ns; pthread_mutex_unlock(&g_mu); }
// "draws with a hybrid pipeline" of the [longframe] line: on Android, draws recorded with a fast-linked GPL pipeline (before its optimized one took its place); made = pipelines
// linked. (This stub returned 0 on Android until 2026-11-03, whatever GPL did)
uint64_t g_nlinked_pub;
void mtl_hybrid_stats(uint64_t *draws, uint64_t *made, uint64_t *none) { if (draws) *draws = atomic_load(&g_hy_draws); if (made) *made = __atomic_load_n(&g_nlinked_pub, __ATOMIC_RELAXED); if (none) *none = 0; }
// Pipeline-side attribution for the [longframe] line (vka_perf.c): the saver's time, the frame path's waits for a prewarm thread making the same pipeline
void vka_pso_waits(uint64_t *save_ns, uint64_t *pw_wait_ns) { if (save_ns) *save_ns = atomic_load(&g_save_ns_total); if (pw_wait_ns) *pw_wait_ns = atomic_load(&g_pw_wait_ns); }
#endif
