#include "fixture.h"
#include "vka_memu.c"

int main(void) {
    enum { MB = 1 << 18 };
    uint32_t words[3][16] = {{0}};
    for (int i = 0; i < 3; i++) g_ar[i] = (arena){.cp = words[i], .words = 8 * MB, .slot = i};
    words[0][VKA_MEMU_CTL_ASKED] = 12 * MB;
    words[1][VKA_MEMU_CTL_ASKED] = 8 * MB;
    words[1][VKA_MEMU_CTL_SINGLE] = 12 * MB;
    words[1][VKA_MEMU_CTL_TASK_WG] = 7;
    words[2][VKA_MEMU_CTL_ASKED] = 8 * MB;
    harvest(0, 8 * MB, 64 * MB, 1, "limit");
    assert(g_lost_sub == 2 && g_ar[0].grow == 16 * MB && g_ar[1].grow == 16 * MB && !g_ar[2].grow);
}
