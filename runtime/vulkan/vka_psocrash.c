// Pipelines, one part: builds that crash or hang the driver are remembered and left out next time
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
void crash_set_wait_dump(void (*fn)(void));
void crash_set_note(void (*fn)(void));
int plat_maps_count(int *max);
// The driver crashed while it compiled (vka_pwbusy.h vkpc_*): the compile the crash speaks against (vkpc_blame), one line more in <cache file>.crashed. The signal handler can interrupt a queue operation, so it must take no locks
static char g_crash_path[1100];
static vkpc_log g_crashed;
static uint64_t g_crash_driver;   // set once (crash_load), before the first compile
static _Atomic uint64_t g_crash_key;   // the shader whose compile crashed, as the busy list names it (build_end's key)
static int build_blamed(char line[VKPC_LINE], uint64_t *key) {
    struct { uint64_t pre, fs, key; } builds[NBUILD];
    pid_t me = gettid(); int own = -1, oldest = -1, mx = 0; uint64_t since = UINT64_MAX, now = now_ns();
    for (int i = 0; i < NBUILD; i++) {
        const struct build_state *b = &g_build[i];
        pid_t tid = atomic_load(&b->tid);
        if (tid <= 0) continue;
        // Another worker may finish and reuse its slot even before the map count ends.
        // Take both identities together while the same build still owns it.
        uint64_t t0 = atomic_load(&b->t0), vs = atomic_load(&b->vs);
        builds[i].pre = atomic_load(&b->id[0]);
        builds[i].fs = atomic_load(&b->id[1]);
        builds[i].key = vs ? vs : atomic_load(&b->fs);
        if (!(builds[i].pre | builds[i].fs) || atomic_load(&b->tid) != tid || atomic_load(&b->t0) != t0) continue;
        if (tid == me && own < 0) own = i;
        if (t0 < since) { since = t0; oldest = i; }
    }
    if (oldest < 0) return 0;
    int maps = plat_maps_count(&mx);
    int i = vkpc_blame(own, oldest, now > since ? now - since : 0, maps, mx);
    if (i < 0) return 0;
    vkpc_line(line, builds[i].pre, builds[i].fs);
    *key = builds[i].key;
    return 1;
}
static void build_crashed(void) {
    char ln[VKPC_LINE]; uint64_t key;
    if (!g_crash_path[0] || !build_blamed(ln, &key)) return;
    int fd = open(g_crash_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd >= 0) { if (write(fd, ln, sizeof ln) < 0) {} fsync(fd); close(fd); }
    // What the run made since the last save goes to the file first, or every start makes it again on its way to the next such shader: Ocarina on PanVK crashed about 20 s into
    // the hold, before the first save was due, start after start (Pixel 9 Pro, 2026-12-25). 5 s: crash.c ends the process 15 s after the fault, and the report comes after this
    atomic_store(&g_crash_key, key);
    if (g_sv_up) vka_save_crash(&g_save_queue, 5000);
}
// exit() from inside a compile: Turnip ends the process with status 1 over a compute shader whose workgroup waits at a barrier with more waves than the chip can hold at once (ir3.c).
// Taken for a normal end, the busy file was dropped too, and the preparation came back to the same shader 25 times. 1: this thread was compiling, and the shader is noted as after a crash
int build_exited(void) {
    pid_t me = gettid();
    for (int i = 0; i < NBUILD; i++) if (atomic_load(&g_build[i].tid) == me) {
        VRED("the driver ended the process while it compiled shaders %016llx / %016llx", (unsigned long long)atomic_load(&g_build[i].vs), (unsigned long long)atomic_load(&g_build[i].fs));
        build_crashed(); return 1;
    }
    return 0;
}
// The import's process has no crash.c handler: one of its own, which hands the fault on to the one before it (the tombstone)
static struct sigaction g_import_prev[NSIG];
static void import_fault(int sig, siginfo_t *si, void *uc) { (void)si; (void)uc; int e = errno; build_crashed(); errno = e; sigaction(sig, &g_import_prev[sig], NULL); if (sig == SIGABRT) raise(sig); }   // (returns: the instruction faults again; an abort is sent again)
static void build_reg(void) {
    crash_set_wait_dump(vka_pso_wait_dump);
    if (!vka_importing) { crash_set_note(build_crashed); return; }
    static const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGABRT};
    struct sigaction sa = {.sa_sigaction = import_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK}; sigemptyset(&sa.sa_mask);
    for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, &g_import_prev[sigs[i]]);
}
static void crash_load(void) {   // with unf_load, at the pipeline cache's opening
    uint64_t h = vkpc_mix(V.props.driverVersion, V.props.deviceID), u[2]; memcpy(u, V.props.pipelineCacheUUID, sizeof u); g_crash_driver = vkpc_mix(vkpc_mix(h, u[0]), u[1]);
    snprintf(g_crash_path, sizeof g_crash_path, "%s.crashed", g_pc_path);
    FILE *f = fopen(g_crash_path, "r"); if (!f) return;
    static char b[VKPC_MAX * VKPC_LINE]; size_t n = fread(b, 1, sizeof b, f); fclose(f);
    vkpc_parse(&g_crashed, b, n);
    VLOG("the driver crashed %d times while compiling a shader (%s): a shader with %d crashes on this driver is left out, with its draws", g_crashed.n, g_crash_path, VKPC_LIMIT);
}
uint64_t crash_id(uint64_t h, const vka_shader *s) { return s ? vkpc_mix(vkpc_mix(h ? h : g_crash_driver, s->key), s->chash) : h; }
int crash_skip(uint64_t pre, uint64_t fs, uint64_t vs_key, uint64_t fs_key) {   // 1: not given to the driver
    if (!g_crashed.n || !vkpc_unsafe(&g_crashed, pre, fs)) return 0;
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VRED("shaders %016llx / %016llx: the driver crashed on them in %d earlier compiles, so they are not compiled and their draws or dispatches are left out "
        "(another driver or a new translation is tried; %s)", (unsigned long long)vs_key, (unsigned long long)fs_key, VKPC_LIMIT, g_crash_path);
    return 1;
}
int vka_pso_crash_skip(const vka_shader *cs) { pc_open(); return crash_skip(crash_id(0, cs), 0, cs->key, 0); }
int pipe_code_want(uint64_t key) {
    static _Atomic uint32_t done; const char *e = getenv("DM_VK_PIPE_CODE");
    for (int i = 0; e && key && i < 32; i++) {
        char *end; uint64_t k = strtoull(e, &end, 16); if (end == e) break;
        if (k == key) return !(atomic_fetch_or(&done, 1u << i) >> i & 1);
        e = end + (*end == ',');
    }
    return 0;
}
void pipe_code_write(VkPipeline p, uint64_t key) {
#define PC_FN(f) PFN_##f f = (PFN_##f)vk.vkGetDeviceProcAddr(V.dev, #f)
    PC_FN(vkGetPipelineExecutablePropertiesKHR); PC_FN(vkGetPipelineExecutableStatisticsKHR); PC_FN(vkGetPipelineExecutableInternalRepresentationsKHR);
#undef PC_FN
    const char *dir = getenv("DM_TEMP"); char path[600]; snprintf(path, sizeof path, "%s/pipe-%016llx.txt", dir ? dir : ".", (unsigned long long)key);
    FILE *f = vkGetPipelineExecutablePropertiesKHR && vkGetPipelineExecutableStatisticsKHR && vkGetPipelineExecutableInternalRepresentationsKHR ? fopen(path, "w") : NULL;
    if (!f) { VRED("DM_VK_PIPE_CODE: %s not written (the driver does not report it, or the file cannot be made)", path); return; }
    VkPipelineInfoKHR pi = {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = p}; VkPipelineExecutablePropertiesKHR ex[8]; uint32_t n = 8;
    for (int i = 0; i < 8; i++) ex[i] = (VkPipelineExecutablePropertiesKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR};
    if (vkGetPipelineExecutablePropertiesKHR(V.dev, &pi, &n, ex) < 0) n = 0;
    for (uint32_t i = 0; i < n; i++) {
        VkPipelineExecutableInfoKHR ei = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, .pipeline = p, .executableIndex = i};
        VkPipelineExecutableStatisticKHR st[64]; uint32_t m = 64; for (int j = 0; j < 64; j++) st[j] = (VkPipelineExecutableStatisticKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
        if (vkGetPipelineExecutableStatisticsKHR(V.dev, &ei, &m, st) < 0) m = 0;
        fprintf(f, "== %s, subgroup size %u\n", ex[i].name, ex[i].subgroupSize);
        for (uint32_t j = 0; j < m; j++) {
            if (st[j].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR) fprintf(f, "%s: %g\n", st[j].name, st[j].value.f64);
            else fprintf(f, "%s: %lld\n", st[j].name, st[j].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR ? (long long)st[j].value.b32 : (long long)st[j].value.i64);
        }
        VkPipelineExecutableInternalRepresentationKHR ir[8]; m = 8; for (int j = 0; j < 8; j++) ir[j] = (VkPipelineExecutableInternalRepresentationKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR};
        if (vkGetPipelineExecutableInternalRepresentationsKHR(V.dev, &ei, &m, ir) < 0) m = 0;   // first the sizes, then the texts
        for (uint32_t j = 0; j < m; j++) ir[j].pData = calloc(1, ir[j].dataSize + 1);
        if (m && vkGetPipelineExecutableInternalRepresentationsKHR(V.dev, &ei, &m, ir) >= 0) for (uint32_t j = 0; j < m; j++) if (ir[j].pData && ir[j].isText) fprintf(f, "-- %s\n%s\n", ir[j].name, (char *)ir[j].pData);
        for (uint32_t j = 0; j < m; j++) free(ir[j].pData);
    }
    fclose(f); VLOGQ(pso, "DM_VK_PIPE_CODE: %u programs written to %s", n, path);
}
static _Thread_local uint64_t g_build_cpu;   // the thread's processor time when its build began: against the time by the clock it tells a slow core from a wait
static uint64_t thread_cpu_ns(void) { struct timespec t; return clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) ? 0 : (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
int build_begin(const char *what, uint64_t vs, uint64_t fs, const uint64_t *id) {   // id: crash_ids' two, NULL = none
    static pthread_once_t o = PTHREAD_ONCE_INIT; pthread_once(&o, build_reg);
    void vka_driverheap_libs(void); vka_driverheap_libs();   // (Qualcomm's compiler is a library of its own, which may be loaded with the first build)
    g_build_cpu = thread_cpu_ns();
    for (int i = 0; i < NBUILD; i++) { pid_t z = 0; if (atomic_compare_exchange_strong(&g_build[i].tid, &z, -1)) {
        atomic_store(&g_build[i].what, what); atomic_store(&g_build[i].vs, vs); atomic_store(&g_build[i].fs, fs); for (int q = 0; q < 2; q++) atomic_store(&g_build[i].id[q], id ? id[q] : 0); atomic_store(&g_build[i].t0, now_ns()); atomic_store(&g_build[i].tid, gettid()); return i; } }
    return -1;
}
// Shaders (pre-rasterization or compute keys) whose build took DM_VK_PREWARM_HEAVY_MS or more on this driver, kept beside its pipeline cache (<cache file>.long, a hex key
// a line, appended as they are found). Turnip compiles some of them again every run, cache hit or not (Ocarina of Time: vertex b1f06157308e3b22 8.6-18 s in each of four
// runs), and prewarm threads that start them in the same second all pass the age check of pw_heavy_hold: three at once took 58,619 maps of 65,530. A known one is held
// from its start. 10 s, not the 1 s it was until 2026-12-22: with Turnip's faster register merging five compiles of 1-7 s side by side leave the process at 3,400 maps, and
// only one of 30 s (Pragmata, compute 08e21cb896de8145) took some 24,000 for itself; at 1 s the list grew to 559 shaders in Ocarina of Time, and its first start after an
// update made two pipelines a second (45 minutes) where the slots allow 94 s for all of it. The list of that time (.heavy) is removed
enum { NHEAVY = 1024 };
static uint64_t g_heavy[NHEAVY];
static _Atomic int g_heavy_n;
static char g_heavy_path[1100];
static pthread_mutex_t g_heavy_mu = PTHREAD_MUTEX_INITIALIZER;
int heavy_has(uint64_t k) { int n = atomic_load(&g_heavy_n); for (int i = 0; i < n; i++) if (g_heavy[i] == k) return 1; return 0; }
static void heavy_add(uint64_t k, int save) {
    pthread_mutex_lock(&g_heavy_mu);
    int n = atomic_load(&g_heavy_n);
    if (k && n < NHEAVY && !heavy_has(k)) {
        g_heavy[n] = k; atomic_store(&g_heavy_n, n + 1);
        if (!g_heavy_path[0] && g_pc_path[0]) snprintf(g_heavy_path, sizeof g_heavy_path, "%s.long", g_pc_path);
        if (save && g_heavy_path[0]) {
            FILE *f = fopen(g_heavy_path, "a");
            if (!f) vka_cache_io(-1);
            else { vka_cache_io(fprintf(f, "%016llx\n", (unsigned long long)k)); vka_cache_io(fclose(f)); }
        }
    }
    pthread_mutex_unlock(&g_heavy_mu);
}
void heavy_load(void) {
    if (!g_pc_path[0]) return;
    pthread_mutex_lock(&g_heavy_mu); snprintf(g_heavy_path, sizeof g_heavy_path, "%s.long", g_pc_path); pthread_mutex_unlock(&g_heavy_mu);
    char old[1100]; if (snprintf(old, sizeof old, "%s.heavy", g_pc_path) < (int)sizeof old) unlink(old);
    FILE *f = fopen(g_heavy_path, "r"); if (!f) return;
    char ln[64]; while (fgets(ln, sizeof ln, f)) { uint64_t k = strtoull(ln, NULL, 16); if (k) heavy_add(k, 0); }
    fclose(f);
    VLOGQ(pso, "long compiles: %d shaders of earlier runs on this driver (%s): prewarm makes them one at a time (DM_VK_PREWARM_HEAVY_MS)", atomic_load(&g_heavy_n), g_heavy_path);
}
int g_spec_exiting;   // under g_unf_mu
static int g_import_busy;   // number of keys in the busy file before it was carried to the unfinished list
static unsigned g_busy_owners[VKPB_MAX];
vkpb_set g_busy, g_unf;
char g_busy_path[1100], g_unf_path[1100];
pthread_mutex_t g_unf_mu = PTHREAD_MUTEX_INITIALIZER;
_Atomic int g_unf_n;
void unf_write(const char *path, const vkpb_set *s) {   // caller holds g_unf_mu; a temporary file renamed over it, so a crash mid-write leaves the old one
    if (!path[0]) return;
    char b[VKPB_MAX * 17 + 1]; size_t n = vkpb_format(s, b, sizeof b);
    vka_cache_replace(path, b, n);
}
static int unf_read(const char *path, vkpb_set *s) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    char b[VKPB_MAX * 17 + 64]; size_t n = fread(b, 1, sizeof b, f); fclose(f);
    if (vkpb_zeroed(b, n)) { VRED("%s holds only zeros (the device lost power while it was written): dropped", path); unlink(path); return 0; }
    return vkpb_parse(s, b, n);
}
// Set once before the workers start. Leave both markers untouched if the
// interrupted set could not be read or safely transferred to .unfinished.
int g_unf_blocked;   // (only DM_VK_HC_RETRY sets it)
#if DM_VK_HC_RETRY
// Optional exception for the library compute hold only. All interrupted keys
// stay in .unfinished, including during the retry. Losing this process loses
// every remaining exception, never the holds. Other callers still use unf_has.
vkpb_set g_hc_retry;
_Atomic int g_hc_sampling, g_hc_peak;
uint64_t g_hc_retry_active;   // under g_unf_mu, as is g_hc_retry
static int unf_exact(const char *path, const vkpb_set *s) {
    FILE *f = fopen(path, "r");
    if (!f) return errno == ENOENT && !s->n;
    char text[VKPB_MAX * 17 + 1], file[sizeof text];
    size_t n = vkpb_format(s, text, sizeof text);
    int match = fread(file, 1, sizeof file, f) == n && !ferror(f) && !memcmp(text, file, n);
    return !fclose(f) && match;
}
#endif
void unf_load(void) {   // once, at the pipeline cache's opening (pc_open_once), before the prewarm threads start
    if (!g_pc_path[0]) return;
    crash_load();
    pthread_mutex_lock(&g_unf_mu);
    snprintf(g_busy_path, sizeof g_busy_path, "%s.busy", g_pc_path); snprintf(g_unf_path, sizeof g_unf_path, "%s.unfinished", g_pc_path);
    atexit(vka_pso_clean_exit);
    unf_read(g_unf_path, &g_unf);
    vkpb_set busy; memset(&busy, 0, sizeof busy); unf_read(g_busy_path, &busy);
    if (vka_importing) g_import_busy = busy.n;
#if DM_VK_HC_RETRY
    g_unf_blocked = !unf_exact(g_busy_path, &busy) || !unf_exact(g_unf_path, &g_unf);
#endif
    int added = vkpb_carry(&g_unf, &busy);
    for (int i = 0; i < busy.n; i++)
        VRED("pipeline compile of shader %016llx was still running when the process ended (an earlier run on this driver): prewarm and the optimizer leave it out from now "
             "on (%s); a draw that needs it still has it made", (unsigned long long)busy.k[i], g_unf_path);
#if DM_VK_HC_RETRY
    for (int i = 0; i < busy.n; i++) if (!vkpb_has(&g_unf, busy.k[i])) g_unf_blocked = 1;
    if (added && !g_unf_blocked) {
        unf_write(g_unf_path, &g_unf);
        g_unf_blocked = !unf_exact(g_unf_path, &g_unf);
    }
    if (busy.n && !g_unf_blocked && unlink(g_busy_path)) g_unf_blocked = 1;
    if (g_unf_blocked) VRED("cannot carry interrupted pipeline markers, preserving files and deferring speculative builds");
    // No prior hold in this group. Require every key persisted by the
    // atomic rename before granting an in-memory, one-shot exception.
    if (!g_unf_blocked && busy.n > 1 && busy.n <= VKPG_CAP_MAX && added == busy.n) {
        g_hc_retry = busy;
        VLOGQ(pso, "compute hold: %d interrupted keys eligible once under the exclusive gate", busy.n);
    }
#else
    if (added) unf_write(g_unf_path, &g_unf);
    if (busy.n) unlink(g_busy_path);
#endif
    atomic_store(&g_unf_n, g_unf.n);
    if (g_unf.n && !added) VLOGQ(pso, "speculative compiles left out: %d shaders whose compile did not finish in an earlier run on this driver (%s)", g_unf.n, g_unf_path);
    pthread_mutex_unlock(&g_unf_mu);
}
void spec_begin(uint64_t k) {   // a speculative build of shader k starts
    if (g_unf_blocked || !k || !g_busy_path[0]) return;
    pthread_mutex_lock(&g_unf_mu); if (!g_spec_exiting && vkpg_busy_begin(&g_busy, g_busy_owners, k)) unf_write(g_busy_path, &g_busy); pthread_mutex_unlock(&g_unf_mu);
}
// The headless import owns this cache. A group left on disk cannot tell us
// which compiler died. Retry those keys alone, using the usual .busy record
// only for a single key. A deliberate stop clears both kinds of record.
static char g_batch_path[1100];
static int g_batch_active;   // published under g_unf_mu
static vkpb_set g_retry;
static void import_history(void) {
    heavy_load();   // normally loaded by prewarm, disabled in the import process
    if (!g_pc_path[0]) return;
    snprintf(g_batch_path, sizeof g_batch_path, "%s.batch", g_pc_path);
    if (unf_read(g_batch_path, &g_retry)) {
        for (int i = 0; i < g_retry.n; i++) heavy_add(g_retry.k[i], 1);
        unlink(g_batch_path);
    }
    VLOG("GPU import markers: batch=%d busy=%d held=%d blocked=%d crashRecords=%d",
         g_retry.n, g_import_busy, atomic_load(&g_unf_n), g_unf_blocked, g_crashed.n);
}
int vka_pso_prep_heavy(uint64_t k) {   // 2: alone (long_alone's long ones, and any a pass died with), 1: long, counts as two
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, import_history);
    return vkpb_has(&g_retry, k) ? 2 : heavy_has(k) ? 1 + long_alone() : 0;
}
int vka_pso_prep_skip(uint64_t k) { return unf_has(k); }
void vka_pso_prep_begin(const uint64_t *keys, int n) {
    if (n == 1) { spec_begin(keys[0]); return; }
    if (!n || !g_batch_path[0]) return;
    vkpb_set batch = {0};
    for (int i = 0; i < n; i++) vkpb_add(&batch, keys[i]);
    pthread_mutex_lock(&g_unf_mu);
    if (!g_spec_exiting) { g_batch_active = 1; unf_write(g_batch_path, &batch); }
    pthread_mutex_unlock(&g_unf_mu);
}
void vka_pso_prep_end(const uint64_t *keys, int n) {
    if (n == 1) spec_end(keys[0]);
    else if (n && g_batch_path[0]) unlink(g_batch_path);
}
__attribute__((visibility("default"))) void nxhost_vk_stop_import(void) {
    vka_pso_clean_exit();
    pthread_mutex_lock(&g_unf_mu);
    if (g_batch_active) unlink(g_batch_path);
    pthread_mutex_unlock(&g_unf_mu);
}
void spec_end(uint64_t k) {
    if (g_unf_blocked || !k || !g_busy_path[0]) return;
    pthread_mutex_lock(&g_unf_mu);
    if (vkpg_busy_end(&g_busy, g_busy_owners, k)) { if (g_busy.n) unf_write(g_busy_path, &g_busy); else unlink(g_busy_path); }
    pthread_mutex_unlock(&g_unf_mu);
}
void spec_crashed(void) {   // on the saver thread, while the crashed one waits (build_crashed): its shader stays in the busy file, those compiled beside it leave it
    if (g_unf_blocked || !g_busy_path[0]) return;
    pthread_mutex_lock(&g_unf_mu);
    if (!g_spec_exiting) {
        g_spec_exiting = 1;   // (no compile that starts now is noted: the process is ending)
        vkpg_busy_only(&g_busy, g_busy_owners, atomic_load(&g_crash_key));
        if (g_busy.n) unf_write(g_busy_path, &g_busy); else unlink(g_busy_path);
    }
    pthread_mutex_unlock(&g_unf_mu);
}
static void unf_done(uint64_t k) {   // a build of shader k returned (build_end): off the unfinished list
    if (g_unf_blocked || !k || !atomic_load(&g_unf_n)) return;
    pthread_mutex_lock(&g_unf_mu);
#if DM_VK_HC_RETRY
    if (g_hc_retry_active == k) { pthread_mutex_unlock(&g_unf_mu); return; }
    vkpb_del(&g_hc_retry, k);
#endif
    if (vkpb_del(&g_unf, k)) {
        atomic_store(&g_unf_n, g_unf.n); unf_write(g_unf_path, &g_unf);
        VLOGQ(pso, "pipeline compile of shader %016llx finished this time: no longer left out of prewarm (%s)", (unsigned long long)k, g_unf_path);
    }
    pthread_mutex_unlock(&g_unf_mu);
}
void build_end(int i) {
    if (i < 0) return;
    uint64_t vs = atomic_load(&g_build[i].vs), fs = atomic_load(&g_build[i].fs), age = now_ns() - atomic_load(&g_build[i].t0);
    const char *what = atomic_load(&g_build[i].what);
    atomic_store(&g_build[i].tid, 0);
    int ms = VKA_ENV("DM_VK_PREWARM_HEAVY_MS", 10000);
    uint64_t k = vs ? vs : fs;
    unf_done(k);
    if (age >= 1000000000ull && what) {   // (NULL: a try, or its caller's line names it)   // in default play too, rare: a freeze names the compile it waited for and its thread (Dark Link, 2026-11-28: a 4.5 s frame, no line with the groups off)
        char tn[16] = "?"; pthread_getname_np(pthread_self(), tn, sizeof tn);
        VLOG("compile of %.1f s (%.1f of processor time) on %s: %s, shaders %016llx / %016llx", age / 1e9, (thread_cpu_ns() - g_build_cpu) / 1e9, tn, what ? what : "?", (unsigned long long)vs, (unsigned long long)fs);
    }
    if (k && ms > 0 && age >= (uint64_t)ms * 1000000ull && !heavy_has(k)) {
        heavy_add(k, 1);
        VLOGQ(pso, "long compile: %s of shader %016llx took %.1f s: remembered (%s), compiles hold for such shaders", what, (unsigned long long)k, age / 1e9, g_heavy_path[0] ? g_heavy_path : "this run only");
    }
}
// The same list in the log, with each thread's name (the memory maps thread's histogram, vka_mem.c maps_hist_log, DM_VK_MAPS_HIST): which compiles run while the maps
// outside the guest block climb
void vka_pso_builds_log(void) {
    uint64_t t = now_ns(); int n = 0;
    for (int i = 0; i < NBUILD; i++) {
        pid_t id = atomic_load(&g_build[i].tid); if (id <= 0) continue;
        char path[64], comm[32] = "?"; snprintf(path, sizeof path, "/proc/self/task/%d/comm", (int)id);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { ssize_t k = read(fd, comm, sizeof comm - 1); close(fd); if (k > 0) { comm[k] = 0; if (comm[k - 1] == '\n') comm[k - 1] = 0; } }
        VLOGQ(mem, "  being made now: %s by thread %d '%s' for %.1f s (shaders %016llx %016llx)", atomic_load(&g_build[i].what) ? atomic_load(&g_build[i].what) : "a pipeline", (int)id, comm,
             (t - atomic_load(&g_build[i].t0)) / 1e9, (unsigned long long)atomic_load(&g_build[i].vs), (unsigned long long)atomic_load(&g_build[i].fs));
        n++;
    }
    if (!n) VLOGQ(mem, "  being made now: no pipeline");
}
#endif
