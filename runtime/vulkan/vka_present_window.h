// The UI publishes surfaces. The present thread takes one under the ticket mutex,
// builds or releases its swapchain without that mutex, then acknowledges the change.
#pragma once

static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pcv = PTHREAD_COND_INITIALIZER;
static ANativeWindow *g_win_new;
static uint64_t g_win_gen, g_win_ack;
static int g_win_held;   // includes a window in the middle of swapchain creation

// Both diagnostic writes can wait for stderr or storage. Never hold up a
// surface callback, particularly one that has already waited for the driver.
static void window_note(void *address) {
    VLOGQ(present, "window %p%s", address, address ? "" : " (none: presents are dropped)");
}

static void window_late(void *unused) {
    (void)unused;
    VRED("the present thread did not let the window go within 2 s");
    window_note(NULL);
}

static void window_publish(ANativeWindow *w) {
    uint64_t end = w ? 0 : plat_clock_ns(CLOCK_MONOTONIC) + 2000000000ull;
    if (w) ANativeWindow_acquire(w);
    pthread_mutex_lock(&g_pmu);
    ANativeWindow *pending = g_win_new;
    g_win_new = w;
    uint64_t gen = ++g_win_gen;
    pthread_cond_broadcast(&g_pcv);
    int late = 0;
    while (!w && g_win_held && g_win_ack < gen) {
        uint64_t now = plat_clock_ns(CLOCK_MONOTONIC);
        if (now >= end) { late = 1; break; }
        uint64_t left = end - now;
        struct timespec rel = {(time_t)(left / 1000000000ull), (long)(left % 1000000000ull)};
        if (plat_cond_timedwait_rel(&g_pcv, &g_pmu, &rel)) { late = g_win_held && g_win_ack < gen; break; }
    }
    pthread_mutex_unlock(&g_pmu);
    if (pending) ANativeWindow_release(pending);   // never taken by the present thread
    if (late) plat_after_ns(0, window_late, NULL);
    else if (LOG_ON(present)) plat_after_ns(0, window_note, w);
}
