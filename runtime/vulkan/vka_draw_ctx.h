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
    vka_layout lay;
    uint32_t *prepared_indices;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    vka_span gathered_index;
    geometry_epoch index_epoch;
#endif
    lighting_snapshot lighting;
    const vka_shader *last_vp, *fs;
    VkPipeline p;
    uint32_t mask_state;

    int icand, same_mask, ijoin, istart;
    VkBuffer i_ib;
    VkDeviceSize i_io;
    VkIndexType i_it;
    int64_t i_d;
    vka_span i_ta, i_aa;

    int hd, restart, indexed_capture;
    VkRect2D scr, parts[4];
    unsigned part_count;
    vka_span rc, rc_args;
    uint32_t emitted, inst, binst;

    // Only the prefix through the last field used by the pipeline lookup is cleared.
    vka_gkey k;
} draw_ctx;

#pragma GCC visibility push(hidden)
extern int g_pt_ph, g_sub_drawn;
#define PT(i) do { if (g_prof) { uint64_t t_ = cntvct(); if ((i) > 0 && g_pt_ph == (i) - 1) g_prof_t[(i) > 0 ? (i) - 1 : 0] += t_ - g_prof_last; g_prof_last = t_; g_pt_ph = (i); } } while (0)

int draw_prepare(draw_ctx *x);
void tint_restore(tint_save *t);
uint32_t *read_indices(uint64_t addr, int itype, uint32_t count);
int draw_fast_join(draw_ctx *x);
int draw_inputs(draw_ctx *x);
int draw_open_pass(draw_ctx *x);
int draw_images(draw_ctx *x);
int draw_pipeline(draw_ctx *x);
int draw_bind(draw_ctx *x);
int draw_dynamic(draw_ctx *x);
void draw_log_targets(draw_ctx *x);
void draw_commands(draw_ctx *x);
void draw_index_reset(void);
int draw_join_or_fallback(draw_ctx *x);
void draw_run_first(draw_ctx *x);
void draw_run_remember(draw_ctx *x);
uint32_t draw_used_streams(void);
void draw_probe(draw_ctx *x, uint64_t tstats);
void grid_draw_note(const vka_dstate *d, vka_shader *const *sh, const vka_gkey *k,
                           const p_draw *dw, const p_draw_idx *di, int emitted, const char *op);
// The dynamic state the command buffer holds: each draw sets only what changed (the draw path set some 25 states a draw). Valid from the first draw of a submission until
// something else binds a graphics pipeline with static state (the masked stencil clear: vka_dyn_invalidate) or the submission ends; every graphics pipeline of the draws has
// the same dynamic states (vka_pso.c), so binding one keeps them, except a mesh pipeline, which has no topology or primitive restart (vka_draw resets DY.topo / DY.pr after one)
extern struct draw_dynamic_state { int valid; VkPipeline pipe; VkViewport vp; VkRect2D sc; uint32_t mask_state, cull, ff, topo, dt, dw, dc, dbt, stt, dbe, rd, pr, sop[8], smask[6]; float db[3], bc[4], dbb[2], line_width; uint32_t coarse; } DY;

extern int g_vin_skip, g_inst_on;
int inst_device_ok(void);
extern uint64_t g_vin_kept, g_vin_built, g_vb_kept, g_vb_bound;
extern uint64_t g_inst_runs, g_inst_joined, g_inst_falls, g_inst_fast;
#if !defined(DM_VK_GEOM_TRIAL) || !DM_VK_GEOM_TRIAL
void draw_static_inputs(draw_ctx *x);
#endif
#pragma GCC visibility pop
