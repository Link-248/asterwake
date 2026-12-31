// Runs the renderer's GSR2 shaders (gsr2/vka_gsr2_spv.h) on a software Vulkan driver over a made-up scene and prints the RMS error against the scene itself: a blue
// cloud with an orange rim before a near-white sky, and fine dark lines. usage: test_gsr2_lag <lag> <0 still, 1 moving with motion data, 2 moving without, 3 still thin lines> <pixels a frame>
// SWIFTSHADER: the driver's library. Built and judged by test_gsr2_lag.py
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vulkan/gsr2/vka_gsr2_spv.h"
#ifndef RANGE
#define RANGE 0.02f   // vka_dlss.c: the scale for a colour the game does not call HDR; 1 for HDR
#endif
enum { IW = 192, IH = 108, OW = 384, OH = 216, FRAMES = 96 };
#define FN(n) static PFN_##n n;
#define FNS(X) X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkCreateDevice) X(vkGetDeviceQueue) X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkBindImageMemory) X(vkMapMemory) X(vkGetImageSubresourceLayout) X(vkCreateImageView) X(vkCreateSampler) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateShaderModule) X(vkCreateComputePipelines) X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch) X(vkCmdPipelineBarrier) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkResetCommandPool) X(vkResetDescriptorPool)
FNS(FN)
#define OK(e) do { VkResult r_ = (e); if (r_) { fprintf(stderr, "%s: %d\n", #e, r_); exit(1); } } while (0)
static VkDevice dev; static VkQueue q; static VkCommandPool cpool; static VkDescriptorPool dpool; static VkDescriptorSetLayout dsl; static VkPipelineLayout pl; static VkSampler ns, ls; static VkCommandBuffer cb;
typedef struct { VkImage im; VkImageView v; uint8_t *p; size_t pitch; int w, h; } img;
static img mk(int w, int h) {
    img o = {.w = w, .h = h};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, {w, h, 1}, 1, 1, 1, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT};
    OK(vkCreateImage(dev, &ci, 0, &o.im)); VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, o.im, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, r.size, 0}; VkDeviceMemory m; OK(vkAllocateMemory(dev, &ai, 0, &m)); OK(vkBindImageMemory(dev, o.im, m, 0));
    OK(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, (void **)&o.p)); VkImageSubresource sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}; VkSubresourceLayout l; vkGetImageSubresourceLayout(dev, o.im, &sr, &l); o.p += l.offset; o.pitch = l.rowPitch;
    memset(o.p, 0, l.rowPitch * h);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, o.im, VK_IMAGE_VIEW_TYPE_2D, ci.format, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}; OK(vkCreateImageView(dev, &vi, 0, &o.v)); return o;
}
static void put(img *o, int x, int y, float r, float g, float b, float a) { __fp16 *t = (__fp16 *)(o->p + y * o->pitch) + 4 * x; t[0] = r; t[1] = g; t[2] = b; t[3] = a; }
static void get(img *o, int x, int y, float *c) { __fp16 *t = (__fp16 *)(o->p + y * o->pitch) + 4 * x; for (int i = 0; i < 4; i++) c[i] = t[i]; }
static VkPipeline pipe_(const uint32_t *code, size_t n) {
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, n, code}; VkShaderModule m; OK(vkCreateShaderModule(dev, &si, 0, &m));
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main"}, pl}; VkPipeline p; OK(vkCreateComputePipelines(dev, 0, 1, &ci, 0, &p)); return p;
}
static void pass(VkPipeline p, const VkImageView *in, const VkSampler *sm, VkImageView a, VkImageView b, const void *pc, int w, int h) {
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, dpool, 1, &dsl}; VkDescriptorSet s; OK(vkAllocateDescriptorSets(dev, &ai, &s));
    VkDescriptorImageInfo ii[6]; VkWriteDescriptorSet wr[6];
    for (int i = 0; i < 6; i++) { ii[i] = (VkDescriptorImageInfo){i < 4 ? sm[i] : 0, i < 4 ? in[i] : i == 4 ? a : b, VK_IMAGE_LAYOUT_GENERAL}; wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, s, i, 0, 1, i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii[i]}; }
    vkUpdateDescriptorSets(dev, 6, wr, 0, 0); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &s, 0, 0);
    vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc); vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, 0, 0, 0);
}
static float ss(float a, float b, float x) { x = (x - a) / (b - a); x = x < 0 ? 0 : x > 1 ? 1 : x; return x * x * (3 - 2 * x); }
// The scene in output pixels: blue cloud below a wavy edge, orange rim, near-white sky, and fine dark lines at the top left for sharpness
static int lines;   // scene 3: a ship's rails, slanted bands and lines about a pixel wide
static void scene(float x, float y, float *c) {
    if (lines == 2) { float v = fmodf(x, 5) < 2 && fmodf(y, 5) < 2 ? 10 : 0.02f; c[0] = c[1] = c[2] = v; return; }   // small lights far above 1
    if (lines) {
        float d = y - 0.55f * x - 20, v = d > 0 && d < 40 ? 0.45f : d > 90 ? 0.15f : 0.75f;
        if (fabsf(d - 60) < 0.7f || fabsf(y + 1.7f * x - 300) < 0.7f) v = 0.1f;
        if (fabsf(d + 30) < 1) v = 0.98f;
        c[0] = v; c[1] = v * 0.95f; c[2] = v * 0.9f; return;
    }
    float e = 110 + 26 * sinf(x * 0.045f) + 9 * sinf(x * 0.16f + 1) + 3 * sinf(x * 0.5f), d = y - e;
    float cl = ss(-2, 2, d), rim = expf(-(d + 4) * (d + 4) / 10) * (0.5f + 0.5f * sinf(x * 0.07f));
    float sky[3] = {0.86f, 0.90f, 0.90f}, blue[3] = {0.03f, 0.25f, 0.45f}, orange[3] = {0.80f, 0.50f, 0.34f};
    float tex = 0.85f + 0.15f * sinf(x * 0.21f) * sinf(y * 0.17f);
    for (int i = 0; i < 3; i++) { float s = sky[i] + (orange[i] - sky[i]) * rim; c[i] = s + (blue[i] * tex - s) * cl; }
    if (y < 60 && x < 150) { float l = ss(0.55f, 0.8f, sinf((x + 0.3f * y) * 0.9f)); for (int i = 0; i < 3; i++) c[i] *= 1 - 0.7f * l; }
}
static float halton(int i, int b) { float f = 1, r = 0; while (i) { f /= b; r += f * (i % b); i /= b; } return r; }
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    float lag = atof(argv[1]), speed = atof(argv[3]); int mode = atoi(argv[2]); if (mode >= 3) { lines = mode - 2; mode = 0; }
    void *lib = dlopen(getenv("SWIFTSHADER"), RTLD_NOW); if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    PFN_vkGetInstanceProcAddr gp = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr"); vkCreateInstance = (PFN_vkCreateInstance)gp(0, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1}; VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app}; VkInstance in; OK(vkCreateInstance(&ic, 0, &in));
#define LD(n) if (!n) n = (PFN_##n)gp(in, #n);
    FNS(LD)
    uint32_t n = 1; VkPhysicalDevice pd; vkEnumeratePhysicalDevices(in, &n, &pd); float pr = 1; VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &pr};
    VkPhysicalDeviceFeatures ft = {.shaderStorageImageExtendedFormats = 1}; VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .pEnabledFeatures = &ft}; OK(vkCreateDevice(pd, &dc, 0, &dev)); vkGetDeviceQueue(dev, 0, 0, &q);
    VkDescriptorSetLayoutBinding b[6]; for (int i = 0; i < 6; i++) b[i] = (VkDescriptorSetLayoutBinding){i, i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 6, b}; OK(vkCreateDescriptorSetLayout(dev, &dl, 0, &dsl)); VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &dsl, 1, &pcr}; OK(vkCreatePipelineLayout(dev, &pi, 0, &pl));
    VkSamplerCreateInfo sc = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .addressModeU = 2, .addressModeV = 2, .addressModeW = 2}; OK(vkCreateSampler(dev, &sc, 0, &ns)); sc.magFilter = sc.minFilter = VK_FILTER_LINEAR; OK(vkCreateSampler(dev, &sc, 0, &ls));
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 64}}; VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 16, 2, ps}; OK(vkCreateDescriptorPool(dev, &dp, 0, &dpool));
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; OK(vkCreateCommandPool(dev, &cpi, 0, &cpool)); VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1}; OK(vkAllocateCommandBuffers(dev, &ca, &cb));
    VkPipeline pc_ = pipe_(vka_gsr2_convert, sizeof vka_gsr2_convert), pa = pipe_(vka_gsr2_activate, sizeof vka_gsr2_activate), pu = pipe_(vka_gsr2_upscale, sizeof vka_gsr2_upscale);
    img col = mk(IW, IH), dep = mk(IW, IH), mot = mk(IW, IH), ycc = mk(IW, IH), mda[2] = {mk(IW, IH), mk(IW, IH)}, mdc = mk(IW, IH), luma[2] = {mk(IW, IH), mk(IW, IH)}, h[2] = {mk(OW, OH), mk(OW, OH)}, e = mk(OW, OH), all[] = {col, dep, mot, ycc, mda[0], mda[1], mdc, luma[0], luma[1], h[0], h[1], e};
    double se = 0, got = 0, want = 0; int cnt = 0;
    for (int t = 0; t < FRAMES; t++) {
        float jx = halton(t % 32 + 1, 2) - 0.5f, jy = halton(t % 32 + 1, 3) - 0.5f, off = mode ? speed * t : 0, mv = mode == 1 ? -speed / OW : 0;   // motion: current to previous place, in units of the picture
        for (int y = 0; y < IH; y++) for (int x = 0; x < IW; x++) { float c[3]; scene((x + 0.5f - jx) * OW / IW + off, (y + 0.5f - jy) * OH / IH, c); put(&col, x, y, c[0], c[1], c[2], 1); put(&dep, x, y, 0.0f, 0, 0, 0); put(&mot, x, y, -mv, 0, 0, 0); }
        vkResetCommandPool(dev, cpool, 0); vkResetDescriptorPool(dev, dpool, 0); VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkBeginCommandBuffer(cb, &bi);
        if (!t) for (unsigned i = 0; i < sizeof all / sizeof *all; i++) { VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL, 0, 0, all[i].im, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, 0, 0, 0, 1, &ib); }
        float rst = t == 0; int m = t & 1, cur = t & 1;
        struct { float rs[2], rr[2], mvs[2], kfov, reset; int32_t cbase[2]; float vrej, vlo, vk, al; int32_t dbase[2], mbase[2], pad[14]; } p3 = {{IW, IH}, {1.0f / IW, 1.0f / IH}, {1, 1}, 1, rst, {0, 0}, 0.5f, 0.5f, 1.0f, RANGE};
        struct { float rs[2], os[2], rr[2], orr[2], jit[2], scale[2], minlerp, reset; int32_t tm, tap9; float hmin, motw, lag, boxmotw, hscale, mlo, mrcp, hsmov, afmot, bsmov, hcr, mvnear, range, pad[3]; } p1 = {{IW, IH}, {OW, OH}, {1.0f / IW, 1.0f / IH}, {1.0f / OW, 1.0f / OH}, {jx, jy}, {(float)OW / IW, 4}, 0.3f, rst, 1, 1, 0.1f, 0.05f, lag, 0.30f, 1.25f, 2, 1.0f / 6, 1.25f, 0, 1, 2, 1, RANGE};
        _Static_assert(sizeof p1 == 128 && sizeof p3 == 128, "push constants");
        VkSampler n4[4] = {ns, ns, ns, ns}, l2[4] = {ls, ls, ns, ns};
        pass(pc_, (VkImageView[]){dep.v, col.v, mot.v, dep.v}, n4, ycc.v, mda[m].v, &p3, IW, IH);
        pass(pa, (VkImageView[]){luma[m ^ 1].v, mda[m].v, ycc.v, mda[m ^ 1].v}, n4, mdc.v, luma[m].v, &p3, IW, IH);
        pass(pu, (VkImageView[]){h[cur ^ 1].v, mdc.v, ycc.v, ycc.v}, l2, h[cur].v, e.v, &p1, OW, OH);
        vkEndCommandBuffer(cb); VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb}; OK(vkQueueSubmit(q, 1, &si, 0)); OK(vkQueueWaitIdle(q));
        if (t < FRAMES - 32) continue;
        for (int y = 0; y < OH; y++) for (int x = 0; x < OW; x++) {
            float c[4], tr[3] = {0}; get(&e, x, y, c); float mx = fmaxf(c[0], fmaxf(c[1], c[2]));
            for (int k = 0; k < 9; k++) { float p[3]; scene(x + 0.5f + (k % 3 - 1) * 0.333f + off, y + 0.5f + (k / 3 - 1) * 0.333f, p); for (int i = 0; i < 3; i++) tr[i] += p[i] / 9; }
            for (int i = 0; i < 3; i++) { float d = c[i] / (fmaxf(1 - mx, 1.0f / 1024) * RANGE) - tr[i]; se += d * d; got += d + tr[i]; want += tr[i]; }
            cnt++;
        }
    }
    printf("%.4f\n", lines == 2 ? got / want : sqrt(se / cnt / 3));   // small lights: the share of their light that is left return 0;
}
