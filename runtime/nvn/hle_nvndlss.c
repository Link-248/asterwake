// NVN, one part: NVN2's DLSS
#include "hle_nvn_parts.h"


// ---------- NVN2's DLSS ----------
// A Switch 2 game calls DLSS through NVN itself (Fire Emblem Fortune's Weave's gfxa::TaskDLSS: main+0x1913b48 makes the network, main+0xb70f00 evaluates it): a neural network on NVIDIA's GPU, with
// no counterpart here. The replay draws a stand-in from the same things (colour, depth, motion vectors at the input's size, the jitter, a history reset): on Vulkan, vka_exec.c dlss_eval
// The builder owns a fixed 32-ID array. Only the output configuration is needed after initialization.
typedef struct {
    NVNdevice *dev;
    const NVNtexturePool *pool;
    void *mem;
    size_t size;
    uint32_t flags;
    int32_t method, preset, w, h, entries, ids[32];
} dlss_builder_t;
typedef struct { uint32_t id; int32_t w, h; uint32_t flags; int32_t max_w, max_h; } dlss_net_t;
typedef struct {
    const NVNtexture *tex[DLSS_TEXTURES];
    int32_t iw, ih, base[DLSS_TEXTURES][2];
    float mv[2], jitter[2], pre_exposure;
    uint32_t reset;
    int32_t index;
} dlss_params_t;
_Static_assert(sizeof(dlss_builder_t) <= 0xc0 && sizeof(dlss_params_t) <= 0xc0, "DLSS object bounds");
static inline int dlss_ceil_div(int v, int d) { return (int)(((int64_t)v + d - 1) / d); }
// The output is this many times the input, by the builder's method (read from the game's choice at main+0x1913c24: output / input of 2 and under is 0, 3 is 1, 1 is 2)
static int dlss_factor(int method) { return method == 1 ? 3 : method == 2 ? 1 : 2; }
NVN_NOPROTO(nvnDlssNetworkBuilderSetDefaults, void, dlss_builder_t *b) {
    // SetDevice may precede SetDefaults.
    memset((char *)b + offsetof(dlss_builder_t, pool), 0, sizeof *b - offsetof(dlss_builder_t, pool));
    b->entries = 1;
}
NVN_NOPROTO(nvnDlssNetworkBuilderSetDevice, void, dlss_builder_t *b, NVNdevice *d) { b->dev = d; }
NVN_NOPROTO(nvnDlssNetworkBuilderSetOutputResolution, void, dlss_builder_t *b, int w, int h) { b->w = w; b->h = h; }
NVN_NOPROTO(nvnDlssNetworkBuilderSetMethod, void, dlss_builder_t *b, int m) { b->method = m; }
NVN_NOPROTO(nvnDlssNetworkBuilderSetPreset, void, dlss_builder_t *b, int p) { b->preset = p; }
NVN_NOPROTO(nvnDlssNetworkBuilderSetFlags, void, dlss_builder_t *b, uint32_t f) { b->flags = f; }
NVN_NOPROTO(nvnDlssNetworkBuilderSetMaxEvaluationEntries, void, dlss_builder_t *b, int n) { b->entries = n; }
NVN_NOPROTO(nvnDlssNetworkBuilderSetTextureIDs, void, dlss_builder_t *b, const NVNtexturePool *pool, const int *ids) {
    b->pool = pool;
    memmove(b->ids, ids, sizeof b->ids);
}
NVN_NOPROTO(nvnDlssNetworkBuilderSetStorage, void, dlss_builder_t *b, void *mem, size_t n) { b->mem = mem; b->size = n; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetDevice, NVNdevice *, const dlss_builder_t *b) { return b->dev; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetFlags, uint32_t, const dlss_builder_t *b) { return b->flags; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetMaxEvaluationEntries, int, const dlss_builder_t *b) { return b->entries; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetMemory, void *, const dlss_builder_t *b) { return b->mem; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetMemorySize, size_t, const dlss_builder_t *b) { return b->size; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetMethod, int, const dlss_builder_t *b) { return b->method; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetOutputResolution, void, const dlss_builder_t *b, int *w, int *h) { *w = b->w; *h = b->h; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetPreset, int, const dlss_builder_t *b) { return b->preset; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetTextureIDs, void, const dlss_builder_t *b, int *ids) { memmove(ids, b->ids, sizeof b->ids); }
NVN_NOPROTO(nvnDlssNetworkBuilderGetTexturePool, const NVNtexturePool *, const dlss_builder_t *b) { return b->pool; }
NVN_NOPROTO(nvnDlssNetworkBuilderGetStorageSize, size_t, const dlss_builder_t *b) { (void)b; return 0x1000; }   // the stand-in keeps its memory on the host's side; a page, for a game that allocates what it is told
// The argument order is NGX's NGX_DLSS_GET_OPTIMAL_SETTINGS: optimal, largest and smallest input, sharpness (the game stores them so at main+0x1913cfc). One input size per method: no dynamic range
NVN_NOPROTO(nvnDlssNetworkBuilderGetOptimalSettings, NVNboolean, const dlss_builder_t *b, int *ow, int *oh, int *maxw, int *maxh, int *minw, int *minh, float *sharp) {
    int f = dlss_factor(b->method), w = dlss_ceil_div(b->w, f), h = dlss_ceil_div(b->h, f);
    if (ow) *ow = w;
    if (oh) *oh = h;
    if (maxw) *maxw = w;
    if (maxh) *maxh = h;
    if (minw) *minw = w;
    if (minh) *minh = h;
    if (sharp) *sharp = 0;
    return 1;
}
// NGX's feature flags the stand-ins do not follow, as text for the log; NULL when the game's are met. They read colour as HDR or not (1) and depth either way round (8), and always
// take motion vectors at the input's size (2) without the jitter in them (4). Sharpening (0x20) and automatic exposure (0x40) are theirs to choose
static const char *dlss_unmet(uint32_t flags) {
    if (!(flags & 2)) return flags & 4 ? "motion vectors at the output's size, with the jitter in them" : "motion vectors at the output's size";
    return flags & 4 ? "motion vectors with the jitter in them" : flags & ~0x6fu ? "a flag not known here" : NULL;
}
NVN_NOPROTO(nvnDlssNetworkInitialize, NVNboolean, dlss_net_t *n, const dlss_builder_t *b) {
    // Finalize and Initialize can reuse the same storage between two recorded evaluations.
    static _Atomic uint32_t next;
    *n = (dlss_net_t){atomic_fetch_add_explicit(&next, 1, memory_order_relaxed) + 1, b->w, b->h, b->flags, b->w, b->h};
    LOGQ(nvn, "[nvn] DLSS network %dx%d, method %d (input 1/%d), preset %d, flags %#x: the Vulkan stand-in draws it (vka_exec.c dlss_eval)", b->w, b->h, b->method, dlss_factor(b->method), b->preset, b->flags);
    const char *unmet = dlss_unmet(b->flags); if (unmet) ONCE_LOG("[RED] DLSS flags %#x: %s, which the stand-in does not follow; edges may smear when things move", b->flags, unmet);
    return 1;
}
NVN_NOPROTO(nvnDlssNetworkFinalize, void, dlss_net_t *n) { (void)n; }
// A new output size, up to the one the network was made for (the console's driver, sdk+0x6599d0: a larger one is refused, else its optimal settings are asked again for that
// output). The evaluations recorded from here on fill that much of their output texture. Star Fox calls this once at start with 768x432, the size of its 3D targets
NVN_NOPROTO(nvnDlssNetworkResize, NVNboolean, dlss_net_t *n, int w, int h) {
    if (w > n->max_w || h > n->max_h) return 0;
    n->w = w; n->h = h;
    ONCE_LOGQ(nvn, "DLSS network of %dx%d resized to %dx%d", n->max_w, n->max_h, w, h);
    return 1;
}
NVN_NOPROTO(nvnDlssParametersSetDefaults, void, dlss_params_t *p) { memset(p, 0, sizeof *p); p->pre_exposure = 1; p->mv[0] = p->mv[1] = 1; }
static void dlss_set_tex(dlss_params_t *p, int k, const NVNtexture *t, const NVNtextureView *v) {
    p->tex[k] = t;
    if (v) ONCE_LOG("[RED] DLSS parameter %d given a texture view: the whole texture is used", k);
}
NVN_NOPROTO(nvnDlssParametersSetInputColor, void, dlss_params_t *p, const NVNtexture *t, const NVNtextureView *v) { dlss_set_tex(p, DLSS_COLOR, t, v); }
NVN_NOPROTO(nvnDlssParametersSetDepth, void, dlss_params_t *p, const NVNtexture *t, const NVNtextureView *v) { dlss_set_tex(p, DLSS_DEPTH, t, v); }
NVN_NOPROTO(nvnDlssParametersSetMotionVectors, void, dlss_params_t *p, const NVNtexture *t, const NVNtextureView *v) { dlss_set_tex(p, DLSS_MOTION, t, v); }
NVN_NOPROTO(nvnDlssParametersSetOutputColor, void, dlss_params_t *p, const NVNtexture *t, const NVNtextureView *v) { dlss_set_tex(p, DLSS_OUTPUT, t, v); }
NVN_NOPROTO(nvnDlssParametersSetBiasCurrentColorMask, void, dlss_params_t *p, const NVNtexture *t, const NVNtextureView *v) { dlss_set_tex(p, DLSS_BIAS, t, v); }
NVN_NOPROTO(nvnDlssParametersSetExposureTexture, void, dlss_params_t *p, const NVNtexture *t, const NVNtextureView *v) { dlss_set_tex(p, DLSS_EXPOSURE, t, v); }
NVN_NOPROTO(nvnDlssParametersSetInputSubrectangleSize, void, dlss_params_t *p, int w, int h) { p->iw = w; p->ih = h; }
NVN_NOPROTO(nvnDlssParametersSetInputColorSubrectangleBase, void, dlss_params_t *p, int x, int y) { p->base[DLSS_COLOR][0] = x; p->base[DLSS_COLOR][1] = y; }
NVN_NOPROTO(nvnDlssParametersSetDepthSubrectangleBase, void, dlss_params_t *p, int x, int y) { p->base[DLSS_DEPTH][0] = x; p->base[DLSS_DEPTH][1] = y; }
NVN_NOPROTO(nvnDlssParametersSetMotionVectorSubrectangleBase, void, dlss_params_t *p, int x, int y) { p->base[DLSS_MOTION][0] = x; p->base[DLSS_MOTION][1] = y; }
NVN_NOPROTO(nvnDlssParametersSetOutputSubrectangleBase, void, dlss_params_t *p, int x, int y) { p->base[DLSS_OUTPUT][0] = x; p->base[DLSS_OUTPUT][1] = y; }
NVN_NOPROTO(nvnDlssParametersSetBiasCurrentColorSubrectangleBase, void, dlss_params_t *p, int x, int y) { p->base[DLSS_BIAS][0] = x; p->base[DLSS_BIAS][1] = y; }
NVN_NOPROTO(nvnDlssParametersSetMotionVectorScale, void, dlss_params_t *p, float x, float y) { p->mv[0] = x; p->mv[1] = y; }
NVN_NOPROTO(nvnDlssParametersSetJitterOffset, void, dlss_params_t *p, float x, float y) { p->jitter[0] = x; p->jitter[1] = y; }
NVN_NOPROTO(nvnDlssParametersSetPreExposure, void, dlss_params_t *p, float e) { p->pre_exposure = e; }
NVN_NOPROTO(nvnDlssParametersSetHistoryReset, void, dlss_params_t *p, uint32_t on) { p->reset = on & 0xff; }   // an NVNboolean: only its low 8 bits are the guest's
NVN_NOPROTO(nvnDlssParametersSetEvaluationIndex, void, dlss_params_t *p, int i) { p->index = i; }
NVN_NOPROTO(nvnDlssParametersGetEvaluationIndex, int, const dlss_params_t *p) { return p->index; }
NVN_NOPROTO(nvnDlssParametersGetHistoryReset, NVNboolean, const dlss_params_t *p) { return p->reset; }
NVN_NOPROTO(nvnDlssParametersGetPreExposure, float, const dlss_params_t *p) { return p->pre_exposure; }
NVN_NOPROTO(nvnDlssParametersGetInputSubrectangleSize, void, const dlss_params_t *p, int *w, int *h) { *w = p->iw; *h = p->ih; }
NVN_NOPROTO(nvnDlssParametersGetMotionVectorScale, void, const dlss_params_t *p, float *x, float *y) {
    *x = p->mv[0]; *y = p->mv[1];
}
NVN_NOPROTO(nvnDlssParametersGetJitterOffset, void, const dlss_params_t *p, float *x, float *y) {
    *x = p->jitter[0]; *y = p->jitter[1];
}
NVN_NOPROTO(nvnDlssParametersGetInputColorSubrectangleBase, void, const dlss_params_t *p, int *x, int *y) {
    *x = p->base[DLSS_COLOR][0]; *y = p->base[DLSS_COLOR][1];
}
NVN_NOPROTO(nvnDlssParametersGetDepthSubrectangleBase, void, const dlss_params_t *p, int *x, int *y) {
    *x = p->base[DLSS_DEPTH][0]; *y = p->base[DLSS_DEPTH][1];
}
NVN_NOPROTO(nvnDlssParametersGetMotionVectorSubrectangleBase, void, const dlss_params_t *p, int *x, int *y) {
    *x = p->base[DLSS_MOTION][0]; *y = p->base[DLSS_MOTION][1];
}
NVN_NOPROTO(nvnDlssParametersGetOutputSubrectangleBase, void, const dlss_params_t *p, int *x, int *y) {
    *x = p->base[DLSS_OUTPUT][0]; *y = p->base[DLSS_OUTPUT][1];
}
NVN_NOPROTO(nvnDlssParametersGetBiasCurrentColorSubrectangleBase, void, const dlss_params_t *p, int *x, int *y) {
    *x = p->base[DLSS_BIAS][0]; *y = p->base[DLSS_BIAS][1];
}
// Debug overlay setters: the host's DLSS stand-in (GSR2 / FSR1 on Android) has no debug overlay
NVN_NOPROTO(nvnDlssParametersSetOverlayDebugLayer, void, dlss_params_t *p, int layer, uint32_t on) { (void)p; (void)layer; (void)on; }
NVN_NOPROTO(nvnDlssParametersSetOverlayFullScreen, void, dlss_params_t *p, uint32_t on) { (void)p; (void)on; }
NVN_NOPROTO(nvnDlssParametersSetOverlayJitterDebug, void, dlss_params_t *p, uint32_t on) { (void)p; (void)on; }
NVN_NOPROTO(nvnDlssParametersSetOverlayShowNans, void, dlss_params_t *p, uint32_t on) { (void)p; (void)on; }
NVN_NOPROTO(nvnCommandBufferEvaluateDlss, void, NVNcommandBuffer *c, const dlss_net_t *n, const dlss_params_t *p) {
    p_dlss *o = REC_SNAP(c, OP_DLSS, p_dlss, DLSS_TEXTURES);
    for (int k = 0; k < DLSS_TEXTURES; k++) {
        o->tex[k] = tex_snap(o, SNAP_OFF(p_dlss), k, p->tex[k], (uint64_t)__builtin_return_address(0));
        memcpy(o->base[k], p->base[k], sizeof o->base[k]);
    }
    o->net = n->id; o->iw = p->iw; o->ih = p->ih; o->ow = n->w; o->oh = n->h; o->flags = n->flags;
    memcpy(o->mv, p->mv, sizeof o->mv); memcpy(o->jitter, p->jitter, sizeof o->jitter); o->pre_exposure = p->pre_exposure; o->reset = p->reset != 0;
}

// Record a flat c[24] offset. A partial update must stay within its selected block.
static void push_const(NVNcommandBuffer *c, int compute, uint64_t block, uint64_t off, uint64_t n, const void *data) {
    if (!nvn_push_range(compute, block, off, n) || !data) { static int k; if (k++ < 8) LOG("[RED] invalid %s push constants block %llu at %#llx + %#llx", compute ? "compute" : "graphics", (unsigned long long)block, (unsigned long long)off, (unsigned long long)n); return; }
    if (!n) return;
    off += block * DMSH_PUSH_SIZE;
    p_push_const *r = RECN(c, OP_PUSH_CONST, p_push_const, data, n); r->compute = (uint16_t)compute; r->offset = (uint16_t)off; r->size = (uint32_t)n; memcpy(r->data, data, n);
}
NVN_NOPROTO(nvnCommandBufferPushGraphicsConstants, void, NVNcommandBuffer *c, uint64_t w, uint64_t off, uint64_t n, const void *data) { push_const(c, 0, w, off, n, data); }
NVN_NOPROTO(nvnCommandBufferPushComputeConstants, void, NVNcommandBuffer *c, uint64_t w, uint64_t off, uint64_t n, const void *data) { push_const(c, 1, w, off, n, data); }
// Deferred commands borrow the source through execution. The record is fixed size.
static void push_deferred(NVNcommandBuffer *c, int cs, int block, size_t off, size_t n, const void *data) {
    if (!n) return;
    if (!data || !nvn_push_range(cs, block, off, n)) {
        ONCE_LOG("[RED] invalid deferred constants block %d at %#zx + %#zx", block, off, n);
        return;
    }
    uint64_t src = (uintptr_t)data;
    p_push_const *r = RECN(c, OP_PUSH_CONST, p_push_const, data, sizeof src);
    r->compute = (uint16_t)cs;
    r->offset = (uint16_t)(block * DMSH_PUSH_SIZE + off);
    r->size = (uint32_t)n | NVN_PUSH_DEFERRED;
    memcpy(r->data, &src, sizeof src);
}
NVN_NOPROTO(nvnCommandBufferPushGraphicsConstantsDeferred, void, NVNcommandBuffer *c, int block, size_t off, size_t n, const void *data) {
    push_deferred(c, 0, block, off, n, data);
}
NVN_NOPROTO(nvnCommandBufferPushComputeConstantsDeferred, void, NVNcommandBuffer *c, int block, size_t off, size_t n, const void *data) {
    push_deferred(c, 1, block, off, n, data);
}
// Copy labels into the record. The replay queue retains only the event and domain.
static void record_marker(NVNcommandBuffer *c, uint32_t event, uint32_t domain, const char *label, size_t count) {
    p_engine_marker *r = RECN(c, OP_ENGINE_MARKER, p_engine_marker, label, count);
    r->id.event = event;
    r->id.domain = domain;
    if (count) memcpy(r->label, label, count);
}
static void engine_marker(NVNcommandBuffer *c, uint32_t event, uint32_t domain, const char *label) {
    if ((event & ~NVN_MARK_COMPUTE) == NVN_MARK_POP) {
        record_marker(c, event, domain, NULL, 0);
        return;
    }
    // Some games pass small integers instead of readable pointers. Snapshot
    // once, stopping at page boundaries so a final NUL needs no next page.
    uintptr_t addr = (uintptr_t)label;
    if (addr < 4096) return;
    char local[128], *text = local;
    size_t capacity = sizeof local, used = 0;
    while (used < NVN_MARK_BYTES) {
        if (used == capacity) {
            text = malloc(NVN_MARK_BYTES);
            if (!text) return;
            memcpy(text, local, used);
            capacity = NVN_MARK_BYTES;
        }
        size_t n = 4096 - (addr & 4095);
        if (n > capacity - used) n = capacity - used;
        if (plat_mem_read(addr, text + used, n)) break;
        const char *end = memchr(text + used, 0, n);
        if (end) {
            record_marker(c, event, domain, text, (size_t)(end - text) + 1);
            break;
        }
        if (addr > UINTPTR_MAX - n) break;
        addr += n;
        used += n;
    }
    if (text != local) free(text);
}
NVN_NOPROTO(nvnCommandBufferPushDebugGroupGraphics, void, NVNcommandBuffer *c, uint32_t domain, const char *label) {
    engine_marker(c, NVN_MARK_PUSH, domain, label);
}
NVN_NOPROTO(nvnCommandBufferPushDebugGroupCompute, void, NVNcommandBuffer *c, uint32_t domain, const char *label) {
    engine_marker(c, NVN_MARK_PUSH | NVN_MARK_COMPUTE, domain, label);
}
NVN_NOPROTO(nvnCommandBufferInsertDebugMarkerGraphics, void, NVNcommandBuffer *c, uint32_t domain, const char *label) {
    engine_marker(c, NVN_MARK_INSERT, domain, label);
}
NVN_NOPROTO(nvnCommandBufferInsertDebugMarkerCompute, void, NVNcommandBuffer *c, uint32_t domain, const char *label) {
    engine_marker(c, NVN_MARK_INSERT | NVN_MARK_COMPUTE, domain, label);
}
NVN_NOPROTO(nvnCommandBufferPopDebugGroupGraphics, void, NVNcommandBuffer *c, uint32_t domain) {
    engine_marker(c, NVN_MARK_POP, domain, NULL);
}
NVN_NOPROTO(nvnCommandBufferPopDebugGroupCompute, void, NVNcommandBuffer *c, uint32_t domain) {
    engine_marker(c, NVN_MARK_POP | NVN_MARK_COMPUTE, domain, NULL);
}
// NVN2 command buffer modes Donkey Kong Bananza sets on every command buffer it begins: they tune how the GPU's front end runs the commands (whether compute may overlap the next
// work, how geometry is processed, how commands are recorded), not what they produce. The host records and replays every command in order, so none changes its result.
// Logged once each with the first value; open: what the values select on the console
// Mode persists across recordings. Snapshot the engine route in each report.
NVN_NOPROTO(nvnCommandBufferSetRecordingMode, void, NVNcommandBuffer *c, int mode) {
    CB(c)->recording_mode = (uint32_t)mode;
}
static uint32_t report_compute(const cmd_t *o) {
    return o->recording_mode == 1 || o->recording_mode == 4;
}
NVN_NOPROTO(nvnCommandBufferSetGraphicsWorkloadPriority, void, NVNcommandBuffer *c, uint32_t priority) {
    p_graphics_priority *r = REC(c, OP_GRAPHICS_PRIORITY, p_graphics_priority);
    r->immediate = priority & 0xffff;
    r->index = 0x47f;
    r->mask = 0x3f0000;
    r->value = (priority & 63) << 16;
    r->compute = report_compute(CB(c));
    r->report = 0x801a | ((priority & 255) << 16);
}
NVN_NOPROTO(nvnCommandBufferSetGeometryProcessingMode, void, NVNcommandBuffer *c, int mode) { (void)c; ONCE_LOGQ(nvn, "nvnCommandBufferSetGeometryProcessingMode %d: no effect on Metal", mode); }
NVN_NOPROTO(nvnCommandBufferSetComputeOverlapMode, void, NVNcommandBuffer *c, int mode) { (void)c; ONCE_LOGQ(nvn, "nvnCommandBufferSetComputeOverlapMode %d: the host runs compute in submission order", mode); }

// Legacy marker calls share the graphics record format. Snapshot both
// static and dynamic labels so captured records own their contents.
NVN(nvnCommandBufferPushDebugGroupStatic, void, NVNcommandBuffer *c, uint32_t domain, const char *label) {
    if (!dm_sdk_ounce()) engine_marker(c, NVN_MARK_PUSH, domain, label);
}
NVN(nvnCommandBufferPushDebugGroupDynamic, void, NVNcommandBuffer *c, uint32_t domain, const char *label) {
    if (!dm_sdk_ounce()) engine_marker(c, NVN_MARK_PUSH, domain, label);
}
NVN(nvnCommandBufferPopDebugGroupId, void, NVNcommandBuffer *c, uint32_t domain) {
    if (!dm_sdk_ounce()) engine_marker(c, NVN_MARK_POP, domain, NULL);
}
NVN(nvnCommandBufferInsertDebugMarkerStatic, void, NVNcommandBuffer *c, uint32_t domain, const char *label) {
    if (!dm_sdk_ounce()) engine_marker(c, NVN_MARK_INSERT, domain, label);
}
NVN(nvnCommandBufferInsertDebugMarkerDynamic, void, NVNcommandBuffer *c, uint32_t domain, const char *label) {
    if (!dm_sdk_ounce()) engine_marker(c, NVN_MARK_INSERT, domain, label);
}

// Legacy plain Push and Insert both take the label in x1. NVN2 adds a
// domain in w1, moves the label to x2 and routes by recording mode.
static void plain_marker(NVNcommandBuffer *c, uint32_t event, uintptr_t x1, const char *x2) {
    if (!dm_sdk_ounce()) {
        engine_marker(c, event, 0, (const char *)x1);
        return;
    }
    engine_marker(c, event | (report_compute(CB(c)) ? NVN_MARK_COMPUTE : 0), (uint32_t)x1, x2);
}
NVN_NOPROTO(nvnCommandBufferPushDebugGroup, void, NVNcommandBuffer *c, uintptr_t x1, const char *x2) {
    plain_marker(c, NVN_MARK_PUSH, x1, x2);
}
NVN_NOPROTO(nvnCommandBufferInsertDebugMarker, void, NVNcommandBuffer *c, uintptr_t x1, const char *x2) {
    plain_marker(c, NVN_MARK_INSERT, x1, x2);
}
NVN_NOPROTO(nvnCommandBufferPopDebugGroup, void, NVNcommandBuffer *c, uint32_t domain) {
    if (!dm_sdk_ounce()) {
        engine_marker(c, NVN_MARK_POP, 0, NULL);
        return;
    }
    engine_marker(c, NVN_MARK_POP | (report_compute(CB(c)) ? NVN_MARK_COMPUTE : 0), domain, NULL);
}

// nvnProgramSetSampleShading (NVN 53+): whether the program's pixel shader runs once per sample of a multisampled target. Metroid Prime Remastered sets it on its programs
// (modes 0, 1 and 2, from CGraphicsDeviceContext's sample shading state). The console's driver (SDK 21, sdk+0x661d30 and +0x661098) lets mode 1 switch it on and mode 2 off, and
// takes mode 0 from the shader's file (own_sample below). The Vulkan replay applies it (vka_draw.c); a shader that reads the sample index runs per sample in any mode
NVN_NOPROTO(nvnProgramSetSampleShading, NVNboolean, NVNprogram *p, int mode) { ((prog_t *)p)->sample_mode = (uint8_t)mode; return 1; }
