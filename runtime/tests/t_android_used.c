// vka_used.h: each shader key is reported once, also with colliding keys and a full set
#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_used.h"
int main(void) {
    uint64_t s[8] = {0}; int n = 0;
    assert(!vka_first_use(s, 8, 0));
    for (int r = 0; r < 2; r++) for (uint64_t k = 1; k <= 8; k++) n += vka_first_use(s, 8, k);
    assert(n == 8 && !vka_first_use(s, 8, 9));
    puts("t_android_used: OK"); return 0;
}
