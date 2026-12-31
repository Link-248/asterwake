// DM_VK_IND_PEEK=5 (vka_draw.c): what each indirect draw really drew, kept for the last frames by the draw's place in the frame, to name one that lost records for a single frame
#pragma once
#include <stdint.h>
enum { IW_DRAWS = 1024, IW_FRAMES = 4, IW_RECS = 64 };
typedef struct { uint64_t key, frame, sum; uint32_t count; } iw_val;   // key: the draw's shaders; count: records drawn; sum: their indices or vertices times instances
// The records as the GPU read them: args in steps of `step` words, at most n of them
static inline iw_val iw_sum(uint64_t key, uint64_t frame, const uint32_t *w, unsigned step, uint32_t count, uint32_t n) {
    iw_val v = {key, frame, 0, count};
    for (uint32_t i = 0; i < count && i < n; i++) v.sum += (uint64_t)w[i * step] * w[i * step + 1];
    return v;
}
// Notes a draw. 1: the frame before drew less than both its neighbours, at the same place with the same shaders (*was, *low: the two frames before)
static inline int iw_put(iw_val (*t)[IW_DRAWS], unsigned pos, iw_val v, iw_val *was, iw_val *low) {
    if (pos >= IW_DRAWS) return 0;
    t[v.frame % IW_FRAMES][pos] = v;
    if (v.frame < 2) return 0;
    *was = t[(v.frame - 2) % IW_FRAMES][pos]; *low = t[(v.frame - 1) % IW_FRAMES][pos];
    if (was->frame != v.frame - 2 || low->frame != v.frame - 1 || was->key != v.key || low->key != v.key) return 0;
    return (low->count < was->count && low->count < v.count) || (low->sum < was->sum && low->sum < v.sum);
}
