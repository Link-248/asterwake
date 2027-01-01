// The replay worker: the game's submissions and presents are replayed on a thread of their own, so the game's thread goes on to its next frame while the
// Vulkan commands of this one are recorded (on the Adreno 840 phone Donkey Kong Bananza's level spent ~48 ms a frame recording and ~29 ms in its own
// work on the same thread, one after the other).
//
// What the game sees stays what NVN promises, as the inline replay gave it:
// - Order: submissions, presents and queue finalizations are replayed in the order the game made them (one FIFO, one thread).
// - Fences: a submission's fence is reserved when the game submits (vka_fence_next, in order), so mtl_last_fence, QueueFenceSync and the window's acquire syncs name
//   it at once; a sync fenced inside a command buffer (OP_FENCE_SYNC) is given it before the submission is queued (fence_syncs), as the game may wait on it right
//   after. A wait for a fence the worker has not submitted yet waits for it (vka_wait_done waits for completion, not for submission); the hang detection only
//   counts fences handed to the GPU.
// - Presents: the ticket is reserved when the game presents (vka_present_reserve: its order and the bound of the present queue), the frame is filled when the
//   worker reaches it, after every submission before it was handed to the queue.
// - CPU reads at replay time (deferred texture binds, render conditions, indirect counts, texture uploads from storage) happen later than inline, which is
//   closer to the GPU reading them when it runs the commands; the game cannot rely on the old timing (its GPU runs a frame or more behind).
// - mtl_finish / mtl_drain wait for the last fence reserved, so for the worker too.
// - GPU waits (nvnCommandBufferWaitEvent / WaitSync, nvnQueueWaitSync): a wait that does not hold parks only its own NVN queue until its producer on another queue has been
//   replayed (vka_qsched.h); the other queues' submissions go on. DM_VK_EVENT_WAIT=0 passes every wait, as before 2026-11-09 (submission order only). A wait for an event the
//   CPU sets is a gate instead: replayed at once, the GPU waits (vka_qsched.h "Waits for the CPU"; DM_VK_EVENT_GATE=0 parks it as in v0.2.8).
// The game runs at most DM_VK_WORKER_FRAMES (default 1) presents ahead of the worker. DM_VK_WORKER=0 replays inline on the submitting thread, as before (waits pass).
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_qsched.h"
#include "vka_staging.h"
#include "gpu/nvn_mtl.h"
#include "gpu/nvn_sync.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
uint64_t vka_frame(void);
void vka_exec_sub_frame(uint64_t f);
void vka_rp_gate(uint64_t g, VkEvent ev);   // vka_exec.c
int vka_rp_signals(void);
static uint64_t wns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
// Where the time goes (logged every 300 presents): the worker busy replaying, idle waiting for a job; the game waiting for room in the queue
static uint64_t g_busy_ns, g_idle_ns, g_room_ns, g_sub_ns;
static _Atomic uint64_t g_room_all, g_sub_all, g_sub_cpu_all;   // cumulative (vka_worker_waits: the [longframe] line's attribution); sub_cpu: the worker's CPU time in submissions
void vka_worker_waits(uint64_t *room_ns, uint64_t *sub_ns) { if (room_ns) *room_ns = atomic_load(&g_room_all); if (sub_ns) *sub_ns = atomic_load(&g_sub_all); }
uint64_t vka_worker_sub_cpu(void) { return atomic_load(&g_sub_cpu_all); }   // a recording time far above it: the replay thread was blocked in the submission, not busy
// Since this thread began: its CPU time in the kernel (counted in the kernel's 4 ms ticks: right on average, not for one submission) and its page faults
static _Atomic uint64_t g_kern_ns, g_faults;
void vka_worker_kernel(uint64_t *ns, uint64_t *faults) { *ns = atomic_load(&g_kern_ns); *faults = atomic_load(&g_faults); }
static void kernel_note(void) {
#ifdef RUSAGE_THREAD
    struct rusage u; if (getrusage(RUSAGE_THREAD, &u)) return;
    atomic_store_explicit(&g_kern_ns, (uint64_t)u.ru_stime.tv_sec * 1000000000ull + (uint64_t)u.ru_stime.tv_usec * 1000ull, memory_order_relaxed);
    atomic_store_explicit(&g_faults, (uint64_t)(u.ru_minflt + u.ru_majflt), memory_order_relaxed);
#endif
}
static uint64_t thread_cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

enum { J_SUB = 1, J_PRESENT, J_FORGET, J_WAIT, J_PROG_FORGET };
typedef struct {
    int kind;
    uint64_t place;   // J_SUB: vka_place_seq at the submit
    uint64_t serial, fence, frame; int origin_ll;   // J_SUB: the queue, its window origin, the fence reserved for it, the game's frame when it submitted; J_WAIT: the queue, the fence it waits for
    const uint8_t **h; int nh;                   // J_SUB: the command handles, in order
    qs_wsnap *ws; int nws;                       // J_SUB: what the syncs of its WAIT_SYNC records held when it was submitted
    struct stgs *stg; int waited;                // J_SUB: its uploads' sources at the submit; an event wait was met on the way
    int w0done, w0kind; volatile uint32_t *w0word; uint32_t w0mode, w0value; uint64_t w0fence;   // J_SUB: its first wait, when no event signal comes before it (qs_sub.w0kind)
    uint64_t ticket; tex_t t; double period; int has_crop, crop[4];   // J_PRESENT (serial: its queue)
} job_t;
enum { NJOB = 256 };
static job_t g_q[NJOB]; static uint64_t g_qin, g_qout, g_pres_in, g_pres_out;   // jobs queued / done; presents queued / done
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static int g_on = -1, g_frames = 1, g_up;
// Program key tables the game's thread replaced or finalized (nvn_program.c nvn_pk_publish, mtl_prog_retire): a job queued before may still read one (vka_prog_shaders), so each is freed
// once the worker has done every job queued when it was retired (g_qout >= after). A list, not jobs: a burst of rebinds takes no queue room, so the game never waits for it
typedef struct retired { struct retired *next; uint64_t after; void *keys; } retired;
static retired *g_retired;   // (g_mu)
// The submission being gathered on the game's thread (the host submits under its own lock: one at a time)
static job_t g_cur; static int g_cur_cap, g_in_sub; static uint64_t g_pend_serial; static int g_pend_origin;

// ---------- Upload sources at the submit (vka_staging.h) ----------
typedef struct stgs { int n, cap, after_event; vka_stg *v; } stgs;
static _Atomic uint64_t g_stg_bytes;
static stgs *g_stg_cur; static int g_stg_at;   // the submission being replayed (replay thread), and where its next copy is expected
void vka_staging_gpu(uint64_t a, uint64_t n) { vka_stg_gpu(a, n); }
static int stg_mode(void) { static int m = -1; if (m < 0) { const char *e = getenv("DM_VK_STAGING_KEEP"); m = e && *e ? atoi(e) : 2; } return m; }
// The copy strides are the queue's, across its submissions (vka_exec.c S). ponytail: 16 queues; one past them has strides 0, which vka_staging_kept refuses when wrong
static struct { uint64_t serial; int64_t row, img; } g_stg_q[16];
static int stg_queue(uint64_t serial) { for (int i = 0; i < 16; i++) { if (!g_stg_q[i].serial) g_stg_q[i].serial = serial; if (g_stg_q[i].serial == serial) return i; } return -1; }
static void stg_copy(job_t *j, const p_copy_b2t *c, int64_t row, int64_t img) {   // game's thread, at the submit
    int64_t r, m; size_t n = c->tex && !(c->flags & DM_COPY_KEPT) ? dm_copy_span(c->tex, &c->r, row, img, &r, &m) : 0;
    void *b; uint64_t bo;
    if (!n || n > VKS_ONE_MAX || vka_stg_gpu_over(c->src, n) || !mtl_addr(c->src, n, &b, &bo)) return;
    if (!j->stg && !(j->stg = calloc(1, sizeof *j->stg))) return;
    stgs *g = j->stg;
    if (g->n == g->cap) { int nc = g->cap ? 2 * g->cap : 16; vka_stg *v = realloc(g->v, (size_t)nc * sizeof *v); if (!v) return; g->v = v; g->cap = nc; }
    vka_stg s = {.rec = c, .src = c->src, .n = n, .row = row, .img = img};
    const uint8_t *p = (const uint8_t *)(uintptr_t)c->src;
    s.stamp = vka_stg_stamp(p, n);
    if (vka_stg_keep_now(stg_mode(), j->waited)) {
        if (atomic_fetch_add(&g_stg_bytes, n) + n <= VKS_CAP) s.data = malloc(n);
        if (s.data) memcpy(s.data, p, n);
        else { atomic_fetch_sub(&g_stg_bytes, n); static _Atomic int k; if (!atomic_fetch_add(&k, 1)) VLOG("staging uploads: over %u MB waiting for the replay: some read the memory, which the game may have reused", VKS_CAP >> 20); }
    }
    g->v[g->n++] = s;
}
static void stg_free(stgs *g) {
    if (!g) return;
    for (int i = 0; i < g->n; i++) if (g->v[i].data) { free(g->v[i].data); atomic_fetch_sub(&g_stg_bytes, g->v[i].n); }
    free(g->v); free(g);
}
// A list can be called on both sides of the wait. Remember it across a park
// even when the lookup restarts at the first occurrence of the same record.
void vka_staging_wait(void) { if (g_stg_cur && VKA_ENV("DM_VK_STAGING_WAIT", 1)) g_stg_cur->after_event = 1; }
const uint8_t *vka_staging_kept(const void *rec, int64_t row_st, int64_t img_st, uint64_t *n) {
    const stgs *g = g_stg_cur; if (!g) return NULL;
    int i = g_stg_at < g->n && g->v[g_stg_at].rec == rec ? g_stg_at : -1;
    for (int k = 0; i < 0 && k < g->n; k++) if (g->v[k].rec == rec) i = k;
    if (i < 0) return NULL;
    g_stg_at = i + 1; const vka_stg *s = &g->v[i];
    if (g->after_event && !s->data) return NULL;   // the producer may fill it up to the signal. Kept bytes still follow the usual checks
    if (s->row != row_st || s->img != img_st || vka_tex_raw_pending(s->src, s->n)) return NULL;
    int was = vka_stg_keeping(), use = vka_stg_use(s);
    if (!was && vka_stg_keeping()) VLOG("staging uploads: this game reuses an upload's source before the replay reads it (%#llx, %llu bytes): from now on each submit keeps those bytes (DM_VK_STAGING_KEEP=0: no)",
                                        (unsigned long long)s->src, (unsigned long long)s->n);
    if (!use) return NULL;
    *n = s->n; return s->data;
}

int vka_worker_on(void) {
    if (g_on < 0) { const char *e = getenv("DM_VK_WORKER"); g_on = !e || atoi(e); e = getenv("DM_VK_WORKER_FRAMES"); g_frames = e && atoi(e) > 0 ? atoi(e) : 1; }
    return g_on;
}
// Core placement (live, CPU masks as decimal numbers, 0 = leave as is: 192 = cpus 6-7): DM_VK_AFF_REPLAY for this thread, DM_VK_AFF_ALL for every thread of the process (read at each job),
// DM_VK_AFF_LANES one phone core for each Switch core: 345612 = the game's threads pinned to Switch core 0 run on cpu 3 alone, core 1's on cpu 4 ... It wins over DM_VK_AFF_ALL, which can keep every other
// thread off those cores (docs/reference/threads.md, "Workers on different cores start milliseconds apart")
// DM_VK_AFF_REPLAY=-1 (not the default, it costs Mario Kart World a fifth of its frame rate): this thread on the cores with the phone's top clock, tried again while the phone has them parked (the kernel then refuses the mask, and parking a core later puts the thread back
// on all cores)
// DM_VK_LEAD_NICE=<n> (default -14, 0 = off): the game's threads pinned to Switch core 0 at the main thread's priority or better get this nice value, ahead of the workers of the other cores (they all have -4). On a console
// each of them has its core at once; here they queue for a few fast cores, and the one on core 0 is the one the others build on (the main thread, the first worker of a job system)
// DM_VK_LEAD_LOCK=0 (default 1): without that a lead thread that waits for a lock no longer lends its place to the lock's owner (hle_thread.c 0x1A)
#include <sched.h>
#include <dirent.h>
#include <errno.h>
#include <sys/resource.h>
#include <unistd.h>
#define AFF_THREADS 256   // Mario Kart World has more than 64 pinned threads
#define LEAD_PRIO 44      // Horizon's default, the main thread's: background threads of core 0 (48 and more) stay behind
static void aff_set(pid_t tid, unsigned mask) {
    cpu_set_t cs; CPU_ZERO(&cs); for (int c = 0; c < 32; c++) if (mask >> c & 1) CPU_SET(c, &cs);
    if (sched_setaffinity(tid, sizeof cs, &cs)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("sched_setaffinity(%d, %#x): errno %d", (int)tid, mask, errno); }
}
static void aff_lanes(int v, int log) {   // v = 0: those threads on all cores again
    int tid[AFF_THREADS], core[AFF_THREADS], prio[AFF_THREADS], n = dm_guest_pinned(tid, core, prio, AFF_THREADS), placed = 0; char cpu[12]; int k = snprintf(cpu, sizeof cpu, "%d", v);
    for (int i = 0; i < n; i++) if (!v || core[i] < k) { aff_set(tid[i], v ? 1u << (cpu[core[i]] - '0') : ~0u); placed++; }
    if (log) VLOG("DM_VK_AFF_LANES=%d: %d of %d pinned game threads", v, placed, n);
}
static unsigned aff_top(void) {   // the cores with the highest top clock; 0 when all are alike or the phone reports no clocks
    static unsigned mask; static int known; if (known) return mask;
    long k[32] = {0}, top = 0, low = 0; int n = (int)sysconf(_SC_NPROCESSORS_CONF); if (n > 32) n = 32;
    for (int c = 0; c < n; c++) {
        char p[96]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE *f = fopen(p, "r"); if (f) { if (fscanf(f, "%ld", &k[c]) != 1) k[c] = 0; fclose(f); }
        if (k[c] > top) top = k[c];
        if (!c || k[c] < low) low = k[c];
    }
    for (int c = 0; c < n && top > low; c++) if (k[c] == top) mask |= 1u << c;
    known = 1; return mask;
}
static int aff_has(unsigned mask) {   // this thread is on exactly these cores
    cpu_set_t cs; CPU_ZERO(&cs); if (sched_getaffinity(0, sizeof cs, &cs)) return 1;
    for (int c = 0; c < 32; c++) if (!CPU_ISSET(c, &cs) != !(mask >> c & 1)) return 0;
    return 1;
}
// This thread on every core but those with the phone's top clock (on = 0: on all again); 1 = it is off them, 0 = the cores are all alike, or the kernel refused
int vka_off_top_cores(int on) {
    unsigned top = aff_top(), m = 0; int n = (int)sysconf(_SC_NPROCESSORS_CONF); for (int c = 0; c < n && c < 32; c++) if (!on || !(top >> c & 1)) m |= 1u << c;
    if (!top || !m) return 0;
    if (aff_has(m)) return on != 0;
    cpu_set_t cs; CPU_ZERO(&cs); for (int c = 0; c < 32; c++) if (m >> c & 1) CPU_SET(c, &cs);
    return !sched_setaffinity(0, sizeof cs, &cs) && on;
}
static void aff_top_keep(void) {
    unsigned m = aff_top(); if (!m || aff_has(m)) return;
    cpu_set_t cs; CPU_ZERO(&cs); for (int c = 0; c < 32; c++) if (m >> c & 1) CPU_SET(c, &cs);
    static int said; if (!sched_setaffinity(0, sizeof cs, &cs) && !said) { said = 1; VLOG("DM_VK_AFF_REPLAY=-1: the replay thread runs on the fastest cores (mask %#x)", m); }
}
// A lead thread that waits by spinning in the game's own code takes the core its workers need (measured: rounds twice as long), and one that loads for seconds would hold everything else up: a thread that
// used more than half a core since the last look keeps its own priority until it is below a third again
uint64_t vka_thread_cpu_ns(int tid) {
    struct timespec t; return clock_gettime((clockid_t)(~(unsigned)tid << 3 | 6), &t) ? 0 : (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static void lead_nice(int nice, int log) {   // nice 0: each back to what it had
    static struct lead { int tid, was, on, seen; uint64_t cpu, t; } had[AFF_THREADS]; static int nhad, set;   // set: the value given at the last look
    int tid[AFF_THREADS], core[AFF_THREADS], prio[AFF_THREADS], n = nice ? dm_guest_pinned(tid, core, prio, AFF_THREADS) : 0, lead = 0, busy = 0, ln = 0; char shares[160] = "";
    for (int k = 0; k < nhad; k++) had[k].seen = 0;
    for (int i = 0; i < n; i++) {
        if (core[i] || prio[i] > LEAD_PRIO) continue;
        int k = 0; while (k < nhad && had[k].tid != tid[i]) k++;
        errno = 0; int now = getpriority(PRIO_PROCESS, (id_t)tid[i]); uint64_t c = vka_thread_cpu_ns(tid[i]), t = wns(); if (errno) continue;
        int lent = now == nice + 1;   // the owner of a lock another lead thread waits for (hle_thread.c 0x1A), for the moment: not its own value
        if (k == nhad) { if (lent) continue;  if (nhad == AFF_THREADS) break; had[nhad++] = (struct lead){.tid = tid[i], .was = now, .cpu = c, .t = t, .seen = 1}; continue; }   // its share is known at the next look
        struct lead *h = &had[k]; double share = t > h->t ? (double)(c - h->cpu) / (double)(t - h->t) : 0; h->seen = 1; h->cpu = c; h->t = t;
        int on = share < (h->on ? 0.5 : 0.34);
        if (ln < (int)sizeof shares - 24) ln += snprintf(shares + ln, sizeof shares - (size_t)ln, " %d %.0f %%%s", h->tid, 100 * share, on ? "" : "!");
        if (on != h->on && !on) busy++;
        if (on ? now != nice : h->on) setpriority(PRIO_PROCESS, (id_t)h->tid, on ? nice : h->was); else if (!on && !lent) h->was = now;
        h->on = on; lead += on;
    }
    for (int k = 0; k < nhad;) {   // switched off, ended, or moved to another core or priority by the game
        if (had[k].seen) { k++; continue; }
        errno = 0; if (had[k].on && getpriority(PRIO_PROCESS, (id_t)had[k].tid) == set && !errno) setpriority(PRIO_PROCESS, (id_t)had[k].tid, had[k].was);
        had[k] = had[--nhad];
    }
    set = nice;
    static unsigned looks; DIR *d = nice && !(looks++ & 7) ? opendir("/proc/self/task") : NULL; struct dirent *e;   // a host thread made by a lead thread inherits its nice value
    while (d && (e = readdir(d))) {
        int t = atoi(e->d_name), k = 0; if (t <= 0) continue;
        while (k < nhad && had[k].tid != t) k++;
        errno = 0; if (k == nhad && getpriority(PRIO_PROCESS, (id_t)t) == nice && !errno) setpriority(PRIO_PROCESS, (id_t)t, -4);
    }
    if (d) closedir(d);
    static int was_lead = -1; if (log || busy || lead != was_lead || looks % 32 == 1)
        VLOGQ(perf, "DM_VK_LEAD_NICE=%d: %d game threads of Switch core 0 go first; their processor time (thread, share of a core, ! = too busy, keeps its own priority):%s", nice, lead, shares);
    was_lead = lead;
}
static void aff_check(void) {
    static unsigned a_was; static int l_was, r_was, p_was; static uint64_t l_t, r_t, p_t;
    int r = VKA_ENV("DM_VK_AFF_REPLAY", 0), p = VKA_ENV("DM_VK_LEAD_NICE", -14); unsigned a = (unsigned)VKA_ENV("DM_VK_AFF_ALL", 0);
    if (a != a_was) { a_was = a; if (a) { DIR *d = opendir("/proc/self/task"); struct dirent *e; int n = 0;
            while (d && (e = readdir(d))) if (e->d_name[0] != '.') { aff_set((pid_t)atoi(e->d_name), a); n++; }
            if (d) closedir(d); VLOG("DM_VK_AFF_ALL=%#x: %d threads", a, n); } }
    int l = VKA_ENV("DM_VK_AFF_LANES", 0); if (l < 0) l = 0;
    if (l != l_was || (l && wns() - l_t > 1000000000ull)) { aff_lanes(l, l != l_was); l_was = l; l_t = wns(); }   // again each second: threads the game starts later, and after Android's or DM_VK_AFF_ALL's reset
    if (r != r_was) { r_was = r; r_t = 0; if (r >= 0) { aff_set(0, r ? (unsigned)r : ~0u); VLOG("DM_VK_AFF_REPLAY=%#x", (unsigned)r); } }
    if (r < 0 && wns() - r_t > 100000000ull) { aff_top_keep(); r_t = wns(); }
    static uint32_t e_gen; uint32_t g = atomic_load(&vka_env_gen);   // DM_QOS_EDGES may be set while the game runs
    if (e_gen != g) { char e[32]; e_gen = g; dm_qos_edges(vka_env_str("DM_QOS_EDGES", e, sizeof e) ? e : NULL); }
    if (p < -20 || p > 0) p = 0;
    static int k_was; int k = p && VKA_ENV("DM_VK_LEAD_LOCK", 1); if (k != k_was) { k_was = k; dm_lead_locks(k ? LEAD_PRIO : -1); }
    if (p != p_was || (p && wns() - p_t > 1000000000ull)) { lead_nice(p, p != p_was); p_was = p; p_t = wns(); }   // again each second: threads the game starts later, and what else sets a priority
}
// ---------- Queue dependencies (vka_qsched.h), on the worker thread ----------
uint64_t vka_rp_sub_commit_part(uint64_t reserved, int final);   // vka_exec.c
int vka_rp_exec_pk(const uint8_t *handle, uint64_t fence, qs_cont *out);
int vka_rp_resume(const qs_cont *c, uint64_t fence, qs_cont *out);
static qs g_qs;
static int g_qs_on = -1;   // DM_VK_EVENT_WAIT (default: the profile's event_wait, on unless it says off; read when the worker starts)
static _Thread_local int t_worker;
static _Atomic uint64_t g_cpu_want; static uint64_t g_stuck_t;   // highest fence a host wait needs in full, and since when the worker is stuck
static int g_kick;   // (under g_mu) an event word written on the CPU
static uint64_t g_ctick[VKA_NSLOT * 2], g_landed;   // the scheduler's last commits' ticks (at most one a command buffer slot is on its way); how many have landed
static uint64_t qs_done_cb(void *c) {
    (void)c; uint64_t d = vka_tick_done(); while (g_landed < g_qs.commits && g_ctick[(g_landed + 1) % (VKA_NSLOT * 2)] <= d) g_landed++;
    return g_landed;
}
static uint64_t qs_now_cb(void *c) { (void)c; return wns(); }
static int qs_pending_cb(void *c) {
    // A picked job stays at g_qout until replayed. New work can also arrive during a poll or wake the worker from its timed wait.
    (void)c; pthread_mutex_lock(&g_mu);
    int have = 0;   // only submissions can supply a signal. Unrelated presents and queue-level waits must not defer a timeout indefinitely.
    for (uint64_t i = g_qout; i != g_qin; i++) if (g_q[i % NJOB].kind == J_SUB) { have = 1; break; }
    pthread_mutex_unlock(&g_mu);
    return have;
}
static void qs_timeout_cb(void *c, const qs_sub *s) {
    (void)c; static _Atomic uint64_t n; uint64_t k = atomic_fetch_add(&n, 1) + 1;
    if (k > 8 && (k & (k - 1))) return;
    if (s->wkind == 1) VRED("a GPU wait parked queue %llu for %.0f ms: its producer did not come (event %p: wants %s %u, holds %u; fence %llu): released (%llu so far)",
                            (unsigned long long)s->serial, (wns() - s->t_park) / 1e6, (const void *)s->word, s->mode ? ">= (wrapping)" : "==", s->value, *s->word, (unsigned long long)s->fence, (unsigned long long)k);
    else VRED("a GPU wait parked queue %llu for %.0f ms: fence %llu was not handed to the queue (submission fence %llu): released (%llu so far)", (unsigned long long)s->serial,
              (wns() - s->t_park) / 1e6, (unsigned long long)s->wfence, (unsigned long long)s->fence, (unsigned long long)k);
}
// ---------- The GPU-wait trace ----------
// Mario Kart World 1.8.0 on Turnip V39 lost the device at random, 7 to 70 s into play, with GPU waits on (2026-11-10): each time a queue-6 compute submission cut at a
// wait and its queue-1 producer were the work in flight, and the logs held no more than that. DM_VK_QS_TRACE=n (restart; default 512, 0 = off) keeps the last n events of
// the queue scheduler and the submissions in a ring: each submission as the worker takes it, each park, each wait that held at once and whose value it saw (a signal
// still queued on the replay, from which frame, or memory), each release and valve, each replayed event signal and the value it leaves, each commit with its timeline
// signal (or none), the GPU's progress and the last value handed to the queue, each part handed over inside a submission, each event value the completion thread wrote,
// presents, CPU threads' fence waits and failed submits. Nothing is logged while all goes well; when a GPU hang is declared (a lost device, or no progress) the ring is
// printed oldest first (vka_qtrace_dump, from vka_exec_hang_report). The cost: a mutex and 64 bytes per event, about 40 events a frame
typedef struct { uint64_t t, q, f, x; uint32_t a, b, c, d; const volatile void *w; uint8_t kind; } qt_t;
static qt_t *g_qt; static uint32_t g_qtn; static uint64_t g_qti; static pthread_mutex_t g_qtmu = PTHREAD_MUTEX_INITIALIZER; static pthread_once_t g_qt_once = PTHREAD_ONCE_INIT;
static void qt_init(void) {
    const char *e = getenv("DM_VK_QS_TRACE"); long n = e && *e ? atol(e) : 512;
    if (n > 65536) n = 65536;
    if (n > 0 && (g_qt = calloc((size_t)n, sizeof *g_qt))) g_qtn = (uint32_t)n;
}
int vka_qtrace_on(void) { pthread_once(&g_qt_once, qt_init); return g_qtn > 0; }
void vka_qtrace(int kind, uint64_t q, uint64_t fence, uint64_t x, uint32_t a, uint32_t b, uint32_t c, uint32_t d, const volatile void *w) {
    if (!vka_qtrace_on()) return;
    uint64_t t = wns();
    pthread_mutex_lock(&g_qtmu);
    g_qt[g_qti++ % g_qtn] = (qt_t){t, q, fence, x, a, b, c, d, w, (uint8_t)kind};
    pthread_mutex_unlock(&g_qtmu);
}
static const char *qt_op(uint32_t mode) { return mode ? ">=" : "=="; }
void vka_qtrace_dump(void) {
    if (!vka_qtrace_on()) return;
    pthread_mutex_lock(&g_qtmu);
    uint64_t n = g_qti < g_qtn ? g_qti : g_qtn, i0 = g_qti - n, now = wns();
    qt_t *c = malloc((size_t)(n ? n : 1) * sizeof *c);
    if (c) for (uint64_t i = 0; i < n; i++) c[i] = g_qt[(i0 + i) % g_qtn];
    pthread_mutex_unlock(&g_qtmu);
    if (!c) return;
    VRED("GPU hang: the last %llu events of the GPU-wait trace (DM_VK_QS_TRACE), oldest first; times are before this line", (unsigned long long)n);
    static const char *const src[] = {"?", "a signal queued this frame", "a signal queued in an earlier frame", "memory"};
    for (uint64_t i = 0; i < n; i++) {
        const qt_t *e = &c[i]; double ms = now > e->t ? (now - e->t) / 1e6 : 0;
        unsigned long long q = (unsigned long long)e->q, f = (unsigned long long)e->f, x = (unsigned long long)e->x;
        switch (e->kind) {
        case QT_SUB: if (e->a == 1) VLOG("qtrace -%.2f ms: queue %llu submission %llu (frame %llu) taken; its first wait: event %p %s %u", ms, q, f, x, (const void *)e->w, qt_op(e->b), e->c);
                     else VLOG("qtrace -%.2f ms: queue %llu submission %llu (frame %llu) taken%s", ms, q, f, x, e->a == 2 ? "; its first wait: a sync" : e->a == 3 ? " (a queue-level wait for a fence)" : ""); break;
        case QT_PARK: if (!e->w) { VLOG("qtrace -%.2f ms: queue %llu submission %llu parked at a wait for fence %llu", ms, q, f, x); break; }
                      VLOG("qtrace -%.2f ms: queue %llu submission %llu parked %s at event %p %s %u: the replay sees %u (%s%llu), memory %u", ms, q, f, e->a & 1 ? "whole" : "after a cut",
                           (const void *)e->w, qt_op(e->a >> 1), e->b, e->c, x ? "a signal queued by submission " : "memory", x, e->d); break;
        case QT_PASS: VLOG("qtrace -%.2f ms: queue %llu submission %llu: its wait on event %p %s %u held at once: %u from %s (submission %llu), memory %u", ms, q, f, (const void *)e->w,
                           qt_op(e->a >> 4), e->b, e->c, src[e->a & 3], x, e->d); break;
        case QT_RELEASE: VLOG("qtrace -%.2f ms: queue %llu submission %llu goes on after %.2f ms (event %p %s %u: sees %u, memory %u)", ms, q, f, x / 1e3, (const void *)e->w, qt_op(e->a), e->b, e->c, e->d); break;
        case QT_GATE: VLOG("qtrace -%.2f ms: queue %llu submission %llu gated at event %p %s %u (memory %u)", ms, q, f, (const void *)e->w, qt_op(e->a), e->b, e->d); break;
        case QT_FORCE: VLOG("qtrace -%.2f ms: every park released with its waits passed (%s)", ms, e->a < QS_NWHY ? qs_why_name[e->a] : "?"); break;
        case QT_SIGNAL: VLOG("qtrace -%.2f ms: queue %llu submission %llu replays a signal of event %p (%s %u): the replay sees %u", ms, q, f, (const void *)e->w, e->a ? "ADD" : "WRITE", e->b, e->c); break;
        case QT_COMMIT: VLOG("qtrace -%.2f ms: queue %llu submission %llu %s: tick %llu; GPU done to tick %u, %u handed to the queue", ms, q, f, e->a ? "committed whole" : "cut: its part so far committed", x, e->b, e->c); break;
        case QT_PART: VLOG("qtrace -%.2f ms: submission %llu: part %u split for submission", ms, f, e->a); break;
        case QT_LAND: VLOG("qtrace -%.2f ms: completion: event %p %s %u written, now %u (GPU done past %llu)", ms, (const void *)e->w, e->a ? "ADD" : "WRITE", e->b, e->c, f); break;
        case QT_PRESENT: VLOG("qtrace -%.2f ms: present %llu", ms, x); break;
        case QT_CPU_WAIT: if (e->a) VLOG("qtrace -%.2f ms: a CPU thread blocks on fence %llu", ms, f); else VLOG("qtrace -%.2f ms: a CPU thread's fence wait ended", ms); break;
        case QT_SLOT: VLOG("qtrace -%.2f ms: pool table slot %u of binding %u now holds view %p instead of %p (written at %s)", ms, e->b, e->a, (const void *)e->w, (const void *)(uintptr_t)e->x,
                           e->q == 1 ? "a binding" : "a submission's start"); break;
        case QT_SUBMIT_ERR: VLOG("qtrace -%.2f ms: submission %llu: a submit returned %d", ms, f, (int)e->a); break;
        case QT_GATE_OPEN: VLOG("qtrace -%.2f ms: gate %llu (submission %llu) opened by %s after %.2f ms (the GPU idle before it %s%.2f ms; the driver's calls %.2f ms; its event holds %u)", ms, x, f,
                                q == 0 ? "its event" : q == 1 ? "a CPU wait" : "its time", e->a / 1e3, e->b == UINT32_MAX ? "not yet" : "", e->b == UINT32_MAX ? 0.0 : e->b / 1e3, e->c / 1e3, e->d); break;
        case QT_GATE_SUB: if (e->b) VLOG("qtrace -%.2f ms: submission %llu, which waits for gate %llu, handed to the queue (%d)", ms, f, x, (int)e->a);
                          else VLOG("qtrace -%.2f ms: a part that waits for gate %llu handed to the queue (%d)", ms, x, (int)e->a); break;
        default: break;
        }
    }
    free(c);
}
// A park, a release, a wait that held at once: what the replay sees and from where (a queued signal: by which submission; 0 = the word in memory)
static void qt_wait(int kind, const qs_sub *s, const volatile uint32_t *w, uint32_t mode, uint32_t value, uint32_t a) {
    qs_ev *e = qs_ev_find(&g_qs, w); uint64_t by = e && e->at > qs_done_cb(NULL) ? e->fence : 0;
    vka_qtrace(kind, s->serial, s->fence, kind == QT_RELEASE ? (wns() - s->t_park) / 1000 : by, kind == QT_RELEASE ? mode : a, value, qs_ev_value(&g_qs, w), *w, w);
}
// DM_VK_EVENT_LOG=n (restart): the first n parks and releases, with the wait, the value it saw and the submission replayed last (the producer, for a release)
static int g_evlog; static uint64_t g_last_serial, g_last_fence;
static void qs_note_cb(void *c, int what, const qs_sub *s) {
    (void)c;
    if (vka_qtrace_on()) {
        if (what == 0 && s->wkind == 1) qt_wait(QT_PARK, s, s->word, s->mode, s->value, (uint32_t)(!s->hi && !s->resumed) | s->mode << 1);
        else if (what == 0 && s->wkind == 2) vka_qtrace(QT_PARK, s->serial, s->fence, s->wfence, 0, 0, 0, 0, NULL);
        else if (what == 1 && s->wkind == 1) qt_wait(QT_RELEASE, s, s->word, s->mode, s->value, 0);
        else if (what == 2) vka_qtrace(QT_GATE, s->serial, s->fence, 0, s->gmode, s->gvalue, 0, s->gword ? *s->gword : 0, s->gword);
        else if (what == 3) qt_wait(QT_PASS, s, g_qs.pass_word, g_qs.pass_mode, g_qs.pass_value, (uint32_t)g_qs.pass_src | g_qs.pass_mode << 4);
        else if (what == 4) vka_qtrace(QT_FORCE, 0, 0, 0, (uint32_t)g_qs.force_why, 0, 0, 0, NULL);
    }
    if (what >= 3 || g_evlog <= 0) return;
    g_evlog--;
    char w[160];
    if (s->wkind == 1) snprintf(w, sizeof w, "event %p %s %u (the replay sees %u, memory %u)", (const void *)s->word, s->mode ? ">=" : "==", s->value, qs_ev_value(&g_qs, s->word), *s->word);
    else snprintf(w, sizeof w, "fence %llu", (unsigned long long)s->wfence);
    if (what == 2) { VLOG("GPU wait: queue %llu submission %llu gated at %s (the GPU waits for the CPU's signal; the replay goes on)", (unsigned long long)s->serial, (unsigned long long)s->fence, w); return; }
    if (!what) VLOG("GPU wait: queue %llu submission %llu parked %s at %s; last replayed: queue %llu submission %llu", (unsigned long long)s->serial, (unsigned long long)s->fence,
                    !s->hi && !s->resumed ? "whole" : "after a cut", w, (unsigned long long)g_last_serial, (unsigned long long)g_last_fence);
    else VLOG("GPU wait: queue %llu submission %llu goes on after %.2f ms (%s) after queue %llu submission %llu", (unsigned long long)s->serial, (unsigned long long)s->fence,
              (wns() - s->t_park) / 1e6, w, (unsigned long long)g_last_serial, (unsigned long long)g_last_fence);
}
static int g_npres; static uint64_t g_pres_serial;   // presents waiting behind their queue's park, and that queue
static void present_job(job_t *j) { vka_qtrace(QT_PRESENT, j->serial, 0, j->ticket, 0, 0, 0, 0, NULL); vka_present_fill(j->ticket, &j->t, j->period, j->has_crop ? j->crop : NULL); }
static void qs_job_cb(void *c, void *job) { (void)c; g_npres--; present_job(job); free(job); }
// A present belongs to its queue: it waits behind that queue's park, as the frame's work before it does, and passes the parks of queues it does not depend on. Until 2026-12-24 it
// released every park with its waits passed, so a queue waiting for work submitted after the present, or for the CPU, ran on data not written yet
static void qs_present(const job_t *j) {
    if (g_npres && g_pres_serial != j->serial) qs_force_all(&g_qs, QS_WHY_PRESENT);   // (tickets are filled in order: another queue's earlier present goes first)
    job_t *p = malloc(sizeof *p); qs_sub *s = calloc(1, sizeof *s);
    if (!p || !s) { free(p); free(s); qs_force_all(&g_qs, QS_WHY_PRESENT); job_t t = *j; present_job(&t); return; }
    *p = *j; s->serial = j->serial; s->frame = j->frame; s->job = p; g_npres++; g_pres_serial = j->serial;
    qs_submit(&g_qs, s);
}
static int g_cut;   // qs_gate_cb: the gate has to wait until the part before it is committed
static int qs_run_cb(void *c, qs_sub *s) {
    (void)c; int parked;
    vka_recording(s->fence);   // (the game's waits: vka_dev.c wait_done)
    do {
        vka_rp_queue_activate(s->serial); vka_rp_set_queue_origin(s->origin_ll);
        // (after a wait for the game's CPU also for the pools asked for since the submit: it may have passed an address of theirs before it went on)
        vka_place_wait(s->resumed || s->w0kind ? vka_place_seq() : s->place); vka_gp_sub_frame(s->frame); vka_exec_sub_frame(s->frame); vka_rp_sub_cont((s->resumed || s->hi > 0) && !s->cpu); s->cpu = 0; vka_rp_next_fence(s->fence); vka_rp_sub_begin();
        parked = g_cut; g_cut = 0; g_stg_cur = s->stg; g_stg_at = 0;
        if (parked && qs_wait_event(&g_qs, (volatile uint32_t *)s->word, s->mode, s->value)) parked = s->wkind = 0;   // asked again, with nothing recorded before it: gated now
        while (!parked && s->hi < s->nh) {
            parked = s->resumed ? vka_rp_resume(&s->cont, s->fence, &s->cont) : vka_rp_exec_pk(s->h[s->hi], s->fence, &s->cont);
            s->resumed = parked; s->hi += !parked;
        }
        g_stg_cur = NULL; if (!parked) { stg_free(s->stg); s->stg = NULL; }
        vka_rp_sub_commit_part(s->fence, !parked);
        qs_commit(&g_qs, s->fence, !parked); g_ctick[g_qs.commits % (VKA_NSLOT * 2)] = vka_rp_tick(); qs_done_cb(NULL);
        vka_qtrace(QT_COMMIT, s->serial, s->fence, vka_rp_tick(), !parked, (uint32_t)vka_tick_done(), (uint32_t)vka_tick_queued(), 0, NULL);
    } while (parked && g_cut);
    vka_recording(0);
    g_last_serial = s->serial; g_last_fence = s->fence;
    return parked;
}
// A wait for an event the CPU sets: the gate is made (vka_dev.c) and the replay's next submission waits for it. With a signal recorded in the same part, the CPU could wait
// for that signal first, and it would land only behind the gate (200 ms, the gate's time): the part is cut there and committed, and the gate made in front of the next one
static int g_gate_on;
static int qs_gate_cb(void *c, qs_sub *s, volatile uint32_t *w, uint32_t mode, uint32_t value) {
    (void)c; if (!g_gate_on) return 0;
    if (vka_gate_banned(w)) { qs_gate_ban(&g_qs, w); return 0; }
    if (vka_rp_signals()) { g_cut = 1; return 0; }
    if (t_worker) vka_present_settle();   // the presents filled so far on the queue before this gate (vka_present.c; not on a game thread: it may be the one to set the event)
    VkEvent ev = VK_NULL_HANDLE;
    uint64_t g = vka_gate_add(w, mode, value, s->fence, g_qs.park_ns, &ev);
    if (!g) return 0;
    vka_rp_gate(g, ev);
    return 1;
}
static int qs_on(void) {
    if (g_qs_on < 0) {
        const char *e = getenv("DM_VK_EVENT_WAIT"); g_qs_on = e ? atoi(e) != 0 : DM_GAME_EVENT_WAIT; int by_prof = !e;
        e = getenv("DM_VK_EVENT_PARK_MS"); double ms = e ? atof(e) : 200; if (!(ms >= 0)) ms = 200;
        g_qs.run = qs_run_cb; g_qs.job = qs_job_cb; g_qs.done = qs_done_cb; g_qs.now = qs_now_cb; g_qs.pending = qs_pending_cb; g_qs.timeout = qs_timeout_cb; g_qs.park_ns = (uint64_t)(ms * 1e6);
        e = getenv("DM_VK_EVENT_LOG"); g_evlog = e ? atoi(e) : 0; if (g_evlog > 0 || vka_qtrace_on()) g_qs.note = qs_note_cb;
        e = getenv("DM_VK_EVENT_GATE"); g_gate_on = !e || atoi(e); if (g_gate_on) g_qs.gate = qs_gate_cb;
        VLOGQ(sync, "GPU waits across NVN queues: %s%s", g_qs_on ? "a wait parks its queue until its producer is replayed (DM_VK_EVENT_WAIT=0: every wait passes)" : by_prof ? "every wait passes (profile event_wait off; DM_VK_EVENT_WAIT=1 honours them)" : "every wait passes (DM_VK_EVENT_WAIT=0)",
             !g_qs_on ? "" : g_gate_on ? "; a wait for an event the CPU sets is replayed at once and the GPU waits (DM_VK_EVENT_GATE=0: parked)" : "; waits for the CPU park too (DM_VK_EVENT_GATE=0)");
    }
    return g_qs_on;
}
// Waits asked by the replay (vka_exec.c); only the worker's own replays are parked, at its submissions (g_qs.cur)
volatile uint32_t *vka_event_word(volatile uint32_t *w);   // vka_exec.c
static volatile uint32_t *wait_word(volatile uint32_t *w) {
    volatile uint32_t *p = vka_event_word(w);
    if (!p) VRED_ONCE("event wait at %p has no backing, passed", (const void *)w);
    return p;
}
int vka_wait_pass(uint32_t op, const void *a, const uint8_t *rec) {
    if (!t_worker || !g_qs.cur) return 1;
    if (op == OP_WAIT_EVENT) {
        p_wait_event w; memcpy(&w, a, sizeof w);
        qs_sub *s = g_qs.cur;
        // Consume the first check's translation once, including a hole. Later waits can name a new mapping.
        if (s->w0kind == 1) { w.val = s->w0word; s->w0kind = 0; }
        else if (w.val) w.val = wait_word(w.val);
        if (!w.val) { s->expired = 0; return 1; }
        return qs_wait_event(&g_qs, w.val, w.mode, w.value);
    }
    return qs_wait_sync(&g_qs, rec);
}
void vka_event_replayed(volatile uint32_t *w, uint32_t mode, uint32_t v) {
    if (!t_worker || !g_qs.cur || !w) return;
    qs_event_replayed(&g_qs, w, mode, v);
    vka_qtrace(QT_SIGNAL, g_qs.cur->serial, g_qs.cur->fence, 0, mode, v, qs_ev_value(&g_qs, w), 0, w);
}
// A CPU thread blocks on fence until vka_worker_cpu_wait_end. The host's own waits for everything submitted (vka_wait_done: a pool's release) release the parks that hold
// that fence back, only once the worker is stuck: nothing left to replay, no parked wait that holds, for QS_STUCK_NS; then the producer is not coming while that thread waits
// (the GPU would not leave it waiting for work the game has not submitted yet). Released at once, as before 2026-11-10, it ran consumers before producers the worker was about to
// replay: Ocarina of Time's queues 1 and 5 hand each other events within a frame while its game thread already waits for queue 1's fence, and those frames lost their lighting
// (issue #98). The game's own waits (SyncWait, QueueFinish, an acquire's sync) release no park: they need their own submission only, and when that one is parked the
// console's thread waits for the event too (its park time still ends it)
enum { QS_STUCK_NS = 2000000 };
uint64_t vka_worker_cpu_blocked(void) { return atomic_load(&g_cpu_want); }   // the fence CPU threads block on (0: none)
// The same for the gates (vka_dev.c gate_poll_locked): a game's own sync wait (VKA_WAIT_SYNC) counts one fence back, so the gate on the submission it waits for stays shut
static _Atomic uint64_t g_cpu_want_gate;
uint64_t vka_worker_cpu_blocked_gate(void) { return atomic_load(&g_cpu_want_gate); }
// All entries are live blocking calls. One per sleeping thread, linked under
// g_mu. The worker and the gate thread read just the two published maxima.
typedef struct cpu_wait {
    struct cpu_wait *next;
    uint64_t fence, all, gate;
    pthread_t thread;
    void *site;
} cpu_wait;
static cpu_wait *g_waits;
static _Thread_local cpu_wait t_wait;
_Thread_local void *vka_cw_site;
void vka_worker_cpu_who(void **ra, uint64_t *fence, char name[16]) {
    *ra = NULL; *fence = 0; name[0] = 0;
    pthread_mutex_lock(&g_mu);
    for (cpu_wait *p = g_waits; p; p = p->next) if (p->gate == g_cpu_want_gate) {
        *ra = p->site; *fence = p->fence; pthread_getname_np(p->thread, name, 16); break;
    }
    pthread_mutex_unlock(&g_mu);
}
int vka_worker_cpu_wait(uint64_t fence, int how) {
    if (t_worker || g_qs_on <= 0) return 0;
    vka_qtrace(QT_CPU_WAIT, 0, fence, 0, 1, 0, 0, 0, NULL);
    t_wait = (cpu_wait){.fence = fence, .all = how == VKA_WAIT_ALL ? fence : 0, .gate = fence - (how == VKA_WAIT_SYNC),
                       .thread = pthread_self(), .site = vka_cw_site ? vka_cw_site : __builtin_return_address(0)};
    pthread_mutex_lock(&g_mu);
    t_wait.next = g_waits; g_waits = &t_wait;
    if (t_wait.all > g_cpu_want) g_cpu_want = t_wait.all;
    if (t_wait.gate > g_cpu_want_gate) g_cpu_want_gate = t_wait.gate;
    g_kick = 1; pthread_cond_broadcast(&g_cv); pthread_mutex_unlock(&g_mu);
    vka_gate_cpu_wait(fence);
    return 1;
}
void vka_worker_cpu_wait_end(int was) {
    if (!was) return;
    vka_qtrace(QT_CPU_WAIT, 0, 0, 0, 0, 0, 0, 0, NULL);
    pthread_mutex_lock(&g_mu);
    uint64_t all = 0, gate = 0;
    for (cpu_wait **pp = &g_waits; *pp;) {
        cpu_wait *p = *pp;
        if (p == &t_wait) { *pp = p->next; continue; }
        if (p->all > all) all = p->all;
        if (p->gate > gate) gate = p->gate;
        pp = &p->next;
    }
    g_cpu_want = all; g_cpu_want_gate = gate;
    pthread_mutex_unlock(&g_mu);
}
static void qs_step(int have) {   // the parked queues whose waits hold now; with nothing to replay, a CPU wait's release once stuck
    if (!qs_parked(&g_qs)) { g_stuck_t = 0; return; }
    int moved = qs_poll(&g_qs);
    uint64_t want = vka_worker_cpu_blocked();
    if (moved || have || !qs_parked(&g_qs) || !want || want < qs_park_min(&g_qs)) g_stuck_t = 0;
    else if (!g_stuck_t) g_stuck_t = wns();
    else if (wns() - g_stuck_t >= QS_STUCK_NS) { if (!qs_pending_cb(NULL)) qs_force_all(&g_qs, QS_WHY_CPU_WAIT); g_stuck_t = 0; }
}
static void qs_stats(uint64_t ticket) {
    static uint64_t p0, w0, r0, f0[QS_NWHY], g0, gw0, gc0, gt0, gn0, gi0, pq0, po0, pm0;
    uint64_t gw, gc, gt, gn, gi; vka_gate_stats(&gw, &gc, &gt, &gn, &gi);
    uint64_t df[QS_NWHY], any = g_qs.n_park - p0 + g_qs.n_gate - g0;
    for (int i = 0; i < QS_NWHY; i++) { df[i] = g_qs.n_force[i] - f0[i]; any += df[i]; }
    if (any) {
        char b[300]; int n = 0;
        for (int i = 0; i < QS_NWHY; i++) if (df[i]) n += snprintf(b + n, sizeof b - (size_t)n, ", %s %llu", qs_why_name[i], (unsigned long long)df[i]);
        VLOGQ(sync, "GPU waits up to present %llu: %llu parked (%llu whole, before any of the submission), %llu went on after their producer; released early by%s; %llu held when first asked "
             "(%llu by a signal queued this frame, %llu by one queued in an earlier frame, %llu by memory); event words in flight at most %u",
             (unsigned long long)ticket, (unsigned long long)(g_qs.n_park - p0), (unsigned long long)(g_qs.n_whole - w0), (unsigned long long)(g_qs.n_release - r0),
             n ? b : " nothing", (unsigned long long)(g_qs.n_pass_queued - pq0 + g_qs.n_pass_old - po0 + g_qs.n_pass_mem - pm0), (unsigned long long)(g_qs.n_pass_queued - pq0),
             (unsigned long long)(g_qs.n_pass_old - po0), (unsigned long long)(g_qs.n_pass_mem - pm0), g_qs.evpeak);
        { static uint64_t sw0, sc0; uint64_t sw, sc; vka_tex_slot_counts(&sw, &sc);
          VLOGQ(pool, "texture pool table up to present %llu: %llu slots written, %llu of them changed the view a slot held (each a write under parts that may read it)", (unsigned long long)ticket,
               (unsigned long long)(sw - sw0), (unsigned long long)(sc - sc0)); sw0 = sw; sc0 = sc; }
        if (g_qs.n_gate - g0) VLOGQ(sync, "GPU waits for the CPU up to present %llu: %llu gated (the replay went on; a gate stood %.2f ms from its recording to its opening, %.2f ms of that with the GPU done with the work before it); opened by their event %llu, by a CPU wait %llu, by their time %llu",
                                   (unsigned long long)ticket, (unsigned long long)(g_qs.n_gate - g0), (gw - gw0 + gc - gc0 + gt - gt0) ? (gn - gn0) / 1e6 / (double)(gw - gw0 + gc - gc0 + gt - gt0) : 0.0,
                                   (gw - gw0 + gc - gc0 + gt - gt0) ? (gi - gi0) / 1e6 / (double)(gw - gw0 + gc - gc0 + gt - gt0) : 0.0,
                                   (unsigned long long)(gw - gw0), (unsigned long long)(gc - gc0), (unsigned long long)(gt - gt0));
    }
    g0 = g_qs.n_gate; gw0 = gw; gc0 = gc; gt0 = gt; gn0 = gn; gi0 = gi;
    p0 = g_qs.n_park; w0 = g_qs.n_whole; r0 = g_qs.n_release; memcpy(f0, g_qs.n_force, sizeof f0);
    pq0 = g_qs.n_pass_queued; po0 = g_qs.n_pass_old; pm0 = g_qs.n_pass_mem;
}
static inline qs_sub *queued_submission(const job_t *j) {
    qs_sub *q = calloc(1, sizeof *q);
    q->serial = j->serial; q->fence = j->fence; q->place = j->place; q->frame = j->frame; q->origin_ll = j->origin_ll; q->h = j->h; q->nh = j->nh; q->ws = j->ws; q->nws = j->nws; q->stg = j->stg;
    q->w0kind = j->w0kind; q->w0word = j->w0word; q->w0mode = j->w0mode; q->w0value = j->w0value; q->w0fence = j->w0fence;
    if (q->w0kind == 1) q->w0resolve = wait_word;
    return q;
}
static void *worker_main(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk-replay"); vka_fp_host("vk-replay");
    t_worker = 1; int qon = qs_on();
    for (;;) {
        uint64_t t0 = wns();
        pthread_mutex_lock(&g_mu);
        int have = 0; job_t j = {0};
        for (;;) {
            if (g_qout != g_qin) { j = g_q[g_qout % NJOB]; have = 1; break; }
            int parked = qon && qs_parked(&g_qs);
            if (!parked) { pthread_cond_wait(&g_cv, &g_mu); continue; }
            if (g_kick) break;
            // Parked with nothing to replay: a word may change through a plain store to mapped pool memory, and the park time runs: looked at every millisecond
            struct timespec dl = dm_wait_deadline(1000000);
            dm_cond_wait_until(&g_cv, &g_mu, &dl);
            break;
        }
        g_kick = 0;
        pthread_mutex_unlock(&g_mu);
        uint64_t t1 = wns(), c1 = have && j.kind == J_SUB ? thread_cpu_ns() : 0; g_idle_ns += t1 - t0;
        if (qon) qs_step(have);
        if (!have) continue;
        aff_check();
        if (j.kind == J_SUB) atomic_store(&vka_taken_fence, j.fence);
        if (j.kind == J_SUB && qon) {
            qs_sub *q = queued_submission(&j);
            vka_qtrace(QT_SUB, j.serial, j.fence, j.frame, (uint32_t)j.w0kind, j.w0mode, j.w0value, 0, j.w0word);
            qs_submit(&g_qs, q); qs_poll(&g_qs);
        } else if (j.kind == J_SUB) {
            vka_recording(j.fence);
            vka_rp_queue_activate(j.serial); vka_rp_set_queue_origin(j.origin_ll);
            vka_place_wait(j.place); vka_gp_sub_frame(j.frame); vka_exec_sub_frame(j.frame); vka_rp_next_fence(j.fence); vka_rp_sub_begin();
            g_stg_cur = j.stg; g_stg_at = 0;
            for (int i = 0; i < j.nh; i++) vka_rp_exec(j.h[i], j.fence);
            g_stg_cur = NULL; stg_free(j.stg);
            vka_rp_sub_commit(j.fence); vka_recording(0);
            free(j.h); free(j.ws);
        } else if (j.kind == J_WAIT) {
            if (qon) { qs_sub *q = calloc(1, sizeof *q); q->serial = j.serial; q->wait_fence = j.fence; q->frame = j.frame; vka_qtrace(QT_SUB, j.serial, 0, j.frame, 3, 0, 0, 0, NULL); qs_submit(&g_qs, q); }
        } else if (j.kind == J_PRESENT) {
            // Presented after every submission of its queue before it was handed to the queue (vka_present_fill waits for the last tick)
            if (qon) { j.frame = vka_frame(); qs_present(&j); } else present_job(&j);
        } else if (j.kind == J_FORGET) {
            if (qon) qs_force_all(&g_qs, QS_WHY_FORGET);
            vka_rp_queue_forget(j.serial);
        } else if (j.kind == J_PROG_FORGET) {   // the address of the program's copy (job_t.serial); a park still open is released first, as for a queue finalized
            if (qon) qs_force_all(&g_qs, QS_WHY_PROG);
            vka_rp_prog_forget((const prog_t *)(uintptr_t)j.serial);
        }
        uint64_t t2 = wns(); g_busy_ns += t2 - t1; if (j.kind == J_SUB) { g_sub_ns += t2 - t1; atomic_fetch_add_explicit(&g_sub_all, t2 - t1, memory_order_relaxed); atomic_fetch_add_explicit(&g_sub_cpu_all, thread_cpu_ns() - c1, memory_order_relaxed); kernel_note(); }
        if (j.kind == J_PRESENT && j.ticket % 300 == 0) {
            VLOGQ(perf, "replay worker up to present %llu: busy %.1f ms a frame (submissions %.1f), idle %.1f; the game waited %.1f ms a frame for the worker",
                 (unsigned long long)j.ticket, g_busy_ns / 300e6, g_sub_ns / 300e6, g_idle_ns / 300e6, g_room_ns / 300e6);
            g_busy_ns = g_idle_ns = g_room_ns = g_sub_ns = 0;
            if (qon) qs_stats(j.ticket); }
        pthread_mutex_lock(&g_mu);
        g_qout++; if (j.kind == J_PRESENT) g_pres_out++;
        retired *gone = NULL;
        for (retired **pp = &g_retired; *pp;) { retired *r = *pp; if (r->after <= g_qout) { *pp = r->next; r->next = gone; gone = r; } else pp = &r->next; }
        pthread_cond_broadcast(&g_cv);
        pthread_mutex_unlock(&g_mu);
        while (gone) { retired *n = gone->next; free(gone->keys); free(gone); gone = n; }
    }
    return NULL;
}
void mtl_prog_retire(void *keys) {
    if (!keys) return;
    retired *r = malloc(sizeof *r);
    pthread_mutex_lock(&g_mu);
    int now = g_qout == g_qin;   // nothing queued (or no worker, DM_VK_WORKER=0: replayed inline on the submitting thread): no job can still read it
    if (!now && r) { r->keys = keys; r->after = g_qin; r->next = g_retired; g_retired = r; }
    pthread_mutex_unlock(&g_mu);
    if (now) { free(keys); free(r); }
    // ponytail: with no memory for the 24-byte entry the table is leaked, not freed under a reader
}
static int up(void) {
    if (!vka_worker_on()) return 0;
    if (g_up) return g_up > 0;
    pthread_t th;
    if (vka_compiler_thread(&th, worker_main, NULL)) { VRED("cannot start the replay worker: submissions are replayed inline"); g_up = -1; g_on = 0; return 0; }
    pthread_detach(th); g_up = 1;
    VLOGQ(vk, "replay worker: submissions and presents are replayed on their own thread, at most %d frame%s behind the game (DM_VK_WORKER=0: inline)", g_frames, g_frames == 1 ? "" : "s");
    return 1;
}
static void push(const job_t *j) {
    uint64_t t0 = wns();
    pthread_mutex_lock(&g_mu);
    while (g_qin - g_qout >= NJOB || (j->kind == J_PRESENT && g_pres_in - g_pres_out >= (uint64_t)g_frames)) pthread_cond_wait(&g_cv, &g_mu);
    { uint64_t w = wns() - t0; g_room_ns += w; atomic_fetch_add_explicit(&g_room_all, w, memory_order_relaxed); }
    g_q[g_qin % NJOB] = *j; g_qin++; if (j->kind == J_PRESENT) g_pres_in++;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
}

// Syncs fenced inside the submission's command lists (OP_FENCE_SYNC), given the submission's fence now: the lists are walked as exec walks them (jumps, calls). On the
// way, each WAIT_SYNC record's sync as it stands at that point (a fence earlier in the same submission included): what the replay's wait looks at (vka_qsched.h qs_wait_sync)
static void fence_syncs(const uint8_t *p, uint64_t fence, int depth, job_t *j, int *cap, const int *sq) {   // sq: the queue's copy strides (stg_queue), -1: uploads are not looked at
    for (;;) {
        op_hdr h; memcpy(&h, p, sizeof h);
        const void *a = p + 8;
        if (h.op == OP_END) return;
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); continue; }
        if (h.op == OP_CALL) { uint64_t t; memcpy(&t, a, 8); if (depth < 16) fence_syncs((const uint8_t *)(uintptr_t)t, fence, depth + 1, j, cap, sq); }
        if (h.op == OP_FENCE_SYNC) { sync_t *s; memcpy(&s, a, 8); s->fence = fence; s->fenced = 1; }
        if (h.op == OP_WAIT_SYNC && j) {
            const sync_t *s; memcpy(&s, a, 8);
            if (j->nws == *cap) { *cap = *cap ? 2 * *cap : 8; j->ws = realloc(j->ws, (size_t)*cap * sizeof *j->ws); }
            j->ws[j->nws++] = (qs_wsnap){p, s && s->fenced ? s->fence : 0};
            if (!j->w0done) { j->w0done = 1; j->w0kind = 2; j->w0fence = j->ws[j->nws - 1].fence; }
        }
        // Keep the recorded address here. MapVirtual may change the backing before qs_run_one first tests it.
        if (h.op == OP_WAIT_EVENT && j && !j->w0done) { p_wait_event w; memcpy(&w, a, sizeof w); j->w0done = 1; if (w.val) { j->w0kind = 1; j->w0word = w.val; j->w0mode = w.mode; j->w0value = w.value; } }
        if (h.op == OP_WAIT_EVENT && j) j->waited = 1;
        if (h.op == OP_AS_BUILD) vka_as_note(a, fence);   // (vka_accel.c)
        if (h.op == OP_COPY_STRIDE && *sq >= 0) { const p_copy_stride *cs = a; if (cs->image) g_stg_q[*sq].img = cs->stride; else g_stg_q[*sq].row = cs->stride; }
        if (h.op == OP_COPY_B2T && *sq >= 0 && j) stg_copy(j, a, g_stg_q[*sq].row, g_stg_q[*sq].img);
        if (h.op == OP_SIGNAL_EVENT && j) j->w0done = 1;   // a wait after a signal of its own: another queue may wait for that signal, so it is cut at the wait instead
        if (h.size < 8) return;
        p += h.size;
    }
}

// ---------- The mtl_* calls of the host's submit (hle_nvn.c nvnQueueSubmitCommands) and present ----------
// Replayed inline (DM_VK_WORKER=0, or no worker thread), on the game's thread: with the host's FPCR (vka_fpenv.h) for the recording and what the driver compiles
// meanwhile, and the game's put back before the call returns to it
void mtl_queue_activate(uint64_t serial) { if (up()) g_pend_serial = serial; else { uint64_t f = vka_fp_host(NULL); vka_rp_queue_activate(serial); vka_fp_back(f); } }
void mtl_set_queue_origin_lower_left(int on) { if (up()) g_pend_origin = on != 0; else vka_rp_set_queue_origin(on); }
void mtl_queue_forget(uint64_t serial) { if (up()) { job_t j = {J_FORGET}; j.serial = serial; push(&j); } else { uint64_t f = vka_fp_host(NULL); vka_rp_queue_forget(serial); vka_fp_back(f); } }
void mtl_prog_forget(const prog_t *p) { if (up()) { job_t j = {J_PROG_FORGET}; j.serial = (uint64_t)(uintptr_t)p; push(&j); } else { uint64_t f = vka_fp_host(NULL); vka_rp_prog_forget(p); vka_fp_back(f); } }
void mtl_sub_begin(void) {
    if (!up()) { uint64_t f = vka_fp_host(NULL); vka_fence_inline(1); vka_place_wait(vka_place_seq()); vka_rp_sub_begin(); vka_fp_back(f); return; }
    g_in_sub = 1; g_cur.nh = 0;
}
void mtl_exec(const uint8_t *handle) {
    if (!g_in_sub) { uint64_t f = vka_fp_host(NULL); vka_rp_exec(handle, 0); vka_fp_back(f); return; }
    if (!handle) return;
    if (g_cur.nh == g_cur_cap) { g_cur_cap = g_cur_cap ? 2 * g_cur_cap : 64; g_cur.h = realloc(g_cur.h, (size_t)g_cur_cap * sizeof *g_cur.h); }
    g_cur.h[g_cur.nh++] = handle;
}
uint64_t mtl_sub_commit(void) {
    if (!g_in_sub) { uint64_t f = vka_fp_host(NULL); vka_fence_inline(0); uint64_t r = vka_rp_sub_commit(0); vka_fp_back(f); return r; }
    g_in_sub = 0;
    job_t j = {J_SUB}; j.serial = g_pend_serial; j.origin_ll = g_pend_origin; j.nh = g_cur.nh;
    j.h = malloc((size_t)(j.nh ? j.nh : 1) * sizeof *j.h); if (j.nh) memcpy(j.h, g_cur.h, (size_t)j.nh * sizeof *j.h);
    j.fence = vka_fence_next(); j.frame = vka_frame(); j.place = vka_place_seq();
    int cap = 0, sq = stg_mode() ? stg_queue(j.serial) : -1; for (int i = 0; i < j.nh; i++) fence_syncs(j.h[i], j.fence, 0, &j, &cap, &sq);
    push(&j);
    return j.fence;
}
// nvnQueueWaitSync on a fenced sync (hle_nvn.c): the queue's later work waits for that fence's submission
void mtl_queue_wait_fence(uint64_t serial, uint64_t fence) {
    if (!fence || !up()) return;   // inline: in submission order, which already has the fence's submission before it
    job_t j = {J_WAIT}; j.serial = serial; j.fence = fence; j.frame = vka_frame(); push(&j);
}
// nvnEventSignal wrote an event word on the CPU: a queue parked on it looks again
// (a gate on the word opens now, from this thread)
void mtl_event_cpu_signal(void) { if (g_up <= 0) return; vka_gate_poll(); pthread_mutex_lock(&g_mu); g_kick = 1; pthread_cond_broadcast(&g_cv); pthread_mutex_unlock(&g_mu); }
static uint64_t g_present_serial;   // (the presenting thread)
void mtl_present_queue(uint64_t serial) { g_present_serial = serial; }
uint64_t mtl_present(const tex_t *t, double period_s, const int crop[4]) {
    if (!up()) { uint64_t f = vka_fp_host(NULL), r = vka_present_inline(t, period_s, crop); vka_fp_back(f); return r; }
    job_t j = {J_PRESENT}; j.serial = g_present_serial; j.ticket = vka_present_reserve(); j.t = *t; j.period = period_s; j.has_crop = crop != NULL; if (crop) memcpy(j.crop, crop, sizeof j.crop);
    push(&j);
    return j.ticket;
}
#endif
