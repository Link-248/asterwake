// Textures, one part: the descriptor tables, one slot for each texture and sampler of the game's pools
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
uint64_t vka_frame(void);
// Observation owns no image references. All data except the fast gate is under g_tmu.
_Atomic int vka_atlas_active;
static void atlas_capture(unsigned k);
static void atlas_feedback(unsigned k, const uint32_t *bits);
static _Atomic uint8_t *g_tisbuf;                   // per texture ID: registered as a buffer texture (vka_tex_id_is_buffer)
// An image a pool slot named, let go (its texture finalized, or evicted): the parts on the GPU and those recorded until that slot is written again read it through the
// slot when they run, and nothing records which. It is destroyed (DM_VK_POOL_SWAP_LATE, default 1) ZOMB_FRAMES frames later, or once the slot write that waits for a new image's
// first content is done (slot_late_locked, zomb_poll_locked); it is out of the maps and the live list at once, so nothing uploads to it or shares it meanwhile.
// On NVN a finalized texture's descriptor in the pool still reads its storage. Caller holds g_tmu; 1 = kept
enum { ZOMB_FRAMES = 3, LATE_FRAMES = 4 };
uint64_t vka_frame(void);

// ---------- Descriptor tables ----------
// One update-after-bind set: binding 0 the texture pool (sampled images, up to 2^20), 1 the sampler pool (vka_samptable.h), 2 images (storage). A registration writes its slot at the next
// submission. Nothing draws yet, so no command buffer holds the set while it is written
samp_par *g_sreg;
int g_nsreg;
int *g_sdirty;
int g_nsd, g_sdcap;
uint8_t *g_sdflag;
static VkDescriptorSetLayout g_dsl;
static VkDescriptorPool g_dpool;
VkDescriptorSet g_set;
uint32_t g_ntex_slots, g_nsamp_slots, g_nimg_slots;
typedef struct { samp_par p; VkSampler s; int legacy; } samp_ent;
static samp_ent *g_samp;
static int g_nsamp, g_nsamp_legacy;
int vka_samp_filter;   // set once at device initialization for direct and bindless samplers
VkSampler *g_sres;
int g_nsres;   // the sampler of each registered ID, found once per registration (sampler_of searches every distinct sampler)
VkImageView g_null_view;
static _Atomic int g_pfb = -1;   // -1 not decided; 0 off; 1 on (the bitmap and the ring made)
static vka_span g_pfb_map, g_pfb_ring;
static VkResult bitmap_layout(VkDevice dev, PFN_vkCreateDescriptorSetLayout create, VkDescriptorSetLayout *out) {
    VkDescriptorSetLayoutBinding fb = {VKA_POOL_FB_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, NULL};
    VkDescriptorSetLayoutCreateInfo fli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &fb};
    return create(dev, &fli, NULL, out);
}
static VkDescriptorSetLayout g_pfb_dsl;
static VkDescriptorPool g_pfb_dpool;
static VkDescriptorSet g_pfb_set;   // the bitmap's set (made in bindless_init)
static struct { uint64_t fence, frame; uint32_t n; int busy, tag; } g_pfb_r[PFB_RING];   // (under g_tmu)
static _Atomic int g_pfb_any;   // the submission being recorded has a draw or dispatch that reads the pool
uint8_t *g_pfb_st;   // (under g_tmu) per texture ID: PFB_WANT, PFB_NULL (its slot was last written with the null view)
static uint64_t g_pfb_nrb, g_pfb_skip, g_pfb_hits, g_pfb_wants, g_pfb_made, g_pfb_made_b, g_pfb_again, g_pfb_logged;   // (under g_tmu)
uint64_t vka_n_ahead;   // (under g_tmu) DM_VK_TEX_AHEAD: images made
static uint64_t g_ahead_read, g_ahead_b, g_ahead_prep, g_ahead_unread;   // (under g_tmu) block-compressed textures read through the pool for the first time, made so or not; bytes made; bytes of this prepare; bytes made and not used yet, as this prepare found them
static uint64_t g_np_named;   // (under g_tmu) of those, slots named when an image of their storage was made (vka_tex_null_flush)
static uint64_t g_pool_share_once;   // (under g_tmu) left out: drawn in one frame only (storage_has_image, DM_VK_POOL_SHARE_REDRAWN)
static uint64_t g_pool_share_old;   // (under g_tmu) GPU-drawn images of a slot's storage and shape left out: last drawn too long ago (storage_has_image)
static uint64_t g_pool_share;   // (under g_tmu) slots named with the live image of their storage and shape although their serial had none (storage_has_image)
int pfb_avail(void) {
    int v = atomic_load(&g_pfb);
    if (v >= 0) return v;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    if ((v = atomic_load(&g_pfb)) >= 0) { pthread_mutex_unlock(&mu); return v; }
    v = VKA_ENV("DM_VK_POOL_FB", 1) != 0 && V.dev && V.uab;
    if (v && !V.fstores) { VRED("texture pool reads: the device has no fragmentStoresAndAtomics: pool reads are not reported (a texture read only through the pool is not made)"); v = 0; }
    if (v) {
        VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12}; vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
        if (p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers <= DMSH_VK_STAGE_BINDINGS || p12.maxDescriptorSetUpdateAfterBindStorageBuffers <= DMSH_VK_STAGE_BINDINGS) {
            VRED("texture pool reads: %u / %u update-after-bind storage buffers a stage / a layout leave no room beside set 0's: pool reads are not reported",
                 p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers, p12.maxDescriptorSetUpdateAfterBindStorageBuffers); v = 0; }
        else if (V.props.limits.maxBoundDescriptorSets <= VKA_POOL_FB_SET) { VRED("texture pool reads: %u descriptor sets a pipeline: no room for the bitmap's set; pool reads are not reported", V.props.limits.maxBoundDescriptorSets); v = 0; }
    }
    if (v) {
        VkDeviceSize al = V.sb_align > 256 ? V.sb_align : 256;
        uint8_t *st = calloc(1u << 20, 1);
        if (!st || !vka_static(PFB_BYTES, al, &g_pfb_map) || !vka_static((VkDeviceSize)PFB_BYTES * PFB_RING, al, &g_pfb_ring)) { free(st); VRED("texture pool reads: no memory for the bitmap: not reported"); v = 0; }
        else {
            memset(g_pfb_map.ptr, 0, PFB_BYTES); memset(g_pfb_ring.ptr, 0, (size_t)PFB_BYTES * PFB_RING); g_pfb_st = st;
            // The bitmap's set (set VKA_POOL_FB_SET of every pipeline layout), written once: made here, at device init, before any module or pipeline layout
            VkDescriptorPoolSize fps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
            VkDescriptorPoolCreateInfo fpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &fps};
            VkDescriptorSetAllocateInfo fai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1, .pSetLayouts = &g_pfb_dsl};
            VkResult r;
            if ((r = bitmap_layout(V.dev, vk.vkCreateDescriptorSetLayout, &g_pfb_dsl)) || (r = vk.vkCreateDescriptorPool(V.dev, &fpi, NULL, &g_pfb_dpool)) ||
                ((fai.descriptorPool = g_pfb_dpool), (r = vk.vkAllocateDescriptorSets(V.dev, &fai, &g_pfb_set)))) {
                VRED("texture pool reads: the bitmap's descriptor set: %d; pool reads are not reported", r); g_pfb_set = VK_NULL_HANDLE; v = 0;
            } else {
                VkDescriptorBufferInfo bi = {g_pfb_map.buf, g_pfb_map.off, PFB_BYTES};
                VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_pfb_set, .dstBinding = VKA_POOL_FB_BINDING, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
                vk.vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
            }
        }
        if (v) VLOGQ(pool, "texture pool reads: the GPU reports the texture IDs shaders read through the pool (a bitmap in descriptor set %d); their images are made when read and kept while read (DM_VK_POOL_FB=0 off)", VKA_POOL_FB_SET);
    }
    atomic_store(&g_pfb, v);
    pthread_mutex_unlock(&mu);
    return v;
}
unsigned vka_tex_pfb_flags(void) {
    if (!pfb_avail()) return 0;
    return (V.vstores ? VKA_PFB_VTX_STORES : 0u) | (VKA_ENV("DM_VK_POOL_FB_EARLY", 1) ? VKA_PFB_EARLY : 0u) | (VKA_ENV("DM_VK_POOL_FB_EARLY", 1) == 2 ? VKA_PFB_KILL : 0u) |
           (VKA_ENV("DM_VK_POOL_FB_AHEAD", 0) ? VKA_PFB_AHEAD : 0u);
}
// Pool IDs can come from shader data. Count every pool bind, even when feedback is off.
// Only the recording thread touches this high water mark. A parked reader still counts.
int g_pool_refresh, g_pool_retry;
static uint64_t g_pool_last_read;
void vka_tex_pfb_draw(void) {
    uint64_t f = vka_rp_fence();
    if (f > g_pool_last_read) g_pool_last_read = f;
    if (atomic_load_explicit(&g_pfb, memory_order_relaxed) > 0) atomic_store_explicit(&g_pfb_any, 1, memory_order_relaxed);
}
void vka_tex_pfb_commit(VkCommandBuffer cb, uint64_t fence) {
    (void)vka_tex_pfb_capture(cb, fence, 0);
}
int vka_tex_pfb_capture(VkCommandBuffer cb, uint64_t fence, int tag) {
    if (!cb || atomic_load(&g_pfb) <= 0 || !atomic_exchange(&g_pfb_any, 0)) return 0;
    pthread_mutex_lock(&g_tmu);
    uint32_t n = (uint32_t)(((uint64_t)g_ntreg + 31) / 32 * 4), k = PFB_RING; if (n > PFB_BYTES) n = PFB_BYTES;
    for (uint32_t i = 0; i < PFB_RING && k == PFB_RING; i++) if (!g_pfb_r[i].busy) k = i;
    if (!n || k == PFB_RING) { g_pfb_skip++; atomic_store(&g_pfb_any, 1); pthread_mutex_unlock(&g_tmu); return 0; }   // (every slot waiting: the bits stay for the next submission's copy)
    g_pfb_r[k].fence = fence; g_pfb_r[k].frame = vka_frame(); g_pfb_r[k].n = n; g_pfb_r[k].busy = 1; g_pfb_r[k].tag = tag;
    if (vka_atlas_on()) atlas_capture(k);
    pthread_mutex_unlock(&g_tmu);
    VkMemoryBarrier b0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b0, 0, NULL, 0, NULL);
    VkBufferCopy c = {g_pfb_map.off, g_pfb_ring.off + (VkDeviceSize)k * PFB_BYTES, n}; vk.vkCmdCopyBuffer(cb, g_pfb_map.buf, g_pfb_ring.buf, 1, &c);
    // The fill writes what the copy reads (a write-after-read hazard): without this barrier Vulkan lets the two transfers run in any order (a spec fix; Qualcomm's driver
    // reading no IDs has another cause, docs/reference/rendering.md "Texture pool reads report nothing on Qualcomm's driver")
    VkMemoryBarrier bm = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &bm, 0, NULL, 0, NULL);
    vk.vkCmdFillBuffer(cb, g_pfb_map.buf, g_pfb_map.off, PFB_BYTES, 0);
    VkMemoryBarrier b1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b1, 0, NULL, 0, NULL);
    return 1;
}
// Texture ID id was read through the pool (caller holds g_tmu)
static void pfb_hit(int id, uint64_t frame, uint64_t fence, uint64_t read_frame, uint64_t read_fence) {
    if (id <= 0 || id >= g_ntreg || (uint32_t)id >= g_ntex_slots) return;
    const treg_ent *e = &g_treg[id];
    if (!e->t.serial || e->img || (e->t.pool && e->pgen && nvn_pool_live(e->t.pool, NULL, NULL) != e->pgen)) return;   // (a storage image's ID is another table; a finalized pool's: null)
    g_pfb_hits++; if (vka_tex_id_is_buffer(id)) vka_tbuf_pool_read(id);
    smap_ent *se = map_get(e->t.serial); vka_img *im = se ? se->im : NULL;
    if (im && im->ahead_frame && !im->pfb_frame) g_ahead_read++;   // (tex_ahead: one that paid off)
    if (im) { if (im->last_frame < frame) im->last_frame = frame; if (im->last_fence < fence) im->last_fence = fence; if (im->pfb_frame < read_frame) im->pfb_frame = read_frame; }
    if (im && !(g_pfb_st[id] & PFB_NULL)) { gpu_read(im, read_frame, read_fence); return; }   // (its slot names its image)
    if (!(g_pfb_st[id] & PFB_WANT)) {
        g_pfb_st[id] |= PFB_WANT; g_pfb_wants++;
        // Its storage read ahead now: the next prepare makes the images wanted one after another, and each one's deswizzle waited for its own pages (one major fault an image
        // with a 12 GB device's memory, 2026-12-10)
        vka_fmt rf; int fits = !se && vka_fmt_of(e->t.d.format, &rf);
        if (fits && compressed(&rf)) g_ahead_read++;   // (tex_ahead: one it would have been right for)
        if (fits) src_willneed(&e->t, nvn_tex_level_offset(&e->t.d, soft_want(&e->t, &rf, ST_TRACK) ? soft_levels(d_levels_of(&e->t)) : 0));
        // DM_VK_PFB_LOG=<n> (diagnostic, live, 0 = off): the first n pool reads of a slot that held the null view: the texture, whether its serial has an image now, and
        // whether a live image of its storage and shape was there to name (what vka_tex_get would have taken without making one)
        static int nl; if (nl < VKA_ENV("DM_VK_PFB_LOG", 0)) { nl++; vka_fmt f; int same = 0, lk;
            if (e->t.mem && vka_fmt_of(e->t.d.format, &f)) for (vka_img *o = live_first(e->t.mem, &lk); o && !same; o = live_next(o, e->t.mem, &lk)) if (same_shape(o, &e->t, &f, 1)) same = o->gpu_owned ? 2 : 1;
            VLOG("pfb log: frame %llu texture ID %d serial %llu target %d format %#x %ux%ux%u levels %u flags %#x storage %p: read through the pool while its slot held the null view; its serial %s; a live image of its storage and shape %s",
                 (unsigned long long)frame, id, (unsigned long long)e->t.serial, e->t.d.target, e->t.d.format, e->t.d.width, e->t.d.height, e->t.d.depth, e->t.d.levels, e->t.d.flags, (void *)e->t.mem,
                 im ? "has an image" : se ? "was refused one" : "has none", same == 2 ? "exists (GPU-drawn)" : same ? "exists (from storage)" : "does not exist"); }
    }
    dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
}
// DM_VK_POOL_EAGER=1 (experimental, live, default 0). A texture read only through the pool reads black from the submission whose shader set its bit until the prepare that
// finds that submission's fence done: however many submissions the CPU recorded past it before the GPU caught up, up to the readback ring's depth (PFB_RING) on a loading
// spike. With it on, the prepare waits (at most the hang time) for the oldest readback still out instead of only taking those already done, so the image is made about one
// submission after its first pool read. Off by default: the wait stalls the recording thread, on frames that are already long, and it has not been measured on a device
// (after nx2android's Vulkan backend)
void pfb_consume_locked(void) {
    if (atomic_load(&g_pfb) <= 0) return;
    for (int k = 0, id; (id = vka_tbuf_pool_id(k)); k++) if (id < g_ntreg) dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);   // (copied again at each submission: write_tex)
    if (VKA_ENV("DM_VK_POOL_EAGER", 0)) {
        uint64_t oldest = UINT64_MAX;
        for (int k = 0; k < PFB_RING; k++) if (g_pfb_r[k].busy && g_pfb_r[k].fence < oldest) oldest = g_pfb_r[k].fence;
        if (oldest != UINT64_MAX && oldest > vka_done() && oldest <= vka_fence_queued()) {   // (only a submission already queued)
            pthread_mutex_unlock(&g_tmu); vka_wait_done(oldest, vka_hang_ns()); pthread_mutex_lock(&g_tmu); }
    }
    uint64_t done = vka_done(), frame = vka_frame(), fence = vka_fence_last();
    for (int k = 0; k < PFB_RING; k++) {
        if (!g_pfb_r[k].busy || g_pfb_r[k].fence > done) continue;
        const uint32_t *wd = (const uint32_t *)(g_pfb_ring.ptr + (size_t)k * PFB_BYTES);
        if (vka_atlas_on()) atlas_feedback(k, wd);
        if (g_pfb_r[k].tag) {
            unsigned hits = 0;
            for (uint32_t i = 0; i < g_pfb_r[k].n / 4; i++) {
                for (uint32_t bits = wd[i]; bits; bits &= bits - 1) {
                    uint32_t id = i * 32 + (uint32_t)__builtin_ctz(bits);
                    VLOG("probe shot %d f59d texture %u", g_pfb_r[k].tag, id);
                    hits++;
                }
            }
            VLOG("probe shot %d f59d hits %u fence %llu", g_pfb_r[k].tag,
                 hits, (unsigned long long)g_pfb_r[k].fence);
        }
        for (uint32_t i = 0, nw = g_pfb_r[k].n / 4; i < nw; i++)
            for (uint32_t x = wd[i]; x; x &= x - 1) pfb_hit((int)(i * 32 + (uint32_t)__builtin_ctz(x)), frame, fence, g_pfb_r[k].frame, g_pfb_r[k].fence);
        g_pfb_r[k].busy = 0; g_pfb_nrb++;
    }
    if (g_pfb_nrb >= g_pfb_logged + 1800 || (g_pfb_nrb && !g_pfb_logged)) {
        g_pfb_logged = g_pfb_nrb;
        VLOGQ(pool, "texture pool reads: %llu readbacks (%llu put off, every slot waiting), %llu IDs read in them, %llu slots made for a read (%llu images made, %.1f MiB, %llu of them for an ID made before: evicted and read again); %llu slots named the image of their storage at once, %llu when it was made, %llu drawn too long ago and %llu drawn once left out (DM_VK_POOL_SHARE); %llu images made at their registration (%.1f MiB, %.1f MiB of them not used yet; DM_VK_TEX_AHEAD)",
             (unsigned long long)g_pfb_nrb, (unsigned long long)g_pfb_skip, (unsigned long long)g_pfb_hits, (unsigned long long)g_pfb_wants, (unsigned long long)g_pfb_made, g_pfb_made_b / 1048576.0, (unsigned long long)g_pfb_again, (unsigned long long)g_pool_share, (unsigned long long)g_np_named, (unsigned long long)g_pool_share_old, (unsigned long long)g_pool_share_once, (unsigned long long)vka_n_ahead, g_ahead_b / 1048576.0, g_ahead_unread / 1048576.0);
    }
}

static VkResult pool_layout(VkDevice dev, PFN_vkCreateDescriptorSetLayout create, VkDescriptorSetLayout *out) {
    VkDescriptorSetLayoutBinding b[4] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_ntex_slots, VK_SHADER_STAGE_ALL, NULL}, {1, VK_DESCRIPTOR_TYPE_SAMPLER, g_nsamp_slots, VK_SHADER_STAGE_ALL, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, g_nimg_slots, VK_SHADER_STAGE_ALL, NULL}};
    VkDescriptorBindingFlags bf = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT, bfs[4] = {bf, bf, bf, 0};
    uint32_t nb = g_nimg_slots ? 3 : 2;
    VkDescriptorSetLayoutBindingFlagsCreateInfo bfi = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, .bindingCount = nb, .pBindingFlags = bfs};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .pNext = &bfi, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, .bindingCount = nb, .pBindings = b};
    return create(dev, &li, NULL, out);
}
// The compiler needs matching layouts only. It never allocates or binds a descriptor set.
VkResult vka_pool_layouts(VkDevice dev, PFN_vkCreateDescriptorSetLayout create, VkDescriptorSetLayout *pool, VkDescriptorSetLayout *bitmap) {
    VkResult r = vka_bindless_layout() ? pool_layout(dev, create, pool) : VK_SUCCESS;
    if (r) *pool = VK_NULL_HANDLE;
    else if (vka_pfb_layout() && (r = bitmap_layout(dev, create, bitmap))) *bitmap = VK_NULL_HANDLE;
    return r;
}
void vka_bindless_init(void) {
    g_pool_refresh = VKA_ENV("DM_VK_POOL_REFRESH", 0) != 0;
    g_pool_last_read = 0;
    g_pool_retry = 0;
    vka_samp_filter = VKA_ENV("DM_VK_SAMP_FILTER", 1) != 0;
    if (!V.uab) { VRED("no update-after-bind descriptor indexing: the texture and sampler pools have no tables"); return; }
    VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12}; vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
#define MIN(a, b) ((a) < (b) ? (a) : (b))
    // Every pipeline layout holds this set beside set 0, whose combined image samplers and storage images count against the same limits: RESERVE of each is left to set 0
    // (a stage's set-0 range is DMSH_VK_STAGE_BINDINGS bindings; 5 graphics stages)
    enum { RESERVE = 5 * DMSH_VK_STAGE_BINDINGS };
#define HEAD(lim) ((lim) > 2 * RESERVE ? (lim) - RESERVE : (lim) / 2)
    g_ntex_slots = MIN(1u << 20, HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindSampledImages, p12.maxPerStageDescriptorUpdateAfterBindSampledImages)));
    g_nsamp_slots = MIN(vka_samp_slots(), HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindSamplers, p12.maxPerStageDescriptorUpdateAfterBindSamplers)));
    g_nimg_slots = MIN(1u << 16, HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindStorageImages, p12.maxPerStageDescriptorUpdateAfterBindStorageImages)));
#undef HEAD
#undef MIN
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_ntex_slots}, {VK_DESCRIPTOR_TYPE_SAMPLER, g_nsamp_slots}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, g_nimg_slots}};
    uint32_t nb = g_nimg_slots ? 3 : 2;
    int pfb = pfb_avail();   // (the pool reads' bitmap has a set of its own, made with it: "Texture pool reads")
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, .maxSets = 1, .poolSizeCount = nb, .pPoolSizes = ps};
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1, .pSetLayouts = &g_dsl};
    VkResult r;
    if ((r = pool_layout(V.dev, vk.vkCreateDescriptorSetLayout, &g_dsl)) || (r = vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &g_dpool)) || ((ai.descriptorPool = g_dpool), (r = vk.vkAllocateDescriptorSets(V.dev, &ai, &g_set)))) {
        VRED("bindless set (%u textures, %u samplers, %u images): %d", g_ntex_slots, g_nsamp_slots, g_nimg_slots, r); g_set = VK_NULL_HANDLE; return; }
    VLOGQ(pool, "bindless tables: %u textures, %u samplers, %u images (update after bind)%s", g_ntex_slots, g_nsamp_slots, g_nimg_slots, pfb ? "; the pool reads' bitmap in a set of its own" : "");
}
VkDescriptorSet vka_bindless_set(void) { return g_set; }
VkDescriptorSetLayout vka_bindless_layout(void) { return g_dsl; }
VkDescriptorSetLayout vka_pfb_layout(void) { return atomic_load(&g_pfb) > 0 ? g_pfb_dsl : VK_NULL_HANDLE; }
VkDescriptorSet vka_pfb_set(void) { return atomic_load(&g_pfb) > 0 ? g_pfb_set : VK_NULL_HANDLE; }

void dirty(int **list, int *n, int *cap, uint8_t **flag, int nslots, int id) {
    if (!*flag) *flag = calloc((size_t)nslots, 1);
    if ((*flag)[id]) return;
    (*flag)[id] = 1;
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 256; *list = realloc(*list, (size_t)*cap * sizeof **list); }
    (*list)[(*n)++] = id;
}
static void treg(int id, const tex_t *t, const view_t *v, int img) {
    if (id < 0) return;
    pthread_mutex_lock(&g_tmu);
    treg_ent *e;
    if (id >= TEX_IDS) {
        e = page_entry(&g_high_tex, id, sizeof *e, 1);
        if (!e) { pthread_mutex_unlock(&g_tmu); VRED_ONCE("cannot allocate texture registry page for ID %d", id); return; }
    } else {
        if (id >= g_ntreg) { int n = g_ntreg ? g_ntreg : 1024; while (n <= id) n *= 2; g_treg = realloc(g_treg, (size_t)n * sizeof *g_treg); memset(g_treg + g_ntreg, 0, (size_t)(n - g_ntreg) * sizeof *g_treg); g_ntreg = n; }
        e = &g_treg[id];
    }
    if (vka_grid_enabled) grid_register(id, &e->t, t);
    e->t = *t; e->has_v = v != NULL; if (v) e->v = *v; e->img = (uint8_t)img; e->pgen = nvn_pool_live(t->pool, NULL, NULL);
    if (vka_atlas_on()) atlas_event(t->serial, AO_REGISTER);
    if (idlog_id(id)) { idlog_watch(t->serial);
        VLOG("id log: frame %llu ID %d registered: serial %llu target %d format %#x %ux%ux%u storage %p size %#llx%s", (unsigned long long)vka_frame(), id, (unsigned long long)t->serial,
             t->d.target, t->d.format, t->d.width, t->d.height, t->d.depth, (void *)t->mem, (unsigned long long)t->L.size, img ? " (image table)" : ""); }
    if (id >= TEX_IDS) { pthread_mutex_unlock(&g_tmu); return; }
    if (g_pfb_st && !img) g_pfb_st[id] |= PFB_NEW;   // (tex_ahead)
    dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
    if (!g_tver) g_tver = calloc(1 << 20, sizeof *g_tver);
    if (g_tver) atomic_fetch_add_explicit(&g_tver[id], 1, memory_order_release);
    if (!g_tisbuf) g_tisbuf = calloc(1 << 20, 1);
    if (g_tisbuf) atomic_store_explicit(&g_tisbuf[id], (v && v->set_target ? v->target : t->d.target) == NVN_TEXTURE_TARGET_BUFFER, memory_order_release);
    pthread_mutex_unlock(&g_tmu);
}
int vka_tex_id_is_buffer(int id) {   // low IDs stay lock-free on the draw path
    if (id >= TEX_IDS) {
        if (!vka_direct_pools) return 0;
        pthread_mutex_lock(&g_tmu);
        const treg_ent *e = page_entry(&g_high_tex, id, sizeof *e, 0);
        int buffer = e && e->t.serial && (e->has_v && e->v.set_target ? e->v.target : e->t.d.target) == NVN_TEXTURE_TARGET_BUFFER;
        pthread_mutex_unlock(&g_tmu);
        return buffer;
    }
    return id > 0 && id < (1 << 20) && g_tisbuf && atomic_load_explicit(&g_tisbuf[id], memory_order_acquire);
}
void mtl_reg_tex(int id, const tex_t *t, const view_t *v) { treg(id, t, v, 0); }
void mtl_reg_image(int id, const tex_t *t, const view_t *v) { treg(id, t, v, 1); }
static const samp_par *registered_sampler(int id, int allow_high) {
    if ((unsigned)id < (unsigned)g_nsreg) return &g_sreg[id];
    if (id < SAMP_IDS || !allow_high) return NULL;
    high_sampler *e = page_entry(&g_high_samp, id, sizeof *e, 0);
    return e && e->registered ? &e->p : NULL;
}
const samp_par *direct_sampler(int id) {
    return registered_sampler(id, vka_direct_pools);
}
int mtl_registered_samp(int id, samp_par *out) {
    pthread_mutex_lock(&g_tmu);
    const samp_par *p = registered_sampler(id, 1);
    if (p) *out = *p;
    int found = p != NULL;
    pthread_mutex_unlock(&g_tmu);
    return found;
}
void mtl_reg_samp(int id, const samp_par *p) {
    if (id < 0) return;
    pthread_mutex_lock(&g_tmu);
    if (id >= SAMP_IDS) {
        high_sampler *e = page_entry(&g_high_samp, id, sizeof *e, p != NULL);
        if (e) *e = p ? (high_sampler){*p, 1} : (high_sampler){0};
        else if (p) VRED_ONCE("cannot allocate sampler registry page for ID %d", id);
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    // An incomplete raw descriptor must invalidate the old sampler and its memoized handle.
    if (!p && id >= g_nsreg) { pthread_mutex_unlock(&g_tmu); return; }
    if (id >= g_nsreg) { int n = g_nsreg ? g_nsreg : 256; while (n <= id) n *= 2; g_sreg = realloc(g_sreg, (size_t)n * sizeof *g_sreg); memset(g_sreg + g_nsreg, 0, (size_t)(n - g_nsreg) * sizeof *g_sreg); g_nsreg = n; }
    if (id < g_nsres) g_sres[id] = VK_NULL_HANDLE;
    g_sreg[id] = p ? *p : (samp_par){0}; dirty(&g_sdirty, &g_nsd, &g_sdcap, &g_sdflag, 4096 * 4, id);
    if (!g_sver) g_sver = calloc(4096 * 4, sizeof *g_sver);
    if (g_sver) atomic_fetch_add_explicit(&g_sver[id], 1, memory_order_release);
    pthread_mutex_unlock(&g_tmu);
}
void mtl_set_tex_pool_n(int n) { (void)n; }

VkSamplerAddressMode wrap(int w) {
    switch (w) {
    case NVN_WRAP_MODE_REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case NVN_WRAP_MODE_MIRRORED_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case NVN_WRAP_MODE_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case NVN_WRAP_MODE_MIRROR_CLAMP: case NVN_WRAP_MODE_MIRROR_CLAMP_TO_BORDER: VRED_ONCE("sampler wrap mode %d (mirrored once, then the border) has no Vulkan equivalent: the edge is repeated instead", w); return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    case NVN_WRAP_MODE_MIRROR_CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}
static samp_ent *sampler_entry(const samp_par *p, int expanded) {
    // Unpaired samplers use the legacy cap even when format-aware sampling is enabled.
    samp_ent *hit = NULL;
    for (int i = 0; i < g_nsamp; i++) if (!memcmp(&g_samp[i].p, p, sizeof *p)) { hit = &g_samp[i]; break; }
    if (hit && (expanded || hit->legacy)) return hit;
    if (!expanded && (uint32_t)g_nsamp_legacy >= g_nsamp_slots) { VRED_ONCE("more than %u distinct samplers", g_nsamp_slots); return NULL; }
    if (hit) { hit->legacy = 1; g_nsamp_legacy++; return hit; }
    if (vka_samp_filter) {
        // Leave room for the default, depth copy, draw, presentation and frame-generation samplers, including their lazy creation.
        enum { HOST_SAMPLERS = 32 };
        uint32_t limit = V.props.limits.maxSamplerAllocationCount;
        if (limit <= HOST_SAMPLERS || (uint32_t)g_nsamp >= limit - HOST_SAMPLERS) {
            VRED_ONCE("guest sampler cache reached its share of the %u device samplers", limit);
            return NULL;
        }
    }
    int mip = p->minf >= NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST;
    float aniso = p->aniso > 1 ? (p->aniso < V.props.limits.maxSamplerAnisotropy ? p->aniso : V.props.limits.maxSamplerAnisotropy) : 1;
    float bias = p->lod_bias, bl = V.props.limits.maxSamplerLodBias; if (bias > bl) bias = bl; if (bias < -bl) bias = -bl;
    int white = p->border[0] > 0.5f && p->border[3] > 0.5f, opaque = p->border[3] > 0.5f;
    VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = p->magf == NVN_MAG_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = p->minf == NVN_MIN_FILTER_LINEAR || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_NEAREST || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = p->minf == NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = wrap(p->ws), .addressModeV = wrap(p->wt), .addressModeW = wrap(p->wr), .mipLodBias = bias,
        .anisotropyEnable = aniso > 1, .maxAnisotropy = aniso, .compareEnable = p->cmp_mode == NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE,
        .compareOp = p->cmp_func >= 1 && p->cmp_func <= 8 ? (VkCompareOp)(p->cmp_func - 1) : VK_COMPARE_OP_NEVER,
        .minLod = p->lod_min, .maxLod = mip ? p->lod_max : (p->lod_min < 0.25f ? 0.25f : p->lod_min),
        .borderColor = white ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : opaque ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK};
    // A border colour Vulkan does not list, where a coordinate can reach it
    static int nborder; const float *bc = p->border; VkSamplerCustomBorderColorCreateInfoEXT cb = {VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT, .customBorderColor.float32 = {bc[0], bc[1], bc[2], bc[3]}};
    int reached = ci.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || ci.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER || ci.addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    int listed = bc[0] == bc[1] && bc[1] == bc[2] && ((bc[0] == 0 && (bc[3] == 0 || bc[3] == 1)) || (bc[0] == 1 && bc[3] == 1));
    int custom = reached && !listed && nborder < V.border_max;
    if (custom) { ci.pNext = &cb; ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT; }
    else if (reached && !listed) VRED_ONCE("sampler border colour %g %g %g %g: the driver takes %d of its own: the nearest of black, white and transparent instead", bc[0], bc[1], bc[2], bc[3], V.border_max);
    if (ci.maxLod < ci.minLod) ci.maxLod = ci.minLod;   // (Vulkan forbids it; a sampler left out would lose the texture)
    if (!(ci.maxLod >= ci.minLod)) {
        VRED_ONCE("sampler has invalid LOD bounds %g and %g", ci.minLod, ci.maxLod);
        return NULL;
    }
    // Reduction: a filtered sample takes the min or max of the texels it covers instead of their weighted average (NVN 1 min, 2 max: Vulkan's own numbers).
    // samplerFilterMinmax guarantees it for the depth formats and R32_SFLOAT among others (Vulkan 1.2, "Required Format Support"), the formats depth pyramids use
    VkSamplerReductionModeCreateInfo red = {VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, .pNext = ci.pNext, .reductionMode = (VkSamplerReductionMode)p->reduction};
    if (p->reduction == 1 || p->reduction == 2) {
        if (ci.compareEnable) VRED_ONCE("sampler comparison requires weighted reduction, ignoring mode %d", p->reduction);
        else if (V.minmax) ci.pNext = &red;
        else VRED_ONCE("sampler reduction mode %d not applied: the device has no samplerFilterMinmax", p->reduction);
    } else if (p->reduction) VRED_ONCE("sampler reduction mode %d not applied: not an NVN reduction mode", p->reduction);
    VkSampler s = VK_NULL_HANDLE;
    if (vk.vkCreateSampler(V.dev, &ci, NULL, &s)) return NULL;
    nborder += custom;
    samp_ent *entries = realloc(g_samp, (size_t)(g_nsamp + 1) * sizeof *g_samp);
    if (!entries) { vk.vkDestroySampler(V.dev, s, NULL); return NULL; }
    g_samp = entries;
    g_samp[g_nsamp++] = (samp_ent){*p, s, !expanded};
    if (!expanded) g_nsamp_legacy++;
    return &g_samp[g_nsamp - 1];
}
VkSampler sampler_of(const samp_par *p, int expanded) {
    samp_ent *e = sampler_entry(p, expanded);
    return e ? e->s : VK_NULL_HANDLE;
}
VkSampler vka_samp_default(void) {
    static VkSampler s;
    if (!s) { VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
              vk.vkCreateSampler(V.dev, &ci, NULL, &s); }
    return s;
}

static VkComponentSwizzle swz1(int n) { return n >= 0 && n <= 5 ? (VkComponentSwizzle)(n + 1) : VK_COMPONENT_SWIZZLE_IDENTITY; }   // NVN ZERO ONE R G B A = Vulkan's minus 1

// The view a registered texture ID stands for: its view_t (levels, layers, format, target, swizzle, depth-stencil mode) over the texture's image. vt: the view type, or -1 for
// the registration's own target; storage: a storage image view (no sRGB decode, no swizzle)
// The attachments of the open render pass (vka_draw.c rp_begin): a sampled view of the same image whose levels start below an attached level and include it is cut to the
// levels below ("Mip-chain pass sampling the level it renders" in docs/reference/rendering.md). DKB fills its environment cube's mip chain level by level,
// each drawn from the one above through a view of the whole chain; sampling the attached level is a feedback loop Vulkan leaves undefined (on Adreno: NaN texels, which bloom
// spread into white blotches and black speckles over the whole level)
VkImage g_fb_im[9];
static uint32_t g_fb_lv[9];
int g_nfb;
uint64_t g_fb_bits;
void vka_tex_feedback(vka_img *const *ims, const uint32_t *levels, int n) {
    g_nfb = n > 9 ? 9 : n;
    for (int i = 0; i < g_nfb; i++) { g_fb_im[i] = ims[i]->img; g_fb_lv[i] = levels[i]; }
    if (V.replay_hot && g_nfb > 1) {
        g_fb_bits = 0;
        for (int i = 0; i < g_nfb; i++) g_fb_bits |= fb_bit(g_fb_im[i]);
    }
}
VkImageAspectFlags view_aspect(const treg_ent *e, const vka_img *im) {   // what texture e's view reads: colour, depth, or stencil under DEPTH_STENCIL_MODE_STENCIL
    return im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) && (e->t.stencil || (e->has_v && e->v.set_dsmode && e->v.dsmode)) ? VK_IMAGE_ASPECT_STENCIL_BIT :
           im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
}
VkImageView view_of(const treg_ent *e, vka_img *im, int vt_want, int storage, VkFormat ovr, VkFormat *actual) {
    vka_fmt f; const view_t *v = e->has_v ? &e->v : NULL;
    if (!vka_fmt_of(v && v->set_format ? v->format : e->t.d.format, &f)) f = im->f;
    uint32_t mip_count = vka_img_mip_count(im), tl = im->base + mip_count;
    uint32_t l0 = v && v->set_levels ? v->base_level : 0, nl = v && v->set_levels && v->nlevels ? v->nlevels : tl > l0 ? tl - l0 : 1;
    uint32_t a0 = v && v->set_layers ? v->min_layer : 0, na = v && v->set_layers && v->nlayers ? v->nlayers : im->layers - a0;
    if (im->d.target == NVN_TEXTURE_TARGET_3D) { a0 = 0; na = 1; }   // a 3D texture's view range names slices (a render target view's), which a 3D view does not take
    if (a0 >= im->layers) return VK_NULL_HANDLE;
    if (na > im->layers - a0) na = im->layers - a0;
    int tgt = v && v->set_target ? v->target : e->t.d.target;
    VkComponentMapping m = {0};
    if (storage) nl = 1;
    else if (v && v->set_swizzle) m = (VkComponentMapping){swz1(v->swz[0]), swz1(v->swz[1]), swz1(v->swz[2]), swz1(v->swz[3])};
    else if (e->t.set_swz) m = (VkComponentMapping){swz1(e->t.swz & 7), swz1(e->t.swz >> 3 & 7), swz1(e->t.swz >> 6 & 7), swz1(e->t.swz >> 9 & 7)};
    // A format without alpha reads 1 there; Vulkan's image has the unused bits. (The enum's identity stands for the component's own channel.)
    int vf_ = v && v->set_format ? v->format : e->t.d.format;
    if (!storage && (vf_ == NVN_FORMAT_RGBX8_SRGB || vf_ == NVN_FORMAT_RGB5 || vf_ == NVN_FORMAT_BGR5 || (vf_ >= NVN_FORMAT_RGBX8 && vf_ <= NVN_FORMAT_RGBX32I) || vf_ == NVN_FORMAT_BGRX8 || vf_ == NVN_FORMAT_BGRX8_SRGB)) {
        VkComponentSwizzle *c[4] = {&m.r, &m.g, &m.b, &m.a};
        for (int i = 0; i < 4; i++) if (*c[i] == VK_COMPONENT_SWIZZLE_A || (i == 3 && *c[i] == VK_COMPONENT_SWIZZLE_IDENTITY)) *c[i] = VK_COMPONENT_SWIZZLE_ONE;
    }
    if (!storage && f.vk == VK_FORMAT_A1R5G5B5_UNORM_PACK16 && (vf_ == NVN_FORMAT_RGB5 || vf_ == NVN_FORMAT_RGB5A1)) {   // (fmt_ent_of: the format with red low is missing)
        VkComponentSwizzle *c[4] = {&m.r, &m.g, &m.b, &m.a};
        for (int i = 0; i < 4; i++) { VkComponentSwizzle s = *c[i] == VK_COMPONENT_SWIZZLE_IDENTITY ? (VkComponentSwizzle)(VK_COMPONENT_SWIZZLE_R + i) : *c[i]; *c[i] = s == VK_COMPONENT_SWIZZLE_R ? VK_COMPONENT_SWIZZLE_B : s == VK_COMPONENT_SWIZZLE_B ? VK_COMPONENT_SWIZZLE_R : s; }
    }
    VkImageViewType vt = vt_want >= 0 ? (VkImageViewType)vt_want : view_type(tgt, na);
    // A sampled cube array can contain just one cube. A plain cube view may also name that
    // cube as layer 0 + 1. Only expand this unambiguous first cube.
    // RegisterImage reaches the pool with storage=0 too. Leave its face addressing alone.
    if (V.cube_views && !storage && !e->img && (im->cflags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)) {
        if (tgt == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY && vt_want < 0 && V.image_cube_array &&
            na == 6 && (!v || !v->set_layers || v->nlayers <= 6))
            vt = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        if (tgt == NVN_TEXTURE_TARGET_CUBEMAP && v && v->set_target && v->set_layers && !a0 &&
            v->nlayers == 1 && (vt_want < 0 || vt_want == VK_IMAGE_VIEW_TYPE_CUBE)) {
            vt = VK_IMAGE_VIEW_TYPE_CUBE;
            na = 6;
        }
    }
    // What the image's type lets the view be (img_create: 3D for a 3D target, 1D for the 1D targets, cube-compatible for square 2D images of whole cubes)
    int img3d = im->d.target == NVN_TEXTURE_TARGET_3D, slice = img3d && vt == VK_IMAGE_VIEW_TYPE_2D && (im->cflags & VK_IMAGE_CREATE_2D_VIEW_COMPATIBLE_BIT_EXT);   // slice: one of a volume's slices as a 2D texture
    if (((vt == VK_IMAGE_VIEW_TYPE_3D) != img3d && !slice) || vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY) return VK_NULL_HANDLE;   // no 1D images (img_create)
    if (vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) {
        if (im->w != im->h || im->layers < 6 || im->layers % 6 || im->samples > 1 || na < 6) return VK_NULL_HANDLE;
        if (vt == VK_IMAGE_VIEW_TYPE_CUBE) na = 6; else na -= na % 6;
    } else if (vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_2D) na = 1;
    else if (vt == VK_IMAGE_VIEW_TYPE_3D) { a0 = 0; na = 1; }
    if (im->vtrack && !storage && l0 < im->vmin) {
        uint32_t first = im->vmin;
        if (!e->img && im->vmins && na < im->layers) {
            first = l0;
            for (uint32_t i = a0; i < a0 + na && first < im->vmin; i++)
                if (im->vmins[i] > first) first = im->vmins[i];
        }
        uint32_t cut = first - l0; nl = nl > cut ? nl - cut : 1; l0 = first;
    }
    vksoft_view(im->base, &l0, &nl);   // texture levels → the image's (a sparse texture's left-out levels, a soft texture's level 0)
    if (l0 >= mip_count) return VK_NULL_HANDLE;
    if (nl > mip_count - l0) nl = mip_count - l0;
    l0 += im->lvk;   // (a level child: from its parent's level lvk)
    if (slice) { a0 = v && v->set_layers ? v->min_layer : 0; nl = 1; if (a0 >= (im->depth >> l0 ? im->depth >> l0 : 1)) return VK_NULL_HANDLE; }
    if (vt_want >= 0 && !storage) for (int i = 0; i < g_nfb; i++) if (g_fb_im[i] == im->img && g_fb_lv[i] > l0 && g_fb_lv[i] < l0 + nl) {
        static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOG("a pass samples the texture it renders (serial %llu level %u) through levels %u+%u: sampled through the levels below it", (unsigned long long)im->serial, g_fb_lv[i], l0, nl);
        nl = g_fb_lv[i] - l0; }
    VkImageUsageFlags need = storage || (vt_want < 0 && e->img) ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
    return image_view(im, ovr ? ovr : e->img || storage ? f.vk : f.view, vt, view_aspect(e, im), l0, nl, a0, na, storage ? NULL : &m, actual, need);
}

// DM_VK_IMG_UPGRADE=0: no image intent from a binding: made and kept without storage use, the binding reads as unbound (as before); live
// need: the view format the binding asks for (UNDEFINED: the image's own); storage use through it counts (img_create: EXTENDED_USAGE)
int storage_able(const vka_img *im, VkFormat need) {
    return !im->no_storage && !im->rs && VKA_ENV("DM_VK_IMG_UPGRADE", 1) && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           ((feats(im->f.vk) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || (need && (feats(need) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)));
}
// A texture made without NVN's IMAGE flag and then bound to a shader image slot (the binding is the image intent; some engines register a texture with
// RegisterTexture and use its handle in an image slot). Its image was made without storage use (img_create), so the shader's writes went nowhere and what read the texture
// afterwards saw what was there before: DKB's opening area drew purple (a compute pass writing a 1536x864 R11G11B10 target). The image is remade with storage use, its content
// copied, and swapped in place, so every serial and view that shares it follows; the old image goes once the submissions that may use it complete. Not while a thread outside
// recording holds it (the present reads img unlocked): that binding stays unbound and the next one tries again. Caller holds g_tmu; no render pass open in cb
// need: a view format the binding asks for (a texture view in another format of the same texel size, bound as a shader image): an image whose format list lacks it is remade
// the same way, once the pair is learned (img_view_learn), so the view sees the image's bits in that format instead of reading as unbound
// storage = 0: the same for a sampled view or a render target view of need, without asking for storage use
int img_remake(vka_img *im, VkCommandBuffer cb, VkFormat need, int storage) {
    int listed = !need || img_lists(im, need);
    if ((!storage || (im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) && listed) return 1;
    if (!storage && (im->par || im->nkids)) return 0;
    if (im->par || im->nkids) { VRED_ONCE("texture serial %llu: a level child or its parent bound as a shader image needs remaking with storage use, which they do not take (vka_tex.c level_child): the binding reads as unbound", (unsigned long long)im->serial); return 0; }
    if (!cb || (storage ? !storage_able(im, need) : im->no_view >= VIEW_TRIES || im->rs) || (storage ? storage_busy(im) : im->holds > 1)) return 0;
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; if (storage || (im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE; t.L = im->L;
    g_imkind = im->gpu_owned || im->mode == ST_ZERO;
    vka_img *n = img_create(&t, &im->f, im->base);
    g_imkind = 0;
    if (!n) return 0;
    if (need && !img_lists(n, need)) {   // the pair is not in the table (full, or DM_VK_VIEW_LEARN=0): the image stays as it is
        g_img_bytes -= n->bytes; img_destroy(n); if (!storage) im->no_view = VIEW_TRIES; return 0; }
    if (!storage && (im->usage & ~n->usage)) { g_img_bytes -= n->bytes; img_destroy(n); im->no_view = VIEW_TRIES; return 0; }   // (a use it has would be lost)
    if (storage && !(n->usage & VK_IMAGE_USAGE_STORAGE_BIT)) {   // the format's image limits refuse storage at this shape
        VRED("texture serial %llu %ux%u VkFormat %d: bound as a shader image, but the driver has no storage use for it at this shape: its writes go nowhere", (unsigned long long)im->serial, im->w, im->h, im->f.vk);
        g_img_bytes -= n->bytes; img_destroy(n); im->no_storage = 1; return 0; }
    vka_img_barrier(cb, n->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkImageCopy c[16]; uint32_t nc = 0;
    for (uint32_t lv = 0; lv < im->levels && nc < 16; lv++) {
        VkImageSubresourceLayers sr = {im->aspect, lv, 0, im->layers};
        c[nc++] = (VkImageCopy){sr, {0, 0, 0}, sr, {0, 0, 0}, {im->w >> lv ? im->w >> lv : 1, im->h >> lv ? im->h >> lv : 1, im->depth >> lv ? im->depth >> lv : 1}};
    }
    vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, n->img, VK_IMAGE_LAYOUT_GENERAL, nc, c);
    vka_barrier(cb);
    VkImage oi = im->img; vka_imem od = im->m; void *ov = im->views; uint64_t ob = im->bytes;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->cflags = n->cflags; im->nvf = n->nvf; memcpy(im->vf, n->vf, sizeof im->vf); im->bytes = n->bytes; im->fl = n->fl; im->no_view = 0;   // (the new image's list whole: its learned formats too, need among them)
    n->img = oi; n->m = od; n->views = ov; n->bytes = ob; g_img_bytes -= ob;
    if (im->holds) { n->zold = im->zold; im->zold = n; }
    else vka_after(vka_fence_last() + 1, img_retired, n);
    // Views made of the old image are gone with it: the recording memo (g_tgen) and the registered pool slots that name the image are made again
    memo_flush();
    int named = 0;
    for (int id = 1; id < g_ntreg; id++) { smap_ent *e = g_treg[id].t.serial ? map_get(g_treg[id].t.serial) : NULL; if (e && e->im == im) { dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id); named++; } }
    static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16)
        VLOGQ(tex, "texture serial %llu %ux%u format %#x (VkFormat %d) flags %#x: %s, remade with storage use%s (content copied, %d texture IDs rewritten)",
             (unsigned long long)im->serial, im->w, im->h, im->d.format, im->f.vk, im->d.flags, !storage ? "viewed in another format" : listed ? "bound as a shader image without the image flag" : "bound as a shader image through a view in another format", listed ? "" : " and that format in its list", named);
    return 1;
}
// A sampled or render target view's format, when im's format list lacks it and im can be remade with it (the pair is learned for the images of this format and size made from
// now on, so this happens to those made before the first such view alone); else UNDEFINED. Caller holds g_tmu
VkFormat sampled_need(VkFormat need, vka_img *im) {
    if (!need || im->no_view >= VIEW_TRIES || im->f.kind > 2 || compressed(&im->f) || im->rs || im->par || im->nkids || need == raw_unorm_twin(im->f.vk) || img_lists(im, need)) return VK_FORMAT_UNDEFINED;
    VkFormat x[VKFL_MAX]; int has = 0;
    pthread_mutex_lock(&g_vlmu);
    vl_learn(im->f.vk, need, im->w, im->h);
    for (int i = vl_formats(im->f.vk, im->w, im->h, ((im->usage & VK_IMAGE_USAGE_STORAGE_BIT) || (im->d.flags & NVN_TEXTURE_FLAGS_IMAGE)) != 0, x, VL_PER_IMAGE); i-- > 0;) has |= x[i] == need;
    pthread_mutex_unlock(&g_vlmu);
    if (!has) im->no_view = VIEW_TRIES;
    return has ? need : VK_FORMAT_UNDEFINED;
}
void vka_img_view_format(vka_img *im, VkFormat f, VkCommandBuffer cb) {   // before a render pass draws into im through a view in f
    if (f == im->f.vk) return;
    pthread_mutex_lock(&g_tmu); VkFormat need = sampled_need(f, im); if (need) img_remake(im, cb, need, 0); pthread_mutex_unlock(&g_tmu);
}

// A shader-image binding's view format need, when it is another uncompressed format of im's texel size that im's format list lacks: the pair is learned for every size of
// image-intent textures (vl_formats), and need is returned for the caller to remake im with it (img_storage_upgrade). UNDEFINED: none needed, or the pair cannot be listed
VkFormat img_view_learn_fmt(VkFormat need, vka_img *im) {
    if (!need || need == im->f.vk || im->f.kind > 2 || compressed(&im->f)) return VK_FORMAT_UNDEFINED;
    pthread_mutex_lock(&g_tmu); int listed = img_lists(im, need); pthread_mutex_unlock(&g_tmu);
    if (listed) return VK_FORMAT_UNDEFINED;
    pthread_mutex_lock(&g_vlmu);
    int ok = vl_pair_ok(im->f.vk, need);
    if (ok && vl_learn(im->f.vk, need, 0, 0))
        VLOGQ(tex, "image VkFormat %d (NVN %#x, %ux%u) bound as a shader image through a view as VkFormat %d: learned for image-intent textures of that format at every size", im->f.vk, im->d.format, im->w, im->h, need);
    pthread_mutex_unlock(&g_vlmu);
    return ok ? need : VK_FORMAT_UNDEFINED;
}
vka_fmt view_fmt(const treg_ent *e, const vka_img *im) {   // the format texture e is viewed in: its texture view's, else its own
    vka_fmt f; const view_t *v = e->has_v ? &e->v : NULL;
    if (!vka_fmt_of(v && v->set_format ? v->format : e->t.d.format, &f)) f = im->f;
    return f;
}
static VkFormat img_view_learn(const treg_ent *e, vka_img *im) { return img_view_learn_fmt(view_fmt(e, im).vk, im); }

// A texture whose pool was finalized since it was registered (or is another pool now, initialized at the same address) is not made or read: the game may have unmapped its
// storage and the pool object (Mario Kart World on the phone, m22 / m23). Its ID gets the null view: sampling a texture of a finalized pool is undefined in NVN, and an ID
// registered again is dirty again. pgen 0: its pool was not live at the registration (registered before the pool's Initialize, or after its Finalize): not dead by this
// test, but storage_mode makes it zero texels while the pool is not live. The caller holds nvn_pool_use from this check until the image is made and uploaded
int treg_dead(int id, const treg_ent *e) {
    int dead = e->t.pool && e->pgen && nvn_pool_live(e->t.pool, NULL, NULL) != e->pgen;
    if (dead) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(tex, "texture ID %d (serial %llu, storage %p): its pool %p was finalized after the registration: null view", id, (unsigned long long)e->t.serial, (void *)e->t.mem, (const void *)e->t.pool); }
    return dead;
}
// Texture objects over storage an image holds. On NVN a texture is a view of its storage: a new texture object over storage the GPU drew reads what was drawn, at once.
// Ocarina of Time draws its shadow maps (1600x1600 and 1280x1280 D32F, 256x256) into one texture object and samples them through another, registered under a new texture ID
// with a new serial every frame and read only through the pool (a bindless handle). write_tex named only an image made for that serial, so the slot got the null view
// until a pool read reported it (one or more submissions later, "Texture pool reads"): the lighting read 0 from the shadow map and the ground went fully shadowed or black
// for frames at a time (the sun shadows flicker in Castle Town). 1 = write_tex names the live GPU-drawn image of the texture's storage and shape, the one vka_tex_get would take
// (no image is made for this alone); DM_VK_POOL_SHARE=0 (live) names only an image made for the serial, as before. Caller holds g_tmu
// Optionally return the serial's own image so pending slots need only one lookup.
static int storage_has_image(const treg_ent *e, vka_img **registered) {
    if (!e->t.serial || !e->t.mem || !VKA_ENV("DM_VK_POOL_SHARE", 1)) return 0;
    smap_ent *se = map_get(e->t.serial);
    if (registered && se) *registered = se->im;
    if (se) return 0;   // (an entry: its image, or a refusal, is the serial's own)
    vka_fmt f; int lk;
    if (!vka_fmt_of(e->t.d.format, &f)) return 0;
    // Only an image the GPU drew (gpu_owned): its content is what NVN shows for that storage. An image whose content comes from the storage (CPU-written, streamed) is left
    // to the path before (the read is reported, then the image is taken and its storage checked): a slot must not show such an image's last upload for storage the game
    // has rewritten for another texture since
    // Only one the GPU drew in this frame or the one before (DM_VK_POOL_SHARE_FRAMES, live, default 2): a render target sampled through another texture object is drawn
    // every frame. An image last drawn before a scene change is the old scene's: the game's new texture over that storage (memory reused for the next scene's textures, same
    // shape) holds what the game put there since, not what the GPU drew. Kirby Air Riders: the Air Ride menu's textures named the race's GPU-drawn images after a race and
    // the menu came out over-lit, cyan or white until the game was restarted
    uint64_t fr = vka_frame(), keep = (uint64_t)VKA_ENV("DM_VK_POOL_SHARE_FRAMES", 2);
    for (vka_img *o = live_first(e->t.mem, &lk); o; o = live_next(o, e->t.mem, &lk))
        if (o->gpu_owned && !o->par && same_shape(o, &e->t, &f, 1) && !(o->base && sparse_gpu(&e->t, &f))) {
            if (o->wr_frame + keep < fr || img_pool_dead(o)) { g_pool_share_old++; continue; }
            // And drawn in two of the last frames (DM_VK_POOL_SHARE_REDRAWN, live, default 1): a render target the game keeps drawing. An image the GPU drew once is left
            // to the path before. Kirby Air Riders draws three 1024x1024 / 256x256 textures once while it loads (frame ~741) and registers three texture objects over each
            // the next frame: named and taken over at once, the Air Ride title sign came out dark at boot and white after races; left to the path before it is right
            if (VKA_ENV("DM_VK_POOL_SHARE_REDRAWN", 1) && (!o->wr_prev || o->wr_frame - o->wr_prev > keep)) { g_pool_share_once++; continue; }
            g_pool_share++;
            static int nl; if (nl < VKA_ENV("DM_VK_POOL_SHARE_LOG", 0)) { nl++;   // (live: which image a texture without one of its own got)
                VLOG("pool share: frame %llu texture serial %llu format %#x flags %#x %ux%ux%u levels %u storage %p named image serial %llu (%ux%u layers %u vk format %d, mode %d, drawn frames %llu/%llu, made at %p)",
                     (unsigned long long)fr, (unsigned long long)e->t.serial, e->t.d.format, e->t.d.flags, e->t.d.width, e->t.d.height, e->t.d.depth, e->t.d.levels, (void *)e->t.mem,
                     (unsigned long long)o->serial, o->w, o->h, o->layers, (int)o->f.vk, o->mode, (unsigned long long)o->wr_frame, (unsigned long long)o->wr_prev, (const void *)o->mem); }
            return 1;
        }
    return 0;
}
int g_np[NP_MAX], g_nnp;
static _Atomic int g_np_ready;
static uint64_t g_np_named;
static uint64_t g_np_fin;
static void null_pend_add(int id) {
    if (id <= 0 || (g_pfb_st[id] & PFB_PENDING) || !VKA_ENV("DM_VK_POOL_SHARE", 1)) return;
    if (g_nnp == NP_MAX && g_np_fin != nvn_pool_fin()) null_pend_prune();
    if (g_nnp == NP_MAX) return;
    g_pfb_st[id] |= PFB_PENDING;
    g_np[g_nnp++] = id;
}
static void null_pend_drop(int k) {
    if (g_pfb_st) g_pfb_st[g_np[k]] &= (uint8_t)~PFB_PENDING;
    g_np[k] = g_np[--g_nnp];
}
void null_pend_prune(void) {
    // Pool liveness takes another lock. Reclaim dead slots only at capacity and once per pool change.
    uint64_t fin = g_nnp == NP_MAX ? nvn_pool_fin() : g_np_fin;
    int reclaim = fin != g_np_fin;
    g_np_fin = fin;
    for (int k = 0; k < g_nnp;) {
        int id = g_np[k];
        if (id >= g_ntreg || !g_pfb_st || !(g_pfb_st[id] & PFB_NULL) || g_treg[id].img ||
            !g_treg[id].t.serial || !g_treg[id].t.mem || (reclaim && treg_dead(id, &g_treg[id]))) null_pend_drop(k);
        else k++;
    }
}
void null_pend_note(const uint8_t *mem) {   // a new image of storage mem was made (caller holds g_tmu)
    for (int k = 0; k < g_nnp; k++) { int id = g_np[k]; if (id > 0 && id < g_ntreg && g_treg[id].t.mem == mem) { atomic_store_explicit(&g_np_ready, 1, memory_order_release); return; } }
}
void vka_tex_null_flush(VkCommandBuffer cb) {   // the recording thread, before a draw or dispatch binds the pool; no lock held
    if (!cb || (!atomic_load_explicit(&g_np_ready, memory_order_acquire) &&
                !(g_pool_retry && g_pool_last_read <= vka_done()))) return;
    g_pool_retry = 0;
    atomic_store_explicit(&g_np_ready, 0, memory_order_relaxed);
    pthread_mutex_lock(&g_tmu);
    if (!g_set || !g_pfb_st) { pthread_mutex_unlock(&g_tmu); return; }
    for (int k = 0; k < g_nnp;) {
        int id = g_np[k];
        if (id <= 0 || id >= g_ntreg || !(g_pfb_st[id] & PFB_NULL) || g_treg[id].img || (uint32_t)id >= g_ntex_slots) { null_pend_drop(k); continue; }
        if (!g_tdflag || g_tdflag[id]) { k++; continue; }   // a new registration belongs to the next prepare
        uint64_t own = 0;
        vka_img *im = NULL;
        if (!storage_has_image(&g_treg[id], &im)) {
            // A direct view can upload a sparse image after prepare. A sibling
            // slot can use that exact image on its first read, before feedback arrives.
            // Keep GPU-written content behind the separate refresh policy.
            const treg_ent *e = &g_treg[id];
            if (!im || im->serial != e->t.serial) { k++; continue; }
            int ready = im->gpu_owned ? g_pool_refresh && im->gpu_first :
                im->mode == ST_SPARSE && im->inited && im->from_mem && !im->vretry && !im->wr_frame &&
                im->mem == e->t.mem && !img_pool_dead(im);
            if (!ready || treg_dead(id, e)) { k++; continue; }
            // Retry here after the last reader, including parked work. The normal
            // dirty list could rewrite this slot at the very next prepare.
            if (g_pool_last_read > vka_done()) { g_pool_retry = 1; k++; continue; }
            own = e->t.serial;
        }
        // Keep the slot queued through write_tex. A failed view can call null_pend_add again.
        // Leave it for a later notification instead of retrying the same ID inside this draw.
        VkWriteDescriptorSet w; VkDescriptorImageInfo ii; uint64_t ser = 0;
        write_tex(id, cb, &w, &ii, &ser);
        if (k < g_nnp && g_np[k] == id) {   // write_tex releases g_tmu while taking the image
            if (!ser && id < g_ntreg && g_treg[id].t.mem && !treg_dead(id, &g_treg[id])) k++;
            else null_pend_drop(k);
        }
        if (g_tdflag[id] || (own && (g_treg[id].t.serial != own || ser != own))) {
            g_pfb_st[id] |= PFB_NULL;   // write_tex let go of g_tmu and cleared this bit before publication
            continue;
        }
        if (ii.imageView && ii.imageView != g_null_view && slot_put_locked(0, id, ii.imageView, ser, 2)) {
            g_np_named++;
            pthread_mutex_unlock(&g_tmu); w.pImageInfo = &ii; vk.vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL); pthread_mutex_lock(&g_tmu);
        }
        if (k > g_nnp) k = g_nnp;
    }
    pthread_mutex_unlock(&g_tmu);
}
// Handle tables (DM_VK_POOL_HANDLES, live, default 1): a compute shader that reads the pool at IDs it loads from a uniform buffer (a table of handles: texture ID in the low
// 20 bits, sampler ID above) reads 0 through every slot still holding the null view, and the pool-read feedback makes those images only after the dispatch ran. A pass that
// runs once (Kirby Air Riders bakes each menu's vertex lighting with compute dc18 in one frame, its light textures read through the pool: 2D arrays the bake reads nowhere
// else) keeps that 0 for good. Before such a dispatch, the words of its uniform buffers that name a registered sampled texture with a registered sampler and a null slot get
// their image made and their slot written now (update-after-bind), as vka_tex_null_flush does. A word that only looks like a handle makes an image the game also registered
void vka_tex_handle_prefetch(VkCommandBuffer cb, const uint32_t *wd, size_t n) {   // the recording thread, before the dispatch; no lock held
    if (!cb || !n) return;
    pthread_mutex_lock(&g_tmu);
    if (!g_set || !g_pfb_st) { pthread_mutex_unlock(&g_tmu); return; }
    int made = 0; static uint64_t g_hp_made; static int nl;
    for (size_t i = 0; i < n && made < 256; i++) {
        uint32_t id = wd[i] & 0xFFFFFu, sid = wd[i] >> 20;
        if (!id || id >= (uint32_t)g_ntreg || id >= g_ntex_slots || sid >= (uint32_t)g_nsreg || sid >= g_nsamp_slots) continue;
        if (!(g_pfb_st[id] & PFB_NULL) || g_treg[id].img || !g_treg[id].t.serial || !g_treg[id].t.mem) continue;   // (no sampler check: the word may hold the ID alone, Kirby's bake ORs in the sampler from another word)
        if (treg_dead((int)id, &g_treg[id])) continue;
        g_pfb_st[id] |= PFB_WANT;
        VkWriteDescriptorSet w; VkDescriptorImageInfo ii; uint64_t ser = 0;
        write_tex((int)id, cb, &w, &ii, &ser);   // (lets g_tmu go while it makes the image)
        if (ii.imageView && ii.imageView != g_null_view && slot_put_locked(0, (int)id, ii.imageView, ser, 2)) {
            made++; g_hp_made++;
            if (nl < 16) { nl++; VLOGQ(pool, "handle table: texture ID %u serial %llu %ux%ux%u format %#x made before a compute pass read it through the pool (%llu so far; DM_VK_POOL_HANDLES=0 off)",
                                      id, (unsigned long long)ser, g_treg[id].t.d.width, g_treg[id].t.d.height, g_treg[id].t.d.depth, g_treg[id].t.d.format, (unsigned long long)g_hp_made); }
            pthread_mutex_unlock(&g_tmu); w.pImageInfo = &ii; vk.vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL); pthread_mutex_lock(&g_tmu);
        }
    }
    pthread_mutex_unlock(&g_tmu);
}
// DM_VK_ATLAS_PREFETCH (live, default 1): a data atlas (vktl_atlas_shape) is made when its sampled pool slot is written, so the first read through the pool finds it. Without
// it that read gets 0 and the image comes a frame or more later: a flash of wrong light (Ocarina of Time's cliffs in Hyrule Field, single-level BC5 maps and BC6H/BC7 arrays)
int light_atlas(const treg_ent *e) {
    const nvn_texdesc *d = &e->t.d;
    if (e->img || !e->t.mem || (d->flags && d->flags != NVN_TEXTURE_FLAGS_IMAGE) || (d->target != NVN_TEXTURE_TARGET_2D && d->target != NVN_TEXTURE_TARGET_2D_ARRAY)) return 0;
    int f = d->format;
    return vktl_atlas_shape(f == NVN_FORMAT_RGTC2_UNORM || f == NVN_FORMAT_RGTC2_SNORM, f == NVN_FORMAT_BPTC_UFLOAT || f == NVN_FORMAT_BPTC_SFLOAT,
                            f == NVN_FORMAT_BPTC_UNORM || f == NVN_FORMAT_BPTC_UNORM_SRGB, d->target == NVN_TEXTURE_TARGET_2D_ARRAY, d->depth, d->levels, d->samples);
}
// DM_VK_TEX_AHEAD=1 (live, default 0 until it is measured on a device with its bound on what is read): a block-compressed texture is made (and uploaded) at the first slot write after its registration, once the game was seen to read
// textures through the pool. Such a read has no binding the host sees, so without this the first one gets 0 and the image comes a frame or more later. A game that streams
// its textures registers a new one for every step of detail, and each step can show the surface black for a frame. Only block formats: nothing draws into them, so their
// texels are in the storage. Tried once a registration, so an image evicted later is made by its next read, as before, and not again and again. Bounded by vktl_ahead_ok,
// and off while memory is short
static int tex_ahead(int id, const treg_ent *e) {
    if (!g_pfb_st || !(g_pfb_st[id] & PFB_NEW)) return 0;
    g_pfb_st[id] &= (uint8_t)~PFB_NEW;
    vka_fmt f;
    if (e->img || !g_pfb_wants || !e->t.serial || !e->t.mem || img_pressed() || map_get(e->t.serial) || !VKA_ENV("DM_VK_TEX_AHEAD", 0)) return 0;
    if (!vka_fmt_of(e->t.d.format, &f) || !compressed(&f) || !vktl_ahead_ok(e->t.L.size, g_ahead_prep, g_ahead_unread, vka_n_ahead, g_ahead_read)) return 0;
    g_ahead_prep += e->t.L.size; g_ahead_unread += e->t.L.size;
    return 1;
}
// A prepare starts: its share is whole again, and the images made so and used since no longer count as unread. Caller holds g_tmu
void tex_ahead_begin(void) {
    g_ahead_prep = 0;
    if (!g_ahead_unread || !g_ntd) return;   // (nothing registered: nothing to decide)
    g_ahead_unread = 0;
    for (int i = 0; i < g_nlive; i++) if (g_live[i]->ahead_frame && !g_live[i]->pfb_frame && g_live[i]->last_frame <= g_live[i]->ahead_frame) g_ahead_unread += g_live[i]->L.size;
}
void write_tex(int id, VkCommandBuffer cb, VkWriteDescriptorSet *w, VkDescriptorImageInfo *ii, uint64_t *serial) {   // caller holds g_tmu; it is let go while the image is made. serial: the image's (0: the null view)
    treg_ent ent = g_treg[id], *e = &ent; int buffer = !e->img && vka_tex_id_is_buffer(id);   // (buffer: its view is of a copy, vka_tbuf.c "Buffer textures read through the pool")
    if (e->img && VKA_ENV("DM_VK_IMG_UPGRADE", 1)) e->t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // an image registration is image intent, with or without the texture's IMAGE flag
    // DM_VK_EAGER_TEX=1: the slot's image is made here (and uploaded) when it is not made yet. A texture a shader reads only through the pool (a bindless handle from a
    // record in a storage buffer, as agl / gsys lit materials read their lightmaps) has no other first use, and a slot written while its image is not made stays the null
    // view (reads 0) until something rewrites it (Ocarina of Time's lightmaps: black walls in Link's house). Default 0, only an image already made is named: making one for
    // every registered texture made an image of every texture the game holds in its pools, kept while the pool lives (vka_tex_prune_locked), on top of the pools themselves:
    // Ocarina of Time 6,000 images and 3.1-3.6 GiB of them in Link's house instead of 1,400 and 1.6 GiB, up to 4.5 GiB on a roam, and Android's low-memory killer closed it
    // (docs/reference/rendering.md "Textures read only through the pool were never made", issue #97). Open: make such a texture at its first read through the pool
    // A slot the GPU read through the pool while it held the null view (PFB_WANT, "Texture pool reads") is made here as a first use: the image the read asked for
    int want = g_pfb_st && (g_pfb_st[id] & PFB_WANT), eager = !buffer && (want || VKA_ENV("DM_VK_EAGER_TEX", 0));
    int atlas = atlas_prefetch() && light_atlas(e) && vktl_atlas_room(g_atlas_bytes, g_atlas_lim);
    if (atlas) eager = 1;
    if (want) g_pfb_st[id] &= (uint8_t)~PFB_WANT;
    // A texture object whose storage and shape a live image already holds (another texture object over the same storage drew it or uploaded it) reads that image now:
    // vka_tex_get takes the image without making one ("Texture objects over storage an image holds", docs/reference/rendering.md)
    if (!eager && !buffer && storage_has_image(e, NULL)) eager = 1;
    int ahead = !eager && !buffer && tex_ahead(id, e); if (ahead) eager = 1;
    vka_img *im = NULL;
    if (eager) {
        pthread_mutex_unlock(&g_tmu);
        nvn_pool_use(1);
        g_first_sampled = !e->img;   // (a texture ID in the sampled table: a first use here is a sample, nvn2_sampled_content)
        im = treg_dead(id, e) ? NULL : vka_tex_get(&e->t, cb);
        g_first_sampled = 0;
        nvn_pool_use(0);
        if (im) {
            pthread_mutex_lock(&g_tmu); im->holds++;
            if (atlas && !im->atlas_bytes) { im->atlas_bytes = im->bytes; g_atlas_bytes += im->bytes; }
            if (ahead) { im->ahead_frame = im->last_frame; vka_n_ahead++; g_ahead_b += im->bytes; }
            pthread_mutex_unlock(&g_tmu);
        }
    } else {
        smap_ent *se = e->t.serial ? map_get(e->t.serial) : NULL;
        im = se ? se->im : NULL;
        if (im) im->holds++;
        pthread_mutex_unlock(&g_tmu);
    }
    // (img_storage_upgrade runs without nvn_pool_use: it copies image to image and never reads the storage)
    if (im && e->img && im->m.z) { pthread_mutex_lock(&g_tmu); img_own(im, cb); pthread_mutex_unlock(&g_tmu); }   // (shaders write it: memory of its own first)
    if (im && e->img && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { pthread_mutex_lock(&g_tmu); img_storage_upgrade(im, cb, VK_FORMAT_UNDEFINED); pthread_mutex_unlock(&g_tmu); }
    if (im && !e->img) { pthread_mutex_lock(&g_tmu); VkFormat need = sampled_need(view_fmt(e, im).view, im); if (need) img_remake(im, cb, need, 0); pthread_mutex_unlock(&g_tmu); }
    if (im && e->img) { VkFormat need = img_view_learn(e, im); if (need) { pthread_mutex_lock(&g_tmu); img_storage_upgrade(im, cb, need); pthread_mutex_unlock(&g_tmu); } }
    VkImageView view = buffer ? vka_tbuf_pool_view(id, cb) : (im && !treg_dead(id, e)) ? view_of(e, im, -1, 0, VK_FORMAT_UNDEFINED, NULL) : VK_NULL_HANDLE;
    if (!view) view = g_null_view;
    *serial = view != g_null_view && im ? im->serial : 0;
    pthread_mutex_lock(&g_tmu);
    if (im && view != g_null_view) { if (e->img) im->store_named = 1; else im->pool_named = 1; }
    if (g_pfb_st && !e->img) {   // (whether the slot holds the null view: a pool read of it asks for its image, pfb_hit)
        if (buffer && view != g_null_view && !buffer_class_locked(id, e)) view = g_null_view;
        if (view == g_null_view) g_pfb_st[id] |= PFB_NULL; else g_pfb_st[id] &= (uint8_t)~PFB_NULL;
        if (view == g_null_view && !buffer && e->t.mem && !treg_dead(id, e)) {
            null_pend_add(id);   // (named as soon as an image of its storage and shape is made: vka_tex_null_flush)
            // DM_VK_PFB_LOG also logs these writes (a quarter of its lines): why the slot got the null view
            static int nw; if (nw < VKA_ENV("DM_VK_PFB_LOG", 0) / 4) { nw++; vka_fmt f; int same = 0, lk; smap_ent *se = map_get(e->t.serial);
                if (vka_fmt_of(e->t.d.format, &f)) for (vka_img *o = live_first(e->t.mem, &lk); o && !same; o = live_next(o, e->t.mem, &lk)) if (same_shape(o, &e->t, &f, 1)) same = o->gpu_owned ? 2 : 1;
                VLOG("pfb log: frame %llu texture ID %d serial %llu format %#x %ux%u storage %p written with the null view (%s): its serial %s; a live image of its storage and shape %s",
                     (unsigned long long)vka_frame(), id, (unsigned long long)e->t.serial, e->t.d.format, e->t.d.width, e->t.d.height, (void *)e->t.mem, eager ? "eager" : "named only",
                     im ? "has an image" : se ? "was refused one" : "has none", same == 2 ? "exists (GPU-drawn)" : same ? "exists (from storage)" : "does not exist"); }
        }
        if (want && im) { g_pfb_made++; g_pfb_made_b += im->bytes; if (g_pfb_st[id] & PFB_MADE) g_pfb_again++; g_pfb_st[id] |= PFB_MADE; }   // (again: an ID whose image a read made before, evicted since)
    }
    if (idlog_id(id)) {
        const char *why = want ? "wanted by a pool read" : eager ? "eager" : "named only";
        if (view == g_null_view || buffer) VLOG("id log: frame %llu ID %d slot write: serial %llu, %s: %s", (unsigned long long)vka_frame(), id, (unsigned long long)e->t.serial, why, view == g_null_view ? "the null view" : "a buffer copy");
        else VLOG("id log: frame %llu ID %d slot write: serial %llu, %s: image serial %llu (first content mode %d, GPU-written %d)", (unsigned long long)vka_frame(), id,
                  (unsigned long long)e->t.serial, why, (unsigned long long)im->serial, im->mode, im->gpu_owned);
    }
    im_unhold_locked(im);
    if (im && e->img) { pthread_mutex_unlock(&g_tmu); vka_img_written(im, VKA_SUP_BIND); pthread_mutex_lock(&g_tmu); }   // an image registration: shaders write it (vka_tex_id_view)
    *ii = (VkDescriptorImageInfo){VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = e->img ? 2 : 0, .dstArrayElement = (uint32_t)id, .descriptorCount = 1,
                                .descriptorType = e->img ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = ii};
}

// ---------- What each slot of the pool tables holds ----------
// The pool tables (set 1: the sampled table, binding 0, and the image table, binding 2) are one update-after-bind set that every command buffer in flight reads.
// UPDATE_UNUSED_WHILE_PENDING lets a slot be written while command buffers are pending only when none of them uses it; a shader that reads texture ID i through the pool
// (a bindless handle from memory: GPU-driven materials) uses slot i, and the host cannot know which IDs a pending part reads. Until 2026-11-10 every direct binding of a
// texture (id_view, at each draw or dispatch that named it) wrote its slot with the view in that binding's shape and class: a compute pass that binds a texture as a
// storage image in another format, or a shader that samples it as another type, wrote another view into the slot than a draw before it, and back again at the next
// binding of the first kind, while the parts recorded before were already on the GPU reading that slot. With GPU waits on, Mario Kart World 1.8.0's frames alternate
// between queue 1's render parts and queue 6's compute parts up to six times, each handed to the queue as soon as it is recorded (the GPU idles, so it runs each part
// while the next one, of the other queue, is recorded and rewrites the slots the running one reads). Now a slot holds one view: the texture's own (its registration's
// type, format and range: what write_tex writes at a submission's start), written only when it changes (a first image, an image made again); a binding's own view goes
// only into that draw's descriptors. g_sv: the view each slot was last written with and its image's serial (under g_tmu; a view handle may be reused once its image is
// gone, a serial never is). DM_VK_POOL_SLOT_BIND=1 (live) writes the binding's view as before
vkps g_sv[3];   // bindings 0 (sampled) and 2 (images) (vka_poolslot.h)
struct ao_state g_ao;
static unsigned g_ao_load;

static int atlas_cmp(const void *a, const void *b) {
    uint64_t x = ((const atlas_image *)a)->serial, y = ((const atlas_image *)b)->serial;
    return (x > y) - (x < y);
}
static atlas_image *atlas_find(uint64_t serial) {
    if (!serial || !g_ao.n) return NULL;
    atlas_image key = {.serial = serial};
    return bsearch(&key, g_ao.im, g_ao.n, sizeof key, atlas_cmp);
}
static void atlas_note(atlas_image *a, int event, uint64_t ns) {
    if (ns >= g_ao.end) return;
    a->count[event]++;
    if (!a->first || ns < a->first) a->first = ns;
    if ((event == AO_POOL || event == AO_DIRECT) && (!a->read || ns < a->read)) {
        a->read = ns;
        a->path = event;
    }
}
void atlas_event(uint64_t serial, int event) {
    if (event == AO_REGISTER) {
        smap_ent *e = map_get(serial);
        if (e && e->im) serial = e->im->serial;
    }
    atlas_image *a = atlas_find(serial);
    if (a) atlas_note(a, event, now_ns());
}
static int atlas_view(const vka_img *im, VkImageView view) {
    for (const view_ent *v = im->views; v; v = v->next) if (v->v == view) return 1;
    return 0;
}
void vka_atlas_draw(const vka_atlas_binding *bindings, unsigned n) {
    pthread_mutex_lock(&g_tmu);
    g_ao.draw++;
    for (unsigned i = 0; i < n && g_ao.n; i++) {
        const vka_atlas_binding *b = &bindings[i];
        const treg_ent *e = direct_texture(b->id);
        smap_ent *se = e ? map_get(e->t.serial) : NULL;
        vka_img *im = se ? se->im : NULL;
        // The game can re-register the ID between resolution and emission.
        // Only attribute the actual view written into this command.
        if (!im || !atlas_view(im, b->view)) {
            im = NULL;
            for (int j = 0; j < g_nlive; j++) if (atlas_view(g_live[j], b->view)) { im = g_live[j]; break; }
        }
        if (!im) { g_ao.incomplete = 1; continue; }
        atlas_image *a = atlas_find(im->serial);
        if (a && a->draw != g_ao.draw) { // one command can bind several views of the same image
            a->draw = g_ao.draw;
            atlas_note(a, AO_DIRECT, now_ns());
        }
    }
    pthread_mutex_unlock(&g_tmu);
}
// The game supplies no area ID. Mark first content of non-candidates, excluding
// moves and re-uploads. Also mark 64 MiB in case a small image precedes the burst.
void atlas_arrival(const vka_img *im) {
    if (g_ao.burst || !im->bytes || atlas_find(im->serial)) return;
    uint64_t ns = now_ns();
    if (ns >= g_ao.end) return;
    if (!g_ao.arrival) g_ao.arrival = ns;
    g_ao.made += im->bytes;
    if (g_ao.made >= (64ull << 20)) g_ao.burst = ns;
}
static uint32_t atlas_ver(uint32_t id) {
    return g_tver ? atomic_load_explicit(&g_tver[id], memory_order_relaxed) : 0;
}
static void atlas_watch(uint32_t id) {
    if (g_ao.ns == g_ao.cap) {
        unsigned cap = g_ao.cap ? g_ao.cap * 2 : 64;
        atlas_slot *s = realloc(g_ao.slot, cap * sizeof *s);
        if (!s) { g_ao.incomplete = 1; return; }
        g_ao.slot = s;
        g_ao.cap = cap;
    }
    g_ao.slot[g_ao.ns++] = (atlas_slot){.id = id};
}
static void atlas_write(int binding, uint32_t id, uint64_t serial) {
    atlas_image *a = atlas_find(serial);
    if (!a) return;
    atlas_note(a, AO_WRITE, now_ns());
    if (binding) return;
    for (unsigned i = 0; i < g_ao.ns; i++) if (g_ao.slot[i].id == id) return;
    atlas_watch(id);
}
// Feedback bits name IDs, not serials. Preserve the descriptor at the copy,
// even when that ID is registered again before the fence retires. A rewrite
// while pending can still make attribution ambiguous (update after bind).
static void atlas_capture(unsigned k) {
    uint64_t ns = now_ns();
    if (ns >= g_ao.end) return;
    g_ao.capture[k] = ns;
    for (unsigned i = 0; i < g_ao.ns; i++) {
        atlas_slot *s = &g_ao.slot[i];
        s->serial[k] = vkps_serial(&g_sv[0], s->id);
        s->ver[k] = atlas_ver(s->id);
    }
}
static void atlas_feedback(unsigned k, const uint32_t *bits) {
    uint64_t ns = g_ao.capture[k];
    if (!ns) return;   // copy from before the load
    g_ao.capture[k] = 0;
    g_ao.copies++;
    for (uint32_t j = 0; j < g_pfb_r[k].n / 4; j++) g_ao.hits += __builtin_popcount(bits[j]);
    for (unsigned i = 0; i < g_ao.ns; i++) {
        atlas_slot *s = &g_ao.slot[i];
        if (s->id / 32 >= g_pfb_r[k].n / 4 || !(bits[s->id / 32] & (1u << (s->id % 32)))) continue;
        if (s->serial[k] != vkps_serial(&g_sv[0], s->id) || s->ver[k] != atlas_ver(s->id)) g_ao.changed++;
        atlas_image *a = atlas_find(s->serial[k]);
        if (a) atlas_note(a, AO_POOL, ns);
    }
}

static void atlas_at(char *buf, size_t n, uint64_t when, uint64_t bytes) {
    if (when) snprintf(buf, n, "%.2f MiB (%llu B) at +%.3f s", bytes / 1048576., (unsigned long long)bytes, (when - g_ao.start) / 1e9);
    else snprintf(buf, n, "n/a");
}
void atlas_finish(void) {
    if (!g_ao.start) return;
    // Pick up already-completed copies without consuming them for the cache or waiting.
    unsigned pending = 0;
    for (unsigned k = 0; k < PFB_RING; k++) if (g_ao.capture[k]) {
        if (g_pfb_r[k].fence <= vka_done()) atlas_feedback(k, (const uint32_t *)(g_pfb_ring.ptr + (size_t)k * PFB_BYTES));
        else pending++;
    }
    uint64_t total = 0, again = 0, never = 0, arrival = 0, burst = 0, counts[AO_EVENTS] = {0};
    unsigned nr = 0, nw = 0, nu = 0;
    const atlas_image *first[8] = {0};
    for (unsigned i = 0; i < g_ao.n; i++) {
        atlas_image *a = &g_ao.im[i];
        total += a->bytes;
        for (int j = 0; j < AO_EVENTS; j++) counts[j] += a->count[j];
        if (a->count[AO_REGISTER] || a->count[AO_WRITE] || a->count[AO_UPLOAD]) nw++;
        if (!a->first) { nu++; never += a->bytes; }
        if (!a->first || a->first > g_ao.arrival) arrival += a->bytes;
        if (!a->first || a->first > g_ao.burst) burst += a->bytes;
        if (!a->read) continue;
        nr++; again += a->bytes;
        for (int j = 0; j < 8; j++) if (!first[j] || a->read < first[j]->read) {
            for (int l = 7; l > j; l--) first[l] = first[l-1];
            first[j] = a;
            break;
        }
    }
    char when[40] = "n/a", at[64], batch[64];
    if (nr) snprintf(when, sizeof when, "+%.3f s", (first[0]->read - g_ao.start) / 1e9);
    atlas_at(at, sizeof at, g_ao.arrival, arrival);
    atlas_at(batch, sizeof batch, g_ao.burst, burst);
    VLOG("[atlas-observe] load #%u: candidates %u (%.2f MiB); read again %u (%.2f MiB) first at %s; written/rebound %u; never touched %u (%.2f MiB); "
         "untouched at arrival %s, at 64 MiB %s; events pool/direct/register/write/upload %llu/%llu/%llu/%llu/%llu; feedback %d copies %u IDs %llu pending %u deferred %llu changed %u%s",
         g_ao_load, g_ao.n, total / 1048576., nr, again / 1048576., when, nw, nu, never / 1048576., at, batch,
         (unsigned long long)counts[0], (unsigned long long)counts[1], (unsigned long long)counts[2], (unsigned long long)counts[3], (unsigned long long)counts[4],
         atomic_load(&g_pfb), g_ao.copies, (unsigned long long)g_ao.hits, pending, (unsigned long long)(g_pfb_skip - g_ao.skipped),
         g_ao.changed, g_ao.incomplete || g_slots_incomplete ? " INCOMPLETE" : "");
    for (int i = 0; i < 8 && first[i]; i++) {
        const atlas_image *a = first[i];
        VLOG("[atlas-observe] load #%u serial %llu %.3f MiB format %#x read +%.3f s via %s, first touch +%.3f s, storage %llu stamp %llu slot %u gen %u",
             g_ao_load, (unsigned long long)a->serial, a->bytes / 1048576., a->format, (a->read - g_ao.start) / 1e9, a->path == AO_POOL ? "pool" : "direct",
             (a->first - g_ao.start) / 1e9, (unsigned long long)a->pgen, (unsigned long long)a->stamp, a->id, a->ver);
    }
    atomic_store(&vka_atlas_active, 0);
    free(g_ao.im);
    free(g_ao.slot);
    memset(&g_ao, 0, sizeof g_ao);
}
void vka_atlas_report(void) {
    if (!vka_atlas_on()) return;
    pthread_mutex_lock(&g_tmu);
    atlas_finish();
    pthread_mutex_unlock(&g_tmu);
}
void atlas_start(uint64_t since) {
    atlas_finish();
    if (++g_ao_load == 1) atexit(vka_atlas_report);
    g_ao.start = now_ns();
    g_ao.end = g_ao.start + 120000000000ull;
    g_ao.skipped = g_pfb_skip;
    unsigned cap = 0;
    // The working-set fall precedes the detector's rising edge. last_frame
    // includes preparations as well as actual uses, so err toward exclusion.
    for (int id = 1; id < g_ntreg && (uint32_t)id < g_sv[0].n; id++) {
        const treg_ent *te = &g_treg[id];
        uint64_t serial = vkps_serial(&g_sv[0], id);
        if (!serial || !te->t.serial || te->img) continue;
        smap_ent *se = map_get(te->t.serial);
        vka_img *im = se ? se->im : NULL;
        if (!im || !im->inited || serial != im->serial || im->last_frame >= since || im->pfb_frame >= since || !im->bytes ||
            !im->from_mem || (im->mode != ST_TRACK && im->mode != ST_FILL) || im->gpu_owned || im->wr_frame ||
            im->block_source || im->wt || im->is_video || im->par || im->nkids || im->holds || im->pdead || !im->mem ||
            (te->t.pool && te->pgen && nvn_pool_live(te->t.pool, NULL, NULL) != te->pgen) ||
            (im->pool && im->pgen && nvn_pool_live(im->pool, NULL, NULL) != im->pgen) || probe_gpu((uintptr_t)im->mem, im->L.size)) continue;
        if (!atlas_view(im, (VkImageView)g_sv[0].e[id].v)) { g_ao.incomplete = 1; continue; }
        if (g_ao.n == cap) {
            cap = cap ? cap * 2 : 64;
            atlas_image *a = realloc(g_ao.im, cap * sizeof *a);
            if (!a) { g_ao.incomplete = 1; break; }
            g_ao.im = a;
        }
        g_ao.im[g_ao.n++] = (atlas_image){.serial = serial, .bytes = im->bytes, .format = im->d.format, .pgen = im->pgen, .stamp = im->stamp,
                                          .id = id, .ver = atlas_ver(id)};
    }
    if (g_ao.n) {
        qsort(g_ao.im, g_ao.n, sizeof *g_ao.im, atlas_cmp);
        unsigned n = 1;
        for (unsigned i = 1; i < g_ao.n; i++) if (g_ao.im[i].serial != g_ao.im[n-1].serial) g_ao.im[n++] = g_ao.im[i];
        g_ao.n = n;
        // Include alias descriptors even if their registrations have already changed.
        for (uint32_t id = 1; id < g_sv[0].n; id++) if (atlas_find(vkps_serial(&g_sv[0], id))) atlas_watch(id);
    }
    atomic_store(&vka_atlas_active, 1);
}

// pool_named remembers even a slot since rewritten. Exclude every image a slot still holds, including
// delayed swaps whose registration already names something else. Only single-serial images can compete.
void rc_slots(void) {
    for (int i = 0; i < g_nlive; i++) g_live[i]->rc_named = 0;
    for (int b = 0; b <= 2; b += 2) for (uint32_t id = 1; id < g_sv[b].n; id++) {
        uint64_t serial = vkps_serial(&g_sv[b], id);
        smap_ent *e = serial ? map_get(serial) : NULL;
        if (e && e->im) e->im->rc_named = 1;
    }
}
void vka_tex_slot_counts(uint64_t *writes, uint64_t *changes) { pthread_mutex_lock(&g_tmu); *writes = g_sv[0].writes + g_sv[2].writes; *changes = g_sv[0].changes + g_sv[2].changes; pthread_mutex_unlock(&g_tmu); }
// Slot id of binding b will hold v: 1 = write it (another view than it holds, or not known yet), 0 = it holds v already. why: 1 a binding, 2 a submission's start
int slot_put_locked(int b, int id, VkImageView v, uint64_t serial, int why) {
    if (b < 0 || b > 2 || id <= 0 || !v) return v != VK_NULL_HANDLE;
    const void *old = NULL;
    if (!vkps_put(&g_sv[b], (uint32_t)id, (const void *)v, serial, &old)) return 0;
    if ((uint32_t)id >= g_sv[b].n) g_slots_incomplete = 1;   // vkps_put could not record this descriptor
    if (vka_atlas_on()) atlas_write(b, id, serial);
    if (old) vka_qtrace(QT_SLOT, (uint64_t)why, 0, (uint64_t)(uintptr_t)old, (uint32_t)b, (uint32_t)id, 0, 0, (const volatile void *)v);
    return 1;
}
static void move_slot(int b, uint32_t id, VkImageView view, uint64_t serial) {
    VkDescriptorImageInfo di = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = (uint32_t)b, .dstArrayElement = id, .descriptorCount = 1,
                               .descriptorType = b ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &di};
    slot_put_locked(b, (int)id, view, serial, 2);
    vk.vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
}
// Index each pool table once per ordinary pass, under g_tmu. Up to 64 KiB of
// bucket heads per binding, then one link per slot. Zero is never a slot.
// -1: ambiguous or unknown, 0: unused, 1: named (rewrite if given a replacement).
int drain_view(drain_slots *slots, uint64_t serial, VkImageView old, VkImageView replacement) {
    if (!g_set) return 0;
    if (slots->failed) return -1;
    int named = 0;
    for (int b = 0; b <= 2; b += 2) {
        uint32_t n = g_sv[b].n;
        if (!n) continue;
        uint32_t heads = n < 16384 ? n : 16384;   // both powers of two
        uint32_t *links = slots->links[b];
        if (!links) {
            links = slots->links[b] = calloc(heads + (size_t)n, sizeof *links);
            if (!links) { slots->failed = 1; return -1; }
            for (uint32_t id = 1; id < n; id++) if (g_sv[b].e[id].v) {
                size_t h = vksm_hslot((uintptr_t)g_sv[b].e[id].v, heads);
                links[heads + id] = links[h]; links[h] = id;
            }
        }
        for (uint32_t id = links[vksm_hslot((uintptr_t)old, heads)]; id; id = links[heads + id]) {
            vkps_ent slot = g_sv[b].e[id];
            if (slot.v != (const void *)old) continue;
            if (slot.serial != serial) return -1;
            named = 1;
            if (replacement) move_slot(b, id, replacement, serial);
        }
    }
    return named;
}
// Check the actual slots during reservation (n == NULL), then replace their
// views in the same list order. A different serial with the same handle can
// mean revival or handle reuse. Leave that block alone in either case. Under
// g_tmu no other writer can change a slot between these two passes.
move_slots_result move_slots(const vka_img *im, const vka_img *n, load_budget *idle) {
    if (!im->views || !g_set) return MOVE_SLOTS_OK;
    // Reserve visits for both validation and replacement. Charge all slots of this serial as potential writes.
    // A matching serial alone is conservative. A foreign serial naming this image's view still vetoes the move.
    if (idle && !vktl_pack_visits(&idle->visits, g_sv[0].n, g_sv[2].n)) return MOVE_SLOTS_BUDGET;
    for (int b = 0; b <= 2; b += 2) for (uint32_t id = 1; id < g_sv[b].n; id++) {
        vkps_ent slot = g_sv[b].e[id];
        if (!slot.v) continue;
        if (!n && slot.serial == im->serial) {
            if (idle && !idle->writes) return MOVE_SLOTS_BUDGET;
            if (idle) idle->writes--;
            continue;
        }
        if (n && slot.serial != im->serial) continue;
        view_ent *v = im->views, *w = n ? n->views : NULL;
        while (v && (const void *)v->v != slot.v) { v = v->next; if (w) w = w->next; }
        if (!v) continue;
        if (!n) return MOVE_SLOTS_CONFLICT;
        move_slot(b, id, w->v, slot.serial);
    }
    return MOVE_SLOTS_OK;
}
// DM_VK_POOL_HANDLES_LOG=<lines> (live) with DM_VK_BIND_LOG=<compute key>: each dispatch of that shader logs the handles of its uniform buffers that name a registered
// texture and sampler, and what the texture ID's pool slot names at record time (a diagnostic: which image a pass that reads the pool reads)
void vka_tex_handle_log(const uint32_t *wd, size_t n, uint64_t key, int buf) {
    pthread_mutex_lock(&g_tmu);
    static int nl; uint64_t fr = vka_frame(), done = vka_done();
    for (size_t i = 0; i < n && g_set && nl < VKA_ENV("DM_VK_POOL_HANDLES_LOG", 0); i++) {
        uint32_t id = wd[i] & 0xFFFFFu, sid = wd[i] >> 20;
        // (the word may hold the texture ID alone: Kirby's bake ORs in the sampler from another word)
        if (!id || id >= (uint32_t)g_ntreg || id >= g_ntex_slots || sid >= (uint32_t)g_nsreg || sid >= g_nsamp_slots) continue;
        const treg_ent *e = &g_treg[id]; if (e->img || !e->t.serial || !e->t.mem) continue;
        uint64_t ss = vkps_serial(&g_sv[0], id); smap_ent *se = map_get(e->t.serial); vka_img *own = se ? se->im : NULL;
        vka_img *si = NULL; smap_ent *ses = ss ? map_get(ss) : NULL; if (ses) si = ses->im;
        int zomb = 0; for (int z = 0; !si && ss && z < g_nzomb; z++) if (g_zomb[z].im->serial == ss && !g_zomb[z].swapped) { si = g_zomb[z].im; zomb = 1; }
        if (!si && own && own->serial == ss) si = own;
        nl++;
        VLOG("handle log: frame %llu %016llx b%d word %zu: ID %u sampler %u texture serial %llu format %#x %ux%ux%u levels %u storage %p pool %s | own image %llu | slot image %llu %s%s mode %d gpu %d drawn %llu first fence %llu (done %llu) %ux%u layers %u",
             (unsigned long long)fr, (unsigned long long)key, buf, i, id, sid, (unsigned long long)e->t.serial, e->t.d.format, e->t.d.width, e->t.d.height, e->t.d.depth, e->t.d.levels, (void *)e->t.mem,
             treg_dead((int)id, e) ? "dead" : "live", (unsigned long long)(own ? own->serial : 0), (unsigned long long)ss,
             !ss ? "(null view)" : !si ? "(GONE: not in the maps)" : zomb ? "(zombie)" : "", g_pfb_st && (g_pfb_st[id] & PFB_NULL) ? " pfb-null" : "",
             si ? si->mode : -1, si ? si->gpu_owned : -1, (unsigned long long)(si ? si->wr_frame : 0), (unsigned long long)(si ? si->first_fence : 0), (unsigned long long)done,
             si ? si->w : 0, si ? si->h : 0, si ? si->layers : 0);
    }
    pthread_mutex_unlock(&g_tmu);
}
// A slot that names an image and gets another one whose first content is not on the GPU yet (DM_VK_POOL_SWAP_LATE, live, default 1, 0 = written at once as before 0.3.45-aw28; docs/reference/rendering.md "A texture
// ID registered again reads black for a frame"). Every part handed to the GPU reads the pool set when it runs, not when it was recorded, so a part recorded before the
// one that holds the new image's first content samples the new image before that content: what the texture lights is black for that frame (Ocarina of Time moves its
// baked-lighting atlases to new storage and registers them again under the same texture IDs, twice four frames apart; it submits six parts a frame and the GPU runs
// up to two frames behind the recording). On NVN the registration is safe at once, because the new texture's storage holds its texels already. So
// the prepare leaves such a slot on the image it names (kept alive: zomb_keep_locked) and marks the ID dirty again at every prepare until the parts before the new
// image's first content are done, then writes it. Nothing waits; after LATE_FRAMES frames it is written anyway. Until then the part being recorded samples the old
// image too: the same texels when the game moved a texture, the ID's previous texture for those frames when it gave the ID to another one.
// g_late: the texture IDs put off: the slot's image (old), the new one, the frame it was first put off and the prepare that last looked. Caller holds g_tmu.
// 0 = write the slot now, 1 = put off (the caller marks the ID dirty again), 2 = put off earlier in this same prepare. The slot write at a draw's own binding
// (vka_tex_id_view) is not put off. ponytail: 64 IDs at a time, more are written at once; raise it if a game moves more textures in one frame
static struct { int id; uint64_t old, ser, frame, prep; } g_late[64];
static int g_nlate;
uint64_t g_late_n, g_late_gaveup, g_prep_n, g_late_other;
int slot_late_locked(int id, uint64_t serial, uint64_t fresh, VkImageView v) {
    int k = 0; while (k < g_nlate && g_late[k].id != id) k++;
    if (k < g_nlate && g_late[k].prep == g_prep_n) return 2;
    uint64_t old = vkps_serial(&g_sv[0], (uint32_t)id), done = vka_done(), fr = vka_frame();
    smap_ent *se = map_get(serial); vka_img *im = se ? se->im : NULL;
    int late = im && vkps_late(old, serial, im->first_fence, done), same = im && vkps_late_view(&g_sv[0], (uint32_t)id, (const void *)v, serial, im->swap_fence, done), on = VKA_ENV("DM_VK_POOL_SWAP_LATE", 1) != 0;
    if (late && fresh && vkps_ready(serial == fresh, g_pool_last_read, vka_rp_prep_fence(), im->first_fence, done)) late = 0;
    late |= same;
    if (k < g_nlate) {   // put off at an earlier prepare
        if (g_late[k].ser != serial) { g_late[k].ser = serial; g_late[k].frame = fr; }   // (registered again meanwhile: the wait is for this image's content now)
        if (late && on && fr < g_late[k].frame + LATE_FRAMES) { g_late[k].prep = g_prep_n; return 1; }
        if (late) g_late_gaveup++;
        if (idlog_id(id)) VLOG("id log: frame %llu ID %d slot write: image serial %llu written now over serial %llu, put off since frame %llu: %s", (unsigned long long)fr, id, (unsigned long long)serial,
                               (unsigned long long)old, (unsigned long long)g_late[k].frame, late ? "the parts before its first content are still not done" : "the parts before its first content are done");
        g_late[k] = g_late[--g_nlate];
        return 0;
    }
    if (!late) return 0;
    // Only a texture the game moved: the slot's image has the new one's shape and format and its pool is live (DM_VK_POOL_SWAP_LATE_SAME, live, default 1). A texture
    // ID the game gave to another texture (a new scene's, often over a pool that was finalized) gets its new image at once: the old image is another texture, and a pass
    // that runs once in those frames keeps what it read for good. Kirby Air Riders gives the race's texture IDs to the Air Ride menu's light probes after a race and bakes
    // the menu's vertex lighting from them in one frame (compute dc18): the bake read the race's textures and the menu stayed over-lit, cyan or grey until a restart
    if (on && !same && VKA_ENV("DM_VK_POOL_SWAP_LATE_SAME", 1)) {
        vka_img *o = NULL; smap_ent *os = map_get(old); if (os) o = os->im;
        for (int z = 0; !o && z < g_nzomb; z++) if (g_zomb[z].im->serial == old && !g_zomb[z].swapped) o = g_zomb[z].im;
        // And among the live images: a texture ID registered again lets its old serial's map entry go at once while the image lives on (Ocarina of Time's baked-lighting
        // atlases, re-registered every 14-18 frames: the image goes two or three registrations later). Not found, the slot took the new image at once and the parts on the
        // GPU before its first content (held at a gate) sampled it unwritten: neon or missing ice in Zora's Domain. Only a pool-named image that is no level child: let go while the
        // write is put off, it stays as a zombie (zomb_keep_locked, zomb_poll_locked). The put-off still needs the same shape and a live pool (moved, below), as for an image
        // found in the map. DM_VK_POOL_SWAP_LATE_LIVE (live, default 1; 0 = map and zombies only, as before). Kirby Air Riders' race-to-menu (its menu lighting baked once from
        // pool reads) never reached this path on 2026-12-06: no differing-image late swap in boot plus three races, menus the same with 0 and 1; that shows the path did not run
        // there, not that it is safe where it does. ponytail: a scan of the live list, only for a late write
        int live_scan = VKA_ENV("DM_VK_POOL_SWAP_LATE_LIVE", 1);
        for (int i = 0; !o && live_scan && i < g_nlive; i++) if (g_live[i]->serial == old && g_live[i]->pool_named && !g_live[i]->par) o = g_live[i];
        int moved = o && o->d.format == im->d.format && o->d.target == im->d.target && o->d.width == im->d.width && o->d.height == im->d.height &&
                    o->d.depth == im->d.depth && o->d.levels == im->d.levels && !img_pool_dead(o);
        if (!moved) {
            uint64_t n = ++g_late_other;
            if (n <= 8 || !(n & (n - 1))) VLOGQ(pool, "pool slot %d: a new image (serial %llu, %ux%u format %#x) replaces serial %llu (%s): written at once, the ID went to another texture (%llu so far)",
                                               id, (unsigned long long)serial, im->w, im->h, im->d.format, (unsigned long long)old,
                                               !o ? "not found" : img_pool_dead(o) ? "its pool was finalized" : "another shape or format", (unsigned long long)n);
            if (idlog_id(id)) VLOG("id log: frame %llu ID %d slot write: image serial %llu replaces serial %llu (%s): written at once", (unsigned long long)vka_frame(), id, (unsigned long long)serial,
                                   (unsigned long long)old, !o ? "not found" : img_pool_dead(o) ? "its pool was finalized" : "another shape or format");
            return 0;
        }
    }
    on = on && g_nlate < 64;
    if (idlog_id(id)) VLOG("id log: frame %llu ID %d slot write: image serial %llu replaces serial %llu; its first content is in fence %llu and the newest fence done is %llu: the parts between read the slot before that content (%s)",
                           (unsigned long long)fr, id, (unsigned long long)serial, (unsigned long long)old, (unsigned long long)im->first_fence, (unsigned long long)done, on ? "put off until they are done" : "written at once");
    if (!on) return 0;
    g_late[g_nlate].id = id; g_late[g_nlate].old = old; g_late[g_nlate].ser = serial; g_late[g_nlate].frame = fr; g_late[g_nlate++].prep = g_prep_n;
    if (same) {
        extern int vka_ind_watch(void); static uint64_t ns; ns++;
        if (ns <= 4 || !(ns & (ns - 1)) || (vka_ind_watch() && ns < 2000)) VLOGQ(pool, "pool slot %d: serial %llu (%ux%u format %#x) has new levels, filled in fence %llu while the newest done is %llu: frame %llu, the slot keeps the old ones until the parts between are done (%llu so far)",
            id, (unsigned long long)serial, im->d.width, im->d.height, im->d.format, (unsigned long long)im->swap_fence, (unsigned long long)done, (unsigned long long)fr, (unsigned long long)ns);
        return 1;
    }
    uint64_t n = ++g_late_n;
    if (n <= 4 || !(n & (n - 1))) VLOGQ(pool, "pool slot %d: a new image (serial %llu, %ux%u format %#x) replaces the one it names (serial %llu) while fences %llu to %llu are not done: written once they are, so no part on the GPU samples it before its first content (%llu so far, %llu written after %d frames without that; %llu images kept past their release; DM_VK_POOL_SWAP_LATE=0 writes at once)",
                                       id, (unsigned long long)serial, im->w, im->h, im->d.format, (unsigned long long)old, (unsigned long long)(done + 1), (unsigned long long)(im->first_fence - 1), (unsigned long long)n, (unsigned long long)g_late_gaveup, LATE_FRAMES, (unsigned long long)g_zomb_n);
    return 1;
}
int late_names(uint64_t serial) { for (int k = 0; k < g_nlate; k++) if (g_late[k].old == serial) return 1; return 0; }   // (img_movable; caller holds g_tmu)
// The slots that still name an image destroyed now get the null descriptor: kept, they named freed memory. A pool read of one lost the device on a GPU whose reads of
// unmapped memory fault (Mali-G715, 2026-12-23: a lit surface read a 56 MB image evicted 20 s before); elsewhere it reads, and through the image table writes, whatever
// lies there now. Not at the release: the image stays ZOMB_FRAMES more, in which a read asks for the image again (PFB_NULL, rel_rewrite_locked) and its slot is written,
// so a texture still in use never reads empty. The new image has the serial of the old one (it is the texture's), so a slot that names a view of it is kept: cleared, it
// read 0 for good, as nothing marked it empty. DM_VK_POOL_REL_NULL (live, default 1).
// ponytail: Qualcomm's own driver crashes on null image views in vkUpdateDescriptorSets, so its slots stay as they were; a 1x1 placeholder view if it ever faults there
static void slots_clear_locked(uint64_t *gone, int n) {
    if (!n || !g_set || !V.null_desc || V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY || !VKA_ENV("DM_VK_POOL_REL_NULL", 1)) return;
    static uint64_t total[3], images, kept; static const VkDescriptorImageInfo none = {.imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    enum { BATCH = 64 }; VkWriteDescriptorSet w[BATCH]; int nw = 0; uint64_t before = total[0] + total[2] + kept;
    qsort(gone, (size_t)n, sizeof *gone, u64_cmp);
    for (int b = 0; b <= 2; b += 2) for (uint32_t id = 1; id < g_sv[b].n; id++) {
        uint64_t ss = vkps_serial(&g_sv[b], id);
        if (!ss || !bsearch(&ss, gone, (size_t)n, sizeof *gone, u64_cmp)) continue;
        smap_ent *se = map_get(ss);
        if (se && se->im && atlas_view(se->im, (VkImageView)g_sv[b].e[id].v)) { kept++; continue; }
        if (!vkps_clear(&g_sv[b], id)) continue;
        total[b]++;
        if (!b && g_pfb_st && id < (uint32_t)g_ntreg && !g_treg[id].img) g_pfb_st[id] |= PFB_NULL;   // (a read of it asks for the image)
        w[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = (uint32_t)b, .dstArrayElement = id, .descriptorCount = 1,
                                         .descriptorType = b ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &none};
        if (nw == BATCH) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL); nw = 0; }
    }
    if (nw) vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL);
    images += (uint64_t)n; uint64_t now = total[0] + total[2] + kept;
    if (now != before && (now <= 4 || (now ^ before) > before)) VLOGQ(pool, "pool slots of destroyed images: null descriptors written (%llu sampled, %llu storage, %llu images so far; %llu slots kept, their texture has a new image; DM_VK_POOL_REL_NULL)",
                                                                       (unsigned long long)total[0], (unsigned long long)total[2], (unsigned long long)images, (unsigned long long)kept);
}
// The images kept past their release (zomb_keep_locked) whose frames are over and whose slot no put-off write waits on: destroyed once the parts recorded so far are done
void zomb_poll_locked(void) {
    uint64_t fr = vka_frame(), gone[REL_MAX]; int ngone = 0;
    // A put-off ID is asked again at every prepare. One that was not is over (its texture went, or it names a storage image now): kept, it held its old images for good
    for (int k = 0; k < g_nlate;) if (g_late[k].prep != g_prep_n) g_late[k] = g_late[--g_nlate]; else k++;
    for (int i = 0; i < g_nzomb;) {
        vka_img *im = g_zomb[i].im; int held = !g_zomb[i].swapped && fr < g_zomb[i].frame + ZOMB_FRAMES;
        for (int k = 0; k < g_nlate && !held; k++) held = g_late[k].old == im->serial;
        if (held || ngone == REL_MAX) { i++; continue; }   // (more than fit: at the next prepare)
        if (!g_zomb[i].swapped) gone[ngone++] = im->serial;   // (a rebased texture's slots name its new image)
        uint64_t f = vka_fence_last() + 1; if (f < im->last_fence) f = im->last_fence;
        vka_after(f, img_retired, im);
        g_zomb[i] = g_zomb[--g_nzomb];
    }
    slots_clear_locked(gone, ngone);
}
#endif
