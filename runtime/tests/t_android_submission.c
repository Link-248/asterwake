#include <assert.h>
#include "vulkan/vka_submission.h"

_Atomic int vka_hang_declared;
uint64_t vka_fence_last(void) { return 20; }

int main(void) {
    sync_t s = {0, 1, 11}, *record = &s;
    replay_inline_sync(10, &record);
    assert(s.fence == 11);
    s.fenced = 0;
    replay_inline_sync(10, &record);
    assert(!s.fenced);
    replay_inline_sync(0, &record);
    assert(s.fenced && s.fence == 21);
    assert(replay_skip_present(VK_NULL_HANDLE) && !replay_skip_present((VkSurfaceKHR)1));
    vka_hang_declared = 1;
    assert(replay_skip_present((VkSurfaceKHR)1));
}
