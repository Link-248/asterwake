// The GPL parts reuse a shader with the same words across module lifetimes (vka_modmap.h).
#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_modmap.h"

int main(void) {
    static const uint32_t early[] = {0x07230203, 0x00010000, 0, 20, 0, 0x00030010, 1, 9};
    static const uint32_t late[] = {0x07230203, 0x00010000, 0, 20, 0};
    uint32_t rewritten[sizeof early / sizeof *early]; memcpy(rewritten, early, sizeof early); rewritten[7]++;
    uint64_t cached = vka_mod_id(early, sizeof early), late_id = vka_mod_id(late, sizeof late);
    assert(cached && late_id && cached != late_id && cached != vka_mod_id(rewritten, sizeof rewritten));

    vka_modmap m = {0};
    assert(!vka_modmap_get(&m, 10));
    assert(vka_modmap_add(&m, 10, cached) && vka_modmap_add(&m, 11, late_id));
    assert(vka_modmap_get(&m, 10) == cached && vka_modmap_get(&m, 11) == late_id);
    assert(vka_modmap_add(&m, 10, cached));   // another creation with the same live driver handle
    vka_modmap_del(&m, 10);
    assert(vka_modmap_get(&m, 10) == cached);
    vka_modmap_del(&m, 10); vka_modmap_del(&m, 11);
    assert(!m.n && !vka_modmap_get(&m, 10) && !vka_modmap_get(&m, 11));
    assert(vka_modmap_add(&m, 11, vka_mod_id(early, sizeof early)));   // reused handle, different words than before
    assert(vka_modmap_get(&m, 11) == cached);   // the original part survives the module's destruction
    assert(vka_modmap_add(&m, 11, late_id) == 2 && vka_modmap_get(&m, 11) == late_id);   // still listed, other words: a destroy bypassed the hook, the new words win
    vka_modmap_del(&m, 11);
    assert(!vka_modmap_get(&m, 11));

    // Colliding handles whose probe chain wraps at the end of the table.
    uint64_t h[3]; int n = 0;
    for (uint64_t i = 16; n < 3; i += 16) if (vka_modmap_slot(&m, i) == m.cap - 1) h[n++] = i;
    for (int i = 0; i < 3; i++) assert(vka_modmap_add(&m, h[i], (uint64_t)i + 1));
    vka_modmap_del(&m, h[0]); vka_modmap_del(&m, h[1]);
    assert(!vka_modmap_get(&m, h[0]) && !vka_modmap_get(&m, h[1]) && vka_modmap_get(&m, h[2]) == 3);
    vka_modmap_del(&m, h[2]);

    for (uint64_t i = 1; i <= 1024; i++) assert(vka_modmap_add(&m, i << 4, i));
    for (uint64_t i = 1; i <= 1024; i += 2) vka_modmap_del(&m, i << 4);
    for (uint64_t i = 1; i <= 1024; i++) assert(vka_modmap_get(&m, i << 4) == (i & 1 ? 0 : i));
    for (uint64_t i = 2; i <= 1024; i += 2) vka_modmap_del(&m, i << 4);
    assert(!m.n);
    free(m.e);
    puts("t_android_modmap: ok");
    return 0;
}
