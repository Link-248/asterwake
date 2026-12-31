// The pipeline saver has one worker. A driver-cache request also saves recipes.
// New recipes alone get a short batch window, even when the game stops submitting frames.
#ifndef VKA_PSO_SAVER_H
#define VKA_PSO_SAVER_H
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

enum vka_save_work { VKA_SAVE_RECIPES = 1, VKA_SAVE_ALL = 2, VKA_SAVE_CRASH = 3 };
typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    enum vka_save_work pending;
    struct timespec due;
    _Atomic int crash_saved;   // the save VKA_SAVE_CRASH asked for has ended
} vka_save_queue;
#define VKA_SAVE_QUEUE_INIT { .mutex = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER }

static inline void vka_save_request(vka_save_queue *q, enum vka_save_work work) {
    pthread_mutex_lock(&q->mutex);
    if (work > q->pending) {
        if (work == VKA_SAVE_RECIPES) {
            clock_gettime(CLOCK_REALTIME, &q->due);
            q->due.tv_sec += 2;
        }
        q->pending = work;
        pthread_cond_signal(&q->changed);
    }
    pthread_mutex_unlock(&q->mutex);
}

// The periodic driver-cache save (vka_pso_save, force 0, or 2 after a pipeline over 1 s on the frame path): how old the last save must be, in seconds, or -1 when none is due now.
// A cache over 32 MiB outside the boot hold (big) costs a copy of all of it: in Ocarina of Time's Water Temple (2026-11-28) a save of 400-490 MB faulted ~115,000 pages back in
// while the phone was short of memory, and a frame-path pipeline beside it took 2.4 s. Saved after calm_s quiet seconds instead, a 376 MB save (817 ms) still made 4 frames of
// 112-172 ms with ~20,000 major faults each while the game thread did nothing (Water Temple, 2026-11-30, wtm6). So by default (big_s 0) it is not saved on a schedule in play at
// all: the saves at suspend and at Stop (mtl_drain, off screen: GameActivity.saveBeforeEnd) and in the boot hold keep it, and the recipes, saved within seconds of each pipeline, have the next start's boot hold make
// what a lost save would have kept. big_s > 0: saved after calm_s seconds with no new pipeline, at most every big_s; a slow pipeline never asks for it
static inline int vka_save_wait_s(int force, int big, double quiet_s, int save_s, int slow_s, int big_s, int calm_s) {
    int s = force == 2 ? slow_s : save_s; if (s < 1) s = 1;
    if (!big) return s;
    if (big_s <= 0 || force == 2 || quiet_s < calm_s) return -1;
    return big_s > s ? big_s : s;
}

// The driver crashed while it compiled, on this thread, in the signal's handler: the worker saves what the run made, and this waits for it, ms at most. The thread was inside the
// driver, so it does not hold the queue's mutex. 1 = saved, 0 = not in time (the worker waits for a lock the crash left held, or crashed itself)
static inline int vka_save_crash(vka_save_queue *q, int ms) {
    vka_save_request(q, VKA_SAVE_CRASH);
    for (int t = 0; t < ms && !atomic_load(&q->crash_saved); t += 20) nanosleep(&(struct timespec){.tv_nsec = 20000000}, NULL);
    return atomic_load(&q->crash_saved);
}

static inline enum vka_save_work vka_save_next(vka_save_queue *q) {
    pthread_mutex_lock(&q->mutex);
    while (!q->pending) pthread_cond_wait(&q->changed, &q->mutex);
    while (q->pending == VKA_SAVE_RECIPES)
        if (pthread_cond_timedwait(&q->changed, &q->mutex, &q->due) == ETIMEDOUT) break;
    enum vka_save_work work = q->pending;
    q->pending = 0;
    pthread_mutex_unlock(&q->mutex);
    return work;
}
#endif
