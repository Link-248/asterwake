// Pipelines, one part: the plan of the parts pass (vka_psopartjobs.c) reads and rewrites every pixel shader of the game to tell which forms it needs, 254 s on one core for
// Resident Evil Requiem's 152,067 pairs. The workers make the same modules for a few pairs at a time just before the plan asks for them; the plan and its order do not change.
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
#include "vka_psoparts.h"
int g_pt_workers;
static struct { vka_shader *sh[2 * PT_WARM]; int n; _Atomic int next; } g_warm;   // the planning thread's; the workers run only inside pt_warm
static void *warm_main(void *a) {
    (void)a;
    for (int i; (i = atomic_fetch_add(&g_warm.next, 1)) < g_warm.n;) {
        vka_shader *s = g_warm.sh[i]; uint64_t tex[2] = {0};
        if (vka_shader_int_uses(s, &tex[0], &tex[1])) for (int k = 0; k < 2; k++) if (tex[k] && (!k || tex[1] != tex[0]))
            vka_shader_tex_module(s, &(vka_texmod_key){.variant = DMSH_VK_MOD_BASE, .frz = -1, .tex_u = tex[k]});
        if (vka_nvn_stage(s->e->stage) != 1) continue;
        for (int v = DMSH_VK_MOD_UINT; v < DMSH_VK_MOD_DUAL; v++) if (vka_shlib_module(s->lib, s->e, v)) vka_shader_module(s, v);
        vka_shader_part_twins(s);
    }
    return NULL;
}
static int warm_order(const void *a, const void *b) { uintptr_t x = (uintptr_t)*(vka_shader *const *)a, y = (uintptr_t)*(vka_shader *const *)b; return (x > y) - (x < y); }
void pt_warm_end(void) { if (g_warm.n) vka_shader_unpin(g_warm.sh, g_warm.n); g_warm.n = 0; }
// The shaders of these pairs (at most PT_WARM) that no plan has read yet. Their modules stay until pt_warm_end
void pt_warm(const ptpair *p, uint32_t n) {
    pt_warm_end();
    if (g_pt_workers < 2) return;
    int all = 0; pthread_t th[VKPG_CAP_MAX]; int nt = 0;
    for (uint32_t i = 0; i < n; i++) for (int k = 0; k < 2; k++) {
        const uint64_t key = k ? p[i].fs : p[i].vs; vka_shader *s = key && !vka_pso_prep_skip(key) ? vka_shader_by_key(key) : NULL;
        if (s && !s->int_known && !s->gen && !s->own_mod && (s->e->stage == DMSH_VK_STAGE_VS || s->e->stage == DMSH_VK_STAGE_FS)) g_warm.sh[all++] = s;
    }
    qsort(g_warm.sh, (size_t)all, sizeof *g_warm.sh, warm_order);
    for (int i = 0; i < all; i++) if (!i || g_warm.sh[i] != g_warm.sh[g_warm.n - 1]) g_warm.sh[g_warm.n++] = g_warm.sh[i];
    if (!g_warm.n) return;
    vka_shader_pin(g_warm.sh, g_warm.n); atomic_store(&g_warm.next, 0);
    while (nt + 1 < g_pt_workers && nt + 1 < g_warm.n && !vka_compiler_thread(&th[nt], warm_main, NULL)) nt++;
    warm_main(NULL);
    for (int i = 0; i < nt; i++) pthread_join(th[i], NULL);
}
// The library's shaders made on all workers, before pt_any asks for each in turn. Making one unpacks and reads its module (make_new). The table they go in has its own lock, and one
// made twice at once is kept once (sh_settle), so the pairs and their order stay the same
typedef struct { const uint64_t *keys; uint32_t n; _Atomic uint32_t next; } pt_loads;
static void *load_main(void *a) {
    pt_loads *l = a;
    for (uint32_t i; (i = atomic_fetch_add(&l->next, 1)) < l->n;) vka_shader_by_key(l->keys[i]);
    return NULL;
}
void pt_load(const uint64_t *keys, uint32_t n) {
    if (g_pt_workers < 2 || n < 2) return;
    pt_loads l = {.keys = keys, .n = n}; pthread_t th[VKPG_CAP_MAX]; int nt = 0;
    while (nt + 1 < g_pt_workers && nt + 1 < VKPG_CAP_MAX && (uint32_t)nt + 1 < n && !vka_compiler_thread(&th[nt], load_main, &l)) nt++;
    load_main(&l);
    for (int i = 0; i < nt; i++) pthread_join(th[i], NULL);
}
#endif
