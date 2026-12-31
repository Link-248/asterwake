// Real texture lookup and sampled views. The driver records the views we request.
// Renaming the fixture entry point removes C’s implicit return 0 for main.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreturn-type"
#define main texture_replay_main
#include "texture.c"
#undef main
#pragma clang diagnostic pop

static VkImageViewCreateInfo requested[4];
static size_t alias_count;

static VkResult alias_view(VkDevice dev, const VkImageViewCreateInfo *ci,
                           const VkAllocationCallbacks *alloc, VkImageView *out) {
    assert(alias_count < 4 && ci->image == (VkImage)1);
    requested[alias_count++] = *ci;
    *out = (VkImageView)(uintptr_t)alias_count;
    return VK_SUCCESS;
}

static void check_views(const int *formats, VkFormat linear, VkFormat srgb, int first) {
    vka_img owner = linear_view(1, chain, 4);
    owner.d.flags = owner.d.stride = 0;
    owner.d.format = formats[first];
    owner.d.depth = 1;
    nvn_tex_layout(&owner.d, &owner.L);
    assert(owner.L.bpb == 4 && owner.L.size && owner.L.size <= sizeof chain);
    assert(vka_fmt_of(owner.d.format, &owner.f) && owner.f.vk == linear);
    owner.fl.alt = srgb_twin(owner.f.vk);
    assert(owner.fl.alt == srgb);
    owner.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    owner.gpu_owned = 1;
    live_add(&owner);
    alias_count = 0;
    treg_ent reg = {.t = {.mem = chain, .pool = &test_pool, .d = owner.d, .L = owner.L}};
    for (int step = 0; step < 4; step++) {
        int i = (first + step) % 4;
        reg.t.serial = 10 + i;
        reg.t.d.format = formats[i];
        vka_img *im = vka_tex_get(&reg.t, vka_rp_cb());
        assert(im == &owner && owner.refs == 2 + step);
        VkImageView view = view_of(&reg, im, -1, 0, VK_FORMAT_UNDEFINED, NULL);
        assert(view == (VkImageView)(uintptr_t)(step + 1));
        assert(requested[step].format == (i & 1 ? srgb : linear));
        assert(requested[step].components.a == (i & 2 ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_IDENTITY));
        assert(view_of(&reg, im, -1, 0, VK_FORMAT_UNDEFINED, NULL) == view);
        assert(vka_tex_get(&reg.t, vka_rp_cb()) == im && im->refs == 2 + step);
    }
    assert(alias_count == 4);
    reg.t.mem = chain + 16;
    assert(!same_shape(&owner, &reg.t, &owner.f, 0));
    reg.t.mem = chain;
    reg.t.d.width++;
    assert(!same_shape(&owner, &reg.t, &owner.f, 0));
    reg.t.d = owner.d;
    reg.t.d.format = NVN_FORMAT_RG8;
    vka_fmt other;
    assert(vka_fmt_of(reg.t.d.format, &other));
    assert(!same_shape(&owner, &reg.t, &other, 0));
    for (int i = 0; i < 4; i++) map_del(10 + i);
    live_del(&owner);
    while (VIEWS(&owner)) {
        view_ent *v = VIEWS(&owner);
        VIEWS(&owner) = v->next;
        free(v);
    }
}

int main(void) {
    const int rgba[] = {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8_SRGB, NVN_FORMAT_RGBX8, NVN_FORMAT_RGBX8_SRGB};
    const int bgra[] = {NVN_FORMAT_BGRA8, NVN_FORMAT_BGRA8_SRGB, NVN_FORMAT_BGRX8, NVN_FORMAT_BGRX8_SRGB};
    vk.vkGetPhysicalDeviceFormatProperties = format_properties;
    vk.vkGetPhysicalDeviceImageFormatProperties = format_dense;
    vk.vkCreateImageView = alias_view;
    g_vl_loaded = 1;
    for (int first = 0; first < 4; first++) {
        check_views(rgba, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB, first);
        check_views(bgra, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, first);
    }
    return 0;
}
