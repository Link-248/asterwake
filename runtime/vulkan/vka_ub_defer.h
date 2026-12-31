// Pending inline writes, in command order. Buffers are retained between passes.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { UB_MAX = 256 };
typedef struct {
    uint64_t dst, n, cap;
    uint8_t *data;
} ub_entry;
typedef struct {
    int n;
    uint64_t lo, hi;
    ub_entry e[UB_MAX];
    uint64_t epoch[UB_MAX];
} ub_queue;

static inline uint64_t ub_range_end(uint64_t addr, uint64_t size) {
    return size > UINT64_MAX - addr ? UINT64_MAX : addr + size;
}

// A join may extend either end of the newest touching write. Later disjoint
// entries can stay in place. Intervening GPU writes end the comparison epoch.
static inline int ub_enqueue(ub_queue *q, uint64_t dst, uint64_t n, const void *data,
                             int join, uint64_t epoch, int *changed) {
    *changed = 0;
    if (!n) return join;
    if (dst > UINT64_MAX - n) return 0;
    uint64_t end = dst + n;
    int slot = q->n;
    for (int i = q->n - 1; i >= 0; i--) {
        const ub_entry *e = &q->e[i];
        uint64_t hi = e->dst + e->n;
        if (join) {
            if (dst > hi || e->dst > end) continue;
            if (epoch != q->epoch[i]) break;
            if (e->dst <= dst && end <= hi && !memcmp(e->data + (dst - e->dst), data, (size_t)n)) return 1;
            slot = i;
            break;
        }
        if ((e->dst <= dst && end <= hi) || (i == q->n - 1 && hi == dst)) { slot = i; break; }
        if (e->dst < end && dst < hi) break;
    }
    if (slot == UB_MAX) return 0;
    ub_entry *e = &q->e[slot];
    int append = slot == q->n;
    uint64_t lo = append || dst < e->dst ? dst : e->dst;
    uint64_t hi = append || end > e->dst + e->n ? end : e->dst + e->n;
    uint64_t size = hi - lo;
    if (size > e->cap) {
        size_t cap = size < 256 ? 256 : size > SIZE_MAX / 2 ? size : size * 2;
        uint8_t *p = realloc(e->data, cap);
        if (!p) return 0;
        e->data = p;
        e->cap = cap;
    }
    if (!append && lo < e->dst) memmove(e->data + (e->dst - lo), e->data, (size_t)e->n);
    memcpy(e->data + (dst - lo), data, (size_t)n);
    e->dst = lo;
    e->n = size;
    if (join) q->epoch[slot] = epoch;
    if (!q->n || lo < q->lo) q->lo = lo;
    if ((!q->n && join) || hi > q->hi) q->hi = hi;
    q->n += append;
    *changed = 1;
    return 1;
}

// Bytes outside the pending writes come from guest memory and can change independently.
static inline int ub_shadow_owned(const ub_queue *q, uint64_t addr, uint64_t size) {
    for (int i = 0; i < q->n; i++) {
        const ub_entry *e = &q->e[i];
        if (addr >= e->dst && size <= e->n && addr - e->dst <= e->n - size) return 1;
    }
    return 0;
}

// The scratch spans live until the pass ends. Only writes to a span can change its bytes.
enum { UB_SHADOW_COUNT = 8 };
typedef struct {
    struct { uint64_t addr, size; } slot[UB_SHADOW_COUNT];
    unsigned live, next;
    uint64_t epoch;
} ub_memo;
static inline void ub_memo_touch(ub_memo *m, uint64_t addr, uint64_t n) {
    for (unsigned bits = m->live; bits; bits &= bits - 1) {
        unsigned i = __builtin_ctz(bits);
        if (addr < ub_range_end(m->slot[i].addr, m->slot[i].size) && m->slot[i].addr < ub_range_end(addr, n))
            m->live &= ~(1u << i);
    }
}
static inline int ub_memo_find(ub_memo *m, uint64_t addr, uint64_t size, uint64_t epoch) {
    if (epoch != m->epoch) { m->live = 0; m->epoch = epoch; }
    for (unsigned bits = m->live; bits; bits &= bits - 1) {
        unsigned i = __builtin_ctz(bits);
        if (m->slot[i].addr == addr && m->slot[i].size == size) return (int)i;
    }
    return -1;
}
static inline unsigned ub_memo_put(ub_memo *m, uint64_t addr, uint64_t size) {
    unsigned i = m->next;
    m->next = (i + 1) % UB_SHADOW_COUNT;
    m->slot[i].addr = addr; m->slot[i].size = size;
    m->live |= 1u << i;
    return i;
}
