// The command encoder thread (DM_VK_ENC, live, default 1): the replay thread's vkCmd* calls into the submission's command buffer are copied into a lock-free SPSC
// ring (vka_enc.h) and executed on a dedicated thread, overlapping replay-thread work with driver recording.
//
// - Only calls into the command buffer the replay thread records (vka_enc_start ... vka_enc_stop) are deferred; every other thread, and that thread for any other
//   command buffer, calls the driver directly (the vk table's vkCmd* entries go through here: vka_enc_install).
// - Arguments are copied inline into compact 8-byte-aligned records when the call is made (a pNext chain the encoder does not copy syncs the ring and goes directly),
//   so the caller may reuse its memory at once. Objects named by calls stay alive until the submission's fence.
// - vka_enc_stop / vka_enc_sync drain the ring via vka_enc_wait_tail (short cntvct_el0-bounded adaptive spin, then futex sleep; zero seq_cst / dmb ish on the hot path).
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_enc.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define ENC_FNS(X) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdUpdateBuffer) X(vkCmdFillBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdResolveImage) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdClearAttachments) \
    X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers2) X(vkCmdBindIndexBuffer) \
    X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdDrawIndirect) X(vkCmdDrawIndexedIndirect) X(vkCmdDispatch) X(vkCmdDispatchIndirect) X(vkCmdDispatchBase) \
    X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetDiscardRectangleEXT) X(vkCmdSetSampleLocationsEXT) X(vkCmdSetCullMode) X(vkCmdSetFrontFace) X(vkCmdSetPrimitiveTopology) \
    X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) X(vkCmdSetDepthCompareOp) X(vkCmdSetDepthBoundsTestEnable) X(vkCmdSetDepthBounds) X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilOp) \
    X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) X(vkCmdSetStencilReference) X(vkCmdSetDepthBias) X(vkCmdSetDepthBiasEnable) \
    X(vkCmdSetRasterizerDiscardEnable) X(vkCmdSetPrimitiveRestartEnable) X(vkCmdSetBlendConstants) X(vkCmdSetLineWidth) X(vkCmdSetSampleMaskEXT) X(vkCmdSetFragmentShadingRateKHR) \
    X(vkCmdPushDescriptorSetKHR) X(vkCmdSetVertexInputEXT) X(vkCmdPushConstants) X(vkCmdDrawMeshTasksEXT) X(vkCmdDrawMeshTasksIndirectEXT) \
    X(vkCmdDrawIndirectCount) X(vkCmdDrawIndexedIndirectCount) X(vkCmdBeginQuery) X(vkCmdEndQuery)
#define ENC_ID(f) E_##f,
enum { E_WRAP = VKA_ENC_WRAP, E_CALL = VKA_ENC_CALL, ENC_FNS(ENC_ID) E_N };
#define ENC_REAL(f) PFN_##f f;
static struct { ENC_FNS(ENC_REAL) } R;   // the driver's entry points

enum { RING = VKA_ENC_RING_BYTES };
typedef vka_enc_hdr hdr;
#define A8(n) VKA_ENC_A8(n)

static vka_enc_ring g_enc;
static _Atomic(VkCommandBuffer) g_ecb;
static _Atomic int g_running = -1;        // the record the encoder thread is in (-1: none), for stall / crash lines
static int g_up;                           // 1 thread running, -1 failed
static uint64_t g_n_direct;

uint64_t vka_enc_waits(void) { return atomic_load_explicit(&g_enc.wait_all_ns, memory_order_relaxed); }

static void enc_stall_log(void *ctx, uint64_t want, uint64_t el_ns) {
    (void)ctx;
    static _Atomic int nr;
    if (atomic_fetch_add_explicit(&nr, 1, memory_order_relaxed) < 8)
        VRED("command encoder: the replay thread has waited %.1f s for the encoder (tail %llu, want %llu, head %llu, encoder %s, in record %d)",
             el_ns / 1e9, (unsigned long long)vka_enc_tail_pos(&g_enc), (unsigned long long)want, (unsigned long long)vka_enc_head_pos(&g_enc),
             atomic_load_explicit(&g_enc.csleep, memory_order_relaxed) ? "asleep" : "awake", atomic_load_explicit(&g_running, memory_order_relaxed));
}

static void enc_timeout_log(void *ctx, uint64_t h, uint64_t t) {
    (void)ctx;
    static _Atomic int nr;
    if (atomic_fetch_add_explicit(&nr, 1, memory_order_relaxed) < 8)
        VRED("command encoder: woke by its timeout with calls waiting (head %llu, tail %llu, sleep flag %d)",
             (unsigned long long)h, (unsigned long long)t, atomic_load_explicit(&g_enc.csleep, memory_order_relaxed));
}

static inline void *rec_alloc(uint32_t id, size_t n) {
    return vka_enc_alloc(&g_enc, id, n, enc_stall_log, NULL);
}
static inline void rec_done(size_t n) { vka_enc_commit(&g_enc, n); }
static inline void flush_pub(void) { vka_enc_flush(&g_enc); }

// ---------- Compact inline records (payload follows header directly with no redundant internal pointers) ----------
#define CB_FIELD hdr h; VkCommandBuffer cb;
typedef struct { CB_FIELD } r_empty;
typedef struct { CB_FIELD uint32_t v0, v1; } r_u2;
typedef struct { CB_FIELD uint32_t v[4]; } r_u4;
typedef struct { CB_FIELD uint32_t v[5]; uint32_t pad; } r_u5;
typedef struct { CB_FIELD VkPipelineStageFlags s, d; VkDependencyFlags f; uint32_t nm, nb, ni; } r_bar;
typedef struct { CB_FIELD VkBuffer s, d; uint32_t n, pad; } r_cpb;
typedef struct { CB_FIELD VkBuffer d; VkDeviceSize o, n; } r_upd;
typedef struct { CB_FIELD VkBuffer d; VkDeviceSize o, n; uint32_t v, pad; } r_fill;
typedef struct { CB_FIELD VkBuffer b; VkImage im; VkImageLayout l; uint32_t n; } r_b2i;
typedef struct { CB_FIELD VkImage s, d; VkImageLayout sl, dl; uint32_t n; VkFilter f; } r_i2i;
typedef struct { CB_FIELD VkImage im; VkImageLayout l; uint32_t n; VkClearValue v; } r_clr;
typedef struct { CB_FIELD uint32_t na, nr; } r_clra;
typedef struct { CB_FIELD VkRenderingInfo ri; uint32_t flags, pad; } r_rend;
typedef struct { CB_FIELD VkRenderPassBeginInfo rb; VkRenderPassAttachmentBeginInfo ab; VkSubpassContents sc; uint32_t pad; } r_rpb;
typedef struct { CB_FIELD VkPipelineBindPoint bp; uint32_t pad; VkPipeline p; } r_pipe;
typedef struct { CB_FIELD VkPipelineBindPoint bp; uint32_t first, n, nd; VkPipelineLayout l; } r_sets;
typedef struct { CB_FIELD uint32_t first, n, flags, pad; } r_vb;
typedef struct { CB_FIELD VkBuffer b; VkDeviceSize o; VkIndexType t; uint32_t pad; } r_ib;
typedef struct { CB_FIELD uint32_t a, b, c, d; } r_draw4;
typedef struct { CB_FIELD uint32_t a, b, c, d; int32_t e; uint32_t f; } r_draw6;
typedef struct { CB_FIELD VkBuffer b; VkDeviceSize o; uint32_t n, st; } r_ind;
typedef struct { CB_FIELD VkBuffer b, cb2; VkDeviceSize o, o2; uint32_t n, st; } r_indc;
typedef struct { CB_FIELD uint32_t first, n; } r_vps;
typedef struct { CB_FIELD uint32_t n, pad; VkSampleLocationEXT p[8]; } r_sloc;
typedef struct { CB_FIELD VkPipelineBindPoint bp; uint32_t set, n, pad; VkPipelineLayout l; } r_push;
typedef struct { CB_FIELD uint32_t nb, na; } r_vin;
typedef struct { CB_FIELD VkPipelineLayout l; VkShaderStageFlags st; uint32_t o, n, pad; } r_pc;
typedef struct { CB_FIELD VkQueryPool pool; uint32_t q; VkQueryControlFlags flags; } r_qry;
typedef struct { CB_FIELD void (*fn)(const void *); } r_call;

enum {
    ENC_VB_HAS_SZ        = 1u << 0,
    ENC_VB_HAS_ST        = 1u << 1,
    ENC_REND_HAS_DEPTH   = 1u << 0,
    ENC_REND_HAS_STENCIL = 1u << 1,
    ENC_PUSH_COMPACT_BIT = 1u << 31,
    ENC_PUSH_FAST_MAX    = 128u,
};

_Static_assert(VK_DESCRIPTOR_TYPE_SAMPLER == 0 && VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER == 1 &&
               VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE == 2 && VK_DESCRIPTOR_TYPE_STORAGE_IMAGE == 3 &&
               VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER == 4 && VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER == 5 &&
               VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER == 6 && VK_DESCRIPTOR_TYPE_STORAGE_BUFFER == 7 &&
               VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC == 8 && VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC == 9 &&
               VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT == 10, "descriptor type bitmask layout");
enum {
    ENC_DESC_IMG_MASK   = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 10),
    ENC_DESC_TEXEL_MASK = (1u << 4) | (1u << 5),
    ENC_DESC_BUF_MASK   = (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9),
};
static inline int is_img(VkDescriptorType t)   { return (uint32_t)t < 32u && ((ENC_DESC_IMG_MASK   >> (uint32_t)t) & 1u); }
static inline int is_texel(VkDescriptorType t) { return (uint32_t)t < 32u && ((ENC_DESC_TEXEL_MASK >> (uint32_t)t) & 1u); }
static inline int is_buf(VkDescriptorType t)   { return (uint32_t)t < 32u && ((ENC_DESC_BUF_MASK   >> (uint32_t)t) & 1u); }

static inline int mine(VkCommandBuffer cb) { return cb && cb == atomic_load_explicit(&g_ecb, memory_order_relaxed); }
static inline uint8_t *cpy(uint8_t **at, const void *src, size_t n) { uint8_t *d = *at; if (n) memcpy(d, src, n); *at += A8(n); return d; }
#define PAYLOAD(r) ((const uint8_t *)(r) + A8(sizeof *(r)))
#define BEGIN(T, id, extra) T *r = rec_alloc(id, A8(sizeof(T)) + (extra)); uint8_t *at = (uint8_t *)r + A8(sizeof(T)); (void)at; r->cb = cb;
#define END() rec_done(r->h.size)
#define DIRECT(f, ...) do { if (!mine(cb)) { if (!vka_hung()) R.f(__VA_ARGS__); return; } } while (0)
#define FALLBACK(f, ...) do { g_n_direct++; g_enc.n_total++; vka_enc_sync(); if (!vka_hung()) R.f(__VA_ARGS__); return; } while (0)

static void VKAPI_CALL e_vkCmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) {
    DIRECT(vkCmdPipelineBarrier, cb, s, d, f, nm, m, nb, b, ni, i);
    for (uint32_t k = 0; k < nm; k++) if (m[k].pNext) FALLBACK(vkCmdPipelineBarrier, cb, s, d, f, nm, m, nb, b, ni, i);
    for (uint32_t k = 0; k < nb; k++) if (b[k].pNext) FALLBACK(vkCmdPipelineBarrier, cb, s, d, f, nm, m, nb, b, ni, i);
    for (uint32_t k = 0; k < ni; k++) if (i[k].pNext) FALLBACK(vkCmdPipelineBarrier, cb, s, d, f, nm, m, nb, b, ni, i);
    BEGIN(r_bar, E_vkCmdPipelineBarrier, A8(nm * sizeof *m) + A8(nb * sizeof *b) + A8(ni * sizeof *i));
    r->s = s; r->d = d; r->f = f; r->nm = nm; r->nb = nb; r->ni = ni;
    if (nm) cpy(&at, m, nm * sizeof *m);
    if (nb) cpy(&at, b, nb * sizeof *b);
    if (ni) cpy(&at, i, ni * sizeof *i);
    END();
}
static void VKAPI_CALL e_vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *rg) {
    DIRECT(vkCmdCopyBuffer, cb, s, d, n, rg);
    BEGIN(r_cpb, E_vkCmdCopyBuffer, A8(n * sizeof *rg)); r->s = s; r->d = d; r->n = n; cpy(&at, rg, n * sizeof *rg); END();
}
static void VKAPI_CALL e_vkCmdUpdateBuffer(VkCommandBuffer cb, VkBuffer d, VkDeviceSize o, VkDeviceSize n, const void *p) {
    DIRECT(vkCmdUpdateBuffer, cb, d, o, n, p);
    if (n > 65536) FALLBACK(vkCmdUpdateBuffer, cb, d, o, n, p);
    BEGIN(r_upd, E_vkCmdUpdateBuffer, A8(n)); r->d = d; r->o = o; r->n = n; cpy(&at, p, (size_t)n); END();
}
static void VKAPI_CALL e_vkCmdFillBuffer(VkCommandBuffer cb, VkBuffer d, VkDeviceSize o, VkDeviceSize n, uint32_t v) {
    DIRECT(vkCmdFillBuffer, cb, d, o, n, v);
    BEGIN(r_fill, E_vkCmdFillBuffer, 0); r->d = d; r->o = o; r->n = n; r->v = v; END();
}
static void VKAPI_CALL e_vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer b, VkImage im, VkImageLayout l, uint32_t n, const VkBufferImageCopy *rg) {
    DIRECT(vkCmdCopyBufferToImage, cb, b, im, l, n, rg);
    BEGIN(r_b2i, E_vkCmdCopyBufferToImage, A8(n * sizeof *rg)); r->b = b; r->im = im; r->l = l; r->n = n; cpy(&at, rg, n * sizeof *rg); END();
}
static void VKAPI_CALL e_vkCmdCopyImageToBuffer(VkCommandBuffer cb, VkImage im, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *rg) {
    DIRECT(vkCmdCopyImageToBuffer, cb, im, l, b, n, rg);
    BEGIN(r_b2i, E_vkCmdCopyImageToBuffer, A8(n * sizeof *rg)); r->b = b; r->im = im; r->l = l; r->n = n; cpy(&at, rg, n * sizeof *rg); END();
}
static void VKAPI_CALL e_vkCmdCopyImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *rg) {
    DIRECT(vkCmdCopyImage, cb, s, sl, d, dl, n, rg);
    BEGIN(r_i2i, E_vkCmdCopyImage, A8(n * sizeof *rg)); r->s = s; r->sl = sl; r->d = d; r->dl = dl; r->n = n; cpy(&at, rg, n * sizeof *rg); END();
}
static void VKAPI_CALL e_vkCmdBlitImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *rg, VkFilter f) {
    DIRECT(vkCmdBlitImage, cb, s, sl, d, dl, n, rg, f);
    BEGIN(r_i2i, E_vkCmdBlitImage, A8(n * sizeof *rg)); r->s = s; r->sl = sl; r->d = d; r->dl = dl; r->n = n; r->f = f; cpy(&at, rg, n * sizeof *rg); END();
}
static void VKAPI_CALL e_vkCmdResolveImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *rg) {
    DIRECT(vkCmdResolveImage, cb, s, sl, d, dl, n, rg);
    BEGIN(r_i2i, E_vkCmdResolveImage, A8(n * sizeof *rg)); r->s = s; r->sl = sl; r->d = d; r->dl = dl; r->n = n; cpy(&at, rg, n * sizeof *rg); END();
}
static void VKAPI_CALL e_vkCmdClearColorImage(VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *rg) {
    DIRECT(vkCmdClearColorImage, cb, im, l, v, n, rg);
    BEGIN(r_clr, E_vkCmdClearColorImage, A8(n * sizeof *rg)); r->im = im; r->l = l; r->v.color = *v; r->n = n; cpy(&at, rg, n * sizeof *rg); END();
}
static void VKAPI_CALL e_vkCmdClearDepthStencilImage(VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *rg) {
    DIRECT(vkCmdClearDepthStencilImage, cb, im, l, v, n, rg);
    BEGIN(r_clr, E_vkCmdClearDepthStencilImage, A8(n * sizeof *rg)); r->im = im; r->l = l; r->v.depthStencil = *v; r->n = n; cpy(&at, rg, n * sizeof *rg); END();
}
static void VKAPI_CALL e_vkCmdClearAttachments(VkCommandBuffer cb, uint32_t na, const VkClearAttachment *a, uint32_t nr, const VkClearRect *rc) {
    DIRECT(vkCmdClearAttachments, cb, na, a, nr, rc);
    BEGIN(r_clra, E_vkCmdClearAttachments, A8(na * sizeof *a) + A8(nr * sizeof *rc)); r->na = na; r->nr = nr; cpy(&at, a, na * sizeof *a); cpy(&at, rc, nr * sizeof *rc); END();
}
static void VKAPI_CALL e_vkCmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfo *ri) {
    DIRECT(vkCmdBeginRendering, cb, ri);
    int pn = ri->pNext != NULL;
    for (uint32_t k = 0; k < ri->colorAttachmentCount; k++) pn |= ri->pColorAttachments[k].pNext != NULL;
    if (ri->pDepthAttachment) pn |= ri->pDepthAttachment->pNext != NULL;
    if (ri->pStencilAttachment) pn |= ri->pStencilAttachment->pNext != NULL;
    if (pn) FALLBACK(vkCmdBeginRendering, cb, ri);
    size_t na = ri->colorAttachmentCount * sizeof(VkRenderingAttachmentInfo), one = sizeof(VkRenderingAttachmentInfo);
    size_t extra = A8(na) + (ri->pDepthAttachment ? A8(one) : 0) + (ri->pStencilAttachment ? A8(one) : 0);
    BEGIN(r_rend, E_vkCmdBeginRendering, extra);
    r->ri = *ri;
    r->flags = (ri->pDepthAttachment ? ENC_REND_HAS_DEPTH : 0u) | (ri->pStencilAttachment ? ENC_REND_HAS_STENCIL : 0u);
    r->ri.pColorAttachments = na ? (void *)cpy(&at, ri->pColorAttachments, na) : NULL;
    r->ri.pDepthAttachment = ri->pDepthAttachment ? (void *)cpy(&at, ri->pDepthAttachment, one) : NULL;
    r->ri.pStencilAttachment = ri->pStencilAttachment ? (void *)cpy(&at, ri->pStencilAttachment, one) : NULL;
    END();
}
static void VKAPI_CALL e_vkCmdBeginRenderPass(VkCommandBuffer cb, const VkRenderPassBeginInfo *rb, VkSubpassContents sc) {
    DIRECT(vkCmdBeginRenderPass, cb, rb, sc);
    const VkRenderPassAttachmentBeginInfo *ab = rb->pNext;
    if (ab && (ab->sType != VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO || ab->pNext)) FALLBACK(vkCmdBeginRenderPass, cb, rb, sc);
    size_t nv = ab ? ab->attachmentCount * sizeof(VkImageView) : 0, nc = rb->clearValueCount * sizeof(VkClearValue);
    BEGIN(r_rpb, E_vkCmdBeginRenderPass, A8(nv) + A8(nc));
    r->rb = *rb; r->sc = sc;
    r->rb.pClearValues = nc ? (void *)cpy(&at, rb->pClearValues, nc) : NULL;
    if (ab) { r->ab = *ab; r->ab.pAttachments = (void *)cpy(&at, ab->pAttachments, nv); r->rb.pNext = NULL; }
    else r->ab.sType = 0;
    END();
}
static void VKAPI_CALL e_vkCmdEndRenderPass(VkCommandBuffer cb) { DIRECT(vkCmdEndRenderPass, cb); BEGIN(r_empty, E_vkCmdEndRenderPass, 0); END(); }
static void VKAPI_CALL e_vkCmdEndRendering(VkCommandBuffer cb) { DIRECT(vkCmdEndRendering, cb); BEGIN(r_empty, E_vkCmdEndRendering, 0); END(); }
static void VKAPI_CALL e_vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    DIRECT(vkCmdBindPipeline, cb, bp, p); BEGIN(r_pipe, E_vkCmdBindPipeline, 0); r->bp = bp; r->p = p; END();
}
static void VKAPI_CALL e_vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *s, uint32_t nd, const uint32_t *d) {
    DIRECT(vkCmdBindDescriptorSets, cb, bp, l, first, n, s, nd, d);
    BEGIN(r_sets, E_vkCmdBindDescriptorSets, A8(n * sizeof *s) + A8(nd * sizeof *d));
    r->bp = bp; r->l = l; r->first = first; r->n = n; r->nd = nd;
    if (n) cpy(&at, s, n * sizeof *s);
    if (nd) cpy(&at, d, nd * sizeof *d);
    END();
}
static void VKAPI_CALL e_vkCmdBindVertexBuffers2(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o, const VkDeviceSize *sz, const VkDeviceSize *st) {
    DIRECT(vkCmdBindVertexBuffers2, cb, first, n, b, o, sz, st);
    size_t a = n * sizeof(VkDeviceSize);
    uint32_t flags = (sz ? ENC_VB_HAS_SZ : 0u) | (st ? ENC_VB_HAS_ST : 0u);
    size_t extra = A8(n * sizeof *b) + A8(a) + (sz ? A8(a) : 0) + (st ? A8(a) : 0);
    BEGIN(r_vb, E_vkCmdBindVertexBuffers2, extra);
    r->first = first; r->n = n; r->flags = flags;
    if (n) {
        cpy(&at, b, n * sizeof *b);
        cpy(&at, o, a);
        if (sz) cpy(&at, sz, a);
        if (st) cpy(&at, st, a);
    }
    END();
}
static void VKAPI_CALL e_vkCmdBindIndexBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkIndexType t) {
    DIRECT(vkCmdBindIndexBuffer, cb, b, o, t); BEGIN(r_ib, E_vkCmdBindIndexBuffer, 0); r->b = b; r->o = o; r->t = t; END();
}
static void VKAPI_CALL e_vkCmdDraw(VkCommandBuffer cb, uint32_t n, uint32_t i, uint32_t f, uint32_t fi) {
    DIRECT(vkCmdDraw, cb, n, i, f, fi); BEGIN(r_draw4, E_vkCmdDraw, 0); r->a = n; r->b = i; r->c = f; r->d = fi; END();
}
static void VKAPI_CALL e_vkCmdDrawIndexed(VkCommandBuffer cb, uint32_t n, uint32_t i, uint32_t f, int32_t vo, uint32_t fi) {
    DIRECT(vkCmdDrawIndexed, cb, n, i, f, vo, fi); BEGIN(r_draw6, E_vkCmdDrawIndexed, 0); r->a = n; r->b = i; r->c = f; r->e = vo; r->f = fi; END();
}
static void VKAPI_CALL e_vkCmdDrawIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t st) {
    DIRECT(vkCmdDrawIndirect, cb, b, o, n, st); BEGIN(r_ind, E_vkCmdDrawIndirect, 0); r->b = b; r->o = o; r->n = n; r->st = st; END();
}
static void VKAPI_CALL e_vkCmdDrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t st) {
    DIRECT(vkCmdDrawIndexedIndirect, cb, b, o, n, st); BEGIN(r_ind, E_vkCmdDrawIndexedIndirect, 0); r->b = b; r->o = o; r->n = n; r->st = st; END();
}
static void VKAPI_CALL e_vkCmdDrawIndirectCount(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer c, VkDeviceSize co, uint32_t n, uint32_t st) {
    DIRECT(vkCmdDrawIndirectCount, cb, b, o, c, co, n, st); BEGIN(r_indc, E_vkCmdDrawIndirectCount, 0); r->b = b; r->o = o; r->cb2 = c; r->o2 = co; r->n = n; r->st = st; END();
}
static void VKAPI_CALL e_vkCmdDrawIndexedIndirectCount(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer c, VkDeviceSize co, uint32_t n, uint32_t st) {
    DIRECT(vkCmdDrawIndexedIndirectCount, cb, b, o, c, co, n, st); BEGIN(r_indc, E_vkCmdDrawIndexedIndirectCount, 0); r->b = b; r->o = o; r->cb2 = c; r->o2 = co; r->n = n; r->st = st; END();
}
static void VKAPI_CALL e_vkCmdDrawMeshTasksEXT(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    DIRECT(vkCmdDrawMeshTasksEXT, cb, x, y, z); BEGIN(r_draw4, E_vkCmdDrawMeshTasksEXT, 0); r->a = x; r->b = y; r->c = z; END();
}
static void VKAPI_CALL e_vkCmdDrawMeshTasksIndirectEXT(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t st) {
    DIRECT(vkCmdDrawMeshTasksIndirectEXT, cb, b, o, n, st); BEGIN(r_ind, E_vkCmdDrawMeshTasksIndirectEXT, 0); r->b = b; r->o = o; r->n = n; r->st = st; END();
}
static void VKAPI_CALL e_vkCmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    DIRECT(vkCmdDispatch, cb, x, y, z); BEGIN(r_draw4, E_vkCmdDispatch, 0); r->a = x; r->b = y; r->c = z; END();
}
static void VKAPI_CALL e_vkCmdDispatchBase(VkCommandBuffer cb, uint32_t bx, uint32_t by, uint32_t bz, uint32_t x, uint32_t y, uint32_t z) {
    DIRECT(vkCmdDispatchBase, cb, bx, by, bz, x, y, z); BEGIN(r_draw6, E_vkCmdDispatchBase, 0); r->a = bx; r->b = by; r->c = bz; r->d = x; r->f = y; r->e = (int32_t)z; END();
}
static void VKAPI_CALL e_vkCmdDispatchIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o) {
    DIRECT(vkCmdDispatchIndirect, cb, b, o); BEGIN(r_ind, E_vkCmdDispatchIndirect, 0); r->b = b; r->o = o; END();
}
static void VKAPI_CALL e_vkCmdSetViewport(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport *v) {
    DIRECT(vkCmdSetViewport, cb, first, n, v); BEGIN(r_vps, E_vkCmdSetViewport, A8(n * sizeof *v)); r->first = first; r->n = n; cpy(&at, v, n * sizeof *v); END();
}
static void VKAPI_CALL e_vkCmdSetDiscardRectangleEXT(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D *v) {
    DIRECT(vkCmdSetDiscardRectangleEXT, cb, first, n, v); BEGIN(r_vps, E_vkCmdSetDiscardRectangleEXT, A8(n * sizeof *v)); r->first = first; r->n = n; cpy(&at, v, n * sizeof *v); END();
}
static void VKAPI_CALL e_vkCmdSetScissor(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D *v) {
    DIRECT(vkCmdSetScissor, cb, first, n, v); BEGIN(r_vps, E_vkCmdSetScissor, A8(n * sizeof *v)); r->first = first; r->n = n; cpy(&at, v, n * sizeof *v); END();
}
#define ONE(f, T) static void VKAPI_CALL e_##f(VkCommandBuffer cb, T v) { DIRECT(f, cb, v); BEGIN(r_u2, E_##f, 0); r->v0 = (uint32_t)v; END(); }
ONE(vkCmdSetCullMode, VkCullModeFlags) ONE(vkCmdSetFrontFace, VkFrontFace) ONE(vkCmdSetPrimitiveTopology, VkPrimitiveTopology)
ONE(vkCmdSetDepthTestEnable, VkBool32) ONE(vkCmdSetDepthWriteEnable, VkBool32) ONE(vkCmdSetDepthCompareOp, VkCompareOp) ONE(vkCmdSetDepthBoundsTestEnable, VkBool32)
ONE(vkCmdSetStencilTestEnable, VkBool32) ONE(vkCmdSetDepthBiasEnable, VkBool32) ONE(vkCmdSetRasterizerDiscardEnable, VkBool32) ONE(vkCmdSetPrimitiveRestartEnable, VkBool32)
static void VKAPI_CALL e_vkCmdSetStencilOp(VkCommandBuffer cb, VkStencilFaceFlags fc, VkStencilOp a, VkStencilOp b, VkStencilOp c, VkCompareOp d) {
    DIRECT(vkCmdSetStencilOp, cb, fc, a, b, c, d); BEGIN(r_u5, E_vkCmdSetStencilOp, 0); r->v[0] = fc; r->v[1] = a; r->v[2] = b; r->v[3] = c; r->v[4] = d; END();
}
#define TWO(f) static void VKAPI_CALL e_##f(VkCommandBuffer cb, VkStencilFaceFlags fc, uint32_t v) { DIRECT(f, cb, fc, v); BEGIN(r_u2, E_##f, 0); r->v0 = fc; r->v1 = v; END(); }
TWO(vkCmdSetStencilCompareMask) TWO(vkCmdSetStencilWriteMask) TWO(vkCmdSetStencilReference)
static void VKAPI_CALL e_vkCmdSetDepthBias(VkCommandBuffer cb, float a, float b, float c) {
    DIRECT(vkCmdSetDepthBias, cb, a, b, c); BEGIN(r_u4, E_vkCmdSetDepthBias, 0);
    memcpy(&r->v[0], &a, 4); memcpy(&r->v[1], &b, 4); memcpy(&r->v[2], &c, 4); END();
}
static void VKAPI_CALL e_vkCmdSetDepthBounds(VkCommandBuffer cb, float lo, float hi) {
    DIRECT(vkCmdSetDepthBounds, cb, lo, hi); BEGIN(r_u2, E_vkCmdSetDepthBounds, 0);
    memcpy(&r->v0, &lo, 4); memcpy(&r->v1, &hi, 4); END();
}
static void VKAPI_CALL e_vkCmdSetBlendConstants(VkCommandBuffer cb, const float c[4]) {
    DIRECT(vkCmdSetBlendConstants, cb, c); BEGIN(r_u4, E_vkCmdSetBlendConstants, 0); memcpy(r->v, c, 16); END();
}
static void VKAPI_CALL e_vkCmdSetSampleMaskEXT(VkCommandBuffer cb, VkSampleCountFlagBits samples, const VkSampleMask *mask) {
    DIRECT(vkCmdSetSampleMaskEXT, cb, samples, mask);
    BEGIN(r_u4, E_vkCmdSetSampleMaskEXT, 0);
    r->v[0] = samples; r->v[1] = mask[0]; r->v[2] = samples == VK_SAMPLE_COUNT_64_BIT ? mask[1] : 0u;
    END();
}
static void VKAPI_CALL e_vkCmdSetSampleLocationsEXT(VkCommandBuffer cb, const VkSampleLocationsInfoEXT *i) {
    DIRECT(vkCmdSetSampleLocationsEXT, cb, i); BEGIN(r_sloc, E_vkCmdSetSampleLocationsEXT, 0);
    r->n = i->sampleLocationsCount < 8 ? i->sampleLocationsCount : 8;
    memcpy(r->p, i->pSampleLocations, r->n * sizeof r->p[0]); END();
}
static void VKAPI_CALL e_vkCmdSetLineWidth(VkCommandBuffer cb, float w) {
    DIRECT(vkCmdSetLineWidth, cb, w); BEGIN(r_u2, E_vkCmdSetLineWidth, 0); memcpy(&r->v0, &w, 4); END();
}
static void VKAPI_CALL e_vkCmdSetFragmentShadingRateKHR(VkCommandBuffer cb, const VkExtent2D *e, const VkFragmentShadingRateCombinerOpKHR op[2]) {
    DIRECT(vkCmdSetFragmentShadingRateKHR, cb, e, op); BEGIN(r_u4, E_vkCmdSetFragmentShadingRateKHR, 0);
    r->v[0] = e->width; r->v[1] = e->height; r->v[2] = (uint32_t)op[0] | ((uint32_t)op[1] << 8); END();
}

static const void *info_of(const VkWriteDescriptorSet *w, size_t *n) {
    if (is_img(w->descriptorType))   { *n = w->descriptorCount * sizeof(VkDescriptorImageInfo);  return w->pImageInfo; }
    if (is_texel(w->descriptorType)) { *n = w->descriptorCount * sizeof(VkBufferView);           return w->pTexelBufferView; }
    if (is_buf(w->descriptorType))   { *n = w->descriptorCount * sizeof(VkDescriptorBufferInfo); return w->pBufferInfo; }
    *n = 0; return NULL;
}

// Hot path: compact 32-byte inline descriptors (vka_enc_push1) when all writes are single-descriptor with no pNext (2.75x less ring traffic than VkWriteDescriptorSet+info, zero pointer fixups).
static void VKAPI_CALL e_vkCmdPushDescriptorSetKHR(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t set, uint32_t n, const VkWriteDescriptorSet *w) {
    DIRECT(vkCmdPushDescriptorSetKHR, cb, bp, l, set, n, w);
    uint32_t fast = n <= ENC_PUSH_FAST_MAX && !(set & ENC_PUSH_COMPACT_BIT);
    size_t extra_slow = A8(n * sizeof *w);
    for (uint32_t k = 0; k < n; k++) {
        size_t sz;
        if (__builtin_expect(w[k].pNext != NULL || !info_of(&w[k], &sz), 0))
            FALLBACK(vkCmdPushDescriptorSetKHR, cb, bp, l, set, n, w);
        fast &= (w[k].descriptorCount == 1u) & (w[k].dstBinding <= 0xffffu) & (w[k].dstArrayElement <= 0xffffu);
        extra_slow += A8(sz);
    }
    if (__builtin_expect(fast, 1)) {
        BEGIN(r_push, E_vkCmdPushDescriptorSetKHR, (size_t)n * sizeof(vka_enc_push1));
        r->bp = bp; r->l = l; r->set = set | ENC_PUSH_COMPACT_BIT; r->n = n;
        vka_enc_push1 *dst = (vka_enc_push1 *)at;
        for (uint32_t k = 0; k < n; k++) {
            const VkWriteDescriptorSet *wk = &w[k];
            VkDescriptorType t = wk->descriptorType;
            dst[k].binding = (uint16_t)wk->dstBinding;
            dst[k].array_elem = (uint16_t)wk->dstArrayElement;
            dst[k].desc_type = (uint32_t)t;
            if (is_buf(t)) {
                const VkDescriptorBufferInfo *bi = wk->pBufferInfo;
                dst[k].a = (uint64_t)(uintptr_t)bi->buffer;
                dst[k].b = (uint64_t)bi->offset;
                dst[k].c = (uint64_t)bi->range;
            } else if (is_img(t)) {
                const VkDescriptorImageInfo *ii = wk->pImageInfo;
                dst[k].a = (uint64_t)(uintptr_t)ii->sampler;
                dst[k].b = (uint64_t)(uintptr_t)ii->imageView;
                dst[k].c = (uint64_t)ii->imageLayout;
            } else {
                dst[k].a = (uint64_t)(uintptr_t)*wk->pTexelBufferView;
                dst[k].b = 0;
                dst[k].c = 0;
            }
        }
        END();
        return;
    }
    BEGIN(r_push, E_vkCmdPushDescriptorSetKHR, extra_slow);
    r->bp = bp; r->l = l; r->set = set; r->n = n;
    VkWriteDescriptorSet *ww = (VkWriteDescriptorSet *)cpy(&at, w, n * sizeof *w);
    for (uint32_t k = 0; k < n; k++) {
        size_t sz; const void *src = info_of(&w[k], &sz); void *p = cpy(&at, src, sz);
        ww[k].pImageInfo = NULL; ww[k].pBufferInfo = NULL; ww[k].pTexelBufferView = NULL;
        if (is_img(w[k].descriptorType)) ww[k].pImageInfo = p;
        else if (is_texel(w[k].descriptorType)) ww[k].pTexelBufferView = p;
        else ww[k].pBufferInfo = p;
    }
    END();
}
static void VKAPI_CALL e_vkCmdSetVertexInputEXT(VkCommandBuffer cb, uint32_t nb, const VkVertexInputBindingDescription2EXT *b, uint32_t na, const VkVertexInputAttributeDescription2EXT *a) {
    DIRECT(vkCmdSetVertexInputEXT, cb, nb, b, na, a);
    for (uint32_t k = 0; k < nb; k++) if (b[k].pNext) FALLBACK(vkCmdSetVertexInputEXT, cb, nb, b, na, a);
    for (uint32_t k = 0; k < na; k++) if (a[k].pNext) FALLBACK(vkCmdSetVertexInputEXT, cb, nb, b, na, a);
    BEGIN(r_vin, E_vkCmdSetVertexInputEXT, A8(nb * sizeof *b) + A8(na * sizeof *a));
    r->nb = nb; r->na = na;
    if (nb) cpy(&at, b, nb * sizeof *b);
    if (na) cpy(&at, a, na * sizeof *a);
    END();
}
static void VKAPI_CALL e_vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags st, uint32_t o, uint32_t n, const void *p) {
    DIRECT(vkCmdPushConstants, cb, l, st, o, n, p);
    BEGIN(r_pc, E_vkCmdPushConstants, A8(n)); r->l = l; r->st = st; r->o = o; r->n = n; cpy(&at, p, n); END();
}
static void VKAPI_CALL e_vkCmdBeginQuery(VkCommandBuffer cb, VkQueryPool pool, uint32_t q, VkQueryControlFlags flags) {
    DIRECT(vkCmdBeginQuery, cb, pool, q, flags);
    BEGIN(r_qry, E_vkCmdBeginQuery, 0); r->pool = pool; r->q = q; r->flags = flags; END();
}
static void VKAPI_CALL e_vkCmdEndQuery(VkCommandBuffer cb, VkQueryPool pool, uint32_t q) {
    DIRECT(vkCmdEndQuery, cb, pool, q);
    BEGIN(r_qry, E_vkCmdEndQuery, 0); r->pool = pool; r->q = q; END();
}

// ---------- The encoder thread ----------
static void run(const hdr *h) {
    #define C(T) const T *r = (const T *)h; (void)r
    switch (h->id) {
    case E_vkCmdPipelineBarrier: {
        C(r_bar); const uint8_t *p = PAYLOAD(r);
        const VkMemoryBarrier *m = r->nm ? (const VkMemoryBarrier *)p : NULL; p += A8(r->nm * sizeof *m);
        const VkBufferMemoryBarrier *b = r->nb ? (const VkBufferMemoryBarrier *)p : NULL; p += A8(r->nb * sizeof *b);
        const VkImageMemoryBarrier *i = r->ni ? (const VkImageMemoryBarrier *)p : NULL;
        R.vkCmdPipelineBarrier(r->cb, r->s, r->d, r->f, r->nm, m, r->nb, b, r->ni, i); break;
    }
    case E_vkCmdCopyBuffer: { C(r_cpb); R.vkCmdCopyBuffer(r->cb, r->s, r->d, r->n, (const VkBufferCopy *)PAYLOAD(r)); break; }
    case E_vkCmdUpdateBuffer: { C(r_upd); R.vkCmdUpdateBuffer(r->cb, r->d, r->o, r->n, PAYLOAD(r)); break; }
    case E_vkCmdFillBuffer: { C(r_fill); R.vkCmdFillBuffer(r->cb, r->d, r->o, r->n, r->v); break; }
    case E_vkCmdCopyBufferToImage: { C(r_b2i); R.vkCmdCopyBufferToImage(r->cb, r->b, r->im, r->l, r->n, (const VkBufferImageCopy *)PAYLOAD(r)); break; }
    case E_vkCmdCopyImageToBuffer: { C(r_b2i); R.vkCmdCopyImageToBuffer(r->cb, r->im, r->l, r->b, r->n, (const VkBufferImageCopy *)PAYLOAD(r)); break; }
    case E_vkCmdCopyImage: { C(r_i2i); R.vkCmdCopyImage(r->cb, r->s, r->sl, r->d, r->dl, r->n, (const VkImageCopy *)PAYLOAD(r)); break; }
    case E_vkCmdBlitImage: { C(r_i2i); R.vkCmdBlitImage(r->cb, r->s, r->sl, r->d, r->dl, r->n, (const VkImageBlit *)PAYLOAD(r), r->f); break; }
    case E_vkCmdResolveImage: { C(r_i2i); R.vkCmdResolveImage(r->cb, r->s, r->sl, r->d, r->dl, r->n, (const VkImageResolve *)PAYLOAD(r)); break; }
    case E_vkCmdClearColorImage: { C(r_clr); R.vkCmdClearColorImage(r->cb, r->im, r->l, &r->v.color, r->n, (const VkImageSubresourceRange *)PAYLOAD(r)); break; }
    case E_vkCmdClearDepthStencilImage: { C(r_clr); R.vkCmdClearDepthStencilImage(r->cb, r->im, r->l, &r->v.depthStencil, r->n, (const VkImageSubresourceRange *)PAYLOAD(r)); break; }
    case E_vkCmdClearAttachments: {
        C(r_clra); const uint8_t *p = PAYLOAD(r);
        const VkClearAttachment *a = (const VkClearAttachment *)p; p += A8(r->na * sizeof *a);
        R.vkCmdClearAttachments(r->cb, r->na, a, r->nr, (const VkClearRect *)p); break;
    }
    case E_vkCmdBeginRendering: { C(r_rend); R.vkCmdBeginRendering(r->cb, &r->ri); break; }
    case E_vkCmdEndRendering: { C(r_empty); R.vkCmdEndRendering(r->cb); break; }
    case E_vkCmdBeginRenderPass: { C(r_rpb); VkRenderPassBeginInfo rb = r->rb; if (r->ab.sType) rb.pNext = &r->ab; R.vkCmdBeginRenderPass(r->cb, &rb, r->sc); break; }
    case E_vkCmdEndRenderPass: { C(r_empty); R.vkCmdEndRenderPass(r->cb); break; }
    case E_vkCmdBindPipeline: { C(r_pipe); R.vkCmdBindPipeline(r->cb, r->bp, r->p); break; }
    case E_vkCmdBindDescriptorSets: {
        C(r_sets); const uint8_t *p = PAYLOAD(r);
        const VkDescriptorSet *s = r->n ? (const VkDescriptorSet *)p : NULL; p += A8(r->n * sizeof *s);
        const uint32_t *d = r->nd ? (const uint32_t *)p : NULL;
        R.vkCmdBindDescriptorSets(r->cb, r->bp, r->l, r->first, r->n, s, r->nd, d); break;
    }
    case E_vkCmdBindVertexBuffers2: {
        C(r_vb); const uint8_t *p = PAYLOAD(r);
        size_t a = r->n * sizeof(VkDeviceSize);
        const VkBuffer *b = r->n ? (const VkBuffer *)p : NULL; p += A8(r->n * sizeof *b);
        const VkDeviceSize *o = r->n ? (const VkDeviceSize *)p : NULL; p += A8(a);
        const VkDeviceSize *sz = (r->n && (r->flags & ENC_VB_HAS_SZ)) ? (const VkDeviceSize *)p : NULL; if (r->flags & ENC_VB_HAS_SZ) p += A8(a);
        const VkDeviceSize *st = (r->n && (r->flags & ENC_VB_HAS_ST)) ? (const VkDeviceSize *)p : NULL;
        R.vkCmdBindVertexBuffers2(r->cb, r->first, r->n, b, o, sz, st); break;
    }
    case E_vkCmdBindIndexBuffer: { C(r_ib); R.vkCmdBindIndexBuffer(r->cb, r->b, r->o, r->t); break; }
    case E_vkCmdDraw: { C(r_draw4); R.vkCmdDraw(r->cb, r->a, r->b, r->c, r->d); break; }
    case E_vkCmdDrawIndexed: { C(r_draw6); R.vkCmdDrawIndexed(r->cb, r->a, r->b, r->c, r->e, r->f); break; }
    case E_vkCmdDrawIndirect: { C(r_ind); R.vkCmdDrawIndirect(r->cb, r->b, r->o, r->n, r->st); break; }
    case E_vkCmdDrawIndexedIndirect: { C(r_ind); R.vkCmdDrawIndexedIndirect(r->cb, r->b, r->o, r->n, r->st); break; }
    case E_vkCmdDrawIndirectCount: { C(r_indc); R.vkCmdDrawIndirectCount(r->cb, r->b, r->o, r->cb2, r->o2, r->n, r->st); break; }
    case E_vkCmdDrawIndexedIndirectCount: { C(r_indc); R.vkCmdDrawIndexedIndirectCount(r->cb, r->b, r->o, r->cb2, r->o2, r->n, r->st); break; }
    case E_vkCmdDispatch: { C(r_draw4); R.vkCmdDispatch(r->cb, r->a, r->b, r->c); break; }
    case E_vkCmdDrawMeshTasksEXT: { C(r_draw4); R.vkCmdDrawMeshTasksEXT(r->cb, r->a, r->b, r->c); break; }
    case E_vkCmdDrawMeshTasksIndirectEXT: { C(r_ind); R.vkCmdDrawMeshTasksIndirectEXT(r->cb, r->b, r->o, r->n, r->st); break; }
    case E_vkCmdDispatchBase: { C(r_draw6); R.vkCmdDispatchBase(r->cb, r->a, r->b, r->c, r->d, r->f, (uint32_t)r->e); break; }
    case E_vkCmdDispatchIndirect: { C(r_ind); R.vkCmdDispatchIndirect(r->cb, r->b, r->o); break; }
    case E_vkCmdSetViewport: { C(r_vps); R.vkCmdSetViewport(r->cb, r->first, r->n, (const VkViewport *)PAYLOAD(r)); break; }
    case E_vkCmdSetDiscardRectangleEXT: { C(r_vps); R.vkCmdSetDiscardRectangleEXT(r->cb, r->first, r->n, (const VkRect2D *)PAYLOAD(r)); break; }
    case E_vkCmdSetScissor: { C(r_vps); R.vkCmdSetScissor(r->cb, r->first, r->n, (const VkRect2D *)PAYLOAD(r)); break; }
    case E_vkCmdSetCullMode: { C(r_u2); R.vkCmdSetCullMode(r->cb, r->v0); break; }
    case E_vkCmdSetFrontFace: { C(r_u2); R.vkCmdSetFrontFace(r->cb, (VkFrontFace)r->v0); break; }
    case E_vkCmdSetPrimitiveTopology: { C(r_u2); R.vkCmdSetPrimitiveTopology(r->cb, (VkPrimitiveTopology)r->v0); break; }
    case E_vkCmdSetDepthTestEnable: { C(r_u2); R.vkCmdSetDepthTestEnable(r->cb, r->v0); break; }
    case E_vkCmdSetDepthWriteEnable: { C(r_u2); R.vkCmdSetDepthWriteEnable(r->cb, r->v0); break; }
    case E_vkCmdSetDepthCompareOp: { C(r_u2); R.vkCmdSetDepthCompareOp(r->cb, (VkCompareOp)r->v0); break; }
    case E_vkCmdSetDepthBoundsTestEnable: { C(r_u2); R.vkCmdSetDepthBoundsTestEnable(r->cb, r->v0); break; }
    case E_vkCmdSetStencilTestEnable: { C(r_u2); R.vkCmdSetStencilTestEnable(r->cb, r->v0); break; }
    case E_vkCmdSetStencilOp: { C(r_u5); R.vkCmdSetStencilOp(r->cb, r->v[0], (VkStencilOp)r->v[1], (VkStencilOp)r->v[2], (VkStencilOp)r->v[3], (VkCompareOp)r->v[4]); break; }
    case E_vkCmdSetStencilCompareMask: { C(r_u2); R.vkCmdSetStencilCompareMask(r->cb, r->v0, r->v1); break; }
    case E_vkCmdSetStencilWriteMask: { C(r_u2); R.vkCmdSetStencilWriteMask(r->cb, r->v0, r->v1); break; }
    case E_vkCmdSetStencilReference: { C(r_u2); R.vkCmdSetStencilReference(r->cb, r->v0, r->v1); break; }
    case E_vkCmdSetDepthBias: { C(r_u4); float f[3]; memcpy(f, r->v, 12); R.vkCmdSetDepthBias(r->cb, f[0], f[1], f[2]); break; }
    case E_vkCmdSetDepthBiasEnable: { C(r_u2); R.vkCmdSetDepthBiasEnable(r->cb, r->v0); break; }
    case E_vkCmdSetRasterizerDiscardEnable: { C(r_u2); R.vkCmdSetRasterizerDiscardEnable(r->cb, r->v0); break; }
    case E_vkCmdSetPrimitiveRestartEnable: { C(r_u2); R.vkCmdSetPrimitiveRestartEnable(r->cb, r->v0); break; }
    case E_vkCmdSetDepthBounds: { C(r_u2); float lo, hi; memcpy(&lo, &r->v0, 4); memcpy(&hi, &r->v1, 4); R.vkCmdSetDepthBounds(r->cb, lo, hi); break; }
    case E_vkCmdSetBlendConstants: { C(r_u4); float f[4]; memcpy(f, r->v, 16); R.vkCmdSetBlendConstants(r->cb, f); break; }
    case E_vkCmdSetSampleLocationsEXT: { C(r_sloc); VkSampleLocationsInfoEXT i = {VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT, .sampleLocationsPerPixel = (VkSampleCountFlagBits)r->n, .sampleLocationGridSize = {1, 1}, .sampleLocationsCount = r->n, .pSampleLocations = r->p};
        R.vkCmdSetSampleLocationsEXT(r->cb, &i); break; }
    case E_vkCmdSetSampleMaskEXT: { C(r_u4); R.vkCmdSetSampleMaskEXT(r->cb, (VkSampleCountFlagBits)r->v[0], &r->v[1]); break; }
    case E_vkCmdSetFragmentShadingRateKHR: { C(r_u4); VkExtent2D e = {r->v[0], r->v[1]}; const VkFragmentShadingRateCombinerOpKHR op[2] = {r->v[2] & 255u, r->v[2] >> 8}; R.vkCmdSetFragmentShadingRateKHR(r->cb, &e, op); break; }
    case E_vkCmdSetLineWidth: { C(r_u2); float w; memcpy(&w, &r->v0, 4); R.vkCmdSetLineWidth(r->cb, w); break; }
    case E_vkCmdPushDescriptorSetKHR: {
        C(r_push);
        if (__builtin_expect((r->set & ENC_PUSH_COMPACT_BIT) != 0, 1)) {
            VkWriteDescriptorSet ww[ENC_PUSH_FAST_MAX];
            union { VkDescriptorBufferInfo bi; VkDescriptorImageInfo ii; VkBufferView bv; } u[ENC_PUSH_FAST_MAX];
            const vka_enc_push1 *src = (const vka_enc_push1 *)PAYLOAD(r);
            uint32_t n = r->n;
            for (uint32_t k = 0; k < n; k++) {
                VkDescriptorType t = (VkDescriptorType)src[k].desc_type;
                ww[k] = (VkWriteDescriptorSet){
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstBinding = src[k].binding,
                    .dstArrayElement = src[k].array_elem,
                    .descriptorCount = 1u,
                    .descriptorType = t,
                };
                if (is_buf(t)) {
                    u[k].bi = (VkDescriptorBufferInfo){ (VkBuffer)(uintptr_t)src[k].a, (VkDeviceSize)src[k].b, (VkDeviceSize)src[k].c };
                    ww[k].pBufferInfo = &u[k].bi;
                } else if (is_img(t)) {
                    u[k].ii = (VkDescriptorImageInfo){ (VkSampler)(uintptr_t)src[k].a, (VkImageView)(uintptr_t)src[k].b, (VkImageLayout)src[k].c };
                    ww[k].pImageInfo = &u[k].ii;
                } else {
                    u[k].bv = (VkBufferView)(uintptr_t)src[k].a;
                    ww[k].pTexelBufferView = &u[k].bv;
                }
            }
            R.vkCmdPushDescriptorSetKHR(r->cb, r->bp, r->l, r->set & ~ENC_PUSH_COMPACT_BIT, n, ww);
        } else {
            R.vkCmdPushDescriptorSetKHR(r->cb, r->bp, r->l, r->set, r->n, (const VkWriteDescriptorSet *)PAYLOAD(r));
        }
        break;
    }
    case E_vkCmdSetVertexInputEXT: {
        C(r_vin); const uint8_t *p = PAYLOAD(r);
        const VkVertexInputBindingDescription2EXT *b = r->nb ? (const VkVertexInputBindingDescription2EXT *)p : NULL; p += A8(r->nb * sizeof *b);
        const VkVertexInputAttributeDescription2EXT *a = r->na ? (const VkVertexInputAttributeDescription2EXT *)p : NULL;
        R.vkCmdSetVertexInputEXT(r->cb, r->nb, b, r->na, a); break;
    }
    case E_vkCmdPushConstants: { C(r_pc); R.vkCmdPushConstants(r->cb, r->l, r->st, r->o, r->n, PAYLOAD(r)); break; }
    case E_vkCmdBeginQuery: { C(r_qry); R.vkCmdBeginQuery(r->cb, r->pool, r->q, r->flags); break; }
    case E_vkCmdEndQuery: { C(r_qry); R.vkCmdEndQuery(r->cb, r->pool, r->q); break; }
    case E_CALL: { C(r_call); r->fn(PAYLOAD(r)); break; }
    default: break;
    }
    #undef C
}

void vka_perf_thread(int nice);
static uint64_t g_kn[E_N], g_kt[E_N], g_ktn[E_N];
static _Atomic int g_enc_tid;
int vka_enc_tid(void) { return atomic_load_explicit(&g_enc_tid, memory_order_relaxed); }

static const hdr *_Atomic g_cur;
#define ENC_NAME(f) #f,
static const char *const g_enc_name[E_N] = {"wrap", "call", ENC_FNS(ENC_NAME)};
static void crash_note(void *addr) {
    (void)addr;
    int tid = atomic_load_explicit(&g_enc_tid, memory_order_relaxed);
    if (!tid || gettid() != tid) return;
    int id = atomic_load_explicit(&g_running, memory_order_relaxed); const hdr *h = atomic_load_explicit(&g_cur, memory_order_relaxed);
    if (id < 0 || !h) { fprintf(stderr, "[dm] fault encoder: on the encoder thread between calls\n"); return; }
    fprintf(stderr, "[dm] fault encoder: on the encoder thread in %s (record %d)\n", id < E_N ? g_enc_name[id] : "?", id);
    if (id == E_vkCmdBeginRenderPass) {
        const r_rpb *r = (const r_rpb *)h;
        fprintf(stderr, "[dm] fault encoder: vkCmdBeginRenderPass render pass %#llx framebuffer %#llx area %ux%u at %d,%d, %u clear values, %u views (imageless: %s)\n",
                (unsigned long long)(uint64_t)r->rb.renderPass, (unsigned long long)(uint64_t)r->rb.framebuffer, r->rb.renderArea.extent.width, r->rb.renderArea.extent.height,
                r->rb.renderArea.offset.x, r->rb.renderArea.offset.y, r->rb.clearValueCount, r->ab.sType ? r->ab.attachmentCount : 0u, r->ab.sType ? "yes" : "no");
        for (uint32_t i = 0; r->ab.sType && i < r->ab.attachmentCount && i < 9; i++) fprintf(stderr, "[dm] fault encoder:   view %u %#llx\n", i, (unsigned long long)(uint64_t)r->ab.pAttachments[i]);
        vka_rp_crash_note((uint64_t)r->rb.renderPass);
    }
}
#define KADD(a, i, v) __atomic_store_n(&(a)[i], (a)[i] + (v), __ATOMIC_RELAXED)

static void *enc_main(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk-enc"); vka_fp_host("vk-enc");
    vka_perf_thread(-8);
    atomic_store_explicit(&g_enc_tid, gettid(), memory_order_relaxed);
    { static int reg; if (!reg) { reg = 1; dm_fault_explain_register(crash_note); } }
    uint64_t t = 0, tpub = 0; unsigned samp = 0;
    uint8_t *const ring = g_enc.ring;
    const size_t mask = g_enc.mask;
    for (;;) {
        uint64_t h = vka_enc_wait_head(&g_enc, t, NULL, enc_timeout_log, NULL);
        uint64_t b0 = vka_enc_cnt();
        uint32_t every = atomic_load_explicit(&g_enc.tail_every, memory_order_relaxed);
        while (t != h) {
            const hdr *r = (const hdr *)(ring + (t & mask));
            if (__builtin_expect(r->id != E_WRAP && !vka_hung(), 1)) {
                uint32_t id = r->id < E_N ? r->id : 0; KADD(g_kn, id, 1);
                atomic_store_explicit(&g_cur, r, memory_order_relaxed);
                atomic_store_explicit(&g_running, (int)r->id, memory_order_relaxed);
                if (++samp >= 16) { samp = 0; uint64_t c0 = vka_enc_cnt(); run(r); KADD(g_kt, id, vka_enc_cnt() - c0); KADD(g_ktn, id, 1); }
                else run(r);
                atomic_store_explicit(&g_running, -1, memory_order_relaxed);
            }
            t += r->size;
            if (t == h || t - tpub >= every || (t - tpub >= 4096 && atomic_load_explicit(&g_enc.pwait, memory_order_relaxed))) {
                tpub = t;
                vka_enc_publish_tail(&g_enc, t);
                if (t == h) h = vka_enc_head_pos(&g_enc);
            }
        }
        atomic_fetch_add_explicit(&g_enc.busy_ticks, vka_enc_cnt() - b0, memory_order_relaxed);
    }
    return NULL;
}

// ---------- Interface ----------
#define ENC_HOOK(f) R.f = vk.f; if (R.f) vk.f = e_##f;
void vka_enc_install(void) {
    static int done; if (done) return; done = 1;
    ENC_FNS(ENC_HOOK)
}
static int up(void) {
    if (g_up) return g_up > 0;
    uint8_t *buf = malloc(RING);
    if (!buf) { VRED("cannot allocate the command encoder ring: the replay thread records directly"); g_up = -1; return 0; }
    vka_enc_ring_init(&g_enc, buf, RING);
    pthread_t th;
    if (pthread_create(&th, NULL, enc_main, NULL)) { free(buf); g_enc.ring = NULL; VRED("cannot start the command encoder thread: the replay thread records directly"); g_up = -1; return 0; }
    pthread_detach(th); g_up = 1;
    VLOGQ(vk, "command encoder: the replay thread's Vulkan commands are recorded on a thread of their own (DM_VK_ENC=0: on the replay thread)");
    return 1;
}
void vka_enc_sync(void) {
    if (!g_enc.ring) return;
    flush_pub();
    if (g_enc.ph != vka_enc_tail_pos(&g_enc))
        vka_enc_wait_tail(&g_enc, g_enc.ph, enc_stall_log, NULL);
}
void vka_enc_start(VkCommandBuffer cb) {
    vka_enc_sync();
    extern int vka_gp_active;
    if (!VKA_ENV("DM_VK_ENC", 1) || vka_gp_active || vka_nan_on() || vka_texstats_on() || !up()) { atomic_store_explicit(&g_ecb, VK_NULL_HANDLE, memory_order_relaxed); return; }
    { int bt = VKA_ENV("DM_VK_ENC_BATCH", VKA_ENC_BATCH_DEF); g_enc.batch = bt < 0 ? 0u : bt > (1 << 20) ? (1u << 20) : (uint32_t)bt; }
    { int us = VKA_ENV("DM_VK_ENC_SPIN", VKA_ENC_SPIN_DEF_US), id = VKA_ENV("DM_VK_ENC_IDLE", -1);
      us = us < 0 ? 0 : us > 100000 ? 100000 : us;
      uint64_t spin_t = vka_enc_ns_to_ticks((uint64_t)us * 1000ull);
      uint64_t idle_t = id < 0 ? vka_enc_ns_to_ticks((uint64_t)(us == VKA_ENC_SPIN_DEF_US ? VKA_ENC_IDLE_DEF_US : us) * 1000ull)
                               : vka_enc_ns_to_ticks((uint64_t)(id > 100000 ? 100000 : id) * 1000ull);
      atomic_store_explicit(&g_enc.spin_ticks, spin_t, memory_order_relaxed);
      atomic_store_explicit(&g_enc.idle_ticks, idle_t, memory_order_relaxed); }
    { int tb = VKA_ENV("DM_VK_ENC_TAIL", VKA_ENC_TAIL_DEF);
      atomic_store_explicit(&g_enc.tail_every, tb <= 0 ? 0u : tb > (1 << 20) ? (1u << 20) : (uint32_t)tb, memory_order_relaxed); }
    atomic_store_explicit(&g_ecb, cb, memory_order_relaxed);
}
void vka_enc_stop(void) {
    if (!atomic_load_explicit(&g_ecb, memory_order_relaxed)) return;
    vka_enc_sync();
    atomic_store_explicit(&g_ecb, VK_NULL_HANDLE, memory_order_relaxed);
}
uint64_t vka_enc_total(void) { return g_enc.n_total; }
int vka_enc_on(void) { return atomic_load_explicit(&g_ecb, memory_order_relaxed) != VK_NULL_HANDLE; }
int vka_enc_call(void (*fn)(const void *), const void *arg, size_t n) {
    if (vka_hung()) return 1;
    VkCommandBuffer cb = atomic_load_explicit(&g_ecb, memory_order_relaxed); if (!cb) return 0;
    BEGIN(r_call, E_CALL, A8(n)); r->fn = fn; cpy(&at, arg, n); END();
    return 1;
}
void vka_enc_switch(VkCommandBuffer cb) { atomic_store_explicit(&g_ecb, cb, memory_order_relaxed); flush_pub(); }

void vka_enc_pace(char *b, size_t n, double frames) {
    static uint64_t ln[E_N], lt[E_N], ltn[E_N];
    enum { G_PUSH, G_DRAW, G_PIPE, G_VTX, G_SETS, G_STATE, G_PASS, G_BAR, G_COPY, G_DISP, G_QRY, G_OWN, G_N };
    static const char *gn[G_N] = {"push descriptors", "draws", "pipelines", "vertex/index buffers", "sets+constants", "dynamic state", "passes", "barriers", "copies/clears", "dispatches", "queries", "part submits"};
    double ms[G_N] = {0}, cnt[G_N] = {0};
    uint64_t f = vka_enc_cntfrq();
    for (int i = 0; i < E_N; i++) {
        uint64_t kn = __atomic_load_n(&g_kn[i], __ATOMIC_RELAXED), kt = __atomic_load_n(&g_kt[i], __ATOMIC_RELAXED), ktn = __atomic_load_n(&g_ktn[i], __ATOMIC_RELAXED);
        uint64_t dn = kn - ln[i], dt = kt - lt[i], dtn = ktn - ltn[i]; ln[i] = kn; lt[i] = kt; ltn[i] = ktn;
        int g = i == E_vkCmdPushDescriptorSetKHR ? G_PUSH
              : i == E_vkCmdDraw || i == E_vkCmdDrawIndexed || i == E_vkCmdDrawIndirect || i == E_vkCmdDrawIndexedIndirect || i == E_vkCmdDrawIndirectCount || i == E_vkCmdDrawIndexedIndirectCount || i == E_vkCmdDrawMeshTasksEXT || i == E_vkCmdDrawMeshTasksIndirectEXT ? G_DRAW
              : i == E_vkCmdBindPipeline ? G_PIPE : i == E_vkCmdBindVertexBuffers2 || i == E_vkCmdBindIndexBuffer || i == E_vkCmdSetVertexInputEXT ? G_VTX
              : i == E_vkCmdBindDescriptorSets || i == E_vkCmdPushConstants ? G_SETS
              : i == E_vkCmdBeginRendering || i == E_vkCmdEndRendering || i == E_vkCmdBeginRenderPass || i == E_vkCmdEndRenderPass || i == E_vkCmdClearAttachments ? G_PASS
              : i == E_vkCmdPipelineBarrier ? G_BAR : i == E_vkCmdDispatch || i == E_vkCmdDispatchBase || i == E_vkCmdDispatchIndirect ? G_DISP
              : i == E_vkCmdBeginQuery || i == E_vkCmdEndQuery ? G_QRY : i == E_CALL ? G_OWN
              : i >= E_vkCmdCopyBuffer && i <= E_vkCmdClearDepthStencilImage ? G_COPY : G_STATE;
        cnt[g] += (double)dn;
        if (dtn) ms[g] += (double)dt / (double)dtn * (double)dn / (double)f * 1e3;
    }
    size_t o = 0; if (n) b[0] = 0;
    if (frames <= 0) return;
    for (int g = 0; g < G_N && o < n; g++) if (cnt[g]) o += (size_t)snprintf(b + o, n - o, "%s%s %.2f (%.0f)", o ? ", " : "", gn[g], ms[g] / frames, cnt[g] / frames);
}
void vka_enc_stats(char *b, size_t n, double frames) {
    if (!g_enc.n_calls || frames <= 0) { if (n) b[0] = 0; return; }
    uint64_t busy_ns = vka_enc_ticks_to_ns(atomic_exchange_explicit(&g_enc.busy_ticks, 0, memory_order_relaxed));
    uint64_t wait_ns = vka_enc_ticks_to_ns(g_enc.wait_ticks);
    snprintf(b, n, "command encoder per frame: %.0f calls (%.0f made directly to keep order), busy %.2f ms; the replay thread waited %.2f ms (%.1f times)",
             g_enc.n_calls / frames, g_n_direct / frames, busy_ns / 1e6 / frames, wait_ns / 1e6 / frames, g_enc.n_waits / frames);
    g_enc.n_calls = g_n_direct = g_enc.n_waits = g_enc.wait_ticks = 0;
}
#endif
