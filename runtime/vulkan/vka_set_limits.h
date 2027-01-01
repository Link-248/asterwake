// Device budgets for a pipeline with bindings beyond the primary stage ranges. Run only on
// a layout miss. Count descriptors, including each array element, regardless of binding number.
#pragma once
typedef struct { uint32_t samplers, sampled, images, uniforms, buffers, resources, uniform_texels, storage_texels; } set_usage;

static void count_binding(set_usage *u, const lbind *b) {
    unsigned n = b->count;
    switch (b->desc) {
    case VK_DESCRIPTOR_TYPE_SAMPLER: u->samplers += n; return;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: u->samplers += n; u->sampled += n; break;
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: u->sampled += n; break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: u->sampled += n; u->uniform_texels += n; break;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: u->images += n; break;
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: u->images += n; u->storage_texels += n; break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: u->uniforms += n; break;
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: u->buffers += n; break;
    }
    u->resources += n;
}

static int descriptor_limit(vka_shader *s, const char *name, uint32_t needed, uint32_t available) {
    if (!atomic_exchange(&s->limit_logged, 1))
        VRED("pipeline with shader %016llx (stage %u) needs %u descriptors for %s, limit %u", (unsigned long long)s->key, s->e->stage, needed, name, available);
    return 0;
}

// The ordinary limits cover sets 0 and 2. The update-after-bind limits cover those plus
// the whole of set 1, which is visible to every stage. The bitmap counts only once per set.
static int fits_descriptors(vka_shader *s, const set_usage *u, int stage, int pool) {
    const VkPhysicalDeviceLimits *l = &V.props.limits;
    const VkPhysicalDeviceVulkan12Properties *p = &V.pool.props;
#define DESC_FITS(n, props, field) do { if ((n) > (props)->field) return descriptor_limit(s, #field, (n), (props)->field); } while (0)
#define CHECK_DESC_TYPE(field, value, shared) do { \
        if (stage) { \
            DESC_FITS(u->value, l, maxPerStageDescriptor##field); \
            if (pool) DESC_FITS(u->value + (shared), p, maxPerStageDescriptorUpdateAfterBind##field); \
        } else { \
            DESC_FITS(u->value, l, maxDescriptorSet##field); \
            if (pool) DESC_FITS(u->value + (shared), p, maxDescriptorSetUpdateAfterBind##field); \
        } \
    } while (0)
    CHECK_DESC_TYPE(Samplers, samplers, V.pool.samplers);
    CHECK_DESC_TYPE(SampledImages, sampled, V.pool.textures);
    CHECK_DESC_TYPE(StorageImages, images, V.pool.images);
    CHECK_DESC_TYPE(UniformBuffers, uniforms, 0);
    CHECK_DESC_TYPE(StorageBuffers, buffers, 0);
    if (stage) {
        DESC_FITS(u->resources, l, maxPerStageResources);
        if (pool) DESC_FITS(u->resources + V.pool.textures + V.pool.images, p, maxPerStageUpdateAfterBindResources);
    }
#undef CHECK_DESC_TYPE
#undef DESC_FITS
    return 1;
}

// Storage descriptors and active color attachments share the fragment output limit.
// Remember a tight budget with the layout. A different pass with fewer colors may fit.
enum { COLOR_OUTPUTS = 1, COLOR_RESOURCES, COLOR_UPDATE };
static int fragment_budget(vka_layout *out, vka_shader *s, const set_usage *u, int pool) {
    const VkPhysicalDeviceLimits *l = &V.props.limits;
    uint32_t stores = u->buffers + u->images;
    if (stores > l->maxFragmentCombinedOutputResources)
        return descriptor_limit(s, "maxFragmentCombinedOutputResources", stores, l->maxFragmentCombinedOutputResources);
    uint32_t room = l->maxFragmentCombinedOutputResources - stores;
    int limit = COLOR_OUTPUTS;
    uint32_t plain = l->maxPerStageResources - u->resources;
    if (plain < room) { room = plain; limit = COLOR_RESOURCES; }
    if (pool) {
        uint32_t update = V.pool.props.maxPerStageUpdateAfterBindResources - u->resources - V.pool.textures - V.pool.images;
        if (update < room) { room = update; limit = COLOR_UPDATE; }
    }
    if (room < 8) { out->color_cap = room; out->color_limit = limit; }
    return 1;
}

static int colors_fit(vka_shader *fs, const vka_layout *lay, const vka_gkey *k) {
    if (!lay->color_limit || k->ncolor <= lay->color_cap || !fs) return 1;
    unsigned used = 0;
    for (unsigned i = 0; i < k->ncolor; i++) used += k->cfmt[i] != VK_FORMAT_UNDEFINED;
    if (used <= lay->color_cap) return 1;
    const char *what = lay->color_limit == COLOR_OUTPUTS ? "maxFragmentCombinedOutputResources" :
                       lay->color_limit == COLOR_RESOURCES ? "maxPerStageResources" : "maxPerStageUpdateAfterBindResources";
    if (!atomic_exchange(&fs->limit_logged, 1))
        VRED("fragment shader %016llx with %u color attachments exceeds %s (room for %u)", (unsigned long long)fs->key, used, what, lay->color_cap);
    return 0;
}

static int layout_fits(vka_shader *const sh[VKA_NSTAGE], int compute, const lkey *k, vka_layout *out, int pool, int bitmap) {
    set_usage stages[VKA_NSTAGE] = {0}, total = {.buffers = bitmap};
    for (unsigned i = 0; i < k->n; i++) {
        const lbind *b = &k->b[i];
        count_binding(&total, b);
        count_binding(&stages[__builtin_ctz(b->stages)], b);   // each binding is visible to one stage
    }
    vka_shader *large = NULL;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st];
        if (!s || (st == 5) != (compute != 0)) continue;
        if (!large || stage_overflow(s)) large = s;
        set_usage *u = &stages[s->e->stage];
        u->buffers += bitmap; u->resources += bitmap;
        if (!fits_descriptors(s, u, 1, pool)) return 0;
        if (s->e->stage == DMSH_VK_STAGE_FS && !fragment_budget(out, s, u, pool)) return 0;
    }
    if (!k->set0_only && !pool) return descriptor_limit(large, "set 1 (bindless tables)", 1, 0);
    if (out->ndesc > DMSH_VK_MAX_DESCRIPTORS) return descriptor_limit(large, "set 0", out->ndesc, DMSH_VK_MAX_DESCRIPTORS);
    if (!fits_descriptors(large, &total, 0, pool)) return 0;
    if (total.uniform_texels > VKA_POOL_TEXELS || total.storage_texels > VKA_POOL_TEXELS)
        atomic_store_explicit(&V.pool.large_texels, 1, memory_order_relaxed);
    return 1;
}
