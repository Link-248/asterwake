// Guest memory in Android's shared buffers (AHardwareBuffer), for drivers with neither placed maps nor exportable memory: Arm's own Mali drivers, where the GPU saw none of the
// game's memory and every draw was left out. The buffer is imported into Vulkan, and its dma-buf is mapped at the guest address like exported memory (vka_fd_alias.h).
// What the CPU's cache holds is only seen by the GPU where the chip keeps the two in step, and no flag tells: the probe lets the GPU write and read a buffer, first a cached
// one, then uncached ones (slow for the CPU to read, about 0.3 GB/s on a Tensor G4, but right). The first kind that passes is used for every pool.
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_fd_alias.h"
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <sys/socket.h>

enum { FDS = 32 };
static uint64_t g_usage;   // of the buffers made, 0: not used
static struct { int (*allocate)(const AHardwareBuffer_Desc *, AHardwareBuffer **); void (*release)(AHardwareBuffer *); int (*send)(const AHardwareBuffer *, int); } A;

static int api(void) {
    void *l = A.send ? NULL : dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
    if (l) { A.allocate = dlsym(l, "AHardwareBuffer_allocate"); A.release = dlsym(l, "AHardwareBuffer_release"); A.send = dlsym(l, "AHardwareBuffer_sendHandleToUnixSocket"); }
    return A.allocate && A.release && A.send;
}
// The buffer's own dma-buf: of the fds its handle carries, the one that is large enough (another holds the allocator's notes). -1: none
static int buffer_fd(const AHardwareBuffer *b, VkDeviceSize n) {
    int s[2], fd = -1; if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, s)) return -1;
    char data[4096]; union { struct cmsghdr h; char room[CMSG_SPACE(sizeof(int) * FDS)]; } c; struct iovec io = {data, sizeof data};
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof c};
    if (!A.send(b, s[0]) && recvmsg(s[1], &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC) >= 0)
        for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
            if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
            for (size_t i = 0; i < (h->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
                int f; memcpy(&f, CMSG_DATA(h) + i * sizeof f, sizeof f);
                if (fd < 0 && lseek(f, 0, SEEK_END) >= (off_t)n) fd = f; else close(f);
            }
        }
    close(s[0]); close(s[1]); return fd;
}
int vka_ahb_on(void) { return g_usage != 0; }
void vka_ahb_off(void) { g_usage = 0; }

VkResult vka_ahb_create(vka_fns *f, VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp, VkDeviceSize n, int bda, vka_fd_memory *out) {
    *out = (vka_fd_memory){.fd = -1};
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID props = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)f->vkGetDeviceProcAddr(dev, "vkGetAndroidHardwareBufferPropertiesANDROID");
    if (!props || !api()) return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (n > UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;   // a buffer's width has 32 bits
    AHardwareBuffer_Desc d = {.width = (uint32_t)n, .height = 1, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_BLOB, .usage = g_usage}; AHardwareBuffer *b = NULL;
    if (A.allocate(&d, &b)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkAndroidHardwareBufferPropertiesANDROID hp = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID}; VkResult r = props(dev, b, &hp);
    VkExternalMemoryBufferCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ei, .size = n, .usage = vka_guest_usage(bda), .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (!r) r = f->vkCreateBuffer(dev, &bi, NULL, &out->buf);
    VkMemoryRequirements mr = {0}; if (!r) f->vkGetBufferMemoryRequirements(dev, out->buf, &mr);
    uint32_t type = 0; while (type < mp->memoryTypeCount && !(mr.memoryTypeBits & hp.memoryTypeBits & 1u << type && mp->memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) type++;
    if (!r && (type == mp->memoryTypeCount || hp.allocationSize < mr.size)) r = VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkImportAndroidHardwareBufferInfoANDROID im = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .pNext = bda ? &af : NULL, .buffer = b};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &im, .allocationSize = hp.allocationSize, .memoryTypeIndex = type};
    if (!r) r = f->vkAllocateMemory(dev, &ai, NULL, &out->mem);
    if (!r) r = f->vkBindBufferMemory(dev, out->buf, out->mem, 0);
    if (!r) r = f->vkMapMemory(dev, out->mem, 0, VK_WHOLE_SIZE, 0, &out->mapped);
    if (!r && (out->fd = buffer_fd(b, n)) < 0) r = VK_ERROR_INVALID_EXTERNAL_HANDLE;
    A.release(b);   // the import holds the buffer
    if (r) vka_fd_destroy(f, dev, out);
    return r;
}
// The words of n bytes that arrive when the GPU fills the buffer and the CPU reads it through the alias, and the other way round (copied back within the buffer by the GPU,
// so that nothing but this memory is needed): 0..n/4 each. Two rounds: what the cache still holds of the first is what the second would read wrongly
static VkResult exchange(vka_fns *f, VkDevice dev, uint32_t qf, const vka_fd_memory *m, volatile uint32_t *p, size_t n, size_t *gpu, size_t *cpu) {
    size_t half = n / 2, words = half / 4; *gpu = *cpu = words;
    VkQueue q; f->vkGetDeviceQueue(dev, qf, 0, &q);
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qf}; VkCommandPool pool;
    VkResult r = f->vkCreateCommandPool(dev, &pi, NULL, &pool); if (r) return r;
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1}; VkCommandBuffer cb;
    r = f->vkAllocateCommandBuffers(dev, &ca, &cb);
    for (uint32_t round = 0; round < 4 && !r; round++) {
        uint32_t v = 0x5a5a0000u + round; int fill = !(round & 1); size_t seen = 0;
        for (size_t i = 0; i < words; i++) { p[i] = fill ? 0 : v ^ (uint32_t)i; p[words + i] = 0; }
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        f->vkResetCommandBuffer(cb, 0); f->vkBeginCommandBuffer(cb, &cbi);
        if (fill) f->vkCmdFillBuffer(cb, m->buf, 0, half, v); else { VkBufferCopy c = {0, half, half}; f->vkCmdCopyBuffer(cb, m->buf, m->buf, 1, &c); }
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        f->vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL); f->vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        if ((r = f->vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE)) || (r = f->vkQueueWaitIdle(q))) break;
        for (size_t i = 0; i < words; i++) seen += fill ? p[i] == v : p[words + i] == (v ^ (uint32_t)i);
        size_t *least = fill ? gpu : cpu; if (seen < *least) *least = seen;
    }
    f->vkDestroyCommandPool(dev, pool, NULL); return r;
}
static int probe_one(vka_fns *f, VkDevice dev, uint32_t qf, const VkPhysicalDeviceMemoryProperties *mp, int bda, char *why, size_t whyn) {
    const size_t n = 256 << 10; vka_fd_memory m; VkResult r = vka_ahb_create(f, dev, mp, n, bda, &m);
    if (r) { snprintf(why, whyn, "not made (%d)", r); return 0; }
    size_t gpu = 0, cpu = 0; int ok = 0; volatile uint32_t *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, m.fd, 0);
    if (p == MAP_FAILED) snprintf(why, whyn, "its fd is not mapped (errno %d)", errno);
    else {
        r = exchange(f, dev, qf, &m, p, n, &gpu, &cpu); ok = !r && gpu == n / 8 && cpu == n / 8;
        snprintf(why, whyn, ok ? "works" : "the GPU's writes seen in %zu of %zu words, the CPU's in %zu (%d)", gpu, n / 8, cpu, r);
        if (ok && (mprotect((char *)p + 4096, 4096, PROT_READ) || mprotect((char *)p + 4096, 4096, PROT_READ | PROT_WRITE))) { ok = 0; snprintf(why, whyn, "mprotect errno %d", errno); }
        munmap((void *)p, n);
    }
    vka_fd_destroy(f, dev, &m); return ok;
}
int vka_ahb_probe(vka_fns *f, VkDevice dev, uint32_t qf, const VkPhysicalDeviceMemoryProperties *mp, int bda, char *why, size_t whyn) {
    static const struct { const char *name; uint64_t cpu; } kind[] = {
        {"cached", AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN},
        {"uncached", AHARDWAREBUFFER_USAGE_CPU_READ_RARELY | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN},
        {"written only", AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN}, {"for the GPU", 0}};
    size_t at = (size_t)snprintf(why, whyn, "shared buffers:");
    for (size_t k = 0; k < sizeof kind / sizeof *kind; k++) {
        char one[128]; g_usage = AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | kind[k].cpu;
        int ok = probe_one(f, dev, qf, mp, bda, one, sizeof one);
        if (at < whyn) at += (size_t)snprintf(why + at, whyn - at, " %s: %s;", kind[k].name, one);
        if (ok) return 1;
    }
    g_usage = 0; return 0;
}
#endif
