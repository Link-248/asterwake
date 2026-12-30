// Replay-thread fast helpers (included by vka_draw.c):
// - vka_sub_env: hot VKA_ENV(...) switches latched once per submission (re-latched only when vka_env_gen changes).
// - vka_vin_pipeline_stale: preserves dynamic vertex input across graphics pipeline changes when V.vin_dyn is active.
// - vka_pool_bind_t: caches bindless set 1 (+ optional feedback set 2) per bind point & pipeline layout (Vulkan §14.2.2).
// - 4-entry MRU compute layout cache, 4-entry MRU compute PSO cache, and compute vkCmdBindPipeline redundancy filter.
// - Compute drv_seg memoization key helper (st == 5).
#pragma once

// ---------- Per-submission latched VKA_ENV flags ----------
typedef struct {
    uint32_t env_gen;
    int draw_env;           // DM_VK_DRAW (-1)
    int push_dedup;         // DM_VK_PUSH_DEDUP (1)
    int push_delta;         // DM_VK_PUSH_DELTA (Turnip ? 1 : 0)
    int drv_rows;           // DM_VK_DRV_ROWS (0)
    int dead_draws;         // DM_VK_DEAD_DRAWS (1)
    int vegetation;         // DM_VK_VEGETATION (1)
    int mdi_gpu;            // DM_VK_MDI_GPU (1)
    int rd_split;           // DM_VK_RD_SPLIT (0)
    int rd_touch;           // DM_VK_RD_TOUCH (0)
    int shader_stats;       // DM_VK_SHADER_STATS (0)
    int mesh_log;           // DM_VK_MESH_LOG (0)
    int corners;            // DM_VK_CORNERS (1)
    int ahead_group;        // DM_VK_AHEAD_GROUP (1)
    int dread_keep;         // DM_VK_DREAD_KEEP (1)
    int fout_retype;        // DM_VK_FOUT_RETYPE (1)
    int draw_later;         // DM_VK_DRAW_LATER (1)
    int xp_scissor;         // DM_VK_XP_SCISSOR (0)
    int xp_discard;         // DM_VK_XP_DISCARD (0)
    int xp_discard_w;       // DM_VK_XP_DISCARD_W (0)
    int coarse_surfaces;    // DM_VK_COARSE_SURFACES (0)
    int late_write;         // DM_VK_LATE_WRITE (0)
    int sb_watch;           // DM_VK_SB_WATCH (0)
    int pool_handles;       // DM_VK_POOL_HANDLES (1)
    int pool_handles_log;   // DM_VK_POOL_HANDLES_LOG (0)
    int ind_peek;           // DM_VK_IND_PEEK (0)
    int geom_miss;          // DM_VK_GEOMETRY_MISS (0)
    int img_retype;         // DM_VK_IMG_RETYPE (1)
    int skip_ndve;          // DM_VK_SKIP_NDVE (1)
    int cs_join;            // DM_VK_CS_JOIN (0)
    int dispatch_order;     // DM_VK_DISPATCH_ORDER (0)
    int dispatch_log;       // DM_VK_DISPATCH_LOG (0)
    int bind_log_all;       // DM_VK_BIND_LOG_ALL (0)
    int first_group;        // DM_VK_FIRST_GROUP (0)
    int ndsr;               // DM_VK_NDSR (4)
} vka_sub_env;

static vka_sub_env g_se = {
    .env_gen = UINT32_MAX,
    .draw_env = -1,
    .push_dedup = 1,
    .dead_draws = 1,
    .vegetation = 1,
    .mdi_gpu = 1,
    .corners = 1,
    .ahead_group = 1,
    .dread_keep = 1,
    .fout_retype = 1,
    .draw_later = 1,
    .pool_handles = 1,
    .img_retype = 1,
    .skip_ndve = 1,
    .ndsr = 4,
};

#define VKA_ENV_LATCH(field) (g_se.field)

// ---------- Compute layout & PSO 4-entry MRU caches ----------
enum { VKA_CS_CACHE_N = 4 };
typedef struct {
    const vka_shader *cs;
    vka_layout lay;
} vka_cs_lay_ent;
typedef struct {
    const vka_shader *cs;
    VkPipelineLayout layout;
    uint64_t um, sm;
    VkPipeline p;
    int typed;
} vka_cs_pso_ent;

static vka_cs_lay_ent g_cs_lay[VKA_CS_CACHE_N];
static vka_cs_pso_ent g_cs_pso[VKA_CS_CACHE_N];

// ---------- Bindless set 1 (+ optional feedback set 2) & compute pipeline bind state ----------
typedef struct {
    VkPipelineLayout layout;
    VkDescriptorSet s1, s2;
} vka_pool_bind_t;

static vka_pool_bind_t g_pool_bind[2];   // [0] graphics, [1] compute
static VkPipeline g_cs_bound_pipe;       // last compute pipeline bound on g_cb (VK_NULL_HANDLE = unknown)
static int g_in_dispatch;                // 1 while vka_dispatch calls bind_sets -> sets_push

static inline void vka_fast_dyn_invalidate(void) {
    g_pool_bind[0] = (vka_pool_bind_t){0};
    g_pool_bind[1] = (vka_pool_bind_t){0};
    g_cs_bound_pipe = VK_NULL_HANDLE;
}

static inline void vka_fast_compute_invalidate(void) {
    g_pool_bind[1] = (vka_pool_bind_t){0};
    g_cs_bound_pipe = VK_NULL_HANDLE;
}

// Called at entry to sets_push BEFORE push_same updates g_pd[c].n.
// External passes (vka_memu_draw.inc occ_build/memu_helper, vka_join.inc join_bind, instanced fallback)
// clear g_pd[c].n = 0; sets_push itself uses 1 (non-push) or >= 2 (push), so 0 reliably signals external disturbance.
static inline void vka_fast_sets_pre(int c, size_t pd_n) {
    if (pd_n == 0) {
        g_pool_bind[c] = (vka_pool_bind_t){0};
        if (c == 1) g_cs_bound_pipe = VK_NULL_HANDLE;
    } else if (c == 1 && !g_in_dispatch) {
        // memu_dispatch / memu_many call sets_push(COMPUTE) then bind their own compute pipeline directly.
        g_cs_bound_pipe = VK_NULL_HANDLE;
    }
}

// Called after set 0 is bound/pushed with `layout`: per Vulkan §14.2.2, binding set 0 with a different
// (incompatible) pipeline layout disturbs descriptor sets >= 1.
static inline void vka_fast_sets_bound0(int c, VkPipelineLayout layout) {
    if (g_pool_bind[c].layout != layout) g_pool_bind[c].layout = VK_NULL_HANDLE;
}

// Returns 1 when set 1 (+ optional set 2) must be emitted via vkCmdBindDescriptorSets, 0 when already bound.
static inline int vka_fast_bind_pool(int c, VkPipelineLayout layout, VkDescriptorSet s1, VkDescriptorSet s2, int dyn_filter) {
    if (dyn_filter && g_pool_bind[c].layout == layout && g_pool_bind[c].s1 == s1 && g_pool_bind[c].s2 == s2) return 0;
    g_pool_bind[c] = (vka_pool_bind_t){layout, s1, s2};
    return 1;
}

// Per Vulkan 1.3 (VK_EXT_vertex_input_dynamic_state): binding a graphics pipeline that includes
// VK_DYNAMIC_STATE_VERTEX_INPUT_EXT does NOT disturb dynamic vertex input or vertex buffer bindings.
// Only static-vin pipelines, mesh pipelines (no vertex input dynamic state), or DM_VK_DYN_FILTER=0 mark vin_stale.
static inline int vka_vin_pipeline_stale(int vin_dyn, int vin_static, int mesh, int dyn_filter) {
    return !vin_dyn || vin_static || mesh || !dyn_filter;
}

static inline void vka_sub_env_latch(void) {
    uint32_t gen = atomic_load_explicit(&vka_env_gen, memory_order_acquire);
    if (__builtin_expect(gen == g_se.env_gen, 1)) return;
    g_se.env_gen = gen;
    g_se.draw_env = VKA_ENV("DM_VK_DRAW", -1);
    if (g_se.draw_env > 0) g_se.draw_env = 1;
    g_se.push_dedup = VKA_ENV("DM_VK_PUSH_DEDUP", 1);
    g_se.push_delta = VKA_ENV("DM_VK_PUSH_DELTA", V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
    g_se.drv_rows = VKA_ENV("DM_VK_DRV_ROWS", 0);
    g_se.dead_draws = VKA_ENV("DM_VK_DEAD_DRAWS", 1);
    g_se.vegetation = VKA_ENV("DM_VK_VEGETATION", 1);
    g_se.mdi_gpu = VKA_ENV("DM_VK_MDI_GPU", 1);
    g_se.rd_split = VKA_ENV("DM_VK_RD_SPLIT", 0);
    g_se.rd_touch = VKA_ENV("DM_VK_RD_TOUCH", 0);
    g_se.shader_stats = VKA_ENV("DM_VK_SHADER_STATS", 0);
    g_se.mesh_log = VKA_ENV("DM_VK_MESH_LOG", 0);
    g_se.corners = VKA_ENV("DM_VK_CORNERS", 1);
    g_se.ahead_group = VKA_ENV("DM_VK_AHEAD_GROUP", 1);
    g_se.dread_keep = VKA_ENV("DM_VK_DREAD_KEEP", 1);
    g_se.fout_retype = VKA_ENV("DM_VK_FOUT_RETYPE", 1);
    g_se.draw_later = VKA_ENV("DM_VK_DRAW_LATER", 1);
    g_se.xp_scissor = VKA_ENV("DM_VK_XP_SCISSOR", 0);
    g_se.xp_discard = VKA_ENV("DM_VK_XP_DISCARD", 0);
    g_se.xp_discard_w = g_se.xp_discard ? VKA_ENV("DM_VK_XP_DISCARD_W", 0) : 0;
    g_se.coarse_surfaces = VKA_ENV("DM_VK_COARSE_SURFACES", 0);
    g_se.late_write = VKA_ENV("DM_VK_LATE_WRITE", 0);
    g_se.sb_watch = VKA_ENV("DM_VK_SB_WATCH", 0);
    g_se.pool_handles = VKA_ENV("DM_VK_POOL_HANDLES", 1);
    g_se.pool_handles_log = VKA_ENV("DM_VK_POOL_HANDLES_LOG", 0);
    g_se.ind_peek = VKA_ENV("DM_VK_IND_PEEK", 0);
    g_se.geom_miss = VKA_ENV("DM_VK_GEOMETRY_MISS", 0);
    g_se.img_retype = VKA_ENV("DM_VK_IMG_RETYPE", 1);
    g_se.skip_ndve = VKA_ENV("DM_VK_SKIP_NDVE", 1);
    g_se.cs_join = V.cs_join_can ? VKA_ENV("DM_VK_CS_JOIN", 0) : 0;
    g_se.dispatch_order = VKA_ENV("DM_VK_DISPATCH_ORDER", 0);
    g_se.dispatch_log = VKA_ENV("DM_VK_DISPATCH_LOG", 0);
    g_se.bind_log_all = VKA_ENV("DM_VK_BIND_LOG_ALL", 0);
    g_se.first_group = VKA_ENV("DM_VK_FIRST_GROUP", 0);
    g_se.ndsr = VKA_ENV("DM_VK_NDSR", 4);
    memset(g_cs_pso, 0, sizeof g_cs_pso);   // re-evaluate retype choices if DM_VK_IMG_RETYPE changed live
}

// Compute driver-segment memoization key (st == 5).
// Covers c0 (ssbo[5], ubo[5], accel[5], dispatch[0..2], nvn2), c2 (tex/samp/img[5], pool bases, compute_driver_tail), and push.
static inline void vka_drv_key_compute(const vka_dstate *d, int bi_, int pool, uint64_t k[4]) {
    if (bi_ == 0) {
        k[0] = d->s_ssbo[5];
        k[1] = (uint64_t)d->b.dispatch[0] | ((uint64_t)d->b.dispatch[1] << 32);
        k[2] = (uint64_t)d->b.dispatch[2] | ((uint64_t)(d->b.nvn2 != 0) << 32);
        k[3] = (uint64_t)d->b.accel_bound[5];
    } else if (bi_ == 1) {
        int has_tail = ((d->b.message_bound & (1u << 5)) | d->b.accel_bound[5]) != 0;
        k[0] = d->s_tex[5];
        k[1] = pool ? (uint64_t)(uint32_t)d->b.tex_base | ((uint64_t)(uint32_t)d->b.samp_base << 32) : 0;
        k[2] = (uint64_t)(pool != 0) | ((uint64_t)((d->b.message_bound >> 5) & 1u) << 1);
        k[3] = has_tail ? (uint64_t)(uintptr_t)d->cprog : 0;
    } else {
        k[0] = d->s_push;
        k[1] = k[2] = k[3] = 0;
    }
}

static inline int vka_cs_layout_cached(vka_shader *const sh[VKA_NSTAGE], vka_layout *out) {
    const vka_shader *cs = sh[5];
    if (__builtin_expect(g_cs_lay[0].cs == cs, 1)) { *out = g_cs_lay[0].lay; return 1; }
    for (int i = 1; i < VKA_CS_CACHE_N; i++) {
        if (g_cs_lay[i].cs == cs) {
            vka_cs_lay_ent hit = g_cs_lay[i];
            for (int j = i; j > 0; j--) g_cs_lay[j] = g_cs_lay[j - 1];
            g_cs_lay[0] = hit;
            *out = hit.lay;
            return 1;
        }
    }
    vka_layout lay;
    if (!vka_layout_of(sh, 1, &lay)) return 0;
    for (int j = VKA_CS_CACHE_N - 1; j > 0; j--) g_cs_lay[j] = g_cs_lay[j - 1];
    g_cs_lay[0] = (vka_cs_lay_ent){cs, lay};
    *out = lay;
    return 1;
}

static inline VkPipeline vka_cs_pipe_cached(vka_shader *cs, const vka_layout *lay, vka_res *r, int nr, int raw_typed, int *cs_typed_out) {
    uint64_t um = 0, sm = 0, fm = 0;
    *cs_typed_out = raw_typed;
    if (g_se.img_retype) {
        for (int i = 0; i < nr; i++) {
            if (!r[i].tid || r[i].binding >= 64 || (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) continue;
            int c;
            switch (r[i].desc) {
            case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
            case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
                c = r[i].elem ? 0 : vka_tex_id_class_rec(r[i].tid);
                break;
            case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
                if (!vka_tex_id_is_buffer(r[i].tid)) continue;
                c = vka_tex_id_class_rec(r[i].tid);
                break;
            default: continue;
            }
            uint64_t bit = 1ull << r[i].binding;
            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
        }
        uint64_t mixed = (um & sm) | ((um | sm) & fm);
        um &= ~mixed; sm &= ~mixed;
    }

    // Fast path: 4-entry MRU compute PSO cache (slot 0 checked first; avoids vka_pso.c:g_mu mutex).
    for (int i = 0; i < VKA_CS_CACHE_N; i++) {
        vka_cs_pso_ent *e = &g_cs_pso[i];
        if (e->p && e->cs == cs && e->layout == lay->layout && e->um == um && e->sm == sm) {
            VkPipeline p = e->p;
            int typed = e->typed;
            if (i > 0) {
                vka_cs_pso_ent hit = *e;
                for (int j = i; j > 0; j--) g_cs_pso[j] = g_cs_pso[j - 1];
                g_cs_pso[0] = hit;
            }
            if (typed) {
                for (int k = 0; k < nr; k++)
                    if ((r[k].what == VKA_R_IMG || r[k].what == VKA_R_TEX) && r[k].binding < 64 && (((um | sm) >> r[k].binding) & 1u))
                        r[k].dim |= ((um >> r[k].binding) & 1u) ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
                *cs_typed_out = 1;
            }
            return p;
        }
    }

    // Cache miss: resolve via vka_pso.c; never cache VK_NULL_HANDLE (pending compile or refused).
    if ((um | sm) && vka_shader_img_ok(cs, um, sm)) {
        VkPipeline q = vka_cs_pipeline_img(cs, lay, um, sm);
        if (q) {
            for (int k = 0; k < nr; k++)
                if ((r[k].what == VKA_R_IMG || r[k].what == VKA_R_TEX) && r[k].binding < 64 && (((um | sm) >> r[k].binding) & 1u))
                    r[k].dim |= ((um >> r[k].binding) & 1u) ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
            *cs_typed_out = 1;
            for (int j = VKA_CS_CACHE_N - 1; j > 0; j--) g_cs_pso[j] = g_cs_pso[j - 1];
            g_cs_pso[0] = (vka_cs_pso_ent){cs, lay->layout, um, sm, q, 1};
        }
        return q;
    }
    VkPipeline q = vka_cs_pipeline_frame(cs, lay);
    if (q) {
        for (int j = VKA_CS_CACHE_N - 1; j > 0; j--) g_cs_pso[j] = g_cs_pso[j - 1];
        g_cs_pso[0] = (vka_cs_pso_ent){cs, lay->layout, um, sm, q, 0};
    }
    return q;
}

static inline void vka_cs_bind_pipeline(VkPipeline p) {
    if (!g_dyn_filter || g_cs_bound_pipe != p) {
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
        g_cs_bound_pipe = p;
    }
}
