static int array_defer;
static size_t array_pending, array_capacity;
static int loading, lose, resume, no_room, bad_layer = -1;
static unsigned batches;
static size_t array_peak, array_copied;
static uint8_t *array_stage; static size_t array_used; static unsigned array_copies;
static uint8_t array_seen[16][1024];
static VkCommandBuffer layer_next(VkCommandBuffer cb, VkDeviceSize next) {
    if (!loading || !vka_scr_up || (array_used < STAGE_BYTES && array_used + next <= STAGE_BYTES)) return cb;
    assert(!R.on);
    assert(cb == (VkCommandBuffer)(uintptr_t)(1 + batches));
    if (array_defer) array_pending += array_capacity;   // no fence has passed yet
    else memset(array_stage, 0xa5, array_used);   // immediately recycle and poison the old spans
    array_used = array_capacity = 0; batches++;
    if (resume) vka_scr_up = 0;   // a failed batch restart continues on the replay buffer
    return lose ? VK_NULL_HANDLE : (VkCommandBuffer)(uintptr_t)(1 + batches);
}
static int layer_scratch(VkDeviceSize n, VkDeviceSize al, vka_span *s) {
    if (no_room && batches) return 0;
    array_used = (array_used + al - 1) / al * al;
    if (array_defer && !array_used) array_capacity = vkhw_block_bytes(1, 1, n);
    if (array_defer) assert(array_used + n <= array_capacity);
    *s = (vka_span){(VkBuffer)1, array_stage + array_pending + array_used, array_used};
    array_used += n; assert(array_pending + array_used <= 256u << 20);
    if (array_used > array_peak) array_peak = array_used;
    return 1;
}
static uint8_t array_mark(uint32_t lv, uint32_t ly, uint32_t y) { return (uint8_t)(1 + lv * 41 + ly * 7 + y * 3); }
static int layer_block_rows(const nvn_texdesc *d, uint32_t lv) { (void)d; uint32_t h = array_cur->h >> lv ? array_cur->h >> lv : 1; return (int)((h + array_cur->f.bh - 1) / array_cur->f.bh); }
static int layer_rows(const nvn_texdesc *d, uint32_t lv, uint32_t ly, const uint8_t *src, uint8_t *dst, size_t pitch, uint32_t y0, uint32_t y1) {
    (void)src; if ((int)ly == bad_layer) return 1;
    for (uint32_t y = y0; y < y1; y++) memset(dst + y * pitch, array_mark(lv, ly, y), pitch);
    return 0;
}
static void array_copy(VkCommandBuffer cb, VkBuffer b, VkImage im, VkImageLayout l, uint32_t n, const VkBufferImageCopy *c) {
    (void)b; (void)im; (void)l; assert(n == 1); array_copies++;
    assert(cb == (VkCommandBuffer)(uintptr_t)(1 + batches));
    size_t row = c->bufferRowLength / array_cur->f.bw * array_cur->f.bpb, rows = c->bufferImageHeight / array_cur->f.bh;
    array_copied += row * rows * c->imageSubresource.layerCount;
    uint32_t lv = c->imageSubresource.mipLevel, w = array_cur->w >> lv ? array_cur->w >> lv : 1;
    assert(!(c->bufferOffset % 16) && c->imageExtent.width == w && row == (w + array_cur->f.bw - 1) / array_cur->f.bw * array_cur->f.bpb);
    for (uint32_t k = 0; k < c->imageSubresource.layerCount; k++) {
        uint32_t ly = c->imageSubresource.baseArrayLayer + k; assert(ly < array_cur->layers); array_seen[lv][ly]++;
        for (size_t y = 0; y < rows; y++) for (size_t x = 0; x < row; x += row - 1 ? row - 1 : 1) assert(array_stage[array_pending + c->bufferOffset + (k * rows + y) * row + x] == array_mark(lv, ly, (uint32_t)y));
    }
}
static unsigned array_run(uint32_t w, uint32_t layers, uint32_t levels, vka_fmt f, int threads, int want) {
    vka_img im = {.f = f, .w = w, .h = w, .depth = 1, .levels = levels, .layers = layers, .aspect = 1, .mip_pgen = 1}; tex_t t = {.mem = array_stage};
    array_cur = &im; set_number("DM_VK_UPLOAD_MT", threads); array_used = array_copies = 0; memset(array_seen, 0, sizeof array_seen); uint64_t nb = 0;
    array_pending = array_capacity = array_copied = array_peak = batches = 0;
    assert(upload_(&im, &t, (VkCommandBuffer)1, &nb) == want);
    if (want) for (uint32_t lv = 0; lv < levels; lv++) for (uint32_t ly = 0; ly < layers; ly++) assert(array_seen[lv][ly] == 1);
    assert(nb == array_copied);
    assert(!!im.mip_pgen == want);
    return array_copies;
}
static void layers(void) {
    vk.vkCmdCopyBufferToImage = array_copy;
    array_stage = malloc(256u << 20); assert(array_stage);
    vka_fmt bc = {.bw=4, .bh=4, .bpb=16}, rgba = {.bw=1, .bh=1, .bpb=4}, r8 = {.bw=1, .bh=1, .bpb=1};
    for (int threads = 0; threads <= 3; threads += 3) {
        assert(array_run(256, 448, 9, bc, threads, 1) <= 17);    // 4,032 one layer at a time
        assert(array_run(64, 300, 7, rgba, threads, 1) <= 8);
        assert(array_run(33, 5, 6, r8, threads, 1) == 6);
        assert(array_run(2048, 1, 12, bc, threads, 1) == 12 && array_run(2048, 6, 1, bc, threads, 1) == 6);
        bad_layer = 3; array_run(256, 8, 9, bc, threads, 0); if (threads) assert(array_seen[0][2] == 1 && !array_seen[0][3] && !array_seen[1][0]); bad_layer = -1;
    }
    // 90 layers with 11 levels. Reuse the same staging bytes on each submitted batch.
    vka_fmt astc = {.bw=8, .bh=8, .bpb=16};
    vka_scr_up = 1;
    unsigned regions = array_run(1365, 90, 11, astc, 3, 1);
    assert(array_copied == 56365920 && array_peak == array_copied && batches == 0);
    loading = 1;
    set_number("DM_VK_RAM_SAVER", 2);
    g_stage_until = UINT64_MAX;
    assert(array_run(1365, 90, 11, astc, 3, 1) == regions);
    assert(array_copied == 56365920 && batches == 3 && array_peak <= STAGE_BYTES);
    // Each new command buffer must start a fresh block while every earlier fence
    // is pending. Even then the large array should fit in four ordinary blocks.
    array_defer = 1;
    assert(array_run(1365, 90, 11, astc, 3, 1) == regions && batches == 3);
    assert(array_copied == 56365920 && vka_scratch_bytes(NULL) <= 4 * STAGE_BYTES);
    array_defer = 0;
    R.on = 1; assert(array_run(1365, 90, 11, astc, 3, 1) == regions && !batches);
    R.on = 0;
    // Once the first batch is sent, never restart at layer zero after an error.
    bad_layer = 45; array_run(1365, 90, 11, astc, 3, 0); bad_layer = -1;
    assert(array_copied == 45 * 467856 && batches == 1 && !array_seen[0][45] && !array_seen[1][0]);
    lose = 1; array_run(1365, 90, 11, astc, 3, 0); lose = 0;
    assert(batches == 1 && array_copied == 32 * 467856);
    no_room = 1; array_run(1365, 90, 11, astc, 3, 0); no_room = 0;
    assert(batches == 1 && array_copied == 32 * 467856);
    resume = 1; assert(array_run(1365, 90, 11, astc, 3, 1) == regions);
    assert(batches == 1 && array_copied == 56365920 && !vka_scr_up);
    assert(array_run(1365, 90, 11, astc, 3, 1) == regions && !batches && array_peak == array_copied);
    free(array_stage);
}
