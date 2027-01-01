// Which draws may come late (DM_VK_PSO_ASYNC_BLEND, vka_pso.c gfx_obtain): a draw whose pipeline is new is skipped while a background thread makes it only when its
// absence can take nothing away from the rest of the picture. That is a draw that blends into every colour target it writes (the blend reads the target: a plain
// overwrite, ONE / ZERO or blending off, is opaque), writes no depth and no stencil, writes no memory, and is no mesh draw (compute dispatches never come here). Such
// a draw (a particle effect, a glow) only adds itself to what the others drew: missing for a few frames, the effect appears late the first time, and no surface, depth
// test or stencil mask of a later draw changes. Every other draw waits for its pipeline on the frame path. The blend comes from the pipeline's key (vka_gkey.att, which
// gfx_obtain sees); depth write, stencil and memory writes are dynamic state, known only at the draw (vka_drawstate.c): it fills vklb_draw before asking for the pipeline.
// Plain C, no Vulkan, so the unit test (runtime/tests/t_android_lateblend.c) feeds it states
#pragma once
#include <stdint.h>
#include "vka_gkey.h"

// Vulkan's values (VkBlendFactor, VkBlendOp, VkStencilOp, VkColorComponentFlagBits), spelled out so that this header needs no Vulkan header
enum { VKLB_F_ZERO = 0, VKLB_F_DST_COLOR = 4, VKLB_F_ONE_MINUS_DST_COLOR = 5, VKLB_F_DST_ALPHA = 8, VKLB_F_ONE_MINUS_DST_ALPHA = 9, VKLB_F_SRC_ALPHA_SATURATE = 14,
       VKLB_OP_MIN = 3, VKLB_OP_MAX = 4, VKLB_STENCIL_KEEP = 0, VKLB_RGB = 7, VKLB_A = 8 };

typedef struct {   // a draw's dynamic state that the pipeline key does not hold (vka_drawstate.c fills it at each draw)
    uint8_t depth_write;     // depth test and depth write on, with a depth attachment
    uint8_t stencil_write;   // vklb_stencil_writes
    uint8_t raster_discard;  // no fragment reaches the targets: what such a draw does is elsewhere (its vertex work)
    uint8_t mem_writes;      // a stage writes storage buffers, images or global memory (vka_drawbind.c draw_writes)
    uint8_t mesh;            // a task / mesh pipeline (made on the frame path, as with DM_VK_PSO_ASYNC)
} vklb_draw;

// One blend equation reads the target: a destination factor other than zero, a source factor made of the destination, or MIN / MAX (which take the target whatever the factors)
static inline int vklb_reads_dst(uint8_t src, uint8_t dst, uint8_t op) {
    return dst != VKLB_F_ZERO || op == VKLB_OP_MIN || op == VKLB_OP_MAX || src == VKLB_F_DST_COLOR || src == VKLB_F_ONE_MINUS_DST_COLOR || src == VKLB_F_DST_ALPHA
           || src == VKLB_F_ONE_MINUS_DST_ALPHA || src == VKLB_F_SRC_ALPHA_SATURATE;
}
// The stencil is written: the test is on (with a stencil attachment) and a face has a write mask and an operation other than KEEP (ops: fail, depth pass, depth fail
// of the front face, then of the back face, as VkStencilOp)
static inline int vklb_stencil_writes(int test, uint32_t wmask_front, uint32_t wmask_back, const uint8_t ops[6]) {
    if (!test) return 0;
    int f = wmask_front && (ops[0] != VKLB_STENCIL_KEEP || ops[1] != VKLB_STENCIL_KEEP || ops[2] != VKLB_STENCIL_KEEP);
    int b = wmask_back && (ops[3] != VKLB_STENCIL_KEEP || ops[4] != VKLB_STENCIL_KEEP || ops[5] != VKLB_STENCIL_KEEP);
    return f || b;
}
// Every colour target the pipeline writes (a format and a non-zero write mask) blends: the colour equation reads the target where red, green or blue is written, the
// alpha equation where alpha is. At least one target is written (a draw that writes nothing at all may be there for its query or its side effects), and no logic op
static inline int vklb_blend_ok(const vka_gkey *k) {
    if (k->logic_en) return 0;
    int n = k->ncolor < 8 ? k->ncolor : 8, written = 0;
    for (int i = 0; i < n; i++) {
        uint8_t m = k->att[i].mask;
        if (!k->cfmt[i] || !m) continue;
        written++;
        if (!k->att[i].en) return 0;
        if ((m & VKLB_RGB) && !vklb_reads_dst(k->att[i].src, k->att[i].dst, k->att[i].op)) return 0;
        if ((m & VKLB_A) && !vklb_reads_dst(k->att[i].srca, k->att[i].dsta, k->att[i].opa)) return 0;
    }
    return written > 0;
}
// The whole rule: 1 = the draw may be skipped while its pipeline is made in the background (the pass's own rule, vka_pso_redrawn, still applies on top), 0 = it waits
static inline int vklb_late_ok(const vka_gkey *k, const vklb_draw *d) {
    return !d->mesh && !d->depth_write && !d->stencil_write && !d->raster_discard && !d->mem_writes && vklb_blend_ok(k);
}
