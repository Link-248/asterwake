// Dirty-mask dynamic state tracking, sliced vertex-buffer binding memoization,
// index-buffer address memoization, and consecutive-draw PSO / descriptor fast-hit helpers.
// Vulkan-free so host unit tests and benchmarks can include this header directly.
#ifndef VKA_DSTATE_DIRTY_H
#define VKA_DSTATE_DIRTY_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Dynamic-state dirty groups tracked on vka_dstate.dirty.
enum {
    VKA_DF_VP         = 1u << 0,   // viewport, depth range, viewport swizzle
    VKA_DF_SC         = 1u << 1,   // scissor, exclusive scissor, rast_discard scissor switch
    VKA_DF_DEPTH      = 1u << 2,   // depth test, write, compare op, depth bounds
    VKA_DF_STENCIL    = 1u << 3,   // stencil test, ops, compare/write masks, reference
    VKA_DF_RAST       = 1u << 4,   // cull, front face, depth bias, rast_discard, line width
    VKA_DF_BLEND      = 1u << 5,   // blend constants
    VKA_DF_TOPO       = 1u << 6,   // primitive topology and primitive restart enable
    VKA_DF_VIN        = 1u << 7,   // vertex attribute and stream layout
    VKA_DF_VB         = 1u << 8,   // vertex buffer bindings
    VKA_DF_SHADING    = 1u << 9,   // coarse shading rate
    VKA_DF_SAMPLE_LOC = 1u << 10,  // sample locations and dynamic sample mask
    VKA_DF_COLOR_MASK = 1u << 11,  // color channel mask, blend state, color state
    VKA_DF_ALL        = (1u << 12) - 1u,
    // Groups evaluated in draw_body's dynamic-state block. Excludes VB/VIN/COLOR_MASK/SAMPLE_LOC
    // so VB-only or color-only mutations do not trigger the dynamic-state scan.
    VKA_DF_DYN_MASK   = VKA_DF_VP | VKA_DF_SC | VKA_DF_DEPTH | VKA_DF_STENCIL |
                        VKA_DF_RAST | VKA_DF_BLEND | VKA_DF_TOPO | VKA_DF_SHADING,
};

// Pipeline-key dirty groups tracked on vka_dstate.pso_dirty.
enum {
    VKA_PF_PROG       = 1u << 0,   // bound program stages or point size
    VKA_PF_BLEND      = 1u << 1,   // blend attachment state
    VKA_PF_COLOR      = 1u << 2,   // color_st (blend_en, logic_op, alpha_func) or chmask
    VKA_PF_MS         = 1u << 3,   // multisample state, sample locations, sample mask
    VKA_PF_RAST       = 1u << 4,   // polygon mode, raster flags, exclusive, depth_clamp, rast_discard, tf_on
    VKA_PF_TOPO       = 1u << 5,   // patch control point count
    VKA_PF_VIN        = 1u << 6,   // vertex attribute/stream layout
    VKA_PF_RT         = 1u << 7,   // render targets (OP_SET_RT)
    VKA_PF_VP_SWZ     = 1u << 8,   // viewport swizzle (k.vp_swz)
    VKA_PF_TEX        = 1u << 9,   // texture/image/pool bindings (k.tex_u / k.tex_s)
    VKA_PF_ALL        = (1u << 10) - 1u,
    // Non-texture PSO key inputs; tex_u/tex_s are validated against tex_masks() directly.
    VKA_PF_KEY_MASK   = VKA_PF_ALL & ~VKA_PF_TEX,
};

#define VKA_VB_DIRTY_ALL 0xffffffffu

static inline uint32_t vka_vb_dirty_range(int first, int count) {
    if (first < 0 || count <= 0 || first >= 32) return 0;
    if (first + count >= 32) return VKA_VB_DIRTY_ALL << (unsigned)first;
    return ((1u << (unsigned)count) - 1u) << (unsigned)first;
}

// ---------- Dynamic state synchronization (immune to skipped draws and queue switches) ----------
// Tracks which vka_dstate instance (pointer + unique dstate_id) and render pass DY currently
// reflects. Bits in d->dirty are cleared ONLY via vka_dyn_sync_commit() after DY is applied,
// so any skipped draw preserves every pending dirty bit and any queue switch or local copy
// (prepass_draw / later_run) forces full re-sync.
typedef struct {
    const void *last_d;
    uint64_t last_d_id;
    uint64_t last_rp;
    uint32_t pending_dirty;   // DY-side dirty bits (e.g. VKA_DF_TOPO after mesh, VKA_DF_SC after multi-part scissor)
    int last_origin_ll;
    int last_q_origin_ll;
    int last_has_sc;
    int last_culled;
    int last_eq_relax;
    int last_mesh;
    int last_multi_vp;
    int last_vp_many;
    int sc_empty;             // 1 when the last applied scissor had zero area
} vka_dyn_sync;

static inline void vka_dyn_sync_invalidate(vka_dyn_sync *s) {
    s->last_d = NULL;
    s->last_d_id = 0;
    s->last_rp = ~UINT64_C(0);
    s->pending_dirty = VKA_DF_DYN_MASK;
    s->sc_empty = 0;
}

static inline uint32_t vka_dyn_dirty_mask(const vka_dyn_sync *s, int dy_valid, int dyn_filter,
                                          const void *d_ptr, uint64_t d_id, uint32_t d_dirty,
                                          uint64_t rp_gen, int origin_ll, int q_origin_ll,
                                          int has_sc, int exclusive_on, int culled, int eq_relax,
                                          int mesh, uint32_t cur_topo, uint32_t want_topo,
                                          uint32_t cur_pr, uint32_t want_pr,
                                          int multi_vp, int vp_many,
                                          int xp_scissor, int xp_discard, int coarse_surfaces) {
    if (!dy_valid || dyn_filter != 1 || s->last_d != d_ptr || s->last_d_id != d_id || s->last_rp != rp_gen)
        return VKA_DF_DYN_MASK;
    uint32_t mask = (d_dirty & VKA_DF_DYN_MASK) | s->pending_dirty;
    if (multi_vp || multi_vp != s->last_multi_vp) mask |= VKA_DF_VP | VKA_DF_SC;
    if (origin_ll != s->last_origin_ll) mask |= VKA_DF_VP;
    if (q_origin_ll != s->last_q_origin_ll) mask |= VKA_DF_RAST;
    if (has_sc != s->last_has_sc || s->sc_empty || exclusive_on || xp_scissor > 0) mask |= VKA_DF_SC;
    if (culled != s->last_culled || xp_discard) mask |= VKA_DF_RAST;
    if (eq_relax != s->last_eq_relax) mask |= VKA_DF_DEPTH;
    if (mesh != s->last_mesh || (!mesh && (cur_topo != want_topo || cur_pr != want_pr))) mask |= VKA_DF_TOPO;
    if (vp_many != s->last_vp_many || coarse_surfaces > 0) mask |= VKA_DF_SHADING;
    return mask;
}

static inline void vka_dyn_sync_commit(vka_dyn_sync *s, uint32_t *d_dirty,
                                       const void *d_ptr, uint64_t d_id, uint64_t rp_gen,
                                       int origin_ll, int q_origin_ll, int has_sc,
                                       int culled, int eq_relax, int mesh,
                                       int multi_vp, int vp_many) {
    *d_dirty &= ~VKA_DF_DYN_MASK;
    // Mesh pipelines leave topology and primitive restart undefined for subsequent vertex draws.
    s->pending_dirty = mesh ? VKA_DF_TOPO : 0;
    s->last_d = d_ptr;
    s->last_d_id = d_id;
    s->last_rp = rp_gen;
    s->last_origin_ll = origin_ll;
    s->last_q_origin_ll = q_origin_ll;
    s->last_has_sc = has_sc;
    s->last_culled = culled;
    s->last_eq_relax = eq_relax;
    s->last_mesh = mesh;
    s->last_multi_vp = multi_vp;
    s->last_vp_many = vp_many;
}

// ---------- Vertex-buffer guest memo and contiguous-slice span planner ----------
typedef struct {
    const void *last_d;
    uint64_t last_d_id;
    uint64_t mem_gen;
    uint64_t sparse_gen;
    uint32_t bound_mask;        // bits 0..15 currently bound in CB matching guest_addr/size/stride at mem_gen
    uint32_t d_mask;            // subset of bound_mask already reconciled against last_d/last_d_id
    uint64_t guest_addr[16];
    uint64_t guest_size[16];
    uint32_t guest_stride[16];
} vka_vb_memo;

typedef struct {
    uint32_t first;
    uint32_t count;
} vka_vb_span;

static inline void vka_vb_memo_reset(vka_vb_memo *m) {
    m->last_d = NULL;
    m->last_d_id = 0;
    m->bound_mask = 0;
    m->d_mask = 0;
}

// Returns the bitmask of active streams (subset of used_mask) that must be inspected.
// Unchanged streams with matching mem_gen/sparse_gen skip both vka_addr_run() and vkCmdBindVertexBuffers2().
static inline uint32_t vka_vb_slots_need(vka_vb_memo *m, int vb_valid, int vb_filter, int force_all,
                                         const void *d_ptr, uint64_t d_id, uint32_t used_mask,
                                         uint32_t vb_dirty, uint64_t mem_gen, uint64_t sparse_gen) {
    used_mask &= 0xffffu;
    if (!vb_valid || !vb_filter || force_all || m->mem_gen != mem_gen || m->sparse_gen != sparse_gen) {
        m->bound_mask = 0;
        m->d_mask = 0;
        m->mem_gen = mem_gen;
        m->sparse_gen = sparse_gen;
        return used_mask;
    }
    if (m->last_d != d_ptr || m->last_d_id != d_id) return used_mask;
    return used_mask & (~m->d_mask | (vb_dirty & 0xffffu));
}

static inline int vka_vb_slot_same(const vka_vb_memo *m, uint32_t st,
                                   uint64_t addr, uint64_t size, uint32_t stride) {
    return st < 16u && ((m->bound_mask >> st) & 1u) &&
           m->guest_addr[st] == addr && m->guest_size[st] == size && m->guest_stride[st] == stride;
}

static inline void vka_vb_slot_record(vka_vb_memo *m, uint32_t st,
                                      uint64_t addr, uint64_t size, uint32_t stride, int stable) {
    if (st >= 16u) return;
    if (stable) {
        m->guest_addr[st] = addr;
        m->guest_size[st] = size;
        m->guest_stride[st] = stride;
        m->bound_mask |= (1u << st);
    } else {
        m->bound_mask &= ~(1u << st);
        m->d_mask &= ~(1u << st);
    }
}

// Consumes ONLY the slots actually checked in this bind so untouched dirty slots
// (e.g. a bound stream unused by the current VS) remain dirty for later draws.
static inline void vka_vb_dirty_consume(vka_vb_memo *m, uint32_t *d_vb_dirty, uint32_t *d_dirty,
                                        const void *d_ptr, uint64_t d_id, uint32_t checked_mask) {
    if (m->last_d != d_ptr || m->last_d_id != d_id) {
        m->last_d = d_ptr;
        m->last_d_id = d_id;
        m->d_mask = 0;
    }
    m->d_mask |= (checked_mask & m->bound_mask);
    *d_vb_dirty &= ~(checked_mask & 0xffffu);
    if (!(*d_vb_dirty & 0xffffu)) *d_dirty &= ~VKA_DF_VB;
}

// Splits a 16-bit changed-slot mask into minimal contiguous [first, count] spans.
static inline uint32_t vka_vb_spans(uint32_t changed_mask, vka_vb_span out[16]) {
    uint32_t m = changed_mask & 0xffffu, n = 0;
    while (m) {
        uint32_t first = (uint32_t)__builtin_ctz(m);
        uint32_t shifted = m >> first;
        uint32_t count = (uint32_t)__builtin_ctz(~shifted);
        out[n].first = first;
        out[n].count = count;
        n++;
        m &= ~(((1u << count) - 1u) << first);
    }
    return n;
}

// ---------- Guest-address index buffer memo ----------
typedef struct {
    int valid;
    int indirect;
    uint32_t itype;
    uint64_t guest_addr;
    uint64_t guest_size;
    uint64_t mem_gen;
    uint64_t sparse_gen;
} vka_ib_memo;

static inline void vka_ib_memo_reset(vka_ib_memo *m) {
    m->valid = 0;
}

static inline int vka_ib_memo_hit(const vka_ib_memo *m, uint64_t addr, uint64_t size,
                                  uint32_t itype, int indirect, uint64_t mem_gen, uint64_t sparse_gen) {
    return m->valid && m->guest_addr == addr && size <= m->guest_size &&
           m->itype == itype && m->indirect == indirect &&
           m->mem_gen == mem_gen && m->sparse_gen == sparse_gen;
}

static inline void vka_ib_memo_set(vka_ib_memo *m, uint64_t addr, uint64_t size,
                                   uint32_t itype, int indirect, uint64_t mem_gen, uint64_t sparse_gen) {
    m->valid = 1;
    m->indirect = indirect;
    m->itype = itype;
    m->guest_addr = addr;
    m->guest_size = size;
    m->mem_gen = mem_gen;
    m->sparse_gen = sparse_gen;
}

// ---------- Consecutive-draw PSO fast-hit metadata ----------
typedef struct {
    int valid;
    const void *last_d;
    uint64_t last_d_id;
    uint64_t rp;
    uint64_t layout_handle;
    const void *sh[8];
    uint32_t env_gen;
    uint32_t mask_state;
    uint32_t vin_u, vin_s;
    uint8_t mesh, topo_class, depth_zero, gs_fx, has_tex_retype;
} vka_pso_fast_meta;

static inline void vka_pso_fast_reset(vka_pso_fast_meta *m) {
    m->valid = 0;
}

static inline int vka_pso_fast_hit(const vka_pso_fast_meta *m,
                                   const void *d_ptr, uint64_t d_id, uint32_t pso_dirty,
                                   uint64_t rp, uint64_t layout_handle, const void *const sh[8],
                                   uint32_t env_gen, uint32_t vin_u, uint32_t vin_s,
                                   uint8_t mesh, uint8_t topo_class, uint8_t depth_zero, uint8_t gs_fx,
                                   const uint64_t tex_u[5], const uint64_t tex_s[5],
                                   const uint64_t cached_tu[5], const uint64_t cached_ts[5]) {
    if (!m->valid || (pso_dirty & VKA_PF_KEY_MASK) ||
        m->last_d != d_ptr || m->last_d_id != d_id || m->rp != rp ||
        m->layout_handle != layout_handle || m->env_gen != env_gen ||
        m->vin_u != vin_u || m->vin_s != vin_s ||
        m->mesh != mesh || m->topo_class != topo_class ||
        m->depth_zero != depth_zero || m->gs_fx != gs_fx)
        return 0;
    if (memcmp(m->sh, sh, sizeof m->sh)) return 0;
    if (!m->has_tex_retype) {
        uint64_t any = tex_u[0] | tex_u[1] | tex_u[2] | tex_u[3] | tex_u[4] |
                       tex_s[0] | tex_s[1] | tex_s[2] | tex_s[3] | tex_s[4];
        return any == 0;
    }
    return !memcmp(tex_u, cached_tu, 5 * sizeof(uint64_t)) &&
           !memcmp(tex_s, cached_ts, 5 * sizeof(uint64_t));
}

// ---------- Consecutive-draw descriptor bind elision metadata ----------
typedef struct {
    int valid;
    const void *last_d;
    uint64_t last_d_id;
    uint64_t rp;
    uint64_t layout_handle;
    uint64_t mem_gen;
    uint64_t sparse_gen;
    uint64_t tex_gen;
    uint64_t s_push;
    uint64_t s_ubo[8];
    uint64_t s_ssbo[8];
    uint64_t s_tex[8];
    const void *sh[8];
    uint32_t stage_mask;
    int tex_base, samp_base;
    uint32_t base_instance, draw_number;
    uint32_t mesh_groups[3];
    uint32_t alpha_ref_bits;
    uint8_t alpha_func, rast_discard, own_pos;
    uint8_t sample_pos[8];
} vka_bind_fast;

static inline void vka_bind_fast_reset(vka_bind_fast *b) {
    b->valid = 0;
}

static inline int vka_bind_fast_hit(const vka_bind_fast *b,
                                    const void *d_ptr, uint64_t d_id, uint64_t rp,
                                    uint64_t layout_handle, uint64_t mem_gen, uint64_t sparse_gen,
                                    uint64_t tex_gen, uint64_t s_push,
                                    const uint64_t s_ubo[8], const uint64_t s_ssbo[8], const uint64_t s_tex[8],
                                    const void *const sh[8], uint32_t stage_mask,
                                    int tex_base, int samp_base,
                                    uint32_t base_instance, uint32_t draw_number, const uint32_t mesh_groups[3],
                                    uint8_t alpha_func, uint32_t alpha_ref_bits,
                                    uint8_t rast_discard, uint8_t own_pos, const uint8_t sample_pos[8]) {
    if (!b->valid || b->last_d != d_ptr || b->last_d_id != d_id || b->rp != rp ||
        b->layout_handle != layout_handle || b->mem_gen != mem_gen ||
        b->sparse_gen != sparse_gen || b->tex_gen != tex_gen ||
        b->s_push != s_push || b->stage_mask != stage_mask ||
        b->tex_base != tex_base || b->samp_base != samp_base ||
        b->base_instance != base_instance || b->draw_number != draw_number ||
        b->alpha_func != alpha_func || b->rast_discard != rast_discard || b->own_pos != own_pos)
        return 0;
    if (alpha_func && b->alpha_ref_bits != alpha_ref_bits) return 0;
    if (b->mesh_groups[0] != mesh_groups[0] || b->mesh_groups[1] != mesh_groups[1] ||
        b->mesh_groups[2] != mesh_groups[2]) return 0;
    if (own_pos && memcmp(b->sample_pos, sample_pos, 8)) return 0;
    for (uint32_t m = stage_mask; m; m &= m - 1) {
        uint32_t st = (uint32_t)__builtin_ctz(m);
        if (b->sh[st] != sh[st] || b->s_ubo[st] != s_ubo[st] ||
            b->s_ssbo[st] != s_ssbo[st] || b->s_tex[st] != s_tex[st])
            return 0;
    }
    return 1;
}

#endif
