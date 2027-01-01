#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#define VKA_ENV(name, dflt) (dflt)
typedef int VkResult;
enum { VK_SUCCESS = 0, VK_SUBOPTIMAL_KHR = 1000001003 };
static struct { uint64_t tl_queued; } V;
#include "vulkan/vka_present_ticket.h"

int main(void) {
    assert(present_ticket(1, VK_SUCCESS) && nxhost_game_present() == 1);
    assert(present_ticket(0, VK_SUCCESS) && nxhost_game_present() == 1);
    assert(!present_ticket(2, -1) && nxhost_game_present() == 1);
    assert(present_ticket(4, VK_SUBOPTIMAL_KHR) && nxhost_game_present() == 4);
    assert(present_order(0) && !present_order(1));
    V.tl_queued = 1;
    assert(present_order(1));
}
