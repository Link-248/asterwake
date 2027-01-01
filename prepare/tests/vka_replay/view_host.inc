// Observe the range requested by view_of before the device view cache.
static int inspect_views;
static vka_img *grid_image;
static uint32_t view_start, view_count, view_layer, view_layers;
static VkImageViewType view_kind;
static VkImageUsageFlags view_need;
static VkComponentMapping components;
static VkImageView record_view(vka_img *i, VkFormat f, VkImageViewType type, VkImageAspectFlags asp,
                              uint32_t lv, uint32_t nl, uint32_t a, uint32_t na, const VkComponentMapping *m,
                              VkFormat *actual, VkImageUsageFlags need) {
    if (!inspect_views) return image_view(i, f, type, asp, lv, nl, a, na, m, actual, need);
    view_need = need;
    components = m ? *m : (VkComponentMapping){0};
    view_start=lv; view_count=nl; view_kind=type; view_layer=a; view_layers=na;
    return (VkImageView)(uintptr_t)1;
}
// Level zero is complete only in selected layers. Every tail is mapped.
static uint32_t complete;
static uint64_t mapped_end, hole;
static int view_mapped(const void *pool, uint64_t a, uint64_t len) {
    const nvn_texlayout *layout=pool;
    assert(len && a+len<=layout->size);
    if (mapped_end) {
        uint64_t start = a % layout->layer_size;
        assert(start + len <= layout->layer_size);
        return start + len <= mapped_end && (!hole || a >= hole + 4096 || a + len <= hole);
    }
    return a%layout->layer_size || (complete & (1u<<(a/layout->layer_size)));
}
static int view_any(const void *pool, uint64_t a, uint64_t len) {
    if (!mapped_end) return view_mapped(pool,a,len);
    for (uint64_t i=0;i<len;i+=4096) if (view_mapped(pool,a+i,1)) return 1;
    return 0;
}
