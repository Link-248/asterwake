// The game's pace follows the panel (DM_PRESENT_LINK, live, on; 0 = a clock of the host's own, as before).
// AcquireTexture waits for the next vsync, and goes on at once when one has already passed. On a clock of its own the game ran at 60.00 Hz while a panel that calls itself 60 Hz
// showed 59.75 (AYN Thor): every four seconds one more frame waited in the swapchain, until all of its images did, and each frame of a game that holds 60 fps reached the screen
// 75 to 111 ms after its last submission (five to seven refreshes; games below 60 fps: 26 ms). The player felt it as late controls. One frame a vsync does not add to the line;
// what a loading screen or a slow GPU frame left in it goes one frame at a time: the game sits out one vsync while the screen shows the next in line (vka_tick_skip).
// The vsyncs are reckoned from the shown times of VK_GOOGLE_display_timing, not taken from AChoreographer: on the Thor the system's own vsync is a 60.00 Hz timer as well
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_tick.h"
#include "gpu/nvn_mtl.h"
#include <errno.h>
#include <pthread.h>

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static vka_tick g_t; static int g_skip;
uint64_t now_ns(void);
int vka_present_generates(void);   // vka_present.c: frame generation is on

void vka_tick_note(uint64_t shown_ns, uint64_t refresh_ns) { pthread_mutex_lock(&g_mu); vka_tick_shown(&g_t, (int64_t)shown_ns, (double)refresh_ns / 1e6); pthread_mutex_unlock(&g_mu); }
void vka_tick_skip(void) { pthread_mutex_lock(&g_mu); g_skip = 1; pthread_mutex_unlock(&g_mu); }
int mtl_link_active(void) {
    if (VKA_ENV("DM_PRESENT_LINK", 1) <= 0 || vka_present_generates()) return 0;   // (generated frames have a pace of their own, vka_framegen.c)
    pthread_mutex_lock(&g_mu); int on = vka_tick_known(&g_t); double ms = g_t.ms; pthread_mutex_unlock(&g_mu);
    static _Atomic int told; if (on && !atomic_exchange(&told, 1)) VLOG("present link: the game's frames follow the panel's vsyncs, %.2f Hz (DM_PRESENT_LINK=0: the host's own 60 Hz)", 1000 / ms);
    return on;
}
static int wait_vsync(uint64_t *last, int steps, int skip) {
    if (!mtl_link_active()) return 0;
    pthread_mutex_lock(&g_mu); if (skip) { steps += g_skip; g_skip = 0; } int64_t now = (int64_t)now_ns(), at = vka_tick_next(&g_t, last, steps, now); pthread_mutex_unlock(&g_mu);
    struct timespec ts = {(time_t)(at / 1000000000), (long)(at % 1000000000)};
    if (at > now) while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
    return 1;
}
int mtl_link_wait_tick(int vsyncs, uint64_t timeout_ns) { (void)timeout_ns; static uint64_t started; return wait_vsync(&started, vsyncs < 1 ? 1 : vsyncs, 1); }
int mtl_link_wait_vsync(uint64_t *seen, uint64_t timeout_ns) { (void)timeout_ns; return wait_vsync(seen, 1, 0); }   // vi::GetDisplayVsyncEvent (hle_sdk16.c)
#endif
