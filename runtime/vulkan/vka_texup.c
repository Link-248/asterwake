// Textures, one part: texture data goes from guest memory to the image, and is found unchanged without reading it all
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
uint64_t vka_frame(void);
static uint64_t g_rel_n, g_rel_ids;
uint64_t vka_frame(void);
// Storage the guest has not mapped (all or part of it): its content as zeros, in a copy (NULL: all mapped). A memory pool is placed memory only once the GPU gets an address
// in it (vka_mem.c mtl_pool_need); before, placing mapped the whole pool read-write, and Mario Kart World 1.8.0 uploads a texture of a CPU_NO_ACCESS pool whose pages its
// SDK has not mapped (SIGSEGV in the deswizzle at 0x4074003000, phone m22)
// A failed allocation is not permission to read the original, partially unmapped storage.
static int unmapped_content(const tex_t *t, uint8_t **copy) {
    *copy = NULL;
    uint64_t u = dm_guest_unmapped((uintptr_t)t->mem, t->L.size); if (!u) return 1;
    uint8_t *c = malloc(t->L.size); if (!c) return 0;
    dm_guest_read_mapped(c, (uintptr_t)t->mem, t->L.size);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("texture serial %llu: %llu of its %llu storage pages at %p are not mapped by the guest: read as zeros", (unsigned long long)t->serial,
                                                              (unsigned long long)u, (unsigned long long)((t->L.size + 4095) >> 12), (const void *)t->mem);
    *copy = c;
    return 1;
}
uint64_t ft_hash(uintptr_t lo, uintptr_t hi) {
    const uint8_t *p = (const uint8_t *)lo; size_t n = hi - lo, i = 0; uint64_t h = 0x9e3779b97f4a7c15ull ^ n, w;
    for (; i + 8 <= n; i += 8) { memcpy(&w, p + i, 8); h ^= w * 0x87c37b91114253d5ull; h = ((h << 31) | (h >> 33)) * 0x4cf5ad432745937full; }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h ^ (h >> 29);
}
// The hashes of the first and last pages of [mem, mem + len), shared with neighbours, or of all of it (chain: a small tracked chain eligible for a whole-image copy, whose
// interior blocks a single fault can release too): EDGE_PARTIAL, EDGE_WHOLE, or 0 = written since stamp, or not all mapped. Any thread
static int edge_take(const uint8_t *mem, size_t len, const void *span, uint64_t stamp, int chain, uint64_t h[2]) {
    // Writes while the upload helpers ran already invalidate this baseline.
    // Still check again after hashing for a write during the read.
    if (nvn_dirty_now() != stamp && nvn_dirty_since_span(span, mem, len, stamp)) return 0;
    if (dm_guest_unmapped((uintptr_t)mem, len)) return 0;   // the edges are read in place: a page the guest has not mapped would fault
    uintptr_t block = nvn_dirty_block_bytes(), pg = block ? block : (uintptr_t)getpagesize();
    uintptr_t r[2][2], ia, ie;
    uintptr_t a = (uintptr_t)mem, e = a + len;
    ia = (a + pg - 1) & ~(pg - 1); ie = e & ~(pg - 1);
    int whole = ie <= ia || (block && chain);
    if (whole) { r[0][0] = a; r[0][1] = e; r[1][0] = r[1][1] = 0; }
    else { r[0][0] = a; r[0][1] = ia; r[1][0] = ie; r[1][1] = e; }
    for (int i = 0; i < 2; i++) h[i] = r[i][1] > r[i][0] ? ft_hash(r[i][0], r[i][1]) : 0;
    return nvn_dirty_since_span(span, mem, len, stamp) ? 0 : whole ? EDGE_WHOLE : EDGE_PARTIAL;
}
static void img_edges_take(vka_img *im) {
    if (!im) return;
    img_edges_forget(im);
    if (im->vpool || !im->span || !im->mem) return;
    first_read();
    im->edged = edge_take(im->mem, im->L.size, im->span, im->stamp, im->mip_pgen && mip_candidate(im), im->edge_h);
}
// A neighbouring allocation can release the whole block. Compare all storage
// with the upload and keep its stamp and hash intact. A CPU rewrite of the
// same bytes remains indistinguishable from the neighbour's write.
int mip_cpu_clean(vka_img *im) {
    up_settle(im, 1);
    size_t n = im->L.size;
    if (!nvn_dirty_since_span(im->span, im->mem, n, im->stamp)) return 1;
    uintptr_t a = (uintptr_t)im->mem;
    if (im->edged != EDGE_WHOLE || !nvn_dirty_block_bytes() || nvn_dirty_span(im->mem, n) != im->span || dm_guest_unmapped(a, n)) return 0;
    uint64_t stamp = nvn_dirty_now();
    nvn_dirty_protect(im->mem, n);
    return ft_hash(a, a + n) == im->edge_h[0] && !nvn_dirty_since_span(im->span, im->mem, n, stamp);
}
static _Atomic uint64_t g_edge_skips;
uint64_t mtl_pkg_edge_skips(void) { return atomic_load_explicit(&g_edge_skips, memory_order_relaxed); }
static int img_edges_clean(vka_img *im) {
    if (im) up_settle(im, 1);
    if (!im || !im->edged || im->vpool || !im->span || !im->mem) return 0;
    if (dm_guest_unmapped((uintptr_t)im->mem, im->L.size)) return 0;
    uintptr_t pg = nvn_dirty_block_bytes(); if (!pg) pg = (uintptr_t)getpagesize();
    uintptr_t r[2][2], ia, ie;
    uintptr_t a = (uintptr_t)im->mem, e = a + im->L.size;
    ia = (a + pg - 1) & ~(pg - 1); ie = e & ~(pg - 1);
    if (im->edged == EDGE_WHOLE || ie <= ia) { r[0][0] = a; r[0][1] = e; r[1][0] = r[1][1] = 0; ia = ie = 0; }
    else { r[0][0] = a; r[0][1] = ia; r[1][0] = ie; r[1][1] = e; }
    uint64_t st = nvn_dirty_now();
    nvn_dirty_protect(im->mem, im->L.size);
    if (ie > ia && nvn_dirty_since_span(im->span, (const void *)ia, ie - ia, im->stamp)) return 0;
    for (int i = 0; i < 2; i++)
        if (r[i][1] > r[i][0] && ft_hash(r[i][0], r[i][1]) != im->edge_h[i]) return 0;
    // The old hashes just matched. Keep them, and only advance the stamp
    // if the comparison did not race a write.
    if (nvn_dirty_since_span(im->span, im->mem, im->L.size, st)) return 0;
    im->stamp = st;
    uint64_t skips = atomic_fetch_add_explicit(&g_edge_skips, 1, memory_order_relaxed) + 1;
    if (skips <= 8) VLOGQ(tex, "texture serial %llu %ux%u format %#x: only shared pages written beside it, re-upload skipped (%llu so far)",
                         (unsigned long long)im->serial, im->w, im->h, im->d.format, (unsigned long long)skips);
    return 1;
}
_Atomic uint64_t g_first_prot_ns, g_first_edge_ns, g_first_batch_ns;   // a new image's first content on the replay thread: its write protection, its edge hashes, the upload batch's begin and budget check (with any drain and send)
// Even a completed guest write can still be waiting for prepare to fold it into the image.
int probe_gpu(uintptr_t a, uint64_t n) {
    if (gml_may_write(a, n, 0)) return 1;
    for (int i = 0; i < g_ngw; i++) if (g_gw[i].lo < a + n && g_gw[i].hi > a) return 1;
    return 0;
}
static _Atomic uint64_t g_late_edge_n, g_late_edge_ns, g_late_edge_us, g_late_edge_maj;
edge_stats g_edge;
static int64_t cpu_us(const struct rusage *r) {
    return (r->ru_utime.tv_sec + r->ru_stime.tv_sec) * 1000000LL + r->ru_utime.tv_usec + r->ru_stime.tv_usec;
}
// A second read after a direct upload can fault the texture back in.
// On Normal this includes the finest mip even when the upload skipped it.
// Only CPU textures qualify. A later dirty write still forces an upload.
static int late_skip(const vka_img *im) {
    if (!VKA_ENV("DM_VK_EDGE_LATE_SKIP", 1)) return 0;
    int saver = VKA_ENV("DM_VK_RAM_SAVER", 0);
    int skip = vklr_strong(saver) || (saver > 0 && im->soft);
    return (img_pressed() || (skip && nvn_dirty_block_bytes())) && probe_cpu(im);
}
static void late_hash(vka_img *im, int direct) {
    if (direct && late_skip(im)) {
        im->edged = 0; im->edge_skipped = 1; g_edge.skip++;
        return;   // no clean-edge shortcut until a real upload takes the baseline
    }
    struct rusage a, b;
    int ok = !getrusage(RUSAGE_THREAD, &a);
    uint64_t t = now_ns();
    img_edges_take(im);
    uint64_t dt = now_ns() - t;
    if (ok && !getrusage(RUSAGE_THREAD, &b)) {
        atomic_fetch_add_explicit(&g_late_edge_us, cpu_us(&b) - cpu_us(&a), memory_order_relaxed);
        atomic_fetch_add_explicit(&g_late_edge_maj, b.ru_majflt - a.ru_majflt, memory_order_relaxed);
    }
    atomic_fetch_add_explicit(&g_late_edge_n, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_late_edge_ns, dt, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_first_edge_ns, dt, memory_order_relaxed);
}
static int upload_beside(vka_img *im, const tex_t *t, VkCommandBuffer cb);
// DM_VK_REUP_ASYNC (live, default 1): vka_tex_prepare's re-uploads of textures the CPU wrote only record their copies; the vk-upload helpers read the storage and fill the
// staging, and the part they are recorded in waits for them before it goes to the queue (vka_up_flush). Set while the prepare does them (g_tmu, the replay thread)
static int g_reup_beside;
static int reup_rows(const tex_t *t, uint32_t lv, uint32_t ly, uint8_t *dst, size_t pitch, uint32_t y0, uint32_t y1, uint32_t rows);
int upload_tracked_sync(vka_img *im, const tex_t *t, VkCommandBuffer cb, int first) {   // stamp, protect, then read: a write during the copy is seen at the next check
    uint64_t t0 = first ? now_ns() : 0;
    im->stamp = nvn_dirty_now(); nvn_dirty_protect(t->mem, t->L.size);
    uint64_t t1 = first ? now_ns() : 0;
    // The copy can fault source pages in on the upload helpers before the replay thread hashes the edges.
    // img_edges_take invalidates the baseline if there was a write since the stamp taken above.
    int late_edges = first && compressed(&im->f) && VKA_ENV("DM_VK_FIRST_EDGES_AFTER_UPLOAD", 1);
    if (first) atomic_fetch_add_explicit(&g_first_prot_ns, t1 - t0, memory_order_relaxed);
    int inspect = vka_nan_on() && !im->vpool && !dm_guest_unmapped((uintptr_t)t->mem, t->L.size);
    if (inspect) { first_read(); im->hash = mem_hash(t->mem, t->L.size); }
    if (first && mip_moves && mip_restore(im, cb)) { img_edges_forget(im); return 1; }
    uint8_t *c = im->vpool ? NULL : gw_content(t->mem, t->L.size, &im->gw_seen);   // (a sparse pool's storage is read through its page table: upload_)
    int overlay = c != NULL;
    // Check completion before hashing. A write that just landed is part of
    // the upload. For a pending write, guest memory is still the old image.
    if (overlay) img_edges_forget(im);
    else if (!late_edges) {
        uint64_t start = first ? now_ns() : 0;
        img_edges_take(im);
        if (first) atomic_fetch_add_explicit(&g_first_edge_ns, now_ns() - start, memory_order_relaxed);
    }
    if (!c && !im->vpool && !unmapped_content(t, &c)) return 0;
    if (vka_grid_enabled) grid_source(im, t, c, overlay, first);
    int direct = !c, ok;
    if (c) { tex_t tc = *t; tc.mem = c; ok = upload(im, &tc, cb); free(c); g_gw_over++; } else ok = upload(im, t, cb);
    if (late_edges && !overlay) late_hash(im, direct);
    if (inspect) { im->head = mem_hash(t->mem, t->L.size < 64 ? t->L.size : 64); im->up_fence = vka_fence_last() + 1;
        if (!im->snap) im->snap = malloc(256); if (im->snap) memcpy(im->snap, t->mem, t->L.size < 256 ? t->L.size : 256); }
    return ok;
}
void upload_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb, int first) {
    im->up_rp = vka_rp_fence();
    if ((first || g_reup_beside) && upload_beside(im, t, cb)) return;
    upload_tracked_sync(im, t, cb, first);
}
int upload_fill(vka_img *im, const tex_t *t, VkCommandBuffer cb) {   // the same without tracking (ST_FILL)
    uint8_t *c = im->vpool ? NULL : gw_content(t->mem, t->L.size, &im->gw_seen);
    if (!c && !im->vpool && !unmapped_content(t, &c)) return 0;
    if (c) { tex_t tc = *t; tc.mem = c; int ok = upload(im, &tc, cb); free(c); g_gw_over++; return ok; }
    return upload(im, t, cb);
}
// A linear 2D texture of one level and layer whose pages the CPU wrote between byte lo and hi of its storage: only those rows again (Donkey Kong Bananza's glyph cache,
// 1024x8192 R8: the whole 8 MB was deswizzled and copied each time a glyph was rasterized into it). 0 = not such a texture (the caller uploads all of it)
static int upload_rows_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb, size_t lo, size_t hi, uint64_t stamp) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    if (!(im->is_video || (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) || im->levels > 1 || im->layers > 1 || im->depth > 1 || f->kind >= 3) return 0;
    uint32_t bx = (im->w + f->bw - 1) / f->bw, by = (im->h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb, st = im->d.stride ? im->d.stride : d->stride ? d->stride : pitch;
    if (st < pitch) return 0;
    uint32_t r0 = (uint32_t)(lo / st), r1 = (uint32_t)((hi + st - 1) / st); if (r1 > by) r1 = by;
    if (r0 >= r1) r0 = 0, r1 = by;
    // Only the whole upload merges pending buffer writes with CPU edits.
    // A plain row copy could undo a fill already applied to this image.
    uintptr_t a = (uintptr_t)t->mem;
    for (int i = 0; i < g_ngw; i++) {
        const gw_t *w = &g_gw[i];
        if (w->hi <= a || w->lo >= a + t->L.size) continue;
        if (w->kind != GW_OPAQUE && !(w->kind == GW_COPY && w->data)) return 0;
    }
    uint64_t start = now_ns();
    im->stamp = stamp; nvn_dirty_protect(t->mem, t->L.size);
    img_edges_take(im);
    vka_span s; if (!vka_scratch(pitch * (r1 - r0), 16, &s)) return 1;
    // Match full uploads at guest holes. Gather only dirty texels into staging, omitting stride padding.
    const uint8_t *src = t->mem + (size_t)r0 * st;
    size_t rows = r1 - r0;
    // A fresh edge hash already checked every storage page.
    int holes = !im->edged && dm_guest_unmapped((uintptr_t)src, (rows - 1) * st + pitch) != 0;
    if (!holes && pitch == st) {
        memcpy(s.ptr, src, rows * pitch);
    } else if (!holes) {
        for (uint32_t y = r0; y < r1; y++) memcpy(s.ptr + (size_t)(y - r0) * pitch, t->mem + (size_t)y * st, pitch);
    } else if (pitch == st) {
        dm_guest_read_mapped(s.ptr, (uintptr_t)src, rows * pitch);
    } else {
        for (size_t y = 0; y < rows; y++) dm_guest_read_mapped(s.ptr + y * pitch, (uintptr_t)(src + y * st), pitch);
    }
    uint32_t y0 = r0 * f->bh, y1 = r1 * f->bh > im->h ? im->h : r1 * f->bh;
    VkBufferImageCopy c = {s.off, bx * f->bw, (r1 - r0) * f->bh, {im->aspect, 0, 0, 1}, {0, (int32_t)y0, 0}, {im->w, y1 - y0, 1}};
    vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    if (vka_atlas_on()) atlas_event(im->serial, AO_UPLOAD);
    if (vka_picture_trace(im->w)) VLOG("[codec-trace] rows frame=%llu tex=%llu mem=%p rows=%u..%u pitch=%zu ns=%llu",
        (unsigned long long)vka_frame(), (unsigned long long)t->serial, (const void *)t->mem, r0, r1, st, (unsigned long long)now_ns());
    // This path returns before the whole-image and band counters. Count only rows recorded, without stride padding.
    atomic_fetch_add_explicit(&g_up_ns, now_ns() - start, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_up_bytes, pitch * rows, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_row_reups, 1, memory_order_relaxed);
    return 1;
}
// A dense block-linear 2D texture whose pages the CPU wrote since im->stamp (old): only the bands (one row of GOB blocks, one range of the storage) with a written page
// (within lo..hi) are deswizzled and copied, runs of them through scratch memory, as upload_sparse_parts does. Splatoon Raiders keeps an 8192x8192 BC5 texture (85.3 MiB with its levels)
// in memory beside data the CPU writes every frame: the whole texture was deswizzled and copied 9-10 times a frame (850 MB, 255 ms) for a few 64 KiB blocks. DM_VK_BANDS=0 = whole
// texture again. 0 = not such a texture, or content the GPU has pending writes over (the caller uploads all of it)
static int upload_bands_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb, size_t lo, size_t hi, uint64_t stamp) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    if (!VKA_ENV("DM_VK_BANDS", 1) || im->vpool || im->m.z || im->is_video || vka_nan_on() || f->kind >= 3 || d->target == NVN_TEXTURE_TARGET_3D || im->depth > 1 ||
        (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || im->L.size < (1u << 20)) return 0;
    uint64_t seen; uint8_t *c = gw_content(t->mem, t->L.size, &seen);
    if (c) { free(c); return 0; }
    if (dm_guest_unmapped((uintptr_t)t->mem, t->L.size)) return 0;   // let the full upload gather the pages once
    // Only a full upload can acknowledge GPU writes outside the CPU-dirty bands.
    uint64_t old = im->stamp;
    im->stamp = stamp; nvn_dirty_protect(t->mem, t->L.size);
    img_edges_take(im);
    uint64_t up = 0;
    uint8_t *bst = NULL; uint32_t bst_cap = 0;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb;
        uint32_t tl = lv + im->base;   // (the texture's level: image level lv is texture level lv + base, a soft texture's)
        uint32_t band_rows = by; uint64_t band_bytes = 0;
        if (nvn_deswizzle_block_rows(d, tl) != (int)by || nvn_deswizzle_bands(d, tl, &band_rows, &band_bytes)) band_rows = by, band_bytes = 0;
        for (uint32_t ly = 0; ly < im->layers; ly++) {
            uint64_t off, len; sub_range(d, &im->L, tl, ly, &off, &len);
            if (!len || off + len <= lo || off >= hi) continue;
            uint32_t nb = band_bytes ? (by + band_rows - 1) / band_rows : 1;
            if (bst_cap < nb) { free(bst); bst_cap = nb; if (!(bst = malloc(bst_cap))) { bst_cap = 0; return 0; } }
            int any = 0;
            for (uint32_t k = 0; k < nb; k++) {
                uint64_t bo = band_bytes ? (uint64_t)k * band_bytes : 0, bl = band_bytes ? (bo < len ? (len - bo < band_bytes ? len - bo : band_bytes) : 0) : len;
                if (!bl || off + bo + bl <= lo || off + bo >= hi) { bst[k] = 0; continue; }
                bst[k] = nvn_dirty_since_span(im->span, t->mem + off + bo, bl, old); any |= bst[k];
            }
            if (!any) continue;
            for (uint32_t k = 0, k1; k < nb; k = k1) {
                k1 = k + 1;
                if (!bst[k]) continue;
                size_t maxrun = 16u << 20; if (maxrun < (size_t)band_rows * pitch) maxrun = (size_t)band_rows * pitch;
                while (k1 < nb && (size_t)(k1 + 1 - k) * band_rows * pitch <= maxrun && bst[k1]) k1++;
                if (!band_bytes) k1 = nb;
                uint32_t y0 = k * band_rows, y1 = k1 * band_rows < by ? k1 * band_rows : by;
                size_t sz = (size_t)(y1 - y0) * pitch;
                vka_span s; if (!vka_scratch(sz, 16, &s)) { free(bst); return 0; }
                if (!(g_reup_beside && reup_rows(t, tl, ly, s.ptr - (size_t)y0 * pitch, pitch, y0, y1, by)) && nvn_deswizzle_rows(d, tl, ly, t->mem, s.ptr - (size_t)y0 * pitch, pitch, y0, y1)) {
                    VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target); free(bst); return 0; }
                uint32_t py0 = y0 * f->bh, py1 = y1 * f->bh > h ? h : y1 * f->bh;
                VkBufferImageCopy cp = {s.off, bx * f->bw, (y1 - y0) * f->bh, {im->aspect, lv, ly, 1}, {0, (int32_t)py0, 0}, {w, py1 - py0, 1}};
                vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
                if (!up && vka_atlas_on()) atlas_event(im->serial, AO_UPLOAD);
                up += sz;
                if (!(cb = vka_up_point(cb))) { free(bst); return 0; }
            }
        }
    }
    free(bst);
    if (up) block_changed(im);
    atomic_fetch_add_explicit(&g_up_bytes, up, memory_order_relaxed);
    return 1;
}
const uint8_t k_astc_zero[16] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
// Zero texels without staging: a buffer of zero blocks (first half) and of ASTC's zero blocks (second half), the source of every unmapped part of a sparse texture
enum { ZHALF = 2 << 20 };
static VkBuffer g_zbuf;
static int g_zstate;   // 0 not tried, 1 made, -1 failed
static int zero_src(void) {
    if (g_zstate) return g_zstate > 0;
    g_zstate = -1;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 2 * ZHALF, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkBuffer b; VkDeviceMemory m = VK_NULL_HANDLE; void *p = NULL;
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &b)) return 0;
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &m) || vk.vkBindBufferMemory(V.dev, b, m, 0) || vk.vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)) {
        VRED("zero texel buffer not made: unmapped parts of sparse textures go through scratch memory"); if (m) vk.vkFreeMemory(V.dev, m, NULL); vk.vkDestroyBuffer(V.dev, b, NULL); return 0; }
    memset(p, 0, ZHALF);
    for (size_t k = 0; k < ZHALF; k += 16) memcpy((uint8_t *)p + ZHALF + k, k_astc_zero, 16);
    vk.vkUnmapMemory(V.dev, m);
    g_zbuf = b; g_zstate = 1; return 1;
}
// Block rows [y0, y1) of slices [z0, z1) (a 2D image: 0, 1) of image level i, layer ly (w x h texels, bx blocks a row, pitch bytes a row) as zero texels from the zero buffer:
// 0 = not done (no buffer, or a row wider than it), the caller zeroes them through scratch memory. A region is as many slices of the rows as the buffer holds
int zero_rows(vka_img *im, VkCommandBuffer cb, uint32_t i, uint32_t ly, uint32_t w, uint32_t h, uint32_t bx, size_t pitch, uint32_t y0, uint32_t y1, uint32_t z0, uint32_t z1) {
    const vka_fmt *f = &im->f; uint32_t per = (uint32_t)(ZHALF / pitch);
    if (!per || !zero_src()) return 0;
    uint32_t zper = y1 - y0 <= per ? per / (y1 - y0 ? y1 - y0 : 1) : 1;
    VkBufferImageCopy rg[64]; uint32_t n = 0;
    for (uint32_t z = z0; z < z1; z += zper) for (uint32_t y = y0; y < y1; y += per) {
        uint32_t ye = y + per < y1 ? y + per : y1, py0 = y * f->bh, py1 = ye * f->bh > h ? h : ye * f->bh, ze = z + zper < z1 ? z + zper : z1;
        rg[n++] = (VkBufferImageCopy){is_astc(f->vk) ? ZHALF : 0, bx * f->bw, 0, {im->aspect, i, ly, 1}, {0, (int32_t)py0, (int32_t)z}, {w, py1 - py0, ze - z}};
        if (n == 64) { vk.vkCmdCopyBufferToImage(cb, g_zbuf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg); n = 0; }
    }
    if (n) vk.vkCmdCopyBufferToImage(cb, g_zbuf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg);
    return 1;
}
// Image level i is bound tile by tile, and its bands are its rows of 64 KB tiles (one band = one tile high, tiles across x 64 KB): 1. A tiled level whose bands are not that
// shape (never seen) has all its tiles bound and is uploaded as a dense one
int res_level(vka_img *im, uint32_t i, uint32_t band_rows, uint64_t band_bytes) {
    if (!im->rs || i >= vks_tiled(im->rs)) return 0;
    uint32_t ntx = rs_ntx(im, i), h = im->h >> i ? im->h >> i : 1, nty = (h + im->rs_th - 1) / im->rs_th;
    if (band_rows * im->f.bh == im->rs_th && band_bytes == (uint64_t)ntx * 0x10000) return 1;
    VRED_ONCE("sparse texture serial %llu level %u: bands of %u block rows / %llu bytes are not rows of %ux%u tiles: the level is bound whole", (unsigned long long)im->serial, i + im->base,
              band_rows, (unsigned long long)band_bytes, im->rs_tw, im->rs_th);
    for (uint32_t ly = 0; ly < im->layers; ly++) for (uint32_t ty = 0; ty < nty; ty++) for (uint32_t tx = 0; tx < ntx; tx++) vks_tile(im->rs, i, ly, tx, ty, 1);
    return 0;
}
// The bound tiles of bands [k, k1) of image level i, layer ly from staging s (rows from block row y0 at pitch): one copy region per run of bound tiles in a band
void copy_bound(vka_img *im, VkCommandBuffer cb, const vka_span *s, uint32_t i, uint32_t ly, uint32_t w, uint32_t h, size_t pitch, uint32_t band_rows, uint32_t k, uint32_t k1, uint32_t y0) {
    const vka_fmt *f = &im->f; uint32_t ntx = rs_ntx(im, i), bx = (w + f->bw - 1) / f->bw;
    VkBufferImageCopy rg[32]; uint32_t n = 0;
    for (uint32_t kk = k; kk < k1; kk++) {
        uint32_t r0 = kk * band_rows, py0 = r0 * f->bh; if (py0 >= h) break;
        uint32_t py1 = (r0 + band_rows) * f->bh > h ? h : (r0 + band_rows) * f->bh;
        for (uint32_t tx = 0, t1; tx < ntx; tx = t1 + 1) {
            for (t1 = tx; t1 < ntx && vks_tile_bound(im->rs, i, ly, t1, kk); t1++) {}
            if (t1 == tx) continue;
            uint32_t px0 = tx * im->rs_tw, px1 = t1 * im->rs_tw > w ? w : t1 * im->rs_tw;
            rg[n++] = (VkBufferImageCopy){s->off + (VkDeviceSize)(r0 - y0) * pitch + (VkDeviceSize)(px0 / f->bw) * f->bpb, bx * f->bw, (py1 - py0 + f->bh - 1) / f->bh * f->bh,
                                          {im->aspect, i, ly, 1}, {(int32_t)px0, (int32_t)py0, 0}, {px1 - px0, py1 - py0, 1}};
            if (n == 32) { vk.vkCmdCopyBufferToImage(cb, s->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg); n = 0; }
        }
    }
    if (n) vk.vkCmdCopyBufferToImage(cb, s->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg);
}

// Guest storage → image: every level and layer deswizzled (block-linear) or copied by rows (LINEAR, pitch d.stride) into scratch memory, then one copy per piece
static int upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes);
#include "vka_uprun.h"
// Large block-linear uploads deswizzled on several threads (DM_VK_UPLOAD_MT, live: helper threads, default 3, 0 = on the calling thread only): a texture's pieces (each level
// and layer) are cut into runs of block rows (nvn_deswizzle_rows, at least ~64 KB each) that the helpers and the calling thread take in turn; the copies are recorded after
// all of them, in the same order as before. Only uploads of at least DM_VK_UPLOAD_MT_MIN bytes (default 256 KB): the first uploads of a level's textures came in loading
// frames, 1-93 textures a frame, all deswizzled on the replay thread one after another
#include "vka_upmt.h"   // the parts, their helper threads and the back-off after a late helper; whole uploads beside the recording
static up_job *g_up_job;   // set by upload_beside around upload(): upload_mt fills it and queues it (g_tmu, the replay thread)
typedef struct up_piece {
    vka_span s;
    uint32_t lv, ly, w, h, z, bx, by;
    size_t pitch;
    _Atomic int bad;
    uint32_t run;   // layers from this one on in one staging span
} up_piece;
// A group ends on a complete run. Every helper must finish before the batch can
// release its staging. Only the small asynchronous case hands off the parts array.
static uint64_t upload_group(vka_img *im, const tex_t *t, VkCommandBuffer cb, up_piece *pc, uint32_t k,
                             up_part *parts, uint32_t np, uint64_t size, up_job *job) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    int fail = 0;
    if (np) first_read();   // staging ready: dispatch the reads to the helpers and the caller
    if (job) {
        for (uint32_t i = 0; i < np; i++) parts[i].bad = NULL;
        job->p = parts; job->n = np; up_job_queue(job); g_up_job = NULL;
    } else if (np && !up_parallel(parts, np, size, &fail)) {
        for (uint32_t i = 0; i < np; i++) {
            up_part *a = &parts[i];
            if (nvn_deswizzle_rows(a->d, a->lv, a->ly, a->src, a->dst, a->pitch, a->y0, a->y1))
                fail = *a->bad = 1;
        }
    }
    // A piece that could not be deswizzled ends the upload there, as on the serial path: the pieces before it are copied, it and those after it are not
    if (fail) VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target);
    uint64_t bytes = 0;
    for (uint32_t i = 0, n; i < k; i += n) {
        up_piece *q = &pc[i];
        for (n = 0; n < q->run && i + n < k && !atomic_load(&q[n].bad); n++) {}
        if (!n) break;
        VkBufferImageCopy c = {q->s.off, q->bx * f->bw, q->by * f->bh, {im->aspect, q->lv, q->ly, n}, {0, 0, 0}, {q->w, q->h, q->z}};
        vk.vkCmdCopyBufferToImage(cb, q->s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        if (vka_grid_enabled && !q->lv && !q->ly) grid_upload(im, q->s.ptr, q->pitch * q->by * q->z);
        bytes += (uint64_t)q->pitch * q->by * q->z * n;
        if (n < q->run && i + n < k) break;
    }
    return bytes;
}
// The block-linear pieces of a texture of at least DM_VK_UPLOAD_MT_MIN bytes, deswizzled in parallel into their scratch spans and copied; 1 = complete, -1 = incomplete, 0 = not taken (the serial path does it)
static int upload_mt(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    if (vka_nan_on() || im->is_video || (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || f->kind >= 3) return 0;
    uint64_t total = 0; uint32_t npieces = im->levels * im->layers;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        total += (uint64_t)((w + f->bw - 1) / f->bw) * f->bpb * ((h + f->bh - 1) / f->bh) * z * im->layers;
    }
    up_job *job = g_up_job;
    int minb = job ? 1 : VKA_ENV("DM_VK_UPLOAD_MT_MIN", 256 << 10);
    if (job && total >= UPMT_SMALL) return 0;   // (a large one is spread over the helpers at once, not one helper's)
    if (total < (uint64_t)(minb > 0 ? minb : 1) || npieces > 4096 || VKA_ENV("DM_VK_UPLOAD_MT", 3) <= 0) return 0;
    up_piece *pc = malloc(npieces * sizeof *pc); up_part *parts = NULL; uint32_t np = 0, cap = 0;
    if (!pc) return 0;
    uint32_t k = 0;
    // A failed restart may continue on the replay buffer only outside a render pass.
    int loading = total > STAGE_BYTES && vka_load_staging();
    int split = loading && !job && vka_scr_up && !vka_rp_is_open();
    unsigned sent = 0;
    uint64_t scratch = 0;
    uint64_t group = 0, bytes = 0;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb, piece = pitch * by * z;
        int rows = nvn_deswizzle_block_rows(d, lv + im->base);   // (the texture's level: image level lv is texture level lv + base, a soft texture's)
        if (rows < 0 || (uint32_t)rows != by) goto decline;
        for (uint32_t ly = 0, run = 0; ly < im->layers; ly++, run--, k++) {
            int start = !run;
            if (start) {
                run = vur_layers(piece, im->layers - ly);
                if (split && group && group + piece * run > STAGE_BYTES) {
                    uint64_t copied = upload_group(im, t, cb, pc, k, parts, np, group, NULL);
                    bytes += copied;
                    uint64_t used = vka_scratch_bytes(NULL);
                    if (used > scratch) scratch = used;
                    VkCommandBuffer prev = cb;
                    if (copied != group || !(cb = vka_up_next(cb, piece * run))) goto done;
                    if (cb != prev) sent++;
                    // The previous spans may already have retired. Start the next group from scratch.
                    k = np = 0; group = 0;
                    if (!vka_scr_up) split = 0;
                }
            }
            up_piece *q = &pc[k]; *q = (up_piece){{0}, lv, ly, w, h, z, bx, by, pitch, 0, 0};
            if (!start) q->s = (vka_span){q[-1].s.buf, q[-1].s.ptr + piece, q[-1].s.off + piece};
            else if (!vka_scratch(piece * run, 16, &q->s)) goto cut;
            group += piece;
            q->run = run;
            // Runs of block rows of at least ~64 KB (all slices of a 3D level in each)
            uint32_t per = (uint32_t)((65536 + pitch * z - 1) / (pitch * z)); if (!per) per = 1;
            for (uint32_t y = 0; y < by; y += per) {
                if (np == cap) {
                    cap = cap ? cap * 2 : 64;
                    up_part *n2 = realloc(parts, cap * sizeof *parts);
                    if (!n2) goto decline;
                    parts = n2;
                }
                parts[np++] = (up_part){job ? &job->d : d, t->mem, q->s.ptr, pitch, lv + im->base, ly, y, y + per < by ? y + per : by, &q->bad};
            }
        }
    }
cut:
    bytes += upload_group(im, t, cb, pc, k, parts, np, group, job);
    if (job) parts = NULL;
done:
    free(parts); free(pc);
    if (loading) {
        // The device can still own earlier groups. Sample all staging at group
        // boundaries, including the case where the upload could not be split.
        static unsigned count;   // replay thread
        unsigned n = ++count;
        if (n <= 4 || !(n & (n - 1)) || VKA_ENV("DM_VK_RAM_SAVER_DIAG", 0)) {
            uint64_t used = vka_scratch_bytes(NULL);
            VLOGQ(mem, "RAM saver load upload #%u: serial %llu, %.1f/%.1f MiB, %u early batches, scratch up to %.1f MiB",
                  n, (unsigned long long)im->serial, bytes / 1048576.0, total / 1048576.0, sent, (used > scratch ? used : scratch) / 1048576.0);
        }
    }
    if (bytes != total) im->mip_pgen = 0;   // Never write uninitialized levels back to the pool.
    *nbytes = bytes;
    return bytes == total ? 1 : -1;
decline:
    if (bytes) goto done;   // No serial restart after a copy was recorded.
    free(parts); free(pc);
    return 0;
}
void vka_tex_first_stats(uint64_t out[9]) {   // vka_perf.c's long-frame line: first contents' write protection, edge hashes, upload batch; new images' minor faults; upload_mt's wait; late edges (count, wall ns, CPU us, major faults)
    out[0] = atomic_load_explicit(&g_first_prot_ns, memory_order_relaxed); out[1] = atomic_load_explicit(&g_first_edge_ns, memory_order_relaxed);
    out[2] = atomic_load_explicit(&g_first_batch_ns, memory_order_relaxed); out[3] = atomic_load_explicit(&g_new_min, memory_order_relaxed);
    out[4] = atomic_load_explicit(&g_upmt_wait_ns, memory_order_relaxed);
    out[5] = atomic_load_explicit(&g_late_edge_n, memory_order_relaxed); out[6] = atomic_load_explicit(&g_late_edge_ns, memory_order_relaxed);
    out[7] = atomic_load_explicit(&g_late_edge_us, memory_order_relaxed); out[8] = atomic_load_explicit(&g_late_edge_maj, memory_order_relaxed);
}
// A new tracked texture's whole upload handed to a helper: its staging and its copies are recorded into the upload batch here, its storage is protected and read there, before the
// batch goes to the queue (vka_tex_uploads_wait). Only the plain case; 1 = queued, 0 = the caller uploads it here and now. Callers hold g_tmu
static int upload_beside(vka_img *im, const tex_t *t, VkCommandBuffer cb) {
    if ((!vka_scr_up && !g_reup_beside) || !VKA_ENV("DM_VK_UPLOAD_ASYNC", 1) || im->vpool || im->half || im->m.z || im->is_video || !im->span || mip_moves || vka_nan_on() || vka_grid_enabled || vka_atlas_on() ||
        t->L.size >= 2 * UPMT_SMALL || !up_job_ready()) return 0;
    uint8_t *c = gw_content(t->mem, t->L.size, &im->gw_seen);
    if (c || dm_guest_unmapped((uintptr_t)t->mem, t->L.size)) { free(c); return 0; }   // (its content is not simply its storage)
    up_job *j = calloc(1, sizeof *j); if (!j) return 0;
    j->d = t->d; j->mem = t->mem; j->len = t->L.size; j->span = im->span; j->chain = im->mip_pgen && mip_candidate(im);
    img_edges_forget(im);
    if (!g_reup_beside && compressed(&im->f) && late_skip(im)) { im->edge_skipped = 1; g_edge.skip++; } else j->edges = 1;
    j->stamp = im->stamp = nvn_dirty_now();   // before the protection, as upload_tracked
    g_up_job = j; upload(im, t, cb);
    if (g_up_job) { g_up_job = NULL; free(j); return 0; }
    im->up_job = j;
    return 1;
}
// The job behind the image's first upload, if any: its edge hashes taken over (keep; waits until it is done) or not
void up_settle(vka_img *im, int keep) {
    up_job *j = im->up_job; if (!j) return;
    im->up_job = NULL;
    if (keep) {
        up_jobs_wait(j, 1);
        if (j->bad) im->mip_pgen = 0;   // never write uninitialized levels back to the pool
        im->edged = j->edged; im->edge_h[0] = j->edge_h[0]; im->edge_h[1] = j->edge_h[1];
    }
    up_job_drop(j);
}
static int reup_rows(const tex_t *t, uint32_t lv, uint32_t ly, uint8_t *dst, size_t pitch, uint32_t y0, uint32_t y1, uint32_t rows) {   // 1 = the helpers' (up_rows_end after the last)
    return nvn_deswizzle_block_rows(&t->d, lv) == (int)rows && up_rows_add(&t->d, t->mem, t->L.size, lv, ly, dst, pitch, y0, y1);
}
// One level of one layer again, for an image whose other levels stay (vka_texdrawn.c). *cb: where the upload goes on, NULL once none can; upload_levels_end after the last
int upload_level(vka_img *im, const tex_t *t, VkCommandBuffer *cb, uint32_t lv, uint32_t ly) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f; uint32_t w = vka_img_mip_dim(im->w, lv), h = vka_img_mip_dim(im->h, lv), z = d->target == NVN_TEXTURE_TARGET_3D ? vka_img_mip_dim(im->depth, lv) : 1;
    uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb; vka_span s;
    if (!vka_scratch(pitch * by * z, 16, &s)) return 0;
    if (!(z == 1 && g_reup_beside && reup_rows(t, lv + im->base, ly, s.ptr, pitch, 0, by, by)) && nvn_deswizzle(d, lv + im->base, ly, t->mem, s.ptr, pitch)) {
        VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle of one level", (unsigned long long)t->serial, d->format, d->target); return 0; }
    block_changed(im);
    VkBufferImageCopy c = {s.off, bx * f->bw, by * f->bh, {im->aspect, lv, ly, 1}, {0, 0, 0}, {w, h, z}};
    vk.vkCmdCopyBufferToImage(*cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    atomic_fetch_add_explicit(&g_up_bytes, pitch * by * z, memory_order_relaxed);
    *cb = vka_up_point(*cb);
    return 1;
}
void upload_levels_end(vka_img *im, const tex_t *t) { up_rows_end((size_t)VKA_ENV("DM_VK_UPLOAD_MT_MIN", 256 << 10)); vka_late_host_tex(t->serial, t->mem, t->L.size); }
void vka_tex_uploads_wait(void) { up_batch_wait(); }   // vka_dev.c vka_up_flush, before the batch goes to the queue
void vka_tex_uploads_done(void) { up_jobs_wait(NULL, 0); }   // hle_nvn.c nvnMemoryPoolFinalize, on the game's thread: helpers read pool storage without nvn_pool_use, which the replay thread held when it queued them
int upload(vka_img *im, const tex_t *t, VkCommandBuffer cb) {   // (callers hold g_tmu)
    if (im->half) return 0;   // (a half-size shadow map: the GPU's content only)
    block_changed(im);
    if (im->m.z) img_own(im, cb);   // a CPU write into a zero-shared image's storage (vka_tex_prepare): memory of its own before the upload
    uint64_t t0 = now_ns(), nb = 0; int ok = upload_(im, t, cb, &nb);
    if (!im->vpool && nb) vka_late_host_tex(t->serial, t->mem, t->L.size);
    if (vka_atlas_on() && nb) atlas_event(im->serial, AO_UPLOAD);
    if (touch_active()) g_touch.ns += now_ns() - t0;
    if (vka_picture_trace(im->w)) VLOG("[codec-trace] upload frame=%llu tex=%llu mem=%p src=%p %ux%u fmt=%#x pitch=%u video=%d gen=%llu bytes=%llu ns=%llu..%llu",
        (unsigned long long)vka_frame(), (unsigned long long)t->serial, (const void *)im->mem, (const void *)t->mem, im->w, im->h, t->d.format, im->d.stride,
        im->is_video, (unsigned long long)im->vgen, (unsigned long long)nb, (unsigned long long)t0, (unsigned long long)now_ns());
    atomic_fetch_add_explicit(&g_up_ns, now_ns() - t0, memory_order_relaxed); atomic_fetch_add_explicit(&g_up_bytes, nb, memory_order_relaxed);
    return ok;
}
// Guest storage → image: every level and layer deswizzled (block-linear) or copied by rows (LINEAR, pitch d.stride) into scratch memory, then one copy per piece
static int upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {
    int mt = im->vpool ? 0 : upload_mt(im, t, cb, nbytes);
    if (g_up_job) return 0;   // (not a shape for a job: upload_beside gives it back to upload_tracked)
    if (mt) return mt > 0;   // (a sparse pool's storage is read through its page table below, never at its address)
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    int linear = im->is_video || (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)), is3d = d->target == NVN_TEXTURE_TARGET_3D;
    if (f->kind >= 3) { VRED_ONCE("depth / stencil textures are not uploaded from guest memory yet (format %#x)", d->format); return 0; }
    if (linear && (im->levels > 1 || im->layers > 1 || is3d)) { VRED_ONCE("linear texture with levels or layers (format %#x %ux%u): only level 0 uploaded", d->format, d->width, d->height); }
    uint64_t bytes = 0;
    // A sparse pool's texture: gathered from its page table by bands, unmapped ones as zero texels (until 2026-11-03 a copy of its whole range was made first)
    if (im->vpool) { if (!im->vbind) upload_sparse_parts(im, cb, 0, 0, 1, 0); return 0; }   // (a GPU-written one's content is the GPU's: sparse_bind)
    uint8_t *part = NULL; const uint8_t *src = t->mem;
    for (uint32_t lv = 0; lv < (linear ? 1 : im->levels); lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh;
        size_t pitch = (size_t)bx * f->bpb, piece = pitch * by * z;
        vka_span rs = {0};
        for (uint32_t ly = 0, n = 0, at = 0; ly < (linear ? 1 : im->layers); ly++, at++) {   // n: the layers of this span, copied in one region after the last of them
            if (at == n && (at = 0, !vka_scratch(piece * (n = linear ? 1 : vur_layers(piece, im->layers - ly)), 16, &rs))) { im->mip_pgen = 0; free(part); return 0; }
            vka_span s = {rs.buf, rs.ptr + at * piece, rs.off + at * piece};
            if (!lv && !ly) first_read();
            if (linear) { size_t st = im->d.stride ? im->d.stride : d->stride ? d->stride : pitch; for (uint32_t y = 0; y < by; y++) memcpy(s.ptr + y * pitch, src + y * st, pitch); }
            else if (nvn_deswizzle(d, lv + im->base, ly, src, s.ptr, pitch)) { VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target); im->mip_pgen = 0; free(part); return 0; }   // (image level lv is texture level lv + base: a soft texture's; a sparse pool's go above)
            if (d->format >= 0x79 && d->format <= 0x94 && vka_nan_on()) {   // DM_VK_NANSCAN: all-zero blocks of ASTC textures (an all-zero ASTC block is an error block)
                uint64_t zb = 0, nb = piece / 16; for (uint64_t k = 0; k < nb; k++) if (!mem_any(s.ptr + 16 * k, 16)) zb++;
                const char *dm = getenv("DM_VK_NANSCAN_DUMP"); static _Atomic int nd;   // <format>x<w>: level 0 of such textures written to DM_TEMP (diagnostic, at most 64)
                if (dm && lv == 0 && ly == 0 && (int)strtol(dm, NULL, 16) == d->format && (uint32_t)atoi(strchr(dm, 'x') ? strchr(dm, 'x') + 1 : "0") == im->w && atomic_fetch_add(&nd, 1) < 64) {
                    char fn[512]; snprintf(fn, sizeof fn, "%s/nan-%llu-%#x-%ux%u.blk", getenv("DM_TEMP") ? getenv("DM_TEMP") : "/data/local/tmp", (unsigned long long)t->serial, d->format, w, h);
                    FILE *fo = fopen(fn, "wb"); if (fo) { fwrite(s.ptr, 1, piece, fo); fclose(fo); VLOG("NaN scan: level 0 of serial %llu written to %s", (unsigned long long)t->serial, fn); }
                }
                static _Atomic int nz; if (zb && atomic_fetch_add(&nz, 1) < 64) VLOG("NaN scan: upload of serial %llu format %#x level %u layer %u: %llu of %llu blocks all zero (storage %p)", (unsigned long long)t->serial, d->format, lv, ly, (unsigned long long)zb, (unsigned long long)nb, (const void *)t->mem);
            }
            if (vka_grid_enabled && !lv && !ly) grid_upload(im, s.ptr, piece);
            if (at + 1 < n) continue;
            VkBufferImageCopy c = {rs.off, bx * f->bw, by * f->bh, {im->aspect, lv, ly - at, n}, {0, 0, 0}, {w, h, z}};
            vk.vkCmdCopyBufferToImage(cb, rs.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            bytes += (uint64_t)piece * n;
            if (!(cb = vka_up_point(cb))) { im->mip_pgen = 0; free(part); *nbytes = bytes; return 0; }
        }
    }
    free(part);
    *nbytes = bytes;
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOGQ(tex, "texture serial %llu %ux%u format %#x: %llu bytes uploaded from guest memory", (unsigned long long)t->serial, im->w, im->h, d->format, (unsigned long long)bytes);
    return !linear || (im->levels == 1 && im->layers == 1 && !is3d);
}
// DM_VK_IMG_WATCH=<serial>[,<serial>…] (diagnostic, live): every frame's GPU writes to those images, with the write's site (who writes a GPU-baked image when it should not)
extern _Atomic uint32_t vka_env_gen;
// DM_VK_REUP_LOG=<n> (diagnostic, live, 0 = off): the first n re-uploads of a tracked image because the CPU wrote its pages since its last upload, one line each: the image,
// the written range, how many frames ago a draw, binding or pool read last used it and how many registered texture IDs name it now (0: no ID names it any more). Caller holds g_tmu
static void reup_log(const vka_img *im, size_t lo, size_t hi) {
    static int logged; int lim = VKA_ENV("DM_VK_REUP_LOG", 0);
    if (logged >= lim) return;
    logged++;
    unsigned nid = 0;
    TREG_EACH(id) { if (!g_treg[id].t.serial) continue; smap_ent *e = map_get(g_treg[id].t.serial); if (e && e->im == im) nid++; }
    uint64_t f = vka_frame();
    VLOG("reup log: frame %llu texture serial %llu %ux%ux%u layers %u format %#x target %d storage %p+%#llx: CPU-written bytes +%#zx..+%#zx re-uploaded; last used %llu frames ago; %u texture IDs name it; refs %d",
         (unsigned long long)f, (unsigned long long)im->serial, im->w, im->h, im->depth, im->layers, im->d.format, im->d.target, (const void *)im->mem, (unsigned long long)im->L.size,
         lo, hi, (unsigned long long)(f > im->last_frame ? f - im->last_frame : 0), nid, im->refs);
}
// Host writes into guest memory (file reads straight into a buffer, decompression, WriteTexels: dm_guest_write_prepare) over the storage of a GPU-drawn image. On the console
// that memory is the texture, so its content is what was written; here the image kept the GPU's content, since a GPU-drawn image does not follow its pages (Kirby Air Riders:
// the menu's vertex lighting images, 4096x36 and 64x17-21 R11G11B10, are baked in place by a compute pass each time the menu loads; without the reset the bake built on the last
// one and the menu went over-lit, then white). Ranges are queued from any thread and matched one prepare later (the hook runs before the write lands).
// DM_VK_GW_HOSTWRITE (live): 0 = log only, 1 = re-upload an image the write covers whole, 2 = re-upload on any overlap (diagnostic)
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len));
#define HW_Q 256
typedef struct { uintptr_t a; size_t n; } hw_rng;
static pthread_mutex_t g_hwq_mu = PTHREAD_MUTEX_INITIALIZER;
static hw_rng g_hwq[HW_Q], g_hwr[HW_Q];
static int g_nhwq, g_nhwr;
static _Atomic int g_hwq_any;
static void hostwrite_note(void *addr, size_t len) {
    if (len < 4096) return;   // ponytail: small host writes (IPC replies, single words) are not texture loads; a smaller texture written that way is not seen
    pthread_mutex_lock(&g_hwq_mu);
    if (g_nhwq < HW_Q) g_hwq[g_nhwq++] = (hw_rng){(uintptr_t)addr, len};
    pthread_mutex_unlock(&g_hwq_mu); atomic_store_explicit(&g_hwq_any, 1, memory_order_release);
}
static void hostwrite_hook_once(void) { dm_guest_write_prep_register(hostwrite_note); }
static void hostwrite_match_locked(VkCommandBuffer cb) {   // (g_tmu held) the ranges queued at the previous prepare against the GPU-drawn images; this prepare's queued for the next
    static pthread_once_t o = PTHREAD_ONCE_INIT; pthread_once(&o, hostwrite_hook_once);
    int nr = g_nhwr;
    int mode = VKA_ENV("DM_VK_GW_HOSTWRITE", 0), lines = VKA_ENV("DM_VK_GW_HOSTWRITE_LOG", 0); static int nl;
    if (nr && (mode || nl < lines)) {   // (by default nothing is asked for: this walked every live image after each file read, for a log nobody read)
        for (int i = 0; i < g_nlive; i++) {
            vka_img *im = g_live[i];
            if (!im->gpu_owned || !im->mem || im->par || im->vpool || img_pool_dead(im)) continue;
            uintptr_t lo = (uintptr_t)im->mem, hi = lo + im->L.size;
            for (int k = 0; k < nr; k++) {
                uintptr_t a = g_hwr[k].a, b = a + g_hwr[k].n; if (b <= lo || a >= hi) continue;
                int full = a <= lo && b >= hi, up = mode >= 2 || (mode == 1 && full);
                if (nl < lines) { nl++; VLOGQ(tex, "host write %#lx+%#zx over GPU-drawn image serial %llu format %#x %ux%u storage %p+%#llx (%s): %s", (unsigned long)a, g_hwr[k].n, (unsigned long long)im->serial, im->d.format, im->w, im->h, (void *)im->mem, (unsigned long long)im->L.size, full ? "whole" : "part", up ? "uploaded from its storage" : "kept (DM_VK_GW_HOSTWRITE)"); }
                if (up) { tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem; nvn_tex_layout(&t.d, &t.L); im->gpu_owned = 0; upload_fill(im, &t, cb); }
                break;
            }
        }
    }
    g_nhwr = 0;
    if (!atomic_exchange_explicit(&g_hwq_any, 0, memory_order_acquire)) return;
    pthread_mutex_lock(&g_hwq_mu); memcpy(g_hwr, g_hwq, (size_t)g_nhwq * sizeof *g_hwq); g_nhwr = g_nhwq; g_nhwq = 0; pthread_mutex_unlock(&g_hwq_mu);
}
static void rel_rewrite_locked(void) {   // the IDs whose slot names a released image (g_rel; g_rel_over: any image not in the maps), written again now (caller holds g_tmu)
    qsort(g_rel, (size_t)g_nrel, sizeof *g_rel, u64_cmp);
    unsigned n = 0, lim = g_ntreg < (int)g_ntex_slots ? (unsigned)g_ntreg : g_ntex_slots;
    for (unsigned id = 1; id < lim; id++) {
        uint64_t ss = vkps_serial(&g_sv[0], id); if (!ss || g_treg[id].img) continue;
        int hit = g_nrel && bsearch(&ss, g_rel, (size_t)g_nrel, sizeof *g_rel, u64_cmp);
        if (!hit && g_rel_over) { smap_ent *se = map_get(ss); hit = !se || !se->im; }
        if (!hit) continue;
        // (named only, not made again here: an ID with no live image gets the null view and a pool read of it asks for its image, "Texture pool reads". Made again at
        // once, Ocarina of Time's pool-only lightmaps, evicted while unused by draws, were remade thousands at a time: 6,700 live images, out of memory, the field froze)
        if (g_tver) atomic_fetch_add_explicit(&g_tver[id], 1, memory_order_release);
        dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, (int)id);
        n++;
    }
    g_rel_n += (uint64_t)g_nrel; g_rel_ids += n;
    static int nl; if (n && nl < 16) { nl++; VLOGQ(pool, "pool slots: %u slots named %d released images%s: written again (%llu images, %llu slots so far; DM_VK_POOL_REL_REWRITE)",
                                                   n, g_nrel, g_rel_over ? " (and more)" : "", (unsigned long long)g_rel_n, (unsigned long long)g_rel_ids); }
    g_nrel = 0; g_rel_over = 0;
}
// A tracked image's written part (bytes lo..hi of its storage) uploaded again. Caller holds g_tmu
static uint64_t g_wbf_up, g_wbf_waits;
static void reup_img_(vka_img *im, VkCommandBuffer cb, size_t lo, size_t hi, uint64_t stamp) {
    int wbf = im->gpu_owned;   // (counted once its pages were found written: DM_VK_WB_FOLLOW's line)
    tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
    reup_log(im, lo, hi);
    if (wbf) { uint64_t k = ++g_wbf_up; if (k <= 4 || !(k & (k - 1))) VLOGQ(tex, "texture serial %llu %ux%u format %#x: the CPU wrote it after its copy-back, its written part uploaded (%llu so far; %llu scans waited for a copy-back; DM_VK_WB_FOLLOW=0 turns this off)",
                                                                 (unsigned long long)im->serial, im->w, im->h, im->d.format, (unsigned long long)k, (unsigned long long)g_wbf_waits); }
    im->up_rp = vka_rp_fence();
    int rows = VKA_ENV("DM_VK_ROWS", 1);
    if (rows && upload_rows_tracked(im, &t, cb, lo, hi, stamp)) return;
    uint64_t t0 = now_ns(); int bands = upload_bands_tracked(im, &t, cb, lo, hi, stamp);
    up_rows_end((size_t)VKA_ENV("DM_VK_UPLOAD_MT_MIN", 256 << 10));
    if (bands) atomic_fetch_add_explicit(&g_up_ns, now_ns() - t0, memory_order_relaxed);   // (the whole upload below adds its own)
    if (bands) { if (g_reup++ < 8) VLOGQ(tex, "texture serial %llu %ux%u format %#x: the bands of its storage that changed re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format); return; }
    upload_tracked(im, &t, cb, 0);
    if (g_reup++ < 8) VLOGQ(tex, "texture serial %llu %ux%u format %#x flags %#x target %d: its storage changed, re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format, im->d.flags, im->d.target);
}
// Only a write confined to shared pages could have been skipped. Without the old hashes a write to the
// texture itself on those pages counts too: an upper bound. This test never supplies a clean verdict.
static void reup_img(vka_img *im, VkCommandBuffer cb) {
    if (img_edges_clean(im) || follow_ends(im)) return;
    // A write outside the bounds during or after the scan must stay dirty for the next prepare.
    uint64_t stamp = nvn_dirty_now();
    size_t lo, hi;
    if (!nvn_dirty_bounds_since(im->span, im->mem, im->L.size, im->stamp, &lo, &hi)) return;
    if (!im->edge_skipped || im->gpu_owned) { reup_img_(im, cb, lo, hi, stamp); return; }
    uintptr_t pg = nvn_dirty_block_bytes(); if (!pg) pg = (uintptr_t)getpagesize();
    uintptr_t a = (uintptr_t)im->mem, ia = (a + pg - 1) & ~(pg - 1), ie = (a + im->L.size) & ~(pg - 1);
    int edge = ie <= ia || !nvn_dirty_since_span(im->span, (const void *)ia, ie - ia, im->stamp);
    uint64_t t = now_ns();
    reup_img_(im, cb, lo, hi, stamp);
    uint64_t dt = now_ns() - t;
    g_edge.dirty++; g_edge.ns += dt;
    if (edge) { g_edge.edge++; g_edge.edge_ns += dt; }
}
// Written images nothing can draw: an image of a texture object the game never finalized, over memory it uses for something else now. A game that streams its areas leaves
// hundreds, and each write into that memory uploaded them again whole: in Ocarina of Time 8 GB of uploads in 12 minutes, up to 550 MB and 9,000 write faults in one frame, of
// which four fifths were such images and parked ones (no texture object at all). One not used for REUP_UNUSED_FRAMES, that only the cache holds and no texture ID names, is
// let go instead; used again, its texture makes a new one from the storage, as after any eviction. A parked one goes at once: its storage is another texture's
enum { REUP_UNUSED_MAX = 256 };   // (more than REUP_UNUSED_MAX in one scan: the rest upload as before; one an ID names is asked about again as many frames later)
static int reup_unused(const vka_img *im, uint64_t done) {
    return im->smap_n && im->refs == (int)im->smap_n && !im->nkids && !im->par && vka_frame() > im->last_frame + REUP_UNUSED_FRAMES && vka_frame() > im->named_frame + REUP_UNUSED_FRAMES
           && vktl_evictable(vka_frame(), im->last_frame, im->holds, 0, im->is_video, im->last_fence && done < im->last_fence, 0);
}
// The prepare's parts for the [longframe] line, cumulative ns (replay thread only): waiting for the pools' and the image table's locks; what comes before the scan of the live
// images (evictions, WriteTexels, done GPU writes); the scan with its re-uploads; the pool's slots (with the images made for them), and how many slots
static uint64_t g_prep_part[5];
void vka_tex_prepare_parts(uint64_t out[5]) { memcpy(out, g_prep_part, sizeof g_prep_part); }
static uint64_t prep_lap(int part, uint64_t t0) { uint64_t t = now_ns(); g_prep_part[part] += t - t0; return t; }
void vka_tex_prepare(VkCommandBuffer cb) {
    probe_frame();   // on replay: a memo hit can advance last_frame outside g_tmu
    uint64_t lap = now_ns();
    nvn_pool_use(1);   // the re-uploads below read guest storage: no pool is finalized (and unmapped) under them. Taken before g_tmu, as write_tex does
    pthread_mutex_lock(&g_tmu);
    lap = prep_lap(0, lap);
    g_reup_beside = VKA_ENV("DM_VK_REUP_ASYNC", 1) && up_job_ready();
    {   // the view memo's mode and what it waits for. A video pool that came or went: vka_tex_get checks every image against it again
        static uint64_t vep, af; int sc = VKA_ENV("DM_VK_TEX_SCOPED", 1) != 0; uint64_t ve = dm_codec_video_epoch();
        int again = af != vka_frame() && atomic_exchange_explicit(&g_memo_again, 0, memory_order_relaxed);
        if (again) af = vka_frame();
        if (again || sc != g_scoped || ve != vep) { g_scoped = sc; vep = ve; memo_flush(); }
    }
    for (int ids[64], n; (n = vka_tbuf_direct_moved(ids, 64));) while (n--) if (ids[n] < g_ntreg) dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, ids[n]);
    pfb_consume_locked();   // completed pool reads protect their images before either eviction pass
    if (vka_atlas_on() && now_ns() >= g_ao.end) atlas_finish();
    img_drain_blocks(vka_frame(), cb);   // first: its moves' copies come before every upload below, which then write the moved images' new memory
    {   // DM_VK_POOL_REWRITE=<n> (diagnostic, live): each new nonzero value forgets what the pool slots hold and marks every registered texture ID dirty, so this prepare writes every slot again
        static int last; int rw = VKA_ENV("DM_VK_POOL_REWRITE", 0);
        if (rw && rw != last) {
            g_slots_incomplete = 1;   // diagnostic forgets even slots without a current registration
            vkps_free(&g_sv[0]); vkps_free(&g_sv[2]); int n = 0;
            TREG_EACH(id) if (g_treg[id].t.serial) { dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id); n++; }
            VLOG("pool rewrite %d: frame %llu, %d texture IDs written again", rw, (unsigned long long)vka_frame(), n);
        }
        last = rw;
    }
    {   // DM_VK_TEX_RELOAD=<id>[,<id>…] (diagnostic, live): each new value uploads those texture IDs' images again from their guest storage and gives their content back to the storage
        static char last[256]; static uint32_t seen; char v[256]; uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
        if (seen != g && (seen = g, vka_env_str("DM_VK_TEX_RELOAD", v, sizeof v)) && strcmp(v, last)) {
            snprintf(last, sizeof last, "%s", v);
            for (char *q = v; *q;) {
                char *e; long id = strtol(q, &e, 10); if (e == q) break; q = *e == ',' ? e + 1 : e;
                if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) continue;
                smap_ent *se = map_get(g_treg[id].t.serial); vka_img *im = se ? se->im : NULL;
                if (!im || !im->mem || img_pool_dead(im)) { VLOG("tex reload: texture ID %ld has no live image", id); continue; }
                int was = im->gpu_owned; im->gpu_owned = 0;
                tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
                nvn_tex_layout(&t.d, &t.L);
                upload_fill(im, &t, cb);
                VLOG("tex reload: frame %llu texture ID %ld serial %llu format %#x %ux%u storage %p uploaded again from guest storage (was GPU-drawn %d)",
                     (unsigned long long)vka_frame(), id, (unsigned long long)im->serial, im->d.format, im->w, im->h, (const void *)im->mem, was);
            }
        }
    }
    hostwrite_match_locked(cb);
    vka_tex_prune_locked(0);   // (the limit measured again every 60 frames; nothing to do under it)
    { static uint64_t pruned = ~0ull; if (pruned != vka_frame()) { pruned = vka_frame(); null_pend_prune(); } }   // (housekeeping: null_pend_note and null_pend_add check what they use)
    flush_drain_locked();
    int n_up = 0;
    int scan_dirty = g_nredo == REDO_MAX;
    for (int i = 0; i < (scan_dirty ? g_nlive : g_nredo); i++) {   // CPU writes to textures that already have an image (WriteTexels): from now on they follow their storage
        if (scan_dirty && !g_live[i]->cpu_dirty) continue;
        smap_ent *e = map_get(scan_dirty ? g_live[i]->serial : g_redo[i]); vka_img *im = e ? e->im : NULL;
        if (!im || !im->cpu_dirty) continue;
        im->cpu_dirty = 0;
        if (im->gpu_owned || img_pool_dead(im)) continue;
        tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
        nvn_tex_layout(&t.d, &t.L);
        if (im->vtrack) { sparse_refresh(im, cb, 1);
            if (!im->vretry) g_reup++;
            else if (im->vretry & SP_RETRY) im->vretry |= SP_DEFER;
            n_up++; continue;
        }
        if (!im->wt && !im->track && (im->span = nvn_dirty_span(t.mem, t.L.size))) im->track = 1;
        if (im->track) upload_tracked(im, &t, cb, 0); else upload_fill(im, &t, cb);
        g_reup++; n_up++;
    }
    g_nredo = 0;
    reg_retire_locked();
    int any_rw = 0, sent = 0;
    if (n_up && g_nreg_writes > g_reg_sent) vka_barrier(cb);   // the whole-image uploads above before the region copies below, which may write the same texels
    for (int i = g_reg_sent, from = i; i < g_nreg_writes; i++) {
        tex_region_write_t *w = &g_reg_writes[i];
        vka_img *im = w->im;
        if (im->gpu_owned == w->gpu && im->serial == w->serial && !img_pool_dead(im)) {
            int volume = im->d.target == NVN_TEXTURE_TARGET_3D;
            vka_span s;
            if (vka_scratch(w->size, 16, &s)) {
                if (reg_needs_barrier(g_reg_writes, &from, i)) vka_barrier(cb);
                memcpy(s.ptr, w->data, w->size);
                VkBufferImageCopy c = {
                    .bufferOffset = s.off,
                    .bufferRowLength = 0,
                    .bufferImageHeight = 0,
                    .imageSubresource = {
                        .aspectMask = im->aspect,
                        .mipLevel = w->level,
                        .baseArrayLayer = volume ? 0 : w->first,
                        .layerCount = volume ? 1 : w->count,
                    },
                    .imageOffset = {w->x, w->y, volume ? (int32_t)w->first : 0},
                    .imageExtent = {w->w, w->h, volume ? w->count : 1},
                };
                block_changed(im);
                vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
                if (vka_atlas_on()) atlas_event(im->serial, AO_UPLOAD);
                img_used(im);   // the queue may hold the last reference after Finalize
                if (w->gpu) {
                    sent++;
                    w->fence = vka_rp_prep_fence();
                    if (!w->fence) w->fence = vka_fence_use();   // inline recording
                    im->gpu_last = w->fence;   // invalidate earlier writeback without counting a full redraw
                }
                w->copied = 1;
                any_rw = 1;
                atomic_fetch_add_explicit(&g_up_bytes, w->size, memory_order_relaxed);
                g_reup++;
                static int n_rw_log;
                if (n_rw_log++ < 16) VLOGQ(tex, "region write serial %llu: %ux%u at [%d,%d] level %u layer %u (%zu bytes copied to image)",
                                         (unsigned long long)im->serial, w->w, w->h, w->x, w->y, w->level, w->first, w->size);
            } else if (w->gpu) {
                VRED_ONCE("cannot stage WriteTexels region for GPU texture %llu", (unsigned long long)im->serial);
            } else redo_add_locked(im);   // no staging: the storage holds the write, read it again at the next prepare
        }
        if (!w->fence) free(w->data);
        unref_locked(im);
    }
    // Keep the storage-only atlas path single pass. Compact GPU patches only
    // after the overlap checks have seen all earlier copies.
    if (sent) {
        int keep = g_reg_sent;
        for (int i = g_reg_sent; i < g_nreg_writes; i++) {
            tex_region_write_t *w = &g_reg_writes[i];
            if (w->fence) { w->im = NULL; g_reg_writes[keep++] = *w; }
        }
        g_reg_sent = keep;
    }
    g_nreg_writes = g_reg_sent;
    if (any_rw) vka_barrier(cb);
    // GPU writes whose submission is done: the images over them that did not get their bytes are uploaded again (see gw_t above)
    gml_poll();
    if (vka_nan_on()) watch_scan(cb);
    static uint64_t nprep, kinds[4], ntake; nprep++;
    if (vka_nan_on()) { for (int i = 0; i < g_ngw; i++) if (g_gw[i].fence && g_gw[i].fence <= vka_done()) kinds[g_gw[i].kind]++;
        if (nprep % 600 == 0) VLOG("NaN scan: GPU writes into guest memory done so far: %llu copies, %llu fills, %llu inline updates, %llu stores / texture → buffer copies (%llu pages from raw global memory logs, %llu without a log); textures re-uploaded after them %llu", (unsigned long long)kinds[0], (unsigned long long)kinds[1], (unsigned long long)kinds[2], (unsigned long long)kinds[3], (unsigned long long)g_gml_pages, (unsigned long long)g_gml_none, (unsigned long long)g_gw_late); }
    (void)ntake;
    if (g_ngw) {
        // The images whose content comes from their storage, by start address, searched for each done write (hundreds a frame, thousands of images). The live images with
        // storage are kept sorted by address while none joins or leaves (g_live_gen; an image's storage address never changes): each submission with a done write sorted
        // all of them again (DM_VK_GW_SORT_KEEP, live, default 1; 0: filtered and sorted at each, as before). Which of them take part (from_mem, gpu_owned, vpool, a dead
        // pool can change) is checked at each use, and the scan's reach (maxsz) is the largest of those that take part, as before; images at one address keep an order qsort
        // does not promise either way
        vka_img **by = g_by; int nby = 0; uint64_t maxsz = 0, done = vka_done(); int k = 0, any = 0;
        int keep = VKA_ENV("DM_VK_GW_SORT_KEEP", 1) != 0, diag = rc_on();
        #define GW_TAKES(im) (((im)->from_mem || (im)->watch > 0) && (!(im)->gpu_owned || (im)->mip_pgen || (im)->watch > 0) && (im)->mem && !(im)->vpool && !img_pool_dead(im))
        for (int i = 0; i < g_ngw && !any; i++) any = g_gw[i].fence && g_gw[i].fence <= done;
        int linear = any && !by_room();
        if (linear) { by = g_live; nby = g_nlive; }
        else if (any) {
            by = g_by;
            if (keep) {
                by_sorted();
                nby = g_nby; for (int j = 0; j < nby; j++) { if (j + 8 < nby) for (size_t o = 0; o < offsetof(vka_img, vpool) + 8; o += 64) __builtin_prefetch((const char *)by[j + 8] + o);   /* as in the scan below */
                    if (GW_TAKES(by[j]) && by[j]->L.size > maxsz) maxsz = by[j]->L.size; }
            } else {
                g_by_gen = ~0ull;
                for (int j = 0; j < g_nlive; j++) { vka_img *im = g_live[j]; if (GW_TAKES(im)) { by[nby++] = im; if (im->L.size > maxsz) maxsz = im->L.size; } }
                qsort(by, (size_t)nby, sizeof *by, img_by_mem);
            }
        }
        for (int i = 0; i < g_ngw; i++) {
            gw_t *w = &g_gw[i];
            if (!w->fence || w->fence > done) { g_gw[k++] = *w; continue; }
            if (diag) rc_writes(w->lo, w->hi, w->seq);
            int lo = linear ? nby : 0, hi = nby;   // the first image starting at or after the write's end
            while (lo < hi) { int m = (lo + hi) / 2; if ((uint64_t)(uintptr_t)by[m]->mem < w->hi) lo = m + 1; else hi = m; }
            for (int j = lo - 1; j >= 0; j--) {
                vka_img *im = by[j]; uint64_t a = (uint64_t)(uintptr_t)im->mem;
                if (linear) { if (!a || a >= w->hi || (!keep && !GW_TAKES(im))) continue; }
                else if (a + maxsz <= w->lo || (keep && g_by_end[j] <= w->lo)) break;
                if (w->lo >= a + im->L.size || im->gw_seen >= w->seq) continue;
                // Keep GPU ownership, but a newer buffer write now supplies any future byte copy.
                if (im->gpu_owned) { im->mip_pgen = 0; if (im->watch > 0 && !drawn_landed(im, w->lo, w->hi)) im->watch = -1; continue; }   // (nor can the CPU's writes be told from the GPU's any more: drawn_watch)
                if (keep && !GW_TAKES(im)) continue;
                tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
                if (im->track) upload_tracked(im, &t, cb, 0); else upload_fill(im, &t, cb);
                g_gw_late++; if (g_gw_late <= 8 || !(g_gw_late & (g_gw_late - 1))) VLOGQ(tex, "textures re-uploaded after a GPU write into their storage: %llu (uploads that applied pending GPU writes: %llu; pages raw global memory stores wrote: %llu)", (unsigned long long)g_gw_late, (unsigned long long)g_gw_over, (unsigned long long)g_gml_pages);
                if (g_gw_late <= 8) VLOGQ(tex, "texture serial %llu %ux%u format %#x: a GPU write into its storage (%s %#llx+%#llx) is done, re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format,
                                          w->kind == GW_COPY ? "copy" : w->kind == GW_FILL ? "fill" : w->kind == GW_UPDATE ? "inline update" : "store", (unsigned long long)w->lo, (unsigned long long)(w->hi - w->lo));
            }
            free(w->data);
        }
        #undef GW_TAKES
        g_ngw = k;
        g_gwk = (struct gwk){0}; for (int i = 0; i < k; i++) if (g_gw[i].kind != GW_OPAQUE) gwk_note(g_gw[i].lo, g_gw[i].hi);
    }
    // Tracked images whose pages the CPU wrote since their last upload (a write to a protected page moves the dirty clock, so nothing is scanned while it stands still)
    // Sparse pools' textures also when a mapping request came since (the page table's generation moved)
    // Video pictures: the scan below runs when a picture was written into a video pool or a pool came or went since the last one (before 2026-11-10 every live image
    // was asked dm_codec_is_video_mem, a lock and 64 slots, at every submission to find that out, and again in the scan: "Live images" above); an image is asked again
    // only after a pool came or went (vka_img.vep). The counts are read before the scan, so a picture written during it moves them for the next submission
    lap = prep_lap(1, lap);
    static uint64_t seen, vseen, vw_seen, ve_seen; uint64_t now = nvn_dirty_now(), vnow = nvn_sparse_gen(), vw = dm_codec_video_writes(), ve = dm_codec_video_epoch();
    int vid_new = vw != vw_seen || ve != ve_seen;
    static int g_wbf_wait; int g_wbf_on = VKA_ENV("DM_VK_WB_FOLLOW", 1) != 0; uint64_t done = vka_done();   // g_wbf_wait: a GPU-written linear texture waited for its copy-back in the last scan
    int full_scan = now != seen || vnow != vseen || vid_new || g_drawn_due;   // (else visit only pending sparse updates and copy-backs: vka_wbfollow.h wbf_visit)
    uint64_t space = sparse_returned(); int va_scan = space != 0;
    if (full_scan || g_wbf_wait || g_sparse_wait || space) {
        int retry = g_sparse_wait; g_sparse_wait = 0;
        g_drawn_due = 0; seen = now; vseen = vnow; vw_seen = vw; ve_seen = ve; g_wbf_wait = 0;
        static prune_ent unused[REUP_UNUSED_MAX]; int nunused = 0;
        enum { SCAN_AHEAD = 8, SCAN_BYTES = offsetof(vka_img, vpool) + sizeof(void *) };   // (each image is an allocation of its own: read ahead, or every one waits for memory)
        for (int i = 0; i < g_nlive; i++) {
            vka_img *im = g_live[i];
            if (i + SCAN_AHEAD < g_nlive) for (size_t o = 0; o < SCAN_BYTES; o += 64) __builtin_prefetch((const char *)g_live[i + SCAN_AHEAD] + o);
            uint64_t need = va_scan && im->vtrack && !im->gpu_owned && !im->vretry ? sparse_need(im) : 0;
            int finer = need && need <= space;   // sparse_refresh checks again after earlier images took their share
            if (need && !finer && !img_pool_dead(im)) sparse_wait_va(need);
            if (!wbf_visit(full_scan, finer || im->wbf_waiting || (retry && (im->vretry & SP_RETRY)))) continue;
            im->wbf_waiting = 0;   // (set again below while it still waits)
            if (img_pool_dead(im)) continue;
            if (!im->is_video && im->mem && im->vep != ve) {
                uint32_t vs = 0; im->vep = ve;
                if (dm_codec_is_video_mem(im->mem, im->L.size, &vs)) {
                    im->is_video = 1;
                    im->d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
                    if (!im->d.stride) im->d.stride = vs;
                    im->track = 1;
                    im->gpu_owned = 0;
                    video_registrations(im->serial, vs);
                    VLOGQ(tex, "texture serial %llu: late video pool detection in prepare, marked linear (stride %u)", (unsigned long long)im->serial, vs);
                }
            }
            if (im->is_video && im->mem) {
                uint64_t vg = dm_codec_video_gen(im->mem);
                if (vg != im->vgen) {
                    im->vgen = vg;
                    tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
                    upload(im, &t, cb);
                    g_reup++;
                    continue;
                }
            }
            if (im->vbind && im->mem) { if (nvn_sparse_since(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size, im->vgen, im->stamp)) sparse_bind(im, cb, 0); continue; }   // (GPU-written: binds only)
            if (im->vtrack && !im->gpu_owned && im->mem) {
                int changed = (!finer || full_scan) && sparse_due(im);
                if (!changed && !finer) continue;
                int uploaded = sparse_refresh(im, cb, changed);
                if (va_scan) space = vks_va_free();
                if (!uploaded || im->vretry) continue;
                if (g_reup++ < 8) VLOGQ(tex, "sparse texture serial %llu %ux%u format %#x: re-uploaded after a change to its pages, mappings or available sparse address space", (unsigned long long)im->serial, im->w, im->h, im->d.format);
                continue;
            }
            if (im->watch > 0 && im->gpu_owned && im->mem) { if (im->refs) drawn_follow(im, cb); continue; }
            if (!im->track || !im->mem) continue;
            // A GPU-written image's content is the GPU's, except a linear one's once its copy-back has run: then the CPU's later writes to the storage are uploaded (vka_wbfollow.h:
            // Mario Tennis Fever clears its 8192x2048 R8 glyph cache on the GPU and rasterizes glyphs into it on the CPU; skipped, every text box was blank). While the copy-back
            // is queued or on the GPU the image waits, and the scan runs again at the next prepare even if the CPU writes nothing more (g_wbf_wait)
            if (!wbf_follows(im->gpu_owned, img_wb_kind(im) && g_wbf_on, im->wb_pending, im->wb_fence, done)) {
                if (g_wbf_on && im->gpu_owned && img_wb_kind(im) && (im->wb_pending || done < im->wb_fence)) { g_wbf_wait = 1; im->wbf_waiting = 1; g_wbf_waits++; }
                continue;
            }
            int wbf = im->gpu_owned;   // (counted below once its pages were found written: DM_VK_WB_FOLLOW's line)
            uint64_t size = im->L.size;
            if (!im->span) im->span = nvn_dirty_span(im->mem, size);
            if (!nvn_dirty_since_span(im->span, im->mem, size, im->stamp)) continue;
            // Written storage of an image nothing can draw ("Written images nothing can draw", reup_unused). Asked before img_edges_clean, which protects the pages again
            if (!wbf && !im->refs) { reup_dropped(im); if (park_drop_locked(im)) { g_park_stale++; i--; continue; } }   // (i--: the live list moved another image into this place)
            if (!wbf && nunused < REUP_UNUSED_MAX && reup_unused(im, done)) { unused[nunused++] = (prune_ent){.im = im}; continue; }
            reup_img(im, cb);
        }
        if (nunused) {
            int ok = prune_ids_gather(unused, nunused);
            for (uint32_t r = 0; r < g_nrdp; r++) unused[g_rdp[r].k].gpu = 1;   // (a texture ID names it: a shader may read it through the pool, so it is kept and uploaded)
            for (int k = 0; k < nunused; k++) {
                vka_img *im = unused[k].im;
                if (ok && !unused[k].gpu) { reup_dropped(im); if (!im->follow) cpuw_take(im->serial, 1); img_evict_(im, 0, RC_RELEASE); g_unused_n++; continue; }   // (cpuw: made again, its content is the storage's)
                im->named_frame = vka_frame();
                reup_img(im, cb);
            }
        }
    }
    g_reup_beside = 0;
    soft_arrays_back(cb);
    nvn_pool_use(0);   // (write_tex takes it again for each ID, after letting g_tmu go: never twice on one thread)
    lap = prep_lap(2, lap); g_prep_part[4] += (uint64_t)g_ntd;
    if (!g_set) { g_ntd = g_nsd = 0; if (g_tdflag) memset(g_tdflag, 0, 1 << 20); if (g_sdflag) memset(g_sdflag, 0, 4096 * 4); pthread_mutex_unlock(&g_tmu); return; }
    if (g_nrel || g_rel_over) rel_rewrite_locked();
    enum { BATCH = 64 }; VkWriteDescriptorSet w[BATCH]; VkDescriptorImageInfo ii[BATCH]; int nw = 0;
    tex_ahead_begin(); int late[64], nlate = 0; g_prep_n++;   // (slot_late_locked: at most 64 put off at a time)
    for (int k = 0; k < g_ntd; k++) {
        int id = g_tdirty[k]; g_tdflag[id] = 0;
        if (g_treg[id].img) clear_buffer_slot_locked(id, w, &nw);
        if (id >= (int)(g_treg[id].img ? g_nimg_slots : g_ntex_slots)) { VRED_ONCE("texture ID %d beyond the table", id); continue; }
        // This prepare's own upload can be dated one past the last reservation. Check sampled replacements
        // even with GPU-write refresh off. An image already made (possibly by a parked part) keeps its estimate.
        uint64_t old = g_treg[id].img ? 0 : vkps_serial(&g_sv[0], (uint32_t)id), ser = 0;
        uint64_t fresh = old && old != g_treg[id].t.serial ? g_treg[id].t.serial : 0;
        if (fresh && map_get(fresh)) fresh = 0;
        write_tex(id, cb, &w[nw], &ii[nw], &ser);
        if (fresh && g_tdflag[id]) fresh = 0;   // re-registered while write_tex let go of g_tmu
        if (!w[nw].dstBinding && ser) { int l = slot_late_locked(id, ser, fresh, w[nw].pImageInfo->imageView); if (l == 1) late[nlate++] = id; if (l) continue; }   // (its slot keeps the image it names until the next prepare)
        if (!ii[nw].imageView) { clear_buffer_slot_locked(id, w, &nw); continue; }
        if (slot_put_locked((int)w[nw].dstBinding, id, ii[nw].imageView, ser, 2)) nw++;
        if (nw == BATCH) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL); nw = 0; }
    }
    g_ntd = 0;
    for (int k = 0; k < nlate; k++) dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, late[k]);
    zomb_poll_locked();
    for (int k = 0; k < g_nsd; k++) {
        int id = g_sdirty[k]; g_sdflag[id] = 0;
        if (id >= (int)g_nsamp_slots) { VRED_ONCE("sampler ID %d beyond the table (%u): %s", id, g_nsamp_slots, vka_samp_keep(id, g_nsamp_slots) ? "longer from the next start on" : "not drawn right"); vka_samp_keep(id, g_nsamp_slots); continue; }
        VkSampler s = sampler_of(&g_sreg[id], vka_samp_filter);
        if (!s) continue;
        ii[nw] = (VkDescriptorImageInfo){s, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        w[nw] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = 1, .dstArrayElement = (uint32_t)id, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &ii[nw]};
        if (++nw == BATCH) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL); nw = 0; }
    }
    g_nsd = 0;
    if (nw) vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL);
    pthread_mutex_unlock(&g_tmu);
    prep_lap(3, lap);
}
#endif
