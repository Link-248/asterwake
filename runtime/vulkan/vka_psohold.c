// Pipelines, one part: the game waits at its start until its pipelines are built (DM_VK_PREPARE)
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
static _Atomic uint32_t g_pw_unf;   // prewarm keys left out for it this run
int plat_maps_count(int *max);
static _Atomic uint32_t g_pw_next, g_pw_next_mesh, g_pw_tix, g_pw_done, g_pw_made, g_pw_had, g_pw_bad;
static int g_pw_threads;
static uint64_t g_pw_t0;
static pthread_mutex_t g_pw_start_mu = PTHREAD_MUTEX_INITIALIZER;
// Only successful builds need saving. Count confirmed cache restores separately from refusals.
static _Atomic uint32_t g_pw_compiled, g_pw_restored;
static _Atomic uint64_t g_pw_memwait_ns, g_pw_heavywait_ns;
// ---------- The boot hold (DM_VK_PREPARE; upstream pull requests 575 and 576, fitted to this fork) ----------
// DM_VK_PREPARE (restart; default 1; 0 off), every game: the selected prewarm keys are made before the game goes on. The game's first
// submission (mtl_prepare, vka_exec.c) starts the prewarm threads if nothing has yet (pc_open) and, while they run, waits in vka_pso_prepare_hold until vkpg_hold
// lets it go: every prewarm thread done (failed records count as done: pw_main ends with the list either way), the player skips (nxhost_pso_prepare_skip), the
// threads stalled for memory maps that do not come back (nothing more gets made), the device lost, or DM_VK_PREPARE_MAX_S passes. That limit is 0 (none) by default,
// unlike upstream's 90 s: the owner's decision, so that the selected keys can finish before play starts. Upstream holds
// at the frame path's next pipeline call, inside the graphics gate (dm_gfx_enter), where going to the background (dm_gfx_suspend on the launcher's main thread) waited
// for the hold to end; here it holds before the submission enters the gate, so a suspend drains and returns at once.
// Meanwhile the gate admits DM_VK_PREPARE_SLOTS compiles at once (gate_cap; Turnip its own 1), the guest clock stands still (prep_clock), the prewarm threads save the
// pipeline cache themselves (pw_main), and the launcher covers the picture from DM_VK_PREPARE_SHOW_MS (1000) into the hold (nxhost_pso_prepare_status, PrepareScreen).
// With the pipeline cache warm a key costs milliseconds and the hold is over in a second or two
static pthread_mutex_t g_prep_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_prep_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_prep_t0;
static int g_prep_froze;   // (under g_prep_mu)
// The guest clock stands still while the hold runs (hle_os.c reason 3, the host's prepare step; upstream nxnative 8d888054f): the game's render thread waits in its
// submission, but its other threads go on, and one that bounds its wait for the render thread by the frame's budget (nn::os::GetSystemTick) skipped hundreds of frames
// over a long prepare and moved on to tearing down what frame 1 still drew (Vanillaware's frame loop: 13 Sentinels: Aegis Rim, a SIGSEGV on the Mac). Guest reads of
// the clock wait until the hold ends. Weak: a unit that links this file without the host has no guest clock. Called under g_prep_mu, so a hold that ends while it
// starts cannot leave the clock frozen; g_prep_froze remembers whether this hold froze it (DM_VK_PREPARE_CLOCK read once)
void guest_clock_freeze_for(int reason, int on) __attribute__((weak));
static void prep_clock(int on) {
    if (on) g_prep_froze = guest_clock_freeze_for && VKA_ENV("DM_VK_PREPARE_CLOCK", 1);
    if (g_prep_froze) guest_clock_freeze_for(3, on);
    if (!on) g_prep_froze = 0;
}
// Hold work (the library's compute pass, hold_compute): g_hold_busy threads in it now. While there are, an end of the hold (prep_end: Skip, DM_VK_PREPARE_MAX_S, a lost
// device) first sets g_hold_stop, which no new one passes, the launcher says they are being finished (nxhost_pso_prepare_status) and the last one to return ends it
// (hold_leave): nothing compiles during play. A second Skip ("Start now", g_hold_force) or DM_VK_HOLD_STOP_MS (120000) after the stop ends it at once: their gate slots are
// handed back (hw_release). g_prep_decided: the first submission has decided on the hold (prep_arm)
static _Atomic int g_hold_busy, g_hold_stop, g_hold_force;
static const char *g_hold_why;
static int g_prep_decided;
static uint64_t g_hold_stop_ns;   // (the last three under g_prep_mu)
static void prep_end(const char *why) {   // why NULL: the stop's own reason (the hold's loop, hold_leave)
    pthread_mutex_lock(&g_prep_mu);
    int late = 0;
    if (atomic_load(&g_hold_busy) && atomic_load(&g_prep)) {
        if (!atomic_exchange(&g_hold_stop, 1)) { g_hold_why = why; g_hold_stop_ns = now_ns(); pthread_cond_broadcast(&g_prep_cv); }   // (the hold's loop looks every 100 ms now)
        if (!atomic_load(&g_hold_force) && now_ns() - g_hold_stop_ns < (uint64_t)VKA_ENV("DM_VK_HOLD_STOP_MS", 120000) * 1000000ull) { pthread_mutex_unlock(&g_prep_mu); return; }
        late = atomic_load(&g_hold_busy);
    }
    if (!why) why = g_hold_why ? g_hold_why : "stopped";
    int was = atomic_exchange(&g_prep, 0);
    if (was) prep_clock(0);
    pthread_cond_broadcast(&g_prep_cv);
    pthread_mutex_unlock(&g_prep_mu);
    if (!was) return;
    int freed = late ? hw_release() : 0;   // (first: a frame's compile waits for no build of the hold from here on)
    atomic_store(&g_gate_t, 0);   // the slots read again at the next compile: gate_cap's own from now on
    VLOG("prepare: the game goes on (%s) after %.1f s: %u of %u pipeline keys checked, %u ready (read from the saved cache or compiled now), %u already made by the game, %u incompatible, %u left for the frame path, %u to be joined from stored parts at their first draw%s",
         why, (now_ns() - g_prep_t0) / 1e9, (unsigned)atomic_load(&g_pw_checked), g_pw_target, (unsigned)atomic_load(&g_pw_made), (unsigned)atomic_load(&g_pw_had),
         (unsigned)atomic_load(&g_pw_bad), (unsigned)atomic_load(&g_pw_left), (unsigned)atomic_load(&g_pw_later), atomic_load(&g_pw_done) < (uint32_t)g_pw_threads ? "; the prewarm threads go on with what is left" : "");
    if (late) VRED("prepare: %d builds of the hold still compiling (%s): the game goes on, %d gate slots handed back", late, atomic_load(&g_hold_force) ? "Start now" : "DM_VK_HOLD_STOP_MS passed", freed);
}
// Why vkpg_hold let the game go, for the log
static const char *const PREP_WHY[] = {"", "DM_VK_PREPARE=0", "every key checked", "the device was lost", "the prewarm threads wait for memory maps that do not come back",
                                       "DM_VK_PREPARE_MAX_S passed"};
static int prep_state(int on) {
    uint64_t t = now_ns();
    int stalled = vkpg_spec_stalled(atomic_load(&g_gate_spec_since), t)   // (as nxhost_prepare_progress reports it: incomplete, no build allowed at these maps)
        && !vkpg_spec_mode(atomic_load(&g_gate_maps), atomic_load(&g_gate_mx), VKA_ENV("DM_VK_SPEC_MAPS_PCT", VKPG_SPEC_PCT), V.cache_ctl);
    return vkpg_hold(on, g_pw_threads, (int)atomic_load(&g_pw_done), atomic_load(&g_prep) ? t - g_prep_t0 : 0, VKA_ENV("DM_VK_PREPARE_MAX_S", 0), stalled, vka_hung());
}
// RssAnon of /proc/self/status in MiB (-1: unreadable)
static long rss_anon_mb(void) {
    FILE *f = fopen("/proc/self/status", "re"); char l[128]; long kb = -1;
    while (f && fgets(l, sizeof l, f)) if (sscanf(l, "RssAnon: %ld", &kb) == 1) break;
    if (f) fclose(f);
    return kb < 0 ? -1 : kb / 1024;
}
// When the boot hold ends with every key checked (pw_main's last thread): what its compiles freed goes back to Android.
// The allocator keeps freed blocks' pages for reuse, and the hold's parallel compiles peak high: after a 980 s hold the process held ~0.7 GB more anonymous
// memory than a start without one (2026-11-30, Water Temple: wtm1 against wtm2). When the area then loaded (+4 GB in 30 s) Android swapped out 950 MB of the process,
// 525 MB of it the guest's, which the game faults back in as it plays; a start without the hold swapped 3 MB. M_PURGE (bionic, API 28+) returns the free pages.
static void hold_give_back(void) {
    long a0 = rss_anon_mb(); uint64_t t0 = now_ns();
    mallopt(M_PURGE, 0);
    VLOG("memory after the boot hold: anonymous %ld -> %ld MiB (the compiles' free heap given back in %.0f ms)", a0, rss_anon_mb(), (now_ns() - t0) / 1e6);
}
static void hold_plan(void);
// The hold starts once, at the first submission, and only while prewarm threads run: checked and set under g_prep_mu, which prep_end also takes, so the last thread's
// end either comes after the hold is on (and ends it) or before the check (and there is no hold)
static void prep_arm(void) {
    pc_open();   // (starts the prewarm threads if no pipeline call has yet)
    pthread_mutex_lock(&g_prep_mu);
    int st = prep_state(VKA_ENV("DM_VK_PREPARE", 1));
    if (st == VKPG_HOLD_ON) { g_prep_t0 = now_ns(); atomic_store(&g_prep, 1); prep_clock(1); }
    g_prep_decided = 1; pthread_cond_broadcast(&g_prep_cv);   // (prewarm threads past their keys wait for this: hold_decided)
    pthread_mutex_unlock(&g_prep_mu);
    if (st != VKPG_HOLD_ON) { if (g_pw_threads) VLOGQ(pso, "prepare: no boot hold (%s)", PREP_WHY[st]); return; }
    hold_plan();   // (the game is held: its whole count before the screen shows)
    atomic_store(&g_gate_t, 0);   // the slots read again at the next compile, with DM_VK_PREPARE_SLOTS
    VLOGQ(pso, "prepare: the game waits at its first submission until the prewarm threads are done (the boot hold, DM_VK_PREPARE=0 off): %u pipeline keys, %u checked so far, "
         "limit %d s (DM_VK_PREPARE_MAX_S, 0 none), guest clock %s", g_pw_target, (unsigned)atomic_load(&g_pw_checked), VKA_ENV("DM_VK_PREPARE_MAX_S", 0), g_prep_froze ? "frozen" : "running");
}
// From mtl_prepare (vka_exec.c), on the game's submitting thread at each submission, outside the graphics gate and holding no pipeline lock: one atomic load once the
// hold is over. The suspend (mtl_drain) pauses the prewarm threads until the game submits again, which this submission cannot do while it waits: so once the app is
// no longer suspended (dm_guest_suspended, seen at two checks in a row: the suspend pauses the threads before it suspends the guest), they are resumed here
int dm_guest_suspended(void) __attribute__((weak));
void vka_pso_prepare_hold(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, prep_arm);
    if (!atomic_load_explicit(&g_prep, memory_order_acquire)) return;
    int awake = 0; uint64_t purged = now_ns();
    pthread_mutex_lock(&g_prep_mu);
    while (atomic_load(&g_prep)) {
        if (now_ns() - purged >= 5000000000ull) { mallopt(M_PURGE, 0); purged = now_ns(); }   // (as hold_give_back: the compiles' freed heap, 0.5-0.7 GB, also while more compile)
#if DM_VK_HC_RETRY
        int sample = atomic_load(&g_hc_sampling);
        if (sample) {
            pthread_mutex_unlock(&g_prep_mu);
            int mx = 0, maps = plat_maps_count(&mx);
            pthread_mutex_lock(&g_prep_mu);
            if (atomic_load(&g_hc_sampling) == sample && maps > atomic_load(&g_hc_peak)) atomic_store(&g_hc_peak, maps);
            if (!atomic_load(&g_prep)) break;
        }
#endif
        int st = prep_state(1);
        if (st != VKPG_HOLD_ON || atomic_load(&g_hold_stop)) {
            pthread_mutex_unlock(&g_prep_mu); prep_end(st != VKPG_HOLD_ON ? PREP_WHY[st] : NULL); pthread_mutex_lock(&g_prep_mu);
            if (!atomic_load(&g_prep)) break;   // (else hold work is compiling: the last to return ends it, hold_leave, or DM_VK_HOLD_STOP_MS passes)
        }
        if (atomic_load(&g_pso_paused) && dm_guest_suspended && !dm_guest_suspended()) { if (++awake >= 2) { vka_pso_pause(0); awake = 0; } } else awake = 0;
        struct timespec ts = dm_wait_deadline(atomic_load(&g_hold_stop) ? 100000000 : 1000000000);
        dm_cond_wait_until(&g_prep_cv, &g_prep_mu, &ts);
    }
    pthread_mutex_unlock(&g_prep_mu);
}
// The library's compute pass in the hold (hold_compute, before pw_main): its entries and how many are checked, for the status; g_hold_planned: the hold's whole count
// is known (hold_plan)
static _Atomic unsigned g_hc_total, g_hc_checked;
static _Atomic int g_hold_planned;
// The library list's share of one boot hold (DM_VK_HOLD_COMPUTE_S; 0 no limit): it holds every compute entry of the game, most of which play never asks for (Pragmata: 6,800
// after 575 recorded pipelines, 29 to 412 minutes by the screen's own estimate). The record keeps the place, so the next start goes on there, and a dispatch whose pipeline
// is missing waits for it or is made beside the game (DM_VK_CS_WAIT_MS, DM_VK_CS_ASYNC)
static _Atomic uint64_t g_hc_t0;   // the list's first claim
static int hc_seconds_left(void) {   // -1 no limit
    int lim = VKA_ENV("DM_VK_HOLD_COMPUTE_S", 20); if (lim <= 0) return -1;
    uint64_t t0 = atomic_load(&g_hc_t0); double left = lim - (t0 ? (now_ns() - t0) / 1e9 : 0);
    return left > 0 ? (int)(left + 0.999) : 0;
}
// For the launcher (Native.prepareStatus, PrepareScreen): "<checked> <total> <seconds left or -1> <step> <builds being finished after a Skip, 0 none>" while the hold runs,
// its whole count is known and it has run DM_VK_PREPARE_SHOW_MS, else "". One count over the hold's steps, the total fixed from its start: the recorded keys, the library's
// compute entries still to make. Step: the first not yet taken in that order (0 recorded, 1 compute). The recorded keys' time left goes by kind
// (vkpg_work_left; -1 until it can be told), the compute step's by its pace (vkpg_eta_left)
pthread_mutex_t g_eta_mu = PTHREAD_MUTEX_INITIALIZER;
static vkpg_eta g_prep_eta = {.step = -1};
vkpg_work g_prep_work;
__attribute__((visibility("default"))) void nxhost_pso_prepare_status(char *buf, size_t n) {
    if (!n) return;
    buf[0] = 0;
    if (!atomic_load(&g_prep) || !atomic_load(&g_hold_planned)) return;
    double s = (now_ns() - g_prep_t0) / 1e9;
    if (s * 1000.0 < VKA_ENV("DM_VK_PREPARE_SHOW_MS", 1000)) return;
    int hl = VKA_ENV("DM_VK_HOLD_COMPUTE_S", 20); uint32_t hn = atomic_load(&g_hc_total), hc = vkpg_timed_total(hn, hl), hd = vkpg_timed_done(atomic_load(&g_hc_checked), hn, hl, hc_seconds_left());
    uint32_t tot = g_pw_target + hc, done = atomic_load(&g_pw_checked) + hd;
    if (done > tot) done = tot;
    int step = atomic_load(&g_pw_checked) >= g_pw_target && hc;
    pthread_mutex_lock(&g_eta_mu);
    int eta = step ? vkpg_eta_left(&g_prep_eta, step, s, done, tot) : vkpg_work_left(&g_prep_work, g_pw_threads, hl > 0 ? 0 : hn);
    pthread_mutex_unlock(&g_eta_mu);
    if (!step && eta >= 0 && hl > 0) eta += (int)hc;   // (the library's compute step after it: its seconds)
    if (step) { int left = hc_seconds_left(); if (left >= 0 && eta > left) eta = left; }
    int lim = VKA_ENV("DM_VK_PREPARE_MAX_S", 0);
    if (lim > 0 && (eta < 0 || s + eta > lim)) eta = lim - s > 0 ? (int)(lim - s + 0.5) : 0;   // (a limit set ends the hold whatever is left: never promise more than that)
    snprintf(buf, n, "%u %u %d %d %d", (unsigned)done, (unsigned)tot, eta, step, atomic_load(&g_hold_stop) ? atomic_load(&g_hold_busy) : 0);
}
__attribute__((visibility("default"))) void nxhost_pso_prepare_skip(void) {
    if (atomic_load(&g_hold_stop)) atomic_store(&g_hold_force, 1);   // (a second Skip while the hold's builds are finished, "Start now": the game goes on at once)
    prep_end("the player skipped the rest");
}
// After the first submission decided on the hold (prep_arm; a prewarm thread past its keys before then waits for it): 1 while it runs and no stop came
static int hold_decided(void) {
    pthread_mutex_lock(&g_prep_mu);
    while (!g_prep_decided && !vka_hung()) { struct timespec ts = dm_wait_deadline(1000000000); dm_cond_wait_until(&g_prep_cv, &g_prep_mu, &ts); }
    int on = atomic_load(&g_prep) && !atomic_load(&g_hold_stop) && !vka_hung();
    pthread_mutex_unlock(&g_prep_mu);
    return on;
}
// ---------- The library's compute pipelines in the boot hold ----------
// The import's offline compute pass (nxhost_vk_prepare_compute, vka_shader.c) builds the base pipeline of every compute entry of the game's library into this driver's cache,
// and its record (DM_VK_IMPORT_PROGRESS, which GameActivity passes too) says when that is done. The hold's keys hold only the compute pipelines play used, so after a driver
// change the pass ran again beside the game although the game had just been played. Unless the record is complete, the prewarm threads take that list here, after their keys
// with the same shader, layout and compute flags as a dispatch, through the gate and only
// while the hold runs (hold work: hold_enter). The last worker checkpoints the cache and publishes only the contiguous finished prefix.
static pthread_once_t g_hc_once = PTHREAD_ONCE_INIT;
uint64_t *g_hc_keys;
unsigned g_hc_n;
static unsigned g_hc_resume, g_hc_skipped;
static vka_compute_update g_hc_old;
static int8_t *g_hc_result;   // one writer per index, read after all claims drain
static unsigned g_hc_in, g_hc_end;   // under g_prep_mu: no late worker can touch the device during teardown
static pthread_once_t g_hc_start = PTHREAD_ONCE_INIT;
int g_hc_private;   // 0 game device, 1 temporary
int hold_live(void) { return atomic_load(&g_prep) && !atomic_load(&g_hold_stop) && !vka_hung(); }
// A compile may start only while the hold runs; the hold's end waits for the ones started (prep_end, hold_leave)
static int hold_enter(void) {
    pthread_mutex_lock(&g_prep_mu);
    int ok = hold_live();
    if (ok) atomic_fetch_add(&g_hold_busy, 1);
    pthread_mutex_unlock(&g_prep_mu);
    return ok;
}
static void hold_leave(void) {
    pthread_mutex_lock(&g_prep_mu);
    int last = atomic_fetch_sub(&g_hold_busy, 1) == 1 && atomic_load(&g_hold_stop);
    const char *why = g_hold_why;
    pthread_mutex_unlock(&g_prep_mu);
    if (last) prep_end(why);   // (the end that was waiting for it)
}
// RAM saver can defer every loaded recipe while the library compute pass still has work.
static void hc_list(void) {
    if (!g_pw_load_n) return;
    g_hc_n = vka_compute_pass_list(&g_hc_keys, &g_hc_resume, &g_hc_skipped, &g_hc_old);
    if (!g_hc_n) return;
    g_hc_result = malloc(g_hc_n);
    if (!g_hc_result) { free(g_hc_keys); g_hc_n = 0; return; }
    memset(g_hc_result, -1, g_hc_n);
}
static int hc_one(unsigned i) {   // HC_*, -1 failed or deferred, -2 the hold stopped
    vka_shader *sh[VKA_NSTAGE] = {0}; vka_layout lay;
    if (!hold_live()) return -2;
    uint64_t key = g_hc_keys[i];
    if (!g_hc_private && !(sh[5] = vka_shader_by_key(key))) return vka_shader_refused(key) ? HC_SKIPPED : -1;   // (as the import counts it)
    if (!g_hc_private && !vka_layout_of(sh, 1, &lay)) return lay.refused ? HC_SKIPPED : -1;
    if (VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(key)) return 0;
    g_gate_cs = 1;
    // Large first-time Turnip builds can consume the remaining mappings between
    // samples. Run them through the existing exclusive gate during the boot pass.
    int heavy = heavy_has(key) || (V.driver_id == VK_DRIVER_ID_MESA_TURNIP && vka_hold_module_bytes(key, sh[5]) >= 512u * 1024u);
    int retry = g_hc_private && g_prep_guard && unf_retry_heavy(key);
    int guarded = g_prep_guard;
#if DM_VK_HC_RETRY
    guarded = 1;   // disabling the guard must not admit interrupted keys
#endif
    int cached = 0, tok = hw_enter(heavy || retry, &cached);
    if (!hw_hold(tok, key)) { hw_leave(tok); return -2; }
    int r = -1;
    if (hc_present(key)) r = HC_PRESENT;
    else if (prep_low_memory(g_prep_floor ? mem_avail_mb() : 0)) r = -2;
    else if (!cached && (!guarded || !unf_has(key) || (retry && hold_live() && unf_retry_claim(key, tok)))) {
        if (g_prep_guard) spec_begin(key);
#if DM_VK_HC_RETRY
        uint64_t started = 0;
        if (retry) {
            pthread_mutex_lock(&g_prep_mu);
            atomic_store(&g_hc_peak, -1);
            atomic_store(&g_hc_sampling, (int)i + 1);
            pthread_mutex_unlock(&g_prep_mu);
            started = now_ns();
            VLOG("compute retry %016llx index %u token %d private %d start", (unsigned long long)key, i, tok, g_hc_private);
        }
#endif
        r = g_hc_private ? hc_build(i) : vka_prepare_compute_pipeline(sh[5], &lay, 0);
        if (r == -1 && vka_shader_refused(key)) r = HC_SKIPPED;
#if DM_VK_HC_RETRY
        if (retry) {
            pthread_mutex_lock(&g_prep_mu);
            atomic_store(&g_hc_sampling, 0);
            pthread_mutex_unlock(&g_prep_mu);
            VLOG("compute retry %016llx result %d elapsed %llu ms peak sampled maps %d of %d",
                 (unsigned long long)key, r, (unsigned long long)((now_ns() - started) / 1000000ull),
                 atomic_load(&g_hc_peak), atomic_load(&g_gate_mx));
        }
#endif
        if (g_prep_guard) { spec_end(key); if (retry) unf_retry_finish(key, r > 0); }
    }
    hw_leave(tok);
    return r;
}
// Only the temporary device rotates. Every claim stays live through its gate,
// driver work, result write and any game-device save. A waiter can close the
// chunk only after the last claim has returned. No file I/O under g_prep_mu.
static pthread_mutex_t g_hc_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_hc_cv = PTHREAD_COND_INITIALIZER;
static unsigned g_hc_next, g_hc_active, g_hc_base, g_hc_parts, g_hc_saved;
static uint64_t g_hc_epoch;
static int g_hc_lost;
// Try a newly interrupted group early without moving the resume boundary.
// The order is immutable after the first claim. Keys, results and stamps use
// the original library indices even when a retry is far beyond the prefix.
static unsigned g_hc_first[VKPG_CAP_MAX], g_hc_first_n;
static void hc_order(void) {
#if DM_VK_HC_RETRY
    if (!g_hc_private || !g_prep_guard || !atomic_load(&g_unf_n)) return;
    pthread_mutex_lock(&g_unf_mu);
    if (g_hc_retry.n) {
        for (unsigned i = 0; i < g_hc_n && g_hc_first_n < VKPG_CAP_MAX; i++)
            if (vkpb_has(&g_hc_retry, g_hc_keys[i])) g_hc_first[g_hc_first_n++] = i;
    }
    pthread_mutex_unlock(&g_unf_mu);
#endif
}
static unsigned hc_index(unsigned i) {
    if (i < g_hc_first_n) return g_hc_first[i];
    i -= g_hc_first_n;
    for (unsigned j = 0; j < g_hc_first_n && g_hc_first[j] <= i; j++) i++;
    return i;
}
static void hc_publish(int final) {
    unsigned made = 0, present = 0, skip = 0, done = 0, skipped = g_hc_skipped;
    unsigned fresh = 0;
    for (unsigned i = 0; i < g_hc_next; i++) {
        int r = g_hc_result[hc_index(i)];
        made += r == HC_MADE; present += r == HC_PRESENT; skip += r == HC_SKIPPED;
        fresh += i >= g_hc_base && r == HC_MADE;
        if (i == done && g_hc_result[i] >= 0) done++;
    }
    // A partial merge may have left references in the game cache. Never
    // advance over its missing entries, even if a later save succeeds.
    if (!hc_finish(fresh)) g_hc_lost = 1;
    g_hc = (hc_device){0};
    g_hc_private = 0;
    int durable = !g_hc_lost && (made || done) && vka_pso_checkpoint();
    if (done == g_hc_n && (!hold_live() || atomic_load(&g_prep_low))) done--;
    vka_compute_update old = g_hc_old;
    for (unsigned i = 0; i < done; i++)
        if (g_hc_result[i] == HC_SKIPPED && !vka_compute_repeated_skip(&old, g_hc_resume + i)) skipped++;
    unsigned total = g_hc_resume + g_hc_n;
    if (durable && done > g_hc_saved &&
        vka_compute_pass_done(g_hc_resume + done, skipped, old)) g_hc_saved = done;
    g_hc_base = g_hc_next;
    g_hc_parts++;
    if (final) {
        VLOGQ(pso, "library compute pipelines in the boot hold: %u of %u made or already in the cache (%u already there), %u this renderer skips; the import's record %s (%u/%u)",
              made + present, g_hc_n, present, skip, !g_hc_saved ? "left as it was" : g_hc_saved == g_hc_n ? "written complete" : "written partial",
              g_hc_resume + g_hc_saved, total);
        return;
    }
    VLOG("hold compute checkpoint %u: checked %u prefix %u saved %u/%u fresh %u durable %d merge failed %d",
         g_hc_parts, g_hc_resume + g_hc_next, g_hc_resume + done, g_hc_resume + g_hc_saved, total, fresh, durable, g_hc_lost);
    // Repeated snapshot failures cannot protect more work. Keep the final
    // attempt and avoid repeatedly writing an unavailable cache.
    if (!durable) g_hc_parts = HC_MAP_MAX - 1;
    if (!g_hc_lost && hold_live() && !atomic_load(&g_prep_low)) {
        hc_start();
        if (!g_hc_private) g_hc_lost = 1;
    }
}
static unsigned hc_claim(void) {
    pthread_mutex_lock(&g_hc_mu);
    unsigned i = g_hc_n;
    if (!g_hc_next) atomic_store(&g_hc_t0, now_ns());
    while (g_hc_next < g_hc_n && hc_seconds_left() && !g_hc_lost && hold_live() && !atomic_load(&g_prep_low)) {
        if (DM_VK_HC_CHUNK_SEC > 0 && g_hc_private && g_hc_parts + 1 < HC_MAP_MAX) {
            uint64_t t = now_ns();
            if (g_hc_next == g_hc_base) g_hc_epoch = t;
            else if (t - g_hc_epoch >= DM_VK_HC_CHUNK_SEC * 1000000000ull) {
                if (g_hc_active) pthread_cond_wait(&g_hc_cv, &g_hc_mu);
                else hc_publish(0);
                continue;
            }
        }
        if (!g_hc_next) hc_order();
        i = hc_index(g_hc_next++);
        g_hc_active++;
        break;
    }
    pthread_mutex_unlock(&g_hc_mu);
    return i;
}
static void hc_return(void) {
    pthread_mutex_lock(&g_hc_mu);
    if (!--g_hc_active) pthread_cond_broadcast(&g_hc_cv);
    pthread_mutex_unlock(&g_hc_mu);
}
static void hold_compute(void) {
    pthread_once(&g_hc_once, hc_list);
    if (!g_hc_n || !hold_decided() || !hold_enter()) return;
    pthread_mutex_lock(&g_prep_mu);
    if (g_hc_end) { pthread_mutex_unlock(&g_prep_mu); hold_leave(); return; }
    g_hc_in++;
    pthread_mutex_unlock(&g_prep_mu);
    pthread_once(&g_hc_start, hc_start);
    for (uint32_t i; (i = hc_claim()) < g_hc_n;) {
        pause_point();
        int r = g_hc_result[i] = hc_one(i);
        if (r != -2) atomic_fetch_add(&g_hc_checked, 1);
        if (!g_hc_private && r == HC_MADE && atomic_load(&g_prep)) vka_pso_save(0);
        hc_return();
        if (r == -2) break;
    }
    pthread_mutex_lock(&g_prep_mu);
    int last = --g_hc_in == 0;
    if (last) g_hc_end = 1;
    pthread_mutex_unlock(&g_prep_mu);
    if (!last) { hold_leave(); return; }
    if (g_hc_next < g_hc_n && !hc_seconds_left())
        VLOGQ(pso, "library compute pipelines in the boot hold: %u of %u checked in its %d s (DM_VK_HOLD_COMPUTE_S); the next start goes on from there", g_hc_next, g_hc_n, VKA_ENV("DM_VK_HOLD_COMPUTE_S", 20));
    hc_publish(1);
    atomic_store(&g_hc_total, atomic_load(&g_hc_checked));   // (the screen counts what is left to do now)
    free(g_hc_result); free(g_hc_keys);
    hold_leave();
}
// When the hold starts (prep_arm, the game held): its whole count, so the screen's total never moves: the library's compute entries still to make, beside the recorded keys
static void hold_plan(void) {
    pthread_once(&g_hc_once, hc_list);
    atomic_store(&g_hc_total, g_hc_n);
    atomic_store(&g_hold_planned, 1);
}

// The prewarm threads' nice: 10, under the game's threads. DM_VK_PREPARE_NICE sets another while the boot hold keeps the game waiting, to measure whether a phone runs them on its slow
// cores for it (Pixel 9 Pro: 7 to 17 s a compile that takes 1 to 1.5 s on a Mac)
static int pw_nice(void) { return atomic_load(&g_prep) ? VKA_ENV("DM_VK_PREPARE_NICE", 10) : 10; }
static void *pw_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-prewarm"); vka_fp_host("vk-prewarm");
    pc_open(); pthread_mutex_lock(&g_pw_start_mu); pthread_mutex_unlock(&g_pw_start_mu);   // wait until pw_start has published the actual number of workers
    setpriority(PRIO_PROCESS, 0, pw_nice());   // this thread (Linux: per-thread nice), under the game's threads
    uint32_t n = g_pw_target, nm = g_pw_mesh, me = atomic_fetch_add(&g_pw_tix, 1);
    const size_t *offs = g_pw_order;
    // Every thread but the first waits while the phone has less than DM_VK_PREWARM_MEM_MB (default 2048) available: compiles take the driver hundreds of MB each, and
    // with the game's first 3D scene loaded the phone had 1.1-1.9 GB left; four threads then ran it out (Turnip run t-tur1c: MemAvailable 0.38 GB, mprotect failing with
    // ENOMEM, a crash at 83 s). The first thread goes on as the frame path would make the same pipelines one at a time anyway
    uint32_t mem_mb = (uint32_t)VKA_ENV("DM_VK_PREWARM_MEM_MB", 2048);
    // Each build goes through the gate (gate_enter: the frame's compiles first, as many at once as memory allows, a known long one alone) and holds while another build
    // of the same shader runs (gate_hold); with DM_VK_PREWARM_OVERLAP=1 each thread builds on its own and holds while any long compile runs (DM_VK_PREWARM_HEAVY_MS)
    uint32_t rec = 0; uint64_t t_rec = 0;   // the record in work and since when
    for (;; pw_work_done(rec, t_rec), atomic_fetch_add(&g_pw_checked, 1)) {
        pause_point();
        t_rec = now_ns();
        uint64_t wait_start = 0;
        while (me > 0 && mem_mb && atomic_load(&g_pw_next) < n && atomic_load(&g_pw_checked) < n) {
            uint64_t available = mem_avail_mb();
            if (prep_low_memory(available) || !available || available >= mem_mb) break;
            if (!wait_start) wait_start = now_ns();
            usleep(250000);
            pause_point();
        }
        if (wait_start) atomic_fetch_add(&g_pw_memwait_ns, now_ns() - wait_start);
        if (atomic_load(&g_prep_low)) break;
        uint32_t i = me == 0 ? atomic_fetch_add(&g_pw_next_mesh, 1) : nm;   // the mesh thread: the next mesh record while there is one
        if (i >= nm) { uint32_t q = atomic_fetch_add(&g_pw_next, 1); i = nm + q; }
        if (i >= n) break;
        rec = i;
        pwrec r; memcpy(&r, g_pw_load + offs[i], sizeof r);
        const uint8_t *kb = g_pw_load + offs[i] + sizeof r;
        vka_shader *sh[VKA_NSTAGE]; memset(sh, 0, sizeof sh); int bad = !vka_pw_rec_ok(&r, kb);
        if (bad) {}
        else if (!V.memu && pw_memu_rec(&r)) continue;   // (mesh draws native here: a run through compute's compute forms and vertex pipelines are not made, the record kept)
        else if (vka_pw_is_compute(r.kind)) {
            if (r.kind == VKA_PW_CS_IMAGE && !VKA_ENV("DM_VK_IMG_RETYPE", 1)) continue;
            if (!(sh[5] = vka_shader_by_key(r.key[0])) || sh[5]->e->stage != DMSH_VK_STAGE_CS) bad = 1;
        }
        else if (r.kind == VKA_PW_MESH && V.memu) continue;   // (mesh draws through compute: no mesh pipeline, the record kept; their compute forms and vertex pipelines have records of their own)
        else if (r.kind == VKA_PW_MESH) {   // the frame path's stages of a mesh draw (vka_draw.c): task 6, mesh 7, fragment 1
            if (!(sh[7] = vka_shader_by_key(r.key[0])) || !(sh[1] = vka_shader_by_key(r.key[1])) || (r.key[2] && !(sh[6] = vka_shader_by_key(r.key[2])))) bad = 1;
        }
        else {
            int patch = kb[offsetof(vka_gkey, topo)] == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
            if (patch && (!V.tess || !VKA_ENV("DM_VK_TESS", 1))) continue;
            for (int s = 0; s < 5; s++) if (r.key[s] && vka_shader_variant_key(r.key[s])) bad = 2;   // an older list's instanced variant: dropped quietly
            for (int s = 0; s < 5 && !bad; s++) if (r.key[s] && !(sh[s] = vka_shader_by_key(r.key[s]))) bad = 1;
            if (!bad && patch && (!sh[4] || (sh[3] && sh[3]->e->stage != DMSH_VK_STAGE_TCS) || sh[4]->e->stage != DMSH_VK_STAGE_TES)) bad = 1;
            // A mesh shader's generated vertex shader with a pixel shader whose inputs it does not write: no draw pairs them, so a record of an older host (before
            // 73ed0b5c a draw met twice in a look-ahead took its first meeting's vertex shader: docs/reference/rendering.md "Mesh draws through compute matched to the
            // wrong meeting of a record"), which Qualcomm's driver refuses with -13 at every start. Dropped
            if (!bad && sh[0] && !(sh[0] = vka_memu_vs_for(sh[0], sh[1]))) bad = 1;   // (a record made with DM_VK_MEMU_SHARE the other way)
            if (!bad && sh[0] && sh[0]->memu == 2 && !vka_memu_vs_feeds(sh[0], sh[1])) {
                bad = 3; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOGQ(pso, "prewarm: record of vertex %016llx and pixel %016llx dropped: the mesh shader's vertex shader does not write the pixel shader's inputs (a record of an older host)",
                                                                                (unsigned long long)sh[0]->key, (unsigned long long)sh[1]->key);
            }
        }
        vka_layout lay;
        if (!bad && !vka_layout_of(sh, vka_pw_is_compute(r.kind), &lay)) bad = 1;
        int skip = 0;   // an instanced run's pipeline with instancing off: not made, kept in the list
        for (int s = 0; s < 2 && !bad && !skip && r.kind == VKA_PW_GFX; s++) if (r.inst[s] && !(sh[s] = vka_inst_variant(sh[s], vka_shader_bind_base(sh[s]) + r.inst[s] - 1u))) skip = 1;
        if (skip) continue;
        int tok = -1, cached = 0, heavy = 0, left = 0, later = 0; uint64_t key = 0;   // cached: over the maps' share, from the driver's cache alone (gate_enter); left: not made, the frame path's to compile
        if (!bad) {   // through the gate after the frame's compiles (gate_enter), then held while another build of this shader runs (gate_hold)
            const vka_shader *pre = vka_pw_is_compute(r.kind) ? sh[5] : r.kind == VKA_PW_MESH ? sh[7] : sh[0];
            key = pre ? pre->key : 0;
            if (unf_has(key)) {   // its compile did not finish in an earlier run on this driver (unf_load): left out, the record kept
                if (atomic_fetch_add(&g_pw_unf, 1) < 4) VLOGQ(pso, "prewarm leaves out %s pipeline of shader %016llx: its compile did not finish in an earlier run on this driver",
                                                              vka_pw_is_compute(r.kind) ? "a compute" : r.kind == VKA_PW_MESH ? "a mesh" : "a graphics", (unsigned long long)key);
                continue;
            }
            heavy = gate_heavy(pre, vka_pw_is_compute(r.kind) ? NULL : sh[1]);
            g_gate_cs = vka_pw_is_compute(r.kind);
            tok = gate_enter(0, heavy, &cached);
            atomic_fetch_add(&g_pw_heavywait_ns, gate_hold(tok, key));
            if (prep_low_memory(g_prep_floor ? mem_avail_mb() : 0)) { gate_leave(tok); break; }
            spec_begin(key);
        }
        int made = 0, built = 0, cache_hit = 0;
        uint64_t start = now_ns();
        g_pw_build_hash = vka_pw_hash(&r, kb);
        if (!g_pw_build_hash) g_pw_build_hash = 1;
        if (bad) { atomic_fetch_add(&g_pw_bad, 1); pw_mark_bad(offs[i]); }
        else if (vka_pw_is_compute(r.kind)) {
            vka_pw_images image = {0};
            if (r.kind == VKA_PW_CS_IMAGE) memcpy(&image, kb, sizeof image);
            if (V.tex_raw) { uint64_t w = vka_shader_writes(sh[5]); image.uint_mask &= w; image.sint_mask &= w; }   // (none left: the program's own pipeline)
            // Over the maps' share: from the driver's cache alone; one it lacks waits for the maps as every one did, unless that wait has no end (pw_wait_maps)
            if (cached && cs_cached(sh[5], &lay, image.uint_mask, image.sint_mask, &made)) { built = made; cache_hit = 1; }
            else if (cached && !pw_wait_maps(&tok, heavy)) left = 1;
            else {
                VkPipeline p = cs_obtain(sh[5], &lay, 1, &made, image.uint_mask, image.sint_mask, 0);
                built = made && p;
                if (made && !p) atomic_fetch_add(&g_pw_failed, 1);
            }
        }
        else {
            vka_gkey k; memset(&k, 0, sizeof k); memcpy(&k, kb, r.klen < sizeof k ? r.klen : sizeof k);
            uint64_t tu[5], ts[5]; memcpy(tu, k.tex_u, sizeof tu); memcpy(ts, k.tex_s, sizeof ts); vka_vin_plain(&k);
            for (int s = 0; s < VKA_NSTAGE && V.tex_raw; s++) if (sh[s]) { int rg = vka_shader_tex_range(sh[s]); if (rg >= 0 && rg < 5) { uint64_t w = vka_shader_writes(sh[s]); k.tex_u[rg] = tu[rg] & w; k.tex_s[rg] = ts[rg] & w; } }
            if (k.vin_static != (uint32_t)!V.vin_dyn || !conservative_supported(&k, sh) || !representative_supported(&k, sh)) { bad = 1; atomic_fetch_add(&g_pw_bad, 1); }   // retain for compatible devices
            else {
                gkey_full fk; memset(&fk, 0, sizeof fk); memcpy(fk.sh, sh, sizeof fk.sh); fk.layout = lay.layout; fk.k = k;
                size_t len = k.vin_static ? sizeof fk : offsetof(gkey_full, k.va);
                uint64_t h = fnv(&fk, len, 1469598103934665603ull);
                int loads = VKA_ENV("DM_VK_PREPARE_CACHED", 0);   // only what the driver's cache holds; one it lacks is joined at its first draw, if its parts are stored, and made whole in the background
                if ((cached || loads) && gfx_cached(&fk, h, sh, &lay, &k, &made)) { built = made; cache_hit = 1; }
                else if (loads && parts_stored(sh, &lay, &k)) later = 1;
                else if (cached && !pw_wait_maps(&tok, heavy)) left = 1;
                else {
                    gval *g = gfx_obtain(&fk, h, len, sh, &lay, &k, 1, &made);
                    VkPipeline p = g ? __atomic_load_n(&g->p, __ATOMIC_ACQUIRE) : VK_NULL_HANDLE;
                    built = made && p;
                    if (g && !p) atomic_fetch_add(&g_pw_failed, 1);
                }
            }
        }
        la_prewarmed(r.kind, built);
        if (built) {
            if (vka_importing) atomic_fetch_add(cache_hit ? &g_pw_restored : &g_pw_compiled, 1);
            uint64_t elapsed = now_ns() - start;
            pthread_mutex_lock(&g_pw_mu);
            pw_observe(g_pw_build_hash, elapsed, 0);
            pthread_mutex_unlock(&g_pw_mu);
        }
        spec_end(key);   // (key is set only where spec_begin ran; a record found bad after it is ended too)
        gate_leave(tok);
        if (left) atomic_fetch_add(&g_pw_left, 1); else if (later) atomic_fetch_add(&g_pw_later, 1); else if (made) atomic_fetch_add(&g_pw_made, 1); else if (!bad) atomic_fetch_add(&g_pw_had, 1);
        // Saves come from the replay thread's submissions (vka_pso_save), and the boot hold keeps the game from submitting: a run stopped or killed in the hold kept
        // none of its compiles, and the next run made them again (upstream: Ocarina of Time on Turnip, runs stopped at 90 s and 200 s of a 204 s hold saved nothing).
        // While the hold runs, the prewarm threads ask for the save themselves, due on the same DM_VK_PCACHE_SAVE_S schedule, on the saver thread
        if (made && atomic_load(&g_prep)) vka_pso_save(0);
        setpriority(PRIO_PROCESS, 0, pw_nice());   // back under the game's threads if a waiting frame path raised it (busy_wait)
    }
    if (!atomic_load(&g_prep_low)) hold_compute();   // (the library's compute pipelines, inside the hold only, unless the import's record says they are made)
    if (atomic_fetch_add(&g_pw_done, 1) + 1 == (uint32_t)g_pw_threads) {
        int held = atomic_load(&g_prep);   // (0: the hold ended before, the game plays: no purge under its threads' allocations)
        prep_end(atomic_load(&g_prep_low) ? "memory reserve reached" : "every key checked");
        free(g_pw_order);
        VLOGQ(pso, "prewarm: %u of %u pipeline keys in %.1f s on %d threads: %u made, %u already there, %u incompatible (missing shaders or another device's keys); the frame path waited %.0f ms for them; "
             "threads waited %.1f s for memory (DM_VK_PREWARM_MEM_MB), %.1f s for a long compile (DM_VK_PREWARM_HEAVY_MS); %u left out (a compile that did not finish before)",
             atomic_load(&g_pw_checked), n, (now_ns() - g_pw_t0) / 1e9, g_pw_threads, (unsigned)atomic_load(&g_pw_made),
             (unsigned)atomic_load(&g_pw_had), (unsigned)atomic_load(&g_pw_bad), atomic_load(&g_pw_wait_ns) / 1e6, atomic_load(&g_pw_memwait_ns) / 1e9,
             atomic_load(&g_pw_heavywait_ns) / 1e9, (unsigned)atomic_load(&g_pw_unf));
        { uint64_t mm, mf; vka_shader_mod_stats(&mm, &mf);
          VLOGQ(shader, "shader modules after prewarm: %llu made, %llu given back to the driver, %llu held (vka_modhold.h)", (unsigned long long)mm, (unsigned long long)mf, (unsigned long long)(mm - mf)); }
        pthread_mutex_lock(&g_save_mu);
        int saved = save_now();
        pthread_mutex_unlock(&g_save_mu);
        if (held) hold_give_back();
        int complete = !atomic_load(&g_prep_low) && atomic_load(&g_pw_checked) == g_pw_target && !atomic_load(&g_pw_failed) && !atomic_load(&g_pw_left);
        int state = !complete ? -3 : saved ? 100 : -4;
        VLOGQ(pso, "background preparation: %u/%u recipes checked, %u driver failures, cache saved %d, status %d; %u left for the frame path (the driver's cache lacks them and a compile waits for the memory maps)",
             atomic_load(&g_pw_checked), g_pw_target, atomic_load(&g_pw_failed), saved, state, atomic_load(&g_pw_left));
        atomic_store(&g_prepare_state, state);
    }
    return NULL;
}
// DM_VK_PREWARM threads (default 4, at most 4; 2 before 2026-11-08). With the pipeline cache warm a key costs a few milliseconds (297 in 0.1 s on 2 threads); with it
// cold each is a compile of 60-100 ms, some vertex and mesh ones 2-9 s on Qualcomm's compiler, and Ocarina of Time's title scene alone needs about 130, so the list is
// done before the game's first 3D frame only on more threads. They run at nice 10, under the game's threads, during logos and menus that leave most cores idle.
// Default off on Qualcomm's driver before 512.800 (V.qcom_old): 512.676 appears to keep about 6 MB of memory outside the process per pipeline (MemAvailable against the pipeline count), and the list's ~650 pipelines
// took MemAvailable from 3.3 GB to 1.1-1.6 GB in Fire Emblem Fortune's Weave's opening (321 made without it); the low-memory killer then ended the game in the class showcase. DM_VK_PREWARM=<n> wins
// On a first run without recorded draws, warm only the objects actually described
// by the archive. These modules and descriptor layouts are reused in this process.
static _Atomic int g_source_progress = -2;
__attribute__((visibility("default"))) int nxhost_source_progress(void) {
    return atomic_load(&g_source_progress);
}
static void *pw_source_main(void *file) {
    FILE *f = file;
    pthread_setname_np(pthread_self(), "vk-programs");
    vka_fp_host("vk-programs");
    pc_open();
    setpriority(PRIO_PROCESS, 0, 10);
    unsigned max = (unsigned)VKA_ENV("DM_VK_PREWARM_MAX", 8192);
    uint64_t reserve = (uint32_t)VKA_ENV("DM_VK_PREWARM_MEM_MB", 2048);
    // Snapshot the bounded plan so the denominator is the work selected for this run.
    struct { uint64_t vertex, fragment; } pairs[128] = {0};
    unsigned total = 0, checked = 0, ready = 0;
    char line[96];
    while (total < 128 && total < max && fgets(line, sizeof line, f)) {
        unsigned long long vertex, fragment;
        unsigned files;
        char extra;
        if (sscanf(line, "%16llx %16llx %u %c", &vertex, &fragment, &files, &extra) == 3 && files) {
            pairs[total].vertex = vertex;
            pairs[total].fragment = fragment;
        }
        total++;   // malformed or unavailable pairs count as checked, never usable
    }
    int read_error = ferror(f), memory_cutoff = 0;
    fclose(f);
    if (total) atomic_store(&g_source_progress, 0);
    while (checked < total) {
        pause_point();
        if (reserve && mem_avail_mb() < reserve) { memory_cutoff = 1; break; }
        if (pairs[checked].vertex && pairs[checked].fragment)
            ready += vka_prepare_source_pair(pairs[checked].vertex, pairs[checked].fragment);
        checked++;
        if (checked < total) atomic_store(&g_source_progress, (int)(checked * 100 / total));
    }
    int state = read_error || memory_cutoff || ready != total ? -3 : !total ? -1 : 100;
    VLOGQ(pso, "source shader preparation: %u/%u archive stage pairs checked, %u usable with live modules and layouts, memory cutoff %d, read error %d, status %d",
         checked, total, ready, memory_cutoff, read_error, state);
    atomic_store(&g_source_progress, state);
    return NULL;
}
static void pw_source_start(void) {
    const char *lib = vka_shader_lib_path(), *slash = strrchr(lib, '/');
    char path[1100];
    if (!slash) { atomic_store(&g_source_progress, -1); return; }
    if (snprintf(path, sizeof path, "%.*s/source-programs.tsv", (int)(slash - lib), lib) >= (int)sizeof path) {
        atomic_store(&g_source_progress, -3); return;
    }
    FILE *f = fopen(path, "r");
    if (!f) { atomic_store(&g_source_progress, errno == ENOENT ? -1 : -3); return; }
    pthread_t thread;
    if (!pthread_create(&thread, NULL, pw_source_main, f)) pthread_detach(thread);
    else { fclose(f); atomic_store(&g_source_progress, -3); }
}
int pw_running(void) { return g_pw_threads > 0 && atomic_load(&g_pw_done) < (uint32_t)g_pw_threads; }   // (after pc_open: the threads are counted; each adds to g_pw_done as it ends)
void pw_start(int nt, int hold) {   // nt threads (0: off); hold: the boot hold's slots, 0 without it
    g_prep_floor = VKA_ENV("DM_VK_PSO_PREP_MIN_AVAIL_MB", 1024);
    g_prep_guard = VKA_ENV("DM_VK_PSO_PREP_GUARD", 1);
    uint32_t max = (uint32_t)VKA_ENV("DM_VK_PREWARM_MAX", 8192);
    g_pw_target = g_pw_load_n < max ? g_pw_load_n : max;
    if (nt > 0 && max && !g_pw_load_n) pw_source_start();
    else atomic_store(&g_source_progress, -1);
    if (nt <= 0 || !g_pw_target) { atomic_store(&g_prepare_state, -1); if (g_pw_load_n) VLOGQ(pso, "prewarm: off (%s): %u keys not made ahead", getenv("DM_VK_PREWARM") ? "DM_VK_PREWARM=0" : "default on Qualcomm's driver before 512.800; DM_VK_PREWARM=4 on", g_pw_load_n); return; }
    int saver = pw_pick_on();   // (DM_VK_PREWARM_PICK, default the saver)
    if (saver) heavy_load();   // select with the shaders earlier runs found long on this driver
    if (g_pw_target && !pw_order(saver)) { atomic_store(&g_prepare_state, -3); return; }
    // With the boot hold, as many threads as its slots (DM_VK_PREPARE_SLOTS); once play starts, the gate's play cap applies. Without the hold, at most 4 threads.
    if (hold > nt) nt = hold;
    if (nt > (hold ? VKPG_CAP_MAX : 4)) nt = hold ? VKPG_CAP_MAX : 4;
    if (!saver) heavy_load();   // the shaders earlier runs found long on this driver (build_end)
    g_pw_t0 = now_ns(); g_pw_threads = 0;
    atomic_store(&g_prepare_state, 0);
    pthread_mutex_lock(&g_pw_start_mu);
    for (int i = 0; i < nt; i++) { pthread_t th; if (!vka_compiler_thread(&th, pw_main, NULL)) { pthread_detach(th); g_pw_threads++; } }
    pthread_mutex_unlock(&g_pw_start_mu);
    if (!g_pw_threads) { free(g_pw_order); atomic_store(&g_prepare_state, -3); }
    VLOGQ(pso, "prewarm: %u pipeline keys of earlier runs made ahead on %d background threads (DM_VK_PREWARM=0 off)", saver ? g_pw_target : g_pw_load_n, g_pw_threads);
}

// How far a later part of the import's pass is, in a record beside the compute pass's and in its form (ComputeProgress.java adds them)
int pass_progress(const char *part, uint32_t done, uint32_t n, uint32_t skipped) {   // (n 0: nothing to make, which is done too)
    const char *base = getenv("DM_VK_IMPORT_PROGRESS"); char path[1100], rec[120];
    if (!base) return 1;
    if (snprintf(path, sizeof path, "%s.%s", base, part) < (int)sizeof path &&
        vka_cache_replace(path, rec, (size_t)snprintf(rec, sizeof rec, "1 %016x %u %u %u\n", n, done, n, skipped))) return 1;
    VRED("GPU preparation could not save the %s progress record", part);
    return 0;
}
// As the pass begins: the recorded pipelines, its last part, are counted from the start, so that its count is not full while they are still to come
void vka_pso_logged_open(void) {
    pc_open();
    uint32_t max = (uint32_t)VKA_ENV("DM_VK_PREWARM_MAX", 8192);
    pass_progress("logged", 0, V.qcom_old ? 0 : g_pw_load_n < max ? g_pw_load_n : max, 0);
}

// The import process, after the compute pass and the shader parts: the pipelines earlier runs recorded, into the driver's cache, so the first start after an app update that changed
// their shaders finds them there instead of making them in its hold. limit(arg) (only on this thread): the workers the phone allows now, 0 for no memory, negative to pause for heat.
// Returns 0 when done or left to the game's start, 1 to go on from the saved cache, -1 for no renderer, -3 for a failed checkpoint, -ENOSPC to wait for space.
__attribute__((visibility("default"))) int nxhost_vk_prepare_logged(int (*limit)(void *), void *arg) {
    vka_fp_host("vk-import");
    vka_importing = 1;
    if (!vka_init()) return -1;
    pc_open();
    size_t before = g_pc_size;
    int workers = !g_pw_load_n || V.qcom_old || g_pw_threads ? 0 : limit(arg);
    if (workers < 0) return 1;   // keep the record open even before the first compile
    if (!workers) {
        if (!pass_progress("logged", 0, 0, 0)) return vka_cache_result(-3);
        if (!vka_cache_full) vka_pck_drop_other(g_pc_path);
        return vka_cache_result(0);
    }
    pthread_mutex_lock(&g_prep_mu); g_prep_decided = 1; pthread_mutex_unlock(&g_prep_mu);   // (no submission decides here: there is no hold, and no work of one)
    pw_start(workers, 0);   // at most four, subject to the usual gate
    uint64_t noted = 0;
    for (uint64_t saved = now_ns(); pw_running(); usleep(100000)) {
        if (now_ns() - noted > 1000000000ull) {
            noted = now_ns(); uint32_t at = atomic_load(&g_pw_checked);
            if (at < g_pw_target) pass_progress("logged", at, g_pw_target, 0);   // close the record only after the checkpoint
        }
        if (vka_cache_full || (workers > 0 && (workers = limit(arg)) <= 0)) atomic_store(&g_prep_low, 1);
        if (now_ns() - saved > 30000000000ull) { saved = now_ns(); vka_pso_checkpoint(); }   // (Play ends this process: what it made stays)
    }
    if (vka_cache_full) return -ENOSPC;
    int saved = vka_pso_checkpoint();   // (the last worker counts itself done before its own save, and the caller ends the process)
    if (vka_cache_full) return -ENOSPC;
    uint32_t checked = atomic_load(&g_pw_checked), made = atomic_load(&g_pw_compiled);
    if (made && !saved) return -3;
    // A normal pipeline creation can also hit the driver's cache. Use the same
    // growth check as save_now, spanning any checkpoints during this pass.
    if (vka_cache_same_size(saved, before, g_pc_size)) made = 0;
    int again = checked < g_pw_target && (workers < 0 || (atomic_load(&g_prep_low) && made));
    // Each process starts checking at zero. Two equal batches can extend the cache
    // when the next restores the previous keys. Restores alone never earn a retry.
    if (again) {
        uint32_t ready = made ? made + atomic_load(&g_pw_restored) : 0;
        pass_progress("logged", checked, g_pw_target, checked > ready ? checked - ready : 0);
    }
    else {
        if (!pass_progress("logged", g_pw_target, g_pw_target, 0)) return vka_cache_result(-3);
        if (!vka_cache_full) vka_pck_drop_other(g_pc_path);
    }
    return vka_cache_result(again);
}
#endif
