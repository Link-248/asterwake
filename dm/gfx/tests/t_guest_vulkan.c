// A small Vulkan program written as a Switch game is: every call is an import resolved by name, a VK_NN_vi_surface window, a render pass that ends in PRESENT_SRC, a copy inside a render
// pass, and the other habits of the console's driver that vka_guestvk.c takes care of. Runs on any Vulkan 1.3 driver.   t_guest_vulkan   prints one FAIL line per wrong result
#include "vka.h"
#include "../../../android/host/generic/generic_profile.h"
#include "nvn_mtl.h"
#include "t_guest_vulkan_spv.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dm.h"
uint64_t resolve_import(module_t *m, const char *name);
void mtl_present_progress(uint64_t *queued, uint64_t *done);   // vka_present.c
static int g_checks, g_fails;
#define T(ok, ...) do { g_checks++; if (!(ok)) { g_fails++; printf("FAIL " __VA_ARGS__); printf("\n"); } } while (0)
#define CHECK(x) do { VkResult r_ = (VkResult)(x); if (r_) { printf("ERROR line %d: %s = %d\n", __LINE__, #x, r_); fflush(stdout); _exit(120); } } while (0)
#define FNS(X) X(vkCreateInstance) X(vkDestroyInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR) \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkGetInstanceProcAddr) X(vkGetDeviceProcAddr) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) \
    X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkDeviceWaitIdle) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandPool) X(vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateFramebuffer) \
    X(vkDestroyFramebuffer) X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView) X(vkDestroyImageView) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineCache) X(vkDestroyPipelineCache) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) X(vkCreateSampler) X(vkDestroySampler) X(vkDestroySurfaceKHR) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdSetViewport) \
    X(vkCmdSetScissor) X(vkCmdPushConstants) X(vkCmdDraw) X(vkCmdDispatch) X(vkCmdPipelineBarrier) X(vkCmdCopyImage) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkGetPipelineCacheData) X(vkCmdExecuteCommands) X(vkCmdBeginRendering) X(vkCmdEndRendering)
#define X(f) static PFN_##f g_##f;
FNS(X)
#undef X
enum { W = 1280, H = 720, S = 64 };
static VkDevice dev; static VkQueue q; static VkPhysicalDeviceMemoryProperties mp; static VkCommandPool pool; static VkFence fence;
static VkDeviceMemory mem(VkMemoryRequirements r, VkMemoryPropertyFlags want) {
    uint32_t t = 0; while (t < mp.memoryTypeCount && !((r.memoryTypeBits >> t & 1) && (mp.memoryTypes[t].propertyFlags & want) == want)) t++;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = t}; VkDeviceMemory m; CHECK(g_vkAllocateMemory(dev, &ai, NULL, &m)); return m;
}
static VkDeviceMemory g_mem[32]; static int g_nmem;
static VkBuffer buffer(VkDeviceSize n, VkBufferUsageFlags u, void **p) {
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = u}; VkBuffer b; CHECK(g_vkCreateBuffer(dev, &ci, NULL, &b));
    VkMemoryRequirements r; g_vkGetBufferMemoryRequirements(dev, b, &r); VkDeviceMemory m = g_mem[g_nmem++] = mem(r, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(g_vkBindBufferMemory(dev, b, m, 0)); CHECK(g_vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, p)); memset(*p, 0, n); return b;
}
static VkImage image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags u) {
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = 1, .usage = u}; VkImage i; CHECK(g_vkCreateImage(dev, &ci, NULL, &i));
    VkMemoryRequirements r; g_vkGetImageMemoryRequirements(dev, i, &r); CHECK(g_vkBindImageMemory(dev, i, g_mem[g_nmem++] = mem(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), 0)); return i;
}
static VkImageView view(VkImage i, VkFormat f, VkImageAspectFlags a) {
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = i, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = {a, 0, 1, 0, 1}}; VkImageView v; CHECK(g_vkCreateImageView(dev, &ci, NULL, &v)); return v;
}
static void to(VkCommandBuffer cb, VkImage i, VkImageLayout a, VkImageLayout b) {
    VkImageMemoryBarrier m = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = a, .newLayout = b,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = i, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    g_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &m);
}
static VkShaderModule shader(const uint32_t *w, size_t n) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = w}; VkShaderModule m; CHECK(g_vkCreateShaderModule(dev, &ci, NULL, &m)); return m; }
// Super Mario Galaxy's form: each ArrayStride moved from the array type to the struct member that has it. The count moved
static int misplace(uint32_t *w, size_t n) {
    int moved = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == 71 && w[i + 2] == 6) for (size_t s = 5; s < n; s += w[s] >> 16) if ((w[s] & 0xffff) == 30)
        for (uint32_t m = 0; m + 2 < w[s] >> 16; m++) if (w[s + 2 + m] == w[i + 1])
            for (size_t o = 5; o < n; o += w[o] >> 16) if ((w[o] & 0xffff) == 72 && w[o + 1] == w[s + 1] && w[o + 2] == m && w[o + 3] == 35) {   // ArrayStride and that member's Offset change places in size: 4 + 5 words
                uint32_t stride = w[i + 3], off = w[o + 4], st = w[s + 1]; size_t a = i < o ? i : o, b = i < o ? o : i, la = w[a] >> 16, lb = w[b] >> 16; uint32_t rest[64]; size_t nr = b - a - la; if (nr > 64) return -1;
                memcpy(rest, w + a + la, nr * 4); uint32_t x[10] = {5u << 16 | 72, st, m, 35, off, 5u << 16 | 72, st, m, 6, stride}; (void)lb;
                memmove(w + a + 10 + nr + 0, w + a + 9 + nr, (n - (a + 9 + nr)) * 4); memcpy(w + a, x, sizeof x); memcpy(w + a + 10, rest, nr * 4); return moved + 1; }
    return moved;
}
static VkRenderPass pass(VkFormat f, VkImageLayout last, VkAttachmentLoadOp load) {
    VkAttachmentDescription at[2] = {{.format = f, .samples = 1, .loadOp = load, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .finalLayout = last},
        {.format = VK_FORMAT_D32_SFLOAT, .samples = 1, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL}};
    VkAttachmentReference c = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, d = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription s = {.colorAttachmentCount = 1, .pColorAttachments = &c, .pDepthStencilAttachment = &d};
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 2, .pAttachments = at, .subpassCount = 1, .pSubpasses = &s}; VkRenderPass r; CHECK(g_vkCreateRenderPass(dev, &ci, NULL, &r)); return r;
}
static VkFramebuffer frame(VkRenderPass rp, VkImageView c, VkImageView d) {
    VkImageView v[2] = {c, d}; VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 2, .pAttachments = v, .width = W, .height = H, .layers = 1}; VkFramebuffer f; CHECK(g_vkCreateFramebuffer(dev, &ci, NULL, &f)); return f;
}
typedef struct { VkRenderPass rp; VkPipelineLayout l; VkShaderModule vs, fs; int two; VkPipelineCache pc; VkPipeline out; const VkSpecializationInfo *z; } job;
static void *make(void *a) {   // on a thread of its own, as games compile
    job *j = a; VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = j->vs, .pName = "main"}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = j->fs, .pName = "main", .pSpecializationInfo = j->z}};
    VkVertexInputBindingDescription vb = {0, 16, VK_VERTEX_INPUT_RATE_VERTEX}; VkVertexInputAttributeDescription va[2] = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32_SFLOAT, 8}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &vb, .vertexAttributeDescriptionCount = 2, .pVertexAttributeDescriptions = va};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1}; VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = 1};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = 1, .depthWriteEnable = 1, .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
    VkPipelineColorBlendAttachmentState ba = {.blendEnable = j->two, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = j->two ? VK_BLEND_FACTOR_SRC1_COLOR : VK_BLEND_FACTOR_ZERO, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .colorWriteMask = 15};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba}; VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms,
        .pDepthStencilState = &ds, .pColorBlendState = &cb, .pDynamicState = &dn, .layout = j->l, .renderPass = j->rp}; VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM; VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf}; if (!j->rp) ci.pNext = &ri;
    CHECK(g_vkCreateGraphicsPipelines(dev, j->pc, 1, &ci, NULL, &j->out)); return NULL;
}
uint64_t svc_dispatch(int num, uint64_t *regs, uint64_t orig_addr);   // hle_svc.c
static void guest_thread(void *(*fn)(void *), void *arg, size_t stack) {   // a thread with a stack of that size in the game's memory
    static uint8_t *heap; static size_t used; if (!heap) { dm_generic.reserve = 0x140000000; dm_generic.alias = 0x40000000; dm_generic.stack = 0x10000000; dm_generic.pool = 0x80000000; uint64_t r[32] = {0, 32 << 20}; svc_dispatch(1, r, 0); CHECK(r[0]); heap = (uint8_t *)r[1]; }
    pthread_attr_t a; pthread_attr_init(&a); CHECK(pthread_attr_setstack(&a, heap + used, stack)); used += stack + 65536; pthread_t t; CHECK(pthread_create(&t, &a, fn, arg)); pthread_join(t, NULL);
}
static VkPipeline pipeline(job j) { guest_thread(make, &j, 16 << 10); return j.out; }
static int near(uint32_t px, int r, int g, int b, int e) { return abs((int)(px & 255) - r) <= e && abs((int)(px >> 8 & 255) - g) <= e && abs((int)(px >> 16 & 255) - b) <= e; }
uint32_t *vka_gvk_strides(const uint32_t *w, size_t n, size_t *out); uint32_t *vka_gvk_second(const uint32_t *w, size_t n, size_t *out);
int vka_gvk_features_missing(const VkPhysicalDeviceFeatures *want, const VkPhysicalDeviceFeatures *have);

// Pipelines asked for in play (vka_guestlate.h): the call returns at once, what uses them is left out until they are there, and nothing the game frees meanwhile is missed
extern int vka_gvk_late_hold; void nxhost_env_changed(void); enum { HOLD = 400 };
static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static int g_dyn;   // show draws with dynamic rendering
typedef struct { VkImageView iv; VkRenderPass rp; VkFramebuffer fb; VkPipelineLayout pl; VkDescriptorSet ds; VkBuffer vb, rb; VkImage im; const uint32_t *px, *words; VkCommandBuffer cb; VkSwapchainKHR chain; } stage;
static int g_early;   // show binds its pipeline before the pass begins
static uint32_t show(const stage *s, VkPipeline p, VkPipeline c, int times) {   // records and submits a pass with p (and a dispatch with c): the pixel in the quad
    VkCommandBufferBeginInfo bb = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CHECK(g_vkResetCommandPool(dev, pool, 0)); CHECK(g_vkBeginCommandBuffer(s->cb, &bb)); VkClearValue cv[2] = {{.color = {{1, 0, 0, 1}}}, {.depthStencil = {1, 0}}};
    if (c) { g_vkCmdBindPipeline(s->cb, VK_PIPELINE_BIND_POINT_COMPUTE, c); g_vkCmdBindDescriptorSets(s->cb, VK_PIPELINE_BIND_POINT_COMPUTE, s->pl, 0, 1, &s->ds, 0, NULL); g_vkCmdDispatch(s->cb, 4, 1, 1); }
    VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = s->rp, .framebuffer = s->fb, .renderArea = {{0, 0}, {W, H}}, .clearValueCount = 2, .pClearValues = cv}; if (g_early) g_vkCmdBindPipeline(s->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = s->iv, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .clearValue = cv[0]};
    VkRenderingInfo dr = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = rbi.renderArea, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    if (g_dyn) { to(s->cb, s->im, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL); g_vkCmdBeginRendering(s->cb, &dr); } else g_vkCmdBeginRenderPass(s->cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp = {0, 0, W, H, 0, 1}; VkRect2D sr = {{0, 0}, {W, H}}; VkDeviceSize zero = 0; g_vkCmdSetViewport(s->cb, 0, 1, &vp); g_vkCmdSetScissor(s->cb, 0, 1, &sr); g_vkCmdBindVertexBuffers(s->cb, 0, 1, &s->vb, &zero);
    if (!g_early) g_vkCmdBindPipeline(s->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); g_vkCmdBindDescriptorSets(s->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->pl, 0, 1, &s->ds, 0, NULL); if (g_dyn) { g_vkCmdDraw(s->cb, 4, 1, 0, 0); g_vkCmdEndRendering(s->cb); to(s->cb, s->im, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); } else { g_vkCmdDraw(s->cb, 4, 1, 0, 0); g_vkCmdEndRenderPass(s->cb); }
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};   // (Mali reads the picture before, and the host its old memory, without the two)
    g_vkCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    VkBufferImageCopy ic = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}}; g_vkCmdCopyImageToBuffer(s->cb, s->im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->rb, 1, &ic);
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT; g_vkCmdPipelineBarrier(s->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL); CHECK(g_vkEndCommandBuffer(s->cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s->cb}; for (int i = 0; i < times; i++) { CHECK(g_vkQueueSubmit(q, 1, &si, fence)); CHECK(g_vkWaitForFences(dev, 1, &fence, 1, UINT64_MAX)); CHECK(g_vkResetFences(dev, 1, &fence)); }
    return s->px[H / 4 * W + W / 4];
}
static void frame_shown(const stage *s, VkFramebuffer other, VkPipeline p) {   // a frame that draws another picture
    stage o = *s; o.fb = other; show(&o, p, NULL, 1);
    uint32_t k; CHECK(g_vkAcquireNextImageKHR(dev, s->chain, UINT64_MAX, VK_NULL_HANDLE, fence, &k)); CHECK(g_vkWaitForFences(dev, 1, &fence, 1, UINT64_MAX)); CHECK(g_vkResetFences(dev, 1, &fence));
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1, .pSwapchains = &s->chain, .pImageIndices = &k}; CHECK(g_vkQueuePresentKHR(q, &pi));
}
static VkShaderModule fresh(const uint32_t *w, size_t bytes, uint32_t v) {   // the shader with v as its specialization constant's default: MoltenVK's cache goes by the SPIR-V alone
    uint32_t *c = malloc(bytes); int hit = 0; memcpy(c, w, bytes); for (size_t i = 5; i < bytes / 4 && c[i] >> 16; i += c[i] >> 16) if ((c[i] & 0xffff) == 50) { c[i + 3] = v; hit = 1; }
    T(hit, "the test shader has no specialization constant"); VkShaderModule m = shader(c, bytes); free(c); return m;
}
static void in_play(stage s, VkFramebuffer other, VkPipelineLayoutCreateInfo pli, VkShaderModule vs, VkPipeline comp) {
    uint32_t run = (uint32_t)time(NULL) << 6 | 1; VkSpecializationMapEntry e = {0, 0, 4}; VkSpecializationInfo z = {1, &e, 4, &run}; vka_gvk_late_hold = HOLD; double t0;
#define NEW(to_) do { VkPipelineLayout l; CHECK(g_vkCreatePipelineLayout(dev, &pli, NULL, &l)); VkShaderModule m = fresh(spv_late, sizeof spv_late, run); job j = {.rp = s.rp, .l = l, .vs = vs, .fs = m, .z = &z}; run += 2; make(&j); to_ = j.out; g_vkDestroyShaderModule(dev, m, NULL); g_vkDestroyPipelineLayout(dev, l, NULL); } while (0)
    VkPipeline a, b, c, d, f, once, tab, tab2; uint32_t v, want; VkShaderModule cm;
    VkComputePipelineCreateInfo cci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .pName = "main", .pSpecializationInfo = &z}, .layout = s.pl};
#define TABLE(to_) do { want = run += 2; cci.stage.module = cm = fresh(spv_later, sizeof spv_later, want); CHECK(g_vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cci, NULL, &to_)); g_vkDestroyShaderModule(dev, cm, NULL); } while (0)
    VkShaderModule m = fresh(spv_late, sizeof spv_late, run); f = pipeline((job){.rp = s.rp, .l = s.pl, .vs = vs, .fs = m, .z = &z}); g_vkDestroyShaderModule(dev, m, NULL); run += 2; v = show(&s, f, NULL, 1); T(near(v, 0, 0, 255, 1), "a pipeline made on a loading thread draws %08x", v);
    // Done once: the picture and the buffer were not written in the two frames before. They wait at most 150 ms, all of a frame together. With DM_VK_GUEST_LATE=2 the picture waits however long it takes
    for (int i = 0; i < 3; i++) frame_shown(&s, other, f);
    t0 = ms(); NEW(once); double took = ms() - t0; printf("LATE a new pipeline came back in %.2f ms\n", took); T(took < HOLD / 2, "a pipeline asked for in play held the game for %.0f ms", took);
    t0 = ms(); v = show(&s, once, NULL, 1); took = ms() - t0; T(near(v, 255, 0, 0, 1), "a picture drawn once gives %08x before its pipeline was there, not the clear", v); T(took > 140 && took < HOLD / 2, "it held the game for %.0f ms, not 150", took);
    NEW(b); TABLE(tab); t0 = ms(); show(&s, b, tab, 1); took = ms() - t0; T(took < 100, "a second wait in the same frame took %.0f ms more", took); g_vkDestroyPipeline(dev, b, NULL); g_vkDestroyPipeline(dev, tab, NULL); usleep(HOLD * 4000);
#define UNLIMITED(on) do { if (on) setenv("DM_VK_GUEST_LATE", "2", 1); else if (was) setenv("DM_VK_GUEST_LATE", was, 1); else unsetenv("DM_VK_GUEST_LATE"); nxhost_env_changed(); } while (0)
    const char *was = getenv("DM_VK_GUEST_LATE"); if (was) was = strdup(was); UNLIMITED(!was);
    for (int i = 0; i < 3; i++) frame_shown(&s, other, f);
    NEW(b); t0 = ms(); v = show(&s, b, NULL, 1); took = ms() - t0; T(near(v, 0, 0, 255, 1), "a picture drawn once is left without its draw (%08x)", v); T(took > HOLD / 2, "it waited %.0f ms only", took); g_vkDestroyPipeline(dev, b, NULL); UNLIMITED(0);
    for (int i = 0; i < 3; i++) frame_shown(&s, other, f);
    TABLE(tab); t0 = ms(); show(&s, once, tab, 1); took = ms() - t0; T(s.words[5] == 22, "a table wrote %u before its pipeline was there", s.words[5]); T(took > 140 && took < HOLD, "a table's pipeline held the game for %.0f ms, not 150", took);
    t0 = ms(); show(&s, once, tab, 1); took = ms() - t0; T(took < 140, "the game waits again for a pipeline given up (%.0f ms)", took); usleep(HOLD * 2000);
    vka_gvk_late_hold = 5; int tries = 0;   // (a busy computer can take longer than the 150 ms: three tries)
    do { for (int i = 0; i < 3; i++) frame_shown(&s, other, f); TABLE(tab2); show(&s, once, tab2, 1); } while (s.words[5] != want && ++tries < 3);
    T(s.words[5] == want, "a table computed once is left undone (%u, not %u)", s.words[5], want); show(&s, once, comp, 1); vka_gvk_late_hold = HOLD;
    // Done all the time: left out until it is there
    frame_shown(&s, other, f); show(&s, once, comp, 1); frame_shown(&s, other, f); NEW(a); t0 = ms(); v = show(&s, a, NULL, 1); took = ms() - t0; T(near(v, 255, 0, 0, 1), "a draw whose pipeline is being made gives %08x, not the clear", v); T(took < HOLD / 2, "it held the game for %.0f ms", took);
    TABLE(c); show(&s, a, c, 1); T(s.words[5] == 22, "a dispatch whose pipeline is being made wrote %u", s.words[5]);
    t0 = ms(); while (ms() - t0 < 8000 && (near(show(&s, a, c, 1), 255, 0, 0, 1) || s.words[5] != want)) { frame_shown(&s, other, f); usleep(20000); }
    v = show(&s, a, comp, 1); T(near(v, 0, 0, 255, 1), "a pipeline made in the background draws %08x, not blue", v); T(s.words[5] == 22, "the older compute pipeline wrote %u", s.words[5]); show(&s, a, c, 1); T(s.words[5] == want, "a compute pipeline made in the background wrote %u, not %u", s.words[5], want);
    g_early = 1; NEW(d); v = show(&s, d, NULL, 1); T(near(v, 255, 0, 0, 1), "a repeated draw bound before its pass gives %08x, not the clear", v); for (int i = 0; i < 3; i++) { g_early = 0; frame_shown(&s, other, f); }
    UNLIMITED(!was); g_early = 1; NEW(b); v = show(&s, b, NULL, 1); T(near(v, 0, 0, 255, 1), "a picture drawn once, bound before its pass, is left without its draw (%08x)", v); g_early = 0; g_vkDestroyPipeline(dev, b, NULL); g_vkDestroyPipeline(dev, d, NULL);
    if (V.props.apiVersion >= VK_API_VERSION_1_3) {   // the same without render passes
        VkRenderPass rp = s.rp; for (int i = 0; i < 3; i++) frame_shown(&s, other, f); s.rp = VK_NULL_HANDLE; g_dyn = 1;
        NEW(b); v = show(&s, b, NULL, 1); T(near(v, 0, 0, 255, 1), "a picture drawn once with dynamic rendering is left without its draw (%08x)", v);
        g_dyn = 0; s.rp = rp; frame_shown(&s, other, f); g_dyn = 1; s.rp = VK_NULL_HANDLE;
        NEW(d); v = show(&s, d, NULL, 1); T(near(v, 255, 0, 0, 1), "a repeated draw with dynamic rendering gives %08x, not the clear", v); g_vkDestroyPipeline(dev, b, NULL); g_vkDestroyPipeline(dev, d, NULL); s.rp = rp; g_dyn = 0;
    } else printf("LIMIT this driver has no Vulkan 1.3: dynamic rendering is not checked\n");
    UNLIMITED(0); NEW(d); g_vkDestroyPipeline(dev, d, NULL);   // freed while it is being made
    v = show(&s, a, NULL, 2); T(near(v, 0, 0, 255, 1), "a recording submitted twice gives %08x", v); NEW(b); v = show(&s, b, NULL, 2); T(near(v, 0, 0, 255, 1), "in a game that submits recordings again a draw was left out (%08x)", v);
    g_vkDestroyPipeline(dev, once, NULL); g_vkDestroyPipeline(dev, tab, NULL); g_vkDestroyPipeline(dev, tab2, NULL); g_vkDestroyPipeline(dev, a, NULL); g_vkDestroyPipeline(dev, b, NULL); g_vkDestroyPipeline(dev, c, NULL); g_vkDestroyPipeline(dev, f, NULL);
}

static void *game(void *arg) {
    (void)arg;
#define X(f) g_##f = (PFN_##f)resolve_import(NULL, #f);
    FNS(X)
#undef X
    T(!V.dev, "resolving imports made the device before the game asked for Vulkan");
    // Instance, window, device
    const char *ie[] = {"VK_KHR_surface", "VK_NN_vi_surface", "VK_KHR_get_physical_device_properties2"}, *bad = "VK_EXT_not_there", *de[] = {"VK_KHR_swapchain", "VK_KHR_descriptor_update_template", "VK_KHR_maintenance1", "VK_KHR_dedicated_allocation"};
    uint32_t n = 0; CHECK(g_vkEnumerateInstanceExtensionProperties(NULL, &n, NULL)); T(n >= 3, "%u instance extensions", n);
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .enabledExtensionCount = 1, .ppEnabledExtensionNames = &bad}; VkInstance inst;
    T(g_vkCreateInstance(&ici, NULL, &inst) == VK_ERROR_EXTENSION_NOT_PRESENT, "an unknown instance extension is accepted");
    ici.enabledExtensionCount = 3; ici.ppEnabledExtensionNames = ie; CHECK(g_vkCreateInstance(&ici, NULL, &inst));
    T(!vka_origin_ll(), "the present turns a Vulkan game's picture upside down");
    VkPhysicalDevice pd; n = 1; CHECK(g_vkEnumeratePhysicalDevices(inst, &n, &pd));
    VkPhysicalDeviceProperties pp; g_vkGetPhysicalDeviceProperties(pd, &pp); T(pp.vendorID == 0x10de && pp.apiVersion == VK_API_VERSION_1_1, "vendor %#x api %#x", pp.vendorID, pp.apiVersion);
    printf("DEVICE %s (reported as %s)\n", V.props.deviceName, pp.deviceName);
    g_vkGetPhysicalDeviceMemoryProperties(pd, &mp); for (uint32_t i = 0; i < mp.memoryHeapCount; i++) T(mp.memoryHeaps[i].size <= (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE) / 4, "the game is offered more than a quarter of the RAM"); VkPhysicalDeviceFeatures ft; g_vkGetPhysicalDeviceFeatures(pd, &ft);
    VkQueueFamilyProperties qf[4]; n = 4; g_vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, qf); T(n == 1 && qf[0].queueCount >= 3 && (qf[0].queueFlags & 7) == 7, "%u queue families", n);
    struct { VkStructureType t; const void *p; VkFlags f; void *w; } si = {(VkStructureType)1000062000, NULL, 0, &n}; VkSurfaceKHR surf;
    VkResult (*mk)(VkInstance, const void *, const void *, VkSurfaceKHR *) = (void *)g_vkGetInstanceProcAddr(inst, "vkCreateViSurfaceNN"); T(mk != NULL, "vkCreateViSurfaceNN"); CHECK(mk(inst, &si, NULL, &surf));
    T(!g_vkGetInstanceProcAddr(inst, "vkNoSuchFunction"), "an unknown function has an address"); T(g_vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceFeatures2KHR") != NULL, "a KHR name of a core function has no address");
    VkBool32 ok = 0; g_vkGetPhysicalDeviceSurfaceSupportKHR(pd, 0, surf, &ok); T(ok, "the surface is not supported");
    VkSurfaceCapabilitiesKHR sc; CHECK(g_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surf, &sc)); T(sc.currentExtent.width == 1280 || sc.currentExtent.width == 1920, "surface width %u", sc.currentExtent.width);
    VkPresentModeKHR pm[4] = {0}; n = 0; T(!g_vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surf, &n, NULL) && n == 2, "%u present modes", n);
    n = 1; T(g_vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surf, &n, pm) == VK_INCOMPLETE && n == 1 && pm[0] == VK_PRESENT_MODE_FIFO_KHR && !pm[1], "a short present mode array is not filled as VK_INCOMPLETE with FIFO first");
    n = 4; T(!g_vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surf, &n, pm) && n == 2 && pm[0] == VK_PRESENT_MODE_FIFO_KHR && pm[1] == VK_PRESENT_MODE_MAILBOX_KHR, "the present modes are not FIFO and MAILBOX");
    float pr[3] = {1, 1, 1}; VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 3, .pQueuePriorities = pr};
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .enabledExtensionCount = 4, .ppEnabledExtensionNames = de, .pEnabledFeatures = &(VkPhysicalDeviceFeatures){.samplerAnisotropy = 1}}; CHECK(g_vkCreateDevice(pd, &di, NULL, &dev));
    VkQueue q2; g_vkGetDeviceQueue(dev, 0, 0, &q); g_vkGetDeviceQueue(dev, 0, 2, &q2); T(q == q2 && q == V.q, "the queues are not the host's one queue");
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surf, .minImageCount = 3, .imageFormat = VK_FORMAT_R8G8B8A8_SRGB, .imageExtent = {W, H}, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, .preTransform = VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = VK_PRESENT_MODE_FIFO_KHR};
    VkSwapchainKHR chain; CHECK(g_vkCreateSwapchainKHR(dev, &ci, NULL, &chain)); VkImage im[4]; n = 4; CHECK(g_vkGetSwapchainImagesKHR(dev, chain, &n, im)); T(n == 3, "%u swapchain images", n);
    // Resources
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT}; CHECK(g_vkCreateCommandPool(dev, &pi, NULL, &pool));
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; CHECK(g_vkCreateFence(dev, &fi, NULL, &fence)); VkSemaphoreCreateInfo se = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VkSemaphore acq, done; CHECK(g_vkCreateSemaphore(dev, &se, NULL, &acq)); CHECK(g_vkCreateSemaphore(dev, &se, NULL, &done));
    VkImageView iv[3]; VkImage depth = image(W, H, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT), tex = image(S, S, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT), snap = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VkImageView dv = view(depth, VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT), tv = view(tex, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT); VkRenderPass rp = pass(VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ATTACHMENT_LOAD_OP_CLEAR);
    VkFramebuffer fb[3]; for (int i = 0; i < 3; i++) { iv[i] = view(im[i], VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_ASPECT_COLOR_BIT); fb[i] = frame(rp, iv[i], dv); }
    float *vb; VkBuffer vbuf = buffer(256, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, (void **)&vb); float quad[16] = {-1, -1, 0, 0, 0, -1, 1, 0, -1, 0, 0, 1, 0, 0, 1, 1}; memcpy(vb, quad, sizeof quad);   // the top-left quarter
    float *ub; VkBuffer ubuf = buffer(256, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, (void **)&ub); float u[12] = {1, 1, 1, 1, 0, 1, 0, 1, 0, 0, 0, 0}; memcpy(ub, u, sizeof u);
    uint32_t *up; VkBuffer ubufs = buffer(S * S * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, (void **)&up); for (int i = 0; i < S * S; i++) up[i] = 0xffffffff;
    uint32_t *sb; VkBuffer sbuf = buffer(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, (void **)&sb); uint32_t *a, *b; VkBuffer ra = buffer(W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, (void **)&a), rb = buffer(W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, (void **)&b);
    VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_ALL}, {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL}};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb}; VkDescriptorSetLayout dl; CHECK(g_vkCreateDescriptorSetLayout(dev, &li, NULL, &dl));
    VkPushConstantRange pcr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4}; VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr}; VkPipelineLayout pl; CHECK(g_vkCreatePipelineLayout(dev, &pli, NULL, &pl));
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}}; VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 3, .pPoolSizes = ps};
    VkDescriptorPool dp; CHECK(g_vkCreateDescriptorPool(dev, &dpi, NULL, &dp)); VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dl}; VkDescriptorSet ds; CHECK(g_vkAllocateDescriptorSets(dev, &dai, &ds));
    VkSamplerCreateInfo sai = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; VkSampler samp; CHECK(g_vkCreateSampler(dev, &sai, NULL, &samp));
    VkDescriptorBufferInfo bi0 = {ubuf, 0, 48}, bi2 = {sbuf, 0, 256}; VkDescriptorImageInfo ii = {samp, tv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi0},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi2}};
    g_vkUpdateDescriptorSets(dev, 3, wr, 0, NULL);
    // Shaders and pipelines, with the console driver's habits
    static uint32_t moved[4096]; size_t mn = sizeof spv_tex / 4, on = 0; memcpy(moved, spv_tex, sizeof spv_tex); int mc = misplace(moved, mn); mn += mc == 1; T(mc == 1, "the test moved %d array strides", mc);
    uint32_t *fixed = vka_gvk_strides(moved, mn, &on); T(fixed && on == mn - 1, "a misplaced ArrayStride is not put on the array type"); if (fixed) { FILE *f = fopen("stride.spv", "wb"); fwrite(fixed, 4, on, f); fclose(f); } free(fixed);
    VkPhysicalDeviceFeatures want = {.tessellationShader = 1, .geometryShader = 1, .samplerAnisotropy = 1}, have = {.geometryShader = 1, .samplerAnisotropy = 1};
    T(vka_gvk_features_missing(&want, &have) == 1 && !vka_gvk_features_missing(&have, &want), "a feature the driver lacks is not told");
    T(!vka_gvk_strides(spv_tex, sizeof spv_tex / 4, &on), "a right module is changed"); T(!vka_gvk_second(spv_tex, sizeof spv_tex / 4, &on), "a shader with one output gets a second source");
    uint32_t *sec = vka_gvk_second(spv_two, sizeof spv_two / 4, &on); T(sec != NULL, "the second source is not found"); if (sec) { FILE *f = fopen("second.spv", "wb"); fwrite(sec, 4, on, f); fclose(f); T(!vka_gvk_second(sec, on, &on), "a shader with an Index is changed"); } free(sec);
    static uint8_t junk[64] = {32, 0, 0, 0, 1, 0, 0, 0, 0xde, 0x10}; VkPipelineCacheCreateInfo pci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = sizeof junk, .pInitialData = junk}; VkPipelineCache pc; CHECK(g_vkCreatePipelineCache(dev, &pci, NULL, &pc));
    VkShaderModule vs = shader(spv_tri, sizeof spv_tri), fs = shader(moved, mn * 4), f2 = shader(spv_two, sizeof spv_two), cs = shader(spv_fill, sizeof spv_fill);
    VkPipeline draw = pipeline((job){rp, pl, vs, fs, 0, pc}), dual = ft.dualSrcBlend ? pipeline((job){rp, pl, vs, f2, 1, pc}) : VK_NULL_HANDLE, comp;
    VkComputePipelineCreateInfo cci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"}, .layout = pl}; CHECK(g_vkCreateComputePipelines(dev, pc, 1, &cci, NULL, &comp));
    if (!dual) printf("LIMIT this driver has no two-source blending\n");
    // Frames: a clear, a textured quarter, a copy of the target inside the pass, and a second quarter after it whose depth test needs the depth of before the copy
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1}; VkCommandBuffer cb; CHECK(g_vkAllocateCommandBuffers(dev, &cai, &cb));
    uint64_t q0, d0; mtl_present_progress(&q0, &d0);
    for (int fr = 0; fr < 8; fr++) {
        uint32_t k = 99; CHECK(g_vkAcquireNextImageKHR(dev, chain, UINT64_MAX, acq, VK_NULL_HANDLE, &k)); T(k == (uint32_t)fr % 3, "frame %d got image %u", fr, k); CHECK(g_vkResetCommandPool(dev, pool, 0));
        VkCommandBufferBeginInfo bb = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; CHECK(g_vkBeginCommandBuffer(cb, &bb));
        if (!fr) { to(cb, tex, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {S, S, 1}}; g_vkCmdCopyBufferToImage(cb, ubufs, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
            to(cb, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); g_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, comp); g_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL); g_vkCmdDispatch(cb, 4, 1, 1); }
        to(cb, snap, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearValue cv[2] = {{.color = {{1, 0, 0, 1}}}, {.depthStencil = {1, 0}}}; VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb[k], .renderArea = {{0, 0}, {W, H}}, .clearValueCount = 2, .pClearValues = cv}; g_vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp = {0, 0, W, H, 0, 1}; VkRect2D sr = {{0, 0}, {W, H}}; g_vkCmdSetViewport(cb, 0, 1, &vp); g_vkCmdSetScissor(cb, 0, 1, &sr); VkDeviceSize zero = 0; int one = 1; g_vkCmdBindVertexBuffers(cb, 0, 1, &vbuf, &zero);
        g_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, draw); g_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 0, NULL); g_vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &one); g_vkCmdDraw(cb, 4, 1, 0, 0);
        VkImageCopy ic = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {W, H, 1}}; g_vkCmdCopyImage(cb, im[k], VK_IMAGE_LAYOUT_GENERAL, snap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
        if (dual) g_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, dual); int z = 0; g_vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &z);
        g_vkCmdDraw(cb, 4, 1, 0, 0); g_vkCmdEndRenderPass(cb);
        to(cb, snap, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); to(cb, im[k], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}}; g_vkCmdCopyImageToBuffer(cb, snap, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ra, 1, &c); g_vkCmdCopyImageToBuffer(cb, im[k], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &c);
        to(cb, im[k], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR); CHECK(g_vkEndCommandBuffer(cb));
        VkPipelineStageFlags st = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &acq, .pWaitDstStageMask = &st, .commandBufferCount = 1, .pCommandBuffers = &cb, .signalSemaphoreCount = 1, .pSignalSemaphores = &done}; CHECK(g_vkQueueSubmit(q, 1, &s, fence));
        VkPresentInfoKHR pr2 = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &done, .swapchainCount = 1, .pSwapchains = &chain, .pImageIndices = &k}; CHECK(g_vkQueuePresentKHR(q, &pr2));
        CHECK(g_vkWaitForFences(dev, 1, &fence, 1, UINT64_MAX)); CHECK(g_vkResetFences(dev, 1, &fence));
        uint32_t in = a[H / 4 * W + W / 4], out = a[H * 3 / 4 * W + W * 3 / 4]; T(near(in, 0, 255, 0, 2), "frame %d: the copy inside the pass has %08x in the quad, not green", fr, in); T(near(out, 255, 0, 0, 2), "frame %d: the copy inside the pass has %08x outside, not red", fr, out);
        in = b[H / 4 * W + W / 4]; out = b[H * 3 / 4 * W + W * 3 / 4]; T(near(out, 255, 0, 0, 2), "frame %d: the window has %08x outside, not red", fr, out);
        if (dual) T(near(in, 0, 137, 255, 3), "frame %d: the two-source blend after the copy gives %08x", fr, in); else T(near(in, 255, 255, 255, 2), "frame %d: the draw after the copy gives %08x, not white", fr, in);
    }
    for (int i = 0; i < 16; i++) T(sb[i] == (uint32_t)i * 3 + 7, "compute word %d = %u", i, sb[i]);
    g_vkDeviceWaitIdle(dev); mtl_present_flush(); uint64_t q1, d1; mtl_present_progress(&q1, &d1); T(q1 - q0 == 8 && d1 == q1, "%llu presents queued, %llu done", (unsigned long long)(q1 - q0), (unsigned long long)(d1 - d0));
    VkImage lt = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT); VkImageView lv = view(lt, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT); VkImage lt2 = image(W, H, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT); VkImageView lv2 = view(lt2, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT); VkRenderPass lp = pass(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ATTACHMENT_LOAD_OP_CLEAR); VkFramebuffer lf = frame(lp, lv, dv); VkFramebuffer lf2 = frame(lp, lv2, dv);
    in_play((stage){lv, lp, lf, pl, ds, vbuf, rb, lt, b, sb, cb, chain}, lf2, pli, vs, comp); g_vkDestroyFramebuffer(dev, lf, NULL); g_vkDestroyFramebuffer(dev, lf2, NULL); g_vkDestroyImageView(dev, lv2, NULL); g_vkDestroyImage(dev, lt2, NULL); g_vkDestroyImageView(dev, lv, NULL); g_vkDestroyRenderPass(dev, lp, NULL); g_vkDestroyImage(dev, lt, NULL);
    // Everything goes
    g_vkDestroyPipeline(dev, draw, NULL); g_vkDestroyPipeline(dev, comp, NULL); if (dual) g_vkDestroyPipeline(dev, dual, NULL); g_vkDestroyPipelineCache(dev, pc, NULL); g_vkDestroyShaderModule(dev, vs, NULL); g_vkDestroyShaderModule(dev, fs, NULL); g_vkDestroyShaderModule(dev, f2, NULL); g_vkDestroyShaderModule(dev, cs, NULL);
    for (int i = 0; i < 3; i++) { g_vkDestroyFramebuffer(dev, fb[i], NULL); g_vkDestroyImageView(dev, iv[i], NULL); } g_vkDestroyRenderPass(dev, rp, NULL); g_vkDestroyImageView(dev, dv, NULL); g_vkDestroyImageView(dev, tv, NULL);
    g_vkDestroyImage(dev, depth, NULL); g_vkDestroyImage(dev, tex, NULL); g_vkDestroyImage(dev, snap, NULL); VkBuffer bs[] = {vbuf, ubuf, ubufs, sbuf, ra, rb}; for (int i = 0; i < 6; i++) g_vkDestroyBuffer(dev, bs[i], NULL); for (int i = 0; i < g_nmem; i++) g_vkFreeMemory(dev, g_mem[i], NULL);
    g_vkDestroySampler(dev, samp, NULL); g_vkDestroyDescriptorPool(dev, dp, NULL); g_vkDestroyDescriptorSetLayout(dev, dl, NULL); g_vkDestroyPipelineLayout(dev, pl, NULL); g_vkDestroySemaphore(dev, acq, NULL); g_vkDestroySemaphore(dev, done, NULL); g_vkDestroyFence(dev, fence, NULL); g_vkDestroyCommandPool(dev, pool, NULL);
    g_vkDestroySwapchainKHR(dev, chain, NULL); g_vkDestroySurfaceKHR(inst, surf, NULL); g_vkDestroyDevice(dev, NULL); g_vkDestroyInstance(inst, NULL);
    T(!vka_hung(), "the GPU hung"); printf("%s: %d checks, %d wrong\n", g_fails ? "FAILED" : "passed", g_checks, g_fails); fflush(stdout); _exit(g_fails ? 1 : 0);
}
int main(void) { const char *v = getenv("DM_VK_VALIDATE"); guest_thread(game, NULL, v && *v ? 1 << 20 : 64 << 10); return 1; }
