// vka_guestlate.h: a pipeline a Vulkan game asks for while it plays does not stop the game (vka_guestvk.c includes this once, after its pipeline functions' helpers)
//
// The game expects its pipeline back from vkCreate*Pipelines. The driver's cache is asked first, without compiling (VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT), so a pipeline of an earlier
// run costs nothing. One it lacks gets a handle of ours at once and is compiled on a background thread, as the NVN renderer's DM_VK_PSO_ASYNC does. Until it is there vkCmdBindPipeline binds a stand-in of
// the same layout, render pass and dynamic states that draws and computes nothing, so every command after it stays valid and only its own draws or dispatches are left out.
// Only the thread that records the frame's passes gets that, and only while frames are shown: before the first frame, and on a loading thread, the call compiles as the console's does.
// A command buffer submitted again as it was recorded would keep the stand-in for good: in a game that does that (vka_guestvk.c ran), or that says it will, the bind waits for the pipeline.
// Work the game does again anyway is left out until then (vka_guestonce.h). For work done once the game waits, at most LATE_ONCE_MS a frame in all, so that play does not stop for a large effect that takes
// seconds; what is not there by then stays undone. DM_VK_GUEST_LATE=2 waits for a picture drawn once however long it takes. Each wait is counted and timed in the log.
#include <sys/resource.h>
#include "vka_psogate.h"
int vka_gvk_late_hold;   // t_guest_vulkan: ms each background compile waits first
typedef struct keep_t { struct keep_t *next; _Alignas(16) uint8_t b[]; } keep_t;
enum { LATE_ONCE_MS = 150 };
typedef struct late_t { VkPipeline real, stand; _Atomic int state; int dead, compute, bad, gave_up; uint64_t name; _Atomic unsigned left; keep_t *mem; struct late_t *next; uint64_t t0; VkGraphicsPipelineCreateInfo g; VkComputePipelineCreateInfo c; } late_t;   // state: 0 being made, 1 made, 2 refused
static pthread_mutex_t g_late_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_late_new = PTHREAD_COND_INITIALIZER, g_late_done = PTHREAD_COND_INITIALIZER;
static late_t *g_late_q, **g_late_end = &g_late_q; static int g_late_n, g_late_thr, g_late_max;   // g_late_n: queued or being made; g_late_max: threads allowed
enum { LATE_BITS = 0x57 };
static struct { int kind; uint64_t h; } *g_dead; static int g_ndead, g_capdead;

static late_t *late_of(VkPipeline p) { uint64_t h = (uint64_t)(uintptr_t)p; return (h >> 48 & 0xff) == LATE_BITS ? (late_t *)(uintptr_t)(h & ~(0xffull << 48)) : NULL; }   // (no driver's pointer has bits 48 to 55)
static void *keep(late_t *l, const void *p, size_t n) {
    if (!p || !n) return NULL;
    keep_t *k = malloc(sizeof *k + n); if (!k) { l->bad = 1; return NULL; }
    k->next = l->mem; l->mem = k; return memcpy(k->b, p, n);
}
#define KEEP(l, p, n) ((__typeof__(p))keep(l, p, (size_t)(n) * sizeof *(p)))
// The extension structures of a create info; one not known here sends the pipeline to the driver at once
static const void *keep_chain(late_t *l, const void *p) {
    static const struct { VkStructureType t; size_t n; } FLAT[] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, sizeof(VkPipelineShaderStageRequiredSubgroupSizeCreateInfo)}, {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO, sizeof(VkPipelineTessellationDomainOriginStateCreateInfo)},
        {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT, sizeof(VkPipelineRasterizationDepthClipStateCreateInfoEXT)}, {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_CONSERVATIVE_STATE_CREATE_INFO_EXT, sizeof(VkPipelineRasterizationConservativeStateCreateInfoEXT)},
        {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT, sizeof(VkPipelineRasterizationProvokingVertexStateCreateInfoEXT)}, {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_ADVANCED_STATE_CREATE_INFO_EXT, sizeof(VkPipelineColorBlendAdvancedStateCreateInfoEXT)},
        {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, sizeof(VkPipelineViewportDepthClipControlCreateInfoEXT)}};
    const void *first = NULL; VkBaseOutStructure *last = NULL;
    for (const VkBaseInStructure *s = p; s && !l->bad; s = s->pNext) {
        VkBaseOutStructure *o = NULL;
        if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO) continue;   // (the game's own memory, only until the call returns)
        if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO) { VkPipelineRenderingCreateInfo *r = keep(l, s, sizeof *r); if (r) r->pColorAttachmentFormats = KEEP(l, r->pColorAttachmentFormats, r->colorAttachmentCount); o = (void *)r; }
        else if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT) { VkPipelineVertexInputDivisorStateCreateInfoEXT *r = keep(l, s, sizeof *r); if (r) r->pVertexBindingDivisors = KEEP(l, r->pVertexBindingDivisors, r->vertexBindingDivisorCount); o = (void *)r; }
        else for (size_t i = 0; i < sizeof FLAT / sizeof *FLAT; i++) if (FLAT[i].t == s->sType) o = keep(l, s, FLAT[i].n);
        if (!o) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("guest Vulkan: a pipeline with structure %d is compiled while the game waits", s->sType); l->bad = 1; return NULL; }
        o->pNext = NULL; if (last) last->pNext = o; else first = o; last = o;
    }
    return first;
}
static void keep_stage(late_t *l, VkPipelineShaderStageCreateInfo *s) {
    s->pName = keep(l, s->pName, strlen(s->pName) + 1); s->pNext = keep_chain(l, s->pNext); if (!s->module) l->bad = 1;
    VkSpecializationInfo *z = (VkSpecializationInfo *)KEEP(l, s->pSpecializationInfo, 1); if (z) { z->pMapEntries = KEEP(l, z->pMapEntries, z->mapEntryCount); z->pData = keep(l, z->pData, z->dataSize); } s->pSpecializationInfo = z;
}
#define STATE(T, f, type) T *f = l->g.f && l->g.f->sType == type ? (T *)KEEP(l, l->g.f, 1) : NULL; if (f) f->pNext = keep_chain(l, f->pNext); l->g.f = f; if (f)
static void keep_graphics(late_t *l, const VkGraphicsPipelineCreateInfo *ci) {
    l->g = *ci; l->g.pNext = keep_chain(l, ci->pNext); VkPipelineShaderStageCreateInfo *st = (void *)KEEP(l, ci->pStages, ci->stageCount); l->g.pStages = st; if (!st) { l->bad = 1; return; }
    VkShaderStageFlags all = 0; for (uint32_t i = 0; i < ci->stageCount && !l->bad; i++) { keep_stage(l, st + i); all |= st[i].stage; }
    if (!(all & VK_SHADER_STAGE_VERTEX_BIT) || (ci->flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) || !ci->pRasterizationState || ci->pRasterizationState->rasterizerDiscardEnable) l->bad = 1;   // (with discard the states it makes unused may be wild pointers)
    if (!(all & VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT)) l->g.pTessellationState = NULL;
    l->g.flags &= ~(VkFlags)VK_PIPELINE_CREATE_DERIVATIVE_BIT; l->g.basePipelineHandle = VK_NULL_HANDLE; l->g.basePipelineIndex = -1; if (l->bad) return;
    STATE(VkPipelineVertexInputStateCreateInfo, pVertexInputState, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO) {
        pVertexInputState->pVertexBindingDescriptions = KEEP(l, pVertexInputState->pVertexBindingDescriptions, pVertexInputState->vertexBindingDescriptionCount); pVertexInputState->pVertexAttributeDescriptions = KEEP(l, pVertexInputState->pVertexAttributeDescriptions, pVertexInputState->vertexAttributeDescriptionCount); }
    STATE(VkPipelineInputAssemblyStateCreateInfo, pInputAssemblyState, VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO) {}
    STATE(VkPipelineTessellationStateCreateInfo, pTessellationState, VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO) {}
    STATE(VkPipelineViewportStateCreateInfo, pViewportState, VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO) { pViewportState->pViewports = KEEP(l, pViewportState->pViewports, pViewportState->viewportCount); pViewportState->pScissors = KEEP(l, pViewportState->pScissors, pViewportState->scissorCount); }
    STATE(VkPipelineRasterizationStateCreateInfo, pRasterizationState, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO) {}
    STATE(VkPipelineMultisampleStateCreateInfo, pMultisampleState, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO) pMultisampleState->pSampleMask = KEEP(l, pMultisampleState->pSampleMask, ((unsigned)pMultisampleState->rasterizationSamples + 31) / 32);
    STATE(VkPipelineDepthStencilStateCreateInfo, pDepthStencilState, VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO) {}
    STATE(VkPipelineColorBlendStateCreateInfo, pColorBlendState, VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO) pColorBlendState->pAttachments = KEEP(l, pColorBlendState->pAttachments, pColorBlendState->attachmentCount);
    STATE(VkPipelineDynamicStateCreateInfo, pDynamicState, VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO) {
        pDynamicState->pDynamicStates = KEEP(l, pDynamicState->pDynamicStates, pDynamicState->dynamicStateCount);
        for (uint32_t i = 0; i < pDynamicState->dynamicStateCount && l->g.pTessellationState; i++) if (pDynamicState->pDynamicStates && pDynamicState->pDynamicStates[i] == VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY) l->bad = 1; }   // (patches need the tessellation shaders the stand-in lacks)
}
// The stand-in: a vertex shader that puts everything outside the view, or an empty compute shader, with the rest of the game's create info
static const uint32_t STAND_VS[] = {0x7230203, 0x10000, 0x8000b, 0x15, 0, 0x20011, 1, 0x6000b, 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, 0x3000e, 0, 1, 0x6000f, 0, 4, 0x6e69616d, 0, 0xd, 0x30047, 0xb, 2, 0x50048, 0xb, 0, 0xb, 0, 0x50048, 0xb, 1, 0xb, 1, 0x50048, 0xb, 2, 0xb, 3, 0x50048, 0xb, 3, 0xb, 4, 0x20013, 2, 0x30021, 3, 2, 0x30016, 6, 0x20, 0x40017, 7, 6, 4, 0x40015, 8, 0x20, 0, 0x4002b, 8, 9, 1, 0x4001c, 0xa, 6, 9, 0x6001e, 0xb, 7, 6, 0xa, 0xa, 0x40020, 0xc, 3, 0xb, 0x4003b, 0xc, 0xd, 3, 0x40015, 0xe, 0x20, 1, 0x4002b, 0xe, 0xf, 0, 0x4002b, 6, 0x10, 0x40000000, 0x4002b, 6, 0x11, 0x3f800000, 0x7002c, 7, 0x12, 0x10, 0x10, 0x10, 0x11, 0x40020, 0x13, 3, 7, 0x50036, 2, 4, 0, 3, 0x200f8, 5, 0x50041, 0x13, 0x14, 0xd, 0xf, 0x3003e, 0x14, 0x12, 0x100fd, 0x10038};
static const uint32_t STAND_CS[] = {0x7230203, 0x10000, 0x8000b, 6, 0, 0x20011, 1, 0x6000b, 1, 0x4c534c47, 0x6474732e, 0x3035342e, 0, 0x3000e, 0, 1, 0x5000f, 5, 4, 0x6e69616d, 0, 0x60010, 4, 0x11, 1, 1, 1, 0x20013, 2, 0x30021, 3, 2, 0x50036, 2, 4, 0, 3, 0x200f8, 5, 0x100fd, 0x10038};
static VkShaderModule g_stand[2]; static void stand_open(void) { module(V.dev, STAND_VS, sizeof STAND_VS / 4, g_stand); module(V.dev, STAND_CS, sizeof STAND_CS / 4, g_stand + 1); }
static int stand_make(late_t *l) {
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, stand_open); if (!g_stand[l->compute]) return 0;
    VkPipelineShaderStageCreateInfo st = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = l->compute ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_VERTEX_BIT, .module = g_stand[l->compute], .pName = "main"};
    if (l->compute) { VkComputePipelineCreateInfo c = l->c; c.stage = st; return !DRV(vkCreateComputePipelines)(V.dev, g_pc, 1, &c, NULL, &l->stand); }
    VkGraphicsPipelineCreateInfo c = l->g; VkPipelineRasterizationStateCreateInfo rs = *c.pRasterizationState; VkPipelineInputAssemblyStateCreateInfo ia; c.stageCount = 1; c.pStages = &st; rs.rasterizerDiscardEnable = VK_TRUE; c.pRasterizationState = &rs; c.pTessellationState = NULL;
    if (c.pInputAssemblyState && c.pInputAssemblyState->topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) { ia = *c.pInputAssemblyState; ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; c.pInputAssemblyState = &ia; }
    return !DRV(vkCreateGraphicsPipelines)(V.dev, g_pc, 1, &c, NULL, &l->stand);
}
static void late_free(late_t *l) { DRV(vkDestroyPipeline)(V.dev, l->real, NULL); DRV(vkDestroyPipeline)(V.dev, l->stand, NULL); for (keep_t *k = l->mem, *n; k; k = n) { n = k->next; free(k); } free(l); }
static VkResult graphics(VkDevice d, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, VkPipeline *out);
static void bury(int kind, uint64_t h);
static void *late_main(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk-glate"); vka_fp_host("vk-glate"); setpriority(PRIO_PROCESS, 0, 10);
    for (;;) {
        pthread_mutex_lock(&g_late_mu); while (!g_late_q) pthread_cond_wait(&g_late_new, &g_late_mu);
        late_t *l = g_late_q; if (!(g_late_q = l->next)) g_late_end = &g_late_q; int dead = l->dead; pthread_mutex_unlock(&g_late_mu);
        if (vka_gvk_late_hold) usleep((useconds_t)vka_gvk_late_hold * 1000);
        VkResult r = dead ? VK_ERROR_UNKNOWN : l->compute ? DRV(vkCreateComputePipelines)(V.dev, g_pc, 1, &l->c, NULL, &l->real) : graphics(V.dev, 1, &l->g, &l->real); made(1);
        if (r && !dead) VRED("guest Vulkan: the driver refused a pipeline made in the background (%d): its draws stay out", r); else if (!dead) VLOGQ(pso, "guest Vulkan: a %s pipeline was made beside the game in %.0f ms, bound %u times before", l->compute ? "compute" : "graphics", (double)(now() - l->t0) / 1e6, atomic_load(&l->left));
        pthread_mutex_lock(&g_late_mu); atomic_store(&l->state, r ? 2 : 1); dead = l->dead; __typeof__(g_dead) gone = NULL; int n = 0;
        if (!--g_late_n) { gone = g_dead; n = g_ndead; g_dead = NULL; g_ndead = g_capdead = 0; }
        pthread_cond_broadcast(&g_late_done); pthread_mutex_unlock(&g_late_mu);
        if (dead) late_free(l);
        for (int i = 0; i < n; i++) bury(gone[i].kind, gone[i].h); free(gone);
    }
    return NULL;
}
static int late_on(void) {   // whether a pipeline asked for now, by this thread, may come later
    uint64_t f = atomic_load(&g_shown); return VKA_ENV("DM_VK_GUEST_LATE", 1) && f && t_pass && f + 1 - t_pass <= 2 && now() - atomic_load(&g_shown_ns) < 1000000000ull;
}
static VkPipeline late_new(const VkGraphicsPipelineCreateInfo *g, const VkComputePipelineCreateInfo *c) {   // VK_NULL_HANDLE: compile it now
    late_t *l = calloc(1, sizeof *l); if (!l) return VK_NULL_HANDLE;
    l->t0 = now(); l->compute = !g; if (g) { keep_graphics(l, g); if (g->stageCount) { pthread_mutex_lock(&g_mu); l->name = H64(nvn_hm_get(&g_modh, KEY(g->pStages[g->stageCount - 1].module))); pthread_mutex_unlock(&g_mu); } } else { l->c = *c; l->c.pNext = keep_chain(l, c->pNext); l->c.flags &= ~(VkFlags)VK_PIPELINE_CREATE_DERIVATIVE_BIT; l->c.basePipelineHandle = VK_NULL_HANDLE; l->c.basePipelineIndex = -1; pthread_mutex_lock(&g_mu); l->name = H64(nvn_hm_get(&g_modh, KEY(c->stage.module))); pthread_mutex_unlock(&g_mu); keep_stage(l, &l->c.stage); }
    if (l->bad || !stand_make(l)) { late_free(l); return VK_NULL_HANDLE; }
    pthread_mutex_lock(&g_late_mu); pthread_t th; int want = g_late_max = vkpg_cap_default(V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
    if (g_late_thr < want && g_late_thr <= g_late_n && !pthread_create(&th, NULL, late_main, NULL)) { pthread_detach(th); g_late_thr++; }
    int ok = g_late_thr > 0; if (ok) { *g_late_end = l; g_late_end = &l->next; g_late_n++; pthread_cond_signal(&g_late_new); } pthread_mutex_unlock(&g_late_mu);
    if (!ok) { late_free(l); return VK_NULL_HANDLE; } return (VkPipeline)(uintptr_t)((uint64_t)(uintptr_t)l | (uint64_t)LATE_BITS << 48);
}
// What a pipeline being made still uses goes when none is
static int later(int kind, uint64_t h) {
    pthread_mutex_lock(&g_late_mu); int w = g_late_n > 0;
    if (w && g_ndead == g_capdead) { void *p = realloc(g_dead, (size_t)(g_capdead * 2 + 16) * sizeof *g_dead); if (p) { g_dead = p; g_capdead = g_capdead * 2 + 16; } }
    if (w && g_ndead < g_capdead) { g_dead[g_ndead].kind = kind; g_dead[g_ndead++].h = h; } pthread_mutex_unlock(&g_late_mu); return w;   // (out of memory: it is never freed)
}
// The game waits for one: it goes first, on a thread of its own when the others are busy. most: in ms, for all such waits of one frame together; 0 for no limit
static void late_wait(late_t *l, unsigned most) {
    static struct { unsigned n; double ms, longest; } g_once[2]; static unsigned g_out; static uint64_t g_frame; static double g_spent;   // under g_late_mu
    pthread_mutex_lock(&g_late_mu); if (atomic_load(&l->state) || (most && l->gave_up)) { pthread_mutex_unlock(&g_late_mu); return; }
    uint64_t t0 = now(), f = atomic_load(&g_shown); if (f != g_frame) { g_frame = f; g_spent = 0; }
    double left = most > g_spent ? most - g_spent : 0; struct timespec end; clock_gettime(CLOCK_REALTIME, &end); end.tv_nsec += (long)(left * 1e6); end.tv_sec += end.tv_nsec / 1000000000; end.tv_nsec %= 1000000000;
    late_t **p = &g_late_q; while (*p && *p != l) p = &(*p)->next;
    if (*p) { if (!(*p = l->next)) g_late_end = p; l->next = g_late_q; g_late_q = l; if (!l->next) g_late_end = &l->next;
        pthread_t th; if (g_late_thr <= g_late_max && g_late_thr < g_late_n && !pthread_create(&th, NULL, late_main, NULL)) { pthread_detach(th); g_late_thr++; } }
    int late = 0; while (!atomic_load(&l->state) && !late) { if (most) late = pthread_cond_timedwait(&g_late_done, &g_late_mu, &end) != 0; else pthread_cond_wait(&g_late_done, &g_late_mu); }
    int k = l->compute, first = 0; double t = (double)(now() - t0) / 1e6; g_spent += t; g_once[k].n++; g_once[k].ms += t; if (t > g_once[k].longest) g_once[k].longest = t;
    if (!atomic_load(&l->state)) { first = !l->gave_up; l->gave_up = 1; g_out++; }
    unsigned n = g_once[k].n; double ms = g_once[k].ms, longest = g_once[k].longest; unsigned out = g_out; pthread_mutex_unlock(&g_late_mu);
    if (n <= 16 || n % 16 == 0) VLOG("guest Vulkan: %s waited %.0f ms for a pipeline (%u waits, %.0f ms in all, longest %.0f ms%s)", k ? "compute work done once" : "a picture drawn once", t, n, ms, longest, most ? "" : "; no limit");
    if (first) VLOG("guest Vulkan: the pipeline of %s shader %016llx was not there after %.0f ms (at most %u a frame): %s is left out (%u such pipelines)", k ? "compute" : "fragment", (unsigned long long)l->name, t, most, k ? "its work done once" : "the picture drawn once with it", out);
}
static VkPipeline late_now(late_t *l) { if (atomic_load(&l->state) == 1) return l->real; atomic_fetch_add(&l->left, 1); return l->stand; }
GVKB(vkDestroyPipeline, void, VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    (void)a; late_t *l = late_of(p); if (!l) { DRV(vkDestroyPipeline)(d, p, NULL); return; }
    pthread_mutex_lock(&g_late_mu); int busy = !atomic_load(&l->state); l->dead = 1; pthread_mutex_unlock(&g_late_mu); if (!busy) late_free(l);
}
// A worker may destroy the layout after the game has retired its callbacks.
GVKB(vkCreatePipelineLayout, VkResult, VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *out) { (void)a; return DRV(vkCreatePipelineLayout)(d, ci, NULL, out); }
GVK(vkDestroyPipelineLayout, void, VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) { (void)a; if (l && !later(DEAD_LAYOUT, (uint64_t)(uintptr_t)l)) DRV(vkDestroyPipelineLayout)(d, l, NULL); }
