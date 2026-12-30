// Work that waits for a fence (vka_dev.c vka_after), and dead graphics objects (vka_retire) freed on a thread of their own, vk-free, instead of the completion thread
// (DM_VK_FREE_THREAD=1, live). Giving an image or its memory back is a call into the driver and the kernel that can take milliseconds, and the completion thread publishes
// no further fence meanwhile: whoever waits for the GPU waits for the free too. After the idea of ocarina-native's DM_VK_REAPER (github.com/steinpdh/ocarina-native,
// dm/android/gen2/host.patch, GPL-3.0-or-later), written anew. An object comes here only when its fence is done, so the GPU is through with it; objects are freed one at a
// time in the order they were let go (a level child's views before its parent's image). Either way the turns are timed: one line a minute says what the frees took.
// Included by vka_dev.c, which defines the three macros; the tests take the file as it is
#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#ifndef VKRP_ON
#define VKRP_ON() 0         // whether objects go to the thread
#endif
#ifndef VKRP_START
#define VKRP_START() ((void)0)   // on the thread, first
#endif
#ifndef VKRP_LOG
#define VKRP_LOG(own, n, ms, big, slow, most) ((void)0)
#endif
typedef struct after_rec { _Alignas(max_align_t) struct after_rec *next; uint64_t fence; void (*fn)(void *); void *arg; int object; } after_rec;   // object: made by vka_retire; aligned for vka_after_copy's data behind it

enum { VKRP_SLOW_NS = 2000000 };   // a turn from here on counts as slow in the line
static uint64_t vkrp_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
typedef struct { uint64_t t0, n, ns, big, slow, most; } vkrp_stat;   // a thread's turns since t0
static void vkrp_note(vkrp_stat *s, int own, uint64_t n, uint64_t t0, uint64_t t1) {
    if (!n) return;
    uint64_t d = t1 - t0; if (!s->t0) s->t0 = t0;
    s->n += n; s->ns += d; s->slow += d >= VKRP_SLOW_NS; if (d > s->big) s->big = d; if (n > s->most) s->most = n;
    if (t1 - s->t0 < 60000000000ull) return;
    VKRP_LOG(own, s->n, s->ns / 1e6, s->big / 1e6, s->slow, s->most); *s = (vkrp_stat){0};
}
static uint64_t vkrp_free_all(after_rec *a) { uint64_t n = 0; while (a) { after_rec *next = a->next; n += a->object; a->fn(a->arg); free(a); a = next; } return n; }

static pthread_mutex_t g_rp_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_rp_cv = PTHREAD_COND_INITIALIZER;
static after_rec *g_rp_head, *g_rp_last; static int g_rp_up;   // under g_rp_mu; up: 1 the thread runs, -1 it could not be started
static _Atomic uint64_t g_rp_left;                             // objects handed over and not freed yet
static void *vkrp_main(void *arg) {
    (void)arg; VKRP_START(); vkrp_stat s = {0};
    for (;;) {
        pthread_mutex_lock(&g_rp_mu); while (!g_rp_head) pthread_cond_wait(&g_rp_cv, &g_rp_mu);
        after_rec *a = g_rp_head; g_rp_head = g_rp_last = NULL; pthread_mutex_unlock(&g_rp_mu);
        uint64_t t0 = vkrp_ns(), n = vkrp_free_all(a); atomic_fetch_sub(&g_rp_left, n); vkrp_note(&s, 1, n, t0, vkrp_ns());
    }
    return NULL;
}
// Objects still queued keep their place ahead of later ones, also when the switch goes off meanwhile
static int vkrp_to_thread(void) { return VKRP_ON() || atomic_load(&g_rp_left); }
static int vkrp_push(after_rec *a, after_rec *last, uint64_t n) {   // a list of n objects, oldest first; 0: no thread, the caller frees them
    pthread_mutex_lock(&g_rp_mu);
    if (!g_rp_up) { pthread_t th; g_rp_up = pthread_create(&th, NULL, vkrp_main, NULL) ? -1 : 1; if (g_rp_up > 0) pthread_detach(th); }
    if (g_rp_up < 0) { pthread_mutex_unlock(&g_rp_mu); return 0; }
    last->next = NULL; atomic_fetch_add(&g_rp_left, n);
    if (g_rp_last) g_rp_last->next = a; else g_rp_head = a;
    g_rp_last = last; pthread_cond_signal(&g_rp_cv); pthread_mutex_unlock(&g_rp_mu); return 1;
}
// Extract object retirements from *run while the caller holds g_fmu, so they enqueue on vk-free strictly ahead of any concurrent already-done vka_retire.
static void vkrp_queue(after_rec **run) {
    if (!*run || !vkrp_to_thread()) return;
    after_rec *keep = NULL, **ktail = &keep, *obj = NULL, **otail = &obj, *last = NULL; uint64_t n = 0;
    for (after_rec *a = *run, *next; a; a = next) {
        next = a->next; a->next = NULL;
        if (a->object) { *otail = a; otail = &a->next; last = a; n++; }
        else { *ktail = a; ktail = &a->next; }
    }
    if (obj && vkrp_push(obj, last, n)) { *run = keep; return; }
    if (obj) { *ktail = obj; *run = keep; }
}
// The completion thread, a fence just published: the work that waited for it (oldest first). Only objects may go to the thread; the rest runs here, as before
static void vkrp_run(after_rec *run) {
    static vkrp_stat s; after_rec *obj = NULL, **tail = &obj, *last = NULL; uint64_t n = 0;
    while (run) { after_rec *a = run; run = a->next;
        if (a->object) { a->next = NULL; *tail = a; tail = &a->next; last = a; n++; } else { a->fn(a->arg); free(a); } }
    if (!obj || (vkrp_to_thread() && vkrp_push(obj, last, n))) return;
    uint64_t t0 = vkrp_ns(); vkrp_free_all(obj); vkrp_note(&s, 0, n, t0, vkrp_ns());
}
