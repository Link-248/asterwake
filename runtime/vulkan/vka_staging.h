// CPU staging blocks a game reuses before the replay reads them. NVN reads a buffer -> texture copy's source when the GPU runs it, which on the console is right after the
// submit; the replay gets there later, so a game that hands the block to its next upload at once has the copy read the next upload's bytes. What the console's GPU would have
// read is what the block held at the submit. So each such copy's source is sampled at the submit (vka_stg_stamp) and again when the replay reaches it: a source the CPU
// changed in between shows that this game reuses its blocks early, and from then on each submit keeps the bytes of its uploads (VKS_CAP bounds them), which the replay uploads.
// Those first two stay wrong until the game loads them again (Mario Kart World: two pictures of its menus in every session), so mode 2 keeps the bytes from the first submit.
// A source the GPU writes changes too, and there the replay must read the memory: every 64 KiB block the GPU was given to write is remembered (vka_stg_gpu), and a source over
// one is never kept nor counted. Pure C; tested by runtime/tests/t_android_staging.c
#ifndef VKA_STAGING_H
#define VKA_STAGING_H
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

enum { VKS_SAMPLES = 16, VKS_LEARN = 2 };
#define VKS_CAP (128u << 20)        // live bytes kept, all submissions
#define VKS_ONE_MAX (64u << 20)     // one copy

typedef struct { const void *rec; uint64_t src, n, stamp; int64_t row, img; uint8_t *data; } vka_stg;   // rec: the copy's record; data: the kept bytes, or NULL

static uint64_t vka_stg_stamp(const uint8_t *p, uint64_t n) {   // n > 0. ponytail: 16 samples; a reuse that leaves all of them as they were is missed
    uint64_t h = n * 0x9e3779b97f4a7c15ull;
    if (n < 8) { for (uint64_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull; return h; }
    for (int i = 0; i < VKS_SAMPLES; i++) {
        uint64_t v; memcpy(&v, p + (n - 8) * (uint64_t)i / (VKS_SAMPLES - 1), 8);
        h = (h ^ v) * 0xff51afd7ed558ccdull; h ^= h >> 32;
    }
    return h;
}
// 2^20 blocks of 64 KiB: addresses 64 GiB apart share a bit, which only leaves a source out
static _Atomic uint64_t g_stg_gpu[1 << 14];
static void vka_stg_gpu(uint64_t a, uint64_t n) {   // the GPU may write [a, a + n)
    if (!n) return;
    uint64_t lo = a >> 16, hi = (a + n - 1) >> 16;
    if (hi - lo >= 1u << 20) hi = lo + (1u << 20) - 1;
    for (uint64_t b = lo; b <= hi; b++) {
        _Atomic uint64_t *w = &g_stg_gpu[b >> 6 & 0x3fff]; uint64_t m = 1ull << (b & 63);
        if (!(atomic_load_explicit(w, memory_order_relaxed) & m)) atomic_fetch_or_explicit(w, m, memory_order_relaxed);
    }
}
static int vka_stg_gpu_over(uint64_t a, uint64_t n) {
    for (uint64_t b = a >> 16; n && b <= (a + n - 1) >> 16; b++) if (atomic_load_explicit(&g_stg_gpu[b >> 6 & 0x3fff], memory_order_relaxed) >> (b & 63) & 1) return 1;
    return 0;
}
static _Atomic int g_stg_seen;       // sources found changed by the CPU between submit and replay
static int vka_stg_keeping(void) { return atomic_load_explicit(&g_stg_seen, memory_order_relaxed) >= VKS_LEARN; }
// waited: the submission waits for an event before this copy, and the game may write the source until it gives the signal: only a game known to reuse early has it kept
static int vka_stg_keep_now(int mode, int waited) { return mode && (vka_stg_keeping() || (mode == 2 && !waited)); }
// The replay reaches the copy: 1 = upload s->data, 0 = read the memory
static int vka_stg_use(const vka_stg *s) {
    if (vka_stg_gpu_over(s->src, s->n)) return 0;
    if (s->data) return 1;
    if (!vka_stg_keeping() && vka_stg_stamp((const uint8_t *)(uintptr_t)s->src, s->n) != s->stamp) atomic_fetch_add(&g_stg_seen, 1);
    return 0;
}
#endif
