#pragma once
#include "vka.h"
#include "gpu/nvn_obj.h"
#include <string.h>

// The worker fenced this sync at submission. By replay time the guest
// may already have fenced it again or freed it.
static inline void replay_inline_sync(uint64_t reserved, const void *record) {
    if (reserved) return;
    sync_t *s;
    memcpy(&s, record, sizeof s);
    s->fence = vka_fence_last() + 1;
    s->fenced = 1;
}

static inline __attribute__((always_inline)) int replay_skip_present(VkSurfaceKHR surface) {
    return !surface || vka_hung();
}
