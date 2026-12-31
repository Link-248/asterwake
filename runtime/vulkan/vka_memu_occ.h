// SPDX-License-Identifier: GPL-3.0-or-later
// The occlusion test of listed task shaders drawn through compute (DM_VK_MESH_OCCLUSION, the profile key mesh_occlusion; vka_drawmesh.c): the depth pyramid's levels
// and the header of the buffer the converted task module reads at VKA_MEMU_OCC_BINDING (its words: vka_memu_abi.h VKA_MEMU_OCC_*). Pure C, no Vulkan: the unit test
// runtime/tests/t_android_memu_occ.c checks it.
//
// Level 0 is ceil(W / 2) x ceil(H / 2) texels of a W x H depth image, each the largest depth of the 2 x 2 texels it covers (a texel past the edge read as the edge's
// own, so every covered texel counts); level l + 1 is ceil(w / 2) x ceil(h / 2) of level l, the same way. The levels stop at the first one of at most 8 x 8, or at 12.
// They lie one after another as floats, level 0 first.
#pragma once
#include <stdint.h>
#include <string.h>
#include "vka_memu_abi.h"

// The levels of a W x H depth image: table[l] = {width, height, word offset from the first level, 0}; returns their count (0 for an empty image), *words the words of all
static inline int vka_occ_levels(uint32_t W, uint32_t H, uint32_t table[VKA_MEMU_OCC_MAX_LEVELS][4], uint32_t *words) {
    uint32_t w = W, h = H, off = 0; int n = 0;
    while (w && h && n < VKA_MEMU_OCC_MAX_LEVELS) {
        w = (w + 1) / 2; h = (h + 1) / 2;
        table[n][0] = w; table[n][1] = h; table[n][2] = off; table[n][3] = 0;
        off += w * h; n++;
        if (w <= 8 && h <= 8) break;
    }
    *words = off;
    return n;
}
// A draw's header (VKA_MEMU_OCC_DATA words from h): present, its depth fixup (flags), the levels, its viewport x, y, width, height and depth range as drawn (vp: 6 floats),
// the depth image's size, and the level table with each offset counted from the header (data: the word, from the header, where level 0 starts). The matrix rows
// (VKA_MEMU_OCC_ROWS) are left zero: the GPU copies them from the draw's own bank
static inline void vka_occ_header(uint32_t *h, uint32_t flags, const float vp[6], uint32_t W, uint32_t H, int n, uint32_t table[VKA_MEMU_OCC_MAX_LEVELS][4], uint32_t data) {
    memset(h, 0, VKA_MEMU_OCC_DATA * 4);
    h[VKA_MEMU_OCC_VALID] = 1; h[VKA_MEMU_OCC_FLAGS] = flags; h[VKA_MEMU_OCC_LEVELS] = (uint32_t)n;
    memcpy(h + VKA_MEMU_OCC_VIEWPORT, vp, 6 * 4);   // (the viewport, then the depth range: words 4-9)
    h[VKA_MEMU_OCC_SIZE] = W; h[VKA_MEMU_OCC_SIZE + 1] = H;
    for (int l = 0; l < n; l++) {
        uint32_t *t = h + VKA_MEMU_OCC_TABLE + 4 * l;
        t[0] = table[l][0]; t[1] = table[l][1]; t[2] = data + table[l][2]; t[3] = 0;
    }
}
