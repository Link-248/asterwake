"""Exercise texture replay using host-controlled fence and descriptor operations."""
from prepare.tests.vka_replay import REPO as DM, VKA, run_replay, run_texture
from functools import lru_cache
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start




@lru_cache(None)
def _legacy_texture_source():
    return whole(DM / "runtime/vulkan/vka_tex.c")


def section(first, end):
    text = _legacy_texture_source()
    start = text.index(first)
    return text[start:text.index(end, start)]


def run_fixture(code, *sources, args=((),)):
    if "vka_staging_gpu(" in code:  # vka_worker.c: the rest of the replay only reports its GPU writes to it
        code = "#include <stdint.h>\n__attribute__((weak)) void vka_staging_gpu(uint64_t a, uint64_t n) { (void)a; (void)n; }\n" + code
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "replay.c"
        source.write_text("""#define vka_grid_enabled 0
#define grid_overlap(...) ((void)0)
#define grid_register(...) ((void)0)
#define grid_reject(...) 0
#define up_settle(im, keep) ((void)0)   // no helper uploads here
""" + code)
        exe = source.with_suffix("")
        subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                        *INCLUDES, "-I", DM / "runtime/vulkan", "-I", DM / "runtime/nvn", "-I", DM / "runtime/gpu",
                        "-I", DM / "third_party/vulkan-headers/include",
                        source, *sources, "-o", exe], check=True)
        for argv in args:
            subprocess.run([exe, *argv], check=True)


class ReplayTextures(unittest.TestCase):
    def test_partial_texture_pages(self):
        svc = (DM / "runtime/guest/hle_svc.c").read_text()
        code = r"""
#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vulkan/vulkan_core.h>
static uintptr_t hole;
static size_t page, copied, allocated;
static int guest_page_mapped(uintptr_t p) { return p < hole || p-hole >= page; }
static size_t guest_copy(void *d, const void *s, size_t n) {
    copied += n; memcpy(d,s,n); return n;
}
"""
        code += svc[svc.index("uint64_t dm_guest_unmapped("):svc.index("// Copy n bytes of our own memory")]
        code += svc[svc.index("uint64_t dm_guest_read_mapped("):svc.index("// Word-at-a-time boundaries")]
        code += r"""
typedef struct { unsigned flags, stride, target; } nvn_texdesc;
typedef struct { unsigned bw,bh,bpb,kind; } vka_fmt;
typedef struct { size_t size; } layout;
typedef struct { uint8_t *mem; layout L; nvn_texdesc d; } tex_t;
typedef struct {
    unsigned levels,layers,depth,w,h,aspect,is_video,edged,vpool;
    nvn_texdesc d; vka_fmt f; layout L; uint64_t stamp; VkImage img;
    struct { int z; } m;
} vka_img;
enum { NVN_TEXTURE_FLAGS_LINEAR=1, NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET=2, NVN_TEXTURE_TARGET_3D=3 };
typedef struct { VkBuffer buf; uint8_t *ptr; VkDeviceSize off; } vka_span;
static uint8_t *out;
static size_t requested;
static uint64_t tick;
#define now_ns() (++tick)
enum { ST_ZERO, ST_FILL, ST_TRACK, ST_SPARSE };
static VkBufferImageCopy sent;
static int vka_scratch(size_t n, int align, vka_span *span) {
    assert(n<=page*4); requested=n; *span=(vka_span){.ptr=out}; return 1;
}
#define VRED(...) ((void)0)
#define vka_atlas_on() 0
#define atlas_event(...) ((void)0)
#define vka_picture_trace(...) 0
#define VLOG(...) ((void)0)
#define img_edges_take(im) ((im)->edged = !hole)
#define nvn_dirty_protect(...) ((void)0)
#define VKA_ENV(k,v) (v)
#define vka_nan_on() 0
#define vka_done() 0
#define gw_base(c,a,n,done) (memcpy(c,(void *)(a),n), 0)
static void *allocate(size_t n) { allocated+=n; return malloc(n); }
#define malloc allocate
"""
        code += "static struct { void (*vkCmdCopyBufferToImage)(VkCommandBuffer,VkBuffer,VkImage,VkImageLayout,int,const VkBufferImageCopy *); } vk;\n"
        code += take('runtime/vulkan/vka_tex.c', 'GW_COPY gw_t g_gw g_ngw g_gwseq')
        code += take('runtime/vulkan/vka_tex.c', 'gw_content')
        code += take('runtime/vulkan/vka_tex.c', 'unmapped_content')
        code += take('runtime/vulkan/vka_tex.c', 'g_st_up g_up_ns mtl_upload_ns_take mtl_upload_bytes')
        code += take('runtime/vulkan/vka_tex.c', 'mtl_pkg_stats')
        code += take('runtime/vulkan/vka_tex.c', 'upload_rows_tracked')
        code += section("static int upload_bands_tracked(", "    // Only a full upload can acknowledge")
        code += r"""
    return 1; // band selection accepted
}
#undef malloc
static void record(VkCommandBuffer cmd,VkBuffer b,VkImage im,VkImageLayout l,int n,const VkBufferImageCopy *cp) {
    assert(n==1); sent=*cp;
}
int main(int argc, char **argv) {
    vk.vkCmdCopyBufferToImage=record;
    page=getpagesize();
    size_t size=1<<20;
    uint8_t *mem=mmap(NULL,size,PROT_READ | PROT_WRITE,MAP_PRIVATE | MAP_ANONYMOUS,-1,0);
    assert(mem!=MAP_FAILED && page*4<=size);
    memset(mem,0x35,size); memset(mem+2*page,0x79,page);
    hole=(uintptr_t)(mem+page);
    assert(!mprotect(mem+page,page,PROT_NONE));
    tex_t t={.mem=mem,.L={size}};
    vka_img im={.levels=1,.layers=1,.depth=1,.L=t.L,.f={1,1,1}};
    if (argc>1) {
        assert(!upload_bands_tracked(&im,&t,0,0,size,7));
        assert(!allocated && !copied);
        assert(!mprotect(mem+page,page,PROT_READ)); hole=0;
        assert(upload_bands_tracked(&im,&t,0,0,size,7));
    } else {
        out=malloc(4*page);
        t.d.flags=NVN_TEXTURE_FLAGS_LINEAR;
        t.L.size=im.L.size=3*page;
        im.h=6; t.d.stride=page/2;
        uint8_t *ref;
        assert(unmapped_content(&t, &ref));
        assert(ref && ref[0]==0x35 && !ref[page] && ref[2*page]==0x79);
        uint64_t total=0, first, again;
        g_reup=3;  // whole or band uploads already recorded
        for (int i=0;i<5;i++) {
            if (i==2) { assert(!mprotect(mem+page,page,PROT_READ)); hole=0; memset(ref+page,0x35,page); }
            if (i==4) hole=(uintptr_t)mem+size; // no edge hash, still fully mapped
            copied=allocated=0; im.w=t.d.stride-(i%2?16:0);
            assert(upload_rows_tracked(&im,&t,0,page/2,5*page/2,7));
            total+=4*im.w;
            mtl_pkg_stats(&first,&again);
            assert(!first && again==4+i && mtl_upload_bytes()==total);
            assert(mtl_upload_ns_take()>0 && !mtl_upload_ns_take());
            assert(im.stamp==7 && sent.imageOffset.y==1 && sent.imageExtent.height==4);
            assert(requested==4*im.w && !allocated && copied==(i<2 ? 2*im.w : 0));
            for (int y=0;y<4;y++) assert(!memcmp(out+y*im.w, ref+(y+1)*t.d.stride, im.w));
        }
        // A pending fill supplies the first pixel. The CPU edited the second.
        // A plain row copy would put the old first pixel back into the image.
        t.L.size=im.L.size=t.d.stride=32; im.f.bpb=16; im.w=2; im.h=1;
        uintptr_t a=(uintptr_t)mem;
        gw_t w={.lo=a, .hi=a+16, .kind=GW_FILL, .value=0x3f800000, .seq=1};
        g_gw=&w; g_ngw=1; g_gwseq=2;
        mem[16]=0x42;
        assert(!upload_rows_tracked(&im,&t,0,16,32,8) && im.stamp==7);
        uint64_t seen;
        uint8_t *merged=gw_content(mem,32,&seen);
        assert(merged && seen==1 && !memcmp(merged,&w.value,4) && merged[16]==0x42);
        free(merged);
        w.lo=a+32; w.hi=a+48;
        assert(upload_rows_tracked(&im,&t,0,16,32,8) && im.stamp==8);
        assert(!memcmp(out,mem,32));
        free(ref); free(out);
    }
    assert(!munmap(mem,size));
}
"""
        run_fixture(code, args=((), ("bands",)))

    def test_sparse_usage_with_view_formats(self):
        run_texture("sparse_usage")

    def test_saver_limits_staging_between_load_polls(self):
        run_texture("load_staging")

    def test_sparse_size_limit_then_transient_failure(self):
        run_texture("sparse_floor")

    def test_sparse_volume_staging(self):
        run_texture("volume")

    def test_sparse_upload_retry_without_guest_writes(self):
        for scenario in range(1, 25):
            with self.subTest(scenario=scenario):
                run_texture("sparse_retry", str(scenario))

    def test_soft_copy_restores_only_missing_levels_from_storage(self):
        run_texture("soft_copy")

    def test_soft_cpu_copy_keeps_old_image_on_upload_failure(self):
        run_texture("soft_cpu")

    def test_soft_array_comes_back_whole_when_memory_allows(self):
        run_texture("soft_arrays")

    def test_region_writes_after_gpu_copy(self):
        run_texture("region_writes")

    def test_linear_read_after_writeback(self):
        run_texture("linear_read")

    def test_sparse_read_texels_region(self):
        run_texture("sparse_read")

    def test_many_writers_and_changing_pool_tables(self):
        run_texture("raw")

    def test_counter_replay(self):
        for case in ("stamps", "measured", "depth", "unlogged"):
            with self.subTest(case=case):
                run_replay("counters", case, sources=(VKA / "vka_query.c", VKA / "vka_drawargs.c"))

    def test_integer_clear_uses_the_actual_attachment_type(self):
        run_texture("integer_views")

    def test_pending_uniform_writes(self):
        for name in ("image_handle", "storage_pointer", "write_ranges", "writable_arena", "handle_table"):
            with self.subTest(name=name):
                run_texture("uniforms", name)

    def test_large_image_room(self):
        for scenario in ("", "dry", "oom", "start", "shared", "off_spare", "normal_spare", "strong_spare"):
            with self.subTest(scenario=scenario):
                run_texture("image_room", scenario)

    def test_saver_returns(self):
        run_texture("saver_returns")

    def test_pending_texture_update_keeps_placed_storage(self):
        run_texture("placed_update")

    def test_mip_writeback_checks_actual_segment_bits_and_retains_readers(self):
        run_texture("mip_bitmap")

    def test_edge_reads_under_shared_writes(self):
        run_texture("dirty_edges")

    def test_cpu_restores_pre_gpu_texture_bytes(self):
        # One 2x1 RGBA32F texture in a shared page. Simulate the dirty clock and device copies.
        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vulkan/vka_wbfollow.h"
#include "vulkan/vka_texlimit.h"
typedef struct { uint64_t size; } layout;
typedef struct { unsigned stride; } desc;
typedef struct { uint8_t *mem; layout L; desc d; uint64_t serial; } tex_t;
typedef struct {
    uint8_t *mem, *snap; layout L; desc d; struct { int kind, bpb; } f;
    const void *span;
    uint64_t stamp, edge_h[2], mip_pgen, gw_seen, serial, drawn_seq, wr_frame, wb_fence;
    uint64_t up_rp, hash, head, up_fence;
    int vpool, edged, edge_skipped, inited, par, is_video, samples, from_mem, gpu_owned, wr_run;
    int wb_pending, w, h, aspect; VkImage img;
} vka_img;
static uint8_t gpu[32], page[4096];
static uint64_t clock_, completed, g_by_end[1];
static vka_img *g_by[1], *g_wb[1];
static int g_gw_due, g_nwb, mip_moves, g_reup_beside;
static _Atomic uint64_t g_first_prot_ns, g_first_edge_ns;
#define mip_candidate(im) 0
#define first_read() ((void)0)
#define VLOGQ(...) ((void)0)
#define VRED_ONCE(...) ((void)0)
#define getpagesize() 4096
#define nvn_dirty_block_bytes() 4096
#define nvn_dirty_span(p,n) (&clock_)
#define dm_guest_unmapped(a,n) 0
#define nvn_dirty_now() clock_
#define nvn_dirty_protect(p,n) ((void)0)
#define nvn_dirty_since_span(s,p,n,t) (clock_ > (t))
#define now_ns() 0
static uint8_t *landing;
static uint64_t vka_done(void) {
    if (landing) { memcpy(landing,&(float){1.0f},4); landing=NULL; completed=2; }
    return completed;
}
#define vka_rp_fence() 1
#define vka_fence_use() 2
#define vka_fence_last() 1
#define vka_frame() 1
#define vka_barrier(cb) ((void)0)
#define by_sorted() 1
#define g_live g_by
#define g_nlive 1
#define by_before(a) 1
#define nvn_pool_use(x) ((void)0)
#define pthread_mutex_lock(p) ((void)0)
#define pthread_mutex_unlock(p) ((void)0)
#define img_pool_dead(im) 0
#define gpu_drawn_over(...) 0
#define img_wb_kind(im) 0
#define unref_locked(im) ((void)0)
#define vka_addr(a,n,b,o,s) (*(b)=VK_NULL_HANDLE, *(o)=0, 1)
#define vkCmdCopyImageToBuffer(cb,i,l,b,n,c) copyback(im)
static struct { void (*copyback)(vka_img *); } vk;
static void copyback(vka_img *im) { memcpy(im->mem, gpu, sizeof gpu); }
#define VKA_ENV(k,v) (v)
#define compressed(f) 0
#define vka_nan_on() 0
#define mem_hash(...) 0
static int mip_restore(vka_img *im, VkCommandBuffer cb) {
    memcpy(gpu,&(float){1.0f},4); im->gw_seen=1; return 1;
}
#define grid_source(...) ((void)0)
#define unmapped_content(t, copy) 1
#define upload_beside(...) 0
#define late_hash(im,direct) img_edges_take(im)
#define gw_base(c,a,n,done) (memcpy(c,(void *)(a),n), 0)
static int upload(vka_img *im, const tex_t *t, VkCommandBuffer cb) {
    memcpy(gpu, t->mem, sizeof gpu); return 1;
}
"""
        code += take('runtime/vulkan/vka_tex.c', 'EDGE_PARTIAL')
        code += take('runtime/vulkan/vka_tex.c', 'GW_COPY gw_t g_gw g_ngw g_gwseq')
        code += take('runtime/vulkan/vka_tex.c', 'gw_content')
        code += take('runtime/vulkan/vka_tex.c', 'ft_hash edge_take img_edges_forget img_edges_take mip_cpu_clean g_edge_skips mtl_pkg_edge_skips img_edges_clean')
        code += take('runtime/vulkan/vka_tex.c', 'upload_tracked_sync upload_tracked')
        code += take('runtime/vulkan/vka_tex.c', 'by_next')
        code += take('runtime/vulkan/vka_tex.c', 'vka_tex_gw_apply')
        code += section("void vka_tex_writeback(", "    // CPU copies bypass") + "}\n"
        run_fixture(code + r"""
int main(int argc, char **argv) {
    uint8_t *p = page + 512;
    uint64_t a = (uintptr_t)p;
    vka_img im = {.mem=p, .span=&clock_, .L={32}, .inited=1, .samples=1, .from_mem=1,
                  .w=2, .h=1, .f={.bpb=16}};
    tex_t t = {.mem=p, .L=im.L};
    gw_t w = {.lo=a, .hi=a+4, .seq=1, .kind=GW_FILL, .value=0x3f800000};
    g_gw=&w; g_by[0]=&im; g_by_end[0]=a+32;
    upload_tracked(&im,&t,0,1);
    page[0]++; clock_++;
    assert(img_edges_clean(&im));  // control, neighbour only
    if (argc == 1) {
        im.gpu_owned=1; im.wb_pending=1;
        g_wb[0]=&im; g_nwb=1; vk.copyback=copyback;
        memcpy(gpu,&w.value,4);
        vka_tex_writeback(0,2);
        assert(!wbf_follows(1,1,im.wb_pending,im.wb_fence,1));
        assert(wbf_follows(1,1,im.wb_pending,im.wb_fence,2));
    } else {
        g_ngw=1; g_gwseq=2;
        if (argc == 2) { g_gw_due=1; vka_tex_gw_apply(0); }
        else {
            if (argc == 4) mip_moves=1; // GPU snapshot replaces guest bytes
            if (argc == 5) { w.fence=2; landing=p; } // lands at the fence check
            upload_tracked(&im,&t,0,1);
        }
        assert(im.gw_seen == 1);
        memcpy(p,&w.value,4); // GPU fill lands
        g_ngw=0;
    }
    completed=2;
    assert(!memcmp(gpu,p,32) && !memcmp(gpu,&w.value,4));
    memset(p,0,4); clock_++;  // CPU resets 1.0 to the original 0.0
    assert(!img_edges_clean(&im));
    upload_tracked(&im,&t,0,0);
    assert(!memcmp(gpu,p,32));
    page[0]++; clock_++;
    assert(img_edges_clean(&im));
}
""", args=((), ("apply",), ("first", "fill"), ("first", "mip", "restore"), ("first", "fill", "just", "landed")))

    def test_late_hash_skip_invalidates_baseline(self):
        run_texture("late_skip_matrix")

    def test_grid_copies_opt_in(self):
        code = r"""
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static unsigned reads;
static int fail;
static int plat_mem_read(uintptr_t p, void *dst, size_t bytes) {
    reads++;
    if (fail) return -1;
    memcpy(dst, (const void *)p, bytes);
    return 0;
}
#define fresh_memcpy memcpy
#define mono_ns() 0
#define VLOG(...) ((void)0)
"""
        code += take('runtime/vulkan/vka_mem.c', 'GRID_CPU_BYTES grid_cpu_digest grid_cpu_sample grid_cpu_copy grid_cpu_memcpy dm_gfx_guest_memcpy')
        run_fixture(code + r"""
int main(void) {
    static unsigned char src[GRID_CPU_BYTES], dst[GRID_CPU_BYTES];
    unsetenv("DM_MEM_FILEBACK_FRESH");
    unsetenv("DM_VK_GRID_TRACE");
    assert(dm_gfx_guest_memcpy() == (void *)fresh_memcpy);
    setenv("DM_VK_GRID_TRACE", "0", 1);
    assert(dm_gfx_guest_memcpy() == (void *)fresh_memcpy);
    setenv("DM_VK_GRID_TRACE", "2", 1);
    assert(dm_gfx_guest_memcpy() == (void *)grid_cpu_memcpy);
    src[sizeof src-1] = 73;
    grid_cpu_memcpy(dst, src, sizeof src-1);
    assert(!reads && !dst[sizeof dst-1]);
    grid_cpu_memcpy(dst, src, sizeof src);
    assert(reads == 2 && !memcmp(src, dst, sizeof src));
    fail = 1;
    src[0] = 94;
    grid_cpu_memcpy(dst, src, sizeof src);
    assert(reads == 4 && !memcmp(src, dst, sizeof src));
    assert(grid_cpu_sample(src).nz == -1);
    setenv("DM_MEM_FILEBACK_FRESH", "0", 1);
    assert(!dm_gfx_guest_memcpy());
}
""")

    def test_mip_copy_after_shared_block_fault(self):
        run_texture("mip_exclusive")

    def test_rejected_published_map_cannot_block_new_storage(self):
        run_texture("reject_published")

    def test_parked_map_honors_new_contents_and_pool_lifetime(self):
        run_texture("park_contents")

    def test_publish_only_the_committing_draw(self):
        run_texture("publish_draw")

    def test_repeated_colour_views_follow_the_writing_slots(self):
        run_texture("repeated_colour")

    def test_scissored_clears_keep_order_across_the_render_area(self):
        run_texture("clear_order")

    def test_ordered_clear_follows_shader_reads_of_the_same_attachment(self):
        run_texture("sample_then_clear")

    def test_dirty_published_chain_taken_over_before_paint(self):
        run_texture("takeover", "0")
        run_texture("takeover", "1")

    def test_published_storage_refreshes_only_older_views_after_completion(self):
        for keep_sorted in ("0", "1"):
            run_texture("refresh_views", keep_sorted)
            run_texture("refresh_views", keep_sorted, "no_index")

    def test_mip_copy_requires_matching_storage_and_no_newer_writes(self):
        run_texture("mip_copy")

    def test_mip_snapshot_only_supplies_the_current_copy(self):
        run_texture("restore_current")

    def test_atlas_feedback(self):
        run_texture("atlas_load")

    def test_first_draw_after_replacing_a_sampled_slot(self):
        for scenario in ("parked", "in_flight", "existing", "ready"):
            with self.subTest(scenario=scenario):
                run_texture("replace_slot", scenario)

    def test_slots_of_destroyed_images(self):
        run_texture("destroyed_slots")

    def test_pressure_returns_free_heap(self):
        self.assertIn("heap_pressure();", take('runtime/vulkan/vka_mem.c', 'maps_main'))
        code = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "vulkan/vka_lowram.h"
static int pressed, saver, step = -1, calls, reads;
static uint64_t now = 1;
static char msg[512];
#define VKA_ENV(k,d) (!strcmp(k, "DM_VK_RAM_SAVER") ? saver : step < 0 ? (d) : step)
#define VLOGQ(g,...) snprintf(msg, sizeof msg, __VA_ARGS__)
#define vka_strong_pressed() pressed
#define mono_ns() now
#define M_PURGE 42
static struct mallinfo { size_t fordblks, uordblks; } heap;
static struct mallinfo mallinfo(void) { reads++; return heap; }
static int mallopt(int op, int v) { assert(op == M_PURGE && !v); return ++calls; }
static int vkrs_status(uint64_t *a, uint64_t *w) { *a = (100 - calls) * VKTL_MIB; *w = 50 * VKTL_MIB; return 1; }
"""
        code += take('runtime/vulkan/vka_mem.c', 'heap_pressure')
        code += r"""
int main(void) {
    heap.fordblks = 77 * VKTL_MIB;
    saver = 2; heap_pressure(); pressed = 1; saver = 1; heap_pressure();
    saver = 2; step = 0; heap_pressure(); assert(!reads && !calls);
    step = -1; heap.fordblks = 64 * VKTL_MIB - 1;
    heap_pressure(); assert(reads == 1 && !calls);
    heap.fordblks++; heap_pressure(); assert(calls == 1 && strstr(msg, "100.0 -> 99.0"));
    heap.fordblks = 175 * VKTL_MIB; now += 29999999999ull;
    heap_pressure(); assert(calls == 1);
    now++; heap_pressure(); assert(calls == 2);
    now += 60000000000ull; heap_pressure(); assert(calls == 2);   // same free memory
    heap.fordblks = 5 * VKTL_MIB; heap_pressure();
    heap.fordblks += 64 * VKTL_MIB - 1; heap_pressure(); assert(calls == 2);
    heap.fordblks++; heap_pressure(); assert(calls == 3);
    step = 32; now += 30000000000ull;
    heap.fordblks += 32 * VKTL_MIB; heap_pressure(); assert(calls == 4);
}
"""
        run_fixture(code)

    def test_quiet_staging(self):
        dev = (DM / "runtime/vulkan/vka_dev.c").read_text()
        def part(first, end):
            start = dev.index(first)
            return dev[start:dev.index(end, start)]
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include "vulkan/vka_hwm.h"
#define MB (1ull << 20)
typedef uint64_t VkDeviceSize, VkBuffer, VkDeviceMemory, VkSemaphore;
static int test_saver = 2, quiet_cap = -2, manual = -1, small = 1;
static double batch_mb = NAN;
#define VKA_ENV(k,d) (!strcmp(k, "DM_VK_SCRATCH_IDLE_MB") ? manual : !strcmp(k, "DM_VK_SCRATCH_SMALL") ? small : \
                      !strcmp(k, "DM_VK_SCRATCH_QUIET_MB") ? (quiet_cap == -2 ? (d) : quiet_cap) : test_saver)
#define VKA_ENVF(k,d) (!strcmp(k, "DM_VK_UPLOAD_BATCH_MB") ? batch_mb : (d))
#define VLOGQ(...) ((void)0)
#define now_ns() 10000000000ull
#define vka_done() 7
enum { VK_SUCCESS = 0, VK_ERROR_DEVICE_LOST = -4, VK_TIMEOUT = 2, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
typedef int VkResult;
typedef struct { int type, semaphoreCount; VkSemaphore *pSemaphores; const uint64_t *pValues; } VkSemaphoreWaitInfo;
#define vka_device_lost(why) (hung = 1)
#define vka_hang_ns() 1000
static int loading;
#define vka_load_staging() loading
#define VRED(...) ((void)0)
static int hung, timeout_on_query, query_error;
static struct { int dev; } V;
static int counter(int dev, VkSemaphore sem, uint64_t *value) {
    if (timeout_on_query) hung = 1;
    *value = query_error ? UINT64_MAX : 3;
    return query_error;
}
static uint64_t waited; static int wait_error;
static int wait_upload(int dev, const VkSemaphoreWaitInfo *wi, uint64_t timeout) {
    assert(!hung && *wi->pValues > waited);   // never wait twice for the same completed batch
    if (wait_error) return wait_error;
    waited = *wi->pValues;
    return VK_SUCCESS;
}
typedef int VkMemoryAllocateInfo;
enum { VK_ERROR_OUT_OF_HOST_MEMORY = -1, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2 };
static int attempts;
static VkResult allocation_error;
static VkResult allocate(int dev, const VkMemoryAllocateInfo *info, void *allocator, VkDeviceMemory *mem) {
    return ++attempts == 1 ? allocation_error : VK_SUCCESS;
}
static struct {
    typeof(&counter) vkGetSemaphoreCounterValue;
    typeof(&wait_upload) vkWaitSemaphores;
    typeof(&allocate) vkAllocateMemory;
} vk = {counter, wait_upload, allocate};
#define vka_hung() hung
"""
        code += part("typedef struct sblk {", "static VkResult sblk_new(")
        code += part("static vkhw g_hwm;", "static void sblk_free(")
        code += r"""
static void sblk_free(sblk *b) {
    assert(b->size && b->fence && sblk_idle(b, vka_done(), up_done()));
    g_scratch_bytes -= b->size; b->size = 0;
}
"""
        code += part("static sblk *g_ready;", "// Ready blocks:")
        code += r"""
typedef struct { VkBuffer buf; uint8_t *ptr; VkDeviceSize off; } vka_span;
static _Atomic uint64_t g_scr_made, g_scr_made_ns, g_scr_ready;
static int g_nready, g_rstate, last_size;
static sblk *ready_take(void) { assert(0); return NULL; }   // must not start or wake a helper
static VkResult sblk_new(VkDeviceSize n, int indices, int required, sblk **out) {
    assert(required);
    last_size = n;
    return allocation_error;
}
"""
        code += part("static sblk *ready_pop(", "static sblk *ready_take(")
        code += part("static inline __attribute__((always_inline)) int scratch_span(", "static void retire(int c,")
        code += part("static void retire(int c,", "// ---------- Upload batches")
        code += part("static uint64_t g_n_ubatch,", "int vka_up_on(")
        code += r"""
typedef int VkCommandBuffer;
#define NUP 2
#define VK_NULL_HANDLE 0
static int g_ui, flushed, fail_begin, fail_submit;
static struct { VkCommandBuffer cb; } g_ub[NUP] = {{1}, {2}};
static int vka_up_flush(void) { flushed++; g_ui = -1; return !fail_submit; }
static VkCommandBuffer vka_rp_cb(void) { return 3; }
static VkCommandBuffer vka_up_begin(void) {
    if (fail_begin) { fail_begin = 0; return 0; }
    vka_scr_up = 1;
    g_ui = 1;
    return g_ub[g_ui].cb;
}
"""
        code += part("void vka_up_end(void) {", "int vka_up_flush(")
        code += part("void vka_up_throttle(", "void vka_up_stats(")
        code += r"""
static void allocation_pressure(void) {
    // Graphics and upload fences are independent. Retain an upload still in use.
    sblk uploading = {.up=1, .size=16*MB, .fence=4};
    sblk done = {.next=&uploading, .size=16*MB, .fence=7};
    g_busy = &done; g_utl = 1; g_scratch_bytes = 32*MB;
    allocation_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(sblk_allocate(NULL, NULL, 0) == allocation_error && attempts == 1 && done.size);
    attempts = 0; allocation_error = VK_ERROR_DEVICE_LOST;
    assert(sblk_allocate(NULL, NULL, 1) == allocation_error && attempts == 1 && done.size);
    attempts = 0; allocation_error = VK_ERROR_OUT_OF_HOST_MEMORY; timeout_on_query = 1;
    assert(sblk_allocate(NULL, NULL, 1) == allocation_error && attempts == 1 && done.size && hung);
    hung = timeout_on_query = attempts = 0;
    assert(!sblk_allocate(NULL, NULL, 1) && attempts == 2 && !done.size && g_busy == &uploading);
    attempts = 0; allocation_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(sblk_allocate(NULL, NULL, 1) == allocation_error && attempts == 1 && uploading.size);
    attempts = 0; uploading.fence = 3;
    assert(!sblk_allocate(NULL, NULL, 1) && attempts == 2 && !g_busy && !g_scratch_bytes);
}
static void first_block(int saver, int enabled, int upload, VkDeviceSize expected) {
    uint8_t byte;
    sblk idle = {.size=expected, .fence=7, .ptr=&byte};
    g_busy = &idle; g_scratch_bytes = idle.size;
    small = enabled; test_saver = saver; vka_scr_up = upload;
    vka_span span;
    assert(vka_scratch(MB, 16, &span) && g_open[upload] == &idle && !g_busy);
    assert(idle.used == MB && g_ubytes == upload * MB);
    g_open[upload] = NULL; g_scratch_bytes = g_ubytes = 0;
    small = 1; test_saver = 2; vka_scr_up = 0;
}
static void full_blocks(int upload, int indices) {
    uint8_t data[64], byte;
    sblk tail = {.size=4*MB, .buf=1, .ptr=data, .up=upload, .indices=indices};
    sblk spare = {.size=16*MB, .buf=4, .ptr=&byte, .indices=1, .fence=7};
    sblk whole = {.size=16*MB, .buf=3, .ptr=&byte, .next=&spare, .fence=7};
    sblk large = {.size=32*MB, .buf=2, .ptr=&byte, .next=&whole, .fence=7};
    g_open[upload] = &tail; g_busy = &large; g_scratch_bytes = 68*MB;
    vka_scr_up = upload;
    vka_span s;
    assert(vka_scratch(3, 1, &s) && s.buf == 1 && !s.off);
    assert(vka_scratch(32*MB, 16, &s) && s.buf == 2 && !s.off);
    assert(vka_scratch(16*MB, 16, &s) && s.buf == 3 && !s.off);
    assert(upload ? vka_scratch(12, 16, &s) : vka_scratch_indices(12, 16, &s));
    if (upload || indices) {
        assert(s.buf == 1 && s.off == 16 && s.ptr == data + 16 && tail.used == 28);
        assert(g_busy == &spare);
    } else assert(s.buf == 4 && !s.off && !g_busy);   // the tail cannot serve indices
    assert(g_ubytes == (upload ? 48*MB + 15 : 0));
    retire(upload, 9);
    assert(!g_open[upload] && !g_ubytes && tail.fence == 9 && whole.fence == 9 && large.fence == 9);
    assert(large.up == upload && whole.up == upload && !sblk_idle(&whole, 7, 3));
    g_busy = NULL; vka_scr_up = 0; g_scratch_bytes = 0; g_hwm = (vkhw){0};
}
static void small_pressure(void) {
    uint8_t byte;
    sblk ready = {.buf=7, .ptr=&byte, .size=16*MB, .indices=1};
    g_ready = &ready; g_nready = 1; g_ready_bytes = g_scratch_bytes = ready.size;
    vka_span span;
    allocation_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(!vka_scratch(20*MB, 16, &span) && g_ready == &ready);   // too large
    allocation_error = VK_ERROR_DEVICE_LOST;
    assert(!vka_scratch(64, 16, &span) && g_ready == &ready && last_size == 4*MB && hung);
    hung = 0;
    allocation_error = VK_ERROR_OUT_OF_HOST_MEMORY;
    assert(vka_scratch_indices(64, 16, &span) && last_size == 4*MB);
    assert(span.ptr == &byte && span.buf == 7 && g_open[0] == &ready && !g_ready && !g_nready);
    assert(!g_ready_bytes && g_scratch_bytes == ready.size && g_scr_ready == 1 && !g_scr_made);
    g_open[0] = NULL; g_scratch_bytes = 0;
}
int main(void) {
    allocation_pressure();
    for (int upload = 0; upload <= 1; ++upload) {
        full_blocks(upload, 0);
        full_blocks(upload, 1);
        first_block(0, 1, upload, 16*MB);
        first_block(1, 1, upload, 4*MB);
        first_block(2, 1, upload, 4*MB);
        first_block(1, 0, upload, 16*MB);
    }
    small_pressure();
    g_ubytes = 16*MB;
    assert(vka_up_point(1) == 1 && !flushed);
    assert(vka_up_next(1, 2*MB) == 1 && !flushed);   // ordinary 64 MiB threshold
    loading = 1; batch_mb = 64;
    assert(vka_up_point(1) == 1 && !flushed);
    g_ubytes = 14*MB; batch_mb = 16;
    assert(vka_up_next(1, 3*MB) == 1 && !flushed);   // explicit threshold is not projected
    batch_mb = NAN;
    assert(vka_up_next(1, 2*MB) == 1 && !flushed);   // the next run fits exactly
    assert(vka_up_next(1, 3*MB) == 2 && flushed == 1);
    g_ubytes = 16*MB;
    assert(vka_up_cur(1) == 2);   // the original batch was sent
    fail_begin = 1;
    VkCommandBuffer last_copy = vka_up_point(2);
    assert(last_copy == vka_rp_cb() && !vka_scr_up && flushed == 2);
    assert(vka_up_point(last_copy) == last_copy);
    // The final barrier must follow the last mip's copy, even if a batch could start again now.
    assert(vka_up_cur(1) == last_copy && !vka_scr_up && g_ui < 0);
    // A nested upload can leave a batch open without moving the outer copy off replay.
    assert(vka_up_begin() == 2);
    vka_up_end();
    assert(g_ui >= 0 && vka_up_cur(1) == last_copy && !vka_scr_up);
    vka_up_end();
    assert(vka_up_begin() == 2 && vka_up_cur(2) == 2 && vka_scr_up);
    fail_submit = 1;
    assert(!vka_up_next(2, MB) && flushed == 3 && g_ui < 0);
    fail_submit = 0;
    assert(vka_up_begin() == 2);
    hung = fail_begin = 1;
    assert(!vka_up_point(2) && !vka_up_cur(2));
    hung = fail_begin = 0;
    vka_up_end();
    g_ubytes = 0;
    g_utl = 1; query_error = 1; assert(up_done() == 0); query_error = 0;
    sblk b[16] = {0};
    for (int i = 0; i < 16; i++) {
        b[i].size = i < 13 ? 4*MB : 16*MB;
        g_scratch_bytes += b[i].size;
        if (i < 14) { b[i].fence = 7; b[i].next = g_busy; g_busy = &b[i]; }
        else { b[i].next = g_ready; g_ready = &b[i]; g_ready_bytes += b[i].size; }
    }
    b[13].up = 1; b[13].fence = 3;   // retired upload
    b[12].up = 1; b[12].fence = 4;   // still in flight even though done is 7
    vka_scratch_pressure(1, 0); retire(0, 8); assert(g_scratch_bytes == 100*MB);
    quiet_cap = -1; vka_scratch_pressure(1, 100); retire(0, 8); assert(g_scratch_bytes == 100*MB);
    quiet_cap = -2; manual = 32; vka_scratch_pressure(1, 200); retire(0, 8); assert(g_scratch_bytes == 100*MB);
    manual = -1; test_saver = 1; vka_scratch_pressure(1, 300); retire(0, 8); assert(g_scratch_bytes == 100*MB);
    test_saver = 2; timeout_on_query = 1; vka_scratch_pressure(1, 350); retire(0, 8);
    assert(hung && g_scratch_bytes == 100*MB && b[12].size);
    hung = timeout_on_query = 0;
    test_saver = 2; vka_scratch_pressure(1, 400); retire(0, 8);
    assert(g_scratch_bytes == 44*MB && !b[13].size && b[12].size && g_ready_bytes == 32*MB);
    sblk open = {.size=4*MB}, upload = {.size=4*MB};
    g_open[0] = &open; g_open[1] = &upload; g_scratch_bytes += 8*MB;
    quiet_cap = 0; vka_scratch_pressure(1, 400); retire(0, 8);
    assert(g_scratch_bytes == 52*MB);   // do not churn within the same quiet interval
    vka_scratch_pressure(1, 500); retire(0, 9);
    assert(g_scratch_bytes == 44*MB && open.size && upload.size && b[12].size && g_ready == &b[15]);

    // A failed counter read cannot undo a successful wait or authorize a free.
    sblk first = {.size=32*MB, .up=1, .fence=5}, second = {.size=32*MB, .up=1, .fence=6, .next=&first};
    first.next = g_busy; g_busy = &second; g_scratch_bytes += 64*MB; query_error = -1;
    vka_up_throttle(); assert(waited == 5 && g_n_uwait == 2 && !hung);   // batches 4 and 5
    vka_up_throttle(); assert(waited == 5 && g_n_uwait == 2 && !hung);   // next miss, same completed batches
    assert(up_wait(4) && g_n_uwait == 2);   // a slot comes round again
    wait_error = VK_TIMEOUT;
    assert(!up_wait(6) && !up_wait(6) && waited == 5 && g_n_uwait == 4);   // neither wait proves completion
    wait_error = 0;
    // Device loss on the upload query also bars freeing ordinary staging.
    first.up = 0; query_error = VK_ERROR_DEVICE_LOST;
    vka_scratch_pressure(1, 600); retire(0, 10);
    assert(hung && first.size && second.size && g_scratch_bytes == 108*MB);
    hung = 0;
    assert(up_wait(6) && hung && waited == 5);
}
"""
        run_fixture(code)

    def test_ordinary_drain(self):
        run_replay("drain", "ordinary")

    def test_load_drain(self):
        for scenario in ("load", "limits"):
            with self.subTest(scenario=scenario):
                run_replay("drain", scenario)

    def test_load_block_fit(self):
        run_replay("imem", "load_fit")

    def test_block_made_ahead(self):
        run_replay("imem", "blocks")

    def test_last_zero_image_retires_during_failed_bind(self):
        run_replay("imem", "zero_bind")

    def test_larger_images_take_space_in_blocks(self):
        run_replay("imem", "holes")

    def test_memory_of_large_textures_ahead(self):
        run_replay("imem", "ahead")

    def test_mixed_image_backing(self):
        run_replay("imem", "mixed")

    def test_memory_sample_owners(self):
        run_replay("imem", "owners")

    def test_empty_block_on_allocation_failure(self):
        run_replay("imem", "oom")

    def test_pressure_during_spare_release(self):
        run_replay("imem", "spare_pressure")

    def test_upload_batch_claims(self):
        run_texture("batch_claims")

    def test_strong_parked_map(self):
        run_texture("parked_slot")

    def test_later_buffer_failure(self):
        for full, reason in (("0", "could not make a mapped block, 4194304 bytes, 0 of 16 blocks"),
                             ("1", "no block fits, 256 bytes, 16 of 16 blocks")):
            log = run_texture("later_space", full, capture=True)
            self.assertEqual(log.count("draws made up later:"), 1)
            self.assertIn(reason, log)

    def test_bound_alias_does_not_overwrite_or_redraw(self):
        run_texture("bound_alias")

    def test_gpu_prune_regret(self):
        run_texture("gpu_regret")

    def test_pool_refresh_keeps_pending_readers_and_registration(self):
        for scenario in ("", "duplicates", "alias", "both", "registration", "uploaded"):
            with self.subTest(scenario=scenario):
                run_texture("pooled_views", scenario)

    def test_pending_texture_ids_reusable_after_prune(self):
        run_texture("pending_ids")

    def test_sampler_startup_policy(self):
        for expanded in ("0", "1"):
            run_texture("sampler_startup", expanded)

    def test_separate_sampler_formats(self):
        run_texture("paired")

    def test_storage_copy_outside_render_pass(self):
        for delayed in ("1", "2"):
            with self.subTest(delayed=delayed):
                run_texture("screen_reuse", delayed)

    def test_screen_image_reused_during_present(self):
        run_texture("screen_reuse")

    def test_buffer_pool_log(self):
        self.assertIn("ID 5 slot write", run_texture("buffer_log", capture=True))

    def test_expired_buffer_slot(self):
        for replace in ("0", "1", "2", "3", "4", "5"):
            with self.subTest(replace=replace):
                run_texture("buffer_expired", replace)

    def test_buffer_pool_lifetime(self):
        run_replay("tbuf", "pool")

    def test_buffer_image_numeric_class(self):
        run_replay("tbuf", "numeric")

    def test_texel_buffer_without_image_support(self):
        run_replay("texel", sources=(DM / 'runtime/gpu/nvn_tex.c',))

    def test_virtual_buffer_image_sees_a_write_to_its_physical_page(self):
        run_replay("tbuf", "virtual_copy")

    def test_returning_buffer_copy_is_not_published_to_earlier_dispatches(self):
        run_replay("tbuf", "returning_copy")

    def test_buffer_image_loses_its_backing(self):
        run_replay("tbuf", "lost_backing")

    def test_buffer_images_drop_move_and_limits(self):
        run_replay("tbuf", "limits")

    def test_all_layers_in_few_regions(self):
        run_texture("layers")

    def test_rotating_direct_pools(self):
        run_texture("rotating")
        run_texture("rotating", "fragmented")

    def test_keep_windows_follow_out_of_ram(self):
        run_texture("keep_windows")

    def test_only_measured_play_can_turn_off_automatic_ram_saver(self):
        for case, expected in [('missing', 0), ('partial', 0), ('gap', 0),
                               ('pause', 0), ('recover', 2), ('light', 2),
                               ('rise', 0), ('budget', 1), ('prior', 1),
                               ('prior_fit', 0), ('prior_need', 1),
                               ('pinned', 2), ('pretend', 2)]:
            with self.subTest(case=case), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / 'game.mem'
                if case in ('prior', 'prior_need'):
                    path.write_text('1\n')
                if case in ('prior_fit', 'pinned', 'pretend'):
                    path.write_text('2\n')
                log = run_texture("memory_note", str(path.with_suffix('')), case, capture=True)
                self.assertEqual(int(path.read_text()) if path.exists() else 0, expected)
                if case in ('light', 'recover'):
                    self.assertIn("fits easily", log)
                if case == 'prior':
                    self.assertNotIn("fits easily", log)

    def test_clearing_explicit_off_restores_automatic_ram_saver(self):
        run_texture("live_saver")
        run_texture("live_saver", "budget")

    def test_automatic_texture_detail_follows_memory_pressure(self):
        log = run_texture("automatic_detail", capture=True)
        samples = [line for line in log.splitlines() if "RAM saver: budget" in line]
        self.assertIn("soft threshold no, 0 soft textures (0.0 MiB omitted)", samples[0])
        self.assertEqual(sum("soft threshold yes, 6 soft textures (15.0 MiB omitted)" in s for s in samples), 10)
        self.assertIn("working set 960 MiB", samples[-1])
        self.assertIn("MemAvailable n/a, PSI some10 n/a", samples[0])
        self.assertIn("sample frame 102,", samples[0])
        self.assertIn("sample frame 1252,", samples[-1])
        self.assertIn("MemAvailable 715 MiB, PSI some10 4.25%", samples[-1])
        self.assertIn("base limit 1024 MiB, keep 960 MiB", samples[-1])
        self.assertIn("total evicted 432.0 MiB", samples[-1])
        self.assertIn("saver evicted 0 images", samples[-1])
        self.assertLessEqual(max(map(len, samples)), 640)  # LogDigest

    def test_area_trim_does_not_reduce_texture_detail(self):
        run_texture("loading_detail")

    def test_large_texture_checks_current_pressure_only_on_small_devices(self):
        run_texture("large_detail")
        run_texture("large_detail", "larger")


if __name__ == "__main__":
    unittest.main()
