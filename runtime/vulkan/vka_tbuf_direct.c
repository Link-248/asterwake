// Buffer textures read as 2D images, straight from guest memory. The translator reads a 1D fetch at (x & 0x3FFF, x >> 14), which is where a linear image of 16384-texel rows
// has texel x of a buffer: such an image bound to the placed memory at the buffer texture's address is the buffer texture. Nothing is copied, a shader reads what the memory
// holds when it runs, and every registered ID can have one. vka_tbuf.c copies the ones this cannot take (texels that do not divide 64 bytes, a list in several pieces of a virtual pool).
//
// An image starts at a multiple of 64 bytes and ends with a whole row; a list does neither. Readers through the pool take both from a table (vka_spv_poollist.c): the image then
// begins up to 63 bytes before the list. Without that most lists of a frame were copied, and a copied list is zeros to the first frame that reads it: Stellar Blade writes a new
// list of particle counters to reset each frame, and lost the resets of every frame whose list was not at a multiple of 64 (hundreds of particles drawn from lists of 64).
//
// The pool of texture handles needs this most. Unreal Engine 5 names thousands of lists that way, many of them new each frame. Copies had to wait until a shader reported the
// read, and held 256 lists: the first reads and every list past those were zeros (Stellar Blade goes over 256 two seconds in).
#if defined(__ANDROID__)
#include "vka_mem_parts.h"
#include "vka_tbuf_parts.h"
#include "vka_spvpatch.h"

typedef struct { VkDeviceMemory mem; VkDeviceSize off, room; uint64_t physical, serial; } place_t;   // serial: the segment's, never used again
typedef struct { int id, format, refused, whole, lost /* no place when its slot was written */; uint32_t elems, start, segments; uint64_t addr, bytes, pages; VkComponentMapping order; place_t at; VkImage img; VkImageView v; } direct_t;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static direct_t **g_by_id, **g_all; static int g_n, g_cap;   // (g_mu held) one entry an ID, kept for its next registration

static int turnip(void) { return V.driver_id == VK_DRIVER_ID_MESA_TURNIP; }
int vka_tbuf_direct_on(void) {   // (no other driver gets such an image, so its shaders stay as they are)
    static int v = -1;
    if (v < 0) v = VKA_ENV("DM_VK_TBUF_DIRECT", turnip()) != 0;
    return v;
}
static int placed(uint64_t addr, uint64_t bytes, place_t *p) {
    VkBuffer b; VkDeviceSize o; uint64_t at;
    if (vka_buffer_run(addr, bytes, &b, &o, &at) < bytes) return 0;
    pthread_rwlock_rdlock(&g_rw);
    int i = sg_find((uintptr_t)at), ok = i >= 0 && at + bytes <= g_sg[i].hi;
    if (ok) {
        const seg_t *s = &g_sg[i]; uint64_t size = s->hi - s->lo + s->head; if (size < s->allocation) size = s->allocation;
        *p = (place_t){s->mem, at - s->lo + s->head, 0, at, s->serial}; p->room = size - p->off;
        if (s->fd_alias && !turnip()) ok = 0;   // (exported memory: Vulkan wants the image made for it)
    }
    pthread_rwlock_unlock(&g_rw);
    return ok;
}
static void view_gone(void *v) { vk.vkDestroyImageView(V.dev, (VkImageView)v, NULL); }
static void image_gone(void *i) { vk.vkDestroyImage(V.dev, (VkImage)i, NULL); }
static void drop(direct_t *e) {   // (the part being recorded may read it)
    uint64_t f = vka_fence_last() + 1;
    if (e->v) vka_after(f, view_gone, (void *)e->v);
    if (e->img) vka_after(f, image_gone, (void *)e->img);
    e->v = VK_NULL_HANDLE; e->img = VK_NULL_HANDLE;
}
// Its place is the one the image was made for. The generations say when nothing can have moved: a segment destroyed, or a page of a virtual pool mapped elsewhere
static int stands(direct_t *e, uint32_t segments, uint64_t pages) {
    if (e->segments == segments && (e->pages == pages || e->addr == e->at.physical)) return 1;
    place_t p;
    if (!placed(e->addr, e->bytes, &p) || p.serial != e->at.serial || p.physical != e->at.physical) return 0;
    e->segments = segments; e->pages = pages; return 1;
}
// The image's one layout change. It waits for nothing: the memory's own writes are ordered by the game's barriers, as for a buffer (a full barrier for each of the hundreds
// of lists a game names in a frame would cost milliseconds)
static void to_general(VkCommandBuffer cb, VkImage img) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT, .oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
static int device_reads(const tb_t *t, uint32_t w, uint32_t h, VkImageCreateFlags flags) {
    VkImageFormatProperties p;
    return !vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, t->f.vk, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT, flags, &p) && w <= p.maxExtent.width && h <= p.maxExtent.height;
}
enum { ALIGN = 64 };   // what Adreno wants of a linear image; a device that wants more takes the lists that lie so
static int make(direct_t *e, const tb_t *t) {
    // A read past a list's end gives 0, which the image's size sees to, except in the last row of a list of several rows: there it would read what lies behind the list, or a page
    // that is not mapped (Stellar Blade: 76 GPU page faults, up to 53 KiB past the end of its pools). Readers of the table stop at the length, the others get a copy
    uint32_t before = e->at.off % ALIGN; e->start = before / t->f.bpb; e->whole = !before && (t->elems <= TBUF_ROW || !(t->elems % TBUF_ROW));
    if (!e->whole && (!vka_list_word || before % t->f.bpb || t->elems >= VKA_NO_LIST >> 6)) return 0;
    uint32_t n = e->start + t->elems, w = n < TBUF_ROW ? n : TBUF_ROW, h = (n + TBUF_ROW - 1) / TBUF_ROW;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = t->f.vk != t->f.view ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0, .imageType = VK_IMAGE_TYPE_2D, .format = t->f.vk,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_LINEAR, .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED};   // (its first layout change keeps the bytes)
    if (!device_reads(t, w, h, ci.flags) || vk.vkCreateImage(V.dev, &ci, NULL, &e->img)) { e->img = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, e->img, &mr);
    VkSubresourceLayout l; vk.vkGetImageSubresourceLayout(V.dev, e->img, &(VkImageSubresource){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}, &l);
    // Turnip asks for the memory of four whole rows, room its attachments need: a list near the end of its pool has less behind it, and a texel read takes none of it
    uint64_t need = turnip() ? before + t->bytes : mr.size; VkDeviceSize at = e->at.off - before;
    int fits = V.guest_type < 32 && mr.memoryTypeBits >> V.guest_type & 1 && !(at % mr.alignment) && !l.offset && (h == 1 || l.rowPitch == (VkDeviceSize)TBUF_ROW * t->f.bpb) && need <= e->at.room + before;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = e->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = t->f.view, .components = t->order, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (fits && !vk.vkBindImageMemory(V.dev, e->img, e->at.mem, at) && !vk.vkCreateImageView(V.dev, &vi, NULL, &e->v)) return 1;
    static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8)
        VLOGQ(tex, "buffer texture ID %d (%u elements of format %#x, %#llx in its memory, %#llx bytes behind it): not read in place (alignment %#llx, size %#llx, row %#llx, types %#x): copied",
              t->id, t->elems, t->format, (unsigned long long)e->at.off, (unsigned long long)e->at.room, (unsigned long long)mr.alignment, (unsigned long long)mr.size, (unsigned long long)l.rowPitch, mr.memoryTypeBits);
    vk.vkDestroyImage(V.dev, e->img, NULL); e->img = VK_NULL_HANDLE; e->v = VK_NULL_HANDLE;
    return 0;
}
static direct_t *entry(int id) {
    if (!g_by_id && !(g_by_id = calloc(1u << 20, sizeof *g_by_id))) return NULL;
    if (g_by_id[id]) return g_by_id[id];
    if (g_n == g_cap) { int c = g_cap ? 2 * g_cap : 1024; direct_t **a = realloc(g_all, (size_t)c * sizeof *a); if (!a) return NULL; g_all = a; g_cap = c; }
    direct_t *e = calloc(1, sizeof *e); if (!e) return NULL;
    e->id = id; g_all[g_n++] = e; return g_by_id[id] = e;
}
VkImageView vka_tbuf_direct(const tb_t *t, VkCommandBuffer cb) {
    if (!vka_tbuf_direct_on() || t->id <= 0 || t->id >= 1 << 20) return VK_NULL_HANDLE;
    uint32_t segments = atomic_load(&vka_seg_gen); uint64_t pages = nvn_sparse_gen();   // (before the lookups: a change meanwhile is seen at the next one)
    pthread_mutex_lock(&g_mu);
    direct_t *e = cb ? entry(t->id) : g_by_id ? g_by_id[t->id] : NULL; VkImageView v = VK_NULL_HANDLE; place_t p;
    int same = e && e->addr == t->addr && e->elems == t->elems && e->format == t->format && vka_tbuf_order_same(&e->order, &t->order);
    if (same && e->v && stands(e, segments, pages)) v = e->v;
    else if (e && cb) { drop(e); if (!same) e->addr = 0; }   // (the ID names another list now, or this one moved: it may have no place, and a copy must not be read with the old start)
    const int there = !v && e && cb && placed(t->addr, t->bytes, &p);
    if (!v && e && cb && !there) { e->addr = t->addr; e->bytes = t->bytes; e->elems = 0; }   // (elems: this is no image's, nor a refusal's)
    if (!v && e && cb) e->lost = !there;
    if (there && !(same && e->refused && p.serial == e->at.serial && p.physical == e->at.physical)) {
        e->addr = t->addr; e->bytes = t->bytes; e->elems = t->elems; e->format = t->format; e->order = t->order; e->segments = segments; e->pages = pages; e->at = p;
        e->refused = !make(e, t);
        if (!e->refused) {
            to_general(cb, e->img); v = e->v;
            static int noted; if (!noted++) VLOGQ(tex, "buffer textures: read as images straight from guest memory (first: texture ID %d, %u elements, VkFormat %d; DM_VK_TBUF_DIRECT)", t->id, t->elems, t->f.vk);
        }
    }
    if (v && !cb && !e->whole) v = VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_mu);
    return v;
}
uint32_t vka_tbuf_list_word(int id) {   // for ID id's slot as it is now: the list's length << 6 | its start, in texels. One too long for the word is whole (make), so its image's own bounds do
    pthread_mutex_lock(&g_mu); const direct_t *e = g_by_id ? g_by_id[id] : NULL; uint32_t r = e && e->v && e->elems < VKA_NO_LIST >> 6 ? e->elems << 6 | e->start : VKA_NO_LIST; pthread_mutex_unlock(&g_mu);
    return r;
}
// ID id's slot names an image over guest memory
int vka_tbuf_is_direct(int id) {
    if (id <= 0 || id >= 1 << 20) return 0;
    pthread_mutex_lock(&g_mu); int r = g_by_id && g_by_id[id] && g_by_id[id]->v; pthread_mutex_unlock(&g_mu);
    return r;
}
// As a submission begins: the next ID (up to max of them) whose image's memory went, moved or is back, so that its slot is written again. An image of memory that went or moved goes.
// 0 = none more
int vka_tbuf_direct_moved(int *ids, int max) {
    static uint64_t seen, seen_pages; static int at;
    uint32_t segments = atomic_load(&vka_seg_gen); uint64_t pages = nvn_sparse_gen(), memory = vka_mem_gen() + segments; int n = 0;   // (vka_mem_gen: memory that came. A segment leaves its table before segments counts it)
    if (memory == seen && pages == seen_pages && !at) return 0;
    pthread_mutex_lock(&g_mu);
    if (!at) { seen = memory; seen_pages = pages; }
    for (; at < g_n && n < max; at++) {
        direct_t *e = g_all[at]; place_t p;
        if (e->v ? stands(e, segments, pages) : !e->lost || !placed(e->addr, e->bytes, &p)) continue;
        e->lost = 0; drop(e); ids[n++] = e->id;   // (its slot's next writing sets lost where there is no place)
    }
    if (at == g_n) at = 0;
    pthread_mutex_unlock(&g_mu);
    return n;
}
#endif
