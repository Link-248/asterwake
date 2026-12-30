// Draws and dispatches of the Vulkan replay: nvn_mtl.m's draw path on Vulkan. vka_exec.c walks the records; state records land in the queue's vka_dstate (vka_state_op),
// and each draw resolves its program to shaders (vka_shader.c), opens the dynamic-rendering pass of the bound targets if none is open, takes a pipeline keyed on the state
// Vulkan cannot set dynamically here (vka_pso.c), writes set 0 from the binding records (vka_bind.c's walker: push descriptors when they fit, else a set from the submission
// slot's pool), sets the dynamic state and draws. The pass stays open across draws and closes at anything else (vka_rp_end), followed by a full barrier.
// What is not here yet, each logged once: SINT attachments and integer vertex formats (no variants), indexed and indirect transform feedback, line loops and quads through indirect draws,
// texel buffers, viewport swizzles that differ between viewports, indexed patch restart without device support
#if defined(__ANDROID__)
#include "vka_share.h"
#include "vka.h"
#include "vka_spvpatch.h"
#include "vka_texprobe.h"
#include "vka_tf.h"
#include "vka_ub_defer.h"
#include "vka_late_write.h"
#include "vka_skipwarn.h"
#include "vka_gmem.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/nvn_dbnd.h"
#include "../../host/plat/plat.h"
#include "../../host/plat/plat_load.h"
#include "vka_gml.h"
#include "game_profile.h"
#include "vka_memu_abi.h"
#include "vka_prepass.h"
#include "vka_deaddraw.h"
#include "vka_wbfollow.h"
#include "vka_rplist.h"
#include "vka_vdef.h"
#include "vka_used.h"
#include <math.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

static VkCommandBuffer g_cb; static unsigned g_slot; static int g_prof, g_dyn_filter = 1, g_pass_keep = 1, g_vb_filter = 1;   // g_prof: this draw is timed (vka_draw)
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
static int g_vattr_clear = 1;   // DM_VK_VATTR_CLEAR: a BindVertexAttribState replaces the whole attribute state, as the Metal backend does (S.nattr = b->n);
                                // 0 = the old merge, where the attributes past its count keep the earlier binds' formats and offsets
uint64_t vka_n_rp;   // render passes the draws opened (vka_exec.c replay statistics)
uint64_t vka_n_jobs;   // dispatches recorded, without skipped ones (vka_exec.c chunk_check)
static uint64_t g_draws, g_skipped, g_dispatches;
_Atomic long vka_scene_px;   // pixels of the largest pass with colour and depth since the last shown frame (vka_present.c, hle_oe.c dm_auto_frame)
// Only skipped work updates these counters. A capture samples them at frame boundaries
// while the submission thread may still be recording, so derive its total from the same reads.
static _Atomic uint64_t g_skip_kind[2][VKS_REASONS];
uint64_t vka_draw_skip_counts(vka_skip_counts *out) {
    uint64_t total = 0;
    for (int op = 0; op < 2; op++) for (int i = 0; i < VKS_REASONS; i++) {
        out->count[op][i] = atomic_load_explicit(&g_skip_kind[op][i], memory_order_relaxed);
        total += out->count[op][i];
    }
    return total;
}
#define COUNT_SKIP(why) COUNT_SKIP_AS(why, VKS_N)
#define COUNT_SKIP_BASE(why) do { g_skipped++; atomic_fetch_add_explicit(&g_skip_kind[skip_dispatch][why], 1, memory_order_relaxed); } while (0)
static uint64_t g_skip_dev[VKS_N];   // the skips the warning counts by cause (vka_skipwarn.h: the device's, shaders missing from the pack), also counted in g_skipped; read by vka_draw_skips
// The cause of a draw or dispatch skipped for its shaders (resolve's bad): a shader the pack's library does not have (VKA_BAD_MISSING) is the pack's, not the driver's
// What a skipped draw counts for the skipped-work notice (vka_skipwarn.h): a refused shader is the driver's; a shader the pack's library lacks is counted as missing only
// when the run-time layer cannot supply it (DM_VK_LAYER=0 or no layer folder): with the layer on, a missing shader is requested and made while the game runs, so its draws
// are skipped for a while and nobody is told to prepare the game again
int vka_layer_on(void);
#define SKIP_COUNT(bad) do { if (!((bad) & VKA_BAD_MISSING)) g_skip_dev[VKS_SHADER]++; else if (!vka_layer_on()) g_skip_dev[VKS_MISSING]++; } while (0)
static uint32_t g_claim_words;   // the draw's claim words (an upper bound of its primitives): 0 = its geometry shader takes no claim
#define SKIPD(c, ...) do { g_skip_dev[c]++; SKIP_AS(VKS_OTHER, c, __VA_ARGS__); } while (0)   // (SKIP, counted as a device cause)
#define GEO_SKIP(site, ...) SKIPD(VKS_GUESTMEM, __VA_ARGS__)
#define SKIP(...) SKIP_WHY(VKS_OTHER, __VA_ARGS__)
#define SKIP_WHY(why, ...) SKIP_AS(why, VKS_N, __VA_ARGS__)
#define SKIP_AS(why, c, ...) do { COUNT_SKIP_AS(why, c); static _Atomic int n_; if (atomic_fetch_add(&n_, 1) < 4) VRED(__VA_ARGS__); return; } while (0)

// Whether draws and dispatches run. Without placed guest memory (an emulator's driver) the GPU sees no memory pool, so a game's draws would read nothing and only cost:
// pipeline compiles there take minutes each. Off there by default, on with placed memory; DM_VK_DRAW=0 / 1 overrides, the selftest turns them on for its own memory
// Hot per-draw switches latched once per submission (keyed by vka_env_gen) so the draw path
// avoids per-draw atomic-acquire VKA_ENV() loads and float-to-int conversions.
static struct {
    uint32_t gen;
    int draw_env, dead_draws, corners, shader_stats, tex_retype, dread_keep, fout_retype;
    int draw_later, push_dedup, push_delta, late_write, xp_discard, xp_discard_w;
    int xp_scissor, coarse_surfaces, sup_diag, peek_any;
} g_de;
static void draw_env_sync(void) {
    uint32_t gen = atomic_load_explicit(&vka_env_gen, memory_order_acquire);
    if (gen == g_de.gen) return;
    if (!g_de.gen) {
        g_de.peek_any = (getenv("DM_VK_SB_PEEK") && *getenv("DM_VK_SB_PEEK")) ||
                        (getenv("DM_VK_UB_PEEK") && *getenv("DM_VK_UB_PEEK")) ||
                        (getenv("DM_VK_TEX_PEEK") && *getenv("DM_VK_TEX_PEEK"));
    }
    g_de.draw_env = VKA_ENV("DM_VK_DRAW", -1);
    g_de.dead_draws = VKA_ENV("DM_VK_DEAD_DRAWS", 1);
    g_de.corners = VKA_ENV("DM_VK_CORNERS", 1);
    g_de.shader_stats = VKA_ENV("DM_VK_SHADER_STATS", 0);
    g_de.tex_retype = VKA_ENV("DM_VK_TEX_RETYPE", 1);
    g_de.dread_keep = VKA_ENV("DM_VK_DREAD_KEEP", 1);
    g_de.fout_retype = VKA_ENV("DM_VK_FOUT_RETYPE", 1);
    g_de.draw_later = VKA_ENV("DM_VK_DRAW_LATER", 1);
    g_de.push_dedup = VKA_ENV("DM_VK_PUSH_DEDUP", 1);
    g_de.push_delta = VKA_ENV("DM_VK_PUSH_DELTA", V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
    g_de.late_write = VKA_ENV("DM_VK_LATE_WRITE", 0);
    g_de.xp_discard = VKA_ENV("DM_VK_XP_DISCARD", 0);
    g_de.xp_discard_w = g_de.xp_discard ? VKA_ENV("DM_VK_XP_DISCARD_W", 0) : 0;
    g_de.xp_scissor = VKA_ENV("DM_VK_XP_SCISSOR", 0);
    g_de.coarse_surfaces = VKA_ENV("DM_VK_COARSE_SURFACES", 0);
    g_de.sup_diag = vka_sup_diag();
    g_de.gen = gen;
}
static int g_force_draws;
void vka_draw_force(int on) { g_force_draws = on; }
static int draws_on(void) {
    if (!g_de.gen) draw_env_sync();
    int env = g_de.draw_env; if (env > 0) env = 1;
    int on = g_force_draws || (env >= 0 ? env : (V.placed || V.fd_alias));
    if (!on) VRED_ONCE("draws and dispatches are off (%s): their records are skipped; events, counters and fences still signal", env == 0 ? "DM_VK_DRAW=0" : "no placed guest memory, so the GPU would see no pool; DM_VK_DRAW=1 turns them on");
    return on;
}

// ---------- State ----------
void vka_dstate_reset(vka_dstate *d) {   // NVN's defaults (nvn_mtl.m state_reset)
    memset(d, 0, sizeof *d); d->inited = 1; d->line_width = d->point_size = 1.0f;
    d->ms.enable = 1; d->sample_mask = 0xffff; d->shading.mode = 1;
    for (int i = 0; i < 8; i++) d->blend[i] = (blend_st){i, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD};
    d->color = (color_st){0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; d->chmask.mask = 0xffffffffu;
    d->poly = (poly_st){NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0};
    d->ds = (ds_st){0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS, 1, 1, 1, 1, 1, 1};
    d->st_vmask[0] = d->st_vmask[1] = d->st_wmask[0] = d->st_wmask[1] = 0xff; d->dr[1] = 1; d->b.samples = 1; for (int i = 0; i < 16; i++) d->drx[i][1] = 1;
    d->s_vfmt = vka_stamp(); d->s_vbuf = vka_stamp(); d->s_push = vka_stamp(); d->dstate_id = vka_stamp();
    for (int st = 0; st < VKA_NSTAGE; st++) { d->s_ssbo[st] = vka_stamp(); d->s_tex[st] = vka_stamp(); d->s_ubo[st] = vka_stamp(); }
    d->dirty = VKA_DF_ALL; d->pso_dirty = VKA_PF_ALL; d->vb_dirty = VKA_VB_DIRTY_ALL;
}
enum { LH_GATHER, LH_INLINE, LH_ALIGN, LH_INDEX, LH_COUNT, LH_BIND, LH_TEX };
static void late_host(int what, uint64_t id, uint64_t addr, uint64_t size);   // DM_VK_LATE_WRITE
static _Atomic uint64_t g_stamp;
uint64_t vka_stamp(void) { return atomic_fetch_add_explicit(&g_stamp, 1, memory_order_relaxed) + 1; }
int nvn_dpool_base(const void *pool, int tex);   // hle_nvn.c: where a descriptor pool's IDs start in the host table
// Old plural records only carry their recorded IDs. Keep that fact with the stage stamp when
// a queue or prepass copies it, so a zero-base stage of local binds can use the packed words directly.
#define RECORDED_HANDLES (UINT64_C(1) << 63)
void vka_update_direct(const vka_bstate *, int, uint64_t, uint64_t, int, int, int);
static void handles_changed(vka_dstate *d, int st, int legacy, int kind, int first, int count) {
    uint64_t before = d->s_tex[st];
    d->s_tex[st] = vka_stamp() | (legacy ? RECORDED_HANDLES : before & RECORDED_HANDLES);
    d->pso_dirty |= VKA_PF_TEX;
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
        d->s_ubo[st] = vka_stamp();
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
    case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: { int tex = op == OP_SET_TEX_POOL, b = nvn_dpool_base(((const p_set_pool *)a)->pool, tex);
        if (tex) { if (d->b.tex_base != b) { d->b.tex_base = b; d->pso_dirty |= VKA_PF_TEX; } }
        else { d->b.samp_base = b; }
        break; }
    case OP_BIND_PROGRAM: { const p_bind_program *b = a;
        if (b->stages & 0x20) d->cprog = b->prog;
        int changed = 0;
        for (int st = 0; st < VKA_NSTAGE; st++) if (st != 5 && (b->stages >> st & 1) && d->bst[st] != b->prog) { d->bst[st] = b->prog; changed = 1; }   // NVN binds per stage (nvn_mtl.m bind_stages); 6 / 7: NVN2's task and mesh
        if (changed) d->pso_dirty |= VKA_PF_PROG;
        break; }
    case OP_BIND_STATE: {
        const p_bind_state *b = a; blend_st bs;
        switch (b->kind) {
        case 0: memcpy(&bs, b->bytes, sizeof bs); if ((unsigned)bs.target < sizeof d->blend / sizeof d->blend[0] && memcmp(&d->blend[bs.target], &bs, sizeof bs)) { d->blend[bs.target] = bs; d->dirty |= VKA_DF_COLOR_MASK; d->pso_dirty |= VKA_PF_BLEND; } break;
        case 1: if (memcmp(&d->color, b->bytes, sizeof d->color)) { memcpy(&d->color, b->bytes, sizeof d->color); d->dirty |= VKA_DF_COLOR_MASK; d->pso_dirty |= VKA_PF_COLOR; } break;
        case 2: if (memcmp(&d->chmask, b->bytes, sizeof d->chmask)) { memcpy(&d->chmask, b->bytes, sizeof d->chmask); d->dirty |= VKA_DF_COLOR_MASK; d->pso_dirty |= VKA_PF_COLOR; } break;
        case 3: {
            int chg = memcmp(&d->ms, b->bytes, sizeof d->ms) != 0;
            memcpy(&d->ms, b->bytes, sizeof d->ms);
            if (d->ms.sl_en) {
                if (memcmp(d->ms_pos, b->bytes + sizeof d->ms, sizeof d->ms_pos)) chg = 1;
                memcpy(d->ms_pos, b->bytes + sizeof d->ms, sizeof d->ms_pos);
            }
            if (chg) { d->dirty |= VKA_DF_SAMPLE_LOC; d->pso_dirty |= VKA_PF_MS; }
            break;
        }
        case 4: {
            poly_st old = d->poly; memcpy(&d->poly, b->bytes, sizeof d->poly);
            if (memcmp(&old, &d->poly, sizeof old)) { d->dirty |= VKA_DF_RAST; if (old.mode != d->poly.mode) d->pso_dirty |= VKA_PF_RAST; }
            break;
        }
        case 5: {
            ds_st old = d->ds; memcpy(&d->ds, b->bytes, sizeof d->ds);
            if (old.dt != d->ds.dt || old.dw != d->ds.dw || old.df != d->ds.df) d->dirty |= VKA_DF_DEPTH;
            if (old.st != d->ds.st || old.sf_f != d->ds.sf_f || old.sf_b != d->ds.sf_b ||
                old.fail_f != d->ds.fail_f || old.zfail_f != d->ds.zfail_f || old.zpass_f != d->ds.zpass_f ||
                old.fail_b != d->ds.fail_b || old.zfail_b != d->ds.zfail_b || old.zpass_b != d->ds.zpass_b) d->dirty |= VKA_DF_STENCIL;
            break;
        }
        case 6: {
            float w; memcpy(&w, b->bytes, sizeof w);
            const float *range = V.props.limits.lineWidthRange;
            if (!V.wide_lines || !(w > 0) || !__builtin_isfinite(w)) w = 1.0f;
            else if (w < range[0]) w = range[0];
            else if (w > range[1]) w = range[1];
            if (memcmp(&d->line_width, &w, sizeof w)) { d->line_width = w; d->dirty |= VKA_DF_RAST; }
            break;
        }
        case BIND_POINT_SIZE: if (memcmp(&d->point_size, b->bytes, sizeof d->point_size)) { memcpy(&d->point_size, b->bytes, sizeof d->point_size); d->pso_dirty |= VKA_PF_PROG; } break;
        case 7: {
            uint32_t last; memcpy(&last, b->bytes, sizeof last);
            if (last && !V.provoking_last) VRED_ONCE("last provoking vertex requires per-pipeline VK_EXT_provoking_vertex");
            uint8_t nf = (uint8_t)((d->raster.flags & 0xf0) | (last && V.provoking_last ? 2 : 0));
            if (d->raster.flags != nf) { d->raster.flags = nf; d->pso_dirty |= VKA_PF_RAST; }
            break;
        }
        case BIND_CONS_ENABLE: case BIND_CONS_DILATE: case BIND_CONS_MODE: {
            uint8_t prev = d->raster.flags;
            conservative_state(&d->raster, b->kind, b->bytes);
            if (d->raster.flags != prev) d->pso_dirty |= VKA_PF_RAST;
            break;
        }
        case BIND_REPRESENTATIVE: {
            uint32_t on; memcpy(&on, b->bytes, sizeof on);
            if (on <= 1) {
                uint8_t nf = (uint8_t)((d->raster.flags & 0x7f) | (on && V.representative ? 0x80 : 0));
                if (d->raster.flags != nf) { d->raster.flags = nf; d->pso_dirty |= VKA_PF_RAST; }
            }
            break;
        }
        case 9: if (memcmp(&d->sample_mask, b->bytes, sizeof d->sample_mask)) { memcpy(&d->sample_mask, b->bytes, sizeof d->sample_mask); d->dirty |= VKA_DF_SAMPLE_LOC; d->pso_dirty |= VKA_PF_MS; } break;
        case BIND_RATE_PALETTE: { p_rate_palette p; memcpy(&p, b->bytes, sizeof p); if (!p.view && memcmp(&d->shading.pal, &p, sizeof p)) { d->shading.pal = p; d->dirty |= VKA_DF_SHADING; } break; }
        case BIND_RATE_MODE: if (memcmp(&d->shading.mode, b->bytes, sizeof d->shading.mode)) { memcpy(&d->shading.mode, b->bytes, sizeof d->shading.mode); d->dirty |= VKA_DF_SHADING; } break;
        case BIND_RATE_IMAGE: if (memcmp(&d->shading.image, b->bytes, sizeof d->shading.image)) { memcpy(&d->shading.image, b->bytes, sizeof d->shading.image); d->dirty |= VKA_DF_SHADING; } if (VKA_ENV("DM_VK_RATE_LOG", 0) > 0) memcpy(&d->shading.tex, b->bytes + offsetof(p_rate_image, tex), sizeof d->shading.tex); break;
        case 8: {
            p_exclusive box; memcpy(&box, b->bytes, sizeof box);
            if (box.slot == 16) {
                if (d->exclusive_on != box.x) { d->exclusive_on = box.x; d->dirty |= VKA_DF_SC; d->pso_dirty |= VKA_PF_RAST; }
            } else if (box.slot < 16) {
                if (memcmp(&d->exclusive[box.slot], &box, sizeof box)) { d->exclusive[box.slot] = box; d->dirty |= VKA_DF_SC; d->pso_dirty |= VKA_PF_RAST; }
                if (box.slot) VRED_ONCE("only viewport zero uses exclusive scissor");
            }
            break;
        }
        }
        break; }
    case OP_BIND_VATTR: { const p_bind_vattr *b = a;
        // The bind replaces the attribute state, as the Metal backend does (S.nattr = b->n): shader inputs past its count read NVN's default attribute (vin_build).
        // Merging kept the attributes past the count from earlier binds, so such an input read another mesh's format and offset from this mesh's stream.
        if (b->first >= 0 && b->first + b->n <= 32) {   // NVN2: 32 attributes
            if (g_vattr_clear && b->first == 0 && d->nattr == b->n && !memcmp(d->attr, b->st, 4 * (size_t)b->n)) break;
            d->s_vfmt = vka_stamp(); d->dirty |= VKA_DF_VIN; d->pso_dirty |= VKA_PF_VIN;
            if (g_vattr_clear) { memset(d->attr, 0, sizeof d->attr); d->nattr = 0; }
            memcpy(&d->attr[b->first], b->st, 4 * (size_t)b->n); if (b->first + b->n > d->nattr) d->nattr = b->first + b->n;
        }
        break; }
    case OP_BIND_VSTREAM: { p_bind_vstream tmp; const p_bind_vstream *b = vstream_rec(a, &tmp);
        if (b->first >= 0 && b->first + b->n <= 16) {
            if (b->first + b->n <= d->nstream && !memcmp(&d->stream[b->first], b->st, 8 * (size_t)b->n)) break;
            d->s_vfmt = vka_stamp(); d->dirty |= VKA_DF_VIN; d->pso_dirty |= VKA_PF_VIN;
            memcpy(&d->stream[b->first], b->st, 8 * (size_t)b->n); if (b->first + b->n > d->nstream) d->nstream = b->first + b->n;
        }
        break; }
    case OP_BIND_VBUF: case OP_BIND_VBUF1: { p_bind_vbuf tmp; const p_bind_vbuf *b = vbuf_rec(op, a, &tmp);
        if (b->first >= 0 && b->first + b->n <= 16) {
            uint32_t chg = 0;
            for (int i = 0; i < b->n; i++) {
                int sl = b->first + i;
                if (d->vbuf[sl].address != b->r[i].address || d->vbuf[sl].size != b->r[i].size) { d->vbuf[sl] = b->r[i]; chg |= 1u << sl; }
            }
            if (chg) { d->s_vbuf = vka_stamp(); d->vb_dirty |= chg; d->dirty |= VKA_DF_VB; }
        }
        break; }
    case OP_BIND_UBO: case OP_BIND_UBO_SMALL: { p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, a, &tmp);
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->index >= 0 && b->index < 16) {
            d->ubo_dirty[b->stage] |= 1u << b->index;
            vka_range *u = &d->b.ubo[b->stage][b->index];
            if (u->addr != b->addr || u->size != b->size) { *u = (vka_range){b->addr, b->size}; d->s_ubo[b->stage] = vka_stamp(); }
        }
        break; }
    case OP_BIND_SSBO: { p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, a, &tmp);
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->index >= 0 && b->index < 16) {
            vka_range *u = &d->b.ssbo[b->stage][b->index];
            if (u->addr != b->addr || u->size != b->size) { *u = (vka_range){b->addr, b->size}; d->s_ssbo[b->stage] = vka_stamp(); }
        }
        break; }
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
    case OP_STENCIL: { const p_stencil *b = a; int chg = 0;
        for (int f = 0; f < 2; f++) if (b->face & (1 << f)) {
            uint32_t *dst = b->which == 0 ? &d->st_vmask[f] : b->which == 1 ? &d->st_wmask[f] : &d->st_ref[f];
            uint32_t v = b->which == 0 ? (uint32_t)b->value_mask : b->which == 1 ? (uint32_t)b->mask : (uint32_t)b->ref;
            if (*dst != v) { *dst = v; chg = 1; }
        }
        if (chg) d->dirty |= VKA_DF_STENCIL;
        break; }
    case OP_POLY_OFFSET: if (memcmp(&d->po, a, sizeof d->po)) { d->po = *(const p_poly_offset *)a; d->dirty |= VKA_DF_RAST; } break;
    case OP_VIEWPORTS: {
        const p_viewports *b = a;
        if ((unsigned)b->first > 16 || (unsigned)b->n > 16u - (unsigned)b->first) break;
        int chg = 0;
        for (int i = 0; i < b->n; i++) {
            int idx = b->first + i;
            unsigned bit = 1u << idx;
            if (!(d->vp_mask & bit) || d->vp_origin[idx] != (uint8_t)b->origin || memcmp(d->vp[idx], b->v[i], sizeof d->vp[0])) {
                memcpy(d->vp[idx], b->v[i], sizeof d->vp[0]);
                d->vp_origin[idx] = (uint8_t)b->origin;
                d->vp_mask |= bit;
                chg = 1;
            }
        }
        if (chg) d->dirty |= VKA_DF_VP;
        break; }
    case OP_DEPTH_RANGE: { const p_depth_range *b = a;
        if (memcmp(&d->dr[0], &b->n, sizeof b->n) || memcmp(&d->dr[1], &b->f, sizeof b->f)) { d->dr[0] = b->n; d->dr[1] = b->f; d->dirty |= VKA_DF_VP; }
        break; }
    case OP_VP_ARRAY: { const p_vp_array *b = a; if (b->first < 1 || b->n < 0 || b->first + b->n > 16) break;
        for (int i = 0; i < b->n; i++) { if (b->depth) d->drx[b->first + i][0] = b->v[i].dr.n, d->drx[b->first + i][1] = b->v[i].dr.f; else d->scx[b->first + i] = b->v[i].sc, d->scx_mask |= 1u << (b->first + i); }
        if (b->n > 0) d->dirty |= b->depth ? VKA_DF_VP : VKA_DF_SC;
        break; }
    case OP_DEPTH_CLAMP: { int on = ((const p_depth_clamp *)a)->on; if (d->depth_clamp != on) { d->depth_clamp = on; d->pso_dirty |= VKA_PF_RAST; } break; }
    case OP_DEPTH_BOUNDS: if (memcmp(&d->dbnd, a, sizeof d->dbnd)) { d->dbnd = *(const p_depth_bounds *)a; d->dirty |= VKA_DF_DEPTH; } break;
    case OP_VP_SWIZZLE: { const p_vp_swizzle *b = a;
        if (b->first >= 0 && b->first + b->n <= 16 && memcmp(d->vp_sw[b->first], b->sw, 4 * (size_t)b->n)) {
            memcpy(d->vp_sw[b->first], b->sw, 4 * (size_t)b->n);
            d->dirty |= VKA_DF_VP; d->pso_dirty |= VKA_PF_VP_SWZ;
        }
        break; }
    case OP_BLEND_COLOR: if (memcmp(d->blend_color, ((const p_blend_color *)a)->rgba, 16)) { memcpy(d->blend_color, ((const p_blend_color *)a)->rgba, 16); d->dirty |= VKA_DF_BLEND; } break;
    case OP_ALPHA_REF: d->alpha_ref = ((const p_alpha_ref *)a)->ref; break;
    case OP_PUSH_CONST: { const p_push_const *b = a; if (nvn_push_write(&d->b.push, b->compute, b->offset, b->data, b->size)) d->s_push = vka_stamp(); break; }
    case OP_TF_BIND: break;
    case OP_TF_STATE: { const p_tf_state *b = a; int on = b->what == 0 || b->what == 3; if (d->tf_on != on) { d->tf_on = on; d->pso_dirty |= VKA_PF_RAST; } break; }
    case OP_PRIM_RESTART: if (memcmp(&d->restart, a, sizeof d->restart)) { d->restart = *(const p_prim_restart *)a; d->dirty |= VKA_DF_TOPO; } break;
    case OP_RAST_DISCARD: { int on = ((const p_rast_discard *)a)->on; if (d->rast_discard != on) { d->rast_discard = on; d->dirty |= VKA_DF_RAST | VKA_DF_SC; d->pso_dirty |= VKA_PF_RAST; } break; }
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
    case OP_PATCH_SIZE: { int32_t sz = ((const p_patch_size *)a)->size; if (d->patch_size != sz) { d->patch_size = sz; d->pso_dirty |= VKA_PF_TOPO; } break; }   // a patch draw's control points (key_topology, patch_draw_ok)
    default: return 0;
    }
    return 1;
}

// ---------- Static buffers: zeros, a write sink, the support buffer, absent vertex inputs' defaults ----------
static vka_span g_zero, g_sink, g_support, g_vdef;   // g_vdef: vka_vdef.h (vin_build); g_zero stays all zero for the unbound descriptors and streams
static int statics(void) {
    static int ok = -1; if (ok >= 0) return ok;
    ok = vka_static(65536, V.ub_align > V.sb_align ? V.ub_align : V.sb_align, &g_zero) && vka_static(65536, V.sb_align, &g_sink) && vka_static(VKA_SUPPORT_SIZE, V.ub_align, &g_support) && vka_static(VKA_VDEF_SIZE, 16, &g_vdef);
    if (ok) { memset(g_zero.ptr, 0, 65536); memset(g_sink.ptr, 0, 65536); vka_support_fill(g_support.ptr, VKA_SUPPORT_SIZE); vka_vdef_fill(g_vdef.ptr); }
    return ok;
}

// ---------- Descriptor sets that do not fit a push (per submission slot) ----------
enum { NSLOT = VKA_NSLOT, MAXPOOLS = 64 };
static VkDescriptorPool g_dp[NSLOT][MAXPOOLS]; static int g_ndp[NSLOT];   // the pools a submission took, the last one in use
static uint64_t g_dp_freev[NSLOT * MAXPOOLS]; static vksh_list g_dp_free = {.v = g_dp_freev, .cap = NSLOT * MAXPOOLS};   // those of finished submissions (vka_share.h)
_Static_assert(sizeof(VkDescriptorPool) == sizeof(uint64_t), "vka_share.h keeps handles as 64 bits");
void vka_draw_slot_done(unsigned slot) {   // recording thread; the GPU is done with the slot's submission
    for (int i = 0; i < g_ndp[slot]; i++) { vk.vkResetDescriptorPool(V.dev, g_dp[slot][i], 0); vksh_give(&g_dp_free, (uint64_t)g_dp[slot][i]); }   // (as many places as pools there can be)
    g_ndp[slot] = 0;
}
void vka_dyn_invalidate(void);
static void drv_memo_reset(void);
static void stage_writer_init(void);
static void rp_miss_reset(void);   // g_miss_n, below: a submission's draws start the render-area miss count again
void vka_draw_sub_begin(VkCommandBuffer cb, unsigned slot) {
    g_cb = cb; g_slot = slot % NSLOT; vka_dyn_invalidate();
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
        vka_texu_elem = VKA_ENV("DM_VK_TEXU_ELEM", 1);
        settings_gen = gen;
    }
    draw_env_sync();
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
static struct { uint32_t w, h, layers, colors, passes, draws; } g_rpd[24]; static int g_rpd_n, g_rpd_cur = -1; static uint64_t g_rpd_d0;
static void rpd_begin(uint32_t w, uint32_t h, uint32_t layers, uint32_t colors) {   // colors 0: depth only; w 0: none (the frame ends)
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
// ---------- The render pass ----------
typedef struct {
    VkBuffer args, count;
    VkDeviceSize off, co;
    uint64_t ind, cnt, mappings, segments;
    uint32_t n, st, rec, step;
} mdi_source;
static struct {
    int on, classic; VkRect2D area; uint32_t full_w, full_h, layers, samples; int area_cut, half;   // half: over a half-size shadow map alone (vka_img.half); classic: begun as a VkRenderPass (DM_VK_CLASSIC_RP); area_cut: area narrowed by DM_VK_RP_AREA
    uint32_t ncolor; VkFormat cf[8]; uint8_t ckind[8]; VkFormat df, sf;
    uint8_t repeated[4], nrepeated, detached;             // masks of slots sharing a colour view, and those left unattached
    uint8_t amask, umask;                                // original attachments and UINT subset for shader variant selection
    vka_img *cim[8]; uint32_t clv[8], cl0[8]; int nci;   // the colour attachments (DM_VK_NANSCAN)
    unsigned grid_slots;
    uint32_t zdraws, zlayer;                             // draws of a pass over one depth layer alone, and that layer's bit (0: another kind of pass): vka_img.zfew (DM_VK_ZCLEAR_DRAW)
    vka_img *target[9]; unsigned undrawn;                // bound targets still waiting for a draw with writes enabled
    p_set_rt rt; int has_rt;                             // the targets it was opened for: a later SET_RT of the same targets keeps it open
    uint32_t cnl[8], dnl; VkExtent2D cext[8], dext;      // each attachment's layers and level size (clears in the pass must cover what they would outside it)
    mdi_source mdi;                                      // last sparse indirect array prepared for this pass
    int swrite;                                          // a draw of the pass wrote memory (storage buffers or images, raw global stores, a geometry shader's claim)
    int bar_pending;                                     // a game barrier came inside the pass and was taken there (vka_rp_game_barrier): the draws after it are checked (bar_hazard)
    unsigned block_mask;                                 // colour slots with a live block-texel alias
    unsigned block_new;                                  // colour slots (NVN1, 8 or 16-byte texels) whose image nothing has written yet: the first draw with colour writes or clear marks it (block_wrote)
    int rt_cont, dread;                                  // SET_RT continued the pass; a draw of the pass sampled its depth attachment
    struct { vka_img *im, *sh; uint32_t lv, l0, nl, bw, bh; } bc[8]; int nbc;   // block-compressed targets drawn through their shadows (bcrt_attach), copied back at the pass end
} R;
// Most draws of a tile have the same scissor. Keep distinct scissor rectangles so distant tiles do not turn into a whole-cache copy.
static struct block_target {
    vka_img *im;
    uint32_t lv, l0;
    VkRect2D *rects;
    int n, cap;
} block_rt[8];
static void block_dirty(int i, VkRect2D r) {
    struct block_target *t = &block_rt[i];
    if (t->n < 0 || !r.extent.width || !r.extent.height) return;
    for (int j = 0; j < t->n; j++) if (!memcmp(&t->rects[j], &r, sizeof r)) return;
    if (t->n == t->cap) {
        int cap = t->cap ? 2 * t->cap : 8;
        VkRect2D *p = realloc(t->rects, cap * sizeof *p);
        if (!p) { t->n = -1; return; }   // keep the whole render area on allocation failure
        t->rects = p; t->cap = cap;
    }
    t->rects[t->n++] = r;
}
static void block_mark(int i) {   // a real write of colour slot i (pass setup alone is none): a compressed texture made over its image later catches up from it
    if (R.block_new & (1u << i)) { block_rt[i].im->block_wrote = 1; R.block_new &= ~(1u << i); }
}
// Inline uniform updates (OP_UPDATE_UB) that came with a render pass open (DM_VK_UB_DEFER, default 1): Vulkan forbids vkCmdCopyBuffer inside a rendering pass, and ending the
// pass for each update split Splatoon Raiders' 6400x6400 ink-map occlusion-query pass 150-1,550 times a frame (7 inline updates per query). While R.on is open, the updates are
// recorded in g_gw at once (vka_tex_gw_update) and coalesced here: draws in the pass whose uniform buffers overlap UB bind a scratch shadow reconstructed by vka_tex_gw_read, a
// draw whose non-UBO buffers overlap UB (or whose UBO has an uncompleted opaque GPU write) ends the pass first (ub_hazard), and vka_rp_end flushes UB to placed guest RAM
static ub_queue UB;
static struct {
    int valid;
    uint64_t seq, m_seq, addr, size;
    vka_span span;
} ub_shadow;
static ub_memo ub_shadows;
static vka_span ub_spans[UB_SHADOW_COUNT];
int vka_ub_overlaps(uint64_t addr, uint64_t size) {
    uint64_t b = V.ub_join ? ub_range_end(addr, size) : addr + size;
    if (!UB.n || !size || b <= UB.lo || addr >= UB.hi) return 0;
    for (int i = 0; i < UB.n; i++) if (UB.e[i].dst < b && addr < UB.e[i].dst + UB.e[i].n) return 1;
    return 0;
}
static void ub_apply(uint64_t addr, void *out, size_t size) {
    uint64_t b = V.ub_join ? ub_range_end(addr, size) : addr + size;
    if (!UB.n || !size || b <= UB.lo || addr >= UB.hi) return;
    uint8_t *c = out;
    for (int i = 0; i < UB.n; i++) {
        uint64_t lo = UB.e[i].dst > addr ? UB.e[i].dst : addr, hi = UB.e[i].dst + UB.e[i].n < b ? UB.e[i].dst + UB.e[i].n : b;
        if (lo < hi) memcpy(c + (lo - addr), UB.e[i].data + (lo - UB.e[i].dst), (size_t)(hi - lo));
    }
}
static void ub_flush(void) {
    if (!UB.n) return;
    int n = UB.n; UB.n = 0; ub_shadow.valid = 0;
    int trace_buffers = VKA_ENV("DM_VK_CRUMBS", 0) >= 5;
    if (V.ub_shadows) ub_shadows.live = 0;
    uint64_t last_d = 0, last_n = 0;
    vka_rw_pre(g_cb);
    vka_span batch = {0};
    uint64_t offset = 0;
    if (V.ub_join && n > 1) {
        uint64_t total = 0;
        for (int i = 0; i < n; i++) total += (UB.e[i].n + 15) & ~UINT64_C(15);
        vka_scratch(total, 16, &batch);
    }
    for (int i = 0; i < n; i++) {
        uint64_t dst = UB.e[i].dst, sz = UB.e[i].n; const uint8_t *data = UB.e[i].data;
        for (int j = 0; j < i; j++) if (UB.e[j].dst < dst + sz && dst < UB.e[j].dst + UB.e[j].n) { vka_barrier(g_cb); break; }
        vka_span s;
        if (batch.buf) {
            s = (vka_span){batch.buf, batch.ptr + offset, batch.off + offset};
            offset += (sz + 15) & ~UINT64_C(15);
        } else if (!vka_scratch(sz, 16, &s)) {
            if (vka_update_inline(g_cb, dst, sz, data, 1)) { last_d = dst; last_n = sz; }
            continue;
        }
        memcpy(s.ptr, data, (size_t)sz);
        for (uint64_t done = 0; done < sz;) {
            VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run(dst + done, sz - done, &b, &o);
            if (!k) {
                extern void prefix_update_drop(uint64_t, uint64_t, uint64_t, const char *);
                prefix_update_drop(dst, sz, done, "deferred");
                VRED_ONCE("inline buffer update at %#llx is not in placed guest RAM", (unsigned long long)(dst + done));
                break;
            }
            VkBufferCopy c = {s.off + done, o, k}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &c); done += k;
            if (trace_buffers) {
                extern void prefix_transfer_note(VkBuffer, VkDeviceSize, VkDeviceSize, const char *);
                prefix_transfer_note(b, o, k, "deferred");
            }
        }
        last_d = dst; last_n = sz;
    }
    vka_barrier(g_cb);
    if (last_n) vka_rw_point(g_cb, 'u', 0, last_n, last_d);
}
static void inst_close(void);
int vka_rp_ub_defer(uint64_t dst, uint64_t n, const void *data) {
    if (!R.on || !n || n > 65536 || !VKA_ENV("DM_VK_UB_DEFER", 1)) return 0;
    for (uint64_t done = 0; done < n;) {
        VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run(dst + done, n - done, &b, &o);
        if (!k) return 0;
        done += k;
    }
    int changed;
    if (V.ub_join) {
        if (!ub_enqueue(&UB, dst, n, data, 1, vka_ub_write_epoch(), &changed)) return 0;
        if (!changed) return 1;
    } else if (!ub_enqueue(&UB, dst, n, data, 0, 0, &changed)) return 0;
    if (V.ub_shadows) ub_memo_touch(&ub_shadows, dst, n);
    else { ub_shadow.seq++; ub_shadow.valid = 0; }
    vka_tex_gw_update(dst, n, data);
    { void inst_reset_on_ub(void); inst_reset_on_ub(); }
    return 1;
}
// Clears waiting for the pass of their targets (vka_rp_clear), in order: the next draw over the same targets opens its pass with them (loadOp CLEAR, or vkCmdClearAttachments),
// anything else does them outside a pass first (pc_flush), as before
enum { NPC = 16 };
static struct { int n; p_set_rt rt; vka_pclear c[NPC]; } PC;
static void pc_flush(void) { int n = PC.n; PC.n = 0; for (int i = 0; i < n; i++) vka_clear_outside(&PC.c[i]); }
// The same targets: the same textures and the same views of them (field by field: the records' padding is not compared)
static int view_same(const view_t *a, const view_t *b) {
    return a->set_levels == b->set_levels && a->set_layers == b->set_layers && a->set_format == b->set_format && (!a->set_levels || (a->base_level == b->base_level && a->nlevels == b->nlevels)) &&
           (!a->set_layers || (a->min_layer == b->min_layer && a->nlayers == b->nlayers)) && (!a->set_format || a->format == b->format);
}
static int rt_same(const p_set_rt *a, int ha, const p_set_rt *b, int hb) {
    if (!ha || !hb) return !ha && !hb;
    if (a->n != b->n || a->depth != b->depth || !!a->has_dview != !!b->has_dview || (a->has_dview && !view_same(&a->dview, &b->dview))) return 0;
    for (int i = 0; i < a->n && i < 8; i++) {
        if (a->color[i] != b->color[i] || !!a->has_cview[i] != !!b->has_cview[i]) return 0;
        if (a->color[i] && a->has_cview[i] && !view_same(&a->cview[i], &b->cview[i])) return 0;
    }
    return 1;
}
int vka_rt_same(const p_set_rt *a, int ha, const p_set_rt *b, int hb) { return rt_same(a, ha, b, hb); }
// ---------- Classic render passes (DM_VK_CLASSIC_RP) ----------
// The game's passes as VkRenderPass objects begun with an imageless VkFramebuffer instead of dynamic rendering. Qualcomm's driver (Adreno 740, 512.863) spends 13 us of
// CPU in a vkCmdBeginRendering + vkCmdEndRendering pair at the least and ~40 us in Donkey Kong Bananza's level (a quarter of the encoder thread, with ~110 passes a frame);
// a render pass with an imageless framebuffer takes ~1.5 us (a Vulkan micro-benchmark on the same device). Render passes and framebuffers are made once per shape and kept (by targets' formats,
// loads and clears; by each attachment's image flags, usage, size and view formats); every attachment stays in GENERAL as before. Pipelines are made against a render
// pass of the same formats (vka_rp_compat: Vulkan's compatibility ignores loads and clears); graphics pipeline libraries take the same render pass (vka_pso.c gpl_link). Restart only
int vka_classic_rp(void) {   // decided once, after the device is made (V.imageless): pipelines and passes must agree for the whole run
    static int on = -1;
    if (on < 0 && V.dev) { const char *e = getenv("DM_VK_CLASSIC_RP"); int want = e && atoi(e) != 0; on = want && V.imageless;
        if (on) VLOG("classic render passes (DM_VK_CLASSIC_RP)"); else if (want) VRED("classic render passes (DM_VK_CLASSIC_RP) need imagelessFramebuffer, which this device lacks: dynamic rendering"); }
    return on > 0;
}
typedef struct { VkFormat cf[8]; uint32_t n; VkFormat ds; uint32_t d, s, samples, clear; } rpkey;   // clear: bit i colour i, bit 8 depth, bit 9 stencil
_Static_assert(sizeof(rpkey) <= VKRL_KEYMAX, "rpkey fits the render pass list's key");
// Every shape's render pass is kept for the run (the pipelines made against it hold no reference, but each pass begun with it does until its fence): the list grows, so a
// shape past any cap never makes a new VkRenderPass per pass (the 256-entry array this was did, and leaked one at each). Passes and pipelines take separate objects of
// the same shape (vka_rplist.h: use VKRL_PASS or VKRL_PIPE), so a render pass the driver was given in a pipeline create it refused is never begun; DM_VK_RP_SHARED=1
// (read once) gives pipelines the passes' objects, as before 2026-11-21 (the A/B for Qualcomm's crash in vkCmdBeginRenderPass after refused pipelines)
static vkrl g_rpl; static pthread_mutex_t g_rpmu = PTHREAD_MUTEX_INITIALIZER;
static VkRenderPass rp_obtain(const rpkey *k, int use) {
    pthread_mutex_lock(&g_rpmu);
    VkRenderPass have = (VkRenderPass)vkrl_find(&g_rpl, use, k, sizeof *k);
    if (have) { pthread_mutex_unlock(&g_rpmu); return have; }
    VkAttachmentDescription at[9]; VkAttachmentReference cr[8], dr; uint32_t na = 0;
    VkSampleCountFlagBits sc = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
    for (uint32_t i = 0; i < k->n; i++) {
        if (k->cf[i] == VK_FORMAT_UNDEFINED) { cr[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL}; continue; }
        at[na] = (VkAttachmentDescription){0, k->cf[i], sc, k->clear >> i & 1 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                           VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        cr[i] = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_GENERAL};
    }
    if (k->ds) {
        at[na] = (VkAttachmentDescription){0, k->ds, sc, k->d && (k->clear >> 8 & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                           k->s && (k->clear >> 9 & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        dr = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_GENERAL};
    }
    VkSubpassDescription sd = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, k->n, cr, NULL, k->ds ? &dr : NULL, 0, NULL};
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = na, .pAttachments = at, .subpassCount = 1, .pSubpasses = &sd};
    VkRenderPass r = VK_NULL_HANDLE; VkResult e = vk.vkCreateRenderPass(V.dev, &ci, NULL, &r);
    if (e) { VRED_ONCE("vkCreateRenderPass %d", e); r = VK_NULL_HANDLE; }
    else {
        if (!vkrl_add(&g_rpl, use, k, sizeof *k, (uint64_t)r)) VRED_ONCE("render pass list: out of memory");
        if ((g_rpl.n & (g_rpl.n - 1)) == 0 && g_rpl.n >= 256) VLOG("classic render passes: %d shapes", g_rpl.n);
    }
    pthread_mutex_unlock(&g_rpmu);
    return r;
}
VkRenderPass vka_rp_compat(const VkFormat *cf, uint32_t n, VkFormat df, VkFormat sf, uint32_t samples) {
    static int shared = -1; if (shared < 0) shared = VKA_ENV("DM_VK_RP_SHARED", 0) != 0;
    rpkey k; memset(&k, 0, sizeof k);
    if (n > 8) n = 8; memcpy(k.cf, cf, n * sizeof *cf); k.n = n; k.ds = df ? df : sf; k.d = df != 0; k.s = sf != 0; k.samples = samples ? samples : 1;
    return rp_obtain(&k, shared ? VKRL_PASS : VKRL_PIPE);
}
// The driver refused a whole graphics pipeline made against rp (vka_pso.c full_pipeline): rp is retired for later pipelines of its shape (vka_rplist.h). One line per
// render pass, the first 16
void vka_rp_refused(VkRenderPass rp, VkResult r) {
    if (!rp) return;
    pthread_mutex_lock(&g_rpmu);
    int first = vkrl_refused(&g_rpl, (uint64_t)rp); vkrl_ent *x = vkrl_of(&g_rpl, (uint64_t)rp); int pipe = x && x->use == VKRL_PIPE; uint32_t nref = g_rpl.refused, nret = g_rpl.retired;
    pthread_mutex_unlock(&g_rpmu);
    static _Atomic int n;
    if (first && atomic_fetch_add(&n, 1) < 16)
        VLOG("classic render passes: a pipeline made against render pass %#llx was refused (%d): %s (%u refusals, %u render passes retired so far)", (unsigned long long)(uint64_t)rp, r,
             pipe ? "that render pass is no longer given to pipelines (passes never begin it)" : "passes begin that render pass (DM_VK_RP_SHARED=1)", nref, nret);
}
// For the crash report (vka_enc.c crash_note, in the signal handler: no lock, read only): what the list knows of a render pass the encoder was beginning
void vka_rp_crash_note(uint64_t rp) {
    const vkrl_ent *x = NULL;
    for (int i = 0; i < g_rpl.n; i++) if (g_rpl.e[i].rp == rp) { x = &g_rpl.e[i]; break; }
    if (!x) { fprintf(stderr, "[dm] fault render pass: %#llx is not in the classic render pass list (%d)\n", (unsigned long long)rp, g_rpl.n); return; }
    const rpkey *k = (const rpkey *)x->key;
    fprintf(stderr, "[dm] fault render pass: %#llx, %s object, %u colour (%d %d %d %d), depth/stencil %d, samples %u, clears %#x; pipelines refused against it %u; in the run %u refused, %u retired\n",
            (unsigned long long)rp, x->use == VKRL_PIPE ? "pipeline" : "pass", k->n, k->cf[0], k->cf[1], k->cf[2], k->cf[3], k->ds, k->samples, k->clear, x->refused, g_rpl.refused, g_rpl.retired);
}
typedef struct { VkImageCreateFlags fl; VkImageUsageFlags u; uint32_t w, h, nl, nvf; VkFormat vf[6]; } fbatt;
typedef struct { VkRenderPass rp; uint32_t w, h, layers, na; fbatt a[9]; } fbkey;
// Imageless framebuffers by shape, kept for the run (they name no image, so an image's end does not end them). An open-addressed table that doubles at half full: with
// classic passes on, every pipeline is made against a VkRenderPass, so a pass that fell back to dynamic rendering for want of a framebuffer would draw with pipelines
// it is not compatible with
typedef struct { fbkey k; VkFramebuffer fb; uint64_t h; int used; } fbent;
static fbent *g_fbc; static uint32_t g_fbcap, g_fbn;
static uint64_t fb_hash(const fbkey *k) { uint64_t h = 1469598103934665603ull; const uint8_t *p = (const uint8_t *)k; for (size_t i = 0; i < sizeof *k; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }
static int fb_grow(void) {
    uint32_t nc = g_fbcap ? 2 * g_fbcap : 1024; fbent *n = calloc(nc, sizeof *n);
    if (!n) return 0;
    for (uint32_t i = 0; i < g_fbcap; i++) if (g_fbc[i].used) { uint32_t j = (uint32_t)g_fbc[i].h & (nc - 1); while (n[j].used) j = (j + 1) & (nc - 1); n[j] = g_fbc[i]; }
    free(g_fbc); g_fbc = n; g_fbcap = nc;
    if (nc > 1024) VLOG("classic render passes: framebuffer table %u entries", nc);
    return 1;
}
static VkFramebuffer fb_obtain(const fbkey *k) {   // (the recording thread only)
    if (2 * (g_fbn + 1) > g_fbcap && !fb_grow()) { VRED_ONCE("framebuffer table: out of memory"); return VK_NULL_HANDLE; }
    uint64_t h = fb_hash(k); uint32_t i = (uint32_t)h & (g_fbcap - 1);
    for (; g_fbc[i].used; i = (i + 1) & (g_fbcap - 1)) if (g_fbc[i].h == h && !memcmp(&g_fbc[i].k, k, sizeof *k)) return g_fbc[i].fb;
    VkFramebufferAttachmentImageInfo ai[9];
    for (uint32_t a = 0; a < k->na; a++) ai[a] = (VkFramebufferAttachmentImageInfo){VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO, NULL, k->a[a].fl, k->a[a].u, k->a[a].w, k->a[a].h, k->a[a].nl, k->a[a].nvf, k->a[a].vf};
    VkFramebufferAttachmentsCreateInfo fa = {VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO, NULL, k->na, ai};
    VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .pNext = &fa, .flags = VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT, .renderPass = k->rp, .attachmentCount = k->na,
                                  .width = k->w, .height = k->h, .layers = k->layers};
    VkFramebuffer fb = VK_NULL_HANDLE; VkResult e = vk.vkCreateFramebuffer(V.dev, &ci, NULL, &fb);
    if (e) { VRED_ONCE("vkCreateFramebuffer %d", e); return VK_NULL_HANDLE; }
    g_fbc[i].k = *k; g_fbc[i].h = h; g_fbc[i].fb = fb; g_fbc[i].used = 1; g_fbn++;
    return fb;
}
static fbatt fb_att(const vka_img *im, uint32_t lv, uint32_t nl, VkFormat view) {
    fbatt a; memset(&a, 0, sizeof a);
    a.fl = im->cflags; a.u = im->usage; if (view != im->f.vk && (a.u & VK_IMAGE_USAGE_STORAGE_BIT)) a.u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;   // (as vka_view restricts an sRGB view)
    a.w = im->w >> lv ? im->w >> lv : 1; a.h = im->h >> lv ? im->h >> lv : 1; a.nl = nl;
    if (im->nvf) { a.nvf = im->nvf; memcpy(a.vf, im->vf, sizeof a.vf); } else { a.nvf = 1; a.vf[0] = view; }
    return a;
}
static void bcrt_flush(void);   // block-compressed render targets (below)
// DM_VK_PARTLOG: the depth state of the draws into a depth target in the part in progress, logged with the part's end (vka_rp_zstats); DM_VK_ZLOG=1 also logs each draw of a
// depth pass of at least DM_VK_ZLOG_MIN (default 4096) pixels a side and each such pass's begin and end (up to DM_VK_ZLOG_LINES lines, default 30000). For the Turnip LRZ hang
// (docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"): Turnip's LRZ is invalidated for the rest of a pass by a depth compare direction change
// and by depth writes with ALWAYS / NOT_EQUAL, and is affected by clears inside the pass, stencil, depth bias and discard
static struct { uint32_t nd, nt, nw, op[8], flips, naw, ns, nb, nrd, ncl, npb, nlc, nbk, nts; } g_zs;
static int g_zdir, g_zlog_pass; static uint32_t g_zlog_n, g_zpart_d;
// DM_VK_RT_LOG=<w>x<h> (diagnostic, live): every render pass whose render area is that size logs its begin (`rt log pass`: targets, load ops, clear values) and each
// draw in it (`rt log draw`: shaders, primitive, counts, indirect, raster / depth / stencil state, colour masks, blend, alpha test, viewport, scissor); draws a render
// condition skips into targets of that size (`rt log draw … skipped by a render condition`, vka_exec.c) and draws that end early (empty scissor, both faces culled). To
// see why a small pass (Ocarina of Time's 213x120 light-volume tiles) leaves its target as cleared. DM_VK_RT_LOG_LINES (live, default 400): lines in a run, only logged ones count
static uint32_t g_rtl_gen = UINT32_MAX, g_rtl_w, g_rtl_h, g_rtl_d; static int g_rtl_pass; static _Atomic int g_rtl_lines;
// DM_VK_RT_LOG=skips or skips@<first frame> samples counted draw failures only.
// Keep the normal pass log mutually exclusive. Changing the start frame rearms the sample.
static unsigned g_rtl_first, g_rtl_epoch;
static int g_rtl_skips;
static void rtl_update(void) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g == g_rtl_gen) return;
    g_rtl_gen = g;
    g_rtl_w = g_rtl_h = 0;
    char b[64], tail;
    unsigned w, h, first = 0;
    int skips = 0;
    if (vka_env_str("DM_VK_RT_LOG", b, sizeof b)) {
        if (sscanf(b, "%ux%u", &w, &h) == 2) { g_rtl_w = w; g_rtl_h = h; }
        else if (!strcmp(b, "skips") || (sscanf(b, "skips@%9u%c", &first, &tail) == 1 && b[6] >= '0' && b[6] <= '9')) skips = 1;
    }
    if (skips && (!g_rtl_skips || first != g_rtl_first)) g_rtl_epoch++;
    g_rtl_skips = skips;
    g_rtl_first = first;
}
static int rtl_size(uint32_t w, uint32_t h) {
    rtl_update();
    return g_rtl_w && w == g_rtl_w && h == g_rtl_h;
}
static int rtl_room(void) { int lim = VKA_ENV("DM_VK_RT_LOG_LINES", 400), n = atomic_load(&g_rtl_lines); while (n < lim) if (atomic_compare_exchange_weak(&g_rtl_lines, &n, n + 1)) return 1; return 0; }
// Replay thread only. Use resolved stages as they stand at the skip site. Zero means
// unavailable, including early exits. Never request a shader just to log its key.
static __attribute__((cold, noinline)) void rtl_counted_skip(unsigned reason, unsigned device, int site, vka_shader *const *sh,
        const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    static const char *const names[] = {"unbound", "absent", "refused", "compiling", "no-pipeline", "bind", "pass", "state", "other"};
    _Static_assert(sizeof names / sizeof *names == VKS_REASONS, "missing draw skip reason");
    // Device failures share the 'other' counter. Keep a small separate sample for each.
    static struct { unsigned epoch, n; struct { uint64_t producer, fs; } pair[4]; } seen[VKS_REASONS + VKS_N];
    if (reason >= VKS_REASONS || device > VKS_N) return;
    unsigned bucket = device == VKS_N ? reason : VKS_REASONS + device;
    typeof(*seen) *s = &seen[bucket];
    if (s->epoch != g_rtl_epoch) { s->epoch = g_rtl_epoch; s->n = 0; }
    if (s->n == 4) return;
    uint64_t frame = vka_frame();
    if (frame < g_rtl_first) return;
    const vka_shader *p = sh ? (sh[7] ? sh[7] : sh[0]) : NULL;
    uint64_t producer = p ? p->key : 0, fs = sh && sh[1] ? sh[1]->key : 0;
    for (unsigned i = 0; i < s->n; i++) if (s->pair[i].producer == producer && s->pair[i].fs == fs) return;
    if (!rtl_room()) return;
    s->pair[s->n++] = (typeof(*s->pair)){ producer, fs };
    const tex_t *t = NULL;
    int slot = -1;
    if (has_rt && rt) {
        for (int i = 0; i < rt->n && i < 8; i++) if (rt->color[i]) { slot = i; t = rt->color[i]; break; }
        if (!t) t = rt->depth;
    }
    char target[96] = "none", box[64] = "none";
    if (t) snprintf(target, sizeof target, "%s slot=%d serial=%llu %ux%u", slot < 0 ? "depth" : "color", slot,
                    (unsigned long long)t->serial, (unsigned)t->d.width, (unsigned)t->d.height);
    if (has_sc && sc) snprintf(box, sizeof box, "%d,%d,%d,%d", sc->x, sc->y, sc->w, sc->h);
    VLOG("rt counted skip frame=%llu reason=%s site=%d draw=%s mode=%s producer=%016llx fs=%016llx target=%s scissor=%s",
         (unsigned long long)frame, device == VKS_N ? names[reason] : vks_name[device], site,
         di ? "indexed" : dw && dw->prim == NVN_PRIM_MESH ? "mesh" : "plain",
         (dw ? dw->mdi_cnt : di && di->mdi_cnt) ? "multi" : (dw ? dw->ind : di && di->ind) ? "indirect" : "direct",
         (unsigned long long)producer, (unsigned long long)fs, target, box);
}
static uint64_t key_of(const prog_t *p, int st) { vka_progsh ps; return p && vka_prog_shaders(p, &ps) && ps.sh[st] ? ps.sh[st]->key : 0; }   // DM_VK_RT_LOG
static void grid_unbound_skip(const p_set_rt *rt, const vka_dstate *d, const char *why) {
    for (int i = 0; i < rt->n && i < 8; i++) {
        const tex_t *t = rt->color[i];
        if (!t || (t->d.format!=0xd) || !vka_grid_desc(t->d.width, t->d.height, t->d.format, t->d.levels)) continue;
        char ctx[160];
        if (!vka_grid_paint_context(ctx, sizeof ctx, 1)) return;
        const view_t *v = rt->has_cview[i] ? &rt->cview[i] : NULL;
        VLOG("%s op=skip tex=%llu mem=%p fmt=%#x w=%u c=%d lv=%u layer=%u prog=%p channels=%x why=%s",
             ctx, (unsigned long long)t->serial, (void *)t->mem, t->d.format, t->d.width, i,
             (unsigned)(v && v->set_levels ? v->base_level : 0), (unsigned)(v && v->set_layers ? v->min_layer : 0),
             (void *)d->bst[1], (unsigned)(d->chmask.mask >> (4 * i)) & 15u, why);
    }
}
// A draw the replay does not record into a DM_VK_RT_LOG pass: why, with the bound programs' keys (vka_exec.c for render conditions)
void vka_rtlog_skip(const p_set_rt *rt, int has_rt, const vka_dstate *d, const char *why) {
    if (!has_rt || !rt) return;
    if (vka_grid_enabled) grid_unbound_skip(rt, d, why);
    const tex_t *t = rt->n > 0 && rt->color[0] ? rt->color[0] : rt->depth; if (!t) return;
    if (!rtl_size(t->d.width, t->d.height) || !rtl_room()) return;
    uint64_t vka_frame(void);
    VLOG("rt log draw: frame %llu into %ux%u (colour 0 serial %llu): vertex %016llx mesh %016llx fragment %016llx %s", (unsigned long long)vka_frame(), t->d.width, t->d.height,
         (unsigned long long)t->serial, (unsigned long long)key_of(d->bst[0], 0), (unsigned long long)key_of(d->bst[7], 7), (unsigned long long)key_of(d->bst[1], 1), why);
}
static int zlog_room(void) { static int lim = -1; if (lim < 0) lim = VKA_ENV("DM_VK_ZLOG_LINES", 30000); return g_zlog_n < (uint32_t)lim && (g_zlog_n++, 1); }
void vka_rp_zstats(char *b, size_t n) {
    size_t k = (size_t)snprintf(b, n, "; depth draws %u: test %u write %u ops", g_zs.nd, g_zs.nt, g_zs.nw);
    for (int i = 0; i < 8 && k < n; i++) if (g_zs.op[i]) k += (size_t)snprintf(b + k, n - k, " %d:%u", i, g_zs.op[i]);
    if (k < n) snprintf(b + k, n - k, ", direction flips %u, writes with ALWAYS/NOT_EQUAL %u, stencil %u, bias %u, discard %u, clears in a pass %u, passes begun %u (%u with a depth clear), game barriers kept %u, timestamps in a pass %u",
                        g_zs.flips, g_zs.naw, g_zs.ns, g_zs.nb, g_zs.nrd, g_zs.ncl, g_zs.npb, g_zs.nlc, g_zs.nbk, g_zs.nts);
    memset(&g_zs, 0, sizeof g_zs); g_zpart_d = 0;
}
void vka_rp_note_ts(void) { if (R.on && R.df) g_zs.nts++; if (g_zlog_pass && zlog_room()) VLOG("zlog timestamp inside pass %llu", (unsigned long long)vka_n_rp); }
// Game barriers (OP_BARRIER) that came with a pass open: taken inside it (DM_VK_BAR_KEEP), ended it at once, ended it later at a draw that needed it (bar_hazard)
static uint64_t g_bar_in, g_bar_kept, g_bar_late;
// Why a draw ended the pass it could have gone on in: after a game barrier it writes memory / reads the texture pool / samples a target; it samples depth after another
// SetRenderTargets of the same targets / writes depth a draw of the pass sampled; and depth writes kept inside the pass (DM_VK_DREAD_KEEP)
enum { PW_WRITES, PW_POOL, PW_TARGET, PW_DSAMPLE, PW_DWRITE, PW_DKEPT, PW_N };
static uint64_t g_pw[PW_N];
int vka_rp_on(void) { return R.on; }
// For a tile renderer the stored attachments are complete at pass end. Keep the last
// draw's shader pair alongside the number of draw commands in this pass.
static uint32_t crash_draws;
static uint64_t crash_shader, crash_pixel;
static const char *crash_kind;
static void crash_dispatch(const char *kind, uint64_t key) {
    if (atomic_load_explicit(&vka_crash_active, memory_order_relaxed)) vka_crash_mark(kind, 0, 0, key, 0);
}


static struct iw_batch *g_iw; static void ind_watch_copy(void);   // DM_VK_IND_PEEK=5: the pass's indirect draws (ind_watch)
enum { ZCLEAR_MIN_PIXELS = 1 << 20, ZCLEAR_MAX_DRAWS = 128 };   // DM_VK_ZCLEAR_DRAW: a smaller clear is not worth it; more draws would lose more to the missing early depth rejection
// ponytail: 128 is as far as it is measured (Adreno 740, 3072x3072: 0.3 ms less at 60 to 119 draws alike); raise it when a heavier pass is measured
void vka_rp_end(void) {
    vka_rcg_pass_end();   // conditional rendering begun in the pass ends in it, before anything else is recorded (vka_exec.c Render conditions on the GPU)
    if (PC.n) pc_flush();
    if (!R.on) return;
    if (g_zlog_pass && zlog_room()) VLOG("zlog pass %llu end", (unsigned long long)vka_n_rp);
    g_zlog_pass = 0;
    vka_oq_pass_end();   // an occlusion query active in the pass ends inside it
    if (R.classic) vk.vkCmdEndRenderPass(g_cb); else vk.vkCmdEndRendering(g_cb);
    vka_rcg_results();   // its occlusion queries' results, for conditions later in this submission: the barrier below orders the copy too
    vka_barrier(g_cb);   // the pass's writes before whatever reads them next (copies, the present, the next pass's samples)
    if (atomic_load_explicit(&vka_crash_active, memory_order_relaxed) && crash_draws) {
        vka_crash_mark(crash_kind, vka_n_rp, crash_draws, crash_shader, crash_pixel);
        crash_draws = 0;
    }
    if (g_iw) ind_watch_copy();
    vka_xp_ts(g_cb, 1);
    for (unsigned slots = R.block_mask; slots; slots &= slots - 1) {
        int i = __builtin_ctz(slots);
        struct block_target *t = &block_rt[i];
        if (t->n < 0) vka_block_store(g_cb, t->im, t->lv, t->l0, R.layers, R.area);
        for (int j = 0; j < t->n; j++) vka_block_store(g_cb, t->im, t->lv, t->l0, R.layers, t->rects[j]);
        vka_block_unref(t->im);
    }
    bcrt_flush();        // block-compressed targets drawn through shadows: their blocks back (bcrt_attach)
    ub_flush();          // inline uniform updates deferred during the pass: copied into placed guest RAM
    R.on = 0; vka_tex_feedback(NULL, NULL, 0);
    vka_crumb(g_cb, CR_PASS_END, (uint64_t)R.area.extent.width << 32 | R.area.extent.height);   // DM_VK_CRUMBS=2
    if (vka_nan_on()) vka_nan_pass(g_cb, R.cim, R.clv, R.cl0, R.nci);
}
static void rt_peek(const char *what, int i, const tex_t *t, const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl);   // DM_VK_TEX_PEEK
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl);
// Block-compressed textures as render targets. A GPU block encoder (agl's BC4 encoder; Ocarina of Time fills a 64x64x64 BC4 volume one depth plane a pass) draws into
// a BC texture through a view in an uncompressed format of the block's size (RGBA16UI for BC4's 8-byte blocks), one texel per 4x4 block: on the Switch the view's texels are
// the texture's blocks. Vulkan attaches no compressed image, so such a pass draws into an uncompressed shadow of blocks x blocks in the view's format (a texture of the
// replay's own, one per format, size and layer count), filled from the texture's level (or its layers, or a 3D texture's depth planes) by a copy before the pass and copied
// back after it (vkCmdCopyImage between size-compatible formats: a texel of one is a block of the other). Only levels whose size is a whole number of blocks; others are
// not drawn into, as before, logged. DM_VK_BC_RT=0: none (the earlier behaviour)
static int bc_fmt(const vka_fmt *f) { return f->bw > 1 || f->bh > 1; }   // (vka_tex.c compressed)
static struct { int fmt; uint32_t w, h, nl; tex_t t; } g_bcsh[16]; static int g_nbcsh;   // (the recording thread only)
static vka_img *bcrt_shadow(int fmt, uint32_t w, uint32_t h, uint32_t nl) {
    int k = 0; while (k < g_nbcsh && !(g_bcsh[k].fmt == fmt && g_bcsh[k].w == w && g_bcsh[k].h == h && g_bcsh[k].nl == nl)) k++;
    if (k == g_nbcsh) {
        if (k == 16) { VRED_ONCE("block-compressed render targets: more than 16 shadow shapes: the rest are not drawn into"); return NULL; }
        tex_t *t = &g_bcsh[k].t; memset(t, 0, sizeof *t);
        t->d.target = nl > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D; t->d.format = (uint32_t)fmt; t->d.width = w; t->d.height = h; t->d.depth = nl; t->d.levels = 1;
        nvn_tex_layout(&t->d, &t->L); t->serial = nvn_new_serial();
        g_bcsh[k].fmt = fmt; g_bcsh[k].w = w; g_bcsh[k].h = h; g_bcsh[k].nl = nl; g_nbcsh++;
        VLOGQ(draw, "block-compressed render target: a shadow of %ux%u x%u in NVN format %#x (serial %llu)", w, h, nl, (unsigned)fmt, (unsigned long long)t->serial);
    }
    return vka_tex_get(&g_bcsh[k].t, g_cb);   // (looked up each time: the image may have been let go and made again)
}
static VkImageCopy bcrt_region(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, uint32_t bw, uint32_t bh, int back) {
    int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    VkImageSubresourceLayers bc = {VK_IMAGE_ASPECT_COLOR_BIT, lv, is3d ? 0 : l0, is3d ? 1 : nl}, sh = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, nl};
    VkOffset3D bo = {0, 0, is3d ? (int32_t)l0 : 0}, so = {0, 0, 0};
    // The extent is in the source's texels: the compressed level's size copying in, the shadow's blocks copying back; a 3D texture's depth planes are the shadow's layers
    VkExtent3D ex = back ? (VkExtent3D){bw, bh, is3d ? nl : 1} : (VkExtent3D){bw * 4, bh * 4, is3d ? nl : 1};
    return back ? (VkImageCopy){sh, so, bc, bo, ex} : (VkImageCopy){bc, bo, sh, so, ex};
}
// The shadow's view for colour target i of a pass, or VK_NULL_HANDLE (not this case, or it cannot: logged); *f the view's format, *shp the shadow
static VkImageView bcrt_attach(const p_set_rt *rt, int i, vka_img *im, const vka_fmt *f, uint32_t *w, uint32_t *h, uint32_t *nlo, vka_img **shp) {
    if (!VKA_ENV("DM_VK_BC_RT", 1) || !(rt->has_cview[i] && rt->cview[i].set_format) || !bc_fmt(&im->f) || f->kind >= 3 || bc_fmt(f) || f->bpb != im->f.bpb) return VK_NULL_HANDLE;
    uint32_t lv, l0, nl; rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
    if (lv >= im->levels || !nl || R.nbc == 8) return VK_NULL_HANDLE;
    uint32_t mw = im->w >> lv ? im->w >> lv : 1, mh = im->h >> lv ? im->h >> lv : 1;
    if (mw % im->f.bw || mh % im->f.bh) { VRED_ONCE("block-compressed render target %ux%u (level %u) is not a whole number of blocks: not drawn into", mw, mh, lv); return VK_NULL_HANDLE; }
    uint32_t bw = mw / im->f.bw, bh = mh / im->f.bh;
    vka_img *sh = bcrt_shadow(rt->cview[i].format, bw, bh, nl);
    if (!sh || !(sh->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) { VRED_ONCE("block-compressed render target: no shadow image of NVN format %#x: not drawn into", rt->cview[i].format); return VK_NULL_HANDLE; }
    vka_tex_own(im, g_cb); vka_tex_own(sh, g_cb);
    VkImageView v = vka_view(sh, f->view, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, nl, NULL);
    if (!v) return VK_NULL_HANDLE;
    VkImageCopy rc = bcrt_region(im, lv, l0, nl, bw, bh, 0);   // what the texture holds, for a pass that loads it or covers only part of it
    vka_img_read(im);
    vka_barrier(g_cb); vk.vkCmdCopyImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sh->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rc); vka_barrier(g_cb);
    R.bc[R.nbc].im = im; R.bc[R.nbc].sh = sh; R.bc[R.nbc].lv = lv; R.bc[R.nbc].l0 = l0; R.bc[R.nbc].nl = nl; R.bc[R.nbc].bw = bw; R.bc[R.nbc++].bh = bh;
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOGQ(draw, "block-compressed render target: texture serial %llu (NVN format %#x, %ux%u level %u, layers or planes %u+%u) drawn through a %ux%u shadow in NVN format %#x",
        (unsigned long long)im->serial, im->d.format, mw, mh, lv, l0, nl, bw, bh, rt->cview[i].format);
    *w = bw; *h = bh; *nlo = nl; *shp = sh;
    return v;
}
static void bcrt_flush(void) {   // the shadows' blocks into their textures (after the pass's barrier)
    if (!R.nbc) return;
    for (int k = 0; k < R.nbc; k++) {
        VkImageCopy rc = bcrt_region(R.bc[k].im, R.bc[k].lv, R.bc[k].l0, R.bc[k].nl, R.bc[k].bw, R.bc[k].bh, 1);
        vk.vkCmdCopyImage(g_cb, R.bc[k].sh->img, VK_IMAGE_LAYOUT_GENERAL, R.bc[k].im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
        vka_img_written(R.bc[k].im, VKA_SUP_COPY);
    }
    R.nbc = 0; vka_barrier(g_cb);
}
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl) {
    *lv = has_v && v->set_levels ? v->base_level : 0;
    *l0 = has_v && v->set_layers ? v->min_layer : 0;
    if (!vka_img_lv(im, lv)) { *lv = im->levels; *nl = 0; return; }   // a level the image leaves out (a sparse texture's unmapped levels)
    uint32_t all = vka_img_slices(im, *lv);
    *nl = has_v && v->set_layers && v->nlayers ? v->nlayers : all - (*l0 < all ? *l0 : 0);
    if (*l0 + *nl > all) *nl = *l0 < all ? all - *l0 : 0;
}
// Whether a draw's scissor fits inside a narrowed renderArea (R.area_cut): a draw outside it ends the pass so the next one opens over its own area
static p_set_rt g_miss_rt; static int g_miss_n;   // draws that did not fit a narrowed area, over the same targets: from the 2nd, those targets keep the full area for the rest of the submission (each of the ink map's ~600 occlusion queries has its own scissor, so narrowing again would end the pass for every one); a miss on another 16M-pixel target replaces the record
static void rp_miss_reset(void) { g_miss_n = 0; }   // a new submission starts the count again (a later pass on those targets may narrow once more)
static int rp_area_fits(const p_scissor *sc, int has_sc, const vka_dstate *d, const p_set_rt *rt, int has_rt) {
    if (!R.area_cut || d->rast_discard) return 1;
    if (!has_sc || d->vp_many) return 0;
    int64_t x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
    if (x1 > R.full_w) x1 = R.full_w; if (y1 > R.full_h) y1 = R.full_h;
    if (x1 <= (int64_t)R.area.extent.width && y1 <= (int64_t)R.area.extent.height) return 1;
    if (rt && has_rt) { if (g_miss_n && rt_same(rt, 1, &g_miss_rt, 1)) g_miss_n++; else { g_miss_rt = *rt; g_miss_n = 1; } }
    return 0;
}
// Whether the pass's draws may be skipped while their pipeline is made in the background (DM_VK_PSO_ASYNC, vka_pso.c vka_pso_redrawn): only when the game drew every one of
// its targets in one of the two frames before (each frame's targets, and those it draws every other frame). A target it draws once and keeps (Unreal Engine 5's colour
// grading table, a 32x32x32 volume CombineLUTs fills when the post-process settings change) lost that draw for good: the tonemapper read zeros and Orbitals' menus were
// black. Such a pass waits for its pipeline, as without DM_VK_PSO_ASYNC. Called after each attachment's vka_img_written: wr_prev is the frame of its write before this one
static void pass_redrawn(vka_img *const *im, int n) {
    uint64_t vka_frame(void);
    uint64_t f = vka_frame(); int ok = 1;
    vka_pso_kept_im = NULL;
    for (int i = 0; i < n && ok; i++) if (!(ok = im[i] && im[i]->wr_prev && f - im[i]->wr_prev <= 2)) vka_pso_kept_im = im[i];
    vka_pso_redrawn = ok;
}
static unsigned adv_mask(const blend_st *b);
static int uses_src1(const blend_st *b);
// A tile store from an unwritten slot can overwrite a draw to the same view.
// Keep the original locations of all possible writers. A group with no writer
// keeps one attachment for clears. Each group takes at least two of eight slots.
static unsigned rp_detached(const vka_dstate *d, const vka_shader *fs) {
    unsigned drop = 0;
    for (int g = 0; g < R.nrepeated; g++) {
        unsigned group = R.repeated[g], writers = 0;
        // With dual-source blending, output 1 can feed slot 0. Keep that pair intact.
        if ((group & 3) && V.dual_src && (d->color.blend_en & 1) && uses_src1(&d->blend[0])) continue;
        if (fs && !d->rast_discard) for (unsigned m = group & fs->e->fout_mask; m; m &= m - 1) {
            unsigned i = __builtin_ctz(m);
            unsigned mask = (d->chmask.mask >> (4 * i)) & fs->fcomp[i] & 0xf;
            if (!R.ckind[i] && (d->color.blend_en & (1u << i))) mask &= adv_mask(&d->blend[i]);
            if (mask) writers |= 1u << i;
        }
        drop |= writers ? group & ~writers : group & (group - 1);
    }
    return drop;
}
static int rp_clear_slot(int ci) {
    if (ci >= 0 && ci < 8 && (R.detached & (1u << ci)))
        for (int g = 0; g < R.nrepeated; g++) if (R.repeated[g] & (1u << ci))
            return __builtin_ctz(R.repeated[g] & ~R.detached);
    return ci;
}
// Opens the pass over the bound targets: 0 = it cannot (no target can be an attachment), logged; -1 = no pass needed: the draw has no target and no other effect
static int draw_idle(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d);
#include "vka_ratelog.inc"
static int rp_begin(const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const vka_dstate *d, int capture, vka_shader *const sh[VKA_NSTAGE]) {
    if (R.on) {
        if ((!g_pass_keep || (rt_same(rt, has_rt, &R.rt, R.has_rt) && rp_area_fits(sc, has_sc, d, rt, has_rt))) &&
            (!R.nrepeated || R.detached == rp_detached(d, sh[1]))) return 1;
        vka_rp_end();
    }
    if (vka_ind_split()) { void vka_part_split(void); vka_part_split(); }   // DM_VK_IND_PEEK=4: the work before this pass in a part of its own (ind_peek)
    if (d->shading.tex) rate_log(d, rt, has_rt);
    if (PC.n && !rt_same(rt, has_rt, &PC.rt, 1)) pc_flush();                             // clears of other targets: done before
    VkRenderingAttachmentInfo ca[8], da = {0}, sa; uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = UINT32_MAX, samples = 0;
    vka_img *fb_im[9]; uint32_t fb_lv[9]; int nfb = 0;   // the attachments' images and levels (vka_tex_feedback)
    vka_img **s_im = R.target; uint32_t s_lv[9] = {0}, s_nl[9] = {0};   // per colour slot and the depth / stencil target (8): for a classic pass's framebuffer
    memset(&R, 0, sizeof R);
    if (has_rt) R.rt = *rt; R.has_rt = has_rt;
    int n = has_rt ? (rt->n < 8 ? rt->n : 8) : 0;
    for (int i = 0; i < n; i++) {   // targets drawn through another format: all remade before any slot's view is made (two slots can share an image)
        vka_fmt f; vka_img *im;
        if (rt->color[i] && rt->has_cview[i] && rt->cview[i].set_format && vka_fmt_of(rt->cview[i].format, &f) && f.kind < 3 && (im = vka_tex_get(rt->color[i], g_cb)) && (im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) vka_img_view_format(im, f.view, g_cb);
    }
    for (int i = 0; i < n; i++) {
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        R.cf[i] = VK_FORMAT_UNDEFINED;
        const tex_t *t = rt->color[i]; if (!t) continue;
        vka_img *im = vka_tex_get(t, g_cb); vka_fmt f;
        if (!im || !vka_fmt_of(rt->has_cview[i] && rt->cview[i].set_format ? rt->cview[i].format : t->d.format, &f)) continue;
        if (!(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || f.kind >= 3) {
            uint32_t bw, bh, bnl; vka_img *sh = NULL; VkImageView bv = f.kind < 3 ? bcrt_attach(rt, i, im, &f, &bw, &bh, &bnl, &sh) : VK_NULL_HANDLE;
            if (bv) {   // a block-compressed texture drawn into through an uncompressed view: its shadow (bcrt_attach)
                ca[i].imageView = bv; R.cf[i] = f.view; R.ckind[i] = f.kind; samples = 1; fb_im[nfb] = sh; fb_lv[nfb++] = 0; s_im[i] = sh; s_lv[i] = 0; s_nl[i] = bnl;
                R.cnl[i] = bnl; R.cext[i] = (VkExtent2D){bw, bh};
                if (bw < w) w = bw; if (bh < h) h = bh; if (bnl < layers) layers = bnl;
                rt_peek("compressed colour", i, t, im, R.bc[R.nbc - 1].lv, R.bc[R.nbc - 1].l0, bnl);
                continue;
            }
            VRED_ONCE("colour target %d (format %#x) cannot be a Vulkan colour attachment: not drawn into", i, t->d.format); rt_peek("refused colour", i, t, im, 0, 0, 0); continue; }
        if (im->depth > 1 && !(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) continue;   // its slices are drawn into through 2D-array views (img_create)
        uint32_t lv, l0, nl; rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
        if (lv >= im->levels || !nl) continue;
        if (samples && im->samples != samples) { VRED_ONCE("colour targets of different sample counts"); continue; }
        vka_tex_own(im, g_cb);   // (a zero-shared image gets memory of its own before it is drawn into: no pass is open here)
        VkImageView v = vka_view(im, f.view, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, l0, nl, NULL);
        if (!v) continue;
        ca[i].imageView = v; R.cf[i] = f.view; R.ckind[i] = f.kind; samples = im->samples; fb_im[nfb] = im; fb_lv[nfb++] = lv; s_im[i] = im; s_lv[i] = lv; s_nl[i] = nl;
        R.cim[R.nci] = im; R.clv[R.nci] = lv; R.cl0[R.nci++] = l0;
        if (im->block_writer) {
            R.block_mask |= 1u << i;
            block_rt[i].im = vka_tex_ref(im); block_rt[i].lv = lv; block_rt[i].l0 = l0; block_rt[i].n = 0;
        }
        if (!im->block_wrote && im->pool && im->f.bw == 1 && (im->f.bpb == 8 || im->f.bpb == 16) && !vka_nvn2()) { R.block_new |= 1u << i; block_rt[i].im = im; }
        rt_peek("colour", i, t, im, lv, l0, nl);
        uint32_t lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1;
        R.cnl[i] = nl; R.cext[i] = (VkExtent2D){lw, lh};
        if (lw < w) w = lw; if (lh < h) h = lh; if (nl < layers) layers = nl;
        if (im->mip_pgen && t->serial > im->serial && t->serial > im->mip_serial) vka_mip_target(im, t, g_cb);
        vka_img_written(im, VKA_SUP_BIND);
        if (!im->gpu_first || (im->mip_pgen && im->gpu_last != vka_rp_fence())) R.undrawn |= 1u << i;
    }
    R.ncolor = (uint32_t)n;
    unsigned grouped = 0;
    for (int i = 0; i < n; i++) if (ca[i].imageView) {
        R.amask |= 1u << i;
        if (R.ckind[i] == 1) R.umask |= 1u << i;
        if (grouped & (1u << i)) continue;
        unsigned group = 1u << i;
        for (int j = i + 1; j < n; j++) if (ca[j].imageView == ca[i].imageView) group |= 1u << j;
        if (group != (1u << i)) R.repeated[R.nrepeated++] = group;
        grouped |= group;
    }
    if (R.nrepeated) {
        R.detached = rp_detached(d, sh[1]);
        for (unsigned m = R.detached; m; m &= m - 1) {
            unsigned i = __builtin_ctz(m);
            ca[i].imageView = VK_NULL_HANDLE;
            R.cf[i] = VK_FORMAT_UNDEFINED;
        }
    }
    VkRenderingAttachmentInfo *dp = NULL, *sp = NULL; uint32_t z_l0 = 0;
    if (has_rt && rt->depth) {
        vka_img *im = vka_tex_get(rt->depth, g_cb);
        if (im && im->f.kind >= 3 && (im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) && (!samples || im->samples == samples)) {
            uint32_t lv, l0, nl; rt_range(im, &rt->dview, rt->has_dview, &lv, &l0, &nl);
            if (lv < im->levels && nl) vka_tex_own(im, g_cb);
            VkImageView v = lv < im->levels && nl ? vka_view(im, im->f.vk, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l0, nl, NULL) : VK_NULL_HANDLE;
            if (v) {
                da = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
                if (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { dp = &da; R.df = im->f.vk; }
                if (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) { sp = &da; R.sf = im->f.vk; }
                samples = im->samples; fb_im[nfb] = im; fb_lv[nfb++] = lv; s_im[8] = im; s_lv[8] = lv; s_nl[8] = nl; z_l0 = l0;
                uint32_t lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1;
                R.dnl = nl; R.dext = (VkExtent2D){lw, lh};
                R.half = im->half && nfb == 1;
                if (im->half && nfb > 1) VRED_ONCE("a half-size shadow map (serial %llu) drawn together with a colour target: part of it is left out", (unsigned long long)im->serial);
                rt_peek("depth", 0, rt->depth, im, lv, l0, nl);
                if (lw < w) w = lw; if (lh < h) h = lh; if (nl < layers) layers = nl;
                vka_img_written(im, VKA_SUP_BIND);
                if (!im->gpu_first || (im->mip_pgen && im->gpu_last != vka_rp_fence())) R.undrawn |= 1u << 8;
            }
        } else if (im) VRED_ONCE("depth target (format %#x) cannot be a Vulkan depth attachment: drawn without depth", rt->depth->d.format);
    }
    pass_redrawn(fb_im, nfb);
    if (capture) {
        w = h = layers = 1;
        if (vka_tf_geometry_active()) vka_pso_redrawn = 0;  // the saved draw needs these records even on a pipeline miss
    }
    else if (w == UINT32_MAX) {   // no attachment at all (rasterizer discard, or targets Vulkan cannot take): the viewport's size, for side effects
        if (!d->vp_mask) { VRED_ONCE("a draw with no render target and no viewport: skipped"); return 0; }
        // A sparse texture's unmapped level is no target here and drops what the console draws into it: a pass of the viewport's size (6144x6144 for a virtual shadow map)
        // would shade every pixel for nothing (DM_VK_IDLE_SKIP)
        if (VKA_ENV("DM_VK_IDLE_SKIP", 1) && draw_idle(sh, d)) {
            static int told; if (!told++) VLOG("a draw with no target and no other effect: left out (DM_VK_IDLE_SKIP), %gx%g", fabsf(d->vp[0][2]), fabsf(d->vp[0][3]));
            return -1;
        }
        w = (uint32_t)fabsf(d->vp[0][2]); h = (uint32_t)fabsf(d->vp[0][3]); if (!w) w = 1; if (!h) h = 1; layers = 1;
    }
    R.full_w = w; R.full_h = h; R.area_cut = 0;
    uint32_t aw = w, ah = h;
    // Passes on very large targets (>= 16M pixels: Splatoon Raiders' 6400x6400 ink map) that load the attachments (no pending clears) and draw inside a scissor covering at most
    // half the target area bound their renderArea to the scissor's far corner (DM_VK_RP_AREA, default 1); a later draw or clear outside that area ends the pass
    if (VKA_ENV("DM_VK_RP_AREA", 1) && !R.half && (uint64_t)w * h >= (16ull << 20) && !(g_miss_n >= 2 && has_rt && rt_same(rt, 1, &g_miss_rt, 1)) && !PC.n && has_sc && !d->rast_discard && !d->vp_many) {
        int64_t x0 = sc->x < 0 ? 0 : sc->x, y0 = sc->y < 0 ? 0 : sc->y, x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
        if (x1 > w) x1 = w; if (y1 > h) y1 = h;
        if (x1 > x0 && y1 > y0 && (uint64_t)x1 * y1 * 2 <= (uint64_t)w * h && ((uint32_t)x1 < w || (uint32_t)y1 < h)) {
            aw = (uint32_t)x1; ah = (uint32_t)y1; R.area_cut = 1;
        }
    }
    R.area = (VkRect2D){{0, 0}, {aw, ah}}; R.layers = layers; R.samples = samples ? samples : 1;
    // The pending clears of these targets (PC): loadOp CLEAR when one covers its attachment and the attachment is the render area, else vkCmdClearAttachments once the pass
    // begins when the rectangle is inside the render area and the attachment has the pass's layers, else outside before it begins
    int nlate = 0; vka_pclear *late[NPC];
    sa = da;
    for (int k = 0; k < PC.n; k++) {
        vka_pclear *c = &PC.c[k]; int ci = rp_clear_slot(c->ci);
        c->ci = ci;
        int att = ci >= 0 ? ci < n && ca[ci].imageView && R.cnl[ci] == layers && R.cnl[ci] == c->nl
                          : R.dnl == layers && R.dnl == c->nl && (!(c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) || dp) && (!(c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) || sp);
        VkExtent2D e = ci >= 0 ? (ci < 8 ? R.cext[ci] : (VkExtent2D){0, 0}) : R.dext;
        int whole = att && !c->rc.offset.x && !c->rc.offset.y && c->rc.extent.width == w && c->rc.extent.height == h && e.width == w && e.height == h;
        int inarea = att && (uint32_t)c->rc.offset.x + c->rc.extent.width <= w && (uint32_t)c->rc.offset.y + c->rc.extent.height <= h;
        if (inarea && ci >= 0 && (R.block_mask & (1u << ci))) block_dirty(ci, c->rc);
        if (inarea && ci >= 0) block_mark(ci);
        if (whole && !nlate) {   // (after a late one it would come first: late too)
            if (ci >= 0) { ca[ci].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ca[ci].clearValue = c->in; }
            else { if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue.depthStencil.depth = c->in.depthStencil.depth; }
                   if (c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue.depthStencil.stencil = c->in.depthStencil.stencil; } }
        } else if (inarea) late[nlate++] = c;
        else vka_clear_outside(c);
    }
    // Turnip draws a light pass straight to memory and clears its attachments with the 2D engine first, which costs more than the draws on a large shadow map.
    // A pass over one depth layer alone, with fewer than ZCLEAR_MAX_DRAWS draws the last time, takes its clear as a draw instead (DM_VK_ZCLEAR_DRAW, the default on
    // Turnip). A wrong guess only costs time.
    // 2: every such pass, for picture checks
    VkClearAttachment zclear = {0};
    int zmode = VKA_ENV("DM_VK_ZCLEAR_DRAW", V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
    R.zdraws = 0; R.zlayer = dp && !sp && nfb == 1 && layers == 1 && R.dnl == 1 && (uint64_t)w * h >= ZCLEAR_MIN_PIXELS && zmode > 0 ? 1u << (z_l0 & 31) : 0;
    if (R.zlayer && ((s_im[8]->zfew & R.zlayer) || zmode == 2) && da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && !vka_classic_rp()) {
        zclear = (VkClearAttachment){VK_IMAGE_ASPECT_DEPTH_BIT, 0, da.clearValue}; da.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        static int told; if (!told++) VLOG("a depth pass of few draws cleared by a draw (DM_VK_ZCLEAR_DRAW), %ux%u", w, h);
    }
    if (sp) sp = &sa;
    if ((dp || sp) && VKA_ENV("DM_VK_LRZ_TOUCH", 0)) vka_lrz_touch(g_cb, s_im[8], dp && da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);   // Adreno LRZ (vka_tex.c), outside the pass
    #undef INAREA
    #undef WHOLE
    vka_tex_feedback(fb_im, fb_lv, nfb);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = R.area, .layerCount = layers, .colorAttachmentCount = (uint32_t)n, .pColorAttachments = ca,
                          .pDepthAttachment = dp, .pStencilAttachment = sp};
    if (vka_gp_active) {   // DM_VK_GPUPROF: what the pass is, for the step it ends
        char b[96]; size_t bn = (size_t)snprintf(b, sizeof b, "%ux%ux%u", w, h, layers);
        for (int i = 0; i < n && bn < sizeof b; i++) if (ca[i].imageView) bn += (size_t)snprintf(b + bn, sizeof b - bn, " c%d:%d%s", i, R.cf[i], ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : "");
        if (dp || sp) snprintf(b + bn, bn < sizeof b ? sizeof b - bn : 0, " d:%d%s", R.df ? R.df : R.sf, zclear.aspectMask ? "Cd" : (dp ? dp : sp)->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : "");   // Cd: cleared by a draw
        vka_gp_pass(b);
    }
    R.classic = 0;
    if (vka_classic_rp()) {   // DM_VK_CLASSIC_RP: the same pass as a VkRenderPass with an imageless framebuffer
        rpkey k; memset(&k, 0, sizeof k); fbkey fk; memset(&fk, 0, sizeof fk);
        VkImageView views[9]; VkClearValue cv[9]; uint32_t na = 0;
        k.n = (uint32_t)n; k.samples = R.samples;
        for (int i = 0; i < n; i++) {
            if (!ca[i].imageView) { k.cf[i] = VK_FORMAT_UNDEFINED; continue; }
            k.cf[i] = R.cf[i]; if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << i;
            fk.a[na] = fb_att(s_im[i], s_lv[i], s_nl[i], R.cf[i]); views[na] = ca[i].imageView; cv[na++] = ca[i].clearValue;
        }
        if (dp || sp) {
            k.ds = R.df ? R.df : R.sf; k.d = dp != NULL; k.s = sp != NULL;
            if (dp && dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << 8; if (sp && sp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << 9;
            fk.a[na] = fb_att(s_im[8], s_lv[8], s_nl[8], k.ds); views[na] = da.imageView;
            cv[na].depthStencil.depth = da.clearValue.depthStencil.depth; cv[na++].depthStencil.stencil = sa.clearValue.depthStencil.stencil;
        }
        VkRenderPass rp = rp_obtain(&k, VKRL_PASS);
        fk.rp = rp; fk.w = w; fk.h = h; fk.layers = layers; fk.na = na;
        VkFramebuffer fb = rp ? fb_obtain(&fk) : VK_NULL_HANDLE;   // (none only when the driver refused one: the pass falls back to dynamic rendering, logged red)
        if (fb) {
            VkRenderPassAttachmentBeginInfo ab = {VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO, NULL, na, views};
            VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .pNext = na ? &ab : NULL, .renderPass = rp, .framebuffer = fb, .renderArea = R.area, .clearValueCount = na, .pClearValues = cv};
            vk.vkCmdBeginRenderPass(g_cb, &rb, VK_SUBPASS_CONTENTS_INLINE); R.classic = 1;
        }
    }
    if (dp) {   // DM_VK_XP_TS bit 4, narrowed by DM_VK_XP_TS_SEL (experiment): 1 only when the depth image differs from the last depth pass's, 2 only with a depth clear
                // at the begin, 4 only after a depth pass of at least 8192 pixels a side (each set bit must hold)
        static const vka_img *last; static uint32_t lastw; int sel = VKA_ENV("DM_VK_XP_TS_SEL", 0); const vka_img *cur = s_im[8];
        if ((!(sel & 1) || cur != last) && (!(sel & 2) || dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) && (!(sel & 4) || lastw >= 8192)) vka_xp_ts(g_cb, 4);
        last = cur; lastw = w;
    }
    if (!R.classic) vk.vkCmdBeginRendering(g_cb, &ri);
    R.on = 1; vka_n_rp++; rpd_begin(w, h, layers, (uint32_t)n); if (g_dyn_filter == 2) vka_dyn_invalidate();   // DM_VK_DYN_FILTER=2: the dynamic state set again at each pass (bisect)
    if (dp && n && w > h && layers == 1) { long px = (long)w * h; if (px > atomic_load_explicit(&vka_scene_px, memory_order_relaxed)) atomic_store_explicit(&vka_scene_px, px, memory_order_relaxed); }   // (wider than high: no shadow map)
    g_zdir = 0;
    if (dp) { g_zs.npb++; if (dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) g_zs.nlc++; for (int k = 0; k < nlate; k++) if (late[k]->asp & VK_IMAGE_ASPECT_DEPTH_BIT) g_zs.ncl++; }
    if (vka_grid_enabled && has_rt) for (int i = 0; i < n; i++) {
        vka_img *im = s_im[i];
        if (!im) continue;
        vka_img *root = im->par ? im->par : im;
        if (!vka_grid_match(root) || (root->d.format!=0xd)) continue;
        R.grid_slots |= 1u << i;
        char ctx[160];
        if (!vka_grid_paint_context(ctx, sizeof ctx, 0)) continue;
        const view_t *view = rt->has_cview[i] ? &rt->cview[i] : NULL;
        VLOG("%s op=begin pass=%llu c=%d tex=%llu id=%llu mem=%p fmt=%#x w=%u lv=%u layer=%u+%u load=%d prev=%llu redrawn=%d",
             ctx, (unsigned long long)vka_n_rp, i, (unsigned long long)rt->color[i]->serial,
             (unsigned long long)root->serial, (void *)root->mem, root->d.format, root->d.width, s_lv[i],
             (unsigned)(view && view->set_layers ? view->min_layer : 0), s_nl[i], (int)ca[i].loadOp,
             (unsigned long long)im->wr_prev, vka_pso_redrawn);
    }
    g_rtl_pass = rtl_size(w, h); g_rtl_d = 0;
    if (g_rtl_pass && rtl_room()) {   // DM_VK_RT_LOG: the pass's targets
        char b[600]; size_t bn = 0;
        for (int i = 0; i < n && bn < sizeof b; i++) if (ca[i].imageView) {
            const VkClearColorValue *c = &ca[i].clearValue.color;
            bn += (size_t)snprintf(b + bn, sizeof b - bn, " c%d serial %llu VkFormat %d %s", i, has_rt && rt->color[i] ? (unsigned long long)rt->color[i]->serial : 0ull, R.cf[i],
                                   ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD");
            if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && bn < sizeof b) bn += (size_t)snprintf(b + bn, sizeof b - bn, " (%g %g %g %g / %08x %08x %08x %08x)", c->float32[0], c->float32[1], c->float32[2], c->float32[3],
                                                                                          c->uint32[0], c->uint32[1], c->uint32[2], c->uint32[3]);
        }
        if (dp && bn < sizeof b) bn += (size_t)snprintf(b + bn, sizeof b - bn, " depth serial %llu VkFormat %d %s %g", rt->depth ? (unsigned long long)rt->depth->serial : 0ull, R.df,
                                                      dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", dp->clearValue.depthStencil.depth);
        if (sp && bn < sizeof b) snprintf(b + bn, sizeof b - bn, " stencil %s %u", sp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", sp->clearValue.depthStencil.stencil);
        uint64_t vka_frame(void);
        VLOG("rt log pass %llu begin: frame %llu %ux%ux%u, %d late clears:%s", (unsigned long long)vka_n_rp + 1, (unsigned long long)vka_frame(), w, h, layers, nlate, b);
    }
    { static int zl = -1, zmin; if (zl < 0) { zl = VKA_ENV("DM_VK_ZLOG", 0); zmin = VKA_ENV("DM_VK_ZLOG_MIN", 4096); }
      g_zlog_pass = zl && dp && w >= (uint32_t)zmin && h >= (uint32_t)zmin;
      if (g_zlog_pass && zlog_room()) VLOG("zlog pass %llu begin %ux%ux%u depth serial %llu VkFormat %d %s, %d late clears, %d colour targets, stencil %d, %s", (unsigned long long)vka_n_rp, w, h, layers,
                                           (unsigned long long)rt->depth->serial, R.df, dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", nlate, n, sp != NULL, R.classic ? "render pass" : "dynamic rendering"); }
    if (zclear.aspectMask) { VkClearRect cr = {R.area, 0, 1}; vk.vkCmdClearAttachments(g_cb, 1, &zclear, 1, &cr); }   // before the smaller ones, as the loadOp was
    for (int k = 0; k < nlate; k++) { VkClearAttachment c = {late[k]->asp, late[k]->ci >= 0 ? (uint32_t)late[k]->ci : 0, late[k]->in}; VkClearRect cr = {late[k]->rc, 0, layers}; vk.vkCmdClearAttachments(g_cb, 1, &c, 1, &cr); }
    PC.n = 0;
    return 1;
}
int vka_pass_keep(void) { return g_pass_keep; }
void vka_rp_set_rt(const p_set_rt *rt) { if (R.on && rt && rt_same(rt, 1, &R.rt, R.has_rt)) R.rt_cont = 1; }
// A game barrier (nvnCommandBufferBarrier) with a draw pass open. NVN orders the work before it against the work after it (ORDER_PRIMITIVES / ORDER_FRAGMENTS, the cache
// invalidations); the replay used to end the pass there and record a full barrier, so every barrier between draws into the same targets cost a pass end, a store and a
// load of every attachment on a tiler (the next draw reopens it with LOAD). Inside a pass Vulkan already keeps the attachment writes of draws in rasterization order, so
// what a barrier between two draws of one pass can order is: memory the earlier draws wrote with shader stores (the pass then ends at once, as nvn_mtl.m's OP_BARRIER
// does for a pass with shader writes), and an attachment of the pass that a later draw samples (a feedback read: the pass ends before that draw, bar_hazard). Everything
// else the draws read was written before the pass began, behind the barrier that ended what wrote it. DM_VK_BAR_KEEP=1 takes such barriers inside the pass (live;
// default 0 until phone-checked); the counts are in the replay statistics line either way
int vka_rp_game_barrier(uint32_t bits) {
    (void)bits;
    if (!R.on) return 0;
    g_bar_in++;
    if (R.swrite || R.block_mask || !VKA_ENV("DM_VK_BAR_KEEP", 1)) return 0;
    R.bar_pending = 1; g_bar_kept++;
    if (R.df) g_zs.nbk++;
    if (g_zlog_pass && zlog_room()) VLOG("zlog game barrier %#x kept inside pass %llu", bits, (unsigned long long)vka_n_rp);
    return 1;
}
void vka_rp_bar_stats(char *b, size_t n, double frames) {
    static uint64_t i0, k0, l0;
    static uint64_t w0[PW_N]; uint64_t w[PW_N], any = 0; for (int i = 0; i < PW_N; i++) { w[i] = g_pw[i] - w0[i]; w0[i] = g_pw[i]; any |= w[i]; }
    if (frames <= 0 || (g_bar_in == i0 && !any)) { if (n) b[0] = 0; i0 = g_bar_in; k0 = g_bar_kept; l0 = g_bar_late; return; }
    snprintf(b, n, "game barriers inside a draw pass per frame: %.1f, %.1f taken inside it (DM_VK_BAR_KEEP), %.1f of those ended it later at a draw sampling its targets or writing memory"
             " (%.1f write, %.1f read the texture pool, %.1f sample a target); depth: %.1f passes ended to sample it, %.1f to write it after sampling, %.1f such writes kept inside (DM_VK_DREAD_KEEP)",
             (g_bar_in - i0) / frames, (g_bar_kept - k0) / frames, (g_bar_late - l0) / frames,
             w[PW_WRITES] / frames, w[PW_POOL] / frames, w[PW_TARGET] / frames, w[PW_DSAMPLE] / frames, w[PW_DWRITE] / frames, w[PW_DKEPT] / frames);
    i0 = g_bar_in; k0 = g_bar_kept; l0 = g_bar_late;
}
int vka_rp_is_open(void) { return R.on; }
int vka_rp_open_for(const p_set_rt *rt, int has_rt) { return R.on && rt_same(rt, has_rt, &R.rt, R.has_rt); }
// The open pass has a depth or stencil attachment; *w, *h: its render area (vka_exec.c chunk_check: a pass ended to split a submission is begun again with LOAD)
int vka_rp_depth(uint32_t *w, uint32_t *h) { if (w) *w = R.area.extent.width; if (h) *h = R.area.extent.height; return R.on && (R.df || R.sf); }
// The draw about to come may start a new part of the submission: no pass is open over its targets and no clear waits for them (an open pass over other targets ends at it anyway)
int vka_rp_split_ok(const p_set_rt *rt, int has_rt) { return R.on ? !rt_same(rt, has_rt, &R.rt, R.has_rt) : PC.n ? has_rt && !rt_same(rt, has_rt, &PC.rt, 1) : 1; }
void vka_draw_cb_switch(VkCommandBuffer cb) { g_cb = cb; vka_dyn_invalidate(); }   // the submission goes on in another command buffer (vka_exec.c chunk): its bound state is gone
// Before a clear of these targets records anything (vka_tex_get may record a first upload): a pass over other targets ends, pending clears of other targets are done
void vka_rp_prep_clear(const p_set_rt *rt, int has_rt) {
    if (R.on) { if (!rt_same(rt, has_rt, &R.rt, R.has_rt)) vka_rp_end(); }
    else if (PC.n && !rt_same(rt, has_rt, &PC.rt, 1)) pc_flush();
}
// A clear of one of the bound targets (colour index ci, or depth / stencil when ci < 0) inside the render pass: an open pass over the same targets takes it as
// vkCmdClearAttachments (rasterization-ordered with its draws), a closed one opens over them with it (loadOp CLEAR). 0 = not here: the caller ends the pass and clears outside.
// rc is in the attachment's level (the scissored part), nl the layers the clear names: they must be the attachment's own, within the render area
int vka_rp_clear(const p_set_rt *rt, int has_rt, const vka_dstate *d, const vka_pclear *c) {
    (void)d;
    if (!g_cb || !has_rt || !draws_on()) return 0;
    if (R.on && !rt_same(rt, has_rt, &R.rt, R.has_rt)) return 0;
    if (!R.on) {
        if (PC.n && (!rt_same(rt, has_rt, &PC.rt, 1) || PC.n == NPC)) pc_flush();
        if (!PC.n) PC.rt = *rt;
        PC.c[PC.n++] = *c;
        return 1;
    }
    int ci = rp_clear_slot(c->ci); uint32_t nl = c->nl; VkRect2D rc = c->rc;
    if (ci >= 0 ? ci >= 8 || !R.cf[ci] || R.cnl[ci] != nl || nl != R.layers : ((c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) && !R.df) || ((c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) && !R.sf) || R.dnl != nl || nl != R.layers) return 0;
    if ((uint32_t)rc.offset.x + rc.extent.width > R.area.extent.width || (uint32_t)rc.offset.y + rc.extent.height > R.area.extent.height) return 0;
    VkClearAttachment ca = {c->asp, ci >= 0 ? (uint32_t)ci : 0, c->in}; VkClearRect cr = {rc, 0, nl};
    vka_oq_pass_end();   // a clear adds no samples on NVN: outside any occlusion query (the next draw begins another)
    vk.vkCmdClearAttachments(g_cb, 1, &ca, 1, &cr);
    if (ci >= 0 && (R.block_mask & (1u << ci))) block_dirty(ci, rc);
    if (ci >= 0) block_mark(ci);
    if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) { g_zs.ncl++; if (g_zlog_pass && zlog_room()) VLOG("zlog depth clear inside pass %llu: %.6f at %d,%d %ux%u", (unsigned long long)vka_n_rp, c->in.depthStencil.depth, rc.offset.x, rc.offset.y, rc.extent.width, rc.extent.height); }
    return 1;
}

// ---------- Formats and fixed-function mappings ----------
// NVN vertex formats 0x01-0x30: four rows (1-4 components) of {UNORM8, SNORM8, UINT8, SINT8, FLOAT16, UNORM16, SNORM16, UINT16, SINT16, FLOAT32, UINT32, SINT32}
#define VF(n, s) VK_FORMAT_##n##_##s
static const VkFormat VROW[4][12] = {
    {VF(R8, UNORM), VF(R8, SNORM), VF(R8, UINT), VF(R8, SINT), VF(R16, SFLOAT), VF(R16, UNORM), VF(R16, SNORM), VF(R16, UINT), VF(R16, SINT), VF(R32, SFLOAT), VF(R32, UINT), VF(R32, SINT)},
    {VF(R8G8, UNORM), VF(R8G8, SNORM), VF(R8G8, UINT), VF(R8G8, SINT), VF(R16G16, SFLOAT), VF(R16G16, UNORM), VF(R16G16, SNORM), VF(R16G16, UINT), VF(R16G16, SINT), VF(R32G32, SFLOAT), VF(R32G32, UINT), VF(R32G32, SINT)},
    {VF(R8G8B8, UNORM), VF(R8G8B8, SNORM), VF(R8G8B8, UINT), VF(R8G8B8, SINT), VF(R16G16B16, SFLOAT), VF(R16G16B16, UNORM), VF(R16G16B16, SNORM), VF(R16G16B16, UINT), VF(R16G16B16, SINT), VF(R32G32B32, SFLOAT), VF(R32G32B32, UINT), VF(R32G32B32, SINT)},
    {VF(R8G8B8A8, UNORM), VF(R8G8B8A8, SNORM), VF(R8G8B8A8, UINT), VF(R8G8B8A8, SINT), VF(R16G16B16A16, SFLOAT), VF(R16G16B16A16, UNORM), VF(R16G16B16A16, SNORM), VF(R16G16B16A16, UINT), VF(R16G16B16A16, SINT), VF(R32G32B32A32, SFLOAT), VF(R32G32B32A32, UINT), VF(R32G32B32A32, SINT)},
};
static const VkFormat VSCALED[4][2][2] = {   // [components][8 / 16 bits][unsigned / signed]
    {{VF(R8, USCALED), VF(R8, SSCALED)}, {VF(R16, USCALED), VF(R16, SSCALED)}}, {{VF(R8G8, USCALED), VF(R8G8, SSCALED)}, {VF(R16G16, USCALED), VF(R16G16, SSCALED)}},
    {{VF(R8G8B8, USCALED), VF(R8G8B8, SSCALED)}, {VF(R16G16B16, USCALED), VF(R16G16B16, SSCALED)}}, {{VF(R8G8B8A8, USCALED), VF(R8G8B8A8, SSCALED)}, {VF(R16G16B16A16, USCALED), VF(R16G16B16A16, SSCALED)}}};
#undef VF
// The Vulkan format for NVN vertex format f whose shader input has class want (DMSH_VK_TYPE_*): the format's own when its class matches, else the same layout in that class
// (Vulkan wants the classes equal). An integer format into a float input keeps its own format and *retype says the input's class must change (DMSH_VK_TYPE_SINT / UINT):
// Maxwell's fetch puts the integer's bits in the register the shader bit-casts, so the vertex module is rewritten to declare that input as an integer vector (vka_spvpatch.c).
// 32-bit integers the state asks to convert to floats have no Vulkan format: *retype is VIN_CONVERT, the input is read as an integer and converted in the module.
// VK_FORMAT_UNDEFINED = not mapped
enum { VIN_CONVERT = 3 };
static VkFormat vin_format(int f, int want, int *changed, int *retype) {
    *changed = 0; *retype = 0;
    int n = 0, col = -1;   // row (components) and column of VROW, or a scaled / packed format
    if (f >= 0x01 && f <= 0x30) { n = (f - 1) / 12 + 1; col = (f - 1) % 12; }
    else if (f >= 0x51 && f <= 0x68) {   // integers read as floats (nvn_mtl.m vconv_i2f): USCALED / SSCALED, none for 32 bits (ponytail: read as signed there: an unsigned value from 2^31 up turns negative; a mask of its own in the pipeline key if a game has one)
        int i = (f - 0x51) >> 1, sg = (f - 0x51) & 1, bits = 8 << (i % 3); n = i / 3 + 1;
        if (bits < 32 && want == DMSH_VK_TYPE_FLOAT) return VSCALED[n - 1][bits == 16][sg];
        col = bits == 8 ? 2 + sg : bits == 16 ? 7 + sg : 10 + sg;
        if (want == DMSH_VK_TYPE_FLOAT) { *retype = VIN_CONVERT; return VROW[n - 1][11]; }
    } else {
        VkFormat p = f == 0x3D ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : f == 0x69 ? VK_FORMAT_A2B10G10R10_SNORM_PACK32 : f == 0x3F ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : f == 0x9A ? VK_FORMAT_B8G8R8A8_UNORM :
                     f == NVN_FORMAT_RGB10A2_UI2F ? VK_FORMAT_A2B10G10R10_USCALED_PACK32 : f == NVN_FORMAT_RGB10A2_I2F ? VK_FORMAT_A2B10G10R10_SSCALED_PACK32 : VK_FORMAT_UNDEFINED;
        if (p && want != DMSH_VK_TYPE_FLOAT) { *changed = 1; return want == DMSH_VK_TYPE_UINT ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SINT; }
        return p;
    }
    static const int8_t cls[12] = {0, 0, 2, 1, 0, 0, 0, 2, 1, 0, 2, 1};   // DMSH_VK_TYPE_* of each column
    if (cls[col] == want) return VROW[n - 1][col];
    if (want == DMSH_VK_TYPE_FLOAT && retype) { *retype = cls[col]; return VROW[n - 1][col]; }
    *changed = 1;
    int bits = col < 4 ? 8 : col < 9 ? 16 : 32, sg = col == 1 || col == 3 || col == 6 || col == 8 || col == 11;
    if (want == DMSH_VK_TYPE_FLOAT) return bits < 32 ? VSCALED[n - 1][bits == 16][sg] : VROW[n - 1][9];
    int base = bits == 8 ? 2 : bits == 16 ? 7 : 10;   // the integer of the same width, in the class asked
    return VROW[n - 1][base + (want == DMSH_VK_TYPE_SINT)];
}
// f as this device fetches it: one it has no vertex buffer use for is logged once, and a three-component one of 8 or 16 bits is read with the bytes after it as its fourth
// component (which the shader sees in place of 1)
static VkFormat vin_device(VkFormat f) {
    static uint8_t st[256]; if ((unsigned)f >= sizeof st || !f) return f;
    if (!st[f]) {
        VkFormatProperties p; vk.vkGetPhysicalDeviceFormatProperties(V.pd, f, &p); st[f] = p.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT ? 1 : 2;
        if (st[f] == 2) VRED("vertex attribute VkFormat %d is not a vertex buffer format on this device", f);
    }
    if (st[f] == 1) return f;
    for (int c = 0; c < 9; c++) if (f == VROW[2][c]) return VROW[3][c];
    for (int c = 0; c < 4; c++) if (f == VSCALED[2][c >> 1][c & 1]) return VSCALED[3][c >> 1][c & 1];
    return f;
}
static VkBlendFactor bfac(int f) {
    switch (f) {
    case NVN_BLEND_FUNC_ZERO: return VK_BLEND_FACTOR_ZERO; case NVN_BLEND_FUNC_ONE: return VK_BLEND_FACTOR_ONE;
    case NVN_BLEND_FUNC_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case NVN_BLEND_FUNC_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case NVN_BLEND_FUNC_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case NVN_BLEND_FUNC_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case NVN_BLEND_FUNC_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case NVN_BLEND_FUNC_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case NVN_BLEND_FUNC_CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}
static VkBlendOp bop(int e) { return e >= 1 && e <= 5 ? (VkBlendOp)(e - 1) : VK_BLEND_OP_ADD; }
static int is_src1(int f) { return f >= NVN_BLEND_FUNC_SRC1_COLOR && f <= NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA; }
static int uses_src1(const blend_st *b) { return is_src1(b->src_rgb) || is_src1(b->dst_rgb) || is_src1(b->src_a) || is_src1(b->dst_a); }
// DM_NVN_DUAL_WANT=<file>, as on the Mac host (nvn_mtl.m want_note): appends the key of each pixel shader a pipeline blends with a SRC1 factor
// while it has no MOD_DUAL module, once per key in this run, for the profile's dual_want.tsv
// ponytail: a linear scan of up to 1024 keys, and no reading of the file's earlier keys (a key listed twice is harmless); a set if a game needs more
static void dual_want_note(uint64_t key) {
    static int on = -1;
    if (on < 0) on = getenv("DM_NVN_DUAL_WANT") != NULL;
    if (!on) return;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t seen[1024]; static unsigned n;
    pthread_mutex_lock(&mu);
    unsigned i = 0;
    while (i < n && seen[i] != key) i++;
    if (i == n && n < 1024) {
        seen[n++] = key;
        FILE *f = fopen(getenv("DM_NVN_DUAL_WANT"), "a");
        if (f) { fprintf(f, "%016llx\n", (unsigned long long)key); fclose(f); }
        else VRED_ONCE("DM_NVN_DUAL_WANT: cannot open %s for appending", getenv("DM_NVN_DUAL_WANT"));
    }
    pthread_mutex_unlock(&mu);
}
static int zero_src1(int f) { return f == NVN_BLEND_FUNC_SRC1_COLOR || f == NVN_BLEND_FUNC_SRC1_ALPHA ? NVN_BLEND_FUNC_ZERO : f == NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR || f == NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA ? NVN_BLEND_FUNC_ONE : f; }
// An advanced blend mode as fixed-function factors where one exists: the Porter-Duff modes with uncorrelated overlap (nvn_mtl.m adv_blend), and those of NV_blend_equation_advanced whose formula
// comes down to factors for a premultiplied source: screen S + D - SD, exclusion S + D - 2SD, minus D - S, red / green / blue (one channel of the source, adv_mask). Exact over an opaque target:
// multiply SD + D(1 - As), invert RGB S(1 - D) + D(1 - As), linear dodge S + D (there only where Cs + Cd <= 1: brighter colours come out too bright). ponytail: overlay, darken, dodge, burn, the lights, difference and the HSL modes need
// the target's colour in the shader (VK_KHR_dynamic_rendering_local_read, which Turnip has); logged
static unsigned adv_mask(const blend_st *b) { return b->adv >= NVN_BLEND_ADVANCED_MODE_RED && b->adv <= NVN_BLEND_ADVANCED_MODE_BLUE ? 1u << (b->adv - NVN_BLEND_ADVANCED_MODE_RED) : 0xf; }
static blend_st adv_blend(blend_st b) {
    if (!b.adv) return b;
    enum { Z = NVN_BLEND_FUNC_ZERO, O = NVN_BLEND_FUNC_ONE, SA = NVN_BLEND_FUNC_SRC_ALPHA, ISA = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA, DA = NVN_BLEND_FUNC_DST_ALPHA, IDA = NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA,
           ISC = NVN_BLEND_FUNC_ONE_MINUS_SRC_COLOR, DC = NVN_BLEND_FUNC_DST_COLOR, IDC = NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR };
    static const uint8_t pd[][4] = {
        [NVN_BLEND_ADVANCED_MODE_ZERO] = {Z, Z, Z, Z},        [NVN_BLEND_ADVANCED_MODE_SRC] = {O, Z, O, Z},           [NVN_BLEND_ADVANCED_MODE_DST] = {Z, O, Z, O},
        [NVN_BLEND_ADVANCED_MODE_SRC_OVER] = {O, ISA, O, ISA}, [NVN_BLEND_ADVANCED_MODE_DST_OVER] = {IDA, O, IDA, O},
        [NVN_BLEND_ADVANCED_MODE_SRC_IN] = {DA, Z, DA, Z},     [NVN_BLEND_ADVANCED_MODE_DST_IN] = {Z, SA, Z, SA},
        [NVN_BLEND_ADVANCED_MODE_SRC_OUT] = {IDA, Z, IDA, Z},  [NVN_BLEND_ADVANCED_MODE_DST_OUT] = {Z, ISA, Z, ISA},
        [NVN_BLEND_ADVANCED_MODE_SRC_ATOP] = {DA, ISA, Z, O},  [NVN_BLEND_ADVANCED_MODE_DST_ATOP] = {IDA, SA, O, Z},
        [NVN_BLEND_ADVANCED_MODE_XOR] = {IDA, ISA, IDA, ISA},  [NVN_BLEND_ADVANCED_MODE_PLUS] = {O, O, O, O},
        [NVN_BLEND_ADVANCED_MODE_PLUS_CLAMPED] = {O, O, O, O}, [NVN_BLEND_ADVANCED_MODE_PLUS_CLAMPED_ALPHA] = {O, O, O, O},
        [NVN_BLEND_ADVANCED_MODE_MULTIPLY] = {DC, ISA, O, ISA}, [NVN_BLEND_ADVANCED_MODE_SCREEN] = {O, ISC, O, ISA},   [NVN_BLEND_ADVANCED_MODE_EXCLUSION] = {IDC, ISC, O, ISA},
        [NVN_BLEND_ADVANCED_MODE_MINUS] = {O, O, O, O},        [NVN_BLEND_ADVANCED_MODE_MINUS_CLAMPED] = {O, O, O, O}, [NVN_BLEND_ADVANCED_MODE_INVERT_RGB] = {IDC, ISA, Z, O},
        [NVN_BLEND_ADVANCED_MODE_LINEARDODGE] = {O, O, O, ISA}, [NVN_BLEND_ADVANCED_MODE_RED] = {O, Z, O, Z},
        [NVN_BLEND_ADVANCED_MODE_GREEN] = {O, Z, O, Z},        [NVN_BLEND_ADVANCED_MODE_BLUE] = {O, Z, O, Z},
    };
    const uint8_t *f = b.adv < sizeof pd / sizeof *pd && pd[b.adv][0] ? pd[b.adv] : NULL;
    if (!f || b.adv_ovl || (b.adv_npm && ((f[0] != O && f[0] != Z) || f[1] == ISC))) { VRED_ONCE("advanced blend mode %#x has no fixed-function equivalent: the state's blend functions are used", (unsigned)b.adv); return b; }
    b.src_rgb = b.adv_npm && f[0] == O ? SA : f[0]; b.dst_rgb = f[1]; b.src_a = f[2]; b.dst_a = f[3];
    b.eq_rgb = b.eq_a = b.adv == NVN_BLEND_ADVANCED_MODE_MINUS || b.adv == NVN_BLEND_ADVANCED_MODE_MINUS_CLAMPED ? NVN_BLEND_EQUATION_REVERSE_SUB : NVN_BLEND_EQUATION_ADD;
    return b;
}
// A target's blending as fixed-function Vulkan state, for the replay's own draws of one colour (DrawTexture): SRC1 factors read a zero second source
void vka_blend_att(const blend_st *s, VkPipelineColorBlendAttachmentState *a) {
    blend_st b = adv_blend(*s);
    a->blendEnable = VK_TRUE;
    a->srcColorBlendFactor = bfac(zero_src1(b.src_rgb)); a->dstColorBlendFactor = bfac(zero_src1(b.dst_rgb)); a->colorBlendOp = bop(b.eq_rgb);
    a->srcAlphaBlendFactor = bfac(zero_src1(b.src_a)); a->dstAlphaBlendFactor = bfac(zero_src1(b.dst_a)); a->alphaBlendOp = bop(b.eq_a);
}
// NVN primitive → Vulkan topology; *expand: 1 quads, 2 line loop (indices made on the CPU), 0 none; -1 = not drawable
static VkPrimitiveTopology topology(int prim, int *expand) {
    *expand = 0;
    switch (prim) {
    case NVN_DRAW_PRIMITIVE_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case NVN_DRAW_PRIMITIVE_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case NVN_DRAW_PRIMITIVE_LINE_LOOP: *expand = 2; return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case NVN_DRAW_PRIMITIVE_TRIANGLES: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP: case NVN_DRAW_PRIMITIVE_QUAD_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;   // a quad strip rasterizes as the triangle strip of its vertices
    case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: case NVN_DRAW_PRIMITIVE_POLYGON: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case NVN_DRAW_PRIMITIVE_QUADS: *expand = 1; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_PATCHES: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    }
    *expand = -1; return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
}
static VkPrimitiveTopology topo_class(VkPrimitiveTopology t) {   // the pipeline's topology: one of each class, the draw sets its own dynamically
    switch (t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return t;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST: return t;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}
// The key's topology class; a patch list also keys the game's control points (SetPatchSize), which the pipeline's tessellation state and its pre-rasterization library take
static void key_topology(vka_gkey *k, VkPrimitiveTopology t, const vka_dstate *d) {
    k->topo = (uint8_t)topo_class(t);
    k->patch_cp = k->topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST ? (uint32_t)d->patch_size : 0;
}

// ---------- Guest memory as descriptors ----------
static int cpu_read(uint64_t addr, void *out, size_t n) {   // guest bytes as the CPU sees them now, overlaid with any inline updates deferred in the open pass
    int ok = vka_addr(addr, n, NULL, NULL, NULL) ? (memcpy(out, (const void *)(uintptr_t)addr, n), 1) : !plat_mem_read(addr, out, n);
    if (ok && UB.n) ub_apply(addr, out, n);
    return ok;
}
static int rd_cb(void *ctx, uint64_t addr, void *out, size_t n) {
    (void)ctx;
    // Only SBUF_UBO reads eight bytes. A writable buffer can cover the table
    // without touching it. In doubt keep the old CPU read of the entire pointer.
    if (n == 8 && VKA_ENV("DM_VK_PTR_PENDING", 1) && vka_tex_storage_pointer(addr, out)) return 1;
    return cpu_read(addr, out, n);
}
int vka_cpu_read(uint64_t addr, void *out, size_t n) { return cpu_read(addr, out, n); }
// DM_VK_TEX_STATS_TABLE (vka_nanscan.c has the format): the bindless textures a draw reads through a record table of handles in a storage buffer, added to ims / bs / ts
// (m used of cap); returns the new count. Words are read as the CPU sees them now (the records are the CPU's). Every texture is scanned once a frame (the draw's own inputs too)
static const vka_res *res_buf(const vka_res *r, int n, int binding) { for (int i = 0; i < n; i++) if (r[i].what == VKA_R_BUF && r[i].binding == binding) return &r[i]; return NULL; }
// A uniform word of the fragment stage: guest memory (VKA_R_BUF) or a driver segment the host fills (VKA_R_DRV, c0 / c2: the words the shader reads, from vka_drv_fill). The
// table's base is c0's storage buffer table, a driver segment, so a VKA_R_BUF-only read never found it. 1 = read, 0 = binding not there (-1 in *why) or word past its end
static int res_word(const vka_bstate *s, const vka_res *r, int n, int binding, int word, uint32_t *v) {
    for (int i = 0; i < n; i++) {
        if (r[i].binding != binding || word < 0) continue;
        if (r[i].what == VKA_R_BUF) return (!r[i].size || (uint64_t)word * 4 + 4 <= r[i].size) && cpu_read(r[i].addr + (uint64_t)word * 4, v, 4);
        if (r[i].what == VKA_R_DRV) {
            _Static_assert(sizeof s->push.graphics <= DMSH_DRV_SIZE, "push blocks fit the driver segment");
            static uint8_t seg[DMSH_DRV_SIZE];
            size_t sz = vka_drv_size(1, r[i].bank); if ((size_t)word * 4 + 4 > sz) return 0;
            vka_drv_fill(s, 1, r[i].bank, 0, seg); memcpy(v, seg + (size_t)word * 4, 4); return 1;
        }
        return 0;
    }
    return 0;
}
static const char *res_what(const vka_res *r, int n, int binding) {   // for the failure line: what the walk found at that binding
    static const char *nm[] = {"null", "buffer", "c1", "support", "driver segment", "texture", "image", "buffer texture", "gmem map", "gmem log", "shared spill"};
    for (int i = 0; i < n; i++) if (r[i].binding == binding) return r[i].what < sizeof nm / sizeof *nm ? nm[r[i].what] : "other";
    return "absent";
}
static int texstats_table(const vka_bstate *s, uint64_t fs, const vka_res *r, int n, vka_img **ims, int *bs, int *ts, int m, int cap) {
    uint64_t vka_frame(void);
    int k0 = 0;   // the draw's own inputs: each texture once a frame (DM_VK_TEX_STATS_DRAWS > 1 scans several draws that share most of them)
    for (int i = 0; i < m; i++) if (vka_texstats_table_new(ts[i])) { ims[k0] = ims[i]; bs[k0] = bs[i]; ts[k0++] = ts[i]; }
    m = k0;
    char e[160]; if (!vka_env_str("DM_VK_TEX_STATS_TABLE", e, sizeof e) || !*e) return m;
    int sb, bu, bw, au, aw, iu, iw[4], ni = 0, off[4], no = 0; char *q = e, *x;
    sb = (int)strtol(q, &x, 10); if (*x != ',') return m; q = x + 1;
    bu = (int)strtol(q, &x, 10); if (*x != ':') return m; bw = (int)strtol(x + 1, &x, 10); if (*x != ',') return m; q = x + 1;
    au = (int)strtol(q, &x, 10); if (*x != ':') return m; aw = (int)strtol(x + 1, &x, 10); if (*x != ',') return m; q = x + 1;
    iu = (int)strtol(q, &x, 10); if (*x != ':') return m;
    do { iw[ni++] = (int)strtol(x + 1, &x, 10); } while (*x == '/' && ni < 4);
    if (*x != ',') return m;
    do { off[no++] = (int)strtol(x + 1, &x, 10); } while (*x == '/' && no < 4);
    const vka_res *t = res_buf(r, n, sb); uint32_t base = 0, bias = 0;
    int okb = res_word(s, r, n, bu, bw, &base), oka = res_word(s, r, n, au, aw, &bias);
    if (!t || !okb || !oka) {
        if (vka_texstats_room()) VLOG("tex stats table: frame %llu fragment %016llx: not readable: storage binding %d %s (%s), base word %d:%d %s (%s), bias word %d:%d %s (%s)", (unsigned long long)vka_frame(), (unsigned long long)fs,
                                      sb, t ? "ok" : "missing", res_what(r, n, sb), bu, bw, okb ? "ok" : "missing", res_what(r, n, bu), au, aw, oka ? "ok" : "missing", res_what(r, n, au));
        return m;
    }
    for (int k = 0; k < ni; k++) {
        uint32_t v = 0; if (!res_word(s, r, n, iu, iw[k], &v)) continue;
        uint64_t rec = (v & 0xC0000000u) == 0x80000000u ? (uint64_t)(((v & 0xFFFFFu) + bias) << 5) : 0, a = t->addr + (base & 63u) + rec;
        uint32_t w[8] = {0}; int ok = cpu_read(a, w, sizeof w);
        char hb[200] = ""; size_t o = 0;
        for (int j = 0; j < no && o < sizeof hb - 48; j++) {
            uint32_t h = 0; if (ok && off[j] >= 0 && off[j] + 4 <= 32) memcpy(&h, (const uint8_t *)w + off[j], 4);
            int tid = (int)(h & 0xFFFFFu), sid = (int)(h >> 20);
            o += (size_t)snprintf(hb + o, sizeof hb - o, "; +%d: handle %#x (texture ID %d sampler %d)", off[j], h, tid, sid);
            if (!tid || m >= cap || !vka_texstats_table_new(tid)) continue;
            ims[m] = vka_tex_id_img(tid, g_cb); bs[m] = 1000 + 100 * k + off[j]; ts[m++] = tid;
            if (vka_texstats_desc_new(fs, bs[m - 1], tid)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why); vka_img *im = ims[m - 1];
                VLOG("tex stats: fragment %016llx table binding %d texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", (unsigned long long)fs, bs[m - 1], tid, sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); }
        }
        if (vka_texstats_room())
            VLOG("tex stats table: frame %llu fragment %016llx index %d:%d = %#x (%s), bias %#x, base %#x: record %#llx at %#llx%s: %08x %08x %08x %08x %08x %08x %08x %08x%s", (unsigned long long)vka_frame(), (unsigned long long)fs,
                 iu, iw[k], v, (v & 0xC0000000u) == 0x80000000u ? "a record" : "none: record 0", bias, base, (unsigned long long)rec, (unsigned long long)a, ok ? "" : " (not readable)", w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], hb);
    }
    return m;
}
// DM_VK_TEX_STATS_HANDLES=<binding>:<first word>:<stride words>:<count> (live, with DM_VK_TEX_STATS): also the bindless textures named by a plain array of combined handles
// in the fragment stage's buffer at that binding (Kirby Air Riders' lit materials: a 32 KiB uniform table, one handle every 4 words), read as the CPU sees it now. Texture ID =
// low 20 bits. Each texture not yet scanned this frame is scanned as an input, logged with binding 2000 + its place in the array, and described once with its handle
static int texstats_handles(uint64_t fs, const vka_res *r, int n, vka_img **ims, int *bs, int *ts, int m, int cap) {
    char e[64]; int b, first, stride, cnt;
    if (!vka_env_str("DM_VK_TEX_STATS_HANDLES", e, sizeof e) || sscanf(e, "%d:%d:%d:%d", &b, &first, &stride, &cnt) != 4 || stride < 1) return m;
    const vka_res *t = res_buf(r, n, b);
    if (!t) { if (vka_texstats_room()) VLOG("tex stats handles: fragment %016llx: binding %d is %s", (unsigned long long)fs, b, res_what(r, n, b)); return m; }
    for (int i = 0; i < cnt && m < cap; i++) {
        uint64_t off = (uint64_t)(first + i * stride) * 4; uint32_t h = 0;
        if ((t->size && off + 4 > t->size) || !cpu_read(t->addr + off, &h, 4)) break;
        int tid = (int)(h & 0xFFFFFu), sid = (int)(h >> 20);
        if (!tid || !vka_texstats_table_new(tid)) continue;
        ims[m] = vka_tex_id_img(tid, g_cb); bs[m] = 2000 + first + i * stride; ts[m++] = tid;
        if (vka_texstats_desc_new(fs, bs[m - 1], tid)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why); vka_img *im = ims[m - 1];
            VLOG("tex stats: fragment %016llx handle word %d (%#x) binding %d texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", (unsigned long long)fs, first + i * stride, h,
                 bs[m - 1], tid, sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); }
    }
    return m;
}
int vka_mesh_on(void) { return V.mesh && !V.memu; }
// A uniform buffer over virtual pages that lie apart, or that reaches a hole (it reads zeros there)
// ponytail: the CPU's bytes, so what the GPU wrote and has not finished is missing; copy the pieces on the GPU if a game fills such constants with it
static int ubo_gather(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi) {
    vka_span s; if (!vka_scratch(size, V.ub_align, &s)) return 0;
    for (uint64_t at = 0, k; at < size; at += k) {
        VkBuffer b; VkDeviceSize o; uint64_t p; uint8_t *to = (uint8_t *)s.ptr + at;
        k = vka_buffer_run(addr + at, size - at, &b, &o, &p);
        if (k && cpu_read(p, to, (size_t)k)) { late_host(LH_GATHER, addr, p, k); continue; }
        if (!k) { k = 4096 - (addr + at) % 4096; if (k > size - at) k = size - at; }
        memset(to, 0, (size_t)k);
    }
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, size}; return 1;
}
// A uniform buffer: bound in place when Vulkan's offset alignment allows (and no inline update is deferred over it in the open pass), else a scratch copy
static int ubo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi) {
    if (!size || size > V.ub_range) size = size ? V.ub_range : 65536 < V.ub_range ? 65536 : V.ub_range;
    VkBuffer b; VkDeviceSize o; uint64_t physical;
    uint64_t run = vka_buffer_run(addr, size, &b, &o, &physical);
    if (run && physical != addr) {   // in a virtual pool: at its pages' own address, or a copy when they lie apart
        if (run < size) return ubo_gather(addr, size, bi);
        addr = physical;
    }
    if (UB.n && vka_ub_overlaps(addr, run ? run : size)) {
        uint64_t sz = run && run < size ? run : size;
        if (V.ub_shadows) {
            int i = ub_memo_find(&ub_shadows, addr, sz, vka_ub_write_epoch());
            if (i >= 0) { *bi = (VkDescriptorBufferInfo){ub_spans[i].buf, ub_spans[i].off, sz}; return 1; }
        } else if (ub_shadow.valid && ub_shadow.m_seq == ub_shadow.seq && ub_shadow.addr == addr && ub_shadow.size == sz) { *bi = (VkDescriptorBufferInfo){ub_shadow.span.buf, ub_shadow.span.off, sz}; return 1; }
        vka_span s; if (!vka_scratch(sz, V.ub_align, &s)) return 0;
        int known = vka_tex_gw_read(addr, sz, s.ptr);
        if (!known && !cpu_read(addr, s.ptr, (size_t)sz)) memset(s.ptr, 0, (size_t)sz);
        if (!ub_shadow_owned(&UB, addr, sz)) late_host(LH_INLINE, addr, addr, sz);   // (vka_tex_gw_read takes the CPU's bytes too)
        if (V.ub_shadows) {
            if (known && ub_shadow_owned(&UB, addr, sz)) ub_spans[ub_memo_put(&ub_shadows, addr, sz)] = s;
        } else { ub_shadow.valid = 1; ub_shadow.m_seq = ub_shadow.seq; ub_shadow.addr = addr; ub_shadow.size = sz; ub_shadow.span = s; }
        *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz}; return 1;
    }
    if (run && !(o % V.ub_align) && !(addr % V.ub_align)) { *bi = (VkDescriptorBufferInfo){b, o, run}; return 1; }
    vka_span s; if (!vka_scratch(size, V.ub_align, &s)) return 0;
    late_host(LH_ALIGN, addr, addr, size);
    if (!cpu_read(addr, s.ptr, size)) { memset(s.ptr, 0, size); VRED_ONCE("uniform buffer at %#llx is not readable: it reads zeros", (unsigned long long)addr); }
    else if (run) VRED_ONCE("uniform buffer at %#llx is not %llu-byte aligned: bound as a copy of the CPU's bytes", (unsigned long long)addr, (unsigned long long)V.ub_align);
    else VRED_ONCE("uniform buffer at %#llx is not in placed guest RAM: bound as a copy of the CPU's bytes", (unsigned long long)addr);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, size}; return 1;
}
// DM_VK_SB_PEEK=<hex key>[,…] (diagnostic): the storage buffers those shaders may write, as the CPU sees them when the draw or dispatch is recorded and again once its
// submission has completed (vka_draw_peek_commit), to follow sums a shader leaves for the CPU (agl's scene analysis). The first DM_VK_SB_PEEK_LINES (default 200) lines from frame DM_VK_SB_PEEK_FROM (default 0) are logged
typedef struct sb_peek { struct sb_peek *next; uint64_t key, addr, size, frame, fence; int st, binding, flags, n; uint32_t w[64]; } sb_peek;
static sb_peek *g_peek;   // this submission's, handed to the completion at its commit
static _Atomic int g_peek_lines;
static int peek_room(void) {   // counts a line only while below the limit, so a larger DM_VK_SB_PEEK_LINES set later gives room again
    int lim = VKA_ENV("DM_VK_SB_PEEK_LINES", 200), n = atomic_load(&g_peek_lines);
    while (n < lim) if (atomic_compare_exchange_weak(&g_peek_lines, &n, n + 1)) return 1;
    return 0;
}
// DM_VK_SB_PEEK_AT / DM_VK_UB_PEEK_AT=<word>[,<word>…] (live): the first word of each window logged, one line per window (at most 8; default 0)
static int peek_ats(const char *key, int *at) {
    char b[128]; int n = 0;
    if (vka_env_str(key, b, sizeof b)) for (const char *q = b; *q && n < 8;) { char *e; long v = strtol(q, &e, 10); if (e == q) break; at[n++] = v < 0 ? 0 : (int)v; q = *e == ',' ? e + 1 : e; }
    if (!n) at[n++] = 0;
    return n;
}
static void peek_line1(const sb_peek *p, const char *when, uint64_t fence, int at) {
    int nz = 0; for (int i = 0; i < p->n; i++) nz += p->w[i] != 0;
    if (at < 0 || at + 8 > p->n) at = 0;   // the first of the 8 words shown
    const uint32_t *w = p->w + at;
    float f[8] = {0}; memcpy(f, w, sizeof f);
    VLOG("sb peek %s: frame %llu shader %016llx stage %d binding %d flags %#x addr %#llx size %#llx fence %llu: %d of %d words non-zero; words %d-%d %08x %08x %08x %08x %08x %08x %08x %08x (%g %g %g %g %g %g %g %g)", when,
         (unsigned long long)p->frame, (unsigned long long)p->key, p->st, p->binding, p->flags, (unsigned long long)p->addr, (unsigned long long)p->size, (unsigned long long)fence, nz, p->n, at, at + 7,
         w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
}
static void peek_line(const sb_peek *p, const char *when, uint64_t fence) {   // one line per DM_VK_SB_PEEK_AT window (the caller counted the first)
    int at[8], n = peek_ats("DM_VK_SB_PEEK_AT", at);
    for (int i = 0; i < n; i++) if (i == 0 || peek_room()) peek_line1(p, when, fence, at[i]); else break;
}
static void peek_done(void *arg) {
    for (sb_peek *p = arg, *nx; p; p = nx) {
        nx = p->next;
        if (cpu_read(p->addr, p->w, (size_t)p->n * 4) && peek_room()) peek_line(p, "done", p->fence);
        free(p);
    }
}
void vka_draw_peek_commit(uint64_t fence) { sb_peek *p = g_peek; g_peek = NULL; for (sb_peek *q = p; q; q = q->next) q->fence = fence; if (p) vka_after(fence, peek_done, p); }
// DM_VK_LATE_WRITE=<KiB> (diagnostic, vka_late_write.h): the first KiB of every uniform, storage and vertex buffer a draw or dispatch reads, kept when it is recorded and compared when
// its GPU work ends, before the game is told: `late write` names what the CPU changed in between. A line for the 1st to 8th change of a shader's binding, then for each power of two;
// a total every 512 fences. For telling whether a one-frame fault is data the game reused too early (or we read too late)
static int late_read(uint64_t addr, void *out, size_t n) { return vka_addr(addr, n, NULL, NULL, NULL) ? (memcpy(out, (const void *)(uintptr_t)addr, n), 1) : !plat_mem_read(addr, out, n); }
static void late_note(uint64_t key, int st, int binding, uint64_t addr, uint64_t size) {
    int kib = g_de.late_write; if (kib <= 0) return;
    uint64_t vka_frame(void); uint32_t max = (uint32_t)(kib > 1024 ? 1024 : kib) << 10; VkBuffer b; VkDeviceSize o;
    uint64_t run = vka_addr_run(addr, size && size < max ? size : max, &b, &o);
    lw_note(addr, run ? run : size, max, key, st, binding, vka_frame(), now_ns(), vka_rp_gate_last(), 0, cpu_read);
}
// Guest bytes the host copies while it records (LH_, below): behind a closed gate the game may still write them, and the copy keeps the old ones
static void late_host(int what, uint64_t id, uint64_t addr, uint64_t size) {
    int kib = VKA_ENV("DM_VK_LATE_WRITE", 0); if (kib <= 0) return;
    uint64_t vka_frame(void), g = vka_rp_gate_last();
    if (g) lw_note(addr, size, (uint32_t)(kib > 1024 ? 1024 : kib) << 10, id, 200, what, vka_frame(), now_ns(), g, 1, late_read);
}
void vka_late_host_tex(uint64_t serial, const void *mem, uint64_t size) { late_host(LH_TEX, serial, (uint64_t)(uintptr_t)mem, size); }
static void late_hit(const lw_rec *r, uint32_t off, uint32_t was, uint32_t now, uint32_t words) {   // (under late_mu: the completion thread, or the one that opens a gate)
    static struct { uint64_t h; uint32_t n; } seen[4096]; uint64_t h = ((r->key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->st << 40) ^ (uint64_t)(uint32_t)r->binding) | 1; uint32_t i = (uint32_t)(h ^ h >> 29) & 4095, k = 0;
    while (seen[i].h && seen[i].h != h && k++ < 4096) i = (i + 1) & 4095;
    if (k > 4096) return;
    seen[i].h = h; uint32_t n = ++seen[i].n; if (n > 8 && (n & (n - 1))) return;
    float f[2]; memcpy(&f[0], &was, 4); memcpy(&f[1], &now, 4);
    if (r->host) {
        static const char *const what[] = {"constants gathered from pages apart", "constants under inline updates", "constants copied for their alignment", "indices", "a draw count", "bindings read from memory", "a texture"};
        VRED("host copy too early: frame %llu fence %llu %s (%#llx) addr %#llx+%#x of %#x: %08x -> %08x (%g -> %g), %u words written before its gate opened%s, %.2f ms after the copy; time %u for this one", (unsigned long long)r->frame,
             (unsigned long long)r->fence, what[r->binding], (unsigned long long)r->key, (unsigned long long)r->addr, off, r->n, was, now, f[0], f[1], words, lw_is_gpu(r->addr + off) ? " (the GPU writes in this block too)" : "", (double)(now_ns() - r->ns) / 1e6, n);
        return;
    }
    VLOG("late write: frame %llu fence %llu shader %016llx stage %d binding %d addr %#llx+%#x of %#x: %08x -> %08x (%g -> %g), %u words changed within %.2f ms of recording; change %u of this binding", (unsigned long long)r->frame,
         (unsigned long long)r->fence, (unsigned long long)r->key, r->st, r->binding, (unsigned long long)r->addr, off, r->n, was, now, f[0], f[1], words, (double)(now_ns() - r->ns) / 1e6, n);
}
void vka_late_gpu(uint64_t addr, uint64_t n) { if (VKA_ENV("DM_VK_LATE_WRITE", 0) > 0) lw_gpu(addr, n); }
void vka_late_commit(uint64_t fence) { if (VKA_ENV("DM_VK_LATE_WRITE", 0) > 0) lw_commit(fence); }
static pthread_mutex_t late_mu = PTHREAD_MUTEX_INITIALIZER;
static void late_hit_locked(const lw_rec *r, uint32_t off, uint32_t was, uint32_t now, uint32_t words) { pthread_mutex_lock(&late_mu); late_hit(r, off, was, now, words); pthread_mutex_unlock(&late_mu); }
void vka_late_gate(uint64_t gate) { if (VKA_ENV("DM_VK_LATE_WRITE", 0) > 0) lw_gate(gate, late_read, late_hit_locked); }
void vka_late_check(uint64_t done) {
    if (VKA_ENV("DM_VK_LATE_WRITE", 0) <= 0) return;
    lw_check(done, late_read, late_hit_locked);
    static uint64_t next; if (!LW.ranges || done < next) return;   // the first line says the check runs
    next = done + 512;
    VLOG("late write: total at fence %llu: %llu ranges, %llu MiB compared, %llu changed by the CPU, %llu left out (memory limit), %llu not readable; %llu written by the game before their gate opened (allowed); host copies behind a closed gate %llu, too early %llu", (unsigned long long)done, (unsigned long long)LW.ranges,
         (unsigned long long)(LW.bytes >> 20), (unsigned long long)LW.changed, (unsigned long long)LW.dropped, (unsigned long long)LW.unread, (unsigned long long)LW.filled, (unsigned long long)LW.hosts, (unsigned long long)LW.early);
}
// DM_VK_RANGE_WATCH=<hex addr>[+<hex bytes>] (diagnostic, default 16 bytes, at most 64): who writes those guest bytes, whatever the path (a storage binding, a store through a
// loaded address, a copy, a fill, inline data). In DM_VK_RANGE_WATCH_FRAMES (default 3) frames from DM_VK_RANGE_WATCH_FROM, the GPU copies the range into a slot of its own
// before the submission's first dispatch or transfer (vka_rw_pre) and after each one (vka_rw_point); once the submission is done, every step that changed the bytes is logged with its
// shader key or transfer (`range watch`), then the bytes the CPU reads. Draws are not separated: what a draw writes shows at the next step or the submission's end ('e')
enum { RW_SLOTS = 192, RW_SUBS = 8 };
typedef struct { vka_span s; uint64_t frame, fence, addr; int n, len, busy; uint8_t rec[64]; struct { uint64_t key, a, b; char kind; } ev[RW_SLOTS]; } rw_sub;
static rw_sub g_rws[RW_SUBS], *g_rwc; static _Atomic int g_rw_lines;
// The range is parsed again when a switch changes (vka_env_gen): live, so a buffer whose address moves from launch to launch can be watched once a peek has named it
static int rw_range(uint64_t *addr, int *len) {
    static uint64_t a; static int n; static uint32_t gen = ~0u;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { const char *q = getenv("DM_VK_RANGE_WATCH"); char *e = NULL; a = q ? strtoull(q, &e, 16) : 0; n = 0;
        if (a) { n = e && *e == '+' ? (int)strtol(e + 1, NULL, 16) : 16; if (n <= 0) n = 16; if (n > 64) n = 64; n = (n + 3) & ~3; }
        gen = g; }
    *addr = a; *len = n; return n > 0;
}
static void rw_copy(VkCommandBuffer cb, rw_sub *w, uint64_t addr) {
    VkBuffer b; VkDeviceSize o; if (!vka_addr(addr, (uint64_t)w->len, &b, &o, NULL)) return;
    VkBufferCopy c = {o, w->s.off + (VkDeviceSize)w->n * 64, (VkDeviceSize)w->len}; vk.vkCmdCopyBuffer(cb, b, w->s.buf, 1, &c); vka_barrier(cb);
}
static int rw_on(VkCommandBuffer cb, uint64_t *addr, int *len) {
    uint64_t vka_frame(void);
    if (!cb || !rw_range(addr, len)) return 0;
    uint64_t f = vka_frame(), from = (uint64_t)VKA_ENV("DM_VK_RANGE_WATCH_FROM", 0);
    return f >= from && f < from + (uint64_t)VKA_ENV("DM_VK_RANGE_WATCH_FRAMES", 3);
}
// Before a dispatch or transfer: the submission's first one takes a slot set and copies the bytes before it (slot 0)
void vka_rw_pre(VkCommandBuffer cb) {
    uint64_t addr, vka_frame(void); int len; if (g_rwc || !rw_on(cb, &addr, &len)) return;
    for (int i = 0; i < RW_SUBS && !g_rwc; i++) if (!__atomic_load_n(&g_rws[i].busy, __ATOMIC_ACQUIRE)) g_rwc = &g_rws[i];
    if (!g_rwc) return;   // all in flight: this submission is not followed
    if (!g_rwc->s.ptr && !vka_static((VkDeviceSize)RW_SLOTS * 64, 64, &g_rwc->s)) { g_rwc = NULL; return; }
    g_rwc->busy = 1; g_rwc->n = 0; g_rwc->len = len; g_rwc->addr = addr; g_rwc->frame = vka_frame(); cpu_read(addr, g_rwc->rec, (size_t)len);
    g_rwc->ev[0].kind = 's'; vka_barrier(cb); rw_copy(cb, g_rwc, addr); g_rwc->n = 1;
}
// After a dispatch (kind 'd', key: its shader) or a transfer ('c' copy a -> b, 'f' fill of b, 'u' inline data into b, 't' a texture's bytes written into b) that the replay recorded into cb
void vka_rw_point(VkCommandBuffer cb, char kind, uint64_t key, uint64_t a, uint64_t b) {
    uint64_t addr; int len; if (!g_rwc || !rw_on(cb, &addr, &len) || g_rwc->n >= RW_SLOTS) return;
    g_rwc->ev[g_rwc->n].kind = kind; g_rwc->ev[g_rwc->n].key = key; g_rwc->ev[g_rwc->n].a = a; g_rwc->ev[g_rwc->n].b = b;
    vka_barrier(cb); rw_copy(cb, g_rwc, addr); g_rwc->n++;
}
static void rw_hex(const uint8_t *p, int n, char *o) { for (int i = 0; i < n; i += 4) { uint32_t v; memcpy(&v, p + i, 4); o += sprintf(o, "%s%08x", i ? " " : "", v); } }
static void rw_done(void *arg) {   // a submission whose bytes no step changed, which the CPU reads as the GPU left them and as it read them when recorded, is not logged
    rw_sub *w = arg; uint64_t addr = w->addr;
    char h[64 * 9 + 8], h2[64 * 9 + 8], fl[160]; uint8_t now[64];
    int any = 0; for (int i = 1; i < w->n && !any; i++) any = memcmp(w->s.ptr + (size_t)i * 64, w->s.ptr + (size_t)(i - 1) * 64, (size_t)w->len) != 0;
    int rd = cpu_read(addr, now, (size_t)w->len), last = w->n - 1;
    if (!any && rd && !memcmp(now, w->s.ptr + (size_t)last * 64, (size_t)w->len) && !memcmp(now, w->rec, (size_t)w->len)) { __atomic_store_n(&w->busy, 0, __ATOMIC_RELEASE); return; }
    if (atomic_fetch_add(&g_rw_lines, 1) < VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) { rw_hex(w->rec, w->len, h); rw_hex(w->s.ptr, w->len, h2);
        VLOG("range watch: frame %llu fence %llu: %d steps; at recording the CPU read %s, the GPU before the first step %s", (unsigned long long)w->frame, (unsigned long long)w->fence, w->n - 1, h, h2); }
    for (int i = 1; i < w->n; i++) {
        const uint8_t *p = w->s.ptr + (size_t)i * 64, *q = p - 64;
        if (!memcmp(p, q, (size_t)w->len) || atomic_fetch_add(&g_rw_lines, 1) >= VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) continue;
        rw_hex(p, w->len, h); fl[0] = 0; for (int j = 0; j < w->len / 4 && j < 8; j++) { float x; memcpy(&x, p + 4 * j, 4); snprintf(fl + strlen(fl), sizeof fl - strlen(fl), "%s%g", j ? " " : "", x); }
        if (w->ev[i].kind == 'd') VLOG("range watch: frame %llu step %d dispatch of %016llx wrote %s (%s)", (unsigned long long)w->frame, i, (unsigned long long)w->ev[i].key, h, fl);
        else if (w->ev[i].kind == 'e') VLOG("range watch: frame %llu step %d the submission's end (draws since the last step) wrote %s (%s)", (unsigned long long)w->frame, i, h, fl);
        else VLOG("range watch: frame %llu step %d %s %#llx -> %#llx wrote %s (%s)", (unsigned long long)w->frame, i, w->ev[i].kind == 'c' ? "copy" : w->ev[i].kind == 'f' ? "fill" : w->ev[i].kind == 'u' ? "inline data" : "texture to buffer",
                  (unsigned long long)w->ev[i].a, (unsigned long long)w->ev[i].b, h, fl);
    }
    if (rd && atomic_fetch_add(&g_rw_lines, 1) < VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) { rw_hex(now, w->len, h);
        VLOG("range watch: frame %llu fence %llu done: the CPU reads %s", (unsigned long long)w->frame, (unsigned long long)w->fence, h); }
    __atomic_store_n(&w->busy, 0, __ATOMIC_RELEASE);
}
void vka_rw_commit(uint64_t fence) { rw_sub *w = g_rwc; g_rwc = NULL; if (w) { w->fence = fence; vka_after(fence, rw_done, w); } }
// DM_VK_SB_WATCH=1 with DM_VK_SB_PEEK (diagnostic): the storage buffers the peeked shaders may write are watched, and every other shader's uniform or storage buffer binding
// over one of them is logged once (shader, stage, binding, uniform or storage, its range and whether a uniform buffer is bound in place or as a copy of the CPU's bytes), to
// find who consumes what the peeked shaders leave (agl's scene analysis). Reads through raw global memory or loaded addresses are not seen
static struct { uint64_t key, lo, hi; } g_sbw[64]; static _Atomic int g_nsbw;
static void sb_watch_add(uint64_t key, const vka_res *r) {
    if (!VKA_ENV("DM_VK_SB_WATCH", 0) || !(r->flags & DMSH_VK_BF_RW)) return;
    uint64_t lo = r->addr, hi = r->addr + (r->size ? r->size : 256);
    int n = atomic_load(&g_nsbw); for (int i = 0; i < n; i++) if (g_sbw[i].lo == lo && g_sbw[i].hi == hi) return;
    if (n >= 64) return;
    g_sbw[n].key = key; g_sbw[n].lo = lo; g_sbw[n].hi = hi; atomic_store(&g_nsbw, n + 1);   // (the recording thread only)
    VLOG("sb watch: shader %016llx binding %u writes %#llx-%#llx: watched", (unsigned long long)key, r->binding, (unsigned long long)lo, (unsigned long long)hi);
}
static int tex_peek_new(uint64_t h);
static void sb_watch_use(uint64_t key, int st, const vka_res *r, int storage, const VkDescriptorBufferInfo *bi) {
    int n = V.replay_hot ? atomic_load_explicit(&g_nsbw, memory_order_relaxed) : atomic_load(&g_nsbw); if (!n) return;
    uint64_t lo = r->addr, hi = r->addr + (r->size ? r->size : 65536);
    for (int i = 0; i < n; i++) {
        if (g_sbw[i].key == key || lo >= g_sbw[i].hi || hi <= g_sbw[i].lo) continue;
        if (!tex_peek_new(~((key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->binding << 48) ^ ((uint64_t)i << 32) ^ ((uint64_t)st << 40) ^ (uint64_t)storage))) continue;
        VkBuffer b; VkDeviceSize o; int inplace = 0;
        if (!storage && bi) inplace = vka_addr_run(r->addr, 1, &b, &o) && bi->buffer == b;
        uint64_t vka_frame(void);
        VLOG("sb watch: frame %llu shader %016llx stage %d binding %u %s %#llx size %#llx flags %#x reads what %016llx writes at %#llx-%#llx", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding,
             storage ? "storage" : inplace ? "uniform (in place)" : "uniform (a copy of the CPU's bytes)", (unsigned long long)r->addr, (unsigned long long)r->size, r->flags,
             (unsigned long long)g_sbw[i].key, (unsigned long long)g_sbw[i].lo, (unsigned long long)g_sbw[i].hi);
    }
}
// DM_VK_GMEM_REACH=<MiB> (diagnostic, with DM_VK_SB_PEEK): each 64-bit word of a peeked buffer's first 32 words that lies in a placed segment is taken as a pointer the
// shader loads (raw global memory, the GMEM_MAP table's search), and that pointer and the given MiB after it (a 64 KiB step) are classified as the table finds them: in no
// segment, by the hint of its 2 MiB chunk, by a search of the whole table, or also by a 6-step search (entries 0..63 only: libraries built before e5c087f6, whose
// simplify_helpers cut the search, docs/reference/shaders.md "Global memory at an address loaded from memory"). Logged as `gmem reach`
static void gmem_reach(uint64_t key, const sb_peek *p) {
    static int span = -1; if (span < 0) span = VKA_ENV("DM_VK_GMEM_REACH", 0);
    if (span <= 0) return;
    static uint64_t lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES];
    static uint32_t slot[DMSH_GMEM_MAP_ENTRIES];   // the hint each slot holds as gmem_map writes it: chunk << 13 | entry
    int k = vka_mem_chunks(lo, hi, bda, DMSH_GMEM_MAP_ENTRIES - 1);
    memset(slot, 0, sizeof slot);
    for (int i = 0; i < k; i++) {
        uint64_t sz = 1ull << DMSH_GMEM_HINT_SHIFT, first = (lo[i] + sz - 1) >> DMSH_GMEM_HINT_SHIFT, last = hi[i] >> DMSH_GMEM_HINT_SHIFT;
        for (uint64_t c = first; c < last && c < (1ull << (32 - 13)); c++) slot[c % DMSH_GMEM_MAP_ENTRIES] = (uint32_t)(c << 13 | (unsigned)(i + 1));
    }
    #define SEG(a, out) do { int l_ = 0, h_ = k - 1; out = -1; while (l_ <= h_) { int m_ = (l_ + h_) / 2; if ((a) < lo[m_]) h_ = m_ - 1; else if ((a) >= hi[m_]) l_ = m_ + 1; else { out = m_; break; } } } while (0)
    for (int w = 0; w + 1 < p->n && w < 32; w += 2) {
        uint64_t ptr = (uint64_t)p->w[w] | (uint64_t)p->w[w + 1] << 32; int s0; SEG(ptr, s0);
        if (s0 < 0) continue;
        int none = 0, hint = 0, srch6 = 0, lost = 0, n = 0, maxe = 0;
        for (uint64_t a = ptr; a < ptr + ((uint64_t)span << 20); a += 1u << 16, n++) {
            int s; SEG(a, s);
            if (s < 0) { none++; continue; }
            uint64_t c = a >> DMSH_GMEM_HINT_SHIFT; uint32_t h = slot[c % DMSH_GMEM_MAP_ENTRIES];
            int e = s + 1; if (e > maxe) maxe = e;
            if ((h & 8191) == (uint32_t)e && (h >> 13) == (uint32_t)c && (a >> 32) < 256) hint++;
            else if (e <= 63) srch6++;
            else lost++;
        }
        VLOG("gmem reach: frame %llu shader %016llx binding %d word %d pointer %#llx: table entry %d of %d (segment %#llx-%#llx); its %d MiB in 64 KiB steps: %d in no segment, %d by the hint, %d by a 6-step search, %d only by the whole-table search (entries up to %d)",
             (unsigned long long)p->frame, (unsigned long long)key, p->binding, w, (unsigned long long)ptr, s0 + 1, k, (unsigned long long)lo[s0], (unsigned long long)hi[s0], span, none, hint, srch6, lost, maxe);
    }
    #undef SEG
}
static void sb_peek_note(uint64_t key, int st, const vka_res *r) {
    static uint64_t keys[64]; static int nk = -1;
    if (nk < 0) { nk = 0; for (const char *q = getenv("DM_VK_SB_PEEK"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    int hit = 0; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    if (hit) sb_watch_add(key, r);
    if (!hit || atomic_load(&g_peek_lines) >= VKA_ENV("DM_VK_SB_PEEK_LINES", 200)) return;
    uint64_t vka_frame(void);
    if (vka_frame() < (uint64_t)VKA_ENV("DM_VK_SB_PEEK_FROM", 0)) return;   // not yet: the lines are kept for the frames asked for
    sb_peek *p = calloc(1, sizeof *p); if (!p) return;
    p->key = key; p->addr = r->addr; p->size = r->size; p->frame = vka_frame(); p->st = st; p->binding = (int)r->binding; p->flags = (int)r->flags;
    p->n = r->size && r->size < 256 ? (int)(r->size / 4) : 64;
    if (!cpu_read(p->addr, p->w, (size_t)p->n * 4)) { free(p); return; }
    if (peek_room()) { peek_line(p, "recorded", 0); gmem_reach(key, p); }
    p->next = g_peek; g_peek = p;
}
// DM_VK_UB_PEEK=<hex key>[,…] (diagnostic): the uniform buffers (constant buffers) those shaders' draws and dispatches bind from guest memory, as the CPU sees them when
// recorded: 16 words from word DM_VK_UB_PEEK_AT (default 0) as hex and float, to check a pass's parameters (a tone map's curve, a colour matrix). Shares DM_VK_SB_PEEK_FROM / _LINES
static void ub_peek_note(uint64_t key, int st, const vka_res *r) {
    static uint64_t keys[64]; static int nk = -1;
    if (nk < 0) { nk = 0; for (const char *q = getenv("DM_VK_UB_PEEK"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    int hit = 0; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    uint64_t vka_frame(void);
    if (!hit || vka_frame() < (uint64_t)VKA_ENV("DM_VK_SB_PEEK_FROM", 0) || !peek_room()) return;
    int ats[8], na = peek_ats("DM_VK_UB_PEEK_AT", ats);   // one line per window, each counted
    for (int i = 0; i < na; i++) {
        if (i && !peek_room()) return;
        int at = ats[i];
        uint32_t w[16]; float f[16];
        if (!cpu_read(r->addr + (uint64_t)at * 4, w, sizeof w)) { VLOG("ub peek: frame %llu shader %016llx stage %d binding %u addr %#llx: not readable", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, (unsigned long long)r->addr); return; }
        memcpy(f, w, sizeof f);
        VLOG("ub peek: frame %llu shader %016llx stage %d binding %u addr %#llx size %#llx words %d-%d %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x"
             " (%g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g)", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, (unsigned long long)r->addr, (unsigned long long)r->size, at, at + 15,
             w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15],
             f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
    }
}
// DM_VK_TEX_PEEK=<hex key>[,…] or `all` (diagnostic): each texture and image binding of those shaders' draws and dispatches (texture ID, what it stands for, its storage and its
// image, the view made or none), and the render targets of every pass that opens (rt_peek), to follow which textures share an image (a cube probe's faces and the lighting
// that samples it). The first DM_VK_TEX_PEEK_LINES (default 400) lines from frame DM_VK_TEX_PEEK_FROM (default 0)
static _Atomic int g_tpeek_lines;
static int tex_peek_on(uint64_t key) {
    static uint64_t keys[64]; static int nk = -1, all;
    if (nk < 0) { int n = 0; const char *q = getenv("DM_VK_TEX_PEEK");
        if (q && !strcmp(q, "all")) all = 1;
        else for (; q && *q && n < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[n++] = k; q = *e == ',' ? e + 1 : e; }
        nk = n; }
    if (!all && !nk) return 0;
    int hit = all || !key; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    uint64_t vka_frame(void);
    return hit && vka_frame() >= (uint64_t)VKA_ENV("DM_VK_TEX_PEEK_FROM", 0) && atomic_load(&g_tpeek_lines) < VKA_ENV("DM_VK_TEX_PEEK_LINES", 400);
}
static int tex_peek_room(void) { return atomic_fetch_add(&g_tpeek_lines, 1) < VKA_ENV("DM_VK_TEX_PEEK_LINES", 400); }
static int tex_peek_new(uint64_t h) {   // a line not logged yet (each binding, texture ID and outcome, each target and range: once a run)
    static _Atomic uint64_t seen[8192]; h |= 1;
    for (uint32_t i = (uint32_t)(h ^ h >> 29) & 8191, n = 0; n < 8192; i = (i + 1) & 8191, n++) {
        uint64_t o = 0; if (atomic_compare_exchange_strong(&seen[i], &o, h)) return 1;
        if (o == h) return 0;
    }
    return 0;
}
static void tex_peek(uint64_t key, int st, const vka_res *r, VkImageView v, int storage) {
    if (!tex_peek_on(key) || !tex_peek_new((key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->binding << 48) ^ ((uint64_t)(uint32_t)r->tid << 8) ^ (uint64_t)(v != 0) ^ ((uint64_t)st << 40)) || !tex_peek_room()) return;
    char why[400]; vka_tex_id_peek(r->tid, why, sizeof why);
    uint64_t vka_frame(void);
    VLOG("tex peek: frame %llu shader %016llx stage %d binding %u shape %#x%s texture ID %d sampler ID %d view %s: %s", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, r->dim,
         storage ? " (storage)" : "", r->tid, r->sid, v ? "made" : "none", why);
}
static void rt_peek(const char *what, int i, const tex_t *t, const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl) {
    if (!tex_peek_on(0) || !tex_peek_new((t->serial * 0xC2B2AE3D27D4EB4Full) ^ ((uint64_t)lv << 56) ^ ((uint64_t)l0 << 40) ^ ((uint64_t)nl << 24) ^ (uint64_t)(uint8_t)what[0]) || !tex_peek_room()) return;
    uint64_t vka_frame(void);
    VLOG("rt peek: frame %llu %s %d: serial %llu target %d format %#x %ux%ux%u levels %u mem %p; drawn level %u layers %u+%u; image serial %llu mem %p %ux%u layers %u levels %u", (unsigned long long)vka_frame(), what, i,
         (unsigned long long)t->serial, t->d.target, t->d.format, t->d.width, t->d.height, t->d.depth, t->d.levels, (void *)t->mem, lv, l0, nl,
         im ? (unsigned long long)im->serial : 0ULL, im ? (const void *)im->mem : NULL, im ? im->w : 0, im ? im->h : 0, im ? im->layers : 0, im ? im->levels : 0);
}
#if DM_SSBO_ORIGIN_DIAG
// Only the first failed zero-length storage descriptor. Use the same stage metadata
// as walk_all. Never read the source buffer again or assume zero means indirect.
static __attribute__((cold, noinline)) void ssbo_origin(const vka_shader *sh, int st, const vka_res *res) {
    static _Atomic int once;
    if (atomic_load_explicit(&once, memory_order_relaxed) ||
        atomic_exchange_explicit(&once, 1, memory_order_relaxed)) return;
    const dmsh_vk_bind *src = NULL;
    for (unsigned j = 0; j < sh->e->bind_count; j++) {
        const dmsh_vk_bind *b = &sh->b[j];
        if (b->set != DMSH_VK_SET_DRAW || b->binding != res->binding || b->desc != res->desc ||
            res->elem >= (b->count ? b->count : 1)) continue;
        if (src) { src = NULL; break; }
        src = b;
    }
    const char *name = "unresolved";
    if (src && src->reg >= 0 && !(src->flags & DMSH_VK_BF_NOSLOT)) {
        switch (src->kind) {
        case DMSH_VK_KIND_SBUF_UBO: name = src->reg == DMSH_PUSH_BANK - 3 ? "sbuf_push" : "sbuf_ubo"; break;
        case DMSH_VK_KIND_SBUF: name = "sbuf"; break;
        case DMSH_VK_KIND_UBO_PTR: name = "ubo_ptr"; break;
        case DMSH_VK_KIND_CBUF: name = "cbuf"; break;
        }
    }
    VRED("first size 0 storage miss shader %016llx stage %d binding %u elem %u source %s reg %d off %d rw %d fallback %s",
         (unsigned long long)sh->key, st, res->binding, res->elem, name, src ? src->reg : -1, src ? src->off : -1,
         !!(res->flags & DMSH_VK_BF_RW), V.null_desc ? "null" : "sink");
}
#endif
static __attribute__((cold, noinline)) void ssbo_unplaced(uint64_t addr, uint64_t size, int mapped) {
    static _Atomic int once;
    if (atomic_exchange(&once, 1)) return;
    extern const char *nvn_sparse_buffer_snapshot(uint64_t, uint64_t *);
    uint64_t gen;
    const char *page = nvn_sparse_buffer_snapshot(addr, &gen);
    VRED("storage buffer at %#llx is not in placed guest RAM: it is not bound (size %llu, sparse run %s, page now %s, mapping %llu)",
         (unsigned long long)addr, (unsigned long long)size, mapped ? "found" : "absent", page, (unsigned long long)gen);
}
// ponytail: only the first piece is marked as written for images over the same memory, as before views; mark every piece if a game samples what a split store wrote
static uint64_t ssbo_piece;   // bytes from *physical that are one physical piece (the last ssbo_desc)
static int ssbo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi, uint64_t *physical) {
    VkBuffer b; VkDeviceSize o;
    uint64_t want = size && size < V.sb_range ? size : V.sb_range;
    uint64_t run = vka_buffer_run(addr, want, &b, &o, physical);
    ssbo_piece = run;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    if (run && *physical != addr && run < want) {
        VkBuffer vb; VkDeviceSize vo;
        uint64_t all = vka_storage_view(addr, want, &vb, &vo);
        if (all > run) { *bi = (VkDescriptorBufferInfo){vb, vo, all}; return 1; }
        if (!size) {   // of unknown size: bound below as its first piece alone, what lies behind it reads 0
            static _Atomic uint64_t cuts; uint64_t k = atomic_fetch_add_explicit(&cuts, 1, memory_order_relaxed) + 1;
            if (k <= 16 || !(k & (k - 1)))
                VLOG("storage buffer cut to its first piece #%llu: frame %llu, %#llx, %llu bytes", (unsigned long long)k, (unsigned long long)vka_frame(), (unsigned long long)addr, (unsigned long long)run);
        }
    }
#endif
    if (run && *physical != addr && size && run < want) {
        VRED_ONCE("storage buffer at %#llx spans separate physical ranges: it is not bound", (unsigned long long)addr);
        return 0;
    }
    if (!run) { ssbo_unplaced(addr, size, *physical != addr); return 0; }
    *bi = (VkDescriptorBufferInfo){b, o, run}; return 1;
}
// Driver segments (c0, c2, the push bank) and raw global memory's table, kept from the last draw of this submission that filled them: a draw whose segment holds the same
// bytes binds the same scratch span (DM_VK_DRV_MEMO, live, default 1). Each draw used to fill a fresh 2.5 KB span per segment it reads (memset and fill into scratch, under
// the scratch lock: ~10 KB of writes a draw, ~80 MB a frame in DKB's level), so no two draws' pushes were ever the same and the push dedupe (push_same) never matched them.
// Graphics stages only: an indirect dispatch's counts are copied into its c0 by the GPU (vka_dispatch). A span lives until the submission's fence (vka_scratch_retire at
// its commit), so the memo is forgotten at each submission's start (vka_draw_sub_begin)
typedef struct { VkBuffer buf; VkDeviceSize off; } c0_at;
static vka_c2_src g_c2[VKA_NSTAGE];   // the handles g_dm[st][1].b was made from (kept across submissions: only the span is forgotten)
static struct { int valid; vka_span s; uint64_t k[4]; uint8_t b[DMSH_DRV_SIZE]; } g_dm[VKA_NSTAGE][3];   // k: what the bytes were filled from (drv_key)
static struct { int valid, count; uint64_t gen; vka_span s; } g_gm;
static struct { int valid; uint32_t ref; vka_span s; } g_sm_ref;   // the support buffer with the alpha test's reference (stage_writes)
extern int nvn_dirty_groups;   // (nvn_dirty.c)
static int g_drv_memo = 1, g_drv_stamp = 1; static uint64_t g_dm_hit, g_dm_miss, g_dm_stamp;
static void drv_memo_reset(void) { for (int st = 0; st < VKA_NSTAGE; st++) for (int b = 0; b < 3; b++) g_dm[st][b].valid = 0; g_gm.valid = 0; g_sm_ref.valid = 0; g_drv_memo = VKA_ENV("DM_VK_DRV_MEMO", 1); g_drv_stamp = VKA_ENV("DM_VK_DRV_STAMP", 1); nvn_dirty_groups = VKA_ENV("DM_VK_DIRTY_GROUPS", 0); }
// What a graphics stage's segment is filled from (vka_bind.c vka_drv_fill), as stamps and values: c0 from the stage's storage buffers, the base instance and the sample
// count; c2 from the stage's texture, sampler and image handles (and the pools' bases when the shader reads the pools); the push bank from the pushed constants. The same
// key as the memo's: the same bytes, so the draw binds the memo's span without filling the segment and comparing it (DM_VK_DRV_STAMP, live from the next submission,
// default 1; 0: filled and compared every draw, as before). A c2 fill and compare is ~0.3 us a stage on the Mac (its 2.5 KB, 300 handle words)
// A reconstructed depth draw uses the colour draw's mesh bindings and the saved fragment bindings.
static const vka_dstate *prepass_colour;
static const vka_dstate *stage_bindings(const vka_dstate *d, int st) {
    return prepass_colour && st != 1 ? prepass_colour : d;
}
static void drv_key(const vka_dstate *d, int st, int bi_, int pool, uint64_t k[4]) {
    k[3] = 0;
    if (bi_ == 0) { k[0] = d->s_ssbo[st]; k[1] = d->b.base_instance | (uint64_t)d->b.draw_number << 32; k[2] = d->b.samples | (uint64_t)d->b.mesh_groups[0] << 32; k[3] = d->b.mesh_groups[1] | (uint64_t)d->b.mesh_groups[2] << 32;
                   if (st == 1 && d->b.own_pos) { k[2] |= 1ull << 63; memcpy(&k[3], d->b.sample_pos, 8); } }
    else if (bi_ == 1) { k[0] = d->s_tex[st]; k[1] = pool ? (uint64_t)(uint32_t)d->b.tex_base | (uint64_t)(uint32_t)d->b.samp_base << 32 : 0; k[2] = (uint64_t)(pool != 0); }
    else { k[0] = d->s_push; k[1] = k[2] = 0; }
}
void vka_drv_fill_stage(const vka_bstate *, int, int, int, uint8_t *, int);
// AMapC0 places the compute image table and the remaining driver data in c2.
// A separate texture table, when present, bounds the translated tail.
static void compute_driver_tail(const vka_dstate *d, uint8_t *dst) {
    if (!d->cprog || !((d->b.message_bound & (1u << 5)) | d->b.accel_bound[5])) return;
    nvn_compute_tail t = nvn_prog_compute_tail(d->cprog);
    if (!t.tag) return;
    unsigned end = DMSH_C2_ROW * (t.images + t.accel), off = DMSH_C2_IMG + end;
    unsigned room = t.room_lo | (unsigned)t.room_hi << 8;
    unsigned limit = t.separate ? DMSH_C2_SEPTEX : DMSH_C2_SAMP;
    if (d->b.accel_bound[5] && t.accel) {
        if (t.accel > 32 || off > limit || end > room) {
            VRED_ONCE("compute acceleration rows outside translated driver layout");
            return;
        }
        memcpy(dst + off - 8u * t.accel, d->b.accel[5], 8u * t.accel);
    }
    if (!(d->b.message_bound & (1u << 5)) || !t.message) return;
    if (off + 16 > limit || end + 16 > room) {
        VRED_ONCE("compute message row outside translated driver layout");
        return;
    }
    memcpy(dst + off, &d->b.message[5], 16);
}
// What c0 says about the draw itself, kept in the binding state for vka_drv_fill_stage
void vka_draw_words(vka_bstate *b, const p_draw *dw, const p_draw_idx *di) {
    b->base_instance = (uint32_t)(dw ? dw->base_instance : di->base_instance);
    b->draw_number = (uint32_t)(dw ? dw->mdi_i : di->mdi_i);
    uint32_t yz = dw && dw->prim == NVN_PRIM_MESH && dw->instances > 0 ? (uint32_t)dw->instances : 0, y = yz & 0xffff, z = yz >> 16;
    b->mesh_groups[0] = y && z ? (uint32_t)dw->count / (y * z) : 0; b->mesh_groups[1] = z ? y : 0; b->mesh_groups[2] = z;
}
static const c0_at *g_mesh_c0;   // by stage - 6: the c0 of an indirect mesh draw in three dimensions, its counts copied in by the GPU (vka_memu_draw.inc); buf 0: none
static int drv_seg(const vka_dstate *d, int st, int bank, int pool, VkDescriptorBufferInfo *bi, c0_at *c0) {
    if (bank == 2) d = stage_bindings(d, st);
    size_t sz = vka_drv_size(st, bank); vka_span s;
    if (g_mesh_c0 && bank == 0 && (st == 6 || st == 7) && g_mesh_c0[st - 6].buf) { *bi = (VkDescriptorBufferInfo){g_mesh_c0[st - 6].buf, g_mesh_c0[st - 6].off, sz}; return 1; }
    // One memo slot per segment kind: c0, c2 and the push bank. Any other driver bank (an all-zero c17-style read of DMSH_DRV_SIZE bytes) takes the fill below: sharing
    // the push bank's slot, an all-zero push block matched it and the 0x100-byte span was bound with a 0xA00-byte range (other draws' scratch, or past the buffer)
    int bi_ = bank == 0 ? 0 : bank == 2 ? 1 : bank == DMSH_PUSH_BANK ? 2 : -1;
    if (g_drv_memo && bi_ >= 0 && st != 5 && sz <= DMSH_DRV_SIZE) {
        static uint8_t tmp[DMSH_DRV_SIZE];
        typeof(g_dm[0][0]) *m = &g_dm[st][bi_];
        uint64_t key[4]; drv_key(d, st, bi_, pool, key);
        if (g_drv_stamp && m->valid && !memcmp(m->k, key, sizeof key)) { g_dm_hit++; g_dm_stamp++; *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz}; return 1; }
        if (bi_ == 1 && VKA_ENV("DM_VK_DRV_ROWS", 0)) {   // (live; by default all of c2 is filled and compared, as below: the rows gave no speed on a Thor)
            if (vka_drv_c2(&d->b, st, pool, !(d->s_tex[st] & RECORDED_HANDLES), &g_c2[st], m->b)) m->valid = 0;
            memcpy(m->k, key, sizeof key);
            if (!m->valid) {
                if (!vka_scratch(sz, V.ub_align, &s)) return 0;
                memcpy(s.ptr, m->b, sz); m->s = s; m->valid = 1; g_dm_miss++;
            } else g_dm_hit++;
            *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz};
            return 1;
        }
        if (bi_ == 1) g_c2[st].valid = 0;
        vka_drv_fill_stage(&d->b, st, bank, pool, tmp, !(d->s_tex[st] & RECORDED_HANDLES));
        if (m->valid && !memcmp(m->b, tmp, sz)) { memcpy(m->k, key, sizeof key); g_dm_hit++; *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz}; return 1; }
        if (!vka_scratch(sz, V.ub_align, &s)) return 0;
        memcpy(s.ptr, tmp, sz); memcpy(m->b, tmp, sz); memcpy(m->k, key, sizeof key); m->s = s; m->valid = 1; g_dm_miss++;
        *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz};
        return 1;
    }
    if (!vka_scratch(sz, V.ub_align, &s)) return 0;
    vka_drv_fill_stage(&d->b, st, bank, pool, s.ptr, !(d->s_tex[st] & RECORDED_HANDLES));
    if (st == 5 && bank == 2) compute_driver_tail(d, s.ptr);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz};
    if (bank == 0 && c0) { c0->buf = s.buf; c0->off = s.off; }
    return 1;
}
// Raw global memory's table (dmsh_abi.h DMSH_GMEM_MAP_*): entry 0 empty (its last 8 bytes: the sink, vka_mem_sink), then the placed chunks and the sparse pools' mapped runs by address with delta = device address - guest address, unused entries at ~0,
// and the chunks' lookup hints in word 6 (vka_gmem.h)
// (kept while no segment or sparse mapping comes or goes: vka_mem_gen, nvn_sparse_gen, and DM_VK_DRV_MEMO)
uint64_t vka_mem_gen(void); uint64_t nvn_sparse_gen(void);
static int gmem_map(VkDescriptorBufferInfo *bi) {
    size_t n = (size_t)DMSH_GMEM_MAP_ENTRIES * DMSH_GMEM_MAP_ENTRY;
    uint64_t gen = vka_mem_gen() + nvn_sparse_gen();   // both only grow, so the sum stands only while both do
    if (g_drv_memo && g_gm.valid && g_gm.gen == gen) { *bi = (VkDescriptorBufferInfo){g_gm.s.buf, g_gm.s.off, n}; return 1; }
    // Across submissions too: the table is 256 KB and its rows a walk of every sparse pool's pages, and PRAGMATA has 26 submissions a frame. A table is written again only
    // once the last submission that read it is done; with none free, this submission gets a scratch one
    static struct { vka_span s; uint64_t gen, fence; int count, made; } kept[4]; static int failed;
    uint64_t fence = vka_rp_fence(), done = vka_done(); int at = -1;
    if (g_drv_memo && !failed) for (int i = 0; i < 4; i++) {
        if (kept[i].made && kept[i].gen == gen) {
            if (fence > kept[i].fence) kept[i].fence = fence;   // (a parked submission goes on with a lower one)
            g_gm.valid = 1; g_gm.count = kept[i].count; g_gm.gen = gen; g_gm.s = kept[i].s;
            *bi = (VkDescriptorBufferInfo){g_gm.s.buf, g_gm.s.off, n}; return 1;
        }
        if (kept[i].fence <= done && (at < 0 || kept[i].fence < kept[at].fence)) at = i;   // (never used: fence 0)
    }
    vka_span s;
    if (at >= 0 && !kept[at].s.ptr && !vka_static(n, V.sb_align, &kept[at].s)) { failed = 1; at = -1; }
    if (at >= 0) { s = kept[at].s; kept[at].made = 0; }
    else if (!vka_scratch(n, V.sb_align, &s)) return 0;
    memset(s.ptr, 0xff, n); memset(s.ptr, 0, DMSH_GMEM_MAP_ENTRY);
    { uint64_t sink = vka_mem_sink(); memcpy(s.ptr + 24, &sink, 8); }   // entry 0's last words: where an access in no pool goes (vk_android_spv.py gmem_sink)
    static uint64_t lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES];
    int k = vka_mem_chunks(lo, hi, bda, DMSH_GMEM_MAP_ENTRIES - 1);
    for (int i = 0; i < k && i + 1 < DMSH_GMEM_MAP_ENTRIES; i++) { uint64_t e[4] = {lo[i], hi[i], bda[i] - lo[i], 0}; memcpy(s.ptr + (size_t)(i + 1) * DMSH_GMEM_MAP_ENTRY, e, sizeof e); }
    vka_gmem_hints(s.ptr, lo, hi, k);   // the 2 MiB chunks' lookup hints, none at entry 0 (the sink's words: vka_gmem.h)
    g_gm.valid = 1; g_gm.count = k; g_gm.gen = gen; g_gm.s = s;   // (a segment that came between the read of gen and the table: the next draw sees a new gen and builds it again)
    if (at >= 0) { kept[at].gen = gen; kept[at].fence = fence; kept[at].count = k; kept[at].made = 1; }
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, n}; return 1;
}
// A compute program's shared memory past the device's limit (DMSH_VK_KIND_SHARED_SPILL; Ryujinx StructuredIr/SharedSpillInfo.cs): one buffer for the process
// (DM_VK_SHARED_SPILL_MB, default 16 MiB, at least one slice), reused by every such dispatch: each dispatch ends with a barrier (vka_dispatch), so the next one finds it free.
// A dispatch binds slices for as many workgroups as it has, or as the buffer holds; workgroup w takes slice w mod the slices bound. A dispatch with more workgroups than
// that runs in parts (vkCmdDispatchBase, a barrier between them), each part's linear indices a contiguous run no longer than the slices, so no two workgroups that may run
// at once share a slice. An indirect dispatch's group count is known only on the GPU: it gets the whole buffer (open: correct while no two workgroups the buffer's slice
// count apart run at once, which in-order workgroup launch makes very likely but Vulkan does not promise)
static vka_span g_spill; static VkDeviceSize g_spill_cap, g_spill_range;
static uint32_t spill_bytes(const vka_shader *cs) {
    for (unsigned i = 0; i < cs->e->bind_count; i++) if (cs->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) return cs->b[i].bytes;
    return 0;
}
static int spill_buf(uint32_t slice) {
    static int failed;
    if (!g_spill.buf && !failed) {   // made once, at the first such dispatch (one try: a failure is logged once and their dispatches are skipped)
        VkDeviceSize cap = (VkDeviceSize)VKA_ENV("DM_VK_SHARED_SPILL_MB", 16) << 20, lim = V.props.limits.maxStorageBufferRange;
        if (lim && cap > lim) cap = lim;
        if (cap < (VkDeviceSize)DMSH_VK_SHARED_MAX * 2) cap = (VkDeviceSize)DMSH_VK_SHARED_MAX * 2;   // at least one slice of any program the build moves (they declare under twice the limit)
        if ((lim && cap > lim) || !vka_static(cap, V.sb_align, &g_spill)) { failed = 1; g_spill.buf = VK_NULL_HANDLE; VRED("no shared memory spill buffer of %llu bytes", (unsigned long long)cap); return 0; }
        g_spill_cap = cap;
        VLOGQ(draw, "shared memory spill buffer: %llu KiB (%llu slices of the first program's %u bytes)", (unsigned long long)(cap >> 10), (unsigned long long)(cap / slice), slice);
    }
    return g_spill.buf && g_spill_cap >= slice;
}
static void spill_dispatch(uint32_t x, uint32_t y, uint32_t z, uint64_t ns) {
    int first = 1;
    #define PART(bx, by, bz, cx, cy, cz) do { if (!first) vka_barrier(g_cb); first = 0; vk.vkCmdDispatchBase(g_cb, bx, by, bz, cx, cy, cz); } while (0)
    #define MIN(a, b) ((a) < (b) ? (a) : (b))
    if ((uint64_t)x * y <= ns) { uint32_t c = (uint32_t)(ns / ((uint64_t)x * y)); for (uint32_t z0 = 0; z0 < z; z0 += c) PART(0, 0, z0, x, y, MIN(c, z - z0)); }
    else if (x <= ns) { uint32_t c = (uint32_t)(ns / x); for (uint32_t zz = 0; zz < z; zz++) for (uint32_t y0 = 0; y0 < y; y0 += c) PART(0, y0, zz, x, MIN(c, y - y0), 1); }
    else for (uint32_t zz = 0; zz < z; zz++) for (uint32_t yy = 0; yy < y; yy++) for (uint32_t x0 = 0; x0 < x; x0 += (uint32_t)ns) PART(x0, yy, zz, MIN((uint32_t)ns, x - x0), 1, 1);
    #undef PART
    #undef MIN
}
// A dispatch whose first workgroup resets what the others add to (vka_spv_first.inc): that workgroup alone, then the rest. DM_VK_FIRST_GROUP
static void first_group_dispatch(uint32_t x, uint32_t y, uint32_t z) {
    uint32_t box[3][6]; int n = vka_after_first_group(x, y, z, box);
    vk.vkCmdDispatch(g_cb, 1, 1, 1);
    vka_barrier(g_cb);
    for (int i = 0; i < n; i++) vk.vkCmdDispatchBase(g_cb, box[i][0], box[i][1], box[i][2], box[i][3], box[i][4], box[i][5]);
}
static int gmem_log(VkDescriptorBufferInfo *bi, const uint8_t *table, int count) {
    if (vka_tex_gml_take(bi, table, count)) return 1;   // read when the submission is done: the textures over the pages its stores wrote are uploaded again
#ifdef DM_GENERIC_HOST
    if (DM_GAME_RENDER_COND == 2) vka_rc_unlogged();   // the shader can still run with a scratch, sink or null log
#endif
    size_t n = vka_gml_bytes(vka_shader_lib_differs());   // (none free: a cleared one nobody reads, of the playing library's format, vka_gml.h)
    vka_span s; if (!vka_scratch(n, V.sb_align, &s)) return 0;
    memset(s.ptr, 0, n);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, n}; return 1;
}

// Placeholders for unbound images when the device has no null descriptors: 1x1 images of the shapes a shader may declare, zero (float, sint and uint views)
static VkFormat placeholder_format(uint8_t dim) {
    return dim & DMSH_VK_DIM_SINT ? VK_FORMAT_R8G8B8A8_SINT : dim & DMSH_VK_DIM_UINT ? VK_FORMAT_R8G8B8A8_UINT : VK_FORMAT_R8G8B8A8_UNORM;
}
VkImageView placeholder(uint8_t dim, int storage) {
    if (vka_r64_image(dim)) return VK_NULL_HANDLE;   // no R64ui placeholder
    static vka_img *images[3][3]; static VkImageView cache[3][7][3];   // shape and numeric class each own their image
    int cls = dim & DMSH_VK_DIM_SINT ? 1 : dim & DMSH_VK_DIM_UINT ? 2 : 0, d = dim & DMSH_VK_DIM_MASK, a = (dim & DMSH_VK_DIM_ARRAY) != 0;
    if ((dim & DMSH_VK_DIM_MS) || d == 0) return VK_NULL_HANDLE;   // 1D shapes: the replay makes no 1D images (vka_tex.c img_create) and the translator declares none
    VkImageViewType vt = d == 0 ? (a ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D) : d == 2 ? VK_IMAGE_VIEW_TYPE_3D : d == 3 ? (a ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE) : a ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (cache[storage][vt][cls]) return cache[storage][vt][cls];
    // An integer placeholder has an integer image from its first use. A shared RGBA8 image has only its UNORM / sRGB formats in its format list:
    // SINT / UINT views of it fell back to UNORM ("which its format list does not have: viewed in its own format"). Unbound descriptors read a typed
    // zero without learning formats (rendering.md, Integer unbound-image placeholders using normalized views)
    int shape = d == 2 ? 1 : d == 0 ? 2 : 0;
    vka_img **pim = &images[shape][cls];
    if (!*pim) {   // a texture of our own, made through the same path as the game's (zeroed at first use)
        static const int formats[3] = {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8I, NVN_FORMAT_RGBA8UI};
        static tex_t t[3][3]; tex_t *tt = &t[shape][cls]; memset(tt, 0, sizeof *tt);
        tt->d.target = d == 2 ? NVN_TEXTURE_TARGET_3D : d == 0 ? NVN_TEXTURE_TARGET_1D_ARRAY : NVN_TEXTURE_TARGET_CUBEMAP_ARRAY; tt->d.format = formats[cls];
        tt->d.width = 1; tt->d.height = 1; tt->d.depth = d == 2 ? 1 : 6; tt->d.levels = 1; tt->d.flags = NVN_TEXTURE_FLAGS_IMAGE;
        nvn_tex_layout(&tt->d, &tt->L); tt->serial = nvn_new_serial();
        // The static view cache outlives recording and is never invalidated by a move.
        *pim = vka_tex_ref(vka_tex_get(tt, g_cb));
        if (!*pim) return VK_NULL_HANDLE;
    }
    uint32_t na = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? 6 : vt == VK_IMAGE_VIEW_TYPE_2D_ARRAY || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? (*pim)->layers : 1;
    return cache[storage][vt][cls] = vka_view(*pim, placeholder_format(dim), vt, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, na, NULL);
}

// Where a draw's CPU time goes: the virtual counter at each phase boundary of vka_draw, in the draws timed (every draw with DM_VK_PROF=1, logged with the replay statistics;
// else one in DM_VK_PACE_PROF for the pace line). Cumulative; each reader keeps its own last reading. g_pt_n: draws timed, g_pt_tot: their whole time
static uint64_t g_pt_last, g_pt[9], g_ps[6], g_pt_n, g_pt_tot; static int g_pt_ph;
static inline uint64_t cntvct(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
// ---------- Set 0 from the walk ----------
typedef struct { VkWriteDescriptorSet w[512]; VkDescriptorBufferInfo bi[512]; VkDescriptorImageInfo ii[512]; VkBufferView bv[512]; uint64_t ad[512]; uint8_t dim[512]; uint32_t n; } writes_t;   // ad: a guest buffer's address (0 = other); dim: the shape the shader declares (set_no_nulls)
static writes_t g_w;
// Only replay writes these bounded tables. A hit means a recorded fallback
// on this same first byte, never proof that the shader would have stored.
// A collision may hide a hit but must never create one. No guest memory reads.
enum { CS_MISS_BUCKETS = 1024, CS_MISS_PENDING = 16 };
typedef struct {
    uint64_t address, physical, page, key;
    uint32_t slot, binding, marker, fallback;
} cs_missing;
static cs_missing g_prior_miss[CS_MISS_BUCKETS], g_pending_miss[CS_MISS_PENDING];
static unsigned g_pending_count;
static unsigned cs_missing_bucket(uint64_t a, uint64_t gen) {
    return ((a >> 4) ^ (a >> 14) ^ gen) & (CS_MISS_BUCKETS - 1);
}
static __attribute__((cold, noinline)) void cs_missing_stage(const vka_res *res, uint64_t physical, uint32_t slot, uint64_t version) {
    extern const char *nvn_sparse_buffer_snapshot(uint64_t, uint64_t *);
    extern uint64_t nvn_sparse_gen(void);
    if (res->size || res->elem || !(res->flags & DMSH_VK_BF_RW) || !physical ||
        physical == res->addr || g_pending_count >= CS_MISS_PENDING) return;
    // Demand and mapping can change between submissions. Only retain a lookup
    // whose sparse generation stayed fixed from before lookup to snapshot.
    uint64_t page = 0;
    nvn_sparse_buffer_snapshot(res->addr, &page);
    if (!page || version != nvn_sparse_gen()) return;
    g_pending_miss[g_pending_count++] = (cs_missing){.address=res->addr, .physical=physical, .page=page,
                                                     .slot=slot, .binding=res->binding};
}
__attribute__((visibility("hidden"))) void vka_cs_missing_record(uint64_t key, uint32_t marker, uint32_t indirect) {
    for (unsigned i = 0; i < g_pending_count; ++i) {
        cs_missing x = g_pending_miss[i];
        if (!marker || x.slot >= g_w.n) continue;
        const VkWriteDescriptorSet *w = &g_w.w[x.slot];
        const VkDescriptorBufferInfo *b = w->pBufferInfo;
        if (w->descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || w->dstBinding != x.binding ||
            w->dstArrayElement || w->descriptorCount != 1 || b != &g_w.bi[x.slot]) continue;
        if (!b->buffer && !b->offset && b->range == VK_WHOLE_SIZE) x.fallback = 4;
        else if (b->buffer && b->buffer == g_sink.buf && b->offset == g_sink.off && b->range == 65536) x.fallback = 8;
        else continue;
        x.key = key;
        // The actual dimensions of an indirect call are not yet known.
        if (indirect) x.fallback |= 16;
        x.marker = marker;
        g_prior_miss[cs_missing_bucket(x.address, x.page)] = x;
    }
    g_pending_count = 0;
}
static void cs_missing_previous(uint64_t address, uint64_t physical, uint64_t words[8]) {
    if ((words[0] & 19) != 3 || !words[3] || words[3] != words[4]) return;
    const cs_missing *x = &g_prior_miss[cs_missing_bucket(address, words[3])];
    if (!x->marker || x->address != address || x->physical != physical || x->page != words[3]) return;
    words[5] = x->marker;
    words[6] = x->key;
    words[7] = ((uint64_t)x->fallback << 32) | x->binding;
}
// Replay thread, level 5 direct 1x1x1 pair only. The original descriptor lookup runs once.
// Only the synchronous vka_dispatch_crumb call may query the current pair.
typedef struct {
    uint32_t k, binding;
    VkDescriptorBufferInfo bound;
    uint64_t words[8], guest;
} cs_meta_row;
static struct { unsigned n, live, pair; int filter; cs_meta_row row[2]; } g_cs_meta;
// Only the synchronous compute recorder reads these per-write flags.
// 0 unknown, 1 read only, 2 writable. Intent is not proof of a store.
static uint8_t g_cs_intent[512];
__attribute__((visibility("hidden"))) unsigned vka_cs_intent(const VkWriteDescriptorSet *w, uint32_t k) {
    return k < 512 && k < g_w.n && w == &g_w.w[k] && w->pBufferInfo == &g_w.bi[k] &&
           w->descriptorCount == 1 ? g_cs_intent[k] : 0;
}
static int cs_meta_pair(const vka_res *r, int n) {
    unsigned count = 0, first = 0;
    for (int i = 0; i < n; i++) if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
        if (++count > 2 || r[i].what != VKA_R_BUF || r[i].elem || (count == 2 && first == r[i].binding)) return 0;
        first = r[i].binding;
    }
    return count == 2;
}
static int cs_meta_desc(const vka_shader *sh, const vka_res *res, uint32_t k,
                        VkDescriptorBufferInfo *bi, uint64_t *physical) {
    extern const char *nvn_sparse_buffer_snapshot(uint64_t, uint64_t *);
    extern uint64_t nvn_sparse_gen(void);
    if (k < 512) g_cs_intent[k] = (res->flags & DMSH_VK_BF_RW) ? 2 : 1;
    if (!g_cs_meta.pair && (res->size || res->elem || !(res->flags & DMSH_VK_BF_RW)))
        return ssbo_desc(res->addr, res->size, bi, physical);
    uint64_t before = 0, after, gen = nvn_sparse_gen();
    if (g_cs_meta.pair) nvn_sparse_buffer_snapshot(res->addr, &before);
    int ok = ssbo_desc(res->addr, res->size, bi, physical);
    if (!ok) cs_missing_stage(res, *physical, k, gen);
    if (!g_cs_meta.pair) return ok;
    nvn_sparse_buffer_snapshot(res->addr, &after);
    int changed = gen != nvn_sparse_gen(), translated = *physical != res->addr;
    if (g_cs_meta.n >= 2) { g_cs_meta.n = 3; return ok; }
    unsigned kind = 255;
    for (unsigned i = 0; i < sh->e->bind_count; ++i) {
        const dmsh_vk_bind *b = &sh->b[i];
        if (b->set != DMSH_VK_SET_DRAW || b->binding != res->binding || b->desc != res->desc) continue;
        if (kind != 255 || b->kind >= 255) { kind = 255; break; }
        kind = b->kind;
    }
    cs_meta_row *row = &g_cs_meta.row[g_cs_meta.n++];
    *row = (cs_meta_row){.k = k, .binding = res->binding,
        .words = {((uint64_t)kind << 8) | (changed ? 16 : 0) | (translated ? 2 : 0) | !!ok,
                  res->size, ok ? bi->range : 0, translated ? before : 0, translated ? after : 0}};
    if (ok) {
        row->guest = res->addr;
        row->bound = *bi;
        cs_missing_previous(res->addr, *physical, row->words);
    }
    return ok;
}
// Flags: 1 valid backing, 2 translated, 4 null, 8 sink, 16 sparse generation changed.
// Bits 8..15 source kind (255 unknown). Then requested, actual, first page gen before and after.
__attribute__((visibility("hidden"))) int vka_compute_ssbo_meta(uint32_t binding, uint64_t out[8], uint64_t *guest) {
    if (guest) *guest = 0;
    memset(out, 0, 8 * sizeof *out);
    if (!g_cs_meta.live || g_cs_meta.n != 2 || g_cs_meta.row[0].binding == g_cs_meta.row[1].binding) return 0;
    const cs_meta_row *r = &g_cs_meta.row[g_cs_meta.row[0].binding != binding];
    if (r->binding != binding || r->k >= g_w.n) return 0;
    const VkWriteDescriptorSet *w = &g_w.w[r->k];
    const VkDescriptorBufferInfo *b = w->pBufferInfo;
    if (w->descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || w->dstBinding != binding ||
        w->dstArrayElement || w->descriptorCount != 1 || b != &g_w.bi[r->k]) return 0;
    unsigned fallback = 0;
    if (r->words[0] & 1) {
        if (!b->buffer || b->buffer != r->bound.buffer || b->offset != r->bound.offset || b->range != r->bound.range) return 0;
    } else if (!b->buffer && !b->offset && b->range == VK_WHOLE_SIZE) fallback = 4;
    else if (b->buffer == g_sink.buf && b->offset == g_sink.off && b->range == 65536) fallback = 8;
    else return 0;
    memcpy(out, r->words, sizeof r->words);
    out[0] |= fallback;
    if (guest && !fallback && !(out[0] & 16)) *guest = r->guest;
    return 1;
}
#if DM_SSBO_DISPATCH_DIAG
// Replay scratch alongside g_w. First is the failed write index plus one, zero until a miss, negative after reporting.
static struct { int first; uint64_t bits[8], translated[8]; } g_cs_miss;
static __attribute__((cold, noinline)) void cs_storage_miss(unsigned k, int translated) {
    if (!g_cs_miss.first) {
        memset(&g_cs_miss, 0, sizeof g_cs_miss);
        g_cs_miss.first = (int)k + 1;
    }
    uint64_t bit = UINT64_C(1) << (k % 64);
    g_cs_miss.bits[k / 64] |= bit;
    if (translated) g_cs_miss.translated[k / 64] |= bit;
}
// Compute starts with an empty write list. Read final descriptors after any null substitutions.
// Limit the window to ordinary storage buffer references, including explicitly empty slots.
static __attribute__((cold, noinline)) void cs_storage_report(uint64_t key, const vka_res *r, int n) {
    int first = g_cs_miss.first - 1, before = 0, total = 0, missed = 0;
    if (n <= 0 || n > 512 || g_w.n != (unsigned)n || first < 0 || first >= n) return;
    for (int i = 0; i < n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i];
        if (w->descriptorType != r[i].desc || w->dstBinding != r[i].binding || w->dstArrayElement != r[i].elem || w->descriptorCount != 1) return;
        int miss = (g_cs_miss.bits[i / 64] >> (i % 64)) & 1;
        int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if ((miss && (!storage || r[i].what != VKA_R_BUF)) || (i == first && !miss)) return;
        if (!storage || (r[i].what != VKA_R_BUF && r[i].what != VKA_R_NULL)) continue;
        const VkDescriptorBufferInfo *b = &g_w.bi[i];
        if (w->pBufferInfo != b) return;
        if (miss || r[i].what == VKA_R_NULL) {
            if (b->buffer ? (b->buffer != g_sink.buf || b->offset != g_sink.off || b->range != 65536) : (b->offset || b->range != VK_WHOLE_SIZE)) return;
        } else if (!b->buffer || !b->range || b->range == VK_WHOLE_SIZE || b->range > V.sb_range) return;
        before += i < first;
        missed += miss;
        total++;
    }
    int start = before > 2 ? before - 2 : 0;
    if (start && total - start < 5) start = total > 5 ? total - 5 : 0;
    char line[208];
    size_t used = 0;
    for (int i = 0, j = 0; i < n && j < start + 5; i++) {
        if (r[i].desc != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || (r[i].what != VKA_R_BUF && r[i].what != VKA_R_NULL) || j++ < start) continue;
        for (int t = 0; t < n; t++) if (t != i && r[t].binding == r[i].binding && r[t].elem == r[i].elem) return;
        const VkDescriptorBufferInfo *b = &g_w.bi[i];
        const char *access = (r[i].flags & DMSH_VK_BF_RW) ? "rw" : "ro";
        int miss = (g_cs_miss.bits[i / 64] >> (i % 64)) & 1;
        // A failed unknown-length run either changed reference during lookup or showed no translation.
        // Known lengths can also fail on a short run. Compare aligned references only within this bind.
        const char *kind = "", *match = "";
        if (miss) {
            int changed = (g_cs_miss.translated[i / 64] >> (i % 64)) & 1;
            kind = r[i].size ? "/known" : changed ? "/xlat" : "/no-xlat";
            if (i != first) match = r[i].addr == r[first].addr ? "/eq" : "/ne";
        }
        int len = miss || r[i].what == VKA_R_NULL
            ? snprintf(line + used, sizeof line - used, " %u[%u]%s=%s-%s%s%s", r[i].binding, r[i].elem, access, miss ? "miss" : "empty", b->buffer ? "sink" : "null", kind, match)
            : snprintf(line + used, sizeof line - used, " %u[%u]%s=%lluB", r[i].binding, r[i].elem, access, (unsigned long long)b->range);
        if (len < 0 || (size_t)len >= sizeof line - used) return;
        used += (size_t)len;
    }
    g_cs_miss.first = -1;
    VRED("first compute storage miss shader %016llx binding %u elem %u missed %d/%d%s", (unsigned long long)key,
         r[first].binding, r[first].elem, missed, total, line);
}
#endif
// One per writable image descriptor at most (the same bound as g_w). A dry check, registration or skipped command alone cannot restore a pruned target.
static vka_img *g_outputs[512]; static unsigned g_noutputs;
static VkImageView binding_view(int id, uint8_t dim, int view, VkImageLayout *layout) {
    if (!wbf_view_writes(view)) return vka_tex_id_view_rec(id, g_cb, dim, view, layout);
    *layout = VK_IMAGE_LAYOUT_GENERAL;
    vka_img *im = NULL;
    VkImageView v = vka_tex_output_view(id, g_cb, dim, &im);
    if (v && im && (!im->gpu_first || (im->mip_pgen && im->gpu_last != vka_rp_fence()))) g_outputs[g_noutputs++] = im;
    return v;
}
// Only real image views reach class_note (including combined descriptor memo hits).
// Commit the IDs only if this command actually made it into the command buffer.
static vka_atlas_binding g_atlas_bindings[512]; static unsigned g_atlas_n;
static void outputs_written(void) {
    if (g_atlas_n) vka_atlas_draw(g_atlas_bindings, g_atlas_n);
    for (unsigned i = 0; i < g_noutputs; i++) vka_img_drawn(g_outputs[i]);
}
// A texture or image read by a shader that declares it in another numeric class (float / uint / sint) than the view the game binds: logged once per shader, stage and binding
// (the first 64), with the texture. Such a binding is read through a view of the shader's class of the same texel size (vka_tex.c class_twin) unless its module is retyped
static void class_note(const vka_shader *sh, int st, const vka_res *r, int tid, int storage, VkImageView view) {
    if (vka_atlas_on()) g_atlas_bindings[g_atlas_n++] = (vka_atlas_binding){tid, view};
    static uint64_t seen[4096]; static int nlog, nseen;
    if (nseen >= 2048 || (V.replay_hot && nlog >= 64)) return;   // (a table that fills up costs a scan of all of it a texture bound: 3.6 ms a frame in Ocarina's Castle Town)
    int want = r->dim & DMSH_VK_DIM_SINT ? 2 : r->dim & DMSH_VK_DIM_UINT ? 1 : 0;
    uint64_t h = (sh->key ^ (uint64_t)st << 56 ^ (uint64_t)r->binding << 40 ^ (uint64_t)want << 38) | 1;
    uint32_t s = (uint32_t)(h * 0x9e3779b97f4a7c15ull >> 52);
    for (uint32_t n = 0; n < 4096; n++, s = (s + 1) & 4095) { if (seen[s] == h) return; if (!seen[s]) break; }
    if (nlog >= 64) return;
    seen[s] = h; nseen++;
    int have = vka_tex_id_class_rec(tid);
    if (have == want) return;
    nlog++;
    static const char *cn[3] = {"float", "uint", "sint"}; char why[320]; vka_tex_id_desc(tid, why, sizeof why);
    VLOGQ(draw, "class: shader %016llx stage %d binding %u declares a %s %s, texture ID %d is %s (%s)", (unsigned long long)sh->key, st, r->binding, cn[want], storage ? "image" : "texture", tid, cn[have], why);
}
static vka_res g_res[512];   // the NaN scan's own walk (DM_VK_NANSCAN_FS)
VkImageView vka_tex_sampled_view_rec(int id, VkCommandBuffer cb, uint8_t dim, VkFormat *fmt);
VkImageView vka_tbuf_image_view_format(int id, uint8_t dim, VkFormat *fmt);
VkSampler vka_samp_view_rec(int id, const VkFormat *formats, int n);

// The walk emits a fixed row for each descriptor array element. Trace OpSampledImage's two
// operands back to those rows once per mixed-format shader, then reuse the pairs as views change.
typedef struct { uint32_t binding, index, literal, set; } sampler_operand;   // binding and integer literal plus one, 0 = unknown
static int operand_matches(const vka_res *r, sampler_operand op, const sampler_operand *ids) {
    return op.set == DMSH_VK_SET_DRAW && (!op.binding || op.binding == 1u + r->binding) &&
           (!ids[op.index].literal || ids[op.index].literal == 1u + r->elem);
}
static int read_sampler_pairs(const uint32_t *w, size_t words, const vka_res *r, int n, uint64_t *pairs) {
    enum { OpConstant = 43, OpLoad = 61, OpAccessChain = 65, OpInBoundsAccessChain = 66,
           OpDecorate = 71, OpCopyObject = 83, OpSampledImage = 86, Binding = 33, DescriptorSet = 34 };
    if (!w || words < 5 || !w[3] || w[3] > 0x3fffff) return 0;
    uint32_t bound = w[3];
    sampler_operand *ids = calloc(bound, sizeof *ids);
    if (!ids) return 0;
    size_t at = 5;
    while (at < words) {
        const uint32_t *p = w + at;
        unsigned len = p[0] >> 16, op = p[0] & 0xffff;
        if (!len || len > words - at) break;
        if (op == OpDecorate && len == 4 && p[1] < bound) {
            if (p[2] == Binding) ids[p[1]].binding = p[3] + 1;
            if (p[2] == DescriptorSet) ids[p[1]].set = p[3];
        }
        if (op == OpConstant && len == 4 && p[2] < bound) ids[p[2]].literal = p[3] + 1;
        if ((op == OpLoad || op == OpCopyObject) && len >= 4 && p[2] < bound && p[3] < bound)
            ids[p[2]] = ids[p[3]];
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && p[2] < bound && p[3] < bound && p[4] < bound)
            ids[p[2]] = (sampler_operand){.binding = ids[p[3]].binding, .index = p[4], .set = ids[p[3]].set};
        if (op == OpSampledImage && len == 5 && p[3] < bound && p[4] < bound) {
            sampler_operand image = ids[p[3]], sampler = ids[p[4]];
            for (int s = 0; s < n; s++) if (r[s].desc == VK_DESCRIPTOR_TYPE_SAMPLER && operand_matches(r + s, sampler, ids)) {
                uint64_t *row = pairs + s * ((n + 63) / 64);
                for (int i = 0; i < n; i++) if (r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && operand_matches(r + i, image, ids)) {
                    // Independently indexed arrays allow every combination. A shared index selects matching elements.
                    if (!image.index || image.index != sampler.index || r[i].elem == r[s].elem)
                        row[i / 64] |= UINT64_C(1) << (i % 64);
                }
            }
        }
        at += len;
    }
    free(ids);
    return at == words;
}
static const uint64_t *sampler_pairs(const vka_shader *sh, const vka_res *r, int n) {
    typedef struct pair_cache { struct pair_cache *next; const vka_shader *sh; uint64_t bits[]; } pair_cache;
    static pair_cache *cache[256];   // replay thread, same lifetime as the shaders
    pair_cache **slot = &cache[sh->key % 256];
    for (pair_cache *c = *slot; c; c = c->next) if (c->sh == sh) return c->bits;
    size_t bytes = n * ((n + 63) / 64) * sizeof(uint64_t);
    pair_cache *c = calloc(1, sizeof *c + bytes);
    if (!c) return NULL;
    const dmsh_vk_module *m = vka_shlib_module(sh->lib, sh->e, DMSH_VK_MOD_BASE);
    size_t nb = 0;
    uint32_t *w = m ? vka_shlib_spirv(sh->lib, m, &nb, NULL, 0) : NULL;
    if (!read_sampler_pairs(w, nb / 4, r, n, c->bits)) memset(c->bits, 0xff, bytes);
    free(w);
    c->sh = sh; c->next = *slot; *slot = c;
    return c->bits;
}
static uint64_t g_bind_frame, g_bind_fence;
// One stage's results as descriptor writes. 0 = the draw cannot run (logged)
static inline __attribute__((always_inline)) int stage_write_descriptors(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0, int filter_enabled, int meta) {
    VkDescriptorBufferInfo map = {0};
    const uint8_t *table = NULL;
    int count = -1;   // first raw-memory binding has yet to resolve this stage's table
    VkFormat paired = VK_FORMAT_UNDEFINED;
    VkFormat view_formats[512];
    int mixed = 0, separate = n;
    uint32_t start = g_w.n;
    for (int i = 0; i < n; i++) {
        if (g_w.n == 512) { VRED_ONCE("more than 512 descriptors in one draw"); return 0; }
        uint32_t k = g_w.n;
        VkWriteDescriptorSet *w = &g_w.w[k]; VkDescriptorBufferInfo *bi = &g_w.bi[k]; VkDescriptorImageInfo *ii = &g_w.ii[k];
        g_w.ad[k] = r[i].what == VKA_R_BUF ? r[i].addr : 0; g_w.dim[k] = r[i].dim;
        *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = r[i].binding, .dstArrayElement = r[i].elem, .descriptorCount = 1, .descriptorType = (VkDescriptorType)r[i].desc};
        int ok = 1;
        switch (r[i].desc) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: {
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            uint64_t physical;
            switch (r[i].what) {
            case VKA_R_BUF:
                ok = !storage ? ubo_desc(r[i].addr, r[i].size, bi) :
                     meta ? cs_meta_desc(sh, &r[i], k, bi, &physical) : ssbo_desc(r[i].addr, r[i].size, bi, &physical);
                if (ok && storage && (r[i].flags & DMSH_VK_BF_RW)) vka_tex_gw_opaque(physical, bi->range < ssbo_piece ? bi->range : ssbo_piece);   // the shader may store into it
                if (ok) late_note(sh->key, st, (int)r[i].binding, r[i].addr, r[i].size);
                if (ok && storage) sb_peek_note(sh->key, st, &r[i]);
                if (ok && !storage) ub_peek_note(sh->key, st, &r[i]);
                if (ok) sb_watch_use(sh->key, st, &r[i], storage, bi);
                break;
            case VKA_R_C1: if (sh->c1_len) *bi = (VkDescriptorBufferInfo){sh->c1.buf, sh->c1.off, (sh->c1_len + 15) & ~(VkDeviceSize)15}; else ok = 0; break;
            case VKA_R_SUPPORT:
                if (st == 1 && (sh->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) {   // word 0: the alpha test's reference
                    vka_span s;
                    if (g_drv_memo && g_sm_ref.valid && !memcmp(&g_sm_ref.ref, &d->alpha_ref, 4)) s = g_sm_ref.s;   // the same reference as the last alpha-tested draw: its copy (DM_VK_DRV_MEMO)
                    else { if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &s)) return 0;
                           memcpy(s.ptr, g_support.ptr, VKA_SUPPORT_SIZE); memcpy(s.ptr, &d->alpha_ref, 4);
                           g_sm_ref.valid = 1; memcpy(&g_sm_ref.ref, &d->alpha_ref, 4); g_sm_ref.s = s; }
                    *bi = (VkDescriptorBufferInfo){s.buf, s.off, VKA_SUPPORT_SIZE};
                } else *bi = (VkDescriptorBufferInfo){g_support.buf, g_support.off, VKA_SUPPORT_SIZE};
                break;
            case VKA_R_DRV: { uint64_t td_ = g_prof ? cntvct() : 0;
                if (!drv_seg(d, st, r[i].bank, pool, bi, c0)) return 0;
                if (g_prof) g_ps[3] += cntvct() - td_;
                break; }
            case VKA_R_GMEM_MAP: case VKA_R_GMEM_LOG:
                // Resolve the table once for both bindings, in either descriptor order.
                if (count < 0) {
                    count = 0;
                    if (gmem_map(&map)) { table = g_gm.s.ptr; count = g_gm.count; }
                }
                if (!table) ok = 0;
                else if (r[i].what == VKA_R_GMEM_MAP) *bi = map;
                else ok = gmem_log(bi, table, count);
                break;
            case VKA_R_SHARED_SPILL: ok = st == 5 && g_spill_range && g_spill.buf; if (ok) *bi = (VkDescriptorBufferInfo){g_spill.buf, g_spill.off, g_spill_range}; break;
            default: ok = 0; break;
            }
            if (!ok) {
#if DM_SSBO_DISPATCH_DIAG
                if (st == 5 && storage && r[i].what == VKA_R_BUF && g_cs_miss.first >= 0) cs_storage_miss(k, physical != r[i].addr);
#endif
#if DM_SSBO_ORIGIN_DIAG
                if (storage && r[i].what == VKA_R_BUF && !r[i].size) ssbo_origin(sh, st, &r[i]);
#endif
                if (V.null_desc) *bi = (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, VK_WHOLE_SIZE}; else *bi = (VkDescriptorBufferInfo){storage ? g_sink.buf : g_zero.buf, storage ? g_sink.off : g_zero.off, 65536};
            }
            w->pBufferInfo = bi;
            break; }
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_SAMPLER: case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: {
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; uint64_t ti_ = g_prof ? cntvct() : 0;
            int filter = filter_enabled && !storage;
            VkFormat fmt = VK_FORMAT_UNDEFINED;
            VkImageView v = VK_NULL_HANDLE; VkSampler s = VK_NULL_HANDLE; VkImageLayout lay = VK_IMAGE_LAYOUT_GENERAL;
            if (r[i].desc != VK_DESCRIPTOR_TYPE_SAMPLER) {
                int tid = r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG ? r[i].tid : 0;
                if (vka_grid_enabled) vka_grid_tag=(struct grid_tag){sh->key,tid,r[i].binding,st};
                int kept;
                if (V.descriptor_join && r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && (kept =
                    vka_slot_img_samp(VKA_SLOT(st, i), tid, r[i].sid, r[i].dim, filter, &g_bind_frame, &g_bind_fence, &v, &s))) {
                    if (vka_grid_enabled) vka_grid_tag.tid=0;
                    if (kept < 2 || vka_atlas_on()) class_note(sh, st, &r[i], tid, 0, v);   // (the same texture read as the same class: noted when the slot took it)
                    tex_peek(sh->key, st, &r[i], v, 0);
                    *ii = (VkDescriptorImageInfo){s, v, lay};
                    w->pImageInfo = ii;
                    if (g_prof) { g_ps[4] += cntvct() - ti_; g_ps[5]++; }
                    break;
                }
                if (tid && vka_tex_id_is_buffer(tid)) {   // a buffer texture read as an image: its copy (vka_tbuf.c, made in make_images); as a storage image, not done
                    if (!storage) v = filter ? vka_tbuf_image_view_format(tid, r[i].dim, &fmt) : vka_tbuf_image_view(tid, r[i].dim);
                    else { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("shader %016llx binding %u: buffer texture ID %d bound as a storage image: not done, it reads and writes nothing", (unsigned long long)sh->key, r[i].binding, tid); }
                    tid = 0;
                } else if (tid && filter) v = vka_tex_sampled_view_rec(tid, g_cb, r[i].dim, &fmt);
                else if (tid) v = binding_view(tid, r[i].dim, wbf_view_of_binding(storage, r[i].flags, DMSH_VK_BF_RW), &lay);   // (a shader image only read: not a GPU write)
                if (vka_grid_enabled) vka_grid_tag.tid=0;
                if (tid && v) class_note(sh, st, &r[i], tid, storage, v);
                if (tid) tex_peek(sh->key, st, &r[i], v, storage);
                // A 2D texture in a 3D or cube slot: what the game leaves bound where a shader's branch does not sample (DKB's materials keep a 1x1 2D texture in their volume slot 12).
                // It reads as unbound, zeros, as nvn_mtl.m's zero 3D / zero cube fallback does; noted once. Other mismatches are reported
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
            if (filter && r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER && r[i].sid) {
                if (i < separate) separate = i;   // its image descriptor may follow it
            } else if (r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER) {
                if (r[i].sid) {
                    if (!filter) s = vka_samp_id_rec(r[i].sid);
                    else if (fmt != VK_FORMAT_UNDEFINED) s = vka_samp_view_rec(r[i].sid, &fmt, 1);
                }
                if (!s) s = vka_samp_default();
            }
            *ii = (VkDescriptorImageInfo){s, v, lay};
            w->pImageInfo = ii; if (g_prof) { g_ps[4] += cntvct() - ti_; g_ps[5]++; }
            break; }
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {   // a buffer texture over guest memory (vka_tbuf.c)
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
            VkBufferView bv = r[i].tid ? vka_tbuf_view(r[i].tid, storage) : VK_NULL_HANDLE;
            if (r[i].tid && !bv && !vka_tex_id_is_buffer(r[i].tid)) VRED_ONCE("shader %016llx binding %u: texture ID %d in a buffer texture's slot is none, it reads as zeros (with DM_VK_TBUF_DIRECT: a 1D texture, which needs 0)", (unsigned long long)sh->key, r[i].binding, r[i].tid);
            if (!bv && !V.null_desc) { VRED_ONCE("an unbound texel buffer and no null descriptors: the draw is skipped"); g_skip_dev[VKS_FEATURE]++; return 0; }
            g_w.bv[k] = bv; w->pTexelBufferView = &g_w.bv[k];
            break; }
        default: VRED_ONCE("descriptor type %u in a binding record", r[i].desc); return 0;
        }
        g_w.n++;
    }
    // A stage reading the pools may use a standalone sampler with a pool image instead of a direct view.
    int trace = paired && (mixed || pool) && separate < n;
    const uint64_t *pairs = trace ? sampler_pairs(sh, r, n) : NULL;
    for (int i = separate; i < n; i++) if (r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER && r[i].sid) {
        VkFormat formats[512];
        int count = 0;
        if (trace) {
            const uint64_t *row = pairs ? pairs + i * ((n + 63) / 64) : NULL;
            for (int base = 0; base < n; base += 64) {
                uint64_t bits = row ? row[base / 64] : UINT64_MAX;
                for (; bits; bits &= bits - 1) {
                    int j = base + __builtin_ctzll(bits);
                    if (j >= n) break;
                    if (r[j].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && view_formats[j] && (!count || view_formats[j] != formats[count - 1]))
                        formats[count++] = view_formats[j];
                }
            }
        } else if (paired) formats[count++] = paired;
        VkSampler s = count ? vka_samp_view_rec(r[i].sid, formats, count) : vka_samp_id_rec(r[i].sid);
        g_w.ii[start + i].sampler = s ? s : vka_samp_default();
    }
    return 1;
}
// Specialize the loop at compile time. Device initialization fixes the sampler policy for both paths.
static int stage_write_plain(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0) {
    return stage_write_descriptors(d, st, sh, r, n, pool, c0, 0, 0);
}
static int stage_write_filtered(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0) {
    return stage_write_descriptors(d, st, sh, r, n, pool, c0, 1, 0);
}
// Keep the normal stage specializations free of metadata branches.
static __attribute__((cold, noinline)) int cs_meta_writer(const vka_dstate *d, int st, const vka_shader *sh,
                                                        const vka_res *r, int n, int pool, c0_at *c0) {
    return stage_write_descriptors(d, st, sh, r, n, pool, c0, g_cs_meta.filter, st == 5);
}
static __typeof__(&stage_write_plain) stage_writes = stage_write_plain;
static void stage_writer_init(void) { stage_writes = vka_samp_filter ? stage_write_filtered : stage_write_plain; }

// Each stage's bindings, walked once a draw or dispatch (walk_all): the images first used are made from them (make_images), then set 0 is written from them (bind_sets)
static struct { int n[VKA_NSTAGE], pool[VKA_NSTAGE]; char why[VKA_NSTAGE][200]; vka_res r[VKA_NSTAGE][512]; } g_wk;
int vka_walk_stage(const vka_bstate *, int, const dmsh_vk_entry *, const dmsh_vk_bind *, uint32_t, uint64_t, vka_read_fn, void *,
                   vka_res *, int, int *, char *, size_t, uint64_t, int);
static int draw_walk(const vka_dstate *d, int st, const dmsh_vk_entry *e, const dmsh_vk_bind *b, uint32_t align, uint64_t dev_align,
                     vka_read_fn rd, void *ctx, vka_res *out, int max, int *pool, char *why, size_t whyn) {
    uint64_t stamp = d->s_tex[st];
    return vka_walk_stage(&d->b, st, e, b, align, dev_align, rd, ctx, out, max, pool, why, whyn, stamp, !(stamp & RECORDED_HANDLES));
}
static void walk_all(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]) {
    uint64_t t0_ = g_prof ? cntvct() : 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st]; g_wk.n[st] = 0; g_wk.pool[st] = 0; if (!s) continue;
        g_wk.n[st] = draw_walk(stage_bindings(d, st), st, s->e, s->b, s->lib->h->ssbo_align, V.sb_align, rd_cb, NULL, g_wk.r[st], 512, &g_wk.pool[st], g_wk.why[st], sizeof g_wk.why[st]);
    }
    if (g_prof) g_ps[0] += cntvct() - t0_;
}
// A graphics stage's float textures and images bound to texture views of an integer format (an R16G16_UINT, R32_UINT or RGBA8_UINT view): on the Switch the shader gets the
// integers' bits in its registers; the translator types them float (no shader facts), and a float view of the same size in their place (vka_tex.c class_twin) converts
// them (as half floats, as normalized bytes; an R32 float view may flush denormal or NaN patterns). So the draw's pipeline takes the stage's module with those bindings
// retyped (vka_shader_tex_module, vka_pso.c pstate_fill) and their records ask for views of the integer class. From the walk (walk_all, just before); a stage whose module
// the rewrite refuses keeps the class twins. DM_VK_TEX_RETYPE=0 (live): never, as before
// With V.tex_raw (DM_VK_TEX_RAW, off: PRAGMATA is drawn wrong with it on an Adreno 740) no module changes: the chip hands a shader the view's own words whatever type its instruction names, so only the records ask for integer views (raw_classes).
// The one exception is an image the shader writes in 16-bit integers: a store of floats converts them to halves on the way (seen on the Thor's Adreno 740, 2026-12-25; every read, and stores of 8, 10 and 32 bits, give the same words), so it keeps the retype
static int res_view_class(int st, int i) {   // binding i of stage st's walk as raw_classes binds it: 1 uint, 2 sint, 0 the shader's own type
    const vka_res *r = &g_wk.r[st][i];
    if (!r->tid || (r->dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT | DMSH_VK_DIM_DEPTH))) return 0;
    switch (r->desc) {
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: if (!vka_tex_id_is_buffer(r->tid)) return 0; break;
    default: return 0;
    }
    int c = vka_slot_class(VKA_SLOT(st, i), r->tid, r->dim);
    if (!c || !vka_bind_writes(r->desc, r->flags)) return c;
    for (int j = 0; j < g_wk.n[st]; j++) if (g_wk.r[st][j].binding == r->binding && g_wk.r[st][j].elem) return 0;   // (an array the shader writes: one type for all its elements, the retype's to judge)
    return vka_tex_id_bits16(r->tid) ? 0 : c;
}
static int raw_classes(int st) {   // 1 = a binding got one
    int any = 0;
    for (int i = 0; i < g_wk.n[st]; i++) {
        int c = res_view_class(st, i);
        if (c) { g_wk.r[st][i].dim |= c == 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT; any = 1; }
    }
    return any;
}
static void tex_masks(vka_shader *const sh[VKA_NSTAGE], uint64_t tu[5], uint64_t ts[5]) {
    if (!g_de.tex_retype) return;
    static const int st_of[] = {0, 1, 2, 3, 4, 6, 7};
    for (size_t j = 0; j < sizeof st_of / sizeof *st_of; j++) {
        int st = st_of[j]; vka_shader *s = sh[st]; if (!s) continue;
        if (V.tex_raw) raw_classes(st);   // (those it marks are passed over below)
        int rg = vka_shader_tex_range(s); if (rg < 0 || rg >= 5) continue;
        vka_res *r = g_wk.r[st]; uint64_t um = 0, sm = 0, fm = 0, lo = vka_shader_bind_base(s);
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (!r[i].tid || (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) continue;
            if (r[i].binding < lo || r[i].binding >= lo + 64) continue;
            uint64_t bit = 1ull << (r[i].binding - lo);
            switch (r[i].desc) {
            case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
            case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
                if (r[i].elem) fm |= bit;
                break;
            case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
                if (!vka_tex_id_is_buffer(r[i].tid)) continue;   // an unbound array element has no numeric class
                break;
            default: continue;
            }
            int c = vka_slot_class(VKA_SLOT(st, i), r[i].tid, r[i].dim);
            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
        }
        uint64_t mixed = (um & sm) | ((um | sm) & fm); um &= ~mixed; sm &= ~mixed;
        if (!(um | sm)) continue;
        vka_texmod_key tk = {.variant = DMSH_VK_MOD_BASE, .frz = -1, .tex_u = um, .tex_s = sm};   // (the rewrite's check on the base module; the pipeline's own module is made in pstate_fill)
        if (!vka_shader_tex_ok(s, &tk)) continue;
        tu[rg] |= um; ts[rg] |= sm;
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].binding >= lo && r[i].binding < lo + 64 && ((um | sm) >> (r[i].binding - lo) & 1))
            r[i].dim |= um >> (r[i].binding - lo) & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
    }
}
// Writes set 0 from the walk (walk_all, just before) and binds it (and set 1 for shaders that read the pools). c0: where the compute stage's c0 went (an indirect dispatch copies its counts there)
// The last push descriptor set per bind point, as the words that decide it (layout, each write's binding, type and count, each descriptor's info): a draw whose writes
// are the same word for word skips its push (DM_VK_PUSH_DEDUP=0: every draw pushes). Pushed descriptors stay bound across draws and pipeline binds while the layout stays
// the same (Vulkan's pipeline layout compatibility); a new command buffer or a set bound in their place forgets them (vka_dyn_invalidate, bind_sets)
static struct { uint64_t *w; size_t n, cap; } g_pd[2];
void vka_compute_push_invalidate(void) { g_pd[1].n = 0; }
static uint64_t g_pd_skip, g_pd_push, g_pd_skip_all, g_pd_push_all, g_pd_delta_w, g_pd_delta_all;
// The replay statistics' line: driver segments bound again (DM_VK_DRV_MEMO) and pushes skipped (DM_VK_PUSH_DEDUP) since the last line
void vka_drv_memo_stats(char *b, size_t n) {
    static uint64_t h0, m0, s0, p0;
    uint64_t h = g_dm_hit - h0, m = g_dm_miss - m0, sk = g_pd_skip_all - s0, pu = g_pd_push_all - p0;
    h0 = g_dm_hit; m0 = g_dm_miss; s0 = g_pd_skip_all; p0 = g_pd_push_all;
    if (!h && !m && !sk && !pu) { if (n) b[0] = 0; return; }
    snprintf(b, n, "descriptors: driver segments %.0f %% the same bytes as the draw before (bound again: DM_VK_DRV_MEMO); push descriptor sets %.0f %% skipped as the same (DM_VK_PUSH_DEDUP); "
             "partial pushes (DM_VK_PUSH_DELTA) wrote %.0f %% of their descriptors", h + m ? 100.0 * h / (double)(h + m) : 0.0, sk + pu ? 100.0 * sk / (double)(sk + pu) : 0.0,
             g_pd_delta_all ? 100.0 * g_pd_delta_w / (double)g_pd_delta_all : 0.0);
    g_pd_delta_w = g_pd_delta_all = 0;
}
static VkWriteDescriptorSet g_dw[512]; static uint32_t g_dwn;   // the writes that changed (push_same returns 2)
static inline void push_words(const VkWriteDescriptorSet *w, uint64_t out[4]) {
    *out++ = (uint64_t)w->dstBinding | (uint64_t)w->dstArrayElement << 16 | (uint64_t)w->descriptorType << 32 | (uint64_t)w->descriptorCount << 48;
    if (w->pBufferInfo) { *out++ = (uint64_t)w->pBufferInfo->buffer; *out++ = w->pBufferInfo->offset; *out++ = w->pBufferInfo->range; }
    else if (w->pImageInfo) { *out++ = (uint64_t)w->pImageInfo->sampler; *out++ = (uint64_t)w->pImageInfo->imageView; *out++ = w->pImageInfo->imageLayout; }
    else if (w->pTexelBufferView) { *out++ = (uint64_t)*w->pTexelBufferView; *out++ = 0; *out++ = 0; }
    else { *out++ = 1; *out++ = 1; *out++ = 1; }
}
static int push_same(VkPipelineBindPoint bp, VkPipelineLayout layout) {
    int c = bp == VK_PIPELINE_BIND_POINT_COMPUTE;
    size_t words = 2 + 4 * (size_t)g_w.n;
    if (V.replay_hot && g_pd[c].n == words && g_pd[c].w[0] == (uint64_t)layout) {
        int same_bindings = 1, changed = 0, delta = g_de.push_delta;
        g_dwn = 0;
        for (uint32_t i = 0; i < g_w.n; i++) {
            const VkWriteDescriptorSet *w = &g_w.w[i];
            if (w->descriptorCount != 1) { g_pd[c].n = 0; return 0; }
            uint64_t next[4], *prev = &g_pd[c].w[2 + 4 * i];
            push_words(w, next);
            if (!memcmp(prev, next, sizeof next)) continue;
            changed = 1;
            if (prev[0] != next[0]) same_bindings = 0;
            if (delta && same_bindings) g_dw[g_dwn++] = *w;
            memcpy(prev, next, sizeof next);
        }
        if (!changed && g_de.push_dedup) { g_pd_skip++; g_pd_skip_all++; return 1; }
        g_pd_push++; g_pd_push_all++;
        if (same_bindings && g_dwn) { g_pd_delta_w += g_dwn; g_pd_delta_all += g_w.n; return 2; }
        return 0;
    }
    static uint64_t *buf; static size_t cap;
    size_t need = 2 + (size_t)g_w.n * 5, k = 0;
    if (need > cap) {
        uint64_t *next = realloc(buf, need * 2 * sizeof *buf);
        if (!next) { g_pd[c].n = 0; return 0; }
        buf = next; cap = need * 2;
    }
    buf[k++] = (uint64_t)layout; buf[k++] = g_w.n;
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i];
        if (w->descriptorCount != 1) return (g_pd[bp == VK_PIPELINE_BIND_POINT_COMPUTE].n = 0), 0;   // (the walk writes one descriptor per write)
        push_words(w, &buf[k]); k += 4;
    }
    if (g_de.push_dedup && g_pd[c].n == k && !memcmp(g_pd[c].w, buf, k * sizeof *buf)) { g_pd_skip++; g_pd_skip_all++; return 1; }
    // DM_VK_PUSH_DELTA (live, on with Turnip, where Ocarina of Time ran with it since 1.3.4; off with other drivers until phone-checked): the same layout and the same writes in the same order as the last push, some of them with other descriptors:
    // only those are pushed. Vulkan lets push descriptors be updated incrementally; the others stay as the last push left them (until the set is disturbed: a new command
    // buffer or part, a set bound in its place, which forget g_pd)
    g_dwn = 0;
    if (g_de.push_delta && g_pd[c].n == k && g_pd[c].w[0] == buf[0] && g_pd[c].w[1] == buf[1]) {
        int ok = 1;
        for (uint32_t i = 0; i < g_w.n && ok; i++) {
            const uint64_t *a = g_pd[c].w + 2 + 4 * (size_t)i, *b = buf + 2 + 4 * (size_t)i;
            if (a[0] != b[0]) ok = 0; else if (memcmp(a + 1, b + 1, 3 * sizeof *a)) g_dw[g_dwn++] = g_w.w[i];
        }
        if (!ok) g_dwn = 0;
    }
    if (k > g_pd[c].cap) {
        uint64_t *next = realloc(g_pd[c].w, k * 2 * sizeof *buf);
        if (!next) { g_pd[c].n = 0; return 0; }
        g_pd[c].w = next; g_pd[c].cap = k * 2;
    }
    memcpy(g_pd[c].w, buf, k * sizeof *buf); g_pd[c].n = k; g_pd_push++; g_pd_push_all++;
    if (g_dwn) { g_pd_delta_w += g_dwn; g_pd_delta_all += g_w.n; return 2; }
    return 0;
}
static int g_sets_dry, g_dry_pool;   // DM_VK_INSTANCE: bind_sets only builds the writes (g_w) when g_sets_dry is set, and sets_push binds them later
// A set written with vkUpdateDescriptorSets (a layout with more descriptors than maxPushDescriptors) gets no null descriptor: an unbound image takes a placeholder (the
// 1x1 zero images of a device without null descriptors, placeholder()), an unbound buffer the zero or sink span. Null descriptors are valid there with robustness2's
// nullDescriptor, but Qualcomm's driver (Adreno 740, 1.3.128 build 69e13475cb) dereferences a null image view or buffer in vkUpdateDescriptorSets (SIGSEGV at 0x48,
// vkUpdateDescriptorSets+376: issue #249, Ocarina of Time in water and at area transitions) and takes the compositor down with it; its push descriptors take the same
// nulls. A workaround for that driver, made for every driver since it is valid everywhere and reads the same zeros: pushed sets keep their null descriptors.
// Texel buffers (bound only as null here) and 1D or multisampled images (no placeholder) stay null. DM_VK_SET_NULLS=1 writes null descriptors into sets as before
static void set_no_nulls(void) {
    static int on = -1; if (on < 0) on = !VKA_ENV("DM_VK_SET_NULLS", 0);
    if (!on || !V.null_desc) return;   // (without null descriptors stage_writes already wrote placeholders)
    VkImageView placeholder(uint8_t dim, int storage);
    for (uint32_t k = 0; k < g_w.n; k++) {
        VkWriteDescriptorSet *w = &g_w.w[k];
        if (w->pImageInfo && w->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER && !w->pImageInfo->imageView) {
            VkImageView v = placeholder(g_w.dim[k], w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
            if (v) { g_w.ii[k].imageView = v; g_w.ii[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL; w->pImageInfo = &g_w.ii[k]; }
        } else if (w->pBufferInfo && !w->pBufferInfo->buffer) {
            int st = w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            g_w.bi[k] = (VkDescriptorBufferInfo){st ? g_sink.buf : g_zero.buf, st ? g_sink.off : g_zero.off, 65536}; w->pBufferInfo = &g_w.bi[k];
        }
    }
}
// The writes of g_w bound: pushed (only what changed since the last push) or as a set, and the texture pool set
static int sets_push(const vka_layout *lay, VkPipelineBindPoint bp, int any_pool) {
    uint64_t t2_ = g_prof ? cntvct() : 0;
    if (lay->push) { int ps = g_w.n ? push_same(bp, lay->layout) : 1;
                     if (ps == 0) vk.vkCmdPushDescriptorSetKHR(g_cb, bp, lay->layout, 0, g_w.n, g_w.w);
                     else if (ps == 2) vk.vkCmdPushDescriptorSetKHR(g_cb, bp, lay->layout, 0, g_dwn, g_dw); }
    else {
        g_pd[bp == VK_PIPELINE_BIND_POINT_COMPUTE].n = 0;   // set 0 bound as a set: the last push is no longer what the draws see
        VkDescriptorSet set = vka_set_alloc(lay->set0); if (!set) return 0;
        for (uint32_t i = 0; i < g_w.n; i++) g_w.w[i].dstSet = set;
        set_no_nulls();
        if (g_w.n) vk.vkUpdateDescriptorSets(V.dev, g_w.n, g_w.w, 0, NULL);
        vk.vkCmdBindDescriptorSets(g_cb, bp, lay->layout, 0, 1, &set, 0, NULL);
    }
    if (g_prof) g_ps[2] += cntvct() - t2_;
    if (any_pool) vka_tex_null_flush(g_cb);   // slots written with the null view whose storage now has an image (vka_tex.c "Texture objects over storage an image holds")
    if (any_pool) vka_tex_pfb_draw();   // (its pool reads are reported: this submission copies the bitmap out, vka_tex.c "Texture pool reads")
    if (any_pool) {   // set 1 the pool, and in the same call set 2 the pool reads' bitmap when they are reported (vka_tex.c "Texture pool reads")
        VkDescriptorSet ps[2] = {vka_bindless_set(), vka_pfb_set()};
        if (ps[0]) vk.vkCmdBindDescriptorSets(g_cb, bp, lay->layout, 1, ps[1] ? 2 : 1, ps, 0, NULL); else VRED_ONCE("a shader reads the texture pool and there is no pool set");
    }
    return 1;
}
static void memu_bind_arena(void);
static int bind_log_hit(uint64_t a, uint64_t b);
typedef struct {
    VkDescriptorBufferInfo info;
    uint32_t resource_index;
} lighting_snapshot;

static int bind_sets(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, VkPipelineBindPoint bp, c0_at *c0, uint32_t first_write,
                     const lighting_snapshot *lighting) {
    if (V.descriptor_join) g_bind_fence = UINT64_MAX;   // sampled once, on the first combined binding hit
    g_w.n = first_write;
    g_noutputs = g_atlas_n = 0;
    int any_pool = 0;
    uint64_t t1_ = g_prof ? cntvct() : 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st]; if (!s) continue;
        if (st == 1 && d->rast_discard) continue;   // no fragments: its stage's records are not read (the layout keeps them unwritten: partially bound is not needed for push descriptors)
        int n = g_wk.n[st];
        if (n < 0) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16) VRED("shader %016llx: %s; skipped", (unsigned long long)s->key, g_wk.why[st]); return 0; }
        any_pool |= g_wk.pool[st];
        // Read the dispatch inputs before stage_writes marks possible stores
        // through aliasing storage descriptors as opaque.
        if (st == 5 && g_wk.pool[st] && bp == VK_PIPELINE_BIND_POINT_COMPUTE && !g_sets_dry) {
            int hlog = VKA_ENV("DM_VK_POOL_HANDLES_LOG", 0) > 0 && bind_log_hit(sh[5]->key, 0);
            if (hlog || VKA_ENV("DM_VK_POOL_HANDLES", 1)) {   // its uniform buffers' handles: images made before it reads them (vka_tex.c "Handle tables")
                for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *x = &g_wk.r[5][i];
                    if (x->desc != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) continue;
                    static uint32_t wd[16384]; size_t n;
                    if (x->what == VKA_R_DRV && x->bank == DMSH_PUSH_BANK) {
                        n = sizeof d->b.push.compute / sizeof *wd;
                        memcpy(wd, d->b.push.compute, sizeof d->b.push.compute);
                    } else {
                        if (x->what != VKA_R_BUF || !x->addr || !x->size || x->size > sizeof wd) continue;
                        n = (size_t)(x->size / 4);
                        if (!vka_tex_handle_words(x->addr, wd, n)) continue;
                    }
                    if (hlog) vka_tex_handle_log(wd, n, sh[5]->key, (int)x->binding);
                    if (VKA_ENV("DM_VK_POOL_HANDLES", 1)) vka_tex_handle_prefetch(g_cb, wd, n); }
            }
        }
        uint32_t first = g_w.n;
        if (!stage_writes(d, st, s, g_wk.r[st], n, g_wk.pool[st], st == 5 ? c0 : NULL)) return 0;
        if (st == 1 && lighting && lighting->info.buffer) g_w.bi[first + lighting->resource_index] = lighting->info;
    }
    if (g_prof) g_ps[1] += cntvct() - t1_;
    if (sh[2] && sh[2]->gs_fx > 0 && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {   // the claim words, zeroed (vka_spv_gs_claim); bound also when the draw takes no claim (the layout has them)
        if (g_w.n == 512) { VRED_ONCE("more than 512 descriptors in one draw"); return 0; }
        VkDeviceSize n = 4 * (VkDeviceSize)(g_claim_words ? g_claim_words : 1); vka_span cs;
        if (!vka_scratch(n, V.sb_align, &cs)) return 0;
        memset(cs.ptr, 0, (size_t)n);
        uint32_t k = g_w.n++;
        g_w.bi[k] = (VkDescriptorBufferInfo){cs.buf, cs.off, n};
        g_w.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = VKA_GS_CLAIM_BINDING, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &g_w.bi[k]};
    }
    if (sh[0] && sh[0]->memu == 2 && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) memu_bind_arena();   // a mesh draw through compute: the arena it draws (vka_memu_draw.inc)
    if (g_sets_dry) { g_dry_pool = any_pool; return 1; }   // DM_VK_INSTANCE: the writes only (sets_push binds them)
    return sets_push(lay, bp, any_pool);
}
// Already resolved by the binding walk. Stop after eight distinct pending samples, leaving the real
// view and texel-buffer checks in their original order. An ID bound for storage too stays out.
static int ahead_images(vka_shader *const sh[VKA_NSTAGE]) {
    int ids[RA_GROUP], n = 0;
    for (int st = 0; st < VKA_NSTAGE && n < RA_GROUP; st++) if (sh[st]) {
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st] && n < RA_GROUP; i++) {
            int id = r[i].tid;
            if (id <= 0 || r[i].what != VKA_R_TEX) continue;
            int j = 0; while (j < n && ids[j] != id) j++;
            if (j == n && vka_tex_id_pending(id)) ids[n++] = id;
        }
    }
    for (int st = 0; st < VKA_NSTAGE && n; st++) if (sh[st]) {
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_IMG)
            for (int j = 0; j < n; j++) if (ids[j] == r[i].tid) { memmove(ids + j, ids + j + 1, (--n - j) * sizeof *ids); break; }
    }
    return n && vka_tex_ahead(ids, n);
}
// Images first used by a draw (from the walk, walk_all), or remade with storage use (vka_tex.c img_storage_upgrade): dry = only whether there is one
static int make_images(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int dry) {
    (void)d; int any = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st]) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (!r[i].tid || (r[i].what == VKA_R_TEX && vka_slot_ready(VKA_SLOT(st, i), r[i].tid, r[i].dim))) continue;
            if (vka_tex_id_pending_rec(r[i].tid, r[i].dim, r[i].what == VKA_R_TEX) || (r[i].what == VKA_R_IMG && vka_tex_id_storage_pending(r[i].tid))) {
                any = 1; if (dry) return 1;
                vka_tex_id_view(r[i].tid, g_cb, r[i].dim, wbf_view_of_binding(r[i].what == VKA_R_IMG, r[i].flags, DMSH_VK_BF_RW), NULL);
            }
            if ((r[i].what == VKA_R_TEX || r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) && vka_tbuf_pending(r[i].tid, r[i].dim)) {
                any = 1; if (dry) return 1;
                vka_tbuf_refresh(r[i].tid, r[i].dim, g_cb);   // after the pass flushed its writes, only 1D/2D copies can still be pending
            }
        }
    }
    return any;
}

// The draw writes memory: a storage buffer or image it writes, raw global stores (their write log), a geometry shader's claimed writes (from the walk, walk_all)
static int draw_writes(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (sh[2] && sh[2]->gs_fx > 0) return 1;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].flags & DMSH_VK_BF_RW) || r[i].what == VKA_R_IMG || r[i].what == VKA_R_GMEM_LOG) return 1;
    }
    return 0;
}
// Without a target the draw changes nothing: its bindings are all known and none writes memory, and no counter or transform feedback sees it
static int draw_idle(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (d->tf_on || vka_oq_counting()) return 0;
    for (int st = 0; st < VKA_NSTAGE; st++) if (sh[st] && (g_wk.n[st] < 0 || g_wk.pool[st])) return 0;
    return !draw_writes(sh, d);
}
// After a game barrier taken inside the pass (vka_rp_game_barrier): this draw needs the pass ended first when it writes memory (earlier draws of the pass may read what it
// overwrites), reads the texture pool directly (any texture, the pass's targets among them), or samples a texture whose image the pass draws into
static int bar_hazard(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (draw_writes(sh, d)) { g_pw[PW_WRITES]++; return 1; }
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.pool[st] || g_wk.n[st] < 0) { g_pw[PW_POOL]++; return 1; }
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_TEX && r[i].tid && !vka_slot_ready(VKA_SLOT(st, i), r[i].tid, r[i].dim) && vka_tex_id_in_pass_rec(r[i].tid, r[i].dim)) { g_pw[PW_TARGET]++; return 1; }
    }
    return 0;
}
static int depth_sampled(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_TEX && r[i].tid && !vka_slot_ready(VKA_SLOT(st, i), r[i].tid, r[i].dim) && vka_tex_id_in_pass_rec(r[i].tid, r[i].dim) == 2) return 1;
    }
    return 0;
}
// A bounded metadata snapshot after a geometry miss. No placement or reads of guest bytes.
// Replay thread only. A probe at an unknown extent checks the first element, never the entire draw.
enum { GEO_VERTEX, GEO_VERTEX_UNKNOWN, GEO_INDEX, GEO_INDEX_INDIRECT };
// Mode 3 paired with DM_VK_RT_LOG=skips@<frame>. Replay thread, just before
// this indirect index rejection enters the skip counters. Subtract adjacent rows
// for a half-open interval between failures, never a count of GPU primitives.
static void geometry_totals(uint64_t before) {
    static unsigned epoch, lines;
    static uint64_t last;
    rtl_update();
    if (!g_rtl_skips) return;
    if (epoch != g_rtl_epoch) { epoch = g_rtl_epoch; lines = 0; }
    if (lines >= 12) return;
    uint64_t frame = vka_frame();
    if (frame < g_rtl_first || (lines && frame < last + 60) || !rtl_room()) return;
    lines++;
    last = frame;
    vka_skip_counts skipped;
    uint64_t total = vka_draw_skip_counts(&skipped), draws = 0;
    for (int i = 0; i < VKS_REASONS; i++) draws += skipped.count[0][i];
    VLOG("geometry totals epoch=%u frame=%llu indexBefore=%llu draws=%llu drawSkips=%llu dispatches=%llu dispatchSkips=%llu",
         epoch, (unsigned long long)frame, (unsigned long long)before, (unsigned long long)g_draws, (unsigned long long)draws,
         (unsigned long long)g_dispatches, (unsigned long long)(total - draws));
}
static __attribute__((cold, noinline)) uint64_t geometry_miss(unsigned kind, uint64_t addr, uint64_t bytes, unsigned alignment) {
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    int mode = VKA_ENV("DM_VK_GEOMETRY_MISS", 2);
#else
    int mode = VKA_ENV("DM_VK_GEOMETRY_MISS", 0);
#endif
    if (!mode) return 0;
    static const char *const names[] = {"vertex", "vertex-unknown", "index", "index-indirect"};
    static uint64_t hits[4];
    uint64_t count = ++hits[kind];
    if (mode == 3 && kind == GEO_INDEX_INDIRECT) geometry_totals(count - 1);
    if (count > (1u << 20) || (count & (count - 1))) return 0;
    extern const char *nvn_sparse_buffer_snapshot(uint64_t, uint64_t *);
    extern uint64_t nvn_sparse_buffer_run(uint64_t, uint64_t, uint64_t *);
    extern uint64_t nvn_sparse_gen(void);
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), gen, p = 0;
    uint64_t probe = bytes && bytes < 65536 ? bytes : bytes ? 65536 : alignment;
    VkBuffer buf; VkDeviceSize off = 0;
    uint64_t direct = vka_addr_run(addr, probe, &buf, &off);
    uint64_t mapped = direct ? 0 : nvn_sparse_buffer_run(addr, probe, &p);
    uint64_t placed = mapped ? vka_addr_run(p, mapped, &buf, &off) : 0;
    const char *page = nvn_sparse_buffer_snapshot(addr, &gen);
    if (mode == 4 && ((kind == GEO_VERTEX && mapped) || (kind == GEO_INDEX_INDIRECT && !direct))) {
        extern void vka_geometry_projection(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, int);
        vka_geometry_projection(count, addr, bytes, sg, mg, kind == GEO_INDEX_INDIRECT);
    }
    // Mode 2 samples the first physical run, never a bound on GPU-generated indices.
    // One more byte distinguishes a split mapping from a hole or end of reservation.
    if ((mode == 2 || mode == 3) && mapped && (kind == GEO_VERTEX || kind == GEO_INDEX_INDIRECT)) {
        const uint64_t cap = 32ull << 20;
        uint64_t limit = bytes && bytes < cap ? bytes : cap;
        uint64_t base = 0, next = 0, run = nvn_sparse_buffer_run(addr, limit, &base);
        VkDeviceSize offset;
        uint64_t backed = run ? vka_addr_run(base, run, &buf, &offset) : 0;
        const char *end = run == limit ? (bytes && bytes <= cap ? "extent" : "cap") :
                          !run ? "lost" :
                          nvn_sparse_buffer_run(addr + run, 1, &next) ? "split" : "hole/end";
        VRED("geometry span %s #%llu limit %llu contiguous %llu backed %llu stop %s changed %d",
             names[kind], (unsigned long long)count, (unsigned long long)limit,
             (unsigned long long)run, (unsigned long long)backed, end,
             sg != nvn_sparse_gen() || mg != vka_mem_gen());
    }
    int changed = sg != nvn_sparse_gen() || mg != vka_mem_gen();
    VRED("geometry miss %s #%llu bytes %llu probe %llu direct %llu mapped %llu placed %llu align %u remainder %d page %s gen %llu changed %d",
         names[kind], (unsigned long long)count, (unsigned long long)bytes, (unsigned long long)probe,
         (unsigned long long)direct, (unsigned long long)mapped, (unsigned long long)placed, alignment,
         direct || placed ? (int)(off % alignment) : -1, page, (unsigned long long)gen, changed);
    return (mode == 2 || mode == 3) && kind == GEO_INDEX_INDIRECT ? count : 0;
}

// Mode 3 only, sampled rejected draws. Separate budgets for indices and streams.
static __attribute__((cold, noinline)) void geometry_prefix_pair(const vka_dstate *d, unsigned used,
                                                               uint64_t sample, uint64_t ib) {
    extern uint64_t nvn_geometry_prefix(uint64_t, uint64_t, unsigned *, uint64_t *);
    extern uint64_t nvn_sparse_gen(void);
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), budget = 32ull << 20, cold, total = 0;
    unsigned runs, full = 0, short_span = 0, unknown = 0, pieces = 0;
    uint64_t prefix = nvn_geometry_prefix(ib, budget, &runs, &cold);
    uint64_t undemanded = 0;
    for (unsigned st = 0; st < 16; st++) if (used >> st & 1) {
        uint64_t a = d->vbuf[st].address, n = d->vbuf[st].size, unasked;
        VkBuffer b; VkDeviceSize off;
        unsigned parts;
        if (!a || !n || n > budget || vka_addr_run(a, n, &b, &off)) { unknown++; continue; }
        budget -= n;
        uint64_t k = nvn_geometry_prefix(a, n, &parts, &unasked);
        if (!k) { unknown++; continue; }
        if (k == n) full++; else short_span++;
        total += k;
        pieces += parts;
        undemanded += unasked;
    }
    VRED("geometry prefixes #%llu index %llu runs %u undemanded %llu vertex %llu runs %u undemanded %llu full %u short %u unknown %u changed %d",
         (unsigned long long)sample, (unsigned long long)prefix, runs, (unsigned long long)cold,
         (unsigned long long)total, pieces, (unsigned long long)undemanded, full, short_span, unknown,
         sg != nvn_sparse_gen() || mg != vka_mem_gen());
}
// Same rejected draw only. Limit the combined page walk across all used streams.
static __attribute__((cold, noinline)) void geometry_pair(const vka_dstate *d, unsigned used, uint64_t sample,
                                                        int multi, unsigned records, int ready) {
    extern uint64_t nvn_sparse_buffer_run(uint64_t, uint64_t, uint64_t *);
    extern uint64_t nvn_sparse_gen(void);
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), budget = 32ull << 20;
    unsigned direct = 0, full = 0, backed = 0, broken = 0, unknown = 0;
    for (unsigned st = 0; st < 16; st++) if (used >> st & 1) {
        uint64_t a = d->vbuf[st].address, n = d->vbuf[st].size, p = 0;
        VkBuffer b; VkDeviceSize o;
        if (!a || !n) { unknown++; continue; }
        uint64_t raw = vka_addr_run(a, n, &b, &o);
        if (raw) { if (raw == n) direct++; else broken++; continue; }
        if (n > budget) { unknown++; continue; }
        budget -= n;
        if (nvn_sparse_buffer_run(a, n, &p) != n) { broken++; continue; }
        full++;
        backed += vka_addr_run(p, n, &b, &o) == n;
    }
    VRED("geometry pair #%llu multi %d records %u gpuArgs %d streams direct %u contiguous %u backed %u broken %u unknown %u changed %d",
         (unsigned long long)sample, multi, records, ready, direct, full, backed, broken, unknown,
         sg != nvn_sparse_gen() || mg != vka_mem_gen());
}

#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// firstIndex can skip a hole. Remember contiguous coverage through the logical
// pool end, or the size of a small tail that still needs its runs checked.
typedef struct {
    uint64_t addr, fence, mapping, segment, finalizations, physical, span, split;
    VkBuffer buf;
    VkDeviceSize off;
} index_tail_hit;
static index_tail_hit *index_tail_lookup(uint64_t addr) {
    extern uint64_t nvn_sparse_index_remaining(uint64_t), nvn_sparse_gen(void), nvn_pool_fin(void);
    // Unplacement retires resources against the last reserved submission.
    // Inline replay synthesizes last+1 and has no such reservation.
    uint64_t last = vka_fence_last();
    uint64_t f = vka_rp_fence();
    if (!addr || !f || f > last) return NULL;
    static __thread index_tail_hit cache[8];
    index_tail_hit *c = &cache[((addr >> 12) ^ (addr >> 4)) & 7];
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), fin = nvn_pool_fin();
    if (c->addr == addr && c->fence == f && c->mapping == sg && c->segment == mg && c->finalizations == fin)
        return c;

    index_tail_hit t = {.addr=addr, .fence=f, .mapping=sg, .segment=mg, .finalizations=fin};
    uint64_t p;
    VkBuffer b; VkDeviceSize off;
    // Reject absent or short placements before attempting a full page walk.
    if (vka_buffer_run(addr, 1, &b, &off, &p) == 1 && p != addr) {
        uint64_t n = nvn_sparse_index_remaining(addr);
        if (n && n <= UINT64_MAX - addr && n <= UINT64_MAX - p &&
            vka_addr(p, n, &b, &off, NULL) &&
            vka_buffer_run(addr, n, &t.buf, &t.off, &t.physical) == n &&
            t.physical == p && t.buf == b && t.off == off) t.span = n;
        else if (n <= NVN_INDEX_GATHER_BYTES) t.split = n;
    }
    if (sg != nvn_sparse_gen() || mg != vka_mem_gen() || fin != nvn_pool_fin()) return NULL;
    *c = t;
    return c;
}
static const index_tail_hit *index_tail(uint64_t addr) {
    const index_tail_hit *t = index_tail_lookup(addr);
    return t && t->span ? t : NULL;
}
static int index_tail_pending(const index_tail_hit *t) {
    return vka_ub_overlaps(t->addr, t->span) || vka_ub_overlaps(t->physical, t->span);
}
typedef struct { uint64_t fence, pages, segments, fin; } geometry_epoch;
static int geometry_current(const geometry_epoch *e) {
    extern uint64_t nvn_sparse_gen(void), nvn_pool_fin(void);
    return !UB.n && e->fence == vka_rp_fence() && e->pages == nvn_sparse_gen() &&
           e->segments == vka_mem_gen() && e->fin == nvn_pool_fin();
}
// Resolve every byte before ending a pass or recording a transfer. The GPU
// still owns the indirect arguments, so keep the base and all firstIndex values.
static void geometry_gather(uint64_t a, uint64_t n, unsigned width, int indirect,
                            int vertex, geometry_epoch *batch, vka_span *out) {
    extern int nvn_sparse_buffer_candidate(uint64_t);
    extern uint64_t nvn_sparse_index_remaining(uint64_t), nvn_sparse_gen(void), nvn_pool_fin(void);
    extern int vka_pool_covers(uint64_t, uint64_t);
    if (a % width || n > NVN_INDEX_GATHER_BYTES || a > UINT64_MAX - n) return;
    // Ordinary placements are page aligned (pg_align). Keep in-page binds and
    // any draw already covered by one segment out of the transfer path.
    if (!indirect && !nvn_sparse_buffer_candidate(a) &&
        (n <= 4096 - (a & 4095) || vka_addr(a, n, NULL, NULL, NULL))) return;
    uint64_t f = vka_rp_fence();
    if (!f || f > vka_fence_last()) return;
    uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), fin = nvn_pool_fin();
    int placed = 0;
    index_tail_hit *tail = NULL;
    if (indirect) {
        VkBuffer b; VkDeviceSize off;
        uint64_t first = vka_addr_run(a, NVN_INDEX_GATHER_BYTES, &b, &off);
        if (first) {
            // Only consult the pool registry at a boundary between placements.
            // Preserve the original binding if a complete tail cannot be proven.
            extern uint64_t vka_pool_remaining(uint64_t);
            if (first == NVN_INDEX_GATHER_BYTES || a >= UINT64_MAX - first ||
                !vka_addr(a + first, 1, NULL, NULL, NULL)) return;
            n = vka_pool_remaining(a);
            if (n <= first || n > NVN_INDEX_GATHER_BYTES) return;
            placed = 1;
        } else {
            if (!nvn_sparse_buffer_candidate(a)) return;
            tail = index_tail_lookup(a);
            if (!tail || !tail->split) return;
            n = tail->split;
        }
    }
    if (n < width || a > UINT64_MAX - n) return;
    VkBuffer src[NVN_INDEX_GATHER_RUNS];
    VkBufferCopy regions[NVN_INDEX_GATHER_RUNS];
    unsigned nr = 0;
    for (uint64_t pos = 0; pos < n;) {
        uint64_t p; VkDeviceSize off;
        uint64_t k = nr < NVN_INDEX_GATHER_RUNS ? vka_buffer_run(a + pos, n - pos, &src[nr], &off, &p) : 0;
        if (!k) {
            // A gap or too many runs applies to every index width. The thread-local entry expires
            // on remap, placement change, pool finalization or a new submission. Never cache data.
            if (tail) tail->split = 0;
            return;
        }
        if (k == n || off % width || k > UINT64_MAX - off) return;
        if (!pos && !indirect) {
            placed = p == a;
            if (placed ? !vka_pool_covers(a, n) : n > nvn_sparse_index_remaining(a)) return;
        }
        if ((p == a + pos) != placed) return;
        regions[nr++] = (VkBufferCopy){off, pos, k};
        pos += k;
    }
    vka_span s;
    // Keep the low address bits used for vertex attribute alignment.
    unsigned pad = vertex ? (a & 15) : 0;
    if (!vka_scratch_indices(n + pad, vertex ? 16 : 4, &s)) return;
    s.off += pad; s.ptr += pad;
    if (R.on) vka_rp_end();   // Also emits deferred writes to physical aliases.
    geometry_epoch now = {f, sg, mg, fin};
    if (!geometry_current(&now)) return;
    // All vertex copies read guest buffers and write disjoint scratch ranges.
    // Bracket them as one transfer. Index gathers are independent.
    if (!vertex || !batch->fence) {
        vka_barrier(g_cb);
        *batch = now;
    }
    for (unsigned i = 0; i < nr; i++) {
        regions[i].dstOffset += s.off;
        vk.vkCmdCopyBuffer(g_cb, src[i], s.buf, 1, &regions[i]);
    }
    if (!vertex) vka_barrier(g_cb);
    *out = s;
}
static void index_gather(const p_draw_idx *di, int indirect, geometry_epoch *epoch, vka_span *out) {
    if ((unsigned)di->itype > 2 || (!indirect && di->count <= 0)) return;
    unsigned width = 1u << di->itype;
    geometry_gather(di->ibuf, indirect ? 0 : (uint64_t)di->count * width, width, indirect, 0, epoch, out);
}
#endif

// A direct draw names the entire index range. An indirect draw only supplies the base,
// so it cannot use a sparse run whose end may be before the last index read by the GPU.
static inline int index_range(const p_draw_idx *di, int indirect, size_t isz, VkBuffer *b, VkDeviceSize *off) {
    uint64_t n = indirect ? isz : isz * (uint64_t)(di->count > 0 ? di->count : 1);
    if (!vka_addr(di->ibuf, n, b, off, NULL)) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (indirect) {
            const index_tail_hit *t = index_tail(di->ibuf);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
            if ((!t || t->span < isz) && (unsigned)di->itype <= 2 && !UB.n)
                return vka_geometry_view(di->ibuf, 0, isz, 1, b, off);
#endif
            if (!t || (unsigned)di->itype > 2 || t->span < isz ||
                (t->addr % isz) || (t->off % isz) || (UB.n && index_tail_pending(t))) return 0;
            *b = t->buf; *off = t->off;
            return 1;
        }
#endif
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        if (indirect || di->count <= 0 || (unsigned)di->itype > 2) return 0;
        if (vka_buffer_run(di->ibuf, n, b, off, NULL) != n)
            return !UB.n && vka_geometry_view(di->ibuf, n, isz, 1, b, off);
#else
        if (indirect || di->count <= 0 || (unsigned)di->itype > 2 || vka_buffer_run(di->ibuf, n, b, off, NULL) != n) return 0;
#endif
    }
    return !(*off % isz);
}
// Deferred writes are queued against placed memory. A virtual index range can read the same bytes.
static int index_pending(uint64_t addr, uint64_t n, int indirect) {
    if (vka_ub_overlaps(addr, n)) return 1;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (indirect) {
        const index_tail_hit *t = index_tail(addr);
        return t && index_tail_pending(t);
    }
#endif
    VkBuffer b; VkDeviceSize off; uint64_t p;
    return !indirect && vka_buffer_run(addr, n, &b, &off, &p) == n && p != addr && vka_ub_overlaps(p, n);
}
// When inline updates are deferred in UB: a draw with raw global memory access, or whose storage, vertex, index or indirect buffer overlaps UB, or whose overlapping UBO has an uncompleted opaque GPU write or bytes the CPU may still write before it answers a wait, ends the pass first
static int ub_hazard(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int mesh, const p_draw *dw, const p_draw_idx *di) {
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.n[st] < 0) return 1;
        const vka_res *r = g_wk.r[st];
        // Raw global memory (loads or stores through guest addresses, no descriptor: the address table is bound) could read or write the range of a deferred update, which is only
        // in guest RAM at the pass end: its addresses are not known here, so such a draw ends the pass first
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_GMEM_MAP) {
            static int n_gm; if (n_gm++ < 8) VLOGQ(draw, "pass ended: a draw with raw global memory access while inline uniform updates are deferred (%d so far)", n_gm);
            return 1;
        }
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (r[i].what != VKA_R_BUF) continue;
            if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                if (vka_ub_overlaps(r[i].addr, r[i].size ? r[i].size : V.sb_range)) return 1;
            } else if (r[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
                uint64_t sz = !r[i].size || r[i].size > V.ub_range ? (r[i].size ? V.ub_range : (65536 < V.ub_range ? 65536 : V.ub_range)) : r[i].size;
                // (behind an unsignalled gate the shadow's other bytes are still the CPU's to write: the GPU reads them in place once the gate opens)
                if (vka_ub_overlaps(r[i].addr, sz) && (!vka_tex_gw_read(r[i].addr, sz, NULL) || (vka_rp_gate_pending() && !ub_shadow_owned(&UB, r[i].addr, sz)))) return 1;
            }
        }
    }
    if (!mesh) {
        for (int st = 0; st < 16; st++) if (d->vbuf[st].address && vka_ub_overlaps(d->vbuf[st].address, d->vbuf[st].size ? d->vbuf[st].size : 65536)) return 1;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        // A complete sparse binding must start at the first translated byte and
        // continue linearly. Check that entire possible alias without walking
        // every page for each draw with pending updates. vin_bind proves the run.
        for (int st = 0; st < 16; st++) {
            uint64_t a = d->vbuf[st].address, n = d->vbuf[st].size, p;
            VkBuffer b; VkDeviceSize off;
            if (a && n && a <= UINT64_MAX - n && vka_rp_prep_fence() &&
                vka_buffer_run(a, 1, &b, &off, &p) && p != a &&
                (p > UINT64_MAX - n || vka_ub_overlaps(p, n))) return 1;
        }
#endif
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        // A later page can alias any deferred physical write.
        extern int nvn_sparse_buffer_candidate(uint64_t);
        if (di && di->ibuf && nvn_sparse_buffer_candidate(di->ibuf)) return 1;
        for (int i = 0; i < 16; ++i)
            if (d->vbuf[i].address && nvn_sparse_buffer_candidate(d->vbuf[i].address)) return 1;
#endif
        if (di && di->ibuf) {
            size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
            if (index_pending(di->ibuf, di->ind ? 65536 : isz * (uint64_t)(di->count > 0 ? di->count : 1), !!di->ind)) return 1;
        }
    }
    uint64_t ind = dw ? dw->ind : di ? di->ind : 0;
    return ind && vka_ub_overlaps(ind, 20);
}

// ---------- Draws ----------
// A program's shaders by its serial (a program that gets new shaders gets a new serial, hle_nvn.c), remembered for the draws after: the shader table's lock and lookup
// were taken once per stage of every draw
static struct { uint64_t serial; vka_progsh ps; } g_pm[64];
static int resolve(const prog_t *p, int st, vka_shader **out, unsigned *bad) {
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
// The vertex buffers the command buffer holds (slot: buffer, offset, size): a draw binds only the slots that changed, consecutive ones in one call. Vulkan keeps vertex
// buffer bindings across pipeline binds and passes for the life of the command buffer; forgotten with the dynamic state (vka_dyn_invalidate: a new command buffer or
// part). Profile p2: vin_bind was 13 % of the replay thread, one vkCmdBindVertexBuffers2 a stream a draw. DM_VK_VB_FILTER=0 (live): every slot every draw
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// Gathered vertex bytes belong only to this draw. Recheck any short binding.
static struct { uint32_t mask; int pending; geometry_epoch epoch; vka_span span[16]; } VG;
#endif
static struct { int valid, vin_stale; uint32_t vi_ser; VkBuffer b[33]; VkDeviceSize o[33], sz[33]; uint32_t vnb, vna; VkVertexInputBindingDescription2EXT vb[33]; VkVertexInputAttributeDescription2EXT va[32]; } VB;
static vka_vb_memo VB_MEMO;
static vka_shader *g_fs_sub;
static int g_pp_side;
static void vb_set(uint32_t slot, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, uint32_t *n0, uint32_t *nn, VkBuffer *rb, VkDeviceSize *ro, VkDeviceSize *rs) {
    if (slot >= 33) return;
    if (VB.valid && g_vb_filter && VB.b[slot] == b && VB.o[slot] == o && VB.sz[slot] == sz) return;
    VB.b[slot] = b; VB.o[slot] = o; VB.sz[slot] = sz;
    if (*nn && *n0 + *nn != slot) { vk.vkCmdBindVertexBuffers2(g_cb, *n0, *nn, rb, ro, rs, NULL); *nn = 0; }   // a run ends: bound in one call
    if (!*nn) *n0 = slot;
    rb[*nn] = b; ro[*nn] = o; rs[*nn] = sz; (*nn)++;
}
static void vin_bind(vka_dstate *d) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    VG.pending = 0;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    // Instance runs can come here without vin_bind_kept. A descriptor
    // update between gather and bind may have retired the whole group.
    if (VG.mask && !geometry_current(&VG.epoch)) VG.mask = 0;
#endif
#endif
    if (!VB.valid) { memset(&VB, 0, sizeof VB); vka_vb_memo_reset(&VB_MEMO); }
    // The vertex input state too only when it changed (it was set every draw: up to 65 descriptions copied into the encoder's ring and the driver), and again after
    // every pipeline bind: Vulkan keeps dynamic vertex input across vkCmdBindPipeline, but drivers have lost it there before (hardening; the buffers stay filtered)
    if (V.vin_dyn) {
        int same = VB.valid && !VB.vin_stale && g_vb_filter && VB.vnb == VI.nb && VB.vna == VI.na &&
                   (VB.vi_ser == g_vi_ser || (!memcmp(VB.vb, VI.b, VI.nb * sizeof *VI.b) && !memcmp(VB.va, VI.a, VI.na * sizeof *VI.a)));
        if (!same) { vk.vkCmdSetVertexInputEXT(g_cb, VI.nb, VI.b, VI.na, VI.a); VB.vnb = VI.nb; VB.vna = VI.na; memcpy(VB.vb, VI.b, VI.nb * sizeof *VI.b); memcpy(VB.va, VI.a, VI.na * sizeof *VI.a); }
        VB.vi_ser = g_vi_ser;
        VB.vin_stale = 0;
    }
    uint64_t mg = vka_mem_gen();
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    extern uint64_t nvn_sparse_gen(void);
    uint64_t sg = nvn_sparse_gen();
    int force_all = g_de.late_write > 0 || VG.mask != 0 || g_fs_sub != NULL || g_pp_side != 0;
#else
    uint64_t sg = 0;
    int force_all = g_de.late_write > 0 || g_fs_sub != NULL || g_pp_side != 0;
#endif
    uint64_t vb_d_id = (g_fs_sub || g_pp_side) ? 0 : d->dstate_id;
    uint32_t need = vka_vb_slots_need(&VB_MEMO, VB.valid, g_vb_filter, force_all, d, vb_d_id, VI.used, d->vb_dirty, mg, sg);
    VkBuffer rb[33]; VkDeviceSize ro[33], rs[33]; uint32_t n0 = 0, nn = 0;
    for (uint32_t m = need; m; m &= m - 1) {   // only active streams whose guest binding or memory generation may have changed
        uint32_t st = (uint32_t)__builtin_ctz(m);
        VkBuffer b = g_zero.buf; VkDeviceSize o = g_zero.off, sz = 65536;
        uint64_t addr = d->vbuf[st].address, size = d->vbuf[st].size;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (VG.mask & (1u << st)) {
            vka_vb_slot_record(&VB_MEMO, st, 0, 0, 0, 0);
            vb_set(st, VG.span[st].buf, VG.span[st].off, size, &n0, &nn, rb, ro, rs);
            continue;
        }
#endif
        if (VB.valid && g_vb_filter && !force_all && vka_vb_slot_same(&VB_MEMO, st, addr, size, 0)) continue;
        int stable = 1;
        if (addr) { VkBuffer cb; VkDeviceSize co; uint64_t run = vka_addr_run(addr, size ? size : 1ull << 30, &cb, &co);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
                    // Unplacement waits for reserved fences only. Inline replay has
                    // no reservation until commit, so keep its existing fallback.
                    if (!run && size && addr <= UINT64_MAX - size && vka_rp_prep_fence()) {
                        uint64_t pages = nvn_sparse_gen(), segments = vka_mem_gen(), physical;
                        if (vka_buffer_run(addr, size, &cb, &co, &physical) == size &&
                            physical <= UINT64_MAX - size && physical != addr &&
                            !(UB.n && vka_ub_overlaps(physical, size)) &&
                            pages == nvn_sparse_gen() && segments == vka_mem_gen()) { run = size; stable = 0; }
                    }
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
                    // A transfer would end the current pass. A native alias
                    // can still represent the current pages at bind time.
                    if (!run && size && size <= (1ull << 30) && vka_rp_prep_fence()) {
                        extern int nvn_sparse_buffer_candidate(uint64_t);
                        if (nvn_sparse_buffer_candidate(addr)) {
                            VG.pending = 1; stable = 0;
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
                    if (size && run < size && size <= NVN_INDEX_GATHER_BYTES) { VG.pending = 1; stable = 0; }
#endif
                    if (run) { b = cb; o = co; sz = run; if (g_de.late_write > 0) late_note(0, 100, (int)st, addr, size); }   // (stage 100: a vertex stream)
                    else {
                        stable = 0;
                        geometry_miss(size ? GEO_VERTEX : GEO_VERTEX_UNKNOWN, addr, size, 1);
                        VRED_ONCE("vertex stream at %#llx is not in placed guest RAM: it reads zeros", (unsigned long long)addr);
                    }
        }
        vka_vb_slot_record(&VB_MEMO, st, addr, size, 0, stable);
        vb_set(st, b, o, sz, &n0, &nn, rb, ro, rs);
    }
    if (VI.zero) {
        if (VI.zb < 16) vka_vb_slot_record(&VB_MEMO, VI.zb, 0, 0, 0, 0);
        vb_set(VI.zb, g_vdef.buf, g_vdef.off, VKA_VDEF_SIZE, &n0, &nn, rb, ro, rs);
    }
    if (nn) vk.vkCmdBindVertexBuffers2(g_cb, n0, nn, rb, ro, rs, NULL);
    vka_vb_dirty_consume(&VB_MEMO, &d->vb_dirty, &d->dirty, d, vb_d_id, need);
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
    extern uint64_t nvn_sparse_gen(void);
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
                extern int nvn_sparse_buffer_candidate(uint64_t);
                extern uint64_t nvn_pool_fin(void);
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
        if (copied) vka_barrier(g_cb);
#else
        vka_barrier(g_cb);
#endif
        VBC.valid = 0;
        if (geometry_current(&batch)) { VG.epoch = batch; return; }
        VG.mask = 0;
    }
}
#endif
static void vin_bind_kept(vka_dstate *d) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // A remap can leave the same Vulkan segments and vertex records in place.
    extern uint64_t nvn_sparse_gen(void);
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
    extern int nvn_sparse_buffer_candidate(uint64_t);
    extern uint64_t nvn_sparse_index_remaining(uint64_t), nvn_sparse_gen(void), nvn_pool_fin(void);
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
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    DY.pipe = p;
    // Adreno 740 can lose a held wide width across a triangle pipeline. Restore it even on a late instancing fallback.
    // Changed widths and a fresh command buffer get their normal dynamic setter below.
    if (d->line_width != 1.0f && DY.valid && g_dyn_filter && DY.line_width == d->line_width)
        vk.vkCmdSetLineWidth(g_cb, d->line_width);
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
    int want = g_de.coarse_surfaces;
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
    vk.vkCmdSetFragmentShadingRateKHR(g_cb, &e, keep);
}
#define DY_SET(f, val, call) do { if (!DY.valid || !g_dyn_filter || memcmp(&DY.f, &(val), sizeof DY.f)) { memcpy(&DY.f, &(val), sizeof DY.f); call; } } while (0)
#define DY_SET1(f, val, call) do { uint32_t v_ = (val); if (!DY.valid || !g_dyn_filter || DY.f != v_) { DY.f = v_; call; } } while (0)
// The index buffer the command buffer holds: bound again only when it changes (DM_VK_VB_FILTER), forgotten with the dynamic state
static struct { int valid; VkBuffer b; VkDeviceSize o; VkIndexType t; } IB;
static vka_ib_memo IB_MEMO;
static vka_dyn_sync DY_SYNC;
static struct { vka_pso_fast_meta m; vka_gkey k; } PC_FAST;
static vka_bind_fast BS_FAST;
static uint32_t ib_cut;   // UINT32_MAX means the bound width's default marker
static void ib_bind(VkBuffer b, VkDeviceSize o, VkIndexType t) {
    if (IB.valid && g_vb_filter && IB.b == b && IB.o == o && IB.t == t) return;
    vk.vkCmdBindIndexBuffer(g_cb, b, o, t); ib_cut = UINT32_MAX; IB.valid = 1; IB.b = b; IB.o = o; IB.t = t; vka_ib_memo_reset(&IB_MEMO);
}
static void inst_reset(void);
void vka_dyn_invalidate(void) {
    DY.valid = 0; VB.valid = 0; VBC.valid = 0; IB.valid = 0; g_pd[0].n = g_pd[1].n = 0;
    vka_dyn_sync_invalidate(&DY_SYNC); vka_vb_memo_reset(&VB_MEMO); vka_ib_memo_reset(&IB_MEMO);
    vka_pso_fast_reset(&PC_FAST.m); vka_bind_fast_reset(&BS_FAST);
    inst_reset();
}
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
    restart_cmd cmd = {g_cb, cut};
    if (!vka_enc_call(restart_set, &cmd, sizeof cmd)) restart_set(&cmd);
    ib_cut = key;
}
#endif
#define PT(i) do { if (g_prof) { uint64_t t_ = cntvct(); if ((i) > 0 && g_pt_ph == (i) - 1) g_pt[(i) > 0 ? (i) - 1 : 0] += t_ - g_pt_last; g_pt_last = t_; g_pt_ph = (i); } } while (0)
// ---------- Instanced runs (DM_VK_INSTANCE) ----------
// Donkey Kong Bananza draws many objects as runs of draws that repeat one mesh (the same pipeline, index range, base vertex and vertex streams) and differ only in where one
// 256-byte uniform block sits: the object's constants, read by the vertex shader and by the pixel shader through one binding each, moved by the same amount (a third of the
// level's draws, in runs of 32 on average). On an Adreno 740 (AYN Odin 2 Portal) every draw costs the GPU about 1-1.5 us however small, so such a run
// is drawn as one instanced draw: from its second draw on, the shaders are instanced variants (vka_spv_instance: the block read at data[i + d], d per instance
// from a uint vertex input at location 30, passed to the pixel shader as a flat input), the block is bound as a window from the run's first offset, and each further draw
// only writes its d into the run's table (an instance-rate vertex buffer) and raises the instance count of the run's indirect draw, in host-visible memory before the
// submission. A draw joins only when nothing was recorded since the run's last one (the encoder's call count): anything else closes the run and the draw is drawn alone.
// Variants are rewritten from the library's SPIR-V when a run first asks for them; a pair without both is never instanced. DM_VK_INSTANCE=1 turns the runs on (live; off by default)
uint64_t vka_enc_total(void); int vka_enc_on(void);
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
static void inst_reset(void) { RUN.open = 0; g_ia.valid = 0; }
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
    dprof c; memcpy(c.pt, g_pt, sizeof c.pt); memcpy(c.ps, g_ps, sizeof c.ps); c.n = g_pt_n; c.tot = g_pt_tot;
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
static int vegetation_cut_p(const vka_dstate *d, vka_shader *const *sh);   // (below; the look-ahead of vka_memu_draw.inc asks it for the draws it prepares)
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
// A draw's Vulkan viewport (the draw site's, and the occlusion test's header in vka_memu_draw.inc); fw x fh: the implicit full-target viewport's size. The translator writes
// clip space for Metal (y up, origin upper left): Metal's viewport, flipped for a lower-left window origin as on Metal, then given a negative height, maps it as Metal does
// (android/SHADERS.md "Depth and Y")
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
static VkViewport draw_viewport(const vka_dstate *d, uint32_t fw, uint32_t fh) { return draw_viewport_i(d, fw, fh, 0); }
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
// DM_VK_MESH_SKIP=<mesh key>,...: the draws of those mesh shaders are skipped. The draw site and the look-ahead of vka_memu_draw.inc both ask, so through compute a
// skipped draw's task and mesh work is left out too (its writes as well: list a prepass that writes guest memory only together with the passes that read it)
typedef struct { uint32_t gen; const char *v; } live_str;   // a string switch, looked for again only when one changed (vka_env_gen): getenv walks some 200 variables, at every draw or dispatch
static inline const char *live_get(live_str *l, const char *name) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (l->gen != g) { l->gen = g; l->v = getenv(name); }
    return l->v;
}
static int mesh_skip(uint64_t key) {
    static live_str l; const char *sk = live_get(&l, "DM_VK_MESH_SKIP");
    if (!sk || !*sk) return 0;
    char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key);
    return strstr(sk, hex) != NULL;
}
// The look-ahead walks bindings from its own stamped copy of the queue state.
#define vka_walk(bindings, ...) draw_walk((const vka_dstate *)(bindings), __VA_ARGS__)
_Static_assert(offsetof(vka_dstate, b) == 0, "binding state starts the draw state");
#include "vka_memu_draw.inc"
#undef vka_walk
static void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di);
// DM_VK_SHADER_STATS=2 (live): also one "shader used:" line for each shader the first time a draw or dispatch uses it since the start, so a test run says which shaders it covered
static void shaders_used(vka_shader *const sh[8]) {
    static uint64_t seen[1 << 15]; static const char *const st[8] = {"vs", "fs", "gs", "tcs", "tes", "cs", "task", "mesh"};
    for (int i = 0; i < 8; i++) if (sh[i] && vka_first_use(seen, sizeof seen / sizeof *seen, sh[i]->key)) VLOG("shader used: %s %016llx", st[i], (unsigned long long)sh[i]->key);
}
// A draw, timed when it is DM_VK_PROF's (every draw) or the pace line's sample (one in DM_VK_PACE_PROF, default 16: ten counter reads in a timed draw, none in the others)
// DM_VK_SHADER_STATS=1 (live): draws and vertices per vertex / pixel / geometry shader triple, the top ones logged every 2 s as per-second rates ("shader stats"),
// to find which shaders a slow scene spends its GPU time on. Joined draws of an instanced run (the fast path) count under the run's shaders.
// DM_VK_SKIP_FS=<fragment key>[,...] (live, up to 8): drops all draws of those pixel shaders, to measure their GPU cost; the picture is wrong
typedef struct { uint64_t vs, fs, gs; double draws, verts, joined, ind, inst; } ss_ent;
static ss_ent g_ss[4096]; static int g_ss_n, g_ss_last = -1; static uint64_t g_ss_t0, g_ss_tick;
static uint64_t ss_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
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
    t->d->dirty |= VKA_DF_BLEND | VKA_DF_COLOR_MASK; t->d->pso_dirty |= VKA_PF_BLEND | VKA_PF_COLOR;
}
static void tint_apply(tint_save *t, vka_dstate *d) {
    t->d = d; t->color = d->color; memcpy(t->blend, d->blend, sizeof t->blend); memcpy(t->bc, d->blend_color, sizeof t->bc);
    d->color.blend_en = 0xff;
    for (unsigned i = 0; i < 8; i++)
        d->blend[i] = (blend_st){.target = i, .src_rgb = NVN_BLEND_FUNC_CONSTANT_COLOR, .dst_rgb = NVN_BLEND_FUNC_ZERO, .src_a = NVN_BLEND_FUNC_CONSTANT_ALPHA,
                                 .dst_a = NVN_BLEND_FUNC_ZERO, .eq_rgb = NVN_BLEND_EQUATION_ADD, .eq_a = NVN_BLEND_EQUATION_ADD};
    static const float magenta[4] = {1, 0, 1, 1}; memcpy(d->blend_color, magenta, sizeof magenta);
    d->dirty |= VKA_DF_BLEND | VKA_DF_COLOR_MASK; d->pso_dirty |= VKA_PF_BLEND | VKA_PF_COLOR;
}
// DM_VK_BIND_LOG=<hex key>[,…] (live): whether a or b (0: none) is one of its keys. The keys are parsed when a switch changes (vka_env_gen, as skip_fs), not read
// with getenv at every draw and dispatch: that walk of the environment was 5.6 % of the replay thread's CPU in a game of ~4,000 draws a frame with the switch unset
static int bind_log_hit(uint64_t a, uint64_t b) {
    static uint32_t gen = ~0u; static uint64_t keys[64]; static int nk;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; nk = 0; for (const char *q = getenv("DM_VK_BIND_LOG"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    for (int i = 0; i < nk; i++) if ((a && keys[i] == a) || (b && keys[i] == b)) return 1;
    return 0;
}

// DM_VK_BISECT=<stage>:<mask hex>:<value hex> (live): drops the draws (stages 0-4) or dispatches (stage 5) whose shader of that stage has
// key & mask == value; a draw without a shader in that stage is kept, and so is one with a geometry shader unless the stage is 2. To find a shader by halving: mask 0 drops every draw that has the stage at all
static int bisect_drop(vka_shader *const *sh) {
    static uint32_t gen = ~0u; static int stage = -1; static uint64_t mask, val; static _Atomic unsigned long long n;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; stage = -1; const char *e = getenv("DM_VK_BISECT"); unsigned long long m = 0, v = 0; int st = -1;
        if (e && sscanf(e, "%d:%llx:%llx", &st, &m, &v) == 3 && st >= 0 && st < VKA_NSTAGE) { stage = st; mask = m; val = v; VLOG("bisect: dropping stage %d shaders with key & %llx == %llx", st, m, v); } }
    if (stage < 0 || !sh[stage] || (sh[stage]->key & mask) != val) return 0;
    if (stage != 2 && stage < 5 && sh[2]) return 0;   // a draw with a geometry shader is dropped only by a geometry stage bisect
    if (atomic_fetch_add(&n, 1) % 100000 == 0) VLOG("bisect: dropped %llu so far (last %016llx)", (unsigned long long)n + 1, (unsigned long long)sh[stage]->key);
    return 1;
}

// DM_VK_IND_PEEK=1 (diagnostic, live): each indirect draw's arguments as guest memory holds them while the draw is recorded (what the GPU wrote last: the previous frame's
// values for arguments the game's compute writes every frame), with the draw's shaders. The first DM_VK_IND_PEEK_LINES (200) lines, and up to 200 more for arguments that
// would draw more than 50 M vertices or 1 M instances (a GPU timeout: Orbitals' first gameplay frames, "gpu timeout" in the kernel log, no shader of its own to blame)
// =2: such a draw is also skipped (returns 1), to tell whether those draws are what the GPU times out on
// =4: what the GPU reads instead of what the CPU sees while recording: each render pass begins a part of its own (vka_part_split), the indirect draws of a part are queued
// here, and before the part goes to the GPU the earlier parts are waited for and the arguments read (vka_ind_check, from vka_exec.c): those that would draw more than
// 50 M vertices or 1 M instances are logged and their instance count set to 0, to show which draws time the GPU out and what they read (slow: a wait for each such part)
// =5: ind_watch below
// The dispatches' writable storage buffers and buffer textures are kept in a ring (ind_note_dispatch), so a line can name the last ones whose bindings cover the arguments
enum { INDQ = 4096, INDW = 8192 };
static struct { uint64_t a, vs, ps; uint8_t indexed; } g_indq[INDQ]; static int g_nindq;   // (the replay thread)
// With each entry the dispatch's buffer textures (read or written: their IDs), so the line can show what the writer read (ind_inputs)
static struct { uint64_t key, lo, hi, frame; int tid[8]; } g_indw[INDW]; static unsigned g_nindw;
int vka_ind_split(void) { return VKA_ENV("DM_VK_IND_PEEK", 0) == 4; }
static void ind_note_dispatch(uint64_t key, const vka_res *r, int n) {
    if (VKA_ENV("DM_VK_IND_PEEK", 0) < 4) return;
    uint64_t vka_frame(void);
    int tids[8] = {0}, nt = 0;
    for (int i = 0; i < n && nt < 8; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid && vka_tex_id_is_buffer(r[i].tid)) tids[nt++] = r[i].tid;
    for (int i = 0; i < n; i++) {
        uint64_t lo = 0, hi = 0;
        if (!(r[i].flags & DMSH_VK_BF_RW)) continue;
        if (r[i].what == VKA_R_BUF) { lo = r[i].addr; hi = lo + (r[i].size ? r[i].size : 0x10000); }
        else if ((r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || r[i].what == VKA_R_IMG) && r[i].tid) { uint32_t el; int fm; if (!vka_tex_id_buffer(r[i].tid, &lo, &el, &fm)) continue; hi = lo + (uint64_t)el * 16; }
        else continue;
        unsigned k = g_nindw++ % INDW; g_indw[k].key = key; g_indw[k].lo = lo; g_indw[k].hi = hi; g_indw[k].frame = vka_frame(); memcpy(g_indw[k].tid, tids, sizeof tids);
    }
}
// The buffer textures of the last dispatch that may have written a: each one's address, its words when it has at most 40, else those over 1,000,000 (at most 8, with their
// index), as the memory holds them now (the GPU work before is done)
static void ind_inputs(uint64_t a) {
    unsigned have = g_nindw < INDW ? g_nindw : INDW;
    for (unsigned j = 1; j <= have; j++) {
        unsigned k = (g_nindw - j) % INDW;
        if (a < g_indw[k].lo || a >= g_indw[k].hi) continue;
        for (int t = 0; t < 8 && g_indw[k].tid[t]; t++) {
            uint64_t ba; uint32_t el; int fm; if (!vka_tex_id_buffer(g_indw[k].tid[t], &ba, &el, &fm)) continue;
            const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)ba; char o[700]; size_t u = 0; int m = 0;
            for (uint32_t e = 0; e < el && u < sizeof o - 40; e++) {
                uint32_t v = w[e];
                if (el <= 80) u += (size_t)snprintf(o + u, sizeof o - u, "%s%x", e ? " " : "", v);
                else if (v && m++ < 24) u += (size_t)snprintf(o + u, sizeof o - u, "%s[%u] %x", m > 1 ? ", " : "", e, v);
            }
            if (!u) snprintf(o, sizeof o, "all zero");
            VRED("ind check: its writer %016llx's buffer texture ID %d at %#llx, %u elements, format %#x: %s", (unsigned long long)g_indw[k].key, g_indw[k].tid[t], (unsigned long long)ba, el, fm, o);
        }
        return;
    }
}
static void ind_writers(uint64_t a, char *o, size_t n) {
    size_t u = 0; int m = 0; o[0] = 0;
    unsigned have = g_nindw < INDW ? g_nindw : INDW;
    for (unsigned j = 1; j <= have && m < 4; j++) {
        unsigned k = (g_nindw - j) % INDW;
        if (a < g_indw[k].lo || a >= g_indw[k].hi) continue;
        u += (size_t)snprintf(o + u, u < n ? n - u : 0, "%s%016llx (frame %llu, %#llx+%#llx)", m ? ", " : "", (unsigned long long)g_indw[k].key, (unsigned long long)g_indw[k].frame,
                              (unsigned long long)g_indw[k].lo, (unsigned long long)(g_indw[k].hi - g_indw[k].lo));
        if (u >= n) break;
        m++;
    }
    if (!m) snprintf(o, n, "none of the last %u writable bindings of dispatches covers it", have);
}
void vka_ind_check(void) {
    if (!g_nindq) return;
    vka_enc_sync(); vka_queue_idle();   // the parts before this one, done: compute does not run inside a pass, so the arguments are what the GPU will read
    static _Atomic int lines; uint64_t vka_frame(void);
    for (int i = 0; i < g_nindq; i++) {
        if (g_indq[i].a < 20 || !vka_addr(g_indq[i].a - 20, 36, NULL, NULL, NULL)) continue;
        volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)g_indq[i].a; uint32_t cnt = w[0], inst = w[1];
        if (!((uint64_t)cnt * inst > 50000000ull || inst > 1000000u)) continue;
        if (atomic_fetch_add(&lines, 1) < 200) {
            char wr[400]; ind_writers(g_indq[i].a, wr, sizeof wr);
            VRED("ind check: frame %llu %s indirect at %#llx: count %u instances %u first %u %u, as the GPU will read it; vs %016llx ps %016llx: instance count set to 0; "
                 "words before it %08x %08x %08x %08x %08x; dispatches that may have written it, last first: %s",
                 (unsigned long long)vka_frame(), g_indq[i].indexed ? "indexed" : "plain", (unsigned long long)g_indq[i].a, cnt, inst, w[2], w[3],
                 (unsigned long long)g_indq[i].vs, (unsigned long long)g_indq[i].ps, w[-5], w[-4], w[-3], w[-2], w[-1], wr);
            if (atomic_load(&lines) <= 6) ind_inputs(g_indq[i].a);
        }
        w[1] = 0;
    }
    g_nindq = 0;
}
// =5: names a draw that lost records for one frame (a body part gone in a single frame). After each pass, behind its barrier, the GPU copies the counts and records its indirect
// draws read (at most IW_RECS a draw); once the submission is done, a draw that drew less than in the frame before and the frame after is logged with its last writers.
// The game's MapVirtual calls are logged too (hle_nvn.c), to see whether its buffers' pages were mapped again just then. No wait; about 0.5 MiB of copies a frame
#include "vka_indwatch.h"
int vka_ind_watch(void) { return VKA_ENV("DM_VK_IND_PEEK", 0) == 5; }
enum { IW_BATCH = 512, IW_RING = 32 << 20, IW_LINES_EACH = 8 };
typedef struct { uint64_t vs, ps, ind, cnt, ib, vb; uint32_t pos, n, step, at; } iw_draw;   // at: its count, then its records, in the batch's copy
struct iw_batch { uint64_t frame; const uint8_t *ptr; int n; struct { VkBuffer args, count; VkDeviceSize off, co; } src[IW_BATCH]; iw_draw d[IW_BATCH]; };
static void ind_watch(vka_shader *const *sh, const mdi_source *src, uint64_t ind, uint64_t cnt, uint32_t n, uint32_t step, int indexed, uint64_t ib, uint64_t vb) {
    static uint64_t frame; static uint32_t pos;
    if (!vka_ind_watch() || !src->args) return;
    if (frame != vka_frame()) { frame = vka_frame(); pos = 0; }
    uint32_t p = pos++;
    if (!g_iw && !(g_iw = calloc(1, sizeof *g_iw))) return;
    if (g_iw->n == IW_BATCH) return;
    int i = g_iw->n++; g_iw->frame = frame;
    g_iw->src[i].args = src->args; g_iw->src[i].off = src->off; g_iw->src[i].count = n ? src->count : VK_NULL_HANDLE; g_iw->src[i].co = n ? src->co : 0;
    g_iw->d[i] = (iw_draw){sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, ind, n ? cnt : 0, ib, vb, p, !n ? 1 : n < IW_RECS ? n : IW_RECS, n ? step : indexed ? 20 : 16, 0};
}
static void ind_watch_done(void *arg) {   // the submission is done (any thread)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static iw_val t[IW_FRAMES][IW_DRAWS]; static uint8_t said[IW_DRAWS]; static uint64_t seen, dips, told;
    struct iw_batch *b = arg;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < b->n; i++) {
        const iw_draw *d = &b->d[i]; const uint32_t *w = (const uint32_t *)(const void *)(b->ptr + d->at); iw_val was, low;
        iw_val v = iw_sum(d->vs * 31 ^ d->ps, b->frame, w + 1, d->step / 4, d->cnt ? w[0] : 1, d->n);
        seen++;
        if (!iw_put(t, d->pos, v, &was, &low)) continue;
        dips++;
        if (said[d->pos] >= IW_LINES_EACH) continue;   // (a draw that comes and goes all the time)
        said[d->pos]++;
        char wr[400], wc[400]; ind_writers(d->ind, wr, sizeof wr); if (d->cnt) ind_writers(d->cnt, wc, sizeof wc); else strcpy(wc, "-");   // ponytail: the replay thread's ring read without a lock, a line may be torn
        VLOG("ind watch: frame %llu draw %u lost records for one frame: %u, %u, %u records, %llu, %llu, %llu indices; vs %016llx ps %016llx, arguments %#llx count %#llx index buffer %#llx vertex buffer %#llx; "
             "writers of the arguments: %s; of the count: %s", (unsigned long long)low.frame, d->pos, was.count, low.count, v.count, (unsigned long long)was.sum, (unsigned long long)low.sum, (unsigned long long)v.sum,
             (unsigned long long)d->vs, (unsigned long long)d->ps, (unsigned long long)d->ind, (unsigned long long)d->cnt, (unsigned long long)d->ib, (unsigned long long)d->vb, wr, wc);
    }
    if (b->frame >= told + 300 || b->frame < told) { told = b->frame; VLOG("ind watch: up to frame %llu %llu indirect draws read back, %llu lost records for one frame", (unsigned long long)b->frame, (unsigned long long)seen, (unsigned long long)dips); }
    pthread_mutex_unlock(&mu);
    free(b);
}
static void ind_watch_copy(void) {
    static vka_span ring; static VkDeviceSize at; static int failed;
    struct iw_batch *b = g_iw; g_iw = NULL;
    VkDeviceSize n = 0;
    for (int i = 0; i < b->n; i++) { b->d[i].at = (uint32_t)n; n += 4 + (VkDeviceSize)b->d[i].n * b->d[i].step; }
    if (failed || n > IW_RING || (!ring.ptr && !vka_static(IW_RING, 16, &ring))) { failed |= !ring.ptr; free(b); return; }
    if (at + n > IW_RING) at = 0;   // ponytail: no check that the GPU is done with the ring's start; tens of frames fit
    for (int i = 0; i < b->n; i++) {
        const iw_draw *d = &b->d[i]; VkDeviceSize to = ring.off + at + d->at;
        VkBufferCopy c = {b->src[i].co, to, 4}, a = {b->src[i].off, to + 4, (VkDeviceSize)(d->n - 1) * d->step + 16};
        if (b->src[i].count) vk.vkCmdCopyBuffer(g_cb, b->src[i].count, ring.buf, 1, &c);
        vk.vkCmdCopyBuffer(g_cb, b->src[i].args, ring.buf, 1, &a);
    }
    vka_barrier(g_cb);
    b->ptr = ring.ptr + at; at += (n + 15) & ~(VkDeviceSize)15;
    vka_after(vka_rp_fence(), ind_watch_done, b);
}
static int ind_peek(vka_shader *const *sh, uint64_t ind, uint64_t mdi, uint32_t mdi_n, uint32_t mdi_st, int indexed) {
    int mode = (int)VKA_ENV("DM_VK_IND_PEEK", 0);
    if (!mode || mode == 5 || !ind || !vka_addr(ind, 16, NULL, NULL, NULL) ||
        (mdi_n && mdi && !vka_addr(mdi, 4, NULL, NULL, NULL))) return 0;
    if (mode == 4) { if (g_nindq < INDQ) g_indq[g_nindq++] = (typeof(g_indq[0])){ind, sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, (uint8_t)indexed}; return 0; }
    static _Atomic int lines, big_lines;
    const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)ind;
    uint32_t cnt = w[0], inst = w[1], n = mdi_n && mdi ? *(const volatile uint32_t *)(uintptr_t)mdi : 1;
    int big = (uint64_t)cnt * inst > 50000000ull || inst > 1000000u || (mdi_n && n > mdi_n);
    if (big && mode == 3) { void vka_capture_trigger(void); vka_capture_trigger(); }   // =3: an @seconds DM_NVN_CAPTURE takes the next frame (vka_capture.c)
    if (big ? atomic_fetch_add(&big_lines, 1) < 200 : atomic_fetch_add(&lines, 1) < VKA_ENV("DM_VK_IND_PEEK_LINES", 200)) {
        uint64_t vka_frame(void);
        VLOG("%sind peek: frame %llu %s indirect at %#llx: count %u instances %u first %u %u (records %u of at most %u, stride %u); vs %016llx ps %016llx%s", big ? "[RED] " : "",
             (unsigned long long)vka_frame(), indexed ? "indexed" : "plain", (unsigned long long)ind, cnt, inst, w[2], w[3], n, mdi_n, mdi_st,
             (unsigned long long)(sh[0] ? sh[0]->key : 0), (unsigned long long)(sh[1] ? sh[1]->key : 0), big && mode == 2 ? " (skipped: DM_VK_IND_PEEK=2)" : "");
    }
    return big && mode == 2;
}
void vka_draw(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    if (d->tf_on && !d->rast_discard && !(dw && dw->prim == NVN_PRIM_MESH) && vka_tf_enabled()) {   // captured without rasterizing (vka_tf.c), then drawn
        // ponytail: a vertex shader that writes memory runs twice; its atomics count twice
        d->rast_discard = 1; d->bind_gen++; d->dirty |= VKA_DF_RAST | VKA_DF_SC; d->pso_dirty |= VKA_PF_RAST; vka_draw(d, rt, has_rt, sc, has_sc, dw, di);
        d->rast_discard = d->tf_on = 0; d->bind_gen++; d->dirty |= VKA_DF_RAST | VKA_DF_SC; d->pso_dirty |= VKA_PF_RAST; vka_draw(d, rt, has_rt, sc, has_sc, dw, di);
        d->tf_on = 1; d->bind_gen++; d->pso_dirty |= VKA_PF_RAST;
        return;
    }
    static int tick;
    if (!g_prof_all && (g_prof_every <= 0 || ++tick < g_prof_every)) { draw_body(d, rt, has_rt, sc, has_sc, dw, di); return; }
    tick = 0; g_prof = 1; g_pt_ph = -1;
    uint64_t t0 = cntvct();
    draw_body(d, rt, has_rt, sc, has_sc, dw, di);
    g_pt_tot += cntvct() - t0; g_pt_n++; g_prof = g_prof_all;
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
    return !vkdd_writes_targets(&s) && !may_write_memory(sh) && g_de.dead_draws;
}
// Lower vegetation detail removes only the profile's reviewed mesh draws. vegetation_cut_p says whether a draw is one of them and changes nothing (the look-ahead of
// vka_memu_draw.inc asks it with the same shaders, so a draw the cut omits gets no mesh work); vegetation_cut is the draw site's and counts
static int vegetation_cut_p(const vka_dstate *d, vka_shader *const *sh) {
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
// was seen (its colour draw then keeps EQUAL). The rows come from dm/gfx/tools/mesh_prepass_pairs.py; a depth-only mesh draw followed by an EQUAL colour draw from the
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
static prepass_snap g_pps[32]; static uint64_t g_pps_seq;   // the prepass draws last seen, by pair and indirect record
static vka_shader *g_fs_sub;   // set while prepass_draw draws: the pixel shader in place of the bound one, and no mesh_cut
static int g_sub_drawn;        // prepass_draw's draw got as far as its draw command
static int g_pp_side;          // set while prepass_side draws: no mesh_cut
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
static struct { uint64_t key, ind, dep, frame, fs; } g_dom[16]; static int g_dom_next;
static uint64_t g_unlisted[64][2]; static int g_unlisted_n;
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
             "and depth image, and no profile row lists the pair: its prepass is drawn as the game asks (dm/gfx/tools/mesh_prepass_pairs.py; rendering.md \"Depth-only mesh "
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
// Indirect-count multi-draws (nvnCommandBufferMultiDraw*IndirectCount, hle_nvn.c: one record per draw, each naming the whole multi-draw). NVN's GPU reads the count when
// it runs the draws, so it sees what the work before them wrote. The replay used to read the count on the CPU while recording, which is only right when the count's
// producer finished before the replay reached the draws. With GPU waits honoured (vka_qsched.h) it does not: a queue parked at its wait goes on as soon as the producer on
// the other queue is replayed, before the GPU has run it, so the CPU read last time's count while the GPU drew this time's records. Records past this time's count hold
// whatever the memory held (Mario Kart World 1.8.0 on Turnip: the device was lost in its first race 15-22 s in, with waits on only). Now the multi-draw is made at its
// first record with vkCmdDraw*IndirectCount (drawIndirectCount, Vulkan 1.2) and the later records are passed over (vka_exec.c). Sparse records use a physical stride or a GPU copy. The CPU still reads the count
// if the device lacks the feature, the count is inaccessible, scratch is unavailable or DM_VK_MDI_GPU=0 (live).
int vka_mdi_gpu(int indexed, uint32_t n, uint32_t stride) {
    if (!V.draw_count || !VKA_ENV("DM_VK_MDI_GPU", 1)) return 0;
    if (!n || stride < (indexed ? 20u : 16u) || (stride & 3) || n > V.props.limits.maxDrawIndirectCount) return 0;
    return indexed ? vk.vkCmdDrawIndexedIndirectCount != NULL : vk.vkCmdDrawIndirectCount != NULL;
}
static int indirect_count(uint64_t addr, uint32_t *count) {
    VkBuffer b; VkDeviceSize o; uint64_t p;
    if (vka_buffer_run(addr, 4, &b, &o, &p) == 4) addr = p;
    late_host(LH_COUNT, addr, addr, 4);
    return cpu_read(addr, count, 4);
}
// A single draw or dispatch can straddle two sparse pages. Resolve both before
// recording transfers. Copy at this command, after prior writes, never at list creation.
static int single_indirect(uint64_t a, uint32_t bytes, VkBuffer *buf, VkDeviceSize *off) {
    if (!a || (a & 3) || a > UINT64_MAX - bytes) return 0;
    uint64_t physical;
    uint64_t n = vka_buffer_run(a, bytes, buf, off, &physical);
    if (!n || ((*off | n) & 3)) return 0;
    if (n == bytes) {
        // ub_hazard already checks the virtual address. Include physical aliases.
        if (R.on && UB.n && physical != a && vka_ub_overlaps(physical, bytes)) vka_rp_end();
        return 1;
    }
    VkBuffer tail;
    VkDeviceSize to;
    if (!vka_indirect_range(a + n, bytes - n, &tail, &to) || (to & 3)) return 0;
    vka_span s;
    if (!vka_scratch_indirect(bytes, &s)) return 0;
    if (R.on) vka_rp_end();
    vka_barrier(g_cb);
    VkBufferCopy first = {*off, s.off, n}, second = {to, s.off + n, bytes - n};
    vk.vkCmdCopyBuffer(g_cb, *buf, s.buf, 1, &first);
    vk.vkCmdCopyBuffer(g_cb, tail, s.buf, 1, &second);
    vka_barrier(g_cb);
    *buf = s.buf;
    *off = s.off;
    return 2;   // gathered record, no single source buffer
}

// The multi-draw's records and its count, each in one buffer range: the GPU reads the count and at most n records from them
static int mdi_ranges(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, VkBuffer *b, VkDeviceSize *o, VkBuffer *cb, VkDeviceSize *co) {
    return vka_indirect_range(ind, (uint64_t)(n - 1) * st + rec, b, o) && !(*o & 3) && vka_indirect_range(cnt, 4, cb, co) && !(*co & 3);
}
// Virtual pages with different backing can still form one regularly spaced array in one VkBuffer.
static uint32_t mdi_stride(uint64_t ind, uint32_t n, uint32_t st, uint32_t rec, mdi_source *out) {
    if (n < 2 || !vka_indirect_range(ind, rec, &out->args, &out->off) || (out->off & 3)) return 0;
    uint32_t step = 0;
    for (uint32_t i = 1; i < n; i++) {
        VkBuffer b; VkDeviceSize off;
        if (!vka_indirect_range(ind + (uint64_t)i * st, rec, &b, &off) || b != out->args || off < out->off) return 0;
        uint64_t delta = off - out->off;
        if (i == 1) {
            if (delta < rec || (delta & 3) || delta > UINT32_MAX) return 0;
            step = (uint32_t)delta;
        } else if (delta != (uint64_t)i * step) return 0;
    }
    return step;
}
// A sparse record can straddle mappings. Keep draw indices and the GPU count intact by
// gathering just the argument words before the render pass. Missing records draw nothing.
static uint32_t mdi_gather(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, mdi_source *out) {
    vka_span s;
    if ((ind & 3) || !vka_indirect_range(cnt, 4, &out->count, &out->co) || (out->co & 3)) return 0;
    uint32_t step = mdi_stride(ind, n, st, rec, out);
    if (step) return step;
    if (!vka_scratch_indirect((VkDeviceSize)n * rec, &s)) return 0;
    if (R.on) vka_rp_end();
    vka_barrier(g_cb);
    for (uint32_t i = 0; i < n;) {
        uint64_t a = ind + (uint64_t)i * st;
        VkDeviceSize dst = s.off + (VkDeviceSize)i * rec, off;
        VkBuffer b;
        uint64_t len = st == rec ? (uint64_t)(n - i) * rec : rec;
        uint64_t run = vka_buffer_run(a, len, &b, &off, NULL);
        if (run >= rec && !(off & 3)) {
            uint32_t whole = run / rec;
            VkBufferCopy copy = {off, dst, (VkDeviceSize)whole * rec};
            vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &copy);
            i += whole;
            continue;
        }
        // At most 20 bytes across two pages. Resolve both pieces before copying either.
        VkBuffer b2;
        VkDeviceSize off2;
        if (run && run < rec && !((off | run) & 3) && vka_indirect_range(a + run, rec - run, &b2, &off2) && !(off2 & 3)) {
            VkBufferCopy head = {off, dst, run}, tail = {off2, dst + run, rec - run};
            vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &head);
            vk.vkCmdCopyBuffer(g_cb, b2, s.buf, 1, &tail);
        } else {
            memset((uint8_t *)s.ptr + (VkDeviceSize)i * rec, 0, rec);
            VRED_ONCE("indirect multi-draw: incomplete argument record skipped");
        }
        i++;
    }
    vka_barrier(g_cb);
    out->args = s.buf; out->off = s.off;
    return rec;
}

uint64_t nvn_sparse_gen(void);
// A deferred uniform update can supply the count or any argument, including through a physical alias.
// Check a run of records at a time. A split record needs a copy outside the pass anyway.
static int mdi_pending(uint64_t a, uint32_t n, uint32_t st, uint32_t rec) {
    while (n) {
        VkBuffer b; VkDeviceSize o; uint64_t p;
        uint64_t run = vka_buffer_run(a, (uint64_t)(n - 1) * st + rec, &b, &o, &p);
        if (run < rec) return 1;
        uint32_t whole = 1 + (run - rec) / st;
        if (vka_ub_overlaps(p, (uint64_t)(whole - 1) * st + rec)) return 1;
        n -= whole;
        a += (uint64_t)whole * st;
    }
    return 0;
}
static uint32_t mdi_prepare(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, mdi_source *out) {
    if (!n || ind > UINT64_MAX - ((uint64_t)(n - 1) * st + rec)) return 0;
    if (R.on && UB.n && (mdi_pending(cnt, 1, 4, 4) || mdi_pending(ind, n, st, rec))) vka_rp_end();
    // Reuse a sparse array only within the same read-only pass. The GPU still reads the count on every draw.
    const mdi_source *last = &R.mdi;
    if (R.on && last->ind == ind && last->cnt == cnt && last->n == n && last->st == st && last->rec == rec &&
        !R.swrite && !R.block_mask && !R.block_new && last->mappings == nvn_sparse_gen() && last->segments == vka_mem_gen()) {
        *out = *last;
        return out->step;
    }
    out->ind = 0;
    if (mdi_ranges(ind, cnt, n, st, rec, &out->args, &out->off, &out->count, &out->co)) return st;
    out->mappings = nvn_sparse_gen(); out->segments = vka_mem_gen();
    out->ind = ind; out->cnt = cnt; out->n = n; out->st = st; out->rec = rec;
    out->step = mdi_gather(ind, cnt, n, st, rec, out);
    return out->step;
}

// If the GPU cannot read the count or scratch is unavailable, use the prior CPU fallback.
static uint32_t mdi_cpu(int indexed, uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st) {
    uint32_t emitted = 0, c = 0; if (!indirect_count(cnt, &c)) return 0;
    VRED_ONCE("indirect-count multi-draw whose records or count are not one buffer range each: its count read on the CPU at replay");
    for (uint32_t i = 0; i < c && i < n; i++) {
        VkBuffer b; VkDeviceSize o; if (!vka_indirect_range(ind + (uint64_t)i * st, indexed ? 20 : 16, &b, &o) || (o & 3)) continue;
        if (indexed) vk.vkCmdDrawIndexedIndirect(g_cb, b, o, 1, 20); else vk.vkCmdDrawIndirect(g_cb, b, o, 1, 16);
        emitted++;
    }
    return emitted;
}
// Runs of rasterizer-discard draws (vertex shaders that write memory later draws read) in render passes of their own, and a transfer read of what a run wrote where it ends,
// after nx2android's Vulkan backend (Xenoblade Chronicles 3's slivers and grass there). NVN's GPU runs a pass's draws in order; Adreno runs the vertex shaders of a pass's draws
// in its binning pass, so a draw can read vertices an earlier rasterizer-discard draw of the same pass has not written yet; with barriers alone later passes still met
// unwritten data there, and a 4-byte copy of each written buffer at the run's end settled it. Experimental, default off until a game here is shown to need it:
// DM_VK_RD_SPLIT=1 (live) gives runs a pass of their own; DM_VK_RD_TOUCH=1 (live) adds the read
static int g_rd_prev; static uint64_t g_rd_wa[16]; static int g_rd_nwa; static uint64_t g_rd_runs, g_rd_reads;
static void rd_touch(void) {
    VkBuffer seen[16]; int ns = 0;
    for (int i = 0; i < g_rd_nwa; i++) {
        VkBuffer b; VkDeviceSize o; if (!vka_addr(g_rd_wa[i], 4, &b, &o, NULL)) continue;
        int dup = 0; for (int j = 0; j < ns; j++) dup |= seen[j] == b;
        if (dup) continue;
        seen[ns++] = b;
        vka_span s; if (!vka_scratch(4, 4, &s)) return;
        VkBufferCopy r = {o, s.off, 4}; vka_barrier(g_cb); vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &r); vka_barrier(g_cb); g_rd_reads++;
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
        vka_barrier(g_cb);
        VkBufferCopy region = {source.offset, copy.off, source.range};
        vk.vkCmdCopyBuffer(g_cb, source.buffer, copy.buf, 1, &region);
        // Make the copy visible to the shader and finish reading the source before later writes to it.
        vka_barrier(g_cb);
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
        vk.vkCmdPushConstants(g_cb, layout, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, sizeof d->patch_levels, d->patch_levels);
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
#include "vka_later.inc"
// Consecutive-draw bind elision eligibility: shaders must use only direct/constant bindings
// with no indirect-UBO handle reads, writable images/SSBOs, raw global memory, or pool sets.
static int bind_elision_ok(vka_shader *const sh[VKA_NSTAGE], uint32_t stage_mask) {
    for (uint32_t m = stage_mask; m; m &= m - 1) {
        uint32_t st = (uint32_t)__builtin_ctz(m);
        const vka_shader *s = sh[st];
        if (!s || !s->e || g_wk.pool[st] || g_wk.n[st] < 0) return 0;
        for (unsigned i = 0; i < s->e->bind_count; i++) {
            const dmsh_vk_bind *b = &s->b[i];
            if (b->flags & DMSH_VK_BF_RW) return 0;
            switch (b->kind) {
            case DMSH_VK_KIND_CBUF: case DMSH_VK_KIND_C1: case DMSH_VK_KIND_SUPPORT:
            case DMSH_VK_KIND_DRVCB: case DMSH_VK_KIND_SBUF: case DMSH_VK_KIND_UBO_PTR:
            case DMSH_VK_KIND_TEX: case DMSH_VK_KIND_TBUF: case DMSH_VK_KIND_TEX_C2A:
            case DMSH_VK_KIND_SAMP: case DMSH_VK_KIND_SAMP_TEX: case DMSH_VK_KIND_SAMP_ID: case DMSH_VK_KIND_SAMP_C2A:
                break;
            default: return 0;
            }
            if (b->skind == DMSH_VK_KIND_SAMP_UBO) return 0;
        }
    }
    return 1;
}
static void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    enum { skip_dispatch = 0 };
    const p_draw *dw0 = dw; const p_draw_idx *di0 = di;   // the game's own, for vka_later.inc
    if (!g_cb || vka_hung() || !draws_on() || !statics()) { COUNT_SKIP_DRAW(VKS_STATE, VKS_N, NULL); return; }
    if (RUN.open && RUN.fast && di && !dw && g_inst_on && inst_fast(d, rt, has_rt, sc, has_sc, di)) {   // DM_VK_INSTANCE: the run's next object, no walk
        if (g_de.shader_stats && g_ss_last >= 0) { ss_ent *e = &g_ss[g_ss_last]; e->draws++; e->joined++; e->inst++; e->verts += di->count > 0 ? di->count : 0; ss_tick(); }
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
    memu_ent *memu_e = NULL;   // a mesh draw through compute (vka_memu_draw.inc): drawn as a vertex draw of the arena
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
            if (MB.hollow) { COUNT_SKIP(VKS_OTHER); return; }   // (diagnostic: no mesh dispatch wrote its geometry, vka_memu_draw.inc)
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
        vka_shader *g = g_de.corners ? vka_shader_corner_gs(sh[1]) : NULL;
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
    if (!mesh && g_de.shader_stats) {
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
        int dk_ = g_de.dread_keep, keep_ = dk_ && !R.bar_pending && (!R.rt_cont || dk_ > 1);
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
            ims[m] = vka_tex_id_img(g_res[i].tid, g_cb); bs[m] = g_res[i].binding; ts[m++] = g_res[i].tid;
            static _Atomic int nd; if (tstats ? vka_texstats_desc_new(tstats, (int)g_res[i].binding, g_res[i].tid) : atomic_fetch_add(&nd, 1) < 32) { char why[320]; vka_tex_id_desc(g_res[i].tid, why, sizeof why); vka_img *im = ims[m - 1];
                if (getenv("DM_VK_NANSCAN_DUMP") && im && im->d.format >= 0x79 && im->d.format <= 0x94) vka_tex_id_dump(g_res[i].tid);
                vka_tex_id_check(g_res[i].tid);
                VLOG("%s: fragment %016llx input binding %u dim %#x texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", tstats ? "tex stats" : "NaN scan", (unsigned long long)sh[1]->key, g_res[i].binding, g_res[i].dim, g_res[i].tid, g_res[i].sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); } }
        if (tstats) m = texstats_table(&d->b, sh[1]->key, g_res, n, ims, bs, ts, m, 64);   // DM_VK_TEX_STATS_TABLE: the record table's bindless textures too
        if (tstats) m = texstats_handles(sh[1]->key, g_res, n, ims, bs, ts, m, 64);   // DM_VK_TEX_STATS_HANDLES: a plain handle array's textures too
        vka_nan_inputs(g_cb, ims, bs, ts, m, tstats);
    }
    lighting_snapshot lighting = {0};
    if (sh[1] && !d->rast_discard && !facility_lighting_snapshot(sh[1], &lighting)) { COUNT_SKIP(VKS_OTHER); return; }
    vka_gkey k;
    if (V.vin_dyn) { k.vin_u = 0; k.vin_s = 0; }
    else memset(&k, 0, sizeof k);   // (va, vb: only without vertex input dynamic state, vin_build; the pipeline lookup reads no further then)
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
    uint64_t tu[5] = {0}, ts[5] = {0};
    tex_masks(sh, tu, ts);
    if (g_fs_sub) { int rg = vka_shader_tex_range(g_fs_sub);   // a texture retype starts from the library's module, not the moved inputs: not drawn (the colour draw then tests LEQUAL)
                    if (rg >= 0 && rg < 5 && (tu[rg] | ts[rg])) { VRED_ONCE("mesh_prepass_cut: the prepass's pixel shader %016llx reads integer textures: its depth not drawn", (unsigned long long)g_fs_sub->key); return; } }
#if !defined(DM_VK_GEOM_TRIAL) || !DM_VK_GEOM_TRIAL
    if (!mesh) vin_build_kept(d, sh[0], &k);
#endif
    const vka_shader *fs = d->rast_discard ? NULL : sh[1];
    const vka_gkey *kp = &k;
    uint32_t draw_mask_state = 0;
    VkPipeline p = VK_NULL_HANDLE;
    uint8_t draw_tc = (uint8_t)(mesh ? 0 : topo_class(topo));
    uint8_t draw_dz = (uint8_t)vka_depth_zero();
    uint8_t draw_gs_fx = (uint8_t)(g_claim_words != 0);
    if (V.vin_dyn && !g_fs_sub && !g_pp_side && !R.grid_slots &&
        vka_pso_fast_hit(&PC_FAST.m, d, d->dstate_id, d->pso_dirty, vka_n_rp, (uint64_t)lay.layout,
                         (const void *const *)sh, g_de.gen, k.vin_u, k.vin_s,
                         (uint8_t)(mesh != 0), draw_tc, draw_dz, draw_gs_fx,
                         tu, ts, PC_FAST.k.tex_u, PC_FAST.k.tex_s)) {
        p = vka_gfx_pipeline_last();
        if (p) { kp = &PC_FAST.k; draw_mask_state = PC_FAST.m.mask_state; }
    }
    if (!p) {
    vka_pso_fast_reset(&PC_FAST.m);
    if (V.vin_dyn) { uint32_t vu_ = k.vin_u, vs_ = k.vin_s; memset(&k, 0, offsetof(vka_gkey, va)); k.vin_u = vu_; k.vin_s = vs_; }
    k.ncolor = (uint8_t)R.ncolor; k.samples = (uint8_t)R.samples; k.dfmt = R.df; k.sfmt = R.sf;
    memcpy(k.tex_u, tu, sizeof tu); memcpy(k.tex_s, ts, sizeof ts);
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
    draw_mask_state = mask_state;
    k.gl_depth = !draw_dz; k.vp_swz = vp_swizzle(d);
    // The pixel shader's module (android/SHADERS.md "Variants"): MOD_UINT when every target it writes is a UINT attachment, MOD_UINT_MIXED when the UINT ones are exactly its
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
    if (fs && !g_fs_sub && variant == DMSH_VK_MOD_BASE && g_de.fout_retype) {
        uint32_t fu = 0, fsm = 0;
        for (uint32_t i = 0; i < R.ncolor; i++) if (R.cf[i] && (R.ckind[i] == 1 || R.ckind[i] == 2) && (fs->e->fout_mask >> i & 1) && (fs->e->fout_types >> (2 * i) & 3) == DMSH_VK_TYPE_FLOAT) { if (R.ckind[i] == 1) fu |= 1u << i; else fsm |= 1u << i; }
        if ((fu | fsm) && vka_shader_fout_retyped((vka_shader *)fs, fu, fsm)) variant = VKA_FS_RETYPE;
    }
    k.fs_variant = (uint8_t)variant; k.gs_fx = draw_gs_fx;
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
    int later = g_de.draw_later >= 2 && !vka_pso_redrawn && !mesh && !g_lt_run && later_can(d, has_rt, dw0, di0) && later_kept_pass(rt) && later_depth_ok(d, rt) && !later_writes(sh) && !vka_oq_counting();   // a new pipeline for a picture the game keeps: the draw comes later, the game goes on (not where its samples are counted: the count is read once)
    if (later) vka_pso_defer = 1;
    p = vka_gfx_pipeline(sh, &lay, &k);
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
    if (V.vin_dyn && !g_fs_sub && !g_pp_side && !R.grid_slots) {
        PC_FAST.k = k;
        PC_FAST.m.valid = 1;
        PC_FAST.m.last_d = d; PC_FAST.m.last_d_id = d->dstate_id;
        PC_FAST.m.rp = vka_n_rp; PC_FAST.m.layout_handle = (uint64_t)lay.layout;
        memcpy(PC_FAST.m.sh, sh, sizeof PC_FAST.m.sh);
        PC_FAST.m.env_gen = g_de.gen; PC_FAST.m.mask_state = draw_mask_state;
        PC_FAST.m.vin_u = k.vin_u; PC_FAST.m.vin_s = k.vin_s;
        PC_FAST.m.mesh = (uint8_t)(mesh != 0); PC_FAST.m.topo_class = draw_tc;
        PC_FAST.m.depth_zero = draw_dz; PC_FAST.m.gs_fx = draw_gs_fx;
        PC_FAST.m.has_tex_retype = (tu[0]|tu[1]|tu[2]|tu[3]|tu[4]|ts[0]|ts[1]|ts[2]|ts[3]|ts[4]) != 0;
        d->pso_dirty = 0;
    }
    } else { PT(3); PT(4); }
    // DM_VK_INSTANCE: a direct indexed draw of one instance with only vertex and pixel shaders, their base modules and no retyped inputs may join the open run (its
    // instanced pipeline stays bound) or start one (decided at the sets, below)
    VkBuffer i_ib = VK_NULL_HANDLE; VkDeviceSize i_io = 0; VkIndexType i_it = VK_INDEX_TYPE_UINT16;
    int icand = g_inst_on && last_vp->multi_vp != 1 && !compact_list && !recut && !d->exclusive_on && !lighting.info.buffer && !mesh && di && !di->ind && !expand && di->instances <= 1 && d->b.base_instance == 0 && sh[1] && !sh[2] && !sh[3] && !sh[4] && !d->rast_discard
                && !(kp->vin_u | kp->vin_s) && kp->fs_variant == DMSH_VK_MOD_BASE && lay.push && vka_enc_on() && inst_ib(di, &i_ib, &i_io, &i_it);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (VG.mask) icand = 0;
#endif
    // Instance runs share one draw, including its sample mask.
    int same_mask = DY.mask_state == draw_mask_state;
    int ijoin = icand && same_mask && RUN.open && p == RUN.base.p && DY.valid && DY.pipe == RUN.ipipe && vka_enc_total() == RUN.mark && inst_same_draw(&RUN.base, i_ib, i_io, i_it, di, d);
    if (!ijoin) {
        if (RUN.open) inst_close();
        if (!DY.valid || !g_dyn_filter || DY.pipe != p) { draw_bind_pipeline(p, d); VB.vin_stale = 1; }
        if (kp->own_pos) {
            VkSampleLocationEXT at[NVN_SAMPLE_POS]; for (int i = 0; i < NVN_SAMPLE_POS; i++) at[i] = (VkSampleLocationEXT){(d->b.sample_pos[i] & 15) / 16.0f, (d->b.sample_pos[i] >> 4) / 16.0f};
            vk.vkCmdSetSampleLocationsEXT(g_cb, &(VkSampleLocationsInfoEXT){VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT, .sampleLocationsPerPixel = (VkSampleCountFlagBits)kp->samples, .sampleLocationGridSize = {1, 1}, .sampleLocationsCount = kp->samples, .pSampleLocations = at});
        }
        if (draw_mask_state && (!DY.valid || !g_dyn_filter || !same_mask)) {
            VkSampleMask mask = ~(VkSampleMask)(uint16_t)draw_mask_state;
            vk.vkCmdSetSampleMaskEXT(g_cb, (VkSampleCountFlagBits)kp->samples, &mask);
        }
        DY.mask_state = draw_mask_state;   // also forget the dynamic mask across a single-sample pipeline
    }
    if (vka_nan_on()) vka_nan_draw(mesh ? sh[7]->key : sh[0]->key, fs ? fs->key : 0);
    PT(5);
    int istart = 0; uint32_t i_wv = 0, i_wp = 0; int64_t i_d = 0; vka_span i_ta = {0}, i_aa = {0};
    if (ijoin || (icand && g_ia.valid)) {
        vka_bind_fast_reset(&BS_FAST);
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
            if (vp) { vka_shader *ishv[VKA_NSTAGE]; memcpy(ishv, sh, sizeof ishv); ishv[0] = vv; ishv[1] = vp; ip = vka_gfx_pipeline(ishv, &lay, kp); vka_pso_fast_reset(&PC_FAST.m); }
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
                vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, lay.layout, 0, g_w.n, g_w.w); g_pd[0].n = 0;
                RUN.open = 1; RUN.ipipe = ip; RUN.wv = i_wv; RUN.wp = i_wp; RUN.win_v = wv; RUN.win_p = wp; RUN.n = 1;
                RUN.table = (uint32_t *)i_ta.ptr; RUN.args = (uint32_t *)i_aa.ptr; RUN.table[0] = 0;
            } else if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { COUNT_SKIP(VKS_BIND); return; }
        }
    } else {
        uint32_t bs_smask = 0;
        for (int st = 0; st < VKA_NSTAGE; st++) if (sh[st] && !(st == 1 && d->rast_discard)) bs_smask |= 1u << st;
        uint32_t bs_aref = 0; memcpy(&bs_aref, &d->alpha_ref, 4);
        uint64_t bs_mg = vka_mem_gen(), bs_tg = vka_tex_bind_gen();
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        extern uint64_t nvn_sparse_gen(void);
        uint64_t bs_sg = nvn_sparse_gen();
#else
        uint64_t bs_sg = 0;
#endif
        int can_elide = lay.push && g_de.push_dedup && !g_inst_on && !g_fs_sub && !g_pp_side && !capture && !g_claim_words &&
                        !(sh[0] && sh[0]->memu == 2) && !lighting.info.buffer && !UB.n &&
                        !vka_atlas_on() && !vka_grid_enabled && !g_de.late_write && !g_de.peek_any &&
                        !atomic_load_explicit(&g_nsbw, memory_order_relaxed);
        if (can_elide && g_pd[0].n > 0 &&
            vka_bind_fast_hit(&BS_FAST, d, d->dstate_id, vka_n_rp, (uint64_t)lay.layout, bs_mg, bs_sg, bs_tg,
                              d->s_push, d->s_ubo, d->s_ssbo, d->s_tex, (const void *const *)sh, bs_smask,
                              d->b.tex_base, d->b.samp_base, d->b.base_instance, d->b.draw_number, d->b.mesh_groups,
                              kp->alpha_func, bs_aref, (uint8_t)(d->rast_discard != 0), (uint8_t)d->b.own_pos, d->b.sample_pos)) {
            g_noutputs = g_atlas_n = 0;
            g_pd_skip++; g_pd_skip_all++;
        } else {
            if (!bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL, capture, &lighting)) { vka_bind_fast_reset(&BS_FAST); COUNT_SKIP(VKS_BIND); return; }
            if (can_elide && g_pd[0].n > 0 && !g_noutputs && bind_elision_ok(sh, bs_smask)) {
                BS_FAST.valid = 1;
                BS_FAST.last_d = d; BS_FAST.last_d_id = d->dstate_id;
                BS_FAST.rp = vka_n_rp; BS_FAST.layout_handle = (uint64_t)lay.layout;
                BS_FAST.mem_gen = bs_mg; BS_FAST.sparse_gen = bs_sg; BS_FAST.tex_gen = bs_tg;
                BS_FAST.s_push = d->s_push; BS_FAST.stage_mask = bs_smask;
                BS_FAST.tex_base = d->b.tex_base; BS_FAST.samp_base = d->b.samp_base;
                BS_FAST.base_instance = d->b.base_instance; BS_FAST.draw_number = d->b.draw_number;
                memcpy(BS_FAST.mesh_groups, d->b.mesh_groups, sizeof BS_FAST.mesh_groups);
                BS_FAST.alpha_func = kp->alpha_func; BS_FAST.alpha_ref_bits = bs_aref;
                BS_FAST.rast_discard = (uint8_t)(d->rast_discard != 0); BS_FAST.own_pos = (uint8_t)d->b.own_pos;
                if (d->b.own_pos) memcpy(BS_FAST.sample_pos, d->b.sample_pos, 8);
                for (uint32_t m = bs_smask; m; m &= m - 1) {
                    uint32_t st = (uint32_t)__builtin_ctz(m);
                    BS_FAST.sh[st] = sh[st]; BS_FAST.s_ubo[st] = d->s_ubo[st];
                    BS_FAST.s_ssbo[st] = d->s_ssbo[st]; BS_FAST.s_tex[st] = d->s_tex[st];
                }
            } else vka_bind_fast_reset(&BS_FAST);
        }
    }
    PT(6);
    if (!mesh && !ijoin) {
        if (istart) {   // the run's table as an instance-rate input at INST_LOC
            VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, INST_BIND, 4, VK_VERTEX_INPUT_RATE_INSTANCE, 1};
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, INST_LOC, INST_BIND, VK_FORMAT_R32_UINT, 0};
            VB.vin_stale = 1; vin_bind(d); VBC.valid = 0;
            VI.nb--; VI.na--; VB.vin_stale = 1;
            VkDeviceSize tsz = 4 * INST_CAP; vk.vkCmdBindVertexBuffers2(g_cb, INST_BIND, 1, &i_ta.buf, &i_ta.off, &tsz, NULL);
        } else vin_bind_kept(d);
    }

    // Dirty-mask dynamic state fast path: skip all ~25 DY_SET checks in one branch when unchanged.
    const int hd = R.df != VK_FORMAT_UNDEFINED, hs = R.sf != VK_FORMAT_UNDEFINED;
    int restart = cuts;
    int indexed_capture = capture && di;   // restart in a capture list was resolved during preparation
    if (indexed_capture || compact_list) restart = 0;
    const uint32_t want_pr = (uint32_t)(restart && !expand);
    const int origin_ll = vka_origin_ll(), q_origin_ll = vka_queue_origin_ll();
    const int multi_vp = last_vp->multi_vp == 1;
    VkRect2D parts[4];
    unsigned part_count = 1;
    VkRect2D scr = DY.sc;
    uint64_t dyn_d_id = (g_fs_sub || g_pp_side) ? 0 : d->dstate_id;
    uint32_t dirty_mask = vka_dyn_dirty_mask(&DY_SYNC, DY.valid, g_dyn_filter, d, dyn_d_id,
                                             (g_fs_sub || g_pp_side) ? VKA_DF_ALL : d->dirty, vka_n_rp,
                                             origin_ll, q_origin_ll, has_sc, d->exclusive_on != 0, culled, eq_relax,
                                             mesh, DY.topo, (uint32_t)topo, DY.pr, want_pr,
                                             multi_vp, d->vp_many, g_de.xp_scissor, g_de.xp_discard,
                                             V.shading_rate ? g_de.coarse_surfaces : 0);
    if (!dirty_mask) goto dyn_done;
    // Viewport and scissor (draw_viewport). A shader that picks one has the other fifteen set at each of its draws (ponytail: not filtered, few draws do)
    if (multi_vp) {
        VkViewport vx[15]; VkRect2D sx[15];
        for (int i = 1; i < 16; i++) {
            vx[i - 1] = draw_viewport_i(d, R.full_w << R.half, R.full_h << R.half, i);
            if (R.half) { VkViewport *q = &vx[i - 1]; q->x /= 2; q->y /= 2; q->width /= 2; q->height /= 2; }
            draw_scissor(d->scx_mask >> i & 1 && !d->rast_discard ? &d->scx[i] : NULL, R.area, R.half, &sx[i - 1]);
        }
        vk.vkCmdSetViewport(g_cb, 1, 15, vx); vk.vkCmdSetScissor(g_cb, 1, 15, sx);
    }
    if (dirty_mask & VKA_DF_VP) {
        VkViewport vp = draw_viewport(d, R.full_w << R.half, R.full_h << R.half);
        if (R.half) { vp.x /= 2; vp.y /= 2; vp.width /= 2; vp.height /= 2; }
        DY_SET(vp, vp, vk.vkCmdSetViewport(g_cb, 0, 1, &vp));
    }
    if (dirty_mask & VKA_DF_SC) {
        VkRect2D *scr_out = &scr;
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
    if (d->exclusive_on) {
        VkRect2D cut = exclusive_rect(d->exclusive, R.half);
        if (kp->exclusive) vk.vkCmdSetDiscardRectangleEXT(g_cb, 0, 1, &cut);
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
    DY_SYNC.sc_empty = !scr.extent.width || !scr.extent.height;
    DY_SET(sc, scr, vk.vkCmdSetScissor(g_cb, 0, 1, &scr));
        *scr_out = scr;
    }
    // Rasterizer and depth / stencil
    if (dirty_mask & VKA_DF_RAST) {
        DY_SET1(cull, (uint32_t)(d->poly.cull == NVN_FACE_FRONT ? VK_CULL_MODE_FRONT_BIT : d->poly.cull == NVN_FACE_BACK ? VK_CULL_MODE_BACK_BIT : d->poly.cull == NVN_FACE_FRONT_AND_BACK ? VK_CULL_MODE_FRONT_AND_BACK : VK_CULL_MODE_NONE), vk.vkCmdSetCullMode(g_cb, DY.cull));
        DY_SET1(ff, (uint32_t)((d->poly.front == NVN_FRONT_FACE_CCW) != q_origin_ll ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE), vk.vkCmdSetFrontFace(g_cb, DY.ff));   // as nvn_mtl.m's winding
        int bias_bit = d->poly.mode == NVN_POLYGON_MODE_POINT ? NVN_POLYGON_OFFSET_ENABLE_POINT : d->poly.mode == NVN_POLYGON_MODE_LINE ? NVN_POLYGON_OFFSET_ENABLE_LINE : NVN_POLYGON_OFFSET_ENABLE_FILL;
        int bias = (d->poly.offset_en & bias_bit) != 0;
        DY_SET1(dbe, (uint32_t)(bias), vk.vkCmdSetDepthBiasEnable(g_cb, DY.dbe));
        { float db[3] = {bias ? d->po.units : 0, bias && V.depth_bias_clamp ? d->po.clamp : 0, bias ? d->po.factor : 0}; DY_SET(db, db, vk.vkCmdSetDepthBias(g_cb, db[0], db[1], db[2])); }
        DY_SET(line_width, d->line_width, vk.vkCmdSetLineWidth(g_cb, d->line_width));
    }
    if (dirty_mask & VKA_DF_TOPO) {
        // A mesh pipeline has no input assembly: the topology and primitive restart are not set for it, and set again at the next draw that has them (its pipeline bind may
        // have left them undefined)
        if (mesh) DY.topo = DY.pr = ~0u;
        else {
            DY_SET1(topo, (uint32_t)(topo), vk.vkCmdSetPrimitiveTopology(g_cb, DY.topo));
#if !defined(DM_VK_GEOM_TRIAL) || !DM_VK_GEOM_TRIAL
            if (restart && !expand && (di->itype != 0 || V.idx8 || ind)) { uint32_t all = di->itype == 0 ? 0xff : di->itype == 1 ? 0xffff : 0xffffffffu; if (d->restart.index != all) VRED_ONCE("primitive restart index %#x is not the all-ones index Vulkan restarts at", d->restart.index); }
#endif
            DY_SET1(pr, want_pr, vk.vkCmdSetPrimitiveRestartEnable(g_cb, DY.pr));
        }
    }
    if (dirty_mask & VKA_DF_DEPTH) {
        DY_SET1(dt, (uint32_t)(hd && d->ds.dt), vk.vkCmdSetDepthTestEnable(g_cb, DY.dt));
        DY_SET1(dw, (uint32_t)(hd && d->ds.dt && d->ds.dw), vk.vkCmdSetDepthWriteEnable(g_cb, DY.dw));
        uint32_t dfv = eq_relax && d->ds.df == NVN_DEPTH_FUNC_EQUAL ? NVN_DEPTH_FUNC_LEQUAL : d->ds.df;   // mesh_cut
        DY_SET1(dc, (uint32_t)(dfv >= 1 && dfv <= 8 ? (VkCompareOp)(dfv - 1) : VK_COMPARE_OP_ALWAYS), vk.vkCmdSetDepthCompareOp(g_cb, DY.dc));
        // The depth bounds test (SetDepthBounds): a fragment passes when the depth already stored at its sample lies in [lo, hi]. Bounds no stored depth can meet (min above max,
        // out of range, NaN) go to the GPU as (1, 0), which rejects every fragment as the Switch's GPU does, the pixel shader's side effects included; Vulkan takes bounds in
        // [0, 1] only (no VK_EXT_depth_range_unrestricted). Without a depth attachment there is no stored depth and no test. A device without depthBounds ignores the bounds, as before
        { float bb[2]; int kind = hd && V.depth_bounds ? dbnd_resolve(d->dbnd.on, d->dbnd.lo, d->dbnd.hi, bb) : DBND_OFF;
          if (kind == DBND_EMPTY) { bb[0] = 1; bb[1] = 0; }
          static _Atomic int told_;   // what the game asked for, once, when the device cannot test it
          if (hd && !V.depth_bounds && d->dbnd.on && dbnd_resolve(1, d->dbnd.lo, d->dbnd.hi, (float[2]){0}) != DBND_OFF && !atomic_exchange(&told_, 1))
              VLOGQ(dev, "depth bounds (%g, %g) asked for, but the device has no depthBounds feature: the bounds are ignored", d->dbnd.lo, d->dbnd.hi);
          DY_SET1(dbt, (uint32_t)(kind != DBND_OFF), vk.vkCmdSetDepthBoundsTestEnable(g_cb, DY.dbt));
          if (kind != DBND_OFF) DY_SET(dbb, bb, vk.vkCmdSetDepthBounds(g_cb, bb[0], bb[1])); }
    }
    if (dirty_mask & VKA_DF_STENCIL) {
        DY_SET1(stt, (uint32_t)(hs && d->ds.st), vk.vkCmdSetStencilTestEnable(g_cb, DY.stt));
        #define SOP(x) ((x) >= 1 && (x) <= 8 ? (VkStencilOp)((x) - 1) : VK_STENCIL_OP_KEEP)
        #define SCMP(x) ((x) >= 1 && (x) <= 8 ? (VkCompareOp)((x) - 1) : VK_COMPARE_OP_ALWAYS)
        { uint32_t so[8] = {SOP(d->ds.fail_f), SOP(d->ds.zpass_f), SOP(d->ds.zfail_f), SCMP(d->ds.sf_f), SOP(d->ds.fail_b), SOP(d->ds.zpass_b), SOP(d->ds.zfail_b), SCMP(d->ds.sf_b)};
          DY_SET(sop, so, (vk.vkCmdSetStencilOp(g_cb, VK_STENCIL_FACE_FRONT_BIT, so[0], so[1], so[2], so[3]), vk.vkCmdSetStencilOp(g_cb, VK_STENCIL_FACE_BACK_BIT, so[4], so[5], so[6], so[7]))); }
        #undef SOP
        #undef SCMP
        { uint32_t sm[6] = {d->st_vmask[0], d->st_vmask[1], d->st_wmask[0], d->st_wmask[1], d->st_ref[0], d->st_ref[1]};
          DY_SET(smask, sm, (vk.vkCmdSetStencilCompareMask(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[0]), vk.vkCmdSetStencilCompareMask(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[1]),
                             vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[2]), vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[3]),
                             vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[4]), vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[5]))); }
    }
    if (dirty_mask & (VKA_DF_RAST | VKA_DF_SC)) {
        // DM_VK_XP_DISCARD=k (live, 0 = off; an experiment with a wrong picture): rasterizer discard for the draws of one kind, to split the GPU time of a depth prepass
        // and of its colour pass into what stays (the vertex work up to the binning pass, a mesh draw's compute) and what goes (rasterization, the tile passes, the
        // pixel shaders). Bit 0: the colour draws (depth test EQUAL, no depth write); bit 1: the prepass draws (LESS or LEQUAL with depth write).
        // Bit 2: a draw whose vertex shader reads raw global memory (the pool table is among its bindings) is not drawn at all, so its vertex work goes too.
        // DM_VK_XP_DISCARD_W=w: only in passes whose target is w pixels wide (0: any)
        int xrd = 0, xd = g_de.xp_discard, xw = g_de.xp_discard_w;
        if (xd && (!xw || R.full_w == (uint32_t)xw)) {
            if (DY.dt) xrd = ((xd & 1) && !DY.dw && d->ds.df == NVN_DEPTH_FUNC_EQUAL) || ((xd & 2) && DY.dw && (DY.dc == VK_COMPARE_OP_LESS || DY.dc == VK_COMPARE_OP_LESS_OR_EQUAL));
            if ((xd & 4) && sh[0] && sh[0]->e) for (unsigned i = 0; i < sh[0]->e->bind_count; i++) if (sh[0]->b[i].kind == DMSH_VK_KIND_GMEM_MAP) return;
        }
        // Keep pre-rasterization writes without treating untouched attachments as drawn. (A shader that picks its viewport can still draw through the other scissors.)
    DY_SET1(rd, (uint32_t)(d->rast_discard != 0 || xrd || culled || (last_vp->multi_vp != 1 && (!scr.extent.width || !scr.extent.height))), vk.vkCmdSetRasterizerDiscardEnable(g_cb, DY.rd));
    }
    if (dirty_mask & VKA_DF_BLEND) {
        DY_SET(bc, d->blend_color, vk.vkCmdSetBlendConstants(g_cb, d->blend_color));
    }
    if (dirty_mask & VKA_DF_SHADING) {
        if (V.shading_rate || d->shading.pal.on) {
            unsigned c = d->vp_many || !V.shading_rate ? 0 : nvn_coarse_rate(&d->shading);   // (one rate for the whole draw, and each viewport has its own palette)
            if (!c && V.shading_rate) c = coarse_surface((vka_shader *)sh[1], d);
            if (d->shading.pal.on) coarse_told(&d->shading, c);
            if (V.shading_rate) DY_SET1(coarse, c, set_coarse(c));
        }
    }
    vka_dyn_sync_commit(&DY_SYNC, &d->dirty, d, dyn_d_id, vka_n_rp, origin_ll, q_origin_ll, has_sc, culled, eq_relax, mesh, multi_vp, d->vp_many);
    if (g_fs_sub || g_pp_side) DY_SYNC.last_d = NULL;   // force next normal draw to re-sync after synthetic prepass/side draw
    DY.valid = 1;
dyn_done:
    if (g_rtl_pass && rtl_room()) {   // DM_VK_RT_LOG: the draw's state
        char cm[200]; size_t cn = 0;
        for (uint32_t i = 0; i < R.ncolor && cn < sizeof cm; i++) if (R.cf[i]) cn += (size_t)snprintf(cm + cn, sizeof cm - cn, " c%u mask %x out %x blend %d(%d,%d,%d/%d,%d,%d)", i, kp->att[i].mask,
                                                                                          fs ? fs->fcomp[i] : 0, kp->att[i].en, kp->att[i].src, kp->att[i].dst, kp->att[i].op, kp->att[i].srca, kp->att[i].dsta, kp->att[i].opa);
        int32_t cnt = dw ? dw->count : di->count, ins = dw ? dw->instances : di->instances;
        VLOG("rt log draw %u: %s %016llx fragment %016llx prim %d count %d instances %d indirect %#llx; cull %u (NVN %d) front %u (NVN %d) depth test %u write %u op %u clamp %u stencil %u discard %u "
             "alpha func %u a2c %u samples %u; vp %g,%g %gx%g %g-%g sc %d,%d %ux%u;%s", g_rtl_d++, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
             (unsigned long long)(sh[1] ? sh[1]->key : 0), prim, cnt, ins, (unsigned long long)ind, DY.cull, d->poly.cull, DY.ff, d->poly.front, DY.dt, DY.dw, DY.dc, kp->depth_clamp, DY.stt, DY.rd,
             kp->alpha_func, (unsigned)kp->a2c, (unsigned)kp->samples, DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height, cm);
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
        vk.vkCmdDrawIndexed(g_cb, tf_indices.count, inst, 0, di->base_vertex, binst);
    } else if (memu_e) {   // through compute: the record's arguments, which the batch's passes wrote (vka_memu_draw.inc)
        VkDeviceSize ro = MB.rec.off + ((VkDeviceSize)memu_e->rec * VKA_MEMU_REC_WORDS + VKA_MEMU_R_DRAW) * 4;
        if (memu_e->indexed && sh[0]->memu_ids != 2) {
            ib_bind(MB.arena, 0, VK_INDEX_TYPE_UINT32);
            if (rc.buf) vk.vkCmdDrawIndexedIndirectCount(g_cb, MB.rec.buf, ro, rc.buf, rc.off, 1, 20);
            else vk.vkCmdDrawIndexedIndirect(g_cb, MB.rec.buf, ro, 1, 20);
        } else if (rc.buf) vk.vkCmdDrawIndirectCount(g_cb, MB.rec.buf, ro, rc.buf, rc.off, 1, 16);
        else vk.vkCmdDrawIndirect(g_cb, MB.rec.buf, ro, 1, 16);
    } else if (mesh) {   // count workgroups of the task shader, or of the mesh shader without one (the device's limit per dimension: maxTaskWorkGroupCount / maxMeshWorkGroupCount, 65535 on the Adreno 840)
        if (ind) {
            VkBuffer b; VkDeviceSize o;
            if (!vka_mdx_args(ind, &b, &o)) GEO_SKIP(0, "indirect mesh draw record at %#llx not in placed guest RAM, or its {count, 1, 1} copy not made: skipped", (unsigned long long)ind);
            if (vk.vkCmdDrawMeshTasksIndirectEXT) vk.vkCmdDrawMeshTasksIndirectEXT(g_cb, b, o, 1, 12);
            else SKIPD(VKS_FEATURE, "vkCmdDrawMeshTasksIndirectEXT not available: skipped");
        } else {
            static uint32_t largest; if ((uint32_t)dw->count > largest) { largest = (uint32_t)dw->count; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(shader, "mesh draw: largest so far %u workgroups (task %016llx mesh %016llx)", largest, sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)sh[7]->key); }
            uint32_t maxg = sh[6] ? V.task_groups : V.mesh_groups;
            if ((uint32_t)dw->count > maxg) SKIPD(VKS_FEATURE, "mesh draw of %d workgroups: more than the device's %u in one dimension; skipped", dw->count, maxg);
            vk.vkCmdDrawMeshTasksEXT(g_cb, (uint32_t)dw->count, 1, 1);
        }
    } else if (expand) {   // quads or a line loop: indirect quads converted by compute (qdx), direct on the CPU
        if (expand == 1 && ind && dw && !dw->mdi_cnt) {
            VkBuffer qb; VkDeviceSize qo; VkBuffer qib = vka_qdx_ib();
            if (!qib || !vka_qdx_args(ind, &qb, &qo)) SKIP("indirect quad draw at %#llx not prepared: skipped", (unsigned long long)ind);
            ib_bind(qib, 0, VK_INDEX_TYPE_UINT32);
            vk.vkCmdDrawIndexedIndirect(g_cb, qb, qo, 1, 20);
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
            vk.vkCmdDrawIndexed(g_cb, nout, inst, 0, di ? di->base_vertex : 0, binst);
        }
    } else if (dw) {
        // (The base instance outside vertex shaders, c0 + 0x644, stays the record's as the CPU read it: gl_BaseInstance exists in vertex shaders only, which read the device's.
        // None of 10,743 collected pixel, geometry, mesh, task and compute shaders reads the word; 1,645 of 2,051 vertex shaders do)
        if (ind) { if (ind_peek(sh, ind, mdi, mdi_n, mdi_st, 0)) { COUNT_SKIP(VKS_OTHER); return; }
                   if (mdi_step || !mdi_n) ind_watch(sh, &src, ind, mdi, mdi_n, mdi_step, 0, 0, d->vbuf[0].address);
                   if (mdi_n) { if (mdi_step) vk.vkCmdDrawIndirectCount(g_cb, src.args, src.off, src.count, src.co, mdi_n, mdi_step); else emitted = mdi_cpu(0, ind, mdi, mdi_n, mdi_st); }
                   else { if (!src.args) GEO_SKIP(1, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                          vk.vkCmdDrawIndirect(g_cb, src.args, src.off, 1, 16); } }
        else if (rc.buf) {
            VkDrawIndirectCommand args = {(uint32_t)dw->count, inst, (uint32_t)dw->first, binst};
            memcpy(rc_args.ptr, &args, sizeof args);
            vk.vkCmdDrawIndirectCount(g_cb, rc_args.buf, rc_args.off, rc.buf, rc.off, 1, sizeof args);
        } else vk.vkCmdDraw(g_cb, (uint32_t)dw->count, inst, (uint32_t)dw->first, binst);
    } else {
        VkBuffer ib = VK_NULL_HANDLE; VkDeviceSize io = 0; VkIndexType it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
        uint32_t index_count = (uint32_t)di->count;
        int ib_bound = 0;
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
        } else {
            uint64_t ib_n = ind ? isz : isz * (uint64_t)(di->count > 0 ? di->count : 1);
            uint64_t ib_mg = vka_mem_gen();
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
            extern uint64_t nvn_sparse_gen(void);
            uint64_t ib_sg = nvn_sparse_gen();
#else
            uint64_t ib_sg = 0;
#endif
            if (IB.valid && g_vb_filter && !UB.n &&
                vka_ib_memo_hit(&IB_MEMO, di->ibuf, ib_n, (uint32_t)it, !!ind, ib_mg, ib_sg)) {
                ib_bound = 1;
            } else {
                if (!index_range(di, !!ind, isz, &ib, &io)) {
                    uint64_t sample = geometry_miss(ind ? GEO_INDEX_INDIRECT : GEO_INDEX, di->ibuf,
                                  ind || di->count <= 0 ? 0 : isz * (uint64_t)di->count, (unsigned)isz);
                    if (sample && VKA_ENV("DM_VK_GEOMETRY_MISS", 0) == 3) geometry_prefix_pair(d, VI.used, sample, di->ibuf);
                    if (sample) geometry_pair(d, VI.used, sample, !!mdi, mdi_n ? mdi_n : 1, mdi_n ? !!mdi_step : !!src.args);
                    GEO_SKIP(2, "index buffer at %#llx is not in placed guest RAM: skipped", (unsigned long long)di->ibuf);
                }
                ib_bind(ib, io, it);
                ib_bound = 1;
                if (!UB.n) vka_ib_memo_set(&IB_MEMO, di->ibuf, ib_n, (uint32_t)it, !!ind, ib_mg, ib_sg);
            }
        }
        if (!ib_bound) ib_bind(ib, io, it);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (restart && V.set_restart_index) ib_restart(it, di->itype == 0 && !V.idx8 ? UINT16_MAX : d->restart.index);
#endif
        if (ind) { if (ind_peek(sh, ind, mdi, mdi_n, mdi_st, 1)) { COUNT_SKIP(VKS_OTHER); return; }
                   if (mdi_step || !mdi_n) ind_watch(sh, &src, ind, mdi, mdi_n, mdi_step, 1, di->ibuf, d->vbuf[0].address);
                   if (mdi_n) { if (mdi_step) vk.vkCmdDrawIndexedIndirectCount(g_cb, src.args, src.off, src.count, src.co, mdi_n, mdi_step); else emitted = mdi_cpu(1, ind, mdi, mdi_n, mdi_st); }
                   else { if (!src.args) GEO_SKIP(3, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                          vk.vkCmdDrawIndexedIndirect(g_cb, src.args, src.off, 1, 20); } }
        else if (istart) {   // the run's first draw: indirect, its instance count raised by the draws that join
            RUN.args[0] = (uint32_t)di->count; RUN.args[1] = 1; RUN.args[2] = 0; RUN.args[3] = (uint32_t)di->base_vertex; RUN.args[4] = 0;
            vk.vkCmdDrawIndexedIndirect(g_cb, i_aa.buf, i_aa.off, 1, 20); RUN.mark = vka_enc_total(); g_inst_runs++;
            inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 1);
        } else if (rc.buf) {
            VkDrawIndexedIndirectCommand args = {index_count, inst, 0, di->base_vertex, binst};
            memcpy(rc_args.ptr, &args, sizeof args);
            vk.vkCmdDrawIndexedIndirectCount(g_cb, rc_args.buf, rc_args.off, rc.buf, rc.off, 1, sizeof args);
        } else vk.vkCmdDrawIndexed(g_cb, index_count, inst, 0, di->base_vertex, binst);
    }
    if (++part < part_count) {
        DY.sc = parts[part];
        DY_SYNC.pending_dirty |= VKA_DF_SC;
        vk.vkCmdSetScissor(g_cb, 0, 1, &DY.sc);
        goto draw_part;
    }
    if (R.grid_slots) grid_draw_note(d, sh, kp, dw, di, !!emitted, emitted ? "recorded" : "empty_indirect");
    if (emitted) outputs_written();
    if (emitted && !DY.rd && (R.undrawn || g_de.sup_diag)) {   // pass setup alone only bound the targets. A draw can still miss every texel
        unsigned mask = 0;
        if (!g_fs_sub) for (unsigned i = 0; i < R.ncolor; i++) if (kp->att[i].mask) mask |= 1u << i;
        if (DY.dw || (DY.stt && ((DY.smask[2] && (DY.sop[0] || DY.sop[1] || DY.sop[2])) ||
                                 (DY.smask[3] && (DY.sop[4] || DY.sop[5] || DY.sop[6]))))) mask |= 1u << 8;
        for (unsigned m = mask & R.undrawn; m; m &= m - 1) vka_img_drawn(R.target[__builtin_ctz(m)]);
        R.undrawn &= ~mask;
        if (mask && g_de.sup_diag) vka_sup_drawn(&R.rt, mask);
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
        if (!kp->att[i].mask) continue;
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
    if (emitted && g_de.shader_stats > 1) {   // only draws that were recorded: every skip is above
        if (memu_e) { vka_shader *ms[8] = {[1] = sh[1], [6] = memu_e->ts, [7] = memu_e->ms}; shaders_used(ms); } else shaders_used(sh);
    }
    g_draws++;
    if (capture && vka_tf_written()) capture = -capture;
    if (icand && !istart && !RUN.open) { if (inst_snap(&g_ia, p, i_ib, i_io, i_it, di, d)) g_ia.mark = vka_enc_total(); } else g_ia.valid = 0;   // a run may start from this draw
    PT(8);
    if (vka_nan_on() >= 2 && vka_nan_split(R.cim, R.nci)) vka_rp_end();   // DM_VK_NANSCAN=2: a scan inside the game's pass
}

#undef COUNT_SKIP_AS
#define COUNT_SKIP_AS(why, c) COUNT_SKIP_BASE(why)

int dm_sdk_ounce(void);
static int g_nvn2 = -1;
void vka_set_nvn2(int on) { g_nvn2 = on != 0; }
int vka_nvn2(void) { if (g_nvn2 < 0) g_nvn2 = dm_sdk_ounce(); return g_nvn2; }   // first called at a dispatch or a capture, after the modules are loaded
// The movie library's enhancement network (NDVE) refines a film's decoded picture with tensor arithmetic an Adreno has no units for: 318 ms of the GPU a frame on the AYN Thor
// (Ocarina of Time's menus at 3 fps; 60 without it). A game that still waits for its output shows a black film, so the rewriter makes it play the decoded picture (movie_network.py). Its shaders are the ones the split found in such a pack: film-networks.tsv beside the
// library (shader_split.py write_outputs), a key a line
static uint64_t g_ndve[256]; static int g_ndve_n;
// The shaders of the pack Ndve-Nvn2-vid_seq5, for a library without the list: the keys are hashes of the movie library's own code, so they hold in every game that carries this pack.
// ponytail: this pack only; another version of it runs until the update has written the list
static const uint64_t NDVE_BEFORE_LIST[] = {
    0xc2fc2ddd604c25e7ull, 0x4f41ccf24f163e0dull, 0xba079f68ae288dbaull, 0xa8b4fb48fee0ccf8ull,
    0xe2eebd7ba18fe35full, 0xe6be82d835fbe4d3ull, 0x9442573ee4ace011ull, 0x0a56002cdc7e1fceull,
    0xd15370a382630d4eull, 0x7f7ff0f36b54d90full, 0x5a7d69b067a7f011ull, 0x329e4b0f0b3f2bc6ull,
    0x7653fe5f6ef0b2f2ull, 0xb6e34b46dea44278ull, 0x3f18f89630c05813ull, 0x539ad3b353758de0ull,
    0xd72077c4b6cc264full, 0xab9a92b55950ec02ull, 0xc41f451b88a050f6ull, 0x55ee6dc89a2b64e2ull,
    0x49dff010b9832251ull, 0x8e98d86c0e4a7b53ull,
};
static void ndve_load(void) {
    const char *lib = vka_shader_lib_path(), *slash = strrchr(lib, '/'); char path[1100], line[32]; unsigned long long k;
    snprintf(path, sizeof path, "%.*s/film-networks.tsv", slash ? (int)(slash - lib) : 1, slash ? lib : ".");
    FILE *f = fopen(path, "r");
    if (!f) {   // a library made before the split wrote the list, played until its update is done
        memcpy(g_ndve, NDVE_BEFORE_LIST, sizeof NDVE_BEFORE_LIST); g_ndve_n = sizeof NDVE_BEFORE_LIST / sizeof *NDVE_BEFORE_LIST;
        VLOGQ(present, "film network: no list beside the shader library, the %d compute shaders known from before are left out (DM_VK_SKIP_NDVE=0 runs them)", g_ndve_n);
        return;
    }
    while (g_ndve_n < (int)(sizeof g_ndve / sizeof *g_ndve) && fgets(line, sizeof line, f)) if (sscanf(line, "%16llx", &k) == 1) g_ndve[g_ndve_n++] = k;
    fclose(f);
    if (g_ndve_n) VLOGQ(present, "film network: %d compute shaders left out (DM_VK_SKIP_NDVE=0 runs them)", g_ndve_n);
}
int vka_is_ndve_key(uint64_t k) {   // first called at a dispatch or for a pipeline, after the library is loaded
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, ndve_load);
    for (int i = 0; i < g_ndve_n; i++) if (g_ndve[i] == k) return 1;
    return 0;
}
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
static VkPipeline cs_pipe(vka_shader *cs, const vka_layout *lay) {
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
// ---------- FSR 1 in place of a game's neural upscaler (DM_VK_NDSR) ----------
// AMD's EASU (and RCAS, DM_VK_NDSR_SHARP) as compute passes from the upscaler's input texture to its output image (vka_ndsr_fsr.h, dm/gfx/vk_android/fsr/): edge-adaptive
// instead of the stretch's bilinear blit, for a fraction of the emulated network's GPU time. With RCAS the EASU pass writes the replay's own RGBA16F intermediate image of the
// output's size and RCAS writes the output. The output (B10G11R11) is stored as floats where the format has storage use, else as its packed words through an R32_UINT view
// (Qualcomm's driver: no B10G11R11 storage). sq: the input holds sqrt(colour) (agl's light upscaler): the passes run on it and the last one squares. kernel: 0 EASU (with RCAS),
// 1 a bilinear sample, 2 the nearest texel. 0 = not done (no push descriptors, another output format, no view): the caller blits or lets the network run
#include "vka_ndsr_fsr.h"
enum { NF_EASU, NF_EASU_MID, NF_EASU_PACKED, NF_RCAS, NF_RCAS_PACKED, NF_RCAS_UNORM, NF_N };
static struct { int state; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkSampler samp; VkPipeline p[NF_N][2][3]; signed char bad[NF_N][2][3];
                VkImage mid; VkDeviceMemory mem; VkImageView mv; uint32_t mw, mh; } g_nf;
static void nf_mid_free(void *p) { VkImage *a = p; vk.vkDestroyImageView(V.dev, (VkImageView)(uintptr_t)a[1], NULL); vk.vkDestroyImage(V.dev, a[0], NULL); vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)a[2], NULL); free(p); }
static int nf_ready(void) {
    if (g_nf.state) return g_nf.state > 0;
    g_nf.state = -1;
    if (!V.push_desc) { VRED("NDSR FSR: no push descriptors: the stretch instead"); return 0; }
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 72};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_nf.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_nf.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_nf.lay);
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_nf.samp);
    if (r) { VRED("NDSR FSR: layouts %d: the stretch instead", r); return 0; }
    g_nf.state = 1; return 1;
}
static VkPipeline nf_pipe(int which, int sq, int kernel) {   // made at first use, by module, input encoding and kernel (specialization constants 0 and 1)
    VkPipeline *out = &g_nf.p[which][sq][kernel];
    if (*out || g_nf.bad[which][sq][kernel]) return *out;
    static const uint32_t *const code[NF_N] = {vka_ndsr_easu, vka_ndsr_easu_mid, vka_ndsr_easu_packed, vka_ndsr_rcas, vka_ndsr_rcas_packed, vka_ndsr_rcas_unorm};
    static const size_t size[NF_N] = {sizeof vka_ndsr_easu, sizeof vka_ndsr_easu_mid, sizeof vka_ndsr_easu_packed, sizeof vka_ndsr_rcas, sizeof vka_ndsr_rcas_packed, sizeof vka_ndsr_rcas_unorm};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size[which], .pCode = code[which]}; VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    uint32_t sv[2] = {(uint32_t)sq, (uint32_t)kernel}; VkSpecializationMapEntry se[2] = {{0, 0, 4}, {1, 4, 4}};   // (RCAS has no constant 1: an entry for an absent ID is allowed)
    VkSpecializationInfo spi = {2, se, sizeof sv, sv};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                      .module = m, .pName = "main", .pSpecializationInfo = &spi}, .layout = g_nf.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, out);
    if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    if (r) { *out = VK_NULL_HANDLE; g_nf.bad[which][sq][kernel] = 1; VRED("NDSR FSR: pipeline %d (input %s, kernel %d): %d", which, sq ? "sqrt" : "linear", kernel, r); }
    return *out;
}
static int nf_mid(uint32_t w, uint32_t h) {   // the intermediate image for RCAS (RGBA16F, storage and sampled, kept in GENERAL); the old one goes once the GPU is past it
    if (g_nf.mid && g_nf.mw == w && g_nf.mh == h) return 1;
    if (g_nf.mid) { VkImage *a = malloc(3 * sizeof *a); if (a) { a[0] = g_nf.mid; a[1] = (VkImage)(uintptr_t)g_nf.mv; a[2] = (VkImage)(uintptr_t)g_nf.mem; vka_after(vka_fence_use(), nf_mid_free, a); } }
    g_nf.mid = VK_NULL_HANDLE; g_nf.mv = VK_NULL_HANDLE; g_nf.mem = VK_NULL_HANDLE; g_nf.mw = g_nf.mh = 0;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &g_nf.mid);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, g_nf.mid, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &g_nf.mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, g_nf.mid, g_nf.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_nf.mid, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_nf.mv);
    if (r) { VRED_ONCE("NDSR FSR: intermediate image %ux%u: %d; sharpening off", w, h, r); return 0; }
    vka_img_barrier(g_cb, g_nf.mid, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    g_nf.mw = w; g_nf.mh = h; return 1;
}
static uint32_t nf_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void nf_pass(VkPipeline pipe, VkImageView src, VkImageLayout ls, VkImageView dst, VkImageLayout ld, const uint32_t pc[18], uint32_t w, uint32_t h) {
    VkDescriptorImageInfo ii[2] = {{g_nf.samp, src, ls}, {VK_NULL_HANDLE, dst, ld}};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[1]}};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_nf.lay, 0, 2, wr);
    vka_compute_push_invalidate();
    vk.vkCmdPushConstants(g_cb, g_nf.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, 72, pc);
    vk.vkCmdDispatch(g_cb, (w + 7) / 8, (h + 7) / 8, 1);
}
static int ndsr_fsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, int kernel) {   // fb: the output texture's format (vka_tex_id_vkfmt)
    if (!nf_ready() || fb != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(a->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    static int st_ok = -1;
    if (st_ok < 0) { VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fb, &fp); st_ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
                     VLOGQ(present, "NDSR FSR: B10G11R11 %s", st_ok ? "has storage use here: stored as floats" : "has no storage use here: stored as packed words through an R32_UINT view"); }
    VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la);   // dim 1: 2D; sampled
    int packed = !st_ok;
    VkImageView vb = packed ? vka_tex_id_view_bits(tout, g_cb, &lb) : vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // (a storage view: the image gains storage use if it had none)
    if (!va || !vb) { VRED_ONCE("NDSR FSR: no %s view (texture IDs %d -> %d)", va ? "output" : "input", tin, tout); return 0; }
    float sharp = VKA_ENVF("DM_VK_NDSR_SHARP", 0.25);   // RCAS's sharpness in stops (0 = the most, AMD's default 0.25); below 0: no RCAS
    int rcas = kernel == 0 && sharp >= 0 && nf_mid(b->w, b->h);
    VkPipeline p1 = nf_pipe(rcas ? NF_EASU_MID : packed ? NF_EASU_PACKED : NF_EASU, rcas ? 0 : sq, kernel), p2 = rcas ? nf_pipe(packed ? NF_RCAS_PACKED : NF_RCAS, sq, 0) : VK_NULL_HANDLE;
    if (!p1 || (rcas && !p2)) return 0;
    float sx = (float)a->w / b->w, sy = (float)a->h / b->h, rw = 1.0f / a->w, rh = 1.0f / a->h;
    float easu[16] = {sx, sy, 0.5f * sx - 0.5f, 0.5f * sy - 0.5f, rw, rh, rw, -rh, -rw, 2 * rh, rw, 2 * rh, 0, 4 * rh, 0, 0};   // AMD's FsrEasuCon for the whole image
    uint32_t pc[18] = {0}; for (int i = 0; i < 16; i++) pc[i] = nf_bits(easu[i]); pc[16] = b->w; pc[17] = b->h;
    vka_barrier(g_cb);
    nf_pass(p1, va, la, rcas ? g_nf.mv : vb, rcas ? VK_IMAGE_LAYOUT_GENERAL : lb, pc, b->w, b->h);
    if (rcas) {
        vka_barrier(g_cb);
        memset(pc, 0, 64); pc[0] = nf_bits(exp2f(-sharp));   // FsrRcasCon's con0.x (the packed half at word 1 is for the 16-bit path)
        nf_pass(p2, g_nf.mv, VK_IMAGE_LAYOUT_GENERAL, vb, lb, pc, b->w, b->h);
    }
    vka_barrier(g_cb);
    static uint32_t lw, lh, lo, lk; if (a->w != lw || a->h != lh || b->w != lo || (uint32_t)(kernel << 2 | sq << 1 | rcas) != lk) {   // logged again at every size or mode change
        lw = a->w; lh = a->h; lo = b->w; lk = (uint32_t)(kernel << 2 | sq << 1 | rcas);
        VLOGQ(present, "NDSR upscaler replaced by %s: %ux%u -> %ux%u, input %s, output %s (DM_VK_NDSR: 0 the game's network, 1 the stretch, 2 FSR 1, 3 nearest)",
             kernel == 1 ? "a bilinear sample" : kernel == 2 ? "the nearest texel" : rcas ? "FSR 1 (EASU + RCAS)" : "FSR 1 (EASU)", a->w, a->h, b->w, b->h, sq ? "sqrt(colour), squared at the end" : "linear",
             packed ? "packed words (R32_UINT view)" : "floats"); }
    return 1;
}
#ifdef NX_FSR4_LITE
#include "vka_ndsr_fsr4.inc"
#endif
// agl's NDSR network by its interface (the upscaler networks of agl_ndsr.pck, agl_ndsr_vr.pck and agl_ndsr_vr_light.pck in every library seen: Donkey Kong Bananza 24,
// Ocarina of Time 52, Mario Kart World 30, Splatoon Raiders 20): HMMA lowered in the module, one combined 2D texture (the input), one written 2D storage image (the output), one
// read-only storage buffer (the weights) and the push bank (the rectangles); nothing else but the support buffer and driver segments. A purely spatial network: no history,
// motion or depth, so a spatial upscaler can take its place
// Whether a network that DM_VK_NDSR can replace has been dispatched in this run (its input and output fit, whatever the mode): the launcher's in-game panel shows its
// Upscaler rows only then (Native.ndsrStatus, nxlaunch.c). 0 = not yet, 2 = the game's own DLSS ran instead (vka_exec.c dlss_eval)
static _Atomic int g_ndsr_fits, g_scene_low, g_dlss_ran;
void vka_dlss_ran(void) { atomic_store_explicit(&g_dlss_ran, 1, memory_order_relaxed); }
// The game's dynamic resolution made its scene small: under 0.7 of the upscaler's output (agl's largest level is 0.75), for Hold full resolution (hle_oe.c dm_auto_hold_judge)
int vka_scene_low(void) { return atomic_load_explicit(&g_scene_low, memory_order_relaxed); }
__attribute__((visibility("default"))) int nxhost_ndsr_status(void) { return atomic_load_explicit(&g_ndsr_fits, memory_order_relaxed) ? 1 : atomic_load_explicit(&g_dlss_ran, memory_order_relaxed) ? 2 : 0; }
static int ndsr_iface(const vka_shader *s) {
    const dmsh_vk_entry *e = s->e;
    if (!e || !s->b || e->stage != DMSH_VK_STAGE_CS || !(e->flags & DMSH_VK_F_HMMA)) return 0;
    int nt = 0, ni = 0, ns = 0, nb = 0;
    for (unsigned i = 0; i < e->bind_count; i++) {
        const dmsh_vk_bind *x = &s->b[i];
        switch (x->kind) {
        case DMSH_VK_KIND_TEX: if (x->desc != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || !x->skind || x->dim != 1 || x->count > 1) return 0; nt++; break;
        case DMSH_VK_KIND_IMG: if (x->desc != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || !(x->flags & DMSH_VK_BF_RW) || (x->flags & DMSH_VK_BF_ATOMIC) || x->dim != 1 || x->count > 1) return 0; ni++; break;
        case DMSH_VK_KIND_SBUF: if (x->flags & DMSH_VK_BF_RW) return 0; ns++; break;
        case DMSH_VK_KIND_DRVCB: if (x->reg == DMSH_PUSH_BANK) nb++; break;
        case DMSH_VK_KIND_SUPPORT: break;
        default: return 0;
        }
    }
    return nt == 1 && ni == 1 && ns == 1 && nb == 1;
}
// ---------- SGSR 1 in place of a game's neural upscaler (DM_VK_NDSR=4) ----------
// Qualcomm's Snapdragon Game Super Resolution 1 (vka_ndsr_sgsr.h, dm/gfx/vk_android/sgsr/ndsr_sgsr.comp, BSD-3-Clause): a 12-tap Lanczos-like scale with edge-adaptive
// sharpening in one compute pass, made for Adreno. The same contract as FSR's passes (ndsr_fsr): the layouts, sampler and pass of nf_ready / nf_pass, the stores of
// fsr/ndsr_out.h (B10G11R11 as floats or packed words through an R32_UINT view), with RGB10A2 as a typed RGBA store. If the pass cannot run, the float path tries FSR 1
// and the RGB10A2 path keeps the game's network.
#include "vka_ndsr_sgsr.h"
#include "vka_ndsr_sgsr_format.h"
static int ndsr_rgb10a2_supported(void) {
    static int support = -1;
    if (support < 0) {
        VkFormatProperties fp;
        VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        vk.vkGetPhysicalDeviceFeatures2(V.pd, &features);
        vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_A2B10G10R10_UNORM_PACK32, &fp);
        support = vka_ndsr_sgsr_unorm_support(fp.optimalTilingFeatures, features.features.shaderStorageImageExtendedFormats, V.push_desc);
    }
    return support;
}
enum { SG_FLOAT, SG_PACKED_FLOAT, SG_UNORM, SG_N };
static struct { VkPipeline p[SG_N][2]; signed char bad[SG_N][2]; } g_sg;   // [store][sq]
static int ndsr_sgsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, int unorm_mode) {   // fb: the output texture's format (vka_tex_id_vkfmt)
    int unorm = unorm_mode != 0;
    if (!(a->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || (!unorm && fb != VK_FORMAT_B10G11R11_UFLOAT_PACK32)) return 0;
    static int st_ok = -1;
    int store = SG_UNORM;
    if (!unorm) {
        if (st_ok < 0) { VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fb, &fp); st_ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0; }
        store = st_ok ? SG_FLOAT : SG_PACKED_FLOAT;
    }
    if (!nf_ready()) {
        if (unorm) VRED_ONCE("NDSR SGSR: RGB10A2 descriptor setup failed: the network runs");
        return 0;
    }
    static const char *const stores[SG_N] = {"floats", "packed words (R32_UINT view)", "RGB10A2 UNORM"};
    VkPipeline *pp = &g_sg.p[store][sq];
    if (!*pp && !g_sg.bad[store][sq]) {   // made at first use, by store and input encoding (specialization constant 0 on float targets)
        static const uint32_t *const spv[SG_N] = {vka_ndsr_sgsr, vka_ndsr_sgsr_packed, vka_ndsr_sgsr_unorm};
        static const size_t sizes[SG_N] = {sizeof vka_ndsr_sgsr, sizeof vka_ndsr_sgsr_packed, sizeof vka_ndsr_sgsr_unorm};
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizes[store], .pCode = spv[store]};
        VkShaderModule m = VK_NULL_HANDLE; VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
        uint32_t sv = (uint32_t)sq; VkSpecializationMapEntry se = {0, 0, 4}; VkSpecializationInfo spi = {1, &se, sizeof sv, &sv};
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                          .module = m, .pName = "main", .pSpecializationInfo = unorm ? NULL : &spi}, .layout = g_nf.lay};
        if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, pp);
        if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
        if (r) { *pp = VK_NULL_HANDLE; g_sg.bad[store][sq] = 1; VRED("NDSR SGSR: pipeline (%s, input %s): %d: %s", stores[store], sq ? "sqrt" : "linear", r, unorm ? "the network runs" : "FSR 1 instead"); }
    }
    if (!*pp) return 0;
    VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la);   // dim 1: 2D; sampled
    VkImageView vb = store == SG_PACKED_FLOAT ? vka_tex_id_view_bits(tout, g_cb, &lb) : vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // typed storage views keep the output format
    if (!va || !vb) { VRED_ONCE("NDSR SGSR: no %s view (texture IDs %d -> %d)", va ? "output" : "input", tin, tout); return 0; }
    float vp[4] = {1.0f / a->w, 1.0f / a->h, (float)a->w, (float)a->h};   // SGSR's ViewportInfo
    uint32_t pc[18] = {0}; for (int i = 0; i < 4; i++) pc[i] = nf_bits(vp[i]); pc[4] = b->w; pc[5] = b->h; pc[6] = (uint32_t)unorm_mode;
    vka_barrier(g_cb);
    nf_pass(*pp, va, la, vb, lb, pc, b->w, b->h);
    vka_barrier(g_cb);
    uint32_t log_key = (uint32_t)((store * 2 + sq) * 5 + unorm_mode);
    static uint32_t lw, lh, lo, lk; if (a->w != lw || a->h != lh || b->w != lo || log_key != lk) {   // logged again at every size or mode change
        lw = a->w; lh = a->h; lo = b->w; lk = log_key;
        VLOGQ(present, "NDSR upscaler replaced by %s: %ux%u -> %ux%u, input %s, output %s (DM_VK_NDSR: 0 the game's network, 1 the stretch, 2 FSR 1, 3 nearest, 4 SGSR 1)",
             unorm_mode == 1 ? "bilinear" : unorm_mode == 3 ? "nearest" : "SGSR 1", a->w, a->h, b->w, b->h, unorm ? "sRGB, decoded to linear (opaque alpha)" : sq ? "sqrt(colour), squared at the end" : "linear", stores[store]); }
    return 1;
}
// ---------- Dispatch order ----------
// NVN orders a dispatch against the work after it only through the game's barriers (nvnCommandBufferBarrier: ORDER_PRIMITIVES, the invalidations), which the replay
// records as full barriers (vka_exec.c OP_BARRIER), or narrower between dispatches (vka_gbar.c). The replay used to record a full barrier after every dispatch as well: consecutive dispatches never overlapped, and
// each paid a barrier of its own on top of the game's. Pokémon Pokopia's dispatches grow over a session (11 a frame at the start, about 1,000 after an hour, with 1.8 full
// barriers each), and on an Adreno 750 with Turnip its GPU time a frame went from 5 ms to 22 ms with the draws the same (docs/reference/rendering.md "A full barrier after
// every dispatch"). So the barrier after a dispatch is left pending and recorded only before other GPU work in the same command buffer (draws, clears, copies, inline
// updates, counters, the submission's end: vka_disp_settle), which the host's own steps may have needed it for; a full barrier recorded meanwhile, the game's included,
// settles it. Kept at once: a dispatch whose shared memory is in the spill buffer (the next one reuses its slices), DM_VK_NANSCAN, DM_VK_DISPATCH_ORDER=1 (live: the barrier after every dispatch, as before)
_Atomic(VkCommandBuffer) vka_disp_pend;
static uint64_t g_disp_settled, g_disp_saved;   // pending barriers recorded later / never needed (the next dispatch, or another barrier, came first): the census line
uint64_t vka_disp_cleared;   // pending barriers a full barrier settled (vka_barrier_at), vka_disp_settle's own included
void vka_disp_settle(VkCommandBuffer cb) {
    if (!cb || atomic_load_explicit(&vka_disp_pend, memory_order_relaxed) != cb) return;
    g_disp_settled++; vka_barrier(cb);   // (clears vka_disp_pend)
}
// The census: dispatches by shader key and the game's call site (p_dispatch.caller, a module offset), so a log says whose work a frame's dispatches are
int vka_mod_off(uint64_t addr, const char **name, uint64_t *off);   // vka_mem.c
enum { DC_N = 256 };
static struct { uint64_t key, caller, n, groups; } g_dc[DC_N]; static uint64_t g_dc_drop, g_dc_frame;
static void disp_count(uint64_t key, uint64_t caller, uint64_t groups) {
    uint64_t h = (key ^ caller * 0x9e3779b97f4a7c15ull) * 0xff51afd7ed558ccdull;
    for (int k = 0; k < DC_N; k++) {
        int i = (int)((h >> 56) + (uint64_t)k) % DC_N;
        if (!g_dc[i].n) { g_dc[i].key = key; g_dc[i].caller = caller; }
        else if (g_dc[i].key != key || g_dc[i].caller != caller) continue;
        g_dc[i].n++; g_dc[i].groups += groups; return;
    }
    g_dc_drop++;
}
uint64_t vka_join_jobs, vka_join_disp;   // vka_join.inc
void vka_disp_census(uint64_t frame) {
    uint64_t nf = frame > g_dc_frame ? frame - g_dc_frame : 0, all = g_dc_drop; int idx[6], n = 0;
    for (int i = 0; i < DC_N; i++) {
        if (!g_dc[i].n) continue;
        all += g_dc[i].n;
        int j;
        if (n < 6) idx[j = n++] = i; else if (g_dc[i].n > g_dc[idx[5]].n) idx[j = 5] = i; else continue;
        while (j > 0 && g_dc[idx[j - 1]].n < g_dc[idx[j]].n) { int t = idx[j - 1]; idx[j - 1] = idx[j]; idx[j] = t; j--; }
    }
    if (nf && all) {
        char b[900]; size_t o = (size_t)snprintf(b, sizeof b, "dispatches up to frame %llu: %.1f a frame; barriers after them recorded %.1f a frame, not needed %.1f (DM_VK_DISPATCH_ORDER); most:",
                                                 (unsigned long long)frame, all / (double)nf, g_disp_settled / (double)nf,
                                                 (g_disp_saved + (vka_disp_cleared > g_disp_settled ? vka_disp_cleared - g_disp_settled : 0)) / (double)nf);
        for (int k = 0; k < n && o < sizeof b; k++) {
            uint64_t c = g_dc[idx[k]].caller, off = c; const char *mn = "?"; vka_mod_off(c, &mn, &off);
            o += (size_t)snprintf(b + o, sizeof b - o, "%s %016llx from %s+%#llx %.1f a frame (%.0f groups each)", k ? "," : "", (unsigned long long)g_dc[idx[k]].key,
                                  mn, (unsigned long long)off, g_dc[idx[k]].n / (double)nf, g_dc[idx[k]].groups / (double)g_dc[idx[k]].n);
        }
        if (vka_join_disp && o < sizeof b) snprintf(b + o, sizeof b - o, "; %.1f of them ran in %.1f joined ones (DM_VK_CS_JOIN)", vka_join_jobs / (double)nf, vka_join_disp / (double)nf);
        VLOGQ(perf, "%s", b);
    }
    vka_join_jobs = vka_join_disp = 0; memset(g_dc, 0, sizeof g_dc); g_dc_drop = 0; g_dc_frame = frame; g_disp_settled = g_disp_saved = vka_disp_cleared = 0;
}
// ---------- Dispatch objects (DM_VK_DISP_OBJ, diagnostic) ----------
// Pokémon Pokopia's compute dispatches grow over a session (dm/games/0400A3A01EE4C000/README.md "Android"): one small chain a frame for every object of its effect system,
// and the number of objects grows. Whether the game keeps objects it should have retired (waiting for something the host answers) or simply has more of them shows in their
// lives: DM_VK_DISP_OBJ=<hex key>[,…] (or 1: every compute shader; restart) takes each dispatch of those shaders as one object's, known by the guest addresses of the
// storage buffers it binds (and, as a second reading, of storage and uniform buffers: a uniform buffer from a ring changes every frame, one of the object's own does not),
// and every DM_VK_DISP_OBJ_EVERY frames (default 600, live) logs per shader (`dispatch objects`) how many objects ran, how many appeared and how many stopped running since
// the last line, their ages, and what the first 8 words of the object's first storage buffer held when its last dispatch was recorded (the CPU's view, which is what the
// GPU left there by then): how many changed since the last line and how many are all zeros, and the oldest object's words. A second line (`dispatch objects: SyncWait`)
// counts the game's nvnSyncWait answers and nvnQueueFinish calls in the same frames (hle_nvn.c nvn_sync_wait_n)
enum { DO_N = 1 << 16, DO_K = 256 };
typedef struct { uint64_t key, id, a0, first, last, nd, nd0; uint32_t w[8], wc[8]; uint8_t used, kind, seen; } dobj;
static dobj *g_do; static uint64_t g_do_keys[64], g_do_frame, g_do_full; static int g_do_nk = -1, g_do_all;
__attribute__((weak)) _Atomic uint64_t nvn_sync_wait_n[5];
uint64_t vka_frame(void);
static int dobj_on(uint64_t key) {
    if (g_do_nk < 0) {
        g_do_nk = 0; const char *q = getenv("DM_VK_DISP_OBJ");
        if (q && !strcmp(q, "1")) g_do_all = 1;
        else for (; q && *q && g_do_nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; g_do_keys[g_do_nk++] = k; q = *e == ',' ? e + 1 : e; }
        if ((g_do_all || g_do_nk) && !(g_do = calloc(DO_N, sizeof *g_do))) { g_do_all = 0; g_do_nk = 0; }
        if (g_do) VLOG("dispatch objects (DM_VK_DISP_OBJ): %s, a line every DM_VK_DISP_OBJ_EVERY frames", g_do_all ? "every compute shader" : "the shaders listed");
    }
    if (!g_do) return 0;
    if (g_do_all) return 1;
    for (int i = 0; i < g_do_nk; i++) if (g_do_keys[i] == key) return 1;
    return 0;
}
static uint64_t do_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static dobj *dobj_slot(dobj *t, uint64_t key, uint64_t id, int kind) {
    uint64_t h = do_mix(do_mix(key, id), (uint64_t)kind);
    for (int k = 0; k < 256; k++) { dobj *o = &t[(h + (uint64_t)k) & (DO_N - 1)]; if (!o->used || (o->key == key && o->id == id && o->kind == kind)) return o; }
    return NULL;
}
static void dobj_note(uint64_t key, const vka_res *r, int n) {
    if (!dobj_on(key)) return;
    uint64_t hs = 1, hu = 1, a0 = 0, f = vka_frame(); int b0 = 1 << 30;
    for (int i = 0; i < n; i++) {
        if (r[i].what != VKA_R_BUF) continue;
        if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) { hs = do_mix(do_mix(hs, r[i].addr), r[i].size); if (r[i].binding < b0) { b0 = r[i].binding; a0 = r[i].addr; } }
        else hu = do_mix(hu, r[i].addr);
    }
    for (int kind = 0; kind < 2; kind++) {
        uint64_t id = kind ? do_mix(hs, hu) : hs;
        dobj *o = dobj_slot(g_do, key, id, kind);
        if (!o) { g_do_full++; continue; }
        if (!o->used) { memset(o, 0, sizeof *o); o->used = 1; o->key = key; o->id = id; o->kind = (uint8_t)kind; o->a0 = a0; o->first = f; }
        o->last = f; o->nd++;
        if (!kind && a0 && !cpu_read(a0, o->w, sizeof o->w)) memset(o->w, 0, sizeof o->w);
    }
}
void vka_dobj_census(uint64_t frame) {
    if (!g_do || frame < g_do_frame + (uint64_t)VKA_ENV("DM_VK_DISP_OBJ_EVERY", 600)) return;
    uint64_t ws = g_do_frame, nf = frame - ws;
    static struct { uint64_t key, nd, live[2], born[2], gone[2], age[3], chg, zero; const dobj *old; } k[DO_K]; int nk = 0;
    memset(k, 0, sizeof k);
    for (int i = 0; i < DO_N; i++) {
        dobj *o = &g_do[i]; if (!o->used) continue;
        int j = 0; while (j < nk && k[j].key != o->key) j++;
        if (j == nk) { if (nk == DO_K) continue; k[nk++].key = o->key; }
        int kd = o->kind;
        if (o->last <= ws) { k[j].gone[kd]++; continue; }   // ran in the window before, not in this one
        k[j].live[kd]++; k[j].born[kd] += o->first > ws;
        if (kd) continue;
        k[j].nd += o->nd - o->nd0;
        uint64_t age = frame - o->first; k[j].age[age < 3600 ? 0 : age < 36000 ? 1 : 2]++;
        if (o->seen && memcmp(o->w, o->wc, sizeof o->w)) k[j].chg++;
        int z = 1; for (int w = 0; w < 8; w++) z &= o->w[w] == 0; k[j].zero += z;
        if (!k[j].old || o->first < k[j].old->first) k[j].old = o;
    }
    for (int a = 0; a < 6 && a < nk; a++) {   // the 6 shaders with the most dispatches in the window
        int m = a; for (int b = a + 1; b < nk; b++) if (k[b].nd > k[m].nd) m = b;
        if (m != a) { __typeof__(k[0]) t = k[a]; k[a] = k[m]; k[m] = t; }
        if (!k[a].nd) break;
        const dobj *o = k[a].old;
        VLOG("dispatch objects of %016llx, frames %llu-%llu: %.1f dispatches a frame; by storage buffers %llu objects ran (%llu new, %llu stopped since the last line; %llu under 3,600 frames old, "
             "%llu up to 36,000, %llu older; first words changed since the last line in %llu, all zero in %llu); by storage and uniform buffers %llu ran (%llu new, %llu stopped); "
             "oldest: storage %#llx from frame %llu, %llu dispatches, words %08x %08x %08x %08x %08x %08x %08x %08x",
             (unsigned long long)k[a].key, (unsigned long long)ws, (unsigned long long)frame, k[a].nd / (double)nf, (unsigned long long)k[a].live[0], (unsigned long long)k[a].born[0],
             (unsigned long long)k[a].gone[0], (unsigned long long)k[a].age[0], (unsigned long long)k[a].age[1], (unsigned long long)k[a].age[2], (unsigned long long)k[a].chg,
             (unsigned long long)k[a].zero, (unsigned long long)k[a].live[1], (unsigned long long)k[a].born[1], (unsigned long long)k[a].gone[1],
             (unsigned long long)(o ? o->a0 : 0), (unsigned long long)(o ? o->first : 0), (unsigned long long)(o ? o->nd : 0),
             o ? o->w[0] : 0, o ? o->w[1] : 0, o ? o->w[2] : 0, o ? o->w[3] : 0, o ? o->w[4] : 0, o ? o->w[5] : 0, o ? o->w[6] : 0, o ? o->w[7] : 0);
    }
    static uint64_t s0[5]; uint64_t s[5]; for (int i = 0; i < 5; i++) s[i] = atomic_load_explicit(&nvn_sync_wait_n[i], memory_order_relaxed);
    VLOG("dispatch objects: SyncWait in frames %llu-%llu: %llu already signaled, %llu satisfied after a wait, %llu timed out on a fenced sync, %llu on a sync never fenced; "
         "QueueFinish %llu; %llu objects not kept (table full)", (unsigned long long)ws, (unsigned long long)frame, (unsigned long long)(s[0] - s0[0]), (unsigned long long)(s[1] - s0[1]),
         (unsigned long long)(s[2] - s0[2]), (unsigned long long)(s[3] - s0[3]), (unsigned long long)(s[4] - s0[4]), (unsigned long long)g_do_full);
    memcpy(s0, s, sizeof s0); g_do_full = 0;
    // Objects that did not run in this window are dropped; the rest move into a fresh table (open addressing keeps no holes), their words kept as this line's
    dobj *t = calloc(DO_N, sizeof *t);
    if (!t) { memset(g_do, 0, (size_t)DO_N * sizeof *g_do); g_do_frame = frame; return; }
    for (int i = 0; i < DO_N; i++) {
        dobj *o = &g_do[i]; if (!o->used || o->last <= ws) continue;
        dobj *p = dobj_slot(t, o->key, o->id, o->kind); if (!p) continue;
        *p = *o; p->seen = 1; p->nd0 = o->nd; memcpy(p->wc, o->w, sizeof p->wc);
    }
    free(g_do); g_do = t; g_do_frame = frame;
}
// DM_VK_BIND_LOG_ALL (diagnostic): a traced dispatch's buffers hashed again once its submission is done on the GPU: a change means the CPU wrote them while the GPU
// still had the work queued (it read the later bytes); =2 also dumps buffers up to 0x500 bytes in full at record time
typedef struct { uint64_t addr, size, h, frame, key; int binding; } infl_chk;
static uint64_t infl_hash(uint64_t addr, uint64_t n, uint32_t *w4) {
    uint64_t dm_guest_read_mapped(void *dst, uintptr_t a, size_t n);
    uint8_t buf[4096]; uint64_t h = 1469598103934665603ull; if (n > 65536) n = 65536;
    for (uint64_t k = 0; k < n; k += sizeof buf) { size_t c = n - k < sizeof buf ? (size_t)(n - k) : sizeof buf; dm_guest_read_mapped(buf, (uintptr_t)(addr + k), c); if (!k && w4) memcpy(w4, buf, c < 16 ? c : 16); for (size_t j = 0; j < c; j++) h = (h ^ buf[j]) * 1099511628211ull; }
    return h;
}
static void infl_check(void *arg) {
    infl_chk *c = arg; uint32_t w[4] = {0}; uint64_t h = infl_hash(c->addr, c->size, w);
    if (h != c->h) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 2000) VLOG("in flight: frame %llu shader %016llx b%d %#llx+%#llx changed between record and GPU done (now frame %llu) [%08x %08x %08x %08x]",
        (unsigned long long)c->frame, (unsigned long long)c->key, c->binding, (unsigned long long)c->addr, (unsigned long long)c->size, (unsigned long long)vka_frame(), w[0], w[1], w[2], w[3]); }
    free(c);
}
static void infl_dump(uint64_t addr, uint64_t n, int binding, uint64_t key) {
    uint64_t dm_guest_read_mapped(void *dst, uintptr_t a, size_t n);
    uint32_t w[0x140]; if (n > sizeof w) return; memset(w, 0, sizeof w); dm_guest_read_mapped(w, (uintptr_t)addr, (size_t)n);
    char line[0x140 * 9 + 128]; int o = snprintf(line, sizeof line, "buffer dump: frame %llu %016llx b%d %#llx+%#llx:", (unsigned long long)vka_frame(), (unsigned long long)key, binding, (unsigned long long)addr, (unsigned long long)n);
    for (uint64_t i = 0; i < (n + 3) / 4; i++) o += snprintf(line + o, sizeof line - o, " %08x", w[i]);
    VLOG("%s", line);
}
#include "vka_join.inc"
void vka_dispatch(vka_dstate *d, const p_dispatch *dp) {
    enum { skip_dispatch = 1 };
    if (!g_cb || vka_hung() || !draws_on() || !statics()) { COUNT_SKIP(VKS_STATE); return; }
    if (!d->inited) vka_dstate_reset(d);
    vka_rp_end();
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
    if (!resolve(d->cprog, 5, &sh[5], &bad)) SKIP("dispatch skipped: no shader library");
    if (bad) { COUNT_SKIP((bad & VKA_BAD_MISSING) ? VKS_ABSENT : VKS_REFUSED); SKIP_COUNT(bad); return; }   // (a missing compute shader: logged once per key by vka_shader.c miss_compute; resolved again when the layer grows)
    if (!sh[5]) SKIP_WHY(VKS_UNBOUND, "dispatch with no compute shader bound: skipped");
    if (VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(sh[5]->key)) {
        if (vka_nan_on()) vka_tex_watch_dispatch(sh[5]->key);
        vka_barrier(g_cb);
        g_dispatches++;
        return;
    }
    vka_layout lay; if (!vka_layout_of(sh, 1, &lay)) SKIP("dispatch skipped: no pipeline layout");
    if (vka_nan_on()) vka_tex_watch_dispatch(sh[5]->key);
    d->b.dispatch[0] = (uint32_t)dp->x; d->b.dispatch[1] = (uint32_t)dp->y; d->b.dispatch[2] = (uint32_t)dp->z; d->b.nvn2 = (uint32_t)vka_nvn2();
    VkBuffer ib = VK_NULL_HANDLE; VkDeviceSize io = 0;
    int args = dp->ind ? single_indirect(dp->ind, 12, &ib, &io) : 0;
    if (dp->ind && !args) GEO_SKIP(4, "indirect dispatch arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)dp->ind);
    uint32_t sb = spill_bytes(sh[5]); uint64_t ns = 0;   // shared memory in the spill buffer: the slices this dispatch binds (spill_buf)
    if (sb) {
        if (!spill_buf(sb)) SKIP("dispatch of %016llx skipped: no shared memory spill buffer of %u bytes", (unsigned long long)sh[5]->key, sb);
        uint64_t cap = g_spill_cap / sb, total = dp->ind ? cap : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0);
        ns = total < cap ? total : cap; if (!ns) ns = 1;
        g_spill_range = ns * sb;
        if (dp->ind) VRED_ONCE("indirect dispatch of a program with its shared memory in the spill buffer (%016llx): its %llu slices are shared by workgroups that many apart", (unsigned long long)sh[5]->key, (unsigned long long)ns);
    }
    c0_at c0 = {0};
    walk_all(d, sh);
    VkPipeline p = cs_pipe(sh[5], &lay);   // (from the walk: the retyped pipeline or the base one, only the one dispatched)
    if (vka_hung()) return;   // a hang declared while the pipeline was made (this fork)
    if (!p) { COUNT_SKIP(vka_pso_wait ? VKS_COMPILING : VKS_NO_PIPELINE); if (vks_pipeline_counts(vka_pso_wait)) g_skip_dev[VKS_PIPELINE]++; return; }
    join_prog *jp = NULL;   // "Jobs of one shader in one dispatch"
    if (!vka_join_n) { int m = V.cs_join_can ? VKA_ENV("DM_VK_CS_JOIN", 0) : 0; g_join_free = m == 4 || m == 5; V.cs_join = m == 4 ? 1 : m == 5 ? 2 : m; }   // (live)
    if (V.cs_join) {
        static VkCommandBuffer cb; if (!vka_join_n && (vka_gbar_before() || cb != g_cb)) g_join_seg++; cb = g_cb;
        if (!dp->ind && dp->x > 0 && dp->y > 0 && dp->z == 1 && !sb && !g_wk.pool[5] && g_wk.n[5] > 0 && !g_cs_typed && vka_crumbs_level() < 3 && !vka_nan_on() && !VKA_ENV("DM_VK_DISPATCH_ORDER", 0) &&
            !VKA_ENV("DM_VK_DISPATCH_LOG", 0) && !getenv("DM_VK_DISPATCH_SKIP") && !getenv("DM_VK_DISPATCH_SKIP_KEY") && !vka_shader_first_group(sh[5])) jp = join_find(sh[5]);
        if (jp && !vka_join_n && V.cs_join != 2 && (jp->no || (jp->seen != g_join_seg && !jp->cs))) { jp->seen = g_join_seg; jp = NULL; } else if (jp) jp->seen = g_join_seg;   // (its first job since a barrier, and none of its jobs were joined before)
        for (int i = 0; jp && i < g_wk.n[5]; i++) if (g_wk.r[5][i].what == VKA_R_GMEM_LOG) jp = NULL;
        if (vka_join_n && (!jp || make_images(d, sh, 1))) vka_join_flush();   // (before anything this one records)
    }
    if (g_do_nk || g_do_all) dobj_note(sh[5]->key, g_wk.r[5], g_wk.n[5]);   // DM_VK_DISP_OBJ (g_do_nk -1: not read yet)
    ind_note_dispatch(sh[5]->key, g_wk.r[5], g_wk.n[5]);   // DM_VK_IND_PEEK=4: who may write indirect arguments
    {   // DM_VK_BIND_LOG=<hex key>[,…]: the binding records of those compute shaders' dispatches (the first 12 in all) (what each binding is bound to), to follow a pass's inputs and outputs
        static _Atomic int nb; int hit = bind_log_hit(sh[5]->key, 0);
        // DM_VK_BIND_LOG_ALL=1 (live): every dispatch of those shaders, one line each with its groups and every binding: textures as their image serial and shape, buffers
        // with a hash and the first words of their guest bytes at record time (at most 64 KiB hashed), to diff the same pass between a good and a bad frame
        if (hit && VKA_ENV("DM_VK_BIND_LOG_ALL", 0)) {
            uint64_t dm_guest_read_mapped(void *dst, uintptr_t a, size_t n);
            char line[4096]; int o = snprintf(line, sizeof line, "dispatch trace: frame %llu %016llx groups %d,%d,%d%s:", (unsigned long long)vka_frame(), (unsigned long long)sh[5]->key, dp->x, dp->y, dp->z, dp->ind ? " ind" : "");
            for (int i = 0; i < g_wk.n[5] && o < (int)sizeof line - 200; i++) { const vka_res *x = &g_wk.r[5][i];
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) { char why[320] = ""; vka_tex_id_desc(x->tid, why, sizeof why); char *q = strstr(why, "slot holds image serial "); unsigned long long ser = q ? strtoull(q + 24, NULL, 10) : 0; char *fm = strstr(why, "format ");
                    o += snprintf(line + o, sizeof line - o, " b%u%s=id%d/s%llu/%.24s", x->binding, x->what == VKA_R_IMG ? "img" : "tex", x->tid, ser, fm ? fm : "?"); }
                else if (x->what == VKA_R_BUF && x->addr) { uint64_t n = x->size ? x->size : 256; if (n > 65536) n = 65536; uint64_t h = 1469598103934665603ull; uint32_t w[4] = {0}; static uint8_t buf[4096];
                    for (uint64_t k = 0; k < n; k += sizeof buf) { size_t c = n - k < sizeof buf ? (size_t)(n - k) : sizeof buf; dm_guest_read_mapped(buf, (uintptr_t)(x->addr + k), c); if (!k) memcpy(w, buf, c < 16 ? c : 16); for (size_t j = 0; j < c; j++) h = (h ^ buf[j]) * 1099511628211ull; }
                    o += snprintf(line + o, sizeof line - o, " b%u=%#llx+%#llx#%016llx[%08x %08x %08x %08x]", x->binding, (unsigned long long)x->addr, (unsigned long long)x->size, (unsigned long long)h, w[0], w[1], w[2], w[3]);
                    infl_chk *c = malloc(sizeof *c); if (c) { *c = (infl_chk){x->addr, n, h, vka_frame(), sh[5]->key, x->binding}; vka_after(vka_rp_fence(), infl_check, c); }
                    if (VKA_ENV("DM_VK_BIND_LOG_ALL", 0) >= 2 && n <= 0x500) infl_dump(x->addr, n, x->binding, sh[5]->key); }
                else o += snprintf(line + o, sizeof line - o, " b%u=w%u", x->binding, x->what); }
            VLOG("%s", line);
        }
        if (hit && atomic_fetch_add(&nb, 1) < 12)
            for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *x = &g_wk.r[5][i]; char why[320] = "";
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) vka_tex_id_desc(x->tid, why, sizeof why);
                VLOG("bindings of %016llx: binding %u elem %u what %u desc %u dim %#x flags %#x tid %d sid %d addr %#llx size %#llx %s", (unsigned long long)sh[5]->key, x->binding, x->elem, x->what, x->desc,
                     x->dim, x->flags, x->tid, x->sid, (unsigned long long)x->addr, (unsigned long long)x->size, why); }
    }
    // A game's NDSR upscaler (agl's neural super resolution: the scene's colour to the upscaler's target): its tensor (HMMA) arithmetic has no Adreno equivalent and runs
    // emulated, 5-7.6 ms of the GPU a frame on an Adreno 840 with Qualcomm's driver and 29-36 with Turnip v32 (Ocarina of Time), more the larger its output. DM_VK_NDSR
    // (live; the launcher's Upscaler setting) picks what runs instead: 0 = the game's network, 1 = a linear stretch of its input onto its output, 2 = FSR 1,
    // 3 = the nearest texel, 4 = Qualcomm's SGSR 1 (ndsr_sgsr, the default). Anything that does not fit runs the network.
    // Live: a change (the in-game panel's Upscaler, a DM_CTL "env" line) takes the network's next dispatch, both ways. Nothing here is made for one mode only: the network's
    // own pipeline is made above (vka_cs_pipeline) whatever the mode, so 0 runs it at once; FSR's and SGSR's pipelines are made at their first use (nf_pipe, ndsr_sgsr);
    // fmt_ok is the device's answer for the formats, the same in every mode. Each change is logged once ("NDSR upscaler: DM_VK_NDSR=..."), and a network that a choice can
    // replace is reported to the launcher (nxhost_ndsr_status), which shows the panel's Upscaler rows only then
    { static int fmt_ok = -1, noted, last = -1; static VkFormat blit_src, blit_dst;
      int mode = VKA_ENV("DM_VK_NDSR", 4), on = mode > 0;
      // Every variant of Donkey Kong Bananza's network: the exact 2x one (14a8aaf3e0a9edbd) and the others the game picks at other ratios (9e5597e2fcfc3c2f at 1.833: 27 ms of
      // the GPU at 1080p, a hitch at every step of the dynamic resolution, 2026-11-05), known by their shape: 128-wide workgroups in x, 8-12 KB of shared memory, flags 0x84
      // (seen: 14a8aaf3e0a9edbd 2x, 9e5597e2fcfc3c2f, a9fed0568668bf97, 7629d857a0a93833 at 67 %, 3b716012fcd10575 at 60 %: 9.6-10.9 KB of shared memory)
#ifdef DM_GENERIC_HOST
      int known = 0;   // only a matching live shader interface can identify the network
#else
      const dmsh_vk_entry *ce = sh[5]->e;
      int known = sh[5]->key == 0x14a8aaf3e0a9edbdull || sh[5]->key == 0x9e5597e2fcfc3c2full || sh[5]->key == 0x7629d857a0a93833ull || sh[5]->key == 0x3b716012fcd10575ull
                  || (ce->local[0] == 128 && ce->local[1] == 1 && ce->local[2] == 1 && ce->shared >= 8000 && ce->shared <= 12000 && (ce->flags & 0x84) == 0x84);
#endif
      // Other games' networks (Ocarina of Time's agl_ndsr_vr_light: fa3033d05c0a41d6, 7c511cc23ff85d14, 5.6 and 5.0 KB of shared memory) by their interface (ndsr_iface), when
      // their input says what it holds: B10G11R11, the colour (agl_ndsr.pck); E5B9G9R9, sqrt(colour) (agl_ndsr_vr_light: its pre-pass a335c1db6270c355 packs sqrt into
      // RGB9E5, and its network writes the colour). Another input (Splatoon Raiders' encoded colour) or output format: the network runs. DM_VK_NDSR_INPUT (live) = linear | sqrt
      // overrides what the input is taken to hold, for every network replaced
      int net = known || ndsr_iface(sh[5]);
      if (net && mode != last) {   // a change of choice: logged once, the blit's line again
        static const char *const name[] = {"the game's network", "a bilinear stretch", "FSR 1", "the nearest texel", "SGSR 1", "FSR 4.1 Lite"};
        VLOGQ(present, "NDSR upscaler: DM_VK_NDSR=%d (%s) from network %016llx's next dispatch on%s", mode, mode >= 0 && mode <= 5 ? name[mode] : "the game's network (unknown value)",
             (unsigned long long)sh[5]->key, last < 0 ? "" : " (a live change)");
        last = mode; noted = 0;
      }
      if (net) {
        int tin = 0, tout = 0;
        for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i];
          if (r->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && r->tid) tin = r->tid; else if (r->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && r->tid) tout = r->tid; }
        vka_img *a = tin ? vka_tex_id_img(tin, g_cb) : NULL, *b = tout ? vka_tex_id_img(tout, g_cb) : NULL;
        // The textures' own formats, not their images': an image is shared by the textures of one memory and shape and made in the first one's format (Ocarina of Time's
        // RGB9E5 input lives in a B10G11R11 image, so judged by the image it read as the colour: washed out, over-bright)
        VkFormat fa = tin ? vka_tex_id_vkfmt(tin) : VK_FORMAT_UNDEFINED, fb = tout ? vka_tex_id_vkfmt(tout) : VK_FORMAT_UNDEFINED;
        // A matched UNORM pair needs a known shader output transfer before any fast path can replace it.
        int unorm_pair = vka_ndsr_rgb10a2_pair(a, b, fa, fb);
        int unorm_spatial = unorm_pair && ndsr_iface(sh[5]) && vka_shader_srgb_opaque(sh[5]);
        int sq = -1; char iv[16];
        if (a) sq = fa == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || known || unorm_spatial ? 0 : fa == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ? 1 : -1;
        if (vka_env_str("DM_VK_NDSR_INPUT", iv, sizeof iv) > 0 && iv[0]) sq = !strcmp(iv, "sqrt") ? 1 : !strcmp(iv, "linear") ? 0 : sq;
        int fits = a && b && sq >= 0 && a->aspect == VK_IMAGE_ASPECT_COLOR_BIT && b->aspect == VK_IMAGE_ASPECT_COLOR_BIT && a->samples <= 1 && b->samples <= 1
                   && !unorm_pair && (known || fb == VK_FORMAT_B10G11R11_UFLOAT_PACK32);
        if (fits || unorm_spatial) { atomic_store_explicit(&g_ndsr_fits, 1, memory_order_relaxed); atomic_store_explicit(&g_scene_low, a->h * 10 < b->h * 7, memory_order_relaxed); }
        if (!on) goto ndsr_net;   // DM_VK_NDSR=0: the network itself
        if ((mode == 1 || mode == 3 || mode >= 4) && unorm_spatial) {
          if (!vka_ndsr_sgsr_unorm_geometry(a, b, sq)) {
              VRED_ONCE("NDSR SGSR: RGB10A2 requires a single-level 2D upscale without a transfer override: the network runs");
          } else if (!ndsr_rgb10a2_supported()) {
              VRED_ONCE("NDSR: RGB10A2 needs linear sampling, extended storage image support and push descriptors: the network runs");
#ifdef NX_FSR4_LITE
          } else if (mode == 5 && ndsr_fsr4(tin, tout, a, b, fb, 2)) {
              vka_img_drawn(b); crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return;
#endif
          } else if (ndsr_sgsr(tin, tout, a, b, fb, 0, mode > 4 ? 4 : mode)) {
#ifdef NX_FSR4_LITE
              if (mode == 5) f4_done(a->w, a->h, b->w, b->h, F4_SGSR, 0, NULL);
#endif
              crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return;
          }
#ifdef NX_FSR4_LITE
          if (mode == 5) f4_done(a->w, a->h, b->w, b->h, F4_GAME, 0, NULL);
#endif
          goto ndsr_net;
        }
        if (a && b && !fits) { static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {}
          if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOGQ(present, "NDSR network %016llx not replaced (DM_VK_NDSR): input format %d, output format %d: the network runs", (unsigned long long)sh[5]->key, fa, fb); } }
        if (fits && (fmt_ok < 0 || blit_src != a->f.vk || blit_dst != b->f.vk)) {
          blit_src = a->f.vk; blit_dst = b->f.vk;
          VkFormatProperties fa, fb; vk.vkGetPhysicalDeviceFormatProperties(V.pd, a->f.vk, &fa); vk.vkGetPhysicalDeviceFormatProperties(V.pd, b->f.vk, &fb);
          fmt_ok = (fa.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (fa.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                && (fb.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
          if (!fmt_ok) VRED("NDSR blit: format %d -> %d cannot be blitted with a linear filter on this device: FSR or the network (DM_VK_NDSR)", a->f.vk, b->f.vk);
        }
#ifdef NX_FSR4_LITE
        if (fits && mode == 5 && ndsr_fsr4(tin, tout, a, b, fb, sq)) { vka_img_drawn(b); crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return; }   // FSR 4.1 Lite (DM_VK_NDSR=5); where it is not done, SGSR 1
#endif
        if (fits && mode >= 4 && (ndsr_sgsr(tin, tout, a, b, fb, sq, 0) || ndsr_fsr(tin, tout, a, b, fb, sq, 0))) { vka_img_drawn(b); crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return; }   // SGSR 1, else FSR 1
        // FSR 1, or for sqrt(colour) every mode (a blit cannot square), as compute passes; then the blit; else the network
        if (fits && (mode == 2 || sq) && ndsr_fsr(tin, tout, a, b, fb, sq, mode == 2 ? 0 : mode == 3 ? 2 : 1)) { vka_img_drawn(b); crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return; }
        if (fits && !sq && fmt_ok > 0 && a->f.vk == fa && b->f.vk == fb &&   // (a blit copies the images' own formats: only where they are the textures')
             (a->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && (b->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
          VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
          vka_tex_id_view_rec(tin, g_cb, 1, 0, &la); vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // dim 1: 2D   // the layouts the images are kept in
          vka_barrier(g_cb);
          VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)a->w, (int32_t)a->h, 1}},
                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)b->w, (int32_t)b->h, 1}}};
          vk.vkCmdBlitImage(g_cb, a->img, la, b->img, lb, 1, &bl, mode == 3 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
          vka_img_drawn(b);
          vka_barrier(g_cb);
          static uint32_t lw, lh, lo; if (a->w != lw || a->h != lh || b->w != lo) { lw = a->w; lh = a->h; lo = b->w; noted = 0; }   // logged again at every size change
          { static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {} if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOGQ(present, "NDSR network %016llx replaced by a linear blit (%ux%u -> %ux%u)", (unsigned long long)sh[5]->key, a->w, a->h, b->w, b->h); } }
          if (noted++ < 1) VLOGQ(present, "NDSR upscaler replaced by a linear blit: texture %d (%ux%u) -> image %d (%ux%u), layouts %d -> %d (DM_VK_NDSR=0: the network)", tin, a->w, a->h, tout, b->w, b->h, la, lb);
          crash_dispatch("upscaler blit", sh[5]->key);
          g_dispatches++;
          return;
        }
      } }
  ndsr_net:
    { int rc = vka_tbuf_recopy();   // DM_VK_TBUF_RECOPY (vka_tbuf.c)
      for (int i = 0; i < g_wk.n[5]; i++) if (g_wk.r[5][i].what == VKA_R_TEX && g_wk.r[5][i].tid && (rc ? (g_wk.r[5][i].dim & DMSH_VK_DIM_MASK) != 5 && vka_tex_id_is_buffer(g_wk.r[5][i].tid) : vka_tbuf_pending(g_wk.r[5][i].tid, g_wk.r[5][i].dim))) {
          if (rc) vka_tbuf_refresh_force(g_wk.r[5][i].tid, g_wk.r[5][i].dim, g_cb);
          else vka_tbuf_refresh(g_wk.r[5][i].tid, g_wk.r[5][i].dim, g_cb);   // buffer textures read as images: their copies (vka_tbuf.c; no pass is open)
      } }
    if (jp && !bisect_drop(sh) && !vka_cap_dry()) {
        g_sets_dry = 1; int ok = bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_COMPUTE, &c0, 0, NULL); g_sets_dry = 0;
        if (!ok) { COUNT_SKIP(VKS_BIND); return; }
        if (join_add(jp, sh[5], &lay, p, (uint32_t)dp->x, (uint32_t)dp->y)) {
            outputs_written(); crash_dispatch("compute", sh[5]->key); disp_count(sh[5]->key, dp->caller, (uint64_t)dp->x * (uint64_t)dp->y);
            if (atomic_exchange(&vka_disp_pend, g_cb) == g_cb) g_disp_saved++;
            if (VKA_ENV("DM_VK_SHADER_STATS", 0) > 1) shaders_used(sh);
            g_dispatches++; return;
        }
    }
#if DM_SSBO_DISPATCH_DIAG
    if (g_cs_miss.first > 0) g_cs_miss.first = 0;   // a previous bind failed before its writes completed
#endif
    int crumb_level = vka_crumbs_level();
    int capture_pair = crumb_level >= 5 && !dp->ind && dp->x == 1 && dp->y == 1 && dp->z == 1 &&
                       cs_meta_pair(g_wk.r[5], g_wk.n[5]);
    if (crumb_level >= 5) {
        g_pending_count = 0;
        if (crumb_level >= 6) memset(g_cs_intent, 0, sizeof g_cs_intent);
        g_cs_meta.pair = capture_pair;
        __typeof__(stage_writes) saved = stage_writes;
        g_cs_meta.n = 0;
        g_cs_meta.filter = saved == stage_write_filtered;
        stage_writes = cs_meta_writer;
        int bound = bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_COMPUTE, &c0, 0, NULL);
        stage_writes = saved;
        if (!bound) { COUNT_SKIP(VKS_BIND); return; }
    } else if (!bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_COMPUTE, &c0, 0, NULL)) { COUNT_SKIP(VKS_BIND); return; }
#if DM_SSBO_DISPATCH_DIAG
    if (g_cs_miss.first > 0) cs_storage_report(sh[5]->key, g_wk.r[5], g_wk.n[5]);
#endif
    if (dp->ind && c0.buf) {   // the group counts the GPU wrote, into c0's dispatch words before the dispatch reads them (nvn_mtl.m g_c0_dim_buf); NVN2 reads them at c0 + 4 too
        vka_disp_settle(g_cb);   // (a copy: after the dispatches before it, as before; "Dispatch order")
        VkBufferCopy c[2] = {{io, c0.off + DMSH_C0_DISPATCH, 12}, {io, c0.off + DMSH_C0_DISPATCH_NVN2, 12}};
        vk.vkCmdCopyBuffer(g_cb, ib, c0.buf, d->b.nvn2 ? 2 : 1, c);
        vka_barrier(g_cb);
    }
    // DM_VK_DISPATCH_LOG=1: one line per dispatch (its index in the submission's run of dispatches since the last log reset, key, groups, workgroup, shared memory, flags);
    // DM_VK_DISPATCH_SKIP=<from>[,<to>]: dispatches from..to (default: to the end) are recorded without their vkCmdDispatch, to find the one that writes a wrong picture
    uint64_t vka_frame(void); static unsigned long long nd; static uint64_t fr = ~0ull; static int lg; if (vka_frame() != fr) { fr = vka_frame(); lg = (int)VKA_ENV("DM_VK_DISPATCH_LOG", 0); nd = 0; }
    unsigned long long di = nd++; static live_str lsk; const char *sk = live_get(&lsk, "DM_VK_DISPATCH_SKIP"); int skip = 0;
    if (sk && *sk) { char *e; unsigned long long a = strtoull(sk, &e, 10), b = *e == ',' ? strtoull(e + 1, NULL, 10) : ~0ull; skip = di >= a && di <= b; }
    if (!skip && VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(sh[5]->key)) skip = 1;
    if (!skip && (bisect_drop(sh) || vka_cap_dry())) skip = 1;
    // DM_VK_DISPATCH_SKIP_KEY=<hex key>[,…]: the dispatches of those compute shaders are recorded without their vkCmdDispatch (by shader instead of by index)
    static live_str lsks; const char *sks = live_get(&lsks, "DM_VK_DISPATCH_SKIP_KEY");
    for (const char *p = sks; !skip && p && *p;) { char *e; unsigned long long k = strtoull(p, &e, 16); if (e == p) break; skip = k == sh[5]->key; p = *e == ',' ? e + 1 : e; }
    if (lg) VLOG("dispatch %llu: %016llx groups %d,%d,%d%s local %u,%u,%u shared %u flags %#x%s", di, (unsigned long long)sh[5]->key, dp->x, dp->y, dp->z, dp->ind ? " (indirect)" : "",
                 sh[5]->e->local[0], sh[5]->e->local[1], sh[5]->e->local[2], sh[5]->e->shared, sh[5]->e->flags, skip ? " SKIPPED" : "");
    if (lg > 1) {   // =2: the barrier before it and all it binds: u uniform, r / w storage read / written, t / i / s texture, image, other (its ID; a buffer texture's memory), * raw memory or a pool
        char o[3000]; size_t u = 0; const vka_res *r = g_wk.r[5]; o[0] = 0;
        for (int i = 0; i < g_wk.n[5] && u < sizeof o - 80; i++) {
            uint64_t a = r[i].addr; uint32_t el; int fm, rw = (r[i].flags & DMSH_VK_BF_RW) != 0;
            if (r[i].what == VKA_R_BUF) u += (size_t)snprintf(o + u, sizeof o - u, " %c%d:%llx+%llx", rw ? 'w' : r[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? 'u' : 'r', r[i].binding, (unsigned long long)a, (unsigned long long)r[i].size);
            else if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid) {
                if (!vka_tex_id_is_buffer(r[i].tid) || !vka_tex_id_buffer(r[i].tid, &a, &el, &fm)) { a = 0; el = 0; }
                u += (size_t)snprintf(o + u, sizeof o - u, " %c%s%d:%d@%llx+%x", r[i].what == VKA_R_IMG ? 'i' : 't', rw ? "w" : "", r[i].binding, r[i].tid, (unsigned long long)a, el);
            } else u += (size_t)snprintf(o + u, sizeof o - u, " s%d:%d", r[i].binding, (int)r[i].what);
        }
        VLOG("dispatch %llu binds: %s%s args %llx%s%s", di, vka_gbar_before() ? "barrier" : "no barrier", g_wk.pool[5] ? " *" : "", (unsigned long long)dp->ind, o, u >= sizeof o - 80 ? " +more" : "");
    }
    if (skip) { vka_barrier(g_cb); g_dispatches++; return; }
    if (vka_gp_active) vka_gp_note('c', sh[5]->key, 0, dp->ind ? 0 : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0));
    vka_rw_pre(g_cb);   // DM_VK_RANGE_WATCH
    int detailed_crumb = crumb_level >= 3;
    if (detailed_crumb) {
        vka_dispatch_note note = {{(uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z}, (uint32_t)args, sb, 0, 0, 0, 0};
        if (capture_pair) g_cs_meta.live = 1;
        vka_dispatch_crumb(g_cb, sh[5]->key, ib, io, note, g_w.w, g_w.n, g_sink.buf, g_sink.off);
        if (capture_pair) g_cs_meta.live = 0;
    } else vka_crumb(g_cb, CR_DISPATCH, sh[5]->key);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    int first = VKA_ENV("DM_VK_FIRST_GROUP", 0) && vka_shader_first_group(sh[5]) && !sb;
    if (first) {   // (an indirect dispatch's group count is only known on the GPU: it runs whole)
        static uint64_t split, whole; uint64_t n = dp->ind ? ++whole : ++split;
        if (!(n & (n - 1))) VLOGQ(draw, "first workgroup: %llu dispatches ran it before the others, %llu indirect ones could not (now %016llx; DM_VK_FIRST_GROUP)", (unsigned long long)split, (unsigned long long)whole, (unsigned long long)sh[5]->key);
    }
    if (dp->ind) vk.vkCmdDispatchIndirect(g_cb, ib, io);
    else if (dp->x > 0 && dp->y > 0 && dp->z > 0) {
        if (sb && (uint64_t)dp->x * dp->y * dp->z > ns) spill_dispatch((uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z, ns);
        else if (first && (dp->x > 1 || dp->y > 1 || dp->z > 1)) first_group_dispatch((uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z);
        else vk.vkCmdDispatch(g_cb, (uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z);
    }
    if (detailed_crumb) vka_crumb(g_cb, CR_DISPATCH_END, sh[5]->key);
    if (vka_gp_split()) vka_gp_mark(g_cb, "dispatch", 0);   // DM_VK_GPUPROF_SPLIT: a step of its own, so "by compute shader" has each program's time
    if (dp->ind || (dp->x > 0 && dp->y > 0 && dp->z > 0)) { vka_n_jobs++; outputs_written(); }
    if (dp->ind || (dp->x > 0 && dp->y > 0 && dp->z > 0)) crash_dispatch("compute", sh[5]->key);
    disp_count(sh[5]->key, dp->caller, dp->ind ? 0 : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0));
    if (sb || vka_nan_on() || VKA_ENV("DM_VK_DISPATCH_ORDER", 0)) vka_barrier(g_cb);   // (a spill: frees the shared memory spill buffer for the next dispatch)
    else {   // "Dispatch order": recorded before the next GPU work that is not a dispatch, unless a barrier comes first
        VkCommandBuffer was = atomic_exchange(&vka_disp_pend, g_cb);
        if (was == g_cb) g_disp_saved++;   // the one the dispatch before this one left: never recorded
    }
    vka_rw_point(g_cb, 'd', sh[5]->key, 0, 0);
    if (vka_nan_on()) {   // DM_VK_NANSCAN: the storage images this dispatch wrote
        vka_img *ims[32]; int m = 0;
        for (int i = 0; i < g_wk.n[5] && m < 32; i++) if (g_wk.r[5][i].what == VKA_R_IMG && g_wk.r[5][i].tid) ims[m++] = vka_tex_id_img(g_wk.r[5][i].tid, g_cb);
        vka_nan_dispatch(g_cb, sh[5]->key, ims, m);
    }
    if (VKA_ENV("DM_VK_SHADER_STATS", 0) > 1) shaders_used(sh);
    g_dispatches++;
}
void vka_draw_stats(uint64_t *draws, uint64_t *skipped, uint64_t *dispatches, uint64_t *pipelines) {
    if (draws) *draws = g_draws; if (skipped) *skipped = g_skipped; if (dispatches) *dispatches = g_dispatches; if (pipelines) *pipelines = 0;
}
// The device-caused skips by cause, the draws and dispatches that ran and every other skip (vka_skipwarn.h), for the skipped-work warning (vka_exec.c mtl_set_frame)
void vka_draw_skips(uint64_t dev[VKS_N], uint64_t *work, uint64_t *other) {
    uint64_t t = 0; for (int i = 0; i < VKS_N; i++) { dev[i] = g_skip_dev[i]; t += dev[i]; }
    *work = g_draws + g_dispatches; *other = g_skipped > t ? g_skipped - t : 0;
}
#endif
