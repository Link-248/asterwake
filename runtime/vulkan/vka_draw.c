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
enum { NSLOT = VKA_NSLOT, MAXPOOLS = 64, POOL_CAP = NSLOT * MAXPOOLS };
static VkDescriptorPool g_dp[NSLOT][MAXPOOLS];
static int g_ndp[NSLOT];   // the pools a submission took, the last one in use
// A set with more than 256 texel buffers cannot fit even an empty ordinary pool. Only when
// taking another pool, choose one large enough for the pending writes. Reuse like sizes.
static uint8_t g_dp_large[NSLOT][MAXPOOLS];
static uint64_t g_dp_freev[2][POOL_CAP];
static vksh_list g_dp_free[2] = {{.v = g_dp_freev[0], .cap = POOL_CAP}, {.v = g_dp_freev[1], .cap = POOL_CAP}};
_Static_assert(sizeof(VkDescriptorPool) == sizeof(uint64_t), "vka_share.h keeps handles as 64 bits");
void vka_draw_slot_done(unsigned slot) {   // recording thread; the GPU is done with the slot's submission
    for (int i = 0; i < g_ndp[slot]; i++) {
        vk.vkResetDescriptorPool(V.dev, g_dp[slot][i], 0);
        vksh_give(&g_dp_free[g_dp_large[slot][i]], (uint64_t)g_dp[slot][i]);
    }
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
    for (unsigned i = 0; i < 2; i++) if (g_dp_free[i].n) {
        uint64_t p = vksh_surplus(&g_dp_free[i], now_ns());
        if (p && vk.vkDestroyDescriptorPool) vk.vkDestroyDescriptorPool(V.dev, (VkDescriptorPool)p, NULL);
    }
    vka_pso_save(0);
    static int ph;
    if (!ph && statics()) {   // the placeholders are made here, outside any pass (their first use records a clear): for a device without null descriptors, and for sets (set_no_nulls)
        ph = 1; static const uint8_t dims[] = {1, 2, 3, 1 | DMSH_VK_DIM_ARRAY, 3 | DMSH_VK_DIM_ARRAY};
        for (size_t i = 0; i < sizeof dims; i++) for (int c = 0; c < 3; c++) { VkImageView v = placeholder(dims[i] | (c == 1 ? DMSH_VK_DIM_SINT : c == 2 ? DMSH_VK_DIM_UINT : 0), 0); if (!i) vka_pool_zero[c] = v; }
    }
}
// Keep the pool sizes and their stack frame off the path that allocates from the current pool.
static __attribute__((noinline)) int new_descriptor_pool(int i) {
    if (i == MAXPOOLS) { VRED_ONCE("descriptor pools exhausted in one submission"); return 0; }
    int large = g_w.n > VKA_POOL_TEXELS && atomic_load_explicit(&V.pool.large_texels, memory_order_relaxed);
    uint32_t texels = large ? DMSH_VK_MAX_DESCRIPTORS : VKA_POOL_TEXELS;
    VkDescriptorPoolSize ps[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8192}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
                                 {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1024}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
                                 {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, texels}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, texels}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1024, .poolSizeCount = sizeof ps / sizeof *ps, .pPoolSizes = ps};
    if (!(g_dp[g_slot][i] = (VkDescriptorPool)vksh_take(&g_dp_free[large])) && vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &g_dp[g_slot][i])) { VRED_ONCE("descriptor pool not made"); return 0; }
    g_dp_large[g_slot][i] = large;
    g_ndp[g_slot]++;
    return 1;
}
VkDescriptorSet vka_set_alloc(VkDescriptorSetLayout l) {
    for (int next = 0;;) {
        int i = g_ndp[g_slot] - 1;
        if (i < 0 || next) {
            next = 0; i++;
            if (!new_descriptor_pool(i)) return VK_NULL_HANDLE;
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
    uint64_t same = g_texkeep_kept, all = same + g_texkeep_asked; g_texkeep_kept = g_texkeep_asked = 0;
    if (all && o < n) o += (size_t)snprintf(b + o, n - o, "%stextures kept from an earlier draw in %.0f %% of stages (DM_VK_TEX_KEEP)", o ? "; " : "", 100.0 * same / (double)all);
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
    if (sh[1] && !d->rast_discard && !facility_lighting_snapshot(sh[1], &x->lighting)) { DRAW_COUNT_SKIP(VKS_OTHER); return 0; }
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
#endif
