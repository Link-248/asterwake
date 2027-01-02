#include "fixture.h"
#include "vka_ctl.c"
#include "vka_draw.c"
#include "vka_draw_skip.h"
int vka_layer_on(void) { return 1; }
#define rtl_update() ((void)0)
#define g_rtl_skips 0
#define rtl_counted_skip(...) ((void)0)
void graphics(int p, int wait, unsigned bad) {
    enum { skip_dispatch = 0 };
    if (bad) { DRAW_BAD(bad); return; }
    if (!p) DRAW_NO_PIPELINE(wait);
}

static unsigned missing;
static vka_shader shader;
#define resolve(p,st,out,bad) (*(bad) = missing, *(out) = &shader, 1)
#define vka_hung() 0
#define draws_on() 1
#define statics() 1
#define vka_rp_end() ((void)0)
#define vka_is_ndve_key(k) 0
#define vka_nan_on() 0
static int limited;
#define vka_layout_of(sh,cs,lay) (limited ? ((lay)->refused = 1, 0) : 1)
#define single_indirect(...) 0
#define vka_nvn2() 0
#define spill_bytes(cs) 0
#define walk_compute(...) ((void)0)
#define cs_pipe(...) VK_NULL_HANDLE
_Thread_local int vka_pso_wait;
#include "vka_dispatch.c"
static void compute(unsigned bad) {
    static vka_dstate d = {.inited=1};
    missing = bad;
    g_draw_cb = (VkCommandBuffer)1;
    vka_dispatch(&d, &(p_dispatch){0});
}

// The screenshot command in vka_ctl.c reuses its readback buffer. Observe the copy it records.
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) { abort(); }
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) {}
int vka_origin_ll(void) { return 0; }
uint64_t vka_frame(void) { return 42; }
static VkBufferImageCopy copied;
static void copy_image(VkCommandBuffer cb, VkImage im, VkImageLayout layout, VkBuffer buf, uint32_t n, const VkBufferImageCopy *regions) {
    assert(n == 1);
    copied = regions[0];
}
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags flags,
                    uint32_t n, const VkMemoryBarrier *m, uint32_t b, const VkBufferMemoryBarrier *buf, uint32_t i, const VkImageMemoryBarrier *im) {}
static void screenshot(void) {
    VkCommandBuffer cb = (VkCommandBuffer)1;
    vka_img im = {.w=32, .h=16, .samples=1, .inited=1, .aspect=VK_IMAGE_ASPECT_COLOR_BIT, .f.vk=VK_FORMAT_R8G8B8A8_UNORM};
    vk.vkCmdCopyImageToBuffer = copy_image;
    vk.vkCmdPipelineBarrier = barrier;
    g_ssize = im.w * im.h * 4;
    vka_ctl_shot_record(cb, &im, 0, 0, 0, 32, 16);  // No request.
    assert(!copied.imageExtent.width);
    dm_gfx_shot_at(1, NULL);
    vka_ctl_shot_record(cb, &im, 0, 3, 2, 31, 15);
    assert(!copied.imageOffset.x && !copied.imageOffset.y && copied.imageExtent.width == 32 && copied.imageExtent.height == 16);
    dm_gfx_shot_at(1, NULL);
    vka_ctl_shot_record(cb, &im, VK_FORMAT_B8G8R8A8_UNORM, 4, 5, 9, 7);
    assert(copied.imageOffset.x == 4 && copied.imageOffset.y == 5 && copied.imageExtent.width == 9 && copied.imageExtent.height == 7);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "screenshot")) { screenshot(); return 0; }
    graphics(0, 0, 0);  // Outside the capture.
    assert(vka_draw_skip_counts(&g_reasons[127 % NREC]) == 1);
    graphics(0, 1, 0);
    graphics(0, 1, 0);
    graphics(1, 0, 1);
    compute(VKA_BAD_MISSING);
    compute(0);
    assert(g_skipped == 6 && vka_draw_skip_counts(&g_reasons[128 % NREC]) == 6);
    assert(g_skip_dev[VKS_PIPELINE] == 2 && g_skip_dev[VKS_SHADER] == 1 && g_skip_dev[VKS_MISSING] == 0);
    cap_skips(127);
    assert(vka_draw_skip_counts(&g_reasons[129 % NREC]) == 6);
    cap_skips(128);  // No new skips after wrapping the history ring.
    limited = 1;
    compute(0);
    assert(g_skipped == 7 && g_skip_dev[VKS_SHADER] == 2);
}
