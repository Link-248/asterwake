// vka_uprun.h: every layer is in exactly one region, a region's staging stays within its bound, and many layers take few regions
#include "vulkan/vka_uprun.h"
#include <assert.h>
#include <stdio.h>
static uint32_t regions(uint64_t piece, uint32_t layers) {
    uint32_t n = 0, ly = 0;
    while (ly < layers) { uint32_t k = vur_layers(piece, layers - ly); assert(k >= 1 && k <= layers - ly && (k == 1 || k * piece <= VUR_BYTES)); ly += k; n++; }
    assert(ly == layers); return n;
}
int main(void) {
    assert(regions(16, 448) == 1 && regions(1, 1) == 1 && regions(0, 3) == 3);
    assert(regions(64 << 10, 448) == 7);            // 256x256 BC7
    assert(regions(4u << 20, 6) == 6 && regions(2u << 20, 6) == 3 && regions((uint64_t)5 << 30, 2) == 2);
    uint32_t n = 0; for (int lv = 0; lv < 9; lv++) { uint64_t b = (256u >> lv) + 3 >> 2; n += regions(b * b * 16, 448); }
    assert(n <= 17);                                 // the whole texture: 4,032 one layer at a time
    puts("layers in one region passed"); return 0;
}
