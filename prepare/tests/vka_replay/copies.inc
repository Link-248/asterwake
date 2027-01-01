// Restore only omitted levels from storage. Preserve the GPU's versions
// of all remaining levels, including the smallest 1-by-1 image.
static unsigned soft_base, soft_step, soft_layers[3];
static void soft_barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                         VkDependencyFlags flags, uint32_t n, const VkMemoryBarrier *mem,
                         uint32_t nb, const VkBufferMemoryBarrier *buf,
                         uint32_t ni, const VkImageMemoryBarrier *img) {
    assert(cb == vka_rp_cb());
    if (!soft_step) {
        assert(ni == 1 && img->image == (VkImage)2 && img->oldLayout == VK_IMAGE_LAYOUT_UNDEFINED);
        assert(img->newLayout == VK_IMAGE_LAYOUT_GENERAL);
    } else {
        assert(n == 1 && (soft_step == 1 || soft_step == 3));
        for (unsigned i = 0; i < soft_base; i++) assert(soft_layers[i] == 3);
    }
    soft_step++;
}
static void soft_upload(VkCommandBuffer cb, VkBuffer buf, VkImage img, VkImageLayout layout,
                        uint32_t n, const VkBufferImageCopy *r) {
    assert(cb == vka_rp_cb() && img == (VkImage)2 && n == 1 && soft_step == 1);
    unsigned level = r->imageSubresource.mipLevel;
    assert(level < soft_base && soft_layers[level] == r->imageSubresource.baseArrayLayer);
    soft_layers[level] += r->imageSubresource.layerCount;
}
static void soft_copy_levels(VkCommandBuffer cb, VkImage src, VkImageLayout a, VkImage dst,
                             VkImageLayout b, unsigned count, const VkImageCopy *r) {
    assert(soft_step == 2 && cb == vka_rp_cb() && src == (VkImage)1 && dst == (VkImage)2);
    assert(a == VK_IMAGE_LAYOUT_GENERAL && b == a && count == 10 - soft_base);
    for (unsigned i = 0; i < count; i++) {
        assert(r[i].srcSubresource.mipLevel == i && r[i].dstSubresource.mipLevel == i + soft_base);
        assert(r[i].srcSubresource.layerCount == 3 && r[i].dstSubresource.layerCount == 3);
        assert(r[i].extent.width == 512u >> (i + soft_base));
        assert(r[i].extent.height == (i + soft_base == 9 ? 1 : 256u >> (i + soft_base)));
        assert(r[i].extent.depth == 1);
    }
    soft_step++;
}
static void soft_copy(void) {
    vk.vkCmdPipelineBarrier = soft_barrier;
    vk.vkCmdCopyBufferToImage = soft_upload;
    vk.vkCmdCopyImage = soft_copy_levels;
    allow_scratch = 1;
    tex_t t = {.d = {.target = NVN_TEXTURE_TARGET_2D_ARRAY, .format = 13,
                     .levels = 10, .width = 512, .height = 256, .depth = 3, .samples = 1}};
    nvn_tex_layout(&t.d, &t.L);
    t.mem = calloc(1, t.L.size);
    assert(t.mem && t.L.size);
    g_gwseq = 7;
    for (soft_base = 1; soft_base <= 3; soft_base++) {
        vka_img full = {.img = (VkImage)2, .levels = 10, .layers = 3, .w = 512, .h = 256, .depth = 1,
                        .d = t.d, .L = t.L, .mem = t.mem, .f = {.bpb = 2, .bw = 1, .bh = 1},
                        .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
        vka_img old = full;
        old.img = (VkImage)1;
        old.base = soft_base;
        old.levels -= soft_base;
        old.w >>= soft_base;
        old.h >>= soft_base;
        old.soft = old.gpu_owned = 1;
        old.gw_seen = 5;
        for (int dst = -1; dst < 5; dst++) {
            // A finalized pool stops hardening after it marks this address.
            // Give each probe a distinct address and inspect the real mark.
            vka_img probe = old;
            probe.mem = t.mem + 8 * soft_base + dst;
            probe.pdead = 1;
            vka_tex_soft_copy(&probe, dst, vka_rp_cb());
            assert(vksoft_has(&g_soft_hard, (uintptr_t)probe.mem) == (dst < (int)soft_base));
            vka_tex_soft_copy(&full, dst, vka_rp_cb());
            assert(!vksoft_has(&g_soft_hard, (uintptr_t)t.mem));
        }
        memset(soft_layers, 0, sizeof soft_layers);
        soft_step = 0;
        fail_scratch = 1;
        assert(!soft_restore(&old, &full, &t, vka_rp_cb()));
        assert(soft_step == 1 && old.gw_seen == 5 && full.levels == 10);
        soft_step = fail_scratch = 0;
        assert(soft_restore(&old, &full, &t, vka_rp_cb()));
        assert(soft_step == 4 && old.gw_seen == 6 && full.levels == 10);
        assert(!uses);
    }
    free(t.mem);
}

static unsigned uploaded_levels;
static int fail_after_level;
static void soft_cpu_copy(VkCommandBuffer cb, VkBuffer buf, VkImage img, VkImageLayout layout,
                          uint32_t n, const VkBufferImageCopy *r) {
    assert(cb == vka_rp_cb() && n == 1 && layout == VK_IMAGE_LAYOUT_GENERAL);
    uploaded_levels |= 1u << r->imageSubresource.mipLevel;
    if (fail_after_level) fail_scratch = 1;
}
static void soft_cpu(void) {
    sparse_setup();
    vk.vkCmdCopyBufferToImage = soft_cpu_copy;
    allow_scratch = 1;
    tex_t t = {.serial = 42, .d = {.target = NVN_TEXTURE_TARGET_2D, .format = NVN_FORMAT_BPTC_UFLOAT,
                                    .levels = 4, .width = 512, .height = 256, .depth = 1, .samples = 1}};
    nvn_tex_layout(&t.d, &t.L);
    vka_fmt f;
    t.mem = calloc(1, t.L.size);
    assert(t.mem && t.L.size && vka_fmt_of(t.d.format, &f));
    for (int track = 0; track <= 1; track++) {
        vka_img *im = img_create(&t, &f, 1), *retired = NULL;
        assert(im && im->base == 1);
        soft_note(im, &t);
        im->track = track;
        im->stamp = 13;
        im->gw_seen = 5;
        g_gwseq = 7;
        VkImage old = im->img;
        uint64_t bytes = g_img_bytes, saved = g_soft_bytes;
        capture_retire = &retired;
        refuse_image = 1;
        assert(!soft_harden(im, vka_rp_cb(), "allocation"));
        assert(!retired && im->img == old && im->soft && g_img_bytes == bytes && g_soft_bytes == saved);
        refuse_image = 0;
        // The fixture marks the pages as absent but keeps its backing buffer readable.
        // A missing temporary copy must never authorize a read from those guest pages.
        uploaded_levels = 0;
        nan_scan = unmapped = 1;
        watch_lo = (uintptr_t)t.mem;
        watch_hi = watch_lo + t.L.size;
        hashed = 0;
        refuse_scratch = t.L.size;
        assert(!soft_harden(im, vka_rp_cb(), "unmapped"));
        assert(retired && retired->img != old && !uploaded_levels && im->img == old && im->soft);
        assert(im->stamp == 13 && im->gw_seen == 5 && g_img_bytes == bytes && g_soft_bytes == saved);
        assert(!hashed);
        watch_lo = watch_hi = 0;
        img_destroy(retired);
        retired = NULL;
        refuse_scratch = 0;
        unmapped = 0;
        for (unsigned partial = 0; partial <= 1; partial++) {
            uploaded_levels = 0;
            fail_scratch = !partial;
            fail_after_level = partial;
            assert(!soft_harden(im, vka_rp_cb(), "copy"));
            assert(retired && retired->img != old && im->img == old && im->soft && im->base == 1);
            assert(uploaded_levels == partial && im->stamp == 13 && im->gw_seen == 5);
            assert(g_img_bytes == bytes && g_soft_n == 1 && g_soft_bytes == saved);
            img_destroy(retired);
            retired = NULL;
        }
        uploaded_levels = 0;
        fail_after_level = fail_scratch = 0;
        assert(soft_harden(im, vka_rp_cb(), "retry"));
        assert(retired && retired->img == old && im->img != old && !im->soft && !im->base);
        assert(uploaded_levels == 15 && !g_soft_n && !g_soft_bytes && im->gw_seen == 6);
        assert(!track || im->stamp == generation);
        if (track) {
            assert(im->hash && im->snap);
            unmapped = 1;
            watch_lo = (uintptr_t)t.mem;
            watch_hi = watch_lo + t.L.size;
            hashed = 0;
            vka_img *images[] = {im};
            g_live = images;
            g_nlive = 1;
            watch_scan(VK_NULL_HANDLE);   // skip the unrelated placed-memory device probe
            g_nlive = 0;
            g_live = NULL;
            watch_lo = watch_hi = 0;
            unmapped = 0;
            assert(!hashed);
        }
        nan_scan = 0;
        capture_retire = NULL;
        img_destroy(retired);
        g_img_bytes -= im->bytes;
        img_destroy(im);
    }
    free(t.mem);
}

static VkBufferImageCopy seen[5];
static void region_copy(VkCommandBuffer cb, VkBuffer buf, VkImage dst, VkImageLayout layout,
                        uint32_t n, const VkBufferImageCopy *r) {
    assert(copies < 5 && n == 1 && r->bufferOffset == 16 && layout == VK_IMAGE_LAYOUT_GENERAL);
    seen[copies++] = *r;
}
static void check_region(vka_img *im, uint64_t at, int changed) {
    // The last slice and right edge intersect both snapshots. Destination rows have padding.
    NVNcopyRegion r={2,1,0,3,2,2};
    uint32_t out[22]={0};
    reg_read_end(at,im,1,4,2,&r,(uint8_t*)out,20,44);
    for(int i=0;i<22;i++){
        int j=i%11, x=j%5, y=j/5;
        int expect=changed && y<2 && x<2 ? (i>=11 && !x && !y ? 99 : 1) : 0;
        assert(out[i]==expect);
    }
}
static void region_writes(void) {
    vk.vkCmdCopyBufferToImage = region_copy;
    queued = 3;
    prep = 5;
    fence = 7;
    allow_scratch = 1;
    scratch_offset = 16;
    uint8_t mem[1024] = {0};
    vka_img im={.serial=42,.inited=1,.mem=mem,.refs=1,.gpu_owned=1,.samples=1,.aspect=VK_IMAGE_ASPECT_COLOR_BIT,
                .usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT,.w=16,.h=8,.layers=8,.levels=2,.f={.bpb=4,.bw=1,.bh=1},
                .d={.target=NVN_TEXTURE_TARGET_2D_ARRAY,.format=NVN_FORMAT_RGBA8}};
    tex_t t={.serial=42,.d=im.d,.mem=mem};
    assert(vksm_put(&g_smap, im.serial, &im));
    NVNcopyRegion region={1,0,1,3,3,3}, overlap={2,1,3,1,1,1}, other={2,1,4,1,1,1};
    uint32_t src[60], value=99;
    for(int i=0;i<60;i++)src[i]=1;
    #define write_one() mtl_tex_write_region(&t,1,2,&overlap,(uint8_t*)&value,4,4)
    #define reject(field,bad) do { __typeof__(im.field) old=im.field; im.field=bad; write_one(); im.field=old; assert(!g_nreg_writes); } while(0)
    t.d.flags=NVN_TEXTURE_FLAGS_LINEAR; write_one(); t.d.flags=0; assert(!g_nreg_writes);
    reject(samples,4); reject(half,1); reject(par,&im); reject(nkids,1); reject(vpool,&test_pool); reject(block_writer,1);
    reject(usage,0); reject(f.bw,4); reject(f.bpb,8); reject(serial,43); reject(m.z,1); reject(levels,1); reject(layers,5);
    mtl_tex_write_region(&t,1,2,&region,(uint8_t*)src,20,80);
    write_one();
    mtl_tex_write_region(&t,1,2,&other,(uint8_t*)&value,4,4);
    memset(src,0,sizeof src);
    assert(im.refs==4 && g_nreg_writes==3);
    check_region(&im,reg_read_begin(),1);
    uint64_t crossing=reg_read_begin();
    vka_tex_prepare(vka_rp_cb());
    assert(im.refs==1 && im.gpu_last==5 && copies==3 && vka_n_bar==2 && g_up_bytes==116);
    assert(seen[0].imageSubresource.layerCount==3 && seen[0].imageSubresource.baseArrayLayer==3 && seen[0].imageExtent.depth==1);
    check_region(&im,reg_read_begin(),1);  // recorded, not yet visible on the queue
    queued=5;
    vka_tex_prepare(vka_rp_cb());
    assert(copies==3 && g_reg_sent==3 && g_reg_readers==1);
    check_region(&im,reg_read_begin(),0);  // a newer GPU value must win
    check_region(&im,crossing,1);
    assert(!g_reg_sent && !g_reg_readers && !g_nreg_writes);
    prep=0; fence=8;
    im.d.target=t.d.target=NVN_TEXTURE_TARGET_3D; im.layers=1; im.depth=16;
    mtl_tex_write_region(&t,1,0,&region,(uint8_t*)src,20,80);
    vka_tex_prepare(vka_rp_cb());
    assert(copies==4 && seen[3].imageSubresource.layerCount==1 && seen[3].imageSubresource.baseArrayLayer==0);
    assert(seen[3].imageExtent.depth==3 && seen[3].imageOffset.z==1 && im.gpu_last==8);
    queued=8;
    vka_tex_prepare(vka_rp_cb());
    im.gpu_owned=0;
    mtl_tex_write_region(&t,1,0,&region,(uint8_t*)src,20,80);
    assert(g_nredo==1 && im.cpu_dirty && !g_nreg_writes);  // CPU volume keeps whole-storage refresh
    im.d.target=t.d.target=NVN_TEXTURE_TARGET_2D_ARRAY; im.layers=8;
    write_one();
    im.gpu_owned=1;
    vka_tex_prepare(vka_rp_cb());  // an old storage write does not overwrite a later GPU producer
    write_one(); im.pdead=1; vka_tex_prepare(vka_rp_cb()); im.pdead=0;
    write_one(); fail_scratch=1; vka_tex_prepare(vka_rp_cb()); fail_scratch=0;
    assert(copies==4 && renderer_errors==1 && !g_nredo && !im.cpu_dirty && im.refs==1 && !g_nreg_writes);
    // Even if thousands of edited images disappear before prepare, the surviving edit
    // still has to be examined. A later GPU producer keeps the image.
    live_add(&im);
    fail_room_allocation = 1;
    for (int i = 0; i < 8192; i++) {
        vka_img gone = {.serial = 100 + i};
        redo_add_locked(&gone);
    }
    im.gpu_owned = 0; redo_add_locked(&im); im.gpu_owned = 1;
    fail_room_allocation = 0;
    assert(im.cpu_dirty && g_nredo <= 4096);
    vka_tex_prepare(vka_rp_cb());
    assert(!im.cpu_dirty && !g_nredo && copies == 4);
    live_del(&im);
    fence=10;
    write_one(); expect_retire=&im; map_del(im.serial); unref_locked(&im);
    vka_tex_prepare(vka_rp_cb());
    assert(copies==5 && retired_at==10 && !expect_retire && g_reg_sent==1);
    queued=10; vka_tex_prepare(vka_rp_cb());
    assert(!g_nreg_writes && !g_reg_sent && !g_reg_readers);
    #undef reject
    #undef write_one
    free(g_reg_writes);
}

// A game can reacquire its first window texture before the third present slot
// is reused. A submitted blit still owns the old image until its fence.
static VkImage screen_source;
static void screen_copy(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl,
                        uint32_t n, const VkImageCopy *regions) {
    assert(!vka_rp_is_open());
    assert(cb && src == screen_source && src != dst && n == 1 && regions->extent.width == 64);
    assert(sl == VK_IMAGE_LAYOUT_GENERAL && dl == VK_IMAGE_LAYOUT_GENERAL);
    screen_source = VK_NULL_HANDLE;
}
static VkResult screen_view(VkDevice dev, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *alloc, VkImageView *view) {
    *view = (VkImageView)ci->image;
    return VK_SUCCESS;
}
static void screen_reuse(int delayed) {
    sparse_setup();
    vk.vkGetPhysicalDeviceImageFormatProperties = format_dense;
    vk.vkCmdCopyImage = screen_copy;
    vk.vkCreateImageView = screen_view;
    tex_t t = {.serial = 42, .d = {.target = NVN_TEXTURE_TARGET_2D, .format = NVN_FORMAT_RGBA8,
                                   .levels = 1, .width = 64, .height = 32, .depth = 1, .samples = 1}};
    nvn_tex_layout(&t.d, &t.L);
    vka_fmt f;
    assert(vka_fmt_of(t.d.format, &f));
    vka_img *im = img_create(&t, &f, 0);
    assert(im && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT));
    im->gpu_owned = im->inited = 1;
    mtl_reg_tex(1, &t, NULL);
    assert(vksm_put(&g_smap, t.serial, im));
    VkImage first = screen_source = im->img;
    vka_tex_ref(im);   // the reference held by the present slot
    im->presented++;
    vka_tex_ref(im);   // an additional CPU reader still blocks the remake
    im->holds++;
    assert(!img_storage_upgrade(im, vka_rp_cb(), VK_FORMAT_UNDEFINED) && im->img == first);
    im->holds--;
    vka_tex_drop(im);
    VkImageView v;
    if (delayed) {
        extern VkImageView screen_draw(vka_img *im, int delayed);
        v = screen_draw(im, delayed);
    } else {
        assert(tex_id_pending(1, 1, 0));
        v = vka_tex_id_view(1, vka_rp_cb(), 1, VKA_VIEW_STORAGE, NULL);
    }
    assert(v && im->img != first && !screen_source && (im->usage & VK_IMAGE_USAGE_STORAGE_BIT));
    assert(im->holds == 1 && im->zold && im->zold->img == first && !destroyed);
    vka_img *retired = NULL;
    capture_retire = &retired;
    im->presented--;
    vka_tex_drop(im);
    assert(!im->holds && !im->zold && retired && retired->img == first);
    img_destroy(retired);
    assert(destroyed == 1);
}

// An array of small textures made at half size with RAM nearly gone comes back whole, once, when RAM is there again. It may be made softer another time.
static void soft_arrays(void) {
    sparse_setup();
    vk.vkCmdCopyBufferToImage = soft_cpu_copy;
    allow_scratch = 1;
    tex_t t = {.serial = 42, .d = {.target = NVN_TEXTURE_TARGET_2D_ARRAY, .format = NVN_FORMAT_BPTC_UNORM,
                                    .levels = 8, .width = 128, .height = 128, .depth = 16, .samples = 1}};
    nvn_tex_layout(&t.d, &t.L);
    vka_fmt f;
    t.mem = calloc(1, t.L.size);
    assert(t.mem && t.L.size && vka_fmt_of(t.d.format, &f));
    assert(soft_levels(&t) == 1);
    vka_img *im = img_create(&t, &f, 1), *retired = NULL, *images[] = {im};
    assert(im && im->base == 1);
    soft_note(im, &t);
    assert(im->soft_array && g_soft_arrays == 1);
    capture_retire = &retired;
    g_live = images;
    g_nlive = 1;
    frame = 100;
    g_ram_avail = 700 * VKTL_MIB;
    soft_arrays_back(vka_rp_cb());
    assert(im->soft && !retired);
    g_ram_avail = 2048 * VKTL_MIB;
    frame = 159;
    soft_arrays_back(vka_rp_cb());
    assert(im->soft && !retired);
    frame = 160;
    soft_arrays_back(vka_rp_cb());
    assert(!im->soft && !im->base && !im->soft_array && !g_soft_arrays && !g_soft_n && retired);
    assert(!vksoft_has(&g_soft_hard, (uintptr_t)t.mem));
    g_nlive = 0;
    g_live = NULL;
    capture_retire = NULL;
    img_destroy(retired);
    g_img_bytes -= im->bytes;
    img_destroy(im);
    free(t.mem);
}

static tex_region_write_t w[400000]; static int bar[400000];
static void order_batch(int n) {
    for (int i = 0, from = 0; i < n; i++) { bar[i] = (i ? bar[i - 1] : 0) + reg_needs_barrier(w, &from, i); w[i].copied = 1; }
}
static void region_order(void) {
    srand(1);
    for (int i = 0; i < 4000; i++) w[i] = (tex_region_write_t){.serial = 1 + rand() % 2, .level = rand() % 2, .count = 1, .w = 1 + rand() % 9, .h = 1 + rand() % 9, .x = rand() % 500, .y = rand() % 500};
    order_batch(4000);
    for (int i = 0; i < 4000; i++) for (int j = 0; j < i; j++) { w[j].copied = 1; if (reg_write_overlap(&w[j], &w[i])) assert(bar[j] < bar[i]); }
    for (int i = 0; i < 400000; i++) w[i] = (tex_region_write_t){.serial = 1, .count = 1, .w = 1, .h = 1, .x = i % 1000, .y = i / 1000};
    order_batch(200); assert(!bar[199]);   // boxes beside each other: none, as before
    clock_t t = clock(); for (int i = 0; i < 400000; i++) w[i].copied = 0;
    order_batch(400000); assert(clock() - t < 10 * CLOCKS_PER_SEC);   // comparing each with all before it: 80 billion steps
}
