// The occlusion queries (vka_oq_*, oq_*) follow Swap2-Native's: Copyright (c) 2026 Swap2-Native contributors, MIT (LICENSE).
// The command replay: hle_nvn.c records the game's NVN commands into the game's own command memory (nvn_obj.h records); a submission replays its handles here into one
// Vulkan command buffer (mtl_sub_begin → mtl_exec per handle → mtl_sub_commit), as nvn_mtl.m does into Metal. This milestone covers what a first frame needs: render targets,
// colour / depth-stencil / texture clears, buffer and texture copies, inline updates and fills, barriers, events, counters and fences. Draws and dispatches log once and are skipped
// until the shader side lands. Every transfer op is followed by a full memory barrier: correct, not fast
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_mlfg.h"
#include "vka_tf.h"
#include "vka_hangparts.h"
#include "vka_chunk.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/nvn_timestamp.h"
#include "../tex/nvn_deswizzle.h"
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
#include "vka_lateblend.h"

typedef struct { uint64_t serial; p_set_rt rt; int has_rt; p_scissor sc; int has_sc; int64_t copy_stride, copy_img_stride; int rc_skip, rc_eval, rc_gpu, rc_cat, cs_skip, copy_skip; uint32_t rc_slot, rc_inv; vka_dstate d; vka_tf_queue tf;
    uint32_t graphics_scg, priority_report[2];
    nvn_marker_id marker[2];
} qstate;   // what a queue keeps between submissions (d: the draw state, vka_draw.c; rc_gpu .. rc_inv: Render conditions on the GPU)
static qstate S;
vka_tf_queue *vka_tf_current(void) { return &S.tf; }
enum { NQS = 8 };
static qstate g_qs[NQS]; static int g_nqs;
enum { NSLOT = VKA_NSLOT };
_Static_assert(NSLOT < 64, "rc_sub_done takes a submission 64 back as done");
enum { NCHUNK = 32 };
static struct { VkCommandBuffer cb; uint64_t fence, tick; int nx, sent; VkCommandBuffer x[NCHUNK]; } g_slot[NSLOT];   // tick: its latest commit's (free again once it is done)   // x: the command buffers a submission goes on in once it hands its first part to the queue (chunk)
static unsigned g_slot_i;
static uint64_t g_part_freev[NSLOT * NCHUNK]; static vksh_list g_part_free = {.v = g_part_freev, .cap = NSLOT * NCHUNK};   // the parts' command buffers of finished submissions (vka_share.h)
static void slot_done(unsigned i) {   // the GPU is done with slot i's submission: what it took is free for any slot
    for (int p = 0; p < g_slot[i].nx; p++) vksh_give(&g_part_free, (uint64_t)(uintptr_t)g_slot[i].x[p]);
    g_slot[i].nx = g_slot[i].sent = 0; vka_draw_slot_done(i);
}
static int g_chunk_draws = -1, g_nx; static uint64_t g_chunk_d0, g_chunk_j0; extern uint64_t vka_n_jobs;   // chunk(): draws a part, parts this submission, draws at its part's start
static int g_copy_fmt, g_copy_slices;
static VkCommandPool g_pool;
static VkCommandBuffer g_cb;   // the submission being recorded (NULL without a device)
VkCommandBuffer vka_rp_cb(void) { return g_cb; }
#include "vka_sync2.inc"
// Only the recorder touches this flag. The encoder gets its own copy in part_arg
// because the recorder can already be several command buffers ahead.
static int g_part_moves;
void vka_rp_image_move(void) { g_part_moves = 1; }
static int part_moves_take(void) { int moves = g_part_moves; g_part_moves = 0; return moves; }
typedef struct { int kind; uint32_t mode, v, type; uint64_t addr, q0, q1; } pop;   // kind 1 event, 2 counter report, 3 frame span, 4 report marker (DM_VK_RC_LOG), 5 counted samples-passed report, 8 a feedback counter's reset or a captured draw's counts, 9 a pipeline statistics report or reset, 6 occlusion queries given back unread (q0..q1: their sequence numbers), 7 completion time (the tick's measure, DM_VK_TSCAL; q0: the slot + 1)
static pop *g_post; static int g_npost, g_postcap;
static uint64_t g_frame, g_stat_ops, g_stat_draws, g_stat_skipped;
#if VKA_MLFG
static int g_mlfg_recorded;
#endif
static int g_origin_ll = 1, g_queue_origin_ll = 1;
static _Atomic int g_depth_zero;
_Atomic int vka_synclog_n;   // DM_VK_SYNCLOG: lines left (mtl_wait)
#define g_synclog vka_synclog_n
static double ms_now(void) { return (now_ns() % 1000000000000ull) / 1e6; }
// Render conditions under render_cond (OP_RENDER_COND, rc_known), evaluated on the CPU at record time from the records in memory. A report reaches memory only when its
// submission completes (post_run), so the replay keeps, per report address, the latest report recorded there: its kind and the number of the submission that recorded it
// (open addressing, a power of two, grown at half full; one entry per address, so its size follows the game's distinct report addresses, not its reports). While that
// submission is being recorded or still on the GPU (rc_sub_done), a timestamp report's counter reads 0 (the time goes in the second field: Tears of the Kingdom's
// conditional clears) and a counted samples-passed report (Occlusion queries, below) is unknown; once it is done, memory holds the answer. A report the replay writes as a
// constant (another counter, or samples passed not counted: DM_VK_OCCLUSION=0, no query pool, no GPU) is unknown for as long as it is the latest at its address.
// An unknown condition keeps drawing: right for occlusion culling, which only saves work. Before 2026-11-08 only the timestamp reports of the submission being recorded
// read 0 (an earlier submission's still on the GPU read old memory) and every address a non-timestamp report had ever written read unknown for good; before that a pair of
// samples-passed reports both read the constant 1 and a RENDER_IF_NOT_EQUAL block on an occlusion query was skipped, and a table of 64 timestamp reports dropped the rest
// (nvn_mtl.m: Splatoon Raiders' 285 ink queries came before its conditional clears, and the clears wiped the lit scene)
enum { RCK_TS = 1, RCK_CONST = 2, RCK_OQ = 3, RCK_OQC = 4 };   // a timestamp report; a counter written as a constant; a counted samples-passed report (OQC: its count goes on from the report before, no reset between)
typedef struct { uint64_t addr, sub, q0; uint32_t kind; uint16_t nq, lost;
#ifdef DM_GENERIC_HOST
    uint64_t since;   // first write after this report, including occlusion reports (q0 is their query)
#endif
} rc_ent;   // q0, nq, lost: a counted report's segment (its first query's sequence number, queries, draws counted 1; saturated at RCG_SAT)
enum { RCM_MAX = 1u << 20 };   // addresses kept at most (32 MB): a condition on a report at an address past it reads memory
static rc_ent *g_rcm; static uint32_t g_rcm_cap, g_rcm_n;
static uint64_t g_n_sub;   // (the submission count, below)
static int g_rc_rec;       // a submission (number g_n_sub) is being recorded: mtl_sub_begin to its commit
static struct { uint64_t sub, fence; } g_rc_subf[64];   // the fences of the latest submissions by number (sub_commit)
static rc_ent *rcm_find(uint64_t a) {
    if (!g_rcm_cap || !a) return NULL;
    for (uint32_t i = (uint32_t)(a >> 4) & (g_rcm_cap - 1);; i = (i + 1) & (g_rcm_cap - 1)) { if (g_rcm[i].addr == a) return &g_rcm[i]; if (!g_rcm[i].addr) return NULL; }
}
static void rc_note(uint64_t a, uint32_t kind, uint64_t q0, uint64_t nq, uint64_t lost) {   // a report recorded at a
    if (!a) return;
    rc_ent *e = rcm_find(a);
    if (!e) {
        if ((g_rcm_n + 1) * 2 > g_rcm_cap) {
            uint32_t nc = g_rcm_cap ? g_rcm_cap * 2 : 4096; rc_ent *t = nc <= 2 * RCM_MAX ? calloc(nc, sizeof *t) : NULL;
            if (!t) { VRED_ONCE("render conditions: the report table cannot grow past %u addresses: conditions on reports at new addresses read memory", g_rcm_n); return; }
            for (uint32_t k = 0; k < g_rcm_cap; k++) if (g_rcm[k].addr) { uint32_t i = (uint32_t)(g_rcm[k].addr >> 4) & (nc - 1); while (t[i].addr) i = (i + 1) & (nc - 1); t[i] = g_rcm[k]; }
            free(g_rcm); g_rcm = t; g_rcm_cap = nc;
        }
        uint32_t i = (uint32_t)(a >> 4) & (g_rcm_cap - 1); while (g_rcm[i].addr) i = (i + 1) & (g_rcm_cap - 1);
        e = &g_rcm[i]; e->addr = a; g_rcm_n++;
    }
#ifdef DM_GENERIC_HOST
    if (DM_GAME_RENDER_COND == 2) e->since = vka_tex_counter_mark();
#endif
    e->sub = g_n_sub; e->kind = kind; e->q0 = q0; e->nq = (uint16_t)(nq < RCG_SAT ? nq : RCG_SAT); e->lost = (uint16_t)(lost < RCG_SAT ? lost : RCG_SAT);
}
static int rc_sub_done(uint64_t s) {   // submission s has completed (its reports are in memory)
    if (g_rc_rec && s == g_n_sub) return 0;
    unsigned k = s % 64;
    if (g_rc_subf[k].sub == s) return g_rc_subf[k].fence <= vka_done();
    return 1;   // 64 or more submissions old: done (mtl_sub_begin waits for a slot's fence before reusing it, and there are NSLOT)
}
static int g_rcl = -1; static _Atomic uint64_t g_rc_done;   // DM_VK_RC_LOG lines left (rcl_op); the latest submission whose reports post_run has written

int vka_origin_ll(void) { return __atomic_load_n(&g_origin_ll, __ATOMIC_RELAXED); }
int vka_queue_origin_ll(void) { return g_queue_origin_ll; }
int vka_depth_zero(void) { return g_depth_zero; }
void mtl_set_origin_lower_left(int on) { if (__atomic_exchange_n(&g_origin_ll, on != 0, __ATOMIC_RELAXED) != (on != 0)) VLOGQ(present, "window origin: %s", on ? "lower left (the present flips the picture)" : "upper left"); }
void vka_rp_set_queue_origin(int on) { g_queue_origin_ll = on != 0; }
void mtl_set_depth_zero(int on) { g_depth_zero = on != 0; }
static void oq_stats(char *b, size_t n, double frames);   // (Occlusion queries)
static void rc_stats(char *b, size_t n, double frames);   // (Render conditions on the GPU)
// Replay statistics every 300 frames (DM_VK_STATS=0: none): what a frame costs the GPU in passes and barriers (each pass loads and stores its attachments on a tiler), and the
// CPU per draw (recording: mtl_sub_begin to vkEndCommandBuffer)
extern uint64_t vka_n_rp, vka_n_bar; static uint64_t g_n_ub, g_n_sub, g_rec_ns, g_n_pclear, g_n_chunks;
static _Atomic uint64_t g_fstart[64], g_fstart_f[64];   // when the replay began recording each frame's first submission (its number mod 64): the adaptive floor's spans
static uint64_t g_job_frame; static int g_job_frame_set;   // the frame of the submission the worker replays (vka_exec_sub_frame)
void vka_exec_sub_frame(uint64_t f) { g_job_frame = f; g_job_frame_set = 1; }
uint64_t vka_frame_start_ns(uint64_t f) { unsigned k = f % 64; return atomic_load(&g_fstart_f[k]) == f ? atomic_load(&g_fstart[k]) : 0; }   // now_ns; 0 = not known (vka_perf.c)
// The skipped-work warning (vka_skipwarn.h, DM_VK_SKIP_WARN): once per run, when the replay skipped over the threshold's share of the draws and dispatches in two windows of
// VKS_WINDOW frames in a row for causes of the device (refused pipelines and shaders, a missing feature) or shaders missing from the pack, the [RED] line below and
// nxhost_skip_status (the launcher's notice). Its advice follows the largest cause
static vkskip g_skipw; static _Atomic int g_skipw_pct;
extern void vka_draw_skips(uint64_t dev[VKS_N], uint64_t *work, uint64_t *other);
static void skipwarn_frame(uint64_t f) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // Record cumulative counts at a frame boundary without reading GPU memory
    // or changing skip decisions. Keep reporting after the one-shot warning.
    if (f == 1 || !(f % 120)) {
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        extern void vka_geometry_stats(uint64_t);
        vka_geometry_stats(f);
#endif
        vka_skip_counts totals;
        uint64_t drawn, dispatched;
        vka_draw_stats(&drawn, NULL, &dispatched, NULL);
        vka_draw_skip_counts(&totals);
        for (int op = 0; op < 2; op++) {
            const uint64_t *s = totals.count[op];
            VLOG("geometry trial frame %llu %s %llu unbound %llu absent %llu refused %llu compiling %llu pipeline %llu bind %llu pass %llu state %llu other %llu",
                 (unsigned long long)f, op ? "dispatch" : "draw", (unsigned long long)(op ? dispatched : drawn),
                 (unsigned long long)s[VKS_UNBOUND], (unsigned long long)s[VKS_ABSENT], (unsigned long long)s[VKS_REFUSED],
                 (unsigned long long)s[VKS_COMPILING], (unsigned long long)s[VKS_NO_PIPELINE], (unsigned long long)s[VKS_BIND],
                 (unsigned long long)s[VKS_PASS], (unsigned long long)s[VKS_STATE], (unsigned long long)s[VKS_OTHER]);
        }
    }
#endif
    static int th = -1; if (th < 0) th = VKA_ENV("DM_VK_SKIP_WARN", VKS_DEFAULT_PCT);
    if (th <= 0 || g_skipw.fired) return;
    uint64_t dev[VKS_N], work, other; vka_draw_skips(dev, &work, &other);
    if (!vkskip_step(&g_skipw, f, work, dev, other, th)) return;
    // the largest cause, named first: this device has no mesh shading, or the pack lacks shaders (an incomplete dump, an older split), which no driver choice here changes
    int mesh = !strncmp(g_skipw.causes, vks_name[VKS_MESH], strlen(vks_name[VKS_MESH]));
    int missing = !strncmp(g_skipw.causes, vks_name[VKS_MISSING], strlen(vks_name[VKS_MISSING]));
    int unseen = !strncmp(g_skipw.causes, vks_name[VKS_GUESTMEM], strlen(vks_name[VKS_GUESTMEM]));   // (a driver whose placed maps fail: vka_mem.c "placed maps do not work")
    VRED("%d %% of draws skipped over the last %d frames (causes: %s): %s", g_skipw.pct, VKS_WINDOW, g_skipw.causes,
         mesh ? "this GPU has no mesh shading, so some models are missing"
              : missing ? "the pack's shader library lacks shaders the game uses: prepare the game again from a complete dump"
              : unseen ? "the GPU cannot see the game's memory (its placed memory maps failed, vka_mem.c): another GPU driver (Settings > GPU driver) may map it" : "the GPU driver may not suit this game");
    atomic_store_explicit(&g_skipw_pct, g_skipw.pct, memory_order_release);
}
// The launcher's notice (Native.skipStatus): "<percent> <causes>" once the warning fired, "" before; the buffer ends with a NUL
__attribute__((visibility("default"))) void nxhost_skip_status(char *buf, size_t n) {
    int p = atomic_load_explicit(&g_skipw_pct, memory_order_acquire);
    if (n) { if (p > 0) snprintf(buf, n, "%d %s", p, g_skipw.causes); else buf[0] = 0; }
}
void mtl_set_frame(uint64_t f) {
    g_frame = f; vka_ctl_frame(f);
    { if (atomic_load_explicit(&vka_synclog_n, memory_order_relaxed) > 0) VLOG("sync frame %llu begins at %.2f ms", (unsigned long long)f, (now_ns() % 1000000000000ull) / 1e6); }
    skipwarn_frame(f); vka_tex_diag_frame(); vka_tbuf_frame(f);
    static uint64_t f0, d0, rp0, b0, ub0, s0, r0, o0, pc0, ch0;
    int on = VKA_ENV("DM_VK_STATS", 1) != 0;
    if (on && f - f0 >= 300) {
        double n = (double)(f - f0);
        if (f0) VLOGQ(perf, "replay up to frame %llu: per frame %.0f draws, %.0f render passes, %.0f clears / copies (%.0f in a pass), %.0f full barriers, %.0f inline uniform updates, %.1f submissions (%.1f parts); recording %.2f ms a frame (%.2f us a draw)",
                     (unsigned long long)f, (g_stat_draws - d0) / n, (vka_n_rp - rp0) / n, (g_stat_ops - o0) / n, (g_n_pclear - pc0) / n, (vka_n_bar - b0) / n, (g_n_ub - ub0) / n, (g_n_sub - s0) / n, (g_n_sub - s0 + g_n_chunks - ch0) / n, (g_rec_ns - r0) / n / 1e6,
                     g_stat_draws > d0 ? (g_rec_ns - r0) / 1e3 / (double)(g_stat_draws - d0) : 0.0);
        { char pb[1024]; void vka_draw_prof(char *b, size_t n, double draws); vka_draw_prof(pb, sizeof pb, (double)(g_stat_draws - d0)); if (pb[0]) VLOGQ(perf, "draw path per draw (us): %s", pb);
          vka_enc_stats(pb, sizeof pb, n); if (pb[0]) VLOGQ(perf, "%s", pb);
          vka_floor_stats(pb, sizeof pb); if (pb[0]) VLOGQ(perf, "%s", pb);
          vka_rp_bar_stats(pb, sizeof pb, n); if (pb[0]) VLOGQ(perf, "%s", pb);
          vka_gbar_stats(pb, sizeof pb, n); if (pb[0]) VLOGQ(perf, "%s", pb);
          vka_sync2_stats(pb, sizeof pb, n); if (pb[0]) VLOGQ(perf, "%s", pb);
          oq_stats(pb, sizeof pb, n); if (pb[0]) VLOGQ(perf, "%s", pb);
          rc_stats(pb, sizeof pb, n); if (pb[0]) VLOGQ(perf, "%s", pb);
          { void vka_drv_memo_stats(char *b, size_t n); vka_drv_memo_stats(pb, sizeof pb); if (pb[0]) VLOGQ(perf, "%s", pb); }
          vka_memu_stats(pb, sizeof pb); if (pb[0]) VLOGQ(perf, "%s", pb);
          { void vka_memu_stop_stats(char *b, size_t n, double frames); vka_memu_stop_stats(pb, sizeof pb, n); if (pb[0]) VLOGQ(perf, "%s", pb); } }
        { static uint64_t fc; if (f - fc >= 1800) { vka_disp_census(f); fc = f; } }   // (every 1,800 frames)
        vka_dobj_census(f);   // DM_VK_DISP_OBJ (its own interval)
        f0 = f; d0 = g_stat_draws; rp0 = vka_n_rp; b0 = vka_n_bar; ub0 = g_n_ub; s0 = g_n_sub; r0 = g_rec_ns; o0 = g_stat_ops; pc0 = g_n_pclear; ch0 = g_n_chunks;
    }
}
uint64_t vka_frame(void) { return g_frame; }
// The replay worker can lag behind presentation. Inline replay has no queued job.
uint64_t vka_rp_frame(void) { return g_job_frame_set ? g_job_frame : g_frame; }
uint64_t vka_rp_sub(void) { return g_n_sub; }
void vka_exec_counts(uint64_t *ops, uint64_t *subs, uint64_t *rec_ns) { *ops = g_stat_ops; *subs = g_n_sub; *rec_ns = g_rec_ns; }
void mtl_stats(uint64_t *passes, uint64_t *draws) { if (passes) *passes = g_stat_ops; if (draws) *draws = g_stat_draws; }
// The first submission's prepare step, outside the graphics gate (hle_nvn.c): the device, then the boot hold (vka_pso.c vka_pso_prepare_hold, DM_VK_PREPARE)
void mtl_prepare(void) { if (vka_init()) vka_pso_prepare_hold(); }
void mtl_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
void mtl_exec_rest(const uint64_t *handles, int n) { (void)handles; (void)n; }

void vka_rp_queue_activate(uint64_t serial) {
    if (S.serial == serial) return;
    int i = 0; while (i < g_nqs && g_qs[i].serial != S.serial) i++;
    if (S.serial) { if (i == g_nqs && g_nqs < NQS) g_nqs++; if (i < NQS) g_qs[i] = S; }
    for (i = 0; i < g_nqs; i++) if (g_qs[i].serial == serial) { S = g_qs[i]; return; }
    memset(&S, 0, sizeof S); S.serial = serial;
}
void vka_rp_queue_forget(uint64_t serial) {
    for (int i = 0; i < g_nqs; i++) if (g_qs[i].serial == serial) { g_qs[i] = g_qs[--g_nqs]; break; }
    if (S.serial == serial) memset(&S, 0, sizeof S);
}
// A finalized program leaves the bindings of every queue (upstream nxnative 1440a736, there for Metal): NVN reads a program only when it is bound, so a game may finalize one that a
// queue still has bound and reuse its memory. Fire Emblem Fortune's Weave does this when its title screen hands over to the opening demo; a binding left in place made the next draw
// read the program's stages from the reused memory. In submission order (the replay worker's job queue), so lists submitted before the finalize still draw with it
static int prog_unbind(vka_dstate *d, const prog_t *p) {
    int n = 0;
    if (d->cprog == p) d->cprog = NULL, n++;
    for (int st = 0; st < VKA_NSTAGE; st++) if (d->bst[st] == p) d->bst[st] = NULL, n++;
    if (n) d->bind_gen++;
    return n;
}
void vka_rp_prog_forget(const prog_t *p) {
    int active = prog_unbind(&S.d, p) > 0, inactive = 0;
    for (int i = 0; i < g_nqs; i++) if (g_qs[i].serial != S.serial && prog_unbind(&g_qs[i].d, p)) inactive++;
    if (active || inactive) { static unsigned n; if (!n++ || !(n & (n - 1))) VLOGQ(shader, "finalized program %p dropped from queue bindings (active queue %d, inactive queues %d; %u times so far)", (const void *)p, active, inactive, n); }
}

static void post(pop o) {
    if (g_npost == g_postcap) { g_postcap = g_postcap ? g_postcap * 2 : 64; g_post = realloc(g_post, (size_t)g_postcap * sizeof *g_post); }
    g_post[g_npost++] = o;
}

// ---------- Transform feedback counters (NVN_COUNTER_TYPE_PRIMITIVES_GENERATED and TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN) ----------
// Cumulative like samples passed. Each captured draw leaves its vertex counts from before and after it (vka_tf_count), which post_run adds in submission order.
// Counting starts with the game's first reset or report of either. Primitives of draws outside transform feedback are not counted as generated: a game compares the
// two to see whether its buffers were large enough
static int g_tfc_on; static uint64_t g_tfc[2]; static pthread_mutex_t g_tfc_mu = PTHREAD_MUTEX_INITIALIZER;   // generated, written
static int tfc_type(uint64_t t) { return t == NVN_COUNTER_TYPE_PRIMITIVES_GENERATED || t == NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN; }
int vka_tf_counting(void) { return g_tfc_on; }
void vka_tf_counted(const uint32_t *words, uint32_t primitive, uint32_t generated) { post((pop){8, primitive, generated, 0, (uint64_t)(uintptr_t)words}); }
static void tfc_done(const pop *o) {   // mode 0: a reset of o->type
    pthread_mutex_lock(&g_tfc_mu);
    if (!o->mode) g_tfc[o->type == NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN] = 0;
    else {
        const uint32_t *w = (const uint32_t *)(uintptr_t)o->addr; uint32_t written = (w[8] - w[0]) / o->mode;
        g_tfc[0] += o->v == UINT32_MAX ? written : o->v; g_tfc[1] += written;
    }
    pthread_mutex_unlock(&g_tfc_mu);
}
static uint64_t tfc_read(uint64_t t) {
    pthread_mutex_lock(&g_tfc_mu); uint64_t v = tfc_type(t) ? g_tfc[t == NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN] : 0; pthread_mutex_unlock(&g_tfc_mu);
    return v;
}

// ---------- Occlusion queries (NVN_COUNTER_TYPE_SAMPLES_PASSED) ----------
// NVN's samples-passed counter is cumulative: ResetCounter(SAMPLES_PASSED) zeroes it, every draw after it adds the samples that pass the depth and stencil tests, and
// ReportCounter(SAMPLES_PASSED) writes the count at that point ({count, ticks}) once the GPU gets there; two reports with no reset between keep counting (the second holds the
// first's samples too). Clears add nothing. nvn_mtl.m counts them through visibility result buffers. On Vulkan a query cannot outlive its render pass, so after a reset the
// first draw of a pass begins an occlusion query (PRECISE when the device has occlusionQueryPrecise, which vka_dev.c enables with its other features), recorded through the
// encoder in order with the draws; it ends at the pass end (vka_rp_end), before a clear inside the pass, at a report and at a reset. The queries since the last report (or
// reset) are the next report's segment, handed to the completion thread with that report's fence: post_run adds their results to the running count (from 0 after a reset),
// writes it into guest memory with the completion time, and gives the queries back to the ring (vkResetQueryPool: hostQueryReset, a Vulkan 1.2 feature vka_dev.c enables).
// Nothing waits for the GPU: a result not available after its fence counts 1 sample, and so does a draw made while counting that got no query (the ring was full) or that
// the replay skipped (no pipeline, no shader, DrawTexture, a GPU hang): what is not known reads as visible. A draw skipped by a render condition counts nothing, as on the
// GPU. The queries are a ring of OQ_N by sequence number: the replay thread takes them in order and the completion thread gives them back in the same order. One count serves
// every queue, as on Metal. Until 2026-11-08 every samples-passed report wrote a constant 1; DM_VK_OCCLUSION=0 (read once, at the first samples-passed reset or report)
// still does. The GPU's counter runs from the queue's creation, so a game that never resets it reads the end report less the begin report: with no reset before it, the first
// report starts the count and writes 0 (it wrote the constant 1 until 2026-12-24, as did every later one: each difference read 0 and hid what was visible). After Swap2-Native's design and code (vka_oq_*, compile-checked there only; see the file header).
// Costs: a query pool of OQ_N (a few hundred KB of driver memory), 16 more bytes per posted report, one vkGetQueryPoolResults per counted report on the completion thread.
// The replay statistics (DM_VK_STATS) print "occlusion queries per frame: ..."
// A failed query may leave its output undefined. Publish device loss before any
// later report, slot reuse or calibration poll can start another driver query.
static VkResult replay_query(PFN_vkGetQueryPoolResults get, VkQueryPool pool, uint32_t first, uint32_t count,
                             size_t size, void *out, VkDeviceSize stride, VkQueryResultFlags flags) {
    if (vka_hung()) return VK_ERROR_DEVICE_LOST;
    VkResult r = get(V.dev, pool, first, count, size, out, stride, flags);
    if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("a replay query read");
    return r;
}
enum { OQ_N = 16384, OQ_RB = 256 };   // queries in the ring; results read at a time
static struct { VkQueryPool pool; int precise; PFN_vkResetQueryPool hreset; PFN_vkGetQueryPoolResults get; } OQ;
static int g_oq = -1;                           // 1 counted; 0 the constant 1 (DM_VK_OCCLUSION=0, no device, no host query reset or no pool); -1 not decided yet
static int g_oq_count, g_oq_fresh, g_oq_open;   // a samples-passed reset or a first report came (draws count); a reset since the last report (its count starts from 0); a query is active in the open pass
static uint32_t g_oq_lost;                      // draws of the segment that count 1 sample each (no query, or skipped by the replay)
static uint64_t g_oq_head, g_oq_seg0;           // the next query's sequence number; the segment's first
static _Atomic uint64_t g_oq_ready;             // queries below it are reset and may begin (the completion thread moves it on)
static uint64_t g_oq_acc; static pthread_mutex_t g_oq_mu = PTHREAD_MUTEX_INITIALIZER;   // the running count (post_run; vka_fence_cpu may run a submission's effects on another thread)
static uint64_t g_oqs_reset, g_oqs_rep, g_oqs_const, g_oqs_q, g_oqs_full, g_oqs_skip, g_oqs_fly; static _Atomic uint64_t g_oqs_unav, g_oqs_zero;   // statistics (oq_stats)
static int oq_on(void) {
    if (vka_hung()) return 0;
    if (g_oq >= 0) return g_oq;
    g_oq = 0;
    // Turnip on an Adreno 8xx refuses DM_VK_OCCLUSION=0: issue 28 lost the device 16 to 18 s into Ocarina of Time, 4 of 4 runs on an 830 with AK Turnip 1.20 GS Rutabaga (cause not found). DM_VK_OCCLUSION_FORCE=1 tests the override on a driver where the hang may not happen (Armada OS Mesa 26.3.1 Turnip on an 830 ran 35,101 frames without a loss; docs/reference/rendering.md)
    if (!VKA_ENV("DM_VK_OCCLUSION", 1) && !VKA_ENV("DM_VK_OCCLUSION_FORCE", 0) && vka_ok() && V.driver_id == VK_DRIVER_ID_MESA_TURNIP && (V.props.deviceID >> 24 == 0x44 || V.props.deviceID >> 24 == 8))
        VLOG("occlusion queries: DM_VK_OCCLUSION=0 not taken on Turnip with an Adreno 8xx (its GPU hangs without them; DM_VK_OCCLUSION_FORCE=1 to test): counted");
    else if (!VKA_ENV("DM_VK_OCCLUSION", 1)) { VLOG("occlusion queries: off (DM_VK_OCCLUSION=0): every samples-passed report writes 1"); return 0; }
    if (!vka_ok()) { VRED("occlusion queries: no device: every samples-passed report writes 1"); return 0; }
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
    vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);   // (the device was made with every feature it has: vka_dev.c)
    OQ.hreset = (PFN_vkResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkResetQueryPool"); OQ.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    if (!f12.hostQueryReset || !OQ.hreset) { VRED("occlusion queries: the device has no host query reset: every samples-passed report writes 1"); return 0; }
    OQ.precise = f2.features.occlusionQueryPrecise != 0;
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = OQ_N};
    VkResult r = create && vk.vkCmdBeginQuery && vk.vkCmdEndQuery && OQ.get ? create(V.dev, &ci, NULL, &OQ.pool) : VK_ERROR_FEATURE_NOT_PRESENT;
    if (r) { OQ.pool = VK_NULL_HANDLE; VRED("occlusion queries: no query pool (%d): every samples-passed report writes 1", r); return 0; }
    OQ.hreset(V.dev, OQ.pool, 0, OQ_N); atomic_store(&g_oq_ready, OQ_N);
    VLOGQ(draw, "occlusion queries: counted on the GPU (%s; a ring of %d; DM_VK_OCCLUSION=0: the constant 1)", OQ.precise ? "precise counts" : "not precise: a nonzero count for any sample", OQ_N);
    return g_oq = 1;
}
static void oq_rec(uint32_t q, uint32_t end) {
    if (end) vk.vkCmdEndQuery(g_cb, OQ.pool, q);
    else vk.vkCmdBeginQuery(g_cb, OQ.pool, q, OQ.precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
}
static void oq_close(void) { if (g_oq_open) { g_oq_open = 0; oq_rec((uint32_t)((g_oq_head - 1) % OQ_N), 1); vka_draw_run_break(); } }   // (an instanced run is not extended past the query)
int vka_oq_counting(void) { return g_oq_count; }
static void ps_close(void);   // (Pipeline statistics)
static void ps_draw(void);
void vka_oq_pass_end(void) { oq_close(); ps_close(); }   // vka_draw.c: the pass ends, or a clear is recorded inside it
void vka_oq_draw(void) {   // vka_draw.c: a draw about to be recorded in the open pass; while counting, the pass's first draw (or the first after a report or a clear) begins a query
    ps_draw();
    if (!g_oq_count || g_oq_open || !g_cb) return;
    uint64_t ready = atomic_load_explicit(&g_oq_ready, memory_order_acquire);
    if (g_oq_head >= ready) { g_oq_lost++; g_oqs_full++; return; }   // the ring is full: this draw counts 1
    if (g_oq_head + 1 - (ready - OQ_N) > g_oqs_fly) g_oqs_fly = g_oq_head + 1 - (ready - OQ_N);
    oq_rec((uint32_t)(g_oq_head % OQ_N), 0); g_oq_head++; g_oq_open = 1; g_oqs_q++;
}
static void oq_reset(void) {   // OP_RESET_COUNTER(SAMPLES_PASSED)
    g_oqs_reset++;
    if (!oq_on()) return;
    oq_close(); vka_draw_run_break();
    if (g_oq_head > g_oq_seg0 && g_cb) post((pop){6, 0, 0, 0, 0, g_oq_seg0, g_oq_head});   // the queries since the last report: no report reads them (after a hang they are not given back)
    g_oq_seg0 = g_oq_head; g_oq_count = 1; g_oq_fresh = 1; g_oq_lost = 0;
}
typedef struct { uint64_t q0, q1; uint32_t lost, fresh; } oq_seg;   // a counted report's segment (Render conditions on the GPU)
static int oq_report(uint64_t ad, uint32_t t, oq_seg *sg) {   // OP_REPORT_COUNTER(SAMPLES_PASSED): 1 = counted (its segment goes to the completion thread, *sg), 0 = the constant 1
    g_oqs_rep++;
    if (!oq_on()) { g_oqs_const++; return 0; }
    // No command buffer (a GPU hang: its effects run at once on the CPU, vka_fence_cpu): the constant 1, not an empty segment's 0; the segment stays open for the next counted report
    if (!g_cb) { g_oqs_const++; return 0; }
    if (!g_oq_count) {   // no reset before it: this report writes 0, the base of later differences (no query is open yet)
        VLOGQ(draw, "occlusion queries: a samples-passed report came with no reset before it: counted from here");
        g_oq_seg0 = g_oq_head; g_oq_count = 1; g_oq_fresh = 1; g_oq_lost = 0;
    }
    // On Qualcomm 891.14, closing the depth pass after a counted query keeps Ocarina of Time's cave geometry stable.
    // Store and reload the attachments through vka_rp_end. The reported count and its completion fence still use the regular query path.
    int split = g_oq_open && vka_rp_depth(NULL, NULL) &&
                VKA_ENV("DM_VK_OQ_SPLIT_PASS", DM_GAME_OCCLUSION_SPLIT_PASS && V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY);
    oq_close(); vka_draw_run_break();   // (draws after it begin a new query; an instanced run is not extended across the report, even with no query open)
    post((pop){5, (uint32_t)g_oq_fresh, g_oq_lost, t, ad, g_oq_seg0, g_oq_head});
    *sg = (oq_seg){g_oq_seg0, g_oq_head, g_oq_lost, (uint32_t)g_oq_fresh};
    g_oq_seg0 = g_oq_head; g_oq_fresh = 0; g_oq_lost = 0;
    if (split) vka_rp_end();
    return 1;
}
static void oq_lost(uint64_t skipped0) {   // after a draw while counting: one the replay skipped counts 1
    if (!g_oq_count) return;
    uint64_t sk = 0; vka_draw_stats(NULL, &sk, NULL, NULL);
    if (sk > skipped0) { g_oq_lost++; g_oqs_skip++; }
}
static void oq_done(const pop *o, uint64_t ticks) {   // post_run, after the fence of the submission that recorded o
    pthread_mutex_lock(&g_oq_mu);
    if (o->kind == 5) {
        uint64_t sum = o->v, r[2 * OQ_RB];   // (the draws that count 1)
        for (uint64_t q = o->q0; q < o->q1;) {
            if (vka_hung()) { sum += o->q1 - q; break; }   // one visible sample per unavailable query
            uint32_t s = (uint32_t)(q % OQ_N), k = (uint32_t)(o->q1 - q < OQ_N - s ? o->q1 - q : OQ_N - s); if (k > OQ_RB) k = OQ_RB;
            memset(r, 0, 16 * (size_t)k);
            VkResult e = replay_query(OQ.get, OQ.pool, s, k, 16 * (size_t)k, r, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);   // (no wait: VK_NOT_READY leaves the unavailable ones 0)
            for (uint32_t i = 0; i < k; i++) if (e < 0 || !r[2 * i + 1]) { sum++; atomic_fetch_add_explicit(&g_oqs_unav, 1, memory_order_relaxed); } else sum += r[2 * i];
            q += k;
        }
        if (o->mode) g_oq_acc = 0;
        g_oq_acc += sum;
        if (!g_oq_acc) atomic_fetch_add_explicit(&g_oqs_zero, 1, memory_order_relaxed);
        // DM_VK_OQ_MIN1=1 (diagnostic, live): a counted report of 0 samples writes 1, so nothing is hidden by occlusion while reports keep their timing
        uint64_t rec[2] = {!g_oq_acc && VKA_ENV("DM_VK_OQ_MIN1", 0) ? 1 : g_oq_acc, ticks}; memcpy((void *)(uintptr_t)o->addr, rec, sizeof rec);
    }
    if (o->q1 > o->q0 && !vka_hung()) {   // given back, in order
        for (uint64_t q = o->q0; q < o->q1 && !vka_hung();) { uint32_t s = (uint32_t)(q % OQ_N), k = (uint32_t)(o->q1 - q < OQ_N - s ? o->q1 - q : OQ_N - s); OQ.hreset(V.dev, OQ.pool, s, k); q += k; }
        atomic_store_explicit(&g_oq_ready, o->q1 + OQ_N, memory_order_release);
    }
    pthread_mutex_unlock(&g_oq_mu);
}
static void oq_stats(char *b, size_t n, double frames) {   // every 300 frames with the replay statistics (no line while the game resets and reports none)
    static uint64_t r0, p0, c0, q0, f0, s0, u0, z0;
    uint64_t un = atomic_load(&g_oqs_unav), ze = atomic_load(&g_oqs_zero);
    b[0] = 0;
    if (frames > 0 && (g_oqs_reset != r0 || g_oqs_rep != p0)) {
        if (g_oq != 1) snprintf(b, n, "occlusion queries per frame (not counted: %s): %.1f samples-passed resets, %.1f reports, each written 1", g_oq < 0 ? "not decided yet" : "DM_VK_OCCLUSION=0 or no query pool",
                                (g_oqs_reset - r0) / frames, (g_oqs_rep - p0) / frames);
        else snprintf(b, n, "occlusion queries per frame (counted, %s): %.1f samples-passed resets, %.1f reports (%.1f written 1: without the GPU; %.1f counted read 0 samples), "
                      "%.1f queries begun, %.1f draws counted 1 without a query (%.1f with the ring full, %.1f skipped by the replay), %.1f results not available after their fence (counted 1); "
                      "queries in flight up to %llu of %d",
                      OQ.precise ? "precise" : "not precise", (g_oqs_reset - r0) / frames, (g_oqs_rep - p0) / frames, (g_oqs_const - c0) / frames, (ze - z0) / frames, (g_oqs_q - q0) / frames,
                      (g_oqs_full - f0 + g_oqs_skip - s0) / frames, (g_oqs_full - f0) / frames, (g_oqs_skip - s0) / frames, (un - u0) / frames, (unsigned long long)g_oqs_fly, OQ_N);
    }
    static uint64_t dd0; uint64_t dd = vka_dead_draws(); size_t at = strlen(b);
    if (frames > 0 && dd != dd0 && at < n) snprintf(b + at, n - at, "%s%.1f draws a frame that change nothing not drawn", at ? "; " : "", (dd - dd0) / frames);
    dd0 = dd;
    r0 = g_oqs_reset; p0 = g_oqs_rep; c0 = g_oqs_const; q0 = g_oqs_q; f0 = g_oqs_full; s0 = g_oqs_skip; u0 = un; z0 = ze; g_oqs_fly = 0;
}
// ---------- Pipeline statistics (NVN counter types 2 to 8 and 10 to 12), DM_VK_COUNT_STATS=1 ----------
// Off: Turnip waits for the GPU and copies the counters at each query's start and end, in every tile, and PRAGMATA reports these once a frame over all its passes.
// A query covers one pass's draws, as the occlusion queries do; a report or a reset ends it. The completion thread adds the results up in order: a counter is the sum less the sum
// at its reset. Counted is what the host draws: a mesh draw's or an expanded draw's numbers are its replacement's. Type 9 (primitives a tessellation evaluation shader makes) has
// no Vulkan counterpart and reads 0
enum { PS_N = 4096, PS_VALUES = 10 };
static struct { VkQueryPool pool; PFN_vkResetQueryPool hreset; PFN_vkGetQueryPoolResults get; VkQueryPipelineStatisticFlags have; } PS;
static int g_ps = -1, g_ps_count, g_ps_open;   // -1: not decided yet; a report or reset came; a query is active in the open pass
static uint64_t g_ps_head, g_ps_seg0; static _Atomic uint64_t g_ps_ready;   // as the occlusion queries' ring
static uint64_t g_ps_sum[PS_VALUES], g_ps_base[PS_VALUES]; static pthread_mutex_t g_ps_mu = PTHREAD_MUTEX_INITIALIZER;
static int ps_value(uint64_t t) {   // the bit of VkQueryPipelineStatisticFlagBits that counts an NVN type, -1: none
    static const int8_t bit[13] = {-1, -1, 0, 1, 2, 8, 9, 3, 7, -1, 4, 5, 6};
    return t < 13 ? bit[t] : -1;
}
static int ps_on(void) {
    if (g_ps >= 0) return g_ps && !vka_hung();
    g_ps = 0; if (!VKA_ENV("DM_VK_COUNT_STATS", 0) || !vka_ok()) return 0;
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES}; VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
    vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);
    PS.hreset = (PFN_vkResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkResetQueryPool"); PS.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    PS.have = 0xe7 | (f2.features.geometryShader ? 0x18 : 0) | (f2.features.tessellationShader ? 0x300 : 0);
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = PS_N, .pipelineStatistics = PS.have};
    if (!f2.features.pipelineStatisticsQuery || !f12.hostQueryReset || !PS.hreset || !PS.get || !create || create(V.dev, &ci, NULL, &PS.pool)) { VRED("pipeline statistics: not on this driver: their counters read 0"); return 0; }
    PS.hreset(V.dev, PS.pool, 0, PS_N); atomic_store(&g_ps_ready, PS_N); VLOG("pipeline statistics: counted on the GPU (DM_VK_COUNT_STATS=0: not)");
    return g_ps = 1;
}
static void ps_close(void) { if (g_ps_open) { g_ps_open = 0; vk.vkCmdEndQuery(g_cb, PS.pool, (uint32_t)((g_ps_head - 1) % PS_N)); vka_draw_run_break(); } }
static void ps_draw(void) {
    if (!g_ps_count || g_ps_open || !g_cb) return;
    if (g_ps_head >= atomic_load_explicit(&g_ps_ready, memory_order_acquire)) { VRED_ONCE("pipeline statistics: %d queries in flight, some draws are not counted", PS_N); return; }
    vk.vkCmdBeginQuery(g_cb, PS.pool, (uint32_t)(g_ps_head++ % PS_N), 0); g_ps_open = 1;
}
static int ps_mark(uint64_t t, uint64_t ad) {   // a report (ad: where to) or a reset (0) of a counter: 1 when it is counted
    if (ps_value(t) < 0 || !ps_on() || !(PS.have >> ps_value(t) & 1) || !g_cb) return 0;
    ps_close(); vka_draw_run_break(); g_ps_count = 1;
    post((pop){9, 0, 0, (uint32_t)t, ad, g_ps_seg0, g_ps_head}); g_ps_seg0 = g_ps_head;
    return 1;
}
static void ps_done(const pop *o, uint64_t ticks) {   // post_run, after the fence of the submission that recorded o
    pthread_mutex_lock(&g_ps_mu);
    for (uint64_t q = o->q0; q < o->q1 && !vka_hung(); q++) {
        uint32_t s = (uint32_t)(q % PS_N); uint64_t r[PS_VALUES + 1] = {0};
        if (replay_query(PS.get, PS.pool, s, 1, sizeof r, r, sizeof r, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) >= 0) for (int b = 0, k = 0; b < PS_VALUES; b++) if (PS.have >> b & 1) g_ps_sum[b] += r[k++];
        if (!vka_hung()) PS.hreset(V.dev, PS.pool, s, 1);
    }
    if (o->q1 > o->q0) atomic_store_explicit(&g_ps_ready, o->q1 + PS_N, memory_order_release);
    int v = ps_value(o->type);
    if (!o->addr) g_ps_base[v] = g_ps_sum[v];
    else { uint64_t rec[2] = {g_ps_sum[v] - g_ps_base[v], ticks}; memcpy((void *)(uintptr_t)o->addr, rec, sizeof rec); }
    pthread_mutex_unlock(&g_ps_mu);
}
// ---------- Render conditions on the GPU (DM_VK_RC_GPU, live; on with Turnip, off with other drivers) ----------
// Games cull with NVN render conditions on their own occlusion reports: Ocarina of Time draws each object under a condition on the count its draw reported a frame
// earlier (record addr against addr + 16, which no report writes: "draw if not equal" = draw if it was seen), then resets, draws and reports again. A report reaches
// memory only when its submission completes, and the GPU finishes about two frames after the replay records, so at record time every such condition was unknown and
// drawn (Render conditions, above): the culling never took effect (~900 conditions and ~1,060 draws a frame at Castle Town's gate, two thirds of whose reports read 0).
// The console decides them on the GPU, and so does this: each submission's occlusion query results are copied, at its commit with the passes ended, into a predicate
// buffer at the query's ring slot (vkCmdCopyQueryPoolResults with WAIT; a contiguous run of queries is one copy, two when the ring wraps; the next submission's leading
// full barrier orders it before the conditional-rendering read, so no barrier of its own). A condition on a counted report still in flight whose comparison is a zero /
// nonzero test of one query's result (vka_rcgpu.h rcg_decide: a fresh count, one query, compared with its draws counted 1 without a query) becomes a predicate on that slot:
// VK_EXT_conditional_rendering, begun inside the pass at the block's first draw (vka_rcg_draw), ended at the pass end (vka_rcg_pass_end) and at the block's end, begun again
// at the next draw after any pass restart (pass keep / restart, part splits, mesh batches), so it is never active outside a pass: the mesh emulation's dispatches, copies
// and clears are never predicated. Only blocks of draws (and state, reports, resets, barriers) go to the GPU, ahead-checked to the next condition (rc_block_ok); anything
// else keeps the old rule. Reports and resets are not predicated (NVN does not condition them either), so the results still reach memory through oq_done as before.
// DM_VK_RC_GPU=0: the old rule exactly (no copies, nothing predicated)
static struct { int tried; VkBuffer buf; VkDeviceMemory mem; volatile uint32_t *map; PFN_vkCmdBeginConditionalRenderingEXT begin; PFN_vkCmdEndConditionalRenderingEXT end; PFN_vkCmdCopyQueryPoolResults copy; } G;
enum { RC_DIRECT = 1, RC_MESH = 2, RC_PRED = 4 };
static unsigned g_rc_paths;   // local to the replay worker, reset for each commit
static uint64_t g_sub_queries0;
static int g_rcg_on;   // conditional rendering is active in the open pass
static uint64_t g_rcg_lo, g_rcg_copied;   // queries whose results are copied into the predicate buffer: lo .. copied (sequence numbers; copied: recorded)
static uint64_t g_rcs_n[RCG_N], g_rcs_d[RCG_N], g_rcs_fb[RCGF_N], g_rcs_gread, g_rcs_gunread, g_rcs_gskip, g_rcs_gskipd, g_rcs_copies;   // statistics (rc_stats)
enum { RCG_RING = 8192 };   // GPU-predicated blocks whose results are read back for the statistics
typedef struct { uint64_t sub, q; uint32_t draws, inv; } rcg_ent; static rcg_ent g_rcgr[RCG_RING]; static uint64_t g_rcgr_h, g_rcgr_t; static int64_t g_rcg_cur = -1;
static int rcg_init(void) {   // the predicate buffer (one 32-bit result per query of the ring), once: 0 = no GPU path on this device
    if (G.tried) return G.buf != VK_NULL_HANDLE;
    G.tried = 1;
    if (!V.cond_render || g_oq != 1) { VLOGQ(draw, "render conditions on the GPU: off (%s): conditions on occlusion reports in flight draw", !V.cond_render ? "the device has no VK_EXT_conditional_rendering" : "occlusion queries not counted"); return 0; }
    G.begin = (PFN_vkCmdBeginConditionalRenderingEXT)vk.vkGetDeviceProcAddr(V.dev, "vkCmdBeginConditionalRenderingEXT"); G.end = (PFN_vkCmdEndConditionalRenderingEXT)vk.vkGetDeviceProcAddr(V.dev, "vkCmdEndConditionalRenderingEXT");
    G.copy = (PFN_vkCmdCopyQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkCmdCopyQueryPoolResults");
    V.query_draw_count = V.query_draw_count && vk.vkCmdDrawIndexedIndirectCount && vk.vkCmdDrawIndirectCount;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4ull * OQ_N, .usage = VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (V.query_draw_count) bi.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (!G.begin || !G.end || !G.copy || vk.vkCreateBuffer(V.dev, &bi, NULL, &G.buf)) { G.buf = VK_NULL_HANDLE; VRED("render conditions on the GPU: no predicate buffer: conditions on occlusion reports in flight draw"); return 0; }
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, G.buf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0); int host = t != UINT32_MAX;   // (host-visible: the statistics read what the GPU decided)
    if (!host) t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    void *m = NULL;
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &G.mem) || vk.vkBindBufferMemory(V.dev, G.buf, G.mem, 0) || (host && vk.vkMapMemory(V.dev, G.mem, 0, VK_WHOLE_SIZE, 0, &m))) {
        if (G.mem) vk.vkFreeMemory(V.dev, G.mem, NULL);
        vk.vkDestroyBuffer(V.dev, G.buf, NULL); G.buf = VK_NULL_HANDLE; G.mem = VK_NULL_HANDLE;
        VRED("render conditions on the GPU: no memory for the predicate buffer: conditions on occlusion reports in flight draw"); return 0;
    }
    G.map = m; g_rcg_lo = g_rcg_copied = g_oq_head;
    VLOGQ(draw, "render conditions on the GPU: on (VK_EXT_conditional_rendering; a predicate buffer of %d query results%s; DM_VK_RC_GPU=0: the CPU rule)", OQ_N, host ? "" : ", not host-visible: the GPU's skips are not counted");
    return 1;
}
typedef struct { VkCommandBuffer cb; uint32_t begin, slot, inv; } rcg_arg;
static void rcg_cmd(const void *a) {
    rcg_arg w; memcpy(&w, a, sizeof w);
    if (vka_hung()) return;
    if (!w.begin) { G.end(w.cb); return; }
    VkConditionalRenderingBeginInfoEXT bi = {VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT, .buffer = G.buf, .offset = 4ull * w.slot, .flags = w.inv ? VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT : 0};
    G.begin(w.cb, &bi);
}
static void rcg_rec(uint32_t begin) { rcg_arg w = {g_cb, begin, S.rc_slot, S.rc_inv}; if (!vka_enc_call(rcg_cmd, &w, sizeof w)) rcg_cmd(&w); }   // in order with the encoder's calls
// With deferred query waits, keep the global draw predicate out of the sample-event stream.
// The submission barrier already covers indirect reads of the copied 32-bit result.
// A direct draw needs one scratch record. A mesh batch already has its arguments.
vka_span vka_rcg_draw(int single, vka_span *args) {
    if (S.rc_gpu && g_cb && vka_rp_is_open()) {
        if (rcg_use_count(V.query_draw_count, single, S.rc_inv) &&
            (!args || vka_scratch(sizeof(VkDrawIndexedIndirectCommand), 4, args))) {
            vka_rcg_pass_end();   // the preceding draw in this block may have required a global predicate
            g_rc_paths |= args ? RC_DIRECT : RC_MESH;
            return (vka_span){.buf = G.buf, .off = 4ull * S.rc_slot};
        }
        if (!g_rcg_on) { rcg_rec(1); g_rcg_on = 1; g_rc_paths |= RC_PRED; }
    }
    return (vka_span){0};
}
void vka_rcg_pass_end(void) { if (g_rcg_on) { g_rcg_on = 0; if (g_cb) rcg_rec(0); } }    // vka_draw.c: the pass ends (conditional rendering begun in it ends in it)
static void rcg_block_end(void) { vka_rcg_pass_end(); if (S.rc_gpu) { S.rc_gpu = 0; vka_draw_run_break(); } g_rcg_cur = -1; }   // (an instanced run joins no draw across the block's edge)
// 32-bit results (the predicate is 32 bits): Vulkan wraps or saturates a larger count, so only a query of exactly a multiple of 2^32 samples could read 0
typedef struct { VkCommandBuffer cb; uint32_t first, n; } rcg_cp;
static void rcg_copy_cmd(const void *a) { rcg_cp w; memcpy(&w, a, sizeof w); if (!vka_hung()) G.copy(w.cb, OQ.pool, w.first, w.n, G.buf, 4ull * w.first, 4, VK_QUERY_RESULT_WAIT_BIT); }
static int rcg_flush(void) {   // sub_commit, outside any pass: the queries this submission began (each ended in its pass), copied to their slots; 1 = copied
    if (!g_cb || vka_hung() || g_oq != 1 || g_oq_head == g_rcg_copied || !rcg_init()) return 0;
    if (!VKA_ENV("DM_VK_RC_GPU", V.driver_id == VK_DRIVER_ID_MESA_TURNIP)) { g_rcg_lo = g_rcg_copied = g_oq_head; return 0; }   // (none copied: no condition may use them)
    for (uint64_t s = g_rcg_copied; s < g_oq_head;) {
        uint32_t i = (uint32_t)(s % OQ_N), k = (uint32_t)(g_oq_head - s < OQ_N - i ? g_oq_head - s : OQ_N - i);
        rcg_cp w = {g_cb, i, k}; if (!vka_enc_call(rcg_copy_cmd, &w, sizeof w)) rcg_copy_cmd(&w);
        s += k; g_rcs_copies++;
    }
    g_rcg_copied = g_oq_head;
    return 1;
}
// vka_rp_end: a game may ask what is visible and use the answer in one submission (Pokémon Legends: Z-A, 300 to 500 draws a frame), so each pass's results are copied when
// it has ended, not only at the commit. Nothing is recorded for a pass without queries
int vka_rcg_results(void) { return VKA_ENV("DM_VK_RC_GPU", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) ? rcg_flush() : 0; }
static void rcg_resolve(void) {   // sub_begin: the predicated blocks of finished submissions, from the predicate buffer (what the GPU decided)
    while (g_rcgr_t < g_rcgr_h) {
        const rcg_ent *r = &g_rcgr[g_rcgr_t % RCG_RING];
        if (!rc_sub_done(r->sub)) break;
        if (G.map && rcg_slot_ok(r->q, g_rcg_lo, g_rcg_copied, g_oq_head, OQ_N)) { uint32_t v = G.map[r->q % OQ_N]; g_rcs_gread++; if (r->inv ? v != 0 : v == 0) { g_rcs_gskip++; g_rcs_gskipd += r->draws; } }
        else g_rcs_gunread++;
        g_rcgr_t++;
    }
}
static void rc_stats(char *b, size_t n, double frames) {   // every 300 frames with the replay statistics, while the game sets counter conditions; the wording stays (A/B comparisons grep it)
    static uint64_t n0[RCG_N], d0[RCG_N], f0[RCGF_N], r0, u0, s0, sd0, c0;
    uint64_t all = 0; for (int i = 0; i < RCG_N; i++) all += g_rcs_n[i] - n0[i];
    b[0] = 0;
    #define RCD(a, z) (((a) - (z)) / frames)
    if (frames > 0 && all)
        snprintf(b, n, "render conditions: per frame %.1f decided by the CPU (%.1f drawn, %.1f skipped; draws under them %.1f / %.1f), %.1f unknown and drawn (%.1f draws), %.1f on the GPU (%.1f draws); "
                 "unknown by reason: switch off %.1f, no GPU path %.1f, constant %.1f, both in flight %.1f, chained count %.1f, count compare %.1f, several queries %.1f, not ordered %.1f, block %.1f, untracked %.1f; "
                 "GPU results read %.1f blocks (%.1f not read): %.1f skipped on the GPU (%.1f draws); %.1f result copies",
                 RCD(g_rcs_n[RCG_CPU_DRAW] + g_rcs_n[RCG_CPU_SKIP], n0[RCG_CPU_DRAW] + n0[RCG_CPU_SKIP]), RCD(g_rcs_n[RCG_CPU_DRAW], n0[RCG_CPU_DRAW]), RCD(g_rcs_n[RCG_CPU_SKIP], n0[RCG_CPU_SKIP]),
                 RCD(g_rcs_d[RCG_CPU_DRAW], d0[RCG_CPU_DRAW]), RCD(g_rcs_d[RCG_CPU_SKIP], d0[RCG_CPU_SKIP]), RCD(g_rcs_n[RCG_UNKNOWN], n0[RCG_UNKNOWN]), RCD(g_rcs_d[RCG_UNKNOWN], d0[RCG_UNKNOWN]),
                 RCD(g_rcs_n[RCG_GPU], n0[RCG_GPU]), RCD(g_rcs_d[RCG_GPU], d0[RCG_GPU]), RCD(g_rcs_fb[RCGF_OFF], f0[RCGF_OFF]), RCD(g_rcs_fb[RCGF_NOFEAT], f0[RCGF_NOFEAT]), RCD(g_rcs_fb[RCGF_CONST], f0[RCGF_CONST]),
                 RCD(g_rcs_fb[RCGF_BOTH], f0[RCGF_BOTH]), RCD(g_rcs_fb[RCGF_CHAIN], f0[RCGF_CHAIN]), RCD(g_rcs_fb[RCGF_COUNT], f0[RCGF_COUNT]), RCD(g_rcs_fb[RCGF_SPLIT], f0[RCGF_SPLIT]),
                 RCD(g_rcs_fb[RCGF_ORDER], f0[RCGF_ORDER]), RCD(g_rcs_fb[RCGF_BLOCK], f0[RCGF_BLOCK]), RCD(g_rcs_fb[RCGF_UNTRACKED], f0[RCGF_UNTRACKED]),
                 RCD(g_rcs_gread, r0), RCD(g_rcs_gunread, u0), RCD(g_rcs_gskip, s0), RCD(g_rcs_gskipd, sd0), RCD(g_rcs_copies, c0));
    #undef RCD
    memcpy(n0, g_rcs_n, sizeof n0); memcpy(d0, g_rcs_d, sizeof d0); memcpy(f0, g_rcs_fb, sizeof f0); r0 = g_rcs_gread; u0 = g_rcs_gunread; s0 = g_rcs_gskip; sd0 = g_rcs_gskipd; c0 = g_rcs_copies;
}
uint64_t guest_ns(void);
static _Atomic uint64_t g_cal_post[NSLOT];   // when a slot's submission had its completion processed (post_run): the tick's measure and DM_VK_TSCAL (below)
// Counter timestamps by segment (every game, as the console records them; the profile's gpu_timestamps submission turns it off, DM_NVN_GPU_TS=segment / submission wins): a timestamp report also writes a GPU
// timestamp where it is recorded (TOP_OF_PIPE for TIMESTAMP_TOP, else BOTTOM_OF_PIPE), and once the submission is done each report gets the completion time less the GPU time
// from it to the submission's last report, so two reports of one submission bracket the GPU work between them (a game's dynamic resolution and frame pacing read that).
// Without it every report of a submission reads the same time (the completion)
enum { SEGQ = 128 };   // queries per submission slot
// ponytail: one share for every game while its dynamic resolution is held (hle_oe.c dm_auto_hold), and never more than HOLD_MS, so a slow frame of an area load does not count either (30 %
// without a limit let frames above 53 ms through: Ocarina of Time dropped to 569x320 while running through Hyrule Field)
enum { HOLD_PCT = 10, HOLD_MS = 4 };
int vka_scene_plain(void);
__attribute__((weak)) int dm_auto_hold(void) { return 0; }   // hle_oe.c; the weak default is for the replay tools
static VkQueryPool g_sqp; static int g_sq_n, g_sq_base, g_seg = -1;
static PFN_vkGetQueryPoolResults g_sq_get; static double g_sq_ns;
// Segment timestamps are read when a submission's effects run (post_run), which for a report carried to a later signal can be after its slot has been reused and its
// queries reset (a frame has more submissions than NSLOT slots). A slot keeps the results of its last SHN uses (sh_save, at the reuse, once its work is done); a report knows
// its slot's use (pop.q0)
enum { SHN = 4 };
static uint64_t g_sh[NSLOT][SHN][SEGQ]; static _Atomic uint32_t g_sh_use[NSLOT][SHN], g_slot_use[NSLOT]; static int g_slot_nq[NSLOT];
static void sh_save(unsigned slot);
static int seg_mode(const char *env, int profile_submission) { return env && *env ? !strcmp(env, "segment") : !profile_submission; }
// The time (ns) a report gets: its submission's completion less the GPU time from it to the last report. A completion is handled some time after the GPU's end, so the first
// report of the next submission could read earlier than the last of this one, and a game's unsigned difference of the two would be huge: never before floor, the latest given so far
static uint64_t seg_time(uint64_t done, uint64_t back, uint64_t floor) {
    uint64_t t = done > back ? done - back : 0;
    return t > floor ? t : floor;
}
// What a report shows of its real time t: all of it, or, while the game's dynamic resolution is held (or with DM_VK_TS_PCT), only a share of what passed since the first report of its
// game frame, however many submissions and commits the frame has: one cut at a GPU wait lands its first and last report with different commits, each with a real completion time, and
// inside a commit alone nothing is left to shorten. Times never run backwards: a later frame starts later, and the share grows with t.
// ponytail: a game that presents between its first and its last report would show the real time; none is known. A frame over a second starts again, so the clock goes on in a load
static uint64_t report_ns(uint32_t frame, uint64_t t) {
    static struct { uint64_t t; uint32_t frame; } first[8]; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    int pct = VKA_ENV("DM_VK_TS_PCT", 100), held = pct == 100 ? dm_auto_hold() : 0; uint64_t most = UINT64_MAX;
    if (held == 3 || (held && !vka_scene_plain())) { pct = HOLD_PCT; most = HOLD_MS * 1000000ull; }
    if (pct < 0 || pct >= 100) return t;
    pthread_mutex_lock(&mu);
    unsigned k = frame % 8; if (first[k].frame != frame || !first[k].t || t > first[k].t + 1000000000ull) { first[k].frame = frame; first[k].t = t; }
    uint64_t t0 = first[k].t; pthread_mutex_unlock(&mu);
    uint64_t d = t > t0 ? (t - t0) * (uint64_t)pct / 100 : 0;
    return t0 + (d < most ? d : most);
}
static int seg_ts(void) {
    if (g_seg < 0) { g_seg = seg_mode(getenv("DM_NVN_GPU_TS"), DM_GAME_GPU_TS_SUBMISSION);
                     VLOGQ(perf, "counter timestamps: %s (profile key gpu_timestamps; DM_NVN_GPU_TS=segment / submission)", g_seg ? "GPU time of their place in the submission" : "one time for the whole submission"); }
    return g_seg;
}
static uint64_t sh_get(uint32_t qi, uint32_t use, PFN_vkGetQueryPoolResults get) {   // a report's GPU time: the slot's saved results, else its query as long as the slot has not been reused
    unsigned slot = qi / SEGQ, idx = qi % SEGQ; uint64_t t = 0;
    for (int j = 0; j < SHN; j++) if (atomic_load(&g_sh_use[slot][j]) == use) return g_sh[slot][j][idx];
    if (atomic_load(&g_slot_use[slot]) == use && !replay_query(get, g_sqp, qi, 1, 8, &t, 8, VK_QUERY_RESULT_64_BIT)) {
        for (int j = 0; j < SHN; j++) if (atomic_load(&g_sh_use[slot][j]) == use) return g_sh[slot][j][idx];   // (reused meanwhile)
        return t; }
    return 0;
}
// Only generic mode 2. A timestamp is a deferred CPU store, but buffer writes are GPU transfers.
// Reserve one slot per pending timestamp. The slot index in pop.q1 survives copies, including
// commits carried to a later signal. No reference to a movable completion array escapes.
// Never hold this lock across texture tracking, submission, query reads or a fence wait.
typedef struct { uint64_t addr; unsigned mask, next; } rc_store_slot;
static rc_store_slot *g_rc_slots;
static unsigned g_rc_used, g_rc_cap, g_rc_free;
static pthread_mutex_t g_rc_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_rc_live;
// Only the recorder updates these bounds. They can stay wide after a completion.
// Reset under the slot lock when a new timestamp starts an empty set.
static uint64_t g_rc_store_lo, g_rc_store_hi;
// A page hash is a rejection filter only. A collision or large transfer takes the exact path.
// The replay worker records in order, so the latest touching submission covers earlier ones.
static uint64_t g_rc_pages[1024], g_rc_wide;
#ifdef DM_GENERIC_HOST
// Without a readable log, a shader may change either count or the source of a copy,
// even on a page with no transfer. Keep the latest such submission until it completes.
static uint64_t g_rc_unlogged;
void vka_rc_unlogged(void) { g_rc_unlogged = g_n_sub; }
// A deferred report can still change the copy source. Counter records are word aligned.
int vka_counter_source(uint64_t a) {
    if (!vka_addr(a, 1, NULL, NULL, NULL)) return 0;
    for (unsigned j = 0; j < 16; j += 4) {
        const rc_ent *e = rcm_find((a & ~UINT64_C(3)) - j);
        if (e && !rc_sub_done(e->sub)) return 0;
    }
    return 1;
}
#endif
static int rc_touched(uint64_t a) {
    uint64_t sub = g_rc_pages[(a >> 12) & 1023];
    if (sub < g_rc_wide) sub = g_rc_wide;
    return sub && !rc_sub_done(sub);
}
static unsigned rc_reserve(uint64_t addr) {
    pthread_mutex_lock(&g_rc_mu);
    if (!g_rc_free && g_rc_used == g_rc_cap) {
        unsigned cap = g_rc_cap ? g_rc_cap * 2 : 64;
        rc_store_slot *p = cap > g_rc_cap ? realloc(g_rc_slots, cap * sizeof *p) : NULL;
        if (!p) {
            pthread_mutex_unlock(&g_rc_mu);
            VRED_ONCE("render conditions: cannot track a pending timestamp, using the ordinary store");
            return 0;
        }
        g_rc_slots = p; g_rc_cap = cap;
    }
    if (!g_rc_live || addr < g_rc_store_lo) g_rc_store_lo = addr;
    if (!g_rc_live || addr + 16 > g_rc_store_hi) g_rc_store_hi = addr + 16;
    g_rc_live++;
    unsigned id = g_rc_free;
    if (id) g_rc_free = g_rc_slots[id - 1].next;
    else id = ++g_rc_used;
    g_rc_slots[id - 1] = (rc_store_slot){.addr = addr};
    pthread_mutex_unlock(&g_rc_mu);
    return id;
}
void vka_rc_transfer(uint64_t a, uint64_t n) {
    uint64_t first = a >> 12, last = (a + n - 1) >> 12;
    if (last - first >= 32) g_rc_wide = g_n_sub;
    else for (uint64_t page = first; page <= last; page++) g_rc_pages[page & 1023] = g_n_sub;
    if (a >= g_rc_store_hi || a + n <= g_rc_store_lo) return;
    pthread_mutex_lock(&g_rc_mu);
    for (unsigned i = 0, left = g_rc_live; left && i < g_rc_used; i++) {
        rc_store_slot *s = &g_rc_slots[i];
        if (!s->addr) continue;
        left--;
        if (s->addr >= a + n || s->addr + 16 <= a) continue;
        for (unsigned j = 0; j < 16; j++)
            if (s->addr + j - a < n) s->mask |= 1u << j;
    }
    pthread_mutex_unlock(&g_rc_mu);
}
// A later buffer copy can replace just part of a word. Leave its bytes to the GPU.
static inline void rc_store(const pop *op, const uint64_t rec[2]) {
    uint8_t *dst = (uint8_t *)(uintptr_t)op->addr;
    if (DM_GAME_RENDER_COND != 2 || !op->q1) { if (rec) memcpy(dst, rec, 16); return; }
    pthread_mutex_lock(&g_rc_mu);
    rc_store_slot *s = &g_rc_slots[op->q1 - 1];
    if (!rec) { /* an unsignalled commit dropped its effects */ }
    else if (!s->mask) memcpy(dst, rec, 16);
    else for (unsigned j = 0; j < 16; j++)
        if (!(s->mask & (1u << j))) dst[j] = ((const uint8_t *)rec)[j];
    g_rc_live--;
    *s = (rc_store_slot){.next = g_rc_free};
    g_rc_free = (unsigned)op->q1;
    pthread_mutex_unlock(&g_rc_mu);
}
static void unseen_done(const pop *o);
static void post_run(void *ops_, int n) {   // the completion thread, in submission order, before the fence reads as done
    pop *ops = ops_;
    for (int i = 0; i < n; i++) if (ops[i].kind < 1 || ops[i].kind > 12) {   // (diagnostic: an op array that is not one, see vka_dev.c's checks of the post records)
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("completion effects: op %d of %d has kind %d (address %#llx): not an op array (freed or overwritten); its effects are dropped (not freed)",
                                                                   i, n, ops[i].kind, (unsigned long long)ops[i].addr);
        return;
    }
    uint64_t g = guest_ns(); if (!g) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); g = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
    uint64_t ticks = nvn_timestamp_from_ns(g);
    uint64_t gq[SEGQ], tmax = 0; int nq = 0;   // segment timestamps: each report's GPU time, the latest of them
    static _Atomic uint64_t ts_last; uint64_t ts_floor = atomic_load(&ts_last);   // (the completion of the last submission with reports: seg_time)
    for (int i = 0; i < n; i++) if (ops[i].kind == 2) { if (g > ts_floor) atomic_store(&ts_last, g); break; }
    for (int i = 0; i < n && g_sqp; i++) if (ops[i].kind == 2 && ops[i].v) {
        uint64_t t = sh_get(ops[i].v - 1, (uint32_t)ops[i].q0, g_sq_get);
        if (!t) { ops[i].v = 0; continue; }
        if (nq < SEGQ) { gq[nq++] = t; if (t > tmax) tmax = t; } else ops[i].v = 0;
    }
    if (atomic_load_explicit(&g_synclog, memory_order_relaxed) > 0) for (int i = 0; i < n; i++) if (ops[i].kind == 2 && ops[i].type == NVN_COUNTER_TYPE_TIMESTAMP) {
        VLOG("sync done: %d reports written at %.2f ms (the submission's GPU work done)", n, ms_now()); break; }
    // DM_VK_TS_LOG=<submissions>: what the game reads from its timestamp reports: per submission with reports, its completion time (ms on the guest clock, mod 100 s) and each
    // report's type, address and time relative to the completion (negative: earlier), as written into memory below
    static _Atomic int tslog = -1; int tsl = atomic_load(&tslog); if (tsl < 0) { tsl = VKA_ENV("DM_VK_TS_LOG", 0); atomic_store(&tslog, tsl); }
    if (tsl > 0) { char b[700], lb[160]; int k = 0, nt = 0, shown = 0; uint64_t first = 0, last = 0; lb[0] = 0;
        for (int i = 0, q = 0; i < n; i++) if (ops[i].kind == 2) { uint64_t tk = nvn_timestamp_from_ns(report_ns(ops[i].mode, g)); double gms = -1; if (ops[i].v && g_sqp && q < nq) { gms = (double)(tmax - gq[q]) * g_sq_ns / 1e6; tk = nvn_timestamp_from_ns(report_ns(ops[i].mode, seg_time(g, (uint64_t)((double)(tmax - gq[q]) * g_sq_ns), ts_floor))); } q += ops[i].v ? 1 : 0;
            if (ops[i].type != NVN_COUNTER_TYPE_TIMESTAMP && ops[i].type != NVN_COUNTER_TYPE_TIMESTAMP_TOP) continue;
            uint64_t ns = nvn_timestamp_to_ns(tk); if (!nt) first = ns; last = ns; nt++;
            char one[160]; snprintf(one, sizeof one, " [%s %#llx %+.2f%s frame %u slot %d gpu-%.2f]", ops[i].type == NVN_COUNTER_TYPE_TIMESTAMP_TOP ? "top" : "bot", (unsigned long long)ops[i].addr, ((double)ns - (double)nvn_timestamp_to_ns(ticks)) / 1e6, ops[i].v ? "" : " completion", ops[i].mode, ops[i].v ? (int)((ops[i].v - 1) / SEGQ) : -1, gms);
            if (shown < 4) { shown++; k += snprintf(b + k, sizeof b - (size_t)k, "%s", one); } snprintf(lb, sizeof lb, "%s", one); }
        if (nt && atomic_fetch_sub(&tslog, 1) > 0) VLOG("ts log: submission completes at %.2f ms, %d timestamp reports spanning %.2f ms (%s):%s ... last%s", fmod((double)g / 1e6, 100000.0), nt, (double)(last - first) / 1e6, g_sqp ? "segment" : "submission", b, lb); }
    for (int i = 0, q = 0; i < n; i++) {
        if (ops[i].kind == 4) { atomic_store(&g_rc_done, ops[i].addr); continue; }   // DM_VK_RC_LOG: this submission's reports up to here are written
        if (ops[i].kind == 5 || ops[i].kind == 6) { oq_done(&ops[i], ticks); continue; }   // a counted samples-passed report, queries given back (Occlusion queries)
        if (ops[i].kind == 8) { tfc_done(&ops[i]); continue; }
        if (ops[i].kind >= 10) { unseen_done(&ops[i]); continue; }
        if (ops[i].kind == 9) { ps_done(&ops[i], ticks); continue; }
        if (ops[i].kind == 7) { atomic_store(&g_cal_post[(ops[i].q0 - 1) % NSLOT], now_ns()); continue; }   // this slot's submission had its completion processed now
        if (ops[i].kind == 3) {   // the frame's span to here (the adaptive GPU clock floor)
            uint64_t f = ops[i].addr; unsigned k = f % 64;
            vka_floor_done(ops[i].v);
            if (atomic_load(&g_fstart_f[k]) == f) { uint64_t t0 = atomic_load(&g_fstart[k]), t1 = now_ns(); if (t1 > t0) vka_floor_span(f, t1 - t0); }
            continue;
        }
        if (ops[i].kind == 2 && ops[i].v) {   // a segment timestamp: the completion time less the GPU time from this report to the last
            uint64_t back = (uint64_t)((double)(tmax - gq[q++]) * g_sq_ns), tk = nvn_timestamp_from_ns(report_ns(ops[i].mode, seg_time(g, back, ts_floor)));
            uint64_t rec[2] = {DM_GAME_RENDER_COND ? 0 : tk, tk};
            rc_store(&ops[i], rec); continue;
        }
        if (ops[i].kind == 1) { volatile uint32_t *v = (volatile uint32_t *)(uintptr_t)ops[i].addr; if (ops[i].mode == NVN_EVENT_SIGNAL_MODE_ADD) __atomic_fetch_add(v, ops[i].v, __ATOMIC_RELEASE); else __atomic_store_n(v, ops[i].v, __ATOMIC_RELEASE);
                                vka_qtrace(QT_LAND, 0, vka_done(), 0, ops[i].mode, ops[i].v, *v, 0, v); }
        else {
            // A timestamp report's counter: the time, or 0 under render_cond (as on the GPU, nvn_mtl.m rc_value). Samples passed not counted (oq_report: DM_VK_OCCLUSION=0, no query
            // pool, no GPU): 1, so occlusion culling keeps everything visible
            uint64_t t = ops[i].type; int ts = t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP; uint64_t tk = ts ? nvn_timestamp_from_ns(report_ns(ops[i].mode, g)) : ticks;
            uint64_t rec[2] = {ts ? (DM_GAME_RENDER_COND ? 0 : tk) : t == NVN_COUNTER_TYPE_SAMPLES_PASSED ? 1 : tfc_read(t), t == NVN_COUNTER_TYPE_ZCULL_STATS ? 0 : tk};   // (depth culling statistics are four words and no time)
            rc_store(&ops[i], rec);
        }
    }
    free(ops);
}

// ---------- GPU time ----------
// A timestamp at the top and the bottom of each part of a submission (chunk: a submission goes to the queue in up to NCHUNK + 1 parts, two queries per part in the slot's
// range); once the slot's fence is done the parts' busy times go to the frame the submission was recorded in, which hle_nvn.c reads 8 frames later (mtl_gpu_ms: the
// [longframe] lines, the frame statistics). The queue runs one part after another, so the sum is the frame's GPU busy time. Busy is counted per part: with one pair for the
// whole submission (before 2026-11-03) the GPU's idle time between parts, while the replay thread was still recording the next one (a pipeline compiled, a texture
// deswizzled, the encoder held up), counted as GPU time, and frames stalled on the CPU looked GPU-bound in the [longframe] lines (200-980 ms "GPU" spikes with no new
// pipeline). The span (first part's top to the last part's bottom) is kept beside it: span minus busy is the time the GPU waited for the recording (vka_gpu_span_ms).
// Without timestamps on the queue the frame reads -1 (no GPU time) instead of 0
static struct { PFN_vkCreateQueryPool create; PFN_vkCmdResetQueryPool reset; PFN_vkCmdWriteTimestamp write; PFN_vkGetQueryPoolResults get; } qf;
static VkQueryPool g_qp; static int g_ts_ok = -1; static double g_ts_ns;   // nanoseconds per tick
enum { GRING = 64 };
static struct { _Atomic uint64_t frame, ns, t0, t1, span; _Atomic int pending; } g_gpu[GRING];
static uint64_t g_slot_frame[NSLOT]; static uint8_t g_slot_ts[NSLOT]; static uint32_t g_slot_parts[NSLOT]; static uint32_t g_part_seen; static uint32_t g_part_draws[NSLOT][33];   // g_part_draws: draws recorded in each part of a slot's submission (vka_hangparts.h)
static uint64_t g_slot_started[NSLOT];   // recording start of the slot's successfully submitted work, on the same clock as g_cal_post
enum { QPS = 2 * (NCHUNK + 1) };   // queries a slot: a top and a bottom per part
static int ts_init(void) {
    if (g_ts_ok >= 0) return g_ts_ok;
    g_ts_ok = 0;
    uint32_t nq = 0; vk.vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &nq, NULL);
    VkQueueFamilyProperties qp[16]; if (nq > 16) nq = 16; vk.vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &nq, qp);
    if (V.qf >= nq || !qp[V.qf].timestampValidBits || V.props.limits.timestampPeriod <= 0) { VRED("GPU time: the queue has no timestamps"); return 0; }
    qf.create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool"); qf.reset = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
    qf.write = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp"); qf.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = NSLOT * QPS};
    if (!qf.create || !qf.reset || !qf.write || !qf.get || qf.create(V.dev, &ci, NULL, &g_qp)) { VRED("GPU time: no timestamp query pool"); return 0; }
    g_ts_ns = V.props.limits.timestampPeriod; g_ts_ok = 1;
    VLOGQ(perf, "GPU time: timestamps at %.2f ns a tick", g_ts_ns);
    return 1;
}
static int crash_requested(void) { return VKA_ENV("DM_VK_CRASH_TRACE", 0); }
#include "vka_crash_trace.inc"

// DM_VK_TSCAL=n (diagnostic, live): for the next n submissions, the host's times for each part beside the GPU's own. A submission's GPU time is known in GPU ticks
// only; the time the game reads as a frame's GPU end is the host's, taken when the completion thread runs the submission's effects (post_run). One line gives, on
// the host clock from the first part's submit, when each part was handed to the queue and when the completion was processed, and on the GPU's clock from the first
// part's begin, when the GPU began each part and how long it ran. The host span less the GPU span is time that is not GPU time: the wait between the first submit
// and the GPU beginning it plus the wait between the GPU's end and the completion being processed (for a small submission on an idle GPU, the path's fixed
// latency). With calibrated timestamps (V.cal_ts) the two are told apart: the GPU's begin and end are put on the host clock
static _Atomic uint64_t g_cal_sub[NSLOT][NCHUNK + 1]; static uint8_t g_cal_on[NSLOT]; static uint32_t g_cal_draws[NSLOT]; static uint64_t g_cal_sig[NSLOT]; static _Atomic int g_tscal;
uint64_t vka_tls_ret(uint64_t v);   // vka_dev.c: when the signal thread's wait for that value's fence returned (0: not known, or the GPU signals the timeline)
// When the host could first read each of a submission's timestamps (the GPU wrote it: a part's begin or end), found by a thread that asks every 0.1 ms without
// waiting while the log is on. That puts the GPU's begin and end of each part on the host clock, to 0.1 ms, on a device without calibrated timestamps: it says
// on which side the time that is not GPU time lies. g_cal_arm: the slot is being watched; g_cal_prev: the values the slot's queries held after its previous use,
// which stay readable until the GPU runs this use's reset
static _Atomic uint8_t g_cal_arm[NSLOT]; static _Atomic uint64_t g_cal_seenq[NSLOT][2 * (NCHUNK + 1)]; static uint64_t g_cal_prev[NSLOT][2 * (NCHUNK + 1)];
static void *cal_poll_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-tscal");
    for (;;) {
        if (vka_hung()) return NULL;
        if (atomic_load(&g_tscal) <= 0) { struct timespec ts = {0, 5000000}; nanosleep(&ts, NULL); continue; }
        for (unsigned k = 0; k < NSLOT; k++) {
            if (!atomic_load(&g_cal_arm[k])) continue;
            uint32_t nq = 2 * g_slot_parts[k]; if (nq > 2 * (NCHUNK + 1)) nq = 2 * (NCHUNK + 1);
            for (uint32_t q = 0; q < nq && !vka_hung(); q++) { uint64_t t = 0;
                if (!atomic_load(&g_cal_seenq[k][q]) && !replay_query(qf.get, g_qp, k * 2 * (NCHUNK + 1) + q, 1, 8, &t, 8, VK_QUERY_RESULT_64_BIT) && t != g_cal_prev[k][q]) atomic_store(&g_cal_seenq[k][q], now_ns()); }
        }
        struct timespec ts = {0, 100000}; nanosleep(&ts, NULL);
    }
    return NULL;
}
static int tscal(void) {
    static int last, thr; int v = VKA_ENV("DM_VK_TSCAL", 0);
    if (v != last) { last = v; atomic_store(&g_tscal, v); if (v > 0 && !thr) { pthread_t th; thr = 1; if (!pthread_create(&th, NULL, cal_poll_main, NULL)) pthread_detach(th); } }
    return atomic_load(&g_tscal) > 0;
}
static void cal_submit(uint32_t q) {   // a part goes to the queue: q is its bottom timestamp's query (the slot's range, two a part)
    if (q == UINT32_MAX || atomic_load_explicit(&g_tscal, memory_order_relaxed) <= 0) return;
    atomic_store(&g_cal_sub[(q / (2 * (NCHUNK + 1))) % NSLOT][(q % (2 * (NCHUNK + 1))) / 2], now_ns());
}
static int cal_now(uint64_t *ticks, uint64_t *host) {   // a GPU tick and the host time it was read at (the tightest of three reads); 0: the device cannot
    static PFN_vkGetCalibratedTimestampsKHR get; static int tried;
    if (!tried) { tried = 1;
        if (V.cal_ts) { get = (PFN_vkGetCalibratedTimestampsKHR)vk.vkGetDeviceProcAddr(V.dev, "vkGetCalibratedTimestampsKHR");
                        if (!get) get = (PFN_vkGetCalibratedTimestampsKHR)vk.vkGetDeviceProcAddr(V.dev, "vkGetCalibratedTimestampsEXT"); }
        VLOG("gpu clock: the device has %s calibrated timestamps%s", get ? "" : "no", get ? "" : " (the GPU's begin and end are not put on the host clock)"); }
    if (!get) return 0;
    VkCalibratedTimestampInfoKHR ci = {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, .timeDomain = VK_TIME_DOMAIN_DEVICE_KHR}; uint64_t best = UINT64_MAX;
    for (int i = 0; i < 3; i++) {
        uint64_t dev = 0, dv = 0, n0 = now_ns(); if (get(V.dev, 1, &ci, &dev, &dv)) return 0;
        uint64_t n1 = now_ns(); if (n1 - n0 < best) { best = n1 - n0; *ticks = dev; *host = n0 + (n1 - n0) / 2; }
    }
    return 1;
}
static void cal_log(unsigned slot, uint64_t f, uint32_t np, const uint64_t *t, uint64_t busy) {
    if (atomic_fetch_sub(&g_tscal, 1) <= 0) return;
    double s0 = (double)atomic_load(&g_cal_sub[slot][0]), post = (double)atomic_load(&g_cal_post[slot]), sn = (double)atomic_load(&g_cal_sub[slot][np - 1]);
    double span = (double)(t[2 * np - 1] - t[0]) * g_ts_ns / 1e6, host = post ? (post - s0) / 1e6 : -1;
    char b[1000], c[260]; size_t l = 0; b[0] = 0; c[0] = 0;
    uint64_t fr = g_cal_sig[slot] ? vka_tls_ret(g_cal_sig[slot]) : 0, seen0 = atomic_load(&g_cal_seenq[slot][0]), seen = atomic_load(&g_cal_seenq[slot][2 * np - 1]);
    char sb[200]; sb[0] = 0;
    if (seen0 && seen) snprintf(sb, sizeof sb, "; on the host clock the GPU began %.2f ms after the first submit and its last timestamp was readable %.2f ms after it", ((double)seen0 - s0) / 1e6, ((double)seen - s0) / 1e6);
    if (fr && post) snprintf(c, sizeof c, "; its fence was seen done %.2f ms after the first submit, %.2f ms before the completion was processed", ((double)fr - s0) / 1e6, (post - (double)fr) / 1e6);
    for (uint32_t i = 0; i < np && l + 60 < sizeof b; i++) { uint64_t hb = atomic_load(&g_cal_seenq[slot][2 * i]);
        l += (size_t)snprintf(b + l, sizeof b - l, " %u:%.2f/%.2f+%.2f@%.2f", i + 1, ((double)atomic_load(&g_cal_sub[slot][i]) - s0) / 1e6, (double)(t[2 * i] - t[0]) * g_ts_ns / 1e6,
                              t[2 * i + 1] > t[2 * i] ? (double)(t[2 * i + 1] - t[2 * i]) * g_ts_ns / 1e6 : 0.0, hb ? ((double)hb - s0) / 1e6 : -1.0); }
    uint64_t ct = 0, ch = 0;
    if (cal_now(&ct, &ch)) { double beg = ((double)ch + ((double)t[0] - (double)ct) * g_ts_ns - s0) / 1e6, end = ((double)ch + ((double)t[2 * np - 1] - (double)ct) * g_ts_ns - s0) / 1e6;
                             size_t cl = strlen(c); snprintf(c + cl, sizeof c - cl, "; calibrated: the GPU began %.2f ms after the first submit and the completion was processed %.2f ms after its end", beg, host - end); }
    VLOG("gpu clock: frame %llu, %u draws, %u parts: first submit to completion processed %.2f ms, last submit to completion %.2f ms; GPU span %.2f ms, busy %.2f ms; not GPU time %.2f ms%s%s; parts submit/begin+ran@begin on the host clock:%s",
         (unsigned long long)f, g_cal_draws[slot], np, host, post ? (post - sn) / 1e6 : -1.0, span, busy * g_ts_ns / 1e6, post ? host - span : -1.0, sb, c, b);
}
// The tick's real length (vka_tstick.h): compare the last GPU timestamp with its submission's own completion time. The measured tick must fit the GPU span inside the
// host's recording-to-completion time. A passing correction applies to busy times, guest segment timestamps and DM_VK_GPUPROF. DM_VK_TS_TICK=0 keeps the driver's period.
static vktk g_tk; static int g_tk_done;
double vka_ts_tick_ns(void) { return g_ts_ok > 0 ? g_ts_ns : 0; }
static void tick_sample(unsigned slot, uint64_t first_tick, uint64_t last_tick) {
    if (g_tk_done) return;
    double m = vktk_sample(&g_tk, first_tick, last_tick, g_slot_started[slot], atomic_load(&g_cal_post[slot]));
    if (!(m > 0)) return;
    g_tk_done = 1;
    double drv = V.props.limits.timestampPeriod, pick = vktk_pick(drv, m, g_tk.upper_ns);
    if (pick == drv) {
        if (m > g_tk.upper_ns * (1 + VKTK_TOL))
            VLOGQ(perf, "GPU time: the measured %.2f ns tick would make a GPU submission exceed its host elapsed time (at most %.2f ns a tick); keeping the driver's %.2f ns", m, g_tk.upper_ns, drv);
        else VLOGQ(perf, "GPU time: the timestamp tick measured against the host clock is %.2f ns, as the driver's %.2f ns", m, drv);
        return;
    }
    int on = VKA_ENV("DM_VK_TS_TICK", 1) != 0;
    VLOGQ(perf, "GPU time: the driver reports %.2f ns a timestamp tick, but against the host clock its counter advances one tick in %.2f ns (%d windows of %.0f s): its GPU times read %.0f %% %s; %s",
         drv, m, (int)VKTK_N, VKTK_WINDOW_NS / 1e9, fabs(m / drv - 1) * 100 / (m > drv ? m / drv : 1), m > drv ? "low" : "high",
         on ? "GPU times use the measured tick from here on (DM_VK_TS_TICK=0 keeps the driver's)" : "the driver's is kept (DM_VK_TS_TICK=0)");
    if (on) { g_ts_ns = m; if (g_sqp) g_sq_ns = m; }
}
static void gpu_tag_begin(uint64_t f) {
    unsigned k = f % GRING;
    if (atomic_load(&g_gpu[k].frame) != f) { atomic_store(&g_gpu[k].frame, f); atomic_store(&g_gpu[k].ns, 0); atomic_store(&g_gpu[k].pending, 0); atomic_store(&g_gpu[k].t0, UINT64_MAX); atomic_store(&g_gpu[k].t1, 0); atomic_store(&g_gpu[k].span, 0); }
    atomic_fetch_add(&g_gpu[k].pending, 1);
}
static void gpu_slot_done(unsigned slot) {   // the slot's fence is done: its two timestamps are there
    if (vka_hung() || !g_slot_ts[slot]) return;
    g_slot_ts[slot] = 0;
    uint32_t np = g_slot_parts[slot] ? g_slot_parts[slot] : 1; if (np > NCHUNK + 1) np = NCHUNK + 1;
    uint64_t f = g_slot_frame[slot], t[QPS]; unsigned k = f % GRING;
    int ok = !replay_query(qf.get, g_qp, slot * QPS, 2 * np, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT);
    if (atomic_load(&g_gpu[k].frame) != f) return;
    if (ok && t[2 * np - 1] > t[0]) {
        // Busy: each part from its top (or the previous part's bottom, when the part's top was written while the previous part still ran) to its bottom
        uint64_t busy = 0, prev = 0, pmax = 0; uint32_t imax = 0;
        for (uint32_t i = 0; i < np; i++) { uint64_t a = t[2 * i] > prev ? t[2 * i] : prev, b = t[2 * i + 1]; if (b > a) { busy += b - a; if (b - a > pmax) { pmax = b - a; imax = i; } } if (b > prev) prev = b; }
        // A part's GPU time is what a driver's long-command watchdog sees (the kernel ends a submission that runs too long and the device is lost): the longest ones logged
        double pms = pmax * g_ts_ns / 1e6; static double logged = 200;
        if (pms >= logged) { logged = pms * 1.25; VLOGQ(perf, "GPU time: a part ran %.1f ms (part %u of %u of a submission of frame %llu; the longest so far)", pms, imax + 1, np, (unsigned long long)f); }
        uint64_t s0 = (uint64_t)(t[0] * g_ts_ns), s1 = (uint64_t)(t[2 * np - 1] * g_ts_ns);
        atomic_fetch_add(&g_gpu[k].ns, (uint64_t)(busy * g_ts_ns)); atomic_fetch_add(&g_gpu[k].span, s1 - s0);
        if (s0 < atomic_load(&g_gpu[k].t0)) atomic_store(&g_gpu[k].t0, s0);
        if (s1 > atomic_load(&g_gpu[k].t1)) atomic_store(&g_gpu[k].t1, s1);
        tick_sample(slot, t[0], t[2 * np - 1]);
        if (g_cal_on[slot] && atomic_load_explicit(&g_tscal, memory_order_relaxed) > 0) cal_log(slot, f, np, t, busy);
    }
    atomic_store(&g_cal_arm[slot], 0);
    if (ok) memcpy(g_cal_prev[slot], t, 2 * np * sizeof t[0]);
    g_cal_on[slot] = 0;
    atomic_fetch_sub(&g_gpu[k].pending, 1);
}
double mtl_gpu_ms(uint64_t f) {
    unsigned k = f % GRING;
    if (atomic_load(&g_gpu[k].frame) != f || atomic_load(&g_gpu[k].pending)) return -1;
    return atomic_load(&g_gpu[k].ns) / 1e6;
}
// The submissions' spans of frame f (first part's start to last part's end, summed over its submissions): above mtl_gpu_ms by the time the GPU waited for the recording; -1 = not in yet
double vka_gpu_span_ms(uint64_t f) {
    unsigned k = f % GRING;
    if (atomic_load(&g_gpu[k].frame) != f || atomic_load(&g_gpu[k].pending)) return -1;
    return atomic_load(&g_gpu[k].span) / 1e6;
}
int mtl_gpu_span(uint64_t f, uint64_t *t0, uint64_t *t1) { (void)f; if (t0) *t0 = 0; if (t1) *t1 = 0; return 0; }   // GPU ticks are not on the host clock (no calibrated timestamps yet)

void vka_perf_thread(int nice);   // vka_perf.c
// After a hang that did not lose the device: for each submission still in flight, which of its parts the GPU started and finished (the parts' timestamp queries with
// their availability), and the draws each held. The part named is where the GPU is stuck; vkGetQueryPoolResults on a lost device is not called (Turnip faulted in other
// calls on one), so this runs for the no-progress hang only. Read without a lock: the replay thread may still be recording (a diagnostic)
void vka_exec_hang_parts(void) {
    if (g_ts_ok != 1) { VLOG("GPU hang: no part timestamps on this queue, so the stuck part cannot be named"); return; }
    for (unsigned k = 0; k < NSLOT; k++) {
        if (!g_slot_ts[k]) continue;
        vkhp_in in; memset(&in, 0, sizeof in);
        in.np = g_slot_parts[k]; if (in.np > VKHP_MAX) in.np = VKHP_MAX;
        for (uint32_t i = 0; i < in.np; i++) {
            uint64_t r[2];
            for (int e = 0; e < 2; e++) {
                r[0] = r[1] = 0;
                if (vka_is_lost()) return;
                VkResult result = qf.get(V.dev, g_qp, k * QPS + 2 * i + e, 1, sizeof r, r, sizeof r, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
                if (result == VK_ERROR_DEVICE_LOST) { vka_device_lost("a hang report query"); return; }
                if (result != VK_SUCCESS && result != VK_NOT_READY) continue;
                if (r[1]) { if (e) in.bottom[i] = 1; else in.top[i] = 1; }
            }
            in.draws[i] = g_part_draws[k][i];
        }
        char b[220]; vkhp_describe(&in, b, sizeof b);
        VRED("GPU hang: slot %u (frame %llu, fence %llu): %s", k, (unsigned long long)g_slot_frame[k], (unsigned long long)g_slot[k].fence, b);
    }
}
// What each recent submission held, by fence, for the [RED] lines of a GPU hang (vka_dev.c hang_declare): every submission from the first one not done (fence) on, with
// how long before the hang it was handed to the queue (a device loss leaves the timeline unreadable: fence is then the first after the last one published done)
enum { NHREC = 16 };
static struct { uint64_t fence, frame, queue, draws, ops, skipped, t_ns, sub_ns; } g_hrec[NHREC];
static uint64_t g_sub_draws0, g_sub_ops0, g_sub_skip0, g_sub_t0;
// A signal can interrupt replay or the driver itself. Only inspect published values,
// never touch a live command buffer, stdio, or a driver entry point in this callback.
static _Atomic unsigned g_wait_mode;
static _Atomic uint64_t g_last_visibility;
// Publish a complete per-fence record for the hang reporter on another thread.
// Low three bits are paths, the next sixteen are a saturating count. A wait may split a fence.
static _Atomic uint64_t g_visibility[NHREC];
static void record_visibility(uint64_t fence, uint64_t queries, unsigned paths) {
    _Atomic uint64_t *slot = &g_visibility[fence % NHREC];
    uint64_t prev = atomic_load_explicit(slot, memory_order_relaxed);
    if ((prev >> 19) == fence) {
        queries += (prev >> 3) & 0xffff;
        paths |= prev & 7;
    }
    if (queries > 0xffff) queries = 0xffff;
    atomic_store_explicit(slot, (fence << 19) | (queries << 3) | paths, memory_order_relaxed);
    atomic_store_explicit(&g_last_visibility, (fence << 3) | paths, memory_order_relaxed);
}

static char *gpu_field(char *p, const char *label, uint64_t x) {
    while (*label) *p++ = *label++;
    char digits[20]; unsigned n = 0;
    do { digits[n++] = '0' + x % 10; x /= 10; } while (x);
    while (n) *p++ = digits[--n];
    return p;
}
static void visibility_dump(void) {
    uint64_t tag = atomic_load_explicit(&g_last_visibility, memory_order_relaxed);
    char line[256], *p = gpu_field(line, "[dm] [vk] GPU state TU_OQ_WFI=", atomic_load(&g_wait_mode));
    p = gpu_field(p, " done=", vka_done());
    p = gpu_field(p, " queued=", vka_fence_queued());
    p = gpu_field(p, " last_recorded=", tag >> 3);
    p = gpu_field(p, " count_direct=", !!(tag & RC_DIRECT));
    p = gpu_field(p, " count_mesh=", !!(tag & RC_MESH));
    p = gpu_field(p, " predicate=", !!(tag & RC_PRED));
    *p++ = '\n';
    if (write(2, line, (size_t)(p - line)) < 0) {}
}
void vka_visibility_setup(unsigned mode) {
    atomic_store(&g_wait_mode, mode);
    crash_set_gpu_dump(visibility_dump);
}
void vka_exec_hang_report(uint64_t fence) {
    visibility_dump();
    vka_compute_report_log();
    crash_report();
    uint64_t t = now_ns();
    for (uint64_t f = fence; f < fence + NHREC; f++) {
        int i = (int)(f % NHREC); if (g_hrec[i].fence != f) continue;
        // sub_ns 0: its commit has not returned success. A lost device can leave acceptance uncertain.
        // (Printed as "-1.00 s before" until 2026-11-10.) A submission cut at a GPU wait is entered at each of its commits: these are its latest
        char when[96];
        if (g_hrec[i].sub_ns) snprintf(when, sizeof when, "its latest commit handed to the queue %.2f s before", (t - g_hrec[i].sub_ns) / 1e9);
        else snprintf(when, sizeof when, "the host has not confirmed a successful return from its latest commit");
        VRED("GPU hang: submission %llu (frame %llu, queue serial %llu): %llu draws, %llu clears / copies, %llu skipped, recorded in %.2f ms, %s",
             (unsigned long long)g_hrec[i].fence, (unsigned long long)g_hrec[i].frame, (unsigned long long)g_hrec[i].queue, (unsigned long long)g_hrec[i].draws,
             (unsigned long long)g_hrec[i].ops, (unsigned long long)g_hrec[i].skipped, g_hrec[i].t_ns / 1e6, when);
        uint64_t vis = atomic_load_explicit(&g_visibility[i], memory_order_relaxed);
        unsigned paths = vis & 7, queries = (vis >> 3) & 0xffff;
        if ((vis >> 19) == f && (paths || queries))
            VRED("GPU hang visibility fence=%llu queries=%u count_direct=%u count_mesh=%u predicate=%u",
                 (unsigned long long)f, queries, !!(paths & RC_DIRECT), !!(paths & RC_MESH), !!(paths & RC_PRED));
    }
    unsigned k = (g_slot_i - 1) % NSLOT;
    if (g_slot_ts[k]) VRED("GPU hang: the submission being recorded (frame %llu) had handed %u parts to the queue, %u of them seen finished", (unsigned long long)g_slot_frame[k],
                           g_slot_parts[k] - 1, g_part_seen);
    vka_qtrace_dump();   // the scheduler's and the submissions' last events (vka_worker.c, DM_VK_QS_TRACE)
    void vka_crumbs_dump(void); vka_crumbs_dump();   // how far the GPU got (DM_VK_CRUMBS)
}

// Where a submission's recording time goes besides its draws, for the pace line (vka_exec_phases, cumulative ns): mtl_sub_begin (the slot's fence, the segment joins,
// the command buffer's reset and begin, the texture re-uploads and descriptor table updates of vka_tex_prepare: the "prepare" part, timed apart) and the commit (the pass
// end, the encoder's drain, the command buffer's end, the submit). The start's own parts are timed apart too (vka_exec_begin_parts): the wait for the command buffer
// slot's fence, which is the replay thread blocked on the GPU (the slot's last submission, NSLOT commits back, not finished), not CPU work; and vka_mem_join_due (its
// queue-idle wait, vka_mem_join_stats, and the join scan and work). A player's Ocarina of Time log had "submission start" 171 ms of a 208 ms recording a frame with the
// replay thread on a core 34 ms: read as one number it looked like the joins' scan or the texture pool's work, and was the slot waits
static uint64_t g_t_begin, g_t_prep, g_t_commit, g_t_slot, g_t_join;
static _Atomic int g_rec_tid;   // the thread that records submissions (the replay worker, or the submitting thread inline): the pace line's thread statistics
void vka_exec_phases(uint64_t *begin, uint64_t *prep, uint64_t *commit) { *begin = g_t_begin; *prep = g_t_prep; *commit = g_t_commit; }
void vka_exec_begin_parts(uint64_t *slot, uint64_t *join) { *slot = g_t_slot; *join = g_t_join; }
// the commit's parts (cumulative ns): waiting for the encoder thread to make every call, the upload batches' flush and throttle, vkQueueSubmit (vka_submit)
static uint64_t g_t_cm_enc, g_t_cm_up, g_t_cm_sub;
void vka_exec_commit_parts(uint64_t *enc, uint64_t *up, uint64_t *sub) { *enc = g_t_cm_enc; *up = g_t_cm_up; *sub = g_t_cm_sub; }
int vka_rec_tid(void) { return atomic_load_explicit(&g_rec_tid, memory_order_relaxed); }
// The recording thread's priority (DM_VK_REPLAY_NICE, live from the next submission; default -8, the encoder's and the completion thread's; 0 = as the thread was made, as
// before: the priority of the game thread that started it, -4 for a guest thread on Android; the log line says which it was). The replay worker records the frame the game waits for, beside the game's own busy threads at the same priority: a core
// they share went to them about as often as to the replay (Donkey Kong Bananza's level: the replay's recording took 40-45 ms of wall time a frame for 29-35 ms of CPU)
#include <sys/resource.h>
#include <errno.h>
static void replay_nice(void) {
    static int tid, orig, cur = 1000;
    int t = gettid(); if (t != tid) { tid = t; errno = 0; int p = getpriority(PRIO_PROCESS, 0); orig = errno ? 0 : p; cur = 1000; }   // (a new recording thread: its own priority first)
    int want = VKA_ENV("DM_VK_REPLAY_NICE", -8); if (want < -20 || want > 19) want = -8;
    if (want == cur) return;
    int nice = want ? want : orig;
    if (setpriority(PRIO_PROCESS, 0, nice)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 2) VRED("replay thread priority %d (DM_VK_REPLAY_NICE): errno %d", nice, errno); }
    else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOGQ(perf, "replay thread %d: priority %d (was %d; DM_VK_REPLAY_NICE=%d)", t, nice, orig, want); }
    cur = want;
}
// A submission cut at a GPU wait (vka_qsched.h) goes on in a submission of the replay's own once its producer has been replayed. It is still the game's one submission:
// the texture work of a submission's start (vka_tex_prepare: re-uploads of textures the CPU wrote, the texture pool's table, the scans over every live image) was done at
// its first part, at or after the game submitted it, and the CPU's writes since belong to the game's later submissions, whose own start takes them. Done again at each
// continuation it cost Mario Kart World 1.8.0, which parks 6 times a frame (5 of them after a cut), ~0.7 ms each on the Adreno 840 phone: 9 submissions a frame
// instead of 4, texture prepare 6.8 ms a frame instead of 3.9. Only a wait the CPU ended is different: what it wrote before its signal is for the commands after the
// wait, so that part's start does the texture work again (vka_worker.c, qs_sub.cpu)
static void sh_save(unsigned slot) {   // the slot's last use is done: its segment timestamps are read before its queries are reset
    uint32_t use = atomic_load(&g_slot_use[slot]); int nq = g_slot_nq[slot];
    if (!g_sqp || !use || nq <= 0) return;
    int j = (int)(use % SHN); atomic_store(&g_sh_use[slot][j], 0);
    for (int i = 0; i < nq && i < SEGQ && !vka_hung(); i++) { uint64_t t = 0; if (replay_query(g_sq_get, g_sqp, (uint32_t)(slot * SEGQ + (unsigned)i), 1, 8, &t, 8, VK_QUERY_RESULT_64_BIT)) t = 0; g_sh[slot][j][i] = t; }
    atomic_store(&g_sh_use[slot][j], use); g_slot_nq[slot] = 0;
}
// Keep walking guest records after loss: event signals, counter reports and fence
// reservations still have effects. Drop only the Vulkan recording and drain the encoder
// (which discards pending GPU calls), including when the loss arrived during a part.
static void abandon_recording(void) {
    vka_enc_stop();
    g_cb = VK_NULL_HANDLE; g_part_moves = 0;
    g_oq_open = g_oq_count = 0; g_rcg_on = 0;
}
static int replay_begin_buffer(VkCommandBuffer cb) {
    if (vka_hung()) return 0;
    VkResult r = vk.vkResetCommandBuffer(cb, vka_cb_reset_flags());   // (DM_VK_CB_RELEASE, upstream)
    if (!r && !vka_hung()) {
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        r = vk.vkBeginCommandBuffer(cb, &bi);
    }
    if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("beginning a replay command buffer");
    return !r && !vka_hung();
}
static int g_sub_cont;
void vka_rp_sub_cont(int on) { g_sub_cont = on != 0; }
// The fence of the submission whose vka_rp_sub_begin comes next (the replay worker sets it: vka_rp_next_fence) and the one the latest begin took (vka_rp_prep_fence,
// for its prepare). g_cur_fence is no help there: 0 after the last commit, or a parked submission's (vka_worker.c qs_run_cb). 0 = not known: inline recording takes its fence at the commit
static uint64_t g_next_fence, g_prep_fence;
void vka_rp_next_fence(uint64_t f) { g_next_fence = f; }
uint64_t vka_rp_prep_fence(void) { return g_prep_fence; }
void vka_rp_sub_begin(void) {
    int cont = g_sub_cont; g_sub_cont = 0; g_prep_fence = g_next_fence; g_next_fence = 0;
    uint64_t tb0 = now_ns();
    vka_perf_thread(0); vka_ctl_sub();
    // DM_VK_PART_SERIAL=1 (live; a diagnostic, slow): the queue idle before each submission and each continuation of one is recorded, so the GPU never runs while the
    // replay thread records: a lost device that goes with it is a race between the host's writes while recording (descriptor tables, scratch, uploads, placement) and
    // the GPU's reads; one that stays lies in the commands themselves
    if (VKA_ENV("DM_VK_PART_SERIAL", 0) && vka_ok() && !vka_hung()) vka_queue_idle();
    atomic_store_explicit(&g_rec_tid, gettid(), memory_order_relaxed); replay_nice();
    uint64_t f = vka_rp_frame();
    if (atomic_load(&g_fstart_f[f % 64]) != f) { atomic_store(&g_fstart[f % 64], now_ns()); atomic_store(&g_fstart_f[f % 64], f); }
    g_npost = 0; g_rc_rec = 0; g_cb = VK_NULL_HANDLE; g_part_moves = 0;
    if (!vka_init()) return;
    if (vka_hung()) { VRED_ONCE("GPU hang: submissions from now on run their effects without the GPU"); return; }   // no command buffer: mtl_sub_commit takes the CPU path
    if (vka_cap_dry()) return;   // a dry capture (vka_capture.c DM_NVN_CAPTURE_DRY): the same CPU path
    vka_gpu_floor();
    { uint64_t tj0 = now_ns(); vka_mem_join_due(); g_t_join += now_ns() - tj0; }   // parts of a pool placed by parts that a range given to the GPU lies across, joined into one (vka_mem.c "Joining parts"): before anything is recorded
    if (vka_hung()) return;
    g_sub_draws0 = g_stat_draws; g_sub_ops0 = g_stat_ops; g_sub_skip0 = g_stat_skipped; g_sub_t0 = now_ns(); g_n_sub++; g_rc_rec = 1;
    g_rc_paths = 0; g_sub_queries0 = g_oq_head;
    g_rcg_on = 0; rcg_resolve();   // (Render conditions on the GPU: what the finished submissions' predicated blocks did)
    if (!g_pool) {
        VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
        VkCommandBuffer cbs[NSLOT];
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = NSLOT};
        if (vk.vkCreateCommandPool(V.dev, &pi, NULL, &g_pool) || ((ai.commandPool = g_pool), vk.vkAllocateCommandBuffers(V.dev, &ai, cbs))) { VRED("submission command buffers not made"); g_pool = VK_NULL_HANDLE; return; }
        for (int i = 0; i < NSLOT; i++) g_slot[i].cb = cbs[i];
    }
    unsigned k = g_slot_i++ % NSLOT;
    uint64_t ts0 = now_ns();
    vka_tick_wait(g_slot[k].tick);
    if (vka_hung()) return;
    g_t_slot += now_ns() - ts0;
    sh_save(k);   // the slot's segment timestamps, kept for reports whose effects run later (carried to a signal), before this use resets them
    uint64_t done = vka_tick_done();
    for (unsigned i = 0; i < NSLOT; i++) if (g_slot_ts[i] && g_slot[i].tick <= done) gpu_slot_done(i);
    if (vka_hung()) return;
    slot_done(k);
    for (unsigned i = 0; i < NSLOT; i++) if (g_slot[i].sent && g_slot[i].tick <= done) slot_done(i);
    g_cb = g_slot[k].cb;
    if (!replay_begin_buffer(g_cb)) { g_cb = VK_NULL_HANDLE; return; }
    vka_gbar_cb(g_cb);   // the game's barriers between dispatches (vka_gbar.c) follow this command buffer
    if (ts_init()) {
        qf.reset(g_cb, g_qp, k * QPS, QPS); qf.write(g_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_qp, k * QPS);
        g_slot_frame[k] = f; g_slot_ts[k] = 1; g_slot_parts[k] = 1; g_part_seen = 0; gpu_tag_begin(f);
        g_slot_started[k] = 0;
        g_cal_on[k] = 0; atomic_store(&g_cal_post[k], 0);
        if (atomic_load_explicit(&g_tscal, memory_order_relaxed) > 0) { for (unsigned q = 0; q < 2 * (NCHUNK + 1); q++) atomic_store(&g_cal_seenq[k][q], 0); atomic_store(&g_cal_arm[k], 1); }
        g_sq_n = 0; g_sq_base = (int)k * SEGQ; g_slot_nq[k] = 0; atomic_fetch_add(&g_slot_use[k], 1);
        if (seg_ts() && !g_sqp) {
            VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = NSLOT * SEGQ};
            if (qf.create(V.dev, &ci, NULL, &g_sqp)) { g_sqp = VK_NULL_HANDLE; g_seg = 0; VRED("segment timestamps: no query pool: one time for the whole submission"); }
            g_sq_get = qf.get; g_sq_ns = g_ts_ns;
        }
        if (g_sqp) qf.reset(g_cb, g_sqp, (uint32_t)g_sq_base, SEGQ);
    }
    crash_begin(k);
    if (vka_hung()) { abandon_recording(); return; }
    vka_gp_sub_begin(g_cb, g_frame);
    vka_enc_start(g_cb);
    vka_bar_full(g_cb);   // the host's writes to guest memory before this submission (made available by the submit), and earlier submissions' writes
    vka_crumb(g_cb, CR_PART_BEGIN, 0);
    if (!cont) {
        uint64_t tp0 = now_ns(), w0 = vka_gbar_work_seq();
        vka_tex_prepare(g_cb);
        g_t_prep += now_ns() - tp0;
        // Skip the duplicate post-prepare barrier when vka_tex_prepare recorded no commands into g_cb (or already ended with a full barrier)
        if (vka_gbar_work_seq() != w0 && !vka_gbar_tail_full()) vka_bar_transfer_to_all(g_cb);
    }
    vka_draw_sub_begin(g_cb, k);
    vka_later_part(); if (!cont) vka_later_run();
    g_copy_fmt = VKA_ENV("DM_VK_COPY_FMT", 1);
    g_copy_slices = VKA_ENV("DM_VK_COPY_SLICES", 1);
    { void vka_pso_pause(int on); vka_pso_pause(0); }   // the game submits: resumed (mtl_drain paused the pipeline threads)
    g_chunk_draws = VKA_ENV("DM_VK_CHUNK", 600);   // live: from the next submission
    g_nx = 0; g_chunk_d0 = g_stat_draws; g_chunk_j0 = vka_n_jobs;
    g_t_begin += now_ns() - tb0;
}

// A long submission goes to the queue in parts, so the GPU starts on its first passes while the rest is recorded: before the first pass after DM_VK_CHUNK draws (default
// 600; 0 = one part) of the part in progress, the part is ended and submitted without a signal, and the submission goes on in the slot's next command buffer. The parts run
// in order on the one queue, and the barriers recorded in a part cover what later parts do (submission order); only the last part signals the submission's fence.
// On the Adreno 840 phone, Donkey Kong Bananza's level recorded ~45 ms a frame before its GPU work (~30 ms) began, and the game waited for that frame's fence (@sync_ms ~64)
typedef struct { VkCommandBuffer cb; uint32_t q; int moves; uint64_t gate; } part_arg;   // q: the part's bottom (part_submit) or top (part_begin) timestamp query, UINT32_MAX = none; gate: see g_gate_next
// A gate (vka_qsched.h "Waits for the CPU", vka_dev.c "Gates"): the replay's next submission to the queue waits for this value of the gate semaphore (0: none)
static uint64_t g_gate_next, g_gate_rec;   // g_gate_rec: the last gate recorded, also after its submission
static uint64_t gate_take(void) { uint64_t g = g_gate_next; g_gate_next = 0; return g; }
int vka_rp_gate_pending(void) { return vka_gate_unsignalled(g_gate_rec); }
uint64_t vka_rp_gate_last(void) { return vka_rp_gate_pending() ? g_gate_rec : 0; }
static void part_submit(const void *a) {   // the part ends and goes to the queue (on the encoder thread when it is on)
    part_arg pa; memcpy(&pa, a, sizeof pa); VkCommandBuffer cb = pa.cb;
    if (vka_hung()) return;
    if (pa.q != UINT32_MAX) qf.write(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qp, pa.q);
    VkResult r = vk.vkEndCommandBuffer(cb);
    if (r && (pa.moves || r == VK_ERROR_DEVICE_LOST)) { vka_replay_failed("ending a replay part", r); return; }
    cal_submit(pa.q);
    VkSemaphore gs = vka_gate_sem(); VkPipelineStageFlags gst = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    if (!r) r = vka_submit(cb, NULL, pa.gate && gs ? 1 : 0, &gs, &pa.gate, &gst, VK_NULL_HANDLE);
    if (pa.gate) vka_qtrace(QT_GATE_SUB, 0, 0, pa.gate, (uint32_t)r, 0, 0, 0, NULL);   // (the part that waits for the gate: its hand-over, against the gate's opening)
    if (r) {
        if (pa.moves || r == VK_ERROR_DEVICE_LOST) vka_replay_failed("submitting a replay part", r);
        else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("part of a submission: %d", r); }
        vka_qtrace(QT_SUBMIT_ERR, 0, 0, 0, (uint32_t)r, 0, 0, 0, NULL);
    }
}
static void part_begin(const void *a) {
    part_arg pa; memcpy(&pa, a, sizeof pa); VkCommandBuffer cb = pa.cb;
    if (!replay_begin_buffer(cb)) return;
    if (pa.q != UINT32_MAX) qf.write(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_qp, pa.q);
}
// The parts of the submission in progress the GPU has finished, read without waiting at each new part: a part that ran long is logged while the submission is still being
// recorded (gpu_slot_done reads them all only once its fence is reached, which a lost device never is)
static void parts_peek(unsigned k) {
    uint32_t np = g_slot_parts[k];
    while (!vka_hung() && g_slot_ts[k] && g_part_seen + 1 < np) {
        uint64_t t[2];
        VkResult r = replay_query(qf.get, g_qp, k * QPS + 2 * g_part_seen, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT);
        if (r) break;   // (VK_NOT_READY: not run yet)
        double ms = t[1] > t[0] ? (t[1] - t[0]) * g_ts_ns / 1e6 : 0;
        static uint64_t t00; if (!g_part_seen) t00 = t[0];
        if (ms >= 200 || VKA_ENV("DM_VK_PARTLOG", 0)) VLOG("GPU time: part %u of the submission of frame %llu being recorded ran %.1f ms (top to bottom; its top %.3f s after the first part's; read at %.3f s)",
                                                         g_part_seen + 1, (unsigned long long)g_slot_frame[k], ms, (t[0] - t00) * g_ts_ns / 1e9, now_ns() / 1e9);
        g_part_seen++;
    }
}
static uint64_t g_cur_fence;   // (below)
// ---------- GPU breadcrumbs ----------
// Mario Kart World 1.8.0 on Turnip V39 lost the device loading into the race with GPU waits on; the driver has no VK_EXT_device_fault, and the GPU-wait trace shows the
// scheduler right to the end, so which command faulted was not known. DM_VK_CRUMBS (restart; default 0 = off): at every part's start and end of a submission (1), and
// before every dispatch and after every render pass (2), the GPU writes the next number into a host-visible ring (a full barrier before the fill: everything recorded
// before it has finished when it lands; a barrier to the host after it); the CPU keeps what each number stands for (the submission, its queue, the part, the dispatch's
// shader key, the pass's size). When a GPU hang is declared the ring is read straight from memory (no driver call: the device is lost) and the last number the GPU wrote
// and the ones recorded after it are printed (vka_exec_hang_report): the fault lies in what was recorded between the last one written and the next. Level 2 costs two
// barriers a dispatch and a pass (timing changes; the barriers order nothing the game needs)
enum { CRUMB_N = 4096 };
// Level 3 only. The recorder owns both rings, paired by the pre-dispatch marker.
static vka_dispatch_note g_dispatch_notes[CRUMB_N];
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
static crumb_source g_dispatch_sources[CRUMB_N];

typedef struct { uint64_t fence, q, key, frame; uint32_t kind, part; } crumb_t;
static crumb_t g_crumb[CRUMB_N]; static uint32_t g_crumb_id; static uint64_t g_crumb_fence; static vka_span g_crumb_buf; static int g_crumb_lv = -1;   // g_crumb_fence: the fence of the submission being committed (sub_commit clears g_cur_fence first)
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
static dispatch_watch *g_watch;
static const uint8_t *g_watch_next;
uint64_t nvn_sparse_gen(void);
uint64_t vka_mem_gen(void);
static void watch_collect(dispatch_watch *, const crumb_source *);
// Level 5 also records two-buffer, one-group kernels across list boundaries.
// Bounded descriptor prefixes can contain counts on either side of a 64-byte
// alignment boundary. No command lookahead or host read is needed for them.
enum { PREFIX_WORDS = 26, PREFIX_TAPS = 4, PREFIX_STRIDE = 4 * PREFIX_WORDS + PREFIX_TAPS };
typedef struct { uint32_t binding, offset, mask; } prefix_tap;
static prefix_tap g_taps[PREFIX_TAPS];
static unsigned g_ntaps;
static void prefix_parse(const char *s) {
    g_ntaps = 0;
    const char *p = strchr(s, ',');
    while (p && g_ntaps < PREFIX_TAPS) {
        uint32_t v[3];
        for (unsigned i = 0; i < 3; i++) {
            if (p[0] != (i ? ':' : ',') || p[1] < '0' || p[1] > '9') goto bad;
            char *end;
            unsigned long long x = strtoull(p + 1, &end, 10);
            if (x > UINT32_MAX || end == p + 1) goto bad;
            v[i] = (uint32_t)x;
            p = end;
        }
        if ((v[1] & 3) || !v[2]) goto bad;
        g_taps[g_ntaps++] = (prefix_tap){v[0], v[1], v[2]};
        if (!*p) return;
    }
    if (!p) return;
bad:
    g_ntaps = 0;
}
static unsigned prefix_words(const crumb_range *r) {
    if (!r->buf || r->buf == g_crumb_buf.buf || (r->off & 3) || r->size == UINT64_MAX ||
        r->size > UINT64_MAX - r->off) return 0;
    return r->size / 4 < PREFIX_WORDS ? (unsigned)(r->size / 4) : PREFIX_WORDS;
}
// Level 6 only. Keep every indirect sample. Fill spare slots with the
// first three words of writable ranges, excluding already captured pairs.
static void watch_starts(dispatch_watch *w, const crumb_source *s) {
    for (unsigned i = 0; i < s->n; ++i) {
        const crumb_range *r = &s->range[i];
        if (r->intent != 2 || prefix_words(r) < 3) continue;
        unsigned j = 0;
        for (; j < w->count; ++j) {
            const watch_record *a = &w->records[j];
            if (s->range[a->range].buf == r->buf && a->off == r->off) break;
        }
        if (j < w->count) continue;
        if (j >= WATCH_COUNT) { w->clipped = 1; return; }
        w->records[w->count++] = (watch_record){i, r->off};
    }
}
static int prefix_pair(unsigned k) {
    const vka_dispatch_note *n = &g_dispatch_notes[k];
    return g_crumb_lv >= 5 && !n->indirect && n->groups[0] == 1 && n->groups[1] == 1 && n->groups[2] == 1 &&
           n->storage == 2 && g_dispatch_sources[k].n == 2;
}
static VkDeviceSize prefix_start(unsigned k) {
    return CRUMB_N * (4 + WATCH_WORDS) + k * PREFIX_STRIDE;
}
static void prefix_copy(VkCommandBuffer cb, unsigned k, int after) {
    VkDeviceSize dst = g_crumb_buf.off + 4 * prefix_start(k);
    for (unsigned i = 0; i < 2; i++) {
        const crumb_range *r = &g_dispatch_sources[k].range[i];
        unsigned len = prefix_words(r);
        if (!len) continue;
        VkBufferCopy c = {r->off, dst + 4 * PREFIX_WORDS * (2 * i + after), len * 4};
        vk.vkCmdCopyBuffer(cb, r->buf, g_crumb_buf.buf, 1, &c);
    }
}
static void prefix_uniforms(VkCommandBuffer cb, unsigned k, const VkWriteDescriptorSet *writes, uint32_t count,
                            VkBuffer sink, VkDeviceSize sink_off) {
    dispatch_watch *w = &g_watch[k];
    w->tapped = 0;
    for (unsigned j = 0; j < g_ntaps; j++) {
        prefix_tap t = g_taps[j];
        for (uint32_t i = 0; i < count; i++) {
            if (writes[i].descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || writes[i].dstBinding != t.binding) continue;
            const VkDescriptorBufferInfo *b = writes[i].pBufferInfo;
            if (!b || !b->buffer || b->buffer == g_crumb_buf.buf || (b->buffer == sink && b->offset == sink_off) ||
                (b->offset & 3) || b->range == UINT64_MAX || b->range > UINT64_MAX - b->offset ||
                t.offset >= b->range || b->range - t.offset < 4) break;
            VkBufferCopy c = {b->offset + t.offset, g_crumb_buf.off + 4 * (prefix_start(k) + 4 * PREFIX_WORDS + j), 4};
            vk.vkCmdCopyBuffer(cb, b->buffer, g_crumb_buf.buf, 1, &c);
            w->tapped |= 1u << j;
            break;
        }
    }
}
// Level 5. Keep recent buffer operations on the recorder only. The next
// marker bounds the recording interval, not the point of GPU completion.
typedef struct {
    VkBuffer buf;
    VkDeviceSize off, bytes;
    uint64_t pages, segments;
    uint32_t next;
    const char *op;
} prefix_transfer;
static prefix_transfer *g_transfers;
static unsigned g_transfer_at, g_transfer_n;
__attribute__((visibility("hidden"))) void prefix_transfer_note(VkBuffer b, VkDeviceSize off, VkDeviceSize bytes, const char *op) {
    if (!g_transfers || !b || bytes < 4 || off > UINT64_MAX - bytes || g_crumb_id == UINT32_MAX) return;
    g_transfers[g_transfer_at++ % CRUMB_N] =
        (prefix_transfer){b, off, bytes, nvn_sparse_gen(), vka_mem_gen(), g_crumb_id + 1, op};
    if (g_transfer_n < CRUMB_N) g_transfer_n++;
}

// Missing runs have no guaranteed Vulkan destination. Compare the skipped
// suffix in guest coordinates only. Even equal generation samples cannot
// prove allocation identity, completion or the contents of either range.
enum { PREFIX_DROP_N = 256 };
typedef struct {
    uint64_t dst, bytes, pages, segments;
    uint32_t next, missing;
    const char *op;
} prefix_drop;
static struct {
    uint64_t guest[CRUMB_N][2];
    prefix_drop ring[PREFIX_DROP_N];
    unsigned at, n;
} *g_drops;
static void prefix_dropped(uint64_t dst, uint64_t bytes, const char *op, unsigned missing) {
    if (!g_drops || !dst || !bytes || dst > UINT64_MAX - bytes || g_crumb_id == UINT32_MAX) return;
    g_drops->ring[g_drops->at++ % PREFIX_DROP_N] =
        (prefix_drop){dst, bytes, nvn_sparse_gen(), vka_mem_gen(), g_crumb_id + 1, missing, op};
    if (g_drops->n < PREFIX_DROP_N) g_drops->n++;
}
// Only an actual abandonment belongs here. A failed staging allocation
// may still emit the entire update through vkCmdUpdateBuffer.
__attribute__((visibility("hidden"))) void prefix_update_drop(uint64_t dst, uint64_t n, uint64_t issued, const char *op) {
    if (g_crumb_lv == 6 && dst && issued < n && dst <= UINT64_MAX - n)
        prefix_dropped(dst + issued, n - issued, op, 2);
}
static void prefix_dropped_history(uint32_t id, unsigned which, unsigned origin, unsigned byte,
                                   const volatile uint32_t *m) {
    if (!g_drops || which >= 2 || !id || id > g_crumb_id) return;
    unsigned k = id % CRUMB_N;
    uint64_t base = g_drops->guest[k][which], rel = (uint64_t)origin + byte;
    const dispatch_watch *w = &g_watch[k];
    const crumb_range *r = &g_dispatch_sources[k].range[which];
    if (!base || r->size < 4 || rel > r->size - 4 || base > UINT64_MAX - r->size) return;
    uint64_t word = base + rel;
    unsigned found = 0, changed = 0;
    for (unsigned i = 0; i < g_drops->n; i++) {
        const prefix_drop *d = &g_drops->ring[(g_drops->at - 1 - i) % PREFIX_DROP_N];
        if (d->next > id || g_crumb_id - d->next >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) ||
            m[d->next % CRUMB_N] != d->next || d->dst >= word + 4 || word >= d->dst + d->bytes) continue;
        uint64_t lo = word > d->dst ? word : d->dst, hi = word + 4 < d->dst + d->bytes ? word + 4 : d->dst + d->bytes;
        int different = d->pages != w->pages || d->segments != w->segments;
        changed += different;
        if (++found <= 4)
            VRED("dispatch input %u byte %u droppedGuestOnly %s missing %s beforeMarker %u skippedBytes %llu overlap %u globalGenerationDiff %d",
                 id, byte, d->op, d->missing == 1 ? "src" : d->missing == 2 ? "dst" : "both", d->next,
                 (unsigned long long)d->bytes, (unsigned)(hi - lo), different);
    }
    VRED("dispatch input %u byte %u skippedGuestMatches %u globalGenerationDiff %u retainedDrops %u",
         id, byte, found, changed, g_drops->n);
}

static void prefix_binding(unsigned id, unsigned i, uint32_t binding) {
    const uint64_t *p = g_watch[id % CRUMB_N].meta[i];
    VRED("dispatch input %u binding %u captured %u kind %u ok %u translated %u changed %u requested %llu actual %llu pageBefore %llu pageAfter %llu",
         id, binding, (unsigned)!!p[0], (unsigned)(p[0] >> 8) & 255, (unsigned)p[0] & 1, (unsigned)(p[0] >> 1) & 1,
         (unsigned)(p[0] >> 4) & 1, (unsigned long long)p[1], (unsigned long long)p[2],
         (unsigned long long)p[3], (unsigned long long)p[4]);
    if (p[5]) VRED("dispatch storage history %u binding %u exact prior writable fallback %s at %u shader %016llx binding %u page %llu %s",
                   id, binding, ((p[7] >> 32) & 15) == 4 ? "null" : "sink", (unsigned)p[5], (unsigned long long)p[6],
                   (unsigned)p[7], (unsigned long long)p[3], (p[7] >> 36) ? "indirect-unknown" : "direct");
}

// Read only the existing captures. An overlap is a candidate, not a
// write. A changed mapping or a missing end marker weakens the evidence.
static void prefix_history(uint32_t id, unsigned which, unsigned origin, const volatile uint32_t *m,
                           unsigned byte, uint32_t value) {
    unsigned k = id % CRUMB_N;
    const crumb_range *r = &g_dispatch_sources[k].range[which];
    const dispatch_watch *now = &g_watch[k];
    VkDeviceSize off = r->off + origin + byte;
    prefix_dropped_history(id, which, origin, byte, m);
    unsigned active = 0, unstable = 0, sampled = 0, changes = 0, omitted = 0, transfers = 0, shown[2][5] = {0};
    unsigned starts[2][3] = {0}, related = 0, writes = 0, observed = 0;
    for (unsigned i = 0; i < g_transfer_n; i++) {
        const prefix_transfer *t = &g_transfers[(g_transfer_at - 1 - i) % CRUMB_N];
        if (t->buf != r->buf || off < t->off || off - t->off > t->bytes - 4 ||
            t->next > id || g_crumb_id - t->next >= CRUMB_N - 1 || m[t->next % CRUMB_N] != t->next) continue;
        if (++transfers <= 4)
            VRED("dispatch input %u byte %u transfer %s beforeMarker %u relative %llu bytes %llu generationEqual %d",
                 id, byte, t->op, t->next, (unsigned long long)(off - t->off), (unsigned long long)t->bytes,
                 t->pages == now->pages && t->segments == now->segments);
    }
    const uint32_t *lim = V.props.limits.maxComputeWorkGroupCount;
    for (uint32_t back = 2; back < CRUMB_N && back < id; back++) {
        uint32_t prev = id - back, slot = prev % CRUMB_N, end = (prev + 1) % CRUMB_N;
        if (g_crumb_id - prev >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) || m[slot] != prev ||
            g_crumb[slot].kind != CR_DISPATCH || m[end] != prev + 1 || g_crumb[end].kind != CR_DISPATCH_END ||
            g_crumb[slot].key != g_crumb[end].key) continue;
        const crumb_source *s = &g_dispatch_sources[slot];
        const vka_dispatch_note *n = &g_dispatch_notes[slot];
        if (n->indirect > 2 || (n->indirect && !s->buf)) continue;
        const volatile uint32_t *g = n->indirect ? m + CRUMB_N + slot * 3 : n->groups;
        int empty = !g[0] || !g[1] || !g[2];
        if ((empty && (g_crumb_lv < 6 || byte)) || g[0] > lim[0] || g[1] > lim[1] || g[2] > lim[2] ||
            (!n->indirect && (g[0] > INT32_MAX || g[1] > INT32_MAX || g[2] > INT32_MAX))) continue;
        omitted += s->omitted;
        const dispatch_watch *w = &g_watch[slot];
        int same = w->pages == now->pages && w->segments == now->segments;
        for (unsigned i = 0; i < s->n; i++) {
            const crumb_range *a = &s->range[i];
            if (a->buf != r->buf || off < a->off || a->size < 4 || off - a->off > a->size - 4) continue;
            VkDeviceSize rel = off - a->off;
            const volatile uint32_t *p = NULL;
            unsigned step = 0;
            if (prefix_pair(slot) && !(rel & 3) && rel / 4 < prefix_words(a)) {
                p = m + prefix_start(slot) + 2 * i * PREFIX_WORDS + rel / 4;
                step = PREFIX_WORDS;
            }
            for (unsigned j = 0; !p && j < w->count; j++) {
                watch_record rec = w->records[j];
                if (s->range[rec.range].buf != a->buf || off < rec.off || off - rec.off > 8 || ((off - rec.off) & 3)) continue;
                p = m + CRUMB_N * 4 + slot * WATCH_WORDS + 6 * j + (off - rec.off) / 4;
                step = 3;
            }
            uint32_t before = p ? p[0] : 0, after = p ? p[step] : 0;
            int changed = before != after;
            if (g_crumb_lv >= 6 && !byte) {
                if (!rel && a->intent <= 2 && ++starts[empty][a->intent] <= 12)
                    VRED("dispatch origin %u prior %u shader %016llx binding %u intent %u empty %d groups %u,%u,%u indirect %u size %llu fallback %u first %u generationEqual %d sampled %d before %u after %u",
                         id, prev, (unsigned long long)g_crumb[slot].key, a->binding, a->intent, empty,
                         g[0], g[1], g[2], n->indirect, (unsigned long long)a->size, n->fallback, n->first,
                         same, p != NULL, before, after);
                if (rel && a->intent == 2 && ++related <= 8)
                    VRED("dispatch origin %u broad %u shader %016llx binding %u relative %llu size %llu empty %d generationEqual %d",
                         id, prev, (unsigned long long)g_crumb[slot].key, a->binding, (unsigned long long)rel,
                         (unsigned long long)a->size, empty, same);
                if (a->intent == 2 && !empty) { ++writes; observed += p != NULL; }
            }
            if (empty) continue;
            active++;
            unstable += !same;
            sampled += p != NULL;
            changes += changed;
            if (++shown[same][p ? 1 + changed + 2 * (after == value) : 0] > (same ? 4 : 1)) continue;
            VRED("dispatch input %u byte %u prior %u shader %016llx binding %u relative %llu groups %u,%u,%u generationEqual %d sampled %d changed %d afterMatches %d",
                 id, byte, prev, (unsigned long long)g_crumb[slot].key, a->binding, (unsigned long long)rel,
                 g[0], g[1], g[2], same, p != NULL, changed, p && after == value);
            if (p) VRED("dispatch input %u byte %u prior %u before %u after %u", id, byte, prev, before, after);
        }
    }
    if (g_crumb_lv >= 6 && !byte)
        VRED("dispatch origin %u exact unknown %u read %u writable %u emptyUnknown %u emptyRead %u emptyWritable %u broadWritable %u activeWritable %u sampledWritable %u",
             id, starts[0][0], starts[0][1], starts[0][2], starts[1][0], starts[1][1], starts[1][2], related, writes, observed);
    VRED("dispatch input %u byte %u activeRanges %u sampled %u changed %u differentGeneration %u omitted %u transfers %u retained %u",
         id, byte, active, sampled, changes, unstable, omitted, transfers, g_transfer_n);
}

// Compare earlier completed uses of the same shader and pair of bindings.
// The shader may still use a different mode or backing allocation.
static void prefix_neighbors(uint32_t id, unsigned which, unsigned output, const volatile uint32_t *m) {
    if (g_ntaps < 2 || g_taps[1].mask >= PREFIX_WORDS * 4) return;
    unsigned k = id % CRUMB_N, count = 0, high = 0, over = 0, zeros = 0, examples[2] = {0};
    if (!(g_watch[k].tapped & 2) || (m[prefix_start(k) + 4 * PREFIX_WORDS + 1] & g_taps[1].mask) != output) return;
    const crumb_source *cur = &g_dispatch_sources[k];
    for (uint32_t back = 2; back < CRUMB_N && back < id; back++) {
        uint32_t prev = id - back, slot = prev % CRUMB_N, end = (prev + 1) % CRUMB_N;
        if (g_crumb_id - prev >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) || m[slot] != prev ||
            g_crumb[slot].kind != CR_DISPATCH || m[end] != prev + 1 || g_crumb[end].kind != CR_DISPATCH_END ||
            g_crumb[slot].key != g_crumb[end].key || g_crumb[slot].key != g_crumb[k].key ||
            !prefix_pair(slot) || (g_watch[slot].tapped & 3) != 3) continue;
        const crumb_range *a = &g_dispatch_sources[slot].range[which], *b = &g_dispatch_sources[slot].range[1-which];
        if (cur->range[which].binding != a->binding || cur->range[1-which].binding != b->binding) continue;
        const volatile uint32_t *p = m + prefix_start(slot);
        unsigned x = p[4 * PREFIX_WORDS] & g_taps[0].mask, y = p[4 * PREFIX_WORDS + 1] & g_taps[1].mask;
        if (((x | y) & 3) || x/4 >= prefix_words(a) || y/4 + 2 >= prefix_words(b)) continue;
        if (a->buf == b->buf && a->off + x < b->off + y + 12 && b->off + y < a->off + x + 4) continue;
        uint32_t n = p[2 * which * PREFIX_WORDS + x/4];
        const volatile uint32_t *xyz = p + (3 - 2 * which) * PREFIX_WORDS + y/4;
        if (xyz[1] != 1 || xyz[2] != 1) continue;
        unsigned large = xyz[0] > V.props.limits.maxComputeWorkGroupCount[0];
        count++;
        high += n >> 31;
        over += large;
        zeros += !xyz[0];
        if (++examples[large] <= 2)
            VRED("dispatch input %u comparison %u origin %u first %u outputX %u", id, prev, x, n, xyz[0]);
    }
    VRED("dispatch input %u comparable %u topBit %u overLimit %u zero %u", id, count, high, over, zeros);
}

// Only report a completed interval around a storage prefix covering the
// failed argument. An unchanged word cannot rule out a same-value store.
static void prefix_report(uint32_t prev, unsigned k, const crumb_source *target,
                          const volatile uint32_t *m, const volatile uint32_t *groups,
                          int stable, unsigned shown_by_kind[2][2]) {
    const crumb_source *s = &g_dispatch_sources[k];
    const volatile uint32_t *base = m + prefix_start(k);
    for (unsigned i = 0; i < 2; i++) {
        const crumb_range *r = &s->range[i];
        unsigned len = prefix_words(r);
        if (len < 3 || r->buf != target->buf || r->off > target->off) continue;
        VkDeviceSize d = target->off - r->off;
        if ((d & 3) || d / 4 > len - 3) continue;
        const volatile uint32_t *a = base + 2 * i * PREFIX_WORDS + d / 4, *b = a + PREFIX_WORDS;
        int diff = a[0] != b[0] || a[1] != b[1] || a[2] != b[2];
        int match = b[0] == groups[0] && b[1] == groups[1] && b[2] == groups[2];
        // A recent reuse of the range must not bury an older stable match.
        if (++shown_by_kind[stable && match][diff] > 4) continue;
        VRED("dispatch prefix %u shader %016llx binding %u relative %u changed %d afterMatches %d generationEqual %d before %u,%u,%u after %u,%u,%u",
             prev, (unsigned long long)g_crumb[k].key, r->binding, (unsigned)d, diff, match, stable,
             a[0], a[1], a[2], b[0], b[1], b[2]);
        const crumb_range *peer = &s->range[1-i];
        if (!match || !stable) continue;
        for (unsigned j = 0; j < g_ntaps; j++) if (g_watch[k].tapped & (1u << j))
            VRED("dispatch prefix %u uniform %u byte %u mask %u value %u", prev, g_taps[j].binding,
                 g_taps[j].offset, g_taps[j].mask, base[4 * PREFIX_WORDS + j] & g_taps[j].mask);
        unsigned words = prefix_words(peer);
        if (!words || (r->buf == peer->buf && r->off < peer->off + 4 * words && peer->off < r->off + 4 * len)) continue;
        const volatile uint32_t *p = base + 2 * (1-i) * PREFIX_WORDS;
        // A small masked byte offset selected by the first probe can
        // identify the counter origin even when the counter stays intact.
        if ((g_watch[k].tapped & 1) && g_taps[0].mask < 4 * PREFIX_WORDS) {
            uint32_t origin = base[4 * PREFIX_WORDS] & g_taps[0].mask;
            unsigned j = origin / 4;
            int history = diff;
            if (history && !(origin & 3) && j < words) {
                prefix_binding(prev, i, r->binding);
                prefix_binding(prev, 1-i, peer->binding);
                prefix_history(prev, 1-i, origin, m, 0, p[j]);
                if (j + 10 < words) prefix_history(prev, 1-i, origin, m, 40, p[j+10]);
                prefix_neighbors(prev, 1-i, (unsigned)d, m);
            }
            if (!(origin & 3) && j + 10 < words)
                VRED("dispatch prefix %u peer %u counterOrigin %u first %u second %u byte40 %u",
                     prev, peer->binding, origin, p[j], p[j+1], p[j+10]);
            else if (!(origin & 3) && j + 1 < words)
                VRED("dispatch prefix %u peer %u counterOrigin %u first %u second %u",
                     prev, peer->binding, origin, p[j], p[j+1]);
        }
        if (!diff && !(g_watch[k].tapped & 1)) continue;
        unsigned shown = 0;
        for (unsigned j = 0; j < words && shown < 6; j++) {
            if (!p[j] || p[j + PREFIX_WORDS]) continue;
            VRED("dispatch prefix %u peer %u byte %u cleared %u", prev, peer->binding, j * 4, p[j]);
            shown++;
        }
        // Identify counter candidates including unmodified values. Report
        // arithmetic matches only, across power-of-two workload sizes.
        for (unsigned j = 0, n = 0; j < words && n < 4; j++) {
            uint32_t x = p[j];
            for (unsigned shift = 0; x && shift <= 10; shift++) {
                if (1 + ((x - 1) >> shift) != groups[0]) continue;
                VRED("dispatch prefix %u peer %u byte %u value %u roundedBy %u", prev, peer->binding, j * 4, x, 1u << shift);
                n++;
                break;
            }
        }
    }
}

static void watch_copy(VkCommandBuffer cb, unsigned slot, int after) {
    const dispatch_watch *w = &g_watch[slot];
    int pair = prefix_pair(slot);
    if (!w->count && !pair) return;
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
    if (pair) prefix_copy(cb, slot, after);
    VkDeviceSize base = g_crumb_buf.off + CRUMB_N * 16 + slot * WATCH_WORDS * 4;
    for (unsigned j = 0; j < w->count; j++) {
        watch_record rec = w->records[j];
        VkBuffer buf = g_dispatch_sources[slot].range[rec.range].buf;
        VkBufferCopy region = {rec.off, base + j * 24 + after * 12, 12};
        vk.vkCmdCopyBuffer(cb, buf, g_crumb_buf.buf, 1, &region);
    }
}
// An identical before/after sample can also mean a same-value store.
// Map versions are global. A change downgrades evidence even for a harmless remap.
static void watch_report(uint32_t id, const volatile uint32_t *m, const volatile uint32_t *groups) {
    const crumb_source *target = &g_dispatch_sources[id % CRUMB_N];
    const dispatch_watch *now = &g_watch[id % CRUMB_N];
    unsigned sampled = 0, changed = 0, equal = 0, unstable = 0, clipped = 0, unchanged = 0, prefix_shown[2][2] = {0};
    for (uint32_t back = 2; back < CRUMB_N && back < id; back++) {
        uint32_t prev = id - back, k = prev % CRUMB_N, end = (prev + 1) % CRUMB_N;
        if (g_crumb_id - prev >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) || m[k] != prev || g_crumb[k].kind != CR_DISPATCH ||
            m[end] != prev + 1 || g_crumb[end].kind != CR_DISPATCH_END || g_crumb[k].key != g_crumb[end].key) continue;
        const dispatch_watch *w = &g_watch[k];
        if (prefix_pair(k))
            prefix_report(prev, k, target, m, groups, w->pages == now->pages && w->segments == now->segments,
                          prefix_shown);
        clipped += w->clipped;
        for (unsigned j = 0; j < w->count; j++) {
            watch_record rec = w->records[j];
            const crumb_range *r = &g_dispatch_sources[k].range[rec.range];
            if (r->buf != target->buf || rec.off != target->off) continue;
            const volatile uint32_t *a = m + CRUMB_N * 4 + k * WATCH_WORDS + 6 * j;
            int diff = a[0] != a[3] || a[1] != a[4] || a[2] != a[5];
            int match = a[3] == groups[0] && a[4] == groups[1] && a[5] == groups[2];
            int stable = w->pages == now->pages && w->segments == now->segments;
            sampled++;
            changed += diff;
            equal += match;
            unstable += !stable;
            if ((diff && changed <= 8) || (!diff && unchanged++ < 2))
                VRED("dispatch watch %u shader %016llx binding %u relative %llu changed %d afterMatches %d generationEqual %d before %u,%u,%u after %u,%u,%u",
                    prev, (unsigned long long)g_crumb[k].key, r->binding, (unsigned long long)(rec.off - r->off),
                    diff, match, stable, a[0], a[1], a[2], a[3], a[4], a[5]);
        }
    }
    VRED("dispatch watched %u sampled %u changed %u afterMatches %u generationChanges %u clippedScans %u",
        id, sampled, changed, equal, unstable, clipped);
}


int vka_crumbs_level(void) {
    if (g_crumb_lv < 0) {
        const char *e = getenv("DM_VK_CRUMBS"); int lv = e && *e ? atoi(e) : 0;
        if (lv >= 5) prefix_parse(e);
        if (lv >= 4) {
            g_watch = calloc(CRUMB_N, sizeof *g_watch);
            if (!g_watch || !vka_static(CRUMB_N * (16 + WATCH_WORDS * 4 + (lv >= 5 ? PREFIX_STRIDE * 4 : 0)
                )
                , 4, &g_crumb_buf)) {
                free(g_watch);
                g_watch = NULL;
                VLOG("GPU dispatch watch unavailable, using level 3");
                lv = 3;
            }
        }
        if (lv >= 5) {
            g_transfers = calloc(CRUMB_N, sizeof *g_transfers);
            g_drops = calloc(1, sizeof *g_drops);
        }
        if (lv > 0 && lv < 4 && !vka_static(CRUMB_N * (lv >= 3 ? 16 : 4), 4, &g_crumb_buf)) {
            VLOG("GPU breadcrumbs: allocation failed (DM_VK_CRUMBS=%d)", lv);
            lv = 0;
        }
        if (lv > 0) { memset(g_crumb_buf.ptr, 0, CRUMB_N * 4); VLOG("GPU breadcrumbs: level %d (%s; DM_VK_CRUMBS)", lv, lv >= 2 ? "each part, dispatch and render pass" : "each part of a submission"); }
        g_crumb_lv = lv;
    }
    return g_crumb_lv;
}
// On proprietary Adreno a fill shorter than 64 KiB can leave every word stale at
// a nonzero 64 KiB boundary. Write the first word inline and fill the disjoint tail.
static void fill_range(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t value) {
    if (V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY && o && !(o & 65535) && n < 65536) {
        vk.vkCmdUpdateBuffer(cb, b, o, sizeof value, &value);
        o += sizeof value;
        n -= sizeof value;
    }
    if (n) vk.vkCmdFillBuffer(cb, b, o, n, value);
}
void vka_crumb(VkCommandBuffer cb, int kind, uint64_t key) {   // outside a render pass (a fill may not be in one)
    if (!cb || vka_hung() || vka_crumbs_level() < (kind == CR_DISPATCH || kind == CR_PASS_END ? 2 : 1)) return;
    if (g_crumb_lv >= 4 && kind == CR_DISPATCH_END && g_crumb[g_crumb_id % CRUMB_N].kind == CR_DISPATCH &&
        g_crumb[g_crumb_id % CRUMB_N].key == key)
        watch_copy(cb, g_crumb_id % CRUMB_N, 1);
    uint32_t id = ++g_crumb_id;
    if (!id) {
        if (g_drops) g_drops->n = 0;
        id = ++g_crumb_id;
    }
    unsigned k = (g_slot_i - 1) % NSLOT;
    g_crumb[id % CRUMB_N] = (crumb_t){g_cur_fence ? g_cur_fence : g_crumb_fence, S.serial, key, g_job_frame_set ? g_job_frame : g_frame, (uint32_t)kind, g_slot_parts[k]};
    VkMemoryBarrier b0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b0, 0, NULL, 0, NULL);
    fill_range(cb, g_crumb_buf.buf, g_crumb_buf.off + (VkDeviceSize)(id % CRUMB_N) * 4, 4, id);
    VkMemoryBarrier b1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    // Level 3 orders the next commands after the marker too. This changes timing.
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT |
                            (g_crumb_lv >= 3 ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : 0), 0, 1, &b1, 0, NULL, 0, NULL);
}
void vka_dispatch_crumb(VkCommandBuffer cb, uint64_t key, VkBuffer ib, VkDeviceSize io, vka_dispatch_note note, const VkWriteDescriptorSet *writes, uint32_t count, VkBuffer sink, VkDeviceSize sink_off) {
    if (!cb || vka_hung() || g_crumb_lv < 3) return;
    uint32_t id = g_crumb_id + 1;
    if (!id) id = 1;
    unsigned slot = id % CRUMB_N;
    crumb_source *src = &g_dispatch_sources[slot];
    src->buf = ib;
    src->off = io;
    src->n = src->omitted = 0;
    for (uint32_t i = 0; i < count; i++) {
        const VkWriteDescriptorSet *w = &writes[i];
        if (w->descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) continue;
        const VkDescriptorBufferInfo *b = w->pBufferInfo;
        note.storage++;
        if (!b || !b->buffer || (b->buffer == sink && b->offset == sink_off)) {
            if (!note.fallback++) note.first = w->dstBinding + 1;
        } else {
            if (src->n < CRUMB_RANGES) {
                extern unsigned vka_cs_intent(const VkWriteDescriptorSet *, uint32_t);
                unsigned intent = g_crumb_lv >= 6 ? vka_cs_intent(w, i) : 0;
                src->range[src->n++] = (crumb_range){b->buffer, b->offset, b->range, w->dstBinding, intent};
            } else src->omitted++;
            if (b->range && b->range <= UINT32_MAX && (!note.smallest || b->range < note.smallest))
                note.smallest = (uint32_t)b->range;
        }
    }
    g_dispatch_notes[slot] = note;
    if (g_crumb_lv >= 4) {
        dispatch_watch *w = &g_watch[slot];
        watch_collect(w, src);
        if (g_crumb_lv >= 6 && !prefix_pair(slot)) watch_starts(w, src);
        if (w->count && (w->pages != nvn_sparse_gen() || w->segments != vka_mem_gen())) {
            w->count = 0;
            w->clipped = 1;
        }
        watch_copy(cb, slot, 0);
        if (prefix_pair(slot)) {
            extern int vka_compute_ssbo_meta(uint32_t, uint64_t [8], uint64_t *);
            for (unsigned j = 0; j < 2; j++)
                vka_compute_ssbo_meta(src->range[j].binding, w->meta[j], g_drops ? &g_drops->guest[slot][j] : NULL);
            prefix_uniforms(cb, slot, writes, count, sink, sink_off);
        }
    }
    if (note.indirect) {
        // Read the actual GPU argument source, including a gathered record. The
        // following marker orders this copy before its fill, then both to host.
        VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                             .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
        VkBufferCopy region = {io, g_crumb_buf.off + CRUMB_N * 4 + slot * 12, 12};
        vk.vkCmdCopyBuffer(cb, ib, g_crumb_buf.buf, 1, &region);
    }
    if (g_crumb_lv >= 5 && note.fallback &&
        (note.indirect || ((int32_t)note.groups[0] > 0 && (int32_t)note.groups[1] > 0 && (int32_t)note.groups[2] > 0))) {
        extern void vka_cs_missing_record(uint64_t, uint32_t, uint32_t);
        vka_cs_missing_record(key, id, note.indirect);
    }
    vka_crumb(cb, CR_DISPATCH, key);
}
// A descriptor covering the record does not establish a write. Only match
// the same buffer, and report relative offsets, never handles or addresses.
static void crumb_sources(uint32_t id, const volatile uint32_t *m, const volatile uint32_t *groups) {
    const uint32_t *lim = V.props.limits.maxComputeWorkGroupCount;
    const crumb_source *target = &g_dispatch_sources[id % CRUMB_N];
    int gathered = g_dispatch_notes[id % CRUMB_N].indirect == 2;
    enum { NONZERO, UNKNOWN, ZERO_WORK, SAME, SHOW = 8, OLDER = 4, RECENT = 128 };
    struct hit { uint32_t id, binding, xyz, rank; uint64_t key, delta; } top[SHOW], history[OLDER];
    // On an invalid count also look beyond recent overlaps. Buffers often
    // include unrelated records. Keep a few earlier active ranges closest
    // to the argument at their start, without displacing recent results.
    int exceeds = groups[0] > lim[0] || groups[1] > lim[1] || groups[2] > lim[2];
    uint32_t window = exceeds ? CRUMB_N : RECENT;
    unsigned older_seen = 0, older_omitted = 0, older_active = 0, kept = 0;
    unsigned seen = 0, matches = 0, omitted = 0, shown = 0, counts[4] = {0};
    for (uint32_t back = 0; !gathered && back < window && back < id; back++) {
        uint32_t prev = id - back, slot = prev % CRUMB_N;
        if (g_crumb_id - prev >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) || m[slot] != prev || g_crumb[slot].kind != CR_DISPATCH) continue;
        const crumb_source *s = &g_dispatch_sources[slot];
        int older = back >= RECENT;
        if (older) { older_omitted += s->omitted; older_seen++; }
        else { omitted += s->omitted; seen++; }
        // Only a reached indirect marker has a GPU copy. Direct groups live in
        // the CPU note. Out-of-limit counts are not evidence of launchable work.
        const vka_dispatch_note *n = &g_dispatch_notes[slot];
        unsigned rank = back ? UNKNOWN : SAME;
        if (back && s->n && (!n->indirect || (n->indirect <= 2 && s->buf))) {
            const volatile uint32_t *g = n->indirect ? m + CRUMB_N + slot * 3 : n->groups;
            uint32_t x = g[0], y = g[1], z = g[2];
            if (!x || !y || !z) rank = ZERO_WORK;
            else if (x <= lim[0] && y <= lim[1] && z <= lim[2] &&
                     (n->indirect || (x <= INT32_MAX && y <= INT32_MAX && z <= INT32_MAX))) rank = NONZERO;
        }
        for (unsigned i = 0; i < s->n; i++) {
            const crumb_range *r = &s->range[i];
            if (r->buf != target->buf || r->off > target->off) continue;
            VkDeviceSize delta = target->off - r->off;
            if (delta >= r->size || r->size - delta < 4) continue;
            if (older) {
                if (rank != NONZERO) continue;
                older_active++;
                unsigned pos = kept;
                while (pos && history[pos - 1].delta > delta) {
                    if (pos < OLDER) history[pos] = history[pos - 1];
                    pos--;
                }
                if (pos < OLDER) {
                    history[pos] = (struct hit){prev, r->binding, r->size - delta >= 12, rank, g_crumb[slot].key, delta};
                    if (kept < OLDER) kept++;
                }
                continue;
            }
            matches++;
            counts[rank]++;
            // Stable for equal ranks, retaining newest markers first.
            unsigned pos = shown;
            while (pos && top[pos - 1].rank > rank) {
                if (pos < SHOW) top[pos] = top[pos - 1];
                pos--;
            }
            if (pos < SHOW) {
                top[pos] = (struct hit){prev, r->binding, r->size - delta >= 12, rank, g_crumb[slot].key, delta};
                if (shown < SHOW) shown++;
            }
        }
    }
    for (unsigned i = 0; i < shown; i++) {
        const struct hit *h = &top[i];
        VRED("dispatch range candidate %u %s shader %016llx binding %u relative %llu coversXYZ %u work %s",
             h->id, h->id == id ? "same" : "earlier", (unsigned long long)h->key, h->binding,
             (unsigned long long)h->delta, h->xyz, h->rank == NONZERO ? "nonzero" :
             h->rank == UNKNOWN ? "unknown" : h->rank == ZERO_WORK ? "zero" : "same");
    }
    if (exceeds && !gathered) {
        if (g_crumb_lv >= 4) watch_report(id, m, groups);
        for (unsigned i = 0; i < kept; i++) {
            const struct hit *h = &history[i];
            VRED("dispatch older %u shader %016llx binding %u relative %llu coversXYZ %u",
                 h->id, (unsigned long long)h->key, h->binding, (unsigned long long)h->delta, h->xyz);
        }
        VRED("dispatch history %u olderMarkers %u olderOmitted %u olderActive %u", id, older_seen, older_omitted, older_active);
    }
    VRED("dispatch source %u %s limits %u,%u,%u exceeds %u markers %u rangesOmitted %u matches %u same %u zero %u unknown %u earlierNonzero %u",
         id, gathered ? "gathered" : "single", lim[0], lim[1], lim[2],
         (unsigned)exceeds, seen, omitted, matches,
         counts[SAME], counts[ZERO_WORK], counts[UNKNOWN], counts[NONZERO]);
}
static void crumb_line(const char *what, uint32_t id) {
    static const char *const kn[] = {"?", "part start", "part end", "before a dispatch of", "after a render pass of", "past the GPU wait for the CPU of gate", "after a dispatch of"};
    const crumb_t *c = &g_crumb[id % CRUMB_N]; char k[48] = "";
    if (c->kind == CR_DISPATCH || c->kind == CR_DISPATCH_END) snprintf(k, sizeof k, " %016llx", (unsigned long long)c->key);
    else if (c->kind == CR_PASS_END) snprintf(k, sizeof k, " %ux%u", (unsigned)(c->key >> 32), (unsigned)c->key);
    else if (c->kind == CR_GATE) snprintf(k, sizeof k, " %llu", (unsigned long long)c->key);
    VRED("GPU hang: breadcrumb %u (%s): %s%s, submission %llu (queue serial %llu, frame %llu), part %u", id, what, c->kind < 7 ? kn[c->kind] : "?", k,
         (unsigned long long)c->fence, (unsigned long long)c->q, (unsigned long long)c->frame, c->part);
    if (g_crumb_lv >= 3 && c->kind == CR_DISPATCH) {
        unsigned slot = id % CRUMB_N;
        const vka_dispatch_note *n = &g_dispatch_notes[slot];
        const volatile uint32_t *m = (const volatile uint32_t *)g_crumb_buf.ptr;
        if (m[slot] != id) return;  // no evidence the copy completed
        const volatile uint32_t *g = n->indirect ? m + CRUMB_N + slot * 3 : n->groups;
        VRED("GPU dispatch crumb %u %s groups %u,%u,%u spill %u storage %u fallback %u firstBindingPlusOne %u minBoundBytes %u",
             id, n->indirect ? "indirect" : "direct", g[0], g[1], g[2], n->spill, n->storage, n->fallback, n->first, n->smallest);
        if (n->indirect) crumb_sources(id, m, g);
    }
}
void vka_crumbs_dump(void) {
    if (g_crumb_lv <= 0 || !g_crumb_id) return;
    const volatile uint32_t *m = (const volatile uint32_t *)g_crumb_buf.ptr; uint32_t last = 0, lo = g_crumb_id >= CRUMB_N ? g_crumb_id - CRUMB_N + 2 : 1;
    // A fault can interrupt the next marker between staging its metadata and publishing its ID.
    if (g_crumb_id == UINT32_MAX) lo++;
    for (uint32_t i = 0; i < CRUMB_N; i++) { uint32_t v = m[i]; if (v >= lo && v <= g_crumb_id && v > last) last = v; }
    VRED("GPU hang: breadcrumbs (DM_VK_CRUMBS=%d): the GPU wrote up to %u of %u recorded; the fault lies after the last one written", g_crumb_lv, last, g_crumb_id);
    for (uint32_t i = last > 4 ? last - 4 : 1; i && i <= last && last; i++) if (i >= lo) crumb_line(i == last ? "the last written" : "written", i);
    for (uint32_t i = last + 1, n = 0; i && i <= g_crumb_id && n < 24; i++, n++) crumb_line(m[i % CRUMB_N] == i ? "written out of order" : "not reached", i);
}
static void chunk(void) {
    unsigned k = (g_slot_i - 1) % NSLOT;
    parts_peek(k);
    if (vka_hung() || g_nx >= NCHUNK) return;
    VkCommandBuffer next = (VkCommandBuffer)(uintptr_t)vksh_take(&g_part_free);
    if (!next) {
        vka_enc_sync();   // the pool: not while the encoder thread records into one of its command buffers
        if (vka_hung()) return;
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        if (vk.vkAllocateCommandBuffers(V.dev, &ai, &next)) { g_nx = NCHUNK; return; }
    }
    g_slot[k].x[g_nx++] = next; g_slot[k].nx = g_nx;
    // The part's bottom and the next part's top timestamps (the slot's queries were reset at the submission's start, in its first part)
    uint32_t part = g_slot_parts[k]; int ts = g_slot_ts[k] && part < NCHUNK + 1;
    part_arg pe = {g_cb, ts ? k * QPS + 2 * (part - 1) + 1 : UINT32_MAX, part_moves_take(), gate_take()}, pb = {next, ts ? k * QPS + 2 * part : UINT32_MAX, 0, 0};
    if (ts) { g_part_draws[k][part - 1] = (uint32_t)(g_stat_draws - g_chunk_d0); g_slot_parts[k] = part + 1; }
    if (VKA_ENV("DM_VK_PARTLOG", 0)) { char zb[400]; vka_rp_zstats(zb, sizeof zb);
        VLOG("part %u of the submission of frame %llu ended at %.3f s: %llu draws%s", part, (unsigned long long)g_frame, now_ns() / 1e9, (unsigned long long)(g_stat_draws - g_chunk_d0), zb); }
    vka_xfer_flush(g_cb, VKA_CONSUME_ALL);
    vka_gbar_settle(g_cb);   // a game barrier left pending (vka_gbar.c), in this part: it covers the parts after it
    vka_crumb(g_cb, CR_PART_END, 0);
    vka_up_flush(); vka_up_throttle();   // the upload batch goes first: the part may use what it made (vka_dev.c "Upload batches")
    vka_ind_check();   // DM_VK_IND_PEEK=4 (vka_draw.c): this part's indirect arguments, as the GPU will read them, after the parts before it are done
    // With the encoder the part's end, its submit and the next part's reset and begin are made on its thread, in order with the calls before: the replay thread goes on
    if (vka_enc_call(part_submit, &pe, sizeof pe)) { vka_enc_call(part_begin, &pb, sizeof pb); vka_enc_switch(next); }
    else { part_submit(&pe); part_begin(&pb); }
    vka_qtrace(QT_PART, S.serial, g_cur_fence, 0, part, 0, 0, 0, NULL);
    g_cb = next; vka_gbar_cb(g_cb);
    vka_draw_cb_switch(g_cb); vka_gp_part(g_cb);
    vka_crumb(g_cb, CR_PART_BEGIN, 0);
    g_chunk_d0 = g_stat_draws; g_chunk_j0 = vka_n_jobs; g_n_chunks++;
}
void vka_part_split(void) { if (g_cb) chunk(); }   // the work recorded so far goes to the GPU as a part of its own (vka_draw.c rp_begin, DM_VK_IND_PEEK=4); no pass may be open
// DM_VK_CHUNK_PASS=n (live; default 600, 0 = off): a pass that has had n draws in the part in progress is also ended there and the part submitted; the next draw opens it again over the
// same targets (loadOp LOAD, after the pass end's barrier), so its contents and the draws' order are kept. A pass of 1,700 draws whose GPU work (14-18 ms) only began after
// all of it was recorded then starts on the GPU while the rest is recorded. Donkey Kong Bananza's level (Adreno 840, DM_VK_GPUPROF): the extra splits cost no measurable GPU
// time (20.2-20.5 ms a frame with them, 20.8-21.0 without); with the GPU clock floor the GPU finished 6-10 ms after recording instead of 10-33
// DM_VK_CHUNK_IDLE=n (live; default 96, 0 = off): the GPU has finished everything handed to it while this submission is still being recorded, so the part in progress goes to it at
// the next pass boundary once it holds n draws, instead of at DM_VK_CHUNK's 600. While the GPU is busy nothing is cut: a smaller part would only wait behind the others
static int chunk_gpu_idle(void) {
    unsigned k = (g_slot_i - 1) % NSLOT; uint32_t np = g_slot_parts[k];
    if (vka_hung() || !g_slot_ts[k] || np > NCHUNK + 1) return 0;   // no timestamps: not known
    if (np < 2) return vka_tick_done() >= vka_tick_queued();            // nothing of this submission is handed over yet: the ones before it are done
    uint32_t q = 2 * (np - 2) + 1; uint64_t t = 0;
    int ready = !replay_query(qf.get, g_qp, k * QPS + q, 1, sizeof t, &t, 8, VK_QUERY_RESULT_64_BIT);
    return vkchunk_past(ready, t, g_cal_prev[k][q]);
}
static inline void chunk_check(void) {
    int gs = vka_gp_split();   // DM_VK_GPUPROF_SPLIT (vka_gprof.c): in the profiled frame a pass ends after every gs draws and opens again at the next one, with no new part
    if (gs > 0 && g_cb) {   // nd: draws in the open pass; ob: the draw about to come opens a pass (none open over its targets, or this split ended it)
        static uint64_t rp; static uint32_t nd; static int ob;
        if (vka_rp_open_for(&S.rt, S.has_rt)) {
            if (vka_n_rp != rp) { rp = vka_n_rp; nd = (uint32_t)ob; }   // a pass a draw opened holds that draw; one a clear opened holds none yet
            if (nd >= (uint32_t)gs) { vka_rp_end(); ob = 1; } else { nd++; ob = 0; }
        } else ob = 1;
    }
    if (!g_cb || g_nx >= NCHUNK) return;   // no part left: chunk() would do nothing and leave the draw count, so every later draw would end its pass
    uint64_t in = g_stat_draws - g_chunk_d0;
    if (g_chunk_draws > 0 && in >= (uint64_t)g_chunk_draws && vka_rp_split_ok(&S.rt, S.has_rt)) { vka_rp_end(); chunk(); return; }
    // DM_VK_CHUNK_FIRST=n (live, default 0 = as every part): the submission's first part needs n draws and dispatches, not DM_VK_CHUNK_IDLE's draws: nothing of the submission is handed over
    // yet, so all of its recording is the GPU's wait (Kirby Air Riders, 2026-12-25: idle for 7 ms of a 41 ms frame, with a frame's jobs recorded before its first draws)
    int idle = VKA_ENV("DM_VK_CHUNK_IDLE", 96), first = g_nx || idle <= 0 ? 0 : VKA_ENV("DM_VK_CHUNK_FIRST", 0);
    if (vkchunk_ask(first > 0 ? first : idle, in + (first > 0 ? vka_n_jobs - g_chunk_j0 : 0), g_nx, NCHUNK) && vka_rp_split_ok(&S.rt, S.has_rt) && chunk_gpu_idle()) { vka_rp_end(); chunk(); return; }
    int cp = VKA_ENV("DM_VK_CHUNK_PASS", 600);
    if (cp > 0 && in >= (uint64_t)cp && vka_rp_open_for(&S.rt, S.has_rt)) {
        uint32_t w = 0, h = 0; int dep = vka_rp_depth(&w, &h);
        if ((uint64_t)w * h >= (16ull << 20)) return;   // a 6400x6400 ink map costs ~400 MB to store and load on a tiler: never split it mid-pass for chunking
        if (VKA_ENV("DM_VK_PARTLOG", 0)) VLOG("part split inside a pass of %ux%u%s", w, h, dep ? " with depth" : "");
        vka_rp_end(); chunk();
    }
}
static uint64_t g_cur_fence;   // the fence of the submission being replayed, reserved before it (vka_worker.c); 0 = reserved at its commit
uint64_t vka_rp_fence(void) { return g_cur_fence ? g_cur_fence : vka_fence_last() + 1; }
static uint64_t g_last_tick;
uint64_t vka_rp_tick(void) { return g_last_tick; }
static uint64_t sub_commit(uint64_t reserved, int final);
uint64_t vka_rp_sub_commit(uint64_t reserved) { uint64_t t0 = now_ns(), f = sub_commit(reserved, 1); g_t_commit += now_ns() - t0; return f; }
// The worker's commit (final 0: the part of a submission before a GPU wait: its effects land once the GPU has run it, its fence ends with the last part)
uint64_t vka_rp_sub_commit_part(uint64_t reserved, int final) { uint64_t t0 = now_ns(), f = sub_commit(reserved, final); g_t_commit += now_ns() - t0; return f; }
static uint64_t sub_commit(uint64_t reserved, int final) {
    uint64_t fence = reserved ? reserved : vka_fence_next(), ends = final ? fence : 0; g_cur_fence = 0; g_last_tick = 0; g_crumb_fence = fence;
    {   // (diagnostic) g_post has no lock: one thread commits
        static _Atomic(void *) tp; void *me = __builtin_thread_pointer(), *was = NULL;
        if (!atomic_compare_exchange_strong(&tp, &was, me) && was != me) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("submission commit on another thread than the first (fence %llu)", (unsigned long long)fence); atomic_store(&tp, me); }
    }
    if (g_cb && vka_hung()) abandon_recording();
    if (g_rc_rec) { g_rc_subf[g_n_sub % 64].sub = g_n_sub; g_rc_subf[g_n_sub % 64].fence = fence; g_rc_rec = 0; }   // (rc_sub_done)
    vka_late_commit(fence);   // DM_VK_LATE_WRITE
    vka_draw_peek_commit(fence);   // DM_VK_SB_PEEK: this submission's storage buffers, read again once it has completed
    int tail = 0;   // counted for the tail floor (DM_VK_GPU_FLOOR_AUTO=2): given back by the span op when it completes
    if (g_cb && g_stat_draws > g_sub_draws0) { int vka_floor_tail_add(void); tail = vka_floor_tail_add(); post((pop){3, 0, (uint32_t)tail, 0, g_job_frame_set ? g_job_frame : g_frame}); }   // the frame's span at the end of this submission with draws (post_run)
    if (g_cb) {   // when its completion is processed: for the tick's measure (tick_sample) and DM_VK_TSCAL
        unsigned kc = (g_slot_i - 1) % NSLOT;
        if (g_slot_ts[kc]) post((pop){7, 0, 0, 0, 0, kc + 1});
        if (tscal()) { g_cal_on[kc] = 1; g_cal_draws[kc] = (uint32_t)(g_stat_draws - g_sub_draws0); g_cal_sig[kc] = 0; }
    }
    pop *ops = g_npost ? malloc((size_t)g_npost * sizeof *ops) : NULL; if (ops) memcpy(ops, g_post, (size_t)g_npost * sizeof *ops);
    int n = g_npost; g_npost = 0;
    if (!g_cb) {
        if (!vka_ok() || vka_hung() || vka_cap_dry()) goto cpu_effects;
        g_last_tick = vka_fence_recover(ends, gate_take(), ops, n, post_run);
        return fence;
    }
    vka_rp_end();
    vka_xfer_flush(g_cb, VKA_CONSUME_ALL);
    if (VKA_ENV("DM_VK_PARTLOG", 0) && g_nx) { char zb[400]; vka_rp_zstats(zb, sizeof zb); VLOG("last part of the submission of frame %llu: %llu draws%s", (unsigned long long)g_frame, (unsigned long long)(g_stat_draws - g_chunk_d0), zb); }
    vka_disp_settle(g_cb);   // the submission's last dispatches before the steps below and the next submission's (vka_draw.c "Dispatch order")
    rcg_flush();   // its occlusion queries' results into the predicate buffer (Render conditions on the GPU), the passes ended
    vka_rw_point(g_cb, 'e', 0, 0, 0); vka_rw_commit(fence);   // DM_VK_RANGE_WATCH: the bytes at the submission's end, logged once it is done
    vka_tex_writeback(g_cb, fence);   // publish GPU writes to CPU-readable storage before the host barrier
    if (vka_grid_enabled) vka_grid_flush(g_cb);
    vka_tex_pfb_commit(g_cb, fence);   // the texture IDs its shaders read through the pool: copied out for the host (the barrier below) and cleared
    vka_xfer_on_full_barrier();
    vka_bar_mem2(g_cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT, 0);
    vka_crumb(g_cb, CR_PART_END, 0);
    uint64_t tc0 = now_ns();
    vka_enc_stop();   // every call made: the command buffer is complete
    g_t_cm_enc += now_ns() - tc0;
    if (vka_hung()) goto cpu_effects;
    unsigned k = (g_slot_i - 1) % NSLOT;
    if (g_slot_ts[k]) { g_part_draws[k][g_slot_parts[k] - 1] = (uint32_t)(g_stat_draws - g_chunk_d0); qf.write(g_cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qp, k * QPS + 2 * (g_slot_parts[k] - 1) + 1); }
    vka_gp_commit(g_cb, fence);
    int moves = part_moves_take();
    VkResult r = vk.vkEndCommandBuffer(g_cb);
    if (r && (moves || r == VK_ERROR_DEVICE_LOST)) vka_replay_failed("ending a replay command buffer", r);
    if (vka_hung()) goto cpu_effects;
    g_rec_ns += now_ns() - g_sub_t0;
    g_hrec[fence % NHREC] = (typeof(g_hrec[0])){fence, g_frame, S.serial, g_stat_draws - g_sub_draws0, g_stat_ops - g_sub_ops0, g_stat_skipped - g_sub_skip0, now_ns() - g_sub_t0, 0};
    record_visibility(fence, g_oq_head - g_sub_queries0, g_rc_paths);
    vka_tex_gw_commit(fence);
    vka_floor_commit(tail);
    tc0 = now_ns();
    vka_up_flush(); vka_up_throttle();   // before the submission that may use what it made
    uint64_t tc1 = now_ns(); g_t_cm_up += tc1 - tc0;
    if (vka_hung()) goto cpu_effects;
    unsigned ks = (g_slot_i - 1) % NSLOT;
    if (g_slot_ts[ks]) cal_submit(ks * QPS + 2 * (g_slot_parts[ks] - 1) + 1);
    vka_ind_check();   // DM_VK_IND_PEEK=4 (vka_draw.c): the last part's indirect arguments, as the GPU will read them
    uint64_t gt = gate_take();
    if (!r) {
        r = vka_submit_gate(g_cb, &g_last_tick, gt);
        if (r && (moves || r == VK_ERROR_DEVICE_LOST)) {
            vka_replay_failed("submitting a replay command buffer", r);
            vka_qtrace(QT_SUBMIT_ERR, S.serial, fence, 0, (uint32_t)r, 0, 0, 0, NULL);
        }
    }
#if VKA_MLFG
    if (g_mlfg_recorded) { vka_mlfg_commit(r || vka_hung() ? 0 : g_last_tick); g_mlfg_recorded = 0; }
#endif
    if (gt) vka_qtrace(QT_GATE_SUB, S.serial, fence, gt, (uint32_t)r, 1, 0, 0, NULL);
    if (vka_hung()) goto cpu_effects;
    if (!r && g_slot_ts[ks]) g_slot_started[ks] = g_sub_t0;
    if (g_cal_on[ks]) g_cal_sig[ks] = g_last_tick;
    g_t_cm_sub += now_ns() - tc1;
    if (!r) g_hrec[fence % NHREC].sub_ns = now_ns();
    g_slot[(g_slot_i - 1) % NSLOT].fence = fence;
    if (vka_grid_enabled) vka_grid_commit(r ? 0 : fence);
    if (vka_nan_on() || vka_texstats_on()) vka_nan_commit(fence);
    vka_scratch_retire(fence);
    vka_memu_retire(fence);   // (mesh draws through compute: the submission's arena)
    if (r) {
        static _Atomic int nred; if (atomic_fetch_add(&nred, 1) < 8) VRED("submission %llu: %d (its effects run without the GPU)", (unsigned long long)fence, r);
        vka_qtrace(QT_SUBMIT_ERR, S.serial, fence, 0, (uint32_t)r, 0, 0, 0, NULL);
        g_last_tick = vka_fence_recover(ends, gt, ops, n, post_run);
    } else vka_tick_post(g_last_tick, ends, ops, n, post_run);
    g_slot[ks].tick = g_last_tick; g_slot[ks].sent = 1;
    if (atomic_load_explicit(&g_synclog, memory_order_relaxed) > 0)
        VLOG("sync sub: frame %llu fence %llu: %llu draws, %d parts, recorded %.2f-%.2f ms, queued", (unsigned long long)g_frame, (unsigned long long)fence,
             (unsigned long long)(g_stat_draws - g_sub_draws0), g_nx + 1, (g_sub_t0 % 1000000000000ull) / 1e6, ms_now());
    g_cb = VK_NULL_HANDLE;
    return fence;
cpu_effects:
#if VKA_MLFG
    if (g_mlfg_recorded) { vka_mlfg_commit(0); g_mlfg_recorded = 0; }
#endif
    if (g_cb) abandon_recording();
    if (g_last_tick) vka_tick_post(g_last_tick, ends, ops, n, post_run);   // the driver took it before the loss was found: its tick is counted, and the completion thread waits for each in turn
    else vka_fence_cpu(ends, ops, n, post_run);
    return fence;
}
uint64_t mtl_last_fence(void) { return vka_fence_last(); }
// DM_VK_SYNCLOG=n (live): the next n of the game's blocking waits (the fence against the last reserved and the last queued, when the wait began and ended), and each
// submission's recording and queueing times (vka_rp_sub_commit), on one clock (ms): where a frame's wait goes. The count starts again when the value changes
static int synclog(void) { static int last; int v = VKA_ENV("DM_VK_SYNCLOG", 0); if (v != last) { last = v; atomic_store(&g_synclog, v); } return atomic_load(&g_synclog) > 0; }
int mtl_wait(uint64_t fence, uint64_t timeout_ns) {
    if (timeout_ns && !vka_fence_ended(fence) && synclog()) {
        double t0 = ms_now(); int r = vka_wait_sync(fence, timeout_ns);
        if (atomic_fetch_sub(&g_synclog, 1) > 0) VLOG("sync wait: frame %llu fence %llu (last reserved %llu, queued %llu, done %s): %.2f-%.2f ms, %.2f ms", (unsigned long long)g_frame, (unsigned long long)fence,
                                                (unsigned long long)vka_fence_last(), (unsigned long long)vka_fence_queued(), r ? "yes" : "timeout", t0, ms_now(), ms_now() - t0);
        return r;
    }
    return vka_wait_sync(fence, timeout_ns);
}
int mtl_wait_acq(uint64_t fence, uint64_t timeout_ns) { return vka_wait_acquire(fence, timeout_ns); }
void mtl_finish(void) { vka_wait_done(vka_fence_last(), UINT64_MAX); }
void mtl_present_flush(void);
void vka_pso_pause(int on);
// The pipeline threads stop last: the work still to be recorded may wait for one of their pipelines (DM_VK_CS_WAIT_MS), and paused they would let it wait for its whole limit
void mtl_drain(void) { vka_sup_report(); vka_pso_save(1); mtl_present_flush(); mtl_finish(); vka_pso_pause(1); if (vka_ok()) vka_queue_idle(); }

// ---------- Buffers ----------
// A page of a virtual pool with nothing mapped behind it reads as zeros, and what is written there goes nowhere; the rest of the command is not affected. → the bytes at a up
// to the end of such a page (at most n), 0 where the address is no hole
static uint64_t hole_run(uint64_t a, uint64_t n) {
    extern int nvn_sparse_alias(uint64_t lo, uint64_t hi);
    extern uint64_t nvn_sparse_buffer_run(uint64_t a, uint64_t n, uint64_t *physical);
    uint64_t k = 4096 - (a & 4095), p; if (k > n) k = n;
    return nvn_sparse_alias(a, a + k) && !nvn_sparse_buffer_run(a, k, &p) ? k : 0;
}
static void buf_fill(uint64_t dst, uint64_t n, uint32_t value);
static void buf_copy(uint64_t src, uint64_t dst, uint64_t n) {
    uint64_t total = n;
    while (n) {
        VkBuffer sb, db; VkDeviceSize so, dof;
        uint64_t ps, pd;
        uint64_t a = vka_buffer_run(src, n, &sb, &so, &ps), b = vka_buffer_run(dst, n, &db, &dof, &pd), k = a < b ? a : b;
        uint64_t hole = k ? 0 : !b ? hole_run(dst, n) : hole_run(src, n < b ? n : b);
        if (hole) {
            if (b) { if ((dst | hole) & 3) VRED_ONCE("a buffer copy from an unmapped page of a virtual pool ends between words: its zeros are left out"); else buf_fill(dst, hole, 0); }
            src += hole; dst += hole; n -= hole; continue;
        }
        if (!k) {
            if (g_crumb_lv >= 5 && src >= total - n && dst >= total - n && src <= UINT64_MAX - n)
                prefix_dropped(dst, n, "copy", (!a ? 1u : 0) | (!b ? 2u : 0));
            static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8) VRED("buffer copy %#llx → %#llx (%llu bytes): %s is not in placed guest RAM", (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n, a ? "the destination" : "the source"); return; }
        if (ps != pd) {
            if ((ps < pd ? pd - ps : ps - pd) < k) { VRED_ONCE("buffer copy overlaps its physical source"); return; }
            xfer_buf_read(g_cb, sb, so, k);
            xfer_buf_write(g_cb, db, dof, k);
            xfer_op_begin();
            VkBufferCopy c = {so, dof, k}; vk.vkCmdCopyBuffer(g_cb, sb, db, 1, &c);
            xfer_op_end();
            if (g_crumb_lv >= 5) prefix_transfer_note(db, dof, k, "copy");
            // Only a complete, contiguous command can transfer a whole tiled image.
            vka_tex_gw_copy(k == total ? g_cb : VK_NULL_HANDLE, ps, pd, k);
        }
        src += k; dst += k; n -= k;
    }
}
void vka_buf_copy(uint64_t src, uint64_t dst, uint64_t n) { vka_rw_pre(g_cb); buf_copy(src, dst, n); }
static void buf_fill(uint64_t dst, uint64_t n, uint32_t value) {
    uint64_t start = dst;
    if ((dst | n) & 3) { VRED_ONCE("buffer fill at %#llx of %llu bytes is not 4-byte aligned", (unsigned long long)dst, (unsigned long long)n); return; }
    while (n) {
        VkBuffer b; VkDeviceSize o; uint64_t p, k = vka_buffer_run(dst, n, &b, &o, &p);
        uint64_t hole = k ? 0 : hole_run(dst, n);
        if (hole) { dst += hole; n -= hole; continue; }
        if (!k) {
            if (g_crumb_lv >= 5 && dst >= start) prefix_dropped(dst, n, value ? "fill" : "zero", 2);
            VRED_ONCE("buffer fill at %#llx is not in placed guest RAM", (unsigned long long)dst); return; }
        if ((o | k) & 3) { VRED_ONCE("buffer fill crosses a misaligned physical range"); return; }
        vka_tex_gw_fill(p, k, value);
        xfer_buf_write(g_cb, b, o, k);
        xfer_op_begin();
        fill_range(g_cb, b, o, k, value);
        xfer_op_end();
        dst += k; n -= k;
        if (g_crumb_lv >= 5) prefix_transfer_note(b, o, k, value ? "fill" : "zero");
    }
}
// Outside rendering, only when staging failed. Check the entire range before
// recording any bytes. Joined writes can exceed one vkCmdUpdateBuffer.
int vka_update_inline(VkCommandBuffer cb, uint64_t dst, uint64_t n, const void *data, int deferred) {
    if (!n || dst > UINT64_MAX - n || ((dst | n) & 3)) {
        prefix_update_drop(dst, n, 0, deferred ? "deferred-invalid" : "inline-invalid");
        VRED_ONCE("invalid inline buffer range without staging memory");
        return 0;
    }
    for (int emit = 0; emit < 2; emit++) {
        for (uint64_t done = 0; done < n;) {
            VkBuffer b; VkDeviceSize off; uint64_t p;
            // Deferred writes were accepted only for placed ranges, and already tracked.
            uint64_t k = deferred ? vka_addr_run(dst + done, n - done, &b, &off)
                                  : vka_buffer_run(dst + done, n - done, &b, &off, &p);
            if (!k || ((off | k) & 3)) {
                // The validation pass has not issued even its successful prefix.
                prefix_update_drop(dst, n, emit ? done : 0, deferred ? "deferred-inline" : "inline");
                VRED_ONCE("unmapped or misaligned inline buffer update at %#llx", (unsigned long long)(dst + done));
                return 0;
            }
            if (emit) {
                const uint8_t *src = (const uint8_t *)data + done;
                if (!deferred) vka_tex_gw_update(p, k, src);
                for (uint64_t i = 0; i < k;) {
                    uint64_t size = k - i > 65536 ? 65536 : k - i;
                    if (!deferred && cb == g_cb) xfer_buf_write(cb, b, off + i, size);
                    if (!deferred && cb == g_cb) xfer_op_begin();
                    vk.vkCmdUpdateBuffer(cb, b, off + i, size, src + i);
                    if (!deferred && cb == g_cb) xfer_op_end();
                    if (g_crumb_lv >= 5) prefix_transfer_note(b, off + i, size, "inline");
                    i += size;
                }
            }
            done += k;
        }
    }
    return 1;
}
static void buf_update(const void *data, uint64_t dst, uint64_t n) {   // inline data, in GPU order: through scratch memory
    if (!n) return;
    vka_span s;
    if (!vka_scratch(n, 16, &s)) { vka_update_inline(g_cb, dst, n, data, 0); return; }
    memcpy(s.ptr, data, n);
    for (uint64_t done = 0; done < n;) {
        VkBuffer b; VkDeviceSize o; uint64_t p, k = vka_buffer_run(dst + done, n - done, &b, &o, &p);
        if (!k) {
            prefix_update_drop(dst, n, done, "stage");
            VRED_ONCE("inline buffer update at %#llx is not in placed guest RAM", (unsigned long long)(dst + done));
            return;
        }
        vka_tex_gw_update(p, k, (const uint8_t *)data + done);
        xfer_buf_write(g_cb, b, o, k);
        xfer_op_begin();
        VkBufferCopy c = {s.off + done, o, k}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &c);
        xfer_op_end();
        done += k;
        if (g_crumb_lv >= 5) prefix_transfer_note(b, o, k, "stage");
    }
}

// ---------- Clears ----------
static float srgb_enc(float c) { c = c < 0 ? 0 : c > 1 ? 1 : c; return c <= 0.0031308f ? 12.92f * c : 1.055f * powf(c, 1 / 2.4f) - 0.055f; }
static VkClearColorValue color_value(const vka_fmt *f, const float rgba[4]) {
    VkClearColorValue v;
    for (int i = 0; i < 4; i++) {
        if (f->kind == 1) v.uint32[i] = (uint32_t)rgba[i];
        else if (f->kind == 2) v.int32[i] = (int32_t)rgba[i];
        else v.float32[i] = f->srgb && i < 3 ? srgb_enc(rgba[i]) : rgba[i];
    }
    return v;
}
static void level_size(const vka_img *im, uint32_t lv, uint32_t *w, uint32_t *h) { *w = im->w >> lv ? im->w >> lv : 1; *h = im->h >> lv ? im->h >> lv : 1; }
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl) {
    *lv = has_v && v->set_levels ? v->base_level : 0;
    *l0 = has_v && v->set_layers ? v->min_layer : 0;
    if (!vka_img_lv(im, lv)) { *lv = im->levels; *nl = 0; return; }   // a level the image leaves out (a sparse texture's unmapped levels)
    uint32_t all = vka_img_slices(im, *lv);
    *nl = has_v && v->set_layers && v->nlayers ? v->nlayers : all - (*l0 < all ? *l0 : 0);
    if (*l0 + *nl > all) *nl = *l0 < all ? all - *l0 : 0;
}
static uint32_t rgb9e5(const float c[4]) {   // the shared-exponent texel nearest to a colour (EXT_texture_shared_exponent's encoding)
    float v[3], m = 0; for (int i = 0; i < 3; i++) { v[i] = c[i] > 0 ? c[i] < 65408.f ? c[i] : 65408.f : 0; if (v[i] > m) m = v[i]; }
    int e; frexpf(m, &e); if (m == 0 || e < -15) e = -15;
    if (floorf(ldexpf(m, 9 - e) + 0.5f) >= 512) e++;
    uint32_t w = (uint32_t)(e + 15) << 27; for (int i = 0; i < 3; i++) w |= (uint32_t)floorf(ldexpf(v[i], 9 - e) + 0.5f) << (9 * i);
    return w;
}
// A clear of part of a level: one dynamic-rendering pass over the clipped rectangle with LOAD_OP_CLEAR
// (eliminates loading untouched tiles into GMEM and avoids a separate vkCmdClearAttachments draw)
static void clear_rect(vka_img *im, VkFormat fmt, VkImageAspectFlags asp, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rc, const VkClearValue *val) {
    int color = asp == VK_IMAGE_ASPECT_COLOR_BIT; uint32_t lw, lh; level_size(im, lv, &lw, &lh);
    int64_t x0 = rc.offset.x > 0 ? rc.offset.x : 0, y0 = rc.offset.y > 0 ? rc.offset.y : 0;
    int64_t x1 = (int64_t)rc.offset.x + rc.extent.width, y1 = (int64_t)rc.offset.y + rc.extent.height;
    if (x1 > lw) x1 = lw; if (y1 > lh) y1 = lh;
    if (x1 <= x0 || y1 <= y0) return;
    VkRect2D clip = {{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    if (im->f.vk == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 && fmt == im->f.vk && !im->block_writer) {   // no attachment on any device: the texel, written as data
        vka_span b;
        uint32_t w = clip.extent.width, h = clip.extent.height; int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
        if (!vka_scratch((VkDeviceSize)w * h * 4, 4, &b)) { VRED_ONCE("partial clear of an RGB9E5 texture: no scratch memory: left out"); return; }
        vk.vkCmdFillBuffer(g_cb, b.buf, b.off, (VkDeviceSize)w * h * 4, rgb9e5(val->color.float32)); vka_bar_transfer_to_transfer(g_cb);
        for (uint32_t l = l0; l < l0 + nl; l++) {
            VkBufferImageCopy r = {b.off, 0, 0, {asp, lv, is3d ? 0 : l, 1}, {(int32_t)x0, (int32_t)y0, is3d ? (int32_t)l : 0}, {w, h, 1}}; vk.vkCmdCopyBufferToImage(g_cb, b.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r); }
        return;
    }
    if (!(im->usage & (color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) {
        VRED_ONCE("partial clear of a texture that cannot be an attachment (serial %llu format %#x)", (unsigned long long)im->serial, im->d.format); return; }
    VkImageView view = vka_view(im, fmt, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l0, nl, NULL);
    if (!view) return;
    VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                   .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = *val};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = clip, .layerCount = nl, .colorAttachmentCount = color, .pColorAttachments = color ? &a : NULL,
                          .pDepthAttachment = (!color && (asp & VK_IMAGE_ASPECT_DEPTH_BIT)) ? &a : NULL,
                          .pStencilAttachment = (!color && (asp & VK_IMAGE_ASPECT_STENCIL_BIT)) ? &a : NULL};
    vk.vkCmdBeginRendering(g_cb, &ri);
    vk.vkCmdEndRendering(g_cb);
    im->block_wrote = 1; if (im->block_writer) vka_block_store(g_cb, im, lv, l0, nl, clip);
}
static int scissored(const vka_img *im, uint32_t lv, VkRect2D *rc) {   // 1 = the scissor leaves part of the level out; rc = what is left (may be empty)
    uint32_t w, h; level_size(im, lv, &w, &h);
    *rc = (VkRect2D){{0, 0}, {w, h}};
    if (!S.has_sc) return 0;
    int64_t x0 = S.sc.x > 0 ? S.sc.x : 0, y0 = S.sc.y > 0 ? S.sc.y : 0, x1 = (int64_t)S.sc.x + S.sc.w, y1 = (int64_t)S.sc.y + S.sc.h;
    if (im->half) { x0 /= 2; y0 /= 2; x1 = (x1 + 1) / 2; y1 = (y1 + 1) / 2; }
    if (x1 > w) x1 = w; if (y1 > h) y1 = h;
    if (x1 <= x0 || y1 <= y0) { rc->extent = (VkExtent2D){0, 0}; return 1; }
    *rc = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    return !(x0 == 0 && y0 == 0 && x1 == w && y1 == h);
}
// Clears of the bound targets go into the render pass over them (vka_rp_clear): the title's 63 draws took 59 passes when each clear and rebinding ended the pass. Outside a
// pass otherwise (vka_clear_outside); DM_VK_PASS_CLEARS=0 keeps them all outside
static int clear_in_pass(const vka_pclear *c) {
    int on = VKA_ENV("DM_VK_PASS_CLEARS", 1);
    if (on && vka_rp_clear(&S.rt, S.has_rt, &S.d, c)) { g_n_pclear++; return 1; }
    vka_rp_end();
    return 0;
}
void vka_clear_outside(const vka_pclear *c) {
    vka_img *im = c->im; VkClearValue val = c->out;
    int xfer = 0;
    if (c->ci >= 0) {
        int is3d = im->d.target == NVN_TEXTURE_TARGET_3D, some = is3d && (c->l0 || c->nl < vka_img_slices(im, c->lv));   // some of a 3D texture's slices: through a 2D-array view of them
        if (c->whole && c->fmt == im->f.vk && !some) {
            VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, c->lv, 1, is3d ? 0 : c->l0, is3d ? 1 : c->nl};
            xfer_img_write(g_cb, im->img);
            xfer_op_begin();
            vk.vkCmdClearColorImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.color, 1, &rg);
            xfer_op_end();
            im->block_wrote = 1;
            if (im->block_writer) { vka_xfer_flush(g_cb, VKA_CONSUME_ALL); vka_block_store(g_cb, im, c->lv, c->l0, c->nl, c->rc); }
            xfer = !im->block_writer;
        } else clear_rect(im, c->fmt, VK_IMAGE_ASPECT_COLOR_BIT, c->lv, c->l0, c->nl, c->rc, &val);
    } else {
        if (c->whole) {
            VkImageSubresourceRange rg = {c->asp, c->lv, 1, c->l0, c->nl};
            xfer_img_write(g_cb, im->img);
            xfer_op_begin();
            vk.vkCmdClearDepthStencilImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.depthStencil, 1, &rg);
            xfer_op_end();
            xfer = 1;
        } else clear_rect(im, im->f.vk, c->asp, c->lv, c->l0, c->nl, c->rc, &val);
    }
    if (!xfer) {
        if (c->ci >= 0 && im->f.vk == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 && c->fmt == im->f.vk && !im->block_writer) vka_bar_transfer_to_all(g_cb);
        else vka_bar_pass_end(g_cb, c->ci >= 0, c->ci < 0, 0, 0);
    }
}
// A colour clear with a channel mask (STAR WARS: The Force Unleashed clears alpha alone, mask 0x8): Vulkan's clears write every channel, so it is a draw. A full-viewport
// triangle (the present's rot.vert) whose fragment shader writes the clear colour (a push constant at offset 32; float, uint or sint by the target's kind) with the mask as the
// pipeline's colour write mask. One pipeline per view format, sample count and mask
static struct { VkFormat f; uint32_t samples, mask; VkPipeline p; } g_cmc[32]; static int g_ncmc; static VkPipelineLayout g_cmc_lay; static VkShaderModule g_cmc_vs, g_cmc_fs[3];
static int cmc_ready(void) {
    static int st; if (st) return st > 0;
    st = -1;
    static const uint32_t *const fs[3] = {vka_clearf_frag, vka_clearu_frag, vka_cleari_frag};
    static const size_t fn[3] = {sizeof vka_clearf_frag, sizeof vka_clearu_frag, sizeof vka_cleari_frag};
    VkPushConstantRange pc[2] = {{VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)}, {VK_SHADER_STAGE_FRAGMENT_BIT, 32, sizeof(VkClearColorValue)}};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 2, .pPushConstantRanges = pc};
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
    VkResult r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_cmc_lay);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_cmc_vs);
    for (int i = 0; i < 3 && !r; i++) { VkShaderModuleCreateInfo m = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = fn[i], .pCode = fs[i]}; r = vk.vkCreateShaderModule(V.dev, &m, NULL, &g_cmc_fs[i]); }
    if (r) { VRED("masked colour clear: layout / shaders %d", r); return 0; }
    st = 1; return 1;
}
static VkPipeline cmc_pipeline(VkFormat f, uint32_t samples, int kind, uint32_t mask) {
    for (int i = 0; i < g_ncmc; i++) if (g_cmc[i].f == f && g_cmc[i].samples == samples && g_cmc[i].mask == mask) return g_cmc[i].p;
    if (g_ncmc == 32 || kind < 0 || kind > 2 || !cmc_ready()) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_cmc_vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = g_cmc_fs[kind], .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)samples};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = mask};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &f};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_cmc_lay};
    VkPipeline p = VK_NULL_HANDLE; VkResult r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
    if (r) { VRED_ONCE("masked colour clear pipeline (format %d, mask %#x): %d", f, mask, r); return VK_NULL_HANDLE; }
    g_cmc[g_ncmc++] = (typeof(g_cmc[0])){f, samples, mask, p};
    return p;
}
static void color_masked(vka_img *im, VkFormat fmt, int kind, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rc, uint32_t mask, const VkClearColorValue *val) {
    VkPipeline p = im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT ? cmc_pipeline(fmt, im->samples, kind, mask) : VK_NULL_HANDLE;
    if (!p) { VRED_ONCE("colour clear with channel mask %#x (format %d): no pipeline or not a render target: left", mask, fmt); return; }
    uint32_t w, h; level_size(im, lv, &w, &h);
    int64_t x0 = rc.offset.x > 0 ? rc.offset.x : 0, y0 = rc.offset.y > 0 ? rc.offset.y : 0;
    int64_t x1 = (int64_t)rc.offset.x + rc.extent.width, y1 = (int64_t)rc.offset.y + rc.extent.height;
    if (x1 > w) x1 = w; if (y1 > h) y1 = h;
    if (x1 <= x0 || y1 <= y0) return;
    VkRect2D clip = {{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    // A later view can fail after the first layer bound a static pipeline.
    vka_dyn_invalidate();
    for (uint32_t l = l0; l < l0 + nl; l++) {   // a layer at a time: the vertex shader writes no layer
        VkImageView view = vka_view(im, fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, l, 1, NULL);
        if (!view) return;
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = clip, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
        vk.vkCmdBeginRendering(g_cb, &ri);
        float pv[6] = {0};
        VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushConstants(g_cb, g_cmc_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pv, pv);
        vk.vkCmdPushConstants(g_cb, g_cmc_lay, VK_SHADER_STAGE_FRAGMENT_BIT, 32, sizeof *val, val);
        vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &clip);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
        im->block_wrote = 1; if (im->block_writer) vka_block_store(g_cb, im, lv, l, 1, clip);
    }
}
// DM_VK_SUP_DIAG: a clear of one view need not clear all the image whose guest range the prune sees.
static int sup_clear(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, int whole) {
    return whole && !lv && im->levels == 1 && !l0 && nl == vka_img_slices(im, lv) ? VKA_SUP_CLEAR : VKA_SUP_PART;
}
int vka_grid_paint_context(char *buf, size_t size, int skip) {
    static uint64_t window;
    static unsigned lines[2];
    uint64_t w = g_frame / 600;
    if (w != window) { window = w; lines[0] = lines[1] = 0; }
    unsigned limit = skip ? 128u : 600u;
    if (lines[skip] >= limit) {
        if (lines[skip] == limit) {
            lines[skip]++;
            VLOG("grid f=%llu paint limit=%u skip=%d", (unsigned long long)g_frame, limit, skip);
        }
        return 0;
    }
    lines[skip]++;
    snprintf(buf, size, "grid f=%llu paint sub=%llu q=%llu fence=%llu rc=%s slot=%d inv=%d",
             (unsigned long long)g_frame, (unsigned long long)g_n_sub, (unsigned long long)S.serial,
             (unsigned long long)vka_rp_fence(), S.rc_skip ? "skip" : S.rc_gpu ? "gpu" : S.rc_eval ? "cpu" : "off",
             S.rc_gpu ? (int)S.rc_slot : -1, S.rc_gpu ? (int)S.rc_inv : 0);
    return 1;
}
static void grid_target_request(const char *op) {
    if (!S.has_rt) return;
    for (int i=0;i<S.rt.n && i<8;i++) {
        const tex_t *t=S.rt.color[i];
        if (!t || t->d.format!=0xd || !vka_grid_desc(t->d.width,t->d.height,t->d.format,t->d.levels)) continue;
        char ctx[160];
        if (!vka_grid_paint_context(ctx,sizeof ctx,!!S.rc_skip)) return;
        VLOG("%s op=%s c=%d tex=%llu mem=%p levels=%u cb=%d",ctx,op,i,(unsigned long long)t->serial,(void *)t->mem,t->d.levels,!!g_cb);
    }
}
// Inspect only the recorded descriptor. A skipped clear must never create an image.
static void grid_clear_request(const p_clear_color *c, const p_clear_tex *tc) {
    int i = c ? c->index : -1;
    const tex_t *t = tc ? tc->tex : S.has_rt && i >= 0 && i < S.rt.n && i < 8 ? S.rt.color[i] : NULL;
    if (!t || (t->d.format!=0xd) || !vka_grid_desc(t->d.width, t->d.height, t->d.format, t->d.levels)) return;
    char ctx[160];
    if (!vka_grid_paint_context(ctx, sizeof ctx, !!S.rc_skip)) return;
    const view_t *v = tc ? (tc->has_view ? &tc->view : NULL) : (S.rt.has_cview[i] ? &S.rt.cview[i] : NULL);
    VLOG("%s op=%s tex=%llu mem=%p fmt=%#x w=%u c=%d lv=%u layer=%d mask=%x cb=%d",
         ctx, tc ? "clear_tex_request" : "clear_color_request", (unsigned long long)t->serial, (void *)t->mem,
         t->d.format, t->d.width, i, (unsigned)(v && v->set_levels ? v->base_level : 0),
         (v && v->set_layers ? v->min_layer : 0) + (tc ? tc->r.zoffset : 0),
         (unsigned)(tc ? tc->mask : c->mask), !!g_cb);
}
// When an image cannot take the requested signed/unsigned view, vka_view uses its own format.
// Keep the same channel bits there. The masked draw also needs the actual attachment type.
static void clear_integer_view(const vka_img *im, vka_fmt *f, VkClearColorValue *val) {
    if (f->vk == im->f.vk || vkfl_has(&im->fl, im->f.vk, f->vk)) return;
    unsigned bits;
#define PAIR(name, n) \
    case VK_FORMAT_##name##_UINT: if (im->f.vk != VK_FORMAT_##name##_SINT) return; bits = n; break; \
    case VK_FORMAT_##name##_SINT: if (im->f.vk != VK_FORMAT_##name##_UINT) return; bits = n; break
    switch (f->vk) {
    PAIR(R8, 8); PAIR(R8G8, 8); PAIR(R8G8B8A8, 8);
    PAIR(R16, 16); PAIR(R16G16, 16); PAIR(R16G16B16A16, 16);
    PAIR(R32, 32); PAIR(R32G32, 32); PAIR(R32G32B32, 32); PAIR(R32G32B32A32, 32);
    default: return;
    }
#undef PAIR
    if (bits < 32) {
        uint32_t mask = (1u << bits) - 1, sign = im->f.kind == 2 ? 1u << (bits - 1) : 0;
        for (int i = 0; i < 4; i++) val->uint32[i] = ((val->uint32[i] & mask) ^ sign) - sign;
    }
    *f = im->f;
}
// A noninteger view uses the numeric conversion of the original signed or unsigned argument.
static const float *clear_floats(const p_clear_color *c, uint32_t op, float out[4]) {
    if (op == OP_CLEAR_COLOR) return c->rgba;
    for (int i = 0; i < 4; i++) {
        if (op == OP_CLEAR_COLOR_I) {
            int32_t s; memcpy(&s, &c->rgba[i], sizeof s);
            out[i] = (float)s;
        } else {
            uint32_t u; memcpy(&u, &c->rgba[i], sizeof u);
            out[i] = (float)u;
        }
    }
    return out;
}
static void clear_color(const p_clear_color *c, uint32_t op, uint32_t size) {
    vka_rp_prep_clear(&S.rt, S.has_rt);
    if (S.rc_skip) return;
    if (!S.has_rt || c->index < 0 || c->index >= S.rt.n || c->index >= 8 || !S.rt.color[c->index]) { VRED_ONCE("color clear of target %d, which is not bound", c->index); return; }
    if (!c->mask) return;
    const tex_t *t = S.rt.color[c->index]; const view_t *v = &S.rt.cview[c->index]; int hv = S.rt.has_cview[c->index];
    vka_img *im = vka_tex_get(t, g_cb); vka_fmt f;
    if (!im || !vka_fmt_of(hv && v->set_format ? v->format : t->d.format, &f)) return;
    if (f.kind >= 3) { VRED_ONCE("color clear of a depth texture (format %#x)", t->d.format); return; }
    if (!(c->mask & 0xf)) return;
    vka_tex_own(im, g_cb);   // (zero-shared: memory of its own before the clear, which may also become the next pass's loadOp)
    uint32_t lv, l0, nl; rt_range(im, v, hv, &lv, &l0, &nl);
    if (lv >= im->levels || !nl) return;
    VkRect2D rc; int part = scissored(im, lv, &rc);
    if (!rc.extent.width) return;
    vka_fmt fl = f; fl.srgb = 0;   // in a pass the attachment is the sRGB view: the clear colour stays linear there
    vka_pclear pc = {c->index, im, f.vk, VK_IMAGE_ASPECT_COLOR_BIT, lv, l0, nl, rc, !part};
    float converted[4];
    if ((f.kind == 1 || f.kind == 2) && (op != OP_CLEAR_COLOR || size == sizeof(op_hdr) + sizeof(p_clear_color_exact))) {
        if (op == OP_CLEAR_COLOR) memcpy(&pc.out.color, ((const p_clear_color_exact *)c)->words, 16);
        else memcpy(&pc.out.color, c->rgba, 16);
        pc.in.color = pc.out.color;
    } else {
        const float *rgba = clear_floats(c, op, converted);
        pc.out.color = color_value(&f, rgba);
        pc.in.color = color_value(&fl, rgba);
    }
    if (f.vk != im->f.vk && (f.kind == 1 || f.kind == 2)) {
        clear_integer_view(im, &f, &pc.out.color);
        pc.fmt = f.vk;
        pc.in.color = pc.out.color;
    }
    if ((c->mask & 0xf) != 0xf) {   // some channels only: a draw outside the pass (the sRGB view encodes the linear colour)
        vka_rp_end();
        color_masked(im, f.vk, f.kind, lv, l0, nl, rc, c->mask & 0xf, &pc.out.color);
        vka_img_written(im, VKA_SUP_PART); g_stat_ops++; vka_bar_pass_end(g_cb, 1, 0, 0, 0);
        return;
    }
    vka_img_written(im, sup_clear(im, lv, l0, nl, !part)); g_stat_ops++;
    int inpass = clear_in_pass(&pc); if (!inpass) vka_clear_outside(&pc);
    if (g_rcl > 0 && im->d.target == NVN_TEXTURE_TARGET_3D) { g_rcl--; const float *rgba = clear_floats(c, op, converted); VLOG("rc 3d clear: frame %llu serial %llu %ux%ux%u fmt %#x level %u slices %u+%u of %u, %s, %s, rgba %g %g %g %g", (unsigned long long)g_frame, (unsigned long long)im->serial,
        im->w, im->h, vka_img_slices(im, 0), t->d.format, lv, l0, nl, vka_img_slices(im, lv), part ? "scissored" : "whole", inpass ? "in the pass" : "outside", rgba[0], rgba[1], rgba[2], rgba[3]); }   // DM_VK_RC_LOG
}
// A stencil clear with a write mask (agl clears single stencil bits it uses as masks): Vulkan's clears write every bit, so it is a draw. A full-viewport triangle (the present's
// rotation vertex shader, no fragment shader) with the stencil test always passing, REPLACE with the reference = the clear value, and the clear's write mask as the dynamic
// write mask; depth untouched. One pipeline per depth-stencil format and sample count
static struct { VkFormat f; uint32_t samples; VkPipeline p; } g_smc[8]; static int g_nsmc; static VkPipelineLayout g_smc_lay; static VkShaderModule g_smc_vs;
static VkPipeline smc_pipeline(const vka_img *im) {
    for (int i = 0; i < g_nsmc; i++) if (g_smc[i].f == im->f.vk && g_smc[i].samples == im->samples) return g_smc[i].p;
    if (g_nsmc == 8) return VK_NULL_HANDLE;
    VkResult r = 0;
    if (!g_smc_lay) {
        VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
        VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
        if ((r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_smc_lay)) || (r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_smc_vs))) { VRED("masked stencil clear: layout / shader %d", r); return VK_NULL_HANDLE; }
    }
    VkPipelineShaderStageCreateInfo st = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_smc_vs, .pName = "main"};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)im->samples};
    VkStencilOpState so = {VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS, 0xff, 0, 0};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .stencilTestEnable = VK_TRUE, .front = so, .back = so};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn[4] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 4, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .depthAttachmentFormat = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? im->f.vk : VK_FORMAT_UNDEFINED, .stencilAttachmentFormat = im->f.vk};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 1, .pStages = &st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_smc_lay};
    VkPipeline p = VK_NULL_HANDLE;
    if ((r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p))) { VRED_ONCE("masked stencil clear pipeline (format %d): %d", im->f.vk, r); return VK_NULL_HANDLE; }
    g_smc[g_nsmc++] = (typeof(g_smc[0])){im->f.vk, im->samples, p};
    return p;
}
static void stencil_masked(vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rc, uint32_t mask, uint32_t value) {
    VkPipeline p = smc_pipeline(im);
    if (!p || !(im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) { VRED_ONCE("stencil clear with write mask %#x: no pipeline, stencil left", mask); return; }
    uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
    int64_t x0 = rc.offset.x > 0 ? rc.offset.x : 0, y0 = rc.offset.y > 0 ? rc.offset.y : 0;
    int64_t x1 = (int64_t)rc.offset.x + rc.extent.width, y1 = (int64_t)rc.offset.y + rc.extent.height;
    if (x1 > w) x1 = w; if (y1 > h) y1 = h;
    if (x1 <= x0 || y1 <= y0) return;
    VkRect2D clip = {{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    // A later view can fail after the first layer bound a static pipeline.
    vka_dyn_invalidate();
    for (uint32_t l = l0; l < l0 + nl; l++) {   // a layer at a time: the vertex shader writes no layer
        VkImageView view = vka_view(im, im->f.vk, VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l, 1, NULL);
        if (!view) return;
        VkRenderingAttachmentInfo sa = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .loadOp = V.load_op_none ? VK_ATTACHMENT_LOAD_OP_NONE : VK_ATTACHMENT_LOAD_OP_LOAD,
                                        .storeOp = V.store_op_none ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = clip, .layerCount = 1,
                              .pDepthAttachment = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &da : NULL, .pStencilAttachment = &sa};
        vk.vkCmdBeginRendering(g_cb, &ri);
        float pc[6] = {0};
        VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushConstants(g_cb, g_smc_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
        vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &clip);
        vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_FRONT_AND_BACK, mask); vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_FRONT_AND_BACK, value);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
    }
}
static void clear_ds(const p_clear_ds *c) {
    vka_rp_prep_clear(&S.rt, S.has_rt);
    if (S.rc_skip || !S.has_rt || !S.rt.depth) return;
    vka_img *im = vka_tex_get(S.rt.depth, g_cb);
    if (!im || im->f.kind < 3) return;
    vka_tex_own(im, g_cb);
    VkImageAspectFlags asp = 0; unsigned sm = (unsigned)c->stencil_mask & 0xff;
    if (c->depth_mask && (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) asp |= VK_IMAGE_ASPECT_DEPTH_BIT;
    int masked = sm && sm != 0xff && (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT);   // drawn (stencil_masked)
    if (sm == 0xff && (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) asp |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!asp && !masked) return;
    uint32_t lv, l0, nl; rt_range(im, &S.rt.dview, S.rt.has_dview, &lv, &l0, &nl);
    if (lv >= im->levels || !nl) return;
    VkRect2D rc; int part = scissored(im, lv, &rc);
    if (!rc.extent.width) return;
    VkClearValue val = {.depthStencil = {c->depth, (uint32_t)c->stencil & 0xff}};
    vka_pclear pc = {-1, im, im->f.vk, asp, lv, l0, nl, rc, !part, val, val};
    if (!masked && asp && clear_in_pass(&pc)) { vka_img_written(im, sup_clear(im, lv, l0, nl, !part && asp == im->aspect)); g_stat_ops++; return; }
    vka_rp_end();
    if (masked) { stencil_masked(im, lv, l0, nl, rc, sm, (uint32_t)c->stencil & 0xff); vka_img_written(im, VKA_SUP_PART); g_stat_ops++; vka_bar_pass_end(g_cb, 0, 1, 0, 0); if (!asp) return; }
    vka_clear_outside(&pc);
    vka_img_written(im, sup_clear(im, lv, l0, nl, !part && asp == im->aspect)); g_stat_ops++;
}
static void clear_tex(const p_clear_tex *c) {
    if (S.rc_skip || !c->tex) return;
    vka_img *im = vka_tex_get(c->tex, g_cb); vka_fmt f;
    if (!im || !vka_fmt_of(c->has_view && c->view.set_format ? c->view.format : c->tex->d.format, &f)) return;
    if (c->is_uint == 2 && f.kind != 2) { VRED_ONCE("ClearTexturei requires a signed integer view"); return; }
    if (f.kind >= 3) { VRED_ONCE("ClearTexture of a depth / stencil texture (format %#x)", c->tex->d.format); return; }
    if (!(c->mask & 0xf)) return;
    vka_tex_own(im, g_cb);
    uint32_t lv = c->has_view && c->view.set_levels ? c->view.base_level : 0, l0 = (c->has_view && c->view.set_layers ? c->view.min_layer : 0) + (uint32_t)c->r.zoffset, nl = c->r.depth > 0 ? (uint32_t)c->r.depth : 1;
    if (!vka_img_lv(im, &lv)) return;
    uint32_t all = vka_img_slices(im, lv); int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    if (l0 >= all) return; if (l0 + nl > all) nl = all - l0;
    uint32_t w, h; level_size(im, lv, &w, &h);
    VkClearValue val;
    if (c->is_uint) {
        memcpy(&val.color, c->c.u, sizeof c->c.u);
        clear_integer_view(im, &f, &val.color);
    } else val.color = color_value(&f, c->c.f);
    if ((c->mask & 0xf) != 0xf) {   // some channels only: a draw over the rectangle, clipped to the level (the attachment is the UNORM format of an sRGB texture: the value is the encoded one)
        int64_t x0 = c->r.xoffset > 0 ? c->r.xoffset : 0, y0 = c->r.yoffset > 0 ? c->r.yoffset : 0, x1 = (int64_t)c->r.xoffset + c->r.width, y1 = (int64_t)c->r.yoffset + c->r.height;
        if (x1 > w) x1 = w; if (y1 > h) y1 = h;
        if (x1 <= x0 || y1 <= y0) return;
        vka_rp_end();
        color_masked(im, f.vk, f.kind, lv, l0, nl, (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}}, c->mask & 0xf, &val.color);
        vka_img_written(im, VKA_SUP_PART); g_stat_ops++; vka_bar_pass_end(g_cb, 1, 0, 0, 0);
        return;
    }
    int xfer = 0;
    if (c->r.xoffset == 0 && c->r.yoffset == 0 && (uint32_t)c->r.width >= w && (uint32_t)c->r.height >= h && f.vk == im->f.vk && (!is3d || (!l0 && nl == all))) {
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, is3d ? 0 : l0, is3d ? 1 : nl};
        xfer_img_write(g_cb, im->img);
        xfer_op_begin();
        vk.vkCmdClearColorImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.color, 1, &rg);
        xfer_op_end();
        im->block_wrote = 1;
        if (im->block_writer) { vka_xfer_flush(g_cb, VKA_CONSUME_ALL); vka_block_store(g_cb, im, lv, l0, nl, (VkRect2D){{0, 0}, {w, h}}); }
        else xfer = 1;
    } else clear_rect(im, f.vk, VK_IMAGE_ASPECT_COLOR_BIT, lv, l0, nl, (VkRect2D){{c->r.xoffset, c->r.yoffset}, {(uint32_t)c->r.width, (uint32_t)c->r.height}}, &val);
    if (g_rcl > 0 && is3d) { g_rcl--; VLOG("rc 3d cleartexture: frame %llu serial %llu %ux%ux%u fmt %#x level %u slices %u+%u of %u, rect %d,%d %dx%d, %s, value %08x %08x %08x %08x", (unsigned long long)g_frame, (unsigned long long)im->serial,
        im->w, im->h, vka_img_slices(im, 0), c->tex->d.format, lv, l0, nl, all, c->r.xoffset, c->r.yoffset, c->r.width, c->r.height, f.vk == im->f.vk ? "own format" : "view format", val.color.uint32[0], val.color.uint32[1], val.color.uint32[2], val.color.uint32[3]); }   // DM_VK_RC_LOG
    vka_img_written(im, sup_clear(im, lv, l0, nl, !c->r.xoffset && !c->r.yoffset && (uint32_t)c->r.width >= w && (uint32_t)c->r.height >= h)); g_stat_ops++;
    if (!xfer) {
        if (im->f.vk == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 && f.vk == im->f.vk && !im->block_writer) vka_bar_transfer_to_all(g_cb);
        else vka_bar_pass_end(g_cb, 1, 0, 0, 0);
    }
}

// ---------- Copies ----------
// Depth and stencil aspects: X8_D24 copies as words with D24 in the low bits, NVN's DEPTH24 layout. A DEPTH24_STENCIL8 texture → buffer copy is both aspects (ds_merge)
static VkImageAspectFlags copy_aspect(const vka_img *im, const char *what, int to_tex) {
    if (im->f.kind == 0 || im->f.kind == 1 || im->f.kind == 2) return VK_IMAGE_ASPECT_COLOR_BIT;
    if (im->f.vk == VK_FORMAT_D16_UNORM || im->f.vk == VK_FORMAT_D32_SFLOAT || im->f.vk == VK_FORMAT_X8_D24_UNORM_PACK32) return VK_IMAGE_ASPECT_DEPTH_BIT;
    if (im->f.vk == VK_FORMAT_S8_UINT) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!to_tex && im->f.vk == VK_FORMAT_D24_UNORM_S8_UINT && V.push_desc) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (V.push_desc) return VK_IMAGE_ASPECT_DEPTH_BIT;   // (ds_move does the copy)
    VRED_ONCE("%s of a packed depth-stencil texture (format %#x) needs push descriptors: left out", what, im->d.format);
    return 0;
}
// Depth formats whose NVN buffer layout is not one Vulkan copies: DEPTH24_STENCIL8 (D24 in bits 0..23 of a word, the stencil above), DEPTH32F_STENCIL8 (a float word, then a word
// with the stencil in its low byte) and DEPTH24 kept in a D32 image. The mode of vka_dspack.comp, 0 for every other format
enum { DSP_UNPACK = 1, DSP_D32S8 = 2, DSP_FLOAT24 = 4, DSP_STENCIL = 8 };
static int ds_layout(const vka_img *im) {
    int fl = im->f.vk == VK_FORMAT_D32_SFLOAT || im->f.vk == VK_FORMAT_D32_SFLOAT_S8_UINT ? DSP_FLOAT24 : 0;
    switch (im->d.format) { case NVN_FORMAT_DEPTH24: return fl; case NVN_FORMAT_DEPTH24_STENCIL8: return DSP_STENCIL | fl; case NVN_FORMAT_DEPTH32F_STENCIL8: return DSP_STENCIL | DSP_D32S8; default: return 0; }
}
static VkPipeline g_dsp; static VkPipelineLayout g_dsp_lay; static VkDescriptorSetLayout g_dsp_dsl;
static int dsp_ready(void) {
    static int st; if (st) return st > 0;
    st = -1;
    VkDescriptorSetLayoutBinding b[3]; for (uint32_t i = 0; i < 3; i++) b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 6 * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof dspack_spv, .pCode = dspack_spv};
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dsp_dsl);
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_dsp_lay);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    if (!r) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = g_dsp_lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_dsp);
        vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    if (r) { VRED("depth-stencil copy: compute pipeline %d", r); return 0; }
    st = 1; return 1;
}
// One rectangle of n layers between such an image and NVN's layout in b at o (o, row and img multiples of 4). reverse: the image's layers from the last to the first
static int ds_move(vka_img *im, unsigned lv, uint32_t layer, uint32_t n, int reverse, VkOffset3D at, uint32_t w, uint32_t h, VkBuffer b, VkDeviceSize o, size_t row, size_t img, int to_tex) {
    int mode = ds_layout(im) | (to_tex ? DSP_UNPACK : 0); uint32_t sw = (w + 3) / 4;
    VkDeviceSize al = V.sb_align > 4 ? V.sb_align : 4, zl = (VkDeviceSize)w * h * 4, sl = (VkDeviceSize)sw * h * 4;
    vka_span z, st = {0};
    if (!dsp_ready() || !vka_scratch(zl * n, al, &z) || ((mode & DSP_STENCIL) && !vka_scratch(sl * n, al, &st))) { VRED_ONCE("depth-stencil copy: no pipeline or scratch memory: left out"); return 0; }
    VkImageAspectFlags asp[2] = {VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT};
    for (int pass = 0; pass < 2; pass++) {
        if (pass == to_tex) {   // the aspects' own copies: first out of an image, last into one
            for (int a = 0; a < (mode & DSP_STENCIL ? 2 : 1); a++) for (uint32_t i = 0; i < n;) {
                VkBufferImageCopy rg[64]; uint32_t k = 0;
                for (; k < 64 && i < n; k++, i++) rg[k] = (VkBufferImageCopy){(a ? st.off + sl * i : z.off + zl * i), a ? sw * 4 : w, h, {asp[a], lv, layer + (reverse ? n - 1 - i : i), 1}, at, {w, h, 1}};
                if (to_tex) vk.vkCmdCopyBufferToImage(g_cb, a ? st.buf : z.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, k, rg); else vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, a ? st.buf : z.buf, k, rg);
            }
        } else {
            VkDeviceSize ob = o / al * al, span = (VkDeviceSize)img * (n - 1) + (VkDeviceSize)row * (h - 1) + (VkDeviceSize)w * (mode & DSP_D32S8 ? 8 : 4);
            VkDescriptorBufferInfo di[3] = {{b, ob, o - ob + span}, {z.buf, z.off, zl * n}, st.buf ? (VkDescriptorBufferInfo){st.buf, st.off, sl * n} : (VkDescriptorBufferInfo){z.buf, z.off, zl * n}};
            VkWriteDescriptorSet wr[3]; for (uint32_t i = 0; i < 3; i++) wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &di[i]};
            uint32_t pc[6] = {w, h, (uint32_t)(row / 4), (uint32_t)(img / 4), (uint32_t)((o - ob) / 4), (uint32_t)mode};
            vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsp);
            vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsp_lay, 0, 3, wr);
            vk.vkCmdPushConstants(g_cb, g_dsp_lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vk.vkCmdDispatch(g_cb, (sw + 7) / 8, (h + 7) / 8, n);
            vka_dyn_invalidate();
        }
        if (!pass) { if (to_tex) vka_bar_compute_to_transfer(g_cb); else vka_bar_transfer_to_compute(g_cb); }
    }
    return 1;
}
// The stencil half of a DEPTH24_STENCIL8 texture → buffer copy. NVN's buffer holds a word a texel, D24 in bits 0..23 and the stencil in 24..31 (Maxwell's S8Z24), but Vulkan
// copies the aspects apart: the depth aspect as such words with undefined high bytes (copied into place by the caller), the stencil as bytes. These go to scratch memory, each
// layer at a multiple of 4 (a stencil copy's offset rule), and s8merge (vka_clearmask_spv.h) puts each byte into its word's high byte
static VkPipeline g_s8m; static VkPipelineLayout g_s8m_lay; static VkDescriptorSetLayout g_s8m_dsl;
static int s8m_ready(void) {
    static int st; if (st) return st > 0;
    st = -1;
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 6 * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_s8m_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_s8merge_comp, .pCode = vka_s8merge_comp};
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_s8m_dsl);
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_s8m_lay);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    if (!r) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = g_s8m_lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_s8m);
        vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    if (r) { VRED("depth-stencil copy's stencil merge: %d", r); return 0; }
    st = 1; return 1;
}
// rg: the depth regions the caller copied into b at o (n layers); row, img: their strides in bytes (multiples of 4, o too)
static void ds_merge(vka_img *im, const VkBufferImageCopy *rg, int n, VkBuffer b, VkDeviceSize o, size_t row, size_t img) {
    uint32_t w = rg[0].imageExtent.width, h = rg[0].imageExtent.height;
    VkDeviceSize sl = ((VkDeviceSize)w * h + 3) & ~(VkDeviceSize)3, al = V.sb_align > 4 ? V.sb_align : 4;
    vka_span st;
    if (!s8m_ready() || !vka_scratch(sl * (VkDeviceSize)n, al, &st)) { VRED_ONCE("DEPTH24_STENCIL8 texture → buffer copy: no stencil merge, the stencil bytes are left"); return; }
    VkBufferImageCopy sr[64];
    for (int i = 0; i < n; i++) { sr[i] = rg[i]; sr[i].bufferOffset = st.off + (VkDeviceSize)i * sl; sr[i].bufferRowLength = w; sr[i].bufferImageHeight = h; sr[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; }
    vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, st.buf, (uint32_t)n, sr);
    vka_bar_transfer_to_compute(g_cb);   // the depth words and the stencil bytes in place before the merge reads them
    VkDeviceSize ob = o / al * al, span = (VkDeviceSize)img * (n - 1) + (VkDeviceSize)row * (h - 1) + (VkDeviceSize)w * 4;
    VkDescriptorBufferInfo di[2] = {{b, ob, o - ob + span}, {st.buf, st.off, sl * (VkDeviceSize)n}};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &di[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &di[1]}};
    uint32_t pc[6] = {w, h, (uint32_t)(row / 4), (uint32_t)(img / 4), (uint32_t)((o - ob) / 4), (uint32_t)sl};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_s8m);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_s8m_lay, 0, 2, wr);
    vk.vkCmdPushConstants(g_cb, g_s8m_lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vk.vkCmdDispatch(g_cb, (w + 7) / 8, (h + 7) / 8, (uint32_t)n);
    vka_dyn_invalidate();   // the draws' last push is no longer bound (vka_draw.c push_same)
}
// Sparse copy runs are GPU-only. Resolve the entire span before issuing any transfer.
// Keep the common contiguous case on the stack. Split copies use the existing packed scratch image.
typedef struct { VkBuffer buf; VkDeviceSize off; uint64_t physical, start, end; } bt_run;
static int bt_runs(uint64_t a, uint64_t span, bt_run *first, bt_run **split) {
    extern int nvn_sparse_copies(void);
    if (!nvn_sparse_copies() || !span || span > UINT64_MAX - a) return 0;
    bt_run *list = NULL;
    size_t count = 0, cap = 0;
    for (uint64_t at = 0; at < span;) {
        bt_run r = {.start = at};
        uint64_t n = vka_buffer_run(a + at, span - at, &r.buf, &r.off, &r.physical);
        if (!n || r.physical == a + at) { free(list); return 0; }
        r.end = at + n;
        if (!at) {
            *first = r;
            if (n == span) return 1;
        }
        if (count == cap) {
            cap = cap ? cap * 2 : 4;
            bt_run *next = realloc(list, cap * sizeof *list);
            if (!next) { free(list); return 0; }
            list = next;
        }
        list[count++] = r;
        at += n;
    }
    *split = list;
    return 1;
}
// Walk the two layouts in order. Skip pitch padding, including gaps across page boundaries.
// One copy per backing run for tight images, even when a run ends inside a row.
static void bt_move(const bt_run *r, const vka_span *s, int to_tex, size_t wb, size_t rows,
                    size_t row, size_t img, size_t packed, int nz) {
    if (row == wb) {
        wb *= rows; rows = 1;
        if (img == wb && packed == wb) { wb *= nz; nz = 1; }
    }
    for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) {
        uint64_t a = z * img + y * row, out = s->off + z * packed + y * wb;
        for (size_t left = wb; left;) {
            while (r->end <= a) r++;
            size_t n = left < r->end - a ? left : r->end - a;
            VkDeviceSize off = r->off + (a - r->start);
            VkBufferCopy c = to_tex ? (VkBufferCopy){off, out, n} : (VkBufferCopy){out, off, n};
            vk.vkCmdCopyBuffer(g_cb, to_tex ? r->buf : s->buf, to_tex ? s->buf : r->buf, 1, &c);
            a += n; out += n; left -= n;
        }
    }
}
// Buffer ↔ texture: c->src is the buffer's guest address. Rows are SetCopyRowStride bytes apart (tightly packed without it), layers / slices SetCopyImageStride
// A copy's Z is relative to its view. Check the whole interval before issuing the first batch.
static int copy_slices_fit(const vka_img *im, unsigned lv, const view_t *view, int z, int n) {
    // A 3D texture addresses slices through Z within its mip, with a single array layer.
    if (im->d.target == NVN_TEXTURE_TARGET_3D) view = NULL;
    uint32_t all = vka_img_slices(im, lv), base = view && view->set_layers ? view->min_layer : 0;
    if (base >= all || z < 0 || n <= 0) return 0;
    uint32_t available = all - base;
    if (view && view->set_layers && view->nlayers && view->nlayers < available) available = view->nlayers;
    return (uint32_t)z < available && (uint32_t)n <= available - (uint32_t)z;
}
static void copy_bt(const p_copy_b2t *c, int to_tex) {
    if (!c->tex) return;
    vka_img *im = vka_tex_get(c->tex, g_cb);
    if (!im) return;
    if (im->half) { VRED_ONCE("copy of a half-size shadow map (serial %llu): left out", (unsigned long long)im->serial); return; }
    if (to_tex) vka_tex_own(im, g_cb);
    VkImageAspectFlags asp = copy_aspect(im, to_tex ? "buffer → texture copy" : "texture → buffer copy", to_tex); if (!asp) return;
    int dsm = asp == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);   // DEPTH24_STENCIL8 → buffer: the depth aspect here, then its stencil merged (ds_merge)
    if (dsm) asp = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (im->samples > 1) { VRED_ONCE("buffer copy of a multisampled texture"); return; }
    const vka_fmt *f = &im->f;
    unsigned lv = c->has_view && c->view.set_levels ? c->view.base_level : 0, l0 = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    vka_tex_soft_copy(im, to_tex ? (int)lv : -1, g_cb);   // (restore a soft source or an omitted destination level)
    if (!vka_img_lv(im, &lv) || c->r.width <= 0 || c->r.height <= 0) return;
    size_t wb = ((size_t)c->r.width + f->bw - 1) / f->bw * f->bpb;
    size_t rows = ((size_t)c->r.height + f->bh - 1) / f->bh, row, img;
    int is3d = im->depth > 1 || c->tex->d.target == NVN_TEXTURE_TARGET_3D, nz = c->r.depth > 0 ? c->r.depth : 1;
    if (g_copy_slices && (c->r.depth < 0 || !copy_slices_fit(im, lv, c->has_view ? &c->view : NULL, c->r.zoffset, nz))) {
        VRED_ONCE("buffer copy slices out of range"); return;
    }
    size_t span = nvn_copy_bytes(wb, rows, nz, S.copy_stride, S.copy_img_stride, &row, &img);
    if (!span || span > UINT64_MAX - c->src || row / f->bpb > UINT32_MAX / f->bw || img / row > UINT32_MAX / f->bh) {
        VRED_ONCE("invalid buffer copy strides or range"); return;
    }
    if (row % f->bpb) { VRED_ONCE("buffer copy row stride %zu is not a whole number of %u-byte blocks", row, f->bpb); return; }
    VkBuffer b; VkDeviceSize o;
    vka_span s = {0}; VkDeviceSize al = asp == VK_IMAGE_ASPECT_COLOR_BIT ? (f->bpb % 4 == 0 ? f->bpb : f->bpb % 2 == 0 ? 2 * f->bpb : 4 * f->bpb) : 4;   // a whole block and a multiple of 4
    // One forward range is representable by layerCount (array) or extent.depth (volume).
    // Reverse and stencil merge need one region per slice, with every depth/stencil offset aligned to four bytes.
    int reverse = g_copy_slices && (c->flags & NVN_COPY_FLAGS_MIRROR_Z_BIT) && nz > 1;
    int whole = g_copy_slices ? !reverse && !dsm : is3d;
    int regions = whole ? 1 : nz;
    if (!g_copy_slices && regions > 64) regions = 64;
    int align_slices = g_copy_slices && regions > 1 && asp != VK_IMAGE_ASPECT_COLOR_BIT;
    size_t packed = wb * rows;
    if (align_slices) packed = (packed + 3) & ~(size_t)3;
    if (packed > SIZE_MAX / (size_t)nz) { VRED_ONCE("buffer copy staging size overflow"); return; }
    bt_run first_run, *split = NULL;
    uint64_t physical = c->src;
    const p_copy_kept *k = to_tex ? copy_kept(c) : NULL; p_copy_kept early;
    if (to_tex && !k) { early = (p_copy_kept){.row = S.copy_stride, .img = S.copy_img_stride}; if ((early.data = vka_staging_kept(c, early.row, early.img, &early.n))) k = &early; }
    if (to_tex && vka_picture_trace(c->r.width)) VLOG("[codec-trace] B2T frame=%llu tex=%llu mem=%p src=%#llx %dx%d pitch=%zu kept=%d ns=%llu",
        (unsigned long long)vka_frame(), (unsigned long long)c->tex->serial, (const void *)im->mem, (unsigned long long)c->src,
        c->r.width, c->r.height, row, k != NULL, (unsigned long long)now_ns());
    if (k) {   // the recording kept the source bytes (hle_nvn.c copy_keep), as the game reuses its staging block at once: upload them, tightly packed, from scratch memory
        size_t kr = 0, ki = 0, need = nvn_copy_bytes(wb, rows, nz, k->row, k->img, &kr, &ki);
        if (!need || need > k->n) {
            VRED_ONCE("kept buffer → texture copy: %llu bytes (row %zu, image %zu) do not cover a %dx%dx%d region of %zu-byte rows", (unsigned long long)k->n, kr, ki, c->r.width, c->r.height, nz, wb);
            return;
        }
        if (!vka_scratch(packed * (size_t)nz, al * 16, &s)) return;
        for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) memcpy(s.ptr + z * packed + y * wb, k->data + z * ki + y * kr, wb);
        b = s.buf; o = s.off; row = wb; img = packed;
    } else if (!vka_addr(c->src, span, &b, &o, NULL)) {
        if (!bt_runs(c->src, span, &first_run, &split)) {
            static _Atomic int nr;
            if (atomic_fetch_add(&nr, 1) < 8) VRED("%s at %#llx (%llu bytes) is not in placed guest RAM",
                to_tex ? "buffer → texture copy source" : "texture → buffer copy destination", (unsigned long long)c->src, (unsigned long long)span);
            return;
        }
        b = first_run.buf; o = first_run.off; physical = first_run.physical;
    }
    int bounce = !k && (split || o % al != 0 || (img % row) != 0 || (align_slices && img % 4));   // Vulkan wants block-aligned offsets and layers a whole number of rows apart
    int packed_ds = !dsm && ds_layout(im);
    int coalesce_bt = !bounce && !packed_ds && !dsm && !split && !(to_tex && im->block_writer);
    if (bounce) {
        if (!vka_scratch(packed * (size_t)nz, al * 16, &s)) { free(split); return; }
        if (to_tex && split) bt_move(split, &s, 1, wb, rows, row, img, packed, nz);
        else if (to_tex) for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) { VkBufferCopy bc = {o + z * img + y * row, s.off + z * packed + y * wb, wb}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &bc); }
        if (to_tex) vka_bar_transfer_to_transfer(g_cb);
        row = wb; img = packed;
    }
    // Keep buffer offsets ascending, including the depth words that ds_merge pairs with stencil.
    // Reverse only the image coordinate inside the requested range.
    uint32_t start = (is3d ? 0 : l0) + (uint32_t)c->r.zoffset;
    VkBuffer buf = bounce ? s.buf : b;
    VkDeviceSize offset = bounce ? s.off : o;
    if (!to_tex) {
        if (split) {
            for (const bt_run *r = split; ; r++) {
                vka_tex_gw_opaque(r->physical, r->end - r->start);
                if (r->end == span) break;
            }
        } else vka_tex_gw_opaque(physical, span);
        vka_img_read(im);
    }
    if (packed_ds && !ds_move(im, lv, start, (uint32_t)nz, reverse, (VkOffset3D){c->r.xoffset, c->r.yoffset, 0}, (uint32_t)c->r.width, (uint32_t)c->r.height, buf, offset, row, img, to_tex)) { free(split); return; }
    if (coalesce_bt) {
        if (to_tex) { if (!k) xfer_buf_read(g_cb, buf, offset, span); xfer_img_write(g_cb, im->img); }
        else { xfer_img_read(g_cb, im->img); xfer_buf_write(g_cb, buf, offset, span); }
        xfer_op_begin();
    }
    for (int first = packed_ds ? regions : 0; first < regions;) {
        VkBufferImageCopy rg[64];
        int n = regions - first < 64 ? regions - first : 64;
        for (int i = 0; i < n; i++) {
            int z = first + i;
            uint32_t slice = start + (uint32_t)(reverse ? nz - 1 - z : z);
            rg[i] = (VkBufferImageCopy){offset + z * img, (uint32_t)(row / f->bpb * f->bw), (uint32_t)((align_slices ? rows : img / row) * f->bh),
                {asp, lv, is3d ? 0 : slice, !is3d && whole ? (uint32_t)nz : 1}, {c->r.xoffset, c->r.yoffset, is3d ? (int32_t)slice : 0},
                {(uint32_t)c->r.width, (uint32_t)c->r.height, is3d && whole ? (uint32_t)nz : 1}};
        }
        if (to_tex) vk.vkCmdCopyBufferToImage(g_cb, buf, im->img, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)n, rg);
        else {
            vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, buf, (uint32_t)n, rg);
            if (dsm) ds_merge(im, rg, n, buf, rg[0].bufferOffset, row, img);
        }
        first += n;
    }
    if (coalesce_bt) xfer_op_end();
    if (to_tex) {
        vka_img_written(im, VKA_SUP_COPY);
        im->block_wrote = 1; if (im->block_writer) vka_block_store(g_cb, im, lv, is3d ? 0 : start, is3d ? 1 : (uint32_t)(whole ? nz : regions),
                                              (VkRect2D){{c->r.xoffset, c->r.yoffset}, {c->r.width, c->r.height}});
    } else {
        if (bounce) {
            if (packed_ds || dsm) vka_bar_compute_to_transfer(g_cb); else vka_bar_transfer_to_transfer(g_cb);
            size_t srow = S.copy_stride ? (size_t)S.copy_stride : wb, simg = S.copy_img_stride ? (size_t)S.copy_img_stride : srow * rows;
            if (split) bt_move(split, &s, 0, wb, rows, srow, simg, packed, nz);
            else for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) { VkBufferCopy bc = {s.off + z * packed + y * wb, o + z * simg + y * srow, wb}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &bc); }
        }
    }
    if (split) free(split);
    g_stat_ops++;
    if (!coalesce_bt) {
        if (!to_tex && !bounce && (packed_ds || dsm)) vka_bar_compute_to_all(g_cb);
        else vka_bar_transfer_to_all(g_cb);
    }
}
// A scaled or mirrored depth copy into a format the driver has no blit destination for (vka_t2tpath.h T2T_DEPTH_DRAW): per layer, a full-viewport triangle over the destination
// rectangle (the present's rot.vert, its texture coordinates an affine map onto the source rectangle, so a mirror is a negative scale) whose fragment shader samples the source
// level (nearest, as the blit) and writes gl_FragDepth, the depth test ALWAYS. One pipeline per depth format. Mario Tennis Fever fills its 7168x7168 static shadow map's level 1
// with a scaled copy of level 0 (into a 3584x3584 texture over level 1); blitted on a driver without BLIT_DST for D32, that level stayed unwritten and shadows beyond about 50 units were lost
static struct { VkFormat f; VkPipeline p; } g_dcp[8]; static int g_ndcp;
static VkPipelineLayout g_dcp_lay; static VkDescriptorSetLayout g_dcp_dsl; static VkShaderModule g_dcp_vs, g_dcp_fs; static VkSampler g_dcp_smp;
static int sample_layout(void) {
    static int failed;
    if (failed || !V.push_desc) return 0;
    VkResult r = 0;
    if (!g_dcp_lay) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
        VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
        if (!(r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dcp_dsl))) {
            VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dcp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
            r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_dcp_lay);
        }
        if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_dcp_vs);
        if (r) { VRED("sampled copy: layout / vertex shader %d", r); failed = 1; return 0; }
    }
    return 1;
}
// blend: a colour target's state. NULL selects the depth-only copy.
static VkPipeline sample_pipeline(VkFormat f, VkShaderModule fs, const VkPipelineColorBlendAttachmentState *blend) {
    VkResult r;
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_dcp_vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_ALWAYS};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    if (blend) { cb.attachmentCount = 1; cb.pAttachments = blend; }
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = blend ? 3 : 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .depthAttachmentFormat = f};
    if (blend) { rci.depthAttachmentFormat = VK_FORMAT_UNDEFINED; rci.colorAttachmentCount = 1; rci.pColorAttachmentFormats = &f; }
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = blend ? NULL : &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_dcp_lay};
    VkPipeline p = VK_NULL_HANDLE;
    if ((r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p))) { VRED_ONCE("sampled copy pipeline (format %d): %d", f, r); return VK_NULL_HANDLE; }
    return p;
}
static VkPipeline dcp_pipeline(VkFormat f) {
    for (int i = 0; i < g_ndcp; i++) if (g_dcp[i].f == f) return g_dcp[i].p;
    if (g_ndcp == 8 || !sample_layout()) return VK_NULL_HANDLE;
    if (!g_dcp_smp) {
        VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_depthcopy_frag, .pCode = vka_depthcopy_frag};
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VkResult r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &g_dcp_fs);
        if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_dcp_smp);
        if (r) { VRED("scaled depth copy: shader / sampler %d", r); g_ndcp = 8; return VK_NULL_HANDLE; }
    }
    VkPipeline p = sample_pipeline(f, g_dcp_fs, NULL);
    if (p) g_dcp[g_ndcp++] = (typeof(g_dcp[0])){f, p};
    return p;
}
// Independent cache so colour masks never consume a depth-copy entry.
static VkPipeline rect_pipeline(VkFormat f, const VkPipelineColorBlendAttachmentState *blend) {
    static struct { VkFormat f; VkPipelineColorBlendAttachmentState blend; VkPipeline p; } cache[128];
    static unsigned n;
    static VkShaderModule fs;
    for (unsigned i = 0; i < n; i++) if (cache[i].f == f && !memcmp(&cache[i].blend, blend, sizeof *blend)) return cache[i].p;
    if (n == sizeof cache / sizeof *cache || !sample_layout()) return VK_NULL_HANDLE;
    if (!fs) {
        VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_frag, .pCode = vka_rot_frag};
        if (vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs)) return VK_NULL_HANDLE;
    }
    VkPipeline p = sample_pipeline(f, fs, blend);
    if (p) cache[n++] = (typeof(cache[0])){f, *blend, p};
    return p;
}
// Pixel centres in the destination and scissor. Clip coverage only, keeping
// the original affine map even when the first corner lies outside the target.
static int rect_axis(float a, float b, int32_t *start, uint32_t *length) {
    double lo = fmax(*start, ceil(fmin(a, b) - 0.5));
    double hi = fmin((double)*start + *length, ceil(fmax(a, b) - 0.5));
    if (hi <= lo) return 0;
    *start = (int32_t)lo; *length = (uint32_t)(hi - lo);
    return 1;
}
static void draw_tex(const p_draw_tex *c) {
    float dw = c->d.x1 - c->d.x0, dh = c->d.y1 - c->d.y0;
    if (!S.has_rt || !dw || !dh || !isfinite(dw) || !isfinite(dh)) return;
    float dx = (c->s.x1 - c->s.x0) / dw, dy = (c->s.y1 - c->s.y0) / dh;
    if (!isfinite(dx) || !isfinite(dy)) return;
    VkDescriptorImageInfo ii = {.imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    VkExtent2D size;
    vka_img *src = NULL;
    for (int k = 0; k < S.rt.n && k < 8; k++) {
        const tex_t *t = S.rt.color[k];
        unsigned mask = S.d.chmask.mask >> (4 * k) & 15;
        if (!t || !mask) continue;
        VkPipelineColorBlendAttachmentState blend = {.colorWriteMask = mask};   // (32-bit members only: compared as bytes)
        if (S.d.color.blend_en & (1u << k)) vka_blend_att(&S.d.blend[k], &blend);
        const view_t *v = &S.rt.cview[k]; int hv = S.rt.has_cview[k];
        vka_fmt f; vka_img *im = vka_tex_get(t, g_cb);
        if (!im || !vka_fmt_of(hv && v->set_format ? v->format : t->d.format, &f) || f.kind || f.bw != 1 || f.bh != 1 ||
            !(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || im->samples > 1 || im->depth > 1 || im->block_writer || im->half) {
            VRED_ONCE("DrawTexture: unsupported target %d (format %#x)", k, t->d.format); continue;
        }
        uint32_t lv, layer, nl, w, h;
        rt_range(im, v, hv, &lv, &layer, &nl);
        if (lv >= im->levels || nl != 1) { VRED_ONCE("DrawTexture: expected one target layer"); continue; }
        VkRect2D rc; scissored(im, lv, &rc);
        if (!rect_axis(c->d.x0, c->d.x1, &rc.offset.x, &rc.extent.width) ||
            !rect_axis(c->d.y0, c->d.y1, &rc.offset.y, &rc.extent.height)) continue;
        if (!src && !vka_rect_source(c->h, g_cb, &src, &size, &ii)) {
            VRED_ONCE("DrawTexture: missing or unsupported 2D texture or sampler (handle %#llx)", (unsigned long long)c->h); return;
        }
        if (src != im) vka_tex_own(im, g_cb);
        if (im->m.z || src->img == im->img) { VRED_ONCE("DrawTexture: no independent destination image"); continue; }
        VkImageView dst = vka_rect_target(im, f.view, lv, layer);
        VkPipeline p = dst ? rect_pipeline(f.view, &blend) : VK_NULL_HANDLE;
        if (!dst || !p) { VRED_ONCE("DrawTexture: no view or pipeline for format %d mask %#x (push descriptors %d)", f.view, mask, V.push_desc); continue; }
        level_size(im, lv, &w, &h);
        float pc[6] = {w * dx / size.width, 0, 0, h * dy / size.height,
                       (c->s.x0 - c->d.x0 * dx) / size.width, (c->s.y0 - c->d.y0 * dy) / size.height};
        VkViewport vp = {0, 0, w, h, 0, 1};
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dst, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .loadOp = (!blend.blendEnable && blend.colorWriteMask == 0xf) ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD,
                                       .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = rc, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
        vka_xfer_flush(g_cb, VKA_CONSUME_GFX);
        vk.vkCmdBeginRendering(g_cb, &ri);
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dcp_lay, 0, 1, &wr);
        vk.vkCmdPushConstants(g_cb, g_dcp_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
        vk.vkCmdSetViewport(g_cb, 0, 1, &vp); vk.vkCmdSetScissor(g_cb, 0, 1, &rc); vk.vkCmdSetBlendConstants(g_cb, S.d.blend_color);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
        vka_dyn_invalidate();
        vka_img_written(im, VKA_SUP_PART); g_stat_draws++; g_stat_ops++;
        vka_bar_pass_end(g_cb, 1, 0, 0, 0);
    }
    vka_tex_drop(src);
}
// A copy of equal texels between a colour and a depth texture moves their bits (R32F and DEPTH32F, R32UI and DEPTH24_STENCIL8, ...), which vkCmdCopyImage does not do across aspects:
// both sides go through scratch memory in NVN's buffer layout
static int t2t_bits(vka_img *s, vka_img *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, int reverse, VkOffset3D so, VkOffset3D dd, uint32_t w, uint32_t h) {
    size_t row = ((size_t)w * s->f.bpb + 3) & ~(size_t)3; uint32_t n = ss.layerCount; vka_span b;
    if (row % s->f.bpb || !V.push_desc || !vka_scratch((VkDeviceSize)row * h * n, 16, &b)) return 0;
    for (int to = 0; to < 2; to++) {
        vka_img *im = to ? d : s; VkImageSubresourceLayers l = to ? ds : ss; VkOffset3D at = to ? dd : so; int rev = reverse && !to;
        if (to) { if (ds_layout(s)) vka_bar_compute_to_transfer(g_cb); else vka_bar_transfer_to_transfer(g_cb); }
        if (ds_layout(im)) { if (!ds_move(im, l.mipLevel, l.baseArrayLayer, n, rev, at, w, h, b.buf, b.off, row, row * h, to)) return 0; continue; }
        l.aspectMask = im->f.kind < 3 ? VK_IMAGE_ASPECT_COLOR_BIT : im->f.kind == 4 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT; l.layerCount = 1;
        for (uint32_t i = 0; i < n; i++) {
            VkBufferImageCopy r = {b.off + (VkDeviceSize)row * h * i, (uint32_t)(row / im->f.bpb), h, l, at, {w, h, 1}}; r.imageSubresource.baseArrayLayer += rev ? n - 1 - i : i;
            if (to) vk.vkCmdCopyBufferToImage(g_cb, b.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r); else vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b.buf, 1, &r);
        }
    }
    return 1;
}
// A multisampled depth or stencil texture's resolve: sample 0 of each texel (the one mode every device has), by a pass that draws nothing
static int depth_resolve(vka_img *s, vka_img *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, VkRect2D rc) {
    if (s->f.vk != d->f.vk || !(s->usage & d->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) { VRED_ONCE("depth resolve between formats %#x and %#x: left out", s->d.format, d->d.format); return 0; }
    vka_xfer_flush(g_cb, VKA_CONSUME_GFX);
    for (uint32_t i = 0; i < ds.layerCount; i++) {
        VkImageView sv = vka_view(s, s->f.vk, VK_IMAGE_VIEW_TYPE_2D, s->aspect, ss.mipLevel, 1, ss.baseArrayLayer + i, 1, NULL), dv = vka_view(d, d->f.vk, VK_IMAGE_VIEW_TYPE_2D, d->aspect, ds.mipLevel, 1, ds.baseArrayLayer + i, 1, NULL);
        if (!sv || !dv) return 0;
        // MSAA source is read-only here: STORE_OP_NONE elides MSAA tile writeback while still executing the resolve into dv
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = sv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, .resolveImageView = dv, .resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = V.store_op_none ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = rc, .layerCount = 1, .pDepthAttachment = s->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &a : NULL, .pStencilAttachment = s->aspect & VK_IMAGE_ASPECT_STENCIL_BIT ? &a : NULL};
        vk.vkCmdBeginRendering(g_cb, &ri); vk.vkCmdEndRendering(g_cb);
    }
    vka_dyn_invalidate();
    return 1;
}
// ss, ds: the copy's subresources (image levels); x0..y1: the source rectangle (swapped for a mirror); dr: the destination rectangle. 0 = not done
static int t2t_depth_draw(vka_img *s, vka_img *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, int reverse, int x0, int y0, int x1, int y1, VkRect2D dr) {
    if (!(s->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(d->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) || s->depth > 1 || d->depth > 1) {
        VRED_ONCE("scaled depth copy (serial %llu → %llu): the source cannot be sampled or the destination cannot be a depth attachment: not done", (unsigned long long)s->serial, (unsigned long long)d->serial); return 0; }
    if (s->img == d->img && ss.mipLevel == ds.mipLevel) { VRED_ONCE("scaled depth copy within one level of one image: not done"); return 0; }
    VkPipeline p = dcp_pipeline(d->f.vk);
    if (!p) { VRED_ONCE("scaled depth copy (format %d): no pipeline (push descriptors: %d): not done", d->f.vk, V.push_desc); return 0; }
    uint32_t sw, sh; level_size(s, ss.mipLevel, &sw, &sh);
    float pc[6] = {(float)(x1 - x0) / sw, 0, 0, (float)(y1 - y0) / sh, (float)x0 / sw, (float)y0 / sh};   // uv = m * p + t, p = 0..1 over the viewport
    VkViewport v = {(float)dr.offset.x, (float)dr.offset.y, (float)dr.extent.width, (float)dr.extent.height, 0, 1};
    vka_xfer_flush(g_cb, VKA_CONSUME_GFX);
    // A later view can fail after the first layer bound a static pipeline.
    vka_dyn_invalidate();
    for (uint32_t i = 0; i < ds.layerCount; i++) {
        VkImageView sv = vka_view(s, s->f.view ? s->f.view : s->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, ss.mipLevel, 1, ss.baseArrayLayer + (reverse ? ss.layerCount - 1 - i : i), 1, NULL);
        VkImageView dv = vka_view(d, d->f.vk, VK_IMAGE_VIEW_TYPE_2D, d->aspect, ds.mipLevel, 1, ds.baseArrayLayer + i, 1, NULL);
        if (!sv || !dv) return 0;
        // Full-renderArea overwrite with COMPARE_OP_ALWAYS + depthWriteEnable: DONT_CARE elides the Sysmem->GMEM depth tile load
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = dr, .layerCount = 1, .pDepthAttachment = &a};
        VkDescriptorImageInfo ii = {g_dcp_smp, sv, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
        vk.vkCmdBeginRendering(g_cb, &ri);
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dcp_lay, 0, 1, &wr);
        vk.vkCmdPushConstants(g_cb, g_dcp_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
        vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &dr);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
    }
    static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOGQ(tex, "scaled depth copy drawn (format %d has no BLIT_DST): serial %llu level %u → serial %llu level %u, %ux%u", d->f.vk,
                                                            (unsigned long long)s->serial, ss.mipLevel, (unsigned long long)d->serial, ds.mipLevel, dr.extent.width, dr.extent.height);
    return 1;
}
// A texture can share another format's image over the same bytes. A blit interprets those bytes,
// including sRGB encoding, using the VkImage's format. Stage that side in the texture's format.
static vka_fmt t2t_format(const vka_img *im, int format) {
    vka_fmt f;
    if (format != im->d.format && vka_fmt_of(format, &f) && f.kind < 3 &&
        f.bpb == im->f.bpb && f.bw == im->f.bw && f.bh == im->f.bh) return f;
    return im->f;
}
typedef struct { VkImage img; vka_imem mem; VkFormat format; uint32_t w, h; uint64_t fence; } t2t_slot;
static void t2t_free(void *arg) {
    t2t_slot *slot = arg;
    vk.vkDestroyImage(V.dev, slot->img, NULL);
    vka_imem_free(&slot->mem);
    free(slot);
}
static VkImage t2t_scratch(VkFormat format, uint32_t w, uint32_t h, int exact, VkImage exclude) {
    static t2t_slot *slots[8];
    uint64_t fence = vka_rp_fence();
    int replace = -1;
    for (int i = 0; i < 8; i++) {
        t2t_slot *slot = slots[i];
        if (!slot) { replace = i; break; }
        if (slot->img == exclude) continue;
        if (slot->format == format && (exact ? slot->w == w && slot->h == h : slot->w >= w && slot->h >= h)) {
            if (slot->fence < fence) slot->fence = fence;
            return slot->img;
        }
        if (replace < 0 || slot->fence < slots[replace]->fence) replace = i;
    }
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {w, h, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    t2t_slot *slot = calloc(1, sizeof *slot);
    if (!slot) return VK_NULL_HANDLE;
    if (vk.vkCreateImage(V.dev, &ci, NULL, &slot->img)) { free(slot); return VK_NULL_HANDLE; }
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, slot->img, &mr);
    uint32_t type = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type == UINT32_MAX || vka_imem_bind(slot->img, type, &mr, &slot->mem)) {
        vk.vkDestroyImage(V.dev, slot->img, NULL); free(slot); return VK_NULL_HANDLE;
    }
    if (slots[replace]) vka_after(slots[replace]->fence, t2t_free, slots[replace]);
    slots[replace] = slot; slot->format = format; slot->w = w; slot->h = h; slot->fence = fence;
    vka_img_bar2(g_cb, slot->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                 VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    return slot->img;
}

// Clip both ends in the common coordinate system of a one-to-one resolve.
static uint32_t resolve_axis(int32_t *src, int32_t *dst, int32_t src_n, int32_t dst_n, uint32_t src_limit, uint32_t dst_limit) {
    int64_t first = 0, end = src_n < dst_n ? src_n : dst_n;
    if (first < -(int64_t)*src) first = -(int64_t)*src;
    if (first < -(int64_t)*dst) first = -(int64_t)*dst;
    if (end > (int64_t)src_limit - *src) end = (int64_t)src_limit - *src;
    if (end > (int64_t)dst_limit - *dst) end = (int64_t)dst_limit - *dst;
    if (end <= first) return 0;
    *src += first; *dst += first;
    return (uint32_t)(end - first);
}
static void copy_t2t(const p_copy_t2t *c) {
    if (!c->src || !c->dst) return;
    vka_img *s = vka_tex_get(c->src, g_cb), *d = vka_tex_get(c->dst, g_cb);
    if (!s || !d) return;
    if (s->half || d->half) { VRED_ONCE("copy of a half-size shadow map (serials %llu, %llu): left out", (unsigned long long)s->serial, (unsigned long long)d->serial); return; }
    vka_tex_own(d, g_cb);
    unsigned sl = c->has_sv && c->sv.set_levels ? c->sv.base_level : 0, dl = c->has_dv && c->dv.set_levels ? c->dv.base_level : 0;
    unsigned sz0 = c->has_sv && c->sv.set_layers ? c->sv.min_layer : 0, dz0 = c->has_dv && c->dv.set_layers ? c->dv.min_layer : 0;
    vka_tex_soft_copy(s, -1, g_cb); vka_tex_soft_copy(d, (int)dl, g_cb);   // (restore a soft source or an omitted destination level)
    if (!vka_img_lv(s, &sl) || !vka_img_lv(d, &dl)) return;
    VkImageAspectFlags sa = s->aspect & (s->f.kind >= 3 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT), da = d->aspect;
    int bits = (sa == VK_IMAGE_ASPECT_COLOR_BIT) != (da == VK_IMAGE_ASPECT_COLOR_BIT);   // between a colour and a depth texture
    if (bits && (s->f.bpb != d->f.bpb || s->f.bw * s->f.bh * d->f.bw * d->f.bh != 1 || s->samples * d->samples != 1 || s->depth > 1 || d->depth > 1 || c->sr.width != c->dr.width || c->sr.height != c->dr.height ||
                 (c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT)))) {
        VRED_ONCE("scaled, mirrored, multisampled or size-changing copy between a color and a depth texture (formats %#x → %#x): left out", c->src->d.format, c->dst->d.format); return; }
    if (!bits) sa &= da;
    if (!sa) { VRED_ONCE("texture copy has no shared image aspect"); return; }
    int depth_convert = sa != VK_IMAGE_ASPECT_COLOR_BIT && s->f.vk != d->f.vk;
    int s3 = s->depth > 1, d3 = d->depth > 1, nz = c->sr.depth > 0 ? c->sr.depth : 1;
    int reverse = g_copy_slices && (c->flags & NVN_COPY_FLAGS_MIRROR_Z_BIT) && nz > 1;
    if (g_copy_slices) {
        s3 |= s->d.target == NVN_TEXTURE_TARGET_3D;
        d3 |= d->d.target == NVN_TEXTURE_TARGET_3D;
        if (c->sr.depth < 0 || c->dr.depth < 0 || (c->dr.depth > 0 && c->dr.depth != nz) ||
            !copy_slices_fit(s, sl, c->has_sv ? &c->sv : NULL, c->sr.zoffset, nz) ||
            !copy_slices_fit(d, dl, c->has_dv ? &c->dv : NULL, c->dr.zoffset, nz)) {
            VRED_ONCE("texture copy slices out of range or unequal"); return;
        }
    }
    uint32_t sz = (s3 ? 0 : sz0) + (uint32_t)c->sr.zoffset, dz = (d3 ? 0 : dz0) + (uint32_t)c->dr.zoffset;
    VkImageSubresourceLayers ss = {sa, sl, s3 ? 0 : sz, s3 ? 1 : (uint32_t)nz}, ds = {sa, dl, d3 ? 0 : dz, d3 ? 1 : (uint32_t)nz};
    if (ss.baseArrayLayer + ss.layerCount > s->layers || ds.baseArrayLayer + ds.layerCount > d->layers) { VRED_ONCE("texture copy layers out of range"); return; }
    VkRect2D stored = {{c->dr.xoffset, c->dr.yoffset}, {c->dr.width, c->dr.height}};
    int t2t_kind = 0;   // 0 = pure transfer (coalesceable), 1 = depth_resolve pass, 2 = t2t_bits/scratch (flush transfer_to_all)
    if (bits) {
        if (c->sr.width <= 0 || c->sr.height <= 0) return;
        if (!t2t_bits(s, d, ss, ds, reverse, (VkOffset3D){c->sr.xoffset, c->sr.yoffset, 0}, (VkOffset3D){c->dr.xoffset, c->dr.yoffset, 0}, (uint32_t)c->sr.width, (uint32_t)c->sr.height)) { VRED_ONCE("copy between a color and a depth texture (formats %#x → %#x): no scratch memory or push descriptors: left out", c->src->d.format, c->dst->d.format); return; }
        t2t_kind = 2;
        goto written;
    }
    if (c->flags & DM_COPY_RESOLVE && s->samples > 1 && d->samples == 1) {
        VkImageResolve r = {ss, {c->sr.xoffset, c->sr.yoffset, 0}, ds, {c->dr.xoffset, c->dr.yoffset, 0}, {(uint32_t)c->sr.width, (uint32_t)c->sr.height, 1}};
        if (sa != VK_IMAGE_ASPECT_COLOR_BIT || VKA_ENV("DM_VK_RESOLVE_FIT", 1)) {
            uint32_t sw, sh, dw, dh;
            level_size(s, sl, &sw, &sh); level_size(d, dl, &dw, &dh);
            r.extent.width = resolve_axis(&r.srcOffset.x, &r.dstOffset.x, c->sr.width, c->dr.width, sw, dw);
            r.extent.height = resolve_axis(&r.srcOffset.y, &r.dstOffset.y, c->sr.height, c->dr.height, sh, dh);
            if (!r.extent.width || !r.extent.height) return;
            stored = (VkRect2D){{r.dstOffset.x, r.dstOffset.y}, {r.extent.width, r.extent.height}};
        }
        if (sa == VK_IMAGE_ASPECT_COLOR_BIT) {
            xfer_img_read(g_cb, s->img); xfer_img_write(g_cb, d->img);
            xfer_op_begin();
            vk.vkCmdResolveImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
            xfer_op_end();
        }
        else if (r.srcOffset.x != r.dstOffset.x || r.srcOffset.y != r.dstOffset.y) { VRED_ONCE("depth resolve that moves its rectangle: left out"); return; }
        else if (!depth_resolve(s, d, ss, ds, stored)) return;
        else t2t_kind = 1;
        goto written;
    }
    // Depth/stencil transfers require matching formats even if the texels have the same size.
    int plain = !depth_convert && c->sr.width == c->dr.width && c->sr.height == c->dr.height && !(c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT | (g_copy_slices ? 0 : NVN_COPY_FLAGS_MIRROR_Z_BIT)))
             && s->samples == d->samples && s->f.bpb == d->f.bpb && s->f.bw == d->f.bw && s->f.bh == d->f.bh;
    // A block of a compressed texture and a texel of the same size (GPU block compression): the regions cover equally many of them, each in its own texture's texels
    int blocks = sa == VK_IMAGE_ASPECT_COLOR_BIT && s->f.bpb == d->f.bpb && (s->f.bw != d->f.bw || s->f.bh != d->f.bh) && s->samples == 1 && d->samples == 1 && !(c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT)) &&
                 (c->sr.width + s->f.bw - 1) / s->f.bw == (c->dr.width + d->f.bw - 1) / d->f.bw && (c->sr.height + s->f.bh - 1) / s->f.bh == (c->dr.height + d->f.bh - 1) / d->f.bh;
    int formats = 0;
    const vka_fmt *sf = &s->f, *df = &d->f;
    vka_fmt sv, dv;
    if (g_copy_fmt && !blocks && sa == VK_IMAGE_ASPECT_COLOR_BIT && (g_copy_slices || (!s3 && !d3))) {
        int sn = c->has_sv && c->sv.set_format ? c->sv.format : c->src->d.format;
        int dn = c->has_dv && c->dv.set_format ? c->dv.format : c->dst->d.format;
        formats = plain ? sn != dn : sn != s->d.format || dn != d->d.format || sf->srgb != df->srgb ||
                                      (sf->srgb && (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT));
        if (formats && sn != s->d.format) { sv = t2t_format(s, sn); sf = &sv; }
        if (formats && dn != d->d.format) { dv = t2t_format(d, dn); df = &dv; }
    }
    // Keep size-compatible bits when the requested conversion has no blit path.
    if (blocks || (plain && (!formats || sf->view == df->view || sf->kind || df->kind || sf->bw > 1 || sf->bh > 1 || s->samples > 1))) {
bit_copy:
        ;
        // An exact Z mirror permutes slices without filtering or converting their bits.
        int32_t src_z = s3 ? c->sr.zoffset : 0;
        int32_t dst_z = d3 ? c->dr.zoffset : 0;
        VkImageCopy r = {ss, {c->sr.xoffset, c->sr.yoffset, src_z}, ds, {c->dr.xoffset, c->dr.yoffset, dst_z},
                         {(uint32_t)c->sr.width, (uint32_t)c->sr.height, s3 || (g_copy_slices && d3) ? (uint32_t)nz : 1}};
        if (reverse) r.srcSubresource.layerCount = r.dstSubresource.layerCount = r.extent.depth = 1;
        xfer_img_read(g_cb, s->img); xfer_img_write(g_cb, d->img);
        xfer_op_begin();
        for (int i = 0; i < (reverse ? nz : 1); i++) {
            if (reverse) {
                if (s3) r.srcOffset.z = src_z + nz - 1 - i;
                else r.srcSubresource.baseArrayLayer = sz + nz - 1 - i;
                if (d3) r.dstOffset.z = dst_z + i;
                else r.dstSubresource.baseArrayLayer = dz + i;
            }
            vk.vkCmdCopyImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        }
        xfer_op_end();
    } else {   // a scaled, mirrored or format-changing copy: a blit (filtered with LINEAR_FILTER), or a draw into a depth format that is no blit destination (vka_t2tpath.h)
        VkFormat bs = s->f.vk, bd = d->f.vk;
        VkImage src = s->img, dst = d->img;
        // Without maintenance8 a blit involving a volume can address only layer zero of a 2D image.
        // For an array range, stage the volume one slice at a time through the conversion scratch.
        int mixed = g_copy_slices && s3 != d3 && (nz > 1 || ss.baseArrayLayer || ds.baseArrayLayer);
        if ((formats || mixed) && !sf->kind && !df->kind && sf->bw == 1 && df->bw == 1 && s->samples == 1 && d->samples == 1) {
            // A linear blit of two sRGB textures also needs both real formats for filtering.
            int gamma = sf->srgb != df->srgb || (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT);
            bs = gamma ? sf->view : sf->vk; bd = gamma ? df->view : df->vk;
            if (mixed || bs != s->f.vk || bd != d->f.vk) {
                if (c->sr.width <= 0 || c->sr.height <= 0 || c->dr.width <= 0 || c->dr.height <= 0) return;
                int exact = (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) && (c->dr.width > c->sr.width || c->dr.height > c->sr.height);
                if (s3 || bs != s->f.vk) src = t2t_scratch(bs, c->sr.width, c->sr.height, exact, VK_NULL_HANDLE);
                if (d3 || bd != d->f.vk) dst = t2t_scratch(bd, c->dr.width, c->dr.height, 0, src);
                if (!src || !dst) {
                    if (plain) goto bit_copy;
                    src = s->img; dst = d->img;
                    sf = &s->f; df = &d->f;
                    bs = sf->vk; bd = df->vk;
                }
            }
        }
        VkFormatProperties dp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, bd, &dp);
        int path = t2t_path(0, sf->kind, df->kind, sf->bw > 1 || df->bw > 1, s->samples > 1 || d->samples > 1, !depth_convert && (dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0);
        if (path == T2T_NONE) {
            if (plain) goto bit_copy;
            VRED_ONCE("texture copy %#x → %#x needs a draw (integer, compressed, multisampled, stencil, or into a format that is no blit destination, VkFormat %d)", c->src->d.format, c->dst->d.format, bd); return; }
        int x0 = c->sr.xoffset, x1 = x0 + c->sr.width, y0 = c->sr.yoffset, y1 = y0 + c->sr.height, t;
        if (c->flags & NVN_COPY_FLAGS_MIRROR_X_BIT) { t = x0; x0 = x1; x1 = t; }
        if (c->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) { t = y0; y0 = y1; y1 = t; }
        if (path == T2T_DEPTH_DRAW) {
            if (df->kind == 5) VRED_ONCE("scaled depth-stencil copy (format %#x) without a blit destination: its depth is copied, its stencil is not", d->d.format);
            if (!t2t_depth_draw(s, d, ss, ds, reverse, x0, y0, x1, y1, (VkRect2D){{c->dr.xoffset, c->dr.yoffset}, {(uint32_t)c->dr.width, (uint32_t)c->dr.height}})) return;
            vka_img_read(s); vka_img_written(d, VKA_SUP_COPY); g_stat_ops++; vka_bar_pass_end(g_cb, 0, 1, 0, 0); return;
        }
        VkImageBlit r = {ss, {{x0, y0, 0}, {x1, y1, 1}}, ds, {{c->dr.xoffset, c->dr.yoffset, 0}, {c->dr.xoffset + c->dr.width, c->dr.yoffset + c->dr.height, 1}}};
        VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, bs, &fp);
        if ((formats || mixed) && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) {
            if (plain) goto bit_copy;
            VRED_ONCE("texture copy source format %d cannot be blitted: skipped", bs); return;
        }
        VkFilter fl = (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) && sa == VK_IMAGE_ASPECT_COLOR_BIT && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        if (src == s->img && dst == d->img) {
            // A volume blit can reverse its Z endpoints directly. Array blits need a layer pair per region.
            if (g_copy_slices && (s3 || d3)) {
                if (mixed) {
                    VRED_ONCE("scaled texture copy between a volume and array layers"); return;
                }
                if (s3) { r.srcOffsets[0].z = sz + (reverse ? nz : 0); r.srcOffsets[1].z = sz + (reverse ? 0 : nz); }
                if (d3) { r.dstOffsets[0].z = dz; r.dstOffsets[1].z = dz + nz; }
            }
            xfer_img_read(g_cb, s->img); xfer_img_write(g_cb, d->img);
            xfer_op_begin();
            if (reverse && !s3) {
                r.srcSubresource.layerCount = r.dstSubresource.layerCount = 1;
                for (int i = 0; i < nz; i++) {
                    r.srcSubresource.baseArrayLayer = sz + nz - 1 - i;
                    r.dstSubresource.baseArrayLayer = dz + i;
                    vk.vkCmdBlitImage(g_cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
                }
            } else vk.vkCmdBlitImage(g_cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
            xfer_op_end();
        } else {
            t2t_kind = 2;
            VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            VkImageCopy in = {ss, {c->sr.xoffset, c->sr.yoffset, 0}, layer, {0, 0, 0}, {c->sr.width, c->sr.height, 1}};
            VkImageCopy out = {layer, {0, 0, 0}, ds, {c->dr.xoffset, c->dr.yoffset, 0}, {c->dr.width, c->dr.height, 1}};
            in.srcSubresource.layerCount = out.dstSubresource.layerCount = 1;
            if (src != s->img) for (int i = 0; i < 2; i++) { r.srcOffsets[i].x -= c->sr.xoffset; r.srcOffsets[i].y -= c->sr.yoffset; }
            if (dst != d->img) {
                r.dstOffsets[0] = (VkOffset3D){0, 0, 0}; r.dstOffsets[1] = (VkOffset3D){c->dr.width, c->dr.height, 1};
            }
            for (uint32_t i = 0; i < (uint32_t)nz; i++) {
                uint32_t k = s->img == d->img && dz > sz ? nz - 1 - i : i;
                uint32_t from = sz + (reverse ? nz - 1 - k : k);
                if (s3) in.srcOffset.z = (int32_t)from;
                else in.srcSubresource.baseArrayLayer = from;
                if (d3) out.dstOffset.z = (int32_t)(dz + k);
                else out.dstSubresource.baseArrayLayer = dz + k;
                r.srcSubresource = src == s->img ? in.srcSubresource : layer;
                r.dstSubresource = dst == d->img ? out.dstSubresource : layer;
                if (i) vka_bar_transfer_to_transfer(g_cb);   // the previous layer's reads finish before scratch is reused
                if (src != s->img) {
                    vk.vkCmdCopyImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, src, VK_IMAGE_LAYOUT_GENERAL, 1, &in);
                    vka_bar_transfer_to_transfer(g_cb);
                }
                vk.vkCmdBlitImage(g_cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
                if (dst != d->img) {
                    vka_bar_transfer_to_transfer(g_cb);
                    vk.vkCmdCopyImage(g_cb, dst, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &out);
                }
            }
        }
    }
written:
    vka_img_read(s);
    vka_img_written(d, VKA_SUP_COPY);
    g_stat_ops++;
    d->block_wrote = 1;
    if (d->block_writer) {
        if (!t2t_kind) vka_xfer_flush(g_cb, VKA_CONSUME_ALL);
        else if (t2t_kind == 1) vka_bar_pass_end(g_cb, 0, 1, 0, 0);
        else vka_bar_transfer_to_all(g_cb);
        vka_block_store(g_cb, d, dl, ds.baseArrayLayer, ds.layerCount, stored);
    } else if (t2t_kind == 1) vka_bar_pass_end(g_cb, 0, 1, 0, 0);
    else if (t2t_kind == 2) vka_bar_transfer_to_all(g_cb);
}

// NVN2's DLSS (OP_DLSS, hle_nvn.c "NVN2's DLSS"): the network has no Vulkan counterpart, so the replay writes the output texture itself, so the game's post chain reads a
// picture (Fire Emblem Fortune's Weave's 3D was black with the evaluation dropped). DM_VK_DLSS (live) picks how: 4 = FSR 3.1 (vka_fsr3.c, the default; 3 where it cannot run), 3 = Snapdragon GSR2 3-pass, 2 = FSR 1 with
// the jitter taken out, both in vka_dlss.c; 1 = a bilinear blit of the input subrectangle to the output size (also what 2 and 3 fall back to); 0 leaves the output unwritten (A/B).
// The colour's and the output's sRGB-ness is the textures' (NVN formats), not their images': the replay stores an sRGB texture as its UNORM twin, and one image may be shared
// by a texture and its twin. An sRGB input is read through its decoding view and an sRGB output written encoded, as DLSS reads and writes them on the console; a blit, which
// moves the stored values as they are, is used only where both textures agree
static void dlss_eval(const p_dlss *o) {
#if VKA_MLFG
    int capture = vka_mlfg_eval();
#endif
    static uint64_t n;
    // Motion refers to the previous evaluation. Even a short spatial fallback breaks that history.
    static int fsr3_valid;
    int previous_fsr3 = fsr3_valid;
    fsr3_valid = 0;
    vka_dlss_ran();
    int mode = VKA_ENV("DM_VK_DLSS", 4);
    if (mode <= 0) return;
    const tex_t *ct = o->tex[DLSS_COLOR], *ot = o->tex[DLSS_OUTPUT];
    if (!ct || !ot) { VRED_ONCE("DLSS evaluation without an input colour or an output texture: skipped"); return; }
    vka_img *s = vka_tex_get(ct, g_cb), *d = vka_tex_get(ot, g_cb);
    if (!s || !d) return;
    if ((s->aspect & VK_IMAGE_ASPECT_COLOR_BIT) == 0 || (d->aspect & VK_IMAGE_ASPECT_COLOR_BIT) == 0 || d->f.bw > 1 || d->samples > 1) {
        VRED_ONCE("DLSS stand-in: formats %#x → %#x: no colour input or an output a blit cannot write (compressed, depth or multisampled): the output stays unwritten", ct->d.format, ot->d.format); return; }
    vka_tex_own(d, g_cb);
    uint32_t sl = 0, dl = 0; if (!vka_img_lv(s, &sl) || !vka_img_lv(d, &dl)) return;
    const int sw = (int)vka_img_mip_dim(s->w, sl), sh = (int)vka_img_mip_dim(s->h, sl);
    const int dw = (int)vka_img_mip_dim(d->w, dl), dh = (int)vka_img_mip_dim(d->h, dl);
    int iw = o->iw > 0 ? o->iw : sw, ih = o->ih > 0 ? o->ih : sh, ow = o->ow > 0 ? o->ow : dw, oh = o->oh > 0 ? o->oh : dh;
    int sx = o->base[DLSS_COLOR][0], sy = o->base[DLSS_COLOR][1], dx = o->base[DLSS_OUTPUT][0], dy = o->base[DLSS_OUTPUT][1];
    {   // each combination of sizes (at most 16) at its first and its 256th evaluation: the network's (ow, oh), the game's textures, the images that stand for them, and how often the game dropped the history
        static struct { uint64_t h; uint32_t n, resets; } seen[16]; static int ns;
        const int k[] = {o->iw, o->ih, o->ow, o->oh, ct->d.width, ct->d.height, ot->d.width, ot->d.height, sw, sh, dw, dh, (int)sl, (int)dl, s == d}; uint64_t h = 1469598103934665603ull;
        for (unsigned i = 0; i < sizeof k / sizeof *k; i++) h = (h ^ (uint32_t)k[i]) * 1099511628211ull;
        int i = 0; while (i < ns && seen[i].h != h) i++;
        if (i < 16) {
            if (i == ns) { ns++; seen[i].h = h; }
            seen[i].n++; seen[i].resets += o->reset != 0;
            if (seen[i].n == 1 || seen[i].n == 256)
                VLOG("DLSS stand-in: frame %llu sizes #%d: input %dx%d of texture %dx%d (image %dx%d level %u), output %dx%d of texture %dx%d (image %dx%d level %u)%s, %u evaluations, history dropped in %u, jitter %.3f %.3f",
                     (unsigned long long)vka_frame(), i + 1, o->iw, o->ih, ct->d.width, ct->d.height, sw, sh, sl, o->ow, o->oh, ot->d.width, ot->d.height, dw, dh, dl, s == d ? ", one image for both" : "",
                     seen[i].n, seen[i].resets, o->jitter[0], o->jitter[1]);
        }
    }
    // Only form signed endpoints once the lengths fit the remaining mip extent.
    if (sx < 0 || sy < 0 || dx < 0 || dy < 0 || iw > sw - sx || ih > sh - sy || ow > dw - dx || oh > dh - dy) {
        VRED_ONCE("DLSS stand-in: rectangles past the textures (input %d,%d %dx%d of %dx%d, output %d,%d %dx%d of %dx%d): clamped", sx, sy, iw, ih, sw, sh, dx, dy, ow, oh, dw, dh);
        if (sx < 0) sx = 0;
        if (sy < 0) sy = 0;
        if (dx < 0) dx = 0;
        if (dy < 0) dy = 0;
        if (iw > sw - sx) iw = sw - sx;
        if (ih > sh - sy) ih = sh - sy;
        if (ow > dw - dx) ow = dw - dx;
        if (oh > dh - dy) oh = dh - dy;
        if (iw <= 0 || ih <= 0 || ow <= 0 || oh <= 0) return;
    }
    vka_fmt cf, of;
    if (!vka_fmt_of(ct->d.format, &cf)) cf = s->f;
    if (!vka_fmt_of(ot->d.format, &of)) of = d->f;
    const VkFormat sfmt = cf.vk == s->f.vk ? cf.view : VK_FORMAT_UNDEFINED;   // the texture's view format over its image (a format of its own: the image's view)
    const int in_srgb = sfmt != VK_FORMAT_UNDEFINED ? cf.srgb : s->f.srgb, enc = of.vk == d->f.vk ? of.srgb : d->f.srgb;
    {   // once per change: what the game hands DLSS (NGX's feature flags: 1 IsHDR, 2 MVLowRes, 4 MVJittered, 8 DepthInverted, 0x20 DoSharpening, 0x40 AutoExposure)
        static uint64_t last; uint64_t sig = (uint64_t)ct->d.format << 48 | (uint64_t)ot->d.format << 32 | o->flags;
        if (sig != last) { last = sig;
            VLOGQ(draw, "DLSS stand-in: colour NVN format %#x (VkFormat %d, %s), output NVN format %#x (VkFormat %d, %s), flags %#x (%s, auto exposure %s), pre-exposure %.3f, exposure texture %s, bias mask %s, motion scale %.3f %.3f",
                 ct->d.format, s->f.vk, in_srgb ? "sRGB: read decoded" : "linear", ot->d.format, d->f.vk, enc ? "sRGB: written encoded" : "linear", o->flags,
                 o->flags & 1 ? "HDR" : "LDR", o->flags & 0x40 ? "on" : "off", o->pre_exposure,
                 o->tex[DLSS_EXPOSURE] ? "given (not used)" : "none", o->tex[DLSS_BIAS] ? "given (not used)" : "none", o->mv[0], o->mv[1]); }
    }
    if (VKA_ENV("DM_VK_DLSS_SHOW", 0)) {   // the game's motion data as the picture: red = x, green = y, only their positive part (turn the camera both ways), in input pixels when the motion scale is 1
        vka_img *m = o->tex[DLSS_MOTION] ? vka_tex_get(o->tex[DLSS_MOTION], g_cb) : NULL; uint32_t ml = 0;
        VkImageView v = m && (m->aspect & VK_IMAGE_ASPECT_COLOR_BIT) && m->samples == 1 && vka_img_lv(m, &ml) ? vka_view(m, m->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, ml, 1, 0, 1, NULL) : VK_NULL_HANDLE;
        if (v && vka_dlss_scale(g_cb, v, o->base[DLSS_MOTION][0], o->base[DLSS_MOTION][1], iw, ih, vka_img_mip_dim(m->w, ml), vka_img_mip_dim(m->h, ml), d, dl, dx, dy, ow, oh, enc)) {
            vka_dlss_forget(); vka_img_read(m); vka_img_written(d, VKA_SUP_COPY); g_stat_ops++; return;
        }
    }
    if (mode == 4) {   // FSR 3.1 (vka_fsr3.c): its inputs as a copy record's rectangles; GSR 2 when it cannot run (a dynamic resolution, a format), which is temporal too
        p_dlss_t2t f = {0};
        f.c.src = ct; f.c.dst = ot; f.c.sr = (NVNcopyRegion){sx, sy, 0, iw, ih, 1}; f.c.dr = (NVNcopyRegion){dx, dy, 0, ow, oh, 1};
        f.depth = o->tex[DLSS_DEPTH]; f.motion = o->tex[DLSS_MOTION]; memcpy(f.jitter, o->jitter, sizeof f.jitter); memcpy(f.mv, o->mv, sizeof f.mv); f.reset = o->reset || !previous_fsr3;
        vka_img *z = f.depth ? vka_tex_get(f.depth, g_cb) : NULL, *m = f.motion ? vka_tex_get(f.motion, g_cb) : NULL;
        if (!o->base[DLSS_DEPTH][0] && !o->base[DLSS_DEPTH][1] && !o->base[DLSS_MOTION][0] && !o->base[DLSS_MOTION][1] && vka_dlss_fsr3(g_cb, s, sfmt, d, enc, z, m, &f, o)) {
            fsr3_valid = 1; vka_dlss_forget();
            vka_img_read(s); vka_img_read(z); vka_img_read(m); vka_img_written(d, VKA_SUP_COPY);
#if VKA_MLFG
            if (capture) g_mlfg_recorded |= vka_mlfg_capture(g_cb, o, s, d, z, m, mode, g_job_frame_set ? g_job_frame : g_frame, g_frame);
#endif
            g_stat_ops++; return;
        }
        mode = 3;
    }
    if (mode == 5) {   // FSR 4.1 Lite (vka_ndsr_fsr4.inc): the game's depth, motion vectors and jitter, the NPU's network; GSR 2 when it cannot run
#ifdef NX_FSR4_LITE
        vka_img *z = o->tex[DLSS_DEPTH] ? vka_tex_get(o->tex[DLSS_DEPTH], g_cb) : NULL, *m = o->tex[DLSS_MOTION] ? vka_tex_get(o->tex[DLSS_MOTION], g_cb) : NULL;
        // The Lite interface receives raw depth and motion image handles at level zero.
        // Keep subrectangles and level aliases on the existing GSR2 path.
        if (z && m && !z->base && !m->base && !z->lvk && !m->lvk &&
            !o->base[DLSS_DEPTH][0] && !o->base[DLSS_DEPTH][1] && !o->base[DLSS_MOTION][0] && !o->base[DLSS_MOTION][1] &&
            vka_dlss_fsr4(o, s, sl, sfmt, sx, sy, iw, ih, d, dl, enc, dx, dy, ow, oh, z, m)) {
            vka_dlss_forget(); vka_img_read(s); vka_img_read(z); vka_img_read(m); vka_img_written(d, VKA_SUP_COPY);
#if VKA_MLFG
            if (capture) g_mlfg_recorded |= vka_mlfg_capture(g_cb, o, s, d, z, m, mode, g_job_frame_set ? g_job_frame : g_frame, g_frame);
#endif
            g_stat_ops++; return;
        }
#endif
        mode = 3;
    }
    int used = mode >= 2 ? vka_dlss_run(g_cb, o, mode, s, sl, sfmt, sx, sy, iw, ih, d, dl, enc, dx, dy, ow, oh) : 0;
    if (used) {
        vka_img_read(s); vka_img_written(d, VKA_SUP_COPY);
#if VKA_MLFG
        // Only the temporal pass uses these textures. A spatial substitution returns 2.
        if (capture && used == 3 && o->tex[DLSS_DEPTH] && o->tex[DLSS_MOTION]) {
            // Reuse the images the temporal pass resolved. Never fill an absent texture for generation.
            vka_img *z = vka_tex_acquire(o->tex[DLSS_DEPTH]->serial), *m = vka_tex_acquire(o->tex[DLSS_MOTION]->serial);
            if (vka_mlfg_capture(g_cb, o, s, d, z, m, used, g_job_frame_set ? g_job_frame : g_frame, g_frame)) {
                vka_img_read(z); vka_img_read(m);
                g_mlfg_recorded = 1;
            }
            vka_tex_drop(m); vka_tex_drop(z);
        }
#endif
        g_stat_ops++; return;
    }
    if (in_srgb != enc) {   // the bilinear scale through the decoding view, encoded for an sRGB output: a blit would carry one texture's encoding into the other
        VkImageView v = (s->usage & VK_IMAGE_USAGE_SAMPLED_BIT) && s->samples == 1 && !s->f.kind ? vka_view(s, sfmt ? sfmt : s->f.view, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, sl, 1, 0, 1, NULL) : VK_NULL_HANDLE;
        if (vka_dlss_scale(g_cb, v, sx, sy, iw, ih, sw, sh, d, dl, dx, dy, ow, oh, enc)) { vka_img_read(s); vka_img_written(d, VKA_SUP_COPY); g_stat_ops++; return; }
        VRED_ONCE("DLSS stand-in: input and output differ in sRGB (NVN formats %#x → %#x) and the encoding copy cannot run: a blit, whose picture is off in brightness", ct->d.format, ot->d.format);
    }
    if ((s->f.kind && s->f.kind < 3) || s->f.kind != d->f.kind || s->f.bw > 1 || s->samples > 1) {
        VRED_ONCE("DLSS stand-in: formats %#x → %#x cannot be blitted (integer, compressed or multisampled): the output stays unwritten", ct->d.format, ot->d.format); return; }
    VkImageBlit r = {{VK_IMAGE_ASPECT_COLOR_BIT, sl, 0, 1}, {{sx, sy, 0}, {sx + iw, sy + ih, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, dl, 0, 1}, {{dx, dy, 0}, {dx + ow, dy + oh, 1}}};
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, s->f.vk, &fp);
    VkFilter fl = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    vk.vkCmdBlitImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
    vka_img_read(s); vka_img_written(d, VKA_SUP_COPY); g_stat_ops++;
    vka_bar_transfer_to_all(g_cb);
    n++;
    if (n == 1 || (!(n & (n - 1)) && n <= 4096))
        VLOGQ(draw, "DLSS stand-in (%s): %dx%d at %d,%d of %#x %ux%u → %dx%d at %d,%d of %#x %ux%u, reset %u, jitter %.3f %.3f (%llu evaluations)", fl == VK_FILTER_LINEAR ? "bilinear" : "nearest",
             iw, ih, sx, sy, ct->d.format, (uint32_t)sw, (uint32_t)sh, ow, oh, dx, dy, ot->d.format, (uint32_t)dw, (uint32_t)dh, o->reset, o->jitter[0], o->jitter[1], (unsigned long long)n);
}

static void not_yet(uint32_t op) {
    g_stat_skipped++;
    VRED_ONCE("DrawTexture (op %u) is not on Vulkan yet: skipped from now on", op);
}
static int rc_known(uint64_t a, const rc_ent *e, uint64_t *v) {   // a counter at a: 1 = known (*v), 0 = unknown (the condition draws; Render conditions, above)
    if (e && (e->kind == RCK_TS || VKA_ENV("DM_VK_RC_QUERY_MEM", 0) == 0)) {   // DM_VK_RC_QUERY_MEM=1: other counters' records read from memory, as before a9f7d1ac (A/B only)
        if (e->kind == RCK_CONST) return 0;
        if (!rc_sub_done(e->sub)) { if (e->kind != RCK_TS) return 0; *v = 0; return 1; }
    }
    if (!vka_addr(a, 8, NULL, NULL, NULL)) return 0;
    memcpy(v, (const void *)(uintptr_t)a, 8); return 1;
}
// DM_VK_RC_LOG=<lines>: render-conditional diagnostics, `rc` lines from the replay thread: each counter reset and report (type, address, submission), each condition (mode, the
// two counters as memory holds them at record time, the last report posted to each address, its submission and whether post_run has written it yet: "pending" = the value read
// is older than that report), and what the block it opened did (draws, clears and dispatches run or skipped, the first keys and clear targets)
static struct { uint64_t addr, sub; uint32_t type; } g_rcr[16384];   // the last report posted per address (open addressing)
static struct { int on, skip; uint32_t nd, nc, nx; uint64_t k[3]; char clr[200]; size_t cl; } g_rcb;
static int rcr_find(uint64_t a) { for (uint32_t i = (uint32_t)(a >> 4) & 16383, k = 0; k < 16384; k++, i = (i + 1) & 16383) if (g_rcr[i].addr == a || !g_rcr[i].addr) return (int)i; return -1; }
static void rcl_side(char *b, size_t n, uint64_t a) {
    uint64_t v = 0; int mem = vka_addr(a, 8, NULL, NULL, NULL) != 0; if (mem) memcpy(&v, (const void *)(uintptr_t)a, 8);
    const rc_ent *e = rcm_find(a); int pend = e && !rc_sub_done(e->sub);
    int i = rcr_find(a);
    if (i < 0 || !g_rcr[i].addr) { snprintf(b, n, "%#llx mem %llu%s, no report seen", (unsigned long long)a, (unsigned long long)v, mem ? "" : " (unmapped)"); return; }
    uint64_t d = atomic_load(&g_rc_done);
    snprintf(b, n, "%#llx mem %llu%s, last report type %u in sub %llu (%s)%s", (unsigned long long)a, (unsigned long long)v, mem ? "" : " (unmapped)", g_rcr[i].type, (unsigned long long)g_rcr[i].sub,
             g_rcr[i].sub == g_n_sub ? "this submission" : d >= g_rcr[i].sub ? "written" : "PENDING", !e ? "" : e->kind == RCK_CONST ? " [constant counter: unknown]" : !pend ? " [done: memory]" : e->kind == RCK_TS ? " [timestamp in flight: reads 0]" : " [counted query in flight: unknown]");
}
static void rcl_key(const prog_t *pr, uint64_t *k) {
    vka_progsh ps; if (!pr || !vka_prog_shaders(pr, &ps)) return;
    vka_shader *s = ps.sh[NVN_SHADER_STAGE_FRAGMENT] ? ps.sh[NVN_SHADER_STAGE_FRAGMENT] : ps.sh[NVN_SHADER_STAGE_COMPUTE] ? ps.sh[NVN_SHADER_STAGE_COMPUTE] : ps.sh[0] ? ps.sh[0] : ps.sh[7];
    if (s) *k = s->key;
}
static void rcl_flush(void) {
    if (!g_rcb.on) return;
    g_rcl--; VLOG("rc block: frame %llu %s: %u draws, %u clears, %u dispatches; keys %016llx %016llx %016llx; clears%s", (unsigned long long)g_frame, g_rcb.skip == 1 ? "SKIPPED" : g_rcb.skip == 2 ? "on the GPU" : "run",
                  g_rcb.nd, g_rcb.nc, g_rcb.nx, (unsigned long long)g_rcb.k[0], (unsigned long long)g_rcb.k[1], (unsigned long long)g_rcb.k[2], g_rcb.cl ? g_rcb.clr : " none");
    memset(&g_rcb, 0, sizeof g_rcb);
}
static void rcl_clear_note(const char *what, const tex_t *t) {
    if (g_rcb.cl >= sizeof g_rcb.clr - 48) return;
    g_rcb.cl += (size_t)snprintf(g_rcb.clr + g_rcb.cl, sizeof g_rcb.clr - g_rcb.cl, " %s", what);
    if (t) g_rcb.cl += (size_t)snprintf(g_rcb.clr + g_rcb.cl, sizeof g_rcb.clr - g_rcb.cl, "(ser %llu %ux%ux%u fmt %#x)", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.depth, t->d.format);
}
static void rcl_op(uint32_t op, const void *a) {   // after the op ran
    static int init; if (!init) { init = 1; g_rcl = VKA_ENV("DM_VK_RC_LOG", 0); }
    if (g_rcl <= 0) { g_rcl = 0; return; }
    if (g_frame < (uint64_t)VKA_ENV("DM_VK_RC_LOG_FROM", 0)) { if (op == OP_REPORT_COUNTER) { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, (const uint8_t *)a + 8, 8); int i = rcr_find(ad); if (i >= 0) { g_rcr[i].addr = ad; g_rcr[i].sub = g_n_sub; g_rcr[i].type = (uint32_t)t; } post((pop){4, 0, 0, 0, g_n_sub}); } return; }
    switch (op) {
    case OP_RESET_COUNTER: { uint64_t t; memcpy(&t, a, 8); g_rcl--; VLOG("rc reset: frame %llu sub %llu type %llu", (unsigned long long)g_frame, (unsigned long long)g_n_sub, (unsigned long long)t); break; }
    case OP_REPORT_COUNTER: { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, (const uint8_t *)a + 8, 8);
        int i = rcr_find(ad); if (i >= 0) { g_rcr[i].addr = ad; g_rcr[i].sub = g_n_sub; g_rcr[i].type = (uint32_t)t; }
        post((pop){4, 0, 0, 0, g_n_sub});
        if (t != NVN_COUNTER_TYPE_TIMESTAMP && t != NVN_COUNTER_TYPE_TIMESTAMP_TOP) { g_rcl--; VLOG("rc report: frame %llu sub %llu type %llu at %#llx (draw %llu of the submission)", (unsigned long long)g_frame,
                                                                                                    (unsigned long long)g_n_sub, (unsigned long long)t, (unsigned long long)ad, (unsigned long long)(g_stat_draws - g_sub_draws0)); }
        break; }
    case OP_RENDER_COND: { const p_render_cond *rc = a; rcl_flush();
        if (rc->mode >= 2) { g_rcl--; VLOG("rc enable: frame %llu %d", (unsigned long long)g_frame, rc->mode == 2); break; }
        char x[200], y[200]; rcl_side(x, sizeof x, rc->addr); rcl_side(y, sizeof y, rc->addr + 16);
        g_rcl--; VLOG("rc cond: frame %llu sub %llu %s: %s | %s -> %s", (unsigned long long)g_frame, (unsigned long long)g_n_sub, rc->mode ? "draw if not equal" : "draw if equal", x, y, S.rc_skip ? "SKIP" : S.rc_gpu ? "GPU" : "draw");
        if (S.rc_gpu) { g_rcl--; VLOG("rc gpu: query slot %u, %s", S.rc_slot, S.rc_inv ? "drawn if it read 0" : "drawn if it read samples"); }
        g_rcb.on = 1; g_rcb.skip = S.rc_skip ? 1 : S.rc_gpu ? 2 : 0; break; }
    case OP_DRAW: case OP_DRAW_IDX: if (g_rcb.on) { if (g_rcb.nd < 3) rcl_key(S.d.bst[NVN_SHADER_STAGE_FRAGMENT] ? S.d.bst[NVN_SHADER_STAGE_FRAGMENT] : S.d.bst[0] ? S.d.bst[0] : S.d.bst[7], &g_rcb.k[g_rcb.nd]); g_rcb.nd++; } break;
    case OP_DISPATCH: if (g_rcb.on) { if (g_rcb.nd + g_rcb.nx < 3) rcl_key(S.d.cprog, &g_rcb.k[g_rcb.nd + g_rcb.nx]); g_rcb.nx++; } break;
    case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI: if (g_rcb.on) { const p_clear_color *c = a; g_rcb.nc++; rcl_clear_note("color", S.has_rt && c->index >= 0 && c->index < 8 && c->index < S.rt.n ? S.rt.color[c->index] : NULL); } break;
    case OP_CLEAR_DS: if (g_rcb.on) { g_rcb.nc++; rcl_clear_note("depth", S.has_rt ? S.rt.depth : NULL); } break;
    case OP_CLEAR_TEX: if (g_rcb.on) { const p_clear_tex *c = a; g_rcb.nc++; rcl_clear_note("tex", c->tex); } break;
    default: break;
    }
}

// Indirect mesh draws. NVN2's nvnCommandBufferDrawMeshTasksIndirect record is {count, first} (as its direct form's arguments: task workgroups, or mesh workgroups without a task
// shader; the Mac path nvn_geometry.inc mesh_tasks_draw / mdx_run), while vkCmdDrawMeshTasksIndirectEXT reads {x, y, z}: drawn from the record itself, x was the count, y the
// first workgroup (0 in practice, so nothing was drawn) and z the word after the record. The record is usually written on the GPU earlier in the submission (a culling
// compute: Ocarina of Time's foliage), so it is turned into {count, 1, 1} in scratch memory on the GPU, outside a render pass: when a pass is about to open and no scan was
// made since the last write that could change a record (a dispatch, buffer copy or fill, texture-to-buffer copy, inline update), mdx_scan looks ahead in replay order (this
// list, the lists that called it) up to that next write, copies every indirect mesh record it meets, and the draws find their copies (vka_mdx_args). A draw whose record
// was not copied that way (met inside an open pass after a scan) ends the pass and has its own copy made: a split, counted. The first workgroup is not applied (the
// translated task / mesh shaders read their workgroup's number as WorkgroupId.x; [RED] once when a record as the CPU sees it has one). DM_VK_MESH_IND=0 draws from the
// record itself, as before (nothing)
enum { MDX_MAX = 1024 };
static struct { uint64_t ind; VkBuffer buf; VkDeviceSize off; } g_mdx[MDX_MAX];
static int g_mdx_n, g_mdx_oldest; static uint64_t g_mdx_ep = 1, g_mdx_scan_ep, g_mdx_sub = ~0ull, g_mdx_copies, g_mdx_splits, g_mdx_scans;
static const uint8_t *g_xret[17]; static int g_nxret;   // exec's return points (the records after each OP_CALL being run), for the look-ahead
static void mdx_write(void) { if (g_mdx_n || g_mdx_scan_ep == g_mdx_ep) { g_mdx_ep++; g_mdx_n = 0; } }
static void mdx_sub(void) { if (g_mdx_sub != g_n_sub) { g_mdx_sub = g_n_sub; g_mdx_ep++; g_mdx_n = 0; } }
static int mdx_find(uint64_t ind) { for (int i = 0; i < g_mdx_n; i++) if (g_mdx[i].ind == ind) return i; return -1; }
static int mdx_on(void) { return vka_mesh_on() && VKA_ENV("DM_VK_MESH_IND", 1); }

#include "vka_quad_indirect_spv.h"
enum { QDX_MAX = 1024, QDX_MAX_QUADS = 262144 };
static struct { uint64_t ind; VkBuffer buf; VkDeviceSize off; } g_qdx[QDX_MAX];
static int g_qdx_n, g_qdx_oldest, g_qdx_pipe_state, g_qdx_ib_failed;
static uint64_t g_qdx_ep = 1, g_qdx_scan_ep, g_qdx_sub = ~0ull, g_qdx_copies, g_qdx_splits, g_qdx_scans;
static VkDescriptorSetLayout g_qdx_dsl;
static VkPipelineLayout g_qdx_pl;
static VkPipeline g_qdx_pipe;
static VkBuffer g_qdx_ib;
static VkDeviceMemory g_qdx_ib_mem;
static void qdx_write(void) { if (g_qdx_n || g_qdx_scan_ep == g_qdx_ep) { g_qdx_ep++; g_qdx_n = 0; } }
static void qdx_sub(void) { if (g_qdx_sub != g_n_sub) { g_qdx_sub = g_n_sub; g_qdx_ep++; g_qdx_n = 0; } }
static int qdx_find(uint64_t ind) { for (int i = 0; i < g_qdx_n; i++) if (g_qdx[i].ind == ind) return i; return -1; }
static int qdx_on(void) { return V.push_desc && vk.vkCmdPushDescriptorSetKHR && VKA_ENV("DM_VK_QUAD_IND", 1); }

// Keep the writer's own arguments and the rest of its pass. The next game
// barrier retires these copies even if the pass has since closed. A transfer
// or a new submission already advances the epoch. Leave empty scans alone.
static uint64_t g_mdx_writer, g_qdx_writer;
void vka_ind_writer(void) {
    if (!VKA_ENV("DM_VK_IND_WRITER", 1)) return;
    if (g_mdx_n) g_mdx_writer = g_mdx_ep;
    if (g_qdx_n) g_qdx_writer = g_qdx_ep;
}

// Same recorded-command traversal as ind_scan_collect. Bound lookahead and
// stop at waits. Never execute callbacks or touch guest argument contents.
static void watch_collect(dispatch_watch *w, const crumb_source *src) {
    w->pages = nvn_sparse_gen();
    w->segments = vka_mem_gen();
    w->count = w->clipped = 0;
    const uint8_t *p = g_watch_next, *ret[17];
    int nret = g_nxret;
    if (!p || (unsigned)nret > 17 || !src->n) return;
    memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    for (int guard = 0, indirect = 0; guard < 1024 && indirect < 64; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h);
        const uint8_t *a = p + 8;
        if (h.op == OP_END) { if (!nret) return; p = ret[--nret]; continue; }
        if (h.size < 8 || h.op == OP_WAIT_EVENT || h.op == OP_WAIT_SYNC) return;
        if (h.op == OP_JUMP || h.op == OP_CALL) {
            if (h.size < 16) return;
            if (h.op == OP_CALL) { if (nret >= 16) return; ret[nret++] = p + h.size; }
            memcpy(&p, a, sizeof p);
            if (!p) return;
            continue;
        }
        p += h.size;
        if (h.op != OP_DISPATCH || h.size < 8 + sizeof(p_dispatch)) continue;
        p_dispatch dp; memcpy(&dp, a, sizeof dp);
        if (!dp.ind || (dp.ind & 3) || dp.ind > UINT64_MAX - 12) continue;
        indirect++;
        VkBuffer buf;
        VkDeviceSize off;
        if (vka_buffer_run(dp.ind, 12, &buf, &off, NULL) != 12 || !buf || (off & 3) || buf == g_crumb_buf.buf) continue;
        for (unsigned i = 0; i < src->n; i++) {
            const crumb_range *r = &src->range[i];
            if (buf != r->buf || off < r->off || r->size < 12 || off - r->off > r->size - 12) continue;
            unsigned j = 0;
            for (; j < w->count; j++) {
                watch_record prev = w->records[j];
                if (prev.off == off && src->range[prev.range].buf == buf) break;
            }
            if (j == w->count) {
                if (j == WATCH_COUNT) { w->clipped = 1; return; }
                w->records[w->count++] = (watch_record){i, off};
            }
            break;
        }
    }
    w->clipped = 1;
}


// Collect unique indirect records in replay order up to the next buffer-writing command (kind: 0 = mesh, 1 = quads).
static int ind_scan_collect(const uint8_t *p, int kind, uint64_t *q, int qmax) {
    int nq = 0;
    const uint8_t *ret[17]; int nret = g_nxret; memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    for (int guard = 0; guard < 200000 && nq < qmax; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.op == OP_END) { if (!nret) break; p = ret[--nret]; continue; }
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); continue; }
        if (h.op == OP_CALL) { if (nret == 17) break; ret[nret++] = p + h.size; memcpy(&p, a, 8); continue; }
        if (h.op == OP_DISPATCH || h.op == OP_COPY_B2B || h.op == OP_CLEAR_BUF || h.op == OP_COPY_T2B || h.op == OP_UPDATE_UB || h.op == OP_MESSAGE_RESET) break;
        if (h.op == OP_DRAW) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t);
            int match = kind ? (d->prim == NVN_DRAW_PRIMITIVE_QUADS && d->ind && !d->mdi_cnt && qdx_find(d->ind) < 0)
                             : (d->prim == NVN_PRIM_MESH && d->ind && mdx_find(d->ind) < 0);
            if (match) { int dup = 0; for (int k = 0; k < nq && !dup; k++) dup = q[k] == d->ind; if (!dup) q[nq++] = d->ind; } }
        if (h.size < 8) break;
        p += h.size;
    }
    return nq;
}
// Each conversion gets fresh scratch space. Recorded draws retain that buffer and offset, so only the lookup
// entry needs eviction. Replace the oldest on a successful conversion. One scan collects at most 256 records.
static int ind_slot(int *count, int *oldest, int capacity) {
    if (*count < capacity) {
        if (!*count) *oldest = 0;
        return (*count)++;
    }
    int i = *oldest;
    *oldest = (i + 1) % capacity;
    return i;
}
static void mdx_copy(const uint64_t *inds, int n) {
    vka_span s;
    if (!n) return;
    if (!vka_scratch(16 * (VkDeviceSize)n, 16, &s)) { VRED_ONCE("indirect mesh draws: no scratch memory for the {count, 1, 1} copies"); return; }
    vka_bar_mem2(g_cb, VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                 VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, 0);   // after what wrote the records
    for (int k = 0; k < n; k++) {
        VkBuffer b; VkDeviceSize o; VkDeviceSize d = s.off + 16 * (VkDeviceSize)k;
        if (!vka_indirect_range(inds[k], 8, &b, &o) || (o & 3)) continue;   // (the draw skips it, logged there)
        VkBufferCopy c = {o, d, 4}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &c);
        vk.vkCmdFillBuffer(g_cb, s.buf, d + 4, 8, 1);
        int i = ind_slot(&g_mdx_n, &g_mdx_oldest, MDX_MAX);
        g_mdx[i].ind = inds[k]; g_mdx[i].buf = s.buf; g_mdx[i].off = d; g_mdx_copies++;
        uint32_t w[2] = {0};
        if (vka_cpu_read(inds[k], w, sizeof w) && w[1]) VRED_ONCE("indirect mesh draw record at %#llx has first workgroup %u (as the CPU sees it): not applied", (unsigned long long)inds[k], w[1]);
    }
    vka_bar_mem2(g_cb, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, 0);   // before the indirect reads
    if (g_mdx_scans + g_mdx_splits == 1 || (g_mdx_scans + g_mdx_splits) % 20000 == 0)
        VLOGQ(draw, "indirect mesh draws: {count, first} records copied as {count, 1, 1}: %llu copies, %llu look-aheads, %llu render passes split for one", (unsigned long long)g_mdx_copies,
             (unsigned long long)g_mdx_scans, (unsigned long long)g_mdx_splits);
}
// The indirect mesh draws from record p on (this list, then the lists that called it) up to the next write that could change a record; the copies made
static void mdx_scan(const uint8_t *p) {
    enum { QMAX = 256 }; uint64_t q[QMAX];
    int nq = ind_scan_collect(p, 0, q, QMAX);
    g_mdx_scan_ep = g_mdx_ep;
    if (nq) { g_mdx_scans++; mdx_copy(q, nq); }
}
// Before a draw record: the look-ahead when a pass is about to open, a pass split for an indirect mesh draw it did not cover
static void mdx_before_draw(const uint8_t *p, const p_draw *d) {
    if (!mdx_on()) return;
    mdx_sub();
    int ind_mesh = d && d->prim == NVN_PRIM_MESH && d->ind;
    if (!vka_rp_on()) { if (g_mdx_scan_ep != g_mdx_ep || (ind_mesh && mdx_find(d->ind) < 0)) mdx_scan(p); return; }
    if (ind_mesh && mdx_find(d->ind) < 0) { vka_rp_end(); g_mdx_splits++; mdx_scan(p); }
}
int vka_mdx_args(uint64_t ind, VkBuffer *b, VkDeviceSize *o) {
    if (!mdx_on()) return vka_indirect_range(ind, 12, b, o) && !(*o & 3);
    int i = mdx_find(ind); if (i < 0) return 0;
    *b = g_mdx[i].buf; *o = g_mdx[i].off; return 1;
}

static int qdx_pipe_fail(void) {
    if (g_qdx_pl) { vk.vkDestroyPipelineLayout(V.dev, g_qdx_pl, NULL); g_qdx_pl = VK_NULL_HANDLE; }
    if (g_qdx_dsl) { vk.vkDestroyDescriptorSetLayout(V.dev, g_qdx_dsl, NULL); g_qdx_dsl = VK_NULL_HANDLE; }
    VRED("indirect quad draws: failed to create compute conversion pipeline");
    g_qdx_pipe_state = -1;
    return 0;
}
static int qdx_init_pipe(void) {
    if (g_qdx_pipe_state) return g_qdx_pipe_state > 0;
    VkDescriptorSetLayoutBinding b = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
    VkPushConstantRange pc = {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = 4};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &g_qdx_dsl)) return qdx_pipe_fail();
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_qdx_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (vk.vkCreatePipelineLayout(V.dev, &lci, NULL, &g_qdx_pl)) return qdx_pipe_fail();
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof quad_indirect_spv, .pCode = quad_indirect_spv};
    if (vk.vkCreateShaderModule(V.dev, &sm, NULL, &mod)) return qdx_pipe_fail();
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"},
        .layout = g_qdx_pl};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_qdx_pipe);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r || !g_qdx_pipe) return qdx_pipe_fail();
    g_qdx_pipe_state = 1;
    return 1;
}
static VkBuffer qdx_ib_fail(VkBuffer b, VkDeviceMemory mem) {
    if (mem) vk.vkFreeMemory(V.dev, mem, NULL);
    if (b) vk.vkDestroyBuffer(V.dev, b, NULL);
    g_qdx_ib_failed = 1;
    VRED("indirect quad draws: failed to allocate %llu-quad index buffer", (unsigned long long)QDX_MAX_QUADS);
    return VK_NULL_HANDLE;
}
VkBuffer vka_qdx_ib(void) {
    if (g_qdx_ib || g_qdx_ib_failed) return g_qdx_ib;
    VkDeviceSize sz = (VkDeviceSize)QDX_MAX_QUADS * 6 * sizeof(uint32_t);
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *p = NULL;
    if (vk.vkCreateBuffer(V.dev, &bci, NULL, &b)) return qdx_ib_fail(b, mem);
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &mem) || vk.vkBindBufferMemory(V.dev, b, mem, 0) || vk.vkMapMemory(V.dev, mem, 0, sz, 0, &p))
        return qdx_ib_fail(b, mem);
    vka_qdx_fill_indices((uint32_t *)p, QDX_MAX_QUADS);
    vk.vkUnmapMemory(V.dev, mem);
    g_qdx_ib = b; g_qdx_ib_mem = mem;
    return g_qdx_ib;
}
static void qdx_phase_barrier(VkCommandBuffer cb, int phase) {
    if (phase == 1) vka_bar_transfer_to_compute(cb);
    else vka_bar_mem2(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, 0);
}
static void qdx_convert(const uint64_t *inds, int n) {
    if (!n) return;
    if (!qdx_init_pipe()) return;
    VkDeviceSize align = V.sb_align < 64 ? 64 : V.sb_align, stride = (64 + align - 1) / align * align;
    vka_span s;
    if (!vka_scratch((VkDeviceSize)n * stride, stride, &s)) { VRED_ONCE("indirect quad draws: no scratch memory for conversion"); return; }
    memset(s.ptr, 0, (size_t)((VkDeviceSize)n * stride));
    vka_bar_mem2(g_cb, VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                 VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, 0);
    uint64_t vi[256]; VkDeviceSize vo[256]; int nv = 0;
    for (int k = 0; k < n && k < 256; k++) {
        VkBuffer b; VkDeviceSize o;
        if (!vka_indirect_range(inds[k], 16, &b, &o) || (o & 3)) continue;
        VkDeviceSize d = s.off + (VkDeviceSize)k * stride;
        VkBufferCopy c = {o, d, 16}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &c);
        vi[nv] = inds[k]; vo[nv++] = d;
    }
    if (!nv) return;
    qdx_phase_barrier(g_cb, 1);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_qdx_pipe);
    uint32_t max_q = QDX_MAX_QUADS;
    vk.vkCmdPushConstants(g_cb, g_qdx_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof max_q, &max_q);
    for (int k = 0; k < nv; k++) {
        VkDescriptorBufferInfo bi = {s.buf, vo[k], 64};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_qdx_pl, 0, 1, &w);
        vk.vkCmdDispatch(g_cb, 1, 1, 1);
        int i = ind_slot(&g_qdx_n, &g_qdx_oldest, QDX_MAX);
        g_qdx[i].ind = vi[k]; g_qdx[i].buf = s.buf; g_qdx[i].off = vo[k] + 32; g_qdx_copies++;
    }
    qdx_phase_barrier(g_cb, 2);
    vka_dyn_invalidate();
    if (g_qdx_scans + g_qdx_splits == 1 || (g_qdx_scans + g_qdx_splits) % 20000 == 0)
        VLOGQ(draw, "indirect quad draws: %llu conversions, %llu look-aheads, %llu render passes split", (unsigned long long)g_qdx_copies,
             (unsigned long long)g_qdx_scans, (unsigned long long)g_qdx_splits);
}
static void qdx_scan(const uint8_t *p) {
    enum { QMAX = 256 }; uint64_t q[QMAX];
    int nq = ind_scan_collect(p, 1, q, QMAX);
    g_qdx_scan_ep = g_qdx_ep;
    if (nq) { g_qdx_scans++; qdx_convert(q, nq); }
}
static void qdx_before_draw(const uint8_t *p, const p_draw *d) {
    if (!qdx_on()) return;
    qdx_sub();
    int ind_quad = d && d->prim == NVN_DRAW_PRIMITIVE_QUADS && d->ind && !d->mdi_cnt;
    if (!vka_rp_on()) { if (g_qdx_scan_ep != g_qdx_ep || (ind_quad && qdx_find(d->ind) < 0)) qdx_scan(p); return; }
    if (ind_quad && qdx_find(d->ind) < 0) { vka_rp_end(); g_qdx_splits++; qdx_scan(p); }
}
int vka_qdx_args(uint64_t ind, VkBuffer *b, VkDeviceSize *o) {
    if (!qdx_on()) return 0;
    int i = qdx_find(ind); if (i < 0) return 0;
    if (b) *b = g_qdx[i].buf;
    if (o) *o = g_qdx[i].off;
    return 1;
}

// Mesh draws through compute (vka_memu_draw.inc, docs/reference/rendering.md "Mesh draws through compute"): when a render pass is about to open, memu_scan looks ahead in
// replay order (this list, the lists that called it) for the mesh draws up to the next record that could change what their task / mesh shaders read or end the pass
// (anything memu_allowed does not take: a dispatch, copy, fill, inline update, barrier, render target change, wait, render condition), and has vka_draw.c record all their
// compute work there, before the pass: three walks of those records with the state as it will be at each draw (vka_state_op on a copy of the replay's). A mesh draw met
// in an open pass that no look-ahead reached ends the pass first (a split, counted). g_memu_cover: a look-ahead reached past the record being replayed (cleared by any
// record it stops at, and by a new submission)
// Game barriers (DM_VK_MESH_EMU_BAR=1, live; default 1, with DM_VK_BAR_KEEP): the look-ahead goes on past one, as most are taken inside the pass (vka_rp_game_barrier),
// so a mesh draw after a barrier between the draws of one pass no longer ends that pass (OoT: about 80 such barriers and 27 split passes a frame on an Adreno 740, Forgejo
// #249). A draw past a barrier is taken when its task and mesh shaders write no memory and sample no texture (vka_memu_draw.inc memu_hoistable); otherwise the look-ahead
// stops there. A barrier the replay does not take inside the pass (a draw before it wrote memory, or no pass open) drops the entries past it (vka_memu_bar_met)
// Render conditions (DM_VK_MESH_EMU_COND=1, live; default 1): the look-ahead goes on past one. The replay decides a condition on the CPU (OP_RENDER_COND below), and it
// does not end the pass, but each one used to stop the look-ahead, so the next mesh draw in the pass ended it for a batch of its own (OoT's open world: about 20 of
// 28 look-ahead stops and most of 14 split passes a frame, as the game brackets its draws with occlusion-query conditions). SetRenderEnable(false) is known ahead: its
// draws get no entry. A condition on report counters is not (a report in between may change it): its draws are prepared as if drawn when their task and mesh shaders
// write no memory (vka_memu_draw.inc memu_writeless; their compute then writes only the arena), else the look-ahead stops there; a draw the condition skips takes its
// entry without drawing (vka_memu_cskip), so the record's next meeting takes its own. Neither changes what is drawn nor any query: compute rasterizes nothing
// Render targets set again (the same switch, with DM_VK_PASS_KEEP; upstream Banana Native #523): a SetRenderTargets of the targets the replay already has leaves the
// pass open (vka_rp_set_rt) and changes nothing a mesh draw reads, but it stopped the look-ahead like a change of targets, so the next mesh draw ended the pass for a
// batch of its own. The look-ahead steps past one (memu_same_rt: compared with S.rt, which no record it passes changes); other targets stop it as before
// Why a look-ahead stopped (the replay statistics' "look-ahead stops" part): the record kind, by op; MEMU_STOP_LIMIT the batch's most draws (128, fewer after a batch
// outgrew the arena's limit: vka_memu.c vka_memu_batch_cap), _HOIST a draw past a barrier,
// _CWRITE a draw that writes memory past a render condition not known ahead
enum { MEMU_BEGIN, MEMU_ADD, MEMU_SETUP, MEMU_TASK, MEMU_DIST, MEMU_MESH, MEMU_END };
void vka_draw_words(vka_bstate *b, const p_draw *dw, const p_draw_idx *di);
int vka_memu_batch(int phase, const vka_dstate *d, const p_draw *dw, const uint8_t *p, int idx, int bars, int cond);
int vka_memu_on(void); int vka_memu_has(const uint8_t *p); void vka_memu_cur(const uint8_t *p); int vka_memu_bar_met(int kept, int open, int cut_short); int vka_memu_writer(const vka_dstate *d, int mesh); void vka_memu_cskip(const uint8_t *p); int vka_memu_batch_cap(void);
void vka_memu_occ_rt(const p_set_rt *rt); void vka_memu_occ_clear(const void *a, uint32_t size);   // the occlusion test's (DM_VK_MESH_OCCLUSION): the pass's targets, a depth clear in the look-ahead
static int g_memu_cover; static uint64_t g_memu_sub = ~0ull; static vka_dstate g_memu_st;
static int g_memu_short;   // the look-ahead stopped at a mesh draw it could not take (MEMU_ADD): one from a later record may reach it
static int g_memu_take;   // the mesh draws MEMU_ADD handed over in the look-ahead being made: the later walks take as many (the batch cap may move between them)
enum { MEMU_STOP_BARRIER, MEMU_STOP_UB, MEMU_STOP_RT, MEMU_STOP_DISPATCH, MEMU_STOP_COPY, MEMU_STOP_WAIT, MEMU_STOP_COND, MEMU_STOP_OTHER, MEMU_STOP_LIMIT, MEMU_STOP_HOIST, MEMU_STOP_CWRITE, MEMU_STOP_WBAR, MEMU_STOP_N };
static uint64_t g_memu_stop[MEMU_STOP_N];
static int memu_cross(void) { return VKA_ENV("DM_VK_MESH_EMU_BAR", 1) && VKA_ENV("DM_VK_BAR_KEEP", 1); }
static int memu_ccross(void) { return VKA_ENV("DM_VK_MESH_EMU_COND", 1) != 0; }
static int memu_same_rt(const void *a) { return memu_ccross() && vka_pass_keep() && S.has_rt && vka_rt_same((const p_set_rt *)a, 1, &S.rt, S.has_rt); }
static int memu_stop_kind(uint32_t op) {
    switch (op) {
    case OP_BARRIER: return MEMU_STOP_BARRIER;
    case OP_MESSAGE_RESET: case OP_UPDATE_UB: return MEMU_STOP_UB;
    case OP_SET_RT: return MEMU_STOP_RT;
    case OP_DISPATCH: return MEMU_STOP_DISPATCH;
    case OP_CLEAR_BUF: case OP_CLEAR_TEX: case OP_COPY_B2B: case OP_COPY_B2T: case OP_COPY_T2B: case OP_COPY_T2T: return MEMU_STOP_COPY;
    case OP_WAIT_EVENT: case OP_WAIT_SYNC: case OP_SIGNAL_EVENT: return MEMU_STOP_WAIT;
    case OP_RENDER_COND: return MEMU_STOP_COND;
    default: return MEMU_STOP_OTHER;
    }
}
// The replay statistics' part: per frame, the look-ahead's stops that ended a walk with mesh draws, by what stopped it
void vka_memu_stop_stats(char *b, size_t n, double frames) {
    static uint64_t s0[MEMU_STOP_N]; uint64_t t = 0; for (int i = 0; i < MEMU_STOP_N; i++) t += g_memu_stop[i] - s0[i];
    if (frames <= 0 || !t) { if (n) b[0] = 0; memcpy(s0, g_memu_stop, sizeof s0); return; }
    static const char *const nm[MEMU_STOP_N] = {"barrier", "inline update", "render targets", "dispatch", "copy / clear", "wait / event", "render condition", "other", "the batch's most draws", "a draw past a barrier", "a writing draw past a render condition", "a barrier after a draw that writes memory"};
    size_t o = (size_t)snprintf(b, n, "mesh look-ahead stops per frame:");
    for (int i = 0; i < MEMU_STOP_N && o < n; i++) if (g_memu_stop[i] != s0[i]) o += (size_t)snprintf(b + o, n - o, " %s %.1f,", nm[i], (g_memu_stop[i] - s0[i]) / frames);
    if (o < n && o && b[o - 1] == ',') b[o - 1] = 0;
    memcpy(s0, g_memu_stop, sizeof s0);
}
static int memu_allowed(uint32_t op) {
    switch (op) {
    case OP_END: case OP_JUMP: case OP_BEGIN: case OP_CALL: case OP_DRAW: case OP_DRAW_IDX: case OP_SCISSOR: case OP_COPY_STRIDE: case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI: case OP_CLEAR_DS:
    case OP_REPORT_COUNTER: case OP_RESET_COUNTER: case OP_FENCE_SYNC: case OP_VIEWPORTS: case OP_DEPTH_RANGE: case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_VATTR:
    case OP_BIND_VSTREAM: case OP_BIND_VBUF: case OP_BIND_VBUF1: case OP_BIND_UBO: case OP_BIND_UBO_SMALL: case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_TEX1: case OP_BIND_SAMP:
    case OP_BIND_IMG: case OP_STENCIL: case OP_POLY_OFFSET: case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: case OP_BLEND_COLOR: case OP_DEPTH_CLAMP: case OP_TF_BIND:
    case OP_DEPTH_BOUNDS: case OP_RAST_DISCARD: case OP_VP_ARRAY: case OP_VP_SWIZZLE: case OP_PRIM_RESTART: case OP_ALPHA_REF: case OP_PUSH_CONST: case OP_ENGINE_COND: return 1;
    case OP_ENGINE_MARKER: case OP_GRAPHICS_PRIORITY: case OP_TESS_INNER: case OP_TESS_OUTER: case OP_PATCH_SIZE: return 1;
    case OP_BIND_ACCEL: case OP_BIND_MESSAGE:
    case OP_BIND_RANGES: return 0;  // replay reads the live array once before the next mesh look-ahead
    case OP_TF_STATE: return !vka_tf_enabled();  // saved control and stream writes must precede later mesh work
    default: return 0;
    }
}
// One walk from record p; phase MEMU_ADD counts the mesh draws it hands over (the later walks meet the same ones in the same order, and pass over those MEMU_ADD did not
// take); phase -1 only says whether there is one, without the state. Game barriers are crossed when memu_cross (counted: each draw's entry keeps how many it crossed)
// Render conditions are crossed when memu_ccross (cond: what the condition in force is known to do, vka_memu_cond_of; the walk starts at a draw being drawn)
static int memu_walk(const uint8_t *p, int phase) {
    const uint8_t *ret[17]; int nret = g_nxret, n = 0, bars = 0, cross = memu_cross(), ccross = memu_ccross(), cond = VKA_MEMU_COND_DRAW, stop = -1, wr = 0;
    memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    if (phase >= 0) memcpy(&g_memu_st, &S.d, sizeof g_memu_st);
    for (int guard = 0; guard < 200000; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.op == OP_END) { if (!nret) break; p = ret[--nret]; continue; }
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); continue; }
        if (h.op == OP_CALL) { if (nret == 17) break; ret[nret++] = p + h.size; memcpy(&p, a, 8); continue; }
        if (h.op == OP_BARRIER && cross && wr) { stop = MEMU_STOP_WBAR; break; }   // (the replay ends the pass here: what was prepared past it would be dropped)
        if (h.op == OP_BARRIER && cross && h.size >= 8) { bars++; p += h.size; continue; }
        if (h.op == OP_RENDER_COND && ccross && h.size >= 8 + sizeof(p_render_cond)) { p_render_cond rc; memcpy(&rc, a, sizeof rc); cond = vka_memu_cond_of(rc.mode); p += h.size; continue; }
        if (h.op == OP_SET_RT && h.size >= 8 + sizeof(p_set_rt) && memu_same_rt(a)) { p += h.size; continue; }   // (the targets it has: the pass stays open)
        if (!memu_allowed(h.op) || h.size < 8) { stop = memu_stop_kind(h.op); break; }
        if (h.op == OP_CLEAR_DS && phase == MEMU_ADD) vka_memu_occ_clear(a, h.size);   // (the draws after a depth clear get no depth pyramid)
        if (h.op == OP_DRAW) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t);
            if (d->prim == NVN_PRIM_MESH) {
                if (cond == VKA_MEMU_COND_SKIP) { p += h.size; continue; }   // (the replay skips it: no entry, in every walk alike)
                if (n >= (phase == MEMU_TASK || phase == MEMU_MESH ? g_memu_take : vka_memu_batch_cap())) { stop = MEMU_STOP_LIMIT; break; }
                if (phase < 0) return 1;
                vka_draw_words(&g_memu_st.b, d, NULL);
                int r = vka_memu_batch(phase, &g_memu_st, d, p, n, bars, cond == VKA_MEMU_COND_MAYBE);
                if (r <= 0) { stop = r < 0 ? MEMU_STOP_CWRITE : MEMU_STOP_HOIST; break; }
                n++; } }
        if (phase == MEMU_ADD && cross && !wr && cond == VKA_MEMU_COND_DRAW && (h.op == OP_DRAW || h.op == OP_DRAW_IDX)) {
            p_draw t; wr = vka_memu_writer(&g_memu_st, h.op == OP_DRAW && draw_rec(a, h.size, &t)->prim == NVN_PRIM_MESH);
        }
        if (h.op != OP_DRAW && h.op != OP_DRAW_IDX && phase >= 0 && h.op != OP_TESS_INNER && h.op != OP_TESS_OUTER)
            vka_state_op(&g_memu_st, h.op, a);   // patch levels are only consumed by the graphics replay
        p += h.size;
    }
    if (phase == MEMU_ADD) g_memu_short = stop == MEMU_STOP_LIMIT || stop == MEMU_STOP_HOIST || stop == MEMU_STOP_CWRITE;
    if (phase == MEMU_ADD && n && stop >= 0) g_memu_stop[stop]++;
    return n;
}
static void memu_scan(const uint8_t *p) {
    g_memu_cover = 1;
    vka_memu_batch(MEMU_BEGIN, NULL, NULL, NULL, 0, 0, 0);   // (also with no mesh draw ahead: an entry of the last batch the replay passed over is not taken later)
    if (S.rc_skip || !memu_walk(p, -1)) return;   // (most passes have no mesh draw: no state copied for them)
    vka_memu_occ_rt(S.has_rt ? &S.rt : NULL);   // (the pass the batch's draws open: the occlusion test's depth image)
    if (!(g_memu_take = memu_walk(p, MEMU_ADD))) return;
    vka_memu_batch(MEMU_SETUP, NULL, NULL, NULL, 0, 0, 0);
    memu_walk(p, MEMU_TASK);
    vka_memu_batch(MEMU_DIST, NULL, NULL, NULL, 0, 0, 0);
    memu_walk(p, MEMU_MESH);
    vka_memu_batch(MEMU_END, NULL, NULL, NULL, 0, 0, 0);
}
// A draw a render condition skipped (no memu_before_draw): a mesh draw under a condition on counters takes the entry the look-ahead made for it, if any
static void memu_cond_skip(const uint8_t *p, const void *a, uint32_t size) {
    if (!S.rc_eval || !vka_memu_on() || !g_memu_cover || g_memu_sub != g_n_sub || size < 8) return;   // (no look-ahead reached it: no entry of its own)
    p_draw t; const p_draw *d = draw_rec(a, size, &t);
    if (d->prim == NVN_PRIM_MESH) vka_memu_cskip(p);
}
static void memu_before_draw(const uint8_t *p, const p_draw *d) {
    if (!vka_memu_on()) return;
    if (g_memu_sub != g_n_sub) { g_memu_sub = g_n_sub; g_memu_cover = 0; }
    int mesh = d && d->prim == NVN_PRIM_MESH;
    if (!vka_rp_on()) { if (!g_memu_cover || (mesh && !vka_memu_has(p))) memu_scan(p); }
    else if (mesh && !vka_memu_has(p)) { vka_rp_end(); vka_memu_n_splits++; memu_scan(p); }
    vka_memu_cur(p);   // (after the look-ahead: the next entry of this record in the batch, which moves past it; a record met twice in one look-ahead has an entry per meeting)
}

static void seg_write(const void *a) { struct { VkCommandBuffer cb; VkPipelineStageFlagBits st; uint32_t q; } w; memcpy(&w, a, sizeof w); qf.write(w.cb, w.st, g_sqp, w.q); }
// NVN queue waits (vka_qsched.h): the replay worker answers whether a wait holds (vka_wait_pass); one that does not ends the replay of this submission here, and its continuation
// (the record after the wait and the return points of the lists that called it) is written to g_pk for vka_rp_resume. Replays outside the worker pass every wait
int vka_wait_pass(uint32_t op, const void *a, const uint8_t *rec);   // vka_worker.c
void vka_event_replayed(volatile uint32_t *w, uint32_t mode, uint32_t v);
static qs_cont *g_pk;
// A later record of an indirect-count multi-draw that its first record makes whole (vka_draw.c vka_mdi_gpu): nothing of its own to record
static int mdi_rest(uint32_t op, const void *a, uint32_t size) {   // (a multi-draw's record is always whole: hle_nvn.c rec_draw; a plain draw's stops before ind)
    if (op == OP_DRAW) { if (size - 8 < sizeof(p_draw)) return 0; const p_draw *d = a; return d->mdi_cnt && d->mdi_i > 0 && d->prim != NVN_PRIM_MESH && d->prim != NVN_DRAW_PRIMITIVE_QUADS && vka_mdi_gpu(0, d->mdi_n, d->mdi_stride); }
    if (op == OP_DRAW_IDX) { if (size - 8 < sizeof(p_draw_idx)) return 0; const p_draw_idx *d = a; return d->mdi_cnt && d->mdi_i > 0 && vka_mdi_gpu(1, d->mdi_n, d->mdi_stride); }
    return 0;
}
// Render conditions on the GPU (above): one record of a condition's pair as the replay knows it now; on = DM_VK_RC_GPU (off: an in-flight report is only unknown)
static void rc_side(uint64_t a, const rc_ent *e, int on, rcg_side *s, uint64_t *q0) {
    memset(s, 0, sizeof *s); *q0 = 0;
    if (on && e && (e->kind == RCK_OQ || e->kind == RCK_OQC) && !VKA_ENV("DM_VK_RC_QUERY_MEM", 0) && !rc_sub_done(e->sub)) {
        s->pend = 1; s->fresh = e->kind == RCK_OQ; s->nq = e->nq; s->lost = e->lost; *q0 = e->q0;
        s->ok = rcg_slot_ok(e->q0, g_rcg_lo, g_rcg_copied, g_oq_head, OQ_N);
        return;
    }
    s->known = rc_known(a, e, &s->v);
}
// A block may go to the GPU when everything up to the next render condition is draws, state, counter reports and resets, barriers or depth resolves (none of which NVN conditions but
// the draws, and none of which leaves the pass with work Vulkan would not predicate); a clear, dispatch, copy, inline update, wait or event keeps the CPU rule, and so does
// a block that runs past the lists the look-ahead can follow (p: the record after the condition)
static int rc_block_ok(const uint8_t *p) {
    const uint8_t *ret[17]; int nret = g_nxret;
    memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    for (int guard = 0; guard < 4096; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.size < 8) return 0;
        switch (h.op) {
        case OP_RENDER_COND: return 1;
        case OP_END: if (!nret) return 0; p = ret[--nret]; continue;
        case OP_JUMP: memcpy(&p, a, 8); continue;
        case OP_CALL: if (nret == 17) return 0; ret[nret++] = p + h.size; memcpy(&p, a, 8); continue;
        case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI: case OP_CLEAR_DS: return 0;
        case OP_BARRIER: case OP_RESOLVE_DEPTH: break;
        default: if (!memu_allowed(h.op)) return 0; break;
        }
        p += h.size;
    }
    return 0;
}
// OP_RENDER_COND on two counter records (mode 0 / 1): 1 = skipped on the CPU. Sets S.rc_cat and, for a block that goes to the GPU, S.rc_gpu / rc_slot / rc_inv
// Never use the CPU-inaccessible virtual reservation for a report or event. Both are word aligned.
static uint64_t rc_address(uint64_t a, uint64_t n) {
    extern int nvn_sparse_alias(uint64_t lo, uint64_t hi);
    extern uint64_t nvn_sparse_buffer_run(uint64_t a, uint64_t n, uint64_t *physical);
    if (!a || (a & 3) || a + n < a) return 0;
    if (vka_addr(a, n, NULL, NULL, NULL) || !nvn_sparse_alias(a, a + n)) return a;
    uint64_t p;
    return nvn_sparse_buffer_run(a, n, &p) == n ? p : 0;
}
volatile uint32_t *vka_event_word(volatile uint32_t *w) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    extern int nvn_sparse_buffer_candidate(uint64_t);
    if (!nvn_sparse_buffer_candidate((uintptr_t)w)) return w;   // outside all reservations
#endif
    if (!VKA_ENV("DM_VK_EVENT_SPARSE", 1)) return w;
    return (volatile uint32_t *)(uintptr_t)rc_address((uintptr_t)w, sizeof *w);
}
static int rc_cond(const p_render_cond *rc, const uint8_t *next) {
    int on = next && VKA_ENV("DM_VK_RC_GPU", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) != 0, why, which, inv;   // (next: the record after the condition; none for a condition the GPU does not take)
    uint64_t q[2]; rcg_side s[2];
    const rc_ent *a = rcm_find(rc->addr), *b = rcm_find(rc->addr + 16);
    int untracked = rcg_untracked(DM_GAME_RENDER_COND, a != NULL, b != NULL);
#ifdef DM_GENERIC_HOST
    if (DM_GAME_RENDER_COND == 2 && g_rc_unlogged) {
        if (rc_sub_done(g_rc_unlogged)) g_rc_unlogged = 0;
        else untracked = 1;
    }
#endif
    if (untracked) {
        S.rc_cat = RCG_UNKNOWN; g_rcs_n[RCG_UNKNOWN]++; g_rcs_fb[RCGF_UNTRACKED]++;
        return 0;
    }
#ifdef DM_GENERIC_HOST
    int transfers = DM_GAME_RENDER_COND == 2 && (rc_touched(rc->addr) || rc_touched(rc->addr + 23));
    uint64_t done = transfers ? vka_done() : 0;
#endif
    rc_side(rc->addr, a, on, &s[0], &q[0]); rc_side(rc->addr + 16, b, on, &s[1], &q[1]);
#ifdef DM_GENERIC_HOST
    if (transfers) for (int i = 0; i < 2; i++) {
        const rc_ent *e = i ? b : a;
        if (e && e->kind != RCK_TS) {
            // An overlapping write invalidates the stored query and its GPU predicate.
            if ((s[i].known || s[i].pend) && !vka_tex_counter_read(rc->addr + 16 * i, e->since, done, NULL))
                s[i].known = s[i].pend = 0;
            continue;
        }
        if (!s[i].known) continue;
        s[i].known = vka_tex_counter_read(rc->addr + 16 * i, e ? e->since : 0, done, &s[i].v);
    }
#endif
    int r = rcg_decide(rc->mode, s[0], s[1], !on ? 0 : G.buf ? 2 : 1, &why, &which, &inv);
    if (r == RCG_GPU && !rc_block_ok(next)) { r = RCG_UNKNOWN; why = RCGF_BLOCK; }
    S.rc_cat = r; g_rcs_n[r]++;
    if (r == RCG_UNKNOWN) g_rcs_fb[why]++;
    if (r == RCG_GPU) {
        S.rc_gpu = 1; S.rc_slot = (uint32_t)(q[which] % OQ_N); S.rc_inv = (uint32_t)inv; vka_draw_run_break();
        if (g_rcgr_h - g_rcgr_t == RCG_RING) { g_rcgr_t++; g_rcs_gunread++; }
        g_rcgr[g_rcgr_h % RCG_RING] = (rcg_ent){g_n_sub, q[which], 0, (uint32_t)inv}; g_rcg_cur = (int64_t)g_rcgr_h++;
    }
    return r == RCG_CPU_SKIP;
}
static void rc_draw_count(void) {   // a draw under a counter condition (the statistics' draws per kind)
    g_rcs_d[S.rc_cat < RCG_N ? S.rc_cat : RCG_UNKNOWN]++;
    if (S.rc_gpu && g_rcg_cur >= 0 && (uint64_t)g_rcg_cur >= g_rcgr_t) g_rcgr[g_rcg_cur % RCG_RING].draws++;
}
// NVN2's enables of compute and copies (OP_ENGINE_COND), decided on the CPU: work whose counters are not known yet runs. Its driver writes SetRenderEnable to the 3D engine only
// (hle_nvn.c rec_engine_cond), so a render condition does not hold back a Switch 2 game's dispatches; for the Switch it does, as before
static void engine_cond(const p_render_cond *rc) {
    int skip = rc->mode == 3;
    if (rc->mode < 2) {
        int cat = S.rc_cat; p_render_cond pair = *rc;
#ifdef DM_GENERIC_HOST
        if (DM_GAME_RENDER_COND == 2) pair.addr = rc_address(rc->addr, 32);
#endif
        skip = pair.addr && rc_cond(&pair, NULL);
        S.rc_cat = cat;
    }
    if (rc->pad == NVN_COND_COMPUTE) S.cs_skip = skip;
    else if (rc->pad == NVN_COND_COPY) S.copy_skip = skip;
}
static int compute_skipped(void) { return vka_nvn2() ? S.cs_skip : S.rc_skip; }
// Draws are kept (vka_later.inc): their copies are of the memory before these writes, and work on their targets keeps its order. 1 = the record is a clear, kept too
static int later_op(const op_hdr *h, const void *a) {
    switch (h->op) {
    case OP_UPDATE_UB: case OP_CLEAR_BUF: case OP_COPY_B2B: case OP_MESSAGE_RESET: case OP_AS_BUILD: case OP_AS_COPY: vka_later_gen++; break;
    case OP_DLSS: vka_later_gen++; if (!compute_skipped()) vka_later_write(((const p_dlss *)a)->tex[DLSS_OUTPUT]); break;
    case OP_DISPATCH: vka_later_gen++; if (!compute_skipped()) vka_later_dispatch(&S.d); break;
    case OP_COPY_T2B: vka_later_gen++; if (!S.copy_skip) vka_later_read(((const p_copy_b2t *)a)->tex->serial); break;
    case OP_COPY_B2T: if (!S.copy_skip) vka_later_write(((const p_copy_b2t *)a)->tex); break;
    case OP_COPY_T2T: if (!S.copy_skip) { const p_copy_t2t *c = a; if (vka_tex_kept(c->dst)) vka_later_read(c->src->serial); vka_later_write(c->dst); } break;
    case OP_CLEAR_TEX: if (!S.rc_skip) vka_later_write(((const p_clear_tex *)a)->tex); break;
    case OP_DRAW_TEX: if (!S.rc_skip && S.has_rt) for (int k = 0; k < S.rt.n && k < 8; k++) if (S.rt.color[k]) { uint64_t seq; if (vka_tex_kept(S.rt.color[k])) vka_later_read(vka_tex_id_serial((int)(((const p_draw_tex *)a)->h & 0xfffff), &seq)); vka_later_write(S.rt.color[k]); } break;
    case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI: { const p_clear_color *c = a;
        return !S.rc_skip && S.has_rt && vka_later_clear(&S.rt, &S.sc, S.has_sc, c->index, (c->mask & 15) == 15, h->op, a, h->size - 8); }
    case OP_CLEAR_DS: { const p_clear_ds *c = a; return !S.rc_skip && S.has_rt && vka_later_clear(&S.rt, &S.sc, S.has_sc, 8, c->depth_mask && (c->stencil_mask & 255) == 255, h->op, a, h->size - 8); }
    default: break;
    }
    return 0;
}
void vka_later_op(uint32_t op, const void *arg, uint32_t size, const p_set_rt *rt, const p_scissor *sc, int has_sc) {
    p_set_rt r = S.rt; p_scissor c = S.sc; int hr = S.has_rt, hc = S.has_sc, sk = S.rc_skip;
    S.rt = *rt; S.sc = *sc; S.has_rt = 1; S.has_sc = has_sc; S.rc_skip = 0;
    if (op == OP_CLEAR_DS) clear_ds(arg); else clear_color(arg, op, size + 8);
    S.rt = r; S.sc = c; S.has_rt = hr; S.has_sc = hc; S.rc_skip = sk;
}
int vka_rc_gpu(void) { return S.rc_gpu != 0; }
int vka_oq_pause(void) { int was = g_oq_count | g_ps_count << 1; g_oq_count = g_ps_count = 0; return was; }
void vka_oq_resume(int was) { g_oq_count = was & 1; g_ps_count = was >> 1; }
static void unseen_done(const pop *o) {   // 10 a buffer copy, 11 a fill, 12 inline data (its copy is freed here): an unseen start's, on the processor. A page with nothing behind it reads as zeros and takes nothing
    for (uint64_t i = 0, k; i < o->q1; i += k) {
        VkBuffer b; VkDeviceSize f; uint64_t d, s = o->q0 + i, n = vka_buffer_run(o->addr + i, k = o->q1 - i, &b, &f, &d); int zero = 0;
        if (n) k = n; else if (!(k = hole_run(o->addr + i, k))) break;
        if (o->kind == 10) { uint64_t m = vka_buffer_run(o->q0 + i, k, &b, &f, &s); if (m) k = m; else if ((m = hole_run(o->q0 + i, k))) { k = m; zero = 1; } else break; }
        if (!n) continue;
        if (zero) memset((void *)(uintptr_t)d, 0, k);
        else if (o->kind != 11) memmove((void *)(uintptr_t)d, (const void *)(uintptr_t)s, k);
        else for (uint64_t j = 0; j < k; j++) ((uint8_t *)(uintptr_t)d)[j] = (uint8_t)(o->v >> ((i + j) & 3) * 8);
    }
    if (o->kind == 12) free((void *)(uintptr_t)o->q0);
}
// An unseen start (vka_unseen, vka_dev.c): draws, clears, dispatches and texture copies are left out, and draws left out count as visible. Buffer writes are made on the processor when their
// submission is done (post_run), in order with its events and reports: the game may wait for them
static int unseen_op(uint32_t op, const void *a) {
    if (!vka_unseen()) return 0;
    uint64_t w[3];
    switch (op) {
    case OP_DRAW: case OP_DRAW_IDX: case OP_DRAW_TEX: if (!S.rc_skip && g_oq_count) g_oq_lost++; return 1;
    case OP_DISPATCH: case OP_DLSS: case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI: case OP_CLEAR_DS: case OP_CLEAR_TEX: case OP_RESOLVE_DEPTH:
    case OP_COPY_B2T: case OP_COPY_T2B: case OP_COPY_T2T: case OP_MESSAGE_RESET: case OP_AS_BUILD: case OP_AS_COPY: return 1;
    case OP_COPY_B2B: memcpy(w, a, 24); if (!S.copy_skip) post((pop){10, .q0 = w[0], .addr = w[1], .q1 = w[2]}); return 1;
    case OP_CLEAR_BUF: { const p_clear_buf *c = a; if (!S.copy_skip) post((pop){11, .addr = c->addr, .q1 = c->size, .v = c->value}); return 1; }
    case OP_UPDATE_UB: { memcpy(w, a, 16); void *data = w[1] ? malloc(w[1]) : NULL; if (data) { memcpy(data, (const uint8_t *)a + 16, w[1]); post((pop){12, .q0 = (uint64_t)(uintptr_t)data, .addr = w[0], .q1 = w[1]}); } return 1; }
    default: return 0;
    }
}
// Lightweight bounded lookahead across the current pass's linear command stream to tell
// vka_draw.c rp_begin whether depth/stencil is read-only (STORE_OP_NONE) or unused (LOAD_OP_NONE + STORE_OP_NONE).
// Returns 0 on any call/jump/cap ambiguity; rp_begin also enforces a runtime split-on-write safety guard.
static unsigned rp_ds_scan(const uint8_t *p, const vka_dstate *d, const p_set_rt *rt, int has_rt) {
    if (!has_rt || !rt->depth || (!V.store_op_none && !V.load_op_none)) return 0;
    ds_st ds = d->ds;
    uint32_t st_wmask[2] = {d->st_wmask[0], d->st_wmask[1]};
    int dbnd_on = d->dbnd.on != 0, rast_discard = d->rast_discard != 0;
    unsigned flags = 0;
    for (int step = 0; step < 256; step++) {
        op_hdr h; memcpy(&h, p, sizeof h);
        if (h.size < 8) return 0;
        const void *a = p + 8;
        switch (h.op) {
        case OP_DRAW: case OP_DRAW_IDX:
            if (!rast_discard) {
                if (ds.dt || (V.depth_bounds && dbnd_on)) flags |= VKA_DSH_D_READ;
                if (ds.dt && ds.dw) flags |= VKA_DSH_D_WRITE;
                if (ds.st) {
                    flags |= VKA_DSH_S_READ;
                    #define DSSOP(x) (uint8_t)((x) >= 1 && (x) <= 8 ? (x) - 1 : 0)
                    const uint8_t so[6] = {DSSOP(ds.fail_f), DSSOP(ds.zpass_f), DSSOP(ds.zfail_f),
                                           DSSOP(ds.fail_b), DSSOP(ds.zpass_b), DSSOP(ds.zfail_b)};
                    #undef DSSOP
                    if (vklb_stencil_writes(1, st_wmask[0], st_wmask[1], so)) flags |= VKA_DSH_S_WRITE;
                }
                if ((flags & (VKA_DSH_D_WRITE | VKA_DSH_S_WRITE)) == (VKA_DSH_D_WRITE | VKA_DSH_S_WRITE))
                    return VKA_DSH_VALID | flags;
            }
            break;
        case OP_BIND_STATE: {
            const p_bind_state *b = a;
            if (b->kind == 5) memcpy(&ds, b->bytes, sizeof ds);
            break;
        }
        case OP_STENCIL: {
            const p_stencil *b = a;
            if (b->which == 1)
                for (int f = 0; f < 2; f++) if (b->face & (1 << f)) st_wmask[f] = (uint32_t)b->mask;
            break;
        }
        case OP_DEPTH_BOUNDS: dbnd_on = ((const p_depth_bounds *)a)->on != 0; break;
        case OP_RAST_DISCARD: rast_discard = ((const p_rast_discard *)a)->on != 0; break;
        case OP_CLEAR_DS: {
            const p_clear_ds *c = a;
            if (c->depth_mask) flags |= VKA_DSH_D_WRITE;
            if ((unsigned)c->stencil_mask & 0xffu) flags |= VKA_DSH_S_WRITE;
            break;
        }
        case OP_SET_RT:
            if (!vka_rt_same((const p_set_rt *)a, 1, rt, 1)) return VKA_DSH_VALID | flags;
            break;
        case OP_END: case OP_DISPATCH: case OP_DLSS: case OP_COPY_B2B: case OP_COPY_B2T: case OP_COPY_T2B:
        case OP_COPY_T2T: case OP_CLEAR_BUF: case OP_CLEAR_TEX: case OP_DRAW_TEX: case OP_RESOLVE_DEPTH:
        case OP_AS_BUILD: case OP_AS_COPY: case OP_MESSAGE_RESET:
            return VKA_DSH_VALID | flags;
        case OP_CALL: case OP_JUMP: case OP_WAIT_EVENT: case OP_WAIT_SYNC:
            return 0;
        default: break;
        }
        p += h.size;
    }
    return 0;
}
#include "vka_accel.inc"
static int exec(const uint8_t *p, int depth) {   // 1: parked at a wait (g_pk holds where it goes on)
    for (;;) {
        if (g_cb && vka_hung()) abandon_recording();
        op_hdr h; memcpy(&h, p, sizeof h);
        const void *a = p + 8;
        if (unseen_op(h.op, a)) { p += h.size; continue; }
        if (h.op == OP_DRAW || h.op == OP_DRAW_IDX) {
            if (h.size >= 8 && mdi_rest(h.op, a, h.size)) { p += h.size; continue; }
        } else if (h.op == OP_UPDATE_UB && V.ub_join && h.size >= 24) {
            uint64_t n;
            memcpy(&n, (const uint8_t *)a + 8, sizeof n);
            if (!n) { p += h.size; continue; }
        }
        if (g_memu_cover && !memu_allowed(h.op) && !(h.op == OP_BARRIER && memu_cross()) && !(h.op == OP_RENDER_COND && memu_ccross()) && !(h.op == OP_SET_RT && h.size >= 8 + sizeof(p_set_rt) && memu_same_rt(a))) g_memu_cover = 0;   // (mesh draws through compute: the look-ahead stopped here)
        if (vka_join_n) switch (h.op) {   // dispatches held to run in one (vka_join.inc): only another dispatch and plain state may pass
        case OP_DISPATCH: case OP_BEGIN: case OP_JUMP: case OP_CALL: case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_UBO: case OP_BIND_UBO_SMALL: case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_TEX1:
        case OP_BIND_SAMP: case OP_BIND_IMG: case OP_PUSH_CONST: case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: case OP_ENGINE_MARKER: case OP_GRAPHICS_PRIORITY: break;
        default: vka_join_flush();
        }
        int bar_kept = 0, bar_open = 0;   // a game barrier taken inside the open pass (vka_rp_game_barrier): no pass end, no full barrier
        switch (h.op) {   // GPU work other than a dispatch: after the barrier the dispatches before it left pending (vka_draw.c "Dispatch order"), and before a part ends at a draw
        case OP_DRAW: case OP_DRAW_IDX: case OP_DRAW_TEX: case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI: case OP_CLEAR_DS: case OP_CLEAR_TEX: case OP_CLEAR_BUF: case OP_COPY_B2B: case OP_COPY_B2T:
        case OP_COPY_T2B: case OP_COPY_T2T: case OP_MESSAGE_RESET: case OP_UPDATE_UB: case OP_RESOLVE_DEPTH: case OP_REPORT_COUNTER: case OP_AS_BUILD: case OP_AS_COPY: vka_disp_settle(g_cb); break;
        default: break;
        }
        switch (h.op) {   // (the copies ended any pass)
        case OP_DRAW: case OP_DRAW_IDX: case OP_DRAW_TEX: case OP_DISPATCH: case OP_COPY_T2T: case OP_COPY_T2B: if (g_cb && !S.copy_skip) vka_tex_gw_apply(g_cb); break;
        default: break;
        }
        if (h.op == OP_DRAW || h.op == OP_DRAW_IDX) {
            chunk_check();
            if (g_cb && vka_hung()) abandon_recording();
        }   // before a draw that opens a new pass
        if (vka_later_n && g_cb && later_op(&h, a)) { p += h.size; continue; }
        switch (h.op) {   // a render pass a draw opened stays open across draws and state; anything else closes it first
        case OP_END: case OP_BEGIN: case OP_JUMP: case OP_CALL: case OP_SIGNAL_EVENT: case OP_REPORT_COUNTER: case OP_FENCE_SYNC: case OP_RENDER_COND: case OP_RESET_COUNTER: case OP_WAIT_EVENT: case OP_WAIT_SYNC:
        case OP_ENGINE_MARKER: case OP_GRAPHICS_PRIORITY: case OP_SCISSOR: case OP_COPY_STRIDE: case OP_UPDATE_UB: case OP_DRAW: case OP_DRAW_IDX: break;
        // DECOMPRESS_ZETA_SURFACE(Z). A pass end drains pending clears,
        // stores depth and publishes the writes. Compression stays driver-owned.
        case OP_RESOLVE_DEPTH: if (g_cb && S.has_rt && S.rt.depth) vka_rp_end(); break;
        case OP_SET_RT: if (g_cb && !vka_pass_keep()) vka_rp_end(); else if (g_cb) vka_rp_set_rt((const p_set_rt *)a); break;
        case OP_BARRIER: if (g_cb) { int32_t bits; memcpy(&bits, a, 4); bar_open = vka_rp_on(); bar_kept = vka_rp_game_barrier((uint32_t)bits); if (!bar_kept) vka_rp_end(); }
                         if (g_mdx_writer == g_mdx_ep) mdx_write();
                         if (g_qdx_writer == g_qdx_ep) qdx_write();
                         if (vka_memu_on() && !vka_memu_bar_met(bar_kept, bar_open, g_memu_short || g_memu_sub != g_n_sub)) g_memu_cover = 0;   // (the batch's entries past a barrier not taken in the pass go: vka_memu_draw.inc)
                         break;
        case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI: case OP_CLEAR_DS: break;   // the pass is ended by the next draw over other targets, or the clear (vka_rp_clear)
        case OP_TESS_INNER: case OP_TESS_OUTER:
            if (h.size == sizeof h + (h.op == OP_TESS_INNER ? sizeof(p_tess_inner) : sizeof(p_tess_outer)))
                vka_state_op(&S.d, h.op, a);
            break;
        default: if (g_cb && !vka_state_op(&S.d, h.op, a)) vka_rp_end(); else if (!g_cb) vka_state_op(&S.d, h.op, a); break;
        }
        switch (h.op) {
        case OP_TF_BIND: {
            const p_tf_bind *b = a;
            if ((unsigned)b->index < 4) S.tf.stream[b->index] = *b;
            break;
        }
        case OP_TF_STATE:
            if (g_cb && vka_tf_enabled()) { mdx_write(); qdx_write(); }
            vka_tf_state(&S.tf, g_cb, a); break;
        case OP_END: return 0;
        case OP_BEGIN: break;
        case OP_ENGINE_MARKER: {
            nvn_marker_id m;
            if (!nvn_marker_read(a, h.size, &m)) break;
            unsigned lane = !!(m.event & NVN_MARK_COMPUTE);
            if (!S.marker[lane].event)
                VLOGQ(nvn, "queue %llu %s marker event %#x domain %#x", (unsigned long long)S.serial,
                      lane ? "compute" : "graphics", m.event, m.domain);
            S.marker[lane] = m;
            break;
        }
        case OP_GRAPHICS_PRIORITY: {
            // Keep the masked graphics hint and the last report for each engine
            // in replay order. The Vulkan queue retains its configured priority.
            p_graphics_priority p;
            if (h.size != 8 + sizeof p) break;
            memcpy(&p, a, sizeof p);
            if (!nvn_graphics_priority_valid(&p)) break;
            S.graphics_scg = (S.graphics_scg & ~p.mask) | p.value;
            if (!S.priority_report[p.compute])
                VLOGQ(nvn, "queue %llu graphics priority %u, %s report %#x", (unsigned long long)S.serial,
                      (S.graphics_scg & p.mask) >> 16, p.compute ? "compute" : "graphics", p.report);
            S.priority_report[p.compute] = p.report;
            break;
        }
        case OP_JUMP: memcpy(&p, a, 8); continue;
        case OP_CALL: { uint64_t t; memcpy(&t, a, 8);
            if (depth < 16) { g_xret[g_nxret++] = p + h.size; int pk = exec((const uint8_t *)(uintptr_t)t, depth + 1); g_nxret--; if (pk) return 1; } else VRED_ONCE("command lists nested deeper than 16");
            break; }
        case OP_SIGNAL_EVENT: {
            p_wait_event e; memcpy(&e, a, sizeof e);   // SignalEvent and ReportValue carry the same word, mode and value
            volatile uint32_t *w = vka_event_word(e.val);
            if (!w) { VRED_ONCE("event signal at %p has no backing, skipped", (const void *)e.val); break; }
            post((pop){1, e.mode, e.value, 0, (uintptr_t)w});
            vka_event_replayed(w, e.mode, e.value); break; }
        case OP_WAIT_EVENT: case OP_WAIT_SYNC:
            if (h.op == OP_WAIT_EVENT) vka_staging_wait();
            if (g_pk && !vka_hung() && !vka_wait_pass(h.op, a, p)) {
                if (g_nxret > QS_NRET) { VRED_ONCE("a wait inside command lists nested deeper than %d: passed", QS_NRET); break; }
                g_pk->p = p + h.size; g_pk->nret = g_nxret; memcpy(g_pk->ret, g_xret, sizeof(g_xret[0]) * (size_t)g_nxret);
                return 1;
            }
            break;
        case OP_REPORT_COUNTER: { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, (const uint8_t *)a + 8, 8);
#ifdef DM_GENERIC_HOST
            if (DM_GAME_RENDER_COND == 2 && !(ad = rc_address(ad, 16))) {
                VRED_ONCE("counter report has no contiguous word-aligned backing");
                break;
            }
#endif
            uint32_t q = 0;
            if (g_sqp && g_cb && g_sq_n < SEGQ && (t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP)) {
                q = (uint32_t)(g_sq_base + g_sq_n++) + 1;
                struct { VkCommandBuffer cb; VkPipelineStageFlagBits st; uint32_t q; } w = {g_cb, t == NVN_COUNTER_TYPE_TIMESTAMP_TOP ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, q - 1};
                if (!vka_enc_call(seg_write, &w, sizeof w)) seg_write(&w);
                vka_rp_note_ts();
            }
            oq_seg sg = {0, 0, 0, 0};
            int counted = t == NVN_COUNTER_TYPE_SAMPLES_PASSED && oq_report(ad, (uint32_t)t, &sg);   // (Occlusion queries: its record is written by oq_done)
            if (q) g_slot_nq[g_sq_base / SEGQ] = g_sq_n;
            if (tfc_type(t) && vka_tf_enabled()) g_tfc_on = 1;
            int stats = ps_mark(t, ad);
            if (!counted && !stats) {
                static uint64_t told; if (t < 64 && t != NVN_COUNTER_TYPE_TIMESTAMP && t != NVN_COUNTER_TYPE_TIMESTAMP_TOP && t != NVN_COUNTER_TYPE_SAMPLES_PASSED && !(tfc_type(t) && vka_tf_enabled()) && !(told >> t & 1)) { told |= 1ull << t; VRED("counter type %llu is not counted%s: its reports read 0", (unsigned long long)t, ps_value(t) < 0 ? "" : " without DM_VK_COUNT_STATS=1"); }
                unsigned id = DM_GAME_RENDER_COND == 2 && (t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP) ? rc_reserve(ad) : 0;
                post((pop){2, (uint32_t)vka_rp_frame(), q, (uint32_t)t, ad, q ? atomic_load(&g_slot_use[g_sq_base / SEGQ]) : 0, id});
            }
            if (DM_GAME_RENDER_COND) rc_note(ad, t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP ? RCK_TS : !counted ? RCK_CONST : sg.fresh ? RCK_OQ : RCK_OQC, sg.q0, sg.q1 - sg.q0, sg.lost);
            if (atomic_load_explicit(&g_synclog, memory_order_relaxed) > 0) VLOG("sync report: frame %llu type %llu at draw %llu of the submission, part %d, recording at %.2f ms", (unsigned long long)g_frame,
                                                                           (unsigned long long)t, (unsigned long long)(g_stat_draws - g_sub_draws0), g_nx + 1, ms_now());
            break; }
        case OP_FENCE_SYNC:   // inline: the fence this submission commits with. The replay worker's were given at the submit (vka_worker.c fence_syncs), and by now the game may have
            // fenced the sync again or freed it: written once more, an older fence came back and the wait for the newer one ended too early
            if (!g_cur_fence) { sync_t *s; memcpy(&s, a, 8); s->fence = vka_fence_last() + 1; s->fenced = 1; }
            break;
        case OP_RENDER_COND: { const p_render_cond *rc = a;
            rcg_block_end();   // a block on the GPU ends at the next condition (Render conditions on the GPU)
            S.rc_eval = rc->mode < 2;
            if (rc->mode >= 2) S.rc_skip = rc->mode == 3;
#ifdef DM_GENERIC_HOST
            else if (DM_GAME_RENDER_COND == 2) {
                p_render_cond pair = *rc;
                pair.addr = rc_address(rc->addr, 32);
                S.rc_skip = pair.addr && rc_cond(&pair, p + h.size);
            }
#endif
            else S.rc_skip = rc_cond(rc, p + h.size);
            break; }
        case OP_ENGINE_COND: engine_cond(a); break;
        case OP_RESET_COUNTER: { uint64_t t; memcpy(&t, a, 8); if (t == NVN_COUNTER_TYPE_SAMPLES_PASSED) oq_reset(); else if (tfc_type(t) && vka_tf_enabled()) { g_tfc_on = 1; post((pop){8, 0, 0, (uint32_t)t}); } else ps_mark(t, 0); break; }
        case OP_CLEAR_BUF: mdx_write(); qdx_write(); if (g_cb && !S.copy_skip) { const p_clear_buf *cb = a; vka_rw_pre(g_cb); buf_fill(cb->addr, cb->size, cb->value); if (g_crumb_lv >= 5) vka_xfer_flush(g_cb, VKA_CONSUME_ALL); vka_rw_point(g_cb, 'f', 0, cb->value, cb->addr); } break;
        case OP_COPY_B2B: mdx_write(); qdx_write(); if (g_cb && !S.copy_skip) { uint64_t s_, d, n; memcpy(&s_, a, 8); memcpy(&d, (const uint8_t *)a + 8, 8); memcpy(&n, (const uint8_t *)a + 16, 8); vka_rw_pre(g_cb); buf_copy(s_, d, n); if (g_crumb_lv >= 5) vka_xfer_flush(g_cb, VKA_CONSUME_ALL); vka_rw_point(g_cb, 'c', 0, s_, d); } break;
        case OP_MESSAGE_RESET: {
            if (!g_cb || h.size != 8 + sizeof(p_msg_reset)) break;
            p_msg_reset msg;
            memcpy(&msg, a, sizeof msg);
            if (!nvn_resolve_message_reset(&msg)) { VRED_ONCE("invalid deferred message reset"); break; }
            const uint32_t header[3] = {12, msg.bytes, 0};
            // A sparse hole at the end must not leave a half-reset header.
            uint64_t done = 0;
            while (done < sizeof header) {
                VkBuffer b; VkDeviceSize off; uint64_t phys;
                uint64_t k = vka_buffer_run(msg.target + done, sizeof header - done, &b, &off, &phys);
                if (!k) break;
                done += k;
            }
            if (done != sizeof header) { VRED_ONCE("unmapped message header"); break; }
            mdx_write(); qdx_write(); vka_rw_pre(g_cb);
            buf_update(header, msg.target, sizeof header);
            if (g_crumb_lv >= 5) vka_xfer_flush(g_cb, VKA_CONSUME_ALL);
            vka_rw_point(g_cb, 'u', 0, sizeof header, msg.target);
            break;
        }
        case OP_UPDATE_UB: mdx_write(); qdx_write(); g_n_ub++; if (g_cb) { uint64_t d, n; memcpy(&d, a, 8); memcpy(&n, (const uint8_t *)a + 8, 8); if (!vka_rp_ub_defer(d, n, (const uint8_t *)a + 16)) { vka_rp_end(); vka_rw_pre(g_cb); buf_update((const uint8_t *)a + 16, d, n); if (g_crumb_lv >= 5) vka_xfer_flush(g_cb, VKA_CONSUME_ALL); vka_rw_point(g_cb, 'u', 0, n, d); } } break;
        case OP_SET_RT: S.rt = *(const p_set_rt *)a; S.has_rt = 1; if (vka_grid_enabled) grid_target_request("target"); break;
        case OP_SCISSOR: S.sc = *(const p_scissor *)a; S.has_sc = 1; break;
        case OP_COPY_STRIDE: { const p_copy_stride *cs = a; if (cs->image) S.copy_img_stride = cs->stride; else S.copy_stride = cs->stride; break; }
        case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI:
            if (vka_grid_enabled) grid_clear_request(a, NULL);
            if (!S.rc_skip && g_cb) clear_color(a, h.op, h.size);
            break;
        case OP_CLEAR_DS: if (!S.rc_skip && g_cb) clear_ds(a); break;
        case OP_CLEAR_TEX: if (vka_grid_enabled) grid_clear_request(NULL, a); if (!S.rc_skip && g_cb) clear_tex(a); break;
        case OP_COPY_B2T: if (g_cb && !S.copy_skip) copy_bt(a, 1); break;
        case OP_COPY_T2B: mdx_write(); qdx_write(); if (g_cb && !S.copy_skip) { vka_rw_pre(g_cb); copy_bt(a, 0); vka_rw_point(g_cb, 't', 0, 0, 0); } break;
        case OP_COPY_T2T: if (g_cb && !S.copy_skip) copy_t2t(a); break;
        case OP_DLSS: if (!compute_skipped() && g_cb) { vka_xfer_flush(g_cb, VKA_CONSUME_ALL); dlss_eval(a); } break;
        case OP_AS_BUILD: mdx_write(); qdx_write(); if (!compute_skipped() && g_cb) { vka_xfer_flush(g_cb, VKA_CONSUME_ALL); as_build(g_cb, a); } break;
        case OP_AS_COPY: mdx_write(); qdx_write(); if (!compute_skipped() && g_cb) { vka_xfer_flush(g_cb, VKA_CONSUME_ALL); as_copy(g_cb, a); } break;
        case OP_BARRIER: if (g_cb && !bar_kept) { int32_t bits; memcpy(&bits, a, 4); if (!vka_gbar_game(g_cb, (uint32_t)bits)) vka_bar_full(g_cb); } break;   // (vka_gbar.c: between dispatches, a compute-to-compute barrier at the next one)
        case OP_DRAW: if (vka_grid_enabled) grid_target_request("draw_request"); if (S.rc_eval) rc_draw_count();
                      if (S.rc_skip) { vka_rtlog_skip(&S.rt, S.has_rt, &S.d, "skipped by a render condition"); memu_cond_skip(p, a, h.size); }
                      if (!S.rc_skip && g_cb) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t); g_stat_draws++; mdx_before_draw(p, d); qdx_before_draw(p, d); memu_before_draw(p, d); uint64_t sk = 0; if (g_oq_count) vka_draw_stats(NULL, &sk, NULL, NULL);
                          if (!vka_rp_is_open() && S.has_rt && S.rt.depth) vka_rp_ds_hint(rp_ds_scan(p, &S.d, &S.rt, S.has_rt));
                          vka_draw(&S.d, &S.rt, S.has_rt, &S.sc, S.has_sc, d, NULL); oq_lost(sk); } else if (!S.rc_skip && g_oq_count) g_oq_lost++; break;
        case OP_DRAW_IDX: if (vka_grid_enabled) grid_target_request("draw_idx_request"); if (S.rc_eval) rc_draw_count();
                          if (S.rc_skip) vka_rtlog_skip(&S.rt, S.has_rt, &S.d, "skipped by a render condition");
                          if (!S.rc_skip && g_cb) { p_draw_idx t; g_stat_draws++; mdx_before_draw(p, NULL); qdx_before_draw(p, NULL); memu_before_draw(p, NULL); uint64_t sk = 0; if (g_oq_count) vka_draw_stats(NULL, &sk, NULL, NULL);
                          if (!vka_rp_is_open() && S.has_rt && S.rt.depth) vka_rp_ds_hint(rp_ds_scan(p, &S.d, &S.rt, S.has_rt));
                          vka_draw(&S.d, &S.rt, S.has_rt, &S.sc, S.has_sc, NULL, draw_idx_rec(a, h.size, &t)); oq_lost(sk); } else if (!S.rc_skip && g_oq_count) g_oq_lost++; break;
        case OP_DISPATCH:
            mdx_write(); qdx_write();
            if (!compute_skipped() && g_cb) {
                if (g_crumb_lv >= 4) g_watch_next = p + h.size;
                vka_dispatch(&S.d, a);
                if (g_crumb_lv >= 4) g_watch_next = NULL;
            }
            break;
        case OP_DRAW_TEX:
            if (vka_grid_enabled) grid_target_request("draw_tex_request");
            if (!VKA_ENV("DM_VK_DRAW_TEXTURE", 1)) not_yet(h.op);
            else if (!S.rc_skip && g_cb) draw_tex(a);
            if (!S.rc_skip && g_oq_count) { g_oq_lost++; g_oqs_skip++; }
            break;
        default: break;   // state: taken by vka_state_op above
        }
        if (g_rcl) rcl_op(h.op, a);
        if (h.size < 8) { VRED("command record of size %u at %p (op %u): the list is cut here", h.size, (const void *)p, h.op); return 0; }
        p += h.size;
    }
}
// A gate at a wait of the submission being replayed (vka_worker.c): what it recorded so far goes to the queue as a part of its own (when a part is left), so only the
// commands after the wait wait for the gate; at a submission's first wait nothing is recorded yet and its first submission waits. ev: the gate's host event (vka_dev.c
// "Gates"): the commands after the wait wait for it too, with the host's writes before it in scope (the CPU's writes before its signal, made after this went to the queue)
typedef struct { VkCommandBuffer cb; VkEvent ev; } gate_ev_arg;
static void gate_ev_wait(const void *a) {   // (on the encoder thread when it is on: in order with the calls before)
    gate_ev_arg ga; memcpy(&ga, a, sizeof ga);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdWaitEvents(ga.cb, 1, &ga.ev, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 1, &mb, 0, NULL, 0, NULL);
}
// Event signals recorded since the last commit: the CPU sees them only once that commit has run, and may wait for one before it sets the event a gate would wait for
int vka_rp_signals(void) { for (int i = 0; i < g_npost; i++) if (g_post[i].kind == 1) return 1; return 0; }
void vka_rp_gate(uint64_t g, VkEvent ev) {
    if (g_cb && vka_hung()) abandon_recording();
    if (g_cb && g_nx < NCHUNK && g_stat_ops > g_sub_ops0) { vka_disp_settle(g_cb); vka_rp_end(); chunk(); }
    vka_later_part();   // (the game may write its buffers before the wait ends)
    mdx_write(); qdx_write();   // (indirect arguments copied ahead across the wait: the CPU may write them before it ends it)
    if (g > g_gate_rec) g_gate_rec = g;
    if (g > g_gate_next) g_gate_next = g;   // (two gates before a submission: the later one, as gates open in order)
    if (g_cb && ev) {   // (outside a pass: a wait with the host stage may not be in one)
        vka_rp_end();
        vka_xfer_flush(g_cb, VKA_CONSUME_ALL);
        gate_ev_arg ga = {g_cb, ev};
        if (!vka_enc_call(gate_ev_wait, &ga, sizeof ga)) gate_ev_wait(&ga);
        vka_crumb(g_cb, CR_GATE, g);   // DM_VK_CRUMBS: the GPU got past the gate's semaphore and its event (warm-play losses at a gate: which of the two held it)
    }
}
void vka_rp_exec(const uint8_t *handle, uint64_t fence) { if (fence) g_cur_fence = fence; if (handle) { g_pk = NULL; g_nxret = 0; exec(handle, 0); } }
// The worker's replay of one handle of a submission: 1 when it stopped at a wait that does not hold yet (out: where it goes on)
int vka_rp_exec_pk(const uint8_t *handle, uint64_t fence, qs_cont *out) {
    if (fence) g_cur_fence = fence;
    if (!handle) return 0;
    g_pk = out; g_nxret = 0; int r = exec(handle, 0); g_pk = NULL; g_nxret = 0;
    return r;
}
// Goes on where a park stopped (c): the rest of the innermost list, then each caller's rest, outermost last
int vka_rp_resume(const qs_cont *c, uint64_t fence, qs_cont *out) {
    if (fence) g_cur_fence = fence;
    qs_cont k = *c; int r = 0;
    g_pk = out; g_nxret = k.nret; memcpy(g_xret, k.ret, sizeof(g_xret[0]) * (size_t)k.nret);
    if (exec(k.p, k.nret)) r = 1;
    for (int i = k.nret - 1; !r && i >= 0; i--) { g_nxret = i; if (exec(k.ret[i], i)) r = 1; }
    g_pk = NULL; g_nxret = 0;
    return r;
}
#endif
