// test_vk_compute_lanes.py includes the replay's own plan, choice of module, edits and pipeline builder here. No Vulkan device. The callback checks the
// pipeline request and stdout is exactly the SPIR-V going into it, for validation, interpretation and the optional device run.
#include "vulkan/vka_shlib.h"
#include "vulkan/vka_memu_spv.h"
#include "vulkan/vka_spvpatch.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VK_SHADER_STAGE_VERTEX_BIT = 1, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT = 2, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT = 4,
       VK_SHADER_STAGE_GEOMETRY_BIT = 8, VK_SHADER_STAGE_FRAGMENT_BIT = 16, VK_SHADER_STAGE_COMPUTE_BIT = 32, VK_SHADER_STAGE_TASK_BIT_EXT = 64, VK_SHADER_STAGE_MESH_BIT_EXT = 128,
       VK_DRIVER_ID_QUALCOMM_PROPRIETARY = 8, VK_DRIVER_ID_MESA_TURNIP = 18, VK_SUBGROUP_FEATURE_BALLOT_BIT = 8 };
static struct {
    unsigned driver_id, subgroup_size, subgroup_min, subgroup_max, subgroup_req_stages, subgroup_stages, subgroup_ops, mesh, dev, cs_storage_robust;
    struct { struct { unsigned maxComputeSharedMemorySize; } limits; } props;
} V;
#define VKA_ENV(k, d) (getenv(k) ? atoi(getenv(k)) : (d))
#define VLOG(...) VLOGQ(shader, __VA_ARGS__)
#define VLOGQ(tag, ...) do { if (0) fprintf(stderr, __VA_ARGS__); } while (0)
#define VRED(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define VRED_ONCE VRED
#define DM_GAME_NSUBGROUP_ONE_LANE 0
#define DM_GAME_SUBGROUP_ONE_LANE {0}
typedef struct { uint64_t key; int own_mod; const dmsh_vk_entry *e; const dmsh_vk_bind *b; const vka_shlib *lib; uint32_t varyings; uint8_t part_centroid; } vka_shader;
static int vka_importing;   // (a module of a graphics stage only)
static uint8_t part_centroid(const uint32_t *w, size_t nb) { (void)w; (void)nb; return 0; }
const dmsh_vk_module *vka_shlib_module(const vka_shlib *lib, const dmsh_vk_entry *e, int variant) {
    static dmsh_vk_module modules[6]; modules[variant].variant = variant; return &modules[variant];
}
#define vka_spv_exchanges(...) (assert(V.subgroup_size != 32 && V.subgroup_size != 64 && !expected_pin), vka_spv_exchanges(__VA_ARGS__))
static unsigned expected_pin, expected_variant;
#include "plan.inc"

// Only the fields the replay passes to vkCreateComputePipelines. The callback stands in for that call.
typedef unsigned VkPipeline, VkPipelineCache, VkDevice, VkShaderModule, VkPipelineCreateFlags, VkPipelineCreationFeedback;
typedef int VkResult;
enum { VK_SUCCESS, VK_NULL_HANDLE = 0, VK_ERROR_INITIALIZATION_FAILED = -3, VK_ERROR_FEATURE_NOT_PRESENT = -8, VK_ERROR_UNKNOWN = -13, VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT = 1, VK_PIPELINE_CREATE_DISPATCH_BASE_BIT = 16, PIPE_CODE_FLAGS = 64,
       VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
       VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT, VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO,
       VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
typedef struct { unsigned type; size_t codeSize; const uint32_t *pCode; } VkShaderModuleCreateInfo;
typedef struct { unsigned type, requiredSubgroupSize; } VkPipelineShaderStageRequiredSubgroupSizeCreateInfo;
typedef struct { unsigned type, storageBuffers; } VkPipelineRobustnessCreateInfoEXT;
typedef struct { unsigned type; VkPipelineCreationFeedback *pPipelineCreationFeedback; void *pNext; } VkPipelineCreationFeedbackCreateInfo;
typedef struct {
    unsigned type, flags, layout; void *pNext;
    struct { unsigned type, stage, module; VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *pNext; const char *pName; } stage;
} VkComputePipelineCreateInfo;
typedef VkResult (*PFN_vkCreateComputePipelines)(VkDevice, VkPipelineCache, unsigned, const VkComputePipelineCreateInfo *, void *, VkPipeline *);
typedef struct { unsigned layout; } vka_layout;
static unsigned g_pc;
static pthread_rwlock_t g_pc_access;
static struct {
    void (*vkDestroyPipeline)(VkDevice, VkPipeline, void *);
    VkResult (*vkCreateShaderModule)(VkDevice, const VkShaderModuleCreateInfo *, void *, VkShaderModule *);
} vk;
static uint32_t *input;
static size_t bytes;
static uint32_t *lib_words(const vka_shlib *lib, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *nb, char *err, size_t errn) {
    assert(m->variant == expected_variant);
    *nb = bytes;
    return memcpy(malloc(bytes), input, bytes);
}
static int vka_mixed_bindings(uint32_t *w, size_t n, dmsh_vk_bind *b, int count) { abort(); }
static const dmsh_vk_bind *vka_unplaced(const dmsh_vk_bind *b, unsigned count) { return 0; }
#include "module.inc"
static uint64_t crash_id(int stage, vka_shader *s) { return s->key; }
static int crash_skip(uint64_t id, int i, uint64_t key, int j) { return 0; }
static int vka_shader_first_group(vka_shader *s) { return 0; }
static int build_begin(const char *what, uint64_t key, int i, const uint64_t *id) { return 0; }
static void build_end(int i) {}
static int pc_host_sync(void) { return 0; }
static int pipe_code_want(uint64_t key) { return 0; }
static void pipe_code_write(VkPipeline p, uint64_t key) {}
static uint64_t now_ns(void) { return 0; }
#include "compile.inc"

static VkResult module(VkDevice d, const VkShaderModuleCreateInfo *ci, void *a, VkShaderModule *out) {
    assert(d == 1 && !a && ci->type == VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    assert(fwrite(ci->pCode, 1, ci->codeSize, stdout) == ci->codeSize);
    *out = expected_variant + 1; return VK_SUCCESS;
}
static VkResult capture(VkDevice d, VkPipelineCache c, unsigned n, const VkComputePipelineCreateInfo *ci, void *a, VkPipeline *out) {
    static int calls; int refuse = getenv("REFUSE_ONCE") != NULL;   // a driver that gives up on the program is asked once more, without optimization
    assert(d == 1 && c == 2 && n == 1 && !a && ci->layout == 3 && ci->flags == (VK_PIPELINE_CREATE_DISPATCH_BASE_BIT | (calls ? VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT : 0)));
    if (refuse && !calls++) return VK_ERROR_UNKNOWN;
    assert(ci->type == VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO && ci->stage.type == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    VkPipelineCreationFeedbackCreateInfo *fb = ci->pNext;
    assert(fb && fb->type == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO && fb->pPipelineCreationFeedback && !fb->pNext);
    assert(ci->stage.module == expected_variant + 1 && ci->stage.stage == VK_SHADER_STAGE_COMPUTE_BIT && !strcmp(ci->stage.pName, "main"));
    assert(expected_pin ? ci->stage.pNext && ci->stage.pNext->requiredSubgroupSize == expected_pin : !ci->stage.pNext);
    *out = 4; return VK_SUCCESS;
}
int main(int argc, char **argv) {
    assert(argc == 9);
    V.subgroup_size = atoi(argv[1]); V.subgroup_min = atoi(argv[2]); V.subgroup_max = atoi(argv[3]);
    V.subgroup_stages = V.subgroup_req_stages = VK_SHADER_STAGE_COMPUTE_BIT;
    V.props.limits.maxComputeSharedMemorySize = atoi(argv[4]); V.subgroup_ops = VK_SUBGROUP_FEATURE_BALLOT_BIT;
    unsigned sg = atoi(argv[5]); expected_pin = atoi(argv[6]); expected_variant = atoi(argv[7]);
    vka_shader_sg_plan(sg); shuffle_plan(); half_bcast_plan(sg);
    dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_CS, .flags = atoi(argv[8]) ? DMSH_VK_F_SUBGROUP : 0, .bind_count = 1};
    dmsh_vk_bind b = {.kind = DMSH_VK_KIND_SHARED_SPILL};
    vka_shader cs = {.key = 0x123, .e = &e, .b = &b}; vka_layout layout = {.layout = 3};
    size_t cap = 1 << 20; input = malloc(cap);
    bytes = fread(input, 1, cap, stdin); assert(feof(stdin) && bytes >= 20 && !(bytes & 3));
    V.dev = 1; vk.vkCreateShaderModule = module;
    VkShaderModule mod = vka_hold_module(1, &cs);
    assert(cs_compile(1, capture, 2, 0, &cs, &layout, mod, 0).p == 4);
    free(input); return 0;
}
