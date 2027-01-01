"""Buffer textures read as images: straight from guest memory (runtime/vulkan/vka_tbuf_direct.c), and as copies through the texture pool (vka_tbuf.c): which get one in their
slot, for how long, and how much is copied a submission."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
STUBS = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
typedef void *VkImageView; typedef void *VkCommandBuffer; typedef struct { int kind; } vka_fmt; typedef struct { int id; uint64_t bytes; vka_fmt f; } tb_t;
static int direct;
static VkImageView vka_tbuf_direct(const tb_t *t, VkCommandBuffer cb) { (void)cb; return direct == t->id ? (VkImageView)(uintptr_t)(t->id + 1000) : 0; }
#define VK_NULL_HANDLE 0
#define DMSH_VK_DIM_UINT 128
#define DMSH_VK_DIM_SINT 64
#define VRED_ONCE(...) ((void)0)
#define VLOGQ(...) ((void)0)
static uint64_t frame = 1, sub = 1, copies; static int buffer[600]; static uint64_t size[600];
static uint64_t vka_frame(void) { return frame; }
static uint64_t vka_rp_sub(void) { return sub; }
static int tbuf_mode(void) { return 1; }
static int vka_tex_id_is_buffer(int id) { return buffer[id]; }
static int tb_of(int id, tb_t *t) { *t = (tb_t){id, size[id], {0}}; return 1; }
static void refreshed(int id);
static void vka_tbuf_refresh(int id, uint8_t dim, VkCommandBuffer cb) { (void)cb; assert(dim == 1); copies++; refreshed(id); }
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static _Atomic int g_pool_stale; static uint64_t done = 100;
typedef struct { int laid, dirty; uint64_t first, copied_sub, pool, asked; VkImageView v; } timg; static timg image[600];
static _Atomic uint64_t g_pool_gen = 1;
static int pool_bound(const timg *x) { return x->pool == g_pool_gen; }
static timg *img_find(const tb_t *t, int is2d) { assert(is2d); return &image[t->id]; }
static uint64_t vka_done(void) { return done; }

'''
MAIN = r'''
static void refreshed(int id) { image[id].laid = 1; image[id].dirty = 0; image[id].copied_sub = sub; image[id].v = (VkImageView)(uintptr_t)id; }
int main(void) {
    for (int i = 1; i < 600; i++) { buffer[i] = 1; size[i] = 1 << 10; }
    assert(!vka_tbuf_pool_view(5, 0, sub, 0) && !vka_tbuf_pool_id(0));            // nobody read it: the null view stays
    direct = 5; assert(vka_tbuf_pool_view(5, 0, sub, 0) == (VkImageView)1005 && !copies); direct = 0;   // over the memory itself: at once, no copy
    vka_tbuf_pool_read(5); vka_tbuf_pool_read(6); vka_tbuf_pool_read(5);
    assert(vka_tbuf_pool_id(0) == 5 && vka_tbuf_pool_id(1) == 6 && !vka_tbuf_pool_id(2));
    assert(vka_tbuf_pool_view(5, 0, sub, 0) == (VkImageView)5 && copies == 1);
    image[5].first = 105; assert(!vka_tbuf_pool_view(5, 0, sub, 0));   // a part recorded before the first copy can still run: it would read the image unfilled
    done = 104; sub++; assert(vka_tbuf_pool_view(5, 0, sub, 0));
    copies = 1; image[5].dirty = 1; vka_tbuf_pool_refresh(0); assert(copies == 1);        // no pool image was written
    g_pool_stale = 1; vka_tbuf_pool_refresh(0); assert(copies == 2 && !vka_tbuf_pool_stale());   // copied again before the next read, once
    g_pool_stale = 1; vka_tbuf_pool_refresh(0); assert(copies == 2); copies = 1;
    size[6] = POOL_BYTES; assert(!vka_tbuf_pool_view(6, 0, sub, 0) && copies == 1);   // over a submission's share
    sub++; assert(vka_tbuf_pool_view(6, 0, sub, 0) == (VkImageView)6);
    buffer[5] = 0; assert(vka_tbuf_pool_id(0) == 6 && !vka_tbuf_pool_id(1));  // registered for an ordinary texture since
    frame += POOL_IDLE; sub++; assert(vka_tbuf_pool_view(6, 0, sub, 0));
    frame++; sub++; assert(!vka_tbuf_pool_view(6, 0, sub, 0) && !vka_tbuf_pool_id(0));   // no longer read
    for (int i = 10; i < 10 + POOL_IDS + 3; i++) vka_tbuf_pool_read(i);
    assert(vka_tbuf_pool_id(POOL_IDS - 1) && !vka_tbuf_pool_id(POOL_IDS));
    puts("ok"); return 0;
}
'''

DIRECT_STUBS = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#define VKA_ENV(name, value) 1
#define VKA_NO_LIST 0xFFFFFFC0u
static uint32_t *vka_list_word;
#define VLOGQ(...) ((void)0)
enum { TBUF_ROW = 16384 };
typedef struct { VkFormat vk, view; uint32_t bpb; } vka_fmt;
typedef struct { int id, format; uint64_t addr, bytes; uint32_t elems; vka_fmt f; } tb_t;
typedef struct { uintptr_t lo, hi; VkDeviceMemory mem; int fd_alias; uint32_t head; VkDeviceSize allocation; uint64_t serial; } seg_t;
static struct { VkDevice dev; VkPhysicalDevice pd; int driver_id; uint32_t guest_type; } V = {.driver_id = VK_DRIVER_ID_MESA_TURNIP};
static struct {
    PFN_vkGetPhysicalDeviceImageFormatProperties vkGetPhysicalDeviceImageFormatProperties; PFN_vkCreateImage vkCreateImage; PFN_vkDestroyImage vkDestroyImage;
    PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements; PFN_vkGetImageSubresourceLayout vkGetImageSubresourceLayout; PFN_vkBindImageMemory vkBindImageMemory;
    PFN_vkCreateImageView vkCreateImageView; PFN_vkDestroyImageView vkDestroyImageView; PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier; } vk;
// One pool of 1 MiB at 0x100000, and a virtual pool at 0x9000000 whose pages are at `mapped`
static seg_t g_sg[1] = {{0x100000, 0x200000, (VkDeviceMemory)7, 0, 0, 0x100000, 1}};
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER; static _Atomic uint32_t vka_seg_gen; static uint64_t pages, mapped = 0x140000;
static int sg_find(uintptr_t a) { return a >= g_sg[0].lo ? 0 : -1; }
static uint64_t nvn_sparse_gen(void) { return pages; }
static uint64_t vka_buffer_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, uint64_t *at) {
    (void)b; (void)o; if (a >= 0x9000000) a = a - 0x9000000 + mapped;
    *at = a; return a >= g_sg[0].hi ? 0 : a + n > g_sg[0].hi ? g_sg[0].hi - a : n;
}
static uint64_t vka_fence_last(void) { return 7; }
static uintptr_t made; static int changes, live, nafter, tries; static VkDeviceSize bound; static VkImageCreateInfo info; static VkFormat viewed;
static struct { void (*fn)(void *); void *arg; } after[64];
static void vka_after(uint64_t f, void (*fn)(void *), void *arg) { assert(f == 8 && nafter < 64); after[nafter].fn = fn; after[nafter++].arg = arg; }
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
'''
DIRECT_MAIN = r'''
static tb_t list(int id, uint64_t addr, uint32_t elems) { return (tb_t){id, 11, addr, 4ull * elems, elems, {VK_FORMAT_R32_UINT, VK_FORMAT_R32_UINT, 4}}; }
int main(void) {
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
    end = list(5003, 0x1fff00, 80); assert(!vka_tbuf_direct(&end, cb));   // past it
    puts("ok"); return 0;
}
'''


class BufferTexturesThroughThePool(unittest.TestCase):
    def test_direct(self):
        text = (ROOT / 'runtime/vulkan/vka_tbuf_direct.c').read_text()
        part = '\n'.join(line for line in text.splitlines() if not line.startswith(('#include', '#if defined(__ANDROID__)', '#endif')))
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 't.c', Path(tmp) / 't'
            src.write_text(DIRECT_STUBS + part + DIRECT_MAIN)
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-I', ROOT / 'third_party/vulkan-headers/include', '-o', exe, src], check=True)
            self.assertEqual(subprocess.run([exe], capture_output=True, text=True, check=True).stdout, 'ok\n')

    def test_slots(self):
        text = (ROOT / 'runtime/vulkan/vka_tbuf.c').read_text()
        part = text[text.index('// ---------- Buffer textures read through the pool'):]
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 't.c', Path(tmp) / 't'
            src.write_text(STUBS + part + MAIN)
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-o', exe, src], check=True)
            self.assertEqual(subprocess.run([exe], capture_output=True, text=True, check=True).stdout, 'ok\n')


if __name__ == '__main__':
    unittest.main()
