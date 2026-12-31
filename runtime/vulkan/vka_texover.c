// Textures, one part: images the GPU drew over since their last use go (DM_VK_IMG_SUPERSEDE)
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
// Small depth levels can be read thousands of frames after another target
// covered their entire address range. Leave these to normal image retirement.
static int overwrite_writer(const vka_img *im, vka_img **w, int nw, int from, int one2d) {   // from: vktl_sweep
    if (im->f.vk == VK_FORMAT_R32_SFLOAT && im->levels == 1 && im->layers == 1 && im->depth <= 1) {
        if (im->L.size <= VKTL_MIB) return nw;
        // A later use or delayed pool feedback can belong to a larger depth
        // level still needed after several partial writes to its storage.
        if (im->last_frame > im->wr_frame) one2d = 0;
    }
    uintptr_t lo = (uintptr_t)im->mem, end = lo + im->L.size;
    uint64_t last = im->wr_frame > im->last_frame ? im->wr_frame : im->last_frame;
    for (int j = from; j < nw && (uintptr_t)w[j]->mem < end; j++) {
        const vka_img *a = w[j];
        // Binding advances wr_frame even when no command writes the target.
        if (a == im || !a->gpu_first) continue;
        if (a->mem == im->mem && a->d.width == im->d.width && a->d.height == im->d.height) continue;
        if (vktl_overwritten(lo, im->L.size, last, one2d, (uintptr_t)a->mem, a->L.size, a->wr_frame)) return j;
    }
    return nw;
}
typedef struct { vka_img *im; uint64_t last; int by, one2d; } sup_small;   // by: the image drawn over it (overwrite_writer)
static int sup_small_cmp(const void *a, const void *b) { uint64_t x = ((const sup_small *)a)->last, y = ((const sup_small *)b)->last; return (x > y) - (x < y); }
void img_overwritten_out(uint64_t cur) {
    // SMALL: games do read these again (half and quarter size targets, up to 1600x896 of one byte), so the latest stay, up to vktl_small_keep_max together
    enum { EVERY = 10, MOST = 256, SMALL = 2 * VKTL_MIB };
    static uint64_t last, *wend; static vka_img **w; static sup_small *small; static int wcap;   // wend: vktl_sweep
    int unused = cur - last < EVERY ? 0 : supersede_frames();
    if (!unused || VKA_ENV("DM_VK_EAGER_TEX", 0)) return;
    last = cur;
    if (wcap < g_nlive) {
        int n = g_nlive + 256; vka_img **a = realloc(w, (size_t)n * sizeof *a); if (!a) return; w = a;
        uint64_t *e = realloc(wend, (size_t)n * sizeof *e); if (!e) return; wend = e;
        sup_small *s = realloc(small, (size_t)n * sizeof *s); if (!s) return; small = s; wcap = n;
    }
    int nw = 0, nc = 0, from = 0, nsmall = 0; prune_ent c[MOST]; uint64_t done = vka_done(), small_bytes = 0;
    if (!by_sorted()) return;   // this optional pruning pass can wait
    for (int i = 0; i < g_nby; i++) { vka_img *im = g_by[i]; if (im->gpu_owned && !im->rs && im->mode != ST_SPARSE && !im->par && !im->nkids) w[nw++] = im; }
    for (int i = 0; i < nw; i++) { uint64_t e = (uint64_t)(uintptr_t)w[i]->mem + w[i]->L.size; wend[i] = i && wend[i - 1] > e ? wend[i - 1] : e; }
    for (int i = 0; i < nw && nc < MOST; i++) {
        vka_img *im = w[i];
        if (!im->last_frame || cur - im->last_frame < (uint64_t)unused || im->is_video || sup_kept(im->d.width, im->d.height, im->d.format, 0) || !vktl_evictable(cur, im->last_frame, im->holds, 0, 0, im->last_fence && done < im->last_fence, 0)) continue;
        // (one the game went on reading after its last write, vktl_park_keep, is drawn once and its content nowhere else: Ocarina's floor maps. Only all of it overwritten counts)
        int one2d = im->levels == 1 && im->layers == 1 && im->depth <= 1 && !vktl_park_keep(im->last_frame, im->wr_frame, VKTL_KEEP_FRAMES) && pfb_avail();
        from = vktl_sweep(wend, nw, from, (uint64_t)(uintptr_t)im->mem);
        int j = overwrite_writer(im, w, nw, from, one2d);
        if (j < nw && vksm_cache_only(im, im->refs)) {
            if (im->L.size < SMALL) { small[nsmall++] = (sup_small){im, im->last_frame, j, one2d}; small_bytes += im->bytes; continue; }
            c[nc++] = (prune_ent){.im = im, .last = im->last_frame, .gpu = 1};
            if (vka_sup_diag()) sup_note(im, w, nw, j, one2d, cur);
        }
    }
    uint64_t small_max = vktl_small_keep_max(g_ram_total);
    if (small_bytes > small_max) qsort(small, (size_t)nsmall, sizeof *small, sup_small_cmp);
    for (int i = 0; i < nsmall && nc < MOST && small_bytes > small_max; i++) {
        vka_img *im = small[i].im;
        small_bytes -= im->bytes;
        c[nc++] = (prune_ent){.im = im, .last = im->last_frame, .gpu = 1};
        if (vka_sup_diag()) sup_note(im, w, nw, small[i].by, small[i].one2d, cur);
    }
    if (!nc) return;
    int rd = prune_ids_gather(c, nc);
    if (rd) for (uint32_t r = 0; r < g_nrdp; r++) redirty_id((int)g_rdp[r].id);
    for (int k = 0; k < nc; k++) {
        vka_img *im = c[k].im;
        g_sup_n++; g_sup_b += im->bytes; vktl_gone_note(g_sup_gone, vktl_gone_key(im->mem, im->d.width, im->d.height, im->d.format), cur);
        img_evict_(im, !rd, RC_OVERWRITE);
    }
}
#endif
