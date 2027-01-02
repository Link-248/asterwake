// What the parts of the texture layer share: vka_tex.c (images and which texture has which), vka_texfmt.c, vka_texgw.c, vka_texup.c, vka_texsparse.c, vka_texmem.c, vka_texover.c, vka_texdrawn.c, vka_texpool.c, vka_texdraw.c, vka_texkeep.c, vka_texread.c, vka_texgrid.c. Only these include it
#pragma once
#if defined(__ANDROID__)
#include "vka_samptable.h"
#include "vka.h"
#include "vka_poolslot.h"
#include "vka_tbuf_parts.h"
#include "gpu/nvn_mtl.h"
#include "gpu/nvn_pools.h"
#include "gpu/nvn_sparse.h"
#include "gpu/nvn_sync.h"
#include "gpu/nvn_deswizzle.h"
#include "gpu/dmsh_abi_vk.h"
#include "gpu/nvn_dirty.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#include "vka_zshare.h"
#include "vka_gml.h"
#include "vka_texlimit.h"
#include "vka_hwm.h"
#include "vka_texprobe.h"
#include "vka_rsslog.h"
#include "vka_lowram.h"
#include "guest/mem_pretend.h"
#include "vka_spvpatch.h"
#include "game_profile.h"
#include "vka_texown.h"
#include "vka_wbfollow.h"
#include "gpu/nvn_tex.h"
#pragma GCC visibility push(hidden)
__attribute__((weak)) int dm_codec_is_video_mem(const void *mem, uint64_t size, uint32_t *stride);
__attribute__((weak)) uint64_t dm_codec_video_gen(const void *mem);
__attribute__((weak)) uint64_t dm_codec_video_epoch(void);
__attribute__((weak)) uint64_t dm_codec_video_writes(void);
__attribute__((weak)) int dm_movie_playing(void);
VkFormatFeatureFlags feats(VkFormat f);
VkFormat srgb_twin(VkFormat f);
VkFormat raw_unorm_twin(VkFormat f);
int vka_fmt_of(int nf, vka_fmt *o);
static inline VkImageAspectFlags aspect_of(int kind) { return kind == 3 ? VK_IMAGE_ASPECT_DEPTH_BIT : kind == 4 ? VK_IMAGE_ASPECT_STENCIL_BIT : kind == 5 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }
static inline int compressed(const vka_fmt *f) { return f->bw > 1 || f->bh > 1; }
void vka_img_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to);
// ---------- Images by serial ----------
typedef struct view_ent { struct view_ent *next; VkImageView v; VkFormat f; VkImageViewType t; VkImageAspectFlags asp; uint32_t l0, nl, a0, na; VkComponentMapping swz; VkImageUsageFlags usage; } view_ent;
#define VKA_SMAP_IM vka_img
#include "vka_smap.h"
extern vksm_epochs g_map_epochs;
extern vksm g_smap;
extern vka_img **g_live;
extern int g_nlive, g_livecap;
extern uint64_t g_live_gen;
vka_img *live_first(const uint8_t *mem, int *k);
vka_img *live_next(const vka_img *im, const uint8_t *mem, int *k);
extern pthread_mutex_t g_tmu;
extern uint64_t g_img_bytes;
extern uint64_t g_atlas_bytes;
enum { AO_POOL, AO_DIRECT, AO_REGISTER, AO_WRITE, AO_UPLOAD, AO_EVENTS };
void atlas_start(uint64_t since);
void atlas_event(uint64_t serial, int event);
void atlas_arrival(const vka_img *im);
extern uint64_t g_img_made_n, g_img_made_b, g_img_evict_n, g_img_evict_b;
extern vktl_load g_img_load;
#define STAGE_BYTES (VKHW_LOAD_BATCH_MB * VKTL_MIB)
extern uint64_t g_soft_n, g_soft_bytes, g_soft_made, g_soft_whole;
extern int g_imkind;
extern _Atomic uint32_t g_tgen, *g_tver, *g_sver;
static inline smap_ent *map_get(uint64_t s) { return vksm_get(&g_smap, s); }
extern int g_scoped;
extern _Atomic uint64_t g_memo_flush, g_memo_miss;
extern _Atomic int g_memo_again;
void memo_flush(void);
int cpuw_take(uint64_t s, int add);
void up_settle(vka_img *im, int keep);   // below: the upload a helper does for it (vka_upmt.h)
void img_destroy(void *arg);
extern _Atomic int g_va_returned;
void img_retired(void *arg);
static inline void im_unhold_locked(vka_img *im) {
    if (!im) return;
    if (im->holds > 0) im->holds--;
    if (!im->holds && im->zold) {
        vka_after(vka_fence_last() + 1, img_retired, im->zold);
        im->zold = NULL;
    }
}
#define VIEWS(im) (*(view_ent **)&(im)->views)
typedef struct { vka_img *im; uint64_t frame; int swapped; } zomb_t;   // swapped: only the image a live texture had before its rebase (img_rebase), under that texture's serial
extern zomb_t *g_zomb;
extern int g_nzomb, g_zombcap;
extern uint64_t g_zomb_n;
int idlog_serial(uint64_t serial);
// Images a pool slot named, let go (g_rel, under g_tmu; DM_VK_POOL_REL_REWRITE, live, default 1): their slots are written again at the next submission (vka_tex_prepare,
// rel_rewrite_locked). On NVN a texture's descriptor stays in the pool after the texture is finalized and still reads its storage, and games read it there (Kirby Air
// Riders' Air Ride menu bakes its vertex lighting with compute dc18 from light-probe textures whose texture objects it finalized after the boot menu). The slot kept the
// view of the destroyed image: the bake read freed memory and the menu came out white, cyan or grey at random until a restart. ponytail: 1024 at a time, the rest by a scan
enum { REL_MAX = 1024 };
extern uint64_t g_rel[REL_MAX];
extern int g_nrel, g_rel_over;
int zomb_keep_locked(vka_img *im);
extern uint64_t g_park_pressure;
extern uint64_t g_park_once_bytes;
extern uint64_t g_ram_total, g_ram_avail;
extern uint64_t g_park_n, g_park_revived, g_park_expired, g_park_reused, g_park_stale, g_unused_n;
extern uint64_t g_sup_n, g_sup_b;
extern vktl_gone g_sup_gone[VKTL_GONE_N];
extern int vka_grid_enabled;
void grid_frame(void);
void grid_copy(uint64_t src,uint64_t dst,uint64_t n,int backed);
// Replay records only immutable values. The command using the image already
// protects its handle through this submission. Read coherent slots after its
// fence, never wait in the trace or retain a texture across submissions.
enum { GRID_SLOTS=48, GRID_SIZE=416*1024 };
void grid_producer(const vka_img *im,const vka_span *s,uint64_t bytes,unsigned checks);
void grid_bound(vka_img *im);
void grid_overlap(const vka_img *im,const vka_img *other,int reader,int copy);
void grid_register(int id,const tex_t *prev,const tex_t *t);
void grid_upload(vka_img *im,const uint8_t *staged,size_t bytes);
void grid_source(const vka_img *im,const tex_t *t,const uint8_t *c,int overlay,int first);
int grid_reject(const vka_img *im, const char *why);
extern uint64_t g_gpu_evicted[3];
extern _Atomic uint64_t g_gpu_regret;
void gpu_gone(const vka_img *im, uint64_t frame, int why);
void gpu_read(vka_img *im, uint64_t frame, uint64_t fence);
void vka_img_read(vka_img *im);
int sup_kept(uint32_t w, uint32_t h, uint32_t fmt, int add);
extern _Atomic uint64_t g_sup_frame;
void vka_sup_report(void);
void sup_note(const vka_img *im, vka_img *const *w, int nw, int hit, int one2d, uint64_t cur);
void sup_log_again(const vka_img *im);
int supersede_frames(void);
void img_overwritten_out(uint64_t cur);   // vka_texover.c
int park_frames(void);
enum { EDGE_PARTIAL = 1, EDGE_WHOLE };
int mip_cpu_clean(vka_img *im);
int mip_candidate(const vka_img *im);
void unref_locked(vka_img *im);
// g_tmu held or new image. A catch-up copy may already have stamped a later fence.
static inline void img_used(vka_img *im) {
    uint64_t f = vka_fence_use();
    if (im->last_fence < f) im->last_fence = f;
}
// An upload recorded into it earlier in this submission, or still on the GPU (uploads leave last_fence alone), is done before it is destroyed
static inline void reup_dropped(vka_img *im) { uint64_t f = vka_fence_last() + 1; if (im->last_fence < f) im->last_fence = f; }
int park_drop_locked(vka_img *im);
int rc_on(void);
void rc_note(vka_img *im);
int img_pressed(void);
int park_once_stale(const vka_img *im, uint64_t cur, int pf);
void park_expire(uint64_t cur);
// Textures of one memory and shape share an image (one storage, many texture objects: a clear through one and a present through another meet), and so do ones of another
// uncompressed colour format of the same texel size whose formats (storage and view) the image's format list takes: they see the image through views in their own format.
// A texture whose format the list lacks gets its own image of its format, and the pair is learned (Learned view formats, below), so the images made from then on, and in
// the next runs from their first use, take it and are shared. Shared without the format, its views fell back to the image's format (vka_view): DKB's R11G11B10 HDR target
// over an RGBA8 texture's memory was drawn and sampled as RGBA8 UNORM, and a colour attachment view in another format than the pipeline's rendering format breaks a valid
// usage rule. The split loses a bit-for-bit reinterpretation between the two formats through the memory in that run, which the format list never allowed anyway; it stays
// for the run without DM_TEMP's file, once the table is full, or under DM_VK_VIEW_LEARN=0. Not compressed textures of another format: a view takes only a format of the image's own compatibility class (BC1 and BC4 blocks have one size, as BC3, BC5, BC7 and ASTC 4x4 blocks have, but no view
// reinterprets one as the other), and view learning takes uncompressed pairs only, so a BC4 texture over a BC1 image's memory was sampled through the BC1 view: garbage.
// Such a texture gets its own image, filled from its own storage; what it loses is GPU content passing between the two through the memory, which compressed textures
// (never render targets) do not have
static inline int img_lists(const vka_img *a, VkFormat v) {   // the image's format list takes views in v (img_create)
    return vkfl_has(&a->fl, a->f.vk, v);
}
int vl_learn(VkFormat a, VkFormat b, uint32_t w, uint32_t h);
int same_shape(const vka_img *a, const tex_t *t, const vka_fmt *f, int learn);
extern pthread_mutex_t g_vlmu;
enum { VIEW_TRIES = 8 };   // tries to remake one image for a view format (vka_img.no_view)
enum { VL_PER_IMAGE = VKFL_MAX };   // learned formats one image takes at most (vka_img.fl.x)   // under g_vlmu
int vl_pair_ok(VkFormat a, VkFormat b);
int vl_formats(VkFormat a, uint32_t w, uint32_t h, int img, VkFormat *out, int max);
VkImageViewType view_type(int target, uint32_t layers);
static inline int pool_sparse(const void *pool) { int sp = 0; return pool && nvn_pool_live(pool, NULL, &sp) && sp; }
static inline unsigned pool_flags(const void *pool) { unsigned f = 0; nvn_pool_live(pool, &f, NULL); return f; }
int upload(vka_img *im, const tex_t *t, VkCommandBuffer cb);
int sparse_gpu(const tex_t *t, const vka_fmt *f);
void sub_range(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t lv, uint32_t ly, uint64_t *off, uint64_t *len);
uint32_t sparse_base(const void *pool, const uint8_t *mem, const nvn_texdesc *d, const nvn_texlayout *L, uint32_t *vmin);
uint32_t dense_floor(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t b);
vka_img *img_create(const tex_t *t, const vka_fmt *f, uint32_t base);
VkResult image_create_handle(const vka_img *im, VkImage *out);
// Where a new image's content comes from. On the Switch a texture is its storage: the GPU reads
// what the pool holds, whoever wrote it. The replay keeps images in memory of their own, so content the CPU put into the storage is copied in:
//   ST_TRACK: uploaded now and again whenever the CPU writes its pages (write-protected after each upload, nvn_dirty.c; vka_tex_prepare re-uploads at the next submission):
//     a packaged layout (BNTX assets: the game loads the file into the pool and sets the layout; only compressed formats used to be uploaded, so every uncompressed asset
//     texture, font sheets among them, read zeros: Donkey Kong Bananza's menus had their panels but no text), CPU-written ones (WriteTexels, packaged data), linear textures in a
//     pool the CPU can write (SMBW's glyph cache, rasterized into an R8 linear texture by the CPU), and block-compressed textures
//     whose storage holds data at their first use (the GPU cannot render into them)
//   ST_FILL: uploaded once: what a CPU_NO_ACCESS or CPU_UNCACHED pool, or a range the CPU flushed before the first use, holds (the CPU cannot or did not say it would write it again)
//   ST_ZERO: GPU content (render targets, copy destinations): cleared
// The GPU writing an image (gpu_owned) ends its tracking: its content is the GPU's from then on. DM_VK_TEX_TRACK=0 uploads ST_TRACK textures once (no write protection)
enum { ST_ZERO, ST_FILL, ST_TRACK, ST_SPARSE };
int idlog_id(int id);
void idlog_watch(uint64_t serial);
static inline int mem_any(const uint8_t *p, uint64_t n) { uint64_t i = 0, v; for (; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); if (v) return 1; } for (; i < n; i++) if (p[i]) return 1; return 0; }
extern uint64_t g_st_up[4], g_reup;
extern _Atomic uint64_t g_up_ns, g_up_bytes, g_row_reups;
extern _Atomic uint64_t g_new_min;
extern struct touch_state { _Atomic int active; int slot; uint64_t first, ns, maj, min; } g_touch;
// Upload helpers only need the flag to count their own faults. The other fields stay under g_tmu.
static inline int touch_active(void) { return atomic_load_explicit(&g_touch.active, memory_order_relaxed); }
static inline void first_read(void) { if (touch_active() && !g_touch.first) g_touch.first = now_ns(); }
extern _Thread_local int g_first_sampled;
int img_pool_dead(vka_img *im);
static inline int img_wb_kind(const vka_img *im);
int follow_ends(vka_img *im);
extern int g_follow;
static inline uint64_t mem_hash(const uint8_t *p, uint64_t n) { uint64_t h = 1469598103934665603ull, v; uint64_t i = 0; for (; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); h = (h ^ v) * 1099511628211ull; } for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h; }
// GPU writes into guest memory. On the Switch a texture is its storage, so a copy, fill or inline update into that memory (or a shader's store into a storage buffer over it)
// changes what the texture reads from then on, in GPU order. Here a texture is an image of its own, which the CPU uploads from the storage when the replay records its first use
// (or again after a CPU write the dirty tracker saw). A GPU write is not a CPU write: it does not fault, and the CPU sees its bytes only when the submission holding it completes.
// Donkey Kong Bananza streams textures that way (a buffer copy into the pool, then the first draw with the texture, in the same submission): the image got the bytes the storage held
// before the copy (an earlier texture's or zeros; ASTC blocks of another block size or all zero decode to NaN on the Adreno 840, so its lamps, rocks and signs rendered as black
// cores with white bloom), and kept them, since no fault ever came. So each GPU write is kept here, in recording order (seq), with its submission's fence:
//   - an upload reads the storage as the GPU will see it at that point: the copies, fills and inline updates not yet done are applied over a copy of the storage (gw_content);
//   - once a write's fence is done, the images over its range whose upload did not include it (gw_seen) are uploaded again (vka_tex_prepare): writes whose bytes the host cannot
//     know at recording (shader stores, texture → buffer copies), and images first used before the write
// Images whose content is the GPU's (gpu_owned: render targets, copy destinations) keep it, as for CPU writes
enum { GW_COPY, GW_FILL, GW_UPDATE, GW_OPAQUE };
typedef struct { uint64_t lo, hi, src, seq, fence; uint32_t kind, value; uint8_t *data; } gw_t;
extern gw_t *g_gw;
extern int g_ngw, g_gwcap;
extern uint64_t g_gwseq, g_gw_over, g_gw_late;
extern _Atomic uint64_t g_ub_write_epoch;
// Where pending writes with known bytes (updates, fills, copies) lie, for vka_tex_storage_pointer: a draw asks for every buffer address it keeps in a uniform buffer
// (PRAGMATA's shaders hold 3 on average), and nearly none is under such a write. One bit for each 256 bytes, the address taken modulo 4 MiB; ranges over 256 KiB in a list.
// A wrong hit only costs the full look. Written with g_tmu held, by the recording thread, which is also the only one that asks
enum { GWK_BITS = 1 << 14, GWK_BIG = 16 };
extern struct gwk { uint64_t bit[GWK_BITS / 64], big[GWK_BIG][2]; int nbig; } g_gwk;
void gwk_note(uint64_t lo, uint64_t hi);
extern int g_gw_due;
extern int mip_moves;
extern uint64_t g_gml_pages, g_gml_none;
static inline int img_by_mem(const void *a, const void *b) { uintptr_t x = (uintptr_t)(*(vka_img *const *)a)->mem, y = (uintptr_t)(*(vka_img *const *)b)->mem; return x < y ? -1 : x > y; }
extern vka_img **g_by;
extern uint64_t *g_by_end, g_by_gen;
extern int g_bycap, g_nby;
int by_room(void);
int by_sorted(void);
static inline int by_before(uint64_t hi) { int lo = 0, h = g_nby; while (lo < h) { int m = (lo + h) / 2; if ((uint64_t)(uintptr_t)g_by[m]->mem < hi) lo = m + 1; else h = m; } return lo; }   // how many start before hi
vka_img *by_next(int sorted, int *j, uint64_t lo, uint64_t hi);
void gw_grow(void);
void gml_poll(void);
// A tracked allocation can lose guest pages after the original upload.
static inline int watch_readable(vka_img *im) {
    return im->track && !im->gpu_owned && im->mem && !img_pool_dead(im) &&
           !dm_guest_unmapped((uintptr_t)im->mem, im->L.size);
}
void watch_scan(VkCommandBuffer cb);
uint8_t *gw_content(const uint8_t *mem, uint64_t n, uint64_t *seen);
int gml_may_write(uint64_t a, uint64_t n, uint64_t done);
enum { MIP_STORED = 1, MIP_CONDITIONAL = 2 };
// An exact buffer copy may feed a new image before its fence. The linear bytes
// are immutable until the end of this submission, even if the producer draws again.
typedef struct {
    VkBuffer buf;
    uint64_t fence;
    uint32_t width, height, levels, format;
    VkBufferImageCopy regions[16];
} mip_snapshot;
int mip_store(VkCommandBuffer cb, vka_img *im, uint64_t target, mip_snapshot **save);
const gw_t *mip_find(const vka_img *im);
int mip_restore(vka_img *im, VkCommandBuffer cb);
uint64_t ft_hash(uintptr_t lo, uintptr_t hi);
// A GPU transfer can replace the image without a CPU fault. The CPU may
// later restore exactly the old bytes. Discard even a helper's pending hash.
static inline void img_edges_forget(vka_img *im) {
    up_settle(im, 0);
    im->edged = 0; im->edge_skipped = 0;
}
static inline void block_changed(vka_img *im) {
    if (im->block_source && im->block_source != UINT64_MAX) im->block_source = 0;
}
extern _Atomic uint64_t g_first_prot_ns, g_first_edge_ns, g_first_batch_ns;
int probe_gpu(uintptr_t a, uint64_t n);
static inline int probe_cpu(const vka_img *im) {
    return im->track && im->span && im->mem && !im->vpool && !im->gpu_owned && !im->is_video && !im->wt && !im->block_source
           && !probe_gpu((uintptr_t)im->mem, im->L.size);
}
typedef struct { unsigned skip, dirty, edge; uint64_t ns, edge_ns; } edge_stats;
extern edge_stats g_edge;
int upload_tracked_sync(vka_img *im, const tex_t *t, VkCommandBuffer cb, int first);
void upload_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb, int first);
int upload_fill(vka_img *im, const tex_t *t, VkCommandBuffer cb);
int upload_level(vka_img *im, const tex_t *t, VkCommandBuffer *cb, uint32_t lv, uint32_t ly);
void upload_levels_end(vka_img *im, const tex_t *t);
// A zero texel block: zeros, except ASTC, whose all-zero block is a reserved mode (the error colour): a void-extent block of colour (0, 0, 0, 0) there
static inline int is_astc(VkFormat v) { return v >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && v <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK; }
extern const uint8_t k_astc_zero[16];
static inline void astc_zero_blocks(uint8_t *p, size_t n) {   // the zeros of unmapped pages, as zero texels
    for (size_t i = 0; i + 16 <= n; i += 16) { uint64_t a, b; memcpy(&a, p + i, 8); memcpy(&b, p + i + 8, 8); if (!(a | b)) memcpy(p + i, k_astc_zero, 16); }
}
int zero_rows(vka_img *im, VkCommandBuffer cb, uint32_t i, uint32_t ly, uint32_t w, uint32_t h, uint32_t bx, size_t pitch, uint32_t y0, uint32_t y1, uint32_t z0, uint32_t z1);
// Tiles across image level i of a sparse residency image (its tile width in texels from the format's granularity)
static inline uint32_t rs_ntx(const vka_img *im, uint32_t i) { uint32_t w = im->w >> i ? im->w >> i : 1; return (w + im->rs_tw - 1) / im->rs_tw; }
int res_level(vka_img *im, uint32_t i, uint32_t band_rows, uint64_t band_bytes);
void copy_bound(vka_img *im, VkCommandBuffer cb, const vka_span *s, uint32_t i, uint32_t ly, uint32_t w, uint32_t h, size_t pitch, uint32_t band_rows, uint32_t k, uint32_t k1, uint32_t y0);
void null_pend_note(const uint8_t *mem);   // (slots written with the null view, waiting for an image of their storage: "Texture objects over storage an image holds")
// Levels and layers of a sparse texture's image whose pages or mappings changed since (gen, stamp), or all of them, gathered from the page table and deswizzled by bands:
// a band is one row of GOB blocks (8 << block height block rows), which is one range of the storage. Bands with nothing mapped are zero texels from the zero buffer, bands that
// did not change (all = 0) are left alone, and runs of mapped bands go through scratch memory of at most 16 MiB a run, gathered from the page table (unmapped pages of a
// band as zero texels): the staging is about what is mapped, never a whole level (Mario Kart World 1.8.0's 6144x6144 RGBA8 array levels, 144 MiB each, have about half of
// their pages mapped at boot, and its 8192x8192 x68 arrays' levels a few MiB in all). A 3D texture's band is one row of blocks of one layer of blocks (nvn_deswizzle_bands3d:
// block rows x block slices, again one range of the storage), and a run stays in one layer of blocks, so it is a box of the image. Until 2026-12-05 3D textures went by
// whole levels: a sparse 3D texture with a few pages mapped was gathered (zeros for the unmapped pages), deswizzled and staged whole each time a mapping in it changed
// (Metroid Prime 4, walking: ~250 MB and ~125,000 page faults a refresh on the replay thread, six in a frame: 0.35-1 s). Each run is a point where the upload batch may
// go to the queue (vka_up_point)
enum { SP_CHANGED = 1, SP_ALL = 2, SP_RETRY = 4, SP_DEFER = 8 };
extern int g_sparse_wait;
uint64_t sparse_need(const vka_img *im);
void sparse_wait_va(uint64_t need);
uint64_t sparse_returned(void);
int upload_sparse_parts(vka_img *im, VkCommandBuffer cb, uint64_t gen, uint64_t stamp, int all, int bind_only);
int upload_sparse(vka_img *im, VkCommandBuffer cb, int all);
int sparse_due(vka_img *im);
void sparse_bind(vka_img *im, VkCommandBuffer cb, int all);
void dirty(int **list, int *n, int *cap, uint8_t **flag, int nslots, int id);
extern int *g_tdirty, g_ntd, g_tdcap;
extern uint8_t *g_tdflag;
typedef struct { tex_t t; view_t v; uint8_t has_v, img; uint64_t pgen; } treg_ent;   // pgen: the texture's pool's Initialize serial at registration (nvn_pool_live)
extern treg_ent *g_treg;
extern int g_ntreg;
// Direct IDs beyond the dense tables have no GPU slot. Keep only pages reached by registration.
enum { REG_PAGE = 256, REG_BUCKETS = 256, TEX_IDS = 1 << 20, SAMP_IDS = 4096 * 4 };
// Walk registered groups in ID order. Reading every empty slot would fault
// the unwritten pages into the first prune or image refresh after growth.
extern uint8_t g_treg_gap[TEX_IDS / REG_PAGE];
static inline int treg_range(int id, int *end) {
    while (id < g_ntreg && g_treg_gap[id / REG_PAGE]) id += REG_PAGE;
    int past = id;
    while (past < g_ntreg && !g_treg_gap[past / REG_PAGE]) past += REG_PAGE;
    *end = past < g_ntreg ? past : g_ntreg;
    return id ? id : 1;   // slot zero is reserved
}
// Keep the plain loop over consecutive groups. A break leaves id short of its end.
#define TREG_EACH(id) \
    for (int id = 0, id##_end = 0; id == id##_end && id < g_ntreg; ) \
        for (id = treg_range(id, &id##_end); id < id##_end; id++)
typedef struct reg_page { int base; struct reg_page *next; void *entries; } reg_page;
typedef struct { reg_page *bucket[REG_BUCKETS], **order; int count; } reg_pages;
extern reg_pages g_high_tex, g_high_samp;
void *page_entry(reg_pages *pages, int id, size_t size, int create);
treg_ent *grow_texture_registry(int id);
treg_ent *direct_texture(int id);
void video_registrations(uint64_t serial, uint32_t stride);
static inline void redirty_id(int id) {   // texture ID id written again at this submission (caller holds g_tmu)
    // A new resident mip range or backing image also changes the recorder's cached view.
    if (g_tver) atomic_fetch_add_explicit(&g_tver[id], 1, memory_order_release);
    dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
}
unsigned redirty_ids(vka_img *im);
int sparse_refresh(vka_img *im, VkCommandBuffer cb, int changed);
uint64_t big_min(void);
int img_own(vka_img *im, VkCommandBuffer cb);
uint32_t soft_levels(const tex_t *t);
void soft_arrays_back(VkCommandBuffer cb);
static inline uint32_t d_levels_of(const tex_t *t) { return t->d.levels ? (uint32_t)t->d.levels : 1; }
extern int g_soft_auto, g_soft_tight;
vktl_cfg img_cfg(void);
int soft_want(const tex_t *t, const vka_fmt *f, int mode);
extern int g_psi_shrink;
void stage_update(const vktl_load *l, uint64_t made, uint64_t now);
int vka_load_staging(void);
extern int g_img_pinned;
uint64_t img_fb_bytes(void);
int gpu_redrawn(const vka_img *im);
int gpu_allowed(const vka_img *im);
void vka_tex_kind_log(void);
typedef struct {
    unsigned groups, ids, eligible, queued, dup, cap, drop, suppressed, reads, covered, started;
    uint64_t bytes, lead, issue, maj, min, ns, covered_ns;
} ra_stats;
extern ra_stats g_as;
extern _Atomic unsigned g_ra_stale;
extern _Atomic uint64_t g_ra_helper_maj, g_ra_helper_min;
static inline int ahead_mode(void) {
    int mode = VKA_ENV("DM_VK_AHEAD_GROUP", 1);
    return mode == 1 || mode == 2 ? mode : 0;
}
void src_willneed(const tex_t *t, uint64_t from);
void img_first_use(vka_img *im, const tex_t *t, VkCommandBuffer cb, int mode);
void img_evict_(vka_img *im, int ids, int reason);
extern uint64_t g_atlas_lim;
extern struct img_saver_state {
    uint64_t budget, anon, swap, gpu, placed, cache, cap, slack, spares, keep, dry_bytes, dry_frame, drain_freed, remade, remade_bytes, evicted, evicted_bytes;   
    uint64_t made;   
    double psi_some10;   
    const char *gpu_source;
    int cpu_known, keep_frames;
    vktl_kgsl kgsl;
} g_img_saver;
extern vktl_gone g_age_gone[VKTL_GONE_N];
extern vktl_gone g_saver_gone[VKTL_GONE_N];
extern struct sd_state {
    unsigned cut[3], back[3], age[4], soon, repeat, different, unknown, eligible, same, kept;
    uint64_t bytes, up, ns, maj, same_bytes, same_ns, high_total, high_cache;
} g_sd;
int saver_diag_back(vktl_gone *slot, rc_key id, uint64_t frame);
void vka_ram_now(uint64_t *total, uint64_t *avail);
uint64_t vka_mem_total(void);
typedef struct { vka_img *im; uint64_t last; int8_t gpu; uint8_t base, saver, room; } prune_ent;
uint64_t rc_writes(uint64_t lo, uint64_t hi, uint64_t seq);
static inline rc_key rc_identity(const vka_img *im) {
    uint64_t desc = ft_hash((uintptr_t)&im->d, (uintptr_t)(&im->d + 1));
    return (rc_key){im->serial, im->pgen, (uintptr_t)im->mem, im->L.size, desc ^ ((uint64_t)im->base << 32) ^ im->half};
}
void rc_made(vka_img *im, uint64_t ns);
void rc_slots(void);
void probe_frame(void);
int atlas_prefetch(void);
int atlas_tight(void);
int light_atlas(const treg_ent *e);
// The texture IDs of a prune's candidates, gathered in one pass over the registrations at its first eviction, instead of redirty_ids' pass per evicted image: an area
// load in Ocarina of Time evicts hundreds of images a prune, and those passes took 0.42 s of the replay thread in 28 long frames (simpleperf, 2026-12-07). Pairs of a
// candidate's index and an ID, sorted by index then ID (the order redirty_ids writes them in); the mapping cannot change before each candidate's own eviction (g_tmu held,
// and evicting one image releases only its own serials). 0 = no memory for the pairs (the caller writes each evicted image's IDs as before)
typedef struct { uint32_t k, id; } rd_pair;
extern rd_pair *g_rdp;
extern uint32_t g_nrdp, g_rdcap;
int prune_ids_gather(const prune_ent *c, int nc);
// GPU-written images overwritten since (DM_VK_IMG_SUPERSEDE, live; vktl_supersede_frames): at most every 10 frames, a GPU-written image unused for 10 frames or more (1800 without RAM saver) goes when
// the GPU wrote, after its last use, another image over its storage (vktl_overwritten). On the console its content is gone then, so the game draws it again before it reads
// it. Ocarina of Time lays its render targets out in shared memory, anew per area and camera: 605 of them, 701 MiB, at one area load, some unused for 4,000 frames
// (2026-12-11). Ten frames: two targets that take turns in the same memory every frame are never unused that long. Compared by guest address, so never a sparse one; never a
// level child or its parent (one image, several textures)
int pfb_avail(void);
VkResult image_create_view(const vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz, VkImageView *out, VkImageUsageFlags *usage);
typedef struct { uint32_t *links[3]; int failed; } drain_slots;
typedef struct { int images, views; uint32_t visits, writes; int bounded; } load_budget;
// Whether an image may be moved to other memory with its content (img_move): not held from outside recording (the present reads img unlocked), not a level child or a level
// child's parent (the children share its VkImage), written at least once (its layout is GENERAL), not sparse, soft, video or zero-shared, and at most 16 levels.
// Single-sample only. Depth and stencil images move too (Ocarina of Time's half-free blocks were all kept by them, up to 202 images in 27 blocks): the copy is recorded into
// the submission's own command buffer with no pass open, as ds_here records a depth image's first content (the Turnip device loss came from a depth image first written in
// the upload batch), and Turnip's vkCmdCopyImage2 disables LRZ for a depth destination (tu_disable_lrz). Leave the old image of a put-off slot write
// (slot_late_locked) in place until the slot has switched to its new image.
// img_unmovable: the first reason an image may not be moved (g_mv_why, named in the drain's log), or -1
int late_names(uint64_t serial);
typedef enum { MOVE_SLOTS_OK, MOVE_SLOTS_CONFLICT, MOVE_SLOTS_BUDGET } move_slots_result;
move_slots_result move_slots(const vka_img *im, const vka_img *n, load_budget *idle);
int drain_view(drain_slots *slots, uint64_t serial, VkImageView old, VkImageView replacement);
extern int g_slots_incomplete;
void img_drain_blocks(uint64_t cur_frame, VkCommandBuffer cb);
void vka_tex_prune_locked(uint64_t request);
// Two live textures of one storage and shape whose formats the first one's image does not list yet: the pair was just learned (same_shape), so the image is remade with it, its
// content copied, and both use it. Until the next run each had an image of its own, and neither saw what the GPU drew through the other
VkFormat sampled_need(VkFormat need, vka_img *im);
int img_remake(vka_img *im, VkCommandBuffer cb, VkFormat need, int storage);
vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb);
vka_img *vka_tex_acquire(uint64_t serial);
void vka_tex_drop(vka_img *im);
extern _Thread_local int t_view_strict;
VkImageView image_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz, VkFormat *actual, VkImageUsageFlags need);
VkImageView vka_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz);
// A linear texture whose GPU writes are copied back into its storage (vka_tex_writeback): one level-free, single-sample colour texture of plain texels
static inline int img_wb_kind(const vka_img *im) { return (im->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) && im->mem && im->samples == 1 && im->f.kind < 3 && im->f.bw == 1; }
// The CPU's writes to the storage of an image the GPU drew. On NVN they land in the texture itself: a new texture object over the storage of a finalized one shows what the game
// put there since, not the old picture, and so does the drawn texture itself. The storage is write-protected at the draw, but a written page alone proves nothing: a fault
// releases up to 1 MiB around it (nvn_dirty.c fault_run), and an upload over a drawn picture cannot be undone. So 32 bytes of every 4 KB are hashed at the draw as well, and
// only a changed sample counts. A write that misses every sample leaves the image as it was. Not in pools the CPU cannot access, where games keep most render targets, nor where
// the GPU may write the storage as a buffer, nor for images whose content is copied back into the storage (linear ones, small mip chains: they follow by themselves)
enum { REUP_UNUSED_FRAMES = 120 };   // (reup_unused)
void drawn_follow(vka_img *im, VkCommandBuffer cb);
void drawn_watch(vka_img *im, const vka_sub *w);   // at a GPU write, g_tmu held
int drawn_landed(vka_img *im, uint64_t lo, uint64_t hi);   // a buffer write of the GPU's into its storage is done; g_tmu held
extern int g_drawn_due;
int drawn_changed(const vka_img *im, const tex_t *t);   // how many samples differ; g_tmu held
// The CPU wrote the texture's storage: uploaded at its first use, or again at the next submission unless the GPU has written it since (then the GPU's content wins)
// cpu_dirty is authoritative. The serials save a live-image scan for ordinary submissions.
enum { REDO_MAX = 4096 };
extern uint64_t g_redo[REDO_MAX];
extern int g_nredo;
void redo_add_locked(vka_img *im);
void flush_drain_locked(void);
typedef struct {
    vka_img *im;
    uint32_t level, first, count;   // array layers or volume slices at this mip
    int32_t x, y;
    uint64_t serial, fence;   // retained patches use the identity, never a retired image pointer
    int gpu;   // the GPU already owned the surrounding texels when the CPU supplied this box
    uint32_t w, h;
    uint8_t *data;
    size_t size;
    int copied;   // the drain recorded its copy (two copies over the same texels need a barrier between them)
} tex_region_write_t;
int reg_needs_barrier(const tex_region_write_t *w, int *from, int i);
extern tex_region_write_t *g_reg_writes;
extern int g_nreg_writes, g_reg_writes_cap, g_reg_sent, g_reg_readers;
void reg_retire_locked(void);
uint64_t reg_read_begin(void);
void reg_read_end(uint64_t queued, vka_img *im, unsigned level, unsigned first, int nz, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img);
extern samp_par *g_sreg;
extern int g_nsreg;
extern int *g_sdirty;
extern int g_nsd, g_sdcap;
extern uint8_t *g_sdflag;
extern VkDescriptorSet g_set;
extern uint32_t g_ntex_slots, g_nsamp_slots, g_nimg_slots;
extern int vka_samp_filter;
extern VkSampler *g_sres;
extern int g_nsres;
extern VkImageView g_null_view;
// ---------- Texture pool reads (DM_VK_POOL_FB) ----------
// A shader whose texture handle the translator could not trace to a slot reads the pool (set 1 binding 0) at an ID the host never sees: agl / gsys lit materials read their
// lightmaps from handles in material records in a storage buffer. A pool slot names only an image already made (write_tex), and no draw binds those textures, so they were
// never made (Ocarina of Time's black walls in Link's house); making an image for every registered texture instead (DM_VK_EAGER_TEX=1) made 6,000 images, 3-4.5 GiB, and
// Android's low-memory killer closed the game (issue #97). Here the GPU reports the IDs it reads: every module made carries vka_spv_pool_fb's code (vka_shader.c hook), which
// sets bit id of a 2^20-bit bitmap (set VKA_POOL_FB_SET binding VKA_POOL_FB_BINDING, a set of its own) before each pool read. Each submission with a draw or dispatch that reads the pool ends with the
// bitmap's first ceil(registered IDs / 8) bytes copied into a host-visible ring slot and then, behind a barrier, the bitmap cleared (vka_tex_pfb_commit); the next vka_tex_prepare after that
// submission's fence takes the slot (pfb_consume_locked). An ID read whose slot holds the null view is written again at this submission with its image made (PFB_WANT:
// write_tex makes it, as a draw's first use would); an ID read whose slot names its image stamps that image used (last_frame, last_fence), so the image cache's LRU prune
// treats pool reads as uses. An image no longer read goes as any other; its slot gets the null view, and a later read makes it again (one frame of the null view). A
// texture first read through the pool reads 0 for the frame that reports it. Memory: the bitmap 128 KiB and the ring 8 x 128 KiB of host-visible memory, a byte per ID.
// The bitmap has a set of its own, bound with the pool's set in one call: in the pool's set (as binding 3 after its 2^20 sampled images, 2^12 samplers and 2^16 storage
// images) Qualcomm's driver never wrote it (0x8034a02c: no bit in 3,602 readbacks; the probe pfbbisect: not written beside 2^20 sampled images, written beside 2^19 or
// fewer, and written in another set), while Turnip did.
// DM_VK_POOL_FB (restart): 1 (default) on, 0 off (the pool's reads name only images made otherwise, as 0.2.2-0.2.7); DM_VK_POOL_FB_EARLY=0: no pixel module gets early
// depth tests (each one that reads the pool then runs its tests after shading). Needs fragmentStoresAndAtomics and update-after-bind storage buffers beyond set 0's
// (a vertex-pipeline module also vertexPipelineStoresAndAtomics, else it reports nothing). Idea and bitmap layout after Anka Native's texture-use feedback (MIT, copyright 2026
// seedds and 2026 EddizEge), which needs a library built with it; here no library change
enum { PFB_BYTES = 1 << 17, PFB_RING = 8, PFB_WANT = 1, PFB_NULL = 2, PFB_MADE = 4, PFB_PENDING = 8, PFB_NEW = 16 };
extern uint8_t *g_pfb_st;   // high two bits hold a buffer view's placeholder class
// A driver which needs a real view for a clear must have that view before publication.
static inline int buffer_class_locked(int id, const treg_ent *e) {
    if (V.null_desc && V.driver_id != VK_DRIVER_ID_QUALCOMM_PROPRIETARY) return 1;
    vka_fmt f;
    int fmt = vka_tbuf_words(e->has_v && e->v.set_format ? e->v.format : e->t.d.format, 0);   // (as vka_tbuf.c views it)
    int cls = vka_fmt_of(fmt, &f) ? (f.kind == 1 ? 2 : f.kind == 2) : 0;
    if (!vka_pool_zero[cls]) { VRED_ONCE("buffer texture ID %d: no zero image for its pool slot", id); return 0; }
    g_pfb_st[id] = (g_pfb_st[id] & 63) | (cls << 6);
    return 1;
}
extern int g_pool_refresh, g_pool_retry;
void pfb_consume_locked(void);
int vka_tex_id_is_buffer(int id);
typedef struct { samp_par p; int registered; } high_sampler;
const samp_par *direct_sampler(int id);
VkSamplerAddressMode wrap(int w);
VkSampler sampler_of(const samp_par *p, int expanded);
VkSampler vka_samp_default(void);
extern VkImage g_fb_im[9];
extern VkImageSubresourceLayers g_fb_sub[9];
extern int g_nfb;
extern uint32_t g_fb_reads;   // three aspect bits per attachment, on the recording thread
extern uint64_t g_fb_bits;
void vka_tex_read(vka_img *im);
int vka_tex_memo_stamp(int id, uint8_t dim, VkImageView v, vka_img **im, uint32_t *ver, uint16_t *bucket, uint32_t *epoch);
static inline uint64_t fb_bit(VkImage img) {
    return UINT64_C(1) << (((uint64_t)(uintptr_t)img * UINT64_C(0x9e3779b97f4a7c15)) >> 58);
}
// A mip-chain pass may sample level n-1 through a view of all levels while
// writing level n. Exclude the attached level only for overlapping layers.
// A 3D sampler sees every slice of its mip.
static inline uint32_t feedback_levels(const vka_img *im, uint32_t l0, uint32_t nl, uint32_t a0, uint32_t na, VkImageAspectFlags aspect, int volume) {
    for (int i = 0; i < g_nfb; i++) {
        if (g_fb_im[i] != im->img) continue;
        const VkImageSubresourceLayers *r = &g_fb_sub[i];
        if (r->mipLevel < l0 || r->mipLevel >= l0 + nl) continue;
        int separate = !volume && (a0 >= r->baseArrayLayer + r->layerCount || a0 + na <= r->baseArrayLayer);
        if (r->mipLevel == l0) {
            // The view includes the attachment. A later ordered clear must wait
            // for the shader read, even if no shader writes memory.
            if (!separate) g_fb_reads |= aspect << (3 * i);
            continue;
        }
        static _Atomic int seen[2];
        if (!atomic_load_explicit(&seen[separate], memory_order_relaxed) && !atomic_exchange(&seen[separate], 1))
            VLOG("a pass samples the texture it renders (serial %llu level %u layers %u+%u) through levels %u+%u layers %u+%u: %s",
                 (unsigned long long)im->serial, r->mipLevel, r->baseArrayLayer, r->layerCount, l0, nl, a0, na,
                 separate ? "separate layers, all levels kept" : "sampled through the levels below it");
        if (!separate) nl = r->mipLevel - l0;
    }
    return nl;
}
VkImageAspectFlags view_aspect(const treg_ent *e, const vka_img *im);
VkComponentMapping vka_tex_components(const treg_ent *e, VkFormat vk);
VkImageView view_of(const treg_ent *e, vka_img *im, int vt_want, int storage, VkFormat ovr, VkFormat *actual);
int storage_able(const vka_img *im, VkFormat need);
// The present thread publishes a slot only after it stops reading img and
// views. Those holds still pin zold through the fence. Any other reader
// blocks remaking the image in place. The caller already holds it once.
static inline int storage_busy(const vka_img *im) {
    return im->holds > 1 && im->holds - 1 > atomic_load_explicit(&im->presented, memory_order_acquire);
}
static inline int img_storage_upgrade(vka_img *im, VkCommandBuffer cb, VkFormat need) { return img_remake(im, cb, need, 1); }
VkFormat img_view_learn_fmt(VkFormat need, vka_img *im);
vka_fmt view_fmt(const treg_ent *e, const vka_img *im);
int treg_dead(int id, const treg_ent *e);
// The other half: a slot written with the null view because no image of its storage and shape existed yet (the game registers the texture it samples before the pass that
// draws the storage, in the same submission) is named when one is made: vka_tex_get notes the new image's storage (g_np_ready), and the next draw that binds the pool
// (vka_draw.c sets_push) writes those slots first (vka_tex_null_flush), as a draw's own binding writes a slot's first image (id_view). The IDs wait in g_np (under g_tmu)
// until named or invalidated. Keep one entry per ID across submissions, even when the game registers a new texture in a still unresolved slot.
enum { NP_MAX = 4096 };
extern int g_np[NP_MAX], g_nnp;
void null_pend_prune(void);
void write_tex(int id, VkCommandBuffer cb, VkWriteDescriptorSet *w, VkDescriptorImageInfo *ii, uint64_t *serial);
void clear_buffer_slot_locked(int id, VkWriteDescriptorSet *pending, int *n);
int slot_put_locked(int b, int id, VkImageView v, uint64_t serial, int why);
void tex_ahead_begin(void);
extern vkps g_sv[3];
// DM_VK_ATLAS_OBSERVE. Only values survive the snapshot, never a reference to
// an image, a view or guest storage. One row per owner serial, even for aliases.
typedef struct {
    uint64_t serial, bytes, pgen, stamp, first, read, draw;
    uint32_t format, id, ver, count[AO_EVENTS], path;
} atlas_image;
typedef struct {
    uint32_t id, ver[PFB_RING];
    uint64_t serial[PFB_RING];
} atlas_slot;
extern struct ao_state {
    atlas_image *im;
    atlas_slot *slot;
    unsigned n, ns, cap, copies, changed, incomplete;
    uint64_t start, end, arrival, burst, made, capture[PFB_RING], skipped, hits, draw;
} g_ao;
void atlas_finish(void);
extern uint64_t g_late_n, g_late_gaveup, g_prep_n, g_late_other;
int slot_late_locked(int id, uint64_t serial, uint64_t fresh, VkImageView v);
static inline int u64_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
void zomb_poll_locked(void);
#pragma GCC visibility pop
#endif
