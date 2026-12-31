// Replay, one part: the game's counters (transform feedback, occlusion, statistics) and draws that depend on them
#if defined(__ANDROID__)
#include "vka_exec_parts.h"
#include "vka_auto.h"

// ---------- Transform feedback counters (NVN_COUNTER_TYPE_PRIMITIVES_GENERATED and TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN) ----------
// Cumulative like samples passed. Each captured draw leaves its vertex counts from before and after it (vka_tf_count), which post_run adds in submission order.
// Counting starts with the game's first reset or report of either. Primitives of draws outside transform feedback are not counted as generated: a game compares the
// two to see whether its buffers were large enough
int g_tfc_on;
static uint64_t g_tfc[2];
static pthread_mutex_t g_tfc_mu = PTHREAD_MUTEX_INITIALIZER;   // generated, written
int vka_tf_counting(void) { return g_tfc_on; }
void vka_tf_counted(const uint32_t *words, uint32_t primitive, uint32_t generated) { post((pop){8, primitive, generated, 0, (uint64_t)(uintptr_t)words}); }
void tfc_done(const pop *o) {   // mode 0: a reset of o->type
    pthread_mutex_lock(&g_tfc_mu);
    if (!o->mode) g_tfc[o->type == NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN] = 0;
    else {
        const uint32_t *w = (const uint32_t *)(uintptr_t)o->addr; uint32_t written = (w[8] - w[0]) / o->mode;
        g_tfc[0] += o->v == UINT32_MAX ? written : o->v; g_tfc[1] += written;
    }
    pthread_mutex_unlock(&g_tfc_mu);
}
uint64_t tfc_read(uint64_t t) {
    pthread_mutex_lock(&g_tfc_mu); uint64_t v = tfc_type(t) ? g_tfc[t == NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN] : 0; pthread_mutex_unlock(&g_tfc_mu);
    return v;
}

// ---------- Occlusion queries (NVN_COUNTER_TYPE_SAMPLES_PASSED) ----------
// NVN's samples-passed counter is cumulative: ResetCounter(SAMPLES_PASSED) zeroes it, every draw after it adds the samples that pass the depth and stencil tests, and
// ReportCounter(SAMPLES_PASSED) writes the count at that point ({count, ticks}) once the GPU gets there; two reports with no reset between keep counting (the second holds the
// first's samples too). Clears add nothing. On Vulkan a query cannot outlive its render pass, so after a reset the
// first draw of a pass begins an occlusion query (PRECISE when the device has occlusionQueryPrecise, which vka_dev.c enables with its other features), recorded through the
// encoder in order with the draws; it ends at the pass end (vka_rp_end), before a clear inside the pass, at a report and at a reset. The queries since the last report (or
// reset) are the next report's segment, handed to the completion thread with that report's fence: post_run adds their results to the running count (from 0 after a reset),
// writes it into guest memory with the completion time, and gives the queries back to the ring (vkResetQueryPool: hostQueryReset, a Vulkan 1.2 feature vka_dev.c enables).
// Nothing waits for the GPU: a result not available after its fence counts 1 sample, and so does a draw made while counting that got no query (the ring was full) or that
// the replay skipped (no pipeline, no shader, DrawTexture, a GPU hang): what is not known reads as visible. A draw skipped by a render condition counts nothing, as on the
// GPU. The queries are a ring of OQ_N by sequence number: the replay thread takes them in order and the completion thread gives them back in the same order. One count serves
// every queue. Until 2026-11-08 every samples-passed report wrote a constant 1; DM_VK_OCCLUSION=0 (read once, at the first samples-passed reset or report)
// still does. The GPU's counter runs from the queue's creation, so a game that never resets it reads the end report less the begin report: with no reset before it, the first
// report starts the count and writes 0 (it wrote the constant 1 until 2026-12-24, as did every later one: each difference read 0 and hid what was visible). After Swap2-Native's design and code (vka_oq_*, compile-checked there only; see the file header).
// Costs: a query pool of OQ_N (a few hundred KB of driver memory), 16 more bytes per posted report, one vkGetQueryPoolResults per counted report on the completion thread.
// The replay statistics (DM_VK_STATS) print "occlusion queries per frame: ..."
// A failed query may leave its output undefined. Publish device loss before any
// later report, slot reuse or calibration poll can start another driver query.
VkResult replay_query(PFN_vkGetQueryPoolResults get, VkQueryPool pool, uint32_t first, uint32_t count,
                             size_t size, void *out, VkDeviceSize stride, VkQueryResultFlags flags) {
    if (vka_hung()) return VK_ERROR_DEVICE_LOST;
    VkResult r = get(V.dev, pool, first, count, size, out, stride, flags);
    if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("a replay query read");
    return r;
}
static struct { VkQueryPool pool; int precise; PFN_vkResetQueryPool hreset; PFN_vkGetQueryPoolResults get; } OQ;
static int g_oq = -1;                           // 1 counted; 0 the constant 1 (DM_VK_OCCLUSION=0, no device, no host query reset or no pool); -1 not decided yet
int g_oq_count, g_oq_fresh, g_oq_open;   // a samples-passed reset or a first report came (draws count); a reset since the last report (its count starts from 0); a query is active in the open pass
uint32_t g_oq_lost;                      // draws of the segment that count 1 sample each (no query, or skipped by the replay)
uint64_t g_oq_head, g_oq_seg0;           // the next query's sequence number; the segment's first
static _Atomic uint64_t g_oq_ready;             // queries below it are reset and may begin (the completion thread moves it on)
static uint64_t g_oq_acc;
static pthread_mutex_t g_oq_mu = PTHREAD_MUTEX_INITIALIZER;   // the running count (post_run; vka_fence_cpu may run a submission's effects on another thread)
uint64_t g_oqs_reset, g_oqs_rep, g_oqs_const, g_oqs_q, g_oqs_full, g_oqs_skip, g_oqs_fly;
static _Atomic uint64_t g_oqs_unav, g_oqs_zero;   // statistics (oq_stats)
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
void oq_reset(void) {   // OP_RESET_COUNTER(SAMPLES_PASSED)
    g_oqs_reset++;
    if (!oq_on()) return;
    oq_close(); vka_draw_run_break();
    if (g_oq_head > g_oq_seg0 && g_cb) post((pop){6, 0, 0, 0, 0, g_oq_seg0, g_oq_head});   // the queries since the last report: no report reads them (after a hang they are not given back)
    g_oq_seg0 = g_oq_head; g_oq_count = 1; g_oq_fresh = 1; g_oq_lost = 0;
}
int oq_report(uint64_t ad, uint32_t t, oq_seg *sg) {   // OP_REPORT_COUNTER(SAMPLES_PASSED): 1 = counted (its segment goes to the completion thread, *sg), 0 = the constant 1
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
void oq_lost(uint64_t skipped0) {   // after a draw while counting: one the replay skipped counts 1
    if (!g_oq_count) return;
    uint64_t sk = 0; vka_draw_stats(NULL, &sk, NULL, NULL);
    if (sk > skipped0) { g_oq_lost++; g_oqs_skip++; }
}
void oq_done(const pop *o, uint64_t ticks) {   // post_run, after the fence of the submission that recorded o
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
void oq_stats(char *b, size_t n, double frames) {   // every 300 frames with the replay statistics (no line while the game resets and reports none)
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
int g_ps = -1, g_ps_count, g_ps_open;   // -1: not decided yet; a report or reset came; a query is active in the open pass
static uint64_t g_ps_head, g_ps_seg0;
static _Atomic uint64_t g_ps_ready;   // as the occlusion queries' ring
static uint64_t g_ps_sum[PS_VALUES], g_ps_base[PS_VALUES];
static pthread_mutex_t g_ps_mu = PTHREAD_MUTEX_INITIALIZER;
int ps_value(uint64_t t) {   // the bit of VkQueryPipelineStatisticFlagBits that counts an NVN type, -1: none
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
int ps_mark(uint64_t t, uint64_t ad) {   // a report (ad: where to) or a reset (0) of a counter: 1 when it is counted
    if (ps_value(t) < 0 || !ps_on() || !(PS.have >> ps_value(t) & 1) || !g_cb) return 0;
    ps_close(); vka_draw_run_break(); g_ps_count = 1;
    post((pop){9, 0, 0, (uint32_t)t, ad, g_ps_seg0, g_ps_head}); g_ps_seg0 = g_ps_head;
    return 1;
}
void ps_done(const pop *o, uint64_t ticks) {   // post_run, after the fence of the submission that recorded o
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
// On an Adreno 8xx a GPU fault while they are in use turns them off for the rest of the run: such faults came again in every later frame, and the kernel ends a context at its
// fourth in 2 s (Ocarina of Time on the 830)
_Atomic uint64_t g_rcg_fence;   // the last submission with a predicated draw
static _Atomic int g_rcg_fault;
int vka_rcg_enabled(void) {
    // Only the override is stable until a switch changes. A reset can change the default between submissions.
    double setting = VKA_ENVF("DM_VK_RC_GPU", NAN);
    if (!isnan(setting)) return (int)setting != 0;
    return V.driver_id == VK_DRIVER_ID_MESA_TURNIP && vka_auto_rc_gpu(V.adreno) && !atomic_load_explicit(&g_rcg_fault, memory_order_relaxed);
}
void vka_rcg_gpu_fault(void) {
    enum { RECENT = 32 };   // submissions, about five frames
    uint64_t last = atomic_load(&g_rcg_fence);
    if (!last || !vka_auto_a8xx(V.props.deviceID) || vka_done() > last + RECENT || atomic_exchange(&g_rcg_fault, 1)) return;
    VRED("render conditions on the GPU: off for the rest of this run, the GPU was reset while they were in use (DM_VK_RC_GPU=1 keeps them)");
}
struct g_state G;
unsigned g_rc_paths;   // local to the replay worker, reset for each commit
int g_rcg_on;   // conditional rendering is active in the open pass
uint64_t g_rcg_lo, g_rcg_copied;   // queries whose results are copied into the predicate buffer: lo .. copied (sequence numbers; copied: recorded)
uint64_t g_rcs_n[RCG_N], g_rcs_d[RCG_N], g_rcs_fb[RCGF_N], g_rcs_gread, g_rcs_gunread, g_rcs_gskip, g_rcs_gskipd, g_rcs_copies;   // statistics (rc_stats)
rcg_ent g_rcgr[RCG_RING];
uint64_t g_rcgr_h, g_rcgr_t;
int64_t g_rcg_cur = -1;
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
void rcg_block_end(void) { vka_rcg_pass_end(); if (S.rc_gpu) { S.rc_gpu = 0; vka_draw_run_break(); } g_rcg_cur = -1; }   // (an instanced run joins no draw across the block's edge)
// 32-bit results (the predicate is 32 bits): Vulkan wraps or saturates a larger count, so only a query of exactly a multiple of 2^32 samples could read 0
typedef struct { VkCommandBuffer cb; uint32_t first, n; } rcg_cp;
static void rcg_copy_cmd(const void *a) { rcg_cp w; memcpy(&w, a, sizeof w); if (!vka_hung()) G.copy(w.cb, OQ.pool, w.first, w.n, G.buf, 4ull * w.first, 4, VK_QUERY_RESULT_WAIT_BIT); }
void rcg_flush(void) {   // sub_commit, outside any pass: the queries this submission began (each ended in its pass), copied to their slots
    if (!g_cb || vka_hung() || g_oq != 1 || g_oq_head == g_rcg_copied || !rcg_init()) return;
    if (!vka_rcg_enabled()) { g_rcg_lo = g_rcg_copied = g_oq_head; return; }   // (none copied: no condition may use them)
    for (uint64_t s = g_rcg_copied; s < g_oq_head;) {
        uint32_t i = (uint32_t)(s % OQ_N), k = (uint32_t)(g_oq_head - s < OQ_N - i ? g_oq_head - s : OQ_N - i);
        rcg_cp w = {g_cb, i, k}; if (!vka_enc_call(rcg_copy_cmd, &w, sizeof w)) rcg_copy_cmd(&w);
        s += k; g_rcs_copies++;
    }
    g_rcg_copied = g_oq_head;
}
// vka_rp_end: a game may ask what is visible and use the answer in one submission (Pokémon Legends: Z-A, 300 to 500 draws a frame), so each pass's results are copied when
// it has ended, not only at the commit. Nothing is recorded for a pass without queries
void vka_rcg_results(void) { if (vka_rcg_enabled()) rcg_flush(); }
void rcg_resolve(void) {   // sub_begin: the predicated blocks of finished submissions, from the predicate buffer (what the GPU decided)
    while (g_rcgr_t < g_rcgr_h) {
        const rcg_ent *r = &g_rcgr[g_rcgr_t % RCG_RING];
        if (!rc_sub_done(r->sub)) break;
        if (G.map && rcg_slot_ok(r->q, g_rcg_lo, g_rcg_copied, g_oq_head, OQ_N)) { uint32_t v = G.map[r->q % OQ_N]; g_rcs_gread++; if (r->inv ? v != 0 : v == 0) { g_rcs_gskip++; g_rcs_gskipd += r->draws; } }
        else g_rcs_gunread++;
        g_rcgr_t++;
    }
}
void rc_stats(char *b, size_t n, double frames) {   // every 300 frames with the replay statistics, while the game sets counter conditions; the wording stays (A/B comparisons grep it)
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
#endif
