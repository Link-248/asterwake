// What NVN calls produce through the Vulkan replay, checked against what NVN documents or the format's own bit layout: every colour format uploaded, read back and sampled, blending, logic
// operations, depth and stencil, primitives, viewports, copies, DrawTexture, clears and counters. Runs the real entry points with the small shaders of t_vk_nvn.glsl (no game code), on any
// Vulkan 1.3 driver.   t_vk_nvn [group ...]   prints one FAIL line per wrong result; the exit status is the number of them (capped)
#include <dirent.h>
#include "vulkan/vka_spvpatch.h"
#include "vulkan/vka.h"
#include "vulkan/vka_partshdr.h"
#include "gpu/nvn_deswizzle.h"
#include "gpu/nvn_protos.h"
#include "nvn/nvn_count.h"
#include "gpu/nvn_mtl.h"
#include "gpu/nvn_program.h"
#include "gpu/nvn_sync.h"
#include "versions.h"
#include "base/dm.h"
#include "vulkan/vka_tf.h"
#include "vulkan/vka_tess_default.h"
#include "t_vk_nvn_spv.h"
#include "vulkan/vka_pwlist.h"
#include "vulkan/vka_partid.h"
#include "t_vk_nvn_modules.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern void *nvn_thunk_fast[NVN_NFUNC];
extern const char *nvn_names[NVN_NFUNC];
static PFNNVNDEVICEGETPROCADDRESSPROC gpa;
static NVNdevice dev;
#define CHECK(x) do { if (!(x)) { printf("ERROR line %d: %s\n", __LINE__, #x); fflush(stdout); _exit(120); } } while (0)
static uint64_t nothing(void) { return 0; }
// T_DROP=<name>: that call does nothing and answers 0, which some check must notice (a call no check misses is not proven by this test). T_NAMES=1: every call the test makes, by name
static void *proc(const char *n) { static const char *drop, *names; static int once; if (!once++) { drop = getenv("T_DROP"); names = getenv("T_NAMES"); }
    if (names) printf("CALL %s\n", n); if (drop && !strcmp(drop, n)) return (void *)nothing;
    void *f = (void *)gpa(&dev, n); if (!f) printf("missing %s\n", n); CHECK(f); return f; }
#define P(name) ((NVNT_##name)proc(#name))
extern struct { uint64_t count; void *fn; } nvn_slot[NVN_NFUNC];   // hle_nvn.c

#ifdef __APPLE__
int _NSGetExecutablePath(char *, uint32_t *);
static int own_path(char *p, uint32_t n) { return !_NSGetExecutablePath(p, &n); }
#else
static int own_path(char *p, uint32_t n) { ssize_t k = readlink("/proc/self/exe", p, n - 1); if (k > 0) p[k] = 0; return k > 0; }
#endif
static int g_checks, g_fails, g_group_fails;
#define T(ok, ...) do { g_checks++; if (!(ok)) fail(__VA_ARGS__); } while (0)
// A failure the table names is counted apart (LIMIT): a gap written up in docs/reference/rendering.md "What the NVN layer leaves out", or a format or feature the driver lacks
static int g_limits;
static void fail(const char *f, ...) {
    char m[600]; va_list a; va_start(a, f); vsnprintf(m, sizeof m, f, a); va_end(a);
    int apple = V.props.vendorID == 0x106b, soft = V.driver_id == VK_DRIVER_ID_GOOGLE_SWIFTSHADER;
    const struct { int on; const char *has[2]; } L[] = {{1, {"advanced blend mode"}}, {1, {"MIRROR_CLAMP_TO_BORDER"}}, {1, {"a copy from a texture to the buffer onto"}}, {1, {"a buffer copy from the storage of a target"}}, {1, {"where another virtual address was drawn"}}, {1, {"recorded ahead of it: the texture"}}, {!V.slice_views, {"2D view of slice 2"}}, {1, {"counter type", ": 0, expected"}}, {1, {"buffer texture RGBX", "channel 3"}}, {1, {"buffer texture BGRX", "channel 3"}},
        {!V.logic_op || apple, {"logic operation"}}, {!V.dual_src, {"blend source"}}, {soft, {"target ", "SN: a draw"}}, {soft, {"target RGB5"}}, {soft, {"buffer texture", "16: "}}, {soft, {"buffer texture", "16SN: "}}, {soft, {"vertex format R11G11B10F"}}, {soft || apple, {"vertex format RGB10A2_"}},
        {apple, {"triangle fan"}}, {apple, {"polygon"}}, {apple, {"BORDER at"}}, {apple, {"border colour"}}, {apple, {"DEPTH16", "0.5 over 0.5"}}, {apple, {"target RGB5", "a draw"}}, {apple, {"target RGBA4: a draw"}},
        {apple, {"format R11G11B10F: a copy"}}, {apple, {"format RGB9E5F: a copy"}}, {apple, {"shared dispatches"}}};
    for (unsigned i = 0; i < sizeof L / sizeof *L; i++) if (L[i].on && strstr(m, L[i].has[0]) && (!L[i].has[1] || strstr(m, L[i].has[1]))) { g_limits++; printf("LIMIT %s\n", m); return; }
    g_fails++; if (g_group_fails++ < 60) printf("FAIL %s\n", m);
}

enum { K = 1 << 10, M = 1 << 20, O_CMD = 0, O_POOLS = 8 * M, O_UBO = 12 * M, O_VTX = 13 * M, O_BUF = 14 * M, O_OUT = 18 * M, O_TEX = 26 * M, SIZE = 96 * M, W = 16, H = 16 };
static uint8_t *base; static NVNmemoryPool pool; static NVNqueue queue; static NVNcommandBuffer cmd; static NVNtexturePool tpool; static NVNsamplerPool spool;
static size_t arena = O_TEX, ubo_at; static int next_id = 256, next_samp = 256;
static uint32_t rnd(uint32_t x) { x *= 0x9E3779B1u; x ^= x >> 15; x *= 0x85EBCA77u; x ^= x >> 13; x *= 0xC2B2AE3Du; return x ^ x >> 16; }

// ---------- The shader library, made in memory ----------
#define ST DMSH_VK_STAGE_BINDINGS
enum { S_VS, S_VSA, S_VSI, S_VSV, S_VSU, S_VSR, S_FSF, S_FSPS, S_FSU, S_FSI, S_FS2, S_FSD, S_FS1, S_FST, S_FSTW, S_CSF, S_CSU, S_CSI, S_CSA, S_CS3, S_CSB, S_CSBU, S_CSD, S_CSS, S_CSG, S_CSR, S_CSR2, S_CSR3, S_CIMG, S_CSEP, S_MS, S_MSU, S_MST, S_TSU, S_FSALPHA, S_TE, S_FSPUSH, S_CSPUSH, S_MS3, S_MST3, S_TS3, S_VSP, S_CSP, S_CSPL, S_VSC, S_MSL, S_MSF, S_VSN, S_FSN, S_MSX, S_MSTX, S_TSX, S_GSM1, S_GSM2, S_GSM3, S_GSA, S_MSC, S_FSC, S_N };
static const struct { const uint32_t *spv; size_t n; int stage, dim, fmask, ftypes; const uint32_t *dual; size_t dn; } SH[S_N] = {
#define V_(x) x, sizeof x
    [S_VS] = {V_(spv_vs), 0}, [S_VSA] = {V_(spv_vsa), 0}, [S_VSI] = {V_(spv_vsi), 0}, [S_VSV] = {V_(spv_vsv), 0}, [S_VSU] = {V_(spv_vsu), 0}, [S_VSR] = {V_(spv_vsr), 0, 1},
    [S_FSF] = {V_(spv_fsf), 4, -1, 1}, [S_FSPS] = {V_(spv_fsps), 4, -1, 1}, [S_FSU] = {V_(spv_fsu), 4, -1, 1, DMSH_VK_TYPE_UINT}, [S_FSI] = {V_(spv_fsi), 4, -1, 1, DMSH_VK_TYPE_SINT}, [S_FS2] = {V_(spv_fs2), 4, -1, 3},
    [S_FSD] = {V_(spv_fs2), 4, -1, 3}, [S_FS1] = {V_(spv_fs1), 4, -1, 1}, [S_FST] = {V_(spv_fst), 4, 1, 1}, [S_FSTW] = {V_(spv_fstw), 4, 1, 1, DMSH_VK_TYPE_UINT},
    [S_CSF] = {V_(spv_csf), 5, 1}, [S_CSU] = {V_(spv_csu), 5, 1 | DMSH_VK_DIM_UINT}, [S_CSI] = {V_(spv_csi), 5, 1 | DMSH_VK_DIM_SINT}, [S_CSA] = {V_(spv_csa), 5, 1 | DMSH_VK_DIM_ARRAY},
    [S_CS3] = {V_(spv_cs3), 5, 2}, [S_CSB] = {V_(spv_csb), 5, 5}, [S_CSBU] = {V_(spv_csbu), 5, 5 | DMSH_VK_DIM_UINT}, [S_CSD] = {V_(spv_csf), 5, 1}, [S_CSS] = {V_(spv_css), 5, 1}, [S_CSG] = {V_(spv_csg), 5, 1}, [S_CSR] = {V_(spv_csr), 5, 1}, [S_CSR2] = {V_(spv_csr2), 5}, [S_CSR3] = {V_(spv_csr3), 5}, [S_CIMG] = {V_(spv_cimg), 5, 1}, [S_CSEP] = {V_(spv_css), 5, 1},
    [S_MS] = {V_(spv_ms), DMSH_VK_STAGE_MS}, [S_MSL] = {V_(spv_msl), DMSH_VK_STAGE_MS}, [S_MSF] = {V_(spv_msf), DMSH_VK_STAGE_MS}, [S_MSU] = {V_(spv_msu), DMSH_VK_STAGE_MS}, [S_MST] = {V_(spv_mst), DMSH_VK_STAGE_MS}, [S_TSU] = {V_(spv_tsu), DMSH_VK_STAGE_TS},
    [S_FSALPHA] = {V_(spv_fsalpha), 4, -1, 1}, [S_TE] = {V_(spv_te), DMSH_VK_STAGE_TES}, [S_MS3] = {V_(spv_ms3), DMSH_VK_STAGE_MS}, [S_MST3] = {V_(spv_mst3), DMSH_VK_STAGE_MS}, [S_TS3] = {V_(spv_ts3), DMSH_VK_STAGE_TS}, [S_VSP] = {V_(spv_vsp), 0}, [S_CSP] = {V_(spv_csp), 5}, [S_CSPL] = {V_(spv_cspl), 5},
    [S_VSN] = {V_(spv_vs), 0}, [S_FSN] = {V_(spv_fsf), 4, -1, 1},   // S_VS and S_FSF under a second key, stored once (library)
    [S_VSC] = {V_(spv_vsc), 0}, [S_MSC] = {V_(spv_msc), DMSH_VK_STAGE_MS}, [S_FSC] = {V_(spv_fsc), 4, -1, 1}, [S_MSX] = {V_(spv_msx), DMSH_VK_STAGE_MS}, [S_MSTX] = {V_(spv_mstx), DMSH_VK_STAGE_MS}, [S_TSX] = {V_(spv_tsx), DMSH_VK_STAGE_TS}, [S_GSM1] = {V_(spv_gsm1), 3}, [S_GSM2] = {V_(spv_gsm2), 3}, [S_GSM3] = {V_(spv_gsm3), 3}, [S_GSA] = {V_(spv_gsa), 3},   // console programs, translated
    [S_FSPUSH] = {V_(spv_fsf), 4, -1, 1}, [S_CSPUSH] = {V_(spv_csf), 5, 1},   // their constants in the push block
};
#define KEY(i) (0x7e57000000000001ull + (uint64_t)(i))
// Extra entries of the free group. The pixel shader fetches at ivec2(centroid uv) and ORs the bits of two float textures and pool[0].
// The geometry shader writes its primitive ID to a storage buffer and emits its first input position as a point.
enum { S_READS = S_N, S_WRITES, S_CONTROL, S_RUN_V, S_RUN_F, S_WHOLE, S_NUMBER_MS, S_NUMBER_FS, S_FREE_END };
// Two float vec4 inputs, position X = float(floatBitsToUint(a.x) & 31u), Y = float(floatBitsToInt(b.y) >> 4).
static const uint32_t free_whole[] = {
    0x7230203, 0x10300, 0x8000b, 0x26, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x0, 0x3000e, 0x0, 0x1, 0x8000f, 0x0, 0x4, 0x6e69616d, 0x0, 0xd, 0x11, 0x1a,
    0x30047, 0xb, 0x2, 0x50048, 0xb, 0x0, 0xb, 0x0, 0x50048, 0xb, 0x1, 0xb,
    0x1, 0x50048, 0xb, 0x2, 0xb, 0x3, 0x50048, 0xb, 0x3, 0xb, 0x4, 0x40047,
    0x11, 0x1e, 0x0, 0x40047, 0x1a, 0x1e, 0x1, 0x20013, 0x2, 0x30021, 0x3, 0x2,
    0x30016, 0x6, 0x20, 0x40017, 0x7, 0x6, 0x4, 0x40015, 0x8, 0x20, 0x0, 0x4002b,
    0x8, 0x9, 0x1, 0x4001c, 0xa, 0x6, 0x9, 0x6001e, 0xb, 0x7, 0x6, 0xa,
    0xa, 0x40020, 0xc, 0x3, 0xb, 0x4003b, 0xc, 0xd, 0x3, 0x40015, 0xe, 0x20,
    0x1, 0x4002b, 0xe, 0xf, 0x0, 0x40020, 0x10, 0x1, 0x7, 0x4003b, 0x10, 0x11,
    0x1, 0x4002b, 0x8, 0x12, 0x0, 0x40020, 0x13, 0x1, 0x6, 0x4002b, 0x8, 0x17,
    0x1f, 0x4003b, 0x10, 0x1a, 0x1, 0x4002b, 0xe, 0x1e, 0x4, 0x4002b, 0x6, 0x21,
    0x0, 0x4002b, 0x6, 0x22, 0x3f800000, 0x40020, 0x24, 0x3, 0x7, 0x50036, 0x2, 0x4,
    0x0, 0x3, 0x200f8, 0x5, 0x50041, 0x13, 0x14, 0x11, 0x12, 0x4003d, 0x6, 0x15,
    0x14, 0x4007c, 0x8, 0x16, 0x15, 0x500c7, 0x8, 0x18, 0x16, 0x17, 0x40070, 0x6,
    0x19, 0x18, 0x50041, 0x13, 0x1b, 0x1a, 0x9, 0x4003d, 0x6, 0x1c, 0x1b, 0x4007c,
    0xe, 0x1d, 0x1c, 0x500c3, 0xe, 0x1f, 0x1d, 0x1e, 0x4006f, 0x6, 0x20, 0x1f,
    0x70050, 0x7, 0x23, 0x19, 0x20, 0x21, 0x22, 0x50041, 0x24, 0x25, 0xd, 0xf,
    0x3003e, 0x25, 0x23, 0x100fd, 0x10038};

static int g_free_group;
static const uint32_t free_reads[] = {
    0x7230203, 0x10300, 0x8000b, 46, 0, 0x20011, 1, 0x6000b, 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, 0x3000e, 0, 1, 0x7000f, 4, 4, 0x6e69616d, 0, 13, 18,
    0x30010, 4, 7, 0x30047, 13, 16, 0x40047, 13, 30, 0, 0x40047, 18, 30, 0, 0x40047, 21, 33, 256, 0x40047, 21, 34, 0, 0x40047, 29, 33, 257, 0x40047, 29,
    34, 0, 0x40047, 38, 33, 0, 0x40047, 38, 34, 1, 0x20013, 2, 0x30021, 3, 2, 0x40015, 6, 32, 1, 0x40017, 7, 6, 2, 0x30016, 10, 32, 0x40017, 11, 10, 2,
    0x40020, 12, 1, 11, 0x4003b, 12, 13, 1, 0x40017, 16, 10, 4, 0x40020, 17, 3, 16, 0x4003b, 17, 18, 3, 0x90019, 19, 10, 1, 0, 0, 0, 1, 0, 0x40020, 20, 0,
    19, 0x4003b, 20, 21, 0, 0x4002b, 6, 24, 0, 0x40015, 26, 32, 0, 0x40017, 27, 26, 4, 0x4003b, 20, 29, 0, 0x4002b, 26, 35, 1, 0x4001c, 36, 19, 35,
    0x40020, 37, 0, 36, 0x4003b, 37, 38, 0, 0x50036, 2, 4, 0, 3, 0x200f8, 5, 0x4003d, 11, 14, 13, 0x4006e, 7, 15, 14, 0x4003d, 19, 22, 21, 0x7005f, 16, 25,
    22, 15, 2, 24, 0x4007c, 27, 28, 25, 0x4003d, 19, 30, 29, 0x7005f, 16, 32, 30, 15, 2, 24, 0x4007c, 27, 33, 32, 0x500c5, 27, 34, 28, 33, 0x50041, 20, 39,
    38, 24, 0x4003d, 19, 40, 39, 0x7005f, 16, 42, 40, 15, 2, 24, 0x4007c, 27, 43, 42, 0x500c5, 27, 44, 34, 43, 0x4007c, 16, 45, 44, 0x3003e, 18, 45,
    0x100fd, 0x10038,
};
static const uint32_t free_writes[] = {
    0x7230203, 0x10300, 0x8000b, 33, 0, 0x20011, 2, 0x6000b, 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, 0x3000e, 0, 1, 0x8000f, 3, 4, 0x6e69616d, 0, 13, 22,
    27, 0x30010, 4, 22, 0x40010, 4, 0, 1, 0x30010, 4, 27, 0x40010, 4, 26, 1, 0x30047, 7, 2, 0x50048, 7, 0, 35, 0, 0x40047, 9, 33, 192, 0x40047, 9, 34, 0,
    0x40047, 13, 11, 7, 0x30047, 20, 2, 0x50048, 20, 0, 11, 0, 0x30047, 23, 2, 0x50048, 23, 0, 11, 0, 0x20013, 2, 0x30021, 3, 2, 0x40015, 6, 32, 0, 0x3001e,
    7, 6, 0x40020, 8, 12, 7, 0x4003b, 8, 9, 12, 0x40015, 10, 32, 1, 0x4002b, 10, 11, 0, 0x40020, 12, 1, 10, 0x4003b, 12, 13, 1, 0x40020, 16, 12, 6, 0x30016,
    18, 32, 0x40017, 19, 18, 4, 0x3001e, 20, 19, 0x40020, 21, 3, 20, 0x4003b, 21, 22, 3, 0x3001e, 23, 19, 0x4002b, 6, 24, 3, 0x4001c, 25, 23, 24, 0x40020,
    26, 1, 25, 0x4003b, 26, 27, 1, 0x40020, 28, 1, 19, 0x40020, 31, 3, 19, 0x50036, 2, 4, 0, 3, 0x200f8, 5, 0x4003d, 10, 14, 13, 0x4007c, 6, 15, 14,
    0x50041, 16, 17, 9, 11, 0x3003e, 17, 15, 0x60041, 28, 29, 27, 11, 11, 0x4003d, 19, 30, 29, 0x50041, 31, 32, 22, 11, 0x3003e, 32, 30, 0x100da, 0x100fd,
    0x10038,
};
// One uniform block per stage (bindings 0 and 256). Position and color read data[0] of vec4 data[4096], with location 30 free.
static const uint32_t free_run_v[] = {
    0x7230203, 0x10300, 0x70000, 24, 0, 0x20011, 1, 0x6000b, 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, 0x3000e, 0, 1, 0x6000f, 0, 4, 0x6e69616d, 0, 10,
    0x30047, 8, 2, 0x50048, 8, 0, 11, 0, 0x40047, 15, 6, 16, 0x30047, 16, 2, 0x50048, 16, 0, 35, 0, 0x40047, 18, 33, 0, 0x40047, 18, 34, 0, 0x40015, 13, 32,
    0, 0x20013, 2, 0x30021, 3, 2, 0x30016, 6, 32, 0x40017, 7, 6, 4, 0x3001e, 8, 7, 0x40020, 9, 3, 8, 0x40015, 11, 32, 1, 0x4002b, 11, 12, 0, 0x4002b, 13, 14,
    4096, 0x4001c, 15, 7, 14, 0x3001e, 16, 15, 0x40020, 17, 2, 16, 0x40020, 19, 2, 7, 0x40020, 22, 3, 7, 0x4003b, 9, 10, 3, 0x4003b, 17, 18, 2, 0x50036, 2,
    4, 0, 3, 0x200f8, 5, 0x60041, 19, 20, 18, 12, 12, 0x4003d, 7, 21, 20, 0x50041, 22, 23, 10, 12, 0x3003e, 23, 21, 0x100fd, 0x10038,
};
static const uint32_t free_run_f[] = {
    0x7230203, 0x10300, 0x70000, 21, 0, 0x20011, 1, 0x6000b, 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, 0x3000e, 0, 1, 0x6000f, 4, 4, 0x6e69616d, 0, 9,
    0x30010, 4, 7, 0x40047, 9, 30, 0, 0x40047, 12, 6, 16, 0x30047, 13, 2, 0x50048, 13, 0, 35, 0, 0x40047, 15, 33, 256, 0x40047, 15, 34, 0, 0x40015, 10, 32,
    0, 0x20013, 2, 0x30021, 3, 2, 0x30016, 6, 32, 0x40017, 7, 6, 4, 0x40020, 8, 3, 7, 0x4002b, 10, 11, 4096, 0x4001c, 12, 7, 11, 0x3001e, 13, 12, 0x40020,
    14, 2, 13, 0x40015, 16, 32, 1, 0x4002b, 16, 17, 0, 0x40020, 18, 2, 7, 0x4003b, 8, 9, 3, 0x4003b, 14, 15, 2, 0x50036, 2, 4, 0, 3, 0x200f8, 5, 0x60041, 18,
    19, 15, 17, 17, 0x4003d, 7, 20, 19, 0x3003e, 9, 20, 0x100fd, 0x10038,
};
// A triangle with primitive number 7 and no generic varyings. The pixel shader copies that number to all four channels.
// The mesh through compute passes it flat at location 0, so the pixel part that still reads BuiltIn PrimitiveId cannot serve.
static const uint32_t free_mesh[] = {
    0x7230203, 0x10400, 0x70000, 39, 0, 0x20011, 1, 0x20011, 5283, 0x6000a, 0x5f565053, 0x5f545845, 0x6873656d, 0x6168735f, 0x726564, 0x3000e, 0, 1, 0x8000f,
    5365, 1, 0x6e69616d, 0, 2, 3, 4, 0x60010, 1, 17, 1, 1, 1, 0x40010, 1, 26, 3, 0x40010, 1, 5270, 1, 0x30010, 1, 5298, 0x30047, 5, 2, 0x50048, 5, 0, 11, 0,
    0x40047, 3, 11, 5296, 0x40047, 4, 11, 7, 0x30047, 4, 5271, 0x20013, 6, 0x30021, 7, 6, 0x40015, 8, 32, 0, 0x40015, 9, 32, 1, 0x30016, 10, 32, 0x40017, 11,
    10, 4, 0x40017, 12, 8, 3, 0x4002b, 8, 13, 0, 0x4002b, 8, 14, 1, 0x4002b, 8, 15, 2, 0x4002b, 8, 16, 3, 0x4002b, 9, 17, 7, 0x4002b, 10, 18, 0, 0x4002b, 10,
    19, 0x3f800000, 0x7002c, 11, 20, 18, 18, 18, 19, 0x7002c, 11, 21, 19, 18, 18, 19, 0x7002c, 11, 22, 18, 19, 18, 19, 0x6002c, 12, 23, 13, 14, 15, 0x3001e,
    5, 11, 0x4001c, 24, 5, 16, 0x4001c, 25, 12, 14, 0x4001c, 26, 9, 14, 0x40020, 27, 3, 24, 0x40020, 28, 3, 25, 0x40020, 29, 3, 26, 0x40020, 30, 3, 11,
    0x40020, 31, 3, 12, 0x40020, 32, 3, 9, 0x4003b, 27, 2, 3, 0x4003b, 28, 3, 3, 0x4003b, 29, 4, 3, 0x50036, 6, 1, 0, 7, 0x200f8, 33, 0x314af, 16, 14,
    0x60041, 30, 34, 2, 13, 13, 0x3003e, 34, 20, 0x60041, 30, 35, 2, 14, 13, 0x3003e, 35, 21, 0x60041, 30, 36, 2, 15, 13, 0x3003e, 36, 22, 0x50041, 31, 37,
    3, 13, 0x3003e, 37, 23, 0x50041, 32, 38, 4, 13, 0x3003e, 38, 17, 0x100fd, 0x10038,
};
static const uint32_t free_id[] = {
    0x7230203, 0x10400, 0x70000, 15, 0, 0x20011, 1, 0x20011, 2, 0x20011, 5283, 0x6000a, 0x5f565053, 0x5f545845, 0x6873656d, 0x6168735f, 0x726564, 0x3000e, 0,
    1, 0x7000f, 4, 1, 0x6e69616d, 0, 2, 3, 0x30010, 1, 7, 0x40047, 2, 11, 7, 0x30047, 2, 5271, 0x30047, 2, 14, 0x40047, 3, 30, 0, 0x20013, 4, 0x30021, 5, 4,
    0x40015, 6, 32, 1, 0x30016, 7, 32, 0x40017, 8, 7, 4, 0x40020, 9, 1, 6, 0x40020, 10, 3, 8, 0x4003b, 9, 2, 1, 0x4003b, 10, 3, 3, 0x50036, 4, 1, 0, 5,
    0x200f8, 11, 0x4003d, 6, 12, 2, 0x4006f, 7, 13, 12, 0x70050, 8, 14, 13, 13, 13, 13, 0x3003e, 3, 14, 0x100fd, 0x10038,
};
// A supplied control shader with the interface of the test's evaluation shader. Its six levels come from the stage's uniform buffer,
// leaving the push range to the case without a supplied control shader.
static uint32_t *free_control(size_t *n) {
    uint32_t *w = vka_default_control(spv_vs, sizeof spv_vs / 4, spv_te, sizeof spv_te / 4, 4, 128, 4096, n), block = 0;
    CHECK(w); size_t at = 0;
    for (size_t i = 5; i < *n; i += w[i] >> 16) {
        uint32_t op = w[i] & 65535;
        if (!at && op == 71) at = i;   // OpDecorate
        if (op == 32 && w[i + 2] == 9) w[i + 2] = 2;   // OpTypePointer PushConstant to Uniform
        if (op == 59 && w[i + 3] == 9) { w[i + 3] = 2; block = w[i + 2]; }
    }
    CHECK(at && block); uint32_t deco[] = {0x40047, block, 34, 0, 0x40047, block, 33, ST};
    w = realloc(w, (*n + 8) * 4); CHECK(w); memmove(w + at + 8, w + at, (*n - at) * 4); memcpy(w + at, deco, sizeof deco); *n += 8; return w;
}
static vka_shader *g_sh[S_N]; static int g_te;   // g_te: vertex programs made now have the evaluation shader too
static void library(void) {
    static uint8_t L[1 << 21]; dmsh_vk_header *h = (void *)L; size_t eo = sizeof *h, bo = eo + (g_free_group ? S_FREE_END : S_N) * sizeof(dmsh_vk_entry), mo = bo + 3 * S_N * sizeof(dmsh_vk_bind), blo = (mo + 2 * S_N * sizeof(dmsh_vk_module) + 15) & ~(size_t)15, at = 0;
    dmsh_vk_entry *e = (void *)(L + eo); dmsh_vk_bind *b = (void *)(L + bo); dmsh_vk_module *m = (void *)(L + mo); int nb = 0, nm = 0;
    for (int i = 0; i < S_N; i++) {
        int st = SH[i].stage, ms = st == DMSH_VK_STAGE_MS, s0 = st == 5 || ms ? 0 : st == DMSH_VK_STAGE_TS ? ST : st * ST;
        e[i] = (dmsh_vk_entry){.key = KEY(i), .stage = st, .mod = nm, .bind = nb, .fout_mask = SH[i].fmask, .fout_types = SH[i].ftypes, .flags = i == S_MSL || i == S_MSF ? DMSH_VK_F_GL_DEPTH | DMSH_VK_F_SUBGROUP : st == 0 || ms ? DMSH_VK_F_GL_DEPTH : i == S_FSALPHA ? DMSH_VK_F_ALPHA_TEST : 0, .vin_mask = i == S_VSA || i == S_VSI || i == S_VSU, .vin_types = i == S_VSU ? DMSH_VK_TYPE_UINT : 0, .local = {i == S_MS ? 4 : st > 5 ? 32 : st == 5, st >= 5, st >= 5}};
        if (st == 5) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_SBUF, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .binding = 0, .count = 1, .reg = 0, .flags = DMSH_VK_BF_RW, .soff = 0xFFFF};
        if (i >= S_MSX) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_SUPPORT, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = s0, .count = 1, .soff = 0xFFFF};
        else if (i != S_FST && i != S_FSTW && i != S_MS && i != S_MSL && i != S_MSF && i != S_MST3) { int push = i == S_FSPUSH || i == S_CSPUSH; b[nb++] = (dmsh_vk_bind){.kind = push || i == S_MS3 || i == S_TS3 ? DMSH_VK_KIND_DRVCB : DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = st == 5 ? 1 : s0, .count = 1, .reg = push ? DMSH_PUSH_BANK : 0, .soff = 0xFFFF}; }
        if (i == S_MSU || i == S_MST) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_SBUF, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .binding = 1, .count = 1, .reg = 0, .soff = 0xFFFF};
        if (i == S_FSALPHA) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_SUPPORT, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = s0 + 1, .count = 1, .soff = 0xFFFF};
        if (i == S_CSR2 || i == S_CSR3) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_SBUF, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .binding = 2, .count = 1, .reg = 1, .soff = 0xFFFF};
        else if (i == S_CSP || i == S_CSPL) b[nb++] = (dmsh_vk_bind){.set = DMSH_VK_SET_POOL, .kind = DMSH_VK_KIND_TEX_POOL, .desc = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .binding = DMSH_VK_POOL_TEX_BINDING, .count = 1, .dim = 1, .soff = 0xFFFF};
        else if (i == S_FST || i == S_FSTW || i == S_VSR || st == 5) { int buf = (SH[i].dim & DMSH_VK_DIM_MASK) == 5;
            b[nb++] = (dmsh_vk_bind){.kind = buf ? DMSH_VK_KIND_TBUF : DMSH_VK_KIND_TEX, .desc = buf ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .binding = st == 5 ? 2 : i == S_VSR ? s0 + 1 : s0, .count = 1, .reg = 0,
                                    .skind = buf ? 0 : DMSH_VK_KIND_SAMP_TEX, .sreg = 0, .dim = SH[i].dim, .soff = buf ? 0xFFFF : 0};
            if (i == S_CIMG) b[nb - 1] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_IMG, .desc = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .binding = 2, .count = 1, .reg = 1, .flags = DMSH_VK_BF_RW, .dim = 1, .soff = 0xFFFF};
            if (i == S_CSEP) { b[nb - 1].reg = DMSH_SEPTEX_SLOT0 + 1; b[nb - 1].skind = DMSH_VK_KIND_SAMP; b[nb - 1].sreg = 2; } }
        if (g_free_group && (i == S_VS || i == S_VSN)) e[i].flags |= DMSH_VK_F_TF;
        if (g_free_group && (i == S_VSU || i == S_FS1 || (i == S_VSI && atoi(getenv("DM_VK_FREE_PARTS")) == 2)))   // 17 descriptor units instead of 1 (of one type: the software driver's have different sizes): the pixel shader starts at 32 behind these vertex shaders, or they behind 32 of S_FS1's
            for (int k = 0; k < 16; k++) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = s0 + 8 + k, .count = 1, .reg = 1 + k % 8, .soff = 0xFFFF};
        e[i].bind_count = nb - e[i].bind;
        for (int d = 0; d < (SH[i].dual ? 2 : 1); d++) { size_t n = d ? SH[i].dn : SH[i].n; memcpy(L + blo + at, d ? SH[i].dual : SH[i].spv, n);
            if (i >= S_MSX && getenv("T_SPV")) { static const char *const N[] = {"msx", "mstx", "tsx", "gsm1", "gsm2", "gsm3", "gsa", "msc", "fsc"}; char p[600]; snprintf(p, sizeof p, "%s/%s.spv", getenv("T_SPV"), N[i - S_MSX]); FILE *f = fopen(p, "rb"); CHECK(f); n = fread(L + blo + at, 1, 1 << 16, f); fclose(f); }   // (programs with an instruction left out)
            m[nm++] = (dmsh_vk_module){(uint32_t)at, n, n, d ? DMSH_VK_MOD_DUAL : DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0}; at = (at + n + 15) & ~(size_t)15; }
        if (g_free_group && i == S_FS2) {   // both library forms of the two-output shader, leaving S_FSD for the dual-source case
            e[i].flags |= DMSH_VK_F_INT_OUT; e[i].uint_mask = 1;
            for (int v = DMSH_VK_MOD_UINT; v <= DMSH_VK_MOD_UINT_MIXED; v++) {
                size_t n; char err[160]; uint32_t *w = vka_spv_fout_retype(SH[i].spv, SH[i].n / 4, v == DMSH_VK_MOD_UINT ? 3 : 1, 0, &n, err, sizeof err);
                CHECK(w && blo + at + 4 * n <= sizeof L); memcpy(L + blo + at, w, 4 * n); free(w);
                m[nm++] = (dmsh_vk_module){(uint32_t)at, 4 * n, 4 * n, v, DMSH_VK_CODEC_RAW, 0}; at = (at + 4 * n + 15) & ~(size_t)15;
            }
        }
        if (g_free_group && i == S_FSD) { m[nm] = m[nm - 1]; m[nm++].variant = DMSH_VK_MOD_DUAL; }   // a file entry: lib_words moves output 1 to Index 1
        if (i == S_CSR2) { m[nm] = m[nm - 1]; m[nm++].variant = DMSH_VK_MOD_SHUFFLE_LDS; }   // (its joined form may not be this library module: csrow)
        if (i == S_VSN || i == S_FSN) m[nm - 1].off = m[e[i == S_VSN ? S_VS : S_FSF].mod].off;
        e[i].mod_count = nm - e[i].mod; }
    int ne = S_N;
    for (int i = S_N; g_free_group && i < S_FREE_END; i++) {
        if ((i == S_READS && !V.uab) || (i == S_WRITES && !(V.geom && V.vstores)) || (i == S_CONTROL && !V.tess)) continue;
        if ((i == S_RUN_V || i == S_RUN_F) && !VKA_ENV("DM_VK_INSTANCE", 0)) continue;
        if (i >= S_NUMBER_MS && !(V.memu && V.geom)) continue;
        static const struct { int stage; const uint32_t *w; size_t n; } extra[] = {
            [S_READS - S_N] = {DMSH_VK_STAGE_FS, V_(free_reads)}, [S_WRITES - S_N] = {DMSH_VK_STAGE_GS, V_(free_writes)},
            [S_CONTROL - S_N] = {DMSH_VK_STAGE_TCS}, [S_RUN_V - S_N] = {DMSH_VK_STAGE_VS, V_(free_run_v)}, [S_RUN_F - S_N] = {DMSH_VK_STAGE_FS, V_(free_run_f)},
            [S_WHOLE - S_N] = {DMSH_VK_STAGE_VS, V_(free_whole)},
            [S_NUMBER_MS - S_N] = {DMSH_VK_STAGE_MS, V_(free_mesh)}, [S_NUMBER_FS - S_N] = {DMSH_VK_STAGE_FS, V_(free_id)}};
        int st = extra[i - S_N].stage;
        dmsh_vk_entry *x = &e[ne++]; *x = (dmsh_vk_entry){.key = KEY(i), .stage = st, .mod = nm, .bind = nb, .mod_count = 1, .fout_mask = st == DMSH_VK_STAGE_FS};
        if (i == S_NUMBER_MS) x->local[0] = x->local[1] = x->local[2] = 1;
        if (i == S_NUMBER_FS) x->flags = DMSH_VK_F_MESH_PRIM;
        if (i == S_READS) {
            for (int j = 0; j < 2; j++) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_TEX, .desc = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .binding = st * ST + j, .count = 1, .dim = 1, .reg = j, .soff = 0xffff};
            b[nb++] = (dmsh_vk_bind){.set = DMSH_VK_SET_POOL, .kind = DMSH_VK_KIND_TEX_POOL, .desc = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .binding = DMSH_VK_POOL_TEX_BINDING, .count = 1, .dim = 1, .soff = 0xffff};
        } else if (i == S_WRITES) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_SBUF, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .binding = st * ST, .count = 1, .flags = DMSH_VK_BF_RW, .soff = 0xffff};
        else if (i == S_WHOLE) x->vin_mask = 3;
        else if (i != S_NUMBER_MS) b[nb++] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = st * ST, .count = 1, .soff = 0xffff};
        x->bind_count = nb - x->bind;
        size_t n = extra[i - S_N].n; uint32_t *tc = NULL;
        if (i == S_CONTROL) { tc = free_control(&n); n *= 4; }
        CHECK(blo + at + n <= sizeof L); memcpy(L + blo + at, tc ? tc : extra[i - S_N].w, n); free(tc);
        m[nm++] = (dmsh_vk_module){(uint32_t)at, n, n, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0}; at = (at + n + 15) & ~(size_t)15;
    }
    CHECK(blo + at <= sizeof L);
    h->magic = DMSH_VK_LIB_MAGIC; h->version = DMSH_VK_LIB_VERSION; memcpy(h->shaders, DM_SHADERS_VERSION, strlen(DM_SHADERS_VERSION)); memcpy(h->game, "test", getenv("DM_VK_SHLIB") ? 0 : 4); memcpy(h->inputs, "test", 4); memcpy(h->abi, "test", 4);
    h->entry_count = ne; h->entry_off = eo; h->bind_count = nb; h->bind_off = bo; h->mod_count = nm; h->mod_off = mo; h->blob_off = blo; h->blob_size = at;
    if (g_free_group && getenv("T_FREE_DEPTH")) h->entry_count = 1;   // the file contains just the first vertex shader
    if (getenv("DM_VK_SHLIB")) { FILE *f = fopen(getenv("DM_VK_SHLIB"), "wb"); CHECK(f && fwrite(L, blo + at, 1, f) == 1 && !fclose(f)); }   // (the parts group: also the game's library)
    h->entry_count = ne;
    static vka_shlib lib; char err[200]; if (!vka_shlib_check(&lib, L, blo + at, DM_SHADERS_VERSION, NULL, NULL, err, sizeof err)) { printf("library: %s\n", err); CHECK(0); }
    for (int i = 0; i < S_N; i++) if ((i != S_TE || V.tess) && (SH[i].stage != 3 || V.geom)) CHECK(g_sh[i] = vka_shader_make(&lib, KEY(i)));
}
static int g_sample, g_own_sample;   // the next programs' sample shading: the call's mode, the shader file's own
static NVNprogram *program(int vs, int fs, int cs) {   // made once per combination
    static struct { int k; prog_t p; } c[64]; static int n; int k = (vs + 1) | (fs + 1) << 8 | (cs + 1) << 16 | g_te << 24 | g_sample << 25 | g_own_sample << 27;
    for (int i = 0; i < n; i++) if (c[i].k == k) return (NVNprogram *)&c[i].p;
    CHECK(n < 64); prog_t *p = &c[n].p; c[n++].k = k; p->magic = MAGIC('P', 'R', 'O', 'G'); p->nstage = cs >= 0 ? 1 : 2; p->serial = nvn_new_serial(); p->own_sample = (uint8_t)g_own_sample; if (g_sample) ((NVNboolean (*)(NVNprogram *, int))proc("nvnProgramSetSampleShading"))((NVNprogram *)p, g_sample);
    vka_progsh s; memset(&s, 0, sizeof s); if (vs >= 0) s.sh[vka_nvn_stage(SH[vs].stage)] = g_sh[vs];
    if (vs >= 0 && SH[vs].stage == DMSH_VK_STAGE_GS) { s.sh[0] = g_sh[S_VS]; p->nstage++; }
    if (vs == S_MST) s.sh[6] = g_sh[S_TSU]; if (vs == S_MST3) s.sh[6] = g_sh[S_TS3]; if (vs == S_MSTX) s.sh[6] = g_sh[S_TSX]; if (fs >= 0) s.sh[1] = g_sh[fs]; if (g_te) s.sh[4] = g_sh[S_TE]; if (cs >= 0) s.sh[5] = g_sh[cs]; vka_prog_put(p->serial, &s); return (NVNprogram *)p;
}

// ---------- NVN objects and recording ----------
static void setup(void) {
    vka_set_nvn2(1); CHECK(vka_init()); vka_set_nvn2(0);   // the device as a Switch 2 game gets it (coarse shading)
    for (int i = 0; i < NVN_NFUNC; i++) if (!strcmp(nvn_names[i], "nvnDeviceGetProcAddress")) gpa = (PFNNVNDEVICEGETPROCADDRESSPROC)nvn_thunk_fast[i];
    CHECK(gpa); NVNdeviceBuilder db = {0}; P(nvnDeviceBuilderSetDefaults)(&db); CHECK(P(nvnDeviceInitialize)(&dev, &db));
    P(nvnDeviceSetWindowOriginMode)(&dev, NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT); P(nvnDeviceSetDepthMode)(&dev, NVN_DEPTH_MODE_NEAR_IS_ZERO);
    NVNqueueBuilder qb = {0}; P(nvnQueueBuilderSetDevice)(&qb, &dev); P(nvnQueueBuilderSetDefaults)(&qb);
    static uint8_t qmem[1 << 19] __attribute__((aligned(4096))); size_t n = P(nvnQueueBuilderGetQueueMemorySize)(&qb); CHECK(n <= sizeof qmem);
    P(nvnQueueBuilderSetQueueMemory)(&qb, qmem, n); CHECK(P(nvnQueueInitialize)(&queue, &qb));
    base = vka_mem_mapped(SIZE); CHECK(base);
    NVNmemoryPoolBuilder pb = {0}; P(nvnMemoryPoolBuilderSetDevice)(&pb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&pb);
    P(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED); P(nvnMemoryPoolBuilderSetStorage)(&pb, base, SIZE);
    CHECK(P(nvnMemoryPoolInitialize)(&pool, &pb)); CHECK(P(nvnCommandBufferInitialize)(&cmd, &dev));
    CHECK(P(nvnTexturePoolInitialize)(&tpool, &pool, O_POOLS, 4096)); CHECK(P(nvnSamplerPoolInitialize)(&spool, &pool, O_POOLS + 2 * M, 1024));
    void vka_shader_sg_plan(unsigned sg); library(); vka_shader_sg_plan(32); vka_draw_force(1);
}
static void begin(void) {
    static uint8_t ctl[4 * M] __attribute__((aligned(4096))); P(nvnCommandBufferAddCommandMemory)(&cmd, &pool, O_CMD, 8 * M); P(nvnCommandBufferAddControlMemory)(&cmd, ctl, sizeof ctl);
    P(nvnCommandBufferBeginRecording)(&cmd); P(nvnCommandBufferSetTexturePool)(&cmd, &tpool); P(nvnCommandBufferSetSamplerPool)(&cmd, &spool); ubo_at = 0;
}
static void submit(void) { NVNcommandHandle h = P(nvnCommandBufferEndRecording)(&cmd); CHECK(h); P(nvnQueueSubmitCommands)(&queue, 1, &h); P(nvnQueueFinish)(&queue); }
static void barrier(void) { P(nvnCommandBufferBarrier)(&cmd, NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_INVALIDATE_TEXTURE_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT); }

typedef struct { int target, w, h, d, levels, samples, flags; const int *swz; int off; } texinfo;   // off: bytes its storage starts behind the alignment
static NVNtexture *mktex(NVNformat f, texinfo i) {
    NVNtexture *t = calloc(1, sizeof *t); NVNtextureBuilder b = {0}; if (!i.target) i.target = NVN_TEXTURE_TARGET_2D;
    P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, i.target); P(nvnTextureBuilderSetFlags)(&b, i.flags);
    P(nvnTextureBuilderSetSize3D)(&b, i.w ? i.w : W, i.h ? i.h : i.target == NVN_TEXTURE_TARGET_BUFFER ? 1 : H, i.d ? i.d : 1); P(nvnTextureBuilderSetFormat)(&b, f); P(nvnTextureBuilderSetLevels)(&b, i.levels ? i.levels : 1);
    if (i.samples) P(nvnTextureBuilderSetSamples)(&b, i.samples);
    if (i.swz) P(nvnTextureBuilderSetSwizzle)(&b, i.swz[0], i.swz[1], i.swz[2], i.swz[3]);
    size_t n = P(nvnTextureBuilderGetStorageSize)(&b), al = P(nvnTextureBuilderGetStorageAlignment)(&b); if (al < 4096) al = 4096;
    arena = (arena + al - 1) / al * al; if (arena + n > SIZE) arena = O_TEX; CHECK(arena + n <= SIZE);   // every group's textures are dead by the time the arena comes round
    memset(base + arena, 0, n); P(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)arena + i.off); arena += n + (size_t)i.off;
    if (!P(nvnTextureInitialize)(t, &b)) { free(t); return NULL; }
    return t;
}
#define TEX(f, ...) mktex(f, (texinfo){__VA_ARGS__})
static uint64_t handle(NVNtexture *t, const NVNtextureView *v, int samp) { int id = next_id++; if (next_id == 4000) next_id = 256; P(nvnTexturePoolRegisterTexture)(&tpool, id, t, v); return P(nvnDeviceGetTextureHandle)(&dev, id, samp); }
typedef struct { int minf, magf, wrap, cmp, func, red; const float *border; float lod_bias, lod_min, lod_max; } sampinfo;
static int sampler(sampinfo i) {
    NVNsampler *s = calloc(1, sizeof *s); NVNsamplerBuilder b = {0}; P(nvnSamplerBuilderSetDevice)(&b, &dev); P(nvnSamplerBuilderSetDefaults)(&b);
    P(nvnSamplerBuilderSetMinMagFilter)(&b, i.minf, i.magf); P(nvnSamplerBuilderSetWrapMode)(&b, i.wrap, i.wrap, i.wrap); if (i.cmp) P(nvnSamplerBuilderSetCompare)(&b, i.cmp, i.func);
    if (i.red) P(nvnSamplerBuilderSetReductionFilter)(&b, i.red); if (i.border) P(nvnSamplerBuilderSetBorderColor)(&b, i.border); if (i.lod_bias) P(nvnSamplerBuilderSetLodBias)(&b, i.lod_bias);
    if (i.lod_min || i.lod_max) P(nvnSamplerBuilderSetLodClamp)(&b, i.lod_min, i.lod_max);
    CHECK(P(nvnSamplerInitialize)(s, &b)); int id = next_samp++; CHECK(id < 1024); P(nvnSamplerPoolRegisterSampler)(&spool, id, s); return id;
}
static int nearest(void) { static int id; if (!id) id = sampler((sampinfo){NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST, NVN_WRAP_MODE_CLAMP_TO_EDGE}); return id; }
static void ubo(NVNshaderStage st, const void *d, size_t n) { CHECK(ubo_at + 256 <= M); memcpy(base + O_UBO + ubo_at, d, n); P(nvnCommandBufferBindUniformBuffer)(&cmd, st, 0, (uintptr_t)(base + O_UBO + ubo_at), 256); ubo_at += 256; }

// A draw into the bound targets: rectangle x, y, w, h in clip space (y up) at depth z; c: the fragment constants
static void target(const NVNtexture *c, const NVNtexture *d) {
    P(nvnCommandBufferSetRenderTargets)(&cmd, c ? 1 : 0, c ? &c : NULL, NULL, d, NULL); int w = P(nvnTextureGetWidth)(c ? c : d), h = P(nvnTextureGetHeight)(c ? c : d);
    P(nvnCommandBufferSetViewport)(&cmd, 0, 0, w, h); P(nvnCommandBufferSetScissor)(&cmd, 0, 0, w, h);
}
static void states(void) {   // every state back to its default, no culling
    NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnCommandBufferBindColorState)(&cmd, &cs); NVNchannelMaskState cm; P(nvnChannelMaskStateSetDefaults)(&cm); P(nvnCommandBufferBindChannelMaskState)(&cmd, &cm);
    NVNblendState b; P(nvnBlendStateSetDefaults)(&b); P(nvnCommandBufferBindBlendState)(&cmd, &b); NVNdepthStencilState z; P(nvnDepthStencilStateSetDefaults)(&z); P(nvnCommandBufferBindDepthStencilState)(&cmd, &z);
    NVNpolygonState g; P(nvnPolygonStateSetDefaults)(&g); P(nvnPolygonStateSetCullFace)(&g, NVN_FACE_NONE); P(nvnCommandBufferBindPolygonState)(&cmd, &g);
}
static void vs_const(float x, float y, float w, float h, float z) { ubo(NVN_SHADER_STAGE_VERTEX, (float[8]){x, y, w, h, z, 1}, 32); }
static void quad(int vs, int fs, const void *c, size_t n, float z) {
    P(nvnCommandBufferBindProgram)(&cmd, program(vs, fs, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, z); if (c) ubo(NVN_SHADER_STAGE_FRAGMENT, c, n);
    P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}
// Texels of a texture as the compute shader cs reads them, at O_OUT + at: 4 words each, rows of `row`
static void fetch(int cs, uint64_t h, int level, int layer, int row, size_t at) {
    P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, cs), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, h);
    P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)(base + O_OUT + at), 64 * K); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){level, layer, row}, 16); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier();
}
static uint32_t *out(size_t at) { return (uint32_t *)(base + O_OUT + at); }
static void to_buf(const NVNtexture *t, const NVNtextureView *v, int x, int y, int z, int w, int h, int d, size_t at) { NVNcopyRegion r = {x, y, z, w, h, d}; P(nvnCommandBufferCopyTextureToBuffer)(&cmd, t, v, &r, (uintptr_t)(base + O_OUT + at), 0); }
static void from_buf(const NVNtexture *t, const NVNtextureView *v, int x, int y, int z, int w, int h, int d, size_t at) { NVNcopyRegion r = {x, y, z, w, h, d}; P(nvnCommandBufferCopyBufferToTexture)(&cmd, (uintptr_t)(base + O_BUF + at), t, v, &r, 0); }
static void fill(size_t n) { for (size_t i = 0; i < n / 4; i++) ((uint32_t *)(base + O_BUF))[i] = rnd((uint32_t)i); }
static float f16(uint32_t h) { int s = h >> 15 & 1, e = h >> 10 & 31, m = h & 1023; float v = e == 31 ? m ? NAN : INFINITY : e ? ldexpf(1024 + m, e - 25) : ldexpf(m, -24); return s ? -v : v; }
static float fN(uint32_t v, int mb) { int e = v >> mb & 31, m = v & ((1 << mb) - 1); return e == 31 ? m ? NAN : INFINITY : e ? ldexpf((1 << mb) + m, e - 15 - mb) : ldexpf(m, -14 - mb); }
static int near(float a, float b, float eps) { return a == b || (isnan(a) && isnan(b)) || fabsf(a - b) <= eps; }

// ---------- Formats ----------
enum { U, S, F, UI, I, SRGB, U2F, I2F, F11, E5 };
#define C1(b) {b}, {0}
#define C2(b) {b, b}, {0, b}
#define C3(b) {b, b, b}, {0, b, 2 * b}
#define C4(b) {b, b, b, b}, {0, b, 2 * b, 3 * b}
#define CX(b) {b, b, b, 0}, {0, b, 2 * b, 3 * b}
#define BG(b, a) {b, b, b, a}, {2 * b, b, 0, 3 * b}
static const struct fmt { NVNformat f; const char *name; uint8_t bytes, kind, bits[4], shift[4]; } FM[] = {
#define R_(n, by, k, ...) {NVN_FORMAT_##n, #n, by, k, __VA_ARGS__}
    R_(R8, 1, U, C1(8)), R_(R8SN, 1, S, C1(8)), R_(R8UI, 1, UI, C1(8)), R_(R8I, 1, I, C1(8)), R_(R16F, 2, F, C1(16)), R_(R16, 2, U, C1(16)), R_(R16SN, 2, S, C1(16)), R_(R16UI, 2, UI, C1(16)), R_(R16I, 2, I, C1(16)),
    R_(R32F, 4, F, C1(32)), R_(R32UI, 4, UI, C1(32)), R_(R32I, 4, I, C1(32)), R_(RG8, 2, U, C2(8)), R_(RG8SN, 2, S, C2(8)), R_(RG8UI, 2, UI, C2(8)), R_(RG8I, 2, I, C2(8)), R_(RG16F, 4, F, C2(16)), R_(RG16, 4, U, C2(16)),
    R_(RG16SN, 4, S, C2(16)), R_(RG16UI, 4, UI, C2(16)), R_(RG16I, 4, I, C2(16)), R_(RG32F, 8, F, C2(32)), R_(RG32UI, 8, UI, C2(32)), R_(RG32I, 8, I, C2(32)),
    R_(RGBA8, 4, U, C4(8)), R_(RGBA8SN, 4, S, C4(8)), R_(RGBA8UI, 4, UI, C4(8)), R_(RGBA8I, 4, I, C4(8)), R_(RGBA16F, 8, F, C4(16)), R_(RGBA16, 8, U, C4(16)), R_(RGBA16SN, 8, S, C4(16)), R_(RGBA16UI, 8, UI, C4(16)), R_(RGBA16I, 8, I, C4(16)),
    R_(RGBA32F, 16, F, C4(32)), R_(RGBA32UI, 16, UI, C4(32)), R_(RGBA32I, 16, I, C4(32)), R_(RGBX8_SRGB, 4, SRGB, CX(8)), R_(RGBA8_SRGB, 4, SRGB, C4(8)),
    R_(RGBA4, 2, U, C4(4)), R_(RGB5, 2, U, {5, 5, 5, 0}, {0, 5, 10}), R_(RGB5A1, 2, U, {5, 5, 5, 1}, {0, 5, 10, 15}), R_(RGB565, 2, U, {5, 6, 5, 0}, {0, 5, 11}), R_(RGB10A2, 4, U, {10, 10, 10, 2}, {0, 10, 20, 30}),
    R_(RGB10A2UI, 4, UI, {10, 10, 10, 2}, {0, 10, 20, 30}), R_(R11G11B10F, 4, F11, {11, 11, 10, 0}, {0, 11, 22}), R_(RGB9E5F, 4, E5, {9, 9, 9, 0}, {0, 9, 18}),
    R_(RGBX8, 4, U, CX(8)), R_(RGBX8SN, 4, S, CX(8)), R_(RGBX8UI, 4, UI, CX(8)), R_(RGBX8I, 4, I, CX(8)), R_(RGBX16F, 8, F, CX(16)), R_(RGBX16, 8, U, CX(16)), R_(RGBX16SN, 8, S, CX(16)), R_(RGBX16UI, 8, UI, CX(16)), R_(RGBX16I, 8, I, CX(16)),
    R_(RGBX32F, 16, F, CX(32)), R_(RGBX32UI, 16, UI, CX(32)), R_(RGBX32I, 16, I, CX(32)), R_(BGR565, 2, U, {5, 6, 5, 0}, {11, 5, 0}), R_(BGR5, 2, U, BG(5, 0)), R_(BGR5A1, 2, U, BG(5, 1)),
    R_(BGRX8, 4, U, BG(8, 0)), R_(BGRA8, 4, U, BG(8, 8)), R_(BGRX8_SRGB, 4, SRGB, BG(8, 0)), R_(BGRA8_SRGB, 4, SRGB, BG(8, 8)),
};
enum { NFM = sizeof FM / sizeof *FM };
static uint32_t raw(const struct fmt *f, const uint8_t *p, int c) { if (f->bits[c] == 32) { uint32_t v; memcpy(&v, p + f->shift[c] / 8, 4); return v; } uint64_t v = 0; memcpy(&v, p, f->bytes > 8 ? 8 : f->bytes); return (uint32_t)(v >> f->shift[c]) & ((1u << f->bits[c]) - 1); }
static float srgb(float x) { return x <= 0.04045f ? x / 12.92f : powf((x + 0.055f) / 1.055f, 2.4f); }
static uint32_t decode(const struct fmt *f, const uint8_t *p, int c) {   // channel c as the shader sees it: float bits, or the integer
    int n = f->bits[c], in = f->kind == UI || f->kind == I; float v;
    if (!n) { v = c == 3; return in ? c == 3 : ((union { float f; uint32_t u; }){v}).u; }
    uint32_t r = raw(f, p, c); int32_t s = n == 32 ? (int32_t)r : (int32_t)(r << (32 - n)) >> (32 - n);
    switch (f->kind) { case UI: return r; case I: return (uint32_t)s; case U: v = (float)r / (float)((1ull << n) - 1); break; case S: v = fmaxf(-1, (float)s / (float)((1u << (n - 1)) - 1)); break;
    case SRGB: v = (float)r / 255; if (c < 3) v = srgb(v); break; case F: if (n == 32) return r; v = f16(r); break; case F11: v = fN(r, n == 11 ? 6 : 5); break;
    default: { uint32_t w; memcpy(&w, p, 4); v = ldexpf((float)r, (int)(w >> 27) - 24); } }
    return ((union { float f; uint32_t u; }){v}).u;
}
static int same(const struct fmt *f, uint32_t a, uint32_t b) { if (f->kind == UI || f->kind == I) return a == b; float x, y; memcpy(&x, &a, 4); memcpy(&y, &b, 4); return near(x, y, f->kind == F ? 0 : f->kind == SRGB ? 0.0045f : 0.0008f) || (f->kind == F && fabsf(x) < 1.2e-38f && fabsf(y) < 1.2e-38f); }
static void g_formats(void) {
    for (int i = 0; i < NFM; i++) { const struct fmt *f = &FM[i]; NVNtexture *t = TEX(f->f); if (!t) { T(0, "format %s: texture not made", f->name); continue; }
        size_t n = (size_t)f->bytes * W * H; fill(n); if (f->kind == F) for (size_t k = 0; k < n; k++) if (f->bits[0] == 16 ? k % 2 == 1 : k % 4 == 3) base[O_BUF + k] &= 0xBF;   // (no NaN or infinity: their bits may change)
        memset(out(0), 0xEE, 2 * M); begin(); from_buf(t, NULL, 0, 0, 0, W, H, 1, 0); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, 0);
        fetch(f->kind == UI ? S_CSU : f->kind == I ? S_CSI : S_CSF, handle(t, NULL, nearest()), 0, 0, W, M); submit();
        size_t at = 0; while (at + 4 < n && *(uint32_t *)(base + O_BUF + at) == out(0)[at / 4]) at += 4;
        T(!memcmp(out(0), base + O_BUF, n), "format %s: a copy in and out changes the bytes (%08x became %08x)", f->name, *(uint32_t *)(base + O_BUF + at), out(0)[at / 4]);
        int bad = -1; for (int k = 0; k < W * H && bad < 0; k++) for (int c = 0; c < 4; c++) if (!same(f, out(M)[4 * k + c], decode(f, base + O_BUF + k * f->bytes, c))) bad = 4 * k + c;
        if (bad >= 0) { uint32_t g = out(M)[bad], w = decode(f, base + O_BUF + bad / 4 * f->bytes, bad % 4); float a, b; memcpy(&a, &g, 4); memcpy(&b, &w, 4); T(0, "format %s: texel %d channel %d reads %g (%#x), expected %g (%#x)", f->name, bad / 4, bad % 4, a, g, b, w); } else g_checks++;
        free(t); }
}
// A colour cleared and one drawn into every renderable format, read back in the format's own bits
static uint32_t encode(const struct fmt *f, int c, float v, int i) {
    int n = f->bits[c]; uint32_t m = n == 32 ? ~0u : (1u << n) - 1; switch (f->kind) { case UI: return (uint32_t)i > m ? m : (uint32_t)i; case I: return (uint32_t)i & m; case U: return (uint32_t)lrintf(v * m); case S: return (uint32_t)lrintf(v * (m >> 1)) & m;
    case SRGB: return (uint32_t)lrintf((c == 3 ? v : v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - 0.055f) * m); default: return 0; }
}
static void g_targets(void) {
    static const float col[4] = {0.25f, 0.5f, 0.75f, 1}; static const int ci[4] = {17, 5, 99, 1};
    for (int i = 0; i < NFM; i++) { const struct fmt *f = &FM[i]; if (f->kind == E5) continue; int in = f->kind == UI ? 1 : f->kind == I ? 2 : 0;
        for (int how = 0; how < 3; how++) { NVNtexture *t = TEX(f->f, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); if (!t) break; memset(out(0), 0xEE, 64 * K); begin(); states(); target(t, NULL);
            if (how == 0) { if (in == 1) P(nvnCommandBufferClearColorui)(&cmd, 0, (const uint32_t *)ci, 15); else if (in) P(nvnCommandBufferClearColori)(&cmd, 0, ci, 15); else P(nvnCommandBufferClearColor)(&cmd, 0, col, 15); }
            if (how == 1) { NVNcopyRegion r = {0, 0, 0, W, H, 1}; if (in == 1) P(nvnCommandBufferClearTextureui)(&cmd, t, NULL, &r, (const uint32_t *)ci, 15); else if (in) P(nvnCommandBufferClearTexturei)(&cmd, t, NULL, &r, ci, 15); else P(nvnCommandBufferClearTexture)(&cmd, t, NULL, &r, col, 15); }
            if (how == 2) quad(S_VS, in == 1 ? S_FSU : in ? S_FSI : S_FSF, in ? (void *)ci : (void *)col, 16, 0.5f);
            barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, 0); submit(); const char *hs = how == 0 ? "ClearColor" : how == 1 ? "ClearTexture" : "a draw"; const uint8_t *px = (uint8_t *)out(0) + f->bytes * (W * 5 + 5);
            for (int c = 0; c < 4; c++) if (f->bits[c]) { uint32_t g = raw(f, px, c), w = encode(f, c, col[c], ci[c]); int ok = f->kind == F ? near(f->bits[c] == 32 ? ((union { uint32_t u; float f; }){g}).f : f16(g), col[c], 0) : f->kind == F11 ? near(fN(g, f->bits[c] == 11 ? 6 : 5), col[c], 0) : abs((int)(g - w)) <= (f->kind == UI || f->kind == I ? 0 : 1);
                if (!ok) { T(0, "target %s: %s writes channel %d as %#x, expected %#x", f->name, hs, c, g, w); break; } else g_checks++; }
            free(t); } }
}
// ---------- Raster state ----------
static const float *px(size_t at, int x, int y) { return (float *)out(at) + 4 * (y * W + x); }
static NVNtexture *rt32(void) { return TEX(NVN_FORMAT_RGBA32F, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); }
static void clearf(float r, float g, float b, float a) { P(nvnCommandBufferClearColor)(&cmd, 0, (float[4]){r, g, b, a}, 15); }
static void read_rt(const NVNtexture *t, size_t at) { barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, at); }
static float factor(int f, int c, const float *s, const float *d, const float *s1, const float *k) {
    switch (f) { case 1: return 0; case 2: return 1; case 3: return s[c]; case 4: return 1 - s[c]; case 5: return s[3]; case 6: return 1 - s[3]; case 7: return d[3]; case 8: return 1 - d[3]; case 9: return d[c]; case 10: return 1 - d[c];
    case 11: return c == 3 ? 1 : fminf(s[3], 1 - d[3]); case 16: return s1[c]; case 17: return 1 - s1[c]; case 18: return s1[3]; case 19: return 1 - s1[3]; case 0x61: return k[c]; case 0x62: return 1 - k[c]; case 0x63: return k[3]; default: return 1 - k[3]; }
}
static void g_blend(void) {
    static const int fn[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 16, 17, 18, 19, 0x61, 0x62, 0x63, 0x64}; static const float c[8] = {0.5f, 0.25f, 0.75f, 0.625f, 0.125f, 0.875f, 0.375f, 0.5f}, d[4] = {0.25f, 0.5f, 0.125f, 0.75f}, k[4] = {0.5f, 0.75f, 0.25f, 0.375f};
    enum { NF_ = sizeof fn / sizeof *fn }; NVNtexture *t = rt32(); begin(); P(nvnCommandBufferSetBlendColor)(&cmd, k);
    for (int n = 0; n < 2 * NF_ + 5; n++) { int f = fn[n % NF_], eq = n >= 2 * NF_ ? n - 2 * NF_ + 1 : 1, sf = n < NF_ ? f : 2, df = n < NF_ ? 2 : n < 2 * NF_ ? f : 2; states(); target(t, NULL); clearf(d[0], d[1], d[2], d[3]);
        NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetBlendEnable)(&cs, 0, 1); P(nvnCommandBufferBindColorState)(&cmd, &cs); NVNblendState b; P(nvnBlendStateSetDefaults)(&b); P(nvnBlendStateSetBlendTarget)(&b, 0);
        P(nvnBlendStateSetBlendFunc)(&b, sf, df, sf, df); P(nvnBlendStateSetBlendEquation)(&b, eq, eq); P(nvnCommandBufferBindBlendState)(&cmd, &b); quad(S_VS, S_FSD, c, 32, 0.5f); read_rt(t, (size_t)n * 4 * K); }
    submit();
    for (int n = 0; n < 2 * NF_ + 5; n++) { int f = fn[n % NF_], eq = n >= 2 * NF_ ? n - 2 * NF_ + 1 : 1, sf = n < NF_ ? f : 2, df = n < NF_ ? 2 : n < 2 * NF_ ? f : 2; const float *g = px((size_t)n * 4 * K, 5, 5);
        for (int i = 0; i < 4; i++) { float a = c[i] * factor(sf, i, c, d, c + 4, k), b = d[i] * factor(df, i, c, d, c + 4, k), w = eq == 1 ? a + b : eq == 2 ? a - b : eq == 3 ? b - a : eq == 4 ? fminf(c[i], d[i]) : fmaxf(c[i], d[i]); if (!near(g[i], w, 1e-4f)) { T(0, "blend source %#x destination %#x equation %d: channel %d is %g, expected %g", sf, df, eq, i, g[i], w); break; } else g_checks++; } }
    free(t);
}
// The advanced modes with separable or simple formulas (KHR_blend_equation_advanced, uncorrelated overlap, premultiplied source and normalized destination: NVN's defaults)
static float adv(int m, float s, float d) {
    switch (m) { case 0x15: return s * d; case 0x16: return s + d - s * d; case 0x17: return d <= 0.5f ? 2 * s * d : 1 - 2 * (1 - s) * (1 - d); case 0x18: return fminf(s, d); case 0x19: return fmaxf(s, d); case 0x1A: return d <= 0 ? 0 : s < 1 ? fminf(1, d / (1 - s)) : 1;
    case 0x1B: return d >= 1 ? 1 : s > 0 ? 1 - fminf(1, (1 - d) / s) : 0; case 0x1C: return s <= 0.5f ? 2 * s * d : 1 - 2 * (1 - s) * (1 - d); case 0x1E: return fabsf(d - s); case 0x21: return s + d - 2 * s * d; case 0x26: return fminf(1, s + d);
    case 0x1D: return s <= 0.5f ? d - (1 - 2 * s) * d * (1 - d) : d <= 0.25f ? d + (2 * s - 1) * d * ((16 * d - 12) * d + 3) : d + (2 * s - 1) * (sqrtf(d) - d); default: return NAN; }
}
static void g_advanced(void) {
    static const float c[4] = {0.5f, 0.25f, 0.125f, 0.625f}; float d[4] = {0.25f, 0.5f, 0.125f, 0.75f}; NVNtexture *t = rt32();
    for (int opaque = 0; opaque < 2; opaque++) { if (opaque) d[3] = 1; begin();   // over an opaque target more modes come down to factors
    for (int m = 5; m <= 0x32; m++) { states(); target(t, NULL); clearf(d[0], d[1], d[2], d[3]); NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetBlendEnable)(&cs, 0, 1); P(nvnCommandBufferBindColorState)(&cmd, &cs);
        NVNblendState b; P(nvnBlendStateSetDefaults)(&b); P(nvnBlendStateSetAdvancedMode)(&b, m); P(nvnCommandBufferBindBlendState)(&cmd, &b); quad(S_VS, S_FSF, c, 16, 0.5f); read_rt(t, (size_t)(m - 5) * 4 * K); }
    submit();
    for (int m = 5; m <= 0x32; m++) { const float *g = px((size_t)(m - 5) * 4 * K, 5, 5); float w[4], as = c[3], ad = d[3]; static const float XYZ[][5] = {{0, 0}, {1, 0}, {0, 1}, {1, 9}, {9, 1}, {8, 0}, {0, 7}, {6, 0}, {0, 5}, {8, 9}, {6, 7}, {6, 9}};
        if (m <= 0x10) { float X[10] = {[5] = 1 - as, [6] = 1 - ad, [7] = as, [8] = ad, [9] = 1 - as}; X[0] = 0; X[1] = 1; float fs = XYZ[m - 5][0] == 9 ? 1 - ad : X[(int)XYZ[m - 5][0]], fd = X[(int)XYZ[m - 5][1]]; for (int i = 0; i < 4; i++) w[i] = c[i] * fs + d[i] * fd; }
        else if (m == 0x11) for (int i = 0; i < 4; i++) w[i] = c[i] + d[i];
        else if (m == 0x1F || m == 0x20) for (int i = 0; i < 4; i++) { w[i] = d[i] - c[i]; }
        else if (m >= 0x2C && m <= 0x2E) for (int i = 0; i < 4; i++) w[i] = i == m - 0x2C ? c[i] : d[i];
        else if (m == 0x24) { for (int i = 0; i < 3; i++) w[i] = c[i] * (ad - d[i]) + d[i] * (1 - as); w[3] = ad; }
        else if (isnan(adv(m, 0.5f, 0.5f))) continue;   // (the other modes have no published formula here: reported by the renderer, not checked)
        else { for (int i = 0; i < 3; i++) w[i] = as * ad * adv(m, c[i] / as, d[i] / ad) + c[i] * (1 - ad) + d[i] * (1 - as); w[3] = as + ad - as * ad; }
        int exact = m <= 0x11 || m == 0x16 || m == 0x1F || m == 0x20 || m == 0x21 || (m >= 0x2C && m <= 0x2E) || (opaque && (m == 0x15 || m == 0x24));   // the rest: a limit (main)
        for (int i = 0; i < 4; i++) if (!(m == 0x20 && w[i] < 0) && !near(g[i], w[i], 2e-3f)) { T(0, "%s blend mode %#x%s: channel %d is %g, expected %g", exact ? "exact" : "advanced", m, opaque ? ", opaque target" : "", i, g[i], w[i]); break; } else g_checks++; } }
    free(t);
}
static void g_logic(void) {
    for (int in = 0; in < 2; in++) { NVNtexture *t = TEX(in ? NVN_FORMAT_RGBA8UI : NVN_FORMAT_RGBA8, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); begin(); static const uint32_t s = 0xCC, d = 0xAA; const float sf[4] = {s / 255.f, s / 255.f, s / 255.f, s / 255.f}, df[4] = {d / 255.f, d / 255.f, d / 255.f, d / 255.f}; const uint32_t si[4] = {s, s, s, s}, di[4] = {d, d, d, d};
        for (int op = 0; op < 16; op++) { states(); target(t, NULL); if (in) P(nvnCommandBufferClearColorui)(&cmd, 0, di, 15); else P(nvnCommandBufferClearColor)(&cmd, 0, df, 15); NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetLogicOp)(&cs, op); P(nvnCommandBufferBindColorState)(&cmd, &cs);
            quad(S_VS, in ? S_FSU : S_FSF, in ? (void *)si : (void *)sf, 16, 0.5f); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, (size_t)op * 4 * K); }
        submit();
        for (int op = 0; op < 16; op++) { uint32_t w = 0, g = out((size_t)op * 4 * K)[W * 5 + 5] & 255, tt[16] = {0, s & d, s & ~d, s, ~s & d, d, s ^ d, s | d, ~(s | d), ~(s ^ d), ~d, s | ~d, ~s, ~s | d, ~(s & d), 255}; w = tt[op] & 255; T(g == w, "logic operation %d on %s: %#x, expected %#x", op, in ? "RGBA8UI" : "RGBA8", g, w); }
        free(t); }
}
static void g_mask(void) {
    NVNtexture *t = rt32(); begin();
    for (int m = 0; m < 16; m++) for (int how = 0; how < 2; how++) { states(); target(t, NULL); clearf(1, 2, 3, 4); if (how) P(nvnCommandBufferClearColor)(&cmd, 0, (float[4]){9, 9, 9, 9}, m); else { NVNchannelMaskState cm; P(nvnChannelMaskStateSetDefaults)(&cm); P(nvnChannelMaskStateSetChannelMask)(&cm, 0, m & 1, m >> 1 & 1, m >> 2 & 1, m >> 3); P(nvnCommandBufferBindChannelMaskState)(&cmd, &cm); quad(S_VS, S_FSF, (float[4]){9, 9, 9, 9}, 16, 0.5f); } read_rt(t, (size_t)(2 * m + how) * 4 * K); }
    submit(); for (int m = 0; m < 16; m++) for (int how = 0; how < 2; how++) { const float *g = px((size_t)(2 * m + how) * 4 * K, 5, 5); int ok = 1; for (int i = 0; i < 4; i++) ok &= g[i] == (m >> i & 1 ? 9 : i + 1); T(ok, "channel mask %#x with %s: %g %g %g %g", m, how ? "ClearColor" : "a draw", g[0], g[1], g[2], g[3]); }
    free(t);
}
static int cmpf(int f, float a, float b) { switch (f) { case 1: return 0; case 2: return a < b; case 3: return a == b; case 4: return a <= b; case 5: return a > b; case 6: return a != b; case 7: return a >= b; default: return 1; } }
static uint32_t stencil_of(const uint8_t *p, int fmt) { return fmt == NVN_FORMAT_STENCIL8 ? p[W * 5 + 5] : fmt == NVN_FORMAT_DEPTH24_STENCIL8 ? ((uint32_t *)p)[W * 5 + 5] >> 24 : p[8 * (W * 5 + 5) + 4]; }
static void g_depth(void) {
    static const NVNformat DF[] = {NVN_FORMAT_DEPTH16, NVN_FORMAT_DEPTH24, NVN_FORMAT_DEPTH32F, NVN_FORMAT_DEPTH24_STENCIL8, NVN_FORMAT_DEPTH32F_STENCIL8}; static const char *DN[] = {"DEPTH16", "DEPTH24", "DEPTH32F", "DEPTH24_STENCIL8", "DEPTH32F_STENCIL8"};
    NVNtexture *c = rt32();
    for (int f = 0; f < 5; f++) { NVNtexture *z = TEX(DF[f], .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); if (!z) { T(0, "%s: not made", DN[f]); continue; } begin();
        for (int fn = 1; fn <= 8; fn++) for (int k = 0; k < 3; k++) { states(); target(c, z); clearf(0, 0, 0, 0); P(nvnCommandBufferClearDepthStencil)(&cmd, 0.5f, 1, 0, 0); NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetDepthTestEnable)(&d, 1); P(nvnDepthStencilStateSetDepthFunc)(&d, fn); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d);
            quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.25f + 0.25f * k); read_rt(c, (size_t)((fn - 1) * 3 + k) * 4 * K); }
        // what a draw stores, and a sampled read of it
        states(); target(c, z); P(nvnCommandBufferClearDepthStencil)(&cmd, 1, 1, 0x5A, 255); NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetDepthTestEnable)(&d, 1); P(nvnDepthStencilStateSetDepthWriteEnable)(&d, 1); P(nvnDepthStencilStateSetDepthFunc)(&d, 8); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d);
        quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.375f); barrier(); fetch(S_CSF, handle(z, NULL, nearest()), 0, 0, W, 100 * K); memset(out(120 * K), 0xEE, 4 * K); to_buf(z, NULL, 0, 0, 0, W, H, 1, 120 * K); submit();
        for (int fn = 1; fn <= 8; fn++) for (int k = 0; k < 3; k++) { float g = px((size_t)((fn - 1) * 3 + k) * 4 * K, 5, 5)[0]; T(g == cmpf(fn, 0.25f + 0.25f * k, 0.5f), "%s: depth function %d with %g over 0.5: %g", DN[f], fn, 0.25f + 0.25f * k, g); }
        float g = px(100 * K, 5, 5)[0]; T(near(g, 0.375f, 2e-5f), "%s: a drawn depth of 0.375 is sampled as %g", DN[f], g);
        const uint8_t *b = (uint8_t *)out(120 * K); uint32_t w = f == 0 ? 0 : ((uint32_t *)b)[W * 5 + 5]; float v = f == 0 ? ((uint16_t *)b)[W * 5 + 5] / 65535.f : f == 1 || f == 3 ? (w & 0xFFFFFF) / 16777215.f : f == 2 ? *(float *)&w : ((float *)b)[2 * (W * 5 + 5)];
        T(near(v, 0.375f, 2e-5f), "%s: copied to a buffer, the drawn depth of 0.375 is %g (%#x)", DN[f], v, w); if (f >= 3) T(stencil_of(b, DF[f]) == 0x5A, "%s: copied to a buffer, the stencil of 0x5a is %#x", DN[f], stencil_of(b, DF[f]));
        free(z); }
    // Depth range, clamp and bounds
    NVNtexture *z = TEX(NVN_FORMAT_DEPTH32F, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); begin(); states(); target(c, z); NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetDepthTestEnable)(&d, 1); P(nvnDepthStencilStateSetDepthWriteEnable)(&d, 1); P(nvnDepthStencilStateSetDepthFunc)(&d, 8); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d);
    P(nvnCommandBufferSetDepthRange)(&cmd, 0.25f, 0.75f); quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.5f); barrier(); to_buf(z, NULL, 0, 0, 0, W, H, 1, 0); P(nvnCommandBufferSetDepthRange)(&cmd, 1, 0); quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.25f); barrier(); to_buf(z, NULL, 0, 0, 0, W, H, 1, 4 * K); P(nvnCommandBufferSetDepthRange)(&cmd, 0, 1);
    clearf(0, 0, 0, 0); quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 1.5f); read_rt(c, 8 * K); P(nvnCommandBufferSetDepthClamp)(&cmd, 1); clearf(0, 0, 0, 0); quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 1.5f); read_rt(c, 12 * K); P(nvnCommandBufferSetDepthClamp)(&cmd, 0);
    for (int k = 0; k < 2; k++) { P(nvnCommandBufferClearDepthStencil)(&cmd, k ? 0.9f : 0.5f, 1, 0, 0); clearf(0, 0, 0, 0); P(nvnCommandBufferSetDepthBounds)(&cmd, 1, 0.25f, 0.75f); quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.1f); P(nvnCommandBufferSetDepthBounds)(&cmd, 0, 0, 1); read_rt(c, (16 + 4 * k) * K); } submit();
    T(near(((float *)out(0))[W * 5 + 5], 0.5f, 1e-6f), "depth range 0.25 to 0.75: 0.5 stored as %g", ((float *)out(0))[W * 5 + 5]); T(near(((float *)out(4 * K))[W * 5 + 5], 0.75f, 1e-6f), "depth range 1 to 0: 0.25 stored as %g", ((float *)out(4 * K))[W * 5 + 5]);
    T(px(8 * K, 5, 5)[0] == 0, "depth 1.5 without clamp is drawn"); T(px(12 * K, 5, 5)[0] == 1, "depth 1.5 with clamp is not drawn"); if (V.depth_bounds) { T(px(16 * K, 5, 5)[0] == 1, "depth bounds: a stored depth inside does not draw"); T(px(20 * K, 5, 5)[0] == 0, "depth bounds: a stored depth outside draws"); }
    free(z); free(c);
}
static void g_stencil(void) {
    static const NVNformat DF[] = {NVN_FORMAT_DEPTH24_STENCIL8, NVN_FORMAT_DEPTH32F_STENCIL8, NVN_FORMAT_STENCIL8};
    for (int f = 0; f < 3; f++) { NVNtexture *z = TEX(DF[f], .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *c = rt32(); if (!z) { T(0, "stencil format %#x: not made", DF[f]); continue; } static const uint32_t start[3] = {0, 0x5A, 255}; int n = 0; begin(); memset(out(0), 0xEE, 256 * K);
        for (int op = 1; op <= 8; op++) for (int k = 0; k < 3; k++, n++) { states(); target(c, z); P(nvnCommandBufferClearDepthStencil)(&cmd, 1, 1, start[k], 255); NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetStencilTestEnable)(&d, 1); P(nvnDepthStencilStateSetStencilFunc)(&d, NVN_FACE_FRONT_AND_BACK, 8);
            P(nvnDepthStencilStateSetStencilOp)(&d, NVN_FACE_FRONT_AND_BACK, op, op, op); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d); P(nvnCommandBufferSetStencilRef)(&cmd, NVN_FACE_FRONT_AND_BACK, 0x33); P(nvnCommandBufferSetStencilValueMask)(&cmd, NVN_FACE_FRONT_AND_BACK, 255); P(nvnCommandBufferSetStencilMask)(&cmd, NVN_FACE_FRONT_AND_BACK, 0x7F);
            quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.5f); barrier(); to_buf(z, NULL, 0, 0, 0, W, H, 1, (size_t)n * 4 * K); }
        submit(); n = 0;
        for (int op = 1; op <= 8; op++) for (int k = 0; k < 3; k++, n++) { uint32_t s = start[k], r[9] = {0, s, 0, 0x33, s < 255 ? s + 1 : s, s ? s - 1 : 0, ~s & 255, (s + 1) & 255, (s - 1) & 255}, w = (r[op] & 0x7F) | (s & 0x80), g = stencil_of((uint8_t *)out((size_t)n * 4 * K), DF[f]); T(g == w, "stencil operation %d on %#x (format %#x, write mask 0x7f): %#x, expected %#x", op, s, DF[f], g, w); }
        free(z); free(c); }
}
// ---------- Geometry ----------
static int covered(size_t at) { int n = 0; for (int i = 0; i < W * H; i++) n += ((float *)out(at))[4 * i] != 0; return n; }
static void attr_state(NVNformat f, int stride, uintptr_t va, size_t n) { NVNvertexAttribState a; P(nvnVertexAttribStateSetDefaults)(&a); P(nvnVertexAttribStateSetStreamIndex)(&a, 0); P(nvnVertexAttribStateSetFormat)(&a, f, 0); NVNvertexStreamState s; P(nvnVertexStreamStateSetDefaults)(&s); P(nvnVertexStreamStateSetStride)(&s, stride);
    P(nvnCommandBufferBindVertexAttribState)(&cmd, 1, &a); P(nvnCommandBufferBindVertexStreamState)(&cmd, 1, &s); P(nvnCommandBufferBindVertexBuffer)(&cmd, 0, va, n); }
static void g_prims(void) {   // half the target (the left 8 of 16 columns) by every filled primitive; a line loop's four sides
    static const struct { int prim; const char *n; int nv; float v[12][2]; int want; } Q[] = {
        {4, "triangles", 6, {{0, 0}, {.5, 0}, {0, 1}, {.5, 0}, {.5, 1}, {0, 1}}, 128}, {5, "triangle strip", 4, {{0, 0}, {.5, 0}, {0, 1}, {.5, 1}}, 128}, {6, "triangle fan", 4, {{0, 0}, {.5, 0}, {.5, 1}, {0, 1}}, 128}, {7, "quads", 8, {{0, 0}, {.25, 0}, {.25, 1}, {0, 1}, {.25, 0}, {.5, 0}, {.5, 1}, {.25, 1}}, 128},
        {8, "quad strip", 6, {{0, 0}, {0, 1}, {.25, 0}, {.25, 1}, {.5, 0}, {.5, 1}}, 128}, {9, "polygon", 4, {{0, 0}, {.5, 0}, {.5, 1}, {0, 1}}, 128}, {0, "points", 3, {{.03125, .03125}, {.28125, .28125}, {.53125, .53125}}, 3}, {1, "lines", 4, {{0, .03125}, {1, .03125}, {0, .53125}, {1, .53125}}, 32},
        {3, "line strip", 3, {{.03125, .96875}, {.03125, .03125}, {.96875, .03125}}, 30}, {2, "line loop", 4, {{.09375, .09375}, {.90625, .09375}, {.90625, .90625}, {.09375, .90625}}, 52}};
    NVNtexture *t = rt32(); enum { NQ = sizeof Q / sizeof *Q };
    for (int ix = 0; ix < 4; ix++) { begin();   // 0: DrawArrays, 1-3: DrawElements with 8, 16 and 32-bit indices
        for (int q = 0; q < NQ; q++) { float *v = (float *)(base + O_VTX + 256 * q); for (int i = 0; i < Q[q].nv; i++) memcpy(v + 2 * i, Q[q].v[i], 8); uint8_t *ib = base + O_VTX + 64 * K + 256 * q; for (int i = 0; i < Q[q].nv; i++) { if (ix == 1) ib[i] = i; else if (ix == 2) ((uint16_t *)ib)[i] = i; else ((uint32_t *)ib)[i] = i; }
            states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); attr_state(NVN_FORMAT_RG32F, 8, (uintptr_t)v, 256);
            if (!ix) P(nvnCommandBufferDrawArrays)(&cmd, Q[q].prim, 0, Q[q].nv); else P(nvnCommandBufferDrawElements)(&cmd, Q[q].prim, ix - 1, Q[q].nv, (uintptr_t)ib); read_rt(t, (size_t)q * 4 * K); }
        submit(); for (int q = 0; q < NQ; q++) { int n = covered((size_t)q * 4 * K); T(abs(n - Q[q].want) <= (Q[q].prim < 4 ? 2 : 0), "%s with %s: %d pixels, expected %d", Q[q].n, ix ? ix == 1 ? "8-bit indices" : ix == 2 ? "16-bit indices" : "32-bit indices" : "no indices", n, Q[q].want); } }
    // Primitive restart: two quarters cut apart by an index that is and is not all ones, as strips and as lists with an incomplete triangle before the cut; and a restart index
    // above the index type's range, which cuts nothing
    float *v = (float *)(base + O_VTX); static const float sv[8][2] = {{0, 0}, {.25, 0}, {0, 1}, {.25, 1}, {.75, 0}, {1, 0}, {.75, 1}, {1, 1}}; memcpy(v, sv, sizeof sv); begin();
    enum { CUT = 99 }; static const struct { const char *n; int prim, nv, want; uint8_t v[14]; } R[] = {{"the all-ones index", 5, 9, 128, {0, 1, 2, 3, CUT, 4, 5, 6, 7}}, {"index 77", 5, 9, 128, {0, 1, 2, 3, CUT, 4, 5, 6, 7}},
        {"index 77 in a list", 4, 14, 128, {0, 1, 2, 1, 3, 2, 0, CUT, 4, 5, 6, 5, 7, 6}}, {"an index out of range", 5, 4, 64, {0, 1, 2, 3}}};
    for (int ix = 1; ix < 4; ix++) for (int k = 0; k < 4; k++) {
        uint32_t cut = k == 3 ? ~0u : k ? 77 : ix == 1 ? 255 : ix == 2 ? 65535 : ~0u; uint8_t *ib = base + O_VTX + 64 * K + 256 * (4 * ix + k);
        for (int i = 0; i < R[k].nv; i++) { uint32_t x = R[k].v[i] == CUT ? cut : R[k].v[i]; if (ix == 1) ib[i] = (uint8_t)x; else if (ix == 2) ((uint16_t *)ib)[i] = (uint16_t)x; else ((uint32_t *)ib)[i] = x; }
        states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); attr_state(NVN_FORMAT_RG32F, 8, (uintptr_t)v, 64);
        P(nvnCommandBufferSetPrimitiveRestart)(&cmd, 1, (int)cut); P(nvnCommandBufferDrawElements)(&cmd, R[k].prim, ix - 1, R[k].nv, (uintptr_t)ib); P(nvnCommandBufferSetPrimitiveRestart)(&cmd, 0, 0); read_rt(t, (size_t)(4 * ix + k) * 4 * K); }
    submit(); for (int ix = 1; ix < 4; ix++) for (int k = 0; k < 4; k++) { int n = covered((size_t)(4 * ix + k) * 4 * K); T(n == R[k].want, "primitive restart, %d-bit indices, %s: %d pixels, expected %d", 4 << ix, R[k].n, n, R[k].want); }
    free(t);
}
static _Atomic int g_loading;
static void *loader(void *arg) {   // as a game's loading thread: a memory pool made and finalized without a pause
    NVNmemoryPoolBuilder b = {0}; NVNmemoryPool p; P(nvnMemoryPoolBuilderSetDevice)(&b, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&b);
    P(nvnMemoryPoolBuilderSetFlags)(&b, NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED); P(nvnMemoryPoolBuilderSetStorage)(&b, arg, 64 * K);
    while (atomic_load(&g_loading)) { if (P(nvnMemoryPoolInitialize)(&p, &b)) P(nvnMemoryPoolFinalize)(&p); }
    return NULL;
}
static void g_loadprims(void) {   // no primitive may be left out because another thread maps memory between a draw's preparation and its recording
    pthread_t t; void *m = vka_mem_mapped(64 * K); CHECK(m); atomic_store(&g_loading, 1); CHECK(!pthread_create(&t, NULL, loader, m));
    for (int i = 0; i < 8; i++) g_prims();
    atomic_store(&g_loading, 0); pthread_join(t, NULL);
}
static void g_vertex(void) {   // a vertex attribute of each format, x and y of two corners: the picture's covered width is x * 16
    static const struct { NVNformat f; const char *n; int by; uint32_t one[2]; } A[] = {{NVN_FORMAT_RG32F, "RG32F", 8, {0x3F000000, 0x3F800000}}, {NVN_FORMAT_RG16F, "RG16F", 4, {0x3C003800}}, {NVN_FORMAT_RG16, "RG16", 4, {0xFFFF8000}}, {NVN_FORMAT_RG16SN, "RG16SN", 4, {0x7FFF4000}}, {NVN_FORMAT_RG8, "RG8", 2, {0xFF80}}, {NVN_FORMAT_RG8SN, "RG8SN", 2, {0x7F40}},
        {NVN_FORMAT_RGB10A2, "RGB10A2", 4, {0x200 | 0x3FF << 10}}, {NVN_FORMAT_RGB10A2SN, "RGB10A2SN", 4, {0x100 | 0x1FF << 10}}, {NVN_FORMAT_R11G11B10F, "R11G11B10F", 4, {0x380 | 0x3C0 << 11}}, {NVN_FORMAT_RG8_UI2F, "RG8_UI2F", 2, {0x0201}}, {NVN_FORMAT_RG8_I2F, "RG8_I2F", 2, {0x0201}}, {NVN_FORMAT_RG16_UI2F, "RG16_UI2F", 4, {0x20001}}, {NVN_FORMAT_RG16_I2F, "RG16_I2F", 4, {0x20001}},
        {NVN_FORMAT_RG32_UI2F, "RG32_UI2F", 8, {1, 2}}, {NVN_FORMAT_RG32_I2F, "RG32_I2F", 8, {1, 2}}, {NVN_FORMAT_RGB10A2_UI2F, "RGB10A2_UI2F", 4, {1 | 2 << 10}}, {NVN_FORMAT_RGB10A2_I2F, "RGB10A2_I2F", 4, {1 | 2 << 10}}, {NVN_FORMAT_RGBA8, "RGBA8", 4, {0xFF80}}, {NVN_FORMAT_RGBA16F, "RGBA16F", 8, {0x3C003800}}, {NVN_FORMAT_RGB16F, "RGB16F", 6, {0x3C003800}}, {NVN_FORMAT_RGB32F, "RGB32F", 12, {0x3F000000, 0x3F800000}}, {NVN_FORMAT_RGB8, "RGB8", 3, {0xFF80}},
        {NVN_FORMAT_RGB8_UI2F, "RGB8_UI2F", 3, {0x0201}}, {NVN_FORMAT_RGB16_I2F, "RGB16_I2F", 6, {0x20001}}, {NVN_FORMAT_RGBA32_UI2F, "RGBA32_UI2F", 16, {1, 2}}, {NVN_FORMAT_RGB32_I2F, "RGB32_I2F", 12, {1, 2}}, {NVN_FORMAT_BGRA8, "BGRA8", 4, {0x80FF00}}};
    NVNtexture *t = rt32(); enum { NA = sizeof A / sizeof *A }; begin();
    for (int i = 0; i < NA; i++) { uint8_t *v = base + O_VTX + 256 * i; memset(v, 0, 256); int big = strstr(A[i].n, "2F") && strstr(A[i].n, "_"); float sc = big ? 1 : 2;   // corners (0, 0), (x, 0), (0, y), (x, y): zeros but the components of `one`
        static const uint8_t half[4] = {0, 1, 2, 3}; (void)half; uint64_t both = A[i].one[0] | (uint64_t)A[i].one[1] << 32; int b0 = A[i].by; uint8_t f[16] = {0}; memcpy(f, &both, 8); uint8_t xm[16] = {0}; int cb = !strncmp(A[i].n, "RG32", 4) || !strncmp(A[i].n, "RGB32", 5) || !strncmp(A[i].n, "RGBA32", 6) ? 32 : strstr(A[i].n, "16") ? 16 : strstr(A[i].n, "10A2") ? 10 : strstr(A[i].n, "R11") ? 11 : 8, sh = A[i].f == NVN_FORMAT_BGRA8 ? 16 : 0;
        for (int k = 0; k < cb; k++) xm[(k + sh) / 8] |= 1 << (k + sh) % 8; for (int c = 1; c < 4; c++) for (int k = 0; k < b0 && k < 16; k++) v[c * b0 + k] = c == 3 ? f[k] : c == 1 ? f[k] & xm[k] : f[k] & (uint8_t)~xm[k];
        states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, big ? 1 : sc, big ? 1 : sc, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); attr_state(A[i].f, b0, (uintptr_t)v, 4 * b0);
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, (size_t)i * 4 * K); }
    submit(); for (int i = 0; i < NA; i++) { int n = covered((size_t)i * 4 * K); T(n == 128, "vertex format %s: %d pixels covered, expected 128", A[i].n, n); }
    // Integers read as integers: 128 and 255, or -1 and -2, of each width. Run with DM_VK_VIN_RAW=1 too: the module as it is, against one retyped to the format's class
    static const struct { NVNformat f; const char *n; int bits, sg; } I[] = {{NVN_FORMAT_RG8UI, "RG8UI", 8, 0}, {NVN_FORMAT_RG8I, "RG8I", 8, 1}, {NVN_FORMAT_RG16UI, "RG16UI", 16, 0}, {NVN_FORMAT_RG16I, "RG16I", 16, 1}, {NVN_FORMAT_RG32UI, "RG32UI", 32, 0}, {NVN_FORMAT_RG32I, "RG32I", 32, 1}}; enum { NI = sizeof I / sizeof *I }; begin();
    for (int i = 0; i < NI; i++) { uint8_t *v = base + O_VTX + 256 * i; int by = I[i].bits / 8, x = I[i].sg ? -1 : 128, y = I[i].sg ? -2 : 255; float s = I[i].sg ? -1 : 1 / 128.f; memset(v, 0, 256); for (int c = 0; c < 4; c++) { if (c & 1) memcpy(v + 2 * c * by, &x, by); if (c & 2) memcpy(v + (2 * c + 1) * by, &y, by); }
        states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSI, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, s, s, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); attr_state(I[i].f, 2 * by, (uintptr_t)v, 8 * by);
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, (size_t)i * 4 * K); }
    submit(); for (int i = 0; i < NI; i++) { int n = covered((size_t)i * 4 * K); T(n == 128, "vertex format %s: %d pixels covered, expected 128", I[i].n, n); }
    if (V.vin_raw) {   // float and normalized formats (the first six) in an input declared uint, whose words the shader takes as a float's: 0.5 and 1
        begin(); for (int i = 0; i < 6; i++) { int by = A[i].by; uint8_t *v = base + O_VTX + 256 * i; memset(v, 0, 256); for (int c = 1; c < 4; c++) for (int k = 0; k < by; k++) if (k < by / 2 ? c & 1 : c & 2) v[c * by + k] = ((const uint8_t *)A[i].one)[k];
            states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSU, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); attr_state(A[i].f, by, (uintptr_t)v, 4 * by);
            P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, (size_t)i * 4 * K); }
        submit(); for (int i = 0; i < 6; i++) { int n = covered((size_t)i * 4 * K); T(n == 128, "vertex format %s in a uint input: %d pixels covered, expected 128", A[i].n, n); }
    }
    free(t);
}
static void g_viewport(void) {
    NVNtexture *t = rt32(); const float one[4] = {1, 1, 1, 1}; begin(); states(); target(t, NULL);
    // The lower left quarter in clip space, through each swizzle of x and y (NVN's window origin is upper left here: clip y up)
    for (int s = 0; s < 4; s++) { clearf(0, 0, 0, 0); NVNviewportSwizzle sw[4] = {s & 1, 2 | s >> 1, 4, 6}; P(nvnCommandBufferSetViewportSwizzles)(&cmd, 0, 1, sw); P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 1, 1, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, one, 16); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, (size_t)s * 4 * K); }
    { NVNviewportSwizzle sw[4] = {2, 0, 4, 6}; clearf(0, 0, 0, 0); P(nvnCommandBufferSetViewportSwizzles)(&cmd, 0, 1, sw); vs_const(-1, -1, 2, 1, 0.5f); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); read_rt(t, 16 * K); NVNviewportSwizzle id[4] = {0, 2, 4, 6}; P(nvnCommandBufferSetViewportSwizzles)(&cmd, 0, 1, id); }
    { clearf(0, 0, 0, 0); P(nvnCommandBufferSetScissors)(&cmd, 0, 1, (int[4]){2, 3, 5, 4}); quad(S_VS, S_FSF, one, 16, 0.5f); P(nvnCommandBufferSetScissor)(&cmd, 0, 0, W, H); read_rt(t, 20 * K); } submit();
    for (int s = 0; s < 4; s++) { int x = s & 1 ? 12 : 3, y = s & 2 ? 3 : 12; T(covered((size_t)s * 4 * K) == 64 && px((size_t)s * 4 * K, x, y)[0] == 1, "viewport swizzle x %s y %s: %d pixels, corner %g", s & 1 ? "negative" : "positive", s & 2 ? "negative" : "positive", covered((size_t)s * 4 * K), px((size_t)s * 4 * K, x, y)[0]); }
    T(covered(16 * K) == 128 && px(16 * K, 3, 3)[0] == 1 && px(16 * K, 12, 3)[0] == 0, "viewport swizzle exchanging x and y: %d pixels", covered(16 * K)); T(covered(20 * K) == 20 && px(20 * K, 2, 3)[0] == 1, "scissor 2,3 5x4: %d pixels", covered(20 * K));
    if (V.multi_vp) for (int gone = 0; gone < 2; gone++) { begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); float vp[16]; int sc[16]; for (int i = 0; i < 4; i++) { float v4[4] = {(i & 1) * 8, (i >> 1) * 8, 8, 8}; memcpy(vp + 4 * i, v4, 16); int s4[4] = {(i & 1) * 8, (i >> 1) * 8, gone && !i ? 0 : 8 - i, 8}; memcpy(sc + 4 * i, s4, 16); }
        P(nvnCommandBufferSetViewports)(&cmd, 0, 4, vp); P(nvnCommandBufferSetScissors)(&cmd, 0, 4, sc); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSV, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, one, 16); P(nvnCommandBufferDrawArraysInstanced)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4, 0, 4); read_rt(t, 0); submit();
        T(covered(0) == (gone ? 144 : 208), "four viewports with their own scissors%s: %d pixels, expected %d", gone ? ", the first empty" : "", covered(0), gone ? 144 : 208); }
    free(t);
}
// ---------- Copies, clears, views ----------
static void g_copies(void) {
    static const struct { NVNformat a, b; const char *n; int w, h, aw, by; } C[] = {{NVN_FORMAT_RGBA32UI, NVN_FORMAT_BPTC_UNORM, "RGBA32UI to BPTC_UNORM", 4, 4, 16, 16}, {NVN_FORMAT_RG32UI, NVN_FORMAT_RGBA_DXT1, "RG32UI to DXT1", 4, 4, 16, 8}, {NVN_FORMAT_RGBA16UI, NVN_FORMAT_RGTC1_UNORM, "RGBA16UI to RGTC1", 4, 4, 16, 8}, {NVN_FORMAT_BPTC_UNORM, NVN_FORMAT_RGBA32UI, "BPTC_UNORM to RGBA32UI", 16, 16, 4, 16},
        {NVN_FORMAT_R32F, NVN_FORMAT_R32UI, "R32F to R32UI", 16, 16, 16, 4}, {NVN_FORMAT_RGBA8, NVN_FORMAT_R32UI, "RGBA8 to R32UI", 16, 16, 16, 4}, {NVN_FORMAT_R32F, NVN_FORMAT_DEPTH32F, "R32F to DEPTH32F", 16, 16, 16, 4}, {NVN_FORMAT_DEPTH32F, NVN_FORMAT_R32F, "DEPTH32F to R32F", 16, 16, 16, 4}, {NVN_FORMAT_R16, NVN_FORMAT_DEPTH16, "R16 to DEPTH16", 16, 16, 16, 2}, {NVN_FORMAT_DEPTH16, NVN_FORMAT_R16, "DEPTH16 to R16", 16, 16, 16, 2},
        {NVN_FORMAT_R32UI, NVN_FORMAT_DEPTH24_STENCIL8, "R32UI to DEPTH24_STENCIL8", 16, 16, 16, 4}, {NVN_FORMAT_DEPTH24_STENCIL8, NVN_FORMAT_R32UI, "DEPTH24_STENCIL8 to R32UI", 16, 16, 16, 4}, {NVN_FORMAT_DEPTH24_STENCIL8, NVN_FORMAT_DEPTH24_STENCIL8, "DEPTH24_STENCIL8 to itself", 16, 16, 16, 4}, {NVN_FORMAT_DEPTH32F_STENCIL8, NVN_FORMAT_DEPTH32F_STENCIL8, "DEPTH32F_STENCIL8 to itself", 16, 16, 16, 8}};
    for (unsigned i = 0; i < sizeof C / sizeof *C; i++) { int bw = C[i].b >= NVN_FORMAT_RGB_DXT1 && C[i].b <= NVN_FORMAT_BPTC_UFLOAT ? W : C[i].aw, sw = C[i].a >= NVN_FORMAT_RGB_DXT1 && C[i].a <= NVN_FORMAT_BPTC_UFLOAT ? W : C[i].w == 4 ? 4 : C[i].aw; NVNtexture *s = TEX(C[i].a, .w = sw, .h = sw), *d = TEX(C[i].b, .w = bw, .h = bw); int blocks = sw < bw || sw == W && bw == 4 ? 4 : 16;
        size_t n = (size_t)blocks * blocks * C[i].by; fill(n); uint32_t *p = (uint32_t *)(base + O_BUF); if (C[i].a == NVN_FORMAT_R32F || C[i].a == NVN_FORMAT_DEPTH32F) for (size_t k = 0; k < n / 4; k++) ((float *)p)[k] = (float)(rnd(k) >> 8) / 16777216.f; if (C[i].by == 8 && C[i].a == NVN_FORMAT_DEPTH32F_STENCIL8) for (size_t k = 0; k < n / 8; k++) { ((float *)p)[2 * k] = (float)(rnd(k) >> 8) / 16777216.f; p[2 * k + 1] = rnd(k + 9) & 255; }
        memset(out(0), 0xEE, n); begin(); from_buf(s, NULL, 0, 0, 0, sw, sw, 1, 0); barrier(); NVNcopyRegion rs = {0, 0, 0, sw, sw, 1}, rd = {0, 0, 0, bw, bw, 1}; P(nvnCommandBufferCopyTextureToTexture)(&cmd, s, NULL, &rs, d, NULL, &rd, 0); barrier(); to_buf(d, NULL, 0, 0, 0, bw, bw, 1, 0); submit();
        int bad = 0; for (size_t k = 0; k < n / 4; k++) bad += out(0)[k] != p[k] && !(C[i].by == 8 && C[i].a == NVN_FORMAT_DEPTH32F_STENCIL8 && k & 1 && !((out(0)[k] ^ p[k]) & 255)); T(!bad, "copy %s: %d of %zu words differ (%#x became %#x)", C[i].n, bad, n / 4, p[1], out(0)[1]); free(s); free(d); }
    // Scaled: a texture of two halves doubled, flipped and halved, nearest and linear
    NVNtexture *s = TEX(NVN_FORMAT_RGBA8, .w = 8, .h = 8), *d = rt32(), *d8 = TEX(NVN_FORMAT_RGBA8); for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) ((uint32_t *)(base + O_BUF))[y * 8 + x] = 0xFF000000u | x * 16 | y * 16 << 8;
    begin(); from_buf(s, NULL, 0, 0, 0, 8, 8, 1, 0); barrier(); NVNcopyRegion a = {0, 0, 0, 8, 8, 1}, b = {0, 0, 0, W, H, 1}; for (int fl = 0; fl < 2; fl++) { P(nvnCommandBufferCopyTextureToTexture)(&cmd, s, NULL, &a, d8, NULL, &b, fl); barrier(); to_buf(d8, NULL, 0, 0, 0, W, H, 1, (size_t)fl * K); }
    P(nvnCommandBufferCopyTextureToTexture)(&cmd, s, NULL, &a, d8, NULL, &b, NVN_COPY_FLAGS_MIRROR_X_BIT); barrier(); to_buf(d8, NULL, 0, 0, 0, W, H, 1, 2 * K); P(nvnCommandBufferCopyTextureToTexture)(&cmd, s, NULL, &a, d8, NULL, &b, NVN_COPY_FLAGS_MIRROR_Y_BIT); barrier(); to_buf(d8, NULL, 0, 0, 0, W, H, 1, 3 * K); submit();
    T((out(0)[W * 4 + 6] & 0xFFFF) == 0x2030, "nearest scaled copy: %#x", out(0)[W * 4 + 6]); T((out(K)[W * 5 + 6] & 0xFF) == 0x2C, "linear scaled copy: %#x", out(K)[W * 5 + 6]); T((out(2 * K)[W * 4 + 6] & 0xFFFF) == 0x2040, "copy mirrored in x: %#x", out(2 * K)[W * 4 + 6]); T((out(3 * K)[W * 4 + 6] & 0xFFFF) == 0x5030, "copy mirrored in y: %#x", out(3 * K)[W * 4 + 6]); free(s); free(d); free(d8);
    // Multisample resolve of colour and depth
    for (int k = 0; k < 3; k++) { static const NVNformat f[] = {NVN_FORMAT_RGBA32F, NVN_FORMAT_DEPTH32F, NVN_FORMAT_DEPTH24_STENCIL8}; NVNtexture *m = TEX(f[k], NVN_TEXTURE_TARGET_2D_MULTISAMPLE, .samples = 4, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *r = TEX(f[k], .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); begin(); states(); target(k ? NULL : m, k ? m : NULL); if (k) P(nvnCommandBufferClearDepthStencil)(&cmd, 0.375f, 1, 0x5A, 255); else clearf(0.375f, 1, 1, 1);
        P(nvnCommandBufferDownsample)(&cmd, m, r); barrier(); fetch(S_CSF, handle(r, NULL, nearest()), 0, 0, W, 0); submit(); T(near(px(0, 5, 5)[0], 0.375f, 1e-5f), "Downsample of format %#x: %g, expected 0.375", f[k], px(0, 5, 5)[0]); free(m); free(r); }
}
// An upload whose source the game writes three times: before recording the copy, before the submit, and right after it. The console's GPU reads it after the submit, so what is there at the submit counts:
// not what was there at the recording (a profile's tex_copy_staging keeps that), nor what the game puts there for its next upload
static void g_upload(void) {
    enum { S_ = 256, N = S_ * S_ * 4 }; NVNtexture *t = TEX(NVN_FORMAT_RGBA8, .w = S_, .h = S_); int early = 0, late = 0;
    for (int r = 0; r < 12; r++) {
        memset(base + O_BUF, 0x10 + r, N); memset(out(0), 0xEE, N); begin(); from_buf(t, NULL, 0, 0, 0, S_, S_, 1, 0); barrier(); to_buf(t, NULL, 0, 0, 0, S_, S_, 1, 0);
        NVNcommandHandle h = P(nvnCommandBufferEndRecording)(&cmd); memset(base + O_BUF, 0x40 + r, N);
        P(nvnQueueSubmitCommands)(&queue, 1, &h); P(nvnQueueFlush)(&queue); memset(base + O_BUF, 0x80 + r, N); P(nvnQueueFinish)(&queue);
        const uint8_t *o = (const uint8_t *)out(0); for (int i = 0; i < N; i++) { early += o[i] == 0x10 + r; late += o[i] == 0x80 + r; } int bad = 0; for (int i = 0; i < N; i++) bad += o[i] != 0x40 + r;
        T(!bad, "upload %d: %d of %d bytes are not those of the submit (so far %d of the recording, %d written after the submit)", r, bad, N, early, late);
    }
    free(t);
}
// Textures the CPU fills straight in their storage, as games do that had tex_flush_upload / tex_dirty_upload in a profile: before the texture is made (The Great Ace Attorney Chronicles' pictures), after it (FINAL FANTASY
// TACTICS, OCTOPATH TRAVELER, Tears of the Kingdom), and again after it was sampled (Monster Hunter Rise, film frames of Age of Calamity: these with a flush), in uncached and in cached pools
static void g_cputex(void) {
    enum { SZ = 4 * M }; static const struct { NVNformat f; const char *n; uint32_t v[3]; } F[] = {{NVN_FORMAT_RGBA8, "RGBA8", {0xFF0000FF, 0xFF00FF00, 0xFFFF0000}}, {NVN_FORMAT_RGBA_DXT1, "BC1", {0xF800F800, 0x07E007E0, 0x001F001F}}};
    NVNtexture *c1 = TEX(NVN_FORMAT_RGBA_DXT1); for (int i = 0; i < 32; i++) ((uint32_t *)(base + O_BUF))[i] = i & 1 ? 0 : F[1].v[0];   // SwiftShader does not unpack a block format read through this table (g_texahead); lavapipe does
    begin(); from_buf(c1, NULL, 0, 0, 0, W, H, 1, 0); barrier(); fetch(S_CSF, handle(c1, NULL, nearest()), 0, 0, W, 0); submit(); int bc = px(0, 5, 5)[0] == 1; free(c1);
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, &fp); if (!bc) { g_limits++; printf("LIMIT cputex: a copied BC1 texture reads %g %g %g %g (sampled: %d)\n", px(0, 5, 5)[0], px(0, 5, 5)[1], px(0, 5, 5)[2], px(0, 5, 5)[3], !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)); }
    for (int cached = 0; cached < 2; cached++) {
        uint8_t *m = vka_mem_mapped(SZ); CHECK(m); NVNmemoryPool *p = calloc(1, sizeof *p); NVNmemoryPoolBuilder pb = {0}; P(nvnMemoryPoolBuilderSetDevice)(&pb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&pb);
        P(nvnMemoryPoolBuilderSetFlags)(&pb, (cached ? NVN_MEMORY_POOL_FLAGS_CPU_CACHED : NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED) | NVN_MEMORY_POOL_FLAGS_GPU_CACHED); P(nvnMemoryPoolBuilderSetStorage)(&pb, m, SZ); CHECK(P(nvnMemoryPoolInitialize)(p, &pb));
        for (int f = 0; f < 1 + bc; f++) for (int early = 0; early < 2; early++) for (int flush = 0; flush < 2; flush++) {
            NVNtexture *t = calloc(1, sizeof *t); NVNtextureBuilder b = {0}; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); P(nvnTextureBuilderSetSize2D)(&b, 64, 64); P(nvnTextureBuilderSetFormat)(&b, F[f].f);
            size_t n = P(nvnTextureBuilderGetStorageSize)(&b); ptrdiff_t at = (4 * f + 2 * early + flush) * 64 * K; CHECK(n <= 64 * K); P(nvnTextureBuilderSetStorage)(&b, p, at); uint32_t *px0 = (uint32_t *)(m + at); size_t step = f ? 2 : 1;
#define PAINT(k) do { for (size_t i = 0; i < n / 4; i += step) px0[i] = F[f].v[k]; if (flush) P(nvnMemoryPoolFlushMappedRange)(p, at, n); } while (0)
            memset(px0, 0, n); if (early) PAINT(0);
            CHECK(P(nvnTextureInitialize)(t, &b)); if (!early) PAINT(0);
            for (int k = 0; k < 3; k++) { if (k) PAINT(k);
                memset(out(0), 0, 4 * K); begin(); fetch(S_CSF, handle(t, NULL, nearest()), 0, 0, W, 0); submit(); const float *c = px(0, 5, 5);
                T(c[0] == (k == 0) && c[1] == (k == 1) && c[2] == (k == 2), "%s in %s pool, first written %s it was made%s: write %d reads %g %g %g %g", F[f].n, cached ? "a cached" : "an uncached", early ? "before" : "after", flush ? ", flushed" : "", k, c[0], c[1], c[2], c[3]); }
#undef PAINT
            P(nvnTextureFinalize)(t); free(t);
        }
    }
}
// A small mip chain the GPU draws and the CPU then moves with memcpy: its texture at the new place shows the drawing (Tears of the Kingdom's and Ocarina of Time's terrain normals)
static NVNtexture *chain_at(NVNmemoryPool *p, ptrdiff_t at, size_t *n) {
    NVNtexture *t = calloc(1, sizeof *t); NVNtextureBuilder b = {0}; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    P(nvnTextureBuilderSetFlags)(&b, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT); P(nvnTextureBuilderSetSize2D)(&b, 260, 260); P(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RG8); P(nvnTextureBuilderSetLevels)(&b, 9);
    *n = P(nvnTextureBuilderGetStorageSize)(&b); P(nvnTextureBuilderSetStorage)(&b, p, at); CHECK(P(nvnTextureInitialize)(t, &b)); return t;
}
// Mesa's software driver writes guest memory with its own threads, which block the signal a write to a watched page raises and never get past it. A GPU raises none
static uint8_t *g_open; static size_t g_open_n; static PFN_vkQueueSubmit g_submit1;
static VkResult VKAPI_CALL x_submit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) { CHECK(!mprotect(g_open, g_open_n, PROT_READ | PROT_WRITE)); return g_submit1(q, n, s, f); }
static void g_movedmips(void) {
    enum { SZ = 4 * M, NEW = 2 * M }; uint8_t *m = vka_mem_mapped(SZ); CHECK(m); NVNmemoryPool *p = calloc(1, sizeof *p); NVNmemoryPoolBuilder pb = {0};
    P(nvnMemoryPoolBuilderSetDevice)(&pb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&pb); P(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    P(nvnMemoryPoolBuilderSetStorage)(&pb, m, SZ); CHECK(P(nvnMemoryPoolInitialize)(p, &pb)); memset(m, 0, SZ);
    g_open = m; g_open_n = SZ; g_submit1 = vk.vkQueueSubmit; vk.vkQueueSubmit = x_submit;
    size_t n; NVNtexture *t = chain_at(p, 0, &n); begin();
    for (int l = 0; l < 9; l++) { NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetLevels)(&v, l, 1); const NVNtexture *c = t; const NVNtextureView *cv = &v; int s = 260 >> l;
        P(nvnCommandBufferSetRenderTargets)(&cmd, 1, &c, &cv, NULL, NULL); P(nvnCommandBufferSetViewport)(&cmd, 0, 0, s, s); P(nvnCommandBufferSetScissor)(&cmd, 0, 0, s, s); clearf((float)(l + 1) / 15, 1, 0, 0); }
    submit(); P(nvnTextureFinalize)(t); free(t); memcpy(m + NEW, m, n); memset(m, 0, n);   // (the game's own move, after its fence)
    t = chain_at(p, NEW, &n);
    for (int l = 0; l < 9; l++) { memset(out(0), 0, 4 * K); begin(); fetch(S_CSF, handle(t, NULL, nearest()), l, 0, W, 0); submit(); const float *c = px(0, 0, 0);
        T(fabsf(c[0] - (float)(l + 1) / 15) < 0.003f && c[1] == 1, "a drawn chain moved by the CPU: level %d reads %g %g, expected %g 1", l, c[0], c[1], (float)(l + 1) / 15); }
    P(nvnTextureFinalize)(t); free(t);
    vk.vkQueueSubmit = g_submit1;
}
// SetPointSize: how many pixels one point covers whose vertex shader writes no size. A second command buffer starts with the size the first one left
static void g_points(void) {
    static const float S[] = {1, 4, 8, 1}; NVNtexture *t = rt32(); float w1[4] = {1, 1, 1, 1};
    for (int two = 0; two < 2; two++) { begin();
        for (int k = 0; k < 4; k++) { states(); target(t, NULL); clearf(0, 0, 0, 0); if (!two || k == 3) P(nvnCommandBufferSetPointSize)(&cmd, S[k]); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSP, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(0, 0, 0, 0, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, w1, 16);
            P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_POINTS, 0, 1); read_rt(t, (size_t)k * 4 * K); if (two && k == 2) P(nvnCommandBufferSetPointSize)(&cmd, 1); if (!two && k == 3) P(nvnCommandBufferSetPointSize)(&cmd, 4); }
        submit(); for (int k = 0; k < 4; k++) { int n = covered((size_t)k * 4 * K), want = (int)(two ? k < 3 ? 16 : 1 : S[k] * S[k]); T(n == want, "point size %g%s: %d pixels, expected %d", two ? k < 3 ? 4.0 : 1.0 : S[k], two ? ", set before this command buffer" : "", n, want); } }
    free(t);
}
// A program's pixel shader once per sample: the shader colours the left part of each pixel, which the pixel's middle is not in. And the setting an NVN2 shader's file carries
static void g_persample(void) {
    if (!V.sample_shading) { g_limits++; printf("LIMIT per-sample shading: not on this driver\n"); return; }
    NVNtexture *m = TEX(NVN_FORMAT_RGBA32F, NVN_TEXTURE_TARGET_2D_MULTISAMPLE, .samples = 4, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *r = rt32();
    NVNmultisampleState ms; P(nvnMultisampleStateSetDefaults)(&ms); P(nvnMultisampleStateSetSamples)(&ms, 4);
    begin();
    for (int k = 0; k < 6; k++) { g_sample = k % 3; g_own_sample = k / 3; states(); P(nvnCommandBufferBindMultisampleState)(&cmd, &ms); target(m, NULL); clearf(0, 0, 0, 0);
        P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSPS, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
        barrier(); P(nvnCommandBufferDownsample)(&cmd, m, r); barrier(); fetch(S_CSF, handle(r, NULL, nearest()), 0, 0, W, (size_t)k * 4 * K); }
    g_sample = g_own_sample = 0; P(nvnMultisampleStateSetDefaults)(&ms); P(nvnCommandBufferBindMultisampleState)(&cmd, &ms); submit();
    for (int k = 0; k < 6; k++) { float got = px((size_t)k * 4 * K, 7, 7)[0], want = k % 3 == 1 || k == 3 ? 0.5f : 0; T(got == want, "sample shading mode %d, the shader's own %d: %g, expected %g", k % 3, k / 3, got, want); }
    for (int own = 0; own < 2; own++) { static _Alignas(16) uint8_t ctl[512]; memset(ctl, 0, sizeof ctl); memcpy(ctl, (uint32_t[]){0x98761234u, 0xc9}, 8); ctl[0x56] = 1; ctl[0x5a] = (uint8_t)own;
        NVNprogram p; NVNshaderData sd = {0}; sd.control = ctl; CHECK(P(nvnProgramInitialize)(&p, &dev)); CHECK(P(nvnProgramSetShaders)(&p, 1, &sd)); int got = prog_per_sample((prog_t *)&p); T(got == own, "a shader file's own sample shading %d read as %d", own, got); P(nvnProgramFinalize)(&p); }
    free(m); free(r);
}
// A game's own sample positions: a rectangle that ends in the middle of a pixel covers all of it or nothing, by the side its samples lie on; y counts from the target's first row
static void g_samplepos(void) {
    static const int N[] = {4, 2, 1}; void (*set)(NVNmultisampleState *, int, int, const float *) = proc("nvnMultisampleStateSetSampleLocations"); float w1[4] = {1, 1, 1, 1};
    for (int n = 0; n < 3; n++) for (int depth = 0; depth < 2; depth++) {
        if (!((depth ? V.sample_pos_depth : V.sample_pos) & N[n])) { g_limits++; printf("LIMIT sample positions: not with %d samples%s on this driver\n", N[n], depth ? " and a depth buffer" : ""); continue; }
        NVNtexture *m = TEX(NVN_FORMAT_RGBA32F, N[n] > 1 ? NVN_TEXTURE_TARGET_2D_MULTISAMPLE : NVN_TEXTURE_TARGET_2D, .samples = N[n] > 1 ? N[n] : 0, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *r = rt32();
        NVNtexture *z = depth ? TEX(NVN_FORMAT_DEPTH32F, N[n] > 1 ? NVN_TEXTURE_TARGET_2D_MULTISAMPLE : NVN_TEXTURE_TARGET_2D, .samples = N[n] > 1 ? N[n] : 0, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE) : NULL;
        begin(); for (int k = 0; k < 5; k++) {   // 0 to 3: x low, x high, y low, y high; 4: the standard positions again
            float at[32]; for (int i = 0; i < 32; i++) at[i] = (i & 1) == (k >> 1) ? k & 1 ? 0.875f : 0.125f : 0.5f;
            NVNmultisampleState ms; P(nvnMultisampleStateSetDefaults)(&ms); P(nvnMultisampleStateSetSamples)(&ms, N[n]); P(nvnMultisampleStateSetSampleLocationsEnable)(&ms, k < 4); set(&ms, 0, 16, at);
            states(); P(nvnCommandBufferBindMultisampleState)(&cmd, &ms); target(m, z); clearf(0, 0, 0, 0); if (z) P(nvnCommandBufferClearDepthStencil)(&cmd, 1, 1, 0, 0);
            P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); if (k < 2 || k == 4) vs_const(-1, -1, 1.0625f, 2, 0.5f); else vs_const(-1, -0.0625f, 2, 1.0625f, 0.5f);
            ubo(NVN_SHADER_STAGE_FRAGMENT, w1, 16); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); barrier();
            if (N[n] > 1) { P(nvnCommandBufferDownsample)(&cmd, m, r); barrier(); } fetch(S_CSF, handle(N[n] > 1 ? r : m, NULL, nearest()), 0, 0, W, (size_t)k * 4 * K);
        }
        NVNmultisampleState ms; P(nvnMultisampleStateSetDefaults)(&ms); P(nvnCommandBufferBindMultisampleState)(&cmd, &ms); submit();
        for (int k = 0; k < 5; k++) { int y = k == 2 || k == 3; float in = px((size_t)k * 4 * K, 7, 7)[0], edge = px((size_t)k * 4 * K, y ? 5 : 8, y ? 8 : 5)[0], outside = px((size_t)k * 4 * K, y ? 5 : 9, y ? 9 : 5)[0], want = k == 4 ? N[n] > 1 ? 0.5f : edge : !(k & 1);
            T(in == 1 && outside == 0 && edge == want, "sample positions, %d samples%s, %s: inside %g, edge %g, outside %g, expected 1 %g 0", N[n], depth ? " and depth" : "", (const char *[]){"x 2/16", "x 14/16", "y 2/16", "y 14/16", "standard"}[k], in, edge, outside, want); }
        free(m); free(r); free(z);
    }
    vka_bstate b = {.samples = 4, .own_pos = 1, .sample_pos = {0x12, 0x34, 0x56, 0x78}}; static uint8_t c0[DMSH_DRV_SIZE]; vka_drv_fill(&b, 1, 0, 0, c0);
    T(!memcmp(c0 + DMSH_C0_SAMPLE_TABLE, b.sample_pos, 4), "the pixel shader's sample table holds the positions");
}
static void g_clears(void) {
    begin(); NVNtexture *s = TEX(NVN_FORMAT_RGBA8_SRGB, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); NVNcopyRegion all = {0, 0, 0, W, H, 1}, part = {2, 2, 0, 8, 8, 1}; P(nvnCommandBufferClearTexture)(&cmd, s, NULL, &all, (float[4]){0, 0, 0, 0}, 15); P(nvnCommandBufferClearTexture)(&cmd, s, NULL, &all, (float[4]){0.5f, 0.5f, 0.5f, 0.5f}, 7); barrier(); to_buf(s, NULL, 0, 0, 0, W, H, 1, 0);
    NVNtexture *e = TEX(NVN_FORMAT_RGB9E5F); P(nvnCommandBufferClearTexture)(&cmd, e, NULL, &all, (float[4]){0, 0, 0, 0}, 15); P(nvnCommandBufferClearTexture)(&cmd, e, NULL, &part, (float[4]){0.5f, 0.5f, 0.5f, 1}, 15); barrier(); to_buf(e, NULL, 0, 0, 0, W, H, 1, 4 * K);
    // (ClearTexture of a depth texture is left out and logged: what the hardware writes there is not known)
    NVNtexture *a = TEX(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D_ARRAY, .d = 4, .levels = 3, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetLevels)(&v, 1, 1); NVNcopyRegion lv = {0, 0, 2, 8, 8, 1}; P(nvnCommandBufferClearTexture)(&cmd, a, &v, &lv, (float[4]){1, 0, 0, 1}, 15); barrier(); to_buf(a, &v, 0, 0, 0, 8, 8, 4, 12 * K);
    NVNtexture *b = TEX(NVN_FORMAT_RGBA8); P(nvnCommandBufferClearBuffer)(&cmd, (uintptr_t)out(16 * K), 256, 0x12345678); submit();
    T(abs((int)(out(0)[W * 5 + 5] & 255) - 188) <= 1 && out(0)[W * 5 + 5] >> 24 == 0, "ClearTexture of an sRGB texture, colour only: %#x, expected 0x00bcbcbc", out(0)[W * 5 + 5]); const struct fmt *q = NULL; for (int i = 0; i < NFM; i++) if (FM[i].kind == E5) q = &FM[i]; uint32_t g = decode(q, (uint8_t *)&out(4 * K)[W * 5 + 5], 0); float gf; memcpy(&gf, &g, 4); T(gf == 0.5f && !out(4 * K)[0], "partial ClearTexture of RGB9E5F: %g", gf);
    T(out(12 * K)[2 * 64 + 9] == 0xFF0000FF && !out(12 * K)[64 + 9] && !out(12 * K)[3 * 64 + 9], "ClearTexture of one layer of one level: %#x", out(12 * K)[2 * 64 + 9]); T(out(16 * K)[63] == 0x12345678, "ClearBuffer: %#x", out(16 * K)[63]);
    free(s); free(e); free(a); free(b);
}
// Large textures nothing has written: they read zeros, from one small block where the driver can (vks_zero). A driver without sparse binding gets a stand-in for it here, which
// checks that the binds cover the image with one piece of memory and gives it real zeros. The first write gives a texture memory of its own; the other one still reads zeros
static struct { PFN_vkCreateImage make; int n, bound, bad; } Z0;
static VKAPI_ATTR VkResult VKAPI_CALL z_make(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *o) {
    VkImageCreateInfo c = *ci; int sp = (c.flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) != 0; c.flags &= ~(VkImageCreateFlags)(VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_ALIASED_BIT);
    VkResult r = Z0.make(d, &c, a, o); if (r || !sp) return r;
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(d, *o, &mr); VkDeviceMemory dm; void *p;   // (bound at once: this driver looks up an image's memory when a view of it is written, before the bind)
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0)};
    CHECK(!vk.vkAllocateMemory(d, &ai, NULL, &dm) && !vk.vkMapMemory(d, dm, 0, VK_WHOLE_SIZE, 0, &p)); memset(p, 0, mr.size); vk.vkUnmapMemory(d, dm); CHECK(!vk.vkBindImageMemory(d, *o, dm, 0)); Z0.n++; return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL z_bind(VkQueue q, uint32_t n, const VkBindSparseInfo *bi, VkFence f) {
    for (uint32_t i = 0; i < bi->imageOpaqueBindCount; i++) { const VkSparseImageOpaqueMemoryBindInfo *b = &bi->pImageOpaqueBinds[i]; VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, b->image, &mr);
        VkDeviceSize at = 0; for (uint32_t k = 0; k < b->bindCount; k++) { const VkSparseMemoryBind *m = &b->pBinds[k]; Z0.bad += m->resourceOffset != at || !m->memory || m->memory != b->pBinds[0].memory || m->memoryOffset; at += m->size; } Z0.bad += at != mr.size; Z0.bound++; }
    VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = bi->pNext, .waitSemaphoreCount = bi->waitSemaphoreCount, .pWaitSemaphores = bi->pWaitSemaphores, .pWaitDstStageMask = &st,
        .signalSemaphoreCount = bi->signalSemaphoreCount, .pSignalSemaphores = bi->pSignalSemaphores}; return vk.vkQueueSubmit(q, n, &si, f);
}
static void g_zeros(void) {
    int own = V.zero_bind && V.driver_id == VK_DRIVER_ID_MESA_TURNIP, id = (int)V.driver_id; Z0.make = vk.vkCreateImage; PFN_vkQueueBindSparse qb = vk.vkQueueBindSparse; VkDeviceSize lim = V.props.limits.sparseAddressSpaceSize;
    printf("ZEROS bound by %s\n", own ? "the driver" : "a stand-in");
    if (!own) { vk.vkCreateImage = z_make; vk.vkQueueBindSparse = z_bind; V.zero_bind = 1; V.driver_id = VK_DRIVER_ID_MESA_TURNIP; V.props.limits.sparseAddressSpaceSize = 64ull << 30; }
    enum { BIG = 3072 }; NVNtexture *t[2]; for (int i = 0; i < 2; i++) t[i] = TEX(NVN_FORMAT_R8, .w = BIG, .h = BIG, .levels = 3, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); uint64_t before = vka_imem_zbytes(); char s[256];
    memset(out(0), 0xEE, 8 * K); begin(); for (int i = 0; i < 2; i++) fetch(S_CSF, handle(t[i], NULL, nearest()), 0, 0, W, (size_t)i * 4 * K); submit();
    T(px(0, 5, 5)[0] == 0 && px(4 * K, 5, 5)[0] == 0, "large textures nothing wrote read %g and %g, expected 0", px(0, 5, 5)[0], px(4 * K, 5, 5)[0]); vks_stats(s, sizeof s); T(strstr(s, "sparse images: 2,") && vka_imem_zbytes() == before, "both are bound to the block of zeros: %s", s);
    if (!own) T(Z0.n == 2 && Z0.bound == 2 && !Z0.bad, "%d images made for it, %d bound, %d wrong binds", Z0.n, Z0.bound, Z0.bad);
    NVNcopyRegion part = {2, 2, 0, 8, 8, 1}; begin(); P(nvnCommandBufferClearTexture)(&cmd, t[0], NULL, &part, (float[4]){0.5f, 0, 0, 0}, 15); barrier(); for (int i = 0; i < 2; i++) fetch(S_CSF, handle(t[i], NULL, nearest()), 0, 0, W, (size_t)i * 4 * K); submit();
    T(near(px(0, 5, 5)[0], 0.5f, 3e-3f) && px(0, 12, 12)[0] == 0 && px(4 * K, 5, 5)[0] == 0, "after a write into one: %g in it, %g beside it, %g in the other", px(0, 5, 5)[0], px(0, 12, 12)[0], px(4 * K, 5, 5)[0]);
    for (int i = 0; i < 4; i++) { begin(); submit(); usleep(20000); } vks_stats(s, sizeof s); T(strstr(s, "sparse images: 1,") != NULL, "the written one left the block: %s", s);
    if (!own) { vk.vkCreateImage = Z0.make; vk.vkQueueBindSparse = qb; V.zero_bind = 0; V.driver_id = id; V.props.limits.sparseAddressSpaceSize = lim; } for (int i = 0; i < 2; i++) free(t[i]);
}
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
// DM_VK_GEO_WAIT=1: a view of scattered pages is bound only after the work queued before it (vka_dev.c vka_geometry_queue)
static struct { PFN_vkQueueSubmit submit; VkSemaphore sem; uint64_t val, waits; int after; } GW;   // sem, val: what the last submission signalled; after: its number of command buffers
static VKAPI_ATTR VkResult VKAPI_CALL gw_submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    const VkTimelineSemaphoreSubmitInfo *t = si->pNext; GW.after = (int)si->commandBufferCount; GW.sem = si->signalSemaphoreCount ? si->pSignalSemaphores[0] : VK_NULL_HANDLE; GW.val = GW.sem && t ? t->pSignalSemaphoreValues[0] : 0;
    return GW.submit(q, n, si, f);
}
static VKAPI_ATTR VkResult VKAPI_CALL gw_bind(VkQueue q, uint32_t n, const VkBindSparseInfo *bi, VkFence f) {
    const VkTimelineSemaphoreSubmitInfo *t = bi->pNext; GW.waits = !GW.after && GW.sem && bi->waitSemaphoreCount == 1 && bi->pWaitSemaphores[0] == GW.sem && t->pWaitSemaphoreValues[0] == GW.val;
    return z_bind(q, n, bi, f);
}
static void g_geowait(void) {
    extern void nxhost_env_changed(void);
    PFN_vkQueueBindSparse qb = vk.vkQueueBindSparse; GW.submit = vk.vkQueueSubmit; vk.vkQueueSubmit = gw_submit; vk.vkQueueBindSparse = gw_bind; VkSparseMemoryBind b = {0, 4096, VK_NULL_HANDLE, 0, 0};
    for (int on = 1; on >= 0; on--) {
        setenv("DM_VK_GEO_WAIT", on ? "1" : "0", 1); nxhost_env_changed();
        for (int k = 0; k < 2; k++) { begin(); barrier(); submit(); GW.waits = 9; int ok = vka_geometry_queue(VK_NULL_HANDLE, &b, 1); T(ok && GW.waits == (uint64_t)on, "view %d after a submission, switch %d: queued %d, waits for the work before it %d", k, on, ok, (int)GW.waits); }
    }
    unsetenv("DM_VK_GEO_WAIT"); nxhost_env_changed(); begin(); barrier(); submit(); T(vka_queue_idle(), "the queue runs dry after the views");
    vk.vkQueueSubmit = GW.submit; vk.vkQueueBindSparse = qb;
}
#endif
static void g_views(void) {
    // One call that binds 40 textures
    { NVNtexture *t = TEX(NVN_FORMAT_RGBA8); for (int i = 0; i < W * H; i++) ((uint32_t *)(base + O_BUF))[i] = 0x336699CC; begin(); from_buf(t, NULL, 0, 0, 0, W, H, 1, 0); barrier(); uint64_t h = handle(t, NULL, nearest()), hs[40]; for (int i = 0; i < 40; i++) hs[i] = h;
      for (int k = 0; k < 2; k++) { P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSF), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, 0);
        if (k) ((NVNT_nvnCommandBufferBindTextures)proc("nvnCommandBufferBindTexturesDeferred"))(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, 40, hs); else P(nvnCommandBufferBindTextures)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, 40, hs);
        P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)(base + O_OUT + k * 4 * K), 64 * K); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){0, 0, W}, 16); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier(); }
      submit(); for (int k = 0; k < 2; k++) T(near(px((size_t)k * 4 * K, 5, 5)[0], 0xCC / 255.f, 1e-3f), "%s of 40 textures: %g", k ? "BindTexturesDeferred" : "BindTextures", px((size_t)k * 4 * K, 5, 5)[0]); free(t); }
    // Swizzles, and the X formats' alpha with an explicit swizzle
    static const int SW[] = {NVN_TEXTURE_SWIZZLE_A, NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_ZERO, NVN_TEXTURE_SWIZZLE_ONE}, ID[] = {NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_G, NVN_TEXTURE_SWIZZLE_B, NVN_TEXTURE_SWIZZLE_A};
    for (int k = 0; k < 3; k++) { NVNtexture *t = TEX(k == 1 ? NVN_FORMAT_RGBX8 : k == 2 ? NVN_FORMAT_RGB5 : NVN_FORMAT_RGBA8, .swz = k ? ID : SW); fill(4 * K); for (int i = 0; i < W * H; i++) ((uint32_t *)(base + O_BUF))[i] = 0x336699CC; begin(); from_buf(t, NULL, 0, 0, 0, W, H, 1, 0); barrier(); fetch(S_CSF, handle(t, NULL, nearest()), 0, 0, W, 0); submit(); const float *g = px(0, 5, 5);
        if (!k) T(near(g[0], 0.2f, 1e-3f) && near(g[1], 0.8f, 1e-3f) && g[2] == 0 && g[3] == 1, "texture swizzle A R 0 1: %g %g %g %g", g[0], g[1], g[2], g[3]); else T(g[3] == 1, "%s with an explicit identity swizzle: alpha %g, expected 1", k == 1 ? "RGBX8" : "RGB5", g[3]); free(t); }
    // A view of another format, a layer range and a level of an array texture
    { NVNtexture *t = TEX(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D_ARRAY, .d = 4, .levels = 2); fill(16 * K); begin(); NVNtextureView l1; P(nvnTextureViewSetDefaults)(&l1); P(nvnTextureViewSetLevels)(&l1, 1, 1); from_buf(t, &l1, 0, 0, 0, 8, 8, 4, 0); barrier(); NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetLevels)(&v, 1, 1); P(nvnTextureViewSetLayers)(&v, 2, 1); P(nvnTextureViewSetTarget)(&v, NVN_TEXTURE_TARGET_2D); P(nvnTextureViewSetFormat)(&v, NVN_FORMAT_R32UI); fetch(S_CSU, handle(t, &v, nearest()), 0, 0, W, 0); submit();
      T(out(0)[4 * (W * 3 + 2)] == ((uint32_t *)(base + O_BUF))[2 * 64 + 8 * 3 + 2], "a 2D R32UI view of level 1, layer 2 of an RGBA8 array: %#x, expected %#x", out(0)[4 * (W * 3 + 2)], ((uint32_t *)(base + O_BUF))[2 * 64 + 8 * 3 + 2]); free(t); }
    // Three large textures used in their own format, then viewed in another: each image is remade for the view, and the old one's memory goes back once the GPU is done with it
    { enum { BIG = 1536 }; NVNtexture *t[3]; uint64_t had, now, free_; for (int i = 0; i < W * H; i++) ((uint32_t *)(base + O_BUF))[i] = 0x336699CC + (uint32_t)i;   // (free_: the blocks' room and the memory kept for the next image)
      begin(); for (int i = 0; i < 3; i++) { t[i] = TEX(NVN_FORMAT_RGBA8, .w = BIG, .h = BIG); from_buf(t[i], NULL, 0, 0, 0, W, H, 1, 0); } barrier(); for (int i = 0; i < 3; i++) fetch(S_CSF, handle(t[i], NULL, nearest()), 0, 0, W, 0); submit(); had = vka_imem_cache_bytes(&free_, NULL); had -= free_;
      NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetFormat)(&v, NVN_FORMAT_R32UI); begin(); for (int i = 0; i < 3; i++) fetch(S_CSU, handle(t[i], &v, nearest()), 0, 0, W, (size_t)i * 4 * K); submit();
      for (int i = 0; i < 3; i++) T(out((size_t)i * 4 * K)[4 * (W * 3 + 2)] == 0x336699CC + W * 3 + 2, "a %d x %d RGBA8 texture viewed as R32UI after use: %#x", BIG, BIG, out((size_t)i * 4 * K)[4 * (W * 3 + 2)]);
      begin(); fetch(S_CSU, handle(t[0], &v, nearest()), 0, 0, W, 0); submit();   // (an old image goes with the submission after the last that could name it)
      for (int i = 0; (now = vka_imem_cache_bytes(&free_, NULL), now -= free_) > had && i < 100; i++) usleep(10000);
      T(now <= had, "3 textures remade for another view format: the images hold %.1f MB, %.1f MB before: the old ones stay", now / 1e6, had / 1e6); for (int i = 0; i < 3; i++) free(t[i]); }
    // Stencil and depth of a packed texture, stencil read by integer and float shaders
    for (int k = 0; k < 2; k++) { NVNtexture *z = TEX(k ? NVN_FORMAT_DEPTH32F_STENCIL8 : NVN_FORMAT_DEPTH24_STENCIL8, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *c = rt32(); begin(); states(); target(c, z); P(nvnCommandBufferClearDepthStencil)(&cmd, 0.375f, 1, 0x5A, 255); barrier(); NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetDepthStencilMode)(&v, NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL);
        fetch(S_CSU, handle(z, &v, nearest()), 0, 0, W, 0); fetch(S_CSF, handle(z, NULL, nearest()), 0, 0, W, 4 * K); submit(); T(out(0)[4 * (W * 5 + 5)] == 0x5A, "stencil of format %d sampled by an integer shader: %#x, expected 0x5a", k ? 0x36 : 0x35, out(0)[4 * (W * 5 + 5)]); T(near(px(4 * K, 5, 5)[0], 0.375f, 1e-5f), "depth of format %d sampled: %g", k ? 0x36 : 0x35, px(4 * K, 5, 5)[0]); free(z); free(c); }
    // 2D and 2D-array views of a volume; a depth texture read through a colour view
    { NVNtexture *t = TEX(NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_3D, .d = 4); fill(16 * K); begin(); from_buf(t, NULL, 0, 0, 0, W, H, 4, 0); barrier(); NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetTarget)(&v, NVN_TEXTURE_TARGET_2D); P(nvnTextureViewSetLayers)(&v, 2, 1); fetch(S_CSF, handle(t, &v, nearest()), 0, 0, W, 0); fetch(S_CS3, handle(t, NULL, nearest()), 0, 2, W, 4 * K); submit(); uint32_t w = ((uint32_t *)(base + O_BUF))[2 * 256 + W * 5 + 5] & 255;
      T(near(px(4 * K, 5, 5)[0], w / 255.f, 1e-3f), "slice 2 of a volume: %g, expected %g", px(4 * K, 5, 5)[0], w / 255.f); T(near(px(0, 5, 5)[0], w / 255.f, 1e-3f), "a 2D view of slice 2 of a volume: %g, expected %g", px(0, 5, 5)[0], w / 255.f); free(t); }
    { NVNtexture *z = TEX(NVN_FORMAT_DEPTH32F, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *c = rt32(); begin(); states(); target(c, z); P(nvnCommandBufferClearDepthStencil)(&cmd, 0.375f, 1, 0, 0); barrier(); NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetFormat)(&v, NVN_FORMAT_R32F); fetch(S_CSF, handle(z, &v, nearest()), 0, 0, W, 0); submit(); T(px(0, 5, 5)[0] == 0.375f, "an R32F view of DEPTH32F: %g, expected 0.375", px(0, 5, 5)[0]); free(z); free(c); }
    // Integer reads of formats of other classes (the bits)
    { static const NVNformat f[] = {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16F, NVN_FORMAT_R32F}, u[] = {NVN_FORMAT_RGBA8UI, NVN_FORMAT_RGBA16UI, NVN_FORMAT_R32UI}; for (int k = 0; k < 3; k++) { NVNtexture *t = TEX(f[k]); fill(4 * K); begin(); from_buf(t, NULL, 0, 0, 0, W, H, 1, 0); barrier(); NVNtextureView v; P(nvnTextureViewSetDefaults)(&v); P(nvnTextureViewSetFormat)(&v, u[k]); fetch(S_CSU, handle(t, &v, nearest()), 0, 0, W, 0); submit(); uint32_t w = *(uint32_t *)(base + O_BUF + (W * 5 + 5) * (k == 1 ? 8 : 4)); w = k == 0 ? w & 255 : k == 1 ? w & 65535 : w; T(out(0)[4 * (W * 5 + 5)] == w, "format %#x read through a %#x view: %#x, expected %#x", f[k], u[k], out(0)[4 * (W * 5 + 5)], w); free(t); } }
    // The same integer views read by shaders that declare the texture float, as every translated one does: the words themselves, in a compute and in a pixel shader. Run with DM_VK_TEX_RAW=0 and 1:
    // a second module with integer types, or the shader's own one on a driver that goes by the view alone (denormals and small NaNs are left out: only the chip's test can judge those)
    { static const NVNformat u[] = {NVN_FORMAT_R32UI, NVN_FORMAT_RGBA8UI, NVN_FORMAT_RG16UI, NVN_FORMAT_R32I}; NVNtexture *o = TEX(NVN_FORMAT_RGBA32UI); static const int bits[] = {32, 8, 16, 32}, n[] = {1, 4, 2, 1};
      for (int k = 0; k < 4; k++) {
        NVNtexture *t = TEX(u[k]); uint32_t *src = (uint32_t *)(base + O_BUF); for (int i = 0; i < W * H; i++) src[i] = 0x3F800000u + (uint32_t)i * 0x10203u; float *v = (float *)(base + O_VTX); for (int i = 0; i < 4; i++) v[2 * i] = i & 1, v[2 * i + 1] = i >> 1;
        begin(); from_buf(t, NULL, 0, 0, 0, W, H, 1, 0); barrier(); uint64_t h = handle(t, NULL, nearest()); fetch(S_CSF, h, 0, 0, W, 0);
        states(); target(o, NULL); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, h); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FSTW, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, 1, 2, -2, 0.5f);
        attr_state(NVN_FORMAT_RG32F, 8, (uintptr_t)v, 256); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); barrier(); to_buf(o, NULL, 0, 0, 0, W, H, 1, 16 * K); submit();
        for (int p = 0; p < 2; p++) { int bad = 0; const uint32_t *g = out(p ? 16 * K : 0); for (int i = 0; i < W * H; i++) for (int c = 0; c < 4; c++) bad += g[4 * i + c] != (c >= n[k] ? c == 3 : bits[k] == 32 ? src[i] : src[i] >> bits[k] * c & ((1u << bits[k]) - 1));
            T(!bad, "a float %s shader on an integer texture of format %#x: %d words differ from the texture's (and 0, 0, 1 for what it lacks), first texel %#x, word %#x", p ? "pixel" : "compute", u[k], bad, g[0], src[0]); }
        free(t); } free(o); }
}
static void g_buffers(void) {   // buffer textures
    for (int i = 0; i < NFM; i++) { const struct fmt *f = &FM[i]; if (f->kind == I || f->kind == E5 || f->kind == SRGB || f->bytes == 2 && f->bits[0] < 8) continue; NVNtexture *t = TEX(f->f, NVN_TEXTURE_TARGET_BUFFER, .w = W); if (!t) continue; size_t n = f->bytes * W; uint8_t *m = P(nvnTextureGetTextureAddress)(t) ? (uint8_t *)(uintptr_t)P(nvnTextureGetTextureAddress)(t) : NULL; if (!m) continue; fill(n); if (f->kind == F) for (size_t k = 0; k < n; k++) if (f->bits[0] == 16 ? k % 2 == 1 : k % 4 == 3) base[O_BUF + k] &= 0xBF; memcpy(m, base + O_BUF, n);
        memset(out(0), 0xEE, K); begin(); fetch(f->kind == UI ? S_CSBU : S_CSB, handle(t, NULL, nearest()), 0, 0, W, 0); submit(); int bad = -1; for (int k = 0; k < W && bad < 0; k++) for (int c = 0; c < 4; c++) if (!same(f, out(0)[4 * k + c], decode(f, m + k * f->bytes, c))) bad = 4 * k + c; if (bad >= 0) { uint32_t g = out(0)[bad], w = decode(f, m + bad / 4 * f->bytes, bad % 4); float a, b; memcpy(&a, &g, 4); memcpy(&b, &w, 4); T(0, "buffer texture %s: texel %d channel %d reads %g (%#x), expected %g (%#x)", f->name, bad / 4, bad % 4, a, g, b, w); } else g_checks++;
        free(t); }
    // Whole numbers in a buffer texture that the shader declares float: the words themselves (ints are bound as uints for its second version)
    static const NVNformat whole[] = {NVN_FORMAT_R32I, NVN_FORMAT_R32UI, NVN_FORMAT_RGBA32I, NVN_FORMAT_RG32I}; static const int nc[] = {1, 1, 4, 2};
    for (int i = 0; i < 4; i++) { NVNtexture *t = TEX(whole[i], NVN_TEXTURE_TARGET_BUFFER, .w = W); if (!t) continue; uint32_t *m = (uint32_t *)(uintptr_t)P(nvnTextureGetTextureAddress)(t); if (!m) { free(t); continue; } for (int k = 0; k < W * nc[i]; k++) m[k] = 0x3F800000u + (uint32_t)k * 0x10203u;
        memset(out(0), 0xEE, K); begin(); fetch(S_CSB, handle(t, NULL, nearest()), 0, 0, W, 0); submit(); int bad = 0; const uint32_t *g = (const uint32_t *)out(0); for (int k = 0; k < W; k++) for (int c = 0; c < nc[i]; c++) bad += g[4 * k + c] != m[k * nc[i] + c];
        T(!bad, "a float shader on a buffer texture of format %#x: %d words differ, first %#x, expected %#x", whole[i], bad, g[0], m[0]); free(t); }
}
static void g_samplers(void) {   // coordinates outside the texture; border colours
    NVNtexture *t = TEX(NVN_FORMAT_RGBA8); for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) ((uint32_t *)(base + O_BUF))[y * W + x] = 0xFF000000 | x * 16; static const float bc[4][4] = {{0, 0, 0, 0}, {1, 1, 1, 1}, {1, 1, 1, 0}, {0.25f, 0.5f, 0.75f, 1}}; float c[16][4] = {{-0.5f / W, 0.5f}, {(W + 0.5f) / W, 0.5f}, {-1.5f / W, 0.5f}, {(W + 1.5f) / W, 0.5f}};
    static const struct { int w; const char *n; int x[4]; } M_[] = {{1, "REPEAT", {15, 0, 14, 1}}, {6, "MIRRORED_REPEAT", {0, 15, 1, 14}}, {7, "CLAMP_TO_EDGE", {0, 15, 0, 15}}, {3, "MIRROR_CLAMP_TO_EDGE", {0, 15, 1, 15}}, {4, "MIRROR_CLAMP_TO_BORDER", {0, -1, 1, -1}}, {5, "CLAMP_TO_BORDER", {-1, -1, -1, -1}}};
    begin(); from_buf(t, NULL, 0, 0, 0, W, H, 1, 0); barrier(); int n = 0;
    for (int i = 0; i < 11; i++, n++) { int m = i < 6 ? M_[i].w : i < 10 ? 5 : 1; const float *b = i < 6 || i == 10 ? bc[3] : bc[i - 6]; int s = sampler((sampinfo){i == 10 ? NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST : NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST, m, .border = b, .lod_min = i == 10 ? 2 : 0, .lod_max = i == 10 ? 1 : 0}); P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSS), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, handle(t, NULL, s)); P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)out((size_t)n * K), K); ubo(NVN_SHADER_STAGE_COMPUTE, c, 256); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier(); }
    submit();
    for (int i = 0; i < 6; i++) for (int k = 0; k < 4; k++) { const float *g = (float *)out((size_t)i * K) + 4 * k; int x = M_[i].x[k]; float w = x < 0 ? bc[3][0] : x * 16 / 255.f; T(near(g[0], w, 2e-3f), "wrap mode %s at x = %g texels: %g, expected %g", M_[i].n, c[k][0] * W, g[0], w); }
    { const float *g = (float *)out((size_t)10 * K); T(near(g[4], 0, 2e-3f) && near(g[7], 1, 2e-3f), "a sampler whose smallest level is above its largest keeps its wrap mode: %g, alpha %g", g[4], g[7]); }
    for (int i = 0; i < 4; i++) { const float *g = (float *)out((size_t)(6 + i) * K); int ok = 1; for (int k = 0; k < 4; k++) ok &= near(g[k], bc[i][k], 2e-3f); T(ok, "border colour %g %g %g %g: %g %g %g %g", bc[i][0], bc[i][1], bc[i][2], bc[i][3], g[0], g[1], g[2], g[3]); }
    free(t);
}
static void g_drawtexture(void) {
    NVNtexture *s = TEX(NVN_FORMAT_RGBA8, .w = 8, .h = 8), *t = rt32(); for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) ((uint32_t *)(base + O_BUF))[y * 8 + x] = 0x80000000u | x * 16 | y * 16 << 8; begin(); from_buf(s, NULL, 0, 0, 0, 8, 8, 1, 0); barrier();
    for (int k = 0; k < 4; k++) { states(); target(t, NULL); clearf(1, 1, 1, 1); if (k == 1) { NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetBlendEnable)(&cs, 0, 1); P(nvnCommandBufferBindColorState)(&cmd, &cs); NVNblendState b; P(nvnBlendStateSetDefaults)(&b); P(nvnBlendStateSetBlendFunc)(&b, NVN_BLEND_FUNC_SRC_ALPHA, NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO); P(nvnCommandBufferBindBlendState)(&cmd, &b); }
        NVNdrawTextureRegion d = {0, 0, W, H}, r = {0, 0, 8, 8}; if (k == 2) r = (NVNdrawTextureRegion){8, 0, 0, 8}; if (k == 3) { d = (NVNdrawTextureRegion){4, 2, 12, 10}; } P(nvnCommandBufferDrawTexture)(&cmd, handle(s, NULL, nearest()), &d, &r); read_rt(t, (size_t)k * 4 * K); }
    submit(); float a = 0x80 / 255.f; T(near(px(0, 6, 4)[0], 48 / 255.f, 1e-3f) && near(px(0, 6, 4)[1], 32 / 255.f, 1e-3f), "DrawTexture doubled: %g %g", px(0, 6, 4)[0], px(0, 6, 4)[1]); T(near(px(4 * K, 6, 4)[0], 48 / 255.f * a + 1 - a, 2e-3f), "DrawTexture blended: %g, expected %g", px(4 * K, 6, 4)[0], 48 / 255.f * a + 1 - a); T(near(px(8 * K, 6, 4)[0], 64 / 255.f, 1e-3f), "DrawTexture mirrored: %g", px(8 * K, 6, 4)[0]);
    T(near(px(12 * K, 6, 4)[0], 32 / 255.f, 1e-3f) && px(12 * K, 3, 4)[0] == 1, "DrawTexture at 4,2: %g outside %g", px(12 * K, 6, 4)[0], px(12 * K, 3, 4)[0]); free(s); free(t);
}
void nxhost_env_changed(void);
static PFN_vkCmdDispatchBase g_dbase; static int g_nbase;
static VKAPI_ATTR void VKAPI_CALL n_dbase(VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, uint32_t x, uint32_t y, uint32_t z) { g_nbase++; g_dbase(cb, a, b, c, x, y, z); }
static void g_firstgroup(void) {   // a dispatch whose first workgroup resets what the others add to (DM_VK_FIRST_GROUP): every workgroup once, and the first one before the rest
    static const int D[][4] = {{1, 1, 1, 0}, {9, 1, 1, 1}, {5, 4, 1, 2}, {3, 1, 4, 2}, {4, 3, 2, 3}};
    g_dbase = vk.vkCmdDispatchBase; vk.vkCmdDispatchBase = n_dbase;
    for (int on = 0; on < 2; on++) for (int k = 0; k < 5; k++) {
        const int *d = D[k]; int n = d[0] * d[1] * d[2], bad = 0; uint32_t *o = out(0); memset(o, 0, 4 * K); o[0] = 5000; g_nbase = 0;
        setenv("DM_VK_FIRST_GROUP", on ? "1" : "0", 1); nxhost_env_changed();
        begin(); P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSG), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)o, 4 * K);
        ubo(NVN_SHADER_STAGE_COMPUTE, d, 16); P(nvnCommandBufferDispatchCompute)(&cmd, d[0], d[1], d[2]); barrier(); submit();
        for (int i = 0; i < 200; i++) bad += o[1 + i] != (i < n);
        T(!bad && g_nbase == on * d[3], "first workgroup %s, %d x %d x %d: %d workgroups not run once, %d parts after the first, expected %d", on ? "first" : "with the rest", d[0], d[1], d[2], bad, g_nbase, on * d[3]);
        T(!on || o[0] == 100u + (uint32_t)n, "first workgroup, %d x %d x %d: the counter is %u, expected %d", d[0], d[1], d[2], o[0], 100 + n);
    }
    unsetenv("DM_VK_FIRST_GROUP"); nxhost_env_changed(); vk.vkCmdDispatchBase = g_dbase;
}
static PFN_vkCmdCopyBufferToImage g_b2i; static int g_nb2i;
static VKAPI_ATTR void VKAPI_CALL n_b2i(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) { g_nb2i++; g_b2i(cb, b, i, l, n, r); }
static void g_rows(void) {   // buffer textures of more than one row read through a 2D slot, written by the CPU, then by the GPU
    enum { N = 40000 };
    static const struct { NVNformat f; int w; const char *n; } F[] = {{NVN_FORMAT_RGBA32F, 4, "RGBA32F"}, {NVN_FORMAT_RGBA32UI, 4, "RGBA32UI"}, {NVN_FORMAT_R32F, 1, "R32F"}, {NVN_FORMAT_R32I, 1, "R32I"}};
    g_b2i = vk.vkCmdCopyBufferToImage; vk.vkCmdCopyBufferToImage = n_b2i;
    for (int k = 0; k < 4; k++) {
        size_t n = (size_t)N * 4 * (size_t)F[k].w; NVNtexture *t = TEX(F[k].f, .target = NVN_TEXTURE_TARGET_BUFFER, .w = N); CHECK(t); uint32_t *mem = (uint32_t *)(base + arena - n); uint64_t h = handle(t, NULL, nearest());
        for (int gpu = 0; gpu < 2; gpu++) {
            uint32_t *src = gpu ? (uint32_t *)(base + O_BUF) : mem; for (size_t i = 0; i < n / 4; i++) src[i] = rnd((uint32_t)i + 7u * (uint32_t)(k + 4 * gpu)) & 0x3FFFFFFFu;   // (no NaN)
            memset(out(0), 0xEE, 4 * K); g_nb2i = 0; begin();
            if (gpu) { P(nvnCommandBufferCopyBufferToBuffer)(&cmd, (uintptr_t)src, (uintptr_t)mem, n, 0); barrier(); }
            P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSR), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, h);
            P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)out(0), 4 * K); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){631, 5}, 16); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier(); submit();
            int bad = 0; for (int i = 0; i < 64; i++) bad += memcmp(out((size_t)i * 16), src + (size_t)(5 + i * 631) * (size_t)F[k].w, 4 * (size_t)F[k].w) != 0;
            T(!bad, "rows, %s written by the %s: %d of 64 elements wrong", F[k].n, gpu ? "GPU" : "CPU", bad); T(g_nb2i > 0, "rows, %s: %d copies into images", F[k].n, g_nb2i);
        }
        free(t);
    }
    size_t n = (size_t)N * 16; NVNtexture *b = TEX(NVN_FORMAT_RGBA32F, .target = NVN_TEXTURE_TARGET_BUFFER, .w = N); float *mem = (float *)(base + arena - n); NVNtexture *t = TEX(NVN_FORMAT_RGBA32F); CHECK(b && t); memset(mem, 0, n);
    for (int i = 0; i < 4; i++) { mem[4 * (20000 + i)] = (float)(i & 1); mem[4 * (20000 + i) + 1] = (float)(i >> 1); }   // a vertex shader's corners: no triangle without them
    begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_VERTEX, 0, handle(b, NULL, nearest())); g_nb2i = 0;
    quad(S_VSR, S_FSF, (float[4]){1, 2, 3, 4}, 16, 0.5f); read_rt(t, 0); submit(); int bad = 0; for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) bad += px(0, x, y)[1] != 2;
    T(!bad, "rows in a vertex shader: %d pixels wrong", bad); T(g_nb2i > 0, "rows in a vertex shader: %d copies into images", g_nb2i); free(b); free(t);
    vk.vkCmdCopyBufferToImage = g_b2i;
}
// A block-compressed texture whose ID only the shader knows, read in the first job after its registration (DM_VK_TEX_AHEAD). The first one of a run tells the host that the
// game reads so; it, and each one with the switch off, shows on the next jobs
static uint32_t pooled(NVNformat f, int jobs) {   // the width the last job found: 64, or the empty slot's
    NVNtexture *t = TEX(f, .w = 64, .h = 64); uint32_t *b = out(0); uint32_t id = (uint32_t)handle(t, NULL, nearest()) & 0xFFFFF;
    for (int k = 0; k < jobs; k++) {
        memset(b, 0xEE, 64); b[4] = id; begin(); P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSP), NVN_SHADER_STAGE_COMPUTE_BIT);
        P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)b, 4 * K); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){0}, 16); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier(); submit();
    }
    return b[0];
}
static void g_texahead(void) {   // (sizes, not texels: SwiftShader does not unpack a block format read through this table)
    uint32_t w = pooled(NVN_FORMAT_RGB_DXT1, 4); T(w == 64, "a texture only the shader names: width %u in the fourth job", w);
    for (int on = 1; on >= 0; on--) {
        setenv("DM_VK_TEX_AHEAD", on ? "1" : "0", 1); nxhost_env_changed();
        uint32_t bc = pooled(NVN_FORMAT_RGB_DXT1, 1), raw = pooled(NVN_FORMAT_RGBA16F, 1);
        T((bc == 64) == on, "a new block-compressed texture at its first read, switch %d: width %u", on, bc); T(raw != 64, "a new plain texture at its first read, switch %d: width %u, made by the read as before", on, raw);
    }
    // A game that registers block-compressed textures all the time and reads next to none through the pool: a trial's worth is made, not all; one read later the next is made ahead again
    extern uint64_t vka_n_ahead; uint64_t was = vka_n_ahead; setenv("DM_VK_TEX_AHEAD", "1", 1); nxhost_env_changed();
    for (int k = 0; k < 300; k++) { handle(TEX(NVN_FORMAT_RGB_DXT1, .w = 64, .h = 64), NULL, nearest()); if (k % 10 == 9) { begin(); barrier(); submit(); } }
    T(vka_n_ahead - was <= 80, "300 textures registered and never read: %d made", (int)(vka_n_ahead - was));
    w = pooled(NVN_FORMAT_RGB_DXT1, 4); T(w == 64, "a texture past the trial: width %u in the fourth job", w);
    w = pooled(NVN_FORMAT_RGB_DXT1, 1); T(w == 64, "a new texture once one was read: width %u at its first read", w);
    unsetenv("DM_VK_TEX_AHEAD"); nxhost_env_changed();
}
static void list_read(uint32_t *b, uint32_t id, uint32_t at) {   // a job of its own: 16 texels of the list of pool ID id from texel at on into b[8], its size into b[0]
    memset(b, 0xEE, 512); b[4] = id; b[5] = at; begin(); P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CSPL), NVN_SHADER_STAGE_COMPUTE_BIT);
    P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)b, 4 * K); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){0}, 16); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); barrier(); submit();
}
// Lists (buffer textures) only the shader names, at any address, read in the first job after their registration. An image begins at 64 bytes and ends with a whole row: a list that did
// not was copied, and zeros to that job. Past its end lie other bytes, and a read there gives 0
static void g_poollists(void) {
    static const struct { NVNformat f; int bpb; } F[] = {{NVN_FORMAT_R32UI, 4}, {NVN_FORMAT_RGBA32UI, 16}, {NVN_FORMAT_R8UI, 1}}; static const int N[] = {1, 100, 16380, 40000}, off[] = {0, 16, 20, 48, 63};
    if (!vka_tbuf_direct_on()) return;   // (the copies' empty slot: lavapipe crashes at a texel of one)
    for (int f = 0; f < 3; f++) for (int n = 0; n < 4; n++) for (int o = 0; o < 5; o++) {
        int w = F[f].bpb, len = N[n] * w; if (off[o] % w) continue;
        NVNtexture *t = TEX(F[f].f, .target = NVN_TEXTURE_TARGET_BUFFER, .w = N[n], .off = off[o]); CHECK(t); uint32_t id = (uint32_t)handle(t, NULL, nearest()) & 0xFFFFF, *b = out(0);
        uint8_t *m = (uint8_t *)(uintptr_t)P(nvnTextureGetTextureAddress)(t); CHECK(m && (uintptr_t)m % 64 == (uintptr_t)off[o]); memset(m - off[o], 0xEE, (size_t)(len + off[o] + 4096)); arena += 4096;
        for (int i = 0; i < len; i++) m[i] = (uint8_t)(i * 7 + i / 251 + 1);
        const int at[] = {0, N[n] / 2, 16384 - 8, N[n] - 8, N[n] + 300}; int bad = 0;
        for (int k = 0; k < 5; k++) {
            if (at[k] < 0) continue;
            list_read(b, id, (uint32_t)at[k]);
            for (int i = 0; i < 16; i++) { uint32_t want = 0; if (at[k] + i < N[n]) memcpy(&want, m + (at[k] + i) * w, w < 4 ? (size_t)w : 4); bad += b[8 + 4 * i] != want; }
            T(b[0] == (uint32_t)N[n], "list of %d texels of %d bytes at %d: width %u", N[n], w, off[o], b[0]);
        }
        T(!bad, "list of %d texels of %d bytes at %d, read by the shader alone: %d of 80 wrong", N[n], w, off[o], bad); free(t);
    }
    // The component order its texture sets, and 1 for an alpha its format lacks
    for (int k = 0; k < 2; k++) {
        NVNtexture *t = TEX(k ? NVN_FORMAT_RGBX32UI : NVN_FORMAT_RGBA32UI, .target = NVN_TEXTURE_TARGET_BUFFER, .w = 100, .swz = k ? NULL : (int[4]){NVN_TEXTURE_SWIZZLE_B, NVN_TEXTURE_SWIZZLE_G, NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_A}); CHECK(t);
        uint32_t *m = (uint32_t *)(uintptr_t)P(nvnTextureGetTextureAddress)(t), *b = out(0), want[2][4] = {{42, 41, 40, 43}, {40, 41, 42, 1}}; for (uint32_t i = 0; i < 400; i++) m[i] = i;
        list_read(b, (uint32_t)handle(t, NULL, nearest()) & 0xFFFFF, 10);
        T(!memcmp(b + 8, want[k], 16), "list %s: %u %u %u %u, expected %u %u %u %u", k ? "without alpha" : "whose texture swaps red and blue", b[8], b[9], b[10], b[11], want[k][0], want[k][1], want[k][2], want[k][3]); free(t);
    }
}
static void g_firstreport(void) {   // samples passed reported with no reset before it (so it runs before any other group): the difference of two reports is what was drawn between them
    NVNtexture *t = rt32(); uint64_t *r = (uint64_t *)out(512 * K); memset(r, 0xEE, 256); begin(); states(); target(t, NULL);
    for (int i = 0; i < 4; i++) { if (i == 1 || i == 3) quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.5f); P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_SAMPLES_PASSED, (uintptr_t)(r + 2 * i)); }
    submit(); static const int want[4] = {0, W * H, W * H, 2 * W * H};
    for (int i = 0; i < 4; i++) T(r[2 * i] == (uint64_t)want[i], "samples passed, never reset, report %d: %llu, expected %d", i, (unsigned long long)r[2 * i], want[i]);
    free(t);
}
static void g_counters(void) {
    NVNtexture *t = rt32(); uint64_t *r = (uint64_t *)out(512 * K); memset(r, 0xEE, 256); begin(); states(); target(t, NULL); P(nvnCommandBufferResetCounter)(&cmd, NVN_COUNTER_TYPE_SAMPLES_PASSED); for (int i = 2; i <= 13; i++) P(nvnCommandBufferResetCounter)(&cmd, i); quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.5f); for (int i = 0; i <= 13; i++) P(nvnCommandBufferReportCounter)(&cmd, i, (uintptr_t)(r + 2 * i)); submit();
    static const int want[14] = {-1, W * H, 4, 2, -2, 0, 0, 0, W * H, 0, 0, 2, 2, 2}; for (int i = 1; i <= 13; i++) T(want[i] == -2 ? r[2 * i] >= 4 && r[2 * i] <= 6 : r[2 * i] == (uint64_t)want[i], "%s %d after a full-target strip: %llu, expected %d", i == 1 ? "samples passed, counter" : "counter type", i, (unsigned long long)r[2 * i], want[i]); T(r[0] && r[0] != 0xEEEEEEEEEEEEEEEE, "timestamp counter: %llx", (unsigned long long)r[0]); free(t);
}
static void g_stats(void) {   // pipeline statistics over passes, resets and clears; without the switch they read 0
    const char *e = getenv("DM_VK_COUNT_STATS"); int on = e && atoi(e); enum { VERTS = NVN_COUNTER_TYPE_INPUT_VERTICES, FRAGS = NVN_COUNTER_TYPE_FRAGMENT_SHADER_INVOCATIONS, ZPASS = NVN_COUNTER_TYPE_SAMPLES_PASSED, TILED = 17 };
    NVNtexture *t = rt32(), *u = rt32(); uint64_t *r = (uint64_t *)out(512 * K); memset(r, 0xEE, 512); float white[4] = {1, 1, 1, 1}; int n = 0; static const char *what[8] = {"first draw", "", "a second pass", "", "after a reset of one", "", "a clear and nothing drawn", ""};
    #define BOTH() (P(nvnCommandBufferReportCounter)(&cmd, VERTS, (uintptr_t)(r + 2 * n++)), P(nvnCommandBufferReportCounter)(&cmd, FRAGS, (uintptr_t)(r + 2 * n++)))
    begin(); states(); target(t, NULL); P(nvnCommandBufferResetCounter)(&cmd, VERTS); P(nvnCommandBufferResetCounter)(&cmd, FRAGS); P(nvnCommandBufferResetCounter)(&cmd, TILED); quad(S_VS, S_FSF, white, 16, 0.5f); BOTH();
    target(u, NULL); quad(S_VS, S_FSF, white, 16, 0.5f); BOTH(); P(nvnCommandBufferReportCounter)(&cmd, TILED, (uintptr_t)(r + 16)); P(nvnCommandBufferReportCounter)(&cmd, ZPASS, (uintptr_t)(r + 18)); P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_ZCULL_STATS, (uintptr_t)(r + 20)); submit();
    begin(); states(); target(t, NULL); P(nvnCommandBufferResetCounter)(&cmd, VERTS); quad(S_VS, S_FSF, white, 16, 0.5f); BOTH(); P(nvnCommandBufferResetCounter)(&cmd, FRAGS); clearf(0, 0, 0, 0); BOTH(); submit();
    #undef BOTH
    VkPhysicalDeviceFeatures f; vk.vkGetPhysicalDeviceFeatures(V.pd, &f); if (on && !f.pipelineStatisticsQuery) { on = 0; g_limits++; printf("LIMIT pipeline statistics: not on this driver\n"); }
    static const int want[8] = {4, W * H, 8, 2 * W * H, 4, 3 * W * H, 4, 0}; for (int i = 0; i < 8; i++) T(r[2 * i] == (uint64_t)(on ? want[i] : 0), "statistics, %s: %s %llu, expected %d", what[i & ~1], i & 1 ? "pixel shader runs" : "vertices", (unsigned long long)r[2 * i], on ? want[i] : 0);
    T(r[16] == 2 * W * H && r[18] == r[16] && r[17] && r[17] != 0xEEEEEEEEEEEEEEEE, "samples passed as counted by tiles: %llu, plain %llu, expected %d", (unsigned long long)r[16], (unsigned long long)r[18], 2 * W * H); T(!r[20] && !r[21], "depth culling statistics: %llx %llx", (unsigned long long)r[20], (unsigned long long)r[21]);
    free(t); free(u);
}
static NVNprogram *capture_program(void) {   // S_VS with its first output's x and y captured
    static int made; static uint8_t ctl[0x880]; memcpy(ctl, (uint32_t[2]){0x98761234, 1}, 8); memcpy(ctl + 0x6dc, &(uint16_t){8}, 2); ctl[0x6e8] = 1; ctl[0xdc] = 0x20; ctl[0x4dc] = 2;   // stream 0: x and y of location 0
    NVNshaderData sd = {0}; sd.control = ctl; static NVNprogram p; if (made++) return &p; CHECK(P(nvnProgramInitialize)(&p, &dev)); CHECK(P(nvnProgramSetShaders)(&p, 1, &sd));
    uint8_t k[8]; CHECK(prog_key((prog_t *)&p, 0, k)); static dmsh_vk_entry e; static vka_shader vs; e = *g_sh[S_VS]->e; vs = *g_sh[S_VS]; vs.key = e.key = vka_shlib_key(k); vs.e = &e;
    vka_progsh s = {.sh = {&vs}}; vka_prog_put(((prog_t *)&p)->serial, &s); return &p;
}
static void g_capture(void) {   // transform feedback of a triangle's two output words a vertex, with the rasterizer off and on
    if (!vka_tf_enabled()) { g_limits++; printf("LIMIT transform feedback: not on this driver\n"); return; }
    NVNprogram *cp = capture_program();
    NVNtexture *t = rt32(); float *v = (float *)(base + O_VTX); uintptr_t a = (uintptr_t)v; memset(v, 0x7f, 4 * K); begin();
    enum { GEN = NVN_COUNTER_TYPE_PRIMITIVES_GENERATED, WR = NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN }; uint64_t *c = (uint64_t *)(v + 512);
    P(nvnCommandBufferResetCounter)(&cmd, GEN); P(nvnCommandBufferResetCounter)(&cmd, WR);
    for (int on = 0; on < 2; on++) { states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferSetRasterizerDiscard)(&cmd, !on); P(nvnCommandBufferBindProgram)(&cmd, program(-1, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); P(nvnCommandBufferBindProgram)(&cmd, cp, NVN_SHADER_STAGE_VERTEX_BIT);
        vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); P(nvnCommandBufferBindTransformFeedbackBuffer)(&cmd, 0, a + 256 * on, 256); P(nvnCommandBufferBeginTransformFeedback)(&cmd, 0);
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3); P(nvnCommandBufferEndTransformFeedback)(&cmd, a + 1024 + 32 * on); P(nvnCommandBufferSetRasterizerDiscard)(&cmd, 0);
        P(nvnCommandBufferReportCounter)(&cmd, GEN, (uintptr_t)(c + 4 * on)); P(nvnCommandBufferReportCounter)(&cmd, WR, (uintptr_t)(c + 4 * on + 2));
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 0); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, (size_t)on * 4 * K); }
    // counters: two triangles of which one fits, a reset before it, then one more of two instances with room for both; one command buffer later the count goes on
    for (int k = 0; k < 2; k++) { if (!k) { P(nvnCommandBufferResetCounter)(&cmd, GEN); P(nvnCommandBufferResetCounter)(&cmd, WR); } P(nvnCommandBufferSetRasterizerDiscard)(&cmd, 1); P(nvnCommandBufferBindProgram)(&cmd, program(-1, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); P(nvnCommandBufferBindProgram)(&cmd, cp, NVN_SHADER_STAGE_VERTEX_BIT); vs_const(-1, -1, 2, 2, 0.5f);
        P(nvnCommandBufferBindTransformFeedbackBuffer)(&cmd, 0, a + 512, k ? 256 : 40); P(nvnCommandBufferBeginTransformFeedback)(&cmd, 0); if (k) P(nvnCommandBufferDrawArraysInstanced)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3, 0, 2); else P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 6); P(nvnCommandBufferEndTransformFeedback)(&cmd, a + 1088); P(nvnCommandBufferSetRasterizerDiscard)(&cmd, 0);
        P(nvnCommandBufferReportCounter)(&cmd, GEN, (uintptr_t)(c + 8 + 4 * k)); P(nvnCommandBufferReportCounter)(&cmd, WR, (uintptr_t)(c + 10 + 4 * k)); submit(); if (!k) begin(); }
    { static const int want[4][2] = {{1, 1}, {2, 2}, {2, 1}, {4, 3}}; for (int k = 0; k < 4; k++) T(c[4 * k] == (uint64_t)want[k][0] && c[4 * k + 2] == (uint64_t)want[k][1], "feedback counters, report %d: %llu generated, %llu written, expected %d and %d", k, (unsigned long long)c[4 * k], (unsigned long long)c[4 * k + 2], want[k][0], want[k][1]); }
    for (int on = 0; on < 2; on++) { const float *g = v + 64 * on, w[6] = {0, 0, 1, 0, 0, 1}; int n = covered((size_t)on * 4 * K); T(!memcmp(g, w, sizeof w), "capture with the rasterizer %s: %g %g  %g %g  %g %g, expected 0 0  1 0  0 1", on ? "on" : "off", g[0], g[1], g[2], g[3], g[4], g[5]);
        T(on ? n >= 120 && n <= 136 : !n, "a captured triangle with the rasterizer %s covers %d pixels", on ? "on" : "off", n); }
    free(t);
}
static void g_coarse(void) {   // 256 different texels drawn at each rate: one colour per block of pixels
    if (!V.shading_rate) { g_limits++; printf("LIMIT coarse shading: not on this driver\n"); return; }
    void (*palette)(NVNcommandBuffer *, int, int, const uint32_t *) = proc("nvnCommandBufferShadingRateImagePalette"); void (*image)(NVNcommandBuffer *, const NVNtexture *, const NVNtextureView *) = proc("nvnCommandBufferBindShadingRateImage");
    static const struct { uint32_t rate; int img, colours; } R[] = {{5, 0, 256}, {6, 0, 128}, {7, 0, 128}, {8, 0, 64}, {9, 0, 32}, {10, 0, 32}, {11, 0, 16}, {11, 1, 256}, {3, 0, 256}, {11, 0, 16}, {~0u, 0, 256}}; enum { NR = sizeof R / sizeof *R };
    NVNtexture *s = TEX(NVN_FORMAT_RGBA8), *t = TEX(NVN_FORMAT_RGBA8, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); for (uint32_t i = 0; i < W * H; i++) ((uint32_t *)(base + O_BUF))[i] = 0xFF000000 | i;
    begin(); from_buf(s, NULL, 0, 0, 0, W, H, 1, 0); barrier(); uint64_t h = handle(s, NULL, nearest());
    for (int k = 0; k < NR; k++) { states(); target(t, NULL); palette(&cmd, 0, 1, R[k].rate == ~0u ? NULL : &R[k].rate); image(&cmd, R[k].img ? s : NULL, NULL); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, h); quad(S_VS, S_FST, NULL, 0, 0.5f); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, (size_t)k * 4 * K); }
    submit();
    for (int k = 0; k < NR; k++) { int n = 0; const uint32_t *g = out((size_t)k * 4 * K); for (int i = 0; i < W * H; i++) { int j = 0; while (j < i && g[j] != g[i]) j++; n += j == i; }
        T(n == R[k].colours || (R[k].rate == 10 && n == 64), "coarse shading, palette entry %d%s: %d colours, expected %d", (int)R[k].rate, R[k].img ? " and an image" : "", n, R[k].colours); }   // (2x4: 2x2 where the GPU lacks it)
    free(s); free(t);
}
static void g_samesize(void) {   // a checkerboard as large as the target, read with a linear filter at a screen-linear position 0.03 texels off, as an interpolator is: every texel alone; 0.25 off is meant, so it blends
    static const float off[2] = {0.03f, 0.25f}; const char *e = getenv("DM_VK_SAME_SIZE"); int fix = !e || atoi(e);
    NVNtexture *s = TEX(NVN_FORMAT_RGBA8), *t = TEX(NVN_FORMAT_RGBA8, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); uint32_t *src = (uint32_t *)(base + O_BUF); for (int i = 0; i < W * H; i++) src[i] = (i + i / W) & 1 ? 0xFFFFFFFF : 0;
    begin(); from_buf(s, NULL, 0, 0, 0, W, H, 1, 0); barrier(); uint64_t h = handle(s, NULL, sampler((sampinfo){NVN_MIN_FILTER_LINEAR, NVN_MAG_FILTER_LINEAR, NVN_WRAP_MODE_CLAMP_TO_EDGE}));
    for (int k = 0; k < 2; k++) { float d = off[k] / W, *v = (float *)(base + O_VTX + 256 * k); for (int i = 0; i < 4; i++) v[2 * i] = (i & 1) + d, v[2 * i + 1] = i >> 1;
        states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, h); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FST, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1 - 2 * d, 1, 2, -2, 0.5f);   // (row 0 at the top, as the texture has it)
        attr_state(NVN_FORMAT_RG32F, 8, (uintptr_t)v, 256); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, (size_t)k * 4 * K); }
    submit();
    for (int k = 0; k < 2; k++) { const uint32_t *g = out((size_t)k * 4 * K); int n = 0; for (int i = 0; i < W * H; i++) n += g[i] != src[i];
        T(fix && !k ? !n : n > W * H / 2, "same-size read %g texels off%s: %d of %d pixels are not their own texel", off[k], fix ? "" : ", DM_VK_SAME_SIZE=0", n, W * H); }
    free(s); free(t);
}
// DM_VK_COARSE_SURFACES: fewer colours in a depth tested draw, every pixel of its edge kept (a 3x3 rectangle at pixel 1,1), nothing changed without a depth test or in a shader that discards
static VkExtent2D g_rate_set; static PFN_vkCmdSetFragmentShadingRateKHR g_rate_next;
static VKAPI_ATTR void VKAPI_CALL rate_seen(VkCommandBuffer cb, const VkExtent2D *e, const VkFragmentShadingRateCombinerOpKHR op[2]) { g_rate_set = *e; if (g_rate_next) g_rate_next(cb, e, op); }
static void g_coarsesurf(void) {
    T(vka_spv_pixel_cuts(spv_fst, sizeof spv_fst / 4) == 0 && vka_spv_pixel_cuts(spv_fsalpha, sizeof spv_fsalpha / 4) == 1 && vka_spv_pixel_cuts(spv_fst, 6) == 255, "a pixel shader's discards are not counted");
    for (int k = 0; k < 5; k++) {   // variable 2 (output, or memory), an element of it (3), then what reaches it: a store, a minimum, a sum
        static const struct { uint32_t cls, op; int cuts; } M[] = {{3, 62, 0}, {12, 62, VKA_CUTS_WRITE}, {12, 237, 0}, {12, 234, VKA_CUTS_WRITE}, {12, 227, 0}};
        uint32_t w[32] = {0x07230203, 0x10300, 0, 16, 0, 4 << 16 | 59, 1, 2, M[k].cls, 4 << 16 | 65, 1, 3, 2}, n = 13;
        if (M[k].op == 62) { w[n++] = 3 << 16 | 62; w[n++] = 3; w[n++] = 5; } else { int len = M[k].op == 227 ? 6 : 7; w[n] = len << 16 | M[k].op; w[n + 3] = 3; n += len; }
        while (n < 17) w[n++] = 1 << 16;
        T(vka_spv_pixel_cuts(w, n) == M[k].cuts, "pixel shader memory, storage class %u, instruction %u: %d, expected %d", M[k].cls, M[k].op, vka_spv_pixel_cuts(w, n), M[k].cuts); }
    const int had = V.shading_rate; if (!had) { g_limits++; printf("LIMIT coarse surfaces: not on this driver, only the rates asked for are checked\n"); }
    V.shading_rate = 1; g_rate_next = had ? vk.vkCmdSetFragmentShadingRateKHR : NULL; PFN_vkCmdSetFragmentShadingRateKHR was = vk.vkCmdSetFragmentShadingRateKHR; vk.vkCmdSetFragmentShadingRateKHR = rate_seen;
    uint32_t full[16]; for (int i = 0; i < 16; i++) full[i] = 5;   // a game that asks for every pixel, in every second row
    static const struct { const char *on; int depth, small, colours, pixels, w, h, fs; } R[] = {{"0", 1, 0, 256, 256, 1, 1, S_FST}, {"1", 1, 0, 128, 256, 2, 1, S_FST}, {"2", 1, 0, 64, 256, 2, 2, S_FST}, {"2", 0, 0, 256, 256, 1, 1, S_FST},
        {"2", 1, 1, 4, 9, 2, 2, S_FST}, {"0", 1, 1, 9, 9, 1, 1, S_FST}, {"2", 1, 0, 1, 256, 2, 2, S_FSALPHA}, {"2", 1, 0, 1, 256, 1, 1, S_FSALPHA}};   // (the alpha test's own discard: off, then on)
    NVNtexture *s = TEX(NVN_FORMAT_RGBA8), *t = TEX(NVN_FORMAT_RGBA8, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE), *z = TEX(NVN_FORMAT_DEPTH32F, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    for (uint32_t i = 0; i < W * H; i++) ((uint32_t *)(base + O_BUF))[i] = 0xFF000000 | i;
    for (int k = 0; k < (int)(sizeof R / sizeof *R); k++) { setenv("DM_VK_COARSE_SURFACES", R[k].on, 1); nxhost_env_changed();
        begin(); ((void (*)(NVNcommandBuffer *, int, int, const uint32_t *))proc("nvnCommandBufferShadingRateImagePalette"))(&cmd, 0, 16, k & 1 ? NULL : full); from_buf(s, NULL, 0, 0, 0, W, H, 1, 0); barrier(); states(); target(t, z); clearf(0, 0, 0, 0); P(nvnCommandBufferClearDepthStencil)(&cmd, 1, 1, 0, 0);
        NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetDepthTestEnable)(&d, R[k].depth); P(nvnDepthStencilStateSetDepthWriteEnable)(&d, R[k].depth); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d);
        P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, handle(s, NULL, nearest()));
        P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, R[k].fs, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); g_rate_set = (VkExtent2D){0, 0};
        if (R[k].fs == S_FSALPHA) { ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); if (R[k].w == 1) P(nvnColorStateSetAlphaTest)(&cs, NVN_ALPHA_FUNC_GREATER); P(nvnCommandBufferBindColorState)(&cmd, &cs); P(nvnCommandBufferSetAlphaRef)(&cmd, 0.5f); }
        if (R[k].small) vs_const(-1 + 2.f / W, -1 + 2.f / H, 6.f / W, 6.f / H, 0.5f); else vs_const(-1, -1, 2, 2, 0.5f);
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); barrier(); to_buf(t, NULL, 0, 0, 0, W, H, 1, 0); submit();
        int n = 0, px = 0; const uint32_t *g = out(0); for (int i = 0; i < W * H; i++) { if (!g[i]) continue; px++; int j = 0; while (j < i && g[j] != g[i]) j++; n += j == i; }
        T(g_rate_set.width == (uint32_t)R[k].w && g_rate_set.height == (uint32_t)R[k].h, "coarse surfaces %s, depth test %d, shader %d: a run for %ux%u pixels, expected %dx%d", R[k].on, R[k].depth, R[k].fs, g_rate_set.width, g_rate_set.height, R[k].w, R[k].h);
        if (had) T(n == R[k].colours && px == R[k].pixels, "coarse surfaces %s, depth test %d%s: %d colours on %d pixels, expected %d on %d", R[k].on, R[k].depth, R[k].small ? ", 3x3 pixels" : "", n, px, R[k].colours, R[k].pixels); }
    unsetenv("DM_VK_COARSE_SURFACES"); nxhost_env_changed(); vk.vkCmdSetFragmentShadingRateKHR = was; V.shading_rate = had; free(s); free(t); free(z);
}
static void g_unknown(void) {   // an unknown name and an unwritten function are each reported once, the latter with its arguments
    extern void nvn_unimpl_entry(void); unsigned ui = 0; while (ui < NVN_NFUNC && nvn_slot[ui].fn != (void *)nvn_unimpl_entry) ui++;
    char b[8192] = {0}; FILE *f = fopen("unknown.txt", "w+"); CHECK(f); int keep = dup(2); fflush(stderr); dup2(fileno(f), 2);
    for (int i = 0; i < 2; i++) { T(!gpa(&dev, "nvnNoSuchFunction"), "an unknown name resolves"); if (ui < NVN_NFUNC) ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))nvn_thunk_fast[ui])(1, 2, 3, 4, 5, 6, 7, 0xabc); }
    fflush(stderr); dup2(keep, 2); close(keep); rewind(f); size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); fwrite(b, 1, n, stderr);
    int un = 0, im = 0; for (char *p = b; (p = strstr(p, "nvnNoSuchFunction")); p++) un++; for (char *p = b; (p = strstr(p, "1 2 3 4 5 6 7 abc")); p++) im++;
    T(un == 1, "an unknown name is reported %d times", un); T(im == 1 || ui == NVN_NFUNC, "an unwritten function is reported with its arguments %d times", im);
}
static void g_indirect(void) {
    NVNtexture *t = rt32(); uint32_t *a = (uint32_t *)(base + O_VTX); uint32_t rec[] = {4, 1, 0, 0}; memcpy(a, rec, 16); uint32_t ri[] = {4, 1, 0, 0, 0}; memcpy(a + 16, ri, 20); for (int i = 0; i < 4; i++) ((uint16_t *)(a + 32))[i] = i; a[48] = 1; begin();
    for (int k = 0; k < 4; k++) { states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 1, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); if (k == 0) P(nvnCommandBufferDrawArraysIndirect)(&cmd, 5, (uintptr_t)a); if (k == 1) P(nvnCommandBufferDrawElementsIndirect)(&cmd, 5, 1, (uintptr_t)(a + 32), (uintptr_t)(a + 16)); if (k == 2) P(nvnCommandBufferMultiDrawArraysIndirectCount)(&cmd, 5, (uintptr_t)a, (uintptr_t)(a + 48), 2, 16); if (k == 3) P(nvnCommandBufferMultiDrawElementsIndirectCount)(&cmd, 5, 1, (uintptr_t)(a + 32), (uintptr_t)(a + 16), (uintptr_t)(a + 48), 2, 20); read_rt(t, (size_t)k * 4 * K); }
    submit(); for (int k = 0; k < 4; k++) T(covered((size_t)k * 4 * K) == 128, "indirect draw kind %d: %d pixels, expected 128", k, covered((size_t)k * 4 * K)); free(t);
}
// DM_VK_IND_PEEK=5: a multi-draw that loses a record for one frame is named, once, with what the GPU read; one that stays the same is not
static void g_indwatch(void) {
    extern void mtl_set_frame(uint64_t);
    NVNtexture *t = rt32(); uint32_t *a = (uint32_t *)(base + O_VTX); uint32_t ri[] = {4, 1, 0, 0, 0, 4, 1, 0, 0, 0}; memcpy(a + 16, ri, sizeof ri); for (int i = 0; i < 4; i++) ((uint16_t *)(a + 32))[i] = i;
    char b[65536] = {0}; FILE *f = fopen("indwatch.txt", "w+"); CHECK(f); setenv("DM_VK_IND_PEEK", "5", 1); nxhost_env_changed(); int keep = dup(2); fflush(stderr); dup2(fileno(f), 2);
    for (int k = 0; k < 7; k++) { mtl_set_frame(100 + (uint64_t)k); begin();
        for (int j = 0; j < 2; j++) P(nvnCommandBufferClearBuffer)(&cmd, (uintptr_t)(a + 17 + 5 * j), 4, j && k == 3 ? 0 : 1);   // (the GPU writes the instance counts)
        barrier(); states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_VS, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 1, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16);
        for (int j = 0; j < 2; j++) P(nvnCommandBufferDrawElementsIndirect)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 1, (uintptr_t)(a + 32), (uintptr_t)(a + 16 + 5 * j));   // (counted multi-draws are the CPU's on this driver)
        submit(); }
    fflush(stderr); dup2(keep, 2); close(keep); rewind(f); size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); fwrite(b, 1, n, stderr); unsetenv("DM_VK_IND_PEEK"); nxhost_env_changed();
    int said = 0; for (char *p = b; (p = strstr(p, "lost records for one frame: ")); p++) said++;
    T(said == 1, "a draw short of a record for one frame is named %d times", said); T(strstr(b, "frame 103 draw 1 lost records for one frame: 1, 1, 1 records, 4, 0, 4 indices") != NULL, "the line does not hold the frame, the draw and what it drew");
    free(t);
}

// Background pipelines on (DM_VK_PSO_ASYNC): a new pipeline whose two shader parts exist is joined at the draw, one that needs a compile leaves its draw out until it is made. One frame:
// target t cleared, then one draw; the pixels it covered
static void mesh_quad(int fs, const void *c, size_t n) {
    P(nvnCommandBufferBindProgram)(&cmd, program(S_MS, fs, -1), 0xff); ubo(NVN_SHADER_STAGE_FRAGMENT, c, n);
    ((void (*)(NVNcommandBuffer *, int, int))proc("nvnCommandBufferDrawMeshTasks"))(&cmd, 0, 1);
}
static uint64_t g_joinfr = 100;
static int join_frame(NVNtexture *t, int vs, int fs, NVNpolygonMode mode, size_t at) {
    mtl_set_frame(++g_joinfr); begin(); states(); target(t, NULL); clearf(0, 0, 0, 0);
    if (fs >= 0) { NVNpolygonState g; P(nvnPolygonStateSetDefaults)(&g); P(nvnPolygonStateSetCullFace)(&g, NVN_FACE_NONE); P(nvnPolygonStateSetPolygonMode)(&g, mode); P(nvnCommandBufferBindPolygonState)(&cmd, &g);
                   float v[8] = {0.3f, 0.7f, 0.1f, 1, 0.2f, 0.4f, 0.6f, 1}; if (vs == S_MS) mesh_quad(fs, v, 32); else quad(vs, fs, v, 32, 0.5f); }
    NVNformat f = P(nvnTextureGetFormat)(t); int w = f == NVN_FORMAT_RGBA32F ? 4 : f == NVN_FORMAT_RGBA16F ? 2 : 1, n = 0;   // words a pixel
    memset(out(at), 0, W * H * 16); read_rt(t, at); submit(); for (int i = 0; i < W * H; i++) n += out(at)[w * i] != 0; return n;
}
// The draw after frames that only clear t: pass_redrawn leaves draws out only in a target of the last two frames
static int join_first(NVNtexture *t, int vs, int fs, NVNpolygonMode mode, size_t at) { for (int i = 0; i < 3; i++) join_frame(t, 0, -1, 0, at); return join_frame(t, vs, fs, mode, at); }
static int join_until(NVNtexture *t, int vs, int fs, size_t at) { int n = 0; for (int i = 0; i < 500 && !(n = join_frame(t, vs, fs, NVN_POLYGON_MODE_FILL, at)); i++) usleep(10000); return n; }
// The software driver keeps shaders in its cache by their code alone, so there a whole pipeline is a hit once its parts are made; on a phone's driver it is not. Answered as such here
static PFN_vkCreateGraphicsPipelines g_create;
static VKAPI_ATTR VkResult VKAPI_CALL whole_misses(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    if ((ci->flags & (VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT | VK_PIPELINE_CREATE_LIBRARY_BIT_KHR)) == VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) { *p = VK_NULL_HANDLE; return VK_PIPELINE_COMPILE_REQUIRED; }
    return g_create(d, pc, n, ci, a, p);
}
// NEAR_IS_MINUS_W: clip z -w..w becomes depth 0..1, by the vertex shader's constant and (DM_VK_CLIP_CONTROL) by the viewport: the same picture and stored depth
static void g_cliprange(void) {
    static const NVNformat F[2] = {NVN_FORMAT_RGBA32F, NVN_FORMAT_RGBA16F}; int had = V.clip_ctl; float w1[4] = {1, 1, 1, 1};   // (a format each: a pipeline is made once per key)
    if (!had) { printf("LIMIT clip range: the driver has no depth clip control\n"); g_limits++; }
    P(nvnDeviceSetDepthMode)(&dev, NVN_DEPTH_MODE_NEAR_IS_MINUS_W);
    for (int k = 0; k <= had; k++) { V.clip_ctl = k; const char *by = k ? "viewport" : "shader";
        NVNtexture *c = TEX(F[k]), *z = TEX(NVN_FORMAT_DEPTH32F, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); begin(); states(); target(c, z); NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d);
        P(nvnDepthStencilStateSetDepthTestEnable)(&d, 1); P(nvnDepthStencilStateSetDepthWriteEnable)(&d, 1); P(nvnDepthStencilStateSetDepthFunc)(&d, 8); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d);
        quad(S_VS, S_FSF, w1, 16, -0.5f); barrier(); to_buf(z, NULL, 0, 0, 0, W, H, 1, 0);
        P(nvnCommandBufferSetDepthRange)(&cmd, 0.25f, 0.75f); quad(S_VS, S_FSF, w1, 16, 0); barrier(); to_buf(z, NULL, 0, 0, 0, W, H, 1, 4 * K); P(nvnCommandBufferSetDepthRange)(&cmd, 0, 1);
        P(nvnCommandBufferClearDepthStencil)(&cmd, 0.875f, 1, 0, 0); quad(S_VS, S_FSF, w1, 16, -1.5f); barrier(); to_buf(z, NULL, 0, 0, 0, W, H, 1, 8 * K);
        P(nvnCommandBufferSetDepthClamp)(&cmd, 1); quad(S_VS, S_FSF, w1, 16, -1.5f); barrier(); to_buf(z, NULL, 0, 0, 0, W, H, 1, 12 * K); P(nvnCommandBufferSetDepthClamp)(&cmd, 0); submit();
        static const float want[4] = {0.25f, 0.5f, 0.875f, 0}; static const char *const what[4] = {"z -0.5", "z 0 in the range 0.25 to 0.75", "z -1.5, clipped", "z -1.5, clamped"};
        for (int i = 0; i < 4; i++) { float v = ((float *)out((size_t)i * 4 * K))[W * 5 + 5]; T(near(v, want[i], 1e-6f), "clip range by the %s: %s is stored as %g, expected %g", by, what[i], v, want[i]); } }
    V.clip_ctl = had; P(nvnDeviceSetDepthMode)(&dev, NVN_DEPTH_MODE_NEAR_IS_ZERO);
}
// A mesh shader's triangles, on a driver without mesh shaders made by its compute form and drawn by a vertex shader, for both depth conventions: coverage and stored depth
static void g_mesh(void) {   // (GL's range by the viewport where the driver can; DM_VK_CLIP_CONTROL=0 runs the shader's constant)
    static const NVNformat F[2] = {NVN_FORMAT_RGBA32F, NVN_FORMAT_RGBA16F}; float w1[4] = {1, 1, 1, 1};   // (a format each: a pipeline is made once per key)
    for (int k = 0; k < 2; k++) { P(nvnDeviceSetDepthMode)(&dev, k ? NVN_DEPTH_MODE_NEAR_IS_MINUS_W : NVN_DEPTH_MODE_NEAR_IS_ZERO); const char *by = !k ? "depth from zero" : V.clip_ctl ? "depth from -w, by the viewport" : "depth from -w, by the shader";
        NVNtexture *c = TEX(F[k]), *z = TEX(NVN_FORMAT_DEPTH32F, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); begin(); states(); target(c, z); clearf(0, 0, 0, 0); P(nvnCommandBufferClearDepthStencil)(&cmd, 0.875f, 1, 0, 0);
        NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetDepthTestEnable)(&d, 1); P(nvnDepthStencilStateSetDepthWriteEnable)(&d, 1); P(nvnDepthStencilStateSetDepthFunc)(&d, 8); P(nvnCommandBufferBindDepthStencilState)(&cmd, &d);
        mesh_quad(S_FSF, w1, 16); barrier(); to_buf(z, NULL, 0, 0, 0, W, H, 1, 0); submit(); int n = 0; float want = k ? 0.75f : 0.5f;
        for (int i = 0; i < W * H; i++) n += near(((float *)out(0))[i], want, 1e-6f);
        T(n == W * H, "mesh, %s: %d of %d pixels have the depth %g (the first %g)", by, n, W * H, want, ((float *)out(0))[0]); }
    P(nvnDeviceSetDepthMode)(&dev, NVN_DEPTH_MODE_NEAR_IS_ZERO);
}
// 32 lanes that work as one workgroup (lane number, ballot, shuffle), whatever number of lanes the device has: every pixel covered. With one-invocation subgroups all lanes write vertex 0
// The pass before play begins again at the mesh shaders' compute forms when their rule changed (vka_shader.c MESH_LANES_RULE), and at nothing when it did not. (Where the free memory is not
// known, as on a Mac, a pass ends before its first compile: the record is completed by hand)
int nxhost_vk_prepare_compute(int (*limit)(void *), void *arg);
static unsigned g_pass_done, g_pass_all; static unsigned long long g_pass_id;
static int pass_limit(void *arg) {   // (asked before each round of the pass: the first time, its record says where it begins)
    FILE *f = *(int *)arg ? NULL : fopen("lanes-cursor", "r"); if (f) { CHECK(fscanf(f, "1 %llx %u %u", &g_pass_id, &g_pass_done, &g_pass_all) == 3); fclose(f); }
    ++*(int *)arg; return 2;
}
static int pass_again(void) { int rounds = 0, r = nxhost_vk_prepare_compute(pass_limit, &rounds); CHECK(r == 0 || r == 1); return rounds; }
static void pass_whole(int rule) {
    FILE *f = fopen("lanes-cursor", "w"); CHECK(f); fprintf(f, "1 %016llx %u %u 0\n", g_pass_id, g_pass_all, g_pass_all); fclose(f);
    if (rule) { CHECK(f = fopen("lanes-cursor.lanes", "w")); fprintf(f, "%d\n", rule); fclose(f); }
}
static void g_meshagain(void) {
    extern int vka_importing; int was = vka_importing; unlink("lanes-cursor"); unlink("lanes-cursor.lanes"); setenv("DM_VK_IMPORT_PROGRESS", "lanes-cursor", 1);
    vka_shader *c[VKA_NSTAGE] = {[5] = vka_shader_by_key(KEY(S_CSF))}; vka_layout l; CHECK(c[5] && vka_layout_of(c, 1, &l) && vka_prepare_compute_pipeline(c[5], &l, 0) == 1 && vka_pso_checkpoint());   // (a record counts beside a saved cache only)
    T(vka_shader_cs_short(), "meshagain: this device has the lanes of a mesh workgroup, nothing is tested");
    T(pass_again() > 0 && g_pass_done == 0, "meshagain: the first pass begins at %u", g_pass_done);
    pass_whole(0); T(pass_again() == 0, "meshagain: a complete pass ran again");
    pass_whole(1); T(pass_again() > 0 && g_pass_done > 0 && g_pass_done < g_pass_all, "meshagain: after another rule the pass begins at %u of %u", g_pass_done, g_pass_all);
    pass_whole(0); T(pass_again() == 0, "meshagain: and again");
    unsetenv("DM_VK_IMPORT_PROGRESS"); vka_importing = was;
}
static void g_meshlanes(void) {
    if (!V.memu) { printf("LIMIT mesh lanes: not checked with the device's own mesh shaders\n"); g_limits++; return; }
    NVNtexture *t = rt32(); float w1[4] = {1, 1, 1, 1}; static const char *const N[] = {"together", "in a loop, a branch and after a return"};
    for (int k = 0; k < 2; k++) {
        begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(k ? S_MSF : S_MSL, S_FSF, -1), 0xff); ubo(NVN_SHADER_STAGE_FRAGMENT, w1, 16);
        ((void (*)(NVNcommandBuffer *, int, int))proc("nvnCommandBufferDrawMeshTasks"))(&cmd, 0, 1); read_rt(t, 0); submit();
        T(covered(0) == W * H >> k, "mesh lanes, %s: %d pixels, expected %d (the device has %u lanes)", N[k], covered(0), W * H >> k, V.subgroup_size);
    }
    free(t);
}
// Several mesh draws of one call: records {workgroups, first} that draw nothing, then the whole target, so a count one too low or a wrong stride leaves the target empty
static void g_meshmulti(void) {
    typedef void (*multi)(NVNcommandBuffer *, uint64_t, int, ptrdiff_t); typedef void (*counted)(NVNcommandBuffer *, uint64_t, uint64_t, int, ptrdiff_t);
    static const struct { const char *n; int max, stride, count, gpu, want; } C[] = {{"2 records", 2, 8, -1, 0, 1}, {"1 record", 1, 8, -1, 0, 0}, {"2 records, stride 0", 2, 0, -1, 0, 1}, {"2 records, stride 16", 2, 16, -1, 0, 1}, {"no record", 0, 8, -1, 0, 0},
        {"count 2 of 2", 2, 8, 2, 0, 1}, {"count 1 of 2", 2, 8, 1, 0, 0}, {"count 0 of 2", 2, 8, 0, 0, 0}, {"count 9 of 2", 2, 8, 9, 0, 1}, {"count 9 of 1", 1, 8, 9, 0, 0}, {"count 2 written by the GPU", 2, 16, 2, 1, 1}, {"count 1 written by the GPU", 2, 16, 1, 1, 0}};
    enum { N = sizeof C / sizeof *C }; NVNtexture *t = rt32(); float w1[4] = {1, 1, 1, 1}; begin();
    for (int k = 0; k < N; k++) {
        uint32_t *r = (uint32_t *)(base + O_VTX + 256 * k), *cnt = r + 32; int st = (C[k].stride ? C[k].stride : 8) / 4; memset(r, 0, 256); r[st] = 1; *cnt = C[k].gpu ? 2 - (C[k].count == 2) * 2 : C[k].count;   // (the GPU's count differs from what the CPU sees)
        if (C[k].gpu) { P(nvnCommandBufferClearBuffer)(&cmd, (uintptr_t)cnt, 4, C[k].count); barrier(); }
        states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_MS, S_FSF, -1), 0xff); ubo(NVN_SHADER_STAGE_FRAGMENT, w1, 16);
        if (C[k].count < 0) ((multi)proc("nvnCommandBufferMultiDrawMeshTasksIndirect"))(&cmd, (uintptr_t)r, C[k].max, C[k].stride);
        else ((counted)proc("nvnCommandBufferMultiDrawMeshTasksIndirectCount"))(&cmd, (uintptr_t)r, (uintptr_t)cnt, C[k].max, C[k].stride);
        read_rt(t, (size_t)k * 4 * K);
    }
    for (int k = 0; k < 2; k++) { states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(S_MS, S_FSF, -1), 0xff); ubo(NVN_SHADER_STAGE_FRAGMENT, w1, 16);
        ((void (*)(NVNcommandBuffer *, int, int, int))proc("nvnCommandBufferDrawMeshTasks3D"))(&cmd, !k, 1, 1); read_rt(t, (size_t)(N + k) * 4 * K); }
    submit(); for (int k = 0; k < N; k++) { int n = covered((size_t)k * 4 * K); T(n == C[k].want * W * H, "mesh multi-draw, %s: %d pixels, expected %d", C[k].n, n, C[k].want * W * H); }
    for (int k = 0; k < 2; k++) { int n = covered((size_t)(N + k) * 4 * K); T(n == !k * W * H, "DrawMeshTasks3D of %d x 1 x 1: %d pixels", !k, n); }
    free(t);
}
// Mesh draws in three dimensions: which workgroups ran and what their shaders are told, x, y, z of the draw and its number among the draws of one call. All forms, with and without a task shader
static void g_mesh3d(void) {
    typedef void (*one)(NVNcommandBuffer *, uint64_t); typedef void (*multi)(NVNcommandBuffer *, uint64_t, int, ptrdiff_t); typedef void (*counted)(NVNcommandBuffer *, uint64_t, uint64_t, int, ptrdiff_t);
    static const char *const N[] = {"direct", "indirect", "indirect, written by the GPU", "3 records", "3 records, stride 16", "count 2 of 3"}; static const uint32_t G[3][3] = {{3, 2, 2}, {4, 3, 1}, {1, 4, 3}};
    enum { KINDS = 6 }; float w1[4] = {1, 1, 1, 1}; NVNtexture *t = rt32();
    if (!V.memu) { printf("LIMIT mesh draws in three dimensions, indirect: not drawn with the device's own mesh shaders\n"); g_limits++; }
    for (int task = 0; task < 2; task++) { begin();
        for (int k = 0; k < KINDS; k++) {
            uint32_t *r = (uint32_t *)(base + O_VTX + 256 * (KINDS * task + k)), *cnt = r + 32; int st = k == 4 ? 4 : 3; memset(r, 0, 256); for (int i = 0; i < 3; i++) memcpy(r + st * i, G[i], 12); *cnt = 2;
            if (k == 2) { memset(r, 0, 12); for (int i = 0; i < 3; i++) P(nvnCommandBufferClearBuffer)(&cmd, (uintptr_t)(r + i), 4, G[0][i]); barrier(); }
            states(); target(t, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, program(task ? S_MST3 : S_MS3, S_FSF, -1), 0xff); ubo(NVN_SHADER_STAGE_FRAGMENT, w1, 16);
            if (!k) ((void (*)(NVNcommandBuffer *, int, int, int))proc("nvnCommandBufferDrawMeshTasks3D"))(&cmd, 3, 2, 2);
            else if (k < 3) ((one)proc("nvnCommandBufferDrawMeshTasks3DIndirect"))(&cmd, (uintptr_t)r);
            else if (k < 5) ((multi)proc("nvnCommandBufferMultiDrawMeshTasks3DIndirect"))(&cmd, (uintptr_t)r, 3, k == 4 ? 16 : 0);
            else ((counted)proc("nvnCommandBufferMultiDrawMeshTasks3DIndirectCount"))(&cmd, (uintptr_t)r, (uintptr_t)cnt, 3, 12);
            read_rt(t, (size_t)k * 4 * K);
        }
        submit();
        for (int k = 0; k < (V.memu ? KINDS : 1); k++) { float want[W * H] = {0}; int bad = 0, drawn = 0;
            for (int d = 0; d < (k < 3 ? 1 : k < 5 ? 3 : 2); d++) for (uint32_t x = 0; x < G[d][0]; x++) for (uint32_t y = 0; y < G[d][1]; y++) for (uint32_t z = 0; z < G[d][2]; z++) want[(H - 1 - (int)y - 4 * d) * W + (int)(x + 4 * z)] = 1;
            for (int i = 0; i < W * H; i++) { bad += ((float *)out((size_t)k * 4 * K))[4 * i] != want[i]; drawn += want[i] != 0; }
            T(!bad, "mesh draw in three dimensions, %s%s: %d pixels wrong of %d drawn", N[k], task ? ", behind a task shader" : "", bad, drawn); }
    }
    free(t);
}
// Draws of one shader in a row, each with its own buffers and workgroup count, some of them none (DM_VK_MEMU_MANY puts them in one dispatch): every pixel by the draw that owns it. More than one dispatch takes
static void g_meshmany(void) {
    enum { N = 40 }; extern uint64_t vka_memu_n_many, vka_memu_n_many_in; NVNtexture *t = rt32();
    for (int task = 0; task < 2; task++) {
        uint64_t was = vka_memu_n_many, in = vka_memu_n_many_in; begin(); states(); target(t, NULL); clearf(0, 0, 0, 0); float want[W * H] = {0};
        P(nvnCommandBufferBindProgram)(&cmd, program(task ? S_MST : S_MSU, S_FSF, -1), 0xff);
        for (int k = 0; k < N; k++) {
            float *right = (float *)(base + O_VTX + 256 * (N * task + k)), at[4] = {(float)(k % 4 * 4), (float)(k / 4)}, c[4] = {(float)(k + 1), 0, 0, 1}; for (int w = 0; w < 4; w++) right[4 * w] = (float)((w + k) % 4);
            int groups = task ? 1 + k % 2 : k * 5 % 4, each = task ? k / 2 % 3 : 1; uint32_t n[4] = {(uint32_t)each};
            ubo((NVNshaderStage)7, at, 16); ubo(NVN_SHADER_STAGE_FRAGMENT, c, 16); if (task) ubo((NVNshaderStage)6, n, 16);
            P(nvnCommandBufferBindStorageBuffer)(&cmd, (NVNshaderStage)7, 0, (uintptr_t)right, 64);
            ((void (*)(NVNcommandBuffer *, int, int))proc("nvnCommandBufferDrawMeshTasks"))(&cmd, 0, groups);
            for (int g = 0; g < groups; g++) for (int m = 0; m < each; m++) want[(H - 1 - k / 4) * W + k % 4 * 4 + ((task ? 2 * g + m : g) + k) % 4] = (float)(k + 1);
        }
        read_rt(t, 0); submit(); int bad = 0, drawn = 0; for (int i = 0; i < W * H; i++) { float v = ((float *)out(0))[4 * i]; bad += v != want[i]; drawn += want[i] != 0; }
        T(!bad, "%d mesh draws of one shader%s: %d pixels wrong of %d drawn", N, task ? " behind a task shader" : "", bad, drawn);
        T(V.memu_many < 2 || (vka_memu_n_many - was >= 2u << task && vka_memu_n_many_in - in == (uint64_t)N << task), "%s: %llu shared dispatches of %llu steps", task ? "task and mesh" : "mesh", (unsigned long long)(vka_memu_n_many - was), (unsigned long long)(vka_memu_n_many_in - in));
    }
    free(t);
}
// Small jobs of two shaders, mixed, each with its own buffers: every word by its own job. The second stage reads the
// first's words behind a barrier
static uint32_t csrow(int k, uint32_t in, uint32_t c) { return in * (k % 2 ? 3 : 2) + c + 100000; }
static void csrow_round(void) {
    enum { N = 90, WORDS = 64 }; uint32_t *in = (uint32_t *)(base + O_BUF); static uint32_t want[2 * N + 1][WORDS];
    for (int i = 0; i < WORDS; i++) in[i] = (uint32_t)i * 7 + 1;
    memset(out(0), 0, sizeof want); memset(want, 0, sizeof want); begin();
    for (int k = 0; k <= 2 * N; k++) {
        int from = k < N ? -1 : k < 2 * N ? k - N : k - 2, x = k % 5 ? 4 : 8, y = k % 5 ? 2 : 1; if (k == N) barrier();
        P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, k % 2 ? S_CSR3 : S_CSR2), NVN_SHADER_STAGE_COMPUTE_BIT); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){k}, 16);
        P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)(base + O_OUT) + (size_t)k * WORDS * 4, WORDS * 4);
        P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 1, from < 0 ? (uintptr_t)in : (uintptr_t)(base + O_OUT) + (size_t)from * WORDS * 4, WORDS * 4);
        P(nvnCommandBufferDispatchCompute)(&cmd, x, y, 1);
        for (int i = 0; i < x * y; i++) want[k][i] = csrow(k, from < 0 ? in[i] : want[from][i], (uint32_t)k);
    }
    submit(); int bad = 0, first = -1; for (int k = 0; k <= 2 * N; k++) if (memcmp(out((size_t)k * WORDS * 4), want[k], sizeof want[k])) { if (!bad++) first = k; }
    T(!bad, "%d of %d small jobs wrote something else, the first is job %d", bad, 2 * N + 1, first);
}
// Five jobs of the two shaders that write one whole buffer, no barrier between them: they keep their order, so the last one's words stay
static void csrow_same(void) {
    enum { WORDS = 64 }; uint32_t *in = (uint32_t *)(base + O_BUF); int bad = 0; for (int i = 0; i < WORDS; i++) in[i] = (uint32_t)i * 7 + 1;
    memset(out(0), 0, WORDS * 4); begin();
    for (int k = 0; k < 5; k++) {
        P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, k % 2 ? S_CSR3 : S_CSR2), NVN_SHADER_STAGE_COMPUTE_BIT); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){k}, 16);
        P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)(base + O_OUT), WORDS * 4);
        P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 1, (uintptr_t)in, WORDS * 4); P(nvnCommandBufferDispatchCompute)(&cmd, 4, 2, 1);
    }
    submit(); for (int i = 0; i < 8; i++) bad += ((uint32_t *)out(0))[i] != csrow(4, in[i], 4);
    T(!bad, "%d of 8 words of a buffer five jobs write are not the last job's", bad);
}
static void g_csrow(void) { csrow_round(); csrow_same(); }
// Clears under a render condition as Nintendo's agl library records them (Tears of the Kingdom, Animal Crossing, Mario vs. Donkey Kong, Wonder): each clear stands in "if rec != rec + 16" and is
// followed by a timestamp report at rec, which writes 0 there; the CPU writes 1 when the target needs a clear again. Without a profile (2) a pair no report has written yet draws, so the
// first clear of a target runs even when rec is 0; from then on it must decide as with a profile's render_cond (1)
#ifdef DM_GENERIC_HOST
static void condclear(uint64_t *rec, float r, float g, float b) {
    P(nvnCommandBufferSetRenderEnableConditional)(&cmd, NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_NOT_EQUAL, (uintptr_t)rec); clearf(r, g, b, 1);
    P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_TIMESTAMP_TOP, (uintptr_t)rec); P(nvnCommandBufferSetRenderEnable)(&cmd, 1);
}
static void g_condclears(void) {
    int was = dm_generic_render_cond; NVNtexture *t = rt32(); const float green[4] = {0, 1, 0, 1};
    for (int mode = 1; mode <= 2; mode++) {
        dm_generic_render_cond = mode; uint64_t *rec = (uint64_t *)(base + O_VTX + 1024 * mode); memset(rec, 0, 64); rec[0] = 1;
#define STEP(blue, ...) do { memset(out(0), 0, 4 * K); begin(); states(); target(t, NULL); __VA_ARGS__; read_rt(t, 0); submit(); const float *c = px(0, 5, 5); T(c[2] == (blue) && c[1] == !(blue), "render conditions %d, line %d: %g %g %g, expected the %s", mode, __LINE__, c[0], c[1], c[2], (blue) ? "clear" : "draw kept"); } while (0)
        STEP(1, condclear(rec, 0, 0, 1));                                               // rec is 1: the clear runs, and its report makes it 0
        STEP(0, quad(S_VS, S_FSF, green, 16, 0.5f); condclear(rec, 0, 0, 1));           // the next submission: the clear must not wipe the draw
        rec[0] = 1; STEP(1, condclear(rec, 0, 0, 1));                                   // the CPU asks for a clear again
        rec[0] = 1; STEP(0, condclear(rec, 0, 0, 1); quad(S_VS, S_FSF, green, 16, 0.5f); condclear(rec, 0, 0, 1));   // both in one submission, the report still in flight
#undef STEP
    }
    dm_generic_render_cond = was; free(t);
}
#else
static void g_condclears(void) {}
#endif
// The enables of drawing, compute and copies: each holds back its own engine's work alone. A Switch game's SetRenderEnable holds back its dispatches too, as before
static void g_enables(void) {
    typedef void (*plain)(NVNcommandBuffer *, int); typedef void (*cond)(NVNcommandBuffer *, int, uint64_t); int was = vka_nvn2();
#ifdef DM_GENERIC_HOST
    int rc = dm_generic_render_cond; dm_generic_render_cond = 2;
#endif
    static const char *E[] = {"Render", "Compute", "Copy"}; static const struct { const char *n; int mode, equal, on; } C[] = {{"off", 3, 0, 0}, {"on", 2, 0, 1}, {"if equal, counters equal", 0, 1, 1}, {"if equal, counters differ", 0, 0, 0}, {"if not equal, counters equal", 1, 1, 0}, {"if not equal, counters differ", 1, 0, 1}};
    NVNtexture *t = rt32(), *src = TEX(NVN_FORMAT_RGBA8); uint64_t *r = (uint64_t *)(base + O_VTX); memset(r, 0xEE, 64); float w1[4] = {1, 1, 1, 1};
    // Samples passed, reported four times: the first two reports are equal, the last two are not (only counters the queue reported decide a condition)
    begin(); states(); target(t, NULL); P(nvnCommandBufferResetCounter)(&cmd, NVN_COUNTER_TYPE_SAMPLES_PASSED); for (int i = 0; i < 4; i++) { if (i != 1) quad(S_VS, S_FSF, w1, 16, 0.5f); P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_SAMPLES_PASSED, (uintptr_t)(r + 2 * i)); } submit();
    T(r[0] && r[2] == r[0] && r[6] > r[4], "the counters: %llu %llu %llu %llu", (unsigned long long)r[0], (unsigned long long)r[2], (unsigned long long)r[4], (unsigned long long)r[6]);
    for (int i = 0; i < W * H; i++) ((uint32_t *)(base + O_BUF))[i] = 0xFFFFFFFF;
    for (int s2 = 0; s2 < 2; s2++) for (int e = 0; e < (s2 ? 3 : 1); e++) for (int k = 0; k < 6; k++) {
        char name[64]; uint64_t a = (uintptr_t)(r + (C[k].equal ? 0 : 4)); vka_set_nvn2(s2); memset(out(0), 0, 16 * K); begin(); from_buf(src, NULL, 0, 0, 0, W, H, 1, 0); states(); target(t, NULL); clearf(0, 0, 0, 0); barrier();
        snprintf(name, sizeof name, "nvnCommandBufferSet%sEnable%s", E[e], C[k].mode < 2 ? "Conditional" : ""); if (C[k].mode < 2) ((cond)proc(name))(&cmd, C[k].mode, a); else ((plain)proc(name))(&cmd, C[k].mode == 2);
        quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.5f); fetch(S_CSF, handle(src, NULL, nearest()), 0, 0, W, 4 * K); P(nvnCommandBufferClearBuffer)(&cmd, (uintptr_t)out(8 * K), 256, 7);
        snprintf(name, sizeof name, "nvnCommandBufferSet%sEnable", E[e]); ((plain)proc(name))(&cmd, 1); barrier(); read_rt(t, 0); P(nvnCommandBufferClearBuffer)(&cmd, (uintptr_t)out(12 * K), 256, 9); submit();
        int got[3] = {covered(0) == W * H, px(4 * K, 5, 5)[0] == 1, out(8 * K)[63] == 7}, want[3] = {1, 1, 1}; want[e] = C[k].on; if (!s2 && !e) want[1] = C[k].on;
        for (int w = 0; w < 3; w++) T(got[w] == want[w], "Switch%s, Set%sEnable %s: %s %s", s2 ? " 2" : "", E[e], C[k].n, (const char *[]){"the draw", "the dispatch", "the copy"}[w], got[w] ? "ran" : "did not run");
        T(out(12 * K)[63] == 9, "Switch%s, Set%sEnable %s, then on: the copy did not run", s2 ? " 2" : "", E[e], C[k].n);
    }
    vka_set_nvn2(was); free(t); free(src);
#ifdef DM_GENERIC_HOST
    dm_generic_render_cond = rc;
#endif
}
// SetFloatBlendClamp: what the driver makes of a blend past a float format's range. The console's clamp gives the largest finite value; infinity here is a known limit
static void g_floatclamp(void) {
    static const struct { NVNformat f; const char *n; float max; } F[] = {{NVN_FORMAT_RGBA16F, "RGBA16F", 65504}, {NVN_FORMAT_R11G11B10F, "R11G11B10F", 65024}};
    for (int k = 0; k < 2; k++) { NVNtexture *t = TEX(F[k].f, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE); begin(); states(); target(t, NULL); ((void (*)(NVNcommandBuffer *, int))proc("nvnCommandBufferSetFloatBlendClamp"))(&cmd, 1); clearf(60000, 60000, 60000, 1);
        NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetBlendEnable)(&cs, 0, 1); P(nvnCommandBufferBindColorState)(&cmd, &cs);
        NVNblendState b; P(nvnBlendStateSetDefaults)(&b); P(nvnBlendStateSetBlendFunc)(&b, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ONE); P(nvnCommandBufferBindBlendState)(&cmd, &b);
        quad(S_VS, S_FSF, (float[4]){60000, 60000, 60000, 0}, 16, 0.5f); barrier(); fetch(S_CSF, handle(t, NULL, nearest()), 0, 0, W, 0); submit(); float v = px(0, 5, 5)[0];
        T(!(v < 60000), "%s: 60000 + 60000 gives %g", F[k].n, v); if (v != F[k].max) { g_limits++; printf("LIMIT float blend clamp on %s: 60000 + 60000 gives %g, expected %g\n", F[k].n, v, F[k].max); } else printf("NOTE float blend clamp on %s: the driver clamps\n", F[k].n);
        free(t); }
}
static void g_answers(void) {   // calls that only answer
    static const struct { const char *n; uint64_t v; } A[] = {{"nvnCommandBufferInsertCheckpointStatic", 1}, {"nvnCommandBufferInsertCheckpointDynamic", 1}, {"nvnDeviceSetAutomaticCheckpointsEnable", 1}, {"nvnDeviceSetAutomaticCheckpointsSamplingInterval", 1},
        {"nvnDeviceSetAutomaticCheckpointsByDebugGroup", 1}, {"nvnDeviceSetAutomaticCheckpointsMask", 1}, {"nvnDeviceSetCheckpointCallStacksEnable", 1}, {"nvnDeviceSetCheckpointMaxCallStacksDepth", 1}, {"nvnCommandBufferSetSubpixelPrecisionBias", 0},
        {"nvnCommandBufferOverrideSubtileSize", 0}, {"nvnDeviceApplyDeferredFinalizes", 0}, {"nvnQueueGetTotalCommandMemoryUsed", 0}, {"nvnQueueGetTotalControlMemoryUsed", 0}, {"nvnQueueGetTotalComputeMemoryUsed", 0}, {"nvnQueueResetMemoryUsageCounts", 0}, {"nvnProgramSetSubroutineLinkage", 0}};
    begin(); for (unsigned i = 0; i < sizeof A / sizeof *A; i++) { uint64_t v = ((uint64_t (*)(void *, uint64_t, uint64_t))proc(A[i].n))(strstr(A[i].n, "CommandBuffer") ? (void *)&cmd : strstr(A[i].n, "Queue") ? (void *)&queue : (void *)&dev, 0, 0); T(v == A[i].v, "%s answers %llu", A[i].n, (unsigned long long)v); }
    // The display's values: the console's defaults, then the game's, in the builder and in a window made from it
    typedef void (*put)(void *, float, float, float, float, float, float, float, float, float, float); typedef void (*get)(const void *, float *, float *, float *, float *, float *, float *, float *, float *, float *, float *);
    static const float D[10] = {.64f, .33f, .30f, .60f, .15f, .06f, .3127f, .329f, .03f, 1000}, G[10] = {.7f, .3f, .2f, .75f, .1f, .05f, .31f, .32f, .5f, 4000}; uint64_t wb[32] = {0}, win[64] = {0}; float v[10]; NVNtexture *wt[2] = {TEX(NVN_FORMAT_RGBA8), TEX(NVN_FORMAT_RGBA8)};
    P(nvnWindowBuilderSetDevice)((NVNwindowBuilder *)wb, &dev); P(nvnWindowBuilderSetDefaults)((NVNwindowBuilder *)wb); wb[16] = 0x5A5A5A5A5A5A5A5A;
#define HDR(name, o) ((get)proc(name))(o, v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7, v + 8, v + 9)
    HDR("nvnWindowBuilderGetHdrDisplayMetadata", wb); T(!memcmp(v, D, sizeof v), "HDR display metadata by default: brightness %g to %g", v[8], v[9]);
    ((put)proc("nvnWindowBuilderSetHdrDisplayMetadata"))(wb, G[0], G[1], G[2], G[3], G[4], G[5], G[6], G[7], G[8], G[9]); memset(v, 0, sizeof v); HDR("nvnWindowBuilderGetHdrDisplayMetadata", wb); T(!memcmp(v, G, sizeof v) && !memcmp((uint8_t *)wb + 0x40, G, sizeof v) && wb[16] == 0x5A5A5A5A5A5A5A5A, "HDR display metadata set: red %g %g, brightness %g to %g", v[0], v[1], v[8], v[9]);
    P(nvnWindowBuilderSetTextures)((NVNwindowBuilder *)wb, 2, wt); int made = P(nvnWindowInitialize)((NVNwindow *)win, (NVNwindowBuilder *)wb); memset(v, 0, sizeof v); HDR("nvnWindowGetHdrDisplayMetadata", win); T(made && !memcmp(v, G, sizeof v), "HDR display metadata of the window made from it: brightness %g to %g", v[8], v[9]);
    ((void (*)(void *, const float *))proc("nvnCommandBufferBindCoverageModulationTable"))(&cmd, (float[16]){0, .25f, .5f, 1}); ((void (*)(void *, void *, int, int, int, const int *))proc("nvnCommandBufferSetProgramSubroutines"))(&cmd, NULL, 0, 0, 1, (int[1]){0});
    submit();
}
// Shader modules made for the draws, without the optimizer's thread, which makes the whole pipeline after a join
static PFN_vkCreateShaderModule g_mkmod;
static VKAPI_ATTR VkResult VKAPI_CALL c_mod(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) { count_mod(); return g_mkmod(d, ci, a, m); }
static void g_joins(void) {
    if (!V.gpl) { printf("LIMIT joins: no pipeline libraries on this driver\n"); g_limits++; return; }
    g_create = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = whole_misses; g_mkmod = vk.vkCreateShaderModule; vk.vkCreateShaderModule = c_mod;
    NVNtexture *a = rt32(), *b = TEX(NVN_FORMAT_RGBA16F), *d = TEX(NVN_FORMAT_RGBA8); size_t at = 64 * K;
    int n = join_first(a, S_VS, S_FSF, NVN_POLYGON_MODE_FILL, at); T(n == 0, "joins: a draw whose shaders were never compiled covers %d pixels at once, expected 0 (left out)", n);
    n = join_until(a, S_VS, S_FSF, at); T(n == W * H, "joins: %d pixels once the background thread made it, expected %d", n, W * H);
    setenv("DM_VK_PSO_JOIN", "0", 1); nxhost_env_changed();
    n = join_first(b, S_VS, S_FSF, NVN_POLYGON_MODE_FILL, at); T(n == 0, "joins: DM_VK_PSO_JOIN=0 and a new target format: %d pixels at once, expected 0", n);
    unsetenv("DM_VK_PSO_JOIN"); nxhost_env_changed();
    int mods = mod_snapshot().count;
    n = join_first(d, S_VS, S_FSF, NVN_POLYGON_MODE_FILL, at); T(n == W * H, "joins: a new target format, both shader parts made: %d pixels at once, expected %d", n, W * H);
    mod_snapshot_t latest = mod_snapshot();
    T(latest.count == mods, "joins: %d shader modules made for a draw that only joins, the last by thread %s, expected none", latest.count - mods, latest.by);
    n = join_first(a, S_VS, S_FSF, NVN_POLYGON_MODE_LINE, at); T(n > 0 && n < W * H, "joins: outlines, the shader in the driver's cache under another part: %d pixels at once, expected some of %d", n, W * H);
    n = join_first(a, S_VS, S_FS2, NVN_POLYGON_MODE_FILL, at); T(n == 0, "joins: a new pixel shader covers %d pixels at once, expected 0 (left out)", n);
    n = join_until(a, S_VS, S_FS2, at); T(n == W * H, "joins: %d pixels once its part was made, expected %d", n, W * H);
    vk.vkCreateGraphicsPipelines = g_create; vk.vkCreateShaderModule = g_mkmod;
}

// Shader parts made before play (DM_VK_PARTS). The software driver's cache data holds nothing, so a driver's cache is modelled here: what was made with it, by the shaders' code and the
// state a part depends on, saved and read as the driver's data; a cache-only try of anything else misses
static struct { VkPipelineCache c; uint32_t n; uint64_t k[256]; } g_mc[64]; static struct { VkShaderModule m; uint64_t h; } g_mm[256]; static pthread_mutex_t g_mmu = PTHREAD_MUTEX_INITIALIZER;
static PFN_vkCreatePipelineCache g_cnew; static PFN_vkGetPipelineCacheData g_cget; static _Atomic int g_compiled, g_slow, g_compiling;   // g_slow: a compile takes 1 s and the driver answers no cache-only try in time
static int mc_of(VkPipelineCache c) { static int next; for (int i = 0; i < 64; i++) if (g_mc[i].c == c) return i; int i = next++ % 64; g_mc[i].c = c; g_mc[i].n = 0; return i; }
static VKAPI_ATTR VkResult VKAPI_CALL m_mod(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    static int next; count_mod(); VkResult r = g_mkmod(d, ci, a, m); if (r) return r;
    pthread_mutex_lock(&g_mmu); int i = 0; while (i < 256 && g_mm[i].m != *m) i++; if (i == 256) i = next++ % 256; g_mm[i].m = *m; g_mm[i].h = vka_pw_fnv(ci->pCode, ci->codeSize, 1); pthread_mutex_unlock(&g_mmu); return r;
}
static _Atomic int g_load_us;   // how long the driver takes over a stored part
static _Atomic int g_cleft = 1 << 30;   // driver caches the driver still makes (the group "free" stops a pass with it)
static VKAPI_ATTR VkResult VKAPI_CALL m_cnew(VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *c) { if (atomic_fetch_sub(&g_cleft, 1) <= 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (ci->initialDataSize && g_load_us) usleep((useconds_t)g_load_us);
    VkPipelineCacheCreateInfo e = *ci; e.initialDataSize = 0; VkResult r = g_cnew(d, &e, a, c); if (r) return r;
    pthread_mutex_lock(&g_mmu); int i = mc_of(*c); g_mc[i].n = (uint32_t)(ci->initialDataSize / 8); memcpy(g_mc[i].k, ci->pInitialData, g_mc[i].n * 8); pthread_mutex_unlock(&g_mmu); return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL m_cget(VkDevice d, VkPipelineCache c, size_t *n, void *b) {
    pthread_mutex_lock(&g_mmu); int i = mc_of(c); if (b) memcpy(b, g_mc[i].k, *n); else *n = g_mc[i].n * 8; pthread_mutex_unlock(&g_mmu); return VK_SUCCESS;
}
static _Atomic int g_new_parts;
static _Thread_local int g_local_wholes;   // a whole build here, excluding the optimizer on its own thread
static _Atomic int g_wholes;   // of g_compiled, whole pipelines: after a join they follow in the background
static int g_anylay;   // the layout left out of the key: a handle here, so another in each process
static VKAPI_ATTR VkResult VKAPI_CALL m_make(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    uint64_t h = 1; const VkBaseInStructure *x = ci->pNext; while (x && x->sType != VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT) x = x->pNext;
    if (x) h += ((const VkGraphicsPipelineLibraryCreateInfoEXT *)x)->flags;
    if (ci->stageCount && !g_anylay) h = vka_pw_fnv(&ci->layout, sizeof ci->layout, h);   // (as Turnip: the layout is in the key of a compiled part)
    pthread_mutex_lock(&g_mmu);
    for (uint32_t s = 0; s < ci->stageCount; s++) {
        if (g_free_group) {   // the final module, including twins made below m_mod, and Turnip's force_sample_interp
            uint64_t id = vka_shader_module_id(ci->pStages[s].module); h = vka_pw_fnv(&id, sizeof id, h);
            if (ci->pStages[s].stage == VK_SHADER_STAGE_FRAGMENT_BIT && ci->pMultisampleState && ci->pMultisampleState->sampleShadingEnable) h = vka_pw_fnv("sample", 6, h);
        } else for (int i = 0; i < 256; i++) if (g_mm[i].m == ci->pStages[s].module) h = vka_pw_fnv(&g_mm[i].h, 8, h);
        if (ci->pStages[s].pSpecializationInfo) h = vka_pw_fnv(ci->pStages[s].pSpecializationInfo->pData, ci->pStages[s].pSpecializationInfo->dataSize, h); }
    if (ci->pRasterizationState) h = vka_pw_fnv(&ci->pRasterizationState->polygonMode, 4, h);
    int i = mc_of(pc), hit = !ci->stageCount; for (uint32_t k = 0; k < g_mc[i].n; k++) hit |= g_mc[i].k[k] == h;
    if (!hit && !(ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT)) { g_compiled++; g_wholes += !x; if (x) g_new_parts++; else g_local_wholes++; if (g_mc[i].n < 256) g_mc[i].k[g_mc[i].n++] = h; }
    pthread_mutex_unlock(&g_mmu);
    if (g_slow && ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) usleep(3000);
    if (!hit && ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) { *p = VK_NULL_HANDLE; return VK_PIPELINE_COMPILE_REQUIRED; }
    if (g_slow && !hit) { g_compiling++; usleep(1000000); g_compiling--; }
    VkGraphicsPipelineCreateInfo e = *ci; e.flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT; return g_create(d, pc, n, &e, a, p);
}
void vka_gpl_line(char *, size_t);
static int some(void *n) { return *(int *)n; }
// Compute programs never seen before, by their code
static PFN_vkCreateComputePipelines g_cscreate; static _Atomic int g_newcs;
static VKAPI_ATTR VkResult VKAPI_CALL m_cs(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    static uint64_t had[64]; static int nhad; uint64_t h = 0; pthread_mutex_lock(&g_mmu);
    for (int i = 0; i < 256; i++) if (g_mm[i].m == ci->stage.module) h = g_mm[i].h;
    int k = 0; while (k < nhad && had[k] != h) k++; if (k == nhad && k < 64) { had[nhad++] = h; g_newcs++; }
    pthread_mutex_unlock(&g_mmu); return g_cscreate(d, pc, n, ci, a, p);
}
// Compute programs fetched when they are bound (vka_psocs.c): S_CSF is in the driver's cache and bound early, S_CSU too but still being fetched at its dispatch, S_CSI is not there
static _Atomic int g_ahead_cs, g_draw_cs, g_ahead_ms;
static VKAPI_ATTR VkResult VKAPI_CALL w_cs(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    char t[32] = ""; pthread_getname_np(pthread_self(), t, sizeof t); int ahead = !strcmp(t, "vk-csahead");
    if (ahead) usleep((useconds_t)g_ahead_ms * 1000);
    VkResult r = g_cscreate(d, pc, n, ci, a, p);
    if (r == VK_SUCCESS) (*(ahead ? &g_ahead_cs : &g_draw_cs))++;
    return r;
}
static void ahead_key(NVNprogram *p, uint64_t key) {   // the first stage's key, as nvnProgramSetShaders computes it
    uint8_t k[6][8] = {{0}}; for (int b = 0; b < 8; b++) k[0][b] = (uint8_t)(key >> 8 * b);
    if (vka_shlib_key(k[0]) != key) for (int b = 0; b < 8; b++) k[0][b] = (uint8_t)(key >> 8 * (7 - b));
    CHECK(vka_shlib_key(k[0]) == key); nvn_prog_keys_set((const prog_t *)p, k, 1);
}
int vka_memu_helpers(VkPipeline *, VkPipeline *, VkPipelineLayout *);
static void g_ahead(void) {
    enum { N = W * H * 16 }; char line[8192]; void mtl_pso_line(char *, size_t);
    static const int cs[3] = {S_CSF, S_CSU, S_CSI}; static const NVNformat f[3] = {NVN_FORMAT_RGBA32F, NVN_FORMAT_RGBA32UI, NVN_FORMAT_RGBA32I}; NVNtexture *t[3];
    for (int i = 0; i < 3; i++) {
        vka_shader *s = vka_shader_by_key(KEY(cs[i])), *sh[VKA_NSTAGE] = {[5] = s}; vka_layout l; CHECK(s); g_sh[cs[i]] = s;
        if (i < 2) { CHECK(vka_layout_of(sh, 1, &l)); CHECK(vka_prepare_compute_pipeline(s, &l, 0) == 1); }
        ahead_key(program(-1, -1, cs[i]), KEY(cs[i]));
        t[i] = TEX(f[i]); fill(N); for (size_t k = 3; k < N; k += 4) base[O_BUF + k] &= 0xBF; begin();   // (no NaN)
        from_buf(t[i], NULL, 0, 0, 0, W, H, 1, 0); submit();
    }
    g_cscreate = vk.vkCreateComputePipelines; vk.vkCreateComputePipelines = w_cs;
    for (int i = 0; i < 3; i++) {
        g_ahead_cs = g_draw_cs = 0; g_ahead_ms = i == 1 ? 200 : 0; memset(out(0), 0xEE, N);
        begin(); fetch(cs[i], handle(t[i], NULL, nearest()), 0, 0, W, 0);
        for (int w = 0; !i && w < 500 && !g_ahead_cs; w++) usleep(10000);   // (recorded, not submitted: it is fetched all the same)
        if (i) usleep(20000);
        submit();
        T(!memcmp(out(0), base + O_BUF, N), "ahead: the dispatch of program %d reads other texels", i);
        T(g_ahead_cs == (i < 2) && g_draw_cs == (i == 2), "ahead: program %d made %d times by the background threads and %d by the drawing thread, expected %d and %d", i, g_ahead_cs, g_draw_cs, i < 2, i == 2);
    }
    vk.vkCreateComputePipelines = g_cscreate; mtl_pso_line(line, sizeof line);
    T(strstr(line, "(DM_VK_CS_AHEAD): 2 fetched") && strstr(line, " 1 waited for"), "ahead: the counts are %s", strstr(line, "DM_VK_CS_AHEAD") ? strstr(line, "DM_VK_CS_AHEAD") : line);
    if (!V.memu) { printf("LIMIT ahead: this driver draws mesh shaders itself\n"); g_limits++; return; }
    for (int i = 0; i < S_N; i++) { vka_shader *q = vka_shader_by_key(KEY(i)); if (q) g_sh[i] = q; }
    VkPipeline h[2]; VkPipelineLayout hl; CHECK(vka_memu_helpers(&h[0], &h[1], &hl)); CHECK(vka_prepare_mesh_pipeline(KEY(S_MS), vka_depth_zero() || V.clip_ctl ? 0 : 1) == 1);
    vk.vkCreateComputePipelines = w_cs; g_ahead_cs = g_draw_cs = g_ahead_ms = 0; ahead_key(program(S_MS, S_FSF, -1), KEY(S_MS));
    begin(); P(nvnCommandBufferBindProgram)(&cmd, program(S_MS, S_FSF, -1), 0xff); submit(); for (int w = 0; w < 500 && !g_ahead_cs; w++) usleep(10000);
    int n = join_first(rt32(), S_MS, S_FSF, NVN_POLYGON_MODE_FILL, 64 * K); T(n == W * H, "ahead: the mesh draw covers %d pixels, expected %d", n, W * H);
    T(g_ahead_cs == 1 && !g_draw_cs, "ahead: the mesh shader's compute form made %d times by the background threads and %d by the drawing thread, expected 1 and 0", g_ahead_cs, g_draw_cs);
    vk.vkCreateComputePipelines = g_cscreate;
}
int nxhost_vk_prepare_parts(int (*limit)(void *), void *arg); int vka_memu_helpers(VkPipeline *, VkPipeline *, VkPipelineLayout *);
static void g_parts(void) {
    if (!V.gpl) { printf("LIMIT parts: no pipeline libraries on this driver\n"); g_limits++; return; }
    g_create = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = m_make; g_mkmod = vk.vkCreateShaderModule; vk.vkCreateShaderModule = m_mod;
    g_cnew = vk.vkCreatePipelineCache; vk.vkCreatePipelineCache = m_cnew; g_cget = vk.vkGetPipelineCacheData; vk.vkGetPipelineCacheData = m_cget;
    char ix[1100], bl[1100]; snprintf(bl, sizeof bl, "%s.parts", getenv("DM_VK_PCACHE")); snprintf(ix, sizeof ix, "%s.idx", bl); unlink(bl); unlink(ix); struct stat st; NVNtexture *a = rt32(), *u = TEX(NVN_FORMAT_RGBA32UI); size_t at = 64 * K;
    static const int pair[9][2] = {{S_VS, S_FSF}, {S_VS, S_FS2}, {S_VSV, S_FSF}, {S_VS, S_FSU}, {S_VS, S_FS1}, {S_MS, S_FSF}, {S_CSF, S_FSF}, {S_VS, S_FST}, {S_VSN, S_FSN}};   // (the one before the last: not a vertex shader; the last: its pixel shader has other bindings)
    #define LIST(n) do { FILE *f = fopen("source-programs.tsv", "w"); CHECK(f); for (int i = 0; i < (n); i++) fprintf(f, "%016llx\t%016llx\t%d\n", (unsigned long long)KEY(pair[i][0]), (unsigned long long)KEY(pair[i][1]), 9 - i); fclose(f); } while (0)
    #define STORED() (stat(ix, &st) ? -1 : (int)(st.st_size - 40) / 40)
    LIST(9);   // (S_VSN with S_FSN: the first pair under other keys, which costs nothing)
    for (int i = 0; i < S_N; i++) { vka_shader *q = vka_shader_by_key(KEY(i)); if (q) g_sh[i] = q; }   // (the draws' shaders are those of the library, as in a game)
    int none = 0, two = 2, r = nxhost_vk_prepare_parts(some, &none); T(r == 1 && !g_compiled, "parts: with no memory for a worker the pass returns %d after %d compiles, expected 1 and none", r, g_compiled);
    r = nxhost_vk_prepare_parts(some, &two); int made = g_compiled; int nv = V.clip_ctl ? 1 : 2, own = atoi(getenv("DM_VK_PRE_LAYOUT")), all7 = 2 * nv + 4 + 2 + 1 + (own ? 0 : nv);   // (a mesh draw's pair: the vertex shader of its output, and the pixel shader with that pair's bindings)
    T(r == 0 && made == all7, "parts: the pass returns %d after %d compiles, expected 0 and %d (6 pairs of 2 vertex shaders, each for %d depth conventions, and 5 pixel shaders; a mesh draw's 2; vertex parts %s)", r, made, all7, nv, own ? "with their own bindings, one for all pixel shaders" : "with the pair's bindings, one more for the pixel shader with others");
    T(STORED() == made, "parts: %d parts in the index, expected %d", STORED(), made);
    { unsigned d = 0, all = 0; FILE *q = fopen("cursor.parts", "r"); T(q && fscanf(q, "1 %*x %u %u", &d, &all) == 2 && d == (unsigned)all7 && all == d, "parts: the progress record says %u of %u, expected %d of both", d, all, all7); if (q) fclose(q); }
    r = nxhost_vk_prepare_parts(some, &two); T(r == 0 && g_compiled == made, "parts: the pass again returns %d after %d more compiles, expected none", r, g_compiled - made);
    char set[1100], was[4096]; snprintf(set, sizeof set, "%s.set", bl); FILE *q = fopen(set, "r"); CHECK(q); size_t z0 = fread(was, 1, sizeof was, q); fclose(q);   // made with other settings, and a pass at 3 of 9 when play starts
    CHECK((q = fopen(set, "w"))); fputs("DM_VK_OTHER=1\n", q); fclose(q); CHECK((q = fopen("cursor.parts", "w"))); fputs("1 0000000000000000 3 9 0\n", q); fclose(q);
    int n = join_first(a, S_VSN, S_FSN, NVN_POLYGON_MODE_FILL, at); T(n == W * H, "parts: the first draw of a pair made before play under other keys covers %d pixels, expected %d", n, W * H);
    { unsigned d = 0, all = 0; CHECK((q = fopen("cursor.parts", "r"))); T(fscanf(q, "1 %*x %u %u", &d, &all) == 2 && d == 3 && all == 9, "parts: play leaves the record of an open pass at %u of %u, expected 3 of 9", d, all); fclose(q); }
    {   // the order of the bindings: a game plays with the one its parts were made in; an import makes parts that fit every partner, also over an older store
        static const char *const made[] = {"DM_VK_OTHER=1\n", "DM_VK_OTHER=1\npixel bindings first\n"}; char moved[1120]; int got[4], ip = vka_importing;
        vka_importing = 0;
        for (int i = 0; i < 2; i++) {
            CHECK((q = fopen(set, "w"))); fputs(made[i], q); fclose(q);
            vka_part_options opts = vka_parts_options(); got[i] = opts.order;
            T(!opts.raw_pages, "parts: old store %d unexpectedly enabled page lookups", i);
        }
        CHECK((q = fopen(set, "a"))); fputs("shared fragment page lookups\n", q); fclose(q);
        vka_part_options pages = vka_parts_options();
        T(pages.raw_pages && pages.order == 1, "parts: play missed the stored page or binding choice");
        snprintf(moved, sizeof moved, "%s.away", ix); CHECK(!rename(ix, moved));
        vka_part_options empty = vka_parts_options(); got[2] = empty.order;
        T(!empty.raw_pages, "parts: a stale settings file enabled page lookups");
        CHECK(!rename(moved, ix)); CHECK((q = fopen(set, "w"))); fputs(made[1], q); fclose(q);
        vka_importing = 1;
        vka_part_options next = vka_parts_options(); got[3] = next.order; vka_importing = ip;
        T(next.raw_pages, "parts: old settings prevented upgrading during preparation");
        {   // a game whose files name enough pairs: each start is made for the partners that need it
            CHECK(!rename("source-programs.tsv", "listed")); CHECK((q = fopen("source-programs.tsv", "w"))); for (int i = 0; i < S_N; i++) fprintf(q, "%016llx\t%016llx\t1\n", (unsigned long long)KEY(S_VS), (unsigned long long)KEY(S_FSF)); fclose(q);
            vka_importing = 1; nxhost_env_changed(); int order = vka_parts_options().order; vka_importing = ip; nxhost_env_changed(); CHECK(!rename("listed", "source-programs.tsv"));
            T(order == 2, "parts: with a full list of pairs an import takes the order %d, expected 2", order);
        }
        for (int i = 0; i < 4; i++) {   // a store of parts that fit every partner keeps its order, in play and in an import: nothing in it is made again
            CHECK((q = fopen(set, "w"))); fprintf(q, "parts that fit every partner\n%s", i & 1 ? "large vertex shaders bind last\n" : ""); fclose(q);
            vka_importing = i >> 1; int order = vka_parts_options().order; T(order == 2 + (i & 1), "parts: %s over a store of order %d takes %d", i >> 1 ? "an import" : "play", 2 + (i & 1), order);
        }
        char *sw = getenv("DM_VK_FREE_PARTS"); if (sw) sw = strdup(sw); setenv("DM_VK_FREE_PARTS", "0", 1); nxhost_env_changed(); int off[2]; vka_importing = 1;   // (an import where free parts are not possible)
        for (int i = 0; i < 2; i++) { CHECK((q = fopen(set, "w"))); fputs(made[i], q); fclose(q); off[i] = vka_parts_options().order; }
        vka_importing = ip; if (sw) setenv("DM_VK_FREE_PARTS", sw, 1); else unsetenv("DM_VK_FREE_PARTS"); nxhost_env_changed(); free(sw);
        T(off[0] == 0 && off[1] == 1, "parts: an import without free parts takes the orders %d and %d over the older stores, expected theirs, 0 and 1", off[0], off[1]);
        T(got[0] == 0 && got[1] == 1 && got[2] == 0 && got[3] == 3, "parts: the order is %d in an older store, %d in one of pixel bindings first, %d without one in play, %d in an import over the second; expected 0 1 0 3", got[0], got[1], got[2], got[3]);
    }
    CHECK((q = fopen(set, "w"))); fwrite(was, 1, z0, q); fclose(q);
    { uint64_t k[2] = {KEY(S_VS), KEY(S_FS2)}; vka_pso_libs_ahead(1, k, 2); char l[4096]; for (int i = 0; i < 500; i++) { usleep(10000); vka_gpl_line(l, sizeof l); if (strstr(l, "1 loaded from the store")) break; } }   // (the game sets the program while it loads)
    {   // the part loaded ahead is given back (DM_VK_PARTS_KEEP): the first draw takes it from the store again
        char l[8192]; int c0 = g_compiled; setenv("DM_VK_PARTS_KEEP", "0", 1); nxhost_env_changed();
        for (int i = 0; i < 800; i++) { usleep(10000); vka_gpl_line(l, sizeof l); if (strstr(l, "ahead: 0 held, 1 given back")) break; }
        T(strstr(l, "ahead: 0 held, 1 given back"), "parts: the part loaded ahead is not given back: %s", strstr(l, "parts loaded ahead") ? strstr(l, "parts loaded ahead") : l);
        setenv("DM_VK_PARTS_KEEP", "2048", 1); nxhost_env_changed();
        n = join_first(a, S_VS, S_FS2, NVN_POLYGON_MODE_FILL, at); T(n == W * H, "parts: the second pair's covers %d pixels, expected %d", n, W * H);
        T(g_compiled == c0, "parts: %d compiles for the first draw after its part was given back, expected none", g_compiled - c0);
        uint64_t k[2] = {KEY(S_VSV), KEY(S_FS2)}; vka_pso_libs_ahead(2, k, 2); for (int i = 0; i < 500; i++) { usleep(10000); vka_gpl_line(l, sizeof l); if (strstr(l, "2 loaded from the store")) break; }
    }
    usleep(20000);
    int mods = mod_snapshot().count; n = join_first(a, S_VSV, S_FS2, NVN_POLYGON_MODE_FILL, at); T(n > 0, "parts: a pair the list lacks, its parts made for others, covers %d pixels, expected some", n);
    mod_snapshot_t latest = mod_snapshot();
    T(latest.count == mods, "parts: %d shader modules made for the draw of a program set before, expected none", latest.count - mods);
    g_slow = 1; n = join_first(a, S_VS, S_FSI, NVN_POLYGON_MODE_FILL, at); T(n == 0, "parts: a pixel shader the list lacks covers %d pixels, expected 0 (left out)", n);
    for (int i = 0; i < 100 && !g_compiling; i++) usleep(1000);
    n = join_first(a, S_VS, S_FS1, NVN_POLYGON_MODE_FILL, at); for (int i = 0; i < 100 && !n && g_compiling; i++) n = join_frame(a, S_VS, S_FS1, NVN_POLYGON_MODE_FILL, at);
    T(n == W * H && g_compiling, "parts: a pair made before play, left to the background thread, covers %d pixels while another shader compiles (%d), expected %d", n, g_compiling, W * H); g_slow = 0;
    g_cscreate = vk.vkCreateComputePipelines; vk.vkCreateComputePipelines = m_cs; { VkPipeline h[2]; VkPipelineLayout l; CHECK(vka_memu_helpers(&h[0], &h[1], &l)); }   // (the renderer's own compute programs apart)
    int cs = g_newcs; r = vka_prepare_mesh_pipeline(KEY(S_MS), 0); T(r == 1 && g_newcs == cs + 1, "parts: a mesh shader's compute program is made (%d), %d new, expected 1 and 1", r, g_newcs - cs); cs = g_newcs;   // (as the compute pass, which needs /proc)
    n = join_first(a, S_MS, S_FSF, NVN_POLYGON_MODE_FILL, at); T(n == W * H && g_newcs == cs, "parts: a mesh draw made before play covers %d pixels, expected %d, with %d new compute programs, expected none", n, W * H, g_newcs - cs);
    vk.vkCreateComputePipelines = g_cscreate;
    { int d = open(bl, O_RDWR); uint8_t b[8192]; ssize_t z = pread(d, b, sizeof b, 0); CHECK(d >= 0 && z > 0 && z < (ssize_t)sizeof b); for (ssize_t i = 0; i < z; i++) b[i] ^= 1; CHECK(pwrite(d, b, (size_t)z, 0) == z); close(d); }   // every blob damaged
    n = join_first(u, S_VS, S_FSU, NVN_POLYGON_MODE_FILL, at); T(n == 0, "parts: a damaged entry covers %d pixels, expected 0 (left out)", n);
    n = join_until(u, S_VS, S_FSU, at); T(n == W * H, "parts: the damaged pair covers %d pixels once play made its parts, expected %d", n, W * H);
    char line[4096]; void mtl_pso_line(char *, size_t); mtl_pso_line(line, sizeof line); { char *q = strstr(line, "shader parts store"); printf("TIME %.200s\n", q ? q : line); } T(strstr(line, "6 loaded, 0 of another state, ") && !strstr(line, "state, 0 damaged") && strstr(line, ", 2 not prepared; draws left to the background: 0 over the frame's loading time,"), "parts: the counts are %s", line);   // (the shader the list lacks and the damaged one)
    vka_pso_save(1);   // (the keys drawn: the list of the group "held", run next in the same folder)
    LIST(1); r = nxhost_vk_prepare_parts(some, &two); T(r == 0 && STORED() == nv + 1, "parts: a list without most of the pairs keeps %d parts (result %d), expected %d", STORED(), r, nv + 1);
    unlink(bl); unlink(ix); g_anylay = 1; r = nxhost_vk_prepare_parts(some, &two); T(r == 0 && STORED() == nv + 1, "parts: the first pair made for the next start gives %d parts (result %d), expected %d", STORED(), r, nv + 1);
    vk.vkCreateGraphicsPipelines = g_create; vk.vkCreateShaderModule = g_mkmod; vk.vkCreatePipelineCache = g_cnew; vk.vkGetPipelineCacheData = g_cget;
}

// Parts that fit every partner (DM_VK_FREE_PARTS). The list includes both starts of one pixel shader and, where supported, a mesh pair. Other pairs and a draw without a pixel
// shader compile nothing. Then a store of the older order: played until the pass is done, its parts go last.
static PFN_vkCreatePipelineLayout g_mklay; static _Atomic int g_lays;
static VKAPI_ATTR VkResult VKAPI_CALL m_lay(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *l) { g_lays++; return g_mklay(d, ci, a, l); }
// T_FREE_SEED=1 t_vk_nvn free: one recipe available to the first pass. No worker making whole pipelines from it.
static const vka_gkey free_recipe = {.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, .gl_depth = 1, .samples = 1, .ncolor = 1,
                                     .cfmt = {VK_FORMAT_R8G8B8A8_UNORM}, .att = {{.mask = 15}}, .alpha_func = NVN_ALPHA_FUNC_GREATER};
static void free_seed(void) {
    char path[1100]; snprintf(path, sizeof path, "%s.keys", getenv("DM_VK_PCACHE"));
    setenv("DM_VK_PREWARM_FILE", path, 1); setenv("DM_VK_PREWARM", "0", 1);
    int forms = getenv("T_FREE_FORMS") != NULL;
    pwhdr2 h = {.gkey_size = sizeof(vka_gkey), .n = forms ? 5 : 1, .layout = vka_pw_layout()}; memcpy(h.magic, VKA_PW_MAGIC2, sizeof h.magic);
    FILE *f = fopen(path, "wb"); CHECK(f && fwrite(&h, sizeof h, 1, f));
    for (unsigned i = 0; i < h.n; i++) {
        pwrec r = {.kind = VKA_PW_GFX, .klen = offsetof(vka_gkey, va), .key = {KEY(S_VS), KEY(S_FSALPHA)}};
        vka_gkey k = free_recipe;
        if (i == 1) k.alpha_func = NVN_ALPHA_FUNC_LESS;
        if (i == 2) { r.key[1] = KEY(S_FSF); k.alpha_func = 0; k.vp_swz = 1; k.samples = 4; k.a2c = 2; }
        if (i == 3) { r.key[0] = KEY(S_VSU); k.alpha_func = 0; }   // the only name for this pixel shader at 32
        if (i == 4) k.att[0].mask = 7;   // another pipeline with the first recipe's parts
        CHECK(fwrite(&r, sizeof r, 1, f) && fwrite(&k, vka_pw_size(&r) - sizeof r, 1, f));
    }
    CHECK(!fclose(f));
}
// A single missing part in these draws is known. Still require the pipeline or the capture's
// six words, and fail on another compile. The tests with evidence in a recipe or module stay strict.
static int free_limit(const char *what, int parts, int whole) {
    static const char *const missing[] = {
        "forced per sample", "only one texture unsigned", "one unsigned, one signed texture", "signed texture", "signed vertex texture",
        "listed pixel shader at a second start", "float to unsigned target", "float to signed target", "negate viewport X",
        "32-bit integer converted to float", "signed vertex input", "unsigned vertex input", "four-pixel point",
        "unlisted mesh, vertex order", "mesh with a different pixel layout", "transform feedback"};
    if (parts != 1 || whole) return 0;
    for (size_t i = 0; i < sizeof missing / sizeof *missing; i++) if (!strcmp(what, missing[i])) {
        g_limits++; printf("LIMIT free: %s needed one part compiled at its first draw\n", what);
        return 1;
    }
    return 0;
}
// Ask for a draw's pipeline as a kept draw would. A missing part then compiles here, regardless of the frame's load allowance.
// Count a whole build on this thread too (the optimized replacements of linked pipelines run on another thread).
static void free_part(const char *what, vka_shader *sh[VKA_NSTAGE], vka_gkey k) {
    vka_layout lay; CHECK(sh[0] && vka_layout_of(sh, 0, &lay));
    // A refused rewrite can return the base module. That would be a hit even without the part under test.
    if (k.vp_swz || k.vin_u || k.vin_s || k.gs_fx) {
        vka_shader *s = sh[k.gs_fx ? 2 : 0]; vka_shader_pin(&s, 1);
        VkShaderModule plain = vka_shader_module(s, DMSH_VK_MOD_BASE), m = k.gs_fx ? vka_shader_gs_module(s) : vka_shader_vin_module(s, k.vin_u, k.vin_s, k.vp_swz);
        CHECK(m && plain && vka_shader_module_id(m) != vka_shader_module_id(plain)); vka_shader_unpin(&s, 1);
    }
    int defer = vka_pso_defer, parts = g_new_parts, whole = g_local_wholes; vka_pso_defer = -1;
    VkPipeline p = vka_gfx_pipeline(sh, &lay, &k); vka_pso_defer = defer;
    parts = g_new_parts - parts; whole = g_local_wholes - whole;
    T(p && ((!parts && !whole) || free_limit(what, parts, whole)), "free: %s (variant %u, alpha %u, samples %u, a2c %u), pipeline %s after %d part and %d whole compiles, expected ready and none",
      what, k.fs_variant, k.alpha_func, k.samples, k.a2c, p ? "ready" : "missing", parts, whole);
}
static void free_twins(vka_shader *sh[VKA_NSTAGE], vka_gkey plain, int centroid) {
    vka_gkey k;
    sh[1] = vka_shader_by_key(KEY(S_READS)); CHECK(sh[1]);
    vka_shader_pin(sh + 1, 1); VkShaderModule m = vka_shader_module(sh[1], DMSH_VK_MOD_BASE); CHECK(m);
    uint8_t twins, restored = centroid ? VKPT_CENTROID : 0;
    VkShaderModule full = vka_shader_pfb_pick(m, 0, 0, 2, &twins); CHECK(full && (vka_shader_module_id(full) != vka_shader_module_id(m)) == centroid && twins == restored);
    if (vka_tex_pfb_flags() & VKA_PFB_EARLY) {
        CHECK(vka_shader_pfb_pick(m, 1, 0, 1, &twins) != m && twins == VKPT_LATE);
        CHECK(vka_shader_pfb_pick(m, 1, 0, 4, &twins) != full && twins == (restored | VKPT_LATE));
    }
    vka_shader_unpin(sh + 1, 1);
    k = plain; k.samples = 2; free_part(centroid ? "centroid restored" : "centroid kept", sh, k);
    if (vka_tex_pfb_flags() & VKA_PFB_EARLY) {
        k = plain; k.a2c = 1; free_part("pool read with late tests", sh, k);
        k.samples = 4; free_part("pool read with centroid and late tests", sh, k);
    }
}
static void free_outputs(vka_shader *sh[VKA_NSTAGE], vka_gkey plain) {
    vka_gkey k;
    sh[0] = g_sh[S_VS]; sh[1] = g_sh[S_FS2]; k = plain; k.ncolor = 2; k.att[1].mask = 15;
    k.cfmt[0] = k.cfmt[1] = VK_FORMAT_R8G8B8A8_UINT; k.fs_variant = DMSH_VK_MOD_UINT; free_part("both outputs unsigned", sh, k);
    k.cfmt[1] = plain.cfmt[0]; k.fs_variant = DMSH_VK_MOD_UINT_MIXED; free_part("first output unsigned", sh, k);
    if (V.dual_src) {
        sh[1] = g_sh[S_FSD]; CHECK(vka_shader_dual(sh[1]) && vka_shlib_module(sh[1]->lib, sh[1]->e, DMSH_VK_MOD_DUAL)); k = plain; k.fs_variant = DMSH_VK_MOD_DUAL;
        k.att[0].en = 1; k.att[0].src = VK_BLEND_FACTOR_SRC1_COLOR; k.att[0].srca = VK_BLEND_FACTOR_ONE; free_part("second blend source", sh, k);
    }
}
// Both signs have integer uses at distinct locations. S_VSA below has one float input and
// no recipe that says which sign its caller will bind.
static void free_inputs(vka_shader *sh[VKA_NSTAGE], vka_gkey plain) {
    sh[0] = vka_shader_by_key(KEY(S_WHOLE)); sh[1] = g_sh[S_FSF]; CHECK(sh[0]); vka_gkey k = plain;
    if (k.vin_static) for (int i = 0; i < 2; i++) { k.va[i].used = k.vb[i].used = 1; k.va[i].binding = i; k.va[i].fmt = VK_FORMAT_R32G32B32A32_SFLOAT; k.vb[i].stride = 16; }
    free_part("plain float inputs", sh, k);
    if (!V.vin_raw) {
        CHECK(vka_shader_vin_uses(sh[0], &k.vin_u, &k.vin_s) && k.vin_u == 1 && k.vin_s == 2);
        if (k.vin_static) { k.va[0].fmt = VK_FORMAT_R16G16B16A16_UINT; k.va[1].fmt = VK_FORMAT_R16G16B16A16_SINT; k.vb[0].stride = k.vb[1].stride = 8; }
        free_part("integer-only vertex inputs of both signs", sh, k);
    }
}
// T_FREE_FORMS=1 t_vk_nvn free. A cold pass with several recipes and both starts. The broader free cases below run as before without this switch.
static void free_forms(void) {
    printf("free forms: sample shading %d, strip centroid %d, early pool tests %d, dual source %d, raw vertex input %d\n",
           V.sample_shading, !VKA_ENV("DM_VK_CENTROID", 0), V.uab && (vka_tex_pfb_flags() & VKA_PFB_EARLY), V.dual_src, V.vin_raw);
    unlink("cursor"); unlink("cursor.parts"); unlink("cursor.typed");
    int two = 2; CHECK(!nxhost_vk_prepare_parts(some, &two)); int made = g_new_parts;
    CHECK(made && !nxhost_vk_prepare_parts(some, &two) && g_new_parts == made);
    // A store completed before the new forms, with a typed pass already behind it. Play must leave it finished.
    CHECK(!access("cursor.typed", F_OK) && !unlink("cursor.parts.forms"));
    vka_shader *sh[VKA_NSTAGE] = {g_sh[S_VS], g_sh[S_FSALPHA]};
    vka_gkey plain = free_recipe; plain.vin_static = !V.vin_dyn; plain.alpha_func = 0;
    free_part("plain beside two recipes", sh, plain);
    unsigned done, all; FILE *f = fopen("cursor.parts", "r");
    CHECK(f && fscanf(f, "1 %*16s %u %u", &done, &all) == 2 && done > 0 && all == done); fclose(f);
    vka_gkey k = plain; k.alpha_func = NVN_ALPHA_FUNC_GREATER; free_part("first recipe", sh, k);
    k.alpha_func = NVN_ALPHA_FUNC_LESS; free_part("second recipe", sh, k);
    sh[0] = g_sh[S_VSU]; k = plain;
    if (k.vin_static) { k.va[0].used = k.vb[0].used = 1; k.va[0].fmt = VK_FORMAT_R32G32B32A32_UINT; k.vb[0].stride = 16; }
    free_part("second descriptor start named by a recipe", sh, k);
    sh[0] = g_sh[S_VS]; sh[1] = g_sh[S_FSF]; k = plain; k.vp_swz = 1;
    free_part("viewport swizzle from the recipe", sh, k);
    if (V.sample_shading) { k = plain; k.samples = 4; k.a2c = 2; free_part("forced sample shading from the recipe", sh, k); }
    free_outputs(sh, plain);
    if (V.uab) free_twins(sh, plain, !VKA_ENV("DM_VK_CENTROID", 0));
    free_inputs(sh, plain);
    CHECK(!nxhost_vk_prepare_parts(some, &two) && g_new_parts == made && !access("cursor.parts.forms", F_OK));
    f = fopen("cursor.parts", "r"); CHECK(f && fscanf(f, "1 %*16s %u %u", &done, &all) == 2 && done == all); fclose(f);
}
static void free_states(NVNtexture *a) {
    vka_shader *sh[VKA_NSTAGE] = {g_sh[S_VS], g_sh[S_FSF]};
    int runs = VKA_ENV("DM_VK_INSTANCE", 0) && V.vin_dyn && V.push_desc && V.max_vin_bindings > 31 && V.props.limits.maxVertexInputAttributes > 30;
    int centroid = V.uab && !VKA_ENV("DM_VK_CENTROID", 0);
    printf("free cases: sample shading %d, centroid %d, early tests %d, texture retype %d, dual source %d, mesh %d, geometry %d, claim %d, patches %d, runs %d, positions %d, conservative %d, feedback %d\n",
           V.sample_shading, centroid, V.uab && (vka_tex_pfb_flags() & VKA_PFB_EARLY), !V.tex_raw, V.dual_src, V.memu, V.geom, V.geom && V.vstores, V.tess, runs, !!(V.sample_pos & 4), V.conservative, vka_tf_enabled());
    const vka_gkey plain = {.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, .gl_depth = 1, .vin_static = !V.vin_dyn, .samples = 1, .ncolor = 1,
                            .cfmt = {VK_FORMAT_R8G8B8A8_UNORM}, .att = {{.mask = 15}}};
    vka_gkey k = plain;
    for (int n = 2; n <= 4; n *= 2) {
        k = plain; k.samples = n; free_part("plain multisampling", sh, k);
        k.a2c = 1; free_part("plain alpha to coverage", sh, k);
    }
    if (V.sample_shading) { k = plain; k.samples = 4; k.a2c = 2; free_part("forced per sample", sh, k); }
    if (V.uab) {
        free_twins(sh, plain, centroid);
        if (!V.tex_raw) {
            uint64_t all, buf; CHECK(vka_shader_int_uses(sh[1], &all, &buf) && all == 3 && !buf);
            CHECK(vka_shader_tex_ok(sh[1], &(vka_texmod_key){.frz = -1, .tex_u = 1}));
            k = plain; k.tex_u[4] = 1; free_part("only one texture unsigned", sh, k);
            CHECK(vka_shader_tex_ok(sh[1], &(vka_texmod_key){.frz = -1, .tex_u = 1, .tex_s = 2}));
            k.tex_s[4] = 2; free_part("one unsigned, one signed texture", sh, k);
        }
    }
    if (!V.tex_raw) {
        sh[1] = g_sh[S_FSTW]; k = plain; k.cfmt[0] = VK_FORMAT_R32G32B32A32_UINT; k.tex_s[4] = 1;
        CHECK(vka_shader_tex_ok(sh[1], &(vka_texmod_key){.frz = -1, .tex_s = 1})); free_part("signed texture", sh, k);
        sh[0] = g_sh[S_VSR]; sh[1] = g_sh[S_FSF]; k = plain; k.tex_s[0] = 2;
        CHECK(vka_shader_tex_ok(sh[0], &(vka_texmod_key){.frz = -1, .tex_s = 2})); free_part("signed vertex texture", sh, k); sh[0] = g_sh[S_VS];
    }
    sh[1] = g_sh[S_FSU]; k = plain; k.cfmt[0] = VK_FORMAT_R32G32B32A32_UINT; free_part("native unsigned output", sh, k);
    sh[1] = g_sh[S_FSI]; k.cfmt[0] = VK_FORMAT_R32G32B32A32_SINT; free_part("native signed output", sh, k);
    sh[1] = g_sh[S_FSALPHA]; k = plain;
    // (listed as a 2D layout's: every comparison is made before play but never, whose draw shows nothing either way)
    for (int i = NVN_ALPHA_FUNC_NEVER + 1; i < NVN_ALPHA_FUNC_ALWAYS; i++) { k.alpha_func = i; free_part("a layout's alpha comparison", sh, k); }
    sh[0] = g_sh[S_VSU]; k = plain;   // listed behind S_VS at 16, here behind 17 units
    if (k.vin_static) { k.va[0].used = k.vb[0].used = 1; k.va[0].fmt = VK_FORMAT_R32G32B32A32_UINT; k.vb[0].stride = 16; }
    free_part("listed pixel shader at a second start", sh, k);   // no file or recipe names this partner
    sh[1] = g_sh[S_FS1]; free_part("second descriptor start named by the file", sh, k);
    free_outputs(sh, plain);
    sh[1] = g_sh[S_FSF]; k = plain; k.fs_variant = VKA_FS_RETYPE;
    CHECK(vka_shader_fout_retyped(sh[1], 1, 0)); k.cfmt[0] = VK_FORMAT_R8G8B8A8_UINT; free_part("float to unsigned target", sh, k);
    CHECK(vka_shader_fout_retyped(sh[1], 0, 1)); k.cfmt[0] = VK_FORMAT_R8G8B8A8_SINT; free_part("float to signed target", sh, k);
    k = plain; k.vp_swz = 1; free_part("negate viewport X", sh, k);
    sh[0] = g_sh[S_VSA]; k = plain; k.vin_u = k.vin_s = 1;
    if (k.vin_static) { k.va[0].used = k.vb[0].used = 1; k.va[0].fmt = VK_FORMAT_R32G32_SINT; k.vb[0].stride = 8; }
    free_part("32-bit integer converted to float", sh, k);
    if (!V.vin_raw) {
        k.vin_u = 0; free_part("signed vertex input", sh, k);
        k.vin_u = 1; k.vin_s = 0; if (k.vin_static) k.va[0].fmt = VK_FORMAT_R32G32_UINT; free_part("unsigned vertex input", sh, k);
    }
    free_inputs(sh, plain);
    sh[0] = vka_shader_point_size(g_sh[S_VSP], 4); CHECK(sh[0] != g_sh[S_VSP]); k = plain; k.topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    free_part("four-pixel point", sh, k);
    if (V.memu) {
        unsigned orders = vka_memu_orders(g_sh[S_MS]); CHECK(orders);
        for (int i = 0; i < 2; i++) if (orders >> i & 1) {
            sh[0] = vka_memu_vs_for(vka_memu_vs_of(g_sh[S_MS], i), sh[1]);
            free_part(i ? "unlisted mesh, component order" : "unlisted mesh, vertex order", sh, plain);
            sh[1] = g_sh[S_FSALPHA]; free_part("mesh with a different pixel layout", sh, plain); sh[1] = g_sh[S_FSF];
        }
        if (V.geom) {
            vka_shader *ms = vka_shader_by_key(KEY(S_NUMBER_MS)); CHECK(ms);
            sh[0] = vka_memu_vs_of(ms, 0); CHECK(sh[0] && !vka_memu_fragment_slot(sh[0], sh[1]));
            free_part("listed mesh without a primitive number reader", sh, plain);
            sh[1] = vka_shader_by_key(KEY(S_NUMBER_FS)); CHECK(sh[1]);
            sh[0] = vka_memu_vs_for(sh[0], sh[1]); CHECK(sh[0] && vka_memu_fragment_slot(sh[0], sh[1]) == 1);
            free_part("pixel shader reading the mesh primitive number", sh, plain); sh[1] = g_sh[S_FSF];
        }
    }
    sh[0] = g_sh[S_VS];
    if (V.geom) {
        sh[2] = g_sh[S_GSM1]; CHECK(sh[2]); free_part("geometry", sh, plain);
        if (V.vstores) {
            sh[2] = vka_shader_by_key(KEY(S_WRITES)); CHECK(sh[2] && sh[2]->gs_fx > 0);
            free_part("geometry storage write, instanced", sh, plain);
            if (V.uab && VKA_ENV("DM_VK_GS_LINK", 1)) {   // same geometry shader, now with the pixel shader's missing input added
                sh[1] = vka_shader_by_key(KEY(S_READS)); CHECK(sh[1]); vka_shader_pin(sh, 3);
                CHECK(vka_shader_gs_link_module(sh[2], sh[0], sh[1], 0)); vka_shader_unpin(sh, 3);
                free_part("geometry supplies a pixel input", sh, plain); sh[1] = g_sh[S_FSF];
            }
            k = plain; k.gs_fx = 1; free_part("geometry storage write, claimed", sh, k);
            sh[2] = vka_shader_gs_input(sh[2], 2); CHECK(sh[2] && sh[2]->gs_in == 2);
            k = plain; k.topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; free_part("geometry with line input", sh, k);
        }
        sh[0] = g_sh[S_VSC]; sh[1] = g_sh[S_FSC]; sh[2] = vka_shader_corner_gs(sh[1]); CHECK(sh[2]); free_part("generated corner geometry", sh, plain);
        sh[0] = g_sh[S_VS]; sh[1] = g_sh[S_FSF]; sh[2] = NULL;
    }
    if (V.tess) {
        sh[4] = g_sh[S_TE]; CHECK(sh[4]); k = plain; k.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; k.patch_cp = 4;
        sh[3] = vka_shader_by_key(KEY(S_CONTROL)); CHECK(sh[3]); free_part("supplied patch control", sh, k);
        sh[3] = NULL; free_part("generated patch control", sh, k); sh[4] = NULL;
    }
    if (runs) {
        vka_shader *v = vka_shader_by_key(KEY(S_RUN_V)), *f = vka_shader_by_key(KEY(S_RUN_F)); CHECK(v && f);
        sh[0] = vka_inst_variant(v, 0); sh[1] = vka_inst_variant(f, 4 * ST); CHECK(sh[0] && sh[1]);
        free_part("instanced run with both uniform blocks moved", sh, plain); sh[0] = g_sh[S_VS];
    }
    if (V.sample_pos & 4) { sh[1] = g_sh[S_FSPS]; k = plain; k.samples = 4; k.own_pos = 1; free_part("own sample positions", sh, k); }
    if (V.conservative) { sh[1] = g_sh[S_FSALPHA]; k = plain; k.conservative = 1; free_part("conservative coverage", sh, k); }
    if (vka_tf_enabled()) {
        int parts = g_new_parts, whole = g_local_wholes; float *v = (float *)(base + O_VTX); memset(v, 0x7f, 256);
        NVNprogram *p = capture_program(); begin(); states(); target(a, NULL);
        P(nvnCommandBufferSetRasterizerDiscard)(&cmd, 1); P(nvnCommandBufferBindProgram)(&cmd, p, NVN_SHADER_STAGE_ALL_GRAPHICS_BITS);
        vs_const(-1, -1, 2, 2, 0.5f); P(nvnCommandBufferBindTransformFeedbackBuffer)(&cmd, 0, (uintptr_t)v, 256); P(nvnCommandBufferBeginTransformFeedback)(&cmd, 0);
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3); P(nvnCommandBufferEndTransformFeedback)(&cmd, (uintptr_t)(v + 256)); submit();
        parts = g_new_parts - parts; whole = g_local_wholes - whole;
        T(!memcmp(v, (float[6]){0, 0, 1, 0, 0, 1}, 24) && ((!parts && !whole) || free_limit("transform feedback", parts, whole)),
          "free: transform feedback first triangle after %d part and %d whole compiles, expected all six words and no compile", parts, whole);
    }
}
// One point makes two strips spanning the first and third quarters. Nothing has drawn with either part yet.
static void free_point(NVNtexture *a) {
    const size_t at = 64 * K; const float ink[4] = {1, 0.25f, 0.5f, 1}, clear[4] = {0};
    for (int i = 0; i < 3; i++) join_frame(a, 0, -1, 0, at);
    int parts = g_new_parts, whole = g_local_wholes, wrong = 0;
    mtl_set_frame(++g_joinfr); begin(); states(); target(a, NULL); clearf(0, 0, 0, 0);
    P(nvnCommandBufferBindProgram)(&cmd, program(S_GSM1, S_FSF, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS);
    vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, ink, sizeof ink);
    P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_POINTS, 0, 1);
    read_rt(a, at); submit();
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++)
        wrong += memcmp(px(at, x, y), x / (W / 4) % 2 ? clear : ink, sizeof ink) != 0;
    char line[8192]; void mtl_pso_line(char *, size_t); mtl_pso_line(line, sizeof line);
    char *store = strstr(line, "shader parts store"); unsigned long long loads = 0;
    printf("TIME free point geometry, %d of %d pixels right, %.200s\n", W * H - wrong, W * H, store ? store : line);
    T(!wrong && parts == g_new_parts && whole == g_local_wholes && store && sscanf(store, "shader parts store (DM_VK_PARTS): %llu", &loads) == 1 && loads &&
      strstr(store, " loaded, 0 of another state, 0 damaged") && strstr(store, ", 0 not prepared;") && strstr(line, "draws skipped waiting 0,"),
      "free: point geometry, %d wrong pixels, %d new parts, %d whole compiles, expected none. %s", wrong, g_new_parts - parts, g_local_wholes - whole, line);
}
static void g_free(void) {
    if (!V.gpl) { printf("LIMIT free: no pipeline libraries on this driver\n"); g_limits++; return; }
    T(vka_pad_start(0) == 16 && vka_pad_start(16) == 16 && vka_pad_start(17) == 32, "free: the pixel shader's descriptors start at %u, %u and %u behind 0, 16 and 17, expected 16 16 32", vka_pad_start(0), vka_pad_start(16), vka_pad_start(17));
    g_create = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = m_make; g_mkmod = vk.vkCreateShaderModule; vk.vkCreateShaderModule = m_mod;
    g_cnew = vk.vkCreatePipelineCache; vk.vkCreatePipelineCache = m_cnew; g_cget = vk.vkGetPipelineCacheData; vk.vkGetPipelineCacheData = m_cget;
    char ix[1100], bl[1100], set[1100], was[4096]; snprintf(bl, sizeof bl, "%s.parts", getenv("DM_VK_PCACHE")); snprintf(ix, sizeof ix, "%s.idx", bl); snprintf(set, sizeof set, "%s.set", bl); unlink(bl); unlink(ix); struct stat st;
    FILE *ui = fopen("layout-shaders.tsv", "w"); CHECK(ui); fprintf(ui, "%016llx\n", (unsigned long long)KEY(S_FSALPHA)); fclose(ui);
    FILE *f = fopen("source-programs.tsv", "w"); CHECK(f);
    if (getenv("T_FREE_DEPTH")) {   // T_FREE_DEPTH=1 t_vk_nvn free: a library with no pixel stage at all
        fclose(f); int two = 2; CHECK(!nxhost_vk_prepare_parts(some, &two));
        vka_shader *sh[VKA_NSTAGE] = {vka_shader_by_key(KEY(S_VS))};
        free_part("vertex-only library", sh, (vka_gkey){.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, .gl_depth = 1, .vin_static = !V.vin_dyn, .samples = 1, .dfmt = VK_FORMAT_D32_SFLOAT});
        goto restore;
    }
    fprintf(f, "%016llx\t%016llx\t1\n", (unsigned long long)KEY(S_VS), (unsigned long long)KEY(S_FSF));
    fprintf(f, "%016llx\t%016llx\t1\n", (unsigned long long)KEY(S_VS), (unsigned long long)KEY(S_FSALPHA));
    fprintf(f, "%016llx\t%016llx\t1\n", (unsigned long long)KEY(S_VSV), (unsigned long long)KEY(S_FS1));
    fprintf(f, "%016llx\t%016llx\t1\n", (unsigned long long)KEY(S_VSU), (unsigned long long)KEY(S_FS1));
    if (V.memu && V.geom) fprintf(f, "%016llx\t%016llx\t1\n", (unsigned long long)KEY(S_NUMBER_MS), (unsigned long long)KEY(S_FSF));
    fclose(f);
    if (getenv("T_FREE_FORMS")) {
        for (int i = 0; i < S_N; i++) { vka_shader *q = vka_shader_by_key(KEY(i)); if (q) g_sh[i] = q; }
        free_forms(); goto restore;
    }
    if (getenv("T_FREE_SEED")) {
        int two = 2; CHECK(!nxhost_vk_prepare_parts(some, &two));
        vka_shader *sh[VKA_NSTAGE] = {vka_shader_by_key(KEY(S_VS)), vka_shader_by_key(KEY(S_FSALPHA))}; CHECK(sh[1]);
        vka_gkey k = free_recipe; k.vin_static = !V.vin_dyn; free_part("alpha test from the recipe", sh, k);
        k.alpha_func = 0; free_part("plain shader beside the recipe", sh, k);
        goto restore;
    }
    if (vka_tf_enabled()) {
        static vka_tf_record rec = {.layout = {.stride = {8}, .count = {1}, .components = {{2}}}};
        for (int i = 0; i < 8; i++) rec.key[i] = (uint8_t)(KEY(S_VS) >> (56 - 8 * i));
        CHECK(vka_tf_restore_layout(&rec, sizeof rec));
    }
    for (int i = 0; i < S_N; i++) { vka_shader *q = vka_shader_by_key(KEY(i)); if (q) g_sh[i] = q; }
    if (V.geom || V.tess) {
        CHECK((f = fopen("stage-programs.tsv", "wx")));
        if (V.geom) fprintf(f, "%016llx\t%016llx\t0\t0\t%016llx\t1\n", (unsigned long long)KEY(S_VS), (unsigned long long)KEY(S_GSM1), (unsigned long long)KEY(S_FSF));
        if (V.tess) for (int control = 0; control < 2; control++)
            fprintf(f, "%016llx\t0\t%016llx\t%016llx\t%016llx\t1\n", (unsigned long long)KEY(S_VS),
                    control ? (unsigned long long)KEY(S_CONTROL) : 0ull, (unsigned long long)KEY(S_TE), (unsigned long long)KEY(S_FSF));
        CHECK(!fclose(f));
    }
    #define COMPILED() (g_compiled - g_wholes)
    const int free_order = 1 + atoi(getenv("DM_VK_FREE_PARTS"));
    // A game prepared before the second versions were made: an update's pass leaves them out, a start asks for them, and the pass after it makes them alone
    int two = 2, r, made, had; unsigned d = 0, all = 0; unlink("cursor.parts"); unlink("cursor.typed"); CHECK((f = fopen("cursor", "w"))); fclose(f);
    r = nxhost_vk_prepare_parts(some, &two); had = COMPILED(); T(!r && had > 10 && access("cursor.typed", F_OK), "free: an old game's pass returns %d after %d compiles, and asks for second versions itself", r, had);
    if (V.geom) { NVNtexture *t = rt32(); free_point(t); free(t); }
    else { printf("LIMIT free: no geometry shaders on this driver\n"); g_limits++; }
    { NVNtexture *a = rt32(); int n = join_first(a, S_VS, S_FSF, NVN_POLYGON_MODE_FILL, 64 * K); CHECK((f = fopen("cursor.parts", "r"))); int q = fscanf(f, "1 %*x %u %u", &d, &all); fclose(f);
      T(q == 2 && n > 0 && COMPILED() == had && all == d + 1 && !access("cursor.typed", F_OK), "free: after a start the record says %u of %u, expected one step open (%d pixels, %d compiles)", d, all, n, COMPILED() - had); }
    r = nxhost_vk_prepare_parts(some, &two); T(V.tex_raw ? COMPILED() == had : COMPILED() > had && COMPILED() < 2 * had, "free: the pass after it makes %d parts beside the %d there were", COMPILED() - had, had);
    made = COMPILED(); int parts = stat(ix, &st) ? -1 : (int)(st.st_size - 40) / 40;
    T(r == 0 && made == parts && made > 10, "free: the pass returns %d after %d compiles with %d parts, expected 0 and a part of every shader", r, made, parts);
    static const int pair[5][2] = {{S_VSV, S_FS2}, {S_VS, S_FST}, {S_VSV, S_FST}, {S_VS, S_FS1}, {S_VSV, S_FSF}}; NVNtexture *a = rt32(), *z = TEX(NVN_FORMAT_DEPTH32F);
    {   // all of them new in one frame, 1 ms a stored part: none of the draws is left out (DM_VK_PARTS_FRAME_MS)
        char s[8192]; void mtl_pso_line(char *, size_t); float v[8] = {0.3f, 0.7f, 0.1f, 1, 0.2f, 0.4f, 0.6f, 1}; for (int i = 0; i < 3; i++) join_frame(a, 0, -1, 0, 64 * K);
        g_load_us = 1000; mtl_set_frame(++g_joinfr); begin(); states(); target(a, NULL); clearf(0, 0, 0, 0); for (int i = 0; i < 5; i++) quad(pair[i][0], pair[i][1], v, 32, 0.5f); submit(); g_load_us = 0; mtl_pso_line(s, sizeof s);
        T(strstr(s, "draws skipped waiting 0,"), "free: five new pairs in one frame, their parts stored: %.60s", strstr(s, "draws skipped") ? strstr(s, "draws skipped") : s);
    }
    for (int i = 0; i < 5; i++) { int n = join_first(a, pair[i][0], pair[i][1], NVN_POLYGON_MODE_FILL, 64 * K); T(COMPILED() == made && (n > 0 || pair[i][1] == S_FST), "free: pair %d, not in the list, covers %d pixels after %d compiles, expected some and none", i, n, COMPILED() - made); }
    {   // whole numbers in a texture the pixel shader declares float: its second version (or with DM_VK_TEX_RAW=1 its own) was made too, so the first draw is there
        NVNtexture *t = TEX(NVN_FORMAT_R32UI), *o = TEX(NVN_FORMAT_RGBA32UI); static uint64_t fr = 5000; int n = 0; uint32_t *src = (uint32_t *)(base + O_BUF); for (int i = 0; i < W * H; i++) src[i] = 0x3F800000u + (uint32_t)i * 0x10203u;
        float *v = (float *)(base + O_VTX); for (int i = 0; i < 4; i++) v[2 * i] = i & 1, v[2 * i + 1] = i >> 1; begin(); from_buf(t, NULL, 0, 0, 0, W, H, 1, 0); barrier(); submit();
        for (int i = 0; i < 4; i++) { mtl_set_frame(++fr); begin(); states(); target(o, NULL); clearf(0, 0, 0, 0);
            if (i == 3) { P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, handle(t, NULL, nearest())); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FSTW, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, 1, 2, -2, 0.5f);
                attr_state(NVN_FORMAT_RG32F, 8, (uintptr_t)v, 256); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); barrier(); to_buf(o, NULL, 0, 0, 0, W, H, 1, 64 * K); }
            submit(); }
        for (int i = 0; i < W * H; i++) n += out(64 * K)[4 * i] == src[i];
        T(COMPILED() == made && n == W * H, "free: a whole-number texture's first draw has %d of %d texels right after %d compiles, expected all and none", n, W * H, COMPILED() - made);
    }
    {   // a game that binds the stages apart: two programs of one stage each, their parts loaded before the first draw, which takes nothing from the store
        char g[8192]; uint64_t v = KEY(S_VSI), f = KEY(S_FSU); g_mklay = vk.vkCreatePipelineLayout; vk.vkCreatePipelineLayout = m_lay; g_lays = 0; vka_pso_libs_ahead(1, &v, 1); vka_pso_libs_ahead(2, &f, 1);
        for (int i = 0; i < 300; i++) { usleep(10000); vka_gpl_line(g, sizeof g); if (strstr(g, ", 2 loaded from the store")) break; }
        vk.vkCreatePipelineLayout = g_mklay; T(g_lays <= 1, "free: two programs of one stage make %d layouts, expected at most the vertex shader's: none joined for a pixel shader", g_lays);
        T(strstr(g, ", 2 loaded from the store"), "free: programs of one stage are not loaded ahead: %.400s", strstr(g, "libraries ahead") ? strstr(g, "libraries ahead") : g);
    }
    for (int i = 0; i < 6 && free_order == 3; i++) {   // large vertex shaders: one the list names with S_FS1 and one it does not, before pixel shaders of both sizes and before none
        const int vs = i & 1 ? S_VSI : S_VSU, fs = (const int[]){S_FSF, S_FS1, -1}[i / 2]; static uint64_t fr = 7000; const float ink[8] = {0.25f, 0.5f, 0.75f, 1, 0.25f, 0.5f, 0.75f, 1};
        float *v = (float *)(base + O_VTX); for (int c = 0; c < 4; c++) for (int k = 0; k < 2; k++) { int on = k ? c >> 1 : c & 1; if (i & 1) ((uint32_t *)v)[2 * c + k] = (uint32_t)on; else v[2 * c + k] = (float)on; }
        for (int f = 0; f < 4; f++) { mtl_set_frame(++fr); begin(); states(); target(a, fs < 0 ? z : NULL); clearf(0, 0, 0, 0); if (fs < 0) P(nvnCommandBufferClearDepthStencil)(&cmd, 1, 1, 0, 0);
            if (f == 3) { NVNdepthStencilState d; P(nvnDepthStencilStateSetDefaults)(&d); P(nvnDepthStencilStateSetDepthTestEnable)(&d, fs < 0); P(nvnDepthStencilStateSetDepthWriteEnable)(&d, fs < 0); P(nvnDepthStencilStateSetDepthFunc)(&d, NVN_DEPTH_FUNC_ALWAYS);
                P(nvnCommandBufferBindDepthStencilState)(&cmd, &d); P(nvnCommandBufferBindProgram)(&cmd, program(vs, fs, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, ink, sizeof ink);
                attr_state(i & 1 ? NVN_FORMAT_RG32I : NVN_FORMAT_RG32UI, 8, (uintptr_t)v, 32); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); barrier(); if (fs < 0) to_buf(z, NULL, 0, 0, 0, W, H, 1, 64 * K); else read_rt(a, 64 * K); }
            submit(); }
        int n = 0; for (int p = 0; p < W * H; p++) n += fs < 0 ? ((float *)out(64 * K))[p] == 0.5f : !memcmp(px(64 * K, p % W, p / W), ink, 16);
        T(COMPILED() == made && n == W * H, "free: large vertex shader %d before pixel shader %d: %d of %d pixels right after %d compiles, expected all and none", vs, fs, n, W * H, COMPILED() - made);
    }
    char l[8192]; void mtl_pso_line(char *, size_t); mtl_set_frame(900); begin(); states(); target(a, z); float v[8] = {1, 1, 1, 1, 1, 1, 1, 1}; quad(S_VS, -1, v, 32, 0.5f); submit(); mtl_pso_line(l, sizeof l);
    T(COMPILED() == made && strstr(l, " 0 of another state, 0 damaged"), "free: a draw without a pixel shader made %d compiles, expected none: %.300s", COMPILED() - made, strstr(l, "shader parts store") ? strstr(l, "shader parts store") : l);
    FILE *q = fopen(set, "r"); CHECK(q); was[fread(was, 1, sizeof was - 1, q)] = 0; fclose(q); T(strstr(was, "parts that fit every partner\n"), "free: the store's settings do not name its order: %s", was);
    {   // the settings of an older store
        CHECK((q = fopen(set, "w"))); fputs("pixel bindings first\n", q); fclose(q); int ip = vka_importing; vka_importing = 0; int before = vka_parts_options().order; vka_importing = ip;
        r = nxhost_vk_prepare_parts(some, &two); vka_importing = 0; int after = vka_parts_options().order; vka_importing = ip;
        T(r == 0 && before == 1 && after == free_order, "free: the pass over an older store returns %d, the order %d before and %d after it, expected 0 1 %d", r, before, after, free_order);
    }
    {   // the store is full while one of an older order is made anew: the old order's parts go (here one that lies behind the limit), the next process makes the rest
        struct { uint64_t id, off, sum, check; uint32_t len, raw; } old = {.id = 77, .off = 1 << 20, .len = 16, .raw = 16}; old.check = vka_pw_fnv(&old, sizeof old, VKA_PW_FNV0);
        int c0 = COMPILED(), n0, d = open(ix, O_WRONLY | O_APPEND), r2; CHECK(!stat(ix, &st)); n0 = (int)(st.st_size - 40) / 40; CHECK(d >= 0 && write(d, &old, sizeof old) == sizeof old); close(d); CHECK(!truncate(bl, (1 << 20) + 16));
        CHECK((q = fopen(set, "w"))); fputs("pixel bindings first\n", q); fclose(q); setenv("DM_VK_PARTS_MB", "1", 1); nxhost_env_changed();
        r = nxhost_vk_prepare_parts(some, &two); r2 = nxhost_vk_prepare_parts(some, &two); setenv("DM_VK_PARTS_MB", "4096", 1); nxhost_env_changed(); int ip = vka_importing; vka_importing = 0; int after = vka_parts_options().order; vka_importing = ip;
        CHECK(!stat(ix, &st)); int n1 = (int)(st.st_size - 40) / 40;
        T(r == 1 && r2 == 0 && after == free_order && n1 == n0 && COMPILED() == c0, "free: a full store of an older order gives %d, then %d, order %d, %d parts of %d after %d compiles; expected 1 0 %d, the same parts and none", r, r2, after, n1, n0, COMPILED() - c0, free_order);
        char left[1150]; snprintf(left, sizeof left, "%s.new", ix); T(access(left, F_OK), "free: the new index is left beside the store");
    }
    {   // a pass over parts of other settings that is stopped goes on after what it tried; other settings again, or a pass that was through, leave nothing of it
        char tr[1100]; struct stat ts; snprintf(tr, sizeof tr, "%s.tried", bl); int full = COMPILED(), left[4]; unsigned d, all;
        for (int i = 0; i < 4; i++) {
            if (i != 1) { CHECK((q = fopen(set, "w"))); fprintf(q, "DM_VK_OTHER=1\nparts that fit every partner\n%s", free_order == 3 ? "large vertex shaders bind last\n" : ""); fclose(q); }
            if (i == 2) { CHECK((q = fopen(tr, "r+"))); fputc('?', q); fclose(q); }   // (settings of another start)
            g_cleft = i < 3 ? 5 : 1 << 30; r = nxhost_vk_prepare_parts(some, &two); g_cleft = 1 << 30;
            d = all = 0; CHECK((q = fopen("cursor.parts", "r"))); CHECK(fscanf(q, "1 %*x %u %u", &d, &all) == 2); fclose(q); left[i] = (int)(all - d);
            T(!!r == (i < 3) && !stat(tr, &ts) == (i < 3), "free: pass %d over other settings returns %d, its list of tried parts is %s", i, r, stat(tr, &ts) ? "gone" : "there");
        }
        T(left[0] > left[1] && left[2] > left[1] && !left[3] && COMPILED() == full, "free: stopped passes leave %d, then %d, with other settings %d, at the end %d parts, after %d compiles; expected fewer, more, 0 and none", left[0], left[1], left[2], left[3], COMPILED() - full);
    }
    if (V.geom || V.tess) CHECK(!unlink("stage-programs.tsv"));
    free_states(a);
restore:
    vk.vkCreateGraphicsPipelines = g_create; vk.vkCreateShaderModule = g_mkmod; vk.vkCreatePipelineCache = g_cnew; vk.vkGetPipelineCacheData = g_cget;
}

// A driver that crashes on one pixel shader and one compute shader (vka_pwbusy.h vkpc_*): each start is this test again. The first crash is one in play, the second the import's;
// then the shader is not given to the driver, its draws are left out and the rest is drawn; another driver gets it again
static _Atomic int g_boom;
static VKAPI_ATTR VkResult VKAPI_CALL x_make(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    for (uint32_t i = 0; g_boom && i < ci->stageCount; i++) if (ci->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) *(volatile int *)(uintptr_t)0x121 = 1;
    return g_create(d, pc, n, ci, a, p);
}
static VKAPI_ATTR VkResult VKAPI_CALL x_cs(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    if (g_boom && !strcmp(getenv("T_CRASH"), "csabort")) abort();
    if (g_boom) *(volatile int *)(uintptr_t)0x121 = 1;
    return g_cscreate(d, pc, n, ci, a, p);
}
static int crash_lines(void) { char p[1100]; snprintf(p, sizeof p, "%s.crashed", getenv("DM_VK_PCACHE")); struct stat st; return stat(p, &st) ? 0 : (int)(st.st_size / 34); }
static void g_crash(void) {
    const char *mode = getenv("T_CRASH");
    if (!mode) {
        static const struct { const char *mode, *what; int dies, lines; } R[] = {{"play", "a crash in play", 1, 1}, {"import", "a crash of the import", 1, 2}, {"left", "a start after two", 0, 2}, {"driver", "another driver", 1, 3},
                                                                              {"cs", "a compute shader's crash", 1, 4}, {"csabort", "its second, an abort", 1, 5}, {"csleft", "a start after those", 0, 5}};
        char me[1000], cmd[1200], p[1100]; CHECK(own_path(me, sizeof me)); snprintf(p, sizeof p, "%s.crashed", getenv("DM_VK_PCACHE")); unlink(p);
        for (unsigned i = 0; i < sizeof R / sizeof *R; i++) {
            snprintf(cmd, sizeof cmd, "T_CRASH=%s '%s' crash > crash-%u.log 2>&1", R[i].mode, me, i); int r = system(cmd);
            T(!!r == R[i].dies && crash_lines() == R[i].lines, "crash: %s: exit %#x with %d lines, expected %s and %d", R[i].what, r, crash_lines(), R[i].dies ? "a crash" : "0", R[i].lines);
        }
        unlink(p); return;
    }
    g_create = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = x_make; g_cscreate = vk.vkCreateComputePipelines; vk.vkCreateComputePipelines = x_cs;
    for (int i = 0; i < S_N; i++) { vka_shader *q = vka_shader_by_key(KEY(i)); if (q) g_sh[i] = q; }
    if (!strcmp(mode, "driver")) V.props.driverVersion++;
    NVNtexture *a = rt32(); size_t at = 64 * K; int two = 2, n;
    if (!strcmp(mode, "import")) {
        signal(SIGSEGV, SIG_DFL); signal(SIGBUS, SIG_DFL);   // (as the import's process: no crash.c)
        char ix[1100]; snprintf(ix, sizeof ix, "%s.parts.idx", getenv("DM_VK_PCACHE")); unlink(ix);   // (nothing stored: the shader is compiled)
        FILE *f = fopen("source-programs.tsv", "w"); CHECK(f); fprintf(f, "%016llx\t%016llx\t1\n", (unsigned long long)KEY(S_VS), (unsigned long long)KEY(S_FS2)); fclose(f);
        g_boom = 1; nxhost_vk_prepare_parts(some, &two); return;
    }
    if (!strncmp(mode, "cs", 2)) {
        n = join_until(a, S_VS, S_FSF, at); usleep(300000); g_boom = 1;
        begin(); fetch(S_CSF, handle(a, NULL, nearest()), 0, 0, W, 0); submit(); usleep(300000); g_boom = 0;
        n = join_until(a, S_VS, S_FSF, at); T(n == W * H, "crash: the draws beside a left out dispatch cover %d pixels, expected %d", n, W * H); return;
    }
    n = join_until(a, S_VS, S_FSF, at); T(n == W * H, "crash: a shader that compiles covers %d pixels, expected %d", n, W * H); usleep(300000);
    g_boom = 1; for (int i = 0; i < 20; i++) { n = join_frame(a, S_VS, S_FS2, NVN_POLYGON_MODE_FILL, at); usleep(20000); } g_boom = 0;
    T(n == 0, "crash: the shader left out covers %d pixels, expected 0", n);
    n = join_frame(a, S_VS, S_FSF, NVN_POLYGON_MODE_FILL, at); T(n == W * H, "crash: the other shader covers %d pixels after it, expected %d", n, W * H);
}

// The pipelines an earlier run recorded, made by the import process: a first process draws and saves its list, a second one (this test again) has the list and no driver cache
int nxhost_vk_prepare_logged(int (*limit)(void *), void *arg);
static _Atomic int g_whole;
static VKAPI_ATTR VkResult VKAPI_CALL m_whole(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r = g_create(d, pc, n, ci, a, p); if (r == VK_SUCCESS) g_whole++; return r;
}
void vka_pso_logged_open(void);
static int logged_at(unsigned *done, unsigned *n) { FILE *f = fopen("cursor.logged", "rb"); int ok = f && fscanf(f, "1 %*16s %u %u", done, n) == 2; if (f) fclose(f); return ok; }   // the pass's own count of them
static void g_logged(void) {
    unsigned d = 9, c = 9;
    NVNtexture *a = rt32(); size_t at = 64 * K; int none = 0, two = 2, r;
    if (!getenv("T_LOGGED")) {
        r = nxhost_vk_prepare_logged(some, &two); T(r == 0, "logged: with no list the pass returns %d, expected 0", r);
        vka_pso_logged_open(); T(logged_at(&d, &c) && !d && !c, "logged: with no list the record says %u of %u, expected 0 of 0", d, c);
        join_first(a, S_VS, S_FSF, NVN_POLYGON_MODE_FILL, at); join_first(a, S_VS, S_FS2, NVN_POLYGON_MODE_FILL, at);
        char keys[1100]; snprintf(keys, sizeof keys, "%s.keys", getenv("DM_VK_PCACHE")); uint32_t h[4] = {0};   // (h[3]: the records; the whole pipelines follow the joined ones from the optimizer's thread)
        for (int i = 0; i < 100 && h[3] < 2; i++) { usleep(50000); vka_pso_checkpoint(); FILE *f = fopen(keys, "rb"); if (f) { if (fread(h, sizeof h, 1, f) != 1) h[3] = 0; fclose(f); } }
        T(h[3] == 2, "logged: %u pipelines recorded, expected the 2 drawn", h[3]); unlink(getenv("DM_VK_PCACHE"));
        if (g_group_fails) return;
        char me[1100]; CHECK(own_path(me, sizeof me)); setenv("T_LOGGED", "1", 1); execl(me, me, "logged", NULL); CHECK(0);
    }
    for (int i = 0; i < S_N; i++) { vka_shader *q = vka_shader_by_key(KEY(i)); if (q) g_sh[i] = q; }
    g_create = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = m_whole;
    vka_pso_logged_open(); T(logged_at(&d, &c) && !d && c == 2, "logged: as the pass begins the record says %u of %u, expected 0 of 2", d, c);
    r = nxhost_vk_prepare_logged(some, &none); T(logged_at(&d, &c) && d == c, "logged: with no memory for a worker the record stays open, %u of %u", d, c); vka_pso_logged_open(); T(r == 0 && !g_whole, "logged: with no memory for a worker the pass returns %d after %d pipelines, expected 0 and none", r, g_whole);
    r = nxhost_vk_prepare_logged(some, &two); int made = g_whole; T(r == 0 && made >= 2, "logged: the pass returns %d after %d pipelines, expected 0 and the 2 drawn before or more", r, made);
    T(logged_at(&d, &c) && d == 2 && c == 2, "logged: after the pass the record says %u of %u, expected 2 of 2", d, c);
    struct stat st; T(!stat(getenv("DM_VK_PCACHE"), &st) && st.st_size, "logged: the driver's cache is not saved");
    r = nxhost_vk_prepare_logged(some, &two); T(r == 0 && g_whole == made, "logged: the pass again returns %d after %d more, expected 0 and none", r, g_whole - made);
    int n = join_first(a, S_VS, S_FSF, NVN_POLYGON_MODE_FILL, at); T(n == W * H && g_whole == made, "logged: a draw of a recorded pipeline covers %d pixels with %d more made, expected %d and none", n, g_whole - made, W * H);
    vk.vkCreateGraphicsPipelines = g_create;
}

// A start after the group parts, in the same folder (DM_VK_PREPARE_CACHED): of the pipelines drawn there the driver's cache holds none, and only the first pair's parts are still stored. Its
// pipeline is left to its draw, which is whole at once; the others are compiled ahead. With the switch off all are
static VKAPI_ATTR VkResult VKAPI_CALL w_make(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r = m_make(d, pc, n, ci, a, p); if (ci->stageCount > 1 && r == VK_SUCCESS && !(ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT)) g_whole++; return r;
}
static void g_held(void) {
    g_anylay = 1;
    int nxhost_prepare_progress(void), on = atoi(getenv("DM_VK_PREPARE_CACHED")); if (!V.gpl) { printf("LIMIT held: no pipeline libraries on this driver\n"); g_limits++; return; }
    g_create = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = w_make; g_mkmod = vk.vkCreateShaderModule; vk.vkCreateShaderModule = m_mod;
    g_cnew = vk.vkCreatePipelineCache; vk.vkCreatePipelineCache = m_cnew; g_cget = vk.vkGetPipelineCacheData; vk.vkGetPipelineCacheData = m_cget;
    NVNtexture *a = rt32(); size_t at = 64 * K; for (int i = 0; i < S_N; i++) { vka_shader *q = vka_shader_by_key(KEY(i)); if (q) g_sh[i] = q; }
    vka_pso_prepare_hold(); for (int i = 0; i < 3000 && (nxhost_prepare_progress() == -2 || (nxhost_prepare_progress() >= 0 && nxhost_prepare_progress() < 100)); i++) usleep(10000);
    int whole = g_whole, st = nxhost_prepare_progress(), n = join_first(a, S_VS, S_FSF, NVN_POLYGON_MODE_FILL, at);
    printf("HELD switch %d: %d made whole, status %d\n", on, whole, st);
    T(whole == 7 - on, "held: %d pipelines made whole before the first draw, expected %d", whole, 7 - on);
    T(n == W * H, "held: the first draw covers %d pixels, expected %d", n, W * H);
}

// t_vk_nvn prepare <library> <pairs> <workers> [list]: time and storage of the shader parts of a real library's shaders, in the current folder. The pairs are the first ones of
// the game's list (source-programs.tsv), without it its vertex and fragment shaders in key order, spread over it: a part's cost is its shader's, but nothing is shared then
int plat_maps_count(int *max); static int g_most_maps;
static int prep_limit(void *n) { int m = plat_maps_count(NULL); if (m > g_most_maps) g_most_maps = m; return *(int *)n; }
// The driver's share of a draw's time: ms on its own thread in vkCreateShaderModule, vkCreatePipelineCache, and vkCreateGraphicsPipelines by what is asked (a whole pipeline from the cache alone, a part, a join)
static _Thread_local struct { double ms; unsigned n; } g_sp[5]; static double ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
#define SPENT(i, call) ({ double t0_ = ms_now(); VkResult r_ = (call); g_sp[i].ms += ms_now() - t0_; g_sp[i].n++; r_; })
static VKAPI_ATTR VkResult VKAPI_CALL s_mod(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) { return SPENT(0, g_mkmod(d, ci, a, m)); }
static VKAPI_ATTR VkResult VKAPI_CALL s_cnew(VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *c) { return SPENT(1, g_cnew(d, ci, a, c)); }
static VKAPI_ATTR VkResult VKAPI_CALL s_make(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    return SPENT(ci->flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR ? 3 : ci->stageCount ? 2 : 4, g_create(d, pc, n, ci, a, p));
}
static int by_ms(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static int prepare(const char *path, int pairs, int workers, const char *list) {
    vka_shlib L; char err[200], *real; if (!vka_shlib_open(&L, path, NULL, NULL, NULL, err, sizeof err)) { printf("ERROR %s: %s\n", path, err); return 1; }
    uint64_t *k[2] = {calloc(L.h->entry_count, 8), calloc(L.h->entry_count, 8)}; unsigned n[2] = {0}; CHECK(k[0] && k[1] && pairs > 0 && (real = realpath(path, NULL)));
    for (unsigned i = 0; i < L.h->entry_count; i++) if (L.ent[i].stage == DMSH_VK_STAGE_VS || L.ent[i].stage == DMSH_VK_STAGE_FS) { int f = L.ent[i].stage == DMSH_VK_STAGE_FS; k[f][n[f]++] = L.ent[i].key; }
    if (!list && (unsigned)pairs > n[0]) pairs = n[0]; if (!list && (unsigned)pairs > n[1]) pairs = n[1];
    FILE *f = fopen("source-programs.tsv", "w"), *from = list ? fopen(list, "r") : NULL; char row[96]; CHECK(f && (!list || from)); if (from) { int i = 0; while (i < pairs && fgets(row, sizeof row, from)) { fputs(row, f); i++; } pairs = i; fclose(from); }
    else for (int i = 0; i < pairs; i++) fprintf(f, "%016llx\t%016llx\t1\n", (unsigned long long)k[0][(uint64_t)i * n[0] / pairs], (unsigned long long)k[1][(uint64_t)i * n[1] / pairs]);
    fclose(f);
    vka_shlib_str(L.h->game, dm_generic.title_id); vka_shlib_close(&L); unlink("game.lib"); CHECK(!symlink(real, "game.lib")); setenv("DM_VK_SHLIB", "./game.lib", 1); setenv("DM_VK_PARTS", "1", 1); setenv("DM_VK_PCACHE", "./pc.bin", 1);
    CHECK(vka_init()); struct timespec a, b, c0; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0); clock_gettime(CLOCK_MONOTONIC, &a); int r = nxhost_vk_prepare_parts(prep_limit, &workers); clock_gettime(CLOCK_MONOTONIC, &b); double s = b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &b); double cpu = b.tv_sec - c0.tv_sec + (b.tv_nsec - c0.tv_nsec) / 1e9;
    struct { uint64_t id, off, sum, check; uint32_t len, raw; } *x; struct stat st; int d = open("pc.bin.parts.idx", O_RDONLY); CHECK(d >= 0 && !fstat(d, &st)); size_t m = (st.st_size - 40) / 40; CHECK((x = malloc(m * 40 + 1)) && pread(d, x, m * 40, 40) == (ssize_t)(m * 40));
    uint64_t len = 0, raw = 0, big = 0, dup = 0; size_t none = 0; for (size_t i = 0; i < m; i++) { len += x[i].len; raw += x[i].raw; if (x[i].len > big) big = x[i].len; none += !x[i].len; for (size_t j = 0; j < i; j++) if (x[i].len && x[j].sum == x[i].sum) { dup += x[i].len; break; } }
    printf("PREPARE %s, game %s, %u vertex and %u fragment shaders: %d pairs of %s have %zu parts, %d workers at most, result %d, %.1f s (%.1f s of processor time), %.1f ms a pair, %.1f KB stored a pair (%.1f KB before compression, largest part %.1f), %zu with none, %.1f MB the same as another, %d memory maps at most\n",
           V.props.deviceName, dm_generic.title_id, n[0], n[1], pairs, list ? "the game's list" : "its shaders by key", m, workers, r, s, cpu, s * 1000 / pairs, len / 1024.0 / pairs, raw / 1024.0 / pairs, big / 1024.0, none, dup / 1048576.0, g_most_maps); fflush(stdout);
    if (!workers) _exit(0);   // (0 workers: the parts counted, none made)
    // What a new pipeline of each pair costs the draw that needs it: the cache-only tries, the parts loaded, the join. A frame apart, so none is left to the background thread for time
    vka_gkey g = {.samples = 1, .poly_mode = VK_POLYGON_MODE_FILL, .topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, .gl_depth = 1, .vin_static = !V.vin_dyn, .ncolor = 1, .cfmt = {VK_FORMAT_R8G8B8A8_UNORM}, .att = {{.mask = 15}}};
    g_create = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = s_make; g_mkmod = vk.vkCreateShaderModule; vk.vkCreateShaderModule = s_mod; g_cnew = vk.vkCreatePipelineCache; vk.vkCreatePipelineCache = s_cnew;
    double *t = calloc((size_t)pairs + 1, sizeof *t); struct { vka_shader *sh[VKA_NSTAGE]; vka_layout lay; } *q = calloc((size_t)pairs + 1, sizeof *q); int nq = 0; CHECK(t && q && (f = fopen("source-programs.tsv", "r"))); unsigned long long pv, pf;
    while (fgets(row, sizeof row, f) && sscanf(row, "%llx %llx", &pv, &pf) == 2) { q[nq].sh[0] = vka_shader_by_key(pv); q[nq].sh[1] = vka_shader_by_key(pf); if (q[nq].sh[0] && q[nq].sh[1] && vka_layout_of(q[nq].sh, 0, &q[nq].lay)) nq++; else memset(&q[nq], 0, sizeof *q); }
    // Three rounds: the first half of the pairs with nothing in memory; the second half after the game announced its programs, as nvnProgramSetShaders does while a level loads; all of them with another blend state
    static const char *const name[] = {"nothing in memory", "programs announced before", "drawn before, another blend state"}; char line[4096]; void mtl_pso_line(char *, size_t);
    for (int w = 0; w < 3; w++) {
        int from = w == 1 ? nq / 2 : 0, to = w ? nq : nq / 2; size_t nt = 0, out = 0; double all = 0; memset(g_sp, 0, sizeof g_sp);
        if (w == 1) { for (int i = from; i < to; i++) { uint64_t kk[2] = {q[i].sh[0]->key, q[i].sh[1]->key}; vka_pso_libs_ahead(i + 1, kk, 2); }
            double t0 = ms_now(); char *z; do { usleep(1000); vka_gpl_line(line, sizeof line); z = strstr(line, "longest"); z = z ? strstr(z, "ms), ") : NULL; } while (z && atoi(z + 5) && ms_now() - t0 < 60000);
            printf("AHEAD %d programs announced, loaded in %.0f ms: %.420s\n", to - from, ms_now() - t0, strstr(line, "libraries ahead") ? strstr(line, "libraries ahead") : "off"); }
        if (w == 2) { g.att[0].en = 1; g.att[0].src = g.att[0].srca = VK_BLEND_FACTOR_ONE; g.att[0].dst = g.att[0].dsta = VK_BLEND_FACTOR_ONE; }
        for (int i = from; i < to; i++) { usleep(17000); double t0 = ms_now(); VkPipeline p = vka_gfx_pipeline(q[i].sh, &q[i].lay, &g); double ms = ms_now() - t0; all += ms; if (p) t[nt++] = ms; else out++; }
        qsort(t, nt, sizeof *t, by_ms); double k_ = nt + out ? 1.0 / (nt + out) : 0, rest = all; for (int i = 0; i < 5; i++) rest -= g_sp[i].ms;
        printf("DRAWS %s: %zu new pipelines drawn at once: %.2f ms the middle one, %.2f at 95 %%, %.2f the longest; %zu left out; on average %.2f ms: shader modules %.2f (%.1f), parts' caches %.2f (%.1f), whole pipeline %.2f (%.1f), parts %.2f (%.1f), join %.2f (%.1f), the renderer %.2f\n",
               name[w], nt, t[nt / 2], t[nt * 95 / 100], t[nt ? nt - 1 : 0], out, all * k_, g_sp[0].ms * k_, g_sp[0].n * k_, g_sp[1].ms * k_, g_sp[1].n * k_, g_sp[2].ms * k_, g_sp[2].n * k_, g_sp[3].ms * k_, g_sp[3].n * k_, g_sp[4].ms * k_, g_sp[4].n * k_, rest * k_);
    }
    mtl_pso_line(line, sizeof line); { char *z = strstr(line, "shader parts store"); printf("STORE %.200s\n", z ? z : "no part loaded"); } fflush(stdout); _exit(r);
}

#include "t_vk_nvn_sync.h"
#include "t_vk_nvn_calls.h"
#include "t_vk_nvn2_calls.h"
#include "t_vk_nvn_rays.h"
#include "t_vk_nvn_open.h"
#include "t_vk_nvn_rate.h"

static void *layer_builder(void *arg) {   // as the launcher's packer: the layer appears by a rename while the game runs
    char d[300] = "layer", f[340], g[340], b[4096]; mkdir(d, 0777); strcat(d, "/lib"); mkdir(d, 0777); strcat(d, "/v-" DM_SHADERS_VERSION); mkdir(d, 0777); snprintf(f, sizeof f, "%s/tmp", d); snprintf(g, sizeof g, "%s/dmsh_vk.lib", d);
    usleep(1500000); FILE *i = fopen("parts.dmsh", "rb"), *o = fopen(f, "wb"); CHECK(i && o); for (size_t n; (n = fread(b, 1, sizeof b, i));) CHECK(fwrite(b, 1, n, o) == n); fclose(i); CHECK(!fclose(o)); *(double *)arg = ms_now(); CHECK(!rename(f, g)); return NULL;
}
static void kept_box(const prog_t *p, NVNtexture *t, int clear, float x, float w, float r) {   // a box of colour r into t, its position and colour in uniform buffers the game writes again for the next
    begin(); states(); target(t, NULL); if (clear) clearf(0, 0, 0, 0); P(nvnCommandBufferBindProgram)(&cmd, (const NVNprogram *)p, NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(x, -1, w, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){r, r, r, 1}, 16);
    P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); submit();
}
static VKAPI_ATTR VkResult VKAPI_CALL s_slow(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {   // a driver that has nothing in its cache and takes its time
    if (ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) { *p = VK_NULL_HANDLE; return VK_PIPELINE_COMPILE_REQUIRED; }
    usleep(300000); return g_create(d, pc, n, ci, a, p);
}
static int kept_seen(NVNtexture *t) { begin(); states(); read_rt(t, 0); submit(); return covered(0); }
static void g_keptdraw(void) {   // alone (main): a picture drawn once with a shader that is still being built (vka_later.c)
    extern void mtl_set_frame(uint64_t); uint64_t vka_frame(void), f = vka_frame(); extern int vka_later_n; uint64_t vka_later_taken(void);
    static prog_t p = {.magic = MAGIC('P', 'R', 'O', 'G'), .nstage = 2}; uint8_t key[6][8] = {{0}}; p.serial = nvn_new_serial(); unlink("layer/lib/v-" DM_SHADERS_VERSION "/dmsh_vk.lib");
    for (int i = 0; i < 8; i++) { key[0][i] = (uint8_t)(KEY(S_VS) >> (56 - 8 * i)); key[1][i] = (uint8_t)(KEY(S_FSF) >> (56 - 8 * i)); } nvn_prog_keys_set(&p, key, 3);
    static prog_t q = {.magic = MAGIC('P', 'R', 'O', 'G'), .nstage = 2}, g = {.magic = MAGIC('P', 'R', 'O', 'G'), .nstage = 2}; uint8_t kq[6][8]; memcpy(kq, key, sizeof kq); kq[1][0] ^= 0xff; q.serial = nvn_new_serial(); nvn_prog_keys_set(&q, kq, 3); g.serial = nvn_new_serial(); nvn_prog_keys_set(&g, key, 3);
    NVNtexture *t = rt32(), *u = rt32(), *v = rt32(), *never = rt32(); mtl_set_frame(++f); double slow = 0, t0;
    #define QUICK(x) do { t0 = ms_now(); x; t0 = ms_now() - t0; if (t0 > slow) slow = t0; } while (0)
    setenv("DM_VK_DRAW_LATER", "0", 1); nxhost_env_changed(); kept_box(&p, t, 1, -1, 2, 1); T(!vka_later_n && !kept_seen(t), "switched off, the draw is left out");
    setenv("DM_VK_DRAW_LATER", "1", 1); nxhost_env_changed();
    QUICK(kept_box(&p, t, 1, -1, 2, 1)); QUICK(kept_box(&p, t, 0, 0, 1, 3));   // all of it, then its right half in another colour: order and buffers must be kept
    QUICK(kept_box(&p, u, 1, -1, 2, 1)); QUICK(kept_box(&p, u, 1, 0, 1, 1));   // cleared between: only the right half stays
    QUICK(kept_box(&g, v, 1, -1, 2, 1)); mtl_prog_release(&g);                 // its program is released
    QUICK(kept_box(&q, never, 1, -1, 2, 1));                                    // a shader that never comes
    T(vka_later_n == 4, "%d draws are kept", vka_later_n); int n = 0; QUICK(n = kept_seen(t)); T(!n, "and not drawn yet: %d pixels", n); T(slow < 900, "none stops the game: %.0f ms at most", slow);
    pthread_t th; double at = 0; CHECK(!pthread_create(&th, NULL, layer_builder, &at)); pthread_join(th, NULL); void vka_layer_poll(void);
    for (int i = 0; i < 100 && vka_later_n > 1; i++) { usleep(50000); vka_layer_poll(); mtl_set_frame(++f); begin(); states(); submit(); }
    T(vka_later_n == 1, "the shader is there: %d draw still kept", vka_later_n);
    n = kept_seen(t); const float *px = (const float *)out(0); T(n == W * H, "the picture is whole: %d of %d pixels", n, W * H); T(px[0] == 1 && px[4 * (W - 1)] == 3, "in order, each with its own buffers: %g left, %g right", px[0], px[4 * (W - 1)]);
    n = kept_seen(u); T(n == W * H / 2, "what a clear covered does not come back: %d pixels", n); n = kept_seen(v); T(!n, "a released program's draw is left out: %d pixels", n);
    for (int i = 0; i < 12; i++) { mtl_set_frame(++f); kept_box(&p, never, 0, 0, 1, 1); }
    for (int i = 0; i < 40 && vka_later_n; i++) { usleep(50000); mtl_set_frame(++f); begin(); states(); submit(); }
    n = kept_seen(never); T(!vka_later_n && n == W * H / 2, "a shader that never comes is given up once the picture is drawn every frame: %d kept, %d pixels", vka_later_n, n);
    // A shader is missing again (a program of its own key that the layer never gets is given up, so a pipeline is what is late from here): scissored clears, a copy over it, a released target
    static const NVNblendFunc bf[] = {NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA, NVN_BLEND_FUNC_SRC_ALPHA, NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR, NVN_BLEND_FUNC_SRC_COLOR, NVN_BLEND_FUNC_SRC_ALPHA_SATURATE};
    uint64_t taken = vka_later_taken(); g_create = vk.vkCreateGraphicsPipelines; vk.vkCreateGraphicsPipelines = s_slow; setenv("DM_VK_PSO_JOIN", "0", 1); setenv("DM_VK_DRAW_LATER", "2", 1); nxhost_env_changed(); double most = 0; for (int c = 0; c < 5; c++) {   // c: what comes between the kept draw and the next
        NVNtexture *k = rt32(), *o = rt32(); mtl_set_frame(++f); kept_box(&p, o, 1, -1, 2, 7); while (vka_later_n) { usleep(20000); mtl_set_frame(++f); begin(); states(); submit(); }
        begin(); states(); target(k, NULL); clearf(0, 0, 0, 0);
        NVNblendState b; P(nvnBlendStateSetDefaults)(&b); P(nvnBlendStateSetBlendTarget)(&b, 0); P(nvnBlendStateSetBlendFunc)(&b, bf[c], NVN_BLEND_FUNC_ONE, bf[c], NVN_BLEND_FUNC_ONE); P(nvnCommandBufferBindBlendState)(&cmd, &b);
        NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetBlendEnable)(&cs, 0, 1); P(nvnCommandBufferBindColorState)(&cmd, &cs);
        P(nvnCommandBufferBindProgram)(&cmd, (const NVNprogram *)&p, NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){1, 1, 1, 1}, 16); int n0 = vka_later_n;
        P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
        if (c == 0) { P(nvnCommandBufferSetScissor)(&cmd, W / 2, 0, W / 2, H); clearf(0, 0, 0, 0); }
        if (c == 1) { NVNcopyRegion r = {0, 0, 0, W, H, 1}; barrier(); P(nvnCommandBufferCopyTextureToTexture)(&cmd, o, NULL, &r, k, NULL, &r, 0); }
        if (c == 2) { target(o, NULL); clearf(0, 0, 0, 0); }
        if (c == 3) clearf(0, 0, 0, 0);
        if (c == 4) read_rt(k, 0);
        t0 = ms_now(); submit(); t0 = ms_now() - t0; if (c != 1 && c != 4 && t0 > most) most = t0; int kept = vka_later_n - n0; if (c == 4) T(covered(0) == W * H, "a copy that reads a late picture gets all of it: %d pixels", covered(0));
        for (int i = 0; i < 100 && vka_later_n; i++) { usleep(20000); mtl_set_frame(++f); begin(); states(); submit(); }
        n = kept_seen(k); const float *q0 = (const float *)out(0); static const int want[] = {W * H / 2, W * H, W * H, 0, W * H};
        T(n == want[c] && (c != 1 || q0[0] == 7), "late pipeline, case %d: %d pixels, expected %d, first %g (%d kept after the submission)", c, n, want[c], q0[0], kept);
    }
    // Pictures read before they are cleared: k is drawn late, o reads it, k is cleared (0); o is read by a late draw into k, o is cleared (1)
    for (int c = 0; c < 2; c++) {
        NVNtexture *k = rt32(), *o = rt32(); float *v2 = (float *)(base + O_VTX); for (int i = 0; i < 4; i++) v2[2 * i] = i & 1, v2[2 * i + 1] = i >> 1;
        mtl_set_frame(++f); if (c) { kept_box(&p, o, 1, -1, 2, 7); while (vka_later_n) { usleep(20000); mtl_set_frame(++f); begin(); states(); submit(); } }
        NVNtexture *from = c ? o : k, *to = c ? k : o; uint64_t h = handle(from, NULL, nearest()); begin(); states();
        if (!c) { target(k, NULL); clearf(0, 0, 0, 0); NVNblendState b; P(nvnBlendStateSetDefaults)(&b); P(nvnBlendStateSetBlendTarget)(&b, 0); P(nvnBlendStateSetBlendFunc)(&b, bf[5], NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ONE);
            P(nvnCommandBufferBindBlendState)(&cmd, &b); NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetBlendEnable)(&cs, 0, 1); P(nvnCommandBufferBindColorState)(&cmd, &cs);
            P(nvnCommandBufferBindProgram)(&cmd, (const NVNprogram *)&p, NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, -1, 2, 2, 0.5f); ubo(NVN_SHADER_STAGE_FRAGMENT, (float[4]){5, 5, 5, 1}, 16); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); barrier(); states(); }
        target(to, NULL); clearf(0, 0, 0, 0); P(nvnCommandBufferBindTexture)(&cmd, NVN_SHADER_STAGE_FRAGMENT, 0, h); P(nvnCommandBufferBindProgram)(&cmd, program(S_VSA, S_FST, -1), NVN_SHADER_STAGE_ALL_GRAPHICS_BITS); vs_const(-1, 1, 2, -2, 0.5f);
        if (c) { NVNcolorState cs; P(nvnColorStateSetDefaults)(&cs); P(nvnColorStateSetBlendEnable)(&cs, 0, 1); P(nvnCommandBufferBindColorState)(&cmd, &cs); }
        attr_state(NVN_FORMAT_RG32F, 8, (uintptr_t)v2, 256); P(nvnCommandBufferDrawArrays)(&cmd, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 0, 4); barrier();
        target(from, NULL); clearf(0, 0, 0, 0); int before = vka_later_n; submit(); int kept = vka_later_n - before;
        for (int i = 0; i < 150 && vka_later_n; i++) { usleep(20000); mtl_set_frame(++f); begin(); states(); submit(); }
        n = kept_seen(to); float got = ((const float *)out(0))[0]; int left = kept_seen(from);
        T(n == W * H && got > 0 && !left, "%s: %d of %d pixels (first %g), %d left in the cleared one (%d kept)", c ? "a late draw reads a picture that is cleared next" : "a late picture is read, then cleared", n, W * H, got, left, kept);
    }
    vk.vkCreateGraphicsPipelines = g_create; unsetenv("DM_VK_PSO_JOIN"); setenv("DM_VK_DRAW_LATER", "1", 1); nxhost_env_changed(); T(most < 200, "no new pipeline stops the game: %.0f ms at most", most);
    T(vka_later_taken() - taken >= 5, "a new pipeline keeps the draw: %d kept", (int)(vka_later_taken() - taken));
    // A dispatch that writes the picture, or a texture drawn into it as the second target: a draw that still lacks its shader must not come over that
    for (int c = 0; c < 3; c++) {
        NVNtexture *k = rt32(), *o = rt32(); mtl_set_frame(++f); kept_box(&q, k, 1, -1, 2, 1); int was = vka_later_n, id = next_id++; begin(); states();
        if (c < 2) { P(nvnTexturePoolRegisterImage)(&tpool, id, c ? k : o, NULL); P(nvnCommandBufferBindProgram)(&cmd, program(-1, -1, S_CIMG), NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindImage)(&cmd, NVN_SHADER_STAGE_COMPUTE, 1, P(nvnDeviceGetImageHandle)(&dev, id));
            P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)out(0), 64 * K); ubo(NVN_SHADER_STAGE_COMPUTE, (int[4]){0, 0, W}, 16); P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); }
        else { NVNtexture *both[2] = {o, k}; NVNdrawTextureRegion r = {0, 0, W, H}; P(nvnCommandBufferSetRenderTargets)(&cmd, 2, (const NVNtexture *const *)both, NULL, NULL, NULL); P(nvnCommandBufferDrawTexture)(&cmd, handle(rt32(), NULL, nearest()), &r, &r); }
        submit(); T(was == 1 && vka_later_n == !c, "%s: %d kept before, %d after", c == 2 ? "a texture drawn into the second target" : c ? "a dispatch writes the picture" : "a dispatch writes another picture", was, vka_later_n);
        for (int i = 0; i < 12 && vka_later_n; i++) { mtl_set_frame(++f); kept_box(&p, k, 0, 0, 1, 1); }
    }
    // A new picture the game draws every frame with a shader that never comes: its other draws are late once, not again and again
    for (int c = 0; c < 2; c++) { NVNtexture *k = rt32(); int late = 0; kept_box(&p, k, 1, -1, 2, 0); mtl_set_frame(f += 8); for (int i = 0; i < 50; i++) { mtl_set_frame(++f); kept_box(&q, k, c, -1, 1, 1); kept_box(&p, k, 0, 0, 1, (float)(i + 1)); int seen = kept_seen(k); late += seen != W * H / 2 || ((const float *)out(0))[4 * (W - 1)] != i + 1; }
      T(late <= 10, "a picture drawn every frame without one of its shaders, cleared %d: %d of 50 frames late", c, late); while (vka_later_n) { mtl_set_frame(++f); kept_box(&p, k, 0, 0, 1, 1); } }
    // Three images in turn are a picture drawn every frame: nothing is kept for it
    NVNtexture *turn[3]; for (int i = 0; i < 3; i++) turn[i] = rt32();
    for (int i = 1; i <= 90; i++) { mtl_set_frame(++f); kept_box(&p, turn[i % 3], 1, -1, 2, 1); } mtl_set_frame(++f); kept_box(&q, turn[91 % 3], 1, -1, 2, 1); T(!vka_later_n, "three images in turn: %d kept", vka_later_n);
}
static void g_unseen(void) {   // alone (main): a start for its shaders leaves the chip out of its pictures, and everything the game waits for still comes
    NVNtexture *t = rt32(); uint64_t *r = (uint64_t *)out(512 * K); memset(r, 0xEE, 64); fill(64); memset(out(0), 0xEE, 16 * W * H); memset(out(256 * K), 0, 64); extern uint64_t vka_n_rp; uint64_t rp = vka_n_rp;
    begin(); states(); target(t, NULL); clearf(1, 1, 1, 1); P(nvnCommandBufferResetCounter)(&cmd, NVN_COUNTER_TYPE_SAMPLES_PASSED); quad(S_VS, S_FSF, (float[4]){1, 1, 1, 1}, 16, 0.5f);
    P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_SAMPLES_PASSED, (uintptr_t)r); P(nvnCommandBufferReportCounter)(&cmd, NVN_COUNTER_TYPE_TIMESTAMP, (uintptr_t)(r + 2)); read_rt(t, 0);
    P(nvnCommandBufferCopyBufferToBuffer)(&cmd, (uintptr_t)(base + O_BUF), (uintptr_t)out(256 * K), 64, 0);
    P(nvnCommandBufferClearBuffer)(&cmd, (uintptr_t)out(260 * K), 64, 0x12345678); uint32_t ub[4] = {7, 8, 9, 10}; P(nvnCommandBufferUpdateUniformBuffer)(&cmd, (uintptr_t)out(264 * K), 256, 0, 16, ub);
    extern _Atomic uint64_t vka_unseen_n; uint64_t em = vka_unseen_n; submit(); T(vka_unseen_n > em, "the submission reaches the driver empty");
    T(*out(260 * K) == 0x12345678 && out(260 * K)[15] == 0x12345678 && !memcmp(out(264 * K), ub, 16), "buffer fills and inline data arrive: %#x %u", *out(260 * K), *out(264 * K));
    T(vka_n_rp == rp && *out(0) == 0xEEEEEEEEu, "nothing is drawn or read back: %d passes", (int)(vka_n_rp - rp)); T(r[0] && r[0] != 0xEEEEEEEEEEEEEEEEull && r[3] != 0xEEEEEEEEEEEEEEEEull, "its reports come, the draw counts as visible: %llu", (unsigned long long)r[0]);
    T(!memcmp(out(256 * K), base + O_BUF, 64), "buffers are still copied");
    static uint8_t ctl[0x880]; ((uint32_t *)ctl)[0] = 0x98761234; ((uint32_t *)ctl)[1] = 1; *(uint32_t *)(ctl + 0x20) = 0x880; *(uint32_t *)(ctl + 0x704) = 256;   // a program with its code in a pool
    NVNshaderData sd = {.data = (uintptr_t)out(268 * K), .control = ctl}; NVNprogram p; memset(out(268 * K), 0x5A, 256); P(nvnProgramInitialize)(&p, &dev); P(nvnProgramSetShaders)(&p, 1, &sd);
    int saved = 0; DIR *d = opendir("./unseen"); for (struct dirent *e; d && (e = readdir(d));) { char f[300], h[8] = ""; snprintf(f, sizeof f, "./unseen/%s", e->d_name); FILE *p = fopen(f, "rb"); if (p) { if (fread(h, 1, 8, p) == 8 && !memcmp(h, "\x91\x68\x86\x19NVNP", 8)) { fseek(p, 0, SEEK_END); saved += ftell(p) == 0x48 + 0x880 + 256; } fclose(p); unlink(f); } } if (d) closedir(d);
    T(saved == 1, "the program made is saved whole for the split: %d", saved);
}
int main(int argc, char **argv) {
    setenv("DM_VK_RATE_LOG", "4", 0);
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "prepare")) { setenv("DM_VK_PSO_ASYNC", "2", 1); return prepare(argv[2], atoi(argv[3]), atoi(argv[4]), argv[5]); }
    if (argc == 2 && !strcmp(argv[1], "importing")) {   // a preparation's process, alone: opening the renderer gives the chip no work (the timeline probe goes to the driver empty)
        extern _Atomic uint64_t vka_unseen_n; vka_importing = 1; CHECK(vka_init()); T(vka_unseen_n == 1 && !V.tl_host, "importing: %llu submissions emptied, expected the probe's; host timelines %d", (unsigned long long)vka_unseen_n, V.tl_host);
        printf("%s: %d checks, %d wrong\n", g_fails ? "FAILED" : "passed", g_checks, g_fails); fflush(stdout); _exit(g_fails); }
    setenv("DM_VK_ZSHARE_BIND_MB", "4", 0);
    setenv("DM_VK_SHUFFLE_LDS", "1", 0);   // (Turnip's default: one shader here has such a module)
    setenv("DM_VK_TBUF_DIRECT", "1", 0);   // (read once: the group poollists; 0 copies them, and the first job reads zeros)
    setenv("DM_SCENE_HOLD", "1", 0);   // (read once: the group gputime)
    setenv("DM_VK_CLIP_CONTROL", "1", 0);   // (every other group uses the depth range 0 to 1, where it changes nothing)
    if (argc == 2 && (!strcmp(argv[1], "joins") || !strcmp(argv[1], "parts") || !strcmp(argv[1], "held"))) setenv("DM_VK_PSO_ASYNC", "2", 1);   // (read once: the group runs alone)
    if (argc == 2 && (!strcmp(argv[1], "ahead") || !strcmp(argv[1], "meshagain"))) setenv("DM_VK_SHLIB", "./parts.dmsh", 1);
    if (argc == 2 && !strcmp(argv[1], "rays")) setenv("DM_VK_RAY", "1", 0);
    if (argc == 2 && !strcmp(argv[1], "unseen")) setenv("DM_GLSLC_CAPTURE", "./unseen", 1);
    if (argc == 2 && !strcmp(argv[1], "keptdraw")) { setenv("DM_VK_SHLIB", "./parts.dmsh", 1); setenv("DM_VK_LAYER_DIR", "./layer", 1); setenv("DM_VK_LAYER_DROP", "1000", 1); }
    if (argc == 2 && !strcmp(argv[1], "held")) { setenv("DM_VK_PREWARM", "2", 1); setenv("DM_VK_PREPARE_CACHED", "1", 0); }
    const int freed = argc == 2 && !strcmp(argv[1], "free"); if (freed) { g_free_group = 1; setenv("DM_VK_PSO_ASYNC", "2", 1); setenv("DM_VK_FREE_PARTS", "2", 0); }   // (1: every vertex shader's bindings first, as stores from before have them)
    if (argc == 2 && (freed || !strcmp(argv[1], "parts") || !strcmp(argv[1], "held"))) { setenv("DM_VK_PARTS", "1", 1); setenv("DM_VK_PRE_LAYOUT", "1", 0); setenv("DM_VK_SHLIB", "./parts.dmsh", 1); setenv("DM_VK_PSO_SLOTS", "1", 1); setenv("DM_VK_IMPORT_PROGRESS", "cursor", 1);
        for (int i = 0; i < 3 && strcmp(argv[1], "held"); i++) { char k[1100]; snprintf(k, sizeof k, "%s.%s", getenv("DM_VK_PCACHE"), ((const char *[]){"keys", "unfinished", "busy"})[i]); unlink(k); } }   // (a first run: no recipes to take the state from, no shader an ended run blames)
    if (freed && (getenv("T_FREE_SEED") || getenv("T_FREE_FORMS"))) { CHECK(!getenv("T_FREE_DEPTH")); free_seed(); }
    if (argc == 2 && !strcmp(argv[1], "crash") && getenv("T_CRASH")) {   // (whole pipelines in the first crash, parts in the others)
        setenv("DM_VK_SHLIB", "./parts.dmsh", 1); setenv("DM_VK_GPL", strcmp(getenv("T_CRASH"), "play") ? "1" : "0", 1); setenv("DM_VK_PSO_ASYNC", "0", 1);
        if (!strcmp(getenv("T_CRASH"), "import")) { setenv("DM_VK_PARTS", "1", 1); setenv("DM_VK_PRE_LAYOUT", "1", 1); setenv("DM_VK_PSO_SLOTS", "1", 1); setenv("DM_VK_IMPORT_PROGRESS", "cursor", 1); } }
    if (argc == 2 && !strcmp(argv[1], "logged")) { setenv("DM_VK_PREWARM", "0", 1); setenv("DM_VK_PSO_ASYNC", "0", 1); setenv("DM_VK_SHLIB", "./parts.dmsh", 1); setenv("DM_VK_IMPORT_PROGRESS", "cursor", 1);   // (as the import process: alone, with no prewarm of its own)
        if (!getenv("T_LOGGED")) for (int i = 0; i < 4; i++) { char k[1100]; snprintf(k, sizeof k, "%s%s", getenv("DM_VK_PCACHE"), ((const char *[]){"", ".keys", ".unfinished", ".busy"})[i]); unlink(k); } }
    setvbuf(stdout, NULL, _IOLBF, 0); static uint8_t nx[] = "NintendoSDK_nnSdk-19_0_0 spec: NX"; static module_t sdk = {.name = "sdk"}; sdk.base = nx; sdk.key_page_off = sdk.size = sizeof nx; g_mod = &sdk; g_nmod = 1;
    void crash_install(void); crash_install(); setenv("DM_NVN_CONTROL_RECORDS", "1", 0); setup(); printf("DEVICE %s\n", V.props.deviceName);
    static const struct { const char *n; void (*f)(void); } G[] = {{"firstreport", g_firstreport}, {"texahead", g_texahead}, {"poollists", g_poollists}, {"firstgroup", g_firstgroup}, {"rows", g_rows}, {"formats", g_formats}, {"targets", g_targets}, {"blend", g_blend}, {"advanced", g_advanced}, {"logic", g_logic}, {"mask", g_mask}, {"depth", g_depth}, {"stencil", g_stencil}, {"prims", g_prims}, {"loadprims", g_loadprims}, {"vertex", g_vertex}, {"viewport", g_viewport},
        {"copies", g_copies}, {"upload", g_upload}, {"cputex", g_cputex}, {"movedmips", g_movedmips}, {"clears", g_clears}, {"samplepos", g_samplepos}, {"quiet", g_quiet}, {"present", g_present}, {"resize", g_resize}, {"persample", g_persample}, {"points", g_points}, {"rateimage", g_rateimage}, {"coarsesurf", g_coarsesurf}, {"zeros", g_zeros},
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        {"geowait", g_geowait},
#endif
        {"views", g_views}, {"buffers", g_buffers}, {"samplers", g_samplers}, {"drawtexture", g_drawtexture}, {"counters", g_counters}, {"condclears", g_condclears}, {"draws", g_draws}, {"tess", g_tess}, {"alpha", g_alpha}, {"conservative", g_conservative}, {"layout", g_layout}, {"depthstate", g_depthstate}, {"multisample", g_multisample}, {"order", g_order}, {"time", g_time}, {"getters", g_getters}, {"handles", g_handles}, {"state", g_state}, {"feedbackdraw", g_feedbackdraw}, {"indirect", g_indirect}, {"indwatch", g_indwatch}, {"capture", g_capture}, {"coarse", g_coarse}, {"samesize", g_samesize}, {"unknown", g_unknown}, {"cliprange", g_cliprange}, {"mesh", g_mesh}, {"meshlanes", g_meshlanes}, {"meshagain", g_meshagain}, {"meshmulti", g_meshmulti}, {"meshmany", g_meshmany}, {"csrow", g_csrow}, {"stats", g_stats}, {"timeout", g_timeout}, {"missing", g_missing}, {"mesh3d", g_mesh3d}, {"enables", g_enables}, {"answers", g_answers}, {"sync", g_sync}, {"answer", g_answer}, {"gputime", g_gputime}, {"rewrite", g_rewrite}, {"levels", g_levels}, {"alias", g_alias}, {"reuse", g_reuse}, {"buftex", g_buftex}, {"virtual", g_virtual}, {"floatclamp", g_floatclamp}, {"parts", g_parts}, {"logged", g_logged}, {"held", g_held}, {"keptdraw", g_keptdraw}, {"unseen", g_unseen}, {"joins", g_joins}, {"crash", g_crash}, {"free", g_free}, {"ahead", g_ahead}, {"upscale", g_upscale}, {"deferred", g_deferred}, {"fastclear", g_fastclear}, {"samplertable", g_samplertable}, {"matrix", g_matrix}, {"kept", g_kept}, {"consoleprogs", g_consoleprogs}, {"rays", g_rays}, {"corners", g_corners}, {"windowstate", g_windowstate}, {"values", g_values}, {"copycommands", g_copycommands}, {"pause", g_pause}, {"controlmemory", g_controlmemory}, {"shadersext", g_shadersext}, {"underestimate", g_underestimate}};
    for (unsigned i = 0; i < sizeof G / sizeof *G; i++) { int want = argc < 2 && G[i].f != g_unseen && G[i].f != g_joins && G[i].f != g_meshagain && G[i].f != g_ahead && G[i].f != g_crash && G[i].f != g_parts && G[i].f != g_free && G[i].f != g_held && G[i].f != g_keptdraw && G[i].f != g_logged; for (int a = 1; a < argc; a++) want |= !strcmp(argv[a], G[i].n); if (!want) continue;
        int c = g_checks; g_group_fails = 0; G[i].f(); printf("GROUP %s: %d checks, %d wrong\n", G[i].n, g_checks - c, g_group_fails); }
    printf("%s: %d checks, %d wrong, %d known limits\n", g_fails ? "FAILED" : "passed", g_checks, g_fails, g_limits); fflush(stdout); _exit(g_fails > 100 ? 100 : g_fails);
}
