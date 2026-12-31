// Record commands emitted for a full nine-level minimal-layout RG8 chain.
static uint8_t chain[0x34600];
static unsigned dispatches, checks, readbacks, copies_of_mask, written_ranges;
static uint64_t last_range, last_size;
void vka_tbuf_wrote(uint64_t addr, uint64_t n) {
    written_ranges++;
    last_range = addr;
    last_size = n;
}
static VkResult make_pool(VkDevice dev, const VkDescriptorPoolCreateInfo *ci,
                          const VkAllocationCallbacks *alloc, VkDescriptorPool *out) {
    assert(ci->maxSets && ci->poolSizeCount);
    *out = (VkDescriptorPool)1;
    return VK_SUCCESS;
}
static VkResult allocate_set(VkDevice dev, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out) {
    assert(ai->descriptorSetCount == 1 && ai->pSetLayouts[0] == mip_dsl);
    *out = (VkDescriptorSet)1;
    return VK_SUCCESS;
}
static void update_set(VkDevice dev, uint32_t n, const VkWriteDescriptorSet *writes,
                       uint32_t m, const VkCopyDescriptorSet *copies) {
    assert(n == 2 && !m);
    for (unsigned i = 0; i < n; i++) {
        const VkWriteDescriptorSet *w = &writes[i];
        assert(w->dstBinding == i && w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        assert(w->descriptorCount == 1 && w->dstSet == (VkDescriptorSet)1);
        assert(w->pBufferInfo->buffer == (VkBuffer)(uintptr_t)(1 + i));
        assert(w->pBufferInfo->range == sizeof chain + (i ? 0 : 8 * checks));
    }
}
static void readback(VkCommandBuffer cb, VkImage img, VkImageLayout layout, VkBuffer buf,
                     uint32_t n, const VkBufferImageCopy *regions) {
    assert(cb == vka_rp_cb() && img == (VkImage)1 && buf == (VkBuffer)1);
    assert(layout == VK_IMAGE_LAYOUT_GENERAL && n == 9);
    for (unsigned i = 0; i < n; i++) {
        assert(regions[i].imageSubresource.mipLevel == i);
        assert(regions[i].imageExtent.width == (260u >> i) && regions[i].imageExtent.height == (260u >> i));
        assert(regions[i].bufferOffset < sizeof chain);
    }
    readbacks++;
}
static void read_mask(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy *regions) {
    assert(checks == 1 && src == (VkBuffer)3 && dst == (VkBuffer)1);
    assert(n == 1 && regions->dstOffset == sizeof chain && regions->size == 4);
    copies_of_mask++;
}
static void bind_mip(VkCommandBuffer cb, VkPipelineBindPoint point, VkPipeline pipeline) {
    assert(point == VK_PIPELINE_BIND_POINT_COMPUTE && pipeline == mip_pipe);
}
static void bind_set(VkCommandBuffer cb, VkPipelineBindPoint point, VkPipelineLayout layout,
                     uint32_t first, uint32_t n, const VkDescriptorSet *sets,
                     uint32_t dynamic_count, const uint32_t *offsets) {
    assert(point == VK_PIPELINE_BIND_POINT_COMPUTE && layout == mip_layout);
    assert(!first && n == 1 && sets[0] == (VkDescriptorSet)1);
}
static void mip_push(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages,
                     uint32_t off, uint32_t n, const void *data) {
    const mip_params *p = data;
    assert(!off && n == sizeof *p && layout == mip_layout);
    assert(p->w == 260 && p->h == 260 && p->levels == 9 && p->bpb == 2);
    assert(p->checks == checks && p->check_base == sizeof chain / 4);
}
static void dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    assert(x && y == 1 && z == 1 && readbacks == dispatches + 1);
    dispatches++;
}
static vka_img publishing_image(uintptr_t destination) {
    test_pool_flags = NVN_MEMORY_POOL_FLAGS_CPU_CACHED;
    mip_dsl = (VkDescriptorSetLayout)1;
    mip_layout = (VkPipelineLayout)1;
    mip_pipe = (VkPipeline)1;
    V.sb_align = 4;
    V.ub_join = 1;
    vk.vkCreateDescriptorPool = make_pool;
    vk.vkAllocateDescriptorSets = allocate_set;
    vk.vkUpdateDescriptorSets = update_set;
    vk.vkCmdCopyImageToBuffer = readback;
    vk.vkCmdCopyBuffer = read_mask;
    vk.vkCmdBindPipeline = bind_mip;
    vk.vkCmdBindDescriptorSets = bind_set;
    vk.vkCmdPushConstants = mip_push;
    vk.vkCmdDispatch = dispatch;
    allow_scratch = 1;
    addressable = destination;
    addressable_bytes = sizeof chain;
    vka_img im = producer(chain);
    im.img = (VkImage)1;
    im.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    im.refs = 1;
    return im;
}

static void publish_draw(void) {
    vka_img im = publishing_image((uintptr_t)chain);
    im.edged = 2;
    im.gpu_first = 0;
    vka_img *live[] = {&im};
    g_live = live;
    g_nlive = 1;

    fence = 101;
    g_wb_mips = 1;
    vka_tex_writeback(vka_rp_cb(), 101);  // bound but never drawn
    assert(!addr_queries && !g_wb_mips);
    vka_img_drawn(&im);
    fence = 102;
    g_wb_mips = 1;
    vka_tex_writeback(vka_rp_cb(), 101);
    assert(addr_queries == 1 && im.wb_fence == 101 && im.last_fence == 101 && !im.edged);
    vka_img_drawn(&im);
    assert(im.gpu_first == 101 && im.gpu_last == 102);
    fence = 103;
    // A pending write bitmap covers this range. The second dispatch must consult it.
    gml_log log = {.s.buf = (VkBuffer)3};
    log.map = calloc(1, sizeof *log.map + sizeof *log.map->ranges);
    assert(log.map);
    log.map->count = 1;
    log.map->ranges[0][0] = (uintptr_t)chain;
    log.map->ranges[0][1] = (uintptr_t)chain + sizeof chain;
    g_gml_pending = &log;
    checks = 1;
    g_wb_mips = 1;
    vka_tex_writeback(vka_rp_cb(), 102);
    assert(addr_queries == 2 && im.wb_fence == 102 && copies_of_mask == 1);
    g_wb_mips = 1;
    vka_tex_writeback(vka_rp_cb(), 103);
    vka_img_drawn(&im);
    test_dirty = 1; g_wb_mips = 1; vka_tex_writeback(vka_rp_cb(), 103);
    test_dirty = 0; im.pdead = 1; g_wb_mips = 1; vka_tex_writeback(vka_rp_cb(), 103);
    im.pdead = 0; im.refs = 0; g_wb_mips = 1; vka_tex_writeback(vka_rp_cb(), 103);
    assert(addr_queries == 2 && im.wb_fence == 102);
    im.refs = 1; fail_scratch = 1; g_wb_mips = 1; vka_tex_writeback(vka_rp_cb(), 103);
    assert(addr_queries == 3 && im.wb_fence == 102 && dispatches == 2);
    assert(g_ngw == 2 && g_gw[1].seq == im.gw_seen && g_gw[1].kind == GW_OPAQUE);
    assert(!g_gw[0].value && g_gw[1].value);
    assert(g_gw[1].lo == (uintptr_t)chain && g_gw[1].hi - g_gw[1].lo == sizeof chain && !g_gw[1].fence);
    assert(g_ub_write_epoch == 2 && written_ranges == 2);
    assert(last_range == (uintptr_t)chain && last_size == sizeof chain);
    free(log.map);
    free(g_gw);
}

static void mip_copy(void) {
    block_size = 4096;
    uintptr_t a = (uintptr_t)chain, dst = a + 2 * sizeof chain;
    vka_img image = publishing_image(dst);
    live_add(&image);
    VkCommandBuffer cb = vka_rp_cb();
    vka_tex_gw_copy(cb, a - sizeof chain, dst, sizeof chain);
    vka_tex_gw_copy(cb, a, dst, sizeof chain - 512);
    vka_tex_gw_copy(cb, a, a + 4096, sizeof chain);
    assert(!dispatches && g_ngw == 3);
    vka_tex_gw_opaque(a, 1);
    image.gw_seen = g_gw[g_ngw - 1].seq;
    vka_tex_gw_opaque(a + sizeof chain, 16);
    vka_tex_gw_commit(10);
    done = 10;
    vka_tex_prepare(cb);
    assert(!g_ngw && image.mip_pgen);
    vka_tex_gw_copy(cb, a, dst, sizeof chain);
    assert(dispatches == 1 && g_ngw == 1 && g_gw[0].data);
    vka_tex_gw_opaque(a + sizeof chain - 1, 17);
    vka_tex_gw_commit(11);
    done = 11;
    vka_tex_prepare(cb);
    assert(!g_ngw && image.gpu_owned && !image.mip_pgen);
    vka_tex_gw_copy(cb, a, dst, sizeof chain);
    assert(dispatches == 1 && g_ngw == 1 && !g_gw[0].data);
    live_del(&image);
    free(g_gw);
}

static int loads[5];
static void reload_copy(VkCommandBuffer cb, VkBuffer buf, VkImage image, VkImageLayout layout,
                        uint32_t n, const VkBufferImageCopy *regions) {
    assert(cb == vka_rp_cb() && (uintptr_t)image > 0 && (uintptr_t)image < 5);
    assert(n == 1 && regions->imageExtent.width == 8 && regions->imageExtent.height == 1);
    loads[(uintptr_t)image]++;
}
static vka_img linear_view(uintptr_t id, uint8_t *mem, unsigned w) {
    return (vka_img){
        .img = (VkImage)id, .serial = id, .mem = mem, .span = mem, .refs = 1,
        .d = {.flags = NVN_TEXTURE_FLAGS_LINEAR, .target = NVN_TEXTURE_TARGET_2D,
              .format = 13, .width = w, .height = 1, .levels = 1, .stride = 2 * w},
        .L = {.size = 2 * w, .bpb = 2}, .f = {.bw = 1, .bh = 1, .bpb = 2},
        .w = w, .h = 1, .layers = 1, .depth = 1, .samples = 1, .levels = 1,
        .inited = 1, .track = 1, .from_mem = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
    };
}
static void refresh_views(int keep_sorted, int no_index) {
    block_size = 4096;
    set_number("DM_VK_GW_SORT_KEEP", keep_sorted);
    allow_scratch = 1;
    vk.vkCmdCopyBufferToImage = reload_copy;
    uint8_t mem[128] = {0};
    vka_img writer = linear_view(1, mem, 32);
    writer.mip_pgen = 8;
    writer.gpu_owned = 1;
    vka_img older = linear_view(2, mem + 32, 8);
    vka_img current = linear_view(3, mem + 32, 8);
    vka_img neighbor = linear_view(4, mem + 64, 8);
    live_add(&writer);
    mip_published(&writer);
    vka_tex_gw_commit(11);
    current.gw_seen = writer.gw_seen;
    live_add(&older);
    live_add(&current);
    live_add(&neighbor);
    fail_room_allocation = no_index;
    done = 10;
    vka_tex_prepare(vka_rp_cb());
    assert(g_ngw == 1 && !loads[2] && writer.mip_pgen == 8);
    done = 11;
    vka_tex_prepare(vka_rp_cb());
    if (no_index) assert(!g_bycap);
    fail_room_allocation = 0;
    vka_tex_prepare(vka_rp_cb());
    assert(!g_ngw && loads[2] == 1 && !loads[3] && !loads[4]);
    assert(writer.mip_pgen == 8 && !loads[1]);
    // A second writer to the same memory supersedes the producer.
    vka_img other = linear_view(5, mem, 32);
    mip_published(&other);
    vka_tex_gw_commit(12);
    vka_tex_prepare(vka_rp_cb());
    assert(g_ngw == 1 && writer.mip_pgen == 8);
    done = 12;
    vka_tex_prepare(vka_rp_cb());
    assert(!g_ngw && !writer.mip_pgen && !loads[1] && loads[2] == 2);
    assert(loads[3] == 1 && !loads[4]);
    free(g_gw);
}

// Keep a failed search distinguishable from a successful allocation.
static VkResult refuse_new_image(VkDevice dev, const VkImageCreateInfo *ci,
                                 const VkAllocationCallbacks *alloc, VkImage *out) {
    assert(ci->extent.width == 260 && ci->extent.height == 260);
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
}
static void reject_published(void) {
    block_size = 4096;
    set_number("DM_VK_TEX_WILLNEED", 0);
    vk.vkCreateImage = refuse_new_image;
    fence = 20;
    vka_img old = producer(chain);
    old.serial = 10;
    old.wb_fence = 17;
    assert(vka_fmt_of(old.d.format, &old.f));
    tex_t t = {.serial=11, .mem=chain, .pool=&test_pool, .d=old.d, .L=old.L};
    live_add(&old);
    assert(park_add(&old));
    assert(vka_tex_get(&t, vka_rp_cb()) == &old && old.refs == 1);
    test_dirty = 1;
    t.serial++;
    assert(vka_tex_get(&t, vka_rp_cb()) == &old && old.refs == 2);
    map_del(11);
    map_del(12);
    old.refs = 0;
    assert(park_add(&old));

    t.serial++;
    static uint8_t unrelated[sizeof chain];
    t.mem = unrelated;
    assert(!vka_tex_get(&t, vka_rp_cb()) && gpu_image_over(chain));
    t.serial++;
    t.mem = chain;
    old.wb_fence = 0;
    t.has_layout = 1;  // new package data, but the parked image never published
    assert(!vka_tex_get(&t, vka_rp_cb()) && gpu_image_over(chain));
    t.serial++;
    t.has_layout = 0;
    old.wb_fence = 17;
    expect_retire = &old;
    assert(!vka_tex_get(&t, vka_rp_cb()));
    assert(!expect_retire && retired_at == 21 && !gpu_image_over(chain) && g_park_reused == 1);

    // Dropping the map restarts the live search, including any remaining reader.
    vka_img other = old;
    other.last_fence = 25;
    vka_img reader = old;
    reader.serial = 20;
    reader.gpu_owned = reader.mip_pgen = reader.wb_fence = 0;
    reader.refs = 1;
    live_add(&other);
    assert(park_add(&other));
    live_add(&reader);
    expect_retire = &other;
    t.serial++;
    assert(vka_tex_get(&t, vka_rp_cb()) == &reader && g_park_reused == 2);
    assert(!expect_retire && retired_at == 25 && !gpu_image_over(chain));
}
