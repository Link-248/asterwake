// DM_VK_CHUNK_IDLE: when a submission being recorded is cut early because the GPU has run out of work (vka_exec.c chunk_check). Pure decisions, host-tested (t_android_chunk.c)
#ifndef VKA_CHUNK_H
#define VKA_CHUNK_H
#include <stdint.h>
enum { VKCHUNK_KEEP = 8 };   // parts an idle cut leaves for DM_VK_CHUNK and DM_VK_CHUNK_PASS, which bound how long a part gets
// Worth asking the GPU: n draws are in the part in progress, and enough of the submission's parts are left
static inline int vkchunk_ask(int n, uint64_t in, unsigned used, unsigned cap) { return n > 0 && in >= (uint64_t)n && used + VKCHUNK_KEEP < cap; }
// The bottom timestamp of the newest part handed over says the GPU is past it. prev: what the query held after the slot's previous use; the submission's own reset may not
// have run yet, and the query then still reads as ready with that value
static inline int vkchunk_past(int ready, uint64_t t, uint64_t prev) { return ready && t != prev; }
// TBDR mid-pass split footprint cap (DM_VK_CHUNK_PASS_MB, live, default 0 = uncapped):
// when > 0, never split an open render pass mid-pass when its active attachment footprint exceeds the cap.
static inline int vkchunk_pass_fits(uint64_t footprint_bytes, int cap_mb) {
    if (cap_mb <= 0) return 1;
    uint64_t limit = (uint64_t)cap_mb << 20;
    return footprint_bytes <= limit;
}
// Mid-pass split decision (DM_VK_CHUNK_PASS): never split an open pass while the GPU is still busy
// (adds zero overlap and wastes GMEM load/store bandwidth + binning/LRZ restarts), and never split
// a pass whose attachment footprint exceeds DM_VK_CHUNK_PASS_MB even when idle.
static inline int vkchunk_pass_ok(int cp, uint64_t in, int gpu_idle, uint64_t footprint_bytes, int cap_mb) {
    return cp > 0 && in >= (uint64_t)cp && vkchunk_pass_fits(footprint_bytes, cap_mb) && gpu_idle;
}
#endif
