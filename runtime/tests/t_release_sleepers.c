// Guest memory is given back (UnmapPhysicalMemory) while another guest thread polls a byte in it with SleepThread(100 us). On Horizon such a thread wakes on time, sees the
// byte and leaves before the block goes. Runs the real system calls of both threads; a read that hits the released block counts as a fault.
#include "base/dm.h"
#include <assert.h>
#include <setjmp.h>
#include <signal.h>
#include "guest/hle_svc.c"

module_t *g_mod; int g_nmod;
__thread dm_guest_local_memory dm_guest_local;
uint32_t sf_send_sync_request(uint32_t h, uint32_t *m, uint64_t size) { (void)h; (void)m; (void)size; abort(); }
void hlecount_svc(int num) { (void)num; }
void dm_backtrace(uint64_t fp) { (void)fp; }
void guest_clock_read_wait(void) {}
uint64_t guest_ticks(void) { return 0; }
uint64_t dm_entropy64(void) { return 0; }
void dm_guest_write_prepare(void *addr, size_t size) { (void)addr; (void)size; }
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { (void)id; (void)fn; }
void dm_fault_explain_register(void (*fn)(void *)) { (void)fn; }

uint32_t svc_thread_main_init(void); extern pthread_key_t g_key18;
enum { BLOCK = 0x400000, ROUNDS = 200 };
static uint64_t call(int num, uint64_t x0, uint64_t x1) { uint64_t r[31] = {x0, x1}; svc_dispatch(num, r, 0); return r[0]; }

static _Atomic(_Atomic uint8_t *) finished;   // the byte polled in this round
static _Atomic int polls, faults;
static __thread sigjmp_buf out;
static void on_fault(int sig) { (void)sig; siglongjmp(out, 1); }
static void *poller(void *arg) {
    for (int i = 0; i < 2 * ROUNDS; i++) {
        while (!atomic_load(&finished)) usleep(20);
        if (sigsetjmp(out, 1)) atomic_fetch_add(&faults, 1);
        else while (!atomic_load(atomic_load(&finished))) { atomic_fetch_add(&polls, 1); call(0x0B, 100000, 0); }
        atomic_store(&finished, NULL);
    }
    return arg;
}
// Rounds in which the poller hit the block. spin_ns: what the game does between setting the byte and giving the block back
static int rounds(uint64_t spin_ns) {
    uintptr_t block = ((uintptr_t)g_alias + BLOCK - 1) & ~(uintptr_t)(BLOCK - 1);
    atomic_store(&faults, 0);
    for (int i = 0; i < ROUNDS; i++) {
        assert(!call(0x2C, block, BLOCK));
        _Atomic uint8_t *byte = (_Atomic uint8_t *)(block + 0x96285);
        assert(!atomic_load(byte));   // a block given back and mapped again is zero
        atomic_store(&polls, 0); atomic_store(&finished, byte);
        while (atomic_load(&polls) < 2) usleep(20);
        usleep((useconds_t)(i * 7 % 100));
        atomic_store(byte, 1);
        for (uint64_t end = now_ns() + spin_ns; now_ns() < end; ) {}
        assert(!call(0x2D, block, BLOCK));
        while (atomic_load(&finished)) usleep(20);
        usleep(6000);   // the releases' waiting time together is limited
    }
    return atomic_load(&faults);
}
// How long 1000 releases in a row take (ns)
static uint64_t burst(void) {
    uint64_t t0 = now_ns();
    for (int i = 0; i < 1000; i++) assert(!call(0x2C, (uintptr_t)g_alias, 0x10000) && !call(0x2D, (uintptr_t)g_alias, 0x10000));
    return now_ns() - t0;
}
static _Atomic int burst_over;
static void *ever_polling(void *arg) { while (!atomic_load(&burst_over)) call(0x0B, 100000, 0); return arg; }
static _Atomic int long_sleep;
static void *sleeper(void *arg) { atomic_store(&long_sleep, 1); call(0x0B, 500000000, 0); atomic_store(&long_sleep, 2); return arg; }

int main(void) {
    signal(SIGSEGV, on_fault); signal(SIGBUS, on_fault);
    mem_init(); pthread_key_create(&g_key18, NULL); svc_thread_main_init();
    pthread_t t, s;
    assert(!pthread_create(&t, NULL, poller, NULL));
    int after = rounds(110000), at_once = rounds(0);
    assert(!pthread_join(t, NULL));
    printf("released 110 us after the byte: %d of %d reads too late; at once: %d of %d\n", after, ROUNDS, at_once, ROUNDS);
    // A few are allowed: a busy computer may stop a thread for longer than a release waits
    assert(after <= ROUNDS / 20 && at_once <= ROUNDS / 20);
    // A release does not wait for a thread that sleeps longer
    assert(!pthread_create(&s, NULL, sleeper, NULL));
    while (!atomic_load(&long_sleep)) usleep(20);
    usleep(1000); assert(!call(0x2C, (uintptr_t)g_alias, BLOCK) && !call(0x2D, (uintptr_t)g_alias, BLOCK));
    assert(atomic_load(&long_sleep) == 1);
    assert(!pthread_join(s, NULL));
    // Many releases beside a thread that polls all the time: a wait at each would add 100 ms and more
    uint64_t alone = burst();
    assert(!pthread_create(&s, NULL, ever_polling, NULL)); usleep(1000);
    uint64_t beside = burst(); atomic_store(&burst_over, 1); assert(!pthread_join(s, NULL));
    printf("1000 releases: %.1f ms, beside a polling thread %.1f ms\n", alone / 1e6, beside / 1e6);
    assert(beside < alone * 3 / 2 + 30000000);
    puts("PASS: a thread whose short sleep ends leaves guest memory before it is given back");
    return 0;
}
