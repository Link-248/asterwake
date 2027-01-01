// External renderer services. An unexpected allocation or GPU operation fails the test.
_Thread_local int vka_scr_up;
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) {}
void mtl_pool_add(const void *mem, uint64_t size) { abort(); }
int nvn_dirty_bounds_since(const void *span, const void *addr, size_t len, uint64_t stamp, size_t *lo, size_t *hi) { return 0; }
void nvn_dirty_debug(const void *span, const void *addr, size_t len, uint64_t stamp, char *out, size_t n) { abort(); }
static int pool_busy;
int nvn_pool_try_use(void) {
    if (pool_busy) return 0;
    uses++;
    return 1;
}
void nvn_pool_use(int on) { uses += on ? 1 : -1; }
#include "pages.inc"
static int addr_queries;
static uint64_t addressable, addressable_bytes;
static uint8_t staging[1 << 20];
static int allow_scratch, fail_scratch;
static VkDeviceSize scratch_offset;
int vka_addr(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off, VkDeviceAddress *bda) {
    if (reading_uniforms) return addr != alias;
    addr_queries++;
    if (addr != addressable || len > addressable_bytes) return 0;
    *buf = (VkBuffer)2;
    *off = 0;
    assert(!bda);
    return 1;
}
uint64_t vka_addr_run(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    if (reading_uniforms && physical) {
        if (buf) *buf = (VkBuffer)2;
        if (off) *off = addr;
        return len;
    }
    if (addr < placed) return 0;
    uint64_t rest = 0x10000 - ((addr - guest_base) & 0xffff);
    return len < rest ? len : rest;
}
uint64_t vka_fence_last(void) { return fence; }
static uint64_t queued = UINT64_MAX, prep = UINT64_MAX;
uint64_t vka_fence_queued(void) { return queued == UINT64_MAX ? fence : queued; }
uint64_t vka_fence_use(void) { return fence; }
int vka_later_running(void) { return 0; }
void vka_mem_grew(uint64_t bytes) {}
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    assert(sparse_device && bits == 1); return 0;
}
static int nan_scan;
int vka_nan_on(void) { return nan_scan; }
int vka_ok(void) { return 1; }
void vka_pso_kept_every(uint64_t ns) {}
static int pruning;
static void *expect_retire;
static vka_img **capture_retire;
static uint64_t retired_at;
void vka_after(uint64_t submit, void (*fn)(void *), void *arg) {
    if (capture_retire) {
        assert(!*capture_retire && arg && fn == img_retired && submit == vka_fence_last() + 1);
        *capture_retire = arg;
        return;
    }
    if (pages.im) {
        assert(fn == img_retired && submit == vka_fence_last() + 1);
        free(arg);
        return;
    }
    if (pruning) {
        vka_img *im = arg;
        assert(fn == img_retired && !im->refs && !im->live_ix && !map_get(im->serial));
        return;
    }
    assert(arg && arg == expect_retire && fn == img_retired);
    retired_at = submit;
    expect_retire = NULL;
}
void vka_rp_image_move(void) {}
uint64_t vka_rp_prep_fence(void) { return prep == UINT64_MAX ? fence : prep; }
uint64_t vka_scratch_bytes(uint32_t *blocks) { if (blocks) *blocks = 1; return array_cur ? array_pending + array_capacity : sizeof staging; }
int vka_scratch(VkDeviceSize n, VkDeviceSize align, vka_span *out) {
    row_bytes = n;
    if (array_cur) return layer_scratch(n, align, out);
    assert(allow_scratch && n && n <= sizeof staging && align);
    if (fail_scratch || (pages.im && !begin_sparse_upload())) return 0;
    if (pages.im) pages.staged += n;
    *out = (vka_span){.buf=(VkBuffer)1, .ptr=staging + (pages.im ? 4 * TILE : 0), .off=scratch_offset};
    return 1;
}
void vka_staging_gpu(uint64_t a, uint64_t n) { assert(a && n); }
void vka_rc_transfer(uint64_t a, uint64_t n) { abort(); }
int vka_texstats_on(void) { return 0; }
uint64_t vka_tick_done(void) { return done; }
uint64_t vka_tick_queued(void) { return fence; }
VkCommandBuffer vka_up_begin(void) { abort(); }
VkCommandBuffer vka_up_cur(VkCommandBuffer cb) { return cb; }
void vka_up_end(void) { abort(); }
int vka_up_on(void) { return 0; }
VkCommandBuffer vka_up_next(VkCommandBuffer cb, VkDeviceSize next) { assert(array_cur); return layer_next(cb, next); }
VkCommandBuffer vka_up_point(VkCommandBuffer cb) {
    if (array_cur) return layer_next(cb, 0);
    return pages.fail == COMMAND_FAIL && pages.count == pages.at ? VK_NULL_HANDLE : cb;
}
void vka_up_throttle(void) {}
void vks_free(vks_img *s) { assert(pages.im && s); }
uint64_t vks_img_bytes(vks_img *s) { assert(pages.im && s); return actual; }
vks_img *vks_new(VkImage img, uint32_t type, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, uint32_t tw, uint32_t th, uint32_t tiled) {
    assert(sparse_device && !type && tw && th && tiled);
    return transient ? NULL : (vks_img *)img;
}
int vks_on(void) {
    return sparse_device;
}
void vks_stats(char *b, size_t n) {
    assert(sparse_device && n); *b = 0;
}
int vks_tile(vks_img *s, uint32_t lv, uint32_t ly, uint32_t tx, uint32_t ty, int want) {
    assert(pages.im && want && !lv && !tx && ty < 3);
    pages.binds++;
    return pages.fail != EACH_BIND && ((pages.fail != FIRST_SCAN_BIND && pages.fail != FIRST_BIND) || pages.binds != 1);
}
int vks_tile_bound(vks_img *s, uint32_t lv, uint32_t ly, uint32_t tx, uint32_t ty) { assert(pages.im); return 1; }
uint32_t vks_tiled(const vks_img *s) {
    assert(sparse_device && s); return 1;
}
uint64_t vks_va_free(void) { assert(pages.im); pages.queries++; return pages.space; }
void vks_va_give(uint64_t bytes) {
    if (pages.im) { pages.space += bytes; return; }
    assert(sparse_device && bytes == actual);
}
int vks_va_take(uint64_t bytes) {
    assert(sparse_device && bytes == actual);
    if (pages.im) {
        if (pages.space < bytes) return 0;
        pages.space -= bytes;
    }
    reserved++;
    return 1;
}
vks_img *vks_zero(VkImage img, const VkMemoryRequirements *mr) { abort(); }
