#define DM_VK_GEOM_TRIAL 1
#define DM_VK_SPARSE_GEOMETRY 1
#include "memory_host.h"
#include "gpu/nvn_sparse.c"
#include "hle_nvn_parts.h"
#ifdef __APPLE__
#define __builtin_thread_pointer() ((void *)pthread_self())
#endif
#include "vka_mem.c"
#define BUF(n) ((VkBuffer)(uintptr_t)(n))
static int errors, copies;
#undef VRED
#undef VRED_ONCE
#define VRED(...) ((void)++errors)
#define VRED_ONCE VRED
#define vka_storage_view test_view
// A continuous view of the whole reservation (vka_mem.c vka_storage_view), or none.
static uint64_t view_lo, view_hi, fence = 1;
static int views, capable = 1;
static uint64_t vka_storage_view(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) {
    views++;
    if (a < view_lo || a >= view_hi) return 0;
    *b = BUF(9); *o = a - view_lo;
    return n < view_hi - a ? n : view_hi - a;
}
static uint64_t need, recorded, copied;
#define vka_pool_need_virtual note_placement
static void note_placement(const void *p, uint64_t n, const char *why) {
    assert(!pthread_mutex_trylock(&g_vp_mu));
    pthread_mutex_unlock(&g_vp_mu);
    need = (uintptr_t)p;
    recorded += n;
}

#include "hle_nvncmd.c"
#undef vka_pool_need_virtual
#include "vka_draw_parts.h"
#define g_ps replay_ps
#include "vka_exec_parts.h"
VkCommandBuffer g_cb = (VkCommandBuffer)1, g_draw_cb = (VkCommandBuffer)1;
static void copy(VkCommandBuffer cb, VkBuffer a, VkBuffer b, uint32_t n, const VkBufferCopy *c) {
    assert(a == BUF(1) && b == BUF(2) && n == 1 && c->srcOffset == copied);
    copied += c->size; copies++;
}
static VkBuffer mesh_src[8];
static VkBufferCopy mesh_region[8];
static int mesh_copies;
static void mesh_copy(VkCommandBuffer cb, VkBuffer a, VkBuffer b, uint32_t n, const VkBufferCopy *c) {
    assert(cb == g_cb && b == BUF(3) && n == 1 && mesh_copies < 8);
    mesh_src[mesh_copies] = a;
    mesh_region[mesh_copies++] = *c;
}
static void check_mesh_copy(int i, VkBuffer buf, uint64_t offset, int word, int bytes) {
    assert(i < mesh_copies && mesh_src[i] == buf);
    assert(mesh_region[i].srcOffset == offset && mesh_region[i].size == bytes);
    assert(mesh_region[i].dstOffset == 64 + 4 * (2 * VKA_MEMU_REC_WORDS + VKA_MEMU_R_COUNT + word));
}
static uint64_t filled, updated, fill_offset, update_offset, zeroed, zero_offset;
static void update_word(VkCommandBuffer cb, VkBuffer b, uint64_t o, uint64_t n, const void *data) {
    assert(cb == g_cb && b == BUF(2) && n == 4 && *(const uint32_t *)data == 42);
    updated += n; update_offset = o;
}
static void fill(VkCommandBuffer cb, VkBuffer b, uint64_t o, uint64_t n, uint32_t v) {
    assert(cb == g_cb && b == BUF(2) && !(o & 3) && n);
    if (!v) { zeroed += n; zero_offset = o; return; }   // the zeros of an unmapped page
    assert(v == 42); filled += n; fill_offset = o;
}
static int fail_staging, inline_count;
static uint8_t inline_bytes[65540];
static void inline_update(VkCommandBuffer cb, VkBuffer b, uint64_t o, uint64_t n, const void *data) {
    assert(cb == g_cb && b == BUF(2) && !((o | n) & 3) && n && n <= 65536 && o + n <= sizeof inline_bytes);
    memcpy(inline_bytes + o, data, n);
    inline_count++;
}
static uint8_t scratch[64], *arguments;
static int passes, barriers, gather_copies;
#define vka_scratch_indirect(n,s) vka_scratch(n,4,s)

static uint64_t pending;
#define vka_ub_overlaps test_pending
#define vka_rp_end finish_pass
#undef vka_barrier
static int vka_ub_overlaps(uint64_t a, uint64_t n) { return pending >= a && pending - a < n; }
static void vka_rp_end(void) { assert(R.on); R.on = 0; passes++; }
static void vka_barrier(VkCommandBuffer cb) { assert(cb == g_cb && !R.on); barriers++; }
static void gather_copy(VkCommandBuffer cb, VkBuffer a, VkBuffer b, uint32_t n, const VkBufferCopy *c) {
    assert(cb == g_cb && a == BUF(2) && b == BUF(1) && !R.on && (barriers & 1));
    for (int i = 0; i < n; i++) {
        assert(c[i].dstOffset + c[i].size <= sizeof scratch && c[i].srcOffset + c[i].size <= 0x5000);
        memcpy(scratch + c[i].dstOffset, arguments + c[i].srcOffset, c[i].size);
        gather_copies++;
    }
}
int vka_scratch(uint64_t n, uint64_t align, vka_span *s) {
    if (fail_staging) return 0;
    assert(n <= sizeof scratch); *s = (vka_span){BUF(1), scratch, 0}; return 1;
}
#define vka_tex_gw_fill(d,n,v) (write_dst = (d))
#define vka_tex_gw_update(d,n,data) (write_dst = (d))
static uint64_t write_dst;
#define vka_tex_gw_copy(cb,s,d,n) (write_dst = (d))
uint64_t vka_rp_fence(void) { return fence; }
uint64_t vka_rp_prep_fence(void) { return fence; }
uint64_t vka_done(void) { return 0; }
uint64_t vka_fence_last(void) { return fence; }
uint64_t nvn_pool_fin(void) { return 0; }

uint64_t vka_frame(void) { return 0; }
#define vka_after_copy(...) (abort(), 0)
#define vka_geometry_queue(...) (abort(), 0)
#define vks_va_free() (abort(), 0ull)
#define vks_va_give(n) abort()
#define vks_va_take(n) (abort(), 0)
#define vka_geometry_capable() capable
#include "vka_memgeo.c"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "vka_drawbind.c"
#define vka_rw_pre(...) ((void)0)
#define vka_rw_point(...) ((void)0)
#include "vka_indirect.c"
#include "vka_drawmesh.c"
#include "vka_copy.c"
#include "vka_crumbs.c"
#undef vka_rp_end
#undef vka_ub_overlaps
#include "vka_pass.c"

static int mesh_args(uint64_t address) {
    return !memu_copy_args(address, BUF(3), 64 + 4 * (2 * VKA_MEMU_REC_WORDS + VKA_MEMU_R_COUNT));
}

int main(void) {
    V.sb_range = 65536;
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP;
    vk.vkCmdCopyBuffer = copy;
    vk.vkCmdUpdateBuffer = update_word;
    vk.vkCmdFillBuffer = fill;
    seg_t sg[2];
    g_sg = sg;
    g_nsg = 2;
    g_rlc_tp = __builtin_thread_pointer();
    _Alignas(4096) uint8_t phys[0x5000], reservation[0x4000];   // (a pool starts at a page)
    const uint64_t va = (uintptr_t)reservation, pa = (uintptr_t)phys, src = 0x10000000ull;
    vpte *pt[] = {NULL};
    struct vpool v = {.base=reservation, .len=sizeof reservation, .size=sizeof reservation, .pt=pt};
    struct vpool *pool = &v; g_vp = &pool; g_nvp = 1;
    g_vp_lo = va; g_vp_hi = va + sizeof reservation;
    // A single ordinary address range spans two placed buffers with different offsets.
    sg[0] = (seg_t){.lo=src, .hi=src + 0x1000, .buf=BUF(1), .head=0x100};
    sg[1] = (seg_t){.lo=src + 0x1000, .hi=src + 0x2000, .buf=BUF(2), .head=0x400};
    bt_run first, *split = NULL;
    assert(!vka_addr(src + 0xff0, 48, NULL, NULL, NULL));
    assert(bt_runs(src + 0xff0, 48, &first, &split) && split);
    assert(first.buf == BUF(1) && first.off == 0x10f0 && first.end == 16);
    assert(split[1].buf == BUF(2) && split[1].off == 0x400 && split[1].start == 16 && split[1].end == 48);
    free(split); split = NULL;
    sg[0] = (seg_t){.lo=src, .hi=src + 0x4000, .buf=BUF(1), .head=0};
    g_sg_gen++;
    sg[1] = (seg_t){.lo=pa, .hi=pa + sizeof phys, .buf=BUF(2), .head=0};
    vpt_set(&v, 0, 0x2000, phys + 0x1000);
    vpt_set(&v, 0x2000, 0x1000, phys);
    uint64_t p, o, co; VkBuffer b, cb;
    assert(!vka_addr(va, 4, &b, &o, NULL));  // no CPU alias
    assert(!nvn_sparse_buffer_run(va, 0, &p));
    assert(nvn_sparse_buffer_run(va + 0xff0, 0x3000, &p) == 0x1010 && p == pa + 0x1ff0);
    assert(!nvn_sparse_buffer_run(va + 0x3000, 4, &p));
    assert(!bt_runs(va + 0x1ff0, 48, &first, &split) && !split);
    nvn_sparse_copies_on = 1;
    assert(bt_runs(va + 0x1ff0, 48, &first, &split) && split);
    assert(first.physical == pa + 0x2ff0 && first.end == 16 && split[1].physical == pa && split[1].end == 48);
    free(split);
    // Only a complete, placed and aligned run can back all indices of a direct draw.
    for (int it = 0; it < 3; it++) {
        size_t width = 1u << it;
        p_draw_idx di = {.ibuf=va + 0x1000 - width, .count=3, .itype=it};
        assert(index_range(&di, 0, width, &b, &o) && b == BUF(2) && o == 0x2000 - width);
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
        assert(index_range(&di, 1, width, &b, &o) && b == BUF(1) && !o);
        assert(index_range(&di, 0, width, &b, &o) && b == BUF(1) && !o);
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
    assert(ssbo_desc(va + 0xff0, 48, &bi, &p) && bi.buffer == BUF(2) && bi.offset == 0x1ff0 && bi.range == 48);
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
    assert(md.args == BUF(1) && !md.off && md.count == BUF(2) && md.co == 0x1000);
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
    assert(md.args == BUF(2) && md.off == 0x2fe0 && barriers == 6);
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
    g_sg_gen++;
    assert(mdi_prepare(va + 0x1fe0, va, 2, 32, 16, &md) == 16 && !R.on && barriers == 12);
    // Only an overlapping physical alias ends the pass on the contiguous path.
    R.on = 1; UB.n = 1; pending = pa + 0x1000 + 16;
    assert(single_indirect(va, 16, &b, &o) && b == BUF(2) && o == 0x1000 && R.on);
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
            assert(!R.on && b == BUF(1) && !o && gather_copies == old + 2 && barriers == prior + 2);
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
    sg[1].head = 65536; g_sg_gen++;
    buf_fill(va + 0x2000, 4, 42);
    assert(filled == 52 && fill_offset == 65536 && !updated && write_dst == pa);
    V.driver_id = VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
    buf_fill(va + 0x2000, 4, 42);
    assert(filled == 52 && updated == 4 && update_offset == 65536 && write_dst == pa);
    buf_fill(va + 0x1ff8, 20, 42);
    assert(filled == 68 && fill_offset == 65540 && updated == 8 && write_dst == pa);
    fill_range(g_cb, BUF(2), 131072, 65532, 42);
    assert(updated == 12 && update_offset == 131072 && filled == 68 + 65528 && fill_offset == 131076);
    fill_range(g_cb, BUF(2), 65536, 65536, 42);
    fill_range(g_cb, BUF(2), 65540, 4, 42);
    fill_range(g_cb, BUF(2), 0, 4, 42);
    assert(updated == 12 && filled == 68 + 65528 + 65536 + 8 && !fill_offset);
    sg[1].head = 0; g_sg_gen++;
    copied = copies = 0;
    buf_update(phys, va + 0x1ff0, 48);
    assert(copied == 48 && copies == 2 && write_dst == pa);
    assert(!ssbo_desc(va + 0x1ff0, 48, &bi, &p));
    assert(errors == 2);
    // A pointer from a uniform buffer has no size. Its store past a page break must not be cut off.
    assert(ssbo_desc(va + 0x1ff0, 0, &bi, &p) && bi.buffer == BUF(2) && bi.range == 16);  // no view: the first piece
    view_lo = va; view_hi = va + 0x3000;
    assert(ssbo_desc(va + 0x1ff0, 0, &bi, &p) && bi.buffer == BUF(9) && bi.offset == 0x1ff0 && bi.range == 0x1010 && p == pa + 0x2ff0);
    assert(ssbo_desc(va + 0x1ff0, 48, &bi, &p) && bi.buffer == BUF(9) && bi.range == 48);
    assert(ssbo_desc(va + 0x100, 64, &bi, &p) && bi.buffer == BUF(2) && bi.range == 64);  // one piece: bound directly
    view_lo = view_hi = 0;
    errors = 2;
    sparse_buffer_need(va + 0x1ff0, 48);
    assert(recorded == 96 && need == pa);
    vpt_set(&v, 0, 0x1000, phys + 0x4000);
    assert(ssbo_desc(va, 64, &bi, &p) && bi.offset == 0x4000);
    p_draw_idx remapped = {.ibuf=va, .count=3, .itype=1};
    assert(index_range(&remapped, 0, 2, &b, &o) && b == BUF(2) && o == 0x4000);
    pending = pa + 0x1000;
    assert(!index_pending(va, 6, 0));
    pending = pa + 0x4004;
    assert(index_pending(va, 6, 0));
    sg[1].head = 0x100; g_sg_gen++;
    assert(ssbo_desc(va, 64, &bi, &p) && bi.offset == 0x4100 && p == pa + 0x4000);
    sg[1].head = 0; g_sg_gen++;
    vpt_set(&v, 0, 0x1000, NULL);
    assert(!index_range(&remapped, 0, 2, &b, &o));
    assert(!index_pending(va, 6, 0));
    pending = 0;
    assert(!ssbo_desc(va, 64, &bi, &p));
    // The shader's first access can be past a hole. Keep its original offsets,
    // and mark the first backed piece at its physical address for image aliases.
    view_lo = va; view_hi = va + 0x3000; views = 0;
    assert(ssbo_desc(va + 0xff0, 0, &bi, &p));
    assert(bi.buffer == BUF(9) && bi.offset == 0xff0 && bi.range == 0x2010 && p == pa + 0x2000 && ssbo_piece == 0x1000);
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
    view_lo = view_hi = 0; g_sg_gen++;
    assert(!ssbo_desc(va, 0, &bi, &p) && p == va && views == 6);
    assert(errors == 3);   // ssbo_unplaced reports only the first miss.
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
    sg[1].head = 0x100; g_sg_gen++;
    assert(!mesh_args(pa + 0x4004) && !mesh_args(va + 4) && mesh_copies == 2);
    check_mesh_copy(0, BUF(2), 0x4104, 0, 8);
    check_mesh_copy(1, BUF(2), 0x4104, 0, 8);
    assert(!mesh_args(va + 0xffc) && mesh_copies == 4);
    check_mesh_copy(2, BUF(2), 0x50fc, 0, 4);
    check_mesh_copy(3, BUF(2), 0x2100, 1, 4);
    // Remap the second word to another buffer, then make only that word invalid.
    vpt_set(&v, 0x1000, 0x1000, (uint8_t *)(uintptr_t)src);
    assert(!mesh_args(va + 0xffc) && mesh_copies == 6);
    check_mesh_copy(4, BUF(2), 0x50fc, 0, 4);
    check_mesh_copy(5, BUF(1), 0, 1, 4);
    sg[0].head = 2; g_sg_gen++;
    assert(mesh_args(va + 0xffc) && mesh_copies == 6);
    sg[0].head = 0; g_sg_gen++;
    vpt_set(&v, 0x1000, 0x1000, NULL);
    assert(mesh_args(va + 0xffc) && mesh_copies == 6);
    assert(mesh_args(va + 2) && mesh_args(UINT64_MAX - 3) && mesh_copies == 6);
    vpt_set(&v, 0x1000, 0x1000, phys + 0x2000);
    vpt_set(&v, 0, 0x1000, phys + 0x1000);
    assert(!mesh_args(va + 4) && !mesh_args(va + 0xffc) && mesh_copies == 8);
    check_mesh_copy(6, BUF(2), 0x1104, 0, 8);
    check_mesh_copy(7, BUF(2), 0x20fc, 0, 8);
    vpt_set(&v, 0, 0x1000, NULL);
    assert(mesh_args(va + 4) && mesh_copies == 8);
    assert(errors == 3);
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
    sg[1].head = 0; g_sg_gen++;
    vpt_set(&v, 0x1000, 0x1000, NULL);
    uint32_t words[] = {7, 11, 13};
    write_dst = 0;
    buf_update(words, va + 0xffc, sizeof words);
    vpt_set(&v, 0x1000, 0x1000, (uint8_t *)(uintptr_t)src);
    sg[0].head = 2; g_sg_gen++;
    buf_update(words, va + 0xffc, sizeof words);
    assert(!inline_count && !write_dst && errors == 5);
    vpt_set(&v, 0x1000, 0x1000, phys + 0x3000);
    buf_update(words, va + 0xffc, sizeof words);
    assert(inline_count == 2 && write_dst == pa + 0x3000);
    assert(!memcmp(inline_bytes + 0xffc, words, 4) && !memcmp(inline_bytes + 0x3000, words + 1, 8));
    // A joined write can exceed the maximum size of one inline command.
    static uint8_t payload[65540];
    for (int i = 0; i < sizeof payload; i++) payload[i] = (i * 13 + i / 65536) & 255;
    sg[1].hi = pa + sizeof payload; g_sg_gen++;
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
