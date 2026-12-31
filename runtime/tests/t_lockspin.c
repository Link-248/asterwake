// Exercise ArbitrateLock through real guest thread SVCs. Advance the clock at the
// spin and queue boundaries so the result is independent of host scheduling.
#include "base/dm.h"
#include <assert.h>
#include <stdatomic.h>
#if defined(__linux__)
#include "t_lockspin_host.c"
#endif

static _Atomic uint64_t test_clock;
static uint64_t test_now(void) {
    uint64_t t = atomic_load(&test_clock);
    return t ? t : now_ns();
}
#define now_ns test_now
#include "guest/hle_thread.c"
#undef now_ns

void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) {
    ((void (*)(uint64_t))entry)(arg);
    uint64_t r[32] = {0};
    svc_thread(0x0a, r);
    abort();
}
static uint32_t create(void (*entry)(uint64_t), uint64_t arg, unsigned core) {
    uint64_t r[32] = {0, (uintptr_t)entry, arg, 0, 44, core};
    assert(svc_thread(0x08, r) && !r[0]);
    return (uint32_t)r[1];
}
static void start(uint32_t handle) {
    uint64_t r[32] = {handle};
    assert(svc_thread(0x09, r) && !r[0]);
}
static void close_thread(uint32_t handle) {
    uint64_t r[32] = {handle};
    assert(svc_thread(0x16, r) && !r[0]);
}
static void join(uint32_t handle) {
    uint64_t r[32] = {0, (uintptr_t)&handle, 1, (uint64_t)-1};
    assert(svc_thread(0x18, r) && !r[0]);
    close_thread(handle);
}
static void unlock(_Atomic uint32_t *word) {
    uint64_t r[32] = {(uintptr_t)word};
    assert(svc_thread(0x1b, r) && !r[0]);
}
static void arbitrate(_Atomic uint32_t *word, uint32_t owner, uint32_t tag) {
    uint64_t r[32] = {owner, (uintptr_t)word, tag};
    assert(svc_thread(0x1a, r) && !r[0]);
}

enum release_when { ON_SPIN, ON_QUEUE, AFTER_TIMEOUT, AFTER_OWNER_STOPS };
static _Atomic uint32_t word;
static _Atomic uint32_t condition;
static _Atomic int ready;
static uint64_t before[LS_N];
static uint32_t main_tag;
static int host_work, blocked;

static void wait_for_waiter(int queued) {
    for (;;) {
        pthread_mutex_lock(&G);
        int waiting = queued ? pick(1, (uintptr_t)&word) != NULL : g_lock_counts[LS_SPINS] != before[LS_SPINS];
        pthread_mutex_unlock(&G);
        if (waiting) return;
        sched_yield();
    }
}
static void owner(uint64_t when) {
    if (blocked) {
        uint32_t mutex = cur()->handle;
        uint64_t r[32] = {(uintptr_t)&mutex, (uintptr_t)&condition, mutex, (uint64_t)-1};
        assert(svc_thread(0x1c, r) && !r[0]);
        return;
    }
    dm_host_work += host_work;
    atomic_store(&ready, 1);
    wait_for_waiter(when == ON_QUEUE);
    if (when == AFTER_TIMEOUT || when == AFTER_OWNER_STOPS) {
        if (when == AFTER_OWNER_STOPS) dm_thread_native_wait(1);
        test_clock += when == AFTER_TIMEOUT ? g_lock_spin_ns : 4000;
        wait_for_waiter(1);
        if (when == AFTER_OWNER_STOPS) dm_thread_native_wait(0);
    }
    dm_host_work -= host_work;
    unlock(&word);
}
static void release_blocked(uint64_t arg) {
    wait_for_waiter(1);
    unlock(&word);
    uint64_t r[32] = {(uintptr_t)&condition, 1};
    assert(svc_thread(0x1d, r) && !r[0]);
}
static void handoff(enum release_when when) {
    memcpy(before, g_lock_counts, sizeof before);
    atomic_store(&ready, 0);
    uint32_t h = create(owner, when, 1);
    atomic_store(&word, h | WAITERS_BIT);
    start(h);
    uint32_t helper = 0;
    if (blocked) {
        while (!atomic_load(&condition)) sched_yield();
        helper = create(release_blocked, 0, 2);
        start(helper);
    } else {
        while (!atomic_load(&ready)) sched_yield();
    }
    arbitrate(&word, h, main_tag);
    close_thread(h);   // can race the owner's exit and the freeing of its handle
    if (helper) join(helper);
    assert(atomic_load(&word) == (when == ON_SPIN ? 0 : main_tag));
    assert(g_lock_counts[LS_CALLS] - before[LS_CALLS] == g_lock_spin_stats);
    assert(g_lock_counts[LS_SLEPT] - before[LS_SLEPT] == (g_lock_spin_stats && when != ON_SPIN));
    assert(g_lock_counts[LS_SPINS] - before[LS_SPINS] == (when != ON_QUEUE));
    assert(g_lock_counts[LS_HITS] - before[LS_HITS] == (when == ON_SPIN));
    assert(g_lock_counts[LS_STOPPED] - before[LS_STOPPED] == (when == AFTER_OWNER_STOPS));
    assert(g_lock_counts[LS_TIMEOUTS] - before[LS_TIMEOUTS] == (when == AFTER_TIMEOUT));
    if (when == AFTER_TIMEOUT) assert(g_lock_counts[LS_NS] - before[LS_NS] == g_lock_spin_ns);
}

// Recycle the handle while the spinner is outside G. The new pthread runs with
// the same tag and an unchanged guest word, so only the stable ID distinguishes it.
static void exiting_owner(uint64_t arg) {
    atomic_store(&ready, 1);
    wait_for_waiter(0);
}
static void next_owner(uint64_t arg) {
    test_clock += 4000;
    wait_for_waiter(1);
    unlock(&word);
}
static void reuse_handle(uint64_t h) {
    uint32_t old = (uint32_t)h, next = create(next_owner, 0, 1);
    uint64_t r[32] = {0, (uintptr_t)&old, 1, (uint64_t)-1};
    assert(svc_thread(0x18, r) && !r[0]);
    pthread_mutex_lock(&G);   // in one step: between a close and a create the word would name no thread, which ArbitrateLock refuses
    thr_t *gone = g_h[old - 0x1000].obj, *t = g_h[next - 0x1000].obj;
    g_h[old - 0x1000].obj = t; t->handle = old; g_h[next - 0x1000].obj = gone; gone->handle = next;
    pthread_mutex_unlock(&G);
    close_thread(next);
    start(old);
    join(old);
}
static void owner_exit(void) {
    memcpy(before, g_lock_counts, sizeof before);
    atomic_store(&ready, 0);
    uint32_t h = create(exiting_owner, 0, 1);
    atomic_store(&word, h | WAITERS_BIT);
    start(h);
    while (!atomic_load(&ready)) sched_yield();
    uint32_t helper = create(reuse_handle, h, 2);
    start(helper);
    arbitrate(&word, h, main_tag);
    join(helper);
    assert(atomic_load(&word) == main_tag);
    assert(g_lock_counts[LS_STOPPED] == before[LS_STOPPED] + 1);
    assert(g_lock_counts[LS_SLEPT] == before[LS_SLEPT] + 1);
}

static uint64_t count;
static void contend(uint64_t arg) {
    uint32_t tag = cur()->handle;
    for (int i = 0; i < 20000; i++) {
        for (;;) {
            uint32_t v = 0;
            if (atomic_compare_exchange_strong(&word, &v, tag)) break;
            if (!(v & WAITERS_BIT) && !atomic_compare_exchange_strong(&word, &v, v | WAITERS_BIT)) continue;
            arbitrate(&word, v & ~WAITERS_BIT, tag);
            if ((atomic_load(&word) & ~WAITERS_BIT) == tag) break;
        }
        ++count;
        uint32_t mine = tag;
        if (!atomic_compare_exchange_strong(&word, &mine, 0)) unlock(&word);
    }
}
static void stress(uint64_t budget_ns) {
    g_lock_spin_ns = budget_ns;
    atomic_store(&word, 0);
    count = 0;
    uint32_t h[3];
    for (int i = 0; i < 3; i++) h[i] = create(contend, 0, i);
    for (int i = 0; i < 3; i++) start(h[i]);
    for (int i = 0; i < 3; i++) join(h[i]);
    assert(count == 60000 && !atomic_load(&word));
}

int main(void) {
    alarm(30);
    unsetenv("DM_LOCK_SPIN");
    main_tag = svc_thread_main_init();
    atomic_store(&test_clock, now_ns());
    assert(!g_lock_spin_stats && !g_lock_spin_ns);
    handoff(ON_QUEUE);
    setenv("DM_LOCK_SPIN", "0", 1);
    lock_spin_init();
    assert(g_lock_spin_stats && !g_lock_spin_ns);
    handoff(ON_QUEUE);
    setenv("DM_LOCK_SPIN", "1000", 1);
    lock_spin_init();
    assert(g_lock_spin_ns == 200000);
    setenv("DM_LOCK_SPIN", "50", 1);
    lock_spin_init();
    assert(g_lock_spin_ns == 50000);

    handoff(ON_SPIN);
    test_clock += 999999;
    handoff(ON_QUEUE);   // prompt SDK retry, then a fresh spin
    handoff(ON_SPIN);
    test_clock += 1000000;
    handoff(ON_SPIN);    // a later acquisition on the same word may spin again

    host_work = 1;
    for (int i = 0; i < 200; i++) { test_clock += 1000000; handoff(ON_SPIN); }
    host_work = 0;
    test_clock += 1000000;
    blocked = 1; handoff(ON_QUEUE); blocked = 0;
    handoff(AFTER_OWNER_STOPS);
    handoff(AFTER_TIMEOUT);
    owner_exit();

    atomic_store(&test_clock, 0);
    stress(2000000);
    stress(2000);
    stress(0);
    atomic_store(&test_clock, now_ns() + 10000000000ull);
    handoff(ON_QUEUE);   // close the ten-second counter interval
    puts("Lock spin, queue handoff, owner lifetime, retry expiry and three-way contention passed");
}
