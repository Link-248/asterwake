// The descriptor pools' ranges in the host's texture and sampler tables (nvn_pools.c "Descriptor pools"): each pool gets a base, its registrations go to base + ID, so two pools
// that use the same IDs do not meet. Free of locks and of NVN, so runtime/tests/t_nvn_dpool.c can check it; the caller holds its lock.
#ifndef NVN_DPOOL_H
#define NVN_DPOOL_H

#define NVN_NDPOOL 16
typedef struct { const void *pool; int base, cap; } nvn_dpool_ent;   // cap: the entries its range holds (a multiple of 256); pool NULL: a finalized pool's range
typedef struct { nvn_dpool_ent e[NVN_NDPOOL]; int n, next; } nvn_dpool_tab;   // n ranges made, next: where a new one starts (the table's size)

// The pool's base: its own if it has one, else the smallest finalized pool's range that holds it, else a new range at the table's end (with 16 ranges made, in place of
// the smallest finalized one: a game whose pools grow from level to level). A live pool initialized again with more entries than its range holds moves to another. -1: 16 ranges are taken by live pools
// (the caller numbers it from 0, sharing the first pool's IDs). A pool that takes a finalized range finds the old pool's registrations there until it registers its own,
// as an NVN pool's new descriptors are whatever its memory held
static inline int nvn_dpool_add(nvn_dpool_tab *t, const void *pool, int n) {
    int need = (n + 255) & ~255, fit = -1, small = -1;
    for (int i = 0; i < t->n; i++) if (t->e[i].pool == pool) { if (t->e[i].cap >= need) return t->e[i].base; t->e[i].pool = 0; }
    for (int i = 0; i < t->n; i++) if (!t->e[i].pool && t->e[i].cap >= need && (fit < 0 || t->e[i].cap < t->e[fit].cap)) fit = i;
    if (fit >= 0) { t->e[fit].pool = pool; return t->e[fit].base; }
    if (t->n < NVN_NDPOOL) small = t->n++;
    else for (int i = 0; i < t->n; i++) if (!t->e[i].pool && (small < 0 || t->e[i].cap < t->e[small].cap)) small = i;
    if (small < 0) return -1;
    t->e[small] = (nvn_dpool_ent){pool, t->next, need}; t->next += need;
    return t->e[small].base;
}
static inline int nvn_dpool_find(const nvn_dpool_tab *t, const void *pool) {   // its base; 0 when it has none
    for (int i = 0; i < t->n; i++) if (t->e[i].pool == pool) return t->e[i].base;
    return 0;
}
// nvnTexturePoolFinalize / nvnSamplerPoolFinalize: the pool's range is free for a later pool (kept at its place: the table does not shrink)
static inline void nvn_dpool_release(nvn_dpool_tab *t, const void *pool) { for (int i = 0; i < t->n; i++) if (t->e[i].pool == pool) { t->e[i].pool = 0; return; } }
#endif
