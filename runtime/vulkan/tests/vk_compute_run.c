// Optional device run in test_vk_compute_lanes.py. One workgroup, one storage buffer at set 0 binding 0. stdin is the replay's actual module,
// stdout is one word per invocation. Use only the explicitly selected software driver, as in test_gsr2_lag.c.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OK(e) do { VkResult r_ = (e); if (r_) { fprintf(stderr, "%s returned %d\n", #e, r_); return 1; } } while (0)
#define GET(n) PFN_##n n = (PFN_##n)gp(in, #n); if (!n) { fprintf(stderr, "missing %s\n", #n); return 1; }

int main(int argc, char **argv) {
    if (argc != 2 || !getenv("SWIFTSHADER")) return 2;
    uint32_t count = atoi(argv[1]);
    static uint32_t code[1 << 18];
    size_t n = fread(code, 1, sizeof code, stdin);
    if (!count || count > 1024 || n < 20 || (n & 3) || !feof(stdin)) return 2;
    void *lib = dlopen(getenv("SWIFTSHADER"), RTLD_NOW);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    PFN_vkGetInstanceProcAddr gp = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    if (!gp) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    VkInstance in = VK_NULL_HANDLE;
    GET(vkCreateInstance)
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    OK(vkCreateInstance(&ic, NULL, &in));
    GET(vkEnumeratePhysicalDevices) GET(vkGetPhysicalDeviceProperties2) GET(vkGetPhysicalDeviceMemoryProperties)
    GET(vkGetPhysicalDeviceQueueFamilyProperties) GET(vkCreateDevice) GET(vkGetDeviceQueue)
    GET(vkCreateBuffer) GET(vkGetBufferMemoryRequirements) GET(vkAllocateMemory) GET(vkBindBufferMemory) GET(vkMapMemory)
    GET(vkCreateDescriptorSetLayout) GET(vkCreatePipelineLayout) GET(vkCreateDescriptorPool) GET(vkAllocateDescriptorSets) GET(vkUpdateDescriptorSets)
    GET(vkCreateShaderModule) GET(vkCreateComputePipelines) GET(vkCreateCommandPool) GET(vkAllocateCommandBuffers) GET(vkBeginCommandBuffer)
    GET(vkCmdBindPipeline) GET(vkCmdBindDescriptorSets) GET(vkCmdDispatch) GET(vkCmdPipelineBarrier) GET(vkEndCommandBuffer) GET(vkQueueSubmit) GET(vkQueueWaitIdle)
    GET(vkDestroyCommandPool) GET(vkDestroyPipeline) GET(vkDestroyShaderModule) GET(vkDestroyDescriptorPool) GET(vkDestroyPipelineLayout)
    GET(vkDestroyDescriptorSetLayout) GET(vkUnmapMemory) GET(vkDestroyBuffer) GET(vkFreeMemory) GET(vkDestroyDevice) GET(vkDestroyInstance)
    uint32_t devices = 1; VkPhysicalDevice pd;
    OK(vkEnumeratePhysicalDevices(in, &devices, &pd));
    if (!devices) return 1;
    VkPhysicalDeviceSubgroupProperties sg = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sg};
    vkGetPhysicalDeviceProperties2(pd, &props);
    if (sg.subgroupSize != 4 || props.properties.limits.maxComputeWorkGroupInvocations < count) {
        fprintf(stderr, "expected four lanes and room for %u invocations, got %u lanes and room for %u\n",
                count, sg.subgroupSize, props.properties.limits.maxComputeWorkGroupInvocations);
        return sg.subgroupSize == 4 ? 77 : 1;   // 77: this device cannot run a workgroup that large
    }
    uint32_t families = 0, family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &families, NULL);
    VkQueueFamilyProperties *qf = calloc(families, sizeof *qf);
    if (!qf) return 1;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &families, qf);
    while (family < families && !(qf[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) family++;
    free(qf);
    if (family == families) return 1;
    float pr = 1; VkDevice dev; VkQueue q;
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &pr};
    VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi};
    OK(vkCreateDevice(pd, &dc, NULL, &dev));
    vkGetDeviceQueue(dev, family, 0, &q);

    VkBuffer buf; VkDeviceMemory mem; void *out;
    VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4 * count, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    OK(vkCreateBuffer(dev, &bc, NULL, &buf));
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(dev, buf, &req);
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t t = 0, need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (t < mp.memoryTypeCount && (!(req.memoryTypeBits & (1u << t)) || (mp.memoryTypes[t].propertyFlags & need) != need)) t++;
    if (t == mp.memoryTypeCount) return 1;
    VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = t};
    OK(vkAllocateMemory(dev, &ma, NULL, &mem)); OK(vkBindBufferMemory(dev, buf, mem, 0));
    OK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &out)); memset(out, 0xcd, 4 * count);

    VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkDescriptorSet ds; VkDescriptorPool dp;
    VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
    OK(vkCreateDescriptorSetLayout(dev, &dl, NULL, &dsl));
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl};
    OK(vkCreatePipelineLayout(dev, &li, NULL, &pl));
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size};
    OK(vkCreateDescriptorPool(dev, &pi, NULL, &dp));
    VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dsl};
    OK(vkAllocateDescriptorSets(dev, &da, &ds));
    VkDescriptorBufferInfo db = {buf, 0, bc.size};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &db};
    vkUpdateDescriptorSets(dev, 1, &wr, 0, NULL);
    VkShaderModule mod; VkPipeline pipe;
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = code};
    OK(vkCreateShaderModule(dev, &si, NULL, &mod));
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    OK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &pipe));

    VkCommandPool pool; VkCommandBuffer cb;
    VkCommandPoolCreateInfo cp = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family};
    OK(vkCreateCommandPool(dev, &cp, NULL, &pool));
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1};
    OK(vkAllocateCommandBuffers(dev, &ca, &cb));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cb, &bi));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
    vkCmdDispatch(cb, 1, 1, 1);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    OK(vkEndCommandBuffer(cb));
    VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    OK(vkQueueSubmit(q, 1, &sub, VK_NULL_HANDLE)); OK(vkQueueWaitIdle(q));
    int ok = fwrite(out, 4, count, stdout) == count;
    vkDestroyCommandPool(dev, pool, NULL); vkDestroyPipeline(dev, pipe, NULL); vkDestroyShaderModule(dev, mod, NULL);
    vkDestroyDescriptorPool(dev, dp, NULL); vkDestroyPipelineLayout(dev, pl, NULL); vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    vkUnmapMemory(dev, mem); vkDestroyBuffer(dev, buf, NULL); vkFreeMemory(dev, mem, NULL);
    vkDestroyDevice(dev, NULL); vkDestroyInstance(in, NULL);
    return !ok;
}
