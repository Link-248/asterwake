// The same format can support a buffer view and no image at all.
#include "fixture.h"

static int reds, created, stores, queries;
#undef VRED
#define VRED(...) ((void)++reds)
#undef VLOGQ
#define VLOGQ(...) ((void)0)
#include "vulkan/vka_texfmt.c"
#include "vulkan/vka_tbuf.c"

_Atomic uint32_t vka_seg_gen;
uint64_t vka_frame(void) { return 1; }
uint64_t vka_fence_use(void) { return 1; }
void vka_after(uint64_t f, void (*fn)(void *), void *data) { abort(); }
void vka_tex_gw_opaque(uint64_t dst, uint64_t size) { assert(dst == 0x10000 && size == 192); stores++; }
void vka_mem_describe(uint64_t a, char *out, size_t n) { abort(); }
int vka_tex_id_components(int id, VkFormat vk, VkComponentMapping *m) { *m = (VkComponentMapping){0}; return 1; }
int vka_tex_id_buffer(int id, uint64_t *a, uint32_t *n, int *fmt) {
    *a = 0x10000; *n = 16; *fmt = id;
    return 1;
}
uint64_t vka_buffer_run(uint64_t a, uint64_t len, VkBuffer *buf, VkDeviceSize *off, uint64_t *p) {
    assert(a == 0x10000);
    *buf = (VkBuffer)1; *off = 0; *p = a;
    return len;
}
static void properties(VkPhysicalDevice d, VkFormat fmt, VkFormatProperties *fp) {
    queries++;
    *fp = (VkFormatProperties){0};
    if (fmt == VK_FORMAT_R32G32B32_SFLOAT)
        fp->bufferFeatures = VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT | VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
    if (fmt == VK_FORMAT_R32_UINT)
        fp->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if (fmt == VK_FORMAT_R32G32B32_SINT)
        fp->bufferFeatures = VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
}
static VkResult make_view(VkDevice d, const VkBufferViewCreateInfo *ci, const VkAllocationCallbacks *ac, VkBufferView *v) {
    assert(ci->buffer == (VkBuffer)1 && ci->offset == 0 && ci->range == 192 && ci->format == VK_FORMAT_R32G32B32_SFLOAT);
    *v = (VkBufferView)(uintptr_t)++created;
    return VK_SUCCESS;
}
int main(void) {
    vk.vkGetPhysicalDeviceFormatProperties = properties;
    vk.vkCreateBufferView = make_view;
    V.props.limits.maxTexelBufferElements = 65536;
    V.props.limits.minTexelBufferOffsetAlignment = 16;
    assert(vka_tbuf_view(NVN_FORMAT_RGB32F, 0, 0) == (VkBufferView)1);
    assert(!stores && !reds);
    assert(vka_tbuf_view(NVN_FORMAT_RGB32F, 1, 0) == (VkBufferView)1);
    assert(stores == 1 && created == 1 && queries == 1);
    tb_t t;
    assert(!tb_of(NVN_FORMAT_RGB32F, 0, &t) && reds == 1);
    assert(tb_of(NVN_FORMAT_R32UI, 0, &t));
    assert(!vka_tbuf_view(NVN_FORMAT_R32UI, 1, 0) && reds == 2 && stores == 1 && created == 1);
    assert(!vka_tbuf_view(NVN_FORMAT_RGB32I, 0, 0) && reds == 3 && created == 1);
    assert(vka_tbuf_view(NVN_FORMAT_RGB32F, 0, 0) == (VkBufferView)1 && created == 1);
}
