// Groups of t_vk_nvn.c for calls only NVN2 has: upscaling, constants read late, fast clear slots, sampler tables, matrices for cooperative vectors, and values that are only kept.
// As in t_vk_nvn_calls.h each input is chosen so that the call left out gives another result (T_DROP). These calls have no prototype in the headers: F2 names it here
#define F2(ret, name, ...) ((ret (*)(__VA_ARGS__))proc(#name))

// ---------- Upscaling: 64x64 to 128x128 into the left of a 160x128 texture ----------
enum { UI_ = 64, UO = 128, UW = 160 };
static uint32_t to_half(float v) { return v == 0 ? 0 : (uint32_t)((ilogbf(v) + 15) << 10 | ((int)lrintf(ldexpf(v, 10 - ilogbf(v))) & 1023)); }   // (0 and positive normal halves)
static float halton(int i, int b) { float f = 1, r = 0; while (i) { f /= (float)b; r += f * (float)(i % b); i /= b; } return r; }
static float up_px(size_t at, int x, int y) { return f16(((uint16_t *)out(at))[4 * (y * UW + x)]); }
// A network of 128x128 made smaller: it refuses more than it was made for and then fills only the new size
static void g_resize(void) {
    uint64_t b[0x200 / 8] = {0}, net[0x200 / 8] = {0}, par[0x200 / 8]; NVNtexture *c = TEX(NVN_FORMAT_RGBA16F, .w = UI_, .h = UI_), *o = TEX(NVN_FORMAT_RGBA16F, .w = UW, .h = UO, .flags = NVN_TEXTURE_FLAGS_IMAGE);
    F2(void, nvnDlssNetworkBuilderSetDefaults, void *)(b); F2(void, nvnDlssNetworkBuilderSetDevice, void *, NVNdevice *)(b, &dev); F2(void, nvnDlssNetworkBuilderSetOutputResolution, void *, int, int)(b, UO, UO); F2(NVNboolean, nvnDlssNetworkInitialize, void *, void *)(net, b);
    NVNboolean (*resize)(void *, int, int) = (NVNboolean (*)(void *, int, int))proc("nvnDlssNetworkResize"); int wide = resize(net, UO + 1, 64), high = resize(net, 64, UO + 1), small = resize(net, 96, 80);
    T(!wide && !high && small == 1, "a network of 128x128 resized to 129x64: %d, 64x129: %d, 96x80: %d, expected 0 0 1", wide, high, small);
    begin(); states(); target(c, NULL); clearf(0.5f, 0.5f, 0.5f, 1); target(o, NULL); clearf(2, 2, 2, 2); barrier(); F2(void, nvnDlssParametersSetDefaults, void *)(par);
    F2(void, nvnDlssParametersSetInputColor, void *, const NVNtexture *, const NVNtextureView *)(par, c, NULL); F2(void, nvnDlssParametersSetOutputColor, void *, const NVNtexture *, const NVNtextureView *)(par, o, NULL);
    F2(void, nvnDlssParametersSetInputSubrectangleSize, void *, int, int)(par, 48, 40); F2(void, nvnDlssParametersSetHistoryReset, void *, uint32_t)(par, 1);
    F2(void, nvnCommandBufferEvaluateDlss, NVNcommandBuffer *, const void *, const void *)(&cmd, net, par); barrier(); to_buf(o, NULL, 0, 0, 0, UW, UO, 1, 0); submit();
    float in = up_px(0, 90, 74), right = up_px(0, 100, 40), below = up_px(0, 40, 84); T(fabsf(in - 0.5f) < 0.02f && right == 2 && below == 2, "a network resized to 96x80 draws %g inside, %g right of it, %g below, expected 0.5 2 2", in, right, below);
    int again = resize(net, UO, UO); T(again == 1, "back to its first size: %d", again); free(c); free(o);
}
static void g_upscale(void) {
    uint64_t mem_[0x200 / 8] = {0}, net[0x200 / 8] = {0}, par[0x200 / 8]; void *b = mem_; enum { FRAMES = 40, SZ = UW * UO * 8 };
    F2(void, nvnDlssNetworkBuilderSetDefaults, void *)(b); F2(void, nvnDlssNetworkBuilderSetDevice, void *, NVNdevice *)(b, &dev); F2(void, nvnDlssNetworkBuilderSetOutputResolution, void *, int, int)(b, UO, UO); F2(void, nvnDlssNetworkBuilderSetMethod, void *, int)(b, 0);
    int s[6] = {0}; float sharp = -1; F2(NVNboolean, nvnDlssNetworkBuilderGetOptimalSettings, void *, int *, int *, int *, int *, int *, int *, float *)(b, s, s + 1, s + 2, s + 3, s + 4, s + 5, &sharp);
    T(s[0] == UI_ && s[1] == UI_ && s[2] >= UI_ && s[3] >= UI_ && s[4] && s[4] <= UI_ && s[5] && s[5] <= UI_, "the input for an output of 128x128: %dx%d, at most %dx%d, at least %dx%d", s[0], s[1], s[2], s[3], s[4], s[5]);
    size_t need = F2(size_t, nvnDlssNetworkBuilderGetStorageSize, void *)(b); void *store = calloc(1, need ? need : 1); F2(void, nvnDlssNetworkBuilderSetStorage, void *, void *, size_t)(b, store, need); F2(NVNboolean, nvnDlssNetworkInitialize, void *, void *)(net, b);
    NVNtexture *c = TEX(NVN_FORMAT_RGBA16F, .w = UI_, .h = UI_), *z = TEX(NVN_FORMAT_DEPTH32F, .w = UI_, .h = UI_, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *m = TEX(NVN_FORMAT_RG16F, .w = UI_, .h = UI_), *o = TEX(NVN_FORMAT_RGBA16F, .w = UW, .h = UO, .flags = NVN_TEXTURE_FLAGS_IMAGE);
    float edge = 0, still = 0; int outside = 0; double sum[2] = {0}, n[2] = {0};
    memset(base + O_BUF + 1 * M, 0, UI_ * UI_ * 4);
    for (int t = 0; t < FRAMES; t++) {   // slanted bars of 24 output pixels, each frame sampled at its own jitter: a picture without history flickers along every edge
        float jx = halton(t % 32 + 1, 2) - 0.5f, jy = halton(t % 32 + 1, 3) - 0.5f; uint16_t *p = (uint16_t *)(base + O_BUF);
        for (int y = 0; y < UI_; y++) for (int x = 0; x < UI_; x++) { float u = 0.9f * 2 * ((float)x + 0.5f - jx) + 0.35f * 2 * ((float)y + 0.5f - jy) + 240; uint16_t v = (uint16_t)to_half(fmodf(u, 24) < 12 ? 0.75f : 0.125f); for (int k = 0; k < 4; k++) p[4 * (y * UI_ + x) + k] = k == 3 ? 0x3C00 : v; }
        static uint64_t fr = 5000; mtl_set_frame(++fr); begin(); from_buf(c, NULL, 0, 0, 0, UI_, UI_, 1, 0);
        if (!t) { from_buf(m, NULL, 0, 0, 0, UI_, UI_, 1, 1 * M); states(); target(NULL, z); P(nvnCommandBufferClearDepthStencil)(&cmd, 0.5f, 1, 0, 0); target(o, NULL); clearf(2, 2, 2, 2); } barrier();
        F2(void, nvnDlssParametersSetDefaults, void *)(par);
#define TEXSET(n, t) F2(void, nvnDlssParametersSet##n, void *, const NVNtexture *, const NVNtextureView *)(par, t, NULL)
        TEXSET(InputColor, c); TEXSET(Depth, z); TEXSET(MotionVectors, m); TEXSET(OutputColor, o);
        F2(void, nvnDlssParametersSetInputSubrectangleSize, void *, int, int)(par, UI_, UI_); F2(void, nvnDlssParametersSetJitterOffset, void *, float, float)(par, jx, jy); F2(void, nvnDlssParametersSetHistoryReset, void *, uint32_t)(par, !t);
        F2(void, nvnCommandBufferEvaluateDlss, NVNcommandBuffer *, const void *, const void *)(&cmd, net, par); barrier(); to_buf(o, NULL, 0, 0, 0, UW, UO, 1, (size_t)(t & 1) * SZ); submit();
        if (t < FRAMES - 8) continue;
        for (int y = 8; y < UO - 8; y++) for (int x = 8; x < UO - 8; x++) { float a = up_px((size_t)(t & 1) * SZ, x, y), d = fabsf(a - up_px((size_t)(~t & 1) * SZ, x, y)); still += d; float u = fmodf(0.9f * ((float)x + 0.5f) + 0.35f * ((float)y + 0.5f) + 240, 12); int w = fmodf(0.9f * ((float)x + 0.5f) + 0.35f * ((float)y + 0.5f) + 240, 24) < 12; if (u > 4 && u < 8) { sum[w] += a; n[w]++; } if (d > edge) edge = d; }
    }
    for (int y = 0; y < UO; y++) for (int x = UO; x < UW; x++) outside += up_px((size_t)((FRAMES - 1) & 1) * SZ, x, y) != 2;
    still /= 8 * (UO - 16) * (UO - 16); float dark = (float)(sum[0] / n[0]), bright = (float)(sum[1] / n[1]);
    printf("UPSCALE bars %g and %g, change a frame %g (largest %g), %d pixels outside the output written\n", dark, bright, still, edge, outside);
    T(near(dark, 0.125f, 0.03f) && near(bright, 0.75f, 0.06f), "upscaled bars of 0.125 and 0.75 are %g and %g", dark, bright);
    T(still < 0.004f, "a still upscaled picture changes by %g a frame: no history", still); T(!outside, "%d pixels outside the network's output were written", outside);
    F2(void, nvnDlssNetworkFinalize, void *)(net); free(store); free(c); free(z); free(m); free(o);
}
// ---------- Constants whose memory is read when the commands run, not when they are recorded ----------
static void g_deferred(void) {
    NVNtexture *t = rt32(); static float g[3][4], c[4]; static int k[2][4]; for (int i = 0; i < 4; i++) g[0][i] = g[1][i] = g[2][i] = -1; memset(k, 0, sizeof k); begin(); states(); target(t, NULL); clearf(0, 0, 0, 0);
    P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSPUSH, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f);
    F2(void, nvnCommandBufferPushGraphicsConstants, NVNcommandBuffer *, uint64_t, uint64_t, uint64_t, const void *)(&cmd, 0, 0, 16, (float[4]){9, 9, 9, 9});
    F2(void, nvnCommandBufferPushGraphicsConstantsDeferred, NVNcommandBuffer *, int, size_t, size_t, const void *)(&cmd, 0, 0, 16, g[1]); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, 0);
    uint64_t h = handle(t, NULL, nearest()); for (int i = 0; i < 2; i++) {
        P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSPUSH), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, h); P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)(base + O_OUT + (size_t)(1 + i) * 64 * K), 64 * K);
        F2(void, nvnCommandBufferPushComputeConstants, NVNcommandBuffer *, uint64_t, uint64_t, uint64_t, const void *)(&cmd, 0, 0, 16, (int[4]){0, 0, 40}); F2(void, nvnCommandBufferPushComputeConstantsDeferred, NVNcommandBuffer *, int, size_t, size_t, const void *)(&cmd, 0, 8, 4, &k[i][2]); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier(); }
    memcpy(c, (float[4]){0.5f, 3, -2, 1}, 16); memcpy(g[1], c, 16); k[0][2] = 20; k[1][2] = 32; memset(out(64 * K), 0, 128 * K); submit();
    T(!memcmp(px(0, 5, 5), c, 16), "pixel constants written after recording: %g %g %g %g, expected 0.5 3 -2 1", px(0, 5, 5)[0], px(0, 5, 5)[1], px(0, 5, 5)[2], px(0, 5, 5)[3]);
    for (int i = 0; i < 2; i++) { const float *r = (float *)out((size_t)(1 + i) * 64 * K) + 4 * (3 * k[i][2] + 2), *e = r + 4 * 8 * 0; T(r[1] == 3 && e[2] == -2 && ((float *)out((size_t)(1 + i) * 64 * K))[4 * (3 * k[i][2] + W + 1) + 1] == 0, "a compute row length of %d written after recording: %g at row 3", k[i][2], r[1]); }
    free(t);
}
// ---------- Fast clear slots: one a different value, the same for a value registered before, none left after the last ----------
static void g_fastclear(void) {
#define SLOT(n, A, ...) F2(int, nvnDeviceRegisterFastClear##n##Index, NVNdevice *, A, __VA_ARGS__)
    const float f[2][4] = {{0.25f, 0.5f, 0.75f, 1}, {0.75f, 0.5f, 0.25f, 1}}; const int32_t i[2][4] = {{-5, 6, 7, 8}, {9, 6, 7, 8}}; const uint32_t u[2][4] = {{11, 12, 13, 14}, {15, 12, 13, 14}}; int r[5][3];
    for (int k = 0; k < 3; k++) { r[0][k] = SLOT(Color, const float *, NVNformat)(&dev, f[k & 1], NVN_FORMAT_RGBA8); r[1][k] = SLOT(Colori, const int32_t *, NVNformat)(&dev, i[k & 1], NVN_FORMAT_RGBA32I); r[2][k] = SLOT(Colorui, const uint32_t *, NVNformat)(&dev, u[k & 1], NVN_FORMAT_RGBA32UI);
        r[3][k] = F2(int, nvnDeviceRegisterFastClearDepthIndex, NVNdevice *, float)(&dev, (float)(k & 1)); r[4][k] = SLOT(Stencil, int, NVNformat)(&dev, 0x40 + (k & 1), NVN_FORMAT_DEPTH24_STENCIL8); }
    static const char *n[] = {"Color", "Colori", "Colorui", "Depth", "Stencil"}; for (int k = 0; k < 5; k++) T(r[k][0] > 0 && r[k][1] > 0 && r[k][0] != r[k][1] && r[k][0] == r[k][2], "RegisterFastClear%sIndex of two values and the first again: %d %d %d", n[k], r[k][0], r[k][1], r[k][2]);
    T(F2(int, nvnDeviceRegisterFastClearDepthIndex, NVNdevice *, float)(&dev, 0.5f) == -1, "a depth of 0.5 has a fast clear slot"); int ok = 0; for (int k = 0; k < 8; k++) ok += (F2(uint32_t, nvnDeviceRegisterFastClearStencil, NVNdevice *, int)(&dev, 0x50 + k) & 255) != 0;
    T(ok == 4, "of 8 more stencil values %d have a slot, expected the 4 left of 6", ok);
}
// ---------- A sampler written as words into its pool ----------
static void g_samplertable(void) {
    NVNtexture *s = rt32(); float *b = (float *)(base + O_BUF), c[16][4] = {{0}}; for (int i = 0; i < W * H * 4; i++) b[i] = (float)(i / 4 + 1); for (int i = 0; i < 16; i++) { c[i][0] = at16(i) + 0.5f; c[i][1] = at16(0); }
    begin(); from_buf(s, NULL, 0, 0, 0, W, H, 1, 0); barrier();
    for (int k = 0; k < 2; k++) { int id = sampler((sampinfo){NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST, NVN_WRAP_MODE_MIRRORED_REPEAT}); uint32_t w[8] = {k ? 0 : 2 | 2 << 3 | 2 << 6, 1 | 1 << 4 | 1 << 6, 0xFFF000};   // clamp to edge, then repeat; nearest
        F2(void, nvnSamplerPoolWriteDescriptorTableData, const NVNsamplerPool *, int, ptrdiff_t, size_t, const void *)(&spool, id, 0, 32, w);
        P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSS), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, handle(s, NULL, id)); P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)(base + O_OUT + (size_t)k * 4 * K), 4 * K); ubo(NVN_SHADER_STAGE_COMPUTE, c, 256); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier(); }
    submit(); for (int k = 0; k < 2; k++) { int bad = -1; for (int i = 0; i < 16; i++) if (((float *)out((size_t)k * 4 * K))[4 * i] != (i < 8 ? (float)(i + 9) : k ? (float)(i - 7) : 16) && bad < 0) bad = i;
        T(bad < 0, "a %s sampler written as words: sample %d is %g", k ? "repeating" : "clamping", bad, bad < 0 ? 0 : ((float *)out((size_t)k * 4 * K))[4 * bad]); } free(s);
}
// ---------- Matrices for cooperative vectors, converted by the processor ----------
static void g_matrix(void) {
    typedef struct { uint64_t stride; uint32_t type, layout; } desc; enum { HALF, FLOAT, ROWS = 0, COLS = 1, OPT = 3 }; const desc r = {20, FLOAT, ROWS}, c = {8, HALF, COLS}, o = {0, HALF, OPT}; float in[3 * 5], back[3 * 5] = {0}; uint16_t h[5 * 4]; memset(h, 0xEE, sizeof h); uint8_t tile[2048] = {0};
    size_t (*size)(const NVNdevice *, const void *, uint32_t, uint32_t) = proc("nvnDeviceGetCooperativeVectorMatrixSize"); NVNboolean (*conv)(const NVNdevice *, const void *, uintptr_t, const void *, void *, uintptr_t, const void *, uint32_t, uint32_t) = proc("nvnDeviceConvertCooperativeVectorMatrix");
    for (int i = 0; i < 15; i++) in[i] = 0.25f * (float)(i + 1); size_t a = size(&dev, &r, 3, 5), b = size(&dev, &c, 3, 5), d = size(&dev, &o, 3, 5); T(a == 60 && b == 38 && d >= 30 && d <= sizeof tile, "sizes of a 3x5 matrix: %zu %zu %zu, expected 60, 38 and at least 30", a, b, d);
    conv(&dev, in, 0, &r, h, 0, &c, 3, 5); int bad = -1; for (int y = 0; y < 3; y++) for (int x = 0; x < 5; x++) if (f16(h[4 * x + y]) != in[5 * y + x] && bad < 0) bad = 5 * y + x; T(bad < 0, "floats in rows to halves in columns: element %d is %g", bad, bad < 0 ? 0 : f16(h[4 * (bad % 5) + bad / 5]));
    conv(&dev, h, 0, &c, tile, 0, &o, 3, 5); conv(&dev, tile, 0, &o, back, 0, &r, 3, 5); T(!memcmp(back, in, sizeof in), "through the device's own layout and back: %g %g, expected %g %g", back[0], back[14], in[0], in[14]);
}
// ---------- Values that are only kept ----------
static void g_kept(void) {
    uint64_t wb[0x200 / 8] = {0}, w[0x200 / 8] = {0}, p[0x100 / 8] = {0}, d[0x80 / 8]; float a = 0, b = 0, l[10], q[10]; for (int i = 0; i < 10; i++) l[i] = 0.05f * (float)(i + 1);
    F2(void, nvnWindowBuilderSetColorSpace, void *, uint32_t)(wb, 2); T(F2(uint32_t, nvnWindowBuilderGetColorSpace, void *)(wb) == 2, "WindowBuilderGetColorSpace is not 2");
    F2(void, nvnWindowBuilderSetHdrContentMetadata, void *, float, float)(wb, 700, 90); F2(void, nvnWindowBuilderGetHdrContentMetadata, void *, float *, float *)(wb, &a, &b); T(a == 700 && b == 90, "the window builder's content light: %g %g, expected 700 90", a, b);
    a = b = 0; F2(void, nvnWindowSetHdrContentMetadata, void *, float, float)(w, 800, 95); F2(void, nvnWindowGetHdrContentMetadata, void *, float *, float *)(w, &a, &b); T(a == 800 && b == 95, "the window's content light: %g %g, expected 800 95", a, b);
#define TEN float, float, float, float, float, float, float, float, float, float
#define PTEN float *, float *, float *, float *, float *, float *, float *, float *, float *, float *
#define DISPLAY(o, O) memset(q, 0, sizeof q); F2(void, nvn##O##SetHdrDisplayMetadata, void *, TEN)(o, l[0], l[1], l[2], l[3], l[4], l[5], l[6], l[7], l[8], l[9]); F2(void, nvn##O##GetHdrDisplayMetadata, void *, PTEN)(o, q, q + 1, q + 2, q + 3, q + 4, q + 5, q + 6, q + 7, q + 8, q + 9); T(!memcmp(l, q, sizeof l), #O "'s display: %g .. %g, expected %g .. %g", q[0], q[9], l[0], l[9])
    DISPLAY(w, Window);   // (the builder has no getter yet)
    uint32_t e[4] = {0}; uint64_t v0 = 0, v3 = 0; uint32_t v1 = 0, v2 = 0; uint8_t x[4] = {0}; const NVNtexture *t = NULL; const NVNtextureView *vw = NULL; NVNcopyRegion r = {1, 2, 3, 4, 5, 6}, g = {0}; NVNtexture tx; NVNtextureView vi; memset(p, 0xEE, 116);
#define DT(n, ...) F2(void, nvnDirtyTileMapParameters##n, void *, __VA_ARGS__)
    F2(void, nvnDirtyTileMapParametersSetDefaults, void *)(p); DT(GetInputs, uint32_t *, uint32_t *, uint32_t *, uint32_t *)(p, e, e + 1, e + 2, e + 3); T(!e[0] && !e[1] && e[2] == 16 && e[3] == 16, "dirty tile inputs by default: %u %u %u %u, expected 0 0 16 16", e[0], e[1], e[2], e[3]);
    DT(SetInputs, uint32_t, uint32_t, uint32_t, uint32_t)(p, 1, 2, 3, 4); DT(GetInputs, uint32_t *, uint32_t *, uint32_t *, uint32_t *)(p, e, e + 1, e + 2, e + 3); T(e[0] == 1 && e[1] == 2 && e[2] == 3 && e[3] == 4, "dirty tile inputs: %u %u %u %u", e[0], e[1], e[2], e[3]);
#define FOUR(n, k) DT(Set##n, uint64_t, uint32_t, uint32_t, uint64_t)(p, k, k + 1, k + 2, 1ull << 40 | k); v0 = v3 = v1 = v2 = 0; DT(Get##n, uint64_t *, uint32_t *, uint32_t *, uint64_t *)(p, &v0, &v1, &v2, &v3); T(v0 == k && v1 == k + 1 && v2 == k + 2 && v3 == (1ull << 40 | k), "dirty tile " #n ": %#llx %u %u %#llx", (unsigned long long)v0, v1, v2, (unsigned long long)v3)
    FOUR(Outputs, 50); FOUR(ConstantColorTable, 60); DT(SetDepthStencilMask, uint32_t, uint32_t)(p, 70, 71); DT(GetDepthStencilMask, uint32_t *, uint32_t *)(p, &v1, &v2); T(v1 == 70 && v2 == 71, "dirty tile depth and stencil mask: %u %u", v1, v2);
    DT(SetExpandFootprint, uint32_t, uint32_t, uint32_t, uint32_t)(p, 1, 0, 1, 1); DT(GetExpandFootprint, uint8_t *, uint8_t *, uint8_t *, uint8_t *)(p, x, x + 1, x + 2, x + 3); T(x[0] == 1 && !x[1] && x[2] == 1 && x[3] == 1, "dirty tile footprint: %d %d %d %d", x[0], x[1], x[2], x[3]);
    DT(SetTexture, const NVNtexture *, const NVNtextureView *, const NVNcopyRegion *)(p, &tx, &vi, &r); DT(GetTexture, const NVNtexture **, const NVNtextureView **, NVNcopyRegion *)(p, &t, &vw, &g); T(t == &tx && vw == &vi && !memcmp(&r, &g, sizeof r), "dirty tile texture, view or region is another");
    memset(d, 0xEE, sizeof d); F2(void, nvnDeviceCommandBufferSetDevice, void *, NVNdevice *)(d, &dev); F2(void, nvnDeviceCommandBufferSetDefaults, void *)(d); uint64_t h0 = F2(uint64_t, nvnDeviceCommandBufferGetHandle, void *)(d); F2(void, nvnDeviceCommandBufferSetStorage, void *, const NVNmemoryPool *, ptrdiff_t, size_t)(d, &pool, O_BUF, 4096);
    uint64_t h1 = F2(uint64_t, nvnDeviceCommandBufferGetHandle, void *)(d); T(!h0 && h1 == (uintptr_t)(base + O_BUF), "a device command buffer's handle: %#llx before its storage, %#llx after, expected 0 and %p", (unsigned long long)h0, (unsigned long long)h1, (void *)(base + O_BUF));
}
// ---------- Conservative rasterization that keeps only pixels covered whole (mode 2) ----------
static void g_underestimate(void) {
    if (!V.conservative || !V.cons_under) { g_limits++; printf("LIMIT only pixels covered whole: not on this driver\n"); return; }
    NVNtexture *t = rt32(); begin(); for (int i = 0; i < 3; i++) { states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferSetConservativeRasterEnable)(&cmd, i > 0); F2(void, nvnCommandBufferSetConservativeRasterMode, NVNcommandBuffer *, uint32_t, uint32_t)(&cmd, i == 1 ? 2 : 1, 0);
        P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1 + 1.6f / 8, -1 + 1.6f / 8, 8.0f / 8, 8.0f / 8, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, (size_t)i * 4 * K); }
    P(nvnCommandBufferSetConservativeRasterEnable)(&cmd, 0); submit(); int n[3], edge = 0; for (int i = 0; i < 3; i++) n[i] = covered((size_t)i * 4 * K); for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) edge += px(4 * K, x, y)[0] != 0 && (x < 2 || x > 8 || y < H - 9 || y > H - 3);
    T(n[0] == 64 && n[1] >= 36 && n[1] <= 49 && !edge && n[2] == 81, "a square from 1.6 to 9.6: %d pixels by their middles, %d covered whole (%d of them at the edge), %d touched, expected 64, 36 to 49 (0), 81", n[0], n[1], edge, n[2]); free(t);
}
