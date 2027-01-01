// Submit a nine-level RG8 image through the real render target binding and
// writeback paths. The device stores the recorded uploads in guest layout.
void bind_published(vka_img *im, tex_t *t);
static uint8_t painted[sizeof chain];
static vka_img *paint_target;
static unsigned paint_uploads, write_during_upload;

static VkResult paint_view(VkDevice dev, const VkImageViewCreateInfo *ci,
                           const VkAllocationCallbacks *alloc, VkImageView *out) {
    if (ci->image == (VkImage)2 && ci->format == VK_FORMAT_D32_SFLOAT_S8_UINT) { *out = (VkImageView)3; return VK_SUCCESS; }
    assert(ci->image == paint_target->img && (ci->format == paint_target->f.view || ci->format == paint_target->fl.alt));
    *out = (VkImageView)(uintptr_t)(1 + ci->subresourceRange.baseMipLevel);
    return VK_SUCCESS;
}
void draw_repeated_colour(tex_t *t);
static void colour_targets(void (*draw)(tex_t *)) {
    vka_img im = publishing_image((uintptr_t)chain);
    assert(vka_fmt_of(im.d.format, &im.f));
    im.fl.alt = VK_FORMAT_R8G8_UINT;
    im.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    tex_t t = {.serial = 42, .pool = &test_pool, .mem = chain, .d = im.d, .L = im.L};
    paint_target = &im;
    vk.vkCreateImageView = paint_view;
    assert(vksm_put(&g_smap, t.serial, &im));
    draw(&t);
    map_del(t.serial);
}
// Binding mip 1 alongside level zero limits the draw pass to 130 square.
// Record the first row of level zero as each Vulkan clear reaches the driver.
static float first_row[260];
static unsigned clear_width, clear_passes, short_width;
static VkImageAspectFlags pending, replaced;
static void begin_clear(VkCommandBuffer cb, const VkRenderingInfo *info) {
    clear_width = info->renderArea.extent.width;
    assert(clear_width == (info->colorAttachmentCount == 1 && !info->pDepthAttachment ? 260 : 130));
    assert(info->pColorAttachments[0].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
    clear_passes++;
}
static void end_clear(VkCommandBuffer cb) { clear_width = 0; }
static void clear_row(VkCommandBuffer cb, uint32_t n, const VkClearAttachment *a, uint32_t nr, const VkClearRect *r) {
    assert(n == 1 && nr == 1 && a->colorAttachment == 0);
    assert(r->rect.offset.x + r->rect.extent.width <= clear_width && !r->rect.offset.y);
    if (a->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT) {
        assert(a->aspectMask == pending && a->clearValue.depthStencil.stencil == 7 && a->clearValue.depthStencil.depth == 0.25f);
        pending = 0;
        return;
    }
    if (!r->rect.offset.x) short_width = clear_width;
    for (unsigned i = 0; i < r->rect.extent.width; i++) first_row[r->rect.offset.x + i] = a->clearValue.color.float32[0];
}
static void clear_level(VkCommandBuffer cb, VkImage image, VkImageLayout layout, const VkClearColorValue *v,
                        uint32_t n, const VkImageSubresourceRange *r) {
    assert(!clear_width && image == paint_target->img && n == 1 && !r->baseMipLevel && r->levelCount == 1);
    for (unsigned i = 0; i < 260; i++) first_row[i] = v->float32[0];
}
void pass_after_clears(const p_set_rt *, const vka_dstate *);
static void clear_depth_level(VkCommandBuffer cb, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue *v,
                              uint32_t n, const VkImageSubresourceRange *r) {
    assert(!clear_width && image == (VkImage)2 && n == 1 && r->aspectMask == replaced);
    replaced = 0;
}
static void depth_clear_order(tex_t *t) {
    vka_img ds = publishing_image((uintptr_t)painted);
    ds.img = (VkImage)2;
    ds.d.format = 0x36;
    ds.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    ds.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    assert(vka_fmt_of(ds.d.format, &ds.f));
    tex_t z = {.serial = 43, .pool = &test_pool, .mem = painted, .d = ds.d, .L = ds.L};
    assert(vksm_put(&g_smap, z.serial, &ds));
    vk.vkCmdClearDepthStencilImage = clear_depth_level;
    S.rt.depth = &z;
    for (int depth = 0; depth < 2; depth++) {
        replaced = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
        pending = ds.aspect & ~replaced;
        S.sc = (p_scissor){0, 0, 120, 80};
        clear_ds(&(p_clear_ds){0.25f, 1, 7, 255});
        S.sc = (p_scissor){0, 0, 260, 260};
        clear_ds(&(p_clear_ds){0.75f, depth, 3, depth ? 0 : 255});
        pass_after_clears(&S.rt, &S.d);
        assert(!pending && !replaced);
    }
    map_del(z.serial);
}
static void clear_targets(tex_t *t) {
    S.has_rt = S.has_sc = 1;
    S.rt = (p_set_rt){.n = 2, .color = {t, t}, .has_cview = {0, 1}};
    S.rt.cview[1] = (view_t){.set_levels = 1, .base_level = 1, .nlevels = 1};
    g_cb = vka_rp_cb();
    vka_draw_cb_switch(g_cb);
    vka_draw_force(1);
    vk.vkCmdBeginRendering = begin_clear;
    vk.vkCmdEndRendering = end_clear;
    vk.vkCmdClearAttachments = clear_row;
    vk.vkCmdClearColorImage = clear_level;
}
static void draw_clear_order(tex_t *t) {
    clear_targets(t);
    for (unsigned x = 0; x <= 160; x += 80) {
        memset(first_row, 0, sizeof first_row);
        short_width = clear_passes = 0;
        S.sc = (p_scissor){0, 0, 120, 80};
        clear_color(&(p_clear_color){0, 15, {0.25f}}, OP_CLEAR_COLOR, 0);
        S.sc = (p_scissor){x, 0, 260 - x, 260};
        clear_color(&(p_clear_color){0, 15, {0.75f}}, OP_CLEAR_COLOR, 0);
        pass_after_clears(&S.rt, &S.d);
        assert(clear_passes == (x ? 2 : 1));
        if (x) assert(short_width == (x < 120 ? 260 : 130));
        for (unsigned i = 0; i < 260; i++) assert(first_row[i] == (i >= x ? 0.75f : i < 120 ? 0.25f : 0));
    }
    depth_clear_order(t);
}
void start_sampling(const p_set_rt *, const vka_dstate *, int);
static void sample_then_clear(tex_t *t) {
    clear_targets(t);
    vka_img ds = publishing_image((uintptr_t)painted);
    ds.img = (VkImage)2;
    ds.d.format = 0x36;
    ds.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    ds.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    paint_target->usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    assert(vka_fmt_of(ds.d.format, &ds.f));
    tex_t z = {.serial = 43, .pool = &test_pool, .mem = painted, .d = ds.d, .L = ds.L};
    assert(vksm_put(&g_smap, z.serial, &ds));
    S.rt.depth = &z;
    S.sc = (p_scissor){0, 0, 96, 80};
    static treg_ent entries[2];
    g_treg = entries;
    g_ntreg = 2;
    for (int depth = 1; depth >= 0; depth--) for (int i = 0; i < 5; i++) {
        // A vertex sample, an ordering barrier, then a scissored clear.
        // Control cases omit ordering, read another mip or clear another aspect.
        int level = i == 2 ? 2 : 0, split = i == 4;
        entries[1] = (treg_ent){.t = depth ? z : *t, .pgen = pool_generation, .has_v = 1,
                                .v = {.set_levels = 1, .base_level = level, .nlevels = 1}};
        clear_passes = 0;
        start_sampling(&S.rt, &S.d, depth);
        assert(view_of(entries+1, depth ? &ds : paint_target, VK_IMAGE_VIEW_TYPE_2D, 0, 0, NULL));
        if (i) assert(vka_rp_game_barrier(i == 1 ? NVN_BARRIER_INVALIDATE_TEXTURE_BIT : NVN_BARRIER_ORDER_PRIMITIVES_BIT));
        if (split) assert(vka_rp_game_barrier(NVN_BARRIER_INVALIDATE_SHADER_BIT));
        uint64_t before = vka_n_bar;
        if (depth || i == 3) {
            pending = i == 3 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
            clear_ds(&(p_clear_ds){0.25f, i != 3, 7, i == 3 ? 255 : 0});
        } else clear_color(&(p_clear_color){0, 15, {0.5f}}, OP_CLEAR_COLOR, 0);
        assert(vka_n_bar == before + split);  // the first pass's full barrier before the clear
        assert(!!clear_width == !split);
        pass_after_clears(&S.rt, &S.d);
        assert(clear_passes == 1 + split && !pending);
    }
    map_del(z.serial);
}
static void paint_copy(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l,
                       uint32_t n, const VkBufferImageCopy *r) {
    unsigned level = r->imageSubresource.mipLevel;
    assert(cb && uses && n == 1 && b == (VkBuffer)1 && i == paint_target->img);
    assert(level < 9 && r->imageSubresource.layerCount == 1 && !r->bufferOffset);
    assert(!nvn_swizzle(&paint_target->d, level, 0, staging, 2 * r->bufferRowLength, painted));
    if (level == 8) {
        paint_uploads++;
        if (write_during_upload) {
            chain[1] = 0xdd;
            generation++;
        }
    }
}
static void paint_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    dispatch(cb, x, y, z);
    memcpy(chain, painted, sizeof chain);
}
static void paint_bind(vka_img *im, tex_t *t) {
    paint_target = im;
    assert(vksm_put(&g_smap, t->serial, im));
    bind_published(im, t);
    map_del(t->serial);
    assert(!uses);
}
static void takeover(unsigned trace) {
    uint64_t original = trace ? 661886 : 546572;
    uint64_t next = trace ? 689696 : 559763;
    done = trace ? 111953 : 97823;
    fence = trace ? 115547 : 99467;
    pool_generation = 2075;
    track_writes = 1;
    generation = 1;
    vka_img im = publishing_image((uintptr_t)chain);
    assert(vka_fmt_of(im.d.format, &im.f));
    nvn_tex_layout(&im.d, &im.L);
    assert(im.L.size == sizeof chain);
    im.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    im.mip_pgen = im.pgen = pool_generation;
    im.serial = original;
    im.gpu_last = im.wb_fence = done;
    live_add(&im);
    tex_t t = {.serial = next, .pool = &test_pool, .mem = chain, .d = im.d, .L = im.L};
    vk.vkCreateImageView = paint_view;
    vk.vkCmdCopyBufferToImage = paint_copy;
    vk.vkCmdDispatch = paint_dispatch;
    memset(staging, 0x55, sizeof staging);
    for (unsigned i = 0; i < im.levels; i++)
        assert(!nvn_swizzle(&im.d, i, 0, staging, 2 * (im.w >> i), painted));
    generation++;
    paint_bind(&im, &t);
    painted[0] = 0x7e;
    vka_img_drawn(&im);
    vka_tex_writeback(vka_rp_cb(), fence);
    assert(chain[0] == 0x7e && !chain[1] && !chain[sizeof chain - 1]);
    assert(paint_uploads == 1 && dispatches == 1 && !uses && im.wb_fence == fence);

    // A bind alone never publishes. A partial redraw preserves CPU edits.
    vka_tex_gw_commit(fence);
    done = fence++;
    t.serial++;
    chain[1] = 0xa4;
    generation++;
    paint_bind(&im, &t);
    vka_tex_writeback(vka_rp_cb(), fence);
    assert(paint_uploads == 2 && dispatches == 1 && painted[1] == 0xa4);
    paint_bind(&im, &t);
    painted[0] = 0x28;
    vka_img_drawn(&im);
    vka_tex_writeback(vka_rp_cb(), fence);
    assert(paint_uploads == 2 && dispatches == 2 && chain[0] == 0x28 && chain[1] == 0xa4);

    vka_tex_gw_commit(fence);
    done = fence++;
    chain[0] = 0xba;
    generation++;
    paint_bind(&im, &t);
    assert(paint_uploads == 2);
#define SKIP(change) do { \
    vka_img copy = im; tex_t other = t; other.serial++; copy.smap_n = 0; change; \
    paint_bind(&copy, &other); assert(paint_uploads == 2 && copy.stamp == im.stamp); \
} while (0)
    generation--;
    SKIP((void)0);
    generation++;
    SKIP(other.mem++);
    SKIP(other.L.size--);
    SKIP(copy.gpu_last++);
    SKIP(copy.wb_fence = 0);
    SKIP(copy.mip_pgen++);
    static pool_t other_pool;
    SKIP(other.pool = &other_pool);
    SKIP(other.serial = original);
    SKIP(other.has_layout = 1);
    SKIP(done--); done++;
    SKIP(pool_generation++); pool_generation--;
    SKIP(pool_busy = 1); pool_busy = 0;
    SKIP(unmapped = 1); unmapped = 0;
    SKIP(g_gml_none = 1); g_gml_none = 0;
    SKIP(g_gw[0].seq = im.gw_seen + 1); g_ngw = 0;
#undef SKIP
    t.serial++;
    write_during_upload = 1;
    paint_bind(&im, &t);
    write_during_upload = 0;
    paint_bind(&im, &t);
    painted[1] = 0xff;
    vka_img_drawn(&im);
    vka_tex_writeback(vka_rp_cb(), fence);
    assert(paint_uploads == 3 && !uses && dispatches == 2 && chain[1] == 0xdd);
}
