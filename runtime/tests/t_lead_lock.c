// ArbitrateLock: who lends its place to the owner of the lock it waits for (dm_lead_locks): a lead thread also to an owner of its own class, another thread only to one of a lower class
#include "base/plat.h"
static int g_lent, g_back, g_ahead;
static void *lend(pthread_t t, plat_qos_t q, int ahead) { (void)t; (void)q; g_ahead = ahead; g_lent++; return &g_lent; }
static void take_back(void *o) { (void)o; g_back++; }
#define plat_qos_override_start lend
#define plat_qos_override_end take_back
#include "guest/hle_thread.c"
#include <assert.h>
static uint32_t g_word;
static thr_t g_owner, g_waiter;
static void enter(thr_t *t, uint64_t mask, int pr) {
    t->started = t->entered = 1; t->prio = pr; t->mask = mask; t->core = __builtin_ctzll(mask); t->host_work = &dm_host_work; t->pt = pthread_self(); t->mport = plat_thread_of(t->pt); t->qos = PLAT_QOS_USER_INTERACTIVE;
    pthread_setspecific(g_keythr, t);
}
static void *waits(void *a) {
    (void)a; g_waiter.pt = pthread_self(); pthread_setspecific(g_keythr, &g_waiter);
    uint64_t r[32] = {g_owner.handle, (uint64_t)(uintptr_t)&g_word, g_waiter.handle}; svc_thread(0x1A, r); assert(!r[0]); return NULL;
}
static int round_(int prio, uint64_t mask, int owner_prio, uint64_t owner_mask, plat_qos_t owner_qos) {
    g_waiter.prio = prio; g_waiter.mask = mask; g_owner.prio = owner_prio; g_owner.mask = owner_mask; g_owner.qos = owner_qos; g_lent = g_back = 0;
    g_word = g_owner.handle | 0x40000000; pthread_t p; assert(!pthread_create(&p, NULL, waits, NULL));
    for (int in = 0; !in; usleep(200)) { pthread_mutex_lock(&G); for (thr_t *w = g_wait; w; w = w->next) in |= w == &g_waiter; pthread_mutex_unlock(&G); }
    uint64_t r[32] = {(uint64_t)(uintptr_t)&g_word}; svc_thread(0x1B, r); pthread_join(p, NULL); assert(g_lent == g_back); return g_lent;
}
int main(void) {
    const plat_qos_t ACT = PLAT_QOS_USER_INTERACTIVE, UTI = PLAT_QOS_UTILITY; alarm(20);
    pthread_key_create(&g_keythr, NULL); setenv("DM_QOS_MAP", "1", 1); qos_map_init(); setenv("DM_PREEMPT", "0", 1);
    enter(&g_owner, 2, 44); wait_cv_init(&g_owner.cv); wait_cv_init(&g_waiter.cv); g_waiter = (thr_t){.started = 1, .entered = 1, .cv = g_waiter.cv, .host_work = &dm_host_work, .qos = ACT};
    pthread_mutex_lock(&G); g_owner.handle = h_new(O_THREAD, &g_owner); g_waiter.handle = h_new(O_THREAD, &g_waiter); pthread_mutex_unlock(&G);
    assert(round_(44, 1, 44, 2, ACT) == 0);   // off: nothing between equals
    assert(round_(44, 1, 59, 2, UTI) == 1 && !g_ahead);   // as before: to a lower class, that class only
    dm_lead_locks(44);
    assert(round_(44, 1, 44, 2, ACT) == 1 && g_ahead && round_(44, 2, 59, 4, UTI) == 1 && !g_ahead);   // the lead thread to a worker of another core
    assert(round_(44, 2, 44, 4, ACT) == 0 && round_(48, 1, 44, 2, ACT) == 0 && round_(44, 5, 44, 2, ACT) == 0);   // another core's thread, a background thread of core 0, one that may run elsewhere
    assert(round_(44, 1, 40, 1, ACT) == 0);   // to another lead thread: it is ahead already
    dm_lead_locks(-1); assert(round_(44, 1, 44, 2, ACT) == 0);
    puts("lead lock: ok"); return 0;
}
