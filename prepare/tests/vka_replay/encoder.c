// Ring stress cases by Nociif (71f6a73a), using the encoder callback path.
#include "fixture.h"
#include <unistd.h>
#include <sys/syscall.h>
#include <sched.h>
// A 100 us event stream in place of the exclusive monitor and ARM counter.
#define VKA_ENC_CPU_H
static _Atomic unsigned monitor_waits;
static uint64_t wait_change(_Atomic uint64_t *, uint64_t);
#define enc_cnt() mono_ns()
#define enc_freq() 1000000000ull
#define gettid() 1
#define vka_fp_host(...) ((void)0)
void vka_perf_thread(int nice) {}
#define dm_fault_explain_register(...) ((void)0)
_Atomic int vka_hang_declared;
#include "vka_enc.c"

static uint64_t wait_change(_Atomic uint64_t *a, uint64_t old) {
    if (a == &g_head) atomic_fetch_add(&monitor_waits, 1);
    uint64_t v = atomic_load_explicit(a, memory_order_acquire);
    if (v == old) { struct timespec ts = {0, 100000}; nanosleep(&ts, NULL); }
    return v;
}

static void idle(void) {
    uint64_t t0 = mono_ns();
    while (!atomic_load(&g_csleep)) {
        assert(mono_ns() - t0 < 2000000000);
        sched_yield();
    }
}
static uint64_t expected;
static void check(const void *arg) {
    const uint64_t *p = arg;
    assert(p[0] == expected++);
    for (unsigned i = 1; i < 8 + p[0] % 31; ++i)
        assert(p[i] == (p[0] ^ (UINT64_C(0x8123987654321000) + i)));
}
static void record(uint64_t seq) {
    size_t n = 8 + seq % 31;
    uint64_t p[38] = {seq};
    for (unsigned i = 1; i < n; ++i)
        p[i] = seq ^ (UINT64_C(0x8123987654321000) + i);
    assert(vka_enc_call(check, p, n * sizeof *p));
}
int main(void) {
    g_ecb = (VkCommandBuffer)1;
    g_ring = malloc(RING); assert(g_ring);
    pthread_t th; assert(!pthread_create(&th, NULL, enc_main, NULL));
    idle();
    // A 200 us deadline cannot turn into 64 event-stream wakes.
    assert(atomic_load(&monitor_waits) <= 4);
    atomic_store_explicit(&g_spin_ns, 0, memory_order_relaxed);
    atomic_store(&g_idle_ns, 0);
    unsigned before = atomic_load(&monitor_waits);
    // A record below the normal batch threshold must be forced out by sync.
    record(0); assert(atomic_load(&g_head) == 0);
    wait_tail(g_ph); idle();
    assert(atomic_load(&monitor_waits) == before);
    // Wake a sleeping consumer with a run of batches; the flush at the wait stays mandatory.
    uint64_t seq = 1;
    for (; seq < 500; seq++) record(seq);
    wait_tail(g_ph); idle();
    // Many transitions between idle, publishing, and producer tail waits.
    g_batch = 0;
    for (; seq < 20000; seq++) {
        if (!(seq % 97)) atomic_store_explicit(&g_spin_ns, seq % 2 ? 200000 : 0, memory_order_relaxed);
        record(seq);
        if (!(seq % 7)) wait_tail(g_ph);
    }
    // Fill past ring capacity with pending unpublished data: rec_alloc must
    // flush before waiting for room. Unequal record sizes force wrap padding.
    g_batch = RING * 2;
    for (; seq < 250000; seq++) record(seq);
    wait_tail(g_ph); idle();
    assert(atomic_load(&g_tail) == g_ph && expected == seq && g_ph > RING * 4);
    // Loss before pending GPU callbacks are published: still acknowledge them
    // to a waiting producer while making no more driver calls.
    g_batch = RING * 2; g_pub = g_ph;
    for (uint64_t i = 0; i < 100; i++) record(seq + i);
    atomic_store(&vka_hang_declared, 1); wait_tail(g_ph); idle();
    assert(expected == seq && atomic_load(&g_tail) == g_ph);
    puts("production ring: deadlines, zero spin, sleep/wake, flush, capacity and wrap passed");
    return 0;
}
