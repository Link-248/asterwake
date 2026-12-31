// What the launcher tells the running game's process (launcher.h): the Activity's lifecycle and Pause, audio focus and volume, the frame rate cap
#include "gpu/nvn_present.h"
#include "guest/hle.h"
#include "input/dm_input.h"
#include "input/hle_haptics.h"
#include "launcher.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <media/NdkMediaCodec.h>
#include <pthread.h>

// ---- Lifecycle ----
static pthread_mutex_t g_lc_mu = PTHREAD_MUTEX_INITIALIZER;
// The app is suspended while it is in the background (onStop) or paused (the user's Pause, or the screen coming back with pause-on-return on: events 4 / 5): the guest clock
// frozen, the graphics drained and gated, the guest threads stopped (dm_guest_suspend), audio suspended, and the game told Background (focus 3, after OutOfFocus 2 as the
// system does). Coming out of it (neither left) the game is OutOfFocus (2), and InFocus (1) only once the activity is resumed as well
static int g_bg, g_intr, g_pause, g_susp, g_resumed;
static int g_ending;   // an exit request waits for the game (event 7): it runs also with its screen gone (swiped out of Recents), then without sound
static void audio_apply(void) { dm_audio_suspend(g_susp || g_intr || (g_ending && g_bg)); }
// CPU time of every thread of the process since the last call, from /proc/self/task/<tid>/stat (utime + stime): the busiest named, for the pause / resume lines
#define CPU_TIDS 512
static struct { int tid; uint64_t ticks; } g_cpu[CPU_TIDS]; static int g_ncpu; static uint64_t g_cpu_at;
static void cpu_line(const char *what) {
    static long hz; if (!hz) hz = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
    DIR *d = opendir("/proc/self/task"); if (!d) return;
    struct { char name[20]; uint64_t dt; } top[6] = {{{0}}}; uint64_t total = 0, now = now_ns(); int n = 0, threads = 0;
    static struct { int tid; uint64_t ticks; } cur[CPU_TIDS];
    for (struct dirent *e; (e = readdir(d)) && n < CPU_TIDS;) {
        int tid = atoi(e->d_name); if (tid <= 0) continue;
        char p[64], b[512]; snprintf(p, sizeof p, "/proc/self/task/%d/stat", tid);
        FILE *f = fopen(p, "r"); if (!f) continue;
        size_t k = fread(b, 1, sizeof b - 1, f); fclose(f); b[k] = 0;
        char *o = strchr(b, '('), *c = strrchr(b, ')'); if (!o || !c) continue;
        char name[20]; size_t nl = (size_t)(c - o - 1) < sizeof name - 1 ? (size_t)(c - o - 1) : sizeof name - 1; memcpy(name, o + 1, nl); name[nl] = 0;
        unsigned long ut = 0, st = 0;   // fields 14 and 15, counted after the name: state is field 3
        if (sscanf(c + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st) != 2) continue;
        uint64_t ticks = (uint64_t)ut + st, was = 0;
        for (int i = 0; i < g_ncpu; i++) if (g_cpu[i].tid == tid) { was = g_cpu[i].ticks; break; }
        uint64_t dt = ticks > was ? ticks - was : 0;
        cur[n].tid = tid; cur[n].ticks = ticks; n++; threads++; total += dt;
        for (int i = 0; i < 6; i++) if (dt > top[i].dt) { memmove(&top[i + 1], &top[i], (5 - i) * sizeof top[0]); snprintf(top[i].name, sizeof top[i].name, "%s", name); top[i].dt = dt; break; }
    }
    closedir(d);
    double wall = g_cpu_at ? (now - g_cpu_at) / 1e9 : 0;
    char tl[512]; size_t tlen = 0; tl[0] = 0;
    for (int i = 0; i < 6 && top[i].dt; i++) tlen += (size_t)snprintf(tl + tlen, sizeof tl - tlen, "%s'%s' %.2f s", i ? ", " : "", top[i].name, (double)top[i].dt / hz);
    if (g_cpu_at) LOGQ(perf, "[lifecycle] %s: threads' CPU since the last pause or resume %.2f s in %.1f s (%d threads)%s%s", what, (double)total / hz, wall, threads, tlen ? "; busiest: " : "", tl);
    else LOGQ(perf, "[lifecycle] %s: threads' CPU since the process started %.2f s (%d threads)%s%s", what, (double)total / hz, threads, tlen ? "; busiest: " : "", tl);   // the first line: no earlier reading
    memcpy(g_cpu, cur, (size_t)n * sizeof cur[0]); g_ncpu = n; g_cpu_at = now;
}
// Suspending waits for the submit or present under way and for the GPU, and saves the pipeline cache: seconds on a busy phone. The events come on the app's UI thread, which Android
// reports as not responding after 5 s, so a thread of its own does the work and the UI thread waits g_lc_ui_ms for it at most (as nxhost_set_window does). The events only say
// what is wanted: a return before the suspend is through is seen when it ends, and undone then.
static int g_lc_ui_ms = 2000;
static int g_lc_busy, g_lc_up; static const char *g_lc_why; static pthread_cond_t g_lc_cv = PTHREAD_COND_INITIALIZER;
static int susp_want(void) { return !g_ending && (g_bg || g_pause); }
static void suspend_step(void) {   // g_lc_mu held, let go while the graphics drain
    int on = g_susp = susp_want(); const char *why = g_lc_why;
    if (!on) {
        cpu_line(why);
        crash_watch_hold(0); dm_guest_suspend(0); dm_gfx_suspend(0); guest_clock_freeze_for(1, 0); audio_apply(); dm_focus_set(2);
        if (g_resumed) dm_focus_set(1);
        return;
    }
    g_lc_busy = 1;
    dm_focus_set(2); dm_focus_set(3); audio_apply(); guest_clock_freeze_for(1, 1);
    pthread_mutex_unlock(&g_lc_mu);
    dm_gfx_suspend(1); dm_guest_suspend(1); crash_watch_hold(1);
    cpu_line(why);
    pthread_mutex_lock(&g_lc_mu);
    g_lc_busy = 0; pthread_cond_broadcast(&g_lc_cv);
}
static void *suspend_thread(void *u) {
    (void)u; pthread_mutex_lock(&g_lc_mu);
    for (;;) {
        while (susp_want() == g_susp) pthread_cond_wait(&g_lc_cv, &g_lc_mu);
        suspend_step(); pthread_cond_broadcast(&g_lc_cv);
    }
    return NULL;
}
static int ui_thread(void) {
#ifdef __APPLE__
    return pthread_main_np();
#else
    return gettid() == getpid();
#endif
}
static void suspend_apply(const char *why) {   // g_lc_mu held
    g_lc_why = why;
    if (!g_lc_up) { pthread_t t; if (!pthread_create(&t, NULL, suspend_thread, NULL)) { pthread_detach(t); g_lc_up = 1; } }
    if (!g_lc_up) { if (susp_want() != g_susp) suspend_step(); return; }
    pthread_cond_broadcast(&g_lc_cv);
    int ui = ui_thread();
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += g_lc_ui_ms / 1000; dl.tv_nsec += g_lc_ui_ms % 1000 * 1000000l; if (dl.tv_nsec >= 1000000000l) { dl.tv_sec++; dl.tv_nsec -= 1000000000l; }
    while (g_lc_busy || susp_want() != g_susp) {
        if (!ui) pthread_cond_wait(&g_lc_cv, &g_lc_mu);
        else if (pthread_cond_timedwait(&g_lc_cv, &g_lc_mu, &dl)) { LOG("[lifecycle] %s: the graphics take longer than %d ms to stop; it goes on without the app's UI thread", why, g_lc_ui_ms); return; }
    }
}
void nxhost_audio_interrupt(bool on) {
    pthread_mutex_lock(&g_lc_mu);
    if (g_intr != on) { g_intr = on; LOGQ(audio, "audio: %s", on ? "focus lost (interruption)" : "focus back"); audio_apply(); dm_haptics_suspend(DM_HAPTICS_INTERRUPTED, on); }
    pthread_mutex_unlock(&g_lc_mu);
}
void nxhost_audio_route_changed(void) { LOGQ(audio, "audio: the output device changed; opening the streams again"); dm_audio_reset(); }
void nxhost_audio_volume(float gain) { dm_audio_set_volume(gain); }
void nxhost_lifecycle(int ev) {
    if (ev == 6) {   // Stop can arrive while a suspend is draining graphics.
        extern void vka_pso_clean_exit(void), vka_sup_report(void), vka_atlas_report(void);
        vka_pso_clean_exit();
        vka_sup_report();
        vka_atlas_report();
        return;
    }
    if (ev == 7) {   // the player's Stop, or the game swiped out of Recents: a game inside an exit request section runs on until it has finished (15 s, as the console waits)
        if (!dm_exit_section()) return;
        pthread_mutex_lock(&g_lc_mu); g_pause = 0; g_ending = 1; suspend_apply("exit request"); audio_apply(); pthread_mutex_unlock(&g_lc_mu);
        dm_exit_request(15000);
        pthread_mutex_lock(&g_lc_mu); g_ending = 0; suspend_apply("exit request over"); pthread_mutex_unlock(&g_lc_mu);   // in the background it stops again, which saves the pipeline cache
        return;
    }
    pthread_mutex_lock(&g_lc_mu);
    switch (ev) {
    case 0: g_resumed = 0; nxin_release(); if (!g_susp) dm_focus_set(2); dm_haptics_suspend(DM_HAPTICS_INACTIVE, 1); break;   // onPause
    case 1: g_bg = 1; if (g_ending) audio_apply(); suspend_apply(g_pause ? "background (paused)" : "background"); break;                                    // onStop
    case 2: g_bg = 0; suspend_apply("foreground"); if (g_pause) LOGQ(launch, "[lifecycle] foreground, paused: the game waits for a tap"); break;   // onStart
    case 3: g_resumed = 1; dm_haptics_suspend(DM_HAPTICS_INACTIVE, 0); if (!g_susp) dm_focus_set(1); break;                     // onResume
    case 4: if (!g_pause) { g_pause = 1; nxin_release(); suspend_apply("paused"); } break;                                   // Pause (the in-game panel, or the return)
    case 5: if (g_pause) { g_pause = 0; suspend_apply("continued"); } break;                                                    // the tap that continues
    default: LOG("[RED] nxhost_lifecycle: unknown event %d", ev);
    }
    pthread_mutex_unlock(&g_lc_mu);
}
int nxhost_paused(void) {
    pthread_mutex_lock(&g_lc_mu); int p = g_pause; pthread_mutex_unlock(&g_lc_mu);
    return p;
}

// Which decoders the phone has, for a bring-up log (input_android.h): created and deleted at once
void nxhost_codecs_log(void) {
    static const char *types[] = {"video/avc", "video/hevc", "video/x-vnd.on2.vp8", "video/x-vnd.on2.vp9", "video/av01", "audio/mp4a-latm"};
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        AMediaCodec *c = AMediaCodec_createDecoderByType(types[i]); char *name = NULL;
        if (c) AMediaCodec_getName(c, &name);
        LOG("codecs: %-20s %s", types[i], c ? (name ? name : "(unnamed)") : "none");
        if (c) { if (name) AMediaCodec_releaseName(c, name); AMediaCodec_delete(c); }
    }
}

// ---- Frame rate cap ----
void dm_fps_target_set(int t, const char *src); int dm_fps_target(void); int dm_fps_lock_rates(void); int dm_fps_lock_pending(void); int nxhost_fps_limit_get(void);
void nxhost_fps_cap_set(int fps) { dm_fps_target_set(fps, "the launcher's in-game panel"); }
int nxhost_fps_cap_status(char *buf, int n) {
    int loaded = dm_main_build()[0] != 0 && !dm_fps_lock_pending(), cap = dm_fps_target(), rates = loaded ? dm_fps_lock_rates() : 0;   // the limiters are looked for once, so only after main (and any fps_half_draw NRO) is loaded
    // the fourth: the rate the frame limit holds (hle_fpslock.c nxhost_fps_limit_get; a frame-step game holds 60, 30 or 20 only, so 45 and 40 run at 30), 0 = none
    if (buf && n > 0) snprintf(buf, (size_t)n, "%d %d %d %d", cap, rates, loaded ? nvn_game_fps() : 0, loaded ? nxhost_fps_limit_get() : 0);
    return cap;
}
