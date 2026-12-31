// Groups of t_vk_nvn.c for calls that had no check. The answers expected of calls that only hold state were read from the console's own driver, run in an emulator (what it answers for the same calls)

static int g_ctl_calls; static uint8_t g_ctl_more[4 * K] __attribute__((aligned(4096)));
static void on_memory(NVNcommandBuffer *c, NVNcommandBufferMemoryEvent e, size_t min, void *data) { (void)min; (void)data; if (e != NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_CONTROL_MEMORY) return; g_ctl_calls++; P(nvnCommandBufferAddControlMemory)(c, g_ctl_more, sizeof g_ctl_more); }

static void g_windowstate(void) {   // a builder's and a window's textures, active count, crop and interval
    uint64_t wb[32] = {0}, win[64] = {0}; NVNtexture *wt[3] = {rt32(), rt32(), rt32()}; NVNwindowBuilder *b = (NVNwindowBuilder *)wb; NVNwindow *w = (NVNwindow *)win; NVNrectangle r = {0};
    int (*bnum)(const void *) = proc("nvnWindowBuilderGetNumTextures"), (*bact)(const void *) = proc("nvnWindowBuilderGetNumActiveTextures"), (*wnum)(const void *) = proc("nvnWindowGetNumTextures"), (*wact)(const void *) = proc("nvnWindowGetNumActiveTextures");
    void (*bset)(void *, int) = proc("nvnWindowBuilderSetNumActiveTextures"), (*wset)(void *, int) = proc("nvnWindowSetNumActiveTextures"); void *(*bdev)(const void *) = proc("nvnWindowBuilderGetDevice"), *(*btex)(const void *, int) = proc("nvnWindowBuilderGetTexture");
    P(nvnWindowBuilderSetDevice)(b, &dev); P(nvnWindowBuilderSetDefaults)(b); T(bdev(b) == &dev, "the window builder's device is lost by SetDefaults"); T(!bnum(b) && !bact(b), "a new window builder has %d textures, %d active", bnum(b), bact(b));
    P(nvnWindowBuilderSetTextures)(b, 3, wt); T(bnum(b) == 3 && !bact(b), "a window builder given 3 textures has %d, %d active, expected 3 and 0", bnum(b), bact(b)); for (int i = 0; i < 3; i++) T(btex(b, i) == wt[i], "the window builder's texture %d is another", i);
    bset(b, 2); T(bact(b) == 2, "the window builder's active count is %d, expected 2", bact(b)); P(nvnWindowBuilderSetPresentInterval)(b, 2); CHECK(P(nvnWindowInitialize)(w, b));
    T(wnum(w) == 3 && wact(w) == 2, "the window has %d textures, %d active, expected 3 and 2", wnum(w), wact(w)); T(P(nvnWindowGetPresentInterval)(w) == 2, "the window's interval is %d, expected 2", P(nvnWindowGetPresentInterval)(w));
    wset(w, 3); T(wact(w) == 3, "the window's active count set to 3 is %d", wact(w)); P(nvnWindowSetPresentInterval)(w, 1); T(P(nvnWindowGetPresentInterval)(w) == 1, "the window's interval set to 1 is %d", P(nvnWindowGetPresentInterval)(w));
    P(nvnWindowGetCrop)(w, &r); T(!r.x && !r.y && r.width == W && r.height == H, "the first crop is %d,%d %dx%d, expected the whole texture", r.x, r.y, r.width, r.height);
    P(nvnWindowSetCrop)(w, 1, 2, 7, 5); P(nvnWindowGetCrop)(w, &r); T(r.x == 1 && r.y == 2 && r.width == 7 && r.height == 5, "the crop set to 1,2 7x5 is %d,%d %dx%d", r.x, r.y, r.width, r.height);
    P(nvnWindowFinalize)(w); T(P(nvnWindowInitialize)(w, b), "a finalized window's memory cannot be used again"); P(nvnWindowFinalize)(w);
}
static void g_values(void) {   // calls that compute a value or read one back
    static const struct { const char *n; int target, format, flags; size_t want; } A[] = {{"a 2D texture", NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, 0, 512}, {"a linear texture", NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_LINEAR, 32}, {"a linear render target", NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET, 128},
        {"a buffer of RGBA32F", NVN_TEXTURE_TARGET_BUFFER, NVN_FORMAT_RGBA32F, 0, 16}, {"a buffer of RGB32F", NVN_TEXTURE_TARGET_BUFFER, NVN_FORMAT_RGB32F, 0, 4}, {"a buffer of R8", NVN_TEXTURE_TARGET_BUFFER, NVN_FORMAT_R8, 0, 1}};
    NVNtextureBuilder b; ptrdiff_t (*voff)(const NVNtextureBuilder *, const NVNtextureView *) = proc("nvnTextureBuilderGetViewOffset");
#define NEW(t_, f_, fl_, w_, h_, d_, l_) do { memset(&b, 0, sizeof b); P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, t_); P(nvnTextureBuilderSetFormat)(&b, f_); P(nvnTextureBuilderSetFlags)(&b, fl_); P(nvnTextureBuilderSetSize3D)(&b, w_, h_, d_); P(nvnTextureBuilderSetLevels)(&b, l_); if ((fl_) & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) P(nvnTextureBuilderSetStride)(&b, 256); } while (0)
    for (unsigned i = 0; i < sizeof A / sizeof *A; i++) { NEW(A[i].target, A[i].format, A[i].flags, 64, A[i].target == NVN_TEXTURE_TARGET_BUFFER ? 1 : 64, 1, 1); size_t g = P(nvnTextureBuilderGetStorageAlignment)(&b); T(g == A[i].want, "storage alignment of %s: %zu, expected %zu", A[i].n, g, A[i].want); }
    // the start of level 1 of layer 2, as the finished texture answers it
    NEW(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA8, 0, 64, 64, 4, 3); NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetLevels)(&v, 1, 1); P(nvnTextureViewSetLayers)(&v, 2, 1); NVNtexture *t = TEX(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D_ARRAY, 64, 64, 4, 3);
    ptrdiff_t want = P(nvnTextureGetViewOffset)(t, &v), got = voff(&b, &v); T(got == want && want > 2 * 64 * 64 * 4, "offset of a view: %td from the builder, %td from the texture", got, want); free(t);
    // a tile of a sparse texture is 64 KB: 128 by 128 texels of 4 bytes; of 1024, 512, 256, 128, 64... texels four levels are made of whole tiles
    NVNtextureSparseTileLayout l; memset(&l, 0x55, sizeof l); t = TEX(NVN_FORMAT_RGBA8, .w = 1024, .h = 1024, .levels = 11, .flags = NVN_TEXTURE_FLAGS_SPARSE); P(nvnTextureGetSparseTileLayout)(t, &l);
    T(l.numTiledLevels == 4 && l.tileWidth == 128 && l.tileHeight == 128 && l.tileDepth == 1, "a sparse texture's tiles: %d by %d by %d, %d levels, expected 128 by 128 by 1, 4 levels", l.tileWidth, l.tileHeight, l.tileDepth, l.numTiledLevels); free(t);
    // memory for early depth tests: none for a colour format
    NEW(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_COMPRESSIBLE, 64, 64, 1, 1); size_t c0 = P(nvnTextureBuilderGetZCullStorageSize)(&b); NEW(NVN_TEXTURE_TARGET_2D, NVN_FORMAT_DEPTH24_STENCIL8, NVN_TEXTURE_FLAGS_COMPRESSIBLE, 64, 64, 1, 1); size_t z0 = P(nvnTextureBuilderGetZCullStorageSize)(&b);
    NVNtexture *ct = TEX(NVN_FORMAT_RGBA8), *zt = TEX(NVN_FORMAT_DEPTH24_STENCIL8, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); size_t c1 = P(nvnTextureGetZCullStorageSize)(ct), z1 = P(nvnTextureGetZCullStorageSize)(zt); free(ct); free(zt);
    T(!c0 && !c1, "depth-cull memory of a colour texture: %zu from the builder, %zu from the texture, expected none", c0, c1); T(z0 && z1, "depth-cull memory of a depth texture: %zu from the builder, %zu from the texture, expected some", z0, z1);
    NVNmultisampleState m; NVNboolean (*sl)(const void *) = proc("nvnMultisampleStateGetSampleLocationsEnable"), (*sg)(const void *) = proc("nvnMultisampleStateGetSampleLocationsGridEnable"); void (*sls)(void *, uint32_t) = proc("nvnMultisampleStateSetSampleLocationsEnable"), (*sgs)(void *, uint32_t) = proc("nvnMultisampleStateSetSampleLocationsGridEnable");
    P(nvnMultisampleStateSetDefaults)(&m); int d = sl(&m) | sg(&m) << 1; sls(&m, 1); int e = sl(&m) | sg(&m) << 1; sgs(&m, 1); sls(&m, 0); int f = sl(&m) | sg(&m) << 1; T(!d && e == 1 && f == 2, "sample position switches: %d %d %d, expected 0 1 2", d, e, f);
    NVNvertexAttribState as; NVNformat af = 1; ptrdiff_t ao = 1; memset(&as, 0xff, sizeof as); P(nvnVertexAttribStateSetDefaults)(&as); P(nvnVertexAttribStateGetFormat)(&as, &af, &ao); T(!af && !ao && !P(nvnVertexAttribStateGetStreamIndex)(&as), "a new vertex attribute: format %d, offset %td, stream %d, expected none", af, ao, P(nvnVertexAttribStateGetStreamIndex)(&as));
    int i1 = P(nvnDeviceGenerateDebugDomainId)(&dev, "one"), i2 = P(nvnDeviceGenerateDebugDomainId)(&dev, "two"); T(i2 == i1 + 1, "debug domains %d and %d, expected one after the other", i1, i2);
    size_t (*hs)(const NVNdevice *, uint64_t) = proc("nvnDeviceGetCommandHandleMemorySize"); static const uint64_t H_[4] = {0, 0x1234560000000002ull, 0x10000000006ull, 0x123456789abcdef0ull}; static const size_t S_[4] = {0, 0x48d158, 4, 0};
    for (int i = 0; i < 4; i++) T(hs(&dev, H_[i]) == S_[i], "size of command handle %#llx: %#zx, expected %#zx", (unsigned long long)H_[i], hs(&dev, H_[i]), S_[i]);
    uint64_t dc[8]; memset(dc, 0xa5, sizeof dc); void (*dd)(void *) = proc("nvnDeviceCommandBufferSetDefaults"), (*ds)(void *, void *) = proc("nvnDeviceCommandBufferSetDevice"), (*d1)(void *, size_t) = proc("nvnDeviceCommandBufferSetCommandMemorySize"), (*d2)(void *, size_t) = proc("nvnDeviceCommandBufferSetComputeMemorySize");
    dd(dc); T(dc[0] == 0xa5a5a5a5a5a5a5a5ull && !dc[1] && !dc[2] && !dc[3] && !dc[4] && !dc[5] && dc[6] == dc[0], "a device command buffer's defaults"); ds(dc, &dev); d1(dc, 0x1111); d2(dc, 0x2222); T(dc[0] == (uintptr_t)&dev && !dc[3] && dc[4] == 0x1111 && dc[5] == 0x2222, "a device command buffer's fields: %#llx %#llx %#llx", (unsigned long long)dc[0], (unsigned long long)dc[4], (unsigned long long)dc[5]);
#undef NEW
}
static void g_copycommands(void) {   // commands recorded apart, copied into another recording: the clears around them say when they ran
    NVNtexture *t = rt32(); begin(); target(t, NULL); clearf(1, 0, 0, 0); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, 0); clearf(2, 0, 0, 0); NVNcommandHandle h[2]; h[0] = P(nvnCommandBufferEndRecording)(&cmd);
    P(nvnCommandBufferBeginRecording)(&cmd); target(t, NULL); clearf(3, 0, 0, 0); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, 4 * K); h[1] = P(nvnCommandBufferEndRecording)(&cmd); memset(base + O_OUT, 0xff, 64 * K);
    P(nvnCommandBufferBeginRecording)(&cmd); target(t, NULL); clearf(4, 0, 0, 0); P(nvnCommandBufferCopyCommands)(&cmd, 1, &h[0]); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, 8 * K); P(nvnCommandBufferCopyCommands)(&cmd, 2, h); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, 12 * K); submit();
    static const float want[4] = {1, 3, 2, 3}; for (int i = 0; i < 4; i++) T(px((size_t)i * 4 * K, 3, 3)[0] == want[i], "copied commands, picture %d: %g, expected %g", i, px((size_t)i * 4 * K, 3, 3)[0], want[i]); free(t);
}
static void g_pause(void) {   // transform feedback of three draws, the second while it is paused; the control words then let a later recording go on behind the third
    if (!vka_tf_enabled()) { g_limits++; printf("LIMIT transform feedback: not on this driver\n"); return; }
    NVNprogram *cp = capture_program(); NVNtexture *t = rt32(); float *v = (float *)(base + O_VTX); uintptr_t a = (uintptr_t)v; memset(v, 0x7f, 4 * K); NVNbufferRange r = {a, 256}; begin(); states(); target(t, NULL);
    for (int part = 0; part < 2; part++) {
        if (part) { begin(); states(); target(t, NULL); }
        P(nvnCommandBufferSetRasterizerDiscard)(&cmd, 1); P(nvnCommandBufferBindProgram)(&cmd, program(-1, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); P(nvnCommandBufferBindProgram)(&cmd, cp, NVN_SHADER_STAGE_VERTEX_BIT); vs_const(-1, -1, 2, 2, 0.5f);
        P(nvnCommandBufferBindTransformFeedbackBuffers)(&cmd, 0, 1, &r);
        if (!part) { P(nvnCommandBufferBeginTransformFeedback)(&cmd, 0); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3); P(nvnCommandBufferPauseTransformFeedback)(&cmd, a + 1024); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3); }
        P(nvnCommandBufferResumeTransformFeedback)(&cmd, a + 1024); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 1, 3); if (part) P(nvnCommandBufferEndTransformFeedback)(&cmd, a + 1056); else P(nvnCommandBufferPauseTransformFeedback)(&cmd, a + 1024);
        P(nvnCommandBufferSetRasterizerDiscard)(&cmd, 0); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 0); submit();
    }
    static const float want[18] = {0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 1}; int bad = 0; while (bad < 18 && v[bad] == want[bad]) bad++; T(bad == 18, "feedback paused and resumed: word %d is %g, expected %g", bad, v[bad % 18], want[bad % 18]);
    uint32_t end; memcpy(&end, v + 18, 4); T(end == 0x7f7f7f7f, "feedback paused and resumed: a draw too many was written (%#x)", end); free(t);
}
static void g_controlmemory(void) {   // the game is asked for more control memory only while it wants to be
    static uint8_t few[32] __attribute__((aligned(16))); void (*en)(NVNcommandBuffer *, uint32_t) = proc("nvnCommandBufferSetControlMemoryCallbackEnabled"); void (*prio)(NVNcommandBuffer *, uint32_t) = proc("nvnCommandBufferSetComputeWorkloadPriority"); int n[3];
    for (int k = 0; k < 3; k++) { NVNcommandBuffer c; CHECK(P(nvnCommandBufferInitialize)(&c, &dev)); P(nvnCommandBufferSetMemoryCallback)(&c, on_memory); P(nvnCommandBufferSetMemoryCallbackData)(&c, NULL); P(nvnCommandBufferAddCommandMemory)(&c, &pool, O_CMD, M); P(nvnCommandBufferAddControlMemory)(&c, few, sizeof few);
        if (k) en(&c, k == 2); g_ctl_calls = 0; P(nvnCommandBufferBeginRecording)(&c); for (int i = 0; i < 20; i++) prio(&c, 1); P(nvnCommandBufferEndRecording)(&c); n[k] = g_ctl_calls; P(nvnCommandBufferFinalize)(&c); }
    T(n[0] > 0 && !n[1] && n[2] > 0, "asked for control memory %d times by default, %d switched off, %d on", n[0], n[1], n[2]);
}
static void g_shadersext(void) {   // a program from shaders with the extension field: the same program as without it
    static uint8_t ctl[0x880]; static const uint32_t head[2] = {0x98761234, 1}; memcpy(ctl, head, 8); memcpy(ctl + 0x6dc, &(uint16_t){8}, 2); ctl[0x6e8] = 1; struct { NVNbufferAddress data; const void *control; uint64_t ext; } x = {0, ctl, 0}; NVNshaderData s = {0, ctl};
    NVNboolean (*set)(NVNprogram *, int, const void *) = proc("nvnProgramSetShadersExt"); static NVNprogram p, q; CHECK(P(nvnProgramInitialize)(&p, &dev) && P(nvnProgramInitialize)(&q, &dev)); int ok = P(nvnProgramSetShaders)(&q, 1, &s), ex = set(&p, 1, &x); uint8_t a[8] = {0}, b[8] = {1};
    int ka = prog_key((prog_t *)&q, 0, a), kb = ex && prog_key((prog_t *)&p, 0, b); T(ok && ex && ka && kb && !memcmp(a, b, 8), "a program made with ProgramSetShadersExt: answer %d, its shader %s", ex, kb ? "another" : "missing");
}
// Console programs that no compute or pixel test can run: a mesh workgroup reads its number and writes a quad over four of the 16 columns; behind a task, whose payload holds 3 times the
// task's number modulo 4, the same; a geometry program's two strips, columns 0 to 3 and 8 to 11, which a lost cut would join
static void g_consoleprogs(void) {
    static const char *const N[] = {"mesh", "mesh behind a task", "geometry, stream in a register", "geometry, stream in a constant", "geometry, stream as an immediate", "geometry, Switch 2"}; static const int S[] = {S_MSX, S_MSTX, S_GSM1, S_GSM2, S_GSM3, S_GSA};
    float w1[4] = {1, 1, 1, 1}; NVNtexture *t = rt32();
    if (!V.geom) { printf("LIMIT console programs: the driver has no geometry shaders\n"); g_limits++; }
    for (int k = 0; k < (V.geom ? 6 : 2); k++) for (int n = 1; n <= (k < 2 ? 4 : 1); n++) {
        begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); if (k < 2) { P(nvnCommandBufferBindProgram)(&cmd, program(S[k], S_FSF, -1), 0xff); ubo(NVN_SHADER_STAGE_FRAGMENT, w1, 16); ((void (*)(NVNcommandBuffer *, int, int))proc("nvnCommandBufferDrawMeshTasks"))(&cmd, 0, n); }
        else quad(S[k], S_FSF, w1, 16, 0);
        read_rt(t, 0); submit(); int bad = 0, want = k == 0 ? (1 << n) - 1 : k == 1 ? (n > 0) | (n > 1) << 3 | (n > 2) << 2 | (n > 3) << 1 : 5;
        for (int i = 0; i < W * H; i++) bad += (((float *)out(0))[4 * i] != 0) != (want >> (i % W / 4) & 1);
        T(!bad, "console program, %s, %d: %d pixels wrong", N[k], n, bad); }
    free(t);
}
// A pixel shader that reads its triangle's corners (vka_spv_corners.c): each pixel has the three values of the triangle over it, and what it puts together from them is what the rasterizer interpolates
static void g_corners(void) {
    if (!V.geom) { printf("LIMIT corners: the driver has no geometry shaders\n"); g_limits++; return; }
    NVNtexture *t = rt32();
  for (int mesh = 0; mesh < 2; mesh++) { const char *by = mesh ? "mesh" : "vertex"; if (mesh && !V.memu) { printf("LIMIT corners behind the device's own mesh shaders\n"); g_limits++; break; }
    begin(); states(); target(t, NULL); clearf(0, 0, 0, 0);
    if (mesh) { P(nvnCommandBufferBindProgram)(&cmd, program(S_MSC, S_FSC, -1), 0xff); ((void (*)(NVNcommandBuffer *, int, int))proc("nvnCommandBufferDrawMeshTasks"))(&cmd, 0, 1); } else quad(S_VSC, S_FSC, NULL, 0, 0.5f);
    read_rt(t, 0); submit(); int own = 0, persp = 0, flat = 0, two[2] = {0};
    for (int i = 0; i < W * H; i++) {
        const float *p = (float *)out(0) + 4 * i; int v = (int)p[0], a = v / 10000 - 10, b = v / 100 % 100 - 10, c = v % 100 - 10, set = a >= 0 && b >= 0 && c >= 0 && a < 4 && b < 4 && c < 4 ? 1 << a | 1 << b | 1 << c : 0;
        own += set != 7 && set != 14; two[set == 14]++; persp += !near(p[1], p[2], 1e-3f) || p[1] < 0.2f; flat += !near(p[3], 10 + (i % W + 0.5f) / W + 2 * (i / W + 0.5f) / H, 1e-3f) && !near(p[3], 10 + (i % W + 0.5f) / W + 2 * (H - i / W - 0.5f) / H, 1e-3f);
    }
    T(!own && two[0] && two[1], "corners, %s shader: %d pixels without their triangle's three values (%d and %d of the two triangles)", by, own, two[0], two[1]); T(!persp, "corners, %s shader: %d pixels where the corners do not give the interpolated value", by, persp); T(!flat, "corners, %s shader: %d pixels wrong without perspective", by, flat); }
    free(t);
}
// Presenting: the textures come round in order, and on Android what a window without a screen (an AImageReader) receives is each frame's own picture, whole and cropped. Row 0 is the top
#ifndef __APPLE__   // (the Mac build says __ANDROID__ too)
#include <dlfcn.h>
void nxhost_set_window(struct ANativeWindow *w);
static struct { int (*make)(int32_t, int32_t, int32_t, uint64_t, int32_t, void **), (*window)(void *, struct ANativeWindow **), (*latest)(void *, void **), (*data)(void *, int, uint8_t **, int *), (*stride)(void *, int, int32_t *), (*size)(void *, int32_t *); void (*drop)(void *); void *r; } g_ir;
static int screen_make(void) {
    void *h = dlopen("libmediandk.so", RTLD_NOW); struct ANativeWindow *w = NULL; if (!h) return 0;
    *(void **)&g_ir.make = dlsym(h, "AImageReader_newWithUsage"); *(void **)&g_ir.window = dlsym(h, "AImageReader_getWindow"); *(void **)&g_ir.latest = dlsym(h, "AImageReader_acquireLatestImage"); *(void **)&g_ir.data = dlsym(h, "AImage_getPlaneData");
    *(void **)&g_ir.stride = dlsym(h, "AImage_getPlaneRowStride"); *(void **)&g_ir.size = dlsym(h, "AImage_getWidth"); *(void **)&g_ir.drop = dlsym(h, "AImage_delete");
    if (!g_ir.make || !g_ir.window || !g_ir.latest || !g_ir.data || !g_ir.stride || !g_ir.drop || g_ir.make(320, 180, 1 /* RGBA_8888 */, 3 /* CPU_READ_OFTEN */, 4, &g_ir.r) || g_ir.window(g_ir.r, &w)) return 0;
    nxhost_set_window(w); return 1;
}
static int screen_next(uint32_t out[3]) {   // the newest frame within 3 s: a pixel of the left half, of the right half, and of the top edge
    for (int k = 0; k < 600; k++) { void *im = NULL; uint8_t *d = NULL; int n = 0; int32_t s = 0;
        if (!g_ir.latest(g_ir.r, &im) && im) { int ok = !g_ir.data(im, 0, &d, &n) && !g_ir.stride(im, 0, &s) && s >= 1280; if (ok) { memcpy(out, d + 90 * s + 80 * 4, 4); memcpy(out + 1, d + 90 * s + 240 * 4, 4); memcpy(out + 2, d + 5 * s + 160 * 4, 4); } g_ir.drop(im); return ok; }
        usleep(5000); }
    return 0;
}
#else
int mtl_link_active(void) { return 0; }   // the phone's display clock (vka_tick.c) is not in the Mac's build

void vka_tick_note(uint64_t a, uint64_t b) { (void)a; (void)b; }
void vka_tick_skip(void) {}
static int screen_make(void) { return 0; }
static int screen_next(uint32_t out[3]) { (void)out; return 0; }
#endif
static void g_present(void) {
    enum { PW = 320, PH = 180 }; int screen = screen_make(); uint64_t wb[32] = {0}, win[64] = {0}; NVNwindowBuilder *b = (NVNwindowBuilder *)wb; NVNwindow *w = (NVNwindow *)win; NVNtexture *t[3]; NVNsync s; memset(&s, 0, sizeof s);
    for (int i = 0; i < 3; i++) t[i] = TEX(NVN_FORMAT_RGBA8, .w = PW, .h = PH, .flags = NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    P(nvnWindowBuilderSetDevice)(b, &dev); P(nvnWindowBuilderSetDefaults)(b); P(nvnWindowBuilderSetTextures)(b, 3, t); T(P(nvnWindowInitialize)(w, b), "the window is not made"); P(nvnSyncInitialize)(&s, &dev);
    for (int f = 0; f < 9; f++) {
        int i = -1; int r = P(nvnWindowAcquireTexture)(w, &s, &i); T(!r && i == f % 3, "frame %d: acquire gives texture %d, answer %d", f, i, r); if (i < 0 || i > 2) i = 0;
        P(nvnQueueWaitSync)(&queue, &s); int crop = f >= 5; float a = (f + 1) / 10.f; begin(); states(); target(t[i], NULL); clearf(a, 0, 0, 1);
        P(nvnCommandBufferSetScissor)(&cmd, PW / 2, 0, PW / 2, PH); clearf(0, a, 0, 1); P(nvnCommandBufferSetScissor)(&cmd, 0, 0, PW, PH / 8); clearf(0, 0, a, 1); P(nvnCommandBufferSetScissor)(&cmd, 0, 0, PW, PH); submit();
        if (crop) P(nvnWindowSetCrop)(w, PW / 2, PH / 4, PW / 2, PH / 2); P(nvnQueuePresentTexture)(&queue, w, i); P(nvnQueueFlush)(&queue); if (!screen) continue;
        uint32_t got[3] = {0}, v = (uint32_t)(a * 255 + 0.5f), L = 0xff000000u | v, R = 0xff000000u | v << 8, U = 0xff000000u | v << 16; int ok = screen_next(got);
        #define SAME(x, y) (abs((int)((x) & 255) - (int)((y) & 255)) < 3 && abs((int)((x) >> 8 & 255) - (int)((y) >> 8 & 255)) < 3 && abs((int)((x) >> 16 & 255) - (int)((y) >> 16 & 255)) < 3)
        T(ok && SAME(got[0], crop ? R : L) && SAME(got[1], R) && SAME(got[2], crop ? R : U), "frame %d%s: %s, left %08x, right %08x, top %08x, expected %08x %08x %08x", f, crop ? " cropped" : "", ok ? "shown" : "nothing shown", got[0], got[1], got[2], crop ? R : L, R, crop ? R : U);
    }
    if (!screen) { printf("LIMIT presenting: no window here, only the order of the textures\n"); g_limits++; }
    P(nvnSyncFinalize)(&s); P(nvnWindowFinalize)(w); for (int i = 0; i < 3; i++) free(t[i]);
#ifndef __APPLE__   // (the Mac build says __ANDROID__ too)
    if (screen) nxhost_set_window(NULL);
#endif
}
// Calls without a visible effect: between two draws each must leave the state, the first draw and its object's neighbours alone. Not counted as proven: leaving the call out changes nothing. The second value: its first argument is a pointer
static void g_quiet(void) {
    static const struct { const char *n; int ptr; } Q[] = {{"nvnBufferFinalize", 1}, {"nvnSamplerFinalize", 1}, {"nvnCommandBufferSetShaderScratchMemory", 1}, {"nvnDeviceRegisterFastClearColor", 1}, {"nvnCommandBufferSetTiledCacheAction", 0}, {"nvnCommandBufferRestoreZCullData", 1}, {"nvnDeviceRegisterFastClearDepth", 1}, {"nvnMemoryPoolSetDebugLabel", 1}, {"nvnTexturePoolFinalize", 1}, {"nvnBufferInvalidateMappedRange", 1}, {"nvnCommandBufferSaveZCullData", 1}, {"nvnCommandBufferSetTiledCacheTileSize", 0}, {"nvnTextureFlushTexels", 1}, {"nvnBufferSetDebugLabel", 1}, {"nvnCommandBufferSetColorReductionEnable", 0}, {"nvnCommandBufferSetComputeOverlapMode", 0}, {"nvnCommandBufferSetGeometryProcessingMode", 0}, {"nvnCommandBufferSetRecordingMode", 0}, {"nvnCommandBufferSetStencilCullCriteria", 0}, {"nvnEventFinalize", 1}, {"nvnMemoryPoolInvalidateMappedRange", 1}, {"nvnTextureSetDebugLabel", 1}, {"nvnCommandBufferSetColorReductionThresholds", 1}, {"nvnDeviceRegisterFastClearColorui", 1}, {"nvnTextureInvalidateTexels", 1}, {"nvnCommandBufferInsertDebugMarkerCompute", 1}, {"nvnCommandBufferPopDebugGroupGraphics", 1}, {"nvnProgramSetDebugLabel", 1}, {"nvnSamplerPoolSetDebugLabel", 1}, {"nvnSamplerSetDebugLabel", 1}, {"nvnSyncSetDebugLabel", 1}, {"nvnTexturePoolSetDebugLabel", 1}, {"nvnCommandBufferInsertDebugMarker", 1}, {"nvnCommandBufferPopDebugGroup", 1}, {"nvnCommandBufferPopDebugGroupCompute", 1}, {"nvnCommandBufferPushDebugGroup", 1}, {"nvnCommandBufferPushDebugGroupGraphics", 1}, {"nvnCommandBufferSetDebugLabel", 1}, {"nvnCommandBufferSetZCullZF32CompressionEnable", 0}, {"nvnDeviceIsExternalDebuggerAttached", 1}, {"nvnDeviceRegisterFastClearColori", 1}, {"nvnQueueSetDebugLabel", 1}, {"nvnWindowSetDebugLabel", 1}, {"nvnBufferGetDebugID", 1}, {"nvnCommandBufferDiscardColor", 0}, {"nvnCommandBufferDiscardDepthStencil", 0}, {"nvnCommandBufferInsertDebugMarkerDynamic", 1}, {"nvnCommandBufferInsertDebugMarkerGraphics", 1}, {"nvnCommandBufferInsertDebugMarkerStatic", 1}, {"nvnCommandBufferOverrideSubtileSize", 0}, {"nvnCommandBufferPopDebugGroupId", 1}, {"nvnCommandBufferPushDebugGroupCompute", 1}, {"nvnCommandBufferPushDebugGroupDynamic", 1}, {"nvnCommandBufferPushDebugGroupStatic", 1}, {"nvnCommandBufferSetGraphicsWorkloadPriority", 0}, {"nvnDeviceSetDebugLabel", 1}, {"nvnDeviceSetIntermediateShaderCache", 1}, {"nvnQueueGetTotalComputeMemoryUsed", 1}, {"nvnQueueGetTotalControlMemoryUsed", 1}, {"nvnQueueResetMemoryUsageCounts", 1}, {"nvnSamplerGetDebugID", 1}, {"nvnTextureGetDebugID", 1}};
    NVNtexture *t = rt32(); static uint64_t obj[80], arg[64]; int done = 0, none = 0;
    for (unsigned i = 0; i < sizeof Q / sizeof *Q; i++) {
        uint64_t (*f)(void *, uint64_t, uint64_t, uint64_t, uint64_t) = proc(Q[i].n); if (!f) { none++; continue; }
        const char *n = Q[i].n; float v = 0.25f + i / 128.f; memset(obj, 0, sizeof obj); memset(arg, 0, sizeof arg); int cb = !strncmp(n, "nvnCommandBuffer", 16); void *o = cb ? (void *)&cmd : !strncmp(n, "nvnDevice", 9) ? (void *)&dev : !strncmp(n, "nvnQueue", 8) ? (void *)&queue : (void *)obj;
        begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferSetScissor)(&cmd, 0, 0, W / 2, H); quad(S_VS, S_FSF, (float[4]){v, v, v, v}, 16, 0.5f);
        f(o, Q[i].ptr ? (uint64_t)(uintptr_t)arg : 0, Q[i].ptr ? (uint64_t)(uintptr_t)(arg + 32) : 0, 0, 0);
        P(nvnCommandBufferSetScissor)(&cmd, 0, 0, W, H / 2); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, 0); submit();
        int bad = 0; for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) bad += px(0, x, y)[0] != (x < W / 2 || y < H / 2 ? v : 0); T(!bad, "%s between two draws: %d pixels wrong", n, bad); done++;
    }
    printf("NOTE quiet: %d calls between draws, %d not known here\n", done, none); free(t);
}
