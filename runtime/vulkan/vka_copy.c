// Replay, one part: buffer updates, clears and copies between buffers and textures
#if defined(__ANDROID__)
#include "vka_exec_parts.h"
void buf_copy(uint64_t src, uint64_t dst, uint64_t n) {
    uint64_t total = n;
    while (n) {
        VkBuffer sb, db; VkDeviceSize so, dof;
        uint64_t ps, pd;
        uint64_t a = vka_buffer_run(src, n, &sb, &so, &ps), b = vka_buffer_run(dst, n, &db, &dof, &pd), k = a < b ? a : b;
        uint64_t hole = k ? 0 : !b ? hole_run(dst, n) : hole_run(src, n < b ? n : b);
        if (hole) {
            if (b) { if ((dst | hole) & 3) VRED_ONCE("a buffer copy from an unmapped page of a virtual pool ends between words: its zeros are left out"); else buf_fill(dst, hole, 0); }
            src += hole; dst += hole; n -= hole; continue;
        }
        if (!k) {
            if (g_crumb_lv >= 5 && src >= total - n && dst >= total - n && src <= UINT64_MAX - n)
                prefix_dropped(dst, n, "copy", (!a ? 1u : 0) | (!b ? 2u : 0));
            static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8) VRED("buffer copy %#llx → %#llx (%llu bytes): %s is not in placed guest RAM", (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n, a ? "the destination" : "the source"); return; }
        if (ps != pd) {
            if ((ps < pd ? pd - ps : ps - pd) < k) { VRED_ONCE("buffer copy overlaps its physical source"); return; }
            VkBufferCopy c = {so, dof, k}; vk.vkCmdCopyBuffer(g_cb, sb, db, 1, &c);
            if (g_crumb_lv >= 5) prefix_transfer_note(db, dof, k, "copy");
            // Only a complete, contiguous command can transfer a whole tiled image.
            vka_tex_gw_copy(k == total ? g_cb : VK_NULL_HANDLE, ps, pd, k);
        }
        src += k; dst += k; n -= k;
    }
}
void vka_buf_copy(uint64_t src, uint64_t dst, uint64_t n) { vka_rw_pre(g_cb); buf_copy(src, dst, n); }
void buf_fill(uint64_t dst, uint64_t n, uint32_t value) {
    uint64_t start = dst;
    if ((dst | n) & 3) { VRED_ONCE("buffer fill at %#llx of %llu bytes is not 4-byte aligned", (unsigned long long)dst, (unsigned long long)n); return; }
    while (n) {
        VkBuffer b; VkDeviceSize o; uint64_t p, k = vka_buffer_run(dst, n, &b, &o, &p);
        uint64_t hole = k ? 0 : hole_run(dst, n);
        if (hole) { dst += hole; n -= hole; continue; }
        if (!k) {
            if (g_crumb_lv >= 5 && dst >= start) prefix_dropped(dst, n, value ? "fill" : "zero", 2);
            VRED_ONCE("buffer fill at %#llx is not in placed guest RAM", (unsigned long long)dst); return; }
        if ((o | k) & 3) { VRED_ONCE("buffer fill crosses a misaligned physical range"); return; }
        vka_tex_gw_fill(p, k, value);
        fill_range(g_cb, b, o, k, value); dst += k; n -= k;
        if (g_crumb_lv >= 5) prefix_transfer_note(b, o, k, value ? "fill" : "zero");
    }
}
// Outside rendering, only when staging failed. Check the entire range before
// recording any bytes. Joined writes can exceed one vkCmdUpdateBuffer.
int vka_update_inline(VkCommandBuffer cb, uint64_t dst, uint64_t n, const void *data, int deferred) {
    if (!n || dst > UINT64_MAX - n || ((dst | n) & 3)) {
        prefix_update_drop(dst, n, 0, deferred ? "deferred-invalid" : "inline-invalid");
        VRED_ONCE("invalid inline buffer range without staging memory");
        return 0;
    }
    for (int emit = 0; emit < 2; emit++) {
        for (uint64_t done = 0; done < n;) {
            VkBuffer b; VkDeviceSize off; uint64_t p;
            // Deferred writes were accepted only for placed ranges, and already tracked.
            uint64_t k = deferred ? vka_addr_run(dst + done, n - done, &b, &off)
                                  : vka_buffer_run(dst + done, n - done, &b, &off, &p);
            if (!k || ((off | k) & 3)) {
                // The validation pass has not issued even its successful prefix.
                prefix_update_drop(dst, n, emit ? done : 0, deferred ? "deferred-inline" : "inline");
                VRED_ONCE("unmapped or misaligned inline buffer update at %#llx", (unsigned long long)(dst + done));
                return 0;
            }
            if (emit) {
                const uint8_t *src = (const uint8_t *)data + done;
                if (!deferred) vka_tex_gw_update(p, k, src);
                for (uint64_t i = 0; i < k;) {
                    uint64_t size = k - i > 65536 ? 65536 : k - i;
                    vk.vkCmdUpdateBuffer(cb, b, off + i, size, src + i);
                    if (g_crumb_lv >= 5) prefix_transfer_note(b, off + i, size, "inline");
                    i += size;
                }
            }
            done += k;
        }
    }
    return 1;
}
void buf_update(const void *data, uint64_t dst, uint64_t n) {   // inline data, in GPU order: through scratch memory
    if (!n) return;
    vka_span s;
    if (!vka_scratch(n, 16, &s)) { vka_update_inline(g_cb, dst, n, data, 0); return; }
    memcpy(s.ptr, data, n);
    for (uint64_t done = 0; done < n;) {
        VkBuffer b; VkDeviceSize o; uint64_t p, k = vka_buffer_run(dst + done, n - done, &b, &o, &p);
        if (!k) {
            prefix_update_drop(dst, n, done, "stage");
            VRED_ONCE("inline buffer update at %#llx is not in placed guest RAM", (unsigned long long)(dst + done));
            return;
        }
        vka_tex_gw_update(p, k, (const uint8_t *)data + done);
        VkBufferCopy c = {s.off + done, o, k}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &c); done += k;
        if (g_crumb_lv >= 5) prefix_transfer_note(b, o, k, "stage");
    }
}

// ---------- Clears ----------
static float srgb_enc(float c) { c = c < 0 ? 0 : c > 1 ? 1 : c; return c <= 0.0031308f ? 12.92f * c : 1.055f * powf(c, 1 / 2.4f) - 0.055f; }
static VkClearColorValue color_value(const vka_fmt *f, const float rgba[4]) {
    VkClearColorValue v;
    for (int i = 0; i < 4; i++) {
        if (f->kind == 1) v.uint32[i] = (uint32_t)rgba[i];
        else if (f->kind == 2) v.int32[i] = (int32_t)rgba[i];
        else v.float32[i] = f->srgb && i < 3 ? srgb_enc(rgba[i]) : rgba[i];
    }
    return v;
}
static void level_size(const vka_img *im, uint32_t lv, uint32_t *w, uint32_t *h) { *w = im->w >> lv ? im->w >> lv : 1; *h = im->h >> lv ? im->h >> lv : 1; }
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl) {
    *lv = has_v && v->set_levels ? v->base_level : 0;
    *l0 = has_v && v->set_layers ? v->min_layer : 0;
    if (!vka_img_lv(im, lv)) { *lv = im->levels; *nl = 0; return; }   // a level the image leaves out (a sparse texture's unmapped levels)
    uint32_t all = vka_img_slices(im, *lv);
    *nl = has_v && v->set_layers && v->nlayers ? v->nlayers : all - (*l0 < all ? *l0 : 0);
    if (*l0 + *nl > all) *nl = *l0 < all ? all - *l0 : 0;
}
static uint32_t rgb9e5(const float c[4]) {   // the shared-exponent texel nearest to a colour (EXT_texture_shared_exponent's encoding)
    float v[3], m = 0; for (int i = 0; i < 3; i++) { v[i] = c[i] > 0 ? c[i] < 65408.f ? c[i] : 65408.f : 0; if (v[i] > m) m = v[i]; }
    int e; frexpf(m, &e); if (m == 0 || e < -15) e = -15;
    if (floorf(ldexpf(m, 9 - e) + 0.5f) >= 512) e++;
    uint32_t w = (uint32_t)(e + 15) << 27; for (int i = 0; i < 3; i++) w |= (uint32_t)floorf(ldexpf(v[i], 9 - e) + 0.5f) << (9 * i);
    return w;
}
// A clear of part of a level: one dynamic-rendering pass over the attachment, vkCmdClearAttachments in the rectangle
static void clear_rect(vka_img *im, VkFormat fmt, VkImageAspectFlags asp, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rc, const VkClearValue *val) {
    int color = asp == VK_IMAGE_ASPECT_COLOR_BIT; uint32_t lw, lh; level_size(im, lv, &lw, &lh);
    if (im->f.vk == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 && fmt == im->f.vk && !im->block_writer) {   // no attachment on any device: the texel, written as data
        int64_t x0 = rc.offset.x > 0 ? rc.offset.x : 0, y0 = rc.offset.y > 0 ? rc.offset.y : 0, x1 = (int64_t)rc.offset.x + rc.extent.width, y1 = (int64_t)rc.offset.y + rc.extent.height; vka_span b;
        if (x1 > lw) x1 = lw; if (y1 > lh) y1 = lh; if (x1 <= x0 || y1 <= y0) return;
        uint32_t w = (uint32_t)(x1 - x0), h = (uint32_t)(y1 - y0); int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
        if (!vka_scratch((VkDeviceSize)w * h * 4, 4, &b)) { VRED_ONCE("partial clear of an RGB9E5 texture: no scratch memory: left out"); return; }
        vk.vkCmdFillBuffer(g_cb, b.buf, b.off, (VkDeviceSize)w * h * 4, rgb9e5(val->color.float32)); vka_barrier(g_cb);
        for (uint32_t l = l0; l < l0 + nl; l++) {
            VkBufferImageCopy r = {b.off, 0, 0, {asp, lv, is3d ? 0 : l, 1}, {(int32_t)x0, (int32_t)y0, is3d ? (int32_t)l : 0}, {w, h, 1}}; vk.vkCmdCopyBufferToImage(g_cb, b.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r); }
        return;
    }
    if (!(im->usage & (color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) {
        VRED_ONCE("partial clear of a texture that cannot be an attachment (serial %llu format %#x)", (unsigned long long)im->serial, im->d.format); return; }
    VkImageView view = vka_view(im, fmt, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l0, nl, NULL);
    if (!view) return;
    uint32_t w, h; level_size(im, lv, &w, &h);
    VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = nl, .colorAttachmentCount = color, .pColorAttachments = color ? &a : NULL,
                          .pDepthAttachment = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &a : NULL, .pStencilAttachment = im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT ? &a : NULL};
    vk.vkCmdBeginRendering(g_cb, &ri);
    VkClearAttachment ca = {asp, 0, *val}; VkClearRect cr = {rc, 0, nl};
    vk.vkCmdClearAttachments(g_cb, 1, &ca, 1, &cr);
    vk.vkCmdEndRendering(g_cb);
    im->block_wrote = 1; if (im->block_writer) vka_block_store(g_cb, im, lv, l0, nl, rc);
}
static int scissored(const vka_img *im, uint32_t lv, VkRect2D *rc) {   // 1 = the scissor leaves part of the level out; rc = what is left (may be empty)
    uint32_t w, h; level_size(im, lv, &w, &h);
    *rc = (VkRect2D){{0, 0}, {w, h}};
    if (!S.has_sc) return 0;
    int64_t x0 = S.sc.x > 0 ? S.sc.x : 0, y0 = S.sc.y > 0 ? S.sc.y : 0, x1 = (int64_t)S.sc.x + S.sc.w, y1 = (int64_t)S.sc.y + S.sc.h;
    if (im->half) { x0 /= 2; y0 /= 2; x1 = (x1 + 1) / 2; y1 = (y1 + 1) / 2; }
    if (x1 > w) x1 = w; if (y1 > h) y1 = h;
    if (x1 <= x0 || y1 <= y0) { rc->extent = (VkExtent2D){0, 0}; return 1; }
    *rc = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    return !(x0 == 0 && y0 == 0 && x1 == w && y1 == h);
}
// Clears of the bound targets go into the render pass over them (vka_rp_clear): the title's 63 draws took 59 passes when each clear and rebinding ended the pass. Outside a
// pass otherwise (vka_clear_outside); DM_VK_PASS_CLEARS=0 keeps them all outside
static int clear_in_pass(const vka_pclear *c) {
    int on = VKA_ENV("DM_VK_PASS_CLEARS", 1);
    if (on && vka_rp_clear(&S.rt, S.has_rt, &S.d, c)) { g_n_pclear++; return 1; }
    vka_rp_end();
    return 0;
}
void vka_clear_outside(const vka_pclear *c) {
    vka_img *im = c->im; VkClearValue val = c->out;
    if (c->ci >= 0) {
        int is3d = im->d.target == NVN_TEXTURE_TARGET_3D, some = is3d && (c->l0 || c->nl < vka_img_slices(im, c->lv));   // some of a 3D texture's slices: through a 2D-array view of them
        if (c->whole && c->fmt == im->f.vk && !some) {
            VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, c->lv, 1, is3d ? 0 : c->l0, is3d ? 1 : c->nl};
            vk.vkCmdClearColorImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.color, 1, &rg);
            im->block_wrote = 1; if (im->block_writer) vka_block_store(g_cb, im, c->lv, c->l0, c->nl, c->rc);
        } else clear_rect(im, c->fmt, VK_IMAGE_ASPECT_COLOR_BIT, c->lv, c->l0, c->nl, c->rc, &val);
    } else {
        if (c->whole) { VkImageSubresourceRange rg = {c->asp, c->lv, 1, c->l0, c->nl}; vk.vkCmdClearDepthStencilImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.depthStencil, 1, &rg); }
        else clear_rect(im, im->f.vk, c->asp, c->lv, c->l0, c->nl, c->rc, &val);
    }
    vka_barrier(g_cb);
}
// A colour clear with a channel mask (STAR WARS: The Force Unleashed clears alpha alone, mask 0x8): Vulkan's clears write every channel, so it is a draw. A full-viewport
// triangle (the present's rot.vert) whose fragment shader writes the clear colour (a push constant at offset 32; float, uint or sint by the target's kind) with the mask as the
// pipeline's colour write mask. One pipeline per view format, sample count and mask
static struct { VkFormat f; uint32_t samples, mask; VkPipeline p; } g_cmc[32];
static int g_ncmc;
static VkPipelineLayout g_cmc_lay;
static VkShaderModule g_cmc_vs, g_cmc_fs[3];
static int cmc_ready(void) {
    static int st; if (st) return st > 0;
    st = -1;
    static const uint32_t *const fs[3] = {vka_clearf_frag, vka_clearu_frag, vka_cleari_frag};
    static const size_t fn[3] = {sizeof vka_clearf_frag, sizeof vka_clearu_frag, sizeof vka_cleari_frag};
    VkPushConstantRange pc[2] = {{VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)}, {VK_SHADER_STAGE_FRAGMENT_BIT, 32, sizeof(VkClearColorValue)}};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 2, .pPushConstantRanges = pc};
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
    VkResult r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_cmc_lay);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_cmc_vs);
    for (int i = 0; i < 3 && !r; i++) { VkShaderModuleCreateInfo m = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = fn[i], .pCode = fs[i]}; r = vk.vkCreateShaderModule(V.dev, &m, NULL, &g_cmc_fs[i]); }
    if (r) { VRED("masked colour clear: layout / shaders %d", r); return 0; }
    st = 1; return 1;
}
static VkPipeline cmc_pipeline(VkFormat f, uint32_t samples, int kind, uint32_t mask) {
    for (int i = 0; i < g_ncmc; i++) if (g_cmc[i].f == f && g_cmc[i].samples == samples && g_cmc[i].mask == mask) return g_cmc[i].p;
    if (g_ncmc == 32 || kind < 0 || kind > 2 || !cmc_ready()) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_cmc_vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = g_cmc_fs[kind], .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)samples};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = mask};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &f};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_cmc_lay};
    VkPipeline p = VK_NULL_HANDLE; VkResult r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
    if (r) { VRED_ONCE("masked colour clear pipeline (format %d, mask %#x): %d", f, mask, r); return VK_NULL_HANDLE; }
    g_cmc[g_ncmc++] = (typeof(g_cmc[0])){f, samples, mask, p};
    return p;
}
static void color_masked(vka_img *im, VkFormat fmt, int kind, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rc, uint32_t mask, const VkClearColorValue *val) {
    VkPipeline p = im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT ? cmc_pipeline(fmt, im->samples, kind, mask) : VK_NULL_HANDLE;
    if (!p) { VRED_ONCE("colour clear with channel mask %#x (format %d): no pipeline or not a render target: left", mask, fmt); return; }
    uint32_t w, h; level_size(im, lv, &w, &h);
    // A later view can fail after the first layer bound a static pipeline.
    vka_dyn_invalidate();
    for (uint32_t l = l0; l < l0 + nl; l++) {   // a layer at a time: the vertex shader writes no layer
        VkImageView view = vka_view(im, fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, l, 1, NULL);
        if (!view) return;
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
        vk.vkCmdBeginRendering(g_cb, &ri);
        float pv[6] = {0};
        VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushConstants(g_cb, g_cmc_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pv, pv);
        vk.vkCmdPushConstants(g_cb, g_cmc_lay, VK_SHADER_STAGE_FRAGMENT_BIT, 32, sizeof *val, val);
        vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &rc);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
        im->block_wrote = 1; if (im->block_writer) vka_block_store(g_cb, im, lv, l, 1, rc);
    }
}
// DM_VK_SUP_DIAG: a clear of one view need not clear all the image whose guest range the prune sees.
static int sup_clear(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, int whole) {
    return whole && !lv && im->levels == 1 && !l0 && nl == vka_img_slices(im, lv) ? VKA_SUP_CLEAR : VKA_SUP_PART;
}
int vka_grid_paint_context(char *buf, size_t size, int skip) {
    static uint64_t window;
    static unsigned lines[2];
    uint64_t w = g_frame / 600;
    if (w != window) { window = w; lines[0] = lines[1] = 0; }
    unsigned limit = skip ? 128u : 600u;
    if (lines[skip] >= limit) {
        if (lines[skip] == limit) {
            lines[skip]++;
            VLOG("grid f=%llu paint limit=%u skip=%d", (unsigned long long)g_frame, limit, skip);
        }
        return 0;
    }
    lines[skip]++;
    snprintf(buf, size, "grid f=%llu paint sub=%llu q=%llu fence=%llu rc=%s slot=%d inv=%d",
             (unsigned long long)g_frame, (unsigned long long)g_n_sub, (unsigned long long)S.serial,
             (unsigned long long)vka_rp_fence(), S.rc_skip ? "skip" : S.rc_gpu ? "gpu" : S.rc_eval ? "cpu" : "off",
             S.rc_gpu ? (int)S.rc_slot : -1, S.rc_gpu ? (int)S.rc_inv : 0);
    return 1;
}
void grid_target_request(const char *op) {
    if (!S.has_rt) return;
    for (int i=0;i<S.rt.n && i<8;i++) {
        const tex_t *t=S.rt.color[i];
        if (!t || t->d.format!=0xd || !vka_grid_desc(t->d.width,t->d.height,t->d.format,t->d.levels)) continue;
        char ctx[160];
        if (!vka_grid_paint_context(ctx,sizeof ctx,!!S.rc_skip)) return;
        VLOG("%s op=%s c=%d tex=%llu mem=%p levels=%u cb=%d",ctx,op,i,(unsigned long long)t->serial,(void *)t->mem,t->d.levels,!!g_cb);
    }
}
// Inspect only the recorded descriptor. A skipped clear must never create an image.
void grid_clear_request(const p_clear_color *c, const p_clear_tex *tc) {
    int i = c ? c->index : -1;
    const tex_t *t = tc ? tc->tex : S.has_rt && i >= 0 && i < S.rt.n && i < 8 ? S.rt.color[i] : NULL;
    if (!t || (t->d.format!=0xd) || !vka_grid_desc(t->d.width, t->d.height, t->d.format, t->d.levels)) return;
    char ctx[160];
    if (!vka_grid_paint_context(ctx, sizeof ctx, !!S.rc_skip)) return;
    const view_t *v = tc ? (tc->has_view ? &tc->view : NULL) : (S.rt.has_cview[i] ? &S.rt.cview[i] : NULL);
    VLOG("%s op=%s tex=%llu mem=%p fmt=%#x w=%u c=%d lv=%u layer=%d mask=%x cb=%d",
         ctx, tc ? "clear_tex_request" : "clear_color_request", (unsigned long long)t->serial, (void *)t->mem,
         t->d.format, t->d.width, i, (unsigned)(v && v->set_levels ? v->base_level : 0),
         (v && v->set_layers ? v->min_layer : 0) + (tc ? tc->r.zoffset : 0),
         (unsigned)(tc ? tc->mask : c->mask), !!g_cb);
}
// When an image cannot take the requested signed/unsigned view, vka_view uses its own format.
// Keep the same channel bits there. The masked draw also needs the actual attachment type.
static void clear_integer_view(const vka_img *im, vka_fmt *f, VkClearColorValue *val) {
    if (f->vk == im->f.vk || vkfl_has(&im->fl, im->f.vk, f->vk)) return;
    unsigned bits;
#define PAIR(name, n) \
    case VK_FORMAT_##name##_UINT: if (im->f.vk != VK_FORMAT_##name##_SINT) return; bits = n; break; \
    case VK_FORMAT_##name##_SINT: if (im->f.vk != VK_FORMAT_##name##_UINT) return; bits = n; break
    switch (f->vk) {
    PAIR(R8, 8); PAIR(R8G8, 8); PAIR(R8G8B8A8, 8);
    PAIR(R16, 16); PAIR(R16G16, 16); PAIR(R16G16B16A16, 16);
    PAIR(R32, 32); PAIR(R32G32, 32); PAIR(R32G32B32, 32); PAIR(R32G32B32A32, 32);
    default: return;
    }
#undef PAIR
    if (bits < 32) {
        uint32_t mask = (1u << bits) - 1, sign = im->f.kind == 2 ? 1u << (bits - 1) : 0;
        for (int i = 0; i < 4; i++) val->uint32[i] = ((val->uint32[i] & mask) ^ sign) - sign;
    }
    *f = im->f;
}
// A noninteger view uses the numeric conversion of the original signed or unsigned argument.
static const float *clear_floats(const p_clear_color *c, uint32_t op, float out[4]) {
    if (op == OP_CLEAR_COLOR) return c->rgba;
    for (int i = 0; i < 4; i++) {
        if (op == OP_CLEAR_COLOR_I) {
            int32_t s; memcpy(&s, &c->rgba[i], sizeof s);
            out[i] = (float)s;
        } else {
            uint32_t u; memcpy(&u, &c->rgba[i], sizeof u);
            out[i] = (float)u;
        }
    }
    return out;
}
void clear_color(const p_clear_color *c, uint32_t op, uint32_t size) {
    vka_rp_prep_clear(&S.rt, S.has_rt);
    if (S.rc_skip) return;
    if (!S.has_rt || c->index < 0 || c->index >= S.rt.n || c->index >= 8 || !S.rt.color[c->index]) { VRED_ONCE("color clear of target %d, which is not bound", c->index); return; }
    if (!c->mask) return;
    const tex_t *t = S.rt.color[c->index]; const view_t *v = &S.rt.cview[c->index]; int hv = S.rt.has_cview[c->index];
    vka_img *im = vka_tex_get(t, g_cb); vka_fmt f;
    if (!im || !vka_fmt_of(hv && v->set_format ? v->format : t->d.format, &f)) return;
    if (f.kind >= 3) { VRED_ONCE("color clear of a depth texture (format %#x)", t->d.format); return; }
    if (!(c->mask & 0xf)) return;
    vka_tex_own(im, g_cb);   // (zero-shared: memory of its own before the clear, which may also become the next pass's loadOp)
    uint32_t lv, l0, nl; rt_range(im, v, hv, &lv, &l0, &nl);
    if (lv >= im->levels || !nl) return;
    VkRect2D rc; int part = scissored(im, lv, &rc);
    if (!rc.extent.width) return;
    vka_fmt fl = f; fl.srgb = 0;   // in a pass the attachment is the sRGB view: the clear colour stays linear there
    vka_pclear pc = {c->index, im, f.vk, VK_IMAGE_ASPECT_COLOR_BIT, lv, l0, nl, rc, !part};
    float converted[4];
    if ((f.kind == 1 || f.kind == 2) && (op != OP_CLEAR_COLOR || size == sizeof(op_hdr) + sizeof(p_clear_color_exact))) {
        if (op == OP_CLEAR_COLOR) memcpy(&pc.out.color, ((const p_clear_color_exact *)c)->words, 16);
        else memcpy(&pc.out.color, c->rgba, 16);
        pc.in.color = pc.out.color;
    } else {
        const float *rgba = clear_floats(c, op, converted);
        pc.out.color = color_value(&f, rgba);
        pc.in.color = color_value(&fl, rgba);
    }
    if (f.vk != im->f.vk && (f.kind == 1 || f.kind == 2)) {
        clear_integer_view(im, &f, &pc.out.color);
        pc.fmt = f.vk;
        pc.in.color = pc.out.color;
    }
    if ((c->mask & 0xf) != 0xf) {   // some channels only: a draw outside the pass (the sRGB view encodes the linear colour)
        vka_rp_end();
        color_masked(im, f.vk, f.kind, lv, l0, nl, rc, c->mask & 0xf, &pc.out.color);
        vka_img_written(im, VKA_SUP_PART); g_stat_ops++; vka_barrier(g_cb);
        return;
    }
    vka_img_written(im, sup_clear(im, lv, l0, nl, !part)); g_stat_ops++;
    int inpass = clear_in_pass(&pc); if (!inpass) vka_clear_outside(&pc);
    if (g_rcl > 0 && im->d.target == NVN_TEXTURE_TARGET_3D) { g_rcl--; const float *rgba = clear_floats(c, op, converted); VLOG("rc 3d clear: frame %llu serial %llu %ux%ux%u fmt %#x level %u slices %u+%u of %u, %s, %s, rgba %g %g %g %g", (unsigned long long)g_frame, (unsigned long long)im->serial,
        im->w, im->h, vka_img_slices(im, 0), t->d.format, lv, l0, nl, vka_img_slices(im, lv), part ? "scissored" : "whole", inpass ? "in the pass" : "outside", rgba[0], rgba[1], rgba[2], rgba[3]); }   // DM_VK_RC_LOG
}
// A stencil clear with a write mask (agl clears single stencil bits it uses as masks): Vulkan's clears write every bit, so it is a draw. A full-viewport triangle (the present's
// rotation vertex shader, no fragment shader) with the stencil test always passing, REPLACE with the reference = the clear value, and the clear's write mask as the dynamic
// write mask; depth untouched. One pipeline per depth-stencil format and sample count
static struct { VkFormat f; uint32_t samples; VkPipeline p; } g_smc[8];
static int g_nsmc;
static VkPipelineLayout g_smc_lay;
static VkShaderModule g_smc_vs;
static VkPipeline smc_pipeline(const vka_img *im) {
    for (int i = 0; i < g_nsmc; i++) if (g_smc[i].f == im->f.vk && g_smc[i].samples == im->samples) return g_smc[i].p;
    if (g_nsmc == 8) return VK_NULL_HANDLE;
    VkResult r = 0;
    if (!g_smc_lay) {
        VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
        VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
        if ((r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_smc_lay)) || (r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_smc_vs))) { VRED("masked stencil clear: layout / shader %d", r); return VK_NULL_HANDLE; }
    }
    VkPipelineShaderStageCreateInfo st = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_smc_vs, .pName = "main"};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)im->samples};
    VkStencilOpState so = {VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS, 0xff, 0, 0};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .stencilTestEnable = VK_TRUE, .front = so, .back = so};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn[4] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 4, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .depthAttachmentFormat = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? im->f.vk : VK_FORMAT_UNDEFINED, .stencilAttachmentFormat = im->f.vk};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 1, .pStages = &st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_smc_lay};
    VkPipeline p = VK_NULL_HANDLE;
    if ((r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p))) { VRED_ONCE("masked stencil clear pipeline (format %d): %d", im->f.vk, r); return VK_NULL_HANDLE; }
    g_smc[g_nsmc++] = (typeof(g_smc[0])){im->f.vk, im->samples, p};
    return p;
}
static void stencil_masked(vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rc, uint32_t mask, uint32_t value) {
    VkPipeline p = smc_pipeline(im);
    if (!p || !(im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) { VRED_ONCE("stencil clear with write mask %#x: no pipeline, stencil left", mask); return; }
    uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
    // A later view can fail after the first layer bound a static pipeline.
    vka_dyn_invalidate();
    for (uint32_t l = l0; l < l0 + nl; l++) {   // a layer at a time: the vertex shader writes no layer
        VkImageView view = vka_view(im, im->f.vk, VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l, 1, NULL);
        if (!view) return;
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                              .pDepthAttachment = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &a : NULL, .pStencilAttachment = &a};
        vk.vkCmdBeginRendering(g_cb, &ri);
        float pc[6] = {0};
        VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushConstants(g_cb, g_smc_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
        vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &rc);
        vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_FRONT_AND_BACK, mask); vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_FRONT_AND_BACK, value);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
    }
}
void clear_ds(const p_clear_ds *c) {
    vka_rp_prep_clear(&S.rt, S.has_rt);
    if (S.rc_skip || !S.has_rt || !S.rt.depth) return;
    vka_img *im = vka_tex_get(S.rt.depth, g_cb);
    if (!im || im->f.kind < 3) return;
    vka_tex_own(im, g_cb);
    VkImageAspectFlags asp = 0; unsigned sm = (unsigned)c->stencil_mask & 0xff;
    if (c->depth_mask && (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) asp |= VK_IMAGE_ASPECT_DEPTH_BIT;
    int masked = sm && sm != 0xff && (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT);   // drawn (stencil_masked)
    if (sm == 0xff && (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) asp |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!asp && !masked) return;
    uint32_t lv, l0, nl; rt_range(im, &S.rt.dview, S.rt.has_dview, &lv, &l0, &nl);
    if (lv >= im->levels || !nl) return;
    VkRect2D rc; int part = scissored(im, lv, &rc);
    if (!rc.extent.width) return;
    VkClearValue val = {.depthStencil = {c->depth, (uint32_t)c->stencil & 0xff}};
    vka_pclear pc = {-1, im, im->f.vk, asp, lv, l0, nl, rc, !part, val, val};
    if (!masked && asp && clear_in_pass(&pc)) { vka_img_written(im, sup_clear(im, lv, l0, nl, !part && asp == im->aspect)); g_stat_ops++; return; }
    vka_rp_end();
    if (masked) { stencil_masked(im, lv, l0, nl, rc, sm, (uint32_t)c->stencil & 0xff); vka_img_written(im, VKA_SUP_PART); g_stat_ops++; vka_barrier(g_cb); if (!asp) return; }
    vka_clear_outside(&pc);
    vka_img_written(im, sup_clear(im, lv, l0, nl, !part && asp == im->aspect)); g_stat_ops++;
}
void clear_tex(const p_clear_tex *c) {
    if (S.rc_skip || !c->tex) return;
    vka_img *im = vka_tex_get(c->tex, g_cb); vka_fmt f;
    if (!im || !vka_fmt_of(c->has_view && c->view.set_format ? c->view.format : c->tex->d.format, &f)) return;
    if (c->is_uint == 2 && f.kind != 2) { VRED_ONCE("ClearTexturei requires a signed integer view"); return; }
    if (f.kind >= 3) { VRED_ONCE("ClearTexture of a depth / stencil texture (format %#x)", c->tex->d.format); return; }
    if (!(c->mask & 0xf)) return;
    vka_tex_own(im, g_cb);
    uint32_t lv = c->has_view && c->view.set_levels ? c->view.base_level : 0, l0 = (c->has_view && c->view.set_layers ? c->view.min_layer : 0) + (uint32_t)c->r.zoffset, nl = c->r.depth > 0 ? (uint32_t)c->r.depth : 1;
    if (!vka_img_lv(im, &lv)) return;
    uint32_t all = vka_img_slices(im, lv); int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    if (l0 >= all) return; if (l0 + nl > all) nl = all - l0;
    uint32_t w, h; level_size(im, lv, &w, &h);
    VkClearValue val;
    if (c->is_uint) {
        memcpy(&val.color, c->c.u, sizeof c->c.u);
        clear_integer_view(im, &f, &val.color);
    } else val.color = color_value(&f, c->c.f);
    if ((c->mask & 0xf) != 0xf) {   // some channels only: a draw over the rectangle, clipped to the level (the attachment is the UNORM format of an sRGB texture: the value is the encoded one)
        int64_t x0 = c->r.xoffset > 0 ? c->r.xoffset : 0, y0 = c->r.yoffset > 0 ? c->r.yoffset : 0, x1 = (int64_t)c->r.xoffset + c->r.width, y1 = (int64_t)c->r.yoffset + c->r.height;
        if (x1 > w) x1 = w; if (y1 > h) y1 = h;
        if (x1 <= x0 || y1 <= y0) return;
        vka_rp_end();
        color_masked(im, f.vk, f.kind, lv, l0, nl, (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}}, c->mask & 0xf, &val.color);
        vka_img_written(im, VKA_SUP_PART); g_stat_ops++; vka_barrier(g_cb);
        return;
    }
    if (c->r.xoffset == 0 && c->r.yoffset == 0 && (uint32_t)c->r.width >= w && (uint32_t)c->r.height >= h && f.vk == im->f.vk && (!is3d || (!l0 && nl == all))) {
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, is3d ? 0 : l0, is3d ? 1 : nl}; vk.vkCmdClearColorImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.color, 1, &rg);
        im->block_wrote = 1; if (im->block_writer) vka_block_store(g_cb, im, lv, l0, nl, (VkRect2D){{0, 0}, {w, h}});
    } else clear_rect(im, f.vk, VK_IMAGE_ASPECT_COLOR_BIT, lv, l0, nl, (VkRect2D){{c->r.xoffset, c->r.yoffset}, {(uint32_t)c->r.width, (uint32_t)c->r.height}}, &val);
    if (g_rcl > 0 && is3d) { g_rcl--; VLOG("rc 3d cleartexture: frame %llu serial %llu %ux%ux%u fmt %#x level %u slices %u+%u of %u, rect %d,%d %dx%d, %s, value %08x %08x %08x %08x", (unsigned long long)g_frame, (unsigned long long)im->serial,
        im->w, im->h, vka_img_slices(im, 0), c->tex->d.format, lv, l0, nl, all, c->r.xoffset, c->r.yoffset, c->r.width, c->r.height, f.vk == im->f.vk ? "own format" : "view format", val.color.uint32[0], val.color.uint32[1], val.color.uint32[2], val.color.uint32[3]); }   // DM_VK_RC_LOG
    vka_img_written(im, sup_clear(im, lv, l0, nl, !c->r.xoffset && !c->r.yoffset && (uint32_t)c->r.width >= w && (uint32_t)c->r.height >= h)); g_stat_ops++;
    vka_barrier(g_cb);
}

// ---------- Copies ----------
// Depth and stencil aspects: X8_D24 copies as words with D24 in the low bits, NVN's DEPTH24 layout. A DEPTH24_STENCIL8 texture → buffer copy is both aspects (ds_merge)
static VkImageAspectFlags copy_aspect(const vka_img *im, const char *what, int to_tex) {
    if (im->f.kind == 0 || im->f.kind == 1 || im->f.kind == 2) return VK_IMAGE_ASPECT_COLOR_BIT;
    if (im->f.vk == VK_FORMAT_D16_UNORM || im->f.vk == VK_FORMAT_D32_SFLOAT || im->f.vk == VK_FORMAT_X8_D24_UNORM_PACK32) return VK_IMAGE_ASPECT_DEPTH_BIT;
    if (im->f.vk == VK_FORMAT_S8_UINT) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!to_tex && im->f.vk == VK_FORMAT_D24_UNORM_S8_UINT && V.push_desc) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (V.push_desc) return VK_IMAGE_ASPECT_DEPTH_BIT;   // (ds_move does the copy)
    VRED_ONCE("%s of a packed depth-stencil texture (format %#x) needs push descriptors: left out", what, im->d.format);
    return 0;
}
// Depth formats whose NVN buffer layout is not one Vulkan copies: DEPTH24_STENCIL8 (D24 in bits 0..23 of a word, the stencil above), DEPTH32F_STENCIL8 (a float word, then a word
// with the stencil in its low byte) and DEPTH24 kept in a D32 image. The mode of vka_dspack.comp, 0 for every other format
enum { DSP_UNPACK = 1, DSP_D32S8 = 2, DSP_FLOAT24 = 4, DSP_STENCIL = 8 };
static int ds_layout(const vka_img *im) {
    int fl = im->f.vk == VK_FORMAT_D32_SFLOAT || im->f.vk == VK_FORMAT_D32_SFLOAT_S8_UINT ? DSP_FLOAT24 : 0;
    switch (im->d.format) { case NVN_FORMAT_DEPTH24: return fl; case NVN_FORMAT_DEPTH24_STENCIL8: return DSP_STENCIL | fl; case NVN_FORMAT_DEPTH32F_STENCIL8: return DSP_STENCIL | DSP_D32S8; default: return 0; }
}
static VkPipeline g_dsp;
static VkPipelineLayout g_dsp_lay;
static VkDescriptorSetLayout g_dsp_dsl;
static int dsp_ready(void) {
    static int st; if (st) return st > 0;
    st = -1;
    VkDescriptorSetLayoutBinding b[3]; for (uint32_t i = 0; i < 3; i++) b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 6 * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof dspack_spv, .pCode = dspack_spv};
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dsp_dsl);
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_dsp_lay);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    if (!r) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = g_dsp_lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_dsp);
        vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    if (r) { VRED("depth-stencil copy: compute pipeline %d", r); return 0; }
    st = 1; return 1;
}
// One rectangle of n layers between such an image and NVN's layout in b at o (o, row and img multiples of 4). reverse: the image's layers from the last to the first
static int ds_move(vka_img *im, unsigned lv, uint32_t layer, uint32_t n, int reverse, VkOffset3D at, uint32_t w, uint32_t h, VkBuffer b, VkDeviceSize o, size_t row, size_t img, int to_tex) {
    int mode = ds_layout(im) | (to_tex ? DSP_UNPACK : 0); uint32_t sw = (w + 3) / 4;
    VkDeviceSize al = V.sb_align > 4 ? V.sb_align : 4, zl = (VkDeviceSize)w * h * 4, sl = (VkDeviceSize)sw * h * 4;
    vka_span z, st = {0};
    if (!dsp_ready() || !vka_scratch(zl * n, al, &z) || ((mode & DSP_STENCIL) && !vka_scratch(sl * n, al, &st))) { VRED_ONCE("depth-stencil copy: no pipeline or scratch memory: left out"); return 0; }
    VkImageAspectFlags asp[2] = {VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_ASPECT_STENCIL_BIT};
    for (int pass = 0; pass < 2; pass++) {
        if (pass == to_tex) {   // the aspects' own copies: first out of an image, last into one
            for (int a = 0; a < (mode & DSP_STENCIL ? 2 : 1); a++) for (uint32_t i = 0; i < n;) {
                VkBufferImageCopy rg[64]; uint32_t k = 0;
                for (; k < 64 && i < n; k++, i++) rg[k] = (VkBufferImageCopy){(a ? st.off + sl * i : z.off + zl * i), a ? sw * 4 : w, h, {asp[a], lv, layer + (reverse ? n - 1 - i : i), 1}, at, {w, h, 1}};
                if (to_tex) vk.vkCmdCopyBufferToImage(g_cb, a ? st.buf : z.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, k, rg); else vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, a ? st.buf : z.buf, k, rg);
            }
        } else {
            VkDeviceSize ob = o / al * al, span = (VkDeviceSize)img * (n - 1) + (VkDeviceSize)row * (h - 1) + (VkDeviceSize)w * (mode & DSP_D32S8 ? 8 : 4);
            VkDescriptorBufferInfo di[3] = {{b, ob, o - ob + span}, {z.buf, z.off, zl * n}, st.buf ? (VkDescriptorBufferInfo){st.buf, st.off, sl * n} : (VkDescriptorBufferInfo){z.buf, z.off, zl * n}};
            VkWriteDescriptorSet wr[3]; for (uint32_t i = 0; i < 3; i++) wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &di[i]};
            uint32_t pc[6] = {w, h, (uint32_t)(row / 4), (uint32_t)(img / 4), (uint32_t)((o - ob) / 4), (uint32_t)mode};
            vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsp);
            vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsp_lay, 0, 3, wr);
            vk.vkCmdPushConstants(g_cb, g_dsp_lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vk.vkCmdDispatch(g_cb, (sw + 7) / 8, (h + 7) / 8, n);
            vka_dyn_invalidate();
        }
        if (!pass) vka_barrier(g_cb);
    }
    return 1;
}
// The stencil half of a DEPTH24_STENCIL8 texture → buffer copy. NVN's buffer holds a word a texel, D24 in bits 0..23 and the stencil in 24..31 (Maxwell's S8Z24), but Vulkan
// copies the aspects apart: the depth aspect as such words with undefined high bytes (copied into place by the caller), the stencil as bytes. These go to scratch memory, each
// layer at a multiple of 4 (a stencil copy's offset rule), and s8merge (vka_clearmask_spv.h) puts each byte into its word's high byte
static VkPipeline g_s8m;
static VkPipelineLayout g_s8m_lay;
static VkDescriptorSetLayout g_s8m_dsl;
static int s8m_ready(void) {
    static int st; if (st) return st > 0;
    st = -1;
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 6 * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_s8m_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_s8merge_comp, .pCode = vka_s8merge_comp};
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_s8m_dsl);
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_s8m_lay);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    if (!r) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = g_s8m_lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_s8m);
        vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    if (r) { VRED("depth-stencil copy's stencil merge: %d", r); return 0; }
    st = 1; return 1;
}
// rg: the depth regions the caller copied into b at o (n layers); row, img: their strides in bytes (multiples of 4, o too)
static void ds_merge(vka_img *im, const VkBufferImageCopy *rg, int n, VkBuffer b, VkDeviceSize o, size_t row, size_t img) {
    uint32_t w = rg[0].imageExtent.width, h = rg[0].imageExtent.height;
    VkDeviceSize sl = ((VkDeviceSize)w * h + 3) & ~(VkDeviceSize)3, al = V.sb_align > 4 ? V.sb_align : 4;
    vka_span st;
    if (!s8m_ready() || !vka_scratch(sl * (VkDeviceSize)n, al, &st)) { VRED_ONCE("DEPTH24_STENCIL8 texture → buffer copy: no stencil merge, the stencil bytes are left"); return; }
    VkBufferImageCopy sr[64];
    for (int i = 0; i < n; i++) { sr[i] = rg[i]; sr[i].bufferOffset = st.off + (VkDeviceSize)i * sl; sr[i].bufferRowLength = w; sr[i].bufferImageHeight = h; sr[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; }
    vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, st.buf, (uint32_t)n, sr);
    vka_barrier(g_cb);   // the depth words and the stencil bytes in place before the merge reads them
    VkDeviceSize ob = o / al * al, span = (VkDeviceSize)img * (n - 1) + (VkDeviceSize)row * (h - 1) + (VkDeviceSize)w * 4;
    VkDescriptorBufferInfo di[2] = {{b, ob, o - ob + span}, {st.buf, st.off, sl * (VkDeviceSize)n}};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &di[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &di[1]}};
    uint32_t pc[6] = {w, h, (uint32_t)(row / 4), (uint32_t)(img / 4), (uint32_t)((o - ob) / 4), (uint32_t)sl};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_s8m);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_s8m_lay, 0, 2, wr);
    vk.vkCmdPushConstants(g_cb, g_s8m_lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vk.vkCmdDispatch(g_cb, (w + 7) / 8, (h + 7) / 8, (uint32_t)n);
    vka_dyn_invalidate();   // the draws' last push is no longer bound (vka_draw.c push_same)
}
// Sparse copy runs are GPU-only. Resolve the entire span before issuing any transfer.
// Keep the common contiguous case on the stack. Split copies use the existing packed scratch image.
typedef struct { VkBuffer buf; VkDeviceSize off; uint64_t physical, start, end; } bt_run;
static int bt_runs(uint64_t a, uint64_t span, bt_run *first, bt_run **split) {
    if (!nvn_sparse_copies() || !span || span > UINT64_MAX - a) return 0;
    bt_run *list = NULL;
    size_t count = 0, cap = 0;
    for (uint64_t at = 0; at < span;) {
        bt_run r = {.start = at};
        uint64_t n = vka_buffer_run(a + at, span - at, &r.buf, &r.off, &r.physical);
        if (!n || r.physical == a + at) { free(list); return 0; }
        r.end = at + n;
        if (!at) {
            *first = r;
            if (n == span) return 1;
        }
        if (count == cap) {
            cap = cap ? cap * 2 : 4;
            bt_run *next = realloc(list, cap * sizeof *list);
            if (!next) { free(list); return 0; }
            list = next;
        }
        list[count++] = r;
        at += n;
    }
    *split = list;
    return 1;
}
// Walk the two layouts in order. Skip pitch padding, including gaps across page boundaries.
// One copy per backing run for tight images, even when a run ends inside a row.
static void bt_move(const bt_run *r, const vka_span *s, int to_tex, size_t wb, size_t rows,
                    size_t row, size_t img, size_t packed, int nz) {
    if (row == wb) {
        wb *= rows; rows = 1;
        if (img == wb && packed == wb) { wb *= nz; nz = 1; }
    }
    for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) {
        uint64_t a = z * img + y * row, out = s->off + z * packed + y * wb;
        for (size_t left = wb; left;) {
            while (r->end <= a) r++;
            size_t n = left < r->end - a ? left : r->end - a;
            VkDeviceSize off = r->off + (a - r->start);
            VkBufferCopy c = to_tex ? (VkBufferCopy){off, out, n} : (VkBufferCopy){out, off, n};
            vk.vkCmdCopyBuffer(g_cb, to_tex ? r->buf : s->buf, to_tex ? s->buf : r->buf, 1, &c);
            a += n; out += n; left -= n;
        }
    }
}
// Buffer ↔ texture: c->src is the buffer's guest address. Rows are SetCopyRowStride bytes apart (tightly packed without it), layers / slices SetCopyImageStride
// A copy's Z is relative to its view. Check the whole interval before issuing the first batch.
static int copy_slices_fit(const vka_img *im, unsigned lv, const view_t *view, int z, int n) {
    // A 3D texture addresses slices through Z within its mip, with a single array layer.
    if (im->d.target == NVN_TEXTURE_TARGET_3D) view = NULL;
    uint32_t all = vka_img_slices(im, lv), base = view && view->set_layers ? view->min_layer : 0;
    if (base >= all || z < 0 || n <= 0) return 0;
    uint32_t available = all - base;
    if (view && view->set_layers && view->nlayers && view->nlayers < available) available = view->nlayers;
    return (uint32_t)z < available && (uint32_t)n <= available - (uint32_t)z;
}
void copy_bt(const p_copy_b2t *c, int to_tex) {
    if (!c->tex) return;
    vka_img *im = vka_tex_get(c->tex, g_cb);
    if (!im) return;
    if (im->half) { VRED_ONCE("copy of a half-size shadow map (serial %llu): left out", (unsigned long long)im->serial); return; }
    if (to_tex) vka_tex_own(im, g_cb);
    VkImageAspectFlags asp = copy_aspect(im, to_tex ? "buffer → texture copy" : "texture → buffer copy", to_tex); if (!asp) return;
    int dsm = asp == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);   // DEPTH24_STENCIL8 → buffer: the depth aspect here, then its stencil merged (ds_merge)
    if (dsm) asp = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (im->samples > 1) { VRED_ONCE("buffer copy of a multisampled texture"); return; }
    const vka_fmt *f = &im->f;
    unsigned lv = c->has_view && c->view.set_levels ? c->view.base_level : 0, l0 = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    vka_tex_soft_copy(im, to_tex ? (int)lv : -1, g_cb);   // (restore a soft source or an omitted destination level)
    if (!vka_img_lv(im, &lv) || c->r.width <= 0 || c->r.height <= 0) return;
    size_t wb = ((size_t)c->r.width + f->bw - 1) / f->bw * f->bpb;
    size_t rows = ((size_t)c->r.height + f->bh - 1) / f->bh, row, img;
    int is3d = im->depth > 1 || c->tex->d.target == NVN_TEXTURE_TARGET_3D, nz = c->r.depth > 0 ? c->r.depth : 1;
    if (g_copy_slices && (c->r.depth < 0 || !copy_slices_fit(im, lv, c->has_view ? &c->view : NULL, c->r.zoffset, nz))) {
        VRED_ONCE("buffer copy slices out of range"); return;
    }
    size_t span = nvn_copy_bytes(wb, rows, nz, S.copy_stride, S.copy_img_stride, &row, &img);
    if (!span || span > UINT64_MAX - c->src || row / f->bpb > UINT32_MAX / f->bw || img / row > UINT32_MAX / f->bh) {
        VRED_ONCE("invalid buffer copy strides or range"); return;
    }
    if (row % f->bpb) { VRED_ONCE("buffer copy row stride %zu is not a whole number of %u-byte blocks", row, f->bpb); return; }
    VkBuffer b; VkDeviceSize o;
    vka_span s = {0}; VkDeviceSize al = asp == VK_IMAGE_ASPECT_COLOR_BIT ? (f->bpb % 4 == 0 ? f->bpb : f->bpb % 2 == 0 ? 2 * f->bpb : 4 * f->bpb) : 4;   // a whole block and a multiple of 4
    // One forward range is representable by layerCount (array) or extent.depth (volume).
    // Reverse and stencil merge need one region per slice, with every depth/stencil offset aligned to four bytes.
    int reverse = g_copy_slices && (c->flags & NVN_COPY_FLAGS_MIRROR_Z_BIT) && nz > 1;
    int whole = g_copy_slices ? !reverse && !dsm : is3d;
    int regions = whole ? 1 : nz;
    if (!g_copy_slices && regions > 64) regions = 64;
    int align_slices = g_copy_slices && regions > 1 && asp != VK_IMAGE_ASPECT_COLOR_BIT;
    size_t packed = wb * rows;
    if (align_slices) packed = (packed + 3) & ~(size_t)3;
    if (packed > SIZE_MAX / (size_t)nz) { VRED_ONCE("buffer copy staging size overflow"); return; }
    bt_run first_run, *split = NULL;
    uint64_t physical = c->src;
    const p_copy_kept *k = to_tex ? copy_kept(c) : NULL; p_copy_kept early;
    if (to_tex && !k) { early = (p_copy_kept){.row = S.copy_stride, .img = S.copy_img_stride}; if ((early.data = vka_staging_kept(c, early.row, early.img, &early.n))) k = &early; }
    if (to_tex && vka_picture_trace(c->r.width)) VLOG("[codec-trace] B2T frame=%llu tex=%llu mem=%p src=%#llx %dx%d pitch=%zu kept=%d ns=%llu",
        (unsigned long long)vka_frame(), (unsigned long long)c->tex->serial, (const void *)im->mem, (unsigned long long)c->src,
        c->r.width, c->r.height, row, k != NULL, (unsigned long long)now_ns());
    if (k) {   // the recording kept the source bytes (hle_nvn.c copy_keep), as the game reuses its staging block at once: upload them, tightly packed, from scratch memory
        size_t kr = 0, ki = 0, need = nvn_copy_bytes(wb, rows, nz, k->row, k->img, &kr, &ki);
        if (!need || need > k->n) {
            VRED_ONCE("kept buffer → texture copy: %llu bytes (row %zu, image %zu) do not cover a %dx%dx%d region of %zu-byte rows", (unsigned long long)k->n, kr, ki, c->r.width, c->r.height, nz, wb);
            return;
        }
        if (!vka_scratch(packed * (size_t)nz, al * 16, &s)) return;
        for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) memcpy(s.ptr + z * packed + y * wb, k->data + z * ki + y * kr, wb);
        b = s.buf; o = s.off; row = wb; img = packed;
    } else if (!vka_addr(c->src, span, &b, &o, NULL)) {
        if (!bt_runs(c->src, span, &first_run, &split)) {
            static _Atomic int nr;
            if (atomic_fetch_add(&nr, 1) < 8) VRED("%s at %#llx (%llu bytes) is not in placed guest RAM",
                to_tex ? "buffer → texture copy source" : "texture → buffer copy destination", (unsigned long long)c->src, (unsigned long long)span);
            return;
        }
        b = first_run.buf; o = first_run.off; physical = first_run.physical;
    }
    int bounce = !k && (split || o % al != 0 || (img % row) != 0 || (align_slices && img % 4));   // Vulkan wants block-aligned offsets and layers a whole number of rows apart
    if (bounce) {
        if (!vka_scratch(packed * (size_t)nz, al * 16, &s)) { free(split); return; }
        if (to_tex && split) bt_move(split, &s, 1, wb, rows, row, img, packed, nz);
        else if (to_tex) for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) { VkBufferCopy bc = {o + z * img + y * row, s.off + z * packed + y * wb, wb}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &bc); }
        if (to_tex) vka_barrier(g_cb);
        row = wb; img = packed;
    }
    // Keep buffer offsets ascending, including the depth words that ds_merge pairs with stencil.
    // Reverse only the image coordinate inside the requested range.
    uint32_t start = (is3d ? 0 : l0) + (uint32_t)c->r.zoffset;
    VkBuffer buf = bounce ? s.buf : b;
    VkDeviceSize offset = bounce ? s.off : o;
    if (!to_tex) {
        if (split) {
            for (const bt_run *r = split; ; r++) {
                vka_tex_gw_opaque(r->physical, r->end - r->start);
                if (r->end == span) break;
            }
        } else vka_tex_gw_opaque(physical, span);
        vka_img_read(im);
    }
    int packed_ds = !dsm && ds_layout(im);
    if (packed_ds && !ds_move(im, lv, start, (uint32_t)nz, reverse, (VkOffset3D){c->r.xoffset, c->r.yoffset, 0}, (uint32_t)c->r.width, (uint32_t)c->r.height, buf, offset, row, img, to_tex)) { free(split); return; }
    for (int first = packed_ds ? regions : 0; first < regions;) {
        VkBufferImageCopy rg[64];
        int n = regions - first < 64 ? regions - first : 64;
        for (int i = 0; i < n; i++) {
            int z = first + i;
            uint32_t slice = start + (uint32_t)(reverse ? nz - 1 - z : z);
            rg[i] = (VkBufferImageCopy){offset + z * img, (uint32_t)(row / f->bpb * f->bw), (uint32_t)((align_slices ? rows : img / row) * f->bh),
                {asp, lv, is3d ? 0 : slice, !is3d && whole ? (uint32_t)nz : 1}, {c->r.xoffset, c->r.yoffset, is3d ? (int32_t)slice : 0},
                {(uint32_t)c->r.width, (uint32_t)c->r.height, is3d && whole ? (uint32_t)nz : 1}};
        }
        if (to_tex) vk.vkCmdCopyBufferToImage(g_cb, buf, im->img, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)n, rg);
        else {
            vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, buf, (uint32_t)n, rg);
            if (dsm) ds_merge(im, rg, n, buf, rg[0].bufferOffset, row, img);
        }
        first += n;
    }
    if (to_tex) {
        vka_img_written(im, VKA_SUP_COPY);
        im->block_wrote = 1; if (im->block_writer) vka_block_store(g_cb, im, lv, is3d ? 0 : start, is3d ? 1 : (uint32_t)(whole ? nz : regions),
                                              (VkRect2D){{c->r.xoffset, c->r.yoffset}, {c->r.width, c->r.height}});
    } else {
        if (bounce) {
            vka_barrier(g_cb);
            size_t srow = S.copy_stride ? (size_t)S.copy_stride : wb, simg = S.copy_img_stride ? (size_t)S.copy_img_stride : srow * rows;
            if (split) bt_move(split, &s, 0, wb, rows, srow, simg, packed, nz);
            else for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) { VkBufferCopy bc = {s.off + z * packed + y * wb, o + z * simg + y * srow, wb}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &bc); }
        }
    }
    if (split) free(split);
    g_stat_ops++;
    vka_barrier(g_cb);
}
// A scaled or mirrored depth copy into a format the driver has no blit destination for (vka_t2tpath.h T2T_DEPTH_DRAW): per layer, a full-viewport triangle over the destination
// rectangle (the present's rot.vert, its texture coordinates an affine map onto the source rectangle, so a mirror is a negative scale) whose fragment shader samples the source
// level (nearest, as the blit) and writes gl_FragDepth, the depth test ALWAYS. One pipeline per depth format. Mario Tennis Fever fills its 7168x7168 static shadow map's level 1
// with a scaled copy of level 0 (into a 3584x3584 texture over level 1); blitted on a driver without BLIT_DST for D32, that level stayed unwritten and shadows beyond about 50 units were lost
static struct { VkFormat f; VkPipeline p; } g_dcp[8];
static int g_ndcp;
static VkPipelineLayout g_dcp_lay;
static VkDescriptorSetLayout g_dcp_dsl;
static VkShaderModule g_dcp_vs, g_dcp_fs;
static VkSampler g_dcp_smp;
static int sample_layout(void) {
    static int failed;
    if (failed || !V.push_desc) return 0;
    VkResult r = 0;
    if (!g_dcp_lay) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
        VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
        if (!(r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dcp_dsl))) {
            VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dcp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
            r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_dcp_lay);
        }
        if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_dcp_vs);
        if (r) { VRED("sampled copy: layout / vertex shader %d", r); failed = 1; return 0; }
    }
    return 1;
}
// blend: a colour target's state. NULL selects the depth-only copy.
static VkPipeline sample_pipeline(VkFormat f, VkShaderModule fs, const VkPipelineColorBlendAttachmentState *blend) {
    VkResult r;
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_dcp_vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_ALWAYS};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    if (blend) { cb.attachmentCount = 1; cb.pAttachments = blend; }
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = blend ? 3 : 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .depthAttachmentFormat = f};
    if (blend) { rci.depthAttachmentFormat = VK_FORMAT_UNDEFINED; rci.colorAttachmentCount = 1; rci.pColorAttachmentFormats = &f; }
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = blend ? NULL : &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_dcp_lay};
    VkPipeline p = VK_NULL_HANDLE;
    if ((r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p))) { VRED_ONCE("sampled copy pipeline (format %d): %d", f, r); return VK_NULL_HANDLE; }
    return p;
}
static VkPipeline dcp_pipeline(VkFormat f) {
    for (int i = 0; i < g_ndcp; i++) if (g_dcp[i].f == f) return g_dcp[i].p;
    if (g_ndcp == 8 || !sample_layout()) return VK_NULL_HANDLE;
    if (!g_dcp_smp) {
        VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_depthcopy_frag, .pCode = vka_depthcopy_frag};
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VkResult r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &g_dcp_fs);
        if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_dcp_smp);
        if (r) { VRED("scaled depth copy: shader / sampler %d", r); g_ndcp = 8; return VK_NULL_HANDLE; }
    }
    VkPipeline p = sample_pipeline(f, g_dcp_fs, NULL);
    if (p) g_dcp[g_ndcp++] = (typeof(g_dcp[0])){f, p};
    return p;
}
// Independent cache so colour masks never consume a depth-copy entry.
static VkPipeline rect_pipeline(VkFormat f, const VkPipelineColorBlendAttachmentState *blend) {
    static struct { VkFormat f; VkPipelineColorBlendAttachmentState blend; VkPipeline p; } cache[128];
    static unsigned n;
    static VkShaderModule fs;
    for (unsigned i = 0; i < n; i++) if (cache[i].f == f && !memcmp(&cache[i].blend, blend, sizeof *blend)) return cache[i].p;
    if (n == sizeof cache / sizeof *cache || !sample_layout()) return VK_NULL_HANDLE;
    if (!fs) {
        VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_frag, .pCode = vka_rot_frag};
        if (vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs)) return VK_NULL_HANDLE;
    }
    VkPipeline p = sample_pipeline(f, fs, blend);
    if (p) cache[n++] = (typeof(cache[0])){f, *blend, p};
    return p;
}
// Pixel centres in the destination and scissor. Clip coverage only, keeping
// the original affine map even when the first corner lies outside the target.
static int rect_axis(float a, float b, int32_t *start, uint32_t *length) {
    double lo = fmax(*start, ceil(fmin(a, b) - 0.5));
    double hi = fmin((double)*start + *length, ceil(fmax(a, b) - 0.5));
    if (hi <= lo) return 0;
    *start = (int32_t)lo; *length = (uint32_t)(hi - lo);
    return 1;
}
void draw_tex(const p_draw_tex *c) {
    float dw = c->d.x1 - c->d.x0, dh = c->d.y1 - c->d.y0;
    if (!S.has_rt || !dw || !dh || !isfinite(dw) || !isfinite(dh)) return;
    float dx = (c->s.x1 - c->s.x0) / dw, dy = (c->s.y1 - c->s.y0) / dh;
    if (!isfinite(dx) || !isfinite(dy)) return;
    VkDescriptorImageInfo ii = {.imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    VkExtent2D size;
    vka_img *src = NULL;
    for (int k = 0; k < S.rt.n && k < 8; k++) {
        const tex_t *t = S.rt.color[k];
        unsigned mask = S.d.chmask.mask >> (4 * k) & 15;
        if (!t || !mask) continue;
        VkPipelineColorBlendAttachmentState blend = {.colorWriteMask = mask};   // (32-bit members only: compared as bytes)
        if (S.d.color.blend_en & (1u << k)) vka_blend_att(&S.d.blend[k], &blend);
        const view_t *v = &S.rt.cview[k]; int hv = S.rt.has_cview[k];
        vka_fmt f; vka_img *im = vka_tex_get(t, g_cb);
        if (!im || !vka_fmt_of(hv && v->set_format ? v->format : t->d.format, &f) || f.kind || f.bw != 1 || f.bh != 1 ||
            !(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || im->samples > 1 || im->depth > 1 || im->block_writer || im->half) {
            VRED_ONCE("DrawTexture: unsupported target %d (format %#x)", k, t->d.format); continue;
        }
        uint32_t lv, layer, nl, w, h;
        rt_range(im, v, hv, &lv, &layer, &nl);
        if (lv >= im->levels || nl != 1) { VRED_ONCE("DrawTexture: expected one target layer"); continue; }
        VkRect2D rc; scissored(im, lv, &rc);
        if (!rect_axis(c->d.x0, c->d.x1, &rc.offset.x, &rc.extent.width) ||
            !rect_axis(c->d.y0, c->d.y1, &rc.offset.y, &rc.extent.height)) continue;
        if (!src && !vka_rect_source(c->h, g_cb, &src, &size, &ii)) {
            VRED_ONCE("DrawTexture: missing or unsupported 2D texture or sampler (handle %#llx)", (unsigned long long)c->h); return;
        }
        if (src != im) vka_tex_own(im, g_cb);
        if (im->m.z || src->img == im->img) { VRED_ONCE("DrawTexture: no independent destination image"); continue; }
        VkImageView dst = vka_rect_target(im, f.view, lv, layer);
        VkPipeline p = dst ? rect_pipeline(f.view, &blend) : VK_NULL_HANDLE;
        if (!dst || !p) { VRED_ONCE("DrawTexture: no view or pipeline for format %d mask %#x (push descriptors %d)", f.view, mask, V.push_desc); continue; }
        level_size(im, lv, &w, &h);
        float pc[6] = {w * dx / size.width, 0, 0, h * dy / size.height,
                       (c->s.x0 - c->d.x0 * dx) / size.width, (c->s.y0 - c->d.y0 * dy) / size.height};
        VkViewport vp = {0, 0, w, h, 0, 1};
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dst, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = rc, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
        vka_barrier(g_cb);
        vk.vkCmdBeginRendering(g_cb, &ri);
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dcp_lay, 0, 1, &wr);
        vk.vkCmdPushConstants(g_cb, g_dcp_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
        vk.vkCmdSetViewport(g_cb, 0, 1, &vp); vk.vkCmdSetScissor(g_cb, 0, 1, &rc); vk.vkCmdSetBlendConstants(g_cb, S.d.blend_color);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
        vka_dyn_invalidate();
        vka_img_written(im, VKA_SUP_PART); g_stat_draws++; g_stat_ops++;
        vka_barrier(g_cb);
    }
    vka_tex_drop(src);
}
// A copy of equal texels between a colour and a depth texture moves their bits (R32F and DEPTH32F, R32UI and DEPTH24_STENCIL8, ...), which vkCmdCopyImage does not do across aspects:
// both sides go through scratch memory in NVN's buffer layout
static int t2t_bits(vka_img *s, vka_img *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, int reverse, VkOffset3D so, VkOffset3D dd, uint32_t w, uint32_t h) {
    size_t row = ((size_t)w * s->f.bpb + 3) & ~(size_t)3; uint32_t n = ss.layerCount; vka_span b;
    if (row % s->f.bpb || !V.push_desc || !vka_scratch((VkDeviceSize)row * h * n, 16, &b)) return 0;
    for (int to = 0; to < 2; to++) {
        vka_img *im = to ? d : s; VkImageSubresourceLayers l = to ? ds : ss; VkOffset3D at = to ? dd : so; int rev = reverse && !to;
        if (to) vka_barrier(g_cb);
        if (ds_layout(im)) { if (!ds_move(im, l.mipLevel, l.baseArrayLayer, n, rev, at, w, h, b.buf, b.off, row, row * h, to)) return 0; continue; }
        l.aspectMask = im->f.kind < 3 ? VK_IMAGE_ASPECT_COLOR_BIT : im->f.kind == 4 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT; l.layerCount = 1;
        for (uint32_t i = 0; i < n; i++) {
            VkBufferImageCopy r = {b.off + (VkDeviceSize)row * h * i, (uint32_t)(row / im->f.bpb), h, l, at, {w, h, 1}}; r.imageSubresource.baseArrayLayer += rev ? n - 1 - i : i;
            if (to) vk.vkCmdCopyBufferToImage(g_cb, b.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r); else vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b.buf, 1, &r);
        }
    }
    return 1;
}
// A multisampled depth or stencil texture's resolve: sample 0 of each texel (the one mode every device has), by a pass that draws nothing
static int depth_resolve(vka_img *s, vka_img *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, VkRect2D rc) {
    if (s->f.vk != d->f.vk || !(s->usage & d->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) { VRED_ONCE("depth resolve between formats %#x and %#x: left out", s->d.format, d->d.format); return 0; }
    vka_barrier(g_cb);
    for (uint32_t i = 0; i < ds.layerCount; i++) {
        VkImageView sv = vka_view(s, s->f.vk, VK_IMAGE_VIEW_TYPE_2D, s->aspect, ss.mipLevel, 1, ss.baseArrayLayer + i, 1, NULL), dv = vka_view(d, d->f.vk, VK_IMAGE_VIEW_TYPE_2D, d->aspect, ds.mipLevel, 1, ds.baseArrayLayer + i, 1, NULL);
        if (!sv || !dv) return 0;
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = sv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, .resolveImageView = dv, .resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = rc, .layerCount = 1, .pDepthAttachment = s->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &a : NULL, .pStencilAttachment = s->aspect & VK_IMAGE_ASPECT_STENCIL_BIT ? &a : NULL};
        vk.vkCmdBeginRendering(g_cb, &ri); vk.vkCmdEndRendering(g_cb);
    }
    vka_dyn_invalidate();
    return 1;
}
// ss, ds: the copy's subresources (image levels); x0..y1: the source rectangle (swapped for a mirror); dr: the destination rectangle. 0 = not done
static int t2t_depth_draw(vka_img *s, vka_img *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, int reverse, int x0, int y0, int x1, int y1, VkRect2D dr) {
    if (!(s->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(d->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) || s->depth > 1 || d->depth > 1) {
        VRED_ONCE("scaled depth copy (serial %llu → %llu): the source cannot be sampled or the destination cannot be a depth attachment: not done", (unsigned long long)s->serial, (unsigned long long)d->serial); return 0; }
    if (s->img == d->img && ss.mipLevel == ds.mipLevel) { VRED_ONCE("scaled depth copy within one level of one image: not done"); return 0; }
    VkPipeline p = dcp_pipeline(d->f.vk);
    if (!p) { VRED_ONCE("scaled depth copy (format %d): no pipeline (push descriptors: %d): not done", d->f.vk, V.push_desc); return 0; }
    uint32_t sw, sh; level_size(s, ss.mipLevel, &sw, &sh);
    float pc[6] = {(float)(x1 - x0) / sw, 0, 0, (float)(y1 - y0) / sh, (float)x0 / sw, (float)y0 / sh};   // uv = m * p + t, p = 0..1 over the viewport
    VkViewport v = {(float)dr.offset.x, (float)dr.offset.y, (float)dr.extent.width, (float)dr.extent.height, 0, 1};
    vka_barrier(g_cb);
    // A later view can fail after the first layer bound a static pipeline.
    vka_dyn_invalidate();
    for (uint32_t i = 0; i < ds.layerCount; i++) {
        VkImageView sv = vka_view(s, s->f.view ? s->f.view : s->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, ss.mipLevel, 1, ss.baseArrayLayer + (reverse ? ss.layerCount - 1 - i : i), 1, NULL);
        VkImageView dv = vka_view(d, d->f.vk, VK_IMAGE_VIEW_TYPE_2D, d->aspect, ds.mipLevel, 1, ds.baseArrayLayer + i, 1, NULL);
        if (!sv || !dv) return 0;
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = dr, .layerCount = 1, .pDepthAttachment = &a};
        VkDescriptorImageInfo ii = {g_dcp_smp, sv, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
        vk.vkCmdBeginRendering(g_cb, &ri);
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dcp_lay, 0, 1, &wr);
        vk.vkCmdPushConstants(g_cb, g_dcp_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
        vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &dr);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
    }
    static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOGQ(tex, "scaled depth copy drawn (format %d has no BLIT_DST): serial %llu level %u → serial %llu level %u, %ux%u", d->f.vk,
                                                            (unsigned long long)s->serial, ss.mipLevel, (unsigned long long)d->serial, ds.mipLevel, dr.extent.width, dr.extent.height);
    return 1;
}
// A texture can share another format's image over the same bytes. A blit interprets those bytes,
// including sRGB encoding, using the VkImage's format. Stage that side in the texture's format.
static vka_fmt t2t_format(const vka_img *im, int format) {
    vka_fmt f;
    if (format != im->d.format && vka_fmt_of(format, &f) && f.kind < 3 &&
        f.bpb == im->f.bpb && f.bw == im->f.bw && f.bh == im->f.bh) return f;
    return im->f;
}
typedef struct { VkImage img; vka_imem mem; VkFormat format; uint32_t w, h; uint64_t fence; } t2t_slot;
static void t2t_free(void *arg) {
    t2t_slot *slot = arg;
    vk.vkDestroyImage(V.dev, slot->img, NULL);
    vka_imem_free(&slot->mem);
    free(slot);
}
static VkImage t2t_scratch(VkFormat format, uint32_t w, uint32_t h, int exact, VkImage exclude) {
    static t2t_slot *slots[8];
    uint64_t fence = vka_rp_fence();
    int replace = -1;
    for (int i = 0; i < 8; i++) {
        t2t_slot *slot = slots[i];
        if (!slot) { replace = i; break; }
        if (slot->img == exclude) continue;
        if (slot->format == format && (exact ? slot->w == w && slot->h == h : slot->w >= w && slot->h >= h)) {
            if (slot->fence < fence) slot->fence = fence;
            return slot->img;
        }
        if (replace < 0 || slot->fence < slots[replace]->fence) replace = i;
    }
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {w, h, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    t2t_slot *slot = calloc(1, sizeof *slot);
    if (!slot) return VK_NULL_HANDLE;
    if (vk.vkCreateImage(V.dev, &ci, NULL, &slot->img)) { free(slot); return VK_NULL_HANDLE; }
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, slot->img, &mr);
    uint32_t type = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type == UINT32_MAX || vka_imem_bind(slot->img, type, &mr, &slot->mem)) {
        vk.vkDestroyImage(V.dev, slot->img, NULL); free(slot); return VK_NULL_HANDLE;
    }
    if (slots[replace]) vka_after(slots[replace]->fence, t2t_free, slots[replace]);
    slots[replace] = slot; slot->format = format; slot->w = w; slot->h = h; slot->fence = fence;
    vka_img_barrier(g_cb, slot->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    return slot->img;
}

// Clip both ends in the common coordinate system of a one-to-one resolve.
static uint32_t resolve_axis(int32_t *src, int32_t *dst, int32_t src_n, int32_t dst_n, uint32_t src_limit, uint32_t dst_limit) {
    int64_t first = 0, end = src_n < dst_n ? src_n : dst_n;
    if (first < -(int64_t)*src) first = -(int64_t)*src;
    if (first < -(int64_t)*dst) first = -(int64_t)*dst;
    if (end > (int64_t)src_limit - *src) end = (int64_t)src_limit - *src;
    if (end > (int64_t)dst_limit - *dst) end = (int64_t)dst_limit - *dst;
    if (end <= first) return 0;
    *src += first; *dst += first;
    return (uint32_t)(end - first);
}
void copy_t2t(const p_copy_t2t *c) {
    if (!c->src || !c->dst) return;
    vka_img *s = vka_tex_get(c->src, g_cb), *d = vka_tex_get(c->dst, g_cb);
    if (!s || !d) return;
    if (s->half || d->half) { VRED_ONCE("copy of a half-size shadow map (serials %llu, %llu): left out", (unsigned long long)s->serial, (unsigned long long)d->serial); return; }
    vka_tex_own(d, g_cb);
    unsigned sl = c->has_sv && c->sv.set_levels ? c->sv.base_level : 0, dl = c->has_dv && c->dv.set_levels ? c->dv.base_level : 0;
    unsigned sz0 = c->has_sv && c->sv.set_layers ? c->sv.min_layer : 0, dz0 = c->has_dv && c->dv.set_layers ? c->dv.min_layer : 0;
    vka_tex_soft_copy(s, -1, g_cb); vka_tex_soft_copy(d, (int)dl, g_cb);   // (restore a soft source or an omitted destination level)
    if (!vka_img_lv(s, &sl) || !vka_img_lv(d, &dl)) return;
    VkImageAspectFlags sa = s->aspect & (s->f.kind >= 3 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT), da = d->aspect;
    int bits = (sa == VK_IMAGE_ASPECT_COLOR_BIT) != (da == VK_IMAGE_ASPECT_COLOR_BIT);   // between a colour and a depth texture
    if (bits && (s->f.bpb != d->f.bpb || s->f.bw * s->f.bh * d->f.bw * d->f.bh != 1 || s->samples * d->samples != 1 || s->depth > 1 || d->depth > 1 || c->sr.width != c->dr.width || c->sr.height != c->dr.height ||
                 (c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT)))) {
        VRED_ONCE("scaled, mirrored, multisampled or size-changing copy between a color and a depth texture (formats %#x → %#x): left out", c->src->d.format, c->dst->d.format); return; }
    if (!bits) sa &= da;
    if (!sa) { VRED_ONCE("texture copy has no shared image aspect"); return; }
    int depth_convert = sa != VK_IMAGE_ASPECT_COLOR_BIT && s->f.vk != d->f.vk;
    int s3 = s->depth > 1, d3 = d->depth > 1, nz = c->sr.depth > 0 ? c->sr.depth : 1;
    int reverse = g_copy_slices && (c->flags & NVN_COPY_FLAGS_MIRROR_Z_BIT) && nz > 1;
    if (g_copy_slices) {
        s3 |= s->d.target == NVN_TEXTURE_TARGET_3D;
        d3 |= d->d.target == NVN_TEXTURE_TARGET_3D;
        if (c->sr.depth < 0 || c->dr.depth < 0 || (c->dr.depth > 0 && c->dr.depth != nz) ||
            !copy_slices_fit(s, sl, c->has_sv ? &c->sv : NULL, c->sr.zoffset, nz) ||
            !copy_slices_fit(d, dl, c->has_dv ? &c->dv : NULL, c->dr.zoffset, nz)) {
            VRED_ONCE("texture copy slices out of range or unequal"); return;
        }
    }
    uint32_t sz = (s3 ? 0 : sz0) + (uint32_t)c->sr.zoffset, dz = (d3 ? 0 : dz0) + (uint32_t)c->dr.zoffset;
    VkImageSubresourceLayers ss = {sa, sl, s3 ? 0 : sz, s3 ? 1 : (uint32_t)nz}, ds = {sa, dl, d3 ? 0 : dz, d3 ? 1 : (uint32_t)nz};
    if (ss.baseArrayLayer + ss.layerCount > s->layers || ds.baseArrayLayer + ds.layerCount > d->layers) { VRED_ONCE("texture copy layers out of range"); return; }
    VkRect2D stored = {{c->dr.xoffset, c->dr.yoffset}, {c->dr.width, c->dr.height}};
    if (bits) {
        if (c->sr.width <= 0 || c->sr.height <= 0) return;
        if (!t2t_bits(s, d, ss, ds, reverse, (VkOffset3D){c->sr.xoffset, c->sr.yoffset, 0}, (VkOffset3D){c->dr.xoffset, c->dr.yoffset, 0}, (uint32_t)c->sr.width, (uint32_t)c->sr.height)) { VRED_ONCE("copy between a color and a depth texture (formats %#x → %#x): no scratch memory or push descriptors: left out", c->src->d.format, c->dst->d.format); return; }
        goto written;
    }
    if (c->flags & DM_COPY_RESOLVE && s->samples > 1 && d->samples == 1) {
        VkImageResolve r = {ss, {c->sr.xoffset, c->sr.yoffset, 0}, ds, {c->dr.xoffset, c->dr.yoffset, 0}, {(uint32_t)c->sr.width, (uint32_t)c->sr.height, 1}};
        if (sa != VK_IMAGE_ASPECT_COLOR_BIT || VKA_ENV("DM_VK_RESOLVE_FIT", 1)) {
            uint32_t sw, sh, dw, dh;
            level_size(s, sl, &sw, &sh); level_size(d, dl, &dw, &dh);
            r.extent.width = resolve_axis(&r.srcOffset.x, &r.dstOffset.x, c->sr.width, c->dr.width, sw, dw);
            r.extent.height = resolve_axis(&r.srcOffset.y, &r.dstOffset.y, c->sr.height, c->dr.height, sh, dh);
            if (!r.extent.width || !r.extent.height) return;
            stored = (VkRect2D){{r.dstOffset.x, r.dstOffset.y}, {r.extent.width, r.extent.height}};
        }
        if (sa == VK_IMAGE_ASPECT_COLOR_BIT) vk.vkCmdResolveImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        else if (r.srcOffset.x != r.dstOffset.x || r.srcOffset.y != r.dstOffset.y) { VRED_ONCE("depth resolve that moves its rectangle: left out"); return; }
        else if (!depth_resolve(s, d, ss, ds, stored)) return;
        goto written;
    }
    // Depth/stencil transfers require matching formats even if the texels have the same size.
    int plain = !depth_convert && c->sr.width == c->dr.width && c->sr.height == c->dr.height && !(c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT | (g_copy_slices ? 0 : NVN_COPY_FLAGS_MIRROR_Z_BIT)))
             && s->samples == d->samples && s->f.bpb == d->f.bpb && s->f.bw == d->f.bw && s->f.bh == d->f.bh;
    // A block of a compressed texture and a texel of the same size (GPU block compression): the regions cover equally many of them, each in its own texture's texels
    int blocks = sa == VK_IMAGE_ASPECT_COLOR_BIT && s->f.bpb == d->f.bpb && (s->f.bw != d->f.bw || s->f.bh != d->f.bh) && s->samples == 1 && d->samples == 1 && !(c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT)) &&
                 (c->sr.width + s->f.bw - 1) / s->f.bw == (c->dr.width + d->f.bw - 1) / d->f.bw && (c->sr.height + s->f.bh - 1) / s->f.bh == (c->dr.height + d->f.bh - 1) / d->f.bh;
    int formats = 0;
    const vka_fmt *sf = &s->f, *df = &d->f;
    vka_fmt sv, dv;
    if (g_copy_fmt && !blocks && sa == VK_IMAGE_ASPECT_COLOR_BIT && (g_copy_slices || (!s3 && !d3))) {
        int sn = c->has_sv && c->sv.set_format ? c->sv.format : c->src->d.format;
        int dn = c->has_dv && c->dv.set_format ? c->dv.format : c->dst->d.format;
        formats = plain ? sn != dn : sn != s->d.format || dn != d->d.format || sf->srgb != df->srgb ||
                                      (sf->srgb && (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT));
        if (formats && sn != s->d.format) { sv = t2t_format(s, sn); sf = &sv; }
        if (formats && dn != d->d.format) { dv = t2t_format(d, dn); df = &dv; }
    }
    // Keep size-compatible bits when the requested conversion has no blit path.
    if (blocks || (plain && (!formats || sf->view == df->view || sf->kind || df->kind || sf->bw > 1 || sf->bh > 1 || s->samples > 1))) {
bit_copy:
        ;
        // An exact Z mirror permutes slices without filtering or converting their bits.
        int32_t src_z = s3 ? c->sr.zoffset : 0;
        int32_t dst_z = d3 ? c->dr.zoffset : 0;
        VkImageCopy r = {ss, {c->sr.xoffset, c->sr.yoffset, src_z}, ds, {c->dr.xoffset, c->dr.yoffset, dst_z},
                         {(uint32_t)c->sr.width, (uint32_t)c->sr.height, s3 || (g_copy_slices && d3) ? (uint32_t)nz : 1}};
        if (reverse) r.srcSubresource.layerCount = r.dstSubresource.layerCount = r.extent.depth = 1;
        for (int i = 0; i < (reverse ? nz : 1); i++) {
            if (reverse) {
                if (s3) r.srcOffset.z = src_z + nz - 1 - i;
                else r.srcSubresource.baseArrayLayer = sz + nz - 1 - i;
                if (d3) r.dstOffset.z = dst_z + i;
                else r.dstSubresource.baseArrayLayer = dz + i;
            }
            vk.vkCmdCopyImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        }
    } else {   // a scaled, mirrored or format-changing copy: a blit (filtered with LINEAR_FILTER), or a draw into a depth format that is no blit destination (vka_t2tpath.h)
        VkFormat bs = s->f.vk, bd = d->f.vk;
        VkImage src = s->img, dst = d->img;
        // Without maintenance8 a blit involving a volume can address only layer zero of a 2D image.
        // For an array range, stage the volume one slice at a time through the conversion scratch.
        int mixed = g_copy_slices && s3 != d3 && (nz > 1 || ss.baseArrayLayer || ds.baseArrayLayer);
        if ((formats || mixed) && !sf->kind && !df->kind && sf->bw == 1 && df->bw == 1 && s->samples == 1 && d->samples == 1) {
            // A linear blit of two sRGB textures also needs both real formats for filtering.
            int gamma = sf->srgb != df->srgb || (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT);
            bs = gamma ? sf->view : sf->vk; bd = gamma ? df->view : df->vk;
            if (mixed || bs != s->f.vk || bd != d->f.vk) {
                if (c->sr.width <= 0 || c->sr.height <= 0 || c->dr.width <= 0 || c->dr.height <= 0) return;
                int exact = (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) && (c->dr.width > c->sr.width || c->dr.height > c->sr.height);
                if (s3 || bs != s->f.vk) src = t2t_scratch(bs, c->sr.width, c->sr.height, exact, VK_NULL_HANDLE);
                if (d3 || bd != d->f.vk) dst = t2t_scratch(bd, c->dr.width, c->dr.height, 0, src);
                if (!src || !dst) {
                    if (plain) goto bit_copy;
                    src = s->img; dst = d->img;
                    sf = &s->f; df = &d->f;
                    bs = sf->vk; bd = df->vk;
                }
            }
        }
        VkFormatProperties dp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, bd, &dp);
        int path = t2t_path(0, sf->kind, df->kind, sf->bw > 1 || df->bw > 1, s->samples > 1 || d->samples > 1, !depth_convert && (dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0);
        if (path == T2T_NONE) {
            if (plain) goto bit_copy;
            VRED_ONCE("texture copy %#x → %#x needs a draw (integer, compressed, multisampled, stencil, or into a format that is no blit destination, VkFormat %d)", c->src->d.format, c->dst->d.format, bd); return; }
        int x0 = c->sr.xoffset, x1 = x0 + c->sr.width, y0 = c->sr.yoffset, y1 = y0 + c->sr.height, t;
        if (c->flags & NVN_COPY_FLAGS_MIRROR_X_BIT) { t = x0; x0 = x1; x1 = t; }
        if (c->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) { t = y0; y0 = y1; y1 = t; }
        if (path == T2T_DEPTH_DRAW) {
            if (df->kind == 5) VRED_ONCE("scaled depth-stencil copy (format %#x) without a blit destination: its depth is copied, its stencil is not", d->d.format);
            if (!t2t_depth_draw(s, d, ss, ds, reverse, x0, y0, x1, y1, (VkRect2D){{c->dr.xoffset, c->dr.yoffset}, {(uint32_t)c->dr.width, (uint32_t)c->dr.height}})) return;
            vka_img_read(s); vka_img_written(d, VKA_SUP_COPY); g_stat_ops++; vka_barrier(g_cb); return;
        }
        VkImageBlit r = {ss, {{x0, y0, 0}, {x1, y1, 1}}, ds, {{c->dr.xoffset, c->dr.yoffset, 0}, {c->dr.xoffset + c->dr.width, c->dr.yoffset + c->dr.height, 1}}};
        VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, bs, &fp);
        if ((formats || mixed) && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) {
            if (plain) goto bit_copy;
            VRED_ONCE("texture copy source format %d cannot be blitted: skipped", bs); return;
        }
        VkFilter fl = (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) && sa == VK_IMAGE_ASPECT_COLOR_BIT && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        if (src == s->img && dst == d->img) {
            // A volume blit can reverse its Z endpoints directly. Array blits need a layer pair per region.
            if (g_copy_slices && (s3 || d3)) {
                if (mixed) {
                    VRED_ONCE("scaled texture copy between a volume and array layers"); return;
                }
                if (s3) { r.srcOffsets[0].z = sz + (reverse ? nz : 0); r.srcOffsets[1].z = sz + (reverse ? 0 : nz); }
                if (d3) { r.dstOffsets[0].z = dz; r.dstOffsets[1].z = dz + nz; }
            }
            if (reverse && !s3) {
                r.srcSubresource.layerCount = r.dstSubresource.layerCount = 1;
                for (int i = 0; i < nz; i++) {
                    r.srcSubresource.baseArrayLayer = sz + nz - 1 - i;
                    r.dstSubresource.baseArrayLayer = dz + i;
                    vk.vkCmdBlitImage(g_cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
                }
            } else vk.vkCmdBlitImage(g_cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
        } else {
            VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            VkImageCopy in = {ss, {c->sr.xoffset, c->sr.yoffset, 0}, layer, {0, 0, 0}, {c->sr.width, c->sr.height, 1}};
            VkImageCopy out = {layer, {0, 0, 0}, ds, {c->dr.xoffset, c->dr.yoffset, 0}, {c->dr.width, c->dr.height, 1}};
            in.srcSubresource.layerCount = out.dstSubresource.layerCount = 1;
            if (src != s->img) for (int i = 0; i < 2; i++) { r.srcOffsets[i].x -= c->sr.xoffset; r.srcOffsets[i].y -= c->sr.yoffset; }
            if (dst != d->img) {
                r.dstOffsets[0] = (VkOffset3D){0, 0, 0}; r.dstOffsets[1] = (VkOffset3D){c->dr.width, c->dr.height, 1};
            }
            for (uint32_t i = 0; i < (uint32_t)nz; i++) {
                uint32_t k = s->img == d->img && dz > sz ? nz - 1 - i : i;
                uint32_t from = sz + (reverse ? nz - 1 - k : k);
                if (s3) in.srcOffset.z = (int32_t)from;
                else in.srcSubresource.baseArrayLayer = from;
                if (d3) out.dstOffset.z = (int32_t)(dz + k);
                else out.dstSubresource.baseArrayLayer = dz + k;
                r.srcSubresource = src == s->img ? in.srcSubresource : layer;
                r.dstSubresource = dst == d->img ? out.dstSubresource : layer;
                if (i) vka_barrier(g_cb);   // the previous layer's reads finish before scratch is reused
                if (src != s->img) {
                    vk.vkCmdCopyImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, src, VK_IMAGE_LAYOUT_GENERAL, 1, &in);
                    vka_barrier(g_cb);
                }
                vk.vkCmdBlitImage(g_cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
                if (dst != d->img) {
                    vka_barrier(g_cb);
                    vk.vkCmdCopyImage(g_cb, dst, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &out);
                }
            }
        }
    }
written:
    vka_img_read(s);
    vka_img_written(d, VKA_SUP_COPY);
    g_stat_ops++;
    d->block_wrote = 1; if (d->block_writer) vka_block_store(g_cb, d, dl, ds.baseArrayLayer, ds.layerCount, stored);
    vka_barrier(g_cb);
}
#endif
