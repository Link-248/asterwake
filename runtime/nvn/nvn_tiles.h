#pragma once
#include "gpu/nvn.h"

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

static inline dirty_tile_t dirty_tile_defaults(void) {
    return (dirty_tile_t){ .color2 = 1, .input2 = 16, .input3 = 16 };
}
