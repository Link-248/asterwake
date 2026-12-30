// Push descriptor update templates (VK_KHR_descriptor_update_template / core 1.1) for Android Vulkan replay.
// Built once per vka_layout when push descriptors are active and ndesc <= V.max_push.
// Packs raw VkDescriptorBufferInfo / VkDescriptorImageInfo / VkBufferView payloads into a flat contiguous
// byte blob with zero VkWriteDescriptorSet headers and zero pointers, indexed in O(1) by set-0 binding.
#ifndef VKA_DESCTPL_INC
#define VKA_DESCTPL_INC

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum {
    VKA_TPL_MAX_DESC    = 128,                       // max descriptors supported by a push template
    VKA_TPL_MAX_BINDING = 512,                       // direct O(1) table covers all set-0 bindings (0..388+)
    VKA_TPL_MAX_BYTES   = VKA_TPL_MAX_DESC * 24,     // 3072 B upper bound (max entry size = 24 B)
};

enum {
    VKA_TPL_NONE  = 0,
    VKA_TPL_BUF   = 1,   // VkDescriptorBufferInfo (24 B)
    VKA_TPL_IMG   = 2,   // VkDescriptorImageInfo  (24 B)
    VKA_TPL_TEXEL = 3,   // VkBufferView           (8 B)
};

typedef struct {
    uint16_t off;        // byte offset inside flat blob (UINT16_MAX = unbound)
    uint16_t count;      // descriptor array length
    uint8_t  stride;     // element byte stride (24 or 8)
    uint8_t  kind;       // VKA_TPL_*
    uint8_t  desc;       // VkDescriptorType
    uint8_t  pad;
} vka_tpl_slot;

typedef struct vka_desctpl {
    VkDescriptorUpdateTemplate handle;
    uint32_t data_size;  // flat blob byte size (8-byte multiple, <= VKA_TPL_MAX_BYTES)
    uint32_t ndesc;      // total descriptors across all template entries
    uint16_t nentry;     // VkDescriptorUpdateTemplateEntry count
    uint8_t  compute;    // 1 = VK_PIPELINE_BIND_POINT_COMPUTE, 0 = GRAPHICS
    uint8_t  pad;
    vka_tpl_slot slot[VKA_TPL_MAX_BINDING];
} vka_desctpl;

typedef struct {
    uint16_t binding;
    uint16_t count;
    uint8_t  desc;
} vka_tpl_bind;

static inline uint8_t vka_desctpl_kind(VkDescriptorType desc, uint8_t *stride) {
    switch (desc) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        *stride = (uint8_t)sizeof(VkDescriptorBufferInfo);
        return VKA_TPL_BUF;
    case VK_DESCRIPTOR_TYPE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        *stride = (uint8_t)sizeof(VkDescriptorImageInfo);
        return VKA_TPL_IMG;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        *stride = (uint8_t)sizeof(VkBufferView);
        return VKA_TPL_TEXEL;
    default:
        *stride = 0;
        return VKA_TPL_NONE;
    }
}

// Plan a compact flat data layout for a set-0 push-descriptor template.
// Skips skip_binding (e.g. VKA_PAD_BINDING when padding was added, or -1).
// Returns 1 on success, 0 if any binding is unsupported, duplicated, out of range, or exceeds limits.
static int vka_desctpl_plan(const vka_tpl_bind *binds, uint32_t nbind, int skip_binding, int compute,
                            vka_desctpl *out, VkDescriptorUpdateTemplateEntry *entries, uint32_t max_entries) {
    memset(out, 0, sizeof *out);
    for (uint32_t i = 0; i < VKA_TPL_MAX_BINDING; i++) out->slot[i].off = UINT16_MAX;
    uint32_t off = 0, ndesc = 0, ne = 0;
    for (uint32_t i = 0; i < nbind; i++) {
        uint16_t b = binds[i].binding;
        if ((int)b == skip_binding) continue;
        uint16_t cnt = binds[i].count ? binds[i].count : 1;
        uint8_t stride = 0, kind = vka_desctpl_kind((VkDescriptorType)binds[i].desc, &stride);
        if (!kind || b >= VKA_TPL_MAX_BINDING || out->slot[b].kind) return 0;
        if (ne >= max_entries || ndesc + cnt > VKA_TPL_MAX_DESC) return 0;
        uint32_t bytes = (uint32_t)cnt * (uint32_t)stride;
        if (off + bytes > VKA_TPL_MAX_BYTES || off >= UINT16_MAX) return 0;
        out->slot[b] = (vka_tpl_slot){
            .off = (uint16_t)off, .count = cnt, .stride = stride,
            .kind = kind, .desc = binds[i].desc, .pad = 0
        };
        entries[ne++] = (VkDescriptorUpdateTemplateEntry){
            .dstBinding = b,
            .dstArrayElement = 0,
            .descriptorCount = cnt,
            .descriptorType = (VkDescriptorType)binds[i].desc,
            .offset = off,
            .stride = stride,
        };
        off += bytes;
        ndesc += cnt;
    }
    if (!ne || !ndesc) return 0;
    out->data_size = (off + 7u) & ~7u;
    out->ndesc = ndesc;
    out->nentry = (uint16_t)ne;
    out->compute = (uint8_t)(compute != 0);
    return 1;
}

static vka_desctpl *vka_desctpl_create(VkDevice dev, PFN_vkCreateDescriptorUpdateTemplate create_fn,
                                       VkPipelineLayout layout, const vka_tpl_bind *binds, uint32_t nbind,
                                       int skip_binding, int compute, VkResult *out_res) {
    if (out_res) *out_res = VK_SUCCESS;
    if (!create_fn || !layout || !nbind) return NULL;
    VkDescriptorUpdateTemplateEntry entries[VKA_TPL_MAX_DESC];
    vka_desctpl *tpl = (vka_desctpl *)malloc(sizeof *tpl);
    if (!tpl) return NULL;
    if (!vka_desctpl_plan(binds, nbind, skip_binding, compute, tpl, entries, VKA_TPL_MAX_DESC)) {
        free(tpl);
        return NULL;
    }
    VkDescriptorUpdateTemplateCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO,
        .pNext = NULL,
        .flags = 0,
        .descriptorUpdateEntryCount = tpl->nentry,
        .pDescriptorUpdateEntries = entries,
        .templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR,
        .descriptorSetLayout = VK_NULL_HANDLE,
        .pipelineBindPoint = compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS,
        .pipelineLayout = layout,
        .set = 0,
    };
    VkResult r = create_fn(dev, &ci, NULL, &tpl->handle);
    if (out_res) *out_res = r;
    if (r != VK_SUCCESS || !tpl->handle) {
        free(tpl);
        return NULL;
    }
    return tpl;
}

static inline void vka_desctpl_destroy(VkDevice dev, PFN_vkDestroyDescriptorUpdateTemplate destroy_fn, vka_desctpl *tpl) {
    if (!tpl) return;
    if (tpl->handle && destroy_fn) destroy_fn(dev, tpl->handle, NULL);
    free(tpl);
}

// O(1) lookup of byte offset for (binding, array_element) within the flat blob.
static inline int vka_desctpl_offset(const vka_desctpl *tpl, uint32_t binding, uint32_t elem,
                                     uint8_t expect_kind, uint32_t *out_off) {
    if (__builtin_expect(binding >= VKA_TPL_MAX_BINDING, 0)) return 0;
    const vka_tpl_slot *s = &tpl->slot[binding];
    if (__builtin_expect(s->kind != expect_kind || elem >= s->count, 0)) return 0;
    *out_off = (uint32_t)s->off + elem * (uint32_t)s->stride;
    return 1;
}

// Flat blob payload writers. VkDescriptorImageInfo tail padding is explicitly zeroed
// so whole-blob memcmp deduplication is 100% deterministic.
static inline void vka_desctpl_write_buf(uint8_t *blob, uint32_t off, VkBuffer buf, VkDeviceSize boff, VkDeviceSize range) {
    VkDescriptorBufferInfo bi = {buf, boff, range};
    memcpy(blob + off, &bi, sizeof bi);
}

static inline void vka_desctpl_write_img(uint8_t *blob, uint32_t off, VkSampler samp, VkImageView view, VkImageLayout lay) {
    VkDescriptorImageInfo ii;
    memset(&ii, 0, sizeof ii);
    ii.sampler = samp;
    ii.imageView = view;
    ii.imageLayout = lay;
    memcpy(blob + off, &ii, sizeof ii);
}

static inline void vka_desctpl_write_texel(uint8_t *blob, uint32_t off, VkBufferView bv) {
    memcpy(blob + off, &bv, sizeof bv);
}

#endif // VKA_DESCTPL_INC
