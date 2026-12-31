// What the tests that link hle_nvn.c and hle_bigstack.c without the host need of it: weak definitions, so a test that defines its own keeps it
#include "base/dm.h"
#include <time.h>

__attribute__((weak)) uint64_t g_t0_ns;   // process start time (host main.c), read by hle_nvn's per-frame timing
__attribute__((weak)) _Atomic uint64_t dm_present_ns;   // when the last present was made, for DM_HITCH_DUMP (hle_thread.c)
__attribute__((weak)) int dm_guest_as_contains(uintptr_t address) { (void)address; return 0; }   // no guest address space (hle_bigstack.c)
__attribute__((weak)) uint64_t dm_guest_unmapped(uintptr_t address, size_t size) { (void)address; (void)size; return 0; }   // host addresses are outside the guest mapping
__attribute__((weak)) void dm_vi_frame_queued(uint64_t frame) { (void)frame; }   // no VI frame history
__attribute__((weak)) int nxhost_fps_limit_get(void) { return 0; }   // no host frame limiter
__attribute__((weak)) int dm_fps_hold60(void) { return 0; }
__attribute__((weak)) uint64_t guest_ns(void) { return now_ns(); }
__attribute__((weak)) int dm_detclock_enabled(void) { return 0; }
__attribute__((weak)) void dm_guest_frame_tick(void) {}
__attribute__((weak)) int front_screen_max_fps(void) { return 0; }
__attribute__((weak)) void dm_perf_time_constraint(uint64_t period_ns, uint64_t comp_ns) { (void)period_ns; (void)comp_ns; }

__attribute__((weak)) module_t *g_mod;
__attribute__((weak)) int g_nmod;
__attribute__((weak)) module_t *module_of(const void *p) { (void)p; return NULL; }
__attribute__((weak)) void svc_thread_dump(void) {}
