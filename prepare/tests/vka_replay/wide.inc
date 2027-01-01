static VkImageUsageFlags usage;
static int created;
static VkResult wide_create(VkDevice dev, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *alloc, VkImageView *out) {
    const VkImageViewUsageCreateInfo *vu = ci->pNext;
    usage = vu ? vu->usage : 0;
    *out = (VkImageView)(uintptr_t)++created;
    return VK_SUCCESS;
}
static void wide_test(const char *dir) {
    assert(setenv("DM_TEMP", dir, 1) == 0);
    vk.vkCreateImageView = wide_create;
    static treg_ent table[2];
    g_treg = table;
    g_ntreg = 2;
    table[1].t.serial = 1;
    table[1].t.d.format = NVN_FORMAT_RG32UI;
    VkFormat own = VK_FORMAT_R32G32_UINT, wide = VK_FORMAT_R64_UINT, list[VKFL_MAX];
    vka_img im = {.f = {.vk=own, .view=own, .kind=1, .bpb=8, .bw=1, .bh=1}, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
                  .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    assert(vksm_put(&g_smap, 1, &im));
    uint8_t dim = 1 | DMSH_VK_DIM_UINT | DMSH_VK_DIM_SINT;
    assert(!tex_id_pending(1, dim, 0));
    assert(!vl_pair_ok(own, wide));
    // Without the atomic the image is bound as the two words it is, which needs no other view format
    vka_wide_locked = 1;
    assert(wide_format() == own && !tex_id_pending(1, dim, 0) && !img_view_learn_fmt(wide_format(), &im));
    vka_wide_locked = 0;
    assert(!wide_format());
    V.image_atomic64 = 1;
    assert(tex_id_pending(1, dim, 0));
    assert(!vka_tex_id_pending(1) && !tex_id_pending(1, 1 | DMSH_VK_DIM_UINT, 0));
    assert(tex_id_pending(1, 1 | DMSH_VK_DIM_SINT, 0));   // R32G32_SINT is absent too
    im.f.bpb = 4;
    assert(!tex_id_pending(1, dim, 0));
    im.f.bpb = 8;
    assert(!vl_pair_ok(VK_FORMAT_R32_UINT, wide));
    assert(!vl_pair_ok(VK_FORMAT_D32_SFLOAT_S8_UINT, wide));
    assert(!vl_pair_ok(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, wide));
    assert(img_view_learn_fmt(wide, &im) == wide);
    assert(!vl_formats(own, 128, 32, 0, list, VKFL_MAX));
    assert(vl_formats(own, 128, 32, 1, list, VKFL_MAX) == 1 && list[0] == wide);
    im.fl.x[im.fl.nx++] = list[0];
    assert(img_lists(&im, wide) && !img_view_learn_fmt(wide, &im));
    assert(!tex_id_pending(1, dim, 0));
    VkComponentMapping swizzle = {0};
    VkImageView view;
    VkImageUsageFlags actual;
    assert(!image_create_view(&im, wide, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, &swizzle, &view, &actual));
    assert(usage == VK_IMAGE_USAGE_STORAGE_BIT && actual == usage);
    // This device reports sampling and storage only. The image's attachment
    // usage would be invalid on either view, including a cached view.
    view = image_view(&im, own, VK_IMAGE_VIEW_TYPE_2D, im.aspect, 0, 1, 0, 1, NULL, NULL, VK_IMAGE_USAGE_SAMPLED_BIT);
    assert(view && usage == (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT));
    assert(!vka_attachment_view(&im, &own, 1, 0, 0, 1) && own == VK_FORMAT_R32G32_UINT);
    assert(image_view(&im, own, VK_IMAGE_VIEW_TYPE_2D, im.aspect, 0, 1, 0, 1, NULL, NULL, VK_IMAGE_USAGE_STORAGE_BIT) == view);
    assert(created == 2);
    free(im.views); im.views = NULL;
    // A target whose list lacks the asked format is drawn in its own one,
    // and the pass declares that. Another kind of number may not stand in.
    vka_img rg = {.f = {.vk=VK_FORMAT_R8G8_UNORM, .view=VK_FORMAT_R8G8_UNORM, .bpb=2, .bw=1, .bh=1}, .aspect = im.aspect, .usage = im.usage};
    VkFormat asked = VK_FORMAT_R8G8_SNORM;
    assert(vka_attachment_view(&rg, &asked, 0, 0, 0, 1) && asked == VK_FORMAT_R8G8_UNORM);
    asked = VK_FORMAT_R8G8_UINT;
    assert(!vka_attachment_view(&rg, &asked, 1, 0, 0, 1) && asked == VK_FORMAT_R8G8_UINT);
    free(rg.views);
    g_vl_loaded = g_nvl = 0;
    assert(vl_formats(own, 64, 16, 1, list, VKFL_MAX) == 1 && list[0] == wide);
    g_vl_loaded = g_nvl = V.image_atomic64 = 0;
    assert(!vl_formats(own, 64, 16, 1, list, VKFL_MAX));  // driver changed
    // Storage use itself and a sampled view the format list lacks both need a copy outside the pass.
    vka_img plain = {.f = {.vk=own, .view=own, .kind=1, .bpb=8, .bw=1, .bh=1}, .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .usage = VK_IMAGE_USAGE_SAMPLED_BIT, .w = 64, .h = 16};
    map_get(1)->im = &plain;
    assert(!tex_id_pending(1, 1 | DMSH_VK_DIM_UINT, 1));
    VkFormat wanted = VK_FORMAT_R16G16B16A16_SFLOAT;
    table[1].has_v = table[1].v.set_format = 1;
    table[1].v.format = NVN_FORMAT_RGBA16F;
    assert(sampled_format(&table[1], &plain, 1) == wanted);
    assert(tex_id_pending(1, 1, 0) && !plain.no_view);
    plain.holds = 1; assert(!tex_id_pending(1, 1, 1)); plain.holds = 0;
    for (int i = 0; i < VIEW_TRIES; i++) assert(tex_id_pending(1, 1, 1));
    assert(!tex_id_pending(1, 1, 1));
    plain.no_view = 0; plain.fl.x[plain.fl.nx++] = wanted;
    assert(!tex_id_pending(1, 1, 1) && !plain.no_view);

    // A shader that reads or writes a packed colour texture's texels as whole words: the image is remade with that view, before the pass and a bounded number of times
    VkFormat packed = VK_FORMAT_A2B10G10R10_UNORM_PACK32, words = VK_FORMAT_R32_UINT;
    vka_img colour = {.f = {.vk=packed, .view=packed, .bpb=4, .bw=1, .bh=1}, .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .usage = VK_IMAGE_USAGE_SAMPLED_BIT, .w = 64, .h = 16};
    map_get(1)->im = &colour;
    colour.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    table[1].v.format = NVN_FORMAT_RGB10A2;
    assert(!tex_id_pending(1, 1, 0));
    colour.holds = 1; assert(tex_id_pending(1, 1 | DMSH_VK_DIM_UINT, 0)); colour.holds = 0;
    colour.no_view = 0;
    for (int i = 0; i < VIEW_TRIES; i++) assert(tex_id_pending(1, 1 | DMSH_VK_DIM_UINT, 0));
    assert(!tex_id_pending(1, 1 | DMSH_VK_DIM_UINT, 0));
    assert(img_view_learn_fmt(words, &colour) == words);
    assert(vl_formats(packed, 64, 16, 1, list, VKFL_MAX) == 1 && list[0] == words);
    colour.no_view = 0; colour.fl.x[colour.fl.nx++] = words;
    assert(!tex_id_pending(1, 1 | DMSH_VK_DIM_UINT, 0) && !colour.no_view);
    vka_fmt rgba8 = {.bpb=4, .bw=1, .bh=1}, half4 = {.bpb=8, .bw=1, .bh=1}, block = {.bpb=8, .bw=4, .bh=4};
    assert(raw_words(&rgba8, 1) == words && raw_words(&rgba8, 2) == VK_FORMAT_R32_SINT);
    assert(raw_words(&half4, 1) == VK_FORMAT_R32G32_UINT && !raw_words(&block, 1));
    // A typed image view needs its own format in the image list even when
    // storage itself was enabled from creation. The copy must precede rendering.
    vka_img typed = {.f = {.vk=VK_FORMAT_R8G8B8A8_UNORM, .view=VK_FORMAT_R8G8B8A8_UNORM, .bpb=4, .bw=1, .bh=1},
                     .aspect=VK_IMAGE_ASPECT_COLOR_BIT, .usage=VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, .w=32, .h=32};
    map_get(1)->im = &typed;
    table[1].t.d.format = NVN_FORMAT_RGBA8;
    table[1].v.format = NVN_FORMAT_R32UI;
    assert(vka_tex_id_pending_rec(1, 1 | DMSH_VK_DIM_UINT, 0));
    typed.fl.x[typed.fl.nx++] = VK_FORMAT_R32_UINT;
    assert(!vka_tex_id_pending_rec(1, 1 | DMSH_VK_DIM_UINT, 0));
    table[1].v.format = NVN_FORMAT_R32F;
    assert(vka_tex_id_pending_rec(1, 1, 0));
    typed.fl.x[typed.fl.nx++] = VK_FORMAT_R32_SFLOAT;
    assert(!vka_tex_id_pending_rec(1, 1, 0));

    // The same ID and dimension as a cached sampled view. Sampling uses
    // four integer channels, storage needs one raw word.
    static _Atomic uint32_t versions[2];
    g_tver = versions;
    table[1].has_v = 0;
    typed.fl = (vkfl){.x = {VK_FORMAT_R8G8B8A8_UINT}, .nx = 1};
    uint8_t uint2d = 1 | DMSH_VK_DIM_UINT;
    vksm_stamp stamp = vksm_stamp_of(g_map_epochs, 1);
    vmemo *m = vm_slot(1, uint2d);
    *m = (vmemo){.id=1, .dim=uint2d, .gen=g_tgen, .im=&typed, .fmt=typed.fl.x[0], .bucket=stamp.bucket, .epoch=stamp.value};
    assert(vm_hit(m, 1, uint2d) && !vka_tex_id_pending_rec(1, uint2d, 1));
    assert(vka_tex_id_pending_rec(1, uint2d, 0));
    typed.fl.x[typed.fl.nx++] = VK_FORMAT_R32_UINT;
    assert(!vka_tex_id_pending_rec(1, uint2d, 0));

    // The format was learned earlier for sampling. The parent cannot have
    // storage usage on its own, only through that listed integer view.
    vka_img shared = {.f = {.vk=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, .view=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, .bpb=4, .bw=1, .bh=1},
                      .usage=VK_IMAGE_USAGE_SAMPLED_BIT, .aspect=VK_IMAGE_ASPECT_COLOR_BIT,
                      .fl={.x={VK_FORMAT_R32_UINT},.nx=1}};
    map_get(1)->im = &shared;
    table[1].t.d.format = NVN_FORMAT_RGB9E5F;
    table[1].has_v = 1;
    table[1].v.format = NVN_FORMAT_R32UI;
    assert(!storage_able(&shared, VK_FORMAT_UNDEFINED) && storage_able(&shared, words));
    assert(img_view_learn_fmt(words, &shared) == words);
    assert(vka_tex_id_pending_rec(1, uint2d, 0));
    shared.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    assert(!img_view_learn_fmt(words, &shared) && !vka_tex_id_pending_rec(1, uint2d, 0));
}
