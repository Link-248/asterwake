// The completed writeback is available from storage. Before then, record
// an image read into a small simulated staging buffer.
static unsigned image_copies;
static uint8_t read_buffer[24];
uint64_t vka_hang_ns(void) { return 1000000; }
int vka_queue_idle(void) { assert(!uses); return 1; }
static VkResult reset_read(VkCommandBuffer cb, VkCommandBufferResetFlags flags) {
    assert(cb == g_rtcb && !flags);
    return VK_SUCCESS;
}
static VkResult reset_fences(VkDevice dev, uint32_t n, const VkFence *f) {
    assert(n == 1 && *f == g_rtfe);
    return VK_SUCCESS;
}
static VkResult begin_read(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    assert(cb == g_rtcb && bi->flags == VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    return VK_SUCCESS;
}
static VkResult end_read(VkCommandBuffer cb) { assert(cb == g_rtcb); return VK_SUCCESS; }
static VkResult submit_read(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    assert(n == 1 && f == g_rtfe && s->commandBufferCount == 1 && *s->pCommandBuffers == g_rtcb);
    return VK_SUCCESS;
}
static VkResult wait_read(VkDevice dev, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout) {
    assert(all && timeout == vka_hang_ns());
    return reset_fences(dev, n, f);
}
static void copy_read(VkCommandBuffer cb, VkImage img, VkImageLayout layout, VkBuffer buf,
                      uint32_t n, const VkBufferImageCopy *r) {
    assert(!uses && cb == g_rtcb && buf == g_rtbuf && n == 1 && !r->bufferOffset);
    assert(r->imageOffset.x == 2 && r->imageOffset.y == 1);
    assert(r->imageExtent.width == 3 && r->imageExtent.height == 2);
    memset(read_buffer, 0x77, sizeof read_buffer);
    image_copies++;
}
static void check_linear(vka_img *im, const tex_t *t, int storage) {
    assert(rt_pin_linear(im, t, 4) == storage && uses == storage);
    if (storage) nvn_pool_use(0);
    // Invalid formats cannot also be read through the image.
    if (!im->d.format) return;
    uint8_t buf[40];
    memset(buf, 0xaa, sizeof buf);
    unsigned before = image_copies;
    NVNcopyRegion r = {.xoffset = 2, .yoffset = 1, .width = 3, .height = 2, .depth = 1};
    mtl_read_texels(t, 0, 0, &r, buf, 20, 40);
    assert(!uses && image_copies == before + !storage);
    for (unsigned i = 0; i < 40; i++) {
        unsigned pixel = storage ? t->mem[72 + i / 20 * 64 + i % 20] : 0x77;
        assert(buf[i] == (i % 20 < 12 ? pixel : 0xaa));
    }
}
static void linear_read(void) {
    uint8_t data[320];
    for (unsigned i = 0; i < sizeof data; i++) data[i] = (uint8_t)i;
    pool_t pool = {.size = sizeof data};
    tex_t t = {.d = {.target = NVN_TEXTURE_TARGET_2D, .flags = NVN_TEXTURE_FLAGS_LINEAR,
                     .format = NVN_FORMAT_RGBA8, .width = 9, .height = 5},
               .mem = data, .pool = &pool, .serial = 123};
    t.L.size = t.L.layer_size = sizeof data;
    vka_img im = {.d = t.d, .mem = t.mem, .serial = t.serial, .pool = &pool, .inited = 1, .gpu_owned = 1,
                  .w = 9, .h = 5, .levels = 1, .layers = 1, .depth = 1, .samples = 1, .img = (VkImage)1,
                  .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .pgen = 3, .refs = 1, .gpu_last = 5, .wb_fence = 5};
    im.d.stride = 64;
    pool_generation = 3;
    assert(vka_fmt_of(t.d.format, &im.f) && vksm_put(&g_smap, im.serial, &im));
    g_rtpool = (VkCommandPool)1;
    g_rtcb = vka_rp_cb();
    g_rtfe = (VkFence)1;
    g_rtbuf = (VkBuffer)1;
    g_rtmap = read_buffer;
    g_rtsize = sizeof read_buffer;
    assert(!pthread_mutex_init(&V.qmu, NULL));
    vk.vkResetCommandBuffer = reset_read;
    vk.vkResetFences = reset_fences;
    vk.vkBeginCommandBuffer = begin_read;
    vk.vkCmdCopyImageToBuffer = copy_read;
    vk.vkEndCommandBuffer = end_read;
    vk.vkQueueSubmit = submit_read;
    vk.vkWaitForFences = wait_read;
    done = 4;
    check_linear(&im, &t, 0);
    done = 5;
    check_linear(&im, &t, 1);
    done = 6;
    t.d.flags = NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET;
    t.d.stride = 64;
    check_linear(&im, &t, 1);
    set_number("DM_VK_WB_FOLLOW", 0);
    check_linear(&im, &t, 0);
    set_number("DM_VK_WB_FOLLOW", 1);
#define REJECT(field, value) do { \
    __typeof__(field) saved = (field); (field) = (value); check_linear(&im, &t, 0); (field) = saved; \
} while (0)
    REJECT(im.pdead, 1);
    REJECT(im.f.kind, 3);
    REJECT(im.wb_pending, 1);
    REJECT(im.gpu_last, 6);
    im.gpu_last = im.wb_fence = 0;
    check_linear(&im, &t, 0);
    im.gpu_last = im.wb_fence = 5;
    REJECT(im.serial, 124);
    REJECT(im.mem, data + 1);
    REJECT(im.pool, NULL);
    REJECT(im.pgen, 0);
    REJECT(im.d.stride, 40);
    REJECT(im.d.format, 0);
    REJECT(im.d.format, NVN_FORMAT_RGBA8SN);
    REJECT(im.w, 10);
    REJECT(im.layers, 2);
    REJECT(im.is_video, 1);
    REJECT(im.half, 1);
    REJECT(im.nkids, 1);
    vka_img parent = im;
    REJECT(im.par, &parent);
    REJECT(pool.flags, NVN_MEMORY_POOL_FLAGS_VIRTUAL);
    REJECT(pool.flags, NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS);
    REJECT(pool.size, 319);
    REJECT(t.off, -1);
    REJECT(t.off, 321);
    REJECT(t.d.flags, 0);
#undef REJECT
    check_linear(&im, &t, 1);
    assert(!pthread_mutex_destroy(&V.qmu));
}

// Compare each sparse result to a dense read, including padding in the
// destination. Each missed device page reads as zero.
static void read_area(nvn_texdesc d, unsigned level, unsigned layer, NVNcopyRegion r) {
    tex_t t = {.d = d, .pool = &test_pool, .mem = (uint8_t *)(uintptr_t)region_address};
    nvn_tex_layout(&d, &t.L);
    region_size = t.L.size;
    assert(region_size && region_size < (16 << 20));
    region_data = malloc(region_size);
    assert(region_data);
    for (size_t i = 0; i < region_size; i++)
        region_data[i] = (i / 4096) % 3 == 1 ? 0 : (i * 13 + (i >> 7) + (i >> 14)) & 255;

    int bw, bh, bpb = nvn_fmt_bpb(d.format, &bw, &bh), depth = d.target == NVN_TEXTURE_TARGET_3D;
    size_t w = (r.width + bw - 1) / bw * bpb, h = (r.height + bh - 1) / bh;
    size_t row = w + 9, img = row * h + 13, bytes = img * r.depth + 32;
    size_t pitch = ((d.width >> level) + bw - 1) / bw * bpb, rows = ((d.height >> level) + bh - 1) / bh;
    uint8_t *lin = malloc(pitch * rows * (depth ? d.depth >> level : 1));
    uint8_t *ref = malloc(bytes), *out = malloc(bytes);
    assert(lin && ref && out);
    memset(ref, 0xdc, bytes);
    memset(out, 0xdc, bytes);
    for (int z = 0; z < r.depth; z++) {
        int slice = z + r.zoffset;
        const uint8_t *p;
        if (d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) {
            pitch = d.stride ? d.stride : 256;
            p = region_data + (layer + slice) * t.L.layer_size;
        } else {
            assert(!nvn_deswizzle(&d, level, depth ? 0 : layer + slice, region_data, lin, pitch));
            p = lin + (depth ? slice * pitch * rows : 0);
        }
        for (size_t y = 0; y < h; y++)
            memcpy(ref + 16 + z * img + y * row, p + (y + r.yoffset / bh) * pitch + r.xoffset / bw * bpb, w);
    }
    region_gathered = scratch_bytes = 0;
    count_scratch = 1;
    mtl_read_texels(&t, level, layer, &r, out + 16, row, img);
    count_scratch = 0;
    assert(!memcmp(ref, out, bytes));
    assert(region_gathered && region_gathered < region_size && !scratch_bytes);
    free(ref);
    free(out);
    free(lin);
    free(region_data);
    region_data = NULL;
}

static void sparse_read(void) {
    sparse_device = 1;
    for (int variant = 0; variant < 2; variant++) {
        nvn_gob_switch2 = variant;
        read_area((nvn_texdesc){NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA8SN, NVN_TEXTURE_FLAGS_SPARSE,
                                1, 257, 171, 5, 4}, 1, 1, (NVNcopyRegion){13, 5, 1, 109, 76, 2});
        read_area((nvn_texdesc){NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA_ASTC_8x8_SRGB, NVN_TEXTURE_FLAGS_SPARSE,
                                1, 1040, 544, 3, 4}, 0, 1, (NVNcopyRegion){24, 40, 0, 1016, 504, 2});
        read_area((nvn_texdesc){NVN_TEXTURE_TARGET_3D, NVN_FORMAT_RGBA8SN, NVN_TEXTURE_FLAGS_SPARSE,
                                1, 113, 75, 13, 3}, 1, 0, (NVNcopyRegion){3, 7, 1, 53, 30, 5});
        read_area((nvn_texdesc){NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGB8, 0,
                                1, 47, 57, 1, 1}, 0, 0, (NVNcopyRegion){3, 6, 0, 44, 5, 1});
        read_area((nvn_texdesc){NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8SN, NVN_TEXTURE_FLAGS_LINEAR,
                                1, 47, 57, 1, 1, 256}, 0, 0, (NVNcopyRegion){2, 4, 0, 23, 10, 1});
        read_area((nvn_texdesc){NVN_TEXTURE_TARGET_2D, NVN_FORMAT_RGBA8SN, NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET,
                                1, 47, 57, 1, 1}, 0, 0, (NVNcopyRegion){2, 4, 0, 23, 10, 1});
    }

    // The last layer of this texture has a byte offset above the 32-bit range.
    tex_t t = {.d = {NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_BPTC_UFLOAT, NVN_TEXTURE_FLAGS_SPARSE,
                     1, 8192, 8192, 68, 12}, .pool = &test_pool, .mem = (uint8_t *)(uintptr_t)region_address};
    nvn_tex_layout(&t.d, &t.L);
    region_size = t.L.size;
    assert(67 * t.L.layer_size > (1ull << 32));
    region_gathered = scratch_bytes = 0;
    uint8_t out[16] = {0};
    count_scratch = 1;
    mtl_read_texels(&t, 0, 67, &(NVNcopyRegion){0, 0, 0, 4, 4, 1}, out, 16, 16);
    count_scratch = 0;
    assert(!scratch_bytes && region_gathered && region_gathered <= 512);
    for (int i = 0; i < 16; i++) assert(out[i] == 0x49);
}
