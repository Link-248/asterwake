#define DM_GENERIC_HOST 1
#include "fixture.h"
#include "vka_exec_parts.h"
int nvn_sparse_alias(uint64_t lo, uint64_t hi) { return 0; }
uint64_t nvn_sparse_buffer_run(uint64_t a, uint64_t n, uint64_t *p) { return 0; }
#define vka_buffer_run(...) 0
int vka_scene_plain(void) { return 0; }
#define gettid() 1
#define vka_device_lost(...) (vka_hang_declared = 1)
#define vka_qtrace(...) ((void)0)
#define vka_floor_done(...) ((void)0)
#define vka_floor_span(...) ((void)0)
#include "vka_query.c"
#include "vka_gputime.c"
#include "vka_exec.c"

uint64_t guest_ns(void) { return 600; }
uint64_t now_ns(void) { return 700; }
void post_old(pop *ops, void (*run)(void *, int));
void drain(void);
static int reset_calls, begin_calls;
static VkResult reset_result;
static VkResult reset(VkCommandBuffer cb, VkCommandBufferResetFlags f) { assert(!vka_hang_declared); reset_calls++; return reset_result; }
static VkResult begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo *i) { assert(!vka_hang_declared); begin_calls++; return VK_SUCCESS; }

int main(int argc, char **argv) {
    nvn_timestamp_ns = 1;
    V.replay_hot = atoi(argv[1]);
    dm_generic_render_cond = atoi(argv[2]);
    g_sqp = (VkQueryPool)1;
    g_sq_ns = 1;
    assert(vka_fence_next() == 1 && vka_fence_last() == 1);
    vk.vkResetCommandBuffer = reset; vk.vkBeginCommandBuffer = begin;
    assert(replay_begin_buffer((VkCommandBuffer)1));
    assert(reset_calls == 1 && begin_calls == 1);
    uint32_t event = 0; uint64_t timestamp[2] = {0}, samples[2] = {0};
    pop *old = calloc(1, sizeof *old);
    old[0] = (pop){.kind = 1, .addr = (uintptr_t)&event, .v = 3};
    post_old(old, post_run);
    reset_result = VK_ERROR_DEVICE_LOST;
    assert(!replay_begin_buffer((VkCommandBuffer)1) && vka_hang_declared);
    assert(!replay_begin_buffer((VkCommandBuffer)1) && reset_calls == 2 && begin_calls == 1);
    pop *ops = calloc(4, sizeof *ops);
    ops[0] = (pop){.kind = 1, .mode = NVN_EVENT_SIGNAL_MODE_ADD, .addr = (uintptr_t)&event, .v = 2};
    ops[1] = (pop){.kind = 2, .type = NVN_COUNTER_TYPE_TIMESTAMP, .addr = (uintptr_t)timestamp, .v = 1, .q0 = 2};
    if (DM_GAME_RENDER_COND == 2) {
        static rc_store_slot slot;
        g_rc_slots = &slot; g_rc_live = 1;
        slot.addr = (uintptr_t)timestamp; slot.mask = 0x0f; ops[1].q1 = 1;
        timestamp[0] = 0xaaaaaaaafedcba98ull;   // a newer write covers the low word
    }
    atomic_store(&g_slot_use[0], 2);  // would require a live query
    ops[2] = (pop){.kind = 5, .mode = 1, .addr = (uintptr_t)samples, .q0 = 0, .q1 = 3};
    ops[3] = (pop){.kind = 6, .q0 = 3, .q1 = 4};  // abandoned queries cannot be host-reset
    vka_fence_cpu(2, ops, 4, post_run);
    drain();
    assert(event == 5 && samples[0] == 3 && samples[1] == 600);
    if (DM_GAME_RENDER_COND == 2) {
        assert(timestamp[0] == 0xfedcba98 && !g_rc_live && g_rc_free == 1);
    } else assert(timestamp[0] == 600);
    assert(timestamp[1] == 600 && atomic_load(&g_oq_ready) == 0);
}
