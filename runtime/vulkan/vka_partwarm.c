// Pipelines, one part: the plan of the parts pass (vka_psopartjobs.c) reads and rewrites every pixel shader of the game to tell which forms it needs, 254 s on one core for
// Resident Evil Requiem's 152,067 pairs. The workers make the same modules for a few pairs at a time just before the plan asks for them; the plan and its order do not change.
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
#include "vka_psoparts.h"
int g_pt_workers;
static void on_workers(void *(*work)(void *), void *arg, uint32_t n) {   // this thread and up to g_pt_workers - 1 more, for n items
    pthread_t th[VKPG_CAP_MAX]; int nt = 0;
    while (nt + 1 < g_pt_workers && nt + 1 < VKPG_CAP_MAX && (uint32_t)nt + 1 < n && !vka_compiler_thread(&th[nt], work, arg)) nt++;
    work(arg);
    for (int i = 0; i < nt; i++) pthread_join(th[i], NULL);
}
// The app ends a pass that shows no progress for 20 minutes (GpuPrepareService.java StallWatch), and before the plan is made there is no count to show: this record's time says it goes on
void pt_alive(void) {
    static _Atomic uint64_t last; uint64_t now = now_ns(), was = atomic_load(&last);
    const char *base = getenv("DM_VK_IMPORT_PROGRESS"); char path[1100];
    if (!base || now - was < 30000000000ull || !atomic_compare_exchange_strong(&last, &was, now) || snprintf(path, sizeof path, "%s.plan", base) >= (int)sizeof path) return;
    vka_cache_replace(path, "1\n", 2);
}
static struct { vka_shader *sh[2 * PT_WARM]; int n, typed; _Atomic int next; } g_warm;   // the planning thread's; the workers run only inside pt_warm and pt_warm_base
static void *base_main(void *a) {
    (void)a;
    for (int i; (i = atomic_fetch_add(&g_warm.next, 1)) < g_warm.n;) vka_shader_module(g_warm.sh[i], DMSH_VK_MOD_BASE);
    return NULL;
}
static void *warm_main(void *a) {
    (void)a;
    for (int i; (i = atomic_fetch_add(&g_warm.next, 1)) < g_warm.n;) {
        vka_shader *s = g_warm.sh[i]; uint64_t tex[PT_MASKS] = {0};
        if (g_warm.typed) pt_masks(s, tex);
        for (int k = 0; k < PT_MASKS; k++) if (tex[k] && (!k || tex[k] != tex[PT_ALL]))   // (one made twice is found the second time)
            vka_shader_tex_module(s, &(vka_texmod_key){.variant = DMSH_VK_MOD_BASE, .frz = -1, .tex_u = tex[k]});
        if (tex[PT_ALL]) vka_shader_module(s, DMSH_VK_MOD_BASE);   // (pt_pick compares)
        if (vka_nvn_stage(s->e->stage) != 1) continue;
        for (int v = DMSH_VK_MOD_UINT; v < DMSH_VK_MOD_DUAL; v++) if (vka_shlib_module(s->lib, s->e, v) && vka_shader_whole_form(s, v)) { vka_shader_module(s, v); vka_shader_module(s, DMSH_VK_MOD_BASE); }   // (pt_pick compares the two)
        vka_shader_part_twins(s);
    }
    return NULL;
}
static int warm_order(const void *a, const void *b) { uintptr_t x = (uintptr_t)*(vka_shader *const *)a, y = (uintptr_t)*(vka_shader *const *)b; return (x > y) - (x < y); }
void pt_warm_end(void) { if (g_warm.n) vka_shader_unpin(g_warm.sh, g_warm.n); g_warm.n = 0; }
// The shaders of these pairs (at most PT_WARM) that no plan has read yet. Their modules stay until pt_warm_end
void pt_warm(const ptpair *p, uint32_t n, int typed) {
    pt_warm_end();
    if (g_pt_workers < 2) return;
    int all = 0;
    for (uint32_t i = 0; i < n; i++) for (int k = 0; k < 2; k++) {
        const uint64_t key = k ? p[i].fs : p[i].vs; vka_shader *s = key && !vka_pso_prep_skip(key) ? vka_shader_by_key(key) : NULL;
        if (s && !s->part_warm && !s->gen && !s->own_mod && (s->e->stage == DMSH_VK_STAGE_VS || s->e->stage == DMSH_VK_STAGE_FS)) g_warm.sh[all++] = s;
    }
    qsort(g_warm.sh, (size_t)all, sizeof *g_warm.sh, warm_order);
    for (int i = 0; i < all; i++) if (!i || g_warm.sh[i] != g_warm.sh[g_warm.n - 1]) g_warm.sh[g_warm.n++] = g_warm.sh[i];
    if (!g_warm.n) return;
    vka_shader_pin(g_warm.sh, g_warm.n); g_warm.typed = typed; atomic_store(&g_warm.next, 0);
    for (int i = 0; i < g_warm.n; i++) g_warm.sh[i]->part_warm = 1;
    on_workers(warm_main, NULL, (uint32_t)g_warm.n);
}
// The plain modules of a geometry shader and its next vertex shaders (at most PT_WARM), which name their programs (pt_geo_programs)
void pt_warm_base(vka_shader *const *sh, uint32_t n) {
    pt_warm_end();
    if (g_pt_workers < 2) return;
    memcpy(g_warm.sh, sh, n * sizeof *sh); g_warm.n = (int)n;
    vka_shader_pin(g_warm.sh, g_warm.n); atomic_store(&g_warm.next, 0);
    on_workers(base_main, NULL, n);
}
// Where a game's files name no pairs, pt_any asks for every shader of its library, and making one unpacks and reads its module (make_new): minutes on one core before the plan
// begins, in each process that goes on. The workers make them first. One made twice at once is kept once (sh_settle), and pt_any then asks in its own order, so the pairs are the same
typedef struct { const uint64_t *keys; uint32_t n; _Atomic uint32_t next; } pt_loads;
static void *load_main(void *a) {
    pt_loads *l = a;
    for (uint32_t i; (i = atomic_fetch_add(&l->next, 1)) < l->n;) { vka_shader_by_key(l->keys[i]); if (!(i % PT_WARM)) pt_alive(); }
    return NULL;
}
void pt_load(const uint64_t *keys, uint32_t n) { pt_loads l = {.keys = keys, .n = n}; on_workers(load_main, &l, n); }
#endif
