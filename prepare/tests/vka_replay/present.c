#define NX_HEXAGON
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
uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
static atomic_int answered, flushed;
static int ready(void) { return answered; }
static void *respond(void *arg) {
    mtl_present_wait(1);
    assert(g_pq_done == 0);
    answered = 1;
    vka_present_motion_ready();
    return NULL;
}
static void *flush(void *arg) { mtl_present_flush(); flushed = 1; return NULL; }
static void *supersede(void *arg) {
    mtl_present_wait(2);
    pthread_mutex_lock(&g_pmu);
    g_pq_fill++;
    pthread_cond_broadcast(&g_pcv);
    pthread_mutex_unlock(&g_pmu);
    return NULL;
}
static void motion(void) {
    pthread_t a, b;
    g_pq_fill = g_pq_in = g_pq_read = 1;
    assert(!pthread_create(&b, NULL, flush, NULL));
    assert(!pthread_create(&a, NULL, respond, NULL));
    assert(vka_present_motion(1, now_ns()+500000000, ready));
    pthread_join(a, NULL);
    assert(!flushed && g_pq_released == 1 && g_pq_done == 0);
    pthread_mutex_lock(&g_pmu);
    g_pq_done = 1;
    pthread_cond_broadcast(&g_pcv);
    pthread_mutex_unlock(&g_pmu);
    pthread_join(b, NULL);
    assert(flushed);
    g_pq_fill = g_pq_in = g_pq_read = 2;
    assert(!vka_present_motion(0, now_ns()-1, ready)); // expired, even if ready
    assert(g_pq_released == 1);
    g_win_gen++;
    assert(!vka_present_motion(0, now_ns()+500000000, ready));
    g_win_ack = g_win_gen;
    answered = 0;
    assert(!pthread_create(&a, NULL, supersede, NULL));
    assert(!vka_present_motion(1, now_ns()+500000000, ready));
    pthread_join(a, NULL);
    answered = 1;
    assert(!vka_present_motion(0, now_ns()+500000000, ready)); // pressure wins a tie
    g_pq_read = 3;
    assert(!vka_present_motion(1, 0, ready) && g_pq_released == 3);
    answered = 0;
    assert(!vka_present_motion(0, now_ns()+1000000, ready)); // timeout
}

int main(int argc, char **argv) {
    if (argc > 1) { motion(); return 0; }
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
