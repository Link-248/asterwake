// An image's format list (vka_tex.c img_create): the formats its views may take besides its own, free of Vulkan so the Mac's unit test
// (runtime/tests/t_android_fmtlist.c) can check it. Formats are VkFormat values. One record, so an image remade in place (vka_tex.c img_storage_upgrade, img_own,
// img_rebase: the new VkImage swapped into the old vka_img) takes the new image's list whole with one assignment: the list is a property of the VkImage, and a record that
// kept the old image's list while the new one had more formats said "not listed" for a view the image could take. Ocarina of Time's 960x540 RGBA8 target, bound as an
// r32ui shader image, was remade with R32_UINT in its list on every bind and still read as unbound ("has no view of shape 0x81 (storage)")
#ifndef VKA_FMTLIST_H
#define VKA_FMTLIST_H
#include <stdint.h>

enum { VKFL_MAX = 4 };   // learned formats one image takes at most (vka_tex.c VL_PER_IMAGE)
typedef struct {
    int any;                 // DM_VK_UBWC=0: MUTABLE_FORMAT without a list, views of any format
    uint32_t alt;            // the one other format its views may take (its sRGB twin), or 0 (VK_FORMAT_UNDEFINED)
    uint32_t x[VKFL_MAX];    // further formats: ones textures over the same memory were seen to view it in (vka_tex.c, learned view formats)
    int nx;
} vkfl;

// The list takes views in v (own: the image's own format)
static inline int vkfl_has(const vkfl *l, uint32_t own, uint32_t v) {
    if (!v) return 0;
    if (v == own || v == l->alt || l->any) return 1;
    _Static_assert(VKFL_MAX == 4, "the four learned view formats");
    return (l->nx > 0 && l->x[0] == v) || (l->nx > 1 && l->x[1] == v) ||
           (l->nx > 2 && l->x[2] == v) || (l->nx > 3 && l->x[3] == v);
}
// The VkImageFormatListCreateInfo entries (own first, no 0 entry), at most 2 + VKFL_MAX in out; 0 = the image needs no list (views in its own format only)
static inline int vkfl_entries(const vkfl *l, uint32_t own, uint32_t *out) {
    if (!l->alt && !l->nx) return 0;
    int n = 0; out[n++] = own;
    if (l->alt) out[n++] = l->alt;
    for (int k = 0; k < l->nx && k < VKFL_MAX; k++) out[n++] = l->x[k];
    return n;
}
// A mutable image can be a colour attachment through one format and a
// shader resource through another. Each view may only inherit the uses
// supported by its own format. Values from VkImageUsageFlagBits and
// VkFormatFeatureFlagBits (checked by image_create_view).
enum { VKFL_USAGE_SAMPLED = 0x4, VKFL_USAGE_STORAGE = 0x8, VKFL_USAGE_COLOR = 0x10,
       VKFL_FEAT_SAMPLED_IMAGE = 0x1, VKFL_FEAT_STORAGE_IMAGE = 0x2, VKFL_FEAT_COLOR = 0x80 };
static inline uint32_t vkfl_view_usage(uint32_t img_usage, uint32_t view_feats) {
    if (!(view_feats & VKFL_FEAT_SAMPLED_IMAGE)) img_usage &= ~(uint32_t)VKFL_USAGE_SAMPLED;
    if (!(view_feats & VKFL_FEAT_STORAGE_IMAGE)) img_usage &= ~(uint32_t)VKFL_USAGE_STORAGE;
    if (!(view_feats & VKFL_FEAT_COLOR)) img_usage &= ~(uint32_t)VKFL_USAGE_COLOR;
    return img_usage;
}
// Turnip on the Adreno 740 (device ID 0x43050a01) can return white blocks when a compressed D16 array is sampled after depth writes (Ocarina of Time's shadow maps,
// 1000x1000 of 3 layers: a flashing white grid over the scene in Link's house). Such an image is made without compression (vka_tex.c image_create_handle); single-layer
// shadow maps keep theirs. From BananaNative b7edbda55, through 3decker-NX 3f1562d91. Values: VkFormat / VkImageUsageFlagBits
enum { VKFL_D16 = 124, VKFL_USAGE_DEPTH = 0x20, VKFL_ADRENO_740 = 0x43050a01 };
static inline int vkfl_turnip_depth_array(uint32_t device, uint32_t format, uint32_t layers, uint32_t usage) {
    const uint32_t both = VKFL_USAGE_SAMPLED | VKFL_USAGE_DEPTH;
    return device == VKFL_ADRENO_740 && format == VKFL_D16 && layers > 1 && (usage & both) == both;
}
#endif
