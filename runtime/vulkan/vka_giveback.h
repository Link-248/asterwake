// Staging for a detached, write-frozen placed segment. Fresh anonymous pages
// already represent zeros. Move the filled mapping so readers never see a blank destination.
#ifndef VKA_GIVEBACK_H
#define VKA_GIVEBACK_H
#include "vka_fileback.h"

static inline size_t vkg_copy(void *dst, const void *src, size_t n) {
    size_t copied = 0;
    for (size_t off = 0; off < n; off += VKFB_PG) {
        const uint64_t *p = (const uint64_t *)((const uint8_t *)src + off);
        size_t i = 0;
        while (i < VKFB_PG / sizeof *p && !p[i]) i++;
        if (i == VKFB_PG / sizeof *p) continue;
        memcpy((uint8_t *)dst + off, p, VKFB_PG);
        copied++;
    }
    return copied;
}

static inline void *vkg_publish(void *stage, size_t n, uintptr_t guest) {
    return vkfb_mremap_to(stage, n, guest);
}
#endif
