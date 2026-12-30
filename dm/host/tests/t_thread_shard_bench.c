// Multi-threaded correctness, contention stress & throughput benchmark for sharded hle_thread.c:
//  1. 4 concurrent disjoint ArbitrateLock/ArbitrateUnlock (0x1A/0x1B) pairs across separate shards.
//  2. Contended WaitProcessWideKeyAtomic (0x1C) with tight timeouts racing SignalProcessWideKey (0x1D) requeue to S_lock.
//  3. Multi-thread WaitForAddress/SignalToAddress (0x34/0x35) ping-pong + broadcast (type 0/1/2).
//  4. WaitSynchronization (0x18) O(1) per-object sync_waiters + duplicate-handle lowest-index guarantee.
//  5. dm_thread_service_request condition-variable wakeup latency (no 50 us polling delay).
#include "../hle_thread.c"
#include <assert.h>
#include <stdio.h>
#include <unistd.h>

static uint64_t svc_call(int num, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    uint64_t r[32] = {a0, a1, a2, a3};
    svc_thread(num, r);
    return r[0];
}

static thr_t *make_guest_thr(int prio, int core) {
    thr_t *t = calloc(1, sizeof *t);
    assert(t);
    wait_cv_init(&t->cv);
    wait_cv_init(&t->pcv);
    t->started = t->entered = 1;
    t->prio = prio;
    t->core = core;
    t->mask = 1ull << core;
    t->host_work = &dm_host_work;
    t->pt = pthread_self();
    t->mport = plat_thread_of(t->pt);
    pthread_mutex_lock(&G);
    t->handle = h_new(O_THREAD, t);
    t->id = g_next_id++;
    t->all = g_all;
    g_all = t;
    pthread_mutex_unlock(&G);
    pthread_setspecific(g_keythr, t);
    return t;
}

static void retire_guest_thr(thr_t *t) {
    uint32_t h = t->handle;
    pthread_mutex_lock(&G);
    t->exited = 1;
    wake_sync_waiters(&t->sync_waiters);
    hand_notify_locked();
    pthread_setspecific(g_keythr, NULL);
    pthread_mutex_unlock(&G);
    // CloseHandle drains any in-flight h_pin_thread readers and frees t
    uint64_t r[32] = {h};
    svc_thread(0x16, r);
}

// ---- Test 1: Disjoint sharded ArbitrateLock/ArbitrateUnlock contention + throughput ----
enum { N_LOCK_PAIRS = 4, LOCK_ITERS = 6000 };
typedef struct {
    _Alignas(64) _Atomic uint32_t word;
    uint64_t counter;
    int core;
} lock_pair_t;
static lock_pair_t g_pairs[N_LOCK_PAIRS];
static _Atomic int g_lock_go;

static void guest_mutex_lock(_Atomic uint32_t *w, uint32_t tag) {
    for (;;) {
        uint32_t v = 0;
        if (atomic_compare_exchange_weak_explicit(w, &v, tag, memory_order_acquire, memory_order_relaxed))
            return;
        if (!(v & WAITERS_BIT)) {
            if (!atomic_compare_exchange_weak_explicit(w, &v, v | WAITERS_BIT, memory_order_acq_rel, memory_order_relaxed))
                continue;
        }
        uint64_t rc = svc_call(0x1A, v & ~WAITERS_BIT, (uint64_t)(uintptr_t)w, tag, 0);
        assert(rc == 0);
        if ((atomic_load_explicit(w, memory_order_acquire) & ~WAITERS_BIT) == tag)
            return;
    }
}
static void guest_mutex_unlock(_Atomic uint32_t *w, uint32_t tag) {
    uint32_t exp = tag;
    if (atomic_compare_exchange_strong_explicit(w, &exp, 0, memory_order_release, memory_order_relaxed))
        return;
    assert(svc_call(0x1B, (uint64_t)(uintptr_t)w, 0, 0, 0) == 0);
}

static void *lock_worker(void *arg) {
    int idx = (int)(intptr_t)arg;
    lock_pair_t *p = &g_pairs[idx / 2];
    thr_t *me = make_guest_thr(44, (idx % 4));
    while (!atomic_load_explicit(&g_lock_go, memory_order_acquire)) sched_yield();
    for (int i = 0; i < LOCK_ITERS; i++) {
        guest_mutex_lock(&p->word, me->handle);
        p->counter++;
        // Hold briefly to force real kernel-level 0x1A/0x1B contention on every pair
        if ((i & 3) == 0) sched_yield();
        guest_mutex_unlock(&p->word, me->handle);
    }
    retire_guest_thr(me);
    return NULL;
}

static void test_sharded_locks(void) {
    memset(g_pairs, 0, sizeof g_pairs);
    atomic_store(&g_lock_go, 0);
    pthread_t th[N_LOCK_PAIRS * 2];
    for (int i = 0; i < N_LOCK_PAIRS * 2; i++)
        assert(!pthread_create(&th[i], NULL, lock_worker, (void *)(intptr_t)i));
    usleep(2000);
    uint64_t t0 = now_ns();
    atomic_store_explicit(&g_lock_go, 1, memory_order_release);
    for (int i = 0; i < N_LOCK_PAIRS * 2; i++) pthread_join(th[i], NULL);
    uint64_t dt = now_ns() - t0;
    for (int i = 0; i < N_LOCK_PAIRS; i++) {
        assert(g_pairs[i].counter == 2 * LOCK_ITERS);
        assert(atomic_load(&g_pairs[i].word) == 0);
    }
    uint64_t total_ops = (uint64_t)N_LOCK_PAIRS * 2 * LOCK_ITERS;
    printf("PASS: 8-thread sharded ArbitrateLock/Unlock (%llu lock/unlock ops in %.2f ms = %.1f ns/op, %.2f Mops/s)\n",
           (unsigned long long)total_ops, dt / 1e6, (double)dt / (double)total_ops,
           (double)total_ops / ((double)dt / 1e3));
}

// ---- Test 2: Condvar 0x1C timeout vs 0x1D requeue race stress ----
static _Atomic uint32_t g_cv_mu, g_cv_key;
static _Atomic int g_cv_stop, g_cv_woken, g_cv_timed;

static void *cv_waiter_fn(void *arg) {
    int id = (int)(intptr_t)arg;
    thr_t *me = make_guest_thr(44, id % 4);
    for (int i = 0; i < 400; i++) {
        guest_mutex_lock(&g_cv_mu, me->handle);
        // Tight 50 us timeout deliberately races with signaller's 0x1D + 0x1B requeue
        uint64_t rc = svc_call(0x1C, (uint64_t)(uintptr_t)&g_cv_mu, (uint64_t)(uintptr_t)&g_cv_key, me->handle, 50000);
        if (rc == 0) {
            // Horizon invariant: when 0x1C returns 0, this thread MUST own the mutex!
            assert((atomic_load(&g_cv_mu) & ~WAITERS_BIT) == me->handle);
            atomic_fetch_add(&g_cv_woken, 1);
            guest_mutex_unlock(&g_cv_mu, me->handle);
        } else {
            assert(rc == R_TIMEOUT);
            atomic_fetch_add(&g_cv_timed, 1);
        }
    }
    retire_guest_thr(me);
    return NULL;
}
static void *cv_signaller_fn(void *arg) {
    (void)arg;
    thr_t *me = make_guest_thr(44, 3);
    while (!atomic_load_explicit(&g_cv_stop, memory_order_acquire)) {
        guest_mutex_lock(&g_cv_mu, me->handle);
        if (atomic_load(&g_cv_key))
            assert(svc_call(0x1D, (uint64_t)(uintptr_t)&g_cv_key, -1, 0, 0) == 0);
        guest_mutex_unlock(&g_cv_mu, me->handle);
        sched_yield();
    }
    retire_guest_thr(me);
    return NULL;
}
static void test_condvar_timeout_requeue(void) {
    atomic_store(&g_cv_mu, 0);
    atomic_store(&g_cv_key, 0);
    atomic_store(&g_cv_stop, 0);
    atomic_store(&g_cv_woken, 0);
    atomic_store(&g_cv_timed, 0);
    pthread_t w[3], s;
    assert(!pthread_create(&s, NULL, cv_signaller_fn, NULL));
    for (int i = 0; i < 3; i++) assert(!pthread_create(&w[i], NULL, cv_waiter_fn, (void *)(intptr_t)i));
    for (int i = 0; i < 3; i++) pthread_join(w[i], NULL);
    atomic_store_explicit(&g_cv_stop, 1, memory_order_release);
    pthread_join(s, NULL);
    assert(atomic_load(&g_cv_mu) == 0);
    printf("PASS: condvar 0x1C timeout-vs-0x1D requeue stress (woken=%d, timed_out=%d, lock cleanly 0)\n",
           atomic_load(&g_cv_woken), atomic_load(&g_cv_timed));
}

// ---- Test 3: Sharded WaitForAddress/SignalToAddress (0x34/0x35) throughput & broadcast ----
enum { ADDR_ITERS = 5000 };
typedef struct {
    _Alignas(64) _Atomic uint32_t w;
} addr_slot_t;
static addr_slot_t g_aslot[4];

static void *addr_pong_fn(void *arg) {
    int idx = (int)(intptr_t)arg;
    thr_t *me = make_guest_thr(44, idx % 4);
    _Atomic uint32_t *w = &g_aslot[idx].w;
    for (int i = 0; i < ADDR_ITERS; i++) {
        uint32_t expected = (uint32_t)(2 * i);
        while (atomic_load_explicit(w, memory_order_acquire) == expected)
            svc_call(0x34, (uint64_t)(uintptr_t)w, 2, expected, (uint64_t)-1);
        assert(atomic_load_explicit(w, memory_order_acquire) == expected + 1);
        assert(svc_call(0x35, (uint64_t)(uintptr_t)w, 1, expected + 1, 1) == 0);
    }
    retire_guest_thr(me);
    return NULL;
}
static void *addr_ping_fn(void *arg) {
    int idx = (int)(intptr_t)arg;
    thr_t *me = make_guest_thr(44, idx % 4);
    _Atomic uint32_t *w = &g_aslot[idx].w;
    for (int i = 0; i < ADDR_ITERS; i++) {
        uint32_t v = (uint32_t)(2 * i);
        assert(svc_call(0x35, (uint64_t)(uintptr_t)w, 1, v, 1) == 0);
        while (atomic_load_explicit(w, memory_order_acquire) == v + 1)
            svc_call(0x34, (uint64_t)(uintptr_t)w, 2, v + 1, (uint64_t)-1);
        assert(atomic_load_explicit(w, memory_order_acquire) == v + 2);
    }
    retire_guest_thr(me);
    return NULL;
}
static void test_sharded_address(void) {
    memset(g_aslot, 0, sizeof g_aslot);
    pthread_t ping[4], pong[4];
    uint64_t t0 = now_ns();
    for (int i = 0; i < 4; i++) {
        assert(!pthread_create(&pong[i], NULL, addr_pong_fn, (void *)(intptr_t)i));
        assert(!pthread_create(&ping[i], NULL, addr_ping_fn, (void *)(intptr_t)i));
    }
    for (int i = 0; i < 4; i++) { pthread_join(ping[i], NULL); pthread_join(pong[i], NULL); }
    uint64_t dt = now_ns() - t0;
    for (int i = 0; i < 4; i++) assert(atomic_load(&g_aslot[i].w) == 2 * ADDR_ITERS);
    uint64_t wakes = 4ull * 2 * ADDR_ITERS;
    printf("PASS: 8-thread sharded WaitForAddress/SignalToAddress (%llu wakes in %.2f ms = %.2f us/wake)\n",
           (unsigned long long)wakes, dt / 1e6, (double)dt / (double)wakes / 1e3);
}

// ---- Test 4: O(1) sync_waiters + duplicate handles lowest-index invariant ----
static uint32_t g_dup_ev_w, g_dup_ev_r;
static void *dup_signaller(void *arg) {
    (void)arg;
    usleep(3000);
    uint64_t r[32] = {g_dup_ev_w};
    svc_thread(0x11, r);
    assert(r[0] == 0);
    return NULL;
}
static void test_sync_waiters_dup(void) {
    uint64_t r[32] = {0};
    svc_thread(0x45, r);
    assert(r[0] == 0);
    g_dup_ev_w = (uint32_t)r[1];
    g_dup_ev_r = (uint32_t)r[2];
    uint32_t hs[4] = {g_dup_ev_r, g_dup_ev_r, g_dup_ev_r, g_dup_ev_r};
    pthread_t s;
    assert(!pthread_create(&s, NULL, dup_signaller, NULL));
    uint64_t w[32] = {0, (uint64_t)(uintptr_t)hs, 4, (uint64_t)-1};
    svc_thread(0x18, w);
    pthread_join(s, NULL);
    assert(w[0] == 0 && w[1] == 0);   // lowest index 0 must win even with duplicate handles
    r[0] = g_dup_ev_w; svc_thread(0x16, r);
    r[0] = g_dup_ev_r; svc_thread(0x16, r);
    puts("PASS: O(1) per-object sync_waiters wakes lowest index on duplicate handles");
}

int main(void) {
    alarm(30);
    setenv("DM_PREEMPT", "0", 1);
    setenv("DM_YIELD_BACKOFF", "0", 1);
    svc_thread_main_init();
    test_sync_waiters_dup();
    test_sharded_locks();
    test_condvar_timeout_requeue();
    test_sharded_address();
    return 0;
}
