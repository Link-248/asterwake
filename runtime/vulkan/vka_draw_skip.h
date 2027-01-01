#pragma once

// A draw left out is counted and, with DM_VK_RT_LOG, told with the step and line that left it out.
#define DRAW_COUNT_AS(why, c, stages) do { unsigned why_ = (why); enum { skip_dispatch = 0 }; COUNT_SKIP_BASE(why_); \
    rtl_update(); if (g_rtl_skips) rtl_counted_skip(why_, c, __func__, __LINE__, stages, x->rt, x->has_rt, x->sc, x->has_sc, x->dw, x->di); } while (0)
#define DRAW_COUNT_SKIP(why) DRAW_COUNT_AS(why, VKS_N, x->sh)
#define DRAW_SKIP_AS(why, c, ...) do { DRAW_COUNT_AS(why, c, x->sh); static _Atomic int n_; if (atomic_fetch_add(&n_, 1) < 4) VRED(__VA_ARGS__); return 0; } while (0)
#define DRAW_SKIPD(c, ...) do { g_skip_dev[c]++; DRAW_SKIP_AS(VKS_OTHER, c, __VA_ARGS__); } while (0)
#define DRAW_SKIP(...) DRAW_SKIP_AS(VKS_OTHER, VKS_N, __VA_ARGS__)
#define DRAW_SKIP_WHY(why, ...) DRAW_SKIP_AS(why, VKS_N, __VA_ARGS__)
#define DRAW_SKIP_VERTEX(v, f) DRAW_SKIP_WHY(VKS_UNBOUND, \
    "draw with no vertex shader bound: skipped (vertex program %llu, %u slots, keys %#x, fragment program %llu)", \
    (unsigned long long)((v) ? (v)->serial : 0), (v) ? (v)->nstage : 0u, vertex_key_mask(v), \
    (unsigned long long)((f) ? (f)->serial : 0))

#define DRAW_BAD(bad) do { DRAW_COUNT_SKIP(((bad) & VKA_BAD_MISSING) ? VKS_ABSENT : VKS_REFUSED); SKIP_COUNT(bad); } while (0)
#define DRAW_NO_PIPELINE(wait) do { DRAW_COUNT_SKIP((wait) ? VKS_COMPILING : VKS_NO_PIPELINE); if (vks_pipeline_counts(wait)) g_skip_dev[VKS_PIPELINE]++; } while (0)
