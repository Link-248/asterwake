// Submit a nine-level RG8 image through the real render target binding and
// writeback paths. The device stores the recorded uploads in guest layout.
void bind_published(vka_img *im, tex_t *t);
static uint8_t painted[sizeof chain];
static vka_img *paint_target;
static unsigned paint_uploads, write_during_upload;

static VkResult paint_view(VkDevice dev, const VkImageViewCreateInfo *ci,
                           const VkAllocationCallbacks *alloc, VkImageView *out) {
    assert(ci->image == paint_target->img && (ci->format == paint_target->f.view || ci->format == paint_target->fl.alt));
    *out = (VkImageView)(uintptr_t)(1 + ci->subresourceRange.baseMipLevel);
    return VK_SUCCESS;
}
static void repeated_colour(void) {
    void draw_repeated_colour(tex_t *t);
    vka_img im = publishing_image((uintptr_t)chain);
    assert(vka_fmt_of(im.d.format, &im.f));
    im.fl.alt = VK_FORMAT_R8G8_UINT;
    im.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    tex_t t = {.serial = 42, .pool = &test_pool, .mem = chain, .d = im.d, .L = im.L};
    paint_target = &im;
    vk.vkCreateImageView = paint_view;
    assert(vksm_put(&g_smap, t.serial, &im));
    draw_repeated_colour(&t);
    map_del(t.serial);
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
