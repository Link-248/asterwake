// Memory and order between the processor and the GPU, part of t_vk_nvn.c: events and syncs over two queues, storage the CPU rewrites, storage seen as several objects, buffers rewritten
// between draws, and virtual pools whose pages move
#include <time.h>
static NVNqueue queue2; static NVNcommandBuffer cmd2;
#define SEC 1000000000ull
enum { O_SY = O_VTX + 600 * K, O_EV = O_VTX + 700 * K, O_CMD2 = O_VTX + 512 * K };
static double sy_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static void sy_two(void) {
    static int made; if (made++) return;
    NVNqueueBuilder b = {0}; P(nvnQueueBuilderSetDevice)(&b, &dev); P(nvnQueueBuilderSetDefaults)(&b); static uint8_t mem[1 << 19] __attribute__((aligned(4096)));
    size_t n = P(nvnQueueBuilderGetQueueMemorySize)(&b); CHECK(n <= sizeof mem); P(nvnQueueBuilderSetQueueMemory)(&b, mem, n);
    CHECK(P(nvnQueueInitialize)(&queue2, &b)); CHECK(P(nvnCommandBufferInitialize)(&cmd2, &dev));
}
static void sy_begin2(void) {
    static uint8_t ctl[64 * K] __attribute__((aligned(4096)));
    P(nvnCommandBufferAddCommandMemory)(&cmd2, &pool, O_CMD2, 64 * K); P(nvnCommandBufferAddControlMemory)(&cmd2, ctl, sizeof ctl); P(nvnCommandBufferBeginRecording)(&cmd2);
}
static void sy_send(NVNqueue *q, NVNcommandBuffer *c) { NVNcommandHandle h = P(nvnCommandBufferEndRecording)(c); CHECK(h); P(nvnQueueSubmitCommands)(q, 1, &h); P(nvnQueueFlush)(q); }
static int sy_done(NVNsyncWaitResult r) { return r == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED || r == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED; }
static void sy_event(NVNevent *e, size_t off, uint32_t v) {
    *(uint32_t *)(base + off) = v; NVNeventBuilder b; P(nvnEventBuilderSetDefaults)(&b); P(nvnEventBuilderSetStorage)(&b, &pool, (int64_t)off); CHECK(P(nvnEventInitialize)(e, &b));
}
static size_t sy_ev(void) { static size_t n; CHECK(n < 100); return O_EV + 64 * n++; }   // a new word for each case: a wait that timed out changes how its word is treated later
static uint32_t sy_poll(const NVNevent *e, uint32_t want, double ms) { double t = sy_ms(); uint32_t v; while ((v = P(nvnEventGetValue)(e)) != want && sy_ms() - t < ms) usleep(200); return v; }

static void g_sync(void) {
    sy_two(); volatile uint32_t *w = (uint32_t *)(base + O_SY); const uintptr_t a = (uintptr_t)w; NVNevent e, f; NVNsync s; CHECK(P(nvnSyncInitialize)(&s, &dev));
    const NVNeventSignalLocation bottom = NVN_EVENT_SIGNAL_LOCATION_BOTTOM; const NVNsyncCondition all = NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE;
    // The GPU tells the CPU, then waits for its answer, within one submission
    for (int k = 0; k < 2; k++) {
        sy_event(&e, sy_ev(), 0); sy_event(&f, sy_ev(), 0); w[0] = 0;
        begin(); P(nvnCommandBufferClearBuffer)(&cmd, a, 4, 1); P(nvnCommandBufferSignalEvent)(&cmd, &e, NVN_EVENT_SIGNAL_MODE_WRITE, bottom, 0, 7);
        P(nvnCommandBufferWaitEvent)(&cmd, &f, k ? NVN_EVENT_WAIT_MODE_GEQUAL_WRAP : NVN_EVENT_WAIT_MODE_EQUAL, 3); P(nvnCommandBufferCopyBufferToBuffer)(&cmd, a + 4, a + 8, 4, 0);
        w[1] = 100; w[2] = 0; sy_send(&queue, &cmd); double t = sy_ms(); uint32_t v = sy_poll(&e, 7, 100);
        T(v == 7 && w[0] == 1, "an event signalled before a wait in the same submission: %u after %.0f ms, expected 7 (the work before it wrote %u, expected 1)", v, sy_ms() - t, w[0]);
        w[1] = 200; P(nvnEventSignal)(&f, NVN_EVENT_SIGNAL_MODE_WRITE, 3); P(nvnQueueFinish)(&queue); T(w[2] == 200, "the work after the wait read %u, expected what the CPU wrote before it answered (200)", w[2]);
    }
    // The game records over the rest of a list while it waits: what a dispatch leaves there read as a jump into the game's code
    sy_event(&e, sy_ev(), 0); sy_event(&f, sy_ev(), 0); w[0] = w[2] = 0;
    begin(); P(nvnCommandBufferClearBuffer)(&cmd, a, 4, 1); P(nvnCommandBufferSignalEvent)(&cmd, &e, NVN_EVENT_SIGNAL_MODE_WRITE, bottom, 0, 7);
    P(nvnCommandBufferWaitEvent)(&cmd, &f, NVN_EVENT_WAIT_MODE_EQUAL, 3); P(nvnCommandBufferClearBuffer)(&cmd, a + 8, 4, 9);
    { NVNcommandHandle h = P(nvnCommandBufferEndRecording)(&cmd); P(nvnQueueSubmitCommands)(&queue, 1, &h); P(nvnQueueFlush)(&queue); sy_poll(&e, 7, 100); usleep(5000);
      uint8_t *r = (uint8_t *)(uintptr_t)h; op_hdr o; do { memcpy(&o, r, sizeof o); r += o.size; } while (o.op != OP_WAIT_EVENT);
      const uint64_t code[2] = {1ull << 32 | 1, (uint64_t)(uintptr_t)g_sync}; memcpy(r, code, sizeof code); }
    P(nvnEventSignal)(&f, NVN_EVENT_SIGNAL_MODE_WRITE, 3); P(nvnQueueFinish)(&queue); T(w[0] == 1 && !w[2], "a list recorded over while it waited: %u %u, expected 1 0", w[0], w[2]);
    // One queue waits for the CPU; the other's work must end without letting it go on early
    for (int how = 0; how < 3; how++) {
        static const char *const n[] = {"SyncWait", "QueueFinish", "an event signalled by the GPU"};
        sy_event(&e, sy_ev(), 0); sy_event(&f, sy_ev(), 0); w[0] = w[16] = 0; w[1] = 100;
        sy_begin2(); P(nvnCommandBufferWaitEvent)(&cmd2, &e, NVN_EVENT_WAIT_MODE_EQUAL, 1); P(nvnCommandBufferCopyBufferToBuffer)(&cmd2, a + 4, a + 64, 4, 0); sy_send(&queue2, &cmd2);
        begin(); P(nvnCommandBufferClearBuffer)(&cmd, a, 4, 5); P(nvnCommandBufferSignalEvent)(&cmd, &f, NVN_EVENT_SIGNAL_MODE_WRITE, bottom, 0, 1); sy_send(&queue, &cmd);
        double t = sy_ms(); int ok = 1;
        if (how == 0) { P(nvnQueueFenceSync)(&queue, &s, all, 0); P(nvnQueueFlush)(&queue); ok = sy_done(P(nvnSyncWait)(&s, SEC)); } else if (how == 1) P(nvnQueueFinish)(&queue); else ok = sy_poll(&f, 1, 100) == 1;
        double ms = sy_ms() - t; uint32_t other = w[16];
        T(ok && w[0] == 5, "%s on a queue while another waits for the CPU: %s after %.0f ms, its work wrote %u (expected 5)", n[how], ok ? "done" : "not done", ms, w[0]);
        usleep(20000); if (!other) other = w[16]; T(other == 0, "%s on a queue let the other one past its event: it copied %u before the CPU wrote its data", n[how], other);
        w[1] = 200; P(nvnEventSignal)(&e, NVN_EVENT_SIGNAL_MODE_WRITE, 1); P(nvnQueueFinish)(&queue2); P(nvnQueueFinish)(&queue); T(w[16] == 200, "%s: after the event the other queue copied %u, expected 200", n[how], w[16]);
    }
    // The consumer goes to its queue before the producer goes to the other one
    sy_event(&e, sy_ev(), 4); w[0] = 1; w[16] = 0; sy_begin2(); P(nvnCommandBufferWaitEvent)(&cmd2, &e, NVN_EVENT_WAIT_MODE_GEQUAL_WRAP, 5); P(nvnCommandBufferCopyBufferToBuffer)(&cmd2, a, a + 64, 4, 0); sy_send(&queue2, &cmd2);
    usleep(5000); begin(); P(nvnCommandBufferClearBuffer)(&cmd, a, 4, 2); P(nvnCommandBufferSignalEvent)(&cmd, &e, NVN_EVENT_SIGNAL_MODE_ADD, bottom, 0, 1); sy_send(&queue, &cmd);
    double t = sy_ms(); P(nvnQueueFinish)(&queue2); double ms = sy_ms() - t; P(nvnQueueFinish)(&queue); T(w[16] == 2 && ms < 100, "a wait submitted before its signal on the other queue: copied %u (expected 2) after %.0f ms", w[16], ms);
    // A sync fenced within a command buffer, waited for by the other queue
    w[0] = 1; w[16] = 0; begin(); P(nvnCommandBufferClearBuffer)(&cmd, a, 4, 3); P(nvnCommandBufferFenceSync)(&cmd, &s, all, 0); sy_send(&queue, &cmd); P(nvnQueueWaitSync)(&queue2, &s);
    sy_begin2(); P(nvnCommandBufferCopyBufferToBuffer)(&cmd2, a, a + 64, 4, 0); sy_send(&queue2, &cmd2); P(nvnQueueFinish)(&queue2); T(w[16] == 3, "a queue after another one's sync copied %u, expected 3", w[16]); P(nvnQueueFinish)(&queue);
    // A sync never fenced fails at once, however long the wait (the console's driver)
    NVNsync late; CHECK(P(nvnSyncInitialize)(&late, &dev)); t = sy_ms(); int r = P(nvnSyncWait)(&late, SEC); ms = sy_ms() - t; T(r == NVN_SYNC_WAIT_RESULT_FAILED && ms < 100, "a wait of 1 s for a sync never fenced: result %d after %.0f ms, expected %d at once", r, ms, NVN_SYNC_WAIT_RESULT_FAILED);
    // The same event used frame after frame, as games do: the GPU's signal before its wait still has to reach the CPU, and no wait may run into its time limit
    sy_event(&e, sy_ev(), 0); sy_event(&f, sy_ev(), 0); double worst = 0; int late_n = 0, wrong = 0;
    for (uint32_t k = 1; k <= 6; k++) {
        w[1] = 0; begin(); P(nvnCommandBufferSignalEvent)(&cmd, &e, NVN_EVENT_SIGNAL_MODE_WRITE, bottom, 0, k); P(nvnCommandBufferWaitEvent)(&cmd, &f, NVN_EVENT_WAIT_MODE_EQUAL, k); P(nvnCommandBufferCopyBufferToBuffer)(&cmd, a + 4, a + 8, 4, 0);
        sy_send(&queue, &cmd); t = sy_ms(); if (sy_poll(&e, k, 100) != k) late_n++; w[1] = 1000 + k; P(nvnEventSignal)(&f, NVN_EVENT_SIGNAL_MODE_WRITE, k); P(nvnQueueFinish)(&queue); ms = sy_ms() - t; if (ms > worst) worst = ms; if (w[2] != 1000 + k) wrong++; }
    T(!late_n && !wrong && worst < 100, "the GPU and the CPU answering each other on the same two events 6 times: %d signals not seen in time, %d wrong copies, %.0f ms at worst", late_n, wrong, worst);
    P(nvnSyncFinalize)(&late); P(nvnSyncFinalize)(&s);
}

// ---------- Storage the CPU rewrites, and storage seen as several objects ----------
static NVNtexture *sy_tex(NVNmemoryPool *p, size_t off, NVNformat f, int flags) {
    NVNtexture *t = calloc(1, sizeof *t); NVNtextureBuilder b = {0}; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    P(nvnTextureBuilderSetFlags)(&b, flags); P(nvnTextureBuilderSetSize2D)(&b, 128, 128); P(nvnTextureBuilderSetFormat)(&b, f); if (flags & NVN_TEXTURE_FLAGS_LINEAR) P(nvnTextureBuilderSetStride)(&b, 512);
    P(nvnTextureBuilderSetStorage)(&b, p, (ptrdiff_t)off); CHECK(P(nvnTextureBuilderGetStorageSize)(&b) <= 64 * K); CHECK(P(nvnTextureInitialize)(t, &b)); return t;
}
static uint32_t sy_rgba8(size_t at) { const float *c = (float *)out(at) + 4 * (W * 5 + 5); uint32_t v = 0; for (int i = 0; i < 4; i++) v |= (uint32_t)lrintf(c[i] * 255) << 8 * i; return v; }   // what fetch read of an RGBA8 texture
static void sy_fresh(void) { P(nvnCommandBufferBarrier)(&cmd, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_ORDER_INDIRECT_DATA_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_DESCRIPTOR_BIT); }
static uint32_t sy_look(uint64_t h) { memset(out(0), 0xEE, 8 * K); begin(); sy_fresh(); fetch(S_CSF, h, 0, 0, W, 0); submit(); return sy_rgba8(0); }
static uint32_t sy_word(int b) { return (uint32_t)b * 0x01010101u; }
static size_t sy_room(void) { arena = (arena + 0xFFFF) & ~(size_t)0xFFFF; if (arena + 64 * K > SIZE) arena = O_TEX; size_t r = arena; arena += 64 * K; return r; }
static void sy_draw(NVNtexture *t, float c) { states(); target(t, NULL); quad(S_VS, S_FSF, (float[4]){c, c, c, c}, 16, 0.5f); }

static void g_rewrite(void) {
    static NVNmemoryPool cached; static uint8_t *cm; if (!cm) { CHECK(cm = vka_mem_mapped(M)); NVNmemoryPoolBuilder b = {0}; P(nvnMemoryPoolBuilderSetDevice)(&b, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&b);
        P(nvnMemoryPoolBuilderSetFlags)(&b, NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED); P(nvnMemoryPoolBuilderSetStorage)(&b, cm, M); CHECK(P(nvnMemoryPoolInitialize)(&cached, &b)); }
    for (int c = 0; c < 2; c++) for (int lin = 0; lin < 2; lin++) for (int first = 0; first < 2; first++) {   // first: the texture is used before the CPU writes anything
        const char *n = c ? "a CPU-cached pool with a flush" : "a CPU-uncached pool"; size_t off = c ? (size_t)(lin * 2 + first) * 64 * K : sy_room(); uint8_t *m = (c ? cm : base) + off; memset(m, 0, 64 * K);
        NVNtexture *t = sy_tex(c ? &cached : &pool, off, NVN_FORMAT_RGBA8, lin ? NVN_TEXTURE_FLAGS_LINEAR : 0); uint64_t h = handle(t, NULL, nearest()); if (first) sy_look(h);
        for (int v = 0x11; v <= 0x44; v += 0x11) { memset(m, v, 64 * K); if (c) P(nvnMemoryPoolFlushMappedRange)(&cached, (ptrdiff_t)off, 64 * K); uint32_t g = sy_look(h); T(g == sy_word(v), "%s texture in %s%s: the CPU wrote %#x, sampled %#x", lin ? "linear" : "tiled", n, first ? ", sampled before" : "", sy_word(v), g); }
        P(nvnTextureFinalize)(t); free(t); }
    // Rendered into, then read by the CPU from linear storage
    size_t off = sy_room(); NVNtexture *t = sy_tex(&pool, off, NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET);
    for (int k = 1; k < 4; k++) { begin(); sy_draw(t, (float)(k * 0x22) / 255); submit(); uint32_t g = *(uint32_t *)(base + off + 512 * 9 + 36); T(g == sy_word(k * 0x22), "a linear target drawn %#x holds %#x for the CPU", sy_word(k * 0x22), g); }
    // The CPU writes into a target the GPU drew, and it is sampled
    uint64_t h = handle(t, NULL, nearest()); memset(base + off, 0x77, 64 * K); uint32_t g = sy_look(h); T(g == sy_word(0x77), "a linear target the CPU wrote after a draw: sampled %#x, expected %#x", g, sy_word(0x77)); P(nvnTextureFinalize)(t); free(t);
    off = sy_room(); t = sy_tex(&pool, off, NVN_FORMAT_RGBA8, 0); h = handle(t, NULL, nearest()); begin(); sy_draw(t, 0x22 / 255.f); submit(); g = sy_look(h); T(g == sy_word(0x22), "a tiled target drawn %#x: sampled %#x", sy_word(0x22), g);
    memset(base + off, 0x55, 64 * K); g = sy_look(h); T(g == sy_word(0x55), "a tiled target the CPU wrote after a draw: sampled %#x, expected %#x", g, sy_word(0x55)); P(nvnTextureFinalize)(t); free(t);
    // A CPU write beside the drawn target, or into a small part of it, leaves the picture; also for a new object on the storage after a write beside it
    off = sy_room(); NVNtexture *by = sy_tex(&pool, sy_room(), NVN_FORMAT_RGBA8, 0); sy_look(handle(by, NULL, nearest()));   // (sampled: its pages are protected as the target's are, and a write releases both)
    t = sy_tex(&pool, off, NVN_FORMAT_RGBA8, 0); h = handle(t, NULL, nearest()); begin(); sy_draw(t, 0x22 / 255.f); submit();
    memset(base + off + 64 * K, 0x55, 64 * K); g = sy_look(h); T(g == sy_word(0x22), "a drawn target after a CPU write beside it: sampled %#x, expected %#x", g, sy_word(0x22));
    memset(base + off + 48 * K, 0x55, 8 * K); g = sy_look(h); T(g == sy_word(0x22), "a drawn target after a CPU write into an eighth of it: sampled %#x, expected %#x", g, sy_word(0x22)); P(nvnTextureFinalize)(t); free(t);
    P(nvnTextureFinalize)(by); off = sy_room(); by = sy_tex(&pool, sy_room(), NVN_FORMAT_RGBA8, 0); sy_look(handle(by, NULL, nearest())); t = sy_tex(&pool, off, NVN_FORMAT_RGBA8, 0); h = handle(t, NULL, nearest()); begin(); sy_draw(t, 0x44 / 255.f); submit(); sy_look(h); P(nvnTextureFinalize)(t); free(t); memset(base + off + 64 * K, 0x56, 64 * K);
    t = sy_tex(&pool, off, NVN_FORMAT_RGBA8, 0); g = sy_look(handle(t, NULL, nearest())); T(g == sy_word(0x44), "a texture made again on a drawn target's storage after a CPU write beside it: sampled %#x, expected %#x", g, sy_word(0x44)); P(nvnTextureFinalize)(t); free(t); P(nvnTextureFinalize)(by);
}

// A streamed texture made bigger, as Unreal does it: the GPU copies the small levels in, the CPU writes the big ones over old bytes, in either order. Each level shows its last writer
static NVNtexture *lv_tex(NVNformat f, int layers, uint8_t **m) {
    NVNtexture *t = calloc(1, sizeof *t); NVNtextureBuilder b = {0}; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, layers > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D);
    P(nvnTextureBuilderSetSize3D)(&b, 128, 128, layers); P(nvnTextureBuilderSetFormat)(&b, f); P(nvnTextureBuilderSetLevels)(&b, 8); size_t n = P(nvnTextureBuilderGetStorageSize)(&b), off = sy_room(); CHECK(n <= 512 * K);
    if (off + 512 * K > SIZE) arena = O_TEX, off = sy_room(); arena = off + 512 * K; *m = base + off; memset(*m, 0x99, n); P(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off); CHECK(P(nvnTextureInitialize)(t, &b)); return t;
}
void sub_range(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t lv, uint32_t ly, uint64_t *off, uint64_t *len);   // vka_tex.c
static void lv_cpu(const NVNtexture *t, uint8_t *m, int l, int l1, int layer, int v) {
    const tex_t *x = (const tex_t *)t; for (; l < l1; l++) { uint64_t o, n; sub_range(&x->d, &x->L, (uint32_t)l, (uint32_t)layer, &o, &n); memset(m + o, v, n); }
}
static void lv_gpu(const NVNtexture *t, int l, int l1, int layer, int v) {
    memset(base + O_BUF, v, 64 * K); begin();
    for (; l < l1; l++) { NVNtextureView w; P(nvnTextureViewSetDefaults)(&w); P(nvnTextureViewSetLevels)(&w, l, 1); from_buf(t, &w, 0, 0, layer, 128 >> l, 128 >> l, 1, 0); }
    barrier(); submit();
}
static void lv_look(const NVNtexture *t, int layer, int split, int big, int small, const char *n) {   // levels below split hold big, the others small
    memset(out(0), 0xEE, 4 * K); begin(); sy_fresh(); int ok = 1;
    for (int l = 0; l < 8; l++) { NVNtextureView w; P(nvnTextureViewSetDefaults)(&w); P(nvnTextureViewSetLevels)(&w, l, 1); int s = 128 >> l, e = s < 4 ? s : 4; to_buf(t, &w, s - e, s - e, layer, e, e, 1, (size_t)l * 256); }
    submit(); for (int l = 0; l < 8; l++) ok &= *out((size_t)l * 256) == sy_word(l < split ? big : small);
    T(ok, "%s, layer %d: levels %#x %#x %#x %#x %#x %#x %#x %#x, expected %d of %#x, then %#x", n, layer, *out(0), *out(256), *out(512), *out(768), *out(1024), *out(1280), *out(1536), *out(1792), split, sy_word(big), sy_word(small));
}
static void g_levels(void) {
    for (int c = 0; c < 2; c++) {
        NVNformat f = c ? NVN_FORMAT_BPTC_UNORM : NVN_FORMAT_RGBA8; uint8_t *m; NVNtexture *t = lv_tex(f, 1, &m);
        lv_gpu(t, 3, 8, 0, 0x22); lv_cpu(t, m, 0, 3, 0, 0x33); lv_look(t, 0, 3, 0x33, 0x22, "the GPU copied the small levels, then the CPU wrote the big ones");
        uint64_t o, n; const tex_t *x = (const tex_t *)t; sub_range(&x->d, &x->L, 0, 0, &o, &n);
        memset(m + o + 256, 0x77, 256); memset(out(0), 0xEE, K); begin(); sy_fresh(); to_buf(t, NULL, 8, 0, 0, 4, 4, 1, 0); submit();   // (between the samples; texels 8 to 15 of the first rows)
        T(*out(0) == sy_word(0x77), "the CPU wrote a later piece of a level, 256 bytes: %#x, expected %#x", *out(0), sy_word(0x77));
        memset(m + o + n * 3 / 4, 0x44, n / 4);
        memset(out(0), 0xEE, K); begin(); sy_fresh(); to_buf(t, NULL, 124, 124, 0, 4, 4, 1, 0); submit(); T(*out(0) == sy_word(0x44), "the CPU wrote a quarter of a level it had written before: %#x, expected %#x", *out(0), sy_word(0x44));
        P(nvnTextureFinalize)(t); free(t);
        t = lv_tex(f, 1, &m); lv_cpu(t, m, 0, 3, 0, 0x33); lv_gpu(t, 3, 8, 0, 0x22); lv_look(t, 0, 3, 0x33, 0x22, "the CPU wrote the big levels, then the GPU copied the small ones");
        lv_cpu(t, m, 5, 6, 0, 0x99); uint64_t o5, n5; const tex_t *y = (const tex_t *)t; sub_range(&y->d, &y->L, 5, 0, &o5, &n5); memset(m + o5 + 16, 0x77, 48); memset(out(0), 0xEE, K); begin(); sy_fresh();
        { NVNtextureView w; P(nvnTextureViewSetDefaults)(&w); P(nvnTextureViewSetLevels)(&w, 5, 1); to_buf(t, &w, 0, 0, 0, 4, 4, 1, 0); } submit(); T(*out(0) == sy_word(0x99), "the CPU wrote part of a small level past its first 16 bytes: its start reads %#x, expected %#x", *out(0), sy_word(0x99));
        lv_gpu(t, 1, 2, 0, 0x55); lv_cpu(t, m, 0, 8, 0, 0x66); lv_look(t, 0, 8, 0x66, 0, "the CPU wrote every level after the GPU's copies"); P(nvnTextureFinalize)(t); free(t);
        // The memory's last user still writes it as a buffer: in the submission of the copies, or after them. Levels the CPU writes later arrive all the same
        for (int late = 0; late < 2; late++) {
            t = lv_tex(f, 1, &m); x = (const tex_t *)t; sub_range(&x->d, &x->L, 2, 0, &o, &n); if (late) { lv_gpu(t, 3, 8, 0, 0x22); begin(); }
            else { memset(base + O_BUF, 0x22, 64 * K); begin(); }
            P(nvnCommandBufferClearBuffer)(&cmd, (uintptr_t)m, (o + n) & ~(uint64_t)3, 0x88888888);
            for (int l = 3; l < 8 && !late; l++) { NVNtextureView w; P(nvnTextureViewSetDefaults)(&w); P(nvnTextureViewSetLevels)(&w, l, 1); from_buf(t, &w, 0, 0, 0, 128 >> l, 128 >> l, 1, 0); }
            barrier(); submit(); const char *n2 = late ? "a buffer write landed after the GPU copied the small levels" : "a buffer write was under way while the GPU copied the small levels";
            lv_look(t, 0, 3, 0x88, 0x22, n2); lv_cpu(t, m, 0, 3, 0, 0x33); lv_look(t, 0, 3, 0x33, 0x22, n2);
            lv_cpu(t, m, 1, 2, 0, 0x33); lv_gpu(t, 3, 4, 0, 0x22); lv_look(t, 0, 3, 0x33, 0x22, n2); P(nvnTextureFinalize)(t); free(t);
        }
        t = lv_tex(f, 2, &m); lv_gpu(t, 0, 8, 1, 0x22); lv_cpu(t, m, 0, 8, 0, 0x33); lv_look(t, 0, 8, 0x33, 0, "the GPU copied one layer, the CPU wrote the other"); lv_look(t, 1, 0, 0, 0x22, "the GPU copied one layer, the CPU wrote the other");
        P(nvnTextureFinalize)(t); free(t);
    }
}

static void g_alias(void) {
    static const struct { const char *n; int f, flags; } B[] = {{"the same format", NVN_FORMAT_RGBA8, 0}, {"another format of the same size", NVN_FORMAT_R32UI, 0}, {"a compressible texture", NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_COMPRESSIBLE}};
    for (int i = 0; i < 3; i++) for (int order = 0; order < 2; order++) {   // order: the second object is made and sampled before the draw
        size_t off = sy_room(); memset(base + off, 0x11, 64 * K); NVNtexture *a = sy_tex(&pool, off, NVN_FORMAT_RGBA8, B[i].flags), *b = NULL; uint64_t hb = 0; int u = B[i].f == NVN_FORMAT_R32UI;
        if (order) { b = sy_tex(&pool, off, B[i].f, B[i].flags); hb = handle(b, NULL, nearest()); begin(); fetch(u ? S_CSU : S_CSF, hb, 0, 0, W, 0); submit(); }
        for (int k = 1; k < 4; k++) { begin(); sy_draw(a, (float)(k * 0x22) / 255); sy_fresh(); if (!b) { b = sy_tex(&pool, off, B[i].f, B[i].flags); hb = handle(b, NULL, nearest()); }
            memset(out(0), 0xEE, 8 * K); fetch(u ? S_CSU : S_CSF, hb, 0, 0, W, 0); submit(); uint32_t g = u ? out(0)[4 * (W * 5 + 5)] : sy_rgba8(0);
            begin(); fetch(u ? S_CSU : S_CSF, hb, 0, 0, W, 0); submit(); uint32_t g2 = u ? out(0)[4 * (W * 5 + 5)] : sy_rgba8(0);
            T(g == sy_word(k * 0x22) && g2 == g, "a target drawn %#x, sampled through a second texture of %s on its storage%s: %#x, in the next submission %#x", sy_word(k * 0x22), B[i].n, order ? " (sampled before)" : "", g, g2); }
        P(nvnTextureFinalize)(a); P(nvnTextureFinalize)(b); free(a); free(b); }
    // Buffer commands onto a texture's storage, then the texture sampled; and the other way
    for (int how = 0; how < 3; how++) for (int used = 0; used < 3; used++) for (int lin = 0; lin < 2; lin++) {
        static const char *const n[] = {"ClearBuffer", "CopyBufferToBuffer", "a copy from a texture to the buffer"}, *const un[] = {"never used", "sampled before", "drawn before"};
        size_t off = sy_room(); memset(base + off, 0x11, 64 * K); NVNtexture *t = sy_tex(&pool, off, NVN_FORMAT_RGBA8, lin ? NVN_TEXTURE_FLAGS_LINEAR : 0), *s = NULL; uint64_t h = handle(t, NULL, nearest()); uintptr_t at = (uintptr_t)(base + off);
        if (used == 1) sy_look(h); if (used == 2) { if (lin) { P(nvnTextureFinalize)(t); free(t); continue; } begin(); sy_draw(t, 0x99 / 255.f); submit(); }
        memset(base + O_BUF, 0x66, 64 * K); memset(out(0), 0xEE, 8 * K); if (how == 2) { size_t o = sy_room(); memset(base + o, 0x66, 64 * K); s = sy_tex(&pool, o, NVN_FORMAT_RGBA8, 0); }
        begin(); if (how == 0) P(nvnCommandBufferClearBuffer)(&cmd, at, 64 * K, 0x66666666); else if (how == 1) P(nvnCommandBufferCopyBufferToBuffer)(&cmd, (uintptr_t)(base + O_BUF), at, 64 * K, 0);
        else { NVNcopyRegion r = {0, 0, 0, 128, 128, 1}; P(nvnCommandBufferCopyTextureToBuffer)(&cmd, s, NULL, &r, at, 0); }
        sy_fresh(); fetch(S_CSF, h, 0, 0, W, 0); submit(); uint32_t g = sy_rgba8(0); uint32_t g2 = sy_look(h); T(g == 0x66666666 && g2 == g, "%s onto the storage of a %s texture %s: sampled %#x, in the next submission %#x, expected 0x66666666", n[how], lin ? "linear" : "tiled", un[used], g, g2);
        P(nvnTextureFinalize)(t); free(t); if (s) { P(nvnTextureFinalize)(s); free(s); } }
    size_t off = sy_room(); NVNtexture *t = sy_tex(&pool, off, NVN_FORMAT_RGBA8, 0); memset(out(0), 0xEE, 64 * K); begin(); sy_draw(t, 0x88 / 255.f); sy_fresh(); P(nvnCommandBufferCopyBufferToBuffer)(&cmd, (uintptr_t)(base + off), (uintptr_t)out(0), 64 * K, 0); submit();
    T(out(0)[1000] == 0x88888888, "a buffer copy from the storage of a target drawn 0x88888888 read %#x", out(0)[1000]);
    // The object finalized and made again on the storage, with other texels or another format
    uint64_t h = handle(t, NULL, nearest()); sy_look(h); P(nvnTextureFinalize)(t); memset(base + off, 0x33, 64 * K); free(t); t = sy_tex(&pool, off, NVN_FORMAT_RGBA8, 0); uint32_t g = sy_look(handle(t, NULL, nearest())); T(g == sy_word(0x33), "a texture made again on its storage with other texels: sampled %#x, expected 0x33333333", g); P(nvnTextureFinalize)(t); free(t);
}

// What the CPU writes before it answers, read by work after the wait: indirect arguments (quads: converted ahead of the pass), constants and texels. The same event each time, so that
// from the second time on the replay records past the wait while the CPU has not answered yet
static void g_answer(void) {
    NVNevent e, f; NVNtexture *t = rt32(), *x = TEX(NVN_FORMAT_RGBA8); uint8_t *tm = (uint8_t *)(uintptr_t)P(nvnTextureGetTextureAddress)(x); uint64_t xh = handle(x, NULL, nearest());
    float *v = (float *)(base + O_BUF); static const float q[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}}; for (int i = 0; i < 4; i++) { v[4 * i] = q[i][0]; v[4 * i + 1] = q[i][1]; v[4 * i + 2] = 0; v[4 * i + 3] = 1; }
    uint32_t *arg = (uint32_t *)(base + O_SY + 256); const uintptr_t ind = (uintptr_t)arg, u = ind + 256; sy_event(&e, sy_ev(), 0); sy_event(&f, sy_ev(), 1);
    for (uint32_t k = 1; k <= 4; k++) {
      for (int i = 0; i < 2; i++) { arg[4 * i] = i ? 0 : 4; arg[4 * i + 1] = 1; arg[4 * i + 2] = arg[4 * i + 3] = 0; } for (int c = 0; c < 4; c++) ((float *)u)[c] = 0.5f; memset(out(16 * K), 0xEE, K);
      begin(); P(nvnCommandBufferWaitEvent)(&cmd, &f, NVN_EVENT_WAIT_MODE_EQUAL, 1); states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f);
      P(nvnCommandBufferBindUniformBuffer)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, u, 256); attr_state(NVN_FORMAT_RGBA32F, 16, (uintptr_t)v, 64);
      P(nvnCommandBufferSetScissor)(&cmd, 0, 0, 1, H); P(nvnCommandBufferDrawArraysIndirect)(&cmd, NVN_DRAW_PRIMITIVE_QUADS, ind); P(nvnCommandBufferWaitEvent)(&cmd, &e, NVN_EVENT_WAIT_MODE_EQUAL, k);
      P(nvnCommandBufferSetScissor)(&cmd, 1, 0, 1, H); P(nvnCommandBufferDrawArraysIndirect)(&cmd, NVN_DRAW_PRIMITIVE_QUADS, ind + 16);
      // another part of the same constants set inline while the pass is open: the rest is still the CPU's to write
      P(nvnCommandBufferUpdateUniformBuffer)(&cmd, u, 256, 128, 16, q); P(nvnCommandBufferSetScissor)(&cmd, 2, 0, 1, H); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_QUADS, 0, 4); P(nvnCommandBufferSetScissor)(&cmd, 0, 0, W, H); read_rt(t, 0);
      sy_fresh(); fetch(S_CSF, xh, 0, 0, W, 16 * K); sy_send(&queue, &cmd);
      usleep(20000); arg[4] = 4; for (int c = 0; c < 4; c++) ((float *)u)[c] = (float)k; memset(tm, (int)(0x20 * k), W * H * 4); P(nvnEventSignal)(&e, NVN_EVENT_SIGNAL_MODE_WRITE, k); P(nvnQueueFinish)(&queue);
      float g = px(0, 1, 5)[0]; T(g == (float)k, "answer %u: the indirect quads after the wait drew %g, expected %u (arguments and constants the CPU wrote before it)", k, g, k);
      g = px(0, 2, 5)[0]; T(g == (float)k, "answer %u: a draw after an inline update of other bytes of its constants drew %g, expected %u (the CPU wrote them before its answer)", k, g, k);
      T(sy_rgba8(16 * K) == sy_word(0x20 * (int)k), "answer %u%s holds %#x, expected %#x", k, k < 3 ? ": the texture read after the wait" : ", recorded ahead of it: the texture read after the wait", sy_rgba8(16 * K), sy_word(0x20 * (int)k)); }
    free(t); free(x);
}

// The GPU time a game reads from two timestamp reports of a frame, with a wait for the other queue between them. With "Hold full resolution" on (hle_oe.c dm_auto_hold) it has to look
// short however the frame was cut, or the game's own dynamic resolution shrinks the scene; without it, it is the real time
void nxhost_env_changed(void);
static void gt_hold(int on) { setenv("DM_VK_TS_PCT", on ? "100" : "99", 1); nxhost_env_changed(); }   // (main sets DM_SCENE_HOLD=1; any share but 100 turns the hold off)
static double gt_first, gt_last;   // (ms)
static double gt_frame(int cut) {   // -> ms between the frame's first and last report
    static uint64_t frame = 1000; uint64_t *r = (uint64_t *)(base + O_SY + 256); memset(r, 0, 32); NVNevent e, f; sy_event(&e, sy_ev(), 0); sy_event(&f, sy_ev(), 0); const uintptr_t a = O_SY + 512 + (uintptr_t)base; mtl_set_frame(++frame);
    begin(); P(nvnCommandBufferClearBuffer)(&cmd, a, 4, 1); P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_TIMESTAMP_TOP, (uintptr_t)r);
    if (cut == 1) {   // (a signal before the wait: without one the submission waits whole, before its first report)
        P(nvnCommandBufferSignalEvent)(&cmd, &f, NVN_EVENT_SIGNAL_MODE_WRITE, NVN_EVENT_SIGNAL_LOCATION_BOTTOM, 0, 1); P(nvnCommandBufferWaitEvent)(&cmd, &e, NVN_EVENT_WAIT_MODE_EQUAL, 1);
    } else if (cut == 2) { sy_send(&queue, &cmd); usleep(60000); begin(); }
    P(nvnCommandBufferClearBuffer)(&cmd, a + 4, 4, 2); P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_TIMESTAMP, (uintptr_t)(r + 2)); sy_send(&queue, &cmd);
    if (cut == 1) { usleep(60000); sy_begin2(); P(nvnCommandBufferSignalEvent)(&cmd2, &e, NVN_EVENT_SIGNAL_MODE_WRITE, NVN_EVENT_SIGNAL_LOCATION_BOTTOM, 0, 1); sy_send(&queue2, &cmd2); }
    P(nvnQueueFinish)(&queue); gt_first = (double)P(nvnDeviceGetTimestampInNanoseconds)(&dev, (NVNcounterData *)r) / 1e6; gt_last = (double)P(nvnDeviceGetTimestampInNanoseconds)(&dev, (NVNcounterData *)(r + 2)) / 1e6; return gt_last - gt_first;
}
static void g_gputime(void) {
    static const char *const how[] = {"in one piece", "cut at a wait for the other queue", "in two submissions"}; sy_two(); gt_frame(0);
    for (int c = 0; c < 3; c++) {
        gt_hold(0); double real = gt_frame(c); gt_hold(1); double held = gt_frame(c), f1 = gt_first, l1 = gt_last, t0 = (double)P(nvnDeviceGetCurrentTimestampInNanoseconds)(&dev) / 1e6, again = gt_frame(c);
        T(gt_last - t0 >= (c ? 50 : 0), "a frame %s with the resolution held: the game reads its end %.1f ms after its start on the game's clock, expected the real time (its steps per frame)", how[c], gt_last - t0);
        T(real >= (c ? 50 : 0) && real < 500, "a frame %s: the game reads %.1f ms of GPU time, expected %s", how[c], real, c ? "at least the 60 ms pause" : "a time");
        T(held >= 0 && held <= 4.01 && again >= 0 && again <= 4.01, "a frame %s with the resolution held: the game reads %.1f and %.1f ms of GPU time, expected at most 4", how[c], held, again);
        T(gt_first >= l1 && gt_first - f1 >= (c ? 50 : 0), "a frame %s with the resolution held: the next one starts %.1f ms after its start and %.1f ms after its end, expected the real time", how[c], gt_first - f1, gt_first - l1);
    }
}

// ---------- Buffers rewritten between uses ----------
static void g_reuse(void) {
    const uintptr_t u = (uintptr_t)(base + O_SY), src = (uintptr_t)(base + O_BUF); NVNtexture *t = rt32(); const int N = 16;
    for (int how = 0; how < 3; how++) {   // each draw covers one column with the constants the buffer holds then
        static const char *const n[] = {"UpdateUniformBuffer", "CopyBufferToBuffer", "ClearBuffer"}; float *f = (float *)(base + O_BUF); for (int i = 0; i < N * 64; i++) f[i] = (float)(i / 64 + 1);
        begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); P(nvnCommandBufferBindUniformBuffer)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, u, 256);
        for (int i = 0; i < N; i++) { union { float f; uint32_t u; } v = {(float)(i + 1)}; if (how == 0) P(nvnCommandBufferUpdateUniformBuffer)(&cmd, u, 256, 0, 16, f + 64 * i); else { sy_fresh(); if (how == 1) P(nvnCommandBufferCopyBufferToBuffer)(&cmd, src + 256 * (size_t)i, u, 256, 0); else P(nvnCommandBufferClearBuffer)(&cmd, u, 256, v.u); sy_fresh(); }
            P(nvnCommandBufferSetScissor)(&cmd, i, 0, 1, H); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); }
        P(nvnCommandBufferSetScissor)(&cmd, 0, 0, W, H); read_rt(t, 0); submit(); int bad = -1; for (int i = 0; i < N && bad < 0; i++) if (px(0, i, 5)[0] != (float)(i + 1)) bad = i; T(bad < 0, "constants rewritten by %s between draws: draw %d used %g, expected %d", n[how], bad, bad < 0 ? 0 : px(0, bad, 5)[0], bad + 1); }
    // The same from the CPU between submissions, without waiting for anything but the last one's sync
    for (int i = 0; i < N; i++) { for (int c = 0; c < 4; c++) ((float *)u)[c] = (float)(i + 20); begin(); states(); target(t, NULL); P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); P(nvnCommandBufferBindUniformBuffer)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, u, 256);
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, 0); submit(); float g = px(0, 5, 5)[0]; T(g == (float)(i + 20), "constants the CPU rewrote after the last submission: %g, expected %d", g, i + 20); }
    // Vertices and indirect arguments the GPU copies in place between draws: a strip over column i
    float *vb = (float *)(base + O_BUF); const uintptr_t v = u + 4 * K, ind = u + 8 * K; for (int i = 0; i < N; i++) for (int k = 0; k < 4; k++) { float *p = vb + 16 * i + 4 * k; p[0] = (float)(i + (k & 1)) / N; p[1] = (float)(k >> 1); p[2] = 0; p[3] = 1; }
    uint32_t *args = (uint32_t *)(base + O_BUF + 64 * K); for (int i = 0; i < N; i++) { args[4 * i] = i % 2 ? 4 : 0; args[4 * i + 1] = 1; args[4 * i + 2] = args[4 * i + 3] = 0; }
    begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); attr_state(NVN_FORMAT_RGBA32F, 16, v, 64);
    for (int i = 0; i < N; i++) { sy_fresh(); P(nvnCommandBufferCopyBufferToBuffer)(&cmd, (uintptr_t)(vb + 16 * i), v, 64, 0); P(nvnCommandBufferCopyBufferToBuffer)(&cmd, (uintptr_t)(args + 4 * i), ind, 16, 0); sy_fresh(); P(nvnCommandBufferDrawArraysIndirect)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, ind); }
    read_rt(t, 0); submit(); int bad = -1; for (int i = 0; i < N && bad < 0; i++) if (px(0, i, 5)[0] != (float)(i % 2)) bad = i; T(bad < 0, "vertices and indirect counts copied in place between draws: column %d is %g, expected %d", bad, bad < 0 ? 0 : px(0, bad, 5)[0], bad % 2); free(t);
}

// A buffer texture a shader reads as a 2D image (rows of 16384 texels), rewritten by the CPU between submissions of one frame
static void g_buftex(void) {
    mtl_set_frame(50); NVNtexture *b = TEX(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_BUFFER, .w = W); uint32_t *m = (uint32_t *)(uintptr_t)P(nvnTextureGetTextureAddress)(b); uint64_t h = handle(b, NULL, nearest());
    for (int i = 0; i < 4; i++) {
        for (int x = 0; x < W; x++) m[x] = sy_word(0x20 + 16 * i + x);
        memset(out(0), 0xEE, K); begin(); sy_fresh(); fetch(S_CSD, h, 0, 0, W, 0); submit();
        float g = ((float *)out(0))[4 * 5]; T(near(g, (0x25 + 16 * i) / 255.f, 1e-3f), "a buffer texture read as an image after CPU write %d of the frame: %g, expected %g", i, g, (0x25 + 16 * i) / 255.f); }
    free(b);
}

// ---------- Virtual pools ----------
typedef struct { NVNmemoryPool *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, pad; } sy_map;   // (nvn.h leaves the request opaque; hle_nvn.c map_req)
static void g_virtual(void) {
    const size_t PG = 64 * K; static NVNmemoryPool ph, vp; uint8_t *pm = vka_mem_mapped(M); CHECK(pm); NVNmemoryPoolBuilder b = {0}; P(nvnMemoryPoolBuilderSetDevice)(&b, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&b);
    P(nvnMemoryPoolBuilderSetFlags)(&b, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED | NVN_MEMORY_POOL_FLAGS_PHYSICAL); P(nvnMemoryPoolBuilderSetStorage)(&b, pm, M); CHECK(P(nvnMemoryPoolInitialize)(&ph, &b));
    P(nvnMemoryPoolBuilderSetFlags)(&b, NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED | NVN_MEMORY_POOL_FLAGS_VIRTUAL); P(nvnMemoryPoolBuilderSetStorage)(&b, NULL, 2 * M); CHECK(P(nvnMemoryPoolInitialize)(&vp, &b));
    for (int i = 0; i < 16; i++) memset(pm + PG * i, 0x10 + i, PG); const uintptr_t va = (uintptr_t)P(nvnMemoryPoolGetBufferAddress)(&vp); T(va != 0, "a virtual pool has no address"); if (!va) return;
#define MAP(voff, p, poff, n) do { sy_map r = {p, poff, voff, n}; T(P(nvnMemoryPoolMapVirtual)(&vp, 1, (NVNmappingRequest *)&r), "mapping %#zx onto page %d fails", (size_t)(voff), (int)((poff) / PG)); } while (0)
#define VREAD(voff, want, ...) do { memset(out(0), 0xEE, 64); begin(); sy_fresh(); P(nvnCommandBufferCopyBufferToBuffer)(&cmd, va + (voff), (uintptr_t)out(0), 64, 0); submit(); T(out(0)[3] == (want), "virtual pool, buffer copy %s: %#x, expected %#x", __VA_ARGS__, out(0)[3], (uint32_t)(want)); } while (0)
#define VSAMP(want, ...) do { uint32_t g_ = sy_look(h); T(g_ == (want), "virtual pool, texture %s: %#x, expected %#x", __VA_ARGS__, g_, (uint32_t)(want)); } while (0)
    NVNtexture *t = sy_tex(&vp, 0, NVN_FORMAT_RGBA8, 0); uint64_t h = handle(t, NULL, nearest());
    MAP(0, &ph, 2 * PG, PG); MAP(PG, &ph, 5 * PG, PG); VSAMP(0x12121212, "on its first page"); VREAD(PG, 0x15151515, "of a mapped page"); VREAD(0, 0x12121212, "of the texture's page");
    MAP(0, &ph, 3 * PG, PG); MAP(PG, &ph, 6 * PG, PG); VSAMP(0x13131313, "after its page moved"); VREAD(PG, 0x16161616, "after the page moved");
    memset(pm + 3 * PG, 0x71, PG); memset(pm + 6 * PG, 0x72, PG); VSAMP(0x71717171, "after the CPU wrote the page"); VREAD(PG, 0x72727272, "after the CPU wrote the page");
    MAP(PG, NULL, 0, PG); VREAD(PG, 0, "of an unmapped page"); MAP(0, NULL, 0, PG); VSAMP(0, "without pages");
    // Two addresses for one page: written through one, read through the other and by the CPU
    MAP(4 * PG, &ph, 7 * PG, PG); MAP(6 * PG, &ph, 7 * PG, PG); begin(); P(nvnCommandBufferClearBuffer)(&cmd, va + 4 * PG, PG, 0x5A5A5A5A); submit(); VREAD(6 * PG, 0x5A5A5A5A, "through a page's second address"); T(((uint32_t *)(pm + 7 * PG))[9] == 0x5A5A5A5A, "virtual pool: the CPU reads %#x where the GPU wrote 0x5a5a5a5a", ((uint32_t *)(pm + 7 * PG))[9]);
    // A range over two pages that are apart in the physical pool, written across the seam
    MAP(8 * PG, &ph, 12 * PG, PG); MAP(9 * PG, &ph, 9 * PG, PG); begin(); P(nvnCommandBufferClearBuffer)(&cmd, va + 9 * PG - 256, 512, 0x3C3C3C3C); submit(); T(*(uint32_t *)(pm + 13 * PG - 4) == 0x3C3C3C3C && *(uint32_t *)(pm + 9 * PG) == 0x3C3C3C3C && *(uint32_t *)(pm + 13 * PG) == 0x1D1D1D1D, "virtual pool: a write over two pages reached %#x, %#x and what lies behind the first %#x", *(uint32_t *)(pm + 13 * PG - 4), *(uint32_t *)(pm + 9 * PG), *(uint32_t *)(pm + 13 * PG));
    // A buffer texture and a shader's constants in virtual pages: alone on a page, after the page moved, and over two pages that are apart in the physical pool
    {   NVNtexture *bt = calloc(1, sizeof *bt), *rt = rt32(); NVNtextureBuilder tb = {0}; P(nvnTextureBuilderSetDevice)(&tb, &dev); P(nvnTextureBuilderSetDefaults)(&tb); P(nvnTextureBuilderSetTarget)(&tb, NVN_TEXTURE_TARGET_BUFFER);
        P(nvnTextureBuilderSetSize1D)(&tb, W); P(nvnTextureBuilderSetFormat)(&tb, NVN_FORMAT_RGBA8); P(nvnTextureBuilderSetStorage)(&tb, &vp, 20 * PG); CHECK(P(nvnTextureInitialize)(bt, &tb)); uint64_t bh = handle(bt, NULL, nearest());
        for (int i = 0; i < 2; i++) {
            const int pg = i ? 1 : 14; MAP(20 * PG, &ph, pg * PG, PG); for (int k = 0; k < 64; k++) ((float *)(pm + pg * PG + 4 * K))[k] = 7.f + i; memset(pm + pg * PG, 0x31 + i, K);
            memset(out(0), 0xEE, K); begin(); sy_fresh(); fetch(S_CSB, bh, 0, 0, W, 0); submit(); float g = ((float *)out(0))[4 * 5]; T(near(g, (0x31 + i) / 255.f, 1e-3f), "virtual pool, buffer texture on page %d: %g, expected %g", pg, g, (0x31 + i) / 255.f);
            memset(out(0), 0xEE, K); begin(); sy_fresh(); fetch(S_CSD, bh, 0, 0, W, 0); submit(); g = ((float *)out(0))[4 * 5]; T(near(g, (0x31 + i) / 255.f, 1e-3f), "virtual pool, buffer texture read as an image on page %d: %g, expected %g", pg, g, (0x31 + i) / 255.f);
#define VCONST(at, size, want, ...) do { begin(); sy_fresh(); states(); target(rt, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); P(nvnCommandBufferBindUniformBuffer)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, va + (at), size); \
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(rt, 0); submit(); T(px(0, 5, 5)[0] == (want), "virtual pool, constants %s: %g, expected %g", __VA_ARGS__, px(0, 5, 5)[0], (double)(want)); } while (0)
            VCONST(20 * PG + 4 * K, 256, 7.f + i, i ? "after their page moved" : "on one page"); }
        MAP(21 * PG, &ph, 4 * PG, PG); for (int k = 0; k < 64; k++) ((float *)(pm + 2 * PG - 256))[k] = 11; VCONST(21 * PG - 256, 512, 11.f, "over two pages");
        begin(); P(nvnCommandBufferUpdateUniformBuffer)(&cmd, va + 20 * PG + 4 * K, 256, 0, 16, (float[4]){13, 13, 13, 13}); submit(); VCONST(20 * PG + 4 * K, 256, 13.f, "updated by a command");
#undef VCONST
        P(nvnTextureFinalize)(bt); free(bt); free(rt); }
    // A target drawn, its pages kept, seen by another texture on the same pages
    MAP(0, &ph, 10 * PG, PG); MAP(16 * PG, &ph, 10 * PG, PG); NVNtexture *o = sy_tex(&vp, 16 * PG, NVN_FORMAT_RGBA8, 0); begin(); sy_draw(o, 0x44 / 255.f); submit(); VSAMP(0x44444444, "sampled where another virtual address was drawn");
    P(nvnTextureFinalize)(o); P(nvnTextureFinalize)(t); free(o); free(t); P(nvnMemoryPoolFinalize)(&vp); P(nvnMemoryPoolFinalize)(&ph);
#undef MAP
#undef VREAD
#undef VSAMP
}
