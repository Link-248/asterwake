// Textures, one part: what drawing asks for a texture handle
#if defined(__ANDROID__)
#include "vka_tex_parts.h"
uint64_t vka_frame(void);
static int g_sup_regret;   // their textures, and how many were sampled again before the game drew them (under g_tmu)
uint64_t vka_frame(void);
static uint64_t g_slot_bindw;   // slots written with a binding's own view (DM_VK_POOL_SLOT_BIND=1)
// ---------- Per-draw lookups (vka_draw.c) ----------
// A shader's binding names the shape it samples (dim: SPIR-V Dim, array, multisample, sampled type): the view is made in that shape when the image allows it, else none
static int dim_view_type(uint8_t dim) {
    int a = (dim & DMSH_VK_DIM_ARRAY) != 0;
    switch (dim & DMSH_VK_DIM_MASK) {
    case 0: return a ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
    case 1: return a ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    case 2: return VK_IMAGE_VIEW_TYPE_3D;
    case 3: return a ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
    default: return -1;
    }
}
// A buffer copy owns its view outside the ordinary image map. When a slot
// loses that copy (including registration as storage), retract the actual
// descriptor before the copy can retire. The driver may reject null views.
VkImageView vka_pool_zero[3];
void clear_buffer_slot_locked(int id, VkWriteDescriptorSet *pending, int *n) {
    // An ID that is a list now gives up an ordinary texture too: its pixels, read
    // as the number of rounds of a loop, hang the GPU.
    int list = !g_treg[id].img && vka_tex_id_is_buffer(id);
    if ((uint32_t)id >= g_sv[0].n || !g_sv[0].e[id].v || (g_sv[0].e[id].serial && !list)) return;
    VkDescriptorImageInfo di = {.imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    if (!V.null_desc || V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) {
        if (list && g_pfb_st && !buffer_class_locked(id, &g_treg[id])) return;
        unsigned cls = g_pfb_st ? g_pfb_st[id] >> 6 : 0;
        di.imageView = vka_pool_zero[cls];
        if (!di.imageView) return;
    }
    // A re-registration while write_tex released the lock may have queued
    // another write to this very ID. Publish those in order.
    if (*n) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)*n, pending, 0, NULL); *n = 0; }
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = 0, .dstArrayElement = (uint32_t)id,
                              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &di};
    vk.vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    vkps_clear(&g_sv[0], (uint32_t)id);
}
// Wait only for unlocked CPU readers. A previously submitted present can
// keep its slot until after the game draws this window image again.
static int storage_prepare_locked(vka_img *im, VkCommandBuffer cb, VkFormat need) {
    // A reader can let go between make_images and descriptor binding. A
    // failed prepare cannot be repeated inside the new pass.
    if ((cb == vka_rp_cb() && vka_rp_is_open()) || !storage_able(im, need)) return 0;
    enum { WAIT_MS = 100, IN_VAIN = 4 };
    static int late;
    for (int ms = 0; storage_busy(im); ms++) {
        if (late == IN_VAIN) return 0;
        if (ms == WAIT_MS) { late++; return 0; }
        pthread_mutex_unlock(&g_tmu); usleep(1000); pthread_mutex_lock(&g_tmu);
    }
    return img_storage_upgrade(im, cb, need);
}
static VkImageView id_view_ex(int id, VkCommandBuffer cb, uint8_t dim, int storage, vka_img **imo, VkFormat force, VkFormat *actual, vksm_stamp *stamp, VkExtent2D *rect);
static VkImageView id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, vka_img **imo, VkFormat force, VkFormat *actual, vksm_stamp *stamp) {
    return id_view_ex(id, cb, dim, storage, imo, force, actual, stamp, NULL);
}
VkImageView vka_tex_id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout) {
    if (layout) *layout = VK_IMAGE_LAYOUT_GENERAL;
    return id_view(id, cb, dim, storage, NULL, VK_FORMAT_UNDEFINED, NULL, NULL);
}
// Keep the slot and barrier checks at image granularity. Only a sampled view needs the exact range.
VkImage g_fb_im[9];
VkImageSubresourceLayers g_fb_sub[9];
int g_nfb;
uint32_t g_fb_reads;
uint64_t g_fb_bits;
void vka_tex_feedback(vka_img *const *ims, const VkImageSubresourceLayers *ranges, int n) {
    g_fb_reads = 0;
    g_nfb = n > 9 ? 9 : n;
    for (int i = 0; i < g_nfb; i++) { g_fb_im[i] = ims[i]->img; g_fb_sub[i] = ranges[i]; }
    g_fb_bits = 0;   // (always: the kept textures ask it too, vka_texkeep.c drawn_into)
    for (int i = 0; i < g_nfb; i++) g_fb_bits |= fb_bit(g_fb_im[i]);
}
// Called only at a clear after an ordering barrier. The direct view lookup
// already checked overlap with the attachment. Match the clear to that range.
int vka_tex_clear_read(const vka_pclear *c) {
    for (uint32_t reads = g_fb_reads; reads;) {
        unsigned i = __builtin_ctz(reads) / 3;
        const VkImageSubresourceLayers *a = &g_fb_sub[i];
        if (((reads >> (3 * i)) & c->asp) && g_fb_im[i] == c->im->img && a->mipLevel == c->lv &&
            a->baseArrayLayer == c->l0 && a->layerCount == c->nl) return 1;
        reads &= ~(7u << (3 * i));
    }
    return 0;
}
static int in_fb_image(VkImage img) {
    if (V.replay_hot) {
        if (!g_nfb) return 0;
        if (!(g_fb_bits & fb_bit(img))) return 0;
    }
    for (int i = 0; i < g_nfb; i++) if (g_fb_im[i] == img) return 1;
    return 0;
}
static int in_fb(const vka_img *im) { return g_nfb && im && in_fb_image(im->img); }
// Texture ID id stands for an image the open pass draws into (any level): 1 = colour attachment, 2 = depth / stencil attachment, 0 = neither. A draw sampling it after a
// game barrier inside the pass (or sampling depth after SetRenderTargets continued the pass) needs the pass ended first (vka_draw.c). An ID whose image is not made yet is
// not one (the pass's attachments were made when it opened; make_images ends the pass for a new one anyway)
int vka_tex_id_in_pass(int id) {
    if (!g_nfb || id <= 0) return 0;
    pthread_mutex_lock(&g_tmu);
    int r = 0;
    const treg_ent *te = direct_texture(id);
    if (te && te->t.serial) { smap_ent *e = map_get(te->t.serial); if (e && e->im && in_fb(e->im)) r = e->im->f.kind >= 3 ? 2 : 1; }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
typedef struct { int id; uint8_t dim, bucket; uint32_t ver, gen; vka_img *im; VkImageView v; VkFormat fmt; uint32_t epoch; } vmemo;
static vmemo g_vm[8192];
static struct { int id; uint32_t ver; VkSampler s; } g_sm[2048];
static inline vmemo *vm_slot(int id, uint8_t dim) {
    if (V.replay_hot) return &g_vm[((unsigned)id * 2654435761u ^ (unsigned)dim * 40503u) & 8191];
    return &g_vm[((unsigned)id * 7u + dim) & 2047];
}
static inline int vm_current(const vmemo *m, int id, uint8_t dim) {
    return m->id == id && m->dim == dim && g_tver && m->ver == atomic_load_explicit(&g_tver[id], memory_order_acquire)
        && m->gen == atomic_load_explicit(&g_tgen, memory_order_acquire) && vksm_stamp_valid(g_map_epochs, (vksm_stamp){m->bucket, m->epoch});
}
static inline int vm_hit(const vmemo *m, int id, uint8_t dim) { return vm_current(m, id, dim) && !in_fb(m->im); }
int vka_tex_id_in_pass_rec(int id, uint8_t dim) {
    if (!g_nfb || id <= 0) return 0;
    if (id < (1 << 20) && VKA_ENV("DM_VK_TEX_MEMO", 1)) {
        const vmemo *m = vm_slot(id, dim);
        if (vm_current(m, id, dim) && m->im)
            return in_fb(m->im) ? (m->im->f.kind >= 3 ? 2 : 1) : 0;
    }
    return vka_tex_id_in_pass(id);
}
void vka_tex_read(vka_img *im) { im->last_frame = vka_frame(); img_used(im); gpu_read(im, im->last_frame, 0); }   // a draw being recorded samples it
// vka_tex_id_view for the recording thread (one thread at a time: the replay worker, or the submitting thread inline), with the memo; storage images take the full path
static VkImageView id_view_rec(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkFormat *actual) {
    if (storage || id <= 0 || id >= (1 << 20) || !VKA_ENV("DM_VK_TEX_MEMO", 1)) return id_view(id, cb, dim, storage, NULL, VK_FORMAT_UNDEFINED, actual, NULL);
    vmemo *m = vm_slot(id, dim);
    if (vm_hit(m, id, dim) && (!actual || m->fmt != VK_FORMAT_UNDEFINED)) {
        if (m->im) { vka_tex_read(m->im); if (vka_grid_enabled) grid_bound(m->im); }
        if (actual) *actual = m->fmt;
        return m->v;
    }
    uint32_t gen = atomic_load_explicit(&g_tgen, memory_order_acquire), ver = g_tver ? atomic_load_explicit(&g_tver[id], memory_order_acquire) : 0;
    vksm_stamp stamp = {0}; atomic_store_explicit(&g_memo_miss, atomic_load_explicit(&g_memo_miss, memory_order_relaxed) + 1, memory_order_relaxed);   // (this thread is the only writer)
    vka_img *im = NULL; VkImageView v = id_view(id, cb, dim, 0, &im, VK_FORMAT_UNDEFINED, actual, &stamp);
    if (im) { im->last_frame = vka_frame(); img_used(im); }
    if (v && im && g_tver && !in_fb(im)) {
        m->id = id; m->dim = dim; m->ver = ver; m->gen = gen;
        m->im = im; m->v = v; m->fmt = actual ? *actual : VK_FORMAT_UNDEFINED;
        m->bucket = stamp.bucket; m->epoch = stamp.value;
    }
    return v;
}
VkImageView vka_tex_id_view_rec(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout) {
    if (layout) *layout = VK_IMAGE_LAYOUT_GENERAL;
    return id_view_rec(id, cb, dim, storage, NULL);
}
VkImageView vka_tex_output_view(int id, VkCommandBuffer cb, uint8_t dim, vka_img **out) {
    return id_view(id, cb, dim, VKA_VIEW_STORAGE, out, VK_FORMAT_UNDEFINED, NULL, NULL);
}
VkImageView vka_tex_sampled_view_rec(int id, VkCommandBuffer cb, uint8_t dim, VkFormat *fmt) {
    VkImageView v = id_view_rec(id, cb, dim, 0, fmt);
    if (!v) *fmt = VK_FORMAT_UNDEFINED;
    return v;
}
static int tex_id_pending(int id, uint8_t dim, int sampled);
int vka_tex_id_pending_rec(int id, uint8_t dim, int sampled) {   // the memo holds sampled views only
    if (sampled && id > 0 && id < (1 << 20) && VKA_ENV("DM_VK_TEX_MEMO", 1) && vm_hit(vm_slot(id, dim), id, dim)) return 0;
    return tex_id_pending(id, dim, sampled);
}
VkSampler vka_samp_id_rec(int id) {
    if (id <= 0 || id >= 4096 * 4 || !g_sver || !VKA_ENV("DM_VK_TEX_MEMO", 1)) return vka_samp_id(id);
    uint32_t ver = atomic_load_explicit(&g_sver[id], memory_order_acquire);
    typeof(g_sm[0]) *m = &g_sm[id & (V.replay_hot ? 2047 : 511)];
    if (m->id == id && m->ver == ver && m->s) return m->s;
    VkSampler sp = vka_samp_id(id);
    m->id = id; m->ver = ver; m->s = sp;
    return sp;
}
VkSampler vka_samp_view_rec(int id, const VkFormat *formats, int n) {
    if (id <= 0 || (id >= SAMP_IDS && !vka_direct_pools)) return VK_NULL_HANDLE;
    VkFormat fmt = formats[0];
    static struct { int id; uint32_t ver; VkFormat fmt; VkSampler s; } memo[2048];
    typeof(memo[0]) *m = &memo[((unsigned)id + 31u * (unsigned)fmt) & (V.replay_hot ? 2047 : 511)];
    int use_memo = n == 1 && id < SAMP_IDS && g_sver && VKA_ENV("DM_VK_TEX_MEMO", 1);
    uint32_t ver = use_memo ? atomic_load_explicit(&g_sver[id], memory_order_acquire) : 0;
    if (use_memo && m->id == id && m->ver == ver && m->fmt == fmt && m->s) return m->s;
    pthread_mutex_lock(&g_tmu);
    VkSampler s = VK_NULL_HANDLE;
    const samp_par *entry = direct_sampler(id);
    if (entry) {
        samp_par p = *entry;
        int filtered = p.magf == NVN_MAG_FILTER_LINEAR || p.aniso > 1 ||
                       (p.minf != NVN_MIN_FILTER_NEAREST && p.minf != NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST);
        if (fmt != VK_FORMAT_UNDEFINED && filtered) {
            VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if (p.cmp_mode == NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE) need = 0;
            else if (V.minmax && (p.reduction == NVN_SAMPLER_REDUCTION_MIN || p.reduction == NVN_SAMPLER_REDUCTION_MAX))
                need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT;
            for (int i = 0; need && i < n; i++) if (!(feats(formats[i]) & need)) {
                p.minf = p.minf >= NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST ? NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST : NVN_MIN_FILTER_NEAREST;
                p.magf = NVN_MAG_FILTER_NEAREST;
                p.aniso = 1;
                break;
            }
        }
        s = sampler_of(&p, 1);
    }
    pthread_mutex_unlock(&g_tmu);
    if (use_memo) *m = (typeof(*m)){id, ver, fmt, s};
    return s;
}
// The format of the same texel size and channel layout in numeric class cls (0 float / unorm, 1 uint, 2 sint) for a view that reads a texture as another class, else UNDEFINED
static VkFormat class_twin(VkFormat v, int cls) {
    // This lookup is also used before rendering for storage bindings.
#define TWIN(ch, base) case VK_FORMAT_##ch##_##base: case VK_FORMAT_##ch##_UINT: case VK_FORMAT_##ch##_SINT: \
    return cls == 1 ? VK_FORMAT_##ch##_UINT : cls == 2 ? VK_FORMAT_##ch##_SINT : VK_FORMAT_##ch##_##base
    switch (v) {
    TWIN(R8, UNORM); TWIN(R8G8, UNORM); TWIN(R8G8B8A8, UNORM);
    TWIN(R16, SFLOAT); TWIN(R16G16, SFLOAT); TWIN(R16G16B16A16, SFLOAT);
    TWIN(R32, SFLOAT); TWIN(R32G32, SFLOAT); TWIN(R32G32B32A32, SFLOAT);
    default: break;
    }
#undef TWIN
    if (v == VK_FORMAT_R16_UNORM || v == VK_FORMAT_R16_SNORM) return cls == 1 ? VK_FORMAT_R16_UINT : cls == 2 ? VK_FORMAT_R16_SINT : VK_FORMAT_UNDEFINED;
    if (v == VK_FORMAT_R16G16_UNORM || v == VK_FORMAT_R16G16_SNORM) return cls == 1 ? VK_FORMAT_R16G16_UINT : cls == 2 ? VK_FORMAT_R16G16_SINT : VK_FORMAT_UNDEFINED;
    return VK_FORMAT_UNDEFINED;
}
// The view of an uncompressed texture for a shader image of integers: the shaders load and store its texels as whole words there (r8 to rgba32 of the texel's size), whatever
// the texture's own format (an A2B10G10R10 or R11G11B10 target read or written as r32ui: such a binding read as unbound)
static VkFormat raw_words(const vka_fmt *f, int cls) {
    int i = cls == 2;
    if (f->bw != 1 || f->bh != 1) return VK_FORMAT_UNDEFINED;
    switch (f->bpb) {
    case 1: return i ? VK_FORMAT_R8_SINT : VK_FORMAT_R8_UINT;
    case 2: return i ? VK_FORMAT_R16_SINT : VK_FORMAT_R16_UINT;
    case 4: return i ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_UINT;
    case 8: return i ? VK_FORMAT_R32G32_SINT : VK_FORMAT_R32G32_UINT;
    case 16: return i ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT;
    default: return VK_FORMAT_UNDEFINED;
    }
}
// The shader's declared image format can be a typed texture view, the
// texel's raw words, or the floating-point twin. Decide the same way
// before rendering starts and when writing the descriptor.
static VkFormat storage_format(const vka_fmt *f, int want) {
    if (f->kind > 2) return VK_FORMAT_UNDEFINED;
    if (want == f->kind) return f->vk;
    return want ? raw_words(f, want) : class_twin(f->vk, 0);
}
// Only registered low IDs have versions. A pass attachment always resolves its view again.
typedef struct { vmemo image; int sid, filter; uint32_t sver; VkSampler sampler; VkImage handle; uint64_t frame, fence; } isamp;
static const isamp *img_samp(int tid, int sid, uint8_t dim, int filter, uint64_t *frame, uint64_t *fence) {
    static isamp memo[4096];
    if (tid <= 0 || tid >= TEX_IDS || sid < 0 || sid >= SAMP_IDS || (sid && !g_sver) || !VKA_ENV("DM_VK_TEX_MEMO", 1)) return NULL;
    isamp *m = &memo[((unsigned)tid * 131u ^ (unsigned)sid * 17u ^ dim) & 4095];
    uint32_t ver = sid ? atomic_load_explicit(&g_sver[sid], memory_order_acquire) : 0;
    int fill = m->sid != sid || m->filter != filter || m->sver != ver || !vm_current(&m->image, tid, dim);
    const vmemo *vm = &m->image;
    VkSampler s = VK_NULL_HANDLE;
    if (fill) {
        vm = vm_slot(tid, dim);
        if (!vm_current(vm, tid, dim) || (filter && !vm->fmt) || vka_tex_id_is_buffer(tid)) return NULL;
        if (sid) s = filter ? vka_samp_view_rec(sid, &vm->fmt, 1) : vka_samp_id_rec(sid);
        else s = vka_samp_default();
        if (!s) return NULL;
    } else if (in_fb_image(m->handle)) return NULL;
    if (*fence == UINT64_MAX) { *frame = vka_frame(); *fence = vka_rp_fence(); }
    if (fill || m->frame != *frame || m->fence != *fence) {
        // Retirement and presentation update the same image under g_tmu. Touch it once per recorded frame and fence.
        pthread_mutex_lock(&g_tmu);
        if (!vm_hit(vm, tid, dim)) { pthread_mutex_unlock(&g_tmu); return NULL; }
        vka_img *im = vm->im;
        gpu_read(im, *frame, 0); if (vka_grid_enabled) grid_bound(im);
        if (im->last_frame < *frame) im->last_frame = *frame;
        if (im->last_fence < *fence) im->last_fence = *fence;
        if (fill) *m = (isamp){.image = *vm, .sid = sid, .filter = filter, .sver = ver, .sampler = s, .handle = im->img};
        m->frame = *frame; m->fence = *fence;
        pthread_mutex_unlock(&g_tmu);
    }
    return m;
}
int vka_tex_img_samp(int tid, int sid, uint8_t dim, int filter, uint64_t *frame, uint64_t *fence, VkImageView *view, VkSampler *sampler) {
    const isamp *s = img_samp(tid, sid, dim, filter, frame, fence);
    if (!s) return 0;
    *view = s->image.v; *sampler = s->sampler;
    return 1;
}
// What a texture's view v, just looked up, stands on (vka_texkeep.c). 0: it is not remembered here, or the open pass draws into it
int vka_tex_memo_stamp(int id, uint8_t dim, VkImageView v, vka_img **im, uint32_t *ver, uint16_t *bucket, uint32_t *epoch) {
    if (id <= 0 || id >= TEX_IDS) return 0;
    const vmemo *m = vm_slot(id, dim);
    if (!v || m->v != v || !m->im || !vm_hit(m, id, dim)) return 0;
    *im = m->im; *ver = m->ver; *bucket = m->bucket; *epoch = m->epoch;
    return 1;
}
// The Vulkan format texture ID id is viewed in (its texture view's, else its own), UNDEFINED for none. Not its image's: textures of one memory and shape share an image made in
// the first one's format, so an image's own format can be another texture's (Ocarina of Time's RGB9E5 upscaler input lives in a B10G11R11 image; vka_draw.c NDSR)
VkFormat vka_tex_id_vkfmt(int id) {
    pthread_mutex_lock(&g_tmu);
    VkFormat r = VK_FORMAT_UNDEFINED;
    const treg_ent *e = direct_texture(id);
    if (id > 0 && e && e->t.serial) { vka_fmt f;
        if (vka_fmt_of(e->has_v && e->v.set_format ? e->v.format : e->t.d.format, &f)) r = f.vk;
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// The numeric class of the format texture ID id is viewed in (its texture view's, else its own): 1 uint, 2 sint, 0 float / normalized / depth / none. A compute shader's float
// storage image bound to an integer one is retyped (vka_draw.c img_masks, vka_shader_img_module) instead of reading it through a float view of the same size (class_twin)
int vka_tex_id_class(int id) {
    pthread_mutex_lock(&g_tmu);
    int r = 0;
    const treg_ent *e = direct_texture(id);
    if (id > 0 && e && e->t.serial) { vka_fmt f;
        int nf = e->has_v && e->v.set_format ? e->v.format : e->t.d.format;
        if ((e->has_v && e->v.set_target ? e->v.target : e->t.d.target) == NVN_TEXTURE_TARGET_BUFFER) nf = vka_tbuf_words(nf, 0);
        if (vka_fmt_of(nf, &f)) r = f.kind == 1 ? 1 : f.kind == 2 ? 2 : 0;
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
int vka_tex_id_bits16(int id) {   // that format has 16-bit integers
    pthread_mutex_lock(&g_tmu);
    const treg_ent *e = direct_texture(id); vka_fmt f; int r = 0;
    if (id > 0 && e && e->t.serial && vka_fmt_of(e->has_v && e->v.set_format ? e->v.format : e->t.d.format, &f))
        switch (f.vk) {
        case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT: r = 1; break;
        default: break;
        }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// vka_tex_id_class for the recording thread: a memo by ID, valid while the ID was not registered again (its version: the class is its registration's format); the draws ask it for each texture they bind (vka_draw.c tex_masks, img_retype)
int vka_tex_id_class_rec(int id) {
    static struct { int id; uint32_t ver; int cls; } m[8192];
    if (id <= 0 || id >= (1 << 20) || !g_tver) return vka_tex_id_class(id);
    uint32_t ver = atomic_load_explicit(&g_tver[id], memory_order_acquire);
    typeof(m[0]) *e = &m[(unsigned)id & (V.replay_hot ? 8191 : 2047)];
    if (e->id == id && e->ver == ver) return e->cls;
    int c = vka_tex_id_class(id);
    e->id = id; e->ver = ver; e->cls = c;
    return c;
}
// The replay's own storage view of texture ID id's image as R32_UINT, its texels' 32-bit words (a 4-byte colour format without storage use of its own: B10G11R11 on
// Qualcomm's driver), for a host pass that packs the texels itself (vka_draw.c ndsr_fsr). The image's format list learns R32_UINT (remade once, as for a game's own R32_UINT
// view); the bindless table is not written. VK_NULL_HANDLE when the format is not of 4-byte texels or the view cannot be made
VkImageView vka_tex_id_view_bits(int id, VkCommandBuffer cb, VkImageLayout *layout) {
    if (layout) *layout = VK_IMAGE_LAYOUT_GENERAL;
    return id_view(id, cb, 1, 1, NULL, VK_FORMAT_R32_UINT, NULL, NULL);   // (dim 1: 2D)
}
// A sampled or storage view of the same subresource can be cached even
// when its format cannot inherit the attachment usage of the image.
// Without one the image's own format is taken if it is of the same kind
// (0 to 2, 3 = none may stand in): *fmt is then the format to declare.
VkImageView vka_attachment_view(vka_img *im, VkFormat *fmt, int kind, uint32_t lv, uint32_t layer, uint32_t count) {
    VkImageViewType type = count > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    VkImageUsageFlags need = im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    t_view_strict = 1;
    VkImageView v = image_view(im, *fmt, type, im->aspect, lv, 1, layer, count, NULL, NULL, need);
    t_view_strict = 0;
    if (v) return v;
    VRED_ONCE("texture serial %llu has no attachment view in VkFormat %d", (unsigned long long)im->serial, *fmt);
    if (kind > 2 || kind != im->f.kind || *fmt == im->f.vk) return v;
    v = image_view(im, im->f.vk, type, im->aspect, lv, 1, layer, count, NULL, NULL, need);
    if (v) *fmt = im->f.vk;
    return v;
}
// A format fallback would mismatch the pipeline's attachment declaration.
VkImageView vka_rect_target(vka_img *im, VkFormat fmt, uint32_t lv, uint32_t layer) {
    if (!(feats(fmt) & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) return VK_NULL_HANDLE;
    t_view_strict = 1;
    VkImageView view = vka_view(im, fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, layer, 1, NULL);
    t_view_strict = 0;
    return view;
}
// The format a 64-bit atomic's image is bound in: one word, or the two it is with the atomics done under locks (UNDEFINED: the device can do neither)
static VkFormat wide_format(void) { return V.image_atomic64 ? VK_FORMAT_R64_UINT : vka_wide_locked ? VK_FORMAT_R32G32_UINT : VK_FORMAT_UNDEFINED; }
// The handle already includes the bound pools' bases. Resolve its view and
// guest texel dimensions from the same registration, even for a mip view.
int vka_rect_source(uint64_t handle, VkCommandBuffer cb, vka_img **im, VkExtent2D *size, VkDescriptorImageInfo *ii) {
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    vka_img *src = NULL;
    ii->imageView = id_view_ex(handle & 0xfffff, cb, 1, 0, &src, VK_FORMAT_UNDEFINED, &fmt, NULL, size);
    if (!ii->imageView) return 0;
    ii->sampler = vka_samp_view_rec(handle >> 20, &fmt, 1);
    if (!ii->sampler) { vka_tex_drop(src); return 0; }
    *im = src;
    return 1;
}
static VkImageView id_view_ex(int id, VkCommandBuffer cb, uint8_t dim, int storage, vka_img **imo, VkFormat force, VkFormat *actual, vksm_stamp *stamp, VkExtent2D *rect) {
    int writes = wbf_view_writes(storage); storage &= VKA_VIEW_STORAGE;   // (VKA_VIEW_RO: a shader image the shader only reads)
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = direct_texture(id);
    if (id <= 0 || !te || !te->t.serial) { pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
    if (stamp) *stamp = vksm_stamp_of(g_map_epochs, te->t.serial);
    treg_ent e = *te, e0 = e;   // (e0: the registration as it is, for the slot's own view)
    if (storage && VKA_ENV("DM_VK_IMG_UPGRADE", 1)) e.t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // bound to an image slot: image intent (img_storage_upgrade)
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(1); g_first_sampled = !writes; vka_img *im = treg_dead(id, &e) ? NULL : vka_tex_get(&e.t, cb); g_first_sampled = 0; nvn_pool_use(0);
    if (!im) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_tmu); im->holds++; pthread_mutex_unlock(&g_tmu);
    int vt = dim_view_type(dim);
    if (vt < 0) { pthread_mutex_lock(&g_tmu); im_unhold_locked(im); pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
    if (((dim & DMSH_VK_DIM_MS) != 0) != (im->samples > 1)) { pthread_mutex_lock(&g_tmu); im_unhold_locked(im); pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
    // The sampled type must be the view format's class (float / sint / uint): another class is undefined in Vulkan. The view's, not the image's: a texture view may name
    // another format of the same texel size (Ocarina of Time binds RGBA8, R11G11B10 and RGB9E5 targets as r32ui shader images). Judged by the image's format, an RGBA8
    // target's r32ui binding was given an RGBA8_UINT view (no atomics, not the shader's declared format) and an RGB9E5 one nothing
    vka_fmt vf = view_fmt(&e, im);
    if (rect) {
        const view_t *v = e.has_v ? &e.v : NULL;
        int target = v && v->set_target ? v->target : e.t.d.target;
        uint32_t lv = v && v->set_levels ? v->base_level : 0;
        if (target != NVN_TEXTURE_TARGET_2D || lv >= 32 || vf.kind || e.img || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
            pthread_mutex_lock(&g_tmu); im_unhold_locked(im); pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE;
        }
        rect->width = e.t.d.width >> lv; rect->height = e.t.d.height >> lv;
        if (!rect->width) rect->width = 1;
        if (!rect->height) rect->height = 1;
    }
    int want = dim & DMSH_VK_DIM_SINT ? 2 : dim & DMSH_VK_DIM_UINT ? 1 : 0, have = vf.kind == 1 ? 1 : vf.kind == 2 ? 2 : 0;
    if (want == 1 && im->aspect != VK_IMAGE_ASPECT_COLOR_BIT && view_aspect(&e, im) == VK_IMAGE_ASPECT_STENCIL_BIT) have = 1;   // (the stencil aspect of any depth format is an integer)
    VkFormat ovr = VK_FORMAT_UNDEFINED;
    if (vka_r64_image(dim)) {
        if (!storage || !wide_format() || vf.bw != 1 || vf.bh != 1 || vf.bpb != 8 || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
            pthread_mutex_lock(&g_tmu); im_unhold_locked(im); pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE;
        }
        ovr = wide_format();
    } else if (force) {   // (vka_tex_id_view_bits: a colour format of 4-byte texels)
        if (vf.bw != 1 || vf.bh != 1 || vf.bpb != 4 || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { pthread_mutex_lock(&g_tmu); im_unhold_locked(im); pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
        ovr = force;
    } else if (want != have && !(vf.kind >= 3 && want == 0)) {
        // Another class (a compute pass reading a UINT texture as float, or the reverse: Ocarina of Time's UI pass, R16G16_UINT): a view in the same-size format of the shader's
        // class when the image's format list takes it (learned on first use: vka_view, then the next images of this format and size are made with it). Not the bits' own class
        // otherwise: that reads as unbound
        ovr = storage ? storage_format(&vf, want) : class_twin(vf.vk, want);
        if (!ovr || vf.kind > 2) { pthread_mutex_lock(&g_tmu); im_unhold_locked(im); pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
    }
    if (!storage && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT) { pthread_mutex_lock(&g_tmu); VkFormat x = sampled_need(ovr ? ovr : vf.view, im); if (x) img_remake(im, cb, x, 0); pthread_mutex_unlock(&g_tmu); }   // (tex_id_pending ended the pass)
    VkFormat need = storage ? img_view_learn_fmt(ovr ? ovr : vf.vk, im) : VK_FORMAT_UNDEFINED;   // (a storage view in a format the image's list lacks: learned, the image remade below)
    if (storage && im->m.z) { pthread_mutex_lock(&g_tmu); img_own(im, cb); pthread_mutex_unlock(&g_tmu); }   // (a shader image: memory of its own before the draw writes it, storage_pending ended the pass)
    if (!storage && im->m.size >= big_min()) { pthread_mutex_lock(&g_tmu); im->nsamp++; pthread_mutex_unlock(&g_tmu); }   // (DM_VK_BIGIMG_MB: bound for sampling)
    if (!storage && im->sup_again) { pthread_mutex_lock(&g_tmu); im->sup_again = 0; int n = ++g_sup_regret; sup_kept(im->d.width, im->d.height, im->d.format, 1);
        if (vka_sup_diag()) sup_log_again(im);
        pthread_mutex_unlock(&g_tmu);
        if (n <= 16 || !(n % 256)) VRED("texture serial %llu %ux%u layers %u format %#x: its image went as overwritten (DM_VK_IMG_SUPERSEDE) and the game samples it without drawing it again: empty; its kind is kept from now on (%d so far)",
                                        (unsigned long long)im->serial, im->w, im->h, im->layers, im->d.format, n); }
    if (storage && (!(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) || need)) { pthread_mutex_lock(&g_tmu); int ok = storage_prepare_locked(im, cb, need); pthread_mutex_unlock(&g_tmu); if (!ok && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { pthread_mutex_lock(&g_tmu); im_unhold_locked(im); pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; } }
    // Bound as a shader image the shader writes (the binding's DMSH_VK_BF_RW, or a host pass's output): the GPU writes it (ShaderWrite usage), so
    // its storage is no longer its content. Without this a CPU write near a tracked image's pages re-uploaded stale storage over what a compute pass wrote (DKB's 1x1 R16F
    // texture, re-uploaded in the level). A shader image only read is not a write (vka_wbfollow.h wbf_view_writes: Mario Tennis Fever's glyph cache)
    if (writes && !im->is_video) vka_img_written(im, VKA_SUP_BIND);
    if (!storage && !(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) { pthread_mutex_lock(&g_tmu); im_unhold_locked(im); pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
    if (imo) *imo = im;
    // Strict (unbound rather than the image's own format) for a class reinterpretation, and for a shader image in another format than the image's: the shader declares
    // its image format, and the image's own bits in another one are not what it reads or writes
    VkImageView vw; t_view_strict = rect || ovr != VK_FORMAT_UNDEFINED || (storage && vf.vk != im->f.vk); vw = view_of(&e, im, vt, storage, ovr, actual); t_view_strict = 0;
    // The pool table's slot: the texture's own view ("What each slot of the pool tables holds"), written only when it changes
    VkImageView sv = VK_NULL_HANDLE; int bind_view = VKA_ENV("DM_VK_POOL_SLOT_BIND", 0) != 0;
    if (g_set && vw && !force && id > 0 && id < (int)(e0.img ? g_nimg_slots : g_ntex_slots)) sv = bind_view ? vw : treg_dead(id, &e0) ? VK_NULL_HANDLE : view_of(&e0, im, -1, 0, VK_FORMAT_UNDEFINED, NULL);
    pthread_mutex_lock(&g_tmu);
    if (vw && !writes) { vka_img_read(im); if (vka_grid_enabled) grid_bound(im); }
    int put = sv && slot_put_locked(e0.img ? 2 : 0, id, sv, im->serial, 1);
    if (put && !e0.img && g_pfb_st && sv != g_null_view) g_pfb_st[id] &= (uint8_t)~PFB_NULL;
    if (put && !e0.img && sv != g_null_view) im->pool_named = 1;
    if (bind_view && sv) g_slot_bindw++;
    // Transfer the hold to the caller without an unlocked interval. A later
    // target lookup can change the backing image before the last draw.
    if (rect && vw) { im->refs++; img_used(im); }
    else im_unhold_locked(im);
    pthread_mutex_unlock(&g_tmu);
    if (put) {
        VkDescriptorImageInfo di = {VK_NULL_HANDLE, sv, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = e0.img ? 2 : 0, .dstArrayElement = (uint32_t)id, .descriptorCount = 1,
                                   .descriptorType = e0.img ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &di};
        vk.vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    }
    return vw;
}
vka_img *vka_tex_id_img(int id, VkCommandBuffer cb) {   // the image of texture ID id (DM_VK_NANSCAN), NULL = none
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = direct_texture(id);
    if (id <= 0 || !te || !te->t.serial) { pthread_mutex_unlock(&g_tmu); return NULL; }
    treg_ent e = *te;
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(1); vka_img *im = treg_dead(id, &e) ? NULL : vka_tex_get(&e.t, cb); nvn_pool_use(0);
    return im;
}
// DM_VK_NANSCAN_DUMP: level 0 of texture ID id as its storage holds it now (deswizzled), written to DM_TEMP as nan-now-<serial>.blk
void vka_tex_id_dump(int id) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = direct_texture(id);
    if (id <= 0 || !te || !te->t.serial) { pthread_mutex_unlock(&g_tmu); return; }
    treg_ent e = *te;
    pthread_mutex_unlock(&g_tmu);
    vka_fmt f; if (!e.t.mem || !vka_fmt_of(e.t.d.format, &f)) return;
    uint32_t bx = (e.t.d.width + f.bw - 1) / f.bw, by = (e.t.d.height + f.bh - 1) / f.bh; size_t pitch = (size_t)bx * f.bpb, n = pitch * by;
    uint8_t *buf = malloc(n); if (!buf) return;
    nvn_pool_use(1); int bad = treg_dead(id, &e) || (e.t.pool && !nvn_pool_live(e.t.pool, NULL, NULL)) || nvn_deswizzle(&e.t.d, 0, 0, e.t.mem, buf, pitch); nvn_pool_use(0);   // (a finalized pool's storage is not read)
    if (!bad) {
        char fn[512]; snprintf(fn, sizeof fn, "%s/nan-now-%llu.blk", getenv("DM_TEMP") ? getenv("DM_TEMP") : "/data/local/tmp", (unsigned long long)e.t.serial);
        FILE *fo = fopen(fn, "wb"); if (fo) { fwrite(buf, 1, n, fo); fclose(fo); VLOG("NaN scan: texture ID %d serial %llu storage %p (pool flags %#x, layout %d): level 0 as it is now written to %s", id, (unsigned long long)e.t.serial, (void *)e.t.mem, pool_flags(e.t.pool), e.t.has_layout, fn); }
    }
    free(buf);
}
// DM_VK_NANSCAN: texture ID id's storage now against its last upload: changed with the tracker's knowledge (re-uploaded at the next submission) or without it (a missed write)
void vka_tex_id_check(int id) {
    nvn_pool_use(1); pthread_mutex_lock(&g_tmu);
    const treg_ent *te = direct_texture(id);
    if (id <= 0 || !te || !te->t.serial) { pthread_mutex_unlock(&g_tmu); nvn_pool_use(0); return; }
    smap_ent *e = map_get(te->t.serial); vka_img *im = e ? e->im : NULL;
    if (im && im->hash && watch_readable(im)) {
        uint64_t h = mem_hash(im->mem, im->L.size); int dirty = nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp);
        static _Atomic int n; if (h != im->hash && atomic_fetch_add(&n, 1) < 32) { char why[600]; nvn_dirty_debug(im->span, im->mem, im->L.size, im->stamp, why, sizeof why);
            {   // the mapping's protection as the kernel has it (diagnostic)
                FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t a = (uintptr_t)im->mem;
                while (f && fgets(ln, sizeof ln, f)) { unsigned long lo, hi; if (sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) { size_t k = strlen(why); ln[strcspn(ln, "\n")] = 0; snprintf(why + k, sizeof why - k, "; maps: %s", ln); break; } }
                if (f) fclose(f);
            }
            VLOG("NaN scan: texture ID %d serial %llu storage %p+%#llx changed since its upload; the dirty tracker %s: %s", id, (unsigned long long)im->serial, (const void *)im->mem, (unsigned long long)im->L.size, dirty ? "knows (re-upload pending)" : "MISSED it", why); }
    }
    pthread_mutex_unlock(&g_tmu); nvn_pool_use(0);
}
// What texture ID id is, for a report: its texture, the registration's view and the image (or why there is none)
uint64_t vka_tex_id_serial(int id, uint64_t *seq) {
    pthread_mutex_lock(&g_tmu); const treg_ent *e = id > 0 && id < (1 << 20) ? direct_texture(id) : NULL; uint64_t s = e ? e->t.serial : 0; smap_ent *m = s ? map_get(s) : NULL;
    *seq = m && m->im ? m->im->drawn_n : 0; pthread_mutex_unlock(&g_tmu);
    return s;
}
void vka_tex_wr(uint64_t serial, uint64_t v[4], int set) {
    pthread_mutex_lock(&g_tmu); smap_ent *e = map_get(serial); vka_img *im = e ? e->im : NULL;
    if (!set) { v[0] = im ? im->wr_frame : 0; v[1] = im ? im->wr_prev : 0; v[2] = im ? im->wr_run : 0; v[3] = im ? im->drawn_n : 0; }
    else if (im) { im->wr_frame = v[0]; im->wr_prev = v[1]; im->wr_run = v[2]; }
    pthread_mutex_unlock(&g_tmu);
}
uint32_t vka_tex_id_ver(int id) { return g_tver && id > 0 && id < (1 << 20) ? atomic_load_explicit(&g_tver[id], memory_order_acquire) : 0; }
void vka_tex_id_desc(int id, char *b, size_t n) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = direct_texture(id);
    if (id <= 0 || !te || !te->t.serial) { snprintf(b, n, "not registered"); pthread_mutex_unlock(&g_tmu); return; }
    treg_ent e = *te; smap_ent *m = map_get(e.t.serial); vka_img *im = m ? m->im : NULL;
    uint64_t held = vkps_serial(&g_sv[e.img ? 2 : 0], (uint32_t)id), ims = im ? im->serial : 0;   // what the pool slot was last written with, against the registration's image
    int mode = im ? im->mode : -1, wt = im ? im->wt : 0;
    // Diagnostic (aw104): the other live images whose storage starts at this texture's (an alias the GPU writes, which gpu_image_over counts), at most 4
    char oth[400]; size_t ol = 0; oth[0] = 0;
    { vka_fmt ef; int hf = vka_fmt_of(e.t.d.format, &ef), k, no = 0;
      for (vka_img *o = e.t.mem ? live_first(e.t.mem, &k) : NULL; o && no < 4 && ol < sizeof oth - 100; o = live_next(o, e.t.mem, &k)) {
          if (o == im || o->mem != e.t.mem) continue;
          no++; ol += (size_t)snprintf(oth + ol, sizeof oth - ol, "%s serial %llu format %#x vk %d %ux%ux%u levels %u flags %#x usage %#x gpu_owned %d mode %d same shape %d%s",
                                        no > 1 ? ";" : "", (unsigned long long)o->serial, o->d.format, (int)o->f.vk, o->w, o->h, o->layers, o->levels, o->d.flags, o->usage,
                                        o->gpu_owned, o->mode, hf ? same_shape(o, &e.t, &ef, 0) : -1, img_pool_dead(o) ? " (pool dead)" : ""); } }
    pthread_mutex_unlock(&g_tmu);
    unsigned pf = 0; int sp = 0; uint64_t plive = e.t.pool ? nvn_pool_live(e.t.pool, &pf, &sp) : 0;
    size_t ls = (size_t)snprintf(b, n, "storage %p+%#llx pool flags %#x%s, first content mode %d%s; ", (const void *)e.t.mem, (unsigned long long)e.t.L.size, pf,
                                 e.t.pool ? (plive ? "" : " (pool finalized)") : " (no pool)", mode, wt ? " (WriteTexels)" : "");   // mode: ST_ZERO 0, ST_FILL 1, ST_TRACK 2, ST_SPARSE 3
    if (ls >= n) return;
    b += ls; n -= ls;
    const view_t *v = e.has_v ? &e.v : NULL;
    size_t l0 = (size_t)snprintf(b, n, "slot holds image serial %llu, registration's image serial %llu%s; ", (unsigned long long)held, (unsigned long long)ims, held != ims ? " (DIFFERENT)" : "");
    if (l0 >= n) return;
    b += l0; n -= l0;
    snprintf(b, n, "serial %llu target %d format %#x %ux%ux%u levels %u flags %#x%s; view target %d layers %u+%u format %#x; image %s %ux%ux%u layers %u usage %#x",
             (unsigned long long)e.t.serial, e.t.d.target, e.t.d.format, e.t.d.width, e.t.d.height, e.t.d.depth, e.t.d.levels, e.t.d.flags, e.img ? " (image slot)" : "",
             v && v->set_target ? v->target : -1, v && v->set_layers ? v->min_layer : 0, v && v->set_layers ? v->nlayers : 0, v && v->set_format ? v->format : 0,
             im ? "made" : m ? "refused" : "not made", im ? im->w : 0, im ? im->h : 0, im ? im->depth : 0, im ? im->layers : 0, im ? im->usage : 0);
    if (oth[0]) VLOG("tex id %d serial %llu storage %p: other images over this storage:%s", id, (unsigned long long)e.t.serial, (const void *)e.t.mem, oth);   // (own line: the caller's buffer is short)
}
// DM_VK_TEX_PEEK (vka_draw.c): a texture ID and what it stands for, with the guest storage and the image, to tell which textures share an image
void vka_tex_id_peek(int id, char *b, size_t n) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = direct_texture(id);
    if (id <= 0 || !te || !te->t.serial) { snprintf(b, n, "not registered"); pthread_mutex_unlock(&g_tmu); return; }
    treg_ent e = *te; smap_ent *m = map_get(e.t.serial); vka_img *im = m ? m->im : NULL;
    uint64_t ims = im ? im->serial : 0; const void *imm = im ? im->mem : NULL; uint32_t iw = im ? im->w : 0, ih = im ? im->h : 0, il = im ? im->layers : 0, iv = im ? im->levels : 0; int fv = im ? (int)im->f.vk : 0;
    pthread_mutex_unlock(&g_tmu);
    const view_t *v = e.has_v ? &e.v : NULL;
    snprintf(b, n, "serial %llu target %d format %#x %ux%ux%u levels %u mem %p; view target %d levels %u+%u layers %u+%u; image %s serial %llu mem %p %ux%u layers %u levels %u vk %d",
             (unsigned long long)e.t.serial, e.t.d.target, e.t.d.format, e.t.d.width, e.t.d.height, e.t.d.depth, e.t.d.levels, (void *)e.t.mem,
             v && v->set_target ? v->target : -1, v && v->set_levels ? v->base_level : 0, v && v->set_levels ? v->nlevels : 0, v && v->set_layers ? v->min_layer : 0, v && v->set_layers ? v->nlayers : 0,
             im ? "made" : m ? "refused" : "not made", (unsigned long long)ims, imm, iw, ih, il, iv, fv);
}
int vka_tex_id_target(int id) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = direct_texture(id);
    int t = id > 0 && te && te->t.serial ? (te->has_v && te->v.set_target ? te->v.target : te->t.d.target) : -1;
    pthread_mutex_unlock(&g_tmu);
    return t;
}
// 1 when texture ID id's image (or registration) can form a Vulkan cube / cube-array view (square, 6+ layers a multiple of 6, 1 sample, view layers >= 6); 0 otherwise
int vka_tex_id_can_cube(int id) {
    pthread_mutex_lock(&g_tmu);
    int ok = 1;
    const treg_ent *e = direct_texture(id);
    if (id > 0 && e && e->t.serial) { smap_ent *m = map_get(e->t.serial); const vka_img *im = m ? m->im : NULL;
        uint32_t w = im ? im->w : e->t.d.width, h = im ? im->h : e->t.d.height;
        uint32_t layers = im ? im->layers : (e->t.d.target == NVN_TEXTURE_TARGET_CUBEMAP ? 6 : e->t.d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY || e->t.d.target == NVN_TEXTURE_TARGET_2D_ARRAY ? e->t.d.depth : 1);
        uint32_t samples = im ? im->samples : e->t.d.samples;
        uint32_t a0 = e->has_v && e->v.set_layers ? e->v.min_layer : 0;
        uint32_t na = e->has_v && e->v.set_layers && e->v.nlayers ? e->v.nlayers : (layers > a0 ? layers - a0 : 0);
        if (im && im->d.target == NVN_TEXTURE_TARGET_3D) na = 1;
        ok = w == h && layers >= 6 && !(layers % 6) && samples <= 1 && na >= 6;
    }
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
// A buffer texture (NVN_TEXTURE_TARGET_BUFFER, as the texture or its view names it) of texture ID id: its storage's guest address, its element count and its NVN format (the
// view's when it sets one). 0 = not a live buffer texture (vka_tbuf.c, which binds them: images are not made of them, img_create_)
int vka_tex_id_buffer(int id, uint64_t *addr, uint32_t *elems, int *format) {
    pthread_mutex_lock(&g_tmu);
    int r = 0;
    const treg_ent *e = direct_texture(id);
    if (id > 0 && e && e->t.serial) {
        int target = e->has_v && e->v.set_target ? e->v.target : e->t.d.target;
        if (target == NVN_TEXTURE_TARGET_BUFFER && e->t.mem && !treg_dead(id, e)) {
            *addr = (uint64_t)(uintptr_t)e->t.mem; *elems = e->t.d.width; *format = e->has_v && e->v.set_format ? e->v.format : e->t.d.format; r = 1;
        }
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
static VkComponentSwizzle swz1(int n) { return n >= 0 && n <= 5 ? (VkComponentSwizzle)(n + 1) : VK_COMPONENT_SWIZZLE_IDENTITY; }   // NVN ZERO ONE R G B A = Vulkan's minus 1
// The order in which shaders get the components of texture e, read as format vk: the view's, or the texture's own
VkComponentMapping vka_tex_components(const treg_ent *e, VkFormat vk) {
    const view_t *v = e->has_v ? &e->v : NULL; VkComponentMapping m = {0}; VkComponentSwizzle *c[4] = {&m.r, &m.g, &m.b, &m.a};
    if (v && v->set_swizzle) m = (VkComponentMapping){swz1(v->swz[0]), swz1(v->swz[1]), swz1(v->swz[2]), swz1(v->swz[3])};
    else if (e->t.set_swz) m = (VkComponentMapping){swz1(e->t.swz & 7), swz1(e->t.swz >> 3 & 7), swz1(e->t.swz >> 6 & 7), swz1(e->t.swz >> 9 & 7)};
    // A format without alpha reads 1 there; Vulkan's image has the unused bits. (The enum's identity stands for the component's own channel.)
    int vf_ = v && v->set_format ? v->format : e->t.d.format;
    if (vf_ == NVN_FORMAT_RGBX8_SRGB || vf_ == NVN_FORMAT_RGB5 || vf_ == NVN_FORMAT_BGR5 || (vf_ >= NVN_FORMAT_RGBX8 && vf_ <= NVN_FORMAT_RGBX32I) || vf_ == NVN_FORMAT_BGRX8 || vf_ == NVN_FORMAT_BGRX8_SRGB) {
        for (int i = 0; i < 4; i++) if (*c[i] == VK_COMPONENT_SWIZZLE_A || (i == 3 && *c[i] == VK_COMPONENT_SWIZZLE_IDENTITY)) *c[i] = VK_COMPONENT_SWIZZLE_ONE;
    }
    if (vk == VK_FORMAT_A1R5G5B5_UNORM_PACK16 && (vf_ == NVN_FORMAT_RGB5 || vf_ == NVN_FORMAT_RGB5A1)) {   // (fmt_ent_of: the format with red low is missing)
        for (int i = 0; i < 4; i++) { VkComponentSwizzle s = *c[i] == VK_COMPONENT_SWIZZLE_IDENTITY ? (VkComponentSwizzle)(VK_COMPONENT_SWIZZLE_R + i) : *c[i]; *c[i] = s == VK_COMPONENT_SWIZZLE_R ? VK_COMPONENT_SWIZZLE_B : s == VK_COMPONENT_SWIZZLE_B ? VK_COMPONENT_SWIZZLE_R : s; }
    }
    return m;
}
int vka_tex_id_components(int id, VkFormat vk, VkComponentMapping *m) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *e = direct_texture(id); int r = id > 0 && e && e->t.serial;
    if (r) *m = vka_tex_components(e, vk);
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// The format a sampled binding of shape dim reads texture e in: its view's, or that one's twin in the shader's numeric class (UNDEFINED: none)
static VkFormat sampled_format(const treg_ent *e, const vka_img *im, uint8_t dim) {
    vka_fmt f = view_fmt(e, im); int want = dim & DMSH_VK_DIM_SINT ? 2 : dim & DMSH_VK_DIM_UINT ? 1 : 0, have = f.kind == 1 ? 1 : f.kind == 2 ? 2 : 0;
    return f.kind > 2 ? VK_FORMAT_UNDEFINED : want == have ? f.view : class_twin(f.vk, want);
}
// Even an image with storage use may need a new format list. Remaking it
// copies its contents, which must happen before the rendering instance.
static int storage_pending(const treg_ent *e, vka_img *im, uint8_t dim) {
    int wide = vka_r64_image(dim);
    if (wide && (!wide_format() || im->f.bpb != 8 || compressed(&im->f))) return 0;
    if (im->m.z) return 1;
    // Decide where the copy belongs regardless of how long a reader keeps
    // the image. Wait only for the actual copy, outside the render pass.
    if (!(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && storage_able(im, VK_FORMAT_UNDEFINED)) return 1;
    if (im->par || im->nkids || im->no_storage || im->rs) return 0;
    vka_fmt f = view_fmt(e, im);
    int want = dim & DMSH_VK_DIM_SINT ? 2 : dim & DMSH_VK_DIM_UINT ? 1 : 0;
    VkFormat need = wide ? wide_format() : storage_format(&f, want);
    if (!need || need == im->f.vk) return 0;
    if (img_lists(im, need)) return !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && !im->fl.any && storage_able(im, need);
    if ((!wide && im->no_view >= VIEW_TRIES) || im->f.kind > 2 || compressed(&im->f) ||
        f.bpb != im->f.bpb || compressed(&f) || !storage_able(im, need)) return 0;
    if (!wide) im->no_view++;
    return 1;
}
// sampled < 0 is just the existence check for uploads made ahead of a draw.
static int tex_id_pending(int id, uint8_t dim, int sampled) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = direct_texture(id);
    int r = 0;
    if (id > 0 && te && te->t.serial && (te->t.d.target != NVN_TEXTURE_TARGET_BUFFER || !VKA_ENV("DM_VK_TBUF", 1))) {
        smap_ent *e = map_get(te->t.serial);
        r = !e;
        if (sampled > 0 && e && e->im && !e->im->holds) {
            r = sampled_need(sampled_format(te, e->im, dim), e->im) != VK_FORMAT_UNDEFINED;
            if (r) e->im->no_view++;
        } else if (!sampled && e && e->im) r = storage_pending(te, e->im, dim);
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
int vka_tex_id_pending(int id) { return tex_id_pending(id, 0, -1); }
VkSampler vka_samp_id(int id) {
    pthread_mutex_lock(&g_tmu);
    VkSampler s = VK_NULL_HANDLE;
    if (id > 0 && id < g_nsreg) {
        if (id >= g_nsres) { int n = g_nsreg; g_sres = realloc(g_sres, (size_t)n * sizeof *g_sres); memset(g_sres + g_nsres, 0, (size_t)(n - g_nsres) * sizeof *g_sres); g_nsres = n; }
        if (!(s = g_sres[id])) s = g_sres[id] = sampler_of(&g_sreg[id], 0);
    } else if (id >= SAMP_IDS) {
        const samp_par *entry = direct_sampler(id);
        if (entry) s = sampler_of(entry, 0);
    }
    pthread_mutex_unlock(&g_tmu);
    return s;
}
#endif
