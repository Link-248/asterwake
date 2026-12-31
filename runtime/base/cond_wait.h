// Deadlines for relative waits. Reading the calendar clock lets a change of
// date move a timeout, even if the condition is never signalled.
#pragma once
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <time.h>

static inline struct timespec dm_wait_deadline(uint64_t ns) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    t.tv_sec += (time_t)(ns / 1000000000);
    t.tv_nsec += (long)(ns % 1000000000);
    if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
    return t;
}
// Keep the same absolute deadline across unrelated wake-ups.
static inline int dm_cond_wait_until(pthread_cond_t *cv, pthread_mutex_t *mu, const struct timespec *end) {
#ifdef __APPLE__
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    struct timespec left = {end->tv_sec - now.tv_sec, end->tv_nsec - now.tv_nsec};
    if (left.tv_nsec < 0) { left.tv_sec--; left.tv_nsec += 1000000000; }
    if (left.tv_sec < 0) return ETIMEDOUT;
    return pthread_cond_timedwait_relative_np(cv, mu, &left);
#else
    return pthread_cond_clockwait(cv, mu, CLOCK_MONOTONIC, end);
#endif
}
