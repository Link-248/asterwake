// t_remap_probe: the placed-map probe (vka_remap_probe.h) must not unmap a range twice. The driver here gives the range back at the unmap, as a real one does, and another
// "thread" gets it at once: its page must still be there after the probe. (On the Pixel that was a new thread's stack, and the process died.)
#include <vulkan/vulkan_core.h>
#include <stdio.h>
#include <sys/mman.h>
typedef struct {
    PFN_vkCreateBuffer vkCreateBuffer; PFN_vkDestroyBuffer vkDestroyBuffer; PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements; PFN_vkBindBufferMemory vkBindBufferMemory;
    PFN_vkAllocateMemory vkAllocateMemory; PFN_vkFreeMemory vkFreeMemory; PFN_vkMapMemory vkMapMemory; PFN_vkUnmapMemory vkUnmapMemory; PFN_vkMapMemory2KHR vkMapMemory2KHR; PFN_vkUnmapMemory2KHR vkUnmapMemory2KHR;
} vka_fns;
static VkBufferUsageFlags vka_guest_usage(int bda) { (void)bda; return VK_BUFFER_USAGE_TRANSFER_SRC_BIT; }
#include "vulkan/vka_remap_probe.h"

enum { N = 65536, MARK = 0x07e40714 };
static int g_fd; static void *g_at, *g_other;   // the memory, its map, and what the other thread got
static VkResult VKAPI_CALL buf(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a, VkBuffer *b) { (void)d; (void)i; (void)a; *b = (VkBuffer)1; return VK_SUCCESS; }
static void VKAPI_CALL nobuf(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)d; (void)b; (void)a; }
static void VKAPI_CALL req(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { (void)d; (void)b; *r = (VkMemoryRequirements){N, 4096, 1}; }
static VkResult VKAPI_CALL bind(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)b; (void)m; (void)o; return VK_SUCCESS; }
static VkResult VKAPI_CALL mem(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *m) { (void)d; (void)i; (void)a; *m = (VkDeviceMemory)1; return VK_SUCCESS; }
static void VKAPI_CALL nomem(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { (void)d; (void)m; (void)a; }
static VkResult map_at(void *at, void **p) { *p = g_at = mmap(at, N, PROT_READ | PROT_WRITE, MAP_SHARED | (at ? MAP_FIXED : 0), g_fd, 0); return g_at == MAP_FAILED ? VK_ERROR_MEMORY_MAP_FAILED : VK_SUCCESS; }
static VkResult VKAPI_CALL map(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize n, VkMemoryMapFlags f, void **p) { (void)d; (void)m; (void)o; (void)n; (void)f; return map_at(NULL, p); }
static void VKAPI_CALL unmap(VkDevice d, VkDeviceMemory m) { (void)d; (void)m; munmap(g_at, N); }
static VkResult VKAPI_CALL map2(VkDevice d, const VkMemoryMapInfoKHR *i, void **p) { (void)d; return map_at(((const VkMemoryMapPlacedInfoEXT *)i->pNext)->pPlacedAddress, p); }
static VkResult VKAPI_CALL unmap2(VkDevice d, const VkMemoryUnmapInfoKHR *i) {
    (void)d; (void)i; munmap(g_at, N); g_other = mmap(g_at, N, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0); *(int *)g_other = MARK; return VK_SUCCESS; }

int main(void) {
    FILE *f = tmpfile(); if (!f || ftruncate(g_fd = fileno(f), N)) { perror("tmpfile"); return 1; }
    vka_fns fns = {buf, nobuf, req, bind, mem, nomem, map, unmap, map2, unmap2}; char why[128];
    int ok = vka_guest_remap_probe(&fns, (VkDevice)1, 0, 0, N, why, sizeof why);
    if (!ok) { printf("FAIL the probe: %s\n", why); return 1; }
    if (msync(g_other, N, MS_ASYNC) || *(int *)g_other != MARK) { printf("FAIL the probe unmapped memory another thread had been given\n"); return 1; }
    printf("t_remap_probe: ok\n"); return 0;
}
