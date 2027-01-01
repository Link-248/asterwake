"""A virtual buffer has a GPU address even though Android cannot alias its pages for CPU reads."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

GFX = Path(__file__).resolve().parents[1]


def function(source, start):
    i = source.index(start)
    return source[i:source.index("\n}", i) + 2] + "\n"


header = (GFX / "gpu/nvn_sparse.h").read_text()
sparse = (GFX / "gpu/nvn_sparse.c").read_text()
structures = header[header.index("enum { NVRUN ="):header.index("extern struct vpool **g_vp;")]
structures += sparse[sparse.index("struct vpool **g_vp;"):sparse.index("int nvn_sparse_copies(")]
modes = header[header.index("enum { BUF_REPLAY"):header.index("uint64_t sparse_run(")]


class SparseBuffers(unittest.TestCase):
    def test_first_unsized_storage_miss(self):
        code = r"""
#include "vulkan/vka_bind.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
typedef struct { uint64_t key; dmsh_vk_entry *e; dmsh_vk_bind *b; } vka_shader;
typedef struct { uint64_t mem, size; int lazy, part; } pool_ent;
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static pool_ent g_pool[] = {{0x8000, 0x2000, 1}, {0x9000, 0x1000, 1}};
static int g_npool = 2, probes;
static int shp_find(uint64_t a, uint64_t n, uint64_t *lo, uint64_t *hi) {
    probes++; *lo = 0x8000; *hi = 0xa000; return 1;
}
static struct { int null_desc; } V = {1};
#define VLOG(...) printf(__VA_ARGS__), puts("")
#define VRED VLOG
""" + take(GFX / 'vulkan/vka_mem.c', 'vka_storage_pool') + take(GFX / 'vulkan/vka_draw.c', 'ssbo_origin') + r"""
int main(void) {
    dmsh_vk_entry e = {.bind_count = 1};
    dmsh_vk_bind b = {.set = DMSH_VK_SET_DRAW, .binding = 4, .desc = 7, .kind = DMSH_VK_KIND_SBUF_UBO, .reg = 2, .off = 32};
    vka_shader s = {1, &e, &b};
    vka_res r = {.binding = 4, .desc = 7, .addr = 0x8200, .flags = DMSH_VK_BF_RW};
    ssbo_origin(&s, 5, &r);
    ssbo_origin(&s, 5, &r);
    assert(probes == 1);
    char pool[112];
    vka_storage_pool(0x9000, pool, sizeof pool);
    assert(!strcmp(pool, "overlapping pools"));
    vka_storage_pool(0xa000, pool, sizeof pool);
    assert(!strcmp(pool, "no pool"));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'origin'
            subprocess.run(['cc', '-std=gnu11', *INCLUDES, '-x', 'c', '-', '-o', exe], input=code, text=True, check=True)
            lines = subprocess.check_output([exe], text=True).splitlines()
        self.assertEqual(len(lines), 1)
        self.assertIn('source sbuf_ubo reg 2 off 32 rw 1', lines[0])
        self.assertIn('0x8200', lines[0])
        self.assertIn('pool 0x8000+0x2000 deferred, tracked shader code', lines[0])

    def test_virtual_gpu_ranges(self):
        mem, draw, replay = [(GFX / f"vulkan/vka_{name}.c").read_text() for name in ("mem", "draw", "exec")]
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#define die(...) abort()
#define VRED(...) (errors++)
#define VRED_ONCE VRED
typedef void pool_t;
typedef uint64_t VkBuffer, VkDeviceSize, VkDeviceAddress;
typedef struct { uint64_t buffer, offset, range; } VkDescriptorBufferInfo;
typedef struct { uint64_t src, dst, size; } VkBufferCopy;
typedef int VkCommandBuffer;
enum { VK_DRIVER_ID_QUALCOMM_PROPRIETARY = 8, VK_DRIVER_ID_MESA_TURNIP = 18 };
static struct { uint64_t sb_range; int driver_id, ub_join, ub_shadows; } V = {65536, VK_DRIVER_ID_MESA_TURNIP};
static int errors, copies, g_cb = 1;
#define g_draw_cb g_cb   // the drawing files' own name for the submission being recorded
static uint64_t ssbo_piece;
// Diagnostics the extracted functions call. Only an unplaced buffer counts as an error here.
static int g_crumb_lv;
#define VKA_ENV(name, value) (value)
#define VLOG(...) ((void)0)
static int allow_sparse_copies;
static int nvn_sparse_copies(void) { return allow_sparse_copies; }
static uint64_t vka_frame(void) { return 0; }
static void late_use(uint64_t a, uint64_t n) { (void)a; (void)n; }
static void ssbo_unplaced(uint64_t a, uint64_t n, int mapped) { errors++; }
static void prefix_dropped(uint64_t a, uint64_t n, const char *op, unsigned missing) {}
static void prefix_transfer_note(VkBuffer b, VkDeviceSize o, VkDeviceSize n, const char *op) {}
static void prefix_update_drop(uint64_t a, uint64_t n, uint64_t issued, const char *op) {}
// A continuous view of the whole reservation (vka_mem.c vka_storage_view), or none.
static uint64_t view_lo, view_hi, fence = 1;
static int views, capable = 1;
static uint64_t vka_storage_view(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) {
    views++;
    if (a < view_lo || a >= view_hi) return 0;
    *b = 9; *o = a - view_lo;
    return n < view_hi - a ? n : view_hi - a;
}
static uint64_t need, recorded, copied;
#define vka_pool_need_virtual mtl_pool_need
static void mtl_pool_need(const void *p, uint64_t n, const char *why) {
    assert(!pthread_mutex_trylock(&g_vp_mu));
    pthread_mutex_unlock(&g_vp_mu);
    need = (uintptr_t)p;
    recorded += n;
}
typedef struct { uintptr_t lo, hi; VkBuffer buf; uint32_t head; VkDeviceAddress bda; } seg_view;
static seg_view sg[2];
static const seg_view *lookup(uintptr_t a, seg_view *tmp) {
    for (int i = 0; i < 2; i++) if (sg[i].lo <= a && a < sg[i].hi) return sg + i;
    return NULL;
}
static void copy(int cb, VkBuffer a, VkBuffer b, int n, VkBufferCopy *c) {
    assert(a == 1 && b == 2 && n == 1 && c->src == copied);
    copied += c->size; copies++;
}
static VkBuffer mesh_src[8];
static VkBufferCopy mesh_region[8];
static int mesh_copies;
static void mesh_copy(int cb, VkBuffer a, VkBuffer b, int n, VkBufferCopy *c) {
    assert(cb == g_cb && b == 3 && n == 1 && mesh_copies < 8);
    mesh_src[mesh_copies] = a;
    mesh_region[mesh_copies++] = *c;
}
static void check_mesh_copy(int i, VkBuffer buf, uint64_t offset, int word, int bytes) {
    assert(i < mesh_copies && mesh_src[i] == buf);
    assert(mesh_region[i].src == offset && mesh_region[i].size == bytes);
    assert(mesh_region[i].dst == 64 + 4 * (2 * VKA_MEMU_REC_WORDS + VKA_MEMU_R_COUNT + word));
}
static uint64_t filled, updated, fill_offset, update_offset, zeroed, zero_offset;
static void update_word(int cb, VkBuffer b, uint64_t o, uint64_t n, const void *data) {
    assert(cb == g_cb && b == 2 && n == 4 && *(const uint32_t *)data == 42);
    updated += n; update_offset = o;
}
static void fill(int cb, VkBuffer b, uint64_t o, uint64_t n, uint32_t v) {
    assert(cb == g_cb && b == 2 && !(o & 3) && n);
    if (!v) { zeroed += n; zero_offset = o; return; }   // the zeros of an unmapped page
    assert(v == 42); filled += n; fill_offset = o;
}
static struct {
    void (*vkCmdCopyBuffer)(int, VkBuffer, VkBuffer, int, VkBufferCopy *);
    void (*vkCmdFillBuffer)(int, VkBuffer, uint64_t, uint64_t, uint32_t);
    void (*vkCmdUpdateBuffer)(int, VkBuffer, uint64_t, uint64_t, const void *);
} vk = {copy, fill, update_word};
typedef struct { VkBuffer buf; uint8_t *ptr; uint64_t off; } vka_span;
static int fail_staging, inline_count;
static uint8_t inline_bytes[65540];
static void inline_update(int cb, VkBuffer b, uint64_t o, uint64_t n, const void *data) {
    assert(cb == g_cb && b == 2 && !((o | n) & 3) && n && n <= 65536 && o + n <= sizeof inline_bytes);
    memcpy(inline_bytes + o, data, n);
    inline_count++;
}
static uint8_t scratch[64], *arguments;
static int passes, barriers, gather_copies;
#define vka_scratch_indirect(n,s) vka_scratch(n,4,s)
#include "vulkan/vka_ub_defer.h"
static ub_queue UB;
static ub_memo ub_shadows;
static struct { int valid; } ub_shadow;
#define vka_rw_pre(...) ((void)0)
#define vka_rw_point(...) ((void)0)
static uint64_t seg_gen, pending;
static uint64_t vka_mem_gen(void) { return seg_gen; }
static int vka_ub_overlaps(uint64_t a, uint64_t n) { return pending >= a && pending - a < n; }
static struct { int on, swrite, block_mask, block_new; mdi_source mdi; } R;
static void vka_rp_end(void) { assert(R.on); R.on = 0; passes++; }
static void vka_barrier(int cb) { assert(cb == g_cb && !R.on); barriers++; }
static void gather_copy(int cb, VkBuffer a, VkBuffer b, int n, VkBufferCopy *c) {
    assert(cb == g_cb && a == 2 && b == 1 && !R.on && (barriers & 1));
    for (int i = 0; i < n; i++) {
        assert(c[i].dst + c[i].size <= sizeof scratch && c[i].src + c[i].size <= 0x5000);
        memcpy(scratch + c[i].dst, arguments + c[i].src, c[i].size);
        gather_copies++;
    }
}
static int vka_scratch(uint64_t n, int align, vka_span *s) {
    if (fail_staging) return 0;
    assert(n <= sizeof scratch); *s = (vka_span){1, scratch, 0}; return 1;
}
#define vka_tex_gw_fill(d,n,v) (write_dst = (d))
#define vka_tex_gw_update(d,n,data) (write_dst = (d))
static uint64_t write_dst;
#define vka_tex_gw_copy(cb,s,d,n) (write_dst = (d))
"""
        code = code.replace("typedef void pool_t;", "typedef void pool_t;\n" + structures)
        code += sparse[sparse.index("static const vpte *vpt_get("):sparse.index("int vpool_map(")]
        code += function(sparse, "static struct vpool *vpool_at(")
        code += modes + sparse[sparse.index("uint64_t sparse_run("):sparse.index("uint64_t nvn_sparse_buffer_run(")]
        code += function(header, "static inline uint64_t sparse_buffer_run(")
        code += function(sparse, "uint64_t nvn_sparse_buffer_run(")
        code += take('runtime/nvn/hle_nvn.c', 'sparse_buffer_place')
        code += take('runtime/nvn/hle_nvn.c', 'sparse_buffer_need')
        code += take('runtime/vulkan/vka_mem.c', 'vka_addr')
        code += take('runtime/vulkan/vka_mem.c', 'vka_addr_run')
        code += "#define __builtin_thread_pointer() ((void *)pthread_self())\nstatic _Atomic(void *) g_rlc_tp; static _Atomic uint64_t g_lk_walk; static int lookup_keep(void) { return 1; }\n"   # the main thread records and keeps what it found
        code += "uint64_t nvn_sparse_gen(void) { return atomic_load(&g_vp_gen); }\n"
        code += take('runtime/vulkan/vka_mem.c', 'vka_buffer_run')
        code += take('runtime/vulkan/vka_exec.c', 'bt_run bt_runs')
        code += function((GFX / 'vulkan/vka.h').read_text(), "static inline int vka_indirect_range(")
        code += "typedef struct { uint64_t ibuf; int count, itype; } p_draw_idx;\n"
        code += take('runtime/vulkan/vka_draw.c', 'index_range')
        code += take('runtime/vulkan/vka_draw.c', 'index_pending')
        mesh = whole(GFX / 'vulkan/vka_draw.c')
        code += take('runtime/vulkan/vka_draw.c', 'memu_copy_args')
        start = mesh.index("if (dw->ind) {")
        args = mesh[start:mesh.index("} else {", start)]
        one, flat = args.index("int d3 ="), "} else copied = "   # a draw in three dimensions is t_vk_nvn's to test (group mesh3d); here the flat one's copies
        args = args[:one] + "int copied = " + args[args.index(flat) + len(flat):]
        code = (GFX / 'vulkan/vka_memu_abi.h').read_text() + "\n" + code
        code += r"""
static int mesh_args(uint64_t address) {
    struct { uint64_t ind, mdi_cnt; int mdi_i; } draw = {address}, *dw = &draw;   // (no multi-draw: its count copy is not reached)
    uint32_t r[VKA_MEMU_REC_WORDS];
    struct { vka_span rec; } MB = {{.buf=3, .off=64}};
    struct { int rec; } entry = {2}, *E = &entry;
""" + args + """
    }
    return 0;
}
"""
        code += take('runtime/vulkan/vka_draw.c', 'single_indirect')
        code += take('runtime/vulkan/vka_draw.c', 'mdi_ranges')
        decl = take('runtime/vulkan/vka_draw.c', 'mdi_source')
        code = code.replace("static int passes,", decl + "\nstatic int passes,")
        code += take('runtime/vulkan/vka_draw.c', 'mdi_stride')
        code += take('runtime/vulkan/vka_draw.c', 'mdi_gather')
        code += take('runtime/vulkan/vka_draw.c', 'mdi_pending')
        code += take('runtime/vulkan/vka_draw.c', 'mdi_prepare')
        code += function(sparse, "uint64_t nvn_sparse_leading_hole(")
        code += """
static int nvn_sparse_buffer_candidate(uint64_t a) { return a != 0; }
static int vka_geometry_capable(void) { return capable; }
static uint64_t vka_rp_fence(void) { return fence; }
static uint64_t vka_rp_prep_fence(void) { return fence; }
static uint64_t vka_done(void) { return 0; }
static uint64_t vka_fence_last(void) { return fence; }
static uint64_t nvn_pool_fin(void) { return 0; }
"""
        code += take('runtime/vulkan/vka_mem.c', 'vka_storage_after_hole')
        code += "#define DM_VK_SPARSE_GEOMETRY 1\n" + take('runtime/vulkan/vka_draw.c', 'ssbo_desc') + "#undef DM_VK_SPARSE_GEOMETRY\n"
        code += function(sparse, "int nvn_sparse_alias(")
        code += take('runtime/vulkan/vka_exec.c', 'hole_run') + "void buf_fill(uint64_t dst, uint64_t n, uint32_t value);\n"
        code += take('runtime/vulkan/vka_exec.c', 'buf_copy')
        code += take('runtime/vulkan/vka_exec.c', 'fill_range')
        code += take('runtime/vulkan/vka_exec.c', 'buf_fill')
        code += take('runtime/vulkan/vka_exec.c', 'vka_update_inline')
        code += take('runtime/vulkan/vka_draw.c', 'ub_flush')
        code += take('runtime/vulkan/vka_exec.c', 'buf_update')
        code += r"""
int main(void) {
    g_rlc_tp = __builtin_thread_pointer();
    _Alignas(4096) uint8_t phys[0x5000], reservation[0x4000];   // (a pool starts at a page)
    const uint64_t va = (uintptr_t)reservation, pa = (uintptr_t)phys, src = 0x4000000000ull;
    vpte *pt[] = {NULL};
    struct vpool v = {.base=reservation, .len=sizeof reservation, .size=sizeof reservation, .pt=pt};
    struct vpool *pool = &v; g_vp = &pool; g_nvp = 1;
    // A single ordinary address range spans two placed buffers with different offsets.
    sg[0] = (seg_view){src, src + 0x1000, 1, 0x100};
    sg[1] = (seg_view){src + 0x1000, src + 0x2000, 2, 0x400};
    bt_run first, *split = NULL;
    assert(!vka_addr(src + 0xff0, 48, NULL, NULL, NULL));
    assert(bt_runs(src + 0xff0, 48, &first, &split) && split);
    assert(first.buf == 1 && first.off == 0x10f0 && first.end == 16);
    assert(split[1].buf == 2 && split[1].off == 0x400 && split[1].start == 16 && split[1].end == 48);
    free(split); split = NULL;
    sg[0] = (seg_view){src, src + 0x4000, 1, 0}; sg[1] = (seg_view){pa, pa + sizeof phys, 2, 0};
    vpt_set(&v, 0, 0x2000, phys + 0x1000);
    vpt_set(&v, 0x2000, 0x1000, phys);
    uint64_t p, b, o, cb, co;
    assert(!vka_addr(va, 4, &b, &o, NULL));  // no CPU alias
    assert(!nvn_sparse_buffer_run(va, 0, &p));
    assert(nvn_sparse_buffer_run(va + 0xff0, 0x3000, &p) == 0x1010 && p == pa + 0x1ff0);
    assert(!nvn_sparse_buffer_run(va + 0x3000, 4, &p));
    assert(!bt_runs(va + 0x1ff0, 48, &first, &split) && !split);
    allow_sparse_copies = 1;
    assert(bt_runs(va + 0x1ff0, 48, &first, &split) && split);
    assert(first.physical == pa + 0x2ff0 && first.end == 16 && split[1].physical == pa && split[1].end == 48);
    free(split);
    // Only a complete, placed and aligned run can back all indices of a direct draw.
    for (int it = 0; it < 3; it++) {
        size_t width = 1u << it;
        p_draw_idx di = {va + 0x1000 - width, 3, it};
        assert(index_range(&di, 0, width, &b, &o) && b == 2 && o == 0x2000 - width);
        assert(!index_range(&di, 1, width, &b, &o));
        pending = pa + 0x2000 + width;
        assert(index_pending(di.ibuf, width * 3, 0));
        assert(!index_pending(di.ibuf, width * 3, 1));
        pending += width;
        assert(!index_pending(di.ibuf, width * 3, 0));
        pending = 0;
        if (width > 1) {
            di.ibuf++;
            assert(!index_range(&di, 0, width, &b, &o));
        }
        di.ibuf = va + 0x2000 - width;
        assert(!index_range(&di, 0, width, &b, &o));  // different physical addresses
        di.ibuf += 0x1000;
        assert(!index_range(&di, 0, width, &b, &o));  // ends in a hole
        di.ibuf = va;
        di.count = 0;
        assert(!index_range(&di, 0, width, &b, &o));
        di.count = 3;
        di.ibuf = src;
        assert(index_range(&di, 1, width, &b, &o) && b == 1 && !o);
        assert(index_range(&di, 0, width, &b, &o) && b == 1 && !o);
        pending = src + width;
        assert(index_pending(src, 3 * width, 0) && index_pending(src, 65536, 1));
        pending = 0;
    }
    assert(!vka_addr(va, 4, &b, &o, NULL));
    sparse_buffer_need(va + 0x180, 48);
    assert(need == pa + 0x1180 && recorded == 48);
    buf_copy(src, va + 0x180, 48);
    assert(copied == 48 && copies == 1 && write_dst == pa + 0x1180);
    copied = copies = 0;
    buf_copy(src, va + 0x1ff0, 48);
    assert(copied == 48 && copies == 2 && write_dst == pa);
    // The page at va + 0x3000 has nothing mapped: what is copied or filled there goes nowhere and it reads as zeros, without an error, and the mapped rest of the command is done
    copied = copies = 0;
    buf_copy(src, va + 0x2ff0, 48);
    assert(copied == 16 && copies == 1 && write_dst == pa + 0xff0 && !zeroed && !errors);
    copied = copies = 0;
    buf_copy(va + 0x3000, va + 0x180, 48);
    assert(!copies && zeroed == 48 && zero_offset == 0x1180 && !filled && !errors);
    buf_fill(va + 0x2ff0, 48, 42);
    assert(filled == 16 && fill_offset == 0xff0 && !errors);
    filled = zeroed = 0; copied = 48; copies = 2;   // (as before this block: the counts go on below)
    VkDescriptorBufferInfo bi;
    assert(ssbo_desc(va + 0xff0, 48, &bi, &p) && bi.buffer == 2 && bi.offset == 0x1ff0 && bi.range == 48);
    assert(mdi_ranges(va + 0xff0, va, 3, 20, 20, &b, &o, &cb, &co) && o == 0x1ff0 && co == 0x1000);
    assert(!mdi_ranges(va + 0x1ff0, va, 3, 20, 20, &b, &o, &cb, &co));
    assert(!mdi_ranges(va + 1, va, 1, 16, 16, &b, &o, &cb, &co));
    assert(!mdi_ranges(va, va + 1, 1, 16, 16, &b, &o, &cb, &co));
    // The draw count stays on the GPU. Only fragmented arguments use transfer scratch.
    mdi_source md;
    vk.vkCmdCopyBuffer = gather_copy;
    arguments = phys;
    for (int i = 0; i < sizeof phys; i++) phys[i] = (uint8_t)(i * 13 + (i >> 12));
    memset(scratch, 0x55, sizeof scratch);
    R.on = 1;
    assert(!mdi_prepare(va + 0x1ff8, va + 1, 3, 20, 20, &md));
    assert(!mdi_prepare(UINT64_MAX - 7, va, 3, 20, 20, &md));
    assert(R.on && !barriers);
    assert(mdi_prepare(va + 0x1ff8, va, 3, 20, 20, &md) == 20);
    assert(md.args == 1 && !md.off && md.count == 2 && md.co == 0x1000);
    assert(passes == 1 && barriers == 2 && gather_copies == 3);
    assert(!memcmp(scratch, phys + 0x2ff8, 8) && !memcmp(scratch + 8, phys, 52) && scratch[60] == 0x55);
    assert(mdi_prepare(va + 0x1fe0, va, 3, 32, 16, &md) == 16);
    assert(!memcmp(scratch, phys + 0x2fe0, 16) && !memcmp(scratch + 16, phys, 16));
    assert(!memcmp(scratch + 32, phys + 32, 16) && passes == 1 && barriers == 4);
    assert(mdi_prepare(va + 0x2ff8, va, 1, 20, 20, &md) == 20);
    assert(!memcmp(scratch, (uint8_t[20]){0}, 20) && errors == 1 && barriers == 6);
    errors = 0;
    vpt_set(&v, 0x2000, 0x1000, phys + 0x4000);
    assert(mdi_prepare(va + 0x1fe0, va, 2, 32, 16, &md) == 0x1020);
    assert(md.args == 2 && md.off == 0x2fe0 && barriers == 6);
    R.on = 1;
    R.mdi = md;
    assert(mdi_prepare(va + 0x1fe0, va, 2, 32, 16, &md) == 0x1020 && R.on);
    UB.n = 1;
    pending = pa + 0x4000;
    assert(mdi_prepare(va + 0x1fe0, va, 2, 32, 16, &md) == 0x1020 && !R.on);
    R.on = 1;
    pending = pa + 0x1000;
    assert(mdi_prepare(va + 0x100, va, 2, 16, 16, &md) == 16 && !R.on);
    UB.n = 0;
    R.on = 1;
    vpt_set(&v, 0x2000, 0x1000, phys);
    assert(mdi_prepare(va + 0x1fe0, va, 2, 32, 16, &md) == 16 && !R.on && barriers == 8);
    R.on = 1;
    R.mdi = md;
    assert(mdi_prepare(va + 0x1fe0, va, 2, 32, 16, &md) == 16 && R.on && barriers == 8);
    R.swrite = 1;
    assert(mdi_prepare(va + 0x1fe0, va, 2, 32, 16, &md) == 16 && !R.on && barriers == 10);
    R.on = 1;
    R.swrite = 0;
    seg_gen++;
    assert(mdi_prepare(va + 0x1fe0, va, 2, 32, 16, &md) == 16 && !R.on && barriers == 12);
    // Only an overlapping physical alias ends the pass on the contiguous path.
    R.on = 1; UB.n = 1; pending = pa + 0x1000 + 16;
    assert(single_indirect(va, 16, &b, &o) && b == 2 && o == 0x1000 && R.on);
    pending -= 4;
    assert(single_indirect(va, 16, &b, &o) && !R.on && barriers == 12);
    pending = UB.n = 0;
    // Dispatch, draw and indexed draw. Validate both pieces before issuing either copy.
    for (int n = 12; n <= 20; n += 4) {
        for (int head = 4; head < n; head += 4) {
            int old = gather_copies, prior = barriers;
            R.on = 1;
            assert(!single_indirect(va + 0x3000 - head, n, &b, &o));
            fail_staging = 1;
            assert(!single_indirect(va + 0x2000 - head, n, &b, &o));
            assert(R.on && gather_copies == old && barriers == prior);
            fail_staging = 0;
            memset(scratch, 0xa5, sizeof scratch);
            assert(single_indirect(va + 0x2000 - head, n, &b, &o));
            assert(!R.on && b == 1 && !o && gather_copies == old + 2 && barriers == prior + 2);
            assert(!memcmp(scratch, phys + 0x3000 - head, head));
            assert(!memcmp(scratch + head, phys, n - head) && scratch[n] == 0xa5);
        }
    }
    vk.vkCmdCopyBuffer = copy;
    buf_copy(pa + 0x1000, va, 48);  // identical physical range
    assert(copies == 2 && !errors);
    buf_copy(pa + 0x1008, va, 48);  // overlapping aliases
    assert(copies == 2 && errors == 1);
    buf_fill(va + 0x1ff0, 48, 42);
    assert(filled == 48 && write_dst == pa);
    // The physical Vulkan offset decides each run, including the second run of a virtual fill.
    sg[1].head = 65536; seg_gen++;
    buf_fill(va + 0x2000, 4, 42);
    assert(filled == 52 && fill_offset == 65536 && !updated && write_dst == pa);
    V.driver_id = VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
    buf_fill(va + 0x2000, 4, 42);
    assert(filled == 52 && updated == 4 && update_offset == 65536 && write_dst == pa);
    buf_fill(va + 0x1ff8, 20, 42);
    assert(filled == 68 && fill_offset == 65540 && updated == 8 && write_dst == pa);
    fill_range(g_cb, 2, 131072, 65532, 42);
    assert(updated == 12 && update_offset == 131072 && filled == 68 + 65528 && fill_offset == 131076);
    fill_range(g_cb, 2, 65536, 65536, 42);
    fill_range(g_cb, 2, 65540, 4, 42);
    fill_range(g_cb, 2, 0, 4, 42);
    assert(updated == 12 && filled == 68 + 65528 + 65536 + 8 && !fill_offset);
    sg[1].head = 0; seg_gen++;
    copied = copies = 0;
    buf_update(phys, va + 0x1ff0, 48);
    assert(copied == 48 && copies == 2 && write_dst == pa);
    assert(!ssbo_desc(va + 0x1ff0, 48, &bi, &p));
    assert(errors == 2);
    // A pointer from a uniform buffer has no size. Its store past a page break must not be cut off.
    assert(ssbo_desc(va + 0x1ff0, 0, &bi, &p) && bi.buffer == 2 && bi.range == 16);  // no view: the first piece
    view_lo = va; view_hi = va + 0x3000;
    assert(ssbo_desc(va + 0x1ff0, 0, &bi, &p) && bi.buffer == 9 && bi.offset == 0x1ff0 && bi.range == 0x1010 && p == pa + 0x2ff0);
    assert(ssbo_desc(va + 0x1ff0, 48, &bi, &p) && bi.buffer == 9 && bi.range == 48);
    assert(ssbo_desc(va + 0x100, 64, &bi, &p) && bi.buffer == 2 && bi.range == 64);  // one piece: bound directly
    view_lo = view_hi = 0;
    errors = 2;
    sparse_buffer_need(va + 0x1ff0, 48);
    assert(recorded == 96 && need == pa);
    vpt_set(&v, 0, 0x1000, phys + 0x4000);
    assert(ssbo_desc(va, 64, &bi, &p) && bi.offset == 0x4000);
    p_draw_idx remapped = {va, 3, 1};
    assert(index_range(&remapped, 0, 2, &b, &o) && b == 2 && o == 0x4000);
    pending = pa + 0x1000;
    assert(!index_pending(va, 6, 0));
    pending = pa + 0x4004;
    assert(index_pending(va, 6, 0));
    sg[1].head = 0x100; seg_gen++;
    assert(ssbo_desc(va, 64, &bi, &p) && bi.offset == 0x4100 && p == pa + 0x4000);
    sg[1].head = 0; seg_gen++;
    vpt_set(&v, 0, 0x1000, NULL);
    assert(!index_range(&remapped, 0, 2, &b, &o));
    assert(!index_pending(va, 6, 0));
    pending = 0;
    assert(!ssbo_desc(va, 64, &bi, &p));
    // The shader's first access can be past a hole. Keep its original offsets,
    // and mark the first backed piece at its physical address for image aliases.
    view_lo = va; view_hi = va + 0x3000; views = 0;
    assert(ssbo_desc(va + 0xff0, 0, &bi, &p));
    assert(bi.buffer == 9 && bi.offset == 0xff0 && bi.range == 0x2010 && p == pa + 0x2000 && ssbo_piece == 0x1000);
    assert(ssbo_desc(va + 0xff0, 0, &bi, &p) && views == 1);
    assert(ssbo_desc(va + 0xff0, 48, &bi, &p) && bi.offset == 0xff0 && bi.range == 48 && ssbo_piece == 32);
    assert(!ssbo_desc(va + 0xff0, 16, &bi, &p) && views == 2);
    fence++;
    assert(ssbo_desc(va + 0xff0, 48, &bi, &p) && views == 3);
    vpt_set(&v, 0x1000, 0x1000, NULL);
    assert(!ssbo_desc(va + 0xff0, 48, &bi, &p) && p == va + 0xff0 && views == 3);
    assert(ssbo_desc(va, 0, &bi, &p) && p == pa && bi.offset == 0 && views == 4);
    vpt_set(&v, 0x1000, 0x1000, phys + 0x2000);
    capable = 0;
    assert(!ssbo_desc(va, 0, &bi, &p) && views == 4);
    capable = 1;
    assert(ssbo_desc(va, 0, &bi, &p) && p == pa + 0x2000 && views == 5);
    view_lo = view_hi = 0; seg_gen++;
    assert(!ssbo_desc(va, 0, &bi, &p) && p == va && views == 6);
    assert(errors == 7);
    errors = 3;
    assert(ssbo_desc(pa, 64, &bi, &p) && bi.offset == 0);
    assert(p == pa);
    sparse_buffer_need(va + 0x3000, 64);  // recorded before mapping
    assert(recorded == 96);
    vpt_set(&v, 0x3000, 0x1000, phys + 0x3000);
    sparse_buffer_place(va + 0x3000, 0x1000, 0);
    assert(need == pa + 0x3000 && recorded == 96 + 0x1000);
    vpt_set(&v, 0, 0x1000, phys + 0x4000);
    sparse_buffer_place(va, 0x1000, 0);
    assert(need == pa + 0x4000 && recorded == 96 + 0x2000);
    vk.vkCmdCopyBuffer = mesh_copy;
    sg[1].head = 0x100; seg_gen++;
    assert(!mesh_args(pa + 0x4004) && !mesh_args(va + 4) && mesh_copies == 2);
    check_mesh_copy(0, 2, 0x4104, 0, 8);
    check_mesh_copy(1, 2, 0x4104, 0, 8);
    assert(!mesh_args(va + 0xffc) && mesh_copies == 4);
    check_mesh_copy(2, 2, 0x50fc, 0, 4);
    check_mesh_copy(3, 2, 0x2100, 1, 4);
    // Remap the second word to another buffer, then make only that word invalid.
    vpt_set(&v, 0x1000, 0x1000, (uint8_t *)(uintptr_t)src);
    assert(!mesh_args(va + 0xffc) && mesh_copies == 6);
    check_mesh_copy(4, 2, 0x50fc, 0, 4);
    check_mesh_copy(5, 1, 0, 1, 4);
    sg[0].head = 2; seg_gen++;
    assert(mesh_args(va + 0xffc) && mesh_copies == 6);
    sg[0].head = 0; seg_gen++;
    vpt_set(&v, 0x1000, 0x1000, NULL);
    assert(mesh_args(va + 0xffc) && mesh_copies == 6);
    assert(mesh_args(va + 2) && mesh_args(UINT64_MAX - 3) && mesh_copies == 6);
    vpt_set(&v, 0x1000, 0x1000, phys + 0x2000);
    vpt_set(&v, 0, 0x1000, phys + 0x1000);
    assert(!mesh_args(va + 4) && !mesh_args(va + 0xffc) && mesh_copies == 8);
    check_mesh_copy(6, 2, 0x1104, 0, 8);
    check_mesh_copy(7, 2, 0x20fc, 0, 8);
    vpt_set(&v, 0, 0x1000, NULL);
    assert(mesh_args(va + 4) && mesh_copies == 8);
    assert(errors == 7);  // two earlier errors, one remap, four rate-limited mesh reports
    v.len = 0x1800;
    assert(nvn_sparse_buffer_run(va + 0x1000, 0x1000, &p) == 0x800);
    assert(!nvn_sparse_buffer_run(va + 0x1800, 1, &p));
    // An untouched page of the same virtual pool never triggers placement on a new mapping.
    v.len = sizeof reservation;
    v.buffer_pages[0] = 1u << 1;
    vpt_set(&v, 0, 0x4000, phys);
    sparse_buffer_place(va, 0x4000, 0);
    assert(need == pa + 0x1000 && recorded == 96 + 0x3000);
    // Deny staging. A hole or bad second offset must leave both runs untouched.
    fail_staging = 1;
    vk.vkCmdUpdateBuffer = inline_update;
    sg[1].head = 0; seg_gen++;
    vpt_set(&v, 0x1000, 0x1000, NULL);
    uint32_t words[] = {7, 11, 13};
    write_dst = 0;
    buf_update(words, va + 0xffc, sizeof words);
    vpt_set(&v, 0x1000, 0x1000, (uint8_t *)(uintptr_t)src);
    sg[0].head = 2; seg_gen++;
    buf_update(words, va + 0xffc, sizeof words);
    assert(!inline_count && !write_dst && errors == 9);
    vpt_set(&v, 0x1000, 0x1000, phys + 0x3000);
    buf_update(words, va + 0xffc, sizeof words);
    assert(inline_count == 2 && write_dst == pa + 0x3000);
    assert(!memcmp(inline_bytes + 0xffc, words, 4) && !memcmp(inline_bytes + 0x3000, words + 1, 8));
    // A joined write can exceed the maximum size of one inline command.
    static uint8_t payload[65540];
    for (int i = 0; i < sizeof payload; i++) payload[i] = (i * 13 + i / 65536) & 255;
    sg[1].hi = pa + sizeof payload; seg_gen++;
    V.ub_join = 1;
    int changed;
    assert(ub_enqueue(&UB, pa, 65536, payload, 1, 1, &changed));
    assert(ub_enqueue(&UB, pa + 65536, 4, payload + 65536, 1, 1, &changed) && UB.n == 1);
    write_dst = 0;
    ub_flush();
    assert(!UB.n && !write_dst && inline_count == 4 && !memcmp(inline_bytes, payload, sizeof payload));
    free(UB.e[0].data);
    g_nvp = 0;
    assert(!nvn_sparse_buffer_run(va + 0x1000, 4, &p));
    free(v.buffer_pages);
    // Keep earlier demand, skip an absent leaf, stop at the first mapped page.
    enum { leaf = 1 << 21 };
    vpte *leaves[2] = {0};
    uint8_t *space = calloc(1, leaf + 0x8000);
    assert(space);
    uintptr_t large_va = (uintptr_t)space;
    struct vpool large = {.base=space, .len=leaf+0x8000, .size=leaf+0x8000, .pt=leaves};
    pool = &large;
    g_nvp = 1;
    vpt_set(&large, leaf, 4096, phys);
    recorded = 0;
    sparse_buffer_need(large_va, 1);
    sparse_buffer_need(large_va + 0x2004, leaf + 4096);
    assert(need == pa && recorded == 4096);
    assert(large.buffer_pages[0] == 0xfd && large.buffer_pages[leaf >> 15] == 0x0f);
    for (int i = 1; i < leaf >> 15; i++) assert(large.buffer_pages[i] == 255);
    free(large.buffer_pages);
    free(space);
    g_nvp = 0;
    free(leaves[1]);
    free(pt[0]);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "sparse.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                            "-pthread", *INCLUDES, "-I", GFX / 'vulkan', source, "-o", exe], check=True)
            subprocess.run([exe], check=True)

    def test_storage_view_window_and_gaps(self):
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef uint64_t VkBuffer, VkDeviceSize, VkDeviceMemory;
typedef struct { uint64_t resourceOffset, size; VkDeviceMemory memory; uint64_t memoryOffset; int flags; } VkSparseMemoryBind;
typedef struct { uintptr_t lo, hi; VkBuffer buf; uint32_t head; VkDeviceMemory mem; int fd_alias; uint64_t allocation, serial; } seg_t;
enum { GEO_BIND_MAX = 8, GEO_STORAGE = 2 };
static struct { uint64_t sb_range; } V = {1 << 27};
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static seg_t g_sg[2] = {{0x10000, 0x12000, 1, 0, 5, 0, 0x2000}, {0x20000, 0x21000, 2, 0, 6, 0, 0x1000}};
static int g_nsg = 2;
static uint64_t vka_mem_gen(void) { return 3; }
static int sg_find(uintptr_t a) { int k = -1; while (k + 1 < g_nsg && g_sg[k + 1].lo <= a) k++; return k; }
static uint64_t base = 1ull << 40, size, asked, bytes;
int nvn_sparse_extent(uint64_t a, uint64_t *lo, uint64_t *hi) { *lo = base; *hi = base + size; return a >= base && a < base + size; }
int vka_geometry_view(uint64_t a, uint64_t n, unsigned w, int kind, VkBuffer *b, VkDeviceSize *o) {
    assert(kind == GEO_STORAGE && n <= 1ull << 30); asked = a; bytes = n; *b = 9; *o = 0; return 1;
}
"""
        code += take('runtime/vulkan/vka_mem.c', 'geo_translate') + take('runtime/vulkan/vka_mem.c', 'vka_storage_view')
        code += r"""
int main(void) {
    // 0x10000 to 0x21000 is placed at both ends only. Storage keeps both ends at their own offsets; geometry refuses the view.
    uint64_t rows[1][3] = {{0x4000, 0x10000, 0x12000}}, gen;
    VkSparseMemoryBind b[8];
    unsigned n = 0; const char *why; int gaps = 0; uint64_t key;
    assert(!geo_translate(rows, 1, b, &n, &why, &gen, NULL, &key, 0) && !strcmp(why, "segment-gap"));
    n = 0;
    assert(geo_translate(rows, 1, b, &n, &why, &gen, &gaps, &key, 0) && gaps && n == 2 && gen == 3);
    assert(b[0].resourceOffset == 0x4000 && b[0].size == 0x2000 && b[0].memory == 5);
    assert(b[1].resourceOffset == 0x14000 && b[1].size == 0x1000 && b[1].memory == 6);
    // Neighbours share a window, each with a whole range behind it, up to the reservation's end.
    VkBuffer buf; VkDeviceSize off; uint64_t r = V.sb_range, first;
    size = 5 * r;
    assert(vka_storage_view(base + r + 0x140, r, &buf, &off) == r && off == 0x140 && asked == base + r && bytes == 2 * r);
    first = asked;
    assert(vka_storage_view(base + 2 * r - 16, r, &buf, &off) == r && asked == first && off == r - 16);
    assert(vka_storage_view(base + size - 64, r, &buf, &off) == 64 && asked + bytes == base + size);
    assert(!vka_storage_view(base + size, r, &buf, &off) && !vka_storage_view(base, 0, &buf, &off));
    V.sb_range = 1ull << 32; size = 3ull << 30;  // a driver with a 4 GiB range: the view stays within 1 GiB
    assert(vka_storage_view(base + 64, 1ull << 32, &buf, &off) == (1ull << 30) - 64);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "view.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined", "-pthread", source, "-o", exe], check=True)
            subprocess.run([exe], check=True)

    def test_idle_views_are_kept_until_their_memory_changes(self):
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static void VLOG(const char *f, ...) { (void)f; }
static int remake, keep = 1; static uint64_t frame;
#define VKA_ENV(name, value) (!strcmp(name, "DM_VK_GEO_REMAKE") ? remake : !strcmp(name, "DM_VK_GEO_SAME") ? keep : (value))
uint64_t vka_frame(void) { return frame; }
typedef uint64_t VkBuffer, VkDeviceSize, VkDeviceMemory;
typedef struct { uint64_t resourceOffset, size; VkDeviceMemory memory; uint64_t memoryOffset; int flags; } VkSparseMemoryBind;
typedef struct { int sType, flags; uint64_t size; int usage, sharingMode; } VkBufferCreateInfo;
typedef struct { uint64_t size, alignment; uint32_t memoryTypeBits; } VkMemoryRequirements;
typedef struct { uintptr_t lo, hi; VkBuffer buf; uint32_t head; VkDeviceMemory mem; int fd_alias; uint64_t allocation, serial; } seg_t;
enum { VK_NULL_HANDLE, GEO_BIND_MAX = 256, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO = 0, VK_BUFFER_CREATE_SPARSE_BINDING_BIT = 0, VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT = 0,
       VK_BUFFER_CREATE_SPARSE_ALIASED_BIT = 0, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT = 0, VK_BUFFER_USAGE_INDEX_BUFFER_BIT = 0, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT = 0,
       VK_BUFFER_USAGE_TRANSFER_SRC_BIT = 0, VK_SHARING_MODE_EXCLUSIVE = 0, PG = 4096, PAGES = 256, BUFS = 40000 };
static const uint64_t BASE = 1ull << 40;
static struct { uint64_t dev; unsigned guest_type; int sparse_geom, placed, fd_alias; struct { struct { uint64_t sparseAddressSpaceSize; } limits; } props; } V;
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static seg_t g_sg[1] = {{0x1000, 0x1000 + 65536ull * PG, 1, 0, 5, 0, 65536ull * PG, 1}};
static int g_nsg = 1;
static uint64_t gen = 1, seg = 1, fin = 1, fence = 1, done, va, page[PAGES], log_[65536];   // log_: the page each change touched
static struct { uint64_t lo, n, used, serial, page[PAGES]; int live; } B[BUFS];
static unsigned made, live;
static struct { uint64_t f; void (*fn)(void *); char d[64]; } Q[4096]; static int nq;
static uint64_t vka_mem_gen(void) { return seg; }
static uint64_t nvn_sparse_gen(void) { return gen; }
static uint64_t nvn_pool_fin(void) { return fin; }
static uint64_t vka_rp_fence(void) { return fence; }
static uint64_t vka_rp_prep_fence(void) { return fence; }
static uint64_t vka_fence_last(void) { return fence; }
static uint64_t vka_done(void) { return done; }
static int sg_find(uintptr_t a) { return a >= g_sg[0].lo ? 0 : -1; }
static uint64_t nvn_sparse_index_remaining(uint64_t a) { return BASE + PAGES * PG - a; }
static int vks_va_take(uint64_t n) { if (va + n > V.props.limits.sparseAddressSpaceSize) return 0; va += n; return 1; }
static void vks_va_give(uint64_t n) { assert(va >= n); va -= n; }
static uint64_t vks_va_free(void) { return V.props.limits.sparseAddressSpaceSize - va; }
static int vka_after_copy(uint64_t f, void (*fn)(void *), void *d, size_t n) { assert(nq < 4096 && n <= 64); Q[nq].f = f; Q[nq].fn = fn; memcpy(Q[nq++].d, d, n); return 1; }
static int vka_geometry_queue(VkBuffer b, const VkSparseMemoryBind *s, unsigned n) { (void)s; return B[b].live && n; }
int nvn_geometry_walk(uint64_t a, uint64_t n, uint64_t (*r)[3], unsigned cap, uint64_t *m) { *m = n;
    // each page's row carries its content's version in the physical address (one segment covers them all)
    unsigned k = 0; for (uint64_t i = 0; i < n; i += PG) { uint64_t p = 0x1000 + (page[(a - BASE + i) / PG] % 65536) * PG;
        if (k && r[k - 1][1] + r[k - 1][2] == p) r[k - 1][2] += PG; else { assert(k < cap); r[k][0] = i; r[k][1] = p; r[k++][2] = PG; } }
    return (int)k; }
int nvn_geometry_disjoint(uint64_t lo, uint64_t hi, uint64_t *v) {
    if (gen - *v > 64) return 0;
    for (uint64_t g = *v + 1; g <= gen; g++) if (BASE + log_[g] * PG >= lo && BASE + log_[g] * PG < hi) return 0;
    *v = gen; return 1;
}
static int churn;   // 1: memory is placed, 2: a pool is freed while a view is made
static int nvn_sparse_buffer_candidate(uint64_t a) { return a >= BASE; }
static int vka_geometry_capable(void) { return 1; }
void nvn_geometry_retry(int on) { (void)on; }
static int create(uint64_t d, const VkBufferCreateInfo *i, void *x, VkBuffer *b) { (void)d; (void)x; seg += churn == 1; fin += churn == 2; *b = ++made; assert(made < BUFS); B[made].n = i->size; B[made].live = 1; live++; return 0; }
static void destroy(uint64_t d, VkBuffer b, void *x) { (void)d; (void)x; assert(B[b].live && B[b].used <= done); B[b].live = 0; live--; }
static void needs(uint64_t d, VkBuffer b, VkMemoryRequirements *m) { (void)d; *m = (VkMemoryRequirements){B[b].n, 4096, 1}; }
static struct { int (*vkCreateBuffer)(uint64_t, const VkBufferCreateInfo *, void *, VkBuffer *); void (*vkDestroyBuffer)(uint64_t, VkBuffer, void *);
                void (*vkGetBufferMemoryRequirements)(uint64_t, VkBuffer, VkMemoryRequirements *); } vk = {create, destroy, needs};
""" + 'static int geo_same(geo_view *c, int try);\n'.join(take('runtime/vulkan/vka_mem.c', names) for names in ('GEO_KINDS geo_disjoint geo_view geo_link geo_resource geo_links geo_mu geo_active geo_reasons GEO_N geo_samples geo_total', 'geo_current geo_refresh GEO_IDLE geo_sweep '
        'vka_geometry_stats geo_track geo_changed geo_release geo_retain geo_translate geo_notice geo_same geo_unfit geo_create geo_resolve geo_last vka_geometry_view')) + r"""
static VkBuffer use(unsigned p, unsigned n) {   // a view of n pages at p, checked against the memory of this moment
    VkBuffer b; VkDeviceSize o; unsigned was = made;
    int r = geo_resolve(BASE + p * PG, n * PG, 1, GEO_STORAGE, &b, &o, fence, fin); if (r != 1) return 0;
    assert(B[b].live);
    if (made != was) { B[b].lo = p - o / PG; memcpy(B[b].page, page, sizeof page); B[b].serial = g_sg[0].serial; }
    assert(B[b].serial == g_sg[0].serial && B[b].lo * PG + o == p * PG && o + n * PG <= B[b].n);
    for (unsigned i = p; i < p + n; i++) assert(B[b].page[i] == page[i]);
    B[b].used = fence; return b;
}
static void finish(uint64_t f) {   // the GPU is through with fence f
    int k = 0; done = f; int n = nq; nq = 0;
    for (; k < n; k++) if (Q[k].f <= f) Q[k].fn(Q[k].d); else Q[nq++] = Q[k];
}
static void place(void) { g_sg[0].serial = ++seg; }
static void remap(unsigned p) { log_[++gen] = p; page[p] = gen; }
int main(void) {
    V.props.limits.sparseAddressSpaceSize = 4096 * PG;
    VkBuffer a = use(10, 4); assert(a);
    finish(fence++); assert(use(10, 4) == a);              // the GPU caught up: the view is still there
    finish(fence++); remap(100); assert(use(10, 4) == a);  // a change elsewhere
    remap(12); VkBuffer b = use(10, 4); assert(b && b != a && B[a].live);   // one inside it, while the GPU still reads the old view
    finish(fence++); assert(!B[a].live && B[b].live);
    remake = 3; frame = 2; assert(use(10, 4) == b);         // DM_VK_GEO_REMAKE: not old enough yet
    fence++; frame = 3; VkBuffer c = use(10, 4); assert(c && c != b && B[b].live);   // remade though its pages stand, while the GPU still reads the old one
    finish(fence++); assert(!B[b].live && B[c].live); frame = 5; assert(use(10, 4) == c); finish(fence++); remake = 0; frame = 99; assert(use(10, 4) == c); finish(fence++); b = c;
    seg++; assert(use(10, 4) == b); fin++; assert(use(10, 4) == b); finish(fence++); assert(B[b].live && geo_kept);   // memory placed or freed elsewhere, a pool finalized: still the same memory
    keep = 0; seg++; c = use(10, 4); assert(c != b); finish(fence++); assert(!B[b].live); keep = 1; b = c;            // DM_VK_GEO_SAME=0: made again
    pthread_rwlock_wrlock(&g_rw); assert(geo_same(&(geo_view){.lo = BASE, .hi = BASE + PG}, 1) == -1); pthread_rwlock_unlock(&g_rw);   // the table is busy: not waited for
    place(); assert(use(10, 4) != b); finish(fence++); assert(!B[b].live && geo_differs);   // its own memory went, and came back at the same address with the same handle
    place(); vka_geometry_stats(0); assert(!live && !va);                    // no use since: nothing stays pinned
    for (unsigned i = 0; i < 100; i++) { assert(use(i, 1 + i % 3)); finish(fence++); assert(live <= 32); }
    keep = 0; for (churn = 1; churn < 3; churn++) {                  // something changes during every try: a whole view all the same, for this use alone
        VkBuffer s, t; VkDeviceSize o; assert(vka_geometry_view(BASE + 10 * PG, 4 * PG, 1, GEO_STORAGE, &s, &o) == 1 && B[s].live && B[s].n >= 4 * PG && !o); B[s].used = fence;
        assert(!vka_geometry_view(BASE + 10 * PG, 4 * PG, 1, 0, &t, &o));   // vertex views keep their rule
        finish(fence++); vka_geometry_stats(0); assert(!B[s].live);
    }
    churn = 0; keep = 1;
    vka_geometry_stats(0); V.props.limits.sparseAddressSpaceSize = va; V.props.limits.sparseAddressSpaceSize += 8 * PG;
    assert(use(0, 200) == 0 && !live && !va);              // short of address space: idle views go first (this one never fits)
    V.props.limits.sparseAddressSpaceSize = 100 * PG;
    assert(use(0, 40)); finish(fence++); assert(live); assert(use(100, 30)); finish(fence++); assert(!live);   // over half of it: left to sparse images
    V.props.limits.sparseAddressSpaceSize = 600 * PG; srand(1);
    for (int i = 0; i < 60000; i++) {
        int k = rand() % 100;
        if (k < 70) { unsigned p = rand() % 24 * 8; use(p, 8 + rand() % 3 * 8); }
        else if (k < 80) { fence++; if (nq > 3000) finish(fence - 1); }
        else if (k < 95) { if (fence - 1 > done) finish(done + 1 + rand() % (fence - 1 - done)); }
        else if (k < 98) { if (gen < 65535) remap(rand() % PAGES); }
        else if (k == 98) { if (!(rand() % 4)) { if (rand() % 4) seg++; else place(); } } else if (!(rand() % 8)) fin++;
        assert(va <= 600 * PG && live <= 64 + geo_untracked);
    }
    finish(fence++); place(); vka_geometry_stats(0); assert(!live && !va && !geo_active && !geo_active_bytes);
    assert(geo_shared > 1000 && made > 100 && geo_kept > 100 && geo_differs > 10);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp, "test.c"), Path(tmp, "test")
            source.write_text(code)
            subprocess.run(["clang", "-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
                            "-pthread", str(source), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_page_walks_follow_remaps(self):
        """The walks step over runs of pages counted per leaf. After any mapping they must find what a look at every page finds."""
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define die(...) abort()
typedef void pool_t;
"""
        code += structures
        code += sparse[sparse.index("static const vpte *vpt_get("):sparse.index("int vpool_map(")]
        code += "static struct vpool *vpool_at(const void *pool, uint64_t a) { return a >= (uintptr_t)g_vp[0]->base ? g_vp[0] : NULL; }\n"
        code += modes
        code += function(sparse, "uint64_t sparse_run(") + function(sparse, "int nvn_sparse_runs(") + function(sparse, "int nvn_geometry_walk(")
        code += r"""
enum { PAGES = 4 * VPT_LEAF + 37, ROWS = PAGES };   // the pool ends inside a leaf
#define BASE 0x40000000ull
static uint64_t want[PAGES], rows[ROWS][3], got[PAGES];
static void spread(int n, uint64_t base) {   // rows back to one physical address per page
    memset(got, 0, sizeof got);
    for (int i = 0; i < n; i++) {
        if (i) assert(rows[i][0] > rows[i - 1][0] + rows[i - 1][2] || rows[i][1] != rows[i - 1][1] + rows[i - 1][2] || rows[i][0] != rows[i - 1][0] + rows[i - 1][2]);   // runs are whole
        for (uint64_t o = 0; o < rows[i][2]; o += 4096) got[(rows[i][0] - base + o) >> 12] = rows[i][1] + o;
    }
}
int main(void) {
    static vpte *leaves[PAGES / VPT_LEAF + 1];
    struct vpool v = {.base = (uint8_t *)(uintptr_t)BASE, .len = PAGES * 4096ull, .size = PAGES * 4096ull, .pt = leaves}, *list = &v;
    g_vp = &list; g_nvp = 1; srand(781);
    for (int round = 0; round < 400; round++) {
        int at = rand() % PAGES, n = 1 + rand() % (round % 3 ? 40 : PAGES - at); if (n > PAGES - at) n = PAGES - at;
        uint64_t to = rand() % 4 ? 0x100000000ull + (uint64_t)(rand() % 3 ? at : rand() % PAGES) * 4096 : 0;   // often the pages next to what is there already
        vpt_set(&v, at * 4096ull, n * 4096ull, (uint8_t *)(uintptr_t)to);
        for (int i = 0; i < n; i++) want[at + i] = to ? to + i * 4096ull : 0;
        int k = nvn_sparse_runs(rows, ROWS); assert(k <= ROWS); spread(k, BASE); assert(!memcmp(got, want, sizeof got));
        int lo = rand() % PAGES, len = 1 + rand() % (PAGES - lo); uint64_t mapped, count = 0;
        k = nvn_geometry_walk(BASE + lo * 4096ull, len * 4096ull, rows, ROWS, &mapped); assert(k >= 0); spread(k, 0);
        for (int i = 0; i < len; i++) { assert(got[i] == want[lo + i]); count += want[lo + i] != 0; }
        assert(mapped == count * 4096);
        for (int j = 0; j < 40; j++) {
            uint64_t o = (uint64_t)rand() % (PAGES * 4096ull), ask = 1 + (uint64_t)rand() % (PAGES * 4096ull), p = 0, off = o & 4095;
            uint64_t run = sparse_run(BASE + o, ask, &p, BUF_REPLAY), full = 0;
            for (uint64_t i = o >> 12; i < PAGES && want[i] && want[i] == want[o >> 12] + (i - (o >> 12)) * 4096; i++) full += 4096;
            full = full ? full - off : 0; if (full > ask) full = ask;
            assert(run == full && (!run || p == want[o >> 12] + off));
        }
    }
    for (int i = 0; i <= PAGES / VPT_LEAF; i++) free(leaves[i]);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "walk.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined", "-pthread", source, "-o", exe], check=True)
            subprocess.run([exe], check=True)

    def test_pointer_table_covers_virtual_pages(self):
        """Shaders follow raw pointers through the table of vka_mem_chunks: a mapped virtual page must lead to its physical memory, at every address of its run."""
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define die(...) abort()
static int reds;
#define VRED_ONCE(...) (reds++)
#define DMSH_GMEM_MAP_ENTRIES 16
typedef void pool_t;
typedef struct { uintptr_t lo, hi; uint64_t bda; } seg_t;
static seg_t g_sg[3];
static int g_nsg = 3;
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
"""
        code = code.replace("typedef void pool_t;", "typedef void pool_t;\n" + structures)
        code += sparse[sparse.index("static const vpte *vpt_get("):sparse.index("int vpool_map(")]
        code += function(sparse, "int nvn_sparse_runs(")
        code += "\nuint64_t nvn_sparse_gen(void) { return atomic_load(&g_vp_gen); }\n"
        code += take('runtime/vulkan/vka_mem.c', 'sg_find') + take('runtime/vulkan/vka_mem.c', 'vka_mem_chunks')
        code += r"""
static uint64_t lo[16], hi[16], bda[16];
static uint64_t device(uint64_t a, int n) { for (int i = 0; i < n; i++) if (a >= lo[i] && a < hi[i]) return bda[i] + (a - lo[i]); return 0; }
int main(void) {
    // Two physical pools placed at 0x100000 (4 pages) and 0x104000 (2 pages, another device address), a third above the reservations.
    g_sg[0] = (seg_t){0x100000, 0x104000, 0xA0000000};
    g_sg[1] = (seg_t){0x104000, 0x106000, 0xB0000000};
    g_sg[2] = (seg_t){0x90000000, 0x90001000, 0xC0000000};
    static vpte *pages[2][8];
    struct vpool v[2] = {{0}, {0}};
    for (int k = 0; k < 2; k++) {
        v[k].base = (uint8_t *)(uintptr_t)(0x40000000 + 0x10000000ull * k); v[k].len = v[k].size = 0x1000000; v[k].pt = pages[k];
    }
    g_vp = (struct vpool *[]){&v[0], &v[1]}; g_nvp = 2;
    uint64_t a = 0x40000000, b = 0x50000000;
    assert(vka_mem_chunks(lo, hi, bda, 15) == 3 && !device(a, 3));   // nothing mapped: the placed segments alone
    vpt_set(&v[0], 0x1000, 0x5000, (uint8_t *)0x101000);     // across both segments
    vpt_set(&v[0], 0x400000, 0x1000, (uint8_t *)0x100000);   // a second address of a placed page, after an absent leaf
    vpt_set(&v[1], 0x0, 0x3000, (uint8_t *)0x105000);        // one page placed, two not yet
    int n = vka_mem_chunks(lo, hi, bda, 15);
    assert(n == 7);
    for (int i = 1; i < n; i++) assert(hi[i - 1] <= lo[i]);   // sorted and disjoint: the shader searches it
    assert(device(0x100040, n) == 0xA0000040 && device(0x90000000, n) == 0xC0000000);
    assert(!device(a, n) && device(a + 0x1000, n) == 0xA0001000 && device(a + 0x3ffc, n) == 0xA0003ffc);
    assert(device(a + 0x4000, n) == 0xB0000000 && device(a + 0x5fff, n) == 0xB0001fff && !device(a + 0x6000, n));
    assert(device(a + 0x400010, n) == 0xA0000010);
    assert(device(b + 8, n) == 0xB0001008 && !device(b + 0x1000, n) && !device(b + 0x2000, n));
    vpt_set(&v[0], 0x2000, 0x1000, NULL);   // an unmapped page leads nowhere
    n = vka_mem_chunks(lo, hi, bda, 15);
    assert(!device(a + 0x2000, n) && device(a + 0x3000, n) == 0xA0003000);
    // Out of entries: every placed segment stays, some virtual runs do not, and it is reported.
    n = vka_mem_chunks(lo, hi, bda, 4);
    assert(n == 4 && reds && device(0x100000, n) && device(0x104000, n) && device(0x90000000, n));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "table.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined", "-pthread", source, "-o", exe], check=True)
            subprocess.run([exe], check=True)

    def test_buffer_address_places_its_pages(self):
        """A shader can write a buffer through its address before any command names the pages."""
        nvn = whole(GFX / "nvn/hle_nvn.c")
        code = r"""
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#define __ANDROID__ 1
int vka_ind_watch(void) { return 0; }
uint64_t vka_frame(void) { return 0; }
#define DM_GAME_APP_POOL (1ull << 30)
#define NVN_MEMORY_POOL_FLAGS_VIRTUAL 0x200
#define NVN_MEMORY_POOL_FLAGS_PHYSICAL 0x100
#define MAGIC(a, b, c, d) 1
#define FITS(a, b)
#define NVN(name, ret, ...) ret name(__VA_ARGS__)
#define LOG(...)
#define LOGQ(...)
#define ONCE_LOGQ(...)
#define OLOG(...)
#define die(...) abort()
#define mtl_pool_del(...)
#define mtl_pool_add(...)
#define shp_bind(...)
#define shp_skip(...) 0
#define pc_use(...)
typedef int NVNboolean;
typedef uintptr_t NVNbufferAddress;
typedef void NVNdevice;
typedef void NVNmappingRequest;
"""
        obj = (GFX / 'gpu/nvn_obj.h').read_text()
        code += next(line.split("FITS(")[0] for line in obj.splitlines() if "} pool_t;" in line)
        code += r"""
typedef pool_t NVNmemoryPool;
static _Atomic uintptr_t g_vp_lo = UINTPTR_MAX, g_vp_hi;
static uint64_t fin;
static uint64_t pool_fin(void) { return fin; }
static uint8_t mem[65536] __attribute__((aligned(16384)));
static uint8_t placed[16];   // one per physical page
static int asks;
#define pool_need_soon(p, addr, n, why) mtl_pool_need(addr, n, why)
#define vka_pool_need_virtual mtl_pool_need
static void mtl_pool_need(const void *p, uint64_t n, const char *why) {
    if ((const uint8_t *)p < mem || (const uint8_t *)p >= mem + sizeof mem) return;   // a virtual address: no pool there
    asks++;
    for (uint64_t o = (uint64_t)((const uint8_t *)p - mem), e = o + n; o < e; o += 4096) placed[o >> 12] = 1;
}
static void sparse_buffer_address(uint64_t a, uint64_t n);
"""
        i = nvn.index("typedef struct { NVNdevice *dev; const pool_t *pool; int64_t off;")
        code += "typedef struct { uint64_t w[8]; } NVNbuffer, NVNbufferBuilder;\n"
        code += nvn[i:nvn.index("#define BB(b)", i)] + "#define BF(b) ((const buf_t *)(b))\n"
        code += header[header.index("typedef struct { NVNmemoryPool *phys;"):header.index("enum { NVRUN =")] + structures
        code += header[header.index("static inline struct vpool *vpool_of("):header.index("int vpool_map(")]
        code += sparse[sparse.index("static const vpte *vpt_get("):sparse.index("// Whether the host can read")]
        code += 'void sparse_buffer_place(uint64_t a, uint64_t n, int record);\n' + take('runtime/nvn/hle_nvn.c', 'g_cvp vpool_reserve vpool_drop vpool_release vrun_set sparse_prepare_map nvnMemoryPoolMapVirtual')
        code += function(sparse, "static struct vpool *vpool_at(")
        code += modes + function(sparse, "uint64_t sparse_run(")
        code += take('runtime/nvn/hle_nvn.c', 'sparse_buffer_place')
        code += take('runtime/nvn/hle_nvn.c', 'sparse_buffer_need')
        if "void sparse_buffer_address(uint64_t a, uint64_t n) {" in nvn:
            code += take('runtime/nvn/hle_nvn.c', 'sparse_buffer_address')
        code += take('runtime/nvn/hle_nvn.c', 'nvnBufferInitialize') + take('runtime/nvn/hle_nvn.c', 'nvnBufferGetAddress')
        code += r"""
static void expect(const char *want) { for (int i = 0; i < 16; i++) assert(placed[i] == (want[i] == '1')); }
int main(void) {
    pool_t physical = {.mem=mem, .size=sizeof mem}, pool = {.flags=0x200, .size=sizeof mem};
    pool.mem = vpool_reserve(&pool);
    // The game makes a buffer and takes its address before it maps any page.
    buf_builder_t build = {.pool=&pool, .off=0x4000, .size=0x4000};
    NVNbuffer first, second;
    assert(nvnBufferInitialize(&first, (void *)&build));
    uintptr_t address = nvnBufferGetAddress(&first);
    assert(address == (uintptr_t)pool.mem + 0x4000);
    expect("0000000000000000");
    // One batch: a texture's pages at 0, the buffer's at 0x4000, other pages at 0x8000.
    map_req map[] = {{&physical, 0x8000, 0, 0x4000, 0, 0}, {&physical, 0, 0x4000, 0x4000, 0, 0}, {&physical, 0x4000, 0x8000, 0x4000, 0, 0}};
    assert(nvnMemoryPoolMapVirtual(&pool, 3, map));
    assert(nvnBufferGetAddress(&first) == address);
    expect("1111000000000000");   // the buffer's pages, and no texture page
    // A buffer made over pages that are mapped already.
    build.off = 0x8000; build.size = 0x2000;
    assert(nvnBufferInitialize(&second, (void *)&build));
    expect("1111110000000000");
    // Games move a buffer by writing its offset (issue #723).
    ((buf_t *)&second)->off = 0xa000;
    assert(nvnBufferGetAddress(&second) == (uintptr_t)pool.mem + 0xa000);
    expect("1111111100000000");
    // New backing for the first buffer is placed as it is mapped.
    map[1].poff = 0xc000;
    assert(nvnMemoryPoolMapVirtual(&pool, 1, map + 1));
    expect("1111111100001111");
    // Asking again costs nothing until a pool goes away. (Once first: the other buffer may have taken this one's slot of the cache, by its address)
    nvnBufferGetAddress(&first);
    int before = asks;
    for (int i = 0; i < 100; i++) nvnBufferGetAddress(&first);
    assert(asks == before);
    fin++;
    nvnBufferGetAddress(&first);
    assert(asks > before);
    vpool_release(&pool);
    // A pool mapped whole before any address was taken keeps the direct alias.
    pool = (pool_t){.flags=0x200, .size=sizeof mem};
    pool.mem = vpool_reserve(&pool);
    build.off = 0;
    assert(nvnBufferInitialize(&first, (void *)&build));
    map_req whole = {&physical, 0, 0, sizeof mem, 0, 0};
    assert(nvnMemoryPoolMapVirtual(&pool, 1, &whole));
    assert(!pool.vp && nvnBufferGetAddress(&first) == (uintptr_t)mem);
    free(g_vp);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "buffer.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
                            "-pthread", source, "-o", exe], check=True)
            subprocess.run([exe], check=True)

    def test_texture_before_full_map(self):
        nvn = whole(GFX / "nvn/hle_nvn.c")
        code = r"""
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#define __ANDROID__ 1
int vka_ind_watch(void) { return 0; }
uint64_t vka_frame(void) { return 0; }
static uint64_t pool_fin(void) { return 0; }
#define DM_GAME_APP_POOL (1ull << 30)
#define NVN_MEMORY_POOL_FLAGS_VIRTUAL 0x200
#define NVN(name, ret, ...) ret name(__VA_ARGS__)
#define LOG(...)
#define LOGQ(...)
#define die(...) abort()
#define mtl_pool_del(...)
#define mtl_pool_add(...)
#define mtl_pool_need(...)
#define vka_pool_need_virtual(...)
#define shp_bind(...)
#define pc_use(...) check_published()
typedef int NVNboolean;
typedef uintptr_t NVNtextureAddress;
"""
        obj = (GFX / 'gpu/nvn_obj.h').read_text()
        code += next(line.split("FITS(")[0] for line in obj.splitlines() if "} pool_t;" in line)
        code += r"""
typedef pool_t NVNmemoryPool;
typedef struct { const pool_t *pool; int64_t off; uint8_t *mem; uint8_t storage_extended : 1; } NVNtexture;
#define CTX(t) (t)
typedef NVNtexture tex_t;
typedef void NVNmappingRequest;
static pool_t *observed;
static uint8_t *expected;
static void check_published(void) {
    // The first callback after the mapping lock is released can already see the pool.
    if (observed) assert(observed->mem == expected);
}
static _Atomic uintptr_t g_vp_lo = UINTPTR_MAX, g_vp_hi;
static void sparse_buffer_place(uint64_t a, uint64_t n, int record) { abort(); }
"""
        code += header[header.index("typedef struct { NVNmemoryPool *phys;"):header.index("enum { NVRUN =")] + structures
        code += header[header.index("static inline struct vpool *vpool_of("):header.index("int vpool_map(")]
        code += sparse[sparse.index("static const vpte *vpt_get("):sparse.index("// Whether the host can read")]
        code += 'void sparse_buffer_place(uint64_t a, uint64_t n, int record);\n' + take('runtime/nvn/hle_nvn.c', 'g_cvp vpool_reserve vpool_drop vpool_release vrun_set sparse_prepare_map nvnMemoryPoolMapVirtual')
        code += function(sparse, "static struct vpool *vpool_at(")
        code += function(sparse, "static inline uint64_t copy_pages(")
        code += function(sparse, "uint64_t nvn_sparse_copy(")
        i = nvn.index("nvn_tex_layout(&o->d, &o->L);", nvn.index("NVN(nvnTextureInitialize,"))
        code += "static void capture(tex_t *o, const tex_t *s) {\n"
        code += nvn[nvn.index("\n", i):nvn.index("    {   // A texture whose format", i)] + "}\n"
        i = nvn.index("NVN(nvnTextureGetTextureAddress,")
        code += nvn[i:nvn.index("\n", i)]
        code += r"""
int main(void) {
    _Alignas(16384) uint8_t mem[65536] = {0};
    mem[4096] = 73; mem[0] = 29;
    pool_t physical = {.mem=mem, .size=sizeof mem};
    pool_t pool = {.flags=0x200, .size=sizeof mem};
    map_req map = {&physical, 0, 0, sizeof mem, 0, 0};
    pool.mem = vpool_reserve(&pool);
    observed = &pool; expected = mem;
    assert(pool.mem && nvnMemoryPoolMapVirtual(&pool, 1, &map));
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
    assert(nvnMemoryPoolMapVirtual(&pool, 1, &map));
    assert(a == nvnTextureGetTextureAddress(&t));
    assert(pool.vp && !pool.vp->buffer_pages);
    uint8_t value;
    assert(!nvn_sparse_copy(saved.pool, &value, a, 1) && value == 73);
    map = (map_req){&physical, 0, 4096, 4096, 0, 0};
    assert(nvnMemoryPoolMapVirtual(&pool, 1, &map));
    assert(!nvn_sparse_copy(saved.pool, &value, a, 1) && value == 29);
    map.phys = NULL;
    assert(nvnMemoryPoolMapVirtual(&pool, 1, &map));
    assert(nvn_sparse_copy(saved.pool, &value, a, 1) == 1 && value == 0);
    vpool_release(&pool);
    assert(!g_nvp);
    // A rejected whole mapping must keep the reservation intact for the next request.
    pool.mem = vpool_reserve(&pool);
    uint8_t *reservation = pool.mem;
    map = (map_req){&physical, 4096, 0, sizeof mem, 0, 0};
    assert(reservation && !nvnMemoryPoolMapVirtual(&pool, 1, &map));
    assert(pool.vp && pool.mem == reservation);
    map.poff = 0;
    assert(nvnMemoryPoolMapVirtual(&pool, 1, &map));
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
        map_req seq[] = {{&physical, 0, 0, sizeof mem, 0, 0}, {test == 1 ? &other : NULL, 0, 4096, 4096, 0, 0}};
        assert(nvnMemoryPoolMapVirtual(&pool, 2, seq));
        assert(pool.vp && pool.mem == reservation);
        for (int rebind = 0; rebind < 2; ++rebind) {
            int backed = test == 1 || rebind;
            if (rebind) {
                seq[1].phys = &other;
                assert(nvnMemoryPoolMapVirtual(&pool, 1, seq+1));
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
    map_req same[] = {{&physical, 0, 0, sizeof mem, 0, 0}, {&physical, 4096, 4096, 4096, 0, 0}};
    assert(pool.mem && nvnMemoryPoolMapVirtual(&pool, 2, same));
    assert(!pool.vp && pool.mem == mem);
    // Moving the same pool's pages to a different offset needs the page table.
    pool.mem = vpool_reserve(&pool);
    same[1].poff = 0;
    mem[0] = 17;
    assert(pool.mem && nvnMemoryPoolMapVirtual(&pool, 2, same));
    assert(pool.vp && !nvn_sparse_copy(&pool, &value, (uintptr_t)pool.mem + 4096, 1) && value == 17);
    same[1].size = UINT64_MAX - 4095;
    assert(!nvnMemoryPoolMapVirtual(&pool, 1, same+1));
    assert(!nvn_sparse_copy(&pool, &value, (uintptr_t)pool.mem + 4096, 1) && value == 17);
    vpool_release(&pool);
    free(g_vp);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "virtual.c"
            source.write_text(code)
            exe = source.with_suffix("")
            subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                            "-pthread", source, "-o", exe], check=True)
            subprocess.run([exe], check=True)
