// Drawing, one part: render passes, their targets, and the barriers around them
#if defined(__ANDROID__)
#include "vka_draw_parts.h"
_Atomic long vka_scene_px;   // pixels of the largest pass with colour and depth since the last shown frame (vka_present.c, hle_oe.c dm_auto_frame)
struct r_state R;
// Most draws of a tile have the same scissor. Keep distinct scissor rectangles so distant tiles do not turn into a whole-cache copy.
static struct block_target {
    vka_img *im;
    uint32_t lv, l0;
    VkRect2D *rects;
    int n, cap;
} block_rt[8];
void block_dirty(int i, VkRect2D r) {
    struct block_target *t = &block_rt[i];
    if (t->n < 0 || !r.extent.width || !r.extent.height) return;
    for (int j = 0; j < t->n; j++) if (!memcmp(&t->rects[j], &r, sizeof r)) return;
    if (t->n == t->cap) {
        int cap = t->cap ? 2 * t->cap : 8;
        VkRect2D *p = realloc(t->rects, cap * sizeof *p);
        if (!p) { t->n = -1; return; }   // keep the whole render area on allocation failure
        t->rects = p; t->cap = cap;
    }
    t->rects[t->n++] = r;
}
void block_mark(int i) {   // a real write of colour slot i (pass setup alone is none): a compressed texture made over its image later catches up from it
    if (R.block_new & (1u << i)) { block_rt[i].im->block_wrote = 1; R.block_new &= ~(1u << i); }
}
// Inline uniform updates (OP_UPDATE_UB) that came with a render pass open (DM_VK_UB_DEFER, default 1): Vulkan forbids vkCmdCopyBuffer inside a rendering pass, and ending the
// pass for each update split Splatoon Raiders' 6400x6400 ink-map occlusion-query pass 150-1,550 times a frame (7 inline updates per query). While R.on is open, the updates are
// recorded in g_gw at once (vka_tex_gw_update) and coalesced here: draws in the pass whose uniform buffers overlap UB bind a scratch shadow reconstructed by vka_tex_gw_read, a
// draw whose non-UBO buffers overlap UB (or whose UBO has an uncompleted opaque GPU write) ends the pass first (ub_hazard), and vka_rp_end flushes UB to placed guest RAM
ub_queue UB;
struct ub_shadow_state ub_shadow;
ub_memo ub_shadows;
int vka_ub_overlaps(uint64_t addr, uint64_t size) {
    uint64_t b = V.ub_join ? ub_range_end(addr, size) : addr + size;
    if (!UB.n || !size || b <= UB.lo || addr >= UB.hi) return 0;
    for (int i = 0; i < UB.n; i++) if (UB.e[i].dst < b && addr < UB.e[i].dst + UB.e[i].n) return 1;
    return 0;
}
void ub_apply(uint64_t addr, void *out, size_t size) {
    uint64_t b = V.ub_join ? ub_range_end(addr, size) : addr + size;
    if (!UB.n || !size || b <= UB.lo || addr >= UB.hi) return;
    uint8_t *c = out;
    for (int i = 0; i < UB.n; i++) {
        uint64_t lo = UB.e[i].dst > addr ? UB.e[i].dst : addr, hi = UB.e[i].dst + UB.e[i].n < b ? UB.e[i].dst + UB.e[i].n : b;
        if (lo < hi) memcpy(c + (lo - addr), UB.e[i].data + (lo - UB.e[i].dst), (size_t)(hi - lo));
    }
}
static void ub_flush(void) {
    if (!UB.n) return;
    int n = UB.n; UB.n = 0; ub_shadow.valid = 0;
    int trace_buffers = VKA_ENV("DM_VK_CRUMBS", 0) >= 5;
    if (V.ub_shadows) ub_shadows.live = 0;
    uint64_t last_d = 0, last_n = 0;
    vka_rw_pre(g_draw_cb);
    vka_span batch = {0};
    uint64_t offset = 0;
    if (V.ub_join && n > 1) {
        uint64_t total = 0;
        for (int i = 0; i < n; i++) total += (UB.e[i].n + 15) & ~UINT64_C(15);
        vka_scratch(total, 16, &batch);
    }
    for (int i = 0; i < n; i++) {
        uint64_t dst = UB.e[i].dst, sz = UB.e[i].n; const uint8_t *data = UB.e[i].data;
        for (int j = 0; j < i; j++) if (UB.e[j].dst < dst + sz && dst < UB.e[j].dst + UB.e[j].n) { vka_barrier(g_draw_cb); break; }
        vka_span s;
        if (batch.buf) {
            s = (vka_span){batch.buf, batch.ptr + offset, batch.off + offset};
            offset += (sz + 15) & ~UINT64_C(15);
        } else if (!vka_scratch(sz, 16, &s)) {
            if (vka_update_inline(g_draw_cb, dst, sz, data, 1)) { last_d = dst; last_n = sz; }
            continue;
        }
        memcpy(s.ptr, data, (size_t)sz);
        for (uint64_t done = 0; done < sz;) {
            VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run(dst + done, sz - done, &b, &o);
            if (!k) {
                extern void prefix_update_drop(uint64_t, uint64_t, uint64_t, const char *);
                prefix_update_drop(dst, sz, done, "deferred");
                VRED_ONCE("inline buffer update at %#llx is not in placed guest RAM", (unsigned long long)(dst + done));
                break;
            }
            VkBufferCopy c = {s.off + done, o, k}; vk.vkCmdCopyBuffer(g_draw_cb, s.buf, b, 1, &c); done += k;
            if (trace_buffers) {
                extern void prefix_transfer_note(VkBuffer, VkDeviceSize, VkDeviceSize, const char *);
                prefix_transfer_note(b, o, k, "deferred");
            }
        }
        last_d = dst; last_n = sz;
    }
    vka_barrier(g_draw_cb);
    if (last_n) vka_rw_point(g_draw_cb, 'u', 0, last_n, last_d);
}
int vka_rp_ub_defer(uint64_t dst, uint64_t n, const void *data) {
    if (!R.on || !n || n > 65536 || !VKA_ENV("DM_VK_UB_DEFER", 1)) return 0;
    for (uint64_t done = 0; done < n;) {
        VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run(dst + done, n - done, &b, &o);
        if (!k) return 0;
        done += k;
    }
    int changed;
    if (V.ub_join) {
        if (!ub_enqueue(&UB, dst, n, data, 1, vka_ub_write_epoch(), &changed)) return 0;
        if (!changed) return 1;
    } else if (!ub_enqueue(&UB, dst, n, data, 0, 0, &changed)) return 0;
    if (V.ub_shadows) ub_memo_touch(&ub_shadows, dst, n);
    else { ub_shadow.seq++; ub_shadow.valid = 0; }
    vka_tex_gw_update(dst, n, data);
    { void inst_reset_on_ub(void); inst_reset_on_ub(); }
    return 1;
}
struct pc_state PC;
static void pc_flush(void) { int n = PC.n; PC.n = 0; for (int i = 0; i < n; i++) vka_clear_outside(&PC.c[i]); }
int rt_same(const p_set_rt *a, int ha, const p_set_rt *b, int hb) {
    if (!ha || !hb) return !ha && !hb;
    if (a->n != b->n || a->depth != b->depth || !!a->has_dview != !!b->has_dview || (a->has_dview && !view_same(&a->dview, &b->dview))) return 0;
    for (int i = 0; i < a->n && i < 8; i++) {
        if (a->color[i] != b->color[i] || !!a->has_cview[i] != !!b->has_cview[i]) return 0;
        if (a->color[i] && a->has_cview[i] && !view_same(&a->cview[i], &b->cview[i])) return 0;
    }
    return 1;
}
int vka_rt_same(const p_set_rt *a, int ha, const p_set_rt *b, int hb) { return rt_same(a, ha, b, hb); }
// ---------- Classic render passes (DM_VK_CLASSIC_RP) ----------
// The game's passes as VkRenderPass objects begun with an imageless VkFramebuffer instead of dynamic rendering. Qualcomm's driver (Adreno 740, 512.863) spends 13 us of
// CPU in a vkCmdBeginRendering + vkCmdEndRendering pair at the least and ~40 us in Donkey Kong Bananza's level (a quarter of the encoder thread, with ~110 passes a frame);
// a render pass with an imageless framebuffer takes ~1.5 us (a Vulkan micro-benchmark on the same device). Render passes and framebuffers are made once per shape and kept (by targets' formats,
// loads and clears; by each attachment's image flags, usage, size and view formats); every attachment stays in GENERAL as before. Pipelines are made against a render
// pass of the same formats (vka_rp_compat: Vulkan's compatibility ignores loads and clears); graphics pipeline libraries take the same render pass (vka_pso.c gpl_link). Restart only
int vka_classic_rp(void) {   // decided once, after the device is made (V.imageless): pipelines and passes must agree for the whole run
    static int on = -1;
    if (on < 0 && V.dev) { const char *e = getenv("DM_VK_CLASSIC_RP"); int want = e && atoi(e) != 0; on = want && V.imageless;
        if (on) VLOG("classic render passes (DM_VK_CLASSIC_RP)"); else if (want) VRED("classic render passes (DM_VK_CLASSIC_RP) need imagelessFramebuffer, which this device lacks: dynamic rendering"); }
    return on > 0;
}
typedef struct { VkFormat cf[8]; uint32_t n; VkFormat ds; uint32_t d, s, samples, clear; } rpkey;   // clear: bit i colour i, bit 8 depth, bit 9 stencil
_Static_assert(sizeof(rpkey) <= VKRL_KEYMAX, "rpkey fits the render pass list's key");
// Every shape's render pass is kept for the run (the pipelines made against it hold no reference, but each pass begun with it does until its fence): the list grows, so a
// shape past any cap never makes a new VkRenderPass per pass (the 256-entry array this was did, and leaked one at each). Passes and pipelines take separate objects of
// the same shape (vka_rplist.h: use VKRL_PASS or VKRL_PIPE), so a render pass the driver was given in a pipeline create it refused is never begun; DM_VK_RP_SHARED=1
// (read once) gives pipelines the passes' objects, as before 2026-11-21 (the A/B for Qualcomm's crash in vkCmdBeginRenderPass after refused pipelines)
static vkrl g_rpl;
static pthread_mutex_t g_rpmu = PTHREAD_MUTEX_INITIALIZER;
static VkRenderPass rp_obtain(const rpkey *k, int use) {
    pthread_mutex_lock(&g_rpmu);
    VkRenderPass have = (VkRenderPass)vkrl_find(&g_rpl, use, k, sizeof *k);
    if (have) { pthread_mutex_unlock(&g_rpmu); return have; }
    VkAttachmentDescription at[9]; VkAttachmentReference cr[8], dr; uint32_t na = 0;
    VkSampleCountFlagBits sc = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
    for (uint32_t i = 0; i < k->n; i++) {
        if (k->cf[i] == VK_FORMAT_UNDEFINED) { cr[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL}; continue; }
        at[na] = (VkAttachmentDescription){0, k->cf[i], sc, k->clear >> i & 1 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                           VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        cr[i] = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_GENERAL};
    }
    if (k->ds) {
        at[na] = (VkAttachmentDescription){0, k->ds, sc, k->d && (k->clear >> 8 & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                           k->s && (k->clear >> 9 & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        dr = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_GENERAL};
    }
    VkSubpassDescription sd = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, k->n, cr, NULL, k->ds ? &dr : NULL, 0, NULL};
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = na, .pAttachments = at, .subpassCount = 1, .pSubpasses = &sd};
    VkRenderPass r = VK_NULL_HANDLE; VkResult e = vk.vkCreateRenderPass(V.dev, &ci, NULL, &r);
    if (e) { VRED_ONCE("vkCreateRenderPass %d", e); r = VK_NULL_HANDLE; }
    else {
        if (!vkrl_add(&g_rpl, use, k, sizeof *k, (uint64_t)r)) VRED_ONCE("render pass list: out of memory");
        if ((g_rpl.n & (g_rpl.n - 1)) == 0 && g_rpl.n >= 256) VLOG("classic render passes: %d shapes", g_rpl.n);
    }
    pthread_mutex_unlock(&g_rpmu);
    return r;
}
VkRenderPass vka_rp_compat(const VkFormat *cf, uint32_t n, VkFormat df, VkFormat sf, uint32_t samples) {
    static int shared = -1; if (shared < 0) shared = VKA_ENV("DM_VK_RP_SHARED", 0) != 0;
    rpkey k; memset(&k, 0, sizeof k);
    if (n > 8) n = 8; memcpy(k.cf, cf, n * sizeof *cf); k.n = n; k.ds = df ? df : sf; k.d = df != 0; k.s = sf != 0; k.samples = samples ? samples : 1;
    return rp_obtain(&k, shared ? VKRL_PASS : VKRL_PIPE);
}
// The driver refused a whole graphics pipeline made against rp (vka_pso.c full_pipeline): rp is retired for later pipelines of its shape (vka_rplist.h). One line per
// render pass, the first 16
void vka_rp_refused(VkRenderPass rp, VkResult r) {
    if (!rp) return;
    pthread_mutex_lock(&g_rpmu);
    int first = vkrl_refused(&g_rpl, (uint64_t)rp); vkrl_ent *x = vkrl_of(&g_rpl, (uint64_t)rp); int pipe = x && x->use == VKRL_PIPE; uint32_t nref = g_rpl.refused, nret = g_rpl.retired;
    pthread_mutex_unlock(&g_rpmu);
    static _Atomic int n;
    if (first && atomic_fetch_add(&n, 1) < 16)
        VLOG("classic render passes: a pipeline made against render pass %#llx was refused (%d): %s (%u refusals, %u render passes retired so far)", (unsigned long long)(uint64_t)rp, r,
             pipe ? "that render pass is no longer given to pipelines (passes never begin it)" : "passes begin that render pass (DM_VK_RP_SHARED=1)", nref, nret);
}
// For the crash report (vka_enc.c crash_note, in the signal handler: no lock, read only): what the list knows of a render pass the encoder was beginning
void vka_rp_crash_note(uint64_t rp) {
    const vkrl_ent *x = NULL;
    for (int i = 0; i < g_rpl.n; i++) if (g_rpl.e[i].rp == rp) { x = &g_rpl.e[i]; break; }
    if (!x) { fprintf(stderr, "[dm] fault render pass: %#llx is not in the classic render pass list (%d)\n", (unsigned long long)rp, g_rpl.n); return; }
    const rpkey *k = (const rpkey *)x->key;
    fprintf(stderr, "[dm] fault render pass: %#llx, %s object, %u colour (%d %d %d %d), depth/stencil %d, samples %u, clears %#x; pipelines refused against it %u; in the run %u refused, %u retired\n",
            (unsigned long long)rp, x->use == VKRL_PIPE ? "pipeline" : "pass", k->n, k->cf[0], k->cf[1], k->cf[2], k->cf[3], k->ds, k->samples, k->clear, x->refused, g_rpl.refused, g_rpl.retired);
}
typedef struct { VkImageCreateFlags fl; VkImageUsageFlags u; uint32_t w, h, nl, nvf; VkFormat vf[6]; } fbatt;
typedef struct { VkRenderPass rp; uint32_t w, h, layers, na; fbatt a[9]; } fbkey;
// Imageless framebuffers by shape, kept for the run (they name no image, so an image's end does not end them). An open-addressed table that doubles at half full: with
// classic passes on, every pipeline is made against a VkRenderPass, so a pass that fell back to dynamic rendering for want of a framebuffer would draw with pipelines
// it is not compatible with
typedef struct { fbkey k; VkFramebuffer fb; uint64_t h; int used; } fbent;
static fbent *g_fbc;
static uint32_t g_fbcap, g_fbn;
static uint64_t fb_hash(const fbkey *k) { uint64_t h = 1469598103934665603ull; const uint8_t *p = (const uint8_t *)k; for (size_t i = 0; i < sizeof *k; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }
static int fb_grow(void) {
    uint32_t nc = g_fbcap ? 2 * g_fbcap : 1024; fbent *n = calloc(nc, sizeof *n);
    if (!n) return 0;
    for (uint32_t i = 0; i < g_fbcap; i++) if (g_fbc[i].used) { uint32_t j = (uint32_t)g_fbc[i].h & (nc - 1); while (n[j].used) j = (j + 1) & (nc - 1); n[j] = g_fbc[i]; }
    free(g_fbc); g_fbc = n; g_fbcap = nc;
    if (nc > 1024) VLOG("classic render passes: framebuffer table %u entries", nc);
    return 1;
}
static VkFramebuffer fb_obtain(const fbkey *k) {   // (the recording thread only)
    if (2 * (g_fbn + 1) > g_fbcap && !fb_grow()) { VRED_ONCE("framebuffer table: out of memory"); return VK_NULL_HANDLE; }
    uint64_t h = fb_hash(k); uint32_t i = (uint32_t)h & (g_fbcap - 1);
    for (; g_fbc[i].used; i = (i + 1) & (g_fbcap - 1)) if (g_fbc[i].h == h && !memcmp(&g_fbc[i].k, k, sizeof *k)) return g_fbc[i].fb;
    VkFramebufferAttachmentImageInfo ai[9];
    for (uint32_t a = 0; a < k->na; a++) ai[a] = (VkFramebufferAttachmentImageInfo){VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO, NULL, k->a[a].fl, k->a[a].u, k->a[a].w, k->a[a].h, k->a[a].nl, k->a[a].nvf, k->a[a].vf};
    VkFramebufferAttachmentsCreateInfo fa = {VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO, NULL, k->na, ai};
    VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .pNext = &fa, .flags = VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT, .renderPass = k->rp, .attachmentCount = k->na,
                                  .width = k->w, .height = k->h, .layers = k->layers};
    VkFramebuffer fb = VK_NULL_HANDLE; VkResult e = vk.vkCreateFramebuffer(V.dev, &ci, NULL, &fb);
    if (e) { VRED_ONCE("vkCreateFramebuffer %d", e); return VK_NULL_HANDLE; }
    g_fbc[i].k = *k; g_fbc[i].h = h; g_fbc[i].fb = fb; g_fbc[i].used = 1; g_fbn++;
    return fb;
}
static fbatt fb_att(const vka_img *im, uint32_t lv, uint32_t nl, VkFormat view) {
    fbatt a; memset(&a, 0, sizeof a);
    a.fl = im->cflags; a.u = im->usage; if (view != im->f.vk && (a.u & VK_IMAGE_USAGE_STORAGE_BIT)) a.u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;   // (as vka_view restricts an sRGB view)
    a.w = im->w >> lv ? im->w >> lv : 1; a.h = im->h >> lv ? im->h >> lv : 1; a.nl = nl;
    if (im->nvf) { a.nvf = im->nvf; memcpy(a.vf, im->vf, sizeof a.vf); } else { a.nvf = 1; a.vf[0] = view; }
    return a;
}
static void bcrt_flush(void);   // block-compressed render targets (below)
// DM_VK_PARTLOG: the depth state of the draws into a depth target in the part in progress, logged with the part's end (vka_rp_zstats); DM_VK_ZLOG=1 also logs each draw of a
// depth pass of at least DM_VK_ZLOG_MIN (default 4096) pixels a side and each such pass's begin and end (up to DM_VK_ZLOG_LINES lines, default 30000). For the Turnip LRZ hang
// (docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"): Turnip's LRZ is invalidated for the rest of a pass by a depth compare direction change
// and by depth writes with ALWAYS / NOT_EQUAL, and is affected by clears inside the pass, stencil, depth bias and discard
struct zs_state g_zs;
int g_zdir, g_zlog_pass;
uint32_t g_zlog_n, g_zpart_d;
// DM_VK_RT_LOG=<w>x<h> (diagnostic, live): every render pass whose render area is that size logs its begin (`rt log pass`: targets, load ops, clear values) and each
// draw in it (`rt log draw`: shaders, primitive, counts, indirect, raster / depth / stencil state, colour masks, blend, alpha test, viewport, scissor); draws a render
// condition skips into targets of that size (`rt log draw … skipped by a render condition`, vka_exec.c) and draws that end early (empty scissor, both faces culled). To
// see why a small pass (Ocarina of Time's 213x120 light-volume tiles) leaves its target as cleared. DM_VK_RT_LOG_LINES (live, default 400): lines in a run, only logged ones count
uint32_t g_rtl_gen = UINT32_MAX, g_rtl_w, g_rtl_h, g_rtl_d;
int g_rtl_pass;
static _Atomic int g_rtl_lines;
// DM_VK_RT_LOG=skips or skips@<first frame> samples counted draw failures only.
// Keep the normal pass log mutually exclusive. Changing the start frame rearms the sample.
unsigned g_rtl_first, g_rtl_epoch;
int g_rtl_skips;
void rtl_update(void) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g == g_rtl_gen) return;
    g_rtl_gen = g;
    g_rtl_w = g_rtl_h = 0;
    char b[64], tail;
    unsigned w, h, first = 0;
    int skips = 0;
    if (vka_env_str("DM_VK_RT_LOG", b, sizeof b)) {
        if (sscanf(b, "%ux%u", &w, &h) == 2) { g_rtl_w = w; g_rtl_h = h; }
        else if (!strcmp(b, "skips") || (sscanf(b, "skips@%9u%c", &first, &tail) == 1 && b[6] >= '0' && b[6] <= '9')) skips = 1;
    }
    if (skips && (!g_rtl_skips || first != g_rtl_first)) g_rtl_epoch++;
    g_rtl_skips = skips;
    g_rtl_first = first;
}
static int rtl_size(uint32_t w, uint32_t h) {
    rtl_update();
    return g_rtl_w && w == g_rtl_w && h == g_rtl_h;
}
int rtl_room(void) { int lim = VKA_ENV("DM_VK_RT_LOG_LINES", 400), n = atomic_load(&g_rtl_lines); while (n < lim) if (atomic_compare_exchange_weak(&g_rtl_lines, &n, n + 1)) return 1; return 0; }
// Replay thread only. Use resolved stages as they stand at the skip site. Zero means
// unavailable, including early exits. Never request a shader just to log its key.
__attribute__((cold, noinline)) void rtl_counted_skip(unsigned reason, unsigned device, int site, vka_shader *const *sh,
        const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    static const char *const names[] = {"unbound", "absent", "refused", "compiling", "no-pipeline", "bind", "pass", "state", "other"};
    _Static_assert(sizeof names / sizeof *names == VKS_REASONS, "missing draw skip reason");
    // Device failures share the 'other' counter. Keep a small separate sample for each.
    static struct { unsigned epoch, n; struct { uint64_t producer, fs; } pair[4]; } seen[VKS_REASONS + VKS_N];
    if (reason >= VKS_REASONS || device > VKS_N) return;
    unsigned bucket = device == VKS_N ? reason : VKS_REASONS + device;
    typeof(*seen) *s = &seen[bucket];
    if (s->epoch != g_rtl_epoch) { s->epoch = g_rtl_epoch; s->n = 0; }
    if (s->n == 4) return;
    uint64_t frame = vka_frame();
    if (frame < g_rtl_first) return;
    const vka_shader *p = sh ? (sh[7] ? sh[7] : sh[0]) : NULL;
    uint64_t producer = p ? p->key : 0, fs = sh && sh[1] ? sh[1]->key : 0;
    for (unsigned i = 0; i < s->n; i++) if (s->pair[i].producer == producer && s->pair[i].fs == fs) return;
    if (!rtl_room()) return;
    s->pair[s->n++] = (typeof(*s->pair)){ producer, fs };
    const tex_t *t = NULL;
    int slot = -1;
    if (has_rt && rt) {
        for (int i = 0; i < rt->n && i < 8; i++) if (rt->color[i]) { slot = i; t = rt->color[i]; break; }
        if (!t) t = rt->depth;
    }
    char target[96] = "none", box[64] = "none";
    if (t) snprintf(target, sizeof target, "%s slot=%d serial=%llu %ux%u", slot < 0 ? "depth" : "color", slot,
                    (unsigned long long)t->serial, (unsigned)t->d.width, (unsigned)t->d.height);
    if (has_sc && sc) snprintf(box, sizeof box, "%d,%d,%d,%d", sc->x, sc->y, sc->w, sc->h);
    VLOG("rt counted skip frame=%llu reason=%s site=%d draw=%s mode=%s producer=%016llx fs=%016llx target=%s scissor=%s",
         (unsigned long long)frame, device == VKS_N ? names[reason] : vks_name[device], site,
         di ? "indexed" : dw && dw->prim == NVN_PRIM_MESH ? "mesh" : "plain",
         (dw ? dw->mdi_cnt : di && di->mdi_cnt) ? "multi" : (dw ? dw->ind : di && di->ind) ? "indirect" : "direct",
         (unsigned long long)producer, (unsigned long long)fs, target, box);
}
static uint64_t key_of(const prog_t *p, int st) { vka_progsh ps; return p && vka_prog_shaders(p, &ps) && ps.sh[st] ? ps.sh[st]->key : 0; }   // DM_VK_RT_LOG
static void grid_unbound_skip(const p_set_rt *rt, const vka_dstate *d, const char *why) {
    for (int i = 0; i < rt->n && i < 8; i++) {
        const tex_t *t = rt->color[i];
        if (!t || (t->d.format!=0xd) || !vka_grid_desc(t->d.width, t->d.height, t->d.format, t->d.levels)) continue;
        char ctx[160];
        if (!vka_grid_paint_context(ctx, sizeof ctx, 1)) return;
        const view_t *v = rt->has_cview[i] ? &rt->cview[i] : NULL;
        VLOG("%s op=skip tex=%llu mem=%p fmt=%#x w=%u c=%d lv=%u layer=%u prog=%p channels=%x why=%s",
             ctx, (unsigned long long)t->serial, (void *)t->mem, t->d.format, t->d.width, i,
             (unsigned)(v && v->set_levels ? v->base_level : 0), (unsigned)(v && v->set_layers ? v->min_layer : 0),
             (void *)d->bst[1], (unsigned)(d->chmask.mask >> (4 * i)) & 15u, why);
    }
}
// A draw the replay does not record into a DM_VK_RT_LOG pass: why, with the bound programs' keys (vka_exec.c for render conditions)
void vka_rtlog_skip(const p_set_rt *rt, int has_rt, const vka_dstate *d, const char *why) {
    if (!has_rt || !rt) return;
    if (vka_grid_enabled) grid_unbound_skip(rt, d, why);
    const tex_t *t = rt->n > 0 && rt->color[0] ? rt->color[0] : rt->depth; if (!t) return;
    if (!rtl_size(t->d.width, t->d.height) || !rtl_room()) return;
    uint64_t vka_frame(void);
    VLOG("rt log draw: frame %llu into %ux%u (colour 0 serial %llu): vertex %016llx mesh %016llx fragment %016llx %s", (unsigned long long)vka_frame(), t->d.width, t->d.height,
         (unsigned long long)t->serial, (unsigned long long)key_of(d->bst[0], 0), (unsigned long long)key_of(d->bst[7], 7), (unsigned long long)key_of(d->bst[1], 1), why);
}
int zlog_room(void) { static int lim = -1; if (lim < 0) lim = VKA_ENV("DM_VK_ZLOG_LINES", 30000); return g_zlog_n < (uint32_t)lim && (g_zlog_n++, 1); }
void vka_rp_zstats(char *b, size_t n) {
    size_t k = (size_t)snprintf(b, n, "; depth draws %u: test %u write %u ops", g_zs.nd, g_zs.nt, g_zs.nw);
    for (int i = 0; i < 8 && k < n; i++) if (g_zs.op[i]) k += (size_t)snprintf(b + k, n - k, " %d:%u", i, g_zs.op[i]);
    if (k < n) snprintf(b + k, n - k, ", direction flips %u, writes with ALWAYS/NOT_EQUAL %u, stencil %u, bias %u, discard %u, clears in a pass %u, passes begun %u (%u with a depth clear), game barriers kept %u, timestamps in a pass %u",
                        g_zs.flips, g_zs.naw, g_zs.ns, g_zs.nb, g_zs.nrd, g_zs.ncl, g_zs.npb, g_zs.nlc, g_zs.nbk, g_zs.nts);
    memset(&g_zs, 0, sizeof g_zs); g_zpart_d = 0;
}
void vka_rp_note_ts(void) { if (R.on && R.df) g_zs.nts++; if (g_zlog_pass && zlog_room()) VLOG("zlog timestamp inside pass %llu", (unsigned long long)vka_n_rp); }
// Game barriers (OP_BARRIER) that came with a pass open: taken inside it (DM_VK_BAR_KEEP), ended it at once, ended it later at a draw that needed it (bar_hazard)
uint64_t g_bar_in, g_bar_kept, g_bar_late;
uint64_t g_pw[PW_N];
int vka_rp_on(void) { return R.on; }
// For a tile renderer the stored attachments are complete at pass end. Keep the last
// draw's shader pair alongside the number of draw commands in this pass.
uint32_t crash_draws;
uint64_t crash_shader, crash_pixel;
const char *crash_kind;

struct iw_batch *g_iw;
// ponytail: 128 is as far as it is measured (Adreno 740, 3072x3072: 0.3 ms less at 60 to 119 draws alike); raise it when a heavier pass is measured
void vka_rp_end(void) {
    vka_rcg_pass_end();   // conditional rendering begun in the pass ends in it, before anything else is recorded (vka_exec.c Render conditions on the GPU)
    if (PC.n) pc_flush();
    if (!R.on) return;
    if (g_zlog_pass && zlog_room()) VLOG("zlog pass %llu end", (unsigned long long)vka_n_rp);
    g_zlog_pass = 0;
    vka_oq_pass_end();   // an occlusion query active in the pass ends inside it
    if (R.classic) vk.vkCmdEndRenderPass(g_draw_cb); else vk.vkCmdEndRendering(g_draw_cb);
    vka_rcg_results();   // its occlusion queries' results, for conditions later in this submission: the barrier below orders the copy too
    vka_barrier(g_draw_cb);   // the pass's writes before whatever reads them next (copies, the present, the next pass's samples)
    if (atomic_load_explicit(&vka_crash_active, memory_order_relaxed) && crash_draws) {
        vka_crash_mark(crash_kind, vka_n_rp, crash_draws, crash_shader, crash_pixel);
        crash_draws = 0;
    }
    if (g_iw) ind_watch_copy();
    vka_xp_ts(g_draw_cb, 1);
    for (unsigned slots = R.block_mask; slots; slots &= slots - 1) {
        int i = __builtin_ctz(slots);
        struct block_target *t = &block_rt[i];
        if (t->n < 0) vka_block_store(g_draw_cb, t->im, t->lv, t->l0, R.layers, R.area);
        for (int j = 0; j < t->n; j++) vka_block_store(g_draw_cb, t->im, t->lv, t->l0, R.layers, t->rects[j]);
        vka_block_unref(t->im);
    }
    bcrt_flush();        // block-compressed targets drawn through shadows: their blocks back (bcrt_attach)
    ub_flush();          // inline uniform updates deferred during the pass: copied into placed guest RAM
    R.on = 0; vka_tex_feedback(NULL, NULL, 0);
    vka_crumb(g_draw_cb, CR_PASS_END, (uint64_t)R.area.extent.width << 32 | R.area.extent.height);   // DM_VK_CRUMBS=2
    if (vka_nan_on()) vka_nan_pass(g_draw_cb, R.cim, R.clv, R.cl0, R.nci);
}
// Block-compressed textures as render targets. A GPU block encoder (agl's BC4 encoder; Ocarina of Time fills a 64x64x64 BC4 volume one depth plane a pass) draws into
// a BC texture through a view in an uncompressed format of the block's size (RGBA16UI for BC4's 8-byte blocks), one texel per 4x4 block: on the Switch the view's texels are
// the texture's blocks. Vulkan attaches no compressed image, so such a pass draws into an uncompressed shadow of blocks x blocks in the view's format (a texture of the
// replay's own, one per format, size and layer count), filled from the texture's level (or its layers, or a 3D texture's depth planes) by a copy before the pass and copied
// back after it (vkCmdCopyImage between size-compatible formats: a texel of one is a block of the other; the last block may reach past the level). DM_VK_BC_RT=0: none
static int bc_fmt(const vka_fmt *f) { return f->bw > 1 || f->bh > 1; }   // (vka_tex.c compressed)
static struct { int fmt; uint32_t w, h, nl; uint64_t used; tex_t t; } g_bcsh[16];
static int g_nbcsh; static uint64_t g_bcuse, g_bcdone;   // (the recording thread only) uses, and those of ended passes: a pass gives each of its targets a shadow of its own
static vka_img *bcrt_shadow(int fmt, uint32_t w, uint32_t h, uint32_t nl) {
    int k = 0; while (k < g_nbcsh && !(g_bcsh[k].used <= g_bcdone && g_bcsh[k].fmt == fmt && g_bcsh[k].w == w && g_bcsh[k].h == h && g_bcsh[k].nl == nl)) k++;
    if (k == g_nbcsh) {
        if (k == 16) {   // the one used longest ago makes room; a pass has at most 8, the last ones used
            k = 0; for (int i = 1; i < 16; i++) if (g_bcsh[i].used < g_bcsh[k].used) k = i;
            mtl_tex_release(&g_bcsh[k].t); g_nbcsh--; }
        tex_t *t = &g_bcsh[k].t; memset(t, 0, sizeof *t);
        t->d.target = nl > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D; t->d.format = (uint32_t)fmt; t->d.width = w; t->d.height = h; t->d.depth = nl; t->d.levels = 1;
        nvn_tex_layout(&t->d, &t->L); t->serial = nvn_new_serial();
        g_bcsh[k].fmt = fmt; g_bcsh[k].w = w; g_bcsh[k].h = h; g_bcsh[k].nl = nl; g_nbcsh++;
        VLOGQ(draw, "block-compressed render target: a shadow of %ux%u x%u in NVN format %#x (serial %llu)", w, h, nl, (unsigned)fmt, (unsigned long long)t->serial);
    }
    g_bcsh[k].used = ++g_bcuse; return vka_tex_get(&g_bcsh[k].t, g_draw_cb);   // (looked up each time: the image may have been let go and made again)
}
static VkImageCopy bcrt_region(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, uint32_t w, uint32_t h, int back) {
    int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    VkImageSubresourceLayers bc = {VK_IMAGE_ASPECT_COLOR_BIT, lv, is3d ? 0 : l0, is3d ? 1 : nl}, sh = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, nl};
    VkOffset3D bo = {0, 0, is3d ? (int32_t)l0 : 0}, so = {0, 0, 0};
    // w x h is in the source's texels: the compressed level's size copying in, the shadow's blocks copying back; a 3D texture's depth planes are the shadow's layers
    VkExtent3D ex = {w, h, is3d ? nl : 1};
    return back ? (VkImageCopy){sh, so, bc, bo, ex} : (VkImageCopy){bc, bo, sh, so, ex};
}
// The shadow's view for colour target i of a pass, or VK_NULL_HANDLE (not this case, or it cannot: logged); *f the view's format, *shp the shadow
static VkImageView bcrt_attach(const p_set_rt *rt, int i, vka_img *im, const vka_fmt *f, uint32_t *w, uint32_t *h, uint32_t *nlo, vka_img **shp) {
    if (!VKA_ENV("DM_VK_BC_RT", 1) || !(rt->has_cview[i] && rt->cview[i].set_format) || !bc_fmt(&im->f) || f->kind >= 3 || bc_fmt(f) || f->bpb != im->f.bpb) return VK_NULL_HANDLE;
    uint32_t lv, l0, nl; rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
    if (lv >= im->levels || !nl || R.nbc == 8) return VK_NULL_HANDLE;
    uint32_t mw = im->w >> lv ? im->w >> lv : 1, mh = im->h >> lv ? im->h >> lv : 1;
    uint32_t bw = (mw + im->f.bw - 1) / im->f.bw, bh = (mh + im->f.bh - 1) / im->f.bh;
    vka_img *sh = bcrt_shadow(rt->cview[i].format, bw, bh, nl);
    if (!sh || !(sh->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) { VRED_ONCE("block-compressed render target: no shadow image of NVN format %#x: not drawn into", rt->cview[i].format); return VK_NULL_HANDLE; }
    vka_tex_own(im, g_draw_cb); vka_tex_own(sh, g_draw_cb);
    VkImageView v = vka_view(sh, f->view, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, nl, NULL);
    if (!v) return VK_NULL_HANDLE;
    VkImageCopy rc = bcrt_region(im, lv, l0, nl, mw, mh, 0);   // what the texture holds, for a pass that loads it or covers only part of it
    vka_img_read(im);
    vka_barrier(g_draw_cb); vk.vkCmdCopyImage(g_draw_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sh->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rc); vka_barrier(g_draw_cb);
    R.bc[R.nbc].im = im; R.bc[R.nbc].sh = sh; R.bc[R.nbc].lv = lv; R.bc[R.nbc].l0 = l0; R.bc[R.nbc].nl = nl; R.bc[R.nbc].bw = bw; R.bc[R.nbc++].bh = bh;
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOGQ(draw, "block-compressed render target: texture serial %llu (NVN format %#x, %ux%u level %u, layers or planes %u+%u) drawn through a %ux%u shadow in NVN format %#x",
        (unsigned long long)im->serial, im->d.format, mw, mh, lv, l0, nl, bw, bh, rt->cview[i].format);
    *w = bw; *h = bh; *nlo = nl; *shp = sh;
    return v;
}
static void bcrt_flush(void) {   // the shadows' blocks into their textures (after the pass's barrier)
    g_bcdone = g_bcuse; if (!R.nbc) return;
    for (int k = 0; k < R.nbc; k++) {
        VkImageCopy rc = bcrt_region(R.bc[k].im, R.bc[k].lv, R.bc[k].l0, R.bc[k].nl, R.bc[k].bw, R.bc[k].bh, 1);
        vk.vkCmdCopyImage(g_draw_cb, R.bc[k].sh->img, VK_IMAGE_LAYOUT_GENERAL, R.bc[k].im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
        vka_img_written(R.bc[k].im, VKA_SUP_COPY);
    }
    R.nbc = 0; vka_barrier(g_draw_cb);
}
void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl) {
    *lv = has_v && v->set_levels ? v->base_level : 0;
    *l0 = has_v && v->set_layers ? v->min_layer : 0;
    if (!vka_img_lv(im, lv)) { *lv = im->levels; *nl = 0; return; }   // a level the image leaves out (a sparse texture's unmapped levels)
    uint32_t all = vka_img_slices(im, *lv);
    *nl = has_v && v->set_layers && v->nlayers ? v->nlayers : all - (*l0 < all ? *l0 : 0);
    if (*l0 + *nl > all) *nl = *l0 < all ? all - *l0 : 0;
}
// Whether a draw's scissor fits inside a narrowed renderArea (R.area_cut): a draw outside it ends the pass so the next one opens over its own area
static p_set_rt g_miss_rt;
static int g_miss_n;   // draws that did not fit a narrowed area, over the same targets: from the 2nd, those targets keep the full area for the rest of the submission (each of the ink map's ~600 occlusion queries has its own scissor, so narrowing again would end the pass for every one); a miss on another 16M-pixel target replaces the record
void rp_miss_reset(void) { g_miss_n = 0; }   // a new submission starts the count again (a later pass on those targets may narrow once more)
static int rp_area_fits(const p_scissor *sc, int has_sc, const vka_dstate *d, const p_set_rt *rt, int has_rt) {
    if (!R.area_cut || d->rast_discard) return 1;
    if (!has_sc || d->vp_many) return 0;
    int64_t x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
    if (x1 > R.full_w) x1 = R.full_w; if (y1 > R.full_h) y1 = R.full_h;
    if (x1 <= (int64_t)R.area.extent.width && y1 <= (int64_t)R.area.extent.height) return 1;
    if (rt && has_rt) { if (g_miss_n && rt_same(rt, 1, &g_miss_rt, 1)) g_miss_n++; else { g_miss_rt = *rt; g_miss_n = 1; } }
    return 0;
}
// Whether the pass's draws may be skipped while their pipeline is made in the background (DM_VK_PSO_ASYNC, vka_pso.c vka_pso_redrawn): only when the game drew every one of
// its targets in one of the two frames before (each frame's targets, and those it draws every other frame). A target it draws once and keeps (Unreal Engine 5's colour
// grading table, a 32x32x32 volume CombineLUTs fills when the post-process settings change) lost that draw for good: the tonemapper read zeros and Orbitals' menus were
// black. Such a pass waits for its pipeline, as without DM_VK_PSO_ASYNC. Called after each attachment's vka_img_written: wr_prev is the frame of its write before this one
static void pass_redrawn(vka_img *const *im, int n) {
    uint64_t vka_frame(void);
    uint64_t f = vka_frame(); int ok = 1;
    vka_pso_kept_im = NULL;
    for (int i = 0; i < n && ok; i++) if (!(ok = im[i] && im[i]->wr_prev && f - im[i]->wr_prev <= 2)) vka_pso_kept_im = im[i];
    vka_pso_redrawn = ok;
}
// A tile store from an unwritten slot can overwrite a draw to the same view.
// Keep the original locations of all possible writers. A group with no writer
// keeps one attachment for clears. Each group takes at least two of eight slots.
static unsigned rp_detached(const vka_dstate *d, const vka_shader *fs) {
    unsigned drop = 0;
    for (int g = 0; g < R.nrepeated; g++) {
        unsigned group = R.repeated[g], writers = 0;
        // With dual-source blending, output 1 can feed slot 0. Keep that pair intact.
        if ((group & 3) && V.dual_src && (d->color.blend_en & 1) && uses_src1(&d->blend[0])) continue;
        if (fs && !d->rast_discard) for (unsigned m = group & fs->e->fout_mask; m; m &= m - 1) {
            unsigned i = __builtin_ctz(m);
            unsigned mask = (d->chmask.mask >> (4 * i)) & fs->fcomp[i] & 0xf;
            if (!R.ckind[i] && (d->color.blend_en & (1u << i))) mask &= adv_mask(&d->blend[i]);
            if (mask) writers |= 1u << i;
        }
        drop |= writers ? group & ~writers : group & (group - 1);
    }
    return drop;
}
static int rp_clear_slot(int ci) {
    if (ci >= 0 && ci < 8 && (R.detached & (1u << ci)))
        for (int g = 0; g < R.nrepeated; g++) if (R.repeated[g] & (1u << ci))
            return __builtin_ctz(R.repeated[g] & ~R.detached);
    return ci;
}
// DM_VK_RATE_LOG=<n>: what a game's shading rate images hold (coarse_told only says that one is bound). At the first pass of every 30th frame that has one, its texels are copied out,
// and six frames later a line gives the share of the target each palette entry covers and how many pixel shader runs the console saves there. Decides whether drawing by the image is worth it
static void rate_log(const vka_dstate *d, const p_set_rt *rt, int has_rt) {
    enum { MAX = 1 << 16, EVERY = 30, LATER = 6 };
    static struct { VkBuffer b; VkDeviceMemory m; const uint8_t *p; uint64_t frame; uint32_t w, h, tw, th; p_rate_palette pal; int busy, bad; } G; static int lines;
    if (lines >= VKA_ENV("DM_VK_RATE_LOG", 0) || G.bad) return;
    uint64_t f = vka_frame();
    if (G.busy) {
        if (f < G.frame + LATER) return;
        static const uint8_t runs[16] = {[6] = 1, [7] = 1, [8] = 2, [9] = 3, [10] = 3, [11] = 4};   // log2 of the pixels a run covers
        uint32_t n[16] = {0}, w = (G.tw + 15) / 16, h = (G.th + 15) / 16; if (w > G.w) w = G.w; if (h > G.h) h = G.h;
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) n[G.p[y * G.w + x] & 15]++;
        char b[300]; size_t at = 0; double left = 0, all = (double)w * h; b[0] = 0;
        for (int i = 0; i < 16; i++) if (n[i] && at < sizeof b) {
            unsigned r = G.pal.rate[i >> 3] >> 4 * (i & 7) & 15; left += n[i] / (double)(1u << runs[r]);
            at += (size_t)snprintf(b + at, sizeof b - at, " %d (rate %u) %.1f%%", i, r, 100 * n[i] / all);
        }
        VLOG("shading rate image %ux%u at frame %llu, %ux%u target: the console saves %.1f%% of the pixel shader runs; entries:%s", G.w, G.h, (unsigned long long)G.frame, G.tw, G.th, 100 * (1 - left / all), b);
        lines++; G.busy = 0; return;
    }
    if (!d->shading.tex || !d->shading.image || !d->shading.pal.on || d->shading.mode != 1 || !has_rt || !rt->color[0] || f < G.frame + EVERY) return;
    vka_img *im = vka_tex_get(d->shading.tex, g_draw_cb);
    if (!im || !im->inited || im->samples != 1 || im->f.vk != VK_FORMAT_R8_UINT || (uint64_t)im->w * im->h > MAX) { VRED_ONCE("shading rate image: not one that can be read here (format %d, %ux%u)", im ? im->f.vk : 0, im ? im->w : 0, im ? im->h : 0); return; }
    if (!G.b) {
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = MAX, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT}; VkMemoryRequirements mr; void *p; G.bad = 1;
        if (vk.vkCreateBuffer(V.dev, &bi, NULL, &G.b)) return;
        vk.vkGetBufferMemoryRequirements(V.dev, G.b, &mr);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        if (ai.memoryTypeIndex == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &G.m) || vk.vkBindBufferMemory(V.dev, G.b, G.m, 0) || vk.vkMapMemory(V.dev, G.m, 0, VK_WHOLE_SIZE, 0, &p)) return;
        G.p = p; G.bad = 0;
    }
    vka_barrier(g_draw_cb);
    VkBufferImageCopy r = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {im->w, im->h, 1}};
    vk.vkCmdCopyImageToBuffer(g_draw_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, G.b, 1, &r);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(g_draw_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    G.w = im->w; G.h = im->h; G.tw = (uint32_t)rt->color[0]->d.width; G.th = (uint32_t)rt->color[0]->d.height; G.pal = d->shading.pal; G.frame = f; G.busy = 1;
}
int rp_begin(const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const vka_dstate *d, int capture, vka_shader *const sh[VKA_NSTAGE]) {
    if (R.on) {
        if ((!g_pass_keep || (rt_same(rt, has_rt, &R.rt, R.has_rt) && rp_area_fits(sc, has_sc, d, rt, has_rt))) &&
            (!R.nrepeated || R.detached == rp_detached(d, sh[1]))) return 1;
        vka_rp_end();
    }
    if (vka_ind_split()) { void vka_part_split(void); vka_part_split(); }   // DM_VK_IND_PEEK=4: the work before this pass in a part of its own (ind_peek)
    if (d->shading.tex) rate_log(d, rt, has_rt);
    if (PC.n && !rt_same(rt, has_rt, &PC.rt, 1)) pc_flush();                             // clears of other targets: done before
    VkRenderingAttachmentInfo ca[8], da = {0}, sa; uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = UINT32_MAX, samples = 0;
    vka_img *fb_im[9]; uint32_t fb_lv[9]; int nfb = 0;   // the attachments' images and levels (vka_tex_feedback)
    vka_img **s_im = R.target; uint32_t s_lv[9] = {0}, s_nl[9] = {0};   // per colour slot and the depth / stencil target (8): for a classic pass's framebuffer
    memset(&R, 0, sizeof R);
    if (has_rt) R.rt = *rt; R.has_rt = has_rt;
    int n = has_rt ? (rt->n < 8 ? rt->n : 8) : 0;
    for (int i = 0; i < n; i++) {   // targets drawn through another format: all remade before any slot's view is made (two slots can share an image)
        vka_fmt f; vka_img *im;
        if (rt->color[i] && rt->has_cview[i] && rt->cview[i].set_format && vka_fmt_of(rt->cview[i].format, &f) && f.kind < 3 && (im = vka_tex_get(rt->color[i], g_draw_cb)) && (im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) vka_img_view_format(im, f.view, g_draw_cb);
    }
    for (int i = 0; i < n; i++) {
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        R.cf[i] = VK_FORMAT_UNDEFINED;
        const tex_t *t = rt->color[i]; if (!t) continue;
        vka_img *im = vka_tex_get(t, g_draw_cb); vka_fmt f;
        if (!im || !vka_fmt_of(rt->has_cview[i] && rt->cview[i].set_format ? rt->cview[i].format : t->d.format, &f)) continue;
        if (!(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || f.kind >= 3) {
            uint32_t bw, bh, bnl; vka_img *sh = NULL; VkImageView bv = f.kind < 3 ? bcrt_attach(rt, i, im, &f, &bw, &bh, &bnl, &sh) : VK_NULL_HANDLE;
            if (bv) {   // a block-compressed texture drawn into through an uncompressed view: its shadow (bcrt_attach)
                ca[i].imageView = bv; R.cf[i] = f.view; R.ckind[i] = f.kind; samples = 1; fb_im[nfb] = sh; fb_lv[nfb++] = 0; s_im[i] = sh; s_lv[i] = 0; s_nl[i] = bnl;
                R.cnl[i] = bnl; R.cext[i] = (VkExtent2D){bw, bh};
                if (bw < w) w = bw; if (bh < h) h = bh; if (bnl < layers) layers = bnl;
                rt_peek("compressed colour", i, t, im, R.bc[R.nbc - 1].lv, R.bc[R.nbc - 1].l0, bnl);
                continue;
            }
            VRED_ONCE("colour target %d (format %#x) cannot be a Vulkan colour attachment: not drawn into", i, t->d.format); rt_peek("refused colour", i, t, im, 0, 0, 0); continue; }
        if (im->depth > 1 && !(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) continue;   // its slices are drawn into through 2D-array views (img_create)
        uint32_t lv, l0, nl; rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
        if (lv >= im->levels || !nl) continue;
        if (samples && im->samples != samples) { VRED_ONCE("colour targets of different sample counts"); continue; }
        vka_tex_own(im, g_draw_cb);   // (a zero-shared image gets memory of its own before it is drawn into: no pass is open here)
        VkImageView v = vka_view(im, f.view, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, l0, nl, NULL);
        if (!v) continue;
        ca[i].imageView = v; R.cf[i] = f.view; R.ckind[i] = f.kind; samples = im->samples; fb_im[nfb] = im; fb_lv[nfb++] = lv; s_im[i] = im; s_lv[i] = lv; s_nl[i] = nl;
        R.cim[R.nci] = im; R.clv[R.nci] = lv; R.cl0[R.nci++] = l0;
        if (im->block_writer) {
            R.block_mask |= 1u << i;
            block_rt[i].im = vka_tex_ref(im); block_rt[i].lv = lv; block_rt[i].l0 = l0; block_rt[i].n = 0;
        }
        if (!im->block_wrote && im->pool && im->f.bw == 1 && (im->f.bpb == 8 || im->f.bpb == 16) && !vka_nvn2()) { R.block_new |= 1u << i; block_rt[i].im = im; }
        rt_peek("colour", i, t, im, lv, l0, nl);
        uint32_t lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1;
        R.cnl[i] = nl; R.cext[i] = (VkExtent2D){lw, lh};
        if (lw < w) w = lw; if (lh < h) h = lh; if (nl < layers) layers = nl;
        if (im->mip_pgen && t->serial > im->serial && t->serial > im->mip_serial) vka_mip_target(im, t, g_draw_cb);
        vka_img_written(im, VKA_SUP_BIND);
        if (!im->gpu_first || (im->mip_pgen && im->gpu_last != vka_rp_fence())) R.undrawn |= 1u << i;
    }
    R.ncolor = (uint32_t)n;
    unsigned grouped = 0;
    for (int i = 0; i < n; i++) if (ca[i].imageView) {
        R.amask |= 1u << i;
        if (R.ckind[i] == 1) R.umask |= 1u << i;
        if (grouped & (1u << i)) continue;
        unsigned group = 1u << i;
        for (int j = i + 1; j < n; j++) if (ca[j].imageView == ca[i].imageView) group |= 1u << j;
        if (group != (1u << i)) R.repeated[R.nrepeated++] = group;
        grouped |= group;
    }
    if (R.nrepeated) {
        R.detached = rp_detached(d, sh[1]);
        for (unsigned m = R.detached; m; m &= m - 1) {
            unsigned i = __builtin_ctz(m);
            ca[i].imageView = VK_NULL_HANDLE;
            R.cf[i] = VK_FORMAT_UNDEFINED;
        }
    }
    VkRenderingAttachmentInfo *dp = NULL, *sp = NULL; uint32_t z_l0 = 0;
    if (has_rt && rt->depth) {
        vka_img *im = vka_tex_get(rt->depth, g_draw_cb);
        if (im && im->f.kind >= 3 && (im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) && (!samples || im->samples == samples)) {
            uint32_t lv, l0, nl; rt_range(im, &rt->dview, rt->has_dview, &lv, &l0, &nl);
            if (lv < im->levels && nl) vka_tex_own(im, g_draw_cb);
            VkImageView v = lv < im->levels && nl ? vka_view(im, im->f.vk, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l0, nl, NULL) : VK_NULL_HANDLE;
            if (v) {
                da = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
                if (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { dp = &da; R.df = im->f.vk; }
                if (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) { sp = &da; R.sf = im->f.vk; }
                samples = im->samples; fb_im[nfb] = im; fb_lv[nfb++] = lv; s_im[8] = im; s_lv[8] = lv; s_nl[8] = nl; z_l0 = l0;
                uint32_t lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1;
                R.dnl = nl; R.dext = (VkExtent2D){lw, lh};
                R.half = im->half && nfb == 1;
                if (im->half && nfb > 1) VRED_ONCE("a half-size shadow map (serial %llu) drawn together with a colour target: part of it is left out", (unsigned long long)im->serial);
                rt_peek("depth", 0, rt->depth, im, lv, l0, nl);
                if (lw < w) w = lw; if (lh < h) h = lh; if (nl < layers) layers = nl;
                vka_img_written(im, VKA_SUP_BIND);
                if (!im->gpu_first || (im->mip_pgen && im->gpu_last != vka_rp_fence())) R.undrawn |= 1u << 8;
            }
        } else if (im) VRED_ONCE("depth target (format %#x) cannot be a Vulkan depth attachment: drawn without depth", rt->depth->d.format);
    }
    pass_redrawn(fb_im, nfb);
    if (capture) {
        w = h = layers = 1;
        if (vka_tf_geometry_active()) vka_pso_redrawn = 0;  // the saved draw needs these records even on a pipeline miss
    }
    else if (w == UINT32_MAX) {   // no attachment at all (rasterizer discard, or targets Vulkan cannot take): the viewport's size, for side effects
        if (!d->vp_mask) { VRED_ONCE("a draw with no render target and no viewport: skipped"); return 0; }
        // A sparse texture's unmapped level is no target here and drops what the console draws into it: a pass of the viewport's size (6144x6144 for a virtual shadow map)
        // would shade every pixel for nothing (DM_VK_IDLE_SKIP)
        if (VKA_ENV("DM_VK_IDLE_SKIP", 1) && draw_idle(sh, d)) {
            static int told; if (!told++) VLOG("a draw with no target and no other effect: left out (DM_VK_IDLE_SKIP), %gx%g", fabsf(d->vp[0][2]), fabsf(d->vp[0][3]));
            return -1;
        }
        w = (uint32_t)fabsf(d->vp[0][2]); h = (uint32_t)fabsf(d->vp[0][3]); if (!w) w = 1; if (!h) h = 1; layers = 1;
    }
    R.full_w = w; R.full_h = h; R.area_cut = 0;
    uint32_t aw = w, ah = h;
    // Passes on very large targets (>= 16M pixels: Splatoon Raiders' 6400x6400 ink map) that load the attachments (no pending clears) and draw inside a scissor covering at most
    // half the target area bound their renderArea to the scissor's far corner (DM_VK_RP_AREA, default 1); a later draw or clear outside that area ends the pass
    if (VKA_ENV("DM_VK_RP_AREA", 1) && !R.half && (uint64_t)w * h >= (16ull << 20) && !(g_miss_n >= 2 && has_rt && rt_same(rt, 1, &g_miss_rt, 1)) && !PC.n && has_sc && !d->rast_discard && !d->vp_many) {
        int64_t x0 = sc->x < 0 ? 0 : sc->x, y0 = sc->y < 0 ? 0 : sc->y, x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
        if (x1 > w) x1 = w; if (y1 > h) y1 = h;
        if (x1 > x0 && y1 > y0 && (uint64_t)x1 * y1 * 2 <= (uint64_t)w * h && ((uint32_t)x1 < w || (uint32_t)y1 < h)) {
            aw = (uint32_t)x1; ah = (uint32_t)y1; R.area_cut = 1;
        }
    }
    R.area = (VkRect2D){{0, 0}, {aw, ah}}; R.layers = layers; R.samples = samples ? samples : 1;
    // The pending clears of these targets (PC): loadOp CLEAR when one covers its attachment and the attachment is the render area, else vkCmdClearAttachments once the pass
    // begins when the rectangle is inside the render area and the attachment has the pass's layers, else outside before it begins
    int nlate = 0; vka_pclear *late[NPC];
    sa = da;
    for (int k = 0; k < PC.n; k++) {
        vka_pclear *c = &PC.c[k]; int ci = rp_clear_slot(c->ci);
        c->ci = ci;
        int att = ci >= 0 ? ci < n && ca[ci].imageView && R.cnl[ci] == layers && R.cnl[ci] == c->nl
                          : R.dnl == layers && R.dnl == c->nl && (!(c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) || dp) && (!(c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) || sp);
        VkExtent2D e = ci >= 0 ? (ci < 8 ? R.cext[ci] : (VkExtent2D){0, 0}) : R.dext;
        int whole = att && !c->rc.offset.x && !c->rc.offset.y && c->rc.extent.width == w && c->rc.extent.height == h && e.width == w && e.height == h;
        int inarea = att && (uint32_t)c->rc.offset.x + c->rc.extent.width <= w && (uint32_t)c->rc.offset.y + c->rc.extent.height <= h;
        if (inarea && ci >= 0 && (R.block_mask & (1u << ci))) block_dirty(ci, c->rc);
        if (inarea && ci >= 0) block_mark(ci);
        if (whole && !nlate) {   // (after a late one it would come first: late too)
            if (ci >= 0) { ca[ci].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ca[ci].clearValue = c->in; }
            else { if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue.depthStencil.depth = c->in.depthStencil.depth; }
                   if (c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue.depthStencil.stencil = c->in.depthStencil.stencil; } }
        } else if (inarea) late[nlate++] = c;
        else vka_clear_outside(c);
    }
    // Turnip draws a light pass straight to memory and clears its attachments with the 2D engine first, which costs more than the draws on a large shadow map.
    // A pass over one depth layer alone, with fewer than ZCLEAR_MAX_DRAWS draws the last time, takes its clear as a draw instead (DM_VK_ZCLEAR_DRAW, the default on
    // Turnip). A wrong guess only costs time.
    // 2: every such pass, for picture checks
    VkClearAttachment zclear = {0};
    int zmode = VKA_ENV("DM_VK_ZCLEAR_DRAW", V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
    R.zdraws = 0; R.zlayer = dp && !sp && nfb == 1 && layers == 1 && R.dnl == 1 && (uint64_t)w * h >= ZCLEAR_MIN_PIXELS && zmode > 0 ? 1u << (z_l0 & 31) : 0;
    if (R.zlayer && ((s_im[8]->zfew & R.zlayer) || zmode == 2) && da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && !vka_classic_rp()) {
        zclear = (VkClearAttachment){VK_IMAGE_ASPECT_DEPTH_BIT, 0, da.clearValue}; da.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        static int told; if (!told++) VLOG("a depth pass of few draws cleared by a draw (DM_VK_ZCLEAR_DRAW), %ux%u", w, h);
    }
    if (sp) sp = &sa;
    if ((dp || sp) && VKA_ENV("DM_VK_LRZ_TOUCH", 0)) vka_lrz_touch(g_draw_cb, s_im[8], dp && da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);   // Adreno LRZ (vka_tex.c), outside the pass
    #undef INAREA
    #undef WHOLE
    vka_tex_feedback(fb_im, fb_lv, nfb);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = R.area, .layerCount = layers, .colorAttachmentCount = (uint32_t)n, .pColorAttachments = ca,
                          .pDepthAttachment = dp, .pStencilAttachment = sp};
    if (vka_gp_active) {   // DM_VK_GPUPROF: what the pass is, for the step it ends
        char b[96]; size_t bn = (size_t)snprintf(b, sizeof b, "%ux%ux%u", w, h, layers);
        for (int i = 0; i < n && bn < sizeof b; i++) if (ca[i].imageView) bn += (size_t)snprintf(b + bn, sizeof b - bn, " c%d:%d%s", i, R.cf[i], ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : "");
        if (dp || sp) snprintf(b + bn, bn < sizeof b ? sizeof b - bn : 0, " d:%d%s", R.df ? R.df : R.sf, zclear.aspectMask ? "Cd" : (dp ? dp : sp)->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : "");   // Cd: cleared by a draw
        vka_gp_pass(b);
    }
    R.classic = 0;
    if (vka_classic_rp()) {   // DM_VK_CLASSIC_RP: the same pass as a VkRenderPass with an imageless framebuffer
        rpkey k; memset(&k, 0, sizeof k); fbkey fk; memset(&fk, 0, sizeof fk);
        VkImageView views[9]; VkClearValue cv[9]; uint32_t na = 0;
        k.n = (uint32_t)n; k.samples = R.samples;
        for (int i = 0; i < n; i++) {
            if (!ca[i].imageView) { k.cf[i] = VK_FORMAT_UNDEFINED; continue; }
            k.cf[i] = R.cf[i]; if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << i;
            fk.a[na] = fb_att(s_im[i], s_lv[i], s_nl[i], R.cf[i]); views[na] = ca[i].imageView; cv[na++] = ca[i].clearValue;
        }
        if (dp || sp) {
            k.ds = R.df ? R.df : R.sf; k.d = dp != NULL; k.s = sp != NULL;
            if (dp && dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << 8; if (sp && sp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << 9;
            fk.a[na] = fb_att(s_im[8], s_lv[8], s_nl[8], k.ds); views[na] = da.imageView;
            cv[na].depthStencil.depth = da.clearValue.depthStencil.depth; cv[na++].depthStencil.stencil = sa.clearValue.depthStencil.stencil;
        }
        VkRenderPass rp = rp_obtain(&k, VKRL_PASS);
        fk.rp = rp; fk.w = w; fk.h = h; fk.layers = layers; fk.na = na;
        VkFramebuffer fb = rp ? fb_obtain(&fk) : VK_NULL_HANDLE;   // (none only when the driver refused one: the pass falls back to dynamic rendering, logged red)
        if (fb) {
            VkRenderPassAttachmentBeginInfo ab = {VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO, NULL, na, views};
            VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .pNext = na ? &ab : NULL, .renderPass = rp, .framebuffer = fb, .renderArea = R.area, .clearValueCount = na, .pClearValues = cv};
            vk.vkCmdBeginRenderPass(g_draw_cb, &rb, VK_SUBPASS_CONTENTS_INLINE); R.classic = 1;
        }
    }
    if (dp) {   // DM_VK_XP_TS bit 4, narrowed by DM_VK_XP_TS_SEL (experiment): 1 only when the depth image differs from the last depth pass's, 2 only with a depth clear
                // at the begin, 4 only after a depth pass of at least 8192 pixels a side (each set bit must hold)
        static const vka_img *last; static uint32_t lastw; int sel = VKA_ENV("DM_VK_XP_TS_SEL", 0); const vka_img *cur = s_im[8];
        if ((!(sel & 1) || cur != last) && (!(sel & 2) || dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) && (!(sel & 4) || lastw >= 8192)) vka_xp_ts(g_draw_cb, 4);
        last = cur; lastw = w;
    }
    if (!R.classic) vk.vkCmdBeginRendering(g_draw_cb, &ri);
    R.on = 1; vka_n_rp++; rpd_begin(w, h, layers, (uint32_t)n); if (g_dyn_filter == 2) vka_dyn_invalidate();   // DM_VK_DYN_FILTER=2: the dynamic state set again at each pass (bisect)
    if (dp && n && w > h && layers == 1) { long px = (long)w * h; if (px > atomic_load_explicit(&vka_scene_px, memory_order_relaxed)) atomic_store_explicit(&vka_scene_px, px, memory_order_relaxed); }   // (wider than high: no shadow map)
    g_zdir = 0;
    if (dp) { g_zs.npb++; if (dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) g_zs.nlc++; for (int k = 0; k < nlate; k++) if (late[k]->asp & VK_IMAGE_ASPECT_DEPTH_BIT) g_zs.ncl++; }
    if (vka_grid_enabled && has_rt) for (int i = 0; i < n; i++) {
        vka_img *im = s_im[i];
        if (!im) continue;
        vka_img *root = im->par ? im->par : im;
        if (!vka_grid_match(root) || (root->d.format!=0xd)) continue;
        R.grid_slots |= 1u << i;
        char ctx[160];
        if (!vka_grid_paint_context(ctx, sizeof ctx, 0)) continue;
        const view_t *view = rt->has_cview[i] ? &rt->cview[i] : NULL;
        VLOG("%s op=begin pass=%llu c=%d tex=%llu id=%llu mem=%p fmt=%#x w=%u lv=%u layer=%u+%u load=%d prev=%llu redrawn=%d",
             ctx, (unsigned long long)vka_n_rp, i, (unsigned long long)rt->color[i]->serial,
             (unsigned long long)root->serial, (void *)root->mem, root->d.format, root->d.width, s_lv[i],
             (unsigned)(view && view->set_layers ? view->min_layer : 0), s_nl[i], (int)ca[i].loadOp,
             (unsigned long long)im->wr_prev, vka_pso_redrawn);
    }
    g_rtl_pass = rtl_size(w, h); g_rtl_d = 0;
    if (g_rtl_pass && rtl_room()) {   // DM_VK_RT_LOG: the pass's targets
        char b[600]; size_t bn = 0;
        for (int i = 0; i < n && bn < sizeof b; i++) if (ca[i].imageView) {
            const VkClearColorValue *c = &ca[i].clearValue.color;
            bn += (size_t)snprintf(b + bn, sizeof b - bn, " c%d serial %llu VkFormat %d %s", i, has_rt && rt->color[i] ? (unsigned long long)rt->color[i]->serial : 0ull, R.cf[i],
                                   ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD");
            if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && bn < sizeof b) bn += (size_t)snprintf(b + bn, sizeof b - bn, " (%g %g %g %g / %08x %08x %08x %08x)", c->float32[0], c->float32[1], c->float32[2], c->float32[3],
                                                                                          c->uint32[0], c->uint32[1], c->uint32[2], c->uint32[3]);
        }
        if (dp && bn < sizeof b) bn += (size_t)snprintf(b + bn, sizeof b - bn, " depth serial %llu VkFormat %d %s %g", rt->depth ? (unsigned long long)rt->depth->serial : 0ull, R.df,
                                                      dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", dp->clearValue.depthStencil.depth);
        if (sp && bn < sizeof b) snprintf(b + bn, sizeof b - bn, " stencil %s %u", sp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", sp->clearValue.depthStencil.stencil);
        uint64_t vka_frame(void);
        VLOG("rt log pass %llu begin: frame %llu %ux%ux%u, %d late clears:%s", (unsigned long long)vka_n_rp + 1, (unsigned long long)vka_frame(), w, h, layers, nlate, b);
    }
    { static int zl = -1, zmin; if (zl < 0) { zl = VKA_ENV("DM_VK_ZLOG", 0); zmin = VKA_ENV("DM_VK_ZLOG_MIN", 4096); }
      g_zlog_pass = zl && dp && w >= (uint32_t)zmin && h >= (uint32_t)zmin;
      if (g_zlog_pass && zlog_room()) VLOG("zlog pass %llu begin %ux%ux%u depth serial %llu VkFormat %d %s, %d late clears, %d colour targets, stencil %d, %s", (unsigned long long)vka_n_rp, w, h, layers,
                                           (unsigned long long)rt->depth->serial, R.df, dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", nlate, n, sp != NULL, R.classic ? "render pass" : "dynamic rendering"); }
    if (zclear.aspectMask) { VkClearRect cr = {R.area, 0, 1}; vk.vkCmdClearAttachments(g_draw_cb, 1, &zclear, 1, &cr); }   // before the smaller ones, as the loadOp was
    for (int k = 0; k < nlate; k++) { VkClearAttachment c = {late[k]->asp, late[k]->ci >= 0 ? (uint32_t)late[k]->ci : 0, late[k]->in}; VkClearRect cr = {late[k]->rc, 0, layers}; vk.vkCmdClearAttachments(g_draw_cb, 1, &c, 1, &cr); }
    PC.n = 0;
    return 1;
}
int vka_pass_keep(void) { return g_pass_keep; }
void vka_rp_set_rt(const p_set_rt *rt) { if (R.on && rt && rt_same(rt, 1, &R.rt, R.has_rt)) R.rt_cont = 1; }
// A game barrier (nvnCommandBufferBarrier) with a draw pass open. NVN orders the work before it against the work after it (ORDER_PRIMITIVES / ORDER_FRAGMENTS, the cache
// invalidations); the replay used to end the pass there and record a full barrier, so every barrier between draws into the same targets cost a pass end, a store and a
// load of every attachment on a tiler (the next draw reopens it with LOAD). Inside a pass Vulkan already keeps the attachment writes of draws in rasterization order, so
// what a barrier between two draws of one pass can order is: memory the earlier draws wrote with shader stores (the pass then ends at once
// ), and an attachment of the pass that a later draw samples (a feedback read: the pass ends before that draw, bar_hazard). Everything
// else the draws read was written before the pass began, behind the barrier that ended what wrote it. DM_VK_BAR_KEEP=1 takes such barriers inside the pass (live;
// default 0 until phone-checked); the counts are in the replay statistics line either way
int vka_rp_game_barrier(uint32_t bits) {
    (void)bits;
    if (!R.on) return 0;
    g_bar_in++;
    if (R.swrite || R.block_mask || !VKA_ENV("DM_VK_BAR_KEEP", 1)) return 0;
    R.bar_pending = 1; g_bar_kept++;
    if (R.df) g_zs.nbk++;
    if (g_zlog_pass && zlog_room()) VLOG("zlog game barrier %#x kept inside pass %llu", bits, (unsigned long long)vka_n_rp);
    return 1;
}
void vka_rp_bar_stats(char *b, size_t n, double frames) {
    static uint64_t i0, k0, l0;
    static uint64_t w0[PW_N]; uint64_t w[PW_N], any = 0; for (int i = 0; i < PW_N; i++) { w[i] = g_pw[i] - w0[i]; w0[i] = g_pw[i]; any |= w[i]; }
    if (frames <= 0 || (g_bar_in == i0 && !any)) { if (n) b[0] = 0; i0 = g_bar_in; k0 = g_bar_kept; l0 = g_bar_late; return; }
    snprintf(b, n, "game barriers inside a draw pass per frame: %.1f, %.1f taken inside it (DM_VK_BAR_KEEP), %.1f of those ended it later at a draw sampling its targets or writing memory"
             " (%.1f write, %.1f read the texture pool, %.1f sample a target); depth: %.1f passes ended to sample it, %.1f to write it after sampling, %.1f such writes kept inside (DM_VK_DREAD_KEEP)",
             (g_bar_in - i0) / frames, (g_bar_kept - k0) / frames, (g_bar_late - l0) / frames,
             w[PW_WRITES] / frames, w[PW_POOL] / frames, w[PW_TARGET] / frames, w[PW_DSAMPLE] / frames, w[PW_DWRITE] / frames, w[PW_DKEPT] / frames);
    i0 = g_bar_in; k0 = g_bar_kept; l0 = g_bar_late;
}
int vka_rp_is_open(void) { return R.on; }
int vka_rp_open_for(const p_set_rt *rt, int has_rt) { return R.on && rt_same(rt, has_rt, &R.rt, R.has_rt); }
// The open pass has a depth or stencil attachment; *w, *h: its render area (vka_exec.c chunk_check: a pass ended to split a submission is begun again with LOAD)
int vka_rp_depth(uint32_t *w, uint32_t *h) { if (w) *w = R.area.extent.width; if (h) *h = R.area.extent.height; return R.on && (R.df || R.sf); }
// The draw about to come may start a new part of the submission: no pass is open over its targets and no clear waits for them (an open pass over other targets ends at it anyway)
int vka_rp_split_ok(const p_set_rt *rt, int has_rt) { return R.on ? !rt_same(rt, has_rt, &R.rt, R.has_rt) : PC.n ? has_rt && !rt_same(rt, has_rt, &PC.rt, 1) : 1; }
void vka_draw_cb_switch(VkCommandBuffer cb) { g_draw_cb = cb; vka_dyn_invalidate(); }   // the submission goes on in another command buffer (vka_exec.c chunk): its bound state is gone
// Before a clear of these targets records anything (vka_tex_get may record a first upload): a pass over other targets ends, pending clears of other targets are done
void vka_rp_prep_clear(const p_set_rt *rt, int has_rt) {
    if (R.on) { if (!rt_same(rt, has_rt, &R.rt, R.has_rt)) vka_rp_end(); }
    else if (PC.n && !rt_same(rt, has_rt, &PC.rt, 1)) pc_flush();
}
// A clear of one of the bound targets (colour index ci, or depth / stencil when ci < 0) inside the render pass: an open pass over the same targets takes it as
// vkCmdClearAttachments (rasterization-ordered with its draws), a closed one opens over them with it (loadOp CLEAR). 0 = not here: the caller ends the pass and clears outside.
// rc is in the attachment's level (the scissored part), nl the layers the clear names: they must be the attachment's own, within the render area
int vka_rp_clear(const p_set_rt *rt, int has_rt, const vka_dstate *d, const vka_pclear *c) {
    (void)d;
    if (!g_draw_cb || !has_rt || !draws_on()) return 0;
    if (R.on && !rt_same(rt, has_rt, &R.rt, R.has_rt)) return 0;
    if (!R.on) {
        if (PC.n && (!rt_same(rt, has_rt, &PC.rt, 1) || PC.n == NPC)) pc_flush();
        if (!PC.n) PC.rt = *rt;
        PC.c[PC.n++] = *c;
        return 1;
    }
    int ci = rp_clear_slot(c->ci); uint32_t nl = c->nl; VkRect2D rc = c->rc;
    if (ci >= 0 ? ci >= 8 || !R.cf[ci] || R.cnl[ci] != nl || nl != R.layers : ((c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) && !R.df) || ((c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) && !R.sf) || R.dnl != nl || nl != R.layers) return 0;
    if ((uint32_t)rc.offset.x + rc.extent.width > R.area.extent.width || (uint32_t)rc.offset.y + rc.extent.height > R.area.extent.height) return 0;
    VkClearAttachment ca = {c->asp, ci >= 0 ? (uint32_t)ci : 0, c->in}; VkClearRect cr = {rc, 0, nl};
    vka_oq_pass_end();   // a clear adds no samples on NVN: outside any occlusion query (the next draw begins another)
    vk.vkCmdClearAttachments(g_draw_cb, 1, &ca, 1, &cr);
    if (ci >= 0 && (R.block_mask & (1u << ci))) block_dirty(ci, rc);
    if (ci >= 0) block_mark(ci);
    if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) { g_zs.ncl++; if (g_zlog_pass && zlog_room()) VLOG("zlog depth clear inside pass %llu: %.6f at %d,%d %ux%u", (unsigned long long)vka_n_rp, c->in.depthStencil.depth, rc.offset.x, rc.offset.y, rc.extent.width, rc.extent.height); }
    return 1;
}
#ifdef NX_FSR4_LITE
#endif
uint64_t vka_frame(void);
#endif
