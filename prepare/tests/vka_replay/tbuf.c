// Buffer image copies, invalidation, eviction and retirement on a fake device.
#include "fixture.h"

static int no_mem, reds, transitions;
static enum { PLACED, MISSING, SHORT, UNALIGNED } placement;
static void *try_alloc(size_t n) { return no_mem ? NULL : malloc(n); }
#define malloc(n) try_alloc(n)
// Count attempts to report a limit even when the logger would collapse repeats.
#undef VRED_ONCE
#define VRED_ONCE(...) (reds++)
#undef VRED
#define VRED(...) do { assert(placement != PLACED); reds++; } while (0)
#include "vulkan/vka_tbuf.c"
#undef malloc
static int direct;   // the one that needs no copy
VkImageView vka_tbuf_direct(const tb_t *t, VkCommandBuffer cb) { return t->id == direct ? (VkImageView)1005 : VK_NULL_HANDLE; }

enum { MAXH = 64 };
#define MIB (1ull << 20)
static uint64_t frame, backing, fence = 8, done = 7;
static int format = NVN_FORMAT_R32UI;
uint64_t vka_frame(void) { return frame; }
uint64_t vka_rp_sub(void) { return frame; }
uint64_t vka_fence_last(void) { return 7; }
uint64_t vka_rp_fence(void) { return fence; }
uint64_t vka_done(void) { return done; }
int vka_ub_overlaps(uint64_t addr, uint64_t len) { return 0; }
static int plain;   // an ID given to an ordinary texture
int vka_tex_id_is_buffer(int id) { return id > 0 && id != plain; }
int vka_tex_id_components(int id, VkFormat vk, VkComponentMapping *m) { *m = (VkComponentMapping){0}; return 1; }
int vka_tex_id_buffer(int id, uint64_t *addr, uint32_t *elems, int *fmt) {
    *addr = 0x10000ull * id;
    *elems = id == 20 ? 16384 + 5 : id == 21 ? 2 * 16384 : id == 22 || id == 23 ? 5u << 20 : 16u * id;
    *fmt = backing && id == 1 ? NVN_FORMAT_R32I : format;
    return id > 0;
}
int vka_fmt_of(int nf, vka_fmt *f) {
    VkFormat fmt = nf == NVN_FORMAT_R32UI ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SINT;
    *f = (vka_fmt){.vk=fmt, .view=fmt, .bpb=4, .bw=1, .bh=1, .kind=nf == NVN_FORMAT_R32UI ? 1 : 2};
    return 1;
}
static uint32_t page[32], copied[MAXH][32];
uint64_t vka_buffer_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, uint64_t *p) {
    if (backing && a == 0x20000) a = backing;
    *b = a == backing ? (VkBuffer)page : (VkBuffer)(uintptr_t)1;
    *o = placement == UNALIGNED ? 2 : 0;
    if (p) *p = a;
    return placement == MISSING ? 0 : placement == SHORT ? n - 4 : n;
}
void vka_mem_describe(uint64_t a, char *out, size_t n) { assert(placement == MISSING || placement == SHORT); *out = 0; }
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) { return 0; }
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) { assert(cb); }

static uintptr_t made; static uint64_t size_of[MAXH], held, short_by, spare_mib, after_fence; static int gone[MAXH], binds, no_mem;
static VkResult create_image(VkDevice d, const VkImageCreateInfo *c, const VkAllocationCallbacks *a, VkImage *o) {
    made++; assert(made < MAXH); size_of[made] = c->extent.width / 16 * MIB - short_by; *o = (VkImage)made; return VK_SUCCESS;
}
static void requirements(VkDevice d, VkImage i, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){size_of[(uintptr_t)i], 4096, 1}; }
static VkResult create_view(VkDevice d, const VkImageViewCreateInfo *c, const VkAllocationCallbacks *a, VkImageView *o) { *o = (VkImageView)c->image; return VK_SUCCESS; }
static void check_destroy_view(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) { assert(!gone[(uintptr_t)v]); }
static void destroy_image(VkDevice d, VkImage i, const VkAllocationCallbacks *a) { assert(!gone[(uintptr_t)i]); gone[(uintptr_t)i] = 1; }
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags t, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb, const VkBufferMemoryBarrier *b,
                    uint32_t ni, const VkImageMemoryBarrier *i) { transitions += ni; }
static int clears;
static void clear(VkCommandBuffer cb, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r) { assert(!v->uint32[0]); clears++; }
static uint32_t pending[32];
static void copy(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) {
    if (b != (VkBuffer)page) return;
    assert(n == 1 && !r->bufferOffset && r->imageExtent.width <= 32);
    memcpy(done + 1 < fence ? pending : copied[(uintptr_t)i], page, r->imageExtent.width * sizeof *page);
}
// The shared image memory as its callers see it (vka_imgmem.c): memory of the kind made from the game's storage, given back after vkDestroyImage. An image's memory is
// a run of 256-byte units in a block, or (spare_mib) an allocation of its own that held another image before and is larger than asked
static uint64_t holds_of(const vka_imem *m) { return m->blk ? m->units * 256ull : m->size; }
VkResult vka_imem_bind_kind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, int kind, vka_imem *m) {
    memset(m, 0, sizeof *m); assert(!type && !kind && mr->size == size_of[(uintptr_t)img]);
    m->dm = (VkDeviceMemory)img; m->size = mr->size; binds++;
    if (spare_mib) { m->size = spare_mib * MIB; spare_mib = 0; } else { m->blk = &binds; m->units = (uint32_t)((mr->size + 255) / 256); }
    held += holds_of(m); return VK_SUCCESS;
}
void vka_imem_free(vka_imem *m) { if (!m->dm) return; assert(gone[(uintptr_t)m->dm]); held -= holds_of(m); memset(m, 0, sizeof *m); }
// vka_after: the work waits until the GPU is done (gpu_done)
static struct { void (*fn)(void *); void *arg; } after[MAXH]; static int nafter;
void vka_after(uint64_t fence, void (*fn)(void *), void *arg) { assert(nafter < MAXH); after_fence = fence; after[nafter].fn = fn; after[nafter++].arg = arg; }
static void gpu_done(void) { for (int i = 0; i < nafter; i++) after[i].fn(after[i].arg); nafter = 0; }

static void numeric(void) {
    tb_t tex;
    assert(tb_of(7, 0, &tex));
    frame = 9;
    int dims[] = {1, 1 | DMSH_VK_DIM_UINT, 1 | DMSH_VK_DIM_SINT};
    assert(vka_tbuf_pending(7, 1));
    g_i[0] = (timg){.addr=tex.addr, .elems=tex.elems, .format=tex.format,
                    .is2d=1, .copied_sub=vka_rp_sub(), .v=(VkImageView)(uintptr_t)3};
    g_ir[0] = (img_source){tex.addr, tex.addr + tex.bytes};
    img_link(0);
    g_ni = 1;
    for (unsigned i = 0; i < sizeof dims / sizeof *dims; i++) {
        VkFormat fmt;
        assert(!vka_tbuf_pending(7, dims[i]));
        assert(vka_tbuf_image_view_format(7, dims[i], &fmt) == g_i[0].v && fmt == VK_FORMAT_R32_UINT);
    }
    assert(vka_tbuf_pending(7, 0));
    vka_tbuf_wrote(tex.addr + tex.bytes, 4); assert(!vka_tbuf_pending(7, 1));
    vka_tbuf_wrote(tex.addr + 4, 4); assert(vka_tbuf_pending(7, dims[1]));
    format = NVN_FORMAT_R32I; assert(vka_tbuf_image_view_format(7, dims[1], NULL) == g_i[0].v);   // (signed words are read as unsigned ones, unless the shader names them)
    assert(!vka_tbuf_image_view_format(7, dims[1] | DMSH_VK_DIM_SINT, NULL));
}

static timg *img_of(int id) { tb_t t; tb_of(id, 0, &t); return img_find(&t, 1); }
static void read_tex(int id) {   // as a draw: the copy when one is pending, then the view
    if (vka_tbuf_pending(id, 1)) vka_tbuf_refresh(id, 1, (VkCommandBuffer)(uintptr_t)1);
    const timg *x = img_of(id); assert(x && vka_tbuf_image_view_format(id, 1, NULL) == (VkImageView)x->img);
}
static void no_image(int id) {   // a draw of a texture that gets no image: nothing is made, and its slot reads nothing
    uintptr_t was = made;
    if (vka_tbuf_pending(id, 1)) vka_tbuf_refresh(id, 1, (VkCommandBuffer)(uintptr_t)1);
    assert(!vka_tbuf_image_view_format(id, 1, NULL) && !img_of(id) && made == was);
}
static void holds(const char *ids, uint64_t mib) {   // the list is these textures' images, each found by the hash, and the byte total is what their memory holds
    uint64_t sum = 0;
    assert(g_ni == (int)strlen(ids));
    for (int i = 0; i < g_ni; i++) { const timg *x = img_of(ids[i] - '0'); assert(x); sum += holds_of(&x->m); }
    assert(sum == mib * MIB && g_ibytes == sum);
}
static void device(void) {
    V.props.limits.maxImageDimension1D = V.props.limits.maxImageDimension2D = 16384;
    vk = (vka_fns){.vkCreateImage=create_image, .vkGetImageMemoryRequirements=requirements, .vkCreateImageView=create_view,
        .vkDestroyImageView=check_destroy_view, .vkDestroyImage=destroy_image, .vkCmdPipelineBarrier=barrier, .vkCmdClearColorImage=clear, .vkCmdCopyBufferToImage=copy};
}
static void pool_lifetime(void) {
    device();
    frame = 100;
    vka_tbuf_pool_read(1);
    VkImageView view = vka_tbuf_pool_view(1, (VkCommandBuffer)1, frame, 0);
    assert(view && view == img_of(1)->v);
    // Presentation can run ahead while a replay still uses the pool set.
    vka_tbuf_frame(frame = 500);
    gpu_done();
    assert(!gone[(uintptr_t)view] && img_of(1)->v == view);
    // The next prepare marks the ID dirty and retracts the idle view.
    assert(vka_tbuf_pool_id(0) == 1);
    assert(!vka_tbuf_pool_view(1, (VkCommandBuffer)1, frame, 0));
    vka_tbuf_frame(frame = 600);
    gpu_done();
    assert(gone[(uintptr_t)view] && !held);
}
static void virtual_copy(void) {
    device();
    frame = 10;
    backing = 0x50000;
    page[1] = 0x40000000;
    read_tex(1);
    VkCommandBuffer cb = (VkCommandBuffer)1;
    vka_tbuf_pool_read(2);   // virtual address 0x20000
    uintptr_t v = (uintptr_t)vka_tbuf_pool_view(2, cb, frame, 0);
    assert(v && copied[v][1] == page[1]);
    vka_tbuf_wrote(backing + sizeof page, 4);
    assert(!vka_tbuf_pool_stale());
    // A storage buffer writes one word through the physical mapping.
    page[1] = 7;
    vka_tbuf_wrote(backing + 4, 4);
    vka_tbuf_pool_refresh(cb);
    if (copied[v][1] != page[1]) fprintf(stderr, "buffer copy reads %#x instead of %u\n", copied[v][1], page[1]);
    assert(copied[v][1] == 7);
    // The cache moves the image, then the game remaps its source.
    assert(img_drop(0));
    gpu_done();
    page[1] = 9;
    vka_tbuf_wrote(backing + 4, 4);
    vka_tbuf_pool_refresh(cb);
    assert(copied[v][1] == 9);
    frame++;
    backing = 0x10000;
    assert((uintptr_t)vka_tbuf_pool_view(2, cb, frame, 0) == v);
    vka_tbuf_wrote(0x50004, 4);
    assert(!vka_tbuf_pool_stale());
    // A shorter signed view of the same physical page sees the write too.
    vka_tbuf_pool_read(1);
    uintptr_t other = (uintptr_t)vka_tbuf_pool_view(1, cb, frame, 0);
    assert(other && other != v && copied[other][1] == 9);
    page[1] = 11;
    vka_tbuf_wrote(backing + 4, 4);
    vka_tbuf_pool_refresh(cb);
    assert(copied[v][1] == 11 && copied[other][1] == 11);
}
static void returning_copy(void) {
    device();
    frame = 1;
    backing = 0x50000;
    VkCommandBuffer cb = (VkCommandBuffer)1;
    page[1] = 0x40000000;
    vka_tbuf_pool_read(2);
    uintptr_t view = (uintptr_t)vka_tbuf_pool_view(2, cb, 1, 0);
    assert(view && copied[view][1] == page[1]);
    frame += POOL_IDLE + 1;
    assert(!vka_tbuf_pool_view(2, cb, 2, 8) && !vka_tbuf_pool_id(0));
    assert(img_of(2));   // out of the pool, still in the image cache
    // The read at fence 30 reported this ID. Readers at 31 and 32 can still
    // run and will see whatever is put in the descriptor now, before copy 33.
    frame++;
    done = 30; fence = 33;
    page[1] = 4;
    vka_tbuf_pool_read(2);
    uintptr_t early = (uintptr_t)vka_tbuf_pool_view(2, cb, 3, 32);
    assert(pending[1] == 4);
    if (early) fprintf(stderr, "earlier dispatch reads %#x before the new copy\n", copied[early][1]);
    assert(!early);
    frame++;
    done = 32; fence = 34;
    memcpy(copied[view], pending, sizeof pending);  // copy 33 runs before the dispatch at 33
    page[1] = 5;
    assert((uintptr_t)vka_tbuf_pool_view(2, cb, 4, 33) == view);
    assert(copied[view][1] == 4 && pending[1] == 5);
}
static void lost_backing(void) {
    device();
    frame = 1;
    backing = 0x50000;
    VkCommandBuffer cb = (VkCommandBuffer)1;
    vka_tbuf_pool_read(2);
    page[1] = 0x40000000;
    uintptr_t view = (uintptr_t)vka_tbuf_pool_view(2, cb, frame, 0);
    assert(view && copied[view][1] == page[1]);
    int stale = 0;
    for (int error = MISSING; error <= UNALIGNED; error++) {
        placement = error;
        frame++; done = fence++;
        page[1] = 2 + error;
        uintptr_t old = (uintptr_t)vka_tbuf_pool_view(2, cb, frame, done);
        assert(reds == error);
        if (old) fprintf(stderr, "placement error %d, unbound buffer still reads %#x\n", error, copied[old][1]);
        stale += !!old + !!vka_tbuf_image_view(2, 1);
        placement = PLACED;
        frame++; fence++;
        // The failed submission can still read the pool. The replacement
        // becomes available when that submission finishes.
        assert(!vka_tbuf_pool_view(2, cb, frame, fence - 1));
        done = fence - 1;
        memcpy(copied[view], pending, sizeof pending);
        frame++; fence++;
        assert((uintptr_t)vka_tbuf_pool_view(2, cb, frame, fence - 1) == view);
        assert(copied[view][1] == page[1] && transitions == 1);
    }
    assert(!stale);
}
static void limits(void) {
    device();
    for (int k = 1; k <= 5; k++) { frame = 1000 + (unsigned)k; read_tex(k); }   // five images, read in frames 1001 to 1005
    holds("12345", 15); assert(binds == 5 && held == 15 * MIB);
    // no memory for the record its destruction waits in: the image stays
    no_mem = 1; img_drop(1); no_mem = 0;
    holds("12345", 15); assert(img_of(2) == &g_i[1] && !nafter && held == 15 * MIB);
    // dropped: the last image takes the slot, and the hash still finds each one
    img_drop(1);
    holds("1345", 13); assert(!img_of(2) && img_of(1) == &g_i[0] && img_of(5) == &g_i[1] && img_of(3) == &g_i[2] && img_of(4) == &g_i[3]);
    assert(held == 15 * MIB); gpu_done(); assert(held == 13 * MIB);   // its memory goes back once the GPU is done, after its image
    // a GPU write into the moved image's memory marks it at its new slot
    vka_tbuf_wrote(0x50000 + 8, 4);
    assert(g_i[1].dirty && !g_i[0].dirty && !g_i[2].dirty && !g_i[3].dirty && vka_tbuf_pending(5, 1));
    // the limit by count, lowered live: the longest unread goes (texture 1, read in frame 1001), and the next one for a new image (texture 3)
    set_number("DM_VK_TBUF_IMAGES", 3); frame = 1006; read_tex(5);
    holds("345", 12);
    frame = 1007; read_tex(6);
    holds("456", 15); gpu_done(); assert(held == 15 * MIB);
    // over the count none read in this frame goes: with the list full of them a new image is not made (one line in the log)
    read_tex(4); read_tex(5); no_image(7);
    holds("456", 15); assert(reds == 1);
    // in the next frame the list is full of images read in the frame before: the new image is made and one of those goes (texture 4), so a frame can read as many
    // images as the list holds, all at new addresses
    frame = 1008; read_tex(7);
    holds("567", 18); assert(reds == 1);
    read_tex(5); read_tex(6); no_image(4);   // (and again none read in this frame)
    holds("567", 18); assert(reds == 2);
    frame = 1009; read_tex(5); read_tex(7); frame = 1010; read_tex(7);   // (texture 6 is now the longest unread, then 5)
    // the limit by bytes, 16 MiB, lowered live: the longest unread goes (texture 6)
    set_number("DM_VK_TBUF_IMAGES", NIMG); set_number("DM_VK_TBUF_IMAGES_MB", 16); frame = 1020; read_tex(1);
    holds("157", 13);
    // counted as what the memory holds, not as what was asked: 3 MiB less 100 bytes asked would fit, the 4 MiB allocation handed back does not (texture 5 goes)
    short_by = 100; spare_mib = 4; read_tex(3);
    holds("137", 12);
    // over the limit in bytes the images in use stay and the new one is made (one line in the log)
    read_tex(7); read_tex(8);
    holds("1378", 20); assert(reds == 3);
    frame = 1021; read_tex(9);
    holds("13789", 29); assert(reds == 4);
    frame = 1022; read_tex(2);   // two frames on they go, the longest unread first, until the limit holds
    holds("239", 15); assert(reds == 4);
    gpu_done(); assert(held == 15 * MIB && after_fence == 8);   // (destroyed after the submission being recorded: the last fence reserved + 1)
    // as a frame begins, with no image made or read: over a limit lowered live the longest unread go, then the ones not read for IDLE frames, every 60 frames
    uintptr_t was = made; set_number("DM_VK_TBUF_IMAGES_MB", 4);
    no_mem = 1; vka_tbuf_frame(frame = 1100); no_mem = 0; holds("239", 15);   // (no memory for a record: nothing goes, and the sweep ends)
    vka_tbuf_frame(frame = 1160); holds("2", 2);
    vka_tbuf_frame(frame = 1219); holds("2", 2);
    vka_tbuf_frame(frame = 1322); holds("2", 2);   // (read in frame 1022: 300 frames ago, not more)
    vka_tbuf_frame(frame = 1382); holds("", 0);
    gpu_done(); assert(!held && made == was && binds == (int)made);
    // a search that found none to go over the bytes (both were read in this frame or the one before) does not end the one over the count in the same frame
    set_number("DM_VK_TBUF_IMAGES", 2); set_number("DM_VK_TBUF_IMAGES_MB", 2); frame = 1400; read_tex(1); frame = 1401; read_tex(2);
    holds("12", 3); assert(reds == 5);
    read_tex(3);
    holds("23", 5); assert(reds == 6);
    gpu_done(); assert(held == 5 * MIB && binds == (int)made);
}

static void last_row(void) {   // it goes on past the end of a list of several rows: 0 there, cleared once
    device(); frame = 1; read_tex(3); read_tex(21); assert(!clears);
    read_tex(20); assert(clears == 1); frame++; read_tex(20); assert(clears == 1);
}
static void slots(void) {   // which buffer textures get an image in their slot of the pool, and how much is copied a submission
    VkCommandBuffer cb = (VkCommandBuffer)1; device(); frame = 1;
    assert(!vka_tbuf_pool_view(5, cb, 1, 0) && !vka_tbuf_pool_id(0) && !made);   // nobody read it: the null view stays
    direct = 5; assert(vka_tbuf_pool_view(5, cb, 1, 0) == (VkImageView)1005 && !made); direct = 0;
    vka_tbuf_pool_read(22); vka_tbuf_pool_read(23); vka_tbuf_pool_read(22);
    assert(vka_tbuf_pool_id(0) == 22 && vka_tbuf_pool_id(1) == 23 && !vka_tbuf_pool_id(2));
    assert(vka_tbuf_pool_view(22, cb, 1, 0) && !vka_tbuf_pool_view(23, cb, 1, 0));   // 20 MiB each: the second is over the submission's share
    frame++; assert(vka_tbuf_pool_view(23, cb, 2, 0));
    plain = 22; assert(vka_tbuf_pool_id(0) == 23 && !vka_tbuf_pool_id(1)); plain = 0;
    for (int i = 100; i < 100 + POOL_IDS + 3; i++) vka_tbuf_pool_read(i);
    assert(vka_tbuf_pool_id(POOL_IDS - 1) && !vka_tbuf_pool_id(POOL_IDS));
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "numeric")) numeric();
    else if (!strcmp(argv[1], "pool")) pool_lifetime();
    else if (!strcmp(argv[1], "virtual_copy")) virtual_copy();
    else if (!strcmp(argv[1], "returning_copy")) returning_copy();
    else if (!strcmp(argv[1], "lost_backing")) lost_backing();
    else if (!strcmp(argv[1], "limits")) limits();
    else if (!strcmp(argv[1], "last_row")) last_row();
    else if (!strcmp(argv[1], "slots")) slots();
    else abort();
}
