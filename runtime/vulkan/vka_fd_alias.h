// Optional implementation-dependent CPU alias of exported Vulkan memory. OPAQUE_FD does not promise mmap support: never use this path until the actual device's
// export and bidirectional alias probe passes. The driver's original map stays alive; replacing the guest alias never moves the driver's own mapping.
#pragma once
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static VkBufferUsageFlags vka_guest_usage(int bda) {
    return VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
           VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
           VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | (bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0)
           | (bda & 2 ? VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR : 0);   // bda bit 1: rays are traced (V.ray)
}

typedef struct { VkBuffer buf; VkDeviceMemory mem; void *mapped; int fd; } vka_fd_memory;
// vka_ahb_alias.c: the same memory made as an Android shared buffer, where the probe chose that
void vka_ahb_off(void);
VkResult vka_ahb_create(vka_fns *f, VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp, VkDeviceSize n, int bda, vka_fd_memory *out);
int vka_ahb_probe(vka_fns *f, VkDevice dev, uint32_t qf, const VkPhysicalDeviceMemoryProperties *mp, int bda, char *why, size_t whyn);

// Both the temporary device and replay need a family that can run the probe's transfers and the game's graphics and compute.
static uint32_t vka_graphics_queue(const VkQueueFamilyProperties *families, uint32_t count) {
    const VkQueueFlags both = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    for (uint32_t i = 0; i < count; i++) if ((families[i].queueFlags & both) == both) return i;
    return UINT32_MAX;
}

// The words of n bytes that arrive when the GPU fills the buffer and the CPU reads it through the alias, and the other way round (copied back within the buffer by the GPU,
// so that nothing but this memory is needed): 0..n/8 each. Two rounds: what the cache still holds of the first is what the second would read wrongly
static VkResult vka_alias_exchange(vka_fns *f, VkDevice dev, uint32_t qf, const vka_fd_memory *m, volatile uint32_t *p, size_t n, size_t *gpu, size_t *cpu) {
    size_t half = n / 2, words = half / 4; *gpu = *cpu = words;
    // Prepare empties guest submissions. This transfer belongs to the probe and must reach the device.
    PFN_vkQueueSubmit submit = (PFN_vkQueueSubmit)f->vkGetDeviceProcAddr(dev, "vkQueueSubmit");
    if (!submit) return VK_ERROR_INITIALIZATION_FAILED;
    VkQueue q; f->vkGetDeviceQueue(dev, qf, 0, &q);
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qf}; VkCommandPool pool;
    VkResult r = f->vkCreateCommandPool(dev, &pi, NULL, &pool); if (r) return r;
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1}; VkCommandBuffer cb;
    r = f->vkAllocateCommandBuffers(dev, &ca, &cb);
    for (uint32_t round = 0; round < 4 && !r; round++) {
        uint32_t v = 0x5a5a0000u + round; int fill = !(round & 1); size_t seen = 0;
        for (size_t i = 0; i < words; i++) { p[i] = fill ? 0 : v ^ (uint32_t)i; p[words + i] = 0; }
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        if ((r = f->vkResetCommandBuffer(cb, 0)) || (r = f->vkBeginCommandBuffer(cb, &cbi))) break;
        if (fill) f->vkCmdFillBuffer(cb, m->buf, 0, half, v); else { VkBufferCopy c = {0, half, half}; f->vkCmdCopyBuffer(cb, m->buf, m->buf, 1, &c); }
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        f->vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        if ((r = f->vkEndCommandBuffer(cb))) break;
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        if ((r = submit(q, 1, &si, VK_NULL_HANDLE)) || (r = f->vkQueueWaitIdle(q))) break;
        for (size_t i = 0; i < words; i++) seen += fill ? p[i] == v : p[words + i] == (v ^ (uint32_t)i);
        size_t *least = fill ? gpu : cpu; if (seen < *least) *least = seen;
    }
    f->vkDestroyCommandPool(dev, pool, NULL); return r;
}

static void vka_fd_destroy(vka_fns *f, VkDevice dev, vka_fd_memory *m) {
    if (m->fd >= 0) close(m->fd);
    if (m->mapped) f->vkUnmapMemory(dev, m->mem);
    if (m->buf) f->vkDestroyBuffer(dev, m->buf, NULL);
    if (m->mem) f->vkFreeMemory(dev, m->mem, NULL);
    *m = (vka_fd_memory){.fd = -1};
}

// Check one host page, as a 4 KiB offset into the alias is not page aligned on a 16 KiB system.
static int vka_alias_protect(void *alias) {
    size_t page = (size_t)getpagesize();
    return !mprotect(alias, page, PROT_READ) && !mprotect(alias, page, PROT_READ | PROT_WRITE);
}

static VkResult vka_fd_create(vka_fns *f, VkPhysicalDevice pd, VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                              VkDeviceSize n, int bda, VkExternalMemoryHandleTypeFlagBits handle, vka_fd_memory *out) {
    if (handle == VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID) return vka_ahb_create(f, dev, mp, n, bda, out);
    *out = (vka_fd_memory){.fd = -1};
    if (!f->vkGetMemoryFdKHR || !f->vkGetPhysicalDeviceExternalBufferProperties) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkPhysicalDeviceExternalBufferInfo qi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, .usage = vka_guest_usage(bda),
                                            .handleType = handle};
    VkExternalBufferProperties ep = {VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES}; f->vkGetPhysicalDeviceExternalBufferProperties(pd, &qi, &ep);
    if (!(ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT)) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkExternalMemoryBufferCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = qi.handleType};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ei, .size = n, .usage = qi.usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkResult r = f->vkCreateBuffer(dev, &bi, NULL, &out->buf); if (r) return r;
    VkMemoryRequirements mr; f->vkGetBufferMemoryRequirements(dev, out->buf, &mr);
    uint32_t type = UINT32_MAX; const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) if ((mr.memoryTypeBits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & hv) == hv) {
        if (type == UINT32_MAX || (mp->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) type = i;
    }
    if (type == UINT32_MAX) { r = VK_ERROR_FEATURE_NOT_PRESENT; goto fail; }
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = bda ? &af : NULL, .buffer = out->buf};
    VkExportMemoryAllocateInfo ex = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &ded, .handleTypes = qi.handleType};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ex, .allocationSize = mr.size, .memoryTypeIndex = type};
    if ((r = f->vkAllocateMemory(dev, &ai, NULL, &out->mem)) || (r = f->vkBindBufferMemory(dev, out->buf, out->mem, 0)) ||
        (r = f->vkMapMemory(dev, out->mem, 0, VK_WHOLE_SIZE, 0, &out->mapped))) goto fail;
    VkMemoryGetFdInfoKHR gi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = out->mem, .handleType = qi.handleType};
    if ((r = f->vkGetMemoryFdKHR(dev, &gi, &out->fd))) goto fail;
    return VK_SUCCESS;
fail:
    vka_fd_destroy(f, dev, out); return r;
}

static int vka_fd_enabled(void) { const char *e = getenv("DM_VK_FD_ALIAS"); return !e || strcmp(e, "0"); }

static int vka_fd_probe(vka_fns *f, VkPhysicalDevice pd, VkDevice dev, uint32_t qf, const VkPhysicalDeviceMemoryProperties *mp,
                        int bda, VkExternalMemoryHandleTypeFlagBits handle, char *why, size_t whyn) {
    const size_t n = 65536; vka_fd_memory m; VkResult r = vka_fd_create(f, pd, dev, mp, n, bda, handle, &m);
    if (r) { snprintf(why, whyn, "export allocation failed (%d)", r); return 0; }
    void *at = mmap(NULL, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); int ok = 0;
    if (at != MAP_FAILED) {
        void *a = mmap(at, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, m.fd, 0);
        if (a != MAP_FAILED) {
            volatile uint32_t *original = m.mapped, *alias = a; ok = 1;
            for (size_t i = 0; i < n / 4; i++) original[i] = (uint32_t)i ^ 0x5eed1234;
            for (size_t i = 0; i < n / 4; i++) if (alias[i] != ((uint32_t)i ^ 0x5eed1234)) { ok = 0; break; }
            for (size_t i = 0; i < n / 4; i++) alias[i] = (uint32_t)i ^ 0xc0ffee00;
            if (!vka_alias_protect(a)) ok = 0;
            for (size_t i = 0; i < n / 4; i++) if (original[i] != ((uint32_t)i ^ 0xc0ffee00) || alias[i] != original[i]) { ok = 0; break; }
            if (ok && handle == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
                size_t gpu, cpu;
                ok = !vka_alias_exchange(f, dev, qf, &m, alias, n, &gpu, &cpu) && gpu == n / 8 && cpu == n / 8;
                snprintf(why, whyn, "dma-buf GPU exchange %s", ok ? "passed" : "failed");
            } else snprintf(why, whyn, "%s bidirectional fixed alias and mprotect", ok ? "passed" : "failed");
        } else snprintf(why, whyn, "exported fd mmap failed (errno %d)", errno);
        munmap(at, n);
    } else snprintf(why, whyn, "alias reservation failed (errno %d)", errno);
    vka_fd_destroy(f, dev, &m); return ok;
}
// The returned handle type also selects how every pool is made. Opaque fd and dma-buf have separate export capabilities.
static int vka_alias_probe(vka_fns *f, VkPhysicalDevice pd, VkDevice dev, uint32_t qf, const VkPhysicalDeviceMemoryProperties *mp, int bda, int fd, int ahb, char *why, size_t whyn) {
    const int opaque = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, dma = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    vka_ahb_off(); snprintf(why, whyn, "no exported memory");
    if ((fd & opaque) && vka_fd_probe(f, pd, dev, qf, mp, bda, opaque, why, whyn)) return opaque;
    if ((fd & dma) && vka_fd_probe(f, pd, dev, qf, mp, bda, dma, why, whyn)) return dma;
    size_t at = strlen(why); if (!ahb || at + 3 > whyn) return 0;
    memcpy(why + at, "; ", 3);
    return vka_ahb_probe(f, dev, qf, mp, bda, why + at + 2, whyn - at - 2) ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID : 0;
}
