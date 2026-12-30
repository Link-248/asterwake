// Drawing, one part: draws whose arguments are in memory, read on the processor or left to the GPU
#if defined(__ANDROID__)
#include "vka_draw_parts.h"
// Raw global memory's table (dmsh_abi.h DMSH_GMEM_MAP_*): entry 0 empty (its last 8 bytes: the sink, vka_mem_sink), then the placed chunks and the sparse pools' mapped runs by address with delta = device address - guest address, unused entries at ~0,
// and the chunks' lookup hints in word 6 (vka_gmem.h)
// (kept while no segment or sparse mapping comes or goes: vka_mem_gen, nvn_sparse_gen, and DM_VK_DRV_MEMO)
uint64_t vka_mem_gen(void);

// DM_VK_IND_PEEK=1 (diagnostic, live): each indirect draw's arguments as guest memory holds them while the draw is recorded (what the GPU wrote last: the previous frame's
// values for arguments the game's compute writes every frame), with the draw's shaders. The first DM_VK_IND_PEEK_LINES (200) lines, and up to 200 more for arguments that
// would draw more than 50 M vertices or 1 M instances (a GPU timeout: Orbitals' first gameplay frames, "gpu timeout" in the kernel log, no shader of its own to blame)
// =2: such a draw is also skipped (returns 1), to tell whether those draws are what the GPU times out on
// =4: what the GPU reads instead of what the CPU sees while recording: each render pass begins a part of its own (vka_part_split), the indirect draws of a part are queued
// here, and before the part goes to the GPU the earlier parts are waited for and the arguments read (vka_ind_check, from vka_exec.c): those that would draw more than
// 50 M vertices or 1 M instances are logged and their instance count set to 0, to show which draws time the GPU out and what they read (slow: a wait for each such part)
// =5: ind_watch below
// The dispatches' writable storage buffers and buffer textures are kept in a ring (ind_note_dispatch), so a line can name the last ones whose bindings cover the arguments
enum { INDQ = 4096, INDW = 8192 };
static struct { uint64_t a, vs, ps; uint8_t indexed; } g_indq[INDQ];
static int g_nindq;   // (the replay thread)
// With each entry the dispatch's buffer textures (read or written: their IDs), so the line can show what the writer read (ind_inputs)
static struct { uint64_t key, lo, hi, frame; int tid[8]; } g_indw[INDW];
static unsigned g_nindw;
int vka_ind_split(void) { return VKA_ENV("DM_VK_IND_PEEK", 0) == 4; }
void ind_note_dispatch(uint64_t key, const vka_res *r, int n) {
    if (VKA_ENV("DM_VK_IND_PEEK", 0) < 4) return;
    uint64_t vka_frame(void);
    int tids[8] = {0}, nt = 0;
    for (int i = 0; i < n && nt < 8; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid && vka_tex_id_is_buffer(r[i].tid)) tids[nt++] = r[i].tid;
    for (int i = 0; i < n; i++) {
        uint64_t lo = 0, hi = 0;
        if (!(r[i].flags & DMSH_VK_BF_RW)) continue;
        if (r[i].what == VKA_R_BUF) { lo = r[i].addr; hi = lo + (r[i].size ? r[i].size : 0x10000); }
        else if ((r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || r[i].what == VKA_R_IMG) && r[i].tid) { uint32_t el; int fm; if (!vka_tex_id_buffer(r[i].tid, &lo, &el, &fm)) continue; hi = lo + (uint64_t)el * 16; }
        else continue;
        unsigned k = g_nindw++ % INDW; g_indw[k].key = key; g_indw[k].lo = lo; g_indw[k].hi = hi; g_indw[k].frame = vka_frame(); memcpy(g_indw[k].tid, tids, sizeof tids);
    }
}
// The buffer textures of the last dispatch that may have written a: each one's address, its words when it has at most 40, else those over 1,000,000 (at most 8, with their
// index), as the memory holds them now (the GPU work before is done)
static void ind_inputs(uint64_t a) {
    unsigned have = g_nindw < INDW ? g_nindw : INDW;
    for (unsigned j = 1; j <= have; j++) {
        unsigned k = (g_nindw - j) % INDW;
        if (a < g_indw[k].lo || a >= g_indw[k].hi) continue;
        for (int t = 0; t < 8 && g_indw[k].tid[t]; t++) {
            uint64_t ba; uint32_t el; int fm; if (!vka_tex_id_buffer(g_indw[k].tid[t], &ba, &el, &fm)) continue;
            const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)ba; char o[700]; size_t u = 0; int m = 0;
            for (uint32_t e = 0; e < el && u < sizeof o - 40; e++) {
                uint32_t v = w[e];
                if (el <= 80) u += (size_t)snprintf(o + u, sizeof o - u, "%s%x", e ? " " : "", v);
                else if (v && m++ < 24) u += (size_t)snprintf(o + u, sizeof o - u, "%s[%u] %x", m > 1 ? ", " : "", e, v);
            }
            if (!u) snprintf(o, sizeof o, "all zero");
            VRED("ind check: its writer %016llx's buffer texture ID %d at %#llx, %u elements, format %#x: %s", (unsigned long long)g_indw[k].key, g_indw[k].tid[t], (unsigned long long)ba, el, fm, o);
        }
        return;
    }
}
static void ind_writers(uint64_t a, char *o, size_t n) {
    size_t u = 0; int m = 0; o[0] = 0;
    unsigned have = g_nindw < INDW ? g_nindw : INDW;
    for (unsigned j = 1; j <= have && m < 4; j++) {
        unsigned k = (g_nindw - j) % INDW;
        if (a < g_indw[k].lo || a >= g_indw[k].hi) continue;
        u += (size_t)snprintf(o + u, u < n ? n - u : 0, "%s%016llx (frame %llu, %#llx+%#llx)", m ? ", " : "", (unsigned long long)g_indw[k].key, (unsigned long long)g_indw[k].frame,
                              (unsigned long long)g_indw[k].lo, (unsigned long long)(g_indw[k].hi - g_indw[k].lo));
        if (u >= n) break;
        m++;
    }
    if (!m) snprintf(o, n, "none of the last %u writable bindings of dispatches covers it", have);
}
void vka_ind_check(void) {
    if (!g_nindq) return;
    vka_enc_sync(); vka_queue_idle();   // the parts before this one, done: compute does not run inside a pass, so the arguments are what the GPU will read
    static _Atomic int lines; uint64_t vka_frame(void);
    for (int i = 0; i < g_nindq; i++) {
        if (g_indq[i].a < 20 || !vka_addr(g_indq[i].a - 20, 36, NULL, NULL, NULL)) continue;
        volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)g_indq[i].a; uint32_t cnt = w[0], inst = w[1];
        if (!((uint64_t)cnt * inst > 50000000ull || inst > 1000000u)) continue;
        if (atomic_fetch_add(&lines, 1) < 200) {
            char wr[400]; ind_writers(g_indq[i].a, wr, sizeof wr);
            VRED("ind check: frame %llu %s indirect at %#llx: count %u instances %u first %u %u, as the GPU will read it; vs %016llx ps %016llx: instance count set to 0; "
                 "words before it %08x %08x %08x %08x %08x; dispatches that may have written it, last first: %s",
                 (unsigned long long)vka_frame(), g_indq[i].indexed ? "indexed" : "plain", (unsigned long long)g_indq[i].a, cnt, inst, w[2], w[3],
                 (unsigned long long)g_indq[i].vs, (unsigned long long)g_indq[i].ps, w[-5], w[-4], w[-3], w[-2], w[-1], wr);
            if (atomic_load(&lines) <= 6) ind_inputs(g_indq[i].a);
        }
        w[1] = 0;
    }
    g_nindq = 0;
}
// =5: names a draw that lost records for one frame (a body part gone in a single frame). After each pass, behind its barrier, the GPU copies the counts and records its indirect
// draws read (at most IW_RECS a draw); once the submission is done, a draw that drew less than in the frame before and the frame after is logged with its last writers.
// The game's MapVirtual calls are logged too (hle_nvn.c), to see whether its buffers' pages were mapped again just then. No wait; about 0.5 MiB of copies a frame
#include "vka_indwatch.h"
int vka_ind_watch(void) { return VKA_ENV("DM_VK_IND_PEEK", 0) == 5; }
void ind_watch(vka_shader *const *sh, const mdi_source *src, uint64_t ind, uint64_t cnt, uint32_t n, uint32_t step, int indexed, uint64_t ib, uint64_t vb) {
    static uint64_t frame; static uint32_t pos;
    if (!vka_ind_watch() || !src->args) return;
    if (frame != vka_frame()) { frame = vka_frame(); pos = 0; }
    uint32_t p = pos++;
    if (!g_iw && !(g_iw = calloc(1, sizeof *g_iw))) return;
    if (g_iw->n == IW_BATCH) return;
    int i = g_iw->n++; g_iw->frame = frame;
    g_iw->src[i].args = src->args; g_iw->src[i].off = src->off; g_iw->src[i].count = n ? src->count : VK_NULL_HANDLE; g_iw->src[i].co = n ? src->co : 0;
    g_iw->d[i] = (iw_draw){sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, ind, n ? cnt : 0, ib, vb, p, !n ? 1 : n < IW_RECS ? n : IW_RECS, n ? step : indexed ? 20 : 16, 0};
}
static void ind_watch_done(void *arg) {   // the submission is done (any thread)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static iw_val t[IW_FRAMES][IW_DRAWS]; static uint8_t said[IW_DRAWS]; static uint64_t seen, dips, told;
    struct iw_batch *b = arg;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < b->n; i++) {
        const iw_draw *d = &b->d[i]; const uint32_t *w = (const uint32_t *)(const void *)(b->ptr + d->at); iw_val was, low;
        iw_val v = iw_sum(d->vs * 31 ^ d->ps, b->frame, w + 1, d->step / 4, d->cnt ? w[0] : 1, d->n);
        seen++;
        if (!iw_put(t, d->pos, v, &was, &low)) continue;
        dips++;
        if (said[d->pos] >= IW_LINES_EACH) continue;   // (a draw that comes and goes all the time)
        said[d->pos]++;
        char wr[400], wc[400]; ind_writers(d->ind, wr, sizeof wr); if (d->cnt) ind_writers(d->cnt, wc, sizeof wc); else strcpy(wc, "-");   // ponytail: the replay thread's ring read without a lock, a line may be torn
        VLOG("ind watch: frame %llu draw %u lost records for one frame: %u, %u, %u records, %llu, %llu, %llu indices; vs %016llx ps %016llx, arguments %#llx count %#llx index buffer %#llx vertex buffer %#llx; "
             "writers of the arguments: %s; of the count: %s", (unsigned long long)low.frame, d->pos, was.count, low.count, v.count, (unsigned long long)was.sum, (unsigned long long)low.sum, (unsigned long long)v.sum,
             (unsigned long long)d->vs, (unsigned long long)d->ps, (unsigned long long)d->ind, (unsigned long long)d->cnt, (unsigned long long)d->ib, (unsigned long long)d->vb, wr, wc);
    }
    if (b->frame >= told + 300 || b->frame < told) { told = b->frame; VLOG("ind watch: up to frame %llu %llu indirect draws read back, %llu lost records for one frame", (unsigned long long)b->frame, (unsigned long long)seen, (unsigned long long)dips); }
    pthread_mutex_unlock(&mu);
    free(b);
}
void ind_watch_copy(void) {
    static vka_span ring; static VkDeviceSize at; static int failed;
    struct iw_batch *b = g_iw; g_iw = NULL;
    VkDeviceSize n = 0;
    for (int i = 0; i < b->n; i++) { b->d[i].at = (uint32_t)n; n += 4 + (VkDeviceSize)b->d[i].n * b->d[i].step; }
    if (failed || n > IW_RING || (!ring.ptr && !vka_static(IW_RING, 16, &ring))) { failed |= !ring.ptr; free(b); return; }
    if (at + n > IW_RING) at = 0;   // ponytail: no check that the GPU is done with the ring's start; tens of frames fit
    for (int i = 0; i < b->n; i++) {
        const iw_draw *d = &b->d[i]; VkDeviceSize to = ring.off + at + d->at;
        VkBufferCopy c = {b->src[i].co, to, 4}, a = {b->src[i].off, to + 4, (VkDeviceSize)(d->n - 1) * d->step + 16};
        if (b->src[i].count) vk.vkCmdCopyBuffer(g_draw_cb, b->src[i].count, ring.buf, 1, &c);
        vk.vkCmdCopyBuffer(g_draw_cb, b->src[i].args, ring.buf, 1, &a);
    }
    vka_barrier(g_draw_cb);
    b->ptr = ring.ptr + at; at += (n + 15) & ~(VkDeviceSize)15;
    vka_after(vka_rp_fence(), ind_watch_done, b);
}
int ind_peek(vka_shader *const *sh, uint64_t ind, uint64_t mdi, uint32_t mdi_n, uint32_t mdi_st, int indexed) {
    int mode = (int)VKA_ENV("DM_VK_IND_PEEK", 0);
    if (!mode || mode == 5 || !ind || !vka_addr(ind, 16, NULL, NULL, NULL) ||
        (mdi_n && mdi && !vka_addr(mdi, 4, NULL, NULL, NULL))) return 0;
    if (mode == 4) { if (g_nindq < INDQ) g_indq[g_nindq++] = (typeof(g_indq[0])){ind, sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, (uint8_t)indexed}; return 0; }
    static _Atomic int lines, big_lines;
    const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)ind;
    uint32_t cnt = w[0], inst = w[1], n = mdi_n && mdi ? *(const volatile uint32_t *)(uintptr_t)mdi : 1;
    int big = (uint64_t)cnt * inst > 50000000ull || inst > 1000000u || (mdi_n && n > mdi_n);
    if (big && mode == 3) { void vka_capture_trigger(void); vka_capture_trigger(); }   // =3: an @seconds DM_NVN_CAPTURE takes the next frame (vka_capture.c)
    if (big ? atomic_fetch_add(&big_lines, 1) < 200 : atomic_fetch_add(&lines, 1) < VKA_ENV("DM_VK_IND_PEEK_LINES", 200)) {
        uint64_t vka_frame(void);
        VLOG("%sind peek: frame %llu %s indirect at %#llx: count %u instances %u first %u %u (records %u of at most %u, stride %u); vs %016llx ps %016llx%s", big ? "[RED] " : "",
             (unsigned long long)vka_frame(), indexed ? "indexed" : "plain", (unsigned long long)ind, cnt, inst, w[2], w[3], n, mdi_n, mdi_st,
             (unsigned long long)(sh[0] ? sh[0]->key : 0), (unsigned long long)(sh[1] ? sh[1]->key : 0), big && mode == 2 ? " (skipped: DM_VK_IND_PEEK=2)" : "");
    }
    return big && mode == 2;
}
// Indirect-count multi-draws (nvnCommandBufferMultiDraw*IndirectCount, hle_nvn.c: one record per draw, each naming the whole multi-draw). NVN's GPU reads the count when
// it runs the draws, so it sees what the work before them wrote. The replay used to read the count on the CPU while recording, which is only right when the count's
// producer finished before the replay reached the draws. With GPU waits honoured (vka_qsched.h) it does not: a queue parked at its wait goes on as soon as the producer on
// the other queue is replayed, before the GPU has run it, so the CPU read last time's count while the GPU drew this time's records. Records past this time's count hold
// whatever the memory held (Mario Kart World 1.8.0 on Turnip: the device was lost in its first race 15-22 s in, with waits on only). Now the multi-draw is made at its
// first record with vkCmdDraw*IndirectCount (drawIndirectCount, Vulkan 1.2) and the later records are passed over (vka_exec.c). Sparse records use a physical stride or a GPU copy. The CPU still reads the count
// if the device lacks the feature, the count is inaccessible, scratch is unavailable or DM_VK_MDI_GPU=0 (live).
int vka_mdi_gpu(int indexed, uint32_t n, uint32_t stride) {
    if (!V.draw_count || !VKA_ENV("DM_VK_MDI_GPU", 1)) return 0;
    if (!n || stride < (indexed ? 20u : 16u) || (stride & 3) || n > V.props.limits.maxDrawIndirectCount) return 0;
    return indexed ? vk.vkCmdDrawIndexedIndirectCount != NULL : vk.vkCmdDrawIndirectCount != NULL;
}
int indirect_count(uint64_t addr, uint32_t *count) {
    VkBuffer b; VkDeviceSize o; uint64_t p;
    if (vka_buffer_run(addr, 4, &b, &o, &p) == 4) addr = p;
    late_host(LH_COUNT, addr, addr, 4);
    return cpu_read(addr, count, 4);
}
// A single draw or dispatch can straddle two sparse pages. Resolve both before
// recording transfers. Copy at this command, after prior writes, never at list creation.
int single_indirect(uint64_t a, uint32_t bytes, VkBuffer *buf, VkDeviceSize *off) {
    if (!a || (a & 3) || a > UINT64_MAX - bytes) return 0;
    uint64_t physical;
    uint64_t n = vka_buffer_run(a, bytes, buf, off, &physical);
    if (!n || ((*off | n) & 3)) return 0;
    if (n == bytes) {
        // ub_hazard already checks the virtual address. Include physical aliases.
        if (R.on && UB.n && physical != a && vka_ub_overlaps(physical, bytes)) vka_rp_end();
        return 1;
    }
    VkBuffer tail;
    VkDeviceSize to;
    if (!vka_indirect_range(a + n, bytes - n, &tail, &to) || (to & 3)) return 0;
    vka_span s;
    if (!vka_scratch_indirect(bytes, &s)) return 0;
    if (R.on) vka_rp_end();
    vka_barrier(g_draw_cb);
    VkBufferCopy first = {*off, s.off, n}, second = {to, s.off + n, bytes - n};
    vk.vkCmdCopyBuffer(g_draw_cb, *buf, s.buf, 1, &first);
    vk.vkCmdCopyBuffer(g_draw_cb, tail, s.buf, 1, &second);
    vka_barrier(g_draw_cb);
    *buf = s.buf;
    *off = s.off;
    return 2;   // gathered record, no single source buffer
}

// The multi-draw's records and its count, each in one buffer range: the GPU reads the count and at most n records from them
static int mdi_ranges(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, VkBuffer *b, VkDeviceSize *o, VkBuffer *cb, VkDeviceSize *co) {
    return vka_indirect_range(ind, (uint64_t)(n - 1) * st + rec, b, o) && !(*o & 3) && vka_indirect_range(cnt, 4, cb, co) && !(*co & 3);
}
// Virtual pages with different backing can still form one regularly spaced array in one VkBuffer.
uint32_t mdi_stride(uint64_t ind, uint32_t n, uint32_t st, uint32_t rec, mdi_source *out) {
    if (n < 2 || !vka_indirect_range(ind, rec, &out->args, &out->off) || (out->off & 3)) return 0;
    uint32_t step = 0;
    for (uint32_t i = 1; i < n; i++) {
        VkBuffer b; VkDeviceSize off;
        if (!vka_indirect_range(ind + (uint64_t)i * st, rec, &b, &off) || b != out->args || off < out->off) return 0;
        uint64_t delta = off - out->off;
        if (i == 1) {
            if (delta < rec || (delta & 3) || delta > UINT32_MAX) return 0;
            step = (uint32_t)delta;
        } else if (delta != (uint64_t)i * step) return 0;
    }
    return step;
}
// A sparse record can straddle mappings. Keep draw indices and the GPU count intact by
// gathering just the argument words before the render pass. Missing records draw nothing.
static uint32_t mdi_gather(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, mdi_source *out) {
    vka_span s;
    if ((ind & 3) || !vka_indirect_range(cnt, 4, &out->count, &out->co) || (out->co & 3)) return 0;
    uint32_t step = mdi_stride(ind, n, st, rec, out);
    if (step) return step;
    if (!vka_scratch_indirect((VkDeviceSize)n * rec, &s)) return 0;
    if (R.on) vka_rp_end();
    vka_barrier(g_draw_cb);
    for (uint32_t i = 0; i < n;) {
        uint64_t a = ind + (uint64_t)i * st;
        VkDeviceSize dst = s.off + (VkDeviceSize)i * rec, off;
        VkBuffer b;
        uint64_t len = st == rec ? (uint64_t)(n - i) * rec : rec;
        uint64_t run = vka_buffer_run(a, len, &b, &off, NULL);
        if (run >= rec && !(off & 3)) {
            uint32_t whole = run / rec;
            VkBufferCopy copy = {off, dst, (VkDeviceSize)whole * rec};
            vk.vkCmdCopyBuffer(g_draw_cb, b, s.buf, 1, &copy);
            i += whole;
            continue;
        }
        // At most 20 bytes across two pages. Resolve both pieces before copying either.
        VkBuffer b2;
        VkDeviceSize off2;
        if (run && run < rec && !((off | run) & 3) && vka_indirect_range(a + run, rec - run, &b2, &off2) && !(off2 & 3)) {
            VkBufferCopy head = {off, dst, run}, tail = {off2, dst + run, rec - run};
            vk.vkCmdCopyBuffer(g_draw_cb, b, s.buf, 1, &head);
            vk.vkCmdCopyBuffer(g_draw_cb, b2, s.buf, 1, &tail);
        } else {
            memset((uint8_t *)s.ptr + (VkDeviceSize)i * rec, 0, rec);
            VRED_ONCE("indirect multi-draw: incomplete argument record skipped");
        }
        i++;
    }
    vka_barrier(g_draw_cb);
    out->args = s.buf; out->off = s.off;
    return rec;
}

// A deferred uniform update can supply the count or any argument, including through a physical alias.
// Check a run of records at a time. A split record needs a copy outside the pass anyway.
static int mdi_pending(uint64_t a, uint32_t n, uint32_t st, uint32_t rec) {
    while (n) {
        VkBuffer b; VkDeviceSize o; uint64_t p;
        uint64_t run = vka_buffer_run(a, (uint64_t)(n - 1) * st + rec, &b, &o, &p);
        if (run < rec) return 1;
        uint32_t whole = 1 + (run - rec) / st;
        if (vka_ub_overlaps(p, (uint64_t)(whole - 1) * st + rec)) return 1;
        n -= whole;
        a += (uint64_t)whole * st;
    }
    return 0;
}
uint32_t mdi_prepare(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, mdi_source *out) {
    if (!n || ind > UINT64_MAX - ((uint64_t)(n - 1) * st + rec)) return 0;
    if (R.on && UB.n && (mdi_pending(cnt, 1, 4, 4) || mdi_pending(ind, n, st, rec))) vka_rp_end();
    // Reuse a sparse array only within the same read-only pass. The GPU still reads the count on every draw.
    const mdi_source *last = &R.mdi;
    if (R.on && last->ind == ind && last->cnt == cnt && last->n == n && last->st == st && last->rec == rec &&
        !R.swrite && !R.block_mask && !R.block_new && last->mappings == nvn_sparse_gen() && last->segments == vka_mem_gen()) {
        *out = *last;
        return out->step;
    }
    out->ind = 0;
    if (mdi_ranges(ind, cnt, n, st, rec, &out->args, &out->off, &out->count, &out->co)) return st;
    out->mappings = nvn_sparse_gen(); out->segments = vka_mem_gen();
    out->ind = ind; out->cnt = cnt; out->n = n; out->st = st; out->rec = rec;
    out->step = mdi_gather(ind, cnt, n, st, rec, out);
    return out->step;
}

// If the GPU cannot read the count or scratch is unavailable, use the prior CPU fallback.
uint32_t mdi_cpu(int indexed, uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st) {
    uint32_t emitted = 0, c = 0; if (!indirect_count(cnt, &c)) return 0;
    VRED_ONCE("indirect-count multi-draw whose records or count are not one buffer range each: its count read on the CPU at replay");
    for (uint32_t i = 0; i < c && i < n; i++) {
        VkBuffer b; VkDeviceSize o; if (!vka_indirect_range(ind + (uint64_t)i * st, indexed ? 20 : 16, &b, &o) || (o & 3)) continue;
        if (indexed) vk.vkCmdDrawIndexedIndirect(g_draw_cb, b, o, 1, 20); else vk.vkCmdDrawIndirect(g_draw_cb, b, o, 1, 16);
        emitted++;
    }
    return emitted;
}
#ifdef NX_FSR4_LITE
#endif
uint64_t vka_frame(void);
#endif
