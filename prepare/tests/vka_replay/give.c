// Observe copies into the guest and the worker's stage independently.
#include "memory_host.h"
#include <string.h>
#include <pthread.h>
static size_t written, writes, length, copied;
static uint8_t *guest;
static _Alignas(16384) unsigned char arena[65536], stage_bytes[65536];
static int saver, force_sparse, split, retired, fail_bitmap, permissions;
static int waiting, tracked, published, syncs;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static void *record(void *d, const void *s, size_t n) {
    if (guest && (uintptr_t)d - (uintptr_t)guest < length) { written += n; writes++; }
    if ((uintptr_t)d - (uintptr_t)stage_bytes < sizeof stage_bytes) copied += n;
    return memcpy(d, s, n);
}
#define memcpy record
#include "vka_mem_parts.h"
#define calloc(n,s) (fail_bitmap ? NULL : calloc(n,s))
#include "vka_mem.c"
#undef calloc
#undef memcpy

static int wait_pending(pthread_cond_t *cond, pthread_mutex_t *mu) {
    assert(cond == &g_pendcv && mu == &g_pendmu);
    static _Thread_local int counted;
    if (!counted++) { waiting++; pthread_cond_broadcast(&cv); }
    return pthread_cond_wait(cond, mu);
}
static void *publish(void *stage, size_t n, uintptr_t lo) {
    assert(stage == stage_bytes && n == sizeof arena && g_give_visible);
    published++;
    return memcpy((void *)lo, stage, n);
}
#define pthread_cond_wait wait_pending
#define vkfb_mmap(a,n,f,fd,off) memset(stage_bytes, 0, sizeof stage_bytes)
#define vkg_publish publish
#define plat_mem_name_guest(a,n) ((void)0)
#define gettid() getpid()
#include "vka_memgive.c"
#undef pthread_cond_wait
static seg_t seg;
_Atomic int vka_hang_declared;
int vka_worker_cpu_wait(uint64_t f, int how) { abort(); }
void vka_worker_cpu_wait_end(int was) { assert(!was); }
uint64_t vka_done(void) { return 0; }
int nvn_dirty_give_hold(const void *a, size_t n) { return !tracked; }
void nvn_dirty_give_unhold(int u) { assert(u == !tracked); }
void swap_begin(uintptr_t a, uintptr_t b) {}
void swap_end_ok(int ok) { assert(ok); }
void swap_end(void) {}
void prot_warm(uintptr_t a, uintptr_t b) {}
int prot_runs_text(uintptr_t a, uintptr_t b, prun *p, int max) { abort(); }
void sw_hole_check(uintptr_t a, size_t n, int freed, const char *what) {}
long sw_mprotect(uintptr_t a, size_t n, int prot) { permissions++; return 0; }
static void release_memory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    if (!guest) assert(!g_npend && published == 1 && g_placed_bytes == sizeof arena + seg.head);
    retired++;
}
static void unmap(VkDevice d, VkDeviceMemory m) {}
static VkResult placed(VkDevice d, const VkMemoryUnmapInfoKHR *info) { return VK_SUCCESS; }
static void destroy(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) {}
int prot_runs(uintptr_t a, uintptr_t b, prun *p, int max) {
    if (!split) { *p = (prun){a, b, PROT_READ | PROT_WRITE}; return 1; }
    p[0] = (prun){a, a + 2*VKFB_PG, PROT_READ};
    p[1] = (prun){p[0].hi, a + 3*VKFB_PG, PROT_NONE};
    p[2] = (prun){p[1].hi, b, PROT_READ | PROT_WRITE};
    return 3;
}
void *sw_mmap_fixed(uintptr_t a, size_t n) {
    if (!guest) { syncs++; return memset(arena, 0, n); }
    assert((uint8_t *)a == guest && n == length);
    return memset(guest, 0, n);
}
static void check(size_t pages, int dense, int alias) {
    length = pages * VKFB_PG;
    guest = calloc(1, length);
    assert(guest);
    size_t live = 0;
    for (size_t i = 0; i < pages; i++) {
        int data = dense == 1 || (dense == 2 && (i == 0 || i + 1 == pages || (i >= 62 && i < 193)));
        if (data || (split && i == 2)) guest[(i+1)*VKFB_PG-1] = 0x45;
        live += data && !(split && i == 2);
    }
    uint8_t *expected = malloc(length);
    memcpy(expected, guest, length);
    if (split) memset(expected + 2*VKFB_PG, 0, VKFB_PG);
    seg_t seg = {(uintptr_t)guest, (uintptr_t)guest + length, .fd_alias=alias};
    g_placed_bytes = length;
    set_number("DM_VK_RAM_SAVER", saver); set_number("DM_VK_UNPLACE_SPARSE", force_sparse);
    written = writes = retired = permissions = 0;
    unplace_after(&seg, 7, 1, alias);
    assert(retired == 1 && !g_placed_bytes && permissions == 1 + 2*split);
    assert(!memcmp(expected, guest, length));
    assert(written == ((saver || force_sparse) && !fail_bitmap ? live * VKFB_PG : length));
    if (live == pages) assert(writes == 1);
    if (dense == 2 && pages == 257 && (saver || force_sparse)) assert(writes <= 7);
    free(expected);
    free(guest);
}
static void returned_pages(void) {
    for (force_sparse = 0; force_sparse <= 1; force_sparse++)
        for (saver = 0; saver <= 2; saver++)
            for (split = 0; split <= 1; split++)
                for (int d = 0; d <= 2; d++) {
                    check(257, d, 0);
                    check(65, d, 1);
                }
    split = 1;
    saver = 1;
    for (force_sparse = 0; force_sparse <= 1; force_sparse++)
        for (fail_bitmap = 0; fail_bitmap <= 1; fail_bitmap++)
            check(8193, 2, 1);
}
static size_t left, right, extra;
static void *waiter(void *arg) {
    int release = arg != NULL;
    pthread_mutex_lock(&g_pl);
    uintptr_t lo = left ? seg.lo + left : seg.lo - extra;
    uintptr_t hi = right ? seg.hi - right : seg.hi + extra;
    give_map_wait(release ? lo : seg.lo, release ? hi : seg.hi, release);
    pthread_mutex_unlock(&g_pl);
    return NULL;
}
static void test(int level, int alias, int live, int partial, int fence, int release) {
    set_number("DM_VK_RAM_SAVER", level);
    tracked = live;
    left = (partial & 1) ? 16384 : 0;
    right = (partial & 2) ? 16384 : 0;
    extra = (partial & 4) ? 16384 : 0;   // the unmap can cross multiple segments
    waiting = published = retired = syncs = 0;
    copied = 0;
    for (size_t i = 0; i < sizeof arena; i++) arena[i] = 1 + i / VKFB_PG;
    seg = (seg_t){(uintptr_t)arena, (uintptr_t)arena + sizeof arena, .head = 4096, .join_fd = -1, .fd_alias = 1};
    g_placed_bytes = sizeof arena + seg.head;
    assert(!g_npend); g_nsg = 1;
    segvec v = {0};
    detach(0, &v);
    assert(v.n == 1 && !g_nsg && g_placed_bytes == sizeof arena + seg.head);
    g_give_region[1] = alias ? (struct give_region_state){seg.lo - extra, seg.hi + extra} : (struct give_region_state){0};
    pthread_t a, b;
    assert(!pthread_create(&a, NULL, waiter, release ? arena : NULL));
    pthread_mutex_lock(&g_pendmu);
    while (!waiting) pthread_cond_wait(&cv, &g_pendmu);
    assert(!pthread_create(&b, NULL, waiter, NULL));
    while (waiting != 2) pthread_cond_wait(&cv, &g_pendmu);
    pthread_mutex_unlock(&g_pendmu);
    give_segment(v.s, 1, fence);
    free(v.s);
    assert(g_placed_bytes == (fence ? 0 : sizeof arena + seg.head));
    assert(!pthread_join(a, NULL));
    assert(!pthread_join(b, NULL));
    assert(!g_give_drop.hi && !g_give_visible && !g_give_ready);
    int drop = level > 0 && alias && !live && fence && release;
    assert(copied == (drop ? left + right : fence ? sizeof arena : 0));
    assert(published == fence && retired == fence && syncs == !fence);
    for (size_t i = 0; i < sizeof arena; i++) {
        int gone = drop && i >= left && i < sizeof arena - right;
        assert(arena[i] == (gone ? 0 : 1 + i / VKFB_PG));
    }
}
int main(int argc, char **argv) {
    vk.vkUnmapMemory = unmap;
    vk.vkUnmapMemory2KHR = placed;
    vk.vkDestroyBuffer = destroy;
    vk.vkFreeMemory = release_memory;
    if (argc == 1) { returned_pages(); return 0; }
    g_sg = &seg;
    for (int level = 0; level <= 2; level++)
        for (int i = 0; i < 128; i++)
            test(level, i & 1, i & 2, (i >> 2) & 7, !!(i & 32), i & 64);
}
