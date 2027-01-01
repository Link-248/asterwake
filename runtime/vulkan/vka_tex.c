// NVN textures as Vulkan images, and the texture / sampler pools as update-after-bind descriptor arrays.
// An image lives in its own device memory, not over the pool: Vulkan's optimal tiling is not the Tegra block-linear layout. A texture the CPU filled (packaged data, WriteTexels,
// a CPU write the dirty tracker saw: mtl_tex_cpu_written) is deswizzled from its pool storage (nvn_tex.c layout, runtime/gpu/nvn_deswizzle.c) into scratch memory and copied in;
// every other texture starts cleared to zero and is GPU content from then on (render targets, copy destinations).
// Images are found by the texture's serial (the game copies texture objects by value). A texture over the same storage and shape as a live one shares its image, so a clear through
// one object and a present through another meet. Every image stays in VK_IMAGE_LAYOUT_GENERAL after its first use: no layout tracking until the draw path needs it
#if defined(__ANDROID__)
#include "vka_tex_parts.h"

__attribute__((weak)) int dm_codec_is_video_mem(const void *mem, uint64_t size, uint32_t *stride) { (void)mem; (void)size; (void)stride; return 0; }
__attribute__((weak)) uint64_t dm_codec_video_gen(const void *mem) { (void)mem; return 0; }
__attribute__((weak)) uint64_t dm_codec_video_epoch(void) { return 1; }    // (no codec: no video pool, ever)
__attribute__((weak)) uint64_t dm_codec_video_writes(void) { return 0; }
__attribute__((weak)) int dm_movie_playing(void) { return 0; }
uint64_t vka_frame(void);
vksm_epochs g_map_epochs;
vksm g_smap = {.epochs = g_map_epochs};   // (under g_tmu) texture serial -> image; the entry's im NULL = a texture that has no image (format refused)
vka_img **g_live;
int g_nlive, g_livecap;
uint64_t g_live_gen;   // g_live_gen: raised when an image joins or leaves g_live (vka_tex_prepare's sorted list)
// Live images (2026-11-10): the list (g_live), each image's place in it and chains by storage address (vka_livemap.h). A new texture looked for an image of its storage and
// shape (vka_tex_get, same_shape) and for a GPU-written image over its storage (gpu_image_over) by walking every live image, and an image that went was looked for in the list
// the same way: Mario Kart World's race starts make 750-1,100 textures in one frame beside 2,600 live images, 2-6 million image reads, in frames where the replay thread
// spent 160-217 ms of its own CPU time (phone, Adreno 840 at a heat-capped 2.2 GHz; the walks' share was not measured: the [longframe] line's "new images" says it now)
#define VKA_LIVE_T vka_img
#include "vka_auto.h"
#include "vka_livemap.h"
static vkl_index g_lvx;   // (under g_tmu)
static void live_add(vka_img *im) { if (vkl_add(&g_live, &g_nlive, &g_livecap, &g_lvx, im)) g_live_gen++; }   // caller holds g_tmu
static void gpr_gone(vka_img *im);
static void live_del(vka_img *im) { gpr_gone(im); if (vkl_del(g_live, &g_nlive, &g_lvx, im)) g_live_gen++; }                // caller holds g_tmu; nothing when im is not live
vka_img *live_first(const uint8_t *mem, int *k) { return vkl_first(g_live, g_nlive, &g_lvx, mem, k); }   // the live images whose storage starts at mem: the first, then live_next
vka_img *live_next(const vka_img *im, const uint8_t *mem, int *k) { return vkl_next(g_live, g_nlive, &g_lvx, im, mem, k); }
// GPU content over storage: the images the GPU draws, by range
#define VKA_GPR_T vka_img
#include "vka_gpuranges.h"
static vka_gpr g_gpr;   // (under g_tmu)
static vksm g_cpuw;   // (under g_tmu) serials the CPU wrote before their image existed (a set: vksm with no images)
pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
uint64_t g_img_bytes;
uint64_t g_atlas_bytes;   // bytes of the images with atlas_bytes (under g_tmu)
// Since start, for the diagnostics (`ctl stats`, the `image cache pressure` line): what the cache made and what it took back. An eviction a scene undoes by asking for the same
// texture again is the cost the whole limit exists to weigh, so both sides are counted
uint64_t g_img_made_n, g_img_made_b, g_img_evict_n, g_img_evict_b;
vktl_load g_img_load;   // working set as of the last limit update
// Uploads and the spare worker run without g_tmu. Publish only the deadline, never the cache state.
static _Atomic uint64_t g_stage_until;
static void img_made(uint64_t bytes) {
    uint64_t before = g_img_made_b;
    g_img_made_n++;
    g_img_made_b += bytes;
    // A whole area can arrive between cache polls. Start the temporary limits at
    // the first batch, leaving load detection and eviction to vktl_load_update.
    if (g_img_load.frame && before - g_img_load.made < STAGE_BYTES && g_img_made_b - g_img_load.made >= STAGE_BYTES)
        atomic_store_explicit(&g_stage_until, UINT64_MAX, memory_order_relaxed);
}
// The images made since the last ctl stats, by storage and shape (diagnostic, printed with the ctl stats: made_log): which images a scene makes again and again. One key is
// one storage address with one shape and format, so a key made more than once is a texture made again (after an eviction, a finalized texture object made again over the
// same storage, or a view change). Ocarina of Time at Lon Lon Ranch makes 1.5-1.7 GiB of images every 10 s, about 20 a frame, most over a storage and shape made before.
// ponytail: a fixed open-addressing table; once 3/4 full until the next ctl stats, new keys are only counted as dropped
enum { MADE_N = 2048, MADE_BITS = 11 };
typedef struct { uint64_t mem, b; uint32_t w, h, ly, lv, fmt, fl, n; } made_ent;
static made_ent g_made[MADE_N];
static int g_made_used, g_made_drop;
static pthread_mutex_t g_made_mu = PTHREAD_MUTEX_INITIALIZER;
static void made_note(uint64_t mem, uint32_t w, uint32_t h, uint32_t ly, uint32_t lv, uint32_t fmt, uint32_t fl, uint64_t bytes) {
    // (the slot from the product's top bits: storage addresses are page-aligned, so the low bits of mem times an odd constant are zero and every key would start in one cluster)
    uint64_t k = (mem ^ ((uint64_t)w << 32 | h) ^ ((uint64_t)fmt << 16) ^ ly ^ ((uint64_t)lv << 8)) * 0x9E3779B97F4A7C15ull;
    pthread_mutex_lock(&g_made_mu);
    for (int i = 0; i < MADE_N; i++) {
        made_ent *e = &g_made[((k >> (64 - MADE_BITS)) + (uint64_t)i) & (MADE_N - 1)];
        if (!e->n) {
            if (g_made_used >= MADE_N * 3 / 4) { g_made_drop++; break; }
            *e = (made_ent){mem, bytes, w, h, ly, lv, fmt, fl, 1}; g_made_used++; break;
        }
        if (e->mem == mem && e->w == w && e->h == h && e->ly == ly && e->lv == lv && e->fmt == fmt) { e->n++; e->b += bytes; break; }
    }
    pthread_mutex_unlock(&g_made_mu);
}
static void made_log(void) {
    pthread_mutex_lock(&g_made_mu);
    enum { TOPM = 12 }; made_ent top[TOPM]; int nt = 0;
    uint64_t all_n = 0, all_b = 0, rep_k = 0, rep_n = 0, rep_b = 0;
    for (int i = 0; i < MADE_N; i++) {
        const made_ent *e = &g_made[i];
        if (!e->n) continue;
        all_n += e->n; all_b += e->b;
        if (e->n > 1) { rep_k++; rep_n += e->n; rep_b += e->b; }
        int j = nt < TOPM ? nt++ : TOPM;
        if (j == TOPM) { if (e->b <= top[TOPM - 1].b) continue; j = TOPM - 1; }
        while (j > 0 && top[j - 1].b < e->b) { top[j] = top[j - 1]; j--; }
        top[j] = *e;
    }
    VLOG("ctl: images made since the last stats: %llu (%.0f MiB) over %d storage+shape keys%s; made more than once: %llu keys, %llu images (%.0f MiB)",
         (unsigned long long)all_n, all_b / 1048576.0, g_made_used, g_made_drop ? " (table full: some not counted)" : "", (unsigned long long)rep_k, (unsigned long long)rep_n, rep_b / 1048576.0);
    for (int i = 0; i < nt; i++)
        VLOG("ctl: made %d: %ux%u layers %u levels %u format %#x flags %#x storage %#llx: %u times, %.1f MiB", i + 1, top[i].w, top[i].h, top[i].ly, top[i].lv, top[i].fmt, top[i].fl,
             (unsigned long long)top[i].mem, top[i].n, top[i].b / 1048576.0);
    memset(g_made, 0, sizeof g_made); g_made_used = 0; g_made_drop = 0;
    pthread_mutex_unlock(&g_made_mu);
}
static vksoft_set g_soft_hard;
static unsigned g_soft_arrays;   // live images with soft_array (under g_tmu)
uint64_t g_soft_n, g_soft_bytes, g_soft_made, g_soft_whole;   // (under g_tmu) soft textures ("Soft textures" below): live, the storage bytes left out, made, made whole
#define BIG_AHEAD_MIN (64ull << 20)   // the textures whose memory is got ahead (big_ahead_ask)
static int g_ahead_probe;   // (under g_tmu) img_create_ makes no image: it notes the memory the image will need (big_ahead_probe)
int g_imkind;   // (under g_tmu) the image img_create_ makes holds the GPU's own content (ST_ZERO, or a remade GPU-written one): vka_imgmem.c "Two block lists"
VkResult vka_imem_bind_kind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, int kind, vka_imem *m);   // (vka_imgmem.c)
static int g_zwant;   // (under g_tmu) img_create_ may make a zero-shared image: vka_tex_get's new image whose content is ST_ZERO ("Zero-shared images" below)

// The images' memory for the stats line: all of it, and the part whose content the GPU wrote (render targets, copy and storage destinations); the rest was filled from the
// texture's storage in guest memory, which stays in its memory pool, so those bytes are held twice
uint64_t vka_tex_mem_nolock(int *n) { if (n) *n = g_nlive; return g_img_bytes + vka_imem_zbytes_nolock(); }   // (zero-shared allocations counted once each)
uint64_t vka_tex_mem(int *n, uint64_t *gpu_written) {
    pthread_mutex_lock(&g_tmu); uint64_t all = g_img_bytes + vka_imem_zbytes(), gw = 0;
    for (int i = 0; i < g_nlive; i++) if (g_live[i]->gpu_owned) gw += g_live[i]->bytes;
    if (n) *n = g_nlive; if (gpu_written) *gpu_written = gw;
    pthread_mutex_unlock(&g_tmu); return all;
}
// The images' bytes by where their content came from, and the part whose memory requirements would let it live on its texture's storage in the pool (the memory type the
// pools use, a size within the storage, the storage's offset aligned as the image needs): what binding images onto pool memory could give back. Only measured: an image over
// its storage would overwrite the guest's block-linear bytes with the driver's layout, so a texture the CPU rewrites in part (streamed mip levels) would re-upload garbage;
// only content no CPU write follows is a candidate (docs/reference/rendering.md "Images filled from pool storage hold texture bytes twice on the Vulkan replay")
void vka_tex_alias_stats(char *b, size_t n) {
    uint64_t by[3][2] = {{0}}, gw = 0; int cnt[3] = {0};
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nlive; i++) { const vka_img *im = g_live[i]; if (im->gpu_owned) { gw += im->bytes; continue; }
        int m = im->mode < 3 ? im->mode : 0; by[m][0] += im->bytes; cnt[m]++; if (im->pool_fit) by[m][1] += im->bytes; }
    pthread_mutex_unlock(&g_tmu);
    snprintf(b, n, "images not GPU-written: cleared %.0f MB (%d, %.0f MB would fit their storage), filled once %.0f MB (%d, %.0f MB fit), tracked %.0f MB (%d, %.0f MB fit); GPU-written %.0f MB",
             by[0][0] / 1e6, cnt[0], by[0][1] / 1e6, by[1][0] / 1e6, cnt[1], by[1][1] / 1e6, by[2][0] / 1e6, cnt[2], by[2][1] / 1e6, gw / 1e6);
}
_Atomic uint32_t g_tgen, *g_tver, *g_sver;   // the recording thread's view memo: see unref_locked
// The whole view memo expires (g_tgen). Every texture of the scene is then looked up again at its next draw, 1 to 2 us each on the recording thread. DM_VK_TEX_SCOPED (live, default 1):
// a mapping that goes or an image let go expires only the views found through its own serial (vka_smap.h, every deletion), so this is left to an image replaced in place
// under its serial. 0: also at every reference let go and every mapping dropped, as before: each texture a streaming game threw away cost all of them.
// The mode changes under g_tmu (vka_tex_prepare), and an entry is always checked against both, so a change of mode leaves no stale view
int g_scoped = 1;
_Atomic uint64_t g_memo_flush, g_memo_miss;
_Atomic int g_memo_again;   // a view was made in the image's own format although the image may still be remade with the asked one (image_view): looked up again from the next frame
void memo_flush(void) { atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); atomic_fetch_add_explicit(&g_memo_flush, 1, memory_order_relaxed); }
void vka_tex_memo_stats(uint64_t *flush, uint64_t *miss) { *flush = atomic_load_explicit(&g_memo_flush, memory_order_relaxed); *miss = atomic_load_explicit(&g_memo_miss, memory_order_relaxed); }
static void map_del(uint64_t s) { if (vksm_del(&g_smap, s) && !g_scoped) memo_flush(); }
static void map_del_im(vka_img *im) { if (im && vksm_del_im(&g_smap, im) && !g_scoped) memo_flush(); }
int cpuw_take(uint64_t s, int add) {   // add: insert; else: remove and say whether it was there
    if (add) { vksm_put(&g_cpuw, s, NULL); return 0; }
    return vksm_del(&g_cpuw, s);
}
void img_destroy(void *arg) {
    vka_img *im = arg;
    up_settle(im, 0);
    free(im->vmins);
    if (im->par) {   // a level child: its views only (the image and its memory are its parent's)
        for (view_ent *v = im->views, *n; v; v = n) { n = v->next; vk.vkDestroyImageView(V.dev, v->v, NULL); free(v); }
        free(im->snap); free(im->draw_h); free(im); return; }
    if (im->zold) { img_destroy(im->zold); im->zold = NULL; }   // (the zero-shared image it left: no holder is left either)
    for (view_ent *v = im->views, *n; v; v = n) { n = v->next; vk.vkDestroyImageView(V.dev, v->v, NULL); free(v); }
    if (im->rs) { vks_free(im->rs); vks_va_give(im->va); }   // (its binds dropped or run first)
    if (im->m.zb) { vks_free(im->m.zb); vks_va_give(im->m.size); im->m.zb = NULL; }
    if (im->img) vk.vkDestroyImage(V.dev, im->img, NULL);
    vka_imem_free(&im->m);   // after the image: its run or allocation (vka_after: the GPU is done with it)
    free(im->snap); free(im->draw_h); free(im);
}
// Only fence retirements can wake a waiting image. A failed attempt can itself
// make and immediately destroy a temporary image and must not schedule another.
_Atomic int g_va_returned;
void img_retired(void *arg) {
    if (vka_hung()) return;   // CPU-only completion after timeout. Keep the image until device teardown.
    uint64_t va = ((vka_img *)arg)->va;
    img_destroy(arg);
    if (va) atomic_store_explicit(&g_va_returned, 1, memory_order_release);
}

// The recording thread's memo of texture ID -> view (vka_tex_id_view_rec) and sampler ID -> sampler (vka_samp_id_rec): an entry holds while the ID was not registered
// again (g_tver / g_sver, per ID), its serial's mapping stands (g_map_epochs) and no image was replaced in place since (g_tgen, memo_flush). It saves the table lock and the lookups 3-4 times a texture binding
static vka_img *g_big[64];
static int g_nbig;   // large images (DM_VK_BIGIMG_MB), for the storage overlap check (big_note)
static vka_img *g_lrz_prev;   // the depth image of the last pass that had one (vka_lrz_touch), under g_tmu
zomb_t *g_zomb;
int g_nzomb, g_zombcap;
uint64_t g_zomb_n;
uint64_t g_rel[REL_MAX];
int g_nrel, g_rel_over;
int zomb_keep_locked(vka_img *im) {
    if ((!im->pool_named && !im->store_named) || !VKA_ENV("DM_VK_POOL_SWAP_LATE", 1)) return 0;
    if (g_nzomb == g_zombcap) { int n = g_zombcap ? g_zombcap * 2 : 256; zomb_t *a = realloc(g_zomb, (size_t)n * sizeof *a); if (!a) return 0; g_zomb = a; g_zombcap = n; }
    g_zomb[g_nzomb++] = (zomb_t){im, vka_frame(), 0}; g_zomb_n++;
    return 1;
}
// Parked images (DM_VK_IMG_PARK=<frames>, live, default 30, 0 = off: what the GPU drew is lost with the last texture object then, where the console keeps it in the storage): an image whose last texture object was finalized waits that many frames, unmapped but live (refs 0, on the
// live list), before it goes, and a texture object made over the same storage and shape in that time takes it again (vka_tex_get's live_first walk) instead of a new image.
// Ocarina of Time finalizes and makes again its half- and quarter-resolution targets' texture objects: one 960x540 target was made 118 times in 30 s, and 1.5-3 GiB of images
// were made per 30 s, most of them over a storage and shape made before. Only the Finalize path parks (g_park_ok, mtl_tex_release). An entry holds only while the image's refs
// are 0: another path that takes a reference (a level child's parent, the capture, a dump) ends the parking, and its last drop lets the image go as before (park_expire, unref_locked).
// No serial maps a parked image, so an eviction or a pool's drop lets it go here (park_drop_locked), not through vksm_release_image.
// Only images whose content is still right when taken again are parked: GPU-written ones (as a live image another texture object takes over) and tracked ones (a CPU
// write since shows by its stamp, nvn_dirty_since_span). Not one uploaded once (ST_FILL) or cleared and never written: a new image would read the storage again, a parked
// one would keep what it had. Nor is one taken by a texture object the CPU wrote before its first use or that has a packaged layout (vka_tex_get): a new image takes that
// DM_VK_IMG_PARK_DRAWN_ONCE (live, default 1): a parked GPU-written image the game read long after it drew it (vktl_park_keep) stays parked until a new image is made over its
// storage or its pool goes, not DM_VK_IMG_PARK frames (vktl_park_expired), and the PARK_N entries (the cap on the others) do not refuse it; 0 = every one expires, as before
enum { PARK_N = 256 };
static struct park_ent { vka_img *im; uint64_t frame, stamp, sample; int keep, prot, sampled; } *g_park;   // keep: 1 read after drawing (vktl_park_keep), 2 drawn once and small (vktl_park_keep_once)
uint64_t g_park_pressure;   // extra keeps already replaced in storage, released first by Strong
uint64_t g_park_once_bytes;   // the bytes of the keep 2 entries (under g_tmu)   // prot, stamp: a drawn-once one's storage protected once it was parked DM_VK_IMG_PARK frames (park_expire, park_cpu_wrote)
uint64_t g_ram_total, g_ram_avail;   // MemTotal and MemAvailable at the image cache's last limit update (0: not read)
static int g_npark, g_parkcap, g_npark_keep, g_park_ok;
uint64_t g_park_n, g_park_revived, g_park_expired, g_park_reused, g_park_stale, g_unused_n;   // (under g_tmu)
uint64_t g_sup_n, g_sup_b;   // DM_VK_IMG_SUPERSEDE: GPU-written images let go as overwritten, and their bytes (under g_tmu)
vktl_gone g_sup_gone[VKTL_GONE_N];
static const char *const gpu_reason[] = {NULL, "load rule", "pressure gate"};
static vktl_gone g_gpu_gone[VKTL_GONE_N];
static uint8_t g_gpu_opener[VKTL_GONE_N];
uint64_t g_gpu_evicted[3];
_Atomic uint64_t g_gpu_regret;
void gpu_gone(const vka_img *im, uint64_t frame, int why) {
    uint64_t key = vktl_gone_key(im->mem, im->d.width, im->d.height, im->d.format);
    vktl_gone_note(g_gpu_gone, key, frame);
    g_gpu_opener[vktl_gone_slot(g_gpu_gone, key) - g_gpu_gone] = why;
    if (++g_gpu_evicted[why] <= 8)
        VRED("image cache: GPU-written image serial %llu %ux%u format %#x evicted by %s: it is made again empty when the game uses it",
             (unsigned long long)im->serial, im->w, im->h, im->d.format, gpu_reason[why]);
}
static int gpu_take(uint64_t key, uint64_t frame, int zero) {
    if (!vktl_gone_take(g_gpu_gone, key, frame, 3600) || !zero) return 0;
    return g_gpu_opener[vktl_gone_slot(g_gpu_gone, key) - g_gpu_gone];
}
// Recording order, including memo hits. A level view also reads its parent's content. A pool bit describes an earlier submission: only count regret if it
// named this incarnation and preceded the first redraw. The order within a submission is unknown, so keep the image but do not claim a regret on a tie.
void gpu_read(vka_img *im, uint64_t frame, uint64_t fence) {
    for (; im; im = im->par) {
        if (fence && fence < im->first_fence) continue;
        if (!atomic_load_explicit(&im->gpu_history, memory_order_relaxed) && vktl_gpu_history(frame, im->wr_frame, im->gpu_first, fence))
            atomic_store_explicit(&im->gpu_history, 1, memory_order_relaxed);
        int why = im->gpu_again;
        if (!why && fence && fence < im->gpu_until) why = im->gpu_pfb;
        if (!why) continue;
        im->gpu_again = im->gpu_pfb = 0;
        uint64_t n = ++g_gpu_regret;
        if (n <= 16) VRED("image cache: GPU-written image serial %llu %ux%u format %#x evicted by %s and sampled again before a redraw: empty (%llu so far)",
                          (unsigned long long)im->serial, im->w, im->h, im->d.format, gpu_reason[why], (unsigned long long)n);
    }
}
void vka_img_read(vka_img *im) { gpu_read(im, vka_frame(), 0); }
static void gpu_written(vka_img *im) {
    im->sup_again = 0;
    im->gpu_last = vka_rp_fence();
    if (!im->gpu_first) im->gpu_first = im->gpu_last;
    if (im->gpu_again) {
        im->gpu_until = im->gpu_first;
        im->gpu_pfb = im->gpu_again;
        im->gpu_again = 0;
    }
}
void vka_img_drawn(vka_img *im) {
    for (; im; im = im->par) gpu_written(im);
}
static uint64_t g_sup_keep[32];
static int g_sup_nkeep;   // the sizes and formats sampled so: the rule leaves those alone from then on (under g_tmu; sup_kept)
int sup_kept(uint32_t w, uint32_t h, uint32_t fmt, int add) {
    uint64_t k = vktl_gone_key(NULL, w, h, fmt);
    for (int i = 0; i < g_sup_nkeep; i++) if (g_sup_keep[i] == k) return 1;
    if (add && g_sup_nkeep < 32) g_sup_keep[g_sup_nkeep++] = k;
    return 0;
}
// DM_VK_SUP_DIAG (live): observe the prune under g_tmu. Keep the writer that stopped the search with the eviction, and the other overlaps in a separate ring.
// The gone slot names the eviction until the texture comes back, then sup_id follows the new image. Neither ring holds a reference to an image.
enum { SUP_RECORDS = 8192, SUP_OTHERS = 32768 };
typedef struct {
    unsigned long long serial, mem, size, wr;
    uint32_t w, h, fmt;
    uint8_t kind, qualifies;
} sup_image;
typedef struct {
    sup_image old, trigger;
    unsigned long long frame, last, bytes, covered, written, drawn, first;
    uint32_t id, levels, layers, others;
    int same, exact;
} sup_record;
static sup_record g_sup_rec[SUP_RECORDS];
static uint32_t g_sup_id, g_sup_slot[VKTL_GONE_N];
static sup_image g_sup_other[SUP_OTHERS];
static uint64_t g_sup_next;
static const char *const sup_kinds[VKA_SUP_N] = {"unknown", "bind", "clear", "draw", "copy", "partial"};

static void sup_mark(vka_img *im, int kind) {
    // A bind in the frame of a clear or draw does not undo it. A bind alone in a later frame is all we know about that wr_frame.
    if (kind == VKA_SUP_BIND && im->sup_kind && im->sup_frame == (uint32_t)im->wr_frame) return;
    im->sup_kind = kind; im->sup_frame = (uint32_t)im->wr_frame;
}
void vka_sup_drawn(const p_set_rt *rt, unsigned mask) {
    pthread_mutex_lock(&g_tmu);
    for (; mask; mask &= mask - 1) {
        int i = __builtin_ctz(mask);
        const tex_t *t = i == 8 ? rt->depth : rt->color[i];
        smap_ent *e = t ? map_get(t->serial) : NULL;
        for (vka_img *im = e ? e->im : NULL; im; im = im->par) sup_mark(im, VKA_SUP_DRAW);
    }
    pthread_mutex_unlock(&g_tmu);
}
static sup_image sup_snapshot(const vka_img *im, int qualifies) {
    int kind = im->sup_frame == (uint32_t)im->wr_frame ? im->sup_kind : VKA_SUP_UNKNOWN;
    return (sup_image){im->serial, (uintptr_t)im->mem, im->L.size, im->wr_frame, im->d.width, im->d.height, im->d.format, kind, qualifies};
}
typedef struct { unsigned long long n, bytes; } sup_count;
typedef struct { sup_count total, cover[4], kind[VKA_SUP_N], written, drawn, same, exact; } sup_hist;
// Stop can arrive during the drain (input_android.c). Take just the counts, without waiting for the texture cache or the driver.
static sup_hist g_sup_hist;
static pthread_mutex_t g_sup_mu = PTHREAD_MUTEX_INITIALIZER;
_Atomic uint64_t g_sup_frame;
static void sup_add(sup_count *c, uint64_t bytes) { c->n++; c->bytes += bytes; }
static void sup_count_out(const sup_record *r) {
    uint64_t n = r->covered, size = r->old.size;
    int bucket = n == size ? 3 : n * 2 >= size ? 2 : n * 4 >= size ? 1 : 0;
    pthread_mutex_lock(&g_sup_mu);
    sup_add(&g_sup_hist.total, r->bytes);
    sup_add(&g_sup_hist.cover[bucket], r->bytes);
    sup_add(&g_sup_hist.kind[r->trigger.kind], r->bytes);
    if (r->written == size) sup_add(&g_sup_hist.written, r->bytes);
    if (r->drawn == size) sup_add(&g_sup_hist.drawn, r->bytes);
    if (r->same) sup_add(&g_sup_hist.same, r->bytes);
    if (r->exact) sup_add(&g_sup_hist.exact, r->bytes);
    pthread_mutex_unlock(&g_sup_mu);
}
void vka_sup_report(void) {
    if (!vka_sup_diag()) return;
    pthread_mutex_lock(&g_sup_mu);
    sup_hist h = g_sup_hist;
    pthread_mutex_unlock(&g_sup_mu);
    #define SUP_PAIR(x) h.x.n, h.x.bytes / 1048576.0
    VLOG("sup diag hist frame=%llu images/MiB total=%llu/%.2f <25=%llu/%.2f 25-50=%llu/%.2f 50-99=%llu/%.2f 100=%llu/%.2f "
         "trigger bind=%llu/%.2f clear=%llu/%.2f draw=%llu/%.2f copy=%llu/%.2f partial=%llu/%.2f unknown=%llu/%.2f write100=%llu/%.2f draw_clear100=%llu/%.2f same_wh=%llu/%.2f same_range=%llu/%.2f",
         (unsigned long long)atomic_load(&g_sup_frame), SUP_PAIR(total), SUP_PAIR(cover[0]), SUP_PAIR(cover[1]), SUP_PAIR(cover[2]), SUP_PAIR(cover[3]),
         SUP_PAIR(kind[VKA_SUP_BIND]), SUP_PAIR(kind[VKA_SUP_CLEAR]), SUP_PAIR(kind[VKA_SUP_DRAW]), SUP_PAIR(kind[VKA_SUP_COPY]), SUP_PAIR(kind[VKA_SUP_PART]),
         SUP_PAIR(kind[VKA_SUP_UNKNOWN]), SUP_PAIR(written), SUP_PAIR(drawn), SUP_PAIR(same), SUP_PAIR(exact));
    #undef SUP_PAIR
}
// w is still intact and sorted by address. Include even overlaps too small to evict alone and other formats of the same size at the same address.
// Coverage is of the writers' storage. Even a draw with colour writes enabled need not touch every pixel.
void sup_note(const vka_img *im, vka_img *const *w, int nw, int hit, int one2d, uint64_t cur) {
    uint32_t id = ++g_sup_id;
    sup_record *r = &g_sup_rec[id % SUP_RECORDS];
    *r = (sup_record){.old = sup_snapshot(im, 0), .trigger = sup_snapshot(w[hit], 1), .frame = cur, .last = im->last_frame, .bytes = im->bytes,
                      .first = g_sup_next, .id = id, .levels = im->levels, .layers = im->layers};
    uint64_t key = vktl_gone_key(im->mem, im->d.width, im->d.height, im->d.format);
    g_sup_slot[vktl_gone_slot(g_sup_gone, key) - g_sup_gone] = id;
    uintptr_t a = (uintptr_t)im->mem;
    uint64_t an = im->L.size, last = im->wr_frame > im->last_frame ? im->wr_frame : im->last_frame;
    vktl_cover all = {0}, written = {0}, drawn = {0};
    for (int i = 0; i < nw && (uintptr_t)w[i]->mem < a + an; i++) {
        const vka_img *b = w[i]; uintptr_t lo = (uintptr_t)b->mem;
        if (b->wr_frame <= last || !vktl_cover_add(&all, a, an, lo, b->L.size)) continue;
        int same = lo == a && b->d.width == im->d.width && b->d.height == im->d.height;
        if (same) r->same = 1;
        if (lo == a && b->L.size == an) r->exact = 1;
        sup_image writer = sup_snapshot(b, !same && b->gpu_first && vktl_overwritten(a, an, last, one2d, lo, b->L.size, b->wr_frame));
        if (writer.kind != VKA_SUP_UNKNOWN && writer.kind != VKA_SUP_BIND) vktl_cover_add(&written, a, an, lo, b->L.size);
        if (writer.kind == VKA_SUP_CLEAR || writer.kind == VKA_SUP_DRAW) vktl_cover_add(&drawn, a, an, lo, b->L.size);
        if (i != hit) { g_sup_other[g_sup_next++ % SUP_OTHERS] = writer; r->others++; }
    }
    r->covered = all.bytes; r->written = written.bytes; r->drawn = drawn.bytes;
    sup_count_out(r);
}
// Called only after a successful take. The take clears the key but leaves the eviction frame.
static void sup_take(vka_img *im) {
    uint64_t key = vktl_gone_key(im->mem, im->d.width, im->d.height, im->d.format);
    const vktl_gone *slot = vktl_gone_slot(g_sup_gone, key);
    uint32_t id = g_sup_slot[slot - g_sup_gone];
    const sup_record *r = &g_sup_rec[id % SUP_RECORDS];
    if (r->id == id && r->frame == slot->frame && r->old.mem == (uintptr_t)im->mem && r->old.w == im->d.width && r->old.h == im->d.height && r->old.fmt == im->d.format)
        im->sup_id = id;
}
static void sup_log_writer(const sup_record *r, const sup_image *b, const char *role) {
    vktl_cover c = {0};
    unsigned long long overlap = vktl_cover_add(&c, r->old.mem, r->old.size, b->mem, b->size);
    VLOG("sup diag writer old=%llu role=%s serial=%llu %ux%u fmt=%#x guest=[%#llx,%#llx) wr_frame=%llu overlap=%llu kind=%s",
         r->old.serial, role, b->serial, b->w, b->h, b->fmt, b->mem, b->mem + b->size, b->wr, overlap, sup_kinds[b->kind]);
}
void sup_log_again(const vka_img *im) {
    const sup_record *r = &g_sup_rec[im->sup_id % SUP_RECORDS];
    if (!im->sup_id || r->id != im->sup_id) { VLOG("sup diag regret sample=%llu eviction unobserved or expired", (unsigned long long)im->serial); return; }
    const sup_image *a = &r->old;
    uint64_t lost = g_sup_next - r->first > SUP_OTHERS ? g_sup_next - r->first - SUP_OTHERS : 0;
    if (lost > r->others) lost = r->others;
    VLOG("sup diag regret sample=%llu frame=%llu old=%llu %ux%u fmt=%#x levels=%u layers=%u guest=[%#llx,%#llx) bytes=%llu evicted=%llu last_frame=%llu wr_frame=%llu "
         "unused=%llu covered=%llu/%llu (%.2f%%) written=%llu draw_clear=%llu same_wh=%d same_range=%d writers=%u expired=%u",
         (unsigned long long)im->serial, (unsigned long long)vka_frame(), a->serial, a->w, a->h, a->fmt, r->levels, r->layers, a->mem, a->mem + a->size,
         r->bytes, r->frame, r->last, a->wr, r->frame - r->last, r->covered, a->size, 100.0 * r->covered / a->size, r->written, r->drawn, r->same, r->exact, 1 + r->others, (unsigned)lost);
    sup_log_writer(r, &r->trigger, "trigger");
    for (uint64_t i = lost; i < r->others; i++) {
        const sup_image *b = &g_sup_other[(r->first + i) % SUP_OTHERS];
        sup_log_writer(r, b, b->qualifies ? "qualifies" : "overlap");
    }
}
int supersede_frames(void) { return vktl_supersede_frames(VKA_ENV("DM_VK_IMG_SUPERSEDE", -1), VKA_ENV("DM_VK_RAM_SAVER", 0), g_ram_total, g_ram_avail); }
int park_frames(void) { int n = VKA_ENV("DM_VK_IMG_PARK", 30); return n > 0 ? n : 0; }
static int park_once_mb(void) { return vktl_park_once_mb(VKA_ENV("DM_VK_RAM_SAVER", 0), VKA_ENV("DM_VK_IMG_PARK_ONCE_MB", 16)); }
// Its content is nowhere else: 1 = the game went on reading it after drawing it (vktl_park_keep), 2 = drawn once and small, kept within DM_VK_IMG_PARK_ONCE_MB (live, default 16;
// vktl_park_keep_once: Ocarina's far terrain maps, painted at the area load and drawn with later), 0 = it expires after DM_VK_IMG_PARK frames
static int park_drawn_once(const vka_img *im) {
    if (!VKA_ENV("DM_VK_IMG_PARK_DRAWN_ONCE", 1) || !im->gpu_owned || !im->mem) return 0;
    if (vktl_park_keep(im->last_frame, im->wr_frame, VKTL_KEEP_FRAMES)) return 1;
    return vktl_park_keep_once(im->wr_frame, im->wr_run, im->bytes, g_park_once_bytes, park_once_mb() * VKTL_MIB) ? 2 : 0;
}
static int park_add(vka_img *im) {
    int keep = park_drawn_once(im);
    if (!keep && g_npark - g_npark_keep >= PARK_N) return 0;
    if (g_npark == g_parkcap) { int n = g_parkcap ? g_parkcap * 2 : PARK_N; struct park_ent *a = realloc(g_park, (size_t)n * sizeof *a); if (!a) return 0; g_park = a; g_parkcap = n; }
    g_park[g_npark++] = (struct park_ent){.im = im, .frame = vka_frame(), .keep = keep}; g_npark_keep += !!keep; g_park_n++;
    if (keep == 2) g_park_once_bytes += im->bytes;
    return 1;
}
static int mem_any_mapped(const uint8_t *c, const tex_t *t);
// Whether a kept parked image (vktl_park_keep) must not be taken again by a new texture t of its storage and shape: parked longer than DM_VK_IMG_PARK frames (the window every parked image
// had before; its storage is protected then, park_expire, so a target parked again every frame costs no protection), the CPU wrote its storage since, and the storage holds data. GPU draws never reach the storage, so data there that the CPU wrote since is the new texture's
// content (Mario Kart World stores its tiles into reused slots before nvnTextureInitialize). A write over a storage still all zero (a neighbour's in the same page) is not
// content, nor are bytes left from before with no write since: the image is taken again. Refused, a new image is made from the storage and this one goes (park_reused_locked)
static int drawn_changed(const vka_img *im, const tex_t *t);
static int park_cpu_wrote(const vka_img *im, const tex_t *t) {
    // Published maps were protected at upload. Even a write before the
    // delayed park protection (including a clear back to zero) counts.
    if (im->wb_fence && im->mip_pgen)
        return im->pool != t->pool || im->pgen != im->mip_pgen || nvn_pool_live(t->pool, NULL, NULL) != im->pgen ||
            nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp);
    if (im->watch > 0) return drawn_changed(im, t);
    for (int i = 0; i < g_npark; i++) if (g_park[i].im == im) {
        const struct park_ent *e = &g_park[i];
        if (!e->keep || !e->prot || !nvn_dirty_since(im->mem, im->L.size, e->stamp)) return 0;
        // A neighbouring write can release this map's protection. Its old
        // padding is not a new upload. A changed map can also be all zero.
        if (im->mip_pgen) up_settle(im, 1);
        if (im->mip_pgen && mip_candidate(im) && im->edged == EDGE_WHOLE) {
            // g_tmu is held. Never wait behind a pool finalizer here.
            if (im->mip_pgen != im->pgen || im->pool != t->pool || !nvn_pool_try_use()) return 1;
            int changed = nvn_pool_live(t->pool, NULL, NULL) != im->pgen || !mip_cpu_clean(im);
            nvn_pool_use(0);
            return changed;
        }
        return mem_any_mapped(t->mem, t);
    }
    return 0;
}
static void park_take(int i) { g_npark_keep -= !!g_park[i].keep; if (g_park[i].keep == 2) g_park_once_bytes -= g_park[i].im->bytes; g_park[i] = g_park[--g_npark]; }   // entry i leaves the list (the last entry takes its slot)
static int park_del(vka_img *im) { for (int i = 0; i < g_npark; i++) if (g_park[i].im == im) { park_take(i); return 1; } return 0; }
int park_drop_locked(vka_img *im) {   // a parked image goes now (evicted, its pool dropped, or expired); 0 = not parked
    if (im->refs || !park_del(im)) return 0;
    g_park_expired++; im->refs = 1; unref_locked(im); return 1;
}
int rc_on(void) { return VKA_ENV("DM_VK_RECREATE_DIAG", 0); }
void unref_locked(vka_img *im) {
    if (!g_scoped) memo_flush();
    if (--im->refs) return;
    park_del(im);   // (parked before and taken by another path whose reference this was: it goes now, or is parked again below; never two entries)
    if (g_park_ok && (im->gpu_owned || im->track) && !im->par && !im->nkids && !im->holds && !im->is_video && !im->pdead && park_frames() && park_add(im)) { map_del_im(im); return; }   // (parked: refs 0, still live)
    if (g_lrz_prev == im) g_lrz_prev = NULL;   // (vka_lrz_touch)
    map_del_im(im);
    if (im->par) {   // a level child: destroyed after its last use, then its reference on the parent let go (the parent's image outlives the child's views' use)
        vka_img *p = im->par; uint64_t f = im->last_fence ? im->last_fence : (vka_fence_last() + 1);
        p->nkids--; if (f > p->last_fence) p->last_fence = f;
        vka_after(f, img_retired, im);
        unref_locked(p); return; }
    if (rc_on()) rc_note(im);
    live_del(im);
    for (int i = 0; i < g_nbig; i++) if (g_big[i] == im) { g_big[i] = g_big[--g_nbig]; break; }
    g_img_bytes -= im->bytes; g_atlas_bytes -= im->atlas_bytes; im->atlas_bytes = 0;
    if (im->soft) { g_soft_n--; g_soft_bytes -= im->soft_saved; g_soft_arrays -= im->soft_array; }
    if (im->pool_named && VKA_ENV("DM_VK_POOL_REL_REWRITE", 1)) { if (g_nrel < REL_MAX) g_rel[g_nrel++] = im->serial; else g_rel_over = 1; }
    int kept = zomb_keep_locked(im);
    uint64_t f = im->last_fence ? im->last_fence : (vka_fence_last() + 1);
    if (idlog_serial(im->serial)) VLOG("id log: frame %llu serial %llu image let go: %s, %s", (unsigned long long)vka_frame(), (unsigned long long)im->serial,
                                       im->pool_named ? "named by a pool slot" : "named by no pool slot", kept ? "kept as a zombie" : "destroyed after its last fence");
    if (kept) return;
    vka_after(f, img_retired, im);
}
// A new image to be made over the storage of kept parked images (vktl_park_keep): that storage is another texture's now, so they go (the console would hold the new content there). Called
// before the new image's mode is chosen: a parked GPU-written image over the storage would make first_mode (gpu_image_over) refuse the CPU's content there
static void park_reused_locked(const uint8_t *mem, uint64_t size) {
    for (int i = g_npark - 1; i >= 0; i--) {
        vka_img *im = g_park[i].im;
        if (g_park[i].keep && vktl_ranges_overlap((uintptr_t)im->mem, im->L.size, (uintptr_t)mem, size) && park_drop_locked(im)) g_park_reused++;
    }
}
// Take only an extra keep a new texture would already refuse. A clean or all-zero slot still needs the painted copy.
int park_once_stale(const vka_img *im, uint64_t cur, int pf) {
    for (int i = 0; i < g_npark; i++) if (g_park[i].im == im) {
        const struct park_ent *e = &g_park[i];
        if (e->keep != 2 || !vktl_park_expired(cur, e->frame, pf, 0)) return 0;
        // A neighbouring write also dirties a page. Require a tracked slot and a changed, nonzero word inside this image.
        if (!e->sampled || !nvn_dirty_since(im->mem, im->L.size, e->stamp) || !nvn_dirty_span(im->mem, im->L.size)) return 0;
        uint64_t now;
        return !dm_guest_read_mapped(&now, (uintptr_t)im->mem, sizeof now) && now && now != e->sample;
    }
    return 0;
}
void park_expire(uint64_t cur) {   // caller holds g_tmu: parked images past DM_VK_IMG_PARK frames (all of them once it is 0) go
    int pf = park_frames(), old = -1; uint64_t kept = 0;
    for (int i = g_npark - 1; i >= 0; i--) {   // (from the end: park_drop_locked swaps the last entry, one already seen, into its slot)
        vka_img *im = g_park[i].im;
        if (im->refs) { park_take(i); g_park_revived++; continue; }   // (taken by another path: no longer parked)
        struct park_ent *e = &g_park[i];
        if (vktl_park_expired(cur, e->frame, pf, e->keep && VKA_ENV("DM_VK_IMG_PARK_DRAWN_ONCE", 1))) { park_drop_locked(im); continue; }   // (the switch turned off: they expire too)
        if (e->keep && !e->prot && vktl_park_expired(cur, e->frame, pf, 0)) {
            e->stamp = nvn_dirty_now(); nvn_dirty_protect(im->mem, im->L.size); e->prot = 1;
            if (e->keep == 2 && VKA_ENV("DM_VK_RAM_SAVER", 0) >= 2 && im->L.size >= sizeof e->sample && nvn_dirty_span(im->mem, im->L.size))
                e->sampled = !dm_guest_read_mapped(&e->sample, (uintptr_t)im->mem, sizeof e->sample);
        }
    }
    // The kept ones hold a 64th of RAM at most (vktl_park_keep_max): past it the one parked longest goes. ponytail: one a frame, a game that parks more than it frees overshoots a little
    for (int i = 0; i < g_npark; i++) if (g_park[i].keep) { kept += g_park[i].im->bytes; if (old < 0 || g_park[i].frame < g_park[old].frame) old = i; }
    if (old >= 0 && kept > vktl_park_keep_max(g_ram_total)) park_drop_locked(g_park[old].im);
}
int same_shape(const vka_img *a, const tex_t *t, const vka_fmt *f, int learn) {   // learn = 0: a diagnostic's question (vka_cap_shared), nothing learned or logged
    if (a->mem != t->mem || a->d.target != t->d.target || a->d.width != t->d.width || a->d.height != t->d.height || a->d.depth != t->d.depth || a->d.levels != t->d.levels || a->d.samples != t->d.samples) return 0;
    if ((a->d.flags | t->d.flags) & NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT) {
        if (a->d.flags != t->d.flags || a->d.pkg_layout != t->d.pkg_layout || a->L.size != t->L.size ||
            a->L.tileH != t->L.tileH || a->L.tileD != t->L.tileD) return 0;
    }
    if (a->f.vk == f->vk) return 1;
    if (!(a->f.kind <= 2 && f->kind <= 2 && a->f.bpb == f->bpb && !compressed(&a->f) && !compressed(f))) return 0;
    int lv = img_lists(a, f->vk), lw = img_lists(a, f->view);
    if (lv && lw) return 1;
    if (!learn) return 0;
    pthread_mutex_lock(&g_vlmu);   // (under g_tmu: the order vka_view takes them in)
    int learned = (!lv && vl_learn(a->f.vk, f->vk, a->w, a->h)) | (!lw && f->view != f->vk && vl_learn(a->f.vk, f->view, a->w, a->h));
    pthread_mutex_unlock(&g_vlmu);
    static struct { VkFormat a, b; } seen[16]; static int ns; int k = 0;   // (under g_tmu)
    while (k < ns && !(seen[k].a == a->f.vk && seen[k].b == f->vk)) k++;
    if (k == ns && ns < 16) { seen[ns].a = a->f.vk; seen[ns++].b = f->vk;
        VLOGQ(tex, "textures of VkFormat %d and %d over the same memory (%ux%u): separate images, the first's format list cannot take the second%s", a->f.vk, f->vk, a->w, a->h,
             learned ? " (learned: images of the first format and this size made from now on, and in the next runs, take it and are shared)" : ""); }
    return 0;
}

VkImageViewType view_type(int target, uint32_t layers) {
    switch (target) {
    case NVN_TEXTURE_TARGET_1D: return VK_IMAGE_VIEW_TYPE_2D; case NVN_TEXTURE_TARGET_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;   // one-row 2D images (img_create)
    case NVN_TEXTURE_TARGET_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case NVN_TEXTURE_TARGET_2D_ARRAY: case NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case NVN_TEXTURE_TARGET_CUBEMAP: return layers >= 6 ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case NVN_TEXTURE_TARGET_CUBEMAP_ARRAY: return layers >= 12 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

// ---------- Sparse textures: images of their mapped levels ----------
// A sampled texture of a sparse virtual pool holds what the physical pages mapped behind it hold (nvn_sparse.c), and games map only part of it: Mario Kart World's 8192x8192 x 68-layer
// ASTC 8x8 arrays (1.45 GB each, 12 levels) have 25 to 130 MB mapped at the title, its levels from 2048 or 1024 texels down; 45 such textures were 8.8 GB uploaded in one frame
// ("Sparse texture arrays made at their full size" in docs/reference/nvn-objects.md). Vulkan's answer, sparse residency, does not fit them on the Adreno 840: its 3 GiB of sparse
// address space is under the 6.8 GB these textures span. So the image holds only the levels where pages are mapped: image level 0 is the texture's finest level with a mapped
// page in any layer (base), the finer ones are left out. A view or a target of a left-out level starts at the image's level 0 (the finest data there is). Sampling with an
// implicit level of detail picks the same texels as with the whole chain (normalized coordinates on an image 2^base times smaller: the level of detail is base lower, which is
// the level the image numbers from 0), except that the levels finer than base read base; an explicit level of detail, a texel fetch with a level or a size query sees the image's
// numbering (open, nvn-objects.md). Each level and layer is uploaded from the page table only when its pages or mappings change, unmapped pages as zero texels; when a finer level
// is mapped the image is made again with it (rebase), and when the finest mapped level becomes two or more levels coarser it is made again without the finer ones, which frees them.
// DM_VK_SPARSE_LEVELS=0 makes every sparse texture at its full size (the earlier behaviour)
static int sparse_sampled(const tex_t *t, const vka_fmt *f) {   // a sparse pool's texture whose content is its storage (storage_mode ST_SPARSE)
    const nvn_texdesc *d = &t->d;
    return t->mem && t->pool && pool_sparse(t->pool) && d->samples <= 1 && f->kind < 3 && d->target != NVN_TEXTURE_TARGET_BUFFER
        && !(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE));
}
// A sparse pool's SPARSE texture whose content is the GPU's (a render target or shader image: COMPRESSIBLE or IMAGE, which sparse_sampled leaves out): on the Switch only
// its mapped 64 KB pages have memory. Mario Kart World 1.8.0 makes ten of them after its first frames (16384x16384 R8, 8192x8192 RG16 / R16 terrain render targets, kartnative's
// note: 8-26 MB mapped each), 3.4 GB as dense images. A residency image from level 0 (the game renders into it), its tiles bound behind the mapped pages and nothing uploaded (sparse_bind)
int sparse_gpu(const tex_t *t, const vka_fmt *f) {
    const nvn_texdesc *d = &t->d;
    return t->mem && t->pool && (d->flags & NVN_TEXTURE_FLAGS_SPARSE) && (d->flags & (NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE)) && pool_sparse(t->pool) && d->samples <= 1
        && f->kind < 3 && (d->target == NVN_TEXTURE_TARGET_2D || d->target == NVN_TEXTURE_TARGET_2D_ARRAY) && !(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET));
}
static int sparse_levels_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_SPARSE_LEVELS"); on = !e || atoi(e) != 0; } return on; }
void sub_range(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t lv, uint32_t ly, uint64_t *off, uint64_t *len) {   // level lv of layer ly in the storage
    uint32_t n = d->levels ? d->levels : 1;
    uint64_t o = lv ? nvn_tex_level_offset(d, lv) : 0, e = lv + 1 < n ? nvn_tex_level_offset(d, lv + 1) : L->layer_size;
    // The last level ends before the layer's 64 KiB alignment padding. Those pages can be unmapped.
    if (lv + 1 == n && (d->flags & NVN_TEXTURE_FLAGS_SPARSE) && d->target != NVN_TEXTURE_TARGET_3D) {
        uint64_t end = nvn_tex_level_offset(d, n);
        if (end > o && end < e) e = end;
    }
    *off = (uint64_t)ly * L->layer_size + o; *len = e > o ? e - o : 0;
}
// The finest level with a mapped page in any layer (the image's base); the coarsest level when nothing is mapped. 3D textures keep every level (their depth halves with the level too).
// *vmin: the finest level from which every level of every layer is wholly mapped (the coarsest when none is), where views start (the translator drops
// TEX's level-of-detail clamp and residency predicate, so a game that clamps its samples to the mapped levels would read the unmapped tiles of a partly mapped level as zeros)
uint32_t sparse_base(const void *pool, const uint8_t *mem, const nvn_texdesc *d, const nvn_texlayout *L, uint32_t *vmin) {
    uint32_t n = d->levels ? d->levels : 1, layers = L->layers ? L->layers : 1, b = n - 1, r = n;
    if (vmin) *vmin = 0;
    if (d->target == NVN_TEXTURE_TARGET_3D || !sparse_levels_on()) return 0;
    for (uint32_t lv = 0; lv + 1 < n && b == n - 1; lv++) {
        uint64_t o, l; sub_range(d, L, lv, 0, &o, &l);
        for (uint32_t ly = 0; ly < layers && l; ly++, o += L->layer_size)
            if (nvn_sparse_any(pool, (uint64_t)(uintptr_t)mem + o, l)) { b = lv; break; }
    }
    for (int full = 1; r > b && full; ) {
        uint64_t o, l; sub_range(d, L, r - 1, 0, &o, &l);
        for (uint32_t ly = 0; ly < layers && l && full; ly++, o += L->layer_size)
            full = nvn_sparse_mapped(pool, (uint64_t)(uintptr_t)mem + o, l);
        if (full) r--;
    }
    if (vmin) *vmin = r < n ? r : n - 1;
    return b;
}
// A sparse residency image (vka_sparse.c) instead of a dense one: a sampled sparse pool texture, 2D or 2D array, single-sampled, with NVN tiled levels from base on, whose dense
// image from base would take DM_VK_SPARSE_RES_MB (default 32) or more; or a GPU-written one (sparse_gpu) from level 0. Smaller ones stay dense (the tiles' bookkeeping and binds cost more than they save)
static int res_candidate(const tex_t *t, const vka_fmt *f, uint32_t base) {
    const nvn_texdesc *d = &t->d; uint32_t tw, th, td;
    if (!vks_on() || !(sparse_sampled(t, f) || (base == 0 && sparse_gpu(t, f))) || (d->target != NVN_TEXTURE_TARGET_2D && d->target != NVN_TEXTURE_TARGET_2D_ARRAY) || d->samples > 1) return 0;
    // RAM saver Strong: a sampled one stays dense under DM_VK_SPARSE_DENSE_MB, without its finest levels. Mario Kart World maps about 660 MiB of tiles where the capped images take 376 (Thor, Dev 795).
    // A GPU-written one is smaller as tiles
    if (vklr_strong(VKA_ENV("DM_VK_RAM_SAVER", 0)) && !(base == 0 && sparse_gpu(t, f)) && VKA_ENVF("DM_VK_SPARSE_DENSE_MB", 128.0) > 0) return 0;
    if (nvn_tex_sparse_tiles(d, &tw, &th, &td) <= (int)base || td != 1) return 0;
    uint64_t lo = nvn_tex_level_offset(d, base), ly = t->L.layer_size > lo ? t->L.layer_size - lo : 0;
    return (double)ly * (t->L.layers ? t->L.layers : 1) >= VKA_ENVF("DM_VK_SPARSE_RES_MB", 32.0) * 1048576.0;
}
static vka_img *img_create_(const tex_t *t, const vka_fmt *f, uint32_t base, int res, int *why, uint64_t *need);
// A sparse texture with no residency image (its format has no sparse residency, or the residency image was refused) is a dense image from base: Mario Kart World's 8192x8192 x68
// terrain arrays are 1.45 GB of ASTC 8x8 and 6.08 GB of BC6H each that way, of which the game maps 3-12%. The Adreno 840 gives sparse residency to no block-compressed format
// (probe 2026-11-03: vkGetPhysicalDeviceSparseImageFormatProperties returns no properties for any BC, ETC2 or ASTC format, with any usage, flags or format list; RGBA8 and
// RGBA16F have 128x128 / 128x64 tiles), and an uncompressed residency image would take 16x (ASTC 8x8 to RGBA8) or 8x (BC6H to RGBA16F) the bytes of each mapped tile and more
// sparse address space than the device has (4 GiB). So a dense image of a sparse texture starts at the finest level from base whose levels take at most DM_VK_SPARSE_DENSE_MB
// (default 128; NVN storage bytes, which the Vulkan image's size is close to; 0: no cap): its finer levels are left out and sampled from that level, as for the address space (bfloor). A platform limit, logged
static uint64_t dense_bytes(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t b) {
    uint64_t lo = nvn_tex_level_offset(d, b); return (L->layer_size > lo ? L->layer_size - lo : 0) * (L->layers ? L->layers : 1);
}
uint32_t dense_floor(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t b) {
    double cap = VKA_ENVF("DM_VK_SPARSE_DENSE_MB", 128.0) * 1048576.0; uint32_t n = d->levels ? d->levels : 1;
    if (cap <= 0 || d->target == NVN_TEXTURE_TARGET_3D || !sparse_levels_on()) return b;
    while (b + 1 < n && (double)dense_bytes(d, L, b) > cap) b++;
    return b;
}
// Query the image type and view format list used for creation (VkImageFormatListCreateInfo, none for a bare MUTABLE_FORMAT): a driver may refuse sparse residency for a
// list it would make linear, which tile binds cannot address (Turnip before A750: a swapped view format, or R8G8 beside R16; its sparse.patch). Without the Vulkan 1.1
// query, the one without a list
static VkResult image_query(VkFormat fmt, VkImageType type, VkImageUsageFlags u, VkImageCreateFlags fl, const VkImageFormatListCreateInfo *fli, VkImageFormatProperties *p) {
    if (!vk.vkGetPhysicalDeviceImageFormatProperties2 || (!fli && !(fl & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)))
        return vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, fmt, type, VK_IMAGE_TILING_OPTIMAL, u, fl, p);
    VkPhysicalDeviceImageFormatInfo2 in = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, .pNext = fli, .format = fmt, .type = type, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                           .usage = u, .flags = fl};
    VkImageFormatProperties2 out = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
    VkResult r = vk.vkGetPhysicalDeviceImageFormatProperties2(V.pd, &in, &out);
    *p = out.imageFormatProperties; return r;
}
// Even a mostly unbound array needs address space for every layer. Count unpadded format blocks
// per layer first. The driver can require more for alignment, checked again before binding tiles.
static int res_fits(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, uint32_t bw, uint32_t bh, uint32_t bpb, VkDeviceSize limit) {
    uint64_t left = limit / layers / bpb;
    for (uint32_t i = 0; i < levels; i++) {
        uint64_t blocks = (uint64_t)(1 + (w - 1) / bw) * (1 + (h - 1) / bh);
        if (blocks > left) return 0;
        left -= blocks;
        if (w > 1) w >>= 1;
        if (h > 1) h >>= 1;
    }
    return 1;
}
// The image of texture t from level base: a sparse residency image when it is one (res_candidate). One that does not fit the sparse address space starts at a coarser level
// (bfloor: its finer levels are left out, sampled from the coarser one; a platform limit, logged), down to where it is no candidate any more, then dense from there
uint32_t vka_tex_first_level;   // the frame replay: the captured image's first level (a sparse texture that left its finest ones out; the capture has no page tables to decide that from)
vka_img *img_create(const tex_t *t, const vka_fmt *f, uint32_t base) {
    if (vka_tex_first_level) return img_create_(t, f, vka_tex_first_level, 0, NULL, NULL);
    uint32_t b = base; uint64_t need = 0; int wlast = 0;   // (the address space the last finer level asked for and did not get: once that much is free, a finer start is tried again, sparse_refresh)
    for (; res_candidate(t, f, b); b++) {
        int why = 0; vka_img *im = img_create_(t, f, b, 1, &why, &need); wlast = why;
        if (im) {
            im->bfloor = b > base ? b : 0; im->bneed = need;   // (0: nothing left out; a later rebase may go finer)
            if (b > base) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) { char st[256]; vks_stats(st, sizeof st);
                VRED("sparse texture serial %llu %ux%u layers %u format %#x: levels %u-%u left out, %s (%s)", (unsigned long long)t->serial, t->d.width, t->d.height,
                     im->layers, t->d.format, base, b - 1, need == UINT64_MAX ? "over the sparse image limit" : "the sparse address space is full", st); } }
            return im;
        }
        if (why != 1 || !sparse_sampled(t, f)) {
            // Dense from the original base. A transient refusal at this level can follow a permanent
            // limit on a finer one. Do not carry that limit over to the dense fallback.
            need = 0; b = base; break;
        }
    }
    uint32_t bd = sparse_sampled(t, f) ? dense_floor(&t->d, &t->L, b) : b;   // (at most DM_VK_SPARSE_DENSE_MB from there)
    if (bd > b) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
        VRED("sparse texture serial %llu %ux%u layers %u format %#x: no residency image; dense from level %u (levels %u-%u left out: %.0f MiB from level %u, %.0f MiB from level %u, DM_VK_SPARSE_DENSE_MB)",
             (unsigned long long)t->serial, t->d.width, t->d.height, t->L.layers, t->d.format, bd, b, bd - 1, dense_bytes(&t->d, &t->L, b) / 1048576.0, b, dense_bytes(&t->d, &t->L, bd) / 1048576.0, bd); }
    int capped = bd > b; b = bd;
    vka_img *im = img_create_(t, f, b, 0, NULL, NULL);
    // dcap only when residency is not to be tried again (a transient refusal, 2, retries it at the next finer start: sparse_refresh does not clamp it)
    if (im) { im->bfloor = b > base ? b : 0; im->bneed = need; im->dcap = (uint8_t)(capped && wlast != 2); }
    if (im && b > base && !capped) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
        VRED("sparse texture serial %llu %ux%u format %#x: dense from level %u (levels %u-%u left out: %s)", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, b, base, b - 1, need == UINT64_MAX ? "over the sparse image limit" : "the sparse address space is full"); }
    return im;
}
static VkResult image_create_(const vka_img *im, const void *next, VkImageCreateFlags fl, VkImage *out) {
    VkImageFormatListCreateInfo fli = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .pNext = next, .viewFormatCount = im->nvf, .pViewFormats = im->vf};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = im->nvf ? &fli : next, .flags = fl,
        .imageType = im->d.target == NVN_TEXTURE_TARGET_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, .format = im->f.vk, .extent = {im->w, im->h, im->depth},
        .mipLevels = im->levels, .arrayLayers = im->layers, .samples = (VkSampleCountFlagBits)im->samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = im->usage};
    if (im->samples > 1 && (V.sample_pos_depth & im->samples) && (im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) && V.driver_id != VK_DRIVER_ID_MESA_TURNIP) ci.flags |= VK_IMAGE_CREATE_SAMPLE_LOCATIONS_COMPATIBLE_DEPTH_BIT_EXT;   // (vka_dev.c sample_pos_depth)
    return vk.vkCreateImage(V.dev, &ci, NULL, out);
}
// DM_VK_D16_ARRAY_UBWC=1 (read once, so an image moved in memory is made as before): D16 arrays keep their compression on the Adreno 740 too (vka_fmtlist.h)
VkResult image_create_handle(const vka_img *im, VkImage *out) {
    _Static_assert(VKFL_D16 == VK_FORMAT_D16_UNORM && VKFL_USAGE_SAMPLED == VK_IMAGE_USAGE_SAMPLED_BIT && VKFL_USAGE_DEPTH == VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, "vka_fmtlist.h depth arrays");
    static int keep = -1; if (keep < 0) keep = VKA_ENV("DM_VK_D16_ARRAY_UBWC", 0);
    if (keep || !V.comp_ctl || V.driver_id != VK_DRIVER_ID_MESA_TURNIP || !vkfl_turnip_depth_array(V.props.deviceID, (uint32_t)im->f.vk, im->layers, (uint32_t)im->usage))
        return image_create_(im, NULL, im->cflags, out);
    static _Atomic int once; if (!atomic_exchange(&once, 1)) VLOG("a %ux%u D16 depth array of %u layers made without compression (Turnip, Adreno 740: sampled after depth writes; DM_VK_D16_ARRAY_UBWC=1 keeps it)", im->w, im->h, im->layers);
    VkImageCompressionControlEXT cc = {VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT, .flags = VK_IMAGE_COMPRESSION_DISABLED_EXT};
    return image_create_(im, &cc, im->cflags, out);
}
// Zeros without memory (DM_VK_ZSHARE_BIND_MB, live: images made from then on): a zero-shared image of at least that many MiB of storage takes no zeroed allocation of its create
// info's size either. It is a sparse-binding image whose every piece is bound to one 4 MiB block of zeros (vka_sparse.c vks_zero). Mario Kart World's three such allocations
// (342, 341 and 172 MiB, zeroed by the kernel on the replay thread: 31 to 110 ms of a frame each) go: 1 GiB more
// stays free on the Thor, at the same speed. The driver's compression is off for it: compressed, the pages of its
// metadata would be the pages of its texels. For the same reason its first use does not clear it (img_first_use): the block holds zeros. That relies on the layout change
// from UNDEFINED leaving uncompressed memory as it is, which Turnip does and Vulkan does not promise, so only Turnip gets it. 1 = made (im->img, im->m, *mr)
static int img_zero_bound(vka_img *im, uint64_t storage, VkMemoryRequirements *mr) {
    double mb = VKA_ENVF("DM_VK_ZSHARE_BIND_MB", vka_auto_zero_bind_mb(V.driver_id, V.props.deviceID));
    if (mb <= 0 || !V.zero_bind || V.driver_id != VK_DRIVER_ID_MESA_TURNIP || im->f.kind >= 3 || (double)storage < mb * 1048576.0 || vks_va_free() < 16ull << 30) return 0;   // (the address space: enough left for the game's sparse textures)
    VkImageCompressionControlEXT cc = {VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT, .flags = VK_IMAGE_COMPRESSION_DISABLED_EXT};
    if (image_create_(im, &cc, (im->cflags & ~(VkImageCreateFlags)VK_IMAGE_CREATE_ALIAS_BIT) | VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_ALIASED_BIT, &im->img)) { im->img = VK_NULL_HANDLE; return 0; }
    vk.vkGetImageMemoryRequirements(V.dev, im->img, mr);
    if (vks_va_take(mr->size)) {
        if ((im->m.zb = vks_zero(im->img, mr))) { im->m.z = 1; im->m.size = mr->size; return 1; }
        vks_va_give(mr->size);
    }
    vk.vkDestroyImage(V.dev, im->img, NULL); im->img = VK_NULL_HANDLE; return 0;
}
// res: a sparse residency image; *why (with res, on NULL): 1 = out of sparse space (*need = UINT64_MAX for a permanent per-image limit), 2 = refused otherwise (a dense one may be made), 3 = the format has no sparse
// residency at this shape (a dense one may be made)
static vka_img *img_create_(const tex_t *t, const vka_fmt *f, uint32_t base, int res, int *why, uint64_t *need) {
    const nvn_texdesc *d = &t->d;
    if (d->target == NVN_TEXTURE_TARGET_BUFFER) { VRED_ONCE("texture buffers are not images yet (first: serial %llu)", (unsigned long long)t->serial); return NULL; }
    vka_img *im = calloc(1, sizeof *im);
    if (!im) { if (why) *why = 2; return NULL; }
    im->serial = t->serial; im->mem = t->mem; im->d = *d; im->L = t->L; im->f = *f; im->refs = 1;
    im->last_frame = vka_frame();
    img_used(im);
    int is3d = d->target == NVN_TEXTURE_TARGET_3D, is1d = d->target == NVN_TEXTURE_TARGET_1D || d->target == NVN_TEXTURE_TARGET_1D_ARRAY;
    im->w = d->width ? d->width : 1; im->h = is1d ? 1 : d->height ? d->height : 1; im->depth = is3d ? (d->depth ? d->depth : 1) : 1;
    uint32_t vstride = 0;
    int is_vid = dm_codec_is_video_mem(im->mem, im->L.size, &vstride);
    if (is_vid) {
        im->is_video = 1;
        im->d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
        if (!im->d.stride) im->d.stride = vstride ? vstride : 7680;
        VLOGQ(tex, "video texture serial %llu %ux%u: mem=%p size=%llu is_vid=%d vstride=%u flags=%#x",
             (unsigned long long)im->serial, im->w, im->h, (const void *)im->mem, (unsigned long long)im->L.size, is_vid, im->d.stride, im->d.flags);
    }
    if (!im->d.stride && (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)))
        im->d.stride = nvn_linear_pitch(t);
    if (t->pool && pool_sparse(t->pool)) im->vpool = t->pool;
    im->pool = t->pool; im->pfin = nvn_pool_fin(); im->pgen = nvn_pool_live(t->pool, NULL, NULL);   // (the count first: a pool event in between is seen at the next check)
    // 1D and 1D-array textures are one-row 2D / 2D-array images: the translator declares every such read as a 2D one (no Dim1D in any DKB module),
    // and Vulkan has no 2D view of a 1D image, so a 1D image read as unbound
    im->layers = is3d ? 1 : t->L.layers ? t->L.layers : 1; im->levels = d->levels ? d->levels : 1; im->samples = d->samples > 1 ? (uint32_t)d->samples : 1;
    if (base >= im->levels || is3d) base = 0;
    im->base = base; im->levels -= base; im->w = im->w >> base ? im->w >> base : 1; im->h = im->h >> base ? im->h >> base : 1;
    im->aspect = aspect_of(f->kind);
    if (!res && !is3d && vklr_half_map(VKA_ENV("DM_VK_RAM_SAVER", 0), g_imkind && im->aspect == VK_IMAGE_ASPECT_DEPTH_BIT, im->w, im->h, im->levels, im->layers, im->samples)) {
        im->half = 1; im->w /= 2; im->h /= 2;
        VLOGQ(tex, "texture serial %llu: a %ux%u shadow map at half size (RAM saver Strong)", (unsigned long long)im->serial, d->width, d->height);
    }
    VkFormatFeatureFlags ff = feats(f->vk);
    VkImageUsageFlags u = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) u |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if ((ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) && !compressed(f)) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if ((ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && (d->flags & NVN_TEXTURE_FLAGS_IMAGE)) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    // Views in another format: only an 8-bit / BC / ASTC UNORM image as its sRGB twin (NVN sRGB formats are stored as UNORM, and UNORM textures have sRGB views; the
    // only reinterpretation DKB's level makes). A two-entry format list instead of a bare MUTABLE_FORMAT keeps Adreno's UBWC compression on the image; every other image
    // takes views of its own format only
    // DM_VK_UBWC=0: every colour image MUTABLE_FORMAT without a list, as before (any view format; no UBWC on Adreno)
    int ubwc = VKA_ENV("DM_VK_UBWC", 1);   // live: images made from now on
    VkFormat alt = f->kind == 0 && srgb_twin(f->vk) != f->vk ? srgb_twin(f->vk) :
                   f->kind == 0 && raw_unorm_twin(f->vk) != f->vk ? raw_unorm_twin(f->vk) : VK_FORMAT_UNDEFINED;
    im->fl = (vkfl){0};
    if (ubwc && f->kind <= 2) { VkFormat x[VKFL_MAX]; pthread_mutex_lock(&g_vlmu); im->fl.nx = vl_formats(f->vk, im->w, im->h, (d->flags & NVN_TEXTURE_FLAGS_IMAGE) != 0, x, VL_PER_IMAGE); pthread_mutex_unlock(&g_vlmu); for (int k = 0; k < im->fl.nx; k++) im->fl.x[k] = (uint32_t)x[k]; }   // learned view formats
    if (ubwc) im->fl.alt = (uint32_t)alt; else im->fl.any = f->kind <= 2;
    uint32_t fls[2 + VKFL_MAX]; int nfl = ubwc ? vkfl_entries(&im->fl, (uint32_t)f->vk, fls) : 0;   // (own format first, no UNDEFINED entry)
    VkImageCreateFlags fl = nfl || im->fl.any ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    // A texture with image intent whose own format has no storage use (RGB9E5, R11G11B10 on some drivers) but a listed view format has (R32_UINT): storage use through
    // that view (EXTENDED_USAGE); views in formats without it leave storage out (vka_view)
    if (!(u & VK_IMAGE_USAGE_STORAGE_BIT) && (d->flags & NVN_TEXTURE_FLAGS_IMAGE) && ubwc && f->kind <= 2)
        for (int k = 0; k < im->fl.nx; k++) if (feats((VkFormat)im->fl.x[k]) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) { u |= VK_IMAGE_USAGE_STORAGE_BIT; fl |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT; break; }
    if (!res && !is3d && !is1d && im->w == im->h && im->layers >= 6 && im->layers % 6 == 0 && im->samples == 1) fl |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    uint32_t rtw = 0, rth = 0, rtd = 0; int ntl = res ? nvn_tex_sparse_tiles(d, &rtw, &rth, &rtd) : 0;
    VkImageType it = is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    VkImageFormatListCreateInfo fli = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = (uint32_t)nfl, .pViewFormats = (const VkFormat *)fls};
    VkDeviceSize res_max = 0;
    if (res) {   // the format takes sparse residency at this shape, with the usage it would have (storage use dropped: sampled sparse textures have none)
        VkImageFormatProperties sp = {0}; uint32_t nsp = 0;
        VkImageCreateFlags sfl = fl | VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;
        int gpu = !sparse_sampled(t, f);   // (sparse_gpu: drawn into, so its attachment and storage use stay, or no residency image)
        if (!gpu) u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;
        VkResult r1 = image_query(f->vk, it, u, sfl, nfl ? &fli : NULL, &sp), r2 = r1;
        if (r1 && !gpu) { u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; r2 = image_query(f->vk, it, u, sfl, nfl ? &fli : NULL, &sp); }
        if (!r2 && sp.maxArrayLayers >= im->layers && sp.maxMipLevels >= im->levels)
            vk.vkGetPhysicalDeviceSparseImageFormatProperties(V.pd, f->vk, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, u, VK_IMAGE_TILING_OPTIMAL, &nsp, NULL);
        if (!nsp || ntl <= (int)base) {   // logged once per VkFormat (up to 8 formats), with what refused it
            static _Atomic int seen[8]; int k = 0; for (; k < 8; k++) { int e = 0; if (atomic_compare_exchange_strong(&seen[k], &e, (int)f->vk) || e == (int)f->vk) break; }
            static _Atomic int logged[8]; if (k < 8 && !atomic_exchange(&logged[k], 1))
                VRED("VkFormat %d (serial %llu): no sparse residency at %ux%u x%u levels %u: format query %d/%d (layers %u levels %u), %u sparse format properties, usage %#x, flags %#x%s, NVN tiled levels %d from %u: dense images instead",
                     f->vk, (unsigned long long)t->serial, im->w, im->h, im->layers, im->levels, r1, r2, sp.maxArrayLayers, sp.maxMipLevels, nsp, u, sfl, nfl ? " (format list)" : "", ntl, base);
            *why = 3; free(im); return NULL; }
        res_max = sp.maxResourceSize;
        if (im->w > sp.maxExtent.width || im->h > sp.maxExtent.height ||
            !res_fits(im->w, im->h, im->levels, im->layers, f->bw, f->bh, f->bpb, res_max)) {
            *why = 1; *need = UINT64_MAX; free(im); return NULL;
        }
        fl = sfl;
    }
    // A 3D texture is drawn into slice by slice (NVN render target views of its slices, or all of them layered): 2D / 2D-array views of slices need this (Vulkan 1.1 maintenance1)
    if (is3d && (u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) fl |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    // Zero-shared images (below): a large GPU-content image the caller makes (g_zwant: vka_tex_get, its content ST_ZERO) is made to alias the zeroed memory of its create info
    int zs = g_zwant && VKA_ENV("DM_VK_ZSHARE", 1) && vkz_candidate(t->L.size, (uint64_t)(VKA_ENVF("DM_VK_ZSHARE_MB", 4.0) * 1048576.0),
                                                                    vkz_max(f->kind >= 3, V.driver_id == VK_DRIVER_ID_MESA_TURNIP, (int64_t)VKA_ENVF("DM_VK_ZSHARE_MAX_MB", -1.0)), res, im->samples, is3d, compressed(f),
                                                                    (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_DISPLAY)) != 0);
    if (zs) fl |= VK_IMAGE_CREATE_ALIAS_BIT;
    VkImageFormatProperties ip;
    // The sparse path already checked the exact usage and view formats.
    if (is3d && !res && V.slice_views && !image_query(f->vk, it, u, fl | VK_IMAGE_CREATE_2D_VIEW_COMPATIBLE_BIT_EXT, nfl ? &fli : NULL, &ip)) fl |= VK_IMAGE_CREATE_2D_VIEW_COMPATIBLE_BIT_EXT;   // (view_of: a slice read as a 2D texture)
    for (int k = 0; !res && k < 3 && image_query(f->vk, it, u, fl, nfl ? &fli : NULL, &ip); k++)
        u &= k == 0 ? ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT : ~(VkImageUsageFlags)(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    im->usage = u; im->cflags = fl; im->nvf = (uint32_t)nfl; memcpy(im->vf, fls, sizeof im->vf);   // (fls: 2 + VKFL_MAX entries, as vf)
    VkMemoryRequirements mr;
    int zb = zs && img_zero_bound(im, t->L.size, &mr);
    VkResult r = zb ? VK_SUCCESS : image_create_handle(im, &im->img);
    if (r && res) { VRED_ONCE("sparse residency image of serial %llu: vkCreateImage %d: dense images instead", (unsigned long long)t->serial, r); *why = 2; free(im); return NULL; }
    if (r) { VRED("texture serial %llu %ux%ux%u format %#x (VkFormat %d) levels %u layers %u samples %u: vkCreateImage %d", (unsigned long long)t->serial, im->w, im->h, im->depth, d->format, f->vk, im->levels, im->layers, im->samples, r); free(im); return NULL; }
    if (!zb) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (mt == UINT32_MAX) mt = vka_mem_type(mr.memoryTypeBits, 0, 0);
    if (g_ahead_probe) {   // (only the memory it will need is asked: big_ahead_probe)
        if (mt != UINT32_MAX) vka_imem_ahead_want(t->serial, im->img, mt, &mr);
        vk.vkDestroyImage(V.dev, im->img, NULL); free(im); return NULL;
    }
    if (res) {   // no memory of its own: tiles bound as the page table maps them (vks_tile), the rest now (vks_new)
        int ok = mt != UINT32_MAX && mr.alignment && 0x10000 % mr.alignment == 0;
        if (ok && (mr.size > res_max || !vks_va_take(mr.size))) {
            vk.vkDestroyImage(V.dev, im->img, NULL); free(im);
            *why = 1; *need = mr.size > res_max ? UINT64_MAX : mr.size; return NULL;
        }
        if (ok && !(im->rs = vks_new(im->img, mt, im->w, im->h, im->levels, im->layers, rtw, rth, (uint32_t)ntl - base))) { vks_va_give(mr.size); ok = 0; }
        else if (!ok) VRED_ONCE("sparse residency image of serial %llu: memory alignment %llu, type %u: dense images instead", (unsigned long long)t->serial, (unsigned long long)mr.alignment, mt);
        if (!ok) { vk.vkDestroyImage(V.dev, im->img, NULL); free(im); *why = 2; return NULL; }
        im->va = mr.size; im->rs_tw = rtw; im->rs_th = rth; im->bytes = 0;
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32) { char st[256]; vks_stats(st, sizeof st);
            VLOGQ(tex, "sparse residency image: serial %llu %ux%u layers %u levels %u+%u format %#x, tiles %ux%u, %u levels by tile, %.0f MiB of address space (%s)", (unsigned long long)t->serial, im->w, im->h,
                 im->layers, base, im->levels, d->format, rtw, rth, vks_tiled(im->rs), mr.size / 1048576.0, st); }
        return im;
    }
    int fresh = 0;
    if (zb) {}   // (its zeros are bound already)
    else if (zs && mt != UINT32_MAX) {   // the key: the whole create info (ALIAS_BIT in its flags), the format list, the memory type and requirements (images that may alias consistently)
        struct { VkImageCreateFlags fl; VkFormat f; VkImageType it; uint32_t w, h, dp, lv, ly, sm; VkImageUsageFlags u; uint32_t mt, nfl; VkFormat fls[6]; VkDeviceSize size, al; } k;
        memset(&k, 0, sizeof k);
        k.fl = fl; k.f = f->vk; k.it = it; k.w = im->w; k.h = im->h; k.dp = im->depth; k.lv = im->levels; k.ly = im->layers; k.sm = im->samples; k.u = u; k.mt = mt; k.size = mr.size; k.al = mr.alignment;
        if (nfl) { k.nfl = (uint32_t)nfl; memcpy(k.fls, fls, (size_t)nfl * sizeof *fls); }
        if ((r = vka_imem_bind_zero(im->img, mt, &mr, &k, (uint32_t)sizeof k, &im->m, &fresh))) zs = 0;   // (refused: the image's own memory, as before)
        else if (!im->m.z) zs = 0;   // (the table had no room: the allocation is its own)
    } else zs = 0;
    if (!zb && !im->m.dm && (r = vka_imem_bind_kind(im->img, mt, &mr, g_imkind, &im->m))) {   // a run of a shared block, or a dedicated allocation (vka_imgmem.c)
        VRED("texture serial %llu: %llu bytes of image memory not allocated (%d; %.0f MiB in %d images, %llu image allocations, at most %u allocations)", (unsigned long long)t->serial,
             (unsigned long long)mr.size, r, g_img_bytes / 1048576.0, g_nlive, (unsigned long long)vka_imem_allocations(), V.props.limits.maxMemoryAllocationCount);
        vk.vkDestroyImage(V.dev, im->img, NULL); free(im); return NULL;
    }
    if (zs) {   // its bytes are the shared allocation's, counted once (vka_tex_mem)
        im->bytes = 0; if (fresh) vka_mem_grew(mr.size);
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32)
            VLOGQ(tex, "zero-shared image: texture serial %llu %ux%u layers %u levels %u format %#x flags %#x: %.1f MiB of zeroed memory %s (memory of its own at its first write)", (unsigned long long)t->serial,
                 im->w, im->h, im->layers, im->levels, d->format, d->flags, mr.size / 1048576.0, zb ? "read from one small block" : fresh ? "made for its create info" : "shared with images of the same create info");
    } else { im->bytes = mr.size; g_img_bytes += mr.size; vka_mem_grew(mr.size); }
    img_made(im->bytes ? im->bytes : fresh ? mr.size : 0);  // count a zero-shared allocation only once
    made_note((uint64_t)(uintptr_t)t->mem, im->w, im->h, im->layers, im->levels, d->format, d->flags, mr.size);
    if (mr.size >= (VkDeviceSize)(VKA_ENVF("DM_VK_BIGIMG_MB", 64.0) * 1048576.0)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32)   // large images, for memory walls
        VLOGQ(tex, "large image: texture serial %llu %ux%ux%u layers %u levels %u (base %u) samples %u format %#x target %d flags %#x: %.1f MiB of image memory (storage %.1f MiB at %p, pool flags %#x)",
             (unsigned long long)t->serial, im->w, im->h, im->depth, im->layers, im->levels, im->base, im->samples, t->d.format, t->d.target, t->d.flags, mr.size / 1048576.0,
             t->L.size / 1048576.0, (void *)t->mem, pool_flags(t->pool)); }
    { VkBuffer sb; VkDeviceSize so;   // could the image be bound on its storage's own pool memory (HANDOFF "pool-aliased images")? Measured only (vka_tex_alias_stats)
      im->pool_fit = t->mem && V.guest_type < 32 && (mr.memoryTypeBits >> V.guest_type & 1) && mr.size <= t->L.size && vka_addr((uintptr_t)t->mem, t->L.size ? t->L.size : 1, &sb, &so, NULL)
                     && mr.alignment && so % mr.alignment == 0; }
    if ((u & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && im->w >= 1024 && im->levels == 1 && im->layers == 1) { static int n; if (n++ < 6)   // UBWC shows as room for its metadata
        VLOGQ(tex, "target %ux%u VkFormat %d%s: %llu bytes (%.2f a texel)", im->w, im->h, f->vk, nfl ? " (format list)" : fl ? " (mutable)" : "", (unsigned long long)mr.size, (double)mr.size / ((double)im->w * im->h)); }
    return im;
}
// DM_VK_ID_LOG=<first ID> with DM_VK_ID_LOG_N=<count, default 16> (diagnostic, live, 0 = off): `id log:` lines for the texture IDs first .. first + count - 1: each
// registration (serial, shape, storage), each pool-slot write (why, and the view it got), and for the serials registered under them the image's first content
// (storage_mode) and its first GPU write. Tells whether a frame that read 0 through such a slot had the null view or an image whose content came later
// (docs/reference/rendering.md "Textures read only through the pool were never made", Open). The last 64 such serials are watched
static _Atomic uint64_t g_idlog_ser[64];
static _Atomic unsigned g_idlog_k;
int idlog_id(int id) { int a = VKA_ENV("DM_VK_ID_LOG", 0); return a > 0 && id >= a && id < a + VKA_ENV("DM_VK_ID_LOG_N", 16); }
void idlog_watch(uint64_t serial) { atomic_store(&g_idlog_ser[atomic_fetch_add(&g_idlog_k, 1) & 63], serial); }
int idlog_serial(uint64_t serial) {
    if (!serial || VKA_ENV("DM_VK_ID_LOG", 0) <= 0) return 0;
    for (int i = 0; i < 64; i++) if (atomic_load(&g_idlog_ser[i]) == serial) return 1;
    return 0;
}
uint64_t g_st_up[4], g_reup;
// Time and bytes of uploads from guest memory (deswizzle / row copy into scratch and the copy commands), on the replay thread: the [longframe] line's "texture uploads ... MB / ms"
// (hle_nvn.c mtl_upload_ns_take, mtl_upload_bytes; stubs that said 0 until 2026-11-03)
_Atomic uint64_t g_up_ns, g_up_bytes, g_row_reups;
uint64_t mtl_upload_ns_take(void) { return atomic_exchange(&g_up_ns, 0); }
uint64_t mtl_upload_bytes(void) { return atomic_load(&g_up_bytes); }
// New images (vka_tex_get: the search for one to share, the cache's prune, the image, its memory and its first content, the uploads above included), cumulative: the
// [longframe] line's "new images" (vka_perf.c mtl_frame_extra), which tells a frame of many first texture uses from one of slow uploads
static _Atomic uint64_t g_new_ns, g_new_n;
void vka_tex_new_stats(uint64_t *n, uint64_t *ns) { *n = atomic_load_explicit(&g_new_n, memory_order_relaxed); *ns = atomic_load_explicit(&g_new_ns, memory_order_relaxed); }
// That time split, and the major page faults the thread took in it (2026-11-24): the cache's prune, the storage scan that picks the image's mode (first_mode: the first
// read of the texture's bytes, so a file-backed or swapped pool's pages come back here), the image and its memory (img_create); the rest is the first content. In a play
// session of Ocarina of Time on the AYN Thor the copies were 3.7 ms of the 34 ms nine new images took, and 102 of 170 ms in a frame of 517: which part the rest was the
// line could not say. The faults are this thread's own (getrusage RUSAGE_THREAD), where the [longframe] line's "page faults" are the process's
static _Atomic uint64_t g_new_prune_ns, g_new_scan_ns, g_new_img_ns, g_new_maj;
void vka_tex_new_split(uint64_t out[4]) {
    out[0] = atomic_load_explicit(&g_new_prune_ns, memory_order_relaxed); out[1] = atomic_load_explicit(&g_new_scan_ns, memory_order_relaxed);
    out[2] = atomic_load_explicit(&g_new_img_ns, memory_order_relaxed); out[3] = atomic_load_explicit(&g_new_maj, memory_order_relaxed);
}
static inline uint64_t thr_majflt(void) { struct rusage u; return getrusage(RUSAGE_THREAD, &u) ? 0 : (uint64_t)u.ru_majflt; }
static inline uint64_t thr_minflt(void) { struct rusage u; return getrusage(RUSAGE_THREAD, &u) ? 0 : (uint64_t)u.ru_minflt; }
_Atomic uint64_t g_new_min;   // the replay thread's minor faults in new images' time (first touches: staging, file-backed storage mapped again)
// Only during first content in a grouped draw. The storage scan can be the first read, or, when it
// needs no bytes, the early edge hash or the upload. All three run under g_tmu.
static _Thread_local int g_group;
struct touch_state g_touch;
// Replay-thread faults in the storage scan and first content, excluding image creation between them.
static void touch_faults(int begin) {
    static struct rusage a;
    static int ok;
    if (begin) { ok = !getrusage(RUSAGE_THREAD, &a); return; }
    struct rusage b;
    if (ok && !getrusage(RUSAGE_THREAD, &b)) {
        g_touch.maj += b.ru_majflt - a.ru_majflt;
        g_touch.min += b.ru_minflt - a.ru_minflt;
    }
}
// The guest can unmap storage while replay probes it. Only a private copy can be scanned in place.
static int mem_any_mapped(const uint8_t *c, const tex_t *t) {
    first_read();
    if (c != t->mem) return mem_any(c, t->L.size);
    static uint8_t buf[128 * 1024];   // storage_mode holds g_tmu
    for (size_t off = 0; off < t->L.size; ) {
        size_t len = t->L.size - off;
        size_t chunk = off ? sizeof buf : 4096;   // a nonzero first page ends the scan
        if (len > chunk) len = chunk;
        dm_guest_read_mapped(buf, (uintptr_t)c + off, len);
        if (mem_any(buf, len)) return 1;
        off += len;
    }
    return 0;
}
// Switch 2 (NVN2) memory is coherent: the driver's FlushMappedRange / FlushTexels are bare returns, so the GPU reads what the CPU stored, flushed or not. A texture whose first
// use is a sample (a texture ID written into the sampled table: write_tex / id_view, g_first_sampled) that the GPU has not written holds what its storage holds, whatever its
// format. So on NVN2 an uncompressed texture in a pool the CPU can write is taken from its storage (tracked: re-uploaded when the CPU writes its pages, flushed or uncached pools
// too) when its first use is a sample, unless an image the GPU drew into already lies over the same storage (a render target sampled through another texture object keeps the GPU's
// content; one drawn only later is not seen here, and its draw ends the tracking: gpu_owned). Storage still all zero is tracked too: a later texture object of the same shape over a
// reused slot shares this image (same_shape) and never has a first use of its own, so the CPU's later fill must reach it through the tracking. The sampled table's descriptors are
// written for every dirty registered ID at each submission (vka_tex_prepare → write_tex), so a render target registered for sampling counts as sampled first when its draw comes later:
// its stale storage is uploaded (what the Switch shows too) until its first draw makes it GPU content.
// Mario Kart World stores its terrain tiles (260x260 R16 height, RG8 material, RGBA8 and R11G11B10F colour, 68x68 RGBA16; MINIMAL_LAYOUT, one CPU_CACHED | GPU_CACHED pool,
// flags 0x24) into reused slots before nvnTextureInitialize and never flushes them: as zero images its ground beside the roads came out flat and untextured. A texture first used
// as an attachment, a copy destination or a shader image stays GPU content. The rule and the finding follow kartnative (pahorema/kartnative, MIT: "Switch 2: uncompressed storage
// the CPU wrote before a texture's first sample"). DM_VK_STORAGE_FIRST_USE=0 turns it off (to measure it)
_Thread_local int g_first_sampled;
static int gpu_image_over(const uint8_t *mem) {   // caller holds g_tmu; images of finalized pools do not count (a new pool may lie at the same address)
    int k; for (vka_img *im = mem ? live_first(mem, &k) : NULL; im; im = live_next(im, mem, &k)) if (im->mem == mem && im->gpu_owned && !img_pool_dead(im)) return 1;
    return 0;
}
static int plain_content(const tex_t *t, const vka_fmt *f, unsigned pf) {   // an uncompressed texture the CPU can reach and no GPU-drawn image lies over
    const nvn_texdesc *d = &t->d;
    if (!t->pool || t->has_layout || compressed(f) || f->kind >= 3) return 0;
    if (pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) return 0;
    if (d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) return 0;
    return !gpu_image_over(t->mem);
}
static int nvn2_sampled_content(const tex_t *t, const vka_fmt *f, unsigned pf, int sampled) {
    static int on = -1; if (on < 0) on = VKA_ENV("DM_VK_STORAGE_FIRST_USE", 2) != 0 && vka_nvn2();   // (vka_nvn2: captures too)
    return on && sampled && plain_content(t, f, pf);
}
static void gpr_gone(vka_img *im) { gpr_del(&g_gpr, im); }
static void gpr_note(vka_img *im) { if (im->live_ix) gpr_add(&g_gpr, im); }   // (live_del takes it out)
static uint64_t gpr_drawn(vka_img *im) { return im->refs && im->gpu_owned && !img_pool_dead(im) ? im->gpu_last : 0; }   // (refs 0: parked, its texture finalized: the storage is another texture's)
static uint64_t gpu_drawn_over(const uint8_t *mem, uint64_t n, const vka_img *self) { return gpr_newest(&g_gpr, mem, n, self, gpr_drawn); }   // caller holds g_tmu
// The CPU wrote the storage of an image followed with no profile key: 1 = the GPU drew over that storage, through another texture, after the image's last upload. The storage does
// not hold what was drawn, so nothing is uploaded and the image stops following. In the submission of that upload (up_rp) a draw came after it: one before it would have kept the
// image from following. Caller holds g_tmu
int follow_ends(vka_img *im) {
    if (!im->follow || gpu_drawn_over(im->mem, im->L.size, im) < im->up_rp) return 0;
    im->track = im->follow = 0; im->mode = ST_FILL;
    static uint64_t n; if (n++ < 8) VLOGQ(tex, "texture serial %llu %ux%u format %#x: the GPU drew over its storage after its last upload: it no longer follows the storage", (unsigned long long)im->serial, im->w, im->h, im->d.format);
    return 1;
}
// Whether a sampled texture's storage is its content with no profile key: a block-compressed one is no render target itself (a target drawn over its storage makes it
// GPU content: gpu_image_over, block_copy), and an uncached pool or a range flushed with nvnMemoryPoolFlushMappedRange is what the CPU published. A Switch 1
// uncompressed texture in a cached pool with no such flush cannot be told from a target not drawn yet: it is followed from what its storage holds until the GPU draws over it
// (follow_ends). Other untracked images may start following on a flush (flush_drain_locked)
static int cpu_storage(const tex_t *t, int comp, unsigned pf) {
    int rule = VKA_ENV("DM_VK_STORAGE_FIRST_USE", 2);   // 1: without the uncompressed texture in a cached pool that nothing flushed
    return rule != 0 && (rule == 2 || comp || (pf & NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED) || nvn_flushed(t->mem, t->L.size));
}
static uint64_t g_nvn2_first[2];   // textures taken from their storage at a first sample (nvn2_sampled_content): [0] with data, [1] storage all zero (tracked from zeros)
int g_follow;   // (under g_tmu) stop following on a later GPU draw over this storage
static int storage_mode(const tex_t *t, const uint8_t *c, const vka_fmt *f, int cpuw, int sampled) {   // c: the storage's content as the GPU will see it (t->mem or gw_content's copy)
    const nvn_texdesc *d = &t->d; g_follow = 0;
    if (!t->mem || d->samples > 1 || f->kind >= 3 || d->target == NVN_TEXTURE_TARGET_BUFFER) return ST_ZERO;
    // A sparse virtual pool's texture: a sampled one holds what the CPU wrote into the physical pages mapped behind it (streamed textures), read
    // through the page table and uploaded again when its mappings or those pages change (ST_SPARSE); render targets and images are GPU content. Its address is reserved, inaccessible
    // memory where nothing is mapped (no host alias on Android), so mem_any and the other checks below must not read it
    int sp = 0; unsigned pf = 0; if (t->pool && !nvn_pool_live(t->pool, &pf, &sp)) return ST_ZERO;   // a finalized pool: its memory may be unmapped (treg_dead)
    if (sp) return sparse_sampled(t, f) ? ST_SPARSE : ST_ZERO;
    int linear = (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0, comp = compressed(f);
    int is_vid = t->mem && dm_codec_is_video_mem(t->mem, t->L.size, NULL);
    int want = ST_ZERO;
    if (cpuw || t->has_layout) want = ST_TRACK;
    else if (linear && t->pool) want = ST_TRACK;
    else if (is_vid) want = ST_TRACK;
    // SPARSE only says that a virtual pool may map the texture page by page. In any other pool it is an ordinary texture: Everspace (Unreal) sets it on every streamed one and
    // writes them after their first draw; filled once, they kept the all-zero blocks of before (magenta rocks, white particles)
    else if (comp && !(d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE)) && !((d->flags & NVN_TEXTURE_FLAGS_SPARSE) && (pf & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) && mem_any_mapped(c, t)) want = ST_TRACK;
    // A first render must keep the other texels and levels, and only a tracked chain is written back for a later copy (mip_store). Switch 1 games that sample it first: the rules below
    else if (d->flags == NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT && d->levels > 1 && d->target == NVN_TEXTURE_TARGET_2D &&
             d->levels <= 16 && (f->bpb == 1 || f->bpb == 2 || f->bpb == 4) &&
             t->L.size <= VKTL_PARK_ONCE_MAX && !d->pkg_layout && !t->L.tileH && !t->L.tileD &&
             (pf & NVN_MEMORY_POOL_FLAGS_CPU_CACHED) && VKA_ENV("DM_VK_STORAGE_FIRST_USE", 2) && (!sampled || vka_nvn2()) && plain_content(t, f, pf)) want = ST_TRACK;
    else if (nvn2_sampled_content(t, f, pf, sampled)) {
        want = ST_TRACK;
        if (LOG_ON(tex) && g_nvn2_first[0] < 4) {
            int any = mem_any_mapped(c, t); uint64_t k = g_nvn2_first[!any]++;
            if (any) VLOGQ(tex, "texture serial %llu %ux%ux%u format %#x pool flags %#x: written by the CPU before its first use, a sample (NVN2): uploaded from its storage, re-uploaded when it changes (%llu so far, %llu more with empty storage)",
                               (unsigned long long)t->serial, d->width, d->height, d->depth, d->format, pf, (unsigned long long)k + 1, (unsigned long long)g_nvn2_first[1]);
        }
    }
    // IMAGE permits stores, but a first read does not make one. Follow coherent storage even
    // when it is still empty. A later GPU write takes ownership, including through an alias.
    else if (sampled && t->pool && (d->flags & NVN_TEXTURE_FLAGS_IMAGE) && !(d->flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) &&
             !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) &&
             ((pf & NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED) || ((pf & NVN_MEMORY_POOL_FLAGS_CPU_CACHED) && vka_nvn2())) &&
             VKA_ENV("DM_VK_STORAGE_FIRST_USE", 2) && !gpu_image_over(t->mem) && !gpu_drawn_over(t->mem, t->L.size, NULL)) {
        want = ST_TRACK;
        g_follow = 1;
    }
    // Profile tex_dirty_upload (upstream Banana Native #549): hle_nvn.c no longer protects a texture's pages at nvnTextureInitialize on Android, so a sampled texture
    // whose storage holds nothing yet is tracked from this first use, and what the CPU writes afterwards is uploaded (before, nvn_ft_poll found it). The guards are
    // those of nvn2_sampled_content and ft_add, which the merged change left out (its review): a texture in a pool (without one pf says nothing, and ft_add never
    // registered it), not linear, and no GPU-written image over its storage (a render target or copy destination sampled through another texture: its storage is
    // stale, and an upload would replace what the GPU drew). A compressed texture stays in: with empty storage it is uploaded from its (zero) storage either way
    // (vka_tex_new, Vulkan cannot clear it), a GPU copy into it ends its tracking (gpu_owned), and left out, a CPU fill after its first sample would never be seen
    // Every game gets this where the storage is the texture's content by NVN's own rules (cpu_storage), the key adds the rest
    else if (sampled && t->pool && !linear && !(d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE))
             && !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) && !gpu_image_over(t->mem) && (DM_GAME_TEX_DIRTY_UPLOAD || (cpu_storage(t, comp, pf) && !gpu_drawn_over(t->mem, t->L.size, NULL)))) { want = ST_TRACK; g_follow = !DM_GAME_TEX_DIRTY_UPLOAD; }
    else if (!(d->flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) && t->pool && ((pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED)) || nvn_flushed(t->mem, t->L.size))
             && mem_any_mapped(c, t)) want = ST_FILL;
    // No later CPU writes to follow: a pool the CPU cannot access, a virtual pool (its pages are not the storage's), storage outside every tracked pool, or tracking off
    int trk = VKA_ENV("DM_VK_TEX_TRACK", 1) != 0;   // live: textures made from now on
    if (want == ST_TRACK && !is_vid && (!trk || (pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) || !nvn_dirty_span(t->mem, t->L.size))) want = ST_FILL;
    // Diagnostic DM_VK_ZEROLOG=<n>: the first n textures made as zero images whose storage holds data (virtual pools left out: their range may be reserved, inaccessible memory) (what they are, and whether their first use was a sample)
    { int zl = VKA_ENV("DM_VK_ZEROLOG", 0); static _Atomic int nz;
      if (zl > 0 && want == ST_ZERO && !(pf & NVN_MEMORY_POOL_FLAGS_VIRTUAL) && atomic_load(&nz) < zl && mem_any_mapped(c, t) && atomic_fetch_add(&nz, 1) < zl)
          VLOG("zero image over data: serial %llu %ux%ux%u levels %u format %#x target %d flags %#x pool flags %#x layout %d sampled %d cpuw %d gpu over %d",
               (unsigned long long)t->serial, d->width, d->height, d->depth, d->levels, d->format, d->target, d->flags, pf, t->has_layout, sampled, cpuw, gpu_image_over(t->mem)); }
    return want;
}
// Whether a new image starts with no content: zeros, or tracked from storage that is still empty. A GPU-drawn image evicted and made again so has lost what the GPU drew
static int starts_empty(const tex_t *t, int mode) { return mode == ST_ZERO || (mode == ST_TRACK && !mem_any_mapped(t->mem, t)); }   // caller holds g_tmu
uint64_t vka_frame(void);
// ---------- Large images (diagnostic, DM_VK_BIGIMG_MB) ----------
// For each image of at least DM_VK_BIGIMG_MB (default 64; memrun-style runs set 16): its first GPU write (vka_img_written_at: frame and site), the draws that bound it for sampling
// (id_view), and the other textures found over its storage (a texture of the same storage and shape shares the image, same_shape; one of another shape or format gets an image
// of its own, so content drawn through one is not in the other). The ctl stats add the largest ones the GPU has not written (vka_tex_big_stats). Caller holds g_tmu
uint64_t big_min(void) { double mb = VKA_ENVF("DM_VK_BIGIMG_MB", 64.0); return mb > 0 ? (uint64_t)(mb * 1048576.0) : UINT64_MAX; }
static int ranges_meet(const uint8_t *a, uint64_t an, const uint8_t *b, uint64_t bn) { return a && b && a < b + bn && b < a + an; }
static void ovl_add(vka_img *big, uint64_t serial) { if (big->novl < 4) big->ovl[big->novl] = serial; big->novl++; }
static void big_note(vka_img *im, const tex_t *t) {   // a new image of texture t
    uint64_t mn = big_min(); static _Atomic int nl;
    if (!t->mem || mn == UINT64_MAX) return;
    for (int i = 0; i < g_nbig; i++) { vka_img *b = g_big[i];
        if (b == im || !ranges_meet(b->mem, b->L.size, t->mem, t->L.size)) continue;
        ovl_add(b, t->serial);
        if (atomic_fetch_add(&nl, 1) < 32) VLOGQ(tex, "large image serial %llu (%ux%u format %#x, storage %p+%#llx): texture serial %llu %ux%ux%u layers %u format %#x flags %#x target %d over its storage (%p+%#llx), an image of its own%s",
            (unsigned long long)b->serial, b->w, b->h, b->d.format, (const void *)b->mem, (unsigned long long)b->L.size, (unsigned long long)t->serial, t->d.width, t->d.height, t->d.depth, t->L.layers,
            t->d.format, t->d.flags, t->d.target, (const void *)t->mem, (unsigned long long)t->L.size, im->m.z ? " (zero-shared)" : ""); }
    if (im->m.size < mn) return;
    for (int i = 0; i < g_nlive; i++) { vka_img *o = g_live[i];
        if (o == im || !ranges_meet(o->mem, o->L.size, t->mem, t->L.size)) continue;
        ovl_add(im, o->serial);
        if (atomic_fetch_add(&nl, 1) < 32) VLOGQ(tex, "large image serial %llu (%ux%u format %#x, storage %p+%#llx): made over the storage of texture serial %llu %ux%u format %#x flags %#x (%p+%#llx, %s)",
            (unsigned long long)im->serial, im->w, im->h, im->d.format, (const void *)t->mem, (unsigned long long)t->L.size, (unsigned long long)o->serial, o->w, o->h, o->d.format, o->d.flags,
            (const void *)o->mem, (unsigned long long)o->L.size, o->gpu_owned ? "GPU-written" : "not GPU-written"); }
    if (g_nbig < 64) g_big[g_nbig++] = im;
}
static void big_share(vka_img *im, const tex_t *t) {   // texture t shares im (same storage and shape)
    if (im->m.size < big_min() || t->serial == im->serial) return;
    ovl_add(im, t->serial);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOGQ(tex, "large image serial %llu (%ux%u format %#x): texture serial %llu (format %#x) of the same storage and shape shares it", (unsigned long long)im->serial,
                                                                  im->w, im->h, im->d.format, (unsigned long long)t->serial, t->d.format);
}
void vka_tex_big_stats(char *b, size_t n) {
    uint64_t mn = big_min(); if (n) b[0] = 0;
    if (mn == UINT64_MAX || !n) return;
    pthread_mutex_lock(&g_tmu);
    vka_img *top[8]; int nt = 0, all = 0;
    for (int i = 0; i < g_nlive; i++) { vka_img *im = g_live[i];
        if (im->gpu_owned || im->mode != ST_ZERO || im->from_mem || im->m.size < mn) continue;
        all++;
        int k = nt < 8 ? nt++ : 8; if (k == 8) { if (im->m.size <= top[7]->m.size) continue; k = 7; }
        while (k > 0 && top[k - 1]->m.size < im->m.size) { top[k] = top[k - 1]; k--; }
        top[k] = im; }
    size_t l = (size_t)snprintf(b, n, "large images the GPU has not written: %d", all);
    for (int i = 0; i < nt && l < n; i++) { vka_img *im = top[i];
        l += (size_t)snprintf(b + l, n - l, "; serial %llu %ux%u format %#x %.0f MiB%s, sampled by %u draws, %d refs, %u other textures over its storage", (unsigned long long)im->serial, im->w, im->h, im->d.format,
                              im->m.size / 1048576.0, im->m.z ? " zero-shared" : "", im->nsamp, im->refs, im->novl);
        for (uint32_t k = 0; k < im->novl && k < 4 && l < n; k++) { smap_ent *e = map_get(im->ovl[k]);
            l += (size_t)snprintf(b + l, n - l, "%s%llu%s", k ? " " : " (", (unsigned long long)im->ovl[k], !e || !e->im ? "?" : e->im == im ? "=" : e->im->gpu_owned ? "W" : "-"); }
        if (im->novl && l < n) l += (size_t)snprintf(b + l, n - l, ")"); }
    pthread_mutex_unlock(&g_tmu);
}

// ---------- Zero-shared images ----------
// A large image whose content is the GPU's (ST_ZERO: render targets, copy destinations, shader images) holds zeros until the GPU first writes it, and many engines make such
// targets long before they draw into them, or never: Mario Kart World 1.8.0 keeps four 16384² R8 terrain targets (341 MiB each, flags SPARSE | COMPRESSIBLE, no sparse
// residency for 8-bit formats on the Adreno 840) and about 300 MB of other cleared images that its scene never writes. On the Switch such a texture costs only its pool
// storage. So a new image of at least DM_VK_ZSHARE_MB (default 4; NVN storage bytes) that is dense, single-sampled, not 3D, not block-compressed, not linear and not a display
// texture, made with ST_ZERO content, is created with VK_IMAGE_CREATE_ALIAS_BIT and bound at offset 0 of one zeroed allocation per identical create info (vka_imgmem.c
// vka_imem_bind_zero; Vulkan's "Memory Aliasing": images of identical create info with ALIAS_BIT bound at the same offset read the memory alike). Each image's first use clears
// it to zero behind a full barrier as before (zeros onto zeros, which also sets that image's layout and the driver's compression metadata). Before its first write (vka_tex_own:
// an attachment at render-pass begin, a clear, a copy or blit destination, a buffer-to-image copy, a shader image, a CPU re-upload) it gets memory of its own (img_own): a new
// image of the same texture, cleared to zero in the upload batch (nothing recorded before reads it), swapped in place as img_storage_upgrade does (every serial and view that
// shares it follows; the recording memo and the texture IDs that name it are made again), the old one destroyed after the submission, or once its holders let it go.
// A write that comes without it is logged [RED] (vka_img_written_at). DM_VK_ZSHARE=0 (live: images made from then on): every image has memory of its own, as before
static uint64_t g_zown;
// A depth / stencil image's first content (its zero clear at its first use, img_first_use, or with the memory of its own a zero-shared one gets, img_own) is recorded into
// the submission being recorded when no pass is open there, not into the upload batch: a clear has no staging for the batch to retire. On Turnip (Adreno 840, Mainline
// Turnip v32) a depth image first cleared in the upload batch (another command buffer, earlier on the queue) and then cleared and drawn into with LRZ by a pass right after a
// pass over another depth target lost the device (docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"); with the clear in the pass's own command
// buffer it did not. No valid-usage rule of ours was found broken (queue order, a full barrier at the batch's end), so this is a workaround for the driver, whose cause is
// open; it holds for every driver. DM_VK_DS_FIRST_HERE=0 (live): through the upload batch, as before
static int ds_here(const vka_img *im, VkCommandBuffer cb) { return im->f.kind >= 3 && cb && cb == vka_rp_cb() && !vka_rp_is_open() && VKA_ENV("DM_VK_DS_FIRST_HERE", 1); }
int img_own(vka_img *im, VkCommandBuffer cb) {   // caller holds g_tmu; 1 = im has memory of its own
    if (!im->m.z) return 1;
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.L = im->L;
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // (made with storage use, or upgraded to it)
    VkCommandBuffer ucb = !vka_scr_up && !ds_here(im, cb) && cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE, rc = ucb ? ucb : cb;
    g_imkind = 1;
    vka_img *n = rc ? img_create(&t, &im->f, im->base) : NULL;   // (g_zwant is 0: memory of its own)
    g_imkind = 0;
    if (!n) { if (ucb) vka_up_end();
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("zero-shared image serial %llu %ux%u format %#x: no memory of its own (%.0f MiB%s): its writes go to the memory it shares", (unsigned long long)im->serial,
                                                                      im->w, im->h, im->d.format, im->m.size / 1048576.0, rc ? "" : ", no command buffer");
        return 0; }
    vka_img_barrier(rc, n->img, n->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkImageSubresourceRange rg = {n->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (n->f.kind >= 3) { VkClearDepthStencilValue z = {0, 0}; vk.vkCmdClearDepthStencilImage(rc, n->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    else { VkClearColorValue z = {{0}}; vk.vkCmdClearColorImage(rc, n->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    vka_barrier(rc);
    if (ucb) vka_up_end();
    n->inited = 1;
    VkImage oi = im->img; vka_imem om = im->m; void *ov = im->views;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->bytes = n->bytes; im->fl = n->fl;
    // Moves recreate this handle from its flags and format list. The zero-shared image had different flags.
    im->cflags = n->cflags; im->nvf = n->nvf; memcpy(im->vf, n->vf, sizeof im->vf);
    n->img = oi; n->m = om; n->views = ov; n->bytes = 0;
    if (im->holds) { n->zold = im->zold; im->zold = n; }   // (a holder may read im->img unlocked: the old image stays until it lets go, vka_tex_drop)
    else vka_after(vka_fence_last() + 1, img_retired, n);   // (after the submission being recorded, which may hold commands that read it)
    memo_flush();
    unsigned nid = redirty_ids(im);
    vka_imem_zowned();
    if (g_zown++ < 16) VLOGQ(tex, "zero-shared image serial %llu %ux%u layers %u format %#x: memory of its own at its first write (%.1f MiB, frame %llu, %u texture IDs written again)", (unsigned long long)im->serial,
                            im->w, im->h, im->layers, im->d.format, im->bytes / 1048576.0, (unsigned long long)vka_frame(), nid);
    return 1;
}
// A render target and a separate texture object over the same block-linear bytes. Keep their normal VkImages and descriptors.
static int block_pair(vka_img *rt, vka_img *bc) {
    return bc->block_source != UINT64_MAX && (rt->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && !(rt->usage & VK_IMAGE_USAGE_STORAGE_BIT) &&
           (bc->usage & VK_IMAGE_USAGE_SAMPLED_BIT) &&
           compressed(&bc->f) && !rt->base && !bc->base && !rt->vpool && !bc->vpool &&
           rt->pool && rt->pool == bc->pool && rt->pgen && rt->pgen == bc->pgen &&
           nvn_tex_block_alias(rt->mem, &rt->d, &rt->L, bc->mem, &bc->d, &bc->L) && !img_pool_dead(rt) && !img_pool_dead(bc);
}

static void img_written_locked(vka_img *im, const char *file, int line, int kind);
// Outside rendering, in the replay command buffer (the upload batch runs ahead of earlier draws). rect is in RT texels.
static void block_copy(VkCommandBuffer cb, vka_img *rt, vka_img *bc, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rect, int store) {
    if (lv >= rt->levels) return;
    uint32_t rw = rt->w >> lv, rh = rt->h >> lv;
    if (rect.offset.x < 0 || rect.offset.y < 0 || !rect.extent.width || !rect.extent.height ||
        (uint64_t)rect.offset.x + rect.extent.width > (rw ? rw : 1) ||
        (uint64_t)rect.offset.y + rect.extent.height > (rh ? rh : 1) || !nl || (uint64_t)l0 + nl > rt->layers) return;
    uint32_t bw = bc->f.bw, bh = bc->f.bh, w = bc->w >> lv, h = bc->h >> lv;
    if (!w) w = 1;
    if (!h) h = 1;
    VkImageSubresourceLayers sub = {VK_IMAGE_ASPECT_COLOR_BIT, lv, l0, nl};
    VkOffset3D ro = {rect.offset.x, rect.offset.y, 0}, bo = {ro.x * (int)bw, ro.y * (int)bh, 0};
    VkExtent3D blocks = {rect.extent.width, rect.extent.height, 1};
    VkExtent3D texels = {blocks.width * bw, blocks.height * bh, 1};
    if (texels.width > w - bo.x) texels.width = w - bo.x;
    if (texels.height > h - bo.y) texels.height = h - bo.y;
    vka_barrier(cb);   // previous attachment/transfer writes and shader reads of either image, including a previous pass's sample of bc
    if (store && (texels.width != blocks.width * bw || texels.height != blocks.height * bh)) {
        // Separate extents for a partial final block: the RT has a whole texel there, the BC copy must end at its logical edge.
        vka_span s;
        if (!vka_scratch((VkDeviceSize)blocks.width * blocks.height * nl * bc->f.bpb, bc->f.bpb, &s)) {
            VRED_ONCE("block-texel sync: no staging for a partial edge block");
            bc->block_stale = 1; return;   // (its marker stays: the next pass must not load the stale cache over the target)
        }
        VkBufferImageCopy r = {s.off, 0, 0, sub, ro, blocks}, b = {s.off, 0, 0, sub, bo, texels};
        vk.vkCmdCopyImageToBuffer(cb, rt->img, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &r);
        vka_barrier(cb);
        vk.vkCmdCopyBufferToImage(cb, s.buf, bc->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b);
    } else {
        // VkImageCopy.extent is in SOURCE texels. Each offset is in its own image's texels.
        VkImageCopy r = store ? (VkImageCopy){sub, ro, sub, bo, blocks} : (VkImageCopy){sub, bo, sub, ro, texels};
        vk.vkCmdCopyImage(cb, store ? rt->img : bc->img, VK_IMAGE_LAYOUT_GENERAL, store ? bc->img : rt->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    }
    vka_barrier(cb);   // copy visible to sampling, and its source read finished before a later attachment write
    vka_img_read(store ? rt : bc);
    int log = store && (!bc->gpu_owned || (vka_texstats_on() && bc->wr_frame != vka_frame()));
    if (store) {
        img_written_locked(bc, __FILE_NAME__, __LINE__, VKA_SUP_COPY);
        bc->block_source = rt->serial;
    } else if (bc->gpu_owned) img_written_locked(rt, __FILE_NAME__, __LINE__, VKA_SUP_COPY);
    else { rt->sup_again = 0; if (rt->gpu_again) gpu_written(rt); }   // restored from storage, still the CPU's
    uint64_t fence = vka_rp_fence();
    if (rt->last_fence < fence) rt->last_fence = fence;
    if (bc->last_fence < fence) bc->last_fence = fence;
    if (log) {
        VLOG("block-texel sync: RT %llu -> compressed %llu, mip %u layers %u+%u, blocks (%d,%d) %ux%u",
            (unsigned long long)rt->serial, (unsigned long long)bc->serial, lv, l0, nl, ro.x, ro.y, blocks.width, blocks.height);
    }
}
static void block_copy_all(VkCommandBuffer cb, vka_img *rt, vka_img *bc, int store) {
    for (uint32_t lv = 0; lv < rt->levels; lv++) {
        uint32_t w = rt->w >> lv, h = rt->h >> lv;
        block_copy(cb, rt, bc, lv, 0, rt->layers, (VkRect2D){{0, 0}, {w ? w : 1, h ? h : 1}}, store);
    }
}
static void block_discover(vka_img *im, VkCommandBuffer cb) {   // a new live image, after its normal initial content, under g_tmu
    int is_bc = compressed(&im->f), lk;
    if (vka_nvn2() || !im->mem || !im->pool) return;
    vka_img *written = NULL;
    int writers = 0;
    for (vka_img *o = live_first(im->mem, &lk); o; o = live_next(o, im->mem, &lk)) {
        vka_img *bc = is_bc ? im : o, *rt = is_bc ? o : im;
        if (o == im || !block_pair(rt, bc)) continue;
        rt->block_writer = 1;
        if (!is_bc && bc->block_source == im->serial) bc->block_source = 0;   // a new image of an evicted producer: the cache's blocks first (vka_tex_own)
        // A cache first made after the producer drew has missed its entire write history. Subsequent stores copy only their bounds.
        if (is_bc && rt->gpu_owned && rt->block_wrote) { written = rt; writers++; }
    }
    if (writers > 1) {
        im->block_source = UINT64_MAX;
        VRED_ONCE("block-texel sync: a new compressed texture has multiple prior GPU writers; leaving its images independent");
    } else if (writers && im->mode != ST_ZERO) {   // the CPU's blocks in its storage are kept: the target's earlier tiles stay missing there
        im->block_stale = 1;
        VRED_ONCE("block-texel sync: a new compressed texture with data in its storage over a drawn render target: not caught up");
    } else if (writers && (!cb || cb != vka_rp_cb() || vka_rp_is_open())) {   // never inside rendering (a texture ID replaced between a draw's preflight and its binding)
        im->block_stale = 1;
        VRED_ONCE("block-texel sync: a new compressed texture over a drawn render target was made inside a render pass: not caught up");
    } else if (writers) block_copy_all(cb, written, im, 1);
}
void vka_block_store(VkCommandBuffer cb, vka_img *rt, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rect) {
    pthread_mutex_lock(&g_tmu);
    int lk, found = 0;
    for (vka_img *bc = live_first(rt->mem, &lk); bc; bc = live_next(bc, rt->mem, &lk)) {
        if (!block_pair(rt, bc)) continue;
        found = 1;
        block_copy(cb, rt, bc, lv, l0, nl, rect, 1);
    }
    rt->block_writer = found;
    pthread_mutex_unlock(&g_tmu);
}
void vka_tex_own(vka_img *im, VkCommandBuffer cb) {
    if (!im || (!im->m.z && !im->block_writer)) return;
    if (!vka_up_on() && cb && cb == vka_rp_cb() && vka_rp_is_open()) vka_rp_end();   // (no upload batch: the clear goes into cb, outside a pass)
    pthread_mutex_lock(&g_tmu);
    if (img_own(im, cb) && im->block_writer && !(cb == vka_rp_cb() && vka_rp_is_open())) {
        // LOAD, masked channels and holes inside a scissor must retain the compressed cache's initial blocks (never a cache that missed the target's blocks).
        int lk, found = 0;
        for (vka_img *bc = live_first(im->mem, &lk); bc; bc = live_next(bc, im->mem, &lk))
            if (block_pair(im, bc)) {
                found = 1;
                if (bc->block_source != im->serial && !bc->block_stale) {
                    block_copy_all(cb, im, bc, 0);
                    bc->block_source = im->serial;
                }
            }
        im->block_writer = found;   // (its last partner gone: plain passes again)
    }
    pthread_mutex_unlock(&g_tmu);
}

// Adreno's low-resolution depth (LRZ) across depth buffers, after nx2android's Vulkan backend: its driver applied the LRZ of the depth buffer used before in the binning of
// later passes on other depth images and culled whole triangles (Xenoblade Chronicles 3's cloud dome, 13 Sentinels' checkerboard of stale bins there). A transfer write into
// the image a pass switches away from drops it; a one-texel read before a pass that loads its depth drops a stale one of its own. vka_draw.c rp_begin calls this before a
// pass with a depth image when DM_VK_LRZ_TOUCH=1 (experimental, live, default 0: no game here is shown to need it yet). The image switched away from is kept to this
// submission (its last fence), so the copy never meets a freed image
static void lrz_copy(VkCommandBuffer cb, vka_img *im, int write) {
    if (!im || !im->img || !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || im->samples > 1) return;   // (a multisampled image cannot be copied to a buffer)
    vka_span s; if (!vka_scratch(16, 16, &s)) return;
    VkBufferImageCopy c = {s.off, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {0, 0, 0}, {1, 1, 1}};
    vka_barrier(cb); vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &c); vka_barrier(cb);
    if (write) { vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c); vka_barrier(cb); }   // the same texel back: unchanged
}
void vka_lrz_touch(VkCommandBuffer cb, vka_img *cur, int loads) {
    vka_img *prev = NULL;
    pthread_mutex_lock(&g_tmu);
    if (g_lrz_prev && g_lrz_prev != cur) { prev = g_lrz_prev; uint64_t f = vka_fence_last() + 1; if (prev->last_fence < f) prev->last_fence = f; }
    g_lrz_prev = cur;
    pthread_mutex_unlock(&g_tmu);
    if (prev) lrz_copy(cb, prev, 1);
    if (loads) lrz_copy(cb, cur, 0);
}

// ---------- Soft textures (vka_soft.h; profile tex_soft) ----------
// How many of the finest levels a soft texture leaves out: DM_VK_TEX_SOFT_LEVELS (live, 1 by default, 2 with DM_VK_RAM_SAVER=2 from older settings (Strong); 1 to 3; Game settings ›
// Texture detail: Softer 1, Softest 2), leaving at least two levels. Each level out quarters what
// is left: 1 keeps a quarter of the texture, 2 a sixteenth. For a game whose textures in use alone overrun memory (Mario Kart World on a 12 GB device: 3.9 GB of images in use)
static vksoft_tex soft_desc(const tex_t *t, uint32_t block_w) {
    const nvn_texdesc *d = &t->d;
    return (vksoft_tex){(uint32_t)d->width, (uint32_t)d->height, (uint32_t)d->levels, d->samples > 1 ? (uint32_t)d->samples : 1, block_w, t->has_layout, t->mem != NULL,
                        d->target == NVN_TEXTURE_TARGET_2D || d->target == NVN_TEXTURE_TARGET_2D_ARRAY, t->pool && pool_sparse(t->pool),
                        (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0};
}
uint32_t soft_levels(const tex_t *t) {
    uint32_t levels = d_levels_of(t);
    vksoft_tex c = soft_desc(t, 4);
    if (!vksoft_candidate(&c)) return 1;   // (a large array of small textures)
    uint32_t n = (uint32_t)VKA_ENV("DM_VK_TEX_SOFT_LEVELS", VKA_ENV("DM_VK_RAM_SAVER", 0) >= 2 ? 2 : 1); if (n < 1) n = 1; if (n > 3) n = 3;
    return levels > 2 && n > levels - 2 ? levels - 2 : n;
}
// A soft image starts at texture level base. Uploads use level + base and views start at the first available level.
// A copy out, or into any omitted level, restores the full image. Its storage stays full detail for future textures.
// Ported from plumber-racer-2 (MIT, copyright seedds:
// nvn_mtl.m tex_soft, tex_soft_level, soft_harden). Not ported: tex_soft_release / soft_sweep, which give the guest pages only level 0 holds back to the system. On Android
// a texture's pool is placed Vulkan memory once the GPU has an address in it (vka_mem.c): one VkDeviceMemory, committed when allocated, mapped at the pool's address, so
// dropping those pages (madvise) frees nothing; releasing them would take splitting the pool's allocation (open). DM_VK_TEX_SOFT=0 / 1 overrides the profile (live: images made from then on)
int g_soft_auto, g_soft_tight;   // (under g_tmu) DM_VK_TEX_SOFT_AUTO found that the scene's images hardly fit; for how many texture limit updates in a row (vksoft_auto)
static int soft_on(uint64_t size) {
    // Cache only the player's override. Under Automatic, memory pressure can change g_soft_auto without a settings refresh.
    double setting = VKA_ENVF("DM_VK_TEX_SOFT", NAN);
    if (!isnan(setting)) return (int)setting != 0;
    int saver = VKA_ENV("DM_VK_RAM_SAVER", 0);
    if (g_soft_auto || DM_GAME_TEX_SOFT || vklr_strong(saver)) return 1;
    // Large arrays can arrive between working set samples during a load. Check the
    // reserve for this image only, without latching lower detail for the next area.
    if (size < VKLR_STRONG_ROOM_MIN || saver != 1 || !VKA_ENV("DM_VK_TEX_SOFT_AUTO", 1) || !vktl_8gb(vka_mem_total())) return 0;
    uint64_t total, avail;
    vka_ram_now(&total, &avail);
    vktl_cfg cfg = img_cfg();
    return avail && vktl_8gb(total) && vktl_sub(avail, size) < vktl_reserve(total, &cfg, 0);
}
static int soft_array_on(uint64_t size) {
    double setting = VKA_ENVF("DM_VK_TEX_SOFT", NAN);
    if ((!isnan(setting) && !(int)setting) || !VKA_ENV("DM_VK_TEX_SOFT_AUTO", 1)) return 0;
    uint64_t total, avail;
    vka_ram_now(&total, &avail);
    return vklr_soft_array(VKA_ENV("DM_VK_RAM_SAVER", 0), total, avail, size);
}
int soft_want(const tex_t *t, const vka_fmt *f, int mode) {   // caller holds g_tmu
    if (mode != ST_TRACK && mode != ST_FILL) return 0;
    vksoft_tex c = soft_desc(t, f->bw);
    int array = t->d.target == NVN_TEXTURE_TARGET_2D_ARRAY && vksoft_array_candidate(&c, (uint32_t)t->d.depth, t->L.size);
    if (f->kind >= 3 || (!array && !vksoft_candidate(&c)) || vksoft_has(&g_soft_hard, (uint64_t)(uintptr_t)t->mem)) return 0;
    return vksoft_candidate(&c) ? soft_on(t->L.size) : soft_array_on(t->L.size);
}
static void soft_line(char *b, size_t n) {   // caller holds g_tmu
    snprintf(b, n, "soft textures: %llu now without their finest level, %.1f MiB of storage left out of their images (%llu made, %llu made whole again: the game copied from them)",
             (unsigned long long)g_soft_n, g_soft_bytes / 1048576.0, (unsigned long long)g_soft_made, (unsigned long long)g_soft_whole);
}
static void soft_note(vka_img *im, const tex_t *t) {   // a new soft image (caller holds g_tmu)
    if (!im->base) return;   // (img_create_ starts it at 0 when it could not; DM_VK_TEX_SOFT_LEVELS may start it at 2 or 3)
    im->soft = 1; im->soft_saved = vksoft_saved(nvn_tex_level_offset(&t->d, im->base ? im->base : 1), im->layers);
    vksoft_tex c = soft_desc(t, im->f.bw);
    im->soft_array = !vksoft_candidate(&c); g_soft_arrays += im->soft_array;
    g_soft_n++; g_soft_bytes += im->soft_saved; g_soft_made++;
    // A launch setting or even a prefetch request does not tell us whether a reduced image was made.
    if (g_soft_made == 1) VLOG("texture detail: first reduced texture at frame %llu, first mip level %u",
                               (unsigned long long)vka_frame(), (unsigned)im->base);
    if (g_soft_made <= 4) VLOGQ(tex, "soft texture serial %llu %ux%u layers %u levels %u format %#x: an image of its levels %u-%u (%.1f MiB of storage left out)", (unsigned long long)t->serial,
                               t->d.width, t->d.height, im->layers, t->d.levels, t->d.format, im->base, t->d.levels - 1, im->soft_saved / 1048576.0);
    if (!(g_soft_made & (g_soft_made - 1)) || !(g_soft_made % 1024)) { char b[300]; soft_line(b, sizeof b); VLOGQ(tex, "%s", b); }   // (1, 2, 4, ... and every 1024th; the ctl stats print it too)
}
void vka_tex_soft_stats(char *b, size_t n) { pthread_mutex_lock(&g_tmu); soft_line(b, n); pthread_mutex_unlock(&g_tmu); }

// ---------- Where the image memory goes (diagnostic, the ctl stats) ----------
// The live images by content and by why the cache keeps them (vktl_evictable's reasons), and the largest ones: for a game whose images in use overrun memory (Mario Kart World,
// 3.9 GB on a 12 GB device) this says which lever helps - smaller texture assets (soft textures, compressed or resized), render targets (resolution), or images kept by a rule
int g_psi_shrink;    // the pressure policy is pressed past its shrink mark, or MemAvailable under DM_VK_IMG_GPU_AVAIL_MB, at the last update: GPU-written images may go too (vktl_gpu_gate, vktl_evictable)
// Use the same low working set as load eviction, but react after one batch of new images.
// This only controls temporary memory. Eviction of live images still needs the full load test.
void stage_update(const vktl_load *l, uint64_t made, uint64_t now) {
    uint64_t until = atomic_load_explicit(&g_stage_until, memory_order_relaxed);
    if (l->on || (l->frame && made - l->made >= STAGE_BYTES)) until = UINT64_MAX;
    else if (until == UINT64_MAX) until = now + VKTL_LOAD_TAIL_NS;
    else if (until <= now) until = 0;
    atomic_store_explicit(&g_stage_until, until, memory_order_relaxed);
}
int vka_load_staging(void) {
    uint64_t until = atomic_load_explicit(&g_stage_until, memory_order_relaxed);
    if (!until) return 0;
    int saver = VKA_ENV("DM_VK_RAM_SAVER", 0);
    return vktl_load_stage(saver, saver == 1 ? vka_mem_total() : 0, VKA_ENV("DM_VK_IMG_LOAD_STAGE", 1),
                           until, until == UINT64_MAX ? 0 : now_ns());
}
int g_img_pinned;    // DM_VK_IMG_LIMIT_MB is set: the pinned limit replaces the policy's rule, its working set and its guard (vktl_ws_active)
// The texture cache's switches (vka_texlimit.h): DM_VK_IMG_RESERVE_MB picks the RAM reserve's rule, DM_VK_IMG_PSI the pressure policy, and the three marks its thresholds
vktl_cfg img_cfg(void) {
    vktl_cfg c = vktl_cfg_default();
    c.mb = VKA_ENV("DM_VK_IMG_RESERVE_MB", 0);
    c.psi = VKA_ENV("DM_VK_IMG_PSI", 1);
    c.hold = VKA_ENVF("DM_VK_IMG_PSI_HOLD", VKTL_PSI_HOLD);
    c.ease = VKA_ENVF("DM_VK_IMG_PSI_EASE", VKTL_PSI_EASE);
    c.shrink = VKA_ENVF("DM_VK_IMG_PSI_SHRINK", VKTL_PSI_SHRINK);
    c.saver = VKA_ENV("DM_VK_RAM_SAVER", 0);
    c.deficit = VKA_ENV("DM_VK_IMG_DEFICIT", -1);   // (-1: on while the file-backed pools are counted, vktl_fb_counted)
    return vktl_cfg_check(c);   // (vktl_cfg_check: a hold mark at or under the ease mark flaps, so the defaults fill in for it)
}
// The file-backed pools' bytes for the RAM rule (vktl_in fb_bytes); DM_VK_IMG_FB_AVAIL=0 (live): 0, so they count as free memory as before 2026-12-06
uint64_t img_fb_bytes(void) { return VKA_ENV("DM_VK_IMG_FB_AVAIL", 1) ? vka_fileback_bytes() : 0; }
enum { IK_GPU, IK_ZERO_SHARED, IK_BC, IK_RAW, IK_SPARSE, IK_CLEARED, IK_N };
static const char *const ik_name[IK_N] = {"GPU-written", "zero-shared, not yet written", "from storage, block-compressed", "from storage, uncompressed", "sparse", "cleared, never written"};
enum { IR_HELD, IR_NEW, IR_FENCE, IR_RECENT, IR_WS, IR_GPU_GRACE, IR_EVICTABLE, IR_N };
static const char *const ir_name[IR_N] = {"held", "new or current frame", "GPU not done", "used in the last 2 frames", "in the working set", "GPU-written, kept", "evictable"};
static int img_kind(const vka_img *im) {
    if (im->gpu_owned) return IK_GPU;
    if (im->m.z) return IK_ZERO_SHARED;
    if (im->mode == ST_SPARSE || im->rs) return IK_SPARSE;
    if (im->mode == ST_TRACK || im->mode == ST_FILL) return im->f.bw > 1 ? IK_BC : IK_RAW;
    return IK_CLEARED;
}
// Whether the prune would skip this image for the working set, with the switches in force: what makes IR_WS (vktl_skip_ws, the same predicate the prune loop calls)
static int ws_kept(uint64_t cur, uint64_t last) { vktl_cfg c = img_cfg(); return vktl_skip_ws(&c, g_img_pinned > 0, cur, last); }
// DM_VK_IMG_GPU_REDRAWN (live, default 1): only GPU-written images the game draws again before reading may go under pressure (vktl_gpu_redrawn); 0 = any, as before 2026-12-07
// A level child is drawn through its parent (img_written_locked writes the parent's frames): the parent's writes, the child's own reads
int gpu_redrawn(const vka_img *im) { const vka_img *w = im->par ? im->par : im;
    return !VKA_ENV("DM_VK_IMG_GPU_REDRAWN", 1) || vktl_gpu_redrawn(im->last_frame, w->wr_frame, w->wr_prev, VKTL_KEEP_FRAMES); }
int gpu_allowed(const vka_img *im) {
    return g_psi_shrink || (g_img_load.on && vktl_load_gpu(&g_img_load, im->wr_run, VKA_ENV("DM_VK_IMG_LOAD_GPU", 0),
                                                          atomic_load_explicit(&im->gpu_history, memory_order_relaxed)));
}
static int img_keep_reason(const vka_img *im, uint64_t cur, uint64_t done, int ws) {   // ws: vktl_skip_ws says this image is the working set
    if (im->holds) return IR_HELD;
    if (!im->last_frame || cur <= im->last_frame) return IR_NEW;
    if (im->last_fence && done < im->last_fence) return IR_FENCE;
    uint64_t age = cur - im->last_frame;
    if (age < VKTL_KEEP_FRAMES) return IR_RECENT;
    if (ws) return IR_WS;
    if (im->gpu_owned && !(gpu_allowed(im) && age >= VKTL_GPU_FRAMES && gpu_redrawn(im))) return IR_GPU_GRACE;
    return IR_EVICTABLE;
}
void vka_tex_kind_log(void) {
    pthread_mutex_lock(&g_tmu);
    uint64_t cur = vka_frame(), done = vka_done(), kb[IK_N] = {0}, rb[IR_N] = {0}, kr[IK_N][IR_N] = {{0}}, soft_b = 0, bc_big = 0;
    int kn[IK_N] = {0}, rn[IR_N] = {0}, soft_n = 0;
    enum { TOP = 16 }; vka_img *top[TOP]; int nt = 0;
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i]; int k = img_kind(im), r = img_keep_reason(im, cur, done, ws_kept(cur, im->last_frame));
        kb[k] += im->bytes; kn[k]++; rb[r] += im->bytes; rn[r]++; kr[k][r] += im->bytes;
        if (im->soft) { soft_n++; soft_b += im->bytes; } else if (k == IK_BC && im->bytes >= 4 * 1048576ull) bc_big += im->bytes;
        int j = nt < TOP ? nt++ : TOP; if (j == TOP) { if (im->bytes <= top[TOP - 1]->bytes) continue; j = TOP - 1; }
        while (j > 0 && top[j - 1]->bytes < im->bytes) { top[j] = top[j - 1]; j--; }
        top[j] = im;
    }
    char b[1600]; size_t l = (size_t)snprintf(b, sizeof b, "ctl: images by content, frame %llu:", (unsigned long long)cur);
    for (int k = 0; k < IK_N && l < sizeof b; k++) {
        if (!kn[k]) continue;
        l += (size_t)snprintf(b + l, sizeof b - l, " %s %.0f MiB (%d;", ik_name[k], kb[k] / 1048576.0, kn[k]);
        for (int r = 0; r < IR_N && l < sizeof b; r++) if (kr[k][r]) l += (size_t)snprintf(b + l, sizeof b - l, " %s %.0f", ir_name[r], kr[k][r] / 1048576.0);
        if (l < sizeof b) l += (size_t)snprintf(b + l, sizeof b - l, ");");
    }
    VLOG("%s", b);
    l = (size_t)snprintf(b, sizeof b, "ctl: images by why they stay:");
    for (int r = 0; r < IR_N && l < sizeof b; r++) l += (size_t)snprintf(b + l, sizeof b - l, " %s %.0f MiB (%d);", ir_name[r], rb[r] / 1048576.0, rn[r]);
    if (l < sizeof b) snprintf(b + l, sizeof b - l, " soft textures %.0f MiB (%d); block-compressed from storage, 4 MiB or more and not soft, %.0f MiB", soft_b / 1048576.0, soft_n, bc_big / 1048576.0);
    VLOG("%s", b);
    for (int i = 0; i < nt; i++) {
        vka_img *im = top[i];
        VLOG("ctl: image %d: serial %llu %ux%ux%u layers %u levels %u (from %u) format %#x vk %d samples %u, %.1f MiB, %s, %s (last used %lld frames ago), %d holds, sampled by %u draws%s%s",
             i + 1, (unsigned long long)im->serial, im->w, im->h, im->depth, im->layers, im->levels, im->base, im->d.format, (int)im->f.vk, im->samples, im->bytes / 1048576.0,
             ik_name[img_kind(im)], ir_name[img_keep_reason(im, cur, done, ws_kept(cur, im->last_frame))], im->last_frame ? (long long)(cur - im->last_frame) : -1LL, im->holds, im->nsamp,
             im->soft ? ", soft" : "", im->is_video ? ", video" : "");
    }
    // The GPU-written images kept by rule (IR_GPU_GRACE), by shape: the largest groups, with how long ago the first and the last of each were used
    struct { const vka_img *im; int n; uint64_t b, lo, hi; } g[96]; int ng = 0;
    for (int i = 0; i < g_nlive; i++) {
        const vka_img *im = g_live[i]; if (img_keep_reason(im, cur, done, ws_kept(cur, im->last_frame)) != IR_GPU_GRACE) continue;
        int k = 0; while (k < ng && !(g[k].im->w == im->w && g[k].im->h == im->h && g[k].im->layers == im->layers && g[k].im->levels == im->levels && g[k].im->d.format == im->d.format)) k++;
        uint64_t age = cur - im->last_frame;
        if (k == ng) { if (ng == 96) continue; g[ng].im = im; g[ng].n = 0; g[ng].b = 0; g[ng].lo = g[ng].hi = age; ng++; }
        g[k].n++; g[k].b += im->bytes; if (age < g[k].lo) g[k].lo = age; if (age > g[k].hi) g[k].hi = age;
    }
    for (int t = 0; t < 12 && t < ng; t++) {
        int m = t; for (int k = t + 1; k < ng; k++) if (g[k].b > g[m].b) m = k;
        __typeof__(g[0]) x = g[t]; g[t] = g[m]; g[m] = x;
        VLOG("ctl: kept GPU-written: %d of %ux%u layers %u levels %u vk %d: %.1f MiB, unused for %llu to %llu frames", g[t].n, g[t].im->w, g[t].im->h, g[t].im->layers, g[t].im->levels,
             (int)g[t].im->f.vk, g[t].b / 1048576.0, (unsigned long long)g[t].lo, (unsigned long long)g[t].hi);
    }
    uint64_t keep_bytes = 0; for (int i = 0; i < g_npark; i++) if (g_park[i].keep) keep_bytes += g_park[i].im->bytes;
    VLOG("ctl: parked images (DM_VK_IMG_PARK %d frames): %d now (%d kept until their storage is reused, %.1f MiB: DM_VK_IMG_PARK_DRAWN_ONCE %d; drawn once %.1f/%d MiB), %llu parked, %llu taken again, %llu let go (%llu for a new image over their storage, %llu as the CPU wrote theirs), %llu unused ones the CPU wrote let go; "
         "GPU-written images overwritten since their last use let go (DM_VK_IMG_SUPERSEDE, unused for %d frames; 0 = off): %llu, %.0f MiB, Strong park drops %llu",
         park_frames(), g_npark, g_npark_keep, keep_bytes / 1048576.0, VKA_ENV("DM_VK_IMG_PARK_DRAWN_ONCE", 1), g_park_once_bytes / 1048576.0, park_once_mb(), (unsigned long long)g_park_n, (unsigned long long)g_park_revived,
         (unsigned long long)g_park_expired, (unsigned long long)g_park_reused, (unsigned long long)g_park_stale, (unsigned long long)g_unused_n, supersede_frames(),
         (unsigned long long)g_sup_n, g_sup_b / 1048576.0, (unsigned long long)g_park_pressure);
    pthread_mutex_unlock(&g_tmu);
    vka_sup_report();
    made_log();
}
// A GPU write ends storage tracking. Only the omitted levels still come from storage.
// Upload those into the private replacement, then copy every retained mip and layer
// after any earlier writes on the replay command buffer. Both images are 2D or 2D array.
static int soft_restore(vka_img *im, vka_img *n, const tex_t *t, VkCommandBuffer cb) {
    vka_img_barrier(cb, n->img, n->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    uint32_t levels = n->levels;
    n->levels = im->base;
    n->gw_seen = im->gw_seen;
    int ok = upload_fill(n, t, cb);
    n->levels = levels;
    if (!ok) return 0;
    im->gw_seen = n->gw_seen;
    vka_barrier(cb);

    VkImageCopy regions[32];   // at most one mip per bit of a 32-bit image dimension
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        VkImageSubresourceLayers from = {im->aspect, lv, 0, im->layers}, to = from;
        to.mipLevel += im->base;
        uint32_t w = im->w >> lv, h = im->h >> lv;
        regions[lv] = (VkImageCopy){from, {0}, to, {0}, {w ? w : 1, h ? h : 1, 1}};
    }
    vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, n->img, VK_IMAGE_LAYOUT_GENERAL, im->levels, regions);
    vka_barrier(cb);
    return 1;
}

// A CPU-backed replacement needs every mip. Leave the old image and its dirty baseline intact if staging runs out.
static int soft_restore_cpu(vka_img *im, vka_img *n, const tex_t *t, VkCommandBuffer cb) {
    vka_img_barrier(cb, n->img, n->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    n->gw_seen = im->gw_seen;
    if (im->track) {
        n->track = 1; n->span = im->span; n->mip_pgen = im->mip_pgen;
        if (!upload_tracked_sync(n, t, cb, 0)) return 0;
        img_edges_forget(im);
        im->up_rp = vka_rp_fence(); im->stamp = n->stamp; im->edged = n->edged;
        memcpy(im->edge_h, n->edge_h, sizeof im->edge_h);
        if (vka_nan_on()) {
            im->hash = n->hash; im->head = n->head; im->up_fence = n->up_fence;
            free(im->snap); im->snap = n->snap; n->snap = NULL;
        }
    } else if (!upload_fill(n, t, cb)) return 0;
    im->gw_seen = n->gw_seen;
    block_changed(im);
    VkCommandBuffer ec = vka_up_cur(cb); if (ec) vka_barrier(ec);
    return 1;
}

// Replace the image in place so every serial follows it. Caller holds nvn_pool_use and g_tmu.
static int soft_harden(vka_img *im, VkCommandBuffer cb, const char *why) {
    if (!im->soft) return 1;
    if (img_pool_dead(im)) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("soft texture serial %llu %ux%u format %#x: %s, but its pool was finalized: its finest level cannot be read again (that copy of it is skipped)",
                                                                                   (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, why); return 0; }
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.L = im->L;
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;
    VkCommandBuffer ucb = !im->gpu_owned && !vka_scr_up && cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE, rc = ucb ? ucb : cb;
    vka_img *n = rc ? img_create(&t, &im->f, 0) : NULL;
    if (!n) { if (ucb) vka_up_end();
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("soft texture serial %llu %ux%u format %#x: %s, but no whole image was made%s: its finest level stays out (that copy of it is skipped)",
                                                                  (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, why, rc ? "" : " (no command buffer)");
        return 0; }
    int restored = im->gpu_owned ? soft_restore(im, n, &t, cb) : soft_restore_cpu(im, n, &t, rc);
    if (ucb) { vka_up_point(vka_up_cur(ucb)); vka_up_end(); }
    if (!restored) {
        // Even a partial upload recorded commands referencing the private image.
        VRED_ONCE("soft texture serial %llu %ux%u format %#x: incomplete upload during restore, keeping the smaller image",
                  (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format);
        g_img_bytes -= n->bytes;
        vka_after(vka_fence_last() + 1, img_retired, n);
        return 0;
    }
    reup_dropped(im);   // the replacement is in use even if the caller only reads it
    VkImage oi = im->img; vka_imem om = im->m; void *ov = im->views; uint64_t ob = im->bytes; uint32_t ow = im->w, oh = im->h;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->bytes = n->bytes; im->w = n->w; im->h = n->h; im->levels = n->levels; im->base = 0;
    im->cflags = n->cflags; im->nvf = n->nvf; memcpy(im->vf, n->vf, sizeof im->vf); im->fl = n->fl; im->pool_fit = n->pool_fit;   // (the new image's format list, as img_storage_upgrade takes it)
    n->img = oi; n->m = om; n->views = ov; n->bytes = 0; g_img_bytes -= ob;
    if (im->holds) { n->zold = im->zold; im->zold = n; }   // (a holder may read im->img unlocked: the old image stays until it lets go, vka_tex_drop)
    else vka_after(vka_fence_last() + 1, img_retired, n);   // (after the submission being recorded, which may hold commands that read it)
    im->soft = 0; g_soft_arrays -= im->soft_array; im->soft_array = 0; g_soft_n--; g_soft_bytes -= im->soft_saved; g_soft_whole++;
    memo_flush();
    unsigned nid = redirty_ids(im);
    if (g_soft_whole <= 4 || !(g_soft_whole & (g_soft_whole - 1)))
        VLOGQ(tex, "soft texture serial %llu %ux%u layers %u format %#x: %s: made whole (%ux%u → %ux%u, %.1f → %.1f MiB, %u texture IDs written again; %llu so far)", (unsigned long long)im->serial,
             im->d.width, im->d.height, im->layers, im->d.format, why, ow, oh, im->w, im->h, ob / 1048576.0, im->bytes / 1048576.0, nid, (unsigned long long)g_soft_whole);
    return 1;
}
void vka_tex_soft_copy(vka_img *im, int dst_level, VkCommandBuffer cb) {
    if (!im || !im->soft || dst_level >= (int)im->base) return;   // a retained destination already has storage
    if (cb && cb == vka_rp_cb() && vka_rp_is_open()) vka_rp_end();
    nvn_pool_use(1); pthread_mutex_lock(&g_tmu);   // (the upload reads guest storage: no pool is finalized under it; taken before g_tmu, as vka_tex_prepare does)
    vksoft_add(&g_soft_hard, (uint64_t)(uintptr_t)im->mem);   // (textures made over this storage from now on are whole)
    soft_harden(im, cb, dst_level < 0 ? "the game copies from it" : "the game copies into an omitted level");
    pthread_mutex_unlock(&g_tmu); nvn_pool_use(0);
}
// Arrays made at half size with RAM nearly gone (soft_array_on) are made whole again when it is back, one every 60 frames, so each next one is decided on a new reading.
// Caller holds nvn_pool_use and g_tmu, between passes
void soft_arrays_back(VkCommandBuffer cb) {
    static uint64_t next;
    uint64_t frame = vka_frame();
    if (!g_soft_arrays || !cb || frame < next || vka_rp_is_open()) return;
    next = frame + 60;
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i];
        if (!im->soft_array || img_pool_dead(im)) continue;
        if (vklr_soft_array_back(g_ram_avail, im->L.size)) soft_harden(im, cb, "memory is back");
        return;
    }
}

// The storage of a texture about to get its first image from it, read ahead (MADV_WILLNEED) once its mode and levels are known, before the image is made and the deswizzle
// reads it: a file-backed pool's page the kernel dropped (DM_MEM_FILEBACK) was read back from flash by the deswizzle's faults one read-around window at a time, each
// behind the game's own loading. Asked for at once, the reads go to the device together. Ocarina of Time on the Thor: 75% of the replay thread's major faults were the
// deswizzle's loads, and the frames with the most were the worst (878 in an 856 ms frame, 657 in 568 ms; 2026-12-07). A file's readahead takes at most one window a call
// (max of read_ahead_kb and the device's I/O size), so the range is asked for in pieces of 128 KiB, under any device's window. Anonymous memory in swap is read back
// by the call itself (zram: the same work as the faults); a device mapping (placed pools) takes no readahead. from: the first byte uploaded (a soft image's level 1).
// The calls are made by a thread of their own, vk-ahead: they take their pages from memory first, which under pressure held the replay thread 10-90 ms a texture (Ocarina
// of Time with a 12 GB device's memory, 2026-12-10). A hint: more than RA_N waiting are dropped, and a range the game gave back meanwhile is refused by the kernel.
// DM_VK_TEX_WILLNEED=0 (live): not asked
// A layered texture keeps every level in each layer (nvn_tex_layout: size = layers × layer_size, level offsets within a layer), so its range is asked for layer by layer:
// from the first level uploaded to the layer's end. One range to the texture's end also read the skipped levels of layers 1 up (Ocarina's 90-layer ASTC arrays at Zora
// River, uploaded from level 1: ~79 MiB of read-ahead a pair that nothing uploads, 2026-12-11). One queue entry a texture: n ranges step bytes apart
typedef struct { ra_range r; const void *pool; int slot; } ra_job;
ra_stats g_as;   // g_tmu
_Atomic unsigned g_ra_stale;
_Atomic uint64_t g_ra_helper_maj, g_ra_helper_min;
static struct {
    pthread_mutex_t mu; pthread_cond_t cv;
    ra_job q[RA_N]; unsigned at, n; int up; uintptr_t pg;
    ra_book book;   // only the extra hints, until both the helper and the draw finish
} g_ra = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};

static void *ra_main(void *x) {
    (void)x; pthread_setname_np(pthread_self(), "vk-ahead");
    enum { PIECE = 128 << 10 };
    const uintptr_t pg = g_ra.pg;   // (set before the thread is made)
    for (;;) {
        pthread_mutex_lock(&g_ra.mu); while (!g_ra.n) pthread_cond_wait(&g_ra.cv, &g_ra.mu);
        ra_job j = g_ra.q[g_ra.at]; g_ra.at = (g_ra.at + 1) % RA_N; g_ra.n--;
        pthread_mutex_unlock(&g_ra.mu);
        int live = 1;
        for (uint32_t i = 0; live && i < j.r.n; i++) {
            uintptr_t start = (j.r.a + i * j.r.step) & ~(pg - 1), e = (j.r.e + i * j.r.step + pg - 1) & ~(pg - 1);
            for (uintptr_t a = start; a < e; a += PIECE) {
                if (j.slot >= 0) {
                    nvn_pool_use(1);
                    live = nvn_pool_live(j.pool, NULL, NULL) == j.r.gen;
                    if (live && !i && a == start) {
                        pthread_mutex_lock(&g_ra.mu);
                        g_ra.book.h[j.slot].started = now_ns();
                        pthread_mutex_unlock(&g_ra.mu);
                    }
                }
                if (live) madvise((void *)a, e - a < PIECE ? e - a : PIECE, MADV_WILLNEED);
                if (j.slot >= 0) nvn_pool_use(0);
                if (!live) { atomic_fetch_add(&g_ra_stale, 1); break; }
            }
        }
        if (j.slot >= 0) {
            pthread_mutex_lock(&g_ra.mu); ra_release(&g_ra.book, j.slot, 1); pthread_mutex_unlock(&g_ra.mu);
        }
    }
    return NULL;
}
static ra_range ra_source(const tex_t *t, uint64_t from, uint64_t gen) {
    uint64_t ls = t->L.layer_size, end = t->L.size, step = 0; uint32_t n = 1;
    if (from && ls && ls < t->L.size) { n = (uint32_t)(t->L.size / ls); end = step = ls; }
    return (ra_range){(uintptr_t)t->mem + from, (uintptr_t)t->mem + end, step, n, gen};
}
static void ra_send(const tex_t *t, ra_range r, int early) {
    pthread_mutex_lock(&g_ra.mu);
    if (!g_ra.pg) g_ra.pg = (uintptr_t)sysconf(_SC_PAGESIZE);
    if (!g_ra.up) { pthread_t th; g_ra.up = !pthread_create(&th, NULL, ra_main, NULL); if (g_ra.up) pthread_detach(th); }
    int slot = -1;
    if (r.gen && (slot = ra_find(&g_ra.book, r)) >= 0) {
        if (early) { g_ra.book.h[slot].group = 1; g_as.dup++; }
        else {
            g_as.suppressed++;
            if (touch_active() && g_ra.book.h[slot].group) g_touch.slot = slot;
        }
    } else if (!g_ra.up || g_ra.n == RA_N) {
        if (early || r.gen) g_as.drop++;
    } else if (early && (slot = ra_book_hint(&g_ra.book, r, g_ra.pg)) < 0) {
        if (slot == RA_CAP) g_as.cap++; else g_as.drop++;
    } else {
        if (early) {
            ra_hint *h = &g_ra.book.h[slot];
            h->queued = now_ns(); g_as.queued++; g_as.bytes += h->bytes;
        }
        unsigned k = (g_ra.at + g_ra.n++) % RA_N;
        g_ra.q[k] = (ra_job){r, t->pool, slot};
        pthread_cond_signal(&g_ra.cv);
    }
    pthread_mutex_unlock(&g_ra.mu);
}
void src_willneed(const tex_t *t, uint64_t from) {
    if (!t->mem || from >= t->L.size || (t->pool && pool_sparse(t->pool)) || !VKA_ENV("DM_VK_TEX_WILLNEED", 1)) return;
    uint64_t gen = ahead_mode() == 1 ? nvn_pool_live(t->pool, NULL, NULL) : 0;
    ra_send(t, ra_source(t, from, gen), 0);
}

// Same storage and level bounds as a sampled first use. No speculative storage_mode (it can fault in the
// source), no cpuw_take, no image creation. Unknown producers, aliases and upgrades wait for the real get.
static void ra_sample(int id) {
    const treg_ent *e = direct_texture(id);
    if (!e || e->img || !e->pgen || !e->t.serial || map_get(e->t.serial)) return;
    const tex_t *t = &e->t;
    unsigned pf; int sp, lk; vka_fmt f;
    if (!t->mem || !t->L.size || nvn_pool_live(t->pool, &pf, &sp) != e->pgen || sp ||
        (pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) ||
        (t->d.flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) ||
        t->d.samples > 1 || t->d.target == NVN_TEXTURE_TARGET_BUFFER || !vka_fmt_of(t->d.format, &f) || f.kind >= 3) return;
    if (!t->has_layout && !vksm_get(&g_cpuw, t->serial) && !DM_GAME_TEX_DIRTY_UPLOAD && !(t->d.flags & NVN_TEXTURE_FLAGS_LINEAR)) return;
    for (vka_img *o = live_first(t->mem, &lk); o; o = live_next(o, t->mem, &lk)) if (o->mem == t->mem) return;
    if (dm_codec_is_video_mem(t->mem, t->L.size, NULL) || probe_gpu((uintptr_t)t->mem, t->L.size) || dm_guest_unmapped((uintptr_t)t->mem, t->L.size)) return;
    uint32_t base = soft_want(t, &f, ST_TRACK) ? soft_levels(t) : 0;
    g_as.eligible++;
    ra_send(t, ra_source(t, nvn_tex_level_offset(&t->d, base), e->pgen), 1);
}
int vka_tex_ahead(const int *ids, int n) {
    int mode = ahead_mode();
    if (!mode || !VKA_ENV("DM_VK_TEX_WILLNEED", 1)) return 0;
    nvn_pool_use(1); pthread_mutex_lock(&g_tmu);
    if (img_pressed()) {
        // Mode 2 measures the same group with only the usual first-use hints (src_willneed).
        g_group = mode; g_as.groups++; g_as.ids += n;
        if (mode == 1) for (int i = 0; i < n; i++) ra_sample(ids[i]);
    }
    pthread_mutex_unlock(&g_tmu); nvn_pool_use(0);
    return g_group;
}
void vka_tex_ahead_end(void) {
    int mode = g_group;
    g_group = 0;
    if (mode != 1) return;
    pthread_mutex_lock(&g_ra.mu);
    for (int i = 0; i < RA_N; i++) if (g_ra.book.h[i].group) ra_release(&g_ra.book, i, 0);
    pthread_mutex_unlock(&g_ra.mu);
}
static void ra_finish(void) {
    atomic_store_explicit(&g_touch.active, 0, memory_order_relaxed);
    if (!g_touch.ns || !g_touch.first) return;
    g_as.reads++; g_as.ns += g_touch.ns; g_as.maj += g_touch.maj; g_as.min += g_touch.min;
    if (g_touch.slot < 0) return;
    pthread_mutex_lock(&g_ra.mu);
    ra_hint h = g_ra.book.h[g_touch.slot];
    pthread_mutex_unlock(&g_ra.mu);
    if (!h.queued || h.queued > g_touch.first) return;
    g_as.covered++; g_as.covered_ns += g_touch.ns; g_as.lead += g_touch.first - h.queued;
    if (h.started && h.started <= g_touch.first) { g_as.started++; g_as.issue += g_touch.first - h.started; }
}
// The content a new image of t starts with (storage_mode), decided before the image is made (vka_tex_get: a zero-shared image is made only for ST_ZERO)
static int first_mode(const tex_t *t, const vka_fmt *f, int cpu) {
    int samples = t->d.samples > 1 ? t->d.samples : 1, vpool = t->pool && pool_sparse(t->pool);
    uint64_t seen; uint8_t *c = samples == 1 && t->mem && !vpool ? gw_content(t->mem, t->L.size, &seen) : NULL;   // the content the mode's "holds data" checks look at
    int mode = samples == 1 ? storage_mode(t, c ? c : t->mem, f, cpu, g_first_sampled) : ST_ZERO;
    free(c);
    return mode;
}

// Buffer copies and fills over the storage of images that exist already. On NVN what comes after them in the same submission reads them; the prepare's re-upload once the fence
// is done showed them a submission late, and never in an image the GPU had drawn. The bytes are known at recording when nothing pending wrote the source (gw_content), and are
// uploaded in place then, once for all the copies in a row. An image the GPU drew takes only writes over all of it: around a smaller one the storage holds none of the
// picture; nor from a source that is a drawn image's storage, which does not hold that picture either, nor while the game draws it every frame (drawn_follow)
void vka_tex_gw_apply(VkCommandBuffer cb) {
    if (!g_gw_due) return;
    g_gw_due = 0;
    nvn_pool_use(1); pthread_mutex_lock(&g_tmu);
    int sorted = by_sorted();
    static uint64_t applied;   // (the writes up to it had their turn)
    int up = 0; uint64_t fr = vka_frame();
    for (int i = g_ngw - 1; i >= 0 && !g_gw[i].fence && g_gw[i].seq > applied; i--) {
        const gw_t w = g_gw[i];
        if (w.kind != GW_COPY && w.kind != GW_FILL) continue;
        int j = sorted ? by_before(w.hi) : g_nlive;
        vka_img *im;
        while ((im = by_next(sorted, &j, w.lo, w.hi))) {
            uint64_t a = (uint64_t)(uintptr_t)im->mem, b = a + im->L.size, seen;
            if (im->gw_seen >= w.seq || !im->inited || im->par || im->vpool || im->is_video || im->samples > 1 || im->f.kind >= 3 || img_pool_dead(im) || (!im->from_mem && !im->gpu_owned)) continue;
            if (im->gpu_owned && (im->mip_pgen || img_wb_kind(im) || im->drawn_seq > w.seq || w.lo > a || w.hi < b || (im->wr_run >= 2 && im->wr_frame + 2 >= fr) ||
                                  (w.kind == GW_COPY && gpu_drawn_over((const uint8_t *)(uintptr_t)w.src, w.hi - w.lo, im)))) continue;
            uint8_t *c = gw_content(im->mem, im->L.size, &seen);
            if (c && seen >= w.seq) {
                if (!up++) vka_barrier(cb);
                tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = c;
                img_edges_forget(im);
                im->gw_seen = seen; upload(im, &t, cb);
            }
            free(c);
        }
    }
    applied = g_gwseq - 1;
    if (up) vka_barrier(cb);
    pthread_mutex_unlock(&g_tmu); nvn_pool_use(0);
}

// ---------- Level children ----------
// On the Switch textures over the same pool memory are one storage. A texture whose storage is levels k.. of a live image's (nvn_tex_level_of: the same format and the same
// layout level by level) is a child of that image: par's VkImage seen from level k, not an image of its own. Mario Tennis Fever draws its far shadows through a 3584x3584 depth
// texture over level 1 of its 7168x7168 shadow map and samples the map: made an image of its own, the far shadows never reached the map (a tree's shadow half drawn).
// The parent is looked for where its level k would put it (nvn_tex_parent_off, k 1-4), among the live images of that storage address. Only a parent made first, of one layer and
// one sample, not sparse, soft, zero-shared, video or a child itself; it is not evicted while it has children and neither is remade (img_storage_upgrade). Caller holds g_tmu
static vka_img *level_child(const tex_t *t, const vka_fmt *f) {
    if (!t->mem || t->d.target != NVN_TEXTURE_TARGET_2D || !VKA_ENV("DM_VK_LEVEL_SHARE", 1)) return NULL;
    uint32_t cn = t->d.levels ? t->d.levels : 1;
    for (unsigned k = 1; k <= 4; k++) {
        uint64_t off = nvn_tex_parent_off(&t->d, k);
        if (!off || off > (uintptr_t)t->mem) continue;
        const uint8_t *pm = t->mem - off; int lk; unsigned kk = 0;
        for (vka_img *p = live_first(pm, &lk); p; p = live_next(p, pm, &lk)) {
            if (p->par || p->base || p->rs || p->soft || p->m.z || p->is_video || p->pdead || img_pool_dead(p) || p->f.vk != f->vk || p->layers != 1 || p->samples != 1 ||
                k + cn > p->levels || !nvn_tex_level_of(&p->d, &t->d, off, &kk) || kk != k) continue;
            vka_img *c = calloc(1, sizeof *c);
            if (!c) return NULL;
            c->serial = t->serial; c->mem = t->mem; c->d = t->d; c->L = t->L;
            c->img = p->img; c->f = p->f; c->usage = p->usage; c->aspect = p->aspect; c->cflags = p->cflags; c->nvf = p->nvf; memcpy(c->vf, p->vf, sizeof c->vf); c->fl = p->fl;
            c->w = p->w; c->h = p->h; c->depth = p->depth; c->layers = p->layers; c->levels = p->levels; c->samples = p->samples;
            c->refs = 1; c->inited = 1; c->gpu_owned = p->gpu_owned; c->mode = p->mode; c->pool = p->pool; c->pgen = p->pgen; c->pfin = p->pfin;
            c->par = p; c->lvk = k; p->refs++; p->nkids++;
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
                VLOGQ(tex, "texture serial %llu %ux%u format %#x (%u levels) over level %u of serial %llu's storage (%ux%u, %u levels): that level of its image, not an image of its own (DM_VK_LEVEL_SHARE=0: its own)",
                     (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, cn, k, (unsigned long long)p->serial, p->w, p->h, p->levels);
            return c;
        }
    }
    return NULL;
}
static int share_formats(vka_img *o, const tex_t *t, const vka_fmt *f, VkCommandBuffer cb) {
    if (!cb || !o->refs || !o->inited || img_pool_dead(o) || vka_rp_is_open() || !same_shape(o, t, &o->f, 0)) return 0;
    for (int k = 0; k < 2; k++) { VkFormat need = sampled_need(k ? f->view : f->vk, o); if (need && !img_remake(o, cb, need, 0)) return 0; }
    return same_shape(o, t, f, 0);
}
vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb) {
    if (!t || !t->serial || !vka_ok()) return NULL;
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial);
    if (e) {
        vka_img *im = e->im;
        if (im) { im->last_frame = vka_frame(); img_used(im); }
        uint64_t vep = im && !im->is_video && im->mem ? dm_codec_video_epoch() : 0;
        if (vep && im->vep != vep) {   // (checked again only after a video pool came or went: "Live images" above)
            uint32_t vs = 0; im->vep = vep;
            if (dm_codec_is_video_mem(im->mem, im->L.size, &vs)) {
                im->is_video = 1;
                im->d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
                if (!im->d.stride) im->d.stride = vs ? vs : 7680;
                im->track = 1;
                im->gpu_owned = 0;
                video_registrations(t->serial, im->d.stride);
                VLOGQ(tex, "texture serial %llu: late video pool detection, marked linear (stride %u)", (unsigned long long)im->serial, im->d.stride);
            }
        }
        pthread_mutex_unlock(&g_tmu);
        return im;
    }
    tex_t t_mod = *t;
    uint32_t vs = 0;
    if (dm_codec_is_video_mem(t->mem, t->L.size, &vs)) {
        t_mod.d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
        if (!t_mod.d.stride) t_mod.d.stride = vs ? vs : 7680;
        t = &t_mod;
    }
    vka_fmt f; vka_img *im = NULL; int throttle = 0, reload = 0;
    if (vka_fmt_of(t->d.format, &f)) {
        // An image whose pool was finalized (img_pool_dead) holds that pool's content. One the GPU drew is taken over by a new texture of the same storage and shape (the GPU
        // draws it again, and a large depth buffer is not made twice), but not one whose content came from the storage: the new pool's storage is the new texture's content,
        // and its pages were never protected for that image, so its tracking would not see the CPU's writes there and it kept the old pool's texels (tiles of the scene
        // before; docs/reference/nvn-objects.md "An image of a finalized pool taken over with its old content")
        int lk, block_candidate = 0;
    find_live:
        for (vka_img *o = t->mem ? live_first(t->mem, &lk) : NULL; o && !im; o = live_next(o, t->mem, &lk)) {
            if (o->mem == t->mem && o->f.bpb == f.bpb && compressed(&o->f) != compressed(&f)) { block_candidate = 1; continue; }
            if ((!same_shape(o, t, &f, 1) && !share_formats(o, t, &f, cb)) || (o->base && sparse_gpu(t, &f)) || (img_pool_dead(o) && !o->gpu_owned)) continue;
            int drawn = o->watch > 0 && o->serial != t->serial && drawn_changed(o, t);   // (the CPU wrote the storage after the last draw: that is what the new texture holds)
            if (drawn && o->refs && !img_pool_dead(o)) drawn = 0;   // (still another texture's: the prepare uploads it for both)
            if (drawn || (!o->refs && (t->has_layout || vksm_get(&g_cpuw, t->serial) || park_cpu_wrote(o, t)))) {
                if (drawn) cpuw_take(t->serial, 1);
                // A rejected published map can still be in the short parking window. Left live, it
                // suppresses the replacement's upload in gpu_image_over and prevents its writeback.
                if (drawn || (o->wb_fence && o->mip_pgen)) {
                    reup_dropped(o);
                    if (!park_drop_locked(o)) continue;
                    g_park_reused++;
                    goto find_live;   // live_del invalidated the iterator
                }
                continue;
            }
            im = o; im->refs++;
            if (im->refs == 1 && park_del(im)) g_park_revived++;   // (a parked image taken again: DM_VK_IMG_PARK)
            // DM_VK_GPU_TAKEOVER_RELOAD (live): 1 = a new texture taking over a GPU-drawn image of a finalized pool gets its content from its own storage, as on the console
            // (the new pool's memory holds what the CPU put there, not the old pool's GPU content); 2 = the same for a live pool too (diagnostic)
            { int rl = VKA_ENV("DM_VK_GPU_TAKEOVER_RELOAD", 0); if (rl && o->gpu_owned && o->serial != t->serial && (rl >= 2 || img_pool_dead(o))) reload = 1; }
            if (o->gpu_owned && o->serial != t->serial) {   // (diagnostic: a new texture object reads the GPU-drawn content of an image it did not draw, whatever the CPU wrote to the storage since)
                static int nl; if (nl < VKA_ENV("DM_VK_TAKEOVER_LOG", 64)) { nl++; VLOGQ(tex, "takeover: frame %llu texture serial %llu format %#x %ux%ux%u flags %#x storage %p takes over the GPU-drawn image of serial %llu (pool %s)",
                    (unsigned long long)vka_frame(), (unsigned long long)t->serial, t->d.format, t->d.width, t->d.height, t->d.depth, t->d.flags, (void *)t->mem, (unsigned long long)o->serial, img_pool_dead(o) ? "finalized" : "live"); } }
            int revived = im->pdead;
            if (revived) {
                im->pdead = 0; im->track = (im->mode == ST_TRACK);
                im->serial = t->serial;
            }
            if (t->pool && (im->pool != t->pool || revived)) { uint64_t fin = nvn_pool_fin(), g = nvn_pool_live(t->pool, NULL, NULL); if (g) { im->pool = t->pool; im->pfin = fin; im->pgen = g; } }
            if (reload) {
                im->gpu_owned = 0; upload_fill(im, t, cb);
                static int nr; if (nr < 64) { nr++; VLOG("takeover reload: frame %llu texture serial %llu format %#x %ux%u storage %p: content uploaded from its storage", (unsigned long long)vka_frame(), (unsigned long long)t->serial, t->d.format, t->d.width, t->d.height, (void *)t->mem); }
            } }
        if (!im) im = level_child(t, &f);   // (a texture over mip levels of a live image: that image)
        if (im && !im->par) big_share(im, t);   // (another texture object of the same storage and shape: DM_VK_BIGIMG_MB diagnostic)
        uint32_t vmin = 0, base = sparse_sampled(t, &f) ? sparse_base(t->pool, t->mem, &t->d, &t->L, &vmin) : 0;
        int mode = 0;
        int soft = 0;
        int saver_back = 0; uint64_t up0 = 0;
        uint64_t t_new = 0, t_pruned = 0, t_scanned = 0, t_made = 0, maj0 = 0, min0 = 0;
        if (!im) {
            t_new = now_ns(); maj0 = thr_majflt(); min0 = thr_minflt();
            vka_tex_prune_locked(t->L.size);
            t_pruned = now_ns();
            if (g_npark_keep) park_reused_locked(t->mem, t->L.size);   // (kept parked images over this storage: DM_VK_IMG_PARK_DRAWN_ONCE)
            if (g_group && g_first_sampled) {
                g_touch.slot = -1;
                g_touch.first = g_touch.ns = g_touch.maj = g_touch.min = 0;
                atomic_store_explicit(&g_touch.active, 1, memory_order_relaxed);
                touch_faults(1);
            }
            mode = first_mode(t, &f, cpuw_take(t->serial, 0));
            if (touch_active()) touch_faults(0);
            t_scanned = now_ns();
            soft = !base && soft_want(t, &f, mode);
            if (mode == ST_TRACK || mode == ST_FILL) src_willneed(t, nvn_tex_level_offset(&t->d, soft ? soft_levels(t) : base));   // (GPU content, ST_ZERO, reads none of
            // it; the image's creation below runs while it is read)
            g_zwant = mode == ST_ZERO && !(t->d.flags & NVN_TEXTURE_FLAGS_IMAGE);   // (size: vkz_candidate)
            g_imkind = mode == ST_ZERO;
            vka_imem_ahead_for = t->serial; im = img_create(t, &f, soft ? soft_levels(t) : base); vka_imem_ahead_for = 0;
            g_zwant = 0; g_imkind = 0;
            if (im && soft) soft_note(im, t);   // (a soft texture: from level 1, "Soft textures" above)
            if (im) {
                uint64_t key = vktl_gone_key(t->mem, t->d.width, t->d.height, t->d.format), frame = vka_frame();
                if (g_img_saver.cap && vktl_gone_take(g_saver_gone, key, frame, VKTL_SHIELD_WINDOW)) {
                    im->saver_recurs = 1; g_img_saver.remade++; g_img_saver.remade_bytes += im->bytes;   // (back soon after the saver took it)
                    if (vklr_strong(VKA_ENV("DM_VK_RAM_SAVER", 0)) && VKA_ENV("DM_VK_RAM_SAVER_DIAG", 0)) {
                        saver_back = saver_diag_back(vktl_gone_slot(g_saver_gone, key), rc_identity(im), frame);
                        up0 = mtl_upload_bytes();
                    }
                }
                im->made_frame = frame; im->age_back = (uint8_t)vktl_gone_take(g_age_gone, key, frame, UINT64_MAX);
                im->gpu_again = gpu_take(key, frame, mode == ST_ZERO || mode == ST_TRACK);
                if (im->gpu_again && !starts_empty(t, mode)) im->gpu_again = 0;   // (the storage is read only for an image noted as evicted)
                if ((mode == ST_ZERO || mode == ST_TRACK) && vktl_gone_take(g_sup_gone, key, frame, 3600) && starts_empty(t, mode)) {
                    im->sup_again = 1;
                    if (vka_sup_diag()) sup_take(im);
                }
            }
            if (im && g_nnp) null_pend_note(t->mem);   // (slots of this storage written with the null view: vka_tex_null_flush)
            t_made = now_ns();
        }
        if (t->L.size >= BIG_AHEAD_MIN) vka_imem_ahead_gone(t->serial);   // (its image has its memory now: what was got ahead for it and did not fit, or was not needed, goes)
        if (im && !im->inited) {
            im->vmin = vmin;
            live_add(im);
            big_note(im, t);
            // Its first content through the upload batch when cb is the replay's (vka_dev.c "Upload batches"): staging that retires on the batch's own completion
            uint64_t tb0 = now_ns();
            int ordered = mip_moves && im->d.flags == NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT && !vka_rp_is_open() && mip_find(im);
            VkCommandBuffer ucb = !ordered && !ds_here(im, cb) && cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE;
            uint64_t tb = now_ns() - tb0;
            if (touch_active()) touch_faults(1);
            if (vka_atlas_on() && (mode == ST_TRACK || mode == ST_FILL)) atlas_arrival(im);
            img_first_use(im, t, ucb ? ucb : cb, mode);
            if (touch_active()) touch_faults(0);
            if (ucb) { tb0 = now_ns(); vka_up_point(vka_up_cur(ucb)); vka_up_end(); tb += now_ns() - tb0; }   // the last group, including small uploads done beside the recording
            atomic_fetch_add_explicit(&g_first_batch_ns, tb, memory_order_relaxed);
            if (block_candidate) block_discover(im, cb);
            throttle = ucb != VK_NULL_HANDLE;
            if (t_new && rc_on()) rc_made(im, now_ns() - t_made);
        }
        if (touch_active()) ra_finish();
        if (t_new) {
            uint64_t ns = now_ns() - t_new, maj = thr_majflt() - maj0;
            atomic_fetch_add_explicit(&g_new_ns, ns, memory_order_relaxed); atomic_fetch_add_explicit(&g_new_n, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&g_new_prune_ns, t_pruned - t_new, memory_order_relaxed); atomic_fetch_add_explicit(&g_new_scan_ns, t_scanned - t_pruned, memory_order_relaxed);
            atomic_fetch_add_explicit(&g_new_img_ns, t_made - t_scanned, memory_order_relaxed); atomic_fetch_add_explicit(&g_new_maj, maj, memory_order_relaxed); atomic_fetch_add_explicit(&g_new_min, thr_minflt() - min0, memory_order_relaxed);
            if (saver_back) {
                g_sd.bytes += im->bytes; g_sd.up += mtl_upload_bytes() - up0; g_sd.ns += ns; g_sd.maj += maj;
                if (saver_back == 2) { g_sd.same_bytes += im->bytes; g_sd.same_ns += ns; }
            }
        }
    }
    if (im) { im->last_frame = vka_frame(); img_used(im); }
    if (!vksm_put(&g_smap, t->serial, im) && im) { unref_locked(im); im = NULL; }
    pthread_mutex_unlock(&g_tmu);
    if (throttle) vka_up_throttle();
    return im;
}
vka_img *vka_tex_acquire(uint64_t serial) {
    pthread_mutex_lock(&g_tmu); smap_ent *e = map_get(serial); vka_img *im = e ? e->im : NULL; if (im) { im->refs++; im->holds++; im->last_frame = vka_frame(); img_used(im); } pthread_mutex_unlock(&g_tmu); return im;
}
// References to the live images (at most max), for the replayer's dumps; each dropped with vka_tex_drop. Returns how many were taken
int vka_tex_live_refs(vka_img **out, int max) {
    pthread_mutex_lock(&g_tmu); int n = 0;
    for (int i = 0; i < g_nlive && n < max; i++) { vka_img *im = g_live[i]; im->refs++; im->holds++; out[n++] = im; }
    pthread_mutex_unlock(&g_tmu); return n;
}
// (an image made by its holder, frame generation's outputs, starts with a reference and no hold: its last drop finds holds at 0)
void vka_tex_drop(vka_img *im) {
    if (!im) return;
    pthread_mutex_lock(&g_tmu);
    im_unhold_locked(im);
    unref_locked(im);
    pthread_mutex_unlock(&g_tmu);
}
void vka_block_unref(vka_img *im) {
    pthread_mutex_lock(&g_tmu);
    im_unhold_locked(im);
    if (im->refs > 1) im->refs--; else unref_locked(im);   // (other references: no mapping or image goes, the view memo holds)
    pthread_mutex_unlock(&g_tmu);
}
vka_img *vka_tex_ref(vka_img *im) { if (im) { pthread_mutex_lock(&g_tmu); im->refs++; im->holds++; img_used(im); pthread_mutex_unlock(&g_tmu); } return im; }
void vka_tex_drop_pool(const void *pool) {
    if (!pool) return;
    pthread_mutex_lock(&g_tmu);
    int ndrop = 0;
    uint64_t bytes_dropped = 0;
    for (int i = 0; i < g_nlive; ) {
        vka_img *im = g_live[i];
        if (im->pool == pool) {
            bytes_dropped += im->m.size;
            ndrop++;
            if (park_drop_locked(im)) continue;   // (a parked image of the pool goes now: unref_locked took it off the live list)
            im->pdead = 1;
            im->track = 0;
            live_del(im);   // held images no longer serve new storage lookups
        } else {
            i++;
        }
    }
    // Mip children have serial mappings but no separate entry in g_live.
    if (V.descriptor_join) memo_flush();
    size_t serials = vksm_release_pool(&g_smap, pool, unref_locked);
    if (ndrop || serials) {
        TREG_EACH(id) {
            if (g_treg[id].t.pool == pool)
                redirty_id(id);
        }
    }
    pthread_mutex_unlock(&g_tmu);
    if (ndrop) {
        VLOGQ(tex, "finalized pool %p: removed %d images (%.1f MiB) from the cache", pool, ndrop, bytes_dropped / 1048576.0);
    }
}

_Thread_local int t_view_strict;   // set by id_view's class reinterpretation: a format outside the image's list gives NULL (after it is learned) instead of the image's own format, whose class the shader does not read
VkImageView image_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz, VkFormat *actual, VkImageUsageFlags need) {
    VkComponentMapping id = {0}; if (!swz) swz = &id;
    pthread_mutex_lock(&g_tmu);
    int listed = img_lists(im, fmt) || fmt == raw_unorm_twin(im->f.vk);
    if (!listed) {   // a format outside the image's format list (img_create): its own format instead; the pair is learned for the images made from now on (Learned view formats)
        int learned = 0;   // (only uncompressed colour formats of one texel size: vl_learn checks the pair)
        if (im->f.kind <= 2 && !compressed(&im->f)) { pthread_mutex_lock(&g_vlmu); learned = vl_learn(im->f.vk, fmt, im->w, im->h); pthread_mutex_unlock(&g_vlmu); }
        if (learned)
            VLOGQ(tex, "image VkFormat %d (NVN %#x, %ux%u) asked for a view as VkFormat %d, which its format list does not have: viewed in its own format; learned (images of this format and size made from now on, and in the next runs, take it)", im->f.vk, im->d.format, im->w, im->h, fmt);
        else { static struct { VkFormat a, b; } seen[32]; static int ns; int k = 0;
            while (k < ns && !(seen[k].a == im->f.vk && seen[k].b == fmt)) k++;
            if (k == ns && ns < 32) { seen[ns].a = im->f.vk; seen[ns++].b = fmt;
                VRED("image VkFormat %d (NVN %#x, %ux%u) asked for a view as VkFormat %d, which its format list does not have: viewed in its own format%s", im->f.vk, im->d.format, im->w, im->h, fmt,
                     VKA_ENV("DM_VK_VIEW_LEARN", 1) ? " (an image made before the pair was learned, or the table is full)" : " (DM_VK_VIEW_LEARN=0)"); } }
        if (t_view_strict) { pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
        if (sampled_need(fmt, im)) atomic_store_explicit(&g_memo_again, 1, memory_order_relaxed);
        fmt = im->f.vk;
    }
    if (actual) *actual = fmt;
    // Moved to the front when found: an image shared by many textures (one storage, many views) has a long list, and the draws ask for the same few views again and again
    for (view_ent **pv = &VIEWS(im), *v; (v = *pv); pv = &v->next)
        if (v->f == fmt && v->t == type && v->asp == asp && v->l0 == level && v->nl == nlevels && v->a0 == layer && v->na == nlayers && !memcmp(&v->swz, swz, sizeof *swz)) {
            if (pv != &VIEWS(im)) { *pv = v->next; v->next = VIEWS(im); VIEWS(im) = v; }
            VkImageView hit = (v->usage & need) == need ? v->v : VK_NULL_HANDLE; pthread_mutex_unlock(&g_tmu); return hit; }
    VkImageView view = VK_NULL_HANDLE; VkImageUsageFlags usage;
    VkResult r = image_create_view(im, fmt, type, asp, level, nlevels, layer, nlayers, swz, &view, &usage);
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("image view of serial %llu format %d type %d levels %u+%u layers %u+%u: %d", (unsigned long long)im->serial, fmt, type, level, nlevels, layer, nlayers, r); }
    else { view_ent *v = malloc(sizeof *v); *v = (view_ent){VIEWS(im), view, fmt, type, asp, level, nlevels, layer, nlayers, *swz, usage}; VIEWS(im) = v; if ((usage & need) != need) view = VK_NULL_HANDLE; }
    pthread_mutex_unlock(&g_tmu);
    return view;
}
VkImageView vka_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz) {
    return image_view(im, fmt, type, asp, level, nlevels, layer, nlayers, swz, NULL, 0);
}

// The object each serial was initialized in (vka_texown.h): a Finalize of a copy of a texture object whose original lives on ends nothing
static nvn_hmap g_tex_own;   // serial -> the texture object nvnTextureInitialize ran on (g_tmu)
static int tex_obj_holds(uintptr_t obj, uint64_t serial) {   // read through the guest's mappings: the game may have freed and unmapped the object
    tex_t seen; dm_guest_read_mapped(&seen, obj, sizeof seen);
    return seen.magic == MAGIC('T', 'E', 'X', 0) && seen.serial == serial;
}
// ---------- Memory of very large textures ahead (DM_VK_BIG_AHEAD; vka_imgmem.c) ----------
// The game's thread only notes the new texture. The helper (vk-bigmem) finds out what memory its image will need, as the first draw does, and asks for it. Left to the first draw: textures
// the GPU draws (COMPRESSIBLE; most share zeroed memory), linear and video ones, sparse ones whose image starts at a level only the first draw knows or that has a residency image
enum { BIG_AHEAD_Q = 32 };
static tex_t g_baq[BIG_AHEAD_Q];
static int g_baqn, g_baup;
static pthread_mutex_t g_baqmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_baqcv = PTHREAD_COND_INITIALIZER;
static void big_ahead_probe(const tex_t *t) {
    vka_fmt f; int k;
    if (!vka_fmt_of(t->d.format, &f)) return;
    pthread_mutex_lock(&g_tmu);
    int is3d = t->d.target == NVN_TEXTURE_TARGET_3D;
    if (g_tex_own.klen && nvn_hm_get(&g_tex_own, &t->serial) && !live_first(t->mem, &k) && !soft_want(t, &f, ST_TRACK) && (is3d || (!sparse_sampled(t, &f) && !res_candidate(t, &f, 0)))) {
        g_ahead_probe = 1; img_create_(t, &f, 0, 0, NULL, NULL); g_ahead_probe = 0;
    }
    pthread_mutex_unlock(&g_tmu);
}
static void *big_ahead_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-bigmem");
    for (int left = 0;;) {
        tex_t q[BIG_AHEAD_Q]; int n;
        pthread_mutex_lock(&g_baqmu);
        if (!g_baqn && left) { struct timespec ts = dm_wait_deadline(5000000000ull); dm_cond_wait_until(&g_baqcv, &g_baqmu, &ts); }
        else while (!g_baqn) pthread_cond_wait(&g_baqcv, &g_baqmu);
        n = g_baqn; memcpy(q, g_baq, (size_t)n * sizeof *q); g_baqn = 0;
        pthread_mutex_unlock(&g_baqmu);
        for (int i = 0; i < n; i++) big_ahead_probe(&q[i]);
        while (vka_imem_ahead_make()) {}
        left = vka_imem_ahead_age();
    }
    return NULL;
}
static void big_ahead_ask(const tex_t *t) {
    if (t->L.size < BIG_AHEAD_MIN || !t->mem || !VKA_ENV("DM_VK_BIG_AHEAD", 0) || VKA_ENV("DM_VK_RAM_SAVER", 0) > 0 || t->d.samples > 1 ||
        (t->d.flags & (NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_VIDEO_DECODE | NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) return;
    pthread_mutex_lock(&g_baqmu);
    if (!g_baup) { pthread_t th; g_baup = pthread_create(&th, NULL, big_ahead_main, NULL) ? -1 : 1; if (g_baup > 0) pthread_detach(th); else VRED("the thread for large textures' memory did not start: their first draw asks for it"); }
    if (g_baup > 0 && g_baqn < BIG_AHEAD_Q) { g_baq[g_baqn++] = *t; pthread_cond_signal(&g_baqcv); }
    pthread_mutex_unlock(&g_baqmu);
}
void mtl_tex_init(const tex_t *t) {
    if (!t || !t->serial) return;
    pthread_mutex_lock(&g_tmu); vto_own(&g_tex_own, t->serial, t); pthread_mutex_unlock(&g_tmu);
    big_ahead_ask(t);
}
static void tex_release(tex_t *t);
void mtl_tex_release(tex_t *t) { int l = vka_later_lock(t->serial); tex_release(t); if (l) vka_later_unlock(); }
static void tex_release(tex_t *t) {
    pthread_mutex_lock(&g_tmu);
    if (!vto_release(&g_tex_own, t->serial, t, tex_obj_holds)) {
        static _Atomic uint64_t n; uint64_t k = atomic_fetch_add(&n, 1) + 1;
        if (k <= 4 || !(k & (k - 1))) VLOGQ(tex, "texture serial %llu: Finalize of a copy of its texture object, the original still holds it: its image stays (%llu so far)", (unsigned long long)t->serial, (unsigned long long)k);
        pthread_mutex_unlock(&g_tmu); return;
    }
    vka_later_gone(t->serial);
    smap_ent *e = map_get(t->serial); vka_img *im = e ? e->im : NULL;
    if (e) map_del(t->serial);
    cpuw_take(t->serial, 0);
    if (im) { g_park_ok = 1; unref_locked(im); g_park_ok = 0; }   // (DM_VK_IMG_PARK: the image may wait for a texture object of the same storage and shape)
    pthread_mutex_unlock(&g_tmu);
    if (t->L.size >= BIG_AHEAD_MIN) vka_imem_ahead_gone(t->serial);   // (after g_tmu: an ask still to be looked at finds no owner)
}
// Linear textures the GPU wrote in this submission.
// agl reads small linear render targets back on the CPU, such as a 1x1 R16F one in Donkey Kong Bananza's level; here the image is copied back into the storage
static vka_img **g_wb;
static int g_nwb, g_wbcap, g_wb_mips;
// DM_VK_IMG_WATCH=<serial>[,<serial>…] (diagnostic, live): every frame's GPU writes to those images, with the write's site (who writes a GPU-baked image when it should not)
extern _Atomic uint32_t vka_env_gen;
static int imgwatch(uint64_t serial) {
    static uint64_t ser[16]; static int n; static uint32_t gen = ~0u;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; n = 0; char v[256]; if (vka_env_str("DM_VK_IMG_WATCH", v, sizeof v)) for (char *q = v; *q && n < 16;) { char *e; unsigned long long x = strtoull(q, &e, 10); if (e == q) break; ser[n++] = x; q = *e == ',' ? e + 1 : e; } }
    for (int i = 0; i < n; i++) if (ser[i] == serial) return 1;
    return 0;
}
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
static void drawn_watch(vka_img *im) {   // at a GPU write, g_tmu held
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
static int drawn_changed(const vka_img *im, const tex_t *t) {   // how many samples differ; g_tmu held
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
static vktl_kind g_kinds[VKTL_KINDS];   // under g_tmu
static _Atomic uint64_t g_win_tex[16];
static _Atomic unsigned g_win_n;   // the windows' images, by serial
void mtl_xv_window_tex(uint64_t serial) { atomic_store(&g_win_tex[atomic_fetch_add(&g_win_n, 1) % 16], serial); }
// Whether a draw left out of this target would be lost for good (vktl_kept): never for a window's image, nor for a kind of target the game draws every frame
int vka_tex_kept(const tex_t *t) {
    for (int i = 0; i < 16; i++) if (t->serial && atomic_load(&g_win_tex[i]) == t->serial) return 0;
    uint64_t f = vka_frame();
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial); const vka_img *im = e ? e->im : NULL;
    int kept = (!im || vktl_kept(f, im->wr_frame, im->wr_prev, im->wr_run)) && !vktl_kind_redrawn(g_kinds, vktl_kind_of((uint32_t)t->d.width, (uint32_t)t->d.height, (uint32_t)t->d.format), f);
    pthread_mutex_unlock(&g_tmu);
    return kept;
}
static void frame_drawn(vka_img *im) {   // the game draws this image in this frame (vka_draw.c pass_redrawn, vka_tex_kept)
    uint64_t f = vka_frame(); if (im->wr_frame == f) return;
    im->wr_run = f - im->wr_frame <= VKTL_KEEP_FRAMES ? im->wr_run + 1 : 1; im->wr_prev = im->wr_frame; im->wr_frame = f; im->gpu_first = 0;
    if (!vka_later_running()) vktl_kind_drawn(g_kinds, vktl_kind_of((uint32_t)im->d.width, (uint32_t)im->d.height, (uint32_t)im->d.format), f);
}
void vka_tex_frame_drawn(uint64_t serial) {   // a draw into it is kept for later (vka_later.c): the game drew it in this frame all the same, so a picture drawn every frame is soon known as one
    pthread_mutex_lock(&g_tmu); smap_ent *e = map_get(serial); if (e && e->im) frame_drawn(e->im); pthread_mutex_unlock(&g_tmu);
}
static void img_written_locked(vka_img *im, const char *file, int line, int kind) {
    // A zero-shared image must have memory of its own before any write (vka_tex_own at the write's site): this one did not, so every image sharing its memory sees the write
    if (im->m.z) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("zero-shared image serial %llu %ux%u format %#x written at %s:%d without memory of its own (a write path without vka_tex_own): the images that share its memory see the write",
                                                                            (unsigned long long)im->serial, im->w, im->h, im->d.format, file, line); }
    if (!im->gpu_owned && im->m.size >= big_min()) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64)   // large images: the first GPU write (DM_VK_BIGIMG_MB)
        VLOGQ(tex, "large image serial %llu %ux%u layers %u format %#x (%.1f MiB): first GPU write at frame %llu (%s:%d), sampled by %u draws before, %u other textures over its storage", (unsigned long long)im->serial,
             im->w, im->h, im->layers, im->d.format, im->m.size / 1048576.0, (unsigned long long)vka_frame(), file, line, im->nsamp, im->novl); }
    if (!im->gpu_owned && g_nnp && im->mem) null_pend_note(im->mem);   // (slots of its storage written with the null view now name it: vka_tex_null_flush)
    if (!im->gpu_owned && idlog_serial(im->serial)) VLOG("id log: frame %llu serial %llu first GPU write (%s:%d)", (unsigned long long)vka_frame(), (unsigned long long)im->serial, file, line);
    if (imgwatch(im->serial)) { static int nl; uint64_t f0 = vka_frame(); if (im->wr_frame != f0 && nl < VKA_ENV("DM_VK_IMG_WATCH_LINES", 400)) { nl++; VLOG("img watch: frame %llu serial %llu %ux%u format %#x written at %s:%d (GPU-drawn before %d)", (unsigned long long)f0, (unsigned long long)im->serial, im->w, im->h, im->d.format, file, line, im->gpu_owned); } }
    block_changed(im);   // a direct GPU write supersedes the cached RT contents
    im->gpu_owned = 1;   // A bind reserves the image. Only gpu_written confirms a new write.
    gpr_note(im);
    { frame_drawn(im);
      if (im->kept_ns && im->wr_run >= 8) { vka_pso_kept_every(im->kept_ns); im->kept_ns = 0; } }
    if (kind != VKA_SUP_BIND) gpu_written(im);
    im->drawn_seq = g_gwseq; im->drawn_n++;
    drawn_watch(im);
    if (kind && vka_sup_diag()) sup_mark(im, kind);
    img_used(im);
    if (img_wb_kind(im)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32)   // which GPU writes a copied-back linear texture takes (the copy-back covers the whole image)
        VLOGQ(tex, "linear texture serial %llu %ux%u format %#x: GPU write at frame %llu (%s:%d)%s", (unsigned long long)im->serial, im->w, im->h, im->d.format,
             (unsigned long long)vka_frame(), file, line, im->wb_pending ? ", a copy-back already queued" : ""); }
    // The draw confirms a target bind later, when a draw is actually recorded.
    // Don't retain an image here. An extra reference would prevent parking.
    if (!g_wb_mips && im->mip_pgen && im->L.size <= VKTL_PARK_ONCE_MAX &&
        VKA_ENV("DM_VK_MIP_WRITEBACK", 1)) g_wb_mips = 1;
    if (img_wb_kind(im) && !im->wb_pending) {
        if (g_nwb == g_wbcap) { g_wbcap = g_wbcap ? 2 * g_wbcap : 32; g_wb = realloc(g_wb, (size_t)g_wbcap * sizeof *g_wb); }
        im->wb_pending = 1; im->refs++; g_wb[g_nwb++] = im;
    }
}
void vka_img_written_at(vka_img *im, const char *file, int line, int kind) {
    if (!im) return;
    if (im->par) vka_img_written_at(im->par, file, line, kind == VKA_SUP_CLEAR ? VKA_SUP_PART : kind);   // a level child's write is its parent's
    if (im->is_video) return;
    pthread_mutex_lock(&g_tmu);
    img_written_locked(im, file, line, kind);
    pthread_mutex_unlock(&g_tmu);
}
// A new texture can take over a still-live image after the CPU reused its
// published storage. LOAD and partial draws need the new bytes at every level.
// Check once before the first pass, never rebase a later CPU edit at commit.
void vka_mip_target(vka_img *im, const tex_t *t, VkCommandBuffer cb) {
    pthread_mutex_lock(&g_tmu);
    im->mip_serial = t->serial;
    if (!im->wb_fence || im->gpu_last != im->wb_fence || im->wb_fence > vka_done() ||
        !im->gpu_owned || !im->inited || im->cpu_dirty || im->mip_pgen != im->pgen || !mip_candidate(im) ||
        im->pool != t->pool || im->mem != t->mem || im->L.size != t->L.size || t->has_layout || img_pool_dead(im) ||
        !nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) goto out;
    uintptr_t a = (uintptr_t)im->mem;
    uint64_t n = im->L.size;
    if (g_gml_none || gml_may_write(a, n, 0)) goto out;
    for (int i = 0; i < g_ngw; i++) {
        const gw_t *w = &g_gw[i];
        if (w->seq > im->gw_seen && w->lo < a + n && w->hi > a) goto out;
    }
    if (!nvn_pool_try_use()) goto out;
    if (nvn_pool_live(t->pool, NULL, NULL) == im->pgen && nvn_dirty_span(im->mem, n) == im->span &&
        !dm_guest_unmapped(a, n)) {
        vka_barrier(cb);
        upload_tracked(im, t, cb, 0);
        vka_barrier(cb);
    }
    nvn_pool_use(0);
out:
    pthread_mutex_unlock(&g_tmu);
}
// g_tmu held. A new view can start uploading before the submission
// completes. Schedule a refresh for it, but not for the producer itself.
static void mip_published(vka_img *im) {
    uint64_t a = (uintptr_t)im->mem, n = im->L.size;
    vka_tbuf_wrote(a, n);
    if (V.ub_join || V.ub_shadows) atomic_fetch_add_explicit(&g_ub_write_epoch, 1, memory_order_release);
    gw_grow();
    im->gw_seen = g_gwseq++;
    g_gw[g_ngw++] = (gw_t){a, a + n, 0, im->gw_seen, 0, GW_OPAQUE, 0, NULL};
}
void vka_tex_writeback(VkCommandBuffer cb, uint64_t fence) {
    nvn_pool_use(1);
    pthread_mutex_lock(&g_tmu);
    int any = 0;
    for (int i = 0; i < g_nwb; i++) {
        vka_img *im = g_wb[i]; im->wb_pending = 0;
        if (img_pool_dead(im)) { unref_locked(im); continue; }
        uint32_t bpb = im->f.bpb, h = im->h; size_t row = im->d.stride ? im->d.stride : (size_t)im->w * bpb;
        VkBuffer b; VkDeviceSize o;
        if (row % bpb || !vka_addr((uint64_t)(uintptr_t)im->mem, (uint64_t)row * (h - 1) + (uint64_t)im->w * bpb, &b, &o, NULL) || o % (bpb % 4 ? 4 * bpb : bpb)) {
            VRED_ONCE("linear texture serial %llu (format %#x, row %zu) cannot be copied back into its storage: the CPU reads what it held", (unsigned long long)im->serial, im->d.format, row); unref_locked(im); continue; }
        if (!any) { vka_barrier(cb); any = 1; }
        VkBufferImageCopy c = {o, (uint32_t)(row / bpb), h, {im->aspect, 0, 0, 1}, {0, 0, 0}, {im->w, h, 1}};
        vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &c);
        img_edges_forget(im);
        im->wb_fence = vka_fence_use();   // (the submission this copy is recorded in, as vka_img_written's last_fence: vka_wbfollow.h)
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOGQ(tex, "linear texture serial %llu %ux%u format %#x: the GPU's content copied back into its storage", (unsigned long long)im->serial, im->w, h, im->d.format);
        unref_locked(im);
    }
    g_nwb = 0;
    // CPU copies bypass the buffer commands. Publish the producer's texels in
    // that submission, before its host barrier. Never revisit a retired image.
    if (g_wb_mips) {
        g_wb_mips = 0;
        for (int i = 0; i < g_nlive; i++) {
            vka_img *im = g_live[i];
            if (!im->mip_pgen || !im->refs || !fence || im->gpu_last != fence || img_pool_dead(im)) continue;
            // Never write into a range the CPU may already be reusing, even
            // if the current bytes still match the pre-render upload.
            if (nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) {
                grid_reject(im, "producer_dirty");
                continue;
            }
            int stored = mip_store(cb, im, (uintptr_t)im->mem, NULL);
            if (stored) {
                // The upload hash predates this GPU write. A later clear back
                // to those same bytes must be treated as a real edit.
                img_edges_forget(im);
                im->wb_fence = fence;
                mip_published(im);
                // A conditional marker must never hide the actual writer in gml_entry.
                if (stored == MIP_CONDITIONAL) g_gw[g_ngw-1].value = 1;
                if (im->last_fence < fence) im->last_fence = fence;
            }
        }
    }
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(0);
}
int mtl_tex_gpu_owned(uint64_t serial) {   // nvn_sync.c nvn_ft_poll: the GPU has written the image (render target, copy or clear destination)
    pthread_mutex_lock(&g_tmu); smap_ent *e = map_get(serial); int r = e && e->im && (e->im->gpu_owned || (e->im->par && e->im->par->gpu_owned)); pthread_mutex_unlock(&g_tmu); return r;
}
unsigned mtl_cpu_tex_count(void) {   // live images whose content follows their storage
    pthread_mutex_lock(&g_tmu); unsigned n = 0; for (int i = 0; i < g_nlive; i++) n += g_live[i]->track && !g_live[i]->gpu_owned; pthread_mutex_unlock(&g_tmu); return n;
}
void mtl_pkg_stats(uint64_t *uploads, uint64_t *reuploads) {
    if (uploads) *uploads = g_st_up[ST_TRACK] + g_st_up[ST_FILL] + g_st_up[ST_SPARSE];
    if (reuploads) *reuploads = g_reup + atomic_load_explicit(&g_row_reups, memory_order_relaxed);
}
uint64_t g_redo[REDO_MAX];
int g_nredo;
void redo_add_locked(vka_img *im) {   // (g_tmu held) its guest storage holds a write the next prepare must read again
    if (im && im->par) im = im->par;   // (a level child's storage is its parent's: the parent is uploaded)
    if (!im || im->gpu_owned || im->cpu_dirty) return;
    im->cpu_dirty = 1;
    if (g_nredo < REDO_MAX) g_redo[g_nredo++] = im->serial;
}
// A range the game flushed (nvnMemoryPoolFlushMappedRange) is what the CPU publishes. An image over it whose content the GPU never made, first used as a shader image or before
// the game filled it, is uploaded again and follows its storage from then on; a texture not made yet needs nothing here (nvn_flushed at its first use). An image the GPU wrote, or one
// whose storage the GPU drew over through another texture, keeps its content, and a later such draw ends the following (follow_ends). Asked when the submission is prepared, not
// at the flush: the draws before it are recorded by then. DM_VK_FLUSH_FOLLOW=0 turns it off. This is the profile key tex_flush_upload for every game
typedef struct { uint64_t lo, hi; } flush_range;
enum { FLUSH_BASE = 4096 };
static flush_range g_flr_buf[2][FLUSH_BASE], *g_flr = g_flr_buf[0];
static int g_nflr, g_flrcap = FLUSH_BASE, g_flr_oom, g_flush_pending;
static pthread_mutex_t g_flr_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_flush_followed;
static int flush_cmp(const void *a, const void *b) {
    uint64_t x = ((const flush_range *)a)->lo, y = ((const flush_range *)b)->lo;
    return (x > y) - (x < y);
}
// A load may publish the same buffers thousands of times without submitting. Before growing,
// keep the exact union. An image covering a gap must not start following CPU storage.
static int flush_room_locked(void) {
    if (g_nflr < g_flrcap) return 1;
    if (g_nflr) {
        qsort(g_flr, g_nflr, sizeof *g_flr, flush_cmp);
        int n = 1;
        for (int i = 1; i < g_nflr; i++) {
            flush_range *last = &g_flr[n - 1];
            if (g_flr[i].lo > last->hi) g_flr[n++] = g_flr[i];
            else if (g_flr[i].hi > last->hi) last->hi = g_flr[i].hi;
        }
        g_nflr = n;
        if (n <= g_flrcap / 2) return 1;
    }
    if (g_flrcap > INT_MAX / 2) return 0;
    int cap = g_flrcap * 2;
    flush_range *v = realloc(g_flrcap == FLUSH_BASE ? NULL : g_flr, (size_t)cap * sizeof *v);
    if (!v) return g_nflr < g_flrcap;
    if (g_flrcap == FLUSH_BASE) memcpy(v, g_flr, (size_t)g_nflr * sizeof *v);
    g_flr = v; g_flrcap = cap;
    return 1;
}
void vka_tex_flushed(const void *p, uint64_t n) {   // on the game's thread
    uint64_t lo = (uint64_t)(uintptr_t)p, hi = lo + n;
    if (!p || !n || !VKA_ENV("DM_VK_FLUSH_FOLLOW", 1)) return;
    pthread_mutex_lock(&g_flr_mu);
    // Fast path for several buffers filled in turn.
    for (int i = g_nflr - 1; i >= 0 && i >= g_nflr - 4; i--) {
        flush_range *l = &g_flr[i];
        if (lo > l->hi || hi < l->lo) continue;
        if (lo < l->lo) l->lo = lo;
        if (hi > l->hi) l->hi = hi;
        pthread_mutex_unlock(&g_flr_mu);
        return;
    }
    if (!g_flr_oom && flush_room_locked()) {
        g_flr[g_nflr++] = (flush_range){lo, hi};
        pthread_mutex_unlock(&g_flr_mu);
        return;
    }
    g_flr_oom = 1;
    pthread_mutex_unlock(&g_flr_mu);
    // No room even after merging. Remember exactly the live images this write touched.
    // Release the queue first: prepare holds g_tmu when taking it. Never guess from
    // earlier submissions, and leave ownership decisions until the draws are recorded.
    pthread_mutex_lock(&g_tmu);
    int j = g_nlive;
    vka_img *im;
    while ((im = by_next(0, &j, lo, hi))) im->flush_pending = g_flush_pending = 1;
    pthread_mutex_unlock(&g_tmu);
}
static int flush_takes(vka_img *im) {   // caller holds g_tmu
    if (im->track || im->gpu_owned || im->cpu_dirty || im->par || im->vpool || im->wt || im->is_video || !im->inited || im->samples > 1 || im->f.kind >= 3) return 0;
    if (im->d.flags & (NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) return 0;
    return !img_pool_dead(im) && !gpu_drawn_over(im->mem, im->L.size, im) && nvn_dirty_span(im->mem, im->L.size);
}
static void flush_follow_locked(vka_img *im) {
    if (!flush_takes(im)) return;
    im->follow = 1; redo_add_locked(im);
    if (g_flush_followed++ < 8) VLOGQ(tex, "texture serial %llu %ux%u format %#x flags %#x: the game flushed its storage after its first use: uploaded again, and followed (DM_VK_FLUSH_FOLLOW)",
                                      (unsigned long long)im->serial, im->w, im->h, im->d.format, im->d.flags);
}
void flush_drain_locked(void) {
    static int index;
    pthread_mutex_lock(&g_flr_mu);
    int n = g_nflr, grown = g_flrcap > FLUSH_BASE;
    flush_range *v = g_flr;
    index ^= 1;
    g_flr = g_flr_buf[index]; g_flrcap = FLUSH_BASE; g_nflr = g_flr_oom = 0;
    pthread_mutex_unlock(&g_flr_mu);
    if (n) {
        int sorted = by_sorted();
        for (int i = 0; i < n; i++) {
            int j = sorted ? by_before(v[i].hi) : g_nlive;
            vka_img *im;
            while ((im = by_next(sorted, &j, v[i].lo, v[i].hi))) flush_follow_locked(im);
        }
    }
    if (grown) free(v);
    if (g_flush_pending) {
        g_flush_pending = 0;
        for (int i = 0; i < g_nlive; i++) {
            vka_img *im = g_live[i];
            if (!im->flush_pending) continue;
            im->flush_pending = 0;
            flush_follow_locked(im);
        }
    }
}
void mtl_tex_cpu_written(const tex_t *t) {
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial);
    if (!e) cpuw_take(t->serial, 1);
    else redo_add_locked(e->im);
    pthread_mutex_unlock(&g_tmu);
}
// Whether a region copy already recorded in this prepare writes texels this one also writes: the copies must then be separated by a barrier, since a write-after-write hazard
// between two transfer commands has no order of its own (a tile baked twice in one frame must keep the game's order)
static int reg_write_overlap(const tex_region_write_t *a, const tex_region_write_t *b) {
    if (!a->copied || a->serial != b->serial || a->level != b->level || a->first >= b->first + b->count || b->first >= a->first + a->count) return 0;
    return a->x < b->x + (int32_t)b->w && b->x < a->x + (int32_t)a->w && a->y < b->y + (int32_t)b->h && b->y < a->y + (int32_t)a->h;
}
// Whether copy i needs a barrier before it; *from is the first copy after the last barrier. No more than REG_SCAN copies go without one: a game that writes hundreds of thousands
// of small boxes into a texture between two frames had each compared with all before it, minutes with g_tmu held (Metroid Dread stood still when it loaded again after "Game Over")
enum { REG_SCAN = 256 };
int reg_needs_barrier(const tex_region_write_t *w, int *from, int i) {
    int hit = i - *from >= REG_SCAN;
    for (int j = *from; !hit && j < i; j++) hit = reg_write_overlap(&w[j], &w[i]);
    if (hit) *from = i;
    return hit;
}
tex_region_write_t *g_reg_writes;
int g_nreg_writes, g_reg_writes_cap, g_reg_sent, g_reg_readers;

// A worker can record a patch before its submission reaches the queue. Keep those
// snapshots at the front until a readback is guaranteed to see the transfer.
// Readers pin the snapshots across rt_gpu without holding g_tmu during a GPU wait.
void reg_retire_locked(void) {
    if (!g_reg_sent || g_reg_readers) return;
    uint64_t queued = vka_fence_queued();
    int n = 0;
    while (n < g_reg_sent && g_reg_writes[n].fence <= queued) free(g_reg_writes[n++].data);
    if (n) {
        g_reg_sent -= n;
        g_nreg_writes -= n;
        if (g_nreg_writes) memmove(g_reg_writes, g_reg_writes + n, (size_t)g_nreg_writes * sizeof *g_reg_writes);
    }
}

uint64_t reg_read_begin(void) {
    pthread_mutex_lock(&g_tmu);
    g_reg_readers++;
    uint64_t queued = vka_fence_queued();
    pthread_mutex_unlock(&g_tmu);
    return queued;
}

// Only the bytes in the explicit write may replace GPU content. Do not infer a
// whole-image update from a dirty page, or copy raw bytes into a converted image.
static int reg_gpu_direct(const vka_img *im, const tex_t *t) {
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
    return !(t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) &&
        im->inited && im->serial == t->serial && im->mem == t->mem && im->d.format == t->d.format && im->d.target == t->d.target &&
        im->samples == 1 && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT && (im->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) &&
        !im->half && !im->par && !im->nkids && !im->vpool && !im->block_source && !im->block_writer &&
        bpb && bpb == im->f.bpb && !(16 % bpb) && bw == 1 && bh == 1 && im->f.bw == 1 && im->f.bh == 1;
}

void mtl_tex_write_region(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img) {
    if (!t || !r || !src) return;
    if (vka_picture_trace(r->width)) VLOG("[codec-trace] WriteTexels tex=%llu mem=%p src=%p %dx%d pitch=%zu ns=%llu",
        (unsigned long long)t->serial, (const void *)t->mem, (const void *)src, r->width, r->height, row, (unsigned long long)now_ns());
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial);
    vka_img *im = e ? e->im : NULL;
    if (!im) {
        cpuw_take(t->serial, 1);
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    int gpu = im->gpu_owned, volume = t->d.target == NVN_TEXTURE_TARGET_3D;
    if (img_pool_dead(im) || (gpu && !reg_gpu_direct(im, t))) {
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    if (volume && !gpu) {
        redo_add_locked(im);   // preserve the storage upload for a CPU-owned volume
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    // A storage-backed texture the game updates through WriteTexels gets its content from those writes (the region copies below, or a whole re-upload): it stops following its pages. Tracking
    // it write-protected the pool memory around it, which is shared with command memory, and a large atlas faulted tens of thousands of times (Splatoon Raiders: 57,000 faults,
    // texture prepare 65-79 ms; untracked 5,900 and 1 ms). Its protected pages fault once each and are not protected again. A game that also fills the texture with plain CPU
    // stores is not followed from here on: if one exists, this is where it shows (the texture stays as WriteTexels left it)
    if (!gpu) {
        if (im->track || im->mode == ST_TRACK) { im->track = 0; im->mode = ST_FILL; }
        im->wt = 1;
    }
    const vka_fmt *f = &im->f;
    int nz = r->depth ? r->depth : 1;
    // The raw guest bytes are only the image's texels when no conversion lies between them (depth/stencil, video, a mapped format: the whole-image upload handles those),
    // and only valid Vulkan usage inside the image: otherwise the storage holds the write and the next prepare reads all of it
    if (level >= im->levels || level >= 32) {
        redo_add_locked(im);
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    uint32_t lw = im->w >> level ? im->w >> level : 1, lh = im->h >> level ? im->h >> level : 1;
    // (an image from a finer texture level, a soft or sparse texture's: im->base, its levels are not the texture's; the whole re-upload maps them)
    if (f->kind >= 3 || im->m.z || im->is_video || im->base || (volume && layer0) || r->zoffset < 0 || nz <= 0 ||
        (uint64_t)layer0 + (unsigned)r->zoffset + (unsigned)nz > vka_img_slices(im, level) ||
        r->xoffset < 0 || r->yoffset < 0 || r->width <= 0 || r->height <= 0 ||
        (uint64_t)r->xoffset + (uint64_t)r->width > lw || (uint64_t)r->yoffset + (uint64_t)r->height > lh) {
        redo_add_locked(im);
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    uint32_t bx = (r->width + f->bw - 1) / f->bw;
    uint32_t by = (r->height + f->bh - 1) / f->bh;
    size_t row_bytes = (size_t)bx * f->bpb;
    size_t slice_bytes = row_bytes * by;
    size_t src_row = row ? row : row_bytes;
    size_t src_img = img ? img : src_row * by;
    // Capture the source before returning to the caller. A GPU-owned box becomes one
    // tightly packed copy. Keep existing single-slice staging for storage-backed images.
    int count = gpu ? nz : 1;
    if (!slice_bytes || slice_bytes > SIZE_MAX / count) {
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    size_t bytes = slice_bytes * count;
    for (int z = 0; z < nz; z += count) {
        if (g_nreg_writes == g_reg_writes_cap) {
            int cap = g_reg_writes_cap ? g_reg_writes_cap * 2 : 32;
            tex_region_write_t *p = realloc(g_reg_writes, (size_t)cap * sizeof *p);
            if (!p) goto failed;
            g_reg_writes = p;
            g_reg_writes_cap = cap;
        }
        uint8_t *data = malloc(bytes);
        if (!data) goto failed;
        for (int k = 0; k < count; k++) for (uint32_t y = 0; y < by; y++)
            memcpy(data + (size_t)k * slice_bytes + (size_t)y * row_bytes,
                   src + (size_t)(z + k) * src_img + (size_t)y * src_row, row_bytes);
        g_reg_writes[g_nreg_writes++] = (tex_region_write_t){
            .im = im, .level = level, .first = layer0 + (unsigned)r->zoffset + (unsigned)z, .count = (uint32_t)count,
            .x = r->xoffset, .y = r->yoffset, .w = (uint32_t)r->width, .h = (uint32_t)r->height,
            .gpu = gpu, .serial = im->serial, .data = data, .size = bytes,
        };
        im->refs++;
    }
    pthread_mutex_unlock(&g_tmu);
    return;
failed:
    if (gpu) VRED_ONCE("cannot retain WriteTexels region for GPU texture %llu", (unsigned long long)t->serial);
    else redo_add_locked(im);
    pthread_mutex_unlock(&g_tmu);
}

// ReadTexels can follow WriteTexels before another submission drains the queue.
// Apply the intersections in call order over the GPU readback, including partial rows.
void reg_read_end(uint64_t queued, vka_img *im, unsigned level, unsigned first, int nz, const NVNcopyRegion *r,
                             uint8_t *dst, size_t row, size_t img) {
    if (r->xoffset < 0 || r->yoffset < 0 || r->width <= 0 || r->height <= 0) dst = NULL;
    uint32_t x = r->xoffset, y = r->yoffset, right = x + r->width, bottom = y + r->height;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; dst && i < g_nreg_writes; i++) {
        const tex_region_write_t *w = &g_reg_writes[i];
        if (!w->gpu || w->serial != im->serial || w->level != level || (w->fence && w->fence <= queued)) continue;
        uint32_t wx = w->x, wy = w->y;
        uint32_t x0 = x > wx ? x : wx, x1 = right < wx + w->w ? right : wx + w->w;
        uint32_t y0 = y > wy ? y : wy, y1 = bottom < wy + w->h ? bottom : wy + w->h;
        uint32_t z0 = first > w->first ? first : w->first, z1 = first + nz < w->first + w->count ? first + nz : w->first + w->count;
        if (x1 <= x0 || y1 <= y0 || z1 <= z0) continue;
        size_t b = im->f.bpb;
        for (uint32_t k = z0; k < z1; k++) for (uint32_t j = y0; j < y1; j++) {
            size_t from = (((size_t)(k - w->first) * w->h + (j - wy)) * w->w + (x0 - wx)) * b;
            size_t to = (k - first) * img + (j - y) * row + (x0 - x) * b;
            memcpy(dst + to, w->data + from, (x1 - x0) * b);
        }
    }
    g_reg_readers--;
    reg_retire_locked();
    pthread_mutex_unlock(&g_tmu);
}

// ---------- The frame capture (vka_capture.c, DM_NVN_CAPTURE) and its replayer (vka_replay.c) ----------
// Read under the texture lock: a registry entry (0 = none registered at id; *n = the table's size), a sampler entry, whether the CPU wrote a serial before its image existed,
// and an image a texture would share at its first use (same storage and shape: vka_tex_get), with a reference the caller drops (vka_tex_drop)
// Capture ordinals stay stable as either registry grows. The stream carries the actual ID.
static int capture_id(const reg_pages *pages, int low_count, int high, int index, int *count) {
    int size = high ? pages->count * REG_PAGE : low_count;
    if (count) *count = size;
    if ((unsigned)index >= (unsigned)size) return -1;
    return high ? pages->order[index / REG_PAGE]->base + index % REG_PAGE : index;
}
int vka_cap_treg(int high, int index, int *actual, tex_t *t, view_t *v, uint8_t *has_v, uint8_t *img, int *n) {
    pthread_mutex_lock(&g_tmu);
    int id = capture_id(&g_high_tex, g_ntreg, high, index, n);
    const treg_ent *e = id < 0 ? NULL : high ? page_entry(&g_high_tex, id, sizeof *e, 0) : &g_treg[id];
    if (actual) *actual = id;
    int ok = e && e->t.serial;
    if (ok) { *t = e->t; *v = e->v; *has_v = e->has_v; *img = e->img; }
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
int vka_cap_sreg(int high, int index, int *actual, samp_par *p, int *n) {
    static const samp_par zero;
    pthread_mutex_lock(&g_tmu);
    int id = capture_id(&g_high_samp, g_nsreg, high, index, n);
    if (actual) *actual = id;
    const samp_par *entry = NULL;
    if (id >= 0 && high) {
        const high_sampler *e = page_entry(&g_high_samp, id, sizeof *e, 0);
        if (e && e->registered) entry = &e->p;
    } else if (id >= 0 && memcmp(&g_sreg[id], &zero, sizeof zero)) entry = &g_sreg[id];
    int ok = entry != NULL;
    if (ok) *p = *entry;
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
int vka_cap_cpuw(uint64_t serial) {
    pthread_mutex_lock(&g_tmu);
    int r = vksm_get(&g_cpuw, serial) != NULL;
    pthread_mutex_unlock(&g_tmu);
    return r;
}
vka_img *vka_cap_shared(const tex_t *t) {
    vka_fmt f; vka_img *im = NULL;
    if (!t || !t->mem || !vka_fmt_of(t->d.format, &f)) return NULL;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nlive && !im; i++) if (same_shape(g_live[i], t, &f, 0)) { im = g_live[i]; im->refs++; }
    pthread_mutex_unlock(&g_tmu);
    return im;
}
#endif
