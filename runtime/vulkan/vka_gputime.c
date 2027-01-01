// Replay, one part: how long the GPU worked, and what a submission that hangs was doing
#if defined(__ANDROID__)
#include "vka_exec_parts.h"

// ---------- GPU time ----------
// A timestamp at the top and the bottom of each part of a submission (chunk: a submission goes to the queue in up to NCHUNK + 1 parts, two queries per part in the slot's
// range); once the slot's fence is done the parts' busy times go to the frame the submission was recorded in, which hle_nvn.c reads 8 frames later (mtl_gpu_ms: the
// [longframe] lines, the frame statistics). The queue runs one part after another, so the sum is the frame's GPU busy time. Busy is counted per part: with one pair for the
// whole submission (before 2026-11-03) the GPU's idle time between parts, while the replay thread was still recording the next one (a pipeline compiled, a texture
// deswizzled, the encoder held up), counted as GPU time, and frames stalled on the CPU looked GPU-bound in the [longframe] lines (200-980 ms "GPU" spikes with no new
// pipeline). The span (first part's top to the last part's bottom) is kept beside it: span minus busy is the time the GPU waited for the recording (vka_gpu_span_ms).
// Without timestamps on the queue the frame reads -1 (no GPU time) instead of 0
struct qf_state qf;
VkQueryPool g_qp;
int g_ts_ok = -1;
double g_ts_ns;   // nanoseconds per tick
enum { GRING = 64 };
static struct { _Atomic uint64_t frame, ns, t0, t1, span; _Atomic int pending; } g_gpu[GRING];
uint64_t g_slot_frame[NSLOT];
uint8_t g_slot_ts[NSLOT];
uint32_t g_slot_parts[NSLOT];
uint32_t g_part_seen;
uint32_t g_part_draws[NSLOT][33];   // g_part_draws: draws recorded in each part of a slot's submission (vka_hangparts.h)
uint64_t g_slot_started[NSLOT];   // recording start of the slot's successfully submitted work, on the same clock as g_cal_post
int ts_init(void) {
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
// ---------- The times a game reads ----------
// ponytail: one share for every game while its dynamic resolution is held (hle_oe.c dm_auto_hold), and never more than HOLD_MS, so a slow frame of an area load does not count either (30 %
// without a limit let frames above 53 ms through: Ocarina of Time dropped to 569x320 while running through Hyrule Field)
enum { HOLD_PCT = 10, HOLD_MS = 4 };
int vka_scene_plain(void);
__attribute__((weak)) int dm_auto_hold(void) { return 0; }   // hle_oe.c; the weak default is for the replay tools
// What a report shows of its real time t: all of it, or, while the game's dynamic resolution is held (or with DM_VK_TS_PCT), only a share of what passed since the first report of its
// game frame, however many submissions and commits the frame has: one cut at a GPU wait lands its first and last report with different commits, each with a real completion time, and
// inside a commit alone nothing is left to shorten. The time left out is taken from the frame's start, not its end: a game that picks its steps per frame by when the GPU was done
// (against its own clock) has to see the real end, or it runs in slow motion (Mario Kart World: 60 % at 36 fps). The end is not known yet at the first report, so the frame
// before stands in for it, and what one frame's end is off by (how much it differs from the frame before) evens out over the frames. Times never run backwards.
// ponytail: a game that compares one frame's end with the clock can find it a little ahead. A frame over a second starts again, so the clock goes on in a load
enum { HOLD_LEAD_MS = 100 };   // the most a start moves: after a load the next frame's would lie far ahead
uint64_t report_ns(uint32_t frame, uint64_t t) {
    static struct { uint64_t t, lead, span; uint32_t frame; } first[8]; static _Atomic uint64_t latest; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    int pct = VKA_ENV("DM_VK_TS_PCT", 100), held = pct == 100 ? dm_auto_hold() : 0; uint64_t most = UINT64_MAX;
    if (held == 3 || (held && !vka_scene_plain())) { pct = HOLD_PCT; most = HOLD_MS * 1000000ull; }
    unsigned k = frame % 8, p = (frame - 1) % 8;
    if (pct < 0 || pct >= 100) {
        uint64_t l = latest; if (l + 1000000000ull < t) return t;   // (not held lately)
        pthread_mutex_lock(&mu); int began = first[k].frame == frame && first[k].t; pthread_mutex_unlock(&mu);
        if (!began) return l > t && l - t <= (HOLD_LEAD_MS + HOLD_MS) * 1000000ull ? l : t;
        pct = HOLD_PCT; most = HOLD_MS * 1000000ull;   // let go inside a frame, whose start was shown late: it ends as it began
    }
    pthread_mutex_lock(&mu);
    if (first[k].frame != frame || !first[k].t || t > first[k].t + 1000000000ull) {
        uint64_t s = first[p].frame == frame - 1 ? first[p].span : 0, shown = s * (uint64_t)pct / 100, lead = s - (shown < most ? shown : most);
        first[k].frame = frame; first[k].t = t; first[k].span = 0; first[k].lead = lead < HOLD_LEAD_MS * 1000000ull ? lead : HOLD_LEAD_MS * 1000000ull;
        if (latest > t + first[k].lead && latest - t <= HOLD_LEAD_MS * 1000000ull) first[k].lead = latest - t;   // (never before what a frame before showed)
    }
    uint64_t t0 = first[k].t, start = t0 + first[k].lead, d = t > t0 ? t - t0 : 0; if (d > first[k].span) first[k].span = d;
    uint64_t share = d * (uint64_t)pct / 100, at = start + (share < most ? share : most);
    if (at > latest || latest - at > 1000000000ull) latest = at;
    pthread_mutex_unlock(&mu);
    return at;
}

int crash_requested(void) { return VKA_ENV("DM_VK_CRASH_TRACE", 0); }

// DM_VK_TSCAL=n (diagnostic, live): for the next n submissions, the host's times for each part beside the GPU's own. A submission's GPU time is known in GPU ticks
// only; the time the game reads as a frame's GPU end is the host's, taken when the completion thread runs the submission's effects (post_run). One line gives, on
// the host clock from the first part's submit, when each part was handed to the queue and when the completion was processed, and on the GPU's clock from the first
// part's begin, when the GPU began each part and how long it ran. The host span less the GPU span is time that is not GPU time: the wait between the first submit
// and the GPU beginning it plus the wait between the GPU's end and the completion being processed (for a small submission on an idle GPU, the path's fixed
// latency). With calibrated timestamps (V.cal_ts) the two are told apart: the GPU's begin and end are put on the host clock
static _Atomic uint64_t g_cal_sub[NSLOT][NCHUNK + 1];
uint8_t g_cal_on[NSLOT];
uint32_t g_cal_draws[NSLOT];
uint64_t g_cal_sig[NSLOT];
_Atomic int g_tscal;
uint64_t vka_tls_ret(uint64_t v);   // vka_dev.c: when the signal thread's wait for that value's fence returned (0: not known, or the GPU signals the timeline)
// When the host could first read each of a submission's timestamps (the GPU wrote it: a part's begin or end), found by a thread that asks every 0.1 ms without
// waiting while the log is on. That puts the GPU's begin and end of each part on the host clock, to 0.1 ms, on a device without calibrated timestamps: it says
// on which side the time that is not GPU time lies. g_cal_arm: the slot is being watched; g_cal_prev: the values the slot's queries held after its previous use,
// which stay readable until the GPU runs this use's reset
_Atomic uint8_t g_cal_arm[NSLOT];
_Atomic uint64_t g_cal_seenq[NSLOT][2 * (NCHUNK + 1)];
uint64_t g_cal_prev[NSLOT][2 * (NCHUNK + 1)];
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
int tscal(void) {
    static int last, thr; int v = VKA_ENV("DM_VK_TSCAL", 0);
    if (v != last) { last = v; atomic_store(&g_tscal, v); if (v > 0 && !thr) { pthread_t th; thr = 1; if (!pthread_create(&th, NULL, cal_poll_main, NULL)) pthread_detach(th); } }
    return atomic_load(&g_tscal) > 0;
}
void cal_submit(uint32_t q) {   // a part goes to the queue: q is its bottom timestamp's query (the slot's range, two a part)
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
static vktk g_tk;
static int g_tk_done;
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
void gpu_tag_begin(uint64_t f) {
    unsigned k = f % GRING;
    if (atomic_load(&g_gpu[k].frame) != f) { atomic_store(&g_gpu[k].frame, f); atomic_store(&g_gpu[k].ns, 0); atomic_store(&g_gpu[k].pending, 0); atomic_store(&g_gpu[k].t0, UINT64_MAX); atomic_store(&g_gpu[k].t1, 0); atomic_store(&g_gpu[k].span, 0); }
    atomic_fetch_add(&g_gpu[k].pending, 1);
}
void gpu_slot_done(unsigned slot) {   // the slot's fence is done: its two timestamps are there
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
// After a hang that did not lose the device: for each submission still in flight, which of its parts the GPU started and finished (the parts' timestamp queries with
// their availability), and the draws each held. The part named is where the GPU is stuck; vkGetQueryPoolResults on a lost device is not called (Turnip faulted in other
// calls on one), so this runs for the no-progress hang only. Read without a lock: the replay thread may still be recording (a diagnostic)
void vka_exec_hang_parts(void) {
    if (g_ts_ok != 1) { VLOG("GPU hang: no part timestamps on this queue, so the stuck part cannot be named"); return; }
    for (unsigned k = 0; k < NSLOT; k++) {
        if (!g_slot_ts[k]) continue;
        unsigned prior = 0;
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
                // Until this submission's reset runs, the previous slot use can still have available timestamps.
                if (r[1] && r[0] && r[0] == g_cal_prev[k][2 * i + e]) prior++;
                if (r[1]) { if (e) in.bottom[i] = 1; else in.top[i] = 1; }
            }
            in.draws[i] = g_part_draws[k][i];
        }
        char b[220];
        if (prior) snprintf(b, sizeof b, "progress uncertain, timestamp matches with the previous use of this slot = %u", prior);
        else vkhp_describe(&in, b, sizeof b);
        VRED("GPU hang: slot %u (frame %llu, fence %llu): %s", k, (unsigned long long)g_slot_frame[k], (unsigned long long)g_slot[k].fence, b);
    }
}
struct hrec_state g_hrec[NHREC];
// A signal can interrupt replay or the driver itself. Only inspect published values,
// never touch a live command buffer, stdio, or a driver entry point in this callback.
static _Atomic unsigned g_wait_mode;
static _Atomic uint64_t g_last_visibility;
// Publish a complete per-fence record for the hang reporter on another thread.
// Low three bits are paths, the next sixteen are a saturating count. A wait may split a fence.
static _Atomic uint64_t g_visibility[NHREC];
void record_visibility(uint64_t fence, uint64_t queries, unsigned paths) {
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
    // The worker may be waiting to reuse a submitted slot. A split can also still be on the encoder thread.
    if (g_slot_ts[k] && !g_slot_started[k]) VRED("GPU hang: recording slot %u (frame %llu), splits recorded %u, parts seen finished %u",
                                                 k, (unsigned long long)g_slot_frame[k], g_slot_parts[k] - 1, g_part_seen);
    vka_qtrace_dump();   // the scheduler's and the submissions' last events (vka_worker.c, DM_VK_QS_TRACE)
    void vka_crumbs_dump(void); vka_crumbs_dump();   // how far the GPU got (DM_VK_CRUMBS)
}
#endif
