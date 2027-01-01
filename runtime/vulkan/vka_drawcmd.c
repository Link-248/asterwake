// Index data and draw commands. Count and mark the results once across all scissor parts.
#if defined(__ANDROID__)
#include "vka_draw_ctx.h"
#include "vka_memu_record.h"
#undef vka_walk

// Generated primitives and widened bytes need the CPU view. A virtual pool
// reserves addresses only. Apply deferred writes to each placed physical run.
static int index_cpu_read(uint64_t addr, uint8_t *out, size_t n) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (nvn_sparse_buffer_candidate(addr)) {
        uint64_t sg = nvn_sparse_gen(), mg = vka_mem_gen(), fin = nvn_pool_fin();
        uint64_t left = nvn_sparse_index_remaining(addr);
        if (left) {
            if (n > left || n > NVN_INDEX_GATHER_BYTES || addr > UINT64_MAX - n) return 0;
            unsigned runs = 0;
            for (size_t pos = 0; pos < n;) {
                VkBuffer b; VkDeviceSize off; uint64_t p;
                if (runs++ == NVN_INDEX_GATHER_RUNS) return 0;
                uint64_t k = vka_buffer_run(addr + pos, n - pos, &b, &off, &p);
                if (!k || p == addr + pos || !vka_tex_generated_indices(p, out + pos, k)) return 0;
                pos += k;
            }
            return sg == nvn_sparse_gen() && mg == vka_mem_gen() && fin == nvn_pool_fin();
        }
    }
    return vka_tex_generated_indices(addr, out, n);
#else
    return cpu_read(addr, out, n);
#endif
}

// The guest indices of an indexed draw as 32-bit values (the CPU's view): for primitives Vulkan has no topology for and 8-bit indices on a device without them
uint32_t *read_indices(uint64_t addr, int itype, uint32_t count) {
    size_t isz = itype == 0 ? 1 : itype == 1 ? 2 : 4; uint8_t *raw = malloc(isz * count + 4); uint32_t *o = malloc(4 * (size_t)count + 4);
    if (!raw || !o || !index_cpu_read(addr, raw, isz * count)) { free(raw); free(o); return NULL; }
    late_host(LH_INDEX, addr, addr, isz * count);
    for (uint32_t i = 0; i < count; i++) o[i] = isz == 1 ? raw[i] : isz == 2 ? ((uint16_t *)raw)[i] : ((uint32_t *)raw)[i];
    free(raw); return o;
}
// The index buffer the command buffer holds: bound again only when it changes (DM_VK_VB_FILTER), forgotten with the dynamic state
static struct { int valid; VkBuffer b; VkDeviceSize o; VkIndexType t; } IB;
static uint32_t ib_cut;   // UINT32_MAX means the bound width's default marker
static void ib_bind(VkBuffer b, VkDeviceSize o, VkIndexType t) {
    if (IB.valid && g_vb_filter && IB.b == b && IB.o == o && IB.t == t) return;
    vk.vkCmdBindIndexBuffer(g_draw_cb, b, o, t); ib_cut = UINT32_MAX; IB.valid = 1; IB.b = b; IB.o = o; IB.t = t;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
typedef struct { VkCommandBuffer cb; uint32_t index; } restart_cmd;
static void restart_set(const void *arg) {
    const restart_cmd *r = arg;
    V.set_restart_index(r->cb, r->index);
}
// A real bind restores the default. A cached bind can retain a previous custom marker.
static void ib_restart(VkIndexType it, uint32_t cut) {
    uint32_t all = it == VK_INDEX_TYPE_UINT8 ? UINT8_MAX : it == VK_INDEX_TYPE_UINT16 ? UINT16_MAX : UINT32_MAX;
    uint32_t key = cut == all ? UINT32_MAX : cut;
    if (key == ib_cut) return;
    restart_cmd cmd = {g_draw_cb, cut};
    if (!vka_enc_call(restart_set, &cmd, sizeof cmd)) restart_set(&cmd);
    ib_cut = key;
}
#endif
void draw_index_reset(void) { IB.valid = 0; }
static void patch_push(const vka_dstate *d, vka_shader *const sh[], VkPrimitiveTopology topo, VkPipelineLayout layout) {
    if (topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST && !sh[3] && sh[4])
        vk.vkCmdPushConstants(g_draw_cb, layout, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, sizeof d->patch_levels, d->patch_levels);
}

static int draw_mesh_command(draw_ctx *x) {
    const p_draw *dw = x->dw;
    vka_shader **sh = x->sh;
    uint64_t ind = x->ind;
    // count workgroups of the task shader, or of the mesh shader without one (the device's limit per dimension: maxTaskWorkGroupCount / maxMeshWorkGroupCount, 65535 on the Adreno 840)
    if (ind) {
        VkBuffer b; VkDeviceSize o;
        if (!vka_mdx_args(ind, &b, &o)) DRAW_SKIPD(2301, VKS_GUESTMEM, "indirect mesh draw record at %#llx not in placed guest RAM, or its {count, 1, 1} copy not made: skipped", (unsigned long long)ind);
        if (vk.vkCmdDrawMeshTasksIndirectEXT) vk.vkCmdDrawMeshTasksIndirectEXT(g_draw_cb, b, o, 1, 12);
        else DRAW_SKIPD(2303, VKS_FEATURE, "vkCmdDrawMeshTasksIndirectEXT not available: skipped");
    } else {
        static uint32_t largest; if ((uint32_t)dw->count > largest) { largest = (uint32_t)dw->count; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(shader, "mesh draw: largest so far %u workgroups (task %016llx mesh %016llx)", largest, sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)sh[7]->key); }
        uint32_t maxg = sh[6] ? V.task_groups : V.mesh_groups;
        if ((uint32_t)dw->count > maxg) DRAW_SKIPD(2307, VKS_FEATURE, "mesh draw of %d workgroups: more than the device's %u in one dimension; skipped", dw->count, maxg);
        vk.vkCmdDrawMeshTasksEXT(g_draw_cb, (uint32_t)dw->count, 1, 1);
    }
    return 1;
}

static int draw_expanded(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int expand = x->expand;
    uint64_t ind = x->ind;
    int restart = x->restart;
    uint32_t *prepared_indices = x->prepared_indices;
    // quads or a line loop: indirect quads converted by compute (qdx), direct on the CPU
    if (expand == 1 && ind && dw && !dw->mdi_cnt) {
        VkBuffer qb; VkDeviceSize qo; VkBuffer qib = vka_qdx_ib();
        if (!qib || !vka_qdx_args(ind, &qb, &qo)) DRAW_SKIP(2313, "indirect quad draw at %#llx not prepared: skipped", (unsigned long long)ind);
        ib_bind(qib, 0, VK_INDEX_TYPE_UINT32);
        vk.vkCmdDrawIndexedIndirect(g_draw_cb, qb, qo, 1, 20);
    } else {
        uint32_t count = (uint32_t)(dw ? dw->count : di->count), *src = NULL;
        if (count > INT32_MAX || count < (expand == 2 ? 2u : 4u)) return 0;
        if (di && !(src = prepared_indices ? prepared_indices : read_indices(di->ibuf, di->itype, count))) DRAW_SKIP(2319, "indices at %#llx are not readable: the draw is skipped", (unsigned long long)di->ibuf);
        // Upper bounds for all segments together. The source count is a positive signed 32-bit value.
        uint32_t nout = expand == 1 ? count / 4 * 6 : expand == 3 ? count / 2 * 6 : restart ? count * 2 : count + 1; vka_span s;
        if (!nout || !vka_scratch_indices(4 * (VkDeviceSize)nout, 4, &s)) { if (!prepared_indices) free(src); return 0; }
        uint32_t *o = (uint32_t *)s.ptr, base = dw ? (uint32_t)dw->first : 0;
        // Compare before baseVertex. Restart ends the current primitive and starts a fresh group.
        nout = 0;
        for (uint32_t first = 0, end; first < count; first = end + 1) {
            end = count;
            if (restart) for (uint32_t i = first; i < count; i++) if (src[i] == d->restart.index) { end = i; break; }
            if (expand == 1) {
                static const uint8_t t[6] = {0, 1, 2, 0, 2, 3};
                for (uint32_t q = first; q + 4 <= end; q += 4)
                    for (int j = 0; j < 6; j++) o[nout++] = src ? src[q + t[j]] : base + q + t[j];
            } else if (expand == 3) {   // a quad strip's part: the two triangles Vulkan's strip makes of each complete quad
                static const uint8_t t[6] = {0, 1, 2, 1, 3, 2};
                for (uint32_t q = first; q + 4 <= end; q += 2)
                    for (int j = 0; j < 6; j++) o[nout++] = src[q + t[j]];
            } else if (restart) {
                if (end - first < 2) continue;
                for (uint32_t i = first + 1; i < end; i++) { o[nout++] = src[i - 1]; o[nout++] = src[i]; }
                o[nout++] = src[end - 1]; o[nout++] = src[first];
            } else {
                for (uint32_t i = 0; i < count; i++) o[i] = src ? src[i] : base + i;
                o[count] = o[0]; nout = count + 1;
            }
        }
        if (!prepared_indices) free(src);
        if (!nout) return 0;
        ib_bind(s.buf, s.off, VK_INDEX_TYPE_UINT32);
        vk.vkCmdDrawIndexed(g_draw_cb, nout, x->inst, 0, di ? di->base_vertex : 0, x->binst);
    }
    return 1;
}

static int draw_arrays(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    const p_draw *dw = x->dw;
    uint64_t ind = x->ind;
    // (The base instance outside vertex shaders, c0 + 0x644, stays the record's as the CPU read it: gl_BaseInstance exists in vertex shaders only, which read the device's.
    // None of 10,743 collected pixel, geometry, mesh, task and compute shaders reads the word; 1,645 of 2,051 vertex shaders do)
    if (ind) { if (ind_peek(sh, ind, x->mdi, x->mdi_n, x->mdi_st, 0)) { DRAW_COUNT_SKIP(2354, VKS_OTHER); return 0; }
               if (x->mdi_step || !x->mdi_n) ind_watch(sh, &x->src, ind, x->mdi, x->mdi_n, x->mdi_step, 0, 0, d->vbuf[0].address);
               if (x->mdi_n) { if (x->mdi_step) vk.vkCmdDrawIndirectCount(g_draw_cb, x->src.args, x->src.off, x->src.count, x->src.co, x->mdi_n, x->mdi_step); else x->emitted = mdi_cpu(0, ind, x->mdi, x->mdi_n, x->mdi_st); }
               else { if (!x->src.args) DRAW_SKIPD(2357, VKS_GUESTMEM, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                      vk.vkCmdDrawIndirect(g_draw_cb, x->src.args, x->src.off, 1, 16); } }
    else if (x->rc.buf) {
        VkDrawIndirectCommand args = {(uint32_t)dw->count, x->inst, (uint32_t)dw->first, x->binst};
        memcpy(x->rc_args.ptr, &args, sizeof args);
        vk.vkCmdDrawIndirectCount(g_draw_cb, x->rc_args.buf, x->rc_args.off, x->rc.buf, x->rc.off, 1, sizeof args);
    } else vk.vkCmdDraw(g_draw_cb, (uint32_t)dw->count, x->inst, (uint32_t)dw->first, x->binst);
    return 1;
}

static int draw_rewrite_indices(draw_ctx *x, VkBuffer *ib, VkDeviceSize *io, VkIndexType *it, uint32_t *index_count) {
    vka_dstate *d = x->d;
    const p_draw_idx *di = x->di;
    if (x->ind) DRAW_SKIPD(2370, VKS_FEATURE, "an indirect draw of 8-bit indices on a device without them: skipped");
    if (di->count <= 0) return 0;
    uint32_t *src = x->prepared_indices ? x->prepared_indices : read_indices(di->ibuf, di->itype, *index_count); vka_span s; const int wide = di->itype != 0;
    if (!src || !vka_scratch_indices((wide ? 4 : 2) * (VkDeviceSize)di->count + 4, 4, &s)) { if (!x->prepared_indices) free(src); DRAW_SKIP(2373, "indices to rewrite at %#llx not readable: skipped", (unsigned long long)di->ibuf); }
    // Restart is compared before adding baseVertex. Preserve every ordinary byte, including 0xff.
    uint16_t *out = (uint16_t *)s.ptr; uint32_t *out32 = (uint32_t *)s.ptr;
    if (x->compact_list) {
        // Restart ends a list before the next complete primitive. Never join partial runs.
        uint32_t kept = 0;
        for (uint32_t i = 0; i < *index_count; i++) {
            if (src[i] == d->restart.index) kept -= kept % x->compact_list;
            else if (wide) out32[kept++] = src[i];
            else out[kept++] = (uint16_t)src[i];
        }
        *index_count = kept - kept % x->compact_list;
        if (!*index_count) { if (!x->prepared_indices) free(src); return 0; }
    } else {
        uint32_t cut = x->restart ? d->restart.index : UINT32_MAX;
        if (wide) for (uint32_t i = 0; i < *index_count; i++) out32[i] = src[i] == cut ? UINT32_MAX : src[i];
        else for (uint32_t i = 0; i < *index_count; i++) out[i] = src[i] == cut ? UINT16_MAX : (uint16_t)src[i];
    }
    if (!x->prepared_indices) free(src);
    *ib = s.buf; *io = s.off; *it = wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    return 1;
}

static int draw_indexed(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    const p_draw_idx *di = x->di;
    uint64_t ind = x->ind;
    int restart = x->restart;
    VkBuffer ib; VkDeviceSize io; VkIndexType it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
    uint32_t index_count = (uint32_t)di->count;
    if (x->compact_list || x->recut) VRED_ONCE("primitive restart at index %#x (topology %d) is not the device's: such draws' indices are rewritten on the CPU", d->restart.index, x->topo);
    if ((it == VK_INDEX_TYPE_UINT8 && !V.idx8) || x->compact_list || x->recut) {   // 8-bit indices on a device without them, and restarts it lacks: widened on the CPU
        if (!draw_rewrite_indices(x, &ib, &io, &it, &index_count)) return 0;
    } else if (x->ijoin) {
        if (!draw_join_or_fallback(x)) return 0;
        ib = x->i_ib; io = x->i_io; it = x->i_it;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    } else if (x->gathered_index.buf && geometry_current(&x->index_epoch)) {
        ib = x->gathered_index.buf; io = x->gathered_index.off;
#endif
    } else if (!index_range(di, !!ind, isz, &ib, &io)) {
        uint64_t sample = geometry_miss(ind ? GEO_INDEX_INDIRECT : GEO_INDEX, di->ibuf,
                      ind || di->count <= 0 ? 0 : isz * (uint64_t)di->count, (unsigned)isz);
        if (sample && VKA_ENV("DM_VK_GEOMETRY_MISS", 0) == 3) geometry_prefix_pair(d, draw_used_streams(), sample, di->ibuf);
        if (sample) geometry_pair(d, draw_used_streams(), sample, !!x->mdi, x->mdi_n ? x->mdi_n : 1, x->mdi_n ? !!x->mdi_step : !!x->src.args);
        DRAW_SKIPD(2409, VKS_GUESTMEM, "index buffer at %#llx is not in placed guest RAM: skipped", (unsigned long long)di->ibuf);
    }
    ib_bind(ib, io, it);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (restart && V.set_restart_index) ib_restart(it, di->itype == 0 && !V.idx8 ? UINT16_MAX : d->restart.index);
#endif
    if (ind) { if (ind_peek(sh, ind, x->mdi, x->mdi_n, x->mdi_st, 1)) { DRAW_COUNT_SKIP(2415, VKS_OTHER); return 0; }
               if (x->mdi_step || !x->mdi_n) ind_watch(sh, &x->src, ind, x->mdi, x->mdi_n, x->mdi_step, 1, di->ibuf, d->vbuf[0].address);
               if (x->mdi_n) { if (x->mdi_step) vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, x->src.args, x->src.off, x->src.count, x->src.co, x->mdi_n, x->mdi_step); else x->emitted = mdi_cpu(1, ind, x->mdi, x->mdi_n, x->mdi_st); }
               else { if (!x->src.args) DRAW_SKIPD(2418, VKS_GUESTMEM, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                      vk.vkCmdDrawIndexedIndirect(g_draw_cb, x->src.args, x->src.off, 1, 20); } }
    else if (x->istart) {   // the run's first draw: indirect, its instance count raised by the draws that join
        draw_run_first(x);
    } else if (x->rc.buf) {
        VkDrawIndexedIndirectCommand args = {index_count, x->inst, 0, di->base_vertex, x->binst};
        memcpy(x->rc_args.ptr, &args, sizeof args);
        vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, x->rc_args.buf, x->rc_args.off, x->rc.buf, x->rc.off, 1, sizeof args);
    } else vk.vkCmdDrawIndexed(g_draw_cb, index_count, x->inst, 0, di->base_vertex, x->binst);
    return 1;
}

static int draw_part(draw_ctx *x) {
    const p_draw_idx *di = x->di;
    vka_shader **sh = x->sh;
    if (x->indexed_capture) {
        ib_bind(x->tf_indices->buf, x->tf_indices->off, x->tf_indices->type);
        vk.vkCmdDrawIndexed(g_draw_cb, x->tf_indices->count, x->inst, 0, di->base_vertex, x->binst);
    } else if (x->memu_e) {   // through compute: the record's arguments, which the batch's passes wrote (vka_drawmesh.c)
        VkDeviceSize ro = MB.rec.off + ((VkDeviceSize)x->memu_e->rec * VKA_MEMU_REC_WORDS + VKA_MEMU_R_DRAW) * 4;
        if (x->memu_e->indexed && sh[0]->memu_ids != 2) {
            ib_bind(MB.arena, 0, VK_INDEX_TYPE_UINT32);
            if (x->rc.buf) vk.vkCmdDrawIndexedIndirectCount(g_draw_cb, MB.rec.buf, ro, x->rc.buf, x->rc.off, 1, 20);
            else vk.vkCmdDrawIndexedIndirect(g_draw_cb, MB.rec.buf, ro, 1, 20);
        } else if (x->rc.buf) vk.vkCmdDrawIndirectCount(g_draw_cb, MB.rec.buf, ro, x->rc.buf, x->rc.off, 1, 16);
        else vk.vkCmdDrawIndirect(g_draw_cb, MB.rec.buf, ro, 1, 16);
    } else if (x->mesh) return draw_mesh_command(x);
    else if (x->expand) return draw_expanded(x);
    else if (x->dw) return draw_arrays(x);
    else return draw_indexed(x);
    return 1;
}

static void draw_finish(draw_ctx *x) {
    vka_dstate *d = x->d;
    vka_shader **sh = x->sh;
    int mesh = x->mesh;
    memu_ent *memu_e = x->memu_e;
    if (R.grid_slots) grid_draw_note(d, sh, &x->k, x->dw, x->di, !!x->emitted, x->emitted ? "recorded" : "empty_indirect");
    if (x->emitted) outputs_written();
    if (x->emitted && !DY.rd && (R.undrawn || vka_sup_diag())) {   // pass setup alone only bound the targets. A draw can still miss every texel
        unsigned mask = 0;
        if (!g_fs_sub) for (unsigned i = 0; i < R.ncolor; i++) if (x->k.att[i].mask) mask |= 1u << i;
        if (DY.dw || (DY.stt && ((DY.smask[2] && (DY.sop[0] || DY.sop[1] || DY.sop[2])) ||
                                 (DY.smask[3] && (DY.sop[4] || DY.sop[5] || DY.sop[6]))))) mask |= 1u << 8;
        for (unsigned m = mask & R.undrawn; m; m &= m - 1) vka_img_drawn(R.target[__builtin_ctz(m)]);
        R.undrawn &= ~mask;
        if (mask && vka_sup_diag()) vka_sup_drawn(&R.rt, mask);
    }
    if (x->emitted && x->lighting.info.buffer) {
        unsigned binding = g_wk.r[1][x->lighting.resource_index].binding;
        static uint64_t counts[2];
        uint64_t count = ++counts[binding - 264];
        if (count == 1 || count % 512 == 0)
            VLOG("Facility GPU lighting snapshot: drew with %llu bytes at fragment binding %u (%llu draws)",
                 (unsigned long long)x->lighting.info.range, binding, (unsigned long long)count);
    }
    if ((R.block_mask | R.block_new) && x->emitted && !DY.rd && !g_fs_sub) for (unsigned slots = R.block_mask | R.block_new; slots; slots &= slots - 1) {
        int i = __builtin_ctz(slots);
        if (!x->k.att[i].mask) continue;
        if (R.block_mask & (1u << i)) block_dirty(i, x->scr);
        block_mark(i);
    }
    if (R.zlayer && x->emitted && R.target[8]) {
        R.zdraws += x->emitted;
        if (R.zdraws < ZCLEAR_MAX_DRAWS) R.target[8]->zfew |= R.zlayer; else R.target[8]->zfew &= ~R.zlayer;
    }
    if (atomic_load_explicit(&vka_crash_active, memory_order_relaxed) && x->emitted) {
        crash_draws += x->emitted; crash_kind = mesh || memu_e ? "render (last mesh)" : "render (last vertex)";
        crash_shader = memu_e ? memu_e->ms->key : mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0;
        crash_pixel = sh[1] ? sh[1]->key : 0;
    }
    if (x->emitted && VKA_ENV("DM_VK_SHADER_STATS", 0) > 1) {   // only draws that were recorded: every skip is above
        if (memu_e) { vka_shader *ms[8] = {[1] = sh[1], [6] = memu_e->ts, [7] = memu_e->ms}; shaders_used(ms); } else shaders_used(sh);
    }
    g_draws++;
    if (x->capture && vka_tf_written()) x->capture = -x->capture;
    draw_run_remember(x);
    PT(8);
    if (vka_nan_on() >= 2 && vka_nan_split(R.cim, R.nci)) vka_rp_end();   // DM_VK_NANSCAN=2: a scan inside the game's pass
}

void draw_commands(draw_ctx *x) {
    vka_dstate *d = x->d;
    const p_draw *dw = x->dw;
    const p_draw_idx *di = x->di;
    int mesh = x->mesh;
    vka_shader **sh = x->sh;
    vka_oq_draw();   // counting samples passed: the pass's first draw (or the first after a report, a reset or a clear) begins an occlusion query
    x->rc_args = (vka_span){0};
    int rc_direct = !mesh && !x->memu_e && !x->indexed_capture && !x->expand && !x->ind && !x->ijoin && !x->istart;
    x->rc = vka_rcg_draw(rc_direct || (x->memu_e && !x->indexed_capture), rc_direct ? &x->rc_args : NULL);

    PT(7);
    if (g_fs_sub) g_sub_drawn = 1;   // (prepass_draw: its depth reached the draw)
    patch_push(d, sh, x->topo, x->lay.layout);
    // The draw
    x->emitted = 1;
    x->inst = (uint32_t)((dw ? dw->instances : di->instances) > 0 ? (dw ? dw->instances : di->instances) : 1); x->binst = d->b.base_instance;
    if (vka_gp_active) vka_gp_note(mesh ? 'm' : 'v', mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, mesh ? (x->ind ? 0 : (uint64_t)dw->count) : (uint64_t)(dw ? dw->count : di->count) * x->inst);
    // Keep descriptors, queries and logical draw accounting outside the scissor loop.
    unsigned part = 0;
    for (;;) {
        if (!draw_part(x)) return;
        if (++part >= x->part_count) break;
        DY.sc = x->parts[part];
        vk.vkCmdSetScissor(g_draw_cb, 0, 1, &DY.sc);
    }
    draw_finish(x);
}
#endif
