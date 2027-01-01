"""Exercise replay command selection without an Android device."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

DM = Path(__file__).resolve().parents[2]
VK = DM / 'runtime/vulkan'


def run_fixture(source):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "fixture.c"
        path.write_text(source)
        exe = path.with_suffix("")
        subprocess.run(["cc", "-std=gnu11", "-Werror", "-fsanitize=address,undefined",
                        *INCLUDES, "-I", VK, "-I", DM / "third_party/vulkan-headers/include",
                        "-I", DM / 'runtime/nvn', "-I", DM / 'runtime/gpu',
                        path, "-o", exe], check=True)
        subprocess.run([exe], check=True)


def slice_helpers():
    header = (VK / "vka.h").read_text()
    slices = next(line for line in header.splitlines() if line.startswith("static inline uint32_t vka_img_slices("))
    fit = take('runtime/vulkan/vka_exec.c', 'copy_slices_fit')
    return slices + "\n" + fit


class ReplaySwitches(unittest.TestCase):
    def indirect_fixture(self, types):
        mesh = take('runtime/vulkan/vka_exec.c', 'MDX_MAX g_mdx g_mdx_n g_mdx_ep g_xret g_nxret mdx_write mdx_sub mdx_find mdx_on QDX_MAX g_qdx g_qdx_n g_qdx_ep g_qdx_dsl g_qdx_pl g_qdx_pipe g_qdx_ib '
                   'g_qdx_ib_mem qdx_write qdx_sub qdx_find qdx_on g_mdx_writer vka_ind_writer ind_scan_collect ind_slot mdx_copy mdx_scan mdx_before_draw '
                   'vka_mdx_args')
        quad = take('runtime/vulkan/vka_exec.c', 'qdx_convert qdx_scan qdx_before_draw vka_qdx_args')
        return r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
""" + types + r"""
#include "gpu/nvn_obj.h"
#define VKA_ENV(k,v) (v)
#define VRED_ONCE(...) ((void)0)
#define VLOGQ(...) ((void)0)
typedef struct { uint8_t *ptr; VkBuffer buf; VkDeviceSize off; } vka_span;
static uint64_t g_n_sub;
static struct { int push_desc, sb_align, memu; } V = {1, 64};
static int g_cb, inside, fail;
static uint32_t argument, visited;
#define draw_rec(...) (visited++, draw_rec(__VA_ARGS__))
static uint32_t scratch[160000], next, writes;
static int vka_scratch(VkDeviceSize n, VkDeviceSize align, vka_span *s) {
    if (fail) return 0;
    next = (next + align - 1) / align * align;
    assert(next+n <= sizeof scratch);
    *s = (vka_span){(uint8_t *)scratch+next,(VkBuffer)2,next}; next += n; return 1;
}
static int vka_indirect_range(uint64_t ind, int n, VkBuffer *b, VkDeviceSize *o) {
    *b=(VkBuffer)1; *o=ind; return ind!=4;
}
static int vka_cpu_read(uint64_t a, void *p, size_t n) { return 0; }
static void copy(int cb, VkBuffer src, VkBuffer dst, int n, const VkBufferCopy *c) {
    assert(src==(VkBuffer)1 && dst==(VkBuffer)2 && n==1 && !inside);
    scratch[c->dstOffset/4]=argument ? argument : (uint32_t)c->srcOffset; writes++;
}
static void fill(int cb, VkBuffer b, VkDeviceSize off, VkDeviceSize n, uint32_t val) {
    assert(val==1 && n==8); scratch[off/4]=scratch[off/4+1]=val;
}
static void push(int cb, int bind, VkPipelineLayout pl, int set, int n, const VkWriteDescriptorSet *w) {
    // Mark where the conversion writes the index record. Its arithmetic is checked separately.
    int i=w->pBufferInfo->offset/4; scratch[i+8]=scratch[i];
}
static void unused(int cb, ...) {}
static struct { void (*vkCmdCopyBuffer)(int,VkBuffer,VkBuffer,int,const VkBufferCopy *);
    void (*vkCmdFillBuffer)(int,VkBuffer,VkDeviceSize,VkDeviceSize,uint32_t);
    void (*vkCmdPushDescriptorSetKHR)(int,int,VkPipelineLayout,int,int,const VkWriteDescriptorSet *);
    void (*vkCmdBindPipeline)(int,...), (*vkCmdPushConstants)(int,...), (*vkCmdDispatch)(int,...);
} vk = {copy,fill,push,unused,unused,unused};
static int vka_mesh_on(void) { return 1; }
static int vka_rp_on(void) { return inside; }
static void vka_rp_end(void) { inside=0; }
static void vka_barrier(int cb) {}
static int qdx_init_pipe(void) { return 1; }
static void qdx_phase_barrier(int cb, int phase) {}
static void vka_dyn_invalidate(void) {}
""" + mesh + quad

    def writer_fixture(self):
        replay = whole(VK / "vka_exec.c")
        draw = whole(VK / "vka_draw.c")
        memu = whole(VK / "vka_draw.c")
        start = replay.index("case OP_BARRIER:", replay.index("static int exec("))
        game_barrier = replay[start:replay.index("case OP_CLEAR_COLOR:", start)]
        barrier = take('runtime/vulkan/vka_draw.c', 'vka_rp_game_barrier')
        writes = take('runtime/vulkan/vka_draw.c', 'draw_writes')
        writer = draw[draw.index("    if (!R.swrite && draw_writes"):draw.index("    d->b.samples = R.samples;")]
        start = memu.index("    case MEMU_END:")
        end = memu[start:memu.index("\n    }", start)]
        return self.indirect_fixture(r"""
// Only the fields the mock copy and conversion commands exchange.
typedef uint64_t VkBuffer, VkDeviceSize, VkDescriptorSetLayout, VkPipelineLayout, VkPipeline, VkDeviceMemory;
typedef struct { VkDeviceSize srcOffset, dstOffset, size; } VkBufferCopy;
typedef struct { VkBuffer buffer; VkDeviceSize offset, range; } VkDescriptorBufferInfo;
typedef struct { int type, dstBinding, descriptorCount, descriptorType; const VkDescriptorBufferInfo *pBufferInfo; } VkWriteDescriptorSet;
enum { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
       VK_PIPELINE_BIND_POINT_COMPUTE, VK_SHADER_STAGE_COMPUTE_BIT };
""") + r"""
#include "vulkan/vka_bind.h"
static struct { int on, swrite, block_mask, bar_pending, df; } R;
static struct { int nbk; } g_zs;
static int g_bar_in, g_bar_kept;
#define g_zlog_pass 0
#define zlog_room() 0
#define VLOG(...) ((void)0)
#define memu_drop_after_barrier() ((void)0)
typedef struct { int gs_fx; } vka_shader;
typedef struct { int rast_discard; } vka_dstate;
static struct { int n[VKA_NSTAGE]; vka_res r[VKA_NSTAGE][1]; } g_wk;
""" + writes + barrier + r"""
static void draw(int writable) {
    vka_shader pixel = {0}, *sh[VKA_NSTAGE] = {[1] = &pixel};
    vka_dstate state = {0}, *d = &state;
    g_wk.n[1] = 1;
    g_wk.r[1][0].flags = writable ? DMSH_VK_BF_RW : 0;
""" + writer + r"""
}
static void compute_mesh(int writable) {
    enum { MEMU_END };
    struct { int writes; struct { int n; } o; } MB = {writable};
    int vka_memu_n_batches = 0, vka_memu_n_draws = 0;
#define memu_many(stage) ((void)0)
#define memu_bar(end) ((void)0)
    switch (MEMU_END) {
""" + end + r"""
    }
}
static void barrier(void) {
    int bits_in = 0, bar_open = 0, bar_kept = 0, g_memu_cover = 0;
    const void *a = &bits_in;
#define vka_memu_on() V.memu
#define vka_memu_bar_met(...) 1
    switch (OP_BARRIER) {
""" + game_barrier + r"""
    }
}
typedef struct cmd { op_hdr h; p_draw d; } cmd;
static uint32_t value(int quad, uint64_t addr) {
    VkBuffer b; VkDeviceSize o;
    if (!(quad ? vka_qdx_args(addr, &b, &o) : vka_mdx_args(addr, &b, &o))) return 0;
    return scratch[o / 4];
}
static void before(int quad, const cmd *p) {
    if (quad) qdx_before_draw((const uint8_t *)p, &p->d);
    else mdx_before_draw((const uint8_t *)p, &p->d);
}
"""

    def test_indirect_cache_after_writer_barrier(self):
        run_fixture(self.writer_fixture() + r"""
int main(void) {
    int stale = 0, late = 0;
    for (int q = 0; q <= 1; q++) for (int emu = 0; emu <= q; emu++)
    for (int split = 0; split <= 1; split++) for (int same = 0; same <= 1; same++) {
        int prim = q ? NVN_DRAW_PRIMITIVE_QUADS : NVN_PRIM_MESH;
        cmd cmds[] = {
            {{OP_DRAW, .size = sizeof(cmd)}, {.prim=prim, .ind=16}},
            {{OP_BARRIER, .size = sizeof(cmd)}},
            {{OP_DRAW, .size = sizeof(cmd)}, {.prim=prim, .ind=same ? 16 : 32}},
            {{OP_END, .size = 8}}
        };
        g_n_sub++; g_cb = 1; inside = next = writes = 0; V.memu = emu;
        argument = 4;
        before(q, cmds);
        if (emu) compute_mesh(1);
        R = (typeof(R)){.on=1}; inside = 1;
        draw(!emu);
        assert(value(q, 16) == 4 && value(q, cmds[2].d.ind) == 4);
        argument = 12;  // shader wrote the record after the scan
        if (split) { vka_rp_end(); R = (typeof(R)){.on=1}; inside = 1; }
        barrier();
        if (value(q, cmds[2].d.ind)) late++;
        before(q, cmds + 2);
        if (value(q, cmds[2].d.ind) != 12) stale++;
        unsigned copies = writes;
        R = (typeof(R)){.on=1}; inside = 1;
        draw(0); barrier(); before(q, cmds + 2);
        assert(inside && writes == copies);  // the next read-only barrier keeps the fresh copy
    }
    fprintf(stderr, "stale indirect arguments: %d, retained at barrier: %d\n", stale, late);
    assert(!stale && !late);
}
""")

    def test_indirect_writer_keeps_pass_until_barrier(self):
        run_fixture(self.writer_fixture() + r"""
int main(void) {
    for (int q = 0; q <= 1; q++) for (int writable = 0; writable <= 1; writable++) {
        int prim = q ? NVN_DRAW_PRIMITIVE_QUADS : NVN_PRIM_MESH;
        cmd cmds[] = {
            {{OP_DRAW, .size = sizeof(cmd)}, {.prim=prim, .ind=16}},
            {{OP_DRAW, .size = sizeof(cmd)}, {.prim=prim, .ind=32}},
            {{OP_END, .size = 8}}
        };
        g_n_sub++; g_cb = 1; inside = next = writes = 0; argument = 4;
        before(q, cmds);
        if (q) compute_mesh(0);
        R = (typeof(R)){.on=1}; inside = 1;
        draw(writable);
        assert(value(q, 16) == 4 && writes == 2);
        if (!writable) barrier();
        before(q, cmds + 1);
        draw(writable);
        assert(inside && value(q, 32) == 4 && writes == 2);
        assert(!g_mdx_splits && !g_qdx_splits);

        // A transfer has already retired these copies. A later barrier
        // must leave the new ones alone.
        vka_rp_end();
        if (q) qdx_write(); else mdx_write();
        argument = 20;
        before(q, cmds + 1);
        R = (typeof(R)){0};
        barrier();
        assert(value(q, 32) == 20 && writes == 3);

        // No indirect arguments in this submission. Even with a writer,
        // reopening the pass must not walk the command list again.
        g_n_sub++; visited = 0;
        cmds[0].d.ind = cmds[1].d.ind = 0;
        before(q, cmds);
        R = (typeof(R)){.on=1}; inside = 1;
        draw(1); barrier(); before(q, cmds + 1);
        assert(visited == 2 && writes == 3);
    }
}
""")

    def test_indirect_cache_rollover(self):
        run_fixture(self.indirect_fixture("#include <vulkan/vulkan_core.h>\n") + r"""
enum { N=1281 };
static struct cmd { op_hdr h; p_draw d; } cmds[N+1];
static int check(int quad, int i) {
    const struct cmd *p=cmds+i; VkBuffer b; VkDeviceSize o;
    if (quad) qdx_before_draw((const uint8_t*)p,&p->d);
    else mdx_before_draw((const uint8_t*)p,&p->d);
    inside=1;
    int ok=quad ? vka_qdx_args(p->d.ind,&b,&o) : vka_mdx_args(p->d.ind,&b,&o);
    if (ok) {
        assert(b==(VkBuffer)2 && scratch[o/4]==p->d.ind);
        if (!quad) assert(scratch[o/4+1]==1 && scratch[o/4+2]==1);
    }
    return ok;
}
int main(void) {
    int failed=0;
    for (int q=0;q<2;q++) {
        int hits=0; inside=next=writes=0; g_n_sub++;
        for (int i=0;i<N;i++) cmds[i]=(struct cmd){{OP_DRAW, .size = sizeof(struct cmd)},
            {.prim=q?NVN_DRAW_PRIMITIVE_QUADS:NVN_PRIM_MESH,.ind=16ull*(i+1)}};
        cmds[N].h.op=OP_END;
        for (int i=0;i<N;i++) {
            hits+=check(q,i);
            if (i==1023) assert(hits==1024 && writes==1024);
        }
        printf("%s %d/%d, copies %u\n",q?"quad":"mesh",hits,N,writes);
        if (hits!=N) { failed++; continue; }
        assert(writes==N && check(q,N-1) && writes==N);
        // All records still in the working set must hit without splitting the pass or copying again.
        for (int i=N-1024;i<N;i++) assert(check(q,i));
        assert(writes==N && (q ? g_qdx_splits : g_mdx_splits)==5);
        // A failed conversion must leave the most recent entry usable.
        fail=1; assert(!check(q,0) && check(q,N-1)); fail=0;
        assert(check(q,0) && writes>N && scratch[q?8:0]==16);
        if (q) qdx_write(); else mdx_write();
        cmds[0].d.ind=4; cmds[1].d.ind=cmds[2].d.ind;
        cmds[3].h.op=OP_DISPATCH;
        unsigned prior=writes;
        assert(!check(q,0) && check(q,1) && check(q,2) && writes==prior+1);
        assert(check(q,4) && writes>prior+1);
    }
    return failed;
}
""")

    def test_copy_slice_ranges_and_depth_offsets(self):
        run_fixture(r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "gpu/nvn_obj.h"
typedef struct { unsigned bpb, bw, bh; } vka_fmt;
typedef struct { VkImage img; nvn_texdesc d; vka_fmt f; unsigned aspect, depth, layers, samples, block_wrote, block_writer, half; } vka_img;
typedef struct { uint8_t *ptr; VkBuffer buf; VkDeviceSize off; } vka_span;
static vka_img image;
static struct { int64_t copy_stride, copy_img_stride; } S;
static int g_copy_slices, g_stat_ops, merges, writes, stores, barriers;
static unsigned n, packets, moves, errors, opaque;
static uint64_t physical[2], sizes[2];
static int fragmented, hole, reading, ordinary, mixed, sparse_on=1;
static uint8_t parts[2][96], scratch[144], pixels[16];
static int nvn_sparse_copies(void) { return sparse_on; }
static uint64_t vka_buffer_run(uint64_t a, uint64_t len, VkBuffer *b, VkDeviceSize *o, uint64_t *p) {
    assert(a>=4092 && a<4108);
    *b=(VkBuffer)parts[a>=4096];
    *o=a<4096 ? 60 : 80;
    *p=ordinary || (mixed && a>=4096) ? a : a<4096 ? 0x1ffc : 0x8000;
    if (a>=4096 && hole) return 0;
    return fragmented && a<4096 ? 4 : len;
}
static uint64_t vka_addr_run(uint64_t a, uint64_t len, VkBuffer *b, VkDeviceSize *o) {
    uint64_t p;
    return ordinary ? vka_buffer_run(a,len,b,o,&p) : 0;
}
static void track(uint64_t a, uint64_t len) {
    if(a) { assert(opaque<2); physical[opaque]=a; sizes[opaque++]=len; }
}
static VkBufferImageCopy got[130];
static void regions(VkBuffer buf, unsigned count, const VkBufferImageCopy *r) {
    assert(count && count <= 64 && n + count <= 130);
    if (fragmented) {
        assert(buf==(VkBuffer)scratch && count==1 && r->bufferOffset==128);
        assert(barriers==!reading && moves==(reading?0:2));
        if (reading) memcpy(scratch+128,pixels,16);
        else assert(!memcmp(scratch+128,pixels,16));
    }
    memcpy(got + n, r, count * sizeof *r);
    packets++; n += count;
}
static void move(VkBuffer src, VkBuffer dst, const VkBufferCopy *c) {
    if(fragmented) {
        assert(moves<2 && c->size==(moves?12:4));
        assert((reading?c->dstOffset:c->srcOffset)==(moves?80:60));
        assert((reading?c->srcOffset:c->dstOffset)==(moves?132:128));
        assert(barriers==reading);
        assert((reading?dst:src)==(VkBuffer)parts[moves]);
        assert((reading?src:dst)==(VkBuffer)scratch);
        memcpy((uint8_t *)dst+c->dstOffset,(uint8_t *)src+c->srcOffset,c->size);
        moves++; return;
    }
    assert(c->size == image.f.bpb && c->dstOffset == 128 + 4 * moves);
    assert(c->srcOffset == 32 + moves * c->size);
    moves++;
}
static struct { typeof(regions) *regions; typeof(move) *move; } vk = {regions, move};
#define vkCmdCopyBufferToImage(cb,b,i,l,n,r) regions(b,n,r)
#define vkCmdCopyImageToBuffer(cb,i,l,b,n,r) regions(b,n,r)
#define vkCmdCopyBuffer(cb,s,d,n,c) move(s,d,c)
#define ds_layout(im) 0   // no packed depth-stencil image here
#define ds_move(...) (assert(0), 0)
#define vka_tex_get(t,cb) (&image)
#define vka_tex_own(...) ((void)0)
#define vka_tex_soft_copy(...) ((void)0)
#define vka_img_lv(...) 1
#define copy_aspect(...) image.aspect
#define vka_picture_trace(...) 0
#define vka_staging_kept(...) NULL
#define vka_addr(a,len,b,o,p) (*(o)=32,*(b)=VK_NULL_HANDLE,(a)==0)
#define vka_scratch(size,al,p) (assert((size)==(fragmented?16:12)),(p)->off=128,(p)->buf=(VkBuffer)scratch,1)
#define vka_tex_gw_opaque(a,len) track(a,len)
#define vka_img_read(...) ((void)0)
#define vka_img_written(...) (++writes)
#define vka_block_store(cb,im,lv,base,num,...) (assert((base)==5 && (num)==129),++stores)
#define vka_barrier(...) (++barriers)
#define VLOG(...) ((void)0)
#define VRED(...) (++errors)
#define VRED_ONCE(...) ((void)0)
#define ds_merge(im,rg,count,b,o,row,img) do { assert((o)==32u+256u*merges && (img)==4 && (count)==(merges==2?1:64)); merges++; } while(0)
PRODUCTION
int main(void) {
    tex_t t = {0};
    image = (vka_img){.layers=140,.depth=1,.f={4,1,1},.aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    p_copy_b2t c = {.tex=&t,.r={0,0,2,1,1,129},.has_view=1,
                    .view={.set_layers=1,.min_layer=3,.nlayers=131},.flags=NVN_COPY_FLAGS_MIRROR_Z_BIT};
    copy_bt(&c,1);
    assert(n==64 && got[0].imageSubresource.baseArrayLayer==5);
    n=packets=writes=barriers=0;
    g_copy_slices=1;
    c.flags=0;
    S.copy_stride=12; S.copy_img_stride=36;
    for (int i=0;i<4;i++) {
        c.r.depth=(int[]){1,64,65,129}[i];
        copy_bt(&c,0);
        assert(n==1 && packets==1 && got[0].imageSubresource.baseArrayLayer==5);
        assert(got[0].imageSubresource.layerCount==(unsigned)c.r.depth && got[0].imageExtent.depth==1);
        assert(got[0].bufferRowLength==3 && got[0].bufferImageHeight==(i?3u:1u));
        n=packets=barriers=0;
    }
    S.copy_stride=S.copy_img_stride=0;
    c.flags=NVN_COPY_FLAGS_MIRROR_Z_BIT;
    image.block_writer=1;
    copy_bt(&c,1);
    assert(n==129 && packets==3 && writes==1 && stores==1 && barriers==1);
    for (unsigned z=0; z<n; z++) {
        assert(got[z].bufferOffset==32+z*4 && got[z].imageSubresource.baseArrayLayer==133-z);
        assert(got[z].imageSubresource.layerCount==1 && got[z].imageExtent.depth==1);
    }
    n=packets=0; c.r.depth=130; copy_bt(&c,1);
    c.r.depth=-1; copy_bt(&c,1);
    c.r.depth=1; c.r.zoffset=-1; copy_bt(&c,1);
    assert(!n && !packets && writes==1 && stores==1);
    image.aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    c.r.depth=129; c.r.zoffset=2; copy_bt(&c,0);
    assert(n==129 && packets==3 && merges==3 && got[128].imageSubresource.baseArrayLayer==5);
    t.d.target=image.d.target=NVN_TEXTURE_TARGET_3D;
    image.block_writer=0; image.depth=8; image.layers=1;
    c.view=(view_t){.set_levels=1,.base_level=1};
    c.r.depth=3;
    n=0; copy_bt(&c,0); assert(!n);  // mip 1 has only four slices
    c.r.zoffset=1;
    for (unsigned bytes=1; bytes<=2; bytes++) {
        n=moves=0; image.f.bpb=bytes;
        image.aspect=bytes==1 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        copy_bt(&c,1); assert(moves==3 && n==3);
        for (unsigned z=0; z<n; z++) {
            assert(got[z].bufferOffset==128+4*z && got[z].imageOffset.z==(int)(3-z));
            assert(!got[z].imageSubresource.baseArrayLayer && got[z].imageExtent.depth==1);
        }
    }
    assert(!errors);
    image=(vka_img){.layers=1,.depth=1,.f={4,1,1},.aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    t.d.target=NVN_TEXTURE_TARGET_2D;
    c=(p_copy_b2t){.tex=&t,.src=4092,.r={0,0,0,4,1,1}};
    n=moves=0; copy_bt(&c,0);
    assert(!errors && n==1 && got[0].bufferOffset==60 && !moves);
    assert(opaque==1 && physical[0]==0x1ffc && sizes[0]==16);
    fragmented=1;
    for(unsigned i=0;i<16;i++) pixels[i]=(uint8_t)(i+1);
    // A direct NVN buffer can span two Vulkan buffers with sparse copies off or on.
    for(int mode=0;mode<3;mode++) for(reading=0;reading<2;reading++) {
        ordinary=mode!=0; sparse_on=mode!=1;
        memset(scratch,0,sizeof scratch); memset(parts,0,sizeof parts);
        if (!reading) { memcpy(parts[0]+60,pixels,4); memcpy(parts[1]+80,pixels+4,12); }
        n=moves=opaque=barriers=0; copy_bt(&c,!reading);
        assert(!errors && n==1 && barriers==2 && moves==2);
        if(reading) {
            assert(opaque==2 && physical[0]==(ordinary?4092:0x1ffc) && physical[1]==(ordinary?4096:0x8000));
            assert(sizes[0]==4 && sizes[1]==12);
            assert(!memcmp(parts[0]+60,pixels,4) && !memcmp(parts[1]+80,pixels+4,12));
        } else assert(!opaque);
    }
    // A hole in either buffer, a disabled sparse mapping or mixed addressing rejects the span.
    for(int mode=0;mode<4;mode++) {
        ordinary=mode==0; hole=mode<2; sparse_on=mode==1 || mode==3; mixed=mode==3;
        n=moves=opaque=barriers=errors=0; copy_bt(&c,1); copy_bt(&c,0);
        assert(errors==2 && !n && !moves && !opaque && !barriers);
    }
    // No direct transfer if a guest stride or the last byte wraps before lookup.
    c.src=0; c.r.height=3;
    fragmented=hole=0;
    S.copy_stride=-4; copy_bt(&c,1);
    S.copy_stride=INT64_MAX-3; copy_bt(&c,0);
    S.copy_stride=0; S.copy_img_stride=INT64_MAX-3;
    image.layers=c.r.depth=3; copy_bt(&c,1);
    S.copy_img_stride=0; S.copy_stride=12; copy_bt(&c,0);
    assert(!n && !moves && !opaque);
    S.copy_stride=0; copy_bt(&c,1);
    assert(n==1 && got[0].imageSubresource.layerCount==3);
    // One slice never uses the separation between images. Leave the next layered copy guarded.
    for (int layers = 0; layers <= 1; layers++) for (int upload = 0; upload <= 1; upload++) {
        g_copy_slices=layers; n=0; c.r.depth=1; S.copy_img_stride=INT64_C(16)<<32;
        copy_bt(&c,upload);
        assert(n==1 && got[0].bufferOffset==32 && got[0].bufferRowLength==4);
        assert(got[0].bufferImageHeight==0 || got[0].bufferImageHeight==3);
        n=0; c.r.depth=2; copy_bt(&c,upload);
        assert(!n);
    }
}
""".replace("PRODUCTION", take('runtime/vulkan/vka_exec.c', 'bt_run bt_runs bt_move') + slice_helpers() + take('runtime/vulkan/vka_exec.c', 'copy_bt')))

    def test_layered_conversion_and_scratch_extents(self):
        code = take('runtime/vulkan/vka_exec.c', 't2t_format t2t_slot t2t_free t2t_scratch resolve_axis copy_t2t')
        run_fixture(r"""
#include <assert.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vulkan/vulkan_core.h>
#include "gpu/nvn_obj.h"
#include "vulkan/vka_t2tpath.h"
#define t2t_bits(...) (assert(0), 0)   // colour textures alone here: neither helper of the depth copies is reached
#define depth_resolve(...) (assert(0), 0)
typedef struct { VkFormat vk, view; unsigned kind, srgb, bpb, bw, bh; } vka_fmt;
typedef struct { VkImage img; nvn_texdesc d; vka_fmt f; unsigned aspect, depth, layers, samples, block_wrote, block_writer; uint8_t half; } vka_img;
typedef int vka_imem;
static vka_img images[2];
static tex_t src_tex, dst_tex;
static int g_copy_fmt, g_copy_slices, check_pairs, g_stat_ops, fail_alloc, phase, layers, raw, barriers;
static unsigned width, format_lookups, feature_queries;
static VkFormatFeatureFlags blit_features = ~0u;
static int backing_blits;
static VkImageBlit backing_region;
static int fit = 1, resolves, stores;
static VkImageResolve resolved;
static VkRect2D stored;
static void resolve(const VkImageResolve *r) { resolved = *r; resolves++; }
static uint64_t fence, retired;
#define FMT VK_FORMAT_B10G11R11_UFLOAT_PACK32
#define SRGB VK_FORMAT_R8G8B8A8_SRGB
#define UNORM VK_FORMAT_R8G8B8A8_UNORM
typedef struct { VkFormat fmt; unsigned width, height; uint64_t last_use; } image_info;
static image_info scratch[64]; static unsigned created;
static int create(const VkImageCreateInfo *ci, VkImage *img) {
    if (fail_alloc) return 1;
    assert(created < 64);
    image_info *info = &scratch[created++];
    *info = (image_info){ci->format, ci->extent.width, ci->extent.height};
    *img = (VkImage)info;
    return 0;
}
static void copy(VkImage src, VkImage dst, const VkImageCopy *r) {
    if (src == images[0].img && dst == images[1].img) {
        if (check_pairs) {
            assert(r->srcSubresource.layerCount == 1 && r->dstSubresource.layerCount == 1 && r->extent.depth == 1);
            assert(r->srcSubresource.baseArrayLayer == 2u - layers && r->dstSubresource.baseArrayLayer == 2u + layers);
            layers++; return;
        }
        assert(r->srcSubresource.layerCount == 2 && r->dstSubresource.layerCount == 2);
        raw++; return;
    }
    assert(r->srcSubresource.layerCount == 1 && r->dstSubresource.layerCount == 1);
    if (!phase) {
        assert(src == images[0].img && r->srcSubresource.baseArrayLayer == (g_copy_slices ? 2u - layers : 1u + layers));
        assert(((image_info *)dst)->fmt == FMT && !r->dstSubresource.baseArrayLayer);
        if (layers) assert(barriers);
        phase = 1;
    } else {
        assert(phase == 2 && barriers && dst == images[1].img && r->dstSubresource.baseArrayLayer == 2u + layers);
        assert(((image_info *)src)->fmt == SRGB && !r->srcSubresource.baseArrayLayer);
        phase = 0; layers++;
    }
    barriers = 0;
}
static void blit(VkImage src, VkImage dst, const VkImageBlit *r, VkFilter fl) {
    if (fail_alloc) {
        assert(src == images[0].img && dst == images[1].img && fl == VK_FILTER_LINEAR);
        assert(r->srcSubresource.baseArrayLayer == 1 && r->dstSubresource.baseArrayLayer == 2);
        backing_region = *r;
        backing_blits++; return;
    }
    image_info *in = (image_info *)src, *out = (image_info *)dst;
    assert(phase == 1 && barriers && fl == VK_FILTER_LINEAR && in->fmt == FMT && out->fmt == SRGB);
    assert(in->width == width && in->height == width);
    if (in->last_use < fence) in->last_use = fence;
    if (out->last_use < fence) out->last_use = fence;
    assert(r->srcOffsets[0].x == (int)width && r->srcOffsets[1].x == 0);
    assert(r->dstOffsets[0].x == 0 && r->dstOffsets[1].x == (int)(width * 2));
    phase = 2; barriers = 0;
}
static void ignore(void) {}
static void features(VkFormat fmt, VkFormatProperties *p) {
    feature_queries++;
    p->optimalTilingFeatures = fail_alloc && (fmt == FMT || fmt == SRGB) ? 0 : blit_features;
}
static struct {
    typeof(create) *create;
    typeof(copy) *copy;
    typeof(blit) *blit;
    typeof(features) *features;
    typeof(ignore) *ignore;
    typeof(resolve) *resolve;
} vk = {create, copy, blit, features, ignore, resolve};
#define vkCreateImage(dev,ci,alloc,img) create(ci,img)
#define vkDestroyImage(...) ignore()
#define vkGetImageMemoryRequirements(...) ignore()
#define vkGetPhysicalDeviceFormatProperties(pd,fmt,p) features(fmt,p)
#define vkCmdCopyImage(cb,s,sl,d,dl,n,r) copy(s,d,r)
#define vkCmdBlitImage(cb,s,sl,d,dl,n,r,fl) blit(s,d,r,fl)
#define vkCmdResolveImage(cb,s,sl,d,dl,n,r) resolve(r)
static uint64_t vka_rp_fence(void) { return fence; }
#define vka_imem_free(m) ((void)0)
#define vka_mem_type(...) 0u
#define vka_imem_bind(...) 0
#define vka_img_barrier(...) ((void)0)
#define vka_after(f, fn, arg) do { assert((f) == ((image_info *)(arg)->img)->last_use); retired++; fn(arg); } while (0)
#define vka_barrier(cb) (++barriers)
#define vka_tex_get(t, cb) (&images[(t) == &dst_tex])
#define vka_tex_own(...) ((void)0)
#define vka_tex_soft_copy(...) ((void)0)
#define vka_img_lv(...) 1
#define level_size(im,lv,w,h) (*(w)=(im)->d.width >> (lv), *(h)=(im)->d.height >> (lv))
#define VRED_ONCE(...) ((void)0)
#define VKA_ENV(k,d) fit
static int depth_draws, inverted;
#define t2t_depth_draw(s,d,ss,ds,rev,...) (depth_draws++, inverted=(rev), 1)
static int reads;
#define vka_img_read(s) (assert((s)==&images[0]), reads++)
#define vka_img_written(...) assert(reads == g_stat_ops + 1)
#define vka_block_store(cb,d,lv,z,n,r) (stored_rect(r))
static void stored_rect(VkRect2D r) { stored = r; stores++; }
static int vka_fmt_of(int fmt, vka_fmt *f) { format_lookups++; *f = (vka_fmt){FMT,FMT,0,0,4,1,1}; return 1; }
PRODUCTION
int main(void) {
    src_tex.d.format = 1; dst_tex.d.format = 2;
    images[0] = (vka_img){.img=(VkImage)&src_tex, .f={UNORM,UNORM,0,0,4,1,1}, .layers=4, .depth=1, .samples=1, .aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    images[1] = images[0]; images[1].img=(VkImage)&dst_tex; images[1].d=dst_tex.d;
    images[0].d.width = images[0].d.height = images[1].d.width = images[1].d.height = 256;
    images[1].f.view=SRGB; images[1].f.srgb=1;
    p_copy_t2t c = {.src=&src_tex, .dst=&dst_tex, .sr={2,3,1,8,8,2}, .dr={1,2,2,8,8,2}};
    // The image is resolved by the fixture. An off-path copy needs no further guest format read.
    void *guard = mmap(NULL, getpagesize(), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(guard != MAP_FAILED); c.src = guard;
    copy_t2t(&c); assert(raw == 1 && !created && !format_lookups && !feature_queries && g_stat_ops == 1);
    c.src = &src_tex; assert(!munmap(guard, getpagesize()));
    g_copy_fmt = 1; c.flags = NVN_COPY_FLAGS_LINEAR_FILTER_BIT | NVN_COPY_FLAGS_MIRROR_X_BIT;
    for (unsigned i = 0; i < 12; i++) {
        g_copy_slices = i & 1;
        if (g_copy_slices) c.flags |= NVN_COPY_FLAGS_MIRROR_Z_BIT;
        else c.flags &= ~NVN_COPY_FLAGS_MIRROR_Z_BIT;
        width = i == 0 ? 16 : i + 2;
        c.sr.width=c.sr.height=width; c.dr.width=c.dr.height=width*2;
        layers = 0; fence++; copy_t2t(&c);
        assert(layers == 2 && !phase && g_stat_ops == (int)i + 2);
    }
    g_copy_slices = 0; c.flags &= ~NVN_COPY_FLAGS_MIRROR_Z_BIT;
    assert(created > 8 && retired == created - 8);
    fail_alloc = 1; c.sr.width = c.sr.height = 200; c.dr.width = c.dr.height = 400;
    layers = 0; copy_t2t(&c); assert(backing_blits == 1 && !phase && g_stat_ops == 14);
    assert(backing_region.srcOffsets[0].x == 2 + 200 && backing_region.dstOffsets[1].x == 1 + 400);
    c.sr.width = c.sr.height = 13; copy_t2t(&c);   // only source scratch is cached
    c.sr.width = c.sr.height = 200; c.dr.width = c.dr.height = 26; copy_t2t(&c);   // only destination scratch
    assert(backing_blits == 3 && !phase && g_stat_ops == 16);
    blit_features = VK_FORMAT_FEATURE_BLIT_DST_BIT; copy_t2t(&c);
    blit_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT; copy_t2t(&c);
    assert(backing_blits == 3 && g_stat_ops == 16);
    blit_features = ~0u;
    images[0].samples = 4; images[0].d.width = 1920; images[0].d.height = 1080;
    images[1].block_writer = 1; images[1].d.width = 1280; images[1].d.height = 720;
    c = (p_copy_t2t){.src=&src_tex, .dst=&dst_tex, .flags=DM_COPY_RESOLVE, .sr={0,0,0,1920,1080,1}, .dr={0,0,0,1280,720,1}};
    copy_t2t(&c);
    assert(resolves == 1 && stores == 1 && resolved.extent.width == 1280 && resolved.extent.height == 720);
    assert(stored.extent.width == 1280 && stored.extent.height == 720);
    c.has_sv = c.has_dv = c.sv.set_levels = c.dv.set_levels = 1;
    c.sv.base_level = 2; c.dv.base_level = 1;
    c.sr.xoffset = -4; c.sr.yoffset = 250; c.dr.xoffset = 600; c.dr.yoffset = -3;
    copy_t2t(&c);
    assert(resolves == 2 && stores == 2 && resolved.srcOffset.x == 0 && resolved.srcOffset.y == 253);
    assert(resolved.dstOffset.x == 604 && resolved.dstOffset.y == 0 && resolved.extent.width == 36 && resolved.extent.height == 17);
    assert(stored.offset.x == 604 && stored.offset.y == 0 && stored.extent.width == 36 && stored.extent.height == 17);
    c.dr.xoffset = 640; copy_t2t(&c); assert(resolves == 2 && stores == 2);
    fit = 0; copy_t2t(&c);
    assert(resolves == 3 && stores == 3 && resolved.extent.width == 1920 && resolved.extent.height == 1080);
    assert(stored.offset.x == 640 && stored.extent.width == 1280);
    images[0].samples = 1;
    images[0].d.format = src_tex.d.format;
    images[0].f = (vka_fmt){VK_FORMAT_R32_UINT,VK_FORMAT_R32_UINT,1,0,4,1,1};
    images[1].f = (vka_fmt){VK_FORMAT_R32_SFLOAT,VK_FORMAT_R32_SFLOAT,0,0,4,1,1};
    c = (p_copy_t2t){.src=&src_tex, .dst=&dst_tex, .sr={0,0,1,8,8,2}, .dr={0,0,2,8,8,2}};
    copy_t2t(&c); assert(raw == 2);
    images[0].f = (vka_fmt){UNORM,UNORM,0,0,4,1,1};
    blit_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT; copy_t2t(&c); assert(raw == 3);
    blit_features = VK_FORMAT_FEATURE_BLIT_DST_BIT; copy_t2t(&c); assert(raw == 4);
    blit_features = ~0u; images[0].f.view = SRGB; images[0].f.srgb = 1;
    c.sr.width = c.dr.width = 256; copy_t2t(&c); assert(raw == 5);  // scratch allocation still fails
    g_copy_slices = check_pairs = 1; g_copy_fmt = layers = 0;
    c.flags = NVN_COPY_FLAGS_MIRROR_Z_BIT;
    int before = g_stat_ops;
    copy_t2t(&c); assert(layers == 2 && g_stat_ops == before + 1);
    c.dr.depth = 1; copy_t2t(&c);
    c.dr.depth = 2; c.dr.zoffset = -1; copy_t2t(&c);
    assert(layers == 2 && g_stat_ops == before + 1);

    // Equal block sizes do not make two depth formats copy-compatible, even on a one-slice Z mirror.
    images[0].aspect = images[1].aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    images[0].f = (vka_fmt){VK_FORMAT_X8_D24_UNORM_PACK32,0,3,0,4,1,1};
    images[1].f = (vka_fmt){VK_FORMAT_D32_SFLOAT,0,3,0,4,1,1};
    c.dr.zoffset = 2;
    for (int depth = 1; depth <= 2; depth++) {
        blit_features = depth == 1 ? 0 : ~0u;
        c.sr.depth = c.dr.depth = depth;
        copy_t2t(&c);
        assert(depth_draws == depth && inverted == (depth > 1));
    }
    images[0].f.vk = VK_FORMAT_D24_UNORM_S8_UINT;
    images[0].f.kind = 5;
    images[0].aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    copy_t2t(&c);
    assert(depth_draws == 2 && g_stat_ops == before + 3);
}
""".replace("PRODUCTION", slice_helpers() + code))


if __name__ == "__main__":
    unittest.main()
