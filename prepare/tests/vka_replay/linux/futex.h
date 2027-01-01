#pragma once
#ifdef __APPLE__
#include <pthread.h>
#include <stdatomic.h>
// Compare and sleep under one lock. Linux runs the actual futex calls.
enum { FUTEX_WAIT_PRIVATE, FUTEX_WAKE_PRIVATE };
static long host_futex(_Atomic uint32_t *word, int op, uint32_t value, const struct timespec *timeout) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (op == FUTEX_WAKE_PRIVATE) pthread_cond_broadcast(&changed);
    else if (atomic_load(word) == value) pthread_cond_timedwait_relative_np(&changed, &lock, timeout);
    pthread_mutex_unlock(&lock);
    return 0;
}
#define syscall(n,p,op,v,t,...) host_futex((_Atomic uint32_t *)(p),op,v,t)
#else
#include_next <linux/futex.h>
#endif
