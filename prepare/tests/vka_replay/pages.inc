// A sparse RGBA8 image has one 128 x 128 tile per band. With a clean middle
// band, an incremental upload must issue two separate copies.
enum { TILE = 65536 };
enum retry_scenario {
    NO_FAILURE = 0,
    STAGE_OOM = 1,
    ROWS_FAIL = 2,
    COMMAND_FAIL = 3,
    FIRST_SCAN_BIND = 4,
    FIRST_UPLOAD = 5,
    DEFERRED_RETRY = 6,
    DEAD_POOL = 7,
    GPU_OWNED = 8,
    WRITE_DURING_COPY = 9,
    FIRST_BIND = 10,
    EACH_BIND = 11,
    WRITE_TEXELS = 12,
    REBASE = 13,
    CAPPED = 14,
    LIMITED_MIPS = 15,
    STORAGE_IMAGE = 16,
    DEAD_REBASE = 17,
    GPU_REBASE = 18,
    NO_BUDGET = 19,
    CREATE_FAIL = 20,
    EQUAL_BUDGETS = 21,
    UNEQUAL_BUDGETS = 22,
    LAYER_VIEWS = 23,
    SIZE_OVERFLOW = 24,
};
static struct {
    vka_img *im;
    enum retry_scenario scenario, fail;
    int at, count, copies, binds, checks, protects, queries, remote, visited;
    uint64_t gen, other, space;
    unsigned present[2];
    uint8_t gpu[3];
    size_t holes, staged;
} pages;

int nvn_sparse_any(const void *pool, uint64_t a, uint64_t n) { return inspect_views ? view_any(pool, a, n) : pages.im != NULL; }
// Sparse pool pages at 0x40000 to 0x41000, held by the physical page 0x7000.
uint64_t nvn_sparse_buffer_run(uint64_t a, uint64_t n, uint64_t *physical) {
    if (a < 0x40000 || a >= 0x41000) return 0;
    *physical = 0x7000 + (a - 0x40000);
    return n < 0x41000 - a ? n : 0x41000 - a;
}
static uint8_t *region_data;
static uint64_t region_size, region_gathered;
static const uint64_t region_address = 0x100000000ull;
uint64_t nvn_sparse_copy(const void *pool, void *dst, uint64_t a, uint64_t n) {
    if (count_scratch) {
        assert(a >= region_address && n <= region_size && a - region_address <= region_size - n);
        region_gathered += n;
        if (region_data) memcpy(dst, region_data + (a - region_address), n);
        else { assert(a - region_address >= region_size / 68 * 67); memset(dst, 0x49, n); }
        return 0;
    }
    assert(pages.im);
    uint64_t off = a - (uintptr_t)pages.im->mem;
    assert(off + n <= pages.im->L.size);
    memcpy(dst, (const void *)(uintptr_t)a, n);
    return pages.holes;
}
uint64_t nvn_sparse_copy_tiles(const void *pool, void *dst, uint64_t a, uint64_t n, uint8_t *tiles) {
    assert(n == 4*TILE && a == (uintptr_t)pages.im->mem);
    for (unsigned i = 0; i < 4; i++) tiles[i] = (pages.present[0] >> i) & 1;
    return nvn_sparse_copy(pool, dst, a, n);
}
uint64_t nvn_sparse_gen(void) { return pages.im ? pages.gen + pages.other : generation; }
int nvn_sparse_mapped(const void *pool, uint64_t a, uint64_t n) {
    if (inspect_views) return view_mapped(pool, a, n);
    vka_img *im = pages.im;
    assert(im);
    if (pages.scenario != LAYER_VIEWS) return 1;
    uint64_t offset = a - (uintptr_t)im->mem;
    unsigned layer = offset / im->L.layer_size;
    assert(layer < 2);
    if (!offset) pages.checks++;
    for (unsigned level = 0; level < im->d.levels; level++) {
        if (offset % im->L.layer_size == nvn_tex_level_offset(&im->d, level))
            return (pages.present[layer] >> level) & 1;
    }
    abort();
}
int nvn_sparse_protect_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen) {
    assert(pages.im);
    pages.protects++;
    return !pages.remote && pages.gen > gen;
}
int nvn_sparse_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen, uint64_t stamp) {
    assert(pages.im);
    pages.visited++;
    if (pages.scenario <= WRITE_TEXELS && a == (uintptr_t)pages.im->mem + TILE) return 0;
    return pages.gen > gen || generation > stamp;
}
static int begin_sparse_upload(void) {
    pages.count++;
    fail_rows = pages.fail == ROWS_FAIL && pages.count == pages.at;
    if (pages.fail == WRITE_DURING_COPY && pages.count == 1) pages.gen++;
    return pages.fail != STAGE_OOM || pages.count != pages.at;
}
