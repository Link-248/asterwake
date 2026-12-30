// Cross-target per-image lazy clear folding (DM_VK_CLEAR_FOLD=1, live).
// Games routinely clear render targets one by one (SetRT(c0); ClearColor; SetRT(d); ClearDS; [Barrier;] SetRT(c0..cN, d); Draw).
// Without per-image tracking, PC flushes on every SetRT change so the subsequent MRT pass opens with LOAD_OP_LOAD on all targets
// (wasting full GMEM load bandwidth and disabling fast-clear / LRZ).
//
// Whole-level clears are held here keyed by underlying VkImage + subresource, holding a vka_tex_ref() on im (preventing eviction,
// destruction, and in-place remake while pending) and releasing it via vka_block_unref() on consume, overwrite, flush, or drop.
// rp_begin() consumes matching clears directly into VK_ATTACHMENT_LOAD_OP_CLEAR; any hazard (sampling, storage image bind, bindless
// draw, copy, compute, partial/masked clear, format/view mismatch, pass end, submit) flushes affected or all entries via vka_clear_outside().
//
// Included by vka_draw.c (after PC / pc_flush) and directly testable in standalone C unit tests.
#ifndef VKA_CLEAR_FOLD_INC
#define VKA_CLEAR_FOLD_INC

enum { PCF_MAX = 16 };
typedef struct {
    VkImage vk_img;     // underlying VkImage (aliases level children and multiple views on one image)
    vka_img *im;        // ref-held via vka_tex_ref(), released via vka_block_unref()
    uint64_t mem_lo;    // guest storage range [mem_lo, mem_hi) if im->mem != NULL, else 0
    uint64_t mem_hi;
    uint32_t lv, l0, nl;
    int is_ds;          // 0 = color, 1 = depth/stencil
    vka_pclear c;       // original clear payload for exact fallback via vka_clear_outside()
} pcf_ent;

static pcf_ent g_pcf[PCF_MAX];
static int g_pcf_n;
static uint64_t g_pcf_folded, g_pcf_flushed;

static inline int vka_clear_fold_any(void) { return g_pcf_n != 0; }

static inline void pcf_mem_range(const vka_img *im, uint64_t *lo, uint64_t *hi) {
    if (im && im->mem && im->L.size) {
        uint64_t a = (uint64_t)(uintptr_t)im->mem;
        *lo = a;
        *hi = a <= UINT64_MAX - im->L.size ? a + im->L.size : UINT64_MAX;
    } else {
        *lo = *hi = 0;
    }
}

static inline int pcf_ranges_overlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1) {
    return a0 < a1 && b0 < b1 && a0 < b1 && b0 < a1;
}

static void pcf_remove(int idx) {
    vka_img *im = g_pcf[idx].im;
    for (int j = idx + 1; j < g_pcf_n; j++) g_pcf[j - 1] = g_pcf[j];
    g_pcf_n--;
    if (im) vka_block_unref(im);
}

static void pcf_flush_at(int idx) {
    vka_pclear c = g_pcf[idx].c;
    vka_img *im = g_pcf[idx].im;
    for (int j = idx + 1; j < g_pcf_n; j++) g_pcf[j - 1] = g_pcf[j];
    g_pcf_n--;
    if (g_cb) {
        vka_clear_outside(&c);
        g_pcf_flushed++;
    }
    if (im) vka_block_unref(im);
}

static void pcf_flush_all(void) {
    while (g_pcf_n > 0) pcf_flush_at(0);
}

static void pcf_drop_all(void) {
    while (g_pcf_n > 0) pcf_remove(0);
}

static int pcf_matches_overlap(const pcf_ent *e, VkImage vk_img, uint64_t mem_lo, uint64_t mem_hi) {
    return (vk_img && e->vk_img == vk_img) || pcf_ranges_overlap(e->mem_lo, e->mem_hi, mem_lo, mem_hi);
}

static void pcf_flush_overlap(VkImage vk_img, uint64_t mem_lo, uint64_t mem_hi) {
    for (int i = 0; i < g_pcf_n; ) {
        if (pcf_matches_overlap(&g_pcf[i], vk_img, mem_lo, mem_hi)) pcf_flush_at(i);
        else i++;
    }
}

static void pcf_flush_im(const vka_img *im) {
    if (!g_pcf_n || !im) return;
    uint64_t lo, hi;
    pcf_mem_range(im, &lo, &hi);
    pcf_flush_overlap(im->img, lo, hi);
}

static int pcf_can_fold(const vka_pclear *c) {
    if (!c || !c->whole || !c->im || !c->im->img) return 0;
    if (!VKA_ENV("DM_VK_CLEAR_FOLD", 1)) return 0;
    const vka_img *im = c->im;
    if (im->block_writer) return 0;
    if (c->ci >= 0) {
        if (im->f.vk == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) return 0;
        if (!(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return 0;
        if (c->view_fmt == VK_FORMAT_UNDEFINED) return 0;
    } else {
        if (!(im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) return 0;
        if (!(c->asp & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) return 0;
    }
    return 1;
}

// Store a whole-attachment clear into g_pcf. Overwrites/merges an exact subresource match,
// flushes any partially overlapping subresource or memory alias on a different VkImage first.
static int pcf_add(const vka_pclear *c) {
    if (!pcf_can_fold(c)) return 0;
    vka_img *im = c->im;
    VkImage vk_img = im->img;
    int is_ds = c->ci < 0;
    uint64_t lo, hi;
    pcf_mem_range(im, &lo, &hi);

    // Preserve strict ordering if legacy PC holds an earlier partial clear on the same image/memory.
    if (PC.n) {
        int hit = 0;
        for (int k = 0; k < PC.n && !hit; k++) {
            const vka_img *pim = PC.c[k].im;
            uint64_t plo, phi;
            pcf_mem_range(pim, &plo, &phi);
            if ((pim && pim->img == vk_img) || pcf_ranges_overlap(plo, phi, lo, hi)) hit = 1;
        }
        if (hit) pc_flush();
    }

    int exact = -1;
    for (int i = 0; i < g_pcf_n; ) {
        pcf_ent *e = &g_pcf[i];
        if (e->vk_img == vk_img && e->lv == c->lv && e->l0 == c->l0 && e->nl == c->nl && e->is_ds == is_ds) {
            exact = i;
            i++;
            continue;
        }
        int sub_ovl = e->vk_img == vk_img && e->lv == c->lv &&
                      e->l0 < c->l0 + c->nl && c->l0 < e->l0 + e->nl &&
                      (e->is_ds != is_ds || (e->c.asp & c->asp) != 0);
        int mem_ovl = e->vk_img != vk_img && pcf_ranges_overlap(e->mem_lo, e->mem_hi, lo, hi);
        if (sub_ovl || mem_ovl) {
            pcf_flush_at(i);
            if (exact > i) exact--;
        } else {
            i++;
        }
    }

    if (exact >= 0) {
        pcf_ent *e = &g_pcf[exact];
        if (!is_ds) {
            vka_img *old = e->im;
            e->im = vka_tex_ref(im);
            e->mem_lo = lo;
            e->mem_hi = hi;
            e->c = *c;
            if (old) vka_block_unref(old);
        } else {
            if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) {
                e->c.out.depthStencil.depth = c->out.depthStencil.depth;
                e->c.in.depthStencil.depth = c->in.depthStencil.depth;
                e->c.asp |= VK_IMAGE_ASPECT_DEPTH_BIT;
            }
            if (c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) {
                e->c.out.depthStencil.stencil = c->out.depthStencil.stencil;
                e->c.in.depthStencil.stencil = c->in.depthStencil.stencil;
                e->c.asp |= VK_IMAGE_ASPECT_STENCIL_BIT;
            }
            if (e->im != im) {
                vka_img *old = e->im;
                e->im = vka_tex_ref(im);
                e->c.im = im;
                if (old) vka_block_unref(old);
            }
            e->mem_lo = lo;
            e->mem_hi = hi;
        }
        return 1;
    }

    if (g_pcf_n == PCF_MAX) pcf_flush_at(0);
    g_pcf[g_pcf_n++] = (pcf_ent){
        .vk_img = vk_img,
        .im = vka_tex_ref(im),
        .mem_lo = lo,
        .mem_hi = hi,
        .lv = c->lv,
        .l0 = c->l0,
        .nl = c->nl,
        .is_ds = is_ds,
        .c = *c,
    };
    return 1;
}

static int pcf_consume_color(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, VkFormat view_fmt,
                             uint32_t area_w, uint32_t area_h, uint32_t att_w, uint32_t att_h, uint32_t layers,
                             VkClearValue *out_val) {
    if (!g_pcf_n || !im || !im->img || nl != layers || att_w != area_w || att_h != area_h) return 0;
    for (int i = 0; i < g_pcf_n; i++) {
        const pcf_ent *e = &g_pcf[i];
        if (e->is_ds || e->vk_img != im->img || e->lv != lv || e->l0 != l0 || e->nl != nl) continue;
        if (e->c.view_fmt != view_fmt) continue;
        if (e->c.rc.offset.x != 0 || e->c.rc.offset.y != 0 ||
            e->c.rc.extent.width != area_w || e->c.rc.extent.height != area_h) continue;
        *out_val = e->c.in;
        pcf_remove(i);
        g_pcf_folded++;
        return 1;
    }
    return 0;
}

static void pcf_consume_ds(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl,
                           uint32_t area_w, uint32_t area_h, uint32_t att_w, uint32_t att_h, uint32_t layers,
                           int want_d, int want_s, int *got_d, int *got_s, VkClearDepthStencilValue *out_val) {
    *got_d = *got_s = 0;
    if (!g_pcf_n || !im || !im->img || nl != layers || att_w != area_w || att_h != area_h) return;
    for (int i = 0; i < g_pcf_n; i++) {
        pcf_ent *e = &g_pcf[i];
        if (!e->is_ds || e->vk_img != im->img || e->lv != lv || e->l0 != l0 || e->nl != nl) continue;
        if (e->c.rc.offset.x != 0 || e->c.rc.offset.y != 0 ||
            e->c.rc.extent.width != area_w || e->c.rc.extent.height != area_h) continue;
        int took = 0;
        if (want_d && (e->c.asp & VK_IMAGE_ASPECT_DEPTH_BIT)) {
            out_val->depth = e->c.in.depthStencil.depth;
            e->c.asp &= ~(VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT;
            *got_d = 1;
            took = 1;
        }
        if (want_s && (e->c.asp & VK_IMAGE_ASPECT_STENCIL_BIT)) {
            out_val->stencil = e->c.in.depthStencil.stencil;
            e->c.asp &= ~(VkImageAspectFlags)VK_IMAGE_ASPECT_STENCIL_BIT;
            *got_s = 1;
            took = 1;
        }
        if (took) g_pcf_folded++;
        if (!e->c.asp) pcf_remove(i);
        return;
    }
}

static int pcf_touches_pass(vka_img *const *fb_im, int nfb) {
    if (!g_pcf_n) return 0;
    for (int k = 0; k < nfb; k++) {
        if (!fb_im[k]) continue;
        uint64_t lo, hi;
        pcf_mem_range(fb_im[k], &lo, &hi);
        for (int i = 0; i < g_pcf_n; i++)
            if (pcf_matches_overlap(&g_pcf[i], fb_im[k]->img, lo, hi)) return 1;
    }
    return 0;
}

static void pcf_flush_pass_remaining(vka_img *const *fb_im, int nfb) {
    if (!g_pcf_n) return;
    for (int k = 0; k < nfb && g_pcf_n; k++) pcf_flush_im(fb_im[k]);
}

static int pcf_has_depth(const vka_img *im) {
    if (!g_pcf_n || !im || !im->img) return 0;
    for (int i = 0; i < g_pcf_n; i++)
        if (g_pcf[i].is_ds && g_pcf[i].vk_img == im->img && (g_pcf[i].c.asp & VK_IMAGE_ASPECT_DEPTH_BIT)) return 1;
    return 0;
}

static int pcf_touches_tex(const tex_t *t) {
    if (!g_pcf_n || !t) return 0;
    vka_img *im = vka_tex_live(t->serial);
    VkImage vk_img = im ? im->img : VK_NULL_HANDLE;
    uint64_t lo = 0, hi = 0;
    if (im) pcf_mem_range(im, &lo, &hi);
    else if (t->mem && t->L.size) {
        lo = (uint64_t)(uintptr_t)t->mem;
        hi = lo <= UINT64_MAX - t->L.size ? lo + t->L.size : UINT64_MAX;
    }
    for (int i = 0; i < g_pcf_n; i++)
        if (pcf_matches_overlap(&g_pcf[i], vk_img, lo, hi)) return 1;
    return 0;
}

static int pcf_touches_rt(const p_set_rt *rt, int has_rt) {
    if (!g_pcf_n || !has_rt || !rt) return 0;
    for (int i = 0; i < rt->n && i < 8; i++)
        if (rt->color[i] && pcf_touches_tex(rt->color[i])) return 1;
    if (rt->depth && pcf_touches_tex(rt->depth)) return 1;
    return 0;
}

static int pcf_overlaps_any(VkImage vk_img, uint64_t lo, uint64_t hi) {
    for (int i = 0; i < g_pcf_n; i++)
        if (pcf_matches_overlap(&g_pcf[i], vk_img, lo, hi)) return 1;
    return 0;
}

// Flush any pending clears touched by one stage's direct texture/storage-image bindings.
// Returns 1 if an open render pass must be ended (which flushes everything via vka_rp_end()).
// When !rp_open and the stage uses the bindless pool, returns 0 so rp_begin() can consume the
// upcoming pass's own attachments into LOAD_OP_CLEAR first and flush remaining entries afterward.
static int pcf_flush_stage_hazards(const vka_res *r, int n, int pool, int rp_open) {
    if (!g_pcf_n) return 0;
    if (rp_open && (pool || n < 0)) return 1;
    for (int i = 0; i < n && g_pcf_n; i++) {
        if ((r[i].what != VKA_R_TEX && r[i].what != VKA_R_IMG) || !r[i].tid) continue;
        if (vka_tex_id_is_buffer(r[i].tid)) {
            uint64_t ba = 0; uint32_t el = 0; int fm = 0;
            if (vka_tex_id_buffer(r[i].tid, &ba, &el, &fm) && el) {
                uint64_t sz = (uint64_t)el * 16ull;
                uint64_t bhi = ba <= UINT64_MAX - sz ? ba + sz : UINT64_MAX;
                if (pcf_overlaps_any(VK_NULL_HANDLE, ba, bhi)) {
                    if (rp_open) return 1;
                    pcf_flush_overlap(VK_NULL_HANDLE, ba, bhi);
                }
            }
            continue;
        }
        uint64_t lo = 0, hi = 0;
        vka_img *im = vka_tex_id_live(r[i].tid, &lo, &hi);
        VkImage vk_img = im ? im->img : VK_NULL_HANDLE;
        if (pcf_overlaps_any(vk_img, lo, hi)) {
            if (rp_open) return 1;
            pcf_flush_overlap(vk_img, lo, hi);
        }
    }
    return 0;
}

#ifndef VKA_CLEAR_FOLD_STANDALONE
void vka_clear_fold_drop_all(void) { pcf_drop_all(); }
void vka_clear_fold_flush_mem(uint64_t addr, uint64_t size) {
    if (!g_pcf_n || !size) return;
    uint64_t hi = addr <= UINT64_MAX - size ? addr + size : UINT64_MAX;
    if (!pcf_overlaps_any(VK_NULL_HANDLE, addr, hi)) return;
    if (R.on) vka_rp_end();
    else pcf_flush_overlap(VK_NULL_HANDLE, addr, hi);
}
#endif

#endif
