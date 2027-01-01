"""Exercise texture replay using host-controlled fence and descriptor operations."""
from functools import lru_cache
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


import sys
sys.path[:0] = [str(Path(__file__).resolve().parents[2] / 'prepare/tests')]
if __package__:
    from .vka_replay import DM, run_replay, run_texture
else:
    from vka_replay import REPO as DM, run_replay, run_texture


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
    def test_inline_retirement_waits_for_this_submission(self):
        vk = DM / 'runtime/vulkan'
        dev = (vk / 'vka_dev.c').read_text()
        worker = (vk / 'vka_worker.c').read_text()
        code = r"""
#include <stdint.h>
#include <stdatomic.h>
#include <assert.h>
#include <pthread.h>
#include <string.h>
#include <stdlib.h>
struct { int replay_hot; } V;
typedef struct { uint64_t last_frame, last_fence; int refs, holds; } vka_img;
typedef struct { vka_img *im; } smap_ent;
static vka_img img;
static smap_ent entry = {&img};
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static smap_ent *map_get(uint64_t serial) { return serial == 1 ? &entry : NULL; }
static uint64_t vka_frame(void) { return 4; }
"""
        code += dev[dev.index("enum { POST_RING ="):dev.index("void vka_tick_post(")]
        code += dev[dev.index("void vka_after("):dev.index("// ---------- Gates")]
        code += "static uint64_t vka_done(void) { return g_done; }\n"
        code += "static void complete(uint64_t v) { pthread_mutex_lock(&g_fmu); fence_mark(g_ended, &g_done, v);\n"
        a = dev.index("after_rec *run = NULL, **pp = &g_after;", dev.index("fence_mark(g_ended, &g_done, p->fence)"))
        code += dev[a:dev.index("\n    }", a)] + "\n}\n"
        code += take('runtime/vulkan/vka_tex.c', 'img_used')
        code += take('runtime/vulkan/vka_tex.c', 'vka_tex_acquire')
        code += take('runtime/vulkan/vka_tex.c', 'vka_tex_ref')
        code += r"""
static int worker_up, g_in_sub, destroyed, queued;
static void retire_pre(void *arg) { assert(arg == &img); queued++; }
static int up(void) { return worker_up; }
static uint64_t vka_fp_host(void *unused) { return 0; }
#define vka_fp_back(f) ((void)0)
static void vka_rp_sub_begin(void) { assert(vka_fence_last() == 1); }
static uint64_t vka_rp_sub_commit(uint64_t f) { assert(!f); return vka_fence_next(); }
typedef struct { int kind, nh, origin_ll; uint64_t serial, frame, fence, place; const uint8_t **h; } job_t;
#define vka_place_seq() 0
#define vka_place_wait(n) ((void)0)
static job_t g_cur;
static int g_pend_serial, g_pend_origin;
enum { J_SUB };
#define fence_syncs(...) ((void)sq)
#define stg_mode() 0
#define stg_queue(serial) 0
static void push(job_t *j) { free(j->h); }
static void retire(void *arg) { assert(arg == &img); destroyed++; }
static void *other(void *arg) {
    vka_img local = {0};
    assert(vka_tex_ref(&local)->last_fence == 1);
    return NULL;
}
"""
        code += worker[worker.index("void mtl_sub_begin("):worker.index("void mtl_exec(")]
        code += worker[worker.index("uint64_t mtl_sub_commit("):worker.index("// nvnQueueWaitSync on")]
        code += r"""
int main(int argc, char **argv) {
    V.replay_hot = argc > 1;
    worker_up = argc > 2;
    assert(vka_fence_next() == 1);
    complete(1);
    mtl_sub_begin();
    for (int i=0; i<8; i++) {
        pthread_t thread;
        assert(!pthread_create(&thread,NULL,other,NULL));
        assert(!pthread_join(thread,NULL));
    }
    if (worker_up) assert(mtl_sub_commit() == 2);
    assert(vka_tex_acquire(1) == &img && img.refs == 1 && img.holds == 1);
    vka_after(vka_fence_use(),retire_pre,&img);
    assert(!queued);
    if (!worker_up) {
        assert(vka_fence_last() == 1);
        assert(mtl_sub_commit() == 2);
    }
    vka_after(img.last_fence,retire,&img);
    assert(!destroyed && g_after && g_after->fence == 2);
    vka_img outside = {0};
    assert(vka_tex_ref(&outside)->last_fence == 2);
    complete(2);
    assert(queued == 1 && destroyed == 1 && !g_after);
    img.last_fence = 3;  // A pending copy owns a later fence.
    assert(vka_tex_ref(&img)->last_fence == 3);
    assert(vka_tex_acquire(1)->last_fence == 3);
    return 0;
}
"""
        run_fixture(code, args=((), ("hot",), ("hot", "worker")))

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

    def test_sparse_remap_protects_later_runs(self):
        sparse = (DM / "runtime/gpu/nvn_sparse.c").read_text()
        walk = sparse[sparse.index("static int vpt_walk("):]
        run_fixture(r"""
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <pthread.h>
static pthread_mutex_t g_vp_mu=PTHREAD_MUTEX_INITIALIZER;
typedef struct { const uint8_t *phys; uint64_t gen; } vpte;
static uint8_t pages[16384];
static struct vpool { uint8_t *base; uint64_t size; } vp={pages,sizeof pages};
static vpte table[]={{pages,1},{NULL,3},{pages+8192,1},{pages+12288,1}};
static int lookups, probes;
static struct vpool *vpool_at(const void *pool, uint64_t a) {
    lookups++;
    return a-(uintptr_t)vp.base<vp.size ? &vp : NULL;
}
#define vpt_get(v,at) (probes++, &table[(at)>>12])
static int calls;
static void nvn_dirty_protect(const uint8_t *p,uint64_t n) {
    if (!(calls++%2)) assert(p==pages && n==4096);
    else assert(p==pages+8192 && n==8192);
}
static int nvn_dirty_since(const uint8_t *p,uint64_t n,uint64_t stamp){return stamp==0;}
""" + walk + r"""
int main(void){
    uint64_t a=(uintptr_t)pages;
    assert(nvn_sparse_protect_since(&vp,a,sizeof pages,2) && calls==2);
    assert(!nvn_sparse_protect_since(&vp,a,sizeof pages,3) && calls==4);
    nvn_sparse_protect(&vp,a,sizeof pages); assert(calls==6);
    assert(nvn_sparse_since(&vp,a,sizeof pages,2,1));
    assert(!nvn_sparse_since(&vp,a,sizeof pages,3,1));
    assert(nvn_sparse_since(&vp,a,sizeof pages,3,0));
    assert(nvn_sparse_any(&vp,a,sizeof pages) && !nvn_sparse_any(&vp,a+4096,4096));
    assert(nvn_sparse_mapped(&vp,a,4096) && !nvn_sparse_mapped(&vp,a,sizeof pages));
    // Presence needs only the first backed page, even if a physical run continues.
    lookups=probes=0;
    assert(nvn_sparse_any(&vp,a+4095,2));
    assert(lookups==1 && probes==1);
    lookups=probes=0;
    assert(nvn_sparse_any(&vp,a+4096,12288));
    assert(lookups==1 && probes==2);
    assert(!nvn_sparse_any(&vp,a+4096,4096));
    assert(nvn_sparse_any(&vp,a+4096,4097));
    assert(nvn_sparse_any(NULL,a,sizeof pages)); // looked up by address
    assert(!nvn_sparse_any(&vp,a+sizeof pages,1));
    assert(nvn_sparse_since(&vp,a+sizeof pages,1,3,1));
    assert(nvn_sparse_protect_since(&vp,a+sizeof pages,1,3) && calls==6);
    assert(!nvn_sparse_any(&vp,a+1,0));
}
""")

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

    def test_linear_texture_writes(self):
        code = r"""
#include "gpu/nvn_obj.h"
#include "gpu/nvn_deswizzle.h"
#include <assert.h>
#include <stdlib.h>
#define __ANDROID__ 1
#define NVN(name,ret,...) static ret h_##name(__VA_ARGS__)
#define CTX(t) ((const tex_t *)(t))
#define P(name) h_##name
#define EXPECT(label,want,got) assert((want) == (got))
#define LOG(...) ((void)0)
#define ONCE_LOG(...) ((void)0)
#define die(...) abort()
static uint8_t *dirty;
static size_t prepared_bytes, src_row;
static int uploads, prepares;
#define dm_guest_write_prepare(p,n) (dirty=(p),prepared_bytes=(n),prepares++)
#define mtl_tex_cpu_written(...) abort()
#define mtl_tex_write_region(t,l,b,r,s,row,img) (src_row=(row),uploads++)
"""
        code += take('runtime/nvn/hle_nvn.c', 'write_region_bl write_texels nvnTextureWriteTexels nvnTextureWriteTexelsStrided')
        code += r"""
// Linear writes use the pool pitch independently of the caller's row pitch. Compare the entire
// backing store so writes into row padding, neighboring texels or either guard are visible.
int main(void) {
    const struct { int flags, stride, pitch; } cases[] = {
        {NVN_TEXTURE_FLAGS_LINEAR, 96, 96}, {NVN_TEXTURE_FLAGS_LINEAR, 0, 64},
        {NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET, 256, 256}, {NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET, 0, 128},
    };
    uint8_t mem[2048], want[sizeof mem], src[5 * 36];
    for (size_t i = 0; i < sizeof src; i++) src[i] = (uint8_t)(i + 1);
    const NVNcopyRegion full = {0, 0, 0, 9, 5, 1}, part = {2, 1, 0, 3, 3, 1};
    const NVNcopyRegion invalid[] = {{-1, 0, 0, 1, 1, 1}, {8, 0, 0, 2, 1, 1}, {0, 4, 0, 1, 2, 1}, {0, 0, 1, 1, 1, 1}};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pool_t pool = {.mem = mem, .size = sizeof mem, .flags = NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED};
        NVNtexture texture = {0};
        tex_t *t = (tex_t *)&texture;
        t->pool = &pool; t->off = 256; t->mem = mem + t->off;
        t->d = (nvn_texdesc){.target = NVN_TEXTURE_TARGET_2D, .format = NVN_FORMAT_RGBA8, .flags = cases[i].flags,
                             .width = 9, .height = 5, .depth = 1, .levels = 1, .stride = cases[i].stride};
        nvn_tex_layout(&t->d, &t->L);
        int pitch = cases[i].pitch;
        EXPECT("linear storage pitch", 5 * pitch, t->L.size);
        memset(mem, 0xcd, sizeof mem); memcpy(want, mem, sizeof mem);
        for (int y = 0; y < 5; y++) memcpy(want + t->off + y * pitch, src + y * 36, 36);
        P(nvnTextureWriteTexels)(&texture, NULL, &full, src);
        assert(dirty == t->mem && prepared_bytes == 4*pitch+36 && uploads == 1 && src_row == 36);
        EXPECT("linear full write preserves padding", 0, memcmp(mem, want, sizeof mem));

        memcpy(mem, want, sizeof mem);
        for (int y = 0; y < 3; y++) memcpy(want + t->off + (y + 1) * pitch + 8, src + y * 20, 12);
        P(nvnTextureWriteTexelsStrided)(&texture, NULL, &part, src, 20, 0);
        assert(dirty == t->mem + pitch + 8 && prepared_bytes == 2*pitch+12 && uploads == 2 && src_row == 20);
        EXPECT("linear strided subrectangle preserves neighbors", 0, memcmp(mem, want, sizeof mem));

        memset(mem, 0xcd, sizeof mem); memcpy(want, mem, sizeof mem);
        for (unsigned k = 0; k < sizeof invalid / sizeof invalid[0]; k++)
            P(nvnTextureWriteTexels)(&texture, NULL, &invalid[k], src);
        EXPECT("linear invalid regions leave storage intact", 0, memcmp(mem, want, sizeof mem));
        P(nvnTextureWriteTexelsStrided)(&texture, NULL, &part, src, 8, 0);
        P(nvnTextureWriteTexelsStrided)(&texture, NULL, &part, src, -1, 0);
        pool.size = t->off + 4*pitch+35;
        P(nvnTextureWriteTexels)(&texture, NULL, &full, src);
        pool.size = sizeof mem;
        // A virtual address may be inaccessible. Use an observable stand-in for the reserved range.
        pool.flags = NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
        P(nvnTextureWriteTexels)(&texture, NULL, &full, src);
        EXPECT("linear virtual pool gets no CPU stores", 0, memcmp(mem, want, sizeof mem));
        assert(uploads == 2 && prepares == 2);
        uploads = prepares = 0;
    }
}
"""
        run_fixture(code, DM / "runtime/gpu/nvn_tex.c", DM / "runtime/gpu/nvn_deswizzle.c")

    def test_linear_read_after_writeback(self):
        run_texture("linear_read")

    def test_sparse_read_texels_region(self):
        run_texture("sparse_read")

    def test_timestamp_clear_order(self):
        src = whole(DM / "runtime/vulkan/vka_exec.c")
        def block(first, end):
            start = src.index(first)
            return src[start:src.index(end, start)]

        run_fixture(r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define vka_tbuf_wrote(a,n) ((void)0)
#define vka_late_gpu(a,n) ((void)0)
#define grid_copy(...) abort()
static struct { int ub_join, ub_shadows; } V;
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
enum { NVN_COUNTER_TYPE_TIMESTAMP = 3, NVN_COUNTER_TYPE_TIMESTAMP_TOP = 4 };
#define DM_GENERIC_HOST 1
#define DM_GAME_RENDER_COND 2
#define RCG_SAT 65535
#define vka_addr(a,n,b,c,d) 1
void vka_rc_transfer(uint64_t, uint64_t);
int vka_counter_source(uint64_t);
#define VRED_ONCE(...) abort()
#define vka_done() 0
static int raw;
#define gml_may_write(...) raw
static int locks;
static int counted_lock(pthread_mutex_t *mu) { locks++; return pthread_mutex_lock(mu); }
#define pthread_mutex_lock counted_lock
""" + take('runtime/vulkan/vka_tex.c', 'GW_COPY gw_t g_gw g_ngw g_gwseq g_ub_write_epoch GWK_BITS gwk g_gwk gwk_note gwk_over vka_ub_write_epoch g_gw_due gw_add mip_moves vka_tex_gw_fill '
          'vka_tex_gw_update vka_tex_gw_opaque')
    + section("uint64_t vka_tex_counter_mark(", '#endif')
    + take('runtime/vulkan/vka_exec.c', 'pop g_post g_npost')
    + take('runtime/vulkan/vka_exec.c', 'RCK_TS rc_ent RCM_MAX g_rcm g_rcm_cap g_n_sub g_rc_rec g_rc_subf rcm_find rc_note rc_sub_done')
    + take('runtime/vulkan/vka_exec.c', 'rc_store_slot g_rc_slots g_rc_used g_rc_mu g_rc_live g_rc_store_lo g_rc_pages g_rc_unlogged vka_rc_unlogged vka_counter_source rc_touched rc_reserve '
          'vka_rc_transfer rc_store') + r"""
int main(void) {
    uint32_t mem[12], expected[12];
    uint64_t a = (uintptr_t)(mem + 2), rec[2] = {0, UINT64_C(0x1020304050607080)};
    pop ops[3]; g_post = ops; g_npost = 3; g_n_sub = 1; g_rc_rec = 1;
    // Keep page history for a future predicate even before the first timestamp.
    vka_rc_transfer(a, 4);
    assert(locks == 0 && rc_touched(a));
    ops[0] = (pop){.addr = a, .q1 = rc_reserve(a)};
    ops[1] = (pop){.addr = a + 64, .q1 = rc_reserve(a + 64)};
    locks = 0;
    vka_rc_transfer(a - 4, 4);
    vka_rc_transfer(a + 80, 4);
    assert(locks == 0);
    vka_rc_transfer(a - 4, 8);
    vka_rc_transfer(a + 76, 8);
    assert(g_rc_slots[ops[0].q1 - 1].mask == 15 && g_rc_slots[ops[1].q1 - 1].mask == 0xf000);
    rc_store(ops, NULL);
    rc_store(ops + 1, NULL);
    ops[0].q1 = rc_reserve(a);
    locks = 0;
    vka_rc_transfer(a + 64, 4);
    assert(locks == 0);
    rc_store(ops, NULL);
    for (int start = 0; start < 12; start++) for (int stop = start + 1; stop <= 12; stop++) {
        g_ngw = 0;
        memset(mem, 0xa5, sizeof mem);
        memcpy(expected, mem, sizeof mem);
        memcpy(expected + 2, rec, 16);
        vka_tex_gw_fill(a, 8, 19);   // the timestamp supersedes this fill
        ops[0] = (pop){2, 0, 0, NVN_COUNTER_TYPE_TIMESTAMP, a, 0, rc_reserve(a)};
        ops[1] = (pop){2, 0, 1, NVN_COUNTER_TYPE_TIMESTAMP_TOP, a, 0, rc_reserve(a)};
        ops[2] = (pop){1, 0, 0, 0, a};
        rc_note(a, RCK_TS, 0, 0, 0);
        uint64_t dst = (uintptr_t)(mem + start), size = 4 * (stop - start);
        for (uint32_t x = 4; x <= 5; x++) {
            vka_tex_gw_fill(dst, size, x);
            for (int k = start; k < stop; k++) expected[k] = x;
        }
        assert(ops[0].q1 != ops[1].q1 && ops[2].q1 == 0);
        for (int i = 0; i < 2; i++) {
            uint64_t v = 0;
            if (i) memcpy(&v, mem + 6, 8);
            assert(vka_tex_counter_read(a + 16 * i, i ? 0 : rcm_find(a)->since, 0, &v));
            assert(!memcmp(&v, expected + 2 + 4 * i, 8));
        }
        for (int j = 0; j < 12; j++) assert(mem[j] == 0xa5a5a5a5u);
        for (int j = start; j < stop; j++) mem[j] = 5;
        rc_store(&ops[0], rec); rc_store(&ops[1], rec);
        assert(!memcmp(mem, expected, sizeof mem));
    }
    g_ngw = 0;
    uint64_t v = 0;
    vka_tex_gw_fill(a, 8, 23);
    assert(!vka_tex_counter_read(a, 0, 0, NULL));
    vka_tex_gw_opaque(a, 4);
    assert(!vka_tex_counter_read(a, 0, 0, &v));
    vka_tex_gw_fill(a, 4, 7);
    assert(vka_tex_counter_read(a, 0, 0, &v) && v == ((uint64_t)23 << 32 | 7));
    for (int j = 0; j < g_ngw; j++) g_gw[j].fence = 10;
    assert(vka_tex_counter_read(a, 0, 10, NULL));
    v = 12;
    assert(vka_tex_counter_read(a, 0, 10, &v) && v == 12);
    raw = 1;
    assert(!vka_tex_counter_read(a, 0, 9, &v));
    // Delay completion across a copy, growth and a later report at the same address.
    pop held[129];
    for (int i = 0; i < 129; i++) {
        ops[0].q1 = rc_reserve(a);
        held[i] = ops[0];
    }
    g_n_sub++;
    vka_rc_transfer(a, 8);
    ops[0].q1 = rc_reserve(a);
    memset(mem + 2, 0x35, 8);
    for (int i = 128; i >= 0; i--) rc_store(&held[i], rec);
    assert(mem[2] == 0x35353535 && mem[3] == 0x35353535);
    rc_store(ops, rec);
    assert(!memcmp(mem + 2, rec, 16));
    assert(g_rc_used == 130);
    assert(!g_rc_live && rc_touched(a) && !rc_touched(a + 0x8000));
    ops[0].q1 = rc_reserve(a);
    rc_store(ops, NULL);
    assert(!g_rc_live);
    g_ngw = raw = 0;
    vka_tex_gw_fill(a, 8, 5);
    rc_note(a, RCK_OQ, 17, 1, 0);
    assert(rcm_find(a)->q0 == 17);
    assert(vka_tex_counter_read(a, rcm_find(a)->since, 0, NULL));
    vka_tex_gw_fill(a, 4, 7);
    assert(!vka_tex_counter_read(a, rcm_find(a)->since, 0, NULL));
    g_ngw = 0;
    uint64_t src = UINT64_C(0x1122334455667788);
    ops[0].q1 = rc_reserve(a);
    rc_note(a, RCK_TS, 0, 0, 0);
    gw_add(GW_COPY, a + 1, 3, (uintptr_t)&src, 0, NULL);
    v = 0;
    assert(vka_tex_counter_read(a, rcm_find(a)->since, 0, &v) && v == 0x66778800);
    memcpy((char *)mem + 9, &src, 3);
    rc_store(ops, rec);
    assert(mem[2] == 0x66778800 && !mem[3]);
    vka_tex_gw_opaque((uintptr_t)&src, 1);
    assert(!vka_tex_counter_read(a, 0, 0, &v));
    vka_tex_gw_update(a, 8, &src);
    assert(vka_tex_counter_read(a, 0, 0, &v) && v == src);
    free(g_gw[g_ngw - 1].data);
    free(g_rc_slots); free(g_rcm); free(g_gw);
}
""")

    def run_counter_fixture(self, main):
        obj = (DM / "runtime/gpu/nvn_obj.h").read_text()
        src = whole(DM / "runtime/vulkan/vka_exec.c")

        def block(first, end):
            start = src.index(first)
            return src[start:src.index(end, start)]

        run_fixture(r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vulkan/vka_gml.h"
#include "vulkan/vka_rcgpu.h"
#define DM_GENERIC_HOST 1
#define DM_GAME_RENDER_COND 2
static int gpu;
#define VKA_ENV(k,d) (d)
static int vka_rcg_enabled(void) { return gpu; }
#define VRED_ONCE(...) ((void)0)
#define vka_static(...) 0
#define vka_scratch(n,align,s) (*(s) = (vka_span){.ptr=scratch}, allow_scratch)
#define vka_addr(a,n,b,c,d) ((n) == 1 ? ++source_reads : 1)
#define vka_tbuf_wrote(a,n) ((void)0)
#define vka_late_gpu(a,n) ((void)0)
#define grid_copy(...) abort()
#define vka_done() done
#define vka_tf_enabled() 0
#define vka_draw_run_break() ((void)0)
static const uint8_t *g_xret[17];
static int g_nxret;
static int allow_scratch, source_reads;
static uint8_t scratch[VKA_GML_BYTES];
typedef struct { VkBuffer buf; VkDeviceSize off; uint8_t *ptr; } vka_span;
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static struct { int sb_align, ub_join, ub_shadows, driver_id; } V;
static struct { int rc_cat, rc_gpu, rc_slot, rc_inv; } S;
static struct { int buf; } G;
static uint64_t done, g_oq_head;
enum { OQ_N = 64 };
void vka_rc_transfer(uint64_t, uint64_t);
int vka_counter_source(uint64_t);
""" + take('runtime/vulkan/vka_tex.c', 'GW_COPY gw_t g_gw g_ngw g_gwseq g_ub_write_epoch GWK_BITS gwk g_gwk gwk_note gwk_over vka_ub_write_epoch g_gw_due gw_add mip_moves vka_tex_gw_fill '
          'vka_tex_gw_update vka_tex_gw_opaque')
    + take('runtime/vulkan/vka_tex.c', 'gml_table gml_log g_gml_pending g_gml_pages vka_tex_gml_take')
    + take('runtime/vulkan/vka_tex.c', 'gml_may_write vka_tex_raw_pending vka_tex_counter_mark vka_tex_counter_read')
    + take('runtime/vulkan/vka_exec.c', 'pop g_post g_npost')
    + take('runtime/vulkan/vka_exec.c', 'RCK_TS rc_ent RCM_MAX g_rcm g_rcm_cap g_n_sub g_rc_rec g_rc_subf rcm_find rc_note rc_sub_done')
    + take('runtime/vulkan/vka_exec.c', 'g_rcg_lo g_rcs_n RCG_RING rcg_ent g_rcgr g_rcgr_h g_rcg_cur')
    + take('runtime/vulkan/vka_exec.c', 'rc_store_slot g_rc_slots g_rc_used g_rc_mu g_rc_live g_rc_store_lo g_rc_pages g_rc_unlogged vka_rc_unlogged vka_counter_source rc_touched rc_reserve '
          'vka_rc_transfer rc_store')
    + take('runtime/vulkan/vka_exec.c', 'rc_known')
    + obj[obj.index("typedef struct { uint16_t op, arg; uint32_t size; } op_hdr;"):obj.index("// Payload (immediately follows op_hdr)")]
    + next(line.split("//")[0] for line in obj.splitlines() if "} p_render_cond;" in line)
    + take('runtime/vulkan/vka_exec.c', 'memu_allowed')
    + take('runtime/vulkan/vka_exec.c', 'rc_side rc_block_ok')
    + take('runtime/vulkan/vka_exec.c', 'rc_cond')
    + take('runtime/vulkan/vka_draw.c', 'gmem_log') + main)

    def test_completed_counter_results_control_the_next_block(self):
        src = whole(DM / "runtime/vulkan/vka_exec.c")
        at = src.index("\n", src.index("            if (q) g_slot_nq[")) + 1
        self.run_counter_fixture(r"""
#include "gpu/nvn.h"
static int g_tfc_on, enable_tf, enable_stats, g_cb = 1;
#undef vka_tf_enabled
#define vka_tf_enabled() enable_tf
#define ps_mark(t,ad) (enable_stats && (t) == NVN_COUNTER_TYPE_INPUT_VERTICES)
#define ps_value(t) 0
#define VRED(...) ((void)0)
#define post(...) ((void)0)
""" + take("runtime/vulkan/vka_exec.c", "tfc_type oq_seg") + r"""
static void report(uint64_t t, uint64_t ad) {
    int counted = t == NVN_COUNTER_TYPE_SAMPLES_PASSED;
    oq_seg sg = {.fresh=1};
""" + src[at:src.index("            if (atomic_load_explicit(&g_synclog,", at)] + r"""
}
int main(void) {
    uint64_t pair[4] = {0};
    p_render_cond rc = {.addr=(uintptr_t)pair, .mode=1};
    enable_tf = enable_stats = gpu = G.buf = 1;
    g_rc_rec = 1;
    int types[] = {NVN_COUNTER_TYPE_INPUT_VERTICES, NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN,
                   NVN_COUNTER_TYPE_PRIMITIVES_GENERATED};
    for (int i=0; i<3; i++) {
        unsigned sub = ++g_n_sub;
        report(types[i], rc.addr);
        assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
        g_rc_subf[sub].sub = sub; g_rc_subf[sub].fence = ++done + 1; g_n_sub++;
        assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
        pair[0] = pair[2] = i + 1; done++;
        assert(rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_SKIP);
        pair[2]++;
        assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_DRAW);
        enable_tf = enable_stats = 0;
        report(types[i], rc.addr);
        g_n_sub++;
        pair[0] = pair[2] = 0;
        assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
        enable_tf = enable_stats = 1;
    }
}
""")

    def test_depth_resolve_preserves_gpu_render_conditions(self):
        self.run_counter_fixture(r"""
int main(void) {
    uint64_t pair[4] = {0};
    p_render_cond rc = {.addr=(uintptr_t)pair, .mode=1};
    // Simulate a copied, pending query and an in-flight timestamp with known zero count.
    g_n_sub = g_rc_rec = 1;
    rc_note(rc.addr, RCK_OQ, 3, 1, 0);
    rc_note(rc.addr + 16, RCK_TS, 0, 0, 0);
    gpu = G.buf = 1;
    g_rcg_copied = g_oq_head = 4;
    op_hdr ops[] = {{OP_DRAW, .size = 8}, {OP_BARRIER, .size = 8}, {OP_RENDER_COND, .size = 8}};
    assert(!rc_cond(&rc, (const uint8_t *)ops) && S.rc_cat == RCG_GPU && S.rc_slot == 3);
    S.rc_gpu = 0;
    ops[1].op = OP_RESOLVE_DEPTH;
    assert(!memu_allowed(ops[1].op));
    assert(!rc_cond(&rc, (const uint8_t *)ops) && S.rc_cat == RCG_GPU && S.rc_gpu);
    assert(S.rc_slot == 3 && !S.rc_inv);
    op_hdr sub[] = {{OP_RESOLVE_DEPTH, .size = 8}, {OP_END, .size = 8}};
    struct { op_hdr call; const op_hdr *addr; op_hdr next; } list =
        {{OP_CALL, .size = 16}, sub, {OP_RENDER_COND, .size = 8}};
    rc.mode = 0;
    assert(!rc_cond(&rc, (const uint8_t *)&list) && S.rc_cat == RCG_GPU && S.rc_inv);
    unsigned reject[] = {OP_CLEAR_DS, OP_DISPATCH, OP_COPY_B2B, OP_SET_RT};
    for (int i = 0; i < 4; i++) {
        S.rc_gpu = 0;
        ops[1].op = reject[i];
        assert(!rc_cond(&rc, (const uint8_t *)ops) && S.rc_cat == RCG_UNKNOWN && !S.rc_gpu);
    }
    free(g_rcm);
}
""")

    def test_unlogged_store_defers_counter_decisions_until_completion(self):
        self.run_counter_fixture(r"""
int main(void) {
    uint64_t mem[516] = {0}, src = 7, a = (uintptr_t)mem;
    uint64_t *other = mem + 512; other[2] = 7;
    p_render_cond rc = {.addr=a, .mode=0};
    VkDescriptorBufferInfo bi;
    g_n_sub = g_rc_rec = 1;
    rc_note(a, RCK_TS, 0, 0, 0);
    gw_add(GW_COPY, a, 8, (uintptr_t)&src, 0, NULL);
    uint64_t table[3][4] = {{0}, {(uintptr_t)&src, (uintptr_t)&src + 8}, {a, a + sizeof mem}};
    assert(rc_cond(&rc, NULL) && source_reads == 8);
    allow_scratch = 1;
    assert(gmem_log(&bi, (uint8_t *)table, 2) && !g_gml_pending && g_gml_none == 1);
    source_reads = 0;
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN && !source_reads);
    vka_tex_gw_fill(a, 8, 7);
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
    g_rc_subf[1].sub = 1; g_rc_subf[1].fence = 9;
    g_n_sub++; done = 8;
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
    // A new report without transfers bypasses the ordinary page filter.
    rc.addr = (uintptr_t)other;
    assert(!rc_touched(rc.addr) && !rc_touched(rc.addr + 23));
    rc_note(rc.addr, RCK_TS, 0, 0, 0);
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
    done = 9;
    assert(rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_SKIP);
    gw_add(GW_COPY, rc.addr, 8, (uintptr_t)&src, 0, NULL);
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_DRAW && source_reads == 8);
    // When even scratch fails, the descriptor writer can still bind a sink or null log.
    allow_scratch = 0;
    assert(!gmem_log(&bi, (uint8_t *)table, 2));
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN && source_reads == 8);
    // The next condition may arrive after the recorder has reused the fence slot.
    g_rc_subf[2].sub = 66; g_rc_subf[2].fence = 74;
    g_n_sub = 67; done = 73; g_ngw = 0;
    assert(rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_SKIP);
    free(g_rcm); free(g_gw);
}
""")

    def test_integer_clear_uses_the_actual_attachment_type(self):
        convert = take('runtime/vulkan/vka_exec.c', 'clear_integer_view')
        run_fixture(r"""
#include <assert.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "vulkan/vka_fmtlist.h"
typedef struct { VkFormat vk; int kind; } vka_fmt;
typedef struct { vka_fmt f; vkfl fl; } vka_img;
""" + convert + r"""
static void pair(VkFormat u, VkFormat s, uint32_t max) {
    for (int sign = 0; sign <= 1; sign++) {
        vka_img im = { .f = sign ? (vka_fmt){s, 2} : (vka_fmt){u, 1} };
        vka_fmt f = sign ? (vka_fmt){u, 1} : (vka_fmt){s, 2};
        VkClearColorValue pos = {.uint32 = {max, max/2+1, 0, max/2}};
        VkClearColorValue neg = {.uint32 = {UINT32_MAX, 0u-(max/2+1), 0, max/2}};
        VkClearColorValue v = sign ? pos : neg;
        VkFormat wanted = f.vk;
        im.fl.any = 1;
        clear_integer_view(&im, &f, &v);
        assert(f.vk == wanted && !memcmp(&v, sign ? &pos : &neg, sizeof v));
        im.fl = (vkfl){.x = {wanted}, .nx = 1};
        clear_integer_view(&im, &f, &v);
        assert(f.vk == wanted && !memcmp(&v, sign ? &pos : &neg, sizeof v));
        im.fl = (vkfl){0};
        clear_integer_view(&im, &f, &v);
        assert(f.vk == im.f.vk && f.kind == im.f.kind && !memcmp(&v, sign ? &neg : &pos, sizeof v));
    }
}
int main(void) {
#define CHECK_PAIR(name, max) pair(VK_FORMAT_##name##_UINT, VK_FORMAT_##name##_SINT, max)
    CHECK_PAIR(R8, 255); CHECK_PAIR(R8G8, 255); CHECK_PAIR(R8G8B8A8, 255);
    CHECK_PAIR(R16, 65535); CHECK_PAIR(R16G16, 65535); CHECK_PAIR(R16G16B16A16, 65535);
    CHECK_PAIR(R32, UINT32_MAX); CHECK_PAIR(R32G32, UINT32_MAX);
    CHECK_PAIR(R32G32B32, UINT32_MAX); CHECK_PAIR(R32G32B32A32, UINT32_MAX);
    vka_img im = { .f = {VK_FORMAT_R8G8_SINT, 2} };
    vka_fmt other[] = {{VK_FORMAT_R16_UINT, 1}, {VK_FORMAT_R8G8_UNORM, 0}, im.f};
    for (int i = 0; i < 3; i++) {
        vka_fmt f = other[i];
        VkClearColorValue v = {.uint32 = {255}};
        clear_integer_view(&im, &f, &v);
        assert(f.vk == other[i].vk && v.uint32[0] == 255);
    }
    return 0;
}
""")

    def test_android_command_dispatch_preserves_slot_wrappers(self):
        hle = whole(DM / 'runtime/nvn/hle_nvn.c')
        first = hle.index('static void *nvn_lookup(')
        lookup = hle[first:hle.index('\n}', first) + 2]
        run_fixture(r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#define __ANDROID__ 1
#define NVN_NFUNC 2
#define LOG(...) ((void)0)
#define LOGQ(...) ((void)0)
static int count;
static int nvn_counting(void) { return count; }
static void nvn_init_slots(void) {}
static void nvn_unimpl_entry(void) {}
static void nvn_big_entry(void) {}
static void nvn_prof_entry(void) {}
static void nvn_nop(void) {}
static void record(void) {}
static const char *nvn_names[] = {"nvnDeviceInitialize", "nvnCommandBufferSetLineWidth"};
static struct { void *fn; } nvn_slot[NVN_NFUNC];
static int slots[4];
static void *nvn_thunk[] = {slots, slots+1}, *nvn_thunk_fast[] = {slots+2, slots+3};
''' + lookup + r'''
int main(void) {
    void *entries[] = {nvn_unimpl_entry, nvn_big_entry, nvn_prof_entry, nvn_nop, record};
    for (count = 0; count <= 1; count++) {
        assert(!nvn_lookup("missing"));
        for (unsigned i = 0; i < NVN_NFUNC; i++) {
            for (unsigned j = 0; j < sizeof entries / sizeof *entries; j++) {
                nvn_slot[i].fn = entries[j];
                void *expected = count ? nvn_thunk[i] :
                    (i == 1 && entries[j] == record ? entries[j] : nvn_thunk_fast[i]);
                assert(nvn_lookup(nvn_names[i]) == expected);
            }
        }
    }
    return 0;
}
''')

    def test_android_control_memory_refills_and_guards(self):
        src = whole(DM / "runtime/nvn/hle_nvn.c")

        def part(start, end):
            i = src.index(start)
            return src[i:src.index(end, i)]

        run_fixture(r"""
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#define __ANDROID__ 1
#include "gpu/nvn_obj.h"
#define CB(c) ((cmd_t *)(c))
#define NVN(name, ret, ...) static ret h_##name(__VA_ARGS__)
#define NVN_NOPROTO NVN
#define LOG(...) ((void)0)
#define LOGQ(...) ((void)0)
static _Alignas(8) uint8_t host[128], guest[64], fresh[128], ctl[48], more[272];
static int prepared, commands, controls, lent;
static _Atomic int g_control_records;
static size_t grant;
static void *writes[8];
static size_t sizes[8];
static void dm_guest_write_prepare(void *p, size_t n) {
    assert(prepared < 8);
    for (size_t i = 0; i < n; ++i) assert(((uint8_t *)p)[i] == 0xee);
    writes[prepared] = p;
    sizes[prepared++] = n;
}
static size_t hostseg_size(cmd_t *o, int p, size_t n) { assert(n == 32); return sizeof host; }
static uint8_t *hostseg_take(cmd_t *o, size_t n) { assert(n == sizeof host); lent++; return host; }
uint64_t dm_nvn_frame_count(void) { return 0; }
""" + take('runtime/nvn/hle_nvn.c', 'OP_RESERVE nvnCommandBufferInitialize nvnCommandBufferFinalize nvnCommandBufferSetMemoryCallback nvnCommandBufferGetMemoryCallback '
          'nvnCommandBufferSetMemoryCallbackData nvnCommandBufferGetMemoryCallbackData align8 g_cs g_cs_mu cs_on cs_op cs_dump put_hdr cmd_new_segment')
        + take('runtime/nvn/hle_nvn.c', 'nvnCommandBufferAddControlMemory control_record record_shader_scratch nvnCommandBufferSetShaderScratchMemory record_compute_priority '
              'nvnCommandBufferSetComputeWorkloadPriority record_resource_occupancy nvnCommandBufferSetResourceOccupancy cmd_alloc_keep cmd_alloc '
              'nvnCommandBufferBeginRecording nvnCommandBufferEndRecording nvnCommandBufferIsRecording')
        + take('runtime/nvn/hle_nvn.c', 'nvnCommandBufferGetCommandMemoryUsed nvnCommandBufferGetControlMemoryUsed nvnCommandBufferGetControlMemoryFree nvnCommandBufferGetControlMemorySize '
              'nvnCommandBufferGetCommandMemoryFree nvnCommandBufferGetCommandMemorySize nvnCommandBufferSetCommandMemoryCallbackEnabled '
              'nvnCommandBufferSetControlMemoryCallbackEnabled') + r"""
static void refill(NVNcommandBuffer *c, NVNcommandBufferMemoryEvent event, size_t n, void *data) {
    assert(data == &prepared);
    if (event == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY) {
        assert(n == 32);
        commands++;
        cmd_new_segment(CB(c), fresh, sizeof fresh);
    } else {
        assert(event == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_CONTROL_MEMORY && n == 256);
        controls++;
        if (grant) h_nvnCommandBufferAddControlMemory(c, more, grant);
    }
}
static void check_usage(NVNcommandBuffer *c, size_t used, size_t size) {
    assert(h_nvnCommandBufferGetControlMemorySize(c) == size);
    assert(h_nvnCommandBufferGetControlMemoryUsed(c) == used);
    assert(h_nvnCommandBufferGetControlMemoryFree(c) == size - used);
}
int main(void) {
    NVNcommandBuffer obj, *c = &obj;
    uint32_t values[] = {0, 1, 0x100, 0x102, 255, UINT32_MAX};
    pool_t pool = {.mem = guest};
    assert(h_nvnCommandBufferInitialize(c, NULL));
    h_nvnCommandBufferSetMemoryCallback(c, refill);
    h_nvnCommandBufferSetMemoryCallbackData(c, &prepared);
    h_nvnCommandBufferBeginRecording(c);
    h_nvnCommandBufferSetShaderScratchMemory(c, NULL, 0, 8);
    h_nvnCommandBufferSetComputeWorkloadPriority(c, 1);
    check_usage(c, 0, 0);
    assert(!controls && !prepared);
    g_control_records = 1;
    g_cs.on = 1;
    cs_op(OP_CLEAR_COLOR_UI, 32);
    cs_op(OP_COUNT_, 64);
    assert(g_cs.op_b[OP_CLEAR_COLOR_UI] == 32 && g_cs.op_n[OP_CLEAR_COLOR_UI] == 1);
    grant = 256;
    for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) {
        int ce = !!(uint8_t)values[i], te = !!(uint8_t)values[j];
        memset(guest, 0xaa, sizeof guest);
        memset(host, 0xaa, sizeof host);
        memset(fresh, 0xaa, sizeof fresh);
        memset(ctl, 0xee, sizeof ctl);
        memset(more, 0xee, sizeof more);
        prepared = commands = controls = lent = 0;
        assert(h_nvnCommandBufferInitialize(c, NULL));
        h_nvnCommandBufferSetMemoryCallback(c, refill);
        h_nvnCommandBufferSetMemoryCallbackData(c, &prepared);
        h_nvnCommandBufferSetControlMemoryCallbackEnabled(c, !te);
        h_nvnCommandBufferSetCommandMemoryCallbackEnabled(c, !ce);
        h_nvnCommandBufferSetControlMemoryCallbackEnabled(c, values[j]);
        h_nvnCommandBufferSetCommandMemoryCallbackEnabled(c, values[i]);
        cmd_new_segment(CB(c), guest, 32);
        h_nvnCommandBufferAddControlMemory(c, ctl, 32);
        h_nvnCommandBufferBeginRecording(c);
        uint8_t *first = cmd_alloc(CB(c), 16);
        assert(first == guest && !prepared);
        put_hdr(first, OP_PATCH_SIZE, 16);
        h_nvnCommandBufferSetShaderScratchMemory(c, (NVNmemoryPool *)&pool, 41, 0x100000013ULL);
        assert(prepared == 1 && writes[0] == ctl && sizes[0] == 16);
        assert(ctl[0] == 17 && ctl[1] == 0xee && ctl[2] == 0xee && ctl[3] == 0xee);
        uint8_t *dest;
        uint32_t word;
        memcpy(&word, ctl + 4, 4);
        memcpy(&dest, ctl + 8, 8);
        assert(word == 19 && dest == guest + 41 && !controls);
        check_usage(c, 16, 32);
        assert(h_nvnCommandBufferGetCommandMemoryUsed(c) == 16);
        uint8_t *second = cmd_alloc(CB(c), 16);
        put_hdr(second, OP_PATCH_SIZE, 16);
        assert(second == (ce ? fresh : host) && commands == ce && lent == !ce && !controls);
        op_hdr jump;
        memcpy(&jump, guest + 16, 8);
        memcpy(&dest, guest + 24, 8);
        assert(jump.op == OP_JUMP && jump.size == 16 && dest == second && guest[32] == 0xaa);
        h_nvnCommandBufferSetComputeWorkloadPriority(c, 0xfedc0123);
        assert(controls == te && commands == ce && ctl[32] == 0xee);
        if (te) {
            assert(prepared == 3 && writes[1] == ctl + 16 && sizes[1] == 16);
            assert(ctl[16] == 4 && ctl[23] == 0xee);
            memcpy(&dest, ctl + 24, 8);
            assert(dest == more);
        } else assert(prepared == 2 && more[0] == 0xee);
        uint8_t *p = te ? more : ctl + 16;
        assert(writes[prepared - 1] == p && sizes[prepared - 1] == 8);
        memcpy(&word, p + 4, 4);
        assert(p[0] == 107 && p[1] == 0xee && p[3] == 0xee && word == 0xfedc0123);
        h_nvnCommandBufferSetComputeWorkloadPriority(c, 9);
        check_usage(c, te ? 16 : 32, te ? 256 : 32);
        if (!te) {
            h_nvnCommandBufferSetComputeWorkloadPriority(c, 4);
            assert(prepared == 3 && !controls && ctl[32] == 0xee);
        }
        assert(h_nvnCommandBufferEndRecording(c) == (NVNcommandHandle)guest);
        assert(second[16] == OP_END && second[24] == 0xaa);
        h_nvnCommandBufferBeginRecording(c);
        check_usage(c, te ? 16 : 32, te ? 256 : 32);
        h_nvnCommandBufferAddControlMemory(c, ctl, 32);
        assert(more[16] == 0xee);
        check_usage(c, 0, 32);
    }
    for (grant = 0; grant <= 32; grant++) {
        assert(h_nvnCommandBufferInitialize(c, NULL));
        prepared = controls = 0;
        memset(more, 0xee, sizeof more);
        h_nvnCommandBufferSetMemoryCallback(c, refill);
        h_nvnCommandBufferSetMemoryCallbackData(c, &prepared);
        h_nvnCommandBufferBeginRecording(c);
        h_nvnCommandBufferSetShaderScratchMemory(c, NULL, 123, 0);
        assert(controls == 1 && prepared == (grant == 32));
        check_usage(c, grant == 32 ? 16 : 0, grant);
        if (grant == 32) {
            assert(more[0] == 17);
            for (int k = 4; k < 16; k++) assert(!more[k]);
        }
        for (int k = prepared * 16; k < sizeof more; k++) assert(more[k] == 0xee);
    }
    return 0;
}
""")


    def test_android_integer_clear_record_size_and_values(self):
        record = take('runtime/nvn/hle_nvn.c', 'clear_integer')
        run_fixture(r"""
#include <assert.h>
#include <stdatomic.h>
#include "gpu/nvn_obj.h"
#define __ANDROID__ 1
static _Atomic int g_integer_clears;
static p_clear_color_exact cmd;
static size_t used;
static uint32_t recorded;
static void *rec(NVNcommandBuffer *c, uint32_t op, size_t size) {
    assert(size <= sizeof cmd);
    recorded = op;
    used = size + sizeof(op_hdr);
    memset(&cmd, 0xa5, sizeof cmd);
    return &cmd;
}
""" + record + r"""
static void check(int enabled, int sign, const void *values) {
    g_integer_clears = enabled;
    clear_integer(NULL, 3, values, 5, sign);
    assert(cmd.base.index == 3 && cmd.base.mask == 5 && used == 32);
    assert(recorded == (enabled ? (sign ? OP_CLEAR_COLOR_I : OP_CLEAR_COLOR_UI) : OP_CLEAR_COLOR));
    if (enabled) assert(!memcmp(cmd.base.rgba, values, 16));
    for (int i = 0; i < 4; i++) {
        float f = sign ? (float)((const int *)values)[i] : (float)((const uint32_t *)values)[i];
        if (!enabled) assert(cmd.base.rgba[i] == f);
        assert(cmd.words[i] == 0xa5a5a5a5);
    }
}
int main(void) {
    const uint32_t exact[] = {0, 16777215, 16777218, 0xff000000};
    const int negative[] = {INT32_MIN, -16777216, -1, 0};
    for (int on = 0; on <= 1; on++) {
        check(on, 0, exact);
        check(on, 1, negative);
        for (int i = 0; i < 4; i++) {
            uint32_t u[4] = {0};
            int s[4] = {0};
            u[i] = i % 2 ? UINT32_MAX : 16777217;
            s[i] = i % 2 ? INT32_MAX : -16777217;
            check(on, 0, u);
            check(on, 1, s);
        }
    }
    return 0;
}
""")

    def storage_pointer(self, main):
        code = r"""
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>
#include "vulkan/vka_bind.c"
#include "vulkan/vka_ub_defer.h"
typedef uint64_t VkBuffer, VkDeviceSize;
typedef struct { VkDeviceSize srcOffset, dstOffset, size; } VkBufferCopy;
typedef struct { VkBuffer buf; uint8_t *ptr; VkDeviceSize off; } vka_span;
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static struct { int ub_join, ub_shadows, sb_align; } V;
static ub_queue UB;
static ub_memo ub_shadows;
static struct { int valid; uint64_t seq; } ub_shadow;
static struct { int on; } R = {1};
static uint64_t completed, raw, physical, split;
static const uint64_t alias = 0x810ffc;
static int runs;
#define VKA_ENV(k,v) (v)
#define VRED_ONCE(...) assert(0)
#define vka_done() completed
#define vka_rp_prep_fence() 9
#define vka_tbuf_wrote(a,n) ((void)0)
#define vka_late_gpu(a,n) ((void)0)
#define grid_copy(...) assert(0)
#define vka_addr(a,n,...) ((a) != alias)
#define dm_guest_unmapped(...) 0
#define plat_mem_read(...) 1
#define vka_rw_pre(...) ((void)0)
#define vka_rw_point(...) ((void)0)
#define vka_barrier(...) ((void)0)
#define vka_update_inline(...) 0
void inst_reset_on_ub(void) {}
void prefix_update_drop(uint64_t a, uint64_t n, uint64_t off, const char *why) { assert(0); }
void prefix_transfer_note(VkBuffer b, VkDeviceSize o, VkDeviceSize n, const char *why) { assert(0); }
static int g_cb, copies;
#define g_draw_cb g_cb
static uint8_t scratch[8];
static int vka_scratch(uint64_t n, int align, vka_span *s) {
    assert(n <= sizeof scratch);
    *s = (vka_span){1, scratch, 0};
    return 1;
}
static void record(int cb, VkBuffer from, VkBuffer to, int count, const VkBufferCopy *c) {
    assert(from == 1 && to == 2 && count == 1 && c->dstOffset == physical);
    copies++;  // recorded, not executed
}
static struct { typeof(record) *vkCmdCopyBuffer; } vk = {record};
static uint64_t vka_addr_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) {
    *b = 2; *o = a; return n;
}
static uint64_t dm_guest_read_mapped(void *dst, uintptr_t a, size_t n) { memcpy(dst, (void *)a, n); return 0; }
static uint64_t vka_buffer_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, uint64_t *p) {
    runs++;
    *p = a == alias ? physical : a == alias + 4 ? split : a;
    return a == alias && split ? 4 : n;
}
static int gml_may_write(uint64_t a, uint64_t n, uint64_t done) { return a <= raw && raw < a + n; }
"""
        code += take('runtime/vulkan/vka_tex.c', 'GW_COPY gw_t g_gw g_ngw g_gwseq g_ub_write_epoch GWK_BITS gwk g_gwk gwk_note gwk_over vka_ub_write_epoch g_gw_due gw_add mip_moves vka_tex_gw_fill '
                    'vka_tex_gw_update vka_tex_gw_opaque')
        code += take('runtime/vulkan/vka_tex.c', 'gw_base')
        code += take('runtime/vulkan/vka_tex.c', 'gw_source gw_uniform_value vka_tex_storage_pointer vka_tex_compute_handle')
        code += take('runtime/vulkan/vka_draw.c', 'ub_apply ub_flush vka_rp_ub_defer')
        code += take('runtime/vulkan/vka_draw.c', 'cpu_read rd_cb rd_compute')
        code += r"""
typedef struct { vka_bstate b; uint64_t s_tex[VKA_NSTAGE]; } vka_dstate;
typedef struct { int ssbo_align; } header;
typedef struct { header *h; } library;
typedef struct { dmsh_vk_entry *e; dmsh_vk_bind *b; library *lib; } vka_shader;
static struct { int n[VKA_NSTAGE], pool[VKA_NSTAGE]; vka_res r[VKA_NSTAGE][512]; char why[VKA_NSTAGE][64]; } g_wk;
#define RECORDED_HANDLES (1ull << 63)
#define stage_bindings(d, st) (d)
#define cntvct() 0
static int g_prof, g_prof_s[1];
"""
        code += take('runtime/vulkan/vka_draw.c', 'draw_walk walk_bindings walk_all walk_compute')
        code += r"""
static uint64_t resolve(int stage, uint64_t addr) {
    vka_bstate s = {0};
    s.ubo[stage][0] = (vka_range){addr - 8, 16};
    dmsh_vk_entry e = {.bind_count = 1};
    dmsh_vk_bind b = {.kind = DMSH_VK_KIND_SBUF_UBO, .off = 8, .desc = 7, .flags = DMSH_VK_BF_RW};
    vka_res r;
    assert(vka_walk(&s, stage, &e, &b, 0, 1, rd_cb, NULL, &r, 1, NULL, NULL, 0) == 1);
    assert(r.what == VKA_R_BUF);
    return r.addr;
}
int main(void) {
""" + main + r"""
    free(UB.e[0].data);
    for (int i = 0; i < g_ngw; i++) free(g_gw[i].data);
    free(g_gw);
}
"""
        run_fixture(code)

    def test_compute_image_handle_after_inline_update(self):
        self.storage_pointer(r"""
    uint32_t row[16] = {[8] = 300}, next = 301, dst = 0;
    physical = (uintptr_t)&row[8];
    vka_dstate state = {0};
    state.b.ubo[5][13] = (vka_range){(uintptr_t)row, sizeof row};
    dmsh_vk_entry entry = {.stage = DMSH_VK_STAGE_CS, .bind_count = 1};
    dmsh_vk_bind image = {.kind = DMSH_VK_KIND_IMG_UBO, .desc = 5, .reg = 13, .off = 32, .flags = DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC};
    library lib = {&(header){0}};
    vka_shader *sh[VKA_NSTAGE] = {[5] = &(vka_shader){&entry, &image, &lib}};
    walk_compute(&state, sh);
    assert(!runs && g_wk.n[5] == 1 && g_wk.r[5][0].tid == row[8]);
    assert(vka_rp_ub_defer(physical, 4, &next));
    ub_flush();   // the update is recorded and the host still sees 300
    assert(copies == 1 && !UB.n && !memcmp(scratch, &next, 4));
    vka_tex_gw_opaque(physical + 4, 4);   // the neighbouring word is unknown
    walk_compute(&state, sh);
    int tid = g_wk.r[5][0].tid;
    if (tid != next) fprintf(stderr, "dispatch binds image %d instead of %u\n", tid, next);
    assert(tid == next && row[8] == 300);
    gw_add(GW_COPY, (uintptr_t)&dst, 4, physical, 0, NULL);
    vka_tex_gw_fill(physical, 4, 302);
    walk_compute(&state, sh);
    assert(g_wk.r[5][0].tid == 302);
    state.b.ubo[5][13].addr = alias - 32;
    walk_compute(&state, sh);
    assert(g_wk.r[5][0].tid == 302);
    state.b.ubo[5][13].addr = (uintptr_t)&dst - 32;
    walk_compute(&state, sh);
    assert(g_wk.r[5][0].tid == next);
    state.b.ubo[5][13].addr = (uintptr_t)row;
    raw = physical + 2;    // unknown byte, fall back to the entire CPU word
    walk_compute(&state, sh);
    assert(g_wk.r[5][0].tid == row[8]);
    raw = 0;
    int before = runs;
    sh[0] = sh[5]; sh[5] = NULL; entry.stage = DMSH_VK_STAGE_VS;
    state.b.ubo[0][13] = state.b.ubo[5][13];
    walk_all(&state, sh);
    assert(g_wk.r[0][0].tid == row[8] && runs == before);
""")

    def test_storage_pointer_after_inline_update(self):
        self.storage_pointer(r"""
    unsigned old = 0, target = 0, word;
    uint64_t row = (uintptr_t)&old, next = (uintptr_t)&target, copy = 0;
    physical = (uintptr_t)&row;
    assert(resolve(5, physical) == row);
    assert(vka_rp_ub_defer(physical, 8, &next));
    assert(resolve(0, physical) == next);
    ub_flush();
    assert(copies == 1 && !UB.n && !memcmp(scratch, &next, 8));
    uint64_t addr = resolve(5, physical);
    assert(addr == row || addr == next);
    *(unsigned *)(uintptr_t)addr = 42;
    assert(!old && target == 42 && row == (uintptr_t)&old);
    assert(resolve(0, physical) == next && resolve(5, alias) == next);
    int before = runs;
    assert(rd_cb(NULL, physical, &word, 4) && word == (uint32_t)row && runs == before);

    gw_add(GW_COPY, (uintptr_t)&copy, 8, physical, 0, NULL);
    vka_tex_gw_fill(physical, 4, 123);
    assert(resolve(5, (uintptr_t)&copy) == next);
    assert(resolve(5, physical) == ((next & ~UINT64_C(0xffffffff)) | 123));
    uint32_t hi = 0xabcd;
    split = (uintptr_t)&hi;
    assert(resolve(0, alias) == ((uint64_t)hi << 32 | 123));
    for (int i = 0; i < g_ngw; i++) g_gw[i].fence = 4;
    completed = 4;
    assert(resolve(5, physical) == row);
""")

    def test_storage_pointer_skips_the_log_when_nothing_known_is_pending(self):
        # The early answer may only be wrong towards looking: every address under a known write must look, whatever its size, place and age.
        self.storage_pointer(r"""
    static uint8_t mem[2 << 20];
    uint64_t base = (uintptr_t)mem, seed = 1;
    physical = base;
    for (int round = 0; round < 400; round++) {
        uint64_t lo[24], hi[24];
        g_gwk = (struct gwk){0};
        int n = round % 24 + 1;
        for (int i = 0; i < n; i++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            uint64_t size = 1 + (seed >> 40) % (round % 3 ? 700 : 600 << 10);
            lo[i] = base + (seed >> 20) % (sizeof mem - size); hi[i] = lo[i] + size;
            gwk_note(lo[i], hi[i]);
        }
        for (int i = 0; i < n; i++) assert(gwk_over(lo[i] - 7, 8) && gwk_over(hi[i] - 1, 8) && gwk_over((lo[i] + hi[i]) / 2, 8));
    }
    g_gwk = (struct gwk){0};
    gwk_note(base, base + 8); gwk_note(base + 4096, base + (1 << 20));
    assert(gwk_over(base, 8) && !gwk_over(base + 256, 8) && !gwk_over(base + 4088, 8) && gwk_over(base + (1 << 20) - 8, 8) && !gwk_over(base + (1 << 20), 8));
""")

    def test_storage_pointer_in_writable_arena(self):
        self.storage_pointer(r"""
    uint64_t table[] = {0, 0x1111222233334444, 0}, next = 0x5555666677778888;
    physical = (uintptr_t)&table[1];
    vka_tex_gw_opaque((uintptr_t)table, sizeof table);
    assert(resolve(5, physical) == table[1]);
    assert(vka_rp_ub_defer(physical, 4, &next));
    assert(resolve(0, physical) == 0x1111222277778888);  // preserve the open pass's CPU overlay
    ub_flush();
    assert(copies == 1 && resolve(0, physical) == table[1]);  // never mix one known word with an unknown one
    vka_tex_gw_update(physical, 8, &next);
    raw = physical + 7;
    assert(resolve(5, physical) == table[1]);  // pending raw shader store
    raw = 0;
    assert(resolve(5, physical) == next);  // a complete update supersedes the earlier opaque range
""")

    def test_compute_handle_table_follows_gpu_writes(self):
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static struct { int ub_join, ub_shadows; } V;
static uint64_t recording = 1, completed, finish_on_read;
static int placed;
static int gml_may_write(uint64_t a, uint64_t n, uint64_t done) { return 0; }
#define vka_done() completed
#define vka_rp_prep_fence() recording
#define vka_addr_run(a,n,b,o) (placed ? (n) : 0)
#define vka_buffer_run(a,n,b,o,p) (*(p) = (a), vka_addr_run(a,n,b,o))
#define vka_rp_fence() recording
#define vka_tbuf_wrote(a,n) ((void)0)
#define vka_late_gpu(a,n) ((void)0)
#define grid_copy(src,dst,n,backed) assert(0)  // Diagnostics are off in this fixture.
#define vka_addr(...) 0
#define dm_guest_unmapped(...) 0
static uint64_t dm_guest_read_mapped(void *dst, uintptr_t addr, size_t n) {
    if (placed) { memset(dst, 0, n); return 1; }  // kernel rejects the placed page
    memcpy(dst, (void *)addr, n);
    if (finish_on_read) { completed = finish_on_read; finish_on_read = 0; }
    return 0;
}
"""
        code += take('runtime/vulkan/vka_tex.c', 'GW_COPY gw_t g_gw g_ngw g_gwseq g_ub_write_epoch GWK_BITS gwk g_gwk gwk_note gwk_over vka_ub_write_epoch g_gw_due gw_add')
        code += take('runtime/vulkan/vka_tex.c', 'gw_base')
        code += take('runtime/vulkan/vka_tex.c', 'gw_source g_gwo_calls vka_tex_overlay_counts gw_overlay vka_tex_gw_read vka_tex_handle_words')
        code += r"""
int main(void) {
    uint32_t cpu[] = {11, 12, 13, 14}, words[4], src = 51, id = 21;
    uintptr_t a = (uintptr_t)cpu;
    placed = 1;
    gw_add(GW_UPDATE, a, 4, 0, 0, &id);
    assert(vka_tex_handle_words(a, words, 4));
    assert(words[0] == 21 && words[1] == 12 && cpu[0] == 11);
    gw_add(GW_FILL, a + 16, 4, 0, 99, NULL);
    assert(!vka_tex_handle_words(a, words, 4));  // unrelated write
    id = 31;
    gw_add(GW_UPDATE, a, 4, 0, 0, &id);  // coalesced update in the same submission
    assert(vka_tex_handle_words(a, words, 4) && words[0] == 31);
    assert(!vka_tex_handle_words(a, words, 4));
    gw_add(GW_FILL, a + 4, 4, 0, 41, NULL);
    gw_add(GW_COPY, a + 8, 4, (uintptr_t)&src, 0, NULL);
    assert(vka_tex_handle_words(a, words, 4) && words[1] == 41 && words[2] == 51);
    placed = 0;
    assert(vka_tex_gw_read(a, sizeof cpu, words) && words[0] == 31);
    gw_add(GW_OPAQUE, a + 8, 4, 0, 0, NULL);
    assert(!vka_tex_gw_read(a, sizeof cpu, NULL));  // a full UBO shadow must still reject it
    assert(vka_tex_handle_words(a, words, 4) && words[2] == 0 && words[3] == 14);
    cpu[3] = 61;
    recording++;
    assert(vka_tex_handle_words(a, words, 4) && words[3] == 61);
    // A previous submission lands during the first read. The scan uses one
    // fence cutoff, then retries the opaque word once without a new write.
    for (int i = 0; i < g_ngw; i++) g_gw[i].fence = recording;
    finish_on_read = recording++;
    assert(vka_tex_handle_words(a, words, 4) && words[0] == 31 && !words[2]);
    cpu[2] = 71;
    assert(vka_tex_handle_words(a, words, 4) && words[2] == 71);
    assert(!vka_tex_handle_words(a, words, 4));

    // A copy reads its source at the copy's position in command order.
    uint32_t table[] = {80, 81, 82, 83}, intermediate[4] = {0};
    uintptr_t t = (uintptr_t)table, mid = (uintptr_t)intermediate;
    gw_add(GW_UPDATE, t, 4, 0, 0, &id);
    gw_add(GW_OPAQUE, t + 4, 4, 0, 0, NULL);
    gw_add(GW_FILL, t + 8, 4, 0, 88, NULL);
    gw_add(GW_COPY, mid, 16, t, 0, NULL);
    gw_add(GW_COPY, a, 16, mid, 0, NULL);
    gw_add(GW_OPAQUE, t + 4, 4, 0, 0, NULL);
    gw_add(GW_FILL, t, 16, 0, 99, NULL);
    assert(!vka_tex_gw_read(a, sizeof cpu, NULL));
    assert(vka_tex_handle_words(a, words, 4));
    assert(words[0] == id && !words[1] && words[2] == 88 && words[3] == 83);
    // A partly overwritten unknown word stays unknown until all bytes are known.
    gw_add(GW_UPDATE, a + 4, 2, 0, 0, &id);
    assert(vka_tex_handle_words(a, words, 4) && !words[1]);
    gw_add(GW_UPDATE, a + 6, 2, 0, 0, (uint8_t *)&id + 2);
    assert(vka_tex_handle_words(a, words, 4) && words[1] == id);
    for (int i = 0; i < g_ngw; i++) free(g_gw[i].data);
    free(g_gw);
}
"""
        run_fixture(code)

    def test_compute_handles_precede_aliased_output_writes(self):
        bind = take('runtime/vulkan/vka_draw.c', 'bind_sets')
        # Writable storage can alias the dispatch's input table. Binding that
        # output records an opaque write which would mask the initial handles.
        self.assertLess(bind.index("vka_tex_handle_words("), bind.index("stage_writes("))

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

    @staticmethod
    def static_source():
        shader = (DM / "runtime/vulkan/vka_shader.c").read_text()
        block = shader[shader.index("// ---------- Static memory:"):
                       shader.index("// ---------- Physical pointers")]
        return r"""
#include <assert.h>
#include <pthread.h>
#include <vulkan/vulkan_core.h>
typedef struct { VkBuffer buf; uint8_t *ptr; VkDeviceSize off; } vka_span;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int fail, errors, buffers, allocations;
static uint8_t data[128];
#define VRED(...) (++errors)
#define vka_mem_type(...) (fail == 2 ? UINT32_MAX : 0u)
// Failed calls may overwrite output handles. A handle is owned only on success.
static VkResult create(VkDevice d, const VkBufferCreateInfo *b, const VkAllocationCallbacks *a, VkBuffer *out) {
    *out = (VkBuffer)(uintptr_t)(9 + buffers);
    if (fail == 1) return VK_ERROR_OUT_OF_HOST_MEMORY;
    ++buffers; return VK_SUCCESS;
}
static void req(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { *r = (VkMemoryRequirements){.size = 4u<<20}; }
static VkResult alloc(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *out) {
    *out = (VkDeviceMemory)(uintptr_t)10;
    if (fail == 3) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    ++allocations; return VK_SUCCESS;
}
static VkResult attach(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) {
    return fail == 4 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
static VkResult map(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize n, VkMemoryMapFlags f, void **p) {
    *p = data; return fail == 5 ? VK_ERROR_MEMORY_MAP_FAILED : VK_SUCCESS;
}
static void destroy(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { assert(buffers == 2); --buffers; }
static void release(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { assert(allocations == 2); --allocations; }
static struct { VkDevice dev; int memu, ub_align; } V;
static struct {
    PFN_vkCreateBuffer vkCreateBuffer;
    PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements;
    PFN_vkAllocateMemory vkAllocateMemory;
    PFN_vkBindBufferMemory vkBindBufferMemory;
    PFN_vkMapMemory vkMapMemory;
    PFN_vkDestroyBuffer vkDestroyBuffer;
    PFN_vkFreeMemory vkFreeMemory;
    PFN_vkDestroyShaderModule vkDestroyShaderModule;
} vk = {create, req, alloc, attach, map, destroy, release};
""" + block

    def test_failed_static_block_releases_only_acquired_resources(self):
        # The write bitmap shares static blocks with shader constants. A failed
        # growth must leave the old block usable and release the partial one.
        run_fixture(self.static_source() + r"""
int main(void) {
    vka_span span;
    assert(vka_static(16, 16, &span) && span.ptr == data);
    for (fail = 1; fail <= 5; ++fail) {
        assert(!vka_static(4u<<20, 16, &span));
        assert(buffers == 1 && allocations == 1 && errors == fail);
        assert(vka_static(16, 16, &span) && span.ptr == data + fail * 16);
    }
    fail = 0;
    VkBuffer first = span.buf;
    assert(vka_static(4u<<20, 16, &span) && buffers == 2 && allocations == 2);
    assert(!span.off && span.buf != first);
    // A buffer used in full has no room for the next shader constant.
    assert(vka_static(16, 32, &span) && span.buf == first && span.off == 96);
    assert(buffers == 2 && allocations == 2);
}
""")

    def test_shader_constant_storage_has_a_single_owner(self):
        shader = (DM / "runtime/vulkan/vka_shader.c").read_text()
        table = shader[shader.index("typedef struct { uint64_t key; vka_shader *sh;"):
                       shader.index("static const char *stage_name(")]
        build = shader[shader.index("// A new shader of key"):shader.index("vka_shader *vka_shader_loaded(")]
        settle = shader[shader.index("static vka_shader *sh_settle("):shader.index("// A shader of the run-time layer LY")]
        run_fixture(self.static_source() + r"""
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "vka_shlib.h"
typedef struct {
    const dmsh_vk_entry *e; const dmsh_vk_bind *b; const vka_shlib *lib;
    uint64_t key, chash; VkShaderModule mods[1]; int bad, gs_fx; uint8_t fcomp[8];
    vka_span c1; uint32_t c1_len;
} vka_shader;
uint32_t vka_vs_base, vka_importing;
#define vka_needs_names(...) 0
#define vka_texel_bindings(...) 0
#define vka_shlib_entry_hash(...) 1
#define vka_shlib_find(L,k) ((L)->ent)
#define vka_shlib_module(L,...) ((L)->mod)
#define vka_shlib_close(...) abort()
#define refusal(e) NULL
#define rel_on() 1
#define spv_module_(...) VK_NULL_HANDLE
#define VKA_ENV(k,d) (d)
#define gs_words(...) 0
#define VLOGQ(...) ((void)0)
""" + table + build + settle + r"""
int main(void) {
    dmsh_vk_entry e = {.key = 7, .stage = DMSH_VK_STAGE_VS, .c1_len = 16};
    dmsh_vk_module module = {0}; dmsh_vk_bind bind = {0};
    uint8_t constants[16] = {8, 6, 7, 5}, tail[16] = {0};
    vka_shlib lib = {.ent = &e, .bind = &bind, .mod = &module, .blob = constants};
    g_st = (stblk){.buf = (VkBuffer)(uintptr_t)1, .ptr = tail, .size = sizeof tail};
    // Two misses before publication. Only the second compiler wins the key.
    vka_shader *a = make_new(&lib, 7, 0), *b = make_new(&lib, 7, 0);
    assert(sh_settle(7, &lib, 0, b, NULL) == b);
    assert(sh_settle(7, &lib, 0, a, NULL) == b);
    assert(vka_shader_make(&lib, 7) == b && g_shn == 1);
    assert(b->c1_len == sizeof constants && !memcmp(b->c1.ptr, constants, sizeof constants));
    assert(!allocations && !buffers && b->c1.ptr == tail);
    // A private parent never publishes a game uniform buffer. A failed growth
    // still caches the failure and cannot overwrite the published constants.
    vka_shader *private = make_new(&lib, 7, 1);
    assert(private && !private->c1_len && !allocations);
    free(private);
    dmsh_vk_entry e2 = e; e2.key = 8; lib.ent = &e2; fail = 1;
    assert(!vka_shader_make(&lib, 8) && g_shn == 2);
    assert(!vka_shader_make(&lib, 8) && g_shn == 2 && !memcmp(tail, constants, sizeof tail));
    free(sh_find(8, &lib, 0)->sh); free(b); free(g_sh);
}
""")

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

    def staging_fixture(self):
        worker = (DM / "runtime/vulkan/vka_worker.c").read_text()
        replay = whole(DM / "runtime/vulkan/vka_exec.c")
        code = r"""
#include <assert.h>
#include <stdio.h>
#include "gpu/nvn_obj.h"
#include "vulkan/vka_qsched.h"
#include "vulkan/vka_staging.h"
#define mtl_addr(...) 1
#define vka_tex_raw_pending(...) raw
#define vka_as_note(...) ((void)0)
#define VKA_ENV(k,d) (d)
#define VLOG(...) ((void)0)
#define VRED_ONCE(...) assert(0)
static int raw;
static size_t dm_copy_span(const tex_t *t, const NVNcopyRegion *r, int64_t row, int64_t img, int64_t *a, int64_t *b) { return 1; }
"""
        code += worker[worker.index("enum { J_SUB"):worker.index("enum { NJOB")]
        code += worker[worker.index("typedef struct stgs {"):worker.index("void vka_staging_gpu(")]
        code += worker[worker.index("static int stg_mode("):worker.index("int vka_worker_on(void) {")]
        code += worker[worker.index("static void fence_syncs("):worker.index("// ---------- The mtl_* calls")]
        code += r"""
typedef struct { op_hdr h; union { p_copy_b2t copy; p_wait_event event; const void *call; }; } cmd;
static uint8_t src;
static tex_t texture;
static uint32_t signal_word;
#define COPY {{OP_COPY_B2T, .size = sizeof(cmd)}, .copy = {.tex = &texture, .src = (uintptr_t)&src}}
#define WAIT {{OP_WAIT_EVENT, .size = sizeof(cmd)}, .event = {&signal_word, 0, 1}}
#define END {{OP_END, .size = 8}}
static void submit(const cmd *list) {
    job_t j = {J_SUB};
    int cap = 0, sq = stg_queue(1);
    fence_syncs((const uint8_t *)list, 1, 0, &j, &cap, &sq);
    free(j.ws);
    g_stg_cur = j.stg; g_stg_at = 0;
}
static int replay_wait(const cmd *w, int park) {
    op_hdr h = w->h;
    const uint8_t *p = (const uint8_t *)w, *g_xret[QS_NRET];
    const void *a = p + 8;
    qs_cont cont, *g_pk = &cont;
    int g_nxret = 0;
#define vka_hung() 0
#define vka_wait_pass(...) (!park)
    switch (h.op) {
"""
        start = replay.index("        case OP_WAIT_EVENT: case OP_WAIT_SYNC:\n")
        return code + replay[start:replay.index("        case OP_REPORT_COUNTER:", start)] + r"""
    }
    return 0;
}
static int upload(const cmd *c) {
    uint64_t n;
    const uint8_t *p = vka_staging_kept(&c->copy, 0, 0, &n);
    if (p) assert(n == 1);
    return p ? *p : src;
}
static void finish(void) {
    stg_free(g_stg_cur); g_stg_cur = NULL;
    assert(!g_stg_bytes);
}
"""

    def test_upload_after_event_does_not_teach_reuse(self):
        run_fixture(self.staging_fixture() + r"""
int main(int argc, char **argv) {
    setenv("DM_VK_STAGING_KEEP", argv[1], 1);
    cmd list[] = {WAIT, COPY, END};
    int stale = 0;
    for (int i = 1; i <= VKS_LEARN + 1; i++) {
        submit(list);
        src = i;  // the producer finishes between submission and its signal
        assert(!replay_wait(list, 0));
        if (upload(list + 1) != i) stale++;
        finish();
    }
    fprintf(stderr, "changes counted after an event: %d, stale uploads: %d\n", (int)g_stg_seen, stale);
    assert(!g_stg_seen && !stale);
    cmd normal[] = {COPY, END};  // the next submission has no wait
    src = 7; submit(normal); src = 9;
    if (argv[1][0] == '2') assert(upload(normal) == 7 && !g_stg_seen);
    else assert(upload(normal) == 9 && g_stg_seen == 1);
    finish();
}
""", args=(("1",), ("2",)))

    def test_upload_repeated_across_parked_event(self):
        run_fixture(self.staging_fixture() + r"""
int main(void) {
    setenv("DM_VK_STAGING_KEEP", "1", 1);
    cmd sub[] = {COPY, END};
    cmd call = {{OP_CALL, .size = sizeof(cmd)}, .call = sub};
    cmd list[] = {call, WAIT, call, END};
    submit(list);
    src = 1;
    assert(upload(sub) == 1 && g_stg_seen == 1);
    assert(replay_wait(list + 1, 1));
    g_stg_at = 0;  // qs_run_cb restarts the lookup when the submission resumes
    src = 2;
    assert(upload(sub) == 2 && g_stg_seen == 1);
    finish();
}
""")

    def test_learned_reuse_still_keeps_uploads_after_event(self):
        run_fixture(self.staging_fixture() + r"""
int main(int argc, char **argv) {
    setenv("DM_VK_STAGING_KEEP", argv[1], 1);
    cmd plain[] = {{{OP_WAIT_SYNC, .size = sizeof(cmd)}}, COPY, END};
    cmd waited[] = {WAIT, COPY, END};
    for (int i = 0; i < VKS_LEARN; i++) {
        g_stg_bytes = VKS_CAP;  // no room for the automatic copy in mode 2
        submit(plain);
        g_stg_bytes = 0;
        src++;
        assert(!replay_wait(plain, 0));
        assert(upload(plain + 1) == src && g_stg_seen == i + 1);
        finish();
    }
    assert(vka_stg_keeping());
    for (int park = 0; park <= 1; park++) {
        src = 7; submit(waited); src = 9;
        assert(replay_wait(waited, park) == park);
        uint64_t n;
        assert(!vka_staging_kept(&waited[1].copy, 1, 0, &n));
        assert(!vka_staging_kept(&waited[1].copy, 0, 1, &n));
        assert(upload(waited + 1) == 7);
        raw = 1;
        assert(upload(waited + 1) == 9);  // pending raw store
        raw = 0;
        if (park) {
            vka_stg_gpu((uintptr_t)&src, 1);
            assert(upload(waited + 1) == 9);  // the GPU was given the block after submission
        }
        finish();
    }
}
""", args=(("1",), ("2",)))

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

    def test_texture_copy_staging_allocation(self):
        code = r"""
#include <assert.h>
#include <stdlib.h>
#include "gpu/nvn_obj.h"
#define malloc(n) NULL
#define nvn_deswizzle(...) (abort(), -1)
#define mirror_prepare(...) 0
#define write_region_bl(...) 0
"""
        code += take('runtime/nvn/hle_nvn.c', 'nvn_tex_mirror_t2t')
        code += r"""
int main(void) {
    uint8_t src[64], dst[64];
    tex_t t = {.mem=src, .d={.target=NVN_TEXTURE_TARGET_2D, .format=NVN_FORMAT_RGBA8, .width=4, .height=4, .levels=1}};
    tex_t d = t; d.mem = dst;
    NVNcopyRegion r = {.width=4, .height=4, .depth=1};
    assert(nvn_tex_mirror_t2t(&t, 0, 0, &r, &d, 0, 0, &r) == -1);
}
"""
        run_fixture(code, DM / "runtime/gpu/nvn_tex.c")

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

    def test_buffer_texture_reads_zero_past_its_last_row(self):
        run_replay("tbuf", "last_row")

    def test_rotating_direct_pools(self):
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vulkan/vulkan_core.h>
#include "gpu/nvn_obj.h"
#include "vulkan/vka_bind.h"
static int no_reservation;
#define mmap(...) (no_reservation ? MAP_FAILED : mmap(__VA_ARGS__))
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static int *g_tdirty, g_ntd, g_tdcap, *g_sdirty, g_nsd, g_sdcap;
static uint8_t *g_tdflag, *g_sdflag, *g_pfb_st;
enum { PFB_NEW = 16 };
static _Atomic uint32_t *g_tver, *g_sver;
static _Atomic uint8_t *g_tisbuf;
static samp_par *g_sreg;
static VkSampler *g_sres;
static int g_nsreg, g_nsres;
#define nvn_pool_live(...) 1
#define VKA_ENV(k,d) vka_direct_pools
#define idlog_id(id) 0
#define idlog_watch(s) ((void)0)
#define vka_atlas_on() 0
#define atlas_event(...) ((void)0)
#define VLOG(...) ((void)0)
#define VRED_ONCE(...) ((void)0)
"""
        code += take('runtime/vulkan/vka_tex.c', 'treg_ent g_treg g_ntreg REG_PAGE reg_page reg_pages g_high_tex page_entry')
        code += take('runtime/vulkan/vka_tex.c', 'g_treg_gap treg_range TREG_EACH grow_texture_registry direct_texture mark_video_entries video_registrations')
        code += take('runtime/vulkan/vka_tex.c', 'dirty treg vka_tex_id_is_buffer mtl_reg_tex mtl_reg_image high_sampler registered_sampler direct_sampler mtl_registered_samp mtl_reg_samp')
        code += take('runtime/vulkan/vka_tex.c', 'capture_id vka_cap_treg vka_cap_sreg')
        hle = whole(DM / "runtime/nvn/hle_nvn.c")
        start = hle.index("static p_bind_handles *bind_handles(")
        code += r"""
#define __ANDROID__ 1
static p_bind_handles recorded;
static struct { int tex_base, samp_base; } pools = {TEX_IDS, SAMP_IDS};
#define CB(c) (&pools)
#define RECN(...) (&recorded)
#define LOG(...) ((void)0)
"""
        code += hle[start:hle.index("\n}", start) + 2]
        code += r"""
int main(int argc, char **argv) {
    no_reservation = argc > 1;
    vka_bstate state = {0};
    dmsh_vk_entry shader = {.bind_count = 3};
    dmsh_vk_bind binds[] = {{.kind=DMSH_VK_KIND_TEX_C2A, .off=DMSH_C2_TEX, .skind=DMSH_VK_KIND_SAMP_C2A, .soff=DMSH_C2_SAMP},
                           {.kind=DMSH_VK_KIND_IMG}, {.kind=DMSH_VK_KIND_TEX, .skind=DMSH_VK_KIND_SAMP_TEX}};
    vka_res out[3];
    const uint32_t local = 7 | (2u << 20);
    uint64_t handle = (1ull << 32) | local;
    state.tex[1][0] = bind_handles(NULL, OP_BIND_TEX, 1, 0, 1, &handle)->h[0];
    assert(recorded.stage == (1 | VKA_LOCAL_STAGE) && state.tex[1][0] >> 32 == local);
    handle = 4u << 20; state.samp[1][0] = bind_handles(NULL, OP_BIND_SAMP, 1, 0, 1, &handle)->h[0];
    handle = 8; state.img[1][0] = bind_handles(NULL, OP_BIND_IMG, 1, 0, 1, &handle)->h[0];
    for (int pool = 0; pool < 3; pool++) {
        state.tex_base = pool * TEX_IDS;
        state.samp_base = pool * SAMP_IDS;
        tex_t texture = {.serial = 1u + pool}; texture.d.target = NVN_TEXTURE_TARGET_BUFFER;
        samp_par sampler = {.lod_bias = 1 + pool};
        mtl_reg_tex(state.tex_base + 7, &texture, NULL);
        mtl_reg_samp(state.samp_base + 6, &sampler);
        assert(vka_walk(&state, 1, &shader, binds, 0, 0, NULL, NULL, out, 3, NULL, NULL, 0) == 3);
        assert(out[0].tid == state.tex_base + 7 && out[0].sid == state.samp_base + 6);
        assert(out[1].tid == state.tex_base + 8 && out[2].tid == out[0].tid && out[2].sid == state.samp_base + 2);
        assert(vka_tex_id_is_buffer(out[0].tid) && direct_texture(out[0].tid)->t.serial == texture.serial);
        assert(direct_sampler(out[0].sid)->lod_bias == sampler.lod_bias);
        assert(g_high_tex.count == pool && g_high_samp.count == pool && g_ntreg == 1024 && g_nsreg == 256);
    }
    uint8_t driver[DMSH_DRV_SIZE]; uint32_t word;
    vka_drv_fill(&state, 1, 2, 1, driver); memcpy(&word, driver + DMSH_C2_TEX, sizeof word); assert(word == local);
    assert(!direct_texture(3 * TEX_IDS + 7) && !direct_sampler(3 * SAMP_IDS + 6));
    assert(g_high_tex.count == 2 && g_high_samp.count == 2);
    int actual, n; uint8_t hv, img; tex_t t; view_t v; samp_par sp;
    assert(vka_cap_treg(1, REG_PAGE + 7, &actual, &t, &v, &hv, &img, &n) && actual == 2 * TEX_IDS + 7 && n == 2 * REG_PAGE && t.serial == 3);
    assert(vka_cap_sreg(1, REG_PAGE + 6, &actual, &sp, &n) && actual == 2 * SAMP_IDS + 6 && n == 2 * REG_PAGE && sp.lod_bias == 3);
    actual = 2 * TEX_IDS + 7; t.serial = 4; mtl_reg_tex(actual, &t, NULL);
    assert(direct_texture(actual)->t.serial == 4 && g_high_tex.count == 2);
    vka_direct_pools = 0;
    assert(vka_walk(&state, 1, &shader, binds, 0, 0, NULL, NULL, out, 3, NULL, NULL, 0) == 3);
    assert(out[0].tid == 7 && out[0].sid == 7 && out[1].tid == 8);
    assert(!direct_texture(actual) && !direct_sampler(2 * SAMP_IDS + 6));
    vka_direct_pools = 1; assert(direct_texture(actual)->t.serial == 4);
    state.tex[1][0] = local; state.samp[1][0] = 4u << 20;
    assert(vka_walk(&state, 1, &shader, binds, 0, 0, NULL, NULL, out, 3, NULL, NULL, 0) == 3);
    assert(out[0].tid == 7 && out[0].sid == 6);
    // A second pool may start well above the first pool's last written slot.
    const int id = (1 << 17) - 1;
    v = (view_t){.set_levels = 1, .base_level = 2};
    t.serial = 5; mtl_reg_image(id, &t, &v);
    assert(g_ntreg == id + 1 && direct_texture(7)->t.serial == 1);
    video_registrations(5, 640);
    assert(direct_texture(id)->t.d.stride == 640);
    if (!no_reservation) {
        size_t pg = (size_t)sysconf(_SC_PAGESIZE);
        uintptr_t hole = (uintptr_t)&g_treg[id / 2] & ~(pg - 1);
        unsigned char resident;
        assert(!mincore((void *)hole, pg, (void *)&resident) && !(resident & 1));
    }
    assert(!vka_cap_treg(0, id / 2, &actual, &t, &v, &hv, &img, &n) && n == id + 1);
    assert(vka_cap_treg(0, id, &actual, &t, &v, &hv, &img, &n));
    assert(actual == id && t.serial == 5 && hv && img && v.base_level == 2);
    assert(direct_texture(2 * TEX_IDS + 7)->t.serial == 4);
    mtl_reg_tex(id, &t, NULL);
    assert(!direct_texture(id)->img && !direct_texture(id)->has_v && g_tver[id] == 2);
    // Fill a gap without growing the table. Walk in order and stop at the first match.
    mtl_reg_tex(REG_PAGE, &t, NULL);
    mtl_reg_tex(REG_PAGE - 1, &t, NULL);
    int expected[] = {7, REG_PAGE - 1, REG_PAGE, id}, seen = 0;
    TREG_EACH(i) if (g_treg[i].t.serial) assert(seen < 4 && i == expected[seen++]);
    assert(seen == 4);
    TREG_EACH(i) if (g_treg[i].t.serial) { seen--; break; }
    assert(seen == 3);
    if (!no_reservation) {
        mtl_reg_tex(TEX_IDS - 1, &t, NULL);
        assert(g_ntreg == TEX_IDS && direct_texture(TEX_IDS - 1)->t.serial == 5);
        assert(direct_texture(TEX_IDS + 7)->t.serial == 2);
    }
}
"""
        run_fixture(code, DM / "runtime/vulkan/vka_bind.c", args=((), ("fragmented",)))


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
