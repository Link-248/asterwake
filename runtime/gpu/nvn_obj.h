// NVN host-side object layout and command record format: shared by hle_nvn.c (interface layer, writes) and vka_exec.c (Vulkan replay, reads).
// Objects are stored in place in the NVN object memory allocated by the game, with size not exceeding the reserved size in nvn.h (FITS static assertion).
// State objects (Blend / Color / ... 4–0x18 bytes) are small structs the game copies by value; their layout is packed in place with bit-fields.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "nvn.h"
#include "gpu/nvn_tex.h"
#include "dmsh_abi.h"   // the shader library ABI shared with the shader build (DMSH_SEPTEX_SLOT0)

#define MAGIC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define FITS(T, H) _Static_assert(sizeof(T) <= sizeof(H), #T " exceeds the reserved size of " #H)

typedef struct { uint32_t flags; } dev_builder_t;                       FITS(dev_builder_t, NVNdeviceBuilder);
typedef struct {
    uint32_t magic, flags, origin, depth_mode;
    void *dbg_cb, *dbg_data;
    uint32_t clear_colors[30][4];
    uint8_t clear_depths[2];
    uint8_t clear_stencils[6], ncolors, ndepths, nstencils;
} dev_t_;
FITS(dev_t_, NVNdevice);

typedef struct {
    NVNdevice *dev;
    uint32_t flags, flush, cmd_sz, comp_sz, ctl_sz, rt_sz;
    NVNboolean rt_set, cmd_set, comp_set, ctl_set, flush_set;
    void *mem;
    uint32_t mem_sz;
    int priority;
    NVNqueue *primary;
} queue_builder_t;
FITS(queue_builder_t, NVNqueueBuilder);
typedef struct { uint32_t magic; NVNdevice *dev; uint64_t submits; int origin_ll; uint64_t serial; uint64_t last_fence, rt_used; } queue_t;   // last_fence: its last submission's (nvnQueueFenceSync)
FITS(queue_t, NVNqueue);

typedef struct { NVNdevice *dev; void *mem; uint64_t size; uint32_t flags; } pool_builder_t;  FITS(pool_builder_t, NVNmemoryPoolBuilder);
// A virtual pool (flags 0x200) keeps its sparse state in vp (nvn_sparse.h struct vpool, NULL for an aliased one); vmode: 0 not mapped yet, 1 aliased onto one physical pool, 2 sparse
typedef struct { uint32_t magic, flags; uint8_t *mem; uint64_t size; struct vpool *vp; int vmode; } pool_t;   FITS(pool_t, NVNmemoryPool);

typedef struct { const pool_t *pool; int64_t off; int32_t n; } dpool_t;                       // Texture / sampler descriptor pool
FITS(dpool_t, NVNtexturePool); FITS(dpool_t, NVNsamplerPool);

typedef struct {
    NVNdevice *dev; nvn_texdesc d; pool_t *pool; int64_t off;
    uint8_t has_layout, layout[8];
    const void *pkg_data;                // TextureBuilderSetPackagedTextureData: copied into the storage at TextureInitialize (13 Sentinels)
    uint8_t set_swz : 1, stencil : 1;
    uint8_t storage_extended : 1;   // Device flag 0x10000. Shares the byte with set_swz and stencil.
    uint16_t swz;   // TextureBuilderSetSwizzle: r | g << 3 | b << 6 | a << 9 (0 zero 1 one 2 R 3 G 4 B 5 A);
                                         // stencil: TextureBuilderSetDepthStencilMode STENCIL (the texture reads the stencil of its depth-stencil storage, as a stencil-mode view does)
    uint32_t gl_name;   // opaque name in the last four bytes of the builder
} tex_builder_t;                                                                             FITS(tex_builder_t, NVNtextureBuilder);
// Field order packed to 0x80: newer SDKs (SMBW, NVN 55) allocate NVNtexture as 0x80 bytes (allocated from main 0x978c3c, initialized at 0x978cd4);
// the former 0x88 wrote past the object's end and corrupted the adjacent heap block's free list. has_layout sits in the alignment gap after d, layout and serial fill up to 0x80.
typedef struct {
    // set_swz / stencil / swz (as in tex_builder_t) take the alignment gap after d; the size is still 0x80
    uint32_t magic; nvn_texdesc d; uint8_t has_layout, set_swz : 1, stencil : 1;
    uint8_t storage_extended : 1;   // Device flag 0x10000. Shares the byte with set_swz and stencil.
    uint16_t swz; nvn_texlayout L; uint8_t *mem; pool_t *pool; int64_t off; uint8_t layout[8];
    uint64_t serial;                     // Initialization serial: the replay layer uses it to find the texture in the host table (the game may copy the object by value, so object pointers cannot be stored)
} tex_t;                                                                                     FITS(tex_t, NVNtexture);
_Static_assert(sizeof(tex_t) <= 0x80, "tex_t exceeds the newer SDKs' NVNtexture (0x80)");
// Linear layout reserves one pitch per pixel row, even for compressed blocks.
// Keep the original descriptor intact for GetStride.
static inline uint32_t nvn_linear_pitch(const tex_t *t) {
    if (t->d.stride) return t->d.stride;
    uint32_t h = t->d.target == NVN_TEXTURE_TARGET_1D || t->d.target == NVN_TEXTURE_TARGET_1D_ARRAY ? 1 : t->d.height;
    return h ? (uint32_t)(t->L.layer_size / h) : 0;
}
// The newer SDK's (NVN 55, SMBW) NVNtextureView is only 16 bytes: the game keeps it in a 16-byte stack slot (main +0x5796c), and the former 28-byte record wrote out of bounds over the saved fp / lr,
//   so the function returned to 0x100000000 and crashed. Packed into 16 bytes: levels / layers / format / target + swizzle and depth-stencil mode (the last two only recorded for now)
typedef struct { uint8_t set_levels : 1, set_layers : 1, set_format : 1, set_target : 1, set_swizzle : 1, set_dsmode : 1, dsmode : 2;
                 uint8_t target, base_level, nlevels; uint16_t format, min_layer, nlayers; uint8_t swz[4]; uint16_t _rsv; } view_t;
FITS(view_t, NVNtextureView);
_Static_assert(sizeof(view_t) <= 16, "view_t exceeds the newer SDKs' NVNtextureView (16 bytes)");

// Preserve all four border words in the guest object. Only the backend record
// uses numeric floats. The tag shares the reduction byte (modes 0..2).
enum { BORDER_FLOAT, BORDER_INT, BORDER_UINT };
typedef struct {
    uint8_t minf, magf, ws, wt, wr, cmp_mode, cmp_func, reduction : 6, border_type : 2;
    float lod_min, lod_max, lod_bias, aniso;
    union { float border[4]; int32_t border_i[4]; uint32_t border_ui[4]; };
} samp_par;
typedef struct { NVNdevice *dev; samp_par p; float lod_snap; } samp_builder_t;                 FITS(samp_builder_t, NVNsamplerBuilder);
// All of the state lies from byte 8 on, and nvnSamplerInitialize writes every byte of the record (docs/reference/nvn-objects.md): games hash a sampler from byte 8 to tell samplers apart. Super Mario Odyssey's sampler cache
// (main+0x980e20) keys its entries by a CRC-16 of bytes 8-0x5f alone and reuses the ID of the entry whose CRC matches, so filter and wrap modes at bytes 4-7 made samplers that differ only in them one sampler
typedef struct { uint32_t magic, zero; samp_par p; } samp_t;                                  FITS(samp_t, NVNsampler);
_Static_assert(__builtin_offsetof(samp_t, p) == 8 && sizeof(samp_par) == 40, "sampler state from byte 8, with no padding");

// The per-stage shader keys are not kept in prog_t: the game's real NVNprogram may be smaller than the header's 0xC0 (growing prog_t corrupted the adjacent object in Mario); see prog_keys in nvn_keys.h
// sample_mode: ProgramSetSampleShading's (1: the pixel shader runs once per sample, 2: once per pixel, 0: as its file says), own_sample: what its file says
typedef struct { uint32_t magic; uint16_t nstage; uint8_t sample_mode, own_sample; NVNshaderData sd[6]; uint64_t serial; } prog_t;     FITS(prog_t, NVNprogram);   // serial: table key for the replay layer's resolved result

static inline int prog_per_sample(const prog_t *p) { return p && (p->sample_mode == 1 || (!p->sample_mode && p->own_sample)); }

typedef struct { uint32_t magic, fenced; uint64_t fence; } sync_t;   /* fenced 2: by WindowAcquireTexture */                           FITS(sync_t, NVNsync);
typedef struct { const pool_t *pool; int64_t off; } ev_builder_t;                             FITS(ev_builder_t, NVNeventBuilder);
typedef struct { uint32_t magic; volatile uint32_t *val; const pool_t *pool; int64_t off; } ev_t; FITS(ev_t, NVNevent);   // pool / off: EventGetMemoryPool / Offset

typedef struct { uint32_t color_space; float light, average; } win_metadata_t;
typedef struct {
    NVNdevice *dev;
    void *native;
    int32_t ntex, interval;
    NVNtexture *const *tex;
    int32_t active;
    uint32_t has_metadata;
    win_metadata_t metadata;
    uint8_t has_display, has_timeout, reserved[2];   // the display's values and the acquire timeout lie behind this object (hle_nvn.c WB_DISPLAY, WB_TIMEOUT)
} win_builder_t;
_Static_assert(sizeof(win_builder_t) == 56, "legacy window builder footprint");
FITS(win_builder_t, NVNwindowBuilder);
// avail[i]: time at which swapchain image i can be acquired again (ns, monotonic clock) = its display time + one present period; pace: target time of this window's present pacer
typedef struct { uint32_t magic;
    uint8_t has_metadata, has_display, has_timeout, reserved;
    void *native; int32_t ntex, interval, next, crop[4];
    int32_t active;
    NVNtexture *tex[4]; uint64_t presents, avail[4], pace, ticket[4], pfence[4]; } win_t;   // ticket[i]: ticket of the most recent present of image i; pfence[i]: the last fence reserved when it was presented
FITS(win_t, NVNwindow);
_Static_assert(__builtin_offsetof(win_t, tex) == 48 && sizeof(win_t) == 192, "legacy window footprint");
// Only an explicit metadata or timeout setter uses storage beyond the legacy footprint.
typedef struct { win_t base; win_metadata_t metadata; float display[10]; uint32_t timeout[2]; } win_ext_t;
_Static_assert(__builtin_offsetof(win_ext_t, display) == 204, "window display metadata");
FITS(win_ext_t, NVNwindow);
_Static_assert(__builtin_offsetof(win_ext_t, metadata) == 192 && sizeof(win_metadata_t) == 12, "window metadata");

// Command buffer: commands are written into the command memory given by the game (AddCommandMemory), handle = segment start address; when it runs out, the game is called back for more memory
typedef struct {
    uint32_t magic, recording;
    uint8_t *cur;                        // Write pointer of the current command memory segment
    uint64_t nvn_flag10;
                                         // +0x10 is left to the game: its inlined NVN header code writes byte 1 here after AddCommandMemory and before BeginRecording / CallCommands (an internal flag of real NVN; main+0x4da5c, main+0xb8dec etc.).
                                         // This used to be the low byte of end: rewritten to 01 it cut the segment end by up to 254 bytes, and SMBW's material setup handles (512-byte blocks at minimum) kept overflowing into host segments
    uint8_t *end;                        // End of the current command memory segment
    uint8_t *begin;                      // First record of this recording (its handle); recording 2 = not written yet
    PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC cb; void *cb_data;
    NVNdevice *dev;
    uint64_t used;                       // Bytes written since the game last added command memory, across recordings and host segments, including segment-switch JUMPs (returned by GetCommandMemoryUsed)
    int32_t tex_base, samp_base;         // Host-table bases of the texture / sampler pool this command buffer last bound (nvn_pools.c nvn_dpool_alloc; 0 = the first pool of its kind)
    size_t ctl_size;                     // Bytes in the last control memory block supplied by the game
    int64_t copy_row, copy_img;          // The last SetCopyRowStride / SetCopyImageStride recorded into this command buffer (copy_keep: the layout of the bytes it keeps)
    float line_width;                    // Last width in this recording, zero when inherited from a prior list or call
    uint8_t *ctl_base;
    size_t ctl_used;                     // Retained across recordings until AddControlMemory
    uint8_t cmd_disabled, ctl_disabled, ctl_link;
    uint32_t recording_mode;
} cmd_t;                                                                                   FITS(cmd_t, NVNcommandBuffer);
_Static_assert(sizeof(cmd_t) == 136 && offsetof(cmd_t, recording_mode) == 132, "command buffer footprint");

// ---------- State objects (defaults follow the NVN / GL defaults) ----------
typedef struct { uint32_t blend_en : 8, logic_op : 4, alpha_func : 4; } color_st;            FITS(color_st, NVNcolorState);
typedef struct { uint32_t mask; } chmask_st;            /* 4 bits per target: r=1 g=2 b=4 a=8, bit set = write */ FITS(chmask_st, NVNchannelMaskState);
// adv: NVN advanced blend mode (0 = none); adv_npm: the source is not premultiplied (SetAdvancedPremultipliedSrc(false)); adv_ovl: overlap mode (0 = uncorrelated, the default). Zero in adv_unnormalized preserves the normalized default
typedef struct { uint64_t target : 3, src_rgb : 7, dst_rgb : 7, src_a : 7, dst_a : 7, eq_rgb : 3, eq_a : 3, adv : 6, adv_npm : 1, adv_ovl : 2, adv_unnormalized : 1; } blend_st;
FITS(blend_st, NVNblendState);
typedef struct { uint8_t enable, samples, a2c, a2c_dither, raster_samples, cov_mod, cov2color_en, cov2color_out, sl_en, sl_grid; } ms_st;
_Static_assert(sizeof(ms_st) == 10, "multisample replay bytes");
// A multisample state with sample positions of its own is recorded with the first 8 behind it: x | y << 4 in 1/16 pixel from the corner of the target's first row, as the hardware
// takes them (the driver neither turns them for a lower-left origin nor leaves a sample out: sdk+0x69a0f0). Without the grid the state's first ones stand for every pixel
enum { NVN_SAMPLE_POS = 8 };
typedef struct { ms_st st; uint8_t pos[NVN_SAMPLE_POS]; } ms_pos_st;
typedef struct { uint32_t cull : 2, front : 1, mode : 2, offset_en : 3; } poly_st;           FITS(poly_st, NVNpolygonState);
typedef struct {
    uint64_t dt : 1, dw : 1, df : 4, st : 1, sf_f : 4, sf_b : 4,
             fail_f : 4, zfail_f : 4, zpass_f : 4, fail_b : 4, zfail_b : 4, zpass_b : 4;
} ds_st;                                                                                     FITS(ds_st, NVNdepthStencilState);
typedef struct { uint32_t fmt : 8, offset : 19, stream : 5; } va_st;                         FITS(va_st, NVNvertexAttribState);
typedef struct { uint32_t stride, divisor; } vs_st;                                          FITS(vs_st, NVNvertexStreamState);

// ---------- Command records: {op, size (including header, aligned to 8)} + payload ----------
// arg: 0, or REC_PACKED and what a packed record keeps in its header. Games size heaps by the bytes a recording takes (see draw_rec below), so the binds every mesh repeats take
// 16 bytes: a buffer's address in the low 48 bits of the one payload word, its size's low 16 above it, the rest in arg. What does not fit takes the long record.
// A capture holds the long ones (nvn_capture.c cap_widen)
typedef struct { uint16_t op, arg; uint32_t size; } op_hdr;
#define REC_PACKED 0x8000
static inline unsigned rec_arg(const void *a) { op_hdr h; memcpy(&h, (const uint8_t *)a - sizeof h, sizeof h); return h.arg & REC_PACKED ? h.arg : 0; }
static inline int rec_packs(uint64_t addr, uint64_t size, int size_bits) { return !(addr >> 48) && !(size >> size_bits); }
enum {
    OP_END, OP_JUMP, OP_BEGIN, OP_CALL,                                             // OP_BEGIN is no longer recorded (hle_nvn.c BeginRecording)
    OP_SIGNAL_EVENT, OP_REPORT_COUNTER, OP_COPY_B2B, OP_UPDATE_UB,                 // CPU-visible side effects
    OP_SET_RT, OP_CLEAR_COLOR, OP_CLEAR_DS, OP_VIEWPORTS, OP_SCISSOR, OP_DEPTH_RANGE,
    OP_BIND_PROGRAM, OP_BIND_STATE, OP_BIND_VATTR, OP_BIND_VSTREAM, OP_BIND_VBUF,
    OP_BIND_UBO, OP_BIND_SSBO, OP_BIND_TEX, OP_BIND_SAMP,
    OP_STENCIL, OP_POLY_OFFSET, OP_DRAW, OP_DRAW_IDX, OP_DISPATCH, OP_BARRIER,
    OP_SET_TEX_POOL, OP_SET_SAMP_POOL, OP_COPY_B2T, OP_COPY_STRIDE, OP_BLEND_COLOR, OP_COPY_T2B, OP_BIND_IMG, OP_COPY_T2T, OP_RESET_COUNTER, OP_CLEAR_TEX, OP_CLEAR_BUF, OP_DEPTH_CLAMP, OP_RENDER_COND, OP_FENCE_SYNC, OP_TF_BIND, OP_TF_STATE, OP_RAST_DISCARD, OP_VP_SWIZZLE, OP_BIND_TEX1, OP_PRIM_RESTART, OP_BIND_UBO_SMALL, OP_BIND_VBUF1, OP_DRAW_TEX, OP_ALPHA_REF, OP_PUSH_CONST,
    OP_WAIT_EVENT, OP_WAIT_SYNC,   // GPU waits: the queue goes on past them once the event or sync is reached (vka_qsched.h)
    OP_DLSS,   // NVN2's DLSS evaluation (p_dlss; hle_nvn.c "NVN2's DLSS")
    OP_DEPTH_BOUNDS,   // SetDepthBounds (p_depth_bounds; nvn_dbnd.h)
    OP_PATCH_SIZE,     // SetPatchSize: input control points per patch
    OP_BIND_RANGES,   // Caller-owned uniform or storage descriptors read at replay
    OP_MESSAGE_RESET,  // NVN2 GPU write of the message buffer header
    OP_BIND_MESSAGE,  // per-stage GPU message buffer
    OP_BIND_ACCEL,  // acceleration structure addresses, by stage
    OP_CLEAR_COLOR_I, OP_CLEAR_COLOR_UI,  // Android integer words, same size as a float clear
    OP_RESOLVE_DEPTH, // make the bound depth surface readable
    OP_GRAPHICS_PRIORITY, // graphics hint and engine report
    OP_ENGINE_MARKER, // engine, event, domain and copied label
    OP_TESS_INNER, OP_TESS_OUTER,
    OP_VP_ARRAY,   // scissors or depth ranges of viewports 1 to 15 (p_vp_array); viewport 0's are OP_SCISSOR and OP_DEPTH_RANGE
    OP_ENGINE_COND,  // an NVN2 enable of compute or copies alone (p_render_cond with pad = NVN_COND_COMPUTE / NVN_COND_COPY)
    OP_AS_BUILD, OP_AS_COPY,   // acceleration structures (nvn_accel.h p_as_build, p_as_copy)
    OP_COUNT_
};
// Payload (immediately follows op_hdr)
// The 13-bit method count includes three prefix words.
enum {
    NVN_MARK_POP = 1u << 24, NVN_MARK_PUSH = 3u << 24, NVN_MARK_INSERT = 5u << 24,
    NVN_MARK_COMPUTE = 1u << 23, NVN_MARK_BYTES = (0x1fff - 3) * 4
};
typedef struct { uint32_t event, domain; } nvn_marker_id;
typedef struct { nvn_marker_id id; char label[]; } p_engine_marker;
static inline int nvn_marker_read(const void *payload, uint32_t size, nvn_marker_id *id) {
    if (size < 16 || (size & 7) || size > 16 + NVN_MARK_BYTES) return 0;
    memcpy(id, payload, sizeof *id);
    uint32_t event = id->event & ~NVN_MARK_COMPUTE;
    if (event == NVN_MARK_POP) return size == 16;
    if ((event != NVN_MARK_PUSH && event != NVN_MARK_INSERT) || size == 16) return 0;
    const uint8_t *s = (const uint8_t *)payload + sizeof *id;
    size_t n = size - 16;
    const uint8_t *end = memchr(s, 0, n);
    if (!end || end < s + n - 8) return 0;
    for (; end < s + n; end++) if (*end) return 0;
    return 1;
}
typedef struct { uint32_t immediate, index, mask, value, compute, report; } p_graphics_priority;
static inline int nvn_graphics_priority_valid(const p_graphics_priority *p) {
    return p->immediate <= 0xffff && p->index == 0x47f && p->mask == 0x3f0000 &&
           p->value == ((p->immediate & 63) << 16) && p->compute <= 1 &&
           p->report == (0x801a | ((p->immediate & 255) << 16));
}
typedef struct { uint64_t target; uint32_t bytes, deferred; } p_msg_reset;
typedef struct { p_msg_reset dst; uint32_t stage, value; } p_msg_bind;
typedef struct {
    uint8_t stage, first, n, reserved[5];
    uint64_t src;
    uint64_t addr[32];
} p_accel_bind;
typedef struct { int32_t n; const tex_t *color[8]; view_t cview[8]; uint8_t has_cview[8]; const tex_t *depth; view_t dview; uint8_t has_dview; } p_set_rt;
typedef struct { int32_t index, mask; float rgba[4]; } p_clear_color;
// The typed clears keep the four 32-bit words in rgba. Copy them as bytes until the view is known.
// Older Android recordings may append exact words after the ordinary float clear.
typedef struct { p_clear_color base; uint32_t words[4]; } p_clear_color_exact;
typedef struct { uint64_t h; NVNdrawTextureRegion d, s; } p_draw_tex;   // nvnCommandBufferDrawTexture: texture handle, destination (pixels) and source (texels) regions
typedef struct { int32_t mode, pad; uint64_t addr; } p_render_cond; enum { NVN_COND_COMPUTE = 1, NVN_COND_COPY = 2 };   // (OP_ENGINE_COND: pad says whose) mode 0 / 1: SetRenderEnableConditional (render if the 64-bit counters at addr and addr + 16 are equal / not equal), 2 / 3: SetRenderEnable(true / false)
typedef struct { volatile uint32_t *val; uint32_t mode, value; } p_wait_event;   // nvnCommandBufferWaitEvent: the event's word, NVNeventWaitMode (0 EQUAL, 1 GEQUAL_WRAP), the value
typedef struct { const sync_t *sync; } p_wait_sync;                                // nvnCommandBufferWaitSync
typedef struct { float depth; int32_t depth_mask, stencil, stencil_mask; } p_clear_ds;
// x, y, w, h, near, far: the old six-float stride and record size are kept. The depth range is a command of its own (DEPTH_RANGE), so the first viewport's unused near slot
// carries the device's window origin when the command was recorded: 1 + NVNwindowOriginMode, 0 in older captures (the device origin at replay, as before; nxnative 8f51289d)
typedef struct {
    int32_t first, n;
    union { float v[16][6]; struct { float xywh[4]; int32_t origin; }; };
} p_viewports;
typedef struct { int32_t x, y, w, h; } p_scissor;
typedef struct { float n, f; } p_depth_range;
typedef struct { int32_t first, n, depth, pad; union { p_scissor sc; p_depth_range dr; } v[15]; } p_vp_array;   // depth: v holds depth ranges, else scissors
typedef struct { uint32_t on, index; } p_prim_restart;
typedef struct { int32_t size; } p_patch_size;
typedef struct { uint32_t value[2]; } p_tess_inner;
typedef struct { uint32_t value[4]; } p_tess_outer;
typedef struct { int32_t on; float lo, hi; } p_depth_bounds;   // SetDepthBounds: the enable and the bounds as the game passed them (clamped and checked at replay, nvn_dbnd.h)
typedef struct { int32_t on; } p_depth_clamp;   // SetDepthClamp: depth outside [near, far] is clamped instead of clipped
typedef struct { int32_t first, n; uint8_t sw[16][4]; } p_vp_swizzle;   // SetViewportSwizzles: per viewport the source of clip x, y, z, w (NVNviewportSwizzle) XOR the identity (0, 2, 4, 6), so 0 = unchanged
typedef struct { const prog_t *prog; int32_t stages; } p_bind_program;   // prog: the host's copy (nvn_keys.h prog_copy), never the game's object
// Independent raster setters, each with one 32-bit word.
enum { BIND_CONS_ENABLE = 10, BIND_CONS_DILATE = 11, BIND_CONS_MODE = 12, BIND_REPRESENTATIVE = 13, BIND_POINT_SIZE = 17 };   // (14 to 16: BIND_RATE_*, below)
static inline int nvn_cons_word_ok(int kind, uint32_t word) {
    if (kind == BIND_CONS_ENABLE) return word <= 1;
    if (kind == BIND_CONS_DILATE) return word <= 3;
    return kind == BIND_CONS_MODE && word < 64 && (word & 3) != 3;
}
// kind: 0 blend 1 color 2 chmask 3 ms 4 poly 5 ds 6 line width 7 provoking vertex 8 exclusive scissor 9 sample mask (Android). Recorded with the state object's own bytes only (hle_nvn.c bind_state): 16 bytes with the header for color, channel mask and polygon state,
// 24 for blend, multisample and depth-stencil, instead of 40 for all. Readers take that kind's size from bytes. Games size display-list heaps by GetCommandMemoryUsed: Super Mario Odyssey's
// "DisplayList" GPU heap (62 MB, a bump allocator, main+0x5e8280) filled while a kingdom loaded with 40-byte state binds (39% of its bytes), and every display list after that got no memory
typedef struct { int32_t kind; uint8_t bytes[0x18]; } p_bind_state;
// NVN2's coarse shading (Android). A viewport's palette turns a rate image's index into a rate, 4 bits per entry: 5 = one pixel shader run per pixel, 6 to 11 = one per
// 2x1, 1x2, 2x2, 4x2, 2x4, 4x4 pixels, 1 to 4 = several per pixel, 0 = none. The SDK fills entries the game leaves out with 5. With no image bound every pixel reads index 0.
// Palette mode 1 takes the viewport's palette; any other takes the one the shader names.
enum { BIND_RATE_PALETTE = 14, BIND_RATE_MODE = 15, BIND_RATE_IMAGE = 16 };
typedef struct { uint32_t view, on, rate[2]; } p_rate_palette;
typedef struct { p_rate_palette pal; uint32_t mode, image; const tex_t *tex; } shading_st;   // viewport 0's palette; the image itself only with DM_VK_RATE_LOG
typedef struct { uint32_t on, pad; const void *tex; } p_rate_image;   // recorded with DM_VK_RATE_LOG; else just the first word
// log2 of the rate's width | height << 4; 0 = every pixel, also where the rate is not known here (an image, a palette named by the shader)
static inline unsigned nvn_coarse_rate(const shading_st *s) {
    static const uint8_t log2wh[16] = {[6] = 0x01, [7] = 0x10, [8] = 0x11, [9] = 0x12, [10] = 0x21, [11] = 0x22};
    return s->pal.on && s->mode == 1 && !s->image ? log2wh[s->pal.rate[0] & 15] : 0;
}
typedef struct { uint32_t slot, x, y; } p_exclusive;   // slot 0..15 has packed [lo,hi) endpoints, slot 16 sets the enable in x
typedef struct { int32_t first, n; uint32_t st[32]; } p_bind_vattr;   // NVN2 (Ampere) has 32 vertex attributes, the X1 16; a capture's record holds n of them
static inline const p_bind_vattr *vattr_rec(const void *a, p_bind_vattr *t) {   // packed: the count in the header, the states alone behind it
    unsigned g = rec_arg(a); if (!g) return a;
    t->first = 0; t->n = (int32_t)(g & 63); memcpy(t->st, a, 4 * (size_t)t->n); return t;
}
typedef struct { int32_t first, n; vs_st st[16]; } p_bind_vstream;
// Strides and divisors that fit 16 bits (all real ones) take 4 bytes a stream, as in the driver's command: first carries BIND_VSTREAM_SMALL and the entries are {stride, divisor} halves.
// Read it with vstream_rec
#define BIND_VSTREAM_SMALL (1 << 8)
static inline const p_bind_vstream *vstream_rec(const void *a, p_bind_vstream *t) {
    const p_bind_vstream *b = a; unsigned g = rec_arg(a); if (!g && b->first != BIND_VSTREAM_SMALL) return b;
    const uint16_t *e = g ? a : (const uint16_t *)b->st; int32_t n = g ? (int32_t)(g & 31) : b->n; t->first = 0; t->n = n >= 0 && n <= 16 ? n : 0;
    for (int i = 0; i < t->n; i++) t->st[i] = (vs_st){e[2 * i], e[2 * i + 1]};
    return t;
}
typedef struct { int32_t first, n; NVNbufferRange r[16]; } p_bind_vbuf;
// A single bounded binding: 16 bytes packed (the native vertex-buffer command takes 24), 24 with an address or size that does not fit. Replay expands both to the same state.
enum { VBUF1_SIZE_BITS = 27, BUF_SIZE_BITS = 24 };
typedef struct { uint32_t index, size; uint64_t addr; } p_bind_vbuf1;
static inline const p_bind_vbuf *vbuf_rec(uint32_t op, const void *a, p_bind_vbuf *t) {
    if (op != OP_BIND_VBUF1) return a;
    const p_bind_vbuf1 *b = a; unsigned g = rec_arg(a);
    if (g) { uint64_t w = *(const uint64_t *)a; t->first = g & 15; t->n = 1; t->r[0] = (NVNbufferRange){w << 16 >> 16, w >> 48 | (uint64_t)(g >> 4 & 0x7ff) << 16}; return t; }
    t->first = (int32_t)b->index; t->n = 1; t->r[0] = (NVNbufferRange){b->addr, b->size}; return t;
}
typedef struct { int32_t stage, index; uint64_t addr, size; } p_bind_buf;  // UBO / SSBO
// Uniform bindings likewise take 16 or 24 bytes instead of 32 (the native inline command takes 20). See memory.md, model heaps sized by command records.
// So do storage bindings (the native command takes 20 too): the same short records under OP_BIND_SSBO, the 24-byte one marked in its stage. Read both with bind_buf_rec
typedef struct { uint16_t stage, index; uint32_t size; uint64_t addr; } p_bind_ubo_small;
#define BIND_SSBO_SMALL 0x8000
static inline const p_bind_buf *bind_buf_rec(uint32_t op, const void *a, p_bind_buf *t) {
    const p_bind_ubo_small *b = a; unsigned g = op == OP_BIND_UBO ? 0 : rec_arg(a);
    if (g) { uint64_t w = *(const uint64_t *)a; *t = (p_bind_buf){g & 7, g >> 3 & 15, w << 16 >> 16, w >> 48 | (uint64_t)(g >> 7 & 0xff) << 16}; return t; }
    if (op != OP_BIND_UBO_SMALL && !(op == OP_BIND_SSBO && b->stage & BIND_SSBO_SMALL)) return a;
    *t = (p_bind_buf){b->stage & ~BIND_SSBO_SMALL, b->index, b->addr, b->size}; return t;
}
typedef struct {
    uint32_t stage;
    uint16_t first;
    uint8_t n, storage;
    uint64_t src;                 // live guest address, zero in a portable capture
    NVNbufferRange range[16];     // only n entries in the packet, materialized at capture
} p_deferred_ranges;
// defer / src: the handles of BindTexturesDeferred are read from src at execution time (h at recording time is only a fallback)
typedef struct { int32_t stage, first, n, defer; uint64_t src; uint64_t h[32]; } p_bind_handles; // Separate texture / sampler handles
// Variable-length bind payload, immediately after its op_hdr. Check the prefix before reading the count.
static inline int bind_handles_count(const p_bind_handles *b) {
    op_hdr hdr;
    memcpy(&hdr, (const uint8_t *)b - sizeof hdr, sizeof hdr);
    size_t prefix = sizeof hdr + offsetof(p_bind_handles, h);
    if (hdr.size < prefix) return -1;
    unsigned n = (unsigned)b->n;
    return n <= sizeof b->h / sizeof b->h[0] && n <= (hdr.size - prefix) / sizeof b->h[0] ? (int)n : -1;
}
// nvnCommandBufferBindTexture (one combined handle) is laid out as the hardware's command: the handle 16 bytes from the start of the record, where an engine that patches its recorded commands
// in place writes a new one. Luigi's Mansion 3 takes the command memory base + GetCommandMemoryUsed before each such bind (main+0x7c8964) and stores a handle there + 0x10 every frame
// (main+0xb7d0d4); in a p_bind_handles record that word is the count, and the replay read a handle as a count of 535 million. h is the handle as the game gives it (32 bits: texture ID |
// sampler ID << 20, all a patch writes); tbase / sbase are the numbering bases of the descriptor pools the command buffer had bound (hle_nvn.c bind_handles), added when it is read.
// With both bases 0 (the first pools, nearly always) the record ends after h, 24 bytes with the header, and stage carries BIND_TEX1_NOBASE (see p_bind_state for why the size counts).
// Read it with bind_rec, which gives a p_bind_handles
typedef struct { int32_t stage, slot; uint64_t h; int32_t tbase, sbase; } p_bind_tex1;
#define BIND_TEX1_NOBASE 0x100
// NVN2's command is four words with the handle in the last (nvnCommandBufferBindTexture in the driver of SDK 21), so a Switch 2 game's record without bases is 16 bytes with its header and
// keeps the handle 12 bytes in: stage carries BIND_TEX1_NVN2 and the slot from bit 16, and the handle stands where slot does
#define BIND_TEX1_NVN2 (1 << 9)
static inline uint32_t bind_tex1_handle(const void *a) { const p_bind_tex1 *b = a; return b->stage & BIND_TEX1_NVN2 ? (uint32_t)b->slot : (uint32_t)b->h; }
static inline const p_bind_handles *bind_rec(uint32_t op, const void *a, p_bind_handles *t) {
    if (op != OP_BIND_TEX1) return a;
    const p_bind_tex1 *b = a; uint32_t h = bind_tex1_handle(a); uint64_t tid = h & 0xfffff, sid = h >> 20;
    int nobase = b->stage & BIND_TEX1_NOBASE; int32_t tb = nobase ? 0 : b->tbase, sb = nobase ? 0 : b->sbase;
    t->stage = b->stage & 0xff; t->first = b->stage & BIND_TEX1_NVN2 ? b->stage >> 16 : b->slot; t->n = 1; t->defer = 0; t->src = 0;
    t->h[0] = (tid ? tid + (uint64_t)tb : 0) | (sid ? sid + (uint64_t)sb : 0) << 20; return t;
}
// Texture slots of a stage: 0-127 nvnCommandBufferBindTexture's (combined handles), 128-255 the separate texture binds. The driver keeps the two in tables of their own (c2 DMSH_C2_TEX + 8 r and
// DMSH_C2_SEPTEX + 8 r, dmsh_abi.h), which the shaders' reflection names as these slots, so a game may bind both kinds in the same frame (Monster Hunter Rise: BindTexture slot 0 beside separate slots 0-4)
#define NVN_SEPTEX_SLOT0 DMSH_SEPTEX_SLOT0
typedef struct { int32_t face, value_mask, mask, ref, which; } p_stencil;  // which: 0 value mask 1 write mask 2 reference value
typedef struct { float factor, units, clamp; } p_poly_offset;
// p_draw.prim of an NVN2 nvnCommandBufferDrawMeshTasks (first, count: task workgroups, or mesh workgroups for a program without a task shader): outside NVN's primitives.
// Recorded on Android only, where the Vulkan replay draws it through a mesh pipeline (vka_draw.c)
// A draw in three dimensions (nvnCommandBufferDrawMeshTasks3D, *3DIndirect) keeps y | z << 16 in instances and x * y * z in count: its shaders see one flat workgroup number.
// An indirect one has NVN_MESH_3D_IND there and {x, y, z} at ind. mdi_i is the draw's number in its multi-draw, also without a count (c0 + DMSH_C0_DRAW_NUMBER)
#define NVN_PRIM_MESH 0x100
#define NVN_MESH_3D_IND (-1)
typedef struct { int32_t prim, first, count, instances, base_instance; uint64_t ind; uint64_t mdi_cnt; int32_t mdi_i; uint16_t mdi_n, mdi_stride; } p_draw;   // instances 0 counts as 1; ind != 0: DrawArraysIndirect, the arguments are read by the GPU from that address; mdi_cnt != 0: draw mdi_i of an indirect-count multi-draw of mdi_n draws mdi_stride bytes apart (drawn only while mdi_i < the u32 at mdi_cnt; mdi_stride 0: not representable)
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// Cold-path limits for one complete split index binding. Never trim a draw.
enum { NVN_INDEX_GATHER_BYTES = 256 * 1024, NVN_INDEX_GATHER_RUNS = 8 };
#endif
typedef struct { int32_t prim, itype, count, base_vertex, base_instance, instances; uint64_t ibuf, ind; uint64_t mdi_cnt; int32_t mdi_i; uint16_t mdi_n, mdi_stride; } p_draw_idx;   // ind != 0: DrawElementsIndirect, {count, instances, first index, base vertex, base instance} read by the GPU from that address; mdi_cnt: as in p_draw
// A draw record stops before ind unless it is an indirect draw or a multi-draw (hle_nvn.c rec_draw); read it with draw_rec / draw_idx_rec, which give the missing fields as 0.
// Games size command memory by what nvnCommandBufferGetCommandMemoryUsed reports, so a plain draw must not take more of it than the real driver's commands do. Breath of the Wild
// records each mesh's draw into a scratch command buffer and reserves that many bytes per mesh for the model's prerecorded draws, in the heap its resource size table sizes:
// at 0x50 bytes per recorded draw (0x30 now, with its END) three models needed one 4 KB page more than their table entry, and loading them crashed (main+0x155a7a4)
// The driver's own commands are shorter still (SDK 21, its functions run in an emulator: 24 bytes for DrawElements, 16 for DrawArrays, 24 to 28 for DrawArraysInstanced), and Super Mario Bros. Wonder's
// Switch 2 program sizes its model heaps by them: with 40 and 32 bytes one model asked for 0x5424 bytes where 0x5000 fit, and New Game crashed. So a draw without instancing or base vertex takes
// p_draw_idx_small or the first two words of p_draw_small, an instanced one all of p_draw_small; a value that does not fit takes the long record
typedef struct { int32_t count; uint32_t first_prim; int32_t instances; uint32_t base_instance; } p_draw_small;   // first_prim: first << 12 | prim
typedef struct { int32_t count; uint8_t prim, itype; uint16_t pad; uint64_t ibuf; } p_draw_idx_small;
static inline size_t draw_small(const p_draw *d, p_draw_small *s) {   // bytes of s to record, 0: the long record
    if (d->ind || d->mdi_cnt || (uint32_t)d->prim >> 12 || (uint32_t)d->first >> 20) return 0;
    *s = (p_draw_small){d->count, (uint32_t)d->first << 12 | (uint32_t)d->prim, d->instances, (uint32_t)d->base_instance};
    return d->instances == 1 && !d->base_instance ? 8 : 16;
}
static inline const p_draw *draw_rec(const void *a, uint32_t size, p_draw *t) {
    if (size - 8 >= sizeof *t) return a;
    memset(t, 0, sizeof *t);
    if (size - 8 > sizeof(p_draw_small)) { memcpy(t, a, size - 8); return t; }
    p_draw_small s = {.instances = 1}; memcpy(&s, a, size - 8 < sizeof s ? 8 : sizeof s);
    t->count = s.count; t->first = (int32_t)(s.first_prim >> 12); t->prim = s.first_prim & 0xfff; t->instances = s.instances; t->base_instance = (int32_t)s.base_instance; return t;
}
static inline int draw_idx_small(const p_draw_idx *d, p_draw_idx_small *s) {
    if (d->ind || d->mdi_cnt || d->base_vertex || d->base_instance || d->instances != 1 || (uint32_t)d->prim > 255 || (uint32_t)d->itype > 255) return 0;
    *s = (p_draw_idx_small){d->count, (uint8_t)d->prim, (uint8_t)d->itype, 0, d->ibuf}; return 1;
}
static inline const p_draw_idx *draw_idx_rec(const void *a, uint32_t size, p_draw_idx *t) {
    if (size - 8 >= sizeof *t) return a;
    memset(t, 0, sizeof *t);
    if (size - 8 != sizeof(p_draw_idx_small)) { memcpy(t, a, size - 8); return t; }
    const p_draw_idx_small *s = a; t->prim = s->prim; t->itype = s->itype; t->count = s->count; t->ibuf = s->ibuf; t->instances = 1; return t;
}
typedef struct { int32_t x, y, z; uint64_t caller, ind; } p_dispatch;   // caller: return address of the game call site (to locate the dispatcher); ind != 0: DispatchComputeIndirect, the group counts are read by the GPU from that address
typedef struct { const dpool_t *pool; } p_set_pool;
typedef struct { uint64_t src; const tex_t *tex; view_t view; uint8_t has_view; NVNcopyRegion r; int32_t flags; } p_copy_b2t;
// Compute the byte interval once for placement, staging and replay. A guest can supply
// signed strides. Reject wrap before a short span could authorize a larger transfer.
static inline size_t nvn_copy_bytes(size_t wb, size_t rows, size_t nz, int64_t row_st, int64_t img_st, size_t *row, size_t *img) {
    if (!wb || !rows || !nz || row_st < 0 || img_st < 0) return 0;
    size_t rs = row_st ? (size_t)row_st : wb, full, tail, n;
    if (rs < wb || __builtin_mul_overflow(rs, rows, &full) || full > INT64_MAX) return 0;
    // A single slice has no next image. Its unused stride need not fit a Vulkan image height.
    size_t is = nz > 1 && img_st ? (size_t)img_st : full;
    tail = full - rs + wb;
    if ((nz > 1 && is < tail) || __builtin_mul_overflow(is, nz - 1, &n) || __builtin_add_overflow(n, tail, &n)) return 0;
    *row = rs; *img = is;
    return n;
}
// A host-only bit in flags: DM_COPY_RESOLVE = this is a Downsample (multisample resolve), recorded as a texture copy so everything else treats it as one (reads the source, writes the destination)
#define DM_COPY_RESOLVE 0x40000000
// A host-only bit in a buffer-to-texture copy's flags: DM_COPY_KEPT = the recording kept the source bytes (hle_nvn.c copy_keep), described by a p_copy_kept after the texture
// snapshot. src stays the guest address. The bytes are laid out with the row and image
// strides of the record, not the replay's copy stride state; they live until the game gives out the command memory the record is in again
#define DM_COPY_KEPT 0x20000000
typedef struct { const uint8_t *data; uint64_t n; int64_t row, img; } p_copy_kept;   // row / img: 0 = tightly packed, as without SetCopyRowStride / SetCopyImageStride
static inline const p_copy_kept *copy_kept(const p_copy_b2t *c) {
    return c->flags & DM_COPY_KEPT ? (const p_copy_kept *)((const uint8_t *)c + ((sizeof(p_copy_b2t) + 7) & ~(size_t)7) + sizeof(tex_t)) : NULL;
}
typedef struct { const tex_t *src, *dst; view_t sv, dv; uint8_t has_sv, has_dv; NVNcopyRegion sr, dr; int32_t flags; } p_copy_t2t;   // Reused for T2B: src stores the destination buffer address
// FSR 3.1's inputs for one DLSS evaluation (vka_exec.c dlss_eval, mode 4 -> vka_fsr3.c): the colour and output rectangles as a copy's, then depth, motion vectors, jitter, their scale, the reset
typedef struct { p_copy_t2t c; const tex_t *depth, *motion; float jitter[2], mv[2]; uint32_t reset; } p_dlss_t2t;
typedef struct { const tex_t *tex; view_t view; uint8_t has_view, is_uint; NVNcopyRegion r; int32_t mask; union { float f[4]; uint32_t u[4]; } c; } p_clear_tex;   // is_uint: 0 float, 1 unsigned, 2 signed (Android)
typedef struct { int64_t stride; int image; } p_copy_stride;   // image: SetCopyImageStride (bytes per layer / depth slice) instead of SetCopyRowStride
// NVN2's DLSS evaluation: the parameters at the time of the call, each texture snapped after the record (hle_nvn.c "NVN2's DLSS"; vka_exec.c dlss_eval)
enum { DLSS_COLOR, DLSS_DEPTH, DLSS_MOTION, DLSS_OUTPUT, DLSS_BIAS, DLSS_EXPOSURE, DLSS_TEXTURES };
typedef struct { const tex_t *tex[DLSS_TEXTURES]; uint64_t net; int32_t iw, ih, ow, oh, base[DLSS_TEXTURES][2]; float mv[2], jitter[2], pre_exposure; uint32_t flags, reset; } p_dlss;
typedef struct { uint64_t addr, size; uint32_t value, _pad; } p_clear_buf;   // buffer filled with a 32-bit value (ClearBuffer)
typedef struct { float rgba[4]; } p_blend_color;
typedef struct { float ref; } p_alpha_ref;
typedef struct { uint16_t compute, offset; uint32_t size; uint8_t data[]; } p_push_const;   // NVN2 push constants: inline bytes or a source address when size carries NVN_PUSH_DEFERRED   // SetAlphaRef: the reference of the alpha test (ColorStateSetAlphaTest)
typedef struct { int32_t index, pad; uint64_t addr, size; } p_tf_bind;   // BindTransformFeedbackBuffer(s): one record per buffer (index 0-3)
typedef struct { int32_t what, pad; uint64_t ctl; } p_tf_state;          // what: 0 begin, 1 end, 2 pause, 3 resume; ctl = the game's 32-byte control buffer
typedef struct { int32_t on; } p_rast_discard;

// Entry point of the Vulkan replay layer: replays a set of command handles into the current submission
void mtl_exec(const uint8_t *handle);
void mtl_sub_fill(uint64_t dst, uint64_t n, uint32_t value);   // in-order buffer fill within the submission (OP_CLEAR_BUF)
void mtl_exec_rest(const uint64_t *handles, int n);   // Tells which handles in this submission still follow the current handle (used by the pass lookahead across handles)
// Present: draw the swapchain texture to the window
uint64_t mtl_present(const tex_t *t, double period_s, const int crop[4]);   // Enqueue a present and return the ticket immediately; period_s: minimum time this image is displayed (= present period, 0 = unlimited)
void mtl_present_wait(uint64_t ticket);                    // Wait until the present with this ticket has been processed (blit committed to the GPU queue)
void mtl_present_flush(void);                              // Wait until all enqueued presents have been processed
void mtl_present_test_stall(uint64_t ns);                  // Unit test: extra pause in ns before each present on the present thread
int mtl_display_hz(void);                                   // Maximum refresh rate of the screen (Hz) when there is a window, 0 without a window
void mtl_set_tex_pool_n(int n);                            // Texture descriptor pool capacity: texture IDs outside the pool are treated as 'empty slots' (read 0)
// Timing instrumentation: submissions are tagged with the frame number; GPU time = sum of GPUEnd−GPUStart over all of that frame's command buffers, readable only after all complete (otherwise −1)
void mtl_set_frame(uint64_t f);
double mtl_gpu_ms(uint64_t f);
void mtl_sub_index(const uint64_t *h, int n);   // Start of submission: build the store lookahead index in replay order
void xv_test_counts(int *dc, int *viol);
int mtl_gpu_span(uint64_t f, uint64_t *t0, uint64_t *t1);   // The frame's earliest GPUStart / latest GPUEnd (mach absolute time, ns); returns 0 if not all complete or there is no GPU time
void mtl_stats(uint64_t *passes, uint64_t *draws);
uint64_t mtl_drawable_ns_take(void);   // Take and zero: cumulative ns spent waiting for nextDrawable in present   // Cumulative useResource calls actually issued / skipped by same-encoder dedup   // Cumulative argument buffer new-encode / reuse counts
int mtl_has_window(void);
int mtl_fps_target(void);                                   // target frame rate 30 / 60 (power-saving mode, DM_FPS, the game itself asking for 30)
int mtl_warm_wait(int timeout_ms);
int mtl_link_active(void);
int mtl_link_wait_tick(int vsyncs, uint64_t timeout_ns);   // vsyncs = the game's present interval
int mtl_link_wait_ticks(int ticks, uint64_t timeout_ns);   // the same in the display link's own ticks
int mtl_link_rate(void);   // the display link's rate: 120, 60 or 30 Hz
double mtl_presented_time(uint64_t n);
int mtl_link_tick(uint64_t n, double *target, double *lead_ms, int *ticks, double *gap_ms);   // the display-link tick that took the n-th present (0 = none: no display link, or not taken yet)
int mtl_link_stalled(void);   // the display link is silent (background, occluded window, a stall) and queued frames are dropped instead of shown
int mtl_snap_on(void); uint64_t mtl_snap_acquire_wait(void);   // present snapshots (DM_PRESENT_SNAP): on, and acquire's wait for ring capacity (returns ns spent pacing)
   // Actual presentation time (seconds) of the n-th present (counted from 1); 0 = not ready, −1 = dropped
// Texture release (at Finalize)
void mtl_tex_init(const tex_t *t);      // TextureInitialize: the serial belongs to a live texture object until mtl_tex_release
void mtl_tex_release(tex_t *t);
void mtl_pkg_stats(uint64_t *uploads, uint64_t *reuploads);
unsigned mtl_cpu_tex_count(void);   // live textures the CPU writes (retired snapshots are excluded)
uint64_t mtl_pkg_edge_skips(void);   // packaged texture checks that found only writes beside the texture (pkg_edges_clean)
uint64_t mtl_upload_ns_take(void);   // Take and zero: time spent uploading packaged textures on the submit thread since last time   // DM_NVN_DIRTYCHECK diagnostic: number of missed detections   // Packaged textures: number of first uploads, number of re-uploads due to pool content changes
void mtl_create_stats(uint64_t *lib, uint64_t *pso);   // Cumulative: number of shader libraries loaded synchronously on the submit thread, number of render + compute pipelines created synchronously (those taken from warm-up do not count)
// CPU texture read: starting at level / layer0, written into dst with row / img byte strides
void mtl_read_texels(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img);
// Descriptor pool registration (texture ID / sampler ID → object snapshot), program release
void mtl_reg_tex(int id, const tex_t *t, const view_t *v);
void mtl_reg_tex_gone(int id);   // the ID stays registered, its memory pool finalized (runtime/vulkan/vka_replay.c: a captured registry entry, as the live run left it)
void mtl_reg_image(int id, const tex_t *t, const view_t *v);   // RegisterImage declares image use even when the builder omitted IMAGE
// textures written by WriteTexels (recorded by serial): the replay layer treats them like packaged textures, uploaded from guest memory and re-uploaded on dirty pages
void mtl_tex_cpu_written(const tex_t *t);
void vka_tex_flushed(const void *p, uint64_t n);   // Android (vka_tex.c): the game flushed [p, p + n) of a mapped pool
void mtl_tex_write_region(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img);
int mtl_tex_gpu_owned(uint64_t serial);                                  // its host texture is a render target or shader-writable: GPU content, never re-uploaded from guest memory
// hle_nvn.c: a texture tex_flush_upload / tex_dirty_upload registered and has not resolved yet; GPU copies written into the destination texture's storage as well (see there)
int nvn_ft_tracked(uint64_t serial);
int nvn_tex_mirror_b2t(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img);
int nvn_tex_mirror_t2t(const tex_t *s, unsigned sl, unsigned ss, const NVNcopyRegion *sr, const tex_t *d, unsigned dl, unsigned ds, const NVNcopyRegion *dr);
// Compact layout in the seven formerly zero bytes of cap_prog. No guest
// address or shader data travels with it. A zero tag means no layout.
typedef struct {
    uint8_t tag, images, accel, message, separate, room_lo, room_hi;
} nvn_compute_tail;
enum { NVN2_CAPTURE_SIZE = 0xd8 };  // includes the stage and compute layout, past the 0x48-byte key prefix
void mtl_reg_samp(int id, const samp_par *p);
int mtl_registered_samp(int id, samp_par *out);
void mtl_prog_release(prog_t *p);
void mtl_prog_forget(const prog_t *p);   // program finalize, submit lock held: drop it from every queue's bindings
void mtl_prog_retire(void *keys);   // a program's replaced or finalized key table (nvn_program.c nvn_pk_publish): freed once no replay work queued before can read it
void mtl_prog_bound(const prog_t *p);   // a program bound with a compute, task or mesh stage: its prepared pipeline is fetched now (Android)
void mtl_prog_prefetch(const prog_t *p);   // loads a new program's shader libraries in the background
