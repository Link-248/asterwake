// Pipeline key and the dynamic state set after binding.
#if defined(__ANDROID__)
#include "vka_draw_ctx.h"
#include "vka_draw_rules.h"
#include "vka_draw_clip.h"
#include "vka_draw_samples.h"

struct draw_dynamic_state DY;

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

static int draw_raster_key(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    VkPrimitiveTopology topo = x->topo;
    vka_gkey *k = &x->k;
    k->ncolor = (uint8_t)R.ncolor; k->samples = (uint8_t)R.samples; k->dfmt = R.df; k->sfmt = R.sf;
    tex_masks(sh, k->tex_u, k->tex_s);
    if (g_fs_sub) { int rg = vka_shader_tex_range(g_fs_sub);   // a texture retype starts from the library's module, not the moved inputs: not drawn (the colour draw then tests LEQUAL)
                    if (rg >= 0 && rg < 5 && (k->tex_u[rg] | k->tex_s[rg])) { VRED_ONCE("mesh_prepass_cut: the prepass's pixel shader %016llx reads integer textures: its depth not drawn", (unsigned long long)g_fs_sub->key); return 0; } }
    if (!mesh) key_topology(k, topo, d);   // (a mesh pipeline's topology stays 0)
    if (sh[2] && sh[2]->gs_in == 4) k->topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    if (sh[2] && sh[2]->gs_in == 6) k->topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    k->poly_mode = (uint8_t)(d->poly.mode == NVN_POLYGON_MODE_LINE && V.fill_lines ? VK_POLYGON_MODE_LINE : d->poly.mode == NVN_POLYGON_MODE_POINT && V.fill_lines ? VK_POLYGON_MODE_POINT : VK_POLYGON_MODE_FILL);
    x->mask_state = draw_sample_key(k, d, V.discard_rect, V.depth_clamp, V.sample_shading, V.sample_mask_dyn);
    if (d->color.logic_op != NVN_LOGIC_OP_COPY && V.logic_op) { k->logic_en = 1; k->logic_op = (uint8_t)d->color.logic_op; }
    k->gl_depth = !vka_depth_zero(); k->vp_swz = vp_swizzle(d);
    return 1;
}

static void draw_pixel_key(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    vka_gkey *k = &x->k;
    const vka_shader *fs = x->fs = d->rast_discard ? NULL : sh[1];
    // The pixel shader's module (platform/android/SHADERS.md "Variants"): MOD_UINT_MIXED when the UINT ones are exactly the bound targets of its uint_mask, else
    // MOD_UINT when every target it writes is a UINT attachment, MOD_DUAL when target 0 blends with a SRC1 factor; else the base. The alpha test is the base's specialization constant in every variant
    uint32_t umask = R.umask, amask = R.amask;
    int variant = DMSH_VK_MOD_BASE;
    if (fs && !g_fs_sub) {   // (prepass_draw's pixel shader has only its base module, moved inputs; it writes no colour)
        uint32_t fm = fs->e->fout_mask, typed = fs->e->uint_mask;
        // Probe only the selected module. In particular, adv_blend can log a warning.
        variant = draw_variant(fm, umask, amask, typed, 1, 1, 0);
        if (variant == DMSH_VK_MOD_UINT_MIXED && !vka_shlib_module(fs->lib, fs->e, variant))
            variant = draw_variant(fm, umask, amask, typed, 1, 0, 0);
        if (variant == DMSH_VK_MOD_UINT && !vka_shlib_module(fs->lib, fs->e, variant))
            variant = DMSH_VK_MOD_BASE;
        if (variant == DMSH_VK_MOD_BASE && (d->color.blend_en & 1) && V.dual_src && vka_shader_dual(fs)) {
            blend_st b0 = adv_blend(d->blend[0]);
            variant = draw_variant(fm, umask, amask, typed, 0, 0, uses_src1(&b0));
        }
    }
    if (fs && (fs->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) k->alpha_func = (uint8_t)d->color.alpha_func;
    // No library variant for a float output into an integer attachment (the library has MOD_UINT only for outputs made of integer bits or constants): the base module
    // with those outputs retyped as the integer vectors of their bits (VKA_FS_RETYPE, vka_spv_fout_retype), which is what the hardware writes. DM_VK_FOUT_RETYPE=0: not written, as before
    // Only a module that was rewritten is used (one the rewrite refuses falls back to the base module, whose float outputs those targets then do not take: written = 0 below).
    // MOD_UINT_MIXED / MOD_DUAL pipelines keep their variant; a float output there into another integer target stays unwritten (open)
    if (fs && !g_fs_sub && variant == DMSH_VK_MOD_BASE && VKA_ENV("DM_VK_FOUT_RETYPE", 1)) {
        uint32_t fu = 0, fsm = 0;
        for (uint32_t i = 0; i < R.ncolor; i++) if (R.cf[i] && (R.ckind[i] == 1 || R.ckind[i] == 2) && (fs->e->fout_mask >> i & 1) && (fs->e->fout_types >> (2 * i) & 3) == DMSH_VK_TYPE_FLOAT) { if (R.ckind[i] == 1) fu |= 1u << i; else fsm |= 1u << i; }
        if ((fu | fsm) && vka_shader_fout_retyped((vka_shader *)fs, fu, fsm)) variant = VKA_FS_RETYPE;
    }
    k->fs_variant = (uint8_t)variant; k->gs_fx = g_claim_words != 0;
}

static void draw_colours(draw_ctx *x) {
    vka_dstate *d = x->d;
    const vka_shader *fs = x->fs;
    vka_gkey *k = &x->k;
    int variant = k->fs_variant;
    int src1_used = 0;
    for (uint32_t i = 0; i < R.ncolor; i++) {
        k->cfmt[i] = R.cf[i];
        if (!R.cf[i]) continue;
        draw_output out = draw_target(fs, variant, i, R.ckind[i], d->chmask.mask, d->color.blend_en);
        if (out.mismatch) {
            int out_cls = out.out_cls, att_cls = out.att_cls;
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("fragment shader %016llx writes a %s output to a %s target %u: that target is not written", (unsigned long long)fs->key,
                                                                       out_cls == 0 ? "float" : out_cls == 1 ? "sint" : "uint", att_cls == 0 ? "float" : att_cls == 1 ? "sint" : "uint", i);
        }
        k->att[i].mask = out.mask;
        if (out.blend) {
            blend_st b = adv_blend(d->blend[i]);
            src1_used |= draw_zero_src1(variant, &b);
            k->att[i] = (typeof(k->att[i])){1, (uint8_t)bfac(b.src_rgb), (uint8_t)bfac(b.dst_rgb), (uint8_t)bop(b.eq_rgb), (uint8_t)bfac(b.src_a), (uint8_t)bfac(b.dst_a), (uint8_t)bop(b.eq_a), (uint8_t)(k->att[i].mask & adv_mask(&b))};
        }
    }
    if (src1_used) {
        VRED_ONCE("a SRC1 blend factor with a pixel shader that does not write exactly float colours 0 and 1, or no dualSrcBlend: the second source reads as zero (DM_NVN_DUAL_WANT=<file> lists every such shader)");
        dual_want_note(fs->key);
    }
}

static int draw_key(draw_ctx *x) {
    if (!draw_raster_key(x)) return 0;
    draw_pixel_key(x);
    draw_colours(x);
    PT(3);
#if !defined(DM_VK_GEOM_TRIAL) || !DM_VK_GEOM_TRIAL
    if (!x->mesh) draw_static_inputs(x);
#endif
    return 1;
}

int draw_pipeline(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_scissor *sc = x->sc;
    int has_sc = x->has_sc;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int mesh = x->mesh;
    vka_shader **sh = x->sh;
    if (!draw_key(x)) return 0;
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
    int later = VKA_ENV("DM_VK_DRAW_LATER", 1) >= 2 && !vka_pso_redrawn && !mesh && !g_lt_run && later_can(d, has_rt, x->dw0, x->di0) && later_kept_pass(rt) && later_depth_ok(d, rt) && !later_writes(sh) && !vka_oq_counting();   // a new pipeline for a picture the game keeps: the draw comes later, the game goes on (not where its samples are counted: the count is read once)
    if (later) vka_pso_defer = 1;
    VkPipeline p = x->p = vka_gfx_pipeline(sh, &x->lay, &x->k);
    if (later) {
        vka_pso_defer = 0;
        if (!p && vka_pso_wait) {
            if (later_take(d, rt, sc, has_sc, x->dw0, x->di0)) { DRAW_COUNT_SKIP(VKS_COMPILING); return 0; }
            DRAW_SKIP("a draw into a kept picture could not be made up later: left out");
        }
    }
    if (!p && vka_pso_wait && g_lt_run) { g_lt_wait = 1; return 0; }
    if (vka_hung()) return 0;   // another thread can report loss during a frame-path compile
    if (!p && R.grid_slots) grid_draw_note(d, sh, &x->k, dw, di, 0, vka_pso_wait ? "async_skip" : "pipeline_refused");
    if (!p) { DRAW_NO_PIPELINE(vka_pso_wait); return 0; }   // the driver refused it (logged when it was made); one still being made in the background is not the driver's (vka_skipwarn.h)
    return 1;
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

static __attribute__((noinline)) void draw_extra_viewports(const vka_dstate *d) {
    VkViewport vx[15]; VkRect2D sx[15];
    for (int i = 1; i < 16; i++) {
        vx[i - 1] = draw_viewport_i(d, R.full_w << R.half, R.full_h << R.half, i);
        if (R.half) { VkViewport *q = &vx[i - 1]; q->x /= 2; q->y /= 2; q->width /= 2; q->height /= 2; }
        draw_scissor(d->scx_mask >> i & 1 && !d->rast_discard ? &d->scx[i] : NULL, R.area, R.half, &sx[i - 1]);
    }
    vk.vkCmdSetViewport(g_draw_cb, 1, 15, vx); vk.vkCmdSetScissor(g_draw_cb, 1, 15, sx);
}

static void draw_viewports(draw_ctx *x) {
    vka_dstate *d = x->d;
    const vka_shader *last_vp = x->last_vp;
    // Viewport and scissor (draw_viewport). A shader that picks one has the other fifteen set at each of its draws (ponytail: not filtered, few draws do)
    if (last_vp->multi_vp == 1) draw_extra_viewports(d);
    VkViewport vp = draw_viewport(d, R.full_w << R.half, R.full_h << R.half);
    if (R.half) { vp.x /= 2; vp.y /= 2; vp.width /= 2; vp.height /= 2; }
    DY_SET(vp, vp, vk.vkCmdSetViewport(g_draw_cb, 0, 1, &vp));
}

static int draw_scissors(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    memu_ent *memu_e = x->memu_e;
    int capture = x->capture;
    const p_scissor *sc = x->sc;
    int has_sc = x->has_sc;
    const vka_shader *last_vp = x->last_vp;
    VkRect2D scr = R.area;
    if (has_sc && !d->rast_discard) {
        if (!draw_scissor(sc, R.area, R.half, &scr)) {
            // Clipping removes samples. Vertex writes and transform feedback must still run.
            if (draw_skip_clipped(mesh, !!memu_e, capture, d->tf_on, sh, last_vp)) {
                if (R.grid_slots) grid_draw_note(d, sh, &x->k, x->dw, x->di, 0, "empty_scissor");
                if (g_rtl_pass && rtl_room()) VLOG("rt log draw %u: fragment %016llx not drawn: empty scissor %d,%d %dx%d", g_rtl_d++, (unsigned long long)(sh[1] ? sh[1]->key : 0), sc->x, sc->y, sc->w, sc->h);
                return 0;
            }
        }
    }
    { int xs = VKA_ENV("DM_VK_XP_SCISSOR", 0);   // experiment (wrong picture): every draw's scissor cut to xs x xs pixels, to split a pass's GPU time into per-pixel and per-draw work
      if (xs > 0) { if (scr.extent.width > (uint32_t)xs) scr.extent.width = (uint32_t)xs; if (scr.extent.height > (uint32_t)xs) scr.extent.height = (uint32_t)xs; } }
    x->part_count = 1;
    if (d->exclusive_on) {
        VkRect2D cut = exclusive_rect(d->exclusive, R.half);
        if (x->k.exclusive) vk.vkCmdSetDiscardRectangleEXT(g_draw_cb, 0, 1, &cut);
        else {
            x->part_count = exclusive_parts(scr, cut, x->parts);
            if (x->part_count == 1 || (!mesh && !memu_e && !capture && !d->tf_on && !x->expand && !d->rast_discard &&
                !sh[2] && !sh[3] && !sh[4] && !x->lighting.info.buffer && exclusive_read_only(sh[0]) && (!sh[1] || exclusive_read_only(sh[1]))))
                scr = x->parts[0];
            else {
                x->part_count = 1;
                VRED_ONCE("interior exclusive scissor with extra stages or possible side effects needs VK_EXT_discard_rectangles");
            }
        }
    }
    DY_SET(sc, scr, vk.vkCmdSetScissor(g_draw_cb, 0, 1, &scr));
    x->scr = scr;
    return 1;
}

static void draw_depth_stencil(draw_ctx *x) {
    vka_dstate *d = x->d;
    int mesh = x->mesh;
    VkPrimitiveTopology topo = x->topo;
    int eq_relax = x->eq_relax;
    // Rasterizer and depth / stencil
    DY_SET1(cull, (uint32_t)(d->poly.cull == NVN_FACE_FRONT ? VK_CULL_MODE_FRONT_BIT : d->poly.cull == NVN_FACE_BACK ? VK_CULL_MODE_BACK_BIT : d->poly.cull == NVN_FACE_FRONT_AND_BACK ? VK_CULL_MODE_FRONT_AND_BACK : VK_CULL_MODE_NONE), vk.vkCmdSetCullMode(g_draw_cb, DY.cull));
    DY_SET1(ff, (uint32_t)((d->poly.front == NVN_FRONT_FACE_CCW) != vka_queue_origin_ll() ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE), vk.vkCmdSetFrontFace(g_draw_cb, DY.ff));
    // A mesh pipeline has no input assembly: the topology and primitive restart are not set for it, and set again at the next draw that has them (its pipeline bind may
    // have left them undefined)
    if (mesh) DY.topo = DY.pr = ~0u;
    else DY_SET1(topo, (uint32_t)(topo), vk.vkCmdSetPrimitiveTopology(g_draw_cb, DY.topo));
    int hd = x->hd = R.df != VK_FORMAT_UNDEFINED, hs = R.sf != VK_FORMAT_UNDEFINED;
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
}

static void draw_logs(draw_ctx *x) {
    int mesh = x->mesh;
    vka_shader **sh = x->sh;
    if (g_rtl_pass && rtl_room()) draw_log_targets(x);   // DM_VK_RT_LOG
    if (x->hd) {   // DM_VK_PARTLOG / DM_VK_ZLOG: the draw's depth state (vka_rp_zstats)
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
}

int draw_dynamic(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    draw_viewports(x);
    if (!draw_scissors(x)) return 0;
    draw_depth_stencil(x);
    // DM_VK_XP_DISCARD=k (live, 0 = off; an experiment with a wrong picture): rasterizer discard for the draws of one kind, to split the GPU time of a depth prepass
    // and of its colour pass into what stays (the vertex work up to the binning pass, a mesh draw's compute) and what goes (rasterization, the tile passes, the
    // pixel shaders). Bit 0: the colour draws (depth test EQUAL, no depth write); bit 1: the prepass draws (LESS or LEQUAL with depth write).
    // Bit 2: a draw whose vertex shader reads raw global memory (the pool table is among its bindings) is not drawn at all, so its vertex work goes too.
    // DM_VK_XP_DISCARD_W=w: only in passes whose target is w pixels wide (0: any)
    int xrd = 0, xd = VKA_ENV("DM_VK_XP_DISCARD", 0), xw = xd ? VKA_ENV("DM_VK_XP_DISCARD_W", 0) : 0;
    if (xd && (!xw || R.full_w == (uint32_t)xw)) {
        if (DY.dt) xrd = ((xd & 1) && !DY.dw && d->ds.df == NVN_DEPTH_FUNC_EQUAL) || ((xd & 2) && DY.dw && (DY.dc == VK_COMPARE_OP_LESS || DY.dc == VK_COMPARE_OP_LESS_OR_EQUAL));
        if ((xd & 4) && sh[0] && sh[0]->e) for (unsigned i = 0; i < sh[0]->e->bind_count; i++) if (sh[0]->b[i].kind == DMSH_VK_KIND_GMEM_MAP) return 0;
    }
    // Keep pre-rasterization writes without treating untouched attachments as drawn. (A shader that picks its viewport can still draw through the other scissors.)
    DY_SET1(rd, (uint32_t)(draw_discard(d->rast_discard, xrd, x->culled, x->last_vp, x->scr)), vk.vkCmdSetRasterizerDiscardEnable(g_draw_cb, DY.rd));
    DY_SET(bc, d->blend_color, vk.vkCmdSetBlendConstants(g_draw_cb, d->blend_color));
    DY_SET(line_width, d->line_width, vk.vkCmdSetLineWidth(g_draw_cb, d->line_width));
    if (V.shading_rate || d->shading.pal.on) {
        unsigned c = d->vp_many || !V.shading_rate ? 0 : nvn_coarse_rate(&d->shading);   // (one rate for the whole draw, and each viewport has its own palette)
        if (!c && V.shading_rate) c = coarse_surface((vka_shader *)sh[1], d);
        if (d->shading.pal.on) coarse_told(&d->shading, c);
        if (V.shading_rate) DY_SET1(coarse, c, set_coarse(c));
    }
    int restart = x->cuts;
    int indexed_capture = x->capture && x->di;   // restart in a capture list was resolved during preparation
    if (indexed_capture || x->compact_list) restart = 0;
#if !defined(DM_VK_GEOM_TRIAL) || !DM_VK_GEOM_TRIAL
    if (restart && !x->expand && (x->di->itype != 0 || V.idx8 || x->ind)) { uint32_t all = x->di->itype == 0 ? 0xff : x->di->itype == 1 ? 0xffff : 0xffffffffu; if (d->restart.index != all) VRED_ONCE("primitive restart index %#x is not the all-ones index Vulkan restarts at", d->restart.index); }
#endif
    if (!x->mesh) DY_SET1(pr, (uint32_t)(restart && !x->expand), vk.vkCmdSetPrimitiveRestartEnable(g_draw_cb, DY.pr));
    DY.valid = 1;
    x->restart = restart; x->indexed_capture = indexed_capture;
    draw_logs(x);
    return 1;
}
#endif
