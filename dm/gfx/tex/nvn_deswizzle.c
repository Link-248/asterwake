//     (x%64/32)·256 + (y%8/2)·64 + (x%32/16)·32 + (y%2)·16 + x%16
// Tegra X1 block-linear layout (public descriptions: deko3d / Ryujinx BlockLinearLayout):
//   GOB = 64 bytes × 8 rows = 512 bytes; offset of (x byte, y row) within a GOB =
//     (x%64/32)·256 + (y%8/2)·64 + (x%32/16)·32 + (y%2)·16 + x%16
//   The Switch 2 (NVN2) orders a GOB's 16-byte pieces otherwise: (x%64/32)·256 + (y%8/4)·128 + (x%32/16)·64 + (y%4/2)·32 + (y%2)·16 + x%16 (nvn_gob_switch2)
//   block = 1 GOB wide × 2^tileH GOBs high × 2^tileD GOBs deep, ordered y first then z within a block; blocks fill the level in x → y → z row-major order.
// Level / layer start offsets and the actual block height and block depth of this level come from nvn_tex.c; here we only do intra-level addressing and copying.
#include "nvn_deswizzle.h"
#include <string.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif

int nvn_gob_switch2;   // see nvn_deswizzle.h

static uint32_t gob_off(uint32_t x, uint32_t y) {
    if (nvn_gob_switch2) return (x % 64 / 32) * 256 + (y % 8 / 4) * 128 + (x % 32 / 16) * 64 + (y % 4 / 2) * 32 + (y % 2) * 16 + x % 16;
    return (x % 64 / 32) * 256 + (y % 8 / 2) * 64 + (x % 32 / 16) * 32 + (y % 2) * 16 + x % 16;
}

uint64_t nvn_bl_offset(uint32_t x, uint32_t y, uint32_t z, uint32_t row_bytes, uint32_t rows, unsigned th, unsigned td) {
    uint32_t bh = 1u << th, bd = 1u << td;
    uint64_t gobs_x = (row_bytes + 63) / 64, blocks_y = (rows + 8 * bh - 1) / (8 * bh);
    uint64_t block = 512ull * bh * bd;                                  // bytes in one block
    return (z / bd) * gobs_x * blocks_y * block                        // which block layer (along depth)
         + (y / (8 * bh)) * gobs_x * block                             // which block row
         + (x / 64) * block                                            // which block column
         + ((z % bd) * bh + (y % (8 * bh)) / 8) * 512ull               // which GOB within the block
         + gob_off(x, y);
}

static uint32_t mip(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }

// Geometry of this level: width-in-blocks byte count, block row count, slice count, and where this level and layer starts in storage; returns -1 for unsupported textures
int nvn_deswizzle_geom(const nvn_texdesc *d, unsigned level, unsigned layer,
                       uint32_t *row_bytes, uint32_t *rows, uint32_t *slices, uint64_t *base, unsigned *th, unsigned *td, uint32_t *bpb) {
    if (d->target == 5 || d->target == 6 || d->target == 10 || (d->flags & 0x50) || d->samples > 1) return -1;   // MS / BUFFER / LINEAR / LINEAR_RENDER_TARGET
    int bw, bh; *bpb = (uint32_t)nvn_fmt_bpb(d->format, &bw, &bh);
    if (!*bpb || level >= (d->levels ? d->levels : 1)) return -1;
    nvn_texlayout L; nvn_tex_layout(d, &L);
    if (layer >= L.layers) return -1;
    int one_d = d->target == 0 || d->target == 3;
    uint32_t w = mip(d->width, level), h = one_d ? 1 : mip(d->height, level);
    *slices = d->target == 2 ? mip(d->depth ? d->depth : 1, level) : 1;
    *row_bytes = (w + bw - 1) / bw * *bpb; *rows = (h + bh - 1) / bh;
    *base = (uint64_t)layer * L.layer_size + nvn_tex_level_offset(d, level);
    nvn_tex_level_tiles(d, level, th, td);
    return 0;
}

#ifdef __aarch64__
// Register-tiled ARM64 NEON GOB (64B x 8 rows = 512B) kernels.
// Every full GOB reads/writes contiguous 64-byte cache lines into 16-byte NEON vectors (uint8x16_t),
// hoisting all block-linear arithmetic and row-pitch multiplications out of the inner GOB-column loop.
// Software prefetches pull the next GOBs along the strided block-linear walk into L1 before use.

#define PREFETCH_GOB(p, w) do { \
    const uint8_t *pf_ = (p); \
    __builtin_prefetch(pf_ + 0,   (w), 0); \
    __builtin_prefetch(pf_ + 64,  (w), 0); \
    __builtin_prefetch(pf_ + 128, (w), 0); \
    __builtin_prefetch(pf_ + 192, (w), 0); \
    __builtin_prefetch(pf_ + 256, (w), 0); \
    __builtin_prefetch(pf_ + 320, (w), 0); \
    __builtin_prefetch(pf_ + 384, (w), 0); \
    __builtin_prefetch(pf_ + 448, (w), 0); \
} while (0)

// Tegra X1 full GOB row (8 rows x full_gx * 64B): block-linear -> linear
// noinline keeps the leaf loop's register allocation tight with zero stack spills even at -O1.
static __attribute__((noinline)) void neon_x1_full_to_lin(const uint8_t * restrict g, uint8_t * restrict o0, size_t pitch, uint32_t full_gx, size_t step) {
    uint8_t *o1 = o0 + pitch, *o2 = o1 + pitch, *o3 = o2 + pitch;
    uint8_t *o4 = o3 + pitch, *o5 = o4 + pitch, *o6 = o5 + pitch, *o7 = o6 + pitch;
    const uint8_t *s = g;
    enum { PF = 3 };
    for (uint32_t gx = 0; gx < full_gx; gx++, s += step) {
        if (gx + PF < full_gx) PREFETCH_GOB(s + (size_t)PF * step, 0);
        // Rows 0, 1: s+0..63 and s+256..319
        uint8x16_t a0 = vld1q_u8(s + 0),   a1 = vld1q_u8(s + 16),  a2 = vld1q_u8(s + 32),  a3 = vld1q_u8(s + 48);
        uint8x16_t a4 = vld1q_u8(s + 256), a5 = vld1q_u8(s + 272), a6 = vld1q_u8(s + 288), a7 = vld1q_u8(s + 304);
        vst1q_u8(o0 + 0, a0); vst1q_u8(o0 + 16, a2); vst1q_u8(o0 + 32, a4); vst1q_u8(o0 + 48, a6); o0 += 64;
        vst1q_u8(o1 + 0, a1); vst1q_u8(o1 + 16, a3); vst1q_u8(o1 + 32, a5); vst1q_u8(o1 + 48, a7); o1 += 64;
        // Rows 2, 3: s+64..127 and s+320..383
        uint8x16_t b0 = vld1q_u8(s + 64),  b1 = vld1q_u8(s + 80),  b2 = vld1q_u8(s + 96),  b3 = vld1q_u8(s + 112);
        uint8x16_t b4 = vld1q_u8(s + 320), b5 = vld1q_u8(s + 336), b6 = vld1q_u8(s + 352), b7 = vld1q_u8(s + 368);
        vst1q_u8(o2 + 0, b0); vst1q_u8(o2 + 16, b2); vst1q_u8(o2 + 32, b4); vst1q_u8(o2 + 48, b6); o2 += 64;
        vst1q_u8(o3 + 0, b1); vst1q_u8(o3 + 16, b3); vst1q_u8(o3 + 32, b5); vst1q_u8(o3 + 48, b7); o3 += 64;
        // Rows 4, 5: s+128..191 and s+384..447
        uint8x16_t c0 = vld1q_u8(s + 128), c1 = vld1q_u8(s + 144), c2 = vld1q_u8(s + 160), c3 = vld1q_u8(s + 176);
        uint8x16_t c4 = vld1q_u8(s + 384), c5 = vld1q_u8(s + 400), c6 = vld1q_u8(s + 416), c7 = vld1q_u8(s + 432);
        vst1q_u8(o4 + 0, c0); vst1q_u8(o4 + 16, c2); vst1q_u8(o4 + 32, c4); vst1q_u8(o4 + 48, c6); o4 += 64;
        vst1q_u8(o5 + 0, c1); vst1q_u8(o5 + 16, c3); vst1q_u8(o5 + 32, c5); vst1q_u8(o5 + 48, c7); o5 += 64;
        // Rows 6, 7: s+192..255 and s+448..511
        uint8x16_t d0 = vld1q_u8(s + 192), d1 = vld1q_u8(s + 208), d2 = vld1q_u8(s + 224), d3 = vld1q_u8(s + 240);
        uint8x16_t d4 = vld1q_u8(s + 448), d5 = vld1q_u8(s + 464), d6 = vld1q_u8(s + 480), d7 = vld1q_u8(s + 496);
        vst1q_u8(o6 + 0, d0); vst1q_u8(o6 + 16, d2); vst1q_u8(o6 + 32, d4); vst1q_u8(o6 + 48, d6); o6 += 64;
        vst1q_u8(o7 + 0, d1); vst1q_u8(o7 + 16, d3); vst1q_u8(o7 + 32, d5); vst1q_u8(o7 + 48, d7); o7 += 64;
    }
}

// Tegra X1 full GOB row (8 rows x full_gx * 64B): linear -> block-linear
static __attribute__((noinline)) void neon_x1_full_to_bl(uint8_t * restrict g, const uint8_t * restrict o0, size_t pitch, uint32_t full_gx, size_t step) {
    const uint8_t *o1 = o0 + pitch, *o2 = o1 + pitch, *o3 = o2 + pitch;
    const uint8_t *o4 = o3 + pitch, *o5 = o4 + pitch, *o6 = o5 + pitch, *o7 = o6 + pitch;
    uint8_t *s = g;
    enum { PF = 3 };
    for (uint32_t gx = 0; gx < full_gx; gx++, s += step) {
        if (gx + PF < full_gx) PREFETCH_GOB(s + (size_t)PF * step, 1);
        // Rows 0, 1 -> contiguous 64B at s+0 and s+256 (max 8 live NEON regs -> zero spills)
        uint8x16_t a0 = vld1q_u8(o0 + 0), a2 = vld1q_u8(o0 + 16), a4 = vld1q_u8(o0 + 32), a6 = vld1q_u8(o0 + 48); o0 += 64;
        uint8x16_t a1 = vld1q_u8(o1 + 0), a3 = vld1q_u8(o1 + 16), a5 = vld1q_u8(o1 + 32), a7 = vld1q_u8(o1 + 48); o1 += 64;
        vst1q_u8(s + 0,   a0); vst1q_u8(s + 16,  a1); vst1q_u8(s + 32,  a2); vst1q_u8(s + 48,  a3);
        vst1q_u8(s + 256, a4); vst1q_u8(s + 272, a5); vst1q_u8(s + 288, a6); vst1q_u8(s + 304, a7);
        // Rows 2, 3 -> contiguous 64B at s+64 and s+320
        uint8x16_t b0 = vld1q_u8(o2 + 0), b2 = vld1q_u8(o2 + 16), b4 = vld1q_u8(o2 + 32), b6 = vld1q_u8(o2 + 48); o2 += 64;
        uint8x16_t b1 = vld1q_u8(o3 + 0), b3 = vld1q_u8(o3 + 16), b5 = vld1q_u8(o3 + 32), b7 = vld1q_u8(o3 + 48); o3 += 64;
        vst1q_u8(s + 64,  b0); vst1q_u8(s + 80,  b1); vst1q_u8(s + 96,  b2); vst1q_u8(s + 112, b3);
        vst1q_u8(s + 320, b4); vst1q_u8(s + 336, b5); vst1q_u8(s + 352, b6); vst1q_u8(s + 368, b7);
        // Rows 4, 5 -> contiguous 64B at s+128 and s+384
        uint8x16_t c0 = vld1q_u8(o4 + 0), c2 = vld1q_u8(o4 + 16), c4 = vld1q_u8(o4 + 32), c6 = vld1q_u8(o4 + 48); o4 += 64;
        uint8x16_t c1 = vld1q_u8(o5 + 0), c3 = vld1q_u8(o5 + 16), c5 = vld1q_u8(o5 + 32), c7 = vld1q_u8(o5 + 48); o5 += 64;
        vst1q_u8(s + 128, c0); vst1q_u8(s + 144, c1); vst1q_u8(s + 160, c2); vst1q_u8(s + 176, c3);
        vst1q_u8(s + 384, c4); vst1q_u8(s + 400, c5); vst1q_u8(s + 416, c6); vst1q_u8(s + 432, c7);
        // Rows 6, 7 -> contiguous 64B at s+192 and s+448
        uint8x16_t d0 = vld1q_u8(o6 + 0), d2 = vld1q_u8(o6 + 16), d4 = vld1q_u8(o6 + 32), d6 = vld1q_u8(o6 + 48); o6 += 64;
        uint8x16_t d1 = vld1q_u8(o7 + 0), d3 = vld1q_u8(o7 + 16), d5 = vld1q_u8(o7 + 32), d7 = vld1q_u8(o7 + 48); o7 += 64;
        vst1q_u8(s + 192, d0); vst1q_u8(s + 208, d1); vst1q_u8(s + 224, d2); vst1q_u8(s + 240, d3);
        vst1q_u8(s + 448, d4); vst1q_u8(s + 464, d5); vst1q_u8(s + 480, d6); vst1q_u8(s + 496, d7);
    }
}

// Switch 2 (NVN2) full GOB row (8 rows x full_gx * 64B): block-linear -> linear
// kox2 = {0, 64, 256, 320}, koy2 = {0, 16, 32, 48, 128, 144, 160, 176}:
// 4 consecutive rows x 16B form a single 64B cache line in the GOB.
static __attribute__((noinline)) void neon_sw2_full_to_lin(const uint8_t * restrict g, uint8_t * restrict o0, size_t pitch, uint32_t full_gx, size_t step) {
    uint8_t *o1 = o0 + pitch, *o2 = o1 + pitch, *o3 = o2 + pitch;
    uint8_t *o4 = o3 + pitch, *o5 = o4 + pitch, *o6 = o5 + pitch, *o7 = o6 + pitch;
    const uint8_t *s = g;
    enum { PF = 3 };
    for (uint32_t gx = 0; gx < full_gx; gx++, s += step) {
        if (gx + PF < full_gx) PREFETCH_GOB(s + (size_t)PF * step, 0);
        // Rows 0..3: 4 contiguous 64B lines (s+0, s+64, s+256, s+320; 16 live NEON regs -> zero spills)
        uint8x16_t r0a = vld1q_u8(s + 0),   r1a = vld1q_u8(s + 16),  r2a = vld1q_u8(s + 32),  r3a = vld1q_u8(s + 48);
        uint8x16_t r0b = vld1q_u8(s + 64),  r1b = vld1q_u8(s + 80),  r2b = vld1q_u8(s + 96),  r3b = vld1q_u8(s + 112);
        uint8x16_t r0c = vld1q_u8(s + 256), r1c = vld1q_u8(s + 272), r2c = vld1q_u8(s + 288), r3c = vld1q_u8(s + 304);
        uint8x16_t r0d = vld1q_u8(s + 320), r1d = vld1q_u8(s + 336), r2d = vld1q_u8(s + 352), r3d = vld1q_u8(s + 368);
        vst1q_u8(o0 + 0, r0a); vst1q_u8(o0 + 16, r0b); vst1q_u8(o0 + 32, r0c); vst1q_u8(o0 + 48, r0d); o0 += 64;
        vst1q_u8(o1 + 0, r1a); vst1q_u8(o1 + 16, r1b); vst1q_u8(o1 + 32, r1c); vst1q_u8(o1 + 48, r1d); o1 += 64;
        vst1q_u8(o2 + 0, r2a); vst1q_u8(o2 + 16, r2b); vst1q_u8(o2 + 32, r2c); vst1q_u8(o2 + 48, r2d); o2 += 64;
        vst1q_u8(o3 + 0, r3a); vst1q_u8(o3 + 16, r3b); vst1q_u8(o3 + 32, r3c); vst1q_u8(o3 + 48, r3d); o3 += 64;
        // Rows 4..7: 4 contiguous 64B lines (s+128, s+192, s+384, s+448)
        uint8x16_t r4a = vld1q_u8(s + 128), r5a = vld1q_u8(s + 144), r6a = vld1q_u8(s + 160), r7a = vld1q_u8(s + 176);
        uint8x16_t r4b = vld1q_u8(s + 192), r5b = vld1q_u8(s + 208), r6b = vld1q_u8(s + 224), r7b = vld1q_u8(s + 240);
        uint8x16_t r4c = vld1q_u8(s + 384), r5c = vld1q_u8(s + 400), r6c = vld1q_u8(s + 416), r7c = vld1q_u8(s + 432);
        uint8x16_t r4d = vld1q_u8(s + 448), r5d = vld1q_u8(s + 464), r6d = vld1q_u8(s + 480), r7d = vld1q_u8(s + 496);
        vst1q_u8(o4 + 0, r4a); vst1q_u8(o4 + 16, r4b); vst1q_u8(o4 + 32, r4c); vst1q_u8(o4 + 48, r4d); o4 += 64;
        vst1q_u8(o5 + 0, r5a); vst1q_u8(o5 + 16, r5b); vst1q_u8(o5 + 32, r5c); vst1q_u8(o5 + 48, r5d); o5 += 64;
        vst1q_u8(o6 + 0, r6a); vst1q_u8(o6 + 16, r6b); vst1q_u8(o6 + 32, r6c); vst1q_u8(o6 + 48, r6d); o6 += 64;
        vst1q_u8(o7 + 0, r7a); vst1q_u8(o7 + 16, r7b); vst1q_u8(o7 + 32, r7c); vst1q_u8(o7 + 48, r7d); o7 += 64;
    }
}

// Switch 2 (NVN2) full GOB row (8 rows x full_gx * 64B): linear -> block-linear
static __attribute__((noinline)) void neon_sw2_full_to_bl(uint8_t * restrict g, const uint8_t * restrict o0, size_t pitch, uint32_t full_gx, size_t step) {
    const uint8_t *o1 = o0 + pitch, *o2 = o1 + pitch, *o3 = o2 + pitch;
    const uint8_t *o4 = o3 + pitch, *o5 = o4 + pitch, *o6 = o5 + pitch, *o7 = o6 + pitch;
    uint8_t *s = g;
    enum { PF = 3 };
    for (uint32_t gx = 0; gx < full_gx; gx++, s += step) {
        if (gx + PF < full_gx) PREFETCH_GOB(s + (size_t)PF * step, 1);
        // Rows 0..3 -> 4 contiguous 64B stores (16 live NEON regs -> zero spills even at -O1)
        uint8x16_t r0a = vld1q_u8(o0 + 0), r0b = vld1q_u8(o0 + 16), r0c = vld1q_u8(o0 + 32), r0d = vld1q_u8(o0 + 48); o0 += 64;
        uint8x16_t r1a = vld1q_u8(o1 + 0), r1b = vld1q_u8(o1 + 16), r1c = vld1q_u8(o1 + 32), r1d = vld1q_u8(o1 + 48); o1 += 64;
        uint8x16_t r2a = vld1q_u8(o2 + 0), r2b = vld1q_u8(o2 + 16), r2c = vld1q_u8(o2 + 32), r2d = vld1q_u8(o2 + 48); o2 += 64;
        uint8x16_t r3a = vld1q_u8(o3 + 0), r3b = vld1q_u8(o3 + 16), r3c = vld1q_u8(o3 + 32), r3d = vld1q_u8(o3 + 48); o3 += 64;
        vst1q_u8(s + 0,   r0a); vst1q_u8(s + 16,  r1a); vst1q_u8(s + 32,  r2a); vst1q_u8(s + 48,  r3a);
        vst1q_u8(s + 64,  r0b); vst1q_u8(s + 80,  r1b); vst1q_u8(s + 96,  r2b); vst1q_u8(s + 112, r3b);
        vst1q_u8(s + 256, r0c); vst1q_u8(s + 272, r1c); vst1q_u8(s + 288, r2c); vst1q_u8(s + 304, r3c);
        vst1q_u8(s + 320, r0d); vst1q_u8(s + 336, r1d); vst1q_u8(s + 352, r2d); vst1q_u8(s + 368, r3d);
        // Rows 4..7 -> 4 contiguous 64B stores
        uint8x16_t r4a = vld1q_u8(o4 + 0), r4b = vld1q_u8(o4 + 16), r4c = vld1q_u8(o4 + 32), r4d = vld1q_u8(o4 + 48); o4 += 64;
        uint8x16_t r5a = vld1q_u8(o5 + 0), r5b = vld1q_u8(o5 + 16), r5c = vld1q_u8(o5 + 32), r5d = vld1q_u8(o5 + 48); o5 += 64;
        uint8x16_t r6a = vld1q_u8(o6 + 0), r6b = vld1q_u8(o6 + 16), r6c = vld1q_u8(o6 + 32), r6d = vld1q_u8(o6 + 48); o6 += 64;
        uint8x16_t r7a = vld1q_u8(o7 + 0), r7b = vld1q_u8(o7 + 16), r7c = vld1q_u8(o7 + 32), r7d = vld1q_u8(o7 + 48); o7 += 64;
        vst1q_u8(s + 128, r4a); vst1q_u8(s + 144, r5a); vst1q_u8(s + 160, r6a); vst1q_u8(s + 176, r7a);
        vst1q_u8(s + 192, r4b); vst1q_u8(s + 208, r5b); vst1q_u8(s + 224, r6b); vst1q_u8(s + 240, r7b);
        vst1q_u8(s + 384, r4c); vst1q_u8(s + 400, r5c); vst1q_u8(s + 416, r6c); vst1q_u8(s + 432, r7c);
        vst1q_u8(s + 448, r4d); vst1q_u8(s + 464, r5d); vst1q_u8(s + 480, r6d); vst1q_u8(s + 496, r7d);
    }
}

// Specialized fast tail copy for 16-Bpp (BC3/BC5/BC7/ASTC/RGBA32F), 8-Bpp (BC1/BC4/RGBA16F), and 4-Bpp (RGBA8/R32)
// Handles partial final GOB column (left in 1..63) and small mip levels without scalar byte loops.
static inline __attribute__((always_inline)) void neon_copy_tail_row(uint8_t * restrict lin_row, uint8_t * restrict gob_row,
                                                                     const uint16_t *kox, uint32_t left, uint32_t bpb, int to_linear) {
    uint32_t full16 = left >> 4, rem = left & 15;
    if (to_linear) {
        if (full16 >= 1) vst1q_u8(lin_row + 0,  vld1q_u8(gob_row + kox[0]));
        if (full16 >= 2) vst1q_u8(lin_row + 16, vld1q_u8(gob_row + kox[1]));
        if (full16 >= 3) vst1q_u8(lin_row + 32, vld1q_u8(gob_row + kox[2]));
        if (rem) {
            uint8_t *o = lin_row + (full16 << 4);
            const uint8_t *s = gob_row + kox[full16];
            if (bpb == 16) { /* unreachable: multiple of 16 */ }
            else if (bpb == 8) { vst1_u8(o, vld1_u8(s)); }
            else if (bpb == 4) {
                if (rem == 12) { vst1_u8(o, vld1_u8(s)); uint32_t v; memcpy(&v, s + 8, 4); memcpy(o + 8, &v, 4); }
                else if (rem == 8) vst1_u8(o, vld1_u8(s));
                else { uint32_t v; memcpy(&v, s, 4); memcpy(o, &v, 4); }
            } else {
                memcpy(o, s, rem);
            }
        }
    } else {
        if (full16 >= 1) vst1q_u8(gob_row + kox[0], vld1q_u8(lin_row + 0));
        if (full16 >= 2) vst1q_u8(gob_row + kox[1], vld1q_u8(lin_row + 16));
        if (full16 >= 3) vst1q_u8(gob_row + kox[2], vld1q_u8(lin_row + 32));
        if (rem) {
            const uint8_t *o = lin_row + (full16 << 4);
            uint8_t *s = gob_row + kox[full16];
            if (bpb == 16) { /* unreachable */ }
            else if (bpb == 8) { vst1_u8(s, vld1_u8(o)); }
            else if (bpb == 4) {
                if (rem == 12) { vst1_u8(s, vld1_u8(o)); uint32_t v; memcpy(&v, o + 8, 4); memcpy(s + 8, &v, 4); }
                else if (rem == 8) vst1_u8(s, vld1_u8(o));
                else { uint32_t v; memcpy(&v, o, 4); memcpy(s, &v, 4); }
            } else {
                memcpy(s, o, rem);
            }
        }
    }
}
#endif

// box: slices [z0, z1) and block rows [y0, y1) only, packed in lin (the box's first row of its first slice at lin); else every slice, each row at its place in the level
static int move(const nvn_texdesc *d, unsigned level, unsigned layer, uint8_t *bl, uint8_t *lin, size_t pitch, int to_linear, uint32_t y0, uint32_t y1, uint32_t z0, uint32_t z1, int box) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    if (pitch < row_bytes) return -1;
    bl += base; uint32_t lb = nvn_tex_level_gobs(d, level) * 64;   // the row as laid out (padded in the tiled levels of a sparse texture or a packaged layout with width alignment)
    if (lb < row_bytes) lb = row_bytes;
    // Hoist nvn_bl_offset's slice and row terms out of the segment loop. The block height and depth are powers of two,
    // so their division / remainder become shifts and masks. At x = 16*j the block column is j >> 2, and the segment
    // has one of four positions inside the GOB (x%64 = 0/16/32/48 -> 0/32/256/288); the y part depends only on y%8.
    static const uint16_t kox1[4] = {0, 32, 256, 288};                        // x%16 is always 0 here: segments start at multiples of 16
    static const uint16_t koy1[8] = {0, 16, 64, 80, 128, 144, 192, 208};      // (y%8/2)*64 + (y%2)*16
    static const uint16_t kox2[4] = {0, 64, 256, 320};                        // the Switch 2's order (gob_off): x%32/16 at 64
    static const uint16_t koy2[8] = {0, 16, 32, 48, 128, 144, 160, 176};      // (y%8/4)*128 + (y%4/2)*32 + (y%2)*16
    const int sw2 = nvn_gob_switch2 != 0;
    const uint16_t *kox = sw2 ? kox2 : kox1, *koy = sw2 ? koy2 : koy1;
    uint32_t bh = 1u << th, bd = 1u << td;
    uint64_t block = 512ull * bh * bd, gobs_x = (uint64_t)(lb + 63) >> 6, blocks_y = ((uint64_t)rows + 8 * bh - 1) >> (3 + th);
    uint32_t ye = y1 < rows ? y1 : rows, brows = ye > y0 ? ye - y0 : 0;
    // One GOB row (8 block rows) at a time, its GOB columns in order: each GOB's 512 bytes are read through and its rows' 64-byte runs written straight along up to 8 rows.
    // The row-by-row walk took each 16-byte piece from another GOB a block apart (8 KiB for a 2048-wide BC7 level); on the Thor this order runs 1.3-4.4 times as fast with
    // the same bytes (dsbench, 2026-12-07). A row's last GOB column may be partial: its 16-byte pieces up to the row's end, the last one cut (an R8 or RGB row's tail)
    uint32_t full_gx = row_bytes >> 6, left = row_bytes & 63;
    for (uint32_t z = z0; z < slices && z < z1; z++) {
        uint64_t zb = (uint64_t)(z >> td) * gobs_x * blocks_y * block + (uint64_t)(z & (bd - 1)) * bh * 512;
        uint8_t *zl = box ? lin + (size_t)(z - z0) * brows * pitch : lin + (size_t)z * rows * pitch;   // row r of this slice: zl + (r - yo) * pitch
        uint32_t yo = box ? y0 : 0;
        for (uint32_t y = y0; y < ye;) {
            uint32_t g8 = y & ~7u, ya = y - g8, yb = ye - g8 < 8 ? ye - g8 : 8;   // rows [g8 + ya, g8 + yb) of the GOB row starting at g8
            uint8_t *g = bl + zb + (uint64_t)(g8 >> (3 + th)) * gobs_x * block + (uint64_t)((g8 & (8 * bh - 1)) >> 3) * 512;
#ifdef __aarch64__
            if (full_gx) {
                if (ya == 0 && yb == 8) {
                    uint8_t *o0 = zl + (size_t)(g8 - yo) * pitch;
                    if (to_linear) {
                        if (sw2) neon_sw2_full_to_lin(g, o0, pitch, full_gx, (size_t)block);
                        else     neon_x1_full_to_lin(g, o0, pitch, full_gx, (size_t)block);
                    } else {
                        if (sw2) neon_sw2_full_to_bl(g, o0, pitch, full_gx, (size_t)block);
                        else     neon_x1_full_to_bl(g, o0, pitch, full_gx, (size_t)block);
                    }
                } else {
                    const uint16_t ox0 = kox[0], ox1 = kox[1], ox2 = kox[2], ox3 = kox[3];
                    for (uint32_t gx = 0; gx < full_gx; gx++) {
                        uint8_t *gb = g + (size_t)gx * block;
                        uint8_t *orow = zl + (size_t)(g8 + ya - yo) * pitch + ((size_t)gx << 6);
                        if (to_linear) {
                            for (uint32_t k = ya; k < yb; k++, orow += pitch) {
                                const uint8_t *s = gb + koy[k];
                                uint8x16_t v0 = vld1q_u8(s + ox0), v1 = vld1q_u8(s + ox1);
                                uint8x16_t v2 = vld1q_u8(s + ox2), v3 = vld1q_u8(s + ox3);
                                vst1q_u8(orow + 0, v0); vst1q_u8(orow + 16, v1);
                                vst1q_u8(orow + 32, v2); vst1q_u8(orow + 48, v3);
                            }
                        } else {
                            for (uint32_t k = ya; k < yb; k++, orow += pitch) {
                                uint8_t *s = gb + koy[k];
                                uint8x16_t v0 = vld1q_u8(orow + 0), v1 = vld1q_u8(orow + 16);
                                uint8x16_t v2 = vld1q_u8(orow + 32), v3 = vld1q_u8(orow + 48);
                                vst1q_u8(s + ox0, v0); vst1q_u8(s + ox1, v1);
                                vst1q_u8(s + ox2, v2); vst1q_u8(s + ox3, v3);
                            }
                        }
                    }
                }
            }
            if (left) {
                uint8_t *gt = g + (size_t)full_gx * block;
                uint8_t *orow = zl + (size_t)(g8 + ya - yo) * pitch + ((size_t)full_gx << 6);
                for (uint32_t k = ya; k < yb; k++, orow += pitch)
                    neon_copy_tail_row(orow, gt + koy[k], kox, left, bpb, to_linear);
            }
#else
            for (uint32_t gx = 0; gx < full_gx; gx++)
                for (uint32_t k = ya; k < yb; k++) {
                    uint8_t *o = zl + (size_t)(g8 + k - yo) * pitch + ((size_t)gx << 6), *s = g + (size_t)gx * block + koy[k];   // (g8 + k >= y0: rows of the GOB row before the box are not touched)
                    if (to_linear) { memcpy(o, s + kox[0], 16); memcpy(o + 16, s + kox[1], 16); memcpy(o + 32, s + kox[2], 16); memcpy(o + 48, s + kox[3], 16); }
                    else { memcpy(s + kox[0], o, 16); memcpy(s + kox[1], o + 16, 16); memcpy(s + kox[2], o + 32, 16); memcpy(s + kox[3], o + 48, 16); }
                }
            if (left)
                for (uint32_t k = ya; k < yb; k++)
                    for (uint32_t q = 0; q * 16 < left; q++) {
                        uint8_t *o = zl + (size_t)(g8 + k - yo) * pitch + ((size_t)full_gx << 6) + q * 16, *s = g + (size_t)full_gx * block + koy[k] + kox[q];
                        size_t n = left - q * 16 < 16 ? left - q * 16 : 16;
                        if (to_linear) memcpy(o, s, n); else memcpy(s, o, n);
                    }
#endif
            y = g8 + yb;
        }
    }
    return 0;
}

int nvn_deswizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, void *dst, size_t dst_pitch) {
    return move(d, level, layer, (uint8_t *)src, (uint8_t *)dst, dst_pitch, 1, 0, UINT32_MAX, 0, UINT32_MAX, 0);
}
int nvn_deswizzle_rows(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, void *dst, size_t dst_pitch, uint32_t y0, uint32_t y1) {
    return move(d, level, layer, (uint8_t *)src, (uint8_t *)dst, dst_pitch, 1, y0, y1, 0, UINT32_MAX, 0);
}
int nvn_deswizzle_box(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, void *dst, size_t dst_pitch, uint32_t y0, uint32_t y1, uint32_t z0, uint32_t z1) {
    return move(d, level, layer, (uint8_t *)src, (uint8_t *)dst, dst_pitch, 1, y0, y1, z0, z1, 1);
}
int nvn_deswizzle_block_rows(const nvn_texdesc *d, unsigned level) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    return nvn_deswizzle_geom(d, level, 0, &row_bytes, &rows, &slices, &base, &th, &td, &bpb) ? -1 : (int)rows;
}
int nvn_deswizzle_bands(const nvn_texdesc *d, unsigned level, uint32_t *band_rows, uint64_t *band_bytes) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (d->target == 2 || nvn_deswizzle_geom(d, level, 0, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    uint32_t lb = nvn_tex_level_gobs(d, level) * 64; if (lb < row_bytes) lb = row_bytes;   // as move() lays rows out
    *band_rows = 8u << th; *band_bytes = (uint64_t)((lb + 63) / 64) * (512ull << th);
    return 0;
}
int nvn_deswizzle_bands3d(const nvn_texdesc *d, unsigned level, uint32_t *band_rows, uint32_t *band_slices, uint64_t *band_bytes) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (d->target != 2 || nvn_deswizzle_geom(d, level, 0, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    uint32_t lb = nvn_tex_level_gobs(d, level) * 64; if (lb < row_bytes) lb = row_bytes;   // as move() lays rows out
    *band_rows = 8u << th; *band_slices = 1u << td; *band_bytes = (uint64_t)((lb + 63) / 64) * (512ull << th << td);
    return 0;
}
int nvn_swizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, size_t src_pitch, void *dst) {
    return move(d, level, layer, (uint8_t *)dst, (uint8_t *)src, src_pitch, 0, 0, UINT32_MAX, 0, UINT32_MAX, 0);
}
