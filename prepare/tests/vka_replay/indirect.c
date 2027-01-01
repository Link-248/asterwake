#include "pipeline.h"
#include "vka_exec_parts.h"
#include "barrier_host.h"
uint64_t g_n_sub;
VkCommandBuffer g_cb;
static int inside, fail;
static uint32_t argument, visited;
#define draw_rec(...) (visited++, draw_rec(__VA_ARGS__))
static uint32_t scratch[160000], next, writes;
int vka_scratch(VkDeviceSize n, VkDeviceSize align, vka_span *s) {
    if (fail) return 0;
    next = (next + align - 1) / align * align;
    assert(next+n <= sizeof scratch);
    *s = (vka_span){.ptr=(uint8_t *)scratch+next,.buf=(VkBuffer)2,.off=next}; next += n; return 1;
}
uint64_t vka_buffer_run(uint64_t ind, uint64_t n, VkBuffer *b, VkDeviceSize *o, uint64_t *pa) {
    *b=(VkBuffer)1; *o=ind; return ind!=4 ? n : 0;
}
static void copy(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, unsigned n, const VkBufferCopy *c) {
    assert(src==(VkBuffer)1 && dst==(VkBuffer)2 && n==1 && !inside);
    scratch[c->dstOffset/4]=argument ? argument : (uint32_t)c->srcOffset; writes++;
}
static void fill(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize n, uint32_t val) {
    assert(val==1 && n==8); scratch[off/4]=scratch[off/4+1]=val;
}
static void push(VkCommandBuffer cb, VkPipelineBindPoint bind, VkPipelineLayout pl, unsigned set, unsigned n, const VkWriteDescriptorSet *w) {
    // Mark where the conversion writes the index record. Its arithmetic is checked separately.
    int i=w->pBufferInfo->offset/4; scratch[i+8]=scratch[i];
}
static void phase(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags dep,
                  unsigned n, const VkMemoryBarrier *m, unsigned nb, const VkBufferMemoryBarrier *b,
                  unsigned ni, const VkImageMemoryBarrier *im) {}
void vka_dyn_invalidate(void) {}
static void end_pass(void) { inside = R.on = 0; }
#define vka_cpu_read(...) 0
#define vka_rp_on() inside
#define vka_rp_end() end_pass()
#undef vka_barrier
#define vka_barrier(cb) ((void)0)
#include "vka_drawargs.c"
static void barrier(void) {
    if (!vka_rp_game_barrier(0)) end_pass();
    indirect_barrier();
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
static void writer(void) {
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
        g_n_sub++; g_cb = (VkCommandBuffer)1; inside = next = writes = 0; V.memu = emu;
        argument = 4;
        before(q, cmds);
        if (emu) indirect_mesh_writer(1);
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
static void keep(void) {
    for (int q = 0; q <= 1; q++) for (int writable = 0; writable <= 1; writable++) {
        int prim = q ? NVN_DRAW_PRIMITIVE_QUADS : NVN_PRIM_MESH;
        cmd cmds[] = {
            {{OP_DRAW, .size = sizeof(cmd)}, {.prim=prim, .ind=16}},
            {{OP_DRAW, .size = sizeof(cmd)}, {.prim=prim, .ind=32}},
            {{OP_END, .size = 8}}
        };
        g_n_sub++; g_cb = (VkCommandBuffer)1; inside = next = writes = 0; argument = 4;
        before(q, cmds);
        if (q) indirect_mesh_writer(0);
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
enum { N=1281 };
static cmd cmds[N+1];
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
static int rollover(void) {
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

int main(int argc, char **argv) {
    pipeline_init();
    V.mesh = V.push_desc = 1; V.sb_align = 64;
    vk.vkCmdCopyBuffer = copy;
    vk.vkCmdFillBuffer = fill;
    vk.vkCmdPushDescriptorSetKHR = push;
    vk.vkCmdPipelineBarrier = phase;
    if (!strcmp(argv[1], "writer")) writer();
    else if (!strcmp(argv[1], "keep")) keep();
    else return rollover();
}
