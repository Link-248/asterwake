// Lists read over the game's own memory (vka_tbuf_direct.c): which get an image, where it starts, and when it goes.
#define DM_VK_SPARSE_GEOMETRY 1
#include "memory_host.h"
#include "vulkan/vka_tbuf_direct.c"

// One pool of 1 MiB at 0x100000, and a virtual pool at 0x9000000 whose pages are at `mapped`
static seg_t pool = {.lo = 0x100000, .hi = 0x200000, .mem = (VkDeviceMemory)7, .allocation = 0x100000, .serial = 1};
seg_t *g_sg = &pool;
pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER; _Atomic uint32_t vka_seg_gen; uint32_t *vka_list_word; static uint64_t pages, mapped = 0x140000;
int sg_find(uintptr_t a) { return a >= g_sg[0].lo ? 0 : -1; }
uint64_t nvn_sparse_gen(void) { return pages; }
static uint64_t placements;
uint64_t vka_mem_gen(void) { return placements; }
uint64_t vka_buffer_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, uint64_t *at) {
    (void)b; (void)o; if (a >= 0x9000000) a = a - 0x9000000 + mapped;
    *at = a; return a >= g_sg[0].hi ? 0 : a + n > g_sg[0].hi ? g_sg[0].hi - a : n;
}
uint64_t vka_fence_last(void) { return 7; }
static uintptr_t made; static int changes, live, nafter, tries; static VkDeviceSize bound; static VkImageCreateInfo info; static VkFormat viewed;
static struct { void (*fn)(void *); void *arg; } after[64];
void vka_after(uint64_t f, void (*fn)(void *), void *arg) { assert(f == 8 && nafter < 64); after[nafter].fn = fn; after[nafter++].arg = arg; }
static void gpu_done(void) { for (int i = 0; i < nafter; i++) after[i].fn(after[i].arg); nafter = 0; }
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                    const VkBufferMemoryBarrier *b, uint32_t ni, const VkImageMemoryBarrier *i) {
    assert(cb && ni == 1 && i->image && i->oldLayout == VK_IMAGE_LAYOUT_PREINITIALIZED && i->newLayout == VK_IMAGE_LAYOUT_GENERAL); changes++; }
static VkResult props(VkPhysicalDevice d, VkFormat f, VkImageType t, VkImageTiling l, VkImageUsageFlags u, VkImageCreateFlags c, VkImageFormatProperties *p) {
    assert(l == VK_IMAGE_TILING_LINEAR); *p = (VkImageFormatProperties){.maxExtent = {16384, 16384, 1}}; return VK_SUCCESS; }
static VkResult create(VkDevice d, const VkImageCreateInfo *c, const VkAllocationCallbacks *a, VkImage *o) { info = *c; live++; tries++; *o = (VkImage)++made; return VK_SUCCESS; }
static void destroy(VkDevice d, VkImage i, const VkAllocationCallbacks *a) { live--; }
static void needs(VkDevice d, VkImage i, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){info.extent.width * 16ull, 64, 1}; }
static void layout(VkDevice d, VkImage i, const VkImageSubresource *s, VkSubresourceLayout *l) { *l = (VkSubresourceLayout){.rowPitch = info.extent.width * 4ull}; }
static VkResult bind(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) { assert(m == (VkDeviceMemory)7); bound = o; return VK_SUCCESS; }
static VkResult create_view(VkDevice d, const VkImageViewCreateInfo *c, const VkAllocationCallbacks *a, VkImageView *o) { viewed = c->format; *o = (VkImageView)c->image; return VK_SUCCESS; }
static void destroy_view(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) {}

static tb_t list(int id, uint64_t addr, uint32_t elems) { return (tb_t){id, 11, addr, 4ull * elems, elems, {.vk = VK_FORMAT_R32_UINT, .view = VK_FORMAT_R32_UINT, .bpb = 4}}; }
static void remap(VkCommandBuffer cb) {
    int ids[2];
    tb_t far = list(4001, 0x9000110, 60);
    assert(vka_tbuf_direct(&far, cb) && vka_tbuf_list_word(4001) == (60 << 6 | 4));
    // One prepare between unmap and remap. No registration or feedback in between.
    pages++; mapped = pool.hi;
    assert(vka_tbuf_direct_moved(ids, 2) == 1 && ids[0] == far.id);
    assert(!vka_tbuf_direct(&far, cb) && vka_tbuf_list_word(4001) == VKA_NO_LIST);
    assert(!vka_tbuf_direct_moved(ids, 2));
    pages++; assert(!vka_tbuf_direct_moved(ids, 2));   // still a hole
    pages++; mapped = 0x160000;
    assert(vka_tbuf_direct_moved(ids, 2) == 1 && ids[0] == far.id && !vka_tbuf_direct_moved(ids, 2));
    assert(vka_tbuf_direct(&far, cb) && bound == 0x60100 && vka_tbuf_list_word(4001) == (60 << 6 | 4));
    // Registration before placement. Only the current lists with a complete run come back, in batches.
    tb_t a = list(4010, 0x909ff80, 64);
    for (int i = 0; i < 5; i++) { a.id = 4010 + i; assert(!vka_tbuf_direct(&a, cb)); }
    tb_t other = list(4014, 0x120000, 60);
    assert(vka_tbuf_direct(&other, cb));   // the ID has a different list before the page arrives
    placements++; pool.hi += 4096;
    int count = 0, mask = 0, n;
    while ((n = vka_tbuf_direct_moved(ids, 2))) for (int k = 0; k < n; k++) {
        assert(++count <= 4 && ids[k] >= 4010 && ids[k] <= 4013);
        mask |= 1 << (ids[k] - 4010);
        a.id = ids[k]; assert(vka_tbuf_direct(&a, cb));
    }
    assert(count == 4 && mask == 15);
    // A slot rewrite can also find a hole before the next scan. Retract the old start immediately.
    pages++; mapped = pool.hi;
    assert(!vka_tbuf_direct(&far, cb) && vka_tbuf_list_word(4001) == VKA_NO_LIST);
}
int main(void) {
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP;   // (on by itself there)
    vk.vkGetPhysicalDeviceImageFormatProperties = props; vk.vkCreateImage = create; vk.vkDestroyImage = destroy; vk.vkGetImageMemoryRequirements = needs;
    vk.vkGetImageSubresourceLayout = layout; vk.vkBindImageMemory = bind; vk.vkCreateImageView = create_view; vk.vkDestroyImageView = destroy_view; vk.vkCmdPipelineBarrier = barrier;
    VkCommandBuffer cb = (VkCommandBuffer)&V; int ids[2];
    // Any number of lists, each over its own memory, made once
    for (int i = 1; i <= 2000; i++) { tb_t t = list(i, 0x100000 + 256ull * i, 60); assert(!vka_tbuf_direct(&t, NULL)); assert(vka_tbuf_direct(&t, cb) && bound == 256ull * i && vka_tbuf_direct(&t, NULL)); }
    assert(changes == 2000 && live == 2000 && !vka_tbuf_direct_moved(ids, 2));
    assert(info.extent.width == 60 && info.extent.height == 1 && info.initialLayout == VK_IMAGE_LAYOUT_PREINITIALIZED && viewed == VK_FORMAT_R32_UINT);
    tb_t rows = list(2001, 0x110000, 49152); assert(vka_tbuf_direct(&rows, cb) && info.extent.width == 16384 && info.extent.height == 3);
    tb_t part = list(2002, 0x110000, 40000); assert(!vka_tbuf_direct(&part, cb) && !vka_tbuf_is_direct(2002));   // its last row goes on past its end
    part.id = 2001; assert(!vka_tbuf_direct(&part, cb) && !vka_tbuf_is_direct(2001)); gpu_done(); assert(vka_tbuf_direct(&rows, cb));
    // The ID given to another list: the old image stays until the GPU is past it
    tb_t t = list(3, 0x120000, 60); assert(!vka_tbuf_direct(&t, NULL)); VkImageView v = vka_tbuf_direct(&t, cb);
    assert(v && bound == 0x20000 && live == 2002); gpu_done(); assert(live == 2001);
    // A page mapped elsewhere moves only the lists of the virtual pool that lie in it
    tb_t far = list(4000, 0x9000100, 60); assert(vka_tbuf_direct(&far, cb) && bound == 0x40100);
    pages++; assert(!vka_tbuf_direct_moved(ids, 2) && vka_tbuf_direct(&far, NULL));
    pages++; mapped = 0x150000; assert(!vka_tbuf_direct(&far, NULL)); assert(vka_tbuf_direct_moved(ids, 2) == 1 && ids[0] == 4000 && !vka_tbuf_is_direct(4000) && !vka_tbuf_direct_moved(ids, 2));
    assert(vka_tbuf_direct(&far, cb) && bound == 0x50100 && vka_tbuf_is_direct(4000)); gpu_done();
    // The pool's memory destroyed and placed again at the same address: every image is made again
    g_sg[0].serial = 2; vka_seg_gen++; int n = 0, k; assert(!vka_tbuf_direct(&t, NULL));
    while ((k = vka_tbuf_direct_moved(ids, 2))) { n += k; gpu_done(); }
    assert(n == 2002 && !live && vka_tbuf_direct(&t, cb));
    // Without the table a list that does not start at 64 bytes is refused, and with one where its texels do not divide them; not tried again while it lies there
    tb_t odd = list(5000, 0x130010, 60); tries = 0; assert(!vka_tbuf_direct(&odd, cb) && !vka_tbuf_direct(&odd, cb) && !tries && live == 1 && vka_tbuf_list_word(5000) == VKA_NO_LIST);
    uint32_t table[1]; vka_list_word = table;
    odd.id = 5010; assert(vka_tbuf_direct(&odd, cb) && bound == 0x30000 && info.extent.width == 64 && vka_tbuf_list_word(5010) == (60 << 6 | 4));
    assert(!vka_tbuf_direct(&odd, NULL));   // a binding of its own has no table: it gets a copy
    part.id = 5011; part.addr += 48; assert(vka_tbuf_direct(&part, cb) && info.extent.width == 16384 && info.extent.height == 3 && vka_tbuf_list_word(5011) == (40000 << 6 | 12));
    tb_t three = list(5012, 0x130010, 60); three.f.bpb = 12; three.bytes = 720; assert(!vka_tbuf_direct(&three, cb) && vka_tbuf_list_word(5012) == VKA_NO_LIST && vka_tbuf_list_word(5013) == VKA_NO_LIST);
    odd.addr += 48; assert(vka_tbuf_direct(&odd, cb) && vka_tbuf_direct(&odd, NULL) && vka_tbuf_list_word(5010) == 60 << 6);
    // The end of the memory: Turnip's texel reads take only the list, other drivers get the room they ask for
    tb_t end = list(5001, 0x1fff00, 64); assert(vka_tbuf_direct(&end, cb)); V.driver_id = 0; end.id = 5002; assert(!vka_tbuf_direct(&end, cb));
    end = list(5003, 0x1fff00, 2048); assert(!vka_tbuf_direct(&end, cb));   // past it even after the next page is placed
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP; remap(cb);
    return 0;
}
