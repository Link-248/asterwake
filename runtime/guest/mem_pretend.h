// DM_MEM_PRETEND_MB: a test on a larger device. Reduce the total and subtract the difference from free RAM unless another process already holds it.
// Only what the host itself reads from /proc/meminfo changes: Android keeps its memory, closes nothing earlier, and the app's own screens and start settings see the real device
#ifndef MEM_PRETEND_H
#define MEM_PRETEND_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define MEM_PRETEND_LEAST (UINT64_C(64) << 20)   // never 0: that means "not known"
static inline void mem_pretend_to(uint64_t want, uint64_t *total, uint64_t *avail) {   // bytes; want 0 or no less than the device has, or a device not known: nothing changes
    if (!want || !*total || want >= *total) return;
    uint64_t less = *total - want;
    *total = want;
    if (avail && *avail) *avail = *avail > less + MEM_PRETEND_LEAST ? *avail - less : MEM_PRETEND_LEAST;
}
static inline uint64_t mem_pretend_limit(int *held) {
    static _Atomic int64_t mb = -1;
    static _Atomic int pinned;
    int64_t v = mb;
    if (v < 0) {
        const char *e = getenv("DM_MEM_PRETEND_MB");
        char *end = NULL;
        v = e ? strtoll(e, &end, 10) : 0;
        pinned = end && !strcmp(end, ",held");
        mb = v = v > 0 && (uint64_t)v <= (UINT64_MAX >> 20) ? v : 0;
    }
    if (held) *held = pinned;
    return (uint64_t)v << 20;
}
static inline void mem_pretend(uint64_t *total, uint64_t *avail) {
    int held;
    uint64_t want = mem_pretend_limit(&held);
    // With a separate process holding the difference, MemAvailable already reflects it.
    mem_pretend_to(want, total, held ? NULL : avail);
}
#endif
