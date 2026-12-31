// vka_guestonce.h: whether a Vulkan game does a piece of work all the time or only once (vka_guestvk.c includes this once, before its render passes)
//
// A draw or dispatch whose pipeline is still being made (vka_guestlate.h) may be left out only when the game does it again anyway: when the GPU also wrote everything it writes in one of the two frames
// before. That is the pictures of a draw's pass, and the storage images and buffers in a dispatch's descriptor sets (its shader may only read some: those make it look done once, the safe side). Work done
// once, or whose results are not known here (push descriptors, a set too large to follow), waits. The same rule as vka_draw.c pass_redrawn. A window image counts as drawn all the time
// ponytail: a buffer freed and another made at its address within two frames counts as the same one
typedef struct { uint64_t last, prev; int window; } wr_t;   // the last two frames with a GPU write
typedef struct { uint32_t n; uint64_t im[]; } fb_t;
enum { SET_MAX = 16 };
#define UNKNOWN_SET ((VkDescriptorSet)(uintptr_t)1)
typedef struct { int n, bad; struct { uint32_t bind, at; uint64_t key; } w[SET_MAX]; } set_t;
typedef struct { uint32_t n; VkDescriptorUpdateTemplateEntry e[]; } tmpl_t;
static nvn_hmap g_wr = {.klen = 8}, g_views = {.klen = 8}, g_fbs = {.klen = 8}, g_sets = {.klen = 8}, g_tmpls = {.klen = 8};   // all under g_mu
#define H64(h) ((uint64_t)(uintptr_t)(h))
static wr_t *wr_of(uint64_t key) {
    wr_t *w = nvn_hm_get(&g_wr, &key); if (w) return w;
    if (g_wr.n >= 4096) {   // buffers bound at ever new offsets: those not written lately go
        nvn_hmap o = g_wr; g_wr = (nvn_hmap){.klen = 8}; uint64_t f = atomic_load(&g_shown) + 1;
        for (uint32_t i = 0; i < o.cap; i++) { wr_t *x = o.vals[i]; if (x && (x->window || f - x->last <= 2)) nvn_hm_put(&g_wr, o.keys + (size_t)i * 8, x); else free(x); }
        free(o.keys); free(o.vals);
    }
    if ((w = calloc(1, sizeof *w))) nvn_hm_put(&g_wr, &key, w);
    return w;
}
static int written(uint64_t key) {   // a GPU write in this frame: whether there was one in the two before
    wr_t *w = key ? wr_of(key) : NULL; if (!w) return 0;
    uint64_t f = atomic_load(&g_shown) + 1, p = w->last == f ? w->prev : w->last; if (w->last != f) { w->prev = w->last; w->last = f; }
    return w->window || (p && f - p <= 2);
}
static void window_picture(VkImage im) { pthread_mutex_lock(&g_mu); wr_t *w = wr_of(H64(im)); if (w) w->window = 1; pthread_mutex_unlock(&g_mu); }
static void forget(nvn_hmap *m, uint64_t key) { pthread_mutex_lock(&g_mu); free(nvn_hm_del(m, &key)); pthread_mutex_unlock(&g_mu); }
static uint64_t view_image(VkImageView v) { return H64(nvn_hm_get(&g_views, KEY(v))); }

GVKB(vkCreateImage, VkResult, VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out) { (void)a; return DRV(vkCreateImage)(d, ci, NULL, out); }
GVKB(vkDestroyImage, void, VkDevice d, VkImage im, const VkAllocationCallbacks *a) { (void)a; if (im) forget(&g_wr, H64(im)); DRV(vkDestroyImage)(d, im, NULL); }
GVKB(vkCreateImageView, VkResult, VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out) {
    (void)a; VkResult r = DRV(vkCreateImageView)(d, ci, NULL, out); if (!r) { pthread_mutex_lock(&g_mu); nvn_hm_put(&g_views, KEY(*out), (void *)(uintptr_t)ci->image); pthread_mutex_unlock(&g_mu); } return r;
}
GVKB(vkDestroyImageView, void, VkDevice d, VkImageView v, const VkAllocationCallbacks *a) { (void)a; pthread_mutex_lock(&g_mu); nvn_hm_del(&g_views, KEY(v)); pthread_mutex_unlock(&g_mu); DRV(vkDestroyImageView)(d, v, NULL); }
GVKB(vkCreateFramebuffer, VkResult, VkDevice d, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *a, VkFramebuffer *out) {
    (void)a; VkResult r = DRV(vkCreateFramebuffer)(d, ci, NULL, out); if (r || ci->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) return r;
    fb_t *f = malloc(sizeof *f + ci->attachmentCount * sizeof *f->im); if (!f) return r;
    pthread_mutex_lock(&g_mu); f->n = ci->attachmentCount; for (uint32_t i = 0; i < f->n; i++) f->im[i] = view_image(ci->pAttachments[i]);
    free(nvn_hm_put(&g_fbs, KEY(*out), f)); pthread_mutex_unlock(&g_mu); return r;
}
GVKB(vkDestroyFramebuffer, void, VkDevice d, VkFramebuffer f, const VkAllocationCallbacks *a) { (void)a; if (f) forget(&g_fbs, H64(f)); DRV(vkDestroyFramebuffer)(d, f, NULL); }
// (g_mu held) A pass over these pictures: whether every one is drawn all the time. Each is noted as written
static int pass_redone(VkFramebuffer fb, const void *chain) {
    for (const VkBaseInStructure *s = chain; s; s = s->pNext) if (s->sType == VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) {
        const VkRenderPassAttachmentBeginInfo *b = (const void *)s; int ok = b->attachmentCount > 0; for (uint32_t i = 0; i < b->attachmentCount; i++) ok &= written(view_image(b->pAttachments[i])); return ok; }
    const fb_t *f = nvn_hm_get(&g_fbs, KEY(fb)); int ok = f && f->n; for (uint32_t i = 0; f && i < f->n; i++) ok &= written(f->im[i]);
    return ok;
}

// What the storage descriptors of each set point to
static int stores(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || t == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; }
static void set_store(VkDescriptorSet s, uint32_t bind, uint32_t at, VkDescriptorType t, const void *p) {
    set_t *r = nvn_hm_get(&g_sets, KEY(s)); if (!r) { if (!(r = calloc(1, sizeof *r))) return; nvn_hm_put(&g_sets, KEY(s), r); }
    const VkDescriptorBufferInfo *b = p; uint64_t key = t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ? view_image(((const VkDescriptorImageInfo *)p)->imageView) : t == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER ? H64(*(const VkBufferView *)p) : H64(b->buffer) ^ b->offset * 0x9e3779b97f4a7c15ull;
    int i = 0; while (i < r->n && (r->w[i].bind != bind || r->w[i].at != at)) i++;
    if (i == SET_MAX) { r->bad = 1; return; }
    r->w[i].bind = bind; r->w[i].at = at; r->w[i].key = key; if (i == r->n) r->n++;
}
GVKB(vkAllocateDescriptorSets, VkResult, VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out) {   // drivers give a freed set's handle again
    VkResult r = DRV(vkAllocateDescriptorSets)(d, ai, out); if (r) return r;
    pthread_mutex_lock(&g_mu); for (uint32_t i = 0; i < ai->descriptorSetCount; i++) free(nvn_hm_del(&g_sets, KEY(out[i]))); pthread_mutex_unlock(&g_mu); return r;
}
GVKB(vkUpdateDescriptorSets, void, VkDevice d, uint32_t n, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c) {
    int any = nc > 0; for (uint32_t i = 0; i < n && !any; i++) any = stores(w[i].descriptorType);
    if (any) {
        pthread_mutex_lock(&g_mu);
        for (uint32_t i = 0; i < n; i++) if (stores(w[i].descriptorType)) for (uint32_t k = 0; k < w[i].descriptorCount; k++)
            set_store(w[i].dstSet, w[i].dstBinding, w[i].dstArrayElement + k, w[i].descriptorType, w[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ? (const void *)(w[i].pImageInfo + k) : w[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER ? (const void *)(w[i].pTexelBufferView + k) : (const void *)(w[i].pBufferInfo + k));
        for (uint32_t i = 0; i < nc; i++) { set_t *r = nvn_hm_get(&g_sets, KEY(c[i].dstSet)); if (!r && (r = calloc(1, sizeof *r))) nvn_hm_put(&g_sets, KEY(c[i].dstSet), r); if (r) r->bad = 1; }   // (copied sets are not followed)
        pthread_mutex_unlock(&g_mu);
    }
    DRV(vkUpdateDescriptorSets)(d, n, w, nc, c);
}
GVKB(vkCreateDescriptorUpdateTemplate, VkResult, VkDevice d, const VkDescriptorUpdateTemplateCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorUpdateTemplate *out) {
    (void)a; VkResult r = DRV(vkCreateDescriptorUpdateTemplate)(d, ci, NULL, out); uint32_t k = 0; if (r) return r;
    for (uint32_t i = 0; i < ci->descriptorUpdateEntryCount; i++) k += stores(ci->pDescriptorUpdateEntries[i].descriptorType);
    tmpl_t *t = k ? malloc(sizeof *t + k * sizeof *t->e) : NULL; if (!t) return r;
    t->n = 0; for (uint32_t i = 0; i < ci->descriptorUpdateEntryCount; i++) if (stores(ci->pDescriptorUpdateEntries[i].descriptorType)) t->e[t->n++] = ci->pDescriptorUpdateEntries[i];
    pthread_mutex_lock(&g_mu); free(nvn_hm_put(&g_tmpls, KEY(*out), t)); pthread_mutex_unlock(&g_mu); return r;
}
GVKB(vkDestroyDescriptorUpdateTemplate, void, VkDevice d, VkDescriptorUpdateTemplate t, const VkAllocationCallbacks *a) { (void)a; if (t) forget(&g_tmpls, H64(t)); DRV(vkDestroyDescriptorUpdateTemplate)(d, t, NULL); }
GVKB(vkUpdateDescriptorSetWithTemplate, void, VkDevice d, VkDescriptorSet s, VkDescriptorUpdateTemplate t, const void *p) {
    pthread_mutex_lock(&g_mu); const tmpl_t *m = nvn_hm_get(&g_tmpls, KEY(t));
    for (uint32_t i = 0; m && i < m->n; i++) for (uint32_t k = 0; k < m->e[i].descriptorCount; k++) set_store(s, m->e[i].dstBinding, m->e[i].dstArrayElement + k, m->e[i].descriptorType, (const uint8_t *)p + m->e[i].offset + k * m->e[i].stride);
    pthread_mutex_unlock(&g_mu); DRV(vkUpdateDescriptorSetWithTemplate)(d, s, t, p);
}
// (g_mu held) A dispatch with these sets, as pass_redone
static int sets_redone(const VkDescriptorSet *s, int n) {
    int ok = 1, k = 0; for (int i = 0; i < n; i++) { if (s[i] == UNKNOWN_SET) ok = 0; const set_t *r = s[i] ? nvn_hm_get(&g_sets, KEY(s[i])) : NULL; if (!r) continue; ok &= !r->bad; for (int j = 0; j < r->n; j++, k++) ok &= written(r->w[j].key); }
    return ok && k;
}
