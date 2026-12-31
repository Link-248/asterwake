// More groups of t_vk_nvn.c: calls most games use that the picture groups leave out. Every input is chosen so that the call left out, or its argument ignored, gives another result
// (t_vk_nvn drops a call by name: T_DROP)

static float at16(int i) { return ((float)i + 0.5f) / W; }   // the middle of column i, and of row H - 1 - i, as an attribute under vs_const(-1, -1, 2, 2)
static int lit(size_t at, int x, int y) { return px(at, x, H - 1 - y)[0] != 0; }
static void points(NVNtexture *t, uintptr_t v, int divisor) {   // one point an instance or vertex, at the vertex buffer's position
    states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16);
    attr_state(NVN_FORMAT_RG32F, 8, v, 256); NVNvertexStreamState s; P(nvnVertexStreamStateSetDefaults)(&s); P(nvnVertexStreamStateSetStride)(&s, 8); P(nvnVertexStreamStateSetDivisor)(&s, divisor); P(nvnCommandBufferBindVertexStreamState)(&cmd, 1, &s);
}
static void g_draws(void) {   // vertex i is the point (i, i / 2): which points are lit says which vertices were read
    NVNtexture *t = rt32(); float *v = (float *)(base + O_VTX); for (int i = 0; i < 16; i++) { v[2 * i] = at16(i); v[2 * i + 1] = at16(i / 2); }
    uint8_t *ix = base + O_VTX + 4 * K; for (int i = 0; i < 4; i++) { ix[i] = (uint8_t)(3 - i); ((uint16_t *)(ix + 64))[i] = (uint16_t)(i + 1); ((uint32_t *)(ix + 128))[i] = (uint32_t)(2 * i); }
    uintptr_t a = (uintptr_t)v, x = (uintptr_t)ix; const NVNdrawPrimitive PT = NVN_DRAW_PRIMITIVE_POINTS; static const struct { const char *n; uint32_t want; } C[] = {
        {"DrawElementsBaseVertex, bytes 3 2 1 0 from vertex 5", 0x1E0}, {"DrawElementsBaseVertex, shorts 1 to 4 from vertex 0", 0x1E}, {"DrawElementsInstanced, 3 instances of one index, divisor 1, from instance 4", 0x70},
        {"DrawElementsInstanced, 4 instances, divisor 2", 0x3}, {"DrawArraysInstanced, 5 instances, divisor 1, from instance 2", 0x7C}, {"DrawElementsInstanced, words 0 2 4 6, 1 instance from vertex 1", 0xAA}, {"DrawArraysInstanced, 3 instances, divisor 0", 0x40}};
    begin(); for (int i = 0; i < 7; i++) { points(t, a, (const int[]){0, 0, 1, 2, 1, 0, 0}[i]); switch (i) {
        case 0: P(nvnCommandBufferDrawElementsBaseVertex)(&cmd, PT, NVN_INDEX_TYPE_UNSIGNED_BYTE, 4, x, 5); break; case 1: P(nvnCommandBufferDrawElementsBaseVertex)(&cmd, PT, NVN_INDEX_TYPE_UNSIGNED_SHORT, 4, x + 64, 0); break;
        case 2: P(nvnCommandBufferDrawElementsInstanced)(&cmd, PT, NVN_INDEX_TYPE_UNSIGNED_SHORT, 1, x + 64, 0, 4, 3); break; case 3: P(nvnCommandBufferDrawElementsInstanced)(&cmd, PT, NVN_INDEX_TYPE_UNSIGNED_INT, 1, x + 128, 0, 0, 4); break;
        case 4: P(nvnCommandBufferDrawArraysInstanced)(&cmd, PT, 0, 1, 2, 5); break; case 5: P(nvnCommandBufferDrawElementsInstanced)(&cmd, PT, NVN_INDEX_TYPE_UNSIGNED_INT, 4, x + 128, 1, 0, 1); break; case 6: P(nvnCommandBufferDrawArraysInstanced)(&cmd, PT, 6, 1, 0, 3); }
        read_rt(t, (size_t)i * 4 * K); }
    submit(); for (int i = 0; i < 7; i++) { if (i == 3 && !V.divisor) { g_limits++; printf("LIMIT an instance divisor over 1: not on this driver\n"); continue; } uint32_t got = 0; for (int k = 0; k < 16; k++) got |= (uint32_t)lit((size_t)i * 4 * K, k, k / 2) << k; T(got == C[i].want && covered((size_t)i * 4 * K) == __builtin_popcount(C[i].want), "%s: vertices %#x, expected %#x", C[i].n, got, C[i].want); }
    // BindVertexBuffers: the second range of a list bound from buffer 0 on is buffer 1, which the attribute reads
    begin(); points(t, a, 0); { NVNbufferRange r[2] = {{a, 64}, {a + 64, 64}}; NVNvertexAttribState s; P(nvnVertexAttribStateSetDefaults)(&s); P(nvnVertexAttribStateSetFormat)(&s, NVN_FORMAT_RG32F, 0); P(nvnVertexAttribStateSetStreamIndex)(&s, 1); P(nvnCommandBufferBindVertexAttribState)(&cmd, 1, &s);
        NVNvertexStreamState st[2]; for (int i = 0; i < 2; i++) { P(nvnVertexStreamStateSetDefaults)(&st[i]); P(nvnVertexStreamStateSetStride)(&st[i], 8); } P(nvnCommandBufferBindVertexStreamState)(&cmd, 2, st); P(nvnCommandBufferBindVertexBuffers)(&cmd, 0, 2, r); }
    P(nvnCommandBufferDrawArrays)(&cmd, PT, 0, 2); read_rt(t, 0); submit(); T(lit(0, 8, 4) && lit(0, 9, 4) && covered(0) == 2, "BindVertexBuffers of two: %d points, (8, 4) %d, (9, 4) %d", covered(0), lit(0, 8, 4), lit(0, 9, 4)); free(t);
}
static void g_depthstate(void) {   // what a draw at depth 0.25 stores
    NVNtexture *c = rt32(), *z = TEX(NVN_FORMAT_DEPTH32F, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); const float one[4] = {1, 1, 1, 1}; float got[6]; begin();
    for (int i = 0; i < 6; i++) { states(); target(c, z); P(nvnCommandBufferClearDepthStencil)(&cmd, 1, 1, 0, 0); NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetDepthTestEnable)(&d, 1); P(nvnDepthStencilStateSetDepthWriteEnable)(&d, 1); P(nvnDepthStencilStateSetDepthFunc)(&d, NVN_DEPTH_FUNC_ALWAYS); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d);
        NVNpolygonState g; P(nvnPolygonStateSetDefaults)(&g); P(nvnPolygonStateSetCullFace)(&g, NVN_FACE_NONE); if (i < 3) P(nvnPolygonStateSetPolygonOffsetEnables)(&g, NVN_POLYGON_OFFSET_ENABLE_FILL); P(nvnCommandBufferBindPolygonState)(&cmd, &g);
        P(nvnCommandBufferSetPolygonOffsetClamp)(&cmd, 0, i == 2 ? -4194304.f : 4194304.f, i == 1 ? 0.03125f : 0);   // 2^22 units: 0.25's exponent makes one 2^-25, so 0.125
        if (i == 4) P(nvnCommandBufferSetDepthRanges)(&cmd, 0, 1, (float[2]){0.5f, 1}); if (i == 5) P(nvnCommandBufferSetDepthRange)(&cmd, 1, 0);
        quad(S_VS, S_FSF, one, 16, 0.25f); P(nvnCommandBufferSetDepthRange)(&cmd, 0, 1); P(nvnCommandBufferSetPolygonOffsetClamp)(&cmd, 0, 0, 0); barrier(); fetch(S_CSF, handle(z, NULL, nearest()), 0, 0, W, (size_t)i * 4 * K); }
    submit(); for (int i = 0; i < 6; i++) got[i] = px((size_t)i * 4 * K, 5, 5)[0];
    static const float want[6] = {0.375f, 0.28125f, 0.125f, 0.25f, 0.625f, 0.75f}; static const char *n[] = {"offset of 2^22 units", "the same with a clamp of 1/32", "a negative offset", "an offset not enabled", "SetDepthRanges 0.5 to 1", "SetDepthRange 1 to 0"};
    for (int i = 0; i < 6; i++) T(near(got[i], want[i], 1e-4f), "depth 0.25 with %s is stored as %g, expected %g", n[i], got[i], want[i]); free(c); free(z);
}
static void g_multisample(void) {   // four samples a pixel, resolved: the share of samples a draw reached
    NVNtexture *m = TEX(NVN_FORMAT_RGBA8, .target = NVN_TEXTURE_TARGET_2D_MULTISAMPLE, .samples = 4, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *t = TEX(NVN_FORMAT_RGBA8, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); if (!m) { T(0, "4 samples: not made"); free(t); return; }
    static const struct { const char *n; int mask, atc, enable; float alpha; int want; } C[] = {{"every sample", 0xF, 0, 1, 1, 255}, {"a sample mask of 2 in 4", 0x5, 0, 1, 1, 128}, {"a sample mask of none", 0, 0, 1, 1, 0}, {"alpha to coverage, alpha 0", 0xF, 1, 1, 0, 0}, {"alpha to coverage, alpha 1", 0xF, 1, 1, 1, 255}, {"alpha 0 without alpha to coverage", 0xF, 0, 1, 0, 255}};
    enum { N = sizeof C / sizeof *C }; begin(); for (int i = 0; i < N; i++) { states(); target(m, NULL); clearf(0, 0, 0, 0); NVNmultisampleState s; P(nvnMultisampleStateSetDefaults)(&s); P(nvnMultisampleStateSetMultisampleEnable)(&s, C[i].enable); P(nvnMultisampleStateSetSamples)(&s, 4); P(nvnMultisampleStateSetAlphaToCoverageEnable)(&s, C[i].atc); P(nvnMultisampleStateSetAlphaToCoverageDither)(&s, 0);
        P(nvnCommandBufferBindMultisampleState)(&cmd, &s); P(nvnCommandBufferSetSampleMask)(&cmd, C[i].mask); quad(S_VS, S_FSF, (float[4]){1, 1, 1, C[i].alpha}, 16, 0.5f); P(nvnCommandBufferSetSampleMask)(&cmd, ~0); P(nvnMultisampleStateSetDefaults)(&s); P(nvnCommandBufferBindMultisampleState)(&cmd, &s);
        barrier(); P(nvnCommandBufferDownsample)(&cmd, m, t); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, (size_t)i * 4 * K); }
    submit(); for (int i = 0; i < N; i++) { int r = ((uint8_t *)out((size_t)i * 4 * K))[4 * (W * 5 + 5)]; T(abs(r - C[i].want) <= 1, "%s resolves to %d, expected %d", C[i].n, r, C[i].want); } free(m); free(t);
}
// ---------- Order between the processor and two queues ----------
static NVNqueue queue2; static NVNcommandBuffer cmd2;
static void two(void) {
    static int made; if (made++) return; NVNqueueBuilder b = {0}; P(nvnQueueBuilderSetDevice)(&b, &dev); P(nvnQueueBuilderSetDefaults)(&b); static uint8_t mem[1 << 19] __attribute__((aligned(4096)));
    size_t n = P(nvnQueueBuilderGetQueueMemorySize)(&b); CHECK(n <= sizeof mem); P(nvnQueueBuilderSetQueueMemory)(&b, mem, n); CHECK(P(nvnQueueInitialize)(&queue2, &b)); CHECK(P(nvnCommandBufferInitialize)(&cmd2, &dev));
}
static void begin2(void) { static uint8_t ctl[K * 64] __attribute__((aligned(4096))); P(nvnCommandBufferAddCommandMemory)(&cmd2, &pool, O_VTX + 512 * K, 64 * K); P(nvnCommandBufferAddControlMemory)(&cmd2, ctl, sizeof ctl); P(nvnCommandBufferBeginRecording)(&cmd2); }
static void send(NVNqueue *q, NVNcommandBuffer *c) { NVNcommandHandle h = P(nvnCommandBufferEndRecording)(c); CHECK(h); P(nvnQueueSubmitCommands)(q, 1, &h); }
#define SEC 1000000000ull
static int done(NVNsyncWaitResult r) { return r == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED || r == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED; }
static void event_at(NVNevent *e, size_t off, uint32_t v) { *(uint32_t *)(base + off) = v; NVNeventBuilder b; P(nvnEventBuilderSetDefaults)(&b); P(nvnEventBuilderSetStorage)(&b, &pool, (int64_t)off); CHECK(P(nvnEventInitialize)(e, &b)); }
static void g_order(void) {
    two(); NVNevent e; uint32_t *w = (uint32_t *)(base + O_VTX + 8 * K); uintptr_t a = (uintptr_t)w; const size_t EV = O_VTX + 16 * K; NVNsync s;
    // (each round has an event word of its own: a word the processor released twice is waited for by the GPU, and then every later queue waits with it)
    // Events: written and added to by the queue, read and signalled by the processor
    event_at(&e, EV, 5); T(P(nvnEventGetValue)(&e) == 5, "EventGetValue: %u, expected 5", P(nvnEventGetValue)(&e)); P(nvnEventSignal)(&e, NVN_EVENT_SIGNAL_MODE_ADD, 3); T(P(nvnEventGetValue)(&e) == 8, "EventSignal, add 3 to 5: %u", P(nvnEventGetValue)(&e));
    begin(); P(nvnCommandBufferSignalEvent)(&cmd, &e, NVN_EVENT_SIGNAL_MODE_WRITE, NVN_EVENT_SIGNAL_LOCATION_BOTTOM, 0, 40); P(nvnCommandBufferSignalEvent)(&cmd, &e, NVN_EVENT_SIGNAL_MODE_ADD, NVN_EVENT_SIGNAL_LOCATION_BOTTOM, 0, 2); w[0] = w[1] = 0; P(nvnCommandBufferReportValue)(&cmd, 0x12345678, a); submit();
    T(P(nvnEventGetValue)(&e) == 42, "SignalEvent, write 40 and add 2: %u", P(nvnEventGetValue)(&e)); T(w[0] == 0x12345678 && !w[1], "ReportValue: %#x %#x", w[0], w[1]);
    // A sync: not reached before it is fenced; reached once the queue's work is done, which has then arrived in memory
    CHECK(P(nvnSyncInitialize)(&s, &dev)); T(P(nvnSyncWait)(&s, 0) == NVN_SYNC_WAIT_RESULT_FAILED, "a sync never fenced: a wait does not fail at once, as it does on the console");
    begin(); P(nvnCommandBufferClearBuffer)(&cmd, a, 256, 77); send(&queue, &cmd); P(nvnQueueFenceSync)(&queue, &s, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0); P(nvnQueueFlush)(&queue); T(done(P(nvnSyncWait)(&s, 5 * SEC)) && w[63] == 77, "QueueFenceSync, then SyncWait: the work before it wrote %u, expected 77", w[63]);
    T(P(nvnSyncWait)(&s, 0) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED, "a reached sync asked again is not reached"); P(nvnSyncFinalize)(&s); P(nvnQueueFinish)(&queue);
    // The first queue waits for the event; the second one, for the first one's sync. How: the wait and the fence as queue calls or as commands
    for (int how = 0; how < 4; how++) { int cf = how & 1, cw = how >> 1; static const char *n[] = {"QueueFenceSync and QueueWaitSync", "CommandBufferFenceSync and QueueWaitSync", "QueueFenceSync and CommandBufferWaitSync", "CommandBufferFenceSync and CommandBufferWaitSync"};
        event_at(&e, EV + 256 * (size_t)(how + 1), 0); w[0] = 1; w[64] = 0; CHECK(P(nvnSyncInitialize)(&s, &dev));
        begin(); P(nvnCommandBufferWaitEvent)(&cmd, &e, NVN_EVENT_WAIT_MODE_EQUAL, 9); P(nvnCommandBufferClearBuffer)(&cmd, a, 4, 2); if (cf) P(nvnCommandBufferFenceSync)(&cmd, &s, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0); send(&queue, &cmd);
        if (!cf) P(nvnQueueFenceSync)(&queue, &s, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0); P(nvnQueueFlush)(&queue); if (cf) usleep(20000);   // (a fence inside commands exists once the queue has read them)
        if (!cw) T(P(nvnQueueWaitSync)(&queue2, &s), "QueueWaitSync refuses"); begin2(); if (cw) P(nvnCommandBufferWaitSync)(&cmd2, &s); P(nvnCommandBufferCopyBufferToBuffer)(&cmd2, a, a + 256, 4, 0); send(&queue2, &cmd2); P(nvnQueueFlush)(&queue2);
        usleep(50000); T(w[0] == 1 && w[64] == 0, "%s: before the event, the first queue wrote %u (expected 1) and the second one copied %u (expected 0)", n[how], w[0], w[64]); T(cf || P(nvnSyncWait)(&s, 0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED, "%s: the sync is reached before the event", n[how]);
        P(nvnEventSignal)(&e, NVN_EVENT_SIGNAL_MODE_WRITE, 9); P(nvnQueueFinish)(&queue); P(nvnQueueFinish)(&queue2); T(w[0] == 2 && w[64] == 2, "%s: after the event, written %u and copied %u, expected 2 and 2", n[how], w[0], w[64]); T(done(P(nvnSyncWait)(&s, 5 * SEC)), "%s: the sync is not reached", n[how]); P(nvnSyncFinalize)(&s); }
}
void nxhost_env_changed(void);
static void g_time(void) {   // a timestamp the queue reports lies between two the processor reads around it, in nanoseconds (any share but 100 turns "Hold full resolution" off, which main sets)
    setenv("DM_VK_TS_PCT", "99", 1); nxhost_env_changed();
    NVNcounterData *c = (NVNcounterData *)(base + O_VTX + 24 * K); memset(c, 0, 4 * sizeof *c); P(nvnQueueFinish)(&queue); uint64_t t0 = P(nvnDeviceGetCurrentTimestampInNanoseconds)(&dev), h0 = (uint64_t)(ms_now() * 1e6); usleep(30000);
    for (int i = 0; i < 2; i++) { begin(); P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_TIMESTAMP, (uintptr_t)(c + i)); submit(); usleep(30000); } uint64_t t1 = P(nvnDeviceGetCurrentTimestampInNanoseconds)(&dev), h1 = (uint64_t)(ms_now() * 1e6), a = P(nvnDeviceGetTimestampInNanoseconds)(&dev, c), b = P(nvnDeviceGetTimestampInNanoseconds)(&dev, c + 1);
    double cpu = (double)(int64_t)(t1 - t0) / 1e6, host = (double)(h1 - h0) / 1e6; T(fabs(cpu - host) < 5, "GetCurrentTimestampInNanoseconds: %.1f ms went by, %.1f by the host's clock", cpu, host);
    double ab = (double)(int64_t)(b - a) / 1e6; T(ab >= 25 && ab <= cpu - 50, "two reported timestamps are %.2f ms apart, of %.2f ms in all with 30 ms asleep between them", ab, cpu); T(a > t0 && b < t1, "reported timestamps outside the processor's: %.2f ms after the first, %.2f ms before the last", (double)(int64_t)(a - t0) / 1e6, (double)(int64_t)(t1 - b) / 1e6);
    setenv("DM_VK_TS_PCT", "100", 1); nxhost_env_changed();
}
static void g_getters(void) {   // what was set is what is answered, for two values each
#define PAIR(Obj, var, Set, Get, v1, v2) do { NVN##Obj var; P(nvn##Obj##SetDefaults)(&var); P(nvn##Obj##Set)(&var, v1); long long a_ = (long long)P(nvn##Obj##Get)(&var); P(nvn##Obj##Set)(&var, v2); long long b_ = (long long)P(nvn##Obj##Get)(&var); T(a_ == (v1) && b_ == (v2), #Obj #Get ": %lld and %lld, expected %d and %d", a_, b_, (int)(v1), (int)(v2)); } while (0)
    typedef NVNmultisampleState NVNMultisampleState; typedef NVNvertexStreamState NVNVertexStreamState; typedef NVNvertexAttribState NVNVertexAttribState;
#define M_(S, a, b) PAIR(MultisampleState, s, Set##S, Get##S, a, b)
    M_(MultisampleEnable, 0, 1); M_(Samples, 4, 2); M_(AlphaToCoverageEnable, 1, 0); M_(AlphaToCoverageDither, 0, 1); M_(CoverageToColorEnable, 1, 0); M_(CoverageToColorOutput, 3, 1); M_(CoverageModulationMode, 2, 1);
    PAIR(VertexStreamState, s, SetStride, GetStride, 48, 12); PAIR(VertexStreamState, s, SetDivisor, GetDivisor, 3, 1); PAIR(VertexAttribState, s, SetStreamIndex, GetStreamIndex, 5, 2);
    { NVNvertexAttribState s; NVNformat f = 0; ptrdiff_t o = 0; P(nvnVertexAttribStateSetDefaults)(&s); P(nvnVertexAttribStateSetFormat)(&s, NVN_FORMAT_RG16F, 20); P(nvnVertexAttribStateGetFormat)(&s, &f, &o); T(f == NVN_FORMAT_RG16F && o == 20, "VertexAttribStateGetFormat: %d at %td, expected %d at 20", f, o, NVN_FORMAT_RG16F); }
    for (int i = 1; i >= 0; i--) { P(nvnDeviceSetWindowOriginMode)(&dev, i); P(nvnDeviceSetDepthMode)(&dev, i); T(P(nvnDeviceGetWindowOriginMode)(&dev) == i && P(nvnDeviceGetDepthMode)(&dev) == i, "GetWindowOriginMode %d and GetDepthMode %d, expected %d", P(nvnDeviceGetWindowOriginMode)(&dev), P(nvnDeviceGetDepthMode)(&dev), i); }
    P(nvnDeviceSetWindowOriginMode)(&dev, NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT); P(nvnDeviceSetDepthMode)(&dev, NVN_DEPTH_MODE_NEAR_IS_ZERO);
}
// Images, and textures and samplers bound apart. 16 texels sampled: texel i of row 0 holds i + 1; coordinates half a texture off show the wrap mode, which only the sampler holds
static void g_handles(void) {
    NVNtexture *t = TEX(NVN_FORMAT_RGBA32F, .flags = NVN_TEXTURE_FLAGS_IMAGE); float *b = (float *)(base + O_BUF); for (int i = 0; i < W * H * 4; i++) b[i] = (float)(i / 4 + 1);
    int id = next_id++; P(nvnTexturePoolRegisterImage)(&tpool, id, t, NULL); begin(); from_buf(t, NULL, 0, 0, 0, W, H, 1, 0); barrier(); P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CIMG), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindImage)(&cmd, NVN_SHADER_STAGE_COMPUTE, 1, P(nvnDeviceGetImageHandle)(&dev, id));
    P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)(base + O_OUT + 8 * K), 4 * K); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){7}, 16); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, 0); submit();
    { int bad = -1; for (int i = 0; i < W * H; i++) if (px(0, i % W, i / W)[2] != 2.f * (float)(i + 1) + (float)(i % W) && bad < 0) bad = i; T(bad < 0 && out(8 * K)[0] == W && out(8 * K)[2] == 7, "an image read and written by a shader: texel %d is %g", bad, bad < 0 ? 0 : px(0, bad % W, bad / W)[2]); }
    NVNtexture *s = rt32(); int ts = next_id++, clamp = sampler((sampinfo){NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST, NVN_WRAP_MODE_CLAMP_TO_EDGE}), rep = sampler((sampinfo){NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST, NVN_WRAP_MODE_REPEAT}); P(nvnTexturePoolRegisterTexture)(&tpool, ts, s, NULL);
    float c[16][4] = {{0}}; for (int i = 0; i < 16; i++) { c[i][0] = at16(i) + 0.5f; c[i][1] = at16(0); }
    begin(); from_buf(s, NULL, 0, 0, 0, W, H, 1, 0); barrier(); for (int k = 0; k < 2; k++) { P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSEP), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindSeparateTexture)(&cmd, NVN_SHADER_STAGE_COMPUTE, 1, P(nvnDeviceGetSeparateTextureHandle)(&dev, ts));
        P(nvnCommandBufferBindSeparateSampler)(&cmd, NVN_SHADER_STAGE_COMPUTE, 2, P(nvnDeviceGetSeparateSamplerHandle)(&dev, k ? rep : clamp)); P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)(base + O_OUT + (size_t)k * 4 * K), 4 * K); ubo(NVN_SHADER_STAGE_COMPUTE, c, 256); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); }
    fetch(S_CSF, P(nvnDeviceGetTexelFetchHandle)(&dev, ts), 0, 0, W, 8 * K); submit();
    for (int k = 0; k < 2; k++) { int bad = -1; for (int i = 0; i < 16; i++) { float w = i < 8 ? (float)(i + 9) : k ? (float)(i - 7) : 16; if (((float *)out((size_t)k * 4 * K))[4 * i] != w && bad < 0) bad = i; } T(bad < 0, "a separate texture with a %s sampler: sample %d is %g", k ? "repeating" : "clamping", bad, bad < 0 ? 0 : ((float *)out((size_t)k * 4 * K))[4 * bad]); }
    { int bad = -1; for (int i = 0; i < W * H; i++) if (px(8 * K, i % W, i / W)[1] != (float)(i + 1) && bad < 0) bad = i; T(bad < 0, "a texel fetch handle: texel %d is %g", bad, bad < 0 ? 0 : px(8 * K, bad % W, bad / W)[1]); } free(t); free(s);
}
// State nearly every game sets, each by a picture that needs it
static void g_state(void) {
    NVNtexture *t = rt32(), *z = TEX(NVN_FORMAT_DEPTH24_STENCIL8, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); const float one[4] = {1, 1, 1, 1}; begin();
    states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferSetViewport)(&cmd, 2, 3, 5, 4); quad(S_VS, S_FSF, one, 16, 0.5f); read_rt(t, 0);
    for (int i = 0; i < 4; i++) { states(); target(t, NULL); clearf(0, 0, 0, 0); NVNpolygonState g; P(nvnPolygonStateSetDefaults)(&g); P(nvnPolygonStateSetCullFace)(&g, i & 1 ? NVN_FACE_FRONT : NVN_FACE_BACK); P(nvnPolygonStateSetFrontFace)(&g, i & 2 ? NVN_FRONT_FACE_CW : NVN_FRONT_FACE_CCW); P(nvnCommandBufferBindPolygonState)(&cmd, &g); quad(S_VS, S_FSF, one, 16, 0.5f); read_rt(t, (size_t)(i + 1) * 4 * K); }
    for (int i = 0; i < 2; i++) { states(); target(t, z); clearf(0, 0, 0, 0); P(nvnCommandBufferClearDepthStencil)(&cmd, 1, 1, 0x35, 255); NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetStencilTestEnable)(&d, 1); P(nvnDepthStencilStateSetStencilFunc)(&d, NVN_FACE_FRONT_AND_BACK, NVN_STENCIL_FUNC_EQUAL); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d);
        P(nvnCommandBufferSetStencilRef)(&cmd, NVN_FACE_FRONT_AND_BACK, 0xF5); P(nvnCommandBufferSetStencilValueMask)(&cmd, NVN_FACE_FRONT_AND_BACK, i ? 0xFF : 0x0F); quad(S_VS, S_FSF, one, 16, 0.5f); P(nvnCommandBufferSetStencilValueMask)(&cmd, NVN_FACE_FRONT_AND_BACK, 0xFF); read_rt(t, (size_t)(i + 5) * 4 * K); }
    { states(); target(t, NULL); clearf(0, 0, 0, 0); NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetBlendEnable)(&cs, 0, 1); P(nvnCommandBufferBindColorState)(&cmd, &cs); NVNblendState b; P(nvnBlendStateSetDefaults)(&b); P(nvnBlendStateSetBlendFunc)(&b, NVN_BLEND_FUNC_CONSTANT_COLOR, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO); P(nvnCommandBufferBindBlendState)(&cmd, &b);
        P(nvnCommandBufferSetBlendColor)(&cmd, (float[4]){0.5f, 0.75f, 0.25f, 1}); quad(S_VS, S_FSF, one, 16, 0.5f); read_rt(t, 28 * K); }
    states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferSetViewports)(&cmd, 0, 1, (float[4]){3, 1, 4, 6}); quad(S_VS, S_FSF, one, 16, 0.5f); read_rt(t, 32 * K);
    submit(); T(covered(32 * K) == 24 && px(32 * K, 3, 1)[0] == 1 && px(32 * K, 6, 6)[0] == 1, "SetViewports of one, 3,1 4x6: %d pixels", covered(32 * K)); T(covered(0) == 20 && px(0, 2, 3)[0] == 1 && px(0, 6, 6)[0] == 1, "viewport 2,3 5x4: %d pixels", covered(0));
    int n[4]; for (int i = 0; i < 4; i++) n[i] = covered((size_t)(i + 1) * 4 * K); T(n[0] == n[3] && n[1] == n[2] && n[0] + n[1] == W * H && !(n[0] && n[1]) && n[0] == W * H, "culling back / front of counterclockwise, then of clockwise fronts: %d %d %d %d pixels, expected 256 0 0 256", n[0], n[1], n[2], n[3]);
    T(covered(20 * K) == W * H && !covered(24 * K), "stencil 0x35 equal to 0xf5 under the value mask 0x0f: %d pixels, under 0xff: %d", covered(20 * K), covered(24 * K)); const float *g = px(28 * K, 5, 5); T(g[0] == 0.5f && g[1] == 0.75f && g[2] == 0.25f, "blend colour 0.5 0.75 0.25 over white: %g %g %g", g[0], g[1], g[2]); free(t); free(z);
}
static void g_feedbackdraw(void) {   // DrawTransformFeedback draws as many vertices as the capture before it wrote: one triangle, half the target
    if (!vka_tf_enabled()) { g_limits++; printf("LIMIT transform feedback: not on this driver\n"); return; }
    NVNtexture *t = rt32(); uintptr_t a = (uintptr_t)(base + O_VTX + 64 * K); memset((void *)a, 0, 4 * K); begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferSetRasterizerDiscard)(&cmd, 1);
    P(nvnCommandBufferBindProgram)(&cmd, program(-1, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); P(nvnCommandBufferBindProgram)(&cmd, capture_program(), NVN_SHADER_STAGE_VERTEX_BIT); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16);
    P(nvnCommandBufferBindTransformFeedbackBuffer)(&cmd, 0, a, 256); P(nvnCommandBufferBeginTransformFeedback)(&cmd, 0); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3); P(nvnCommandBufferEndTransformFeedback)(&cmd, a + 1024); P(nvnCommandBufferSetRasterizerDiscard)(&cmd, 0); barrier();
    P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); P(nvnCommandBufferDrawTransformFeedback)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, a + 1024); read_rt(t, 0); submit(); int n = covered(0); T(n >= 120 && n <= 136, "DrawTransformFeedback of a captured triangle: %d pixels, expected about 128", n); free(t);
}

extern const char *nvn_names[], *nvn_unimpl_lack(const char *); extern void nvn_unimpl_entry(void);
static void g_missing(void) {   // calls without an implementation: each says in the log what the game misses, refuses with 0 and writes nothing
    uint64_t m[8][64]; memset(m, 0xA5, sizeof m); int n = 0;
    for (unsigned i = 0; i < NVN_NFUNC; i++) {
        if (nvn_slot[i].fn != (void *)nvn_unimpl_entry) continue;
        uint64_t (*f)(void *, void *, void *, void *, void *, void *, void *, void *) = proc(nvn_names[i]); const char *lack = nvn_unimpl_lack(nvn_names[i]); n++;
        T(lack != NULL, "%s: no word on what a game misses", nvn_names[i]); if (!f) { T(0, "%s: no function", nvn_names[i]); continue; }
        uint64_t r = f(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7]); int kept = 1; for (size_t k = 0; k < sizeof m; k++) kept &= ((uint8_t *)m)[k] == 0xA5;
        T(!r && kept, "%s: answers %#llx, expected 0; what it was given %s", nvn_names[i], (unsigned long long)r, kept ? "is unchanged" : "was written");
    }
    printf("calls without an implementation: %d\n", n);
    static const char *const NONE[] = {"nvnTextureGetNvRmSurfaceNVX", "nvnSyncInitializeFromNvRmSyncNVX", "nvnSyncGetNvRmSyncNVX", "nvnPrivate0"};   // not in the console's table either (Ocarina of Time's sdk)
    for (unsigned i = 0; i < sizeof NONE / sizeof *NONE; i++) T(!gpa(&dev, NONE[i]), "%s: a function, the console has none", NONE[i]);
    NVNprogram p; memset(&p, 0, sizeof p); uint32_t s = ((uint32_t (*)(const NVNprogram *))proc("nvnProgramGetScratchBytesPerWarp"))(&p); T(s == 0, "scratch bytes of a program without ray tracing: %u, expected 0", s);
}
static void g_timeout(void) {   // the acquire timeout: without end by default, else what was set, in the builder and in a window made from it
    uint64_t wb[32] = {0}, win[64] = {0}; NVNtexture *wt[2] = {rt32(), rt32()}; const uint64_t V1 = 0x123456789abcull; NVNwindowBuilder *b = (NVNwindowBuilder *)wb; NVNwindow *w = (NVNwindow *)win;
    uint64_t (*bget)(const void *) = proc("nvnWindowBuilderGetAcquireTimeout"), (*wget)(const void *) = proc("nvnWindowGetAcquireTimeout"); void (*bset)(void *, uint64_t) = proc("nvnWindowBuilderSetAcquireTimeout"), (*wset)(void *, uint64_t) = proc("nvnWindowSetAcquireTimeout");
    for (int set = 0; set < 2; set++) {
        P(nvnWindowBuilderSetDevice)(b, &dev); P(nvnWindowBuilderSetDefaults)(b); P(nvnWindowBuilderSetTextures)(b, 2, wt); wb[14] = 0x5A5A5A5A5A5A5A5A; if (set) bset(b, V1);
        uint64_t want = set ? V1 : UINT64_MAX, got = bget(b); T(got == want && wb[14] == 0x5A5A5A5A5A5A5A5A, "builder's acquire timeout %#llx, expected %#llx", (unsigned long long)got, (unsigned long long)want);
        int made = P(nvnWindowInitialize)(w, b); got = wget(w); T(made && got == want, "window's acquire timeout %#llx, expected %#llx", (unsigned long long)got, (unsigned long long)want);
        wset(w, 7); T(wget(w) == 7 && P(nvnWindowGetPresentInterval)(w) == 1, "window's acquire timeout set to 7 reads %llu", (unsigned long long)wget(w)); P(nvnWindowFinalize)(w);
    }
}
static void g_tess(void) {   // patches without a control shader: SetPatchSize says how many there are, the levels say how each is cut (shader TE: a level of 1 leaves nothing, 2 a triangle, 3 a trapezium)
    if (!V.tess) { g_limits++; printf("LIMIT tessellation: not on this driver\n"); return; }
    static const struct { const char *n; int size, edge; float in, out; int want; } C[] = {{"8 vertices in patches of 2, inner levels 2", 2, 0, 2, 1, 128}, {"in patches of 4, inner levels 2", 4, 0, 2, 1, 64}, {"in patches of 8, inner levels 3", 8, 0, 3, 1, 43}, {"in patches of 4, inner levels 1", 4, 0, 1, 1, 0},
        {"in patches of 4, outer level 3", 4, 1, 1, 3, 85}, {"in patches of 4, outer level 2", 4, 1, 1, 2, 64}, {"in patches of 4, outer level 1", 4, 1, 1, 1, 0}};
    enum { N = sizeof C / sizeof *C }; NVNtexture *t = rt32(); begin(); for (int i = 0; i < N; i++) { states(); target(t, NULL); clearf(0, 0, 0, 0); g_te = 1; P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); g_te = 0;
        vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_TESS_EVALUATION, (float[8]){-1, -1, 0.5f, 2, (float)C[i].edge}, 32); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16);
        P(nvnCommandBufferSetPatchSize)(&cmd, C[i].size); P(nvnCommandBufferSetInnerTessellationLevels)(&cmd, (float[2]){C[i].in, C[i].in}); P(nvnCommandBufferSetOuterTessellationLevels)(&cmd, (float[4]){1, 1, 1, C[i].out});
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_PATCHES, 0, 8); read_rt(t, (size_t)i * 4 * K); }
    P(nvnCommandBufferBindProgram)(&cmd, NULL, NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); submit(); for (int i = 0; i < N; i++) { int n = covered((size_t)i * 4 * K); T(abs(n - C[i].want) <= C[i].want / 8, "%s: %d pixels, expected about %d", C[i].n, n, C[i].want); } free(t);
}
static void g_alpha(void) {   // the alpha test: function, SetAlphaRef, the pixel's alpha
    NVNtexture *t = rt32(); int n = 0; begin();
#define ALPHA_CASES for (int f = NVN_ALPHA_FUNC_NEVER; f <= NVN_ALPHA_FUNC_ALWAYS; f++) for (int k = 0; k < 4; k++, n++)
    static const float ref[4] = {0.5f, 0.5f, 0.25f, 0.75f}, a[4] = {0.25f, 0.5f, 0.5f, 0.5f};
    ALPHA_CASES { states(); target(t, NULL); clearf(0, 0, 0, 0); NVNcolorState c; P(nvnColorStateSetDefaults)(&c); P(nvnColorStateSetAlphaTest)(&c, f); P(nvnCommandBufferBindColorState)(&cmd, &c); P(nvnCommandBufferSetAlphaRef)(&cmd, ref[k]); quad(S_VS, S_FSALPHA, (float[4]){1, 1, 1, a[k]}, 16, 0.5f); read_rt(t, (size_t)n * 4 * K); }
    { NVNcolorState c; P(nvnColorStateSetDefaults)(&c); P(nvnCommandBufferBindColorState)(&cmd, &c); } submit(); n = 0;
    ALPHA_CASES { int less = a[k] < ref[k], same = a[k] == ref[k], w = (f - 1) >> (less ? 0 : same ? 1 : 2) & 1, got = covered((size_t)n * 4 * K); T(got == (w ? W * H : 0), "alpha function %d, alpha %g, reference %g: %d pixels, expected %d", f, a[k], ref[k], got, w ? W * H : 0); } free(t);
}
static void g_conservative(void) {   // a square of a fifth of a pixel that holds no pixel's middle: nothing without conservative rasterization, its pixel with it, and a ring around that when it is widened by 0.75
    if (!V.conservative) { g_limits++; printf("LIMIT conservative rasterization: not on this driver\n"); return; }
    NVNtexture *t = rt32(); begin(); for (int i = 0; i < 4; i++) { states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferSetConservativeRasterEnable)(&cmd, i > 0 && i < 3); P(nvnCommandBufferSetConservativeRasterDilate)(&cmd, i == 2 ? 0.75f : 0);
        P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1 + 5.1f / 8, -1 + 5.1f / 8, 0.2f / 8, 0.2f / 8, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, (size_t)i * 4 * K); }
    submit(); int n[4]; for (int i = 0; i < 4; i++) n[i] = covered((size_t)i * 4 * K); T(n[0] == 0 && n[1] == 1 && n[3] == 0, "a square between pixel middles: %d pixels, %d with conservative rasterization, %d with it off again, expected 0 1 0", n[0], n[1], n[3]);
    if (vka_cons_quarters(3)) T(n[2] == 9, "the same widened by 0.75 pixels: %d pixels, expected 9", n[2]); else { g_limits++; printf("LIMIT widening by 0.75 pixels: not on this driver\n"); } free(t);
}
static void g_layout(void) {   // where levels and layers lie, worked out by hand from the hardware's layout: RGBA8 256 x 256 is 2 x 16 blocks of 16 GOBs, 0x40000 bytes; the next levels 0x10000, 0x4000
    NVNtextureBuilder b; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D_ARRAY); P(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8); P(nvnTextureBuilderSetSize3D)(&b, 256, 256, 3); P(nvnTextureBuilderSetStorage)(&b, &pool, O_TEX);
    NVNtexture t[2]; static const struct { int tex, level, layer; ptrdiff_t want; } C[] = {{0, 0, 0, 0}, {0, 0, 1, 0x40000}, {0, 0, 2, 0x80000}, {1, 1, 0, 0x40000}, {1, 2, 0, 0x50000}};
    for (int i = 0; i < 2; i++) { P(nvnTextureBuilderSetLevels)(&b, i ? 4 : 1); CHECK(P(nvnTextureInitialize)(&t[i], &b)); }
    for (size_t i = 0; i < sizeof C / sizeof *C; i++) { NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetLevels)(&v, C[i].level, 1); P(nvnTextureViewSetLayers)(&v, C[i].layer, 1); ptrdiff_t got = P(nvnTextureGetViewOffset)(&t[C[i].tex], &v); T(got == C[i].want, "TextureGetViewOffset of level %d, layer %d: %#tx, expected %#tx", C[i].level, C[i].layer, got, C[i].want); }
    static const struct { NVNformat f; int w, h; } F[] = {{NVN_FORMAT_R8, 256, 256}, {NVN_FORMAT_RG8, 256, 128}, {NVN_FORMAT_RGBA8, 128, 128}, {NVN_FORMAT_RGBA16F, 128, 64}, {NVN_FORMAT_RGBA32F, 64, 64}, {NVN_FORMAT_RGBA_DXT1, 512, 256}, {NVN_FORMAT_BPTC_UNORM, 256, 256}};   // one 64 KiB page
    P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); P(nvnTextureBuilderSetLevels)(&b, 1); P(nvnTextureBuilderSetSize2D)(&b, 1024, 1024); P(nvnTextureBuilderSetFlags)(&b, NVN_TEXTURE_FLAGS_SPARSE); for (size_t i = 0; i < sizeof F / sizeof *F; i++) { P(nvnTextureBuilderSetFormat)(&b, F[i].f); NVNtextureSparseTileLayout o; memset(&o, 0xEE, sizeof o); P(nvnTextureBuilderGetSparseTileLayout)(&b, &o); T(o.tileWidth == F[i].w && o.tileHeight == F[i].h, "a sparse page of format %d: %d x %d, expected %d x %d", F[i].f, o.tileWidth, o.tileHeight, F[i].w, F[i].h); }
    for (int i = 0; i < 2; i++) P(nvnTextureFinalize)(&t[i]);
    static const struct { NVNdeviceInfo w; int want; } D[] = {{NVN_DEVICE_INFO_UNIFORM_BUFFER_ALIGNMENT, 256}, {NVN_DEVICE_INFO_TEXTURE_DESCRIPTOR_SIZE, 32}, {NVN_DEVICE_INFO_SAMPLER_DESCRIPTOR_SIZE, 32}, {NVN_DEVICE_INFO_RESERVED_TEXTURE_DESCRIPTORS, 256}, {NVN_DEVICE_INFO_RESERVED_SAMPLER_DESCRIPTORS, 256}, {NVN_DEVICE_INFO_MAX_VIEWPORTS, 16}, {NVN_DEVICE_INFO_MAX_PATCH_SIZE, 32}};
    for (size_t i = 0; i < sizeof D / sizeof *D; i++) { int g = -1; P(nvnDeviceGetInteger)(&dev, D[i].w, &g); T(g == D[i].want, "DeviceGetInteger %d: %d, expected %d", D[i].w, g, D[i].want); }
}
