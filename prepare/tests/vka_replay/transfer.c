// Both transfer directions use the same memory and command recorders.
#include "fixture.h"
#include "vka_exec_parts.h"
#include <sys/mman.h>
qstate S;
int g_copy_fmt, g_copy_slices;
uint64_t g_stat_ops;
VkCommandBuffer g_cb;
static int merges, writes, stores, barriers, reads, layered;
static vka_img image;
static unsigned n, packets, moves, errors, opaque;
static uint64_t physical[2], sizes[2];
static int fragmented, hole, reading, ordinary, mixed, sparse_on=1;
static uint8_t parts[2][96], scratch[144], pixels[16];
#define nvn_sparse_copies() sparse_on
uint64_t vka_buffer_run(uint64_t a, uint64_t len, VkBuffer *b, VkDeviceSize *o, uint64_t *p) {
    assert(a>=4092 && a<4108);
    *b=(VkBuffer)parts[a>=4096];
    *o=a<4096 ? 60 : 80;
    *p=ordinary || (mixed && a>=4096) ? a : a<4096 ? 0x1ffc : 0x8000;
    if (a>=4096 && hole) return 0;
    return fragmented && a<4096 ? 4 : len;
}
uint64_t vka_addr_run(uint64_t a, uint64_t len, VkBuffer *b, VkDeviceSize *o) {
    uint64_t p;
    return ordinary ? vka_buffer_run(a,len,b,o,&p) : 0;
}
static void track(uint64_t a, uint64_t len) {
    if(a) { assert(opaque<2); physical[opaque]=a; sizes[opaque++]=len; }
}
static VkBufferImageCopy got[130];
static void regions(VkBuffer buf, unsigned count, const VkBufferImageCopy *r) {
    assert(count && count <= 64 && n + count <= 130);
    if (fragmented) {
        assert(buf==(VkBuffer)scratch && count==1 && r->bufferOffset==128);
        assert(barriers==!reading && moves==(reading?0:2));
        if (reading) memcpy(scratch+128,pixels,16);
        else assert(!memcmp(scratch+128,pixels,16));
    }
    memcpy(got + n, r, count * sizeof *r);
    packets++; n += count;
}
static void move(VkBuffer src, VkBuffer dst, const VkBufferCopy *c) {
    if(fragmented) {
        assert(moves<2 && c->size==(moves?12:4));
        assert((reading?c->dstOffset:c->srcOffset)==(moves?80:60));
        assert((reading?c->srcOffset:c->dstOffset)==(moves?132:128));
        assert(barriers==reading);
        assert((reading?dst:src)==(VkBuffer)parts[moves]);
        assert((reading?src:dst)==(VkBuffer)scratch);
        memcpy((uint8_t *)dst+c->dstOffset,(uint8_t *)src+c->srcOffset,c->size);
        moves++; return;
    }
    assert(c->size == image.f.bpb && c->dstOffset == 128 + 4 * moves);
    assert(c->srcOffset == 32 + moves * c->size);
    moves++;
}
static void to_image(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l, unsigned n, const VkBufferImageCopy *r) {
    regions(b, n, r);
}
static void from_image(VkCommandBuffer cb, VkImage i, VkImageLayout l, VkBuffer b, unsigned count, const VkBufferImageCopy *r) {
    if (r->imageSubresource.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT) {
        assert(got[n-count].bufferOffset == 32u + 256u * merges && count == (merges == 2 ? 1 : 64));
        merges++;
    } else regions(b, count, r);
}
static void move_buffer(VkCommandBuffer cb, VkBuffer s, VkBuffer d, unsigned n, const VkBufferCopy *c) { move(s,d,c); }
static vka_img images[2];
static tex_t src_tex, dst_tex;
static int check_pairs, fail_alloc, phase, layers, raw;
static unsigned width, format_lookups, feature_queries;
static VkFormatFeatureFlags blit_features = ~0u;
static int backing_blits;
static VkImageBlit backing_region;
static int resolves;
static VkImageResolve resolved;
static VkRect2D stored;
static void resolve(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, unsigned n, const VkImageResolve *r) { resolved = *r; resolves++; }
static uint64_t fence, retired;
#define FMT VK_FORMAT_B10G11R11_UFLOAT_PACK32
#define SRGB VK_FORMAT_R8G8B8A8_SRGB
#define UNORM VK_FORMAT_R8G8B8A8_UNORM
typedef struct { VkFormat fmt; unsigned width, height; uint64_t last_use; } image_info;
static image_info slots[64]; static unsigned created;
static VkResult create(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *img) {
    if (fail_alloc) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(created < 64);
    image_info *info = &slots[created++];
    *info = (image_info){ci->format, ci->extent.width, ci->extent.height};
    *img = (VkImage)info;
    return 0;
}
static void copy(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, unsigned n, const VkImageCopy *r) {
    if (src == images[0].img && dst == images[1].img) {
        if (check_pairs) {
            assert(r->srcSubresource.layerCount == 1 && r->dstSubresource.layerCount == 1 && r->extent.depth == 1);
            assert(r->srcSubresource.baseArrayLayer == 2u - layers && r->dstSubresource.baseArrayLayer == 2u + layers);
            layers++; return;
        }
        assert(r->srcSubresource.layerCount == 2 && r->dstSubresource.layerCount == 2);
        raw++; return;
    }
    assert(r->srcSubresource.layerCount == 1 && r->dstSubresource.layerCount == 1);
    if (!phase) {
        assert(src == images[0].img && r->srcSubresource.baseArrayLayer == (g_copy_slices ? 2u - layers : 1u + layers));
        assert(((image_info *)dst)->fmt == FMT && !r->dstSubresource.baseArrayLayer);
        if (layers) assert(barriers);
        phase = 1;
    } else {
        assert(phase == 2 && barriers && dst == images[1].img && r->dstSubresource.baseArrayLayer == 2u + layers);
        assert(((image_info *)src)->fmt == SRGB && !r->srcSubresource.baseArrayLayer);
        phase = 0; layers++;
    }
    barriers = 0;
}
static void blit(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, unsigned n, const VkImageBlit *r, VkFilter fl) {
    if (fail_alloc) {
        assert(src == images[0].img && dst == images[1].img && fl == VK_FILTER_LINEAR);
        assert(r->srcSubresource.baseArrayLayer == 1 && r->dstSubresource.baseArrayLayer == 2);
        backing_region = *r;
        backing_blits++; return;
    }
    image_info *in = (image_info *)src, *out = (image_info *)dst;
    assert(phase == 1 && barriers && fl == VK_FILTER_LINEAR && in->fmt == FMT && out->fmt == SRGB);
    assert(in->width == width && in->height == width);
    if (in->last_use < fence) in->last_use = fence;
    if (out->last_use < fence) out->last_use = fence;
    assert(r->srcOffsets[0].x == (int)width && r->srcOffsets[1].x == 0);
    assert(r->dstOffsets[0].x == 0 && r->dstOffsets[1].x == (int)(width * 2));
    phase = 2; barriers = 0;
}

static void features(VkPhysicalDevice pd, VkFormat fmt, VkFormatProperties *p) {
    feature_queries++;
    p->optimalTilingFeatures = fail_alloc && (fmt == FMT || fmt == SRGB) ? 0 : blit_features;
}

static int depth_draws, inverted;
static VkImageView transfer_view(vka_img *im, uint32_t layer) {
    if (im == &images[0] && !depth_draws) inverted = layer == 2;
    return (VkImageView)1;
}
#define vka_view(im,fmt,t,asp,lv,nl,l,ns,swz) transfer_view(im,l)
static void store(unsigned base, unsigned count, VkRect2D r) {
    if (!layered) assert(base == 5 && count == 129);
    stored = r; stores++;
}
static void written(void) {
    if (layered) assert(reads == g_stat_ops + 1);
    writes++;
}
#define vka_block_store(cb,im,lv,base,num,...) store(base,num,__VA_ARGS__)
#define vka_tex_get(t,cb) (layered ? &images[(t)==&dst_tex] : &image)
#define vka_tex_own(...) ((void)0)
#define vka_tex_soft_copy(...) ((void)0)
#define vka_picture_trace(...) 0
#define vka_staging_kept(...) NULL
#define vka_addr(a,len,b,o,p) (*(o)=32,*(b)=VK_NULL_HANDLE,(a)==0)
int vka_scratch(VkDeviceSize size, VkDeviceSize al, vka_span *out) {
    if (image.f.kind != 5) assert(size == (fragmented ? 16 : 12));
    out->off = 128;
    out->buf = (VkBuffer)scratch;
    return 1;
}
#define vka_tex_gw_opaque(a,len) track(a,len)
#define vka_img_read(s) do { if (layered) { assert((s)==&images[0]); reads++; } } while (0)
#undef vka_img_written
#define vka_img_written(...) written()
#undef vka_img_copied
#define vka_img_copied(...) written()
#undef vka_barrier
#define vka_barrier(...) (++barriers)
#undef VRED
#undef VRED_ONCE
#define VRED(...) (++errors)
#define VRED_ONCE(...) ((void)0)
uint64_t vka_rp_fence(void) { return fence; }
#define vka_imem_free(m) ((void)0)
#define vka_mem_type(...) 0u
#define vka_imem_bind(...) 0
#define vka_img_barrier(...) ((void)0)
#define vka_after(f, fn, arg) do { assert((f) == ((image_info *)(arg)->img)->last_use); retired++; fn(arg); } while (0)
int vka_fmt_of(int fmt, vka_fmt *f) { format_lookups++; *f = (vka_fmt){FMT,FMT,0,0,4,1,1}; return 1; }
#define vka_dyn_invalidate() ((void)0)
#include "vka_copy.c"
static void ranges(void) {
    tex_t t = {0};
    image = (vka_img){.layers=140,.depth=1,.levels=2,.f={.bpb=4,.bw=1,.bh=1},.aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    p_copy_b2t c = {.tex=&t,.r={0,0,2,1,1,129},.has_view=1,
                    .view={.set_layers=1,.min_layer=3,.nlayers=131},.flags=NVN_COPY_FLAGS_MIRROR_Z_BIT};
    copy_bt(&c,1);
    assert(n==64 && got[0].imageSubresource.baseArrayLayer==5);
    n=packets=writes=barriers=0;
    g_copy_slices=1;
    c.flags=0;
    S.copy_stride=12; S.copy_img_stride=36;
    for (int i=0;i<4;i++) {
        c.r.depth=(int[]){1,64,65,129}[i];
        copy_bt(&c,0);
        assert(n==1 && packets==1 && got[0].imageSubresource.baseArrayLayer==5);
        assert(got[0].imageSubresource.layerCount==(unsigned)c.r.depth && got[0].imageExtent.depth==1);
        assert(got[0].bufferRowLength==3 && got[0].bufferImageHeight==(i?3u:1u));
        n=packets=barriers=0;
    }
    S.copy_stride=S.copy_img_stride=0;
    c.flags=NVN_COPY_FLAGS_MIRROR_Z_BIT;
    image.block_writer=1;
    copy_bt(&c,1);
    assert(n==129 && packets==3 && writes==1 && stores==1 && barriers==1);
    for (unsigned z=0; z<n; z++) {
        assert(got[z].bufferOffset==32+z*4 && got[z].imageSubresource.baseArrayLayer==133-z);
        assert(got[z].imageSubresource.layerCount==1 && got[z].imageExtent.depth==1);
    }
    n=packets=0; c.r.depth=130; copy_bt(&c,1);
    c.r.depth=-1; copy_bt(&c,1);
    c.r.depth=1; c.r.zoffset=-1; copy_bt(&c,1);
    assert(!n && !packets && writes==1 && stores==1);
    V.push_desc=1; image.f.kind=5; image.f.vk=VK_FORMAT_D24_UNORM_S8_UINT;
    image.aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    c.r.depth=129; c.r.zoffset=2; copy_bt(&c,0);
    assert(n==129 && packets==3 && merges==3 && got[128].imageSubresource.baseArrayLayer==5);
    t.d.target=image.d.target=NVN_TEXTURE_TARGET_3D;
    image.block_writer=0; image.depth=8; image.layers=1;
    c.view=(view_t){.set_levels=1,.base_level=1};
    c.r.depth=3;
    n=0; copy_bt(&c,0); assert(!n);  // mip 1 has only four slices
    c.r.zoffset=1;
    for (unsigned bytes=1; bytes<=2; bytes++) {
        n=moves=0; image.f.bpb=bytes;
        image.f.kind=bytes==1 ? 4 : 3; image.f.vk=bytes==1 ? VK_FORMAT_S8_UINT : VK_FORMAT_D16_UNORM;
        image.aspect=bytes==1 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        copy_bt(&c,1); assert(moves==3 && n==3);
        for (unsigned z=0; z<n; z++) {
            assert(got[z].bufferOffset==128+4*z && got[z].imageOffset.z==(int)(3-z));
            assert(!got[z].imageSubresource.baseArrayLayer && got[z].imageExtent.depth==1);
        }
    }
    assert(!errors);
    image=(vka_img){.layers=1,.depth=1,.levels=2,.f={.bpb=4,.bw=1,.bh=1},.aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    t.d.target=NVN_TEXTURE_TARGET_2D;
    c=(p_copy_b2t){.tex=&t,.src=4092,.r={0,0,0,4,1,1}};
    n=moves=0; copy_bt(&c,0);
    assert(!errors && n==1 && got[0].bufferOffset==60 && !moves);
    assert(opaque==1 && physical[0]==0x1ffc && sizes[0]==16);
    fragmented=1;
    for(unsigned i=0;i<16;i++) pixels[i]=(uint8_t)(i+1);
    // A direct NVN buffer can span two Vulkan buffers with sparse copies off or on.
    for(int mode=0;mode<3;mode++) for(reading=0;reading<2;reading++) {
        ordinary=mode!=0; sparse_on=mode!=1;
        memset(scratch,0,sizeof scratch); memset(parts,0,sizeof parts);
        if (!reading) { memcpy(parts[0]+60,pixels,4); memcpy(parts[1]+80,pixels+4,12); }
        n=moves=opaque=barriers=0; copy_bt(&c,!reading);
        assert(!errors && n==1 && barriers==2 && moves==2);
        if(reading) {
            assert(opaque==2 && physical[0]==(ordinary?4092:0x1ffc) && physical[1]==(ordinary?4096:0x8000));
            assert(sizes[0]==4 && sizes[1]==12);
            assert(!memcmp(parts[0]+60,pixels,4) && !memcmp(parts[1]+80,pixels+4,12));
        } else assert(!opaque);
    }
    // A hole in either buffer, a disabled sparse mapping or mixed addressing rejects the span.
    for(int mode=0;mode<4;mode++) {
        ordinary=mode==0; hole=mode<2; sparse_on=mode==1 || mode==3; mixed=mode==3;
        n=moves=opaque=barriers=errors=0; copy_bt(&c,1); copy_bt(&c,0);
        assert(errors==2 && !n && !moves && !opaque && !barriers);
    }
    // No direct transfer if a guest stride or the last byte wraps before lookup.
    c.src=0; c.r.height=3;
    fragmented=hole=0;
    S.copy_stride=-4; copy_bt(&c,1);
    S.copy_stride=INT64_MAX-3; copy_bt(&c,0);
    S.copy_stride=0; S.copy_img_stride=INT64_MAX-3;
    image.layers=c.r.depth=3; copy_bt(&c,1);
    S.copy_img_stride=0; S.copy_stride=12; copy_bt(&c,0);
    assert(!n && !moves && !opaque);
    S.copy_stride=0; copy_bt(&c,1);
    assert(n==1 && got[0].imageSubresource.layerCount==3);
    // One slice never uses the separation between images. Leave the next layered copy guarded.
    for (int layers = 0; layers <= 1; layers++) for (int upload = 0; upload <= 1; upload++) {
        g_copy_slices=layers; n=0; c.r.depth=1; S.copy_img_stride=INT64_C(16)<<32;
        copy_bt(&c,upload);
        assert(n==1 && got[0].bufferOffset==32 && got[0].bufferRowLength==4);
        assert(got[0].bufferImageHeight==0 || got[0].bufferImageHeight==3);
        n=0; c.r.depth=2; copy_bt(&c,upload);
        assert(!n);
    }
}
static void conversion(void) {
    layered = g_ndcp = 1;
    g_dcp[0].f = VK_FORMAT_D32_SFLOAT;
    g_dcp[0].p = (VkPipeline)1;
    src_tex.d.format = 1; dst_tex.d.format = 2;
    images[0] = (vka_img){.img=(VkImage)&src_tex, .f={UNORM,UNORM,0,0,4,1,1}, .levels=3,.layers=4, .depth=1, .samples=1, .aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    images[1] = images[0]; images[1].img=(VkImage)&dst_tex; images[1].d=dst_tex.d;
    images[0].w = images[0].h = images[1].w = images[1].h = 256;
    images[1].f.view=SRGB; images[1].f.srgb=1;
    p_copy_t2t c = {.src=&src_tex, .dst=&dst_tex, .sr={2,3,1,8,8,2}, .dr={1,2,2,8,8,2}};
    // The image is resolved by the fixture. An off-path copy needs no further guest format read.
    void *guard = mmap(NULL, getpagesize(), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(guard != MAP_FAILED); c.src = guard;
    copy_t2t(&c); assert(raw == 1 && !created && !format_lookups && !feature_queries && g_stat_ops == 1);
    c.src = &src_tex; assert(!munmap(guard, getpagesize()));
    g_copy_fmt = 1; c.flags = NVN_COPY_FLAGS_LINEAR_FILTER_BIT | NVN_COPY_FLAGS_MIRROR_X_BIT;
    for (unsigned i = 0; i < 12; i++) {
        g_copy_slices = i & 1;
        if (g_copy_slices) c.flags |= NVN_COPY_FLAGS_MIRROR_Z_BIT;
        else c.flags &= ~NVN_COPY_FLAGS_MIRROR_Z_BIT;
        width = i == 0 ? 16 : i + 2;
        c.sr.width=c.sr.height=width; c.dr.width=c.dr.height=width*2;
        layers = 0; fence++; copy_t2t(&c);
        assert(layers == 2 && !phase && g_stat_ops == (int)i + 2);
    }
    g_copy_slices = 0; c.flags &= ~NVN_COPY_FLAGS_MIRROR_Z_BIT;
    assert(created > 8 && retired == created - 8);
    fail_alloc = 1; c.sr.width = c.sr.height = 200; c.dr.width = c.dr.height = 400;
    layers = 0; copy_t2t(&c); assert(backing_blits == 1 && !phase && g_stat_ops == 14);
    assert(backing_region.srcOffsets[0].x == 2 + 200 && backing_region.dstOffsets[1].x == 1 + 400);
    c.sr.width = c.sr.height = 13; copy_t2t(&c);   // only source scratch is cached
    c.sr.width = c.sr.height = 200; c.dr.width = c.dr.height = 26; copy_t2t(&c);   // only destination scratch
    assert(backing_blits == 3 && !phase && g_stat_ops == 16);
    blit_features = VK_FORMAT_FEATURE_BLIT_DST_BIT; copy_t2t(&c);
    blit_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT; copy_t2t(&c);
    assert(backing_blits == 3 && g_stat_ops == 16);
    blit_features = ~0u;
    images[0].samples = 4; images[0].w = 1920; images[0].h = 1080;
    images[1].block_writer = 1; images[1].w = 1280; images[1].h = 720;
    c = (p_copy_t2t){.src=&src_tex, .dst=&dst_tex, .flags=DM_COPY_RESOLVE, .sr={0,0,0,1920,1080,1}, .dr={0,0,0,1280,720,1}};
    copy_t2t(&c);
    assert(resolves == 1 && stores == 1 && resolved.extent.width == 1280 && resolved.extent.height == 720);
    assert(stored.extent.width == 1280 && stored.extent.height == 720);
    c.has_sv = c.has_dv = c.sv.set_levels = c.dv.set_levels = 1;
    c.sv.base_level = 2; c.dv.base_level = 1;
    c.sr.xoffset = -4; c.sr.yoffset = 250; c.dr.xoffset = 600; c.dr.yoffset = -3;
    copy_t2t(&c);
    assert(resolves == 2 && stores == 2 && resolved.srcOffset.x == 0 && resolved.srcOffset.y == 253);
    assert(resolved.dstOffset.x == 604 && resolved.dstOffset.y == 0 && resolved.extent.width == 36 && resolved.extent.height == 17);
    assert(stored.offset.x == 604 && stored.offset.y == 0 && stored.extent.width == 36 && stored.extent.height == 17);
    c.dr.xoffset = 640; copy_t2t(&c); assert(resolves == 2 && stores == 2);
    set_number("DM_VK_RESOLVE_FIT", 0); copy_t2t(&c);
    assert(resolves == 3 && stores == 3 && resolved.extent.width == 1920 && resolved.extent.height == 1080);
    assert(stored.offset.x == 640 && stored.extent.width == 1280);
    images[0].samples = 1;
    images[0].d.format = src_tex.d.format;
    images[0].f = (vka_fmt){VK_FORMAT_R32_UINT,VK_FORMAT_R32_UINT,1,0,4,1,1};
    images[1].f = (vka_fmt){VK_FORMAT_R32_SFLOAT,VK_FORMAT_R32_SFLOAT,0,0,4,1,1};
    c = (p_copy_t2t){.src=&src_tex, .dst=&dst_tex, .sr={0,0,1,8,8,2}, .dr={0,0,2,8,8,2}};
    copy_t2t(&c); assert(raw == 2);
    images[0].f = (vka_fmt){UNORM,UNORM,0,0,4,1,1};
    blit_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT; copy_t2t(&c); assert(raw == 3);
    blit_features = VK_FORMAT_FEATURE_BLIT_DST_BIT; copy_t2t(&c); assert(raw == 4);
    blit_features = ~0u; images[0].f.view = SRGB; images[0].f.srgb = 1;
    c.sr.width = c.dr.width = 256; copy_t2t(&c); assert(raw == 5);  // scratch allocation still fails
    g_copy_slices = check_pairs = 1; g_copy_fmt = layers = 0;
    c.flags = NVN_COPY_FLAGS_MIRROR_Z_BIT;
    int before = g_stat_ops;
    copy_t2t(&c); assert(layers == 2 && g_stat_ops == before + 1);
    c.dr.depth = 1; copy_t2t(&c);
    c.dr.depth = 2; c.dr.zoffset = -1; copy_t2t(&c);
    assert(layers == 2 && g_stat_ops == before + 1);

    // Equal block sizes do not make two depth formats copy-compatible, even on a one-slice Z mirror.
    images[0].aspect = images[1].aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    images[0].f = (vka_fmt){VK_FORMAT_X8_D24_UNORM_PACK32,0,3,0,4,1,1};
    images[1].f = (vka_fmt){VK_FORMAT_D32_SFLOAT,0,3,0,4,1,1};
    c.dr.zoffset = 2;
    images[0].usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    images[1].usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    for (int depth = 1; depth <= 2; depth++) {
        depth_draws = 0;
        blit_features = depth == 1 ? 0 : ~0u;
        c.sr.depth = c.dr.depth = depth;
        copy_t2t(&c);
        assert(depth_draws == depth && inverted == (depth > 1));
    }
    images[0].f.vk = VK_FORMAT_D24_UNORM_S8_UINT;
    images[0].f.kind = 5;
    images[0].aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    copy_t2t(&c);
    assert(depth_draws == 2 && g_stat_ops == before + 3);
}
#include "pipeline.h"
static void descriptors(VkCommandBuffer c, VkPipelineBindPoint b, VkPipelineLayout l, unsigned s, unsigned count, const VkWriteDescriptorSet *w) {}
static void viewport(VkCommandBuffer c, unsigned first, unsigned count, const VkViewport *v) {}
static void scissor(VkCommandBuffer c, unsigned first, unsigned count, const VkRect2D *r) {}
static void begin(VkCommandBuffer c, const VkRenderingInfo *info) {}
static void end(VkCommandBuffer c) {}
static void draw(VkCommandBuffer c, unsigned verts, unsigned instances, unsigned first, unsigned start) { depth_draws++; }
static void destroy(VkDevice d, VkImage img, const VkAllocationCallbacks *a) {}
static void requirements(VkDevice d, VkImage img, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){0}; }
int main(int argc, char **argv) {
    pipeline_init();
    vk.vkCmdPushDescriptorSetKHR = descriptors;
    vk.vkCmdSetViewport = viewport;
    vk.vkCmdSetScissor = scissor;
    vk.vkCmdBeginRendering = begin;
    vk.vkCmdEndRendering = end;
    vk.vkCmdDraw = draw;
    vk.vkGetPhysicalDeviceFormatProperties = features;
    vk.vkCreateImage = create;
    vk.vkDestroyImage = destroy;
    vk.vkGetImageMemoryRequirements = requirements;
    vk.vkCmdCopyImage = copy;
    vk.vkCmdBlitImage = blit;
    vk.vkCmdResolveImage = resolve;
    vk.vkCmdCopyBufferToImage = to_image;
    vk.vkCmdCopyImageToBuffer = from_image;
    vk.vkCmdCopyBuffer = move_buffer;
    if (!strcmp(argv[1], "ranges")) ranges();
    else conversion();
}
