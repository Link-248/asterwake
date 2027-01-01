#include "fixture.h"
#include "guest/hle.h"
typedef enum { PLAT_QOS_USER_INITIATED } plat_qos_t;
// Call the C wrappers directly. No guest stack switch or assembly entry points.
#define __asm__(...)
#define used unused
#define plat_table(...) NULL
#include "vka_guestvk.c"
#undef used
#undef __asm__

static _Alignas(4096) unsigned char heap[4096];   // one live block
static int drops, wrong, allocated, freed;
static void *allocate(void *user, size_t n, size_t align, VkSystemAllocationScope scope) {
    assert(user == heap && n <= sizeof heap && align <= 4096 && allocated == freed);
    allocated++;
    return heap;
}
static void *resize(void *user, void *p, size_t n, size_t align, VkSystemAllocationScope scope) {
    assert(p == heap && n <= sizeof heap);
    return p;
}
static void release(void *user, void *p) {
    if (p != heap) { fprintf(stderr, "guest given a driver allocation\n"); wrong++; }
    else freed++;
}
static const VkAllocationCallbacks guest = {heap, allocate, resize, release};
static void *create(const VkAllocationCallbacks *a) {
    return a ? a->pfnAllocation(a->pUserData, 64, 16, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) : malloc(64);
}
static void destroy(void *p, const VkAllocationCallbacks *a) {
    drops++;
    if (a) a->pfnFree(a->pUserData, p);
    else if (p == heap) { fprintf(stderr, "driver given a guest allocation\n"); wrong++; freed++; }
    if (p != heap) free(p);
}
#define DRIVER(kind) \
static VkResult driver_vkCreate##kind(VkDevice d, const Vk##kind##CreateInfo *ci, const VkAllocationCallbacks *a, Vk##kind *out) { \
    *out = create(a); if (!strcmp(#kind, "Image")) { uint64_t k = H64(*out); nvn_hm_put(&g_wr, &k, malloc(1)); } return VK_SUCCESS; } \
static void driver_vkDestroy##kind(VkDevice d, Vk##kind h, const VkAllocationCallbacks *a) { destroy(h, a); }
DRIVER(CommandPool) DRIVER(PipelineCache) DRIVER(Image) DRIVER(PipelineLayout)

static PFN_vkVoidFunction lookup(VkDevice d, const char *name) {
#define MATCH(kind) \
    if (!strcmp(name, "vkCreate" #kind)) return (PFN_vkVoidFunction)driver_vkCreate##kind; \
    if (!strcmp(name, "vkDestroy" #kind)) return (PFN_vkVoidFunction)driver_vkDestroy##kind;
    MATCH(CommandPool) MATCH(PipelineCache) MATCH(Image) MATCH(PipelineLayout)
    abort();
}

#define CHECK(kind) do { \
    Vk##kind h = VK_NULL_HANDLE; Vk##kind##CreateInfo ci = {0}; int before = wrong; \
    assert(h_vkCreate##kind(NULL, &ci, a, &h) == VK_SUCCESS && h); \
    h_vkDestroy##kind(NULL, h, a); \
    if (wrong != before) fprintf(stderr, #kind " changed allocator\n"); \
} while (0)
int main(void) {
    vk.vkGetDeviceProcAddr = lookup;
    void *p = create(&guest); destroy(p, &guest);
    assert(allocated == 1 && freed == 1);
    for (int i = 0; i < 2; i++) {
        const VkAllocationCallbacks *a = i ? &guest : NULL;
        CHECK(CommandPool); CHECK(PipelineCache); CHECK(Image); CHECK(PipelineLayout);
        VkPipelineLayout layout; VkPipelineLayoutCreateInfo ci = {0};
        assert(!h_vkCreatePipelineLayout(NULL, &ci, a, &layout));
        g_late_n = 1; h_vkDestroyPipelineLayout(NULL, layout, a);
        assert(g_ndead == 1 && g_dead[0].kind == DEAD_LAYOUT && g_dead[0].h == H64(layout));
        g_ndead = g_late_n = 0;
        bury(g_dead[0].kind, g_dead[0].h);
    }
    assert(g_wr.n == 0);
    assert(allocated == freed && drops == 11);
    return wrong;
}
