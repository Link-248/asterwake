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

static uint32_t *data;
static size_t bytes;
static uint32_t value, submits, family;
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
static void fill(VkCommandBuffer c, VkBuffer b, VkDeviceSize off, VkDeviceSize n, uint32_t v) { assert(!off && n == bytes / 2); value = v; }
static void copy(VkCommandBuffer c, VkBuffer a, VkBuffer b, uint32_t n, const VkBufferCopy *i) {
    assert(a == b && n == 1 && !i->srcOffset && i->dstOffset == bytes / 2 && i->size == i->dstOffset); value = 0;
}
static void barrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags f, uint32_t n, const VkMemoryBarrier *m,
                    uint32_t p, const VkBufferMemoryBarrier *s, uint32_t t, const VkImageMemoryBarrier *h) { assert(n == 1 && b == VK_PIPELINE_STAGE_HOST_BIT); }
static VkResult submit(VkQueue q, uint32_t n, const VkSubmitInfo *i, VkFence f) {
    assert(n == 1 && i->commandBufferCount == 1); submits++;
    if (!discard) {
        if (value) for (size_t k = 0; k < bytes / 8; k++) data[k] = value;
        else memcpy(data + bytes / 8, data, bytes / 2);
    }
    return VK_SUCCESS;
}
static VkResult empty(VkQueue q, uint32_t n, const VkSubmitInfo *i, VkFence f) { return VK_SUCCESS; }
static VkResult idle(VkQueue q) { return VK_SUCCESS; }
static PFN_vkVoidFunction get(VkDevice dev, const char *name) { assert(!strcmp(name, "vkQueueSubmit")); return (PFN_vkVoidFunction)submit; }


// A driver can export one handle type, or both but with only the dma-buf mappable at the guest address.
static VkExternalMemoryHandleTypeFlagBits wanted;
static int tried, allocated, freed, ahb, fileno_for_map;
static void query(VkPhysicalDevice d, const VkPhysicalDeviceExternalBufferInfo *q, VkExternalBufferProperties *p) {
    tried |= q->handleType;
    if (q->handleType == wanted) {
        p->externalMemoryProperties.compatibleHandleTypes = q->handleType;
        p->externalMemoryProperties.externalMemoryFeatures = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
    }
}
static VkResult create(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a, VkBuffer *b) {
    const VkExternalMemoryBufferCreateInfo *info = i->pNext;
    assert(i->usage == vka_guest_usage(1) && info->handleTypes == wanted);
    *b = (VkBuffer)1; return VK_SUCCESS;
}
static void no_buffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) {}
static void requirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){65536, 4096, 1}; }
static VkResult memory(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    const VkExportMemoryAllocateInfo *info = i->pNext;
    assert(info->handleTypes == wanted);
    allocated++; *m = (VkDeviceMemory)1; return VK_SUCCESS;
}
static void release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { freed++; }
static VkResult bind_buffer(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize s) { return VK_SUCCESS; }
static void *mapped;
static VkResult map(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize n, VkMemoryMapFlags flags, void **out) {
    data = *out = mapped = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fileno_for_map, 0);
    assert(mapped != MAP_FAILED); return VK_SUCCESS;
}
static void unmap(VkDevice d, VkDeviceMemory m) { assert(!munmap(mapped, 65536)); }
static VkResult export_fd(VkDevice d, const VkMemoryGetFdInfoKHR *fd, int *out) {
    assert(fd->handleType == wanted);
    *out = dup(fileno_for_map); return VK_SUCCESS;
}
void vka_ahb_off(void) {}
VkResult vka_ahb_create(vka_fns *f, VkDevice d, const VkPhysicalDeviceMemoryProperties *mp, VkDeviceSize n, int b, vka_fd_memory *m) {
    assert(0); return VK_ERROR_FEATURE_NOT_PRESENT;
}
int vka_ahb_probe(vka_fns *f, VkDevice d, uint32_t qf, const VkPhysicalDeviceMemoryProperties *mp, int b, char *why, size_t n) {
    assert(qf == family);
    return ahb;
}


static void exports(vka_fns f) {
    f.vkGetPhysicalDeviceExternalBufferProperties = query; f.vkCreateBuffer = create; f.vkDestroyBuffer = no_buffer;
    f.vkGetBufferMemoryRequirements = requirements; f.vkAllocateMemory = memory; f.vkFreeMemory = release;
    f.vkBindBufferMemory = bind_buffer; f.vkMapMemory = map; f.vkUnmapMemory = unmap; f.vkGetMemoryFdKHR = export_fd;
    const int opaque = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, dma = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    FILE *file = tmpfile(); bytes = 65536; assert(file && !ftruncate(fileno_for_map = fileno(file), bytes));
    VkPhysicalDeviceMemoryProperties mp = {.memoryTypeCount = 1};
    mp.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    char why[512];
    discard = 0;
    wanted = dma;
    assert(!vka_alias_probe(&f, NULL, NULL, family, &mp, 1, opaque, 0, why, sizeof why));
    assert(tried == opaque && !allocated);
    int kind = vka_alias_probe(&f, NULL, NULL, family, &mp, 1, opaque | dma, 0, why, sizeof why);
    assert(kind == dma && tried == (opaque | dma) && allocated == 1 && freed == 1);
    vka_fd_memory m;
    assert(!vka_fd_create(&f, NULL, NULL, &mp, bytes, 1, kind, &m));
    vka_fd_destroy(&f, NULL, &m);
    discard = 1;
    assert(!vka_alias_probe(&f, NULL, NULL, family, &mp, 1, opaque | dma, 1, why, sizeof why));
    ahb = 1;
    assert(vka_alias_probe(&f, NULL, NULL, family, &mp, 1, opaque | dma, 1, why, sizeof why) == VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID);
    wanted = opaque; tried = 0;
    assert(vka_alias_probe(&f, NULL, NULL, family, &mp, 1, opaque | dma, 1, why, sizeof why) == opaque);
    assert(tried == opaque && allocated == freed);
    fclose(file);
}

int main(void) {
    uint32_t words[64]; data = words; bytes = sizeof words;
    VkQueueFamilyProperties qp[] = {{.queueFlags = VK_QUEUE_SPARSE_BINDING_BIT}, {.queueFlags = VK_QUEUE_GRAPHICS_BIT},
                                    {.queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT}};
    assert(vka_graphics_queue(qp, 2) == UINT32_MAX);
    family = vka_graphics_queue(qp, 3);
    assert(family == 2);
    vka_fns f = {get, queue, pool, destroy, alloc, reset, begin, end, fill, copy, barrier, empty, idle};
    vka_fd_memory m = {.buf = (VkBuffer)1};
    size_t gpu, cpu;
    assert(!vka_alias_exchange(&f, (VkDevice)1, family, &m, data, bytes, &gpu, &cpu));
    assert(submits == 4 && gpu == 32 && cpu == 32);
    discard = 1;
    assert(!vka_alias_exchange(&f, (VkDevice)1, family, &m, data, bytes, &gpu, &cpu));
    assert(!gpu && !cpu);
    exports(f);
    puts("t_alias: ok");
    return 0;
}
