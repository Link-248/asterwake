// Block-compressed textures (BC1 to BC7) on a GPU that has none of them, as most Mali phones. The Vulkan calls that make, view and fill such an image go through here: the image
// is made in a plain format with the same or more precision, and what is copied into it is decoded on the GPU on the way (vka_bc_decode.comp). The rest of the renderer goes on
// as if the device had the formats. It costs memory: two bytes for one with BC4 and BC5, four with BC2, BC3 and BC7, eight with BC1 and BC6H.
// Not possible: a copy out of such an image as blocks (left out, said once).
// Where the GPU has the formats nothing here is installed. DM_VK_BC_DECODE=1 (restart) uses it there too, to test it
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_bc_decode_spv.h"
#include <stdlib.h>

typedef struct { VkFormat as; uint8_t kind, blockw, roww; } soft_fmt;   // the plain format, the decoder's kind (vka_bc_block.h), words of a block and of a row of 4 texels
static int soft(VkFormat f, soft_fmt *o) {
    static const soft_fmt t[] = {
        {VK_FORMAT_R8G8B8A8_UNORM, 1, 2, 4}, {VK_FORMAT_R8G8B8A8_SRGB, 1, 2, 4}, {VK_FORMAT_R8G8B8A8_UNORM, 2, 2, 4}, {VK_FORMAT_R8G8B8A8_SRGB, 2, 2, 4},   // BC1 without and with alpha
        {VK_FORMAT_R8G8B8A8_UNORM, 3, 4, 4}, {VK_FORMAT_R8G8B8A8_SRGB, 3, 4, 4}, {VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 4}, {VK_FORMAT_R8G8B8A8_SRGB, 4, 4, 4},   // BC2, BC3
        {VK_FORMAT_R8_UNORM, 5, 2, 1}, {VK_FORMAT_R8_SNORM, 6, 2, 1}, {VK_FORMAT_R8G8_UNORM, 7, 4, 2}, {VK_FORMAT_R8G8_SNORM, 8, 4, 2},                     // BC4, BC5
        {VK_FORMAT_R16G16B16A16_SFLOAT, 9, 4, 8}, {VK_FORMAT_R16G16B16A16_SFLOAT, 10, 4, 8}, {VK_FORMAT_R8G8B8A8_UNORM, 11, 4, 4}, {VK_FORMAT_R8G8B8A8_SRGB, 11, 4, 4}};   // BC6H, BC7
    _Static_assert(VK_FORMAT_BC7_SRGB_BLOCK - VK_FORMAT_BC1_RGB_UNORM_BLOCK == 15, "the block formats follow each other");
    if (f < VK_FORMAT_BC1_RGB_UNORM_BLOCK || f > VK_FORMAT_BC7_SRGB_BLOCK) return 0;
    *o = t[f - VK_FORMAT_BC1_RGB_UNORM_BLOCK]; return 1;
}
static VkFormat plain(VkFormat f) { soft_fmt s; return soft(f, &s) ? s.as : f; }

#define SOFT_FNS(X) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties2) \
    X(vkGetPhysicalDeviceSparseImageFormatProperties) X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage)
#define SOFT_DECL(f) PFN_##f f;
static struct { SOFT_FNS(SOFT_DECL) } N;   // the entries below these

// ---------- The images made so ----------
typedef struct node { struct node *next; VkImage img; VkFormat f; uint32_t w, h; } node;
enum { SLOTS = 4096 };
static node *g_node[SLOTS]; static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static node **slot_of(VkImage i) { uint64_t v = (uint64_t)(uintptr_t)i; return &g_node[(v >> 4 ^ v >> 16) % SLOTS]; }
static int known(VkImage i, node *o) {
    pthread_mutex_lock(&g_mu); node *n = *slot_of(i); while (n && n->img != i) n = n->next;
    if (n) *o = *n;
    pthread_mutex_unlock(&g_mu); return n != NULL;
}

// ---------- Making and asking ----------
static void VKAPI_CALL s_vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice pd, VkFormat f, VkFormatProperties *p) {
    N.vkGetPhysicalDeviceFormatProperties(pd, plain(f), p); if (plain(f) == f) return;
    p->linearTilingFeatures = p->bufferFeatures = 0;
    p->optimalTilingFeatures &= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
}
static VkResult VKAPI_CALL s_vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice pd, VkFormat f, VkImageType t, VkImageTiling l, VkImageUsageFlags u, VkImageCreateFlags c, VkImageFormatProperties *p) {
    return plain(f) != f && c & VK_IMAGE_CREATE_SPARSE_BINDING_BIT ? VK_ERROR_FORMAT_NOT_SUPPORTED : N.vkGetPhysicalDeviceImageFormatProperties(pd, plain(f), t, l, u, c, p);
}
static VkResult VKAPI_CALL s_vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice pd, const VkPhysicalDeviceImageFormatInfo2 *i, VkImageFormatProperties2 *p) {
    if (plain(i->format) == i->format) return N.vkGetPhysicalDeviceImageFormatProperties2(pd, i, p);
    return s_vkGetPhysicalDeviceImageFormatProperties(pd, i->format, i->type, i->tiling, i->usage, i->flags, &p->imageFormatProperties);
}
static void VKAPI_CALL s_vkGetPhysicalDeviceSparseImageFormatProperties(VkPhysicalDevice pd, VkFormat f, VkImageType t, VkSampleCountFlagBits s, VkImageUsageFlags u, VkImageTiling l, uint32_t *n, VkSparseImageFormatProperties *p) {
    if (plain(f) != f) *n = 0; else N.vkGetPhysicalDeviceSparseImageFormatProperties(pd, f, t, s, u, l, n, p);
}
static VkResult VKAPI_CALL s_vkCreateImage(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out) {
    if (plain(ci->format) == ci->format) return N.vkCreateImage(d, ci, a, out);
    VkImageCreateInfo c = *ci; c.format = plain(c.format);
    VkFormat f[16]; VkImageFormatListCreateInfo list; const VkImageFormatListCreateInfo *had = ci->pNext;
    if (had && had->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) {
        uint32_t n = 0;
        for (uint32_t k = 0; k < had->viewFormatCount && n < 16; k++) { uint32_t j = 0; while (j < n && f[j] != plain(had->pViewFormats[k])) j++; if (j == n) f[n++] = plain(had->pViewFormats[k]); }
        list = *had; list.viewFormatCount = n; list.pViewFormats = f; c.pNext = &list;
    }
    node *n = malloc(sizeof *n); if (!n) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkResult r = N.vkCreateImage(d, &c, a, out); if (r) { free(n); return r; }
    pthread_mutex_lock(&g_mu); node **s = slot_of(*out); *n = (node){*s, *out, ci->format, ci->extent.width, ci->extent.height}; *s = n; pthread_mutex_unlock(&g_mu);
    return r;
}
static void VKAPI_CALL s_vkDestroyImage(VkDevice d, VkImage i, const VkAllocationCallbacks *a) {
    pthread_mutex_lock(&g_mu); node **p = slot_of(i); while (*p && (*p)->img != i) p = &(*p)->next;
    if (*p) { node *n = *p; *p = n->next; free(n); }
    pthread_mutex_unlock(&g_mu); N.vkDestroyImage(d, i, a);
}
static VkResult VKAPI_CALL s_vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out) {
    VkImageViewCreateInfo c = *ci; c.format = plain(c.format); return N.vkCreateImageView(d, &c, a, out);
}

// ---------- Copies ----------
// Both buffers are used again by every copy, in the order of the one queue: each use begins with a barrier
enum { TEXELS = 16 << 20, BLOCKS = 8 << 20, JOBS = 64 };
typedef struct { uint32_t kind, from, from_pitch, to, width, height, block_words, row_words; } params;   // vka_bc_decode.comp
static VkBuffer g_texels, g_blocks; static VkDescriptorSetLayout g_dsl; static VkPipelineLayout g_pl; static VkPipeline g_pipe;
typedef struct { VkDeviceSize from; uint32_t pitch, to, w, h; } job;
typedef struct { VkCommandBuffer cb; VkBuffer src; VkImage dst; VkImageLayout l; soft_fmt f; int n; uint32_t used; job j[JOBS]; VkBufferImageCopy c[JOBS]; } batch;

static void flush(batch *b) {
    if (!b->n) return;
    VkDeviceSize lo = UINT64_MAX, hi = 0;
    for (int k = 0; k < b->n; k++) {
        VkDeviceSize end = b->j[k].from + 4ull * ((b->j[k].h - 1) * (uint64_t)b->j[k].pitch + b->j[k].w * b->f.blockw);
        if (b->j[k].from < lo) lo = b->j[k].from;
        if (end > hi) hi = end;
    }
    lo -= lo % V.sb_align;
    VkDescriptorBufferInfo buf[2] = {{b->src, lo, hi - lo}, {g_texels, 0, VK_WHOLE_SIZE}}; VkWriteDescriptorSet wr[2];
    for (uint32_t k = 0; k < 2; k++) wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = k, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buf[k]};
    vka_barrier(b->cb);
    vk.vkCmdBindPipeline(b->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe);
    vk.vkCmdPushDescriptorSetKHR(b->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pl, 0, 2, wr);
    for (int k = 0; k < b->n; k++) {
        const job *j = &b->j[k]; params p = {b->f.kind, (uint32_t)((j->from - lo) / 4), j->pitch, j->to, j->w, j->h, b->f.blockw, b->f.roww};
        vk.vkCmdPushConstants(b->cb, g_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
        vk.vkCmdDispatch(b->cb, (j->w + 7) / 8, (j->h + 7) / 8, 1);
    }
    if (b->cb == vka_rp_cb()) vka_compute_push_invalidate();
    vka_barrier(b->cb);
    N.vkCmdCopyBufferToImage(b->cb, g_texels, b->dst, b->l, (uint32_t)b->n, b->c);
    b->n = 0; b->used = 0;
}
// One slice of w x h texels whose blocks begin at from, pitch words a row of blocks
static void add(batch *b, VkDeviceSize from, uint32_t pitch, VkImageSubresourceLayers sub, VkOffset3D at, uint32_t w, uint32_t h) {
    uint32_t bw = (w + 3) / 4, row = bw * b->f.roww * 4;   // words of a row of blocks, decoded
    for (uint32_t y = 0, bh = (h + 3) / 4; y < bh;) {
        uint32_t fit = (TEXELS / 4 - b->used) / row;
        if (!fit || b->n == JOBS) { if (!b->n) { VRED_ONCE("a compressed texture %u wide does not fit the decoder", w); return; } flush(b); continue; }
        uint32_t rows = bh - y < fit ? bh - y : fit;
        b->j[b->n] = (job){from + 4ull * y * pitch, pitch, b->used, bw, rows};
        b->c[b->n++] = (VkBufferImageCopy){4ull * b->used, bw * 4, rows * 4, sub, {at.x, at.y + (int32_t)(y * 4), at.z}, {w, y + rows == bh ? h - y * 4 : rows * 4, 1}};
        b->used += rows * row; y += rows;
    }
}
static void VKAPI_CALL s_vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer src, VkImage img, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) {
    node i; if (!known(img, &i)) { N.vkCmdCopyBufferToImage(cb, src, img, l, n, r); return; }
    batch b; b.cb = cb; b.src = src; b.dst = img; b.l = l; b.n = 0; b.used = 0; soft(i.f, &b.f);
    for (uint32_t k = 0; k < n; k++) {
        uint32_t pitch = ((r[k].bufferRowLength ? r[k].bufferRowLength : r[k].imageExtent.width) + 3) / 4 * b.f.blockw;
        uint32_t rows = ((r[k].bufferImageHeight ? r[k].bufferImageHeight : r[k].imageExtent.height) + 3) / 4;
        for (uint32_t a = 0; a < r[k].imageSubresource.layerCount; a++) for (uint32_t z = 0; z < r[k].imageExtent.depth; z++) {
            VkImageSubresourceLayers sub = r[k].imageSubresource; sub.baseArrayLayer += a; sub.layerCount = 1;
            VkOffset3D at = r[k].imageOffset; at.z += (int32_t)z;
            add(&b, r[k].bufferOffset + 4ull * (a * r[k].imageExtent.depth + z) * rows * pitch, pitch, sub, at, r[k].imageExtent.width, r[k].imageExtent.height);
        }
    }
    flush(&b);
}
static void VKAPI_CALL s_vkCmdCopyImageToBuffer(VkCommandBuffer cb, VkImage img, VkImageLayout l, VkBuffer dst, uint32_t n, const VkBufferImageCopy *r) {
    node i; if (!known(img, &i)) N.vkCmdCopyImageToBuffer(cb, img, l, dst, n, r);
    else VRED_ONCE("a copy out of a compressed texture (VkFormat %d) is left out: this GPU has no such textures, so its blocks are gone", i.f);
}
// Blocks a game made itself, in an image with one texel a block: through g_blocks, as many rows at a time as fit
static void blocks_in(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImageLayout dl, const node *d, const VkImageCopy *r) {
    batch b; b.cb = cb; b.src = g_blocks; b.dst = d->img; b.l = dl; b.n = 0; b.used = 0; soft(d->f, &b.f);
    uint32_t w = r->extent.width, h = r->extent.height, line = w * b.f.blockw * 4, most = line ? BLOCKS / line : 0; if (!most) return;
    uint32_t mw = d->w >> r->dstSubresource.mipLevel, mh = d->h >> r->dstSubresource.mipLevel; mw = mw ? mw : 1; mh = mh ? mh : 1;
    uint32_t slices = r->srcSubresource.layerCount > r->extent.depth ? r->srcSubresource.layerCount : r->extent.depth;
    for (uint32_t z = 0; z < slices; z++) for (uint32_t y = 0; y < h; y += most) {
        uint32_t rows = h - y < most ? h - y : most, x0 = (uint32_t)r->dstOffset.x, y0 = (uint32_t)r->dstOffset.y + y * 4; if (x0 >= mw || y0 >= mh) continue;
        VkImageSubresourceLayers ss = r->srcSubresource, ds = r->dstSubresource; VkOffset3D so = r->srcOffset, dt = r->dstOffset; so.y += (int32_t)y; dt.y = (int32_t)y0;
        if (ss.layerCount > 1) ss.baseArrayLayer += z; else so.z += (int32_t)z;
        if (ds.layerCount > 1) ds.baseArrayLayer += z; else dt.z += (int32_t)z;
        ss.layerCount = ds.layerCount = 1;
        vka_barrier(cb);
        N.vkCmdCopyImageToBuffer(cb, s, sl, g_blocks, 1, &(VkBufferImageCopy){0, 0, 0, ss, so, {w, rows, 1}});
        add(&b, 0, w * b.f.blockw, ds, dt, w * 4 < mw - x0 ? w * 4 : mw - x0, rows * 4 < mh - y0 ? rows * 4 : mh - y0); flush(&b);
    }
}
static void VKAPI_CALL s_vkCmdCopyImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) {
    node si, di; int sc = known(s, &si), dc = known(d, &di);
    if (sc == dc && (!sc || plain(si.f) == plain(di.f))) N.vkCmdCopyImage(cb, s, sl, d, dl, n, r);
    else if (sc) VRED_ONCE("a copy of a compressed texture's blocks (VkFormat %d) into another image is left out: this GPU has no such textures", si.f);
    else for (uint32_t k = 0; k < n; k++) blocks_in(cb, s, sl, dl, &di, &r[k]);
}

// ---------- Setting up ----------
static VkBuffer make_buffer(VkDeviceSize n, VkBufferUsageFlags u) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = u | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT}; VkBuffer b; VkDeviceMemory m; if (vk.vkCreateBuffer(V.dev, &bi, NULL, &b)) return VK_NULL_HANDLE;
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    return ai.memoryTypeIndex != UINT32_MAX && !vk.vkAllocateMemory(V.dev, &ai, NULL, &m) && !vk.vkBindBufferMemory(V.dev, b, m, 0) ? b : VK_NULL_HANDLE;
}
static int make_decoder(void) {
    VkDescriptorSetLayoutBinding bd[2];
    for (uint32_t k = 0; k < 2; k++) bd[k] = (VkDescriptorSetLayoutBinding){k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo ds = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = bd};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params)};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof bc_decode_spv, .pCode = bc_decode_spv}; VkShaderModule m;
    if (vk.vkCreateDescriptorSetLayout(V.dev, &ds, NULL, &g_dsl) || vk.vkCreatePipelineLayout(V.dev, &pl, NULL, &g_pl) || vk.vkCreateShaderModule(V.dev, &sm, NULL, &m)) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = g_pl, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_pipe); vk.vkDestroyShaderModule(V.dev, m, NULL);
    return !r && (g_texels = make_buffer(TEXELS, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) && (g_blocks = make_buffer(BLOCKS, VK_BUFFER_USAGE_TRANSFER_DST_BIT));
}
void vka_bcsoft_install(void) {   // vka_dev.c, after the encoder and the barriers: what is recorded here goes through them
    VkFormatProperties p; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_BC7_UNORM_BLOCK, &p);
    if (p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT && !VKA_ENV("DM_VK_BC_DECODE", 0)) return;
    if (!V.push_desc || !make_decoder()) { VRED("this GPU has no BC textures and they cannot be decoded (push descriptors %d): such textures stay empty", V.push_desc); return; }
#define SOFT_HOOK(f) N.f = vk.f; if (N.f) vk.f = s_##f;
    SOFT_FNS(SOFT_HOOK)
    VLOG("BC textures are decoded into plain ones when they are loaded%s", p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT ? " (DM_VK_BC_DECODE=1)" : ": this GPU has none");
}
#endif
