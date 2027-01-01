// Descriptor tables shared by the texture pool, shader modules and pipeline layouts (vka.h).
#pragma once

// Set 0 needs room beside the update-after-bind tables in set 1. These are the device's
// limits and the actual sizes of the three arrays created by vka_bindless_init.
enum { VKA_POOL_TEXELS = 256 };   // per texel buffer type in a regular set 0 pool
typedef struct {
    VkPhysicalDeviceVulkan12Properties props;
    uint32_t textures, samplers, images;
    _Atomic int large_texels;   // at least one layout needs more than VKA_POOL_TEXELS
} vka_pool_limits;

// Texture pool reads (vka_tex.c, DM_VK_POOL_FB): the texture IDs shaders read through the pool, reported by the GPU, so their images are made and kept while read
// The 2^20-bit storage buffer has its own set. See docs/reference/rendering.md "Texture pool reads report nothing on Qualcomm's driver".
#define VKA_POOL_FB_SET 2
#define VKA_POOL_FB_BINDING 0
extern uint32_t *vka_list_word;   // (with DM_VK_TBUF_DIRECT, on with Turnip) the lists' starts and lengths by ID, at VKA_LIST_AT of the same binding (vka_spv_poollist.c). NULL: none, and no module reads it
VkDescriptorSetLayout vka_pfb_layout(void);   // the bitmap's set layout (set VKA_POOL_FB_SET of layouts with the pool), VK_NULL_HANDLE when pool reads are not reported
VkDescriptorSet vka_pfb_set(void);            // the bitmap's set, bound with the pool's set (vka_draw.c sets_push)
unsigned vka_tex_pfb_flags(void);              // 0: off; else the VKA_PFB_* flags of vka_spv_pool_fb for every module made (vka_shader.c's vkCreateShaderModule hook)
void vka_tex_null_flush(VkCommandBuffer cb);   // before a draw or dispatch binds the pool (vka_draw.c): slots written with the null view whose storage now has an image (vka_tex.c)
void vka_tex_pfb_draw(void);                   // the draw or dispatch being recorded reads the pool (vka_draw.c): this submission copies the bitmap out
int vka_tex_pfb_capture(VkCommandBuffer cb, uint64_t fence, int tag);
void vka_tex_pfb_commit(VkCommandBuffer cb, uint64_t fence);   // the submission's end (vka_exec.c): the bitmap copied to a host slot and cleared

void vka_bindless_init(void);   // once at device initialization, before shader or layout creation
VkDescriptorSet vka_bindless_set(void);
VkDescriptorSetLayout vka_bindless_layout(void);
VkResult vka_pool_layouts(VkDevice dev, PFN_vkCreateDescriptorSetLayout create, VkDescriptorSetLayout *pool, VkDescriptorSetLayout *bitmap);
