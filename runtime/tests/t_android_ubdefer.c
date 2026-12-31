// Replay the queued copies over the original bytes and compare with writes in command order.
#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_ub_defer.h"

static void check_writes(int join) {
    ub_queue q = {0};
    uint8_t expected[512] = {0}, data[512], first[64] = {0};
    int changed;
    assert(ub_enqueue(&q, 0, 0, NULL, join, 0, &changed) == join && !q.n && !changed);
    assert(ub_enqueue(&q, 220, 64, first, join, 0, &changed) && changed);
    assert(ub_shadow_owned(&q, 220, 64) && ub_shadow_owned(&q, 224, 60));
    assert(!ub_shadow_owned(&q, 219, 64) && !ub_shadow_owned(&q, 224, 64));
    assert(ub_enqueue(&q, 224, 8, first, join, 0, &changed) && changed == !join);
    assert(ub_enqueue(&q, 224, 8, first, join, 1, &changed) && changed);
    uint32_t rng = 901;
    for (int j = 0; j < 4000; j++) {
        rng = 1664525 * rng + 1013904223;
        unsigned dst = (rng >> 16) % sizeof expected;
        rng = 1664525 * rng + 1013904223;
        unsigned size = 1 + (rng >> 16) % (sizeof expected - dst);
        memset(data, j, size);
        if (!ub_enqueue(&q, dst, size, data, join, 1, &changed)) {
            assert(q.n == UB_MAX);
            q.n = 0;
            memset(expected, 0, sizeof expected);
            assert(ub_enqueue(&q, dst, size, data, join, 1, &changed));
        }
        memcpy(expected + dst, data, size);
        uint8_t result[512] = {0};
        for (int i = 0; i < q.n; i++) memcpy(result + q.e[i].dst, q.e[i].data, q.e[i].n);
        assert(!memcmp(expected, result, sizeof result));
    }
    q.n = 0;
    assert(ub_enqueue(&q, 128, 128, data, join, 1, &changed));
    assert(ub_enqueue(&q, 256, 96, data, join, 1, &changed));
    assert(ub_enqueue(&q, 16, 120, data, join, 1, &changed));
    assert(q.n == (join ? 1 : 2));
    if (join) assert(q.e[0].dst == 16 && q.e[0].n == 336);
    assert(ub_range_end(UINT64_MAX - 3, 8) == UINT64_MAX);
    assert(!ub_enqueue(&q, UINT64_MAX - 3, 8, data, join, 1, &changed));
    q.n = 0;
    for (int i = 0; i < UB_MAX; i++) assert(ub_enqueue(&q, i * 4, 1, data, join, 1, &changed));
    assert(!ub_enqueue(&q, UB_MAX * 4, 1, data, join, 1, &changed));
    for (int i = 0; i < UB_MAX; i++) free(q.e[i].data);
}

static void check_shadows(void) {
    ub_memo m = {0};
    assert(ub_memo_find(&m, 100, 16, 7) < 0);
    int a = ub_memo_put(&m, 100, 16), b = ub_memo_put(&m, 132, 16);
    ub_memo_touch(&m, 116, 16);
    assert(ub_memo_find(&m, 100, 16, 7) == a && ub_memo_find(&m, 132, 16, 7) == b);
    ub_memo_touch(&m, 115, 2);
    assert(ub_memo_find(&m, 100, 16, 7) < 0 && ub_memo_find(&m, 132, 16, 7) == b);
    assert(ub_memo_find(&m, 132, 8, 7) < 0 && ub_memo_find(&m, 132, 16, 8) < 0);
    for (int i = 0; i <= UB_SHADOW_COUNT; i++) ub_memo_put(&m, i * 4, 4);
    assert(ub_memo_find(&m, 0, 4, 8) < 0 && ub_memo_find(&m, 4, 4, 8) >= 0);
    m.live = 0;
    assert(ub_memo_find(&m, 4, 4, 8) < 0);
}
int main(void) {
    check_writes(0);
    check_writes(1);
    check_shadows();
    puts("t_android_ubdefer: OK");
}
