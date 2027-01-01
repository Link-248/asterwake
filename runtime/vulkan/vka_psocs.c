// Pipelines, one part: compute pipelines
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
struct csw_budget;
static int ca_wait(uint64_t key, struct csw_budget *w);
static _Atomic int g_ca_busy;
static _Atomic int g_csw_run;   // compute compiles dispatches wait for that run on threads of their own (DM_VK_CS_WAIT_MS, csw_start)

// ---------- Compute pipelines ----------
typedef struct { vka_shader *cs; VkPipelineLayout layout; uint64_t umask, smask; } ckey;   // masks: storage images retyped for integer textures (vka_shader_img_module)
static kmap g_cs = {.klen = sizeof(ckey)};
// Recorded prewarm can already have built this exact library pipeline. A shader
// stamp alone would also match a retyped image pipeline or a failed build.
int hc_present(uint64_t key) {
    vka_shader *cs = vka_shader_loaded(key);
    if (!cs) return 0;
    skey sk = {.sh = {[5] = cs}, .compute = 1};
    pthread_mutex_lock(&g_mu);
    const vka_layout *lay = km_get(&g_lshort, &sk, fnv(&sk, sizeof sk, 1469598103934665603ull));
    const gval *g = NULL;
    if (lay && lay->layout) {
        ckey k = {.cs = cs, .layout = lay->layout};
        g = km_get(&g_cs, &k, fnv(&k, sizeof k, 1469598103934665603ull));
    }
    int found = g && !g->busy && g->p;
    pthread_mutex_unlock(&g_mu);
    return found;
}
// DM_VK_CS_ASYNC (live; default 1, effective only with DM_VK_PSO_ASYNC threads; 0 = the frame waits): a compute pipeline a dispatch needs and the map lacks is made on the
// asynchronous threads (as_main, the graphics misses' queue and its order: least predicted cost first, a .heavy shader last, DM_VK_PSO_ORDER), its dispatches skipped until
// it is there, as the graphics misses' draws are (unless it is made within DM_VK_CS_WAIT_MS, csw_wait below). With pipelineCreationCacheControl the frame path first asks the pipeline cache alone (FAIL_ON_PIPELINE_COMPILE_REQUIRED):
// a pipeline an earlier run made costs no skip. Until 2026-11-15 compute pipelines were always made on the frame path: Ocarina of Time's effect shaders (3,587 compute
// programs in cs_effect.bin, too many to prewarm them all) took 3.5-4.4 s each on Qualcomm's driver the first time an effect appeared (9e52219432f52a98, the Deku Seed
// shot: a 3.7 s frame mid-play). A skipped dispatch leaves its outputs as they were: a particle effect is missing or frozen for those frames; work the game keeps (a
// buffer written once, indirect arguments) stays stale until dispatched again. Pipelines with retyped images (umask / smask, vka_draw.c cs_pipe) go the same way: their
// dispatches are skipped until they are made, never run with the base pipeline (which would read the integer texels as floats). Until 2026-11-18 they were made on the
// frame path, and the base pipeline that prewarm or this queue had made was never dispatched: Pokémon Pokopia's particle and light compute shaders (6bef3d23a8ddeafd,
// af8f64d9f5542ef2 and others, 1-2.5 s each on Turnip) froze the game for about 5 s twice in its first minutes, every run (their records now carry the masks: pw_note_cs)
static int cs_async_on(void) { return VKA_ENV("DM_VK_CS_ASYNC", 1) && as_threads() > 0; }
static void cs_queue(gval *g, vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask) {
    as_job *j = calloc(1, sizeof *j);
    if (!j) { cs_build(g, cs, lay, umask, smask, 0, 0); return; }
    j->g = g; j->sh[5] = cs; j->lay = *lay; j->t0 = now_ns(); j->cost = as_cost(j->sh); j->cs = 1; j->umask = umask; j->smask = smask;
    int d = atomic_fetch_add(&g_as_depth, 1) + 1, m = atomic_load(&g_as_depth_max);
    while (d > m && !atomic_compare_exchange_weak(&g_as_depth_max, &m, d)) {}
    atomic_fetch_add(&g_as_queued, 1);
    pthread_mutex_lock(&g_as_mu); *g_as_tail = j; g_as_tail = &j->next; pthread_cond_signal(&g_as_cv); pthread_mutex_unlock(&g_as_mu);
}
// DM_VK_CS_WAIT_MS (live; default 5000; 0 = no wait): with DM_VK_CS_ASYNC, one dispatch waits for the fetch and compile together (csw_sleep). At the limit it is
// skipped, then every later one at once until the pipeline is there. A skipped dispatch is lost for good when the
// game keeps what it wrote: Fire Emblem Fortune's Weave does compute work once as a scene loads, and on a cold start the first dialogue scene's sky stayed black until a restart.
// And a later program may walk what it should have written: Kirby Air Riders' lists, which the GPU then follows without end (one hang of the chip on the Thor in a start without
// the prepared pipelines, 274,528 dispatches skipped before it; likely the cause, not proven). Until 2026-12-26 the wait was 150 ms, one compile at a time, and a pipeline another
// thread was making was not waited for at all. A prepared game has all of them before play, so this
// is a start after an interrupted preparation or with another driver: a stop there once is better than work left out.
// The compile starts at once on a thread of its own, outside the queue and the gate (a queued job could wait behind a graphics compile of seconds on Turnip's one slot)
enum { CSW_RUN_MAX = 2 };   // more than one only while a compile has outlived its wait: a further miss then goes to the queue, and is waited for there
// One budget for time blocked, charged across both waits. A worker executing this job may use up to one more budget of CPU time. Even a spin
// cannot pass the former combined bound (two full waits). Only the owner of the exact pipeline or fetch counts, never a different compile.
typedef struct csw_budget { uint64_t limit, spent, cpu; int expired; } csw_budget;
static int csw_sleep(csw_budget *w, pid_t tid, pthread_cond_t *cv, pthread_mutex_t *mu) {
    if (!w->limit || vka_hung() || atomic_load_explicit(&g_pso_paused, memory_order_relaxed)) return 0;
    if (w->spent >= w->limit + w->cpu) { w->expired = 1; return 0; }
    uint64_t step = w->limit + w->cpu - w->spent;
    if (step > 100000000) step = 100000000;   // check for loss, pause or a queued compile that has found a worker
    uint64_t t0 = now_ns(), c0 = tid > 0 && w->cpu < w->limit ? vka_thread_cpu_ns(tid) : 0;
    struct timespec dl = dm_wait_deadline(step);
    int r = dm_cond_wait_until(cv, mu, &dl);
    uint64_t dt = now_ns() - t0;
    w->spent += dt;
    if (c0) {
        uint64_t cpu = vka_thread_cpu_ns(tid);
        if (cpu > c0) w->cpu += cpu - c0 < dt ? cpu - c0 : dt;
        if (w->cpu > w->limit) w->cpu = w->limit;
    }
    return !r || r == ETIMEDOUT;
}
typedef struct { gval *g; vka_shader *cs; vka_layout lay; uint64_t umask, smask; } csw_job;   // (no module: here cs_build makes and holds it, vka_modhold.h)
static void *csw_main(void *a) {
    csw_job j = *(csw_job *)a; free(a);
    pthread_setname_np(pthread_self(), "vk-cswait"); vka_fp_host("vk-cswait");
    cs_build(j.g, j.cs, &j.lay, j.umask, j.smask, 0, 1);   // (async: its time is not the frame's; the wait counts it, csw_wait)
    atomic_fetch_sub(&g_csw_run, 1);
    return NULL;
}
static int csw_start(gval *g, vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask) {   // g: busy, just put in the map. 0 = not started, the caller queues it
    csw_job *j = atomic_fetch_add(&g_csw_run, 1) < CSW_RUN_MAX ? malloc(sizeof *j) : NULL; pthread_t th;
    if (j) *j = (csw_job){g, cs, *lay, umask, smask};
    if (!j || vka_compiler_thread(&th, csw_main, j)) { free(j); atomic_fetch_sub(&g_csw_run, 1); return 0; }
    pthread_detach(th);
    return 1;
}
// g_mu held (the wait lets go of it): 1 the pipeline is made or refused, 0 still being made
static int csw_wait(gval *g, uint64_t key, csw_budget *w) {
    if (!g->busy) return 1;
    if (!w->limit || g->late) return 0;
    uint64_t t0 = now_ns();
    if (g->pw && g->tid > 0) { errno = 0; int me = getpriority(PRIO_PROCESS, 0); if (!(me == -1 && errno)) setpriority(PRIO_PROCESS, (id_t)g->tid, me); }   // (as busy_wait)
    while (g->busy && csw_sleep(w, __atomic_load_n(&g->tid, __ATOMIC_RELAXED), &g_busy_cv, &g_mu)) {}
    int done = !g->busy; if (!done && w->expired) g->late = 1;
    uint64_t dt = now_ns() - t0;
    g_create_ns += dt;   // (the frame's time: the [longframe] line's pipelines)
    atomic_fetch_add(&g_csw_n, 1); atomic_fetch_add(&g_csw_ns, dt);
    if (done && g->p) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOGQ(pso, "compute pipeline %016llx made in %.0f ms while its dispatch waited (DM_VK_CS_WAIT_MS)", (unsigned long long)key, dt / 1e6); }
    else if (w->expired) {
        atomic_fetch_add(&g_csw_late, 1);
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOGQ(pso, "compute pipeline %016llx not made in %.0f ms (DM_VK_CS_WAIT_MS): its dispatches are skipped until it is", (unsigned long long)key, w->spent / 1e6);
    }
    return done;
}
// All compute builds and cache-only probes use the same module, layout, subgroup size and dispatch flags.
typedef struct {
    VkPipeline p;
    VkPipelineCreationFeedback fb;
    VkResult result;
    uint32_t subgroup;
    uint64_t driver_ns;
} cs_result;
static cs_result cs_compile(VkDevice dev, PFN_vkCreateComputePipelines create, VkPipelineCache cache, VkPipelineCreateFlags flags,
                            vka_shader *cs, const vka_layout *lay, VkShaderModule mod, int track) {
    cs_result out = {.result = mod ? VK_ERROR_INITIALIZATION_FAILED : VK_ERROR_FEATURE_NOT_PRESENT};   // (no module: the shader needs what the device lacks, named in the log)
    const uint64_t id[2] = {crash_id(0, cs)};
    if (mod && !crash_skip(id[0], 0, cs->key, 0)) {
        out.subgroup = (cs->e->flags & DMSH_VK_F_SUBGROUP) ? vka_shader_sg_pin(DMSH_VK_STAGE_CS) : 0;
        VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rsg = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = out.subgroup};
        int address_storage = 0;
        for (unsigned i = 0; i < cs->e->bind_count; i++) {
            if (cs->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) flags |= VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
            if (cs->b[i].kind == DMSH_VK_KIND_SBUF_UBO) address_storage = 1;
        }
        if (cs->e->stage == DMSH_VK_STAGE_CS && vka_shader_first_group(cs)) flags |= VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;   // (whatever DM_VK_FIRST_GROUP says: it is live)
        VkPipelineRobustnessCreateInfoEXT guard = {VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
            .storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT};
        VkPipelineCreationFeedbackCreateInfo feedback = {VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, .pPipelineCreationFeedback = &out.fb};
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .pNext = &feedback, .flags = flags, .layout = lay->layout,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = out.subgroup ? &rsg : NULL, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
        if (V.cs_storage_robust && address_storage) feedback.pNext = &guard;
        int bs = build_begin(track ? "compute pipeline" : NULL, track ? cs->key : 0, 0, id);
        int sync = dev == V.dev && cache && cache == g_pc && pc_host_sync();
        if (sync) pthread_rwlock_rdlock(&g_pc_access);
        uint64_t start = now_ns();
        out.result = create(dev, cache, 1, &ci, NULL, &out.p);
        // Qualcomm's compiler gives up on a few large programs (VK_ERROR_UNKNOWN); asked not to optimize it can take them, and a slow dispatch beats a missing one
        if (out.result == VK_ERROR_UNKNOWN && !(ci.flags & VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT)) {
            ci.flags |= VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT; out.result = create(dev, cache, 1, &ci, NULL, &out.p);
            VRED("compute pipeline %016llx: the driver could not make it (-13); without optimization: %d", (unsigned long long)cs->key, (int)out.result);
        }
        out.driver_ns = now_ns() - start;
        if (sync) pthread_rwlock_unlock(&g_pc_access);
        build_end(bs);
        if (out.result == VK_SUCCESS && dev == V.dev && pipe_code_want(cs->key)) {
            VkPipeline q = VK_NULL_HANDLE; ci.pNext = feedback.pNext; ci.flags |= PIPE_CODE_FLAGS;
            if (create(dev, VK_NULL_HANDLE, 1, &ci, NULL, &q) == VK_SUCCESS) { pipe_code_write(q, cs->key); vk.vkDestroyPipeline(dev, q, NULL); }
        }
    }
    if (out.result != VK_SUCCESS) out.p = VK_NULL_HANDLE;
    return out;
}
static cs_result cs_create(VkPipelineCache cache, VkPipelineCreateFlags flags, vka_shader *cs, const vka_layout *lay,
                           uint64_t umask, uint64_t smask, int track) {
    vka_shader *one[] = {cs}; vka_shader_pin(one, 1);
    VkShaderModule mod = umask | smask ? vka_shader_img_module(cs, umask, smask) : vka_shader_cs_module(cs);
    cs_result out = cs_compile(V.dev, vk.vkCreateComputePipelines, cache, flags, cs, lay, mod, track);
    vka_shader_unpin(one, 1);
    return out;
}
static int cs_shared_over(const vka_shader *cs) {
    uint32_t max = V.props.limits.maxComputeSharedMemorySize;
    return max && cs->e->shared > max && !VKA_ENV("DM_VK_CS_SHARED_OVER", 0);
}
VkPipeline cs_obtain(vka_shader *cs, const vka_layout *lay, int prewarm, int *made, uint64_t umask, uint64_t smask, int frame) {
    *made = 0; vka_pso_wait = 0;
    if (VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(cs->key)) return VK_NULL_HANDLE;
    if (!frame && (umask | smask) && !vka_shader_img_ok(cs, umask, smask)) return VK_NULL_HANDLE;   // cs_pipe checks before choosing the frame's pipeline
    ckey k; memset(&k, 0, sizeof k); k.cs = cs; k.layout = lay->layout; k.umask = umask; k.smask = smask;
    uint64_t h = fnv(&k, sizeof k, 1469598103934665603ull);
    int async = frame && !prewarm && cs_async_on(), wms = async ? VKA_ENV("DM_VK_CS_WAIT_MS", 5000) : 0;
    csw_budget wait = {.limit = wms > 0 ? (uint64_t)wms * 1000000 : 0};
    int late = 0;
    pthread_mutex_lock(&g_mu);
    gval *g = km_get(&g_cs, &k, h);
    if (!g && !prewarm && !(umask | smask) && atomic_load(&g_ca_busy)) {   // a published entry owns the result even if its fetch hasn't signed off
        pthread_mutex_unlock(&g_mu);
        late = !ca_wait(cs->key, async ? &wait : NULL);
        pthread_mutex_lock(&g_mu);
        g = km_get(&g_cs, &k, h);
    }
    if (late && (!g || g->busy)) {   // the driver is still at its fetch after the whole wait: skipped, as one that is still being made
        pthread_mutex_unlock(&g_mu);
        atomic_fetch_add_explicit(&g_as_skips, 1, memory_order_relaxed); vka_pso_wait = 1;
        return VK_NULL_HANDLE;
    }
    if (g) {
        if (!prewarm) pw_used(g);
        if (g->busy && (prewarm || (async && !csw_wait(g, cs->key, &wait)))) {   // (a frame dispatch: skipped when it is still not made after the wait)
            pthread_mutex_unlock(&g_mu);
            if (async) { atomic_fetch_add_explicit(&g_as_skips, 1, memory_order_relaxed); vka_pso_wait = 1; }
            return VK_NULL_HANDLE;
        }
        if (g->busy) busy_wait(g);
        VkPipeline p = g->p; pthread_mutex_unlock(&g_mu); return p;
    }
    g = calloc(1, sizeof *g); g->busy = 1; g->pw = (uint8_t)(prewarm != 0); g->tid = prewarm ? gettid() : 0; g->pw_hash = prewarm ? g_pw_build_hash : 0; km_put(&g_cs, &k, h, g);
    pthread_mutex_unlock(&g_mu);
    *made = 1;
    if (async) {
        pc_open();
        uint32_t smax = V.props.limits.maxComputeSharedMemorySize;
        if (V.cache_ctl && !(smax && cs->e->shared > smax)) {   // the cache-only try (one over the shared memory limit: cs_build says why it is not made)
            uint64_t t0 = now_ns();
            cs_result probe = cs_create(g_pc, VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, cs, lay, umask, smask, 0);
            VkPipeline p = probe.p; uint64_t dns = now_ns() - t0;
            pthread_mutex_lock(&g_mu);
            g_create_ns += dns;
            if (p) { g_ncs++; g_made++; g_frame_made++; g_probe_hit++; g_create_ms += dns / 1e6; g->p = p; g->busy = 0; pthread_cond_broadcast(&g_busy_cv); }
            else { g_probe_miss++; g_probe_miss_ns += dns; }
            pthread_mutex_unlock(&g_mu);
            if (p) cs_measure(CS_FRAME, probe.fb, probe.result, dns, (umask | smask) != 0);
            if (p) { pw_note_cs(cs, umask, smask, dns); return p; }
        }
        if (wms <= 0 || !csw_start(g, cs, lay, umask, smask)) cs_queue(g, cs, lay, umask, smask);
        pthread_mutex_lock(&g_mu); int done = csw_wait(g, cs->key, &wait); VkPipeline p = g->p; pthread_mutex_unlock(&g_mu);
        if (done) return p;   // (NULL: refused, cs_build logged it)
        atomic_fetch_add_explicit(&g_as_skips, 1, memory_order_relaxed); vka_pso_wait = 1;
        return VK_NULL_HANDLE;
    }
    cs_build(g, cs, lay, umask, smask, prewarm, 0);
    return __atomic_load_n(&g->p, __ATOMIC_ACQUIRE);
}
// gfx_cached's compute form: 1 the key has its entry or is never made (*made: this call made it), 0 the driver's cache lacks it
int cs_cached(vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask, int *made) {
    *made = 0;
    if (VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(cs->key)) return 1;   // (never made: cs_obtain)
    ckey k; memset(&k, 0, sizeof k); k.cs = cs; k.layout = lay->layout; k.umask = umask; k.smask = smask;
    uint64_t h = fnv(&k, sizeof k, 1469598103934665603ull);
    pthread_mutex_lock(&g_mu); int have = km_get(&g_cs, &k, h) != NULL; pthread_mutex_unlock(&g_mu);
    if (have) return 1;
    if ((umask | smask) && !vka_shader_img_ok(cs, umask, smask)) return 1;   // (a retyped module that cannot be made: nothing to make, as cs_obtain answers)
    uint32_t smax = V.props.limits.maxComputeSharedMemorySize;
    if (smax && cs->e->shared > smax) return 0;   // (cs_build's to refuse, with its line)
    pc_open();
    uint64_t t0 = now_ns();
    cs_result probe = cs_create(g_pc, VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, cs, lay, umask, smask, 0);
    VkPipeline p = probe.p;
    if (!p) return 0;
    uint64_t dns = now_ns() - t0;
    cs_measure(CS_PREP, probe.fb, probe.result, dns, (umask | smask) != 0);
    gval *g = calloc(1, sizeof *g);
    pthread_mutex_lock(&g_mu);
    int mine = g && !km_get(&g_cs, &k, h);   // (else a dispatch made it meanwhile: that one stays)
    if (mine) { g->p = p; g->pw = 1; g->pw_hash = g_pw_build_hash; km_put(&g_cs, &k, h, g); g_ncs++; g_made++; g_create_ms += dns / 1e6; }
    pthread_mutex_unlock(&g_mu);
    if (!mine) { int there = g != NULL; free(g); vk.vkDestroyPipeline(V.dev, p, NULL); return there; }
    *made = 1; return 1;
}
// A new compute entry g (busy) made and published. async: a frame-path miss made on an asynchronous thread (cs_queue), its time not the frame's
VkResult cs_build(gval *g, vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask, int prewarm, int async) {
    if (async) __atomic_store_n(&g->tid, gettid(), __ATOMIC_RELAXED);   // queued work has an owner only from here
    pc_open();
    uint64_t t0 = now_ns();
    cs_result built = {.result = VK_ERROR_FEATURE_NOT_PRESENT};
    int over = 0;
    // Shared memory past the device's limit is invalid usage (the driver may refuse, crash or run it with less). The translator keeps a program's shared memory past
    // DMSH_VK_SHARED_MAX in a storage buffer (DMSH_VK_KIND_SHARED_SPILL), and e->shared is then what stays in workgroup memory; a program still over this device's
    // limit (a library built before the spill, or a device under DMSH_VK_SHARED_MAX) is not made and its dispatches are skipped. docs/reference/shaders.md "Compute
    // programs over the device's shared memory". DM_VK_CS_SHARED_OVER=1 makes them anyway (an A/B: what the driver does with them)
    if (cs_shared_over(cs)) {
        over = 1;
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VRED("compute program %016llx takes %u bytes of shared memory, the device at most %u: not made, its dispatches are skipped (the first 16 are logged; the count is in the pipeline line)", (unsigned long long)cs->key, cs->e->shared, V.props.limits.maxComputeSharedMemorySize);
    } else {
        built = cs_create(g_pc, 0, cs, lay, umask, smask, 1);
        cs_measure(prewarm ? CS_PREP : async ? CS_ASYNC : CS_FRAME, built.fb, built.result, built.driver_ns, (umask | smask) != 0);
    }
    VkPipeline p = built.p; VkResult r = built.result;
    pthread_mutex_lock(&g_mu);
    if (over) { p = VK_NULL_HANDLE; g_ncs_over++; } else if (r) { p = VK_NULL_HANDLE; g_nfail++; } else { g_ncs++; g_made++; if (!prewarm && !async) g_frame_made++; }
    { uint64_t dns = now_ns() - t0; g_create_ms += dns / 1e6; if (!prewarm && !async) g_create_ns += dns; }
    __atomic_store_n(&g->p, p, __ATOMIC_RELEASE); __atomic_store_n(&g->busy, 0, __ATOMIC_RELEASE); pthread_cond_broadcast(&g_busy_cv);
    pthread_mutex_unlock(&g_mu);
    if (r && !over) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VRED("compute pipeline %016llx: %d; its dispatches are skipped", (unsigned long long)cs->key, r); }
    { double ms_ = (now_ns() - t0) / 1e6;
      static _Atomic int slow[CS_PATHS];
      unsigned path = prewarm ? CS_PREP : async ? CS_ASYNC : CS_FRAME;
      if (!r && ms_ > 50 && atomic_fetch_add(&slow[path], 1) < 200)
          VLOGQ(pso, "compute pipeline %016llx took %.0f ms%s (driver cache %s, image masks %016llx/%016llx, subgroup %u)",
               (unsigned long long)cs->key, ms_, prewarm ? " (prewarm)" : async ? " in the background (asynchronous)" : "",
               cs_cache_status(built.fb), (unsigned long long)umask, (unsigned long long)smask, built.subgroup);
      // (noted before the save, so the save that follows a long one has its key: until 2026-11-15 the save came first and the key waited for the next one)
      if (!prewarm && !r) pw_note_cs(cs, umask, smask, now_ns() - t0);   // (one not made stays out of the prewarm list)
      if (!prewarm && !r && ms_ > 1000) vka_pso_save(2); }
    return r;
}
VkPipeline vka_cs_pipeline(vka_shader *cs, const vka_layout *lay) { int made; return cs_obtain(cs, lay, 0, &made, 0, 0, 0); }
VkPipeline vka_cs_pipeline_spare(vka_shader *cs, const vka_layout *lay) {
    ckey k; memset(&k, 0, sizeof k); k.cs = cs; k.layout = lay->layout;
    uint64_t h = fnv(&k, sizeof k, 1469598103934665603ull);
    for (int again = 0;; again = 1) {
        pthread_mutex_lock(&g_mu);
        gval *g = km_get(&g_cs, &k, h);
        VkPipeline p = g && !g->busy ? g->p : VK_NULL_HANDLE; if (p) pw_used(g);
        if (!g && again && (g = calloc(1, sizeof *g))) {   // not in the driver's cache: asked for once
            g->busy = cs_async_on() && !cs_shared_over(cs); km_put(&g_cs, &k, h, g);
            int queue = g->busy; pthread_mutex_unlock(&g_mu);
            if (queue) cs_queue(g, cs, lay, 0, 0);
            return VK_NULL_HANDLE;
        }
        pthread_mutex_unlock(&g_mu);
        if (g || again) return p;
        int made; uint64_t t0 = now_ns();
        if (V.cache_ctl && cs_cached(cs, lay, 0, 0, &made) && made) pw_note_cs(cs, 0, 0, now_ns() - t0);   // (recorded as a dispatch's, so the next start makes it in its hold)
    }
}
// Import is a headless process. Only the driver's compiled cache survives it.
int vka_prepare_compute_pipeline(vka_shader *cs, const vka_layout *lay, uint64_t umask) {
    if (VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(cs->key)) return 0;
    if (umask && !vka_shader_img_ok(cs, umask, 0)) return 0;   // (cannot be retyped: play takes the program as it is)
    gval temporary = {0};
    VkResult r = cs_build(&temporary, cs, lay, umask, 0, 1, 0);
    // A device limit or a compiler refusal after both modes belongs to this item. Keep the other pipelines' checkpoint.
    if (vka_importing && (r == VK_ERROR_FEATURE_NOT_PRESENT || r == VK_ERROR_UNKNOWN)) return 0;
    if (!temporary.p) return umask ? 0 : -1;
    vk.vkDestroyPipeline(V.dev, temporary.p, NULL);
    return 1;
}
int vka_prepare_mesh_pipeline(uint64_t key, int form) {   // (private shaders: nothing of a library's thousands stays in memory)
    struct vka_lyh *held; vka_shader *parent = vka_memu_parent_open(key, &held);
    if (!parent) return 0;
    vka_shader *cs = vka_memu_private_cs(parent, form), *sh[VKA_NSTAGE] = {[5] = cs}; vka_layout lay;
    int made = cs && layout_slow(sh, 1, 0, &lay, 0) && vka_prepare_compute_pipeline(cs, &lay, 0) > 0;
    if (cs) vka_memu_free_cs(cs);
    vka_memu_parent_close(parent, held);
    return made;
}
// Turnip keeps shader private memory at the device's high-water mark, even on a cache
// hit. Compile on a disposable device. Only serialized cache data crosses devices.
static double hc_unmapped(void) {
    uint64_t bytes;
    return vka_kgsl_counter("gpumem_unmapped", &bytes) ? bytes / 1048576.0 : -1;
}
static double g_hc_before;
// On a cold start there is no accepted mapping to confirm the driver's by-reference
// import. Test an empty cache first: an eager import of the real cache would itself
// allocate all the shader private memory on the game device.
static const char *hc_game_reason(void) {
    if (!VKA_ENV("DM_VK_HOLD_COMPUTE_DEVICE", 1)) return "DM_VK_HOLD_COMPUTE_DEVICE=0";
    if (V.driver_id != VK_DRIVER_ID_MESA_TURNIP) return "driver ID is not Turnip";
    if (!g_pc) return "no game pipeline cache";
    if (!g_pc_lib) return g_pc_path[0] ? "no shader library ID" : "cache file disabled";
    if (g_pc_map) return NULL;
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache probe;
    if (vk.vkCreatePipelineCache(V.dev, &ci, NULL, &probe)) return "empty cache creation failed";
    uint32_t header[64]; size_t n = sizeof header;
    VkResult r = vk.vkGetPipelineCacheData(V.dev, probe, &n, header);
    vk.vkDestroyPipelineCache(V.dev, probe, NULL);
    if (r || !n) return "empty cache export failed";
    vka_pc_ref ref = {VKA_PC_REF_STYPE, NULL, 1, 0};
    ci.pNext = &ref; ci.pInitialData = header; ci.initialDataSize = n;
    if (vk.vkCreatePipelineCache(V.dev, &ci, NULL, &probe)) return "by-reference probe creation failed";
    vk.vkDestroyPipelineCache(V.dev, probe, NULL);
    return ref.honoured ? NULL : "by-reference cache request ignored";
}
static void hc_destroy(hc_device *h) {
    if (h->dev) {
        if (h->cache) h->fn.vkDestroyPipelineCache(h->dev, h->cache, NULL);
        if (h->saved) h->fn.vkDestroyPipelineCache(h->dev, h->saved, NULL);
        if (h->bitmap) h->fn.vkDestroyDescriptorSetLayout(h->dev, h->bitmap, NULL);
        if (h->pool) h->fn.vkDestroyDescriptorSetLayout(h->dev, h->pool, NULL);
        h->destroy(h->dev, NULL);   // no work was submitted
    }
    h->dev = VK_NULL_HANDLE;
}
// The game's saved cache file as a second cache of the temporary device, by reference into the mapping the game's own cache already uses: hc_build asks it before it compiles.
// Without it a record that began again (a changed switch, another library) spent every start's 20 s compiling what the file held: Ocarina of Time 412 of 4128 a start, the
// file not a byte larger (2026-12-24). A driver that would copy the entries gets none
static void hc_saved(hc_device *h) {
    if (!g_pc_map || !V.cache_ctl) return;
    vka_pc_ref ref = {VKA_PC_REF_STYPE, NULL, 1, 0};
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .pNext = &ref, .initialDataSize = g_pc_map_len, .pInitialData = g_pc_map};
    uint64_t t0 = now_ns();
    VkPipelineCache c = VK_NULL_HANDLE;
    if (h->fn.vkCreatePipelineCache(h->dev, &ci, NULL, &c)) return;   // (every program is compiled, as without it)
    if (ref.honoured) h->saved = c; else h->fn.vkDestroyPipelineCache(h->dev, c, NULL);
    madvise((void *)g_pc_map, g_pc_map_len, MADV_PAGEOUT);
    VLOGQ(pso, "hold compute: the saved cache %s (%.0f ms)", h->saved ? "is asked before a compile" : "cannot be read in place", (now_ns() - t0) / 1e6);
}
void hc_start(void) {
    g_hc_before = hc_unmapped();
    const char *reason = hc_game_reason();
    if (reason) { VLOG("hold compute: using game device (%s)", reason); return; }
    hc_device *h = &g_hc;
    const char *step = "vkCreateDevice";
    VkDevice dev;
    VkResult r = vka_hold_device(&dev);
    if (r) goto failed;
    h->dev = dev;
    h->destroy = (PFN_vkDestroyDevice)vk.vkGetDeviceProcAddr(dev, "vkDestroyDevice");
#define HC_LOAD(f) h->fn.f = (PFN_##f)vk.vkGetDeviceProcAddr(dev, #f)
    HC_LOAD(vkCreateDescriptorSetLayout); HC_LOAD(vkDestroyDescriptorSetLayout);
    HC_LOAD(vkCreatePipelineLayout); HC_LOAD(vkDestroyPipelineLayout);
    HC_LOAD(vkCreatePipelineCache); HC_LOAD(vkDestroyPipelineCache); HC_LOAD(vkGetPipelineCacheData);
    HC_LOAD(vkCreateComputePipelines); HC_LOAD(vkDestroyPipeline); HC_LOAD(vkDestroyShaderModule);
#undef HC_LOAD
    step = "descriptor layouts";
    r = vka_pool_layouts(dev, h->fn.vkCreateDescriptorSetLayout, &h->pool, &h->bitmap);
    if (r) goto failed;
    // Export only compute entries. A seed would duplicate the entire graphics
    // cache in a second mapping for the session. All prior entries stay in g_pc.
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache cache;
    step = "pipeline cache";
    r = h->fn.vkCreatePipelineCache(dev, &ci, NULL, &cache);
    if (r) goto failed;
    h->cache = cache;
    hc_saved(h);
    // Each worker fills its own slot. Include the accepted file's hashes in the
    // replacement stamp only when the merge succeeds (g_pck is immutable until then).
    h->stamp = calloc((size_t)g_hc_n + g_pck.n, sizeof *h->stamp);
    if (!h->stamp) { step = "cache stamp"; r = VK_ERROR_OUT_OF_HOST_MEMORY; goto failed; }
    g_hc_private = 1;
    return;
failed:
    hc_destroy(h);
    VRED("hold compute: temporary device setup failed at %s (%d), using game device", step, r);
}
int hc_build(unsigned i) {
    hc_device *h = &g_hc;
    vka_shader *cs = vka_hold_shader(g_hc_keys[i]);
    if (!cs || cs_shared_over(cs)) { free(cs); return HC_SKIPPED; }
    vka_shader *sh[VKA_NSTAGE] = {[5] = cs};
    vka_layout lay = {0};
    int made = -1;
    if (layout_make(sh, 1, 0, &lay, 0, h)) {
        VkShaderModule mod = vka_hold_module(h->dev, cs);
        if (mod) {
            cs_result b = {0};
            if (h->saved) b = cs_compile(h->dev, h->fn.vkCreateComputePipelines, h->saved, VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, cs, &lay, mod, 0);
            int have = b.p != VK_NULL_HANDLE;
            if (!have) b = cs_compile(h->dev, h->fn.vkCreateComputePipelines, h->cache, 0, cs, &lay, mod, 1);
            cs_measure(CS_PREP, b.fb, b.result, b.driver_ns, 0);
            if (b.p) { h->fn.vkDestroyPipeline(h->dev, b.p, NULL); made = have ? HC_PRESENT : HC_MADE; }
            else VRED_ONCE("hold compute: pipeline %016llx: %d", (unsigned long long)cs->key, b.result);
            h->fn.vkDestroyShaderModule(h->dev, mod, NULL);
        }
        h->fn.vkDestroyPipelineLayout(h->dev, lay.layout, NULL);
    }
    if (lay.set0) h->fn.vkDestroyDescriptorSetLayout(h->dev, lay.set0, NULL);
    if (made == HC_MADE) h->stamp[i] = (vka_pck_ent){cs->key, vka_shader_content(cs->key)};
    free(cs);
    return made;
}
// No writers left on the compiler device. Reserve real file space, including for
// small caches, and keep this inode separate from the saver's staging file.
static int hc_export(hc_device *h, vka_cache_snapshot *s) {
    char path[1100]; snprintf(path, sizeof path, "%s.hold", g_pc_path);
    size_t n = 0;
    return !h->fn.vkGetPipelineCacheData(h->dev, h->cache, &n, NULL) && n &&
           vka_cache_snapshot_alloc(s, path, n, 1) &&
           !h->fn.vkGetPipelineCacheData(h->dev, h->cache, &n, s->data) && n == s->capacity &&
           vka_cache_header_matches(s->data, n, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, V.props.vendorID, V.props.deviceID, V.props.pipelineCacheUUID);
}
static int hc_merge(vka_cache_snapshot *s, unsigned made) {
    if (g_pc_compute_n >= HC_MAP_MAX) return 0;
    vka_pc_ref ref = {VKA_PC_REF_STYPE, NULL, 1, 0};
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .pNext = &ref,
                                    .initialDataSize = s->capacity, .pInitialData = s->data};
    VkPipelineCache src;
    if (vk.vkCreatePipelineCache(V.dev, &ci, NULL, &src)) return 0;
    size_t n = 0;
    // Mesa can skip a raw object on allocation failure. For Turnip's equal-size
    // compute keys, reordering changes only the last blob's padding (8-byte alignment).
    int ok = ref.honoured && !vk.vkGetPipelineCacheData(V.dev, src, &n, NULL) &&
             n > sizeof(VkPipelineCacheHeaderVersionOne) + sizeof(uint32_t) && n + 7 >= s->capacity;
    if (ok) {
        PFN_vkMergePipelineCaches merge = (PFN_vkMergePipelineCaches)vk.vkGetDeviceProcAddr(V.dev, "vkMergePipelineCaches");
        // Even a partial merge may retain references into this mapping.
        pthread_mutex_lock(&g_save_mu);
        if (pc_host_sync()) pthread_rwlock_wrlock(&g_pc_access);
        ok = merge(V.dev, g_pc, 1, &src) == VK_SUCCESS;
        if (pc_host_sync()) pthread_rwlock_unlock(&g_pc_access);
        unsigned slot = g_pc_compute_n++;
        g_pc_compute[slot].data = s->data; g_pc_compute[slot].len = s->capacity; s->data = NULL;
        // The checkpoint reads these pages next. save_now pages them out after the copy.
        if (!ok) madvise(g_pc_compute[slot].data, g_pc_compute[slot].len, MADV_PAGEOUT);
        if (ok) {
            unsigned written = 0;
            for (unsigned i = 0; i < g_hc_n; i++)
                if (g_hc.stamp[i].hash) g_hc.stamp[written++] = g_hc.stamp[i];
            if (g_pck.n) memcpy(g_hc.stamp + written, g_pck.ent, g_pck.n * sizeof *g_pck.ent);
            free(g_pck.ent); g_pck.ent = g_hc.stamp; g_hc.stamp = NULL;
            g_pck.n += written;
            g_pc_persisted = 0;
            atomic_fetch_add(&g_made, made);
        }
        pthread_mutex_unlock(&g_save_mu);
    }
    vk.vkDestroyPipelineCache(V.dev, src, NULL);
    return ok;
}
int hc_finish(unsigned made) {
    hc_device *h = &g_hc;
    double built = hc_unmapped();
    vka_cache_snapshot s = {.fd = -1};
    int transfer = g_hc_private && made;
    int exported = transfer && hc_export(h, &s);
    hc_destroy(h);
    int ok = !transfer || (exported && !vka_hung() && hc_merge(&s, made));
    free(h->stamp);
    vka_cache_snapshot_close(&s);
    VLOG("hold compute: %s device, KGSL unmapped MiB before %.1f built %.1f after %.1f, transfer %s",
         g_hc_private ? "temporary" : "game", g_hc_before, built, hc_unmapped(),
         !ok ? "failed" : transfer ? "merged" : "none");
    return ok;
}
// A deliberate exit can kill a worker inside the driver. Its next prepare may retry the shader.
void vka_pso_clean_exit(void) {
    if (build_exited()) return;
    pthread_mutex_lock(&g_unf_mu);
    g_spec_exiting = 1;
    if (g_busy.n) { unlink(g_busy_path); g_busy.n = 0; }
    pthread_mutex_unlock(&g_unf_mu);
}
// ---------- Prepared compute programs fetched before their first dispatch (DM_VK_CS_AHEAD) ----------
// The preparation leaves every compute program, and every task and mesh shader's compute form, in the driver's cache, but a fetch from there costs far more in play than at a
// start: the cache's pages went back after the start (pc_map_release), so the drawing thread waits for flash, one program after the other. Kirby Air Riders' race
// (the Thor, Dev 775): 692 of them, all in the cache, 4.3 ms each where the boot hold needs 0.23, 39 in the longest frame (175 of its 261 ms). Ocarina of Time without a
// recorded list: 305 of 1.4 ms.
// Kirby creates its 8,092 compute programs when it starts, so a program's creation says nothing about its use. Its bind does (nvnCommandBufferBindProgram, mtl_prog_bound):
// the game records a command buffer before the replay reaches it. DM_VK_CS_AHEAD=<n> threads (restart, 3; 0 off) then make the program's pipeline from the driver's cache
// alone. A cache miss leaves the program to its dispatch. If still fetching then, ca_wait shares the dispatch's wait with csw_wait.
enum { CA_MAX = 8, CA_QUEUE = 4096, CA_SLOW_MISS_NS = 20000000 };
static pthread_mutex_t g_ca_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ca_cv = PTHREAD_COND_INITIALIZER, g_ca_done = PTHREAD_COND_INITIALIZER;
static uint64_t g_ca_q[CA_QUEUE], g_ca_now[CA_MAX], g_ca_late[CA_MAX];
static uint32_t g_ca_head, g_ca_tail;
static int g_ca_threads = -1;   // under g_ca_mu; now: the keys in work, late: those a dispatch gave up waiting for
static _Atomic int g_ca_busy, g_ca_off;
static _Atomic uint64_t g_ca_made, g_ca_ns, g_ca_waits, g_ca_wait_ns;
static pid_t g_ca_tid[CA_MAX];

static void ca_now(int slot, uint64_t key) { pthread_mutex_lock(&g_ca_mu); g_ca_now[slot] = key; g_ca_late[slot] = 0; pthread_cond_broadcast(&g_ca_done); pthread_mutex_unlock(&g_ca_mu); }
static void ca_one(int slot, uint64_t key) {
    vka_shader *s = vka_shader_by_key(key); if (!s || !s->e) return;
    if (s->e->stage == DMSH_VK_STAGE_TS || s->e->stage == DMSH_VK_STAGE_MS) {   // the forms vka_memu_batch asks for; the component-major one depends on the arena's size, which only the draw knows
        if (!V.memu || VKA_ENV("DM_VK_MESH_EMU_SOA", 0)) return;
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
int ca_line(char *out, size_t n) {
    uint64_t m = atomic_load(&g_ca_made), w = atomic_load(&g_ca_waits);
    return m | w ? snprintf(out, n, ", compute programs ahead (DM_VK_CS_AHEAD): %llu fetched, %.2f ms each, %llu waited for at their dispatch (%.1f ms)", (unsigned long long)m,
                            m ? atomic_load(&g_ca_ns) / 1e6 / m : 0.0, (unsigned long long)w, atomic_load(&g_ca_wait_ns) / 1e6) : 0;
}
#endif
