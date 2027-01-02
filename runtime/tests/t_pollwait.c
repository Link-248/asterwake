// Short timed waits as polls, through real thread SVCs on one guest thread.
// Drive the run/gap clock explicitly: a CI deschedule longer than SPIN_GAP_NS
// legitimately resets the run, so 20 ms of wall time need not include a backoff.
// Host wait deadlines still use the real clock and pthread timed waits.
#include "base/dm.h"
#include <assert.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

static _Atomic uint64_t poll_clock;
static uint64_t test_now_ns(void) { return atomic_load(&poll_clock); }
static _Thread_local struct timespec wait_start;
static int test_clock_gettime(clockid_t clock, struct timespec *ts) {
    int r = clock_gettime(clock, ts);
    if (!r && (clock == CLOCK_REALTIME || clock == CLOCK_MONOTONIC)) wait_start = *ts;   // the wait's clock (WAIT_CLOCK: monotonic on Android); its deadline is the last reading before the timed wait
    return r;
}
static int signal_wait, waiter_ready;   // signal_wait is set before starting the signaller; waiter_ready is protected by G
static pthread_cond_t ready_cv = PTHREAD_COND_INITIALIZER;
static int test_timedwait(pthread_cond_t *cv, pthread_mutex_t *mutex, const struct timespec *deadline) {
    if (!signal_wait) return pthread_cond_timedwait(cv, mutex, deadline);
    int64_t ns = (deadline->tv_sec - wait_start.tv_sec) * 1000000000ll + deadline->tv_nsec - wait_start.tv_nsec;
    assert(ns == 250000);   // the production wait must have been lengthened, not merely counted as a backoff
    waiter_ready = 1; pthread_cond_signal(&ready_cv);
    // Only the signal case has no OS timeout: the signaller must run after this
    // waiter releases G, even when CI takes longer than 250 us to schedule it.
    // The real condition wait and SignalProcessWideKey still perform the wake.
    return pthread_cond_wait(cv, mutex);
}
static int record_sleep;
static uint64_t requested_sleep_ns, wake_late_ns;
static int test_nanosleep(const struct timespec *req, struct timespec *remaining) {
    if (!record_sleep) return nanosleep(req, remaining);
    uint64_t ns = (uint64_t)req->tv_sec * 1000000000 + req->tv_nsec;
    requested_sleep_ns += ns;
    atomic_fetch_add(&poll_clock, ns + wake_late_ns);
    wake_late_ns = 0;
    return 0;
}

#define nanosleep test_nanosleep
#define now_ns test_now_ns
#define clock_gettime test_clock_gettime
#define pthread_cond_timedwait test_timedwait
#include "guest/hle_thread.c"
#undef now_ns
#undef nanosleep
#undef clock_gettime
#undef pthread_cond_timedwait

static _Atomic uint32_t mutex_word, condition_key;
static uint32_t me_handle;
static uint64_t backoffs(void) { thr_t *me = pthread_getspecific(g_keythr); assert(me); return me->nbackoff; }
// One condition variable wait as the SDK's TimedWait makes it: take the lock in user mode, wait (the timeout releases it without taking it back)
static int64_t cv_wait(int64_t ns) {
    atomic_store(&mutex_word, me_handle);
    uint64_t r[32] = {(uint64_t)&mutex_word, (uint64_t)&condition_key, me_handle, (uint64_t)ns};
    svc_thread(0x1C, r);
    int64_t result = (int64_t)r[0];
    if (!result) {
        assert(atomic_load(&mutex_word) == me_handle);   // a signalled waiter owns the lock again
    }
    return result;
}
static void poll_step(int64_t wait_ns, int sleep_too, uint32_t event) {
    if (event) { uint64_t r[32] = {0, (uint64_t)&event, 1, (uint64_t)wait_ns}; svc_thread(0x18, r); assert(r[0] == R_TIMEOUT); }
    else assert(cv_wait(wait_ns) == R_TIMEOUT);
    if (sleep_too) { uint64_t r[32] = {1000}; svc_thread(0x0B, r); }
}
static void poll_run(int64_t wait_ns, int sleep_too, uint32_t event) {
    atomic_fetch_add(&poll_clock, 30000);   // guest work ends the previous run
    uint64_t b0 = backoffs();
    for (int i = 0; i < 200; i++) {   // 0 through 1.99 ms: no backoff yet
        poll_step(wait_ns, sleep_too, event);
        assert(backoffs() == b0);
        atomic_fetch_add(&poll_clock, 10000);
    }
    poll_step(wait_ns, sleep_too, event);   // exactly 2 ms: the wait (and any yield) backs off
    assert(backoffs() == b0 + 1 + sleep_too);
}
static void *signaller(void *unused) {
    (void)unused;
    pthread_mutex_lock(&G);
    while (!waiter_ready) pthread_cond_wait(&ready_cv, &G);
    assert(g_wait && g_wait->wkind == 2 && g_wait->wkey == (uint64_t)&condition_key);
    pthread_mutex_unlock(&G);
    uint64_t r[32] = {(uint64_t)&condition_key, 1}; svc_thread(0x1D, r);
    return NULL;
}
// A worker that stays asleep uses up the release budget. The final step and the
// time to leave the SVC must both fit, even if a host sleep returned late.
static void release_budget(void) {
    record_sleep = 1;
    for (int late = 0; late <= 7000; late += 7000) {
        uint64_t start = test_now_ns() + 16000000;
        atomic_store(&poll_clock, start);
        _Atomic uint64_t *at = sleeper_enter(start + 100000);
        assert(at);
        wake_late_ns = late;
        dm_guest_sleepers_pass();
        assert(test_now_ns() == start + 1000000);
        dm_guest_sleepers_pass();
        assert(test_now_ns() == start + 1000000);
        sleeper_leave(at);
    }
    record_sleep = 0;
    puts("PASS: a release requests no sleep beyond the shared 1 ms budget");
}
int main(void) {
    alarm(20);
    me_handle = svc_thread_main_init();
    record_sleep = 1;
    uint64_t short_sleep[32] = {20000};
    assert(svc_thread(0x0B, short_sleep));
    record_sleep = 0;
    assert(requested_sleep_ns == 20000);
    puts("PASS: a 20 us SleepThread issues its first host sleep");
    poll_run(500, 0, 0);
    puts("PASS: 500 ns condition variable waits back off at 2 ms, not before");
    {   // the state dump's SVC history (svc_thread): the last call is the timed-out WaitProcessWideKeyAtomic with its arguments
        thr_t *me = pthread_getspecific(g_keythr); unsigned k = (me->nhist - 1) & 7;
        assert(me->nhist >= 201 && me->hist[k].svc == 0x1C && me->hist[k].res == R_TIMEOUT && me->hist[k].a0 == (uint64_t)&mutex_word && me->hist[k].a1 == (uint64_t)&condition_key && me->hist[k].n == 0);
        puts("PASS: the SVC history keeps the last wait, its arguments and its result");
    }
    poll_run(30, 1, 0);
    puts("PASS: 30 ns waits between 1 us sleeps back off at 2 ms, not before");
    uint64_t r[32] = {0}; svc_thread(0x45, r); assert(r[0] == 0); uint32_t ev_w = (uint32_t)r[1], ev_r = (uint32_t)r[2];
    poll_run(30, 1, ev_r);
    puts("PASS: the same with WaitSynchronization");

    uint64_t b0 = backoffs();
    atomic_fetch_add(&poll_clock, 20000); poll_step(500, 0, 0);
    assert(backoffs() == b0 + 1);
    for (int i = 0; i < 200; i++) { atomic_fetch_add(&poll_clock, 20001); poll_step(500, 0, 0); }
    assert(backoffs() == b0 + 1);
    puts("PASS: a 20 us gap keeps the run; longer gaps reset it");

    poll_run(500, 0, 0);
    b0 = backoffs();
    r[0] = 0; r[1] = me_handle; svc_thread(0x0C, r); assert(r[0] == 0);
    poll_step(500, 0, 0); assert(backoffs() == b0);
    puts("PASS: an intervening non-poll SVC resets the run");

    poll_run(500, 0, 0);
    b0 = backoffs();
    signal_wait = 1;
    pthread_t s; assert(!pthread_create(&s, NULL, signaller, NULL));
    assert(cv_wait(500) == 0);
    assert(!pthread_join(s, NULL)); signal_wait = 0;
    assert(backoffs() == b0 + 1);
    poll_step(500, 0, 0); assert(backoffs() == b0 + 1);
    puts("PASS: a lengthened wait returns at the signal and the next poll starts a new run");
    {   // timeout 0: WaitForAddress (wait if equal) and WaitSynchronization
        static uint32_t word[4]; uint64_t slept; int64_t last = 0;
        #define ZERO(a, x20, gap) do { uint64_t q[32] = {(uint64_t)(a), 2, 0, 0}; q[20] = (x20); atomic_fetch_add(&poll_clock, (gap)); svc_thread(0x34, q); last = (int64_t)q[0]; } while (0)
        record_sleep = 1; requested_sleep_ns = 0; b0 = backoffs();
        ZERO(word, 0, 30000);
        for (int i = 0; i < 1999; i++) ZERO(word, 0, 1000);
        assert(last == R_TIMEOUT && backoffs() == b0 && !requested_sleep_ns);
        ZERO(word, 0, 1000);
        assert(last == R_TIMEOUT && backoffs() == b0 + 1 && requested_sleep_ns == 250000);
        puts("PASS: zero-timeout polls that keep timing out sleep from 2 ms on, not before");
        slept = requested_sleep_ns; word[0] = 1; ZERO(word, 0, 1000); word[0] = 0;
        assert(last == R_BAD_STATE && requested_sleep_ns == slept); ZERO(word, 0, 1000); assert(requested_sleep_ns == slept);
        puts("PASS: a poll that finds its value changed answers at once and ends the run");
        for (int i = 0; i < 5000; i++) ZERO(word, i, 1000);
        for (int i = 0; i < 5000; i++) ZERO(&word[i & 3], 0, 1000);
        for (int i = 0; i < 5000; i++) ZERO(word, 0, 2001);
        assert(requested_sleep_ns == slept);
        puts("PASS: a loop that moves on, polls several objects in turn or works between its polls never sleeps");
        for (int i = 0; i < 2100; i++) { atomic_fetch_add(&poll_clock, 1000); poll_step(0, 0, ev_r); }
        assert(requested_sleep_ns > slept); slept = requested_sleep_ns;
        r[0] = ev_w; svc_thread(0x11, r);
        for (int i = 0; i < 2100; i++) { uint64_t q[32] = {0, (uint64_t)&ev_r, 1, 0}; atomic_fetch_add(&poll_clock, 1000); svc_thread(0x18, q); assert(!q[0]); }
        assert(requested_sleep_ns == slept); record_sleep = 0;
        puts("PASS: the same with WaitSynchronization, and a signalled event is taken at once every time");
    }
    r[0] = ev_w; svc_thread(0x16, r); r[0] = ev_r; svc_thread(0x16, r);
    release_budget();
#ifdef __ANDROID__
    {   // a thread's wait condition variable keeps its deadline on the monotonic clock (WAIT_CLOCK): one on the wall clock would take this deadline, the
        // monotonic clock's now + 50 ms, for one long past (the wall clock is decades ahead) and return at once; a clock set back would leave it asleep instead
        thr_t *me = pthread_getspecific(g_keythr); assert(me);
        struct timespec dl, a, b; clock_gettime(CLOCK_MONOTONIC, &dl); a = dl; dl.tv_nsec += 50000000; if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
        pthread_mutex_lock(&G); int rc; do rc = pthread_cond_timedwait(&me->cv, &G, &dl); while (rc == 0); pthread_mutex_unlock(&G);
        clock_gettime(CLOCK_MONOTONIC, &b);
        int64_t waited = (b.tv_sec - a.tv_sec) * 1000000000ll + b.tv_nsec - a.tv_nsec;
        assert(rc == ETIMEDOUT && waited >= 45000000 && waited < 2000000000);
        puts("PASS: a thread's wait deadline is on the monotonic clock");
    }
#endif
    return 0;
}
