// Capture the module and pipeline the renderer would give the driver.
#include "fixture.h"
#include "vka_pso_parts.h"
#define gettid() 1
unsigned expected_pin, expected_variant;
uint32_t *input;
size_t bytes;
void plan(unsigned sg);
#include "vka_psocs.c"
int vka_importing;
VkPipelineCache g_pc;
pthread_rwlock_t g_pc_access = PTHREAD_RWLOCK_INITIALIZER;
uint64_t crash_id(uint64_t h, const vka_shader *s) { return s->key; }
int crash_skip(uint64_t pre, uint64_t fs, uint64_t vs_key, uint64_t fs_key) { return 0; }
int build_begin(const char *what, uint64_t vs, uint64_t fs, const uint64_t *id) { return 0; }
void build_end(int i) {}
int pipe_code_want(uint64_t key) { return 0; }
void pipe_code_write(VkPipeline p, uint64_t key) { abort(); }
uint64_t now_ns(void) { return 0; }

static VkResult module(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *out) {
    assert(d == V.dev && !a && ci->sType == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    assert(fwrite(ci->pCode, 1, ci->codeSize, stdout) == ci->codeSize);
    *out = (VkShaderModule)(uintptr_t)(expected_variant + 1); return VK_SUCCESS;
}
static VkResult capture(VkDevice d, VkPipelineCache c, unsigned n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    static int calls; int refuse = getenv("REFUSE_ONCE") != NULL;   // a driver that gives up on the program is asked once more, without optimization
    assert(d == V.dev && c == (VkPipelineCache)2 && n == 1 && !a && ci->layout == (VkPipelineLayout)3 && ci->flags == (VK_PIPELINE_CREATE_DISPATCH_BASE_BIT | (calls ? VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT : 0)));
    if (refuse && !calls++) return VK_ERROR_UNKNOWN;
    assert(ci->sType == VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO && ci->stage.sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    const VkPipelineCreationFeedbackCreateInfo *fb = ci->pNext;
    assert(fb && fb->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO && fb->pPipelineCreationFeedback && !fb->pNext);
    assert(ci->stage.module == (VkShaderModule)(uintptr_t)(expected_variant + 1) && ci->stage.stage == VK_SHADER_STAGE_COMPUTE_BIT && !strcmp(ci->stage.pName, "main"));
    assert(expected_pin ? ci->stage.pNext && ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)ci->stage.pNext)->requiredSubgroupSize == expected_pin : !ci->stage.pNext);
    *out = (VkPipeline)4; return VK_SUCCESS;
}
int main(int argc, char **argv) {
    assert(argc == 9);
    V.subgroup_size = atoi(argv[1]); V.subgroup_min = atoi(argv[2]); V.subgroup_max = atoi(argv[3]);
    V.subgroup_stages = V.subgroup_req_stages = VK_SHADER_STAGE_COMPUTE_BIT;
    V.props.limits.maxComputeSharedMemorySize = atoi(argv[4]); V.subgroup_ops = VK_SUBGROUP_FEATURE_BALLOT_BIT;
    unsigned sg = atoi(argv[5]); expected_pin = atoi(argv[6]); expected_variant = atoi(argv[7]);
    plan(sg);
    dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_CS, .flags = atoi(argv[8]) ? DMSH_VK_F_SUBGROUP : 0, .bind_count = 1};
    dmsh_vk_bind b = {.kind = DMSH_VK_KIND_SHARED_SPILL};
    vka_shader cs = {.first_group = 2, .key = 0x123, .e = &e, .b = &b}; vka_layout layout = {.layout = (VkPipelineLayout)3};
    size_t cap = 1 << 20; input = malloc(cap);
    bytes = fread(input, 1, cap, stdin); assert(feof(stdin) && bytes >= 20 && !(bytes & 3));
    V.dev = (VkDevice)1; vk.vkCreateShaderModule = module;
    VkShaderModule mod = vka_hold_module(V.dev, &cs);
    assert(cs_compile(V.dev, capture, (VkPipelineCache)2, 0, &cs, &layout, mod, 0).p == (VkPipeline)4);
    free(input); return 0;
}
