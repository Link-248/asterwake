// Live shader modules by handle, for the graphics pipeline library keys (vka_pso.c). The caller holds the map's lock.
#ifndef VKA_MODMAP_H
#define VKA_MODMAP_H
#include <stdlib.h>
#include "vka_pwlist.h"

typedef struct { uint64_t handle, id; size_t refs; } vka_modent;
typedef struct { vka_modent *e; size_t cap, n; } vka_modmap;

static inline uint64_t vka_mod_id(const void *code, size_t bytes) {
    uint64_t h = vka_pw_fnv(code, bytes, VKA_PW_FNV0) ^ (uint64_t)bytes * 0x9E3779B97F4A7C15ull;   // (the length too: a little more margin against a collision)
    return h ? h : 1;   // 0: no module
}
static inline size_t vka_modmap_slot(const vka_modmap *m, uint64_t handle) {
    size_t mask = m->cap - 1;
    size_t i = (size_t)((handle * 0x9E3779B97F4A7C15ull) >> 24) & mask;
    while (m->e[i].handle && m->e[i].handle != handle) i = (i + 1) & mask;
    return i;
}
static inline uint64_t vka_modmap_get(const vka_modmap *m, uint64_t handle) {
    return m->cap ? m->e[vka_modmap_slot(m, handle)].id : 0;
}
static inline int vka_modmap_add(vka_modmap *m, uint64_t handle, uint64_t id) {
    size_t i = m->cap ? vka_modmap_slot(m, handle) : 0;
    // A driver can return the same live handle more than once. It denotes the same shader until the last destroy. The same handle with other words means a destroy
    // bypassed the hook: the new words win (2, the caller reports it), so no part is linked from the old shader
    if (m->cap && m->e[i].handle) { if (m->e[i].id == id) { m->e[i].refs++; return 1; } m->e[i].id = id; m->e[i].refs = 1; return 2; }
    if (m->n == m->cap / 2) {
        vka_modmap next = {.cap = m->cap ? m->cap * 2 : 256, .n = m->n};
        next.e = calloc(next.cap, sizeof *next.e);
        if (!next.e) return 0;
        for (size_t j = 0; j < m->cap; j++) if (m->e[j].handle) next.e[vka_modmap_slot(&next, m->e[j].handle)] = m->e[j];
        free(m->e); *m = next;
        i = vka_modmap_slot(m, handle);
    }
    m->e[i] = (vka_modent){handle, id, 1}; m->n++;
    return 1;
}
static inline void vka_modmap_del(vka_modmap *m, uint64_t handle) {
    if (!m->cap || !handle) return;
    size_t i = vka_modmap_slot(m, handle), mask = m->cap - 1;
    if (!m->e[i].handle || --m->e[i].refs) return;
    m->e[i] = (vka_modent){0}; m->n--;
    // Reinsert the rest of the probe chain so lookups still reach entries past the hole.
    for (i = (i + 1) & mask; m->e[i].handle; i = (i + 1) & mask) {
        vka_modent e = m->e[i]; m->e[i] = (vka_modent){0};
        m->e[vka_modmap_slot(m, e.handle)] = e;
    }
}
#endif
