// Staging for a detached, write-frozen placed segment. Fresh anonymous pages
// already represent zeros. Move the filled mapping so readers never see a blank destination.
#ifndef VKA_GIVEBACK_H
#define VKA_GIVEBACK_H
#include "vka_fileback.h"

// A synchronous restore cannot move the temporary mapping. Remember which
// pages it filled so the second copy also leaves anonymous zero pages alone.
static inline size_t vkg_stage(void *dst, const void *src, size_t start, size_t end, uint64_t *bits) {
    size_t copied = 0;
    for (size_t off = start; off < end; off += VKFB_PG) {
        const uint64_t *p = (const uint64_t *)((const uint8_t *)src + off);
        size_t i = 0;
        while (i < VKFB_PG / sizeof *p && !p[i]) i++;
        if (i == VKFB_PG / sizeof *p) continue;
        memcpy((uint8_t *)dst + off, p, VKFB_PG);
        if (bits) {
            size_t page = off / VKFB_PG;
            bits[page / 64] |= UINT64_C(1) << (page & 63);
        }
        copied++;
    }
    return copied;
}

static inline size_t vkg_copy(void *dst, const void *src, size_t n) {
    return vkg_stage(dst, src, 0, n, NULL);
}

// Copy contiguous runs in each word. A dense segment uses one memcpy in the caller.
static inline void vkg_restore(uint8_t *dst, const uint8_t *src, size_t n, const uint64_t *bits, size_t words) {
    for (size_t w = 0; w < words; w++) {
        for (uint64_t b = bits[w]; b;) {
            unsigned first = __builtin_ctzll(b);
            uint64_t zeros = ~b & (UINT64_MAX << first);
            unsigned last = zeros ? __builtin_ctzll(zeros) - 1 : 63;
            size_t lo = (w * 64 + first) * VKFB_PG, hi = (w * 64 + last + 1) * VKFB_PG;
            memcpy(dst + lo, src + lo, (hi < n ? hi : n) - lo);
            b &= ~vkfb_mask(first, last);
        }
    }
}

static inline void *vkg_publish(void *stage, size_t n, uintptr_t guest) {
    return vkfb_mremap_to(stage, n, guest);
}
#endif
