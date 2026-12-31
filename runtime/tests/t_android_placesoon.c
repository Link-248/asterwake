// The queue of pools placed beside the game (runtime/vulkan/vka_placesoon.h), with real threads: the replay finds every pool asked for before its submission placed
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "vulkan/vka_placesoon.h"
static int g_bad;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL: %s\n", what); g_bad = 1; } } while (0)
enum { ASKS = 20000 };
static vkps g_q = VKPS_INIT; static char g_placed[ASKS];   // (no atomics on purpose: the queue's own order must be enough, which the thread sanitizer checks)
static void *helper(void *x) { (void)x; for (;;) { vkps_ask k = vkps_next(&g_q); if (k.why) return NULL; if (!(k.a & 1023)) usleep(200); g_placed[k.a / 16] = 1; vkps_done(&g_q); } }
static _Atomic uint64_t g_sub;   // the asks made before the last submission
static void *replay(void *x) {
    int *missing = x;
    for (uint64_t at = 0; at < ASKS;) { uint64_t n = atomic_load(&g_sub); if (n == at) continue; if (!vkps_wait(&g_q, n, 0, 0, 10)) ++*missing; for (; at < n; at++) *missing += !g_placed[at]; }
    return NULL;
}
int main(void) {
    static vkps q = VKPS_INIT;
    CHECK(vkps_idle(&q) && vkps_wait(&q, 0, 0, 0, 1), "nothing asked, nothing to wait for");
    CHECK(vkps_push(&q, 100, 200, "p") && vkps_push(&q, 120, 130, "a buffer in it") && vkps_seq(&q) == 1, "an ask inside one still waiting is the same ask");
    vkps_ask k = vkps_next(&q);
    CHECK(k.a == 100 && k.e == 200 && vkps_push(&q, 100, 200, "p") && vkps_seq(&q) == 2, "once the helper took it, the same range is asked for again: it may be a new pool");
    CHECK(vkps_push(&q, 300, 400, "r") && !vkps_wait(&q, 3, 0, 0, 0), "not placed yet: the wait ends without it");
    CHECK(vkps_wait(&q, 3, 200, 300, 0) && !vkps_wait(&q, 3, 399, 500, 0) && vkps_wait(&q, 2, 399, 500, 0), "a lookup waits for the asks over its range, made before it");
    vkps_done(&q); vkps_next(&q); vkps_done(&q);
    CHECK(vkps_wait(&q, 2, 0, 0, 0) && !vkps_wait(&q, 3, 0, 0, 0) && !vkps_idle(&q), "a submission does not wait for asks made after it");
    int n = 0; while (vkps_push(&q, 1000 + 16 * n, 1016 + 16 * n, "f")) n++;
    CHECK(n == VKPS_N - 1, "a full queue sends the ask back to its thread");
    {   // a pool that goes takes its waiting asks along, not its neighbour's and not the one in work; a helper that is stuck keeps nobody for long
        static vkps s = VKPS_INIT; vkps_push(&s, 100, 200, "in work"); vkps_next(&s); vkps_push(&s, 100, 200, "p"); vkps_push(&s, 200, 300, "beside"); vkps_cancel(&s, 100, 200);
        struct timespec t0, t1; vkps_stuck(&s, 1); clock_gettime(CLOCK_MONOTONIC, &t0); int got = vkps_wait(&s, 3, 0, 0, 5); clock_gettime(CLOCK_MONOTONIC, &t1); vkps_stuck(&s, 0);
        double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6; CHECK(!got && ms > 40 && ms < 2000, "a wait for a stuck helper ends early");
        CHECK(!vkps_wait(&s, 3, 100, 200, 0), "the one in work is still waited for"); vkps_done(&s);
        CHECK(vkps_wait(&s, 3, 100, 200, 0) && !vkps_wait(&s, 3, 200, 300, 0) && !vkps_next(&s).e, "the ask of the pool that went is struck off"); vkps_done(&s);
        CHECK(vkps_next(&s).a == 200, "its neighbour's stays");
    }
    pthread_t h, r; int missing = 0; pthread_create(&h, NULL, helper, NULL); pthread_create(&r, NULL, replay, &missing);
    for (int i = 0; i < ASKS; i++) { while (!vkps_push(&g_q, 16 * i, 16 * i + 16, NULL)) sched_yield(); if (i % 7 == 6 || i == ASKS - 1) atomic_store(&g_sub, i + 1); }
    pthread_join(r, NULL); vkps_push(&g_q, 0, 1, "end"); pthread_join(h, NULL);
    CHECK(!missing, "every pool asked for before a submission is placed when its replay starts");
    printf("t_android_placesoon: %s\n", g_bad ? "FAILED" : "ok"); return g_bad;
}
