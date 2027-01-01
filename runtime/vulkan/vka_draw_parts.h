// What the parts of drawing share: vka_draw.c, vka_drawstages.c, vka_drawpass.c, vka_drawrun.c, vka_drawstate.c, vka_drawlog.c, vka_drawcmd.c, vka_pass.c, vka_fixed.c, vka_drawbind.c, vka_drawtex.c, vka_indirect.c, vka_dispatch.c, vka_ndsr.c, vka_drawmesh.c, vka_later.c. Only these include it
#pragma once
#if defined(__ANDROID__)
#include "vka_share.h"
#include "vka.h"
#include "vka_target.h"
#include "vka_spvpatch.h"
#include "vka_texprobe.h"
#include "vka_tf.h"
#include "vka_ub_defer.h"
#include "vka_late_write.h"
#include "vka_skipwarn.h"
#include "vka_gmem.h"
#include "gpu/nvn_mtl.h"
#include "gpu/nvn_pools.h"
#include "gpu/nvn_dirty.h"
#include "gpu/nvn_message.h"
#include "gpu/nvn_program.h"
#include "gpu/nvn_sparse.h"
#include "gpu/nvn_sync.h"
#include "nvn_dbnd.h"
#include "base/plat.h"
#include "vka_gml.h"
#include "game_profile.h"
#include "vka_memu_abi.h"
#include "vka_prepass.h"
#include "vka_deaddraw.h"
#include "vka_wbfollow.h"
#include "vka_rplist.h"
#include "vka_vdef.h"
#include "vka_used.h"
#include <math.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <unistd.h>
#include <stdarg.h>
#pragma GCC visibility push(hidden)
extern VkCommandBuffer g_draw_cb;
extern int g_prof, g_dyn_filter, g_pass_keep, g_vb_filter;
extern int vka_samp_filter;   // set at device initialization
extern uint64_t vka_n_rp;
extern uint64_t g_draws, g_skipped, g_dispatches;
extern _Atomic uint64_t g_skip_kind[2][VKS_REASONS];
uint64_t vka_draw_skip_counts(vka_skip_counts *out);
#define COUNT_SKIP(why) COUNT_SKIP_AS(why, VKS_N)
#define COUNT_SKIP_BASE(why) do { g_skipped++; atomic_fetch_add_explicit(&g_skip_kind[skip_dispatch][why], 1, memory_order_relaxed); } while (0)
extern uint64_t g_skip_dev[VKS_N];
// The cause of a draw or dispatch skipped for its shaders (resolve's bad): a shader the pack's library does not have (VKA_BAD_MISSING) is the pack's, not the driver's
// What a skipped draw counts for the skipped-work notice (vka_skipwarn.h): a refused shader is the driver's; a shader the pack's library lacks counts as missing without the
// run-time layer (DM_VK_LAYER=0 or no layer folder). With it the shader is requested and made while the game runs, so its draws are skipped for a while without a word; one
// that is still missing long after counts as one that could not be made
#define VKA_BAD_STAYS (VKA_BAD_MISSING << 1)   // resolve's bad only: missing for longer than the run-time layer needs (vka_skipwarn.h vks_stays_missing)
int vka_layer_on(void);
#define SKIP_COUNT(bad) do { if (!((bad) & VKA_BAD_MISSING)) g_skip_dev[VKS_SHADER]++; else if (!vka_layer_on()) g_skip_dev[VKS_MISSING]++; else if ((bad) & VKA_BAD_STAYS) g_skip_dev[VKS_UNMADE]++; } while (0)
extern uint32_t g_claim_words;
#define SKIPD(c, ...) do { g_skip_dev[c]++; SKIP_AS(VKS_OTHER, c, __VA_ARGS__); } while (0)   // (SKIP, counted as a device cause)
#define GEO_SKIP(site, ...) SKIPD(VKS_GUESTMEM, __VA_ARGS__)
#define SKIP(...) SKIP_WHY(VKS_OTHER, __VA_ARGS__)
#define SKIP_WHY(why, ...) SKIP_AS(why, VKS_N, __VA_ARGS__)
#define SKIP_AS(why, c, ...) do { COUNT_SKIP_AS(why, c); static _Atomic int n_; if (atomic_fetch_add(&n_, 1) < 4) VRED(__VA_ARGS__); return; } while (0)
// Only in the bounded warning. Read saved keys without asking for a new
// one from a program whose code the game may already have released.
static inline unsigned vertex_key_mask(const prog_t *p) {
    uint8_t key[8]; unsigned mask = 0;
    if (p) for (unsigned i = 0; i < p->nstage && i < 6; i++)
        if (nvn_prog_key_ready(p, i, key)) mask |= 1u << i;
    return mask;
}
int draws_on(void);
void vka_dstate_reset(vka_dstate *d);
enum { LH_GATHER, LH_INLINE, LH_ALIGN, LH_INDEX, LH_COUNT, LH_BIND, LH_TEX };
void late_host(int what, uint64_t id, uint64_t addr, uint64_t size);   // DM_VK_LATE_WRITE
uint64_t vka_stamp(void);
// Old plural records only carry their recorded IDs. Keep that fact with the stage stamp when
// a queue or prepass copies it, so a zero-base stage of local binds can use the packed words directly.
#define RECORDED_HANDLES (UINT64_C(1) << 63)
extern vka_span g_zero, g_sink, g_support, g_vdef;
int statics(void);
void vka_dyn_invalidate(void);
void drv_memo_reset(void);
static inline void stage_writer_init(void);
void rp_miss_reset(void);   // g_miss_n, below: a submission's draws start the render-area miss count again
VkDescriptorSet vka_set_alloc(VkDescriptorSetLayout l);
void rpd_begin(uint32_t w, uint32_t h, uint32_t layers, uint32_t colors);
// ---------- The render pass ----------
typedef struct {
    VkBuffer args, count;
    VkDeviceSize off, co;
    uint64_t ind, cnt, mappings, segments;
    uint32_t n, st, rec, step;
} mdi_source;
extern struct r_state {
    int on, classic; VkRect2D area; uint32_t full_w, full_h, layers, samples; int area_cut, half;   
    uint32_t ncolor; VkFormat cf[8]; uint8_t ckind[8]; VkFormat df, sf;
    uint8_t repeated[4], nrepeated, detached;             
    uint8_t amask, umask;                                
    vka_img *cim[8]; uint32_t clv[8], cl0[8]; int nci;   
    unsigned grid_slots;
    uint32_t zdraws, zlayer;                             
    vka_img *target[9]; unsigned undrawn;                
    p_set_rt rt; int has_rt;                             
    uint32_t cnl[8], dnl; VkExtent2D cext[8], dext;      
    mdi_source mdi;                                      
    int swrite;                                          
    uint32_t bar_pending;   // pending NVN barrier bits and a high bit for the barrier itself (even with bits 0)
    unsigned block_mask;                                 
    unsigned block_new;                                  
    int rt_cont, dread;                                  
    struct { vka_img *im, *sh; uint32_t lv, l0, nl, bw, bh; } bc[8]; int nbc;   
} R;
void block_dirty(int i, VkRect2D r);
void block_mark(int i);
extern ub_queue UB;
extern struct ub_shadow_state {
    int valid;
    uint64_t seq, m_seq, addr, size;
    vka_span span;
} ub_shadow;
extern ub_memo ub_shadows;
int vka_ub_overlaps(uint64_t addr, uint64_t size);
void ub_apply(uint64_t addr, void *out, size_t size);
// Clears waiting for the pass of their targets (vka_rp_clear), in order: the next draw over the same targets opens its pass with them (loadOp CLEAR, or vkCmdClearAttachments),
// anything else does them outside a pass first (pc_flush), as before
enum { NPC = 16 };
extern struct pc_state { int n; p_set_rt rt; vka_pclear c[NPC]; } PC;
// The later rectangle needs its own pass. Move earlier clears on this
// attachment up through the last one it overlaps to the start of that pass.
// A whole clear supersedes just the aspects it sets.
static inline int pc_outside(const vka_pclear *c, vka_pclear **late, int n) {
    const vka_pclear *before[NPC];
    int count = 0, keep = 0, end = n;
    VkRect2D r = c->rc;
    while (end) {
        vka_pclear *a = late[end - 1];
        VkRect2D q = a->rc;
        if (a->ci == c->ci && (a->asp & c->asp) &&
            q.offset.x < r.offset.x + r.extent.width && r.offset.x < q.offset.x + q.extent.width &&
            q.offset.y < r.offset.y + r.extent.height && r.offset.y < q.offset.y + q.extent.height) break;
        end--;
    }
    if (!end) { vka_clear_outside(c, NULL, 0); return n; }
    static int told;
    if (!told) {
        told = 1;
        VLOG("overlapping clears across the render area: serial %llu level %u slot %d aspects %#x, later %d,%d %ux%u",
             (unsigned long long)c->im->serial, c->lv, c->ci, c->asp, r.offset.x, r.offset.y, r.extent.width, r.extent.height);
    }
    for (int i = 0; i < n; i++) {
        vka_pclear *a = late[i];
        if (i < end && a->ci == c->ci) {
            if (!c->whole) { before[count++] = a; continue; }
            a->asp &= ~c->asp;
            if (!a->asp) continue;
        }
        late[keep++] = a;
    }
    vka_clear_outside(c, before, count);
    return keep;
}
// The same targets: the same textures and the same views of them (field by field: the records' padding is not compared)
static inline int view_same(const view_t *a, const view_t *b) {
    return a->set_levels == b->set_levels && a->set_layers == b->set_layers && a->set_format == b->set_format && (!a->set_levels || (a->base_level == b->base_level && a->nlevels == b->nlevels)) &&
           (!a->set_layers || (a->min_layer == b->min_layer && a->nlayers == b->nlayers)) && (!a->set_format || a->format == b->format);
}
int rt_same(const p_set_rt *a, int ha, const p_set_rt *b, int hb);
extern struct zs_state { uint32_t nd, nt, nw, op[8], flips, naw, ns, nb, nrd, ncl, npb, nlc, nbk, nts; } g_zs;
extern int g_zdir, g_zlog_pass;
extern uint32_t g_zlog_n, g_zpart_d;
extern uint32_t g_rtl_gen, g_rtl_w, g_rtl_h, g_rtl_d;
extern int g_rtl_pass;
extern unsigned g_rtl_first, g_rtl_epoch;
extern int g_rtl_skips;
void rtl_update(void);
int rtl_room(void);
__attribute__((cold, noinline)) void rtl_counted_skip(unsigned reason, unsigned device, const char *step, int line, vka_shader *const *sh, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di);
void vka_rtlog_skip(const p_set_rt *rt, int has_rt, const vka_dstate *d, const char *why);
int zlog_room(void);
extern uint64_t g_bar_in, g_bar_kept, g_bar_late;
// Why a draw ended the pass it could have gone on in: after a game barrier it writes memory / reads the texture pool / samples a target; it samples depth after another
// SetRenderTargets of the same targets / writes depth a draw of the pass sampled; and depth writes kept inside the pass (DM_VK_DREAD_KEEP)
enum { PW_WRITES, PW_POOL, PW_TARGET, PW_DSAMPLE, PW_DWRITE, PW_DKEPT, PW_N };
extern uint64_t g_pw[PW_N];
extern uint32_t crash_draws;
extern uint64_t crash_shader, crash_pixel;
extern const char *crash_kind;
static inline void crash_dispatch(const char *kind, uint64_t key) {
    if (atomic_load_explicit(&vka_crash_active, memory_order_relaxed)) vka_crash_mark(kind, 0, 0, key, 0);
}
extern struct iw_batch *g_iw;
void ind_watch_copy(void);   // DM_VK_IND_PEEK=5: the pass's indirect draws (ind_watch)
enum { ZCLEAR_MIN_PIXELS = 1 << 20, ZCLEAR_MAX_DRAWS = 128 };   // DM_VK_ZCLEAR_DRAW: a smaller clear is not worth it; more draws would lose more to the missing early depth rejection
void vka_rp_end(void);
void rt_peek(const char *what, int i, const tex_t *t, const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl);   // DM_VK_TEX_PEEK
static inline unsigned adv_mask(const blend_st *b);
static inline int is_src1(int f) { return f >= NVN_BLEND_FUNC_SRC1_COLOR && f <= NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA; }
static inline int uses_src1(const blend_st *b) { return is_src1(b->src_rgb) || is_src1(b->dst_rgb) || is_src1(b->src_a) || is_src1(b->dst_a); }
// Opens the pass over the bound targets: 0 = it cannot (no target can be an attachment), logged; -1 = no pass needed: the draw has no target and no other effect
int draw_idle(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d);
int rp_begin(const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const vka_dstate *d, int capture, vka_shader *const sh[VKA_NSTAGE]);
// The Vulkan format for NVN vertex format f whose shader input has class want (DMSH_VK_TYPE_*): the format's own when its class matches, else the same layout in that class
// (Vulkan wants the classes equal). An integer format into a float input keeps its own format and *retype says the input's class must change (DMSH_VK_TYPE_SINT / UINT):
// Maxwell's fetch puts the integer's bits in the register the shader bit-casts, so the vertex module is rewritten to declare that input as an integer vector (vka_spvpatch.c).
// 32-bit integers the state asks to convert to floats have no Vulkan format: *retype is VIN_CONVERT, the input is read as an integer and converted in the module.
// VK_FORMAT_UNDEFINED = not mapped
enum { VIN_CONVERT = 3 };
VkFormat vin_format(int f, int want, int *changed, int *retype);
VkFormat vin_device(VkFormat f);
VkBlendFactor bfac(int f);
static inline VkBlendOp bop(int e) { return e >= 1 && e <= 5 ? (VkBlendOp)(e - 1) : VK_BLEND_OP_ADD; }
void dual_want_note(uint64_t key);
static inline int zero_src1(int f) { return f == NVN_BLEND_FUNC_SRC1_COLOR || f == NVN_BLEND_FUNC_SRC1_ALPHA ? NVN_BLEND_FUNC_ZERO : f == NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR || f == NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA ? NVN_BLEND_FUNC_ONE : f; }
// An advanced blend mode as fixed-function factors where one exists: the Porter-Duff modes with uncorrelated overlap, and those of NV_blend_equation_advanced whose formula
// comes down to factors for a premultiplied source: screen S + D - SD, exclusion S + D - 2SD, minus D - S, red / green / blue (one channel of the source, adv_mask). Exact over an opaque target:
// multiply SD + D(1 - As), invert RGB S(1 - D) + D(1 - As), linear dodge S + D (there only where Cs + Cd <= 1: brighter colours come out too bright). ponytail: overlay, darken, dodge, burn, the lights, difference and the HSL modes need
// the target's colour in the shader (VK_KHR_dynamic_rendering_local_read, which Turnip has); logged
static inline unsigned adv_mask(const blend_st *b) { return b->adv >= NVN_BLEND_ADVANCED_MODE_RED && b->adv <= NVN_BLEND_ADVANCED_MODE_BLUE ? 1u << (b->adv - NVN_BLEND_ADVANCED_MODE_RED) : 0xf; }
blend_st adv_blend(blend_st b);
VkPrimitiveTopology topology(int prim, int *expand);
VkPrimitiveTopology topo_class(VkPrimitiveTopology t);
// The key's topology class; a patch list also keys the game's control points (SetPatchSize), which the pipeline's tessellation state and its pre-rasterization library take
static inline void key_topology(vka_gkey *k, VkPrimitiveTopology t, const vka_dstate *d) {
    k->topo = (uint8_t)topo_class(t);
    k->patch_cp = k->topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST ? (uint32_t)d->patch_size : 0;
}
int cpu_read(uint64_t addr, void *out, size_t n);
int rd_cb(void *ctx, uint64_t addr, void *out, size_t n);
int texstats_table(const vka_bstate *s, uint64_t fs, const vka_res *r, int n, vka_img **ims, int *bs, int *ts, int m, int cap);
int texstats_handles(uint64_t fs, const vka_res *r, int n, vka_img **ims, int *bs, int *ts, int m, int cap);
void late_note(uint64_t key, int st, int binding, uint64_t addr, uint64_t size);
void vka_rw_pre(VkCommandBuffer cb);
void vka_rw_point(VkCommandBuffer cb, char kind, uint64_t key, uint64_t a, uint64_t b);
int ssbo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi, uint64_t *physical);
// Driver segments (c0, c2, the push bank) and raw global memory's table, kept from the last draw of this submission that filled them: a draw whose segment holds the same
// bytes binds the same scratch span (DM_VK_DRV_MEMO, live, default 1). Each draw used to fill a fresh 2.5 KB span per segment it reads (memset and fill into scratch, under
// the scratch lock: ~10 KB of writes a draw, ~80 MB a frame in DKB's level), so no two draws' pushes were ever the same and the push dedupe (push_same) never matched them.
// Graphics stages only: an indirect dispatch's counts are copied into its c0 by the GPU (vka_dispatch). A span lives until the submission's fence (vka_scratch_retire at
// its commit), so the memo is forgotten at each submission's start (vka_draw_sub_begin)
typedef struct { VkBuffer buf; VkDeviceSize off; } c0_at;
extern uint64_t g_dm_hit, g_dm_miss, g_dm_stamp;
extern const vka_dstate *prepass_colour;
void vka_draw_words(vka_bstate *b, const p_draw *dw, const p_draw_idx *di);
extern const c0_at *g_mesh_c0;
// Raw global memory's table (dmsh_abi.h DMSH_GMEM_MAP_*): entry 0 empty (its last 8 bytes: the sink, vka_mem_sink), then the placed chunks and the sparse pools' mapped runs by address with delta = device address - guest address, unused entries at ~0,
// and the chunks' lookup hints in word 6 (vka_gmem.h)
// (kept while no segment or sparse mapping comes or goes: vka_mem_gen, nvn_sparse_gen, and DM_VK_DRV_MEMO)
uint64_t vka_mem_gen(void);
extern VkDeviceSize g_spill_cap, g_spill_range;
static inline uint32_t spill_bytes(const vka_shader *cs) {
    for (unsigned i = 0; i < cs->e->bind_count; i++) if (cs->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) return cs->b[i].bytes;
    return 0;
}
int spill_buf(uint32_t slice);
void spill_dispatch(uint32_t x, uint32_t y, uint32_t z, uint64_t ns);
void first_group_dispatch(uint32_t x, uint32_t y, uint32_t z);
VkImageView placeholder(uint8_t dim, int storage);
extern uint64_t g_prof_last, g_prof_t[9], g_prof_s[6], g_prof_n, g_prof_tot;
static inline uint64_t cntvct(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
// ---------- Set 0 from the walk ----------
// The walk has the final set-0 binding, including the vertex move and the overflow slots.
static inline __attribute__((always_inline)) void vka_descriptor_write(VkWriteDescriptorSet *w, unsigned binding, unsigned elem, unsigned desc) {
    *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = binding, .dstArrayElement = elem, .descriptorCount = 1, .descriptorType = (VkDescriptorType)desc};
}
typedef struct { VkWriteDescriptorSet w[512]; VkDescriptorBufferInfo bi[512]; VkDescriptorImageInfo ii[512]; VkBufferView bv[512]; uint64_t ad[512]; uint8_t dim[512]; uint32_t n; } writes_t;   // ad: a guest buffer's address (0 = other); dim: the shape the shader declares (set_no_nulls)
extern writes_t g_w;
extern unsigned g_pending_count;
// Replay thread, level 5 direct 1x1x1 pair only. The original descriptor lookup runs once.
// Only the synchronous vka_dispatch_crumb call may query the current pair.
typedef struct {
    uint32_t k, binding;
    VkDescriptorBufferInfo bound;
    uint64_t words[8], guest;
} cs_meta_row;
extern struct cs_meta_state { unsigned n, live, pair; int filter; cs_meta_row row[2]; } g_cs_meta;
extern uint8_t g_cs_intent[512];
int cs_meta_pair(const vka_res *r, int n);
#if DM_SSBO_DISPATCH_DIAG
extern struct cs_miss_state { int first; uint64_t bits[8], translated[8]; } g_cs_miss;
__attribute__((cold, noinline)) void cs_storage_report(uint64_t key, const vka_res *r, int n);
#endif
extern unsigned g_noutputs;
extern unsigned g_atlas_n;
void outputs_written(void);
int stage_write_plain(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0);
int stage_write_filtered(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0);
__attribute__((cold, noinline)) int cs_meta_writer(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0);
extern __typeof__(&stage_write_plain) stage_writes;
static inline void stage_writer_init(void) { stage_writes = vka_samp_filter ? stage_write_filtered : stage_write_plain; }
extern struct wk_state { int n[VKA_NSTAGE], pool[VKA_NSTAGE]; char why[VKA_NSTAGE][200]; vka_res r[VKA_NSTAGE][512]; } g_wk;
_Static_assert(DMSH_VK_MAX_DESCRIPTORS == sizeof g_w.w / sizeof g_w.w[0] &&
               DMSH_VK_MAX_DESCRIPTORS == sizeof g_wk.r[0] / sizeof g_wk.r[0][0], "layout, walk and descriptor writes must have the same capacity");
int vka_walk_stage(const vka_bstate *, int, const dmsh_vk_entry *, const dmsh_vk_bind *, uint32_t, uint64_t, vka_read_fn, void *,
                   vka_res *, int, int *, char *, size_t, uint64_t, int);
int draw_walk(const vka_dstate *d, int st, const dmsh_vk_entry *e, const dmsh_vk_bind *b, uint32_t align, uint64_t dev_align, vka_read_fn rd, void *ctx, vka_res *out, int max, int *pool, char *why, size_t whyn);
void walk_all(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]);
void walk_compute(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]);
int raw_classes(int st);
void tex_masks(vka_shader *const sh[VKA_NSTAGE], uint64_t tu[5], uint64_t ts[5]);
#include "vka_texkeep.h"
void tex_keep_check(vka_shader *const sh[VKA_NSTAGE]);
int tex_peek_on(uint64_t key);
extern struct pd_state { uint64_t *w; size_t n, cap; } g_pd[2];
void vka_compute_push_invalidate(void);
extern uint64_t g_pd_skip, g_pd_push, g_pd_skip_all, g_pd_push_all, g_pd_delta_w, g_pd_delta_all;
extern int g_sets_dry, g_dry_pool;
int sets_push(const vka_layout *lay, VkPipelineBindPoint bp, int any_pool);
void memu_bind_arena(void);
int bind_log_hit(uint64_t a, uint64_t b);
typedef struct {
    VkDescriptorBufferInfo info;
    uint32_t resource_index;
} lighting_snapshot;
int bind_sets(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, VkPipelineBindPoint bp, c0_at *c0, uint32_t first_write, const lighting_snapshot *lighting);
int ahead_images(vka_shader *const sh[VKA_NSTAGE]);
int make_images(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int dry);
int draw_writes(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d);
int bar_hazard(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d);
int depth_sampled(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d);
// A bounded metadata snapshot after a geometry miss. No placement or reads of guest bytes.
// Replay thread only. A probe at an unknown extent checks the first element, never the entire draw.
enum { GEO_VERTEX, GEO_VERTEX_UNKNOWN, GEO_INDEX, GEO_INDEX_INDIRECT };
__attribute__((cold, noinline)) uint64_t geometry_miss(unsigned kind, uint64_t addr, uint64_t bytes, unsigned alignment);
__attribute__((cold, noinline)) void geometry_prefix_pair(const vka_dstate *d, unsigned used, uint64_t sample, uint64_t ib);
__attribute__((cold, noinline)) void geometry_pair(const vka_dstate *d, unsigned used, uint64_t sample, int multi, unsigned records, int ready);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// firstIndex can skip a hole. Remember contiguous coverage through the logical
// pool end, or the size of a small tail that still needs its runs checked.
typedef struct {
    uint64_t addr, fence, mapping, segment, finalizations, physical, span, split;
    VkBuffer buf;
    VkDeviceSize off;
} index_tail_hit;
const index_tail_hit *index_tail(uint64_t addr);
static inline int index_tail_pending(const index_tail_hit *t) {
    return vka_ub_overlaps(t->addr, t->span) || vka_ub_overlaps(t->physical, t->span);
}
typedef struct { uint64_t fence, pages, segments, fin; } geometry_epoch;
static inline int geometry_current(const geometry_epoch *e) {
    return !UB.n && e->fence == vka_rp_fence() && e->pages == nvn_sparse_gen() &&
           e->segments == vka_mem_gen() && e->fin == nvn_pool_fin();
}
void geometry_gather(uint64_t a, uint64_t n, unsigned width, int indirect, int vertex, geometry_epoch *batch, vka_span *out);
void index_gather(const p_draw_idx *di, int indirect, geometry_epoch *epoch, vka_span *out);
#endif
// A direct draw names the entire index range. An indirect draw only supplies the base,
// so it cannot use a sparse run whose end may be before the last index read by the GPU.
static inline int index_range(const p_draw_idx *di, int indirect, size_t isz, VkBuffer *b, VkDeviceSize *off) {
    uint64_t n = indirect ? isz : isz * (uint64_t)(di->count > 0 ? di->count : 1);
    if (!vka_addr(di->ibuf, n, b, off, NULL)) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        if (indirect) {
            const index_tail_hit *t = index_tail(di->ibuf);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
            if ((!t || t->span < isz) && (unsigned)di->itype <= 2 && !UB.n)
                return vka_geometry_view(di->ibuf, 0, isz, 1, b, off);
#endif
            if (!t || (unsigned)di->itype > 2 || t->span < isz ||
                (t->addr % isz) || (t->off % isz) || (UB.n && index_tail_pending(t))) return 0;
            *b = t->buf; *off = t->off;
            return 1;
        }
#endif
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        if (indirect || di->count <= 0 || (unsigned)di->itype > 2) return 0;
        if (vka_buffer_run(di->ibuf, n, b, off, NULL) != n)
            return !UB.n && vka_geometry_view(di->ibuf, n, isz, 1, b, off);
#else
        if (indirect || di->count <= 0 || (unsigned)di->itype > 2 || vka_buffer_run(di->ibuf, n, b, off, NULL) != n) return 0;
#endif
    }
    return !(*off % isz);
}
int ub_hazard(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int mesh, const p_draw *dw, const p_draw_idx *di);
int resolve(const prog_t *p, int st, vka_shader **out, unsigned *bad);
void inst_reset(void);
void inst_reset_on_ub(void);
int vegetation_cut_p(const vka_dstate *d, vka_shader *const *sh);   // (below; the look-ahead of vka_drawmesh.c asks it for the draws it prepares)
VkViewport draw_viewport(const vka_dstate *d, uint32_t fw, uint32_t fh);
// DM_VK_MESH_SKIP=<mesh key>,...: the draws of those mesh shaders are skipped. The draw site and the look-ahead of vka_drawmesh.c both ask, so through compute a
// skipped draw's task and mesh work is left out too (its writes as well: list a prepass that writes guest memory only together with the passes that read it)
typedef struct { uint32_t gen; const char *v; } live_str;   // a string switch, looked for again only when one changed (vka_env_gen): getenv walks some 200 variables, at every draw or dispatch
static inline const char *live_get(live_str *l, const char *name) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (l->gen != g) { l->gen = g; l->v = getenv(name); }
    return l->v;
}
int mesh_skip(uint64_t key);
// The look-ahead walks bindings from its own stamped copy of the queue state.
#define vka_walk(bindings, ...) draw_walk((const vka_dstate *)(bindings), __VA_ARGS__)
#include "vka_memu_order.h"
enum { MEMU_MAX = VKA_MEMU_ORDER_MAX };
// occ: a draw of a task shader the occlusion test lists, with the source of its header (below: obuf / ooff its bank's rows 3-6 and row 771 in placed guest RAM, ovp its
// viewport and depth range as drawn, oflags its depth fixup); ohdr: its header's place + 1 in the batch's pyramid buffer (0: it binds a header saying there is none)
typedef struct { int ok, rec, indexed, points, soa, task, mesh; vka_shader *vs, *ts, *ms, *tcs, *mcs; vka_layout tl, ml; VkPipeline tp, mp;
                 int tgrp, mgrp; int occ, ohdr; uint32_t oflags; c0_at c0[2]; float ovp[6]; VkBuffer obuf[2]; VkDeviceSize ooff[2]; } memu_ent;   // soa: its vertex order; tgrp, mgrp: the dispatch its task or mesh step shares + 1 (DM_VK_MEMU_MANY), 0 its own
extern struct mb_state { int live, ntask, bars, writes, soa, search;
                vka_memu_plan plan; uint64_t direct;
                int guard, hollow, setup, dist, pending; uint8_t missing[MEMU_MAX]; vka_memu_order o; memu_ent e[MEMU_MAX]; uint16_t bar[MEMU_MAX]; vka_span rec; VkBuffer arena, ctl; uint32_t cap; int fresh;
                int occ_on, occ_clr, occ_dep, occ_n, occ_levels; const p_set_rt *occ_rt; vka_img *occ_im; uint32_t occ_lv, occ_l0, occ_w, occ_h, occ_tab[VKA_MEMU_OCC_MAX_LEVELS][4];
                VkImageView occ_view; VkPipeline occ_pipe; VkPipelineLayout occ_pl; vka_span occ, occ_none; VkDeviceSize occ_hs, occ_bytes; } MB;
void memu_drop_after_barrier(void);
memu_ent *memu_find(void);
void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di);
void shaders_used(vka_shader *const sh[8]);
static inline uint64_t ss_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
int bisect_drop(vka_shader *const *sh);
int vka_ind_split(void);
void ind_note_dispatch(uint64_t key, const vka_res *r, int n);
enum { IW_BATCH = 512, IW_RING = 32 << 20, IW_LINES_EACH = 8 };
typedef struct { uint64_t vs, ps, ind, cnt, ib, vb; uint32_t pos, n, step, at; } iw_draw;   // at: its count, then its records, in the batch's copy
struct iw_batch { uint64_t frame; const uint8_t *ptr; int n; struct { VkBuffer args, count; VkDeviceSize off, co; } src[IW_BATCH]; iw_draw d[IW_BATCH]; };
void ind_watch(vka_shader *const *sh, const mdi_source *src, uint64_t ind, uint64_t cnt, uint32_t n, uint32_t step, int indexed, uint64_t ib, uint64_t vb);
int ind_peek(vka_shader *const *sh, uint64_t ind, uint64_t mdi, uint32_t mdi_n, uint32_t mdi_st, int indexed);
extern vka_shader *g_fs_sub;
extern int g_pp_side;
int vka_mdi_gpu(int indexed, uint32_t n, uint32_t stride);
int indirect_count(uint64_t addr, uint32_t *count);
int single_indirect(uint64_t a, uint32_t bytes, VkBuffer *buf, VkDeviceSize *off);
uint32_t mdi_stride(uint64_t ind, uint32_t n, uint32_t st, uint32_t rec, mdi_source *out);
uint32_t mdi_prepare(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, mdi_source *out);
uint32_t mdi_cpu(int indexed, uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st);
// <<vka_later.c
// Draws made up later (vka_later.c; on the submit thread, but for vka_later_gone). A draw into a picture the game keeps (vka_tex_kept) whose shader (DM_VK_DRAW_LATER=2: or pipeline) is not
// ready would be missing for good. It is kept here with what it reads and drawn as soon as it can be, in order; the game never waits for a shader. Until then the picture is incomplete.
// - What the game may overwrite (index, vertex, uniform and storage buffers of at most LATER_COPY bytes) is copied: by the CPU, so handles in it can be read, and by the GPU at the
//   draw's place in the command buffer, so the updates recorded before it are in it. A larger buffer is read where it is.
// - Later draws into the same target, or into a kept one that reads it, are kept too, and so is a clear (vka_exec.c does it, vka_later_op); one that covers a kept draw drops it.
// - Work that cannot be kept (a copy, a mesh or indirect draw, a dispatch) and that writes such a target, writes what a kept draw is known to read, or reads such a target for
//   good first has the kept draws it depends on done (later_do): their pipelines are waited for, as every draw did before, and those that lack a shader are given up where it writes the target.
// - A depth buffer the game draws every frame is not held back for a kept picture: a draw that tests against one is not kept.
// - A sampled texture that is given away, released or drawn over since, a released target or program, or a shader that writes memory: the draw is left out.
// - A target drawn into in LATER_FRAMES frames while draws wait is no kept picture: its draws that lack a shader are given up, the others drawn.
// ponytail: mesh, indirect and transform feedback draws are not kept; the copies' blocks stay for the run (64 MB at most, none in a game that misses nothing)
enum { LATER_MAX = 512, LATER_BLOCK = 4 << 20, LATER_BLOCKS = 16, LATER_COPY = 1 << 20, LATER_FRAMES = 8, LATER_S = 120, LATER_IDS = 512, LATER_CLEAR = 64 };
typedef struct later_tex { struct later_tex *next; tex_t t; uint64_t frame; int frames; uint64_t made, hold; } later_tex;   // made: writes by draws made up; hold: the run in which a draw that reads it still waits
typedef struct later {
    struct later *next; vka_dstate d; p_set_rt rt; p_scissor sc; int has_sc, idx, origin, origin_dev, zero; p_draw dw; p_draw_idx di;
    uint32_t op, op_size; uint8_t arg[LATER_CLEAR];   // op: a clear, not a draw
    later_tex *tt[9]; uint64_t target[9], all[9], ps[5], t0; int dead, need; unsigned cleared;   // target: what it draws into, in order; all: what is bound; need: its pipeline is waited for   // cleared: colour targets a clear of another draw's took since, a bit each
    int exact, nid; struct { uint32_t id, ver; uint64_t serial, seq, made; } id[LATER_IDS];   // what it may sample; exact: what it does sample (its shaders were known)
} later;
extern int vka_later_n;
extern uint64_t vka_later_gen;
extern int g_lt_run, g_lt_wait;
int later_can(const vka_dstate *d, int has_rt, const p_draw *dw, const p_draw_idx *di);
static inline int later_kept(const p_set_rt *rt) {
    for (int i = 0; i < 9; i++) { const tex_t *t = i == 8 ? rt->depth : i < rt->n ? rt->color[i] : NULL; if (t && vka_tex_kept(t)) return 1; }
    return 0;
}
int later_kept_pass(const p_set_rt *rt);
static inline int later_depth_ok(const vka_dstate *d, const p_set_rt *rt) { return !rt->depth || rt->n <= 0 || !(d->ds.dt || d->ds.st) || vka_tex_kept(rt->depth); }
static inline int later_writes(vka_shader *const sh[VKA_NSTAGE]) { for (int st = 0; st < 5; st++) if (sh[st] && vkpp_binds_write(sh[st]->b, sh[st]->e->bind_count)) return 1; return 0; }
void later_settle_rt(const p_set_rt *rt);
void later_settle_reads(const vka_dstate *d, int reads);
int later_due(const vka_dstate *d, const p_set_rt *rt, const p_draw *dw, const p_draw_idx *di);
int later_take(const vka_dstate *d, const p_set_rt *rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di);
int vka_nvn2(void);
int vka_is_ndve_key(uint64_t k);
VkPipeline cs_pipe(vka_shader *cs, const vka_layout *lay);
int ndsr_fsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, int kernel);
#ifdef NX_FSR4_LITE
#include "vka_f4.h"
int ndsr_fsr4(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int transfer);
#endif
extern _Atomic int g_ndsr_fits, g_scene_low, g_dlss_ran;
int ndsr_iface(const vka_shader *s);
int ndsr_rgb10a2_supported(void);
int ndsr_sgsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, int unorm_mode);
void vka_disp_settle(VkCommandBuffer cb);
#pragma GCC visibility pop
#endif
