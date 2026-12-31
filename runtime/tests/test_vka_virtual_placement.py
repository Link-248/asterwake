"""The memory behind a virtual pool's buffers can be stitched into one view while every other pool keeps its background give-back."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


VKA = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


def cut(text, first, end):
    a = text.index(first)
    return text[a:text.index(end, a)]


class VirtualPlacement(unittest.TestCase):
    def test_backing_is_bindable_and_other_pools_are_exported(self):
        mem, dev, nvn = whole(VKA / "vka_mem.c"), (VKA / "vka_dev.c").read_text(), whole(Path(__file__).resolve().parents[2] / 'runtime/nvn/hle_nvn.c')
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define M (1ULL<<20)
#define VLOGQ(...) ((void)0)
#define VLOG(...) ((void)0)
#define VRED(...) ((void)0)
#define VKA_ENV(name, value) (strcmp(name, "DM_VK_PLACE_SOON") ? (value) : soon)
static int soon;
#include "vulkan/vka_placesoon.h"
#include <unistd.h>
#define pthread_setname_np(...) ((void)0)
#define setpriority(...) ((void)0)
typedef uint64_t VkDeviceSize, VkBuffer, VkDeviceMemory, VkDeviceAddress;
typedef struct { uint64_t resourceOffset, size, memory, memoryOffset; int flags; } VkSparseMemoryBind;
enum { VK_DRIVER_ID_MESA_TURNIP = 18, GEO_BIND_MAX = 16 };
static struct { int placed, placed_range, unmap_reserve, fd_alias, driver_id, pd, dev, memp, bda, sparse_geom, guest_type; uint64_t placed_align, max_alloc; } V;
static struct { int vkQueueBindSparse; } vk = {1};
static int x_fd = 1, placed = 1, remaps, exports, fd_probes;
#define vka_fd_enabled() 1
#define vka_fd_probe(...) (fd_probes++, exports)
#define vka_alias_probe(...) (fd_probes++, exports)
#define x_ahb 0
#define vka_guest_remap_probe(...) (remaps)
static void device(int turnip, int sparse, int remap, int fd) {
    memset(&V, 0, sizeof V); fd_probes = 0; remaps = remap; exports = fd;
    V.driver_id = turnip ? VK_DRIVER_ID_MESA_TURNIP : 0; V.sparse_geom = sparse; V.placed = V.placed_range = V.unmap_reserve = 1;
"""
        code += cut(dev, '    if (placed && V.placed && VKA_ENV("DM_VK_UNPLACE_ASYNC"', "    V.upload_type = V.guest_type;") + "}\n"
        code += cut(dev, "int vka_geometry_capable(void) {", "int vka_geometry_queue(")
        code += r"""
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER, g_pl = PTHREAD_MUTEX_INITIALIZER, g_pendmu = PTHREAD_MUTEX_INITIALIZER;
static vkps g_ps = VKPS_INIT; static __thread int t_ps;
static pthread_cond_t g_lzcv = PTHREAD_COND_INITIALIZER, g_pendcv = PTHREAD_COND_INITIALIZER;
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
typedef struct { uintptr_t lo, hi; VkDeviceMemory mem; VkBuffer buf; int refs, fd_alias; uint32_t head; VkDeviceSize allocation; uint64_t serial; } seg_t;
static seg_t g_sg[8]; static int g_nsg;
static uint64_t vka_mem_gen(void) { return 1; }
static int lock_whole(void) { return 0; }
static uintptr_t pg_align(void) { return 4096; }
static int pend_wait(uintptr_t a, uintptr_t b) { return 0; }
static uintptr_t giving;   // a range still being given back starts here
static int pend_overlaps(uintptr_t a, uintptr_t b) { return giving && a <= giving && giving < b; }
static _Atomic int hold; static pthread_t placer;
static uint64_t mono_ns(void) { return 0; }
static uint64_t g_placed_bytes, g_placed_logged; static _Atomic uint64_t g_place_ns, g_place_bytes, g_place_n;
static __thread uint64_t t_place_bytes, t_pend_ns;
static int vka_addr(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, VkDeviceAddress *d) {
    for (int i = 0; i < g_nsg; i++) if (g_sg[i].lo <= a && a + n <= g_sg[i].hi) return 1;
    return 0;
}
"""
        code += take('runtime/vulkan/vka_mem.c', 'sg_find')
        code += take('runtime/vulkan/vka_mem.c', 'place_exported')
        code += r"""
static int place(uintptr_t lo, uintptr_t hi, VkDeviceSize *grow, uint32_t head, int stitched) {
    while (hold) usleep(100);
    placer = pthread_self();
    int fd = place_exported(stitched), i = g_nsg++;
    while (i && g_sg[i - 1].lo > lo) { g_sg[i] = g_sg[i - 1]; i--; }
    g_sg[i] = (seg_t){lo, hi, 100 + lo / M, 1, 1, fd, 0, fd ? 0 : hi - lo};
    return 1;
}
"""
        code += take('runtime/vulkan/vka_mem.c', 'seglist sl_add sl_has sl_work g_sl_work sl_begin sl_end place_ref cover')
        code += r"""
typedef struct { uintptr_t mem; uint64_t size; seglist segs; int lazy, part; uint64_t id, pbytes; uint32_t nparts, nspan; uint64_t *gmap; } pool_ent;
static pool_ent g_pool[4]; static int g_npool; static _Atomic int g_nlazy, g_join_n; static uint64_t g_lazy_bytes; static _Atomic uint64_t g_lzgen = 1;
enum { NNEG = 64, NDONE = 8 };
typedef struct { uint64_t gen; uintptr_t a, e; unsigned retry; } negent; static __thread negent t_neg[NNEG];
#define parts_placed(...) 0
#define parts_mark(...) ((void)0)
#define join_placed(...) ((void)0)
#define join_head(...) 0
#define join_queue(...) 0
#define join_cap() 0
#define placed_line(...) ((void)0)
#define part_gran() (16 * M)
#define vkp_part(...) 0
"""
        code += take('runtime/vulkan/vka_mem.c', 'place_pool')
        code += take('runtime/vulkan/vka_mem.c', 'pool_need mtl_pool_need vka_pool_need_virtual g_ps_wait_ns g_ps_up ps_main ps_start vka_pool_need_soon vka_place_seq ps_gone ps_wait vka_place_wait')
        code += take('runtime/vulkan/vka_mem.c', 'mtl_addr')
        code += cut(mem, "static int geo_translate(", "static void geo_notice(")
        code += r"""
enum { GIVE_N = 1024, GIVE_BYTES = 256 << 20 };
typedef struct { seg_t *s; int n, cap; } segvec;
typedef struct { segvec segs; uint64_t fence, queued; size_t bytes; } give_batch;
static give_batch g_give_pre[GIVE_N]; static uint64_t g_give_in, g_give_out; static size_t g_give_nseg, g_give_bytes; static int g_give_started = 1;
static struct { uintptr_t lo, hi; } g_give_region[2] = {{0, 1ull << 40}};
static void give_start(void) {}
"""
        code += take('runtime/vulkan/vka_mem.c', 'give_enqueue')
        code += r"""
static void pools(void) {
    memset(g_pool, 0, sizeof g_pool); memset(t_neg, 0, sizeof t_neg); g_nsg = 0; g_npool = 3; g_nlazy = 3;
    for (int i = 0; i < 3; i++) g_pool[i] = (pool_ent){(i + 1) * 64 * M, 4 * M, .lazy = 1, .id = i + 1};
}
static int bindable(void) {   // the two physical pools as one view, in the other order
    uint64_t rows[2][3] = {{0, 128 * M, 4 * M}, {4 * M, 64 * M, 4 * M}}, gen, key; VkSparseMemoryBind b[GEO_BIND_MAX]; unsigned n = 0; const char *why;
    return vka_geometry_capable() && geo_translate(rows, 2, b, &n, &why, &gen, NULL, &key, 0) && n == 2 && b[0].memory == g_sg[1].mem && b[1].resourceOffset == 4 * M;
}
static void demand(void) { pools(); NEED_VIRTUAL(64 * M, 65536); NEED_VIRTUAL(128 * M, 65536); mtl_pool_need((void *)(192 * M), 256, "a buffer"); assert(g_nsg == 3); }
static int queued(int k) { segvec v = {malloc(sizeof(seg_t)), 1, 1}; v.s[0] = g_sg[k]; const char *no = give_enqueue(&v, 1); if (no) free(v.s); return !no; }
static int mine(void) { return pthread_equal(placer, pthread_self()); }
static void beside(void) {   // DM_VK_PLACE_SOON=1: the game goes on while its pool is placed, and the submission's replay finds it placed
    device(1, 1, 1, 1); pools(); soon = 1; hold = 1;
    vka_pool_need_soon((void *)(64 * M), 4 * M, "the pool's address"); vka_pool_need_soon((void *)(64 * M + 4096), 64, "a buffer");
    uint64_t at = vka_place_seq(); assert(at && !g_nsg);
    hold = 0; vka_place_wait(at); assert(g_nsg == 1 && !mine() && vka_addr(64 * M, 4 * M, NULL, NULL, NULL) && !g_pool[0].lazy && g_nlazy == 2);
    vka_pool_need_soon((void *)(128 * M), 4 * M, "the pool's address"); assert(mtl_addr(128 * M + 64, 64, NULL, NULL) && g_nsg == 2);   // a lookup of the game's own waits for it
    giving = 192 * M + 4096; at = vka_place_seq(); vka_pool_need_soon((void *)(192 * M), 256, "a buffer"); assert(vka_place_seq() == at && g_nsg == 3 && mine());   // (the replay may be what the give-back waits for)
    pools(); giving = 0; g_pool[1].part = 1; at = vka_place_seq(); vka_pool_need_soon((void *)(128 * M), 256, "a buffer"); assert(vka_place_seq() == at && g_nsg == 1 && mine());
    pools(); hold = 1; vka_pool_need_soon((void *)(64 * M), 256, "a buffer"); hold = 0; assert(mtl_addr(64 * M + 2 * M, 64, NULL, NULL) && g_nsg == 1);   // also one elsewhere in the pool than the ask
    pools(); soon = 0; at = vka_place_seq(); vka_pool_need_soon((void *)(64 * M), 256, "a buffer"); assert(vka_place_seq() == at && g_nsg == 1 && mine());
}
int main(void) {
    beside();
    // Turnip as on the Adreno 740: exported memory in general, ordinary memory where views are made of it
    device(1, 1, 1, 1); demand();
    assert(V.fd_alias && bindable());
    assert(!g_sg[0].fd_alias && !g_sg[1].fd_alias && g_sg[2].fd_alias);
    // Freeing ordinary memory takes the guest's mapping down, so only exported memory goes to the worker
    assert(!queued(0) && queued(2));
    // Without sparse buffers or without working placed maps everything stays exported, and no view is promised
    device(1, 0, 1, 1); demand(); assert(!V.placed && !vka_geometry_capable() && g_sg[0].fd_alias && g_sg[2].fd_alias);
    device(1, 1, 0, 1); demand(); assert(!V.placed && V.fd_alias && fd_probes == 1 && !vka_geometry_capable() && g_sg[0].fd_alias);
    // Another driver, or one that cannot export: placed maps for every pool, as before
    device(0, 1, 1, 1); demand(); assert(!V.fd_alias && bindable() && !g_sg[2].fd_alias);
    device(1, 1, 1, 0); demand(); assert(!V.fd_alias && bindable() && !g_sg[2].fd_alias);
    device(0, 1, 0, 1); demand(); assert(!V.placed && V.fd_alias && !vka_geometry_capable());
}
"""
        # what the game's virtual mappings call for the pages behind a buffer
        calls = [line for line in nvn.splitlines() if '"a buffer in a virtual pool"' in line]
        self.assertEqual(len(calls), 2)
        name = {line.split("_need")[0].split()[-1] + "_need" + line.split("_need")[1].split("(")[0] for line in calls}
        self.assertEqual(len(name), 1)
        code = code.replace("static void demand(void)", '#define NEED_VIRTUAL(a, n) %s((const void *)(uintptr_t)(a), n, "a buffer in a virtual pool")\nstatic void demand(void)' % name.pop())
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "placement.c"
            source.write_text(code)
            subprocess.run(["clang", "-std=gnu17", "-Wno-everything", "-fsanitize=address,undefined", *INCLUDES, "-I", VKA, source, "-o", source.with_suffix("")], check=True)
            subprocess.run([source.with_suffix("")], check=True)


if __name__ == "__main__":
    unittest.main()
