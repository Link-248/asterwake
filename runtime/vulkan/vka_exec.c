// The occlusion queries (vka_oq_*, oq_*) follow Swap2-Native's: Copyright (c) 2026 Swap2-Native contributors, MIT (LICENSE).
// The command replay: hle_nvn.c records the game's NVN commands into the game's own command memory (nvn_obj.h records); a submission replays its handles here into one
// Vulkan command buffer (mtl_sub_begin → mtl_exec per handle → mtl_sub_commit). This milestone covers what a first frame needs: render targets,
// colour / depth-stencil / texture clears, buffer and texture copies, inline updates and fills, barriers, events, counters and fences. Draws and dispatches log once and are skipped
// until the shader side lands. Every transfer op is followed by a full memory barrier: correct, not fast
#if defined(__ANDROID__)
#include "vka_exec_parts.h"
qstate S;
vka_tf_queue *vka_tf_current(void) { return &S.tf; }
enum { NQS = 8 };
static qstate g_qs[NQS];
static int g_nqs;
_Static_assert(NSLOT < 64, "rc_sub_done takes a submission 64 back as done");
struct slot_state g_slot[NSLOT];   // tick: its latest commit's (free again once it is done)   // x: the command buffers a submission goes on in once it hands its first part to the queue (chunk)
unsigned g_slot_i;
static uint64_t g_part_freev[NSLOT * NCHUNK];
static vksh_list g_part_free = {.v = g_part_freev, .cap = NSLOT * NCHUNK};   // the parts' command buffers of finished submissions (vka_share.h)
static void slot_done(unsigned i) {   // the GPU is done with slot i's submission: what it took is free for any slot
    for (int p = 0; p < g_slot[i].nx; p++) vksh_give(&g_part_free, (uint64_t)(uintptr_t)g_slot[i].x[p]);
    g_slot[i].nx = g_slot[i].sent = 0; vka_draw_slot_done(i);
}
int g_chunk_draws = -1, g_nx;
static uint64_t g_chunk_d0, g_chunk_j0;
extern uint64_t vka_n_jobs;   // chunk(): draws a part, parts this submission, draws at its part's start
int g_copy_fmt, g_copy_slices;
static VkCommandPool g_pool;
VkCommandBuffer g_cb;   // the submission being recorded (NULL without a device)
VkCommandBuffer vka_rp_cb(void) { return g_cb; }
// Only the recorder touches this flag. The encoder gets its own copy in part_arg
// because the recorder can already be several command buffers ahead.
static int g_part_moves;
void vka_rp_image_move(void) { g_part_moves = 1; }
static int part_moves_take(void) { int moves = g_part_moves; g_part_moves = 0; return moves; }
static pop *g_post;
static int g_npost, g_postcap;
uint64_t g_frame, g_stat_ops, g_stat_draws, g_stat_skipped;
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
// (Splatoon Raiders' 285 ink queries came before its conditional clears, and the clears wiped the lit scene)
enum { RCK_TS = 1, RCK_CONST = 2, RCK_OQ = 3, RCK_OQC = 4 };   // a timestamp report; a counter written as a constant; a counted samples-passed report (OQC: its count goes on from the report before, no reset between)
typedef struct { uint64_t addr, sub, q0; uint32_t kind; uint16_t nq, lost;
#ifdef DM_GENERIC_HOST
    uint64_t since;   // first write after this report, including occlusion reports (q0 is their query)
#endif
} rc_ent;   // q0, nq, lost: a counted report's segment (its first query's sequence number, queries, draws counted 1; saturated at RCG_SAT)
enum { RCM_MAX = 1u << 20 };   // addresses kept at most (32 MB): a condition on a report at an address past it reads memory
static rc_ent *g_rcm;
static uint32_t g_rcm_cap, g_rcm_n;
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
int rc_sub_done(uint64_t s) {   // submission s has completed (its reports are in memory)
    if (g_rc_rec && s == g_n_sub) return 0;
    unsigned k = s % 64;
    if (g_rc_subf[k].sub == s) return g_rc_subf[k].fence <= vka_done();
    return 1;   // 64 or more submissions old: done (mtl_sub_begin waits for a slot's fence before reusing it, and there are NSLOT)
}
int g_rcl = -1;
static _Atomic uint64_t g_rc_done;   // DM_VK_RC_LOG lines left (rcl_op); the latest submission whose reports post_run has written

int vka_origin_ll(void) { return __atomic_load_n(&g_origin_ll, __ATOMIC_RELAXED); }
int vka_queue_origin_ll(void) { return g_queue_origin_ll; }
int vka_depth_zero(void) { return g_depth_zero; }
void mtl_set_origin_lower_left(int on) { if (__atomic_exchange_n(&g_origin_ll, on != 0, __ATOMIC_RELAXED) != (on != 0)) VLOGQ(present, "window origin: %s", on ? "lower left (the present flips the picture)" : "upper left"); }
void vka_rp_set_queue_origin(int on) { g_queue_origin_ll = on != 0; }
void mtl_set_depth_zero(int on) { g_depth_zero = on != 0; }
// Replay statistics every 300 frames (DM_VK_STATS=0: none): what a frame costs the GPU in passes and barriers (each pass loads and stores its attachments on a tiler), and the
// CPU per draw (recording: mtl_sub_begin to vkEndCommandBuffer)
extern uint64_t vka_n_rp, vka_n_bar;
uint64_t g_n_ub, g_n_sub, g_rec_ns, g_n_pclear, g_n_chunks;
static _Atomic uint64_t g_fstart[64], g_fstart_f[64];   // when the replay began recording each frame's first submission (its number mod 64): the adaptive floor's spans
uint64_t g_job_frame;
int g_job_frame_set;   // the frame of the submission the worker replays (vka_exec_sub_frame)
void vka_exec_sub_frame(uint64_t f) { g_job_frame = f; g_job_frame_set = 1; }
uint64_t vka_frame_start_ns(uint64_t f) { unsigned k = f % 64; return atomic_load(&g_fstart_f[k]) == f ? atomic_load(&g_fstart[k]) : 0; }   // now_ns; 0 = not known (vka_perf.c)
// The skipped-work warning (vka_skipwarn.h, DM_VK_SKIP_WARN): once per run, when the replay skipped over the threshold's share of the draws and dispatches in two windows of
// VKS_WINDOW frames in a row for causes of the device (refused pipelines and shaders, a missing feature) or shaders missing from the pack, the [RED] line below and
// nxhost_skip_status (the launcher's notice). Its advice follows the largest cause
static vkskip g_skipw;
static _Atomic int g_skipw_pct;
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

void post(pop o) {
    if (g_npost == g_postcap) { g_postcap = g_postcap ? g_postcap * 2 : 64; g_post = realloc(g_post, (size_t)g_postcap * sizeof *g_post); }
    g_post[g_npost++] = o;
}
static uint64_t g_sub_queries0;
uint64_t guest_ns(void);
_Atomic uint64_t g_cal_post[NSLOT];   // when a slot's submission had its completion processed (post_run): the tick's measure and DM_VK_TSCAL (below)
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
VkQueryPool g_sqp;
static int g_sq_n, g_sq_base, g_seg = -1;
static PFN_vkGetQueryPoolResults g_sq_get;
double g_sq_ns;
// Segment timestamps are read when a submission's effects run (post_run), which for a report carried to a later signal can be after its slot has been reused and its
// queries reset (a frame has more submissions than NSLOT slots). A slot keeps the results of its last SHN uses (sh_save, at the reuse, once its work is done); a report knows
// its slot's use (pop.q0)
enum { SHN = 4 };
static uint64_t g_sh[NSLOT][SHN][SEGQ];
static _Atomic uint32_t g_sh_use[NSLOT][SHN], g_slot_use[NSLOT];
static int g_slot_nq[NSLOT];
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
            // A timestamp report's counter: the time, or 0 under render_cond (as on the GPU). Samples passed not counted (oq_report: DM_VK_OCCLUSION=0, no query
            // pool, no GPU): 1, so occlusion culling keeps everything visible
            uint64_t t = ops[i].type; int ts = t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP; uint64_t tk = ts ? nvn_timestamp_from_ns(report_ns(ops[i].mode, g)) : ticks;
            uint64_t rec[2] = {ts ? (DM_GAME_RENDER_COND ? 0 : tk) : t == NVN_COUNTER_TYPE_SAMPLES_PASSED ? 1 : tfc_read(t), t == NVN_COUNTER_TYPE_ZCULL_STATS ? 0 : tk};   // (depth culling statistics are four words and no time)
            rc_store(&ops[i], rec);
        }
    }
    free(ops);
}

void vka_perf_thread(int nice);   // vka_perf.c
static uint64_t g_sub_draws0, g_sub_ops0, g_sub_skip0, g_sub_t0;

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
    vka_barrier(g_cb);   // the host's writes to guest memory before this submission (made available by the submit), and earlier submissions' writes
    vka_crumb(g_cb, CR_PART_BEGIN, 0);
    if (!cont) { uint64_t tp0 = now_ns(); vka_tex_prepare(g_cb); g_t_prep += now_ns() - tp0;
                 vka_barrier(g_cb); }   // the re-uploads of CPU-written textures before the submission's draws read them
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
uint64_t g_cur_fence;   // the fence of the submission being replayed, reserved before it (vka_worker.c); 0 = reserved at its commit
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
    if (VKA_ENV("DM_VK_PARTLOG", 0) && g_nx) { char zb[400]; vka_rp_zstats(zb, sizeof zb); VLOG("last part of the submission of frame %llu: %llu draws%s", (unsigned long long)g_frame, (unsigned long long)(g_stat_draws - g_chunk_d0), zb); }
    vka_disp_settle(g_cb);   // the submission's last dispatches before the steps below and the next submission's (vka_draw.c "Dispatch order")
    rcg_flush();   // its occlusion queries' results into the predicate buffer (Render conditions on the GPU), the passes ended
    vka_rw_point(g_cb, 'e', 0, 0, 0); vka_rw_commit(fence);   // DM_VK_RANGE_WATCH: the bytes at the submission's end, logged once it is done
    vka_tex_writeback(g_cb, fence);   // publish GPU writes to CPU-readable storage before the host barrier
    if (vka_grid_enabled) vka_grid_flush(g_cb);
    vka_tex_pfb_commit(g_cb, fence);   // the texture IDs its shaders read through the pool: copied out for the host (the barrier below) and cleared
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT};
    vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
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
    if (g_rc_paths & RC_PRED) atomic_store(&g_rcg_fence, fence);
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
    if (mode == 5) {   // FSR 4.1 Lite (vka_ndsr.c): the game's depth, motion vectors and jitter, the NPU's network; GSR 2 when it cannot run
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
    vka_barrier(g_cb);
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
int vka_memu_on(void);
int vka_memu_bar_met(int kept, int open, int cut_short);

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
    if (!a || (a & 3) || a + n < a) return 0;
    if (vka_addr(a, n, NULL, NULL, NULL) || !nvn_sparse_alias(a, a + n)) return a;
    uint64_t p;
    return nvn_sparse_buffer_run(a, n, &p) == n ? p : 0;
}
volatile uint32_t *vka_event_word(volatile uint32_t *w) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (!nvn_sparse_buffer_candidate((uintptr_t)w)) return w;   // outside all reservations
#endif
    if (!VKA_ENV("DM_VK_EVENT_SPARSE", 1)) return w;
    return (volatile uint32_t *)(uintptr_t)rc_address((uintptr_t)w, sizeof *w);
}
static int rc_cond(const p_render_cond *rc, const uint8_t *next) {
    int on = next && VKA_ENV("DM_VK_RC_GPU", vka_rcg_default()) != 0, why, which, inv;   // (next: the record after the condition; none for a condition the GPU does not take)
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
// Draws are kept (vka_later.c): their copies are of the memory before these writes, and work on their targets keeps its order. 1 = the record is a clear, kept too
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
                         if (vka_memu_on() && !vka_memu_bar_met(bar_kept, bar_open, g_memu_short || g_memu_sub != g_n_sub)) g_memu_cover = 0;   // (the batch's entries past a barrier not taken in the pass go: vka_drawmesh.c)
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
        case OP_CLEAR_BUF: mdx_write(); qdx_write(); if (g_cb && !S.copy_skip) { const p_clear_buf *cb = a; vka_rw_pre(g_cb); buf_fill(cb->addr, cb->size, cb->value); vka_barrier(g_cb); vka_rw_point(g_cb, 'f', 0, cb->value, cb->addr); } break;
        case OP_COPY_B2B: mdx_write(); qdx_write(); if (g_cb && !S.copy_skip) { uint64_t s_, d, n; memcpy(&s_, a, 8); memcpy(&d, (const uint8_t *)a + 8, 8); memcpy(&n, (const uint8_t *)a + 16, 8); vka_rw_pre(g_cb); buf_copy(s_, d, n); vka_barrier(g_cb); vka_rw_point(g_cb, 'c', 0, s_, d); } break;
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
            vka_barrier(g_cb); vka_rw_point(g_cb, 'u', 0, sizeof header, msg.target);
            break;
        }
        case OP_UPDATE_UB: mdx_write(); qdx_write(); g_n_ub++; if (g_cb) { uint64_t d, n; memcpy(&d, a, 8); memcpy(&n, (const uint8_t *)a + 8, 8); if (!vka_rp_ub_defer(d, n, (const uint8_t *)a + 16)) { vka_rp_end(); vka_rw_pre(g_cb); buf_update((const uint8_t *)a + 16, d, n); vka_barrier(g_cb); vka_rw_point(g_cb, 'u', 0, n, d); } } break;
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
        case OP_DLSS: if (!compute_skipped() && g_cb) dlss_eval(a); break;
        case OP_AS_BUILD: mdx_write(); qdx_write(); if (!compute_skipped() && g_cb) as_build(g_cb, a); break;
        case OP_AS_COPY: mdx_write(); qdx_write(); if (!compute_skipped() && g_cb) as_copy(g_cb, a); break;
        case OP_BARRIER: if (g_cb && !bar_kept) { int32_t bits; memcpy(&bits, a, 4); if (!vka_gbar_game(g_cb, (uint32_t)bits)) vka_barrier(g_cb); } break;   // (vka_gbar.c: between dispatches, a compute-to-compute barrier at the next one)
        case OP_DRAW: if (vka_grid_enabled) grid_target_request("draw_request"); if (S.rc_eval) rc_draw_count();
                      if (S.rc_skip) { vka_rtlog_skip(&S.rt, S.has_rt, &S.d, "skipped by a render condition"); memu_cond_skip(p, a, h.size); }
                      if (!S.rc_skip && g_cb) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t); g_stat_draws++; mdx_before_draw(p, d); qdx_before_draw(p, d); memu_before_draw(p, d); uint64_t sk = 0; if (g_oq_count) vka_draw_stats(NULL, &sk, NULL, NULL);
                          vka_draw(&S.d, &S.rt, S.has_rt, &S.sc, S.has_sc, d, NULL); oq_lost(sk); } else if (!S.rc_skip && g_oq_count) g_oq_lost++; break;
        case OP_DRAW_IDX: if (vka_grid_enabled) grid_target_request("draw_idx_request"); if (S.rc_eval) rc_draw_count();
                          if (S.rc_skip) vka_rtlog_skip(&S.rt, S.has_rt, &S.d, "skipped by a render condition");
                          if (!S.rc_skip && g_cb) { p_draw_idx t; g_stat_draws++; mdx_before_draw(p, NULL); qdx_before_draw(p, NULL); memu_before_draw(p, NULL); uint64_t sk = 0; if (g_oq_count) vka_draw_stats(NULL, &sk, NULL, NULL);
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
