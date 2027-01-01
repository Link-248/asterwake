#include "memory_host.h"
#include "vka_mem.c"
#include "vka_capture.c"
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0
#endif
static unsigned copies;
static void *count(void *dst, const void *src, size_t n) {
    copies += n > 1;
    return memcpy(dst, src, n);
}
#define memcpy count
#include "vka_replay.c"
#undef memcpy

int nvn_host_readable(uint64_t a, uint64_t n) { abort(); }
static int reads;
static vka_img im;
vka_img *vka_tex_acquire(uint64_t serial) { return serial < 9 ? &im : NULL; }
vka_img *vka_cap_shared(const tex_t *t) { return NULL; }
void vka_tex_drop(vka_img *i) {}
int vka_cap_cpuw(uint64_t s) { return 0; }

_Atomic int vka_hang_declared;
uint32_t vka_vs_base, vka_large_last;
int nvn_dpool_base(const void *pool, int tex) { abort(); }
nvn_compute_tail nvn_prog_compute_tail(const prog_t *p) { abort(); }
const uint8_t *nvn_prog_ctl(const prog_t *p, unsigned i, uint32_t *n) { abort(); }
const uint8_t *nvn_prog_tf(const prog_t *p, unsigned i, uint32_t *n) { abort(); }
void plat_sha256_init(plat_sha256_t *c) { abort(); }
void plat_sha256_update(plat_sha256_t *c, const void *p, size_t n) { abort(); }
void plat_sha256_final(uint8_t out[32], plat_sha256_t *c) { abort(); }
int vka_capture_shader_key(const prog_t *p, unsigned i, uint8_t md[8]) { abort(); }
int vka_prog_shaders(const prog_t *p, vka_progsh *out) { abort(); }
int vka_tf_layout_read(const uint8_t *c, size_t n, vka_tf_layout *l) { abort(); }
int vka_tf_layout_read2(const uint8_t *c, size_t n, const uint8_t *t, size_t m, vka_tf_layout *l) { abort(); }
void vka_tex_own(vka_img *i, VkCommandBuffer cb) { abort(); }
int vka_init(void) { return 1; }
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) { return 0; }
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) {}
#define g_rtcb g_ocb
static VkFence g_rtfe = (VkFence)1;
uint64_t vka_hang_ns(void) { return 30000000000ull; }
#include "read_commands.h"
static VkResult fence(VkDevice d, const VkFenceCreateInfo *i, const VkAllocationCallbacks *a, VkFence *f) {
    *f = g_rtfe; return VK_SUCCESS;
}
static void drop(VkDevice d, VkFence f, const VkAllocationCallbacks *a) { assert(f == g_rtfe); }
static void copy(VkCommandBuffer cb, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r) {
    assert(i == im.img && n == 1);
    reads++;
}
static VkResult create(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a, VkBuffer *b) {
    *b = (VkBuffer)1; return VK_SUCCESS;
}
static void destroy(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) {}
static void needs(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){64,16,1}; }
static VkResult allocate(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    *m = (VkDeviceMemory)1; return VK_SUCCESS;
}
static void release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {}
static VkResult bind(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { return VK_SUCCESS; }
static VkResult map(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize n, VkMemoryMapFlags flags, void **p) {
    static uint8_t data[64];
    *p = data; return VK_SUCCESS;
}
static void barrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags d,
                    uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *buf,
                    uint32_t ni, const VkImageMemoryBarrier *img) { assert(nm == 1); }

static void round_trip(int failed, int write_error) {
    const char *file = "fixture.cap";
    assert(cap_open(&g_cap_w, file));
    uint32_t sample = 9;
    cap_put(&g_cap_w, CAP_STAT, 0, &sample, 4, 0);
    g_cap_failed = failed;
    g_cap_w.err = write_error;
    int good = !failed && !write_error;
    assert(cap_finish() == good && !g_cap_w.f);
    cap_reader reader; cap_chunk chunk; uint8_t *data;
    assert(cap_load(&reader, file) == 1);
    assert(cap_next(&reader, &chunk, &data) == 1 && chunk.tag == CAP_STAT);
    free(data);
    assert(cap_next(&reader, &chunk, &data) == (good ? 0 : -1));
    cap_unload(&reader);
}
static int pages(void) {
    enum { N = 5 * 4096 + 100 }; static uint8_t d[N];
    d[4096] = 1; d[3 * 4096 - 1] = 2; d[N - 1] = 3;   // blocks 1, 2 and the short last one
    cap_regn h = {3, 0, 0, N}; map_region(3, &h, d);
    assert(rp_nrg == 4 && rp_rg[3].orig == d && !memcmp(rp_rg[3].mem, d, N) && copies == 3);
    return 0;
}
static void read_back(uint64_t serial, void *mem, int want_reads, int want_kinds) {
    size_t before = g_cap_kind.n;
    tex_t t = {.magic = MAGIC('T', 'E', 'X', 0), .serial = serial, .mem = mem};
    reads = 0;
    cap_tex_read(&t, 0);
    assert(reads == want_reads && g_cap_kind.n - before == want_kinds * sizeof(cap_tknd));
}
static int textures(void) {
    assert(cap_open(&g_cap_w, "textures.cap"));
    cap_region pool = {(uintptr_t)&im, sizeof im};
    uint32_t id = 0;
    g_cap_reg = &pool; g_cap_rid = &id; g_cap_nreg = 1;
    uint8_t outside;
    g_ocp = (VkCommandPool)1; g_ocb = (VkCommandBuffer)1;
    vk.vkCreateFence = fence; vk.vkDestroyFence = drop;
    vk.vkResetCommandBuffer = reset_read; vk.vkBeginCommandBuffer = begin_read;
    vk.vkEndCommandBuffer = end_read; vk.vkQueueSubmit = submit_read; vk.vkWaitForFences = wait_read;
    vk.vkCmdCopyImageToBuffer = copy; vk.vkCmdPipelineBarrier = barrier;
    vk.vkCreateBuffer = create; vk.vkDestroyBuffer = destroy; vk.vkGetBufferMemoryRequirements = needs;
    vk.vkAllocateMemory = allocate; vk.vkBindBufferMemory = bind; vk.vkMapMemory = map; vk.vkFreeMemory = release;
    im = (vka_img){.inited = 1, .track = 1, .img=(VkImage)1, .f.bpb=4};   // follows its storage: made again from the pool, or read back without one
    read_back(1, &im, 0, 1); read_back(2, &outside, 1, 0);
    im.gpu_owned = 1;                          // one image under two textures: once by storage, always without
    read_back(3, &outside, 1, 0); read_back(4, &im, 0, 0);
    assert(!g_cap_lost); read_back(9, &outside, 0, 0); assert(g_cap_lost == 1);
    assert(cap_finish() && g_cap_tex_n == 2);
    return 0;
}
int main(int argc, char **argv) {
    if (argc > 1) return !strcmp(argv[1], "pages") ? pages() : textures();
    seg_t segs[] = {{8,16},{16,24},{40,48}};
    g_sg = segs; g_nsg = 3;
    uint8_t pool[64], host[16];
    const uint64_t addr = 0x10000;
    cap_region src[] = {{addr,64,0,0,NULL},{addr+64,16,1,0,NULL}};
    uint32_t ids[] = {1,0};
    region dst[] = {{addr+64,16,1,host,NULL},{addr,64,0,pool,NULL}};
    g_cap_reg = src; g_cap_rid = ids; g_cap_nreg = 2;
    rp_rg = dst; rp_nrg = 2;
    // Clip to the pool, never join adjacent segments, and skip holes.
    for (uint64_t a = 0; a < 51; a++) for (uint64_t b = a; b < 52; b++) {
        uint64_t at = a, n = vka_capture_run(&at, b);
        uint64_t i = a;
        while (i < b && (i < 8 || (i >= 24 && i < 40) || i >= 48)) ++i;
        if (i == b) { assert(!n); continue; }
        uint64_t end = i < 16 ? 16 : (i < 24 ? 24 : 48);
        assert(at == i && n == (end < b ? end : b) - i);
    }
    cap_padd good = {cap_addr(1,60),4};
    assert(pool_range(&good) && good.mem == (uintptr_t)(pool+60));
    cap_padd bad[] = {{addr,4},{cap_addr(0,0),8},{cap_addr(2,0),1},
                      {cap_addr(1,0),0},{cap_addr(1,1),UINT64_MAX},
                      {cap_addr(1,61),4},{cap_addr(1,64),1}};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) assert(!pool_range(&bad[i]));
    const cap_ops enc = {cap_enc_addr,NULL}, dec = {dec_addr,NULL};
    uint32_t op = OP_COPY_B2B;
    uint64_t empty[] = {addr+64,addr+80,0};
    assert(cap_rec_fields(op,(uint8_t *)empty,32,&enc,&op));
    assert(empty[0] == cap_addr(0,0) && empty[1] == cap_addr(0,16));
    assert(cap_rec_fields(op,(uint8_t *)empty,32,&dec,NULL));
    assert(empty[0] == (uintptr_t)host && empty[1] == (uintptr_t)(host+16));
    assert(!g_cap_unmapped && !g_cap_failed && !rp_bad);
    for (int r = 0; r < 2; ++r) {
        uint64_t end = dst[r].size;
        uint64_t p = cap_addr(r,end);
        assert(dec_addr(NULL,&p,0,0) && p == (uintptr_t)(dst[r].mem + end));
        p = cap_addr(r,end);
        assert(!dec_addr(NULL,&p,1,0) && !p);
        p = cap_addr(r,end-4);
        assert(dec_addr(NULL,&p,4,1));
    }
    uint64_t p = cap_addr(0,1);
    assert(!dec_addr(NULL,&p,UINT64_MAX,1) && !p);
    // A zero length on an index address means unknown extent, not an empty copy.
    op = OP_DRAW_IDX; p = addr + 80;
    assert(cap_enc_addr(&op,&p,0,0) && p == addr+80 && g_cap_unmapped == 1);
    g_cap_nreg = 1; src[0].size = (1ULL << CAP_OFF_BITS) + 1;
    p = addr + src[0].size - 2; ids[0] = (1u << CAP_REGION_BITS) - 1;
    assert(cap_enc_addr(NULL,&p,1,0) && p == cap_addr(ids[0],src[0].size-2));
    p = addr + src[0].size - 1;
    assert(!cap_enc_addr(NULL,&p,1,0) && !p && g_cap_failed);
    g_cap_failed = 0; ids[0]++; p = addr;
    assert(!cap_enc_addr(NULL,&p,1,0) && !p && g_cap_failed);
    round_trip(0,0); round_trip(1,0); round_trip(0,1);
    return 0;
}
