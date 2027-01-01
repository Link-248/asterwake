// A device that needs the full view list before accepting mutable storage or sparse images.
static int legacy_calls, listed_calls, dense_calls, refuse_color, destroyed;
static const VkDeviceSize limit = UINT32_MAX;
static uint64_t request;
static void destroy(VkDevice d, VkImage i, const VkAllocationCallbacks *a) { destroyed++; }
static VkResult legacy(VkPhysicalDevice pd, VkFormat fmt, VkImageType type, VkImageTiling tiling,
                       VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *out) {
    legacy_calls++;
    return flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT || usage & VK_IMAGE_USAGE_STORAGE_BIT ?
        VK_ERROR_FORMAT_NOT_SUPPORTED : VK_SUCCESS;
}
static VkResult listed(VkPhysicalDevice pd, const VkPhysicalDeviceImageFormatInfo2 *in, VkImageFormatProperties2 *out) {
    listed_calls++;
    const VkImageFormatListCreateInfo *list = in->pNext;
    assert(in->type == VK_IMAGE_TYPE_2D);
    if (!(in->flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)) dense_calls++;
    if (in->format == VK_FORMAT_BC6H_UFLOAT_BLOCK) assert(!list && !(in->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT));
    else {
        assert((in->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) && list && list->viewFormatCount >= 2 && list->pViewFormats[0] == in->format);
        if (refuse_color && (in->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        for (uint32_t i = 1; i < list->viewFormatCount; i++)
            if (list->pViewFormats[i] == VK_FORMAT_B8G8R8A8_UNORM) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        assert(list->viewFormatCount == 2 && list->pViewFormats[1] == srgb_twin(in->format));
    }
    out->imageFormatProperties.maxArrayLayers = 256;
    out->imageFormatProperties.maxMipLevels = 14;
    out->imageFormatProperties.maxExtent = (VkExtent3D){16384, 16384, 1};
    out->imageFormatProperties.maxResourceSize = limit;
    return VK_SUCCESS;
}
static void properties(VkPhysicalDevice pd, VkFormat fmt, VkImageType type, VkSampleCountFlagBits samples,
                       VkImageUsageFlags usage, VkImageTiling tiling, uint32_t *n, VkSparseImageFormatProperties *out) {
    *n = 1;
}
static VkResult make_handle(VkDevice dev, const VkImageCreateInfo *ci,
                            const VkAllocationCallbacks *alloc, VkImage *out) {
    static uintptr_t serial;
    assert(ci->arrayLayers && ci->mipLevels);
    *out = (VkImage)++serial;
    return VK_SUCCESS;
}
static void get_memory(VkDevice dev, VkImage img, VkMemoryRequirements *out) {
    *out = (VkMemoryRequirements){.size = actual, .alignment = 65536, .memoryTypeBits = 1};
}
static void renderable(VkPhysicalDevice pd, VkFormat fmt, VkFormatProperties *out) {
    format_properties(pd, fmt, out);
    out->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
}
static void sparse_setup(void) {
    sparse_device = 1;
    g_vl_loaded = 1;
    V.max_alloc = 1ull << 32;
    set_number("DM_VK_IMGMEM_READY", 0);
    set_number("DM_VK_SPARSE_DENSE_MB", 128);
    vk.vkGetImageMemoryRequirements2 = shared_image;
    vk.vkAllocateMemory = make_memory;
    vk.vkBindImageMemory = bind_memory;
    vk.vkCreateImage = make_handle;
    vk.vkGetImageMemoryRequirements = get_memory;
    vk.vkGetPhysicalDeviceFormatProperties = renderable;
    vk.vkDestroyImage = destroy;
    vk.vkGetPhysicalDeviceImageFormatProperties = legacy;
    vk.vkGetPhysicalDeviceImageFormatProperties2 = listed;
    vk.vkGetPhysicalDeviceSparseImageFormatProperties = properties;
}
static tex_t sparse_array(unsigned fmt, unsigned w, unsigned layers, unsigned levels, int sampled) {
    tex_t t = {.mem = chain, .pool = &test_pool, .serial = 42,
               .d = {.target = NVN_TEXTURE_TARGET_2D_ARRAY, .width = w, .height = w, .depth = layers,
                     .samples = 1, .levels = levels, .format = fmt,
                     .flags = NVN_TEXTURE_FLAGS_SPARSE | (sampled ? 0 : NVN_TEXTURE_FLAGS_IMAGE)}};
    nvn_tex_layout(&t.d, &t.L);
    return t;
}
static vka_img *try_image(tex_t t, int res, int *why) {
    vka_fmt fmt;
    assert(vka_fmt_of(t.d.format, &fmt));
    return img_create_(&t, &fmt, 0, res, why, &request);
}
// Two ordinary images made during a single frame between cache updates.
static void load_staging(void) {
    sparse_setup();
    set_number("DM_VK_RAM_SAVER", 2);
    tex_t gpu = sparse_array(NVN_FORMAT_RGBA8, 1024, 2, 1, 0);
    actual = 8 * VKTL_MIB;
    g_img_load = (vktl_load){.frame = 80, .made = g_img_made_b};
    for (int i = 0; i < 2; i++) {
        int why = 0;
        gpu.serial++;
        vka_img *im = try_image(gpu, 0, &why);
        assert(im && im->bytes == actual);
        assert(!g_img_load.on && vka_load_staging() == i);
        vka_imem_free(&im->m);
        free(im);
    }
    set_number("DM_VK_IMG_LOAD_STAGE", 0);
    assert(!vka_load_staging());
    set_number("DM_VK_IMG_LOAD_STAGE", 1);
    set_number("DM_VK_RAM_SAVER", 1);
    assert(vka_mem_total() == (8ull << 30) && vka_load_staging());
    set_number("DM_VK_IMG_LOAD_STAGE", 0);
    assert(!vka_load_staging());
    set_number("DM_VK_IMG_LOAD_STAGE", 1);
    set_number("DM_VK_RAM_SAVER", 0);
    assert(!vka_load_staging());
}
static void sparse_usage(void) {
    assert(res_fits(9, 9, 2, 2, 8, 8, 16, 160));
    assert(!res_fits(9, 9, 2, 2, 8, 8, 16, 159));
    sparse_setup();
    VkImageUsageFlags sample = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    tex_t gpu = sparse_array(NVN_FORMAT_RGBA8, 2048, 2, 4, 0);
    tex_t sampled = sparse_array(NVN_FORMAT_RGBA8, 2048, 2, 4, 1);
    int why = 0;
    vka_img *im = try_image(gpu, 1, &why);
    assert(im && im->usage == (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | sample));
    assert(!legacy_calls && listed_calls == 1);
    free(im);
    refuse_color = 1;
    assert(!try_image(gpu, 1, &why) && why == 3);
    im = try_image(sampled, 1, &why);
    assert(im && im->usage == sample && listed_calls == 4 && !legacy_calls);
    free(im);
    refuse_color = 0;
    g_vl[0] = (vlearn){VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM, 2048, 2048};
    g_nvl = 1;
    assert(!try_image(gpu, 1, &why) && why == 3);
    g_nvl = 0;
    im = try_image(gpu, 0, &why);
    // A dense fallback must ask about the same mutable list. The driver
    // rejects unlisted storage but accepts the image we actually create.
    assert(im && im->usage == (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | sample));
    assert(listed_calls == 6 && dense_calls == 1 && !legacy_calls);
    vka_imem_free(&im->m);
    free(im);
    reserved = 0;
    tex_t large = sparse_array(NVN_FORMAT_BPTC_UFLOAT, 8192, 68, 12, 1);
    assert(!try_image(large, 1, &why) && why == 1 && request == UINT64_MAX && !reserved && !destroyed);
    im = try_image(sparse_array(NVN_FORMAT_RGBA_ASTC_8x8, 8192, 68, 12, 1), 1, &why);
    assert(im && reserved == 1);
    free(im);
    tex_t half = sparse_array(NVN_FORMAT_BPTC_UFLOAT, 4096, 68, 11, 1);
    im = try_image(half, 1, &why);
    assert(im && reserved == 2);
    free(im);
    actual = limit + 1;
    assert(!try_image(half, 1, &why) && why == 1 && destroyed == 1 && reserved == 2);
    vk.vkGetPhysicalDeviceImageFormatProperties2 = NULL;
    assert(!try_image(gpu, 1, &why) && why == 3 && legacy_calls == 1);
    actual = 65536;
    im = try_image(gpu, 0, &why);
    assert(im && im->usage == (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | sample) && legacy_calls == 3);
    vka_imem_free(&im->m);
    free(im);
}
static void sparse_floor(void) {
    sparse_setup();
    tex_t t = sparse_array(NVN_FORMAT_BPTC_UFLOAT, 8192, 68, 12, 1);
    vka_fmt f;
    assert(vka_fmt_of(t.d.format, &f));
    assert(dense_floor(&t.d, &t.L, 0) == 3);
    transient = 1;
    vka_img *im = img_create(&t, &f, 0);
    // A dense cap after a temporary refusal must not make every finer level permanent.
    assert(im && im->base == 3 && !im->dcap && !im->bneed);
    vka_imem_free(&im->m);
    free(im);
    transient = 0;
    im = img_create(&t, &f, 0);
    assert(im && im->base == 1 && im->bfloor == 1 && im->bneed == UINT64_MAX);
    free(im);
}

static int replacements;
static void replacement_copy(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout layout,
                             uint32_t n, const VkBufferImageCopy *r) {
    assert(cb && src && dst && n == 1 && r->imageExtent.width == 16 && staging[0] == 0x5a);
    replacements++;
}
static void replace_slot(const char *scenario) {
    int defer = strcmp(scenario, "ready") != 0;
    sparse_setup();
    dense_pool = 1;
    test_pool_flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED;
    set_number("DM_VK_TEX_WILLNEED", 0);
    vk.vkGetPhysicalDeviceImageFormatProperties = format_dense;
    vk.vkCreateImageView = pool_view;
    vk.vkUpdateDescriptorSets = pool_update;
    vk.vkCmdCopyBufferToImage = replacement_copy;
    allow_scratch = 1;
    block_size = 4096;
    done = 15;
    // A prior pool read parked on a later fence, or a part still in flight.
    prep = !strcmp(scenario, "in_flight") ? 17 : 16;
    fence = !strcmp(scenario, "parked") ? 17 : 15;
    vka_tex_pfb_draw();
    fence = 18;   // last reservation + 1 during worker prepare
    treg_ent entries[3] = {0};
    g_treg = entries;
    g_ntreg = g_ntex_slots = 3;
    g_pfb_st = pool_state;
    g_tdflag = registration_dirty;
    g_set = (VkDescriptorSet)1;
    g_null_view = (VkImageView)1;
    tex_t t = {.mem = chain, .pool = &test_pool, .serial = 12,
               .d = {.target = NVN_TEXTURE_TARGET_2D, .width = 16, .height = 16, .depth = 1,
                     .samples = 1, .levels = 1, .format = NVN_FORMAT_RGBA8}};
    nvn_tex_layout(&t.d, &t.L);
    memset(chain, 0x5a, t.L.size);
    vka_img *old = &slot_image[1];
    *old = (vka_img){.serial = 11, .d = t.d, .pool = &test_pool, .pgen = pool_generation};
    assert(vka_fmt_of(t.d.format, &old->f));
    assert(vksm_put(&g_smap, old->serial, old));
    vkps_put(&g_sv[0], 1, (VkImageView)10, old->serial, NULL);
    entries[1] = (treg_ent){.pgen = pool_generation, .t = t};
    if (!strcmp(scenario, "existing")) assert(vka_tex_get(&t, vka_rp_cb()));   // already made in a different part
    pool_state[1] = PFB_WANT;
    dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, 1);
    vka_tex_prepare(vka_rp_cb());
    assert(replacements == 1 && map_get(12) && map_get(12)->im->first_fence == 18);
    assert(updates == !defer && vkps_serial(&g_sv[0], 1) == (defer ? 11 : 12));
    assert(g_ntd == defer);
    if (defer) {
        done = 18;
        prep = 19;
        fence = 20;
        vka_tex_prepare(vka_rp_cb());
        assert(!g_ntd && replacements == 1 && updates == 1 && vkps_serial(&g_sv[0], 1) == 12);
    }
}

static void sparse_policy(void) {
    test_pool_flags = UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    for (int i = 0; i < 2; i++) {
        storage[0] = i;
        assert(mode(1, 1, NVN_TEXTURE_FLAGS_SPARSE) == ST_TRACK);
    }
    test_pool_flags |= NVN_MEMORY_POOL_FLAGS_VIRTUAL;
    assert(mode(1, 1, NVN_TEXTURE_FLAGS_SPARSE) != ST_TRACK);
    sparse_device = 1;
    assert(mode(1, 1, NVN_TEXTURE_FLAGS_SPARSE) == ST_SPARSE);

    // Strong caps sampled arrays but leaves GPU writes in residency tiles.
    tex_t t = {.mem = storage, .pool = &test_pool,
               .d = {.flags = NVN_TEXTURE_FLAGS_SPARSE, .format = NVN_FORMAT_RGBA8,
                     .target = NVN_TEXTURE_TARGET_2D_ARRAY, .width = 4096, .height = 4096,
                     .depth = 4, .levels = 10, .samples = 1}};
    vka_fmt fmt;
    assert(vka_fmt_of(t.d.format, &fmt));
    nvn_tex_layout(&t.d, &t.L);
    tex_t g = t;
    g.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;
    g.d.target = NVN_TEXTURE_TARGET_2D;
    g.d.depth = 1;
    nvn_tex_layout(&g.d, &g.L);
    for (int saver = 0; saver <= 2; saver++) {
        set_number("DM_VK_RAM_SAVER", saver);
        assert(res_candidate(&t, &fmt, 0) == (saver < 2));
        assert(res_candidate(&g, &fmt, 0));
    }
    set_number("DM_VK_SPARSE_DENSE_MB", 0);
    assert(res_candidate(&t, &fmt, 0));
}
