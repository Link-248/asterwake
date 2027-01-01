"""Inspect the Vulkan replay's sampled view types and subresource ranges."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.parts import take
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


DM = Path(__file__).resolve().parents[2]
VK = DM / 'runtime/vulkan'
NVN = DM / 'runtime/nvn'


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class MipViews(unittest.TestCase):
    def test_view_types_and_subresource_ranges(self):
        header = (VK / "vka.h").read_text()
        replay = [
            header.split("} vka_img;", 1)[1].split("// The layers", 1)[0],
            take('runtime/vulkan/vka_tex.c', 'view_type'),
            take('runtime/vulkan/vka_tex.c', 'sub_range sparse_base'),
            take('runtime/vulkan/vka_tex.c', 'sparse_layers'),
            take('runtime/vulkan/vka_tex.c', 'swz1 g_fb_im g_fb_sub g_nfb g_fb_reads g_fb_bits fb_bit vka_tex_feedback feedback_levels view_aspect view_of'),
            take('runtime/vulkan/vka_tex.c', 'in_fb_image in_fb'),
            take('runtime/vulkan/vka_tex.c', 'vmemo g_vm g_sm vm_slot vm_current vm_hit'),
            take('runtime/vulkan/vka_tex.c', 'isamp img_samp vka_tex_img_samp vka_tex_memo_stamp vka_tex_read'),
            (VK / 'vka_texkeep.h').read_text().split('#include "vka.h"', 1)[1],
            (VK / 'vka_texkeep.c').read_text().split('uint64_t vka_frame(void);', 1)[1].rsplit('#endif', 1)[0],
            take('runtime/vulkan/vka_tex.c', 'vka_tex_drop_pool'),
            take('runtime/vulkan/vka_tex.c', 'redirty_id redirty_ids sparse_redirty'),
        ]
        harness = r'''
#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
#include <vulkan/vulkan_core.h>
#include "gpu/nvn_obj.h"
#include "vulkan/vka_soft.h"
#define VLOG(...) ((void)0)
#define VLOGQ(g, ...) ((void)0)
#define LOGQ(g, ...) ((void)0)
#define LOG_ON(g) 0
typedef struct { VkFormat vk, view; } vka_fmt;
typedef struct vka_img {
    struct vka_img *par;
    VkImage img; VkImageAspectFlags aspect; VkImageCreateFlags cflags; vka_fmt f; nvn_texdesc d;
    uint32_t base, levels, lvk, vtrack, vmin, layers, w, h, depth, samples;
    nvn_texlayout L; uint64_t bneed; int dcap;
    const void *vpool; const uint8_t *mem;
    uint8_t *vmins;
    int pdead, track; struct { uint64_t size; } m;
    uint64_t serial, last_frame, last_fence; uint32_t smap_n; const void *pool;
} vka_img;
typedef struct { tex_t t; view_t v; uint8_t has_v, img; } treg_ent;
#define VKA_SMAP_IM vka_img
#include "vulkan/vka_smap.h"
static vksm_epochs g_map_epochs;
static vksm g_smap;
static vka_img *g_live[1]; static int g_nlive;
static int park_drop_locked(vka_img *im) { return 0; }
static void live_del(vka_img *im) { assert(g_nlive == 1 && g_live[0] == im); --g_nlive; }
static void unref_locked(vka_img *im) { assert(im->pdead); }
static struct { int replay_hot, descriptor_join, cube_views, image_cube_array; } V;
static smap_ent mapped[4];
static smap_ent *map_get(uint64_t serial) { return &mapped[serial]; }
#define TREG_EACH(id) for (int id = 1; id < g_ntreg; id++)
static treg_ent g_treg[4]; static int g_ntreg=4, *g_tdirty, g_ntd, g_tdcap; static uint8_t *g_tdflag;
static _Atomic uint32_t versions[4], *g_tver=versions, g_tgen;
static void memo_flush(void) { atomic_fetch_add(&g_tgen, 1); }
static void redirty_id(int id);
enum { TEX_IDS = 4, SAMP_IDS = 4 };
static _Atomic uint32_t samp_versions[SAMP_IDS], *g_sver=samp_versions;
static unsigned sampler_calls, fence_calls;
#include "vulkan/vka_bind.h"
typedef struct vka_shader vka_shader;
static int buffer_id = -1, sampler_missing;
static uint64_t recording_fence = 20;
#define VKA_ENV(k, d) (d)
static int vka_tex_id_is_buffer(int id) { return id == buffer_id; }
static uint64_t vka_frame(void) { return 12; }
static int reads, vka_grid_enabled;
static vka_img *grid_image;
static void grid_bound(vka_img *im) { grid_image = im; }
static void gpu_read(vka_img *im, uint64_t frame, uint64_t fence) { assert(im && frame == 12 && !fence); reads++; }
static uint64_t vka_rp_fence(void) { ++fence_calls; return recording_fence; }
static void img_used(vka_img *im) { if (im->last_fence < recording_fence) im->last_fence = recording_fence; }
static VkSampler vka_samp_id_rec(int id) { ++sampler_calls; return sampler_missing ? VK_NULL_HANDLE : (VkSampler)(uintptr_t)2; }
static VkSampler vka_samp_view_rec(int id, const VkFormat *fmt, int count) {
    assert(count == 1 && *fmt == VK_FORMAT_R8_UINT);
    ++sampler_calls; return (VkSampler)(uintptr_t)3;
}
static VkSampler vka_samp_default(void) { return (VkSampler)(uintptr_t)4; }
static void dirty(int **ids, int *n, int *cap, uint8_t **flag, int max, int id) { ++*n; }
static int vka_fmt_of(int f, vka_fmt *out) { return 0; }
static uint32_t view_start, view_count, view_layer, view_layers;
static VkImageViewType view_kind;
static VkImageUsageFlags view_need;
static VkComponentMapping components;
static VkImageView image_view(vka_img *i, VkFormat f, VkImageViewType type, VkImageAspectFlags asp,
                              uint32_t lv, uint32_t nl, uint32_t a, uint32_t na, const VkComponentMapping *m,
                              VkFormat *actual, VkImageUsageFlags need) {
    view_need = need;
    components = m ? *m : (VkComponentMapping){0};
    view_start=lv; view_count=nl; view_kind=type; view_layer=a; view_layers=na;
    return (VkImageView)(uintptr_t)1;
}
// Level zero is complete only in selected layers. Every tail is mapped.
static uint32_t complete;
static uint64_t mapped_end, hole;
static int sparse_levels_on(void) { return 1; }
static int nvn_sparse_mapped(const void *pool, uint64_t a, uint64_t len) {
    const nvn_texlayout *layout=pool;
    assert(len && a+len<=layout->size);
    if (mapped_end) {
        uint64_t start = a % layout->layer_size;
        assert(start + len <= layout->layer_size);
        return start + len <= mapped_end && (!hole || a >= hole + 4096 || a + len <= hole);
    }
    return a%layout->layer_size || (complete & (1u<<(a/layout->layer_size)));
}
static int nvn_sparse_any(const void *pool, uint64_t a, uint64_t len) {
    if (!mapped_end) return nvn_sparse_mapped(pool,a,len);
    for (uint64_t i=0;i<len;i+=4096) if (nvn_sparse_mapped(pool,a+i,1)) return 1;
    return 0;
}
static unsigned walks;
static uint64_t level_offset_counted(const nvn_texdesc *d, unsigned lv) {
    walks++;
    return nvn_tex_level_offset(d,lv);
}
#define nvn_tex_level_offset level_offset_counted
REPLAY
#undef nvn_tex_level_offset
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
int main(void) {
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
    mapped[1].im=&p; mapped[3].im=&c;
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
    uint64_t frame = 0, fence = UINT64_MAX;
    vmemo *slot = vm_slot(3, 1);
    assert(!vka_tex_img_samp(3, 1, 1, 1, &frame, &fence, &view, &sampler) && !fence_calls);
    *slot = (vmemo){.id=3,.dim=1,.im=&c,.v=(VkImageView)(uintptr_t)5,.fmt=VK_FORMAT_R8_UINT,
                    .bucket=vksm_epoch_bucket(3),.epoch=vksm_stamp_of(g_map_epochs,3).value};
    c.last_fence = 21;
    assert(vka_tex_img_samp(3, 1, 1, 1, &frame, &fence, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)3 && view == slot->v && fence_calls == 1);
    assert(c.last_frame == 12 && c.last_fence == 21 && reads == 1 && !grid_image);
    slot->id = 0;
    assert(vka_tex_img_samp(3, 1, 1, 1, &frame, &fence, &view, &sampler));
    assert(sampler_calls == 1 && fence_calls == 1);
    ++samp_versions[1];
    assert(!vka_tex_img_samp(3, 1, 1, 1, &frame, &fence, &view, &sampler));
    slot->id = 3;
    vka_grid_enabled = 1;
    assert(vka_tex_img_samp(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    assert(sampler_calls == 2 && sampler == (VkSampler)(uintptr_t)2);
    assert(grid_image == &c);
    vka_grid_enabled = 0;
    assert(vka_tex_img_samp(3, 0, 1, 0, &frame, &fence, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)4);
    attachment = &p;
    vka_tex_feedback(&attachment,&sub,1);
    assert(!vka_tex_img_samp(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    vka_tex_feedback(NULL,NULL,0);
    assert(vksm_put(&map,3,&c));
    vksm_del(&map,3);
    assert(!vka_tex_img_samp(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    slot->epoch = vksm_stamp_of(g_map_epochs,3).value;
    buffer_id = 3;
    assert(!vka_tex_img_samp(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    buffer_id = -1;
    assert(vka_tex_img_samp(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    sampler_missing = 1;
    assert(!vka_tex_img_samp(3, 2, 1, 0, &frame, &fence, &view, &sampler));
    sampler_missing = 0;
    recording_fence = 22; fence = UINT64_MAX;
    assert(vka_tex_img_samp(3, 2, 1, 0, &frame, &fence, &view, &sampler));
    assert(sampler == (VkSampler)(uintptr_t)2 && c.last_fence == recording_fence);
    // Whatever changes between two draws, a stage's kept textures are what the lookups alone give, and they are really kept
    *slot = (vmemo){.id=3,.dim=1,.im=&c,.v=(VkImageView)(uintptr_t)5,.fmt=VK_FORMAT_R8_UINT,.ver=atomic_load(&g_tver[3]),.gen=atomic_load(&g_tgen),
                    .bucket=vksm_epoch_bucket(3),.epoch=vksm_stamp_of(g_map_epochs,3).value};
    int kept = 0; srand(789);
    for (int i = 0; i < 200000; i++) {
        switch (rand() % 60) {
        case 0: atomic_fetch_add(&g_tver[3], 1); break;
        case 1: atomic_fetch_add(&g_tgen, 1); break;
        case 2: ++samp_versions[1 + rand() % 2]; break;
        case 3: assert(vksm_put(&map, 3, &c)); vksm_del(&map, 3); break;
        case 4: attachment = &c; vka_tex_feedback(&attachment, &sub, 1); break;
        case 5: case 6: vka_tex_feedback(NULL, NULL, 0); break;
        case 7: case 11: recording_fence++; break;
        case 8: case 9: case 10: slot->ver = atomic_load(&g_tver[3]); slot->gen = atomic_load(&g_tgen); slot->epoch = vksm_stamp_of(g_map_epochs, 3).value; break;   // resolved again
        }
        const vka_shader *sh = (const vka_shader *)(uintptr_t)(16 + 16 * !(rand() % 8));
        vka_res r[2] = {{.what = VKA_R_BUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},
                        {.what = VKA_R_TEX, .desc = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .dim = 1, .tid = 3, .sid = rand() % 8 ? 1 : rand() % 3}};
        if (!(rand() % 50)) r[0].desc = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        vka_texkeep_check(1, sh, r, 2, 0); const texkeep *k = vka_texkeep(1);
        assert(!k || c.last_fence >= recording_fence);
        uint64_t f = 0, e = UINT64_MAX; VkDescriptorImageInfo ii[2] = {{0}};
        int got = vka_tex_img_samp(3, r[1].sid, 1, 0, &f, &e, &ii[1].imageView, &ii[1].sampler);
        if (k) { assert(got && k->nt == 1 && k->t[0].ii.imageView == ii[1].imageView && k->t[0].ii.sampler == ii[1].sampler); kept++; }
        else vka_texkeep_fill(1, sh, r, 2, 0, ii);
    }
    assert(kept > 20000);
    vka_tex_feedback(NULL, NULL, 0); recording_fence = 22;
    c.pool = &c; g_live[0] = &c; g_nlive = 1;
    V.descriptor_join = 1;   // (the joined image and sampler memo goes with the pool)
    vka_tex_drop_pool(c.pool);
    assert(c.pdead && !g_nlive);
    assert(!vka_tex_img_samp(3, 1, 1, 0, &frame, &fence, &view, &sampler));
    free(map.e);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / "views.c"
            exe = Path(tmp) / "views"
            c.write_text(harness.replace("REPLAY", "\n".join(replay)))
            subprocess.run(["cc", "-std=gnu11", *INCLUDES, "-I", str(DM / "third_party/vulkan-headers/include"),
                            "-I", str(VK), "-I", str(NVN), "-I", str(Path(__file__).resolve().parents[2] / 'runtime/gpu'),
                            str(c), str(NVN.parent / "gpu/nvn_tex.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
