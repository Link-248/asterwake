// Replay block compaction with a fixed device budget. Real texture moves
// update the serial map and pool slots. Only the allocator and device are fake.
#include "fixture.h"
#ifdef __APPLE__
#define RUSAGE_THREAD RUSAGE_SELF
#endif
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wincompatible-pointer-types-discards-qualifiers"
#include "vulkan/vka_tex.c"
#include "vulkan/vka_texfmt.c"
#include "vulkan/vka_texgw.c"
#include "vulkan/vka_texup.c"
#include "vulkan/vka_texsparse.c"
#include "vulkan/vka_texmem.c"
#include "vulkan/vka_texover.c"
#include "vulkan/vka_texdrawn.c"
#include "vulkan/vka_texpool.c"
#include "vulkan/vka_texdraw.c"
#include "vulkan/vka_texread.c"
#include "vulkan/vka_texgrid.c"
#pragma clang diagnostic pop

#include "recording.inc"
void vks_free(vks_img *s) { abort(); }
void vks_va_give(uint64_t bytes) { abort(); }
uint64_t vka_frame(void) { return 42; }

#define MB VKTL_MIB
static uint64_t now = 1, fence = 9, done = 7, queued, completed, slack_bytes = 16*MB, used = 5*MB;
static int moves, marked, evicted, avoided, barriers, freed, writes, attempts, finished;
static int block, pack, handles[4], failed, changed_size, fit;
static uintptr_t made;
static vka_img *original[5];
static uint32_t runs = 2;

uint64_t now_ns(void) { return now; }
uint64_t vka_done(void) { return done; }
uint64_t vka_tick_done(void) { return completed; }
uint64_t vka_tick_queued(void) { return queued; }
uint64_t vka_rp_prep_fence(void) { return fence; }
uint64_t vka_fence_last(void) { return fence + 2; }
void vka_rp_image_move(void) { marked++; }
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                    VkDependencyFlags flags, uint32_t n, const VkMemoryBarrier *mem,
                    uint32_t nb, const VkBufferMemoryBarrier *buf,
                    uint32_t ni, const VkImageMemoryBarrier *img) {
    if (ni) assert(img->oldLayout == VK_IMAGE_LAYOUT_UNDEFINED && img->newLayout == VK_IMAGE_LAYOUT_GENERAL);
    else { assert(n == 1); barriers++; }
}
void vka_after(uint64_t at, void (*fn)(void *), void *arg) {
    vka_img *im = arg;
    if (im == original[0] || im == original[1]) {
        assert(!im->refs && !im->live_ix && !map_get(im->serial));
        evicted++;
    } else {
        assert(fn == img_retired && at == (avoided ? fence + 3 : fence));
        // The fixture owns the outgoing image's view list.
        free(im);
    }
}

uint64_t vka_imem_slack(void) { return slack_bytes; }
uint64_t vka_imem_returns(uint64_t *packed, uint64_t *idle) {
    if (packed) *packed = 0;
    if (idle) *idle = 0;
    return 0;
}
int vka_imem_blk_info(const vka_imem *m, vka_imem_blkinfo *b) {
    *b = (vka_imem_blkinfo){.runs = runs, .used = used, .room = 8*MB - used};
    return 1;
}
void vka_imem_avoid(const void *const *blks, int count) { avoided = count; }
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) { return 0; }
VkResult vka_imem_bind_kind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, int kind, vka_imem *m) {
    assert(avoided && !changed_size);
    m->blk = &block;
    return VK_SUCCESS;
}
int vka_imem_plan(const vka_imem *const *src, vka_imem *dst, uint32_t count) {
    attempts++;
    assert(!avoided && count == runs);
    if (!fit) return 0;
    for (uint32_t i = 0; i < count; i++) dst[i].blk = &pack;
    return 1;
}
int vka_imem_bind_move(VkImage img, const vka_imem *dst) {
    assert(!avoided && dst->blk == &pack);
    return 1;
}
void vka_imem_finish(const vka_imem *src, const vka_imem *dst, uint32_t count, int commit) {
    assert(count == runs);
    finished = commit;
}
void vka_imem_free(vka_imem *m) {
    assert(m->blk == (!avoided || changed_size ? NULL : &block));
}

static VkResult create(VkDevice dev, const VkImageCreateInfo *info, const VkAllocationCallbacks *alloc, VkImage *out) {
    assert(info->usage == 7);
    *out = (VkImage)++made;
    return VK_SUCCESS;
}
static void requirements(VkDevice dev, VkImage img, VkMemoryRequirements *mr) {
    *mr = (VkMemoryRequirements){.size = MB + changed_size};
}
static VkResult view(VkDevice dev, const VkImageViewCreateInfo *info, const VkAllocationCallbacks *alloc, VkImageView *out) {
    assert(info->format >= 1 && info->format <= 3);
    *out = (VkImageView)&handles[info->format];
    return info->format == failed ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
static void discard(VkDevice dev, VkImage img, const VkAllocationCallbacks *alloc) {}
static void discard_view(VkDevice dev, VkImageView v, const VkAllocationCallbacks *alloc) { freed++; }
static void copy(VkCommandBuffer cb, VkImage src, VkImageLayout from, VkImage dst, VkImageLayout to,
                 uint32_t count, const VkImageCopy *regions) {
    assert(src != dst && count == 2 && regions[1].srcSubresource.layerCount == 6 && regions[1].extent.width == 32);
    moves++;
}
static void update(VkDevice dev, uint32_t count, const VkWriteDescriptorSet *wr, uint32_t copies, const VkCopyDescriptorSet *cp) {
    assert(count == 1 && !copies && wr->dstSet == g_set);
    assert(g_sv[wr->dstBinding].e[wr->dstArrayElement].v == wr->pImageInfo->imageView);
    writes++;
}
static void admit(vka_img *im, uint64_t serial) {
    im->refs = 1;
    im->serial = serial;
    im->usage = 7;
    im->levels = 2;
    im->layers = 6;
    im->w = im->h = 64;
    im->depth = im->samples = im->inited = 1;
    im->img = (VkImage)im;
    assert(vksm_put(&g_smap, serial, im));
    live_add(im);
    original[serial - 41] = im;
}

static void ordinary(void) {
    // An ordinary, more than half empty block with two live images.
    vka_img a = {.m.blk=&a, .bytes=MB, .gpu_owned=1, .usage=7, .levels=2, .layers=6, .w=64}, b = a;
    admit(&a, 41); admit(&b, 42);
    g_img_bytes = used = 2*MB; slack_bytes = 300*MB;
    done = 10; fence = 12; img_drain_blocks(1, vka_rp_cb());   // 11 parked whole, 12 went first
    fence = 11; img_drain_blocks(60, vka_rp_cb()); assert(!moves && !evicted);
    done = 12; fence = 13; img_drain_blocks(61, vka_rp_cb()); assert(moves == 2 && !avoided);
    done = 13; fence = 14; queued = 1;   // a previous part of this fence is still running
    img_drain_blocks(121, vka_rp_cb()); assert(moves == 2);
    completed = 1; img_drain_blocks(122, vka_rp_cb()); assert(moves == 4);
    done = 14; fence = 15; g_slots_incomplete = 1;
    img_drain_blocks(182, vka_rp_cb()); assert(moves == 4);
    // Timeout still frees a block consisting entirely of cold CPU images.
    a.gpu_owned = b.gpu_owned = 0; a.last_frame = b.last_frame = 1;
    img_drain_blocks(600, vka_rp_cb());
    assert(moves == 4 && evicted == 2 && !avoided && !attempts && g_tgen == 2);

    // A foreign view keeps the whole mixed block, including the cold image.
    g_slots_incomplete = 0; b.gpu_owned = 1;
    admit(&a, 41); admit(&b, 42); g_img_bytes = 2*MB;
    view_ent v = {.v=(VkImageView)&b, .f=2};
    view_ent unused = {.next=&v, .v=(VkImageView)&evicted, .f=3};
    view_ent first = {.next=&unused, .v=(VkImageView)&block, .f=1};
    b.views = &first;
    vkps_put(&g_sv[0], 3, (VkImageView)&block, 42, NULL);
    vkps_put(&g_sv[0], 7, (VkImageView)&b, 42, NULL);
    vkps_put(&g_sv[0], 32767, (VkImageView)&b, 42, NULL);
    vkps_put(&g_sv[2], 9, (VkImageView)&b, 17, NULL);
    img_drain_blocks(660, vka_rp_cb()); assert(moves == 4 && evicted == 2);
    vkps_put(&g_sv[2], 9, (VkImageView)&b, 42, NULL);
    vkps_put(&g_sv[0], 5, (VkImageView)&b, 17, NULL);
    img_drain_blocks(720, vka_rp_cb()); assert(moves == 4 && evicted == 2);
    vkps_put(&g_sv[0], 5, (VkImageView)&a, 17, NULL);   // unrelated handle
    // A failed second view leaves the old views intact, with no copy or descriptor write.
    VkImage old = b.img; a.gpu_owned = 1; failed = 2;
    img_drain_blocks(780, vka_rp_cb());
    assert(moves == 5 && !writes && freed == 1 && b.img == old && b.views == &first && g_sv[0].e[3].v == (VkImageView)&block && g_sv[2].e[9].v == (VkImageView)&b);
    failed = 0;
    img_drain_blocks(840, vka_rp_cb()); assert(moves == 7 && evicted == 2 && b.first_fence == 15 && b.last_fence == 15);
    assert(VIEWS(&b)->v == (VkImageView)&handles[1] && VIEWS(&b)->next->v == (VkImageView)&handles[2] && !VIEWS(&b)->next->next);
    assert(g_sv[0].e[3].v == (VkImageView)&handles[1] && g_sv[0].e[5].v == (VkImageView)&a);
    assert(g_sv[0].e[7].v == (VkImageView)&handles[2] && g_sv[2].e[9].v == (VkImageView)&handles[2]);
    assert(g_sv[0].e[32767].v == (VkImageView)&handles[2] && g_img_bytes == 2*MB);
    assert(writes == 4 && barriers == 4 && g_tgen == barriers && marked == moves);
    changed_size = 1; img_drain_blocks(900, vka_rp_cb()); changed_size = 0;
    assert(moves == 7 && g_img_bytes == 2*MB && g_tgen == barriers && !avoided);
    free(VIEWS(&b)->next); free(b.views);

    // Before load confirmation Strong must still reserve both images, including the unused view.
    slack_bytes = 40*MB;   // (above the cap the ordinary drain goes first)
    b.views = &first; fit = 1; set_number("DM_VK_RAM_SAVER", 2); g_img_load.frame = 841; g_psi.pressed = 1;
    vkps_put(&g_sv[0], 3, (VkImageView)&block, 42, NULL);
    vkps_put(&g_sv[0], 7, (VkImageView)&b, 42, NULL);
    vkps_put(&g_sv[0], 32767, (VkImageView)&b, 42, NULL);
    vkps_put(&g_sv[2], 9, (VkImageView)&b, 42, NULL);
    failed = 3; finished = -1;
    img_drain_blocks(910, vka_rp_cb());
    assert(attempts == 1 && finished == VKA_PACK_CANCEL && moves == 7 && b.views == &first && g_sv[0].e[3].v == (VkImageView)&block);
    assert(marked == moves);
    failed = 0; img_drain_blocks(925, vka_rp_cb());
    assert(attempts == 2 && finished == VKA_PACK_LOAD && moves == 9 && marked == moves && a.m.blk == &pack && b.m.blk == &pack);
    assert(VIEWS(&b)->next->v == (VkImageView)&handles[3] && g_sv[0].e[3].v == (VkImageView)&handles[1] && g_sv[2].e[9].v == (VkImageView)&handles[2]);
    free(VIEWS(&b)->next->next); free(VIEWS(&b)->next); free(b.views);
    vkps_free(&g_sv[0]); vkps_free(&g_sv[2]);
}

static void load_drain(void) {
    // One cold CPU and one GPU image, in a more than half full block below the normal cap.
    vka_img a = {.m.blk=&a, .bytes=2*MB, .last_frame=1}, b = {.m.blk=&a, .bytes=3*MB, .gpu_owned=1};
    admit(&a, 41); admit(&b, 42);
    set_number("DM_VK_RAM_SAVER", 2);
    vktl_load next = {.frame = 400, .made = 8*MB};
    stage_update(&next, 23*MB, now); assert(!vka_load_staging());
    stage_update(&next, 24*MB, now); assert(vka_load_staging() && !next.on);
    next.frame = 0; stage_update(&next, 24*MB, now);
    now += 2000000000; assert(vka_load_staging());
    next.frame = 480; stage_update(&next, 40*MB, now);
    now += 2000000000; assert(vka_load_staging());
    set_number("DM_VK_RAM_SAVER", 0); assert(!vka_load_staging());
    g_img_load.on = 1;
    set_number("DM_VK_IMG_LOAD_DRAIN", 0); img_drain_blocks(500, vka_rp_cb()); assert(!g_load_drain.start);
    set_number("DM_VK_IMG_LOAD_DRAIN", 1); fit = 1; img_drain_blocks(501, vka_rp_cb()); assert(g_load_drain.start && !moves);
    fence = 8; img_drain_blocks(502, vka_rp_cb()); assert(!moves);  // 9 already started
    done = 9; fence = 10; fit = 0; img_drain_blocks(503, vka_rp_cb()); assert(!moves);
    fit = 1; img_drain_blocks(506, vka_rp_cb()); assert(moves == 2 && g_tgen == 1);
    g_img_load.on = 0; g_load_end_ns = now; stage_update(&g_img_load, 0, now); now += 2000000000;
    img_drain_blocks(507, vka_rp_cb()); assert(g_load_drain.start && moves == 2 && g_stage_until > now);
    img_drain_blocks(509, vka_rp_cb()); assert(moves == 4 && g_load_drain.copied == 10*MB);
    now += 1000000000; stage_update(&g_img_load, 0, now); img_drain_blocks(512, vka_rp_cb()); assert(!g_load_drain.start && moves == 4 && !g_stage_until);
    set_number("DM_VK_RAM_SAVER", 2); slack_bytes = 96*MB;
    img_drain_blocks(600, vka_rp_cb()); assert(moves == 4);   // oversized source
    used = MB; g_live[0]->bytes = g_live[1]->bytes = MB/2;
    g_img_load.frame = 605; img_drain_blocks(660, vka_rp_cb()); assert(moves == 4);   // pending load
    g_img_load.frame = 0; g_slots_incomplete = 1;
    img_drain_blocks(720, vka_rp_cb()); assert(moves == 4);
    g_slots_incomplete = 0; img_drain_blocks(780, vka_rp_cb()); assert(moves == 6 && !g_load_drain.copied);
    img_drain_blocks(781, vka_rp_cb()); assert(moves == 6);
    // Even two blocks that would fit together in the copy budget take two passes.
    used = MB / 2; a.bytes = b.bytes = MB / 4;
    vka_img c = a, d = b; c.m.blk = d.m.blk = &c;
    live_add(&c); live_add(&d);
    img_drain_blocks(840, vka_rp_cb()); assert(moves == 8);
    vka_img extra[6];
    for (int i = 0; i < 6; i++) {
        extra[i] = a; extra[i].m.blk = &extra[i & ~1]; live_add(&extra[i]);
    }
    attempts = fit = 0;
    img_drain_blocks(900, vka_rp_cb()); assert(moves == 8 && attempts == 4);
    // Sustained pressure before the first wave of images. Both normal and
    // GPU images must move together, with neither eligible for eviction.
    while (g_nlive > 2) live_del(g_live[g_nlive - 1]);
    fit = 1; g_img_load.frame = 901;
    img_drain_blocks(961, vka_rp_cb()); assert(!g_load_drain.start);
    g_psi.pressed = 1; set_number("DM_VK_IMG_LOAD_PACK", 0);
    img_drain_blocks(962, vka_rp_cb()); assert(!g_load_drain.start);
    set_number("DM_VK_IMG_LOAD_PACK", 1); set_number("DM_VK_IMG_LOAD_DRAIN", 0);
    img_drain_blocks(963, vka_rp_cb()); assert(!g_load_drain.start);
    set_number("DM_VK_IMG_LOAD_DRAIN", 1); g_slots_incomplete = 1;
    img_drain_blocks(964, vka_rp_cb()); assert(g_load_drain.incomplete && moves == 8);
    g_slots_incomplete = 0; done = 8;
    img_drain_blocks(965, vka_rp_cb()); assert(!g_load_drain.busy && moves == 8);   // last regular pass at 961
    img_drain_blocks(979, vka_rp_cb()); assert(g_load_drain.busy == 1 && moves == 8);
    img_drain_blocks(980, vka_rp_cb()); assert(g_load_drain.busy == 1);
    img_drain_blocks(982, vka_rp_cb()); assert(g_load_drain.busy == 2 && moves == 8);
    img_drain_blocks(985, vka_rp_cb()); assert(g_load_drain.busy == 2);   // just one retry
    img_drain_blocks(994, vka_rp_cb()); assert(g_load_drain.busy == 3 && moves == 8);
    done = 9;
    img_drain_blocks(996, vka_rp_cb()); assert(moves == 8);
    img_drain_blocks(997, vka_rp_cb()); assert(moves == 10 && !g_img_load.on && finished == VKA_PACK_LOAD);
    img_drain_blocks(1011, vka_rp_cb()); assert(moves == 10);
    slack_bytes = 32*MB - 1;
    img_drain_blocks(1012, vka_rp_cb()); assert(moves == 10);
    slack_bytes = 32*MB; a.bytes = b.bytes = 3*MB;
    img_drain_blocks(1027, vka_rp_cb()); assert(moves == 10 && g_load_drain.budget);
    g_img_load.on = 1;
    img_drain_blocks(1030, vka_rp_cb()); assert(moves == 12 && finished == VKA_PACK_LOAD);
    g_img_load.on = g_img_load.frame = 0;
    img_drain_blocks(1031, vka_rp_cb()); assert(!g_load_drain.start);
    // A pending load must not suppress the ordinary drain's timeout.
    g_img_load.frame = 1032; slack_bytes = 257*MB; done = 8;
    uint64_t timeouts = g_drain_mv_timeout;
    img_drain_blocks(1150, vka_rp_cb());
    assert(!g_load_drain.start && g_drain_mv_timeout == timeouts + 1 && moves == 12);
}

// During a pending load the block must fit every limit before any storage
// is reserved. Bring the block within one limit at a time.
static void limits(void) {
    vka_img im[5] = {0};
    view_ent views[9] = {0};
    done = 9; fence = 10; fit = 1;
    set_number("DM_VK_RAM_SAVER", 2);
    g_img_load.frame = 901;
    g_psi.pressed = 1;
    slack_bytes = 32*MB;
    runs = 5;
    used = runs * (MB / 4);
    for (int i = 0; i < 5; i++) {
        im[i].bytes = MB / 4;
        im[i].m.blk = &block;
        admit(&im[i], 41 + i);
    }
    img_drain_blocks(970, vka_rp_cb());
    assert(!attempts && g_load_drain.budget == 1);   // five images
    map_del(im[4].serial);
    live_del(&im[4]);
    runs = 4;
    used = runs * (MB / 4);
    for (int i = 0; i < 9; i++) {
        views[i].f = 1 + i / 4;
        views[i].v = (VkImageView)&views[i];
        views[i].next = im[i % 4].views;
        im[i % 4].views = &views[i];
    }
    img_drain_blocks(985, vka_rp_cb());
    assert(!attempts && g_load_drain.budget == 2);   // nine views
    im[0].views = views[8].next;
    for (int i = 0; i < 8; i++)
        assert(vkps_put(&g_sv[0], i + 1, views[i].v, im[i % 4].serial, NULL));
    assert(vkps_put(&g_sv[0], 32767, views[0].v, im[0].serial, NULL));
    img_drain_blocks(1000, vka_rp_cb());
    assert(!attempts && !g_load_drain.slot && g_load_drain.budget == 3);   // nine descriptor writes
    assert(vkps_clear(&g_sv[0], 32767));
    assert(vkps_put(&g_sv[2], 1, (VkImageView)&block, 90, NULL));
    img_drain_blocks(1015, vka_rp_cb());
    assert(!attempts && !g_load_drain.slot && g_load_drain.budget == 4);   // more than 262144 slot visits
    vkps_free(&g_sv[2]);
    img_drain_blocks(1030, vka_rp_cb());
    assert(attempts == 1 && finished == VKA_PACK_LOAD && moves == 4 && writes == 8);
    for (int i = 0; i < 4; i++) {
        free(VIEWS(&im[i])->next);
        free(im[i].views);
    }
    vkps_free(&g_sv[0]);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    g_set = (VkDescriptorSet)&g_set;
    vk.vkGetPhysicalDeviceFormatProperties = format_properties;
    vk.vkCmdPipelineBarrier = barrier;
    vk.vkCreateImage = create;
    vk.vkGetImageMemoryRequirements = requirements;
    vk.vkCreateImageView = view;
    vk.vkDestroyImage = discard;
    vk.vkDestroyImageView = discard_view;
    vk.vkCmdCopyImage = copy;
    vk.vkUpdateDescriptorSets = update;
    if (!strcmp(argv[1], "ordinary")) ordinary();
    else if (!strcmp(argv[1], "load")) load_drain();
    else if (!strcmp(argv[1], "limits")) limits();
    else abort();
}
