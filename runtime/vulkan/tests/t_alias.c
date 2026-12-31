// Guest memory probes must use the replay queue and send their own transfers even during a shader-only run.
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <string.h>
#define F(name) PFN_##name name;
typedef struct {
    F(vkGetDeviceProcAddr) F(vkGetDeviceQueue) F(vkCreateCommandPool) F(vkDestroyCommandPool) F(vkAllocateCommandBuffers)
    F(vkResetCommandBuffer) F(vkBeginCommandBuffer) F(vkEndCommandBuffer) F(vkCmdFillBuffer) F(vkCmdCopyBuffer) F(vkCmdPipelineBarrier) F(vkQueueSubmit) F(vkQueueWaitIdle)
    F(vkGetPhysicalDeviceExternalBufferProperties) F(vkGetMemoryFdKHR) F(vkCreateBuffer) F(vkDestroyBuffer) F(vkGetBufferMemoryRequirements)
    F(vkAllocateMemory) F(vkFreeMemory) F(vkBindBufferMemory) F(vkMapMemory) F(vkUnmapMemory)
} vka_fns;
#undef F
#include "vulkan/vka_fd_alias.h"

static uint32_t data[64], value, submits, family;
static int discard;
static void queue(VkDevice d, uint32_t q, uint32_t i, VkQueue *out) { assert(q == family && i == 0); *out = (VkQueue)1; }
static VkResult pool(VkDevice d, const VkCommandPoolCreateInfo *i, const VkAllocationCallbacks *a, VkCommandPool *out) {
    assert(i->queueFamilyIndex == family); *out = (VkCommandPool)1; return VK_SUCCESS;
}
static void destroy(VkDevice d, VkCommandPool p, const VkAllocationCallbacks *a) {}
static VkResult alloc(VkDevice d, const VkCommandBufferAllocateInfo *i, VkCommandBuffer *out) { *out = (VkCommandBuffer)1; return VK_SUCCESS; }
static VkResult reset(VkCommandBuffer b, VkCommandBufferResetFlags f) { return VK_SUCCESS; }
static VkResult begin(VkCommandBuffer b, const VkCommandBufferBeginInfo *i) { return VK_SUCCESS; }
static VkResult end(VkCommandBuffer b) { return VK_SUCCESS; }
static void fill(VkCommandBuffer c, VkBuffer b, VkDeviceSize off, VkDeviceSize n, uint32_t v) { assert(!off && n == sizeof data / 2); value = v; }
static void copy(VkCommandBuffer c, VkBuffer a, VkBuffer b, uint32_t n, const VkBufferCopy *i) {
    assert(a == b && n == 1 && !i->srcOffset && i->dstOffset == sizeof data / 2 && i->size == i->dstOffset); value = 0;
}
static void barrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags f, uint32_t n, const VkMemoryBarrier *m,
                    uint32_t p, const VkBufferMemoryBarrier *s, uint32_t t, const VkImageMemoryBarrier *h) { assert(n == 1 && b == VK_PIPELINE_STAGE_HOST_BIT); }
static VkResult submit(VkQueue q, uint32_t n, const VkSubmitInfo *i, VkFence f) {
    assert(n == 1 && i->commandBufferCount == 1); submits++;
    if (!discard) {
        if (value) for (int k = 0; k < 32; k++) data[k] = value;
        else memcpy(data + 32, data, sizeof data / 2);
    }
    return VK_SUCCESS;
}
static VkResult empty(VkQueue q, uint32_t n, const VkSubmitInfo *i, VkFence f) { return VK_SUCCESS; }
static VkResult idle(VkQueue q) { return VK_SUCCESS; }
static PFN_vkVoidFunction get(VkDevice dev, const char *name) { assert(!strcmp(name, "vkQueueSubmit")); return (PFN_vkVoidFunction)submit; }

int main(void) {
    VkQueueFamilyProperties qp[] = {{.queueFlags = VK_QUEUE_SPARSE_BINDING_BIT}, {.queueFlags = VK_QUEUE_GRAPHICS_BIT},
                                    {.queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT}};
    assert(vka_graphics_queue(qp, 2) == UINT32_MAX);
    family = vka_graphics_queue(qp, 3);
    assert(family == 2);
    vka_fns f = {get, queue, pool, destroy, alloc, reset, begin, end, fill, copy, barrier, empty, idle};
    vka_fd_memory m = {.buf = (VkBuffer)1};
    size_t gpu, cpu;
    assert(!vka_alias_exchange(&f, (VkDevice)1, family, &m, data, sizeof data, &gpu, &cpu));
    assert(submits == 4 && gpu == 32 && cpu == 32);
    discard = 1;
    assert(!vka_alias_exchange(&f, (VkDevice)1, family, &m, data, sizeof data, &gpu, &cpu));
    assert(!gpu && !cpu);
    puts("t_alias: ok");
    return 0;
}
