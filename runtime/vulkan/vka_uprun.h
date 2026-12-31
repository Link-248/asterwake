// The layers of a level that an upload copies in one region (vka_tex.c upload_mt, upload_; runtime/vulkan/tests/t_uprun.c). Mesa's common copy code (PanVK) makes an image view of ALL
// of the image's layers for each region and keeps it until the command buffer is reset: a texture of 400 layers copied layer by layer cost a driver buffer of 16 to 28 KB a
// layer and level. Ocarina's loading of Zora River made 33,900 of them (780 MiB) in 8 s and ran into the kernel's limit of memory maps (2026-12-25)
#pragma once
#include <stdint.h>
#define VUR_BYTES ((uint64_t)4 << 20)   // of staging in one piece: a scratch block is 16 MiB, and the upload batch is looked at between regions
// Layers from the next one on whose texels lie one after another in one staging span (at least 1)
static inline uint32_t vur_layers(uint64_t piece, uint32_t left) {
    uint64_t n = piece ? VUR_BYTES / piece : 1;
    return n < 2 || left < 2 ? 1 : n < left ? (uint32_t)n : left;
}
