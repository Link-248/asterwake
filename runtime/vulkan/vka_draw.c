// Draws and dispatches of the Vulkan replay. vka_exec.c walks the records; state records land in the queue's vka_dstate (vka_state_op),
// and each draw resolves its program to shaders (vka_shader.c), opens the dynamic-rendering pass of the bound targets if none is open, takes a pipeline keyed on the state
// Vulkan cannot set dynamically here (vka_pso.c), writes set 0 from the binding records (vka_bind.c's walker: push descriptors when they fit, else a set from the submission
// slot's pool), sets the dynamic state and draws. The pass stays open across draws and closes at anything else (vka_rp_end), followed by a full barrier.
// What is not here yet, each logged once: SINT attachments and integer vertex formats (no variants), indexed and indirect transform feedback, line loops and quads through indirect draws,
// texel buffers, viewport swizzles that differ between viewports, indexed patch restart without device support
#if defined(__ANDROID__)
#include "vka_draw_ctx.h"
#include "base/plat_load.h"

VkCommandBuffer g_draw_cb;
static unsigned g_slot;
int g_prof, g_dyn_filter = 1, g_pass_keep = 1, g_vb_filter = 1;   // g_prof: this draw is timed (vka_draw)
extern int vka_samp_filter;   // set at device initialization
static int g_prof_all, g_prof_every;   // DM_VK_PROF: every draw timed; the pace line's sample (DM_VK_PACE_PROF): one draw in g_prof_every
int g_vin_skip = 1;             // DM_VK_VIN_SKIP (vin_build_kept)
int g_inst_on;   // DM_VK_INSTANCE (the instanced runs in vka_drawrun.c)
// The instanced runs' per-instance table is vertex input location INST_LOC at binding INST_BIND (vka_drawrun.c): valid only on a device whose maxVertexInputAttributes and
// maxVertexInputBindings are above them (Vulkan guarantees 16; Turnip and Qualcomm's driver report 32). Past a limit the driver's behaviour is undefined: DM_VK_INSTANCE
// on a Mali (PanVK) and a PowerVR phone stopped the game with SIGSEGV at the first instanced draw (#59, #228, #321: sig=11 addr=0x40c, the same place in each)
int inst_device_ok(void) {
    static int v = -1;
    if (v < 0) {
        v = V.props.limits.maxVertexInputAttributes > 30 && V.max_vin_bindings > 31;
        if (!v && VKA_ENV("DM_VK_INSTANCE", 0)) VRED("instanced draws are off: the device allows %u vertex input attributes and %u bindings, the runs need 31 and 32 (DM_VK_INSTANCE)", V.props.limits.maxVertexInputAttributes, V.max_vin_bindings);
    }
    return v;
}
static int g_vattr_clear = 1;   // DM_VK_VATTR_CLEAR: a BindVertexAttribState replaces the whole attribute state;
                                // 0 = the old merge, where the attributes past its count keep the earlier binds' formats and offsets
uint64_t vka_n_rp;   // render passes the draws opened (vka_exec.c replay statistics)
uint64_t g_draws, g_skipped, g_dispatches;
// Only skipped work updates these counters. A capture samples them at frame boundaries
// while the submission thread may still be recording, so derive its total from the same reads.
_Atomic uint64_t g_skip_kind[2][VKS_REASONS];
uint64_t vka_draw_skip_counts(vka_skip_counts *out) {
    uint64_t total = 0;
    for (int op = 0; op < 2; op++) for (int i = 0; i < VKS_REASONS; i++) {
        out->count[op][i] = atomic_load_explicit(&g_skip_kind[op][i], memory_order_relaxed);
        total += out->count[op][i];
    }
    return total;
}
uint64_t g_skip_dev[VKS_N];   // the skips the warning counts by cause (vka_skipwarn.h: the device's, shaders missing from the pack), also counted in g_skipped; read by vka_draw_skips
uint32_t g_claim_words;   // the draw's claim words (an upper bound of its primitives): 0 = its geometry shader takes no claim

// Whether draws and dispatches run. Without placed guest memory (an emulator's driver) the GPU sees no memory pool, so a game's draws would read nothing and only cost:
// pipeline compiles there take minutes each. Off there by default, on with placed memory; DM_VK_DRAW=0 / 1 overrides, the selftest turns them on for its own memory
static int g_force_draws;
void vka_draw_force(int on) { g_force_draws = on; }
int draws_on(void) {
    int env = VKA_ENV("DM_VK_DRAW", -1); if (env > 0) env = 1;
    int on = g_force_draws || (env >= 0 ? env : (V.placed || V.fd_alias));
    if (!on) VRED_ONCE("draws and dispatches are off (%s): their records are skipped; events, counters and fences still signal", env == 0 ? "DM_VK_DRAW=0" : "no placed guest memory, so the GPU would see no pool; DM_VK_DRAW=1 turns them on");
    return on;
}

// ---------- State ----------
void vka_dstate_reset(vka_dstate *d) {   // NVN's defaults
    memset(d, 0, sizeof *d); d->inited = 1; d->line_width = d->point_size = 1.0f;
    d->ms.enable = 1; d->sample_mask = 0xffff; d->shading.mode = 1;
    for (int i = 0; i < 8; i++) d->blend[i] = (blend_st){i, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD};
    d->color = (color_st){0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; d->chmask.mask = 0xffffffffu;
    d->poly = (poly_st){NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0};
    d->ds = (ds_st){0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS, 1, 1, 1, 1, 1, 1};
    d->st_vmask[0] = d->st_vmask[1] = d->st_wmask[0] = d->st_wmask[1] = 0xff; d->dr[1] = 1; d->b.samples = 1; for (int i = 0; i < 16; i++) d->drx[i][1] = 1;
    d->s_vfmt = vka_stamp(); d->s_vbuf = vka_stamp(); d->s_push = vka_stamp();
    for (int st = 0; st < VKA_NSTAGE; st++) { d->s_ssbo[st] = vka_stamp(); d->s_tex[st] = vka_stamp(); }
}
static _Atomic uint64_t g_stamp;
uint64_t vka_stamp(void) { return atomic_fetch_add_explicit(&g_stamp, 1, memory_order_relaxed) + 1; }
void vka_update_direct(const vka_bstate *, int, uint64_t, uint64_t, int, int, int);
static void handles_changed(vka_dstate *d, int st, int legacy, int kind, int first, int count) {
    uint64_t before = d->s_tex[st];
    d->s_tex[st] = vka_stamp() | (legacy ? RECORDED_HANDLES : before & RECORDED_HANDLES);
    if ((d->b.tex_base | d->b.samp_base) || (d->s_tex[st] & RECORDED_HANDLES))
        vka_update_direct(&d->b, st, before, d->s_tex[st], kind, first, count);
}
static void load_hook(void) { dm_fault_hook_register(plat_load_fault); }
static pthread_once_t load_once = PTHREAD_ONCE_INIT;
// Read a whole bind before touching state. A capture resolves only its private copy.
int vka_read_accel(const p_accel_bind *r, size_t bytes, uint64_t *out) {
    if (bytes < offsetof(p_accel_bind, addr) || r->stage > 8 || !r->n ||
        r->n > 32 || r->first > 32 - r->n) return 0;
    size_t len = r->n * sizeof *out;
    if (bytes != offsetof(p_accel_bind, addr) + len) return 0;
    if (r->src) {
        if (r->src > UINTPTR_MAX - len) return 0;
        pthread_once(&load_once, load_hook);
        if (plat_load64(out, (const uint64_t *)(uintptr_t)r->src, r->n) &&
            plat_mem_read(r->src, out, len)) return 0;
        late_host(LH_BIND, r->src, r->src, len);
    } else if (out != r->addr) memcpy(out, r->addr, len);
    return 1;
}
int vka_read_ranges(const p_deferred_ranges *r, size_t bytes, NVNbufferRange *out) {
    if (bytes < offsetof(p_deferred_ranges, range) || r->stage >= VKA_NSTAGE || !r->n ||
        r->n > 16 || r->first > 16 - r->n || r->storage > 1) return 0;
    size_t len = r->n * sizeof *out;
    if (bytes != offsetof(p_deferred_ranges, range) + len) return 0;
    if (r->src) {
        if (r->src > UINTPTR_MAX - len) return 0;
        pthread_once(&load_once, load_hook);
        if (plat_load64((uint64_t *)out, (const uint64_t *)(uintptr_t)r->src, 2u * r->n) &&
            plat_mem_read(r->src, out, len)) return 0;
        late_host(LH_BIND, r->src, r->src, len);
    } else if (out != r->range) memcpy(out, r->range, len);
    for (int i = 0; i < r->n; i++) out[i].size = (uint32_t)out[i].size;
    return 1;
}
// Keep the live read and its temporary array out of the common state switch.
static __attribute__((noinline)) void bind_deferred_ranges(vka_dstate *d, const void *a) {
    op_hdr hdr;
    memcpy(&hdr, (const uint8_t *)a - sizeof hdr, sizeof hdr);
    const p_deferred_ranges *r = a;
    NVNbufferRange ranges[16];
    if (hdr.size < sizeof hdr || !vka_read_ranges(r, hdr.size - sizeof hdr, ranges)) {
        d->bind_gen--;
        VRED_ONCE("invalid deferred buffer bind");
        return;
    }
    unsigned st = r->stage;
    vka_range *dst = r->storage ? d->b.ssbo[st] : d->b.ubo[st];
    for (int i = 0; i < r->n; i++)
        dst[r->first + i] = (vka_range){ranges[i].address, ranges[i].size};
    if (r->storage) d->s_ssbo[st] = vka_stamp();
    else {
        d->bind_gen--;  // like immediate uniform binds, only mark the changed slots
        d->ubo_dirty[st] |= ((1u << r->n) - 1) << r->first;
    }
}
// A deferred word belongs to the pools selected at replay. Keep its local IDs
// for later pool changes and give recorded-only playback the host IDs.
static inline uint64_t deferred_word(uint32_t word, uint32_t tb, uint32_t sb) {
    uint32_t host = word;
    if (word & 0xfffff) host += tb;
    if (word >> 20) host += sb << 20;
    return vka_direct_handle(word, host);
}
static void deferred_handles(const p_bind_handles *b, uint64_t *h, int n, const vka_bstate *s, int op) {
    uint32_t mask = op == OP_BIND_SAMP ? 0xfff00000u :
                    op == OP_BIND_IMG || b->first >= NVN_SEPTEX_SLOT0 ? 0xfffffu : UINT32_MAX;
    uint32_t tb = s->tex_base, sb = s->samp_base;
    uint64_t w[32];
    pthread_once(&load_once, load_hook);
    late_host(LH_BIND, b->src, b->src, sizeof *w * (uint64_t)n);
    if (plat_load64(w, (const uint64_t *)(uintptr_t)b->src, (uint64_t)n) && plat_mem_read(b->src, w, sizeof *w * (size_t)n)) {
        // A partially readable array still updates each accessible low word.
        for (int k = 0; k < n; k++) {
            uint32_t word;
            if (!plat_mem_read(b->src + sizeof *w * k, &word, sizeof word)) h[k] = deferred_word(word & mask, tb, sb);
            else h[k] = b->stage & VKA_LOCAL_STAGE ? b->h[k] : (uint32_t)b->h[k];
        }
        return;
    }
    if (!(tb | sb)) {
        for (int k = 0; k < n; k++) {
            uint32_t word = (uint32_t)w[k] & mask;
            h[k] = vka_direct_handle(word, word);
        }
    } else {
        for (int k = 0; k < n; k++) h[k] = deferred_word((uint32_t)w[k] & mask, tb, sb);
    }
}
static void conservative_state(vka_raster_state *s, int kind, const uint8_t *bytes) {
    uint32_t word;
    memcpy(&word, bytes, sizeof word);
    if (!nvn_cons_word_ok(kind, word)) return;
    if (kind == BIND_CONS_ENABLE) s->on = word;
    else if (kind == BIND_CONS_DILATE) s->quarters = word;
    else s->policy = word;
    s->flags &= 0x82;   // keep provoking vertex and representative fragment test
    if (!s->on) return;
    unsigned mode = s->policy & 3, precision = s->policy >> 2;
    if (!V.conservative || (mode == 2 && !V.cons_under)) {
        VRED_ONCE("conservative coverage mode unavailable");
        return;
    }
    if (!mode || precision > 3 || V.cons_size != 1.0f / (64u << precision))
        VRED_ONCE("conservative snap and uncertainty fixed by the host");
    if (mode == 2) {
        s->flags |= 5 << 4;
        return;
    }
    unsigned q = s->quarters;
    while (q && !vka_cons_quarters(q)) q--;
    if (q != s->quarters) VRED_ONCE("conservative dilation reduced to a supported quarter pixel");
    s->flags |= (q + 1) << 4;
}

int vka_state_op(vka_dstate *d, uint32_t op, const void *a) {
    if (!d->inited) vka_dstate_reset(d);
    if (op != OP_BIND_UBO && op != OP_BIND_UBO_SMALL) { d->bind_gen++; }
    switch (op) {
    case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: { int tex = op == OP_SET_TEX_POOL, b = nvn_dpool_base(((const p_set_pool *)a)->pool, tex); if (tex) d->b.tex_base = b; else d->b.samp_base = b; break; }
    case OP_BIND_PROGRAM: { const p_bind_program *b = a;
        if (b->stages & 0x20) d->cprog = b->prog;
        for (int st = 0; st < VKA_NSTAGE; st++) if (st != 5 && (b->stages >> st & 1)) d->bst[st] = b->prog;   // NVN binds per stage; 6 / 7: NVN2's task and mesh
        break; }
    case OP_BIND_STATE: {
        const p_bind_state *b = a; blend_st bs;
        switch (b->kind) {
        case 0: memcpy(&bs, b->bytes, sizeof bs); if ((unsigned)bs.target < sizeof d->blend / sizeof d->blend[0]) d->blend[bs.target] = bs; break;
        case 1: memcpy(&d->color, b->bytes, sizeof d->color); break;
        case 2: memcpy(&d->chmask, b->bytes, sizeof d->chmask); break;
        case 3: memcpy(&d->ms, b->bytes, sizeof d->ms); if (d->ms.sl_en) memcpy(d->ms_pos, b->bytes + sizeof d->ms, sizeof d->ms_pos); break;
        case 4: memcpy(&d->poly, b->bytes, sizeof d->poly); break;
        case 5: memcpy(&d->ds, b->bytes, sizeof d->ds); break;
        case 6: {
            float w; memcpy(&w, b->bytes, sizeof w);
            const float *range = V.props.limits.lineWidthRange;
            if (!V.wide_lines || !(w > 0) || !__builtin_isfinite(w)) w = 1.0f;
            else if (w < range[0]) w = range[0];
            else if (w > range[1]) w = range[1];
            d->line_width = w;
            break;
        }
        case BIND_POINT_SIZE: memcpy(&d->point_size, b->bytes, sizeof d->point_size); break;
        case 7: {
            uint32_t last; memcpy(&last, b->bytes, sizeof last);
            if (last && !V.provoking_last) VRED_ONCE("last provoking vertex requires per-pipeline VK_EXT_provoking_vertex");
            d->raster.flags = (d->raster.flags & 0xf0) | (last && V.provoking_last ? 2 : 0);
            break;
        }
        case BIND_CONS_ENABLE: case BIND_CONS_DILATE: case BIND_CONS_MODE:
            conservative_state(&d->raster, b->kind, b->bytes);
            break;
        case BIND_REPRESENTATIVE: {
            uint32_t on; memcpy(&on, b->bytes, sizeof on);
            if (on <= 1) d->raster.flags = (d->raster.flags & 0x7f) | (on && V.representative ? 0x80 : 0);
            break;
        }
        case 9: memcpy(&d->sample_mask, b->bytes, sizeof d->sample_mask); break;
        case BIND_RATE_PALETTE: { p_rate_palette p; memcpy(&p, b->bytes, sizeof p); if (!p.view) d->shading.pal = p; break; }
        case BIND_RATE_MODE: memcpy(&d->shading.mode, b->bytes, sizeof d->shading.mode); break;
        case BIND_RATE_IMAGE: memcpy(&d->shading.image, b->bytes, sizeof d->shading.image); if (VKA_ENV("DM_VK_RATE_LOG", 0) > 0) memcpy(&d->shading.tex, b->bytes + offsetof(p_rate_image, tex), sizeof d->shading.tex); break;
        case 8: {
            p_exclusive box; memcpy(&box, b->bytes, sizeof box);
            if (box.slot == 16) d->exclusive_on = box.x;
            else if (box.slot < 16) {
                d->exclusive[box.slot] = box;
                if (box.slot) VRED_ONCE("only viewport zero uses exclusive scissor");
            }
            break;
        }
        }
        break; }
    case OP_BIND_VATTR: { p_bind_vattr tmp; const p_bind_vattr *b = vattr_rec(a, &tmp); d->s_vfmt = vka_stamp();
        // The bind replaces the attribute state: shader inputs past its count read NVN's default attribute (vin_build).
        // Merging kept the attributes past the count from earlier binds, so such an input read another mesh's format and offset from this mesh's stream.
        if (b->first >= 0 && b->first + b->n <= 32) {   // NVN2: 32 attributes
            if (g_vattr_clear) { memset(d->attr, 0, sizeof d->attr); d->nattr = 0; }
            memcpy(&d->attr[b->first], b->st, 4 * (size_t)b->n); if (b->first + b->n > d->nattr) d->nattr = b->first + b->n;
        }
        break; }
    case OP_BIND_VSTREAM: { p_bind_vstream tmp; const p_bind_vstream *b = vstream_rec(a, &tmp); d->s_vfmt = vka_stamp(); if (b->first >= 0 && b->first + b->n <= 16) { memcpy(&d->stream[b->first], b->st, 8 * (size_t)b->n); if (b->first + b->n > d->nstream) d->nstream = b->first + b->n; } break; }
    case OP_BIND_VBUF: case OP_BIND_VBUF1: { p_bind_vbuf tmp; const p_bind_vbuf *b = vbuf_rec(op, a, &tmp); d->s_vbuf = vka_stamp(); if (b->first >= 0 && b->first + b->n <= 16) memcpy(&d->vbuf[b->first], b->r, sizeof *b->r * (size_t)b->n); break; }
    case OP_BIND_UBO: case OP_BIND_UBO_SMALL: { p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, a, &tmp); if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->index >= 0 && b->index < 16) { d->ubo_dirty[b->stage] |= 1u << b->index; d->b.ubo[b->stage][b->index] = (vka_range){b->addr, b->size}; } break; }
    case OP_BIND_SSBO: { p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, a, &tmp); if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->index >= 0 && b->index < 16) { d->b.ssbo[b->stage][b->index] = (vka_range){b->addr, b->size}; d->s_ssbo[b->stage] = vka_stamp(); } break; }
    case OP_BIND_TEX: case OP_BIND_TEX1: { p_bind_handles t1; const p_bind_handles *b = bind_rec(op, a, &t1);
        int n = op == OP_BIND_TEX1 ? 1 : bind_handles_count(b);
        if (n < 0) { VRED_ONCE("texture bind handles exceed their recorded payload"); break; }
        int local = b->stage & VKA_LOCAL_STAGE, stage = b->stage & ~VKA_LOCAL_STAGE;
        if ((unsigned)stage >= VKA_NSTAGE || b->first < 0 || b->first > VKA_NTEX - n) break;
        uint64_t *dst = &d->b.tex[stage][b->first];
        if (op == OP_BIND_TEX1) {
            dst[0] = vka_direct_handle(bind_tex1_handle(a), (uint32_t)b->h[0]);
        } else if (b->defer && b->src && n) {
            deferred_handles(b, dst, n, &d->b, op);
        } else if (local) {
            if (n == 1) dst[0] = b->h[0];
            else memcpy(dst, b->h, sizeof *dst * (size_t)n);
        } else {
            for (int k = 0; k < n; k++) dst[k] = (uint32_t)b->h[k];
        }
        handles_changed(d, stage, !local && op != OP_BIND_TEX1, DMSH_VK_KIND_TEX, b->first, n);
        break; }
    case OP_BIND_SAMP: case OP_BIND_IMG: {
        const p_bind_handles *b = a;
        int n = bind_handles_count(b);
        if (n < 0) break;
        int stage = b->stage & ~VKA_LOCAL_STAGE, limit = op == OP_BIND_SAMP ? 128 : 32;
        if ((unsigned)stage >= VKA_NSTAGE || b->first < 0 || b->first > limit - n) break;
        uint64_t *dst = op == OP_BIND_SAMP ? d->b.samp[stage] : d->b.img[stage];
        if (b->defer && b->src && n) deferred_handles(b, dst + b->first, n, &d->b, op);
        else if (b->stage & VKA_LOCAL_STAGE) memcpy(dst + b->first, b->h, sizeof *dst * (size_t)n);
        else for (int k = 0; k < n; k++) dst[b->first + k] = (uint32_t)b->h[k];
        handles_changed(d, stage, !(b->stage & VKA_LOCAL_STAGE), op == OP_BIND_SAMP ? DMSH_VK_KIND_SAMP : DMSH_VK_KIND_IMG, b->first, n);
        break; }
    case OP_STENCIL: { const p_stencil *b = a;
        for (int f = 0; f < 2; f++) if (b->face & (1 << f)) { if (b->which == 0) d->st_vmask[f] = (uint32_t)b->value_mask; else if (b->which == 1) d->st_wmask[f] = (uint32_t)b->mask; else d->st_ref[f] = (uint32_t)b->ref; }
        break; }
    case OP_POLY_OFFSET: d->po = *(const p_poly_offset *)a; break;
    case OP_VIEWPORTS: {
        const p_viewports *b = a;
        if ((unsigned)b->first > 16 || (unsigned)b->n > 16u - (unsigned)b->first) break;
        for (int i = 0; i < b->n; i++) {
            memcpy(d->vp[b->first + i], b->v[i], sizeof d->vp[0]);
            d->vp_origin[b->first + i] = (uint8_t)b->origin;
            d->vp_mask |= 1u << (b->first + i);
        }
        break; }
    case OP_DEPTH_RANGE: { const p_depth_range *b = a; d->dr[0] = b->n; d->dr[1] = b->f; break; }
    case OP_VP_ARRAY: { const p_vp_array *b = a; if (b->first < 1 || b->n < 0 || b->first + b->n > 16) break;
        for (int i = 0; i < b->n; i++) { if (b->depth) d->drx[b->first + i][0] = b->v[i].dr.n, d->drx[b->first + i][1] = b->v[i].dr.f; else d->scx[b->first + i] = b->v[i].sc, d->scx_mask |= 1u << (b->first + i); }
        break; }
    case OP_DEPTH_CLAMP: d->depth_clamp = ((const p_depth_clamp *)a)->on; break;
    case OP_DEPTH_BOUNDS: d->dbnd = *(const p_depth_bounds *)a; break;
    case OP_VP_SWIZZLE: { const p_vp_swizzle *b = a; if (b->first >= 0 && b->first + b->n <= 16) memcpy(d->vp_sw[b->first], b->sw, 4 * (size_t)b->n); break; }
    case OP_BLEND_COLOR: memcpy(d->blend_color, ((const p_blend_color *)a)->rgba, 16); break;
    case OP_ALPHA_REF: d->alpha_ref = ((const p_alpha_ref *)a)->ref; break;
    case OP_PUSH_CONST: { const p_push_const *b = a; if (nvn_push_write(&d->b.push, b->compute, b->offset, b->data, b->size)) d->s_push = vka_stamp(); break; }
    case OP_TF_BIND: break;
    case OP_TF_STATE: { const p_tf_state *b = a; d->tf_on = b->what == 0 || b->what == 3; break; }
    case OP_PRIM_RESTART: d->restart = *(const p_prim_restart *)a; break;
    case OP_RAST_DISCARD: d->rast_discard = ((const p_rast_discard *)a)->on; break;
    case OP_BIND_ACCEL: {
        const p_accel_bind *r = a;
        op_hdr hdr;
        uint64_t addr[32];
        memcpy(&hdr, (const uint8_t *)a - sizeof hdr, sizeof hdr);
        if (hdr.size < sizeof hdr || !vka_read_accel(r, hdr.size - sizeof hdr, addr)) {
            VRED_ONCE("invalid acceleration structure binding");
            break;
        }
        unsigned st = r->stage;
        memcpy(d->b.accel[st] + r->first, addr, 8u * r->n);
        d->b.accel_bound[st] |= (UINT32_MAX >> (32 - r->n)) << r->first;
        if (st < VKA_NSTAGE) d->s_tex[st] = vka_stamp() | (d->s_tex[st] & RECORDED_HANDLES);
        break;
    }
    case OP_BIND_MESSAGE: {
        op_hdr hdr;
        memcpy(&hdr, (const uint8_t *)a - sizeof hdr, sizeof hdr);
        if (hdr.size != sizeof hdr + sizeof(p_msg_bind)) { VRED_ONCE("bad message bind size"); break; }
        p_msg_bind p;
        memcpy(&p, a, sizeof p);
        if (!nvn_resolve_message_bind(&p)) { VRED_ONCE("invalid message descriptor at replay"); break; }
        d->b.message[p.stage].address = p.dst.target;
        d->b.message[p.stage].value = p.value;
        d->b.message_bound |= 1u << p.stage;
        if (p.stage < VKA_NSTAGE && p.stage != 5) d->s_ssbo[p.stage] = vka_stamp();
        break;
    }
    case OP_BIND_RANGES: bind_deferred_ranges(d, a); break;
    case OP_TESS_INNER: memcpy(d->patch_levels + 4, a, sizeof(p_tess_inner)); d->patch_set |= 2; break;
    case OP_TESS_OUTER: memcpy(d->patch_levels, a, sizeof(p_tess_outer)); d->patch_set |= 1; break;
    case OP_PATCH_SIZE: d->patch_size = ((const p_patch_size *)a)->size; break;   // a patch draw's control points (key_topology, patch_draw_ok)
    default: return 0;
    }
    return 1;
}

// ---------- Static buffers: zeros, a write sink, the support buffer, absent vertex inputs' defaults ----------
vka_span g_zero, g_sink, g_support, g_vdef;   // g_vdef: vka_vdef.h (vin_build); g_zero stays all zero for the unbound descriptors and streams
int statics(void) {
    static int ok = -1; if (ok >= 0) return ok;
    ok = vka_static(65536, V.ub_align > V.sb_align ? V.ub_align : V.sb_align, &g_zero) && vka_static(65536, V.sb_align, &g_sink) && vka_static(VKA_SUPPORT_SIZE, V.ub_align, &g_support) && vka_static(VKA_VDEF_SIZE, 16, &g_vdef);
    if (ok) { memset(g_zero.ptr, 0, 65536); memset(g_sink.ptr, 0, 65536); vka_support_fill(g_support.ptr, VKA_SUPPORT_SIZE); vka_vdef_fill(g_vdef.ptr); }
    return ok;
}

// ---------- Descriptor sets that do not fit a push (per submission slot) ----------
enum { NSLOT = VKA_NSLOT, MAXPOOLS = 64 };
static VkDescriptorPool g_dp[NSLOT][MAXPOOLS];
static int g_ndp[NSLOT];   // the pools a submission took, the last one in use
static uint64_t g_dp_freev[NSLOT * MAXPOOLS];
static vksh_list g_dp_free = {.v = g_dp_freev, .cap = NSLOT * MAXPOOLS};   // those of finished submissions (vka_share.h)
_Static_assert(sizeof(VkDescriptorPool) == sizeof(uint64_t), "vka_share.h keeps handles as 64 bits");
void vka_draw_slot_done(unsigned slot) {   // recording thread; the GPU is done with the slot's submission
    for (int i = 0; i < g_ndp[slot]; i++) { vk.vkResetDescriptorPool(V.dev, g_dp[slot][i], 0); vksh_give(&g_dp_free, (uint64_t)g_dp[slot][i]); }   // (as many places as pools there can be)
    g_ndp[slot] = 0;
}
void vka_draw_sub_begin(VkCommandBuffer cb, unsigned slot) {
    g_draw_cb = cb; g_slot = slot % NSLOT; vka_dyn_invalidate();
    rp_miss_reset();
    { void vka_mem_rec_thread(void); vka_mem_rec_thread(); }   // the address lookups' cache outside TLS for the recording thread (vka_mem.c)
    drv_memo_reset();   // the last submission's scratch spans go with its fence
    g_prof_all = VKA_ENV("DM_VK_PROF", 0) != 0; g_prof = g_prof_all; g_prof_every = VKA_ENV("DM_VK_PACE_LOG", 5000) > 0 ? VKA_ENV("DM_VK_PACE_PROF", 16) : 0; g_dyn_filter = VKA_ENV("DM_VK_DYN_FILTER", 1); g_pass_keep = VKA_ENV("DM_VK_PASS_KEEP", 1); g_vb_filter = VKA_ENV("DM_VK_VB_FILTER", 1); g_inst_on = VKA_ENV("DM_VK_INSTANCE", 0) && inst_device_ok();   // live: from this submission
    static uint32_t settings_gen;
    uint32_t gen = atomic_load_explicit(&vka_env_gen, memory_order_acquire);
    if (gen != settings_gen) {
        if (!settings_gen) stage_writer_init();
        vka_direct_pools = VKA_ENV("DM_VK_DIRECT_POOLS", 1) != 0;
        V.tf_barrier = VKA_ENV("DM_VK_TF_BARRIER", 0);
        vka_samp_raw = VKA_ENV("DM_VK_SAMP_RAW", 1) != 0;
        settings_gen = gen;
    }
    g_vin_skip = VKA_ENV("DM_VK_VIN_SKIP", 1);
    g_vattr_clear = VKA_ENV("DM_VK_VATTR_CLEAR", 1);
    { uint64_t p = vksh_surplus(&g_dp_free, now_ns()); if (p && vk.vkDestroyDescriptorPool) vk.vkDestroyDescriptorPool(V.dev, (VkDescriptorPool)p, NULL); }
    vka_pso_save(0);
    static int ph;
    if (!ph && statics()) {   // the placeholders are made here, outside any pass (their first use records a clear): for a device without null descriptors, and for sets (set_no_nulls)
        ph = 1; static const uint8_t dims[] = {1, 2, 3, 1 | DMSH_VK_DIM_ARRAY, 3 | DMSH_VK_DIM_ARRAY};
        for (size_t i = 0; i < sizeof dims; i++) for (int c = 0; c < 3; c++) { VkImageView v = placeholder(dims[i] | (c == 1 ? DMSH_VK_DIM_SINT : c == 2 ? DMSH_VK_DIM_UINT : 0), 0); if (!i) vka_pool_zero[c] = v; }
    }
}
VkDescriptorSet vka_set_alloc(VkDescriptorSetLayout l) {
    for (int next = 0;;) {
        int i = g_ndp[g_slot] - 1;
        if (i < 0 || next) {
            next = 0; i++;
            if (i == MAXPOOLS) { VRED_ONCE("descriptor pools exhausted in one submission"); return VK_NULL_HANDLE; }
            VkDescriptorPoolSize ps[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8192}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
                                         {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1024}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
                                         {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 256}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 256}};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1024, .poolSizeCount = sizeof ps / sizeof *ps, .pPoolSizes = ps};
            if (!(g_dp[g_slot][i] = (VkDescriptorPool)vksh_take(&g_dp_free)) && vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &g_dp[g_slot][i])) { VRED_ONCE("descriptor pool not made"); return VK_NULL_HANDLE; }
            g_ndp[g_slot]++;
        }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_dp[g_slot][i], .descriptorSetCount = 1, .pSetLayouts = &l};
        VkDescriptorSet s; VkResult r = vk.vkAllocateDescriptorSets(V.dev, &ai, &s);
        if (!r) return s;
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) { VRED_ONCE("vkAllocateDescriptorSets %d", r); return VK_NULL_HANDLE; }
        next = 1;
    }
}

// The draws of a frame by the size of the pass they are in, for a long frame's line (vka_perf.c): a frame with twice the usual draws says where they went. A draw outside a
// pass counts to the pass before it
static struct { uint32_t w, h, layers, colors, passes, draws; } g_rpd[24];
static int g_rpd_n, g_rpd_cur = -1;
static uint64_t g_rpd_d0;
void rpd_begin(uint32_t w, uint32_t h, uint32_t layers, uint32_t colors) {   // colors 0: depth only; w 0: none (the frame ends)
    uint64_t d; mtl_stats(NULL, &d);
    int c = g_rpd_cur; if (c >= 0) g_rpd[c].draws += (uint32_t)(d - g_rpd_d0);
    g_rpd_d0 = d; g_rpd_cur = -1;
    if (!w) return;
    int i = 0; while (i < g_rpd_n && (g_rpd[i].w != w || g_rpd[i].h != h || g_rpd[i].layers != layers || g_rpd[i].colors != colors)) i++;
    if (i == g_rpd_n) { if (i == (int)(sizeof g_rpd / sizeof *g_rpd)) return; g_rpd_n++; g_rpd[i] = (typeof(g_rpd[0])){w, h, layers, colors, 0, 0}; }
    g_rpd[i].passes++; g_rpd_cur = i;
}
void vka_rp_draws(char *out, size_t n) {   // the five sizes with the most draws since the last call; n 0: only starts over
    rpd_begin(0, 0, 0, 0);
    for (int k = 0; n && k < 5; k++) {
        int m = -1; for (int i = 0; i < g_rpd_n; i++) if (g_rpd[i].draws && (m < 0 || g_rpd[i].draws > g_rpd[m].draws)) m = i;
        if (m < 0) break;
        int c = snprintf(out, n, "%s%ux%ux%u %s %u in %u", k ? ", " : "; draws by pass size: ", g_rpd[m].w, g_rpd[m].h, g_rpd[m].layers, g_rpd[m].colors ? "colour" : "depth", g_rpd[m].draws, g_rpd[m].passes);
        g_rpd[m].draws = 0; if (c < 0 || (size_t)c >= n) break;
        out += c; n -= (size_t)c;
    }
    g_rpd_n = 0;
}
int g_pt_ph;
// A new shader set gets a new serial. Keep resolved stages across draws without the program table lock.
static struct { uint64_t serial; vka_progsh ps; } g_pm[64];
int resolve(const prog_t *p, int st, vka_shader **out, unsigned *bad) {
    *out = NULL; if (!p) return 1;
    vka_progsh ps;
    uint64_t sr = p->serial; typeof(g_pm[0]) *m = &g_pm[(sr ^ sr >> 6) & 63];
    if (sr && m->serial == sr && (!m->ps.layer_gen || m->ps.layer_gen == vka_layer_gen())) ps = m->ps;
    else { if (!vka_prog_shaders(p, &ps)) return 0; if (sr) { m->serial = sr; m->ps = ps; } }
    if (ps.bad & VKA_BAD_MISSING) {
        vka_layer_want(p);
        // BindProgram selects each stage independently. A missing sibling may have been unbound or replaced.
        if (ps.sh[st]) ps.bad &= ~VKA_BAD_MISSING;
    }
    if (ps.bad & (1u << st | VKA_BAD_MISSING)) { *bad |= 1u << st | (ps.bad & VKA_BAD_MISSING) | (vks_stays_missing(ps.miss_s, (uint32_t)(now_ns() / 1000000000ull)) ? VKA_BAD_STAYS : 0); return 1; }   // (VKA_BAD_MISSING kept: not the device's cause)
    *out = ps.sh[st]; return 1;
}
typedef struct { uint64_t pt[9], ps[6], n, tot; } dprof;
static void dprof_take(dprof *last, dprof *d) {   // the timed draws since the reader's last reading
    dprof c; memcpy(c.pt, g_prof_t, sizeof c.pt); memcpy(c.ps, g_prof_s, sizeof c.ps); c.n = g_prof_n; c.tot = g_prof_tot;
    for (int i = 0; i < 9; i++) d->pt[i] = c.pt[i] - last->pt[i];
    for (int i = 0; i < 6; i++) d->ps[i] = c.ps[i] - last->ps[i];
    d->n = c.n - last->n; d->tot = c.tot - last->tot; *last = c;
}
static double tick_us(void) { uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return 1e6 / (double)f; }
static const char *g_pt_nm[8] = {"resolve", "layout", "images+pass+key", "vertex input", "pipeline", "sets", "vertex buffers+dynamic", "draw"};
void vka_draw_prof(char *b, size_t n, double draws) {
    static dprof last; dprof d; dprof_take(&last, &d);
    if (!g_prof_all || draws <= 0 || !d.n) { if (n) b[0] = 0; return; }
    double us = tick_us() / (double)d.n;
    const char **nm = g_pt_nm;
    size_t o = 0; for (int i = 0; i < 8 && o < n; i++) o += snprintf(b + o, n - o, "%s%s %.2f", i ? ", " : "", nm[i], d.pt[i] * us);
    if (o < n) o += snprintf(b + o, n - o, "; pushes %.0f%% skipped as the last one", g_pd_skip + g_pd_push ? 100.0 * g_pd_skip / (double)(g_pd_skip + g_pd_push) : 0.0);
    g_pd_skip = g_pd_push = 0;
    if (o < n) o += snprintf(b + o, n - o, "; sets: walk %.2f, writes %.2f (driver segments %.2f, %.1f images %.2f), push %.2f", d.ps[0] * us, d.ps[1] * us, d.ps[3] * us, d.ps[5] / (double)d.n, d.ps[4] * us, d.ps[2] * us);
    if (g_inst_on && o < n) o += snprintf(b + o, n - o, "; instanced runs %llu (%.1f draws joined each, %.0f%% of them without the walk), %llu fell back to single draws",
                                          (unsigned long long)g_inst_runs, g_inst_runs ? (double)g_inst_joined / (double)g_inst_runs : 0.0,
                                          g_inst_joined ? 100.0 * (double)g_inst_fast / (double)g_inst_joined : 0.0, (unsigned long long)g_inst_falls);
    g_inst_runs = g_inst_joined = g_inst_fast = g_inst_falls = 0;
}
// The pace line's view of the draw path (vka_perf.c pace_tick, on the recording thread): the timed draws' mean per draw (us) and by phase, and the shortcuts' shares.
// *draw_us: the mean whole time of a draw (0: none timed)
void vka_draw_pace(char *b, size_t n, double *draw_us) {
    static dprof last; static uint64_t vk0, vb0, vk1, vb1, dh0, dm0, ds0;
    dprof d; dprof_take(&last, &d);
    uint64_t vk = g_vin_kept - vk0, vb = g_vin_built - vb0, bk = g_vb_kept - vk1, bb = g_vb_bound - vb1, dh = g_dm_hit - dh0, dm = g_dm_miss - dm0, ds = g_dm_stamp - ds0;
    vk0 = g_vin_kept; vb0 = g_vin_built; vk1 = g_vb_kept; vb1 = g_vb_bound; dh0 = g_dm_hit; dm0 = g_dm_miss; ds0 = g_dm_stamp;
    *draw_us = 0; if (n) b[0] = 0;
    size_t o = 0;
    if (d.n) {
        double us = tick_us() / (double)d.n; *draw_us = d.tot * us;
        o += (size_t)snprintf(b + o, n - o, "draw path %.2f us a draw (1 in %d timed:", d.tot * us, g_prof_all ? 1 : g_prof_every);
        for (int i = 0; i < 8 && o < n; i++) o += (size_t)snprintf(b + o, n - o, " %s %.2f%s", g_pt_nm[i], d.pt[i] * us, i < 7 ? "," : "");
        if (o < n) o += (size_t)snprintf(b + o, n - o, "; sets: walk %.2f, writes %.2f (%.1f images %.2f, driver segments %.2f), push %.2f)", d.ps[0] * us, d.ps[1] * us, d.ps[5] / (double)d.n, d.ps[4] * us, d.ps[3] * us, d.ps[2] * us);
    }
    uint64_t sh, sm; vka_slot_stats(&sh, &sm);
    if (sh + sm && o < n) o += (size_t)snprintf(b + o, n - o, "%stextures kept from the draw before %.0f %% (DM_VK_BIND_SLOTS)", o ? "; " : "", 100.0 * sh / (double)(sh + sm));
    if (o < n) o += (size_t)snprintf(b + o, n - o, "%svertex input kept %.0f %% (DM_VK_VIN_SKIP), vertex buffers kept %.0f %%, driver segments %.0f %% by their inputs (DM_VK_DRV_STAMP) of %.0f %% bound again",
                                      o ? "; " : "", vk + vb ? 100.0 * vk / (double)(vk + vb) : 0.0, bk + bb ? 100.0 * bk / (double)(bk + bb) : 0.0, dh ? 100.0 * ds / (double)dh : 0.0, dh + dm ? 100.0 * dh / (double)(dh + dm) : 0.0);
}
_Static_assert(offsetof(vka_dstate, b) == 0, "binding state starts the draw state");
#include "vka_memu_record.h"
#undef vka_walk
// DM_VK_SHADER_STATS=2 (live): also one "shader used:" line for each shader the first time a draw or dispatch uses it since the start, so a test run says which shaders it covered
void shaders_used(vka_shader *const sh[8]) {
    static uint64_t seen[1 << 15]; static const char *const st[8] = {"vs", "fs", "gs", "tcs", "tes", "cs", "task", "mesh"};
    for (int i = 0; i < 8; i++) if (sh[i] && vka_first_use(seen, sizeof seen / sizeof *seen, sh[i]->key)) VLOG("shader used: %s %016llx", st[i], (unsigned long long)sh[i]->key);
}
// A draw, timed when it is DM_VK_PROF's (every draw) or the pace line's sample (one in DM_VK_PACE_PROF, default 16: ten counter reads in a timed draw, none in the others)
void vka_draw(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    if (d->tf_on && !d->rast_discard && !(dw && dw->prim == NVN_PRIM_MESH) && vka_tf_enabled()) {   // captured without rasterizing (vka_tf.c), then drawn
        // ponytail: a vertex shader that writes memory runs twice; its atomics count twice
        d->rast_discard = 1; d->bind_gen++; vka_draw(d, rt, has_rt, sc, has_sc, dw, di);
        d->rast_discard = d->tf_on = 0; d->bind_gen++; vka_draw(d, rt, has_rt, sc, has_sc, dw, di);
        d->tf_on = 1; d->bind_gen++;
        return;
    }
    static int tick;
    if (!g_prof_all && (g_prof_every <= 0 || ++tick < g_prof_every)) { draw_body(d, rt, has_rt, sc, has_sc, dw, di); return; }
    tick = 0; g_prof = 1; g_pt_ph = -1;
    uint64_t t0 = cntvct();
    draw_body(d, rt, has_rt, sc, has_sc, dw, di);
    g_prof_tot += cntvct() - t0; g_prof_n++; g_prof = g_prof_all;
}
// The attachmentless capture pass must end even if its pipeline or bindings fail.
static void tf_close(int *capture) {
    if (*capture) {
        vka_rp_end();
        if (*capture < 0) vka_tf_gather();   // only once the draw that produced the scratch records was actually recorded
        vka_tf_count();
    }
}
static void index_release(uint32_t **p) {
    if (*p) free(*p);
}

// Facility trial: snapshot the two read-only lighting bindings in GPU command order.
static int facility_lighting_snapshot(const vka_shader *fs, lighting_snapshot *snapshot) {
    unsigned binding;
    if (fs->key == UINT64_C(0x56514281c3b09241)) binding = 265;
    else if (fs->key == UINT64_C(0x4310d72f2af6ca20)) binding = 264;
    else return 1;

    for (int i = 0; i < g_wk.n[1]; i++) {
        const vka_res *r = &g_wk.r[1][i];
        if (r->binding != binding || r->what != VKA_R_BUF || r->desc != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
            || r->size != 80 * 1024 || (r->flags & DMSH_VK_BF_RW)) continue;
        VkDescriptorBufferInfo source;
        vka_span copy;
        uint64_t physical;
        if (!ssbo_desc(r->addr, r->size, &source, &physical) || source.range != r->size
            || !vka_scratch(source.range, V.sb_align, &copy)) {
            VRED_ONCE("Facility GPU lighting snapshot: buffer range or submission scratch unavailable");
            return 0;
        }
        vka_draw_run_break();
        vka_rp_end();   // flush the current pass and any deferred writes before reading guest memory
        vka_barrier(g_draw_cb);
        VkBufferCopy region = {source.offset, copy.off, source.range};
        vk.vkCmdCopyBuffer(g_draw_cb, source.buffer, copy.buf, 1, &region);
        // Make the copy visible to the shader and finish reading the source before later writes to it.
        vka_barrier(g_draw_cb);
        *snapshot = (lighting_snapshot){{copy.buf, copy.off, source.range}, (uint32_t)i};
        return 1;
    }
    return 1;
}

static int draw_resources(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    if (!draw_images(x)) return 0;
    uint64_t tstats = 0;   // DM_VK_TEX_STATS: this draw's fragment shader, its inputs' level 0 scanned and logged
    if (sh[1] && !d->rast_discard && ((vka_nan_on() >= 2 && vka_nan_probe(sh[1]->key)) || (vka_texstats_probe(sh[1]->key) && (tstats = sh[1]->key)))) {   // DM_VK_NANSCAN_FS: this draw's sampled textures, scanned before it
        draw_probe(x, tstats);
    }
    x->lighting = (lighting_snapshot){0};
    if (sh[1] && !d->rast_discard && !facility_lighting_snapshot(sh[1], &x->lighting)) { DRAW_COUNT_SKIP(1870, VKS_OTHER); return 0; }
    memset(&x->k, 0, V.vin_dyn ? offsetof(vka_gkey, va) : sizeof x->k);   // (va, vb: only without vertex input dynamic state, vin_build; the pipeline lookup reads no further then)
    return 1;
}

void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    draw_ctx ctx;
    draw_ctx *x = &ctx;
    x->d = d; x->rt = rt; x->has_rt = has_rt; x->sc = sc; x->has_sc = has_sc;
    x->dw = x->dw0 = dw; x->di = x->di0 = di;
    x->capture = 0;
    x->tint.d = NULL;
    x->prepared_indices = NULL;
    if (!draw_prepare(x)) goto done;
    if (!draw_resources(x)) goto done;
    if (!draw_inputs(x)) goto done;
    if (!draw_open_pass(x)) goto done;
    if (!draw_pipeline(x)) goto done;
    if (!draw_bind(x)) goto done;
    if (!draw_dynamic(x)) goto done;
    draw_commands(x);
done:
    index_release(&x->prepared_indices);
    if (x->tint.d) tint_restore(&x->tint);
    tf_close(&x->capture);
}

int dm_sdk_ounce(void);
static int g_nvn2 = -1;
void vka_set_nvn2(int on) { g_nvn2 = on != 0; }
int vka_nvn2(void) { if (g_nvn2 < 0) g_nvn2 = dm_sdk_ounce(); return g_nvn2; }   // first called at a dispatch or a capture, after the modules are loaded
// A compute shader's float storage images bound to textures viewed in an integer format (Ocarina of Time packs RGB9E5 and R11G11B10 texels into integer bits and stores them
// through R32_UINT texture views, agl_ndsr_vr_light a335c1db6270c355): on the Switch the shader's registers are written as the bound format's integers, bit for bit. The
// translator types such an image float (its format is not in the shader facts), and a float view of the same size in its place (vka_tex.c class_twin) converts the bits as
// floats. So the dispatch uses a pipeline whose module has those images retyped to the texture's class (vka_shader_img_module), and their records ask for views of that class.
// From the walk (walk_all, just before). The dispatch's one pipeline: the retyped one when some image is retyped, else (or when the retyped module cannot be made) the base
// one; VK_NULL_HANDLE while the one it needs is made in the background (vka_pso_wait set: the caller skips the dispatch). Only that pipeline is asked for: until 2026-11-19
// the base pipeline was obtained first and the retyped one after it, so a dispatch with retyped images had its base pipeline made too, never dispatched, and on the
// frame path (DM_VK_CS_ASYNC) its retyped pipeline was queued only once the base one was there: two compiles in a row before a first-use effect showed (Pokemon Pokopia on
// Turnip v32: 4fb03a033366f0b2 1196 ms, then 1183 ms). DM_VK_IMG_RETYPE=0: never retyped (the class twin views, as before)
// Buffer textures bound as texel buffers (vka_tbuf.c) too: their views are of the texture's own format, so a float image over an R32_UINT one read the counts it holds converted
// (Orbitals: Unreal's Niagara draw-argument compute 742f0130cd7af9e4 read a particle count of 75 from its RWBuffer<uint> as 0x37160000, 75 x 2^-23, and wrote that as the
// instance count of an indexed indirect draw: 924 million quads, a GPU timeout seconds into the first area)
static int g_cs_typed;   // cs_pipe's last pipeline has retyped images
VkPipeline cs_pipe(vka_shader *cs, const vka_layout *lay) {
    uint64_t um = 0, sm = 0, fm = 0; vka_res *r = g_wk.r[5]; g_cs_typed = 0;
    if (VKA_ENV("DM_VK_IMG_RETYPE", 1)) {
        if (V.tex_raw) g_cs_typed = raw_classes(5);   // (as in tex_masks)
        for (int i = 0; i < g_wk.n[5]; i++) {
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
        uint64_t mixed = (um & sm) | ((um | sm) & fm); um &= ~mixed; sm &= ~mixed;   // (an array binding with elements of more than one class keeps its float type)
    }
    if ((um | sm) && vka_shader_img_ok(cs, um, sm)) {
        VkPipeline q = vka_cs_pipeline_img(cs, lay, um, sm);
        if (q) {
            for (int i = 0; i < g_wk.n[5]; i++) if ((r[i].what == VKA_R_IMG || r[i].what == VKA_R_TEX) && r[i].binding < 64 && ((um | sm) >> r[i].binding & 1)) r[i].dim |= um >> r[i].binding & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
            g_cs_typed = 1;
        }
        return q;   // A pending or refused pipeline cannot be replaced by one that reads integer bits as floats.
    }
    return vka_cs_pipeline_frame(cs, lay);   // (VK_NULL_HANDLE while being made in the background, DM_VK_CS_ASYNC: the dispatch skipped)
}
#ifdef NX_FSR4_LITE
#endif
uint64_t vka_frame(void);
void vka_draw_stats(uint64_t *draws, uint64_t *skipped, uint64_t *dispatches, uint64_t *pipelines) {
    if (draws) *draws = g_draws; if (skipped) *skipped = g_skipped; if (dispatches) *dispatches = g_dispatches; if (pipelines) *pipelines = 0;
}
// The device-caused skips by cause, the draws and dispatches that ran and every other skip (vka_skipwarn.h), for the skipped-work warning (vka_exec.c mtl_set_frame)
void vka_draw_skips(uint64_t dev[VKS_N], uint64_t *work, uint64_t *other) {
    uint64_t t = 0; for (int i = 0; i < VKS_N; i++) { dev[i] = g_skip_dev[i]; t += dev[i]; }
    *work = g_draws + g_dispatches; *other = g_skipped > t ? g_skipped - t : 0;
}

// Index data and draw commands. Count and mark the results once across all scissor parts.
#include "vka_memu_record.h"
#undef vka_walk

// Generated primitives and widened bytes need the CPU view. A virtual pool
// reserves addresses only. Apply deferred writes to each placed physical run.
static int index_cpu_read(uint64_t addr, uint8_t *out, size_t n) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (nvn_sparse_buffer_candidate(addr)) {
        uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), fin = nvn_pool_fin();
        uint64_t left = nvn_sparse_index_remaining(addr);
        if (left) {
            if (n > left || n > NVN_INDEX_GATHER_BYTES || addr > UINT64_MAX - n) return 0;
            unsigned runs = 0;
            for (size_t pos = 0; pos < n;) {
                VkBuffer b; VkDeviceSize off; uint64_t p;
                if (runs++ == NVN_INDEX_GATHER_RUNS) return 0;
                uint64_t k = vka_buffer_run(addr + pos, n - pos, &b, &off, &p);
                if (!k || p == addr + pos || !vka_tex_generated_indices(p, out + pos, k)) return 0;
                pos += k;
            }
            return sg == nvn_sparse_gen() && mg == vka_mem_gen() && fin == nvn_pool_fin();
        }
    }
    return vka_tex_generated_indices(addr, out, n);
#else
    return cpu_read(addr, out, n);
#endif
}

// The guest indices of an indexed draw as 32-bit values (the CPU's view): for primitives Vulkan has no topology for and 8-bit indices on a device without them
uint32_t *read_indices(uint64_t addr, int itype, uint32_t count) {
    size_t isz = itype == 0 ? 1 : itype == 1 ? 2 : 4; uint8_t *raw = malloc(isz * count + 4); uint32_t *o = malloc(4 * (size_t)count + 4);
    if (!raw || !o || !index_cpu_read(addr, raw, isz * count)) { free(raw); free(o); return NULL; }
    late_host(LH_INDEX, addr, addr, isz * count);
    for (uint32_t i = 0; i < count; i++) o[i] = isz == 1 ? raw[i] : isz == 2 ? ((uint16_t *)raw)[i] : ((uint32_t *)raw)[i];
    free(raw); return o;
}
// The index buffer the command buffer holds: bound again only when it changes (DM_VK_VB_FILTER), forgotten with the dynamic state
static struct { int valid; VkBuffer b; VkDeviceSize o; VkIndexType t; } IB;
static uint32_t ib_cut;   // UINT32_MAX means the bound width's default marker
static void ib_bind(VkBuffer b, VkDeviceSize o, VkIndexType t) {
    if (IB.valid && g_vb_filter && IB.b == b && IB.o == o && IB.t == t) return;
    vk.vkCmdBindIndexBuffer(g_draw_cb, b, o, t); ib_cut = UINT32_MAX; IB.valid = 1; IB.b = b; IB.o = o; IB.t = t;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
typedef struct { VkCommandBuffer cb; uint32_t index; } restart_cmd;
static void restart_set(const void *arg) {
    const restart_cmd *r = arg;
    V.set_restart_index(r->cb, r->index);
}
// A real bind restores the default. A cached bind can retain a previous custom marker.
static void ib_restart(VkIndexType it, uint32_t cut) {
    uint32_t all = it == VK_INDEX_TYPE_UINT8 ? UINT8_MAX : it == VK_INDEX_TYPE_UINT16 ? UINT16_MAX : UINT32_MAX;
    uint32_t key = cut == all ? UINT32_MAX : cut;
    if (key == ib_cut) return;
    restart_cmd cmd = {g_draw_cb, cut};
    if (!vka_enc_call(restart_set, &cmd, sizeof cmd)) restart_set(&cmd);
    ib_cut = key;
}
#endif
void draw_index_reset(void) { IB.valid = 0; }
static void patch_push(const vka_dstate *d, vka_shader *const sh[], VkPrimitiveTopology topo, VkPipelineLayout layout) {
    if (topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST && !sh[3] && sh[4])
        vk.vkCmdPushConstants(g_draw_cb, layout, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, sizeof d->patch_levels, d->patch_levels);
}

static int draw_mesh_command(draw_ctx *x) {
    const p_draw *dw = x->dw;
    vka_shader **sh = x->sh;
    uint64_t ind = x->ind;
    // count workgroups of the task shader, or of the mesh shader without one (the device's limit per dimension: maxTaskWorkGroupCount / maxMeshWorkGroupCount, 65535 on the Adreno 840)
    if (ind) {
        VkBuffer b; VkDeviceSize o;
        if (!vka_mdx_args(ind, &b, &o)) DRAW_SKIPD(2301, VKS_GUESTMEM, "indirect mesh draw record at %#llx not in placed guest RAM, or its {count, 1, 1} copy not made: skipped", (unsigned long long)ind);
        if (vk.vkCmdDrawMeshTasksIndirectEXT) vk.vkCmdDrawMeshTasksIndirectEXT(g_draw_cb, b, o, 1, 12);
        else DRAW_SKIPD(2303, VKS_FEATURE, "vkCmdDrawMeshTasksIndirectEXT not available: skipped");
    } else {
        static uint32_t largest; if ((uint32_t)dw->count > largest) { largest = (uint32_t)dw->count; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(shader, "mesh draw: largest so far %u workgroups (task %016llx mesh %016llx)", largest, sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)sh[7]->key); }
        uint32_t maxg = sh[6] ? V.task_groups : V.mesh_groups;
        if ((uint32_t)dw->count > maxg) DRAW_SKIPD(2307, VKS_FEATURE, "mesh draw of %d workgroups: more than the device's %u in one dimension; skipped", dw->count, maxg);
        vk.vkCmdDrawMeshTasksEXT(g_draw_cb, (uint32_t)dw->count, 1, 1);
    }
    return 1;
}

static int draw_expanded(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int expand = x->expand;
    uint64_t ind = x->ind;
    int restart = x->restart;
    uint32_t *prepared_indices = x->prepared_indices;
    // quads or a line loop: indirect quads converted by compute (qdx), direct on the CPU
    if (expand == 1 && ind && dw && !dw->mdi_cnt) {
        VkBuffer qb; VkDeviceSize qo; VkBuffer qib = vka_qdx_ib();
        if (!qib || !vka_qdx_args(ind, &qb, &qo)) DRAW_SKIP(2313, "indirect quad draw at %#llx not prepared: skipped", (unsigned long long)ind);
        ib_bind(qib, 0, VK_INDEX_TYPE_UINT32);
        vk.vkCmdDrawIndexedIndirect(g_draw_cb, qb, qo, 1, 20);
    } else {
        uint32_t count = (uint32_t)(dw ? dw->count : di->count), *src = NULL;
        if (count > INT32_MAX || count < (expand == 2 ? 2u : 4u)) return 0;
        if (di && !(src = prepared_indices ? prepared_indices : read_indices(di->ibuf, di->itype, count))) DRAW_SKIP(2319, "indices at %#llx are not readable: the draw is skipped", (unsigned long long)di->ibuf);
        // Upper bounds for all segments together. The source count is a positive signed 32-bit value.
        uint32_t nout = expand == 1 ? count / 4 * 6 : expand == 3 ? count / 2 * 6 : restart ? count * 2 : count + 1; vka_span s;
        if (!nout || !vka_scratch_indices(4 * (VkDeviceSize)nout, 4, &s)) { if (!prepared_indices) free(src); return 0; }
        uint32_t *o = (uint32_t *)s.ptr, base = dw ? (uint32_t)dw->first : 0;
        // Compare before baseVertex. Restart ends the current primitive and starts a fresh group.
        nout = 0;
        for (uint32_t first = 0, end; first < count; first = end + 1) {
            end = count;
            if (restart) for (uint32_t i = first; i < count; i++) if (src[i] == d->restart.index) { end = i; break; }
            if (expand == 1) {
                static const uint8_t t[6] = {0, 1, 2, 0, 2, 3};
                for (uint32_t q = first; q + 4 <= end; q += 4)
                    for (int j = 0; j < 6; j++) o[nout++] = src ? src[q + t[j]] : base + q + t[j];
            } else if (expand == 3) {   // a quad strip's part: the two triangles Vulkan's strip makes of each complete quad
                static const uint8_t t[6] = {0, 1, 2, 1, 3, 2};
                for (uint32_t q = first; q + 4 <= end; q += 2)
                    for (int j = 0; j < 6; j++) o[nout++] = src[q + t[j]];
            } else if (restart) {
                if (end - first < 2) continue;
                for (uint32_t i = first + 1; i < end; i++) { o[nout++] = src[i - 1]; o[nout++] = src[i]; }
                o[nout++] = src[end - 1]; o[nout++] = src[first];
            } else {
                for (uint32_t i = 0; i < count; i++) o[i] = src ? src[i] : base + i;
                o[count] = o[0]; nout = count + 1;
            }
        }
        if (!prepared_indices) free(src);
        if (!nout) return 0;
        ib_bind(s.buf, s.off, VK_INDEX_TYPE_UINT32);
        vk.vkCmdDrawIndexed(g_draw_cb, nout, x->inst, 0, di ? di->base_vertex : 0, x->binst);
    }
    return 1;
}

static int draw_arrays(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    const p_draw *dw = x->dw;
    uint64_t ind = x->ind;
    // (The base instance outside vertex shaders, c0 + 0x644, stays the record's as the CPU read it: gl_BaseInstance exists in vertex shaders only, which read the device's.
    // None of 10,743 collected pixel, geometry, mesh, task and compute shaders reads the word; 1,645 of 2,051 vertex shaders do)
    if (ind) { if (ind_peek(sh, ind, x->mdi, x->mdi_n, x->mdi_st, 0)) { DRAW_COUNT_SKIP(2354, VKS_OTHER); return 0; }
               if (x->mdi_step || !x->mdi_n) ind_watch(sh, &x->src, ind, x->mdi, x->mdi_n, x->mdi_step, 0, 0, d->vbuf[0].address);
               if (x->mdi_n) { if (x->mdi_step) vk.vkCmdDrawIndirectCount(g_draw_cb, x->src.args, x->src.off, x->src.count, x->src.co, x->mdi_n, x->mdi_step); else x->emitted = mdi_cpu(0, ind, x->mdi, x->mdi_n, x->mdi_st); }
               else { if (!x->src.args) DRAW_SKIPD(2357, VKS_GUESTMEM, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                      vk.vkCmdDrawIndirect(g_draw_cb, x->src.args, x->src.off, 1, 16); } }
    else if (x->rc.buf) {
        VkDrawIndirectCommand args = {(uint32_t)dw->count, x->inst, (uint32_t)dw->first, x->binst};
        memcpy(x->rc_args.ptr, &args, sizeof args);
        vk.vkCmdDrawIndirectCount(g_draw_cb, x->rc_args.buf, x->rc_args.off, x->rc.buf, x->rc.off, 1, sizeof args);
    } else vk.vkCmdDraw(g_draw_cb, (uint32_t)dw->count, x->inst, (uint32_t)dw->first, x->binst);
    return 1;
}

static int draw_rewrite_indices(draw_ctx *x, VkBuffer *ib, VkDeviceSize *io, VkIndexType *it, uint32_t *index_count) {
    vka_dstate *d = x->d;
    const p_draw_idx *di = x->di;
    if (x->ind) DRAW_SKIPD(2370, VKS_FEATURE, "an indirect draw of 8-bit indices on a device without them: skipped");
    if (di->count <= 0) return 0;
    uint32_t *src = x->prepared_indices ? x->prepared_indices : read_indices(di->ibuf, di->itype, *index_count); vka_span s; const int wide = di->itype != 0;
    if (!src || !vka_scratch_indices((wide ? 4 : 2) * (VkDeviceSize)di->count + 4, 4, &s)) { if (!x->prepared_indices) free(src); DRAW_SKIP(2373, "indices to rewrite at %#llx not readable: skipped", (unsigned long long)di->ibuf); }
    // Restart is compared before adding baseVertex. Preserve every ordinary byte, including 0xff.
    uint16_t *out = (uint16_t *)s.ptr; uint32_t *out32 = (uint32_t *)s.ptr;
    if (x->compact_list) {
        // Restart ends a list before the next complete primitive. Never join partial runs.
        uint32_t kept = 0;
        for (uint32_t i = 0; i < *index_count; i++) {
            if (src[i] == d->restart.index) kept -= kept % x->compact_list;
            else if (wide) out32[kept++] = src[i];
            else out[kept++] = (uint16_t)src[i];
        }
        *index_count = kept - kept % x->compact_list;
        if (!*index_count) { if (!x->prepared_indices) free(src); return 0; }
    } else {
        uint32_t cut = x->restart ? d->restart.index : UINT32_MAX;
        if (wide) for (uint32_t i = 0; i < *index_count; i++) out32[i] = src[i] == cut ? UINT32_MAX : src[i];
        else for (uint32_t i = 0; i < *index_count; i++) out[i] = src[i] == cut ? UINT16_MAX : (uint16_t)src[i];
    }
    if (!x->prepared_indices) free(src);
    *ib = s.buf; *io = s.off; *it = wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    return 1;
}

static int draw_indexed(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    const p_draw_idx *di = x->di;
    uint64_t ind = x->ind;
    int restart = x->restart;
    VkBuffer ib; VkDeviceSize io; VkIndexType it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
    uint32_t index_count = (uint32_t)di->count;
    if (x->compact_list || x->recut) VRED_ONCE("primitive restart at index %#x (topology %d) is not the device's: such draws' indices are rewritten on the CPU", d->restart.index, x->topo);
    if ((it == VK_INDEX_TYPE_UINT8 && !V.idx8) || x->compact_list || x->recut) {   // 8-bit indices on a device without them, and restarts it lacks: widened on the CPU
        if (!draw_rewrite_indices(x, &ib, &io, &it, &index_count)) return 0;
    } else if (x->ijoin) {
        if (!draw_join_or_fallback(x)) return 0;
        ib = x->i_ib; io = x->i_io; it = x->i_it;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    } else if (x->gathered_index.buf && geometry_current(&x->index_epoch)) {
        ib = x->gathered_index.buf; io = x->gathered_index.off;
#endif
    } else if (!index_range(di, !!ind, isz, &ib, &io)) {
        uint64_t sample = geometry_miss(ind ? GEO_INDEX_INDIRECT : GEO_INDEX, di->ibuf,
                      ind || di->count <= 0 ? 0 : isz * (uint64_t)di->count, (unsigned)isz);
        if (sample && VKA_ENV("DM_VK_GEOMETRY_MISS", 0) == 3) geometry_prefix_pair(d, draw_used_streams(), sample, di->ibuf);
        if (sample) geometry_pair(d, draw_used_streams(), sample, !!x->mdi, x->mdi_n ? x->mdi_n : 1, x->mdi_n ? !!x->mdi_step : !!x->src.args);
        DRAW_SKIPD(2409, VKS_GUESTMEM, "index buffer at %#llx is not in placed guest RAM: skipped", (unsigned long long)di->ibuf);
    }
    ib_bind(ib, io, it);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (restart && V.set_restart_index) ib_restart(it, di->itype == 0 && !V.idx8 ? UINT16_MAX : d->restart.index);
#endif
    if (ind) { if (ind_peek(sh, ind, x->mdi, x->mdi_n, x->mdi_st, 1)) { DRAW_COUNT_SKIP(2415, VKS_OTHER); return 0; }
               if (x->mdi_step || !x->mdi_n) ind_watch(sh, &x->src, ind, x->mdi, x->mdi_n, x->mdi_step, 1, di->ibuf, d->vbuf[0].address);
               if (x->mdi_n) { if (x->mdi_step) vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, x->src.args, x->src.off, x->src.count, x->src.co, x->mdi_n, x->mdi_step); else x->emitted = mdi_cpu(1, ind, x->mdi, x->mdi_n, x->mdi_st); }
               else { if (!x->src.args) DRAW_SKIPD(2418, VKS_GUESTMEM, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                      vk.vkCmdDrawIndexedIndirect(g_draw_cb, x->src.args, x->src.off, 1, 20); } }
    else if (x->istart) {   // the run's first draw: indirect, its instance count raised by the draws that join
        draw_run_first(x);
    } else if (x->rc.buf) {
        VkDrawIndexedIndirectCommand args = {index_count, x->inst, 0, di->base_vertex, x->binst};
        memcpy(x->rc_args.ptr, &args, sizeof args);
        vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, x->rc_args.buf, x->rc_args.off, x->rc.buf, x->rc.off, 1, sizeof args);
    } else vk.vkCmdDrawIndexed(g_draw_cb, index_count, x->inst, 0, di->base_vertex, x->binst);
    return 1;
}

static int draw_part(draw_ctx *x) {
    const p_draw_idx *di = x->di;
    vka_shader **sh = x->sh;
    if (x->indexed_capture) {
        ib_bind(x->tf_indices->buf, x->tf_indices->off, x->tf_indices->type);
        vk.vkCmdDrawIndexed(g_draw_cb, x->tf_indices->count, x->inst, 0, di->base_vertex, x->binst);
    } else if (x->memu_e) {   // through compute: the record's arguments, which the batch's passes wrote (vka_drawmesh.c)
        VkDeviceSize ro = MB.rec.off + ((VkDeviceSize)x->memu_e->rec * VKA_MEMU_REC_WORDS + VKA_MEMU_R_DRAW) * 4;
        if (x->memu_e->indexed && sh[0]->memu_ids != 2) {
            ib_bind(MB.arena, 0, VK_INDEX_TYPE_UINT32);
            if (x->rc.buf) vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, MB.rec.buf, ro, x->rc.buf, x->rc.off, 1, 20);
            else vk.vkCmdDrawIndexedIndirect(g_draw_cb, MB.rec.buf, ro, 1, 20);
        } else if (x->rc.buf) vk.vkCmdDrawIndirectCount(g_draw_cb, MB.rec.buf, ro, x->rc.buf, x->rc.off, 1, 16);
        else vk.vkCmdDrawIndirect(g_draw_cb, MB.rec.buf, ro, 1, 16);
    } else if (x->mesh) return draw_mesh_command(x);
    else if (x->expand) return draw_expanded(x);
    else if (x->dw) return draw_arrays(x);
    else return draw_indexed(x);
    return 1;
}

static void draw_finish(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    memu_ent *memu_e = x->memu_e;
    if (R.grid_slots) grid_draw_note(d, sh, &x->k, x->dw, x->di, !!x->emitted, x->emitted ? "recorded" : "empty_indirect");
    if (x->emitted) outputs_written();
    if (x->emitted && !DY.rd && (R.undrawn || vka_sup_diag())) {   // pass setup alone only bound the targets. A draw can still miss every texel
        unsigned mask = 0;
        if (!g_fs_sub) for (unsigned i = 0; i < R.ncolor; i++) if (x->k.att[i].mask) mask |= 1u << i;
        if (DY.dw || (DY.stt && ((DY.smask[2] && (DY.sop[0] || DY.sop[1] || DY.sop[2])) ||
                                 (DY.smask[3] && (DY.sop[4] || DY.sop[5] || DY.sop[6]))))) mask |= 1u << 8;
        for (unsigned m = mask & R.undrawn; m; m &= m - 1) vka_img_drawn(R.target[__builtin_ctz(m)]);
        R.undrawn &= ~mask;
        if (mask && vka_sup_diag()) vka_sup_drawn(&R.rt, mask);
    }
    if (x->emitted && x->lighting.info.buffer) {
        unsigned binding = g_wk.r[1][x->lighting.resource_index].binding;
        static uint64_t counts[2];
        uint64_t count = ++counts[binding - 264];
        if (count == 1 || count % 512 == 0)
            VLOG("Facility GPU lighting snapshot: drew with %llu bytes at fragment binding %u (%llu draws)",
                 (unsigned long long)x->lighting.info.range, binding, (unsigned long long)count);
    }
    if ((R.block_mask | R.block_new) && x->emitted && !DY.rd && !g_fs_sub) for (unsigned slots = R.block_mask | R.block_new; slots; slots &= slots - 1) {
        int i = __builtin_ctz(slots);
        if (!x->k.att[i].mask) continue;
        if (R.block_mask & (1u << i)) block_dirty(i, x->scr);
        block_mark(i);
    }
    if (R.zlayer && x->emitted && R.target[8]) {
        R.zdraws += x->emitted;
        if (R.zdraws < ZCLEAR_MAX_DRAWS) R.target[8]->zfew |= R.zlayer; else R.target[8]->zfew &= ~R.zlayer;
    }
    if (atomic_load_explicit(&vka_crash_active, memory_order_relaxed) && x->emitted) {
        crash_draws += x->emitted; crash_kind = mesh || memu_e ? "render (last mesh)" : "render (last vertex)";
        crash_shader = memu_e ? memu_e->ms->key : mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0;
        crash_pixel = sh[1] ? sh[1]->key : 0;
    }
    if (x->emitted && VKA_ENV("DM_VK_SHADER_STATS", 0) > 1) {   // only draws that were recorded: every skip is above
        if (memu_e) { vka_shader *ms[8] = {[1] = sh[1], [6] = memu_e->ts, [7] = memu_e->ms}; shaders_used(ms); } else shaders_used(sh);
    }
    g_draws++;
    if (x->capture && vka_tf_written()) x->capture = -x->capture;
    draw_run_remember(x);
    PT(8);
    if (vka_nan_on() >= 2 && vka_nan_split(R.cim, R.nci)) vka_rp_end();   // DM_VK_NANSCAN=2: a scan inside the game's pass
}

void draw_commands(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int mesh = x->mesh;
    vka_shader **sh = x->sh;
    vka_oq_draw();   // counting samples passed: the pass's first draw (or the first after a report, a reset or a clear) begins an occlusion query
    x->rc_args = (vka_span){0};
    int rc_direct = !mesh && !x->memu_e && !x->indexed_capture && !x->expand && !x->ind && !x->ijoin && !x->istart;
    x->rc = vka_rcg_draw(rc_direct || (x->memu_e && !x->indexed_capture), rc_direct ? &x->rc_args : NULL);

    PT(7);
    if (g_fs_sub) g_sub_drawn = 1;   // (prepass_draw: its depth reached the draw)
    patch_push(d, sh, x->topo, x->lay.layout);
    // The draw
    x->emitted = 1;
    x->inst = (uint32_t)((dw ? dw->instances : di->instances) > 0 ? (dw ? dw->instances : di->instances) : 1); x->binst = d->b.base_instance;
    if (vka_gp_active) vka_gp_note(mesh ? 'm' : 'v', mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, mesh ? (x->ind ? 0 : (uint64_t)dw->count) : (uint64_t)(dw ? dw->count : di->count) * x->inst);
    // Keep descriptors, queries and logical draw accounting outside the scissor loop.
    unsigned part = 0;
    for (;;) {
        if (!draw_part(x)) return;
        if (++part >= x->part_count) break;
        DY.sc = x->parts[part];
        vk.vkCmdSetScissor(g_draw_cb, 0, 1, &DY.sc);
    }
    draw_finish(x);
}

// Texture probes before opening a pass and diagnostics of the draw as bound.
static vka_res g_res[512];   // the NaN scan's own walk (DM_VK_NANSCAN_FS)
void grid_draw_note(const vka_dstate *d, vka_shader *const *sh, const vka_gkey *k,
                           const p_draw *dw, const p_draw_idx *di, int emitted, const char *op) {
    for (unsigned slots = R.grid_slots; slots; slots &= slots - 1) {
        unsigned i = (unsigned)__builtin_ctz(slots);
        char ctx[160];
        if (!vka_grid_paint_context(ctx, sizeof ctx, !emitted)) return;
        const vka_img *im = R.target[i];
        const vka_img *root = im->par ? im->par : im;
        VLOG("%s op=%s pass=%llu c=%u id=%llu prog=%p shader=%016llx channels=%x out=%x mask=%x blend=%d prepass=%d "
             "count=%d instances=%d indirect=%d discard=%d depth=%d stencil=%d sc=%d,%d+%ux%u",
             ctx, op, (unsigned long long)vka_n_rp, i, (unsigned long long)root->serial, (void *)d->bst[1],
             (unsigned long long)(sh[1] ? sh[1]->key : 0), (unsigned)(d->chmask.mask >> (4 * i)) & 15u,
             (unsigned)(sh[1] ? sh[1]->fcomp[i] : 0), (unsigned)k->att[i].mask, (int)k->att[i].en, !!g_fs_sub,
             dw ? dw->count : di->count, dw ? dw->instances : di->instances, !!(dw ? dw->ind : di->ind),
             emitted ? (int)DY.rd : -1, emitted ? (int)DY.dt : -1, emitted ? (int)DY.stt : -1,
             emitted ? DY.sc.offset.x : 0, emitted ? DY.sc.offset.y : 0,
             emitted ? DY.sc.extent.width : 0u, emitted ? DY.sc.extent.height : 0u);
    }
}


void draw_probe(draw_ctx *x, uint64_t tstats) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    vka_rp_end();   // the probe can be the first use of a texture whose blocks were just rendered
    char why[8]; int n = draw_walk(d, 1, sh[1]->e, sh[1]->b, sh[1]->lib->h->ssbo_align, 0, rd_cb, NULL, g_res, 512, NULL, why, sizeof why), m = 0;
    static vka_img *ims[64]; static int bs[64], ts[64];
    for (int i = 0; i < n && m < 64; i++) if (g_res[i].what == VKA_R_TEX && g_res[i].tid) {
        if (g_res[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) {
            if (tstats && vka_texstats_desc_new(tstats, g_res[i].binding, g_res[i].tid)) {
                uint64_t addr = 0; uint32_t elems = 0; int fmt = 0;
                vka_tex_id_buffer(g_res[i].tid, &addr, &elems, &fmt);
                uint32_t limit = V.props.limits.maxTexelBufferElements;
                uint32_t visible = vka_tbuf_view(g_res[i].tid, 0) ? (elems < limit ? elems : limit) : 0;
                VLOG("tex stats: fragment %016llx input binding %u texture ID %d: uniform texel buffer at %#llx format %#x, %u/%u elements visible",
                     (unsigned long long)tstats, g_res[i].binding, g_res[i].tid, (unsigned long long)addr, fmt, visible, elems);
            }
            continue;
        }
        ims[m] = vka_tex_id_img(g_res[i].tid, g_draw_cb); bs[m] = g_res[i].binding; ts[m++] = g_res[i].tid;
        static _Atomic int nd; if (tstats ? vka_texstats_desc_new(tstats, (int)g_res[i].binding, g_res[i].tid) : atomic_fetch_add(&nd, 1) < 32) { char why[320]; vka_tex_id_desc(g_res[i].tid, why, sizeof why); vka_img *im = ims[m - 1];
            if (getenv("DM_VK_NANSCAN_DUMP") && im && im->d.format >= 0x79 && im->d.format <= 0x94) vka_tex_id_dump(g_res[i].tid);
            vka_tex_id_check(g_res[i].tid);
            VLOG("%s: fragment %016llx input binding %u dim %#x texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", tstats ? "tex stats" : "NaN scan", (unsigned long long)sh[1]->key, g_res[i].binding, g_res[i].dim, g_res[i].tid, g_res[i].sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); } }
    if (tstats) m = texstats_table(&d->b, sh[1]->key, g_res, n, ims, bs, ts, m, 64);   // DM_VK_TEX_STATS_TABLE: the record table's bindless textures too
    if (tstats) m = texstats_handles(sh[1]->key, g_res, n, ims, bs, ts, m, 64);   // DM_VK_TEX_STATS_HANDLES: a plain handle array's textures too
    vka_nan_inputs(g_draw_cb, ims, bs, ts, m, tstats);
}

static void draw_log_inputs(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int mesh = x->mesh;
    vka_shader **sh = x->sh;
    // Every input location the vertex shader reads: its attribute (format, stream + offset / stride, divisor, the stream's buffer size) and the first vertex's raw words;
    // "absent" inputs read (0, 0, 0, 1.0)
    if (!mesh && sh[0] && sh[0]->e && rtl_room()) {
        char al[1400]; size_t an = 0; int64_t v0 = dw ? dw->first : -1;
        if (di) { uint32_t ix = 0; int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4; if (di->ibuf && cpu_read(di->ibuf, &ix, (size_t)isz)) v0 = (int64_t)di->base_vertex + ix; }
        for (uint32_t loc = 0; loc < 32 && an < sizeof al - 100; loc++) {
            if (!(sh[0]->e->vin_mask >> loc & 1)) continue;
            if ((int)loc >= d->nattr || !d->attr[loc].fmt) { an += (size_t)snprintf(al + an, sizeof al - an, " | %u absent", loc); continue; }
            va_st a = d->attr[loc]; uint32_t s = a.stream < 16 ? a.stream : 0, sd = d->stream[s].stride, w[4] = {0}; uint64_t base = d->vbuf[s].address;
            int ok = base && v0 >= 0 && cpu_read(base + (uint64_t)v0 * sd + a.offset, w, sizeof w);
            an += (size_t)snprintf(al + an, sizeof al - an, " | %u fmt %#x s%u+%u/%u div %u size %#llx %08x %08x %08x %08x%s", loc, a.fmt, a.stream, a.offset, sd, d->stream[s].divisor,
                                   (unsigned long long)d->vbuf[s].size, w[0], w[1], w[2], w[3], ok ? "" : " unread");
        }
        VLOG("rt log draw %u inputs (types %#llx, vertex %lld):%s", g_rtl_d - 1, (unsigned long long)sh[0]->e->vin_types, (long long)v0, al);
    }
}

void draw_log_targets(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    const vka_shader *fs = x->fs;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int prim = x->prim;
    uint64_t ind = x->ind;
    vka_gkey *k = &x->k;
    char cm[200]; size_t cn = 0;
    for (uint32_t i = 0; i < R.ncolor && cn < sizeof cm; i++) if (R.cf[i]) cn += (size_t)snprintf(cm + cn, sizeof cm - cn, " c%u mask %x out %x blend %d(%d,%d,%d/%d,%d,%d)", i, k->att[i].mask,
                                                                                      fs ? fs->fcomp[i] : 0, k->att[i].en, k->att[i].src, k->att[i].dst, k->att[i].op, k->att[i].srca, k->att[i].dsta, k->att[i].opa);
    int32_t cnt = dw ? dw->count : di->count, ins = dw ? dw->instances : di->instances;
    VLOG("rt log draw %u: %s %016llx fragment %016llx prim %d count %d instances %d indirect %#llx; cull %u (NVN %d) front %u (NVN %d) depth test %u write %u op %u clamp %u stencil %u discard %u "
         "alpha func %u a2c %u samples %u; vp %g,%g %gx%g %g-%g sc %d,%d %ux%u;%s", g_rtl_d++, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
         (unsigned long long)(sh[1] ? sh[1]->key : 0), prim, cnt, ins, (unsigned long long)ind, DY.cull, d->poly.cull, DY.ff, d->poly.front, DY.dt, DY.dw, DY.dc, k->depth_clamp, DY.stt, DY.rd,
         k->alpha_func, (unsigned)k->a2c, (unsigned)k->samples, DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height, cm);
    // Attribute 0 (the position, as these volume boxes use it): format, stream, and for a direct draw of 16- or 32-bit floats the extent of the vertices of its first 256 vertices / indices
    if (!mesh && d->nattr > 0 && rtl_room()) {
        va_st a = d->attr[0]; uint32_t sd = a.stream < 16 ? d->stream[a.stream].stride : 0; uint64_t base = a.stream < 16 ? d->vbuf[a.stream].address : 0;
        int nc = a.fmt == NVN_FORMAT_R32F || a.fmt == NVN_FORMAT_R16F ? 1 : a.fmt == NVN_FORMAT_RG32F || a.fmt == NVN_FORMAT_RG16F ? 2 : a.fmt == NVN_FORMAT_RGB32F || a.fmt == NVN_FORMAT_RGB16F ? 3
               : a.fmt == NVN_FORMAT_RGBA32F || a.fmt == NVN_FORMAT_RGBA16F ? 4 : 0;
        int half = a.fmt == NVN_FORMAT_R16F || a.fmt == NVN_FORMAT_RG16F || a.fmt == NVN_FORMAT_RGB16F || a.fmt == NVN_FORMAT_RGBA16F;
        float mn[4] = {0}, mx[4] = {0}; int nv = 0; uint32_t raw[2][4] = {{0}};
        if (nc && !ind && base) for (int v = 0; v < cnt && v < 256; v++) {
            uint8_t b[16] = {0}; float f[4] = {0}; int64_t vi = dw ? (int64_t)dw->first + v : -1;
            if (di) {   // an indexed draw: the vertex its v-th index names (u8 / u16 / u32 indices)
                uint32_t ix = 0; int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
                if (!di->ibuf || !cpu_read(di->ibuf + (uint64_t)v * isz, &ix, (size_t)isz)) break;
                vi = (int64_t)di->base_vertex + ix;
            }
            if (vi < 0 || !cpu_read(base + (uint64_t)vi * sd + a.offset, b, (size_t)nc * (half ? 2 : 4))) break;
            if (v < 2) memcpy(raw[v], b, 16);
            for (int c = 0; c < nc; c++) {
                if (half) { uint16_t h; memcpy(&h, b + 2 * c, 2); uint32_t sg = (uint32_t)(h >> 15) << 31, e = h >> 10 & 31, m = h & 1023, u;
                            u = e == 0 ? (m ? 0 : sg) : e == 31 ? sg | 0x7f800000 | m << 13 : sg | (e + 112) << 23 | m << 13; memcpy(&f[c], &u, 4);
                            if (e == 0 && m) f[c] = (sg ? -1.f : 1.f) * (float)m / 16777216.f; }
                else memcpy(&f[c], b + 4 * c, 4);
                if (!nv || f[c] < mn[c]) mn[c] = f[c]; if (!nv || f[c] > mx[c]) mx[c] = f[c];
            }
            nv++;
        }
        VLOG("rt log draw %u vertices: attribute 0 format %#x offset %u stream %u stride %u buffer %#llx size %#llx first %d (-2 - base vertex when indexed); %d vertices read: min %g %g %g %g max %g %g %g %g; raw %08x %08x %08x %08x | %08x %08x %08x %08x",
             g_rtl_d - 1, a.fmt, a.offset, a.stream, sd, (unsigned long long)base, (unsigned long long)(a.stream < 16 ? d->vbuf[a.stream].size : 0), dw ? dw->first : di ? -2 - di->base_vertex : -1, nv,
             mn[0], mn[1], mn[2], mn[3], mx[0], mx[1], mx[2], mx[3], raw[0][0], raw[0][1], raw[0][2], raw[0][3], raw[1][0], raw[1][1], raw[1][2], raw[1][3]);
    }
    draw_log_inputs(x);
}
#endif
