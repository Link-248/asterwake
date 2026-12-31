// vka_staging.h: when an upload's source bytes are kept at the submit (a game that reuses its staging block before the replay reads it), and when not (the GPU writes it)
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "vulkan/vka_staging.h"
static void modes(int learned) {   // (mode, an event wait before the copy)
    assert(!vka_stg_keep_now(0, 0) && !vka_stg_keep_now(0, 1));
    assert(vka_stg_keep_now(1, 0) == learned && vka_stg_keep_now(1, 1) == learned);
    assert(vka_stg_keep_now(2, 0) && vka_stg_keep_now(2, 1) == learned);
}
static vka_stg at_submit(uint8_t *p, uint64_t n) {
    vka_stg s = {.src = (uint64_t)(uintptr_t)p, .n = n, .stamp = vka_stg_stamp(p, n)};
    if (vka_stg_keeping() && !vka_stg_gpu_over(s.src, n)) { s.data = malloc(n); memcpy(s.data, p, n); }
    return s;
}
int main(void) {
    enum { N = 1 << 18 };
    uint8_t *a = aligned_alloc(1 << 16, N), *g = aligned_alloc(1 << 16, N);
    memset(a, 1, N); memset(g, 1, N);
    for (int i = 0; i < 100; i++) { vka_stg s = at_submit(a, N); assert(!vka_stg_use(&s)); memset(a, i, N); }   // reused after the replay read it: nothing learned
    assert(!vka_stg_keeping()); modes(0);
    vka_stg_gpu((uint64_t)(uintptr_t)g + N - 1, 1);   // the GPU writes one byte of g: its changes are the GPU's
    for (int i = 0; i < 5; i++) { vka_stg s = at_submit(g, N); memset(g, 40 + i, N); assert(!vka_stg_use(&s)); }
    assert(!vka_stg_keeping());
    for (int i = 0; i < VKS_LEARN; i++) { vka_stg s = at_submit(a, N); memset(a, 80 + i, N); assert(!s.data && !vka_stg_use(&s)); }   // reused before
    assert(vka_stg_keeping()); modes(1);
    memset(a, 7, N); vka_stg s = at_submit(a, N); memset(a, 9, N);
    assert(vka_stg_use(&s) && s.data[0] == 7 && s.data[N - 1] == 7);
    vka_stg_gpu(s.src, 16); assert(!vka_stg_use(&s));   // the GPU was given the block meanwhile: the memory is read
    free(s.data);
    vka_stg k = at_submit(g, N); assert(!k.data);
    uint8_t t[4] = {1, 2, 3, 4}; uint64_t h = vka_stg_stamp(t, 3); t[2] = 9; assert(h != vka_stg_stamp(t, 3));
    free(a); free(g); puts("t_android_staging: all passed"); return 0;
}
