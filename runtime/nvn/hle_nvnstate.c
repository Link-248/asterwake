// NVN, one part: state objects and the queries about them, and images handed to the system
#include "hle_nvn_parts.h"

#include "gpu/nvn_accel.h"
// Keep the page walk and its stack frame off the ordinary indexed draw path.
static __attribute__((noinline)) void sparse_buffer_need(uint64_t, uint64_t);
extern void vka_pool_need_virtual(const void *addr, uint64_t len, const char *why);   // vka_mem.c
NVN(nvnBlendStateSetDefaults, void, NVNblendState *s) { *ST(blend_st, s) = (blend_st){0, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD}; }
NVN(nvnBlendStateSetBlendTarget, void, NVNblendState *s, int t) { ST(blend_st, s)->target = t; }
NVN(nvnBlendStateSetBlendFunc, void, NVNblendState *s, NVNblendFunc sr, NVNblendFunc dr, NVNblendFunc sa, NVNblendFunc da) {
    blend_st *o = ST(blend_st, s); o->src_rgb = sr; o->dst_rgb = dr; o->src_a = sa; o->dst_a = da;
}
NVN(nvnBlendStateSetBlendEquation, void, NVNblendState *s, NVNblendEquation er, NVNblendEquation ea) { ST(blend_st, s)->eq_rgb = er; ST(blend_st, s)->eq_a = ea; }
// Advanced blend modes (NV_blend_equation_advanced): kept in the state, and while one is set the hardware ignores the blend functions. The replay blends the Porter-Duff modes with
// the fixed-function factors they amount to. Mode 0 (none, which Luigi's Mansion 3 sets
// on every blend state) is the default; Mario vs. Donkey Kong 1.0.1 sets SRC_OVER (8) on one state in its levels
NVN(nvnBlendStateSetAdvancedMode, void, NVNblendState *s, NVNblendAdvancedMode mode) { ST(blend_st, s)->adv = (unsigned)mode <= NVN_BLEND_ADVANCED_MODE_HSL_LUMINOSITY ? mode : 0; }
NVN(nvnBlendStateSetAdvancedPremultipliedSrc, void, NVNblendState *s, uint32_t pm) { ST(blend_st, s)->adv_npm = !B(pm); }
NVN(nvnBlendStateSetAdvancedOverlap, void, NVNblendState *s, NVNblendAdvancedOverlap o) { ST(blend_st, s)->adv_ovl = (unsigned)o & 3; }
NVN(nvnColorStateSetDefaults, void, NVNcolorState *s) { *ST(color_st, s) = (color_st){0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; }
NVN(nvnColorStateSetBlendEnable, void, NVNcolorState *s, int i, uint32_t en) {
    color_st *o = ST(color_st, s); if (i < 0 || i > 7) return;
    o->blend_en = B(en) ? (o->blend_en | 1u << i) : (o->blend_en & ~(1u << i));
}
NVN(nvnChannelMaskStateSetDefaults, void, NVNchannelMaskState *s) { ST(chmask_st, s)->mask = 0xffffffffu; }
NVN(nvnChannelMaskStateSetChannelMask, void, NVNchannelMaskState *s, int i, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    if (i < 0 || i > 7) return;
    uint32_t m = (B(r) ? 1 : 0) | (B(g) ? 2 : 0) | (B(b) ? 4 : 0) | (B(a) ? 8 : 0);
    chmask_st *o = ST(chmask_st, s); o->mask = (o->mask & ~(0xfu << (4 * i))) | m << (4 * i);
}
NVN(nvnMultisampleStateSetDefaults, void, NVNmultisampleState *s) {
    ms_obj *m = ST(ms_obj, s);
    memset(m, 0, sizeof *m);
    m->enable = m->a2c_dither = 1;
    memset(m->locations, 0x88, sizeof m->locations);
}
NVN_NOPROTO(nvnMultisampleStateSetCoverageTruncationEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_obj, s)->truncate = B(e) != 0; }
NVN_NOPROTO(nvnMultisampleStateGetCoverageTruncationEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_obj *)s)->truncate; }
NVN(nvnMultisampleStateSetMultisampleEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_obj, s)->enable = B(e) != 0; }
NVN(nvnMultisampleStateSetSamples, void, NVNmultisampleState *s, int n) { ST(ms_obj, s)->samples = (uint8_t)n; }
NVN(nvnMultisampleStateSetAlphaToCoverageEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_obj, s)->a2c = B(e) != 0; }
NVN(nvnMultisampleStateSetSampleLocationsEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_obj, s)->sl_en = B(e) != 0; }
NVN(nvnMultisampleStateGetSampleLocationsGrid, void, NVNmultisampleState *s, int *width, int *height) {
    const ms_obj *m = ST(ms_obj, s);
    switch (m->samples > m->raster_samples ? m->samples : m->raster_samples) {
    case 2: *width = 2; *height = 4; break;
    case 4: *width = 2; *height = 2; break;
    case 8: *width = 1; *height = 2; break;
    case 0: case 1: case 16: *width = 1; *height = 1; break;
    }
}
static uint8_t sample_coord(float x) {
    if (!(x > 0)) return 0;
    if (x >= 15.0f/16) return 15;
    return (uint8_t)((double)x * 16 + 0.5);
}
NVN(nvnMultisampleStateSetSampleLocations, void, NVNmultisampleState *s, int start, int n, const float *v) {
    if (!v || (unsigned)start >= 16 || n <= 0 || n > 16 - start) return;
    uint8_t *p = ST(ms_obj, s)->locations + start;
    for (int i = 0; i < n; i++) p[i] = sample_coord(v[2*i]) | (sample_coord(v[2*i+1]) << 4);
}
NVN_NOPROTO(nvnMultisampleStateGetSampleLocations, void, const NVNmultisampleState *s, int start, int n, float *v) {
    if (!v || (unsigned)start >= 16 || n <= 0 || n > 16 - start) return;
    const uint8_t *p = ((const ms_obj *)s)->locations + start;
    for (int i = 0; i < n; i++) {
        uint8_t xy = p[i];
        v[2*i] = (xy & 15) * (1.0f/16);
        v[2*i+1] = (xy >> 4) * (1.0f/16);
    }
}
NVN(nvnMultisampleStateGetSamples, int, const NVNmultisampleState *s) { return ((const ms_obj *)s)->samples; }
NVN(nvnMultisampleStateGetMultisampleEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_obj *)s)->enable; }
NVN(nvnPolygonStateSetDefaults, void, NVNpolygonState *s) { *ST(poly_st, s) = (poly_st){NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0}; }
NVN(nvnPolygonStateSetCullFace, void, NVNpolygonState *s, NVNface f) { ST(poly_st, s)->cull = f; }
NVN(nvnPolygonStateSetFrontFace, void, NVNpolygonState *s, NVNfrontFace f) { ST(poly_st, s)->front = f; }
NVN(nvnPolygonStateSetPolygonMode, void, NVNpolygonState *s, NVNpolygonMode m) { ST(poly_st, s)->mode = m; }
NVN(nvnPolygonStateSetPolygonOffsetEnables, void, NVNpolygonState *s, int e) { ST(poly_st, s)->offset_en = e; }
NVN(nvnDepthStencilStateSetDefaults, void, NVNdepthStencilState *s) {
    *ST(ds_st, s) = (ds_st){0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS,
                            NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP};
}
NVN(nvnDepthStencilStateSetDepthTestEnable, void, NVNdepthStencilState *s, uint32_t e) { ST(ds_st, s)->dt = B(e) != 0; }
NVN(nvnDepthStencilStateSetDepthWriteEnable, void, NVNdepthStencilState *s, uint32_t e) { ST(ds_st, s)->dw = B(e) != 0; }
NVN(nvnDepthStencilStateSetDepthFunc, void, NVNdepthStencilState *s, NVNdepthFunc f) { ST(ds_st, s)->df = f; }
NVN(nvnDepthStencilStateSetStencilTestEnable, void, NVNdepthStencilState *s, uint32_t e) { ST(ds_st, s)->st = B(e) != 0; }
NVN(nvnDepthStencilStateSetStencilFunc, void, NVNdepthStencilState *s, NVNface f, NVNstencilFunc fn) {
    ds_st *o = ST(ds_st, s); if (f & NVN_FACE_FRONT) o->sf_f = fn; if (f & NVN_FACE_BACK) o->sf_b = fn;
}
NVN(nvnDepthStencilStateSetStencilOp, void, NVNdepthStencilState *s, NVNface f, NVNstencilOp fail, NVNstencilOp zfail, NVNstencilOp zpass) {
    ds_st *o = ST(ds_st, s);
    if (f & NVN_FACE_FRONT) { o->fail_f = fail; o->zfail_f = zfail; o->zpass_f = zpass; }
    if (f & NVN_FACE_BACK) { o->fail_b = fail; o->zfail_b = zfail; o->zpass_b = zpass; }
}
NVN(nvnVertexAttribStateSetDefaults, void, NVNvertexAttribState *s) { *ST(va_st, s) = (va_st){0, 0, 0}; }
NVN(nvnVertexAttribStateSetFormat, void, NVNvertexAttribState *s, NVNformat f, ptrdiff_t off) {
    if (off < 0 || off >= (1 << 19)) LOG("[RED] vertex attribute offset %td exceeds the packed range", off);
    ST(va_st, s)->fmt = f; ST(va_st, s)->offset = (uint32_t)off;
}
NVN(nvnVertexAttribStateSetStreamIndex, void, NVNvertexAttribState *s, int i) { ST(va_st, s)->stream = i; }
NVN(nvnVertexStreamStateSetDefaults, void, NVNvertexStreamState *s) { *ST(vs_st, s) = (vs_st){0, 0}; }
NVN(nvnVertexStreamStateSetStride, void, NVNvertexStreamState *s, ptrdiff_t st) { ST(vs_st, s)->stride = (uint32_t)st; }
NVN(nvnVertexStreamStateSetDivisor, void, NVNvertexStreamState *s, int d) { ST(vs_st, s)->divisor = d; }
// Getters: Monster Hunter Rise reads its stream states back when it builds a draw (about 24,000 calls in its character creation)
NVN(nvnVertexStreamStateGetStride, ptrdiff_t, const NVNvertexStreamState *s) { return (ptrdiff_t)((const vs_st *)s)->stride; }
NVN(nvnVertexStreamStateGetDivisor, int, const NVNvertexStreamState *s) { return ((const vs_st *)s)->divisor; }
NVN(nvnVertexAttribStateGetFormat, void, const NVNvertexAttribState *s, NVNformat *f, ptrdiff_t *off) { const va_st *o = (const va_st *)s; if (f) *f = (NVNformat)o->fmt; if (off) *off = (ptrdiff_t)o->offset; }
NVN(nvnVertexAttribStateGetStreamIndex, int, const NVNvertexAttribState *s) { return ((const va_st *)s)->stream; }

_Atomic uint64_t g_sub_wall_ns, g_sub_cpu_ns, g_sub_instr;   // Wall clock / this thread's CPU time / this thread's retired instruction count for submit (excluding present) (taken away per frame)
_Atomic uint64_t g_cum_sub_instr, g_cum_sub_cpu_ns;   // Cumulative versions of the above (the "translation" summary row every 300 frames takes the difference; on a real device read through the log port: instructions per draw / submit CPU per frame)
static int thread_selfcounts(int type, void *buf, size_t nbytes) { (void)type; (void)buf; (void)nbytes; return -1; }   // no counters on Android yet (perf_event_open): they read 0
// Supplementary readings for the submit path:
// this thread's cycle count (the second item of the same interface), kernel-mode CPU time (THREAD_BASIC_INFO), wall clock
void thr_cycles(uint64_t *instr, uint64_t *cyc) { uint64_t c[2] = {0, 0}; thread_selfcounts(1, c, sizeof c); *instr = c[0]; *cyc = c[1]; }
_Atomic uint64_t g_cum_sub_cyc, g_cum_sub_sys_ns, g_cum_sub_wall_ns;
_Atomic uint64_t g_nvn_ns;   // Host time spent in submit / present this frame (replay encoding + present), used by the timing instrumentation
// Whether late frames may raise the hold above the cap's vsyncs (profile fps_hold, DM_FPS_HOLD=on / off). Off for a game whose updates do not wait for the presents and step
// by the cap whatever the hold (Age of Calamity): holding frames there only paces the screen, and the device lowered the GPU clock to the longer hold, so frames got slower and
// the hold never came back (battle GPU 10 → 41 ms at the same draws, 20 fps at thermal state 0); off, each frame is shown as soon as it is ready
__attribute__((weak)) int dm_fps_hold60(void);   // hle_fpslock.c (weak: the gfx tests link no host): the Android launcher's Hold 60 fps (DM_FPS_HOLD60, live from the in-game panel)

// ---------- State-only interfaces used by newer-SDK games (SMBW): buffer objects, pool / sampler / texture queries, views, color state, device and window ----------
// They only read and write the object itself and record no commands. Where the host has no matching capability (texture channel swizzle, depth / stencil sampling mode, sampler reduction, virtual mapping) the first occurrence logs one line and the call returns normally.

NVN_NOPROTO(nvnCommandBufferResetDeviceMessageBuffer, void, NVNcommandBuffer *c, const device_msg_t *b) {
    p_msg_reset p = {(uintptr_t)b, 0, 1};
    if (!nvn_resolve_message_reset(&p)) { ONCE_LOG("[RED] invalid message buffer for GPU reset"); return; }
#if defined(DM_NVN_MESSAGE_RESET_DEMAND) && DM_NVN_MESSAGE_RESET_DEMAND
    // Immediate storage is known here. Request just the header, including pages mapped later.
    sparse_buffer_need(p.target, 3 * sizeof(uint32_t));
#endif
    *REC(c, OP_MESSAGE_RESET, p_msg_reset) = p;
}
NVN_NOPROTO(nvnCommandBufferResetDeviceMessageBufferDeferred, void, NVNcommandBuffer *c, const device_msg_t *b) {
    *REC(c, OP_MESSAGE_RESET, p_msg_reset) = (p_msg_reset){(uintptr_t)b, 0, 1};
}
// The third argument follows the GPU address verbatim. Binding neither
// resets the message cursor nor reads or writes the payload.
static void bind_message(NVNcommandBuffer *c, uint32_t stage, uint32_t value, const device_msg_t *b, int deferred) {
    p_msg_bind p = {{(uintptr_t)b, 0, 1}, stage, value};
    if (stage > 8 || (!deferred && !nvn_resolve_message_bind(&p))) {
        ONCE_LOG("[RED] invalid message buffer binding");
        return;
    }
    *REC(c, OP_BIND_MESSAGE, p_msg_bind) = p;
}
NVN_NOPROTO(nvnCommandBufferBindDeviceMessageBuffer, void, NVNcommandBuffer *c, uint32_t stage, uint32_t value, const device_msg_t *b) {
    bind_message(c, stage, value, b, 0);
}
NVN_NOPROTO(nvnCommandBufferBindDeviceMessageBufferDeferred, void, NVNcommandBuffer *c, uint32_t stage, uint32_t value, const device_msg_t *b) {
    bind_message(c, stage, value, b, 1);
}

static void bind_accel(NVNcommandBuffer *c, NVNshaderStage stage, int first, int n, const uint64_t *src, int deferred) {
    if ((unsigned)stage > 8 || first < 0 || n <= 0 || n > 32 || first > 32 - n || !src) return;
    p_accel_bind *r = RECN(c, OP_BIND_ACCEL, p_accel_bind, addr, n);
    r->stage = stage; r->first = first; r->n = n;
    memset(r->reserved, 0, sizeof r->reserved);
    r->src = deferred ? (uintptr_t)src : 0;
    if (!deferred) memcpy(r->addr, src, sizeof *src * (size_t)n);
    else memset(r->addr, 0, sizeof *src * (size_t)n);
}
NVN_NOPROTO(nvnCommandBufferBindAccelerationStructure, void, NVNcommandBuffer *c, NVNshaderStage stage, int index, uint64_t addr) {
    bind_accel(c, stage, index, 1, &addr, 0);
}
NVN_NOPROTO(nvnCommandBufferBindAccelerationStructures, void, NVNcommandBuffer *c, NVNshaderStage stage, int first, int n, const uint64_t *src) {
    bind_accel(c, stage, first, n, src, 0);
}
NVN_NOPROTO(nvnCommandBufferBindAccelerationStructuresDeferred, void, NVNcommandBuffer *c, NVNshaderStage stage, int first, int n, const uint64_t *src) {
    bind_accel(c, stage, first, n, src, 1);
}
// Built and copied at replay (vka_accel.c). The descriptors stay the game's until the list is submitted
static int as_refused(void) {
    if (vka_ray_on()) return 0;
    ONCE_LOG("[RED] ray tracing is off or not available: the game's acceleration structures are not built"); return 1;
}
static void as_copy_rec(NVNcommandBuffer *c, uint64_t source, uint64_t destination) {
    if (!as_refused()) *REC(c, OP_AS_COPY, p_as_copy) = (p_as_copy){source, destination};
}
NVN_NOPROTO(nvnCommandBufferBuildAccelerationStructures, void, NVNcommandBuffer *c, uint64_t count, const nvn_as_build *builds, uint64_t post_count, const nvn_as_post *post) {
    if (count && builds && !as_refused()) *REC(c, OP_AS_BUILD, p_as_build) = (p_as_build){count, builds, post_count, post};
}
NVN_NOPROTO(nvnCommandBufferCopyAccelerationStructure, void, NVNcommandBuffer *c, uint64_t source, uint64_t destination) { as_copy_rec(c, source, destination); }
NVN_NOPROTO(nvnCommandBufferCompactAccelerationStructure, void, NVNcommandBuffer *c, uint64_t source, uint64_t destination) { as_copy_rec(c, source, destination); }

// Buffer object = pool + offset + size; the GPU address and the CPU mapping are both the pool's host pointer + offset (same convention as MemoryPoolGetBufferAddress)
typedef struct { NVNdevice *dev; const pool_t *pool; int64_t off; uint64_t size; } buf_builder_t;
// Guest ring allocators write offset/size directly at +0x18/+0x20 (issue #723).
// The intervening driver bytes have no host meaning; keep them reserved.
typedef struct { uint32_t magic; const pool_t *pool; uint8_t reserved[8]; int64_t off; uint64_t size; } buf_t;
_Static_assert(offsetof(buf_t, off) == 0x18, "NVNbuffer guest offset");
_Static_assert(offsetof(buf_t, size) == 0x20, "NVNbuffer guest size");
#define BB(b) ((buf_builder_t *)(b))
#define BF(b) ((const buf_t *)(b))
NVN(nvnBufferBuilderSetDefaults, void, NVNbufferBuilder *b) { NVNdevice *d = BB(b)->dev; memset(b, 0, sizeof(buf_builder_t)); BB(b)->dev = d; }
NVN(nvnBufferBuilderSetDevice, void, NVNbufferBuilder *b, NVNdevice *d) { BB(b)->dev = d; }
NVN(nvnBufferBuilderGetDevice, NVNdevice *, const NVNbufferBuilder *b) { return ((const buf_builder_t *)b)->dev; }
NVN(nvnBufferBuilderSetStorage, void, NVNbufferBuilder *b, NVNmemoryPool *p, ptrdiff_t off, size_t n) { BB(b)->pool = (const pool_t *)p; BB(b)->off = off; BB(b)->size = n; }
NVN(nvnBufferInitialize, NVNboolean, NVNbuffer *buf, const NVNbufferBuilder *b) {
    const buf_builder_t *bb = (const buf_builder_t *)b;
    memset(buf, 0, sizeof(buf_t));
    // A physical pool only supplies pages to virtual pools: a buffer is over an ordinary or a virtual pool
    if (bb->pool && (bb->pool->flags & NVN_MEMORY_POOL_FLAGS_PHYSICAL)) return 0;
    if (!bb->pool || !bb->pool->mem) { LOG("[RED] BufferInitialize: pool has no storage (pool %p flags %#x offset %#llx size %#llx)", (const void *)bb->pool, bb->pool ? bb->pool->flags : 0, (unsigned long long)bb->off, (unsigned long long)bb->size); return 0; }
    // The NVN driver does not check a buffer's range against its pool, and the host's own GPU access never goes by the buffer: it takes an address and a length from the command (mtl_addr resolves it
    // in the pool's memory and reports a range that leaves the pool as its own red line). Breath of the Wild creates a 256 KB buffer over a 144 KB pool for a screen readback that feeds a
    // compressing encoder (when the pause menu opens, and near a save commit): the buffer's one use is a texture-to-buffer copy of the picture's own extent, which lies inside the pool. Not an error by itself: one line.
    if ((uint64_t)bb->off + bb->size > bb->pool->size) ONCE_LOGQ(nvn, "BufferInitialize: a buffer reaches past the end of its pool (offset %#llx size %#llx pool %#llx); only an access that leaves the pool is an error, and it is reported where it happens", (unsigned long long)bb->off, (unsigned long long)bb->size, (unsigned long long)bb->pool->size);
    *(buf_t *)buf = (buf_t){.magic = MAGIC('B', 'U', 'F', 0), .pool = bb->pool, .off = bb->off, .size = bb->size};
    pc_use(bb->pool, 'b', bb->off, bb->size); if (!shp_skip(SHK_BUFOBJ, (uint64_t)(uintptr_t)(bb->pool->mem + bb->off), bb->size)) pool_need_soon(bb->pool, bb->pool->mem + bb->off, bb->size, "a buffer");   // the GPU reaches a buffer by its address (Shader-code pools: by a command naming it)
    // Before the first mapping the pool can still become an alias: the buffer's address decides then.
    if (bb->pool->vmode == 2) sparse_buffer_address((uintptr_t)bb->pool->mem + bb->off, bb->size);
    OLOG("BufferInitialize %p pool=%p off=%#llx size=%#llx", (void *)buf, (const void *)bb->pool, (unsigned long long)bb->off, (unsigned long long)bb->size);
    return 1;
}
NVN(nvnBufferFinalize, void, NVNbuffer *buf) { ((buf_t *)buf)->magic = 0; }
NVN(nvnBufferSetDebugLabel, void, NVNbuffer *buf, const char *s) { (void)buf; (void)s; }
NVN(nvnBufferGetAddress, NVNbufferAddress, const NVNbuffer *buf) {
    const buf_t *b = BF(buf);
    if (b->pool->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL) {
        vpool_texture_ref(b->pool);
        sparse_buffer_address((uintptr_t)b->pool->mem + b->off, b->size);
    }
    uint8_t *addr = b->pool->mem + b->off;
    if (!shp_skip(SHK_BUFOBJ, (uint64_t)(uintptr_t)addr, b->size)) pool_need_soon(b->pool, addr, b->size, "a buffer's address");
    return (NVNbufferAddress)addr;
}
// A buffer or pool the CPU has no access to (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) maps to NULL, as in NVN, though the host's storage is CPU memory: EA SPORTS FC 27's Frostbite
// renderer takes a buffer's GPU address as GetAddress + (its data pointer − Map), with a null data pointer for such a buffer (OpcodeCopySubresource), so a real pointer made the
// copy's destination address 0 (FATAL buffer copy address is in no memory pool)
NVN(nvnBufferMap, void *, const NVNbuffer *buf) { uint8_t *base = pool_cpu_map(BF(buf)->pool); return base ? base + BF(buf)->off : NULL; }
NVN(nvnBufferGetSize, size_t, const NVNbuffer *buf) { return (size_t)BF(buf)->size; }
NVN(nvnBufferGetMemoryPool, NVNmemoryPool *, const NVNbuffer *buf) { return (NVNmemoryPool *)BF(buf)->pool; }
NVN(nvnBufferGetMemoryOffset, ptrdiff_t, const NVNbuffer *buf) { return (ptrdiff_t)BF(buf)->off; }
// Unified memory, but the host keeps its own copies of what the CPU wrote (textures mirrored from the storage), which learn of the write through the pool's flush tracking:
// forwarded with the buffer's offset in its pool added
NVN(nvnBufferFlushMappedRange, void, const NVNbuffer *buf, ptrdiff_t off, size_t n) { h_nvnMemoryPoolFlushMappedRange((const NVNmemoryPool *)BF(buf)->pool, BF(buf)->off + off, n); }
NVN(nvnBufferInvalidateMappedRange, void, const NVNbuffer *buf, ptrdiff_t off, size_t n) { (void)buf; (void)off; (void)n; }

// Memory pool queries
NVN(nvnMemoryPoolGetFlags, NVNmemoryPoolFlags, const NVNmemoryPool *p) { return (NVNmemoryPoolFlags)((const pool_t *)p)->flags; }
NVN(nvnMemoryPoolMap, void *, const NVNmemoryPool *p) { return pool_cpu_map((const pool_t *)p); }   // NULL without CPU access (nvnBufferMap)
NVN(nvnMemoryPoolGetSize, size_t, const NVNmemoryPool *p) { return (size_t)((const pool_t *)p)->size; }
NVN(nvnMemoryPoolInvalidateMappedRange, void, const NVNmemoryPool *p, ptrdiff_t off, size_t n) { (void)p; (void)off; (void)n; }
NVN(nvnMemoryPoolSetDebugLabel, void, NVNmemoryPool *p, const char *s) { (void)p; (void)s; }
// Debug labels: only for NVN debugging tools, unused by the host
NVN(nvnWindowSetDebugLabel, void, NVNwindow *w, const char *s) { (void)w; (void)s; }
NVN(nvnTexturePoolSetDebugLabel, void, NVNtexturePool *p, const char *s) { (void)p; (void)s; }
NVN(nvnSamplerPoolSetDebugLabel, void, NVNsamplerPool *p, const char *s) { (void)p; (void)s; }
NVN(nvnQueueSetDebugLabel, void, NVNqueue *q, const char *s) { (void)q; (void)s; }
NVN(nvnProgramSetDebugLabel, void, NVNprogram *p, const char *s) { (void)p; (void)s; }
NVN(nvnCommandBufferSetDebugLabel, void, NVNcommandBuffer *c, const char *s) { (void)c; (void)s; }
static int g_cvp;
uint8_t *vpool_reserve(pool_t *o) {   // → the reserved range, or NULL
    if (!(o->flags & 0x200)) return NULL;
    uint64_t len = o->size < (64ull << 30) ? o->size : 64ull << 30;
    len = (len + (uint64_t)getpagesize() - 1) & ~((uint64_t)getpagesize() - 1);
    void *a = mmap(NULL, len, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (a == MAP_FAILED) { LOG("[RED] virtual pool %p: cannot reserve %#llx bytes of address space (errno %d)", (const void *)o, (unsigned long long)len, errno); return NULL; }
    struct vpool *v = calloc(1, sizeof *v);
    if (!v || !(v->pt = calloc((o->size + (2u << 20) - 1) >> 21, sizeof *v->pt))) die("sparse pool allocation failed");
    v->pool = o; v->base = a; v->len = len; v->size = o->size;
    pthread_mutex_lock(&g_vp_mu);
    if (g_nvp == g_cvp && !(g_vp = realloc(g_vp, (g_cvp = g_cvp ? 2 * g_cvp : 64) * sizeof *g_vp))) die("sparse pool table allocation failed");
    int at = g_nvp; while (at > 0 && g_vp[at - 1]->base > v->base) at--;   // (kept sorted by base: vpool_at's binary search)
    memmove(&g_vp[at + 1], &g_vp[at], (size_t)(g_nvp - at) * sizeof *g_vp); g_vp[at] = v; g_nvp++; o->vp = v;
    o->vmode = o->size > DM_GAME_APP_POOL ? 2 : 0;
    if ((uintptr_t)a < g_vp_lo) g_vp_lo = (uintptr_t)a;
    if ((uintptr_t)a + len > g_vp_hi) g_vp_hi = (uintptr_t)a + len;
    pthread_mutex_unlock(&g_vp_mu);
    if (o->vmode == 2) LOGQ(nvn, "[nvn] virtual pool %p (%#llx bytes, flags %#x): sparse, own address range %p+%#llx, physical pages are remapped into it", (const void *)o, (unsigned long long)o->size, o->flags, a, (unsigned long long)len);
    return a;
}
static void vpool_drop(pool_t *o) {   // caller holds g_vp_mu
    struct vpool *v = o->vp; if (!v) return;
    for (int k = 0; k < v->nrun; k++) mtl_pool_del(v->base + v->run[k].lo);
    munmap(v->base, v->len);
    for (uint64_t l = 0; l < (v->size + (2u << 20) - 1) >> 21; l++) free(v->pt[l]);
    for (int i = 0; i < g_nvp; i++) if (g_vp[i] == v) { memmove(&g_vp[i], &g_vp[i + 1], (size_t)(g_nvp - 1 - i) * sizeof *g_vp); g_nvp--; break; }
    free(v->buffer_pages); free(v->pt); free(v); o->vp = NULL;
}
// The generation moves here too: its mappings end with it, and the renderer keeps runs found through the page tables while it stands (vka_mem.c vka_buffer_run)
void vpool_release(pool_t *o) { pthread_mutex_lock(&g_vp_mu); atomic_fetch_add(&g_vp_gen, 1); vpool_drop(o); pthread_mutex_unlock(&g_vp_mu); }
// Mapped runs of a sparse pool: [lo, hi) sorted, disjoint, adjacent runs merged. Caller holds g_vp_mu
static void vrun_set(struct vpool *v, uint64_t lo, uint64_t hi, int mapped) {
    uint64_t nl[NVRUN][2]; int nn = 0; uint64_t mlo = lo, mhi = hi;
    for (int k = 0; k < v->nrun; k++) {
        uint64_t a = v->run[k].lo, b = v->run[k].hi;
        if (b < lo || a > hi || (!mapped && (b == lo || a == hi))) { if (nn < NVRUN) { nl[nn][0] = a; nl[nn][1] = b; nn++; } continue; }   // untouched (an unmap leaves adjacent runs alone)
        mtl_pool_del(v->base + a);
        if (mapped) { if (a < mlo) mlo = a; if (b > mhi) mhi = b; continue; }   // joins the new run
        if (a < lo && nn < NVRUN) { nl[nn][0] = a; nl[nn][1] = lo; nn++; mtl_pool_add(v->base + a, lo - a); }   // what the unmap leaves on either side
        if (b > hi && nn < NVRUN) { nl[nn][0] = hi; nl[nn][1] = b; nn++; mtl_pool_add(v->base + hi, b - hi); }
    }
    if (mapped && nn < NVRUN) { nl[nn][0] = mlo; nl[nn][1] = mhi; nn++; mtl_pool_add(v->base + mlo, mhi - mlo); }
    if (nn == NVRUN) LOG("[RED] virtual pool %p: more than %d separate mapped runs", (const void *)v->pool, NVRUN);
    for (int a = 1; a < nn; a++) for (int b = a; b > 0 && nl[b][0] < nl[b - 1][0]; b--) { uint64_t t0 = nl[b][0], t1 = nl[b][1]; nl[b][0] = nl[b - 1][0]; nl[b][1] = nl[b - 1][1]; nl[b - 1][0] = t0; nl[b - 1][1] = t1; }
    v->nrun = nn; for (int k = 0; k < nn; k++) { v->run[k].lo = nl[k][0]; v->run[k].hi = nl[k][1]; }
}
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY

// MapVirtual normally requests placement after releasing the table lock.
// For an ordered, entirely demanded batch, prepare new physical backing
// first. Concurrent replay can still use the previous complete page table.
// Enter and return holding g_vp_mu. Never wait on placement while holding it.
static int sparse_prepare_map(pool_t *o, const map_req *r, int n) {
    const struct vpool *v = o->vp;
    if (!v || !v->buffer_pages || n <= 0 || !r) return 0;
    uint64_t prev = 0, bytes = 0, end = v->len < v->size ? v->len : v->size;
    for (int i = 0; i < n; ++i) {
        const map_req *m = r + i;
        uint64_t lo = (uint64_t)m->voff, len = m->size;
        if (m->voff < 0 || !len || lo < prev || len > end || lo > end - len ||
            ((lo | len | (uint64_t)m->poff) & 4095)) return 0;
        prev = lo + len;
        const pool_t *ph = (const pool_t *)m->phys;
        if (!ph) continue;
        if (!ph->mem || m->poff < 0 || len > ph->size || (uint64_t)m->poff > ph->size - len) return 0;
        // Never request undemanded texture pages. Mixed or overwritten
        // ranges use the existing post-map walk of final page contents.
        for (uint64_t j = lo; j < prev;) {
            if (!(j & 32767) && prev - j >= 32768) {
                if (v->buffer_pages[j >> 15] != 255) return 0;
                j += 32768;
            } else {
                if (!(v->buffer_pages[j >> 15] & (1u << ((j >> 12) & 7)))) return 0;
                j += 4096;
            }
        }
        bytes += len;
    }
    if (!bytes) return 0;
    uint64_t fin = pool_fin();
    pthread_mutex_unlock(&g_vp_mu);
    for (int i = 0; i < n; ++i) {
        const pool_t *ph = (const pool_t *)r[i].phys;
        if (ph) vka_pool_need_virtual(ph->mem + r[i].poff, r[i].size, "a buffer in a virtual pool");
    }
    static _Atomic uint64_t events;
    uint64_t k = atomic_fetch_add_explicit(&events, 1, memory_order_relaxed) + 1;
    if (k <= 4 || !(k & (k - 1)))
        LOG("[nvn] geometry preplacement #%llu requests %d bytes %llu",
            (unsigned long long)k, n, (unsigned long long)bytes);
    pthread_mutex_lock(&g_vp_mu);
    return fin == pool_fin() && v == o->vp;
}
#endif
NVN(nvnMemoryPoolMapVirtual, NVNboolean, NVNmemoryPool *p, int n, const NVNmappingRequest *rq) {
    pool_t *o = (pool_t *)p; const map_req *r = (const map_req *)rq;
    pthread_mutex_lock(&g_vp_mu);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    int prepared = sparse_prepare_map(o, r, n);
    if (o->vp && o->vp->buffer_pages) geometry_publish_wait();
#endif
    int aliased = 0;
    if (o->vp && o->vmode == 0 && n > 0) {   // the first mapping decides (see the sparse pools above)
        const pool_t *ph = (const pool_t *)r[0].phys;
        int direct = !o->vp->texture_ref && !o->vp->buffer_pages && ph && r[0].voff == 0 && r[0].size == o->size &&
            ph->mem && r[0].poff >= 0 && o->size <= ph->size && (uint64_t)r[0].poff <= ph->size - o->size;
        // Keep the reservation if a later item unmaps pages or replaces their backing.
        for (int i = 1; direct && i < n; i++) {
            const map_req *m = r + i;
            direct = m->phys == r[0].phys && m->voff >= 0 && (uint64_t)m->voff <= o->size &&
                m->size <= o->size - (uint64_t)m->voff && m->poff >= r[0].poff && m->poff - r[0].poff == m->voff;
        }
        if (direct) {
            // Publish the replacement before a texture can observe the released range.
            vpool_drop(o); o->mem = ph->mem + r[0].poff; o->vmode = 1; aliased = 1;
        } else o->vmode = 2;
    }
    struct vpool *v = o->vmode == 2 ? vpool_of(o) : NULL; int ok = 1;
    int mapped = 0;
    while (v && mapped < n && (ok = vpool_map(v, &r[mapped]))) mapped++;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    uint64_t base = !prepared && v && v->buffer_pages ? (uintptr_t)v->base : 0, len = base ? v->len : 0;
#else
    uint64_t base = v && v->buffer_pages ? (uintptr_t)v->base : 0, len = base ? v->len : 0;
#endif
    pthread_mutex_unlock(&g_vp_mu);
    if (v && mapped) {   // DM_VK_IND_PEEK=5 (vka_draw.c ind_watch): which pages change, and when
        extern int vka_ind_watch(void); extern uint64_t vka_frame(void); static _Atomic int lines;
        if (vka_ind_watch() && atomic_fetch_add(&lines, 1) < 4000) {
            int64_t lo = INT64_MAX, hi = 0; uint64_t in = 0, out = 0;
            for (int i = 0; i < mapped; i++) { if (r[i].voff < lo) lo = r[i].voff; if (r[i].voff + (int64_t)r[i].size > hi) hi = r[i].voff + (int64_t)r[i].size; *(r[i].phys ? &in : &out) += r[i].size; }
            LOG("[nvn] ind watch: frame %llu maps %#llx to %#llx of virtual memory: %d requests, %llu KiB mapped, %llu KiB unmapped, buffer pages %d", (unsigned long long)vka_frame(),
                (unsigned long long)((uintptr_t)v->base + (uint64_t)lo), (unsigned long long)((uintptr_t)v->base + (uint64_t)hi), mapped, (unsigned long long)in >> 10, (unsigned long long)out >> 10, v->buffer_pages != NULL);
        }
    }
    // A command may already name pages receiving new backing. Place just those pages, never the texture heap.
    for (int i = 0; i < mapped; i++) if (r[i].phys && (uint64_t)r[i].voff < len)
        sparse_buffer_place(base + r[i].voff, r[i].size, 0);
    for (int i = 0; i < n; i++) if (r[i].phys) pc_use((const pool_t *)r[i].phys, 'm', r[i].poff, r[i].size);   // (requested: counted whether or not they succeed)
    for (int i = 0; i < n; i++) if (r[i].phys && ((const pool_t *)r[i].phys)->mem) shp_bind(SHK_MAP, (uint64_t)(uintptr_t)((const pool_t *)r[i].phys)->mem + r[i].poff, r[i].size);   // (Shader-code pools: a data use)
    if (v) return (NVNboolean)ok;
    for (int i = 0; i < n; i++) {
        const pool_t *ph = (const pool_t *)r[i].phys;
        if (!ph) continue;   // Unmapping (null physical pool): the host keeps the storage as is
        if (!ph->mem) { LOG("[RED] MapVirtual: physical pool %p has no storage", (const void *)ph); return 0; }
        uint8_t *base = ph->mem + r[i].poff - r[i].voff;
        if (r[i].voff < 0 || (uint64_t)r[i].voff + r[i].size > o->size || (uint64_t)r[i].poff + r[i].size > ph->size) { LOG("[RED] MapVirtual: request out of range (virtual %#llx+%#llx / pool %#llx, physical %#llx / pool %#llx)", (unsigned long long)r[i].voff, (unsigned long long)r[i].size, (unsigned long long)o->size, (unsigned long long)r[i].poff, (unsigned long long)ph->size); return 0; }
        if (o->mem && o->mem != base) { LOG("[RED] MapVirtual: non-contiguous mapping (true sparse) not implemented: virtual pool %p already maps to %p, this request wants %p", (void *)o, (void *)o->mem, (void *)base); return 0; }
        if ((!i && aliased) || !o->mem) LOGQ(nvn, "[nvn] MapVirtual: the storage of virtual pool %p (%#llx bytes) points at physical pool %p + %#llx", (void *)o, (unsigned long long)o->size, (const void *)ph, (unsigned long long)(r[i].poff - r[i].voff));
        if (!o->mem) o->mem = base;
    }
    return 1;
}

// Samplers: the getters read the parameters in the object. Reduction (min / max of the texels a filtered sample covers)
NVN(nvnSamplerBuilderSetReductionFilter, void, NVNsamplerBuilder *b, NVNsamplerReduction r) { SB(b)->reduction = (uint8_t)r; }
NVN(nvnSamplerSetDebugLabel, void, NVNsampler *s, const char *l) { (void)s; (void)l; }
#define SP(s) (&((const samp_t *)(s))->p)
NVN(nvnSamplerGetMinMagFilter, void, const NVNsampler *s, NVNminFilter *mi, NVNmagFilter *ma) { *mi = (NVNminFilter)SP(s)->minf; *ma = (NVNmagFilter)SP(s)->magf; }
NVN(nvnSamplerGetWrapMode, void, const NVNsampler *s, NVNwrapMode *a, NVNwrapMode *b, NVNwrapMode *c) { *a = (NVNwrapMode)SP(s)->ws; *b = (NVNwrapMode)SP(s)->wt; *c = (NVNwrapMode)SP(s)->wr; }
NVN(nvnSamplerGetLodClamp, void, const NVNsampler *s, float *lo, float *hi) { *lo = SP(s)->lod_min; *hi = SP(s)->lod_max; }
NVN(nvnSamplerGetLodBias, float, const NVNsampler *s) { return SP(s)->lod_bias; }
NVN(nvnSamplerGetCompare, void, const NVNsampler *s, NVNcompareMode *m, NVNcompareFunc *f) { *m = (NVNcompareMode)SP(s)->cmp_mode; *f = (NVNcompareFunc)SP(s)->cmp_func; }
NVN(nvnSamplerGetBorderColor, void, const NVNsampler *s, float *c) { sampler_border_float(SP(s), c); }
NVN(nvnSamplerGetBorderColori, void, const NVNsampler *s, int *c) { memcpy(c, SP(s)->border_i, 16); }
NVN(nvnSamplerGetBorderColorui, void, const NVNsampler *s, uint32_t *c) { memcpy(c, SP(s)->border_ui, 16); }
NVN(nvnSamplerGetMaxAnisotropy, float, const NVNsampler *s) { return SP(s)->aniso; }
NVN(nvnSamplerGetReductionFilter, NVNsamplerReduction, const NVNsampler *s) { return (NVNsamplerReduction)SP(s)->reduction; }
// whether two samplers have the same state (games use it to deduplicate sampler pool entries)
NVN(nvnSamplerCompare, NVNboolean, const NVNsampler *a, const NVNsampler *b) {
    const samp_par *x = SP(a), *y = SP(b);
    return x->minf == y->minf && x->magf == y->magf && x->ws == y->ws && x->wt == y->wt && x->wr == y->wr && x->cmp_mode == y->cmp_mode && x->cmp_func == y->cmp_func && x->reduction == y->reduction &&
           x->lod_min == y->lod_min && x->lod_max == y->lod_max && x->lod_bias == y->lod_bias && x->aniso == y->aniso && x->border_type == y->border_type && !memcmp(x->border, y->border, sizeof x->border);
}

// Texture builder / texture / view
NVN(nvnTextureBuilderSetSize2D, void, NVNtextureBuilder *b, int w, int h) { TB(b)->d.width = w; TB(b)->d.height = h; TB(b)->d.depth = 1; }
NVN(nvnTextureBuilderSetSize3D, void, NVNtextureBuilder *b, int w, int h, int d) { TB(b)->d.width = w; TB(b)->d.height = h; TB(b)->d.depth = d; }
NVN(nvnTextureBuilderSetSwizzle, void, NVNtextureBuilder *b, NVNtextureSwizzle r, NVNtextureSwizzle g, NVNtextureSwizzle bl, NVNtextureSwizzle a) {
    tex_builder_t *o = (tex_builder_t *)b; o->set_swz = 1; o->swz = (uint16_t)((r & 7) | (g & 7) << 3 | (bl & 7) << 6 | (a & 7) << 9);
    if (r != NVN_TEXTURE_SWIZZLE_R || g != NVN_TEXTURE_SWIZZLE_G || bl != NVN_TEXTURE_SWIZZLE_B || a != NVN_TEXTURE_SWIZZLE_A) ONCE_LOGQ(nvn, "TextureBuilderSetSwizzle not identity (%d %d %d %d): remapped with a Metal view when sampling", (int)r, (int)g, (int)bl, (int)a);
}
// STENCIL: the texture reads the stencil of its depth-stencil storage, as a stencil-mode view does. Unreal Engine 4.27 makes its stencil shader resources this way: a second texture
// on the depth buffer's storage, built in stencil mode (DRAGON QUEST VII Reimagined's character occlusion mask, edbfc7a088be545e, tests stencil bits 0x1 and 0x84 of two of them; read as depth, the
// bits followed the depth values and the hero was drawn as a dithered silhouette inside a dithered square)
NVN(nvnTextureBuilderSetDepthStencilMode, void, NVNtextureBuilder *b, NVNtextureDepthStencilMode m) { TB(b)->stencil = m == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL; }
// GA10F mapping classes use a memory kind. Kind 6 is the device default.
// Linear and buffer storage never use the extended tiled class encoding.
static NVNstorageClass texture_storage_class(const nvn_texdesc *d, int extended) {
    if (!dm_sdk_ounce()) return 0;
    if (d->target == NVN_TEXTURE_TARGET_BUFFER ||
        (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) return 0x100;

    // The newer SDK also has descriptors 157..162 beyond the shared header.
    // The first four retain the generic kind. The last two follow ordinary colour.
    int f = d->format;
    int compress = d->flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE;
    int kind;
    if (f <= NVN_FORMAT_NONE || f > 162 ||
        (f >= NVN_FORMAT_RGB8 && f <= NVN_FORMAT_RGB16I) ||
        (f >= NVN_FORMAT_R8_UI2F && f <= NVN_FORMAT_RGB10A2_I2F)) {
        kind = 0;   // No texture kind request for these formats.
    } else if ((f >= NVN_FORMAT_RGB_DXT1 && f <= NVN_FORMAT_BPTC_UFLOAT) ||
               (f >= NVN_FORMAT_RGBA_ASTC_4x4 && f <= NVN_FORMAT_RGBA_ASTC_12x12_SRGB) ||
               (f >= 157 && f <= 160)) {
        kind = 6;   // Block-compressed formats retain the generic kind.
    } else {
        switch (f) {
        case NVN_FORMAT_STENCIL8:         kind = compress ? 10 : 2; break;
        case NVN_FORMAT_DEPTH16:          kind = compress ? 11 : 1; break;
        case NVN_FORMAT_DEPTH24:
        case NVN_FORMAT_DEPTH24_STENCIL8: kind = compress ? 12 : 3; break;
        case NVN_FORMAT_DEPTH32F:         kind = compress ? 9 : 6; break;
        case NVN_FORMAT_DEPTH32F_STENCIL8: kind = compress ? 13 : 4; break;
        default:                          kind = compress ? 8 : 6; break;
        }
    }
    if (extended) return 0x300 | kind;
    return 0x100 | (kind == 6 ? 0 : kind);
}
NVN(nvnTextureBuilderGetStorageClass, NVNstorageClass, const NVNtextureBuilder *b) {
    const tex_builder_t *s = (const tex_builder_t *)b;
    return texture_storage_class(&s->d, s->storage_extended);
}
// Used by Bowser's Fury: the texture's channel swizzle (set by TextureBuilderSetSwizzle at build time, identity R G B A when unset)
NVN(nvnTextureGetSwizzle, void, const NVNtexture *t, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *b, NVNtextureSwizzle *a) {
    unsigned w = tex_swz(CTX(t));
    if (r) *r = (NVNtextureSwizzle)(w & 7); if (g) *g = (NVNtextureSwizzle)(w >> 3 & 7); if (b) *b = (NVNtextureSwizzle)(w >> 6 & 7); if (a) *a = (NVNtextureSwizzle)(w >> 9 & 7);
}
NVN(nvnTextureGetStorageClass, NVNstorageClass, const NVNtexture *t) {
    const tex_t *o = CTX(t);
    return texture_storage_class(&o->d, o->storage_extended);
}
// Metroid Prime 4: Beyond reads a builder's swizzle back before building (identity R G B A when TextureBuilderSetSwizzle was not called, as for the texture)
NVN(nvnTextureBuilderGetSwizzle, void, const NVNtextureBuilder *b, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *bl, NVNtextureSwizzle *a) {
    const tex_builder_t *o = (const tex_builder_t *)b; unsigned w = o->set_swz ? o->swz : 2u | 3u << 3 | 4u << 6 | 5u << 9;
    if (r) *r = (NVNtextureSwizzle)(w & 7); if (g) *g = (NVNtextureSwizzle)(w >> 3 & 7); if (bl) *bl = (NVNtextureSwizzle)(w >> 6 & 7); if (a) *a = (NVNtextureSwizzle)(w >> 9 & 7);
}
NVN(nvnTextureBuilderGetZCullStorageSize, size_t, const NVNtextureBuilder *b) { return zcull_size(&TB(b)->d); }   // as for the texture (zcull_size)
// Packaged texture data in CPU memory (not written into the pool by the game): NVN copies it into the texture storage at TextureInitialize (the CPU cannot write a compressible pool; the driver copies). 13 Sentinels creates all its textures this way
NVN(nvnTextureBuilderSetPackagedTextureData, void, NVNtextureBuilder *b, const void *data) { TB(b)->pkg_data = data; }
NVN(nvnTextureGetFormat, NVNformat, const NVNtexture *t) { return (NVNformat)CTX(t)->d.format; }
NVN(nvnTextureGetTarget, NVNtextureTarget, const NVNtexture *t) { return (NVNtextureTarget)CTX(t)->d.target; }
NVN(nvnTextureSetDebugLabel, void, NVNtexture *t, const char *s) { (void)t; (void)s; }
NVN(nvnTextureViewGetLevels, NVNboolean, const NVNtextureView *v, int *base, int *n) { const view_t *w = (const view_t *)v; *base = w->base_level; *n = w->nlevels; return w->set_levels; }
NVN(nvnTextureViewGetTarget, NVNboolean, const NVNtextureView *v, NVNtextureTarget *t) { const view_t *w = (const view_t *)v; *t = (NVNtextureTarget)w->target; return w->set_target; }
NVN(nvnTextureViewSetDepthStencilMode, void, NVNtextureView *v, NVNtextureDepthStencilMode m) { VW(v)->set_dsmode = 1; VW(v)->dsmode = (uint8_t)m; }   // STENCIL: the replay binds a stencil-only view (tex_by_id)
NVN(nvnTextureViewSetSwizzle, void, NVNtextureView *v, NVNtextureSwizzle r, NVNtextureSwizzle g, NVNtextureSwizzle bl, NVNtextureSwizzle a) {
    view_t *w = VW(v); w->set_swizzle = 1; w->swz[0] = (uint8_t)r; w->swz[1] = (uint8_t)g; w->swz[2] = (uint8_t)bl; w->swz[3] = (uint8_t)a;
    if (r != NVN_TEXTURE_SWIZZLE_R || g != NVN_TEXTURE_SWIZZLE_G || bl != NVN_TEXTURE_SWIZZLE_B || a != NVN_TEXTURE_SWIZZLE_A) ONCE_LOGQ(nvn, "TextureViewSetSwizzle not identity (%d %d %d %d): remapped with a Metal view when sampling", (int)r, (int)g, (int)bl, (int)a);
}

// Color state: alpha test function, logic op (the fields already exist in color_st)
NVN(nvnColorStateSetAlphaTest, void, NVNcolorState *s, NVNalphaFunc f) { ST(color_st, s)->alpha_func = (uint32_t)f; }
NVN(nvnColorStateSetLogicOp, void, NVNcolorState *s, NVNlogicOp op) { ST(color_st, s)->logic_op = (uint32_t)op; }
// Getters and the rest of the multisample state: Pokémon Legends: Z-A (Trinity, SDK 19) reads its state objects and builders back when it builds its pipeline states; the stub returned
// whatever was left in x0 (the object's address), so a blend enable or depth test read back as true, a texture builder's width as an address
NVN(nvnColorStateGetBlendEnable, NVNboolean, const NVNcolorState *s, int i) { return i >= 0 && i < 8 && (((const color_st *)s)->blend_en >> i & 1); }
NVN(nvnColorStateGetAlphaTest, NVNalphaFunc, const NVNcolorState *s) { return (NVNalphaFunc)((const color_st *)s)->alpha_func; }
NVN(nvnColorStateGetLogicOp, NVNlogicOp, const NVNcolorState *s) { return (NVNlogicOp)((const color_st *)s)->logic_op; }
NVN(nvnChannelMaskStateGetChannelMask, void, const NVNchannelMaskState *s, int i, NVNboolean *r, NVNboolean *g, NVNboolean *b, NVNboolean *a) {
    uint32_t m = i >= 0 && i < 8 ? ((const chmask_st *)s)->mask >> (4 * i) & 0xf : 0;
    if (r) *r = (m & 1) != 0; if (g) *g = (m & 2) != 0; if (b) *b = (m & 4) != 0; if (a) *a = (m & 8) != 0;
}
NVN(nvnBlendStateGetBlendTarget, int, const NVNblendState *s) { return (int)((const blend_st *)s)->target; }
NVN(nvnBlendStateGetBlendFunc, void, const NVNblendState *s, NVNblendFunc *sr, NVNblendFunc *dr, NVNblendFunc *sa, NVNblendFunc *da) {
    const blend_st *o = (const blend_st *)s;
    if (sr) *sr = (NVNblendFunc)o->src_rgb; if (dr) *dr = (NVNblendFunc)o->dst_rgb; if (sa) *sa = (NVNblendFunc)o->src_a; if (da) *da = (NVNblendFunc)o->dst_a;
}
NVN(nvnBlendStateGetBlendEquation, void, const NVNblendState *s, NVNblendEquation *er, NVNblendEquation *ea) {
    const blend_st *o = (const blend_st *)s; if (er) *er = (NVNblendEquation)o->eq_rgb; if (ea) *ea = (NVNblendEquation)o->eq_a;
}
NVN(nvnBlendStateGetAdvancedMode, NVNblendAdvancedMode, const NVNblendState *s) { return (NVNblendAdvancedMode)((const blend_st *)s)->adv; }
NVN(nvnBlendStateGetAdvancedPremultipliedSrc, NVNboolean, const NVNblendState *s) { return !((const blend_st *)s)->adv_npm; }
NVN(nvnBlendStateGetAdvancedOverlap, NVNblendAdvancedOverlap, const NVNblendState *s) { return (NVNblendAdvancedOverlap)((const blend_st *)s)->adv_ovl; }
NVN(nvnPolygonStateGetCullFace, NVNface, const NVNpolygonState *s) { return (NVNface)((const poly_st *)s)->cull; }
NVN(nvnPolygonStateGetFrontFace, NVNfrontFace, const NVNpolygonState *s) { return (NVNfrontFace)((const poly_st *)s)->front; }
NVN(nvnPolygonStateGetPolygonMode, NVNpolygonMode, const NVNpolygonState *s) { return (NVNpolygonMode)((const poly_st *)s)->mode; }
NVN(nvnPolygonStateGetPolygonOffsetEnables, NVNpolygonOffsetEnable, const NVNpolygonState *s) { return (NVNpolygonOffsetEnable)((const poly_st *)s)->offset_en; }
NVN(nvnDepthStencilStateGetDepthTestEnable, NVNboolean, const NVNdepthStencilState *s) { return ((const ds_st *)s)->dt; }
NVN(nvnDepthStencilStateGetDepthWriteEnable, NVNboolean, const NVNdepthStencilState *s) { return ((const ds_st *)s)->dw; }
NVN(nvnDepthStencilStateGetDepthFunc, NVNdepthFunc, const NVNdepthStencilState *s) { return (NVNdepthFunc)((const ds_st *)s)->df; }
NVN(nvnDepthStencilStateGetStencilTestEnable, NVNboolean, const NVNdepthStencilState *s) { return ((const ds_st *)s)->st; }
NVN(nvnDepthStencilStateGetStencilFunc, NVNstencilFunc, const NVNdepthStencilState *s, NVNface f) { const ds_st *o = (const ds_st *)s; return (NVNstencilFunc)(f == NVN_FACE_BACK ? o->sf_b : o->sf_f); }
NVN(nvnDepthStencilStateGetStencilOp, void, const NVNdepthStencilState *s, NVNface f, NVNstencilOp *fail, NVNstencilOp *zfail, NVNstencilOp *zpass) {
    const ds_st *o = (const ds_st *)s; int b = f == NVN_FACE_BACK;
    if (fail) *fail = (NVNstencilOp)(b ? o->fail_b : o->fail_f); if (zfail) *zfail = (NVNstencilOp)(b ? o->zfail_b : o->zfail_f); if (zpass) *zpass = (NVNstencilOp)(b ? o->zpass_b : o->zpass_f);
}
// Multisample state: recorded only (the replay uses the sample count, multisample enable and alpha to coverage)
NVN(nvnMultisampleStateSetAlphaToCoverageDither, void, NVNmultisampleState *s, uint32_t e) { ST(ms_obj, s)->a2c_dither = B(e) != 0; }
NVN(nvnMultisampleStateSetRasterSamples, void, NVNmultisampleState *s, int n) { ST(ms_obj, s)->raster_samples = (uint8_t)n; }
NVN(nvnMultisampleStateSetCoverageModulationMode, void, NVNmultisampleState *s, NVNcoverageModulationMode m) { ST(ms_obj, s)->cov_mod = (uint8_t)m; }
NVN(nvnMultisampleStateSetCoverageToColorEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_obj, s)->cov2color_en = B(e) != 0; }
NVN(nvnMultisampleStateSetCoverageToColorOutput, void, NVNmultisampleState *s, int i) { ST(ms_obj, s)->cov2color_out = (uint8_t)i; }
NVN(nvnMultisampleStateSetSampleLocationsGridEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_obj, s)->sl_grid = B(e) != 0; }
NVN(nvnMultisampleStateGetAlphaToCoverageEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_obj *)s)->a2c; }
NVN(nvnMultisampleStateGetAlphaToCoverageDither, NVNboolean, const NVNmultisampleState *s) { return ((const ms_obj *)s)->a2c_dither; }
NVN(nvnMultisampleStateGetRasterSamples, int, NVNmultisampleState *s) { return ((const ms_obj *)s)->raster_samples; }
NVN(nvnMultisampleStateGetCoverageModulationMode, NVNcoverageModulationMode, const NVNmultisampleState *s) { return (NVNcoverageModulationMode)((const ms_obj *)s)->cov_mod; }
NVN(nvnMultisampleStateGetCoverageToColorEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_obj *)s)->cov2color_en; }
NVN(nvnMultisampleStateGetCoverageToColorOutput, int, const NVNmultisampleState *s) { return ((const ms_obj *)s)->cov2color_out; }
NVN(nvnMultisampleStateGetSampleLocationsEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_obj *)s)->sl_en; }
NVN(nvnMultisampleStateGetSampleLocationsGridEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_obj *)s)->sl_grid; }
// Builder and pool queries
NVN(nvnBufferBuilderGetSize, size_t, const NVNbufferBuilder *b) { return (size_t)((const buf_builder_t *)b)->size; }
NVN(nvnBufferBuilderGetMemoryOffset, ptrdiff_t, const NVNbufferBuilder *b) { return (ptrdiff_t)((const buf_builder_t *)b)->off; }
// The storage set with SetStorage (EA SPORTS FC 27's Frostbite renderer reads it back from its texture builders before it initializes the textures). The pool getters return the
// pool's address, as nvnTextureGetMemoryPool does
NVN(nvnBufferBuilderGetMemoryPool, NVNmemoryPool *, const NVNbufferBuilder *b) { return (NVNmemoryPool *)((const buf_builder_t *)b)->pool; }
NVN(nvnTextureBuilderGetMemoryPool, NVNmemoryPool *, const NVNtextureBuilder *b) { return (NVNmemoryPool *)((const tex_builder_t *)b)->pool; }
NVN(nvnTextureBuilderGetPackagedTextureData, const void *, const NVNtextureBuilder *b) { return ((const tex_builder_t *)b)->pkg_data; }
NVN(nvnTextureBuilderGetMemoryOffset, ptrdiff_t, const NVNtextureBuilder *b) { return (ptrdiff_t)((const tex_builder_t *)b)->off; }
NVN_NOPROTO(nvnEventBuilderGetMemoryPool, NVNmemoryPool *, const NVNeventBuilder *b) { return (NVNmemoryPool *)((const ev_builder_t *)b)->pool; }
NVN_NOPROTO(nvnEventBuilderGetMemoryOffset, int64_t, const NVNeventBuilder *b) { return ((const ev_builder_t *)b)->off; }
NVN(nvnTextureBuilderGetTarget, NVNtextureTarget, const NVNtextureBuilder *b) { return (NVNtextureTarget)((const tex_builder_t *)b)->d.target; }
NVN(nvnTextureBuilderGetWidth, int, const NVNtextureBuilder *b) { return (int)((const tex_builder_t *)b)->d.width; }
NVN(nvnTextureBuilderGetHeight, int, const NVNtextureBuilder *b) { return (int)((const tex_builder_t *)b)->d.height; }
NVN(nvnTextureBuilderGetDepth, int, const NVNtextureBuilder *b) { return (int)((const tex_builder_t *)b)->d.depth; }
NVN(nvnTextureBuilderGetLevels, int, const NVNtextureBuilder *b) { return (int)((const tex_builder_t *)b)->d.levels; }
NVN(nvnTextureBuilderGetFormat, NVNformat, const NVNtextureBuilder *b) { return (NVNformat)((const tex_builder_t *)b)->d.format; }
NVN(nvnTextureBuilderGetSamples, int, const NVNtextureBuilder *b) { return ((const tex_builder_t *)b)->d.samples; }
NVN(nvnTextureBuilderGetStride, ptrdiff_t, const NVNtextureBuilder *b) { return (ptrdiff_t)((const tex_builder_t *)b)->d.stride; }
NVN(nvnTextureViewGetFormat, NVNboolean, const NVNtextureView *v, NVNformat *f) { const view_t *w = (const view_t *)v; if (f) *f = (NVNformat)w->format; return w->set_format; }
NVN(nvnTextureViewGetDepthStencilMode, NVNboolean, const NVNtextureView *v, NVNtextureDepthStencilMode *m) { const view_t *w = (const view_t *)v; if (m) *m = (NVNtextureDepthStencilMode)w->dsmode; return w->set_dsmode; }
NVN(nvnTextureViewGetSwizzle, NVNboolean, const NVNtextureView *v, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *b, NVNtextureSwizzle *a) {
    const view_t *w = (const view_t *)v; NVNtextureSwizzle *o[4] = {r, g, b, a};
    for (int c = 0; c < 4; c++) if (o[c]) *o[c] = (NVNtextureSwizzle)(w->set_swizzle ? w->swz[c] : NVN_TEXTURE_SWIZZLE_R + c);
    return w->set_swizzle;
}
NVN(nvnTextureGetDepthStencilMode, NVNtextureDepthStencilMode, const NVNtexture *t) { return ((const tex_t *)t)->stencil ? NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL : NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH; }
NVN(nvnTextureBuilderGetDepthStencilMode, NVNtextureDepthStencilMode, const NVNtextureBuilder *b) { return ((const tex_builder_t *)b)->stencil ? NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL : NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH; }
// The driver's external graphics debugger switch (Nsight / NVN debugger attach): Super Smash Bros. Ultimate fetches it with nvnDeviceGetProcAddress(NULL, …) before creating its device and calls
// it without a null check (main+0x37fe92c); the host has no debugger to attach
NVN_NOPROTO(nvnSetExternalDebuggerEnabledNVX, void, NVNboolean enable) { (void)enable; }
// Transform feedback (vertex outputs captured into buffers): Pokémon Legends: Z-A skins its characters this way. A vertex-only program writes skinned positions and packed normals / tangents
// under rasterizer discard, and the character draws read those buffers as vertex streams. Recorded here and run at replay by the shader's main0_tf entry point, a vertex function that stores the
// captured outputs into the bound buffers (the layout from the program's control section)
NVN(nvnCommandBufferBindTransformFeedbackBuffer, void, NVNcommandBuffer *c, int i, NVNbufferAddress a, size_t n) { shp_bind(SHK_XFB, a, n); *REC(c, OP_TF_BIND, p_tf_bind) = (p_tf_bind){i, 0, a, n}; }
NVN(nvnCommandBufferBindTransformFeedbackBuffers, void, NVNcommandBuffer *c, int first, int n, const NVNbufferRange *r) {
    for (int i = 0; i < n; i++) { shp_bind(SHK_XFB, r[i].address, r[i].size); *REC(c, OP_TF_BIND, p_tf_bind) = (p_tf_bind){first + i, 0, r[i].address, r[i].size}; }
}
NVN(nvnCommandBufferBeginTransformFeedback, void, NVNcommandBuffer *c, NVNbufferAddress a) { shp_bind(SHK_XFB, a, 0); *REC(c, OP_TF_STATE, p_tf_state) = (p_tf_state){0, 0, a}; }
NVN(nvnCommandBufferEndTransformFeedback, void, NVNcommandBuffer *c, NVNbufferAddress a) { shp_bind(SHK_XFB, a, 0); *REC(c, OP_TF_STATE, p_tf_state) = (p_tf_state){1, 0, a}; }
NVN(nvnCommandBufferPauseTransformFeedback, void, NVNcommandBuffer *c, NVNbufferAddress a) { shp_bind(SHK_XFB, a, 0); *REC(c, OP_TF_STATE, p_tf_state) = (p_tf_state){2, 0, a}; }
NVN(nvnCommandBufferResumeTransformFeedback, void, NVNcommandBuffer *c, NVNbufferAddress a) { shp_bind(SHK_XFB, a, 0); *REC(c, OP_TF_STATE, p_tf_state) = (p_tf_state){3, 0, a}; }
NVN(nvnCommandBufferDrawTransformFeedback, void, NVNcommandBuffer *c, NVNdrawPrimitive m, NVNbufferAddress a) {
    shp_bind(SHK_XFB, a, 0);
    *REC(c, OP_DRAW, p_draw) = (p_draw){.prim=m,.instances=1,.ind=a+16};
}

// Device: combined texture handle = texture id | sampler id << 20 (same encoding as the separate handles)
NVN(nvnDeviceGetTextureHandle, NVNtextureHandle, const NVNdevice *d, int tex, int samp) { (void)d; return (NVNtextureHandle)((uint64_t)(uint32_t)tex | (uint64_t)(uint32_t)samp << 20); }
// Handle for texel fetches only (Monster Hunter Rise): a fetch reads the texture descriptor and no sampler, so the handle is the texture ID with sampler ID 0
NVN(nvnDeviceGetTexelFetchHandle, NVNtextureHandle, const NVNdevice *d, int tex) { (void)d; return (NVNtextureHandle)(uint64_t)(uint32_t)tex; }
// Convert the raw report (614.4 MHz ticks, nanoseconds on NVN2: nvn_timestamp.h) to ns on the same guest clock as GetCurrentTimestampInNanoseconds.
NVN(nvnDeviceGetTimestampInNanoseconds, uint64_t, const NVNdevice *d, const NVNcounterData *c) { (void)d; return nvn_timestamp_to_ns(c->timestamp); }
// Current GPU time (ns): the same clock as the counter timestamps -- the guest clock (guest_ns)
NVN(nvnDeviceGetCurrentTimestampInNanoseconds, uint64_t, const NVNdevice *d) { (void)d; return guest_ns(); }
// Ray tracing (NVN2): the memory an acceleration structure needs, and the scratch memory to build and to update it, written to three 64-bit outputs (Nintendo Switch 2 Welcome Tour's
// nn::gfx wrapper, main+0x6130cc in v262144, passes its result struct at +0, +8 and +0x10 and does not clear it first). Unhooked, the call was a red stub that wrote nothing, and the game
// sized its ray tracing heap from what was on the stack: a 4 GiB + 4 KiB pool at boot (0x100001000, round_up(0xffffffff) + a page), which took the application pool past 9 GB
// with its first textures (MapPhysicalMemory refused, abort at CoreSystem::Allocate's null check). Without ray tracing (DM_VK_RAY; nothing builds
// or traces a structure) each size is a small aligned 256 bytes, never 0, for an allocator that checks it
NVN_NOPROTO(nvnDeviceCalculateAccelerationStructureMemoryRequirements, void, const NVNdevice *d, const void *info, uint64_t *size, uint64_t *build_scratch, uint64_t *update_scratch) {
    (void)d; (void)info;
    if (vka_ray_on()) {   // the host keeps the structure proper in memory of its own; the scratch memory is not used
        if (size) *size = vka_as_size(info);
        if (build_scratch) *build_scratch = 256;
        if (update_scratch) *update_scratch = 256;
        return;
    }
    if (size) *size = 256;
    if (build_scratch) *build_scratch = 256;
    if (update_scratch) *update_scratch = 256;
    ONCE_LOGQ(nvn, "nvnDeviceCalculateAccelerationStructureMemoryRequirements: 256 bytes each (no ray tracing on the host)");
}
// Device-local fast-clear hints. Index zero is reserved. The value compared for
// color is the packed 128-bit record, independent of how it was registered.
// These indices must never replace the actual clear value during Vulkan replay.
static pthread_mutex_t fast_clear_mu = PTHREAD_MUTEX_INITIALIZER;
static int fast_clear_slot(void *table, uint8_t *used, int capacity, const void *key, size_t size) {
    pthread_mutex_lock(&fast_clear_mu);
    int i = 0;
    uint8_t *slot = table;
    for (; i < *used && i < capacity; i++, slot += size)
        if (!memcmp(slot, key, size)) break;
    if (i == *used && i < capacity) {
        memcpy(slot, key, size);
        ++*used;
    }
    pthread_mutex_unlock(&fast_clear_mu);
    return i < capacity ? i + 1 : -1;
}

static uint32_t fast_clear_norm(float value, unsigned bits) {
    if (!(value > 0)) return 0;
    if (value >= 1) return (1u << bits) - 1;
    // The fixed-point converter keeps four fractional bits and rounds ties down.
    uint32_t fixed = (uint32_t)(value * (float)(1u << (bits + 4)));
    return (fixed - (fixed >> bits) + 7) >> 4;
}

static uint32_t fast_clear_half(uint32_t bits) {
    // This conversion truncates. The regular float-to-half cast rounds.
    uint32_t sign = (bits >> 16) & 0x8000, mag = bits & 0x7fffffff;
    if (mag > 0x7f800000) return sign | 0x7fff;
    if (mag > 0x477fe000) return sign | 0x7c00;
    if (mag >= 0x38800000) return sign | ((mag - 0x38000000) >> 13);
    if (mag < 0x33800000) return sign;
    return sign | ((0x800000 | (mag & 0x7fffff)) >> (126 - (mag >> 23)));
}

static int fast_clear_color(dev_t_ *d, const void *rgba, NVNformat format, int integer) {
    if (!rgba || format < NVN_FORMAT_R8) return -1;
    // For formats without a packer, accept only known uniform hardware records.
    // Mixed sRGB and packed component values need a format-specific conversion.
    if (format > NVN_FORMAT_RGBA32I) {
        if (integer || format < NVN_FORMAT_RGBX8_SRGB || format > NVN_FORMAT_RGB10A2) return -1;
        float c[4];
        memcpy(c, rgba, sizeof c);
        int rgb = format == NVN_FORMAT_RGBX8_SRGB || format == NVN_FORMAT_RGB5 || format == NVN_FORMAT_RGB565;
        if (c[0] != c[1] || c[0] != c[2] || (!rgb && c[0] != c[3]) || (c[0] != 0.f && c[0] != 1.f)) return -1;
        uint32_t solid[4];
        memset(solid, c[0] == 0.f ? 0 : 255, sizeof solid);
        return fast_clear_slot(d->clear_colors, &d->ncolors, 30, solid, sizeof solid);
    }
    // Each group of twelve has the same component encodings, from R to RGBA.
    int components = 1 + ((int)format - 1) / 12, kind = 1 + ((int)format - 1) % 12;
    int uns = kind == NVN_FORMAT_R8UI || kind == NVN_FORMAT_R16UI || kind == NVN_FORMAT_R32UI;
    int sgn = kind == NVN_FORMAT_R8I || kind == NVN_FORMAT_R16I || kind == NVN_FORMAT_R32I;
    if (integer != (uns || sgn)) return -1;
    uint32_t values[4], key[4] = {0};
    memcpy(values, rgba, sizeof values);
    unsigned bits = kind <= NVN_FORMAT_R8I ? 8 : kind <= NVN_FORMAT_R16I ? 16 : 32;
    // The all-zero shortcut also canonicalizes signed zero and ignores missing channels.
    int zero = 1;
    for (int i = 0; i < components; ++i)
        if (values[i] & (integer ? UINT32_MAX : 0x7fffffffu)) zero = 0;
    if (zero) return fast_clear_slot(d->clear_colors, &d->ncolors, 30, key, sizeof key);
    if (bits == 32) {
        memcpy(key, values, sizeof key);
        if (components <= 2) { key[2] = key[0]; key[3] = key[1]; }
        if (components == 1) key[1] = key[3] = key[0];
    } else {
        uint32_t mask = (1u << bits) - 1;
        for (int i = 0; i < 4; i++) {
            uint32_t u = values[components < 3 ? i % components : i];
            int32_t v;
            float f;
            memcpy(&v, &u, sizeof v);
            memcpy(&f, &u, sizeof f);
            if (uns) u = u > mask ? mask : u;
            else if (sgn) {
                int32_t high = (int32_t)(mask >> 1), low = -high - 1;
                u = (uint32_t)(v < low ? low : v > high ? high : v);
            } else if (kind == NVN_FORMAT_R16F) u = fast_clear_half(u);
            else if (kind == NVN_FORMAT_R8SN || kind == NVN_FORMAT_R16SN)
                u = f < 0 ? 0u - fast_clear_norm(-f, bits - 1) : fast_clear_norm(f, bits - 1);
            else u = fast_clear_norm(f, bits);
            key[(i * bits) / 32] |= (u & mask) << ((i * bits) % 32);
        }
        if (bits == 8) key[1] = key[0];
        key[2] = key[0]; key[3] = key[1];
    }
    return fast_clear_slot(d->clear_colors, &d->ncolors, 30, key, sizeof key);
}
NVN_NOPROTO(nvnDeviceRegisterFastClearColorIndex, int, NVNdevice *d, const float *c, NVNformat f) {
    return fast_clear_color((dev_t_ *)d, c, f, 0);
}
NVN_NOPROTO(nvnDeviceRegisterFastClearColoriIndex, int, NVNdevice *d, const int32_t *c, NVNformat f) {
    return fast_clear_color((dev_t_ *)d, c, f, 1);
}
NVN_NOPROTO(nvnDeviceRegisterFastClearColoruiIndex, int, NVNdevice *d, const uint32_t *c, NVNformat f) {
    return fast_clear_color((dev_t_ *)d, c, f, 1);
}
NVN_NOPROTO(nvnDeviceRegisterFastClearDepthIndex, int, NVNdevice *d, float z) {
    if (z != 0.f && z != 1.f) return -1;
    dev_t_ *o = (dev_t_ *)d;
    // Store the two accepted endpoints. Both signs of zero pass the same test above.
    uint8_t endpoint = z == 1.f;
    return fast_clear_slot(o->clear_depths, &o->ndepths, 2, &endpoint, sizeof endpoint);
}
NVN_NOPROTO(nvnDeviceRegisterFastClearStencilIndex, int, NVNdevice *d, int stencil, NVNformat format) {
    int limit = format == NVN_FORMAT_DEPTH24_STENCIL8 ? 5 :
                format == NVN_FORMAT_DEPTH32F_STENCIL8 || format == NVN_FORMAT_NONE ? 6 : 0;
    if (!limit) return -1;
    dev_t_ *o = (dev_t_ *)d;
    uint8_t value = (uint8_t)stencil;
    return fast_clear_slot(o->clear_stencils, &o->nstencils, limit, &value, sizeof value);
}
NVN_NOPROTO(nvnDeviceRegisterFastClearStencil, NVNboolean, NVNdevice *d, int stencil) {
    return h_nvnDeviceRegisterFastClearStencilIndex(d, stencil, NVN_FORMAT_NONE) >= 0;
}
NVN(nvnDeviceRegisterFastClearColori, NVNboolean, NVNdevice *d, const int *c, NVNformat f) {
    return fast_clear_color((dev_t_ *)d, c, f, 1) >= 0;
}
NVN(nvnDeviceRegisterFastClearColorui, NVNboolean, NVNdevice *d, const uint32_t *c, NVNformat f) {
    return fast_clear_color((dev_t_ *)d, c, f, 1) >= 0;
}
NVN(nvnDeviceRegisterFastClearColor, NVNboolean, NVNdevice *d, const float *c, NVNformat f) { (void)d; (void)c; (void)f; return 1; }
// Same as the color one: a fast clear value is only a hint to the Tegra hardware (Tears of the Kingdom registers its depth clear at startup)
NVN(nvnDeviceRegisterFastClearDepth, NVNboolean, NVNdevice *d, float v) { (void)d; (void)v; return 1; }
// The size of the driver's cache for shaders it compiles from intermediate code (The Great Ace Attorney Chronicles sets 10 at startup); the host compiles nothing at run time
NVN(nvnDeviceSetIntermediateShaderCache, void, NVNdevice *d, int n) { (void)d; (void)n; }

// Command buffer memory usage: record bytes written in this recording (accumulated across segments; the host does not use control memory, always 0); the memory callback switch is ignored.
// It used to be cur - begin: once a recording overflowed into a host segment, cur is in host memory (an address below the guest begin) and it returned 0. SMBW asks for this value after recording each material setup handle,
// and on 0 (with control memory also 0) treats the recording as empty and marks the handle invalid (from main+0x4bb6c it clears bit 0 of the material entry +0x50); later draws no longer CALL it and inherit the previous object's vertex buffers / textures:
// on the iPhone a batch of draws on odd frames of the opening course fetched vertices out of bounds, giving huge triangles and NaN (black band, black-edged glow, grey stripes). Without overflow the accumulated value equals cur - begin.
// As in NVN, the count runs from the start of the command memory the game last added (AddCommandMemory), not from BeginRecording: Fire Emblem: Three Houses adds one 16 MB chunk of a ring to its main
// command buffer and records every frame into it; its memory callback (main+0x9ca960) takes chunk start + used as the position the GPU has reached and frees the ring up to there when the frame's fence
// signals. Counted per recording, the position stayed at one frame's size (about 18 KB), the ring never freed past it, and after the first 16 MB (about 15 s) the callback waited for ring space forever
NVN(nvnCommandBufferGetCommandMemoryUsed, size_t, const NVNcommandBuffer *c) { const cmd_t *m = (const cmd_t *)c;
    return m->begin ? (size_t)m->used : 0; }
NVN(nvnCommandBufferGetControlMemoryUsed, size_t, const NVNcommandBuffer *c) {
    return ((const cmd_t *)c)->ctl_used;
}
NVN(nvnCommandBufferGetControlMemoryFree, size_t, const NVNcommandBuffer *c) {
    return ((const cmd_t *)c)->ctl_size - h_nvnCommandBufferGetControlMemoryUsed(c);
}
NVN(nvnCommandBufferGetControlMemorySize, size_t, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->ctl_size; }
// Size and free bytes of the command memory the game last added (DRAGON QUEST XI S, Unreal Engine 4.18): as in NVN, size = used + free; free is what is left in the current segment
NVN(nvnCommandBufferGetCommandMemoryFree, size_t, const NVNcommandBuffer *c) { const cmd_t *m = (const cmd_t *)c; return m->cur && m->end > m->cur ? (size_t)(m->end - m->cur) : 0; }
NVN(nvnCommandBufferGetCommandMemorySize, size_t, const NVNcommandBuffer *c) { return h_nvnCommandBufferGetCommandMemoryUsed(c) + h_nvnCommandBufferGetCommandMemoryFree(c); }
// The callback switches are independent, and only their low bytes count.
// A disabled command refill can still use a host segment for expanded commands.
NVN_NOPROTO(nvnCommandBufferSetCommandMemoryCallbackEnabled, void, NVNcommandBuffer *c, uint32_t on) {
    CB(c)->cmd_disabled = !(uint8_t)on;
}
NVN_NOPROTO(nvnCommandBufferSetControlMemoryCallbackEnabled, void, NVNcommandBuffer *c, uint32_t on) {
    CB(c)->ctl_disabled = !(uint8_t)on;
}

// nvnProgramSetShadersExt (NVN 55): each stage is 0x18 bytes = NVNshaderData{data, control} + one 8-byte extension field (filled from SMBW main 0x1074ff0).
// The host identifies stages by the control section and does not use the extension field: convert to plain NVNshaderData and hand it to SetShaders.
typedef struct { NVNbufferAddress data; const void *control; uint64_t ext; } shader_data_ext;
NVN_NOPROTO(nvnProgramSetShadersExt, NVNboolean, NVNprogram *p, int n, const shader_data_ext *sd) {
    if (n < 0 || n > 6) { LOG("[RED] ProgramSetShadersExt stage count %d", n); return 0; }
    NVNshaderData plain[6];
    for (int i = 0; i < n; i++) { plain[i].data = sd[i].data; plain[i].control = sd[i].control; if (sd[i].ext) ONCE_LOGQ(nvn, "ProgramSetShadersExt extension field nonzero (%#llx): unused by the host", (unsigned long long)sd[i].ext); }
    return h_nvnProgramSetShaders(p, n, plain);
}

// NVN2 (Switch 2) creates programs from a builder: SetDefaults, SetDevice, SetShaders(count, NVNshaderData[]) and then nvnProgramInitializeFromBuilder (Donkey Kong Bananza). The stages are
// 16-byte {data, control} pairs as in NVN, so initializing from the builder is nvnProgramInitialize + nvnProgramSetShaders. The builder only keeps the caller's array, which the game keeps
// until it initializes the program (its stack frame), as other NVN builders keep their pointers
// Some SDKs use inline field accesses alongside the procedure table. Preserve the
// prefix, device, and padding on reset. List storage belongs to the caller.
typedef struct {
    uint64_t reserved0;
    NVNdevice *dev;
    uint64_t reserved1;
    int sample, nhash;
    const void *hashes;
    int n;
    const NVNshaderData *sd;
    int nmodule;
    const void *modules;
    int nlink;
    const NVNsubroutineLinkageMapPtr *links;
    int trace_depth, callable_depth;
    uint32_t flags;
} prog_builder_t;
_Static_assert(offsetof(prog_builder_t, dev) == 8 && offsetof(prog_builder_t, sample) == 0x18 &&
    offsetof(prog_builder_t, hashes) == 0x20 && offsetof(prog_builder_t, sd) == 0x30 &&
    offsetof(prog_builder_t, modules) == 0x40 && offsetof(prog_builder_t, links) == 0x50 &&
    offsetof(prog_builder_t, n) == 0x28 && offsetof(prog_builder_t, flags) == 0x60 &&
    sizeof(prog_builder_t) == 0x68, "NVN2 program builder layout");
NVN_NOPROTO(nvnProgramBuilderSetDefaults, void, void *b) {
    prog_builder_t *o = b;
    o->sample = o->nhash = o->n = o->nmodule = o->nlink = 0;
    o->hashes = o->modules = NULL;
    o->sd = NULL; o->links = NULL;
    o->trace_depth = o->callable_depth = 2;
    o->flags = 0;
}
NVN_NOPROTO(nvnProgramBuilderSetDevice, void, void *b, NVNdevice *d) { ((prog_builder_t *)b)->dev = d; }
NVN_NOPROTO(nvnProgramBuilderSetShaders, void, void *b, int n, const NVNshaderData *sd) { ((prog_builder_t *)b)->n = n; ((prog_builder_t *)b)->sd = sd; }
NVN_NOPROTO(nvnProgramBuilderGetDevice, NVNdevice *, const void *b) { return ((const prog_builder_t *)b)->dev; }
NVN_NOPROTO(nvnProgramBuilderGetShaderCount, int, const void *b) { return ((const prog_builder_t *)b)->n; }
NVN_NOPROTO(nvnProgramBuilderGetShaders, const NVNshaderData *, const void *b) { return ((const prog_builder_t *)b)->sd; }
NVN_NOPROTO(nvnProgramBuilderSetDebugDataHashes, void, void *b, int n, const void *hashes) {
    prog_builder_t *o = b; o->nhash = n; o->hashes = hashes;
}
NVN_NOPROTO(nvnProgramBuilderGetDebugDataHashes, const void *, const void *b) { return ((const prog_builder_t *)b)->hashes; }
NVN_NOPROTO(nvnProgramBuilderSetSampleShading, void, void *b, int mode) { ((prog_builder_t *)b)->sample = mode; }
NVN_NOPROTO(nvnProgramBuilderGetSampleShading, int, const void *b) { return ((const prog_builder_t *)b)->sample; }
NVN_NOPROTO(nvnProgramBuilderSetSubroutineLinkage, void, void *b, int n, const NVNsubroutineLinkageMapPtr *maps) {
    prog_builder_t *o = b; o->nlink = n; o->links = maps;
}
NVN_NOPROTO(nvnProgramBuilderGetSubroutineLinkageCount, int, const void *b) { return ((const prog_builder_t *)b)->nlink; }
NVN_NOPROTO(nvnProgramBuilderGetSubroutineLinkage, const NVNsubroutineLinkageMapPtr *, const void *b) { return ((const prog_builder_t *)b)->links; }
NVN_NOPROTO(nvnProgramBuilderSetRayTracingModules, void, void *b, int n, const void *modules) {
    prog_builder_t *o = b; o->nmodule = n; o->modules = modules;
}
NVN_NOPROTO(nvnProgramBuilderGetRayTracingModuleCount, int, const void *b) { return ((const prog_builder_t *)b)->nmodule; }
NVN_NOPROTO(nvnProgramBuilderGetRayTracingModuleData, const void *, const void *b) { return ((const prog_builder_t *)b)->modules; }
NVN_NOPROTO(nvnProgramBuilderSetMaxTraceRecursionDepth, void, void *b, int depth) { ((prog_builder_t *)b)->trace_depth = depth; }
NVN_NOPROTO(nvnProgramBuilderGetMaxTraceRecursionDepth, int, const void *b) { return ((const prog_builder_t *)b)->trace_depth; }
NVN_NOPROTO(nvnProgramBuilderSetMaxCallableRecursionDepth, void, void *b, int depth) { ((prog_builder_t *)b)->callable_depth = depth; }
NVN_NOPROTO(nvnProgramBuilderGetMaxCallableRecursionDepth, int, const void *b) { return ((const prog_builder_t *)b)->callable_depth; }
NVN_NOPROTO(nvnProgramBuilderSetProgramRayTracingFlags, void, void *b, uint32_t flags) { ((prog_builder_t *)b)->flags = flags; }
NVN_NOPROTO(nvnProgramBuilderGetProgramRayTracingFlags, uint32_t, const void *b) { return ((const prog_builder_t *)b)->flags; }
// The stack rays need, for programs of ray tracing modules alone: the driver answers 0 for any other (Ocarina of Time's sdk+0x672740), and such programs are refused below
NVN_NOPROTO(nvnProgramGetScratchBytesPerWarp, uint32_t, const NVNprogram *p) { return 0; }
NVN_NOPROTO(nvnProgramInitializeFromBuilder, NVNboolean, NVNprogram *p, const void *b) {
    const prog_builder_t *o = b;
    // Neither backend currently links these modules or maps. Never turn an
    // unsupported pipeline into a successful program with missing stages.
    if (o->nmodule || o->nlink) {
        ONCE_LOG("[RED] ProgramInitializeFromBuilder: %d ray tracing modules and %d subroutine maps are not linked: the program is refused", o->nmodule, o->nlink);
        return 0;
    }
    if (o->n < 0 || o->n > 6 || (o->n && !o->sd)) return 0;
    if (!h_nvnProgramInitialize(p, o->dev)) return 0;
    ((prog_t *)p)->sample_mode = (uint8_t)o->sample;
    if (!o->n || h_nvnProgramSetShaders(p, o->n, o->sd)) return 1;
    // A rejected stage capture publishes no keys. Clear the initial magic so the program cannot appear live.
    ((prog_t *)p)->magic = 0;
    return 0;
}
// A queue NVN2 ties to a primary queue (Donkey Kong Bananza's second queue)
NVN_NOPROTO(nvnQueueBuilderSetPrimaryQueue, void, NVNqueueBuilder *b, NVNqueue *primary) { QB(b)->primary = primary; }
NVN_NOPROTO(nvnQueueBuilderGetPrimaryQueue, NVNqueue *, const NVNqueueBuilder *b) { return ((const queue_builder_t *)b)->primary; }

// ---------- Native images ----------
// A decoded video picture as a texture (nn::gs::NativeImageHandle → nvnNativeImage → nvnTextureInitializeFromNativeImage; Fire Emblem Fortune's Weave's movies, main+0x1900da8, RGBA8). These are not in
// the proc table: the game imports them by name from the sdk. Upstream's handle comes from nn::codec's pool (hle_codec_video.c, not on this branch: dm_native_image is the weak stub below), which keeps the picture as RGBA in the game's pool memory: a linear texture
// over a memory pool of that memory then reads each new picture with no upload. GameChat's camera pictures come the same way (hle_misc.c dm_chat_camera_image: Mario Kart World 1.8.0 makes
// textures of its camera storage at boot and aborts if one fails; with no camera they stay black)
__attribute__((weak)) int dm_chat_camera_image(uint32_t handle, uint8_t **mem, uint64_t *size, uint32_t *w, uint32_t *h, uint32_t *stride) { (void)handle; (void)mem; (void)size; (void)w; (void)h; (void)stride; return 0; }   // hle_misc.c
__attribute__((weak)) int dm_native_image(uint32_t handle, uint8_t **mem, uint64_t *size, uint32_t *w, uint32_t *h, uint32_t *stride) { (void)handle; (void)mem; (void)size; (void)w; (void)h; (void)stride; return 0; }   // hle_codec_video.c; graphics unit tests have no decoder
typedef struct { NVNdevice *dev; uint32_t handle; NVNformat format; } native_builder_t;   // the game gives the builder 0x100 bytes
typedef struct { NVNdevice *dev; uint32_t handle; NVNformat format; uint32_t has_pool; NVNmemoryPool pool; } native_image_t;   // and the image 0x200 (main+0x1900de0: its texture is 0x200 further on)
_Static_assert(sizeof(native_image_t) <= 0x200, "the game's NVNnativeImage");
HLE_FORCE("_Z32nvnNativeImageBuilderSetDefaultsP21NVNnativeImageBuilder", "native images are the host's", void, h_ni_defaults, native_builder_t *b) { NVNdevice *d = b->dev; memset(b, 0, sizeof *b); b->dev = d; }   // the game sets the device first
HLE_FORCE("_Z30nvnNativeImageBuilderSetDeviceP21NVNnativeImageBuilderP9NVNdevice", "native images are the host's", void, h_ni_device, native_builder_t *b, NVNdevice *d) { b->dev = d; }
HLE_FORCE("_Z41nvnNativeImageBuilderSetNativeImageHandleP21NVNnativeImageBuilderN2nn2gs17NativeImageHandleE", "native images are the host's", void, h_ni_handle, native_builder_t *b, uint32_t h) { b->handle = h; }
HLE_FORCE("_Z40nvnNativeImageBuilderSetMemoryPermissionP21NVNnativeImageBuilder30NVNnativeImageMemoryPermission", "native images are the host's: the permission has no meaning there", void, h_ni_perm, native_builder_t *b, int p) { (void)b; (void)p; }
HLE_FORCE("_Z30nvnNativeImageBuilderSetFormatP21NVNnativeImageBuilder9NVNformat", "native images are the host's", void, h_ni_format, native_builder_t *b, NVNformat f) { b->format = f; }
HLE_FORCE("_Z24nvnNativeImageInitializeP14NVNnativeImagePK21NVNnativeImageBuilder", "native images are the host's", NVNboolean, h_ni_init, native_image_t *i, const native_builder_t *b) {
    i->dev = b->dev; i->handle = b->handle; i->format = b->format; i->has_pool = 0;
    return 1;
}
HLE_FORCE("_Z22nvnNativeImageFinalizeP14NVNnativeImage", "native images are the host's", void, h_ni_fini, native_image_t *i) {
    if (i->has_pool) h_nvnMemoryPoolFinalize(&i->pool);
    i->has_pool = 0;
}
HLE_FORCE("_Z35nvnTextureInitializeFromNativeImageP10NVNtextureP14NVNnativeImage", "a linear texture over the picture's memory", NVNboolean, h_ni_texture, NVNtexture *t, native_image_t *i) {
    uint8_t *mem; uint64_t size; uint32_t w, h, stride;
    if (!dm_native_image(i->handle, &mem, &size, &w, &h, &stride) && !dm_chat_camera_image(i->handle, &mem, &size, &w, &h, &stride)) { LOG("[RED] nvnTextureInitializeFromNativeImage: handle %#x names no picture", i->handle); return 0; }
    if (!i->has_pool) {
        // A pool over the game's buffer: placement needs whole pages (an overlap with one of the game's own pools is not checked)
        if (((uintptr_t)mem | size) & 0xFFF) LOG("[RED] nvnTextureInitializeFromNativeImage: handle %#x: picture memory %p of %#llx bytes is not whole 4 KiB pages; its pool may not be placed", i->handle, (void *)mem, (unsigned long long)size);
        NVNmemoryPoolBuilder pb; h_nvnMemoryPoolBuilderSetDefaults(&pb); h_nvnMemoryPoolBuilderSetDevice(&pb, i->dev); h_nvnMemoryPoolBuilderSetStorage(&pb, mem, size);
        h_nvnMemoryPoolBuilderSetFlags(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
        if (!h_nvnMemoryPoolInitialize(&i->pool, &pb)) return 0;
        i->has_pool = 1;
    }
    NVNtextureBuilder tb; h_nvnTextureBuilderSetDefaults(&tb); h_nvnTextureBuilderSetDevice(&tb, i->dev);
    h_nvnTextureBuilderSetTarget(&tb, NVN_TEXTURE_TARGET_2D); h_nvnTextureBuilderSetFormat(&tb, i->format); h_nvnTextureBuilderSetSize2D(&tb, (int)w, (int)h); h_nvnTextureBuilderSetLevels(&tb, 1);
    h_nvnTextureBuilderSetFlags(&tb, NVN_TEXTURE_FLAGS_LINEAR); h_nvnTextureBuilderSetStride(&tb, stride); h_nvnTextureBuilderSetStorage(&tb, &i->pool, 0);
    return h_nvnTextureInitialize(t, &tb);
}

// NVN2's Z-cull compression hint for 32-bit float depth: the host's depth buffers keep their own compression, so there is nothing to set (Fire Emblem Fortune's Weave)
NVN_NOPROTO(nvnCommandBufferSetZCullZF32CompressionEnable, void, NVNcommandBuffer *c, uint32_t on) { (void)c; (void)on; }

// The dirty tile parameter block is copied by value. Texture and view are borrowed,
// the 24-byte region is inline, and all query destinations are independently optional.
typedef struct __attribute__((packed)) {
    const NVNtexture *texture;
    const NVNtextureView *view;
    NVNcopyRegion region;
    uint32_t input1, color1;
    uint64_t output0;
    uint32_t output1, output2;
    uint64_t output3, color0, color3;
    uint32_t color2, input2, input3, input0, depth, stencil;
    uint8_t expand[4];
} dirty_tile_t;
_Static_assert(sizeof(dirty_tile_t) == 116 && offsetof(dirty_tile_t, region) == 16 &&
               offsetof(dirty_tile_t, input1) == 40 && offsetof(dirty_tile_t, output0) == 48 &&
               offsetof(dirty_tile_t, color0) == 72 && offsetof(dirty_tile_t, color2) == 88 &&
               offsetof(dirty_tile_t, input0) == 100 && offsetof(dirty_tile_t, expand) == 112,
               "dirty tile parameter fields");

NVN_NOPROTO(nvnDirtyTileMapParametersSetDefaults, void, dirty_tile_t *p) {
    *p = (dirty_tile_t){ .color2 = 1, .input2 = 16, .input3 = 16 };
}
NVN_NOPROTO(nvnDirtyTileMapParametersSetTexture, void, dirty_tile_t *p, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r) {
    p->texture = t; p->view = v; p->region = *r;
}
NVN_NOPROTO(nvnDirtyTileMapParametersGetTexture, void, const dirty_tile_t *p, const NVNtexture **t, const NVNtextureView **v, NVNcopyRegion *r) {
    if (t) *t = p->texture;
    if (v) *v = p->view;
    if (r) *r = p->region;
}
NVN_NOPROTO(nvnDirtyTileMapParametersSetInputs, void, dirty_tile_t *p, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    p->input0 = a; p->input1 = b; p->input2 = c; p->input3 = d;
}
NVN_NOPROTO(nvnDirtyTileMapParametersGetInputs, void, const dirty_tile_t *p, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    if (a) *a = p->input0;
    if (b) *b = p->input1;
    if (c) *c = p->input2;
    if (d) *d = p->input3;
}
NVN_NOPROTO(nvnDirtyTileMapParametersSetOutputs, void, dirty_tile_t *p, uint64_t a, uint32_t b, uint32_t c, uint64_t d) {
    p->output0 = a; p->output1 = b; p->output2 = c; p->output3 = d;
}
NVN_NOPROTO(nvnDirtyTileMapParametersGetOutputs, void, const dirty_tile_t *p, uint64_t *a, uint32_t *b, uint32_t *c, uint64_t *d) {
    if (a) *a = p->output0;
    if (b) *b = p->output1;
    if (c) *c = p->output2;
    if (d) *d = p->output3;
}
NVN_NOPROTO(nvnDirtyTileMapParametersSetConstantColorTable, void, dirty_tile_t *p, uint64_t a, uint32_t b, uint32_t c, uint64_t d) {
    p->color0 = a; p->color1 = b; p->color2 = c; p->color3 = d;
}
NVN_NOPROTO(nvnDirtyTileMapParametersGetConstantColorTable, void, const dirty_tile_t *p, uint64_t *a, uint32_t *b, uint32_t *c, uint64_t *d) {
    if (a) *a = p->color0;
    if (b) *b = p->color1;
    if (c) *c = p->color2;
    if (d) *d = p->color3;
}
NVN_NOPROTO(nvnDirtyTileMapParametersSetDepthStencilMask, void, dirty_tile_t *p, uint32_t depth, uint32_t stencil) {
    p->depth = depth; p->stencil = stencil;
}
NVN_NOPROTO(nvnDirtyTileMapParametersGetDepthStencilMask, void, const dirty_tile_t *p, uint32_t *depth, uint32_t *stencil) {
    if (depth) *depth = p->depth;
    if (stencil) *stencil = p->stencil;
}
NVN_NOPROTO(nvnDirtyTileMapParametersSetExpandFootprint, void, dirty_tile_t *p, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    p->expand[0] = (uint8_t)a; p->expand[1] = (uint8_t)b; p->expand[2] = (uint8_t)c; p->expand[3] = (uint8_t)d;
}
NVN_NOPROTO(nvnDirtyTileMapParametersGetExpandFootprint, void, const dirty_tile_t *p, uint8_t *a, uint8_t *b, uint8_t *c, uint8_t *d) {
    if (a) *a = p->expand[0];
    if (b) *b = p->expand[1];
    if (c) *c = p->expand[2];
    if (d) *d = p->expand[3];
}
