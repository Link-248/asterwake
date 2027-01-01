#include "fixture.h"
int plat_cond_timedwait_rel(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
void plat_after_ns(uint64_t, void (*)(void *), void *);
#include "vka_present.c"

static uint64_t done;
uint64_t vka_done(void) { return done; }
// The present filters and pipeline statistics each have a private PS_N.
#define PS_N PIPELINE_STATS_N
#include "vka_query.c"
#undef PS_N
VkCommandBuffer g_cb = (VkCommandBuffer)1;
_Atomic int vka_hang_declared;
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) { abort(); }
int vka_enc_call(void (*fn)(const void *), const void *p, size_t n) {
    assert(fn == rcg_copy_cmd && n == sizeof(rcg_cp));
    return 1;
}
static int copies_result(void) {
    g_oq = G.tried = 1; G.buf = (VkBuffer)1;
    g_oq_head++;
    uint64_t before = g_rcs_copies;
    vka_rcg_results();
    return g_rcs_copies > before;
}
static void fault_at(uint64_t predicated, uint64_t finished) { atomic_store(&g_rcg_fence, predicated); done = finished; vka_rcg_gpu_fault(); }
int main(void) {
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP; V.adreno = 740; V.props.deviceID = 0x43050a01;
    fault_at(100, 99); assert(copies_result());   // an Adreno 740 keeps them
    V.adreno = 850; V.props.deviceID = 0x44050001; vka_env_gen++; assert(!copies_result());
    V.adreno = 830; vka_env_gen++; assert(copies_result());
    fault_at(0, 99); assert(copies_result());     // none was ever used
    fault_at(100, 500); assert(copies_result());  // not lately
    assert(present_gate_wait_ms() == 150);
    fault_at(100, 99);                    // both call sites have cached their switches
    assert(!copies_result());
    assert(present_gate_wait_ms() == 30);
    set_number("DM_VK_RC_GPU", 1); assert(copies_result() && present_gate_wait_ms() == 150);
    unsetenv("DM_VK_RC_GPU"); vka_env_gen++; assert(!copies_result() && present_gate_wait_ms() == 30);
    return puts("ok"), 0;
}
