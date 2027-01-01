#pragma once
#define DRAW_STOP 0

// Stable site numbers in the counted-skip log are the original draw_body line numbers.
#define DRAW_COUNT_AS(site, why, c, stages) do { unsigned why_ = (why); enum { skip_dispatch = 0 }; COUNT_SKIP_BASE(why_); \
    rtl_update(); if (g_rtl_skips) rtl_counted_skip(why_, c, site, stages, x->rt, x->has_rt, x->sc, x->has_sc, x->dw, x->di); } while (0)
#define DRAW_COUNT_SKIP(site, why) DRAW_COUNT_AS(site, why, VKS_N, x->sh)
#define DRAW_SKIP_AS(site, why, c, ...) do { DRAW_COUNT_AS(site, why, c, x->sh); static _Atomic int n_; if (atomic_fetch_add(&n_, 1) < 4) VRED(__VA_ARGS__); return DRAW_STOP; } while (0)
#define DRAW_SKIPD(site, c, ...) do { g_skip_dev[c]++; DRAW_SKIP_AS(site, VKS_OTHER, c, __VA_ARGS__); } while (0)
#define DRAW_SKIP(site, ...) DRAW_SKIP_AS(site, VKS_OTHER, VKS_N, __VA_ARGS__)
#define DRAW_SKIP_WHY(site, why, ...) DRAW_SKIP_AS(site, why, VKS_N, __VA_ARGS__)
#define DRAW_SKIP_VERTEX(site, v, f) DRAW_SKIP_WHY(site, VKS_UNBOUND, \
    "draw with no vertex shader bound: skipped (vertex program %llu, %u slots, keys %#x, fragment program %llu)", \
    (unsigned long long)((v) ? (v)->serial : 0), (v) ? (v)->nstage : 0u, vertex_key_mask(v), \
    (unsigned long long)((f) ? (f)->serial : 0))

#define DRAW_BAD(site, bad) do { DRAW_COUNT_SKIP(site, ((bad) & VKA_BAD_MISSING) ? VKS_ABSENT : VKS_REFUSED); SKIP_COUNT(bad); } while (0)
#define DRAW_NO_PIPELINE(site, wait) do { DRAW_COUNT_SKIP(site, (wait) ? VKS_COMPILING : VKS_NO_PIPELINE); if (vks_pipeline_counts(wait)) g_skip_dev[VKS_PIPELINE]++; } while (0)
