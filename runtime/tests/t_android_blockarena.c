// One memory map for the large blocks of the GPU driver's compiler (runtime/vulkan/vka_blockarena.h): blocks apart and zeroed, room found again, threads, and the pointer swap
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "vulkan/vka_blockarena.h"

static vkba a = {.mu = PTHREAD_MUTEX_INITIALIZER};
enum { UNITS = 4096 };
static void *worker(void *arg) {
    unsigned seed = (unsigned)(uintptr_t)arg; uint8_t *p[24] = {0}; size_t n[24];
    for (int i = 0; i < 6000; i++) {
        int k = rand_r(&seed) % 24;
        if (p[k]) { assert(p[k][0] == k + 1 && p[k][n[k] - 1] == k + 1 && vkba_size(&a, p[k]) >= n[k] && vkba_free(&a, p[k])); p[k] = NULL; continue; }
        n[k] = VKBA_MIN + rand_r(&seed) % (700 << 10);
        if (!(p[k] = vkba_alloc(&a, n[k], 1))) continue;
        assert(!p[k][0] && !p[k][n[k] / 2] && !p[k][n[k] - 1]);   // zeroed, also where a block was before
        p[k][0] = p[k][n[k] - 1] = (uint8_t)(k + 1);
    }
    for (int k = 0; k < 24; k++) if (p[k]) assert(vkba_free(&a, p[k]));
    return NULL;
}
int main(void) {
    assert(!vkba_has(&a, &a) && !vkba_has(&a, NULL));   // before it is made nothing is its own
    assert(vkba_init(&a, UNITS));
    uint8_t *p[UNITS];
    for (int i = 0; i < UNITS; i++) { p[i] = vkba_alloc(&a, VKBA_UNIT - i % 2, 1); assert(p[i] && vkba_has(&a, p[i])); }
    assert(!vkba_alloc(&a, 1, 1) && a.full == 1 && a.live == UNITS && !vkba_has(&a, p[0] + (size_t)UNITS * VKBA_UNIT) && !vkba_has(&a, NULL));
    for (int i = 100; i < 300; i++) assert(vkba_free(&a, p[i]));   // a hole over whole words and parts of them
    assert(!vkba_free(&a, p[100]) && !vkba_free(&a, p[300] + 64));
    assert(!vkba_alloc(&a, 201 * VKBA_UNIT, 1) && vkba_alloc(&a, 200 * VKBA_UNIT, 1) == p[100] && vkba_size(&a, p[100]) == 200 * VKBA_UNIT);
    assert(vkba_free(&a, p[100]));
    for (int i = 0; i < UNITS; i++) if (i < 100 || i >= 300) assert(vkba_free(&a, p[i]));
    assert(!a.live && !a.live_units && vkba_alloc(&a, (size_t)UNITS * VKBA_UNIT, 1) == a.base && vkba_free(&a, a.base) && !vkba_alloc(&a, SIZE_MAX, 1) && !vkba_alloc(&a, 0, 1));
    pthread_t t[6];
    for (uintptr_t i = 0; i < 6; i++) pthread_create(&t[i], NULL, worker, (void *)(i + 1));
    for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);
    assert(!a.live && !a.live_units && a.peak);
    vkba_flush(&a);
    for (unsigned i = 0; i < UNITS / 64; i++) assert(!a.used[i]);

    int x, y, z; uintptr_t words[5] = {0, (uintptr_t)&x, (uintptr_t)&y, (uintptr_t)&x, (uintptr_t)&x + 1};
    void *const from[] = {&x, &y}, *const to[] = {&z, &x};
    assert(vkba_swap(words, sizeof words, from, to, 2) == 3 && !words[0] && words[1] == (uintptr_t)&z && words[2] == (uintptr_t)&x && words[3] == (uintptr_t)&z && words[4] == (uintptr_t)&x + 1);
    printf("blockarena: ok\n");
    return 0;
}
