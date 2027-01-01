// The binding walk, image preparation, pass hazards and opening the render pass.
#if defined(__ANDROID__)
#include "vka_draw_ctx.h"
#include "vka_draw_clip.h"
#include "vka_draw_rules.h"

static int draw_layout(draw_ctx *x) {
    vka_shader **sh = x->sh;
    const p_draw_idx *di = x->di;
    PT(1);
    // The last draw's shaders' layout (layouts live as long as the device): the layout table's lock and hash a draw
    static vka_shader *lsh[VKA_NSTAGE]; static vka_layout llay; static int lok;
    if (lok && !memcmp(lsh, sh, sizeof lsh)) x->lay = llay;
    else {
        lok = 0;
        if (!vka_layout_of(sh, 0, &x->lay)) {
            if (x->lay.refused) { DRAW_COUNT_SKIP(VKS_REFUSED); g_skip_dev[VKS_SHADER]++; return 0; }
            DRAW_SKIP("draw skipped: no pipeline layout");
        }
        memcpy(lsh, sh, sizeof lsh); llay = x->lay; lok = 1;
    }
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    x->gathered_index = (vka_span){0};
    if (di && !x->capture && !x->expand && (di->itype != 0 || V.idx8) &&
        (!x->ind || (x->mdi_n ? x->mdi_step != 0 : !!x->src.args)))
        index_gather(di, !!x->ind, &x->index_epoch, &x->gathered_index);
    // Read before descriptors register this draw's own possible storage writes.
    // Passes that already ended may have recorded transfers still pending on the GPU.
    // The copy stays right when a pool is mapped or freed before the draw is recorded: a game
    // leaves the indices of a queued draw alone. Its loading threads map pools all the time, and
    // a draw left out for that is lost for good in a picture made once (t_vk_nvn loadprims).
    if (di && !x->ind && !x->capture && !x->mesh && di->count > 0 &&
        (x->expand || (di->itype == 0 && !V.idx8))) {
        x->prepared_indices = read_indices(di->ibuf, di->itype, (uint32_t)di->count);
        if (!x->prepared_indices) DRAW_SKIP("indices at %#llx are unreadable or have an unresolved write", (unsigned long long)di->ibuf);
    }
#endif
    PT(2);
    return 1;
}

int draw_images(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    int mesh = x->mesh;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    if (!draw_layout(x)) return 0;
    // Images first used by this draw are made (cleared or uploaded) outside the render pass, then the pass opens over the bound targets
    walk_all(d, sh); tex_keep_check(sh);
    {   // DM_VK_BIND_LOG: a draw whose vertex or pixel shader is one of those keys logs its stages' bindings too, as a dispatch does (the first 12 draws in all)
        static _Atomic int nb; int hit = bind_log_hit(sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0);
        if (hit && atomic_fetch_add(&nb, 1) < 12)
            for (int st = 0; st < VKA_NSTAGE; st++) if (sh[st]) for (int i = 0; i < g_wk.n[st]; i++) { const vka_res *res = &g_wk.r[st][i]; char why[320] = "";
                if ((res->what == VKA_R_TEX || res->what == VKA_R_IMG) && res->tid) vka_tex_id_desc(res->tid, why, sizeof why);
                VLOG("bindings of draw %016llx stage %d: binding %u elem %u what %u desc %u dim %#x flags %#x tid %d sid %d addr %#llx size %#llx %s", (unsigned long long)sh[st]->key, st,
                     res->binding, res->elem, res->what, res->desc, res->dim, res->flags, res->tid, res->sid, (unsigned long long)res->addr, (unsigned long long)res->size, why); }
    }
    if (make_images(d, sh, 1)) {
        int group = VKA_ENV("DM_VK_AHEAD_GROUP", 1) && ahead_images(sh);
        vka_rp_end(); make_images(d, sh, 0); tex_keep_check(sh);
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
        int action = draw_depth(ds, dw_, R.dread, R.rt_cont, R.bar_pending != 0, VKA_ENV("DM_VK_DREAD_KEEP", 1));
        if (action == DRAW_SAMPLE) { g_pw[PW_DSAMPLE]++; vka_rp_end(); }
        else if (action == DRAW_WRITE) { g_pw[PW_DWRITE]++; vka_rp_end(); }
        else { if (action == DRAW_KEPT) g_pw[PW_DKEPT]++; if (ds) R.dread = 1; }
    }
    return 1;
}

// The first draw of each sample count and outcome that has sample positions of its own: which pass it is and whether the driver takes them
static void own_pos_note(const uint8_t *pos, const char *what, int outcome) {
    static _Atomic uint32_t seen; uint32_t bit = (R.samples & 15) << (8 * outcome);   // (1, 2, 4 or 8 samples: four bits an outcome)
    if ((atomic_load_explicit(&seen, memory_order_relaxed) & bit) || (atomic_fetch_or(&seen, bit) & bit)) return;
    char t[NVN_SAMPLE_POS * 8 + 1] = ""; size_t n = 0;
    for (uint32_t i = 0; i < R.samples && i < NVN_SAMPLE_POS; i++) n += snprintf(t + n, sizeof t - n, " %d,%d", pos[i] & 15, pos[i] >> 4);
    VLOG("a draw's own sample positions, %u samples, target %ux%u%s, positions in 16ths of a pixel%s: %s", (unsigned)R.samples, R.full_w, R.full_h, R.df || R.sf ? " with a depth buffer" : "", t, what);
}

int draw_open_pass(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_set_rt *rt = x->rt;
    int has_rt = x->has_rt;
    const p_scissor *sc = x->sc;
    int has_sc = x->has_sc;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    int capture = x->capture;
    // The last stage before the rasterizer. When it picks a viewport the pass covers every scissor, not only the first (its module is read at its first pipeline, or here
    // for a game that sets more than one)
    const vka_shader *last_vp = x->last_vp = draw_last_stage(mesh, sh);
    d->vp_many = last_vp->multi_vp == 1 || ((d->scx_mask | (d->vp_mask & ~1u)) && vka_shader_multi_vp((vka_shader *)last_vp));
    uint64_t passes = vka_n_rp; int pass = rp_begin(rt, has_rt && !capture, sc, has_sc, d, capture, sh);
    if (vka_n_rp != passes) tex_keep_check(sh);
    if (!pass) { DRAW_COUNT_SKIP(VKS_PASS); return 0; }
    if (pass < 0) return 0;
    if (x->mdi_step && x->src.ind) R.mdi = x->src;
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
    return 1;
}
#endif
