// Schedule verified recipes; persisted recipes themselves stay in first-seen order.
#ifndef VKA_PWPRIORITY_H
#define VKA_PWPRIORITY_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t hash; uint32_t peak_ms, sessions; } pw_cost;
typedef struct { pw_cost cost; unsigned used, built; size_t starter_offset; } pw_entry;   // built: made on this device before (a cost entry loaded with the pipeline cache read back, or made this run); the prewarm pick reads it

static inline uint64_t vka_pw_min_sessions(uint32_t max_sessions, int pct) {
    uint64_t sessions = pct > 0 ? (uint64_t)max_sessions * pct / 100 : 0;
    return sessions ? sessions : 1;
}

// cost NULL: never made on this device (a fresh install's seed and starter keys, another driver's list), so its first use would be a full compile, not a
// pipeline cache hit: it is made ahead once, and from then on its cost entry (sessions 0 until gameplay asks for it) decides
static inline int vka_pw_saver_keep(int saver, const pw_cost *cost, uint64_t min_sessions, uint32_t min_ms, int heavy, int required) {
    // (the cost rule only for recipes gameplay asked for: a never-requested one's peak is its first, cold build; its next is a cache hit)
    return !saver || required || heavy || !cost || cost->sessions >= min_sessions || (cost->sessions && cost->peak_ms >= min_ms);
}

static inline int vka_pw_measure(pw_entry *entry, uint64_t cost_ns, int requested) {
    uint64_t ms = cost_ns / 1000000ull;
    if (ms > UINT32_MAX) ms = UINT32_MAX;
    int changed = 0;
    if (ms > entry->cost.peak_ms) {
        entry->cost.peak_ms = (uint32_t)ms;
        changed = entry->cost.sessions != 0;
    }
    if (requested && !entry->used) {
        entry->used = 1;
        if (entry->cost.sessions < UINT32_MAX) entry->cost.sessions++;
        changed = 1;
    }
    return changed;
}

typedef struct {
    uint64_t score;
    size_t offset;
    uint32_t index, lane;
} vka_pw_pick;

static inline uint64_t vka_pw_score(uint32_t peak_ms, uint32_t sessions) {
    // Each doubling of the number of gameplay sessions adds one weight.
    uint32_t weight = 0;
    for (; sessions; sessions >>= 1) weight++;
    return ((uint64_t)peak_ms + 1) * weight;
}
static inline int vka_pw_legacy_cmp(const void *a, const void *b) {
    const vka_pw_pick *x = a, *y = b;
    if (x->lane != y->lane) return x->lane < y->lane ? -1 : 1;
    return (x->index > y->index) - (x->index < y->index);
}
static inline int vka_pw_score_cmp(const void *a, const void *b) {
    const vka_pw_pick *x = a, *y = b;
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    return vka_pw_legacy_cmp(a, b);
}
// Keep the highest ranks within the cap. Every fourth pick comes from the legacy
// order so newly imported or unmeasured recipes still get preparation time.
// Partition AFTER selecting: only one worker may compile native mesh pipelines.
static inline int vka_pw_order(vka_pw_pick *items, uint32_t n, uint32_t limit, size_t *order, uint32_t *mesh) {
    vka_pw_pick *rank = malloc((size_t)n * sizeof *rank);
    uint8_t *taken = calloc(n, 1);
    vka_pw_pick *selected = malloc((size_t)limit * sizeof *selected);
    if (!rank || !taken || !selected) { free(rank); free(taken); free(selected); return 0; }
    memcpy(rank, items, (size_t)n * sizeof *rank);
    qsort(items, n, sizeof *items, vka_pw_legacy_cmp);
    qsort(rank, n, sizeof *rank, vka_pw_score_cmp);
    uint32_t legacy = 0, best = 0;
    *mesh = 0;
    for (uint32_t i = 0; i < limit; i++) {
        uint32_t *cursor = i % 4 == 3 ? &legacy : &best;
        vka_pw_pick *list = i % 4 == 3 ? items : rank;
        while (taken[list[*cursor].index]) (*cursor)++;
        vka_pw_pick pick = list[(*cursor)++];
        taken[pick.index] = 1;
        selected[i] = pick;
        if (!pick.lane) (*mesh)++;
    }
    uint32_t m = 0, other = *mesh;
    for (uint32_t i = 0; i < limit; i++) {
        uint32_t pos = selected[i].lane == 0 ? m++ : other++;
        order[pos] = selected[i].offset;
    }
    free(selected); free(taken); free(rank);
    return 1;
}
#endif
