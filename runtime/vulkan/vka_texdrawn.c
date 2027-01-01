// Textures, one part: the CPU's writes to the storage of an image the GPU drew ("The CPU's writes to the storage of an image the GPU drew" in vka_tex_parts.h)
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
static uint32_t drawn_samples(const vka_img *im) { return (uint32_t)((im->L.size + 4095) / 4096); }
static uint32_t drawn_sample(const vka_img *im, uint32_t k) {
    uint64_t at = (uint64_t)k * 4096, left = im->L.size - at, w[4] = {0}, h = 0; size_t n = left < sizeof w ? (size_t)left : sizeof w;
    memcpy(w, im->mem + at + (k * 416 & 4064) % (left - n + 1), n);
    for (int i = 0; i < 4; i++) h = (h ^ w[i]) * 0x9e3779b97f4a7c15ull, h ^= h >> 29;
    return (uint32_t)(h >> 16);
}
static void drawn_take(vka_img *im) { im->watch = 1; im->stamp = nvn_dirty_now(); nvn_dirty_protect(im->mem, im->L.size); for (uint32_t k = 0; k < drawn_samples(im); k++) im->draw_h[k] = drawn_sample(im, k); }
static int gw_over(uint64_t a, uint64_t n) {   // a buffer write recorded or on the GPU may still change the range
    uint64_t done = vka_done();
    for (int i = 0; i < g_ngw; i++) if ((!g_gw[i].fence || g_gw[i].fence > done) && g_gw[i].lo < a + n && g_gw[i].hi > a) return 1;
    return gml_may_write(a, n, done);
}
void drawn_watch(vka_img *im) {   // at a GPU write, g_tmu held
    if (im->watch < 0 || !im->mem || im->par || im->mip_pgen) return;
    if (im->watch == 1 && !nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) return;
    unsigned pf = 0; int sparse = 0;
    int on = im->pool && !img_wb_kind(im) && !im->vpool && im->f.kind < 3 && im->samples == 1 && im->L.size && nvn_pool_try_use();
    if (on) {
        on = nvn_pool_live(im->pool, &pf, &sparse) == im->pgen && !sparse && !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) &&
             (im->span = nvn_dirty_span(im->mem, im->L.size)) && !dm_guest_unmapped((uintptr_t)im->mem, im->L.size) && !gw_over((uintptr_t)im->mem, im->L.size) &&
             (im->draw_h || (im->draw_h = malloc(drawn_samples(im) * sizeof *im->draw_h)));
        if (on) drawn_take(im);
        nvn_pool_use(0);
    }
    if (!on) im->watch = -1;
}
int drawn_changed(const vka_img *im, const tex_t *t) {   // how many samples differ; g_tmu held
    if ((im->watch < 2 && !nvn_dirty_since(im->mem, im->L.size, im->stamp)) || !nvn_pool_try_use()) return 0;
    int r = 0;
    if (nvn_pool_live(t->pool, NULL, NULL) && !gw_over((uintptr_t)im->mem, im->L.size) && !dm_guest_unmapped((uintptr_t)im->mem, im->L.size))
        for (uint32_t k = 0; k < drawn_samples(im); k++) r += drawn_sample(im, k) != im->draw_h[k];
    nvn_pool_use(0);
    return r;
}
static uint64_t g_drawn_up;
// The prepare's half: the drawn texture itself, written since. Not a target the game draws every frame, whose memory it may use for other data in between: the next draw covers it.
// And only once half of it was written: the storage around a smaller write holds none of the picture, so the upload would lose more than the write brings
void drawn_follow(vka_img *im, VkCommandBuffer cb) {
    uint64_t fr = vka_frame();
    if (!nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp) || fr > im->last_frame + REUP_UNUSED_FRAMES || (im->wr_run >= 2 && im->wr_frame + 2 >= fr)) return;
    tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem; t.pool = im->pool;
    int changed = drawn_changed(im, &t);
    if (gw_over((uintptr_t)im->mem, im->L.size)) return;   // (asked again once those are done)
    if (changed && (uint32_t)changed * 2 < drawn_samples(im)) { im->watch = 2; im->stamp = nvn_dirty_now(); nvn_dirty_protect(im->mem, im->L.size); return; }   // (the samples stay the draw's)
    drawn_take(im);
    if (!changed) return;
    upload_fill(im, &t, cb);
    if (g_drawn_up++ < 8) VLOGQ(tex, "texture serial %llu %ux%u format %#x: the CPU wrote its storage after the GPU drew it, uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format);
}
#endif
