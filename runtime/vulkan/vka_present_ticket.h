#pragma once

static _Atomic uint64_t g_last_game_present;
uint64_t nxhost_game_present(void) { return atomic_load_explicit(&g_last_game_present, memory_order_relaxed); }
// A frame whose submissions are all on the queue already, with DM_VK_PRESENT_ORDER on (the default): its copy (and frame generation's work) need no wait for it (see present_one)
// (Not with the test switch DM_VK_TEST_HANG set: its copy must wait for a timeline value)
static int present_order(uint64_t fence) { return VKA_ENV("DM_VK_PRESENT_ORDER", 1) && !getenv("DM_VK_TEST_HANG") && fence <= __atomic_load_n(&V.tl_queued, __ATOMIC_ACQUIRE); }

static int present_ticket(uint64_t ticket, VkResult pr) {
    int accepted = pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR;
    if (ticket && accepted)
        atomic_store_explicit(&g_last_game_present, ticket, memory_order_relaxed);
    return accepted;
}
