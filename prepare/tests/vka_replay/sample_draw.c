// Compile the render-pass and descriptor paths used by the image replays.
#include <assert.h>
// The Apple SDK deprecates sprintf, used by a renderer diagnostic.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "vulkan/vka_draw.c"
#include "vulkan/vka_drawstages.c"
#include "vulkan/vka_drawpass.c"
#include "vulkan/vka_drawrun.c"
#include "vulkan/vka_drawstate.c"
#include "vulkan/vka_drawlog.c"
#include "vulkan/vka_drawcmd.c"
#include "vulkan/vka_pass.c"
#include "vulkan/vka_fixed.c"
#include "vulkan/vka_drawbind.c"
#include "vulkan/vka_indirect.c"
#include "vulkan/vka_dispatch.c"
#include "vulkan/vka_ndsr.c"
#include "vulkan/vka_drawmesh.c"
#include "vulkan/vka_later.c"
#pragma clang diagnostic pop

#define LINEAR ((VkSampler)(uintptr_t)1)
#define NEAREST ((VkSampler)(uintptr_t)2)
// Both shader variants return the same module. Only the pool choice changes.
static int modules_read;
static const uint32_t module[] = {
    0x07230203, 0x10000, 0, 45, 0,
    4u<<16|71, 1, 33, 0,   4u<<16|71, 2, 33, 12,  // image array and scalar
    4u<<16|71, 3, 33, 13,  4u<<16|71, 4, 33, 14,  // sampler array and scalar
    4u<<16|71, 5, 33, 0,   4u<<16|71, 5, 34, 1,   // same binding number in the pool set
    4u<<16|71, 6, 33, 15,  4u<<16|71, 7, 33, 16,
    4u<<16|43, 20, 8, 1,
    5u<<16|65, 20, 22, 1, 30,  5u<<16|65, 20, 23, 3, 30,
    4u<<16|61, 20, 24, 22, 4u<<16|61, 20, 25, 23, 5u<<16|86, 20, 26, 24, 25,
    4u<<16|61, 20, 27, 2,  4u<<16|61, 20, 28, 4,  5u<<16|86, 20, 29, 27, 28,
    5u<<16|86, 20, 31, 24, 28,  // the scalar sampler can also sample any image array element
    5u<<16|65, 20, 32, 5, 30,   4u<<16|61, 20, 33, 32, 4u<<16|61, 20, 34, 6, 5u<<16|86, 20, 35, 33, 34,
    5u<<16|65, 20, 36, 1, 8,    4u<<16|61, 20, 37, 36, 4u<<16|61, 20, 38, 7, 5u<<16|86, 20, 39, 37, 38
};
const dmsh_vk_module *vka_shlib_module(const vka_shlib *l, const dmsh_vk_entry *e, int variant) {
    static dmsh_vk_module mod; return &mod;
}
uint32_t *vka_shlib_spirv(const vka_shlib *l, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *bytes, char *err, size_t n) {
    uint32_t *w = malloc(sizeof module); memcpy(w, module, sizeof module);
    modules_read++; *bytes = sizeof module; return w;
}

// The array exchanges the two registered 2D images. Match each shader
// resource's numeric class to its view so it samples those bits directly.
static void image_array(vka_res *r, int integer_first) {
    vka_res *integer = &r[integer_first ? 1 : 4];
    vka_res *color = &r[integer_first ? 4 : 1];
    integer->tid = 1;
    integer->dim = 1 | DMSH_VK_DIM_UINT;
    color->tid = 2;
    color->dim = 1;
}

void write_samplers(void) {
    vka_res r[] = {
        {.desc=VK_DESCRIPTOR_TYPE_SAMPLER, .binding=13, .sid=1},
        {.desc=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,.binding=0,.what=VKA_R_TEX},
        {.desc=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,.binding=10,.what=VKA_R_TEX,.dim=1,.tid=2,.sid=1},
        {.desc=VK_DESCRIPTOR_TYPE_SAMPLER,.binding=13,.elem=1,.sid=1},
        {.desc=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,.binding=0,.elem=1,.what=VKA_R_TEX},
        {.desc=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,.binding=12,.what=VKA_R_TEX,.dim=1,.tid=2},
        {.desc=VK_DESCRIPTOR_TYPE_SAMPLER,.binding=14,.sid=1},
        {.desc=VK_DESCRIPTOR_TYPE_SAMPLER,.binding=15,.sid=1},
        {.desc=VK_DESCRIPTOR_TYPE_SAMPLER,.binding=16,.sid=1}
    };
    dmsh_vk_entry entry = {0}; vka_shlib lib = {0}; vka_shader sh = {.e=&entry,.lib=&lib};
    vka_shader pool_shader = sh;
    static vka_dstate state;
    g_draw_cb = vka_rp_cb();
    int pool = 0;
#define WRITE(count, filter) do { \
    g_w.n = 0; \
    assert(stage_write_descriptors(&state, 1, pool ? &pool_shader : &sh, \
                                   r, count, pool, NULL, filter, 0)); \
} while (0)
    image_array(r, 1);
    WRITE(3, 0); assert(g_w.ii[0].sampler == LINEAR);
    WRITE(3, 1); assert(g_w.ii[0].sampler == NEAREST && g_w.ii[2].sampler == LINEAR && !modules_read);
    WRITE(7, 1); assert(g_w.ii[0].sampler == NEAREST && g_w.ii[3].sampler == LINEAR && g_w.ii[6].sampler == NEAREST);
    image_array(r, 0);
    WRITE(7, 1); assert(g_w.ii[0].sampler == LINEAR && g_w.ii[3].sampler == NEAREST && g_w.ii[6].sampler == NEAREST);
    assert(modules_read == 1);
    pool = 1; WRITE(9, 1); assert(g_w.ii[7].sampler == LINEAR && g_w.ii[8].sampler == NEAREST);
    image_array(r, 1);
    WRITE(9, 1); assert(g_w.ii[0].sampler == NEAREST && g_w.ii[7].sampler == LINEAR && g_w.ii[8].sampler == LINEAR);
    assert(modules_read == 2);
#undef WRITE
}

static void begin_paint(VkCommandBuffer cb, const VkRenderingInfo *info) {
    assert(cb == g_draw_cb && info->colorAttachmentCount == 1);
    assert(info->pColorAttachments->imageView && info->pColorAttachments->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
    assert(info->renderArea.extent.width == 260 && info->renderArea.extent.height == 260);
}
static void end_paint(VkCommandBuffer cb) { assert(cb == g_draw_cb); }

void pass_after_clears(const p_set_rt *rt, const vka_dstate *d) {
    vka_shader *sh[VKA_NSTAGE] = {0};
    assert(rp_begin(rt, 1, NULL, 0, d, 0, sh) == 1);
    vka_rp_end();
}

void start_sampling(const p_set_rt *rt, const vka_dstate *d, int depth) {
    vka_shader vs = {0};
    vka_shader *sh[VKA_NSTAGE] = {&vs};
    assert(!R.on && rp_begin(rt, 1, NULL, 0, d, 0, sh) == 1);
    g_wk.n[0] = 1;
    g_wk.r[0][0] = (vka_res){.what = VKA_R_TEX, .tid = 1, .dim = 1};
    R.dread = depth_sampled(sh, d);
    assert(R.dread == depth && !draw_writes(sh, d));
}

void bind_published(vka_img *im, tex_t *t) {
    static vka_dstate state;
    vka_shader *shaders[VKA_NSTAGE] = {0};
    p_set_rt rt = {.n = 1, .color = {t}};
    g_draw_cb = vka_rp_cb();
    vk.vkCmdBeginRendering = begin_paint;
    vk.vkCmdEndRendering = end_paint;
    assert(rp_begin(&rt, 1, NULL, 0, &state, 0, shaders) == 1);
    assert(R.nci == 1 && R.cim[0] == im);
    vka_rp_end();
}

static unsigned begins, cleared, attached;
static void repeated_begin(VkCommandBuffer cb, const VkRenderingInfo *info) {
    assert(cb == g_draw_cb && info->colorAttachmentCount == 8);
    const VkRenderingAttachmentInfo *a = info->pColorAttachments;
    attached = 0;
    for (int i = 0; i < 8; i++) if (a[i].imageView) {
        assert((uintptr_t)a[i].imageView == (i < 2 ? 1 : 2));
        attached |= 1u << i;
    }
    if (!begins++) assert(a[2].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && a[2].clearValue.color.uint32[0] == 7);
}
static void repeated_clear(VkCommandBuffer cb, uint32_t n, const VkClearAttachment *a, uint32_t nr, const VkClearRect *rc) {
    assert(n == 1 && nr == 1 && a->colorAttachment == 1);
    cleared++;
}
void draw_repeated_colour(tex_t *t) {
    static vka_dstate d;
    dmsh_vk_entry e = {.fout_mask = 0x87};
    vka_shader fs = {.e = &e, .fcomp = {1, 1, 1, [7] = 1}};
    vka_shader *sh[VKA_NSTAGE] = {[1] = &fs};
    tex_t copy = *t;
    p_set_rt rt = {.n = 8, .color = {t, &copy, t, [7] = &copy}, .has_cview = {[2] = 1, [7] = 1}};
    rt.cview[2] = rt.cview[7] = (view_t){.set_levels = 1, .base_level = 1, .nlevels = 1, .set_format = 1, .format = NVN_FORMAT_RG8UI};
    g_draw_cb = vka_rp_cb();
    vka_draw_force(1);
    vk.vkCmdBeginRendering = repeated_begin;
    vk.vkCmdEndRendering = end_paint;
    vk.vkCmdClearAttachments = repeated_clear;
    vka_pclear clear = {.ci = 7, .asp = VK_IMAGE_ASPECT_COLOR_BIT, .nl = 1, .rc.extent = {130, 130}};
    clear.in.color.uint32[0] = 7;
    assert(vka_rp_clear(&rt, 1, &d, &clear));
    d.chmask.mask = 0x0112;  // c0 enables only a component the shader never writes
    assert(rp_begin(&rt, 1, NULL, 0, &d, 0, sh) == 1);
    assert(attached == 6 && !R.cf[0] && R.cf[1] && R.cf[2] && !R.cf[7]);
    assert(R.amask == 0x87 && R.umask == 0x84);  // keep the original mixed shader variant
    clear.ci = 0;
    assert(vka_rp_clear(&rt, 1, &d, &clear) && cleared == 1);
    assert(rp_begin(&rt, 1, NULL, 0, &d, 0, sh) == 1 && begins == 1);
    d.chmask.mask = 0xffffffffu;
    e.fout_mask = 0x81;
    assert(rp_begin(&rt, 1, NULL, 0, &d, 0, sh) == 1 && begins == 2 && attached == 0x81);
    e.fout_mask = 0x83;  // both slots of the first pair write
    assert(rp_begin(&rt, 1, NULL, 0, &d, 0, sh) == 1 && attached == 0x83);
    d.color.blend_en = 1;
    d.blend[0].adv = NVN_BLEND_ADVANCED_MODE_GREEN;  // only c0 masks out the red output
    assert(rp_begin(&rt, 1, NULL, 0, &d, 0, sh) == 1 && attached == 0x82);
    V.dual_src = 1;
    d.blend[0] = (blend_st){.src_rgb = NVN_BLEND_FUNC_SRC1_COLOR};
    d.chmask.mask = 0xf000000f;
    assert(rp_begin(&rt, 1, NULL, 0, &d, 0, sh) == 1 && attached == 0x83);
    d.color.blend_en = 0;
    assert(rp_begin(&rt, 1, NULL, 0, &d, 0, sh) == 1 && attached == 0x81);
    d.chmask.mask = 0;  // no writer, retain one of each for clears
    assert(rp_begin(&rt, 1, NULL, 0, &d, 0, sh) == 1 && attached == 5);
    vka_rp_end();
}

// An unlocked reader drops the image between the draw's preflight and its
// binding, or only after the prepare outside the render pass has failed.
VkImageView screen_draw(vka_img *im, int delayed) {
    vka_shader fs = {0};
    vka_shader *sh[VKA_NSTAGE] = {[1] = &fs};
    g_draw_cb = vka_rp_cb();
    g_wk.n[1] = 1;
    g_wk.r[1][0] = (vka_res){.what = VKA_R_IMG, .tid = 1, .dim = 1, .flags = DMSH_VK_BF_RW};
    R.on = 1;
    if (delayed == 1) vka_tex_ref(im);
    int pending = make_images(NULL, sh, 1);
    if (delayed == 1) vka_tex_drop(im);
    if (pending) {
        R.on = 0;
        if (delayed == 2) vka_tex_ref(im);
        make_images(NULL, sh, 0);
        if (delayed == 2) vka_tex_drop(im);
        R.on = 1;
    }
    VkImageLayout layout;
    VkImageView v = binding_view(1, 1, VKA_VIEW_STORAGE, &layout);
    R.on = 0;
    if (delayed == 2) {
        assert(!v && make_images(NULL, sh, 1));
        make_images(NULL, sh, 0);
        v = binding_view(1, 1, VKA_VIEW_STORAGE, &layout);
    }
    return v;
}

void *vka_mem_mapped(size_t n) { assert(n == LATER_BLOCK && !g_lt_nb); return NULL; }
void later_space(int full) {
    if (full) {
        g_lt_nb = LATER_BLOCKS;
        for (int i = 0; i < g_lt_nb; i++) g_lt_b[i].used = LATER_BLOCK;
    }
    assert(!later_copy(4096, 256));
    assert(!later_copy(8192, 256));
}

#include "draw_host.inc"

void flush_uniforms(void) { ub_flush(); }
