// Replay, one part: looks ahead in the command list for indirect draws and prepares their arguments (joined draws, converted quads, draws done on the GPU)
#if defined(__ANDROID__)
#include "vka_exec_parts.h"
uint64_t vka_mem_gen(void);

// Indirect mesh draws. NVN2's nvnCommandBufferDrawMeshTasksIndirect record is {count, first} (as its direct form's arguments: task workgroups, or mesh workgroups without a task
// shader), while vkCmdDrawMeshTasksIndirectEXT reads {x, y, z}: drawn from the record itself, x was the count, y the
// first workgroup (0 in practice, so nothing was drawn) and z the word after the record. The record is usually written on the GPU earlier in the submission (a culling
// compute: Ocarina of Time's foliage), so it is turned into {count, 1, 1} in scratch memory on the GPU, outside a render pass: when a pass is about to open and no scan was
// made since the last write that could change a record (a dispatch, buffer copy or fill, texture-to-buffer copy, inline update), mdx_scan looks ahead in replay order (this
// list, the lists that called it) up to that next write, copies every indirect mesh record it meets, and the draws find their copies (vka_mdx_args). A draw whose record
// was not copied that way (met inside an open pass after a scan) ends the pass and has its own copy made: a split, counted. The first workgroup is not applied (the
// translated task / mesh shaders read their workgroup's number as WorkgroupId.x; [RED] once when a record as the CPU sees it has one). DM_VK_MESH_IND=0 draws from the
// record itself, as before (nothing)
enum { MDX_MAX = 1024 };
static struct { uint64_t ind; VkBuffer buf; VkDeviceSize off; } g_mdx[MDX_MAX];
static int g_mdx_n, g_mdx_oldest;
uint64_t g_mdx_ep = 1, g_mdx_scan_ep, g_mdx_sub = ~0ull, g_mdx_copies, g_mdx_splits, g_mdx_scans;
const uint8_t *g_xret[17];
int g_nxret;   // exec's return points (the records after each OP_CALL being run), for the look-ahead
void mdx_write(void) { if (g_mdx_n || g_mdx_scan_ep == g_mdx_ep) { g_mdx_ep++; g_mdx_n = 0; } }
static void mdx_sub(void) { if (g_mdx_sub != g_n_sub) { g_mdx_sub = g_n_sub; g_mdx_ep++; g_mdx_n = 0; } }
static int mdx_find(uint64_t ind) { for (int i = 0; i < g_mdx_n; i++) if (g_mdx[i].ind == ind) return i; return -1; }
static int mdx_on(void) { return vka_mesh_on() && VKA_ENV("DM_VK_MESH_IND", 1); }

#include "vka_quad_indirect_spv.h"
enum { QDX_MAX = 1024, QDX_MAX_QUADS = 262144 };
static struct { uint64_t ind; VkBuffer buf; VkDeviceSize off; } g_qdx[QDX_MAX];
static int g_qdx_n, g_qdx_oldest, g_qdx_pipe_state, g_qdx_ib_failed;
uint64_t g_qdx_ep = 1, g_qdx_scan_ep, g_qdx_sub = ~0ull, g_qdx_copies, g_qdx_splits, g_qdx_scans;
static VkDescriptorSetLayout g_qdx_dsl;
static VkPipelineLayout g_qdx_pl;
static VkPipeline g_qdx_pipe;
static VkBuffer g_qdx_ib;
static VkDeviceMemory g_qdx_ib_mem;
void qdx_write(void) { if (g_qdx_n || g_qdx_scan_ep == g_qdx_ep) { g_qdx_ep++; g_qdx_n = 0; } }
static void qdx_sub(void) { if (g_qdx_sub != g_n_sub) { g_qdx_sub = g_n_sub; g_qdx_ep++; g_qdx_n = 0; } }
static int qdx_find(uint64_t ind) { for (int i = 0; i < g_qdx_n; i++) if (g_qdx[i].ind == ind) return i; return -1; }
static int qdx_on(void) { return V.push_desc && vk.vkCmdPushDescriptorSetKHR && VKA_ENV("DM_VK_QUAD_IND", 1); }

// Keep the writer's own arguments and the rest of its pass. The next game
// barrier retires these copies even if the pass has since closed. A transfer
// or a new submission already advances the epoch. Leave empty scans alone.
uint64_t g_mdx_writer, g_qdx_writer;
void vka_ind_writer(void) {
    if (!VKA_ENV("DM_VK_IND_WRITER", 1)) return;
    if (g_mdx_n) g_mdx_writer = g_mdx_ep;
    if (g_qdx_n) g_qdx_writer = g_qdx_ep;
}

// Same recorded-command traversal as ind_scan_collect. Bound lookahead and
// stop at waits. Never execute callbacks or touch guest argument contents.
void watch_collect(dispatch_watch *w, const crumb_source *src) {
    w->pages = nvn_sparse_gen();
    w->segments = vka_mem_gen();
    w->count = w->clipped = 0;
    const uint8_t *p = g_watch_next, *ret[17];
    int nret = g_nxret;
    if (!p || (unsigned)nret > 17 || !src->n) return;
    memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    for (int guard = 0, indirect = 0; guard < 1024 && indirect < 64; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h);
        const uint8_t *a = p + 8;
        if (h.op == OP_END) { if (!nret) return; p = ret[--nret]; continue; }
        if (h.size < 8 || h.op == OP_WAIT_EVENT || h.op == OP_WAIT_SYNC) return;
        if (h.op == OP_JUMP || h.op == OP_CALL) {
            if (h.size < 16) return;
            if (h.op == OP_CALL) { if (nret >= 16) return; ret[nret++] = p + h.size; }
            memcpy(&p, a, sizeof p);
            if (!p) return;
            continue;
        }
        p += h.size;
        if (h.op != OP_DISPATCH || h.size < 8 + sizeof(p_dispatch)) continue;
        p_dispatch dp; memcpy(&dp, a, sizeof dp);
        if (!dp.ind || (dp.ind & 3) || dp.ind > UINT64_MAX - 12) continue;
        indirect++;
        VkBuffer buf;
        VkDeviceSize off;
        if (vka_buffer_run(dp.ind, 12, &buf, &off, NULL) != 12 || !buf || (off & 3) || buf == g_crumb_buf.buf) continue;
        for (unsigned i = 0; i < src->n; i++) {
            const crumb_range *r = &src->range[i];
            if (buf != r->buf || off < r->off || r->size < 12 || off - r->off > r->size - 12) continue;
            unsigned j = 0;
            for (; j < w->count; j++) {
                watch_record prev = w->records[j];
                if (prev.off == off && src->range[prev.range].buf == buf) break;
            }
            if (j == w->count) {
                if (j == WATCH_COUNT) { w->clipped = 1; return; }
                w->records[w->count++] = (watch_record){i, off};
            }
            break;
        }
    }
    w->clipped = 1;
}

// Collect unique indirect records in replay order up to the next buffer-writing command (kind: 0 = mesh, 1 = quads).
static int ind_scan_collect(const uint8_t *p, int kind, uint64_t *q, int qmax) {
    int nq = 0;
    const uint8_t *ret[17]; int nret = g_nxret; memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    for (int guard = 0; guard < 200000 && nq < qmax; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.op == OP_END) { if (!nret) break; p = ret[--nret]; continue; }
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); continue; }
        if (h.op == OP_CALL) { if (nret == 17) break; ret[nret++] = p + h.size; memcpy(&p, a, 8); continue; }
        if (h.op == OP_DISPATCH || h.op == OP_COPY_B2B || h.op == OP_CLEAR_BUF || h.op == OP_COPY_T2B || h.op == OP_UPDATE_UB || h.op == OP_MESSAGE_RESET) break;
        if (h.op == OP_DRAW) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t);
            int match = kind ? (d->prim == NVN_DRAW_PRIMITIVE_QUADS && d->ind && !d->mdi_cnt && qdx_find(d->ind) < 0)
                             : (d->prim == NVN_PRIM_MESH && d->ind && mdx_find(d->ind) < 0);
            if (match) { int dup = 0; for (int k = 0; k < nq && !dup; k++) dup = q[k] == d->ind; if (!dup) q[nq++] = d->ind; } }
        if (h.size < 8) break;
        p += h.size;
    }
    return nq;
}
// Each conversion gets fresh scratch space. Recorded draws retain that buffer and offset, so only the lookup
// entry needs eviction. Replace the oldest on a successful conversion. One scan collects at most 256 records.
static int ind_slot(int *count, int *oldest, int capacity) {
    if (*count < capacity) {
        if (!*count) *oldest = 0;
        return (*count)++;
    }
    int i = *oldest;
    *oldest = (i + 1) % capacity;
    return i;
}
static void mdx_copy(const uint64_t *inds, int n) {
    vka_span s;
    if (!n) return;
    if (!vka_scratch(16 * (VkDeviceSize)n, 16, &s)) { VRED_ONCE("indirect mesh draws: no scratch memory for the {count, 1, 1} copies"); return; }
    vka_barrier(g_cb);   // after what wrote the records
    for (int k = 0; k < n; k++) {
        VkBuffer b; VkDeviceSize o; VkDeviceSize d = s.off + 16 * (VkDeviceSize)k;
        if (!vka_indirect_range(inds[k], 8, &b, &o) || (o & 3)) continue;   // (the draw skips it, logged there)
        VkBufferCopy c = {o, d, 4}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &c);
        vk.vkCmdFillBuffer(g_cb, s.buf, d + 4, 8, 1);
        int i = ind_slot(&g_mdx_n, &g_mdx_oldest, MDX_MAX);
        g_mdx[i].ind = inds[k]; g_mdx[i].buf = s.buf; g_mdx[i].off = d; g_mdx_copies++;
        uint32_t w[2] = {0};
        if (vka_cpu_read(inds[k], w, sizeof w) && w[1]) VRED_ONCE("indirect mesh draw record at %#llx has first workgroup %u (as the CPU sees it): not applied", (unsigned long long)inds[k], w[1]);
    }
    vka_barrier(g_cb);   // before the indirect reads
    if (g_mdx_scans + g_mdx_splits == 1 || (g_mdx_scans + g_mdx_splits) % 20000 == 0)
        VLOGQ(draw, "indirect mesh draws: {count, first} records copied as {count, 1, 1}: %llu copies, %llu look-aheads, %llu render passes split for one", (unsigned long long)g_mdx_copies,
             (unsigned long long)g_mdx_scans, (unsigned long long)g_mdx_splits);
}
// The indirect mesh draws from record p on (this list, then the lists that called it) up to the next write that could change a record; the copies made
static void mdx_scan(const uint8_t *p) {
    enum { QMAX = 256 }; uint64_t q[QMAX];
    int nq = ind_scan_collect(p, 0, q, QMAX);
    g_mdx_scan_ep = g_mdx_ep;
    if (nq) { g_mdx_scans++; mdx_copy(q, nq); }
}
// Before a draw record: the look-ahead when a pass is about to open, a pass split for an indirect mesh draw it did not cover. It looks for a kind of draw only once the game
// has made one: walking every record ahead of every pass for indirect quads, which hardly a game draws, was 5 % of the recording in Mario Kart World. The first is a split
void mdx_before_draw(const uint8_t *p, const p_draw *d) {
    if (!mdx_on()) return;
    mdx_sub();
    static int used; int ind_mesh = d && d->prim == NVN_PRIM_MESH && d->ind;
    if (!(used |= ind_mesh)) return;
    if (!vka_rp_on()) { if (g_mdx_scan_ep != g_mdx_ep || (ind_mesh && mdx_find(d->ind) < 0)) mdx_scan(p); return; }
    if (ind_mesh && mdx_find(d->ind) < 0) { vka_rp_end(); g_mdx_splits++; mdx_scan(p); }
}
int vka_mdx_args(uint64_t ind, VkBuffer *b, VkDeviceSize *o) {
    if (!mdx_on()) return vka_indirect_range(ind, 12, b, o) && !(*o & 3);
    int i = mdx_find(ind); if (i < 0) return 0;
    *b = g_mdx[i].buf; *o = g_mdx[i].off; return 1;
}

static int qdx_pipe_fail(void) {
    if (g_qdx_pl) { vk.vkDestroyPipelineLayout(V.dev, g_qdx_pl, NULL); g_qdx_pl = VK_NULL_HANDLE; }
    if (g_qdx_dsl) { vk.vkDestroyDescriptorSetLayout(V.dev, g_qdx_dsl, NULL); g_qdx_dsl = VK_NULL_HANDLE; }
    VRED("indirect quad draws: failed to create compute conversion pipeline");
    g_qdx_pipe_state = -1;
    return 0;
}
static int qdx_init_pipe(void) {
    if (g_qdx_pipe_state) return g_qdx_pipe_state > 0;
    VkDescriptorSetLayoutBinding b = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
    VkPushConstantRange pc = {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = 4};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &g_qdx_dsl)) return qdx_pipe_fail();
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_qdx_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (vk.vkCreatePipelineLayout(V.dev, &lci, NULL, &g_qdx_pl)) return qdx_pipe_fail();
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof quad_indirect_spv, .pCode = quad_indirect_spv};
    if (vk.vkCreateShaderModule(V.dev, &sm, NULL, &mod)) return qdx_pipe_fail();
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"},
        .layout = g_qdx_pl};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_qdx_pipe);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r || !g_qdx_pipe) return qdx_pipe_fail();
    g_qdx_pipe_state = 1;
    return 1;
}
static VkBuffer qdx_ib_fail(VkBuffer b, VkDeviceMemory mem) {
    if (mem) vk.vkFreeMemory(V.dev, mem, NULL);
    if (b) vk.vkDestroyBuffer(V.dev, b, NULL);
    g_qdx_ib_failed = 1;
    VRED("indirect quad draws: failed to allocate %llu-quad index buffer", (unsigned long long)QDX_MAX_QUADS);
    return VK_NULL_HANDLE;
}
VkBuffer vka_qdx_ib(void) {
    if (g_qdx_ib || g_qdx_ib_failed) return g_qdx_ib;
    VkDeviceSize sz = (VkDeviceSize)QDX_MAX_QUADS * 6 * sizeof(uint32_t);
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *p = NULL;
    if (vk.vkCreateBuffer(V.dev, &bci, NULL, &b)) return qdx_ib_fail(b, mem);
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &mem) || vk.vkBindBufferMemory(V.dev, b, mem, 0) || vk.vkMapMemory(V.dev, mem, 0, sz, 0, &p))
        return qdx_ib_fail(b, mem);
    vka_qdx_fill_indices((uint32_t *)p, QDX_MAX_QUADS);
    vk.vkUnmapMemory(V.dev, mem);
    g_qdx_ib = b; g_qdx_ib_mem = mem;
    return g_qdx_ib;
}
static void qdx_phase_barrier(VkCommandBuffer cb, int phase) {
    VkPipelineStageFlags src = phase == 1 ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkPipelineStageFlags dst = phase == 1 ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
    VkAccessFlags sa = phase == 1 ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT;
    VkAccessFlags da = phase == 1 ? (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT) : VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da};
    vk.vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, NULL, 0, NULL);
}
static void qdx_convert(const uint64_t *inds, int n) {
    if (!n) return;
    if (!qdx_init_pipe()) return;
    VkDeviceSize align = V.sb_align < 64 ? 64 : V.sb_align, stride = (64 + align - 1) / align * align;
    vka_span s;
    if (!vka_scratch((VkDeviceSize)n * stride, stride, &s)) { VRED_ONCE("indirect quad draws: no scratch memory for conversion"); return; }
    memset(s.ptr, 0, (size_t)((VkDeviceSize)n * stride));
    vka_barrier(g_cb);
    uint64_t vi[256]; VkDeviceSize vo[256]; int nv = 0;
    for (int k = 0; k < n && k < 256; k++) {
        VkBuffer b; VkDeviceSize o;
        if (!vka_indirect_range(inds[k], 16, &b, &o) || (o & 3)) continue;
        VkDeviceSize d = s.off + (VkDeviceSize)k * stride;
        VkBufferCopy c = {o, d, 16}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &c);
        vi[nv] = inds[k]; vo[nv++] = d;
    }
    if (!nv) return;
    qdx_phase_barrier(g_cb, 1);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_qdx_pipe);
    uint32_t max_q = QDX_MAX_QUADS;
    vk.vkCmdPushConstants(g_cb, g_qdx_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof max_q, &max_q);
    for (int k = 0; k < nv; k++) {
        VkDescriptorBufferInfo bi = {s.buf, vo[k], 64};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_qdx_pl, 0, 1, &w);
        vk.vkCmdDispatch(g_cb, 1, 1, 1);
        int i = ind_slot(&g_qdx_n, &g_qdx_oldest, QDX_MAX);
        g_qdx[i].ind = vi[k]; g_qdx[i].buf = s.buf; g_qdx[i].off = vo[k] + 32; g_qdx_copies++;
    }
    qdx_phase_barrier(g_cb, 2);
    vka_dyn_invalidate();
    if (g_qdx_scans + g_qdx_splits == 1 || (g_qdx_scans + g_qdx_splits) % 20000 == 0)
        VLOGQ(draw, "indirect quad draws: %llu conversions, %llu look-aheads, %llu render passes split", (unsigned long long)g_qdx_copies,
             (unsigned long long)g_qdx_scans, (unsigned long long)g_qdx_splits);
}
static void qdx_scan(const uint8_t *p) {
    enum { QMAX = 256 }; uint64_t q[QMAX];
    int nq = ind_scan_collect(p, 1, q, QMAX);
    g_qdx_scan_ep = g_qdx_ep;
    if (nq) { g_qdx_scans++; qdx_convert(q, nq); }
}
void qdx_before_draw(const uint8_t *p, const p_draw *d) {
    if (!qdx_on()) return;
    qdx_sub();
    static int used; int ind_quad = d && d->prim == NVN_DRAW_PRIMITIVE_QUADS && d->ind && !d->mdi_cnt;
    if (!(used |= ind_quad)) return;
    if (!vka_rp_on()) { if (g_qdx_scan_ep != g_qdx_ep || (ind_quad && qdx_find(d->ind) < 0)) qdx_scan(p); return; }
    if (ind_quad && qdx_find(d->ind) < 0) { vka_rp_end(); g_qdx_splits++; qdx_scan(p); }
}
int vka_qdx_args(uint64_t ind, VkBuffer *b, VkDeviceSize *o) {
    if (!qdx_on()) return 0;
    int i = qdx_find(ind); if (i < 0) return 0;
    if (b) *b = g_qdx[i].buf;
    if (o) *o = g_qdx[i].off;
    return 1;
}

// Mesh draws through compute (vka_drawmesh.c, docs/reference/rendering.md "Mesh draws through compute"): when a render pass is about to open, memu_scan looks ahead in
// replay order (this list, the lists that called it) for the mesh draws up to the next record that could change what their task / mesh shaders read or end the pass
// (anything memu_allowed does not take: a dispatch, copy, fill, inline update, barrier, render target change, wait, render condition), and has vka_draw.c record all their
// compute work there, before the pass: three walks of those records with the state as it will be at each draw (vka_state_op on a copy of the replay's). A mesh draw met
// in an open pass that no look-ahead reached ends the pass first (a split, counted). g_memu_cover: a look-ahead reached past the record being replayed (cleared by any
// record it stops at, and by a new submission)
// Game barriers (DM_VK_MESH_EMU_BAR=1, live; default 1, with DM_VK_BAR_KEEP): the look-ahead goes on past one, as most are taken inside the pass (vka_rp_game_barrier),
// so a mesh draw after a barrier between the draws of one pass no longer ends that pass (OoT: about 80 such barriers and 27 split passes a frame on an Adreno 740, Forgejo
// #249). A draw past a barrier is taken when its task and mesh shaders write no memory and sample no texture (vka_drawmesh.c memu_hoistable); otherwise the look-ahead
// stops there. A barrier the replay does not take inside the pass (a draw before it wrote memory, or no pass open) drops the entries past it (vka_memu_bar_met)
// Render conditions (DM_VK_MESH_EMU_COND=1, live; default 1): the look-ahead goes on past one. The replay decides a condition on the CPU (OP_RENDER_COND below), and it
// does not end the pass, but each one used to stop the look-ahead, so the next mesh draw in the pass ended it for a batch of its own (OoT's open world: about 20 of
// 28 look-ahead stops and most of 14 split passes a frame, as the game brackets its draws with occlusion-query conditions). SetRenderEnable(false) is known ahead: its
// draws get no entry. A condition on report counters is not (a report in between may change it): its draws are prepared as if drawn when their task and mesh shaders
// write no memory (vka_drawmesh.c memu_writeless; their compute then writes only the arena), else the look-ahead stops there; a draw the condition skips takes its
// entry without drawing (vka_memu_cskip), so the record's next meeting takes its own. Neither changes what is drawn nor any query: compute rasterizes nothing
// Render targets set again (the same switch, with DM_VK_PASS_KEEP; upstream Banana Native #523): a SetRenderTargets of the targets the replay already has leaves the
// pass open (vka_rp_set_rt) and changes nothing a mesh draw reads, but it stopped the look-ahead like a change of targets, so the next mesh draw ended the pass for a
// batch of its own. The look-ahead steps past one (memu_same_rt: compared with S.rt, which no record it passes changes); other targets stop it as before
// Why a look-ahead stopped (the replay statistics' "look-ahead stops" part): the record kind, by op; MEMU_STOP_LIMIT the batch's most draws (128, fewer after a batch
// outgrew the arena's limit: vka_memu.c vka_memu_batch_cap), _HOIST a draw past a barrier,
// _CWRITE a draw that writes memory past a render condition not known ahead
enum { MEMU_BEGIN, MEMU_ADD, MEMU_SETUP, MEMU_TASK, MEMU_DIST, MEMU_MESH, MEMU_END };
void vka_draw_words(vka_bstate *b, const p_draw *dw, const p_draw_idx *di);
int vka_memu_batch(int phase, const vka_dstate *d, const p_draw *dw, const uint8_t *p, int idx, int bars, int cond);
int vka_memu_on(void);
int vka_memu_has(const uint8_t *p);
void vka_memu_cur(const uint8_t *p);
int vka_memu_writer(const vka_dstate *d, int mesh);
void vka_memu_cskip(const uint8_t *p);
int vka_memu_batch_cap(void);
void vka_memu_occ_rt(const p_set_rt *rt);
void vka_memu_occ_clear(const void *a, uint32_t size);   // the occlusion test's (DM_VK_MESH_OCCLUSION): the pass's targets, a depth clear in the look-ahead
int g_memu_cover;
uint64_t g_memu_sub = ~0ull;
static vka_dstate g_memu_st;
int g_memu_short;   // the look-ahead stopped at a mesh draw it could not take (MEMU_ADD): one from a later record may reach it
static int g_memu_take;   // the mesh draws MEMU_ADD handed over in the look-ahead being made: the later walks take as many (the batch cap may move between them)
enum { MEMU_STOP_BARRIER, MEMU_STOP_UB, MEMU_STOP_RT, MEMU_STOP_DISPATCH, MEMU_STOP_COPY, MEMU_STOP_WAIT, MEMU_STOP_COND, MEMU_STOP_OTHER, MEMU_STOP_LIMIT, MEMU_STOP_HOIST, MEMU_STOP_CWRITE, MEMU_STOP_WBAR, MEMU_STOP_N };
static uint64_t g_memu_stop[MEMU_STOP_N];
int memu_cross(void) { return VKA_ENV("DM_VK_MESH_EMU_BAR", 1) && VKA_ENV("DM_VK_BAR_KEEP", 1); }
int memu_ccross(void) { return VKA_ENV("DM_VK_MESH_EMU_COND", 1) != 0; }
static int memu_stop_kind(uint32_t op) {
    switch (op) {
    case OP_BARRIER: return MEMU_STOP_BARRIER;
    case OP_MESSAGE_RESET: case OP_UPDATE_UB: return MEMU_STOP_UB;
    case OP_SET_RT: return MEMU_STOP_RT;
    case OP_DISPATCH: return MEMU_STOP_DISPATCH;
    case OP_CLEAR_BUF: case OP_CLEAR_TEX: case OP_COPY_B2B: case OP_COPY_B2T: case OP_COPY_T2B: case OP_COPY_T2T: return MEMU_STOP_COPY;
    case OP_WAIT_EVENT: case OP_WAIT_SYNC: case OP_SIGNAL_EVENT: return MEMU_STOP_WAIT;
    case OP_RENDER_COND: return MEMU_STOP_COND;
    default: return MEMU_STOP_OTHER;
    }
}
// The replay statistics' part: per frame, the look-ahead's stops that ended a walk with mesh draws, by what stopped it
void vka_memu_stop_stats(char *b, size_t n, double frames) {
    static uint64_t s0[MEMU_STOP_N]; uint64_t t = 0; for (int i = 0; i < MEMU_STOP_N; i++) t += g_memu_stop[i] - s0[i];
    if (frames <= 0 || !t) { if (n) b[0] = 0; memcpy(s0, g_memu_stop, sizeof s0); return; }
    static const char *const nm[MEMU_STOP_N] = {"barrier", "inline update", "render targets", "dispatch", "copy / clear", "wait / event", "render condition", "other", "the batch's most draws", "a draw past a barrier", "a writing draw past a render condition", "a barrier after a draw that writes memory"};
    size_t o = (size_t)snprintf(b, n, "mesh look-ahead stops per frame:");
    for (int i = 0; i < MEMU_STOP_N && o < n; i++) if (g_memu_stop[i] != s0[i]) o += (size_t)snprintf(b + o, n - o, " %s %.1f,", nm[i], (g_memu_stop[i] - s0[i]) / frames);
    if (o < n && o && b[o - 1] == ',') b[o - 1] = 0;
    memcpy(s0, g_memu_stop, sizeof s0);
}
int memu_allowed(uint32_t op) {
    switch (op) {
    case OP_END: case OP_JUMP: case OP_BEGIN: case OP_CALL: case OP_DRAW: case OP_DRAW_IDX: case OP_SCISSOR: case OP_COPY_STRIDE: case OP_CLEAR_COLOR: case OP_CLEAR_COLOR_I: case OP_CLEAR_COLOR_UI: case OP_CLEAR_DS:
    case OP_REPORT_COUNTER: case OP_RESET_COUNTER: case OP_FENCE_SYNC: case OP_VIEWPORTS: case OP_DEPTH_RANGE: case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_VATTR:
    case OP_BIND_VSTREAM: case OP_BIND_VBUF: case OP_BIND_VBUF1: case OP_BIND_UBO: case OP_BIND_UBO_SMALL: case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_TEX1: case OP_BIND_SAMP:
    case OP_BIND_IMG: case OP_STENCIL: case OP_POLY_OFFSET: case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: case OP_BLEND_COLOR: case OP_DEPTH_CLAMP: case OP_TF_BIND:
    case OP_DEPTH_BOUNDS: case OP_RAST_DISCARD: case OP_VP_ARRAY: case OP_VP_SWIZZLE: case OP_PRIM_RESTART: case OP_ALPHA_REF: case OP_PUSH_CONST: case OP_ENGINE_COND: return 1;
    case OP_ENGINE_MARKER: case OP_GRAPHICS_PRIORITY: case OP_TESS_INNER: case OP_TESS_OUTER: case OP_PATCH_SIZE: return 1;
    case OP_BIND_ACCEL: case OP_BIND_MESSAGE:
    case OP_BIND_RANGES: return 0;  // replay reads the live array once before the next mesh look-ahead
    case OP_TF_STATE: return !vka_tf_enabled();  // saved control and stream writes must precede later mesh work
    default: return 0;
    }
}
// One walk from record p; phase MEMU_ADD counts the mesh draws it hands over (the later walks meet the same ones in the same order, and pass over those MEMU_ADD did not
// take); phase -1 only says whether there is one, without the state. Game barriers are crossed when memu_cross (counted: each draw's entry keeps how many it crossed)
// Render conditions are crossed when memu_ccross (cond: what the condition in force is known to do, vka_memu_cond_of; the walk starts at a draw being drawn)
static int memu_walk(const uint8_t *p, int phase) {
    const uint8_t *ret[17]; int nret = g_nxret, n = 0, bars = 0, cross = memu_cross(), ccross = memu_ccross(), cond = VKA_MEMU_COND_DRAW, stop = -1, wr = 0;
    memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    if (phase >= 0) memcpy(&g_memu_st, &S.d, sizeof g_memu_st);
    for (int guard = 0; guard < 200000; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.op == OP_END) { if (!nret) break; p = ret[--nret]; continue; }
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); continue; }
        if (h.op == OP_CALL) { if (nret == 17) break; ret[nret++] = p + h.size; memcpy(&p, a, 8); continue; }
        if (h.op == OP_BARRIER && cross && wr) { stop = MEMU_STOP_WBAR; break; }   // (the replay ends the pass here: what was prepared past it would be dropped)
        if (h.op == OP_BARRIER && cross && h.size >= 8) { bars++; p += h.size; continue; }
        if (h.op == OP_RENDER_COND && ccross && h.size >= 8 + sizeof(p_render_cond)) { p_render_cond rc; memcpy(&rc, a, sizeof rc); cond = vka_memu_cond_of(rc.mode); p += h.size; continue; }
        if (h.op == OP_SET_RT && h.size >= 8 + sizeof(p_set_rt) && memu_same_rt(a)) { p += h.size; continue; }   // (the targets it has: the pass stays open)
        if (!memu_allowed(h.op) || h.size < 8) { stop = memu_stop_kind(h.op); break; }
        if (h.op == OP_CLEAR_DS && phase == MEMU_ADD) vka_memu_occ_clear(a, h.size);   // (the draws after a depth clear get no depth pyramid)
        if (h.op == OP_DRAW) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t);
            if (d->prim == NVN_PRIM_MESH) {
                if (cond == VKA_MEMU_COND_SKIP) { p += h.size; continue; }   // (the replay skips it: no entry, in every walk alike)
                if (phase < MEMU_TASK && n >= vka_memu_batch_cap()) { stop = MEMU_STOP_LIMIT; break; }
                if (phase < 0) return 1;
                vka_draw_words(&g_memu_st.b, d, NULL);
                int r = vka_memu_batch(phase, &g_memu_st, d, p, n, bars, cond == VKA_MEMU_COND_MAYBE);
                if (r <= 0) { stop = r < 0 ? MEMU_STOP_CWRITE : MEMU_STOP_HOIST; break; }
                if (++n == g_memu_take && (phase == MEMU_TASK || phase == MEMU_MESH)) break; } }   // (the last one MEMU_ADD took)
        if (phase == MEMU_ADD && cross && !wr && cond == VKA_MEMU_COND_DRAW && (h.op == OP_DRAW || h.op == OP_DRAW_IDX)) {
            p_draw t; wr = vka_memu_writer(&g_memu_st, h.op == OP_DRAW && draw_rec(a, h.size, &t)->prim == NVN_PRIM_MESH);
        }
        if (h.op != OP_DRAW && h.op != OP_DRAW_IDX && phase >= 0 && h.op != OP_TESS_INNER && h.op != OP_TESS_OUTER)
            vka_state_op(&g_memu_st, h.op, a);   // patch levels are only consumed by the graphics replay
        p += h.size;
    }
    if (phase == MEMU_ADD) g_memu_short = stop == MEMU_STOP_LIMIT || stop == MEMU_STOP_HOIST || stop == MEMU_STOP_CWRITE;
    if (phase == MEMU_ADD && n && stop >= 0) g_memu_stop[stop]++;
    return n;
}
static void memu_scan(const uint8_t *p) {
    g_memu_cover = 1;
    vka_memu_batch(MEMU_BEGIN, NULL, NULL, NULL, 0, 0, 0);   // (also with no mesh draw ahead: an entry of the last batch the replay passed over is not taken later)
    if (S.rc_skip || !memu_walk(p, -1)) return;   // (most passes have no mesh draw: no state copied for them)
    vka_memu_occ_rt(S.has_rt ? &S.rt : NULL);   // (the pass the batch's draws open: the occlusion test's depth image)
    if (!(g_memu_take = memu_walk(p, MEMU_ADD))) return;
    vka_memu_batch(MEMU_SETUP, NULL, NULL, NULL, 0, 0, 0);
    memu_walk(p, MEMU_TASK);
    vka_memu_batch(MEMU_DIST, NULL, NULL, NULL, 0, 0, 0);
    memu_walk(p, MEMU_MESH);
    vka_memu_batch(MEMU_END, NULL, NULL, NULL, 0, 0, 0);
}
// A draw a render condition skipped (no memu_before_draw): a mesh draw under a condition on counters takes the entry the look-ahead made for it, if any
void memu_cond_skip(const uint8_t *p, const void *a, uint32_t size) {
    if (!S.rc_eval || !vka_memu_on() || !g_memu_cover || g_memu_sub != g_n_sub || size < 8) return;   // (no look-ahead reached it: no entry of its own)
    p_draw t; const p_draw *d = draw_rec(a, size, &t);
    if (d->prim == NVN_PRIM_MESH) vka_memu_cskip(p);
}
void memu_before_draw(const uint8_t *p, const p_draw *d) {
    if (!vka_memu_on()) return;
    if (g_memu_sub != g_n_sub) { g_memu_sub = g_n_sub; g_memu_cover = 0; }
    static int used; int mesh = d && d->prim == NVN_PRIM_MESH;
    if (!(used |= mesh)) return;
    if (!vka_rp_on()) { if (!g_memu_cover || (mesh && !vka_memu_has(p))) memu_scan(p); }
    else if (mesh && !vka_memu_has(p)) { vka_rp_end(); vka_memu_n_splits++; memu_scan(p); }
    vka_memu_cur(p);   // (after the look-ahead: the next entry of this record in the batch, which moves past it; a record met twice in one look-ahead has an entry per meeting)
}
#endif
