#define DM_VK_GEOM_TRIAL 1
#define DM_VK_SPARSE_GEOMETRY 1
#include "fixture.h"
#undef DM_GAME_APP_POOL
#define DM_GAME_APP_POOL (1ull << 30)
#include "hle_nvnstate.c"
#include "hle_nvncmd.c"
#include "hle_nvntex.c"
#include "gpu/nvn_sparse.c"
#include "gpu/nvn_pools.c"

int g_log;
uint64_t vka_frame(void) { return 0; }
void mtl_pool_add(const void *p, uint64_t n) {}
void mtl_pool_del(const void *p) {}
void vka_pool_need_virtual(const void *p, uint64_t n, const char *why) { mtl_pool_need(p, n, why); }
void vka_pool_need_soon(const void *p, uint64_t n, const char *why) { mtl_pool_need(p, n, why); }
static pool_t *observed;
static uint8_t *expected;
static void check_published(void) {
    // The first callback after the mapping lock is released can already see the pool.
    if (observed) assert(observed->mem == expected);
}

void pc_use(const pool_t *pool, int kind, int64_t off, uint64_t n) { check_published(); }
static uint8_t mem[65536] __attribute__((aligned(16384)));
static uint8_t placed[16];   // one per physical page
static int asks;
void mtl_pool_need(const void *p, uint64_t n, const char *why) {
    if ((const uint8_t *)p < mem || (const uint8_t *)p >= mem + sizeof mem) return;   // a virtual address: no pool there
    asks++;
    for (uint64_t o = (uint64_t)((const uint8_t *)p - mem), e = o + n; o < e; o += 4096) placed[o >> 12] = 1;
}
static void expect(const char *want) { for (int i = 0; i < 16; i++) assert(placed[i] == (want[i] == '1')); }
static void buffers(void) {
    pool_t physical = {.mem=mem, .size=sizeof mem}, pool = {.flags=0x200, .size=sizeof mem};
    pool.mem = vpool_reserve(&pool);
    // The game makes a buffer and takes its address before it maps any page.
    buf_builder_t build = {.pool=&pool, .off=0x4000, .size=0x4000};
    NVNbuffer first, second;
    assert(h_nvnBufferInitialize(&first, (void *)&build));
    uintptr_t address = h_nvnBufferGetAddress(&first);
    assert(address == (uintptr_t)pool.mem + 0x4000);
    expect("0000000000000000");
    // One batch: a texture's pages at 0, the buffer's at 0x4000, other pages at 0x8000.
    map_req map[] = {{(void *)&physical, 0x8000, 0, 0x4000, 0, 0}, {(void *)&physical, 0, 0x4000, 0x4000, 0, 0}, {(void *)&physical, 0x4000, 0x8000, 0x4000, 0, 0}};
    assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 3, (const void *)map));
    assert(h_nvnBufferGetAddress(&first) == address);
    expect("1111000000000000");   // the buffer's pages, and no texture page
    // A buffer made over pages that are mapped already.
    build.off = 0x8000; build.size = 0x2000;
    assert(h_nvnBufferInitialize(&second, (void *)&build));
    expect("1111110000000000");
    // Games move a buffer by writing its offset (issue #723).
    ((buf_t *)&second)->off = 0xa000;
    assert(h_nvnBufferGetAddress(&second) == (uintptr_t)pool.mem + 0xa000);
    expect("1111111100000000");
    // New backing for the first buffer is placed as it is mapped.
    map[1].poff = 0xc000;
    assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)(map + 1)));
    expect("1111111100001111");
    // Asking again costs nothing until a pool goes away. (Once first: the other buffer may have taken this one's slot of the cache, by its address)
    h_nvnBufferGetAddress(&first);
    int before = asks;
    for (int i = 0; i < 100; i++) h_nvnBufferGetAddress(&first);
    assert(asks == before);
    nvn_plfin++;
    h_nvnBufferGetAddress(&first);
    assert(asks > before);
    vpool_release(&pool);
    // A pool mapped whole before any address was taken keeps the direct alias.
    pool = (pool_t){.flags=0x200, .size=sizeof mem};
    pool.mem = vpool_reserve(&pool);
    build.off = 0;
    assert(h_nvnBufferInitialize(&first, (void *)&build));
    map_req whole = {(void *)&physical, 0, 0, sizeof mem, 0, 0};
    assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)&whole));
    assert(!pool.vp && h_nvnBufferGetAddress(&first) == (uintptr_t)mem);
    free(g_vp);
}

static void capture(tex_t *out, const tex_t *source) {
    NVNtexture texture = {0};
    tex_builder_t builder = {.pool=source->pool, .off=source->off, .storage_extended=source->storage_extended,
        .d={.target=NVN_TEXTURE_TARGET_2D, .format=NVN_FORMAT_RGBA8, .width=4, .height=4, .depth=1, .levels=1}};
    assert(h_nvnTextureInitialize(&texture, (const void *)&builder));
    *out = *TX(&texture);
}
static void textures(void) {
    _Alignas(16384) uint8_t mem[65536] = {0};
    mem[4096] = 73; mem[0] = 29;
    pool_t physical = {.mem=mem, .size=sizeof mem};
    pool_t pool = {.flags=0x200, .size=sizeof mem};
    map_req map = {(void *)&physical, 0, 0, sizeof mem, 0, 0};
    pool.mem = vpool_reserve(&pool);
    observed = &pool; expected = mem;
    assert(pool.mem && h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)&map));
    observed = NULL;
    tex_t t = {.pool=&pool, .off=4096};
    capture(&t, &t);
    assert(!pool.vp && t.mem == mem + 4096);   // map first keeps the direct alias

    pool.mem = vpool_reserve(&pool);
    assert(pool.mem);
    tex_t builder = {.pool=&pool, .off=4096, .storage_extended=1};
    capture(&t, &builder);
    builder.storage_extended = 0;
    tex_t saved = t;
    assert(saved.storage_extended == 1);
    uintptr_t a = (uintptr_t)saved.mem;
    assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)&map));
    assert(a == h_nvnTextureGetTextureAddress((const void *)&t));
    assert(pool.vp && !pool.vp->buffer_pages);
    uint8_t value;
    assert(!nvn_sparse_copy(saved.pool, &value, a, 1) && value == 73);
    map = (map_req){(void *)&physical, 0, 4096, 4096, 0, 0};
    assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)&map));
    assert(!nvn_sparse_copy(saved.pool, &value, a, 1) && value == 29);
    map.phys = NULL;
    assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)&map));
    assert(nvn_sparse_copy(saved.pool, &value, a, 1) == 1 && value == 0);
    vpool_release(&pool);
    assert(!g_nvp);
    // A rejected whole mapping must keep the reservation intact for the next request.
    pool.mem = vpool_reserve(&pool);
    uint8_t *reservation = pool.mem;
    map = (map_req){(void *)&physical, 4096, 0, sizeof mem, 0, 0};
    assert(reservation && !h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)&map));
    assert(pool.vp && pool.mem == reservation);
    map.poff = 0;
    assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)&map));
    assert(!nvn_sparse_copy(&pool, &value, (uintptr_t)reservation, 1) && value == 29);
    vpool_release(&pool);
    // The first item spans the pool. A later item can still punch a hole or replace a page.
    _Alignas(16384) uint8_t b[4096], out[12288];
    memset(b, 0xbb, sizeof b);
    memset(mem, 0xaa, sizeof mem);
    pool_t other = {.mem=b, .size=sizeof b};
    for (int test = 0; test < 2; ++test) {
        pool.mem = vpool_reserve(&pool);
        assert(pool.mem);
        reservation = pool.mem;
        map_req seq[] = {{(void *)&physical, 0, 0, sizeof mem, 0, 0}, {test == 1 ? (void *)&other : NULL, 0, 4096, 4096, 0, 0}};
        assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 2, (const void *)seq));
        assert(pool.vp && pool.mem == reservation);
        for (int rebind = 0; rebind < 2; ++rebind) {
            int backed = test == 1 || rebind;
            if (rebind) {
                seq[1].phys = (void *)&other;
                assert(h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)(seq + 1)));
            }
            memset(out, 0xcc, sizeof out);
            assert(nvn_sparse_copy(&pool, out, (uintptr_t)reservation, sizeof out) == (backed ? 0 : 4096));
            for (int i = 0; i < sizeof out; ++i) {
                assert(out[i] == (i / 4096 == 1 ? (backed ? 0xbb : 0) : 0xaa));
                assert(mem[i] == 0xaa);
            }
        }
        vpool_release(&pool);
        assert(!g_nvp);
    }
    // A redundant subrange points at the same pages and can keep the direct alias.
    pool.mem = vpool_reserve(&pool);
    map_req same[] = {{(void *)&physical, 0, 0, sizeof mem, 0, 0}, {(void *)&physical, 4096, 4096, 4096, 0, 0}};
    assert(pool.mem && h_nvnMemoryPoolMapVirtual((void *)&pool, 2, (const void *)same));
    assert(!pool.vp && pool.mem == mem);
    // Moving the same pool's pages to a different offset needs the page table.
    pool.mem = vpool_reserve(&pool);
    same[1].poff = 0;
    mem[0] = 17;
    assert(pool.mem && h_nvnMemoryPoolMapVirtual((void *)&pool, 2, (const void *)same));
    assert(pool.vp && !nvn_sparse_copy(&pool, &value, (uintptr_t)pool.mem + 4096, 1) && value == 17);
    same[1].size = UINT64_MAX - 4095;
    assert(!h_nvnMemoryPoolMapVirtual((void *)&pool, 1, (const void *)(same + 1)));
    assert(!nvn_sparse_copy(&pool, &value, (uintptr_t)pool.mem + 4096, 1) && value == 17);
    vpool_release(&pool);
    free(g_vp);
}

int main(int argc, char **argv) {
    if (argc > 1) textures();
    else buffers();
}

_Atomic int g_latepool_n;
_Atomic uint64_t nvn_serial;
void late_use(uint64_t a, uint64_t n) { abort(); }
void shp_bind_slow(int k, uint64_t a, uint64_t n) { abort(); }
int shp_use(int k, uint64_t a, uint64_t n, uint64_t *lo, uint64_t *bytes) { return 0; }
void dm_backtrace(uint64_t fp) { abort(); }
int vka_ind_watch(void) { return 0; }
void mtl_tex_init(const tex_t *t) {}
void mtl_tex_cpu_written(const tex_t *t) { abort(); }
void mtl_tex_release(tex_t *t) { abort(); }
