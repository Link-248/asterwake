// Software Vulkan replay for test_vk_large_bindings.py. The only backing memory here is
// one mapped buffer. The replay loads the prepared modules, walks their guest handles,
// creates the layout and updates and binds the descriptor set.
#include "fixture.h"
#include "versions.h"
#include <dlfcn.h>
#include "vka_draw_parts.h"
#include "vka_pso_parts.h"
#include "vka_mixed_binding.h"

#define gettid() 1
#include "vka_pso.c"
VkDescriptorSetLayout vka_bindless_layout(void) { return VK_NULL_HANDLE; }
VkDescriptorSetLayout vka_pfb_layout(void) { return VK_NULL_HANDLE; }
uint32_t vka_tf_bindings(const vka_shader *s) { abort(); }
int vka_pso_prep_skip(uint64_t key) { return 0; }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "vka_draw.c"
// The shaders have neither a null image nor a bindless table.
#define nvn_tex_layout(...) abort()
#define vka_tex_get(...) NULL
#define vka_view(...) VK_NULL_HANDLE
#include "vka_drawbind.c"
#pragma clang diagnostic pop
VkDescriptorSet vka_bindless_set(void) { abort(); }
VkDescriptorSet vka_pfb_set(void) { abort(); }
void vka_tex_null_flush(VkCommandBuffer cb) { abort(); }
void vka_tex_pfb_draw(void) { abort(); }

#define VK_OK(call) do { VkResult r_ = (call); if (r_) { fprintf(stderr, "%s failed (%d)\n", #call, r_); abort(); } } while (0)
static VkInstance instance;
static VkQueue queue;
static VkCommandPool commands;
static VkRenderPass render_pass;
static VkFramebuffer fb;
static VkBuffer buffer;
static VkDeviceMemory memory;
static uint32_t *words;
enum { STRIDE = 256, CAP = DMSH_VK_MAX_DESCRIPTORS };
enum program { BUFFERS, FETCH, STORE };

// Some software drivers allow an allocation past a pool's per-type counts. Exercise
// the permitted out-of-pool result when even an empty pool cannot hold this set.
static PFN_vkCreateDescriptorPool create_pool;
static PFN_vkAllocateDescriptorSets allocate_sets;
static unsigned texel_capacity;
static VkResult create_checked(VkDevice dev, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *out) {
    texel_capacity = 0;
    for (unsigned i = 0; i < ci->poolSizeCount; i++) if (ci->pPoolSizes[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)
        texel_capacity = ci->pPoolSizes[i].descriptorCount;
    if (g_w.n == 258) assert(texel_capacity >= 257);
    else assert(texel_capacity == 256);
    return create_pool(dev, ci, a, out);
}
static VkResult allocate_checked(VkDevice dev, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out) {
    if (g_w.n == 258 && texel_capacity < 257) return VK_ERROR_OUT_OF_POOL_MEMORY;
    return allocate_sets(dev, ai, out);
}

static void init_device(void) {
    void *icd = dlopen(getenv("SWIFTSHADER"), RTLD_NOW | RTLD_LOCAL);
    if (!icd) { fprintf(stderr, "%s\n", dlerror()); abort(); }
    PFN_vkGetInstanceProcAddr gp = (PFN_vkGetInstanceProcAddr)dlsym(icd, "vk_icdGetInstanceProcAddr");
    assert(gp);
    vk.vkGetInstanceProcAddr = gp;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VK_OK(((PFN_vkCreateInstance)gp(NULL, "vkCreateInstance"))(&ci, NULL, &instance));
#define LOAD(f) vk.f = (PFN_##f)gp(instance, #f);
    VKA_INSTANCE_FNS(LOAD)
#undef LOAD
    uint32_t n = 1;
    VK_OK(vk.vkEnumeratePhysicalDevices(instance, &n, &V.pd));
    VkPhysicalDevicePushDescriptorPropertiesKHR push = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &push};
    vk.vkGetPhysicalDeviceProperties2(V.pd, &props);
    V.props = props.properties;
    assert(V.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);
    assert(STRIDE % V.props.limits.minStorageBufferOffsetAlignment == 0 && STRIDE % V.props.limits.minTexelBufferOffsetAlignment == 0);
    V.push_desc = push.maxPushDescriptors != 0; V.max_push = push.maxPushDescriptors;
    const char *ext = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &priority};
    VkPhysicalDeviceFeatures features = {.fragmentStoresAndAtomics = VK_TRUE, .shaderStorageImageWriteWithoutFormat = VK_TRUE,
                                         .shaderImageGatherExtended = VK_TRUE};
    VkDeviceCreateInfo d = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q,
                            .enabledExtensionCount = V.push_desc, .ppEnabledExtensionNames = &ext, .pEnabledFeatures = &features};
    VK_OK(vk.vkCreateDevice(V.pd, &d, NULL, &V.dev));
#define LOAD(f) vk.f = (PFN_##f)vk.vkGetDeviceProcAddr(V.dev, #f);
    VKA_DEVICE_FNS(LOAD)
#undef LOAD
    create_pool = vk.vkCreateDescriptorPool; vk.vkCreateDescriptorPool = create_checked;
    allocate_sets = vk.vkAllocateDescriptorSets; vk.vkAllocateDescriptorSets = allocate_checked;
    vk.vkGetDeviceQueue(V.dev, 0, 0, &queue);
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VK_OK(vk.vkCreateCommandPool(V.dev, &pi, NULL, &commands));
    fprintf(stderr, "%s, maxPushDescriptors %u\n", V.props.deviceName, V.max_push);
}

static void init_resources(void) {
    VkBufferCreateInfo b = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = STRIDE * CAP,
                            .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                     VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT};
    VK_OK(vk.vkCreateBuffer(V.dev, &b, NULL, &buffer));
    VkMemoryRequirements req;
    vk.vkGetBufferMemoryRequirements(V.dev, buffer, &req);
    VkPhysicalDeviceMemoryProperties mem;
    vk.vkGetPhysicalDeviceMemoryProperties(V.pd, &mem);
    unsigned flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t i = 0;
    while (i < mem.memoryTypeCount && (!(req.memoryTypeBits & (1u << i)) || (mem.memoryTypes[i].propertyFlags & flags) != flags)) i++;
    assert(i < mem.memoryTypeCount);
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = i};
    VK_OK(vk.vkAllocateMemory(V.dev, &alloc, NULL, &memory));
    VK_OK(vk.vkBindBufferMemory(V.dev, buffer, memory, 0));
    VK_OK(vk.vkMapMemory(V.dev, memory, 0, VK_WHOLE_SIZE, 0, (void **)&words));
    // The fragment writes its result into the last storage buffer, so it needs no color attachment.
    VkSubpassDescription sub = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS};
    VkRenderPassCreateInfo rp = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .subpassCount = 1, .pSubpasses = &sub};
    VK_OK(vk.vkCreateRenderPass(V.dev, &rp, NULL, &render_pass));
    VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = render_pass, .width = 1, .height = 1, .layers = 1};
    VK_OK(vk.vkCreateFramebuffer(V.dev, &fi, NULL, &fb));
}

static VkPipelineShaderStageCreateInfo load_stage(vka_shlib *lib, vka_shader *s, uint64_t key) {
    s->e = vka_shlib_find(lib, key);
    assert(s->e);
    s->key = key; s->lib = lib; s->b = vka_shlib_binds(lib, s->e);
    static dmsh_vk_bind texels[2][CAP];
    if (vka_texel_bindings(s->b, s->e->bind_count, NULL)) {
        assert(s->e->bind_count <= CAP && (key == 4 || key == 5));
        dmsh_vk_bind *b = texels[key - 4];
        memcpy(b, s->b, s->e->bind_count * sizeof *b);
        vka_texel_bindings(b, s->e->bind_count, b);
        s->b = b;
    }
    const dmsh_vk_module *module = vka_shlib_module(lib, s->e, DMSH_VK_MOD_BASE);
    char why[128];
    size_t n;
    uint32_t *code = vka_shlib_spirv(lib, s->e, module, &n, why, sizeof why);
    assert(code);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = code};
    VkShaderModule m;
    VK_OK(vk.vkCreateShaderModule(V.dev, &ci, NULL, &m));
    free(code);
    return (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                             .stage = stage_bit(s->e->stage), .module = m, .pName = "main"};
}

static VkPipeline graphics_pipeline(VkPipelineLayout layout, const VkPipelineShaderStageCreateInfo stages[2]) {
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport viewport = {0, 0, 1, 1, 0, 1};
    VkRect2D scissor = {{0, 0}, {1, 1}};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                                             .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo pi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = stages,
                                      .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                      .pMultisampleState = &ms, .pColorBlendState = &blend, .layout = layout, .renderPass = render_pass};
    VkPipeline pipeline;
    VK_OK(vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &pi, NULL, &pipeline));
    return pipeline;
}

static int handle_bytes(void *ctx, uint64_t addr, void *out, size_t n) {
    assert(addr >= 8 && addr - 8 + n <= CAP * sizeof(uint64_t));
    memcpy(out, (char *)ctx + addr - 8, n);
    return 1;
}

static uint32_t write_set(const vka_shader *s, int st, unsigned count, enum program prog) {
    uint64_t handles[CAP];
    uint32_t expected = 7;
    for (unsigned i = 0; i < count; i++) {
        // The UBO supplies a texture ID or a buffer address, in reverse order in the mapped buffer.
        handles[i] = prog != BUFFERS && i + 1 < count ? count - i : (count - i) * STRIDE;
        uint32_t value = i + 1 == count ? 0 : (i + 11) * (i + 97);
        words[(count - i - 1) * STRIDE / 4] = value;
        if (i + 1 < count) expected = expected * 33 + value;
    }
    vka_bstate state = {0};
    state.ubo[st][prog == STORE ? 1 : 0] = (vka_range){8, count * 8};
    vka_res r[CAP];
    char why[128];
    int pool = 0;
    int n = vka_walk(&state, st, s->e, s->b, s->lib->h->ssbo_align, V.props.limits.minStorageBufferOffsetAlignment,
                     handle_bytes, handles, r, CAP, &pool, why, sizeof why);
    assert(n == count && !pool);
    g_w.n = n;
    for (int i = 0; i < n; i++) {
        VkWriteDescriptorSet *w = &g_w.w[i];
        vka_descriptor_write(w, r[i].binding, r[i].elem, r[i].desc);
        if (r[i].what == VKA_R_BUF) {
            assert(w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && r[i].addr >= STRIDE);
            g_w.bi[i] = (VkDescriptorBufferInfo){buffer, r[i].addr - STRIDE, 4};
            w->pBufferInfo = &g_w.bi[i];
        } else if (r[i].what == VKA_R_DRV || r[i].what == VKA_R_SUPPORT) {
            assert(prog == STORE && w->descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
            g_w.bi[i] = (VkDescriptorBufferInfo){buffer, (CAP - 1) * STRIDE, STRIDE};
            w->pBufferInfo = &g_w.bi[i];
        } else {
            assert(r[i].tid > 0 && r[i].tid <= count);
            if (prog == STORE) assert(r[i].what == VKA_R_IMG && w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
            else assert(r[i].what == VKA_R_TEX && w->descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && (r[i].dim & DMSH_VK_DIM_UINT));
            VkBufferViewCreateInfo vi = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = buffer,
                                         .format = prog == STORE ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R32_UINT,
                                         .offset = STRIDE * (r[i].tid - 1), .range = 4};
            VK_OK(vk.vkCreateBufferView(V.dev, &vi, NULL, &g_w.bv[i]));
            w->pTexelBufferView = &g_w.bv[i];
        }
    }
    return expected;
}

// Exercise the push cache even on a device where these layouts need allocated sets.
static void check_push(VkPipelineBindPoint bp, VkPipelineLayout layout, int cs) {
    unsigned last = g_w.n - 1;
    assert(g_w.w[last].dstBinding >= DMSH_VK_OVERFLOW_BASE);
    V.replay_hot = 1;
    assert(!push_same(bp, layout));
    assert(push_same(bp, layout) == 1);
    if (g_w.w[last].pBufferInfo) g_w.bi[last].offset += STRIDE;
    else g_w.w[last].pTexelBufferView = &g_w.bv[last - 1];
    assert(push_same(bp, layout) == 2 && g_dwn == 1 && g_dw[0].dstBinding == g_w.w[last].dstBinding);
    if (g_w.w[last].pBufferInfo) g_w.bi[last].offset -= STRIDE;
    else g_w.w[last].pTexelBufferView = &g_w.bv[last];
    g_pd[cs].n = 0;
    V.replay_hot = 0;
}

static void submit(VkPipeline pipeline, const vka_layout *layout, int cs) {
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = commands, .commandBufferCount = 1};
    VK_OK(vk.vkAllocateCommandBuffers(V.dev, &ai, &g_draw_cb));
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK_OK(vk.vkBeginCommandBuffer(g_draw_cb, &begin));
    VkPipelineBindPoint bp = cs ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    check_push(bp, layout->layout, cs);
    vk.vkCmdBindPipeline(g_draw_cb, bp, pipeline);
    assert(sets_push(layout, bp, 0));
    if (cs) vk.vkCmdDispatch(g_draw_cb, 1, 1, 1);
    else {
        VkRenderPassBeginInfo rp = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = render_pass, .framebuffer = fb, .renderArea.extent = {1, 1}};
        vk.vkCmdBeginRenderPass(g_draw_cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
        vk.vkCmdDraw(g_draw_cb, 3, 1, 0, 0);
        vk.vkCmdEndRenderPass(g_draw_cb);
    }
    VkMemoryBarrier host = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(g_draw_cb, cs ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    VK_OK(vk.vkEndCommandBuffer(g_draw_cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &g_draw_cb};
    VK_OK(vk.vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    VK_OK(vk.vkQueueWaitIdle(queue));
}

static vka_shader shaders[8];   // the layout cache remembers shader addresses
static void replay(vka_shlib *lib, int key, unsigned count, int cs, enum program prog) {
    VkPipelineShaderStageCreateInfo stages[2];
    vka_shader *sh[VKA_NSTAGE] = {0};
    if (!cs) stages[0] = load_stage(lib, sh[0] = &shaders[1], 1);
    int st = cs ? 5 : 1;
    stages[1] = load_stage(lib, sh[st] = &shaders[key], key);
    vka_layout layout;
    assert(vka_layout_of(sh, cs, &layout) && layout.ndesc == count);
    assert(layout.push == (V.push_desc && count <= V.max_push));
    VkPipeline pipeline;
    if (cs) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = stages[1], .layout = layout.layout};
        VK_OK(vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &pipeline));
    } else pipeline = graphics_pipeline(layout.layout, stages);
    uint32_t expected = write_set(sh[st], st, count, prog);
    submit(pipeline, &layout, cs);
    fprintf(stderr, "%s, %u bindings, %s, ", cs ? "dispatch" : "draw", count, layout.push ? "push" : "set");
    if (prog == STORE) {
        for (unsigned i = 0; i < count - 2; i++) assert(words[(count - i - 1) * STRIDE / 4] == 0x3f800000u + i);
        fprintf(stderr, "%u translated image stores matched\n", count - 2);
    } else {
        fprintf(stderr, "%u texel buffers, got %08x expected %08x\n", prog == FETCH ? count - 1 : 0, words[0], expected);
        assert(words[0] == expected);
    }
    vk.vkDestroyPipeline(V.dev, pipeline, NULL);
    if (!cs) vk.vkDestroyShaderModule(V.dev, stages[0].module, NULL);
    vk.vkDestroyShaderModule(V.dev, stages[1].module, NULL);
    for (unsigned i = 0; i < g_w.n; i++) if (g_w.w[i].pTexelBufferView) vk.vkDestroyBufferView(V.dev, g_w.bv[i], NULL);
    vk.vkDestroyPipelineLayout(V.dev, layout.layout, NULL);
    vk.vkDestroyDescriptorSetLayout(V.dev, layout.set0, NULL);
}

int main(int argc, char **argv) {
    vka_shlib lib; char err[256];
    assert(argc == 2);
    if (!vka_shlib_open(&lib, argv[1], DM_SHADERS_VERSION, NULL, DM_LIBRARY_VERSION, err, sizeof err)) { fprintf(stderr, "%s\n", err); return 1; }
    init_device();
    init_resources();
    set_number("DM_VK_PUSH_DELTA", 1);
    // An ordinary set with many buffer array elements still gets an ordinary pool.
    g_w.n = 257;
    assert(new_descriptor_pool(0));
    g_w.n = 0;
    replay(&lib, 2, 70, 0, BUFFERS);
    replay(&lib, 3, 100, 1, BUFFERS);
    replay(&lib, 4, 70, 1, FETCH);
    replay(&lib, 5, 258, 1, FETCH);
    if (vka_shlib_find(&lib, 6)) {
        replay(&lib, 6, 70, 0, STORE);
        replay(&lib, 7, 100, 1, STORE);
    }
    vk.vkUnmapMemory(V.dev, memory);
    vk.vkDestroyCommandPool(V.dev, commands, NULL);
    for (int i = 0; i < g_ndp[0]; i++) vk.vkDestroyDescriptorPool(V.dev, g_dp[0][i], NULL);
    vk.vkDestroyBuffer(V.dev, buffer, NULL);
    vk.vkFreeMemory(V.dev, memory, NULL);
    ((PFN_vkDestroyFramebuffer)vk.vkGetDeviceProcAddr(V.dev, "vkDestroyFramebuffer"))(V.dev, fb, NULL);
    ((PFN_vkDestroyRenderPass)vk.vkGetDeviceProcAddr(V.dev, "vkDestroyRenderPass"))(V.dev, render_pass, NULL);
    ((PFN_vkDestroyDevice)vk.vkGetDeviceProcAddr(V.dev, "vkDestroyDevice"))(V.dev, NULL);
    ((PFN_vkDestroyInstance)vk.vkGetInstanceProcAddr(instance, "vkDestroyInstance"))(instance, NULL);
    vka_shlib_close(&lib);
    return 0;
}
