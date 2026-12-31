// The wait for free memory before a sparse bind batch (vka_sparse.c vks_queue_locked), free of Vulkan so a unit test can run it (runtime/tests/test_vka_sparse_room.py).
// While a game fills its memory the phone's free pages can fall to almost none before Android has given any back. The kernel's GPU driver makes page tables for a bind;
// when it finds no page the bind fails, and Turnip answers that with a lost device, which ends the game. Android frees pages by itself within milliseconds, so the batch
// waits for them, a short while at most. After 3decker-NX 539e2a262 (3decker, GPL-3.0-or-later), measured there with Mario Kart World on a 12 GB phone: the device was
// lost at 5 of 11 starts without the wait and at none of 11 with it.
// Ours besides: a wait that ran out is not repeated until the memory was free again, so a phone that stays under the limit loses one wait, not one a batch
#ifndef VKA_SPARSE_ROOM_H
#define VKA_SPARSE_ROOM_H
#include <stdint.h>

typedef struct { int spent; uint32_t waits, ran_out; double ms, longest; } vksr;   // spent: the last wait ran out and the memory was not free since
typedef struct { int (*free_mb)(void); double (*now_ms)(void); void (*nap)(void); } vksr_sys;   // free_mb: -1 = not known

// The ms waited (0: no wait, nothing counted); *found, *left: the free memory before and after, in MiB
static inline double vksr_wait(vksr *s, const vksr_sys *y, int room_mb, double max_ms, int *found, int *left) {
    *found = *left = -1;
    if (room_mb <= 0) return 0;
    int mb = *found = *left = y->free_mb();
    if (mb < 0) return 0;
    if (mb >= room_mb) { s->spent = 0; return 0; }
    if (s->spent || max_ms <= 0) return 0;
    double t0 = y->now_ms(), t = 0;
    while (mb >= 0 && mb < room_mb && t < max_ms) { y->nap(); mb = y->free_mb(); t = y->now_ms() - t0; }
    *left = mb; s->waits++; s->ms += t; if (t > s->longest) s->longest = t;
    if (mb < room_mb) { s->spent = 1; s->ran_out++; }
    return t;
}
#endif
