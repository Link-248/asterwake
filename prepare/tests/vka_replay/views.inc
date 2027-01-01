static void cube_views(int enabled) {
    const int pool = -1;
    const VkImageViewType flat = VK_IMAGE_VIEW_TYPE_2D_ARRAY, cube = VK_IMAGE_VIEW_TYPE_CUBE,
                          array = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    vka_img im = {.img=(VkImage)(uintptr_t)1, .aspect=VK_IMAGE_ASPECT_COLOR_BIT,
                  .cflags=VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, .w=64, .h=64, .layers=6, .levels=1, .samples=1};
    im.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_CUBEMAP_ARRAY, .width=64, .height=64, .depth=6, .levels=1};
    treg_ent e = {0};
    e.t.d=im.d;
    V.cube_views=enabled; V.image_cube_array=1;
#define CHECK_VIEW(want, storage, kind, first, count) do { \
    VkImageView result=view_of(&e, &im, want, storage, VK_FORMAT_UNDEFINED, NULL); \
    uint32_t expected=(count); \
    assert(!!result == !!expected); \
    if (result) { assert(view_kind == (kind)); assert(view_layer == (first)); assert(view_layers == (count)); } \
} while (0)
    CHECK_VIEW(array, 0, array, 0, 6);      // direct binding knows the shader type
    CHECK_VIEW(flat, 0, flat, 0, 6);
    CHECK_VIEW(pool, 0, enabled ? array : flat, 0, 6);
    V.image_cube_array=0;
    CHECK_VIEW(pool, 0, flat, 0, 6);
    V.image_cube_array=1; im.cflags=0;     // square, but created without cube compatibility
    CHECK_VIEW(pool, 0, flat, 0, 6);
    im.cflags=VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    e.img=1; CHECK_VIEW(pool, 0, flat, 0, 6); // RegisterImage also calls view_of with storage=0
    e.img=0; CHECK_VIEW(pool, 1, flat, 0, 6);
    im.layers=im.d.depth=e.t.d.depth=12;
    CHECK_VIEW(pool, 0, array, 0, 12);
    e.has_v=1; e.v.set_layers=1; e.v.min_layer=6; e.v.nlayers=6;
    CHECK_VIEW(pool, 0, enabled ? array : flat, 6, 6);
    e.v.nlayers=0; CHECK_VIEW(pool, 0, enabled ? array : flat, 6, 6); // all remaining faces
    e.v.min_layer=12; CHECK_VIEW(pool, 0, flat, 0, 0);
    e.v.min_layer=6;
    e.v.nlayers=5; CHECK_VIEW(pool, 0, flat, 6, 5);
    e.v.nlayers=7; CHECK_VIEW(pool, 0, flat, 6, 6); // clipped range
    e.v.nlayers=6; e.v.set_target=1; e.v.target=NVN_TEXTURE_TARGET_2D_ARRAY;
    CHECK_VIEW(pool, 0, flat, 6, 6);

    // A six-face 2D array registered with an explicit cube view of one cube.
    im.layers=im.d.depth=e.t.d.depth=6;
    im.d.target=e.t.d.target=NVN_TEXTURE_TARGET_2D_ARRAY;
    e.v.min_layer=0; e.v.nlayers=1; e.v.target=NVN_TEXTURE_TARGET_CUBEMAP;
    CHECK_VIEW(pool, 0, enabled ? cube : flat, 0, enabled ? 6 : 1);
    CHECK_VIEW(cube, 0, cube, 0, enabled ? 6 : 0);
    CHECK_VIEW(flat, 0, flat, 0, 1);
    CHECK_VIEW(cube, 1, cube, 0, 0);
    e.v.min_layer=1; CHECK_VIEW(pool, 0, flat, 1, 1);
    e.v.min_layer=0; im.cflags=0; CHECK_VIEW(pool, 0, flat, 0, 1);
    im.cflags=VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    e.img=1; CHECK_VIEW(pool, 0, flat, 0, 1);
    e.img=0; e.v.set_target=0; CHECK_VIEW(pool, 0, flat, 0, 1);
    im.d.target=e.t.d.target=NVN_TEXTURE_TARGET_CUBEMAP;
    CHECK_VIEW(pool, 0, flat, 0, 1); // a single face without a cube override
    e.v.set_layers=0; CHECK_VIEW(pool, 0, cube, 0, 6);
    im.d.target=e.t.d.target=NVN_TEXTURE_TARGET_2D_ARRAY;
    CHECK_VIEW(pool, 0, flat, 0, 6);
    e.v.set_target=1; e.v.target=NVN_TEXTURE_TARGET_CUBEMAP_ARRAY;
    CHECK_VIEW(pool, 0, enabled ? array : flat, 0, 6);
#undef CHECK_VIEW
}
static void expect_view(vka_img *im, int base, int count, unsigned start, unsigned levels) {
    treg_ent e = {0};
    e.t.d=im->d;
    if (base >= 0) { e.has_v=1; e.v.set_levels=1; e.v.base_level=base; e.v.nlevels=count; }
    VkImageView v=view_of(&e, im, VK_IMAGE_VIEW_TYPE_2D, 0, VK_FORMAT_UNDEFINED, NULL);
    assert((v != VK_NULL_HANDLE) == (levels > 0));
    if (levels) { assert(view_start == start); assert(view_count == levels); }
}
// One slice of a volume as a 2D texture (a texture view of a 3D texture): the view's first layer is the slice, and a level has half the slices of the one above.
static void slice_views(void) {
    vka_img im={.img=(VkImage)(uintptr_t)1,.aspect=VK_IMAGE_ASPECT_COLOR_BIT,.samples=1,.w=32,.h=32,.depth=8,.layers=1,.levels=3,
                .cflags=VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT|VK_IMAGE_CREATE_2D_VIEW_COMPATIBLE_BIT_EXT};
    im.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_3D,.width=32,.height=32,.depth=8,.levels=3};
    treg_ent e={.has_v=1}; e.t.d=im.d;
    e.v=(view_t){.set_layers=1,.min_layer=5,.nlayers=1,.set_target=1,.target=NVN_TEXTURE_TARGET_2D};
    const int flat=VK_IMAGE_VIEW_TYPE_2D;
    assert(view_of(&e,&im,flat,0,VK_FORMAT_UNDEFINED,NULL) && view_kind==flat && view_layer==5 && view_layers==1 && view_start==0 && view_count==1);
    e.v.min_layer=8; assert(!view_of(&e,&im,flat,0,VK_FORMAT_UNDEFINED,NULL));   // past the last slice
    e.v.set_levels=1; e.v.base_level=1; e.v.nlevels=1;
    e.v.min_layer=3; assert(view_of(&e,&im,flat,0,VK_FORMAT_UNDEFINED,NULL) && view_layer==3 && view_start==1);
    e.v.min_layer=4; assert(!view_of(&e,&im,flat,0,VK_FORMAT_UNDEFINED,NULL));
    e.v.min_layer=0; im.cflags=0; assert(!view_of(&e,&im,flat,0,VK_FORMAT_UNDEFINED,NULL));   // a driver without 2D views of volumes
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_3D,0,VK_FORMAT_UNDEFINED,NULL) && view_kind==VK_IMAGE_VIEW_TYPE_3D);
    vka_img *target=&im;
    VkImageSubresourceLayers sub={im.aspect,1,2,1};
    e.has_v=0;
    vka_tex_feedback(&target,&sub,1);
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_3D,0,VK_FORMAT_UNDEFINED,NULL) && view_count==1);
    vka_tex_feedback(NULL,NULL,0);
}
// Sampling another layer of a texture never reads the attached subresource.
static void layer_feedback(void) {
    vka_img im={.img=(VkImage)(uintptr_t)1,.aspect=VK_IMAGE_ASPECT_COLOR_BIT,.samples=1,
                .w=128,.h=128,.layers=12,.levels=4,.cflags=VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT};
    im.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_2D_ARRAY,.levels=4,.depth=12};
    vka_img *target=&im;
    VkImageSubresourceLayers sub={im.aspect,1,0,1};
    vka_tex_feedback(&target,&sub,1); // render to level 1 of layer 0
    treg_ent e={.has_v=1}; e.t.d=im.d;
    e.v=(view_t){.set_layers=1,.min_layer=1,.nlayers=1};
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_2D,0,VK_FORMAT_UNDEFINED,NULL));
    assert(view_layer==1 && view_start==0 && view_count==4);
    e.v.min_layer=0;
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_2D,0,VK_FORMAT_UNDEFINED,NULL));
    assert(view_layer==0 && view_start==0 && view_count==1);
    assert(!g_fb_reads);  // level 1 was excluded from the sampled view
    e.v.set_levels=1; e.v.base_level=1; e.v.nlevels=1; e.v.min_layer=1;
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_2D,0,VK_FORMAT_UNDEFINED,NULL) && !g_fb_reads);
    e.v.min_layer=0;
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_2D,0,VK_FORMAT_UNDEFINED,NULL) && g_fb_reads==im.aspect);
    e.v.set_levels=0;
    // The first cube ends just before the attachment. The second overlaps it.
    sub.baseArrayLayer=6; sub.layerCount=2;
    vka_tex_feedback(&target,&sub,1);
    assert(!g_fb_reads);
    e.v.nlayers=6;
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_CUBE,0,VK_FORMAT_UNDEFINED,NULL) && view_count==4);
    e.v.min_layer=6;
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_CUBE,0,VK_FORMAT_UNDEFINED,NULL) && view_count==1);
    e.v.min_layer=7; e.v.nlayers=2;
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_2D_ARRAY,0,VK_FORMAT_UNDEFINED,NULL) && view_count==1);
    e.v.min_layer=8;
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_2D_ARRAY,0,VK_FORMAT_UNDEFINED,NULL) && view_count==4);
    // Both targets are in range by level. Only the second overlaps the sampled layers.
    VkImageSubresourceLayers pair[2]={sub,{im.aspect,3,8,1}};
    vka_img *both[]={&im,&im};
    vka_tex_feedback(both,pair,2);
    assert(view_of(&e,&im,VK_IMAGE_VIEW_TYPE_2D_ARRAY,0,VK_FORMAT_UNDEFINED,NULL) && view_count==3);
    vka_tex_feedback(NULL,NULL,0);
}
static void sparse_views(void) {
    uint8_t limits[]={0,1,0,0,0,0,2,2,2,2,2,2};
    vka_img im={.img=(VkImage)(uintptr_t)1,.aspect=VK_IMAGE_ASPECT_COLOR_BIT,.samples=1,
                .w=128,.h=128,.layers=12,.levels=3,.vtrack=1,.vmin=2,.vmins=limits,
                .cflags=VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT};
    im.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_2D_ARRAY,.levels=3,.depth=12};
    treg_ent e={.has_v=1}; e.t.d=im.d;
    const int flat=VK_IMAGE_VIEW_TYPE_2D, array=VK_IMAGE_VIEW_TYPE_2D_ARRAY;
#define LEVELS(kind, storage, first, count) do { \
    assert(view_of(&e,&im,kind,storage,VK_FORMAT_UNDEFINED,NULL)); \
    assert(view_start==(first) && view_count==(count)); \
} while(0)
    LEVELS(array,0,2,1);
    LEVELS(flat,0,0,3); // a 2D read uses just layer zero
    e.v.set_layers=1; e.v.min_layer=1; e.v.nlayers=1;
    LEVELS(array,0,1,2);
    LEVELS(flat,1,0,1); // storage keeps its requested level
    e.img=1; LEVELS(flat,0,2,1); // explicit sampled binding of that registration
    e.v.set_swizzle=1;
    e.v.swz[0] = NVN_TEXTURE_SWIZZLE_ONE;
    LEVELS(-1,0,0,1);  // the actual RegisterImage slot
    assert(view_need==VK_IMAGE_USAGE_STORAGE_BIT && components.r==VK_COMPONENT_SWIZZLE_IDENTITY);
    im.vtrack=0;
    LEVELS(-1,0,0,1);
    e.img=0;
    LEVELS(-1,0,0,3);
    assert(view_need==VK_IMAGE_USAGE_SAMPLED_BIT && components.r==VK_COMPONENT_SWIZZLE_ONE);
    im.vtrack=1;
    e.v.set_swizzle=0;
    e.v.min_layer=0; e.v.nlayers=6;
    LEVELS(VK_IMAGE_VIEW_TYPE_CUBE,0,1,2);
    e.v.nlayers=12;
    LEVELS(VK_IMAGE_VIEW_TYPE_CUBE,0,1,2); // narrowed by the actual descriptor type
    LEVELS(VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,0,2,1);
    e.v.nlayers=2;
    LEVELS(array,0,1,2);
    e.v.set_levels=1; e.v.base_level=0; e.v.nlevels=1;
    LEVELS(flat,0,0,1);
    e.v.set_levels=0;
    im.base=1; im.levels=2;
    LEVELS(flat,0,0,2); // allocated levels still bound the view
    im.vmins=NULL;
    LEVELS(flat,0,1,1); // conservative on allocation failure
    // Use the guest layout and the actual upload limits as well as view selection.
    im.base=0; im.levels=2; im.w=im.h=256;
    im.d=e.t.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_CUBEMAP_ARRAY,.format=NVN_FORMAT_RGBA8,
        .flags=NVN_TEXTURE_FLAGS_SPARSE,.width=256,.height=256,.depth=12,.levels=2};
    nvn_tex_layout(&im.d,&im.L);
    assert(im.L.layers==12 && im.L.size<128*1024*1024);
    im.vpool=&im.L;
    complete=0x3f;
    assert(!sparse_base(im.vpool,im.mem,&im.d,&im.L,&im.vmin) && im.vmin==1);
    sparse_layers(&im);
    e.v.nlayers=6;
    e.v.set_target=1; e.v.target=NVN_TEXTURE_TARGET_CUBEMAP;
    LEVELS(-1,0,0,2);
    assert(view_kind==VK_IMAGE_VIEW_TYPE_CUBE && view_layer==0 && view_layers==6);
    e.v.set_target=0;
    LEVELS(VK_IMAGE_VIEW_TYPE_CUBE,0,0,2);
    e.v.min_layer=6;
    LEVELS(VK_IMAGE_VIEW_TYPE_CUBE,0,1,1);
    e.v.min_layer=0; e.v.nlayers=12;
    LEVELS(VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,0,1,1);
    complete=0x1f; // one missing face makes the first cube incomplete
    assert(sparse_layers(&im));
    LEVELS(VK_IMAGE_VIEW_TYPE_CUBE,0,1,1);
    LEVELS(flat,0,0,2);
    free(im.vmins);
    for (int i=0; i<2; i++) {
        im.vmins=NULL;
        im.d.target=i ? NVN_TEXTURE_TARGET_1D_ARRAY : NVN_TEXTURE_TARGET_CUBEMAP;
        im.d.height=i ? 6 : 256; im.d.width=i ? 16384 : 256; im.d.depth=1;
        im.w=im.d.width; im.h=i ? 1 : 256;
        e.t.d=im.d;
        nvn_tex_layout(&im.d,&im.L);
        assert(im.L.layers==6);
        im.layers=6; e.v.nlayers=6;
        assert(!sparse_base(im.vpool,im.mem,&im.d,&im.L,&im.vmin) && im.vmin==1);
        assert(sparse_layers(&im));
        LEVELS(flat,0,0,2);
        LEVELS(i ? array : VK_IMAGE_VIEW_TYPE_CUBE,0,1,1);
        e.v.min_layer=5; e.v.nlayers=1;
        LEVELS(flat,0,1,1);
        e.v.min_layer=0;
        free(im.vmins);
    }
    // Two 384 KiB strides, but only 256 + 64 + 16 KiB of level storage apiece.
    im.d=e.t.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_2D_ARRAY,.format=NVN_FORMAT_RGBA8,
        .flags=NVN_TEXTURE_FLAGS_SPARSE,.width=256,.height=256,.depth=2,.levels=3};
    nvn_tex_layout(&im.d,&im.L);
    im.w=im.h=256; im.layers=2; im.levels=3; im.vmins=NULL;
    e.v=(view_t){.set_layers=1,.nlayers=2};
    mapped_end=336*1024;
    assert(im.L.layer_size==384*1024 && nvn_tex_level_offset(&im.d,3)==mapped_end);
    walks=0;
    assert(!sparse_base(im.vpool,im.mem,&im.d,&im.L,&im.vmin) && im.vmin==0);
    assert(walks<=6); // one initial probe and one per level, independent of the layer count
    assert(!sparse_layers(&im) && !im.vmins);
    LEVELS(array,0,0,3);
    // Removing the last data page of the second layer still excludes its fine levels.
    hole=im.L.layer_size+mapped_end-4096;
    assert(!sparse_base(im.vpool,im.mem,&im.d,&im.L,&im.vmin) && im.vmin==2);
    assert(sparse_layers(&im));
    LEVELS(array,0,2,1);
    LEVELS(flat,0,0,3);
    e.v.min_layer=1; e.v.nlayers=1;
    LEVELS(flat,0,2,1);
    // A hole at the end of level 0 only excludes that level.
    hole=im.L.layer_size+256*1024-4096;
    assert(!sparse_base(im.vpool,im.mem,&im.d,&im.L,&im.vmin) && im.vmin==1);
    assert(sparse_layers(&im));
    LEVELS(flat,0,1,2);
    free(im.vmins);
    // A short tail shares the last 4 KiB page with padding. It still needs that page.
    im.vmins=NULL; im.d.levels=e.t.d.levels=im.levels=6;
    nvn_tex_layout(&im.d,&im.L);
    uint64_t end=nvn_tex_level_offset(&im.d,6);
    assert(end%4096);
    mapped_end=(end+4095)&~4095ull;
    hole=0;
    assert(!sparse_base(im.vpool,im.mem,&im.d,&im.L,&im.vmin) && im.vmin==0);
    hole=im.L.layer_size+mapped_end-4096;
    assert(!sparse_base(im.vpool,im.mem,&im.d,&im.L,&im.vmin) && im.vmin==5);
    walks=0;
    assert(sparse_layers(&im) && im.vmins[0]==0 && im.vmins[1]==5);
    assert(walks<=2*im.levels);
    // With one incomplete layer in a wide array the complete layers share the same offsets.
    free(im.vmins); im.vmins=NULL; im.layers=im.d.depth=68;
    nvn_tex_layout(&im.d,&im.L);
    walks=0;
    assert(sparse_layers(&im) && im.vmins[0]==0 && im.vmins[1]==5 && im.vmins[67]==0);
    assert(walks<=2*im.levels);
    free(im.vmins);
    hole=mapped_end=0;
#undef LEVELS
}
static void views(void) {
    inspect_views = 1;
    set_number("DM_VK_BIND_SLOTS", 1);
    frame = 12;
    fence = 20;
    vk.vkCreateSampler = create_sampler;
    g_nsamp_slots = 16;
    V.props.limits.maxSamplerAllocationCount = 64;
    mtl_reg_samp(1, &(samp_par){.magf = NVN_MAG_FILTER_LINEAR});
    static treg_ent entries[4];
    static _Atomic uint32_t versions[4];
    static _Atomic uint8_t buffers[4];
    g_treg = entries; g_ntreg = 4; g_tver = versions; g_tisbuf = buffers;
    slice_views();
    layer_feedback();
    sparse_views();
    cube_views(0); cube_views(1); cube_views(0);
    vka_img p={.img=(VkImage)(uintptr_t)1,.aspect=VK_IMAGE_ASPECT_DEPTH_BIT,.levels=4,.layers=1};
    p.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_2D,.format=0x33,.flags=0xc,.samples=1,
                      .width=7168,.height=7168,.depth=1,.levels=4};
    vka_img c=p;
    c.par=&p; c.d.width/=2; c.d.height/=2; c.d.levels=1;
    unsigned k=0; assert(nvn_tex_level_of(&p.d,&c.d,nvn_tex_parent_off(&c.d,1),&k) && k==1);
    c.lvk=k;
    expect_view(&p,-1,0,0,4);
    expect_view(&c,-1,0,1,1);
    expect_view(&c,0,3,1,1);
    expect_view(&c,1,1,0,0);
    uint32_t level=0; assert(vka_img_lv(&c,&level) && level==1);
    level=1; assert(!vka_img_lv(&c,&level));
    c.d.levels=2;
    assert(nvn_tex_level_of(&p.d,&c.d,nvn_tex_parent_off(&c.d,1),&k));
    expect_view(&c,-1,0,1,2); expect_view(&c,1,0,2,1);
    vka_img *attachment=&c;
    level=0; assert(vka_img_lv(&c,&level));
    VkImageSubresourceLayers sub={p.aspect,level,0,1};
    vka_tex_feedback(&attachment,&sub,1);
    V.replay_hot = 1; vka_tex_feedback(&attachment,&sub,1);
    assert(in_fb(&p)); expect_view(&p,-1,0,0,1);
    vka_img other={.img=(VkImage)(uintptr_t)2}, outside={.img=(VkImage)(uintptr_t)65};
    vka_img *two[2]={&other,&c}; VkImageSubresourceLayers levels[2]={{p.aspect,0,0,1},sub};
    vka_tex_feedback(two,levels,2);
    assert(in_fb(&p) && in_fb(&other) && !in_fb(&outside));
    vka_tex_feedback(NULL,NULL,0);
    assert(!in_fb(&p)); expect_view(&p,-1,0,0,4);
    p.base=2; p.levels=2; expect_view(&p,-1,0,0,2); expect_view(&p,0,1,0,1);
    p.vtrack=1; p.vmin=3; expect_view(&p,-1,0,1,1);
    g_treg[1].t.serial=1; g_treg[2].t.serial=1; g_treg[3].t.serial=3;
    assert(vksm_put(&g_smap, 1, &p) && vksm_put(&g_smap, 3, &c));
    vmemo old={.id=1,.dim=1,.im=&p}, alias={.id=2,.dim=1,.im=&p}, unrelated={.id=3,.dim=1,.im=&c};
    assert(vm_hit(&old,1,1) && vm_hit(&alias,2,1));
    p.vmin=2;
    assert(redirty_ids(&p)==2 && g_ntd==2);
    assert(!vm_hit(&old,1,1) && !vm_hit(&alias,2,1) && vm_hit(&unrelated,3,1));
    expect_view(&p,-1,0,0,2);
    vksm map = {.epochs = g_map_epochs};
    assert(vksm_put(&map, 3, &c));
    unrelated.bucket = vksm_epoch_bucket(3); unrelated.epoch = vksm_stamp_of(g_map_epochs, 3).value;
    assert(vm_hit(&unrelated,3,1));
    vksm_del(&map,3);
    assert(!vm_hit(&unrelated,3,1));
    VkImageView view;
    VkSampler sampler;
    uint64_t cur = 0, pending = UINT64_MAX;
    vmemo *slot = vm_slot(3, 1);
    assert(!vka_tex_img_samp(3, 1, 1, 1, &cur, &pending, &view, &sampler) && !fence_calls);
    *slot = (vmemo){.id=3,.dim=1,.im=&c,.v=(VkImageView)(uintptr_t)5,.fmt=VK_FORMAT_R8_UINT,
                    .bucket=vksm_epoch_bucket(3),.epoch=vksm_stamp_of(g_map_epochs,3).value};
    c.last_fence = 21; c.gpu_again = 1;
    assert(vka_tex_img_samp(3, 1, 1, 1, &cur, &pending, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)1 && view == slot->v && fence_calls == 1);
    assert(c.last_frame == 12 && c.last_fence == 21 && !c.gpu_again && !grid_image);
    slot->id = 0;
    assert(vka_tex_img_samp(3, 1, 1, 1, &cur, &pending, &view, &sampler));
    assert(created == 1 && fence_calls == 1);
    ++g_sver[1];
    assert(!vka_tex_img_samp(3, 1, 1, 1, &cur, &pending, &view, &sampler));
    slot->id = 3;
    vka_grid_enabled = 1;
    assert(vka_tex_img_samp(3, 1, 1, 0, &cur, &pending, &view, &sampler));
    assert(created == 2 && sampler == (VkSampler)(uintptr_t)2);
    assert(grid_image == &c);
    vka_grid_enabled = 0;
    assert(vka_tex_img_samp(3, 0, 1, 0, &cur, &pending, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)3);
    attachment = &p;
    vka_tex_feedback(&attachment,&sub,1);
    assert(!vka_tex_img_samp(3, 1, 1, 0, &cur, &pending, &view, &sampler));
    vka_tex_feedback(NULL,NULL,0);
    assert(vksm_put(&map,3,&c));
    vksm_del(&map,3);
    assert(!vka_tex_img_samp(3, 1, 1, 0, &cur, &pending, &view, &sampler));
    slot->epoch = vksm_stamp_of(g_map_epochs,3).value;
    buffers[3] = 1;
    assert(!vka_tex_img_samp(3, 1, 1, 0, &cur, &pending, &view, &sampler));
    buffers[3] = 0;
    assert(vka_tex_img_samp(3, 1, 1, 0, &cur, &pending, &view, &sampler));
    // ID 256 has not been registered yet.
    assert(!vka_tex_img_samp(3, 256, 1, 0, &cur, &pending, &view, &sampler));
    mtl_reg_samp(256, &(samp_par){.magf = NVN_MAG_FILTER_LINEAR});
    fence = 22; pending = UINT64_MAX;
    assert(vka_tex_img_samp(3, 256, 1, 0, &cur, &pending, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)2 && c.last_fence == fence);
    // Whatever changes between two draws, a stage's kept textures are what the lookups alone give, and they are really kept
    *slot = (vmemo){.id=3,.dim=1,.im=&c,.v=(VkImageView)(uintptr_t)5,.fmt=VK_FORMAT_R8_UINT,.ver=atomic_load(&g_tver[3]),.gen=atomic_load(&g_tgen),
                    .bucket=vksm_epoch_bucket(3),.epoch=vksm_stamp_of(g_map_epochs,3).value};
    int kept = 0; srand(789);
    for (int i = 0; i < 200000; i++) {
        switch (rand() % 60) {
        case 0: atomic_fetch_add(&g_tver[3], 1); break;
        case 1: atomic_fetch_add(&g_tgen, 1); break;
        case 2: ++g_sver[rand() % 2 ? 1 : 256]; break;
        case 3: assert(vksm_put(&map, 3, &c)); vksm_del(&map, 3); break;
        case 4: attachment = &c; vka_tex_feedback(&attachment, &sub, 1); break;
        case 5: case 6: vka_tex_feedback(NULL, NULL, 0); break;
        case 7: case 11: fence++; break;
        case 8: case 9: case 10: slot->ver = atomic_load(&g_tver[3]); slot->gen = atomic_load(&g_tgen); slot->epoch = vksm_stamp_of(g_map_epochs, 3).value; break;   // resolved again
        }
        const vka_shader *sh = (const vka_shader *)(uintptr_t)(16 + 16 * !(rand() % 8));
        vka_res r[2] = {{.what = VKA_R_BUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},
                        {.what = VKA_R_TEX, .desc = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .dim = 1, .tid = 3, .sid = rand() % 8 ? 1 : rand() % 2 ? 0 : 256}};
        if (!(rand() % 50)) r[0].desc = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        vka_texkeep_check(1, sh, r, 2, 0); const texkeep *k = vka_texkeep(1);
        assert(!k || c.last_fence >= fence);
        uint64_t f = 0, e = UINT64_MAX; VkDescriptorImageInfo ii[2] = {{0}};
        int got = vka_tex_img_samp(3, r[1].sid, 1, 0, &f, &e, &ii[1].imageView, &ii[1].sampler);
        if (k) { assert(got && k->nt == 1 && k->t[0].ii.imageView == ii[1].imageView && k->t[0].ii.sampler == ii[1].sampler); kept++; }
        else vka_texkeep_fill(1, sh, r, 2, 0, ii);
    }
    assert(kept > 20000);
    vka_tex_feedback(NULL, NULL, 0); fence = 22;
    c.refs = 2; c.pool = &c; live_add(&c);
    V.descriptor_join = 1;   // (the joined image and sampler memo goes with the pool)
    vka_tex_drop_pool(c.pool);
    assert(c.pdead && c.refs == 1 && !g_nlive);
    assert(!vka_tex_img_samp(3, 1, 1, 0, &cur, &pending, &view, &sampler));
    free(map.e);
}
