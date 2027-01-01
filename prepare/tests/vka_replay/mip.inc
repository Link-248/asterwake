static void mip_bitmap(void) {
    done = 7;
    uint32_t bits[2][VKA_GML_BYTES / 4] = {{123}, {456}};
    gml_log free_log = {.s.ptr=(uint8_t *)bits[1]};
    gml_log held = {.s.ptr=(uint8_t *)bits[0], .reuse_after=9, .next=&free_log};
    g_gml_free=&held;
    uint8_t table[34 * DMSH_GMEM_MAP_ENTRY] = {0};
    for (unsigned i=1; i<=33; i++) {
        uint64_t r[2]={i*4096,(i+1)*4096};
        memcpy(table+i*DMSH_GMEM_MAP_ENTRY,r,sizeof r);
    }
    VkDescriptorBufferInfo bi;
    assert(vka_tex_gml_take(&bi,table,33));
    assert(g_gml_pending==&free_log && g_gml_free==&held);
    assert(bits[0][0]==123 && !bits[1][0]);
    mip_check out[MIP_CHECK_MAX];
    // Segment numbers include the sink at 0. Cross a word boundary.
    uint64_t a=31*4096, n=3*4096;
    assert(mip_store_checks(a,n,out)==2);
    assert(out[0].word==0 && out[0].mask==0x80000000u);
    assert(out[1].word==1 && out[1].mask==3);
    assert(!mip_store_checks(0,4096,out));
    assert(!mip_store_checks(a+n,1,out));
    bits[1][0]=1u<<30;
    bits[1][1]=2;
    free_log.fence=8;
    assert(mip_store_checks(a,n,out)==2); // queued, never trust a partial bitmap
    done=8;
    assert(mip_store_checks(a,n,out)==MIP_CONFLICT);
    assert(!mip_store_checks(a,n-4096,out));
    done=9;
    assert(vka_tex_gml_take(&bi,table,33));
    assert(g_gml_pending==&held && !held.reuse_after && !bits[0][0]);
    assert(mip_store_checks(a,n,out)==MIP_CONFLICT);
    bits[1][1]=0;
    assert(mip_store_checks(a,n,out)==2 && out[0].log==&held);
    free(held.map);
    held.map=NULL;
    assert(mip_store_checks(a,n,out)==MIP_UNKNOWN);
    free(free_log.map);
    g_gml_pending=NULL;
    g_gml_none=1;
    assert(mip_store_checks(a,n,out)==MIP_UNKNOWN);
}

static int copies;
static void restore_copy(VkCommandBuffer cb, VkBuffer buf, VkImage image, VkImageLayout layout, uint32_t n, const VkBufferImageCopy *r) {
    assert(cb == vka_rp_cb() && n == 9 && r[8].bufferOffset == 2048);
    copies++;
}
static vka_img mip_image(uintptr_t address) {
    return (vka_img){
        .mem = (uint8_t *)address, .pool = &test_pool, .pgen = 1, .span = &test_pool,
        .d = {.flags = NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT, .target = NVN_TEXTURE_TARGET_2D,
              .format = 13, .levels = 9, .width = 260, .height = 260, .depth = 1, .samples = 1},
        .L = {.size = 0x34600, .bpb = 2}, .f = {.bw = 1, .bh = 1, .bpb = 2},
        .w = 260, .h = 260, .depth = 1, .levels = 9, .layers = 1, .samples = 1,
        .track = 1, .from_mem = 1, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    };
}
static void restore_current(void) {
    fence = 45;
    vka_img im = mip_image(8192);
    assert(mip_candidate(&im));
    gw_t writes[2];
    g_gw = writes;
    vk.vkCmdCopyBufferToImage = restore_copy;
    mip_snapshot snap = {0, 45, 260, 260, 9, 13};
    snap.regions[8].bufferOffset = 2048;
    g_gw[0] = (gw_t){8192, 8192+0x34600, 4096, 8, 0, GW_COPY, 0, (uint8_t *)&snap};
    g_ngw = 1;
    assert(!mip_restore(&im, (VkCommandBuffer)2)); // independent upload batch
    snap.fence--;
    assert(!mip_restore(&im, vka_rp_cb()));
    snap.fence++;
    g_gw[0].fence = 45;
    assert(!mip_restore(&im, vka_rp_cb()));
    g_gw[0].fence = 0;
    g_gw[0].hi--;
    assert(!mip_restore(&im, vka_rp_cb()));
    g_gw[0].hi++;
    im.d.format++;
    assert(!mip_restore(&im, vka_rp_cb()));
    im.d.format--;
    g_gw[1] = (gw_t){8191, 8193, 0, 9, 0, GW_OPAQUE};
    g_ngw++;
    assert(!mip_restore(&im, vka_rp_cb()) && !copies && !im.gw_seen);
    g_gw[1].hi = 8192;
    g_gml_none = 1;
    assert(!mip_restore(&im, vka_rp_cb()) && !copies && !im.gw_seen);
    g_gml_none = 0;
    im.edged = EDGE_WHOLE;
    mip_moves = 1;
    tex_t t = {.mem=(uint8_t *)im.mem, .d=im.d, .L=im.L};
    assert(upload_tracked_sync(&im, &t, vka_rp_cb(), 1));
    assert(copies == 1 && im.gw_seen == 8 && !im.edged);
}

static vka_img producer(uint8_t *buffer) {
    vka_img im = mip_image((uintptr_t)buffer);
    im.mip_pgen = im.pgen;
    im.inited = im.gpu_first = im.gpu_owned = 1;
    im.span = buffer;
    im.stamp = generation;
    return im;
}
// Stop at the first request for a destination buffer, after every source
// ownership and write check in the real mip_store.
static int save = 1;
static int eligible(vka_img *im) {
    mip_snapshot *snap = NULL;
    addr_queries = 0;
    assert(!mip_store(vka_rp_cb(), im, 8192, save ? &snap : NULL));
    assert(!snap);
    return addr_queries == 1;
}
static void shared_block(uint64_t granularity) {
    static uint8_t pool[3 * 262144];
    uint8_t *storage = (uint8_t *)(((uintptr_t)pool + 262143) & ~(uintptr_t)262143) + 0xa000;
    const size_t last = 0x34600 - 1;
    block_size = granularity;
    protections = 0;
    storage[last] = 0xa5;
    vka_img im = producer(storage);
    uint64_t uploaded = im.stamp;
    img_edges_take(&im);
    assert(eligible(&im) && !protections);
    generation++;  // an adjacent fault releases the whole protected run, including interior blocks
    assert(eligible(&im) && protections == 1 && im.stamp == uploaded);
    storage[0x18000]++;  // interior write after the run was released, without a second fault
    assert(!eligible(&im) && !img_edges_clean(&im));
    storage[0x18000]--;
    storage[last] = 0;
    assert(!eligible(&im));
    storage[last] = 0xa5;
    protect_race = 1;
    assert(!eligible(&im) && im.stamp == uploaded);  // late fault while protecting
    protect_race = 0;
    unmapped = 1;
    assert(!eligible(&im));
    unmapped = 0;
    tracked = 0;
    assert(!eligible(&im));
    tracked = 1;
    int before = protections;
    gml_log pending = {0};
    g_gml_pending = &pending;
    assert(!eligible(&im));
    g_gml_pending = NULL;
    g_gml_none = 1;
    assert(!eligible(&im));
    g_gml_none = 0;
    g_gw[g_ngw++] = (gw_t){(uintptr_t)storage, (uintptr_t)storage + 1, .seq = 1};
    assert(!eligible(&im));
    g_ngw = 0;
    vka_img alias = im;
    g_live[g_nlive++] = &alias;
    assert(!eligible(&im) && protections == before);
    g_nlive = 0;
    vka_img cpu = im;
    assert(img_edges_clean(&cpu) && cpu.stamp == generation);
    img_edges_take(&im);  // a write since the upload stamp invalidates the baseline
    assert(!eligible(&im));
}
static void old_reader(size_t tile, size_t offset, size_t bytes, uint64_t last, uint64_t frame,
                       uint64_t read_fence, uint64_t write_fence) {
    static uint8_t pool[0x66000];
    vka_img im = producer(pool + tile);
    im.wr_frame = frame;
    im.gpu_first = write_fence ? write_fence : 1;
    vka_img reader = {.mem = pool + offset, .L.size = bytes, .pool = im.pool, .pgen = im.pgen, .span = im.span,
                      .track = 1, .from_mem = 1, .inited = 1, .levels = 1, .last_frame = last, .first_fence = read_fence};
    g_live[0] = &reader;
    g_nlive = 1;
    assert(!eligible(&im));  // an independent copy still requires an exclusive source
    save = 0;
    assert(eligible(&im));
    g_gw[g_ngw++] = (gw_t){(uintptr_t)im.mem, (uintptr_t)im.mem + 1, .seq = 1};
    assert(!eligible(&im));
    g_ngw = 0;
    vka_img other;
    g_live[g_nlive++] = &other;  // a second overlap must still be checked
#define BLOCKED(field, value) do { other = reader; other.field = value; assert(!eligible(&im)); } while (0)
    BLOCKED(last_frame, frame + 1);
    if (last == frame) {
        BLOCKED(first_fence, 0);
        BLOCKED(first_fence, write_fence);
        BLOCKED(first_fence, write_fence + 1);
        im.gpu_first = 0;
        BLOCKED(first_fence, read_fence);
        im.gpu_first = write_fence;
    }
    BLOCKED(gpu_owned, 1);
    BLOCKED(gpu_last, 1);
    BLOCKED(wr_frame, 1);
    BLOCKED(wb_pending, 1);
    BLOCKED(cpu_dirty, 1);
    BLOCKED(wt, 1);
    BLOCKED(track, 0);
    BLOCKED(from_mem, 0);
    BLOCKED(pgen, 8);
    BLOCKED(pool, NULL);
    BLOCKED(span, NULL);
    BLOCKED(levels, 2);
    BLOCKED(nkids, 1);
    BLOCKED(block_source, 1);
    BLOCKED(holds, 1);
#undef BLOCKED
    g_nlive = 0;
    save = 1;
}
static void mip_exclusive(void) {
    vka_img *live[2];
    gw_t writes[1];
    g_live = live;
    g_gw = writes;
    track_writes = 1;
    test_pool_flags = NVN_MEMORY_POOL_FLAGS_CPU_CACHED;
    // An older single-level texture contains the new chain or lies inside it.
    old_reader(0x2d000, 0, 0x66000, 1855, 1876, 0, 0);
    old_reader(0, 0xf000, 0x22000, 2076, 2077, 0, 0);
    // The two ranges straddle opposite ends, uploaded in earlier submissions.
    old_reader(0, 0x2a000, 0x22000, 18775, 18775, 112680, 112685);
    old_reader(0xb000, 0, 0x22000, 18923, 18923, 113569, 113579);
    shared_block(65536);
    shared_block(262144);
    static uint8_t storage[0x34600];
    vka_img im = producer(storage);
    int before = protections;
    block_size = 0;
    img_edges_take(&im);
    block_size = 65536;
    generation++;
    assert(!eligible(&im) && protections == before);  // a partial hash predates coarse tracking
    im.levels = 1;
    im.stamp = generation;
    img_edges_take(&im);
    im.levels = 9;
    block_size = 262144;
    generation++;
    assert(!eligible(&im) && protections == before);  // ordinary edges do not cover the interior
}

static void park_contents(void) {
    static uint8_t buffer[0x34600] = {1};
    block_size = 65536;
    vka_img im = producer(buffer);
    img_edges_take(&im);
    assert(im.edged == EDGE_WHOLE);
    tex_t t = {.pool = &test_pool, .mem = buffer};
    struct park_ent entry = {.im = &im, .keep = 1, .prot = 1, .stamp = generation};
    g_park = &entry;
    g_npark = 1;
    assert(!park_cpu_wrote(&im,&t) && !protections);
    track_writes = 1;
    generation++;
    assert(!park_cpu_wrote(&im,&t) && protections==1 && !uses);
    buffer[0]=0;  // includes a game clear to zero
    assert(park_cpu_wrote(&im,&t) && protections==2 && !uses);
    buffer[0]=1;
    pool_busy=1;
    assert(park_cpu_wrote(&im,&t) && !uses);
    pool_busy=0; pool_generation++;
    assert(park_cpu_wrote(&im,&t) && !uses);
    pool_generation--; im.edged=0; im.wb_fence=99; g_park[0].prot=0;
    assert(park_cpu_wrote(&im,&t) && !uses && protections==2);
}
