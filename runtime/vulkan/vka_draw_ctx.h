// Shared only by the steps of one draw. Each step initializes its own results.
// A nested prepass gets a separate context. Replay caches live across draws.
#pragma once
#include "vka_draw_parts.h"
#include "vka_draw_skip.h"

typedef struct { vka_dstate *d; color_st color; blend_st blend[8]; float bc[4]; } tint_save;

typedef struct {
    vka_dstate *d;
    const p_set_rt *rt;
    const p_scissor *sc;
    int has_rt, has_sc;
    const p_draw *dw, *dw0;
    const p_draw_idx *di, *di0;   // dw0 and di0 always name the game's records for the later list
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    p_draw even_dw;
    p_draw_idx even_di;
#endif
    vka_shader *sh[VKA_NSTAGE];
    memu_ent *memu_e;
    int mesh, eq_relax, capture;
    vka_tf_indices *tf_indices;
    int prim, expand, cuts, recut, culled;
    VkPrimitiveTopology topo;
    uint32_t compact_list;
    uint64_t ind, mdi;
    uint32_t mdi_n, mdi_st, mdi_step;
    mdi_source src;
    tint_save tint;
} draw_ctx;

extern int g_pt_ph, g_sub_drawn;
#define PT(i) do { if (g_prof) { uint64_t t_ = cntvct(); if ((i) > 0 && g_pt_ph == (i) - 1) g_prof_t[(i) > 0 ? (i) - 1 : 0] += t_ - g_prof_last; g_prof_last = t_; g_pt_ph = (i); } } while (0)

int draw_start(draw_ctx *x);
int draw_mesh_stages(draw_ctx *x);
int draw_vertex_stages(draw_ctx *x);
int draw_primitive(draw_ctx *x);
int draw_source(draw_ctx *x);
void tint_restore(tint_save *t);
uint32_t *read_indices(uint64_t addr, int itype, uint32_t count);
int draw_fast_join(draw_ctx *x);
