// Horizon kernel waits, from the public libmesosphere sources:
// svc/kern_svc_synchronization.cpp, KSynchronizationObject::Wait / NotifyAvailable,
// KThread::WaitCancel and KReadableEvent::Signal / Clear. An SDK auto-clear
// event is a different object. Test the actual SVCs, including thread exit.
#include "base/dm.h"
#include <assert.h>
#include <stdatomic.h>

static _Atomic uint64_t clock_ns;
static int dispatch(pthread_cond_t *, pthread_mutex_t *);
#define guest_ns() atomic_load(&clock_ns)
#define dm_detclock_enabled() 1
#define pthread_cond_wait dispatch
#include "guest/hle_thread.c"
#undef pthread_cond_wait
#undef dm_detclock_enabled
#undef guest_ns

enum { A, B, CHILD, OTHER, OBJECTS };
enum { IDLE = -2, WAITING, OK, BAD = 0xe401, TIMEOUT = 0xea01, CANCELLED = 0xec01 };
enum { ORDERS = 8192, TICK = 1000000 };
static uint32_t seed = 0x17c10ced;
static unsigned draw(unsigned n) {
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    return seed % n;
}
static int order, step, steps, blocked, expired, delivered, cancelled;
static int ready[OBJECTS], current;
static uint32_t reader[OBJECTS], writer[OBJECTS];
typedef struct {
    int n, timeout, objects[64], result, index, pending;   // model
    uint32_t handles[64];
    thr_t *t; pthread_t pt;
    int registered, release, returned, quit, got, which;
} job_t;
static job_t jobs[2];

// Resolve the entire list first. A ready object wins over a poll, a poll
// over pending cancellation. Once asleep the first notification wins, for
// all waiters on that object, even after a clear or handle replacement.
static void begin(job_t *j) {
    for (int i = 0; i < j->n; i++) if (!reader[j->objects[i]]) { j->result = BAD; return; }
    for (int i = 0; i < j->n; i++) if (ready[j->objects[i]]) { j->result = OK; j->index = i; return; }
    if (!j->timeout) j->result = TIMEOUT;
    else if (j->pending) { j->pending = 0; j->result = CANCELLED; }
    else { j->result = WAITING; blocked++; }
}
static void notify(int obj) {
    ready[obj] = 1;
    for (job_t *j = jobs; j < jobs + 2; j++) if (j->result == WAITING)
        for (int i = 0; i < j->n; i++) if (j->objects[i] == obj) {
            j->result = OK; j->index = i; delivered++; break;
        }
}
static void call(int num, uint32_t h) {
    uint64_t r[31] = {h};
    assert(svc_thread(num, r) && !r[0]);
}
static void cancel(job_t *j) {
    if (j->result == WAITING) { j->result = CANCELLED; cancelled++; }
    else j->pending = 1;
    call(0x19, j->t->handle);
}
static void tick(void) {
    for (job_t *j = jobs; j < jobs + 2; j++) if (j->result == WAITING && j->timeout > 0) {
        j->result = TIMEOUT; expired++;
    }
    atomic_fetch_add(&clock_ns, TICK);
    dm_guest_clock_advanced();
}

// The scheduler can leave a woken pthread off the CPU for several more
// operations. Never fake the wake, timeout or return from WaitSynchronization.
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static _Thread_local job_t *self;
static int dispatch(pthread_cond_t *cv, pthread_mutex_t *mu) {
    assert(self && mu == &G && cv == &self->t->cv);
    self->registered = 1;
    pthread_cond_broadcast(&changed);
    int rc = pthread_cond_wait(cv, mu);
    while (self->t->woke && !self->release) pthread_cond_wait(&changed, mu);
    return rc;
}
static thr_t *thread(void) {
    thr_t *t = calloc(1, sizeof *t);
    wait_cv_init(&t->cv); wait_cv_init(&t->pcv);
    t->started = 1; t->prio = 44; t->mask = 7;
    pthread_mutex_lock(&G);
    t->handle = h_new(O_THREAD, t); t->all = g_all; g_all = t;
    pthread_mutex_unlock(&G);
    return t;
}
static void *finish(void *arg) {
    pthread_setspecific(g_keythr, arg);
    call(0x0a, 0);
    abort();
}
static void *waiter(void *arg) {
    job_t *j = self = arg;
    pthread_setspecific(g_keythr, j->t);
    uint64_t r[31] = {0, (uintptr_t)j->handles, j->n, j->timeout};
    assert(svc_thread(0x18, r));
    pthread_mutex_lock(&G);
    j->got = r[0]; j->which = r[1]; j->returned = 1;
    pthread_cond_broadcast(&changed);
    while (!j->quit) pthread_cond_wait(&changed, &G);
    pthread_mutex_unlock(&G);
    return finish(j->t);
}
static void start(job_t *j) {
    j->n = draw(32) ? 1 + draw(4) : (draw(2) ? 64 : 0);
    j->timeout = draw(8) ? (draw(2) ? TICK : -1) : 0;
    for (int i = 0; i < j->n; i++) {
        int obj = draw(3);
        j->objects[i] = obj == A ? current : obj;
        j->handles[i] = reader[j->objects[i]];
    }
    begin(j);
    assert(!pthread_create(&j->pt, NULL, waiter, j));
}
static void release(job_t *j) {
    pthread_mutex_lock(&G);
    j->release = 1;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&G);
}
static void check(void) {
    steps++;
    pthread_mutex_lock(&G);
    for (job_t *j = jobs; j < jobs + 2; j++) {
        if (j->result != IDLE) {
            while (!j->registered && !j->returned) pthread_cond_wait(&changed, &G);
            if (j->result == TIMEOUT || (j->release && j->result != WAITING))
                while (!j->returned) pthread_cond_wait(&changed, &G);
        }
        if ((j->t->wkind == 4) != (j->result == WAITING) || j->t->cancel != j->pending ||
            (j->returned && (j->got != j->result || (j->got == OK && j->which != j->index)))) {
            fprintf(stderr, "order %d step %d waiter %td: expected %#x index %d pending %d; waiting %d returned %d got %#x index %d pending %d\n",
                    order, step, j - jobs, j->result, j->index, j->pending, j->t->wkind, j->returned, j->got, j->which, j->t->cancel);
            abort();
        }
    }
    pthread_mutex_unlock(&G);
    for (int i = 0; i < OBJECTS; i++) if (reader[i]) {
        uint64_t r[31] = {0, (uintptr_t)&reader[i], 1, 0};
        assert(svc_thread(0x18, r) && r[0] == (ready[i] ? OK : TIMEOUT));
    }
}

static void run(void) {
    memset(jobs, 0, sizeof jobs);
    memset(ready, 0, sizeof ready);
    current = A;
    reader[A] = hle_new_event(&writer[A]);
    reader[B] = hle_new_event(&writer[B]);
    reader[OTHER] = 0;
    thr_t *child = thread();
    reader[CHILD] = child->handle;
    for (int k = 0; k < 2; k++) { jobs[k].t = thread(); jobs[k].result = IDLE; }
    enum { START0, START1, SIGNAL_A, SIGNAL_B, SIGNAL_CURRENT, CLEAR_A, CLEAR_B, REPLACE, EXIT, CLOSE, CLOCK, CANCEL0, CANCEL1, RUN, OPS };
    int ops[OPS];
    for (int i = 0; i < OPS; i++) { int k = draw(i + 1); if (i != k) ops[i] = ops[k]; ops[k] = i; }
    for (step = 0; step < OPS; step++) {
        int op = ops[step];
        switch (op) {
        case START0: case START1: start(&jobs[op - START0]); break;
        case SIGNAL_A: case SIGNAL_B: case SIGNAL_CURRENT: {
            int i = op == SIGNAL_CURRENT ? current : op - SIGNAL_A;
            call(0x11, writer[i]); notify(i); break;
        }
        case CLEAR_A: case CLEAR_B: {
            int i = op == CLEAR_A ? current : B;
            call(0x12, draw(2) ? reader[i] : writer[i]); ready[i] = 0; break;
        }
        case REPLACE:
            call(0x16, reader[A]);
            current = OTHER; reader[OTHER] = hle_new_event(&writer[OTHER]);
            assert(reader[OTHER] != reader[A] && h_index(reader[OTHER]) == h_index(reader[A]));
            reader[A] = 0; break;
        case EXIT: {
            pthread_t pt;
            assert(!pthread_create(&pt, NULL, finish, child));
            assert(!pthread_join(pt, NULL));
            notify(CHILD); break;
        }
        case CLOSE: call(0x16, reader[CHILD]); reader[CHILD] = 0; break;
        case CLOCK: tick(); break;
        case CANCEL0: case CANCEL1: cancel(&jobs[op - CANCEL0]); break;
        case RUN: release(&jobs[draw(2)]); break;
        }
        check();
    }
    tick(); check();
    for (int k = 0; k < 2; k++) {
        job_t *j = &jobs[k];
        if (j->result == WAITING) { cancel(j); check(); }
        release(j); check();
    }
    for (int k = 0; k < 2; k++) {
        job_t *j = &jobs[k];
        pthread_mutex_lock(&G); j->quit = 1; pthread_cond_broadcast(&changed); pthread_mutex_unlock(&G);
        assert(!pthread_join(j->pt, NULL));
        call(0x16, j->t->handle);
    }
    for (int i = 0; i < OBJECTS; i++) {
        if (reader[i]) call(0x16, reader[i]);
        if (writer[i]) call(0x16, writer[i]);
    }
    assert(!g_wait && g_all == cur());
}
int main(void) {
    alarm(55);
    printf("kernel wait stress seed %#x\n", seed); fflush(stdout);
    svc_thread_main_init();
    for (order = 0; order < ORDERS; order++) run();
    assert(blocked == expired + delivered + cancelled && expired && delivered && cancelled);
    printf("%d orders, %d steps, %d blocked: %d signalled, %d timed out, %d cancelled\n",
           ORDERS, steps, blocked, delivered, expired, cancelled);
}
