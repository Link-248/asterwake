// A pause request drops the scheduler lock while its target is in host code.
// Let a resume or a close and thread exit finish in that interval.
#include "base/dm.h"
#include <assert.h>
#include <unistd.h>
static int pause_wait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
#define pthread_cond_timedwait pause_wait
#include "guest/hle_thread.c"
#undef pthread_cond_timedwait

static pthread_cond_t step = PTHREAD_COND_INITIALIZER;
static int waiting, resumed, quit, closing, in_exit;
static uint32_t handle;
static int pause_wait(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *dl) {
    (void)dl;
    assert(mu == &G && cv == &((thr_t *)h_peek(handle, O_THREAD))->pcv);
    assert(!resumed);   // the request has ended, no second signal can acknowledge it
    waiting = 1;
    pthread_cond_broadcast(&step);
    while (!resumed) pthread_cond_wait(&step, &G);
    if (closing) assert(g_all != cur());   // the target must live through this wait
    return 0;
}
static void activity(int pause) {
    uint64_t r[31] = {handle, pause};
    assert(svc_thread(0x32, r) && !r[0]);
}
static void *resume(void *arg) {
    thr_t self = {0};
    pthread_setspecific(g_keythr, &self);
    pthread_mutex_lock(&G);
    while (!waiting) pthread_cond_wait(&step, &G);
    pthread_mutex_unlock(&G);
    if (closing) {
        uint64_t r[31] = {handle};
        assert(svc_thread(0x16, r) && !r[0]);
        pthread_mutex_lock(&G);
        quit = 1;
        pthread_cond_broadcast(&step);
        pthread_mutex_unlock(&G);
        assert(!pthread_join(*(pthread_t *)arg, NULL));
    } else activity(0);
    pthread_mutex_lock(&G);
    resumed = 1;
    pthread_cond_broadcast(&step);
    pthread_mutex_unlock(&G);
    return NULL;
}
static void *target(void *arg) {
    thr_t *t = arg;
    pthread_setspecific(g_keythr, t);
    static uint64_t frame[100] = {42};   // keep the frame readable even after pthread_join
    if (in_exit) thr_svc_enter(frame, 0x8000);
    pthread_mutex_lock(&G);
    if (in_exit) { waiting = 1; pthread_cond_broadcast(&step); }
    while (!quit) pthread_cond_wait(&step, &G);
    pthread_mutex_unlock(&G);
    thread_exit(t);
    return NULL;
}
static void run(int close_during_pause, int pause_in_exit) {
    waiting = resumed = quit = 0;
    closing = close_during_pause;
    in_exit = pause_in_exit;
    thr_t *t = calloc(1, sizeof *t);
    wait_cv_init(&t->cv); wait_cv_init(&t->pcv);
    t->started = 1;
    pthread_t worker, resumer;
    pthread_mutex_lock(&G);
    handle = t->handle = h_new(O_THREAD, t);
    t->all = g_all; g_all = t;
    assert(!pthread_create(&worker, NULL, target, t));
    t->pt = worker;
    while (in_exit && !waiting) pthread_cond_wait(&step, &G);
    pthread_mutex_unlock(&G);
    if (!in_exit) assert(!pthread_create(&resumer, NULL, resume, &worker));
    activity(1);
    if (!in_exit) assert(!pthread_join(resumer, NULL));
    if (closing) { assert(g_all == cur()); return; }
    hz_ctx_t ctx;
    uint64_t get[31] = {(uint64_t)&ctx, handle};
    if (in_exit) assert(svc_thread(0x33, get) && !get[0] && ctx.r[0] == 42);
    pthread_mutex_lock(&G);
    if (!in_exit) assert(!t->paused && !t->pause_req);
    quit = 1;
    pthread_cond_broadcast(&step);
    pthread_mutex_unlock(&G);
    assert(!pthread_join(worker, NULL));
    get[0] = (uint64_t)&ctx;
    assert(svc_thread(0x33, get) && get[0] == R_BAD_STATE);
    uint64_t r[31] = {handle};
    assert(svc_thread(0x16, r) && !r[0]);
    assert(g_all == cur());
}
int main(void) {
    alarm(10);
    svc_thread_main_init();
    assert(!pthread_key_create(&g_key18, NULL));
    run(0, 0);
    run(1, 0);
    run(0, 1);
    puts("thread activity: resume, close and exit during a pause passed");
}
