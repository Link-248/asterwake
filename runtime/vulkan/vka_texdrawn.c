// Textures, one part: the CPU's writes to the storage of an image the GPU drew ("The CPU's writes to the storage of an image the GPU drew" in vka_tex_parts.h)
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
// One level of one layer of the storage. gpu: the GPU wrote the image's content of it last, not the CPU. mem: that content was read from the storage (neither: it came from
// another image). stale: the storage may be newer than the image, which the samples,
// taken after the image was filled, cannot tell. late: the samples are still to be taken (drawn_later)
typedef struct { uint64_t off, len; uint32_t at, n; uint8_t gpu, mem, stale, late; } drawn_sub;
struct vka_drawn { uint32_t nsub, levels, n; uint32_t *h; drawn_sub sub[]; };   // sub: every level of layer 0, of layer 1, ...; h: n samples
int g_drawn_due;   // (under g_tmu) an image has stale levels: the next prepare looks at it even if the CPU writes nothing more
static vka_drawn *drawn_new(const vka_img *im) {
    uint32_t nl = im->d.levels ? im->d.levels : 1, ny = im->L.layers ? im->L.layers : 1, ns = nl * ny, n = 0;
    drawn_sub *s = calloc(ns, sizeof *s); if (!s) return NULL;
    for (uint32_t i = 0; i < ns; i++) {
        if (ns == 1) s->len = im->L.size; else sub_range(&im->d, &im->L, i % nl, i / nl, &s[i].off, &s[i].len);
        if (s[i].off >= im->L.size) s[i].len = 0;
        if (s[i].len > im->L.size - s[i].off) s[i].len = im->L.size - s[i].off;
        s[i].at = n; n += s[i].n = (uint32_t)((s[i].len + 4095) / 4096);
    }
    vka_drawn *d = malloc(sizeof *d + ns * sizeof *s + n * sizeof *d->h);
    if (d) { *d = (vka_drawn){ns, nl, n, (uint32_t *)(d->sub + ns)}; memcpy(d->sub, s, ns * sizeof *s); }
    free(s); return d;
}
static uint32_t drawn_sample(const vka_img *im, const drawn_sub *s, uint32_t k) {   // 16 bytes of every 4 KB; all of a level that is no larger
    uint64_t at = (uint64_t)k * 4096, left = s->len - at, w[4] = {0}, h = 0; size_t n = left < sizeof w ? (size_t)left : sizeof w;
    const uint8_t *p = im->mem + s->off + at + (k * 416 & 4064) % (left - n + 1), *e = s->n == 1 ? im->mem + s->off + s->len : p + n;
    for (; p < e; p += n) { if ((size_t)(e - p) < n) n = (size_t)(e - p); memcpy(w, p, n); for (int i = 0; i < 4; i++) h = (h ^ w[i]) * 0x9e3779b97f4a7c15ull, h ^= h >> 29; }
    return (uint32_t)(h >> 16);
}
static void sub_take(vka_img *im, drawn_sub *s) { for (uint32_t k = 0; k < s->n; k++) im->drawn->h[s->at + k] = drawn_sample(im, s, k); }
static uint32_t sub_changed(const vka_img *im, const drawn_sub *s) { uint32_t r = 0; for (uint32_t k = 0; k < s->n; k++) r += drawn_sample(im, s, k) != im->drawn->h[s->at + k]; return r; }
static void drawn_protect(vka_img *im) { im->watch = 1; im->stamp = nvn_dirty_now(); nvn_dirty_protect(im->mem, im->L.size); }   // (before the storage is read: a write during that is seen later)
static void drawn_all(vka_drawn *d, int gpu, int mem, int stale) { for (uint32_t i = 0; i < d->nsub; i++) d->sub[i].late = 0, d->sub[i].gpu = (uint8_t)gpu, d->sub[i].mem = (uint8_t)mem, d->sub[i].stale = (uint8_t)stale; if (stale) g_drawn_due = 1; }
static void drawn_take(vka_img *im) { drawn_protect(im); for (uint32_t i = 0; i < im->drawn->nsub; i++) sub_take(im, &im->drawn->sub[i]); }
static int gw_over(uint64_t a, uint64_t n) {   // a buffer write recorded or on the GPU may still change the range
    uint64_t done = vka_done();
    for (int i = 0; i < g_ngw; i++) if ((!g_gw[i].fence || g_gw[i].fence > done) && g_gw[i].lo < a + n && g_gw[i].hi > a) return 1;
    return gml_may_write(a, n, done);
}
static int drawn_storage_ok(vka_img *im) {   // the storage can be compared with what it was: caller holds nvn_pool_use
    unsigned pf = 0; int sparse = 0;
    return nvn_pool_live(im->pool, &pf, &sparse) == im->pgen && !sparse && !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) &&
           (im->span = nvn_dirty_span(im->mem, im->L.size)) && !dm_guest_unmapped((uintptr_t)im->mem, im->L.size);
}
// Before the first GPU write into named levels: which levels the storage filled, and whether it changed since. Not in a render target or shader image: what the GPU has not written
// yet, it will
static void drawn_filled(vka_img *im, int own, uint64_t filled) {
    drawn_all(im->drawn, 0, !own && (im->track || im->mode == ST_ZERO), !own && (im->track ? nvn_dirty_since_span(im->span, im->mem, im->L.size, filled) : im->mode == ST_ZERO));
}
static int drawn_own(const vka_img *im) { return (im->d.flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE)) != 0; }
// A copy into named levels at a moment the storage cannot be read: the game frees a pool just now (it holds the lock until every running upload is done, long while a scene loads), or
// a buffer write of the storage's last user is still on the GPU. The other levels are the CPU's all the same, and the prepare looks at the image once the storage can be read. Until
// 2027-01-01 such an image never followed the CPU again: the big levels of a streamed texture kept what the memory held before
static int drawn_later(vka_img *im, int first, const vka_sub *w) {
    if (!im->drawn && !(im->drawn = drawn_new(im))) return 0;
    if (im->drawn->nsub < 2) return 0;
    if (first) { im->watch = 1; drawn_filled(im, drawn_own(im), im->stamp); for (uint32_t i = 0; i < im->drawn->nsub; i++) im->drawn->sub[i].late = !im->drawn->sub[i].mem; }
    for (uint32_t k = 0; k < w->layers; k++) {
        uint32_t i = (w->layer + k) * im->drawn->levels + w->level + im->base;
        if (i < im->drawn->nsub) { drawn_sub *s = &im->drawn->sub[i]; s->gpu = s->late = 1; s->mem = s->stale = 0; }
    }
    static unsigned n; if (++n <= 4 || !(n & (n - 1))) VLOGQ(tex, "texture serial %llu %ux%u format %#x: levels copied while its storage could not be read, looked at later (%u so far)", (unsigned long long)im->serial, im->w, im->h, im->d.format, n);
    return g_drawn_due = 1;
}
// A buffer write of the GPU's into the storage has landed (vka_texup.c): the samples and pages no longer tell the CPU's writes from it. Levels read from the storage are read again,
// those of the GPU keep their content. 0: not an image whose levels are told apart
int drawn_landed(vka_img *im, uint64_t lo, uint64_t hi) {
    vka_drawn *d = im->drawn; int cpu = 0; uint64_t a = (uintptr_t)im->mem; if (!d) return 0;
    for (uint32_t i = 0; i < d->nsub; i++) cpu |= !d->sub[i].gpu;
    for (uint32_t i = 0; cpu && i < d->nsub; i++) { drawn_sub *s = &d->sub[i]; if (a + s->off < hi && a + s->off + s->len > lo) { if (s->mem || (!s->gpu && im->from_mem)) s->stale = 1; else s->late = 1; g_drawn_due = 1; } }
    return cpu;
}
// A copy into levels the game named: only those are the GPU's now. What the CPU wrote into the others stays to be uploaded, also what it wrote before this first GPU write
static void drawn_copied(vka_img *im, int first, const vka_sub *w) {
    if (first) {
        uint64_t filled = im->stamp; drawn_take(im);
        drawn_filled(im, drawn_own(im), filled);
    }
    for (uint32_t k = 0; k < w->layers; k++) {
        uint32_t i = (w->layer + k) * im->drawn->levels + w->level + im->base;
        if (i >= im->drawn->nsub) break;
        drawn_sub *s = &im->drawn->sub[i];
        if (!first) sub_take(im, s);
        s->late = 0; s->gpu = 1; s->mem = s->stale = 0;
    }
}
void drawn_watch(vka_img *im, const vka_sub *w) {   // at a GPU write, g_tmu held. w: the level and layers it names; NULL: any of them
    if (im->watch < 0 || !im->mem || im->par || im->mip_pgen) return;
    int first = !im->watch, dirty = first || im->watch == 2 || nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp);
    if (w && im->drawn && im->drawn->nsub == 1) w = NULL;
    for (uint32_t i = 0; !dirty && i < im->drawn->nsub; i++) dirty = im->drawn->sub[i].late | im->drawn->sub[i].stale;   // (no samples yet)
    if (!dirty && !w) { drawn_all(im->drawn, 1, 0, 0); return; }
    int on = im->pool && !img_wb_kind(im) && !im->vpool && im->f.kind < 3 && im->samples == 1 && im->L.size, later = on;
    if (on) on = nvn_pool_try_use();
    if (on) {
        later = on = drawn_storage_ok(im);
        on = on && !gw_over((uintptr_t)im->mem, im->L.size) && (im->drawn || (im->drawn = drawn_new(im)));
        if (on && w && im->drawn->nsub > 1) drawn_copied(im, first, w);
        else if (on) drawn_take(im), drawn_all(im->drawn, 1, 0, 0);
        nvn_pool_use(0);
    }
    if (!on && !(later && w && drawn_later(im, first, w))) im->watch = -1;
}
int drawn_changed(const vka_img *im, const tex_t *t) {   // how many samples differ; g_tmu held
    if ((im->watch < 2 && !nvn_dirty_since(im->mem, im->L.size, im->stamp)) || !nvn_pool_try_use()) return 0;
    int r = 0;
    if (nvn_pool_live(t->pool, NULL, NULL) && !gw_over((uintptr_t)im->mem, im->L.size) && !dm_guest_unmapped((uintptr_t)im->mem, im->L.size))
        for (uint32_t i = 0; i < im->drawn->nsub; i++) r += (int)sub_changed(im, &im->drawn->sub[i]);
    nvn_pool_use(0);
    return r;
}
static uint64_t g_drawn_up, g_drawn_part, g_drawn_kept;
// An image with levels the GPU copied in: each level by itself. An Unreal game makes a streamed texture bigger by copying the small levels over from the old one on the GPU and
// reading the big ones from the game's files, in either order: the small ones are never in the storage. A level of the GPU's goes by the rule of drawn_follow, one of the CPU's
// is uploaded after any write to its pages: the game may read a big level in pieces, and a later piece can miss every sample
static void follow_levels(vka_img *im, const tex_t *t, VkCommandBuffer cb) {
    vka_drawn *d = im->drawn; uint32_t up = 0, kept = 0; uint64_t seen = im->stamp;
    drawn_protect(im);
    for (uint32_t i = 0; i < d->nsub; i++) {
        drawn_sub *s = &d->sub[i]; if (s->late) { s->late = 0; sub_take(im, s); if (!s->stale) { kept += s->gpu; continue; } }
        uint32_t lv = i % d->levels, ly = i / d->levels, c = s->stale || s->mem ? 0 : sub_changed(im, s); if (!s->len) continue;
        int due = s->stale ? mem_any(im->mem + s->off, s->len) : s->mem ? nvn_dirty_since_span(im->span, im->mem + s->off, s->len, seen) : c && (!s->gpu || c * 2 >= s->n);
        s->stale = 0;
        if (!due) { if (c) im->watch = 2; kept += s->gpu; continue; }   // (the samples stay the copy's)
        sub_take(im, s);
        if (lv < im->base || lv - im->base >= im->levels || ly >= im->layers) continue;
        if (cb && upload_level(im, t, &cb, lv - im->base, ly)) up++, s->gpu = 0, s->mem = 1; else s->stale = 1, g_drawn_due = 1;
    }
    if (!up) return;
    upload_levels_end(im, t);
    g_drawn_part++; g_drawn_kept += kept;
    if (g_drawn_part <= 4 || !(g_drawn_part & (g_drawn_part - 1)))
        VLOGQ(tex, "texture serial %llu %ux%u format %#x: the CPU wrote %u of its levels after the GPU copied others in, those uploaded, %u kept (%llu textures, %llu levels kept so far)",
              (unsigned long long)im->serial, im->w, im->h, im->d.format, up, kept, (unsigned long long)g_drawn_part, (unsigned long long)g_drawn_kept);
}
// The prepare's half: the drawn texture itself, written since. Not a target the game draws every frame, whose memory it may use for other data in between: the next draw covers it.
// And only once half of it was written: the storage around a smaller write holds none of the picture, so the upload would lose more than the write brings
void drawn_follow(vka_img *im, VkCommandBuffer cb) {
    uint64_t fr = vka_frame(); int cpu = 0, stale = 0;
    for (uint32_t i = 0; i < im->drawn->nsub; i++) cpu |= !im->drawn->sub[i].gpu, stale |= im->drawn->sub[i].stale | im->drawn->sub[i].late;
    if (!stale && !nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) return;
    if (fr > im->last_frame + REUP_UNUSED_FRAMES || dm_guest_unmapped((uintptr_t)im->mem, im->L.size)) return;
    if (im->wr_run >= 2 && im->wr_frame + 2 >= fr) return;   // (asked again once the CPU writes anything)
    if (gw_over((uintptr_t)im->mem, im->L.size)) { g_drawn_due |= stale; return; }   // (asked again once those are done)
    if (stale && !drawn_storage_ok(im)) { im->watch = -1; return; }   // (drawn_later could not ask)
    tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem; t.pool = im->pool;
    if (cpu || stale) { follow_levels(im, &t, cb); return; }
    uint32_t changed = (uint32_t)drawn_changed(im, &t);
    if (changed && changed * 2 < im->drawn->n) { drawn_protect(im); im->watch = 2; return; }   // (the samples stay the draw's)
    drawn_take(im);
    if (!changed) return;
    upload_fill(im, &t, cb);
    if (g_drawn_up++ < 8) VLOGQ(tex, "texture serial %llu %ux%u format %#x: the CPU wrote its storage after the GPU drew it, uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format);
}
#endif
