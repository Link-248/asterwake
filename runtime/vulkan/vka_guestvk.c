// Games that draw with Vulkan themselves instead of NVN. The game gets the renderer's own instance, device and queue. Its vk*
// imports go straight to the phone's driver through a table filled at vkCreateInstance, so all of the driver's Vulkan is there; only the functions below differ:
//   · instance and device setup answers with what the shared device has; queue calls take the queue lock the present thread uses;
//   · a wrapped create and destroy must both use the device allocator. Forwarding just one can give a driver allocation to the game's free callback or vice versa.
//     Objects passed straight to the driver keep the game's callbacks on both calls.
//   · the window (VK_NN_vi_surface) and swapchain are the host's: its images are shown by the present thread like NVN window textures, in GENERAL instead of PRESENT_SRC;
//   · what the console's NVIDIA driver accepts and others do not: copies inside a render pass, ArrayStride on the struct member, a second blend source without its Index;
//   · pipelines are made on the big host stack through a pipeline cache of the host's that is kept between runs; the console driver's cache data is dropped.
// Nothing here runs, and the device is made as before, for a game that never calls vkCreateInstance.
#include "vka.h"
#include "vka_cachefile.h"
#include "gpu/nvn_hmap.h"
#include "gpu/nvn_mtl.h"
#include "gpu/nvn_present.h"
#include "gpu/nvn_sync.h"
#include "guest/hle.h"
#include <stdio.h>
#include <unistd.h>

#define GVK(name, ret, ...) static ret h_##name(__VA_ARGS__); static const PFN_##name chk_##name __attribute__((unused)) = h_##name; HLE_ENTRY(name, h_##name) static ret h_##name(__VA_ARGS__)
#define HLE_ENTRY(name, fn) PLAT_TABLE(swhle) static const hle_ent e_##name = {#name, (void *)fn};
// The same on the thread's big host stack (hle_bigstack.c): a game thread's own can be too small for a driver's compiler
#define GVKB(name, ret, ...) static ret h_##name(__VA_ARGS__) __attribute__((used)); static const PFN_##name chk_##name __attribute__((unused)) = h_##name; extern const char h_##name##_bs[]; \
    __asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(h_##name##_bs) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(h_##name##_bs) "\n" PLAT_ASM_SYM(h_##name##_bs) ":\n" \
            "    adrp x16, " PLAT_ASM_PAGE(h_##name) "\n    add x16, x16, " PLAT_ASM_PAGEOFF(h_##name) "\n    b " PLAT_ASM_SYM(dm_bigstack_enter) "\n"); \
    HLE_ENTRY(name, h_##name##_bs) static ret h_##name(__VA_ARGS__)
#define RAW(f) ((PFN_##f)raw(#f))   // the driver's own function: vk.* carries the replay's hooks
#define DRV(f) ({ static PFN_##f p_; if (!p_) p_ = RAW(f); p_; })

int vka_guest_gl;   // the game draws with OpenGL: the device also gets what Zink uses (vka_glext.h)
int vka_guest_vulkan;   // set before the device is made: it then keeps the driver's buffer bounds checks (vka_dev.c), which the console's GPU always has

// ---------- Imports ----------
enum { NSLOT = 1024 };
void *vka_gvk_slot[NSLOT] __attribute__((used, visibility("hidden")));
static const char *g_slot_name[NSLOT]; static int g_nslot;
// Two ways to each slot's function: straight, and through the thread's big host stack. A driver may compile a shader of its own inside any call, a copy or a draw too (the Pixel's Mali driver
// overran a 64 KB game stack in vkCmdCopyBufferToImage), so only calls that set state go straight. So does vkCmdWaitEvents: its last arguments are on the game's stack
static int straight(const char *n) { return !strncmp(n, "vkCmdBind", 9) || !strncmp(n, "vkCmdSet", 8) || !strncmp(n, "vkCmdPush", 9) || !strcmp(n, "vkCmdWaitEvents"); }
extern const char vka_gvk_thunks[], vka_gvk_bthunks[];
#define THUNKS(label, jump) __asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(label) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(label) "\n" PLAT_ASM_SYM(label) ":\n.set " #label "_i, 0\n.rept 1024\n" \
        "    adrp x16, " PLAT_ASM_PAGE(vka_gvk_slot) "+" #label "_i\n    ldr x16, [x16, " PLAT_ASM_PAGEOFF(vka_gvk_slot) "+" #label "_i]\n    " jump "\n.set " #label "_i, " #label "_i + 8\n.endr\n")
THUNKS(vka_gvk_thunks, "br x16");
THUNKS(vka_gvk_bthunks, "b " PLAT_ASM_SYM(dm_bigstack_enter));

static PFN_vkVoidFunction raw(const char *name) {
    return !strncmp(name, "vkGetPhysicalDevice", 19) || !strncmp(name, "vkEnumerate", 11) ? vk.vkGetInstanceProcAddr(V.inst, name) : vk.vkGetDeviceProcAddr(V.dev, name);
}
static void *own(const char *name) {   // this file's function
    static const hle_ent *sec; static unsigned long sz; if (!sec) sec = plat_table("swhle", &sz);
    for (unsigned long i = 0; i < sz / sizeof *sec; i++) if (sec[i].name[0] == 'v' && !strcmp(sec[i].name, name)) return sec[i].fn;
    return NULL;
}
// An extension function that is now core also has its core name
static const char *core_name(const char *name, char o[96]) {
    size_t n = strlen(name); if (n >= 96) return name;
    memcpy(o, name, n + 1); if (n > 3 && (!strcmp(name + n - 3, "KHR") || !strcmp(name + n - 3, "EXT"))) o[n - 3] = 0;
    return o;
}
static void *driver(const char *name) { char c[96]; void *f = (void *)raw(name); return f ? f : (void *)raw(core_name(name, c)); }
static uint64_t absent(void) { VRED_ONCE("a game called a Vulkan function this phone's driver does not have, or one before vkCreateInstance"); return 0; }
static void *guest_fn(const char *name, int must) {   // must: an address even when the driver has no such function
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; char c[96];
    if (!name || strncmp(name, "vk", 2) || name[2] < 'A' || name[2] > 'Z') return NULL;
    void *f = own(name); if (!f) f = own(core_name(name, c)); if (f) return f;
    pthread_mutex_lock(&mu); int i = 0; while (i < g_nslot && strcmp(g_slot_name[i], name)) i++;
    if (i == g_nslot && i < NSLOT && (g_slot_name[i] = strdup(name))) { vka_gvk_slot[i] = V.dev ? driver(name) : NULL; if (!vka_gvk_slot[i]) vka_gvk_slot[i] = (void *)absent; g_nslot++; }
    int ok = i < g_nslot && (must || vka_gvk_slot[i] != (void *)absent); pthread_mutex_unlock(&mu);
    return ok ? (void *)((straight(name) ? vka_gvk_thunks : vka_gvk_bthunks) + 12 * i) : NULL;
}
void *vka_guest_gl_fn(const char *name);   // vka_guestgl.c
void *vka_guest_fn(const char *name) { void *f = guest_fn(name, 1); return f ? f : vka_guest_gl_fn(name); }   // hle.c resolve_import: an import the host has no entry for
GVK(vkGetInstanceProcAddr, PFN_vkVoidFunction, VkInstance i, const char *name) { (void)i; return (PFN_vkVoidFunction)guest_fn(name, 0); }
GVK(vkGetDeviceProcAddr, PFN_vkVoidFunction, VkDevice d, const char *name) { (void)d; return (PFN_vkVoidFunction)guest_fn(name, 0); }

// Mesa's Zink, for a game that draws with OpenGL (vka_guestgl.c). It runs on host stacks and is no NVIDIA driver's client: the driver's own functions, and of this file's only setup, queue, window and barriers
void vka_guest_gl_on(void) { vka_guest_gl = 1; }
static VkResult no_label(void) { return VK_SUCCESS; }   // names for a debugger, which Zink gives whether or not there is one
static PFN_vkVoidFunction for_mesa(const char *n) {
    if (strstr(n, "DebugUtils")) return (PFN_vkVoidFunction)no_label;
    int games = strstr(n, "ShaderModule") || strstr(n, "RenderPass") || strstr(n, "ImageView") || strstr(n, "Framebuffer") || strstr(n, "Descriptor") || !strcmp(n, "vkBeginCommandBuffer") || (!strstr(n, "Barrier") && (strstr(n, "Pipeline") || !strncmp(n, "vkCmd", 5)));
    void *f = games ? NULL : own(n); return (PFN_vkVoidFunction)(f ? f : V.dev ? driver(n) : NULL);
}
PFN_vkVoidFunction vka_guest_gl_gipa(VkInstance i, const char *name); PFN_vkVoidFunction vka_guest_gl_gdpa(VkDevice d, const char *name);
PFN_vkVoidFunction vka_guest_gl_gipa(VkInstance i, const char *name) { (void)i; return !strcmp(name, "vkGetDeviceProcAddr") ? (PFN_vkVoidFunction)vka_guest_gl_gdpa : !strcmp(name, "vkGetInstanceProcAddr") ? (PFN_vkVoidFunction)vka_guest_gl_gipa : for_mesa(name); }
PFN_vkVoidFunction vka_guest_gl_gdpa(VkDevice d, const char *name) { (void)d; return !strcmp(name, "vkGetDeviceProcAddr") ? (PFN_vkVoidFunction)vka_guest_gl_gdpa : for_mesa(name); }

// ---------- Instance and device ----------
static const char *const INST_EXT[] = {"VK_KHR_surface", "VK_NN_vi_surface", "VK_KHR_get_physical_device_properties2", "VK_KHR_device_group_creation",
    "VK_KHR_external_memory_capabilities", "VK_KHR_external_semaphore_capabilities", "VK_KHR_external_fence_capabilities"};
// Core in the Vulkan 1.3 device the host makes, or its own swapchain
static const char *const CORE_EXT[] = {"VK_KHR_swapchain", "VK_KHR_descriptor_update_template", "VK_KHR_maintenance1", "VK_KHR_maintenance2", "VK_KHR_maintenance3", "VK_KHR_maintenance4",
    "VK_KHR_get_memory_requirements2", "VK_KHR_dedicated_allocation", "VK_KHR_bind_memory2", "VK_KHR_device_group", "VK_KHR_storage_buffer_storage_class", "VK_KHR_relaxed_block_layout", "VK_KHR_16bit_storage",
    "VK_KHR_8bit_storage", "VK_KHR_multiview", "VK_KHR_variable_pointers", "VK_KHR_shader_draw_parameters", "VK_KHR_sampler_ycbcr_conversion", "VK_KHR_create_renderpass2", "VK_KHR_depth_stencil_resolve",
    "VK_KHR_image_format_list", "VK_KHR_imageless_framebuffer", "VK_KHR_driver_properties", "VK_KHR_shader_float_controls", "VK_KHR_spirv_1_4", "VK_KHR_timeline_semaphore", "VK_KHR_uniform_buffer_standard_layout",
    "VK_KHR_vulkan_memory_model", "VK_KHR_separate_depth_stencil_layouts", "VK_KHR_shader_subgroup_extended_types", "VK_KHR_buffer_device_address", "VK_KHR_synchronization2", "VK_KHR_dynamic_rendering",
    "VK_KHR_copy_commands2", "VK_KHR_format_feature_flags2", "VK_KHR_shader_terminate_invocation", "VK_KHR_shader_non_semantic_info", "VK_KHR_external_memory", "VK_KHR_external_semaphore", "VK_KHR_external_fence",
    "VK_EXT_scalar_block_layout", "VK_EXT_host_query_reset", "VK_EXT_separate_stencil_usage", "VK_EXT_shader_demote_to_helper_invocation", "VK_EXT_extended_dynamic_state", "VK_EXT_subgroup_size_control",
    "VK_EXT_inline_uniform_block", "VK_EXT_pipeline_creation_feedback", "VK_EXT_pipeline_creation_cache_control", "VK_EXT_private_data"};
// Passed on when the host's device has them enabled with every feature the driver reports for them
static const char *const MORE_EXT[] = {"VK_KHR_push_descriptor", "VK_EXT_custom_border_color", "VK_EXT_conservative_rasterization", "VK_EXT_vertex_input_dynamic_state", "VK_EXT_index_type_uint8",
    "VK_KHR_index_type_uint8", "VK_EXT_vertex_attribute_divisor", "VK_KHR_vertex_attribute_divisor", "VK_EXT_shader_image_atomic_int64", "VK_EXT_memory_budget", "VK_EXT_calibrated_timestamps",
    "VK_KHR_calibrated_timestamps", "VK_KHR_compute_shader_derivatives"};
#define COUNT(a) (sizeof(a) / sizeof *(a))
const VkDeviceCreateInfo *vka_device_info(void);   // vka_dev.c
static int dev_exts(const char **o) {
    int n = 0; const VkDeviceCreateInfo *ci = vka_device_info(); if (vka_guest_gl) for (uint32_t k = 0; k < ci->enabledExtensionCount; k++) o[n++] = ci->ppEnabledExtensionNames[k];
    for (size_t i = 0; i < COUNT(CORE_EXT); i++) o[n++] = CORE_EXT[i];
    if (!vka_guest_gl) for (size_t i = 0; i < COUNT(MORE_EXT); i++) for (uint32_t k = 0; k < ci->enabledExtensionCount; k++) if (!strcmp(ci->ppEnabledExtensionNames[k], MORE_EXT[i])) o[n++] = MORE_EXT[i];
    return n;
}
static VkResult list_exts(const char *const *names, uint32_t k, uint32_t *n, VkExtensionProperties *p) {
    if (!p) { *n = k; return VK_SUCCESS; }
    uint32_t m = *n < k ? *n : k;
    for (uint32_t i = 0; i < m; i++) { memset(p + i, 0, sizeof *p); snprintf(p[i].extensionName, sizeof p[i].extensionName, "%s", names[i]); p[i].specVersion = 1; }
    *n = m; return m < k ? VK_INCOMPLETE : VK_SUCCESS;
}
static int ext_missing(const char *what, const char *const *asked, uint32_t na, const char *const *have, int nh) {
    int bad = 0;
    for (uint32_t i = 0; i < na; i++) { int ok = 0; for (int k = 0; k < nh; k++) ok |= !strcmp(asked[i], have[k]); if (!ok) { VRED("the game's %s asks for %s, which is not there", what, asked[i]); bad = 1; } }
    return bad;
}
static uint32_t g_api = VK_API_VERSION_1_1;   // what the console's driver reports; more only for a game that asks for more
GVK(vkEnumerateInstanceVersion, VkResult, uint32_t *v) { *v = VK_API_VERSION_1_3; return VK_SUCCESS; }
GVK(vkEnumerateInstanceLayerProperties, VkResult, uint32_t *n, VkLayerProperties *p) { (void)p; *n = 0; return VK_SUCCESS; }
GVK(vkEnumerateDeviceLayerProperties, VkResult, VkPhysicalDevice pd, uint32_t *n, VkLayerProperties *p) { (void)pd; (void)p; *n = 0; return VK_SUCCESS; }
GVK(vkEnumerateInstanceExtensionProperties, VkResult, const char *layer, uint32_t *n, VkExtensionProperties *p) {
    if (layer) { *n = 0; return VK_ERROR_LAYER_NOT_PRESENT; }
    return list_exts(INST_EXT, COUNT(INST_EXT), n, p);
}
GVKB(vkCreateInstance, VkResult, const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out) {
    (void)a; if (ext_missing("instance", ci->ppEnabledExtensionNames, ci->enabledExtensionCount, INST_EXT, COUNT(INST_EXT))) return VK_ERROR_EXTENSION_NOT_PRESENT;
    vka_guest_vulkan = 1; mtl_set_origin_lower_left(0);   // Vulkan's images start at the top row; NVN's default, the bottom row, made the present turn the whole picture upside down
    if (!vka_init()) return VK_ERROR_INITIALIZATION_FAILED;
    if (V.qf) VRED("the graphics queue family is %u: the game is told 0", V.qf);
    if (ci->pApplicationInfo && ci->pApplicationInfo->apiVersion > g_api) g_api = ci->pApplicationInfo->apiVersion < VK_API_VERSION_1_3 ? ci->pApplicationInfo->apiVersion : VK_API_VERSION_1_3;
    int none = 0;
    for (int i = 0; i < g_nslot; i++) { void *f = driver(g_slot_name[i]); if (f) vka_gvk_slot[i] = f; else { none++; VLOG("guest Vulkan: %s is not in this driver", g_slot_name[i]); } }
    VLOG("guest Vulkan: the game draws with Vulkan %u.%u itself (%d functions straight to the driver, %d not there)", VK_API_VERSION_MAJOR(g_api), VK_API_VERSION_MINOR(g_api), g_nslot - none, none);
    *out = V.inst; return VK_SUCCESS;
}
GVK(vkDestroyInstance, void, VkInstance i, const VkAllocationCallbacks *a) { (void)i; (void)a; }
GVK(vkEnumeratePhysicalDevices, VkResult, VkInstance i, uint32_t *n, VkPhysicalDevice *p) { (void)i; if (p) { if (!*n) return VK_INCOMPLETE; *p = V.pd; } *n = 1; return VK_SUCCESS; }
static void props(VkPhysicalDeviceProperties *p) {   // the console's only GPU: a game's other vendors' paths never ran there
    p->apiVersion = g_api; if (vka_guest_gl) return;   // (Zink picks its workarounds by the real driver)
    p->vendorID = 0x10de; p->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU; snprintf(p->deviceName, sizeof p->deviceName, "NVIDIA Tegra X1 (nvgpu)");
}
GVK(vkGetPhysicalDeviceProperties, void, VkPhysicalDevice pd, VkPhysicalDeviceProperties *p) { DRV(vkGetPhysicalDeviceProperties)(pd, p); props(p); }
GVK(vkGetPhysicalDeviceProperties2, void, VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p) { DRV(vkGetPhysicalDeviceProperties2)(pd, p); props(&p->properties); }
// One family of 16 queues, all of them the host's one queue
static void family(VkQueueFamilyProperties *p) {
    p->queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT; p->queueCount = 16; p->minImageTransferGranularity = (VkExtent3D){1, 1, 1};
    uint32_t n = V.qf + 1; VkQueueFamilyProperties *q = calloc(n, sizeof *q); DRV(vkGetPhysicalDeviceQueueFamilyProperties)(V.pd, &n, q); p->timestampValidBits = q[V.qf].timestampValidBits; free(q);
}
// A phone's driver offers most of its RAM as GPU memory; the console shares 4 GB with everything else. An engine sizes its texture pools by this number, so on an 8 GB phone it would take what the
// game's own heap and Android need. A quarter of the RAM: 2 GB of 8, 3 GB of 12. Only the number: no allocation is refused here
static VkDeviceSize heap_limit(void) { return (VkDeviceSize)sysconf(_SC_PHYS_PAGES) * (VkDeviceSize)sysconf(_SC_PAGESIZE) / 4; }
static void heaps(VkPhysicalDeviceMemoryProperties *m) { for (uint32_t i = 0; i < m->memoryHeapCount; i++) if (m->memoryHeaps[i].size > heap_limit()) m->memoryHeaps[i].size = heap_limit(); }
GVK(vkGetPhysicalDeviceMemoryProperties, void, VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties *m) { DRV(vkGetPhysicalDeviceMemoryProperties)(pd, m); heaps(m); }
GVK(vkGetPhysicalDeviceMemoryProperties2, void, VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties2 *m) {
    DRV(vkGetPhysicalDeviceMemoryProperties2)(pd, m); heaps(&m->memoryProperties);
    for (VkBaseOutStructure *x = m->pNext; x; x = x->pNext) if (x->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT *b = (void *)x; for (uint32_t i = 0; i < m->memoryProperties.memoryHeapCount; i++) if (b->heapBudget[i] > heap_limit()) b->heapBudget[i] = heap_limit(); }
}
GVK(vkGetPhysicalDeviceQueueFamilyProperties, void, VkPhysicalDevice pd, uint32_t *n, VkQueueFamilyProperties *p) { (void)pd; if (p && *n) family(p); *n = !p || *n ? 1 : 0; }
GVK(vkGetPhysicalDeviceQueueFamilyProperties2, void, VkPhysicalDevice pd, uint32_t *n, VkQueueFamilyProperties2 *p) { (void)pd; if (p && *n) family(&p->queueFamilyProperties); *n = !p || *n ? 1 : 0; }
GVK(vkEnumerateDeviceExtensionProperties, VkResult, VkPhysicalDevice pd, const char *layer, uint32_t *n, VkExtensionProperties *p) {
    (void)pd; if (layer) { *n = 0; return VK_ERROR_LAYER_NOT_PRESENT; }
    const char *e[COUNT(CORE_EXT) + VKA_MAX_DEXT]; int k = dev_exts(e); return list_exts(e, (uint32_t)k, n, p);
}
// The console's GPU has every feature a game turns on; a phone's driver may not. The device is the host's, so the game goes on and the log says what may draw wrongly. Returns how many are missing
static int features_missing(const VkPhysicalDeviceFeatures *want, const VkPhysicalDeviceFeatures *have) {
    static const struct { const char *name; size_t at; } F[] = {
#define FEAT(f) {#f, offsetof(VkPhysicalDeviceFeatures, f)}
        FEAT(geometryShader), FEAT(tessellationShader), FEAT(fillModeNonSolid), FEAT(multiViewport), FEAT(depthBounds), FEAT(shaderClipDistance), FEAT(shaderCullDistance), FEAT(textureCompressionBC),
        FEAT(textureCompressionASTC_LDR), FEAT(dualSrcBlend), FEAT(logicOp), FEAT(multiDrawIndirect), FEAT(pipelineStatisticsQuery), FEAT(shaderInt64), FEAT(shaderFloat64), FEAT(shaderInt16), FEAT(sparseBinding),
#undef FEAT
    };
    int n = 0;
    for (size_t i = 0; i < COUNT(F); i++)
        if (*(const VkBool32 *)((const char *)want + F[i].at) && !*(const VkBool32 *)((const char *)have + F[i].at)) { n++; LOG("[RED] guest vulkan: the game turns on %s, which this driver lacks", F[i].name); }
    return n;
}
static void cache_start(void);
GVKB(vkCreateDevice, VkResult, VkPhysicalDevice pd, const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *a, VkDevice *out) {
    (void)pd; (void)a; const char *e[COUNT(CORE_EXT) + VKA_MAX_DEXT]; int k = dev_exts(e);
    if (ext_missing("device", ci->ppEnabledExtensionNames, ci->enabledExtensionCount, e, k)) return VK_ERROR_EXTENSION_NOT_PRESENT;
    const VkPhysicalDeviceFeatures *want = ci->pEnabledFeatures;
    for (const VkBaseInStructure *x = ci->pNext; x; x = x->pNext) if (x->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) want = &((const VkPhysicalDeviceFeatures2 *)x)->features;
    if (want) { VkPhysicalDeviceFeatures have; DRV(vkGetPhysicalDeviceFeatures)(V.pd, &have); features_missing(want, &have); }
    if (!vka_guest_gl) cache_start(); *out = V.dev; return VK_SUCCESS;
}
static void idle(void) { vka_queue_idle(); }   // (takes the queue lock itself)
GVK(vkDestroyDevice, void, VkDevice d, const VkAllocationCallbacks *a) { (void)d; (void)a; idle(); }
GVK(vkGetDeviceQueue, void, VkDevice d, uint32_t f, uint32_t i, VkQueue *q) { (void)d; (void)f; (void)i; *q = V.q; }
GVK(vkGetDeviceQueue2, void, VkDevice d, const VkDeviceQueueInfo2 *i, VkQueue *q) { (void)d; (void)i; *q = V.q; }
GVK(vkCreateCommandPool, VkResult, VkDevice d, const VkCommandPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkCommandPool *out) {
    (void)a; VkCommandPoolCreateInfo c = *ci; c.queueFamilyIndex = V.qf; return DRV(vkCreateCommandPool)(d, &c, NULL, out);
}
GVKB(vkDestroyCommandPool, void, VkDevice d, VkCommandPool pool, const VkAllocationCallbacks *a) { (void)a; DRV(vkDestroyCommandPool)(d, pool, NULL); }

// ---------- The queue ----------
static VkResult sent(VkResult r) { if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("the game's submission"); return r; }
#define LOCKED(call) ({ dm_gfx_enter(); pthread_mutex_lock(&V.qmu); VkResult r_ = vka_hung() ? VK_ERROR_DEVICE_LOST : (call); pthread_mutex_unlock(&V.qmu); dm_gfx_leave(); sent(r_); })
static void ran(uint32_t n, const VkCommandBuffer *cb);
GVKB(vkQueueSubmit, VkResult, VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) { for (uint32_t i = 0; i < n; i++) ran(s[i].commandBufferCount, s[i].pCommandBuffers); return LOCKED(vk.vkQueueSubmit(q, n, s, f)); }   // (vk.: an unseen start's, vka_dev.c)
GVKB(vkQueueSubmit2, VkResult, VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f) { for (uint32_t i = 0; i < n; i++) for (uint32_t c = 0; c < s[i].commandBufferInfoCount; c++) ran(1, &s[i].pCommandBufferInfos[c].commandBuffer);
    if (vka_unseen()) { VkResult r = VK_SUCCESS; for (uint32_t i = 0; i < n && !r; i++) { VkSubmitInfo2 e = s[i]; e.commandBufferInfoCount = 0; e.pCommandBufferInfos = NULL; r = LOCKED(DRV(vkQueueSubmit2)(q, 1, &e, i + 1 == n ? f : VK_NULL_HANDLE)); } if (n) return r; }
    return LOCKED(DRV(vkQueueSubmit2)(q, n, s, f)); }
GVKB(vkQueueBindSparse, VkResult, VkQueue q, uint32_t n, const VkBindSparseInfo *s, VkFence f) { return LOCKED(DRV(vkQueueBindSparse)(q, n, s, f)); }
GVK(vkQueueWaitIdle, VkResult, VkQueue q) { (void)q; idle(); return vka_is_lost() ? VK_ERROR_DEVICE_LOST : VK_SUCCESS; }
GVK(vkDeviceWaitIdle, VkResult, VkDevice d) { (void)d; idle(); return vka_is_lost() ? VK_ERROR_DEVICE_LOST : VK_SUCCESS; }
void dm_vk_drain(void) { if (vka_guest_vulkan && vka_ok()) idle(); }   // dm_gfx_suspend (hle_nvn.c)

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static nvn_hmap g_rp = {.klen = 8}, g_cb = {.klen = 8}, g_modw = {.klen = 8}, g_modh = {.klen = 8};   // g_modh: a compute module's name in the log
#define KEY(h) (&(uint64_t){(uint64_t)(uintptr_t)(h)})
static _Atomic uint64_t g_shown, g_shown_ns; static _Thread_local uint64_t t_pass;   // frames presented, when the last one was; the frame this thread last began a render pass in, plus one (vka_guestlate.h late_on)
#include "vka_guestonce.h"
vka_img *vka_gvk_shown;   // the window image presented last (t_guest_gl)
// ---------- Window and swapchain ----------
typedef struct { VkStructureType sType; const void *pNext; VkFlags flags; void *window; } vi_surface_info;   // VkViSurfaceCreateInfoNN
typedef VkResult (VKAPI_PTR *PFN_vkCreateViSurfaceNN)(VkInstance, const vi_surface_info *, const VkAllocationCallbacks *, VkSurfaceKHR *);
static const struct { VkFormat vk; int nvn; } WFMT[] = {{VK_FORMAT_B8G8R8A8_UNORM, 0x99}, {VK_FORMAT_R8G8B8A8_UNORM, 0x25}, {VK_FORMAT_B8G8R8A8_SRGB, 0x99}, {VK_FORMAT_R8G8B8A8_SRGB, 0x25}};
enum { NIMG = 4 };
typedef struct { uint32_t n; atomic_uint next; vka_img *im[NIMG]; VkImage img[NIMG]; uint64_t ticket[NIMG]; } chain_t;
GVK(vkCreateViSurfaceNN, VkResult, VkInstance i, const vi_surface_info *ci, const VkAllocationCallbacks *a, VkSurfaceKHR *out) { (void)i; (void)a; void **s = malloc(sizeof *s); *s = ci->window; *out = (VkSurfaceKHR)s; return VK_SUCCESS; }
GVK(vkDestroySurfaceKHR, void, VkInstance i, VkSurfaceKHR s, const VkAllocationCallbacks *a) { (void)i; (void)a; free((void *)s); }
GVK(vkGetPhysicalDeviceSurfaceSupportKHR, VkResult, VkPhysicalDevice pd, uint32_t fam, VkSurfaceKHR s, VkBool32 *ok) { (void)pd; (void)s; *ok = fam == 0; return VK_SUCCESS; }
GVK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *c) {
    (void)pd; (void)s; int dock = dm_sizemode();
    *c = (VkSurfaceCapabilitiesKHR){.minImageCount = 2, .maxImageCount = NIMG, .currentExtent = {dock ? 1920 : 1280, dock ? 1080 : 720}, .minImageExtent = {1, 1}, .maxImageExtent = {3840, 2160}, .maxImageArrayLayers = 1,
        .supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR | VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR, .currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,   // (Super Mario Galaxy asserts without INHERIT)
        .supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    return VK_SUCCESS;
}
GVK(vkGetPhysicalDeviceSurfaceCapabilities2KHR, VkResult, VkPhysicalDevice pd, const VkPhysicalDeviceSurfaceInfo2KHR *i, VkSurfaceCapabilities2KHR *c) { return h_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, i->surface, &c->surfaceCapabilities); }
GVK(vkGetPhysicalDeviceSurfaceFormatsKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkSurfaceFormatKHR *f) {
    (void)pd; (void)s; uint32_t k = COUNT(WFMT); if (!f) { *n = k; return VK_SUCCESS; }
    if (*n < k) k = *n;
    for (uint32_t i = 0; i < k; i++) f[i] = (VkSurfaceFormatKHR){WFMT[i].vk, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    *n = k; return k < COUNT(WFMT) ? VK_INCOMPLETE : VK_SUCCESS;
}
GVK(vkGetPhysicalDeviceSurfacePresentModesKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkPresentModeKHR *m) {
    // The acquire paces the game whichever it picks, and the host's own swapchain stays FIFO. SDL_SetGPUSwapchainParameters fails for a mode that is not listed
    static const VkPresentModeKHR modes[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR};
    (void)pd; (void)s; uint32_t k = COUNT(modes); if (!m) { *n = k; return VK_SUCCESS; }
    if (*n < k) k = *n;
    memcpy(m, modes, k * sizeof *m); *n = k; return k < COUNT(modes) ? VK_INCOMPLETE : VK_SUCCESS;
}
// A window image as the present knows it: 8-bit UNORM, with sRGB views where the game's format is sRGB
static vka_img *window_image(const VkSwapchainCreateInfoKHR *ci, int nvn, VkFormat fmt) {
    static _Atomic uint64_t serial = 0xF7000000ull;
    vka_img *im = calloc(1, sizeof *im); if (!im) return NULL;
    im->serial = atomic_fetch_add(&serial, 1); im->refs = im->inited = 1; im->f = (vka_fmt){fmt, fmt, 0, 0, 4, 1, 1};
    im->d.target = NVN_TEXTURE_TARGET_2D; im->d.format = nvn; im->w = im->d.width = ci->imageExtent.width; im->h = im->d.height = ci->imageExtent.height;
    im->depth = im->layers = im->levels = im->samples = 1; im->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    im->usage = ci->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, .imageType = VK_IMAGE_TYPE_2D, .format = fmt, .extent = {im->w, im->h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = im->usage};
    im->cflags = ii.flags;
    VkResult r = vk.vkCreateImage(V.dev, &ii, NULL, &im->img); VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &im->m.dm);
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->m.dm, 0);
    if (r) { VRED("guest swapchain image %ux%u: %d", im->w, im->h, r); vka_tex_drop(im); return NULL; }
    return im;
}
GVKB(vkDestroySwapchainKHR, void, VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks *a) {
    (void)d; (void)a; chain_t *c = (chain_t *)s; if (!c) return;
    for (uint32_t i = 0; i < c->n; i++) { mtl_present_wait(c->ticket[i]); forget(&g_wr, H64(c->img[i])); if (vka_gvk_shown == c->im[i]) vka_gvk_shown = NULL; vka_tex_drop(c->im[i]); }   // (a present still reading one holds it)
    free(c);
}
GVKB(vkCreateSwapchainKHR, VkResult, VkDevice d, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *a, VkSwapchainKHR *out) {
    size_t f = 0; while (f < COUNT(WFMT) && WFMT[f].vk != ci->imageFormat) f++;
    if (f == COUNT(WFMT)) { VRED("guest swapchain format %d is not one of the surface's", ci->imageFormat); return VK_ERROR_FORMAT_NOT_SUPPORTED; }
    chain_t *c = calloc(1, sizeof *c); if (!c) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t n = ci->minImageCount < 2 ? 2 : ci->minImageCount > NIMG ? NIMG : ci->minImageCount;
    for (; c->n < n; c->n++) {
        if (!(c->im[c->n] = window_image(ci, WFMT[f].nvn, WFMT[f].vk == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : WFMT[f].vk == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : WFMT[f].vk))) {
            h_vkDestroySwapchainKHR(d, (VkSwapchainKHR)c, a); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
        c->img[c->n] = c->im[c->n]->img; window_picture(c->img[c->n]);
    }
    VLOG("guest swapchain %ux%u format %d, %u images", ci->imageExtent.width, ci->imageExtent.height, ci->imageFormat, n);
    *out = (VkSwapchainKHR)c; return VK_SUCCESS;
}
GVK(vkGetSwapchainImagesKHR, VkResult, VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *out) {
    (void)d; chain_t *c = (chain_t *)s; if (!out) { *n = c->n; return VK_SUCCESS; }
    uint32_t k = *n < c->n ? *n : c->n; memcpy(out, c->img, k * sizeof *out); *n = k; return k < c->n ? VK_INCOMPLETE : VK_SUCCESS;
}
static uint64_t now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
_Atomic int vka_gvk_interval = 1;   // frames per swap (eglSwapInterval)
GVKB(vkAcquireNextImageKHR, VkResult, VkDevice d, VkSwapchainKHR s, uint64_t timeout, VkSemaphore sem, VkFence f, uint32_t *idx) {
    (void)d; (void)timeout; chain_t *c = (chain_t *)s; uint32_t i = atomic_fetch_add(&c->next, 1) % c->n;
    // Paced by the panel's vsyncs, or without them by a clock of its own, one frame period after the acquire before (as hle_nvn.c does)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t next; uint64_t period = 1000000000ull * (uint64_t)atomic_load(&vka_gvk_interval) / (uint64_t)mtl_fps_target(), t = now(), at;
    pthread_mutex_lock(&mu); at = next > t && next - t <= period ? next : t; next = at + period; pthread_mutex_unlock(&mu);
    if (!mtl_link_wait_tick((int)((period * 60 + 500000000ull) / 1000000000ull), 2 * period) && at > t) { struct timespec ts = {0, (long)(at - t)}; nanosleep(&ts, NULL); }   // the panel's vsync (vka_tick.c), else that clock
    mtl_present_wait(c->ticket[i]);   // its last present is on the queue: what the game submits next comes after that copy
    *idx = i; VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .signalSemaphoreCount = sem != VK_NULL_HANDLE, .pSignalSemaphores = &sem};
    return sem || f ? LOCKED(DRV(vkQueueSubmit)(V.q, 1, &si, f)) : VK_SUCCESS;
}
GVKB(vkAcquireNextImage2KHR, VkResult, VkDevice d, const VkAcquireNextImageInfoKHR *i, uint32_t *idx) { return h_vkAcquireNextImageKHR(d, i->swapchain, i->timeout, i->semaphore, i->fence, idx); }
void vka_present_image(uint64_t tk, vka_img *im, double period_s, const int crop[4]);   // vka_present.c
void dm_host_helper_qos(plat_qos_t q);   // hle_thread.c
GVKB(vkQueuePresentKHR, VkResult, VkQueue q, const VkPresentInfoKHR *pi) {
    atomic_store(&g_shown_ns, now()); atomic_fetch_add(&g_shown, 1);
    (void)q; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static const uint64_t zero[8]; int crop[4]; dm_vi_layer_crop(crop);
    static const VkPipelineStageFlags all[8] = {[0 ... 7] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    dm_gfx_enter(); pthread_mutex_lock(&mu);   // (the timeline's values are queued in order)
    // The game's semaphores waited for and the host's timeline signalled: the present then follows it as it follows an NVN submission
    VkResult r = VK_SUCCESS; uint32_t left = pi->waitSemaphoreCount; const VkSemaphore *w = pi->pWaitSemaphores;
    for (; left > 8 && !r; left -= 8, w += 8) r = vka_submit(VK_NULL_HANDLE, NULL, 8, w, zero, all, VK_NULL_HANDLE);
    if (!r) { uint64_t tick; r = vka_submit(VK_NULL_HANDLE, &tick, left, w, zero, all, VK_NULL_HANDLE); if (!r) vka_tick_post(tick, vka_fence_next(), NULL, 0, NULL); }
    dm_host_helper_qos(PLAT_QOS_USER_INITIATED);   // the thread that presents
    for (uint32_t i = 0; i < pi->swapchainCount; i++) {
        chain_t *c = (chain_t *)pi->pSwapchains[i]; uint32_t k = pi->pImageIndices[i];
        if (!r && k < c->n) {
            const vka_img *im = c->im[k]; int fit = crop[2] > 0 && crop[3] > 0 && crop[0] >= 0 && crop[1] >= 0 && (uint32_t)(crop[0] + crop[2]) <= im->w && (uint32_t)(crop[1] + crop[3]) <= im->h;
            vka_gvk_shown = c->im[k]; c->ticket[k] = vka_present_reserve(); vka_present_image(c->ticket[k], c->im[k], (double)atomic_load(&vka_gvk_interval) / mtl_fps_target(), fit ? crop : NULL);
        }
        if (pi->pResults) pi->pResults[i] = r;
    }
    pthread_mutex_unlock(&mu); dm_gfx_leave(); return sent(r);
}

// ---------- Layouts and render passes ----------
// A window image is an ordinary image: PRESENT_SRC, which only a real swapchain's images have, is GENERAL, where the present reads it
static VkImageLayout lay(VkImageLayout l) { return l == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ? VK_IMAGE_LAYOUT_GENERAL : l; }
#define BARRIERS(type, n, b, call) do { \
    uint32_t hit_ = 0; for (uint32_t i = 0; i < (n); i++) hit_ |= (b)[i].oldLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR || (b)[i].newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; \
    type *c_ = NULL; \
    if (hit_ && (c_ = malloc((n) * sizeof *c_))) { memcpy(c_, (b), (n) * sizeof *c_); for (uint32_t i = 0; i < (n); i++) { c_[i].oldLayout = lay(c_[i].oldLayout); c_[i].newLayout = lay(c_[i].newLayout); } (b) = c_; } \
    call; free(c_); } while (0)
GVK(vkCmdPipelineBarrier, void, VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags fl, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *im) {
    BARRIERS(VkImageMemoryBarrier, ni, im, DRV(vkCmdPipelineBarrier)(cb, src, dst, fl, nm, m, nb, b, ni, im));
}
GVK(vkCmdPipelineBarrier2, void, VkCommandBuffer cb, const VkDependencyInfo *di) {
    VkDependencyInfo d = *di; BARRIERS(VkImageMemoryBarrier2, d.imageMemoryBarrierCount, d.pImageMemoryBarriers, DRV(vkCmdPipelineBarrier2)(cb, &d));
}
// The render passes the game made, and the pass each command buffer is in. keep: the same pass storing everything; resume: it going on from there (both VK_NULL_HANDLE for several subpasses)
typedef struct { VkRenderPass keep, resume; int split, whole; } rp_t;   // split: seen split; whole: times it ended unsplit
enum { WHOLE_ENOUGH = 120 };
struct late_t; static void late_draw(VkCommandBuffer cb, struct late_t *l); static int later(int kind, uint64_t h); enum { DEAD_MODULE, DEAD_LAYOUT, DEAD_PASS };   // vka_guestlate.h
typedef struct { rp_t *rp; VkRenderPass orig; VkFramebuffer fb; VkRect2D area; VkSubpassContents how; int again, runs, inpass, redone, nset; struct late_t *comp, *draw; VkDescriptorSet set[8]; } in_t;   // again: may run more than once as recorded; runs: how often it did; redone: its pass draws what the game draws all the time; comp, draw: the pipelines bound, when still being made
#define PASS_VARIANTS(ci, att, make, rec) do { \
    if ((ci)->subpassCount != 1) break; \
    for (uint32_t i = 0; i < (ci)->attachmentCount; i++) att[i].storeOp = att[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE; \
    if (make(&(rec)->keep)) { (rec)->keep = VK_NULL_HANDLE; break; } \
    for (uint32_t i = 0; i < (ci)->attachmentCount; i++) { att[i].loadOp = att[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD; att[i].initialLayout = att[i].finalLayout; } \
    if (make(&(rec)->resume)) (rec)->resume = VK_NULL_HANDLE; } while (0)
#define CREATE_PASS(name, info, atype) \
GVKB(name, VkResult, VkDevice d, const info *ci, const VkAllocationCallbacks *a, VkRenderPass *out) { \
    (void)a; info c = *ci; atype *att = malloc((c.attachmentCount + 1) * sizeof *att); rp_t *rec = calloc(1, sizeof *rec); if (!att || !rec) { free(att); free(rec); return VK_ERROR_OUT_OF_HOST_MEMORY; } \
    for (uint32_t i = 0; i < c.attachmentCount; i++) { att[i] = ci->pAttachments[i]; att[i].initialLayout = lay(att[i].initialLayout); att[i].finalLayout = lay(att[i].finalLayout); } \
    c.pAttachments = att; VkResult r = DRV(name)(d, &c, NULL, out); \
    if (r) { free(att); free(rec); return r; } \
    PASS_VARIANTS(&c, att, MAKE_##name, rec); free(att); \
    pthread_mutex_lock(&g_mu); free(nvn_hm_put(&g_rp, KEY(*out), rec)); pthread_mutex_unlock(&g_mu); return r; }
#define MAKE_vkCreateRenderPass(o) DRV(vkCreateRenderPass)(d, &c, NULL, o)
#define MAKE_vkCreateRenderPass2(o) DRV(vkCreateRenderPass2)(d, &c, NULL, o)
CREATE_PASS(vkCreateRenderPass, VkRenderPassCreateInfo, VkAttachmentDescription)
CREATE_PASS(vkCreateRenderPass2, VkRenderPassCreateInfo2, VkAttachmentDescription2)
GVK(vkDestroyRenderPass, void, VkDevice d, VkRenderPass rp, const VkAllocationCallbacks *a) {
    (void)a; if (!rp || later(DEAD_PASS, (uint64_t)(uintptr_t)rp)) return;
    pthread_mutex_lock(&g_mu); rp_t *r = nvn_hm_del(&g_rp, KEY(rp)); pthread_mutex_unlock(&g_mu);
    if (r) { DRV(vkDestroyRenderPass)(d, r->keep, NULL); DRV(vkDestroyRenderPass)(d, r->resume, NULL); free(r); }
    DRV(vkDestroyRenderPass)(d, rp, NULL);
}
GVKB(vkCmdBeginRenderPass, void, VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents how) {
    t_pass = atomic_load(&g_shown) + 1; pthread_mutex_lock(&g_mu); rp_t *rp = nvn_hm_get(&g_rp, KEY(bi->renderPass)); in_t *in = nvn_hm_get(&g_cb, KEY(cb)); int split = rp && rp->keep && rp->resume && (rp->split || rp->whole < WHOLE_ENOUGH);
    if (!in && (in = calloc(1, sizeof *in))) nvn_hm_put(&g_cb, KEY(cb), in);   // (one small record a command buffer handle, kept: drivers reuse the handles. A pass begun with more than the core fields, such as an imageless framebuffer's views, is not split)
    int redone = pass_redone(bi->framebuffer, bi->pNext); if (in) { in->rp = bi->pNext ? NULL : rp; in->orig = bi->renderPass; in->fb = bi->framebuffer; in->area = bi->renderArea; in->how = how; in->redone = redone; in->inpass = 1; }
    pthread_mutex_unlock(&g_mu); if (in && in->draw && !redone) { late_draw(cb, in->draw); in->draw = NULL; }   // (bound before this pass)
    VkRenderPassBeginInfo b = *bi; if (split) b.renderPass = rp->keep;
    DRV(vkCmdBeginRenderPass)(cb, &b, how);
}
GVKB(vkCmdBeginRenderPass2, void, VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, const VkSubpassBeginInfo *si) { h_vkCmdBeginRenderPass(cb, bi, si->contents); }
static in_t *record(VkCommandBuffer cb) { pthread_mutex_lock(&g_mu); in_t *in = nvn_hm_get(&g_cb, KEY(cb)); pthread_mutex_unlock(&g_mu); return in; }   // (one thread records a command buffer at a time)
static in_t *inside(VkCommandBuffer cb) { pthread_mutex_lock(&g_mu); in_t *in = nvn_hm_get(&g_cb, KEY(cb)); pthread_mutex_unlock(&g_mu); return in && in->rp ? in : NULL; }
GVKB(vkCmdEndRenderPass, void, VkCommandBuffer cb) { in_t *in = record(cb); if (in) in->inpass = 0; in = inside(cb); if (in) { if (in->rp->whole < WHOLE_ENOUGH) in->rp->whole++; in->rp = NULL; } DRV(vkCmdEndRenderPass)(cb); }
GVKB(vkCmdBeginRendering, void, VkCommandBuffer cb, const VkRenderingInfo *ri) {
    t_pass = atomic_load(&g_shown) + 1; in_t *in = record(cb); int redone = 1, n = 0; pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; i < ri->colorAttachmentCount + 2; i++) {
        const VkRenderingAttachmentInfo *a = i < ri->colorAttachmentCount ? ri->pColorAttachments + i : i == ri->colorAttachmentCount ? ri->pDepthAttachment : ri->pStencilAttachment; if (!a || !a->imageView) continue;
        n++; redone &= written(view_image(a->imageView)); if (a->resolveMode && a->resolveImageView) redone &= written(view_image(a->resolveImageView)); }
    pthread_mutex_unlock(&g_mu); redone = redone && n; if (in) { in->inpass = 1; in->redone = redone; if (in->draw && !redone) { late_draw(cb, in->draw); in->draw = NULL; } }
    DRV(vkCmdBeginRendering)(cb, ri);
}
GVK(vkCmdEndRendering, void, VkCommandBuffer cb) { in_t *in = record(cb); if (in) in->inpass = 0; DRV(vkCmdEndRendering)(cb); }
GVKB(vkCmdEndRenderPass2, void, VkCommandBuffer cb, const VkSubpassEndInfo *e) { (void)e; h_vkCmdEndRenderPass(cb); }
// Most games record every frame anew without saying so (ONE_TIME_SUBMIT), a few submit old recordings again: one seen doing that is one whose recordings must be whole (vkCmdBindPipeline)
static _Atomic int g_reruns;
static void ran(uint32_t n, const VkCommandBuffer *cb) {
    if (atomic_load(&g_reruns)) return;
    pthread_mutex_lock(&g_mu); for (uint32_t i = 0; i < n; i++) { in_t *in = nvn_hm_get(&g_cb, KEY(cb[i])); if (in && in->runs++) atomic_store(&g_reruns, 1); } pthread_mutex_unlock(&g_mu);
}
GVK(vkCmdExecuteCommands, void, VkCommandBuffer cb, uint32_t n, const VkCommandBuffer *s) { ran(n, s); DRV(vkCmdExecuteCommands)(cb, n, s); }
GVK(vkBeginCommandBuffer, VkResult, VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    pthread_mutex_lock(&g_mu); in_t *in = nvn_hm_get(&g_cb, KEY(cb)); if (!in && (in = calloc(1, sizeof *in))) nvn_hm_put(&g_cb, KEY(cb), in);
    if (in) *in = (in_t){.again = bi->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT ? 2 : !(bi->flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)};
    if (in && bi->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT && bi->pInheritanceInfo) { in->inpass = 1; in->redone = pass_redone(bi->pInheritanceInfo->framebuffer, NULL); }   // (a secondary one, whose pass may not be known)
    pthread_mutex_unlock(&g_mu); return DRV(vkBeginCommandBuffer)(cb, bi);
}
static void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    DRV(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}
// A command Vulkan allows only outside a render pass, inside one: the pass is ended before it and goes on after it. Nothing the pass drops at its end may be lost there (its depth, which a
// tile-based GPU then really has not got), so a pass stores everything until it ended WHOLE_ENOUGH times unsplit, and always once it was split. Only a pass first split after that loses it, once
static in_t *leave(VkCommandBuffer cb, const char *what) {
    in_t *in = inside(cb); if (!in) return NULL;
    if (!in->rp->resume) { VRED_ONCE("%s inside a render pass of several subpasses: given to the driver as it is", what); return NULL; }
    if (!in->rp->split) { if (in->rp->whole >= WHOLE_ENOUGH) VRED_ONCE("%s: a render pass is split for the first time after %d uses, what it does not store is lost this once", what, WHOLE_ENOUGH); in->rp->split = 1; VLOGQ(vk, "%s inside a render pass: the pass is split there", what); }
    DRV(vkCmdEndRenderPass)(cb); full_barrier(cb); return in;
}
static void back(VkCommandBuffer cb, const in_t *in) {
    if (!in) return;
    full_barrier(cb); VkRenderPassBeginInfo b = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = in->rp->resume, .framebuffer = in->fb, .renderArea = in->area}; DRV(vkCmdBeginRenderPass)(cb, &b, in->how);
}
#define PLAIN(...) __VA_ARGS__
#define OUTSIDE(name, params, args) GVKB(name, void, PLAIN params) { in_t *in = leave(cb, #name); DRV(name) args; back(cb, in); }
OUTSIDE(vkCmdCopyImage, (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r), (cb, s, sl, d, dl, n, r))
OUTSIDE(vkCmdBlitImage, (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f), (cb, s, sl, d, dl, n, r, f))
OUTSIDE(vkCmdResolveImage, (VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *r), (cb, s, sl, d, dl, n, r))
OUTSIDE(vkCmdCopyBuffer, (VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r), (cb, s, d, n, r))
OUTSIDE(vkCmdCopyBufferToImage, (VkCommandBuffer cb, VkBuffer s, VkImage d, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r), (cb, s, d, l, n, r))
OUTSIDE(vkCmdCopyImageToBuffer, (VkCommandBuffer cb, VkImage s, VkImageLayout l, VkBuffer d, uint32_t n, const VkBufferImageCopy *r), (cb, s, l, d, n, r))
OUTSIDE(vkCmdUpdateBuffer, (VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize n, const void *p), (cb, b, o, n, p))
OUTSIDE(vkCmdFillBuffer, (VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t v), (cb, b, o, n, v))
OUTSIDE(vkCmdClearColorImage, (VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearColorValue *c, uint32_t n, const VkImageSubresourceRange *r), (cb, i, l, c, n, r))
OUTSIDE(vkCmdClearDepthStencilImage, (VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *c, uint32_t n, const VkImageSubresourceRange *r), (cb, i, l, c, n, r))
OUTSIDE(vkCmdResetQueryPool, (VkCommandBuffer cb, VkQueryPool p, uint32_t f, uint32_t n), (cb, p, f, n))

// ---------- Shaders and pipelines ----------
enum { OP_ENTRY = 15, OP_TYPE_ARRAY = 28, OP_TYPE_RTARRAY = 29, OP_TYPE_STRUCT = 30, OP_VARIABLE = 59, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72, DEC_ARRAY_STRIDE = 6, DEC_LOCATION = 30, DEC_INDEX = 32, SC_OUTPUT = 3 };
#define EACH_OP(w, n, i) for (size_t i = 5; i < (n) && (w)[i] >> 16 && i + ((w)[i] >> 16) <= (n); i += (w)[i] >> 16)
#define OPC(w, i) ((w)[i] & 0xffff)
#define LEN(w, i) ((w)[i] >> 16)
// ArrayStride given to a struct's member (Super Mario Galaxy's generated shaders), where SPIR-V has no such thing, moved to the member's array type.
// A new module (free it), or NULL: nothing to do
static int member_stride(const uint32_t *w, size_t i) { return OPC(w, i) == OP_MEMBER_DECORATE && LEN(w, i) >= 5 && w[i + 3] == DEC_ARRAY_STRIDE; }
uint32_t *vka_gvk_strides(const uint32_t *w, size_t n, size_t *out) {
    uint32_t bound = n > 5 ? w[3] : 0, *st, *sd, *o; if (!bound || bound > 1u << 22) return NULL;
    size_t k = 0, p = 5; EACH_OP(w, n, i) k += member_stride(w, i);
    if (!k) return NULL;
    st = calloc(bound, sizeof *st); sd = calloc(bound, sizeof *sd); o = malloc(n * 4);   // st: an id's struct instruction, or 1 for an array type; sd: the array type has a stride
    if (!st || !sd || !o) { free(st); free(sd); free(o); return NULL; }
    EACH_OP(w, n, i) { uint32_t id = LEN(w, i) > 1 ? w[i + 1] : 0; if (id >= bound) continue;
        if (OPC(w, i) == OP_TYPE_ARRAY || OPC(w, i) == OP_TYPE_RTARRAY) st[id] = 1; else if (OPC(w, i) == OP_TYPE_STRUCT) st[id] = (uint32_t)i;
        else if (OPC(w, i) == OP_DECORATE && LEN(w, i) >= 4 && w[i + 2] == DEC_ARRAY_STRIDE) sd[id] = 1; }
    memcpy(o, w, 5 * 4);
    EACH_OP(w, n, i) {   // (the member's 5 words become the type's 4, so the module only shrinks)
        if (!member_stride(w, i)) { memcpy(o + p, w + i, LEN(w, i) * 4); p += LEN(w, i); continue; }
        uint32_t s = w[i + 1] < bound ? st[w[i + 1]] : 0, t = s >= 5 && w[i + 2] < LEN(w, s) - 2 ? w[s + 2 + w[i + 2]] : bound;
        if (t < bound && st[t] == 1 && !sd[t]) { sd[t] = 1; o[p++] = 4u << 16 | OP_DECORATE; o[p++] = t; o[p++] = DEC_ARRAY_STRIDE; o[p++] = w[i + 4]; }
    }
    free(st); free(sd); *out = p; return o;
}
// A pixel shader's output at location 1 without an Index: with a blend that reads the second source it is that source, location 0 index 1. As above
uint32_t *vka_gvk_second(const uint32_t *w, size_t n, size_t *out) {
    size_t at = 0; uint32_t id = 0; int frag = 0, indexed = 0;
    EACH_OP(w, n, i) {
        if (OPC(w, i) == OP_ENTRY && LEN(w, i) > 2 && w[i + 1] == 4) frag = 1;
        if (OPC(w, i) == OP_VARIABLE && LEN(w, i) >= 4 && w[i + 3] == SC_OUTPUT && frag)
            EACH_OP(w, n, k) if (OPC(w, k) == OP_DECORATE && LEN(w, k) >= 4 && w[k + 1] == w[i + 2]) { if (w[k + 2] == DEC_INDEX) indexed = 1; if (w[k + 2] == DEC_LOCATION && w[k + 3] == 1) { at = k; id = w[i + 2]; } }
    }
    uint32_t *o = at && !indexed ? malloc((n + 4) * 4) : NULL; if (!o) return NULL;
    size_t e = at + LEN(w, at); memcpy(o, w, e * 4); o[at + 3] = 0; o[e] = 4u << 16 | OP_DECORATE; o[e + 1] = id; o[e + 2] = DEC_INDEX; o[e + 3] = 1;
    memcpy(o + e + 4, w + e, (n - e) * 4); *out = n + 4; return o;
}
#include "vka_guestnu.h"
static VkResult module(VkDevice d, const uint32_t *w, size_t n, VkShaderModule *m) {
    VkShaderModuleCreateInfo c = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n * 4, .pCode = w}; return DRV(vkCreateShaderModule)(d, &c, NULL, m);
}
typedef struct { size_t n; uint32_t w[]; } words_t;   // the version of a pixel shader for a two-source blend, kept until the module goes
GVKB(vkCreateShaderModule, VkResult, VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *out) {
    (void)a; size_t n = ci->codeSize / 4, sn = 0; uint64_t fp = vka_fp_host(NULL); uint32_t *fix = vka_gvk_strides(ci->pCode, n, &n), *nu = vka_gvk_nonuniform(fix ? fix : ci->pCode, n, V.nonuniform, &n);
    if (nu) { free(fix); fix = nu; }
    uint32_t *two = vka_gvk_second(fix ? fix : ci->pCode, n, &sn);
    VkResult r = module(d, fix ? fix : ci->pCode, n, out); words_t *k = !r && two ? malloc(sizeof *k + sn * 4) : NULL;
    if (k) { k->n = sn; memcpy(k->w, two, sn * 4); pthread_mutex_lock(&g_mu); free(nvn_hm_put(&g_modw, KEY(*out), k)); pthread_mutex_unlock(&g_mu); }
    if (!r) { uint64_t name = nvn_hm_hash(ci->pCode, (uint32_t)ci->codeSize) | 1; pthread_mutex_lock(&g_mu); nvn_hm_put(&g_modh, KEY(*out), (void *)(uintptr_t)name); pthread_mutex_unlock(&g_mu); }
    free(fix); free(two); vka_fp_back(fp); return r;
}
GVK(vkDestroyShaderModule, void, VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    (void)a; if (!m || later(DEAD_MODULE, (uint64_t)(uintptr_t)m)) return;
    pthread_mutex_lock(&g_mu); free(nvn_hm_del(&g_modw, KEY(m))); nvn_hm_del(&g_modh, KEY(m)); pthread_mutex_unlock(&g_mu); DRV(vkDestroyShaderModule)(d, m, NULL);
}
static VkPipelineCache g_pc; static char g_pc_path[1100]; static _Atomic uint64_t g_made; static _Atomic uint64_t g_made_ns;
static void *cache_saver(void *arg) {   // written once no pipeline was made for 5 seconds
    (void)arg; pthread_setname_np(pthread_self(), "vk-gcache"); vka_fp_host("vk-gcache"); uint64_t saved = 0;
    for (;;) {
        sleep(5); uint64_t m = atomic_load(&g_made); size_t n = 0; void *p = NULL;
        if (vka_hung()) return NULL;
        if (m == saved || now() - atomic_load(&g_made_ns) < 5000000000ull) continue;
        if (!DRV(vkGetPipelineCacheData)(V.dev, g_pc, &n, NULL) && n && (p = malloc(n)) && !DRV(vkGetPipelineCacheData)(V.dev, g_pc, &n, p)) {
            vka_cache_publish(g_pc_path, p, n, 1, vka_hung); saved = m; VLOGQ(pso, "guest Vulkan: pipeline cache of %zu bytes kept after %llu pipelines", n, (unsigned long long)m); }
        free(p);
    }
}
static void cache_open(void) {
    const char *t = getenv("DM_TEMP"), *tag = vka_driver_tag(); void *p = NULL; long n = 0;
    if (t && *t) snprintf(g_pc_path, sizeof g_pc_path, "%s/guest-vulkan-%s.bin", t, tag ? tag : "system");
    FILE *f = g_pc_path[0] ? fopen(g_pc_path, "rb") : NULL;
    if (f) { fseek(f, 0, SEEK_END); n = ftell(f); rewind(f); if (n <= 0 || !(p = malloc((size_t)n)) || fread(p, 1, (size_t)n, f) != (size_t)n) n = 0; fclose(f); }
    if (n && !vka_cache_header_matches(p, (size_t)n, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, V.props.vendorID, V.props.deviceID, V.props.pipelineCacheUUID)) n = 0;
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = (size_t)n, .pInitialData = n ? p : NULL};
    VkResult r = DRV(vkCreatePipelineCache)(V.dev, &ci, NULL, &g_pc); free(p);
    if (r) { g_pc = VK_NULL_HANDLE; VRED("guest Vulkan: no pipeline cache (%d)", r); return; }
    pthread_t th; if (g_pc_path[0] && !pthread_create(&th, NULL, cache_saver, NULL)) pthread_detach(th);
}
static void cache_start(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, cache_open); }
GVK(vkCreatePipelineCache, VkResult, VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *out) {   // the console driver's data means nothing here; every pipeline uses g_pc
    (void)a; VkPipelineCacheCreateInfo c = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .flags = ci->flags}; return DRV(vkCreatePipelineCache)(d, &c, NULL, out);
}
GVKB(vkDestroyPipelineCache, void, VkDevice d, VkPipelineCache cache, const VkAllocationCallbacks *a) { (void)a; DRV(vkDestroyPipelineCache)(d, cache, NULL); }
static int src1(VkBlendFactor f) { return f >= VK_BLEND_FACTOR_SRC1_COLOR && f <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; }
static int two_source(const VkGraphicsPipelineCreateInfo *c) {
    const VkPipelineColorBlendStateCreateInfo *b = c->pColorBlendState; if (!b || !b->attachmentCount || !b->pAttachments) return 0;
    const VkPipelineColorBlendAttachmentState *t = b->pAttachments; return t->blendEnable && (src1(t->srcColorBlendFactor) || src1(t->dstColorBlendFactor) || src1(t->srcAlphaBlendFactor) || src1(t->dstAlphaBlendFactor));
}
static void made(uint32_t n) { atomic_store(&g_made_ns, now()); atomic_fetch_add(&g_made, n); }
#include "vka_guestlate.h"
static VkResult graphics(VkDevice d, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, VkPipeline *out) {
    VkResult r = VK_SUCCESS; VkGraphicsPipelineCreateInfo *c = NULL; VkShaderModule *mods = NULL; VkPipelineShaderStageCreateInfo **st = NULL;
    for (uint32_t i = 0; i < n; i++) if (two_source(ci + i)) for (uint32_t s = 0; s < ci[i].stageCount; s++) if (ci[i].pStages[s].stage == VK_SHADER_STAGE_FRAGMENT_BIT && ci[i].pStages[s].module) {
        pthread_mutex_lock(&g_mu); words_t *k = nvn_hm_get(&g_modw, KEY(ci[i].pStages[s].module)); pthread_mutex_unlock(&g_mu);   // (the game keeps the module alive during this call)
        if (!k) continue;
        if (!c) { c = malloc(n * sizeof *c); mods = calloc(n, sizeof *mods); st = calloc(n, sizeof *st); if (!c || !mods || !st) { r = VK_ERROR_OUT_OF_HOST_MEMORY; goto out; } memcpy(c, ci, n * sizeof *c); }
        if (st[i] || !(st[i] = malloc(ci[i].stageCount * sizeof **st)) || module(d, k->w, k->n, mods + i)) continue;
        memcpy(st[i], ci[i].pStages, ci[i].stageCount * sizeof **st); st[i][s].module = mods[i]; c[i].pStages = st[i];
    }
    r = DRV(vkCreateGraphicsPipelines)(d, g_pc, n, c ? c : ci, NULL, out);
    if (r < 0) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("guest Vulkan: vkCreateGraphicsPipelines %d", r); }
out:
    if (c && mods && st) for (uint32_t i = 0; i < n; i++) { if (mods[i]) DRV(vkDestroyShaderModule)(d, mods[i], NULL); free(st[i]); }
    free(c); free(mods); free(st); return r;
}
static void bury(int kind, uint64_t h) {
    if (kind == DEAD_MODULE) h_vkDestroyShaderModule(V.dev, (VkShaderModule)(uintptr_t)h, NULL); else if (kind == DEAD_PASS) h_vkDestroyRenderPass(V.dev, (VkRenderPass)(uintptr_t)h, NULL); else h_vkDestroyPipelineLayout(V.dev, (VkPipelineLayout)(uintptr_t)h, NULL);
}
// In play one at a time: from the cache, else later, else (a pipeline that cannot be late) now
#define CREATE(T, make, g, c) \
    (void)a; (void)pc; uint64_t fp = vka_fp_host(NULL); VkResult r = VK_SUCCESS; \
    if (!late_on()) r = make(n, ci, out); \
    else for (uint32_t i = 0; i < n; i++) { \
        T t = ci[i]; t.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT; out[i] = VK_NULL_HANDLE; VkResult k = V.cache_ctl ? make(1, &t, out + i) : VK_PIPELINE_COMPILE_REQUIRED; \
        if (k == VK_PIPELINE_COMPILE_REQUIRED) k = (out[i] = late_new(g, c)) ? VK_SUCCESS : make(1, ci + i, out + i); \
        if (k && !r) r = k; } \
    made(n); vka_fp_back(fp); return r;
#define MAKE_GRAPHICS(n, ci, out) graphics(d, n, ci, out)
#define MAKE_COMPUTE(n, ci, out) DRV(vkCreateComputePipelines)(d, g_pc, n, ci, NULL, out)
GVKB(vkCreateGraphicsPipelines, VkResult, VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) { CREATE(VkGraphicsPipelineCreateInfo, MAKE_GRAPHICS, ci + i, NULL) }
GVKB(vkCreateComputePipelines, VkResult, VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) { CREATE(VkComputePipelineCreateInfo, MAKE_COMPUTE, NULL, ci + i) }
static unsigned late_most(void) { return VKA_ENV("DM_VK_GUEST_LATE", 1) == 2 ? 0 : LATE_ONCE_MS; }   // for a picture drawn once
static void late_draw(VkCommandBuffer cb, late_t *l) { late_wait(l, late_most()); DRV(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, late_now(l)); }
GVKB(vkCmdBindPipeline, void, VkCommandBuffer cb, VkPipelineBindPoint at, VkPipeline p) {
    late_t *l = late_of(p); in_t *in = record(cb); int comp = at == VK_PIPELINE_BIND_POINT_COMPUTE; if (in) *(comp ? &in->comp : &in->draw) = NULL;
    if (!l) { DRV(vkCmdBindPipeline)(cb, at, p); return; }
    if (!atomic_load(&l->state)) {
        if (!in || in->again == 2 || (in->again && atomic_load(&g_reruns))) { VRED_ONCE("guest Vulkan: a command buffer kept for more than one submission waits for its pipeline"); late_wait(l, 0); }
        else *(comp ? &in->comp : &in->draw) = l;   // what it writes is known at the dispatch, or at the pass's begin
        if (!comp && in && in->inpass && !in->redone) { late_wait(l, late_most()); in->draw = NULL; }
    }
    DRV(vkCmdBindPipeline)(cb, at, late_now(l));
}
GVK(vkCmdBindDescriptorSets, void, VkCommandBuffer cb, VkPipelineBindPoint at, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *s, uint32_t nd, const uint32_t *dyn) {
    in_t *in = at == VK_PIPELINE_BIND_POINT_COMPUTE ? record(cb) : NULL;
    if (in) for (uint32_t i = 0; i < n && first + i < 8; i++) { while (in->nset <= (int)(first + i)) in->set[in->nset++] = VK_NULL_HANDLE; in->set[first + i] = s[i]; }
    DRV(vkCmdBindDescriptorSets)(cb, at, l, first, n, s, nd, dyn);
}
// Descriptors pushed into the commands are not followed: a dispatch with them counts as done once
static void pushed(VkCommandBuffer cb, uint32_t set) { in_t *in = record(cb); if (in && set < 8) { while (in->nset <= (int)set) in->set[in->nset++] = VK_NULL_HANDLE; in->set[set] = UNKNOWN_SET; } }
GVKB(vkCmdPushDescriptorSetKHR, void, VkCommandBuffer cb, VkPipelineBindPoint at, VkPipelineLayout l, uint32_t set, uint32_t n, const VkWriteDescriptorSet *w) { if (at == VK_PIPELINE_BIND_POINT_COMPUTE) pushed(cb, set); DRV(vkCmdPushDescriptorSetKHR)(cb, at, l, set, n, w); }
GVKB(vkCmdPushDescriptorSetWithTemplateKHR, void, VkCommandBuffer cb, VkDescriptorUpdateTemplate t, VkPipelineLayout l, uint32_t set, const void *p) { pushed(cb, set); DRV(vkCmdPushDescriptorSetWithTemplateKHR)(cb, t, l, set, p); }
static void dispatches(VkCommandBuffer cb) {   // before each dispatch: notes what it writes; a missing pipeline is waited for when the game does this only once
    in_t *in = record(cb); if (!in) return;
    pthread_mutex_lock(&g_mu); int redone = sets_redone(in->set, in->nset); pthread_mutex_unlock(&g_mu); late_t *l = in->comp; if (!l) return;
    if (!redone) late_wait(l, LATE_ONCE_MS);
    if (atomic_load(&l->state) == 1) { in->comp = NULL; DRV(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, l->real); }
}
#define DISPATCH(name, params, args) GVKB(name, void, PLAIN params) { dispatches(cb); in_t *in = leave(cb, #name); DRV(name) args; back(cb, in); }
DISPATCH(vkCmdDispatch, (VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z), (cb, x, y, z))
DISPATCH(vkCmdDispatchIndirect, (VkCommandBuffer cb, VkBuffer b, VkDeviceSize o), (cb, b, o))
DISPATCH(vkCmdDispatchBase, (VkCommandBuffer cb, uint32_t a, uint32_t b, uint32_t c, uint32_t x, uint32_t y, uint32_t z), (cb, a, b, c, x, y, z))
int vka_gvk_features_missing(const VkPhysicalDeviceFeatures *want, const VkPhysicalDeviceFeatures *have) { return features_missing(want, have); }   // t_guest_vulkan
