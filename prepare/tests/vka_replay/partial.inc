static VkBufferImageCopy sent;
static uint8_t pixels[32];
static void rows_sent(VkCommandBuffer cb, VkBuffer buf, VkImage image, VkImageLayout layout,
                      uint32_t n, const VkBufferImageCopy *cp) {
    assert(n == 1);
    sent = *cp;
    memcpy(pixels, staging, sizeof pixels);
    test_time++;
}
static void partial_pages(int bands) {
    vk.vkCmdCopyBufferToImage = rows_sent;
    allow_scratch = 1;
    size_t page = getpagesize();
    size_t size=1<<20;
    uint8_t *mem=mmap(NULL,size,PROT_READ | PROT_WRITE,MAP_PRIVATE | MAP_ANONYMOUS,-1,0);
    assert(mem!=MAP_FAILED && page*4<=size);
    memset(mem,0x35,size); memset(mem+2*page,0x79,page);
    gap_start=(uintptr_t)(mem+page);
    assert(!mprotect(mem+page,page,PROT_NONE));
    tex_t t={.mem=mem,.L={.size=size}};
    vka_img im={.levels=1,.layers=1,.depth=1,.L=t.L,.f={.bw=1,.bh=1,.bpb=1}};
    if (bands) {
        count_scratch = 1;
        assert(!upload_bands_tracked(&im,&t,0,0,size,7));
        assert(!scratch_bytes && !gap_bytes && !row_bytes && !im.stamp);
        assert(!mprotect(mem+page,page,PROT_READ)); gap_start=0;
        im.w=im.h=t.d.width=t.d.height=1024;
        t.d.format=NVN_FORMAT_R8; t.d.target=NVN_TEXTURE_TARGET_2D;
        t.d.levels=t.d.depth=t.d.samples=1;
        nvn_tex_layout(&t.d,&t.L);
        im.d=t.d; im.L=t.L;
        assert(upload_bands_tracked(&im,&t,vka_rp_cb(),0,size,7) && im.stamp==7);
    } else {
        uint8_t *out=staging;
        t.d.flags=NVN_TEXTURE_FLAGS_LINEAR;
        t.L.size=im.L.size=3*page;
        im.h=6; t.d.stride=page/2;
        uint8_t *ref;
        assert(unmapped_content(&t, &ref));
        assert(ref && ref[0]==0x35 && !ref[page] && ref[2*page]==0x79);
        uint64_t total=0, first, again;
        g_reup=3;  // whole or band uploads already recorded
        for (int i=0;i<5;i++) {
            if (i==2) { assert(!mprotect(mem+page,page,PROT_READ)); gap_start=0; memset(ref+page,0x35,page); }
            if (i==4) gap_start=(uintptr_t)mem+size; // no edge hash, still fully mapped
            count_scratch = 1; scratch_bytes = gap_bytes = row_bytes = 0; im.w=t.d.stride-(i%2?16:0);
            assert(upload_rows_tracked(&im,&t,0,page/2,5*page/2,7));
            total+=4*im.w;
            mtl_pkg_stats(&first,&again);
            assert(!first && again==4+i && mtl_upload_bytes()==total);
            assert(mtl_upload_ns_take()>0 && !mtl_upload_ns_take());
            assert(im.stamp==7 && sent.imageOffset.y==1 && sent.imageExtent.height==4);
            assert(!scratch_bytes && row_bytes==4*im.w && gap_bytes==(i<2 ? 2*im.w : 0));
            for (int y=0;y<4;y++) assert(!memcmp(out+y*im.w, ref+(y+1)*t.d.stride, im.w));
        }
        // A pending fill supplies the first pixel. The CPU edited the second.
        // A plain row copy would put the old first pixel back into the image.
        t.L.size=im.L.size=t.d.stride=32; im.f.bpb=16; im.w=2; im.h=1;
        uintptr_t a=(uintptr_t)mem;
        gw_t w={.lo=a, .hi=a+16, .kind=GW_FILL, .value=0x3f800000, .seq=1};
        g_gw=&w; g_ngw=1; g_gwseq=2;
        mem[16]=0x42;
        assert(!upload_rows_tracked(&im,&t,0,16,32,8) && im.stamp==7);
        uint64_t seen;
        uint8_t *merged=gw_content(mem,32,&seen);
        assert(merged && seen==1 && !memcmp(merged,&w.value,4) && merged[16]==0x42);
        free(merged);
        w.lo=a+32; w.hi=a+48;
        assert(upload_rows_tracked(&im,&t,0,16,32,8) && im.stamp==8);
        assert(!memcmp(out,mem,32));
        free(ref);
    }
    assert(!munmap(mem,size));
}

static void copy_pixels(VkCommandBuffer cb, VkImage image, VkImageLayout layout, VkBuffer buf,
                        uint32_t n, const VkBufferImageCopy *cp) {
    assert(buf == (VkBuffer)2 && n == 1);
    memcpy((void *)addressable, pixels, sizeof pixels);
}
static void restore_cpu(const char *mode) {
    static _Alignas(4096) uint8_t page[4096];
    uint8_t *p = page + 512;
    uint64_t a = (uintptr_t)p;
    block_size = 4096;
    track_writes = allow_scratch = 1;
    vk.vkCmdCopyBufferToImage = rows_sent;
    vk.vkCmdCopyImageToBuffer = copy_pixels;
    vka_img im = {.mem=p, .span=p, .inited=1, .samples=1, .from_mem=1, .refs=2,
                  .w=2, .h=1, .levels=1, .layers=1, .depth=1, .f={.bpb=16,.bw=1,.bh=1},
                  .d={.format=NVN_FORMAT_RGBA32F, .flags=NVN_TEXTURE_FLAGS_LINEAR, .width=2, .height=1,
                      .target=NVN_TEXTURE_TARGET_2D, .stride=32, .levels=1, .depth=1, .samples=1}};
    nvn_tex_layout(&im.d, &im.L);
    im.L.size = 32;
    tex_t t = {.mem=p, .d=im.d, .L=im.L};
    gw_t w = {.lo=a, .hi=a+4, .seq=1, .kind=GW_FILL, .value=0x3f800000};
    g_gw = &w;
    fence = 2;
    upload_tracked(&im, &t, vka_rp_cb(), 1);
    page[0]++; generation++;
    assert(img_edges_clean(&im));
    if (!strcmp(mode, "back")) {
        im.gpu_owned = im.wb_pending = 1;
        vka_img *writes[] = {&im};
        g_wb = writes; g_nwb = 1;
        addressable = a; addressable_bytes = 32;
        memcpy(pixels, &w.value, 4);
        vka_tex_writeback(vka_rp_cb(), 2);
        assert(!wbf_follows(1, 1, im.wb_pending, im.wb_fence, 1));
        assert(wbf_follows(1, 1, im.wb_pending, im.wb_fence, 2));
    } else {
        g_ngw = 1; g_gwseq = 2;
        if (!strcmp(mode, "apply")) {
            live_add(&im); g_gw_due = 1;
            vka_tex_gw_apply(vka_rp_cb());
        } else {
            if (!strcmp(mode, "land")) { w.fence = 2; landing = p; }
            upload_tracked(&im, &t, vka_rp_cb(), 1);
        }
        assert(im.gw_seen == 1);
        memcpy(p, &w.value, 4);
        g_ngw = 0;
    }
    done = 2;
    assert(!memcmp(pixels, p, 32) && !memcmp(pixels, &w.value, 4));
    memset(p, 0, 4); generation++;  // CPU resets 1.0 to the original 0.0
    assert(!img_edges_clean(&im));
    upload_tracked(&im, &t, vka_rp_cb(), 0);
    assert(!memcmp(pixels, p, 32));
    page[0]++; generation++;
    assert(img_edges_clean(&im));
}
