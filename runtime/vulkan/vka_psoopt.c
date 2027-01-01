// Pipelines, one part: replacing linked pipelines with optimized ones in the background
#if defined(__ANDROID__)
#include "vka_pso_parts.h"

// The background thread that makes the optimized pipelines, one after another, the most drawn one first; each takes its linked pipeline's place in its map entry
// Queued jobs keep the shaders, layout and state. The optimizer's pstate_fill pins the shaders and gets their current modules when the job runs.
typedef struct opt_job { struct opt_job *next; union { gval *g; VkPipeline old; }; vka_shader *sh[VKA_NSTAGE]; vka_layout lay; vka_gkey k; } opt_job;
static opt_job *g_opt_head, **g_opt_tail = &g_opt_head;
static pthread_mutex_t g_opt_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_opt_cv = PTHREAD_COND_INITIALIZER;
uint64_t g_opt_waiting, g_nopt;
// A successful build replaces a separate executable. The recording thread can still have the old one in hand,
// and inline recording reserves its fence only at commit. Pass the job back to that thread after publishing p.
// Its next draws reload p even on a key hit (gval_use).
static _Atomic(opt_job *) g_replaced;
_Atomic uint64_t g_opt_freed;
static void opt_defer(opt_job *j) {
    j->next = atomic_load_explicit(&g_replaced, memory_order_relaxed);
    while (!atomic_compare_exchange_weak_explicit(&g_replaced, &j->next, j, memory_order_release, memory_order_relaxed)) {}
}
static void opt_destroy(void *data) {
    opt_job *list = *(opt_job **)data;
    while (list) {
        opt_job *j = list; list = j->next;
        if (!vka_hung()) { vk.vkDestroyPipeline(V.dev, j->old, NULL); atomic_fetch_add(&g_opt_freed, 1); }
        free(j);
    }
}
void vka_pso_retire(void) {
    if (!atomic_load_explicit(&g_replaced, memory_order_relaxed)) return;
    opt_job *list = atomic_exchange_explicit(&g_replaced, NULL, memory_order_acquire);
    // A parked queue can record after a higher fence. Wait for all reservations through this commit.
    if (!vka_after_copy(vka_fence_last(), opt_destroy, &list, sizeof list))
        while (list) { opt_job *j = list; list = j->next; opt_defer(j); }   // no queue node, still ours
}

// The share of the time the optimizer compiles while the game runs. Linux gives a thread that never sleeps the fastest core whatever its priority: in a game played from
// parts made before play (the Thor, 2026-12-22) it held core 7 through 35 of 36 samples, and recording one standing frame took 15 ms, 10 with the optimizer off and 11 at 25 %,
// back and forth in one run. That is the thread's cost on the CPU: pipelines once made whole stay whole, so that run says nothing about what a joined one costs the GPU
// So the optimizer stays off the fastest cores, which the replay thread has (DM_VK_PSO_OPT_CORES=0: on any core), and may then compile all the time; 25 % where all cores are alike
static int g_opt_off;   // (only the optimizer's thread)
static double opt_pct(void) { double p = VKA_ENV("DM_VK_PSO_OPT_PCT", -1); return p >= 0 ? p : g_opt_off ? 100 : 25; }
static void opt_rest(uint64_t worked_ns) {   // read again every 50 ms: a live change counts at once. 0: none is made until it is raised
    for (uint64_t t0 = now_ns();; usleep(50000)) { double p = opt_pct(); if (p >= 100 || (p > 0 && (double)(now_ns() - t0) >= worked_ns * (100 - p) / p)) return; }
}
// The next job: of those waiting, the one whose linked pipeline drew the most since the last job was taken (oldest among equals), so an area's own pipelines go before those of
// one left behind. Playing without a profile (the Thor, 2026-12-23): up to 117 waited, for minutes, while the game walked on through new areas
// Each count is halved here, so an old lead fades. ponytail: a walk over the list a job; some hundred entries against a compile of a second
static opt_job *opt_take(opt_job **head, opt_job ***tail) {
    opt_job **best = head; uint32_t most = 0;
    for (opt_job **at = head; *at; at = &(*at)->next) {
        uint32_t n = __atomic_load_n(&(*at)->g->drawn, __ATOMIC_RELAXED);
        if (n > most) { most = n; best = at; }
        __atomic_fetch_sub(&(*at)->g->drawn, n - n / 2, __ATOMIC_RELAXED);
    }
    opt_job *j = *best; *best = j->next; if (!j->next) *tail = best;
    return j;
}
// It waits while the recording thread makes pipelines: an area entered for the first time links some hundred of them in a frame or two, and a compile beside them seems to make that frame longer
// (the Thor, 2026-12-27: 773 and 780 ms with the optimizer at work, 554 in one run of the build before with it off). DM_VK_PSO_OPT_CALM: how long none may have been made; at most a second a job,
// so a game that makes some all the time still gets whole ones
_Atomic uint64_t g_opt_burst;   // when the recording thread last linked a pipeline
static void opt_calm(void) {
    const uint64_t calm = (uint64_t)VKA_ENV("DM_VK_PSO_OPT_CALM", 100) * 1000000, t0 = now_ns();
    for (;; usleep(10000)) { const uint64_t last = atomic_load(&g_opt_burst), t = now_ns(); if (!last || t - last >= calm || t - t0 >= 1000000000ull) return; }
}
// Only the optional replacement of a pipeline that already draws. A single compiler can take
// hundreds of MiB even with one gate slot. Drop the job, so its queue cannot hold up libraries.
static int opt_low_memory(void) {
    if (!vklr_strong(VKA_ENV("DM_VK_RAM_SAVER", 0)) || atomic_load(&g_prep)) return 0;
    int reserve = VKA_ENV("DM_VK_PSO_OPT_MEM_MB", VKPG_MEM_FREE_MB);
    uint64_t avail = reserve > 0 ? mem_avail_mb() : 0;
    if (!vkpg_low_memory(avail, reserve)) return 0;
    static unsigned kept;   // vk-psopt only
    if (++kept <= 32 || !(kept % 256))
        VLOGQ(pso, "Strong: kept linked pipeline, %u optimizations skipped (MemAvailable %llu MiB, DM_VK_PSO_OPT_MEM_MB %d)", kept, (unsigned long long)avail, reserve);
    return 1;
}
static int opt_enter(uint64_t key, int heavy, int *tok) {
    if (opt_low_memory()) return 0;
    *tok = gate_enter(0, heavy, NULL);
    gate_hold(*tok, key);
    if (!opt_low_memory()) return 1;   // the wait for maps or another compile can span an area change
    gate_leave(*tok);
    return 0;
}
static void *opt_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-psopt"); vka_fp_host("vk-psopt");
    // Under the game's threads, as the prewarm and asynchronous threads: nothing waits for an optimized pipeline (its linked one draws meanwhile). Before 2026-11-10 it kept
    // the priority of the thread that queued its first job: nice 10 when that was an asynchronous thread, but the replay thread's -8 without DM_VK_PSO_ASYNC (the default),
    // so every optimized compile (60-130 ms each on Turnip) competed with the recording and the game's threads for a core
    setpriority(PRIO_PROCESS, 0, 10);
    for (uint64_t worked = 0;;) {
        pause_point();
        pthread_mutex_lock(&g_opt_mu);
        while (!g_opt_head) pthread_cond_wait(&g_opt_cv, &g_opt_mu);
        pthread_mutex_unlock(&g_opt_mu);
        g_opt_off = vka_off_top_cores(VKA_ENV("DM_VK_PSO_OPT_CORES", 1));   // (each time: Android puts a thread back on all cores when the app leaves the screen)
        opt_rest(worked); opt_calm();   // (before the choice: the most drawn one is that of the area the game is in now)
        pthread_mutex_lock(&g_opt_mu); opt_job *j = opt_take(&g_opt_head, &g_opt_tail); pthread_mutex_unlock(&g_opt_mu);
        const vka_shader *pre = j->sh[7] ? j->sh[7] : j->sh[0];
        uint64_t key = pre ? pre->key : (j->sh[1] ? j->sh[1]->key : 0);
        int tok = -1, build = !unf_has(key) && opt_enter(key, gate_heavy(pre, j->sh[1]), &tok);
        pstate *P = build ? calloc(1, sizeof *P) : NULL;
        if (P) spec_begin(key);
        uint64_t t0 = now_ns();
        VkPipeline p = P && pstate_fill(P, j->sh, &j->lay, &j->k) ? full_pipeline(P, j->sh, " in the background") : VK_NULL_HANDLE;
        worked = now_ns() - t0;
        if (P) spec_end(key);
        if (build) gate_leave(tok);
        VkPipeline old = VK_NULL_HANDLE;
        pthread_mutex_lock(&g_mu);
        if (p) {
            old = __atomic_exchange_n(&j->g->p, p, __ATOMIC_ACQ_REL);
            __atomic_store_n(&j->g->linked, 0, __ATOMIC_RELEASE);
            g_nopt++;
        }
        g_opt_waiting--;
        pthread_mutex_unlock(&g_mu);
        pstate_free(P);
        if (old) { j->old = old; opt_defer(j); }
        else free(j);   // a failed or skipped build keeps the linked pipeline
    }
    return NULL;
}
static int g_opt_started;
static void opt_start(void) {
    pthread_t th;
    g_opt_started = !vka_compiler_thread(&th, opt_main, NULL);
    if (g_opt_started) pthread_detach(th);
    else VRED("pipeline optimizer thread not started: linked pipelines stay");
}
void opt_queue(gval *g, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, opt_start);
    if (!g_opt_started) return;
    opt_job *j = malloc(sizeof *j); if (!j) return;
    j->next = NULL; j->g = g; memcpy(j->sh, sh, sizeof j->sh); j->lay = *lay; j->k = *k;
    pthread_mutex_lock(&g_mu); g_opt_waiting++; pthread_mutex_unlock(&g_mu);
    pthread_mutex_lock(&g_opt_mu); *g_opt_tail = j; g_opt_tail = &j->next; pthread_cond_signal(&g_opt_cv); pthread_mutex_unlock(&g_opt_mu);
}
#endif
