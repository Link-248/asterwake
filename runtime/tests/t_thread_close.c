// Close a worker both before it can wait for StartThread and once it has
// parked. Its gate slot is returned only by the pthread's exit destructor.
#include "guest/thread.c"
#include <assert.h>
#include <stdatomic.h>
static _Atomic int parked, entered;
static int no_memory, no_thread;
static int observed_wait(pthread_cond_t *cv, pthread_mutex_t *mu) {
    parked = 1;
    return pthread_cond_wait(cv, mu);
}
static int create_worker(pthread_t *pt, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    return no_thread ? EAGAIN : pthread_create(pt, a, fn, arg);
}
static void *allocate(size_t n, size_t size) { return no_memory ? NULL : calloc(n, size); }
#define pthread_cond_wait observed_wait
#define pthread_create create_worker
#define calloc allocate
#include "guest/hle_thread.c"
#undef calloc
#undef pthread_create
#undef pthread_cond_wait

pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;
_Alignas(4096) uint64_t dm_gate_top[1024];
const uint8_t dm_gate_stubs[16 * 1024];
void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) {
    entered++;
    uint64_t r[31] = {0};
    svc_thread(0x0A, r);
    abort();
}
static uint32_t create(uint32_t result) {
    uint64_t r[31] = {0, 1, 0, 0, 44, 0};
    assert(svc_thread(0x08, r) && r[0] == result && !!r[1] == !result);
    return (uint32_t)r[1];
}
static void call(int num, uint32_t h) {
    uint64_t r[31] = {h};
    assert(svc_thread(num, r) && !r[0]);
}
static void cannot_create_event(uint32_t result) {
    uint64_t r[31] = {0, 1, 2};
    assert(svc_thread(0x45, r) && r[0] == result && !r[1] && !r[2]);
}
static void run(int early, int start) {
    parked = entered = 0;
    if (early) pthread_mutex_lock(&g_gate_lock);
    uint32_t h = create(0);
    assert(thr_limit_used() == 2);
    if (!early) while (!parked) usleep(100);
    if (start) call(0x09, h);
    call(0x16, h);
    if (early) pthread_mutex_unlock(&g_gate_lock);

    uint64_t until = now_ns() + 2000000000;
    int handles, live, objects, gates;
    do {
        thr_counts(&handles, &live, &objects);
        pthread_mutex_lock(&g_gate_lock);
        gates = g_gate_nfree;
        pthread_mutex_unlock(&g_gate_lock);
        if (objects == 1 && gates == GATE_SLOTS) break;
        usleep(100);
    } while (now_ns() < until);
    printf("early %d start %d: handles %d, objects %d, slots used %d, gates free %d, entries %d\n",
           early, start, handles, objects, thr_limit_used(), gates, (int)entered);
    fflush(stdout);
    assert(handles == 1 && live == 1 && objects == 1 && thr_limit_used() == 1);
    assert(gates == GATE_SLOTS && entered == start);
}
int main(void) {
    alarm(10);
    plat_slots_init(); guest_thread_init(); svc_thread_main_init();
    run(0, 0);
    run(1, 0);
    run(1, 1);   // a successful start still runs even if closed before dispatch

    no_thread = 1; create(R_OUT_OF_RES); no_thread = 0;
    no_memory = 1; create(R_OUT_OF_RES); no_memory = 0;
    uint32_t events[MAX_H];
    for (int i = 2; i < MAX_H - 1; i++) assert((events[i] = hle_try_new_event(NULL)));
    cannot_create_event(0xD201);   // one free slot cannot hold both ends
    assert((events[MAX_H - 1] = hle_try_new_event(NULL)));
    cannot_create_event(0xD201);
    create(R_OUT_OF_HANDLES);
    for (int i = 2; i < MAX_H; i++) call(0x16, events[i]);
    no_memory = 1; cannot_create_event(0xCE01); no_memory = 0;
    uint64_t event[31] = {0};
    assert(svc_thread(0x45, event) && !event[0] && event[1] && event[2] && event[1] != event[2]);
    call(0x11, event[1]); call(0x17, event[2]);
    call(0x16, event[1]); call(0x16, event[2]);
    run(0, 1);   // creation works again, no handles or workers left behind
    puts("thread close and creation failures passed");
}
