// NVN2's DLSS (OP_DLSS) on Vulkan: the network has no Vulkan counterpart, so the replay writes the evaluation's output texture with an upscaler of its own
// (vka_exec.c dlss_eval picks it, DM_VK_DLSS, live):
//   2 = FSR 1: the input colour tonemapped (c / (1 + max(c)), the colour is the scene's linear HDR) into a render-size work image, AMD's EASU to the output size,
//       AMD's RCAS, the tonemap undone. EASU's sampling position follows the frame's sub-pixel jitter (nvnDlssParametersSetJitterOffset; DM_VK_DLSS_UNJITTER,
//       default 1), so a still edge lands on the same output pixels every frame instead of crawling.
//   3 = Snapdragon GSR2 3-pass (also where FSR 3.1, the default in vka_fsr3.c, cannot run; BSD-3-Clause shaders in gsr2/, LICENSE there): convert, activate (depth clip, luma history), upscale (history
//       accumulation: the temporal anti-aliasing DLSS did), then RCAS and the tonemap undone. DM_VK_GSR2_CLARITY 0..4 (default 2) picks the row c0..c4 of G_TUNES (c2 is m2),
//       from more history (steadier) to less ghosting; DM_VK_GSR2_TUNE (0..7) forces a row; DM_VK_GSR2_VREJ / _VLO / _VK / _SFCAP / _MVNEAR / _BOXMOTW / _BSMOV / _LAG override fields.
// The colour is read through the input texture's own view format (sfmt; vka_exec.c dlss_eval takes it from the texture, as an image may be shared by a texture and
// its sRGB twin), so an sRGB input arrives linear; RCAS sRGB-encodes for an sRGB output (enc), which the replay stores as its UNORM twin.
// Both end in a 1:1 blit of an RGBA16F work image into the output texture, whose alpha RCAS takes from the input colour (bilinear, where the output pixel lies in the
// input rectangle): NVN2's DLSS keeps the colour's alpha and games composite by it; the upscalers themselves keep colour only.
// DM_VK_DLSS_SHARP (0..100, default 15) is RCAS's strength; DM_VK_DLSS_JX / _JY and
// DM_VK_GSR2_MV are the jitter's and the motion vectors' signs. Every switch is read at every evaluation; DM_VK_GPUPROF lists the passes.
// 0 = not done (no push descriptors, a pipeline or work image failed, no depth or motion for GSR2, the output format cannot be blitted): the caller's bilinear blit
#if defined(__ANDROID__)
#include <stddef.h>
#include "vka.h"
#include "vka_dlss_fsr.h"
#include "vka_dlss_input.h"
#include "gsr2/vka_gsr2_spv.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { P_PREP, P_EASU, P_RCAS, P_GCONV, P_GACT, P_GUP, P_COPY, P_GCONV_OUT, NPIPE };
typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; uint32_t w, h; } wimg;
// GSR2's tunes: motion -> current weight, motion -> box shrink, history weight scale, the most a lagging history gives way, the motion ramp (lo, hi; hi <= lo = off), history
// weight scale on the ramp (-1 = hscale), anti-flicker fade and box shrink on the ramp, Catmull-Rom history (1 everywhere, 2 along the ramp), the cap of the
// still-pixel box size (upstream 20), velocity rejection (strength, threshold and slope in pixels of a 640x360 grid), the motion of the output pixel's render
// texel (1) in place of the bilinear one (0)
typedef struct { const char *name; float motw, boxmotw, hscale, lag, mlo, mhi, hsmov, afmot, bsmov, hcr, sfcap, vrej, vlo, vk, mvnear; } g_tune;
static const g_tune G_TUNES[] = {
    {"m1", 0.05f, 0.12f, 1.25f, 0,    2.0f, 8.0f, -1, 0, 0,     2, 20, 0,    0,     0,     0},
    {"r3", 0.03f, 0.02f, 1.25f, 0,    0,    0,    -1, 0, 0,     0, 20, 0,    0,     0,     0},   // dev A/B only
    {"up", 0.05f, 0.05f, 1.0f,  0,    0,    0,    -1, 0, 0,     0, 20, 0,    0,     0,     0},
    {"c0", 0.05f, 0.15f, 1.25f, 0.7f, 2.0f, 8.0f, -1, 0, 0.5f,  2, 12, 0,    0,     0,     1},   // the clarity steps, DM_VK_GSR2_CLARITY 0..4
    {"c1", 0.05f, 0.20f, 1.25f, 0.7f, 2.0f, 8.0f, -1, 0, 0.75f, 2, 8,  0.25f, 0.5f, 1,     1},
    {"m2", 0.05f, 0.30f, 1.25f, 0.7f, 2.0f, 8.0f, -1, 0, 1,     2, 4,  0.5f, 0.5f,  1,     1},   // c2, the default
    {"c3", 0.05f, 0.50f, 1.25f, 0.7f, 2.0f, 8.0f, -1, 0, 1,     2, 2,  0.9f, 0.5f,  1,     1},
    {"c4", 0.05f, 0.50f, 1.25f, 0.7f, 2.0f, 8.0f, -1, 0, 1,     2, 2,  1.0f, 0.75f, 0.75f, 1},
};
enum { G_NT = sizeof G_TUNES / sizeof G_TUNES[0], G_CLARITY0 = 3 };
static float ovr(float v, float o) { return isnan(o) ? v : o; }
static struct {
    int state; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkPipeline p[NPIPE]; VkSampler ns, ls; int blit_ok; VkFormat blit_fmt;
    wimg t, e, r, ycc, mda[2], mdc, luma[2], h[2];   // FSR 1: t (render size); both: e (scene colour), r (RCAS); GSR2: ycc, mda, mdc, luma (render size), h (history)
    VkExtent3D work_limit;
    int m, hc, lmode, failed_conv; uint64_t n; float lsig[20];
} D;

static VkResult dl_pipeline(int k) {
    static const uint32_t *const code[NPIPE] = {vka_dlss_prep, vka_dlss_easu, vka_dlss_rcas, vka_gsr2_convert, vka_gsr2_activate, vka_gsr2_upscale, vka_dlss_copy, vka_gsr2_convert_output};
    static const size_t size[NPIPE] = {sizeof vka_dlss_prep, sizeof vka_dlss_easu, sizeof vka_dlss_rcas, sizeof vka_gsr2_convert, sizeof vka_gsr2_activate, sizeof vka_gsr2_upscale, sizeof vka_dlss_copy, sizeof vka_gsr2_convert_output};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size[k], .pCode = code[k]}; VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    if (r) return r;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = D.lay};
    VkPipeline pipeline;
    r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &pipeline);
    if (!r) D.p[k] = pipeline;
    vk.vkDestroyShaderModule(V.dev, m, NULL);
    return r;
}
// Compile just one conversion at startup. A second grid needs its own
// pipeline only when a later evaluation actually uses it.
static int dl_ready(int conv) {
    if (D.state) {
        if (D.state < 0 || !conv || D.p[conv]) return D.state > 0;
        if (D.failed_conv == conv) return 0;
        VkResult r = dl_pipeline(conv);
        if (!r) return 1;
        VRED("DLSS stand-in: motion pipeline %d: the bilinear blit instead", r);
        D.failed_conv = conv; return 0;
    }
    D.state = -1;
    if (!V.push_desc) { VRED("DLSS stand-in: no push descriptors: the bilinear blit instead"); return 0; }
    VkDescriptorSetLayoutBinding b[6];
    for (uint32_t i = 0; i < 6; i++) b[i] = (VkDescriptorSetLayoutBinding){i, i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 6, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &D.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &D.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &D.lay);
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &D.ns);
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &D.ls);
    for (int k = 0; k < P_GCONV_OUT && !r; k++) r = dl_pipeline(k == P_GCONV && conv ? conv : k);
    if (r) { VRED("DLSS stand-in: pipelines %d: the bilinear blit instead", r); return 0; }
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R16G16B16A16_SFLOAT, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) { VRED("DLSS stand-in: RGBA16F is no storage image / blit source here: the bilinear blit instead"); return 0; }
    VLOGQ(present, "DLSS stand-in: FSR 1 and Snapdragon GSR2 3-pass pipelines ready (GSR2: BSD-3-Clause, runtime/vulkan/gsr2/LICENSE)");
    D.state = 1; return 1;
}
// These are Vulkan work images. Neither their byte counts nor their binding
// alignments describe the guest network builder's storage (NVN2 slot 642).
enum { WORK_USAGE = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
static void wimg_destroy(wimg *w) {
    if (w->view) vk.vkDestroyImageView(V.dev, w->view, NULL);
    if (w->img) vk.vkDestroyImage(V.dev, w->img, NULL);
    if (w->mem) vk.vkFreeMemory(V.dev, w->mem, NULL);
}
static void wimg_retire(void *p) {
    for (wimg *w = p; w->img; w++) wimg_destroy(w);
}
static VkResult wimg_new(wimg *w, uint32_t width, uint32_t height) {
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = {width, height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = WORK_USAGE};
    // Failed Vulkan calls need not preserve their output arguments.
    VkImage img;
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &img);
    if (r) return r;
    *w = (wimg){.img = img, .w = width, .h = height};
    VkMemoryRequirements mr;
    vk.vkGetImageMemoryRequirements(V.dev, img, &mr);
    if (!mr.size || mr.size > V.max_alloc || !mr.alignment || (mr.alignment & (mr.alignment - 1))) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    uint32_t type, bits = mr.memoryTypeBits;
    for (;;) {
        type = vka_mem_type(bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        if (type == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (mr.size <= V.memp.memoryHeaps[V.memp.memoryTypes[type].heapIndex].size) break;
        bits &= ~(1u << type);
    }
    // One allocation per image, including any driver padding. Offset zero
    // satisfies every binding alignment and supports required dedication.
    VkMemoryDedicatedAllocateInfo di = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = img};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &di, .allocationSize = mr.size, .memoryTypeIndex = type};
    VkDeviceMemory mem;
    r = vk.vkAllocateMemory(V.dev, &ai, NULL, &mem);
    if (r) return r;
    w->mem = mem;
    r = vk.vkBindImageMemory(V.dev, img, mem, 0);
    if (r) return r;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView view;
    r = vk.vkCreateImageView(V.dev, &vi, NULL, &view);
    if (!r) w->view = view;
    return r;
}
typedef struct { wimg *image; int display, history; } work_slot;
static const work_slot gsr_work[] = {
    {&D.ycc}, {&D.mdc}, {&D.mda[0], 0, 1}, {&D.luma[0], 0, 1}, {&D.h[0], 1, 1},
    {&D.mda[1], 0, 1}, {&D.luma[1], 0, 1}, {&D.h[1], 1, 1}, {&D.e, 1}, {&D.r, 1}
};
static const work_slot fsr_work[] = {{&D.t}, {&D.e, 1}, {&D.r, 1}};
enum { MAX_WORK = sizeof gsr_work / sizeof *gsr_work };
// Stage every changed image before recording clears or replacing any history.
// If even the last allocation fails the previous set stays intact.
static int work_resize(VkCommandBuffer cb, const work_slot *slots, int count, uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh, unsigned dirty) {
    if (count > MAX_WORK) return 0;
    if (!D.work_limit.width) {
        VkImageFormatProperties ip;
        VkResult r = vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, WORK_USAGE, 0, &ip);
        if (r || !(ip.sampleCounts & VK_SAMPLE_COUNT_1_BIT)) return 0;
        D.work_limit = ip.maxExtent;
    }
    uint32_t w = iw > ow ? iw : ow, h = ih > oh ? ih : oh;
    const uint32_t *groups = V.props.limits.maxComputeWorkGroupCount;
    if (!iw || !ih || !ow || !oh || w > D.work_limit.width || h > D.work_limit.height || (w - 1) / 8 >= groups[0] || (h - 1) / 8 >= groups[1]) return 0;
    wimg next[MAX_WORK] = {0}, old[MAX_WORK + 1];
    int n = 0, reset = 0;
    for (int i = 0; i < count; i++) if (dirty & (1u << i)) {
        uint32_t width = slots[i].display ? ow : iw, height = slots[i].display ? oh : ih;
        VkResult r = wimg_new(&next[i], width, height);
        if (r) { VRED_ONCE("DLSS stand-in: work image %ux%u: %d", width, height, r); goto fail; }
        if (slots[i].image->img) old[n++] = *slots[i].image;
        reset |= slots[i].history;
    }
    old[n] = (wimg){0};
    if (n && !vka_after_copy(vka_fence_use(), wimg_retire, old, (n + 1) * sizeof *old)) goto fail;
    for (int i = 0; i < count; i++) if (next[i].img) {
        *slots[i].image = next[i];
        // The first read of a history has weight zero, but 0 * NaN is NaN.
        vka_img_barrier(cb, next[i].img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        VkClearColorValue z = {{0, 0, 0, 0}};
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk.vkCmdClearColorImage(cb, next[i].img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
    }
    return 1 + reset;
fail:
    for (int i = 0; i < count; i++) wimg_destroy(&next[i]);
    return 0;
}
// 2 for fresh history, 1 for success without a history change, 0 on failure.
static int work_get_slots(VkCommandBuffer cb, const work_slot *slots, int count, uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {
    unsigned dirty = 0;
    for (int i = 0; i < count; i++) {
        const wimg *p = slots[i].image;
        if (!p->img || p->w != (slots[i].display ? ow : iw) || p->h != (slots[i].display ? oh : ih)) dirty |= 1u << i;
    }
    return dirty ? work_resize(cb, slots, count, iw, ih, ow, oh, dirty) : 1;
}
#define work_get(cb, slots, iw, ih, ow, oh) work_get_slots(cb, slots, sizeof(slots) / sizeof *(slots), iw, ih, ow, oh)
// The scaling copy only needs its output image.
static int wimg_get(VkCommandBuffer cb, wimg *w, uint32_t width, uint32_t height) {
    const work_slot single[] = {{w, 1}};
    return work_get(cb, single, width, height, width, height);
}
// One compute pass: inputs in[0..3] (sampled, GENERAL; missing ones repeat in[0]) with samplers sm, outputs out[0..1] (storage; a missing second repeats the first)
static void dpass(VkCommandBuffer cb, int pipe, const VkImageView in[4], const VkSampler sm[4], VkImageView o0, VkImageView o1, const void *pc, uint32_t w, uint32_t h) {
    VkDescriptorImageInfo ii[6]; VkWriteDescriptorSet wr[6];
    for (int i = 0; i < 6; i++) {
        ii[i] = i < 4 ? (VkDescriptorImageInfo){sm[i] ? sm[i] : D.ns, in[i] ? in[i] : in[0], VK_IMAGE_LAYOUT_GENERAL} : (VkDescriptorImageInfo){VK_NULL_HANDLE, i == 4 || !o1 ? o0 : o1, VK_IMAGE_LAYOUT_GENERAL};
        wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = (uint32_t)i, .descriptorCount = 1,
                                       .descriptorType = i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[i]};
    }
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, D.p[pipe]);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, D.lay, 0, 6, wr);
    vk.vkCmdPushConstants(cb, D.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
    vk.vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    if (vka_gp_active) {
        static const char *const label[NPIPE] = {
            [P_PREP] = "FSR1-prepare", [P_EASU] = "FSR1-EASU", [P_RCAS] = "RCAS-alpha", [P_GCONV] = "GSR2-convert", [P_GCONV_OUT] = "GSR2-convert",
            [P_GACT] = "GSR2-activate", [P_GUP] = "GSR2-upscale", [P_COPY] = "scale-copy"
        };
        vka_gp_builtin(cb, label[pipe], (uint64_t)((w + 7) / 8) * ((h + 7) / 8));
    }
    vka_barrier(cb);
    vka_compute_push_invalidate();
}
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
// A sampled view of im in fmt (the texture's view format: an sRGB texture's view decodes, see vka_dlss_run), else in the image's own view format
static VkImageView src_view(vka_img *im, uint32_t lv, VkImageAspectFlags asp, VkFormat fmt) {
    if (im->samples > 1 || !(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return VK_NULL_HANDLE;
    return vka_view(im, fmt ? fmt : im->f.view ? im->f.view : im->f.vk, VK_IMAGE_VIEW_TYPE_2D, asp, lv, 1, 0, 1, NULL);
}
static int blit_dst_ok(vka_img *d) {
    if (D.blit_fmt != d->f.vk) {
        VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, d->f.vk, &fp); D.blit_fmt = d->f.vk; D.blit_ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;
        if (!D.blit_ok) VRED("DLSS stand-in: the output's VkFormat %d is no blit destination: the bilinear blit instead", d->f.vk);
    }
    return D.blit_ok;
}

// The scaling copy (fsr/dlss_copy.comp): the rectangle sx, sy, iw x ih of the colour view in (an image of tw x th) scaled bilinearly to ow x oh, sRGB-encoded when enc,
// through the RGBA16F work image r into d's rectangle dx, dy (level dl). For an input and an output texture that differ in sRGB, where a blit would move the encoded
// values as they are (vka_exec.c dlss_eval), and for FSR 3.1's linear result into an sRGB output (vka_fsr3.c). 0 = not done
int vka_dlss_scale_alpha(VkCommandBuffer cb, VkImageView in, int sx, int sy, int iw, int ih, uint32_t tw, uint32_t th,
                         VkImageView alpha_in, float jx, float jy, int aw, int ah, uint32_t atw, uint32_t ath,
                         vka_img *d, uint32_t dl, int dx, int dy, int ow, int oh, int enc) {
    if (!in || !dl_ready(0) || d->f.kind || !blit_dst_ok(d) || !wimg_get(cb, &D.r, ow, oh)) return 0;
    vka_barrier(cb);
    // enc_pad: the shader's vec2 abase starts on an 8-byte boundary (offset 40), not right after enc (36); without it every alpha constant read one float late
    struct { float base[2], scale[2], rcp[2]; int32_t size[2], enc, enc_pad; float abase[2], ascale[2], arcp[2], lo[2], hi[2], ahi[2]; int32_t pad[10]; } pc = {
        {(float)sx, (float)sy}, {(float)iw / ow, (float)ih / oh}, {1.0f / tw, 1.0f / th}, {ow, oh}, enc, 0,
        {jx, jy}, {(float)aw / ow, (float)ah / oh}, {1.0f / atw, 1.0f / ath},
        // Both crops start at sx,sy (zero for FSR 3.1). Alpha can have a different extent. Jitter moves the sample, never the crop.
        {sx + 0.5f, sy + 0.5f}, {sx + iw - 0.5f, sy + ih - 0.5f}, {sx + aw - 0.5f, sy + ah - 0.5f}, {0}};
    _Static_assert(sizeof pc == 128 && offsetof(__typeof__(pc), lo) == 64, "dlss_copy.comp push constants");
    _Static_assert(offsetof(__typeof__(pc), abase) == 40, "dlss_copy.comp's push constant block (vec2 abase at offset 40)");
    { VkImageView v[4] = {in, alpha_in}; VkSampler sm[4] = {D.ls, D.ls}; dpass(cb, P_COPY, v, sm, D.r.view, VK_NULL_HANDLE, &pc, ow, oh); }
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {ow, oh, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, dl, 0, 1}, {{dx, dy, 0}, {dx + ow, dy + oh, 1}}};
    vk.vkCmdBlitImage(cb, D.r.img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
    vka_barrier(cb);
    return 1;
}
int vka_dlss_scale(VkCommandBuffer cb, VkImageView in, int sx, int sy, int iw, int ih, uint32_t tw, uint32_t th, vka_img *d, uint32_t dl, int dx, int dy, int ow, int oh, int enc) {
    return vka_dlss_scale_alpha(cb, in, sx, sy, iw, ih, tw, th, in, (float)sx, (float)sy, iw, ih, tw, th, d, dl, dx, dy, ow, oh, enc);
}
int vka_dlss_ready(void) { return dl_ready(0); }

// Each sampled rectangle is relative to its own image level. Check the extent
// before adding the base in the shader, including when a texture aliases a mip.
static int dlss_rect_fits(const vka_img *im, uint32_t lv, const int32_t base[2], int iw, int ih) {
    uint32_t w = im->w >> lv, h = im->h >> lv;
    if (!w) w = 1;
    if (!h) h = 1;
    return base[0] >= 0 && base[1] >= 0 && (uint32_t)base[0] < w && (uint32_t)base[1] < h &&
           (uint32_t)iw <= w - (uint32_t)base[0] && (uint32_t)ih <= h - (uint32_t)base[1];
}

// Both temporal upscalers average colours squeezed by c / (1 + max(c)), so one frame's bright sample cannot rule a pixel. DLSS does that only for a game that sets NGX's
// IsHDR flag; without it the colour is averaged as it is. PRAGMATA sets no flag and hands over lamps and signs near 10: squeezed, a lamp that covers a quarter of a pixel
// kept 13 % of its light in GSR2 and 57 % in FSR 3.1. So without the flag the colour is first scaled down to where the squeeze is almost straight. 0: with the flag, or
// DM_VK_DLSS_LDR=0
float vka_dlss_range(uint32_t flags, float ldr) { return flags & 1 || !VKA_ENV("DM_VK_DLSS_LDR", 1) ? 0 : ldr; }
int vka_dlss_run(VkCommandBuffer cb, const p_dlss *o, int mode, vka_img *s, uint32_t sl, VkFormat sfmt, int sx, int sy, int iw, int ih, vka_img *d, uint32_t dl, int enc, int dx, int dy, int ow, int oh) {
    int full = mode == 3 && vka_dlss_output_motion(o, iw, ih, ow, oh), conv = full ? P_GCONV_OUT : P_GCONV, mw = full ? ow : iw, mh = full ? oh : ih;   // mw x mh: the motion's grid
    if (mode < 2 || mode > 3 || !dl_ready(mode == 3 ? conv : 0)) return 0;
    if (d->f.kind) { VRED_ONCE("DLSS stand-in: an integer or depth output (VkFormat %d): the bilinear path instead", d->f.vk); return 0; }
    if (!blit_dst_ok(d)) return 0;
    VkImageView cv = src_view(s, sl, VK_IMAGE_ASPECT_COLOR_BIT, sfmt);
    if (!cv) { VRED_ONCE("DLSS stand-in: no sampled view of the input colour (VkFormat %d): the bilinear blit instead", s->f.vk); return 0; }
    float sharp = VKA_ENVF("DM_VK_DLSS_SHARP", 15); sharp = sharp < 0 ? 0 : sharp > 100 ? 100 : sharp; sharp /= 100;
    float jsx = VKA_ENVF("DM_VK_DLSS_JX", 1), jsy = VKA_ENVF("DM_VK_DLSS_JY", 1);
    float jx = o->jitter[0] * jsx, jy = o->jitter[1] * jsy;
    const float ldr = vka_dlss_range(o->flags, 0.02f), pre = ldr > 0 ? vka_dlss_pre(o) : 1, range = ldr > 0 ? ldr : 1;   // the history without the game's pre-exposure, which can change every frame
    const char *how = "";
    if (mode == 3) {
        const tex_t *dt = o->tex[DLSS_DEPTH], *mt = o->tex[DLSS_MOTION];
        vka_img *di = dt ? vka_tex_get(dt, cb) : NULL, *mi = mt ? vka_tex_get(mt, cb) : NULL;
        uint32_t dlv = 0, mlv = 0;
        VkImageView dv = di && (di->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && vka_img_lv(di, &dlv) ? src_view(di, dlv, VK_IMAGE_ASPECT_DEPTH_BIT, 0) : VK_NULL_HANDLE;
        VkImageView mv = mi && (mi->aspect & VK_IMAGE_ASPECT_COLOR_BIT) && vka_img_lv(mi, &mlv) ? src_view(mi, mlv, VK_IMAGE_ASPECT_COLOR_BIT, 0) : VK_NULL_HANDLE;
        if (!dv || !mv) { VRED_ONCE("DLSS stand-in: GSR2 without a sampled depth (%s) or motion (%s) image: FSR 1 instead", dv ? "ok" : "none", mv ? "ok" : "none"); mode = 2; }
        else if (!dlss_rect_fits(di, dlv, o->base[DLSS_DEPTH], iw, ih) || !dlss_rect_fits(mi, mlv, o->base[DLSS_MOTION], mw, mh)) {
            VRED_ONCE("DLSS stand-in: depth or motion rectangle outside its sampled mip, using FSR 1");
            mode = 2;
        } else {
            int ready = work_get(cb, gsr_work, iw, ih, ow, oh);
            if (!ready) { D.lmode = 0; return 0; }
            int f = ready == 2 || D.lmode != 3;   // a switch back into GSR2 starts the history again
            vka_barrier(cb);
            if (D.lmode != 3) VLOGQ(present, "DLSS stand-in: GSR2 depth VkFormat %d %ux%u, motion VkFormat %d %ux%u grid %dx%d, colour VkFormat %d %ux%u, mv scale %.1f %.1f, flags %#x",
                                    di->f.vk, di->w, di->h, mi->f.vk, mi->w, mi->h, mw, mh, s->f.vk, s->w, s->h, o->mv[0], o->mv[1], o->flags);
            // The tune: DM_VK_GSR2_TUNE when set (0..7, dev A/B), else the clarity step (the launcher's Motion clarity slider, DM_VK_GSR2_CLARITY 0..4, default 2 = m2)
            int ti = VKA_ENV("DM_VK_GSR2_TUNE", -1), cl = VKA_ENV("DM_VK_GSR2_CLARITY", 2); cl = cl < 0 ? 0 : cl > 4 ? 4 : cl;
            if (ti < 0 || ti >= G_NT) ti = G_CLARITY0 + cl;
            g_tune T = G_TUNES[ti];
            T.vrej = ovr(T.vrej, VKA_ENVF("DM_VK_GSR2_VREJ", NAN)); T.vlo = ovr(T.vlo, VKA_ENVF("DM_VK_GSR2_VLO", NAN)); T.vk = ovr(T.vk, VKA_ENVF("DM_VK_GSR2_VK", NAN));
            T.sfcap = ovr(T.sfcap, VKA_ENVF("DM_VK_GSR2_SFCAP", NAN)); T.mvnear = ovr(T.mvnear, VKA_ENVF("DM_VK_GSR2_MVNEAR", NAN));
            T.boxmotw = ovr(T.boxmotw, VKA_ENVF("DM_VK_GSR2_BOXMOTW", NAN)); T.bsmov = ovr(T.bsmov, VKA_ENVF("DM_VK_GSR2_BSMOV", NAN)); T.lag = ovr(T.lag, VKA_ENVF("DM_VK_GSR2_LAG", NAN));
            float sg = VKA_ENVF("DM_VK_GSR2_MV", 1), kfov = VKA_ENVF("DM_VK_GSR2_KFOV", 1), minlerp = VKA_ENVF("DM_VK_GSR2_MINLERP", 0.3f), hmin = VKA_ENVF("DM_VK_GSR2_HMIN", 0.1f);
            float hsmov = T.hsmov < 0 ? T.hscale : T.hsmov;
            float sig[20] = {sg, jsx, jsy, kfov, minlerp, hmin, (float)ti, sharp, 0, (float)cl, T.sfcap, T.vrej, T.vlo, T.vk, T.mvnear, T.boxmotw, T.bsmov, T.lag, 0, 0};
            if (memcmp(sig, D.lsig, sizeof sig) || D.lmode != 3) { memcpy(D.lsig, sig, sizeof sig);
                VLOGQ(present, "DLSS stand-in: GSR2 3-pass, tune %s (clarity %d; motw %.2f boxmotw %.2f bsmov %.2f hscale %.2f lag %.2f ramp %.0f..%.0f hcr %.0f sfcap %.0f vrej %.2f/%.2f/%.2f mvnear %.0f), RCAS %.0f, "
                     "signs: motion %+.0f, jitter x %+.0f y %+.0f; Kfov %.2f, min lerp %.2f, hmin %.2f",
                     T.name, cl, T.motw, T.boxmotw, T.bsmov, T.hscale, T.lag, T.mlo, T.mhi, T.hcr, T.sfcap, T.vrej, T.vlo, T.vk, T.mvnear, sharp * 100, sg, jsx, jsy, kfov, minlerp, hmin); }
            float mvs[2] = {vka_dlss_motion_uv(o, 0, mw, mh) * sg, vka_dlss_motion_uv(o, 1, mw, mh) * sg};
            float rst = (o->reset || f) ? 1.0f : 0.0f;
            struct { float rs[2], rr[2], mvs[2], kfov, reset; int32_t cbase[2]; float vrej, vlo, vk, range; int32_t dbase[2], mbase[2]; float motion_grid[2], pad[12]; } pc3 = {{(float)iw, (float)ih}, {1.0f / iw, 1.0f / ih}, {mvs[0], mvs[1]}, kfov, rst, {sx, sy},
                T.vrej, T.vlo, T.vk, range / pre, {o->base[DLSS_DEPTH][0], o->base[DLSS_DEPTH][1]}, {o->base[DLSS_MOTION][0], o->base[DLSS_MOTION][1]}, {full ? (float)ow / iw : 0, full ? (float)oh / ih : 0}, {0}};
            _Static_assert(offsetof(__typeof__(pc3), dbase) == 56 && offsetof(__typeof__(pc3), mbase) == 64 && offsetof(__typeof__(pc3), motion_grid) == 72, "gsr2_convert.comp rectangle bases");
            int m = D.m ^ 1;
            { VkImageView in[4] = {dv, cv, mv, dv}; VkSampler sm[4] = {D.ns, D.ns, D.ns, D.ns}; dpass(cb, conv, in, sm, D.ycc.view, D.mda[m].view, &pc3, iw, ih); }
            { VkImageView in[4] = {D.luma[m ^ 1].view, D.mda[m].view, D.ycc.view, D.mda[m ^ 1].view}; VkSampler sm[4] = {D.ns, D.ns, D.ns, D.ns}; dpass(cb, P_GACT, in, sm, D.mdc.view, D.luma[m].view, &pc3, iw, ih); }
            D.m = m;
            int cur = D.hc ^ 1; float area = (float)ow * oh / ((float)iw * ih), sr = area * area * area;
            struct { float rs[2], os[2], rr[2], orr[2], jit[2], scale[2], minlerp, reset; int32_t tm, tap9; float hmin, motw, lag, boxmotw, hscale, mlo, mrcp, hsmov, afmot, bsmov, hcr, mvnear, range, pad[3]; } pc1 = {
                {(float)iw, (float)ih}, {(float)ow, (float)oh}, {1.0f / iw, 1.0f / ih}, {1.0f / ow, 1.0f / oh}, {jx, jy}, {(float)ow / iw, sr < T.sfcap ? sr : T.sfcap}, minlerp, rst, 1, 1,
                hmin, T.motw, T.lag, T.boxmotw, T.hscale, T.mlo, T.mhi > T.mlo ? 1.0f / (T.mhi - T.mlo) : 0.0f, hsmov, T.afmot, T.bsmov, T.hcr, T.mvnear, range, {0}};
            _Static_assert(sizeof pc1 == 128 && sizeof pc3 == 128, "push constants");
            { VkImageView in[4] = {D.h[D.hc].view, D.mdc.view, D.ycc.view, D.ycc.view}; VkSampler sm[4] = {D.ls, D.ls, D.ns, D.ns}; dpass(cb, P_GUP, in, sm, D.h[cur].view, D.e.view, &pc1, ow, oh); }
            D.hc = cur;
            how = "GSR2 3-pass + RCAS";
        }
    }
    if (mode == 2) {
        if (!work_get(cb, fsr_work, iw, ih, ow, oh)) { D.lmode = 0; return 0; }
        vka_barrier(cb);
        float un = VKA_ENVF("DM_VK_DLSS_UNJITTER", 1);
        if (D.lmode != 2 || D.lsig[8] != un || D.lsig[7] != sharp || D.lsig[1] != jsx || D.lsig[2] != jsy) { D.lsig[8] = un; D.lsig[7] = sharp; D.lsig[1] = jsx; D.lsig[2] = jsy;
            VLOGQ(present, "DLSS stand-in: FSR 1 (EASU + RCAS %.0f), un-jitter x%.2f (jitter signs x %+.0f y %+.0f)", sharp * 100, un, jsx, jsy); }
        struct { int32_t size[2], base[2], tm; int32_t pad[27]; } pp = {{iw, ih}, {sx, sy}, 1, {0}};
        { VkImageView in[4] = {cv}; VkSampler sm[4] = {D.ns}; dpass(cb, P_PREP, in, sm, D.t.view, VK_NULL_HANDLE, &pp, iw, ih); }
        // AMD's FsrEasuCon for the whole work image, its sampling position moved by the frame's jitter: the game drew the point that belongs at input position p at
        // p + jitter (GSR2 reads the colour at its output UV + jitter / render size the same way), so output pixel o reads (o + 0.5) * scale - 0.5 + jitter
        float sxr = (float)iw / ow, syr = (float)ih / oh, rw = 1.0f / iw, rh = 1.0f / ih;
        float easu[16] = {sxr, syr, 0.5f * sxr - 0.5f + jx * un, 0.5f * syr - 0.5f + jy * un, rw, rh, rw, -rh, -rw, 2 * rh, rw, 2 * rh, 0, 4 * rh, 0, 0};
        uint32_t pe[32] = {0}; for (int i = 0; i < 16; i++) pe[i] = fbits(easu[i]); pe[16] = (uint32_t)ow; pe[17] = (uint32_t)oh;
        { VkImageView in[4] = {D.t.view}; VkSampler sm[4] = {D.ls}; dpass(cb, P_EASU, in, sm, D.e.view, VK_NULL_HANDLE, pe, ow, oh); }
        how = "FSR 1 EASU + RCAS";
    }
    {   // RCAS on the scene colour (tonemapped), the tonemap undone, sRGB-encoded for an sRGB output; the alpha is the input colour's, read bilinearly where the output pixel
        // lies in the input rectangle (plus the jitter, as EASU and GSR2 read the colour): NVN2's DLSS keeps the colour's alpha, and a game may composite its output by it
        // (Fast Fusion's main menu: the 3D layer drawn over the menu with SRC_ALPHA blending); the upscalers above keep colour only
        uint32_t tw = s->w >> sl ? s->w >> sl : 1, th = s->h >> sl ? s->h >> sl : 1;
        struct { uint32_t con0[4]; int32_t size[2], itm, enc; float abase[2], ascale[2], arcp[2], lo[2], hi[2], range; int32_t pad[13]; } pr = {{fbits(sharp), 0, 0, 0}, {ow, oh}, 1, enc,
            {sx + jx, sy + jy}, {(float)iw / ow, (float)ih / oh}, {1.0f / tw, 1.0f / th},
            {sx + 0.5f, sy + 0.5f}, {sx + iw - 0.5f, sy + ih - 0.5f}, mode == 3 ? range / pre : 1, {0}};
        _Static_assert(sizeof pr == 128 && offsetof(__typeof__(pr), lo) == 56 && offsetof(__typeof__(pr), range) == 72, "dlss_rcas.comp push constants");
        VkImageView in[4] = {D.e.view, cv}; VkSampler sm[4] = {D.ns, D.ls}; dpass(cb, P_RCAS, in, sm, D.r.view, VK_NULL_HANDLE, &pr, ow, oh);
    }
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {ow, oh, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, dl, 0, 1}, {{dx, dy, 0}, {dx + ow, dy + oh, 1}}};
    vk.vkCmdBlitImage(cb, D.r.img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
    vka_barrier(cb);
    D.lmode = mode; D.n++;
    if (D.n == 1 || (!(D.n & (D.n - 1)) && D.n <= 4096) || D.n % 18000 == 0)
        VLOGQ(present, "DLSS stand-in (%s): %dx%d → %dx%d, reset %u, jitter %.3f %.3f (%llu evaluations)", how, iw, ih, ow, oh, o->reset, o->jitter[0], o->jitter[1], (unsigned long long)D.n);
    return mode;
}
#endif
