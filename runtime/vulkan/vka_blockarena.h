// Large heap blocks out of one memory map, for the GPU driver's compiler (vka_driverheap.c; docs/reference/memory.md "One map for the blocks of the driver's compiler").
// Android's allocator gives every block of 64 KiB and more a map of its own and a guard map beside it. One long compile holds up to 30,000 of them at once, and the process may
// have 65,530 maps. Here they share one reservation: whole units, found by a bitmap, their pages given back when they are freed (but for a few small ones, which are soon asked
// for again). Free of Android and Vulkan, so the Mac tests it
// (runtime/tests/t_android_blockarena.c).
#pragma once
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

enum { VKBA_UNIT = 16 << 10,       // the largest page size Android has; what a block leaves of its last unit is never touched, so it costs no memory with 4 KiB pages
       VKBA_MIN = 32 << 10,        // smaller blocks stay with the system's allocator
       VKBA_KEEP_UNITS = 8, VKBA_KEEP = 64 };   // freed blocks kept with their pages: of up to so many units, so many of each size (36 MiB at most)
#define VKBA_UNITS (1u << 19)      // 8 GiB of addresses
typedef struct {
    pthread_mutex_t mu;
    uint8_t *base;
    uint32_t units, next;          // next: where the last block ended, the next search starts there
    uint64_t used[VKBA_UNITS / 64];
    uint32_t len[VKBA_UNITS];      // by a block's first unit: its units
    uint32_t kept[VKBA_KEEP_UNITS + 1][VKBA_KEEP], nkept[VKBA_KEEP_UNITS + 1];   // (still marked as used)
    uint64_t live, live_units, peak, peak_units, full;
} vkba;

static inline int vkba_init(vkba *a, uint32_t units) {   // units: a multiple of 64
    void *p = mmap(NULL, (size_t)units * VKBA_UNIT, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return 0;
    a->base = p; a->units = units;
    return 1;
}
static inline int vkba_has(const vkba *a, const void *p) { return (uintptr_t)p - (uintptr_t)a->base < (size_t)a->units * VKBA_UNIT; }
static inline size_t vkba_size(const vkba *a, const void *p) { return (size_t)a->len[((uintptr_t)p - (uintptr_t)a->base) / VKBA_UNIT] * VKBA_UNIT; }
// The first of need free units in a row in [from, to), or to
static inline uint32_t vkba_find(const vkba *a, uint32_t need, uint32_t from, uint32_t to) {
    uint32_t run = 0;
    for (uint32_t i = from; i < to;) {
        uint64_t w = a->used[i / 64];
        int whole = i % 64 == 0 && to - i >= 64;
        if (whole && w == ~0ull) { run = 0; i += 64; continue; }
        if (whole && !w) { run += 64; i += 64; }
        else { run = w >> (i % 64) & 1 ? 0 : run + 1; i++; }
        if (run >= need) return i - run;
    }
    return to;
}
static inline void vkba_mark(vkba *a, uint32_t at, uint32_t n) { for (uint32_t i = at; i < at + n; i++) a->used[i / 64] ^= 1ull << (i % 64); }
static inline void vkba_wipe(vkba *a, uint32_t at, uint32_t n) {   // its pages back to the system, zeroed for the next block
    void *p = a->base + (size_t)at * VKBA_UNIT;
#ifdef __linux__
    int kept = madvise(p, (size_t)n * VKBA_UNIT, MADV_DONTNEED);
#else
    int kept = 1;   // (a Mac's gives no zeroed pages)
#endif
    if (kept) memset(p, 0, (size_t)n * VKBA_UNIT);
}
static inline void vkba_flush(vkba *a) {   // mu held
    for (uint32_t n = 1; n <= VKBA_KEEP_UNITS; n++) while (a->nkept[n]) { uint32_t at = a->kept[n][--a->nkept[n]]; vkba_wipe(a, at, n); vkba_mark(a, at, n); }
}
// NULL: too large, or no room; the caller asks the system's allocator then. zero: the block is zeroed, else it may hold an earlier one's bytes
static inline void *vkba_alloc(vkba *a, size_t size, int zero) {
    if (!size || size > (size_t)a->units * VKBA_UNIT) return NULL;
    uint32_t n = (uint32_t)((size + VKBA_UNIT - 1) / VKBA_UNIT), at;
    pthread_mutex_lock(&a->mu);
    int again = n <= VKBA_KEEP_UNITS && a->nkept[n];
    if (again) at = a->kept[n][--a->nkept[n]];
    else {
        at = vkba_find(a, n, a->next, a->units);
        if (at == a->units) at = vkba_find(a, n, 0, a->units);
        if (at == a->units) { vkba_flush(a); at = vkba_find(a, n, 0, a->units); }
        if (at == a->units) { a->full++; pthread_mutex_unlock(&a->mu); return NULL; }
        vkba_mark(a, at, n); a->next = at + n;
    }
    a->len[at] = n;
    a->live_units += n; if (++a->live > a->peak) a->peak = a->live;
    if (a->live_units > a->peak_units) a->peak_units = a->live_units;
    pthread_mutex_unlock(&a->mu);
    void *p = a->base + (size_t)at * VKBA_UNIT;
    return again && zero ? memset(p, 0, size) : p;
}
// 0: not the start of a live block
static inline int vkba_free(vkba *a, void *p) {
    size_t off = (uintptr_t)p - (uintptr_t)a->base; uint32_t at = (uint32_t)(off / VKBA_UNIT);
    pthread_mutex_lock(&a->mu);
    uint32_t n = off % VKBA_UNIT ? 0 : a->len[at];
    int keep = n && n <= VKBA_KEEP_UNITS && a->nkept[n] < VKBA_KEEP;
    if (n) { a->len[at] = 0; a->live--; a->live_units -= n; }
    if (keep) a->kept[n][a->nkept[n]++] = at;
    pthread_mutex_unlock(&a->mu);
    if (!n || keep) return n != 0;
    vkba_wipe(a, at, n);   // (outside the lock: the units are still marked as used)
    pthread_mutex_lock(&a->mu); vkba_mark(a, at, n); pthread_mutex_unlock(&a->mu);
    return 1;
}
// Every word of [at, at + bytes) that holds from[i] becomes to[i]. A library's pointers to a function all lie in its data, whatever relocation made them
static inline unsigned vkba_swap(uintptr_t *at, size_t bytes, void *const *from, void *const *to, int n) {
    unsigned done = 0;
    for (uintptr_t *w = at, *end = at + bytes / sizeof *w; w < end; w++) {
        uintptr_t v = __atomic_load_n(w, __ATOMIC_RELAXED);
        if (v) for (int i = 0; i < n; i++) if (v == (uintptr_t)from[i]) { done += __atomic_compare_exchange_n(w, &v, (uintptr_t)to[i], 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED); break; }   // (live data: never over a newer value)
    }
    return done;
}
