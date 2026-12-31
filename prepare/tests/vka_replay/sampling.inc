static int created;
static VkSampler prepared;
static VkResult create_sampler(VkDevice d, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *a, VkSampler *s) {
    *s = (VkSampler)(uintptr_t)++created;
    return VK_SUCCESS;
}
static void sampler_update(VkDevice dev, uint32_t count, const VkWriteDescriptorSet *w, uint32_t moves, const VkCopyDescriptorSet *unused) {
    assert(count == 1 && !moves && w->dstBinding == 1 && w->dstArrayElement == 1 && !prepared);
    prepared = w->pImageInfo->sampler;
}
static VkSampler prepare_sampler(void) {
    prepared = VK_NULL_HANDLE;
    vka_tex_prepare(vka_rp_cb());
    return prepared;
}
static void sampler_startup(int expanded) {
    set_number("DM_VK_SAMP_FILTER", expanded);
    vk.vkCreateSampler = create_sampler;
    vk.vkUpdateDescriptorSets = sampler_update;
    vka_bindless_init();
    set_number("DM_VK_SAMP_FILTER", !expanded);
    g_set = (VkDescriptorSet)(uintptr_t)1;
    samp_par p = {0};
    V.props.limits.maxSamplerAllocationCount = 35;
    assert(!sampler_of(&p, 0));   // unresolved pair before bindless initialization
    g_nsamp_slots = 2;
    assert(sampler_of(&p, 0));
    mtl_reg_samp(1, &(samp_par){.lod_bias = 1});
    assert(prepare_sampler() == (VkSampler)(uintptr_t)2);
    mtl_reg_samp(1, &(samp_par){.lod_bias = 2});
    if (expanded) {
        assert(prepare_sampler() == (VkSampler)(uintptr_t)3);
        assert(sampler_of(&g_sreg[1], 0) == (VkSampler)(uintptr_t)3 && g_nsamp_legacy == 2);
        p.lod_bias = 3;
        assert(!sampler_of(&p, 1) && created == 3);
    } else {
        assert(!prepare_sampler() && created == 2);
    }
    assert(!prepare_sampler());
}
