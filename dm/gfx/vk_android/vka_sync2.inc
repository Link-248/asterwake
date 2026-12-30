// Targeted VK_KHR_synchronization2 barriers and transfer barrier coalescing (Android replay).
// Included by vka_exec.c (providing the vka_bar_* / vka_img_bar2 / vka_xfer_* runtime symbols),
// and directly testable on the host with #define VKA_SYNC2_CORE_ONLY (requiring only vulkan_core.h).
#ifndef VKA_SYNC2_INC
#define VKA_SYNC2_INC
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    VKA_XFER_BUF_CAP = 64,
    VKA_XFER_IMG_CAP = 32,
    VKA_XFER_DIRTY_W = 1,
    VKA_XFER_DIRTY_R = 2,
    VKA_DOM_TRANSFER = 1,
    VKA_DOM_GFX = 2,
    VKA_DOM_COMPUTE = 4,
    VKA_DOM_ALL = 7
};

typedef struct {
    VkPipelineStageFlags2 src_st, dst_st;
    VkAccessFlags2 src_ac, dst_ac;
    int emit;
} vka_bar2_desc;

// ---------- Exact Synchronization2 stage/access builders (pure, spec-checked) ----------
// Invariant: src_ac NEVER contains any *_READ_BIT (Vulkan 1.3 spec: read-after-write needs write
// bits in srcAccessMask; write-after-read needs only an execution dependency with src_ac = dst_ac = 0).

static inline vka_bar2_desc vka_bar2_transfer_to_gfx(int cond_render, int war_only) {
    VkPipelineStageFlags2 dst = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
    VkAccessFlags2 ac = VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
                        VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                        VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT |
                        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    if (cond_render) {
        dst |= VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
        ac |= VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT;
    }
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .dst_st = dst,
        .src_ac = war_only ? 0 : VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dst_ac = war_only ? 0 : ac,
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_transfer_to_compute(int war_only) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
        .src_ac = war_only ? 0 : VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dst_ac = war_only ? 0 : (VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                                  VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT),
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_transfer_to_transfer(int war_only) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .src_ac = war_only ? 0 : VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dst_ac = war_only ? 0 : (VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT),
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_transfer_to_all(int war_only) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .src_ac = war_only ? 0 : VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dst_ac = war_only ? 0 : (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT),
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_gfx_to_transfer(void) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .src_ac = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                  VK_ACCESS_2_SHADER_WRITE_BIT,
        .dst_ac = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_compute_to_gfx(int cond_render) {
    VkPipelineStageFlags2 dst = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
    VkAccessFlags2 ac = VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
                        VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                        VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT |
                        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    if (cond_render) {
        dst |= VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
        ac |= VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT;
    }
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dst_st = dst,
        .src_ac = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dst_ac = ac,
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_compute_to_transfer(void) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .src_ac = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dst_ac = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_compute_to_all(void) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .src_ac = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dst_ac = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_gfx_to_compute(void) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
        .src_ac = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                  VK_ACCESS_2_SHADER_WRITE_BIT,
        .dst_ac = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                  VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_compute_to_compute(int indirect) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | (indirect ? VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT : 0),
        .src_ac = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dst_ac = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_UNIFORM_READ_BIT |
                  (indirect ? VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT : 0),
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_color_to_sample(void) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .src_ac = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .dst_ac = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_depth_to_sample(void) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .src_ac = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        .dst_ac = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
        .emit = 1
    };
}

// End-of-render-pass barrier scoped strictly to what the pass actually wrote (color, depth/stencil,
// shader stores, or query-pool copy after the pass). When a pass wrote nothing (read-only depth/stencil
// or culled draws), emits a zero-access WAR execution dependency (no cache flush or writeback) if
// any reads occurred, or elides the barrier entirely for an empty pass.
static inline vka_bar2_desc vka_bar2_pass_end(int color_w, int depth_w, int shader_w, int xfer_w,
                                              int any_reads, int cond_render, int ray) {
    VkPipelineStageFlags2 dst = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
    if (cond_render) dst |= VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
    if (ray) dst |= VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    if (!(color_w | depth_w | shader_w | xfer_w)) {
        if (!any_reads) return (vka_bar2_desc){0, 0, 0, 0, 0};
        return (vka_bar2_desc){
            .src_st = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
            .dst_st = dst,
            .src_ac = 0,
            .dst_ac = 0,
            .emit = 1
        };
    }
    VkPipelineStageFlags2 src = 0;
    VkAccessFlags2 sac = 0;
    if (color_w) {
        src |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        sac |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    }
    if (depth_w) {
        src |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        sac |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    if (shader_w) {
        src |= VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
        sac |= VK_ACCESS_2_SHADER_WRITE_BIT;
    }
    if (xfer_w) {
        src |= VK_PIPELINE_STAGE_2_COPY_BIT;
        sac |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    }
    return (vka_bar2_desc){
        .src_st = src,
        .dst_st = dst,
        .src_ac = sac,
        .dst_ac = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .emit = 1
    };
}

static inline vka_bar2_desc vka_bar2_full(void) {
    return (vka_bar2_desc){
        .src_st = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dst_st = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .src_ac = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dst_ac = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .emit = 1
    };
}

// Legacy Vulkan 1.0 stage/access downgrade for devices without synchronization2
static inline VkPipelineStageFlags vka_s2_to_st1(VkPipelineStageFlags2 st, int is_dst) {
    if (!st) return is_dst ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkPipelineStageFlags out = (VkPipelineStageFlags)(st & 0x7fffffffu);
    if (st & (VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT |
              VK_PIPELINE_STAGE_2_RESOLVE_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT |
              VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT))
        out |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (!out) out = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    return out;
}

static inline VkAccessFlags vka_s2_to_ac1(VkAccessFlags2 ac) {
    VkAccessFlags out = (VkAccessFlags)(ac & 0x7fffffffu);
    if (ac & (VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT))
        out |= VK_ACCESS_SHADER_READ_BIT;
    if (ac & VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT)
        out |= VK_ACCESS_SHADER_WRITE_BIT;
    return out;
}

// ---------- Transfer barrier coalescer (pure state machine) ----------
// Tracks pending transfer reads and writes keyed on physical (VkBuffer, [lo, hi)) ranges and VkImage
// handles so back-to-back disjoint transfers emit zero barriers between them. Exact RAW/WAW/WAR
// overlaps flush with a single transfer-to-transfer barrier; non-transfer consumers flush only the
// required domain (graphics, compute, or all) and carry owed visibility bits for other domains until
// satisfied or cleared by a full barrier.
typedef struct {
    uint64_t buf, lo, hi;
} vka_xfer_range;

typedef struct {
    vka_xfer_range w[VKA_XFER_BUF_CAP], r[VKA_XFER_BUF_CAP];
    uint64_t iw[VKA_XFER_IMG_CAP], ir[VKA_XFER_IMG_CAP];
    uint16_t nw, nr, niw, nir;
    uint8_t dirty;    // VKA_XFER_DIRTY_W | VKA_XFER_DIRTY_R
    uint8_t owed_w;   // VKA_DOM_* still owed visibility of earlier flushed transfer writes
    uint8_t owed_r;   // VKA_DOM_* still owed WAR ordering of earlier flushed transfer reads
    uint64_t ops, coalesced, t2t_flushes, con_flushes;
} vka_xfer_state;

static inline void vka_xfer_clear_ranges(vka_xfer_state *s) {
    s->nw = s->nr = s->niw = s->nir = 0;
    s->dirty = 0;
}

static inline void vka_xfer_reset(vka_xfer_state *s) {
    vka_xfer_clear_ranges(s);
    s->owed_w = 0;
    s->owed_r = 0;
}

static inline int vka_xfer_buf_hit(const vka_xfer_range *a, uint16_t n, uint64_t buf, uint64_t lo, uint64_t hi) {
    if (!buf || lo >= hi) return 0;
    for (uint16_t i = 0; i < n; i++)
        if (a[i].buf == buf && a[i].lo < hi && lo < a[i].hi) return 1;
    return 0;
}

static inline int vka_xfer_img_hit(const uint64_t *a, uint16_t n, uint64_t img) {
    if (!img) return 0;
    for (uint16_t i = 0; i < n; i++)
        if (a[i] == img) return 1;
    return 0;
}

static inline int vka_xfer_conflict_buf_read(const vka_xfer_state *s, uint64_t buf, uint64_t lo, uint64_t hi) {
    if (s->owed_w & VKA_DOM_TRANSFER) return 1;
    if (s->nr >= VKA_XFER_BUF_CAP) return 1;
    return vka_xfer_buf_hit(s->w, s->nw, buf, lo, hi);
}

static inline int vka_xfer_conflict_buf_write(const vka_xfer_state *s, uint64_t buf, uint64_t lo, uint64_t hi) {
    if ((s->owed_w | s->owed_r) & VKA_DOM_TRANSFER) return 1;
    if (s->nw >= VKA_XFER_BUF_CAP) return 1;
    return vka_xfer_buf_hit(s->w, s->nw, buf, lo, hi) || vka_xfer_buf_hit(s->r, s->nr, buf, lo, hi);
}

static inline int vka_xfer_conflict_img_read(const vka_xfer_state *s, uint64_t img) {
    if (s->owed_w & VKA_DOM_TRANSFER) return 1;
    if (s->nir >= VKA_XFER_IMG_CAP) return 1;
    return vka_xfer_img_hit(s->iw, s->niw, img);
}

static inline int vka_xfer_conflict_img_write(const vka_xfer_state *s, uint64_t img) {
    if ((s->owed_w | s->owed_r) & VKA_DOM_TRANSFER) return 1;
    if (s->niw >= VKA_XFER_IMG_CAP) return 1;
    return vka_xfer_img_hit(s->iw, s->niw, img) || vka_xfer_img_hit(s->ir, s->nir, img);
}

// Flush pending transfers for a transfer-to-transfer hazard (returns barrier descriptor to emit)
static inline vka_bar2_desc vka_xfer_take_t2t(vka_xfer_state *s) {
    int has_w = (s->dirty & VKA_XFER_DIRTY_W) || (s->owed_w & VKA_DOM_TRANSFER);
    int has_r = (s->dirty & VKA_XFER_DIRTY_R) || (s->owed_r & VKA_DOM_TRANSFER);
    if (!has_w && !has_r) return (vka_bar2_desc){0, 0, 0, 0, 0};
    if (s->dirty & VKA_XFER_DIRTY_W) s->owed_w |= (VKA_DOM_GFX | VKA_DOM_COMPUTE);
    if (s->dirty & VKA_XFER_DIRTY_R) s->owed_r |= (VKA_DOM_GFX | VKA_DOM_COMPUTE);
    s->owed_w &= (uint8_t)~VKA_DOM_TRANSFER;
    s->owed_r &= (uint8_t)~VKA_DOM_TRANSFER;
    vka_xfer_clear_ranges(s);
    s->t2t_flushes++;
    return vka_bar2_transfer_to_transfer(!has_w);
}

static inline void vka_xfer_add_buf_read(vka_xfer_state *s, uint64_t buf, uint64_t lo, uint64_t hi) {
    if (!buf || lo >= hi || s->nr >= VKA_XFER_BUF_CAP) return;
    s->r[s->nr++] = (vka_xfer_range){buf, lo, hi};
    s->dirty |= VKA_XFER_DIRTY_R;
}

static inline void vka_xfer_add_buf_write(vka_xfer_state *s, uint64_t buf, uint64_t lo, uint64_t hi) {
    if (!buf || lo >= hi || s->nw >= VKA_XFER_BUF_CAP) return;
    s->w[s->nw++] = (vka_xfer_range){buf, lo, hi};
    s->dirty |= VKA_XFER_DIRTY_W;
}

static inline void vka_xfer_add_img_read(vka_xfer_state *s, uint64_t img) {
    if (!img || s->nir >= VKA_XFER_IMG_CAP) return;
    if (!vka_xfer_img_hit(s->ir, s->nir, img)) s->ir[s->nir++] = img;
    s->dirty |= VKA_XFER_DIRTY_R;
}

static inline void vka_xfer_add_img_write(vka_xfer_state *s, uint64_t img) {
    if (!img || s->niw >= VKA_XFER_IMG_CAP) return;
    if (!vka_xfer_img_hit(s->iw, s->niw, img)) s->iw[s->niw++] = img;
    s->dirty |= VKA_XFER_DIRTY_W;
}

// Flush pending transfers for consumer domain mask (VKA_DOM_TRANSFER / GFX / COMPUTE / ALL)
static inline vka_bar2_desc vka_xfer_take_consume(vka_xfer_state *s, int dom, int cond_render) {
    if (dom == VKA_DOM_TRANSFER) return vka_xfer_take_t2t(s);
    int need_w = (s->dirty & VKA_XFER_DIRTY_W) || (s->owed_w & dom);
    int need_r = (s->dirty & VKA_XFER_DIRTY_R) || (s->owed_r & dom);
    if (!need_w && !need_r) return (vka_bar2_desc){0, 0, 0, 0, 0};
    int rest = VKA_DOM_ALL & ~dom;
    if (s->dirty & VKA_XFER_DIRTY_W) s->owed_w |= (uint8_t)rest;
    if (s->dirty & VKA_XFER_DIRTY_R) s->owed_r |= (uint8_t)rest;
    s->owed_w &= (uint8_t)~dom;
    s->owed_r &= (uint8_t)~dom;
    vka_xfer_clear_ranges(s);
    s->con_flushes++;
    if (dom == VKA_DOM_GFX) return vka_bar2_transfer_to_gfx(cond_render, !need_w);
    if (dom == VKA_DOM_COMPUTE) return vka_bar2_transfer_to_compute(!need_w);
    return vka_bar2_transfer_to_all(!need_w);
}

#ifndef VKA_SYNC2_CORE_ONLY
// ---------- Runtime Vulkan emitter (Android replay + present thread safe) ----------
// On the replay command buffer (cb == vka_rp_cb()) while the async encoder thread (vka_enc.c)
// is active, barriers go through vka_enc_call so they land in strict FIFO order without touching
// vka_enc.c. On any other command buffer (present thread, upload batch), calls run directly.

typedef struct { VkCommandBuffer cb; VkMemoryBarrier2 mb; } s2_mem_arg;
typedef struct { VkCommandBuffer cb; VkImageMemoryBarrier2 ib; } s2_img_arg;

static void s2_enc_mem(const void *p) {
    s2_mem_arg a; memcpy(&a, p, sizeof a);
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &a.mb};
    vk.vkCmdPipelineBarrier2(a.cb, &d);
}

static void s2_enc_img(const void *p) {
    s2_img_arg a; memcpy(&a, p, sizeof a);
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &a.ib};
    vk.vkCmdPipelineBarrier2(a.cb, &d);
}

static struct {
    _Atomic uint64_t narrow, full, pass_elided;
} g_s2_st;
static uint64_t g_s2_st0[3];

static vka_xfer_state g_xfer;
static int g_xfer_op_depth;
extern uint64_t vka_n_bar;

static void s2_emit_mem(VkCommandBuffer cb, const vka_bar2_desc *d, int full, const char *file, int line) {
    if (!cb || !d->emit) return;
    int is_rp = (cb == vka_rp_cb());
    if (is_rp) vka_n_bar++;
    if (full) {
        atomic_fetch_add_explicit(&g_s2_st.full, 1, memory_order_relaxed);
        extern uint64_t vka_disp_cleared;
        VkCommandBuffer p = cb;
        if (atomic_compare_exchange_strong(&vka_disp_pend, &p, VK_NULL_HANDLE)) vka_disp_cleared++;
        if (is_rp) vka_xfer_reset(&g_xfer);
    } else {
        atomic_fetch_add_explicit(&g_s2_st.narrow, 1, memory_order_relaxed);
    }
    if (is_rp && V.sync2) vka_gbar_notify_sync2(cb, full);
    if (V.sync2) {
        s2_mem_arg a = {
            .cb = cb,
            .mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, d->src_st, d->src_ac, d->dst_st, d->dst_ac}
        };
        if (is_rp && vka_enc_on()) vka_enc_call(s2_enc_mem, &a, sizeof a);
        else s2_enc_mem(&a);
    } else {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, vka_s2_to_ac1(d->src_ac), vka_s2_to_ac1(d->dst_ac)};
        vk.vkCmdPipelineBarrier(cb, vka_s2_to_st1(d->src_st, 0), vka_s2_to_st1(d->dst_st, 1), 0,
                                (mb.srcAccessMask | mb.dstAccessMask) ? 1u : 0u,
                                (mb.srcAccessMask | mb.dstAccessMask) ? &mb : NULL, 0, NULL, 0, NULL);
    }
    if (is_rp && vka_gp_active && file) vka_gp_mark(cb, file, line);
    if (is_rp) vka_xp_ts(cb, 8);
}

void vka_bar_mem2_at(VkCommandBuffer cb, VkPipelineStageFlags2 src_st, VkAccessFlags2 src_ac,
                     VkPipelineStageFlags2 dst_st, VkAccessFlags2 dst_ac, int full, const char *file, int line) {
    vka_bar2_desc d = {src_st, dst_st, src_ac, dst_ac, 1};
    s2_emit_mem(cb, &d, full, file, line);
}

void vka_bar_transfer_to_gfx_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_transfer_to_gfx(V.cond_render, 0);
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_transfer_to_compute_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_transfer_to_compute(0);
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_transfer_to_transfer_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_transfer_to_transfer(0);
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_transfer_to_all_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_transfer_to_all(0);
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_gfx_to_transfer_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_gfx_to_transfer();
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_compute_to_gfx_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_compute_to_gfx(V.cond_render);
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_compute_to_transfer_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_compute_to_transfer();
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_compute_to_all_at(VkCommandBuffer cb, const char *file, int line) {
    if (cb) {
        extern uint64_t vka_disp_cleared;
        VkCommandBuffer p = cb;
        if (atomic_compare_exchange_strong(&vka_disp_pend, &p, VK_NULL_HANDLE)) vka_disp_cleared++;
    }
    vka_bar2_desc d = vka_bar2_compute_to_all();
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_gfx_to_compute_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_gfx_to_compute();
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_compute_to_compute_at(VkCommandBuffer cb, int indirect, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_compute_to_compute(indirect);
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_color_to_sample_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_color_to_sample();
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_depth_to_sample_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_depth_to_sample();
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_pass_end_at(VkCommandBuffer cb, int color_w, int depth_w, int shader_w, int xfer_w, const char *file, int line) {
    // any_reads = 1 unless caller explicitly passes color_w == -1 (empty pass sentinel)
    int any_reads = (color_w >= 0);
    if (color_w < 0) color_w = 0;
    vka_bar2_desc d = vka_bar2_pass_end(color_w, depth_w, shader_w, xfer_w, any_reads, V.cond_render, V.ray);
    if (!d.emit) {
        atomic_fetch_add_explicit(&g_s2_st.pass_elided, 1, memory_order_relaxed);
        return;
    }
    s2_emit_mem(cb, &d, 0, file, line);
}
void vka_bar_full_at(VkCommandBuffer cb, const char *file, int line) {
    vka_bar2_desc d = vka_bar2_full();
    s2_emit_mem(cb, &d, 1, file, line);
}

void vka_img_bar2(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                  VkPipelineStageFlags2 src_st, VkAccessFlags2 src_ac, VkPipelineStageFlags2 dst_st, VkAccessFlags2 dst_ac) {
    if (!cb || !img) return;
    int is_rp = (cb == vka_rp_cb());
    if (is_rp && V.sync2) vka_gbar_notify_sync2(cb, 0);
    if (V.sync2) {
        s2_img_arg a = {
            .cb = cb,
            .ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL, src_st, src_ac, dst_st, dst_ac,
                   from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
                   {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}}
        };
        if (is_rp && vka_enc_on()) vka_enc_call(s2_enc_img, &a, sizeof a);
        else s2_enc_img(&a);
    } else {
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
                                  vka_s2_to_ac1(src_ac), vka_s2_to_ac1(dst_ac),
                                  from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
                                  {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
        vk.vkCmdPipelineBarrier(cb, vka_s2_to_st1(src_st, 0), vka_s2_to_st1(dst_st, 1), 0, 0, NULL, 0, NULL, 1, &b);
    }
}

// ---------- Runtime transfer coalescing helpers (replay thread only) ----------
void vka_xfer_on_full_barrier(void) { vka_xfer_reset(&g_xfer); }
int vka_xfer_in_op(void) { return g_xfer_op_depth > 0; }

void vka_xfer_flush(VkCommandBuffer cb, int consume_mask) {
    if (!cb) { vka_xfer_reset(&g_xfer); return; }
    if (!(g_xfer.dirty || (g_xfer.owed_w & consume_mask) || (g_xfer.owed_r & consume_mask))) return;
    vka_bar2_desc d = vka_xfer_take_consume(&g_xfer, consume_mask, V.cond_render);
    if (d.emit) s2_emit_mem(cb, &d, 0, "vka_sync2.inc", __LINE__);
}

static inline void xfer_op_begin(void) { g_xfer_op_depth++; }
static inline void xfer_op_end(void) { if (g_xfer_op_depth > 0) g_xfer_op_depth--; }

static inline void xfer_buf_read(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkDeviceSize size) {
    uint64_t id = (uint64_t)(uintptr_t)buf, lo = (uint64_t)off, hi = lo + (uint64_t)size;
    if (!buf || !size || hi < lo) return;
    if (vka_xfer_conflict_buf_read(&g_xfer, id, lo, hi)) {
        vka_bar2_desc d = vka_xfer_take_t2t(&g_xfer);
        if (d.emit) s2_emit_mem(cb, &d, 0, "vka_sync2.inc", __LINE__);
    } else if (g_xfer.dirty) {
        g_xfer.coalesced++;
    }
    g_xfer.ops++;
    vka_xfer_add_buf_read(&g_xfer, id, lo, hi);
}

static inline void xfer_buf_write(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkDeviceSize size) {
    uint64_t id = (uint64_t)(uintptr_t)buf, lo = (uint64_t)off, hi = lo + (uint64_t)size;
    if (!buf || !size || hi < lo) return;
    if (vka_xfer_conflict_buf_write(&g_xfer, id, lo, hi)) {
        vka_bar2_desc d = vka_xfer_take_t2t(&g_xfer);
        if (d.emit) s2_emit_mem(cb, &d, 0, "vka_sync2.inc", __LINE__);
    } else if (g_xfer.dirty) {
        g_xfer.coalesced++;
    }
    g_xfer.ops++;
    vka_xfer_add_buf_write(&g_xfer, id, lo, hi);
}

static inline void xfer_img_read(VkCommandBuffer cb, VkImage img) {
    uint64_t id = (uint64_t)(uintptr_t)img;
    if (!img) return;
    if (vka_xfer_conflict_img_read(&g_xfer, id)) {
        vka_bar2_desc d = vka_xfer_take_t2t(&g_xfer);
        if (d.emit) s2_emit_mem(cb, &d, 0, "vka_sync2.inc", __LINE__);
    } else if (g_xfer.dirty) {
        g_xfer.coalesced++;
    }
    g_xfer.ops++;
    vka_xfer_add_img_read(&g_xfer, id);
}

static inline void xfer_img_write(VkCommandBuffer cb, VkImage img) {
    uint64_t id = (uint64_t)(uintptr_t)img;
    if (!img) return;
    if (vka_xfer_conflict_img_write(&g_xfer, id)) {
        vka_bar2_desc d = vka_xfer_take_t2t(&g_xfer);
        if (d.emit) s2_emit_mem(cb, &d, 0, "vka_sync2.inc", __LINE__);
    } else if (g_xfer.dirty) {
        g_xfer.coalesced++;
    }
    g_xfer.ops++;
    vka_xfer_add_img_write(&g_xfer, id);
}

void vka_sync2_stats(char *b, size_t n, double frames) {
    uint64_t nar = atomic_load_explicit(&g_s2_st.narrow, memory_order_relaxed);
    uint64_t ful = atomic_load_explicit(&g_s2_st.full, memory_order_relaxed);
    uint64_t eli = atomic_load_explicit(&g_s2_st.pass_elided, memory_order_relaxed);
    static uint64_t x0[3];
    uint64_t dn = nar - g_s2_st0[0], df = ful - g_s2_st0[1], de = eli - g_s2_st0[2];
    uint64_t dc = g_xfer.coalesced - x0[0], dt = g_xfer.t2t_flushes - x0[1], dk = g_xfer.con_flushes - x0[2];
    g_s2_st0[0] = nar; g_s2_st0[1] = ful; g_s2_st0[2] = eli;
    x0[0] = g_xfer.coalesced; x0[1] = g_xfer.t2t_flushes; x0[2] = g_xfer.con_flushes;
    if (frames <= 0 || !(dn + df + de + dc)) { if (n) b[0] = 0; return; }
    snprintf(b, n, "sync2 barriers/frame: %.1f narrow, %.1f full, %.1f pass-end elided; transfers coalesced %.1f (%.1f t2t, %.1f consumer flushes)",
             dn / frames, df / frames, de / frames, dc / frames, dt / frames, dk / frames);
}
#endif // !VKA_SYNC2_CORE_ONLY
#endif // VKA_SYNC2_INC
