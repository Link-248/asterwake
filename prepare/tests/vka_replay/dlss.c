// Exercise the real evaluation dispatcher. Track the backend that produced
// each output, including the frames where the first choice cannot run.
#include "fixture.h"
#if defined(__APPLE__)
static int gettid(void) { return 1; }
#endif
#include "vulkan/vka_exec.c"

static vka_img images[DLSS_TEXTURES];
static int temporal, reset_seen, fail4, spatial, shown_w, shown_h;
vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb) { return &images[t->serial]; }
void vka_tex_own(vka_img *im, VkCommandBuffer cb) {}
void vka_img_read(vka_img *im) { assert(im); }
void vka_img_written_at(vka_img *im, const char *file, int line, int kind) { assert(im == &images[DLSS_OUTPUT]); }
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) {}
void vka_dlss_ran(void) {}
int vka_fmt_of(int nvn_format, vka_fmt *f) { *f = images[DLSS_COLOR].f; return 1; }
VkImageView vka_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags aspect, uint32_t level,
                     uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz) { return (VkImageView)1; }
int vka_dlss_scale(VkCommandBuffer cb, VkImageView in, int sx, int sy, int iw, int ih, uint32_t tw, uint32_t th,
                   vka_img *d, uint32_t dl, int dx, int dy, int ow, int oh, int enc) {
    assert(sx == 5 && sy == 6);
    shown_w = iw; shown_h = ih;
    return 1;
}
int vka_dlss_fsr3(VkCommandBuffer cb, vka_img *src, VkFormat sfmt, vka_img *dst, int enc, vka_img *depth,
                  vka_img *motion, const p_dlss_t2t *o, const p_dlss *g) {
    if (fail4) return 0;
    temporal = 4; reset_seen = o->reset;
    return 1;
}
int vka_dlss_run(VkCommandBuffer cb, const p_dlss *o, int mode, vka_img *s, uint32_t sl, VkFormat sfmt, int sx,
                 int sy, int iw, int ih, vka_img *d, uint32_t dl, int enc, int dx, int dy, int ow, int oh) {
    if (spatial || mode == 2) return 2;
    temporal = 3; reset_seen = o->reset;
    return 3;
}
static void VKAPI_CALL properties(VkPhysicalDevice pd, VkFormat fmt, VkFormatProperties *p) {
    p->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
}
static void VKAPI_CALL blit(VkCommandBuffer cb, VkImage src, VkImageLayout a, VkImage dst, VkImageLayout b,
                            uint32_t n, const VkImageBlit *copy, VkFilter filter) { assert(n == 1 && filter == VK_FILTER_LINEAR); }
static void frame(p_dlss *o, int mode, int result, int reset) {
    reset_seen = temporal = 0;
    set_number("DM_VK_DLSS", mode);
    p_dlss saved = *o;
    dlss_eval(o);
    assert(!memcmp(o, &saved, sizeof saved));
    assert(temporal == result && reset_seen == reset);
}
int main(void) {
    vk.vkGetPhysicalDeviceFormatProperties = properties;
    vk.vkCmdBlitImage = blit;
    p_dlss o = {.net=7,.flags=2,.iw=32,.ih=32,.ow=32,.oh=32};
    tex_t tex[DLSS_TEXTURES] = {0};
    for (int i = 0; i < DLSS_TEXTURES; ++i) {
        tex[i].serial = i;
        images[i] = (vka_img){.img=(VkImage)(uintptr_t)(i+1), .w=32,.h=32,.levels=1,.layers=1,.samples=1,
            .f={.vk=VK_FORMAT_R16G16B16A16_SFLOAT, .view=VK_FORMAT_R16G16B16A16_SFLOAT, .bw=1},
            .aspect=VK_IMAGE_ASPECT_COLOR_BIT, .usage=VK_IMAGE_USAGE_SAMPLED_BIT};
        if (i != DLSS_BIAS && i != DLSS_EXPOSURE) o.tex[i] = tex+i;
    }
    frame(&o, 4, 4, 1);
    frame(&o, 4, 4, 0);
    ++o.net;
    frame(&o, 4, 4, 1);
    fail4 = 1;
    frame(&o, 4, 3, 1);
    frame(&o, 4, 3, 0);
    frame(&o, 1, 0, 0);
    frame(&o, 3, 3, 1);
    frame(&o, 0, 0, 0);
    frame(&o, 3, 3, 1);
    spatial = 1;
    frame(&o, 3, 0, 0);
    spatial = 0;
    frame(&o, 3, 3, 1);
    frame(&o, 3, 3, 0);
    o.reset = 1;
    frame(&o, 3, 3, 1);
    o.reset = 0;
    fail4 = 0;
    frame(&o, 4, 4, 1);
    // The three inputs and output can start at independent offsets in their images.
    o.iw = o.ih = 12;
    o.ow = o.oh = 20;
    o.base[DLSS_COLOR][0] = 1; o.base[DLSS_COLOR][1] = 2;
    o.base[DLSS_DEPTH][0] = 3; o.base[DLSS_DEPTH][1] = 4;
    o.base[DLSS_MOTION][0] = 5; o.base[DLSS_MOTION][1] = 6;
    o.base[DLSS_OUTPUT][0] = 7; o.base[DLSS_OUTPUT][1] = 8;
    frame(&o, 3, 3, 1);
    // The motion map is large enough for either grid. Only MVLowRes selects which to read.
    set_number("DM_VK_DLSS_SHOW", 1);
    frame(&o, 3, 0, 0);
    assert(shown_w == 12 && shown_h == 12);
    o.flags &= ~2u;
    frame(&o, 3, 0, 0);
    assert(shown_w == 20 && shown_h == 20);
    // Half the picture's width is half the picture on either grid, and a game that sets no scale counts pixels.
    o.mv[0] = 1; o.mv[1] = 0;
    assert(6 * vka_dlss_motion_uv(&o, 0, 12, 12) == 0.5f && 10 * vka_dlss_motion_uv(&o, 0, 20, 10) == 0.5f && 5 * vka_dlss_motion_uv(&o, 1, 20, 10) == 0.5f);
    return 0;
}
