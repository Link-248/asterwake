// Fused 1-pass binding preflight, cached stage walk (with UBO-only in-place patch),
// batched writable SSBO gw_opaque tracking, and flat push-descriptor template recording.
//
// Section A is pure C (unit-testable standalone under VKA_BIND_FAST_STANDALONE).
// Section B integrates directly with vka_draw.c's state and descriptor writers.
#ifndef VKA_BIND_FAST_INC
#define VKA_BIND_FAST_INC

#include <stdint.h>
#include <stddef.h>
#include <string.h>

// ---------- Section A: Standalone core (batched gw_opaque, shader walk meta, template dedup) ----------

enum { VKA_GW_BATCH_CAP = 64 };
typedef struct {
    vka_range r[VKA_GW_BATCH_CAP];
    uint32_t  n;
} vka_gw_batch;

typedef void (*vka_gw_flush_fn)(const vka_range *ranges, uint32_t count);

static inline void vka_gw_batch_add(vka_gw_batch *b, uint64_t addr, uint64_t size, vka_gw_flush_fn flush_fn) {
    if (!size) return;
    for (uint32_t i = 0; i < b->n; i++) {
        if (b->r[i].addr == addr && b->r[i].size == size) return;
    }
    if (b->n == VKA_GW_BATCH_CAP) {
        flush_fn(b->r, b->n);
        b->n = 0;
    }
    b->r[b->n++] = (vka_range){addr, size};
}

static inline void vka_gw_batch_flush(vka_gw_batch *b, vka_gw_flush_fn flush_fn) {
    if (!b->n) return;
    flush_fn(b->r, b->n);
    b->n = 0;
}

// Per-shader binding metadata for walk caching and UBO-only in-place patching.
enum { VKA_BMETA_MAX_CBUF = 32 };
typedef struct {
    uint16_t res_idx;
    int8_t   reg;
    uint8_t  noslot;
} vka_cbuf_patch;

typedef struct {
    uint8_t        cacheable;   // 1 if stage walk has no UBO-indirect handles/pointers and <= 32 CBUFs
    uint8_t        has_tex;     // 1 if any binding reads tex/samp/img/c2 handles
    uint8_t        has_ssbo;    // 1 if any binding reads ssbo ranges
    uint8_t        ncbuf;
    vka_cbuf_patch cbuf[VKA_BMETA_MAX_CBUF];
} vka_sh_bmeta;

static void vka_sh_bmeta_build(const dmsh_vk_entry *e, const dmsh_vk_bind *bs, vka_sh_bmeta *out) {
    memset(out, 0, sizeof *out);
    if (!e || !bs) return;
    uint32_t res_idx = 0;
    out->cacheable = 1;
    for (unsigned i = 0; i < e->bind_count; i++) {
        const dmsh_vk_bind *b = &bs[i];
        if (b->kind == DMSH_VK_KIND_UNKNOWN) { out->cacheable = 0; return; }
        if (b->set == DMSH_VK_SET_POOL || b->kind == DMSH_VK_KIND_TEX_POOL || b->kind == DMSH_VK_KIND_SAMP_POOL) continue;
        unsigned cnt = b->count ? b->count : 1;
        if (res_idx + cnt > 512) { out->cacheable = 0; return; }
        switch (b->kind) {
        case DMSH_VK_KIND_CBUF: {
            int noslot = (b->flags & DMSH_VK_BF_NOSLOT) || b->reg < 0;
            for (unsigned k = 0; k < cnt; k++) {
                if (out->ncbuf >= VKA_BMETA_MAX_CBUF) { out->cacheable = 0; return; }
                out->cbuf[out->ncbuf++] = (vka_cbuf_patch){
                    .res_idx = (uint16_t)(res_idx + k), .reg = (int8_t)b->reg, .noslot = (uint8_t)(noslot != 0)
                };
            }
            break;
        }
        case DMSH_VK_KIND_SBUF:
            out->has_ssbo = 1;
            break;
        case DMSH_VK_KIND_TEX:
        case DMSH_VK_KIND_TBUF:
        case DMSH_VK_KIND_TEX_C2A:
        case DMSH_VK_KIND_IMG:
        case DMSH_VK_KIND_SAMP:
        case DMSH_VK_KIND_SAMP_TEX:
        case DMSH_VK_KIND_SAMP_C2A:
            out->has_tex = 1;
            if (b->skind == DMSH_VK_KIND_SAMP_UBO) { out->cacheable = 0; return; }
            break;
        case DMSH_VK_KIND_SAMP_ID:
        case DMSH_VK_KIND_C1:
        case DMSH_VK_KIND_SUPPORT:
        case DMSH_VK_KIND_DRVCB:
        case DMSH_VK_KIND_GMEM_MAP:
        case DMSH_VK_KIND_GMEM_LOG:
        case DMSH_VK_KIND_SHARED_SPILL:
            break;
        case DMSH_VK_KIND_TEX_UBO:
        case DMSH_VK_KIND_SAMP_UBO:
        case DMSH_VK_KIND_IMG_UBO:
        case DMSH_VK_KIND_SBUF_UBO:
        case DMSH_VK_KIND_UBO_PTR:
        default:
            // Memory-indirect handles or storage UBO pointers: re-walk to read fresh guest memory / check align
            out->cacheable = 0;
            return;
        }
        res_idx += cnt;
    }
}

static inline void vka_walk_patch_cbufs(const vka_sh_bmeta *m, const vka_bstate *bs, int st, vka_res *r) {
    for (unsigned c = 0; c < m->ncbuf; c++) {
        vka_res *x = &r[m->cbuf[c].res_idx];
        int reg = m->cbuf[c].reg;
        if (!m->cbuf[c].noslot && reg >= 0 && reg < 16 && bs->ubo[st][reg].addr) {
            x->what = VKA_R_BUF;
            x->addr = bs->ubo[st][reg].addr;
            x->size = bs->ubo[st][reg].size;
        } else {
            x->what = VKA_R_NULL;
            x->addr = 0;
            x->size = 0;
        }
    }
}

// Flat push-descriptor template deduplication cache (coherently coupled with g_pd[c].n == 1 sentinel).
typedef struct {
    const void *tpl;
    uint32_t    size;
    _Alignas(16) uint8_t data[VKA_TPL_MAX_BYTES];
} vka_pd_tpl_slot;

// Returns 1 if the flat blob is identical to the last pushed template blob for bind point c (skip push),
// or 0 after updating the cache and marking *pd_n = 1 (push needed).
static inline int vka_pd_tpl_dedup(vka_pd_tpl_slot *slot, size_t *pd_n, const void *tpl,
                                   const uint8_t *blob, uint32_t size, int dedup_on) {
    if (dedup_on && *pd_n == 1 && slot->tpl == tpl && slot->size == size
        && memcmp(slot->data, blob, size) == 0) {
        return 1;
    }
    slot->tpl = tpl;
    slot->size = size;
    memcpy(slot->data, blob, size);
    *pd_n = 1;   // sentinel != normal g_pd[c].n (>= 6) and != 0 (invalidated)
    return 0;
}

// ---------- Section B: vka_draw.c integration ----------
#ifndef VKA_BIND_FAST_STANDALONE

// Active draw-local writable SSBO batch collector (NULL outside bind_sets)
static vka_gw_batch *g_gw_batch;

static void vka_gw_collect(uint64_t addr, uint64_t size) {
    if (g_gw_batch) vka_gw_batch_add(g_gw_batch, addr, size, vka_tex_gw_opaque_batch);
    else vka_tex_gw_opaque(addr, size);
}

static void vka_gw_batch_end(vka_gw_batch **bp) {
    if (*bp) {
        vka_gw_batch_flush(*bp, vka_tex_gw_opaque_batch);
        g_gw_batch = NULL;
    }
}

static vka_gw_batch g_gw_fb;
static void vka_gw_batch_enter(void) { g_gw_fb.n = 0; g_gw_batch = &g_gw_fb; }
static void vka_gw_batch_leave(int commit) {
    if (commit) vka_gw_batch_flush(&g_gw_fb, vka_tex_gw_opaque_batch);
    else g_gw_fb.n = 0;
    g_gw_batch = NULL;
}

// Per-shader binding metadata cache (replay thread only)
static struct {
    const vka_shader *sh;
    vka_sh_bmeta      m;
} g_sh_bmeta[256];

static inline const vka_sh_bmeta *vka_sh_bmeta_get(const vka_shader *s) {
    unsigned idx = (unsigned)(((uintptr_t)s >> 4) * 2654435761u) & 255u;
    if (__builtin_expect(g_sh_bmeta[idx].sh == s, 1)) return &g_sh_bmeta[idx].m;
    g_sh_bmeta[idx].sh = s;
    vka_sh_bmeta_build(s->e, s->b, &g_sh_bmeta[idx].m);
    return &g_sh_bmeta[idx].m;
}

// Per-stage walk cache: skips full walk_stage when stamps/bases/shader match,
// restores any dim mutated by tex_masks/cs_pipe, and patches CBUF slots in-place.
typedef struct {
    const vka_shader *sh;
    uint64_t          s_tex, s_ssbo;
    int               tex_base, samp_base;
    uint8_t           flags_key, valid, dim_dirty, pad;
    int               n, pool;
    uint8_t           orig_dim[512];
} vka_walk_cache_ent;

static vka_walk_cache_ent g_wc[VKA_NSTAGE];

// Fused 1-pass preflight state for the current draw
typedef struct {
    int          valid;
    int          any_pending;
    uint8_t      in_pass_stages;
    int          depth_in_pass;
    int          writes_mem;
    uint32_t     fb_gen;
    int          filter_enabled;
    int          tex_retype;
    uint8_t      has_tf[VKA_NSTAGE];
    uint64_t     um[VKA_NSTAGE], sm[VKA_NSTAGE], fm[VKA_NSTAGE];
    uint8_t      raw_cls[VKA_NSTAGE][512];
    uint8_t      raw_any[VKA_NSTAGE];
    vka_tex_fast tf[VKA_NSTAGE][512];
} vka_bind_preflight;

static vka_bind_preflight g_bf;

static void vka_walk_cache_reset(void) {
    for (int st = 0; st < VKA_NSTAGE; st++) g_wc[st].valid = 0;
    g_bf.valid = 0;
}

static void vka_walk_mark_dim_dirty(int st) {
    if ((unsigned)st < VKA_NSTAGE) g_wc[st].dim_dirty = 1;
}

static void vka_walk_all_fast(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]) {
    uint64_t t0_ = g_prof ? cntvct() : 0;
    g_bf.valid = 0;
    vka_texu_elem = VKA_ENV("DM_VK_TEXU_ELEM", 1);
    uint8_t fk = (uint8_t)((vka_direct_pools != 0) | ((vka_samp_raw != 0) << 1) | ((vka_texu_elem != 0) << 2));
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st];
        if (!s) { g_wk.n[st] = 0; g_wk.pool[st] = 0; continue; }
        const vka_dstate *ds = stage_bindings(d, st);
        const vka_sh_bmeta *m = vka_sh_bmeta_get(s);
        vka_walk_cache_ent *wc = &g_wc[st];
        int can_cache = m->cacheable && (st != 5 || !V.memu)
                        && (!m->has_tex || ds->s_tex[st] != 0)
                        && (!m->has_ssbo || ds->s_ssbo[st] != 0);
        if (__builtin_expect(can_cache && wc->valid && wc->sh == s && wc->flags_key == fk
                             && (!m->has_tex || (wc->s_tex == ds->s_tex[st] && wc->tex_base == ds->b.tex_base && wc->samp_base == ds->b.samp_base))
                             && (!m->has_ssbo || wc->s_ssbo == ds->s_ssbo[st]), 1)) {
            g_wk.n[st] = wc->n;
            g_wk.pool[st] = wc->pool;
            if (__builtin_expect(wc->dim_dirty, 0)) {
                for (int i = 0; i < wc->n; i++) g_wk.r[st][i].dim = wc->orig_dim[i];
                wc->dim_dirty = 0;
            }
            if (m->ncbuf) vka_walk_patch_cbufs(m, &ds->b, st, g_wk.r[st]);
            continue;
        }
        g_wk.n[st] = 0; g_wk.pool[st] = 0;
        int n = draw_walk(ds, st, s->e, s->b, s->lib->h->ssbo_align, V.sb_align, rd_cb, NULL,
                          g_wk.r[st], 512, &g_wk.pool[st], g_wk.why[st], sizeof g_wk.why[st]);
        g_wk.n[st] = n;
        if (can_cache && n >= 0) {
            wc->sh = s; wc->s_tex = ds->s_tex[st]; wc->s_ssbo = ds->s_ssbo[st];
            wc->tex_base = ds->b.tex_base; wc->samp_base = ds->b.samp_base;
            wc->flags_key = fk; wc->n = n; wc->pool = g_wk.pool[st];
            wc->dim_dirty = 0; wc->valid = 1;
            for (int i = 0; i < n; i++) wc->orig_dim[i] = g_wk.r[st][i].dim;
        } else {
            wc->valid = 0;
        }
    }
    if (g_prof) g_ps[0] += cntvct() - t0_;
}

// Single-pass fused binding preflight: computes readiness (make_images dry), pass attachment hazards
// (bar_hazard / depth_sampled), memory-write flag (draw_writes), integer texture class masks
// (tex_masks / raw_classes), and pre-resolved view/sampler handles in ONE walk over g_wk.r[st].
static void vka_bind_fast_preflight(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]) {
    g_bf.valid = 1;
    g_bf.any_pending = 0;
    g_bf.in_pass_stages = 0;
    g_bf.depth_in_pass = 0;
    g_bf.writes_mem = (sh[2] && sh[2]->gs_fx > 0) ? 1 : 0;
    g_bf.fb_gen = vka_tex_fb_gen();
    int filter = (stage_writes == stage_write_filtered);
    g_bf.filter_enabled = filter;
    int tex_retype = VKA_ENV("DM_VK_TEX_RETYPE", 1);
    g_bf.tex_retype = tex_retype;

    static const int st_of[] = {0, 1, 2, 3, 4, 6, 7};
    for (size_t si = 0; si < sizeof st_of / sizeof *st_of; si++) {
        int st = st_of[si];
        vka_shader *s = sh[st];
        g_bf.has_tf[st] = 0;
        g_bf.um[st] = g_bf.sm[st] = g_bf.fm[st] = 0;
        g_bf.raw_any[st] = 0;
        if (!s) continue;
        int n = g_wk.n[st];
        if (n <= 0) continue;

        int active_st = !(st == 1 && d->rast_discard);
        int rg = tex_retype ? vka_shader_tex_range(s) : -1;
        uint64_t lo = (rg >= 0 && rg < 5) ? vka_shader_bind_base(s) : 0;
        uint64_t um = 0, sm = 0, fm = 0;
        const vka_res *r = g_wk.r[st];
        vka_tex_fast *tf = g_bf.tf[st];
        g_bf.has_tf[st] = 1;

        for (int i = 0; i < n; i++) {
            uint8_t what = r[i].what, desc = r[i].desc, flags = r[i].flags;
            if (active_st && ((flags & DMSH_VK_BF_RW) || what == VKA_R_IMG || what == VKA_R_GMEM_LOG))
                g_bf.writes_mem = 1;
            int tid = r[i].tid;
            if (tid <= 0) { tf[i].flags = 0; continue; }

            int is_img = (what == VKA_R_IMG);
            int want_samp = (desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
            vka_tex_fast *f = &tf[i];
            vka_tex_fast_probe(tid, r[i].sid, r[i].dim, is_img, filter && !is_img, want_samp, f);

            if (f->flags & VKA_TF_PENDING) g_bf.any_pending = 1;
            if (f->is_buf && (what == VKA_R_TEX || desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)) {
                if (!g_bf.any_pending && vka_tbuf_pending(tid, r[i].dim)) g_bf.any_pending = 1;
            }
            if (active_st && what == VKA_R_TEX) {
                int inp = f->flags & VKA_TF_INPASS_MASK;
                if (inp) {
                    g_bf.in_pass_stages |= (uint8_t)(1u << st);
                    if (inp == 2) g_bf.depth_in_pass = 1;
                }
            }
            if (tex_retype && !(r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) {
                int elig = 0;
                switch (desc) {
                case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
                case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
                case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
                case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: elig = 1; break;
                case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: elig = f->is_buf; break;
                default: break;
                }
                if (elig) {
                    int c = f->cls;
                    int raw_taken = 0;
                    if (V.tex_raw && c && !(r[i].dim & DMSH_VK_DIM_DEPTH)) {
                        int raw_ok = 1;
                        if (vka_bind_writes(desc, flags)) {
                            for (int j = 0; j < n; j++)
                                if (r[j].binding == r[i].binding && r[j].elem) { raw_ok = 0; break; }
                            if (raw_ok && vka_tex_id_bits16(tid)) raw_ok = 0;
                        }
                        if (raw_ok) {
                            if (!g_bf.raw_any[st]) memset(g_bf.raw_cls[st], 0, (size_t)n);
                            g_bf.raw_cls[st][i] = (uint8_t)c;
                            g_bf.raw_any[st] = 1;
                            raw_taken = 1;
                        }
                    }
                    if (!raw_taken && rg >= 0 && rg < 5 && r[i].binding >= lo && r[i].binding < lo + 64) {
                        uint64_t bit = 1ull << (r[i].binding - lo);
                        if (desc != VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && r[i].elem) fm |= bit;
                        if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
                    }
                }
            }
        }
        g_bf.um[st] = um; g_bf.sm[st] = sm; g_bf.fm[st] = fm;
    }
}

static inline int vka_bar_hazard_fast(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (!g_bf.valid || g_bf.fb_gen != vka_tex_fb_gen()) return bar_hazard(sh, d);
    if (g_bf.writes_mem) { g_pw[PW_WRITES]++; return 1; }
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.pool[st] || g_wk.n[st] < 0) { g_pw[PW_POOL]++; return 1; }
        if (g_bf.in_pass_stages & (1u << st)) { g_pw[PW_TARGET]++; return 1; }
    }
    return 0;
}

static inline int vka_depth_sampled_fast(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (__builtin_expect(g_bf.valid && g_bf.fb_gen == vka_tex_fb_gen(), 1)) return g_bf.depth_in_pass;
    return depth_sampled(sh, d);
}

static void vka_tex_masks_fast(vka_shader *const sh[VKA_NSTAGE], uint64_t tu[5], uint64_t ts[5]) {
    if (!g_bf.valid) { tex_masks(sh, tu, ts); return; }
    if (!g_bf.tex_retype) return;
    static const int st_of[] = {0, 1, 2, 3, 4, 6, 7};
    for (size_t j = 0; j < sizeof st_of / sizeof *st_of; j++) {
        int st = st_of[j];
        vka_shader *s = sh[st];
        if (!s) continue;
        int n = g_wk.n[st];
        if (n <= 0) continue;
        vka_res *r = g_wk.r[st];
        if (__builtin_expect(g_bf.raw_any[st], 0)) {
            vka_walk_mark_dim_dirty(st);
            for (int i = 0; i < n; i++) {
                uint8_t c = g_bf.raw_cls[st][i];
                if (c) {
                    r[i].dim |= c == 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
                    g_bf.tf[st][i].flags &= (uint8_t)~(VKA_TF_VIEW_READY | VKA_TF_SAMP_READY);
                }
            }
        }
        uint64_t um = g_bf.um[st], sm = g_bf.sm[st], fm = g_bf.fm[st];
        uint64_t mixed = (um & sm) | ((um | sm) & fm);
        um &= ~mixed; sm &= ~mixed;
        if (__builtin_expect(!(um | sm), 1)) continue;
        int rg = vka_shader_tex_range(s);
        if (rg < 0 || rg >= 5) continue;
        vka_texmod_key tk = {.variant = DMSH_VK_MOD_BASE, .frz = -1, .tex_u = um, .tex_s = sm};
        if (!vka_shader_tex_ok(s, &tk)) continue;
        tu[rg] |= um; ts[rg] |= sm;
        uint64_t lo = vka_shader_bind_base(s);
        vka_walk_mark_dim_dirty(st);
        for (int i = 0; i < n; i++) {
            if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].binding >= lo && r[i].binding < lo + 64
                && (((um | sm) >> (r[i].binding - lo)) & 1)) {
                r[i].dim |= ((um >> (r[i].binding - lo)) & 1) ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
                g_bf.tf[st][i].flags &= (uint8_t)~(VKA_TF_VIEW_READY | VKA_TF_SAMP_READY);
            }
        }
    }
}

// Fast lookup helper shared by stage_write_descriptors and stage_write_tpl:
// consumes the pre-probed vka_tex_fast entry without re-hashing g_vm / g_sm.
static int vka_bf_try_fast_img(int st, int i, int tid, int sid, int want_samp,
                               VkImageView *out_v, VkSampler *out_s, VkFormat *out_fmt) {
    if (!g_bf.valid || !g_bf.has_tf[st] || (unsigned)i >= 512) return 0;
    const vka_tex_fast *f = &g_bf.tf[st][i];
    if (!(f->flags & VKA_TF_VIEW_READY)) return 0;
    if (!vka_tex_fast_use(tid, want_samp ? sid : 0, f)) return 0;
    *out_v = f->view;
    *out_fmt = f->fmt;
    *out_s = (want_samp && (f->flags & VKA_TF_SAMP_READY)) ? f->sampler : VK_NULL_HANDLE;
    return 1;
}

// ---------- Flat Push-Descriptor Update Template Path ----------
static vka_pd_tpl_slot g_pd_tpl[2];

// Returns: 1 = stage written into flat blob, 0 = draw error (skip draw), -1 = template mismatch (fallback to g_w)
static int vka_stage_write_tpl(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n,
                               int pool, c0_at *c0, int filter_enabled, const vka_desctpl *tpl, uint8_t *blob,
                               const lighting_snapshot *lighting) {
    VkDescriptorBufferInfo map = {0};
    const uint8_t *table = NULL;
    int count = -1;
    VkFormat paired = VK_FORMAT_UNDEFINED;
    VkFormat view_formats[512];
    uint16_t sep_off[512];
    int mixed = 0, separate = n;

    for (int i = 0; i < n; i++) {
        uint32_t off = 0;
        switch (r[i].desc) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: {
            if (__builtin_expect(!vka_desctpl_offset(tpl, r[i].binding, r[i].elem, VKA_TPL_BUF, &off), 0)) return -1;
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            VkDescriptorBufferInfo bi = {0};
            uint64_t physical = 0;
            int ok = 1;
            switch (r[i].what) {
            case VKA_R_BUF:
                ok = !storage ? ubo_desc(r[i].addr, r[i].size, &bi) : ssbo_desc(r[i].addr, r[i].size, &bi, &physical);
                if (ok && storage && (r[i].flags & DMSH_VK_BF_RW))
                    vka_gw_collect(physical, bi.range < ssbo_piece ? bi.range : ssbo_piece);
                if (ok) late_note(sh->key, st, (int)r[i].binding, r[i].addr, r[i].size);
                if (ok && storage) sb_peek_note(sh->key, st, &r[i]);
                if (ok && !storage) ub_peek_note(sh->key, st, &r[i]);
                if (ok) sb_watch_use(sh->key, st, &r[i], storage, &bi);
                break;
            case VKA_R_C1:
                if (sh->c1_len) bi = (VkDescriptorBufferInfo){sh->c1.buf, sh->c1.off, (sh->c1_len + 15) & ~(VkDeviceSize)15};
                else ok = 0;
                break;
            case VKA_R_SUPPORT:
                if (st == 1 && (sh->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) {
                    vka_span s;
                    if (g_drv_memo && g_sm_ref.valid && !memcmp(&g_sm_ref.ref, &d->alpha_ref, 4)) s = g_sm_ref.s;
                    else {
                        if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &s)) return 0;
                        memcpy(s.ptr, g_support.ptr, VKA_SUPPORT_SIZE);
                        memcpy(s.ptr, &d->alpha_ref, 4);
                        g_sm_ref.valid = 1; memcpy(&g_sm_ref.ref, &d->alpha_ref, 4); g_sm_ref.s = s;
                    }
                    bi = (VkDescriptorBufferInfo){s.buf, s.off, VKA_SUPPORT_SIZE};
                } else {
                    bi = (VkDescriptorBufferInfo){g_support.buf, g_support.off, VKA_SUPPORT_SIZE};
                }
                break;
            case VKA_R_DRV: {
                uint64_t td_ = g_prof ? cntvct() : 0;
                if (!drv_seg(d, st, r[i].bank, pool, &bi, c0)) return 0;
                if (g_prof) g_ps[3] += cntvct() - td_;
                break;
            }
            case VKA_R_GMEM_MAP:
            case VKA_R_GMEM_LOG:
                if (count < 0) {
                    count = 0;
                    if (gmem_map(&map)) { table = g_gm.s.ptr; count = g_gm.count; }
                }
                if (!table) ok = 0;
                else if (r[i].what == VKA_R_GMEM_MAP) bi = map;
                else ok = gmem_log(&bi, table, count);
                break;
            case VKA_R_SHARED_SPILL:
                ok = st == 5 && g_spill_range && g_spill.buf;
                if (ok) bi = (VkDescriptorBufferInfo){g_spill.buf, g_spill.off, g_spill_range};
                break;
            default: ok = 0; break;
            }
            if (!ok) {
#if DM_SSBO_ORIGIN_DIAG
                if (storage && r[i].what == VKA_R_BUF && !r[i].size) ssbo_origin(sh, st, &r[i]);
#endif
                if (V.null_desc) bi = (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
                else bi = (VkDescriptorBufferInfo){storage ? g_sink.buf : g_zero.buf, storage ? g_sink.off : g_zero.off, 65536};
            }
            if (st == 1 && lighting && lighting->info.buffer && (uint32_t)i == lighting->resource_index)
                bi = lighting->info;
            vka_desctpl_write_buf(blob, off, bi.buffer, bi.offset, bi.range);
            break;
        }
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: {
            if (__builtin_expect(!vka_desctpl_offset(tpl, r[i].binding, r[i].elem, VKA_TPL_IMG, &off), 0)) return -1;
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            uint64_t ti_ = g_prof ? cntvct() : 0;
            int filter = filter_enabled && !storage;
            VkFormat fmt = VK_FORMAT_UNDEFINED;
            VkImageView v = VK_NULL_HANDLE;
            VkSampler s = VK_NULL_HANDLE;
            VkImageLayout lay = VK_IMAGE_LAYOUT_GENERAL;
            if (r[i].desc != VK_DESCRIPTOR_TYPE_SAMPLER) {
                int tid = r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG ? r[i].tid : 0;
                if (vka_grid_enabled) vka_grid_tag = (struct grid_tag){sh->key, tid, r[i].binding, st};
                int want_samp = r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                int fast_hit = !storage && tid > 0 && vka_bf_try_fast_img(st, i, tid, r[i].sid, want_samp, &v, &s, &fmt);
                if (__builtin_expect(fast_hit, 1)) {
                    if (vka_grid_enabled) vka_grid_tag.tid = 0;
                    class_note(sh, st, &r[i], tid, 0, v);
                    tex_peek(sh->key, st, &r[i], v, 0);
                    if (want_samp && s) {
                        vka_desctpl_write_img(blob, off, s, v, lay);
                        if (g_prof) { g_ps[4] += cntvct() - ti_; g_ps[5]++; }
                        break;
                    }
                    if (filter && r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
                        view_formats[i] = fmt;
                        if (!paired) paired = fmt;
                        else if (fmt && paired != fmt) mixed = 1;
                    }
                } else {
                    int kept;
                    if (V.descriptor_join && want_samp && (kept =
                        vka_slot_img_samp(VKA_SLOT(st, i), tid, r[i].sid, r[i].dim, filter, &g_bind_frame, &g_bind_fence, &v, &s))) {
                        if (vka_grid_enabled) vka_grid_tag.tid = 0;
                        if (kept < 2 || vka_atlas_on()) class_note(sh, st, &r[i], tid, 0, v);
                        tex_peek(sh->key, st, &r[i], v, 0);
                        vka_desctpl_write_img(blob, off, s, v, lay);
                        if (g_prof) { g_ps[4] += cntvct() - ti_; g_ps[5]++; }
                        break;
                    }
                    if (tid && vka_tex_id_is_buffer(tid)) {
                        if (!storage) v = filter ? vka_tbuf_image_view_format(tid, r[i].dim, &fmt) : vka_tbuf_image_view(tid, r[i].dim);
                        else { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("shader %016llx binding %u: buffer texture ID %d bound as a storage image: not done, it reads and writes nothing", (unsigned long long)sh->key, r[i].binding, tid); }
                        tid = 0;
                    } else if (tid && filter) v = vka_tex_sampled_view_rec(tid, g_cb, r[i].dim, &fmt);
                    else if (tid) v = binding_view(tid, r[i].dim, wbf_view_of_binding(storage, r[i].flags, DMSH_VK_BF_RW), &lay);
                    if (vka_grid_enabled) vka_grid_tag.tid = 0;
                    if (tid && v) class_note(sh, st, &r[i], tid, storage, v);
                    if (tid) tex_peek(sh->key, st, &r[i], v, storage);
                    int dd = r[i].dim & DMSH_VK_DIM_MASK, tt = tid && !v ? vka_tex_id_target(tid) : -1;
                    if (tid && !v && (((dd == 2 || dd == 3) && (tt == NVN_TEXTURE_TARGET_2D || tt == NVN_TEXTURE_TARGET_2D_ARRAY)) || (dd == 3 && !vka_tex_id_can_cube(tid)))) {
                        static _Atomic int noted; if (!atomic_exchange(&noted, 1)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why);
                            VLOGQ(draw, "%s binding fallback: shader %016llx binding %u, texture ID %d (%s): it reads as zeros (the shader may leave it unused)", dd == 2 ? "3D" : "cube", (unsigned long long)sh->key, r[i].binding, tid, why); }
                    } else if (tid && !v) { static _Atomic int nm; if (atomic_fetch_add(&nm, 1) < 8) { char why[320]; vka_tex_id_desc(tid, why, sizeof why);
                        VRED("shader %016llx binding %u: texture ID %d has no view of shape %#x%s: it reads as unbound (%s)", (unsigned long long)sh->key, r[i].binding, tid, r[i].dim, storage ? " (storage)" : "", why); } }
                    if (!v && !V.null_desc) {
                        v = placeholder(r[i].dim, storage);
                        if (filter && v) fmt = placeholder_format(r[i].dim);
                    }
                    if (!v && !V.null_desc) { VRED_ONCE("an unbound image of shape %#x and no null descriptors: the draw is skipped", r[i].dim); g_skip_dev[VKS_FEATURE]++; return 0; }
                    if (filter && r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) {
                        view_formats[i] = fmt;
                        if (!paired) paired = fmt;
                        else if (fmt && paired != fmt) mixed = 1;
                    }
                }
            }
            if (filter && r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER && r[i].sid) {
                if (i < separate) separate = i;
                sep_off[i] = (uint16_t)off;
            } else if (!s && (r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER)) {
                if (r[i].sid) {
                    if (!filter) s = vka_samp_id_rec(r[i].sid);
                    else if (fmt != VK_FORMAT_UNDEFINED) s = vka_samp_view_rec(r[i].sid, &fmt, 1);
                }
                if (!s) s = vka_samp_default();
            }
            vka_desctpl_write_img(blob, off, s, v, lay);
            if (g_prof) { g_ps[4] += cntvct() - ti_; g_ps[5]++; }
            break;
        }
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {
            if (__builtin_expect(!vka_desctpl_offset(tpl, r[i].binding, r[i].elem, VKA_TPL_TEXEL, &off), 0)) return -1;
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
            VkBufferView bv = r[i].tid ? vka_tbuf_view(r[i].tid, storage) : VK_NULL_HANDLE;
            if (r[i].tid && !bv && !vka_tex_id_is_buffer(r[i].tid)) VRED_ONCE("shader %016llx binding %u: texture ID %d in a buffer texture's slot is none, it reads as zeros (with DM_VK_TBUF_DIRECT: a 1D texture, which needs 0)", (unsigned long long)sh->key, r[i].binding, r[i].tid);
            if (!bv && !V.null_desc) { VRED_ONCE("an unbound texel buffer and no null descriptors: the draw is skipped"); g_skip_dev[VKS_FEATURE]++; return 0; }
            vka_desctpl_write_texel(blob, off, bv);
            break;
        }
        default:
            VRED_ONCE("descriptor type %u in a binding record", r[i].desc);
            return 0;
        }
    }

    if (__builtin_expect(separate < n, 0)) {
        int trace = paired && (mixed || pool);
        const uint64_t *pairs = trace ? sampler_pairs(sh, r, n) : NULL;
        for (int i = separate; i < n; i++) if (r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER && r[i].sid) {
            VkFormat formats[512];
            int fcnt = 0;
            if (trace) {
                const uint64_t *row = pairs ? pairs + i * ((n + 63) / 64) : NULL;
                for (int base = 0; base < n; base += 64) {
                    uint64_t bits = row ? row[base / 64] : UINT64_MAX;
                    for (; bits; bits &= bits - 1) {
                        int j = base + __builtin_ctzll(bits);
                        if (j >= n) break;
                        if (r[j].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && view_formats[j] && (!fcnt || view_formats[j] != formats[fcnt - 1]))
                            formats[fcnt++] = view_formats[j];
                    }
                }
            } else if (paired) formats[fcnt++] = paired;
            VkSampler s = fcnt ? vka_samp_view_rec(r[i].sid, formats, fcnt) : vka_samp_id_rec(r[i].sid);
            vka_desctpl_write_img(blob, sep_off[i], s ? s : vka_samp_default(), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
        }
    }
    return 1;
}

static int vka_sets_push_tpl(const vka_layout *lay, VkPipelineBindPoint bp, const uint8_t *blob, int any_pool) {
    uint64_t t2_ = g_prof ? cntvct() : 0;
    const vka_desctpl *tpl = lay->tpl;
    int c = (bp == VK_PIPELINE_BIND_POINT_COMPUTE);
    int dedup_on = VKA_ENV("DM_VK_PUSH_DEDUP", 1) != 0;
    if (vka_pd_tpl_dedup(&g_pd_tpl[c], &g_pd[c].n, tpl, blob, tpl->data_size, dedup_on)) {
        g_pd_skip++; g_pd_skip_all++;
    } else {
        g_pd_push++; g_pd_push_all++;
        vka_enc_push_desc_tpl(g_cb, tpl->handle, lay->layout, 0, blob, tpl->data_size);
    }
    if (g_prof) g_ps[2] += cntvct() - t2_;
    if (any_pool) vka_tex_null_flush(g_cb);
    if (any_pool) vka_tex_pfb_draw();
    if (any_pool) {
        VkDescriptorSet ps[2] = {vka_bindless_set(), vka_pfb_set()};
        if (ps[0]) vk.vkCmdBindDescriptorSets(g_cb, bp, lay->layout, 1, ps[1] ? 2 : 1, ps, 0, NULL);
        else VRED_ONCE("a shader reads the texture pool and there is no pool set");
    }
    return 1;
}

// Attempt flat push-descriptor template recording directly from g_wk.
// Returns: 1 = bound & pushed via template, 0 = draw error (skip draw), -1 = not eligible (run standard bind_sets).
static int vka_bind_sets_tpl(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay,
                             VkPipelineBindPoint bp, c0_at *c0, uint32_t first_write,
                             const lighting_snapshot *lighting) {
    const vka_desctpl *tpl = lay->tpl;
    int is_cs = (bp == VK_PIPELINE_BIND_POINT_COMPUTE);
    if (!g_push_tpl || !lay->push || !tpl || !tpl->handle || tpl->compute != is_cs || g_sets_dry || first_write)
        return -1;
    if (!is_cs && (g_inst_on || (d->rast_discard && sh[1]) || (sh[0] && sh[0]->memu == 2)))
        return -1;
    if (is_cs && (stage_writes == cs_meta_writer || vka_crumbs_level() >= 3))
        return -1;
#if DM_SSBO_DISPATCH_DIAG
    if (is_cs && g_cs_miss.first >= 0) return -1;
#endif
    uint32_t expected = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st];
        if (!s || (st == 1 && d->rast_discard)) continue;
        if (g_wk.n[st] < 0) return -1;   // let standard bind_sets log and return 0
        expected += (uint32_t)g_wk.n[st];
    }
    if (!is_cs && sh[2] && sh[2]->gs_fx > 0) expected++;
    if (expected != tpl->ndesc) return -1;

    if (V.descriptor_join) g_bind_fence = UINT64_MAX;
    g_noutputs = g_atlas_n = 0;
    int any_pool = 0;
    int filter_enabled = (stage_writes == stage_write_filtered);
    _Alignas(16) uint8_t blob[VKA_TPL_MAX_BYTES];
    // Zero the trailing alignment pad (0..7 bytes) so memcmp covers deterministic bytes only.
    if (tpl->data_size >= 8) memset(blob + tpl->data_size - 8, 0, 8);
    else memset(blob, 0, tpl->data_size);

    vka_gw_batch gwb = {.n = 0};
    vka_gw_batch *gwb_cleanup __attribute__((cleanup(vka_gw_batch_end))) = &gwb;
    g_gw_batch = &gwb;

    uint64_t t1_ = g_prof ? cntvct() : 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st];
        if (!s || (st == 1 && d->rast_discard)) continue;
        int n = g_wk.n[st];
        any_pool |= g_wk.pool[st];
        if (st == 5 && g_wk.pool[st] && is_cs) {
            int hlog = VKA_ENV("DM_VK_POOL_HANDLES_LOG", 0) > 0 && bind_log_hit(sh[5]->key, 0);
            if (hlog || VKA_ENV("DM_VK_POOL_HANDLES", 1)) {
                for (int i = 0; i < g_wk.n[5]; i++) {
                    const vka_res *x = &g_wk.r[5][i];
                    if (x->desc != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) continue;
                    static uint32_t wd[16384]; size_t nw;
                    if (x->what == VKA_R_DRV && x->bank == DMSH_PUSH_BANK) {
                        nw = sizeof d->b.push.compute / sizeof *wd;
                        memcpy(wd, d->b.push.compute, sizeof d->b.push.compute);
                    } else {
                        if (x->what != VKA_R_BUF || !x->addr || !x->size || x->size > sizeof wd) continue;
                        nw = (size_t)(x->size / 4);
                        if (!vka_tex_handle_words(x->addr, wd, nw)) continue;
                    }
                    if (hlog) vka_tex_handle_log(wd, nw, sh[5]->key, (int)x->binding);
                    if (VKA_ENV("DM_VK_POOL_HANDLES", 1)) vka_tex_handle_prefetch(g_cb, wd, nw);
                }
            }
        }
        int r = vka_stage_write_tpl(d, st, s, g_wk.r[st], n, g_wk.pool[st], st == 5 ? c0 : NULL,
                                    filter_enabled, tpl, blob, st == 1 ? lighting : NULL);
        if (r <= 0) {
            gwb.n = 0;   // do not flush writes on failed/fallback bind
            return r;
        }
    }
    if (g_prof) g_ps[1] += cntvct() - t1_;
    if (!is_cs && sh[2] && sh[2]->gs_fx > 0) {
        uint32_t off = 0;
        if (!vka_desctpl_offset(tpl, VKA_GS_CLAIM_BINDING, 0, VKA_TPL_BUF, &off)) { gwb.n = 0; return -1; }
        VkDeviceSize n = 4 * (VkDeviceSize)(g_claim_words ? g_claim_words : 1);
        vka_span cs;
        if (!vka_scratch(n, V.sb_align, &cs)) { gwb.n = 0; return 0; }
        memset(cs.ptr, 0, (size_t)n);
        vka_desctpl_write_buf(blob, off, cs.buf, cs.off, n);
    }
    // Flush batched writable SSBOs once before pushing descriptors (gwb_cleanup resets g_gw_batch).
    vka_gw_batch_flush(&gwb, vka_tex_gw_opaque_batch);
    (void)gwb_cleanup;
    return vka_sets_push_tpl(lay, bp, blob, any_pool);
}

#endif // !VKA_BIND_FAST_STANDALONE
#endif // VKA_BIND_FAST_INC
