#include "vka_exec_parts.h"
#include <assert.h>
#define VK_KHR_ANDROID_SURFACE_EXTENSION_NAME "VK_KHR_android_surface"
#ifdef __APPLE__
#define RUSAGE_THREAD RUSAGE_SELF
#endif
#include "vka_dev.c"

void post_old(pop *old, void (*post_run)(void *, int)) {
    record_wait waiting = {.fence = 1, .since = 600, .active = 1};
    g_record_waits = &waiting;
    V.tl_queued = 1; vka_tick_post(1, 1, old, 1, post_run);
    assert(!waiting.active && waiting.extra == 100);
    g_record_waits = NULL;
}

void drain(void) {
    assert(g_done == 0 && g_submitted == 2);
    for (unsigned i = 1; i <= 2; i++) {
        post_rec *p = &g_post[i];
        assert(p->tick == i && p->fence == i);
        p->run(p->ops, p->n);
    }
}
