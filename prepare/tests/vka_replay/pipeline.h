#pragma once
#include "fixture.h"

#define CREATE(name) \
    static VkResult make_##name(VkDevice d, const Vk##name##CreateInfo *ci, const VkAllocationCallbacks *a, Vk##name *out) { \
        *out = (Vk##name)1; return VK_SUCCESS; \
    }
CREATE(DescriptorSetLayout)
CREATE(PipelineLayout)
CREATE(ShaderModule)
#undef CREATE
static VkResult compute_pipeline(VkDevice d, VkPipelineCache c, unsigned n, const VkComputePipelineCreateInfo *ci,
                                 const VkAllocationCallbacks *a, VkPipeline *out) {
    assert(n == 1);
    *out = (VkPipeline)1;
    return VK_SUCCESS;
}
static void destroy_module(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {}
static void bind_pipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {}
static void dispatch(VkCommandBuffer cb, unsigned x, unsigned y, unsigned z) {}
static void constants(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags f, unsigned off, unsigned n, const void *p) {}
static void pipeline_init(void) {
    vk.vkCreateDescriptorSetLayout = make_DescriptorSetLayout;
    vk.vkCreatePipelineLayout = make_PipelineLayout;
    vk.vkCreateShaderModule = make_ShaderModule;
    vk.vkCreateComputePipelines = compute_pipeline;
    vk.vkDestroyShaderModule = destroy_module;
    vk.vkCmdBindPipeline = bind_pipeline;
    vk.vkCmdDispatch = dispatch;
    vk.vkCmdPushConstants = constants;
}
