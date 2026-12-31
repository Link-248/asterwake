// How far apart a game's equal-priority workers start, one pinned to each Switch core, when one of them wakes the others. On a console a thread woken on a free core runs within
// microseconds; here the phone's scheduler may queue it behind another for milliseconds (docs/reference/threads.md, "Workers on different cores start milliseconds apart").
// Worker 0 wakes the others one after another with SignalToAddress. A check fails on a lost wake (it hangs) or a wrong list of pinned threads; the times are printed, not judged.
//   t_wake_order [rounds] [busy threads] [lanes] [mask of the busy threads' cores]     lanes as DM_VK_AFF_LANES (Android): 765432 = worker 0 on cpu 7 alone ...
// For an Android device: make GAME=<id> NDK_CC=<ndk clang> wakeorder-android, then adb push build/t_wake_order_arm64 /data/local/tmp/
#define _GNU_SOURCE
#include "guest/hle_thread.c"
#include <assert.h>
#include <stdio.h>
#ifdef __ANDROID__
#include "t_wake_order_android.h"
#endif

enum { NW = 6, JOB_NS = 900000 };
static thr_t w[NW];
static _Atomic uint32_t word[NW];
static _Atomic int done, quit;
static _Atomic uint64_t t_go, t_signalled, t_start[NW];

static void spin(uint64_t ns) { uint64_t end = now_ns() + ns; while (now_ns() < end) { } }
static uint64_t call(int num, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { uint64_t r[32] = {a, b, c, d}; svc_thread(num, r); return r[0]; }
static void sleep_on(int i) { while (!atomic_load(&word[i])) call(0x34, (uint64_t)&word[i], 2, 0, (uint64_t)-1); atomic_store(&word[i], 0); }
static void wake_up(int i) { assert(!call(0x35, (uint64_t)&word[i], 1, 0, 1)); }
static void place(int tid, unsigned mask) {   // 0: left alone
#ifdef __ANDROID__
    cpu_set_t s; CPU_ZERO(&s); for (int c = 0; c < 32; c++) if (mask >> c & 1) CPU_SET(c, &s);
    if (mask && sched_setaffinity(tid, sizeof s, &s)) perror("sched_setaffinity");
#else
    (void)tid; (void)mask;
#endif
}
static void enter(thr_t *t, int core) {
    wait_cv_init(&t->cv); wait_cv_init(&t->pcv);
    t->started = t->entered = 1; t->prio = 44; t->core = core; t->mask = 1ull << core; t->host_work = &dm_host_work; t->pt = pthread_self(); t->mport = plat_thread_of(t->pt);
    pthread_mutex_lock(&G); t->handle = h_new(O_THREAD, t); t->id = g_next_id++; t->all = g_all; g_all = t; pthread_mutex_unlock(&G);
    pthread_setspecific(g_keythr, t);
}
static void *worker(void *arg) {
    int i = (int)(intptr_t)arg; enter(&w[i], i); plat_qos_set_self(PLAT_QOS_USER_INTERACTIVE);
    atomic_fetch_add(&done, 1);
    for (;;) {
        sleep_on(i);
        if (atomic_load(&quit)) return NULL;
        if (!i) { atomic_store(&t_go, now_ns()); for (int k = 1; k < NW; k++) wake_up(k); atomic_store(&t_signalled, now_ns()); }
        atomic_store(&t_start[i], now_ns());
        spin(JOB_NS);
        atomic_fetch_add(&done, 1);
    }
}
static void *busy(void *arg) { place(0, (unsigned)(uintptr_t)arg); while (!atomic_load(&quit)) { spin(3000000); usleep(1000); } return NULL; }
static int by_value(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static void line(const char *what, double *v, int n) { qsort(v, (size_t)n, sizeof *v, by_value); printf("  %-44s median %7.1f  p90 %7.1f  p99 %7.1f  max %8.1f us\n", what, v[n / 2], v[n * 9 / 10], v[n * 99 / 100], v[n - 1]); }

// The [longframe] line's "ended by" text (gw_watch_begin): the thread that ends the presenting thread's waits first computes for 40 ms, then sleeps for 40 ms.
// Independent of how busy the machine is: the waker starts once the other thread is in its wait, computes for 40 ms of its own processor time, and lives until the last text is read (of an ended thread nothing is said)
static _Atomic uint32_t told, asked, never; static _Atomic int read_all;
static uint64_t own_cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
static int in_wait(const thr_t *t) { pthread_mutex_lock(&G); int k = t->wkind == 3; pthread_mutex_unlock(&G); return k; }
static void *waker(void *arg) {
    static thr_t me; enter(&me, 1);
    for (int i = 0; i < 3; i++) {
        while (!atomic_load(&asked)) usleep(100);
        atomic_store(&asked, 0);
        while (!in_wait(arg)) usleep(100);
        if (i < 2) { uint64_t end = own_cpu_ns() + 40000000; while (own_cpu_ns() < end) { } } else call(0x34, (uint64_t)&never, 2, 0, 40000000);
        assert(!call(0x35, (uint64_t)&told, 1, 0, 1));   // 0 -> 1 and wake
    }
    while (!atomic_load(&read_all)) usleep(100);
    return NULL;
}
static void check_waker_text(void) {
    pthread_t th; uint64_t a, b, c, d; char what[340]; double cpu = 0, blk = 0, lng = 0, rest = 0;
    assert(dm_guest_wait_take(&a, &b, &c, &d, what, sizeof what));   // from here on this thread's waits are watched
    assert(!pthread_create(&th, NULL, waker, pthread_getspecific(g_keythr)));
    for (int i = 0; i < 3; i++) {
        atomic_store(&asked, 1);
        while (!atomic_load(&told)) call(0x34, (uint64_t)&told, 2, 0, (uint64_t)-1);
        atomic_store(&told, 0);
        assert(dm_guest_wait_take(&a, &b, &c, &d, what, sizeof what));
        const char *m = strstr(what, "meanwhile"); unsigned by = 0;
        if (!i) { assert(!m); continue; }   // its waker was not known yet
        printf("  %s\n", what);
        assert(m && sscanf(m, "meanwhile on a core %lf, blocked %lf (longest %lf, ended by %x), neither %lf", &cpu, &blk, &lng, &by, &rest) == 5);
        assert(i == 1 ? cpu >= 39 && blk < 0.1 : cpu < 10 && blk >= 39 && lng >= 39);
    }
    atomic_store(&read_all, 1);
    pthread_join(th, NULL);
}

int main(int argc, char **argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 200, load = argc > 2 ? atoi(argv[2]) : 0;
    const char *lanes = argc > 3 ? argv[3] : "0"; unsigned rest = argc > 4 ? (unsigned)strtoul(argv[4], NULL, 0) : 0;
    assert(rounds > 0 && load >= 0);
    pthread_key_create(&g_keythr, NULL);
    pthread_t th[NW], *lt = calloc((size_t)load + 1, sizeof *lt);
    static thr_t me; enter(&me, 0); me.mask = 0x3f;   // allowed on every core: not in the list of pinned threads
    for (long i = 0; i < NW; i++) assert(!pthread_create(&th[i], NULL, worker, (void *)i));
    for (int i = 0; i < load; i++) assert(!pthread_create(&lt[i], NULL, busy, (void *)(uintptr_t)rest));
    while (atomic_load(&done) < NW) usleep(100);
    int tid[NW + 1], core[NW + 1], prio[NW + 1], n = dm_guest_pinned(tid, core, prio, NW + 1), seen = 0;
    for (int i = 0; i < n; i++) { seen |= 1 << core[i]; if (lanes[0] != '0' && core[i] < (int)strlen(lanes)) place(tid[i], 1u << (lanes[core[i]] - '0')); }
    assert(n == NW && seen == 0x3f);
    check_waker_text();
    double *sig = calloc((size_t)rounds, 8), *last = calloc((size_t)rounds, 8);
    for (int r = 0; r < rounds; r++) {
        atomic_store(&done, 0); usleep(500);
        wake_up(0);
        while (atomic_load(&done) < NW) usleep(50);
        double t0 = (double)atomic_load(&t_go), l = 0; sig[r] = ((double)atomic_load(&t_signalled) - t0) / 1e3;
        for (int i = 1; i < NW; i++) { double d = ((double)atomic_load(&t_start[i]) - t0) / 1e3; if (d > l) l = d; }
        last[r] = l;
    }
    atomic_store(&quit, 1); for (int i = 0; i < NW; i++) wake_up(i);
    for (int i = 0; i < NW; i++) pthread_join(th[i], NULL);
    for (int i = 0; i < load; i++) pthread_join(lt[i], NULL);
    int late = 0; for (int r = 0; r < rounds; r++) late += last[r] > 1000;
    printf("wake order: %d rounds, %d busy threads (cores %#x), lanes %s: a worker more than 1 ms late in %.1f %%\n", rounds, load, rest, lanes, 100.0 * late / rounds);
    line("the waker's five wakes", sig, rounds); line("until the last woken worker runs", last, rounds);
    return 0;
}
