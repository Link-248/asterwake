#pragma once

static inline int vka_ndsr_rgb10a2_pair(const vka_img *src, const vka_img *dst, VkFormat src_view, VkFormat dst_view) {
    return src && dst && src->img != dst->img && src_view == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
           src_view == dst_view && src->f.vk == src_view && dst->f.vk == dst_view;
}

// The kernel samples and writes full 2D image views at their level-zero extent.
static inline int vka_ndsr_sgsr_unorm_geometry(const vka_img *src, const vka_img *dst, int sq) {
    return !sq && src->aspect == VK_IMAGE_ASPECT_COLOR_BIT && dst->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           src->samples == 1 && dst->samples == 1 && (src->usage & VK_IMAGE_USAGE_SAMPLED_BIT) &&
           src->d.target == NVN_TEXTURE_TARGET_2D && dst->d.target == NVN_TEXTURE_TARGET_2D &&
           src->levels == 1 && dst->levels == 1 && src->layers == 1 && dst->layers == 1 &&
           src->w && src->h && dst->w >= src->w && dst->h >= src->h && (dst->w != src->w || dst->h != src->h);
}

// Rgb10A2 uses an extended storage image format. The SGSR sampler also uses linear filtering.
static inline int vka_ndsr_sgsr_unorm_support(VkFormatFeatureFlags optimal, VkBool32 extended, int push_desc) {
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                      VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    return push_desc && extended && (optimal & need) == need;
}
