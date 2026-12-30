// Pipelines, one part: pipelines put together from libraries of their stages (VK_EXT_graphics_pipeline_library), also ahead of their first use
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
typedef struct { uint8_t topo; uint32_t vin_static; uint8_t va[sizeof(((vka_gkey *)0)->va)], vb[sizeof(((vka_gkey *)0)->vb)]; } vikey;
typedef struct { uint32_t cfmt[8], dfmt, sfmt; uint8_t ncolor, samples, a2c, logic_en, logic_op, vin_static, att[8][8]; uint16_t disabled_samples; } fokey;
static kmap g_lib[NLIB] = {{.klen = sizeof(vikey)}, {.klen = sizeof(prekey)}, {.klen = sizeof(fskey)}, {.klen = sizeof(fokey)}, {.klen = sizeof(prefskey)}};
static uint64_t g_nlib[NLIB], g_nlinked, g_nopt;
static double g_lib_ms, g_link_ms;
static const char *const g_lib_name[NLIB] = {"vertex input", "pre-rasterization", "fragment shader", "fragment output", "pre-rasterization + fragment shader"};
unsigned g_pre_adapt;
static int g_pre_probed, g_pre_refused;
static _Atomic int g_gpl_off;
// With classic render passes (DM_VK_CLASSIC_RP) too: until 2026-11-11 they turned the libraries off, so every pipeline the cache lacked was made whole and optimized, and
// the asynchronous threads (DM_VK_PSO_ASYNC), meant to link, compiled whole pipelines instead (Turnip on the Adreno 840: 0.2-3.8 s each in Ocarina of Time's market,
// a backlog of 431 that drained for minutes). The libraries take the pipeline's render pass instead (gpl_link)
int gpl_on(void) { return V.gpl && !atomic_load(&g_gpl_off); }
// A library's map value: the library, LIB_REFUSED (the driver refused it: the whole pipeline is made instead) or LIB_BUSY (a thread is making it). Several threads link
// (the replay thread, the DM_VK_PSO_ASYNC threads) and often miss the same part at once (one fragment shader under many vertex shaders): the first claims the key with
// LIB_BUSY and makes it, the others wait for it on g_lib_cv instead of compiling it again (each copy a slow compile, a second map entry and a leaked library). A thread
// holds at most one claim and gives it up before it asks for its next part, so the waits cannot form a cycle
#define LIB_REFUSED ((void *)(uintptr_t)1)
#define LIB_BUSY ((void *)(uintptr_t)2)
static pthread_cond_t g_lib_cv = PTHREAD_COND_INITIALIZER;
// Held for reading from a link's look-up of its libraries until the driver has joined them (gpl_link); la_sweep takes a library out of its map only with it held for writing
static pthread_rwlock_t g_lib_use = PTHREAD_RWLOCK_INITIALIZER;
// The shader libraries made ahead (DM_VK_PSO_LIBS_AHEAD, la_main below): g_la_self marks its thread. A frame path that waits for the part that thread is making waits for a
// nice-10 build: the thread is raised to the waiter's priority for the rest of it (la_main puts itself back at nice 10 before its next job), as busy_wait does for prewarm.
// g_la_claim[i]: the part thread i is making now (kind under g_mu; -1 none); g_la_self is 1 + its slot (DM_VK_PSO_LIBS_AHEAD=<n> threads, at most LA_MAX)
enum { LA_MAX = 8 };
static _Thread_local int g_la_self;
static struct { _Atomic pid_t tid; int kind; uint64_t h; } g_la_claim[LA_MAX];
static _Atomic uint64_t g_la_made_pre, g_la_made_fs, g_la_ns, g_la_max_ns;
static void la_raise(int kind, uint64_t h) {   // caller holds g_mu
    for (int i = 0; i < LA_MAX; i++) {
        pid_t t = atomic_load(&g_la_claim[i].tid);
        if (t <= 0 || g_la_claim[i].kind != kind || g_la_claim[i].h != h) continue;
        errno = 0; int me = getpriority(PRIO_PROCESS, 0); if (!(me == -1 && errno)) setpriority(PRIO_PROCESS, (id_t)t, me);
    }
}
// A slow shader part (lib_make, LIB_WHY_MS): was its shader compiled before under another key, and in what do those keys differ (caller holds g_mu). Dark Link (2026-11-28): a known
// heavy shader compiled again for a new draw, and nothing said whether its layout (set 0 is the union of both shaders' bindings, and Turnip puts each binding's offset in the
// code) or draw state (alpha test, samples) made the key new
// ponytail: a scan of one map, only at a compile over 1 s; index the parts by module if it is ever needed more often
static void lib_why(int kind, const void *key, char *out, size_t cap) {
    static const char *const name[] = {"layout", "subgroup size", "specialization", "render pass", "depth clamp", "polygon mode", "tessellation", "vertex input", "alpha test", "samples", "alpha to coverage", "provoking vertex"};
#define PRE_OF(k) (kind == L_FS ? NULL : kind == L_PRE ? (const prekey *)(k) : &((const prefskey *)(k))->pre)
#define FS_OF(k) (kind == L_PRE ? NULL : kind == L_FS ? (const fskey *)(k) : &((const prefskey *)(k))->fs)
    const prekey *p = PRE_OF(key); const fskey *f = FS_OF(key);
    unsigned n = 0, d = 0;
    const kmap *m = &g_lib[kind];
    for (size_t i = 0; i < m->cap; i++) {
        const void *k = m->e[i].key;
        if (!k || !m->e[i].val || !memcmp(k, key, m->klen)) continue;
        const prekey *q = PRE_OF(k); const fskey *g = FS_OF(k);
        if ((p && memcmp(p->mod_id, q->mod_id, sizeof p->mod_id)) || (f && f->mod_id != g->mod_id)) continue;   // another shader
        n++;
        if (p) d |= (p->layout != q->layout) | (!!memcmp(p->pin, q->pin, sizeof p->pin)) << 1 | (!!memcmp(p->gl, q->gl, sizeof p->gl)) << 2 | (p->rp != q->rp) << 3
                  | (p->depth_clamp != q->depth_clamp) << 4 | (p->poly_mode != q->poly_mode) << 5 | (p->tess != q->tess || p->patch_cp != q->patch_cp) << 6 | (p->vin_static != q->vin_static) << 7
                  | (p->provoking_last != q->provoking_last) << 11;
        if (f) d |= (f->layout != g->layout) | (f->pin != g->pin) << 1 | (f->rp != g->rp) << 3 | (f->vin_static != g->vin_static) << 7 | (f->afunc != g->afunc) << 8
                  | (f->samples != g->samples) << 9 | (f->a2c != g->a2c) << 10;
    }
#undef PRE_OF
#undef FS_OF
    if (!n) { snprintf(out, cap, "its shader's first part: nothing to share"); return; }
    size_t o = (size_t)snprintf(out, cap, "its shader was compiled %u time%s before under another key, differing in:", n, n == 1 ? "" : "s");
    for (unsigned b = 0; b < sizeof name / sizeof name[0]; b++) if (d & (1u << b) && o < cap) o += (size_t)snprintf(out + o, cap - o, " %s", name[b]);
}
_Thread_local VkPipelineCache t_part_pc[2];
_Thread_local int t_part_try, t_part_alone;   // alone: the only compile of the pass now, so a crash is this shader's
__thread int t_part_wait;   // this thread waits for a part another one is loading, also in a try without a compile (parts_stored: never the frame path)
_Thread_local uint32_t t_part_raw[2];   // unpacked bytes staged in t_part_pc, charged only when installed
static int lib_publish(void **slot, VkPipeline p, int cached, int kind, const void *key, size_t klen, uint64_t h);
static VkPipeline lib_make(int kind, const void *key, size_t klen, VkGraphicsPipelineCreateInfo *ci, VkGraphicsPipelineLibraryFlagsEXT part, int *refused, uint64_t vs, uint64_t fs, const uint64_t *ids, int cached) {   // ids: gpl_parts.id, NULL for a part without shaders
    const uint64_t id[2] = {ids && kind != L_FS ? ids[0] : 0, ids && kind != L_PRE ? ids[1] : 0};
    if (ids && crash_skip(id[0], id[1], vs, fs)) return VK_NULL_HANDLE;
    uint64_t h = fnv(key, klen, 1469598103934665603ull);
    void *hit = NULL; VkPipelineCache own = t_part_pc[kind == L_FS];
    unsigned adapt = 0;
    if (cached == PART_STORE && !own) return VK_NULL_HANDLE;
    if (cached != PART_STORE) {
        pthread_mutex_lock(&g_mu);
        while ((hit = km_get(&g_lib[kind], key, h)) == LIB_BUSY) {
            if (cached && !t_part_wait) { pthread_mutex_unlock(&g_mu); return VK_NULL_HANDLE; }
            if (!g_la_self) la_raise(kind, h);
            pthread_cond_wait(&g_lib_cv, &g_mu);
        }   // (looked up again: an adaptation may have emptied the map meanwhile)
        if (!hit && t_known && kind != L_VI && kind != L_FO) { pthread_mutex_unlock(&g_mu); return VK_NULL_HANDLE; }   // (emptied since parts_known: there is no module to make it from)
        adapt = g_pre_adapt;
        if (!hit) { void **s = km_slot(&g_lib[kind], key, h); if (s) *s = LIB_BUSY; else km_put(&g_lib[kind], key, h, LIB_BUSY);   // (s: a try without a compile left the key without a part)
                    if (g_la_self) { g_la_claim[g_la_self - 1].kind = kind; g_la_claim[g_la_self - 1].h = h; } }
        pthread_mutex_unlock(&g_mu);
        if (hit) return hit == LIB_REFUSED ? VK_NULL_HANDLE : (VkPipeline)hit;
    }
    int shp = kind == L_PRE || kind == L_PREFS;
    VkGraphicsPipelineLibraryCreateInfoEXT li = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, .pNext = shp && (g_pre_adapt & A_NORI) ? NULL : ci->pNext, .flags = part};
    ci->pNext = &li; ci->flags |= VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | (g_pre_adapt & A_RETAIN ? VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT : 0)
                                | (cached == PART_CACHED || t_part_try ? VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT : 0);
    // Private [tu-pair-v1] contract. The driver may omit only an alternate program
    // that cannot be selected when the sole other stage is a vertex shader.
    VkBaseInStructure pair = {(VkStructureType)0x41574331, (const VkBaseInStructure *)&li};
    if (kind == L_FS && ((const fskey *)key)->paired) ci->pNext = &pair;
    uint64_t t0 = now_ns();
    if (cached == PART_STORE && t_part_alone) spec_begin(vs ? vs : fs);
    int bs = build_begin(g_lib_name[kind], vs, fs, id);
    VkPipeline p = VK_NULL_HANDLE; VkResult r = pc_graphics(own ? own : shp && (g_pre_adapt & A_NOCACHE) ? VK_NULL_HANDLE : g_pc, ci, &p);
    build_end(bs);
    ci->pNext = li.pNext;
    if (cached == PART_STORE) {
        if (t_part_alone) spec_end(vs ? vs : fs);
        if (r || !p) return VK_NULL_HANDLE;
        vk.vkDestroyPipeline(V.dev, p, NULL);
        return (VkPipeline)LIB_BUSY;   // (made: never used as a pipeline)
    }
    uint64_t dns = now_ns() - t0; double ms_ = dns / 1e6;
    pthread_mutex_lock(&g_mu);
    if (r) p = VK_NULL_HANDLE; else g_nlib[kind]++;
    g_lib_ms += ms_;
    void **slot = km_slot(&g_lib[kind], key, h);   // (gone if an adaptation emptied the map while it was made: then not kept, as it was made without the adaptation)
    // After adaptation a new maker may own even a busy slot with the same key.
    int current = (kind != L_PRE && kind != L_PREFS) || adapt == g_pre_adapt;
    int published = current && lib_publish(slot, p, cached, kind, key, klen, h);
    if (g_la_self) g_la_claim[g_la_self - 1].kind = -1;
    pthread_cond_broadcast(&g_lib_cv);
    // At 250 ms, not 1 s: the freezes after Dark Link (aw149, 2026-11-28) were 0.5-0.9 s waits for vk-psoasync's part compile; not in the boot hold, which compiles thousands
    enum { LIB_WHY_MS = 250 };
    char why[200] = "";
    if (ms_ >= LIB_WHY_MS && kind != L_VI && kind != L_FO && !atomic_load_explicit(&g_prep, memory_order_relaxed)) lib_why(kind, key, why, sizeof why);
    pthread_mutex_unlock(&g_mu);
    if (!published && cached && p) { vk.vkDestroyPipeline(V.dev, p, NULL); return VK_NULL_HANDLE; }
    if (cached && !p) return VK_NULL_HANDLE;   // (made, or refused and logged, on the background thread)
    if (why[0]) {
        char tn[16] = "?"; pthread_getname_np(pthread_self(), tn, sizeof tn);
        VLOG("%s of %.0f ms on %s, shaders %016llx / %016llx: %s", g_lib_name[kind], ms_, tn, (unsigned long long)vs, (unsigned long long)fs, why);
    }
    if (g_la_self && !r) {   // (vertex input and fragment output are never made ahead)
        if (kind == L_PRE || kind == L_PREFS) atomic_fetch_add(&g_la_made_pre, 1);
        if (kind == L_FS || kind == L_PREFS) atomic_fetch_add(&g_la_made_fs, 1);
        atomic_fetch_add(&g_la_ns, dns); uint64_t m = atomic_load(&g_la_max_ns); while (dns > m && !atomic_compare_exchange_weak(&g_la_max_ns, &m, dns)) {}
    }
    const char *ahead = g_la_self ? " ahead" : "";   // made by la_main, not on a draw's path
    if (r) { if (refused) *refused = r; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("graphics pipeline library (%s)%s: %d; the whole pipeline is made instead", g_lib_name[kind], ahead, r); }
    else if (ms_ > 50) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 100) VLOGQ(pso, "graphics pipeline library (%s) took %.0f ms%s", g_lib_name[kind], ms_, ahead); }
    return p;
}
// Each library names only the dynamic states of its own part (the Adreno 840's driver refused a pre-rasterization library given the whole list, VK_ERROR_UNKNOWN);
// the link takes them from the libraries
static int dyn_part(VkDynamicState d) {
    switch (d) {
    case VK_DYNAMIC_STATE_VERTEX_INPUT_EXT: case VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY: case VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE: return L_VI;
    case VK_DYNAMIC_STATE_VIEWPORT: case VK_DYNAMIC_STATE_SCISSOR: case VK_DYNAMIC_STATE_LINE_WIDTH: case VK_DYNAMIC_STATE_DEPTH_BIAS: case VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE:
    case VK_DYNAMIC_STATE_CULL_MODE: case VK_DYNAMIC_STATE_FRONT_FACE: case VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE: return L_PRE;
    case VK_DYNAMIC_STATE_SAMPLE_MASK_EXT: return L_FS;   // also in the fragment output library below
    case VK_DYNAMIC_STATE_BLEND_CONSTANTS: return L_FO;
    default: return L_FS;   // depth and stencil tests, depth bounds
    }
}
static void dyn_of(const pstate *P, int part, VkDynamicState *out, VkPipelineDynamicStateCreateInfo *dy) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < P->dy.dynamicStateCount; i++) {
        int d = dyn_part(P->dyn[i]);
        if (d == part || (part == L_PREFS && (d == L_PRE || d == L_FS)) ||
            (part == L_FO && P->dyn[i] == VK_DYNAMIC_STATE_SAMPLE_MASK_EXT) ||
            (part == L_PRE && P->dyn[i] == VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR)) out[n++] = P->dyn[i];   // (the rate belongs to both shader parts)
    }
    *dy = (VkPipelineDynamicStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = n, .pDynamicStates = out};
}
// One try of the probe: the library made (and destroyed), its result
static VkResult try_lib(VkGraphicsPipelineCreateInfo ci, VkGraphicsPipelineLibraryFlagsEXT part, VkPipelineCache pc, VkPipelineCreateFlags extra) {
    VkGraphicsPipelineLibraryCreateInfoEXT li = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, .pNext = ci.pNext, .flags = part};
    ci.pNext = &li; ci.flags |= VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | extra;
    int bs = build_begin("linked graphics pipeline", 0, 0, NULL);
    VkPipeline p = VK_NULL_HANDLE; VkResult r = pc_graphics(pc, &ci, &p);
    build_end(bs);
    if (!r && p) vk.vkDestroyPipeline(V.dev, p, NULL);
    return r;
}
// The probe at the first refused pre-rasterization library (once a run): the same library with one thing changed at a time, then all the simplifications together. Logged as one
// line; returns the adaptation to use from now on (0 = none of the adoptable ones made it)
static unsigned pre_probe(const VkGraphicsPipelineCreateInfo *ci0, const pstate *P, const VkPipelineShaderStageCreateInfo *pre, uint32_t npre, const VkPipelineShaderStageCreateInfo *fs, VkResult first) {
    char line[900]; size_t o = 0; line[0] = 0;
#define NOTE(name, r) do { if (o < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, "%s%s %s", o ? ", " : "", name, (r) ? "refused" : "made"); \
                           if ((r) && o < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, " (%d)", (int)(r)); } while (0)
    VkPipelineCreateFlags RET = VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
    VkResult r_same = try_lib(*ci0, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("again as made", r_same);
    VkResult r_nc = try_lib(*ci0, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, VK_NULL_HANDLE, 0); NOTE("no pipeline cache", r_nc);
    VkResult r_ret = try_lib(*ci0, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, RET); NOTE("RETAIN_LINK_TIME_OPTIMIZATION_INFO", r_ret);
    VkGraphicsPipelineCreateInfo c = *ci0; c.pNext = NULL;
    VkResult r_nori = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("no VkPipelineRenderingCreateInfo", r_nori);
    VkViewport vp0 = {0, 0, 64, 64, 0, 1}; VkRect2D sc0 = {{0, 0}, {64, 64}};
    VkPipelineViewportStateCreateInfo vps = P->vp; vps.pViewports = &vp0; vps.pScissors = &sc0; vps.viewportCount = vps.scissorCount = 1;
    c = *ci0; c.pViewportState = &vps; c.pDynamicState = NULL;
    VkResult r_nodyn = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("no dynamic state", r_nodyn);
    VkPipelineShaderStageCreateInfo st[4]; int pinned = 0;
    for (uint32_t i = 0; i < npre; i++) { st[i] = pre[i]; st[i].pSpecializationInfo = NULL; }
    c = *ci0; c.pStages = st;
    VkResult r_nospec = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("no specialization constants", r_nospec);
    for (uint32_t i = 0; i < npre; i++) { st[i] = pre[i]; if (st[i].pNext) pinned = 1; st[i].pNext = NULL; }
    if (pinned) { VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("no subgroup size pins", r); }
    if (npre > 1) { c = *ci0; c.stageCount = 1; c.pStages = pre; c.pTessellationState = NULL; VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("first stage only", r); }
    {   // The pipeline layout with independent sets (diagnostic: a pipeline of such a layout binds only with it, not adopted)
        VkDescriptorSetLayout sets[3] = {P->set0, vka_bindless_layout(), vka_pfb_layout()}; VkPipelineLayout il = VK_NULL_HANDLE;
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .flags = VK_PIPELINE_LAYOUT_CREATE_INDEPENDENT_SETS_BIT_EXT, .setLayoutCount = !sets[1] ? 1 : sets[2] ? 3 : 2, .pSetLayouts = sets};
        if (P->set0 && !vk.vkCreatePipelineLayout(V.dev, &pi, NULL, &il)) { c = *ci0; c.layout = il; VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("independent-sets layout", r); vk.vkDestroyPipelineLayout(V.dev, il, NULL); }
    }
    VkResult r_comb = VK_ERROR_UNKNOWN;
    {   // Pre-rasterization and the fragment shader in one library
        VkPipelineShaderStageCreateInfo both[5]; uint32_t nb = 0; for (uint32_t i = 0; i < npre; i++) both[nb++] = pre[i]; if (fs) both[nb++] = *fs;
        VkDynamicState dl[28]; VkPipelineDynamicStateCreateInfo dy; dyn_of(P, L_PREFS, dl, &dy);
        c = *ci0; c.stageCount = nb; c.pStages = both; c.pMultisampleState = &P->ms; c.pDepthStencilState = &P->ds; c.pDynamicState = &dy;
        r_comb = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, g_pc, 0); NOTE("with the fragment shader", r_comb);
        c.pDynamicState = NULL; c.pViewportState = &vps;
        VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, g_pc, 0); NOTE("with the fragment shader, no dynamic state", r);
    }
    {   // Everything at once: no cache, no rendering info, no dynamic state, no specialization constants, no pins, the first stage only
        VkPipelineShaderStageCreateInfo s1 = pre[0]; s1.pSpecializationInfo = NULL; s1.pNext = NULL;
        c = *ci0; c.pNext = NULL; c.pViewportState = &vps; c.pDynamicState = NULL; c.stageCount = 1; c.pStages = &s1; c.pTessellationState = NULL;
        VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, VK_NULL_HANDLE, RET); NOTE("all simplified", r);
    }
#undef NOTE
    unsigned a = !r_same ? 0 : !r_nc ? A_NOCACHE : !r_ret ? A_RETAIN : !r_nori ? A_NORI : !r_comb ? A_COMBINED : 0;
    VLOGQ(pso, "graphics pipeline library probe (pre-rasterization refused with %d; vertex %s, %u stage%s): %s; %s", first, npre ? stage_name(pre[0].stage) : "-", npre, npre == 1 ? "" : "s", line,
         !r_same ? "the second try made it (a transient refusal)" : a == A_NOCACHE ? "adopted: libraries without the pipeline cache" : a == A_RETAIN ? "adopted: RETAIN_LINK_TIME_OPTIMIZATION_INFO"
         : a == A_NORI ? "adopted: no VkPipelineRenderingCreateInfo" : a == A_COMBINED ? "adopted: one library for pre-rasterization and the fragment shader" : "nothing adoptable");
    return a;
}
void gpl_keys(pstate *P, const vka_gkey *k, gpl_parts *G) {
    const vka_shader *pre0 = P->mesh ? P->sh[7] : P->sh[0];
    G->vs_key = pre0 ? pre0->key : 0;
    G->fs_key = P->sh[1] ? P->sh[1]->key : 0; crash_ids(P->sh, G->id);
    for (int i = 0; i < NLIB; i++) dyn_of(P, i, G->dl[i], &G->dy[i]);
    VkPipelineShaderStageCreateInfo *pre = G->pre, *fs = NULL; uint32_t npre = 0;
    for (uint32_t i = 0; i < P->ns; i++) { if (P->ss[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) fs = &P->ss[i]; else if (npre < 4) pre[npre++] = P->ss[i]; }
    G->fs = fs; G->npre = npre;
    G->ri0 = (VkPipelineRenderingCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};   // the shader parts take only the view mask (0); the formats are the output's
    memset(&G->key, 0, sizeof G->key);   // the part maps compare every byte, including padding
    if (t_known) { memcpy(&G->key, t_known, sizeof G->key); G->rp = P->ci.renderPass; return; }
    prekey *pk = &G->key.pre; fskey *fk = &G->key.fs;
    for (uint32_t i = 0; i < npre; i++) { pk->mod_id[i] = vka_shader_module_id(pre[i].module); pk->stage[i] = pre[i].stage; pk->gl[i] = pre[i].pSpecializationInfo != NULL;
                                          pk->pin[i] = pre[i].pNext ? ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)pre[i].pNext)->requiredSubgroupSize : 0; }
    VkRenderPass rp = G->rp = P->ci.renderPass;   // (VK_NULL_HANDLE with dynamic rendering; pstate_fill sets it for classic render passes)
    pk->layout = g_pre_adapt & A_COMBINED ? P->ci.layout : P->pre_lay.layout; pk->rp = rp; pk->depth_clamp = (uint8_t)P->rs.depthClampEnable; pk->poly_mode = (uint8_t)P->rs.polygonMode; pk->tess = (uint8_t)P->tess; pk->vin_static = (uint8_t)k->vin_static;
    pk->patch_cp = (uint8_t)k->patch_cp; pk->provoking_last = k->provoking_last && V.provoking_last; pk->clip = P->clip.negativeOneToOne != 0;
    if (fs) { fk->mod_id = vka_shader_module_id(fs->module); fk->afunc = fs->pSpecializationInfo ? P->afunc : 0; fk->pin = fs->pNext ? ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)fs->pNext)->requiredSubgroupSize : 0; }
    fk->layout = g_pre_adapt & A_COMBINED ? P->ci.layout : P->fs_lay.layout; fk->rp = rp; fk->samples = (uint8_t)P->ms.rasterizationSamples; fk->a2c = k->a2c; fk->vin_static = (uint8_t)k->vin_static;
    fk->disabled_samples = k->disabled_samples;
    fk->paired = pt_paired(P->sh);
}
_Atomic uint32_t g_late[LATE_N];
// The shader parts of G made already (in the map, neither refused nor being made): 1 pre-rasterization, 2 fragment
int gpl_made(const gpl_parts *G) {
    int r;
    pthread_mutex_lock(&g_mu);
    if (g_pre_adapt & A_COMBINED) {
        void *v = km_get(&g_lib[L_PREFS], &G->key, fnv(&G->key, sizeof G->key, 1469598103934665603ull)); r = v && v != LIB_BUSY && v != LIB_REFUSED ? 3 : 0;
    } else {
        void *a = km_get(&g_lib[L_PRE], &G->key.pre, fnv(&G->key.pre, sizeof G->key.pre, 1469598103934665603ull));
        void *b = km_get(&g_lib[L_FS], &G->key.fs, fnv(&G->key.fs, sizeof G->key.fs, 1469598103934665603ull));
        r = (a && a != LIB_BUSY && a != LIB_REFUSED) | (b && b != LIB_BUSY && b != LIB_REFUSED) << 1;
    }
    pthread_mutex_unlock(&g_mu);
    return r;
}
// The parts' keys name the shaders' modules by content, so asking whether they are made took both modules: unpacked, rewritten and handed to the driver, only to be
// dropped after a join of 0.02 ms. They are noted here by what they follow from instead: the two shaders, the layout and the key's fields that reach a part (all but those
// zeroed below: a new field counts until it is named there). Graphics pipelines of a vertex and a fragment shader alone (99.5 % of 23,829 recorded ones)
typedef struct { const vka_shader *vs, *fs; VkPipelineLayout layout; uint8_t k[offsetof(vka_gkey, att)]; uint32_t vin_static, pad; } knkey;
_Static_assert(offsetof(vka_gkey, vb) + sizeof ((vka_gkey *)0)->vb == sizeof(vka_gkey), "a new field behind att: does it reach a shader part (knkey)?");
static kmap g_known = {.klen = sizeof(knkey)};   // values: prefskey *, never freed
static int kn_key(vka_shader *const sh[VKA_NSTAGE], VkPipelineLayout layout, const vka_gkey *k, knkey *o) {
    for (int i = 2; i < VKA_NSTAGE; i++) if (sh[i]) return 0;
    if (!sh[0] || !sh[1] || vka_tf_shader(sh[0]) || k->exclusive || k->own_pos || k->conservative || k->representative || vka_classic_rp()) return 0;
    vka_gkey c = *k; c.topo = c.logic_en = c.logic_op = 0;
    if (c.fs_variant != VKA_FS_RETYPE) { memset(c.cfmt, 0, sizeof c.cfmt); c.dfmt = c.sfmt = 0; c.ncolor = 0; }
    memset(o, 0, sizeof *o); o->vs = sh[0]; o->fs = sh[1]; o->layout = layout; o->vin_static = c.vin_static; memcpy(o->k, &c, sizeof o->k);
    return 1;
}
void parts_note(const pstate *P, const vka_gkey *k, const gpl_parts *G) {   // both parts of P were made
    knkey n; if (t_known || !kn_key(P->sh, P->ci.layout, k, &n)) return;
    uint64_t h = fnv(&n, sizeof n, 1469598103934665603ull); prefskey *v;
    pthread_mutex_lock(&g_mu);
    if (!km_get(&g_known, &n, h) && (v = malloc(sizeof *v))) { memcpy(v, &G->key, sizeof *v); km_put(&g_known, &n, h, v); }
    pthread_mutex_unlock(&g_mu);
}
const prefskey *parts_known(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {   // their keys while both are there, else NULL
    knkey n; gpl_parts G; if (!kn_key(sh, lay->layout, k, &n)) return NULL;
    pthread_mutex_lock(&g_mu); const prefskey *v = km_get(&g_known, &n, fnv(&n, sizeof n, 1469598103934665603ull)); pthread_mutex_unlock(&g_mu);
    if (!v) return NULL;
    memcpy(&G.key, v, sizeof G.key);
    return gpl_ready(&G) ? v : NULL;
}
// DM_VK_GPL_PAR_FS (restart, default 0 while it is measured): when neither shader part of a pipeline is made or being made, its fragment shader library is made on a
// helper thread while the caller makes the pre-rasterization one, so a draw waits for the longer of the two instead of both (Turnip on the Adreno 740, Ocarina of
// Time's first area visits, 2026-11-29: 600-935 ms a new pre-rasterization library, 57-446 ms a new fragment one, one after the other on the frame path)
static _Atomic uint64_t g_par_fs;   // fragment libraries made on the helper thread (the [vk] graphics pipeline libraries line)
static int par_fs_on(void) { static _Atomic int v = -1; int r = atomic_load(&v); if (r < 0) { r = VKA_ENV("DM_VK_GPL_PAR_FS", 0) != 0; atomic_store(&v, r); } return r; }
typedef struct { gpl_parts *G; VkGraphicsPipelineCreateInfo cf; VkPipeline p; } par_fs_job;
static void *par_fs_main(void *a) {
    par_fs_job *j = a; pthread_setname_np(pthread_self(), "vk-fspart"); vka_fp_host("vk-fspart");
    j->p = lib_make(L_FS, &j->G->key.fs, sizeof j->G->key.fs, &j->cf, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, NULL, 0, j->G->fs_key, j->G->id, 0);
    return NULL;
}
static int par_fs_want(const gpl_parts *G) {
    if (!par_fs_on() || g_la_self || !G->fs) return 0;   // (the libraries made ahead stay on their one background thread)
    pthread_mutex_lock(&g_mu);
    int r = !km_get(&g_lib[L_PRE], &G->key.pre, fnv(&G->key.pre, sizeof G->key.pre, 1469598103934665603ull)) &&
            !km_get(&g_lib[L_FS], &G->key.fs, fnv(&G->key.fs, sizeof G->key.fs, 1469598103934665603ull));
    pthread_mutex_unlock(&g_mu);
    return r;
}
// The two shader parts of P into part[*nparts..] (one with A_COMBINED), each made once, with the refusal's probe and the give-up. 0 = a part failed (cached, lib_make: or needs a compile)
int gpl_shader_parts(pstate *P, gpl_parts *G, VkPipeline *part, uint32_t *nparts, int cached) {
    VkPipelineShaderStageCreateInfo *pre = G->pre, *fs = G->fs; uint32_t npre = G->npre; VkRenderPass rp = G->rp; uint64_t vs_key = G->vs_key, fs_key = G->fs_key;
    if (g_pre_adapt & A_COMBINED) {
        VkPipelineShaderStageCreateInfo both[5]; uint32_t nb = 0; for (uint32_t i = 0; i < npre; i++) both[nb++] = pre[i]; if (fs) both[nb++] = *fs;
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &G->ri0, .stageCount = nb, .pStages = both, .pTessellationState = P->tess ? &P->ts : NULL,
                                           .pViewportState = &P->vp, .pRasterizationState = &P->rs, .pMultisampleState = &P->ms, .pDepthStencilState = &P->ds, .pDynamicState = &G->dy[L_PREFS], .layout = P->ci.layout,
                                           .renderPass = rp};
        if (!(part[(*nparts)++] = lib_make(L_PREFS, &G->key, sizeof G->key, &ci, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, NULL, vs_key, fs_key, G->id, cached))) return 0;
    } else {
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &G->ri0, .stageCount = npre, .pStages = pre, .pTessellationState = P->tess ? &P->ts : NULL,
                                           .pViewportState = &P->vp, .pRasterizationState = &P->rs, .pDynamicState = &G->dy[L_PRE], .layout = P->pre_lay.layout, .renderPass = rp};
        int refused = 0;
        VkGraphicsPipelineCreateInfo ci_probe = ci;   // (lib_make chains its own structure onto ci and restores it)
        VkGraphicsPipelineCreateInfo cf = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &G->ri0, .stageCount = fs ? 1 : 0, .pStages = fs, .pMultisampleState = &P->ms,
                                           .pDepthStencilState = &P->ds, .pDynamicState = &G->dy[L_FS], .layout = P->fs_lay.layout, .renderPass = rp};
        par_fs_job pj = {G, cf, VK_NULL_HANDLE}; pthread_t pth; int par = !cached && par_fs_want(G) && !vka_compiler_thread(&pth, par_fs_main, &pj);   // (joined before this returns)
        if (!(part[(*nparts)++] = lib_make(L_PRE, &G->key.pre, sizeof G->key.pre, &ci, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, &refused, vs_key, 0, G->id, cached))) {
            if (par) pthread_join(pth, NULL);   // (its fragment library stays in the map)
            if (cached && fs) part[(*nparts)++] = lib_make(L_FS, &G->key.fs, sizeof G->key.fs, &cf, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, NULL, 0, fs_key, G->id, cached);   // (kept for the pipeline's build)
            if (refused && !__atomic_load_n(&g_nlib[L_PRE], __ATOMIC_RELAXED)) {
                int first = 0;
                pthread_mutex_lock(&g_mu); int nref = ++g_pre_refused; if (!g_pre_probed) { g_pre_probed = 1; first = 1; } pthread_mutex_unlock(&g_mu);
                // DM_VK_GPL_PROBE=1 (default 0 since 2026-11-03): the probe makes ~11-13 libraries synchronously on the replay thread, a 1-6 s hitch in the middle of a frame at
                // every run's first refusal; it is a one-off diagnostic run, not something every run should pay for
                if (first && VKA_ENV("DM_VK_GPL_PROBE", 0)) {
                    unsigned a = pre_probe(&ci_probe, P, pre, npre, fs, (VkResult)refused);
                    if (a) { pthread_mutex_lock(&g_mu); g_pre_adapt = a; for (int i = L_PRE; i < NLIB; i += L_PREFS - L_PRE) { free(g_lib[i].e); g_lib[i].e = NULL; g_lib[i].cap = g_lib[i].n = 0; } pthread_mutex_unlock(&g_mu); }   // (the refused pre-rasterization entries: tried again with the adaptation)
                }
                int giveup = VKA_ENV("DM_VK_GPL_GIVEUP", 3);
                if (!g_pre_adapt && giveup > 0 && nref >= giveup && !atomic_exchange(&g_gpl_off, 1))
                    VLOGQ(pso, "graphics pipeline libraries: off for this run: %d pre-rasterization libraries refused and none made (the probe found nothing to adopt); a pipeline the cache lacks is made whole (DM_VK_GPL_GIVEUP=0 keeps trying)", nref);
            }
            return 0;
        }
        if (!fs && cached == PART_STORE) return 1;   // a depth-only job has no pixel part to store
        if (par) { pthread_join(pth, NULL); atomic_fetch_add(&g_par_fs, 1); }
        if (!(part[(*nparts)++] = par ? pj.p : lib_make(L_FS, &G->key.fs, sizeof G->key.fs, &cf, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, NULL, 0, fs_key, G->id, fs ? cached : 0))) return 0;   // (without a pixel shader there is nothing to compile)
    }
    return 1;
}
// The parts of P, each made once; then the link. VK_NULL_HANDLE = a part failed (the caller makes the whole pipeline). *ready (NULL: not asked): both shader parts were
// made already when the link started (gpl_ready)
static VkPipeline gpl_link_held(pstate *P, const vka_gkey *k, int *ready) {
    gpl_parts G; gpl_keys(P, k, &G);
    if (ready) *ready = gpl_ready(&G);
    VkRenderPass rp = G.rp; uint64_t vs_key = G.vs_key, fs_key = G.fs_key;
    VkPipeline part[4]; uint32_t nparts = 0;
    {   vikey key; memset(&key, 0, sizeof key); key.topo = k->topo; key.vin_static = k->vin_static;
        if (k->vin_static) { memcpy(key.va, k->va, sizeof key.va); memcpy(key.vb, k->vb, sizeof key.vb); }
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pVertexInputState = &P->vi, .pInputAssemblyState = &P->ia, .pDynamicState = &G.dy[L_VI]};
        if (!(part[nparts++] = lib_make(L_VI, &key, sizeof key, &ci, VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT, NULL, 0, 0, NULL, 0))) return VK_NULL_HANDLE; }
    if (parts_on() && !gpl_ready(&G)) { parts_load(P, k, &G, 0); parts_absent(P, k, &G); }
    if (!gpl_shader_parts(P, &G, part, &nparts, 0)) return VK_NULL_HANDLE;
    parts_note(P, k, &G);
    {   fokey key; memset(&key, 0, sizeof key);
        memcpy(key.cfmt, k->cfmt, sizeof key.cfmt); key.dfmt = k->dfmt; key.sfmt = k->sfmt; key.ncolor = k->ncolor; key.samples = (uint8_t)P->ms.rasterizationSamples; key.a2c = k->a2c;
        key.disabled_samples = k->disabled_samples;
        key.logic_en = k->logic_en; key.logic_op = k->logic_op; key.vin_static = (uint8_t)k->vin_static; memcpy(key.att, k->att, sizeof key.att);
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &P->ri, .pMultisampleState = &P->ms, .pColorBlendState = &P->bs, .pDynamicState = &G.dy[L_FO],
                                           .renderPass = rp};   // (with a render pass the formats come from it; P->ri is then ignored)
        if (!(part[nparts++] = lib_make(L_FO, &key, sizeof key, &ci, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT, NULL, 0, 0, NULL, 0))) return VK_NULL_HANDLE; }
    // The link takes the compiled libraries alone. The shader modules are used only when a shader part is made.
    VkPipelineLibraryCreateInfoKHR libs = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, .libraryCount = nparts, .pLibraries = part};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &libs, .layout = P->ci.layout, .renderPass = rp};   // no LINK_TIME_OPTIMIZATION: the fast link
    uint64_t t0 = now_ns();
    int bs = build_begin("graphics pipeline (no cache)", vs_key, fs_key, G.id);
    VkPipeline p = VK_NULL_HANDLE; VkResult r = pc_graphics(VK_NULL_HANDLE, &ci, &p);
    build_end(bs);
    pthread_mutex_lock(&g_mu); g_link_ms += (now_ns() - t0) / 1e6; if (!r) { g_nlinked++; __atomic_store_n(&g_nlinked_pub, g_nlinked, __ATOMIC_RELAXED); } pthread_mutex_unlock(&g_mu);
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("graphics pipeline link: %d; the whole pipeline is made instead", r); return VK_NULL_HANDLE; }
    return p;
}
VkPipeline gpl_link(pstate *P, const vka_gkey *k, int *ready) {
    pthread_rwlock_rdlock(&g_lib_use);
    VkPipeline p = gpl_link_held(P, k, ready);
    pthread_rwlock_unlock(&g_lib_use);
    return p;
}

// DM_VK_PREWARM_OVERLAP=1: every background compile on its own, ungated (the default on drivers other than Turnip before 2026-11-11); default 0: the gate below
int pso_overlap(void) { return VKA_ENV("DM_VK_PREWARM_OVERLAP", 0) != 0; }
static int pso_heavy_ms(void) { return VKA_ENV("DM_VK_PREWARM_HEAVY_MS", 10000); }
static uint64_t pso_heavy_ns(void) { int ms = pso_heavy_ms(); return ms > 0 ? (uint64_t)ms * 1000000ull : 0; }

// Whether a pipeline thread holds its next compile: while a build anywhere in the process (frame path, asynchronous, prewarm) has run for heavy_ns or more, or while
// another build of the same pre-rasterization or compute shader (key) runs.
// Hold work (the library's compute pass, hold_compute) keeps its gate token here, so that an end of the hold forced while it
// still builds (a second Skip, DM_VK_HOLD_STOP_MS: prep_end) hands the slot back at once, puts the thread at nice 19 and keeps that build from holding a frame build of
// the same shader (pw_heavy_hold); its own gate_leave then gives nothing back (hw_enter, hw_leave, hw_release below)
enum { HW_MAX = 16 };
static struct { _Atomic int tok; _Atomic pid_t tid; } g_hw[HW_MAX];   // tok: 0 none, the gate token + 2 while its build holds the gate, -1 handed back by a forced end
static int hw_released(pid_t tid) { for (int i = 0; i < HW_MAX; i++) if (atomic_load(&g_hw[i].tok) == -1 && atomic_load(&g_hw[i].tid) == tid) return 1; return 0; }
static int pw_heavy_hold(uint64_t key, uint64_t heavy_ns) {
    uint64_t t = now_ns(); int mine = key && long_alone() && heavy_has(key);
    for (int i = 0; i < NBUILD; i++) {
        if (atomic_load(&g_build[i].tid) <= 0 || hw_released(atomic_load(&g_build[i].tid))) continue;
        uint64_t vs = atomic_load(&g_build[i].vs);
        uint64_t fs = atomic_load(&g_build[i].fs);
        if (t - atomic_load(&g_build[i].t0) >= heavy_ns || (key && (vs == key || fs == key)) || (mine && ((vs && heavy_has(vs)) || (fs && heavy_has(fs))))) return 1;
    }
    return 0;
}
int plat_maps_count(int *max);
static pthread_mutex_t g_gate_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_gate_cv = PTHREAD_COND_INITIALIZER;
static vkpg_state g_gate;
_Atomic int g_gate_slots = 1, g_gate_slots_logged, g_gate_maps = -1, g_gate_mx;
_Atomic uint64_t g_gate_spec_held, g_gate_spec_since, g_gate_spec_cached;
_Atomic uint64_t g_gate_t, g_gate_frame_wait_ns, g_gate_spec_wait_ns;
// DM_VK_PSO_SLOTS's default: 1 on Turnip (driverID), 4 elsewhere (vka_psogate.h vkpg_cap_default)
// RAM saver (DM_VK_RAM_SAVER) defaults to 1 while playing: each compile in the driver holds tens to hundreds of MiB while it runs
// During the boot hold (g_prep, vka_pso_prepare_hold below) the cap is DM_VK_PREPARE_SLOTS (VKPG_CAP_MAX, 8) if that is more, on Turnip too: the game submits
// nothing while it holds, and the device loss that keeps Turnip at one compile in play (docs/reference/rendering.md "Concurrent background pipeline compiles lose the
// device on Turnip"; Mario Kart World, Adreno 840) came with the GPU busy. Ocarina of Time on the Thor (Adreno 740, 2026-11-29): a fresh cache's 4,335 seed keys took
// ~40 min on one compile and 514-521 s on four, three holds with no lost device. vkpg_slots still gives fewer while MemAvailable or the memory maps' headroom are
// short, and a known long compile still runs alone (vkpg_may_enter)
_Atomic int g_prep;
static int gate_cap(void) {
    int holding = atomic_load_explicit(&g_prep, memory_order_relaxed);
    // VKA_ENV caches the default at each call site. The hold can end without a switch change.
    int cap = !holding && VKA_ENV("DM_VK_RAM_SAVER", 0) > 0 ? VKA_ENV("DM_VK_PSO_SLOTS", 1)
                                                           : VKA_ENV("DM_VK_PSO_SLOTS", vkpg_cap_default(V.driver_id == VK_DRIVER_ID_MESA_TURNIP));
    return vkpg_hold_cap(cap, holding, VKA_ENV("DM_VK_PREPARE_SLOTS", VKPG_CAP_MAX));
}
// Compute pipelines during the boot hold with RAM saver on: fewer at once (vkpg_saver_avail); the graphics ones, a quarter of the memory each, keep the plain count
static _Atomic int g_gate_slots_cs = 1;
_Thread_local int g_gate_cs;
int gate_slots(void) {
    uint64_t t = now_ns(), last = atomic_load(&g_gate_t);
    if ((!last || t - last >= 500000000ull) && atomic_compare_exchange_strong(&g_gate_t, &last, t)) {
        int mx = 0, maps = plat_maps_count(&mx);
        uint64_t av = mem_avail_mb();
        int saver = atomic_load(&g_prep) && VKA_ENV("DM_VK_RAM_SAVER", 0) > 0;
        int cap = gate_cap(), n = vkpg_slots(av, maps, mx, cap), was = atomic_exchange(&g_gate_slots, n);
        atomic_store(&g_gate_slots_cs, saver ? vkpg_slots(vkpg_saver_avail(av), maps, mx, cap) : n);
        atomic_store(&g_gate_maps, maps); atomic_store(&g_gate_mx, mx);
        if ((n != was || !last) && atomic_fetch_add(&g_gate_slots_logged, 1) < 32)
            VLOGQ(pso, "background pipeline compiles: %d at once (was %d): MemAvailable %llu MiB, memory maps %d of %d (DM_VK_PSO_SLOTS at most %d%s)", n, was, (unsigned long long)av, maps, mx,
                 cap, atomic_load(&g_prep) ? ", DM_VK_PREPARE_SLOTS while the boot hold runs" : getenv("DM_VK_PSO_SLOTS") ? "" : VKA_ENV("DM_VK_RAM_SAVER", 0) > 0 ? ", 1 by default with RAM saver"
                 : V.driver_id == VK_DRIVER_ID_MESA_TURNIP ? ", 1 on Turnip by default" : "");
    }
    return atomic_load(&g_gate_slots);
}
static int gate_wait(int frame, int heavy, int *cached, int hold) {
    if (cached) *cached = 0;
    if (pso_overlap()) return -1;
    uint64_t t0 = now_ns(); int waited = 0, mode;
    for (;;) {
        int slots = gate_slots();   // (outside the lock: a refresh reads /proc/self/maps)
        if (g_gate_cs) slots = atomic_load(&g_gate_slots_cs);
        pthread_mutex_lock(&g_gate_mu);
        vkpg_state o = g_gate;   // the others: this thread's own wait left out
        if (waited) { if (frame) { if (heavy) o.frame_heavy_wait--; else o.frame_wait--; } else { if (heavy) o.spec_heavy_wait--; else o.spec_wait--; } }
        // a speculative compile waits while the maps are over vkpg_spec_ok's share (the count is the slots' own, read every 0.5 s); the frame's never does
        // (one that can be made from the driver's cache alone goes on over the share, up to the maps' budget: vkpg_spec_mode)
        mode = frame ? 2 : vkpg_spec_mode(atomic_load(&g_gate_maps), atomic_load(&g_gate_mx), VKA_ENV("DM_VK_SPEC_MAPS_PCT", VKPG_SPEC_PCT), cached && V.cache_ctl);
        int held = !mode;
        if (!frame) spec_since(mode != 2);
        if (mode == 1 && !atomic_exchange(&g_gate_spec_cached, 1))
            VLOGQ(pso, "prewarm goes on with the pipelines the driver's cache holds, none compiled: memory maps %d of %d (from %d %% of vm.max_map_count a compile waits; these go on up to %d %%)",
                 atomic_load(&g_gate_maps), atomic_load(&g_gate_mx), VKA_ENV("DM_VK_SPEC_MAPS_PCT", VKPG_SPEC_PCT), VKPG_MAPS_BUDGET_PCT);
        if (held && !atomic_exchange(&g_gate_spec_held, 1))
            VLOGQ(pso, "speculative pipeline compiles (prewarm, optimizer) wait: memory maps %d of %d (from %d %% of vm.max_map_count; the driver's compiles leave maps behind), the frame's compiles go on",
                 atomic_load(&g_gate_maps), atomic_load(&g_gate_mx), VKA_ENV("DM_VK_SPEC_MAPS_PCT", VKPG_SPEC_PCT));
        if (hold && !hold_live()) break;
        if (!held && (long_alone() ? vkpg_may_enter : vkpg_may_enter_beside)(&o, slots, frame, heavy)) break;   // (with the lock held)
        if (!waited) { waited = 1; if (frame) { if (heavy) g_gate.frame_heavy_wait++; else g_gate.frame_wait++; } else { if (heavy) g_gate.spec_heavy_wait++; else g_gate.spec_wait++; } }
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 250000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&g_gate_cv, &g_gate_mu, &ts);   // (timed: memory freed elsewhere raises the slots without a gate_leave)
        pthread_mutex_unlock(&g_gate_mu);
        pause_point();
    }
    if (waited) { if (frame) { if (heavy) g_gate.frame_heavy_wait--; else g_gate.frame_wait--; } else { if (heavy) g_gate.spec_heavy_wait--; else g_gate.spec_wait--; } }
    if (hold && !hold_live()) { pthread_mutex_unlock(&g_gate_mu); return -1; }
    g_gate.busy++; if (heavy) g_gate.heavy_busy++;
    pthread_mutex_unlock(&g_gate_mu);
    if (waited) atomic_fetch_add(frame ? &g_gate_frame_wait_ns : &g_gate_spec_wait_ns, now_ns() - t0);
    if (cached) *cached = mode == 1;
    return heavy ? 1 : 0;
}
int gate_enter(int frame, int heavy, int *cached) { return gate_wait(frame, heavy, cached, 0); }
void gate_leave(int tok) {
    if (tok < 0) return;
    pthread_mutex_lock(&g_gate_mu);
    g_gate.busy--; if (tok) g_gate.heavy_busy--;
    pthread_cond_broadcast(&g_gate_cv);
    pthread_mutex_unlock(&g_gate_mu);
}
static _Atomic int g_hw_n;
static _Thread_local int g_hw_i = -1;
int hw_enter(int heavy, int *cached) {
    if (g_hw_i < 0) { int i = atomic_fetch_add(&g_hw_n, 1); g_hw_i = i < HW_MAX ? i : HW_MAX; }   // (a thread past HW_MAX keeps its slot to the end, as a prewarm key does)
    int tok = gate_wait(0, heavy, cached, 1);
    if (g_hw_i < HW_MAX && tok >= 0) { atomic_store(&g_hw[g_hw_i].tid, gettid()); atomic_store(&g_hw[g_hw_i].tok, tok + 2); }
    return tok;
}
void hw_leave(int tok) {
    if (g_hw_i >= HW_MAX || tok < 0) { gate_leave(tok); return; }
    if (atomic_exchange(&g_hw[g_hw_i].tok, 0) >= 2) gate_leave(tok);   // (-1: handed back already)
}
int hw_release(void) {   // the forced end of the hold (prep_end): every hold build's slot back, its thread at nice 19
    int n = 0;
    for (int i = 0; i < HW_MAX; i++) {
        int v = atomic_load(&g_hw[i].tok);
        if (v < 2 || !atomic_compare_exchange_strong(&g_hw[i].tok, &v, -1)) continue;
        pthread_mutex_lock(&g_gate_mu); g_gate.busy--; if (v == 3) g_gate.heavy_busy--; pthread_cond_broadcast(&g_gate_cv); pthread_mutex_unlock(&g_gate_mu);
        setpriority(PRIO_PROCESS, (id_t)atomic_load(&g_hw[i].tid), 19); n++;
    }
    return n;
}
int hw_hold(int tok, uint64_t key) {   // gate_hold for hold work: no wait past a stop of the hold (0: stopped, the caller leaves at once)
    uint64_t h = pso_heavy_ns();
    if (!h) return hold_live();
    if (tok >= 0) h = UINT64_MAX;
    while (pw_heavy_hold(key, h)) { if (!hold_live()) return 0; usleep(50000); pause_point(); }
    return hold_live();
}
// The hold of pw_heavy_hold inside the gate: another build of the same shader (the driver would compile it twice), or a known long one outside the gate (the frame
// path's own compute and mesh pipelines). Its age clause (any build past DM_VK_PREWARM_HEAVY_MS) is the ungated threads' only: in the gate the slots already follow
// memory and the maps, and the age clause made every slot wait for any 1 s compile (most of the market's whole pipelines on Turnip took 1-3 s). The time held, ns
uint64_t gate_hold(int tok, uint64_t key) {
    uint64_t h = pso_heavy_ns(), t0 = 0;
    if (!h) return 0;
    if (tok >= 0) h = UINT64_MAX;
    while (pw_heavy_hold(key, h)) { if (!t0) t0 = now_ns(); usleep(50000); pause_point(); }
    return t0 ? now_ns() - t0 : 0;
}

// The background thread that makes the optimized pipelines, one after another, the most drawn one first; each takes its linked pipeline's place in its map entry
// Queued jobs keep the shaders, layout and state. The optimizer's pstate_fill pins the shaders and gets their current modules when the job runs.
typedef struct opt_job { struct opt_job *next; gval *g; vka_shader *sh[VKA_NSTAGE]; vka_layout lay; vka_gkey k; } opt_job;
static opt_job *g_opt_head, **g_opt_tail = &g_opt_head;
static pthread_mutex_t g_opt_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_opt_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_opt_waiting;
// The share of the time the optimizer compiles while the game runs. Linux gives a thread that never sleeps the fastest core whatever its priority: in Ocarina of Time played from
// parts made before play (the Thor, 2026-12-22) it held core 7 through 35 of 36 samples, and recording one standing frame took 15 ms, 10 with the optimizer off and 11 at 25 %,
// back and forth in one run. That is the thread's cost on the CPU: pipelines once made whole stay whole, so that run says nothing about what a joined one costs the GPU
// So the optimizer stays off the fastest cores, which the replay thread has (DM_VK_PSO_OPT_CORES=0: on any core), and may then compile all the time; 25 % where all cores are alike
static int g_opt_off;   // (only the optimizer's thread)
static double opt_pct(void) { double p = VKA_ENV("DM_VK_PSO_OPT_PCT", -1); return p >= 0 ? p : g_opt_off ? 100 : 25; }
static void opt_rest(uint64_t worked_ns) {   // read again every 50 ms: a live change counts at once. 0: none is made until it is raised
    for (uint64_t t0 = now_ns();; usleep(50000)) { double p = opt_pct(); if (p >= 100 || (p > 0 && (double)(now_ns() - t0) >= worked_ns * (100 - p) / p)) return; }
}
// The next job: of those waiting, the one whose linked pipeline drew the most since the last job was taken (oldest among equals), so an area's own pipelines go before those of
// one left behind. Ocarina of Time without a profile (the Thor, 2026-12-23): up to 117 waited, for minutes, while the game walked on through new areas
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
// (Ocarina of Time, the Thor, 2026-12-27: 773 and 780 ms with the optimizer at work, 554 in one run of the build before with it off). DM_VK_PSO_OPT_CALM: how long none may have been made; at most a second a job,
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
        pthread_mutex_lock(&g_mu);
        if (p) { __atomic_store_n(&j->g->p, p, __ATOMIC_RELEASE); __atomic_store_n(&j->g->linked, 0, __ATOMIC_RELEASE); g_nopt++; }   // a failure keeps the linked pipeline (logged)
        g_opt_waiting--;
        pthread_mutex_unlock(&g_mu);
        pstate_free(P); free(j);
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

// ---------- A program's shader libraries made ahead (DM_VK_PSO_LIBS_AHEAD, 2026-11-24) ----------
// A pipeline seen for the first time compiled its pre-rasterization and fragment shader libraries on the frame path (Turnip on the Adreno 740: 50-877 ms a
// pre-rasterization library, 55-306 ms a fragment one; the first kill of an enemy in Ocarina of Time froze the game 4.6 s for 30 pipelines). Prewarm makes whole pipelines
// of recorded keys only. The fragment library's key holds the pipeline layout, which is made from the union of the stages' bindings (vka_layout_of; where part_layout_of gives no other), so a library can be made ahead
// only for a known set of stages: a program. The game creates its programs while it loads (nvnProgramSetShaders, vka_shader.c mtl_prog_prefetch), and each new one is
// queued here with its stage keys; DM_VK_PSO_LIBS_AHEAD=<n> threads (vk-pslib, nice 10; at most 8) resolve its shaders and, unless a pipeline of the same five stages is known already (the prewarm list
// as loaded or a pipeline noted this run: its whole pipelines are in the driver's cache), makes its two shader libraries in a state guessed from earlier pipelines
// (vka_libsahead.h), through the same code a link uses (gpl_shader_parts) and the speculative gate the optimizer uses. Its first draw then links, or compiles only what the
// guess missed. DM_VK_PSO_LIBS_AHEAD (restart, 0 since 0.3.51-aw51: on Ocarina of Time it built for the whole session and removed none of the frame path's compiles,
// docs/reference/rendering.md); 0: no thread and no learning. DM_VK_PSO_LIBS_AHEAD_MB (restart, 512): nothing more is made ahead while the
// driver's pipeline cache is larger than that (its size asked at most every 32 libraries made or 10 s)
typedef struct la_job { struct la_job *next; uint64_t serial, key[6]; unsigned n; } la_job;
static la_job *g_la_head, **g_la_tail = &g_la_head;
static pthread_mutex_t g_la_qmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_la_cv = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_la_mu = PTHREAD_MUTEX_INITIALIZER;
static vkla_state g_la;
static int g_la_init;   // the donors and the known programs (vka_libsahead.h), under g_la_mu
static _Atomic int g_la_up;   // at least one worker started, including the sweeper
_Atomic uint64_t g_la_seen, g_la_known, g_la_queued, g_la_done, g_la_unres, g_la_budget, g_la_gpl, g_la_nodonor, g_la_other, g_la_left, g_la_flinks, g_la_fready, g_la_stored;   // stored: programs whose two parts are in memory from the store
static int la_compile(void) { static _Atomic int v = -1; int r = atomic_load(&v); if (r < 0) { r = VKA_ENV("DM_VK_PSO_LIBS_AHEAD", 0); r = r < 0 ? 0 : r > LA_MAX ? LA_MAX : r; atomic_store(&v, r); } return r; }
// With the parts made before play (DM_VK_PARTS) one thread loads a new program's from the store and compiles nothing: about a millisecond a program, so its first draw only joins
static int la_threads(void) { int n = la_compile(); return n ? n : parts_on(); }
int la_on(void) { return la_threads() != 0; }
int vka_pso_libs_ahead_on(void) { return la_on(); }
static vkla_state *la_state(void) { if (!g_la_init) { vkla_init(&g_la); g_la_init = 1; } return &g_la; }   // caller holds g_la_mu
// A pipeline key met: a prewarm record at load, a pipeline noted this run (pw_note); key: its five stage keys (pwrec.key); known: its program counts as known
void la_learn(const uint64_t key[5], const void *kb, uint32_t klen, int known) {
    if (!la_on()) return;
    vka_gkey k; memset(&k, 0, sizeof k); memcpy(&k, kb, klen < sizeof k ? klen : sizeof k); vka_vin_plain(&k);
    pthread_mutex_lock(&g_la_mu); vkla_learn(la_state(), key, &k, known); pthread_mutex_unlock(&g_la_mu);
}
int la_known(const uint64_t key[5]) { pthread_mutex_lock(&g_la_mu); int r = vkla_prog_has(&la_state()->known, key); pthread_mutex_unlock(&g_la_mu); return r; }
// With the store there is one vk-pslib. It alone reads memory for loading and sweeping, also when the program queue is idle.
static vkpl_state g_pl;
static _Atomic uint64_t g_pl_freed, g_pl_raw;
static _Atomic uint32_t g_pl_parts;
static _Atomic uint32_t g_pl_ready;   // prewarm workers, successful whole graphics pipelines only
void la_prewarmed(int kind, int built) {
    if (built && kind == VKA_PW_GFX) atomic_fetch_add(&g_pl_ready, 1);
}
static int la_memory(uint64_t t) { return vkpl_memory(&g_pl, t, (uint32_t)VKA_ENV("DM_VK_PREWARM_MEM_MB", 2048), mem_avail_mb); }
// With a large set of whole pipelines ready, far fewer draws need the libraries guessed from new
// programs. Leave cold starts and explicit budgets alone. Only the worker stops at this count.
static double la_keep_setting(void) { return VKA_ENVF("DM_VK_PARTS_KEEP", NAN); }
static uint32_t la_store_limit(double keep) {
    int saver = VKA_ENV("DM_VK_RAM_SAVER", 0);
    uint32_t ready = atomic_load(&g_pl_ready);
    if (saver <= 0 || ready < 2048 || !isnan(keep)) return 0;
    static int custom_mb = -1, told;   // one store worker, restart-only size setting
    if (custom_mb < 0) {
        char value[32];
        custom_mb = vka_env_str("DM_VK_PSO_LIBS_AHEAD_MB", value, sizeof value);
    }
    if (custom_mb) return 0;
    // On 8 GB the first area can need the room before the one-minute grace period ends.
    uint32_t limit = (vklr_strong(saver) || vktl_8gb(vka_mem_total())) ? 1024 : 2048;
    if (!told) {
        told = 1;
        VLOG("RAM saver: %u graphics pipelines ready at prewarm, stop loading ahead at %u shader parts, keep %u under pressure (%u held, %.1f MiB in the store)",
             ready, limit, limit / 2, atomic_load(&g_pl_parts), parts_bytes() / 1048576.0);
    }
    return limit;
}
// The driver's pipeline cache over DM_VK_PSO_LIBS_AHEAD_MB (0: no limit). Its size is asked (vkGetPipelineCacheData without a buffer: Mesa adds up its objects, nothing
// copied) at most every 32 libraries made or every 10 s. Only la_main calls it
static int la_over_budget(void) {   // (the la threads share it: under its own lock)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static int mb = -1; static uint64_t t_last, made_last; static size_t size;
    pthread_mutex_lock(&mu);
    if (mb < 0) mb = VKA_ENV("DM_VK_PSO_LIBS_AHEAD_MB", 512);
    int over = 0;
    if (!la_compile()) {   // loaded, not compiled: by the bytes loaded so far, and by what the phone has left (as the boot hold), asked at most every second
        uint32_t limit = la_store_limit(la_keep_setting());
        over = la_memory(now_ns()) || (mb > 0 && parts_bytes() >> 20 >= (uint64_t)mb) || (limit && atomic_load(&g_pl_parts) >= limit);
        pthread_mutex_unlock(&mu);
        return over;
    }
    if (mb > 0 && g_pc) {
        uint64_t t = now_ns(), made = atomic_load(&g_la_made_pre) + atomic_load(&g_la_made_fs);
        if (!t_last || made - made_last >= 32 || t - t_last >= 10000000000ull) {
            int sync = pc_host_sync();
            if (sync) pthread_rwlock_rdlock(&g_pc_access);
            size_t q = 0; if (vk.vkGetPipelineCacheData(V.dev, g_pc, &q, NULL) == VK_SUCCESS) size = q;
            if (sync) pthread_rwlock_unlock(&g_pc_access);
            t_last = t; made_last = made;
        }
        over = size > ((size_t)mb << 20);
    }
    pthread_mutex_unlock(&mu);
    return over;
}
// Under g_mu at the single point of publication. A draw can restore an evicted library without a new program ever naming it again.
static int lib_publish(void **slot, VkPipeline p, int cached, int kind, const void *key, size_t klen, uint64_t h) {
    if (!slot || *slot != LIB_BUSY) return 0;
    *slot = p ? (void *)p : cached ? NULL : LIB_REFUSED;
    if (!p || cached != PART_CACHED || (kind != L_PRE && kind != L_FS)) return 1;
    // A partial store hit can also bring in the other stage from the driver's cache.
    // Charge that speculative handle to the worker's count, with no store bytes.
    int stored = t_part_pc[kind == L_FS] != VK_NULL_HANDLE;
    if (!stored && !g_la_self) return 1;
    uint32_t raw = stored ? t_part_raw[kind == L_FS] : 0;
    uint32_t before = g_pl.n;
    if (!vkpl_note(&g_pl, *slot, 1, kind, key, klen, h, raw, now_ns())) {
        *slot = NULL;
        return 0;
    }
    if (g_pl.n != before) {
        parts_kept(raw);
        atomic_store(&g_pl_parts, g_pl.n);
    }
    return 1;
}
static void la_hold(const gpl_parts *G) {   // refresh existing entries named by this program, including hits that needed no load
    if (g_pre_adapt & A_COMBINED) return;
    uint64_t h[2] = {fnv(&G->key.pre, sizeof G->key.pre, 1469598103934665603ull), fnv(&G->key.fs, sizeof G->key.fs, 1469598103934665603ull)};
    pthread_mutex_lock(&g_mu);
    void *lib[2] = {km_get(&g_lib[L_PRE], &G->key.pre, h[0]), km_get(&g_lib[L_FS], &G->key.fs, h[1])};
    for (int i = 0; i < 2; i++) if (lib[i] && lib[i] != LIB_BUSY && lib[i] != LIB_REFUSED)
        vkpl_note(&g_pl, lib[i], 0, i ? L_FS : L_PRE, i ? (const void *)&G->key.fs : &G->key.pre, i ? sizeof G->key.fs : sizeof G->key.pre, h[i], 0, now_ns());
    pthread_mutex_unlock(&g_mu);
}
static void la_sweep(void) {   // at most every second, and a few hundred parts at once
    static uint64_t last; uint64_t t = now_ns(); enum { LA_SWEEP = 256 };
    if (!atomic_load(&g_pl_parts) || t - last < 1000000000ull) return;
    la_memory(t);
    int mb = VKA_ENV("DM_VK_PSO_LIBS_AHEAD_MB", 512), full = mb > 0 && parts_bytes() >> 20 >= (uint64_t)mb * 7 / 8;
    double setting = la_keep_setting();
    uint32_t limit = la_compile() ? 0 : la_store_limit(setting);
    int keep = vkpl_keep(&g_pl, setting, full || (limit && atomic_load(&g_pl_parts) >= limit * 7 / 8));
    if (limit && keep > 0) keep = (int)limit / 2;   // make room for the next area, with the same grace period
    uint64_t age = keep ? 60000000000ull : 0;   // a new program named it in the last minute: finish loading the area first
    if (keep < 0 || atomic_load(&g_pl_parts) <= (uint32_t)keep) return;
    last = t;
    vkpl_part *l = NULL;
    if (pthread_rwlock_trywrlock(&g_lib_use)) return;   // (a link is under way: the next time; a draw never waits for more than the maps' update here)
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < LA_SWEEP; i++) {
        vkpl_part *q = vkpl_take(&g_pl, t, (uint32_t)keep, age); if (!q) break;
        void **v = km_slot(&g_lib[q->kind], q->key, q->h); if (v && *v == q->lib) *v = NULL;   // (a key without a part, as after a try without a compile)
        q->chain = l; l = q;
    }
    atomic_store(&g_pl_parts, g_pl.n);
    pthread_mutex_unlock(&g_mu);
    pthread_rwlock_unlock(&g_lib_use);
    for (vkpl_part *q = l, *n; q; q = n) {
        n = q->chain; vk.vkDestroyPipeline(V.dev, (VkPipeline)q->lib, NULL);
        atomic_fetch_add(&g_pl_freed, 1); atomic_fetch_add(&g_pl_raw, q->raw); parts_freed(q->raw); vkpl_free(q);
    }
}
static void la_store(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, vka_gkey k) {   // a program's parts from the store
    pstate *S = calloc(1, sizeof *S); k.exclusive = 0; k.own_pos = 0; k.conservative = 0; k.representative = 0;
    if (sh[4]) { k.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; if (!k.patch_cp) k.patch_cp = 3; }
    if (S && pstate_fill(S, sh, lay, &k)) {
        gpl_parts G; gpl_keys(S, &k, &G);
        if (parts_load(S, &k, &G, 0) || gpl_ready(&G)) atomic_fetch_add(&g_la_stored, 1);
        parts_note(S, &k, &G); la_hold(&G);
    }
    pstate_free(S);
}
static void la_plain(vka_gkey *k) { memset(k, 0, sizeof *k); k->samples = 1; k->poly_mode = VK_POLYGON_MODE_FILL; k->vin_static = (uint32_t)!V.vin_dyn; k->gl_depth = !vka_depth_zero(); }   // (as vka_psopartjobs.c pt_state)
// A program of one stage: some games (Kirby Air Riders: about 12,000 programs) bind the vertex and the pixel shader apart, so no program names a pair and none was loaded ahead.
// With parts that fit every partner (DM_VK_FREE_PARTS) none is needed: a vertex shader's part stands alone, a pixel shader's is loaded beside any vertex shader of each start.
// One that a recipe or a draw of this run named is left: its pipelines are whole, or its part is there
static _Atomic(vka_shader *) g_la_at[PT_STARTS];
static void la_first_start(void) {   // nearly every vertex shader has the first start: one of the library, should no program have named one yet
    uint64_t *vs, *fs; uint32_t n; vka_shader_lib_graphics(&vs, &n, &fs);
    for (uint32_t i = 0; i < n && !atomic_load(&g_la_at[1]); i++) { vka_shader *s = vka_shader_by_key(vs[i]); if (pad_start_of(s) == 1) atomic_store(&g_la_at[1], s); }
    free(vs); free(fs);
}
static void la_alone(vka_shader *sh[VKA_NSTAGE], const uint64_t k5[5]) {
    pthread_mutex_lock(&g_la_mu);
    int met = vkla_prog_has(&la_state()->known, k5) || (sh[0] ? vkla_last_get(&la_state()->pre_by_vs, k5[0]) : vkla_last_get(&la_state()->fs_by_fs, k5[1])) != NULL;
    vkla_prog_add(&la_state()->known, k5);
    pthread_mutex_unlock(&g_la_mu);
    if (sh[0]) { uint32_t c = pad_start_of(sh[0]); vka_shader *none = NULL; if (c && c < PT_STARTS) atomic_compare_exchange_strong(&g_la_at[c], &none, sh[0]); }   // (the first stays: each other one would make more layouts)
    if (met) { atomic_fetch_add(&g_la_known, 1); return; }
    if (la_over_budget()) { atomic_fetch_add(&g_la_budget, 1); return; }
    static pthread_once_t once = PTHREAD_ONCE_INIT; if (sh[1]) pthread_once(&once, la_first_start);
    for (int c = sh[0] ? PT_STARTS - 1 : 1; c < PT_STARTS; c++) {
        vka_shader *q[VKA_NSTAGE] = {sh[0] ? sh[0] : atomic_load(&g_la_at[c]), sh[1]}; vka_layout none = {0}, lay = none; vka_gkey k;
        if (!q[0]) continue;
        // One pixel shader can try several descriptor starts. Stop when an earlier one filled the budget.
        if (sh[1] && c > 1 && la_over_budget()) { atomic_fetch_add(&g_la_budget, 1); return; }
        // A pixel shader's own layout is all its part needs. The one joined with the stand-in would serve no draw, and layouts are never freed (Kirby Air Riders: 12,000 such programs)
        if (sh[1]) lay = part_layout_of(q, &none, 1);
        if (!lay.id && !vka_layout_of(q, 0, &lay)) continue;
        pthread_mutex_lock(&g_la_mu); int donor = vkla_guess(la_state(), q[0]->key, k5[1], (uint32_t)!V.vin_dyn, &k); pthread_mutex_unlock(&g_la_mu);
        if (!donor) la_plain(&k);
        if (sh[1] && !parts_has(q, part_layout_of(q, &lay, 1).id, &k)) continue;   // (no vertex shader it is known to be drawn with starts it there)
        la_store(q, &lay, k);
    }
}
static void la_one(const la_job *j) {
    if (!gpl_on()) { atomic_fetch_add(&g_la_gpl, 1); return; }
    // Resolving a key can retain a layer copy and a uniform buffer even when the store load is skipped.
    // Keep the later checks too: memory can change during lookup. Draws load their parts independently.
    const int store = !la_compile();
    if (store && la_over_budget()) { atomic_fetch_add(&g_la_budget, 1); return; }
    vka_shader *sh[VKA_NSTAGE]; memset(sh, 0, sizeof sh);
    for (unsigned i = 0; i < j->n; i++) {
        // As a prewarm record's: the game's library, else the run-time layer, and a sampled keep's differing layer entry (vka_pwshader.inc). Thread-safe: the prewarm
        // threads resolve with it, the shader table under vka_shader.c's own lock
        vka_shader *s = vka_shader_by_key(j->key[i]);
        int st = s && s->e ? vka_nvn_stage(s->e->stage) : -1;
        if (st < 0) {
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("shader libraries ahead: program serial %llu left: shader %016llx not found in the library or the layer", (unsigned long long)j->serial, (unsigned long long)j->key[i]);
            atomic_fetch_add(&g_la_unres, 1); return;
        }
        if (st > 4) { atomic_fetch_add(&g_la_other, 1); return; }   // compute, task, mesh: a program whose stages the game's thread could not tell (no NVN2 control section)
        sh[st] = s;
    }
    uint64_t k5[5]; for (int i = 0; i < 5; i++) k5[i] = sh[i] ? sh[i]->key : 0;
    if (vka_free_parts && store && !sh[0] != !sh[1] && !sh[2] && !sh[3] && !sh[4]) { la_alone(sh, k5); return; }
    if (!sh[0]) { atomic_fetch_add(&g_la_other, 1); return; }
    vka_gkey k; int known, donor = 0;
    pthread_mutex_lock(&g_la_mu);
    known = vkla_prog_has(&la_state()->known, k5);
    if (!known) donor = vkla_guess(la_state(), k5[0], k5[1], (uint32_t)!V.vin_dyn, &k);
    pthread_mutex_unlock(&g_la_mu);
    if (store && !donor) { la_plain(&k); donor = 1; }
    if (known) { atomic_fetch_add(&g_la_known, 1); return; }
    if (!donor) { atomic_fetch_add(&g_la_nodonor, 1); return; }
    if (la_over_budget()) { atomic_fetch_add(&g_la_budget, 1); return; }
    vka_layout lay;
    if (!vka_layout_of(sh, 0, &lay)) { atomic_fetch_add(&g_la_unres, 1); return; }
    uint64_t key = sh[0]->key;
    if (unf_has(key)) { atomic_fetch_add(&g_la_left, 1); return; }   // its compile did not finish in an earlier run (unf_load): the frame path's
    if (store) {
        la_store(sh, &lay, k);
        pthread_mutex_lock(&g_la_mu); vkla_prog_add(&la_state()->known, k5); pthread_mutex_unlock(&g_la_mu);   // (once a program: made again, its first draw loads what went back)
        return;
    }
    int tok = gate_enter(0, gate_heavy(sh[0], sh[1]), NULL);   // speculative, as the optimizer's: after the asynchronous threads' compiles, within memory and the maps
    gate_hold(tok, key);
    pstate *P = calloc(1, sizeof *P);
    if (P) spec_begin(key);
    // Prepare the ordinary variant without the full pipeline overrides.
    k.exclusive = 0;
    k.own_pos = 0;
    k.conservative = 0;
    k.representative = 0;
    if (P && gpl_on() && !(sh[4] && !sh[3]) && pstate_fill(P, sh, &lay, &k)) { gpl_parts G; gpl_keys(P, &k, &G); VkPipeline part[2]; uint32_t np = 0; gpl_shader_parts(P, &G, part, &np, 0);
        // known from now on: the same program created again is left alone instead of being looked up and queued once more
        pthread_mutex_lock(&g_la_mu); vkla_prog_add(&la_state()->known, k5); pthread_mutex_unlock(&g_la_mu); }
    if (P) spec_end(key);
    gate_leave(tok);
    pstate_free(P);
}
static int la_behind(void) {
    if (pw_running()) return 1;
    pthread_mutex_lock(&g_mu); uint64_t w = g_opt_waiting; pthread_mutex_unlock(&g_mu);
    // Both automatic percentages are positive. Only the optimizer owns g_opt_off.
    return w != 0 && VKA_ENV("DM_VK_PSO_OPT_PCT", -1) != 0;
}
static void *la_main(void *a) {
    int slot = (int)(intptr_t)a;
    pthread_setname_np(pthread_self(), "vk-pslib"); vka_fp_host("vk-pslib");
    pthread_mutex_lock(&g_mu); g_la_claim[slot].kind = -1; pthread_mutex_unlock(&g_mu);
    g_la_self = 1 + slot; atomic_store(&g_la_claim[slot].tid, gettid());
    while (!vka_ok()) usleep(200000);   // (programs are made while the game loads, maybe before the device: it is not made from here)
    pc_open();
    if (!slot && !la_compile()) VLOG("shader parts ahead: a new program's are loaded in the background from those made before play (DM_VK_PARTS), %d MiB at most (DM_VK_PSO_LIBS_AHEAD_MB)", VKA_ENV("DM_VK_PSO_LIBS_AHEAD_MB", 512));
    else if (!slot) VLOG("shader libraries ahead: %d background thread%s (DM_VK_PSO_LIBS_AHEAD=<n>): a new program's pre-rasterization and fragment shader libraries are made in the state of "
         "earlier pipelines unless a pipeline of its stages is known, while the driver's pipeline cache is under %d MiB (DM_VK_PSO_LIBS_AHEAD_MB)%s", la_threads(), la_threads() == 1 ? "" : "s",
         VKA_ENV("DM_VK_PSO_LIBS_AHEAD_MB", 512),
         gpl_on() ? "" : "; graphics pipeline libraries are off: nothing is made");
    for (;;) {
        setpriority(PRIO_PROCESS, 0, 10);   // under the game's threads; back there if a waiting frame path raised it (la_raise)
        pause_point();
        pthread_mutex_lock(&g_la_qmu);
        if (!g_la_head && !slot && parts_on()) {   // a draw can install stored parts while the worker is idle
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec++; pthread_cond_timedwait(&g_la_cv, &g_la_qmu, &ts);
        } else while (!g_la_head) pthread_cond_wait(&g_la_cv, &g_la_qmu);
        if (!g_la_head) { pthread_mutex_unlock(&g_la_qmu); la_sweep(); continue; }
        la_job *j = g_la_head; g_la_head = j->next; if (!g_la_head) g_la_tail = &g_la_head;
        pthread_mutex_unlock(&g_la_qmu);
        pc_open();
        if (!slot) la_sweep();
        while (la_compile() && la_behind()) usleep(50000);
        la_one(j);
        atomic_fetch_add(&g_la_done, 1);
        free(j);
    }
    return NULL;
}
// The first successful worker also sweeps. A demand load may precede the first usable prefetch, or be the only load.
void la_start(void) {
    if (atomic_load(&g_la_up)) return;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t retry;
    pthread_mutex_lock(&mu);
    if (!atomic_load(&g_la_up) && now_ns() >= retry) {
        int ok = 0;
        for (int i = 0; i < la_threads(); i++) { pthread_t th; if (!vka_compiler_thread(&th, la_main, (void *)(intptr_t)ok)) { pthread_detach(th); ok++; } }
        if (ok) atomic_store(&g_la_up, 1);
        else {
            // Demand loads continue to install parts. Retry at most once per sweep interval so they can age out.
            if (!retry) VRED("shader libraries ahead: thread not started, retrying on later loads");
            retry = now_ns() + 1000000000ull;
        }
    }
    pthread_mutex_unlock(&mu);
}
// The game's thread (mtl_prog_prefetch): a program set, its n stage keys (n 0: a compute, task or mesh program; n < 0: a stage key not known yet). Only queued: no
// Vulkan call, no shader looked up, never a wait for the thread
void vka_pso_libs_ahead(uint64_t serial, const uint64_t *key, int n) {
    if (!la_on()) return;
    atomic_fetch_add(&g_la_seen, 1);
    if (n <= 0) { atomic_fetch_add(n ? &g_la_unres : &g_la_other, 1); return; }
    la_start();
    if (!atomic_load(&g_la_up)) return;
    la_job *j = calloc(1, sizeof *j); if (!j) return;
    j->serial = serial; j->n = (unsigned)(n > 6 ? 6 : n); memcpy(j->key, key, j->n * sizeof *key);
    atomic_fetch_add(&g_la_queued, 1);
    pthread_mutex_lock(&g_la_qmu); *g_la_tail = j; g_la_tail = &j->next; pthread_cond_signal(&g_la_cv); pthread_mutex_unlock(&g_la_qmu);
}
void vka_gpl_line(char *out, size_t n) {
    pthread_mutex_lock(&g_mu);
    if (n) snprintf(out, n, "libraries %llu vertex input / %llu pre-rasterization / %llu fragment shader / %llu fragment output / %llu combined, %.0f ms; %llu linked (%.1f ms), %llu optimized in the background, %llu waiting; "
                    "cache-only tries %llu hit / %llu missed (%.0f ms in the misses)%s",
                    (unsigned long long)g_nlib[L_VI], (unsigned long long)g_nlib[L_PRE], (unsigned long long)g_nlib[L_FS], (unsigned long long)g_nlib[L_FO], (unsigned long long)g_nlib[L_PREFS], g_lib_ms,
                    (unsigned long long)g_nlinked, g_link_ms, (unsigned long long)g_nopt, (unsigned long long)g_opt_waiting, (unsigned long long)g_probe_hit, (unsigned long long)g_probe_miss,
                    g_probe_miss_ns / 1e6, atomic_load(&g_gpl_off) ? "; OFF for this run (pre-rasterization refused)" : "");
    pthread_mutex_unlock(&g_mu);
    size_t o = n ? strlen(out) : 0;
    if (par_fs_on() && o + 2 < n) o += (size_t)snprintf(out + o, n - o, "; fragment shader libraries made beside their pre-rasterization one %llu (DM_VK_GPL_PAR_FS)", (unsigned long long)atomic_load(&g_par_fs));
    if (la_on() && o + 2 < n)
        snprintf(out + o, n - o, "; libraries ahead: programs %llu seen, %llu known (left), %llu queued, %llu loaded from the store (DM_VK_PARTS), %llu pre-rasterization + %llu fragment made (%.0f ms, longest %.0f ms), "
                 "%llu waiting, dropped %llu unresolved / %llu over the cache budget / %llu GPL off / %llu no donor / %llu compute, task or mesh / %llu unfinished before; "
                 "frame-path links with both shader libraries ready %llu of %llu",
                 (unsigned long long)atomic_load(&g_la_seen), (unsigned long long)atomic_load(&g_la_known), (unsigned long long)atomic_load(&g_la_queued), (unsigned long long)atomic_load(&g_la_stored),
                 (unsigned long long)atomic_load(&g_la_made_pre), (unsigned long long)atomic_load(&g_la_made_fs), atomic_load(&g_la_ns) / 1e6, atomic_load(&g_la_max_ns) / 1e6,
                 (unsigned long long)(atomic_load(&g_la_queued) - atomic_load(&g_la_done)), (unsigned long long)atomic_load(&g_la_unres), (unsigned long long)atomic_load(&g_la_budget),
                 (unsigned long long)atomic_load(&g_la_gpl), (unsigned long long)atomic_load(&g_la_nodonor), (unsigned long long)atomic_load(&g_la_other), (unsigned long long)atomic_load(&g_la_left),
                 (unsigned long long)atomic_load(&g_la_fready), (unsigned long long)atomic_load(&g_la_flinks));
    if (la_on() && !la_compile() && (o = n ? strlen(out) : 0) + 2 < n)
        snprintf(out + o, n - o, "; parts loaded ahead: %u held, %llu given back (%.1f MiB of the store, DM_VK_PARTS_KEEP)",
                 atomic_load(&g_pl_parts), (unsigned long long)atomic_load(&g_pl_freed), atomic_load(&g_pl_raw) / 1048576.0);
}
// The overlay's "Building shader libraries" line (Overlay.tick, beside the pipelines line): the percent of the programs queued so far that the thread has taken (0-99);
// -1 when the switch is off or nothing is waiting or in work (g_la_done counts a job once la_one returned)
__attribute__((visibility("default"))) int nxhost_pso_libs_progress(void) {
    if (!la_on()) return -1;
    uint64_t done = atomic_load(&g_la_done), queued = atomic_load(&g_la_queued);
    if (done >= queued) return -1;
    uint64_t pct = done * 100 / queued;
    return pct > 99 ? 99 : (int)pct;
}
#endif
