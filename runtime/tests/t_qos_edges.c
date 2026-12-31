// DM_QOS_EDGES while the game runs (dm_qos_edges): each game thread takes the class of its Switch priority at its next SVC, and a thread that presents or feeds the sound
// (dm_host_helper_qos on the thread itself) never falls below the class it asked for. Asks the system for each thread's class, not hle_thread.c's record of it
#include "guest/hle_thread.c"
#include <assert.h>

enum { MAIN_LIKE, PRESENTS, LOADS, SOUND, IDLE, N };
static const int prio[N] = {44, 45, 47, 59, 60};
static thr_t w[N];
static _Atomic int turn, seen, quit;
static _Atomic uint32_t cls[N];

static void enter(thr_t *t, int core, int pr) {
    wait_cv_init(&t->cv); wait_cv_init(&t->pcv);
    t->started = t->entered = 1; t->prio = pr; t->core = core; t->mask = 1ull << core; t->host_work = &dm_host_work; t->pt = pthread_self(); t->mport = plat_thread_of(t->pt);
    pthread_mutex_lock(&G); t->handle = h_new(O_THREAD, t); t->id = g_next_id++; t->all = g_all; g_all = t; qos_apply(t); pthread_mutex_unlock(&G);
    pthread_setspecific(g_keythr, t);
}
static void *game_thread(void *arg) {
    int i = (int)(intptr_t)arg; enter(&w[i], i, prio[i]);
    if (i == PRESENTS || i == SOUND) dm_host_helper_qos(PLAT_QOS_USER_INITIATED);
    for (int at = 0; !atomic_load(&quit);) {
        if (atomic_load(&turn) == at) { usleep(100); continue; }
        at = atomic_load(&turn);
        uint64_t regs[32] = {0}; thr_svc_enter(regs, 0); thr_svc_leave();   // an SVC through the gate
        atomic_store(&cls[i], (uint32_t)plat_qos_of(pthread_self())); atomic_fetch_add(&seen, 1);
    }
    return NULL;
}
static void expect(const char *what, plat_qos_t a, plat_qos_t b, plat_qos_t c, plat_qos_t d, plat_qos_t e) {
    const plat_qos_t want[N] = {a, b, c, d, e};
    atomic_store(&seen, 0); atomic_fetch_add(&turn, 1);
    while (atomic_load(&seen) < N) usleep(100);
    for (int i = 0; i < N; i++) if (atomic_load(&cls[i]) != (uint32_t)want[i]) { printf("%s: priority %d has class %#x, not %#x\n", what, prio[i], atomic_load(&cls[i]), want[i]); exit(1); }
}
int main(void) {
    const plat_qos_t ACT = PLAT_QOS_USER_INTERACTIVE, INI = PLAT_QOS_USER_INITIATED, UTI = PLAT_QOS_UTILITY;
    alarm(20);
    pthread_key_create(&g_keythr, NULL);
    setenv("DM_QOS_MAP", "1", 1); unsetenv("DM_QOS_EDGES"); qos_map_init();
    static thr_t me; enter(&me, 0, 44);
    pthread_t th[N]; for (long i = 0; i < N; i++) assert(!pthread_create(&th[i], NULL, game_thread, (void *)i));
    expect("default", ACT, INI, INI, INI, UTI);
    dm_qos_edges("44,44");   expect("44,44", ACT, INI, UTI, INI, UTI);   // the loader goes behind, the threads that present and feed the sound stay
    dm_qos_edges("45,45");   expect("45,45", ACT, ACT, UTI, INI, UTI);
    dm_qos_edges("60,44");   expect("not rising: the default", ACT, INI, INI, INI, UTI);
    dm_qos_edges("44,44");   expect("44,44 again", ACT, INI, UTI, INI, UTI);
    dm_qos_edges(NULL);      expect("cleared: the default", ACT, INI, INI, INI, UTI);
    atomic_store(&quit, 1); for (int i = 0; i < N; i++) pthread_join(th[i], NULL);
    puts("qos edges: ok");
    return 0;
}
