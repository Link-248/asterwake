// Placing memory pools beside the game (vka_mem.c vka_pool_need_soon; docs/reference/memory.md "Pools placed beside the game"): the queue between the game's threads, which ask, the
// one helper thread, which places, and those who wait: the replay before a submission, for the asks made before it was submitted, and a lookup, for the asks over its range.
// Free of Vulkan, so t_android_placesoon.c runs it with real threads
#ifndef VKA_PLACESOON_H
#define VKA_PLACESOON_H
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>
enum { VKPS_N = 256, VKPS_STUCK_MS = 50 };   // VKPS_STUCK_MS: how long the others wait on while the helper itself waits for a give-back or another thread's placement, which may need them to go on
// asks not placed yet; a full queue leaves the ask with its thread, as before
typedef struct { uintptr_t a, e; const char *why; } vkps_ask;
typedef struct {
    pthread_mutex_t mu; pthread_cond_t cv; vkps_ask q[VKPS_N];
    int stuck;   // the helper waits for something that is not its own work (vkps_stuck)
    int busy;   // the helper has taken the oldest ask: a later one for the same range may mean a new pool there, so it is no longer a duplicate
    _Atomic uint64_t in, out;   // asks ever made and ever placed; ask k (from 0) lies at q[k % VKPS_N] and is placed once out > k
} vkps;
#define VKPS_INIT {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER}
static inline uint64_t vkps_seq(vkps *p) { return atomic_load_explicit(&p->in, memory_order_acquire); }
static inline int vkps_idle(vkps *p) { return atomic_load_explicit(&p->out, memory_order_acquire) == vkps_seq(p); }
// 1 = the helper places [a, e), or an ask made earlier covers it; 0 = no room, the caller places it
static inline int vkps_push(vkps *p, uintptr_t a, uintptr_t e, const char *why) {
    pthread_mutex_lock(&p->mu);
    uint64_t in = atomic_load(&p->in), out = atomic_load(&p->out); int ok = in - out < VKPS_N, have = 0;
    for (uint64_t k = out + (uint64_t)p->busy; k < in && !have; k++) have = p->q[k % VKPS_N].a <= a && e <= p->q[k % VKPS_N].e;
    if (ok && !have) { p->q[in % VKPS_N] = (vkps_ask){a, e, why}; atomic_store_explicit(&p->in, in + 1, memory_order_release); pthread_cond_broadcast(&p->cv); }
    pthread_mutex_unlock(&p->mu);
    return ok || have;
}
static inline vkps_ask vkps_next(vkps *p) {   // the helper: the oldest ask, once there is one; it counts as placed at vkps_done
    pthread_mutex_lock(&p->mu);
    while (atomic_load(&p->in) == atomic_load(&p->out)) pthread_cond_wait(&p->cv, &p->mu);
    vkps_ask k = p->q[atomic_load(&p->out) % VKPS_N]; p->busy = 1;
    pthread_mutex_unlock(&p->mu);
    return k;
}
static inline void vkps_stuck(vkps *p, int on) { pthread_mutex_lock(&p->mu); p->stuck = on; pthread_cond_broadcast(&p->cv); pthread_mutex_unlock(&p->mu); }
static inline void vkps_done(vkps *p) {
    pthread_mutex_lock(&p->mu); p->busy = 0; atomic_fetch_add_explicit(&p->out, 1, memory_order_release); pthread_cond_broadcast(&p->cv); pthread_mutex_unlock(&p->mu);
}
// A pool that goes: its asks not begun are struck off, so none places a later pool at the same address (the one in work: vkps_wait over its range)
static inline void vkps_cancel(vkps *p, uintptr_t a, uintptr_t e) {
    pthread_mutex_lock(&p->mu);
    for (uint64_t k = atomic_load(&p->out) + (uint64_t)p->busy, in = atomic_load(&p->in); k < in; k++) { vkps_ask *q = &p->q[k % VKPS_N]; if (a <= q->a && q->e <= e) q->a = q->e = 0; }
    pthread_mutex_unlock(&p->mu);
}
static inline void vkps_in(struct timespec *t, long ms) { clock_gettime(CLOCK_REALTIME, t); t->tv_nsec += ms % 1000 * 1000000; t->tv_sec += ms / 1000 + t->tv_nsec / 1000000000; t->tv_nsec %= 1000000000; }
// Until the first seq asks are placed; with e > a only until those among them that touch [a, e) are. 0 = not within secs, or VKPS_STUCK_MS once the helper is stuck (the caller goes on without them)
static inline int vkps_wait(vkps *p, uint64_t seq, uintptr_t a, uintptr_t e, int secs) {
    if (atomic_load_explicit(&p->out, memory_order_acquire) >= seq) return 1;
    struct timespec t, s; vkps_in(&t, secs * 1000L);
    int ok = 1, was = 0;
    pthread_mutex_lock(&p->mu);
    for (;;) {
        uint64_t in = atomic_load(&p->in), last = seq < in ? seq : in, k = atomic_load(&p->out);
        if (e > a) while (k < last && (p->q[k % VKPS_N].e <= a || p->q[k % VKPS_N].a >= e)) k++;
        if (k >= last) break;
        if (p->stuck && !was) vkps_in(&s, VKPS_STUCK_MS);
        was = p->stuck;
        if (pthread_cond_timedwait(&p->cv, &p->mu, was && (s.tv_sec < t.tv_sec || (s.tv_sec == t.tv_sec && s.tv_nsec < t.tv_nsec)) ? &s : &t)) { ok = 0; break; }
    }
    pthread_mutex_unlock(&p->mu);
    return ok;
}
#endif
