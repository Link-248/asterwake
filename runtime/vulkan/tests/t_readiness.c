// Drive the actual readiness entry point with an Android loader that fails before a usable device exists.
#include "vulkan/vka.h"
#define VK_KHR_ANDROID_SURFACE_EXTENSION_NAME "VK_KHR_android_surface"
#include <dlfcn.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static int opened, finished, created, destroyed, absent_surface, memory_pressure;
void *vka_driver_open(void) { return opened ? (void *)1 : NULL; }
void vka_driver_finish(int ok) { assert(ok); finished++; }
const char *vka_driver_tag(void) { return "package"; }
int vka_driver_mapped(void) { return 1; }
static VkResult version(uint32_t *v) { *v = VK_API_VERSION_1_3; return VK_SUCCESS; }
static VkResult instance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out) {
    assert(ci->enabledExtensionCount == 2);
    assert(!strcmp(ci->ppEnabledExtensionNames[0], VK_KHR_SURFACE_EXTENSION_NAME));
    assert(!strcmp(ci->ppEnabledExtensionNames[1], VK_KHR_ANDROID_SURFACE_EXTENSION_NAME));
    if (absent_surface) return VK_ERROR_EXTENSION_NOT_PRESENT;
    *out = (VkInstance)1;
    created++;
    return VK_SUCCESS;
}
static void destroy(VkInstance inst, const VkAllocationCallbacks *a) { assert(inst); destroyed++; }
static VkResult enumerate(VkInstance inst, uint32_t *n, VkPhysicalDevice *p) {
    assert(inst && *n == 1 && p);
    *n = 0;
    return memory_pressure ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}
static PFN_vkVoidFunction get(VkInstance inst, const char *name) {
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)instance;
    if (!strcmp(name, "vkDestroyInstance")) return (PFN_vkVoidFunction)destroy;
    if (!strcmp(name, "vkEnumerateInstanceVersion")) return (PFN_vkVoidFunction)version;
    if (!strcmp(name, "vkEnumeratePhysicalDevices")) return (PFN_vkVoidFunction)enumerate;
    return NULL;
}
static void *symbol(void *lib, const char *name) { assert(lib == (void *)1 && !strcmp(name, "vkGetInstanceProcAddr")); return (void *)get; }

#define __ANDROID__ 1
#define dlsym symbol
#include "../vka_readiness.c"
#undef dlsym
void vka_ahb_off(void) {}
int vka_ahb_probe(vka_fns *f, VkDevice dev, uint32_t qf, const VkPhysicalDeviceMemoryProperties *mp, int bda, char *why, size_t n) { abort(); }

int main(void) {
    char answer[4096];
    setenv("DM_VK_DRIVER", "custom", 1);
    assert(nxhost_vk_readiness(answer, sizeof answer) && strstr(answer, "error=") && !created);
    opened = 1;
    assert(nxhost_vk_readiness(answer, sizeof answer) && strstr(answer, "driver.failure=device"));
    memory_pressure = 1;
    assert(nxhost_vk_readiness(answer, sizeof answer) && strstr(answer, "driver.transient=1"));
    absent_surface = 1;
    assert(nxhost_vk_readiness(answer, sizeof answer) && strstr(answer, "driver.failure=features"));
    assert(created == 2 && destroyed == created && finished == 4);
    puts("t_readiness: ok");
    return 0;
}
