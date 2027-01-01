// The draw records, their shaders, primitive assembly and indirect arguments.
#if defined(__ANDROID__)
#include "vka_draw_ctx.h"
#include "vka_draw_clip.h"
#include "vka_memu_record.h"
#undef vka_walk
int mesh_skip(uint64_t key) {
    static live_str l; const char *sk = live_get(&l, "DM_VK_MESH_SKIP");
    if (!sk || !*sk) return 0;
    char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key);
    return strstr(sk, hex) != NULL;
}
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
static int tint_fs(uint64_t fs) { static fs_keys l = {.gen = ~0u}; return fs_keys_hit(&l, "DM_VK_TINT_FS", fs); }
void tint_restore(tint_save *t) {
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
int g_sub_drawn;        // prepass_draw's draw got as far as its draw command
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
        vka_draw_run_break(); vka_rp_end();
        if (rd && (++g_rd_runs == 1 || g_rd_runs % 4096 == 0)) VLOG("rasterizer-discard runs in passes of their own: %llu runs, %llu buffer reads at their ends", (unsigned long long)g_rd_runs, (unsigned long long)g_rd_reads);
    }
    if (rd) {
        if (!g_rd_prev) g_rd_nwa = 0;
        for (int r = 0; r < 16 && g_rd_nwa < 16; r++) { uint64_t x = d->b.ssbo[0][r].addr; int have = 0; for (int i = 0; i < g_rd_nwa; i++) have |= g_rd_wa[i] == x; if (x && !have) g_rd_wa[g_rd_nwa++] = x; }
    } else if (g_rd_prev && !R.on && VKA_ENV("DM_VK_RD_TOUCH", 0)) rd_touch();
    g_rd_prev = rd;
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
#endif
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

static int draw_start(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_scissor *sc = x->sc;
    int has_sc = x->has_sc;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    if (!g_draw_cb || vka_hung() || !draws_on() || !statics()) { DRAW_COUNT_AS(1597, VKS_STATE, VKS_N, NULL); return 0; }
    if (g_inst_on && draw_fast_join(x)) {   // DM_VK_INSTANCE: the run's next object, no walk
        if (VKA_ENV("DM_VK_SHADER_STATS", 0) && g_ss_last >= 0) { ss_ent *e = &g_ss[g_ss_last]; e->draws++; e->joined++; e->inst++; e->verts += di->count > 0 ? di->count : 0; ss_tick(); }
        return 0;
    }
    if (!d->inited) vka_dstate_reset(d);
    if (vka_later_n && has_rt && !g_lt_run) {
        if (later_can(d, has_rt, dw, di) && later_depth_ok(d, rt) && later_due(d, rt, dw, di) && later_take(d, rt, sc, has_sc, dw, di)) { DRAW_COUNT_AS(1604, VKS_COMPILING, VKS_N, NULL); return 0; }
        later_settle_rt(rt); if (vka_later_n && later_kept(rt)) later_settle_reads(d, 1);   // drawn now
    }
    x->mdi = dw ? dw->mdi_cnt : di->mdi_cnt; int mdi_i = dw ? dw->mdi_i : di->mdi_i; x->mdi_n = x->mdi_st = 0;
    int mesh_multi = dw && dw->prim == NVN_PRIM_MESH;
    if (x->mdi && mesh_multi && V.memu) x->mdi = 0;   // each record is a draw of its own; the mesh emulation's setup pass empties those past the count
    else if (x->mdi && !mesh_multi && vka_mdi_gpu(di != NULL, dw ? dw->mdi_n : di->mdi_n, dw ? dw->mdi_stride : di->mdi_stride)) {   // made whole at its first record, the count read by the GPU
        if (mdi_i) return 0;   // (vka_exec.c passes the later records over)
        x->mdi_n = dw ? dw->mdi_n : di->mdi_n; x->mdi_st = dw ? dw->mdi_stride : di->mdi_stride;
        static _Atomic int logged; if (!atomic_exchange(&logged, 1)) VLOGQ(draw, "indirect-count multi-draws: each made whole at its first record, its count read by the GPU (vkCmdDraw*IndirectCount; DM_VK_MDI_GPU=0: read on the CPU at replay)");
    } else if (x->mdi) { uint32_t cnt = 0; if (!indirect_count(x->mdi, &cnt) || (uint32_t)mdi_i >= cnt) { vka_rtlog_skip(rt, has_rt, d, "not drawn: past its multi-draw's count as the CPU reads it"); return 0; }   // past the multi-draw's count (read now: a count the GPU writes in this submission is not seen)
               VRED_ONCE("indirect-count multi-draws read their count on the CPU at replay (no drawIndirectCount, a stride it does not take, or DM_VK_MDI_GPU=0)"); }
    vka_draw_words(&d->b, dw, di);
    memset(x->sh, 0, sizeof x->sh);
    PT(0);
    x->mesh = dw && dw->prim == NVN_PRIM_MESH;
    x->memu_e = NULL;
    x->eq_relax = 0;   // mesh_cut can draw EQUAL as LEQUAL
    return 1;
}

static int draw_emulated_stages(draw_ctx *x) {
    vka_shader **sh = x->sh;
    memu_ent *memu_e = x->memu_e = memu_find();
    if (!memu_e) { vka_memu_n_skip++; DRAW_SKIP(1662, "mesh draw through compute that the look-ahead did not prepare: skipped"); }
    if (!memu_e->ok) { DRAW_COUNT_SKIP(1663, VKS_OTHER); g_skip_dev[VKS_SHADER]++; return 0; }   // (logged where its shaders were refused)
    if (MB.guard && !MB.hollow && !memu_draw_ready(MB.setup, memu_e->task, MB.dist, !!memu_e->ts, memu_e->mesh)) {
        VRED_ONCE("Skipped mesh draw with a missing dispatch (setup=%d task=%d dist=%d mesh=%d)", MB.setup, memu_e->task, MB.dist, memu_e->mesh);
        vka_memu_n_skip++; DRAW_COUNT_SKIP(1666, VKS_OTHER); return 0;
    }
    if (MB.hollow) { DRAW_COUNT_SKIP(1668, VKS_OTHER); return 0; }   // (diagnostic: no mesh dispatch wrote its geometry, vka_drawmesh.c)
    if (memu_e->ms != sh[7] || memu_e->ts != sh[6]) {   // the look-ahead's state at this draw was not the replay's: its compute work and vertex shader are another program's
        vka_memu_n_skip++;
        DRAW_SKIP(1671, "mesh draw through compute prepared for mesh %016llx, drawn with mesh %016llx (the look-ahead's state differed): skipped", memu_e->ms ? (unsigned long long)memu_e->ms->key : 0ull, (unsigned long long)sh[7]->key);
    }
    sh[0] = vka_memu_vs_for(memu_e->vs, sh[1]); if (!sh[0]) { DRAW_COUNT_SKIP(1673, VKS_OTHER); return 0; }   // (logged where it was made)
    sh[6] = sh[7] = NULL; x->mesh = 0;
    return 1;
}
// An NVN2 mesh draw (nvnCommandBufferDrawMeshTasks, hle_nvn.c): the task (optional) and mesh shaders of one program, the fragment stage's shader, in a mesh pipeline
// (vka_pso.c pstate_fill) drawn with vkCmdDrawMeshTasksEXT: no vertex input, primitive type or index buffer

static __attribute__((noinline)) int draw_mesh_stages(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_scissor *sc = x->sc;
    int has_sc = x->has_sc;
    const p_draw *dw = x->dw;
    vka_shader **sh = x->sh;
    unsigned bad = 0;
    if (!V.mesh && !V.memu) DRAW_SKIPD(1627, VKS_MESH, "mesh draw (nvnCommandBufferDrawMeshTasks) on a device without VK_EXT_mesh_shader (or DM_VK_MESH=0): skipped");
    // The program whose task and mesh shaders run: the fragment stage's when it has a mesh shader (a program's stages are bound together), else the one bound at the
    // mesh stage bit. Task and mesh come from the same program (a program's task shader feeds its own mesh shader)
    const prog_t *mp = d->bst[7];
    { vka_shader *m = NULL; unsigned b2 = 0; if (d->bst[1] && d->bst[1] != mp && resolve(d->bst[1], 7, &m, &b2) && (m || (b2 & 1u << 7))) mp = d->bst[1]; }
    if (!resolve(mp, 6, &sh[6], &bad) || !resolve(mp, 7, &sh[7], &bad) || !resolve(d->bst[1], 1, &sh[1], &bad)) DRAW_SKIP(1632, "mesh draw skipped: no shader library");
    if (bad) { DRAW_BAD(1633, bad); return 0; }   // a refused or missing shader (logged when it was made; a missing one is not the device's: vka_skipwarn.h)
    if (!sh[7]) DRAW_SKIP_WHY(1634, VKS_UNBOUND, "mesh draw with no mesh shader bound: skipped");
    if (vegetation_cut(d, sh)) return 0;
    // Diagnostics: DM_VK_MESH_LOG=1 logs each (task, mesh, pixel) shader triple once with its first draw's workgroups; DM_VK_MESH_SKIP=<mesh key>,... skips the mesh
    // draws of those mesh shaders (a wrong mesh draw found by taking draws away in a replay)
    if (VKA_ENV("DM_VK_MESH_LOG", 0)) { static uint64_t seen[256][2]; static int ns; uint64_t a = sh[7]->key, b = sh[1] ? sh[1]->key : 0; int k = 0;
        while (k < ns && !(seen[k][0] == a && seen[k][1] == b)) k++;
        if (k == ns && ns < 256) { seen[ns][0] = a; seen[ns++][1] = b;
            VLOG("mesh draw: task %016llx mesh %016llx pixel %016llx, %s %d workgroups%s", sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)a, (unsigned long long)b,
                 dw->ind ? "indirect" : "direct", dw->count, (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM) ? ", per-primitive outputs" : ""); } }
    if (mesh_skip(sh[7]->key)) { DRAW_COUNT_SKIP(1643, VKS_OTHER); return 0; }
    { int c = mesh_cut(d, rt, has_rt, sh[7]->key, dw->ind, sh[1]);   // profile mesh_prepass_cut (a workaround)
      if (c < 0) { prepass_side(d, rt, has_rt, sc, has_sc, dw, sh); DRAW_COUNT_SKIP(1645, VKS_OTHER); return 0; }
      x->eq_relax = c == 1 || (c >= 2 && !prepass_draw(d, rt, has_rt, sc, has_sc, dw, c - 2)); }
    if (g_fs_sub) sh[1] = g_fs_sub;   // prepass_draw's depth: the prepass's pixel shader, its inputs moved for this mesh module
    if (d->bst[6] && d->bst[6] != mp) VRED_ONCE("mesh draw: a program bound at the task stage bit apart from the mesh program; drawn with the mesh program's own task shader, if any");
    // A shared pixel shader has a separate native mesh module. For older libraries without a copy the flags alone cannot tell
    // whether the pixel shader reads the mesh shader's per-primitive outputs.
    if (sh[1] && (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) && !(sh[7]->e->flags & DMSH_VK_F_MESH_PRIM))
        DRAW_SKIP(1652, "mesh draw: pixel shader %016llx reads per-primitive inputs that mesh shader %016llx does not write: skipped", (unsigned long long)sh[1]->key, (unsigned long long)sh[7]->key);
    if (sh[1] && !(sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) && (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM) &&
        (sh[1]->own_mod || !(sh[1]->e->flags & DMSH_VK_F_MESH_SHARED)))
        VRED_ONCE("mesh draw: mesh shader %016llx writes per-primitive outputs and pixel shader %016llx has no per-primitive inputs: any it reads there are undefined", (unsigned long long)sh[7]->key, (unsigned long long)sh[1]->key);
    if (dw->first && !V.memu) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("mesh draw with first workgroup %d (count %d): drawn from 0 (the translated task / mesh shaders read their workgroup index with no base; open)", dw->first, dw->count); }
    if (!dw->ind && dw->count <= 0) return 0;
    if (dw->instances == NVN_MESH_3D_IND && !V.memu) DRAW_SKIPD(1658, VKS_MESH, "indirect mesh draw in three dimensions on a device with VK_EXT_mesh_shader: skipped (its flat count is only made by the emulation's setup pass)");
    if (d->tf_on) VRED_ONCE("transform feedback with a mesh draw: drawn without capture");
    // Through compute the mesh work preceded the pass. Draw the arena with the mesh shader's vertex shader.
    return !V.memu || draw_emulated_stages(x);
}

static int draw_vertex_stages(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_scissor *sc = x->sc;
    int has_sc = x->has_sc;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    vka_shader **sh = x->sh;
    unsigned bad = 0;
    static vka_tf_indices tf_indices;   // prepared and bound on the replay thread
    int want_tf = d->tf_on && d->rast_discard && vka_tf_enabled();
    for (int st = 0; st < 5; st++) if (!(want_tf && st == 1) && !resolve(d->bst[st], st, &sh[st], &bad)) DRAW_SKIP(1678, "draw skipped: no shader library");
    if ((bad & VKA_BAD_MISSING) && vka_layer_on() && later_can(d, has_rt, dw, di) && later_kept(rt) && later_depth_ok(d, rt) && later_take(d, rt, sc, has_sc, dw, di)) { DRAW_COUNT_SKIP(1679, VKS_COMPILING); return 0; }
    if (bad) { DRAW_BAD(1680, bad); return 0; }   // a refused or missing shader (logged when it was made; a missing one is not the device's: vka_skipwarn.h)
    if (!sh[0]) DRAW_SKIP_VERTEX(1681, d->bst[0], d->bst[1]);
    if (sh[1] && (d->bst[0] != d->bst[1] || (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) ||
                  (!sh[2] && !sh[4] && (sh[1]->varyings & ~sh[0]->varyings))))
        vka_layer_pair(d->bst[0], d->bst[1], sh);
    if (sh[1] && (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM)) DRAW_SKIP(1685, "pixel shader %016llx reads per-primitive mesh outputs and is drawn with a vertex shader: skipped", (unsigned long long)sh[1]->key);
    if (want_tf) {
        unsigned over_limit;
        vka_shader *producer = vka_tf_prepare(d, sh, dw, di, &tf_indices, &over_limit);
        if (!producer) {
            if (over_limit) {
                VRED_ONCE("transform feedback: VS %016llx needs %u vertex resources, maxPerStageResources is %u: skipped",
                          (unsigned long long)sh[0]->key, over_limit, V.props.limits.maxPerStageResources);
                DRAW_COUNT_SKIP(1693, VKS_OTHER); return 0;
            }
            {   // 16 lines rather than SKIP's 4, so a second reason shows
                DRAW_COUNT_SKIP(1696, VKS_OTHER); static _Atomic int n_;
                if (atomic_fetch_add(&n_, 1) < 16) VRED("transform feedback capture unavailable for vertex shader %016llx (%s): the draw is skipped", (unsigned long long)sh[0]->key, vka_tf_why());
                return 0;
            }
        }
        sh[vka_nvn_stage(producer->e->stage)] = producer;
        x->tf_indices = &tf_indices;
        x->capture = vka_tf_descriptors(g_w.w, g_w.bi);
        memset(g_w.ad, 0, x->capture * sizeof *g_w.ad);
    } else {
        if (d->rast_discard && d->tf_on) DRAW_SKIP(1705, "transform feedback is off or not on this device: the draw is skipped");
        if (d->tf_on) VRED_ONCE("transform feedback is off or not on this device: the draw is drawn without capture");
    }
    return 1;
}

static int draw_primitive(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    memu_ent *memu_e = x->memu_e;
    int capture = x->capture;
    // DM_VK_DRAW_SKIP_KEY=<pixel shader key>,... (diagnostic): the draws of those pixel shaders are not drawn (their pass still opens and clears), to see a pass's share of the picture
    { static char sk[1024]; static int got; if (!got) { const char *e = getenv("DM_VK_DRAW_SKIP_KEY"); snprintf(sk, sizeof sk, "%s", e ? e : ""); got = 1; }
      if (sk[0] && sh[1]) { char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)sh[1]->key); if (strstr(sk, hex)) { DRAW_COUNT_SKIP(1711, VKS_OTHER); return 0; } } }
    if (!mesh && !memu_e && dead_draw(d, sh, rt, has_rt)) { g_dead_draws++; vka_rtlog_skip(rt, has_rt, d, "not drawn: it changes nothing"); return 0; }
    if (!g_pp_side && !g_lt_run) rd_run(d);   // rasterizer-discard runs (rd_run)
    x->compact_list = 0; x->recut = 0;
    const int cuts = x->cuts = di && d->restart.on && d->restart.index <= index_max(di->itype);
    int prim = x->prim = dw ? dw->prim : di->prim, expand = 0;
    // SetPointSize. The drivers take a missing size as 1, but some keep the size drawn before: 1 is written too once another was asked for
    static int sized; sized |= d->point_size != 1.0f;
    if (sized && prim == NVN_DRAW_PRIMITIVE_POINTS && sh[0] && !sh[2] && !sh[4] && !capture) sh[0] = vka_shader_point_size(sh[0], d->point_size);
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;   // (a mesh pipeline's: every translated mesh shader outputs triangles)
    if (memu_e) topo = memu_e->points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    else if (!mesh) {
        topo = topology(prim, &expand);
        // Restarted loops become independent edges. No reserved index, even for a custom cut with 0xffffffff as a vertex.
        if (expand == 2 && !capture && cuts) topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        if (expand < 0) DRAW_SKIP(1729, "primitive type %d not on Vulkan: the draw is skipped", prim);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (prim == NVN_DRAW_PRIMITIVE_QUAD_STRIP && !capture && !(dw ? dw->ind : di->ind)) {   // (an indirect draw's count is the GPU's: still the plain strip)
            if (dw) { x->even_dw = *dw; x->even_dw.count = quad_strip_count(dw->count); dw = x->dw = &x->even_dw; }
            else if (!cuts) { x->even_di = *di; x->even_di.count = quad_strip_count(di->count); di = x->di = &x->even_di; }
            else if (quad_strip_unpaired(di, d->restart.index)) { expand = 3; topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; }
        }
        if (!capture && !expand && cuts && !index_restart_ok(topo, di->itype, d->restart.index, !!di->ind, &x->compact_list, &x->recut))
            DRAW_SKIPD(1737, VKS_FEATURE, "indexed draw needs unavailable restart support (topology %d, type %d, index %#x)", topo, di->itype, d->restart.index);
#endif
        if (topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST && !patch_draw_ok(d, sh, di != NULL)) { DRAW_COUNT_SKIP(1739, VKS_OTHER); return 0; }
        if (sh[2] && !sh[4] && !capture) {   // the library's geometry modules take triangles: the draw's primitive decides
            static const uint8_t nv[] = {1, 2, 2, 3, 3, 3, 4, 4, 6, 6};   // (by VkPrimitiveTopology)
            vka_shader *g = topo < sizeof nv ? vka_shader_gs_input(sh[2], nv[topo]) : sh[2];
            if (g) sh[2] = g;   // (refused, logged there: drawn as before)
        }
    }
    x->topo = topo;
    x->expand = expand;
    return 1;
}

static int draw_source(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    memu_ent *memu_e = x->memu_e;
    int capture = x->capture;
    VkPrimitiveTopology topo = x->topo;
    int expand = x->expand;
    if (sh[1] && sh[1]->e->stage == DMSH_VK_STAGE_FS && topo >= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && topo <= VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) {   // a pixel shader that reads its triangle's corners
        vka_shader *g = VKA_ENV("DM_VK_CORNERS", 1) ? vka_shader_corner_gs(sh[1]) : NULL;
        if (g && !sh[2] && !sh[4] && !capture && !mesh) sh[2] = g; else if (g) VRED_ONCE("pixel shader %016llx reads its triangle's corners behind a geometry, tessellation or mesh shader of the device: it reads undefined values", (unsigned long long)sh[1]->key);
    }
    int culled = x->culled = draw_cull_faces(d->poly.cull, d->rast_discard, mesh, !!memu_e, sh) && topo_class(topo) == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (culled && draw_skip_culled(d->tf_on, capture, sh[0])) {
        vka_rtlog_skip(rt, has_rt, d, "not drawn: both faces culled");
        return 0;
    }
    uint64_t ind = x->ind = memu_e ? 0 : dw ? dw->ind : di->ind;
    // A geometry shader that writes memory makes those writes in the run that claims its primitive (vka_spv_gs_claim): a zeroed word per primitive at VKA_GS_CLAIM_BINDING.
    // Primitive IDs restart with each instance and an indirect draw's count is the GPU's, so those draws take the shader as it is (each run writing)
    g_claim_words = 0;
    if (sh[2] && sh[2]->gs_fx > 0) {
        int inst_n = dw ? dw->instances : di->instances;
        if (!ind && inst_n <= 1) { int32_t c = dw ? dw->count : di->count; g_claim_words = c > 0 ? (uint32_t)c : 1; }
        else VRED_ONCE("geometry shader %016llx writes memory in an %s draw: drawn without the claim, its writes repeated by the device's runs of each primitive", (unsigned long long)sh[2]->key, ind ? "indirect" : "instanced");
    }
    if (expand && ind && !(expand == 1 && dw && !dw->mdi_cnt && vka_qdx_args(ind, NULL, NULL)))
        DRAW_SKIP(1767, "an indirect draw of %s is not on Vulkan yet: skipped", expand == 1 ? (di ? "indexed quads" : dw->mdi_cnt ? "multi-draw quads" : "quads (conversion unavailable)") : "a line loop");
    if (!mesh && sh[1] && skip_fs(sh[1]->key)) { DRAW_COUNT_SKIP(1768, VKS_OTHER); return 0; }
    if (sh[1] && tint_fs(sh[1]->key)) tint_apply(&x->tint, d);
    if (bisect_drop(sh) || vka_cap_dry()) { DRAW_COUNT_SKIP(1771, VKS_OTHER); return 0; }   // (a dry capture: nothing more goes to the GPU, vka_capture.c)
    x->mdi_step = x->mdi_n && ind && !mesh ? mdi_prepare(ind, x->mdi, x->mdi_n, x->mdi_st, di ? 20 : 16, &x->src) : 0;
    if (ind && !x->mdi_n && !mesh && !expand) {
        uint32_t bytes = di ? 20 : 16;
        // Preserve the old per-record CPU count fallback. Only single draws gather.
        int ok = x->mdi ? vka_indirect_range(ind, bytes, &x->src.args, &x->src.off) && !(x->src.off & 3)
                     : single_indirect(ind, bytes, &x->src.args, &x->src.off);
        if (!ok) x->src.args = VK_NULL_HANDLE;
    }
    if (!mesh && VKA_ENV("DM_VK_SHADER_STATS", 0)) {
        int slot = ss_slot(sh[0]->key, sh[1] ? sh[1]->key : 1, sh[2] ? sh[2]->key : 0); g_ss_last = slot;
        if (slot >= 0) { ss_ent *e = &g_ss[slot]; int32_t c = dw ? dw->count : di->count; int inst = dw ? dw->instances : di->instances; if (inst < 1) inst = 1;
                         e->draws++; e->inst += inst; if (ind) e->ind++; else e->verts += (double)(c > 0 ? c : 0) * inst; }
        ss_tick();
    }
    return 1;
}

int draw_prepare(draw_ctx *x) {
    if (!draw_start(x)) return 0;
    if (!(x->mesh ? draw_mesh_stages(x) : draw_vertex_stages(x))) return 0;
    return draw_primitive(x) && draw_source(x);
}
#endif
