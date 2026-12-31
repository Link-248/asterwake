// DM_VK_LATE_WRITE (diagnostic): buffer bytes that changed between the recording of the draw that reads them and the end of its GPU work.
// A copy of the bytes is kept per range and submission and compared once the fence is reached, before the game is told so: from then on a change is the game's right.
// What the GPU itself wrote is left out (256-byte blocks, for good once written), so what remains was written by the CPU while the GPU could still read it.
// Behind a gate (a submission the GPU holds until the CPU sets an event, vka_dev.c "Gates") the game may still write until the gate opens: just before it does the copy is taken
// again (lw_gate). What the host itself copied behind a closed gate (`host`) is compared there instead: a change means that its copy is too old, a fault of ours.
// It cannot tell whether the GPU read before or after the change. No Vulkan here: prepare/tests/late_write.c runs it alone.
#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { LW_BLOCK = 256, LW_SEEN = 8192, LW_GPU_WORDS = 1 << 21, LW_MAX_BYTES = 64 << 20 };   // the GPU map: 2^27 blocks, 32 GiB of addresses before two share a bit
typedef struct lw_rec { struct lw_rec *next; uint64_t addr, key, frame, fence, ns, gate; uint32_t n; int st, binding, host; uint8_t data[]; } lw_rec;   // gate: the closed gate it was recorded behind (0: none)
typedef int (*lw_read)(uint64_t addr, void *out, size_t n);
typedef void (*lw_hit)(const lw_rec *r, uint32_t off, uint32_t was, uint32_t now, uint32_t words);   // off: the first changed word (bytes); words: how many changed
static _Atomic uint64_t lw_gpu_map[LW_GPU_WORDS];   // apart from LW: beside its start values these 16 MB of zeros would lie in the file of every host library
static struct {
    lw_rec *open;   // this submission's (under mu, with opened; seen and sub: recording thread only)
    uint64_t opened;   // the last gate that opened
    struct { uint64_t addr, sub; uint32_t n; } seen[LW_SEEN]; uint64_t sub;
    pthread_mutex_t mu; lw_rec *head, **tail;
    _Atomic uint64_t held, ranges, bytes, dropped, changed, unread, filled, hosts, early;   // filled: ranges the game wrote before their gate opened; hosts, early: host copies behind a closed gate, those too old when it opened
} LW = {.sub = 1, .mu = PTHREAD_MUTEX_INITIALIZER, .tail = &LW.head};

static inline void lw_gpu(uint64_t addr, uint64_t n) {   // the GPU writes [addr, addr + n)
    if (!n) return;
    for (uint64_t b = addr / LW_BLOCK, e = (addr + n - 1) / LW_BLOCK; b <= e; b++) atomic_fetch_or_explicit(&lw_gpu_map[b / 64 % LW_GPU_WORDS], 1ull << b % 64, memory_order_relaxed);
}
static inline int lw_is_gpu(uint64_t addr) { uint64_t b = addr / LW_BLOCK; return atomic_load_explicit(&lw_gpu_map[b / 64 % LW_GPU_WORDS], memory_order_relaxed) >> b % 64 & 1; }
static inline void lw_note(uint64_t addr, uint64_t size, uint32_t max, uint64_t key, int st, int binding, uint64_t frame, uint64_t ns, uint64_t gate, int host, lw_read rd) {
    uint32_t n = (uint32_t)(size && size < max ? size : max) & ~3u, i = (uint32_t)((addr ^ addr >> 13) / 16 % LW_SEEN);
    if (host && !gate) return;
    if (!addr || !n || (!host && LW.seen[i].addr == addr && LW.seen[i].sub == LW.sub && LW.seen[i].n >= n)) return;   // (its first bytes in this submission are the ones to keep)
    if (!host) { LW.seen[i].addr = addr; LW.seen[i].sub = LW.sub; LW.seen[i].n = n; }
    lw_rec *r = atomic_load(&LW.held) + n > LW_MAX_BYTES ? NULL : malloc(sizeof *r + n);
    if (!r) { atomic_fetch_add(&LW.dropped, 1); return; }
    *r = (lw_rec){NULL, addr, key, frame, 0, ns, gate, n, st, binding, host};   // before the copy: the assignment may also write the padding at its end, where data starts
    pthread_mutex_lock(&LW.mu);   // (a gate opens wholly before or after)
    if (gate <= LW.opened) r->gate = 0;
    int ok = rd(addr, r->data, n);
    if (ok) { r->next = LW.open; LW.open = r; atomic_fetch_add(&LW.held, n); }
    pthread_mutex_unlock(&LW.mu);
    if (!ok) { free(r); atomic_fetch_add(&LW.unread, 1); }
}
static inline void lw_commit(uint64_t fence) {
    pthread_mutex_lock(&LW.mu);
    lw_rec *r = LW.open, *last = r; LW.open = NULL; LW.sub++;
    for (lw_rec *q = r; q; last = q, q = q->next) q->fence = fence;
    if (r) { *LW.tail = r; LW.tail = &last->next; }
    pthread_mutex_unlock(&LW.mu);
}
static inline uint32_t lw_diff(const lw_rec *r, const uint8_t *now, uint32_t *at, uint32_t *was, uint32_t *is) {   // the words that changed, not by the GPU (a host copy: any, as the inline update that made it marks its block)
    uint32_t words = 0; if (!memcmp(now, r->data, r->n)) return 0;
    for (uint32_t o = 0; o < r->n; o += 4) if (memcmp(now + o, r->data + o, 4) && (r->host || !lw_is_gpu(r->addr + o)) && !words++) *at = o;
    if (words) { memcpy(was, r->data + *at, 4); memcpy(is, now + *at, 4); }
    return words;
}
static inline void lw_gate(uint64_t gate, lw_read rd, lw_hit hit) {   // the gate is about to open: nothing it holds has reached the GPU, and what the game writes from now on is late
    pthread_mutex_lock(&LW.mu);
    for (int l = 0; l < 2; l++) for (lw_rec *r = l ? LW.open : LW.head; r; r = r->next) {
        if (!r->gate || r->gate > gate) continue;
        r->gate = 0;
        uint8_t *now = malloc(r->n); uint32_t at = 0, was = 0, is = 0, words;
        if (now && rd(r->addr, now, r->n) && (words = lw_diff(r, now, &at, &was, &is))) {
            if (r->host) { atomic_fetch_add(&LW.early, 1); hit(r, at, was, is, words); }
            else { atomic_fetch_add(&LW.filled, 1); memcpy(r->data, now, r->n); }
        }
        free(now);
    }
    if (gate > LW.opened) LW.opened = gate;
    pthread_mutex_unlock(&LW.mu);
}
static inline void lw_check(uint64_t done, lw_read rd, lw_hit hit) {   // every fence up to done is reached and not published yet
    for (;;) {
        pthread_mutex_lock(&LW.mu); lw_rec *r = LW.head;
        if (r && r->fence <= done) { LW.head = r->next; if (!LW.head) LW.tail = &LW.head; } else r = NULL;
        pthread_mutex_unlock(&LW.mu);
        if (!r) return;
        if (r->host) { atomic_fetch_add(&LW.hosts, 1); atomic_fetch_sub(&LW.held, r->n); free(r); continue; }   // (compared when its gate opened)
        uint8_t *now = malloc(r->n);
        if (!now || !rd(r->addr, now, r->n)) atomic_fetch_add(&LW.unread, 1);
        else { uint32_t at = 0, a = 0, b = 0, words = lw_diff(r, now, &at, &a, &b); if (words) { atomic_fetch_add(&LW.changed, 1); hit(r, at, a, b, words); } }
        atomic_fetch_add(&LW.ranges, 1); atomic_fetch_add(&LW.bytes, r->n); atomic_fetch_sub(&LW.held, r->n);
        free(now); free(r);
    }
}
