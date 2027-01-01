// The same set on the layout miss, the shader cache hit and the independent parts path.
static uint32_t sets_made;
static VkResult wide_set(VkDevice dev, const VkDescriptorSetLayoutCreateInfo *info,
                         const VkAllocationCallbacks *a, VkDescriptorSetLayout *out) {
    for (unsigned i = 1; i < info->bindingCount; i++) assert(info->pBindings[i-1].binding < info->pBindings[i].binding);
    sets_made++;
    *out = (VkDescriptorSetLayout)1;
    return VK_SUCCESS;
}

static unsigned expected_sets;
static VkResult wide_pipeline(VkDevice dev, const VkPipelineLayoutCreateInfo *info,
                              const VkAllocationCallbacks *a, VkPipelineLayout *out) {
    assert(info->setLayoutCount == expected_sets);
    *out = (VkPipelineLayout)1;
    return VK_SUCCESS;
}

static void wide_limits(void) {
    dmsh_vk_bind b[66];
    for (int i = 0; i < 63; i++) b[i] = (dmsh_vk_bind){.binding = i, .count = 1, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    b[63] = (dmsh_vk_bind){.binding = 63, .count = 3, .desc = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
    b[64] = (dmsh_vk_bind){.binding = 390, .count = 2, .desc = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER};
    b[65] = (dmsh_vk_bind){.set = DMSH_VK_SET_POOL, .kind = DMSH_VK_KIND_TEX_POOL};
    dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_CS, .bind_count = 65};
    vka_shader cs = {.e = &e, .b = b}, *sh[VKA_NSTAGE] = {[5] = &cs};
    hc_device target = {.fn = vk, .pool = (VkDescriptorSetLayout)2, .bitmap = (VkDescriptorSetLayout)3};
    target.fn.vkCreatePipelineLayout = wide_pipeline;
    vka_layout out = {0};
    VkPhysicalDeviceLimits *l = &V.props.limits;
    l->maxPerStageDescriptorSamplers = l->maxDescriptorSetSamplers = 3;
    l->maxPerStageDescriptorSampledImages = l->maxDescriptorSetSampledImages = 3;
    l->maxPerStageDescriptorStorageImages = l->maxDescriptorSetStorageImages = 2;
    l->maxPerStageDescriptorStorageBuffers = l->maxDescriptorSetStorageBuffers = 64;
    l->maxPerStageResources = 68;
    V.max_push = 68; expected_sets = 1;
    assert(layout_make(sh, 1, 0, &out, 0, &target) && out.ndesc == 68 && out.push);
    e.bind_count++; expected_sets = 3; V.max_push--;
    VkPhysicalDeviceVulkan12Properties *p = &V.pool.props;
    V.pool.textures = 101; V.pool.samplers = 8; V.pool.images = 4;
    p->maxPerStageDescriptorUpdateAfterBindSamplers = p->maxDescriptorSetUpdateAfterBindSamplers = 11;
    p->maxPerStageDescriptorUpdateAfterBindSampledImages = p->maxDescriptorSetUpdateAfterBindSampledImages = 104;
    p->maxPerStageDescriptorUpdateAfterBindStorageImages = p->maxDescriptorSetUpdateAfterBindStorageImages = 6;
    p->maxPerStageDescriptorUpdateAfterBindStorageBuffers = p->maxDescriptorSetUpdateAfterBindStorageBuffers = 64;
    p->maxPerStageUpdateAfterBindResources = 174;
    unsigned made = sets_made;
    assert(!layout_make(sh, 1, 0, &out, 0, &target) && out.refused && !out.layout);   // the bitmap needs one more resource
    l->maxPerStageResources++;
    p->maxDescriptorSetUpdateAfterBindStorageImages--;
    assert(!layout_make(sh, 1, 0, &out, 0, &target));
    p->maxDescriptorSetUpdateAfterBindStorageImages++;
    l->maxPerStageDescriptorSamplers--;
    assert(!layout_make(sh, 1, 0, &out, 0, &target));
    l->maxPerStageDescriptorSamplers++;
    p->maxPerStageDescriptorUpdateAfterBindSampledImages--;
    assert(!layout_make(sh, 1, 0, &out, 0, &target));
    p->maxPerStageDescriptorUpdateAfterBindSampledImages++;
    assert(sets_made == made);
    assert(layout_make(sh, 1, 0, &out, 0, &target) && out.ndesc == 68 && !out.push && !out.refused);
    target.pool = VK_NULL_HANDLE; expected_sets = 1;
    assert(!layout_make(sh, 1, 0, &out, 0, &target) && out.refused);
    e.bind_count--;
    l->maxPerStageDescriptorStorageBuffers = l->maxDescriptorSetStorageBuffers = l->maxPerStageResources = 1024;
    b[0].count += 512 - 68;
    assert(layout_make(sh, 1, 0, &out, 0, &target) && out.ndesc == 512);
    b[0].count++;
    assert(!layout_make(sh, 1, 0, &out, 0, &target) && out.refused);
}

// Only pipeline creation knows how many color attachments share the fragment budget.
static void wide_fragment(vka_shader *vs, vka_shader *fs) {
    vka_shader *sh[VKA_NSTAGE] = {vs, fs};
    vka_gkey key = {.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, .samples = 1, .ncolor = 1,
                    .cfmt = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}};
    VkPhysicalDeviceLimits *l = &V.props.limits;
    l->maxPerStageResources = 103;
    l->maxFragmentCombinedOutputResources = 101;
    vka_layout layout;
    assert(layout_slow(sh, 0, 0, &layout, 1));
    pstate p;
    assert(pstate_fill(&p, sh, &layout, &key));
    key.ncolor = 2;
    assert(!pstate_fill(&p, sh, &layout, &key));
    key.cfmt[0] = VK_FORMAT_UNDEFINED;
    assert(pstate_fill(&p, sh, &layout, &key));   // unused attachment
}

static void wide_layouts(void) {
    static vka_shader shaders[5];
    static dmsh_vk_entry e[5];
    static dmsh_vk_bind b[5][103];
    const int stages[] = {0, 4, 3, 1, 2};
    vka_shader *sh[VKA_NSTAGE] = {0};
    for (unsigned i = 0; i < 5; i++) {
        e[i] = (dmsh_vk_entry){.stage = stages[i], .bind_count = 100};
        shaders[i] = (vka_shader){.e = e + i, .b = b[i]};
        for (unsigned j = 0; j < 103; j++)
            b[i][j] = (dmsh_vk_bind){.binding = j < 64 ? 64 * stages[i] + j : 390 + stages[i] + 5 * (j - 64),
                                    .count = 1, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    }
    vk.vkCreateDescriptorSetLayout = wide_set;
    V.push_desc = 1; V.max_push = 32; V.ssbo_units = 1;
    VkPhysicalDeviceLimits *l = &V.props.limits;
    l->maxPerStageResources = l->maxPerStageDescriptorStorageBuffers = 100;
    l->maxDescriptorSetStorageBuffers = 500;
    l->maxFragmentCombinedOutputResources = 100;
    sh[0] = shaders;
    e[0].bind_count = 1;
    vka_layout small = {0}, all = {0}, again = {0};
    assert(layout_slow(sh, 0, 0, &small, 1) && small.push);
    // A single storage buffer at vertex binding 0, followed by 383 empty records as in the original part key.
    uint64_t old[385] = {1, 7ull << 16 | 1ull << 32 | 1ull << 48};
    assert(small.id == fnv(old, sizeof old, 1469598103934665603ull));
    e[0].bind_count = 100;
    sh[1] = shaders + 1;
    vka_free_parts = 1;
    assert(!vs_units(sh));
    assert(part_layout_of(sh, &small, 0).id == small.id && part_layout_of(sh, &small, 1).id == small.id);
    vka_free_parts = 0; vka_vs_base = VKA_VS_LAST;
    assert(part_layout_of(sh, &small, 1).id == small.id);
    vka_vs_base = 0;
    for (unsigned i = 2; i < 5; i++) sh[i] = shaders + i;
    assert(vka_layout_of(sh, 0, &all) && all.ndesc == 500 && !all.push);
    assert(vka_layout_of(sh, 0, &again) && again.id == all.id && sets_made == 2);
    b[1][99].desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    l->maxPerStageDescriptorUniformBuffers = l->maxDescriptorSetUniformBuffers = 1;
    assert(layout_slow(sh, 0, 0, &again, 1) && again.id != all.id);
    // A set limit is shared by all stages. An array counts each element, even though it has one binding.
    l->maxPerStageResources++;
    b[1][98].count = 2;
    l->maxDescriptorSetStorageBuffers--;
    assert(!layout_slow(sh, 0, 0, &again, 1) && again.refused);
    assert(!layout_slow(sh, 0, 0, &again, 1) && again.refused);
    assert(sets_made == 3);
    b[1][99].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; b[1][98].count = 1;
    wide_fragment(sh[0], sh[1]);
    for (unsigned i = 0; i < 5; i++) e[i].bind_count = 103;
    l->maxDescriptorSetStorageBuffers = l->maxPerStageDescriptorStorageBuffers = l->maxFragmentCombinedOutputResources = 1024;
    again = all;
    assert(!layout_slow(sh, 0, 0, &again, 1) && again.refused && !again.layout);
    wide_limits();
}
