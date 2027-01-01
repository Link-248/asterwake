// The guest's protected exit and message queue run in t_android_joypair and t_oe.
#include <assert.h>
#include <stdint.h>
void plat_on_signal(int sig, void (*fn)(void *), void *ctx);
static int watchdog, written, request;
int expect_exit;
static void plat_after_ns(uint64_t ns, void (*fn)(void *), void *ctx) {
    watchdog = ns == 1500000000;
}
#include "shell/hle_lifecycle.c"
void hlecount_flush(void) {}
void dm_rec_finish(void) {}
void dm_cheats_exit(void) { assert(watchdog && !request); written = 1; }
void nxhost_lifecycle(int event) { assert(written && event == 7 && !request); request++; }
void dm_audio_suspend(int on) { assert(on && written && request == expect_exit); }
void dm_gfx_suspend(int on) { assert(on); }
void vka_atlas_report(void) {}
void vka_pso_clean_exit(void) {}
