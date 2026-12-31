// Exercise the service's blocks through AudioOut, including the handoff back to the renderer.
#include "guest/hle.h"
#include <assert.h>
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, name, ...) static ret name(__VA_ARGS__)
#undef HLE_FORCE_BIG
#define HLE_FORCE_BIG HLE_FORCE
#include "media/hle_audio.c"

void audren_pull(void *out, int16_t *dst, size_t bytes) {
    aout *a = ao(out);
    assert(a->ch == 2 && h_au_BufCount(out) == 2);
    gbuf *first = a->q[0], *second = a->q[1];
    assert(first && second && first != second);
    pull(a, (uint8_t *)dst, bytes);
    assert(first->size == bytes/2 && second->size == bytes/2 && !h_au_BufCount(out));
    assert(dm_pcmout_released(out) == first && dm_pcmout_released(out) == second);
    assert(!dm_pcmout_released(out));
}
