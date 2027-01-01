#include "fixture.h"
#include "vka_pso_parts.h"

#define H(type, n) ((type)(uintptr_t)(n))
#include "compute_host.h"
hc_device g_hc;
static char file[4096];
const void *g_pc_map = file;
size_t g_pc_map_len = sizeof file;
uint64_t *g_hc_keys = (uint64_t[]){7, 8};
uint64_t now_ns(void) { return 0; }
static dmsh_vk_entry entry;
vka_shader *vka_hold_shader(uint64_t key) {
    vka_shader *s = calloc(1, sizeof *s);
    s->key = key;
    s->e = &entry;
    return s;
}
uint64_t vka_shader_content(uint64_t key) { return key * 2; }
VkShaderModule vka_hold_module(VkDevice dev, vka_shader *cs) { return H(VkShaderModule, cs->key); }
static int honours, compiled, dropped;
static VkResult VKAPI_CALL new_cache(VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *c) {
    (void)d; (void)a; assert(ci->pInitialData == file && ci->initialDataSize == sizeof file);
    ((vka_pc_ref *)ci->pNext)->honoured = honours; *c = H(VkPipelineCache, 2); return VK_SUCCESS;
}
static void VKAPI_CALL end_cache(VkDevice d, VkPipelineCache c, const VkAllocationCallbacks *a) { (void)d; (void)a; assert(c == H(VkPipelineCache, 2)); dropped++; }
static void VKAPI_CALL end_pipe(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) { (void)d; (void)p; (void)a; }
static void VKAPI_CALL end_mod(VkDevice d, VkShaderModule p, const VkAllocationCallbacks *a) { (void)d; (void)p; (void)a; }
static void VKAPI_CALL end_layout(VkDevice d, VkPipelineLayout p, const VkAllocationCallbacks *a) { (void)d; (void)p; (void)a; }
static int layout_error;
int layout_make(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *out, int keep, const hc_device *h) {
    out->refused = layout_error == 1;
    return !layout_error;
}

static VkResult create(VkDevice dev, VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo *ci,
                       const VkAllocationCallbacks *a, VkPipeline *out) {
    if (cache == H(VkPipelineCache, 2)) {
        assert(ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
        if (ci->stage.module != H(VkShaderModule, 7)) return VK_PIPELINE_COMPILE_REQUIRED;
    } else { assert(cache == H(VkPipelineCache, 1) && !ci->flags); compiled++; }
    *out = H(VkPipeline, 3);
    return VK_SUCCESS;
}
int build_exited(void) { return 0; }
int g_spec_exiting;
pthread_mutex_t g_unf_mu = PTHREAD_MUTEX_INITIALIZER;
vkpb_set g_busy;
char g_busy_path[1100] = "c.busy";
int main(void) {
    assert(vkpb_add(&g_busy, 3));
    assert(!fclose(fopen(g_busy_path, "w")));
    vka_pso_clean_exit();
    assert(access(g_busy_path, F_OK) && !g_busy.n && g_spec_exiting);
    V.cache_ctl = 1;
    vka_pck_ent st[2] = {{0}};
    g_hc = (hc_device){.cache = H(VkPipelineCache, 1), .stamp = st, .fn = {
        .vkCreatePipelineCache=new_cache, .vkDestroyPipelineCache=end_cache, .vkCreateComputePipelines=create,
        .vkDestroyPipeline=end_pipe, .vkDestroyShaderModule=end_mod, .vkDestroyPipelineLayout=end_layout}};
    honours = 0; hc_saved(&g_hc); assert(!g_hc.saved && dropped == 1);
    assert(hc_build(0) == HC_MADE && compiled == 1 && st[0].key == 7);   // nothing to ask: compiled, as before
    st[0] = (vka_pck_ent){0}; compiled = 0;
    honours = 1; hc_saved(&g_hc); assert(g_hc.saved && dropped == 1);
    assert(hc_build(0) == HC_PRESENT && !compiled && !st[0].hash);
    assert(hc_build(1) == HC_MADE && compiled == 1 && st[1].key == 8);
    layout_error = 1; assert(hc_build(0) == HC_SKIPPED && compiled == 1);
    layout_error = 2; assert(hc_build(0) == -1 && compiled == 1);
    return 0;
}
