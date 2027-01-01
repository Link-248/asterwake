// What the parts of NVN, the console's graphics API, share: hle_nvn.c (device, programs, events, queue), hle_nvnpool.c, hle_nvntex.c, hle_nvncmd.c, hle_nvnwindow.c, hle_nvnstate.c, hle_nvndlss.c, hle_nvntiles.c. Only these include it
#pragma once
#include "guest/hle.h"
#include "gpu/nvn_protos.h"
#include "nvn_count.h"
#include "gpu/nvn_tex.h"
#include "gpu/nvn_pools.h"
#include "gpu/nvn_message.h"
#include "gpu/nvn_sparse.h"
#include "gpu/nvn_sync.h"
#include "gpu/nvn_present.h"
#include "gpu/nvn_deswizzle.h"
#include "gpu/nvn_mtl.h"
#include "nvn_pace.h"
#include "vulkan/vka_bind.h"
#include "nvn_fstep.h"
#include "gpu/nvn_timestamp.h"
#include "base/front.h"
#include "gpu/nvn_dirty.h"
#include <unistd.h>
#include <sys/mman.h>
#include <errno.h>
#include <stdio.h>
#include <sys/resource.h>
#include <assert.h>
#include <stdatomic.h>
#define NVN_KEY_CHECK_MAPPING
#include "gpu/nvn_keys.h"
#undef NVN_KEY_CHECK_MAPPING
#pragma GCC visibility push(hidden)
// ---------- Slot table, thunks, unimplemented stubs ----------
typedef struct { _Atomic uint64_t cnt; void *fn; } nvn_slot_t;
extern nvn_slot_t nvn_slot[NVN_NFUNC];
int nvn_counting(void);
extern void *nvn_real[NVN_NFUNC];
typedef struct { const char *name; void *fn; } nvn_impl;
#define NVN(name, ret, ...)                                                                       \
    ret h_##name(__VA_ARGS__);                                                                    \
    static const NVNT_##name chk_##name __attribute__((unused)) = h_##name;                       \
    PLAT_TABLE(swnvn) static const nvn_impl e_##name = {#name, (void *)h_##name}; \
    ret h_##name(__VA_ARGS__)
// Newer interfaces without prototypes: no signature check
#define ONCE_LOG(...) do { static int once_; if (!once_++) LOG("[nvn] " __VA_ARGS__); } while (0)
#define ONCE_LOGQ(g, ...) do { static int once_; if (!once_++) LOGQ(g, "[nvn] " __VA_ARGS__); } while (0)   // a note default play would print: only while log group g is on (dm.h "Log groups")
#define NVN_NOPROTO(name, ret, ...)                                                               \
    ret h_##name(__VA_ARGS__);                                                                    \
    PLAT_TABLE(swnvn) static const nvn_impl e_##name = {#name, (void *)h_##name}; \
    ret h_##name(__VA_ARGS__)
extern int g_log;
#define OLOG(...) do { if (g_log) LOG("[nvn] " __VA_ARGS__); } while (0)
// ---------- Boolean parameters: Switch callers do not extend them, only look at the low 8 bits ----------
#define B(x) ((x) & 0xff)

#include "gpu/nvn_obj.h"
extern _Atomic int g_integer_clears, g_control_records;
extern int g_nvn2_calls;
__attribute__((weak)) int dm_sdk_ounce(void);
__attribute__((weak)) void dm_gfx_pool_fileback(const void *mem, uint64_t size, int kind);
__attribute__((weak)) int dm_gfx_fileback_line(char *b, size_t n);
void pc_use(const pool_t *p, int kind, int64_t off, uint64_t n);
void pc_log(uint64_t present);
void h_nvnMemoryPoolBuilderSetDefaults(NVNmemoryPoolBuilder *b);
void h_nvnMemoryPoolBuilderSetDevice(NVNmemoryPoolBuilder *b, NVNdevice *d);
void h_nvnMemoryPoolBuilderSetStorage(NVNmemoryPoolBuilder *b, void *m, size_t n);
void h_nvnMemoryPoolBuilderSetFlags(NVNmemoryPoolBuilder *b, int f);
// A pool's CPU mapping: none for GPU-only storage (CPU_NO_ACCESS) or a virtual GPU range, even after the virtual pool maps physical pages, though the host has an address for both
static inline uint8_t *pool_cpu_map(const pool_t *p) { return p->flags & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL) ? NULL : p->mem; }
uint8_t *vpool_reserve(pool_t *o);
void vpool_release(pool_t *o);   // sparse virtual pools, see MapVirtual
int shp_use(int k, uint64_t a, uint64_t n, uint64_t *plo, uint64_t *pn);
// a program-address use not placed for (gate 0). (g_shp_data is read after shp_use noted the use under g_shp_mu: shp_mixed on another thread sees the note, or this sees the flag)
static inline int shp_skip(int k, uint64_t a, uint64_t n) { return shp_use(k, a, n, NULL, NULL) == 1 && !g_shp_place && !atomic_load(&g_shp_data); }
void shp_bind_slow(int k, uint64_t a, uint64_t n);
// Keep the page walk and its stack frame off the ordinary indexed draw path.
static __attribute__((noinline)) void sparse_buffer_need(uint64_t, uint64_t);
extern void vka_pool_need_soon(const void *addr, uint64_t len, const char *why);
void sparse_buffer_address(uint64_t, uint64_t);
extern _Atomic int g_latepool_n;   // "Pools only textures use", hle_nvnpool.c
void late_use(uint64_t a, uint64_t n);
static inline void shp_bind(int k, uint64_t a, uint64_t n) {
    if (!a) return;
    if (__builtin_expect(atomic_load_explicit(&g_latepool_n, memory_order_relaxed) != 0, 0)) late_use(a, n);
    if (__builtin_expect(atomic_load_explicit(&g_shp_n, memory_order_relaxed) != 0, 0)) shp_bind_slow(k, a, n);
    if ((k == SHK_SSBO || k == SHK_IND || ((k == SHK_COPY || k == SHK_CLEAR || k == SHK_UPDATE || k == SHK_IBUF || k == SHK_UBO) && n)) &&
        a >= atomic_load_explicit(&g_vp_lo, memory_order_relaxed) && a < atomic_load_explicit(&g_vp_hi, memory_order_relaxed))
        sparse_buffer_need(a, n);
}
void shp_report(uint64_t presents);
void h_nvnCommandBufferClearBuffer(NVNcommandBuffer *c, NVNbufferAddress dst, size_t n, uint32_t value);
void h_nvnCommandBufferUpdateUniformBuffer(NVNcommandBuffer *c, NVNbufferAddress buf, size_t size, ptrdiff_t off, size_t n, const void *data);
NVNboolean h_nvnMemoryPoolInitialize(NVNmemoryPool *p, const NVNmemoryPoolBuilder *b);
void hostseg_release(uintptr_t lo, uintptr_t hi);   // host-lent command segments (nvnCommandBufferAddCommandMemory)
// (uploads are queued to helpers under the read lock: with the write lock held none is added, and the helpers need no pool lock to finish theirs)
// The game takes an address in a pool: the guest's own, so on Android it need not wait for the placement (vka_mem.c "Pools placed beside the game"). Virtual pools wait: their
// pages are matched to placed segments right after
static inline void pool_need_soon(const pool_t *p, const void *addr, uint64_t len, const char *why) {
    if (atomic_load_explicit(&g_latepool_n, memory_order_relaxed)) late_use((uintptr_t)addr, len);
    if (!(p->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) { vka_pool_need_soon(addr, len, why); return; }
    (void)p; mtl_pool_need(addr, len, why);
}
void h_nvnMemoryPoolFinalize(NVNmemoryPool *p);
void ft_flush(const uint8_t *a, uint64_t n);
void h_nvnMemoryPoolFlushMappedRange(const NVNmemoryPool *p, ptrdiff_t off, size_t n);
NVNboolean h_nvnDeviceConvertCooperativeVectorMatrix(const NVNdevice *dev, const void *src, uintptr_t unused2, const void *src_desc, void *dst, uintptr_t unused5, const void *dst_desc, uint32_t rows, uint32_t cols);
void sampler_border_float(const samp_par *p, float *c);
// ---------- Textures ----------
#define TB(b) ((tex_builder_t *)(b))
void h_nvnTextureBuilderSetDefaults(NVNtextureBuilder *b);
void h_nvnTextureBuilderSetDevice(NVNtextureBuilder *b, NVNdevice *d);
void h_nvnTextureBuilderSetFlags(NVNtextureBuilder *b, int f);
void h_nvnTextureBuilderSetTarget(NVNtextureBuilder *b, NVNtextureTarget t);
void h_nvnTextureBuilderSetLevels(NVNtextureBuilder *b, int v);
void h_nvnTextureBuilderSetFormat(NVNtextureBuilder *b, NVNformat f);
void h_nvnTextureBuilderSetStride(NVNtextureBuilder *b, ptrdiff_t s);
void h_nvnTextureBuilderSetStorage(NVNtextureBuilder *b, NVNmemoryPool *p, ptrdiff_t off);
#define CTX(t) ((const tex_t *)(t))
int nvn_ft_tracked(uint64_t serial);
NVNboolean h_nvnTextureInitialize(NVNtexture *t, const NVNtextureBuilder *b);
size_t zcull_size(const nvn_texdesc *d);
static inline unsigned tex_swz(const tex_t *t) { return t->set_swz ? t->swz : 2u | 3u << 3 | 4u << 6 | 5u << 9; }   // the channel mapping: identity R G B A when TextureBuilderSetSwizzle was not called
#define VW(v) ((view_t *)(v))
// ---------- Samplers ----------
#define SB(b) (&((samp_builder_t *)(b))->p)
NVNboolean h_nvnProgramInitialize(NVNprogram *p, NVNdevice *d);
__attribute__((weak)) void mtl_prog_forget(const prog_t *p);
NVNboolean h_nvnProgramSetShaders(NVNprogram *p, int n, const NVNshaderData *sd);
extern _Atomic uint64_t g_sync_ns;
extern _Atomic uint64_t g_pres_fence[2], g_pres_n;
// ---------- Queue ----------
#define QB(b) ((queue_builder_t *)(b))
// ---------- Command buffer: record into the game's command memory, perform CPU-visible side effects at submit ----------
#define CB(c) ((cmd_t *)(c))
uint64_t dm_nvn_frame_count(void);
void cs_dump(void);
void *rec(NVNcommandBuffer *c, uint32_t op, size_t payload);
#define REC(c, OP, T) ((T *)rec((c), (OP), sizeof(T)))
// Binding records with arrays are allocated by the actual count: prefix fields + n elements (the replay side reads only the first n). Previously they were recorded at fixed length for the maximum count (bind vertex buffers 272 bytes, bind textures / samplers 280 bytes,
// while there are usually only 1–2 in practice), and the empty tail took 40–50% of the command bytes per frame; the advanced stats page of the level 88 sorceress recorded 12.5 MB per frame, using up the game's own command memory pool (about 105 segments x 128 KB per frame)
#define RECN(c, OP, T, ARR, N) ((T *)rec((c), (OP), offsetof(T, ARR) + sizeof(((T *)0)->ARR[0]) * (size_t)(N)))
// Records with textures snapshot the texture objects (0x80 bytes each, after the record struct) and replay reads the snapshots: an NVN command no longer depends on the API object once recorded, and the game may finalize, free or reuse it before submitting.
// Unity (Engage) does so when it changes scenes; only the object pointer used to be recorded, and replay read other data (a texture 1869367126 high).
#define SNAP_OFF(T) ((sizeof(T) + 7) & ~(size_t)7)
#define REC_SNAP(c, OP, T, K) ((T *)rec((c), (OP), SNAP_OFF(T) + (size_t)(K) * sizeof(tex_t)))
const tex_t *tex_snap(void *rec_, size_t off, int k, const NVNtexture *t, uint64_t ra);
__attribute__((weak)) void mtl_prog_bound(const prog_t *p);
// Multisample objects are copied by value. Keep their packed coordinates
// separate from the existing replay record, which carries the basic controls.
typedef struct __attribute__((packed)) {
    uint32_t enable:1, a2c:1, a2c_dither:1, sl_en:1, sl_grid:1, truncate:1, :2;
    uint32_t samples:5, cov_mod:2, raster_samples:5, cov2color_en:1, cov2color_out:3, :8;
    uint8_t locations[16], reserved[4];
} ms_obj;
// ---------- State objects: packed in place (nvn_obj.h) ----------
#define ST(T, x) ((T *)(x))
extern _Atomic uint64_t g_sub_wall_ns, g_sub_cpu_ns, g_sub_instr;
extern _Atomic uint64_t g_cum_sub_instr, g_cum_sub_cpu_ns;
void thr_cycles(uint64_t *instr, uint64_t *cyc);
static inline uint64_t thr_sys_ns(void) { return (uint64_t)plat_thread_self_system_ns(); }
extern _Atomic uint64_t g_cum_sub_cyc, g_cum_sub_sys_ns, g_cum_sub_wall_ns;
extern _Atomic uint64_t g_nvn_ns;
__attribute__((weak)) void dm_keys_stop(void);
extern _Atomic uint64_t g_fs_settle_seq;
// The colours and brightness of the display a game's HDR picture was made for: kept where the driver keeps them (builder + 0x40), past the older API's smaller builder, so a mark in
// the builder says they are there. A window made from it takes them over. The present is SDR and maps nothing by them
enum { WB_DISPLAY_AT = 0x40, HDR_DISPLAY_N = 10 };
#define WB_DISPLAY(b) ((float *)((uint8_t *)(b) + WB_DISPLAY_AT))
uint64_t h_nvnWindowBuilderGetAcquireTimeout(const NVNwindowBuilder *b);
void h_nvnWindowSetAcquireTimeout(NVNwindow *w, uint64_t ns);
// Whether late frames may raise the hold above the cap's vsyncs (profile fps_hold, DM_FPS_HOLD=on / off). Off for a game whose updates do not wait for the presents and step
// by the cap whatever the hold (Age of Calamity): holding frames there only paces the screen, and the device lowered the GPU clock to the longer hold, so frames got slower and
// the hold never came back (battle GPU 10 → 41 ms at the same draws, 20 fps at thermal state 0); off, each frame is shown as soon as it is ready
__attribute__((weak)) int dm_fps_hold60(void);   // hle_fpslock.c (weak: the gfx tests link no host): the Android launcher's Hold 60 fps (DM_FPS_HOLD60, live from the in-game panel)
void sparse_buffer_place(uint64_t a, uint64_t n, int record);
static inline void sparse_buffer_need(uint64_t a, uint64_t n) {
    sparse_buffer_place(a, n ? n : 1, 1);
}
int nvn_tex_mirror_b2t(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img);
int nvn_tex_mirror_t2t(const tex_t *s, unsigned sl, unsigned ss, const NVNcopyRegion *sr, const tex_t *d, unsigned dl, unsigned ds, const NVNcopyRegion *dr);
#pragma GCC visibility pop
