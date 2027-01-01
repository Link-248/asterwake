// What the parts of the replay share: vka_exec.c (runs a command list, submissions, fences), vka_query.c, vka_gputime.c, vka_crumbs.c, vka_copy.c, vka_drawargs.c, vka_crashtrace.c, vka_accel.c. Only these include it
#ifndef VKA_EXEC_PARTS_H   // (a test defines it and brings its own stand-ins)
#define VKA_EXEC_PARTS_H
#if defined(__ANDROID__)
#include "vka_submission.h"
#include "vka_mlfg.h"
#include "vka_tf.h"
#include "vka_hangparts.h"
#include "vka_chunk.h"
#include "gpu/nvn_mtl.h"
#include "gpu/nvn_message.h"
#include "gpu/nvn_sparse.h"
#include "gpu/nvn_timestamp.h"
#include "gpu/nvn_deswizzle.h"
#include "vka_present_rot.h"
#include "vka_depthcopy_spv.h"
#include "vka_clearmask_spv.h"
#include "vka_dspack_spv.h"
#include "vka_t2tpath.h"
#include "vka_qsched.h"
#include "vka_skipwarn.h"
#include "vka_memu_order.h"
#include "vka_rcgpu.h"
#include <unistd.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "vka_share.h"
#include "vka_tstick.h"
#include <sys/resource.h>
#include <errno.h>
#pragma GCC visibility push(hidden)
typedef struct { uint64_t serial; p_set_rt rt; int has_rt; p_scissor sc; int has_sc; int64_t copy_stride, copy_img_stride; int rc_skip, rc_eval, rc_gpu, rc_cat, cs_skip, copy_skip; uint32_t rc_slot, rc_inv; vka_dstate d; vka_tf_queue tf;
    uint32_t graphics_scg, priority_report[2];
    nvn_marker_id marker[2];
} qstate;   // what a queue keeps between submissions (d: the draw state, vka_draw.c; rc_gpu .. rc_inv: Render conditions on the GPU)
extern qstate S;
enum { NSLOT = VKA_NSLOT };
enum { NCHUNK = 32 };
extern struct slot_state { VkCommandBuffer cb; uint64_t fence, tick; int nx, sent; VkCommandBuffer x[NCHUNK]; } g_slot[NSLOT];
extern unsigned g_slot_i;
extern int g_chunk_draws, g_nx;
extern int g_copy_fmt, g_copy_slices;
extern VkCommandBuffer g_cb;
typedef struct { int kind; uint32_t mode, v, type; uint64_t addr, q0, q1; } pop;   // kind 1 event, 2 counter report, 3 frame span, 4 report marker (DM_VK_RC_LOG), 5 counted samples-passed report, 8 a feedback counter's reset or a captured draw's counts, 9 a pipeline statistics report or reset, 6 occlusion queries given back unread (q0..q1: their sequence numbers), 7 completion time (the tick's measure, DM_VK_TSCAL; q0: the slot + 1)
extern uint64_t g_frame, g_stat_ops, g_stat_draws, g_stat_skipped;
int rc_sub_done(uint64_t s);
extern int g_rcl;
void oq_stats(char *b, size_t n, double frames);   // (Occlusion queries)
void rc_stats(char *b, size_t n, double frames);   // (Render conditions on the GPU)
extern uint64_t g_n_ub, g_n_sub, g_rec_ns, g_n_pclear, g_n_chunks;
extern uint64_t g_job_frame;
extern int g_job_frame_set;
uint64_t vka_frame(void);
void post(pop o);
volatile uint32_t *vka_event_word(volatile uint32_t *w);
void vka_event_replayed(volatile uint32_t *w, uint32_t mode, uint32_t v);
static inline void replay_event(const void *a) {
    p_wait_event e; memcpy(&e, a, sizeof e);   // SignalEvent and ReportValue carry the same word, mode and value
    volatile uint32_t *w = vka_event_word(e.val);
    if (!w) { VRED_ONCE("event signal at %p has no backing, skipped", (const void *)e.val); return; }
    post((pop){1, e.mode, e.value, 0, (uintptr_t)w});
    vka_event_replayed(w, e.mode, e.value);
}
extern int g_tfc_on;
static inline int tfc_type(uint64_t t) { return t == NVN_COUNTER_TYPE_PRIMITIVES_GENERATED || t == NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN; }
void tfc_done(const pop *o);
uint64_t tfc_read(uint64_t t);
VkResult replay_query(PFN_vkGetQueryPoolResults get, VkQueryPool pool, uint32_t first, uint32_t count, size_t size, void *out, VkDeviceSize stride, VkQueryResultFlags flags);
enum { OQ_N = 16384, OQ_RB = 256 };   // queries in the ring; results read at a time
extern int g_oq_count, g_oq_fresh, g_oq_open;
extern uint32_t g_oq_lost;
extern uint64_t g_oq_head, g_oq_seg0;
extern uint64_t g_oqs_reset, g_oqs_rep, g_oqs_const, g_oqs_q, g_oqs_full, g_oqs_skip, g_oqs_fly;
void oq_reset(void);
typedef struct { uint64_t q0, q1; uint32_t lost, fresh; } oq_seg;   // a counted report's segment (Render conditions on the GPU)
int oq_report(uint64_t ad, uint32_t t, oq_seg *sg);
void oq_lost(uint64_t skipped0);
void oq_done(const pop *o, uint64_t ticks);
extern int g_ps, g_ps_count, g_ps_open;
int ps_value(uint64_t t);
int ps_mark(uint64_t t, uint64_t ad);
void ps_done(const pop *o, uint64_t ticks);
extern struct g_state { int tried; VkBuffer buf; VkDeviceMemory mem; volatile uint32_t *map; PFN_vkCmdBeginConditionalRenderingEXT begin; PFN_vkCmdEndConditionalRenderingEXT end; PFN_vkCmdCopyQueryPoolResults copy; } G;
enum { RC_DIRECT = 1, RC_MESH = 2, RC_PRED = 4 };
extern unsigned g_rc_paths;
extern _Atomic uint64_t g_rcg_fence;
extern int g_rcg_on;
extern uint64_t g_rcg_lo, g_rcg_copied;
extern uint64_t g_rcs_n[RCG_N], g_rcs_d[RCG_N], g_rcs_fb[RCGF_N], g_rcs_gread, g_rcs_gunread, g_rcs_gskip, g_rcs_gskipd, g_rcs_copies;
enum { RCG_RING = 8192 };   // GPU-predicated blocks whose results are read back for the statistics
typedef struct { uint64_t sub, q; uint32_t draws, inv; } rcg_ent;
extern rcg_ent g_rcgr[RCG_RING];
extern uint64_t g_rcgr_h, g_rcgr_t;
extern int64_t g_rcg_cur;
void rcg_block_end(void);
void rcg_flush(void);
void rcg_resolve(void);
extern _Atomic uint64_t g_cal_post[NSLOT];
extern VkQueryPool g_sqp;
extern double g_sq_ns;
uint64_t report_ns(uint32_t frame, uint64_t t);   // vka_gputime.c
extern struct qf_state { PFN_vkCreateQueryPool create; PFN_vkCmdResetQueryPool reset; PFN_vkCmdWriteTimestamp write; PFN_vkGetQueryPoolResults get; } qf;
extern VkQueryPool g_qp;
extern int g_ts_ok;
extern double g_ts_ns;
extern uint64_t g_slot_frame[NSLOT];
extern uint8_t g_slot_ts[NSLOT];
extern uint32_t g_slot_parts[NSLOT];
extern uint32_t g_part_seen;
extern uint32_t g_part_draws[NSLOT][33];
extern uint64_t g_slot_started[NSLOT];
enum { QPS = 2 * (NCHUNK + 1) };   // queries a slot: a top and a bottom per part
int ts_init(void);
int crash_requested(void);
void crash_begin(unsigned k);
void crash_report(void);
extern uint8_t g_cal_on[NSLOT];
extern uint32_t g_cal_draws[NSLOT];
extern uint64_t g_cal_sig[NSLOT];
extern _Atomic int g_tscal;
extern _Atomic uint8_t g_cal_arm[NSLOT];
extern _Atomic uint64_t g_cal_seenq[NSLOT][2 * (NCHUNK + 1)];
extern uint64_t g_cal_prev[NSLOT][2 * (NCHUNK + 1)];
int tscal(void);
void cal_submit(uint32_t q);
void gpu_tag_begin(uint64_t f);
void gpu_slot_done(unsigned slot);
// What each recent submission held, by fence, for the [RED] lines of a GPU hang (vka_dev.c hang_declare): every submission from the first one not done (fence) on, with
// how long before the hang it was handed to the queue (a device loss leaves the timeline unreadable: fence is then the first after the last one published done)
enum { NHREC = NSLOT };   // A full queue must still describe its oldest consecutive fence.
extern struct hrec_state { uint64_t fence, frame, queue, draws, ops, skipped, t_ns, sub_ns; } g_hrec[NHREC];
void record_visibility(uint64_t fence, uint64_t queries, unsigned paths);
// Record only in detailed diagnostics. The CPU can be hundreds of markers
// ahead of the last GPU write. Keep the same lifetime as the marker ring.
enum { CRUMB_RANGES = 8 };
typedef struct { VkBuffer buf; VkDeviceSize off, size; uint32_t binding, intent; } crumb_range;
typedef struct {
    VkBuffer buf;
    VkDeviceSize off;
    uint32_t n, omitted;
    crumb_range range[CRUMB_RANGES];
} crumb_source;
extern uint64_t g_crumb_fence;
extern vka_span g_crumb_buf;
extern int g_crumb_lv;
// Level 4. Find indirect arguments used later in the recorded list. Only
// sample twelve bytes inside a current storage binding, in the original
// placed buffer. The CPU reads these samples only in the fault reporter.
enum { WATCH_COUNT = 12, WATCH_WORDS = WATCH_COUNT * 6 };
typedef struct { uint32_t range; VkDeviceSize off; } watch_record;
typedef struct {
    uint64_t pages, segments;
    uint32_t count, clipped, tapped;
    uint64_t meta[2][8];
    watch_record records[WATCH_COUNT];
} dispatch_watch;
extern const uint8_t *g_watch_next;
void watch_collect(dispatch_watch *, const crumb_source *);
__attribute__((visibility("hidden"))) void prefix_transfer_note(VkBuffer b, VkDeviceSize off, VkDeviceSize bytes, const char *op);
void prefix_dropped(uint64_t dst, uint64_t bytes, const char *op, unsigned missing);
__attribute__((visibility("hidden"))) void prefix_update_drop(uint64_t dst, uint64_t n, uint64_t issued, const char *op);
void fill_range(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t value);
void vka_crumb(VkCommandBuffer cb, int kind, uint64_t key);
void vka_crumbs_dump(void);
extern uint64_t g_cur_fence;
uint64_t vka_rp_fence(void);
// ---------- Buffers ----------
// A page of a virtual pool with nothing mapped behind it reads as zeros, and what is written there goes nowhere; the rest of the command is not affected. → the bytes at a up
// to the end of such a page (at most n), 0 where the address is no hole
static inline uint64_t hole_run(uint64_t a, uint64_t n) {
    uint64_t k = 4096 - (a & 4095), p; if (k > n) k = n;
    return nvn_sparse_alias(a, a + k) && !nvn_sparse_buffer_run(a, k, &p) ? k : 0;
}
void buf_fill(uint64_t dst, uint64_t n, uint32_t value);
void buf_copy(uint64_t src, uint64_t dst, uint64_t n);
void buf_update(const void *data, uint64_t dst, uint64_t n);
void grid_target_request(const char *op);
void grid_clear_request(const p_clear_color *c, const p_clear_tex *tc);
void clear_color(const p_clear_color *c, uint32_t op, uint32_t size);
void clear_ds(const p_clear_ds *c);
void clear_tex(const p_clear_tex *c);
void copy_bt(const p_copy_b2t *c, int to_tex);
void draw_tex(const p_draw_tex *c);
void copy_t2t(const p_copy_t2t *c);
extern uint64_t g_mdx_ep, g_mdx_scan_ep, g_mdx_sub, g_mdx_copies, g_mdx_splits, g_mdx_scans;
extern const uint8_t *g_xret[17];
extern int g_nxret;
void mdx_write(void);
extern uint64_t g_qdx_ep, g_qdx_scan_ep, g_qdx_sub, g_qdx_copies, g_qdx_splits, g_qdx_scans;
void qdx_write(void);
extern uint64_t g_mdx_writer, g_qdx_writer;
static inline void indirect_barrier(void) {
    if (g_mdx_writer == g_mdx_ep) mdx_write();
    if (g_qdx_writer == g_qdx_ep) qdx_write();
}
void mdx_before_draw(const uint8_t *p, const p_draw *d);
void qdx_before_draw(const uint8_t *p, const p_draw *d);
extern int g_memu_cover;
extern uint64_t g_memu_sub;
extern int g_memu_short;
int memu_cross(void);
int memu_ccross(void);
static inline int memu_same_rt(const void *a) { return memu_ccross() && vka_pass_keep() && S.has_rt && vka_rt_same((const p_set_rt *)a, 1, &S.rt, S.has_rt); }
void vka_memu_stop_stats(char *b, size_t n, double frames);
int memu_allowed(uint32_t op);
void memu_cond_skip(const uint8_t *p, const void *a, uint32_t size);
void memu_before_draw(const uint8_t *p, const p_draw *d);
#include "gpu/nvn_accel.h"
void as_build(VkCommandBuffer cb, const void *rec);
void as_copy(VkCommandBuffer cb, const p_as_copy *c);
#pragma GCC visibility pop
#endif
#endif
