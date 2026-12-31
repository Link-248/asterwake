// Host lifecycle: graceful exit (SIGTERM).
// Pause audio, suspend graphics (wait for in-flight NVN calls to end and drain GPU work), then _exit(0); a 1.5 s fallback goes straight to _exit(0).
// The default action also exits in about 0.08 s (exit code 143); the value of this function is stopping background threads in order and exit code 0.
#include "guest/hle.h"
#ifdef __ANDROID__
#include "launcher.h"
#endif
#include <stdatomic.h>
#include <signal.h>
#include <unistd.h>
void hlecount_flush(void); void dm_rec_finish(void);
static void shutdown_late(void *unused) { (void)unused; LOG("[RED] graceful exit not done in 1.5 seconds, exiting at once"); _exit(0); }
static void on_sigterm(void *unused) {
    (void)unused;
#ifdef __ANDROID__
    extern void vka_pso_clean_exit(void) __attribute__((weak));
    if (vka_pso_clean_exit) vka_pso_clean_exit();
#endif
    dm_host_shutdown("SIGTERM", 0);
}
void dm_host_shutdown(const char *why, int request_exit) {
    static _Atomic int once; if (atomic_exchange(&once, 1)) return;
    uint64_t t0 = now_ns(); LOG("received %s: graceful exit", why);
    plat_after_ns(1500000000ull, shutdown_late, NULL);
    hlecount_flush();                               // DM_HLECOUNT: _exit does not run atexit, write a copy here
    dm_rec_finish();                                // DM_REC: the held state and the buffered steps (hid_record.c)
    dm_cheats_exit();                               // the cheats' saved states land (atexit does not run either)
#ifdef __ANDROID__
    // After device loss the guest can still finish a protected save. Use Stop's
    // exit request while it can run, under the same watchdog as the drain, so
    // after what must be on disk before that fires.
    if (request_exit) nxhost_lifecycle(7);
#else
    (void)request_exit;
#endif
    dm_audio_suspend(1);
    dm_gfx_suspend(1);
#ifdef __ANDROID__
    extern void vka_atlas_report(void) __attribute__((weak));
    if (vka_atlas_report) vka_atlas_report();
#endif
    LOG("graceful exit done (%.3f s)", (now_ns() - t0) / 1e9);
    _exit(0);
}
void dm_term_install(void) {
    plat_on_signal(SIGTERM, on_sigterm, NULL);      // the default action is not taken: the exit is wrapped up on an ordinary thread
}
