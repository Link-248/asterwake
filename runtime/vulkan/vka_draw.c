// Draws and dispatches of the Vulkan replay. vka_exec.c walks the records; state records land in the queue's vka_dstate (vka_state_op),
// and each draw resolves its program to shaders (vka_shader.c), opens the dynamic-rendering pass of the bound targets if none is open, takes a pipeline keyed on the state
// Vulkan cannot set dynamically here (vka_pso.c), writes set 0 from the binding records (vka_bind.c's walker: push descriptors when they fit, else a set from the submission
// slot's pool), sets the dynamic state and draws. The pass stays open across draws and closes at anything else (vka_rp_end), followed by a full barrier.
// What is not here yet, each logged once: SINT attachments and integer vertex formats (no variants), indexed and indirect transform feedback, line loops and quads through indirect draws,
// texel buffers, viewport swizzles that differ between viewports, indexed patch restart without device support
#if defined(__ANDROID__)
#include "vka_draw_parts.h"
#include "base/plat_load.h"

VkCommandBuffer g_draw_cb;
static unsigned g_slot;
int g_prof, g_dyn_filter = 1, g_pass_keep = 1, g_vb_filter = 1;   // g_prof: this draw is timed (vka_draw)
extern int vka_samp_filter;   // set at device initialization
static int g_prof_all, g_prof_every;   // DM_VK_PROF: every draw timed; the pace line's sample (DM_VK_PACE_PROF): one draw in g_prof_every
static int g_vin_skip = 1;             // DM_VK_VIN_SKIP (vin_build_kept)
static int g_inst_on;   // DM_VK_INSTANCE (the instanced runs below)
// The instanced runs' per-instance table is vertex input location INST_LOC at binding INST_BIND (below): valid only on a device whose maxVertexInputAttributes and
// maxVertexInputBindings are above them (Vulkan guarantees 16; Turnip and Qualcomm's driver report 32). Past a limit the driver's behaviour is undefined: DM_VK_INSTANCE
// on a Mali (PanVK) and a PowerVR phone stopped the game with SIGSEGV at the first instanced draw (#59, #228, #321: sig=11 addr=0x40c, the same place in each)
static int inst_device_ok(void) {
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
// The cause of a draw or dispatch skipped for its shaders (resolve's bad): a shader the pack's library does not have (VKA_BAD_MISSING) is the pack's, not the driver's
// What a skipped draw counts for the skipped-work notice (vka_skipwarn.h): a refused shader is the driver's; a shader the pack's library lacks is counted as missing only
// when the run-time layer cannot supply it (DM_VK_LAYER=0 or no layer folder): with the layer on, a missing shader is requested and made while the game runs, so its draws
// are skipped for a while and nobody is told to prepare the game again
int vka_layer_on(void);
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
    static int ph; VkImageView placeholder(uint8_t dim, int storage);
    if (!ph && statics()) {   // the placeholders are made here, outside any pass (their first use records a clear): for a device without null descriptors, and for sets (set_no_nulls)
        ph = 1; static const uint8_t dims[] = {1, 2, 3, 1 | DMSH_VK_DIM_ARRAY, 3 | DMSH_VK_DIM_ARRAY};
        for (size_t i = 0; i < sizeof dims; i++) for (int c = 0; c < 3; c++) placeholder(dims[i] | (c == 1 ? DMSH_VK_DIM_SINT : c == 2 ? DMSH_VK_DIM_UINT : 0), 0);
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
static void inst_close(void);
// Raw global memory's table (dmsh_abi.h DMSH_GMEM_MAP_*): entry 0 empty (its last 8 bytes: the sink, vka_mem_sink), then the placed chunks and the sparse pools' mapped runs by address with delta = device address - guest address, unused entries at ~0,
// and the chunks' lookup hints in word 6 (vka_gmem.h)
// (kept while no segment or sparse mapping comes or goes: vka_mem_gen, nvn_sparse_gen, and DM_VK_DRV_MEMO)
uint64_t vka_mem_gen(void);
static int g_pt_ph;
static vka_res g_res[512];   // the NaN scan's own walk (DM_VK_NANSCAN_FS)

// ---------- Draws ----------
// A program's shaders by its serial (a program that gets new shaders gets a new serial, hle_nvn.c), remembered for the draws after: the shader table's lock and lookup
// were taken once per stage of every draw
static struct { uint64_t serial; vka_progsh ps; } g_pm[64];
int resolve(const prog_t *p, int st, vka_shader **out, unsigned *bad) {
    *out = NULL; if (!p) return 1;
    vka_progsh ps;
    uint64_t sr = p->serial; typeof(g_pm[0]) *m = &g_pm[(sr ^ sr >> 6) & 63];
    if (sr && m->serial == sr && (!m->ps.layer_gen || m->ps.layer_gen == vka_layer_gen())) ps = m->ps;
    else { if (!vka_prog_shaders(p, &ps)) return 0; if (sr) { m->serial = sr; m->ps = ps; } }
    if (ps.bad & VKA_BAD_MISSING) vka_layer_want(p);
    if (ps.bad & (1u << st | VKA_BAD_MISSING)) { *bad |= 1u << st | (ps.bad & VKA_BAD_MISSING); return 1; }   // (VKA_BAD_MISSING kept: not the device's cause)
    *out = ps.sh[st]; return 1;
}
// Vertex input: an attribute per input location the vertex shader reads (Location = NVN attribute index), each from its stream; an input no attribute feeds reads the
// default buffer (vka_vdef.h, at binding VI.zb with stride 0): (0, 0, 0, 1.0) as raw words when the attribute is absent, zeros when its format is not mapped.
// With VK_EXT_vertex_input_dynamic_state the descriptions are set per draw, else they go into the pipeline key
static struct { VkVertexInputBindingDescription2EXT b[33]; VkVertexInputAttributeDescription2EXT a[32]; uint32_t nb, na, used, zb; int zero; } VI;
static uint32_t g_vi_ser;   // raised at each vin_build: VI may have changed
static void vin_build(const vka_dstate *d, const vka_shader *vs, vka_gkey *k) {
    VI.nb = VI.na = VI.used = 0; VI.zero = 0; g_vi_ser++;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    uint32_t defaults = 0;
#endif
    VI.zb = V.max_vin_bindings > 32 ? 31 : V.max_vin_bindings > 16 ? V.max_vin_bindings - 1 : 15;   // the default buffer's binding: past the 16 streams when the device has room
    for (uint32_t loc = 0; loc < 32; loc++) {
        if (!(vs->e->vin_mask >> loc & 1)) continue;
        int want = (int)(vs->e->vin_types >> (2 * loc) & 3), changed = 0, retype = 0;
        const va_st *a = (int)loc < d->nattr ? &d->attr[loc] : NULL;
        VkFormat f = a && a->fmt ? vin_device(vin_format(a->fmt, want, &changed, &retype)) : VK_FORMAT_UNDEFINED;
        if (V.vin_raw && retype != VIN_CONVERT) retype = 0;
        // An integer input fed another class: the translator declares an input an integer when the shader only moves its bits, and Maxwell's fetch gives those of the float a UNORM format
        // decodes to (a SINT one's sign in every bit). Where the fetch goes by the format alone the attribute's own format gives them.
        // ponytail: elsewhere the bits stay those of the integer of that width (the red line below); the reverse of vka_spv_vin_retype when a log shows it
        if (V.vin_raw && changed && want != DMSH_VK_TYPE_FLOAT) { int c, r; VkFormat own = vin_device(vin_format(a->fmt, DMSH_VK_TYPE_FLOAT, &c, &r)); if (own && r != VIN_CONVERT) { f = own; changed = 0; } }
        if (retype == DMSH_VK_TYPE_UINT) k->vin_u |= 1u << loc; else if (retype == DMSH_VK_TYPE_SINT) k->vin_s |= 1u << loc; else if (retype == VIN_CONVERT) { k->vin_u |= 1u << loc; k->vin_s |= 1u << loc; }
        if (a && a->fmt && !f) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("vertex attribute format %#x is not mapped: the input reads zeros", a->fmt); }   // (absent: (0, 0, 0, 1.0))
        if (changed) { static uint64_t seen[4]; unsigned b = a->fmt & 255; if (!(seen[b >> 6] >> (b & 63) & 1)) { seen[b >> 6] |= 1ull << (b & 63);
            VRED("vertex attribute format %#x feeds a %s input: bound as VkFormat %d of that class (values may differ from Maxwell's fetch)", a->fmt, want == 0 ? "float" : want == 1 ? "sint" : "uint", f); } }
        if (!f) {
            f = want == DMSH_VK_TYPE_UINT ? VK_FORMAT_R32G32B32A32_UINT : want == DMSH_VK_TYPE_SINT ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT;
            // 4 x 32 bits of the input's type: the words unchanged (W = 0x3f800000 for integer inputs too, vka_vdef.h)
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
            defaults |= 1u << VI.na;
#endif
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, loc, VI.zb, f, vka_vdef_offset(a ? a->fmt : 0)};
            VI.zero = 1; continue;
        }
        uint32_t st = a->stream & 15;
        VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, loc, st, f, a->offset};
        VI.used |= 1u << st;
    }
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // On a 16-binding device the default vector may share the preferred
    // slot with a real stream. Move only the default attributes to a free slot.
    if (defaults && (VI.used >> VI.zb & 1u)) {
        uint32_t available = ~VI.used & ((1u << VI.zb) - 1u);
        if (available) {
            VI.zb = (uint32_t)__builtin_ctz(available);
            for (; defaults; defaults &= defaults - 1) VI.a[__builtin_ctz(defaults)].binding = VI.zb;
        }
    }
#endif
    for (uint32_t st = 0; st < 16; st++) if (VI.used >> st & 1) {
        uint32_t div = d->stream[st].divisor;
        if (div > 1 && !V.divisor) { VRED_ONCE("instance divisor %u and no vertexAttributeInstanceRateDivisor: drawn with divisor 1", div); div = 1; }
        VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, st, d->stream[st].stride,
                                                               div ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX, div ? div : 1};
    }
    if (VI.zero) VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, VI.zb, 0, VK_VERTEX_INPUT_RATE_VERTEX, 1};
    if (!V.vin_dyn) {
        k->vin_static = 1;
        for (uint32_t i = 0; i < VI.na; i++) { uint32_t l = VI.a[i].location; k->va[l].fmt = VI.a[i].format; k->va[l].offset = VI.a[i].offset; k->va[l].binding = (uint8_t)VI.a[i].binding; k->va[l].used = 1; }
        for (uint32_t i = 0; i < VI.nb; i++) { uint32_t b = VI.b[i].binding; k->vb[b].stride = VI.b[i].stride; k->vb[b].divisor = VI.b[i].inputRate ? VI.b[i].divisor : 0; k->vb[b].used = 1; }
    }
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// The vertex buffers the command buffer holds (slot: buffer, offset, size): a draw binds only the slots that changed, consecutive ones in one call. Vulkan keeps vertex
// buffer bindings across pipeline binds and passes for the life of the command buffer; forgotten with the dynamic state (vka_dyn_invalidate: a new command buffer or
// part). Profile p2: vin_bind was 13 % of the replay thread, one vkCmdBindVertexBuffers2 a stream a draw. DM_VK_VB_FILTER=0 (live): every slot every draw
// Gathered vertex bytes belong only to this draw. Recheck any short binding.
static struct { uint32_t mask; int pending; geometry_epoch epoch; vka_span span[16]; } VG;
#endif
static struct { int valid, vin_stale; VkBuffer b[33]; VkDeviceSize o[33], sz[33]; uint32_t vnb, vna; VkVertexInputBindingDescription2EXT vb[33]; VkVertexInputAttributeDescription2EXT va[32]; } VB;
static void vb_set(uint32_t slot, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, uint32_t *n0, uint32_t *nn, VkBuffer *rb, VkDeviceSize *ro, VkDeviceSize *rs) {
    if (slot >= 33) return;
    if (VB.valid && g_vb_filter && VB.b[slot] == b && VB.o[slot] == o && VB.sz[slot] == sz) return;
    VB.b[slot] = b; VB.o[slot] = o; VB.sz[slot] = sz;
    if (*nn && *n0 + *nn != slot) { vk.vkCmdBindVertexBuffers2(g_draw_cb, *n0, *nn, rb, ro, rs, NULL); *nn = 0; }   // a run ends: bound in one call
    if (!*nn) *n0 = slot;
    rb[*nn] = b; ro[*nn] = o; rs[*nn] = sz; (*nn)++;
}
static void vin_bind(const vka_dstate *d) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    VG.pending = 0;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    // Instance runs can come here without vin_bind_kept. A descriptor
    // update between gather and bind may have retired the whole group.
    if (VG.mask && !geometry_current(&VG.epoch)) VG.mask = 0;
#endif
#endif
    if (!VB.valid) memset(&VB, 0, sizeof VB);
    // The vertex input state too only when it changed (it was set every draw: up to 65 descriptions copied into the encoder's ring and the driver), and again after
    // every pipeline bind: Vulkan keeps dynamic vertex input across vkCmdBindPipeline, but drivers have lost it there before (hardening; the buffers stay filtered)
    if (V.vin_dyn) {
        int same = VB.valid && !VB.vin_stale && g_vb_filter && VB.vnb == VI.nb && VB.vna == VI.na && !memcmp(VB.vb, VI.b, VI.nb * sizeof *VI.b) && !memcmp(VB.va, VI.a, VI.na * sizeof *VI.a);
        if (!same) { vk.vkCmdSetVertexInputEXT(g_draw_cb, VI.nb, VI.b, VI.na, VI.a); VB.vnb = VI.nb; VB.vna = VI.na; memcpy(VB.vb, VI.b, VI.nb * sizeof *VI.b); memcpy(VB.va, VI.a, VI.na * sizeof *VI.a); }
        VB.vin_stale = 0;
    }
    VkBuffer rb[33]; VkDeviceSize ro[33], rs[33]; uint32_t n0 = 0, nn = 0;
    for (uint32_t st = 0; st < 16; st++) if (VI.used >> st & 1) {   // each stream at its address, as far as it is bound and placed
        VkBuffer b = g_zero.buf; VkDeviceSize o = g_zero.off, sz = 65536;
        uint64_t addr = d->vbuf[st].address, size = d->vbuf[st].size;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (VG.mask & (1u << st)) {
            vb_set(st, VG.span[st].buf, VG.span[st].off, size, &n0, &nn, rb, ro, rs);
            continue;
        }
#endif
        if (addr) { VkBuffer cb; VkDeviceSize co; uint64_t run = vka_addr_run(addr, size ? size : 1ull << 30, &cb, &co);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
                    // Unplacement waits for reserved fences only. Inline replay has
                    // no reservation until commit, so keep its existing fallback.
                    if (!run && size && addr <= UINT64_MAX - size && vka_rp_prep_fence()) {
                        uint64_t pages = nvn_sparse_gen(), segments = vka_mem_gen(), physical;
                        if (vka_buffer_run(addr, size, &cb, &co, &physical) == size &&
                            physical <= UINT64_MAX - size && physical != addr &&
                            !(UB.n && vka_ub_overlaps(physical, size)) &&
                            pages == nvn_sparse_gen() && segments == vka_mem_gen()) run = size;
                    }
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
                    // A transfer would end the current pass. A native alias
                    // can still represent the current pages at bind time.
                    if (!run && size && size <= (1ull << 30) && vka_rp_prep_fence()) {
                        if (nvn_sparse_buffer_candidate(addr)) {
                            VG.pending = 1;
                            if (!UB.n && vka_geometry_view(addr, size, 1, 0, &cb, &co)) {
                                run = size;
                                static uint64_t restored;
                                ++restored;
                                if (!(restored & (restored - 1)))
                                    VLOG("geometry vertex refresh #%llu stream %u bytes %llu",
                                        (unsigned long long)restored, st, (unsigned long long)size);
                            }
                        }
                    }
#endif
                    if (size && run < size && size <= NVN_INDEX_GATHER_BYTES) VG.pending = 1;
#endif
                    if (run) { b = cb; o = co; sz = run; late_note(0, 100, (int)st, addr, size); }   // (stage 100: a vertex stream)
                    else {
                        geometry_miss(size ? GEO_VERTEX : GEO_VERTEX_UNKNOWN, addr, size, 1);
                        VRED_ONCE("vertex stream at %#llx is not in placed guest RAM: it reads zeros", (unsigned long long)addr);
                    }
        }
        vb_set(st, b, o, sz, &n0, &nn, rb, ro, rs);
    }
    if (VI.zero) vb_set(VI.zb, g_vdef.buf, g_vdef.off, VKA_VDEF_SIZE, &n0, &nn, rb, ro, rs);
    if (nn) vk.vkCmdBindVertexBuffers2(g_draw_cb, n0, nn, rb, ro, rs, NULL);
    VB.valid = 1;
}
// The vertex input unchanged since the last draw (DM_VK_VIN_SKIP, live from the next submission, default 1; 0: built and compared every draw, as before). With vertex input
// dynamic state the descriptions (VI) are a function of the vertex shader and the attribute and stream records alone (vin_build), so a draw with the same shader and no
// such record since (d->s_vfmt) keeps VI and the key's retyped inputs (VC). And vin_bind of an unchanged VI, with no vertex buffer record since (d->s_vbuf) and no segment
// come or gone (vka_mem_gen: the address lookups), into a command buffer that holds what the last vin_bind bound (VB.valid, no pipeline bind since: vin_stale), sets and
// binds nothing (every slot equal to the bound one, DM_VK_VB_FILTER), so it is not run (VBC). Any other vin_bind (an instanced run's) forgets VBC
static uint64_t g_vin_kept, g_vin_built, g_vb_kept, g_vb_bound;
static struct { int valid; const vka_shader *vs; uint64_t s_vfmt; uint32_t vin_u, vin_s; } VC;
static struct { int valid; uint32_t ser; uint64_t s_vbuf, mg; } VBC;
static void vin_build_kept(const vka_dstate *d, const vka_shader *vs, vka_gkey *k) {
    if (g_vin_skip && V.vin_dyn && VC.valid && VC.vs == vs && VC.s_vfmt == d->s_vfmt) { k->vin_u = VC.vin_u; k->vin_s = VC.vin_s; g_vin_kept++; return; }
    vin_build(d, vs, k); g_vin_built++;
    VC.valid = 1; VC.vs = vs; VC.s_vfmt = d->s_vfmt; VC.vin_u = k->vin_u; VC.vin_s = k->vin_s;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
static void vertex_gather(const vka_dstate *d) {
    static uint64_t pages;
    VG.mask = 0;
    if (!VI.used || !vka_rp_prep_fence()) return;
    uint64_t sg = nvn_sparse_gen();
    if (!VG.pending && VB.valid && VBC.valid && VBC.ser == g_vi_ser && VBC.s_vbuf == d->s_vbuf &&
        VBC.mg == vka_mem_gen() && pages == sg) return;
    pages = sg;
    // A mapping can change while preparing a later stream. Re-resolve the
    // group once in that case. Never bind scratch from two generations.
    for (int attempt = 0; attempt < 2; ++attempt) {
        geometry_epoch batch = {0};
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        int copied = 0;
#endif
        for (uint32_t streams = VI.used; streams; streams &= streams - 1) {
            unsigned st = (unsigned)__builtin_ctz(streams);
            uint64_t a = d->vbuf[st].address, n = d->vbuf[st].size;
            if (!a || !n) continue;
            vka_span s = {0};
            // Restrict reuse to bytes already gathered for this draw. A partial
            // overlap still needs its own placement and pool checks.
            for (uint32_t prior = VG.mask; prior; prior &= prior - 1) {
                unsigned i = (unsigned)__builtin_ctz(prior);
                uint64_t base = d->vbuf[i].address, size = d->vbuf[i].size;
                if (a < base || n > size || a - base > size - n) continue;
                s = VG.span[i];
                s.off += a - base;
                if (s.ptr) s.ptr += a - base;
                break;
            }
            if (!s.buf) geometry_gather(a, n, 1, 0, 1, &batch, &s);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
            if (s.buf && s.ptr) copied = 1;
            if (!s.buf && !UB.n) {
                VkBuffer buf; VkDeviceSize off;
                if (nvn_sparse_buffer_candidate(a) && vka_buffer_run(a, n, &buf, &off, NULL) != n) {
                    geometry_epoch now = {vka_rp_fence(), nvn_sparse_gen(), vka_mem_gen(), nvn_pool_fin()};
                    if (vka_geometry_view(a, n, 1, 0, &s.buf, &s.off) && !VG.mask) batch = now;
                }
            }
#endif
            if (s.buf) { VG.span[st] = s; VG.mask |= 1u << st; }
        }
        if (!VG.mask) return;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        if (copied) vka_barrier(g_draw_cb);
#else
        vka_barrier(g_draw_cb);
#endif
        VBC.valid = 0;
        if (geometry_current(&batch)) { VG.epoch = batch; return; }
        VG.mask = 0;
    }
}
#endif
static void vin_bind_kept(const vka_dstate *d) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // A remap can leave the same Vulkan segments and vertex records in place.
    static uint64_t pages;
    static int reserved;
    uint64_t now = nvn_sparse_gen();
    int have_fence = !!vka_rp_prep_fence();
    if (VG.mask && !geometry_current(&VG.epoch)) VG.mask = 0;
    if (pages != now || reserved != have_fence) {
        VBC.valid = 0; pages = now; reserved = have_fence;
    }
#endif
    uint64_t mg = vka_mem_gen();
    if (g_vin_skip && V.vin_dyn && g_vb_filter && VB.valid && !VB.vin_stale && VBC.valid && VBC.ser == g_vi_ser && VBC.s_vbuf == d->s_vbuf && VBC.mg == mg) { g_vb_kept++; return; }
    vin_bind(d); g_vb_bound++;
    VBC.valid = 1; VBC.ser = g_vi_ser; VBC.s_vbuf = d->s_vbuf; VBC.mg = mg;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    if (VG.mask || VG.pending) VBC.valid = 0;
#else
    if (VG.mask) VBC.valid = 0;
#endif
#endif
}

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
static uint32_t *read_indices(uint64_t addr, int itype, uint32_t count) {
    size_t isz = itype == 0 ? 1 : itype == 1 ? 2 : 4; uint8_t *raw = malloc(isz * count + 4); uint32_t *o = malloc(4 * (size_t)count + 4);
    if (!raw || !o || !index_cpu_read(addr, raw, isz * count)) { free(raw); free(o); return NULL; }
    late_host(LH_INDEX, addr, addr, isz * count);
    for (uint32_t i = 0; i < count; i++) o[i] = isz == 1 ? raw[i] : isz == 2 ? ((uint16_t *)raw)[i] : ((uint32_t *)raw)[i];
    free(raw); return o;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// A quad strip of n vertices has (n - 2) / 2 quads: an unpaired last vertex adds nothing, but the Vulkan triangle strip it is drawn as makes one more triangle of it.
static int32_t quad_strip_count(int32_t n) { return n < 4 ? 0 : n & ~1; }
// 1 = a part between restarts has such a vertex: the draw needs its complete quads as a list. Unreadable indices keep the strip (0)
static int quad_strip_unpaired(const p_draw_idx *di, uint32_t cut) {
    if (di->count < 3) return 0;
    uint32_t *ix = read_indices(di->ibuf, di->itype, (uint32_t)di->count), part = 0; int found = 0;
    if (!ix) return 0;
    for (int32_t i = 0; i <= di->count && !found; i++) {
        if (i < di->count && ix[i] != cut) { part++; continue; }
        found = part >= 3 && (part & 1); part = 0;
    }
    free(ix); return found;
}
#endif

static void index_release(uint32_t **p) {
    if (*p) free(*p);
}

// The dynamic state the command buffer holds: each draw sets only what changed (the draw path set some 25 states a draw). Valid from the first draw of a submission until
// something else binds a graphics pipeline with static state (the masked stencil clear: vka_dyn_invalidate) or the submission ends; every graphics pipeline of the draws has
// the same dynamic states (vka_pso.c), so binding one keeps them, except a mesh pipeline, which has no topology or primitive restart (vka_draw resets DY.topo / DY.pr after one)
static struct { int valid; VkPipeline pipe; VkViewport vp; VkRect2D sc; uint32_t mask_state, cull, ff, topo, dt, dw, dc, dbt, stt, dbe, rd, pr, sop[8], smask[6]; float db[3], bc[4], dbb[2], line_width; uint32_t coarse; } DY;
static inline void draw_bind_pipeline(VkPipeline p, const vka_dstate *d) {
    vk.vkCmdBindPipeline(g_draw_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    DY.pipe = p;
    // Adreno 740 can lose a held wide width across a triangle pipeline. Restore it even on a late instancing fallback.
    // Changed widths and a fresh command buffer get their normal dynamic setter below.
    if (d->line_width != 1.0f && DY.valid && g_dyn_filter && DY.line_width == d->line_width)
        vk.vkCmdSetLineWidth(g_draw_cb, d->line_width);
}
// What a game asks for, once for each of its first eight states: the rates it gives (8 entries a word, the lowest first; nvn_obj.h) and whether they are kept
static void coarse_told(const shading_st *s, unsigned c) {
    static shading_st seen[8]; static int n;   // the replay thread's
    for (int i = 0; i < n; i++) if (!memcmp(&seen[i], s, sizeof *s)) return;
    if (n == 8) return;
    seen[n++] = *s;
    int full = s->pal.rate[0] == 0x55555555u && s->pal.rate[1] == 0x55555555u;   // every entry is one run a pixel, whoever chooses
    if (c || full || (s->mode == 1 && !s->image && !nvn_coarse_rate(s))) VLOG("coarse shading: %ux%u pixels a pixel shader run (rates %08x %08x, %ux%u target)", 1u << (c & 15), 1u << (c >> 4), s->pal.rate[0], s->pal.rate[1], R.full_w, R.full_h);
    else VRED("coarse shading by %s: every pixel is shaded (rates %08x %08x, %ux%u target)", s->image && s->mode != 1 ? "an image and the shader's palette" : s->image ? "an image" : s->mode != 1 ? "the shader's palette" : "viewport",
              s->pal.rate[0], s->pal.rate[1], R.full_w, R.full_h);
}
// DM_VK_COARSE_SURFACES=1: one pixel shader run for two pixels side by side, 2: for 2x2, in depth tested draws to a colour target. Edges and depth keep every pixel, so thin geometry stays as
// fine as the target; a shader that discards (cut-out leaves, hair cards), writes depth, the sample mask or memory in a way a repeat would change (vka_spv_pixel_cuts) runs for every pixel.
// 0 (default): only what the game asks for. While on, a line every 120 frames says how many draws took it and what kept the others out
static int coarse_full(const shading_st *s) { return s->pal.rate[0] == 0x55555555u && s->pal.rate[1] == 0x55555555u; }   // every entry is one run a pixel, whoever chooses
enum { CS_TAKEN, CS_GAME, CS_TARGET, CS_DEPTH, CS_WRITES, CS_CUTS, CS_OTHER, CS_N };
static int coarse_why(vka_shader *fs, const vka_dstate *d) {
    if (d->shading.pal.on && !coarse_full(&d->shading)) return CS_GAME;
    if (!fs || !fs->e || !R.ncolor || !R.cf[0] || R.samples > 1 || d->vp_many) return CS_TARGET;
    if (!DY.dt) return CS_DEPTH;
    for (unsigned i = 0; i < fs->e->bind_count; i++) if (fs->b[i].kind == DMSH_VK_KIND_IMG || fs->b[i].kind == DMSH_VK_KIND_IMG_UBO || fs->b[i].kind == DMSH_VK_KIND_GMEM_LOG) return CS_WRITES;
    int tests = (fs->e->flags & DMSH_VK_F_ALPHA_TEST) && (!d->color.alpha_func || d->color.alpha_func == NVN_ALPHA_FUNC_ALWAYS);   // the translator's own discard, which such a draw never takes
    int cuts = vka_shader_pixel_cuts(fs);
    return cuts <= tests ? CS_TAKEN : cuts == VKA_CUTS_WRITE ? CS_WRITES : cuts == VKA_CUTS_ALL ? CS_OTHER : CS_CUTS;
}
static unsigned coarse_surface(vka_shader *fs, const vka_dstate *d) {   // the replay thread's
    int want = VKA_ENV("DM_VK_COARSE_SURFACES", 0);
    if (want <= 0) return 0;
    uint64_t vka_frame(void); static uint64_t n[CS_N], from; uint64_t f = vka_frame();
    if (f >= from + 120) {
        if (from) VLOG("coarse surfaces %d, the last %llu frames: %llu draws took it; left alone: %llu with the game's own rates, %llu without one plain colour target, %llu without a depth test, %llu whose shader writes memory, "
                       "%llu that discards, %llu that needs every sample", want, (unsigned long long)(f - from), (unsigned long long)n[CS_TAKEN], (unsigned long long)n[CS_GAME], (unsigned long long)n[CS_TARGET],
                       (unsigned long long)n[CS_DEPTH], (unsigned long long)n[CS_WRITES], (unsigned long long)n[CS_CUTS], (unsigned long long)n[CS_OTHER]);
        memset(n, 0, sizeof n); from = f;
    }
    int why = coarse_why(fs, d); n[why]++;
    return why != CS_TAKEN ? 0 : want == 1 ? 0x01 : 0x11;
}
static void set_coarse(unsigned c) {
    VkExtent2D e = {1u << (c & 15), 1u << (c >> 4)};
    const VkFragmentShadingRateCombinerOpKHR keep[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
    vk.vkCmdSetFragmentShadingRateKHR(g_draw_cb, &e, keep);
}
#define DY_SET(f, val, call) do { if (!DY.valid || !g_dyn_filter || memcmp(&DY.f, &(val), sizeof DY.f)) { memcpy(&DY.f, &(val), sizeof DY.f); call; } } while (0)
#define DY_SET1(f, val, call) do { uint32_t v_ = (val); if (!DY.valid || !g_dyn_filter || DY.f != v_) { DY.f = v_; call; } } while (0)
// The index buffer the command buffer holds: bound again only when it changes (DM_VK_VB_FILTER), forgotten with the dynamic state
static struct { int valid; VkBuffer b; VkDeviceSize o; VkIndexType t; } IB;
static uint32_t ib_cut;   // UINT32_MAX means the bound width's default marker
static void ib_bind(VkBuffer b, VkDeviceSize o, VkIndexType t) {
    if (IB.valid && g_vb_filter && IB.b == b && IB.o == o && IB.t == t) return;
    vk.vkCmdBindIndexBuffer(g_draw_cb, b, o, t); ib_cut = UINT32_MAX; IB.valid = 1; IB.b = b; IB.o = o; IB.t = t;
}
void vka_dyn_invalidate(void) { DY.valid = 0; VB.valid = 0; VBC.valid = 0; IB.valid = 0; g_pd[0].n = g_pd[1].n = 0; inst_reset(); }
// The GPU compares the whole restart index with an index of any width: one above an index type's range cuts nothing there
static uint32_t index_max(int itype) { return itype == 0 ? UINT8_MAX : itype == 1 ? UINT16_MAX : UINT32_MAX; }
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// Whether an indexed draw with restart on can be drawn. What the device cannot do itself is resolved on the CPU for a direct draw: list cuts (*compact_list, the indices of a
// primitive) and a cut other than the all-ones index (*recut, copied with that index in its place). 8-bit indices are widened on the CPU without device support, cuts with them
static int index_restart_ok(VkPrimitiveTopology topo, int itype, uint32_t cut, int indirect, uint32_t *compact_list, int *recut) {
    uint32_t group = 0;
    switch (topo) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: group = 1; break;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: group = 2; break;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST: group = 3; break;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: group = 4; break;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY: group = 6; break;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST:
        if (!V.patch_restart) return 0;
        break;
    default: break;
    }
    if (group && !V.list_restart) {
        if (indirect) return 0;
        *compact_list = group;
        return 1;
    }
    if (itype == 0 && !V.idx8) return 1;   // direct widening remaps the cut, indirect widening is refused
    if (cut == index_max(itype) || V.set_restart_index) return 1;
    return *recut = !indirect;
}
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
#define PT(i) do { if (g_prof) { uint64_t t_ = cntvct(); if ((i) > 0 && g_pt_ph == (i) - 1) g_prof_t[(i) > 0 ? (i) - 1 : 0] += t_ - g_prof_last; g_prof_last = t_; g_pt_ph = (i); } } while (0)
// ---------- Instanced runs (DM_VK_INSTANCE) ----------
// Donkey Kong Bananza draws many objects as runs of draws that repeat one mesh (the same pipeline, index range, base vertex and vertex streams) and differ only in where one
// 256-byte uniform block sits: the object's constants, read by the vertex shader and by the pixel shader through one binding each, moved by the same amount (a third of the
// level's draws, in runs of 32 on average). On an Adreno 740 (AYN Odin 2 Portal) every draw costs the GPU about 1-1.5 us however small, so such a run
// is drawn as one instanced draw: from its second draw on, the shaders are instanced variants (vka_spv_instance: the block read at data[i + d], d per instance
// from a uint vertex input at location 30, passed to the pixel shader as a flat input), the block is bound as a window from the run's first offset, and each further draw
// only writes its d into the run's table (an instance-rate vertex buffer) and raises the instance count of the run's indirect draw, in host-visible memory before the
// submission. A draw joins only when nothing was recorded since the run's last one (the encoder's call count): anything else closes the run and the draw is drawn alone.
// Variants are rewritten from the library's SPIR-V when a run first asks for them; a pair without both is never instanced. DM_VK_INSTANCE=1 turns the runs on (live; off by default)
uint64_t vka_enc_total(void);
int vka_enc_on(void);
enum { INST_LOC = 30, INST_BIND = 31, INST_CAP = 256 };
_Static_assert(INST_LOC == 30 && INST_BIND == 31, "inst_device_ok checks the device limits against these");
typedef struct { uint32_t binding, type; uint64_t a, b, c; } ikw;   // a write as compared: buffer, offset, range / sampler, view, layout
typedef struct {
    int valid; VkPipeline p; VkBuffer ib; VkDeviceSize io; VkIndexType it; uint32_t cnt, cut; int32_t bv; uint64_t mark;
    uint32_t nw; ikw w[64]; uint64_t ad[64];
    uint32_t nb, na, used, zb; int zero; VkVertexInputBindingDescription2EXT b[33]; VkVertexInputAttributeDescription2EXT a[32]; uint64_t va[16], vs[16];
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    uint64_t placement;
#endif
} isnap;
static isnap g_ia;   // the last direct indexed draw drawn alone that a run could start from
static struct { int open; isnap base; VkPipeline ipipe; uint32_t wv, wp; VkDeviceSize win_v, win_p; uint32_t *args, *table, n; uint64_t mark;
    // the fast join (inst_fast): the moved block's uniform slots and their addresses at the run's first draw, the state generation, the draw's own records
    int fast, iv, ip; vka_range uv, up; uint32_t gen; uint64_t ibuf; int32_t prim, itype; int has_rt, has_sc; p_set_rt rt; p_scissor sc; } RUN;
static uint64_t g_inst_runs, g_inst_joined, g_inst_falls, g_inst_fast;
static int inst_snap(isnap *s, VkPipeline p, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
    if (g_w.n > 64) return s->valid = 0;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // A join skips vertex and index binding. Only snapshot complete ordinary
    // placements, including the index range chosen earlier by inst_ib.
    if ((unsigned)di->itype > 2 || di->count <= 0) return s->valid = 0;
    uint64_t n = (uint64_t)di->count << di->itype;
    VkBuffer check; VkDeviceSize off;
    s->placement = vka_mem_gen();
    if (vka_addr_run(di->ibuf, n, &check, &off) != n || check != ib || off != io) return s->valid = 0;
    for (int st = 0; st < 16; st++) if ((VI.used >> st & 1) && d->vbuf[st].address && d->vbuf[st].size) {
        n = d->vbuf[st].size;
        if (vka_addr_run(d->vbuf[st].address, n, &check, &off) != n) return s->valid = 0;
    }
    if (s->placement != vka_mem_gen()) return s->valid = 0;
#endif
    s->p = p; s->ib = ib; s->io = io; s->it = it; s->cnt = (uint32_t)di->count; s->cut = d->restart.index; s->bv = di->base_vertex; s->nw = g_w.n;
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i]; ikw *k = &s->w[i]; k->binding = w->dstBinding | w->dstArrayElement << 16; k->type = w->descriptorType;
        if (w->pBufferInfo) { k->a = (uint64_t)w->pBufferInfo->buffer; k->b = w->pBufferInfo->offset; k->c = w->pBufferInfo->range; }
        else if (w->pImageInfo) { k->a = (uint64_t)w->pImageInfo->sampler; k->b = (uint64_t)w->pImageInfo->imageView; k->c = w->pImageInfo->imageLayout; }
        else { k->a = w->pTexelBufferView ? (uint64_t)*w->pTexelBufferView : 0; k->b = k->c = 0; }
        s->ad[i] = g_w.ad[i];
    }
    s->nb = VI.nb; s->na = VI.na; s->used = VI.used; s->zb = VI.zb; s->zero = VI.zero;
    memcpy(s->b, VI.b, VI.nb * sizeof *VI.b); memcpy(s->a, VI.a, VI.na * sizeof *VI.a);
    for (int st = 0; st < 16; st++) { s->va[st] = VI.used >> st & 1 ? d->vbuf[st].address : 0; s->vs[st] = VI.used >> st & 1 ? d->vbuf[st].size : 0; }
    return s->valid = 1;
}
// The same draw as snapshot s apart from its descriptors: index range, base vertex, vertex input and streams
static int inst_same_draw(const isnap *s, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (s->placement != vka_mem_gen()) return 0;
#endif
    if (d->restart.on && s->cut != d->restart.index) return 0;
    if (!s->valid || s->ib != ib || s->io != io || s->it != it || s->cnt != (uint32_t)di->count || s->bv != di->base_vertex) return 0;
    if (s->nb != VI.nb || s->na != VI.na || s->used != VI.used || s->zb != VI.zb || s->zero != VI.zero) return 0;
    if (memcmp(s->b, VI.b, VI.nb * sizeof *VI.b) || memcmp(s->a, VI.a, VI.na * sizeof *VI.a)) return 0;
    for (int st = 0; st < 16; st++) if (VI.used >> st & 1 && (s->va[st] != d->vbuf[st].address || s->vs[st] != d->vbuf[st].size)) return 0;
    return 1;
}
// g_w against snapshot s: 2 = the same but for one vertex uniform write and one pixel uniform write moved by the same amount (*wv, *wp, *delta); 0 = otherwise.
// With want_v / want_p given (a run's moved writes) only those may differ
static int inst_cmp(const isnap *s, uint32_t *wv, uint32_t *wp, int64_t *delta, int fixed) {
    if (g_w.n != s->nw) return 0;
    int nd = 0; uint32_t m[2] = {0, 0};
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i]; const ikw *k = &s->w[i];
        if ((w->dstBinding | w->dstArrayElement << 16) != k->binding || w->descriptorType != k->type) return 0;
        uint64_t a, b, c;
        if (w->pBufferInfo) { a = (uint64_t)w->pBufferInfo->buffer; b = w->pBufferInfo->offset; c = w->pBufferInfo->range; }
        else if (w->pImageInfo) { a = (uint64_t)w->pImageInfo->sampler; b = (uint64_t)w->pImageInfo->imageView; c = w->pImageInfo->imageLayout; }
        else { a = w->pTexelBufferView ? (uint64_t)*w->pTexelBufferView : 0; b = c = 0; }
        if (a == k->a && b == k->b && c == k->c) continue;
        if (w->descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || a != k->a || c != k->c || nd == 2) return 0;
        m[nd++] = i;
    }
    if (nd == 0 && fixed) { *delta = 0; return 2; }   // the run's base again
    if (nd != 2) return 0;
    uint32_t v = m[0], f = m[1];
    if (g_w.w[v].dstBinding < vka_vs_base || g_w.w[v].dstBinding >= vka_vs_base + DMSH_VK_STAGE_BINDINGS || g_w.w[f].dstBinding < DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS || g_w.w[f].dstBinding >= (DMSH_VK_STAGE_FS + 1) * DMSH_VK_STAGE_BINDINGS) return 0;
    int64_t dv = (int64_t)g_w.bi[v].offset - (int64_t)s->w[v].b, dp = (int64_t)g_w.bi[f].offset - (int64_t)s->w[f].b;
    if (dv != dp) return 0;
    if (fixed && (v != *wv || f != *wp)) return 0;
    *wv = v; *wp = f; *delta = dv; return 2;
}
// The instanced variant of shader s with the block at binding moved (NULL = none: the rewrite refused it)
static vka_shader *inst_variant_make(vka_shader *s, uint32_t binding);
// The frame path and the prewarm threads (instanced variants in the prewarm list: vka_inst_variant) share the cache, so one variant is made once
static pthread_mutex_t g_ivmu = PTHREAD_MUTEX_INITIALIZER;
static vka_shader *inst_variant(vka_shader *s, uint32_t binding) { pthread_mutex_lock(&g_ivmu); vka_shader *v = inst_variant_make(s, binding); pthread_mutex_unlock(&g_ivmu); return v; }
vka_shader *vka_inst_variant(vka_shader *s, uint32_t binding) { return VKA_ENV("DM_VK_INSTANCE", 0) && inst_device_ok() ? inst_variant(s, binding) : NULL; }
static vka_shader *inst_variant_make(vka_shader *s, uint32_t binding) {
    static struct { uint64_t key; uint32_t binding; vka_shader *v; } cache[128]; static int ncache;
    for (int i = 0; i < ncache; i++) if (cache[i].key == s->key && cache[i].binding == binding) return cache[i].v;
    if (ncache == 128) return NULL;
    vka_shader *v = NULL;
    {   // made from the library's SPIR-V (vka_spv_instance)
        VkShaderModule m = vka_shader_inst_module(s, binding, 30);
        if (m && (v = calloc(1, sizeof *v))) {
            vka_shader_own_init(v, s, m); v->key = s->key ^ VKA_INST_KEY_XOR; v->inst_bind = binding + 1;
            static _Atomic int nm; if (atomic_fetch_add(&nm, 1) < 32) VLOG("instanced runs: variant of %016llx (binding %u) made", (unsigned long long)s->key, binding);
        } else if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    cache[ncache].key = s->key; cache[ncache].binding = binding; cache[ncache++].v = v;
    return v;
}
static void inst_close(void) { RUN.open = 0; }
void vka_draw_run_break(void) { inst_close(); }
void inst_reset(void) { RUN.open = 0; g_ia.valid = 0; }
void inst_reset_on_ub(void) { inst_reset(); }
// A draw that joins the open run without its walk: nothing but the run's two uniform slots was bound since the run's last draw, nothing was recorded, the same
// draw record, targets and scissor; the slots moved by one amount inside the windows. Every other draw takes the full path (which may still join)
static int inst_fast(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw_idx *di) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (RUN.base.placement != vka_mem_gen()) return 0;
#endif
    if (d->bind_gen != RUN.gen || (d->restart.on && RUN.base.cut != d->restart.index)) return 0;
    if (RUN.n >= INST_CAP) return 0;
    if (vka_enc_total() != RUN.mark) return 0;
    if (di->ind || di->mdi_cnt || di->ibuf != RUN.ibuf || di->count != (int32_t)RUN.base.cnt || di->base_vertex != RUN.base.bv || di->itype != RUN.itype || di->prim != RUN.prim
        || di->instances > 1 || di->base_instance || d->b.base_instance) return 0;
    for (int st = 0; st < VKA_NSTAGE; st++) { uint32_t allow = st == 0 ? 1u << RUN.iv : st == 1 ? 1u << RUN.ip : 0; /* NVN stages: 0 vertex, 1 fragment */ if (d->ubo_dirty[st] & ~allow) return 0; }
    if (has_rt != RUN.has_rt || (has_rt && memcmp(rt, &RUN.rt, sizeof *rt)) || has_sc != RUN.has_sc || (has_sc && memcmp(sc, &RUN.sc, sizeof *sc))) return 0;
    vka_range v = d->b.ubo[0][RUN.iv], f = d->b.ubo[1][RUN.ip];
    int64_t dv = (int64_t)v.addr - (int64_t)RUN.uv.addr, dp = (int64_t)f.addr - (int64_t)RUN.up.addr;
    if (dv != dp || dv < 0 || (dv & 15) || v.size != RUN.uv.size || f.size != RUN.up.size) return 0;
    if ((uint64_t)dv + RUN.base.w[RUN.wv].c > RUN.win_v || (uint64_t)dv + RUN.base.w[RUN.wp].c > RUN.win_p) return 0;
    RUN.table[RUN.n++] = (uint32_t)(dv / 16); RUN.args[1] = RUN.n;
    memset(d->ubo_dirty, 0, sizeof d->ubo_dirty);
    g_inst_joined++; g_inst_fast++; g_draws++;
    return 1;
}
// After a run's first draw or a full-path join: what inst_fast compares against
static void inst_fast_arm(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw_idx *di, int first) {
    if (first) {
        RUN.fast = 0; RUN.iv = RUN.ip = -1;
        for (int i = 0; i < 16; i++) { if (RUN.iv < 0 && d->b.ubo[0][i].addr == g_w.ad[RUN.wv]) RUN.iv = i; if (RUN.ip < 0 && d->b.ubo[1][i].addr == g_w.ad[RUN.wp]) RUN.ip = i; }
        if (RUN.iv < 0 || RUN.ip < 0 || !g_w.ad[RUN.wv] || !g_w.ad[RUN.wp]) {
            static int n; if (n++ < 3) { char b[600]; size_t o = 0; for (int i = 0; i < 16; i++) o += (size_t)snprintf(b + o, sizeof b - o, " %llx/%llx", (unsigned long long)d->b.ubo[0][i].addr, (unsigned long long)d->b.ubo[1][i].addr);
                VLOG("fast join not armed: moved addresses %llx %llx (writes %u %u), slots vs/fs:%s", (unsigned long long)g_w.ad[RUN.wv], (unsigned long long)g_w.ad[RUN.wp], RUN.wv, RUN.wp, b); }
            return; }
        RUN.uv = d->b.ubo[0][RUN.iv]; RUN.up = d->b.ubo[1][RUN.ip];
        RUN.ibuf = di->ibuf; RUN.prim = di->prim; RUN.itype = di->itype;
        RUN.has_rt = has_rt; if (has_rt) RUN.rt = *rt; RUN.has_sc = has_sc; if (has_sc) RUN.sc = *sc;
        RUN.fast = VKA_ENV("DM_VK_INSTANCE_FAST", 1) != 0;
    }
    RUN.gen = d->bind_gen; memset(d->ubo_dirty, 0, sizeof d->ubo_dirty);
}
// The index buffer of a direct indexed draw as the draw would bind it; 0 = not one a run can take
static int inst_ib(const p_draw_idx *di, VkBuffer *ib, VkDeviceSize *io, VkIndexType *it) {
    *it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
    if (*it == VK_INDEX_TYPE_UINT8 && !V.idx8) return 0;
    return di->count > 0 && vka_addr(di->ibuf, isz * (uint64_t)di->count, ib, io, NULL) && !(*io % isz);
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
static VkRect2D exclusive_rect(const p_exclusive *box, unsigned half) {
    unsigned x = (box->x & 65535) >> half, y = (box->y & 65535) >> half;
    unsigned right = ((box->x >> 16) + half) >> half, bottom = ((box->y >> 16) + half) >> half;
    return (VkRect2D){{x, y}, {right - x, bottom - y}};
}
// Store the visible part as disjoint top, bottom, left and right strips.
// A covered draw still reaches the vertex stage with an empty scissor.
static unsigned exclusive_parts(VkRect2D sc, VkRect2D cut, VkRect2D out[4]) {
    int x = sc.offset.x, y = sc.offset.y, w = sc.extent.width, h = sc.extent.height;
    int l = cut.offset.x, t = cut.offset.y, r = l + cut.extent.width, b = t + cut.extent.height;
    if (l < x) l = x;
    if (t < y) t = y;
    if (r > x+w) r = x+w;
    if (b > y+h) b = y+h;
    if (l >= r || t >= b) { out[0] = sc; return 1; }
    unsigned n = 0;
    if (y < t) out[n++] = (VkRect2D){{x, y}, {w, t-y}};
    if (b < y+h) out[n++] = (VkRect2D){{x, b}, {w, y+h-b}};
    if (x < l) out[n++] = (VkRect2D){{x, t}, {l-x, b-t}};
    if (r < x+w) out[n++] = (VkRect2D){{r, t}, {x+w-r, b-t}};
    if (!n) out[n++] = (VkRect2D){{x, y}, {0, 0}};
    return n;
}

// Only repeat plain draw commands with no shader storage, raw addresses or generated stages.
static int exclusive_read_only(const vka_shader *sh) {
    if (!sh || !sh->e || sh->own_mod || sh->memu) return 0;
    for (unsigned i = 0; i < sh->e->bind_count; ++i) {
        switch (sh->b[i].kind) {
        case DMSH_VK_KIND_CBUF: case DMSH_VK_KIND_C1: case DMSH_VK_KIND_DRVCB: case DMSH_VK_KIND_SUPPORT:
        case DMSH_VK_KIND_TEX: case DMSH_VK_KIND_TBUF: case DMSH_VK_KIND_SAMP: case DMSH_VK_KIND_SAMP_TEX:
        case DMSH_VK_KIND_SAMP_ID: case DMSH_VK_KIND_TEX_UBO: case DMSH_VK_KIND_SAMP_UBO:
        case DMSH_VK_KIND_TEX_C2A: case DMSH_VK_KIND_SAMP_C2A: case DMSH_VK_KIND_TEX_POOL: case DMSH_VK_KIND_SAMP_POOL:
            break;
        default: return 0;
        }
    }
    return 1;
}

// The viewport swizzle the shader has to do (vka_gkey vp_swz, vka_spv_vp_swizzle): viewport 0's, 3 bits each for x, y and z, 0 where nothing or a flip of y alone is asked, which the viewport does.
// ponytail: one swizzle a draw, w as it is. A game that gives each viewport its own (a cube map drawn in one pass) needs it by gl_ViewportIndex in its geometry shader; logged below
static uint32_t vp_swizzle(const vka_dstate *d) {
    const uint8_t *s = d->vp_sw[0]; uint32_t all; memcpy(&all, s, 4);
    return !all || all == 0x100 || s[3] ? 0 : s[0] | (uint32_t)s[1] << 3 | (uint32_t)s[2] << 6;
}
// A draw's Vulkan viewport (the draw site's, and the occlusion test's header in vka_drawmesh.c); fw x fh: the implicit full-target viewport's size. The translator writes
// clip space with y up, origin upper left: the viewport is flipped for a lower-left window origin, then given a negative height
// (platform/android/SHADERS.md "Depth and Y")
static VkViewport draw_viewport_i(const vka_dstate *d, uint32_t fw, uint32_t fh, int i) {
    const float *dr = i ? d->drx[i] : d->dr; if (!(d->vp_mask >> i & 1)) i = 0;   // (a viewport never set: viewport 0's rectangle)
    int has = d->vp_mask >> i & 1;
    float vx = has ? d->vp[i][0] : 0, vy = has ? d->vp[i][1] : 0, vw = has ? d->vp[i][2] : (float)fw, vh = has ? d->vp[i][3] : (float)fh;
    // The window origin is the one the viewport was recorded with (p_viewports.origin), not the device's now: the replay runs behind the game's thread, which may have
    // switched it since. A capture from before the origin was recorded, and the implicit full-target viewport, take the device's
    if (has && d->vp_origin[i] ? d->vp_origin[i] == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT + 1 : vka_origin_ll()) { vy += vh; vh = -vh; }
    { uint32_t sw; memcpy(&sw, d->vp_sw[i], 4);
      if (sw == 0x100) { vy += vh; vh = -vh; }
      else if (sw && (!vp_swizzle(d) || memcmp(d->vp_sw[i], d->vp_sw[0], 4))) VRED_ONCE("viewport swizzle %d,%d,%d,%d not implemented (drawn unswizzled)", d->vp_sw[i][0], d->vp_sw[i][1] ^ 2, d->vp_sw[i][2] ^ 4, d->vp_sw[i][3] ^ 6); }
    float n0 = dr[0] < 0 ? 0 : dr[0] > 1 ? 1 : dr[0], n1 = dr[1] < 0 ? 0 : dr[1] > 1 ? 1 : dr[1];
    if (!vw) vw = 1; if (!vh) vh = 1;
    return (VkViewport){vx, vy + vh, vw, -vh, n0, n1};
}
VkViewport draw_viewport(const vka_dstate *d, uint32_t fw, uint32_t fh) { return draw_viewport_i(d, fw, fh, 0); }
// A scissor rectangle (none: the whole area) inside the render area, in the area's pixels; 0 when nothing of it is left
static int draw_scissor(const p_scissor *sc, VkRect2D area, int half, VkRect2D *out) {
    *out = area; if (!sc) return 1;
    int64_t x0 = sc->x < 0 ? 0 : sc->x, y0 = sc->y < 0 ? 0 : sc->y, x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
    if (half) {
        x0 /= 2; y0 /= 2;
        x1 = sc->w > 0 ? (x1 + 1) / 2 : x0;
        y1 = sc->h > 0 ? (y1 + 1) / 2 : y0;
    }
    if (x1 > area.extent.width) x1 = area.extent.width; if (y1 > area.extent.height) y1 = area.extent.height;
    if (x1 <= x0 || y1 <= y0) { *out = (VkRect2D){{0, 0}, {0, 0}}; return 0; }
    *out = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}}; return 1;
}
int mesh_skip(uint64_t key) {
    static live_str l; const char *sk = live_get(&l, "DM_VK_MESH_SKIP");
    if (!sk || !*sk) return 0;
    char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key);
    return strstr(sk, hex) != NULL;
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
// DM_VK_SHADER_STATS=1 (live): draws and vertices per vertex / pixel / geometry shader triple, the top ones logged every 2 s as per-second rates ("shader stats"),
// to find which shaders a slow scene spends its GPU time on. Joined draws of an instanced run (the fast path) count under the run's shaders.
// DM_VK_SKIP_FS=<fragment key>[,...] (live, up to 8): drops all draws of those pixel shaders, to measure their GPU cost; the picture is wrong
typedef struct { uint64_t vs, fs, gs; double draws, verts, joined, ind, inst; } ss_ent;
static ss_ent g_ss[4096];
static int g_ss_n, g_ss_last = -1;
static uint64_t g_ss_t0, g_ss_tick;
static int ss_cmp(const void *a, const void *b) { double x = ((const ss_ent *)a)->verts, y = ((const ss_ent *)b)->verts; return x < y ? 1 : x > y ? -1 : 0; }
static void ss_dump(void) {
    double sec = (double)(ss_now() - g_ss_t0) / 1e9, tv = 0, td = 0; if (sec <= 0) return;
    static ss_ent tmp[4096]; int n = 0;
    for (int i = 0; i < 4096; i++) if (g_ss[i].vs) { tmp[n++] = g_ss[i]; tv += g_ss[i].verts; td += g_ss[i].draws; }
    qsort(tmp, (size_t)n, sizeof *tmp, ss_cmp);
    VLOG("shader stats: %d shader sets, %.0f draws/s, %.1f M vertices/s; top by vertices (draws/s, M vertices/s, vertices a draw, joined runs %%, indirect %%, instances a draw):", n, td / sec, tv / sec / 1e6);
    for (int i = 0; i < n && i < 14; i++) {
        ss_ent *e = &tmp[i];
        VLOG("shader stats: vs %016llx fs %016llx%s: %.0f, %.2f, %.0f, %.0f%%, %.0f%%, %.1f", (unsigned long long)e->vs, (unsigned long long)e->fs, e->gs ? " +gs" : "",
             e->draws / sec, e->verts / sec / 1e6, e->draws ? e->verts / e->draws : 0, e->draws ? 100 * e->joined / e->draws : 0,
             e->draws ? 100 * e->ind / e->draws : 0, e->draws ? e->inst / e->draws : 0);
        if (e->gs) VLOG("shader stats:   (geometry shader %016llx)", (unsigned long long)e->gs);
    }
    memset(g_ss, 0, sizeof g_ss); g_ss_n = 0; g_ss_last = -1; g_ss_t0 = ss_now();
}
static int ss_slot(uint64_t vs, uint64_t fs, uint64_t gs) {
    uint64_t h = (vs * 0x9E3779B97F4A7C15ull) ^ (fs * 0xC2B2AE3D27D4EB4Full) ^ gs; unsigned i = (unsigned)(h >> 52) & 4095;
    for (int k = 0; k < 4096; k++, i = (i + 1) & 4095) {
        if (!g_ss[i].vs) { if (g_ss_n > 3500) return -1; g_ss[i].vs = vs; g_ss[i].fs = fs; g_ss[i].gs = gs; g_ss_n++; return (int)i; }
        if (g_ss[i].vs == vs && g_ss[i].fs == fs && g_ss[i].gs == gs) return (int)i;
    }
    return -1;
}
static void ss_tick(void) { if (!g_ss_t0) g_ss_t0 = ss_now(); if (!(++g_ss_tick & 4095) && ss_now() - g_ss_t0 > 2000000000ull) ss_dump(); }
typedef struct { uint32_t gen; uint64_t keys[8]; int nk; } fs_keys;   // a switch's list of up to 8 pixel shader keys, parsed when a switch changes (vka_env_gen)
static int fs_keys_hit(fs_keys *l, const char *name, uint64_t fs) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != l->gen) { l->gen = g; l->nk = 0; const char *e = getenv(name); while (e && *e && l->nk < 8) { char *end; uint64_t k = strtoull(e, &end, 16); if (end == e) break; l->keys[l->nk++] = k; e = *end ? end + 1 : end; } }
    for (int i = 0; i < l->nk; i++) if (l->keys[i] == fs) return 1;
    return 0;
}
static int skip_fs(uint64_t fs) { static fs_keys l = {.gen = ~0u}; return fs_keys_hit(&l, "DM_VK_SKIP_FS", fs); }
// DM_VK_TINT_FS=<fragment key>[,…] (live, up to 8; diagnostic): every float colour target those pixel shaders write blends to magenta (the blend constant times one plus
// the target times zero), so a draw that paints black, which dropping (DM_VK_SKIP_FS) cannot show over a depth prepass, shows where it lands. Depth, stencil, the channel
// mask and logic op stay the game's; the draw's blend state is put back when it returns (tint_restore), so no other draw sees it
typedef struct { vka_dstate *d; color_st color; blend_st blend[8]; float bc[4]; } tint_save;
static int tint_fs(uint64_t fs) { static fs_keys l = {.gen = ~0u}; return fs_keys_hit(&l, "DM_VK_TINT_FS", fs); }
static void tint_restore(tint_save *t) {
    if (!t->d) return;
    t->d->color = t->color; memcpy(t->d->blend, t->blend, sizeof t->blend); memcpy(t->d->blend_color, t->bc, sizeof t->bc);
}
static void tint_apply(tint_save *t, vka_dstate *d) {
    t->d = d; t->color = d->color; memcpy(t->blend, d->blend, sizeof t->blend); memcpy(t->bc, d->blend_color, sizeof t->bc);
    d->color.blend_en = 0xff;
    for (unsigned i = 0; i < 8; i++)
        d->blend[i] = (blend_st){.target = i, .src_rgb = NVN_BLEND_FUNC_CONSTANT_COLOR, .dst_rgb = NVN_BLEND_FUNC_ZERO, .src_a = NVN_BLEND_FUNC_CONSTANT_ALPHA,
                                 .dst_a = NVN_BLEND_FUNC_ZERO, .eq_rgb = NVN_BLEND_EQUATION_ADD, .eq_a = NVN_BLEND_EQUATION_ADD};
    static const float magenta[4] = {1, 0, 1, 1}; memcpy(d->blend_color, magenta, sizeof magenta);
}
// DM_VK_BIND_LOG=<hex key>[,…] (live): whether a or b (0: none) is one of its keys. The keys are parsed when a switch changes (vka_env_gen, as skip_fs), not read
// with getenv at every draw and dispatch: that walk of the environment was 5.6 % of the replay thread's CPU in a game of ~4,000 draws a frame with the switch unset
int bind_log_hit(uint64_t a, uint64_t b) {
    static uint32_t gen = ~0u; static uint64_t keys[64]; static int nk;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; nk = 0; for (const char *q = getenv("DM_VK_BIND_LOG"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    for (int i = 0; i < nk; i++) if ((a && keys[i] == a) || (b && keys[i] == b)) return 1;
    return 0;
}

// DM_VK_BISECT=<stage>:<mask hex>:<value hex> (live): drops the draws (stages 0-4) or dispatches (stage 5) whose shader of that stage has
// key & mask == value; a draw without a shader in that stage is kept, and so is one with a geometry shader unless the stage is 2. To find a shader by halving: mask 0 drops every draw that has the stage at all
int bisect_drop(vka_shader *const *sh) {
    static uint32_t gen = ~0u; static int stage = -1; static uint64_t mask, val; static _Atomic unsigned long long n;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; stage = -1; const char *e = getenv("DM_VK_BISECT"); unsigned long long m = 0, v = 0; int st = -1;
        if (e && sscanf(e, "%d:%llx:%llx", &st, &m, &v) == 3 && st >= 0 && st < VKA_NSTAGE) { stage = st; mask = m; val = v; VLOG("bisect: dropping stage %d shaders with key & %llx == %llx", st, m, v); } }
    if (stage < 0 || !sh[stage] || (sh[stage]->key & mask) != val) return 0;
    if (stage != 2 && stage < 5 && sh[2]) return 0;   // a draw with a geometry shader is dropped only by a geometry stage bisect
    if (atomic_fetch_add(&n, 1) % 100000 == 0) VLOG("bisect: dropped %llu so far (last %016llx)", (unsigned long long)n + 1, (unsigned long long)sh[stage]->key);
    return 1;
}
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
// Any of the shaders may write memory, by their bindings alone (no walk)
static int may_write_memory(vka_shader *const *sh) {
    for (int stage = 0; stage < VKA_NSTAGE; stage++) {
        const vka_shader *shader = sh[stage];
        if (!shader) continue;
        for (unsigned j = 0; j < shader->e->bind_count; j++) {
            const dmsh_vk_bind *binding = &shader->b[j];
            if ((binding->flags & (DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC | DMSH_VK_BF_NOSLOT)) ||
                binding->kind == DMSH_VK_KIND_GMEM_LOG || binding->kind == DMSH_VK_KIND_UNKNOWN)
                return 1;
        }
    }
    return 0;
}
// A vertex draw that changes nothing (vka_deaddraw.h): not drawn (DM_VK_DEAD_DRAWS, live). It counts apart from the skipped draws: nothing of the picture is missing
static uint64_t g_dead_draws;
uint64_t vka_dead_draws(void) { return g_dead_draws; }
static int dead_draw(const vka_dstate *d, vka_shader *const *sh, const p_set_rt *rt, int has_rt) {
    if (d->rast_discard || d->tf_on || vka_oq_counting()) return 0;
    vkdd_state s = {.chmask = d->chmask.mask, .fout = sh[1] ? sh[1]->e->fout_mask : 0, .dt = d->ds.dt, .dw = d->ds.dw, .st = d->ds.st, .wmask = {d->st_wmask[0], d->st_wmask[1]}};
    if (has_rt) {
        for (int c = 0; c < rt->n && c < 8; c++) s.bound |= rt->color[c] ? 1u << c : 0;
        s.depth = rt->depth != NULL;
    }
    return !vkdd_writes_targets(&s) && !may_write_memory(sh) && VKA_ENV("DM_VK_DEAD_DRAWS", 1);
}
// Lower vegetation detail removes only the profile's reviewed mesh draws. vegetation_cut_p says whether a draw is one of them and changes nothing (the look-ahead of
// vka_drawmesh.c asks it with the same shaders, so a draw the cut omits gets no mesh work); vegetation_cut is the draw site's and counts
int vegetation_cut_p(const vka_dstate *d, vka_shader *const *sh) {
    if (!DM_GAME_NMESH_VEGETATION_CUT || VKA_ENV("DM_VK_VEGETATION", 1) || d->tf_on) return 0;
    static const uint64_t keys[] = DM_GAME_MESH_VEGETATION_CUT;
    unsigned i = 0;
    while (i < DM_GAME_NMESH_VEGETATION_CUT && keys[i] != sh[7]->key) i++;
    return i < DM_GAME_NMESH_VEGETATION_CUT && !may_write_memory(sh);
}
static int vegetation_cut(const vka_dstate *d, vka_shader *const *sh) {
    if (!vegetation_cut_p(d, sh)) return 0;
    static uint64_t omitted;
    if (++omitted == 1 || omitted % 4096 == 0)
        VLOGQ(draw, "lower vegetation detail: %llu mesh draws omitted", (unsigned long long)omitted);
    return 1;
}

// Profile mesh_prepass_cut (<prepass mesh shader key> <colour pass mesh shader key> [<map>] rows). A WORKAROUND for a driver fault, cause open (docs/reference/rendering.md
// "Depth-only mesh prepass drawn as spikes on Qualcomm's driver"): on Qualcomm's driver the depth-only prepass mesh draws of Ocarina of Time's foliage rasterize triangles
// with a corner at a position none of the draw's outputs holds (white spikes; an output dump shows the module computes and stores right), while the colour pass's own
// mesh modules draw the same instances right. The colour pass tests EQUAL against that prepass and has no alpha test of its own: the prepass's pixel shader cuts the
// foliage cards out (alpha against a material threshold), so the depth it writes is the cut-out shape. So a depth-only draw (depth test and write on, no colour channel
// written) of a listed prepass mesh shader is not drawn; what it was drawn with is kept (prepass_note). With a map, the colour pass's draw (its mesh shader, EQUAL) first
// draws that depth itself (prepass_draw): its own mesh module, the prepass's pixel shader with its inputs moved to where the colour mesh module writes the same values
// (vka_shader_remap), the prepass's pixel bindings and depth / stencil / rasterizer state, no colour written; then the colour draw as the game asked. The depth then has
// the cut-out foliage and the colour pass draws only there, as with a working prepass, but into the colour pass's depth target, after the objects drawn between the two
// passes. Without a map, or with no prepass draw kept from this frame or the one before, the colour draw tests LEQUAL instead (the old cut: whole cards, no foliage depth).
// A prepass draw is cut only into a depth image of the shape the pair's colour draws tested EQUAL against within the last few frames (g_pp_dep, vka_prepass.h: by
// shape, since the game initializes its scene depth texture anew each frame): a depth-only draw of the same mesh
// module elsewhere (a shadow map: Ocarina of Time's task-shaded foliage programs serve both) is drawn as the game asks, and so is the first one, before any colour draw
// was seen (its colour draw then keeps EQUAL). A depth-only mesh draw followed by an EQUAL colour draw from the
// same indirect record that no row lists gets a [RED] line once per pair (prepass_unlisted), so a missing row shows in a log.
// On Qualcomm's driver (driverID) by default; DM_VK_MESH_PREPASS_SKIP=0 off, =1 on every driver; DM_VK_MESH_PREPASS_DEPTH=0 never the depth draw (the old cut)
typedef struct {
    int pair; uint64_t ind, frame, seq; vka_shader *fs;   // the prepass draw's pair, indirect record (0: direct), frame, order and pixel shader
    typeof(((vka_bstate *)0)->message[1]) message;
    uint32_t message_bound, accel_bound;
    uint64_t accel[32];
    vka_range ubo[16], ssbo[16]; uint64_t tex[VKA_NTEX], samp[128], img[32], s_ssbo, s_tex;   // its pixel stage's bindings and their stamps
    int tex_base, samp_base;
    ds_st ds; uint32_t st_vmask[2], st_wmask[2], st_ref[2]; poly_st poly; p_poly_offset po; int depth_clamp; vka_raster_state raster; uint32_t exclusive_on; p_exclusive exclusive; p_depth_bounds dbnd; color_st color; float alpha_ref, line_width; ms_st ms; uint32_t sample_mask; shading_st shading;
} prepass_snap;
static prepass_snap g_pps[32];
static uint64_t g_pps_seq;   // the prepass draws last seen, by pair and indirect record
vka_shader *g_fs_sub;   // set while prepass_draw draws: the pixel shader in place of the bound one, and no mesh_cut
static int g_sub_drawn;        // prepass_draw's draw got as far as its draw command
int g_pp_side;          // set while prepass_side draws: no mesh_cut
static void prepass_note(const vka_dstate *d, int i, uint64_t ind, vka_shader *fs) {
    uint64_t vka_frame(void);
    prepass_snap *s = &g_pps[0];
    for (int k = 0; k < 32; k++) { prepass_snap *t = &g_pps[k]; if (t->fs && t->pair == i && t->ind == ind) { s = t; break; } if (t->seq < s->seq) s = t; }   // its own slot, else the oldest
    s->pair = i; s->ind = ind; s->frame = vka_frame(); s->seq = ++g_pps_seq; s->fs = fs;
    s->tex_base = d->b.tex_base; s->samp_base = d->b.samp_base;
    s->message = d->b.message[1];
    s->message_bound = d->b.message_bound & (1u << 1);
    s->accel_bound = d->b.accel_bound[1];
    if (s->accel_bound) memcpy(s->accel, d->b.accel[1], sizeof s->accel);
    memcpy(s->ubo, d->b.ubo[1], sizeof s->ubo); memcpy(s->ssbo, d->b.ssbo[1], sizeof s->ssbo); memcpy(s->tex, d->b.tex[1], sizeof s->tex);
    memcpy(s->samp, d->b.samp[1], sizeof s->samp); memcpy(s->img, d->b.img[1], sizeof s->img); s->s_ssbo = d->s_ssbo[1]; s->s_tex = d->s_tex[1];
    s->ds = d->ds; memcpy(s->st_vmask, d->st_vmask, sizeof s->st_vmask); memcpy(s->st_wmask, d->st_wmask, sizeof s->st_wmask); memcpy(s->st_ref, d->st_ref, sizeof s->st_ref);
    s->poly = d->poly; s->po = d->po; s->depth_clamp = d->depth_clamp; s->raster = d->raster;
    s->exclusive_on = d->exclusive_on; s->exclusive = d->exclusive[0]; s->dbnd = d->dbnd; s->color = d->color; s->alpha_ref = d->alpha_ref; s->line_width = d->line_width; s->ms = d->ms; s->sample_mask = d->sample_mask; s->shading = d->shading;
}
// The prepass draw of pair i a colour draw takes its depth from: the one of its own indirect record (the game draws both passes of a batch from one record), else the
// pair's latest; from this frame or the one before. NULL: none
static const prepass_snap *prepass_find(int i, uint64_t ind) {
    uint64_t vka_frame(void), f = vka_frame();
    const prepass_snap *own = NULL, *any = NULL;
    for (int k = 0; k < 32; k++) {
        const prepass_snap *t = &g_pps[k];
        if (!t->fs || t->pair != i || f - t->frame > 1) continue;
        if (t->ind == ind && (!own || t->seq > own->seq)) own = t;
        if (!any || t->seq > any->seq) any = t;
    }
    return own ? own : any;
}
// The depth target's identity: its shape (vka_prepass.h; not its texture's Initialize serial, which Ocarina of Time renews every frame); 0: none
static uint64_t depth_id(const p_set_rt *rt, int has_rt) {
    if (!has_rt || !rt || !rt->depth) return 0;
    const tex_t *t = rt->depth; const view_t *v = rt->has_dview ? &rt->dview : NULL;
    return vkpp_depth_shape(v && v->set_format ? v->format : (uint32_t)t->d.format, t->d.width, t->d.height, t->d.depth, (uint32_t)t->d.samples, v && v->set_layers ? v->min_layer : 0);
}
// A depth-only draw: depth test and write on, no colour channel of a bound target written
static int depth_only(const vka_dstate *d, const p_set_rt *rt, int has_rt) {
    if (!d->ds.dt || !d->ds.dw) return 0;
    for (int c = 0; has_rt && rt && c < rt->n && c < 8; c++) if (rt->color[c] && (d->chmask.mask >> 4 * c & 0xf)) return 0;
    return 1;
}
// Pair i's colour draws: the depth images they tested EQUAL against and when; the frame its prepass draw was last cut (vka_prepass.h)
static vkpp_pair g_pp_dep[64];
// Diagnostic (prepass_unlisted): the depth-only mesh draws of the last frames, and the pairs already reported
static struct { uint64_t key, ind, dep, frame, fs; } g_dom[16];
static int g_dom_next;
static uint64_t g_unlisted[64][2];
static int g_unlisted_n;
static int prepass_listed(uint64_t prepass, uint64_t colour) {
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
    for (int i = 0; i < DM_GAME_NMESH_PREPASS_CUT; i++) if (cut[i][0] == prepass && cut[i][1] == colour) return 1;
    return 0;
}
// A depth-only mesh draw is remembered; an EQUAL mesh draw from the indirect record of one in this frame or the one before, into the same depth image, whose pair no row
// lists, gets a [RED] line once per pair: a depth prepass the workaround does not cover (direct draws are not matched: no record ties them)
static void prepass_unlisted(const vka_dstate *d, const p_set_rt *rt, int has_rt, uint64_t key, uint64_t ind, const vka_shader *fs, uint64_t f) {
    uint64_t dep = depth_id(rt, has_rt);
    if (!ind || !dep) return;
    if (depth_only(d, rt, has_rt)) {
        int s = g_dom_next;
        for (int k = 0; k < 16; k++) if (g_dom[k].key == key && g_dom[k].ind == ind) { s = k; break; }
        if (s == g_dom_next) g_dom_next = (g_dom_next + 1) % 16;
        g_dom[s].key = key; g_dom[s].ind = ind; g_dom[s].dep = dep; g_dom[s].frame = f; g_dom[s].fs = fs ? fs->key : 0;
        return;
    }
    if (d->ds.df != NVN_DEPTH_FUNC_EQUAL) return;
    for (int k = 0; k < 16; k++) {
        if (g_dom[k].ind != ind || g_dom[k].dep != dep || f - g_dom[k].frame > 1 || g_dom[k].key == key || prepass_listed(g_dom[k].key, key)) continue;
        int seen = 0;
        for (int j = 0; j < g_unlisted_n; j++) if (g_unlisted[j][0] == g_dom[k].key && g_unlisted[j][1] == key) seen = 1;
        if (seen || g_unlisted_n >= 64) continue;
        g_unlisted[g_unlisted_n][0] = g_dom[k].key; g_unlisted[g_unlisted_n++][1] = key;
        VRED("mesh_prepass_cut: a depth-only draw of mesh %016llx (pixel shader %016llx), then an EQUAL draw of mesh %016llx (pixel shader %016llx) from the same indirect record "
             "and depth image, and no profile row lists the pair: its prepass is drawn as the game asks (prepare/shaders/mesh_prepass_pairs.py; rendering.md \"Depth-only mesh "
             "prepass drawn as spikes on Qualcomm's driver\")", (unsigned long long)g_dom[k].key, (unsigned long long)g_dom[k].fs, (unsigned long long)key, fs ? (unsigned long long)fs->key : 0ull);
    }
}
// -1: a prepass draw, not drawn; 1: a colour draw to test LEQUAL for EQUAL; 2 + i: a colour draw that prepass_draw gives its depth first (pair i); 0: neither
static int mesh_cut(const vka_dstate *d, const p_set_rt *rt, int has_rt, uint64_t key, uint64_t ind, vka_shader *fs) {
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
    if (g_fs_sub || g_pp_side) return 0;
    int m = VKA_ENV("DM_VK_MESH_PREPASS_SKIP", -1);
    if (m < 0 ? V.memu || V.driver_id != VK_DRIVER_ID_QUALCOMM_PROPRIETARY : !m) return 0;   // (through compute the driver's mesh stage, whose fault this is, is not used)
    uint64_t vka_frame(void), f = vka_frame() + 1, dep = depth_id(rt, has_rt);
    prepass_unlisted(d, rt, has_rt, key, ind, fs, f);
    for (int i = 0; i < DM_GAME_NMESH_PREPASS_CUT && i < 64; i++) {
        if (key == cut[i][1]) {
            if (d->ds.df != NVN_DEPTH_FUNC_EQUAL) return 0;
            if (!vkpp_colour(&g_pp_dep[i], dep, f)) return 0;   // no prepass draw of the pair cut lately: it was drawn as asked (or not at all), EQUAL as asked
            return cut[i][3] && VKA_ENV("DM_VK_MESH_PREPASS_DEPTH", 1) && prepass_find(i, ind) ? 2 + i : 1;
        }
        if (key != cut[i][0]) continue;
        if (!depth_only(d, rt, has_rt)) return 0;
        // only into a depth image of the shape the pair's colour draws tested EQUAL against in the last 4 frames: a depth-only draw into another (a shadow map) is drawn as asked
        if (!vkpp_prepass(&g_pp_dep[i], dep, f)) return 0;
        if (cut[i][3] && fs) prepass_note(d, i, ind, fs);
        return -1;
    }
    return 0;
}
// The prepass's depth for the colour draw of pair i (mesh_cut): the same draw record with the colour draw's mesh stages and targets, the prepass's pixel shader (moved
// inputs), pixel bindings and depth / stencil / rasterizer state, no colour channel written. 0 = not drawn (the pixel shader refused the move, or the draw stopped
// before its draw command): the caller tests LEQUAL
static int prepass_draw(const vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, int i) {
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
    const prepass_snap *s = prepass_find(i, dw->ind);
    vka_shader *fs = s ? vka_shader_remap(s->fs, cut[i][2]) : NULL;
    if (!fs) return 0;
    static vka_dstate d2; d2 = *d;
    d2.b.tex_base = s->tex_base; d2.b.samp_base = s->samp_base;
    d2.b.message[1] = s->message;
    d2.b.message_bound = (d2.b.message_bound & ~(1u << 1)) | s->message_bound;
    d2.b.accel_bound[1] = s->accel_bound;
    if (s->accel_bound) memcpy(d2.b.accel[1], s->accel, sizeof s->accel);
    memcpy(d2.b.ubo[1], s->ubo, sizeof s->ubo); memcpy(d2.b.ssbo[1], s->ssbo, sizeof s->ssbo); memcpy(d2.b.tex[1], s->tex, sizeof s->tex);
    memcpy(d2.b.samp[1], s->samp, sizeof s->samp); memcpy(d2.b.img[1], s->img, sizeof s->img); d2.s_ssbo[1] = s->s_ssbo; d2.s_tex[1] = s->s_tex;
    d2.ds = s->ds; memcpy(d2.st_vmask, s->st_vmask, sizeof d2.st_vmask); memcpy(d2.st_wmask, s->st_wmask, sizeof d2.st_wmask); memcpy(d2.st_ref, s->st_ref, sizeof d2.st_ref);
    d2.poly = s->poly; d2.po = s->po; d2.depth_clamp = s->depth_clamp; d2.raster = s->raster;
    d2.exclusive_on = s->exclusive_on; d2.exclusive[0] = s->exclusive; d2.dbnd = s->dbnd; d2.color = s->color; d2.alpha_ref = s->alpha_ref; d2.line_width = s->line_width; d2.ms = s->ms; d2.sample_mask = s->sample_mask; d2.shading = s->shading;
    d2.chmask.mask = 0;
    static _Atomic int logged; if (atomic_fetch_add(&logged, 1) < 4)
        VLOGQ(shader, "mesh_prepass_cut: the depth of prepass %016llx drawn with colour mesh %016llx and pixel shader %016llx (inputs moved), then the colour pass as asked",
             (unsigned long long)cut[i][0], (unsigned long long)cut[i][1], (unsigned long long)s->fs->key);
    prepass_colour = d; g_fs_sub = fs; g_sub_drawn = 0;
    draw_body(&d2, rt, has_rt, sc, has_sc, dw, NULL);
    g_fs_sub = NULL; prepass_colour = NULL;
    return g_sub_drawn;
}
// A task or mesh shader of the draw writes guest memory (vka_prepass.h)
static int mesh_writes(vka_shader *const *sh) {
    for (int st = 6; st <= 7; st++) if (sh[st] && vkpp_binds_write(sh[st]->b, sh[st]->e->bind_count)) return 1;
    return 0;
}
// A cut prepass draw (mesh_cut -1) whose task or mesh shader writes guest memory is still run, with rasterizer discard: its writes happen, nothing is rasterized. Ocarina of
// Time's foliage prepass mesh shaders that write (65a079a285d693a0 and others: an atomic add into a storage buffer per drawn instance) feed what the game draws next; with the
// prepass not run at all, the colour pass of those plants drew nothing (the trees' leaves, flowers and ferns of Kokiri Forest were missing on Qualcomm's driver, 2026-11-12).
// DM_VK_MESH_PREPASS_SIDE=0 (live): not run, as before
static void prepass_side(const vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, vka_shader *const *sh) {
    if (!VKA_ENV("DM_VK_MESH_PREPASS_SIDE", 1) || !mesh_writes(sh)) return;
    static vka_dstate d2; d2 = *d; d2.rast_discard = 1;
    static _Atomic int logged; if (atomic_fetch_add(&logged, 1) < 4)
        VLOGQ(shader, "mesh_prepass_cut: prepass %016llx writes guest memory: run with rasterizer discard, so its writes happen and nothing is rasterized", (unsigned long long)sh[7]->key);
    g_pp_side = 1; draw_body(&d2, rt, has_rt, sc, has_sc, dw, NULL); g_pp_side = 0;
}
// Runs of rasterizer-discard draws (vertex shaders that write memory later draws read) in render passes of their own, and a transfer read of what a run wrote where it ends,
// after nx2android's Vulkan backend (Xenoblade Chronicles 3's slivers and grass there). NVN's GPU runs a pass's draws in order; Adreno runs the vertex shaders of a pass's draws
// in its binning pass, so a draw can read vertices an earlier rasterizer-discard draw of the same pass has not written yet; with barriers alone later passes still met
// unwritten data there, and a 4-byte copy of each written buffer at the run's end settled it. Experimental, default off until a game here is shown to need it:
// DM_VK_RD_SPLIT=1 (live) gives runs a pass of their own; DM_VK_RD_TOUCH=1 (live) adds the read
static int g_rd_prev;
static uint64_t g_rd_wa[16];
static int g_rd_nwa;
static uint64_t g_rd_runs, g_rd_reads;
static void rd_touch(void) {
    VkBuffer seen[16]; int ns = 0;
    for (int i = 0; i < g_rd_nwa; i++) {
        VkBuffer b; VkDeviceSize o; if (!vka_addr(g_rd_wa[i], 4, &b, &o, NULL)) continue;
        int dup = 0; for (int j = 0; j < ns; j++) dup |= seen[j] == b;
        if (dup) continue;
        seen[ns++] = b;
        vka_span s; if (!vka_scratch(4, 4, &s)) return;
        VkBufferCopy r = {o, s.off, 4}; vka_barrier(g_draw_cb); vk.vkCmdCopyBuffer(g_draw_cb, b, s.buf, 1, &r); vka_barrier(g_draw_cb); g_rd_reads++;
    }
}
static void rd_run(const vka_dstate *d) {
    int rd = d->rast_discard;
    if (rd != g_rd_prev && VKA_ENV("DM_VK_RD_SPLIT", 0)) {
        inst_close(); vka_rp_end();
        if (rd && (++g_rd_runs == 1 || g_rd_runs % 4096 == 0)) VLOG("rasterizer-discard runs in passes of their own: %llu runs, %llu buffer reads at their ends", (unsigned long long)g_rd_runs, (unsigned long long)g_rd_reads);
    }
    if (rd) {
        if (!g_rd_prev) g_rd_nwa = 0;
        for (int r = 0; r < 16 && g_rd_nwa < 16; r++) { uint64_t x = d->b.ssbo[0][r].addr; int have = 0; for (int i = 0; i < g_rd_nwa; i++) have |= g_rd_wa[i] == x; if (x && !have) g_rd_wa[g_rd_nwa++] = x; }
    } else if (g_rd_prev && !R.on && VKA_ENV("DM_VK_RD_TOUCH", 0)) rd_touch();
    g_rd_prev = rd;
}
// The attachmentless capture pass must end even if its pipeline or bindings fail.
static void tf_close(int *capture) {
    if (*capture) {
        vka_rp_end();
        if (*capture < 0) vka_tf_gather();   // only once the draw that produced the scratch records was actually recorded
        vka_tf_count();
    }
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
        inst_close();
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

static void grid_draw_note(const vka_dstate *d, vka_shader *const *sh, const vka_gkey *k,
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

// A patch draw (DM_VK_TESS, default on) needs the device's tessellation, a domain stage and either a control stage or both level records, a recorded
// control-point count the device takes and, for indexed restart, primitiveTopologyPatchListRestart. A Switch 1 domain shader
// from an older shader library (taken by its ABI while its update runs, or one made before the header's ABI field) may still carry the translator's default triangle domain
// instead of the game's (set_domain_modes)
static int patch_draw_ok(const vka_dstate *d, vka_shader *const sh[], int indexed) {
    if (!VKA_ENV("DM_VK_TESS", 1)) { VRED_ONCE("patch draws skipped (DM_VK_TESS=0)"); return 0; }
    if (!V.tess) { VRED_ONCE("patch draws skipped: the device has no tessellationShader"); return 0; }
    // A failed translation was rejected by resolve. Never invent initial factors.
    if (!sh[4] || !sh[4]->lib || !sh[4]->lib->h || (!sh[3] && d->patch_set != 3)) {
        VRED_ONCE("patch draw skipped: missing evaluation shader or incomplete default levels"); return 0;
    }
    if (d->patch_size < 1 || d->patch_size > VKA_MAX_PATCH_SIZE || (uint32_t)d->patch_size > V.props.limits.maxTessellationPatchSize) {
        VRED_ONCE("patch draw skipped: no supported patch size recorded (got %d)", d->patch_size); return 0;
    }
    if (indexed && d->restart.on && !V.patch_restart) { VRED_ONCE("indexed patch draw skipped: primitive restart with patch lists is not enabled on the device"); return 0; }
    if ((sh[4]->lib->by_abi || !sh[4]->lib->h->abi[0]) && !vka_nvn2()) { VRED_ONCE("patch draw skipped until the domain shader is built for the current shader library"); return 0; }
    return 1;
}
static void patch_push(const vka_dstate *d, vka_shader *const sh[], VkPrimitiveTopology topo, VkPipelineLayout layout) {
    if (topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST && !sh[3] && sh[4])
        vk.vkCmdPushConstants(g_draw_cb, layout, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, sizeof d->patch_levels, d->patch_levels);
}
// The first draw of each sample count and outcome that has sample positions of its own: which pass it is and whether the driver takes them
static void own_pos_note(const uint8_t *pos, const char *what, int outcome) {
    static _Atomic uint32_t seen; uint32_t bit = (R.samples & 15) << (8 * outcome);   // (1, 2, 4 or 8 samples: four bits an outcome)
    if ((atomic_load_explicit(&seen, memory_order_relaxed) & bit) || (atomic_fetch_or(&seen, bit) & bit)) return;
    char t[NVN_SAMPLE_POS * 8 + 1] = ""; size_t n = 0;
    for (uint32_t i = 0; i < R.samples && i < NVN_SAMPLE_POS; i++) n += snprintf(t + n, sizeof t - n, " %d,%d", pos[i] & 15, pos[i] >> 4);
    VLOG("a draw's own sample positions, %u samples, target %ux%u%s, positions in 16ths of a pixel%s: %s", (unsigned)R.samples, R.full_w, R.full_h, R.df || R.sf ? " with a depth buffer" : "", t, what);
}
// Hook only counted returns from draw_body. Dispatches retain their counters alone.
#define COUNT_SKIP_DRAW(why, c, stages) do { unsigned why_ = (why); COUNT_SKIP_BASE(why_); \
    rtl_update(); if (g_rtl_skips) rtl_counted_skip(why_, c, __LINE__, stages, rt, has_rt, sc, has_sc, dw, di); } while (0)
#define COUNT_SKIP_AS(why, c) COUNT_SKIP_DRAW(why, c, sh)
void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    enum { skip_dispatch = 0 };
    const p_draw *dw0 = dw; const p_draw_idx *di0 = di;   // the game's own, for vka_later.c
    if (!g_draw_cb || vka_hung() || !draws_on() || !statics()) { COUNT_SKIP_DRAW(VKS_STATE, VKS_N, NULL); return; }
    if (RUN.open && RUN.fast && di && !dw && g_inst_on && inst_fast(d, rt, has_rt, sc, has_sc, di)) {   // DM_VK_INSTANCE: the run's next object, no walk
        if (VKA_ENV("DM_VK_SHADER_STATS", 0) && g_ss_last >= 0) { ss_ent *e = &g_ss[g_ss_last]; e->draws++; e->joined++; e->inst++; e->verts += di->count > 0 ? di->count : 0; ss_tick(); }
        return;
    }
    if (!d->inited) vka_dstate_reset(d);
    if (vka_later_n && has_rt && !g_lt_run) {
        if (later_can(d, has_rt, dw, di) && later_depth_ok(d, rt) && later_due(d, rt, dw, di) && later_take(d, rt, sc, has_sc, dw, di)) { COUNT_SKIP_DRAW(VKS_COMPILING, VKS_N, NULL); return; }
        later_settle_rt(rt); if (vka_later_n && later_kept(rt)) later_settle_reads(d, 1);   // drawn now
    }
    uint64_t mdi = dw ? dw->mdi_cnt : di->mdi_cnt; int mdi_i = dw ? dw->mdi_i : di->mdi_i; uint32_t mdi_n = 0, mdi_st = 0;
    int mesh_multi = dw && dw->prim == NVN_PRIM_MESH;
    if (mdi && mesh_multi && V.memu) mdi = 0;   // each record is a draw of its own; the mesh emulation's setup pass empties those past the count
    else if (mdi && !mesh_multi && vka_mdi_gpu(di != NULL, dw ? dw->mdi_n : di->mdi_n, dw ? dw->mdi_stride : di->mdi_stride)) {   // made whole at its first record, the count read by the GPU
        if (mdi_i) return;   // (vka_exec.c passes the later records over)
        mdi_n = dw ? dw->mdi_n : di->mdi_n; mdi_st = dw ? dw->mdi_stride : di->mdi_stride;
        static _Atomic int logged; if (!atomic_exchange(&logged, 1)) VLOGQ(draw, "indirect-count multi-draws: each made whole at its first record, its count read by the GPU (vkCmdDraw*IndirectCount; DM_VK_MDI_GPU=0: read on the CPU at replay)");
    } else if (mdi) { uint32_t cnt = 0; if (!indirect_count(mdi, &cnt) || (uint32_t)mdi_i >= cnt) { vka_rtlog_skip(rt, has_rt, d, "not drawn: past its multi-draw's count as the CPU reads it"); return; }   // past the multi-draw's count (read now: a count the GPU writes in this submission is not seen)
               VRED_ONCE("indirect-count multi-draws read their count on the CPU at replay (no drawIndirectCount, a stride it does not take, or DM_VK_MDI_GPU=0)"); }
    vka_draw_words(&d->b, dw, di);
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
    PT(0);
    // An NVN2 mesh draw (nvnCommandBufferDrawMeshTasks, hle_nvn.c): the task (optional) and mesh shaders of one program, the fragment stage's shader, in a mesh pipeline
    // (vka_pso.c pstate_fill) drawn with vkCmdDrawMeshTasksEXT: no vertex input, primitive type or index buffer
    int capture __attribute__((cleanup(tf_close))) = 0;  // number of capture descriptors at the start of g_w
    static vka_tf_indices tf_indices;   // prepared and bound on the replay thread
    int mesh = dw && dw->prim == NVN_PRIM_MESH;
    memu_ent *memu_e = NULL;   // a mesh draw through compute (vka_drawmesh.c): drawn as a vertex draw of the arena
    int eq_relax = 0;   // mesh_cut: EQUAL drawn as LEQUAL
    if (mesh) {
        if (!V.mesh && !V.memu) SKIPD(VKS_MESH, "mesh draw (nvnCommandBufferDrawMeshTasks) on a device without VK_EXT_mesh_shader (or DM_VK_MESH=0): skipped");
        // The program whose task and mesh shaders run: the fragment stage's when it has a mesh shader (a program's stages are bound together), else the one bound at the
        // mesh stage bit. Task and mesh come from the same program (a program's task shader feeds its own mesh shader)
        const prog_t *mp = d->bst[7];
        { vka_shader *m = NULL; unsigned b2 = 0; if (d->bst[1] && d->bst[1] != mp && resolve(d->bst[1], 7, &m, &b2) && (m || (b2 & 1u << 7))) mp = d->bst[1]; }
        if (!resolve(mp, 6, &sh[6], &bad) || !resolve(mp, 7, &sh[7], &bad) || !resolve(d->bst[1], 1, &sh[1], &bad)) SKIP("mesh draw skipped: no shader library");
        if (bad) { COUNT_SKIP((bad & VKA_BAD_MISSING) ? VKS_ABSENT : VKS_REFUSED); SKIP_COUNT(bad); return; }   // a refused or missing shader (logged when it was made; a missing one is not the device's: vka_skipwarn.h)
        if (!sh[7]) SKIP_WHY(VKS_UNBOUND, "mesh draw with no mesh shader bound: skipped");
        if (vegetation_cut(d, sh)) return;
        // Diagnostics: DM_VK_MESH_LOG=1 logs each (task, mesh, pixel) shader triple once with its first draw's workgroups; DM_VK_MESH_SKIP=<mesh key>,... skips the mesh
        // draws of those mesh shaders (a wrong mesh draw found by taking draws away in a replay)
        if (VKA_ENV("DM_VK_MESH_LOG", 0)) { static uint64_t seen[256][2]; static int ns; uint64_t a = sh[7]->key, b = sh[1] ? sh[1]->key : 0; int k = 0;
            while (k < ns && !(seen[k][0] == a && seen[k][1] == b)) k++;
            if (k == ns && ns < 256) { seen[ns][0] = a; seen[ns++][1] = b;
                VLOG("mesh draw: task %016llx mesh %016llx pixel %016llx, %s %d workgroups%s", sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)a, (unsigned long long)b,
                     dw->ind ? "indirect" : "direct", dw->count, (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM) ? ", per-primitive outputs" : ""); } }
        if (mesh_skip(sh[7]->key)) { COUNT_SKIP(VKS_OTHER); return; }
        { int c = mesh_cut(d, rt, has_rt, sh[7]->key, dw->ind, sh[1]);   // profile mesh_prepass_cut (a workaround)
          if (c < 0) { prepass_side(d, rt, has_rt, sc, has_sc, dw, sh); COUNT_SKIP(VKS_OTHER); return; }
          eq_relax = c == 1 || (c >= 2 && !prepass_draw(d, rt, has_rt, sc, has_sc, dw, c - 2)); }
        if (g_fs_sub) sh[1] = g_fs_sub;   // prepass_draw's depth: the prepass's pixel shader, its inputs moved for this mesh module
        if (d->bst[6] && d->bst[6] != mp) VRED_ONCE("mesh draw: a program bound at the task stage bit apart from the mesh program; drawn with the mesh program's own task shader, if any");
        // A shared pixel shader has a separate native mesh module. For older libraries without a copy the flags alone cannot tell
        // whether the pixel shader reads the mesh shader's per-primitive outputs.
        if (sh[1] && (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) && !(sh[7]->e->flags & DMSH_VK_F_MESH_PRIM))
            SKIP("mesh draw: pixel shader %016llx reads per-primitive inputs that mesh shader %016llx does not write: skipped", (unsigned long long)sh[1]->key, (unsigned long long)sh[7]->key);
        if (sh[1] && !(sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) && (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM) &&
            (sh[1]->own_mod || !(sh[1]->e->flags & DMSH_VK_F_MESH_SHARED)))
            VRED_ONCE("mesh draw: mesh shader %016llx writes per-primitive outputs and pixel shader %016llx has no per-primitive inputs: any it reads there are undefined", (unsigned long long)sh[7]->key, (unsigned long long)sh[1]->key);
        if (dw->first && !V.memu) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("mesh draw with first workgroup %d (count %d): drawn from 0 (the translated task / mesh shaders read their workgroup index with no base; open)", dw->first, dw->count); }
        if (!dw->ind && dw->count <= 0) return;
        if (dw->instances == NVN_MESH_3D_IND && !V.memu) SKIPD(VKS_MESH, "indirect mesh draw in three dimensions on a device with VK_EXT_mesh_shader: skipped (its flat count is only made by the emulation's setup pass)");
        if (d->tf_on) VRED_ONCE("transform feedback with a mesh draw: drawn without capture");
        if (V.memu) {   // through compute: its mesh work was done before the pass opened; it draws the arena with the mesh shader's vertex shader
            memu_e = memu_find();
            if (!memu_e) { vka_memu_n_skip++; SKIP("mesh draw through compute that the look-ahead did not prepare: skipped"); }
            if (!memu_e->ok) { COUNT_SKIP(VKS_OTHER); g_skip_dev[VKS_SHADER]++; return; }   // (logged where its shaders were refused)
            if (MB.guard && !MB.hollow && !memu_draw_ready(MB.setup, memu_e->task, MB.dist, !!memu_e->ts, memu_e->mesh)) {
                VRED_ONCE("Skipped mesh draw with a missing dispatch (setup=%d task=%d dist=%d mesh=%d)", MB.setup, memu_e->task, MB.dist, memu_e->mesh);
                vka_memu_n_skip++; COUNT_SKIP(VKS_OTHER); return;
            }
            if (MB.hollow) { COUNT_SKIP(VKS_OTHER); return; }   // (diagnostic: no mesh dispatch wrote its geometry, vka_drawmesh.c)
            if (memu_e->ms != sh[7] || memu_e->ts != sh[6]) {   // the look-ahead's state at this draw was not the replay's: its compute work and vertex shader are another program's
                vka_memu_n_skip++;
                SKIP("mesh draw through compute prepared for mesh %016llx, drawn with mesh %016llx (the look-ahead's state differed): skipped", memu_e->ms ? (unsigned long long)memu_e->ms->key : 0ull, (unsigned long long)sh[7]->key);
            }
            sh[0] = vka_memu_vs_for(memu_e->vs, sh[1]); if (!sh[0]) { COUNT_SKIP(VKS_OTHER); return; }   // (logged where it was made)
            sh[6] = sh[7] = NULL; mesh = 0;
        }
    } else {
        int want_tf = d->tf_on && d->rast_discard && vka_tf_enabled();
        for (int st = 0; st < 5; st++) if (!(want_tf && st == 1) && !resolve(d->bst[st], st, &sh[st], &bad)) SKIP("draw skipped: no shader library");
        if ((bad & VKA_BAD_MISSING) && vka_layer_on() && later_can(d, has_rt, dw, di) && later_kept(rt) && later_depth_ok(d, rt) && later_take(d, rt, sc, has_sc, dw, di)) { COUNT_SKIP(VKS_COMPILING); return; }
        if (bad) { COUNT_SKIP((bad & VKA_BAD_MISSING) ? VKS_ABSENT : VKS_REFUSED); SKIP_COUNT(bad); return; }   // a refused or missing shader (logged when it was made; a missing one is not the device's: vka_skipwarn.h)
        if (!sh[0]) SKIP_WHY(VKS_UNBOUND, "draw with no vertex shader bound: skipped");
        if (sh[1] && (d->bst[0] != d->bst[1] || (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) ||
                      (!sh[2] && !sh[4] && (sh[1]->varyings & ~sh[0]->varyings))))
            vka_layer_pair(d->bst[0], d->bst[1], sh);
        if (sh[1] && (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM)) SKIP("pixel shader %016llx reads per-primitive mesh outputs and is drawn with a vertex shader: skipped", (unsigned long long)sh[1]->key);
        if (want_tf) {
            unsigned over_limit;
            vka_shader *producer = vka_tf_prepare(d, sh, dw, di, &tf_indices, &over_limit);
            if (!producer) {
                if (over_limit) {
                    VRED_ONCE("transform feedback: VS %016llx needs %u vertex resources, maxPerStageResources is %u: skipped",
                              (unsigned long long)sh[0]->key, over_limit, V.props.limits.maxPerStageResources);
                    COUNT_SKIP(VKS_OTHER); return;
                }
                {   // 16 lines rather than SKIP's 4, so a second reason shows
                    COUNT_SKIP(VKS_OTHER); static _Atomic int n_;
                    if (atomic_fetch_add(&n_, 1) < 16) VRED("transform feedback capture unavailable for vertex shader %016llx (%s): the draw is skipped", (unsigned long long)sh[0]->key, vka_tf_why());
                    return;
                }
            }
            sh[vka_nvn_stage(producer->e->stage)] = producer;
            capture = vka_tf_descriptors(g_w.w, g_w.bi);
            memset(g_w.ad, 0, capture * sizeof *g_w.ad);
        } else {
            if (d->rast_discard && d->tf_on) SKIP("transform feedback is off or not on this device: the draw is skipped");
            if (d->tf_on) VRED_ONCE("transform feedback is off or not on this device: the draw is drawn without capture");
        }
    }
    // DM_VK_DRAW_SKIP_KEY=<pixel shader key>,... (diagnostic): the draws of those pixel shaders are not drawn (their pass still opens and clears), to see a pass's share of the picture
    { static char sk[1024]; static int got; if (!got) { const char *e = getenv("DM_VK_DRAW_SKIP_KEY"); snprintf(sk, sizeof sk, "%s", e ? e : ""); got = 1; }
      if (sk[0] && sh[1]) { char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)sh[1]->key); if (strstr(sk, hex)) { COUNT_SKIP(VKS_OTHER); return; } } }
    if (!mesh && !memu_e && dead_draw(d, sh, rt, has_rt)) { g_dead_draws++; vka_rtlog_skip(rt, has_rt, d, "not drawn: it changes nothing"); return; }
    if (!g_pp_side && !g_lt_run) rd_run(d);   // rasterizer-discard runs (above draw_body)
    uint32_t compact_list = 0; int recut = 0;
    const int cuts = di && d->restart.on && d->restart.index <= index_max(di->itype);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    p_draw even_dw; p_draw_idx even_di;
#endif
    int prim = dw ? dw->prim : di->prim, expand = 0;
    // SetPointSize. The drivers take a missing size as 1, but some keep the size drawn before: 1 is written too once another was asked for
    static int sized; sized |= d->point_size != 1.0f;
    if (sized && prim == NVN_DRAW_PRIMITIVE_POINTS && sh[0] && !sh[2] && !sh[4] && !capture) sh[0] = vka_shader_point_size(sh[0], d->point_size);
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;   // (a mesh pipeline's: every translated mesh shader outputs triangles)
    if (memu_e) topo = memu_e->points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    else if (!mesh) {
        topo = topology(prim, &expand);
        // Restarted loops become independent edges. No reserved index, even for a custom cut with 0xffffffff as a vertex.
        if (expand == 2 && !capture && cuts) topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        if (expand < 0) SKIP("primitive type %d not on Vulkan: the draw is skipped", prim);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (prim == NVN_DRAW_PRIMITIVE_QUAD_STRIP && !capture && !(dw ? dw->ind : di->ind)) {   // (an indirect draw's count is the GPU's: still the plain strip)
            if (dw) { even_dw = *dw; even_dw.count = quad_strip_count(dw->count); dw = &even_dw; }
            else if (!cuts) { even_di = *di; even_di.count = quad_strip_count(di->count); di = &even_di; }
            else if (quad_strip_unpaired(di, d->restart.index)) { expand = 3; topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; }
        }
        if (!capture && !expand && cuts && !index_restart_ok(topo, di->itype, d->restart.index, !!di->ind, &compact_list, &recut))
            SKIPD(VKS_FEATURE, "indexed draw needs unavailable restart support (topology %d, type %d, index %#x)", topo, di->itype, d->restart.index);
#endif
        if (topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST && !patch_draw_ok(d, sh, di != NULL)) { COUNT_SKIP(VKS_OTHER); return; }
        if (sh[2] && !sh[4] && !capture) {   // the library's geometry modules take triangles: the draw's primitive decides
            static const uint8_t nv[] = {1, 2, 2, 3, 3, 3, 4, 4, 6, 6};   // (by VkPrimitiveTopology)
            vka_shader *g = topo < sizeof nv ? vka_shader_gs_input(sh[2], nv[topo]) : sh[2];
            if (g) sh[2] = g;   // (refused, logged there: drawn as before)
        }
    }
    if (sh[1] && sh[1]->e->stage == DMSH_VK_STAGE_FS && topo >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && topo <= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) {   // a pixel shader that reads its triangle's corners
        vka_shader *g = VKA_ENV("DM_VK_CORNERS", 1) ? vka_shader_corner_gs(sh[1]) : NULL;
        if (g && !sh[2] && !sh[4] && !capture && !mesh) sh[2] = g; else if (g) VRED_ONCE("pixel shader %016llx reads its triangle's corners behind a geometry, tessellation or mesh shader of the device: it reads undefined values", (unsigned long long)sh[1]->key);
    }
    // Face culling only removes triangles. Geometry, tessellation and mesh stages can change the primitive class.
    int culled = d->poly.cull == NVN_FACE_FRONT_AND_BACK && !d->rast_discard && !mesh && !memu_e &&
                 !sh[2] && !sh[3] && !sh[4] && topo_class(topo) == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (culled && !d->tf_on && !capture && exclusive_read_only(sh[0])) {
        vka_rtlog_skip(rt, has_rt, d, "not drawn: both faces culled");
        return;
    }
    uint64_t ind = memu_e ? 0 : dw ? dw->ind : di->ind;
    // A geometry shader that writes memory makes those writes in the run that claims its primitive (vka_spv_gs_claim): a zeroed word per primitive at VKA_GS_CLAIM_BINDING.
    // Primitive IDs restart with each instance and an indirect draw's count is the GPU's, so those draws take the shader as it is (each run writing)
    g_claim_words = 0;
    if (sh[2] && sh[2]->gs_fx > 0) {
        int inst_n = dw ? dw->instances : di->instances;
        if (!ind && inst_n <= 1) { int32_t c = dw ? dw->count : di->count; g_claim_words = c > 0 ? (uint32_t)c : 1; }
        else VRED_ONCE("geometry shader %016llx writes memory in an %s draw: drawn without the claim, its writes repeated by the device's runs of each primitive", (unsigned long long)sh[2]->key, ind ? "indirect" : "instanced");
    }
    if (expand && ind && !(expand == 1 && dw && !dw->mdi_cnt && vka_qdx_args(ind, NULL, NULL)))
        SKIP("an indirect draw of %s is not on Vulkan yet: skipped", expand == 1 ? (di ? "indexed quads" : dw->mdi_cnt ? "multi-draw quads" : "quads (conversion unavailable)") : "a line loop");
    if (!mesh && sh[1] && skip_fs(sh[1]->key)) { COUNT_SKIP(VKS_OTHER); return; }
    tint_save tint __attribute__((cleanup(tint_restore))) = {0};
    if (sh[1] && tint_fs(sh[1]->key)) tint_apply(&tint, d);
    if (bisect_drop(sh) || vka_cap_dry()) { COUNT_SKIP(VKS_OTHER); return; }   // (a dry capture: nothing more goes to the GPU, vka_capture.c)
    mdi_source src;
    uint32_t mdi_step = mdi_n && ind && !mesh ? mdi_prepare(ind, mdi, mdi_n, mdi_st, di ? 20 : 16, &src) : 0;
    if (ind && !mdi_n && !mesh && !expand) {
        uint32_t bytes = di ? 20 : 16;
        // Preserve the old per-record CPU count fallback. Only single draws gather.
        int ok = mdi ? vka_indirect_range(ind, bytes, &src.args, &src.off) && !(src.off & 3)
                     : single_indirect(ind, bytes, &src.args, &src.off);
        if (!ok) src.args = VK_NULL_HANDLE;
    }
    if (!mesh && VKA_ENV("DM_VK_SHADER_STATS", 0)) {
        int slot = ss_slot(sh[0]->key, sh[1] ? sh[1]->key : 1, sh[2] ? sh[2]->key : 0); g_ss_last = slot;
        if (slot >= 0) { ss_ent *e = &g_ss[slot]; int32_t c = dw ? dw->count : di->count; int inst = dw ? dw->instances : di->instances; if (inst < 1) inst = 1;
                         e->draws++; e->inst += inst; if (ind) e->ind++; else e->verts += (double)(c > 0 ? c : 0) * inst; }
        ss_tick();
    }

    PT(1);
    // The last draw's shaders' layout (layouts live as long as the device): the layout table's lock and hash a draw
    static vka_shader *lsh[VKA_NSTAGE]; static vka_layout llay; static int lok;
    vka_layout lay;
    if (lok && !memcmp(lsh, sh, sizeof lsh)) lay = llay;
    else { lok = 0; if (!vka_layout_of(sh, 0, &lay)) SKIP("draw skipped: no pipeline layout"); memcpy(lsh, sh, sizeof lsh); llay = lay; lok = 1; }
    // Images first used by this draw are made (cleared or uploaded) outside the render pass, then the pass opens over the bound targets
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    vka_span gathered_index = {0};
    geometry_epoch index_epoch;
    if (di && !capture && !expand && (di->itype != 0 || V.idx8) &&
        (!ind || (mdi_n ? mdi_step != 0 : !!src.args)))
        index_gather(di, !!ind, &index_epoch, &gathered_index);
#endif
    uint32_t *prepared_indices __attribute__((cleanup(index_release))) = NULL;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // Read before descriptors register this draw's own possible storage writes.
    // Passes that already ended may have recorded transfers still pending on the GPU.
    // The copy stays right when a pool is mapped or freed before the draw is recorded: a game
    // leaves the indices of a queued draw alone. Its loading threads map pools all the time, and
    // a draw left out for that is lost for good in a picture made once (t_vk_nvn loadprims).
    if (di && !ind && !capture && !mesh && di->count > 0 &&
        (expand || (di->itype == 0 && !V.idx8))) {
        prepared_indices = read_indices(di->ibuf, di->itype, (uint32_t)di->count);
        if (!prepared_indices) SKIP("indices at %#llx are unreadable or have an unresolved write", (unsigned long long)di->ibuf);
    }
#endif
    PT(2);
    walk_all(d, sh);
    {   // DM_VK_BIND_LOG: a draw whose vertex or pixel shader is one of those keys logs its stages' bindings too, as a dispatch does (the first 12 draws in all)
        static _Atomic int nb; int hit = bind_log_hit(sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0);
        if (hit && atomic_fetch_add(&nb, 1) < 12)
            for (int st = 0; st < VKA_NSTAGE; st++) if (sh[st]) for (int i = 0; i < g_wk.n[st]; i++) { const vka_res *x = &g_wk.r[st][i]; char why[320] = "";
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) vka_tex_id_desc(x->tid, why, sizeof why);
                VLOG("bindings of draw %016llx stage %d: binding %u elem %u what %u desc %u dim %#x flags %#x tid %d sid %d addr %#llx size %#llx %s", (unsigned long long)sh[st]->key, st,
                     x->binding, x->elem, x->what, x->desc, x->dim, x->flags, x->tid, x->sid, (unsigned long long)x->addr, (unsigned long long)x->size, why); }
    }
    if (make_images(d, sh, 1)) {
        int group = VKA_ENV("DM_VK_AHEAD_GROUP", 1) && ahead_images(sh);
        vka_rp_end(); make_images(d, sh, 0);
        if (group) vka_tex_ahead_end();
    }
    if (R.on && R.bar_pending && bar_hazard(sh, d)) { g_bar_late++; vka_rp_end(); }   // the game barrier taken inside the pass is needed here: the pass ends (its full barrier) first
    if (R.on && UB.n && ub_hazard(d, sh, mesh, dw, di)) vka_rp_end();
    if (R.on && (R.df || R.sf) && rt_same(rt, has_rt, &R.rt, R.has_rt)) {   // SetRenderTargets of the same targets between a depth write and sampling depth (or sampling depth then writing it)
        int ds = (R.rt_cont || !R.dread) ? depth_sampled(sh, d) : 0;
        int hd_ = R.df != VK_FORMAT_UNDEFINED, hs_ = R.sf != VK_FORMAT_UNDEFINED;
        int dw_ = !d->rast_discard && ((hd_ && d->ds.dt && d->ds.dw) || (hs_ && d->ds.st && (d->st_wmask[0] || d->st_wmask[1])));
        // A depth write after a draw that sampled the depth: the game orders the two with a barrier or not at all, so without one the pass can go on. DM_VK_DREAD_KEEP=1: unless
        // the same targets were set again, 2: then too. A pass a draw saves a store, a load and a wait for idle each; the later draws sample the depth of the pass's begin
        int dk_ = VKA_ENV("DM_VK_DREAD_KEEP", 1), keep_ = dk_ && !R.bar_pending && (!R.rt_cont || dk_ > 1);
        if (ds && R.rt_cont && !(keep_ && R.dread)) { g_pw[PW_DSAMPLE]++; vka_rp_end(); }
        else if (dw_ && R.dread && !keep_) { g_pw[PW_DWRITE]++; vka_rp_end(); }
        else { if (dw_ && R.dread) g_pw[PW_DKEPT]++; if (ds) R.dread = 1; }
    }
    uint64_t tstats = 0;   // DM_VK_TEX_STATS: this draw's fragment shader, its inputs' level 0 scanned and logged
    if (sh[1] && !d->rast_discard && ((vka_nan_on() >= 2 && vka_nan_probe(sh[1]->key)) || (vka_texstats_probe(sh[1]->key) && (tstats = sh[1]->key)))) {   // DM_VK_NANSCAN_FS: this draw's sampled textures, scanned before it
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
    lighting_snapshot lighting = {0};
    if (sh[1] && !d->rast_discard && !facility_lighting_snapshot(sh[1], &lighting)) { COUNT_SKIP(VKS_OTHER); return; }
    vka_gkey k; memset(&k, 0, V.vin_dyn ? offsetof(vka_gkey, va) : sizeof k);   // (va, vb: only without vertex input dynamic state, vin_build; the pipeline lookup reads no further then)
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // Resolve only streams used by the shader, before opening the pass.
    if (!mesh) {
        vin_build_kept(d, sh[0], &k);
        if (VI.nb > V.max_vin_bindings) {
            VRED_ONCE("vertex inputs require %u bindings, device allows %u", VI.nb, V.max_vin_bindings);
            COUNT_SKIP(VKS_OTHER); return;
        }
        vertex_gather(d);
    }
    if (gathered_index.buf && !geometry_current(&index_epoch)) {
        // Images and vertex inputs were prepared after the index copy. A changed
        // mapping can now be contiguous, split differently or no longer backed.
        for (int retry = 0; ; ++retry) {
            gathered_index.buf = VK_NULL_HANDLE;
            index_gather(di, !!ind, &index_epoch, &gathered_index);
            if (mesh || !VG.mask || geometry_current(&VG.epoch)) break;
            // A second change invalidated the vertex copies during the refresh.
            // Resolve both inputs again, and decline a draw that still changes after
            // GATHER_TRIES: a game's loading threads change a mapping twice in a row.
            enum { GATHER_TRIES = 8 };
            if (retry == GATHER_TRIES) { COUNT_SKIP(VKS_OTHER); return; }
            vertex_gather(d);
        }
    }
#endif
    // The last stage before the rasterizer. When it picks a viewport the pass covers every scissor, not only the first (its module is read at its first pipeline, or here
    // for a game that sets more than one)
    const vka_shader *last_vp = mesh ? sh[7] : sh[2] ? sh[2] : sh[4] ? sh[4] : sh[0];
    d->vp_many = last_vp->multi_vp == 1 || ((d->scx_mask | (d->vp_mask & ~1u)) && vka_shader_multi_vp((vka_shader *)last_vp));
    int pass = rp_begin(rt, has_rt && !capture, sc, has_sc, d, capture, sh);
    if (!pass) { COUNT_SKIP(VKS_PASS); return; }
    if (pass < 0) return;
    if (mdi_step && src.ind) R.mdi = src;
    if ((R.df || R.sf) && !R.dread && depth_sampled(sh, d)) R.dread = 1;
    if (vka_later_n && !g_lt_run && draw_writes(sh, d)) vka_later_gen++;
    if (!R.swrite && draw_writes(sh, d)) {
        R.swrite = 1;
        vka_ind_writer();
        // A texture upload can reopen the pass without this writer before the next game barrier.
        if (V.memu) memu_drop_after_barrier();
    }
    d->b.samples = R.samples; d->b.own_pos = 0;
    if (d->ms.sl_en && !d->ms.sl_grid) {
        int off = !d->ms.enable, ok = !off && (R.df || R.sf ? V.sample_pos_depth : V.sample_pos) & R.samples;
        if (ok) { d->b.own_pos = 1; memcpy(d->b.sample_pos, d->ms_pos, sizeof d->ms_pos); }
        own_pos_note(d->ms_pos, ok ? "applied" : off ? "not applied, multisampling is off" : "not applied, the driver's standard positions are used", ok ? 0 : off ? 1 : 2);
    }
    k.ncolor = (uint8_t)R.ncolor; k.samples = (uint8_t)R.samples; k.dfmt = R.df; k.sfmt = R.sf;
    tex_masks(sh, k.tex_u, k.tex_s);
    if (g_fs_sub) { int rg = vka_shader_tex_range(g_fs_sub);   // a texture retype starts from the library's module, not the moved inputs: not drawn (the colour draw then tests LEQUAL)
                    if (rg >= 0 && rg < 5 && (k.tex_u[rg] | k.tex_s[rg])) { VRED_ONCE("mesh_prepass_cut: the prepass's pixel shader %016llx reads integer textures: its depth not drawn", (unsigned long long)g_fs_sub->key); return; } }
    if (!mesh) key_topology(&k, topo, d);   // (a mesh pipeline's topology stays 0)
    if (sh[2] && sh[2]->gs_in == 4) k.topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    if (sh[2] && sh[2]->gs_in == 6) k.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    k.poly_mode = (uint8_t)(d->poly.mode == NVN_POLYGON_MODE_LINE && V.fill_lines ? VK_POLYGON_MODE_LINE : d->poly.mode == NVN_POLYGON_MODE_POINT && V.fill_lines ? VK_POLYGON_MODE_POINT : VK_POLYGON_MODE_FILL);
    k.raster_flags = d->raster.flags |
        (d->exclusive_on && V.discard_rect && d->exclusive[0].x && d->exclusive[0].y ? 4 : 0) |
        (d->depth_clamp && V.depth_clamp ? 1 : 0) | (d->b.own_pos ? 8 : 0);
    k.a2c = (uint8_t)((d->ms.a2c != 0) | (k.samples > 1 && V.sample_shading && prog_per_sample(d->bst[1])) << 1);
    // Only ordinary MSAA. A later target may use more bits of the same queue mask.
    if (k.samples > 1 && k.samples <= 16 && d->ms.enable &&
        (!d->ms.raster_samples || d->ms.raster_samples == k.samples) &&
        (!d->ms.samples || d->ms.samples == k.samples))
        k.disabled_samples = (uint16_t)(~d->sample_mask & ((1u << k.samples) - 1));
    // The sample count distinguishes a full dynamic mask from a pipeline with static state.
    uint32_t mask_state = 0;
    if (V.sample_mask_dyn && k.samples > 1 && k.samples <= 16) {
        mask_state = (uint32_t)k.samples << 16 | k.disabled_samples;
        k.disabled_samples = 0;
    }
    if (d->color.logic_op != NVN_LOGIC_OP_COPY && V.logic_op) { k.logic_en = 1; k.logic_op = (uint8_t)d->color.logic_op; }
    k.gl_depth = !vka_depth_zero(); k.vp_swz = vp_swizzle(d);
    const vka_shader *fs = d->rast_discard ? NULL : sh[1];
    // The pixel shader's module (platform/android/SHADERS.md "Variants"): MOD_UINT when every target it writes is a UINT attachment, MOD_UINT_MIXED when the UINT ones are exactly its
    // uint_mask, MOD_DUAL when target 0 blends with a SRC1 factor; else the base. The alpha test is the base's specialization constant in every variant
    uint32_t umask = R.umask, amask = R.amask;
    int variant = DMSH_VK_MOD_BASE;
    if (fs && !g_fs_sub) {   // (prepass_draw's pixel shader has only its base module, moved inputs; it writes no colour)
        uint32_t fm = fs->e->fout_mask;
        if ((umask & fm) && (umask & fm) == (amask & fm) && vka_shlib_module(fs->lib, fs->e, DMSH_VK_MOD_UINT)) variant = DMSH_VK_MOD_UINT;
        else if ((umask & fm) && fs->e->uint_mask == (umask & fm) && vka_shlib_module(fs->lib, fs->e, DMSH_VK_MOD_UINT_MIXED)) variant = DMSH_VK_MOD_UINT_MIXED;
        else if ((d->color.blend_en & 1) && V.dual_src && vka_shader_dual(fs)) {
            blend_st b0 = adv_blend(d->blend[0]);
            if (uses_src1(&b0)) variant = DMSH_VK_MOD_DUAL;
        }
    }
    if (fs && (fs->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) k.alpha_func = (uint8_t)d->color.alpha_func;
    // No library variant for a float output into an integer attachment (the library has MOD_UINT only for outputs made of integer bits or constants): the base module
    // with those outputs retyped as the integer vectors of their bits (VKA_FS_RETYPE, vka_spv_fout_retype), which is what the hardware writes. DM_VK_FOUT_RETYPE=0: not written, as before
    // Only a module that was rewritten is used (one the rewrite refuses falls back to the base module, whose float outputs those targets then do not take: written = 0 below).
    // MOD_UINT_MIXED / MOD_DUAL pipelines keep their variant; a float output there into another integer target stays unwritten (open)
    if (fs && !g_fs_sub && variant == DMSH_VK_MOD_BASE && VKA_ENV("DM_VK_FOUT_RETYPE", 1)) {
        uint32_t fu = 0, fsm = 0;
        for (uint32_t i = 0; i < R.ncolor; i++) if (R.cf[i] && (R.ckind[i] == 1 || R.ckind[i] == 2) && (fs->e->fout_mask >> i & 1) && (fs->e->fout_types >> (2 * i) & 3) == DMSH_VK_TYPE_FLOAT) { if (R.ckind[i] == 1) fu |= 1u << i; else fsm |= 1u << i; }
        if ((fu | fsm) && vka_shader_fout_retyped((vka_shader *)fs, fu, fsm)) variant = VKA_FS_RETYPE;
    }
    k.fs_variant = (uint8_t)variant; k.gs_fx = g_claim_words != 0;
    int src1_used = 0;
    for (uint32_t i = 0; i < R.ncolor; i++) {
        k.cfmt[i] = R.cf[i];
        if (!R.cf[i]) continue;
        uint32_t m = d->chmask.mask >> (4 * i) & 0xf;
        int written = fs && (fs->e->fout_mask >> i & 1);
        int out_cls = !fs ? 0 : variant == DMSH_VK_MOD_UINT || (variant == DMSH_VK_MOD_UINT_MIXED && (fs->e->uint_mask >> i & 1)) ? DMSH_VK_TYPE_UINT : (int)(fs->e->fout_types >> (2 * i) & 3);
        int att_cls = R.ckind[i] == 1 ? DMSH_VK_TYPE_UINT : R.ckind[i] == 2 ? DMSH_VK_TYPE_SINT : DMSH_VK_TYPE_FLOAT;
        if (variant == VKA_FS_RETYPE && out_cls == DMSH_VK_TYPE_FLOAT && att_cls != DMSH_VK_TYPE_FLOAT) out_cls = att_cls;   // (retyped in the module: vka_pso.c fout_masks)
        if (written && out_cls != att_cls) {   // Vulkan leaves a class mismatch undefined: the target is not written (SINT attachments have no variant yet)
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("fragment shader %016llx writes a %s output to a %s target %u: that target is not written", (unsigned long long)fs->key,
                                                                       out_cls == 0 ? "float" : out_cls == 1 ? "sint" : "uint", att_cls == 0 ? "float" : att_cls == 1 ? "sint" : "uint", i);
            written = 0;
        }
        k.att[i].mask = written ? (uint8_t)(m & fs->fcomp[i]) : 0;   // outputs, and components of an output, the shader does not write leave the target as it was (Maxwell writes only the shader's outputs)
        if (written && (d->color.blend_en >> i & 1) && att_cls == DMSH_VK_TYPE_FLOAT) {
            blend_st b = adv_blend(d->blend[i]);
            if (variant != DMSH_VK_MOD_DUAL && uses_src1(&b)) {   // no second source: it reads as zero
                src1_used = 1; b.src_rgb = zero_src1(b.src_rgb); b.dst_rgb = zero_src1(b.dst_rgb); b.src_a = zero_src1(b.src_a); b.dst_a = zero_src1(b.dst_a); }
            k.att[i] = (typeof(k.att[i])){1, (uint8_t)bfac(b.src_rgb), (uint8_t)bfac(b.dst_rgb), (uint8_t)bop(b.eq_rgb), (uint8_t)bfac(b.src_a), (uint8_t)bfac(b.dst_a), (uint8_t)bop(b.eq_a), (uint8_t)(k.att[i].mask & adv_mask(&b))};
        }
    }
    if (src1_used) {
        VRED_ONCE("a SRC1 blend factor with a pixel shader that does not write exactly float colours 0 and 1, or no dualSrcBlend: the second source reads as zero (DM_NVN_DUAL_WANT=<file> lists every such shader)");
        dual_want_note(fs->key);
    }

    PT(3);
#if !defined(DM_VK_GEOM_TRIAL) || !DM_VK_GEOM_TRIAL
    if (!mesh) vin_build_kept(d, sh[0], &k);
#endif
    PT(4);
    if (vka_pso_late_on()) {   // DM_VK_PSO_ASYNC_BLEND: the draw's state the key does not hold, as set below (vka_lateblend.h); the key's blend is read on a miss (vka_pso.c late_draw)
        int ldw = R.df != VK_FORMAT_UNDEFINED && d->ds.dt && d->ds.dw;
        #define LSOP(x) (uint8_t)((x) >= 1 && (x) <= 8 ? (x) - 1 : 0)   // (as SOP below: VkStencilOp, KEEP = 0)
        const uint8_t lso[6] = {LSOP(d->ds.fail_f), LSOP(d->ds.zpass_f), LSOP(d->ds.zfail_f), LSOP(d->ds.fail_b), LSOP(d->ds.zpass_b), LSOP(d->ds.zfail_b)};
        #undef LSOP
        int lsw = vklb_stencil_writes(R.sf != VK_FORMAT_UNDEFINED && d->ds.st, d->st_wmask[0], d->st_wmask[1], lso);
        int lmw = !ldw && !lsw && R.swrite && draw_writes(sh, d);   // (R.swrite clear: this draw writes no memory, set above)
        vka_pso_late = (vklb_draw){(uint8_t)ldw, (uint8_t)lsw, (uint8_t)(d->rast_discard != 0), (uint8_t)lmw, (uint8_t)(mesh != 0)};
    }
    int later = VKA_ENV("DM_VK_DRAW_LATER", 1) >= 2 && !vka_pso_redrawn && !mesh && !g_lt_run && later_can(d, has_rt, dw0, di0) && later_kept_pass(rt) && later_depth_ok(d, rt) && !later_writes(sh) && !vka_oq_counting();   // a new pipeline for a picture the game keeps: the draw comes later, the game goes on (not where its samples are counted: the count is read once)
    if (later) vka_pso_defer = 1;
    VkPipeline p = vka_gfx_pipeline(sh, &lay, &k);
    if (later) {
        vka_pso_defer = 0;
        if (!p && vka_pso_wait) {
            if (later_take(d, rt, sc, has_sc, dw0, di0)) { COUNT_SKIP(VKS_COMPILING); return; }
            SKIP("a draw into a kept picture could not be made up later: left out");
        }
    }
    if (!p && vka_pso_wait && g_lt_run) { g_lt_wait = 1; return; }
    if (vka_hung()) return;   // another thread can report loss during a frame-path compile
    if (!p && R.grid_slots) grid_draw_note(d, sh, &k, dw, di, 0, vka_pso_wait ? "async_skip" : "pipeline_refused");
    if (!p) { COUNT_SKIP(vka_pso_wait ? VKS_COMPILING : VKS_NO_PIPELINE); if (vks_pipeline_counts(vka_pso_wait)) g_skip_dev[VKS_PIPELINE]++; return; }   // the driver refused it (logged when it was made); one still being made in the background is not the driver's (vka_skipwarn.h)
    // DM_VK_INSTANCE: a direct indexed draw of one instance with only vertex and pixel shaders, their base modules and no retyped inputs may join the open run (its
    // instanced pipeline stays bound) or start one (decided at the sets, below)
    VkBuffer i_ib = VK_NULL_HANDLE; VkDeviceSize i_io = 0; VkIndexType i_it = VK_INDEX_TYPE_UINT16;
    int icand = g_inst_on && last_vp->multi_vp != 1 && !compact_list && !recut && !d->exclusive_on && !lighting.info.buffer && !mesh && di && !di->ind && !expand && di->instances <= 1 && d->b.base_instance == 0 && sh[1] && !sh[2] && !sh[3] && !sh[4] && !d->rast_discard
                && !(k.vin_u | k.vin_s) && k.fs_variant == DMSH_VK_MOD_BASE && lay.push && vka_enc_on() && inst_ib(di, &i_ib, &i_io, &i_it);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (VG.mask) icand = 0;
#endif
    // Instance runs share one draw, including its sample mask.
    int same_mask = DY.mask_state == mask_state;
    int ijoin = icand && same_mask && RUN.open && p == RUN.base.p && DY.valid && DY.pipe == RUN.ipipe && vka_enc_total() == RUN.mark && inst_same_draw(&RUN.base, i_ib, i_io, i_it, di, d);
    if (!ijoin) {
        if (RUN.open) inst_close();
        if (!DY.valid || !g_dyn_filter || DY.pipe != p) { draw_bind_pipeline(p, d); VB.vin_stale = 1; }
        if (k.own_pos) {
            VkSampleLocationEXT at[NVN_SAMPLE_POS]; for (int i = 0; i < NVN_SAMPLE_POS; i++) at[i] = (VkSampleLocationEXT){(d->b.sample_pos[i] & 15) / 16.0f, (d->b.sample_pos[i] >> 4) / 16.0f};
            vk.vkCmdSetSampleLocationsEXT(g_draw_cb, &(VkSampleLocationsInfoEXT){VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT, .sampleLocationsPerPixel = (VkSampleCountFlagBits)k.samples, .sampleLocationGridSize = {1, 1}, .sampleLocationsCount = k.samples, .pSampleLocations = at});
        }
        if (mask_state && (!DY.valid || !g_dyn_filter || !same_mask)) {
            VkSampleMask mask = ~(VkSampleMask)(uint16_t)mask_state;
            vk.vkCmdSetSampleMaskEXT(g_draw_cb, (VkSampleCountFlagBits)k.samples, &mask);
        }
        DY.mask_state = mask_state;   // also forget the dynamic mask across a single-sample pipeline
    }
    if (vka_nan_on()) vka_nan_draw(mesh ? sh[7]->key : sh[0]->key, fs ? fs->key : 0);
    PT(5);
    int istart = 0; uint32_t i_wv = 0, i_wp = 0; int64_t i_d = 0; vka_span i_ta = {0}, i_aa = {0};
    if (ijoin || (icand && g_ia.valid)) {
        g_sets_dry = 1; int ok = bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, 0, NULL); g_sets_dry = 0;
        if (!ok) { if (ijoin) inst_close(); COUNT_SKIP(VKS_BIND); return; }
        if (ijoin) {
            i_wv = RUN.wv; i_wp = RUN.wp;
            ijoin = !g_dry_pool && inst_cmp(&RUN.base, &i_wv, &i_wp, &i_d, 1) == 2 && i_d >= 0 && !(i_d & 15) && RUN.n < INST_CAP
                    && (VkDeviceSize)i_d + g_w.bi[i_wv].range <= RUN.win_v && (VkDeviceSize)i_d + g_w.bi[i_wp].range <= RUN.win_p;
            if (!ijoin) {   // not the run's draw after all: drawn alone with its own pipeline
                inst_close(); g_inst_falls++;
                draw_bind_pipeline(p, d); VB.valid = 0; g_pd[0].n = 0;
                if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { COUNT_SKIP(VKS_BIND); return; }
            }
        } else {   // a run from the last draw drawn alone: the same draw with the object block moved
            istart = same_mask && !g_dry_pool && p == g_ia.p && DY.pipe == p && vka_enc_total() == g_ia.mark && inst_same_draw(&g_ia, i_ib, i_io, i_it, di, d)
                     && inst_cmp(&g_ia, &i_wv, &i_wp, &i_d, 0) == 2 && !(VI.zero && VI.zb == INST_BIND) && VI.nb < 33 && VI.na < 32;
            vka_shader *vv = istart ? inst_variant(sh[0], g_w.w[i_wv].dstBinding) : NULL, *vp = vv ? inst_variant(sh[1], g_w.w[i_wp].dstBinding) : NULL;
            VkPipeline ip = VK_NULL_HANDLE; VkDeviceSize wv = 0, wp = 0;
            if (vp) { vka_shader *ishv[VKA_NSTAGE]; memcpy(ishv, sh, sizeof ishv); ishv[0] = vv; ishv[1] = vp; ip = vka_gfx_pipeline(ishv, &lay, &k); }
            if (ip) {   // the windows: the block's buffer from the run's first offset, up to 64 KB (the translator's data[4096])
                VkBuffer b; VkDeviceSize o; uint64_t r;
                if (g_w.ad[i_wv] && (r = vka_addr_run(g_w.ad[i_wv], 65536, &b, &o)) && b == g_w.bi[i_wv].buffer && o == g_w.bi[i_wv].offset) wv = (r > 65536 ? 65536 : r) & ~(VkDeviceSize)15;
                if (g_w.ad[i_wp] && (r = vka_addr_run(g_w.ad[i_wp], 65536, &b, &o)) && b == g_w.bi[i_wp].buffer && o == g_w.bi[i_wp].offset) wp = (r > 65536 ? 65536 : r) & ~(VkDeviceSize)15;
                if (wv > V.ub_range) wv = V.ub_range & ~(VkDeviceSize)15; if (wp > V.ub_range) wp = V.ub_range & ~(VkDeviceSize)15;
            }
            istart = ip && wv >= g_w.bi[i_wv].range && wp >= g_w.bi[i_wp].range && inst_snap(&RUN.base, p, i_ib, i_io, i_it, di, d)
                     && vka_scratch(4 * INST_CAP, 16, &i_ta) && vka_scratch(20, 4, &i_aa);
            if (istart) {
                draw_bind_pipeline(ip, d); VB.valid = 0;
                g_w.bi[i_wv].range = wv; g_w.bi[i_wp].range = wp;
                vk.vkCmdPushDescriptorSetKHR(g_draw_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, lay.layout, 0, g_w.n, g_w.w); g_pd[0].n = 0;
                RUN.open = 1; RUN.ipipe = ip; RUN.wv = i_wv; RUN.wp = i_wp; RUN.win_v = wv; RUN.win_p = wp; RUN.n = 1;
                RUN.table = (uint32_t *)i_ta.ptr; RUN.args = (uint32_t *)i_aa.ptr; RUN.table[0] = 0;
            } else if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { COUNT_SKIP(VKS_BIND); return; }
        }
    } else if (!bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, capture, &lighting)) { COUNT_SKIP(VKS_BIND); return; }
    PT(6);
    if (!mesh && !ijoin) {
        if (istart) {   // the run's table as an instance-rate input at INST_LOC
            VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, INST_BIND, 4, VK_VERTEX_INPUT_RATE_INSTANCE, 1};
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, INST_LOC, INST_BIND, VK_FORMAT_R32_UINT, 0};
            vin_bind(d); VBC.valid = 0;
            VI.nb--; VI.na--;
            VkDeviceSize tsz = 4 * INST_CAP; vk.vkCmdBindVertexBuffers2(g_draw_cb, INST_BIND, 1, &i_ta.buf, &i_ta.off, &tsz, NULL);
        } else vin_bind_kept(d);
    }

    // Viewport and scissor (draw_viewport). A shader that picks one has the other fifteen set at each of its draws (ponytail: not filtered, few draws do)
    if (last_vp->multi_vp == 1) {
        VkViewport vx[15]; VkRect2D sx[15];
        for (int i = 1; i < 16; i++) {
            vx[i - 1] = draw_viewport_i(d, R.full_w << R.half, R.full_h << R.half, i);
            if (R.half) { VkViewport *q = &vx[i - 1]; q->x /= 2; q->y /= 2; q->width /= 2; q->height /= 2; }
            draw_scissor(d->scx_mask >> i & 1 && !d->rast_discard ? &d->scx[i] : NULL, R.area, R.half, &sx[i - 1]);
        }
        vk.vkCmdSetViewport(g_draw_cb, 1, 15, vx); vk.vkCmdSetScissor(g_draw_cb, 1, 15, sx);
    }
    VkViewport vp = draw_viewport(d, R.full_w << R.half, R.full_h << R.half);
    if (R.half) { vp.x /= 2; vp.y /= 2; vp.width /= 2; vp.height /= 2; }
    DY_SET(vp, vp, vk.vkCmdSetViewport(g_draw_cb, 0, 1, &vp));
    VkRect2D scr = R.area;
    if (has_sc && !d->rast_discard) {
        if (!draw_scissor(sc, R.area, R.half, &scr)) {
            // Clipping removes samples. Vertex writes and transform feedback must still run.
            if (!mesh && !memu_e && !capture && !d->tf_on && !sh[2] && !sh[3] && !sh[4] && last_vp->multi_vp != 1 && exclusive_read_only(sh[0])) {
                if (R.grid_slots) grid_draw_note(d, sh, &k, dw, di, 0, "empty_scissor");
                if (g_rtl_pass && rtl_room()) VLOG("rt log draw %u: fragment %016llx not drawn: empty scissor %d,%d %dx%d", g_rtl_d++, (unsigned long long)(sh[1] ? sh[1]->key : 0), sc->x, sc->y, sc->w, sc->h);
                return;
            }
        }
    }
    { int xs = VKA_ENV("DM_VK_XP_SCISSOR", 0);   // experiment (wrong picture): every draw's scissor cut to xs x xs pixels, to split a pass's GPU time into per-pixel and per-draw work
      if (xs > 0) { if (scr.extent.width > (uint32_t)xs) scr.extent.width = (uint32_t)xs; if (scr.extent.height > (uint32_t)xs) scr.extent.height = (uint32_t)xs; } }
    VkRect2D parts[4];
    unsigned part_count = 1;
    if (d->exclusive_on) {
        VkRect2D cut = exclusive_rect(d->exclusive, R.half);
        if (k.exclusive) vk.vkCmdSetDiscardRectangleEXT(g_draw_cb, 0, 1, &cut);
        else {
            part_count = exclusive_parts(scr, cut, parts);
            if (part_count == 1 || (!mesh && !memu_e && !capture && !d->tf_on && !expand && !d->rast_discard &&
                !sh[2] && !sh[3] && !sh[4] && !lighting.info.buffer && exclusive_read_only(sh[0]) && (!sh[1] || exclusive_read_only(sh[1]))))
                scr = parts[0];
            else {
                part_count = 1;
                VRED_ONCE("interior exclusive scissor with extra stages or possible side effects needs VK_EXT_discard_rectangles");
            }
        }
    }
    DY_SET(sc, scr, vk.vkCmdSetScissor(g_draw_cb, 0, 1, &scr));
    // Rasterizer and depth / stencil
    DY_SET1(cull, (uint32_t)(d->poly.cull == NVN_FACE_FRONT ? VK_CULL_MODE_FRONT_BIT : d->poly.cull == NVN_FACE_BACK ? VK_CULL_MODE_BACK_BIT : d->poly.cull == NVN_FACE_FRONT_AND_BACK ? VK_CULL_MODE_FRONT_AND_BACK : VK_CULL_MODE_NONE), vk.vkCmdSetCullMode(g_draw_cb, DY.cull));
    DY_SET1(ff, (uint32_t)((d->poly.front == NVN_FRONT_FACE_CCW) != vka_queue_origin_ll() ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE), vk.vkCmdSetFrontFace(g_draw_cb, DY.ff));
    // A mesh pipeline has no input assembly: the topology and primitive restart are not set for it, and set again at the next draw that has them (its pipeline bind may
    // have left them undefined)
    if (mesh) DY.topo = DY.pr = ~0u;
    else DY_SET1(topo, (uint32_t)(topo), vk.vkCmdSetPrimitiveTopology(g_draw_cb, DY.topo));
    int hd = R.df != VK_FORMAT_UNDEFINED, hs = R.sf != VK_FORMAT_UNDEFINED;
    DY_SET1(dt, (uint32_t)(hd && d->ds.dt), vk.vkCmdSetDepthTestEnable(g_draw_cb, DY.dt));
    DY_SET1(dw, (uint32_t)(hd && d->ds.dt && d->ds.dw), vk.vkCmdSetDepthWriteEnable(g_draw_cb, DY.dw));
    uint32_t dfv = eq_relax && d->ds.df == NVN_DEPTH_FUNC_EQUAL ? NVN_DEPTH_FUNC_LEQUAL : d->ds.df;   // mesh_cut
    DY_SET1(dc, (uint32_t)(dfv >= 1 && dfv <= 8 ? (VkCompareOp)(dfv - 1) : VK_COMPARE_OP_ALWAYS), vk.vkCmdSetDepthCompareOp(g_draw_cb, DY.dc));
    // The depth bounds test (SetDepthBounds): a fragment passes when the depth already stored at its sample lies in [lo, hi]. Bounds no stored depth can meet (min above max,
    // out of range, NaN) go to the GPU as (1, 0), which rejects every fragment as the Switch's GPU does, the pixel shader's side effects included; Vulkan takes bounds in
    // [0, 1] only (no VK_EXT_depth_range_unrestricted). Without a depth attachment there is no stored depth and no test. A device without depthBounds ignores the bounds, as before
    { float bb[2]; int kind = hd && V.depth_bounds ? dbnd_resolve(d->dbnd.on, d->dbnd.lo, d->dbnd.hi, bb) : DBND_OFF;
      if (kind == DBND_EMPTY) { bb[0] = 1; bb[1] = 0; }
      static _Atomic int told_;   // what the game asked for, once, when the device cannot test it
      if (hd && !V.depth_bounds && d->dbnd.on && dbnd_resolve(1, d->dbnd.lo, d->dbnd.hi, (float[2]){0}) != DBND_OFF && !atomic_exchange(&told_, 1))
          VLOGQ(dev, "depth bounds (%g, %g) asked for, but the device has no depthBounds feature: the bounds are ignored", d->dbnd.lo, d->dbnd.hi);
      DY_SET1(dbt, (uint32_t)(kind != DBND_OFF), vk.vkCmdSetDepthBoundsTestEnable(g_draw_cb, DY.dbt));
      if (kind != DBND_OFF) DY_SET(dbb, bb, vk.vkCmdSetDepthBounds(g_draw_cb, bb[0], bb[1])); }
    DY_SET1(stt, (uint32_t)(hs && d->ds.st), vk.vkCmdSetStencilTestEnable(g_draw_cb, DY.stt));
    #define SOP(x) ((x) >= 1 && (x) <= 8 ? (VkStencilOp)((x) - 1) : VK_STENCIL_OP_KEEP)
    #define SCMP(x) ((x) >= 1 && (x) <= 8 ? (VkCompareOp)((x) - 1) : VK_COMPARE_OP_ALWAYS)
    { uint32_t so[8] = {SOP(d->ds.fail_f), SOP(d->ds.zpass_f), SOP(d->ds.zfail_f), SCMP(d->ds.sf_f), SOP(d->ds.fail_b), SOP(d->ds.zpass_b), SOP(d->ds.zfail_b), SCMP(d->ds.sf_b)};
      DY_SET(sop, so, (vk.vkCmdSetStencilOp(g_draw_cb, VK_STENCIL_FACE_FRONT_BIT, so[0], so[1], so[2], so[3]), vk.vkCmdSetStencilOp(g_draw_cb, VK_STENCIL_FACE_BACK_BIT, so[4], so[5], so[6], so[7]))); }
    #undef SOP
    #undef SCMP
    { uint32_t sm[6] = {d->st_vmask[0], d->st_vmask[1], d->st_wmask[0], d->st_wmask[1], d->st_ref[0], d->st_ref[1]};
      DY_SET(smask, sm, (vk.vkCmdSetStencilCompareMask(g_draw_cb, VK_STENCIL_FACE_FRONT_BIT, sm[0]), vk.vkCmdSetStencilCompareMask(g_draw_cb, VK_STENCIL_FACE_BACK_BIT, sm[1]),
                         vk.vkCmdSetStencilWriteMask(g_draw_cb, VK_STENCIL_FACE_FRONT_BIT, sm[2]), vk.vkCmdSetStencilWriteMask(g_draw_cb, VK_STENCIL_FACE_BACK_BIT, sm[3]),
                         vk.vkCmdSetStencilReference(g_draw_cb, VK_STENCIL_FACE_FRONT_BIT, sm[4]), vk.vkCmdSetStencilReference(g_draw_cb, VK_STENCIL_FACE_BACK_BIT, sm[5]))); }
    int bias_bit = d->poly.mode == NVN_POLYGON_MODE_POINT ? NVN_POLYGON_OFFSET_ENABLE_POINT : d->poly.mode == NVN_POLYGON_MODE_LINE ? NVN_POLYGON_OFFSET_ENABLE_LINE : NVN_POLYGON_OFFSET_ENABLE_FILL;
    int bias = (d->poly.offset_en & bias_bit) != 0;
    DY_SET1(dbe, (uint32_t)(bias), vk.vkCmdSetDepthBiasEnable(g_draw_cb, DY.dbe));
    { float db[3] = {bias ? d->po.units : 0, bias && V.depth_bias_clamp ? d->po.clamp : 0, bias ? d->po.factor : 0}; DY_SET(db, db, vk.vkCmdSetDepthBias(g_draw_cb, db[0], db[1], db[2])); }
    // DM_VK_XP_DISCARD=k (live, 0 = off; an experiment with a wrong picture): rasterizer discard for the draws of one kind, to split the GPU time of a depth prepass
    // and of its colour pass into what stays (the vertex work up to the binning pass, a mesh draw's compute) and what goes (rasterization, the tile passes, the
    // pixel shaders). Bit 0: the colour draws (depth test EQUAL, no depth write); bit 1: the prepass draws (LESS or LEQUAL with depth write).
    // Bit 2: a draw whose vertex shader reads raw global memory (the pool table is among its bindings) is not drawn at all, so its vertex work goes too.
    // DM_VK_XP_DISCARD_W=w: only in passes whose target is w pixels wide (0: any)
    int xrd = 0, xd = VKA_ENV("DM_VK_XP_DISCARD", 0), xw = xd ? VKA_ENV("DM_VK_XP_DISCARD_W", 0) : 0;
    if (xd && (!xw || R.full_w == (uint32_t)xw)) {
        if (DY.dt) xrd = ((xd & 1) && !DY.dw && d->ds.df == NVN_DEPTH_FUNC_EQUAL) || ((xd & 2) && DY.dw && (DY.dc == VK_COMPARE_OP_LESS || DY.dc == VK_COMPARE_OP_LESS_OR_EQUAL));
        if ((xd & 4) && sh[0] && sh[0]->e) for (unsigned i = 0; i < sh[0]->e->bind_count; i++) if (sh[0]->b[i].kind == DMSH_VK_KIND_GMEM_MAP) return;
    }
    // Keep pre-rasterization writes without treating untouched attachments as drawn. (A shader that picks its viewport can still draw through the other scissors.)
    DY_SET1(rd, (uint32_t)(d->rast_discard != 0 || xrd || culled || (last_vp->multi_vp != 1 && (!scr.extent.width || !scr.extent.height))), vk.vkCmdSetRasterizerDiscardEnable(g_draw_cb, DY.rd));
    DY_SET(bc, d->blend_color, vk.vkCmdSetBlendConstants(g_draw_cb, d->blend_color));
    DY_SET(line_width, d->line_width, vk.vkCmdSetLineWidth(g_draw_cb, d->line_width));
    if (V.shading_rate || d->shading.pal.on) {
        unsigned c = d->vp_many || !V.shading_rate ? 0 : nvn_coarse_rate(&d->shading);   // (one rate for the whole draw, and each viewport has its own palette)
        if (!c && V.shading_rate) c = coarse_surface((vka_shader *)sh[1], d);
        if (d->shading.pal.on) coarse_told(&d->shading, c);
        if (V.shading_rate) DY_SET1(coarse, c, set_coarse(c));
    }
    int restart = cuts;
    int indexed_capture = capture && di;   // restart in a capture list was resolved during preparation
    if (indexed_capture || compact_list) restart = 0;
#if !defined(DM_VK_GEOM_TRIAL) || !DM_VK_GEOM_TRIAL
    if (restart && !expand && (di->itype != 0 || V.idx8 || ind)) { uint32_t all = di->itype == 0 ? 0xff : di->itype == 1 ? 0xffff : 0xffffffffu; if (d->restart.index != all) VRED_ONCE("primitive restart index %#x is not the all-ones index Vulkan restarts at", d->restart.index); }
#endif
    if (!mesh) DY_SET1(pr, (uint32_t)(restart && !expand), vk.vkCmdSetPrimitiveRestartEnable(g_draw_cb, DY.pr));
    DY.valid = 1;
    if (g_rtl_pass && rtl_room()) {   // DM_VK_RT_LOG: the draw's state
        char cm[200]; size_t cn = 0;
        for (uint32_t i = 0; i < R.ncolor && cn < sizeof cm; i++) if (R.cf[i]) cn += (size_t)snprintf(cm + cn, sizeof cm - cn, " c%u mask %x out %x blend %d(%d,%d,%d/%d,%d,%d)", i, k.att[i].mask,
                                                                                          fs ? fs->fcomp[i] : 0, k.att[i].en, k.att[i].src, k.att[i].dst, k.att[i].op, k.att[i].srca, k.att[i].dsta, k.att[i].opa);
        int32_t cnt = dw ? dw->count : di->count, ins = dw ? dw->instances : di->instances;
        VLOG("rt log draw %u: %s %016llx fragment %016llx prim %d count %d instances %d indirect %#llx; cull %u (NVN %d) front %u (NVN %d) depth test %u write %u op %u clamp %u stencil %u discard %u "
             "alpha func %u a2c %u samples %u; vp %g,%g %gx%g %g-%g sc %d,%d %ux%u;%s", g_rtl_d++, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
             (unsigned long long)(sh[1] ? sh[1]->key : 0), prim, cnt, ins, (unsigned long long)ind, DY.cull, d->poly.cull, DY.ff, d->poly.front, DY.dt, DY.dw, DY.dc, k.depth_clamp, DY.stt, DY.rd,
             k.alpha_func, (unsigned)k.a2c, (unsigned)k.samples, DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height, cm);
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
    if (hd) {   // DM_VK_PARTLOG / DM_VK_ZLOG: the draw's depth state (vka_rp_zstats)
        int zt = (int)DY.dt, zw = (int)DY.dw, op = (int)DY.dc & 7, dir = !zt ? 0 : op == VK_COMPARE_OP_LESS || op == VK_COMPARE_OP_LESS_OR_EQUAL ? 1 : op == VK_COMPARE_OP_GREATER || op == VK_COMPARE_OP_GREATER_OR_EQUAL ? 2 : 0;
        g_zs.nd++; g_zs.nt += zt; g_zs.nw += zw; if (zt) g_zs.op[op]++;
        int flip = dir && g_zdir && dir != g_zdir; if (flip) g_zs.flips++; if (dir) g_zdir = dir;
        if (zw && (op == VK_COMPARE_OP_ALWAYS || op == VK_COMPARE_OP_NOT_EQUAL)) g_zs.naw++;
        g_zs.ns += DY.stt != 0; g_zs.nb += DY.dbe != 0; g_zs.nrd += DY.rd != 0;
        if (g_zlog_pass && zlog_room())
            VLOG("zlog draw %u of the part in pass %llu: test %d write %d op %d%s stencil %u bias %u (%g %g %g) discard %u cull %u %s %016llx/%016llx vp %g,%g %gx%g %g-%g sc %d,%d %ux%u", g_zpart_d, (unsigned long long)vka_n_rp,
                 zt, zw, op, flip ? " FLIP" : "", DY.stt, DY.dbe, DY.db[0], DY.db[1], DY.db[2], DY.rd, DY.cull, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
                 (unsigned long long)(sh[1] ? sh[1]->key : 0), DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height);
    }
    g_zpart_d++;
    vka_oq_draw();   // counting samples passed: the pass's first draw (or the first after a report, a reset or a clear) begins an occlusion query
    vka_span rc_args = {0};
    int rc_direct = !mesh && !memu_e && !indexed_capture && !expand && !ind && !ijoin && !istart;
    vka_span rc = vka_rcg_draw(rc_direct || (memu_e && !indexed_capture), rc_direct ? &rc_args : NULL);

    PT(7);
    if (g_fs_sub) g_sub_drawn = 1;   // (prepass_draw: its depth reached the draw)
    patch_push(d, sh, topo, lay.layout);
    // The draw
    uint32_t emitted = 1;
    uint32_t inst = (uint32_t)((dw ? dw->instances : di->instances) > 0 ? (dw ? dw->instances : di->instances) : 1), binst = d->b.base_instance;
    if (vka_gp_active) vka_gp_note(mesh ? 'm' : 'v', mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, mesh ? (ind ? 0 : (uint64_t)dw->count) : (uint64_t)(dw ? dw->count : di->count) * inst);
    // Keep descriptors, queries and logical draw accounting outside the scissor loop.
    unsigned part = 0;
draw_part:
    if (indexed_capture) {
        ib_bind(tf_indices.buf, tf_indices.off, tf_indices.type);
        vk.vkCmdDrawIndexed(g_draw_cb, tf_indices.count, inst, 0, di->base_vertex, binst);
    } else if (memu_e) {   // through compute: the record's arguments, which the batch's passes wrote (vka_drawmesh.c)
        VkDeviceSize ro = MB.rec.off + ((VkDeviceSize)memu_e->rec * VKA_MEMU_REC_WORDS + VKA_MEMU_R_DRAW) * 4;
        if (memu_e->indexed && sh[0]->memu_ids != 2) {
            ib_bind(MB.arena, 0, VK_INDEX_TYPE_UINT32);
            if (rc.buf) vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, MB.rec.buf, ro, rc.buf, rc.off, 1, 20);
            else vk.vkCmdDrawIndexedIndirect(g_draw_cb, MB.rec.buf, ro, 1, 20);
        } else if (rc.buf) vk.vkCmdDrawIndirectCount(g_draw_cb, MB.rec.buf, ro, rc.buf, rc.off, 1, 16);
        else vk.vkCmdDrawIndirect(g_draw_cb, MB.rec.buf, ro, 1, 16);
    } else if (mesh) {   // count workgroups of the task shader, or of the mesh shader without one (the device's limit per dimension: maxTaskWorkGroupCount / maxMeshWorkGroupCount, 65535 on the Adreno 840)
        if (ind) {
            VkBuffer b; VkDeviceSize o;
            if (!vka_mdx_args(ind, &b, &o)) GEO_SKIP(0, "indirect mesh draw record at %#llx not in placed guest RAM, or its {count, 1, 1} copy not made: skipped", (unsigned long long)ind);
            if (vk.vkCmdDrawMeshTasksIndirectEXT) vk.vkCmdDrawMeshTasksIndirectEXT(g_draw_cb, b, o, 1, 12);
            else SKIPD(VKS_FEATURE, "vkCmdDrawMeshTasksIndirectEXT not available: skipped");
        } else {
            static uint32_t largest; if ((uint32_t)dw->count > largest) { largest = (uint32_t)dw->count; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(shader, "mesh draw: largest so far %u workgroups (task %016llx mesh %016llx)", largest, sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)sh[7]->key); }
            uint32_t maxg = sh[6] ? V.task_groups : V.mesh_groups;
            if ((uint32_t)dw->count > maxg) SKIPD(VKS_FEATURE, "mesh draw of %d workgroups: more than the device's %u in one dimension; skipped", dw->count, maxg);
            vk.vkCmdDrawMeshTasksEXT(g_draw_cb, (uint32_t)dw->count, 1, 1);
        }
    } else if (expand) {   // quads or a line loop: indirect quads converted by compute (qdx), direct on the CPU
        if (expand == 1 && ind && dw && !dw->mdi_cnt) {
            VkBuffer qb; VkDeviceSize qo; VkBuffer qib = vka_qdx_ib();
            if (!qib || !vka_qdx_args(ind, &qb, &qo)) SKIP("indirect quad draw at %#llx not prepared: skipped", (unsigned long long)ind);
            ib_bind(qib, 0, VK_INDEX_TYPE_UINT32);
            vk.vkCmdDrawIndexedIndirect(g_draw_cb, qb, qo, 1, 20);
        } else {
            uint32_t count = (uint32_t)(dw ? dw->count : di->count), *src = NULL;
            if (count > INT32_MAX || count < (expand == 2 ? 2u : 4u)) return;
            if (di && !(src = prepared_indices ? prepared_indices : read_indices(di->ibuf, di->itype, count))) SKIP("indices at %#llx are not readable: the draw is skipped", (unsigned long long)di->ibuf);
            // Upper bounds for all segments together. The source count is a positive signed 32-bit value.
            uint32_t nout = expand == 1 ? count / 4 * 6 : expand == 3 ? count / 2 * 6 : restart ? count * 2 : count + 1; vka_span s;
            if (!nout || !vka_scratch_indices(4 * (VkDeviceSize)nout, 4, &s)) { if (!prepared_indices) free(src); return; }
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
            if (!nout) return;
            ib_bind(s.buf, s.off, VK_INDEX_TYPE_UINT32);
            vk.vkCmdDrawIndexed(g_draw_cb, nout, inst, 0, di ? di->base_vertex : 0, binst);
        }
    } else if (dw) {
        // (The base instance outside vertex shaders, c0 + 0x644, stays the record's as the CPU read it: gl_BaseInstance exists in vertex shaders only, which read the device's.
        // None of 10,743 collected pixel, geometry, mesh, task and compute shaders reads the word; 1,645 of 2,051 vertex shaders do)
        if (ind) { if (ind_peek(sh, ind, mdi, mdi_n, mdi_st, 0)) { COUNT_SKIP(VKS_OTHER); return; }
                   if (mdi_step || !mdi_n) ind_watch(sh, &src, ind, mdi, mdi_n, mdi_step, 0, 0, d->vbuf[0].address);
                   if (mdi_n) { if (mdi_step) vk.vkCmdDrawIndirectCount(g_draw_cb, src.args, src.off, src.count, src.co, mdi_n, mdi_step); else emitted = mdi_cpu(0, ind, mdi, mdi_n, mdi_st); }
                   else { if (!src.args) GEO_SKIP(1, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                          vk.vkCmdDrawIndirect(g_draw_cb, src.args, src.off, 1, 16); } }
        else if (rc.buf) {
            VkDrawIndirectCommand args = {(uint32_t)dw->count, inst, (uint32_t)dw->first, binst};
            memcpy(rc_args.ptr, &args, sizeof args);
            vk.vkCmdDrawIndirectCount(g_draw_cb, rc_args.buf, rc_args.off, rc.buf, rc.off, 1, sizeof args);
        } else vk.vkCmdDraw(g_draw_cb, (uint32_t)dw->count, inst, (uint32_t)dw->first, binst);
    } else {
        VkBuffer ib; VkDeviceSize io; VkIndexType it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
        uint32_t index_count = (uint32_t)di->count;
        if (compact_list || recut) VRED_ONCE("primitive restart at index %#x (topology %d) is not the device's: such draws' indices are rewritten on the CPU", d->restart.index, topo);
        if ((it == VK_INDEX_TYPE_UINT8 && !V.idx8) || compact_list || recut) {   // 8-bit indices on a device without them, and restarts it lacks: widened on the CPU
            if (ind) SKIPD(VKS_FEATURE, "an indirect draw of 8-bit indices on a device without them: skipped");
            if (di->count <= 0) return;
            uint32_t *src = prepared_indices ? prepared_indices : read_indices(di->ibuf, di->itype, index_count); vka_span s; const int wide = di->itype != 0;
            if (!src || !vka_scratch_indices((wide ? 4 : 2) * (VkDeviceSize)di->count + 4, 4, &s)) { if (!prepared_indices) free(src); SKIP("indices to rewrite at %#llx not readable: skipped", (unsigned long long)di->ibuf); }
            // Restart is compared before adding baseVertex. Preserve every ordinary byte, including 0xff.
            uint16_t *out = (uint16_t *)s.ptr; uint32_t *out32 = (uint32_t *)s.ptr;
            if (compact_list) {
                // Restart ends a list before the next complete primitive. Never join partial runs.
                uint32_t kept = 0;
                for (uint32_t i = 0; i < index_count; i++) {
                    if (src[i] == d->restart.index) kept -= kept % compact_list;
                    else if (wide) out32[kept++] = src[i];
                    else out[kept++] = (uint16_t)src[i];
                }
                index_count = kept - kept % compact_list;
                if (!index_count) { if (!prepared_indices) free(src); return; }
            } else {
                uint32_t cut = restart ? d->restart.index : UINT32_MAX;
                if (wide) for (uint32_t i = 0; i < index_count; i++) out32[i] = src[i] == cut ? UINT32_MAX : src[i];
                else for (uint32_t i = 0; i < index_count; i++) out[i] = src[i] == cut ? UINT16_MAX : (uint16_t)src[i];
            }
            if (!prepared_indices) free(src);
            ib = s.buf; io = s.off; it = wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
        } else if (ijoin) {   // the run's next object: its offset in the table, one more instance; nothing recorded unless something was since the run's last draw
            if (vka_enc_total() == RUN.mark) { RUN.table[RUN.n++] = (uint32_t)(i_d / 16); RUN.args[1] = RUN.n; g_inst_joined++; g_draws++; inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 0); PT(8); return; }
            inst_close(); g_inst_falls++;   // (a dynamic state was set for it): drawn alone after all
            draw_bind_pipeline(p, d); VB.valid = 0; g_pd[0].n = 0;
            vin_bind(d); VBC.valid = 0;
            if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, 0)) { COUNT_SKIP(VKS_BIND); return; }
            ijoin = 0; ib = i_ib; io = i_io; it = i_it;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        } else if (gathered_index.buf && geometry_current(&index_epoch)) {
            ib = gathered_index.buf; io = gathered_index.off;
#endif
        } else if (!index_range(di, !!ind, isz, &ib, &io)) {
            uint64_t sample = geometry_miss(ind ? GEO_INDEX_INDIRECT : GEO_INDEX, di->ibuf,
                          ind || di->count <= 0 ? 0 : isz * (uint64_t)di->count, (unsigned)isz);
            if (sample && VKA_ENV("DM_VK_GEOMETRY_MISS", 0) == 3) geometry_prefix_pair(d, VI.used, sample, di->ibuf);
            if (sample) geometry_pair(d, VI.used, sample, !!mdi, mdi_n ? mdi_n : 1, mdi_n ? !!mdi_step : !!src.args);
            GEO_SKIP(2, "index buffer at %#llx is not in placed guest RAM: skipped", (unsigned long long)di->ibuf);
        }
        ib_bind(ib, io, it);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (restart && V.set_restart_index) ib_restart(it, di->itype == 0 && !V.idx8 ? UINT16_MAX : d->restart.index);
#endif
        if (ind) { if (ind_peek(sh, ind, mdi, mdi_n, mdi_st, 1)) { COUNT_SKIP(VKS_OTHER); return; }
                   if (mdi_step || !mdi_n) ind_watch(sh, &src, ind, mdi, mdi_n, mdi_step, 1, di->ibuf, d->vbuf[0].address);
                   if (mdi_n) { if (mdi_step) vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, src.args, src.off, src.count, src.co, mdi_n, mdi_step); else emitted = mdi_cpu(1, ind, mdi, mdi_n, mdi_st); }
                   else { if (!src.args) GEO_SKIP(3, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                          vk.vkCmdDrawIndexedIndirect(g_draw_cb, src.args, src.off, 1, 20); } }
        else if (istart) {   // the run's first draw: indirect, its instance count raised by the draws that join
            RUN.args[0] = (uint32_t)di->count; RUN.args[1] = 1; RUN.args[2] = 0; RUN.args[3] = (uint32_t)di->base_vertex; RUN.args[4] = 0;
            vk.vkCmdDrawIndexedIndirect(g_draw_cb, i_aa.buf, i_aa.off, 1, 20); RUN.mark = vka_enc_total(); g_inst_runs++;
            inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 1);
        } else if (rc.buf) {
            VkDrawIndexedIndirectCommand args = {index_count, inst, 0, di->base_vertex, binst};
            memcpy(rc_args.ptr, &args, sizeof args);
            vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, rc_args.buf, rc_args.off, rc.buf, rc.off, 1, sizeof args);
        } else vk.vkCmdDrawIndexed(g_draw_cb, index_count, inst, 0, di->base_vertex, binst);
    }
    if (++part < part_count) {
        DY.sc = parts[part];
        vk.vkCmdSetScissor(g_draw_cb, 0, 1, &DY.sc);
        goto draw_part;
    }
    if (R.grid_slots) grid_draw_note(d, sh, &k, dw, di, !!emitted, emitted ? "recorded" : "empty_indirect");
    if (emitted) outputs_written();
    if (emitted && !DY.rd && (R.undrawn || vka_sup_diag())) {   // pass setup alone only bound the targets. A draw can still miss every texel
        unsigned mask = 0;
        if (!g_fs_sub) for (unsigned i = 0; i < R.ncolor; i++) if (k.att[i].mask) mask |= 1u << i;
        if (DY.dw || (DY.stt && ((DY.smask[2] && (DY.sop[0] || DY.sop[1] || DY.sop[2])) ||
                                 (DY.smask[3] && (DY.sop[4] || DY.sop[5] || DY.sop[6]))))) mask |= 1u << 8;
        for (unsigned m = mask & R.undrawn; m; m &= m - 1) vka_img_drawn(R.target[__builtin_ctz(m)]);
        R.undrawn &= ~mask;
        if (mask && vka_sup_diag()) vka_sup_drawn(&R.rt, mask);
    }
    if (emitted && lighting.info.buffer) {
        unsigned binding = g_wk.r[1][lighting.resource_index].binding;
        static uint64_t counts[2];
        uint64_t count = ++counts[binding - 264];
        if (count == 1 || count % 512 == 0)
            VLOG("Facility GPU lighting snapshot: drew with %llu bytes at fragment binding %u (%llu draws)",
                 (unsigned long long)lighting.info.range, binding, (unsigned long long)count);
    }
    if ((R.block_mask | R.block_new) && emitted && !DY.rd && !g_fs_sub) for (unsigned slots = R.block_mask | R.block_new; slots; slots &= slots - 1) {
        int i = __builtin_ctz(slots);
        if (!k.att[i].mask) continue;
        if (R.block_mask & (1u << i)) block_dirty(i, scr);
        block_mark(i);
    }
    if (R.zlayer && emitted && R.target[8]) {
        R.zdraws += emitted;
        if (R.zdraws < ZCLEAR_MAX_DRAWS) R.target[8]->zfew |= R.zlayer; else R.target[8]->zfew &= ~R.zlayer;
    }
    if (atomic_load_explicit(&vka_crash_active, memory_order_relaxed) && emitted) {
        crash_draws += emitted; crash_kind = mesh || memu_e ? "render (last mesh)" : "render (last vertex)";
        crash_shader = memu_e ? memu_e->ms->key : mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0;
        crash_pixel = sh[1] ? sh[1]->key : 0;
    }
    if (emitted && VKA_ENV("DM_VK_SHADER_STATS", 0) > 1) {   // only draws that were recorded: every skip is above
        if (memu_e) { vka_shader *ms[8] = {[1] = sh[1], [6] = memu_e->ts, [7] = memu_e->ms}; shaders_used(ms); } else shaders_used(sh);
    }
    g_draws++;
    if (capture && vka_tf_written()) capture = -capture;
    if (icand && !istart && !RUN.open) { if (inst_snap(&g_ia, p, i_ib, i_io, i_it, di, d)) g_ia.mark = vka_enc_total(); } else g_ia.valid = 0;   // a run may start from this draw
    PT(8);
    if (vka_nan_on() >= 2 && vka_nan_split(R.cim, R.nci)) vka_rp_end();   // DM_VK_NANSCAN=2: a scan inside the game's pass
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
