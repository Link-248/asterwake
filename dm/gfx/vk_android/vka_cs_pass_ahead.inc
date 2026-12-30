// Interleaved compute-ahead for open render passes (DM_VK_CS_PASS_AHEAD=1, live).
// Games often interleave small independent compute dispatches (e.g. 1-workgroup VFX/particle updates)
// between draws of the same MRT render pass. Without hoisting, each dispatch ends the pass, flushing all
// GMEM attachments to DRAM, and the next draw reopens the pass with LOAD_OP_LOAD (reloading attachments,
// restarting binning, and invalidating LRZ).
//
// Before opening a render pass on the first draw, cspa_before_draw() runs a fast pre-scan (up to 512 ops
// in the current flat command list, bailing cleanly on OP_CALL / RT change / unsupported ops). Only when
// at least one interleaved OP_DISPATCH is found does it copy the draw state and run strict hazard analysis:
//   - Any draw before a dispatch that writes memory (SSBO RW/atomic, storage image, gmem, GS claim, TF,
//     rast_discard, mesh, bindless, indirect indexed) stops scanning immediately.
//   - All earlier draws' read memory ranges (VBs, IB, indirect args, UBOs, SSBOs, buffer textures) and
//     sampled images are tracked, along with every mid-pass OP_UPDATE_UB written range.
//   - A dispatch is hoisted ONLY if it is direct, has no spill/first_group/NDVE/NDSR/bindless/gmem,
//     does NOT read/write/alias any pass attachment or pending folded clear, does NOT read/write any
//     mid-pass OP_UPDATE_UB range, does NOT write any range/image read by earlier draws (or sparse-aliased),
//     and has at least one draw of the same pass AFTER it.
// Hoisted dispatches (up to 16 per pass) execute with their exact saved vka_dstate snapshot BEFORE rp_begin()
// (preserving folded clears on the upcoming pass's attachments), followed by ONE compute-to-gfx barrier.
// Their exact command-record pointers are stored in g_cspa_skip[] and skipped when exec() reaches them
// inside the open pass, keeping the render pass unbroken.
#ifndef VKA_CS_PASS_AHEAD_INC
#define VKA_CS_PASS_AHEAD_INC

static const uint8_t *g_cspa_skip[VKA_CSPA_MAX_HOIST];
static int g_cspa_nskip;
static vka_dstate g_cspa_st;
static vka_dstate g_cspa_snap[VKA_CSPA_MAX_HOIST];
static uint64_t g_cspa_hoisted, g_cspa_passes;

static void cspa_reset(void) { g_cspa_nskip = 0; }

// Consume a hoisted dispatch pointer when exec() reaches it inside the pass.
static inline int cspa_take_skip(const uint8_t *p) {
    if (!g_cspa_nskip) return 0;
    for (int i = 0; i < g_cspa_nskip; i++) {
        if (g_cspa_skip[i] == p) {
            for (int j = i + 1; j < g_cspa_nskip; j++) g_cspa_skip[j - 1] = g_cspa_skip[j];
            g_cspa_nskip--;
            return 1;
        }
    }
    return 0;
}

static inline int cspa_range_overlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1) {
    return a0 < a1 && b0 < b1 && a0 < b1 && b0 < a1;
}

static int cspa_range_add(vka_cspa_range *arr, int *n, int cap, uint64_t addr, uint64_t size) {
    if (!size) return 1;
    uint64_t lo = addr;
    uint64_t hi = lo <= UINT64_MAX - size ? lo + size : UINT64_MAX;
    for (int i = 0; i < *n; i++)
        if (arr[i].lo == lo && arr[i].hi == hi) return 1;
    if (*n >= cap) return 0;
    arr[(*n)++] = (vka_cspa_range){lo, hi};
    return 1;
}

static int cspa_op_state_allowed(uint32_t op) {
    switch (op) {
    case OP_BEGIN: case OP_SCISSOR: case OP_COPY_STRIDE: case OP_ENGINE_MARKER: case OP_GRAPHICS_PRIORITY:
    case OP_VIEWPORTS: case OP_DEPTH_RANGE: case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_VATTR:
    case OP_BIND_VSTREAM: case OP_BIND_VBUF: case OP_BIND_VBUF1: case OP_BIND_UBO: case OP_BIND_UBO_SMALL:
    case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_TEX1: case OP_BIND_SAMP: case OP_BIND_IMG:
    case OP_STENCIL: case OP_POLY_OFFSET: case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: case OP_BLEND_COLOR:
    case OP_DEPTH_CLAMP: case OP_TF_BIND: case OP_DEPTH_BOUNDS: case OP_RAST_DISCARD: case OP_VP_ARRAY:
    case OP_VP_SWIZZLE: case OP_PRIM_RESTART: case OP_ALPHA_REF: case OP_PUSH_CONST:
    case OP_TESS_INNER: case OP_TESS_OUTER: case OP_PATCH_SIZE:
        return 1;
    default:
        return 0;
    }
}

// Fast zero-copy pre-scan: returns 1 only if there is at least one OP_DISPATCH followed by at least one draw
// within the current flat command list before the pass ends or hits an unsupported op / OP_CALL.
static int cspa_pre_scan(const uint8_t *p, const p_set_rt *rt, int has_rt) {
    int saw_dispatch = 0;
    int pass_keep = vka_pass_keep();
    for (int guard = 0; guard < VKA_CSPA_MAX_OPS; guard++) {
        op_hdr h;
        memcpy(&h, p, sizeof h);
        if (h.size < 8) return 0;
        const void *a = p + 8;
        if (h.op == OP_JUMP) {
            if (h.size < 16) return 0;
            memcpy(&p, a, 8);
            continue;
        }
        if (h.op == OP_END || h.op == OP_CALL) return 0;
        if (h.op == OP_SET_RT) {
            if (!pass_keep || h.size < 8 + sizeof(p_set_rt)) return 0;
            p_set_rt rtmp; memcpy(&rtmp, a, sizeof rtmp);
            if (!vka_rt_same(&rtmp, 1, rt, has_rt)) return 0;
            p += h.size;
            continue;
        }
        if (h.op == OP_DISPATCH) {
            if (h.size < 8 + sizeof(p_dispatch)) return 0;
            saw_dispatch = 1;
            p += h.size;
            continue;
        }
        if (h.op == OP_DRAW || h.op == OP_DRAW_IDX) {
            if (saw_dispatch) return 1;
            p += h.size;
            continue;
        }
        if (h.op == OP_BARRIER || h.op == OP_UPDATE_UB || cspa_op_state_allowed(h.op)) {
            p += h.size;
            continue;
        }
        return 0;
    }
    return 0;
}

static void cspa_fill_rt(vka_cspa_ctx *ctx, const p_set_rt *rt, int has_rt) {
    if (!has_rt || !rt) return;
    for (int i = 0; i < 9; i++) {
        const tex_t *t = i < 8 ? (i < rt->n ? rt->color[i] : NULL) : rt->depth;
        if (!t) continue;
        vka_img *im = vka_tex_live(t->serial);
        if (im && im->img && ctx->nfb_vk < 9) {
            int dup = 0;
            for (int k = 0; k < ctx->nfb_vk; k++) if (ctx->fb_vk[k] == im->img) { dup = 1; break; }
            if (!dup) ctx->fb_vk[ctx->nfb_vk++] = im->img;
        }
        if (im && im->mem && im->L.size)
            cspa_range_add(ctx->fb_mem, &ctx->nfb_mem, 9, (uint64_t)(uintptr_t)im->mem, im->L.size);
        else if (t->mem && t->L.size)
            cspa_range_add(ctx->fb_mem, &ctx->nfb_mem, 9, (uint64_t)(uintptr_t)t->mem, t->L.size);
    }
}

typedef struct {
    const uint8_t *rec_p;
    p_dispatch dp;
} cspa_cand;

// Core lookahead & hoisting driver (also callable directly from standalone unit tests).
static int cspa_try_hoist(const uint8_t *p, const vka_dstate *cur_d, const p_set_rt *rt, int has_rt,
                          int (*sparse_alias_fn)(uint64_t, uint64_t)) {
    if (!cspa_pre_scan(p, rt, has_rt)) return 0;

    vka_cspa_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.sparse_alias = sparse_alias_fn;
    cspa_fill_rt(&ctx, rt, has_rt);

    memcpy(&g_cspa_st, cur_d, sizeof g_cspa_st);
    cspa_cand cand[VKA_CSPA_MAX_HOIST];
    int ncand = 0, confirmed = 0;
    int pass_keep = vka_pass_keep();

    for (int guard = 0; guard < VKA_CSPA_MAX_OPS; guard++) {
        op_hdr h;
        memcpy(&h, p, sizeof h);
        if (h.size < 8) break;
        const void *a = p + 8;

        if (h.op == OP_JUMP) {
            if (h.size < 16) break;
            memcpy(&p, a, 8);
            continue;
        }
        if (h.op == OP_END || h.op == OP_CALL) break;
        if (h.op == OP_SET_RT) {
            if (!pass_keep || h.size < 8 + sizeof(p_set_rt)) break;
            p_set_rt rtmp; memcpy(&rtmp, a, sizeof rtmp);
            if (!vka_rt_same(&rtmp, 1, rt, has_rt)) break;
            p += h.size;
            continue;
        }
        if (h.op == OP_BARRIER) {
            // Safe to cross: any earlier draw that wrote memory already broke out of the scan,
            // and dispatches touching any render target attachment are rejected below.
            p += h.size;
            continue;
        }
        if (h.op == OP_UPDATE_UB) {
            if (h.size < 24) break;
            uint64_t dst, sz;
            memcpy(&dst, a, 8);
            memcpy(&sz, (const uint8_t *)a + 8, 8);
            if (sz && !cspa_range_add(ctx.ub_wr, &ctx.nub_wr, VKA_CSPA_MAX_UB, dst, sz)) break;
            p += h.size;
            continue;
        }
        if (h.op == OP_DRAW) {
            p_draw tmp;
            const p_draw *dw = draw_rec(a, h.size, &tmp);
            vka_draw_words(&g_cspa_st.b, dw, NULL);
            if (!vka_cs_ahead_draw(&g_cspa_st, dw, NULL, &ctx)) break;
            confirmed = ncand;
            p += h.size;
            continue;
        }
        if (h.op == OP_DRAW_IDX) {
            p_draw_idx tmp;
            const p_draw_idx *di = draw_idx_rec(a, h.size, &tmp);
            vka_draw_words(&g_cspa_st.b, NULL, di);
            if (!vka_cs_ahead_draw(&g_cspa_st, NULL, di, &ctx)) break;
            confirmed = ncand;
            p += h.size;
            continue;
        }
        if (h.op == OP_DISPATCH) {
            if (h.size < 8 + sizeof(p_dispatch) || ncand >= VKA_CSPA_MAX_HOIST) break;
            // Guard against command-stream loops hitting the same record pointer twice.
            int dup = 0;
            for (int k = 0; k < ncand; k++) if (cand[k].rec_p == p) { dup = 1; break; }
            if (dup) break;
            p_dispatch dp;
            memcpy(&dp, a, sizeof dp);
            if (!vka_cs_ahead_dispatch(&g_cspa_st, &dp, &ctx)) break;
            cand[ncand].rec_p = p;
            cand[ncand].dp = dp;
            memcpy(&g_cspa_snap[ncand], &g_cspa_st, sizeof g_cspa_st);
            ncand++;
            p += h.size;
            continue;
        }
        if (!cspa_op_state_allowed(h.op)) break;
        if (h.op != OP_TESS_INNER && h.op != OP_TESS_OUTER)
            vka_state_op(&g_cspa_st, h.op, a);
        else if (h.size == sizeof h + (h.op == OP_TESS_INNER ? sizeof(p_tess_inner) : sizeof(p_tess_outer)))
            vka_state_op(&g_cspa_st, h.op, a);
        p += h.size;
    }

    if (!confirmed) return 0;

    // Execute all confirmed hoisted dispatches ahead of rp_begin(), with compute-to-compute ordering
    // between consecutive hoisted dispatches and ONE compute-to-gfx barrier at the end of the batch.
    for (int i = 0; i < confirmed; i++) {
        if (i > 0) vka_cs_ahead_barrier(1);
        vka_dispatch_hoisted(&g_cspa_snap[i], &cand[i].dp);
        g_cspa_skip[g_cspa_nskip++] = cand[i].rec_p;
    }
    vka_cs_ahead_barrier(0);
    g_cspa_hoisted += (uint64_t)confirmed;
    g_cspa_passes++;
    return confirmed;
}

#ifndef VKA_CSPA_STANDALONE
static void cspa_before_draw(const uint8_t *p) {
    if (!g_cb || vka_rp_on() || g_cspa_nskip || !S.has_rt) return;
    if (S.rc_skip || S.rc_eval || S.rc_gpu || compute_skipped() || vka_later_n || vka_oq_counting()) return;
    if (!VKA_ENV("DM_VK_CS_PASS_AHEAD", 1)) return;
    extern int nvn_sparse_alias(uint64_t lo, uint64_t hi);
    if (cspa_try_hoist(p, &S.d, &S.rt, S.has_rt, nvn_sparse_alias) > 0) {
        mdx_write();
        qdx_write();
    }
}
#endif

#endif
