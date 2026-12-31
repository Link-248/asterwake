// The raw global memory write log (dmsh_abi.h DMSH_KIND_GMEM_LOG; vka_tex.c vka_tex_gml_take, gml_poll): bit i of 32-bit word i / 32 is set when a store or atomic went through
// table entry i. Plain C with no Vulkan, so the unit test (runtime/tests t_android_shlib) reads logs written as the modules write them.
#pragma once
#include <stdint.h>
#include "gpu/dmsh_abi.h"

enum { VKA_GML_BYTES = DMSH_GMEM_MAP_ENTRIES / 8 };

// entry(arg, i) for each table entry i >= 1 a done log names (entry 0, the empty one, is never a pool)
static inline void vka_gml_walk(const uint32_t *w, void (*entry)(void *, int), void *arg) {
    for (int wd = 0; wd < VKA_GML_BYTES / 4; wd++)
        for (uint32_t bits = w[wd]; bits; bits &= bits - 1) { int k = wd * 32 + __builtin_ctz(bits); if (k > 0) entry(arg, k); }
}
