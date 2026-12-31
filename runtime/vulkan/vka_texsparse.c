// Textures, one part: sparse textures, of which the game maps only some pages
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
uint64_t vka_frame(void);
uint64_t vka_frame(void);
int g_sparse_wait;   // under g_tmu, one retry even if the page clocks stand still
// Minimum outstanding request under g_tmu. Ignore permanent format caps, storage
// images and levels a partial mapping would still keep out of all sampled views.
static uint64_t g_va_need;
uint64_t sparse_need(const vka_img *im) {
    if (!im->bfloor || im->bneed == UINT64_MAX || im->dcap || (im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) return 0;
    if (im->vmin < im->base) return im->bneed;
    if (im->vmins) for (uint32_t i = 0; i < im->layers; i++) if (im->vmins[i] < im->base) return im->bneed;
    return 0;
}
void sparse_wait_va(uint64_t need) {
    if (need && (!g_va_need || need < g_va_need)) g_va_need = need;
}
uint64_t sparse_returned(void) {
    if (!g_va_need || !atomic_load_explicit(&g_va_returned, memory_order_acquire)) return 0;
    atomic_exchange_explicit(&g_va_returned, 0, memory_order_acquire);
    uint64_t space = vks_va_free();
    if (space < g_va_need) return 0;
    g_va_need = 0;   // rebuild from the live requests during this scan
    return space;
}
// DM_VK_IND_PEEK=5 (vka_draw.c ind_watch): what a scattered texture's upload read. A step of a streamed texture that is black for one frame shows here as zeros, and the upload
// that puts it right as the next line of its serial. pending: bytes a GPU copy, fill or store not done yet will still write there, which this upload does not see. Caller holds g_tmu
typedef struct { int on; uint64_t bytes, zero, pending; } sparse_seen;
static void sparse_look(sparse_seen *s, const uint8_t *p, uint64_t mem, uint64_t n) {
    uint64_t done = vka_done(), v;
    s->bytes += n;
    for (uint64_t i = 0; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); if (!v) s->zero += 8; }
    for (uint64_t i = 0, k, phys; i < n; i += k) {
        k = nvn_sparse_buffer_run(mem + i, n - i, &phys);
        if (!k) { k = 4096 - ((mem + i) & 4095); continue; }
        for (int j = 0; j < g_ngw; j++) {
            const gw_t *w = &g_gw[j];
            if ((w->fence && w->fence <= done) || w->hi <= phys || w->lo >= phys + k) continue;
            s->pending += (w->hi < phys + k ? w->hi : phys + k) - (w->lo > phys ? w->lo : phys);
        }
    }
}
typedef struct {
    sparse_seen seen;
    uint8_t *part;
    uint64_t cap, miss;
    uint64_t staged, up, mapped, zeroed, saved;
} sparse_upload;

static int gather_part(sparse_upload *r, const vka_img *im, uint64_t addr, uint64_t len, uint8_t *tiles) {
    if (len > r->cap) {
        free(r->part);
        r->part = malloc(len);
        if (!r->part) {
            VRED("sparse texture serial %llu: copy of %llu bytes not allocated", (unsigned long long)im->serial, (unsigned long long)len);
            return 0;
        }
        r->cap = len;
    }
    r->miss = tiles ? nvn_sparse_copy_tiles(im->vpool, r->part, addr, len, tiles) : nvn_sparse_copy(im->vpool, r->part, addr, len);
    r->mapped += len - r->miss;
    if (r->seen.on) sparse_look(&r->seen, r->part, addr, len);
    return 1;
}


// A tight multiple of whole tiles, with whole format blocks on every edge.
// ASTC needs a different bit pattern for absent texels.
static uint32_t volume_cols(const vka_fmt *f, uint32_t w, uint32_t h, uint32_t rows, uint32_t nz, uint64_t band) {
    if (!band || band % 65536 || 64ull * rows * nz > 65536 || 64 % f->bpb || w % f->bw || h % f->bh || is_astc(f->vk)) return 0;
    uint64_t pitch = (uint64_t)(w / f->bw) * f->bpb;
    return pitch * rows * nz == band ? band / 65536 : 0;
}

// Each 64 KiB tile of a full band holds a rectangle of whole block columns.
// Share one zero source between empty rectangles. A newly empty tile still
// overwrites old texels. All regions belong to the same copy and fence.
static int volume_tiles(vka_img *im, VkCommandBuffer cb, uint32_t level, const uint8_t *tiles,
                        uint32_t cols, uint32_t rows, uint32_t y0, uint32_t y1, uint32_t z0, uint32_t nz, sparse_upload *b) {
    const vka_fmt *f = &im->f;
    uint32_t tw = 65536 / (rows * nz * f->bpb) * f->bw;
    uint32_t count = (y1 - y0) / rows * cols, data = 0, blank = 0, n = 0;
    VkBufferImageCopy r[128];
    for (uint32_t y = y0; y < y1; y += rows) {
        uint32_t start = (y - y0) / rows * cols;
        for (uint32_t x = 0, end; x < cols; x = end) {
            if (n == sizeof r / sizeof *r) return 0;   // fragmented, use the ordinary box
            int live = tiles[start + x];
            end = x + 1;
            // Split even one long hole. Round the quarter-box limit up to a whole tile.
            while (end < cols && tiles[start + end] == live && (live || (end - x) * 4 < count)) end++;
            if (live) data += end - x;
            else if (end - x > blank) blank = end - x;
            r[n++] = (VkBufferImageCopy){live ? (start + x) * 65536ull : VK_WHOLE_SIZE, 0, 0, {im->aspect, level, 0, 1},
                                        {x * tw, y * f->bh, z0}, {(end - x) * tw, rows * f->bh, nz}};
        }
    }
    if (data * 2 > count || data + blank >= count) return 0;
    vka_span s;
    if (!vka_scratch((data + blank) * 65536, 16, &s)) return -1;
    memset(s.ptr + data * 65536, 0, blank * 65536);
    // The narrow boxes retain the original block height and depth.
    unsigned th, td;
    nvn_tex_level_tiles(&im->d, im->base + level, &th, &td);
    nvn_texdesc box = {.target=NVN_TEXTURE_TARGET_3D, .format=im->d.format, .height=rows * f->bh, .depth=nz, .levels=1,
                       .pkg_layout=1 + th + (td << 4)};
    size_t at = 0;
    for (uint32_t k = 0; k < n; k++) {
        if (r[k].bufferOffset == VK_WHOLE_SIZE) { r[k].bufferOffset = s.off + data * 65536; continue; }
        box.width = r[k].imageExtent.width;
        size_t stride = box.width / f->bw * f->bpb;
        if (nvn_deswizzle(&box, 0, 0, b->part + r[k].bufferOffset, s.ptr + at, stride)) return -1;
        r[k].bufferOffset = s.off + at;
        at += stride * rows * nz;
    }
    vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, r);
    b->up += at;
    b->staged += (data + blank) * 65536;
    b->zeroed += (count - data) * 65536;
    b->saved += (count - data - blank) * 65536;
    return 1;
}
static void sparse_log(const vka_img *im, int all, const sparse_upload *b, uint64_t lvl_bb, unsigned nsub, unsigned nzero) {
    const nvn_texdesc *d = &im->d; uint64_t mem = (uint64_t)(uintptr_t)im->mem;
    sparse_seen seen = b->seen;
    static _Atomic int nseen;
    if (seen.bytes && atomic_fetch_add(&nseen, 1) < 20000)
        VLOG("ind watch: frame %llu texture serial %llu %ux%u format %#x levels %u+%u at %#llx: %s, %llu KiB read, %llu KiB zero, %llu KiB still to be written by the GPU", (unsigned long long)vka_frame(), (unsigned long long)im->serial,
             d->width, d->height, d->format, im->base, im->levels, (unsigned long long)mem, all ? "all of it" : "what changed", (unsigned long long)seen.bytes >> 10, (unsigned long long)seen.zero >> 10, (unsigned long long)seen.pending >> 10);
    // Always logged (16 times): a call whose bands needed more than 32 MiB, the cost of a sparse texture that goes by parts larger than what is mapped
    static _Atomic int nbig; if (b->staged + b->saved > (32u << 20) && atomic_fetch_add(&nbig, 1) < 16)
        VLOG("sparse texture serial %llu %ux%ux%u layers %u levels %u+%u of %u format %#x target %d flags %#x: one upload staged %.1f MiB (%.1f deswizzled, %.1f MiB of pages mapped behind them; %.1f MiB of zero texels in all), bands of %llu bytes at its finest level (0: the whole level), %s, frame %llu, shared zero tiles saved %.1f MiB",
             (unsigned long long)im->serial, im->d.width, im->d.height, im->depth, im->layers, im->base, im->levels, im->base + im->levels, d->format, d->target, d->flags, b->staged / 1048576.0, b->up / 1048576.0, b->mapped / 1048576.0,
             b->zeroed / 1048576.0, (unsigned long long)lvl_bb, all ? "all of it" : "the parts that changed", (unsigned long long)vka_frame(), b->saved / 1048576.0);
    static _Atomic int nl; if (nsub && atomic_fetch_add(&nl, 1) < 64)
        VLOGQ(tex, "sparse texture serial %llu %ux%u layers %u levels %u+%u of %u format %#x: %u levels x layers uploaded (%u with nothing mapped), %.1f MiB through staging, %.1f MiB of zero texels, %.1f MiB of pages mapped behind them%s",
             (unsigned long long)im->serial, im->d.width, im->d.height, im->layers, im->base, im->levels, im->base + im->levels, d->format, nsub, nzero, b->staged / 1048576.0, b->zeroed / 1048576.0, b->mapped / 1048576.0, all ? "" : " (changed since the last upload)");
}

int upload_sparse_parts(vka_img *im, VkCommandBuffer cb, uint64_t gen, uint64_t stamp, int all, int bind_only) {
    extern int vka_ind_watch(void); sparse_upload b = {.seen.on = vka_ind_watch()};
    const nvn_texdesc *d = &im->d; const vka_fmt *f = &im->f; uint64_t mem = (uint64_t)(uintptr_t)im->mem;
    uint64_t lvl_bb = 0; unsigned nsub = 0, nzero = 0;
    uint8_t *bst = NULL; uint32_t bst_cap = 0;
    int complete = 0, tiles_ok = 1;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    for (uint32_t i = 0; i < im->levels && cb; i++) {
        uint32_t lv = i + im->base, w = im->w >> i ? im->w >> i : 1, h = im->h >> i ? im->h >> i : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh;
        size_t pitch = (size_t)bx * f->bpb;
        // Bands: block rows, slices and storage bytes of each (bands_y of them a slab of band_z slices; a level whose bands are not known: one band of all of it)
        uint32_t dzl = is3d ? (im->depth >> i ? im->depth >> i : 1) : 1;
        uint32_t band_rows = by, band_z = dzl; uint64_t band_bytes = 0;
        if (nvn_deswizzle_block_rows(d, lv) != (int)by || (is3d ? nvn_deswizzle_bands3d(d, lv, &band_rows, &band_z, &band_bytes) : nvn_deswizzle_bands(d, lv, &band_rows, &band_bytes)) || !band_rows || !band_z)
            band_rows = by, band_z = dzl, band_bytes = 0;
        uint32_t bands_y = band_bytes ? (by + band_rows - 1) / band_rows : 1; if (!bands_y) bands_y = 1;
        uint32_t cols = is3d && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? volume_cols(f, w, h, band_rows, band_z, band_bytes) : 0;
        if (!i) lvl_bb = band_bytes;
        uint64_t first, len; sub_range(d, &im->L, lv, 0, &first, &len);
        for (uint32_t ly = 0; ly < im->layers && cb; ly++) {
            uint64_t off = first + (uint64_t)ly * im->L.layer_size;
            if (!len || (!all && !nvn_sparse_since(im->vpool, mem + off, len, gen, stamp))) continue;
            uint32_t nb = band_bytes ? bands_y * ((dzl + band_z - 1) / band_z) : 1;
            // Band k: 0 = left alone, 1 = zero texels, 2 = from the page table
            #define BAND_OFF(k) ((uint64_t)(k) * band_bytes)
            #define BAND_LEN(k) (band_bytes ? (BAND_OFF(k) < len ? (len - BAND_OFF(k) < band_bytes ? len - BAND_OFF(k) : band_bytes) : 0) : len)
            // (a band is redone only when it changed: unmapped since the last upload counts, so a run never mixes changed and unchanged bands)
            #define BAND_CHANGED(k) (all || nvn_sparse_since(im->vpool, mem + off + BAND_OFF(k), BAND_LEN(k), gen, stamp))
            #define BAND_STATE(k) (!BAND_LEN(k) ? all : !BAND_CHANGED(k) ? 0 : nvn_sparse_any(im->vpool, mem + off + BAND_OFF(k), BAND_LEN(k)) ? 2 : 1)
            int any = 0;
            // A sparse residency image's tiled level (vka_sparse.c): a band is one row of 64 KB tiles. Each changed tile is bound when a page of it is mapped and unbound when
            // none is; a band with a bound tile is gathered (2) and only its bound tiles copied, the rest is left alone (0: unbound tiles read 0, no zero texels)
            int rt = res_level(im, i, band_rows, is3d ? 0 : band_bytes);   // (a 3D image is never one)
            if (bind_only && !rt) continue;   // (a GPU-written image's levels past the tiled ones are bound whole, vks_new; their content is the GPU's)
            if (bst_cap < nb) { free(bst); bst_cap = nb; if (!(bst = malloc(bst_cap))) { bst_cap = 0; VRED("sparse texture serial %llu: band states not allocated", (unsigned long long)im->serial); goto out; } }
            for (uint32_t k = 0; k < nb; k++) {
                if (!rt) { bst[k] = (uint8_t)BAND_STATE(k); continue; }
                int b2 = 0;
                if (BAND_CHANGED(k)) for (uint32_t tx = 0; tx < rs_ntx(im, i); tx++) {
                    uint64_t po = off + BAND_OFF(k) + (uint64_t)tx * 0x10000;
                    int want = po < off + len && nvn_sparse_any(im->vpool, mem + po, 0x10000);
                    int bound = vks_tile(im->rs, i, ly, tx, k, want);
                    if (bound != want) tiles_ok = 0;
                    b2 |= bound;
                }
                bst[k] = b2 ? 2 : 0;
            }
            if (bind_only) continue;
            for (uint32_t k = 0, k1; k < nb && cb; k = k1) {
                int st = bst[k]; k1 = k + 1;
                // The run's box: slices [z0, z1) of slab k / bands_y, block rows [y0, y1) from band k % bands_y on (a 2D level: one slab of one slice)
                uint32_t kr = k % bands_y, z0 = band_bytes ? k / bands_y * band_z : 0, z1 = band_bytes && z0 + band_z < dzl ? z0 + band_z : dzl, nz = z1 - z0;
                size_t maxrun = 16u << 20; if (maxrun < (size_t)band_rows * pitch * nz) maxrun = (size_t)band_rows * pitch * nz;
                while (k1 < nb && k1 % bands_y && (size_t)(k1 + 1 - k) * band_rows * pitch * nz <= maxrun && bst[k1] == st) k1++;
                if (!band_bytes) k1 = nb;
                uint32_t y0 = kr * band_rows, y1 = (kr + (k1 - k)) * band_rows < by ? (kr + (k1 - k)) * band_rows : by;
                if (!st) continue;
                any = 1;
                size_t sz = (size_t)(y1 - y0) * pitch * nz;
                if (st == 1 && zero_rows(im, cb, i, ly, w, h, bx, pitch, y0, y1, z0, z1)) { b.zeroed += sz; continue; }
                uint64_t so = off + BAND_OFF(k), sl = band_bytes ? BAND_OFF(k1) - BAND_OFF(k) : len;
                uint8_t tiles[256];   // 16 MiB of 64 KiB tiles
                int full = cols && st == 2 && nz == band_z && sl == sz && sl <= sizeof tiles * 65536 && BAND_OFF(k1) <= len;
                if (full) {
                    if (!gather_part(&b, im, mem + so, sl, tiles)) goto out;
                    if (b.miss > sl / 2) {
                        int packed = volume_tiles(im, cb, i, tiles, cols, band_rows, y0, y1, z0, nz, &b);
                        if (packed < 0) { VRED("sparse texture serial %llu: volume upload failed", (unsigned long long)im->serial); goto out; }
                        if (packed) { cb = vka_up_point(cb); continue; }
                    }
                }
                vka_span s; if (!vka_scratch(sz, 16, &s)) { VRED("sparse texture serial %llu: no scratch memory for level %u layer %u (%zu bytes)", (unsigned long long)im->serial, lv, ly, sz); goto out; }
                if (st == 1) { if (is_astc(f->vk)) for (size_t q = 0; q + 16 <= sz; q += 16) memcpy(s.ptr + q, k_astc_zero, 16); else memset(s.ptr, 0, sz); b.zeroed += sz; }
                else {
                    if (so + sl > off + len) sl = off + len - so;
                    if (!full && !gather_part(&b, im, mem + so, sl, NULL)) goto out;
                    if (is_astc(f->vk)) astc_zero_blocks(b.part, sl);
                    // the deswizzler reads level lv of layer ly at its offset in the whole storage, and writes row y at y * pitch: part holds just this run's bytes
                    const uint8_t *src = (const uint8_t *)((uintptr_t)b.part - (uintptr_t)so);
                    if (is3d ? nvn_deswizzle_box(d, lv, ly, src, s.ptr, pitch, y0, y1, z0, z1) : nvn_deswizzle_rows(d, lv, ly, src, s.ptr - (size_t)y0 * pitch, pitch, y0, y1)) {
                        VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)im->serial, d->format, d->target); goto out; }
                    b.up += sz;
                }
                b.staged += sz;
                uint32_t py0 = y0 * f->bh, py1 = y1 * f->bh > h ? h : y1 * f->bh;
                VkBufferImageCopy c = {s.off, bx * f->bw, (y1 - y0) * f->bh, {im->aspect, i, ly, 1}, {0, (int32_t)py0, (int32_t)z0}, {w, py1 - py0, nz}};
                if (rt) copy_bound(im, cb, &s, i, ly, w, h, pitch, band_rows, k, k1, y0);   // only the bound tiles (an unbound one takes no write)
                else vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
                cb = vka_up_point(cb);
            }
            #undef BAND_STATE
            #undef BAND_CHANGED
            #undef BAND_LEN
            #undef BAND_OFF
            nsub += any; if (any && !nvn_sparse_any(im->vpool, mem + off, len)) nzero++;
        }
    }
    complete = cb && tiles_ok;
out:
    sparse_log(im, all, &b, lvl_bb, nsub, nzero);
    free(b.part); free(bst);
    return complete;
}
// sparse_base found the complete tail common to all layers. Only a narrower
// sampled view can improve on it. Cache the extra levels at upload time so
// descriptor lookup never takes the page-table lock. If vmin is the last
// level it can also mean no common tail, so check that level too.
static int sparse_layers(vka_img *im) {
    uint32_t n = im->base + im->levels;
    uint32_t floor = im->bneed && im->bneed != UINT64_MAX && !im->dcap ? 0 : im->base;
    if (im->layers <= 1 || n > UINT8_MAX || im->vmin >= n || im->vmin <= floor) {
        if (!im->vmins) return 0;
        free(im->vmins); im->vmins = NULL; return 1;
    }
    int fresh = !im->vmins, changed = 0;
    if (fresh && !(im->vmins = malloc(im->layers))) return 0;
    uint32_t start = im->vmin == n - 1 ? n : im->vmin;
    // Every layer checks down from start. Compute each range only when a layer reaches it.
    // start is nonzero and bounded by UINT8_MAX above.
    uint64_t offsets[start], lengths[start];
    uint32_t known = start;
    for (uint32_t ly = 0; ly < im->layers; ly++) {
        uint32_t r = start;
        while (r > floor) {
            uint32_t lv = r - 1;
            if (lv < known) {
                sub_range(&im->d, &im->L, lv, 0, &offsets[lv], &lengths[lv]);
                known = lv;
            }
            uint64_t off = (uint64_t)ly * im->L.layer_size + offsets[lv];
            if (lengths[lv] && !nvn_sparse_mapped(im->vpool, (uint64_t)(uintptr_t)im->mem + off, lengths[lv])) break;
            r--;
        }
        if (r == n) r--;
        // While waiting for space, finer levels can change eligibility without changing a view.
        uint32_t old = fresh ? im->vmin : im->vmins[ly];
        changed |= r != old && (r > im->base || old > im->base);
        im->vmins[ly] = (uint8_t)r;
    }
    return changed;
}
// Record the clocks from before the read only after every band was recorded.
// Rebase and first use need all bands again, including holes with no dirty pages.
// One extra scan covers transient failures without spinning on a permanent error.
// Return whether an existing sampled view may need a different starting level.
int upload_sparse(vka_img *im, VkCommandBuffer cb, int all) {
    uint64_t gen = nvn_sparse_gen(), stamp = nvn_dirty_now();
    all |= (im->vretry & SP_ALL) != 0;
    if (im->vretry && cb) vka_barrier(cb);
    // Piggyback on the protection walk. A write here plus a remap elsewhere
    // must not cause a new per-layer scan of this texture.
    uint64_t watch = im->layers > 1 && gen != im->vgen && !all ? im->vgen : UINT64_MAX;
    int remapped = nvn_sparse_protect_since(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size, watch);
    if (upload_sparse_parts(im, cb, im->vgen, im->stamp, all, 0)) {
        int moved = (all || im->vretry || remapped) && sparse_layers(im);
        if (im->vretry && g_nnp) null_pend_note(im->mem);   // allow waiting views only after a complete retry
        im->vgen = gen; im->stamp = stamp; im->vretry = 0;
        sparse_wait_va(sparse_need(im));
        return moved;
    } else {
        int retry = !(im->vretry & SP_RETRY);
        if (retry) g_sparse_wait = 1;
        im->vretry = (all ? SP_ALL : SP_CHANGED) | (retry ? SP_RETRY : 0);
        im->vfail_gen = gen; im->vfail_stamp = stamp;
        // A failed band leaves the old per-layer limits untrustworthy.
        if (!im->vmins) return 0;
        free(im->vmins); im->vmins = NULL; return 1;
    }
}
// After a second failure, wait for a change to this image. The upload still
// compares each band against the last successful clocks, not the failed attempt.
int sparse_due(vka_img *im) {
    // WriteTexels already tried in this submission. Wait for fresh staging space.
    if (im->vretry & SP_DEFER) { im->vretry &= ~SP_DEFER; g_sparse_wait = 1; return 0; }
    if (im->vretry & SP_RETRY) return 1;
    return nvn_sparse_since(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size,
                            im->vretry ? im->vfail_gen : im->vgen, im->vretry ? im->vfail_stamp : im->stamp);
}
// A GPU-written sparse texture's residency image (sparse_gpu): its tiles bound where pages are mapped and unbound where none is, nothing read (all: every tile; else those whose
// mappings changed since). Open: a tile bound again starts with what its memory slot held (the Switch keeps the physical page's content), not cleared
void sparse_bind(vka_img *im, VkCommandBuffer cb, int all) {
    // Retry a failed bind before the clear or draw. A tile bound on a later
    // submission would miss that write and expose a reused page's old content.
    uint64_t gen = im->vgen, stamp = im->stamp;
    im->vgen = nvn_sparse_gen(); im->stamp = nvn_dirty_now();
    if (!upload_sparse_parts(im, cb, gen, stamp, all, 1) &&
        !upload_sparse_parts(im, cb, gen, stamp, all, 1)) return;
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 24)
        VLOGQ(tex, "sparse GPU-written texture serial %llu %ux%u layers %u levels %u format %#x: tiles bound %s, %.1f MiB bound of %.1f MiB of address space", (unsigned long long)im->serial, im->w, im->h, im->layers,
             im->levels, im->d.format, all ? "at its first use" : "again (its mappings changed)", vks_img_bytes(im->rs) / 1048576.0, im->va / 1048576.0);
}
int *g_tdirty, g_ntd, g_tdcap;
uint8_t *g_tdflag;
treg_ent *g_treg;
int g_ntreg;   // indexed by host texture ID
uint8_t g_treg_gap[TEX_IDS / REG_PAGE];
reg_pages g_high_tex, g_high_samp;
void *page_entry(reg_pages *pages, int id, size_t size, int create) {   // g_tmu held
    int base = id & ~(REG_PAGE - 1);
    reg_page **head = &pages->bucket[(unsigned)id / REG_PAGE % REG_BUCKETS];
    reg_page *p = *head;
    while (p && p->base != base) p = p->next;
    if (!p) {
        if (!create) return NULL;
        p = calloc(1, sizeof *p + REG_PAGE * size);
        if (!p) return NULL;
        reg_page **order = realloc(pages->order, (pages->count + 1u) * sizeof *order);
        if (!order) { free(p); return NULL; }
        pages->order = order; order[pages->count++] = p;
        p->entries = p + 1; p->base = base; p->next = *head; *head = p;
    }
    return (char *)p->entries + (id - base) * size;
}
// Registration under g_tmu. Pool bases can leave large gaps below TEX_IDS.
// Reserve the contiguous table once so unwritten slots read as zero without
// dirtying their pages. Keep the same bounds for walks and capture.
treg_ent *grow_texture_registry(int id) {
    if (id >= TEX_IDS) return page_entry(&g_high_tex, id, sizeof(treg_ent), 1);
    int n = g_ntreg ? g_ntreg : 1024;
    while (n <= id) n *= 2;
    static int reserved;
    if (!g_treg) {
        void *p = mmap(NULL, TEX_IDS * sizeof *g_treg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p != MAP_FAILED) { g_treg = p; reserved = 1; }
    }
    if (!reserved) {   // no address range for the whole table: keep growing the smaller allocation
        treg_ent *p = realloc(g_treg, (size_t)n * sizeof *p);
        if (!p) return NULL;
        g_treg = p;
        memset(g_treg + g_ntreg, 0, (size_t)(n - g_ntreg) * sizeof *p);
    }
    memset(g_treg_gap + g_ntreg / REG_PAGE, 1, (size_t)(n - g_ntreg) / REG_PAGE);
    g_ntreg = n;
    return &g_treg[id];
}
treg_ent *direct_texture(int id) {
    if ((unsigned)id < (unsigned)g_ntreg) return &g_treg[id];
    if (id < TEX_IDS || !vka_direct_pools) return NULL;
    return page_entry(&g_high_tex, id, sizeof(treg_ent), 0);
}
static void mark_video_entries(treg_ent *entries, int count, uint64_t serial, uint32_t stride) {
    for (int i = 0; i < count; i++) if (entries[i].t.serial == serial) {
        entries[i].t.d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
        if (!entries[i].t.d.stride) entries[i].t.d.stride = stride;
    }
}
void video_registrations(uint64_t serial, uint32_t stride) {
    TREG_EACH(id) mark_video_entries(&g_treg[id], 1, serial, stride);
    for (int i = 0; i < g_high_tex.count; i++)
        mark_video_entries(g_high_tex.order[i]->entries, REG_PAGE, serial, stride);
}
// The image made again from texture level base (caller holds g_tmu): the old image, its memory and views go when the GPU is done with them, and the texture IDs that name it
// are written again at this submission (vka_tex_prepare); then everything is uploaded
static uint64_t g_rebase;
unsigned redirty_ids(vka_img *im) {   // the texture IDs registered with im's texture, written again at this submission (caller holds g_tmu)
    unsigned nid = 0;
    TREG_EACH(id) {
        if (!g_treg[id].t.serial) continue;
        smap_ent *e = map_get(g_treg[id].t.serial);
        if (!e || e->im != im) continue;
        redirty_id(id);
        nid++;
    }
    return nid;
}
static void sparse_redirty(vka_img *im) {
    memo_flush();
    redirty_ids(im);
}
static int img_rebase(vka_img *im, uint32_t base, VkCommandBuffer cb) {
    tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem; t.pool = (pool_t *)im->vpool;   // (the pool: a sparse residency image again)
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // (made with storage use, or upgraded to it: its storage use and learned formats stay)
    vka_img *n = img_create(&t, &im->f, base);
    if (!n) return 0;
    // Going finer but the address space (which still counts this image's own) did not take it: the image stays as it is, rather than one at a coarser level or dense
    // (and a sparse image is not swapped for a dense one from a finer level: a large memory jump when only the residency image was refused)
    if ((base < im->base && (n->base >= im->base || (im->rs && !n->rs))) || (n->base == im->base && n->levels == im->levels && !!n->rs == !!im->rs)) {
        int floored = base < im->base;
        uint64_t need = n->bneed > im->va ? n->bneed : im->va + 1;   // (a start finer than im->base asks for more than im itself: n's ask may be of a coarser level)
        if (n->dcap) im->dcap = 1;   // (its dense images are capped: sparse_refresh does not make this one again)
        g_img_bytes -= n->bytes; img_destroy(n);
        if (floored) { im->bfloor = im->base; im->bneed = need; }   // (tried again once what the finer level asked for is free)
        return 0;
    }
    vka_img *old = calloc(1, sizeof *old);
    if (!old) { g_img_bytes -= n->bytes; img_destroy(n); return 0; }
    old->serial = im->serial; old->pool_named = im->pool_named;
    old->img = im->img; old->m = im->m; old->views = im->views; old->rs = im->rs; old->va = im->va;
    uint32_t ob = im->base, ol = im->levels; uint64_t obytes = im->bytes;
    g_img_bytes -= im->bytes;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->cflags = n->cflags; im->nvf = n->nvf; memcpy(im->vf, n->vf, sizeof im->vf); im->w = n->w; im->h = n->h; im->levels = n->levels; im->base = n->base; im->bytes = n->bytes; im->fl = n->fl;
    im->rs = n->rs; im->va = n->va; im->rs_tw = n->rs_tw; im->rs_th = n->rs_th; im->bfloor = n->bfloor; im->bneed = n->bneed; im->dcap = n->dcap;   // (old's address space, still counted, goes back
                                                                                                                           // at its img_destroy: a finer start is tried again once enough is free)
    free(n);
    if (zomb_keep_locked(old)) g_zomb[g_nzomb - 1].swapped = 1;   // (a slot may name it a little longer: slot_late_locked)
    else vka_after(vka_fence_last() + 1, img_retired, old);
    vka_img_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    memo_flush();
    unsigned nid = redirty_ids(im);
    if (g_rebase++ < 32) VLOGQ(tex, "sparse texture serial %llu %ux%u format %#x: levels %u+%u → %u+%u (%.1f → %.1f MiB of image memory, %u texture IDs written again)", (unsigned long long)im->serial, im->d.width, im->d.height,
                              im->d.format, ob, ol, im->base, im->levels, obytes / 1048576.0, im->bytes / 1048576.0, nid);
    return 1;
}
// If the finest usable level moved finer or two or more levels coarser, remake the image. Return 1 for an upload attempt.
int sparse_refresh(vka_img *im, VkCommandBuffer cb, int changed) {
    uint32_t vmin, b = sparse_base(im->vpool, im->mem, &im->d, &im->L, &vmin);
    // A per-image limit never changes on retirement. A transient request must fit beside the old image until vka_after.
    if (b < im->bfloor && (im->bneed == UINT64_MAX || vks_va_free() < im->bneed)) b = im->bfloor;
    if (im->dcap && !im->rs) { uint32_t bd = dense_floor(&im->d, &im->L, b); if (bd > b) b = bd; }   // (a dense image under DM_VK_SPARSE_DENSE_MB: no rebase to a start the cap moves back)
    int moved = vmin != im->vmin; uint64_t part = vka_rp_prep_fence(); if (!part) part = vka_rp_fence();
    if (im->vretry) im->swap_fence = part;   // (what the last upload could not fill is filled by this part)
    if (moved) {   // the views start elsewhere: the texture IDs that name it are written again
        if (g_rebase < 32) VLOGQ(tex, "sparse texture serial %llu %ux%u format %#x: sampled from level %u (was %u)", (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, vmin, im->vmin);
        // Finer levels are filled by this part, but the parts still on the GPU read the slot when they run: it changes once they are done. Coarser ones are filled already, or wait for an earlier fence
        // ponytail: not for a change of single layers alone (sparse_layers), which is written at once as before
        if (vmin < im->vmin) im->swap_fence = part;
        im->vmin = vmin;
    }
    // A new image (rebase): its barrier and its whole upload in the upload batch when cb is the replay's (nothing recorded before reads the new image)
    if (im->d.target != NVN_TEXTURE_TARGET_3D && (b < im->base || b >= im->base + 2)) {
        VkCommandBuffer ucb = cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE;
        int made = img_rebase(im, b, ucb ? ucb : cb);
        if (made) upload_sparse(im, ucb ? ucb : cb, 1);
        if (ucb) vka_up_end();
        if (made) { im->swap_fence = part; return 1; }
    }
    if (changed) moved |= upload_sparse(im, cb, 0);
    else sparse_wait_va(sparse_need(im));   // space alone changed, nothing to upload on the old image
    if (moved) sparse_redirty(im);
    return changed;
}
#endif
