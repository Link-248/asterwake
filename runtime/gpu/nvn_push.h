#pragma once
#include <stdint.h>
#include <string.h>
#include "dmsh_abi.h"

// NVN2 has eight blocks for graphics and eight for compute, as its driver takes them. Graphics block 0 is shared, blocks 1..5 belong to individual stages.
// The translator packs each set into c[24].
enum { NVN_GFX_BLOCKS = 8, NVN_CS_BLOCKS = 8 };
typedef struct {
    uint8_t graphics[NVN_GFX_BLOCKS * DMSH_PUSH_SIZE], compute[NVN_CS_BLOCKS * DMSH_PUSH_SIZE];
} nvn_push;

static inline int nvn_push_range(int cs, uint64_t block, uint64_t off, uint64_t n) {
    return block < (cs ? NVN_CS_BLOCKS : NVN_GFX_BLOCKS) && off <= DMSH_PUSH_SIZE && n <= DMSH_PUSH_SIZE - off;
}
// In an OP_PUSH_CONST payload the high bit of the byte count selects an
// eight-byte source address in place of inline bytes. Read it on every replay.
#define NVN_PUSH_DEFERRED 0x80000000u
static inline int nvn_push_valid(unsigned cs, unsigned offset, unsigned n) {
    return cs <= 1 && nvn_push_range(cs, offset / DMSH_PUSH_SIZE, offset % DMSH_PUSH_SIZE, n);
}
static inline int nvn_push_write(nvn_push *p, unsigned cs, unsigned offset, const void *data, unsigned size) {
    unsigned n = size & ~NVN_PUSH_DEFERRED;
    if (!nvn_push_valid(cs, offset, n) || !data) return 0;
    if (size & NVN_PUSH_DEFERRED) {
        uint64_t src;
        memcpy(&src, data, sizeof src);
        if (!src || !n) return 0;
        data = (const void *)(uintptr_t)src;
    }
    memcpy((cs ? p->compute : p->graphics) + offset, data, n);
    return 1;
}
// A shader may read a block before its first write. Bind the entire zero-initialized range.
static inline unsigned nvn_push_size(int cs) {
    return (cs ? NVN_CS_BLOCKS : NVN_GFX_BLOCKS) * DMSH_PUSH_SIZE;
}
