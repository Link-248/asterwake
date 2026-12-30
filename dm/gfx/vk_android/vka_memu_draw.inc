// SPDX-FileCopyrightText: Copyright 2026 Hokkaido contributors (the compute mesh emulation: pavelgajdo/Hokkaido #569)
// SPDX-FileCopyrightText: Copyright 2026 Banana Native (this port)
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Included by vka_draw.c (its bindings and descriptor writes): the compute work of NVN2 task and mesh draws drawn through compute (docs/reference/rendering.md "Mesh draws
// through compute"; vka_memu.c, vka_memu_spv.c). vka_exec.c's look-ahead (memu_scan) finds, when a render pass is about to open, every mesh draw from there to the next
// record that could change what they read or the pass's targets (a dispatch, copy, fill, inline update, barrier, render target change, wait, render condition), and walks
// those records three times with the replay state as it will be at each draw (vka_state_op on a copy):
//   1 (MEMU_ADD) each draw's shaders, compute pipelines and record (its count and first workgroup: the direct draw's, or its indirect record copied on the GPU);
//     then the setup pass: payload and count space for task draws, the mesh output and the dispatch / draw arguments of draws without a task;
//   2 (MEMU_TASK) each task draw's task workgroups (vkCmdDispatchIndirect); then the distribution pass: each task draw's offsets and mesh output;
//   3 (MEMU_MESH) each draw's mesh workgroups;
// with one barrier between the steps (memu_bar), so the pass's whole mesh work costs five barriers (three without a task draw) and no render pass break; Hokkaido ended the pass for each draw. The draws
// then find their record (vka_memu_cur) and draw the arena with the mesh shader's vertex shader: vkCmdDrawIndexedIndirect (indexed triangles) or vkCmdDrawIndirect.
// A mesh draw met inside an open pass that the look-ahead did not reach ends the pass and has the look-ahead run from it (counted: "render passes split"). GPL-3.0-or-later.
// A draw's entry is the next one of its record in walk order, not the first one of its record (vka_memu_order.h: one look-ahead can meet a record more than once)
// The look-ahead also crosses game barriers (DM_VK_MESH_EMU_BAR, vka_exec.c memu_walk): each entry keeps how many it crossed before its draw (bar); the replay counts
// the barriers it meets (vka_memu_bar_met) and drops the entries past one that ends the pass, which a new look-ahead from there then makes again; the look-ahead does not
// cross a barrier known to do so (vka_memu_writer)
// And render conditions (DM_VK_MESH_EMU_COND, vka_memu_order.h vka_memu_cond_of): a draw under a condition not known ahead is prepared as if drawn when its task and
// mesh shaders write no memory (memu_writeless), as running its compute then changes nothing but the arena; a draw the condition skips takes its entry (vka_memu_cskip)
// A batch's vertex order (DM_VK_MESH_EMU_SOA: component-major, vka_memu_spv.h vka_memu_vword) and search (DM_VK_MESH_EMU_SEARCH) are read once at its start, so its
// compute forms, vertex shaders and records agree (docs/reference/rendering.md "Mesh draws through compute wrote their vertices in strided stores")
#include "vka_memu_order.h"
#include "vka_memu_size.h"
#include "vka_memu_record.h"
#include "vka_memu_occ.h"
enum { MEMU_MAX = VKA_MEMU_ORDER_MAX };
// occ: a draw of a task shader the occlusion test lists, with the source of its header (below: obuf / ooff its bank's rows 3-6 and row 771 in placed guest RAM, ovp its
// viewport and depth range as drawn, oflags its depth fixup); ohdr: its header's place + 1 in the batch's pyramid buffer (0: it binds a header saying there is none)
typedef struct { int ok, rec, indexed, points, soa, task, mesh; vka_shader *vs, *ts, *ms, *tcs, *mcs; vka_layout tl, ml; VkPipeline tp, mp;
                 int tgrp, mgrp; int occ, ohdr; uint32_t oflags; c0_at c0[2]; float ovp[6]; VkBuffer obuf[2]; VkDeviceSize ooff[2]; } memu_ent;   // soa: its vertex order; tgrp, mgrp: the dispatch its task or mesh step shares + 1 (DM_VK_MEMU_MANY), 0 its own
// A dispatch several draws of one shader share: its form, its members (batch entries, in the order their WorkgroupId.z counts them), the first one's writes (binding and type)
typedef struct { vka_shader *cs; vka_layout lay; VkPipeline p; int st, n, room, at, pool; uint32_t nw; struct { uint32_t binding; VkDescriptorType type; } w[VKA_MEMU_MANY_BINDS]; } memu_grp;
// soa, search: the batch's DM_VK_MESH_EMU_SOA and DM_VK_MESH_EMU_SEARCH, read once at its start, so a batch's compute forms, vertex shaders and records agree
// occ_*: the occlusion test's (below): occ_on its switch, read at the batch's start; occ_rt the targets of the pass about to open; occ_clr a depth clear met in the
// look-ahead; occ_dep that pass's depth image looked at (1 usable: occ_im level occ_lv, layer occ_l0, occ_w x occ_h); occ_n the listed draws with a header source;
// occ the pyramid buffer (occ_n headers of occ_hs bytes, then the levels: occ_levels of them, occ_tab; occ_bytes in all), occ_none a header saying there is none
static struct { int live, ntask, bars, writes, soa, search;
                vka_memu_plan plan; uint64_t direct;
                int guard, hollow, setup, dist, pending; uint8_t missing[MEMU_MAX]; vka_memu_order o; memu_ent e[MEMU_MAX]; uint16_t bar[MEMU_MAX]; vka_span rec; VkBuffer arena, ctl; uint32_t cap; int fresh;
                int occ_on, occ_clr, occ_dep, occ_n, occ_levels; const p_set_rt *occ_rt; vka_img *occ_im; uint32_t occ_lv, occ_l0, occ_w, occ_h, occ_tab[VKA_MEMU_OCC_MAX_LEVELS][4];
                VkImageView occ_view; VkPipeline occ_pipe; VkPipelineLayout occ_pl; vka_span occ, occ_none; VkDeviceSize occ_hs, occ_bytes; } MB;
static memu_ent *g_memu_cur;
uint64_t vka_memu_n_cross, vka_memu_n_dropped, vka_memu_n_nbar;   // entries made past a game barrier, entries dropped at a barrier not taken in the pass, the batches' own barriers
uint64_t vka_memu_n_cond, vka_memu_n_cskip;   // entries made under a render condition not known ahead, those whose draw the condition skipped
uint64_t vka_memu_n_vcut;   // entries given no mesh work: draws the vegetation cut omits (DM_VK_MESH_EMU_VCUT)
uint64_t vka_memu_n_soa, vka_memu_n_soa_no;   // entries made component-major (DM_VK_MESH_EMU_SOA), entries the switch asked for whose indices did not fit
// {x, y, z} of an indirect draw in three dimensions, copied to n places on the GPU a word at a time (a page boundary may separate them); 0, with nothing recorded, for a hole
static int memu_copy_xyz(uint64_t addr, const c0_at *dst, int n) {
    VkBuffer b[3]; VkDeviceSize o[3];
    if ((addr & 3) || addr > UINT64_MAX - 11) return 0;
    for (int i = 0; i < 3; i++) if (vka_buffer_run(addr + 4u * (unsigned)i, 4, &b[i], &o[i], NULL) != 4 || (o[i] & 3)) return 0;
    for (int k = 0; k < n; k++) for (int i = 0; i < 3; i++) { VkBufferCopy c = {o[i], dst[k].off + 4u * (unsigned)i, 4}; vk.vkCmdCopyBuffer(g_cb, b[i], dst[k].buf, 1, &c); }
    return 1;
}
// Read {count, first} on the GPU. A sparse page boundary can separate the two words.
// Validate both before recording either copy so a hole cannot leave a partial draw.
static inline int memu_copy_args(uint64_t addr, VkBuffer dst, VkDeviceSize off) {
    if ((addr & 3) || addr > UINT64_MAX - 7) return 0;
    VkBuffer b; VkDeviceSize o;
    uint64_t n = vka_buffer_run(addr, 8, &b, &o, NULL);
    if (n == 8 && !(o & 3)) {
        VkBufferCopy c = {o, off, 8};
        vk.vkCmdCopyBuffer(g_cb, b, dst, 1, &c);
        return 1;
    }
    VkBuffer b2; VkDeviceSize o2;
    if (n != 4 || (o & 3) || !vka_indirect_range(addr + 4, 4, &b2, &o2) || (o2 & 3)) return 0;
    VkBufferCopy count = {o, off, 4}, first = {o2, off + 4, 4};
    vk.vkCmdCopyBuffer(g_cb, b, dst, 1, &count);
    vk.vkCmdCopyBuffer(g_cb, b2, dst, 1, &first);
    return 1;
}

// A task or mesh shader whose compute may run before draws that came before a game barrier in the pass: it writes no memory (those draws may read what it overwrites)
// and samples no texture or image (one may be what they draw into). Earlier mesh writes stop look-ahead at the barrier. A graphics write drops entries past the
// next barrier at the draw site, even if the pass ends early. 378 of OoT's 495 mesh shaders bind neither
static int memu_hoistable(const vka_shader *s) {
    if (!s || !s->e || !s->b) return 1;
    for (unsigned i = 0; i < s->e->bind_count; i++) switch (s->b[i].kind) {
        case DMSH_VK_KIND_SBUF: case DMSH_VK_KIND_SBUF_UBO: if (s->b[i].flags & DMSH_VK_BF_RW) return 0; break;
        case DMSH_VK_KIND_TEX: case DMSH_VK_KIND_TBUF: case DMSH_VK_KIND_IMG: case DMSH_VK_KIND_IMG_UBO:
        case DMSH_VK_KIND_TEX_UBO: case DMSH_VK_KIND_TEX_C2A: case DMSH_VK_KIND_TEX_POOL:
        case DMSH_VK_KIND_GMEM_LOG: case DMSH_VK_KIND_UNKNOWN: return 0;
        default: break;
    }
    return 1;
}
// A task or mesh shader whose compute may run for a draw a render condition may skip: it writes no memory (storage buffers bound read-write, images, the guest memory
// log, bindings of unknown kind count as writes). Sampling is fine: the draw's compute reads what the draw would have read at the same point of the replay
static int memu_writeless(const vka_shader *s) {
    if (!s || !s->e || !s->b) return 1;
    for (unsigned i = 0; i < s->e->bind_count; i++) switch (s->b[i].kind) {
        case DMSH_VK_KIND_SBUF: case DMSH_VK_KIND_SBUF_UBO: if (s->b[i].flags & DMSH_VK_BF_RW) return 0; break;
        case DMSH_VK_KIND_IMG: case DMSH_VK_KIND_IMG_UBO: case DMSH_VK_KIND_GMEM_LOG: case DMSH_VK_KIND_UNKNOWN: return 0;
        default: break;
    }
    return 1;
}
// A game barrier the replay must honor, or a graphics writer before it, invalidates work
// prepared past that barrier. Keep entries up to it, including repeated calls of the same record.
static void memu_drop_after_barrier(void) {
    vka_memu_n_dropped += (uint64_t)vka_memu_order_cut(&MB.o, MB.bar, MB.bars);
}
int vka_memu_bar_met(int kept, int open, int cut_short) {   // 1: the batch's entries past it stay
    if (vka_memu_order_keeps(&MB.o, MB.bar, MB.bars, kept, open, cut_short)) { if (MB.bars < 65535) MB.bars++; return 1; }
    memu_drop_after_barrier(); return 0;
}
// The record being replayed: its entry (the next of its record from the batch's cursor, taken), NULL when the batch has none left for it
void vka_memu_cur(const uint8_t *p) { int i = vka_memu_order_take(&MB.o, p); g_memu_cur = i < 0 ? NULL : &MB.e[i]; }
// A mesh draw record a render condition decided on the CPU skipped: its entry, when the look-ahead prepared one, is taken without a draw (its compute ran, writing only
// the arena), so the record's next meeting takes its own entry and not this one
void vka_memu_cskip(const uint8_t *p) { if (vka_memu_order_take(&MB.o, p) >= 0) vka_memu_n_cskip++; g_memu_cur = NULL; }
int vka_memu_on(void) { return V.memu; }
int vka_memu_has(const uint8_t *p) { return vka_memu_order_find(&MB.o, p) >= 0; }   // the batch still has an entry for a meeting of record p
// A shader that can write memory, as draw_writes sees its draws (from the bindings alone, kept on the shader)
static int memu_stores(vka_shader *s) {
    if (!s || !s->e || !s->b) return 0;
    if (s->stores) return s->stores > 0;
    s->stores = -1;
    for (unsigned i = 0; i < s->e->bind_count; i++) switch (s->b[i].kind) {
        case DMSH_VK_KIND_SBUF: case DMSH_VK_KIND_SBUF_UBO: if (!(s->b[i].flags & DMSH_VK_BF_RW)) break;   // fall through
        case DMSH_VK_KIND_IMG: case DMSH_VK_KIND_IMG_UBO: case DMSH_VK_KIND_GMEM_LOG: s->stores = 1; break;
        default: break;
    }
    return s->stores > 0;
}
// Asked by the look-ahead for each draw it passes (vka_exec.c memu_walk): will the draw write memory? The next barrier then ends the pass, and nothing prepared past it can be
// used (draw_body drops it), so the look-ahead stops there
int vka_memu_writer(const vka_dstate *d, int mesh) {
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (st == 5 || (mesh ? st != 1 && st < 6 : st > 4) || (st == 1 && d->rast_discard)) continue;
        vka_shader *s = NULL; unsigned bad = 0;
        const prog_t *p = st < 6 ? d->bst[st] : d->bst[7] ? d->bst[7] : d->bst[1];
        if (resolve(p, st, &s, &bad) && !bad && (memu_stores(s) || (st == 2 && s && s->gs_fx > 0))) return 1;
    }
    return 0;
}
static memu_ent *memu_find(void) { return g_memu_cur; }   // the entry of the draw being replayed (vka_memu_cur), NULL none
static void memu_write(uint32_t binding, VkBuffer b, VkDeviceSize off, VkDeviceSize range) {
    if (g_w.n == 512) return;
    uint32_t k = g_w.n++;
    g_w.bi[k] = (VkDescriptorBufferInfo){b, off, range};
    g_w.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = binding, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &g_w.bi[k]};
}
static void memu_bind_arena(void) { memu_write(VKA_MEMU_ARENA_BINDING, MB.arena, 0, VK_WHOLE_SIZE); }
// ---------- The occlusion test (DM_VK_MESH_OCCLUSION) ----------
// The profile's mesh_occlusion rows name task shaders whose converted module, given its occlusion edit, skips the cells hidden behind what the pass's depth already
// holds. With the switch on (live: the next batch; default 0 until verified), a batch with a draw of one of them builds a pyramid of the largest depths (vka_memu_occ.h)
// from the depth image of the pass about to open: the look-ahead runs before that pass, so the image holds what the passes before it drew, which this frame's draws
// of the batch come after. One pyramid a batch (its draws share the pass), only for a batch with a listed draw. Each listed draw gets a header of its own before the
// levels: its viewport and depth range as drawn, its depth fixup, and rows 3, 4, 5, 6 and 771 of its mesh shader's guest bank c3, which the GPU copies at batch time,
// so they are the bytes the draw uses (Ocarina of Time's turf mesh 65a079a2 projects with those: Position = (R3 + R6 x r771.x, R4 + R6 x r771.y, R5, R6)). Every other
// task dispatch, and a listed draw without a pyramid, binds a header saying there is none, so its module keeps every cell.
// Ordering: the copies come before the batch's first full barrier (memu_restart's place), which orders the earlier passes' depth writes and the copies before the
// pyramid; the pyramid's levels run one after another with a compute barrier between them; the setup pass and the barrier after it (memu_bar) then order the pyramid
// before the task step. The depth images stay in the GENERAL layout the replay keeps every image in, and are sampled there (they are made with sampled use where the
// format allows it, as every depth target of the Adreno 740 does), so no layout changes and nothing to give back to the pass
enum { OCC_BANK = 3, OCC_ROW_A = 3, OCC_ROW_B = 771 };   // the mesh stage's guest bank c3 (its uniform slot 0, DMSH_VK_KIND_CBUF) and its rows: rows 3-6 (one copy of 4 rows) and row 771
static int occ_listed(uint64_t key) {
    static const uint64_t keys[] = DM_GAME_MESH_OCCLUSION;
    for (unsigned i = 0; i < DM_GAME_NMESH_OCCLUSION; i++) if (keys[i] == key) return 1;
    return 0;
}
// vka_exec.c memu_scan: the targets of the pass the batch's draws open (S.rt, which no record the look-ahead passes changes); NULL none
void vka_memu_occ_rt(const p_set_rt *rt) { MB.occ_rt = rt; }
// vka_exec.c memu_walk: a depth-stencil clear the look-ahead passes (OP_CLEAR_DS, a record a). One that clears depth comes inside the pass, after the pyramid is built:
// the draws after it get no header (the depth they are drawn against is not the image's now)
void vka_memu_occ_clear(const void *a, uint32_t size) {
    p_clear_ds c;
    if (!MB.occ_on || size < 8 + sizeof c) return;
    memcpy(&c, a, sizeof c); if (c.depth_mask) MB.occ_clr = 1;
}
// The depth image of the pass about to open, looked at once a batch: 1 when the pyramid can be built from it. Not when the pass has no depth target the pyramid can
// sample (logged red once), nor when a depth clear of that image is still pending (vka_draw.c PC): it comes when the pass begins, after the batch, so the image holds the
// old depth now
static int occ_depth(uint64_t tkey) {
    if (MB.occ_dep) return MB.occ_dep > 0;
    MB.occ_dep = -1;
    const p_set_rt *rt = MB.occ_rt; const char *why = NULL; uint32_t lv = 0, l0 = 0, nl = 0;
    vka_img *im = rt && rt->depth ? vka_tex_get(rt->depth, g_cb) : NULL;
    if (!im) why = "no depth target";
    else if (im->f.kind < 3 || !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || !(im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) why = "a target that is no depth attachment";
    else if (!(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || im->samples != 1 || im->depth > 1) why = "a depth image it cannot sample: no sampled use, multisampled or 3D";
    else { rt_range(im, &rt->dview, rt->has_dview, &lv, &l0, &nl); if (lv >= im->levels || nl != 1) why = nl > 1 ? "a layered depth target" : "a level the image leaves out"; }
    if (why) { VRED_ONCE("mesh occlusion: the pass of task shader %016llx's draws has no depth attachment the pyramid can read (%s): every cell is kept", (unsigned long long)tkey, why); return 0; }
    for (int k = 0; k < PC.n; k++) if (PC.c[k].im == im && (PC.c[k].asp & VK_IMAGE_ASPECT_DEPTH_BIT)) return 0;
    MB.occ_im = im; MB.occ_lv = lv; MB.occ_l0 = l0; MB.occ_w = im->w >> lv ? im->w >> lv : 1; MB.occ_h = im->h >> lv ? im->h >> lv : 1; MB.occ_dep = 1;
    return 1;
}
// MEMU_ADD, a listed draw (E made): the source of its header, with the replay state at the draw (d). The bank is found as the mesh step binds it (its compute form's
// bindings walked for the mesh stage); none when it is not in placed guest RAM, or too short for row 771
static void occ_add(const vka_dstate *d, memu_ent *E) {
    if (MB.occ_clr || !occ_depth(E->ts->key)) return;
    vka_res *r = g_wk.r[5]; int pool = 0; char why[200]; const vka_res *bank = NULL;
    int n = vka_walk(&d->b, 7, E->mcs->e, E->mcs->b, E->mcs->lib->h->ssbo_align, V.sb_align, rd_cb, NULL, r, 512, &pool, why, sizeof why);
    int bb = -1;   // (the bank's set 0 binding differs by module: 9 in the turf prepass mesh 65a079a2, 12 in its colour mesh eb021183)
    for (unsigned j = 0; j < E->mcs->e->bind_count; j++) if (E->mcs->b[j].kind == DMSH_VK_KIND_CBUF && E->mcs->b[j].reg == OCC_BANK - 3) bb = E->mcs->b[j].binding;
    for (int i = 0; i < n; i++) if (bb >= 0 && r[i].binding == bb && r[i].what == VKA_R_BUF) bank = &r[i];
    if (!bank || (bank->size && bank->size < (OCC_ROW_B + 1) * 16) || !vka_addr(bank->addr + OCC_ROW_A * 16, 64, &E->obuf[0], &E->ooff[0], NULL)
        || !vka_addr(bank->addr + OCC_ROW_B * 16, 16, &E->obuf[1], &E->ooff[1], NULL)) {
        VRED_ONCE("mesh occlusion: mesh shader %016llx has no bank c%d with row %d in placed guest RAM (%s): the cells of its draws are all kept", (unsigned long long)E->ms->key, OCC_BANK, OCC_ROW_B,
                  n < 0 ? why : !bank ? "no such binding" : "too short or not placed");
        return;
    }
    VkViewport v = draw_viewport(d, MB.occ_w, MB.occ_h);
    E->ovp[0] = v.x; E->ovp[1] = v.y; E->ovp[2] = v.width; E->ovp[3] = v.height; E->ovp[4] = v.minDepth; E->ovp[5] = v.maxDepth;
    E->oflags = !vka_depth_zero() && (E->ms->e->flags & DMSH_VK_F_GL_DEPTH) ? 1 : 0;   // (the depth it is drawn with, by its compute form or the viewport)
    E->occ = 1; MB.occ_n++;
}
// MEMU_SETUP, before the batch's full barrier: the pyramid buffer (scratch: retired with the submission), each listed draw's header written and its rows copied from its
// bank. Everything that can fail is done here, so a header that says present always gets its levels
static void occ_prepare(void) {
    if (!MB.occ_n) return;
    uint32_t words = 0; int L = vka_occ_levels(MB.occ_w, MB.occ_h, MB.occ_tab, &words);
    VkDeviceSize sa = V.sb_align > 64 ? V.sb_align : 64, hs = (VKA_MEMU_OCC_DATA * 4 + sa - 1) / sa * sa, bytes = hs * (VkDeviceSize)MB.occ_n + (VkDeviceSize)words * 4;
    if (!L || !vka_memu_occ_pipe(&MB.occ_pipe, &MB.occ_pl)) return;
    vka_tex_own(MB.occ_im, g_cb);   // (a zero-shared image gets memory of its own first, as the pass does when it begins: rp_begin)
    MB.occ_view = vka_view(MB.occ_im, MB.occ_im->f.view ? MB.occ_im->f.view : MB.occ_im->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, MB.occ_lv, 1, MB.occ_l0, 1, NULL);
    if (!MB.occ_view || !vka_scratch(bytes, sa, &MB.occ)) return;
    MB.occ_hs = hs; MB.occ_bytes = bytes; MB.occ_levels = L;
    int k = 0;
    for (int i = 0; i < MB.o.n; i++) {
        memu_ent *E = &MB.e[i]; if (!E->occ) continue;
        VkDeviceSize o = (VkDeviceSize)k * hs;
        vka_occ_header((uint32_t *)(MB.occ.ptr + o), E->oflags, E->ovp, MB.occ_w, MB.occ_h, L, MB.occ_tab, (uint32_t)((hs * (VkDeviceSize)MB.occ_n - o) / 4));
        VkBufferCopy c0 = {E->ooff[0], MB.occ.off + o + VKA_MEMU_OCC_ROWS * 4, 64}, c1 = {E->ooff[1], MB.occ.off + o + (VKA_MEMU_OCC_ROWS + 16) * 4, 16};
        vk.vkCmdCopyBuffer(g_cb, E->obuf[0], MB.occ.buf, 1, &c0); vk.vkCmdCopyBuffer(g_cb, E->obuf[1], MB.occ.buf, 1, &c1);
        E->ohdr = ++k;
    }
}
// MEMU_SETUP, after the batch's full barrier: the pyramid, a level a dispatch (memu/memu_occ.comp); logged the first time
static void occ_build(void) {
    if (!MB.occ_levels) return;
    VkDescriptorImageInfo ii = {vka_samp_default(), MB.occ_view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bi = {MB.occ.buf, MB.occ.off, MB.occ_bytes};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi}};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, MB.occ_pipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, MB.occ_pl, 0, 2, w);
    g_pd[1].n = 0;   // (another layout's push: the replay's last compute push is forgotten)
    uint32_t data = (uint32_t)(MB.occ_hs * (VkDeviceSize)MB.occ_n / 4), sw = MB.occ_w, sh = MB.occ_h, so = 0;   // data: level 0's word from the first header
    for (int l = 0; l < MB.occ_levels; l++) {
        const uint32_t *t = MB.occ_tab[l];
        if (l) {   // the level before written, before this one reads it
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
            vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            vka_memu_n_nbar++;
        }
        uint32_t pc[8] = {sw, sh, so, t[0], t[1], data + t[2], l == 0, 0};
        vk.vkCmdPushConstants(g_cb, MB.occ_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        vk.vkCmdDispatch(g_cb, (t[0] + 7) / 8, (t[1] + 7) / 8, 1);
        sw = t[0]; sh = t[1]; so = data + t[2];
    }
    if (vka_gp_active) vka_gp_mark(g_cb, "memu-occ", MB.occ_levels);   // (DM_VK_GPUPROF: the pyramid is a step of its own)
    crash_dispatch("mesh occlusion pyramid", 0);
    static _Atomic int once;
    if (!atomic_exchange(&once, 1)) VLOG("mesh occlusion: first depth pyramid built, from a %ux%u depth image (VkFormat %d): %d levels down to %ux%u, %.0f KiB with %d header%s",
                                         MB.occ_w, MB.occ_h, MB.occ_im->f.vk, MB.occ_levels, MB.occ_tab[MB.occ_levels - 1][0], MB.occ_tab[MB.occ_levels - 1][1], MB.occ_bytes / 1024.0, MB.occ_n, MB.occ_n == 1 ? "" : "s");
}
// A task dispatch's VKA_MEMU_OCC_BINDING: its draw's header and the levels after it, else a header saying there is none (0: no scratch for one)
static int occ_bind(const memu_ent *E) {
    if (E->ohdr) { VkDeviceSize o = (VkDeviceSize)(E->ohdr - 1) * MB.occ_hs; memu_write(VKA_MEMU_OCC_BINDING, MB.occ.buf, MB.occ.off + o, MB.occ_bytes - o); return 1; }
    if (!MB.occ_none.buf) {
        if (!vka_scratch(VKA_MEMU_OCC_DATA * 4, V.sb_align > 64 ? V.sb_align : 64, &MB.occ_none)) return 0;
        memset(MB.occ_none.ptr, 0, VKA_MEMU_OCC_DATA * 4);
    }
    memu_write(VKA_MEMU_OCC_BINDING, MB.occ_none.buf, MB.occ_none.off, VKA_MEMU_OCC_DATA * 4);
    return 1;
}
// The emulation's own bindings of a compute form: the arena, the records and their tail, the control words (the statistics' workgroup counts), a task's occlusion test
static int memu_own_writes(int st, int idx) {
    memu_write(VKA_MEMU_ARENA_BINDING, MB.arena, 0, VK_WHOLE_SIZE);
    memu_write(VKA_MEMU_REC_BINDING, MB.rec.buf, MB.rec.off, VKA_MEMU_REC_BUF_WORDS * 4);
    memu_write(VKA_MEMU_CTL_BINDING, MB.ctl, 0, 64);
    return st != 6 || occ_bind(&MB.e[idx]);
}
// DM_VK_GPUPROF: the step names its task / mesh shaders, each with the workgroups the GPU decided (the record's count word, there since the
// setup or distribution pass, copied into the arena's control buffer for the report)
static void memu_note(int st, int idx) {
    if (!vka_gp_active) return;
    VkDeviceSize po = 0; const volatile uint32_t *pw = vka_memu_prof_word(&po);
    if (pw) { VkBufferCopy c = {MB.rec.off + ((VkDeviceSize)idx * VKA_MEMU_REC_WORDS + (st == 6 ? VKA_MEMU_R_NTASK : VKA_MEMU_R_TOTAL)) * 4, po, 4}; vk.vkCmdCopyBuffer(g_cb, MB.rec.buf, MB.ctl, 1, &c); }
    vka_gp_note_wg(st == 6 ? MB.e[idx].ts->key : MB.e[idx].ms->key, pw);
}
// A compute form's dispatch: its stage's bindings walked with the replay state of its draw, the arena and the records, its record's index, its indirect arguments
// The arguments' place matters on Turnip: its compute shaders take gl_NumWorkGroups as constants loaded from the indirect buffer, which the GPU can only load from a
// 16-byte boundary. From any other address (the record's words 3-5, 12 bytes in: every mesh dispatch) the driver waits for an idle GPU, copies the three words, waits
// again and invalidates its caches, so no two mesh dispatches ran at once and each cost its own drain of the pipeline, whatever its size. The mesh arguments are
// read from the record's copy at words 28-30 (DM_VK_MEMU_ARG_ALIGN, default 1; 0: words 3-5 as before). The records' buffer offset is a multiple of 64 or more
static int memu_dispatch(const vka_dstate *d, int st, vka_shader *cs, const vka_layout *lay, VkPipeline p, int idx, uint32_t argw) {
    vka_res *r = g_wk.r[5]; int pool = 0; char why[200];
    int n = vka_walk(&d->b, st, cs->e, cs->b, cs->lib->h->ssbo_align, V.sb_align, rd_cb, NULL, r, 512, &pool, why, sizeof why);
    if (n < 0) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("%s shader through compute %016llx: %s; skipped", st == 6 ? "task" : "mesh", (unsigned long long)cs->key, why); return MEMU_WALK_FAILED; }
    for (int i = 0; i < n; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid && (vka_tex_id_pending_rec(r[i].tid, r[i].dim, r[i].what == VKA_R_TEX) || (r[i].what == VKA_R_IMG && vka_tex_id_storage_pending(r[i].tid))))
        vka_tex_id_view(r[i].tid, g_cb, r[i].dim, wbf_view_of_binding(r[i].what == VKA_R_IMG, r[i].flags, DMSH_VK_BF_RW), NULL);   // (images first used: made now, outside the pass)
    g_w.n = g_noutputs = g_atlas_n = 0;
    g_mesh_c0 = MB.e[idx].c0; int bound = stage_writes(d, st, cs, r, n, pool, NULL); g_mesh_c0 = NULL;
    if (!bound) return MEMU_BIND_FAILED;
    if (!memu_own_writes(st, idx)) return MEMU_OCC_FAILED;
    if (!sets_push(lay, VK_PIPELINE_BIND_POINT_COMPUTE, pool)) return MEMU_SETS_FAILED;
    uint32_t pc[4] = {(uint32_t)idx, 0, 0, 0};
    vk.vkCmdPushConstants(g_cb, lay->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, VKA_MEMU_PUSH_BYTES, pc);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    vk.vkCmdDispatchIndirect(g_cb, MB.rec.buf, MB.rec.off + ((VkDeviceSize)idx * VKA_MEMU_REC_WORDS + argw) * 4);
    outputs_written();
    memu_note(st, idx);
    if (vka_gp_active && VKA_ENV("DM_VK_GPUPROF_MESH", 0)) vka_gp_mark(g_cb, st == 6 ? "memu-task" : "memu-mesh", idx);   // DM_VK_GPUPROF_MESH=1: each dispatch is a step of its own
    crash_dispatch(st == 6 ? "task through compute" : "mesh through compute", st == 6 ? MB.e[idx].ts->key : MB.e[idx].ms->key);
    return MEMU_RECORDED;
}
// ---------- Several draws in one dispatch (DM_VK_MEMU_MANY, vka_memu_many.inc) ----------
static struct { int n, members; memu_grp g[VKA_MEMU_GROUPS_MAX]; uint8_t ent[2 * MEMU_MAX]; VkDescriptorBufferInfo bi[2 * MEMU_MAX][VKA_MEMU_MANY_BINDS]; } MG;
uint64_t vka_memu_n_many, vka_memu_n_many_in;   // shared dispatches, the draws' steps in them
_Static_assert(MEMU_MAX == VKA_MEMU_RECS && VKA_MEMU_GROUPS == VKA_MEMU_RECS * VKA_MEMU_REC_WORDS && VKA_MEMU_MEMBERS == VKA_MEMU_GROUPS + 4 * VKA_MEMU_GROUPS_MAX && VKA_MEMU_REC_BUF_WORDS == VKA_MEMU_MEMBERS + 2 * MEMU_MAX, "the records' buffer");
// The batch's draws are known and its setup pass is not recorded: draws of one shader and vertex order get a dispatch together, where its form for that is ready
static void memu_group(int st) {
    for (int i = 0; i < MB.o.n; i++) {
        #define GRP(e) (st == 6 ? &(e)->tgrp : &(e)->mgrp)
        #define FIT(e) ((e)->ok && !(e)->c0[0].buf && !(e)->c0[1].buf && !*GRP(e) && (st == 7 || ((e)->ts && !(e)->occ)))
        memu_ent *a = &MB.e[i]; if (!FIT(a)) continue;
        vka_shader *own = st == 6 ? a->tcs : a->mcs; int most = 0;
        for (int j = i; j < MB.o.n && most < VKA_MEMU_MANY_MAX; j++) most += FIT(&MB.e[j]) && (st == 6 ? MB.e[j].tcs : MB.e[j].mcs) == own;
        if (most < 2 || MG.n == VKA_MEMU_GROUPS_MAX) continue;
        vka_shader *sh[VKA_NSTAGE] = {[5] = vka_memu_many_of_soa(st == 6 ? a->ts : a->ms, st == 7 && !vka_depth_zero() && !V.clip_ctl, st == 7 ? a->soa : 0)};
        memu_grp *g = &MG.g[MG.n]; *g = (memu_grp){.cs = sh[5], .st = st, .at = MG.members};
        if (!g->cs || g->cs->memu_pair != own->memu_pair || !vka_layout_of(sh, 1, &g->lay) || !(g->p = vka_memu_many_now() > 1 ? vka_cs_pipeline(g->cs, &g->lay) : vka_cs_pipeline_spare(g->cs, &g->lay))) continue;
        MG.n++; MG.members += most;
        uint32_t *args = (uint32_t *)MB.rec.ptr + VKA_MEMU_GROUPS + 4 * (MG.n - 1); args[0] = 0; args[1] = 1; args[2] = 0; args[3] = 0;
        for (int j = i; j < MB.o.n && g->room < most; j++) {
            memu_ent *e = &MB.e[j]; if (!FIT(e) || (st == 6 ? e->tcs : e->mcs) != own) continue;
            *GRP(e) = MG.n; g->room++;
            ((uint32_t *)MB.rec.ptr)[e->rec * VKA_MEMU_REC_WORDS + VKA_MEMU_R_FLAGS] |= (uint32_t)MG.n << (st == 6 ? VKA_MEMU_TASK_GROUP_AT : VKA_MEMU_MESH_GROUP_AT);
        }
        #undef GRP
        #undef FIT
    }
}
// A member's bindings, with the replay state at its draw. 0: it does not fit the others; it takes a dispatch of its own (its record has the arguments either way)
static int memu_join(const vka_dstate *d, int st, vka_shader *own, int idx, int grp) {
    memu_grp *g = &MG.g[grp - 1]; vka_res *r = g_wk.r[5]; int pool = 0; char why[200];
    if (g->n == g->room) return 0;
    int n = vka_walk(&d->b, st, own->e, own->b, own->lib->h->ssbo_align, V.sb_align, rd_cb, NULL, r, 512, &pool, why, sizeof why);
    if (n < 0 || n > VKA_MEMU_MANY_BINDS) return 0;
    g_w.n = g_noutputs = g_atlas_n = 0;
    if (!stage_writes(d, st, own, r, n, pool, NULL) || g_noutputs || (g->n && g_w.n != g->nw)) return 0;
    for (uint32_t k = 0; k < g_w.n; k++) {
        const VkWriteDescriptorSet *w = &g_w.w[k];
        if (!w->pBufferInfo || w->dstArrayElement || (g->n && (g->w[k].binding != w->dstBinding || g->w[k].type != w->descriptorType))) return 0;
    }
    int at = g->at + g->n;
    for (uint32_t k = 0; k < g_w.n; k++) { g->w[k].binding = g_w.w[k].dstBinding; g->w[k].type = g_w.w[k].descriptorType; MG.bi[at][k] = *g_w.w[k].pBufferInfo; }
    MG.ent[at] = (uint8_t)idx; ((uint32_t *)MB.rec.ptr)[VKA_MEMU_MEMBERS + at] = (uint32_t)MB.e[idx].rec;
    g->nw = g_w.n; g->pool |= pool; g->n++;
    return 1;
}
// The shared dispatches of a step, after its draws were walked
static void memu_many(int st) {
    for (int q = 0; q < MG.n; q++) {
        memu_grp *g = &MG.g[q]; if (g->st != st || !g->n) continue;
        ((uint32_t *)MB.rec.ptr)[VKA_MEMU_GROUPS + 4 * q + 2] = (uint32_t)g->n;
        g_w.n = g_noutputs = g_atlas_n = 0;
        for (uint32_t k = 0; k < g->nw; k++) for (int z = 0; z < VKA_MEMU_MANY_MAX; z++) {   // (every element is a valid buffer: past the members the first one's again)
            const VkDescriptorBufferInfo *b = &MG.bi[g->at + (z < g->n ? z : 0)][k];
            memu_write(g->w[k].binding, b->buffer, b->offset, b->range);
            g_w.w[g_w.n - 1].dstArrayElement = (uint32_t)z; g_w.w[g_w.n - 1].descriptorType = g->w[k].type;
        }
        int ok = memu_own_writes(st, MG.ent[g->at]) && sets_push(&g->lay, VK_PIPELINE_BIND_POINT_COMPUTE, g->pool);
        if (ok) {
            uint32_t pc[4] = {(uint32_t)g->at, 0, 0, 0};
            vk.vkCmdPushConstants(g_cb, g->lay.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, VKA_MEMU_PUSH_BYTES, pc);
            vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->p);
            vk.vkCmdDispatchIndirect(g_cb, MB.rec.buf, MB.rec.off + (VKA_MEMU_GROUPS + 4 * (VkDeviceSize)q) * 4);
            vka_memu_n_many++; vka_memu_n_many_in += (uint64_t)g->n;
        }
        for (int z = 0; z < g->n; z++) {
            int idx = MG.ent[g->at + z]; memu_ent *e = &MB.e[idx]; *(st == 6 ? &e->task : &e->mesh) = ok ? MEMU_RECORDED : MEMU_SETS_FAILED;
            if (ok) { memu_note(st, idx); if (st == 6) { MB.missing[idx] = 0; MB.pending--; } }
        }
        if (ok) { static int seen; if (++seen <= 4) VLOGQ(draw, "%s shader %016llx: %d draws in one dispatch (DM_VK_MEMU_MANY)", st == 6 ? "task" : "mesh", (unsigned long long)(st == 6 ? MB.e[MG.ent[g->at]].ts : MB.e[MG.ent[g->at]].ms)->key, g->n);
                  crash_dispatch(st == 6 ? "tasks through compute" : "meshes through compute", g->cs->key); }
    }
}
// A helper pass over the batch's records (setup: one invocation each; distribution: one workgroup each)
static int memu_helper(int dist) {
    VkPipeline ps, pd; VkPipelineLayout pl; if (!vka_memu_helpers(&ps, &pd, &pl)) return 0;
    VkDescriptorBufferInfo bi[3] = {{MB.rec.buf, MB.rec.off, VKA_MEMU_REC_BUF_WORDS * 4}, {MB.ctl, 0, 64}, {MB.arena, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[3];
    for (uint32_t i = 0; i < 3; i++) w[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[i]};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, dist ? pd : ps);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 3, w);
    g_pd[1].n = 0;   // (another layout's push: the replay's last compute push is forgotten)
    // memu_dist.comp indexes pc.first + gl_WorkGroupID.x. Only a failed task splits the usual single dispatch.
    for (int first = 0; first < MB.o.n;) {
        int n = dist && MB.guard && MB.pending ? memu_dist_range(MB.missing, MB.o.n, &first) : MB.o.n;
        if (!n) break;
        uint32_t pc[4] = {(uint32_t)first, (uint32_t)n, MB.cap, 0};
        vk.vkCmdPushConstants(g_cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pc);
        vk.vkCmdDispatch(g_cb, dist ? (uint32_t)n : ((uint32_t)n + 63) / 64, 1, 1);
        crash_dispatch(dist ? "mesh distribution" : "mesh setup", 0);
        first += n;
    }
    return 1;
}
// The barriers between a batch's steps order only its own compute work (the setup, task, distribution and mesh dispatches write the records and the arena; the next step
// reads them, as shader reads and as dispatch arguments), so they are compute to compute and indirect; the last one hands the mesh output to the draws (index and vertex
// reads, the draw arguments) and the mesh shaders' own storage writes to whatever comes after: from compute (and the transfers of images first used in the batch) to
// everything. The first one stays a full barrier: it orders the work before the batch (the arena's control words cleared, the indirect records copied, the
// dispatches before). A full barrier there made the four a batch had flush and invalidate the colour and depth caches too (Turnip: the CCU), work that has none.
// A batch without a task draw has no distribution step (its setup places every mesh output), so its mesh dispatches follow the setup's barrier: two barriers and a
// dispatch fewer
static void memu_bar(int last) {
    VkPipelineStageFlags dst_st = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
    VkAccessFlags dst_acc = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    if (last) {
        if (MB.writes) {
            dst_st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            dst_acc = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        } else {
            // Read-only mesh/task batch: only writes MB.arena, MB.rec, MB.ctl (plus any texture init transfer);
            // omit COLOR_ATTACHMENT_OUTPUT / DEPTH_STENCIL so Turnip avoids flushing/invalidating CCU.
            dst_st = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                     (V.geom ? VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT : 0);
            dst_acc = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                      VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        }
    }
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | (last ? VK_ACCESS_TRANSFER_WRITE_BIT : 0), .dstAccessMask = dst_acc};
    vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | (last ? VK_PIPELINE_STAGE_TRANSFER_BIT : 0), dst_st, 0, 1, &mb, 0, NULL, 0, NULL);
    vka_memu_n_nbar++;
    if (vka_gp_active) vka_gp_mark(g_cb, __FILE_NAME__, __LINE__ + last);   // (DM_VK_GPUPROF: a step ends here)
}
// Each batch hands out the arena from its start (DM_VK_MESH_EMU_RESET=1, live; default 1; upstream Banana Native #620): the counter (control word 0) is cleared before
// the batch's first full barrier. The arena then holds one batch's mesh output, not every batch of the submission, which could not pass the device's
// maxStorageBufferRange (128 MiB on the Adreno 740). A batch's output is read only by its own draws, which come before the next batch: a batch is made when a pass is
// about to open (or after the pass a split ended), never inside one, so the next batch's first barrier (vka_barrier: every stage to every stage) orders all of them
// before its compute writes the arena again, and the clear before it is ordered after the last batch's compute by that batch's last barrier (memu_bar(1): compute to
// every stage). Both barriers must stay that wide for this. The most asked (control word 1) and the workgroup counts are kept over the whole submission, so the
// arena is sized for the largest batch. 0 hands out across the submission, as before
static void memu_restart(void) {
    if (MB.fresh || !VKA_ENV("DM_VK_MESH_EMU_RESET", 1)) return;   // (a fresh arena's control words were cleared when it was taken)
    vk.vkCmdFillBuffer(g_cb, MB.ctl, (VkDeviceSize)VKA_MEMU_CTL_COUNTER * 4, 4, 0);
}
enum { MEMU_BEGIN, MEMU_ADD, MEMU_SETUP, MEMU_TASK, MEMU_DIST, MEMU_MESH, MEMU_END };
// Phase MEMU_ADD returns 0 when the look-ahead stops before this draw (bars: the game barriers the look-ahead crossed before it; its shaders are not hoistable), -1 when
// it stops because a render condition not known ahead may skip the draw (cond) and its shaders write memory, else 1
int vka_memu_batch(int phase, const vka_dstate *d, const p_draw *dw, const uint8_t *p, int idx, int bars, int cond) {
    if (phase == MEMU_BEGIN) {
        vka_memu_order_reset(&MB.o); MB.live = 0; MB.ntask = 0; MB.bars = MB.writes = 0; MB.fresh = 0; g_memu_cur = NULL;
        MB.soa = VKA_ENV("DM_VK_MESH_EMU_SOA", 1) != 0; MB.search = VKA_ENV("DM_VK_MESH_EMU_SEARCH", 1) != 0;
        MB.occ_on = DM_GAME_NMESH_OCCLUSION && VKA_ENV("DM_VK_MESH_OCCLUSION", 0) != 0;
        MB.occ_rt = NULL; MB.occ_clr = MB.occ_dep = MB.occ_n = MB.occ_levels = 0; MB.occ_hs = 0; MB.occ_none = (vka_span){0};
        return 1;
    }
    if (phase == MEMU_ADD) {
        if (MB.o.n == MEMU_MAX || !g_cb) return 1;
        vka_shader *ts = NULL, *ms = NULL; unsigned bad = 0;
        const prog_t *mp = d->bst[7];   // (as draw_body: the fragment stage's program when it has a mesh shader)
        { vka_shader *m = NULL; unsigned b2 = 0; if (d->bst[1] && d->bst[1] != mp && resolve(d->bst[1], 7, &m, &b2) && (m || (b2 & 1u << 7))) mp = d->bst[1]; }
        int res = resolve(mp, 6, &ts, &bad) && resolve(mp, 7, &ms, &bad) && !bad && ms;
        // Indirect counts are copied before any task or mesh dispatch in the batch. A consumer after a game barrier
        // must wait for earlier shader writes, even if its own shaders only read. The draw site sees a replacement VS.
        if (bars > 0 && (MB.writes || !res || !memu_hoistable(ts) || !memu_hoistable(ms))) return 0;
        // Hoistable shaders are already known to be read-only. Only a prepared entry can affect later draws.
        int writes = !bars && res && (cond || !MB.writes) && (!memu_writeless(ts) || !memu_writeless(ms));
        if (cond && (!res || writes)) return -1;
        if (!MB.live) {
            MB.live = -1;
            int sa = V.sb_align > 64 ? (int)V.sb_align : 64;
            if (!vka_scratch(VKA_MEMU_REC_BUF_WORDS * 4, (VkDeviceSize)sa, &MB.rec)) return 1;
            int got = vka_memu_arena(&MB.plan); if (!got) return 1;
            MB.direct = 0;
            // First batch defers arena take until MEMU_SETUP so direct mesh draws contribute to MB.direct sizing even with SoA enabled.
            if (got == 1 && !vka_memu_take(&MB.plan, 0, g_cb, &MB.arena, &MB.ctl, &MB.cap)) return 1;
            MB.guard = VKA_ENV("DM_VK_MEMU_PRODUCERS", 1) != 0;
            MB.hollow = VKA_ENV("DM_VK_MESH_EMU_HOLLOW", 0) != 0;
            MB.setup = MB.dist = MB.pending = 0;
            MB.fresh = got == 2;   // the submission's first batch
            MB.live = 1;
        }
        if (MB.live < 0) return 1;
        int ei = vka_memu_order_add(&MB.o, p); if (ei < 0) return 1;
        memu_ent *E = &MB.e[ei]; memset(E, 0, sizeof *E); E->rec = ei; MB.missing[ei] = 0;
        MB.bar[ei] = (uint16_t)(bars < 65535 ? bars : 65535); if (bars > 0) vka_memu_n_cross++; if (cond) vka_memu_n_cond++;
        uint32_t *r = (uint32_t *)(MB.rec.ptr + (size_t)E->rec * VKA_MEMU_REC_WORDS * 4); memset(r, 0, VKA_MEMU_REC_WORDS * 4);
        if (!res) return 1;
        if (mesh_skip(ms->key)) return 1;   // DM_VK_MESH_SKIP (vka_draw.c mesh_skip): the draw site skips it, so as with the vegetation cut below no mesh work
        // DM_VK_MESH_EMU_VCUT=1 (live, default 0 until verified in motion): a draw the vegetation cut will omit (vka_draw.c vegetation_cut, asked here with the shaders the
        // draw site resolves) keeps its entry, so no pass is split for it, and gets no mesh work: its record stays zero and its entry not ok, as for a draw whose shaders
        // did not resolve. The cut takes only draws whose shaders write no memory, so the work left out wrote the arena alone. 0: its task and mesh compute run and the
        // draw site drops what they wrote (as before: about a quarter of Ocarina of Time's mesh draws in the castle grounds with Full vegetation off)
        if (VKA_ENV("DM_VK_MESH_EMU_VCUT", 0)) {
            vka_shader *vsh[VKA_NSTAGE] = {0}; unsigned b1 = 0; vsh[6] = ts; vsh[7] = ms;
            if (resolve(d->bst[1], 1, &vsh[1], &b1) && !b1 && vegetation_cut_p(d, vsh)) { vka_memu_n_vcut++; return 1; }
        }
        vka_memu_sh *mi = vka_memu_of(ms), *ti = ts ? vka_memu_of(ts) : NULL;
        if (!mi || (ts && !ti)) return 1;
        // SoA where the batch says so and an indexed draw's indices fit (vka_memu_soa_fits: bounded by max(have, maxw) for a deferred first batch)
        uint32_t soa_cap = MB.fresh ? (MB.plan.have > MB.plan.maxw ? MB.plan.have : MB.plan.maxw) : MB.cap;
        E->soa = MB.soa && vka_memu_soa_fits(&mi->L, soa_cap, V.props.limits.maxDrawIndexedIndexValue);
        E->ts = ts; E->ms = ms; E->vs = vka_memu_vs_of(ms, E->soa); E->mcs = vka_memu_cs_of(ms, !vka_depth_zero() && !V.clip_ctl, E->soa); E->tcs = ts ? vka_memu_cs_of(ts, 0, 0) : NULL;
        if (!E->vs || !E->mcs || (ts && !E->tcs)) return 1;
        vka_shader *c5[VKA_NSTAGE] = {0};
        c5[5] = E->mcs; if (!vka_layout_of(c5, 1, &E->ml) || !(E->mp = vka_cs_pipeline(E->mcs, &E->ml))) return 1;
        if (ts) { c5[5] = E->tcs; if (!vka_layout_of(c5, 1, &E->tl) || !(E->tp = vka_cs_pipeline(E->tcs, &E->tl))) return 1; }
        vka_memu_rec_mesh(&mi->L, r);
        r[VKA_MEMU_R_FLAGS] |= (ts ? VKA_MEMU_F_TASK : 0) | (MB.search ? 0 : VKA_MEMU_F_SEARCH_FULL) | (E->mcs->memu_pair ? VKA_MEMU_F_PAIR_MESH : 0) | (ts && E->tcs->memu_pair ? VKA_MEMU_F_PAIR_TASK : 0); r[VKA_MEMU_R_WT] = ts ? ti->L.payload_words : 0;
        r[VKA_MEMU_R_MAXG] = V.cs_groups < 65535 ? V.cs_groups : 65535;
        if (dw->ind) vka_disp_settle(g_cb);   // settle prior compute dispatches only when reading indirect records from guest RAM
        if (dw->ind) {   // {count, first}, as the GPU holds it now
            VkDeviceSize dst = MB.rec.off + ((VkDeviceSize)E->rec * VKA_MEMU_REC_WORDS + VKA_MEMU_R_COUNT) * 4;
            int d3 = dw->instances == NVN_MESH_3D_IND, copied;
            if (d3) {   // {x, y, z}: to the record, where the setup pass multiplies them, and to the c0 of each stage
                c0_at to[3] = {{MB.rec.buf, MB.rec.off + (VkDeviceSize)E->rec * VKA_MEMU_REC_WORDS * 4}}; int nto = 1;
                for (int st = ts ? 6 : 7; st < 8; st++) {
                    vka_span s; if (!vka_scratch(vka_drv_size(st, 0), V.ub_align, &s)) return 1;
                    vka_drv_fill_stage(&d->b, st, 0, 0, s.ptr, 0);
                    E->c0[st - 6] = (c0_at){s.buf, s.off}; to[nto++] = (c0_at){s.buf, s.off + DMSH_C0_MESH_GROUPS};
                }
                copied = memu_copy_xyz(dw->ind, to, nto); r[VKA_MEMU_R_FLAGS] |= VKA_MEMU_F_XYZ;
            } else copied = memu_copy_args(dw->ind, MB.rec.buf, dst);
            if (!copied) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("indirect mesh draw record at %#llx not in placed guest RAM: skipped", (unsigned long long)dw->ind); return 1; }
            if (dw->mdi_cnt) {   // one record of a multi-draw: the setup pass compares its number with the count the GPU holds
                VkBuffer cb; VkDeviceSize co;
                if (!vka_indirect_range(dw->mdi_cnt, 4, &cb, &co) || (co & 3)) { VRED_ONCE("mesh multi-draw count at %#llx not in placed guest RAM: skipped", (unsigned long long)dw->mdi_cnt); return 1; }
                r[VKA_MEMU_R_NTASK] = (uint32_t)dw->mdi_i + 1;
                VkBufferCopy cc = {co, dst + (VKA_MEMU_R_TOTAL - VKA_MEMU_R_COUNT) * 4, 4}; vk.vkCmdCopyBuffer(g_cb, cb, MB.rec.buf, 1, &cc);
            }
        } else { r[VKA_MEMU_R_COUNT] = dw->count > 0 ? (uint32_t)dw->count : 0; r[VKA_MEMU_R_FIRST] = dw->first > 0 ? (uint32_t)dw->first : 0; }
        if (MB.fresh && !ts && !dw->ind && dw->count > 0) {
            uint32_t groups = (uint32_t)dw->count;
            MB.direct += vka_memu_size_direct(&mi->L, groups);
        }
        MB.writes |= writes;
        E->indexed = mi->L.indexed; E->points = mi->L.points; E->ok = 1; MB.ntask += ts != NULL;
        if (ts) { MB.missing[ei] = 1; MB.pending++; } vka_memu_n_soa += E->soa != 0; vka_memu_n_soa_no += MB.soa && !E->soa;
        if (MB.occ_on && ts && occ_listed(ts->key)) occ_add(d, E);   // DM_VK_MESH_OCCLUSION (above)
        return 1;
    }
    if (MB.live <= 0 || !MB.o.n) return 1;
    // DM_VK_MESH_EMU_HOLLOW=1 (diagnostic, live, default 0): the batches keep their setup and distribution passes, barriers and pass splits, but no task or mesh
    // dispatch runs and the draw site draws nothing (vka_draw.c): what is left of the mesh draws' GPU time is the scaffolding, the difference the dispatches themselves
    memu_ent *e = idx >= 0 && idx < MB.o.n && MB.e[idx].ok ? &MB.e[idx] : NULL;
    switch (phase) {
    case MEMU_SETUP:
        // No arena binding has been recorded yet for the first batch. Later batches must keep its buffer until retirement.
        if (MB.fresh && !vka_memu_take(&MB.plan, MB.direct, g_cb, &MB.arena, &MB.ctl, &MB.cap)) {
            vka_barrier(g_cb);   // MEMU_ADD may have recorded indirect argument copies
            vka_memu_order_reset(&MB.o); MB.live = -1; return 1;
        }
        memu_restart(); occ_prepare();
        MG.n = MG.members = 0;
        if (vka_memu_many_now()) { memu_group(6); memu_group(7); }   // (a batch is grouped here once: a live change counts from the next one)
        vka_barrier(g_cb);
        occ_build();
        MB.setup = memu_helper(0); memu_bar(0);
        break;
    case MEMU_TASK:
        if (e && e->tcs && !MB.hollow && (!MB.guard || MB.setup) && !(e->tgrp && memu_join(d, 6, e->tcs, idx, e->tgrp))) {
            e->task = memu_dispatch(d, 6, e->tcs, &e->tl, e->tp, idx, VKA_MEMU_R_TASK_X);
            if (e->task == MEMU_RECORDED) { MB.missing[idx] = 0; MB.pending--; }
        }
        break;
    case MEMU_DIST:
        memu_many(6);
        if (MB.ntask && (!MB.guard || (MB.setup && (MB.hollow || MB.pending < MB.ntask)))) {
            memu_bar(0);
            MB.dist = memu_helper(1); memu_bar(0);
        }
        break;
    case MEMU_MESH:
        if (e && !MB.hollow && (!MB.guard || memu_produced(MB.setup, e->task, MB.dist, !!e->ts)) && !(e->mgrp && memu_join(d, 7, e->mcs, idx, e->mgrp)))
            e->mesh = memu_dispatch(d, 7, e->mcs, &e->ml, e->mp, idx, VKA_ENV("DM_VK_MEMU_ARG_ALIGN", 1) ? VKA_MEMU_R_MESH_XA : VKA_MEMU_R_MESH_X);
        break;
    case MEMU_END:
        memu_many(7); memu_bar(1);
        if (MB.writes) vka_ind_writer();   // a later quad draw can read the result
        vka_memu_n_batches++; vka_memu_n_draws += (uint64_t)MB.o.n; break;
    }
    return 1;
}
