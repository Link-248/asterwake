#include "fixture.h"
#include <unistd.h>
#include <sched.h>
#include "vulkan/vka_imgmem.c"
#include "vulkan/vka_hostmem.c"

#define MB (1ull << 20)
static uint64_t avail_mb = 8192, skip_ns;
static _Atomic int fail, made, mine, live, allocating;
static int accept_anon, fail_once;
static VkResult next_error;
static pthread_t self;
uint64_t vka_mem_total(void) { return 16ull << 30; }
uint64_t vka_scratch_bytes(uint32_t *blocks) { assert(!blocks); return MB/2; }
uint64_t vka_mem_placed_nolock(void) { return 7*MB; }
uint64_t vks_bytes_nolock(void) { return 64*MB; }
void vka_ram_now(uint64_t *t, uint64_t *a) { *t = 16ull << 30; *a = avail_mb << 20; }
static int loading;
int vka_load_staging(void) { return loading; }
uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ull + t.tv_nsec + skip_ns;
}
static _Atomic int press_on_free;
static void release(VkDevice dev, VkDeviceMemory dm, const VkAllocationCallbacks *a) {
    live--;
    // Inject a pressure request while the worker is in the driver, outside g_imu.
    if (atomic_exchange(&press_on_free, 0)) {
        assert(!pthread_equal(self, pthread_self()));
        spare_schedule(1);
        spare_schedule(0);   // a routine sweep must not undo the request
    }
}
static VkResult allocate(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    if (next_error) { VkResult r = next_error; next_error = VK_SUCCESS; return r; }
    for (const VkBaseInStructure *p = ai->pNext; p; p = p->pNext) {
        if (p->sType != VKA_ANON_HINT) continue;
        const vka_anon_hint *hint = (const vka_anon_hint *)p;
        assert(!*hint->made);
        if (accept_anon) *hint->made = 1;
        if (fail_once) { fail_once = accept_anon = 0; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    }
    allocating = 1;
    usleep(20000);
    if (fail) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    live++;
    mine += pthread_equal(self, pthread_self()) != 0;
    *m = (VkDeviceMemory)(uintptr_t)++made;
    return VK_SUCCESS;
}
static VkResult bind_image(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) { return VK_SUCCESS; }
static vka_imem first;
static int retire_first;
static VkResult reject_shared(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) {
    assert(m == first.dm && Z.n == 1 && Z.e[0].refs == 2);
    // Completion can release the old image while the new binding is in the driver.
    if (retire_first) vka_imem_free(&first);
    assert(live == 1);
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}
static void zero_bind(void) {
    VkMemoryRequirements mr = {.size = 8 * MB, .alignment = 4096};
    int fresh, key = 1;
    VkImage a = (VkImage)(uintptr_t)1, b = (VkImage)(uintptr_t)2;
    vk.vkGetImageMemoryRequirements2 = NULL;
    assert(!vka_imem_bind_zero(a, 0, &mr, &key, sizeof key, &first, &fresh) && fresh);
    vk.vkBindImageMemory = reject_shared;
    vka_imem next;
    assert(vka_imem_bind_zero(b, 0, &mr, &key, sizeof key, &next, &fresh) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(!fresh && !next.dm && live == 1 && Z.n == 1 && Z.e[0].refs == 1);
    retire_first = 1;
    assert(vka_imem_bind_zero(b, 0, &mr, &key, sizeof key, &next, &fresh) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(!fresh && !next.dm && !first.dm && !Z.n);
    assert(made == 1 && live == 1 && vka_imem_spare_bytes());   // a spare now, held by no image
    spare_free(SPARE_PRESSURE); assert(!live);
}
static void requirements(VkDevice d, const VkImageMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *r) {
    VkMemoryDedicatedRequirements *req = r->pNext;
    assert(req && req->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
    req->requiresDedicatedAllocation = info->image != VK_NULL_HANDLE;
}
static void settle(void) {
    pthread_mutex_lock(&g_imu);
    while (g_making) pthread_cond_wait(&g_rdcv, &g_imu);
    pthread_mutex_unlock(&g_imu);
}

static vka_imem blocks_image(void) {   // a quarter of a block
    vka_imem m; VkMemoryRequirements mr = {.size = 1 << 20, .alignment = 4096};
    assert(!vka_imem_bind_kind(VK_NULL_HANDLE, 0, &mr, 0, &m)); return m;
}
static void blocks(void) {
    vka_imem m[16];
    m[0] = blocks_image(); assert(mine == 1); settle(); assert(made == 2 && S.blocks == 2 && S.ahead == 1);
    for (int i = 1; i < 16; i++) m[i] = blocks_image();   // faster than the helper: waits for it, never allocates beside it
    settle(); assert(mine == 1 && made == 5 && S.blocks == 5 && live == 5);
    // Short of memory: the empty block goes, and the next need is met here until the pause is over
    pthread_mutex_lock(&g_imu); int held = ready_held(); pthread_mutex_unlock(&g_imu);
    assert(held && ready_drop() == 1 && S.blocks == 4 && live == 4 && !ready_drop());
    vka_imem x = blocks_image(); settle(); assert(mine == 2 && made == 6);
    skip_ns = READY_PAUSE_NS; vka_imem y = blocks_image(); settle(); assert(mine == 2 && made == 7);
    // A failed helper pauses too
    pthread_mutex_lock(&g_imu); ready_held(); pthread_mutex_unlock(&g_imu); ready_drop();
    skip_ns *= 2; fail = 1; vka_imem z = blocks_image(); settle(); assert(made == 7 && g_ready_after > now_ns()); fail = 0;
    vka_imem_free(&x); vka_imem_free(&y); vka_imem_free(&z);
    for (int i = 0; i < 16; i++) vka_imem_free(&m[i]);
    assert(!S.runs && S.blocks == 1 && live == 1);   // one empty block stays, as without the helper
    // Off: as before
    skip_ns *= 2; set_number("DM_VK_IMGMEM_READY", 0); for (int i = 0; i < 5; i++) m[i] = blocks_image();
    settle(); assert(mine == 3 && S.blocks == 2);
    pthread_mutex_lock(&g_imu); held = ready_held(); pthread_mutex_unlock(&g_imu); assert(!held);
    for (int i = 0; i < 5; i++) vka_imem_free(&m[i]);
    set_number("DM_VK_IMGMEM_READY", 1); ready_drop(); assert(!live && !S.blocks);
}

static vka_imem holes_image(uint64_t size, VkImage img) {
    vka_imem m; VkMemoryRequirements mr = {.size = size, .alignment = 4096};
    assert(!vka_imem_bind_kind(img, 0, &mr, 0, &m) && m.size >= size && !(m.off % 4096)); return m;
}
static void spare_pressure(void) {
    for (int pressure = 0; pressure <= 1; pressure++) {
        vka_imem old = holes_image(256 * MB, VK_NULL_HANDLE);
        vka_imem_free(&old);
        skip_ns += 31000000000ull;
        vka_imem fresh = holes_image(16 * MB, VK_NULL_HANDLE);
        vka_imem_free(&fresh);
        assert(live == 2 && vka_imem_spare_bytes() == 272 * MB);
        press_on_free = pressure;
        spare_schedule(0);
        uint64_t end = now_ns() + 3000000000ull;
        while (atomic_load(&g_sp_freeing)) { assert(now_ns() < end); sched_yield(); }
        assert(!press_on_free);
        assert(live == !pressure);
        assert(vka_imem_spare_bytes() == (pressure ? 0 : 16 * MB));
        spare_free(SPARE_PRESSURE);
    }
}
static void allocation_pressure(void) {
    set_number("DM_VK_RAM_SAVER", 1);
    vka_imem x = blocks_image(), y, z;
    VkMemoryRequirements mr = {.size = MB, .alignment = 4096};
    assert(!vka_imem_bind(VK_NULL_HANDLE, 1, &mr, &y) && y.blk);
    vka_imem_free(&y);
    // Routine trimming retains the empty block for type 1. Type 0 still has an image.
    assert(!spare_free(SPARE_PRESSURE) && live == 2 && S.blocks == 2 && S.runs == 1);
    VkImage img = (VkImage)(uintptr_t)1;
    next_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(!vka_imem_bind(img, 0, &mr, &z));
    assert(live == 2 && S.blocks == 1 && S.freed == 1 && S.runs == 1 && x.blk == g_blocks[0]);
    vka_imem_free(&z); vka_imem_free(&x);
    next_error = VK_ERROR_DEVICE_LOST;
    assert(vka_imem_bind(img, 0, &mr, &z) == VK_ERROR_DEVICE_LOST && live == 1);
    next_error = VK_ERROR_OUT_OF_HOST_MEMORY;
    assert(!vka_imem_bind(img, 0, &mr, &z) && !S.blocks && live == 1);
    vka_imem_free(&z);
    next_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(vka_imem_bind(img, 0, &mr, &z) == VK_ERROR_OUT_OF_DEVICE_MEMORY && !live);
}
static void memory_owners(void) {
    char line[192];
    nxhost_vk_memory_owners(line, sizeof line);
    assert(!g_block);   // the launcher's first sample precedes device selection
    assert(!strcmp(line, " vkMiB placed=7 scratch=<1 tiles=64 cache=0 holes=0 spare=0"));
    vka_imem spare = holes_image(12*MB, VK_NULL_HANDLE);
    vka_imem image = blocks_image();
    vka_imem_free(&spare);
    nxhost_vk_memory_owners(line, sizeof line);
    assert(!strcmp(line, " vkMiB placed=7 scratch=<1 tiles=64 cache=76 holes=63 spare=12"));
    pthread_mutex_lock(&g_imu);
    nxhost_vk_memory_owners(line, sizeof line);
    pthread_mutex_unlock(&g_imu);
    assert(!strcmp(line, " vkMiB placed=7 scratch=<1 tiles=64 cache=? holes=? spare=?"));
    vka_imem_free(&image);
}
static void mixed(void) {
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP;
    set_number("DM_VK_IMG_ANON", 1);
    vka_hostmem_install();
    accept_anon = 1;
    VkImage img = (VkImage)(uintptr_t)1;
    vka_imem a = holes_image(100 * MB, img);
    assert(vka_imem_own_bytes() == 100 * MB);
    accept_anon = 0;
    vka_imem b = holes_image(300 * MB, img);
    uint64_t slack;
    assert(vka_imem_cache_bytes(&slack, NULL) == 400 * MB);
    int64_t anon = 0;
    assert(nxhost_vk_allocated_bytes(&anon) == 400 * MB && anon == 100 * MB);
    assert(vka_imem_own_bytes() == 100 * MB);
    pthread_mutex_lock(&g_dmu);
    assert(nxhost_vk_allocated_bytes(&anon) == -1 && anon == -1);
    pthread_mutex_unlock(&g_dmu);
    vka_imem_free(&a);
    assert(nxhost_vk_allocated_bytes(&anon) == 300 * MB && anon == 0 && !vka_imem_own_bytes());
    vka_imem_free(&b);
    assert(!live && !nxhost_vk_allocated_bytes(&anon) && anon == 0);
    // The handle keeps its backing while spare and when taken again.
    accept_anon = 1;
    vka_imem p = holes_image(12 * MB, VK_NULL_HANDLE);
    vka_imem_free(&p);
    assert(live == 1 && vka_imem_own_bytes() == 12 * MB);
    accept_anon = 0;
    p = holes_image(12 * MB, VK_NULL_HANDLE);
    assert(live == 1 && made == 3 && vka_imem_own_bytes() == 12 * MB);
    vka_imem_free(&p);
    // The first attempt writes the hint but fails. The retry releases the spare and ignores the hint.
    accept_anon = fail_once = 1;
    vka_imem c = holes_image(100 * MB, img);
    assert(!fail_once && live == 1 && nxhost_vk_allocated_bytes(&anon) == 100 * MB && anon == 0 && !vka_imem_own_bytes());
    vka_imem_free(&c);
    assert(!live && !nxhost_vk_allocated_bytes(&anon) && anon == 0);
}
static void holes(void) {
    vka_imem a = holes_image(12 * MB, VK_NULL_HANDLE); assert(!a.blk && made == 1);           // no block there: an allocation of its own, and none is made for it
    vka_imem s = holes_image(MB, VK_NULL_HANDLE); assert(s.blk && made == 2);
    vka_imem b = holes_image(12 * MB, VK_NULL_HANDLE), c = holes_image(16 * MB, VK_NULL_HANDLE);
    assert(b.blk == s.blk && c.blk == s.blk && made == 2 && S.holes == 2);              // free space of the block, no allocation
    assert(b.off >= MB && (c.off >= b.off + 12 * MB || b.off >= c.off + 16 * MB));      // beside the others
    vka_imem d = holes_image(17 * MB, VK_NULL_HANDLE), e = holes_image(12 * MB, (VkImage)(uintptr_t)1);
    assert(!d.blk && !e.blk && made == 4);                                              // over a quarter of a block; one the driver wants alone
    set_number("DM_VK_IMGMEM_HOLE_MB", 0); vka_imem f = holes_image(8 * MB, VK_NULL_HANDLE); assert(!f.blk && made == 5); set_number("DM_VK_IMGMEM_HOLE_MB", 16);
    vka_imem_free(&f); vka_imem g = holes_image(8 * MB, VK_NULL_HANDLE); assert(!g.blk && made == 5);   // a spare of its size goes first
    vka_imem h = holes_image(16 * MB, VK_NULL_HANDLE); assert(h.blk && made == 5);
    vka_imem i = holes_image(16 * MB, VK_NULL_HANDLE); assert(i.blk && made == 5);
    vka_imem j = holes_image(16 * MB, VK_NULL_HANDLE); assert(!j.blk && made == 6 && S.blocks == 1);    // the block is full
    vka_imem_free(&b); vka_imem k = holes_image(10 * MB, VK_NULL_HANDLE); assert(k.blk && made == 6);   // its space again
    vka_imem *all[] = {&a, &s, &c, &d, &e, &g, &h, &i, &j, &k};
    for (unsigned n = 0; n < sizeof all / sizeof *all; n++) vka_imem_free(all[n]);
    assert(!S.runs && !S.run_bytes && !S.ded && S.blocks == 1);
    spare_free(SPARE_PRESSURE); assert(live == 1);                                                   // the one empty block
}

// A game that changes its scene size makes its targets again each time: a new image is bound to shared zeroed memory, takes memory of its own at its first write, and both come back
static vka_imem zero_image(uint32_t key, uint64_t size) {
    vka_imem m; int fresh; VkMemoryRequirements mr = {.size = size, .alignment = 4096};
    assert(!vka_imem_bind_zero(VK_NULL_HANDLE, 0, &mr, &key, sizeof key, &m, &fresh) && m.z && m.size >= size); return m;
}
static void zeros(void) {
    vka_imem held[2] = {{0}}; int first = 0;
    for (uint32_t n = 0; n < 20; n++) {   // one target always 25 MiB, one that follows the scene in small steps
        uint64_t size[2] = {25 * MB, 17 * MB - n % 4 * (MB / 8)};
        for (int i = 0; i < 2; i++) {
            vka_imem z = zero_image(i ? 100 + n % 4 : 1, size[i]), o = holes_image(size[i], VK_NULL_HANDLE);
            assert(z.dm != o.dm);
            vka_imem_free(&z); vka_imem_free(&held[i]); held[i] = o;
        }
        if (n == 7) first = made;
    }
    assert(made == first && !vka_imem_zbytes());   // no new allocation once every size has come twice
    vka_imem_free(&held[0]); vka_imem_free(&held[1]);
    assert(!S.ded && !S.ded_bytes && vka_imem_spare_bytes() <= 96 * MB);
    spare_free(SPARE_PRESSURE); assert(!live && !vka_imem_spare_bytes());
    // shared by two images: a spare only once both are gone, and then counted at its whole size by a smaller image
    vka_imem a = zero_image(7, 40 * MB), b = zero_image(7, 40 * MB); assert(a.dm == b.dm && live == 1);
    vka_imem_free(&a); vka_imem c = holes_image(40 * MB, VK_NULL_HANDLE); assert(c.dm != b.dm && live == 2);
    VkDeviceMemory dm = b.dm; vka_imem_free(&b); a = zero_image(8, 38 * MB);
    assert(a.dm == dm && a.size == 40 * MB && vka_imem_zbytes() == 40 * MB && live == 2);
    vka_imem_free(&a); vka_imem_free(&c);
    skip_ns = 11000000000ull; spare_free(SPARE_AGE); assert(!live);
    a = zero_image(9, 341 * MB); vka_imem_free(&a); assert(!live);   // over what the large list keeps
}

static const VkMemoryRequirements BIG = {.size = 189 * MB, .alignment = 4096};
static vka_imem ahead_image(uint64_t serial, VkImage img) { vka_imem m; vka_imem_ahead_for = serial; assert(!vka_imem_bind_kind(img, 0, &BIG, 0, &m) && m.size == BIG.size && !m.blk); return m; }
static void *helper(void *a) { while (vka_imem_ahead_make()) {} return a; }
static void ahead(void) {
    pthread_t th; vka_imem m[4];
    // two textures made ready before their draws: the recording thread asks for no memory
    vka_imem_ahead_want(1, VK_NULL_HANDLE, 0, &BIG); vka_imem_ahead_want(2, VK_NULL_HANDLE, 0, &BIG); vka_imem_ahead_want(3, (VkImage)(uintptr_t)1, 0, &BIG);
    assert(g_ba.n == 2 && !made);                                                       // (the driver wants the third one's memory named after its image)
    uint64_t slack, spares;
    assert(!vka_imem_cache_bytes(&slack, &spares) && !slack && !spares && !vka_imem_allocations());
    pthread_create(&th, NULL, helper, NULL); pthread_join(th, NULL);
    assert(vka_imem_cache_bytes(&slack, &spares) == 2 * BIG.size && slack == spares && spares == 2 * BIG.size);
    assert(vka_imem_spare_bytes() == spares && vka_imem_allocations() == 2);
    m[1] = ahead_image(2, VK_NULL_HANDLE); m[0] = ahead_image(1, VK_NULL_HANDLE); assert(made == 2 && !mine && !g_ba.n && S.ded == 2 && m[0].dm != m[1].dm);
    assert(vka_imem_cache_bytes(&slack, &spares) == 2 * BIG.size && !slack && !spares && vka_imem_allocations() == 2);
    // drawn while the helper is at it: the memory in work is waited for, and none is asked for twice
    vka_imem_ahead_want(4, VK_NULL_HANDLE, 0, &BIG); allocating = 0;
    assert(!pthread_create(&th, NULL, helper, NULL));
    while (!allocating) sched_yield();
    m[2] = ahead_image(4, VK_NULL_HANDLE); pthread_join(th, NULL); assert(made == 3 && !mine && !g_ba.n);
    m[3] = ahead_image(3, (VkImage)(uintptr_t)1); assert(made == 4 && mine == 1);
    for (int i = 0; i < 4; i++) vka_imem_free(&m[i]);
    spare_free(SPARE_PRESSURE); assert(!live && !S.ded && !S.ded_bytes);
    // never drawn: given back with its texture, after a minute, or when memory runs short
    vka_imem_ahead_want(5, VK_NULL_HANDLE, 0, &BIG); vka_imem_ahead_want(6, VK_NULL_HANDLE, 0, &BIG); vka_imem_ahead_want(7, VK_NULL_HANDLE, 0, &BIG); helper(NULL); assert(live == 3);
    vka_imem_ahead_gone(5); assert(live == 2 && vka_imem_ahead_age() == 2);
    skip_ns = BA_AGE_NS; assert(!vka_imem_ahead_age() && !live);
    vka_imem_ahead_want(8, VK_NULL_HANDLE, 0, &BIG); helper(NULL); assert(live == 1); spare_free(SPARE_PRESSURE); assert(!live && !g_ba.n);
    // too little memory left, or none to be had: nothing is kept, and the draw asks itself
    int n = made; avail_mb = 2100; vka_imem_ahead_want(9, VK_NULL_HANDLE, 0, &BIG); helper(NULL); assert(made == n && !g_ba.n); avail_mb = 8192;
    fail = 1; vka_imem_ahead_want(10, VK_NULL_HANDLE, 0, &BIG); helper(NULL); assert(made == n && !g_ba.n && !live); fail = 0;
    m[0] = ahead_image(10, VK_NULL_HANDLE); assert(live == 1); vka_imem_free(&m[0]); spare_free(SPARE_PRESSURE); assert(!live);
}

static iblock *block(void) {
    iblock *b = calloc(1, sizeof *b);
    assert(b);
    live++;
    b->dm = (VkDeviceMemory)b; b->next = g_blocks[0]; g_blocks[0] = b; S.blocks++;
    assert(vke_init(&b->free, 16)); return b;
}
static vka_imem run(iblock *b, int n, int align) {
    VkMemoryRequirements mr = {.size = n * UNIT}; vka_imem m = {0};
    assert(take(b, 0, n, align, &mr, &m)); return m;
}
static void load_fit(void) {
    unsetenv("DM_VK_IMGMEM_BLOCK_MB");
    loading = 1;
    set_number("DM_VK_RAM_SAVER", 1);
    assert(spare_age(&g_sps, 0) == 10000000000ull);
    set_number("DM_VK_RAM_SAVER", 2);
    assert(!spare_age(&g_sps, 0));
    loading = 0;
    assert(spare_age(&g_sps, 0) == 10000000000ull);
    V.props.limits.maxMemoryAllocationCount = UINT32_MAX;
    assert(BLOCK == 4ull << 20);
    set_number("DM_VK_RAM_SAVER", 0);
    assert(BLOCK == 4ull << 20);   // a live change must leave the existing unit counts alone
    iblock edge = {0};
    assert(vke_init(&edge.free, BLOCK / UNIT));
    vka_imem body = run(&edge, BLOCK / UNIT - 16, 16);
    vka_imem tail = run(&edge, 16, 16), over;
    assert(tail.off + tail.size == BLOCK && tail.off % 4096 == 0);
    assert(!take(&edge, 0, 1, 1, &(VkMemoryRequirements){.size = UNIT}, &over));
    assert(!give_run(&body) && !give_run(&tail) && vke_empty(&edge.free) && !S.runs);
    vke_fini(&edge.free);
    iblock *a = block(), *b = block();
    vka_imem x = run(a, 4, 1), y = run(a, 2, 4), dst[2] = {0};
    vka_imem p = run(b, 6, 1), q = run(b, 1, 1), r = run(b, 2, 1);
    const vka_imem *src[] = {&x, &y};
    // Seven free units, six needed, but alignment pushes the second past the end.
    assert(!vka_imem_plan(src, dst, 2));
    assert(!a->draining && b->free.used == 9 && S.runs == 5 && S.req_bytes == 15 * UNIT);
    assert(vka_imem_plan(src, dst, 2) == -1);
    vka_imem_free(&r);
    assert(vka_imem_plan(src, dst, 2) == 1 && dst[1].off == 12 * UNIT);
    vka_imem_finish(&x, dst, 2, 0);  // e.g. failed view creation
    assert(!a->draining && b->free.used == 7 && vka_imem_plan(src, dst, 2) == -1);
    vka_imem_free(&q);
    assert(vka_imem_plan(src, dst, 2) == 1);
    vka_imem_finish(&x, dst, 2, 1);
    vka_imem_free(&x); assert(avoided(a));
    vka_imem_free(&y); assert(!avoided(a) && S.blocks == 2);
    VkMemoryRequirements mr = {.size = 5 * UNIT};
    assert(place(NULL, 0, 0, 5, 1, &mr, &x) && x.blk == a);
    vka_imem_free(&x); vka_imem_free(&p); vka_imem_free(&dst[0]); vka_imem_free(&dst[1]);
    assert(S.blocks == 1 && S.freed == 1 && !S.runs);
    assert(S.returned == 4ull << 20);
    // The first move left the spare. With that spare present, a second
    // source is returned, but only when its last old image retires.
    assert(!S.packed);
    iblock *c = block(), *d = block();
    x = run(c, 1, 1); y = run(c, 1, 1); p = run(d, 12, 1);
    assert(vka_imem_plan(src, dst, 2) == 1);
    vka_imem_finish(&x, dst, 2, VKA_PACK_LOAD);
    uint64_t packed;
    vka_imem_free(&x); assert(vka_imem_returns(&packed, NULL) == BLOCK && !packed);
    vka_imem_free(&y); assert(vka_imem_returns(&packed, NULL) == 2 * BLOCK && packed == BLOCK);
    vka_imem_free(&p); vka_imem_free(&dst[0]); vka_imem_free(&dst[1]);
    assert(S.blocks == 1 && !S.runs && S.packed == BLOCK);
    set_number("DM_VK_IMGMEM_READY", 1);
    assert(ready_drop() == 1 && !live);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    V.max_alloc = 1ull << 32;
    self = pthread_self();
    vk.vkAllocateMemory = allocate;
    vk.vkFreeMemory = release;
    vk.vkBindImageMemory = bind_image;
    vk.vkGetImageMemoryRequirements2 = requirements;
    set_number("DM_VK_IMGMEM_HOLE_MB", 16);
    set_number("DM_VK_IMGMEM_BLOCK_MB", !strcmp(argv[1], "blocks") ? 4 : 64);
    set_number("DM_VK_IMGMEM_READY", !strcmp(argv[1], "blocks"));
    if (!strcmp(argv[1], "blocks")) blocks();
    else if (!strcmp(argv[1], "zero_bind")) zero_bind();
    else if (!strcmp(argv[1], "holes")) holes();
    else if (!strcmp(argv[1], "zeros")) zeros();
    else if (!strcmp(argv[1], "ahead")) ahead();
    else if (!strcmp(argv[1], "mixed")) mixed();
    else if (!strcmp(argv[1], "owners")) memory_owners();
    else if (!strcmp(argv[1], "spare_pressure")) spare_pressure();
    else if (!strcmp(argv[1], "oom")) allocation_pressure();
    else if (!strcmp(argv[1], "load_fit")) load_fit();
    else abort();
}
