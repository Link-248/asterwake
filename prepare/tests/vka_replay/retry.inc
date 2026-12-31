// Sparse retry scenarios each run in a fresh process so the renderer's scan
// clocks start in the same state as the test image.
static void sparse_copy(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l,
                        uint32_t n, const VkBufferImageCopy *r) {
    assert(cb && b && i && l == VK_IMAGE_LAYOUT_GENERAL && n);
    if (pages.scenario <= WRITE_TEXELS) {
        assert(n == 1);
        assert(r->imageExtent.width == 128 && r->imageOffset.y % 128 == 0);
        assert(r->imageExtent.height && r->imageExtent.height % 128 == 0);
        for (unsigned k = 0; k < r->imageExtent.height / 128; k++) {
            unsigned row = r->imageOffset.y / 128 + k;
            assert(row < 3);
            uint8_t *src = staging + (4 + k) * TILE;
            for (size_t j = 0; j < TILE; j++) assert(src[j] == 4 + row);
            pages.gpu[row] = src[0];
        }
    } else if (n > 1) {
        assert(n == 3);
        for (unsigned k = 0; k < n; k++) {
            assert(!r[k].imageSubresource.mipLevel && r[k].imageOffset.y == k * 128);
            assert(r[k].imageExtent.height == 128 && r[k].bufferOffset == k * TILE);
        }
    }
    pages.copies++;
}
// Apply the recorded regions to a previously nonzero volume. Coordinates are
// texels, the rows are BC blocks, and a copy may start inside a staging block.
static void volume_copy(VkCommandBuffer cb, VkBuffer b, VkImage img, VkImageLayout layout,
                        uint32_t n, const VkBufferImageCopy *r) {
    assert(cb && img && b && layout == VK_IMAGE_LAYOUT_GENERAL);
    for (; n; n--, r++) {
        assert(r->imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && !r->imageSubresource.mipLevel &&
               !r->imageSubresource.baseArrayLayer && r->imageSubresource.layerCount == 1);
        uint32_t x = r->imageOffset.x, y = r->imageOffset.y, z = r->imageOffset.z;
        uint32_t w = r->imageExtent.width, h = r->imageExtent.height, d = r->imageExtent.depth;
        assert(!((x | y | w | h) & 3) && x+w <= 128 && y+h <= 128 && z+d <= 16);
        size_t pitch = (r->bufferRowLength ? r->bufferRowLength : w) * 4;
        size_t rows = (r->bufferImageHeight ? r->bufferImageHeight : h) / 4;
        size_t off = r->bufferOffset - scratch_offset;
        for (uint32_t k = 0; k < d; k++) for (uint32_t j = 0; j < h/4; j++) {
            uint8_t *dst = staging + ((z+k)*32 + y/4+j)*512 + x*4;
            size_t at = off + (k*rows+j)*pitch;
            assert(at + w*4 <= pages.staged);
            memcpy(dst, staging + 4*TILE + at, w*4);
        }
    }
}
static void sparse_volume(void) {
    static uint8_t storage[4*TILE], expected[4*TILE];
    vka_img im = {.mem=storage, .img=(VkImage)1, .aspect=VK_IMAGE_ASPECT_COLOR_BIT, .vpool=&test_pool,
                  .levels=1, .layers=1, .w=128, .h=128, .depth=16};
    im.d = (nvn_texdesc){.target=NVN_TEXTURE_TARGET_3D, .format=NVN_FORMAT_BPTC_UNORM,
                         .flags=NVN_TEXTURE_FLAGS_SPARSE, .width=128, .height=128, .depth=16, .levels=1};
    nvn_tex_layout(&im.d, &im.L);
    assert(im.L.size == sizeof storage && vka_fmt_of(im.d.format, &im.f));
    pages.im = &im;
    pages.gen = allow_scratch = 1;
    scratch_offset = 256;
    vk.vkCmdCopyBufferToImage = volume_copy;
    for (int k = 0; k < 2; k++) for (int dense = 0; dense < 2; dense++) {
        nvn_gob_switch2 = k;
        memset(staging, 0x75, sizeof staging);
        memset(storage, 0, sizeof storage);
        // Partly populated first and last tiles. The middle two lost their mappings.
        if (dense) memset(storage, 0x36, sizeof storage);
        for (int i = 0; i < TILE / 2; i++) storage[i+TILE/4] = storage[i+3*TILE] = 1+i%247;
        pages.present[0] = dense ? 15 : 9;
        pages.holes = dense ? 0 : 3*TILE;
        pages.staged = 0;
        assert(!nvn_deswizzle(&im.d, 0, 0, storage, expected, 512));
        assert(upload_sparse_parts(&im, (VkCommandBuffer)1, 0, 0, 0, 0));
        assert(!memcmp(staging, expected, sizeof expected));
        assert(pages.staged == (dense ? 4 : 3)*TILE);
    }
}
static void prepare_sparse(void) { vka_tex_prepare(vka_rp_cb()); }
static void check_bands(void) {
    assert(pages.copies == 3 && pages.gpu[0] == 4 && pages.gpu[1] == 2 && pages.gpu[2] == 6);
    prepare_sparse();
    assert(pages.copies == 3);
}
static void retry_binds(vka_img *im) {
    im->vtrack = 0;
    im->vbind = im->gpu_owned = 1;
    im->rs = (vks_img *)im;
    im->rs_tw = im->rs_th = 128;
    if (pages.scenario == FIRST_SCAN_BIND) { pages.gen++; prepare_sparse(); }
    else sparse_bind(im, vka_rp_cb(), 1);
    // GPU writes follow the first bind. Deferring any retry would miss them.
    int expected = pages.scenario == FIRST_SCAN_BIND ? 4 : 6;
    assert(pages.binds == expected && !pages.copies);
    pages.fail = NO_FAILURE;
    for (int i = 0; i < 100; i++) { pages.other++; prepare_sparse(); }
    assert(pages.binds == expected && !pages.copies);
    pages.gen++;
    prepare_sparse();
    assert(pages.binds == expected + 2 && !pages.copies);
}
static void retry_changes(vka_img *im) {
    enum retry_scenario scenario = pages.scenario;
    if (scenario == WRITE_TEXELS) {
        pages.fail = STAGE_OOM;
        redo_add_locked(im);
        pages.gen++;
        prepare_sparse(); // WriteTexels then the ordinary scan in the same submission
        assert(pages.count == 2 && pages.copies == 1);
        pages.fail = NO_FAILURE;
        prepare_sparse();
        assert(pages.count == 4);
        check_bands();
        assert(pages.count == 4);
        return;
    }
    if (scenario == FIRST_UPLOAD) {
        pages.fail = STAGE_OOM;
        pages.at = 1;
        upload_sparse(im, vka_rp_cb(), 1);
        assert(!pages.copies);
        pages.fail = NO_FAILURE;
        prepare_sparse();
        assert(pages.copies == 1 && !memcmp(pages.gpu, (uint8_t[]){4, 5, 6}, 3));
        return;
    }
    if (scenario >= DEFERRED_RETRY && scenario <= GPU_OWNED) pages.fail = STAGE_OOM;
    if (scenario == ROWS_FAIL) generation++; else pages.gen++;
    prepare_sparse();
    if (scenario == WRITE_DURING_COPY) {
        assert(im->vgen == 2 && pages.gen == 3 && pages.copies == 2);
        prepare_sparse();
        assert(im->vgen == 3 && pages.copies == 4);
        return;
    }
    assert(pages.copies == 1 && im->vgen == 1 && im->stamp == 11);
    if (scenario == DEFERRED_RETRY) {
        pages.at = pages.count + 1;
        prepare_sparse();
        int after = pages.count;
        for (int i = 0; i < 100; i++) prepare_sparse();
        assert(pages.count == after && pages.copies == 1);
        for (int i = 0; i < 100; i++) { pages.other++; prepare_sparse(); }
        assert(pages.count == after && pages.copies == 1);
        pages.gen++;
    }
    pages.fail = NO_FAILURE;
    if (scenario == DEAD_POOL || scenario == GPU_OWNED) {
        im->pdead = scenario == DEAD_POOL;
        im->gpu_owned = scenario == GPU_OWNED;
        prepare_sparse();
        assert(pages.copies == 1);
        return;
    }
    prepare_sparse();
    assert(im->vgen == pages.gen + pages.other && im->stamp == generation);
    check_bands();
}
static void returned(uint64_t bytes, int hung) {
    vka_img *old = calloc(1, sizeof *old);
    old->va = bytes;
    old->rs = (vks_img *)old;
    if (hung) {
        vka_hang_declared = 1;
        img_retired(old);
        assert(!pages.space && !g_va_returned);
        vka_hang_declared = 0;
    }
    img_retired(old);
}
static void idle_sparse(unsigned max_queries) {
    pages.visited = pages.queries = 0;
    for (int i = 0; i < 100; i++) prepare_sparse();
    assert(!pages.visited && pages.queries <= max_queries);
}
static int failed_creates;
static VkResult no_image(VkDevice dev, const VkImageCreateInfo *ci,
                         const VkAllocationCallbacks *alloc, VkImage *out) {
    failed_creates++;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
static void reduce_image(vka_img *im) {
    im->base = im->bfloor = 2;
    im->bneed = actual;
    im->levels = 1;
    im->w = 32;
    im->h = 96;
}
static void retry_space(vka_img *im) {
    enum retry_scenario scenario = pages.scenario;
    reduce_image(im);
    if (scenario == CAPPED) im->dcap = 1;
    if (scenario == LIMITED_MIPS) im->vmin = 2;
    if (scenario == STORAGE_IMAGE) im->usage = VK_IMAGE_USAGE_STORAGE_BIT;
    if (scenario == NO_BUDGET) im->bneed = 0;
    if (scenario == CREATE_FAIL) vk.vkCreateImage = no_image;
    if (scenario == SIZE_OVERFLOW) { im->bneed = UINT64_MAX; assert(!sparse_need(im)); }
    upload_sparse(im, vka_rp_cb(), 1);
    assert(pages.copies == 1 && !im->vretry);
    if (scenario == EQUAL_BUDGETS || scenario == UNEQUAL_BUDGETS) {
        vka_img second = *im;
        second.serial++;
        second.smap_n = second.live_ix = 0;
        second.bneed = scenario == EQUAL_BUDGETS ? actual : 2 * actual;
        live_add(&second);
        assert(vksm_put(&g_smap, second.serial, &second));
        upload_sparse(&second, vka_rp_cb(), 1);
        returned(actual, 1);
        prepare_sparse();
        assert(!im->base && second.base == 2 && g_rebase == 1 && pages.protects == 3);
        assert(pages.copies == 5);
        int before = pages.copies;
        idle_sparse(0);
        returned(second.bneed, 0);
        prepare_sparse();
        assert(!second.base && g_rebase == 2 && pages.copies == before + 3);
        return;
    }
    if (scenario == DEAD_REBASE) im->pdead = 1;
    if (scenario == GPU_REBASE) im->gpu_owned = 1;
    returned(actual - 1, 0);
    idle_sparse(1);
    assert(!g_rebase && !failed_creates && pages.copies == 1);
    returned(1, 0);
    prepare_sparse();
    if (scenario == REBASE) {
        assert(g_rebase == 1 && pages.copies == 4 && !im->base);
    } else if (scenario == CREATE_FAIL) {
        assert(failed_creates && pages.copies == 1 && im->base == 2 && pages.protects == 1 && !g_reup);
    } else assert(!g_rebase && pages.copies == 1);
    idle_sparse(0);
}
static void remap(vka_img *im) {
    pages.gen++;
    sparse_refresh(im, vka_rp_cb(), 1);
}
static void retry_layers(vka_img *im) {
    // One registration waits for an image, so a successful retry must wake it.
    uint32_t initial = g_tgen;
    static treg_ent reg[2];
    g_treg = reg;
    g_ntreg = 2;
    g_treg[1].t.mem = (uint8_t *)im->mem;
    g_np[0] = g_nnp = 1;
    im->vmin = 2;
    pages.present[0] = 7;
    pages.present[1] = 4;
    upload_sparse(im, vka_rp_cb(), 1);
    assert(im->vmins && !im->vmins[0] && im->vmins[1] == 2 && g_tgen == initial);
    int before = pages.checks;
    generation++;
    sparse_refresh(im, vka_rp_cb(), 1);
    assert(pages.checks == before && g_tgen == initial);
    pages.remote = 1;
    generation++;
    remap(im);
    assert(pages.checks == before && g_tgen == initial);
    pages.remote = 0;
    pages.present[0] = 4;
    pages.present[1] = 7;
    remap(im);
    assert(im->vmins[0] == 2 && !im->vmins[1] && im->vmin == 2 && g_tgen == initial + 1);
    remap(im);
    assert(g_tgen == initial + 1);
    pages.present[1] = 3; // Fine pages alone do not complete the chain.
    remap(im);
    assert(im->vmins[1] == 2 && g_tgen == initial + 2);
    pages.present[1] = 7;
    remap(im);
    assert(!im->vmins[1] && g_tgen == initial + 3);
    pages.fail = STAGE_OOM;
    pages.at = pages.count + 1;
    generation++;
    sparse_refresh(im, vka_rp_cb(), 1);
    assert(im->vretry && !im->vmins && g_tgen == initial + 4 && !g_np_ready);
    pages.fail = NO_FAILURE;
    prep = 6;
    sparse_refresh(im, vka_rp_cb(), 1);
    assert(im->swap_fence == 6);
    im->swap_fence = 0;
    prep = 7;
    assert(!im->vretry && im->vmins && !im->vmins[1] && g_tgen == initial + 5 && g_np_ready);
    pages.present[0] = 7;
    before = pages.checks;
    remap(im);
    assert(im->swap_fence == 7 && !im->vmins && pages.checks == before + 1 && g_tgen == initial + 6);
    reduce_image(im);
    pages.present[1] = 4;
    remap(im);
    assert(im->swap_fence == 7 && sparse_need(im) == actual && g_tgen == initial + 7);
    pages.present[0] = 6;
    remap(im);
    assert(sparse_need(im) == actual && g_tgen == initial + 7);
    pages.present[0] = 4;
    remap(im);
    assert(!sparse_need(im) && g_tgen == initial + 7);
    free(im->vmins);
}
static void sparse_retry(enum retry_scenario scenario) {
    assert(scenario >= STAGE_OOM && scenario <= SIZE_OVERFLOW);
    sparse_setup();
    set_number("DM_VK_SPARSE_RES_MB", 0);
    allow_scratch = 1;
    prep = 7;
    fence = 9;
    generation = 11;
    pages.gen = 1;
    pages.scenario = scenario;
    static uint8_t memory[10 * TILE];
    for (int k = 0; k < 3; k++) {
        memset(memory + k * TILE, 4 + k, TILE);
        pages.gpu[k] = 1 + k;
    }
    vka_img im = {.serial = 42, .vgen = 1, .stamp = 11, .refs = 1, .vtrack = 1, .img = (VkImage)100,
                  .mem = memory, .vpool = &test_pool, .pool = &test_pool, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
                  .inited = 1, .samples = 1, .depth = 1, .w = 128, .h = 384};
    im.d = (nvn_texdesc){.target = scenario == LAYER_VIEWS ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D,
                         .width = 128, .height = 384, .depth = scenario == LAYER_VIEWS ? 2 : 1, .samples = 1,
                         .format = NVN_FORMAT_RGBA8, .flags = NVN_TEXTURE_FLAGS_SPARSE, .levels = scenario < REBASE ? 1 : 3};
    nvn_tex_layout(&im.d, &im.L);
    assert(vka_fmt_of(im.d.format, &im.f) && im.L.size <= sizeof memory);
    im.levels = im.d.levels;
    im.layers = im.L.layers;
    actual = im.L.layer_size;
    pages.im = &im;
    live_add(&im);
    assert(vksm_put(&g_smap, im.serial, &im));
    vk.vkCmdCopyBufferToImage = sparse_copy;
    prepare_sparse();
    assert(!pages.copies);
    pages.fail = scenario;
    pages.at = scenario == COMMAND_FAIL ? 1 : 2;
    if (scenario == LAYER_VIEWS) retry_layers(&im);
    else if (scenario >= REBASE) retry_space(&im);
    else if (scenario == FIRST_SCAN_BIND || scenario == FIRST_BIND || scenario == EACH_BIND) retry_binds(&im);
    else retry_changes(&im);
}
