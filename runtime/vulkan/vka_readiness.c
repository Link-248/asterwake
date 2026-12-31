// The readiness check's Vulkan facts (vk_android.h nxhost_vk_readiness): what the device and the driver the game would run on report, for the launcher to compare with
// the host's own needs and the game profile's req rows (app Readiness.java; platform/android/README.md "Readiness check"). Its own instance, made and destroyed here, on the
// same driver the replay loads (DM_VK_DRIVER through vka_driver_open, else the system's libvulkan.so) and the same physical device (the first, as vka_dev.c takes).
// A temporary device checks the guest buffers' placed remap (vka_remap_probe.h) and is destroyed before the replay's own vka_init. Nothing here decides: the facts are "key=value" lines
// whose keys the profiles' readiness.tsv rows name (titles/README.md "Readiness rows"), and a key the driver does not report is simply absent (it reads as missing)
#if defined(__ANDROID__)
#include "vka.h"
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "vka_fd_alias.h"
#include "vka_remap_probe.h"

typedef struct { char *p; int n, at; } outbuf;
static void put(outbuf *o, const char *fmt, ...) {
    if (o->at >= o->n - 1) return;
    va_list ap; va_start(ap, fmt);
    int w = vsnprintf(o->p + o->at, (size_t)(o->n - o->at), fmt, ap);
    va_end(ap);
    if (w > 0) o->at = o->at + w < o->n - 1 ? o->at + w : o->n - 1;
}
// Resource pressure during a probe says nothing about this driver after memory has been freed.
static void transient_error(outbuf *o, VkResult r) {
    if (r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY) put(o, "driver.transient=1\n");
}
static void put_str(outbuf *o, const char *key, const char *s) {   // a driver string on one line: no newline or '=' trouble for the parser (it splits at the first '=')
    char c[512]; size_t i = 0;
    for (; s && s[i] && i + 1 < sizeof c; i++) c[i] = s[i] == '\n' || s[i] == '\r' ? ' ' : s[i];
    c[i] = 0; put(o, "%s=%s\n", key, c);
}
static void put_ver(outbuf *o, const char *key, uint32_t v) { put(o, "%s=%u.%u.%u\n", key, VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v)); }

// The extensions a requirement or the report may name; each one present is "ext.<name>=1"
#define AHB_EXT "VK_ANDROID_external_memory_android_hardware_buffer"
static const char *const k_exts[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
    VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME, VK_KHR_ROBUSTNESS_2_EXTENSION_NAME, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_INDEX_TYPE_UINT8_EXTENSION_NAME,
    VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_KHR_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME,
    VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME, VK_EXT_MESH_SHADER_EXTENSION_NAME, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME,
    VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME, VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME, "VK_QCOM_queue_perf_hint",
    VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME, AHB_EXT, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
};

// Formats whose sparse residency decides how large sparse texture arrays are made (vka_tex.c: a format without it gets a dense image, capped by DM_VK_SPARSE_DENSE_MB)
static const struct { const char *name; VkFormat f; } k_sparse_fmt[] = {
    {"rgba8", VK_FORMAT_R8G8B8A8_UNORM}, {"rgba16f", VK_FORMAT_R16G16B16A16_SFLOAT}, {"bc1", VK_FORMAT_BC1_RGBA_UNORM_BLOCK}, {"bc6h", VK_FORMAT_BC6H_UFLOAT_BLOCK},
    {"bc7", VK_FORMAT_BC7_UNORM_BLOCK}, {"astc4x4", VK_FORMAT_ASTC_4x4_UNORM_BLOCK}, {"astc8x8", VK_FORMAT_ASTC_8x8_UNORM_BLOCK},
};

// Guest memory through exported memory or Android's shared buffers (vka_fd_alias.h, vka_ahb_alias.c), as the replay tries it
static int alias_probe(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, VkDevice dev, uint32_t qf, PFN_vkGetDeviceProcAddr load, const VkPhysicalDeviceMemoryProperties *mp,
                       int bda, int fd_ext, int ahb_ext, outbuf *o) {
    vka_fns f = {.vkGetPhysicalDeviceExternalBufferProperties = (PFN_vkGetPhysicalDeviceExternalBufferProperties)gipa(inst, "vkGetPhysicalDeviceExternalBufferProperties"), .vkGetDeviceProcAddr = load};
#define L(fn) f.fn = (PFN_##fn)load(dev, #fn);
    L(vkCreateBuffer) L(vkDestroyBuffer) L(vkGetBufferMemoryRequirements) L(vkBindBufferMemory) L(vkAllocateMemory) L(vkFreeMemory) L(vkMapMemory) L(vkUnmapMemory) L(vkGetMemoryFdKHR)
    L(vkGetDeviceQueue) L(vkCreateCommandPool) L(vkDestroyCommandPool) L(vkAllocateCommandBuffers) L(vkResetCommandBuffer) L(vkBeginCommandBuffer) L(vkEndCommandBuffer)
    L(vkCmdFillBuffer) L(vkCmdCopyBuffer) L(vkCmdPipelineBarrier) L(vkQueueSubmit) L(vkQueueWaitIdle)
#undef L
    char why[512]; int ok = vka_alias_probe(&f, pd, dev, qf, mp, bda, fd_ext, ahb_ext, why, sizeof why);
    vka_ahb_off();   // the replay's own device probes again
    put(o, "memory.fdAlias=%d\nmemory.fdAliasProbe=%s\n", !!ok, why);
    return ok;
}
// A device of its own on the replay queue family tries the guest buffers' placed remap (vka_remap_probe.h), for a driver that advertises placed maps (which can still refuse
// them: PanVK) and for one that has them without advertising them (vka_dev.c vka_placed_probe: Qualcomm 512.863 on the Adreno 740), then the exported-alias fallback.
// memory.placedUsable / memory.placedProbe say what it found
static int placed_memory_probe(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, uint32_t qf, int map2_ext, int fd_ext, int ahb_ext, int advertised, outbuf *o, int *fd_alias) {
    const char *e = getenv("DM_VK_PLACED_PROBE"); int try_placed = !e || strcmp(e, "0");
#define I(f) PFN_##f f = (PFN_##f)gipa(inst, #f);
    I(vkCreateDevice) I(vkGetDeviceProcAddr) I(vkGetPhysicalDeviceMemoryProperties)
    I(vkGetPhysicalDeviceFeatures2)
#undef I
    if (!vkCreateDevice || !vkGetDeviceProcAddr || !vkGetPhysicalDeviceMemoryProperties) { put(o, "memory.placedUsable=0\nmemory.placedProbe=missing device entry points\n"); return 0; }
    if (qf == UINT32_MAX) { put(o, "memory.placedUsable=0\nmemory.placedProbe=no graphics and compute queue\n"); return 0; }
    float prio = 1; VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1, .pQueuePriorities = &prio};
    const char *exts[6]; uint32_t next = 0;   // placed maps enabled when advertised
    if (map2_ext) exts[next++] = VK_KHR_MAP_MEMORY_2_EXTENSION_NAME;
    if (fd_ext) exts[next++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
    if (fd_ext & VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) exts[next++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    if (ahb_ext) exts[next++] = AHB_EXT, exts[next++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
    if (advertised) exts[next++] = VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME;
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    VkPhysicalDeviceBufferDeviceAddressFeatures bda = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    bda.pNext = advertised ? &placed : NULL;   // the advertised placed-map features, queried and enabled
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &bda};
    if (vkGetPhysicalDeviceFeatures2) vkGetPhysicalDeviceFeatures2(pd, &features);
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &bda, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q,
                             .enabledExtensionCount = next, .ppEnabledExtensionNames = exts};
    VkDevice dev; VkResult result = vkCreateDevice(pd, &dci, NULL, &dev);
    if (result) { transient_error(o, result); put(o, "memory.placedUsable=0\nmemory.placedProbe=device creation failed\n"); return 0; }   // an untested advertised feature is not passed
#define D(f) PFN_##f f = (PFN_##f)vkGetDeviceProcAddr(dev, #f);
    D(vkDestroyDevice)   // (the probe's allocation functions are loaded below)
#undef D
    PFN_vkMapMemory2KHR map2 = (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(dev, "vkMapMemory2KHR");
    if (!map2) map2 = (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(dev, "vkMapMemory2");
    PFN_vkUnmapMemory2KHR unmap2 = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(dev, "vkUnmapMemory2KHR");
    if (!unmap2) unmap2 = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(dev, "vkUnmapMemory2");
    int ok = 0;
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type;   // chosen with the guest memory's preferences below
    put(o, "placed.probe.map2Available=%d\n", map2 && unmap2 ? 1 : 0);
    // The same guest buffer usage, memory type and remap / readback as the replay's start (vka_dev.c)
    vka_fns probe = {.vkMapMemory2KHR = map2, .vkUnmapMemory2KHR = unmap2};
#define PROBE_LOAD(fn) probe.fn = (PFN_##fn)vkGetDeviceProcAddr(dev, #fn);
    PROBE_LOAD(vkCreateBuffer) PROBE_LOAD(vkDestroyBuffer) PROBE_LOAD(vkGetBufferMemoryRequirements) PROBE_LOAD(vkBindBufferMemory)
    PROBE_LOAD(vkAllocateMemory) PROBE_LOAD(vkFreeMemory) PROBE_LOAD(vkMapMemory) PROBE_LOAD(vkUnmapMemory)
#undef PROBE_LOAD
    // Match vka_dev.c's cached/device-local preference instead of taking the first host-visible type.
    const VkMemoryPropertyFlags want[] = {hv | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, hv};
    type = ~0u;
    for (size_t w = 0; w < sizeof want / sizeof *want && type == ~0u; w++)
        for (uint32_t i = 0; i < mp.memoryTypeCount && type == ~0u; i++) if ((mp.memoryTypes[i].propertyFlags & want[w]) == want[w]) type = i;
    VkPhysicalDeviceMapMemoryPlacedPropertiesEXT pp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT};
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
    if (advertised && props) { VkPhysicalDeviceProperties2 p = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pp}; props(pd, &p); }
    char why[160] = "placed probe disabled";
    if ((advertised || try_placed) && (!advertised || placed.memoryMapPlaced))
        ok = vka_guest_remap_probe(&probe, dev, type, bda.bufferDeviceAddress, pp.minPlacedMemoryMapAlignment, why, sizeof why);
    put(o, "memory.placedUsable=%d\nmemory.placedProbe=%s\n", ok, why);
    if (!ok && vka_fd_enabled()) *fd_alias = alias_probe(gipa, inst, pd, dev, qf, vkGetDeviceProcAddr, &mp, bda.bufferDeviceAddress, fd_ext, ahb_ext, o);
    if (vkDestroyDevice) vkDestroyDevice(dev, NULL);
    return ok;
}

typedef struct { int mesh, gpl, placed, placed_hidden, qsparse; } capabilities;

#define I(f) PFN_##f f = (PFN_##f)gipa(inst, #f);
static int probe_memory(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, outbuf *out, capabilities *ext) {
    I(vkGetPhysicalDeviceQueueFamilyProperties) I(vkEnumerateDeviceExtensionProperties)
    if (!vkGetPhysicalDeviceQueueFamilyProperties || !vkEnumerateDeviceExtensionProperties) return 0;
    // Extensions
    uint32_t nde = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &nde, NULL);
    VkExtensionProperties *de = calloc(nde ? nde : 1, sizeof *de);
    if (!de) return 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &nde, de);
    int map2_ext = 0, fd_ext = 0, ahb_ext = 0;
    for (size_t k = 0; k < sizeof k_exts / sizeof *k_exts; k++)
        for (uint32_t i = 0; i < nde; i++) if (!strcmp(de[i].extensionName, k_exts[k])) {
            put(out, "ext.%s=1\n", k_exts[k]);
            if (!strcmp(k_exts[k], VK_EXT_MESH_SHADER_EXTENSION_NAME)) ext->mesh = 1;
            if (!strcmp(k_exts[k], VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME)) ext->gpl = 1;
            if (!strcmp(k_exts[k], VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME)) ext->placed = 1;
            if (!strcmp(k_exts[k], VK_KHR_MAP_MEMORY_2_EXTENSION_NAME)) map2_ext = 1;
            if (!strcmp(k_exts[k], VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME)) fd_ext |= VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
            if (!strcmp(k_exts[k], VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME)) fd_ext |= VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
            if (!strcmp(k_exts[k], AHB_EXT)) ahb_ext++;
            if (!strcmp(k_exts[k], VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)) ahb_ext++;   // both, or the pair is not used
            break;
        }
    ext->placed &= map2_ext;   // the replay only enables the pair together
    put(out, "ext.count=%u\n", nde);
    free(de);
    // Queues: the replay's one queue is the first family with graphics and compute (vka_dev.c); sparse binds go to the same queue
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    VkQueueFamilyProperties *qp = calloc(nq ? nq : 1, sizeof *qp);
    if (!qp) return 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    uint32_t qf = vka_graphics_queue(qp, nq);
    ext->qsparse = qf < nq && (qp[qf].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT);
    put(out, "queue.graphicsCompute=%d\nqueue.sparseBinding=%d\n", qf != UINT32_MAX, ext->qsparse);
    free(qp);
    // Placed maps the driver has but does not advertise count as present (the replay uses them the same way: vka_dev.c)
    if (!(fd_ext & VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT)) fd_ext = 0;
    int fd_alias = 0, placed_ok = placed_memory_probe(gipa, inst, pd, qf, map2_ext, fd_ext, ahb_ext == 2, ext->placed, out, &fd_alias);   // advertised drivers too
    ext->placed_hidden = !ext->placed && placed_ok;
    if (ext->placed_hidden) put(out, "ext.%s=1\next.%s=1\nplaced.unadvertised=1\n", VK_KHR_MAP_MEMORY_2_EXTENSION_NAME, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME);
    return 1;
}

static void driver_limits(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, VkPhysicalDeviceProperties p, outbuf *out, capabilities ext) {
    I(vkGetPhysicalDeviceProperties2)
    const int mesh = ext.mesh, gpl = ext.gpl;
    const int v12 = p.apiVersion >= VK_API_VERSION_1_2, v13 = p.apiVersion >= VK_API_VERSION_1_3;
    // Driver identity (1.2 core) and the 1.1 / 1.3 properties the requirements may name
    if (v12 && vkGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceVulkan13Properties p13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceVulkan11Properties p11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, .pNext = v13 ? &p13 : NULL};
        VkPhysicalDeviceMeshShaderPropertiesEXT pms = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT, .pNext = &p11};
        VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT pgpl = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT, .pNext = mesh ? (void *)&pms : (void *)&p11};
        VkPhysicalDeviceDriverProperties pdr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, .pNext = gpl ? (void *)&pgpl : pgpl.pNext};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pdr};
        vkGetPhysicalDeviceProperties2(pd, &p2);
        put(out, "driver.id=%d\n", (int)pdr.driverID);
        put(out, "feature.graphicsPipelineLibraryFastLinking=%d\n", gpl && pgpl.graphicsPipelineLibraryFastLinking);
        // This token reports the query path on this physical device, independent of the current wait mode.
        if (pdr.driverID == VK_DRIVER_ID_MESA_TURNIP && strstr(pdr.driverInfo, "[tu-oq-wfi]"))
            put(out, "feature.tu_query_wait_skip=1\n");
        put_str(out, "driver.name", pdr.driverName); put_str(out, "driver.info", pdr.driverInfo);
        put(out, "driver.conformance=%u.%u.%u.%u\n", pdr.conformanceVersion.major, pdr.conformanceVersion.minor, pdr.conformanceVersion.subminor, pdr.conformanceVersion.patch);
        put(out, "limit.subgroupSize=%u\nlimit.subgroupStages=%#x\n", p11.subgroupSize, p11.subgroupSupportedStages);
        if (v13) put(out, "limit.minSubgroupSize=%u\nlimit.maxSubgroupSize=%u\n", p13.minSubgroupSize, p13.maxSubgroupSize);
        if (mesh) put(out, "limit.maxMeshSharedMemorySize=%u\nlimit.maxTaskSharedMemorySize=%u\n", pms.maxMeshSharedMemorySize, pms.maxTaskSharedMemorySize);
    }
    const VkPhysicalDeviceLimits *L = &p.limits;
    put(out, "limit.maxComputeSharedMemorySize=%u\nlimit.maxImageDimension2D=%u\nlimit.maxImageArrayLayers=%u\nlimit.maxStorageBufferRange=%u\n"
            "limit.maxPerStageDescriptorSampledImages=%u\nlimit.maxPerStageDescriptorStorageImages=%u\nlimit.maxBoundDescriptorSets=%u\nlimit.maxMemoryAllocationCount=%u\n"
            "limit.sparseAddressSpaceMiB=%llu\n",
        L->maxComputeSharedMemorySize, L->maxImageDimension2D, L->maxImageArrayLayers, L->maxStorageBufferRange, L->maxPerStageDescriptorSampledImages,
        L->maxPerStageDescriptorStorageImages, L->maxBoundDescriptorSets, L->maxMemoryAllocationCount, (unsigned long long)(L->sparseAddressSpaceSize >> 20));
}

static VkPhysicalDeviceFeatures features(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, uint32_t api, outbuf *out, capabilities ext) {
    I(vkGetPhysicalDeviceFeatures2)
    const int mesh = ext.mesh, gpl = ext.gpl, placed = ext.placed, placed_hidden = ext.placed_hidden;
    const int v12 = api >= VK_API_VERSION_1_2, v13 = api >= VK_API_VERSION_1_3;
    // Features: core 1.0 by name, then the 1.2 / 1.3 ones the replay requires or uses, and the extensions' own
    VkPhysicalDeviceMeshShaderFeaturesEXT fms = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT fmp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT fgpl = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    void *chain = NULL;   // only the structures this device's version and extensions define
#define LINK(on, st) if (on) { (st).pNext = chain; chain = &(st); }
    LINK(mesh, fms) LINK(gpl, fgpl) LINK(placed, fmp) LINK(v13, f13) LINK(v12, f12) LINK(v12, f11)
#undef LINK
    f2.pNext = chain;
    if (vkGetPhysicalDeviceFeatures2) vkGetPhysicalDeviceFeatures2(pd, &f2);
    const VkPhysicalDeviceFeatures *F = &f2.features;
#define B(name, v) put(out, "feature." name "=%d\n", (v) ? 1 : 0);
    B("geometryShader", F->geometryShader) B("tessellationShader", F->tessellationShader) B("textureCompressionBC", F->textureCompressionBC)
    B("textureCompressionASTC_LDR", F->textureCompressionASTC_LDR) B("textureCompressionETC2", F->textureCompressionETC2) B("shaderInt64", F->shaderInt64)
    B("shaderInt16", F->shaderInt16) B("shaderFloat64", F->shaderFloat64) B("shaderStorageImageReadWithoutFormat", F->shaderStorageImageReadWithoutFormat)
    B("shaderStorageImageWriteWithoutFormat", F->shaderStorageImageWriteWithoutFormat) B("shaderStorageImageExtendedFormats", F->shaderStorageImageExtendedFormats)
    B("shaderImageGatherExtended", F->shaderImageGatherExtended) B("dualSrcBlend", F->dualSrcBlend) B("logicOp", F->logicOp) B("depthClamp", F->depthClamp)
    B("fillModeNonSolid", F->fillModeNonSolid) B("multiViewport", F->multiViewport) B("imageCubeArray", F->imageCubeArray) B("independentBlend", F->independentBlend)
    B("sparseBinding", F->sparseBinding) B("sparseResidencyBuffer", F->sparseResidencyBuffer) B("sparseResidencyImage2D", F->sparseResidencyImage2D)
    B("sparseResidencyImage3D", F->sparseResidencyImage3D) B("sparseResidencyAliased", F->sparseResidencyAliased)
    if (v12) {
        B("shaderDrawParameters", f11.shaderDrawParameters) B("storageBuffer16BitAccess", f11.storageBuffer16BitAccess)
        B("timelineSemaphore", f12.timelineSemaphore) B("bufferDeviceAddress", f12.bufferDeviceAddress) B("runtimeDescriptorArray", f12.runtimeDescriptorArray)
        B("descriptorBindingPartiallyBound", f12.descriptorBindingPartiallyBound) B("descriptorBindingSampledImageUpdateAfterBind", f12.descriptorBindingSampledImageUpdateAfterBind)
        B("shaderFloat16", f12.shaderFloat16) B("storageBuffer8BitAccess", f12.storageBuffer8BitAccess) B("scalarBlockLayout", f12.scalarBlockLayout)
        B("drawIndirectCount", f12.drawIndirectCount)
    }
    if (v13) { B("dynamicRendering", f13.dynamicRendering) B("synchronization2", f13.synchronization2) B("subgroupSizeControl", f13.subgroupSizeControl)
               B("pipelineCreationCacheControl", f13.pipelineCreationCacheControl) }
    B("graphicsPipelineLibrary", fgpl.graphicsPipelineLibrary)
    if (placed) B("memoryMapPlaced", fmp.memoryMapPlaced)
    if (placed_hidden) B("memoryMapPlaced", 1)
    if (mesh) { B("meshShader", fms.meshShader) B("taskShader", fms.taskShader) }
#undef B
    return f2.features;
}

static void formats(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd, VkPhysicalDeviceProperties p, outbuf *out, const VkPhysicalDeviceFeatures *F, int qsparse) {
    I(vkGetPhysicalDeviceMemoryProperties)
    I(vkGetPhysicalDeviceImageFormatProperties) I(vkGetPhysicalDeviceSparseImageFormatProperties) I(vkGetPhysicalDeviceFormatProperties)
    // Sparse residency images as the replay takes them (vka_dev.c V.sparse_res): binding, 2D residency, the standard block shape, strict non-resident reads, on the queue
    const VkPhysicalDeviceSparseProperties *sp = &p.sparseProperties;
    put(out, "sparse.standard2DBlockShape=%d\nsparse.nonResidentStrict=%d\n", sp->residencyStandard2DBlockShape ? 1 : 0, sp->residencyNonResidentStrict ? 1 : 0);
    int sres = F->sparseBinding && F->sparseResidencyImage2D && sp->residencyStandard2DBlockShape && sp->residencyNonResidentStrict && qsparse;
    put(out, "sparse.residencyImages=%d\n", sres ? 1 : 0);
    // Per format: can a sparse residency 2D array image be made (sampled, uploaded to), as vka_tex.c asks before it makes one
    for (size_t k = 0; k < sizeof k_sparse_fmt / sizeof *k_sparse_fmt; k++) {
        VkFormat f = k_sparse_fmt[k].f; VkFormatProperties fp = {0};
        if (vkGetPhysicalDeviceFormatProperties) vkGetPhysicalDeviceFormatProperties(pd, f, &fp);
        put(out, "format.%s=%d\n", k_sparse_fmt[k].name, (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) ? 1 : 0);
        uint32_t ns = 0;
        if (sres && vkGetPhysicalDeviceImageFormatProperties && vkGetPhysicalDeviceSparseImageFormatProperties) {
            VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT; VkImageFormatProperties ip;
            if (!vkGetPhysicalDeviceImageFormatProperties(pd, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, u, VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT, &ip))
                vkGetPhysicalDeviceSparseImageFormatProperties(pd, f, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, u, VK_IMAGE_TILING_OPTIMAL, &ns, NULL);
        }
        put(out, "sparse.format.%s=%d\n", k_sparse_fmt[k].name, ns ? 1 : 0);
    }
    // Memory: the device-local heaps (on a phone, the system's RAM the GPU shares)
    if (!vkGetPhysicalDeviceMemoryProperties) return;
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint64_t local = 0; for (uint32_t i = 0; i < mp.memoryHeapCount; i++) if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) local += mp.memoryHeaps[i].size;
    put(out, "memory.deviceLocalMiB=%llu\n", (unsigned long long)(local >> 20));
}
#undef I

static int readiness(char *buf, int n) {
    if (!buf || n < 64) return -1;
    outbuf o = {buf, n, 0}; buf[0] = 0;
    void *lib = vka_driver_open();   // the custom driver when DM_VK_DRIVER names one (the replay reuses the accepted loader)
    const char *request = getenv("DM_VK_DRIVER");
    if (!lib && request && *request && strcmp(request, "system")) { put(&o, "error=custom driver did not load\n"); return 1; }
    if (!lib) lib = dlopen(VKA_SYSTEM_LOADER, RTLD_NOW | RTLD_LOCAL);
    PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : NULL;
    if (!gipa) { put(&o, "error=no Vulkan library (" VKA_SYSTEM_LOADER ")\n"); return 1; }
    put_str(&o, "driver.custom", vka_driver_tag() ? vka_driver_tag() : "");
#define G(f) PFN_##f f = (PFN_##f)gipa(NULL, #f);
    G(vkCreateInstance) G(vkEnumerateInstanceVersion)
#undef G
    uint32_t api = VK_API_VERSION_1_0; if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&api);
    put_ver(&o, "vk.instance", api);
    if (!vkCreateInstance) { put(&o, "error=no vkCreateInstance\n"); return 1; }
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "nxnative readiness", .pEngineName = "nxnative",
                            .apiVersion = api >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : api >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
#ifndef NX_LINUX
    // Device swapchain support alone cannot put a frame on an Android window.
    const char *surface[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    ici.enabledExtensionCount = 2; ici.ppEnabledExtensionNames = surface;
#endif
    VkInstance inst; VkResult r = vkCreateInstance(&ici, NULL, &inst);
    if (r) {
        transient_error(&o, r);
        if (r == VK_ERROR_EXTENSION_NOT_PRESENT) put(&o, "driver.failure=features\n");
        put(&o, "error=vkCreateInstance returned %d\n", r); return 1;
    }
#define I(f) PFN_##f f = (PFN_##f)gipa(inst, #f);
    I(vkDestroyInstance) I(vkEnumeratePhysicalDevices) I(vkGetPhysicalDeviceProperties)
#undef I
    uint32_t npd = 1; VkPhysicalDevice pd = VK_NULL_HANDLE;
    r = vkEnumeratePhysicalDevices ? vkEnumeratePhysicalDevices(inst, &npd, &pd) : VK_ERROR_INITIALIZATION_FAILED;
    if (r < 0 || !npd || !pd) {
        transient_error(&o, r);
        put(&o, "driver.failure=device\nerror=no Vulkan physical device\n"); if (vkDestroyInstance) vkDestroyInstance(inst, NULL); return 1; }
    if (!vkGetPhysicalDeviceProperties || !vkDestroyInstance) {
        put(&o, "error=missing device entry points\n");
        if (vkDestroyInstance) vkDestroyInstance(inst, NULL);
        return 1;
    }
    VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pd, &p);
    if (vka_driver_tag()) { int vka_driver_mapped(void); put(&o, "driver.customMapped=%d\n", vka_driver_mapped()); }   // 0: adrenotools fell back to the system's driver (vka_driverpath.h)
    put_str(&o, "gpu.name", p.deviceName);
    put(&o, "gpu.vendor=%#x\ngpu.device=%#x\ndriver.version=%#x\n", p.vendorID, p.deviceID, p.driverVersion);
    put_ver(&o, "vk.api", p.apiVersion);
    capabilities ext = {0};
    int ok = probe_memory(gipa, inst, pd, &o, &ext);
    if (ok) {
        driver_limits(gipa, inst, pd, p, &o, ext);
        VkPhysicalDeviceFeatures f = features(gipa, inst, pd, p.apiVersion, &o, ext);
        formats(gipa, inst, pd, p, &o, &f, ext.qsparse);
    } else put(&o, "error=cannot query device capabilities\n");
    vkDestroyInstance(inst, NULL);
    return !ok;
}

__attribute__((visibility("default"))) int nxhost_vk_readiness(char *buf, int n) {
    int result = readiness(buf, n);
    vka_driver_finish(1);   // the call returned, including any failure in the facts
    return result;
}
#endif
