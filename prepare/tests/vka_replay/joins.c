#define DM_VK_SPARSE_GEOMETRY 1
#define DM_VK_GEOM_TRIAL 1
#include "memory_host.h"
#include "vka_mem_parts.h"
#include "vka_remap_probe.h"
#define VK_KHR_ANDROID_SURFACE_EXTENSION_NAME "VK_KHR_android_surface"
#ifdef __APPLE__
#define RUSAGE_THREAD RUSAGE_SELF
#endif
static int remaps, exports, fd_probes;
#define vka_fd_enabled() 1
#define vka_fd_probe(...) (strcpy(why, "export"), fd_probes++, exports)
#define vka_alias_probe vka_fd_probe
#define vka_guest_remap_probe(...) (strcpy(why, "remap"), remaps)
#include "vka_dev.c"
#include "vka_memgeo.c"
#define M (1ULL<<20)
#define BUF(n) ((VkBuffer)(uintptr_t)(n))
static int real_tail, queue_ready, idles, reject, errors, calls, exported, retired, reject_prot;
static uint64_t bytes;
static size_t copied;
static _Atomic int hold;
static pthread_t placer;
static char staging;
static void *count_copy(void *dst, const void *src, size_t n) {
    if (dst == &staging) return dst;   // synthetic pool addresses, only the join size matters
    if (n >= M) copied += n;
    return memcpy(dst,src,n);
}
static VkResult allocate(size_t n, int alias, VkDeviceMemory *m) {
    while (hold) usleep(100);
    placer = pthread_self();
    if (reject && n == 64*M && g_nsg == 3) { errors++; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    calls++; exported += alias; bytes += n;
    *m = (VkDeviceMemory)(uintptr_t)(100 + calls);
    return VK_SUCCESS;
}
static VkResult export_buffer(size_t n, vka_fd_memory *ex) {
    *ex = (vka_fd_memory){.buf=BUF(n), .mapped=&staging, .fd=-1};
    return allocate(n, 1, &ex->mem);
}
#define vka_fd_create(f,p,d,m,n,b,h,e) export_buffer(n,e)
#define vka_fd_destroy(...) abort()
#define vka_up_flush() ((void)0)
#define vka_queue_idle() (idles++, queue_ready)
#define madvise(...) 0
#define setpriority(...) 0
#define memcpy count_copy
#undef syscall
#define syscall(op,a,n,p,f,fd,o) ((fd) < 0 ? (void *)(a) : mmap((void *)(a),n,p,f,fd,o))
#define give_pend_wait(a,b) do { g_npend = 0; pthread_mutex_unlock(&g_pendmu); } while (0)
#include "vka_mem.c"
#undef give_pend_wait
#undef memcpy
#undef syscall
#define gettid() getpid()
#define pthread_once(o,f) ((void)0)   // inspect queued give-backs before the thread takes them
#include "vka_memgive.c"

uint64_t g_maps_lines, g_ram_avail;
int give_async(void) { return 1; }
int prot_runs(uintptr_t a, uintptr_t b, prun *pr, int n) {
    pr[0] = (prun){a,b,PROT_READ|PROT_WRITE}; return !reject_prot;
}
void prot_warm(uintptr_t a, uintptr_t b) {}
void nvn_dirty_hold(const void *p, size_t n) {}
void nvn_dirty_unhold(void) {}
void swap_begin(uintptr_t a, uintptr_t b) {}
void swap_end_ok(int ok) {}
void swap_end(void) {}
void sw_hole_check(uintptr_t a, size_t n, int freed, const char *what) {}
long sw_mprotect(uintptr_t a, size_t n, int prot) { return real_tail ? mprotect((void *)a, n, prot) : 0; }
static VkResult create(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *c, VkBuffer *b) { *b = BUF(i->size); return VK_SUCCESS; }
static void requirements(VkDevice d, VkBuffer b, VkMemoryRequirements *mr) { *mr = (VkMemoryRequirements){(uintptr_t)b, 4096, 1}; }
static VkResult alloc(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *c, VkDeviceMemory *m) { return allocate(i->allocationSize, 0, m); }
static VkResult bind_mem(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { return VK_SUCCESS; }
static VkResult map_mem(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize n, VkMemoryMapFlags f, void **p) { *p = &staging; return VK_SUCCESS; }
static VkResult remap_mem(VkDevice d, const VkMemoryMapInfoKHR *i, void **p) { *p = ((const VkMemoryMapPlacedInfoEXT *)i->pNext)->pPlacedAddress; return VK_SUCCESS; }
static void unmap(VkDevice d, VkDeviceMemory m) {}
static VkResult unmap_placed_mem(VkDevice d, const VkMemoryUnmapInfoKHR *i) { return VK_SUCCESS; }
static void destroy(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { assert(b != BUF(3)); retired++; }
static void release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {}
static void pending(uintptr_t at) {
    static __typeof__(*g_pend) span;
    span.lo = at; span.hi = at + 4096; g_pend = &span; g_npend = 1;
}
#include "placement.inc"
#include "joins.inc"
int main(int argc, char **argv) {
    g_pool = calloc(4, sizeof *g_pool);
    g_sg = calloc(8, sizeof *g_sg); g_sgcap = 8;
    g_state = 1;
    vk.vkCreateBuffer = create; vk.vkGetBufferMemoryRequirements = requirements;
    vk.vkAllocateMemory = alloc; vk.vkBindBufferMemory = bind_mem;
    vk.vkMapMemory = map_mem; vk.vkMapMemory2KHR = remap_mem;
    vk.vkUnmapMemory = unmap; vk.vkUnmapMemory2KHR = unmap_placed_mem;
    vk.vkDestroyBuffer = destroy; vk.vkFreeMemory = release;
    vk.vkQueueBindSparse = (PFN_vkQueueBindSparse)1;
    g_give_started = 1; g_give_region[0].hi = 1ull << 40;
    if (!strcmp(argv[1], "virtual")) placement();
    else if (!strcmp(argv[1], "adjacent")) adjacent();
    else if (!strcmp(argv[1], "cap")) capped();
    else {
        real_tail = 1; V.fd_alias = 1; g_npool = 1;
        if (!strcmp(argv[1], "small")) set_number("DM_VK_PLACE_JOIN_MB", 64);
        tails();
    }
}
void fb_placed(uintptr_t a, uintptr_t b) {}
int maps_line(FILE *f, char *s, int n, int *err) { abort(); }
int maps_range(const char *s, prun *r) { abort(); }
void *sw_mmap_fixed(uintptr_t a, size_t n) { abort(); }
uint64_t vka_tex_mem_nolock(int *n) { *n = 0; return 0; }
uint64_t vks_bytes_nolock(void) { return 0; }
