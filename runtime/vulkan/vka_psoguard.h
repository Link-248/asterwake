#pragma once
#include "vka_pwbusy.h"

static inline int vkpg_low_memory(uint64_t available_mb, int floor_mb) {
    return floor_mb > 0 && available_mb && available_mb < (uint64_t)floor_mb;
}

// Several workers may compile variants of the same shader. Keep its on-disk
// marker until the last worker returns. Both calls run under the file lock.
static inline int vkpg_busy_begin(vkpb_set *busy, unsigned *owners, uint64_t key) {
    for (int i = 0; i < busy->n; i++) if (busy->k[i] == key) { owners[i]++; return 0; }
    if (!vkpb_add(busy, key)) return 0;
    owners[busy->n - 1] = 1;
    return 1;
}
// The driver crashed on key's compile (0: none of these): the others only happened to run beside it, and the next start makes them as usual
static inline void vkpg_busy_only(vkpb_set *busy, unsigned *owners, uint64_t key) {
    int had = vkpb_has(busy, key);
    busy->n = 0;
    if (had && vkpb_add(busy, key)) owners[0] = 1;
}
static inline int vkpg_busy_end(vkpb_set *busy, unsigned *owners, uint64_t key) {
    for (int i = 0; i < busy->n; i++) if (busy->k[i] == key) {
        if (--owners[i]) return 0;
        memmove(owners + i, owners + i + 1, (busy->n - i - 1) * sizeof *owners);
        return vkpb_del(busy, key);
    }
    return 0;
}
