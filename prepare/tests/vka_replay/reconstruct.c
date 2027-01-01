#include "fixture.h"
#include "vka_dlss.c"
#include "dlss_host.h"

static int attempts, fail, live, clears, retired, reject_copy;
static uintptr_t id;
static VkResult create(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *img) {
    *img = (VkImage)++id;
    live++;
    return VK_SUCCESS;
}
static void destroy(VkDevice d, VkImage i, const VkAllocationCallbacks *a) { live--; }
static void requirements(VkDevice d, VkImage i, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){4096, 256, 1}; }
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) { return 0; }
static VkResult allocate(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    *m = (VkDeviceMemory)id;
    return ++attempts == fail ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
static void release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {}
static VkResult bind(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize offset) { return VK_SUCCESS; }
static VkResult view(VkDevice d, const VkImageViewCreateInfo *v, const VkAllocationCallbacks *a, VkImageView *out) {
    *out = (VkImageView)id;
    return VK_SUCCESS;
}
static void drop(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) {}
void vka_img_barrier(VkCommandBuffer cb, VkImage i, VkImageAspectFlags a, VkImageLayout from, VkImageLayout to) {}
uint64_t vka_fence_use(void) { return 1; }
void vka_after(uint64_t f, void (*fn)(void *), void *p) { abort(); }
int vka_after_copy(uint64_t f, void (*fn)(void *), const void *p, size_t n) {
    if (reject_copy) return 0;
    assert(f == 1 && n >= 2*sizeof(wimg) && !((const wimg *)p)[n/sizeof(wimg)-1].img);
    retired += n/sizeof(wimg)-1;
    fn((void *)p);
    return 1;
}
static void clear(VkCommandBuffer cb, VkImage img, VkImageLayout layout, const VkClearColorValue *value,
                  uint32_t n, const VkImageSubresourceRange *range) {
    assert(img && n == 1 && layout == VK_IMAGE_LAYOUT_GENERAL);
    clears++;
}

static void resize(void) {
    assert(work_get(0, gsr_work, 33,19,65,37) == 2);
    assert(live == 10 && clears == 10);
    unsigned char before[sizeof D];
    memcpy(before, &D, sizeof D);
    for (int i=1; i<=11; ++i) {
        fail=i;
        attempts=0;
        reject_copy=(i==11);
        assert(!work_get(0, gsr_work, 961,541,1921,1081));
        assert(attempts == (reject_copy ? 10 : i));
        assert(live == 10 && clears == 10 && !retired);
        assert(!memcmp(before, &D, sizeof D));
    }
    fail=reject_copy=attempts=0;
    assert(work_get(0, gsr_work, 33,19,65,37) == 1 && attempts == 0);
    // Isolate the work-image width and dispatch-height limits.
    V.props.limits.maxComputeWorkGroupCount[0] = 1024; D.work_limit.height = 8192;
    assert(!work_get(0, gsr_work, 33,19,65,4097) && attempts == 0);
    assert(!work_get(0, gsr_work, 33,19,4097,37) && attempts == 0);
    assert(work_get(0, gsr_work, 33,19,67,39) == 2 && attempts == 4);
    assert(work_get(0, gsr_work, 22,13,67,39) == 2 && attempts == 10);
    assert(live == 10 && clears == 20 && retired == 10);
    assert(work_get(0, fsr_work, 22,13,67,39) == 1 && attempts == 11);
    assert(live == 11 && clears == 21 && retired == 10);
}

static void properties(VkPhysicalDevice pd, VkFormat fmt, VkFormatProperties *p) {
    p->optimalTilingFeatures = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
}
static void pipeline(VkCommandBuffer c, VkPipelineBindPoint b, VkPipeline p) {}
static void push(VkCommandBuffer c, VkPipelineBindPoint b, VkPipelineLayout l, uint32_t i, uint32_t n, const VkWriteDescriptorSet *w) {}
static void dispatch(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) {}
static void barrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags d,
                    uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *buf,
                    uint32_t ni, const VkImageMemoryBarrier *img) {}
static void blit(VkCommandBuffer cb, VkImage src, VkImageLayout a, VkImage dst, VkImageLayout b,
                 uint32_t n, const VkImageBlit *copy, VkFilter filter) {}
static int passes;
static float pc[32];
static void constants(VkCommandBuffer c, VkPipelineLayout l, VkShaderStageFlags s, uint32_t off, uint32_t n, const void *data) {
    if (!passes++) { assert(!off && n == sizeof pc); memcpy(pc, data, n); }
}
static void history(void) {
    D.p[P_GCONV] = D.p[P_GCONV_OUT] = (VkPipeline)1;
    tex_t depth = {.serial=DLSS_DEPTH}, motion = {.serial=DLSS_MOTION};
    p_dlss o = {0};
    o.tex[DLSS_DEPTH] = &depth; o.tex[DLSS_MOTION] = &motion;
    for (int full = 0; full <= 1; full++) for (int i = 0; i < 2; i++) {
        o.pre_exposure = i ? 2 : 0.5f;
        o.flags = full ? 0 : 2;
        passes = 0;
        assert(vka_dlss_run(0, &o, 3, images+DLSS_COLOR, 0, 0, 0, 0, 16, 16, images+DLSS_OUTPUT, 0, 0, 0, 0, 32, 24) == 3);
        // The conversion shader reads range at byte 52 and motion_grid at byte 72.
        assert(passes == 4 && o.pre_exposure * pc[13] == 0.02f);
        assert(pc[18] == (full ? 2.f : 0.f) && pc[19] == (full ? 1.5f : 0.f));
    }
}
void fsr_history(vka_img *images);
int main(int argc, char **argv) {
    vk.vkCreateImage = create; vk.vkDestroyImage = destroy;
    vk.vkGetImageMemoryRequirements = requirements;
    vk.vkAllocateMemory = allocate; vk.vkFreeMemory = release; vk.vkBindImageMemory = bind;
    vk.vkCreateImageView = view; vk.vkDestroyImageView = drop; vk.vkCmdClearColorImage = clear;
    vk.vkGetPhysicalDeviceFormatProperties = properties; vk.vkCmdBlitImage = blit;
    vk.vkCmdBindPipeline = pipeline; vk.vkCmdPushDescriptorSetKHR = push; vk.vkCmdDispatch = dispatch;
    vk.vkCmdPipelineBarrier = barrier; vk.vkCmdPushConstants = constants;
    D.state = 1;
    V.max_alloc = V.memp.memoryHeaps[0].size = 4096;
    D.work_limit = (VkExtent3D){4096,4096,1};
    V.props.limits.maxComputeWorkGroupCount[0] = 512;
    V.props.limits.maxComputeWorkGroupCount[1] = 512;
    for (int i = 0; i < DLSS_TEXTURES; i++)
        images[i] = (vka_img){.w=64, .h=64, .samples=1, .levels=1, .layers=1, .usage=WORK_USAGE,
            .aspect=i == DLSS_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
            .f={.vk=VK_FORMAT_R16G16B16A16_SFLOAT}};
    if (argc == 1) resize();
    else if (!strcmp(argv[1], "gsr")) history();
    else fsr_history(images);
}
int vka_gp_active;
void vka_gp_mark(VkCommandBuffer cb, const char *file, int line) {}
void vka_gp_builtin(VkCommandBuffer cb, const char *name, uint64_t groups) { abort(); }
void vka_compute_push_invalidate(void) {}
