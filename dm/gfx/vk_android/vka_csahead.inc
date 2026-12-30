// ---------- Prepared compute programs fetched before their first dispatch (DM_VK_CS_AHEAD) ----------
// The preparation leaves every compute program, and every task and mesh shader's compute form, in the driver's cache, but a fetch from there costs far more in play than at a
// start: the cache's pages went back after the start (pc_map_release), so the drawing thread waits for flash, one program after the other. Kirby Air Riders' race
// (the Thor, Dev 775): 692 of them, all in the cache, 4.3 ms each where the boot hold needs 0.23, 39 in the longest frame (175 of its 261 ms). Ocarina of Time without a
// recorded list: 305 of 1.4 ms.
// Kirby creates its 8,092 compute programs when it starts, so a program's creation says nothing about its use. Its bind does (nvnCommandBufferBindProgram, mtl_prog_bound):
// the game records a command buffer before the replay reaches it. DM_VK_CS_AHEAD=<n> threads (restart, 3; 0 off) then make the program's pipeline from the driver's cache
// alone. A cache miss leaves the program to its dispatch. If still fetching then, ca_wait shares the dispatch's wait with csw_wait.
enum { CA_MAX = 8, CA_QUEUE = 4096, CA_SLOW_MISS_NS = 20000000 };
static pthread_mutex_t g_ca_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_ca_cv = PTHREAD_COND_INITIALIZER, g_ca_done = PTHREAD_COND_INITIALIZER;
static uint64_t g_ca_q[CA_QUEUE], g_ca_now[CA_MAX], g_ca_late[CA_MAX]; static uint32_t g_ca_head, g_ca_tail; static int g_ca_threads = -1;   // under g_ca_mu; now: the keys in work, late: those a dispatch gave up waiting for
static _Atomic int g_ca_busy, g_ca_off; static _Atomic uint64_t g_ca_made, g_ca_ns, g_ca_waits, g_ca_wait_ns;
static pid_t g_ca_tid[CA_MAX];

static void ca_now(int slot, uint64_t key) { pthread_mutex_lock(&g_ca_mu); g_ca_now[slot] = key; g_ca_late[slot] = 0; pthread_cond_broadcast(&g_ca_done); pthread_mutex_unlock(&g_ca_mu); }
static void ca_one(int slot, uint64_t key) {
    vka_shader *s = vka_shader_by_key(key); if (!s || !s->e) return;
    if (s->e->stage == DMSH_VK_STAGE_TS || s->e->stage == DMSH_VK_STAGE_MS) {   // the forms vka_memu_batch asks for; the component-major one depends on the arena's size, which only the draw knows
        if (!V.memu || VKA_ENV("DM_VK_MESH_EMU_SOA", 1)) return;
        int mesh = s->e->stage == DMSH_VK_STAGE_MS;
        if (mesh) vka_memu_vs_of(s, 0);
        s = vka_memu_cs_of(s, mesh && !vka_depth_zero() && !V.clip_ctl, 0); if (!s) return;
        ca_now(slot, s->key);
    } else if (s->e->stage != DMSH_VK_STAGE_CS) return;
    vka_shader *sh[VKA_NSTAGE] = {[5] = s}; vka_layout lay; int made;
    if (!vka_layout_of(sh, 1, &lay)) return;
    uint64_t t0 = now_ns(); int have = cs_cached(s, &lay, 0, 0, &made); uint64_t ns = now_ns() - t0;
    if (have) ca_now(slot, 0);   // there: who waits for it goes on, before the note below is written
    if (made) { atomic_fetch_add(&g_ca_made, 1); atomic_fetch_add(&g_ca_ns, ns); pw_note_cs(s, 0, 0, ns); }   // (recorded as the drawing thread's are, so the next start makes it in its hold)
    else if (!have && ns > CA_SLOW_MISS_NS && !atomic_exchange(&g_ca_off, 1))
        VLOG("compute programs ahead: off for this run, the driver took %.0f ms to say that its cache lacks one", ns / 1e6);
}
static void *ca_main(void *a) {
    int slot = (int)(intptr_t)a;
    g_ca_tid[slot] = gettid();   // published with this slot's first key under g_ca_mu
    pthread_setname_np(pthread_self(), "vk-csahead"); vka_fp_host("vk-csahead"); setpriority(PRIO_PROCESS, 0, 0);   // (not the game thread's it was started from: the drawing thread may wait for this one)
    while (!vka_ok()) usleep(200000);
    if (!V.cache_ctl) atomic_store(&g_ca_off, 1);   // (the driver cannot be asked for its cache alone)
    for (;;) {
        pause_point();
        pthread_mutex_lock(&g_ca_mu);
        while (g_ca_head == g_ca_tail) pthread_cond_wait(&g_ca_cv, &g_ca_mu);
        uint64_t key = g_ca_now[slot] = g_ca_q[g_ca_head++ % CA_QUEUE];
        atomic_fetch_add(&g_ca_busy, 1);
        pthread_mutex_unlock(&g_ca_mu);
        vka_off_top_cores(1);   // (the drawing thread's)
        if (!atomic_load(&g_ca_off)) ca_one(slot, key);
        ca_now(slot, 0); atomic_fetch_sub(&g_ca_busy, 1);
    }
    return NULL;
}
// The game's thread: a compute, task or mesh shader of a program bound for the first time. Only queued; a full queue leaves it to its dispatch
void vka_pso_cs_ahead(uint64_t key) {
    if (atomic_load_explicit(&g_ca_off, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_ca_mu);
    if (g_ca_threads < 0) {
        int n = VKA_ENV("DM_VK_CS_AHEAD", 3); g_ca_threads = 0;
        for (int i = 0; i < n && i < CA_MAX; i++) { pthread_t th; if (!vka_compiler_thread(&th, ca_main, (void *)(intptr_t)i)) { pthread_detach(th); g_ca_threads++; } }
        if (!g_ca_threads) atomic_store(&g_ca_off, 1);
    }
    if (g_ca_threads > 0 && g_ca_tail - g_ca_head < CA_QUEUE) { g_ca_q[g_ca_tail++ % CA_QUEUE] = key; pthread_cond_signal(&g_ca_cv); }
    pthread_mutex_unlock(&g_ca_mu);
}
static int ca_wait(uint64_t key, csw_budget *w) {   // NULL: synchronous caller. 0 = still being fetched
    if (!atomic_load(&g_ca_busy)) return 1;
    uint64_t t0 = 0; int here = 1;
    pthread_mutex_lock(&g_ca_mu);
    for (int i = 0; i < CA_MAX && here; i++) while (g_ca_now[i] == key) {
        if (!t0) t0 = now_ns();
        if (!w) pthread_cond_wait(&g_ca_done, &g_ca_mu);
        else if (g_ca_late[i] == key || !csw_sleep(w, g_ca_tid[i], &g_ca_done, &g_ca_mu)) {
            if (g_ca_now[i] == key) { if (w->expired) g_ca_late[i] = key; here = 0; }
            break;
        }
    }
    pthread_mutex_unlock(&g_ca_mu);
    if (t0) { uint64_t ns = now_ns() - t0; atomic_fetch_add(&g_ca_waits, 1); atomic_fetch_add(&g_ca_wait_ns, ns); atomic_fetch_add(&g_pw_wait_ns, ns); }
    return here;
}
static int ca_line(char *out, size_t n) {
    uint64_t m = atomic_load(&g_ca_made), w = atomic_load(&g_ca_waits);
    return m | w ? snprintf(out, n, ", compute programs ahead (DM_VK_CS_AHEAD): %llu fetched, %.2f ms each, %llu waited for at their dispatch (%.1f ms)", (unsigned long long)m,
                            m ? atomic_load(&g_ca_ns) / 1e6 / m : 0.0, (unsigned long long)w, atomic_load(&g_ca_wait_ns) / 1e6) : 0;
}
