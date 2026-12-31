// Delay the return from a registered kernel wait until the other thread has
// finished its SVCs. The waiter still releases G and receives the real wake.
#include "base/dm.h"
#include <assert.h>
#include <unistd.h>
static int held_wait(pthread_cond_t *, pthread_mutex_t *);
#define pthread_cond_wait held_wait
#include "guest/hle_thread.c"
#undef pthread_cond_wait

static pthread_cond_t step = PTHREAD_COND_INITIALIZER;
static int registered, done;
static uint32_t waiter, writer, reader, other;
static int held_wait(pthread_cond_t *cv, pthread_mutex_t *mu) {
    if (mu != &G || cv != &cur()->cv) return pthread_cond_wait(cv, mu);
    registered = 1;
    pthread_cond_signal(&step);
    int rc = pthread_cond_wait(cv, mu);
    while (!done) pthread_cond_wait(&step, mu);
    return rc;
}
static void call(int num, uint32_t h) {
    uint64_t r[31] = {h};
    assert(svc_thread(num, r) && !r[0]);
}
enum { CLEAR, REUSE, REPLACE };
static void *signal_clear(void *arg) {
    int mode = (int)(uintptr_t)arg;
    pthread_mutex_lock(&G);
    while (!registered) pthread_cond_wait(&step, &G);
    pthread_mutex_unlock(&G);
    if (mode != CLEAR) {
        call(0x16, reader);
        other = hle_new_event(NULL);
        assert(other != reader && h_index(other) == h_index(reader));
        if (mode == REPLACE) {
            // Even if a new event has both a new write end and the old
            // reader's slot, its signal cannot finish the original wait.
            call(0x16, other);
            call(0x16, writer);
            other = hle_new_event(&writer);
            assert(other != reader && h_index(other) == h_index(reader));
        }
    }
    call(0x11, writer);
    if (mode == CLEAR) call(0x12, writer);
    call(0x19, waiter);  // too late to cancel this wait, applies to the next
    pthread_mutex_lock(&G);
    done = 1;
    pthread_cond_signal(&step);
    pthread_mutex_unlock(&G);
    return NULL;
}
static void run(int mode) {
    registered = done = 0;
    reader = hle_new_event(&writer);
    uint32_t hs[] = {H_CUR_THREAD, reader, reader};
    pthread_t th;
    assert(!pthread_create(&th, NULL, signal_clear, (void *)(uintptr_t)mode));
    uint64_t r[31] = {0, (uintptr_t)hs, 3, UINT64_MAX};
    assert(svc_thread(0x18, r));
    assert(!pthread_join(th, NULL));
    if (mode == REPLACE) assert(r[0] == R_CANCELLED);
    else {
        assert(r[0] == 0 && r[1] == 1);
        hs[1] = hs[2] = mode == CLEAR ? reader : other;
        r[1] = (uintptr_t)hs;
        assert(svc_thread(0x18, r) && r[0] == R_CANCELLED);
    }
    call(0x16, mode == CLEAR ? reader : other);
    call(0x16, writer);
}
int main(void) {
    alarm(10);
    waiter = svc_thread_main_init();
    run(CLEAR);
    run(REUSE);
    run(REPLACE);
    puts("synchronization: clear, cancel and handle reuse passed");
}
