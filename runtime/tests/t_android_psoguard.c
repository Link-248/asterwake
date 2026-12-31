#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_psoguard.h"

int main(void) {
    assert(vkpg_low_memory(1023, 1024));
    assert(!vkpg_low_memory(1024, 1024) && !vkpg_low_memory(16384, 1024));
    assert(!vkpg_low_memory(0, 1024) && !vkpg_low_memory(512, 0));
    vkpb_set busy = {0}, skipped = {0};
    unsigned owners[VKPB_MAX] = {0};
    assert(vkpg_busy_begin(&busy, owners, 7));
    assert(vkpg_busy_begin(&busy, owners, 11));
    assert(!vkpg_busy_begin(&busy, owners, 11));
    assert(vkpg_busy_end(&busy, owners, 7));
    assert(!vkpg_busy_end(&busy, owners, 11));
    assert(vkpb_carry(&skipped, &busy) == 1 && vkpb_has(&skipped, 11) && !vkpb_has(&skipped, 7));
    assert(vkpg_busy_end(&busy, owners, 11) && !busy.n);
    // Four compile at once and the driver crashes on one: only that one is left out at the next start
    for (uint64_t k = 1; k <= 4; k++) assert(vkpg_busy_begin(&busy, owners, k));
    vkpg_busy_only(&busy, owners, 3);
    assert(busy.n == 1 && vkpb_has(&busy, 3) && !vkpg_busy_end(&busy, owners, 1));   // (one beside it that still returns changes nothing)
    assert(vkpg_busy_end(&busy, owners, 3) && !busy.n);
    assert(vkpg_busy_begin(&busy, owners, 5));
    vkpg_busy_only(&busy, owners, 9);   // the crash was a draw's own compile, which the list does not hold
    assert(!busy.n);
    puts("t_android_psoguard: OK");
}
