// Drawing, one part: compute dispatches
#if defined(__ANDROID__)
#include "vka_draw_parts.h"
uint64_t vka_n_jobs;   // dispatches recorded, without skipped ones (vka_exec.c chunk_check)
#ifdef NX_FSR4_LITE
#endif
#include "vka_ndsr_sgsr_format.h"
// ---------- Dispatch order ----------
#undef COUNT_SKIP_AS
#define COUNT_SKIP_AS(why, c) COUNT_SKIP_BASE(why)   // a dispatch: no stages to name
// NVN orders a dispatch against the work after it only through the game's barriers (nvnCommandBufferBarrier: ORDER_PRIMITIVES, the invalidations), which the replay
// records as full barriers (vka_exec.c OP_BARRIER), or narrower between dispatches (vka_gbar.c). The replay used to record a full barrier after every dispatch as well: consecutive dispatches never overlapped, and
// each paid a barrier of its own on top of the game's. Pokémon Pokopia's dispatches grow over a session (11 a frame at the start, about 1,000 after an hour, with 1.8 full
// barriers each), and on an Adreno 750 with Turnip its GPU time a frame went from 5 ms to 22 ms with the draws the same (docs/reference/rendering.md "A full barrier after
// every dispatch"). So the barrier after a dispatch is left pending and recorded only before other GPU work in the same command buffer (draws, clears, copies, inline
// updates, counters, the submission's end: vka_disp_settle), which the host's own steps may have needed it for; a full barrier recorded meanwhile, the game's included,
// settles it. Kept at once: a dispatch whose shared memory is in the spill buffer (the next one reuses its slices), DM_VK_NANSCAN, DM_VK_DISPATCH_ORDER=1 (live: the barrier after every dispatch, as before)
_Atomic(VkCommandBuffer) vka_disp_pend;
static uint64_t g_disp_settled, g_disp_saved;   // pending barriers recorded later / never needed (the next dispatch, or another barrier, came first): the census line
uint64_t vka_disp_cleared;   // pending barriers a full barrier settled (vka_barrier_at), vka_disp_settle's own included
void vka_disp_settle(VkCommandBuffer cb) {
    if (!cb || atomic_load_explicit(&vka_disp_pend, memory_order_relaxed) != cb) return;
    g_disp_settled++; vka_barrier(cb);   // (clears vka_disp_pend)
}
// The census: dispatches by shader key and the game's call site (p_dispatch.caller, a module offset), so a log says whose work a frame's dispatches are
int vka_mod_off(uint64_t addr, const char **name, uint64_t *off);   // vka_mem.c
enum { DC_N = 256 };
static struct { uint64_t key, caller, n, groups; } g_dc[DC_N];
static uint64_t g_dc_drop, g_dc_frame;
static void disp_count(uint64_t key, uint64_t caller, uint64_t groups) {
    uint64_t h = (key ^ caller * 0x9e3779b97f4a7c15ull) * 0xff51afd7ed558ccdull;
    for (int k = 0; k < DC_N; k++) {
        int i = (int)((h >> 56) + (uint64_t)k) % DC_N;
        if (!g_dc[i].n) { g_dc[i].key = key; g_dc[i].caller = caller; }
        else if (g_dc[i].key != key || g_dc[i].caller != caller) continue;
        g_dc[i].n++; g_dc[i].groups += groups; return;
    }
    g_dc_drop++;
}
void vka_disp_census(uint64_t frame) {
    uint64_t nf = frame > g_dc_frame ? frame - g_dc_frame : 0, all = g_dc_drop; int idx[6], n = 0;
    for (int i = 0; i < DC_N; i++) {
        if (!g_dc[i].n) continue;
        all += g_dc[i].n;
        int j;
        if (n < 6) idx[j = n++] = i; else if (g_dc[i].n > g_dc[idx[5]].n) idx[j = 5] = i; else continue;
        while (j > 0 && g_dc[idx[j - 1]].n < g_dc[idx[j]].n) { int t = idx[j - 1]; idx[j - 1] = idx[j]; idx[j] = t; j--; }
    }
    if (nf && all) {
        char b[900]; size_t o = (size_t)snprintf(b, sizeof b, "dispatches up to frame %llu: %.1f a frame; barriers after them recorded %.1f a frame, not needed %.1f (DM_VK_DISPATCH_ORDER); most:",
                                                 (unsigned long long)frame, all / (double)nf, g_disp_settled / (double)nf,
                                                 (g_disp_saved + (vka_disp_cleared > g_disp_settled ? vka_disp_cleared - g_disp_settled : 0)) / (double)nf);
        for (int k = 0; k < n && o < sizeof b; k++) {
            uint64_t c = g_dc[idx[k]].caller, off = c; const char *mn = "?"; vka_mod_off(c, &mn, &off);
            o += (size_t)snprintf(b + o, sizeof b - o, "%s %016llx from %s+%#llx %.1f a frame (%.0f groups each)", k ? "," : "", (unsigned long long)g_dc[idx[k]].key,
                                  mn, (unsigned long long)off, g_dc[idx[k]].n / (double)nf, g_dc[idx[k]].groups / (double)g_dc[idx[k]].n);
        }
        VLOGQ(perf, "%s", b);
    }
    memset(g_dc, 0, sizeof g_dc); g_dc_drop = 0; g_dc_frame = frame; g_disp_settled = g_disp_saved = vka_disp_cleared = 0;
}
// ---------- Dispatch objects (DM_VK_DISP_OBJ, diagnostic) ----------
// Pokémon Pokopia's compute dispatches grow over a session (titles/0400A3A01EE4C000/README.md "Android"): one small chain a frame for every object of its effect system,
// and the number of objects grows. Whether the game keeps objects it should have retired (waiting for something the host answers) or simply has more of them shows in their
// lives: DM_VK_DISP_OBJ=<hex key>[,…] (or 1: every compute shader; restart) takes each dispatch of those shaders as one object's, known by the guest addresses of the
// storage buffers it binds (and, as a second reading, of storage and uniform buffers: a uniform buffer from a ring changes every frame, one of the object's own does not),
// and every DM_VK_DISP_OBJ_EVERY frames (default 600, live) logs per shader (`dispatch objects`) how many objects ran, how many appeared and how many stopped running since
// the last line, their ages, and what the first 8 words of the object's first storage buffer held when its last dispatch was recorded (the CPU's view, which is what the
// GPU left there by then): how many changed since the last line and how many are all zeros, and the oldest object's words. A second line (`dispatch objects: SyncWait`)
// counts the game's nvnSyncWait answers and nvnQueueFinish calls in the same frames (nvn_sync.c nvn_sync_wait_n)
enum { DO_N = 1 << 16, DO_K = 256 };
typedef struct { uint64_t key, id, a0, first, last, nd, nd0; uint32_t w[8], wc[8]; uint8_t used, kind, seen; } dobj;
static dobj *g_do;
static uint64_t g_do_keys[64], g_do_frame, g_do_full;
static int g_do_nk = -1, g_do_all;
uint64_t vka_frame(void);
static int dobj_on(uint64_t key) {
    if (g_do_nk < 0) {
        g_do_nk = 0; const char *q = getenv("DM_VK_DISP_OBJ");
        if (q && !strcmp(q, "1")) g_do_all = 1;
        else for (; q && *q && g_do_nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; g_do_keys[g_do_nk++] = k; q = *e == ',' ? e + 1 : e; }
        if ((g_do_all || g_do_nk) && !(g_do = calloc(DO_N, sizeof *g_do))) { g_do_all = 0; g_do_nk = 0; }
        if (g_do) VLOG("dispatch objects (DM_VK_DISP_OBJ): %s, a line every DM_VK_DISP_OBJ_EVERY frames", g_do_all ? "every compute shader" : "the shaders listed");
    }
    if (!g_do) return 0;
    if (g_do_all) return 1;
    for (int i = 0; i < g_do_nk; i++) if (g_do_keys[i] == key) return 1;
    return 0;
}
static uint64_t do_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static dobj *dobj_slot(dobj *t, uint64_t key, uint64_t id, int kind) {
    uint64_t h = do_mix(do_mix(key, id), (uint64_t)kind);
    for (int k = 0; k < 256; k++) { dobj *o = &t[(h + (uint64_t)k) & (DO_N - 1)]; if (!o->used || (o->key == key && o->id == id && o->kind == kind)) return o; }
    return NULL;
}
static void dobj_note(uint64_t key, const vka_res *r, int n) {
    if (!dobj_on(key)) return;
    uint64_t hs = 1, hu = 1, a0 = 0, f = vka_frame(); int b0 = 1 << 30;
    for (int i = 0; i < n; i++) {
        if (r[i].what != VKA_R_BUF) continue;
        if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) { hs = do_mix(do_mix(hs, r[i].addr), r[i].size); if (r[i].binding < b0) { b0 = r[i].binding; a0 = r[i].addr; } }
        else hu = do_mix(hu, r[i].addr);
    }
    for (int kind = 0; kind < 2; kind++) {
        uint64_t id = kind ? do_mix(hs, hu) : hs;
        dobj *o = dobj_slot(g_do, key, id, kind);
        if (!o) { g_do_full++; continue; }
        if (!o->used) { memset(o, 0, sizeof *o); o->used = 1; o->key = key; o->id = id; o->kind = (uint8_t)kind; o->a0 = a0; o->first = f; }
        o->last = f; o->nd++;
        if (!kind && a0 && !cpu_read(a0, o->w, sizeof o->w)) memset(o->w, 0, sizeof o->w);
    }
}
void vka_dobj_census(uint64_t frame) {
    if (!g_do || frame < g_do_frame + (uint64_t)VKA_ENV("DM_VK_DISP_OBJ_EVERY", 600)) return;
    uint64_t ws = g_do_frame, nf = frame - ws;
    static struct { uint64_t key, nd, live[2], born[2], gone[2], age[3], chg, zero; const dobj *old; } k[DO_K]; int nk = 0;
    memset(k, 0, sizeof k);
    for (int i = 0; i < DO_N; i++) {
        dobj *o = &g_do[i]; if (!o->used) continue;
        int j = 0; while (j < nk && k[j].key != o->key) j++;
        if (j == nk) { if (nk == DO_K) continue; k[nk++].key = o->key; }
        int kd = o->kind;
        if (o->last <= ws) { k[j].gone[kd]++; continue; }   // ran in the window before, not in this one
        k[j].live[kd]++; k[j].born[kd] += o->first > ws;
        if (kd) continue;
        k[j].nd += o->nd - o->nd0;
        uint64_t age = frame - o->first; k[j].age[age < 3600 ? 0 : age < 36000 ? 1 : 2]++;
        if (o->seen && memcmp(o->w, o->wc, sizeof o->w)) k[j].chg++;
        int z = 1; for (int w = 0; w < 8; w++) z &= o->w[w] == 0; k[j].zero += z;
        if (!k[j].old || o->first < k[j].old->first) k[j].old = o;
    }
    for (int a = 0; a < 6 && a < nk; a++) {   // the 6 shaders with the most dispatches in the window
        int m = a; for (int b = a + 1; b < nk; b++) if (k[b].nd > k[m].nd) m = b;
        if (m != a) { __typeof__(k[0]) t = k[a]; k[a] = k[m]; k[m] = t; }
        if (!k[a].nd) break;
        const dobj *o = k[a].old;
        VLOG("dispatch objects of %016llx, frames %llu-%llu: %.1f dispatches a frame; by storage buffers %llu objects ran (%llu new, %llu stopped since the last line; %llu under 3,600 frames old, "
             "%llu up to 36,000, %llu older; first words changed since the last line in %llu, all zero in %llu); by storage and uniform buffers %llu ran (%llu new, %llu stopped); "
             "oldest: storage %#llx from frame %llu, %llu dispatches, words %08x %08x %08x %08x %08x %08x %08x %08x",
             (unsigned long long)k[a].key, (unsigned long long)ws, (unsigned long long)frame, k[a].nd / (double)nf, (unsigned long long)k[a].live[0], (unsigned long long)k[a].born[0],
             (unsigned long long)k[a].gone[0], (unsigned long long)k[a].age[0], (unsigned long long)k[a].age[1], (unsigned long long)k[a].age[2], (unsigned long long)k[a].chg,
             (unsigned long long)k[a].zero, (unsigned long long)k[a].live[1], (unsigned long long)k[a].born[1], (unsigned long long)k[a].gone[1],
             (unsigned long long)(o ? o->a0 : 0), (unsigned long long)(o ? o->first : 0), (unsigned long long)(o ? o->nd : 0),
             o ? o->w[0] : 0, o ? o->w[1] : 0, o ? o->w[2] : 0, o ? o->w[3] : 0, o ? o->w[4] : 0, o ? o->w[5] : 0, o ? o->w[6] : 0, o ? o->w[7] : 0);
    }
    static uint64_t s0[5]; uint64_t s[5]; for (int i = 0; i < 5; i++) s[i] = atomic_load_explicit(&nvn_sync_wait_n[i], memory_order_relaxed);
    VLOG("dispatch objects: SyncWait in frames %llu-%llu: %llu already signaled, %llu satisfied after a wait, %llu timed out on a fenced sync, %llu on a sync never fenced; "
         "QueueFinish %llu; %llu objects not kept (table full)", (unsigned long long)ws, (unsigned long long)frame, (unsigned long long)(s[0] - s0[0]), (unsigned long long)(s[1] - s0[1]),
         (unsigned long long)(s[2] - s0[2]), (unsigned long long)(s[3] - s0[3]), (unsigned long long)(s[4] - s0[4]), (unsigned long long)g_do_full);
    memcpy(s0, s, sizeof s0); g_do_full = 0;
    // Objects that did not run in this window are dropped; the rest move into a fresh table (open addressing keeps no holes), their words kept as this line's
    dobj *t = calloc(DO_N, sizeof *t);
    if (!t) { memset(g_do, 0, (size_t)DO_N * sizeof *g_do); g_do_frame = frame; return; }
    for (int i = 0; i < DO_N; i++) {
        dobj *o = &g_do[i]; if (!o->used || o->last <= ws) continue;
        dobj *p = dobj_slot(t, o->key, o->id, o->kind); if (!p) continue;
        *p = *o; p->seen = 1; p->nd0 = o->nd; memcpy(p->wc, o->w, sizeof p->wc);
    }
    free(g_do); g_do = t; g_do_frame = frame;
}
// DM_VK_BIND_LOG_ALL (diagnostic): a traced dispatch's buffers hashed again once its submission is done on the GPU: a change means the CPU wrote them while the GPU
// still had the work queued (it read the later bytes); =2 also dumps buffers up to 0x500 bytes in full at record time
typedef struct { uint64_t addr, size, h, frame, key; int binding; } infl_chk;
static uint64_t infl_hash(uint64_t addr, uint64_t n, uint32_t *w4) {
    uint64_t dm_guest_read_mapped(void *dst, uintptr_t a, size_t n);
    uint8_t buf[4096]; uint64_t h = 1469598103934665603ull; if (n > 65536) n = 65536;
    for (uint64_t k = 0; k < n; k += sizeof buf) { size_t c = n - k < sizeof buf ? (size_t)(n - k) : sizeof buf; dm_guest_read_mapped(buf, (uintptr_t)(addr + k), c); if (!k && w4) memcpy(w4, buf, c < 16 ? c : 16); for (size_t j = 0; j < c; j++) h = (h ^ buf[j]) * 1099511628211ull; }
    return h;
}
static void infl_check(void *arg) {
    infl_chk *c = arg; uint32_t w[4] = {0}; uint64_t h = infl_hash(c->addr, c->size, w);
    if (h != c->h) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 2000) VLOG("in flight: frame %llu shader %016llx b%d %#llx+%#llx changed between record and GPU done (now frame %llu) [%08x %08x %08x %08x]",
        (unsigned long long)c->frame, (unsigned long long)c->key, c->binding, (unsigned long long)c->addr, (unsigned long long)c->size, (unsigned long long)vka_frame(), w[0], w[1], w[2], w[3]); }
    free(c);
}
static void infl_dump(uint64_t addr, uint64_t n, int binding, uint64_t key) {
    uint64_t dm_guest_read_mapped(void *dst, uintptr_t a, size_t n);
    uint32_t w[0x140]; if (n > sizeof w) return; memset(w, 0, sizeof w); dm_guest_read_mapped(w, (uintptr_t)addr, (size_t)n);
    char line[0x140 * 9 + 128]; int o = snprintf(line, sizeof line, "buffer dump: frame %llu %016llx b%d %#llx+%#llx:", (unsigned long long)vka_frame(), (unsigned long long)key, binding, (unsigned long long)addr, (unsigned long long)n);
    for (uint64_t i = 0; i < (n + 3) / 4; i++) o += snprintf(line + o, sizeof line - o, " %08x", w[i]);
    VLOG("%s", line);
}
static void dispatch_no_layout(int refused) {
    enum { skip_dispatch = 1 };
    if (refused) { COUNT_SKIP(VKS_REFUSED); g_skip_dev[VKS_SHADER]++; return; }
    SKIP("dispatch skipped: no pipeline layout");
}
void vka_dispatch(vka_dstate *d, const p_dispatch *dp) {
    enum { skip_dispatch = 1 };
    if (!g_draw_cb || vka_hung() || !draws_on() || !statics()) { COUNT_SKIP(VKS_STATE); return; }
    if (!d->inited) vka_dstate_reset(d);
    vka_rp_end();
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
    if (!resolve(d->cprog, 5, &sh[5], &bad)) SKIP("dispatch skipped: no shader library");
    if (bad) { COUNT_SKIP((bad & VKA_BAD_MISSING) ? VKS_ABSENT : VKS_REFUSED); SKIP_COUNT(bad); return; }   // (a missing compute shader: logged once per key by vka_shader.c miss_compute; resolved again when the layer grows)
    if (!sh[5]) SKIP_WHY(VKS_UNBOUND, "dispatch with no compute shader bound: skipped");
    if (VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(sh[5]->key)) {
        if (vka_nan_on()) vka_tex_watch_dispatch(sh[5]->key);
        vka_barrier(g_draw_cb);
        g_dispatches++;
        return;
    }
    vka_layout lay; if (!vka_layout_of(sh, 1, &lay)) { dispatch_no_layout(lay.refused); return; }
    if (vka_nan_on()) vka_tex_watch_dispatch(sh[5]->key);
    d->b.dispatch[0] = (uint32_t)dp->x; d->b.dispatch[1] = (uint32_t)dp->y; d->b.dispatch[2] = (uint32_t)dp->z; d->b.nvn2 = (uint32_t)vka_nvn2();
    VkBuffer ib = VK_NULL_HANDLE; VkDeviceSize io = 0;
    int args = dp->ind ? single_indirect(dp->ind, 12, &ib, &io) : 0;
    if (dp->ind && !args) GEO_SKIP(4, "indirect dispatch arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)dp->ind);
    uint32_t sb = spill_bytes(sh[5]); uint64_t ns = 0;   // shared memory in the spill buffer: the slices this dispatch binds (spill_buf)
    if (sb) {
        if (!spill_buf(sb)) SKIP("dispatch of %016llx skipped: no shared memory spill buffer of %u bytes", (unsigned long long)sh[5]->key, sb);
        uint64_t cap = g_spill_cap / sb, total = dp->ind ? cap : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0);
        ns = total < cap ? total : cap; if (!ns) ns = 1;
        g_spill_range = ns * sb;
        if (dp->ind) VRED_ONCE("indirect dispatch of a program with its shared memory in the spill buffer (%016llx): its %llu slices are shared by workgroups that many apart", (unsigned long long)sh[5]->key, (unsigned long long)ns);
    }
    c0_at c0 = {0};
    walk_compute(d, sh);
    VkPipeline p = cs_pipe(sh[5], &lay);   // (from the walk: the retyped pipeline or the base one, only the one dispatched)
    if (vka_hung()) return;   // a hang declared while the pipeline was made (this fork)
    if (!p) { COUNT_SKIP(vka_pso_wait ? VKS_COMPILING : VKS_NO_PIPELINE); if (vks_pipeline_counts(vka_pso_wait)) g_skip_dev[VKS_PIPELINE]++; return; }
    if (g_do_nk || g_do_all) dobj_note(sh[5]->key, g_wk.r[5], g_wk.n[5]);   // DM_VK_DISP_OBJ (g_do_nk -1: not read yet)
    ind_note_dispatch(sh[5]->key, g_wk.r[5], g_wk.n[5]);   // DM_VK_IND_PEEK=4: who may write indirect arguments
    {   // DM_VK_BIND_LOG=<hex key>[,…]: the binding records of those compute shaders' dispatches (the first 12 in all) (what each binding is bound to), to follow a pass's inputs and outputs
        static _Atomic int nb; int hit = bind_log_hit(sh[5]->key, 0);
        // DM_VK_BIND_LOG_ALL=1 (live): every dispatch of those shaders, one line each with its groups and every binding: textures as their image serial and shape, buffers
        // with a hash and the first words of their guest bytes at record time (at most 64 KiB hashed), to diff the same pass between a good and a bad frame
        if (hit && VKA_ENV("DM_VK_BIND_LOG_ALL", 0)) {
            uint64_t dm_guest_read_mapped(void *dst, uintptr_t a, size_t n);
            char line[4096]; int o = snprintf(line, sizeof line, "dispatch trace: frame %llu %016llx groups %d,%d,%d%s:", (unsigned long long)vka_frame(), (unsigned long long)sh[5]->key, dp->x, dp->y, dp->z, dp->ind ? " ind" : "");
            for (int i = 0; i < g_wk.n[5] && o < (int)sizeof line - 200; i++) { const vka_res *x = &g_wk.r[5][i];
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) { char why[320] = ""; vka_tex_id_desc(x->tid, why, sizeof why); char *q = strstr(why, "slot holds image serial "); unsigned long long ser = q ? strtoull(q + 24, NULL, 10) : 0; char *fm = strstr(why, "format ");
                    o += snprintf(line + o, sizeof line - o, " b%u%s=id%d/s%llu/%.24s", x->binding, x->what == VKA_R_IMG ? "img" : "tex", x->tid, ser, fm ? fm : "?"); }
                else if (x->what == VKA_R_BUF && x->addr) { uint64_t n = x->size ? x->size : 256; if (n > 65536) n = 65536; uint64_t h = 1469598103934665603ull; uint32_t w[4] = {0}; static uint8_t buf[4096];
                    for (uint64_t k = 0; k < n; k += sizeof buf) { size_t c = n - k < sizeof buf ? (size_t)(n - k) : sizeof buf; dm_guest_read_mapped(buf, (uintptr_t)(x->addr + k), c); if (!k) memcpy(w, buf, c < 16 ? c : 16); for (size_t j = 0; j < c; j++) h = (h ^ buf[j]) * 1099511628211ull; }
                    o += snprintf(line + o, sizeof line - o, " b%u=%#llx+%#llx#%016llx[%08x %08x %08x %08x]", x->binding, (unsigned long long)x->addr, (unsigned long long)x->size, (unsigned long long)h, w[0], w[1], w[2], w[3]);
                    infl_chk *c = malloc(sizeof *c); if (c) { *c = (infl_chk){x->addr, n, h, vka_frame(), sh[5]->key, x->binding}; vka_after(vka_rp_fence(), infl_check, c); }
                    if (VKA_ENV("DM_VK_BIND_LOG_ALL", 0) >= 2 && n <= 0x500) infl_dump(x->addr, n, x->binding, sh[5]->key); }
                else o += snprintf(line + o, sizeof line - o, " b%u=w%u", x->binding, x->what); }
            VLOG("%s", line);
        }
        if (hit && atomic_fetch_add(&nb, 1) < 12)
            for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *x = &g_wk.r[5][i]; char why[320] = "";
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) vka_tex_id_desc(x->tid, why, sizeof why);
                VLOG("bindings of %016llx: binding %u elem %u what %u desc %u dim %#x flags %#x tid %d sid %d addr %#llx size %#llx %s", (unsigned long long)sh[5]->key, x->binding, x->elem, x->what, x->desc,
                     x->dim, x->flags, x->tid, x->sid, (unsigned long long)x->addr, (unsigned long long)x->size, why); }
    }
    // A game's NDSR upscaler (agl's neural super resolution: the scene's colour to the upscaler's target): its tensor (HMMA) arithmetic has no Adreno equivalent and runs
    // emulated, 5-7.6 ms of the GPU a frame on an Adreno 840 with Qualcomm's driver and 29-36 with Turnip v32 (Ocarina of Time), more the larger its output. DM_VK_NDSR
    // (live; the launcher's Upscaler setting) picks what runs instead: 0 = the game's network, 1 = a linear stretch of its input onto its output, 2 = FSR 1,
    // 3 = the nearest texel, 4 = Qualcomm's SGSR 1 (ndsr_sgsr, the default). Anything that does not fit runs the network.
    // Live: a change (the in-game panel's Upscaler, a DM_CTL "env" line) takes the network's next dispatch, both ways. Nothing here is made for one mode only: the network's
    // own pipeline is made above (vka_cs_pipeline) whatever the mode, so 0 runs it at once; FSR's and SGSR's pipelines are made at their first use (nf_pipe, ndsr_sgsr);
    // fmt_ok is the device's answer for the formats, the same in every mode. Each change is logged once ("NDSR upscaler: DM_VK_NDSR=..."), and a network that a choice can
    // replace is reported to the launcher (nxhost_ndsr_status), which shows the panel's Upscaler rows only then
    { static int fmt_ok = -1, noted, last = -1; static VkFormat blit_src, blit_dst;
      int mode = VKA_ENV("DM_VK_NDSR", 4), on = mode > 0;
      // Every variant of Donkey Kong Bananza's network: the exact 2x one (14a8aaf3e0a9edbd) and the others the game picks at other ratios (9e5597e2fcfc3c2f at 1.833: 27 ms of
      // the GPU at 1080p, a hitch at every step of the dynamic resolution, 2026-11-05), known by their shape: 128-wide workgroups in x, 8-12 KB of shared memory, flags 0x84
      // (seen: 14a8aaf3e0a9edbd 2x, 9e5597e2fcfc3c2f, a9fed0568668bf97, 7629d857a0a93833 at 67 %, 3b716012fcd10575 at 60 %: 9.6-10.9 KB of shared memory)
#ifdef DM_GENERIC_HOST
      int known = 0;   // only a matching live shader interface can identify the network
#else
      const dmsh_vk_entry *ce = sh[5]->e;
      int known = sh[5]->key == 0x14a8aaf3e0a9edbdull || sh[5]->key == 0x9e5597e2fcfc3c2full || sh[5]->key == 0x7629d857a0a93833ull || sh[5]->key == 0x3b716012fcd10575ull
                  || (ce->local[0] == 128 && ce->local[1] == 1 && ce->local[2] == 1 && ce->shared >= 8000 && ce->shared <= 12000 && (ce->flags & 0x84) == 0x84);
#endif
      // Other games' networks (Ocarina of Time's agl_ndsr_vr_light: fa3033d05c0a41d6, 7c511cc23ff85d14, 5.6 and 5.0 KB of shared memory) by their interface (ndsr_iface), when
      // their input says what it holds: B10G11R11, the colour (agl_ndsr.pck); E5B9G9R9, sqrt(colour) (agl_ndsr_vr_light: its pre-pass a335c1db6270c355 packs sqrt into
      // RGB9E5, and its network writes the colour). Another input (Splatoon Raiders' encoded colour) or output format: the network runs. DM_VK_NDSR_INPUT (live) = linear | sqrt
      // overrides what the input is taken to hold, for every network replaced
      int net = known || ndsr_iface(sh[5]);
      if (net && mode != last) {   // a change of choice: logged once, the blit's line again
        static const char *const name[] = {"the game's network", "a bilinear stretch", "FSR 1", "the nearest texel", "SGSR 1", "FSR 4.1 Lite"};
        VLOGQ(present, "NDSR upscaler: DM_VK_NDSR=%d (%s) from network %016llx's next dispatch on%s", mode, mode >= 0 && mode <= 5 ? name[mode] : "the game's network (unknown value)",
             (unsigned long long)sh[5]->key, last < 0 ? "" : " (a live change)");
        last = mode; noted = 0;
      }
      if (net) {
        int tin = 0, tout = 0;
        for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i];
          if (r->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && r->tid) tin = r->tid; else if (r->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && r->tid) tout = r->tid; }
        vka_img *a = tin ? vka_tex_id_img(tin, g_draw_cb) : NULL, *b = tout ? vka_tex_id_img(tout, g_draw_cb) : NULL;
        // The textures' own formats, not their images': an image is shared by the textures of one memory and shape and made in the first one's format (Ocarina of Time's
        // RGB9E5 input lives in a B10G11R11 image, so judged by the image it read as the colour: washed out, over-bright)
        VkFormat fa = tin ? vka_tex_id_vkfmt(tin) : VK_FORMAT_UNDEFINED, fb = tout ? vka_tex_id_vkfmt(tout) : VK_FORMAT_UNDEFINED;
        // A matched UNORM pair needs a known shader output transfer before any fast path can replace it.
        int unorm_pair = vka_ndsr_rgb10a2_pair(a, b, fa, fb);
        int unorm_spatial = unorm_pair && ndsr_iface(sh[5]) && vka_shader_srgb_opaque(sh[5]);
        int sq = -1; char iv[16];
        if (a) sq = fa == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || known || unorm_spatial ? 0 : fa == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ? 1 : -1;
        if (vka_env_str("DM_VK_NDSR_INPUT", iv, sizeof iv) > 0 && iv[0]) sq = !strcmp(iv, "sqrt") ? 1 : !strcmp(iv, "linear") ? 0 : sq;
        int fits = a && b && sq >= 0 && a->aspect == VK_IMAGE_ASPECT_COLOR_BIT && b->aspect == VK_IMAGE_ASPECT_COLOR_BIT && a->samples <= 1 && b->samples <= 1
                   && !unorm_pair && (known || fb == VK_FORMAT_B10G11R11_UFLOAT_PACK32);
        if (fits || unorm_spatial) { atomic_store_explicit(&g_ndsr_fits, 1, memory_order_relaxed); atomic_store_explicit(&g_scene_low, a->h * 10 < b->h * 7, memory_order_relaxed); }
        if (!on) goto ndsr_net;   // DM_VK_NDSR=0: the network itself
        if ((mode == 1 || mode == 3 || mode >= 4) && unorm_spatial) {
          if (!vka_ndsr_sgsr_unorm_geometry(a, b, sq)) {
              VRED_ONCE("NDSR SGSR: RGB10A2 requires a single-level 2D upscale without a transfer override: the network runs");
          } else if (!ndsr_rgb10a2_supported()) {
              VRED_ONCE("NDSR: RGB10A2 needs linear sampling, extended storage image support and push descriptors: the network runs");
#ifdef NX_FSR4_LITE
          } else if (mode == 5 && ndsr_fsr4(tin, tout, a, b, fb, 2)) {
              vka_img_drawn(b); crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return;
#endif
          } else if (ndsr_sgsr(tin, tout, a, b, fb, 0, mode > 4 ? 4 : mode)) {
#ifdef NX_FSR4_LITE
              if (mode == 5) f4_done(a->w, a->h, b->w, b->h, F4_SGSR, 0, NULL);
#endif
              crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return;
          }
#ifdef NX_FSR4_LITE
          if (mode == 5) f4_done(a->w, a->h, b->w, b->h, F4_GAME, 0, NULL);
#endif
          goto ndsr_net;
        }
        if (a && b && !fits) { static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {}
          if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOGQ(present, "NDSR network %016llx not replaced (DM_VK_NDSR): input format %d, output format %d: the network runs", (unsigned long long)sh[5]->key, fa, fb); } }
        if (fits && (fmt_ok < 0 || blit_src != a->f.vk || blit_dst != b->f.vk)) {
          blit_src = a->f.vk; blit_dst = b->f.vk;
          VkFormatProperties fa, fb; vk.vkGetPhysicalDeviceFormatProperties(V.pd, a->f.vk, &fa); vk.vkGetPhysicalDeviceFormatProperties(V.pd, b->f.vk, &fb);
          fmt_ok = (fa.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (fa.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                && (fb.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
          if (!fmt_ok) VRED("NDSR blit: format %d -> %d cannot be blitted with a linear filter on this device: FSR or the network (DM_VK_NDSR)", a->f.vk, b->f.vk);
        }
#ifdef NX_FSR4_LITE
        if (fits && mode == 5 && ndsr_fsr4(tin, tout, a, b, fb, sq)) { vka_img_drawn(b); crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return; }   // FSR 4.1 Lite (DM_VK_NDSR=5); where it is not done, SGSR 1
#endif
        if (fits && mode >= 4 && (ndsr_sgsr(tin, tout, a, b, fb, sq, 0) || ndsr_fsr(tin, tout, a, b, fb, sq, 0))) { vka_img_drawn(b); crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return; }   // SGSR 1, else FSR 1
        // FSR 1, or for sqrt(colour) every mode (a blit cannot square), as compute passes; then the blit; else the network
        if (fits && (mode == 2 || sq) && ndsr_fsr(tin, tout, a, b, fb, sq, mode == 2 ? 0 : mode == 3 ? 2 : 1)) { vka_img_drawn(b); crash_dispatch("upscaler replacement", sh[5]->key); g_dispatches++; return; }
        if (fits && !sq && fmt_ok > 0 && a->f.vk == fa && b->f.vk == fb &&   // (a blit copies the images' own formats: only where they are the textures')
             (a->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && (b->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
          VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
          vka_tex_id_view_rec(tin, g_draw_cb, 1, 0, &la); vka_tex_id_view_rec(tout, g_draw_cb, 1, 1, &lb);   // dim 1: 2D   // the layouts the images are kept in
          vka_barrier(g_draw_cb);
          VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)a->w, (int32_t)a->h, 1}},
                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)b->w, (int32_t)b->h, 1}}};
          vk.vkCmdBlitImage(g_draw_cb, a->img, la, b->img, lb, 1, &bl, mode == 3 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
          vka_img_drawn(b);
          vka_barrier(g_draw_cb);
          static uint32_t lw, lh, lo; if (a->w != lw || a->h != lh || b->w != lo) { lw = a->w; lh = a->h; lo = b->w; noted = 0; }   // logged again at every size change
          { static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {} if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOGQ(present, "NDSR network %016llx replaced by a linear blit (%ux%u -> %ux%u)", (unsigned long long)sh[5]->key, a->w, a->h, b->w, b->h); } }
          if (noted++ < 1) VLOGQ(present, "NDSR upscaler replaced by a linear blit: texture %d (%ux%u) -> image %d (%ux%u), layouts %d -> %d (DM_VK_NDSR=0: the network)", tin, a->w, a->h, tout, b->w, b->h, la, lb);
          crash_dispatch("upscaler blit", sh[5]->key);
          g_dispatches++;
          return;
        }
      } }
  ndsr_net:
    { if (g_wk.pool[5]) vka_tbuf_pool_refresh(g_draw_cb);
      int rc = vka_tbuf_recopy();   // DM_VK_TBUF_RECOPY (vka_tbuf.c)
      for (int i = 0; i < g_wk.n[5]; i++) if (g_wk.r[5][i].what == VKA_R_TEX && g_wk.r[5][i].tid && (rc ? (g_wk.r[5][i].dim & DMSH_VK_DIM_MASK) != 5 && vka_tex_id_is_buffer(g_wk.r[5][i].tid) : vka_tbuf_pending(g_wk.r[5][i].tid, g_wk.r[5][i].dim))) {
          if (rc) vka_tbuf_refresh_force(g_wk.r[5][i].tid, g_wk.r[5][i].dim, g_draw_cb);
          else vka_tbuf_refresh(g_wk.r[5][i].tid, g_wk.r[5][i].dim, g_draw_cb);   // buffer textures read as images: their copies (vka_tbuf.c; no pass is open)
      } }
#if DM_SSBO_DISPATCH_DIAG
    if (g_cs_miss.first > 0) g_cs_miss.first = 0;   // a previous bind failed before its writes completed
#endif
    int crumb_level = vka_crumbs_level();
    int capture_pair = crumb_level >= 5 && !dp->ind && dp->x == 1 && dp->y == 1 && dp->z == 1 &&
                       cs_meta_pair(g_wk.r[5], g_wk.n[5]);
    if (crumb_level >= 5) {
        g_pending_count = 0;
        if (crumb_level >= 6) memset(g_cs_intent, 0, sizeof g_cs_intent);
        g_cs_meta.pair = capture_pair;
        __typeof__(stage_writes) saved = stage_writes;
        g_cs_meta.n = 0;
        g_cs_meta.filter = saved == stage_write_filtered;
        stage_writes = cs_meta_writer;
        int bound = bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_COMPUTE, &c0, 0, NULL);
        stage_writes = saved;
        if (!bound) { COUNT_SKIP(VKS_BIND); return; }
    } else if (!bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_COMPUTE, &c0, 0, NULL)) { COUNT_SKIP(VKS_BIND); return; }
#if DM_SSBO_DISPATCH_DIAG
    if (g_cs_miss.first > 0) cs_storage_report(sh[5]->key, g_wk.r[5], g_wk.n[5]);
#endif
    if (dp->ind && c0.buf) {   // the group counts the GPU wrote, into c0's dispatch words before the dispatch reads them; NVN2 reads them at c0 + 4 too
        vka_disp_settle(g_draw_cb);   // (a copy: after the dispatches before it, as before; "Dispatch order")
        VkBufferCopy c[2] = {{io, c0.off + DMSH_C0_DISPATCH, 12}, {io, c0.off + DMSH_C0_DISPATCH_NVN2, 12}};
        vk.vkCmdCopyBuffer(g_draw_cb, ib, c0.buf, d->b.nvn2 ? 2 : 1, c);
        vka_barrier(g_draw_cb);
    }
    // DM_VK_DISPATCH_LOG=1: one line per dispatch (its index in the submission's run of dispatches since the last log reset, key, groups, workgroup, shared memory, flags);
    // DM_VK_DISPATCH_SKIP=<from>[,<to>]: dispatches from..to (default: to the end) are recorded without their vkCmdDispatch, to find the one that writes a wrong picture
    uint64_t vka_frame(void); static unsigned long long nd; static uint64_t fr = ~0ull; static int lg; if (vka_frame() != fr) { fr = vka_frame(); lg = (int)VKA_ENV("DM_VK_DISPATCH_LOG", 0); nd = 0; }
    unsigned long long di = nd++; static live_str lsk; const char *sk = live_get(&lsk, "DM_VK_DISPATCH_SKIP"); int skip = 0;
    if (sk && *sk) { char *e; unsigned long long a = strtoull(sk, &e, 10), b = *e == ',' ? strtoull(e + 1, NULL, 10) : ~0ull; skip = di >= a && di <= b; }
    if (!skip && VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(sh[5]->key)) skip = 1;
    if (!skip && (bisect_drop(sh) || vka_cap_dry())) skip = 1;
    // DM_VK_DISPATCH_SKIP_KEY=<hex key>[,…]: the dispatches of those compute shaders are recorded without their vkCmdDispatch (by shader instead of by index)
    static live_str lsks; const char *sks = live_get(&lsks, "DM_VK_DISPATCH_SKIP_KEY");
    for (const char *p = sks; !skip && p && *p;) { char *e; unsigned long long k = strtoull(p, &e, 16); if (e == p) break; skip = k == sh[5]->key; p = *e == ',' ? e + 1 : e; }
    if (lg) VLOG("dispatch %llu: %016llx groups %d,%d,%d%s local %u,%u,%u shared %u flags %#x%s", di, (unsigned long long)sh[5]->key, dp->x, dp->y, dp->z, dp->ind ? " (indirect)" : "",
                 sh[5]->e->local[0], sh[5]->e->local[1], sh[5]->e->local[2], sh[5]->e->shared, sh[5]->e->flags, skip ? " SKIPPED" : "");
    if (lg > 1) {   // =2: the barrier before it and all it binds: u uniform, r / w storage read / written, t / i / s texture, image, other (its ID; a buffer texture's memory), * raw memory or a pool
        char o[3000]; size_t u = 0; const vka_res *r = g_wk.r[5]; o[0] = 0;
        for (int i = 0; i < g_wk.n[5] && u < sizeof o - 80; i++) {
            uint64_t a = r[i].addr; uint32_t el; int fm, rw = (r[i].flags & DMSH_VK_BF_RW) != 0;
            if (r[i].what == VKA_R_BUF) u += (size_t)snprintf(o + u, sizeof o - u, " %c%d:%llx+%llx", rw ? 'w' : r[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? 'u' : 'r', r[i].binding, (unsigned long long)a, (unsigned long long)r[i].size);
            else if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid) {
                if (!vka_tex_id_is_buffer(r[i].tid) || !vka_tex_id_buffer(r[i].tid, &a, &el, &fm)) { a = 0; el = 0; }
                u += (size_t)snprintf(o + u, sizeof o - u, " %c%s%d:%d@%llx+%x", r[i].what == VKA_R_IMG ? 'i' : 't', rw ? "w" : "", r[i].binding, r[i].tid, (unsigned long long)a, el);
            } else u += (size_t)snprintf(o + u, sizeof o - u, " s%d:%d", r[i].binding, (int)r[i].what);
        }
        VLOG("dispatch %llu binds: %s%s args %llx%s%s", di, vka_gbar_before() ? "barrier" : "no barrier", g_wk.pool[5] ? " *" : "", (unsigned long long)dp->ind, o, u >= sizeof o - 80 ? " +more" : "");
    }
    if (skip) { vka_barrier(g_draw_cb); g_dispatches++; return; }
    if (vka_gp_active) vka_gp_note('c', sh[5]->key, 0, dp->ind ? 0 : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0));
    vka_rw_pre(g_draw_cb);   // DM_VK_RANGE_WATCH
    int detailed_crumb = crumb_level >= 3;
    if (detailed_crumb) {
        vka_dispatch_note note = {{(uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z}, (uint32_t)args, sb, 0, 0, 0, 0};
        if (capture_pair) g_cs_meta.live = 1;
        vka_dispatch_crumb(g_draw_cb, sh[5]->key, ib, io, note, g_w.w, g_w.n, g_sink.buf, g_sink.off);
        if (capture_pair) g_cs_meta.live = 0;
    } else vka_crumb(g_draw_cb, CR_DISPATCH, sh[5]->key);
    vk.vkCmdBindPipeline(g_draw_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    int first = VKA_ENV("DM_VK_FIRST_GROUP", 0) && vka_shader_first_group(sh[5]) && !sb;
    if (first) {   // (an indirect dispatch's group count is only known on the GPU: it runs whole)
        static uint64_t split, whole; uint64_t n = dp->ind ? ++whole : ++split;
        if (!(n & (n - 1))) VLOGQ(draw, "first workgroup: %llu dispatches ran it before the others, %llu indirect ones could not (now %016llx; DM_VK_FIRST_GROUP)", (unsigned long long)split, (unsigned long long)whole, (unsigned long long)sh[5]->key);
    }
    if (dp->ind) vk.vkCmdDispatchIndirect(g_draw_cb, ib, io);
    else if (dp->x > 0 && dp->y > 0 && dp->z > 0) {
        if (sb && (uint64_t)dp->x * dp->y * dp->z > ns) spill_dispatch((uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z, ns);
        else if (first && (dp->x > 1 || dp->y > 1 || dp->z > 1)) first_group_dispatch((uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z);
        else vk.vkCmdDispatch(g_draw_cb, (uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z);
    }
    if (detailed_crumb) vka_crumb(g_draw_cb, CR_DISPATCH_END, sh[5]->key);
    if (vka_gp_split()) vka_gp_mark(g_draw_cb, "dispatch", 0);   // DM_VK_GPUPROF_SPLIT: a step of its own, so "by compute shader" has each program's time
    if (dp->ind || (dp->x > 0 && dp->y > 0 && dp->z > 0)) { vka_n_jobs++; outputs_written(); }
    if (dp->ind || (dp->x > 0 && dp->y > 0 && dp->z > 0)) crash_dispatch("compute", sh[5]->key);
    disp_count(sh[5]->key, dp->caller, dp->ind ? 0 : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0));
    if (sb || vka_nan_on() || VKA_ENV("DM_VK_DISPATCH_ORDER", 0)) vka_barrier(g_draw_cb);   // (a spill: frees the shared memory spill buffer for the next dispatch)
    else {   // "Dispatch order": recorded before the next GPU work that is not a dispatch, unless a barrier comes first
        VkCommandBuffer was = atomic_exchange(&vka_disp_pend, g_draw_cb);
        if (was == g_draw_cb) g_disp_saved++;   // the one the dispatch before this one left: never recorded
    }
    vka_rw_point(g_draw_cb, 'd', sh[5]->key, 0, 0);
    if (vka_nan_on()) {   // DM_VK_NANSCAN: the storage images this dispatch wrote
        vka_img *ims[32]; int m = 0;
        for (int i = 0; i < g_wk.n[5] && m < 32; i++) if (g_wk.r[5][i].what == VKA_R_IMG && g_wk.r[5][i].tid) ims[m++] = vka_tex_id_img(g_wk.r[5][i].tid, g_draw_cb);
        vka_nan_dispatch(g_draw_cb, sh[5]->key, ims, m);
    }
    if (VKA_ENV("DM_VK_SHADER_STATS", 0) > 1) shaders_used(sh);
    g_dispatches++;
}
#endif
