// Descriptor pools and part command buffers that finished submissions gave back, for the next one that needs one (vka_draw.c, vka_exec.c). Each of the 32 submission slots
// used to keep its own: as heavy submissions go round the slots, every slot grew to the heaviest one's, though only a few are in flight at a time. Ocarina of Time kept 87
// pools of 1.9 MiB and 248 command buffers (19 and 70 with 8 slots, 1.3.4), about 250 MiB more of driver memory. Pure C: runtime/tests/t_android_share.c
#ifndef VKA_SHARE_H
#define VKA_SHARE_H
#include <stdint.h>
#include <string.h>
enum { VKSH_SPARE = 4 };                       // kept however long nothing needs them
#define VKSH_WINDOW_NS 60000000000ull
// The free ones, last given back taken first; low: the fewest that lay here since t0, so that many were needed by nobody
typedef struct { uint64_t *v; int n, cap, low, drop; uint64_t t0; } vksh_list;
static inline int vksh_give(vksh_list *l, uint64_t h) { if (l->n >= l->cap) return 0; l->v[l->n++] = h; return 1; }
static inline uint64_t vksh_take(vksh_list *l) { if (!l->n) return 0; uint64_t h = l->v[--l->n]; if (l->n < l->low) l->low = l->n; return h; }
// Once a submission: one to destroy, or 0. After a window in which some were never needed, those but VKSH_SPARE go, one a call: an area load's peak is not kept for the run
static inline uint64_t vksh_surplus(vksh_list *l, uint64_t now) {
    if (!l->t0) { l->t0 = now; l->low = l->n; }
    if (now - l->t0 >= VKSH_WINDOW_NS) { l->drop = l->low > VKSH_SPARE ? l->low - VKSH_SPARE : 0; l->low = l->n; l->t0 = now; }
    if (l->drop <= 0 || l->n <= VKSH_SPARE) { l->drop = 0; return 0; }
    uint64_t h = l->v[0]; l->drop--; l->n--; memmove(l->v, l->v + 1, (size_t)l->n * sizeof *l->v);
    if (l->low > l->n) l->low = l->n;
    return h;
}
#endif
