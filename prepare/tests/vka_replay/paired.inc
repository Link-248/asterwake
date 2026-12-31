void write_samplers(void);

static VkResult sample_filter(VkDevice dev, const VkSamplerCreateInfo *ci,
                              const VkAllocationCallbacks *alloc, VkSampler *out) {
    assert(ci->minFilter == ci->magFilter);
    *out = (VkSampler)(uintptr_t)(ci->magFilter == VK_FILTER_LINEAR ? 1 : 2);
    return VK_SUCCESS;
}
static void sample_support(VkPhysicalDevice pd, VkFormat fmt, VkFormatProperties *out) {
    format_properties(pd, fmt, out);
    if (fmt == VK_FORMAT_R8G8B8A8_UNORM)
        out->optimalTilingFeatures |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
}
static void paired(void) {
    vk.vkCreateSampler = sample_filter;
    vk.vkCreateImageView = pool_view;
    vk.vkGetPhysicalDeviceFormatProperties = sample_support;
    V.props.limits.maxSamplerAllocationCount = 1024;
    g_nsamp_slots = 2;
    mtl_reg_samp(1, &(samp_par){.minf = NVN_MIN_FILTER_LINEAR, .magf = NVN_MAG_FILTER_LINEAR});

    treg_ent entries[3] = {0};
    g_treg = entries;
    g_ntreg = g_ntex_slots = 3;
    g_pfb_st = pool_state;
    g_tdflag = registration_dirty;
    g_vl_loaded = 1;
    for (unsigned id = 1; id <= 2; id++) {
        vka_img *im = &slot_image[id];
        *im = linear_view(id, slot_memory[id], 4);
        im->serial = id + 6;
        im->d.format = id == 1 ? NVN_FORMAT_R32UI : NVN_FORMAT_RGBA8;
        im->d.stride = im->L.size = 16;
        im->L.bpb = 4;
        im->gpu_owned = im->gpu_first = 1;
        im->usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        assert(vka_fmt_of(im->d.format, &im->f));
        live_add(im);
        assert(vksm_put(&g_smap, im->serial, im));
        entries[id] = (treg_ent){.pgen = pool_generation, .t = {
            .mem = slot_memory[id], .pool = &test_pool, .serial = im->serial, .L = im->L, .d = im->d,
        }};
    }
    write_samplers();
}
