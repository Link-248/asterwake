"""Chantier 14 correctness tests (ASan+UBSan) and -O3 ARM64 microbenchmarks:
dirty-mask dynamic state, sliced/memoized VB+IB binding, PSO fast-hit,
consecutive-draw bind elision, and 2-entry MRU vka_addr fast path."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

GFX = Path(__file__).resolve().parents[2] / "gfx"
VK = GFX / "vk_android"


def cut(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]


def draw_state_ops_source():
    """Extract vka_dstate, vka_dstate_reset, and vka_state_op verbatim from production source."""
    header = (VK / "vka.h").read_text()
    draw = (VK / "vka_draw.c").read_text()
    # Replace conservative_state body with a deterministic stub so no full Vulkan V struct is needed.
    a = draw.index("static void conservative_state(")
    b = draw.index("\n}\n", a) + 3
    draw_no_cons = draw[:a] + draw[b:]

    code = r"""
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvn_obj.h"
#include "nvn_push.h"
#include "vka_bind.h"
#define VRED_ONCE(...) ((void)0)
#define VKA_ENV(key, def) (def)
static int g_vattr_clear = 1;
static struct {
    int wide_lines, provoking_last, representative;
    struct { struct { float lineWidthRange[2]; } limits; } props;
} V = {1, 1, 1, {{{1.0f, 8.0f}}}};
static void late_host(int what, uint64_t id, uint64_t addr, uint64_t size) {
    (void)what; (void)id; (void)addr; (void)size;
}
static int plat_load64(uint64_t *dst, const uint64_t *src, uint64_t n) {
    memcpy(dst, src, (size_t)n * 8u); return 0;
}
static int plat_mem_read(uint64_t addr, void *out, size_t n) {
    (void)addr; (void)out; (void)n; return -1;
}
static void dm_fault_hook_register(void (*fn)(void)) { (void)fn; }
static void plat_load_fault(void) {}
static int g_pool_base_tex = 100, g_pool_base_samp = 200;
int nvn_dpool_base(const void *pool, int tex) {
    return pool ? (tex ? g_pool_base_tex : g_pool_base_samp) : 0;
}
void vka_update_direct(const vka_bstate *b, int st, uint64_t before, uint64_t after, int kind, int first, int count) {
    (void)b; (void)st; (void)before; (void)after; (void)kind; (void)first; (void)count;
}
int nvn_resolve_message_bind(p_msg_bind *p) { (void)p; return 1; }
"""
    code += next(l for l in header.splitlines() if l.endswith("} vka_raster_state;")) + "\n"
    code += cut(header, "typedef struct {\n    vka_bstate b;", "void vka_dstate_reset(")
    code += "static void conservative_state(vka_raster_state *s, int kind, const uint8_t *bytes) { uint32_t w; memcpy(&w, bytes, 4); (void)kind; s->flags = (uint8_t)((s->flags & 0x82u) | ((w & 7u) << 4)); }\n"
    code += cut(draw_no_cons, "void vka_dstate_reset(", "// ---------- Static buffers:")
    return code


STATE_OPS_MAIN = r"""
static void clear_dirty(vka_dstate *d) {
    d->dirty = 0; d->pso_dirty = 0; d->vb_dirty = 0;
}

int main(void) {
    vka_dstate d1, d2;
    vka_dstate_reset(&d1);
    vka_dstate_reset(&d2);
    assert(d1.dirty == VKA_DF_ALL);
    assert(d1.pso_dirty == VKA_PF_ALL);
    assert(d1.vb_dirty == VKA_VB_DIRTY_ALL);
    assert(d1.dstate_id != 0 && d2.dstate_id != 0 && d1.dstate_id != d2.dstate_id);
    for (int st = 0; st < VKA_NSTAGE; st++) assert(d1.s_ubo[st] != 0);

    // OP_BIND_STATE kind 0: blend
    clear_dirty(&d1);
    p_bind_state st_rec = {0};
    blend_st bs = d1.blend[0];
    bs.src_rgb = NVN_BLEND_FUNC_SRC_ALPHA;
    st_rec.kind = 0; memcpy(st_rec.bytes, &bs, sizeof bs);
    assert(vka_state_op(&d1, OP_BIND_STATE, &st_rec));
    assert(d1.dirty == VKA_DF_COLOR_MASK && d1.pso_dirty == VKA_PF_BLEND);
    // Identical re-bind leaves dirty bits untouched
    clear_dirty(&d1);
    assert(vka_state_op(&d1, OP_BIND_STATE, &st_rec));
    assert(d1.dirty == 0 && d1.pso_dirty == 0);

    // kind 1: color
    clear_dirty(&d1);
    color_st cs = d1.color; cs.blend_en = 1;
    st_rec.kind = 1; memcpy(st_rec.bytes, &cs, sizeof cs);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_COLOR_MASK && d1.pso_dirty == VKA_PF_COLOR);

    // kind 2: chmask
    clear_dirty(&d1);
    chmask_st cm = {0x00000007u};
    st_rec.kind = 2; memcpy(st_rec.bytes, &cm, sizeof cm);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_COLOR_MASK && d1.pso_dirty == VKA_PF_COLOR);

    // kind 3: multisample + sample locations
    clear_dirty(&d1);
    ms_st ms = d1.ms; ms.a2c = 1; ms.sl_en = 1;
    uint8_t pos[NVN_SAMPLE_POS] = {1, 2, 3, 4, 5, 6, 7, 8};
    st_rec.kind = 3; memcpy(st_rec.bytes, &ms, sizeof ms); memcpy(st_rec.bytes + sizeof ms, pos, sizeof pos);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_SAMPLE_LOC && d1.pso_dirty == VKA_PF_MS);

    // kind 4: polygon state - cull/front/offset only set VKA_DF_RAST (NOT pso_dirty!)
    clear_dirty(&d1);
    poly_st ps = d1.poly; ps.cull = NVN_FACE_BACK;
    st_rec.kind = 4; memcpy(st_rec.bytes, &ps, sizeof ps);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_RAST && d1.pso_dirty == 0);
    // Changing polygon mode sets BOTH VKA_DF_RAST and VKA_PF_RAST
    clear_dirty(&d1);
    ps.mode = NVN_POLYGON_MODE_LINE;
    memcpy(st_rec.bytes, &ps, sizeof ps);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_RAST && d1.pso_dirty == VKA_PF_RAST);

    // kind 5: depth/stencil split - depth-only vs stencil-only
    clear_dirty(&d1);
    ds_st ds = d1.ds; ds.dt = 1; ds.dw = 0;
    st_rec.kind = 5; memcpy(st_rec.bytes, &ds, sizeof ds);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_DEPTH && d1.pso_dirty == 0);
    clear_dirty(&d1);
    ds.st = 1; ds.fail_f = 2;
    memcpy(st_rec.bytes, &ds, sizeof ds);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_STENCIL && d1.pso_dirty == 0);

    // kind 6: line_width
    clear_dirty(&d1);
    float lw = 3.0f;
    st_rec.kind = 6; memcpy(st_rec.bytes, &lw, sizeof lw);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_RAST && d1.pso_dirty == 0);

    // BIND_POINT_SIZE
    clear_dirty(&d1);
    float psz = 4.0f;
    st_rec.kind = BIND_POINT_SIZE; memcpy(st_rec.bytes, &psz, sizeof psz);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == 0 && d1.pso_dirty == VKA_PF_PROG);

    // kind 7: provoking vertex
    clear_dirty(&d1);
    uint32_t last_pv = 1;
    st_rec.kind = 7; memcpy(st_rec.bytes, &last_pv, sizeof last_pv);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.pso_dirty == VKA_PF_RAST);

    // BIND_CONS_ENABLE / BIND_REPRESENTATIVE
    clear_dirty(&d1);
    uint32_t cons = 2;
    st_rec.kind = BIND_CONS_ENABLE; memcpy(st_rec.bytes, &cons, sizeof cons);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.pso_dirty == VKA_PF_RAST);
    clear_dirty(&d1);
    uint32_t rep = 1;
    st_rec.kind = BIND_REPRESENTATIVE; memcpy(st_rec.bytes, &rep, sizeof rep);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.pso_dirty == VKA_PF_RAST);

    // kind 9: sample_mask
    clear_dirty(&d1);
    uint32_t smask = 0x5u;
    st_rec.kind = 9; memcpy(st_rec.bytes, &smask, sizeof smask);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_SAMPLE_LOC && d1.pso_dirty == VKA_PF_MS);

    // shading rate palette / mode / image
    clear_dirty(&d1);
    p_rate_palette pal = {0, 1, {0x11111111u, 0x22222222u}};
    st_rec.kind = BIND_RATE_PALETTE; memcpy(st_rec.bytes, &pal, sizeof pal);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_SHADING);
    clear_dirty(&d1);
    uint32_t rmode = 2;
    st_rec.kind = BIND_RATE_MODE; memcpy(st_rec.bytes, &rmode, sizeof rmode);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_SHADING);
    clear_dirty(&d1);
    uint32_t rimg = 1;
    st_rec.kind = BIND_RATE_IMAGE; memcpy(st_rec.bytes, &rimg, sizeof rimg);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_SHADING);

    // kind 8: exclusive scissor
    clear_dirty(&d1);
    p_exclusive ex = {16, 1, 0};
    st_rec.kind = 8; memcpy(st_rec.bytes, &ex, sizeof ex);
    vka_state_op(&d1, OP_BIND_STATE, &st_rec);
    assert(d1.dirty == VKA_DF_SC && d1.pso_dirty == VKA_PF_RAST);

    // OP_BIND_VATTR & OP_BIND_VSTREAM (including no-op rebind check)
    clear_dirty(&d1);
    p_bind_vattr va = {.first = 0, .n = 2};
    va.st[0] = 0x11223344u;
    va.st[1] = 0x55667788u;
    vka_state_op(&d1, OP_BIND_VATTR, &va);
    assert(d1.dirty == VKA_DF_VIN && d1.pso_dirty == VKA_PF_VIN);
    clear_dirty(&d1);
    vka_state_op(&d1, OP_BIND_VATTR, &va);
    assert(d1.dirty == 0 && d1.pso_dirty == 0);

    clear_dirty(&d1);
    p_bind_vstream vs = {.first = 0, .n = 2};
    vs.st[0] = (vs_st){.stride = 24, .divisor = 0};
    vs.st[1] = (vs_st){.stride = 8, .divisor = 0};
    vka_state_op(&d1, OP_BIND_VSTREAM, &vs);
    assert(d1.dirty == VKA_DF_VIN && d1.pso_dirty == VKA_PF_VIN);
    clear_dirty(&d1);
    vka_state_op(&d1, OP_BIND_VSTREAM, &vs);
    assert(d1.dirty == 0 && d1.pso_dirty == 0);

    // OP_BIND_VBUF & OP_BIND_VBUF1: per-slot vb_dirty precision & identical rebind elision
    clear_dirty(&d1);
    p_bind_vbuf vb = {.first = 0, .n = 4};
    vb.r[0] = (NVNbufferRange){0x10000, 4096};
    vb.r[1] = (NVNbufferRange){0x20000, 4096};
    vb.r[2] = (NVNbufferRange){0x30000, 4096};
    vb.r[3] = (NVNbufferRange){0x40000, 4096};
    vka_state_op(&d1, OP_BIND_VBUF, &vb);
    assert(d1.dirty == VKA_DF_VB && d1.vb_dirty == 0x0fu && d1.pso_dirty == 0);
    // Re-bind all 4 with ONLY slot 2 changed -> vb_dirty MUST be ONLY bit 2!
    clear_dirty(&d1);
    vb.r[2].address = 0x38000;
    vka_state_op(&d1, OP_BIND_VBUF, &vb);
    assert(d1.dirty == VKA_DF_VB && d1.vb_dirty == (1u << 2));
    // Identical re-bind -> zero dirty bits!
    clear_dirty(&d1);
    vka_state_op(&d1, OP_BIND_VBUF, &vb);
    assert(d1.dirty == 0 && d1.vb_dirty == 0);
    // OP_BIND_VBUF1 slot 5
    p_bind_vbuf1 vb1 = {.index = 5, .size = 2048, .addr = 0x50000};
    vka_state_op(&d1, OP_BIND_VBUF1, &vb1);
    assert(d1.dirty == VKA_DF_VB && d1.vb_dirty == (1u << 5));

    // OP_BIND_UBO / OP_BIND_UBO_SMALL: s_ubo stamp only bumps on actual change
    uint64_t u0 = d1.s_ubo[0];
    p_bind_buf ubo = {.stage = 0, .index = 1, .addr = 0x90000, .size = 256};
    vka_state_op(&d1, OP_BIND_UBO, &ubo);
    assert(d1.s_ubo[0] != u0);
    uint64_t u1 = d1.s_ubo[0];
    vka_state_op(&d1, OP_BIND_UBO, &ubo);
    assert(d1.s_ubo[0] == u1);   // identical re-bind keeps s_ubo stable for bind elision!

    // OP_BIND_PROGRAM & OP_SET_TEX_POOL
    clear_dirty(&d1);
    prog_t prog_a = {0};
    p_bind_program bp = {.prog = &prog_a, .stages = 0x3};
    vka_state_op(&d1, OP_BIND_PROGRAM, &bp);
    assert(d1.pso_dirty == VKA_PF_PROG);
    clear_dirty(&d1);
    vka_state_op(&d1, OP_BIND_PROGRAM, &bp);
    assert(d1.pso_dirty == 0);

    clear_dirty(&d1);
    dpool_t dummy_pool = {0};
    p_set_pool sp = {.pool = &dummy_pool};
    vka_state_op(&d1, OP_SET_TEX_POOL, &sp);
    assert(d1.pso_dirty == VKA_PF_TEX);

    // OP_STENCIL, OP_POLY_OFFSET, OP_VIEWPORTS, OP_DEPTH_RANGE, OP_VP_ARRAY,
    // OP_DEPTH_CLAMP, OP_DEPTH_BOUNDS, OP_VP_SWIZZLE, OP_BLEND_COLOR,
    // OP_TF_STATE, OP_PRIM_RESTART, OP_RAST_DISCARD, OP_PATCH_SIZE
    clear_dirty(&d1);
    p_stencil stc = {.face = 1, .which = 2, .ref = 7};
    vka_state_op(&d1, OP_STENCIL, &stc);
    assert(d1.dirty == VKA_DF_STENCIL);

    clear_dirty(&d1);
    p_poly_offset po = {.factor = 1.5f, .units = 2.0f, .clamp = 0.0f};
    vka_state_op(&d1, OP_POLY_OFFSET, &po);
    assert(d1.dirty == VKA_DF_RAST);

    clear_dirty(&d1);
    p_viewports vp = {.first = 0, .n = 1, .origin = 1};
    vp.v[0][0] = 0; vp.v[0][1] = 0; vp.v[0][2] = 1280; vp.v[0][3] = 720;
    vka_state_op(&d1, OP_VIEWPORTS, &vp);
    assert(d1.dirty == VKA_DF_VP);
    clear_dirty(&d1);
    vka_state_op(&d1, OP_VIEWPORTS, &vp);
    assert(d1.dirty == 0);

    clear_dirty(&d1);
    p_depth_range dr = {.n = 0.1f, .f = 0.9f};
    vka_state_op(&d1, OP_DEPTH_RANGE, &dr);
    assert(d1.dirty == VKA_DF_VP);

    clear_dirty(&d1);
    p_vp_array vpa = {.first = 1, .n = 1, .depth = 1};
    vpa.v[0].dr.n = 0.2f; vpa.v[0].dr.f = 0.8f;
    vka_state_op(&d1, OP_VP_ARRAY, &vpa);
    assert(d1.dirty == VKA_DF_VP);
    clear_dirty(&d1);
    vpa.depth = 0;
    vka_state_op(&d1, OP_VP_ARRAY, &vpa);
    assert(d1.dirty == VKA_DF_SC);

    clear_dirty(&d1);
    p_depth_clamp dc = {.on = 1};
    vka_state_op(&d1, OP_DEPTH_CLAMP, &dc);
    assert(d1.pso_dirty == VKA_PF_RAST);

    clear_dirty(&d1);
    p_depth_bounds db = {.on = 1, .lo = 0.2f, .hi = 0.8f};
    vka_state_op(&d1, OP_DEPTH_BOUNDS, &db);
    assert(d1.dirty == VKA_DF_DEPTH);

    clear_dirty(&d1);
    p_vp_swizzle sw = {.first = 0, .n = 1};
    sw.sw[0][0] = 1;
    vka_state_op(&d1, OP_VP_SWIZZLE, &sw);
    assert(d1.dirty == VKA_DF_VP && d1.pso_dirty == VKA_PF_VP_SWZ);

    clear_dirty(&d1);
    p_blend_color bc = {{0.1f, 0.2f, 0.3f, 0.4f}};
    vka_state_op(&d1, OP_BLEND_COLOR, &bc);
    assert(d1.dirty == VKA_DF_BLEND);

    clear_dirty(&d1);
    p_tf_state tf = {.what = 0};
    vka_state_op(&d1, OP_TF_STATE, &tf);
    assert(d1.pso_dirty == VKA_PF_RAST);

    clear_dirty(&d1);
    p_prim_restart pr = {.on = 1, .index = 0xffffu};
    vka_state_op(&d1, OP_PRIM_RESTART, &pr);
    assert(d1.dirty == VKA_DF_TOPO);

    clear_dirty(&d1);
    p_rast_discard rd = {.on = 1};
    vka_state_op(&d1, OP_RAST_DISCARD, &rd);
    assert(d1.dirty == (VKA_DF_RAST | VKA_DF_SC) && d1.pso_dirty == VKA_PF_RAST);

    clear_dirty(&d1);
    p_patch_size pt = {.size = 4};
    vka_state_op(&d1, OP_PATCH_SIZE, &pt);
    assert(d1.pso_dirty == VKA_PF_TOPO);

    return 0;
}
"""


SYNC_AND_BIND_TEST = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vka_dstate_dirty.h"

typedef struct { uint64_t addr, size; } range_t;
typedef struct { uint64_t buf, off, sz; } vk_vb_t;

static uint64_t g_addr_calls;
static uint64_t g_vk_bind_calls;
static uint64_t g_mem_gen = 1, g_sparse_gen = 1;

static int mock_addr_run(uint64_t addr, uint64_t size, uint64_t *buf, uint64_t *off, uint64_t *run) {
    g_addr_calls++;
    if (!addr) return 0;
    *buf = (addr >> 28) + g_mem_gen * 1000ull + g_sparse_gen * 100000ull;
    *off = addr & 0x0fffffffull;
    *run = size ? size : 65536;
    return 1;
}

static void test_dyn_sync_semantics(void) {
    vka_dyn_sync sync;
    vka_dyn_sync_invalidate(&sync);
    int d_a = 1, d_b = 2;
    uint32_t dirty_a = VKA_DF_ALL;

    // First draw after invalidate -> full mask
    uint32_t m = vka_dyn_dirty_mask(&sync, 0, 1, &d_a, 100, dirty_a, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_DYN_MASK);
    // Skipped draw does NOT call commit -> dirty bits MUST remain intact!
    assert(dirty_a == VKA_DF_ALL);
    m = vka_dyn_dirty_mask(&sync, 0, 1, &d_a, 100, dirty_a, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_DYN_MASK);

    // Commit first draw -> consecutive unchanged draw skips ENTIRE DY_SET in one branch (m == 0)
    vka_dyn_sync_commit(&sync, &dirty_a, &d_a, 100, 1, 0, 0, 1, 0, 0, 0, 0, 0);
    assert((dirty_a & VKA_DF_DYN_MASK) == 0);
    // VB/VIN/COLOR_MASK/SAMPLE_LOC dirty bits stay clear of DY_SET mask!
    dirty_a |= VKA_DF_VB | VKA_DF_VIN | VKA_DF_COLOR_MASK | VKA_DF_SAMPLE_LOC;
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, dirty_a, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == 0);

    // Mutate RAST, then SKIP draw (no commit) -> next draw MUST still see VKA_DF_RAST
    dirty_a |= VKA_DF_RAST;
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, dirty_a, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_RAST);
    // Skip draw #2 -> mutate BLEND too -> draw #3 sees BOTH RAST | BLEND!
    dirty_a |= VKA_DF_BLEND;
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, dirty_a, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == (VKA_DF_RAST | VKA_DF_BLEND));
    vka_dyn_sync_commit(&sync, &dirty_a, &d_a, 100, 1, 0, 0, 1, 0, 0, 0, 0, 0);
    assert((dirty_a & VKA_DF_DYN_MASK) == 0);

    // Pass change (rp_gen 1 -> 2) forces full re-apply
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 2, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_DYN_MASK);
    // Queue switch with same address (&d_a) but different dstate_id (100 -> 200) forces full re-apply
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 200, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_DYN_MASK);
    // Local copy (&d_b) with same dstate_id (100) ALSO forces full re-apply
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_b, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_DYN_MASK);
    // g_dyn_filter != 1 forces full re-apply
    m = vka_dyn_dirty_mask(&sync, 1, 0, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_DYN_MASK);

    // Per-draw dynamic overrides
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 1, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0) == VKA_DF_VP);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 1, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0) == VKA_DF_RAST);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 0, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0) == VKA_DF_SC);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 1, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0) == VKA_DF_SC);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 1, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0) == VKA_DF_RAST);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 1, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0) == VKA_DF_DEPTH);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 4, 0, 0, 0, 0, 0, 0, 0) == VKA_DF_TOPO);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 1, 0, 0, 0, 0, 0) == VKA_DF_TOPO);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 1, 0, 0, 0, 0) == (VKA_DF_VP | VKA_DF_SC));
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 1, 0, 0, 0) == VKA_DF_SHADING);
    assert(vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 1) == VKA_DF_SHADING);

    // Mesh draw leaves pending VKA_DF_TOPO for the following vertex draw
    vka_dyn_sync_commit(&sync, &dirty_a, &d_a, 100, 1, 0, 0, 1, 0, 0, 1, 0, 0);
    assert(sync.pending_dirty == VKA_DF_TOPO);
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, ~0u, 3, ~0u, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_TOPO);

    // Multi-part scissor pending bit forces VKA_DF_SC
    vka_dyn_sync_commit(&sync, &dirty_a, &d_a, 100, 1, 0, 0, 1, 0, 0, 0, 0, 0);
    sync.pending_dirty |= VKA_DF_SC;
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_SC);

    // Empty scissor forces VKA_DF_SC so next draw can still early-out
    vka_dyn_sync_commit(&sync, &dirty_a, &d_a, 100, 1, 0, 0, 1, 0, 0, 0, 0, 0);
    sync.sc_empty = 1;
    m = vka_dyn_dirty_mask(&sync, 1, 1, &d_a, 100, 0, 1, 0, 0, 1, 0, 0, 0, 0, 3, 3, 0, 0, 0, 0, 0, 0, 0);
    assert(m == VKA_DF_SC);
}

static void test_vb_spans_exhaustive(void) {
    for (uint32_t mask = 0; mask <= 0xffffu; mask++) {
        vka_vb_span spans[16];
        uint32_t n = vka_vb_spans(mask, spans);
        uint32_t rebuilt = 0;
        for (uint32_t i = 0; i < n; i++) {
            assert(spans[i].count >= 1 && spans[i].first + spans[i].count <= 16);
            if (i > 0) assert(spans[i].first > spans[i - 1].first + spans[i - 1].count);
            for (uint32_t s = spans[i].first; s < spans[i].first + spans[i].count; s++)
                rebuilt |= 1u << s;
        }
        assert(rebuilt == mask);
    }
}

static void test_vb_sliced_equivalence(void) {
    // Compare sliced/memoized binder against full-bind oracle over 10,000 randomized draws
    vka_vb_memo memo;
    vka_vb_memo_reset(&memo);
    int vb_valid = 0;
    vk_vb_t fast_bound[16] = {{0}}, oracle_bound[16] = {{0}};
    range_t queues[2][16] = {{{0}}};
    uint32_t q_vb_dirty[2] = {VKA_VB_DIRTY_ALL, VKA_VB_DIRTY_ALL};
    uint32_t q_dirty[2] = {VKA_DF_VB, VKA_DF_VB};
    uint64_t q_id[2] = {10, 20};
    uint32_t rng = 0x51a7c0deu;
    int q = 0;

    for (int draw = 0; draw < 10000; draw++) {
        rng = rng * 1664525u + 1013904223u;
        uint32_t op = rng % 100;
        if (op < 5) { q ^= 1; }
        else if (op < 8) { g_mem_gen++; }
        else if (op < 10) { g_sparse_gen++; }
        else if (op < 12) { vb_valid = 0; vka_vb_memo_reset(&memo); memset(fast_bound, 0, sizeof fast_bound); }
        else if (op < 55) {
            // Mutate 1..3 slots (sometimes to same address)
            int nmut = 1 + (int)((rng >> 8) % 3);
            for (int k = 0; k < nmut; k++) {
                rng = rng * 1664525u + 1013904223u;
                uint32_t sl = (rng >> 16) & 15u;
                uint64_t na = ((rng >> 20) & 3u) ? (0x10000000ull + ((rng & 0xffu) << 12)) : 0;
                uint64_t ns = na ? (4096ull + ((rng >> 8) & 3u) * 4096ull) : 0;
                if (queues[q][sl].addr != na || queues[q][sl].size != ns) {
                    queues[q][sl] = (range_t){na, ns};
                    q_vb_dirty[q] |= 1u << sl;
                    q_dirty[q] |= VKA_DF_VB;
                }
            }
        }

        // Choose active VS streams (subset of 0..15)
        rng = rng * 1664525u + 1013904223u;
        uint32_t used = (rng & 0x00ffu) | ((rng >> 16) & 0x0f00u);
        if (!used) used = 0x1fu;

        // Fast sliced + memoized bind
        uint32_t need = vka_vb_slots_need(&memo, vb_valid, 1, 0, &queues[q], q_id[q], used, q_vb_dirty[q], g_mem_gen, g_sparse_gen);
        uint32_t changed_mask = 0;
        for (uint32_t m = need; m; m &= m - 1) {
            uint32_t st = (uint32_t)__builtin_ctz(m);
            uint64_t addr = queues[q][st].addr, size = queues[q][st].size;
            if (vb_valid && vka_vb_slot_same(&memo, st, addr, size, 0)) continue;
            vk_vb_t nb = {999, 0, 65536};
            if (addr) mock_addr_run(addr, size, &nb.buf, &nb.off, &nb.sz);
            vka_vb_slot_record(&memo, st, addr, size, 0, 1);
            if (!vb_valid || fast_bound[st].buf != nb.buf || fast_bound[st].off != nb.off || fast_bound[st].sz != nb.sz) {
                fast_bound[st] = nb;
                changed_mask |= 1u << st;
            }
        }
        vka_vb_span spans[16];
        g_vk_bind_calls += vka_vb_spans(changed_mask, spans);
        vka_vb_dirty_consume(&memo, &q_vb_dirty[q], &q_dirty[q], &queues[q], q_id[q], need);
        vb_valid = 1;

        // Oracle full bind: resolve every active stream from scratch
        for (uint32_t m = used; m; m &= m - 1) {
            uint32_t st = (uint32_t)__builtin_ctz(m);
            uint64_t addr = queues[q][st].addr, size = queues[q][st].size;
            vk_vb_t nb = {999, 0, 65536};
            if (addr) { uint64_t saved = g_addr_calls; mock_addr_run(addr, size, &nb.buf, &nb.off, &nb.sz); g_addr_calls = saved; }
            oracle_bound[st] = nb;
            assert(fast_bound[st].buf == oracle_bound[st].buf &&
                   fast_bound[st].off == oracle_bound[st].off &&
                   fast_bound[st].sz == oracle_bound[st].sz);
        }
    }
    // Sanity: fast path did far fewer addr lookups than naive (10000 * ~6 streams = 60,000)
    assert(g_addr_calls < 18000);
}

static void test_ib_memo(void) {
    vka_ib_memo m;
    vka_ib_memo_reset(&m);
    assert(!vka_ib_memo_hit(&m, 0x10000, 1024, 1, 0, 1, 1));
    vka_ib_memo_set(&m, 0x10000, 2048, 1, 0, 1, 1);
    assert(vka_ib_memo_hit(&m, 0x10000, 2048, 1, 0, 1, 1));
    assert(vka_ib_memo_hit(&m, 0x10000, 1024, 1, 0, 1, 1));   // smaller draw in verified range hits!
    assert(!vka_ib_memo_hit(&m, 0x10000, 4096, 1, 0, 1, 1));  // larger draw misses!
    assert(!vka_ib_memo_hit(&m, 0x10000, 1024, 2, 0, 1, 1));  // type changed
    assert(!vka_ib_memo_hit(&m, 0x10000, 1024, 1, 1, 1, 1));  // indirect changed
    assert(!vka_ib_memo_hit(&m, 0x10000, 1024, 1, 0, 2, 1));  // mem_gen bumped!
    assert(!vka_ib_memo_hit(&m, 0x10000, 1024, 1, 0, 1, 2));  // sparse_gen bumped!
    vka_ib_memo_reset(&m);
    assert(!vka_ib_memo_hit(&m, 0x10000, 1024, 1, 0, 1, 1));
}

static void test_pso_fast_and_bind_elision(void) {
    vka_pso_fast_meta pm = {0};
    int d_a = 1, d_b = 2;
    int s0 = 1, s1 = 2, s2 = 3;
    const void *sh[8] = {&s0, &s1, NULL, NULL, NULL, NULL, NULL, NULL};
    uint64_t tu[5] = {0}, ts[5] = {0}, ctu[5] = {0}, cts[5] = {0};
    pm.valid = 1; pm.last_d = &d_a; pm.last_d_id = 42; pm.rp = 7; pm.layout_handle = 0x1234;
    memcpy(pm.sh, sh, sizeof sh); pm.env_gen = 1; pm.vin_u = 0; pm.vin_s = 0;
    pm.mesh = 0; pm.topo_class = 3; pm.depth_zero = 0; pm.gs_fx = 0; pm.has_tex_retype = 0;

    assert(vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x1234, sh, 1, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    // Every single VKA_PF_KEY_MASK bit must cause a miss
    uint32_t pf_bits[] = {VKA_PF_PROG, VKA_PF_BLEND, VKA_PF_COLOR, VKA_PF_MS, VKA_PF_RAST, VKA_PF_TOPO, VKA_PF_VIN, VKA_PF_RT, VKA_PF_VP_SWZ};
    for (size_t i = 0; i < sizeof pf_bits / sizeof *pf_bits; i++)
        assert(!vka_pso_fast_hit(&pm, &d_a, 42, pf_bits[i], 7, 0x1234, sh, 1, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    // Non-dirty changes (RT pass, shader swap, layout, topo, vin_u, depth_zero, gs_fx, tex_u, env_gen, queue switch) must miss!
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 8, 0x1234, sh, 1, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x9999, sh, 1, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    assert(!vka_pso_fast_hit(&pm, &d_b, 42, 0, 7, 0x1234, sh, 1, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    assert(!vka_pso_fast_hit(&pm, &d_a, 43, 0, 7, 0x1234, sh, 1, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x1234, sh, 2, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x1234, sh, 1, 1, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x1234, sh, 1, 0, 0, 0, 2, 0, 0, tu, ts, ctu, cts));
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x1234, sh, 1, 0, 0, 0, 3, 1, 0, tu, ts, ctu, cts));
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x1234, sh, 1, 0, 0, 0, 3, 0, 1, tu, ts, ctu, cts));
    const void *sh2[8] = {&s0, &s2, NULL, NULL, NULL, NULL, NULL, NULL};
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x1234, sh2, 1, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));
    tu[1] = 1ull << 4;
    assert(!vka_pso_fast_hit(&pm, &d_a, 42, 0, 7, 0x1234, sh, 1, 0, 0, 0, 3, 0, 0, tu, ts, ctu, cts));

    // Consecutive-draw bind elision checks
    vka_bind_fast bf = {0};
    uint64_t subo[8] = {10, 11}, sssbo[8] = {20, 21}, stex[8] = {30, 31};
    uint32_t mg3[3] = {0, 0, 0};
    uint8_t spos[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    bf.valid = 1; bf.last_d = &d_a; bf.last_d_id = 42; bf.rp = 7; bf.layout_handle = 0x1234;
    bf.mem_gen = 5; bf.sparse_gen = 6; bf.tex_gen = 9; bf.s_push = 77; bf.stage_mask = 0x3;
    bf.tex_base = 100; bf.samp_base = 200; bf.sh[0] = &s0; bf.sh[1] = &s1;
    bf.s_ubo[0] = 10; bf.s_ubo[1] = 11; bf.s_ssbo[0] = 20; bf.s_ssbo[1] = 21;
    bf.s_tex[0] = 30; bf.s_tex[1] = 31;
    assert(vka_bind_fast_hit(&bf, &d_a, 42, 7, 0x1234, 5, 6, 9, 77, subo, sssbo, stex, sh, 0x3, 100, 200, 0, 0, mg3, 0, 0, 0, 0, spos));
    // Any UBO, SSBO, TEX, push, tex_gen, mem_gen, rp, base_instance, or shader change must miss!
    subo[1] = 12;
    assert(!vka_bind_fast_hit(&bf, &d_a, 42, 7, 0x1234, 5, 6, 9, 77, subo, sssbo, stex, sh, 0x3, 100, 200, 0, 0, mg3, 0, 0, 0, 0, spos));
    subo[1] = 11;
    assert(!vka_bind_fast_hit(&bf, &d_a, 42, 7, 0x1234, 5, 6, 10, 77, subo, sssbo, stex, sh, 0x3, 100, 200, 0, 0, mg3, 0, 0, 0, 0, spos));
    assert(!vka_bind_fast_hit(&bf, &d_a, 42, 7, 0x1234, 6, 6, 9, 77, subo, sssbo, stex, sh, 0x3, 100, 200, 0, 0, mg3, 0, 0, 0, 0, spos));
    assert(!vka_bind_fast_hit(&bf, &d_a, 42, 7, 0x1234, 5, 6, 9, 78, subo, sssbo, stex, sh, 0x3, 100, 200, 0, 0, mg3, 0, 0, 0, 0, spos));
    assert(!vka_bind_fast_hit(&bf, &d_a, 42, 7, 0x1234, 5, 6, 9, 77, subo, sssbo, stex, sh, 0x3, 100, 200, 1, 0, mg3, 0, 0, 0, 0, spos));
    assert(!vka_bind_fast_hit(&bf, &d_a, 42, 8, 0x1234, 5, 6, 9, 77, subo, sssbo, stex, sh, 0x3, 100, 200, 0, 0, mg3, 0, 0, 0, 0, spos));
}

int main(void) {
    test_dyn_sync_semantics();
    test_vb_spans_exhaustive();
    test_vb_sliced_equivalence();
    test_ib_memo();
    test_pso_fast_and_bind_elision();
    return 0;
}
"""


O3_BENCHMARK = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "vka_dstate_dirty.h"
#include "vka_gkey.h"

// Realistic 5,000-draw BotW-like stream:
//   80% same-PSO / unchanged dynamic state (only UBO or IB offset changes)
//   15% VB-only change (1 or 2 slots out of 6 active streams)
//    5% full state change (viewport/scissor/depth/stencil/rast/blend/PSO)
enum { DRAWS = 5000, FRAMES = 200, ACTIVE_VBS = 6, NLC = 1024 };

typedef struct { float x, y, w, h, mn, mx; } vp_t;
typedef struct { int32_t x, y; uint32_t w, h; } sc_t;
typedef struct { uint64_t addr, size; } vbr_t;
typedef struct { uintptr_t lo, hi; uint64_t buf; uint64_t bda; uint32_t head; } seg_view;

typedef struct {
    vp_t vp; sc_t sc;
    uint32_t cull, ff, topo, dt, dw, dc, dbt, stt, dbe, rd, pr, coarse;
    uint32_t sop[8], smask[6];
    float db[3], bc[4], dbb[2], lw;
    vbr_t vbuf[16];
    uint64_t ibuf; uint32_t icount, itype;
    uint32_t blend_en, chmask, poly_mode;
    uint64_t dirty, pso_dirty, vb_dirty;
    uint64_t dstate_id;
    uint64_t sh[8];
} draw_rec;

typedef struct {
    int valid;
    vp_t vp; sc_t sc;
    uint32_t cull, ff, topo, dt, dw, dc, dbt, stt, dbe, rd, pr, coarse;
    uint32_t sop[8], smask[6];
    float db[3], bc[4], dbb[2], lw;
} dy_cache;

typedef struct { uint64_t gen; seg_view s[NLC]; uintptr_t gap[NLC][2]; } lcache_base;
typedef struct { uint64_t gen; seg_view last[2]; uint32_t lru; seg_view s[NLC]; uintptr_t gap[NLC][2]; } lcache_mru;

static _Atomic uint64_t g_sg_gen = 1;
static _Atomic int g_lk_keep = 1;
static seg_view g_segs[4];
static uint64_t g_emitted_hash;

static __attribute__((noinline)) const seg_view *slow_find(uintptr_t a, seg_view *tmp) {
    for (int i = 0; i < 4; i++) if (a >= g_segs[i].lo && a < g_segs[i].hi) { *tmp = g_segs[i]; return tmp; }
    return NULL;
}

static __attribute__((noinline)) int addr_base(lcache_base *c, uint64_t a, uint64_t len, uint64_t *buf, uint64_t *off) {
    uint64_t gen = atomic_load_explicit(&g_sg_gen, memory_order_acquire);
    int keep = atomic_load_explicit(&g_lk_keep, memory_order_relaxed);
    unsigned li = keep ? (unsigned)((uint64_t)(a >> 16) * 0x9E3779B97F4A7C15ull >> 54) : (unsigned)(a >> 16) & (NLC - 1);
    seg_view *e = &c->s[li], tmp;
    const seg_view *g = NULL;
    if (c->gen == gen && a >= e->lo && a < e->hi) g = e;
    else { if (c->gen != gen) { memset(c->s, 0, sizeof c->s); c->gen = gen; } g = slow_find(a, &tmp); if (g) *e = *g; }
    if (g && a + len <= g->hi) { *buf = g->buf; *off = a - g->lo + g->head; return 1; }
    return 0;
}

static __attribute__((noinline)) int addr_mru(lcache_mru *c, uint64_t a, uint64_t len, uint64_t *buf, uint64_t *off) {
    uint64_t gen = atomic_load_explicit(&g_sg_gen, memory_order_acquire);
    const seg_view *g = NULL;
    seg_view tmp;
    if (c->gen == gen) {
        if (a >= c->last[0].lo && a < c->last[0].hi) { g = &c->last[0]; goto done; }
        if (a >= c->last[1].lo && a < c->last[1].hi) { g = &c->last[1]; goto done; }
        int keep = atomic_load_explicit(&g_lk_keep, memory_order_relaxed);
        unsigned li = keep ? (unsigned)((uint64_t)(a >> 16) * 0x9E3779B97F4A7C15ull >> 54) : (unsigned)(a >> 16) & (NLC - 1);
        seg_view *e = &c->s[li];
        if (a >= e->lo && a < e->hi) { c->last[c->lru ^= 1] = *e; g = e; goto done; }
        g = slow_find(a, &tmp);
        if (g) { *e = *g; c->last[c->lru ^= 1] = *g; }
    } else {
        memset(c->last, 0, sizeof c->last); memset(c->s, 0, sizeof c->s); c->gen = gen;
        g = slow_find(a, &tmp);
        if (g) { unsigned li = (unsigned)((uint64_t)(a >> 16) * 0x9E3779B97F4A7C15ull >> 54); c->s[li] = *g; c->last[0] = *g; }
    }
done:
    if (g && a + len <= g->hi) { *buf = g->buf; *off = a - g->lo + g->head; return 1; }
    return 0;
}

#define EMIT(v) do { g_emitted_hash = g_emitted_hash * 1315423911ull ^ (uint64_t)(v); } while (0)
#define B_DY_SET(dy, f, val) do { if (!(dy).valid || memcmp(&(dy).f, &(val), sizeof (dy).f)) { memcpy(&(dy).f, &(val), sizeof (dy).f); EMIT((uint32_t)(sizeof (dy).f)); } } while (0)
#define B_DY_SET1(dy, f, val) do { uint32_t v_ = (val); if (!(dy).valid || (dy).f != v_) { (dy).f = v_; EMIT(v_); } } while (0)

typedef struct { uint64_t sh[8]; uint64_t layout; vka_gkey k; } fk_t;
static _Atomic uint64_t g_last_pso_handle = 0x70001ull;

static __attribute__((noinline)) uint64_t run_baseline_frame(const draw_rec *stream, lcache_base *lc) {
    dy_cache dy = {0};
    uint64_t vb_b[16] = {0}, vb_o[16] = {0}, vb_s[16] = {0};
    uint64_t ib_b = 0, ib_o = 0; uint32_t ib_t = ~0u;
    int vb_valid = 0, ib_valid = 0;
    fk_t last_fk = {0}; int have_fk = 0;
    g_emitted_hash = 0;
    for (int i = 0; i < DRAWS; i++) {
        const draw_rec *r = &stream[i];
        // 1. PSO key build + 352-byte fk compare (baseline)
        vka_gkey k;
        memset(&k, 0, offsetof(vka_gkey, va));
        k.ncolor = 1; k.samples = 1; k.cfmt[0] = 37; k.dfmt = 126;
        k.topo = (uint8_t)r->topo; k.poly_mode = (uint8_t)r->poly_mode;
        k.att[0].mask = (uint8_t)(r->chmask & 0xfu);
        k.att[0].en = (uint8_t)(r->blend_en & 1u);
        fk_t fk;
        size_t flen = offsetof(fk_t, k.va);
        memset(&fk, 0, flen);
        memcpy(fk.sh, r->sh, sizeof fk.sh);
        fk.layout = 0xabcdu;
        memcpy(&fk.k, &k, flen - offsetof(fk_t, k));
        if (!have_fk || memcmp(&fk, &last_fk, flen)) {
            memcpy(&last_fk, &fk, flen); have_fk = 1;
            EMIT(fk.sh[0] ^ fk.k.att[0].en);
        }
        uint64_t p = atomic_load_explicit(&g_last_pso_handle, memory_order_acquire);
        EMIT(p);

        // 2. Full VB bind scan (0..ACTIVE_VBS) + vka_addr on every active slot
        for (uint32_t st = 0; st < ACTIVE_VBS; st++) {
            uint64_t b = 0, o = 0;
            addr_base(lc, r->vbuf[st].addr, r->vbuf[st].size, &b, &o);
            if (!vb_valid || vb_b[st] != b || vb_o[st] != o || vb_s[st] != r->vbuf[st].size) {
                vb_b[st] = b; vb_o[st] = o; vb_s[st] = r->vbuf[st].size;
                EMIT(b ^ o);
            }
        }
        vb_valid = 1;

        // 3. IB vka_addr lookup on every draw
        {
            uint64_t b = 0, o = 0;
            addr_base(lc, r->ibuf, (uint64_t)r->icount * 2u, &b, &o);
            if (!ib_valid || ib_b != b || ib_o != o || ib_t != r->itype) {
                ib_b = b; ib_o = o; ib_t = r->itype; ib_valid = 1;
                EMIT(b ^ o);
            }
        }

        // 4. Full ~25-field DY_SET scan on every draw (exact same group order as Chantier 14)
        B_DY_SET(dy, vp, r->vp);
        B_DY_SET(dy, sc, r->sc);
        B_DY_SET1(dy, cull, r->cull);
        B_DY_SET1(dy, ff, r->ff);
        B_DY_SET1(dy, dbe, r->dbe);
        B_DY_SET(dy, db, r->db);
        B_DY_SET(dy, lw, r->lw);
        B_DY_SET1(dy, topo, r->topo);
        B_DY_SET1(dy, pr, r->pr);
        B_DY_SET1(dy, dt, r->dt);
        B_DY_SET1(dy, dw, r->dw);
        B_DY_SET1(dy, dc, r->dc);
        B_DY_SET1(dy, dbt, r->dbt);
        if (r->dbt) B_DY_SET(dy, dbb, r->dbb);
        B_DY_SET1(dy, stt, r->stt);
        B_DY_SET(dy, sop, r->sop);
        B_DY_SET(dy, smask, r->smask);
        B_DY_SET1(dy, rd, r->rd);
        B_DY_SET(dy, bc, r->bc);
        B_DY_SET1(dy, coarse, r->coarse);
        dy.valid = 1;
    }
    return g_emitted_hash;
}

static __attribute__((noinline)) uint64_t run_chantier14_frame(const draw_rec *stream, lcache_mru *lc) {
    dy_cache dy = {0};
    vka_dyn_sync sync; vka_dyn_sync_invalidate(&sync);
    vka_vb_memo vbm; vka_vb_memo_reset(&vbm);
    vka_ib_memo ibm; vka_ib_memo_reset(&ibm);
    vka_pso_fast_meta pm = {0};
    vka_gkey cached_k = {0};
    uint64_t vb_b[16] = {0}, vb_o[16] = {0}, vb_s[16] = {0};
    uint64_t ib_b = 0, ib_o = 0; uint32_t ib_t = ~0u;
    int vb_valid = 0, ib_valid = 0;
    fk_t last_fk = {0}; int have_fk = 0;
    uint32_t d_dirty = VKA_DF_ALL, d_pso_dirty = VKA_PF_ALL, d_vb_dirty = VKA_VB_DIRTY_ALL;
    uint64_t tu[5] = {0}, ts[5] = {0};
    const uint64_t mg = atomic_load_explicit(&g_sg_gen, memory_order_relaxed);
    g_emitted_hash = 0;

    for (int i = 0; i < DRAWS; i++) {
        const draw_rec *r = &stream[i];
        d_dirty |= (uint32_t)r->dirty;
        d_pso_dirty |= (uint32_t)r->pso_dirty;
        d_vb_dirty |= (uint32_t)r->vb_dirty;

        // 1. PSO fast-hit (skips 284B memset + key build + 352B fk memcmp)
        if (!vka_pso_fast_hit(&pm, stream, r->dstate_id, d_pso_dirty, 1, 0xabcdu,
                              (const void *const *)r->sh, 1, 0, 0, 0, (uint8_t)r->topo, 0, 0,
                              tu, ts, cached_k.tex_u, cached_k.tex_s)) {
            vka_gkey k;
            memset(&k, 0, offsetof(vka_gkey, va));
            k.ncolor = 1; k.samples = 1; k.cfmt[0] = 37; k.dfmt = 126;
            k.topo = (uint8_t)r->topo; k.poly_mode = (uint8_t)r->poly_mode;
            k.att[0].mask = (uint8_t)(r->chmask & 0xfu);
            k.att[0].en = (uint8_t)(r->blend_en & 1u);
            fk_t fk;
            size_t flen = offsetof(fk_t, k.va);
            memset(&fk, 0, flen);
            memcpy(fk.sh, r->sh, sizeof fk.sh);
            fk.layout = 0xabcdu;
            memcpy(&fk.k, &k, flen - offsetof(fk_t, k));
            if (!have_fk || memcmp(&fk, &last_fk, flen)) {
                memcpy(&last_fk, &fk, flen); have_fk = 1;
                EMIT(fk.sh[0] ^ fk.k.att[0].en);
            }
            cached_k = k;
            pm.valid = 1; pm.last_d = stream; pm.last_d_id = r->dstate_id;
            pm.rp = 1; pm.layout_handle = 0xabcdu; memcpy(pm.sh, r->sh, sizeof pm.sh);
            pm.env_gen = 1; pm.topo_class = (uint8_t)r->topo;
            d_pso_dirty = 0;
        }
        uint64_t p = atomic_load_explicit(&g_last_pso_handle, memory_order_acquire);
        EMIT(p);

        // 2. Sliced + memoized VB bind (only changed slots call addr_mru)
        uint32_t need = vka_vb_slots_need(&vbm, vb_valid, 1, 0, stream, r->dstate_id, (1u << ACTIVE_VBS) - 1u, d_vb_dirty, mg, 0);
        for (uint32_t m = need; m; m &= m - 1) {
            uint32_t st = (uint32_t)__builtin_ctz(m);
            if (vb_valid && vka_vb_slot_same(&vbm, st, r->vbuf[st].addr, r->vbuf[st].size, 0)) continue;
            uint64_t b = 0, o = 0;
            addr_mru(lc, r->vbuf[st].addr, r->vbuf[st].size, &b, &o);
            vka_vb_slot_record(&vbm, st, r->vbuf[st].addr, r->vbuf[st].size, 0, 1);
            if (!vb_valid || vb_b[st] != b || vb_o[st] != o || vb_s[st] != r->vbuf[st].size) {
                vb_b[st] = b; vb_o[st] = o; vb_s[st] = r->vbuf[st].size;
                EMIT(b ^ o);
            }
        }
        vka_vb_dirty_consume(&vbm, &d_vb_dirty, &d_dirty, stream, r->dstate_id, need);
        vb_valid = 1;

        // 3. Memoized IB lookup (skips addr_mru when unchanged)
        uint64_t ib_n = (uint64_t)r->icount * 2u;
        if (!(ib_valid && vka_ib_memo_hit(&ibm, r->ibuf, ib_n, r->itype, 0, mg, 0))) {
            uint64_t b = 0, o = 0;
            addr_mru(lc, r->ibuf, ib_n, &b, &o);
            if (!ib_valid || ib_b != b || ib_o != o || ib_t != r->itype) {
                ib_b = b; ib_o = o; ib_t = r->itype; ib_valid = 1;
                EMIT(b ^ o);
            }
            vka_ib_memo_set(&ibm, r->ibuf, ib_n, r->itype, 0, mg, 0);
        }

        // 4. Dirty-mask dynamic state fast path (skip all ~25 checks in 1 branch!)
        uint32_t dm = vka_dyn_dirty_mask(&sync, dy.valid, 1, stream, r->dstate_id, d_dirty, 1,
                                         0, 0, 1, 0, 0, 0, 0, dy.topo, r->topo, dy.pr, r->pr,
                                         0, 0, 0, 0, 0);
        if (dm) {
            if (dm & VKA_DF_VP) B_DY_SET(dy, vp, r->vp);
            if (dm & VKA_DF_SC) B_DY_SET(dy, sc, r->sc);
            if (dm & VKA_DF_RAST) {
                B_DY_SET1(dy, cull, r->cull);
                B_DY_SET1(dy, ff, r->ff);
                B_DY_SET1(dy, dbe, r->dbe);
                B_DY_SET(dy, db, r->db);
                B_DY_SET(dy, lw, r->lw);
            }
            if (dm & VKA_DF_TOPO) {
                B_DY_SET1(dy, topo, r->topo);
                B_DY_SET1(dy, pr, r->pr);
            }
            if (dm & VKA_DF_DEPTH) {
                B_DY_SET1(dy, dt, r->dt);
                B_DY_SET1(dy, dw, r->dw);
                B_DY_SET1(dy, dc, r->dc);
                B_DY_SET1(dy, dbt, r->dbt);
                if (r->dbt) B_DY_SET(dy, dbb, r->dbb);
            }
            if (dm & VKA_DF_STENCIL) {
                B_DY_SET1(dy, stt, r->stt);
                B_DY_SET(dy, sop, r->sop);
                B_DY_SET(dy, smask, r->smask);
            }
            if (dm & (VKA_DF_RAST | VKA_DF_SC)) B_DY_SET1(dy, rd, r->rd);
            if (dm & VKA_DF_BLEND) B_DY_SET(dy, bc, r->bc);
            if (dm & VKA_DF_SHADING) B_DY_SET1(dy, coarse, r->coarse);
            vka_dyn_sync_commit(&sync, &d_dirty, stream, r->dstate_id, 1, 0, 0, 1, 0, 0, 0, 0, 0);
            dy.valid = 1;
        }
    }
    return g_emitted_hash;
}

static uint64_t ns_now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

int main(void) {
    for (int i = 0; i < 4; i++)
        g_segs[i] = (seg_view){0x100000000ull + (uint64_t)i * 0x20000000ull,
                               0x100000000ull + (uint64_t)i * 0x20000000ull + 0x10000000ull,
                               (uint64_t)(i + 1), 0, 0};

    draw_rec *stream = calloc(DRAWS, sizeof *stream);
    assert(stream != NULL);
    draw_rec cur = {
        .vp = {0, 0, 1280, 720, 0, 1}, .sc = {0, 0, 1280, 720},
        .cull = 2, .ff = 1, .topo = 3, .dt = 1, .dw = 1, .dc = 1,
        .smask = {0xff, 0xff, 0xff, 0xff, 0, 0}, .lw = 1.0f,
        .ibuf = g_segs[0].lo + 0x10000ull, .icount = 300, .itype = 1,
        .blend_en = 0, .chmask = 0xffffffffu, .poly_mode = 0, .dstate_id = 1,
        .sh = {0x1111, 0x2222},
    };
    for (int s = 0; s < ACTIVE_VBS; s++)
        cur.vbuf[s] = (vbr_t){g_segs[s & 1].lo + (uint64_t)(s + 1) * 0x100000ull, 65536};

    uint64_t rng = 0xfeedfacecafebeefull;
    for (int i = 0; i < DRAWS; i++) {
        cur.dirty = 0; cur.pso_dirty = 0; cur.vb_dirty = 0;
        if (i == 0) { cur.dirty = VKA_DF_ALL; cur.pso_dirty = VKA_PF_ALL; cur.vb_dirty = VKA_VB_DIRTY_ALL; }
        else {
            unsigned bucket = (unsigned)(i % 100);
            if (bucket < 80) {
                // 80% same-PSO, same dynamic state, same VB/IB (only UBO changes)
            } else if (bucket < 95) {
                // 15% VB-only change (slot 0 across 2048 distinct 64 KiB blocks in pool 0)
                rng = rng * 6364136223846793005ull + 1442695040888963407ull;
                uint64_t blk = (rng >> 32) % 2048u;
                cur.vbuf[0].addr = g_segs[0].lo + blk * 65536ull + (rng & 0xff00ull);
                cur.vb_dirty = 1u; cur.dirty = VKA_DF_VB;
            } else {
                // 5% full state change (cull, depth write, scissor, blend, PSO shader, IB)
                cur.cull ^= 3u;
                cur.dw ^= 1u;
                cur.sc.w = cur.sc.w == 1280 ? 1200 : 1280;
                cur.blend_en ^= 1u;
                cur.sh[1] = (cur.sh[1] == 0x2222) ? 0x3333 : 0x2222;
                rng = rng * 6364136223846793005ull + 1442695040888963407ull;
                cur.ibuf = g_segs[1].lo + ((rng >> 32) % 1024u) * 65536ull;
                cur.dirty = VKA_DF_RAST | VKA_DF_DEPTH | VKA_DF_SC;
                cur.pso_dirty = VKA_PF_COLOR | VKA_PF_PROG;
            }
        }
        stream[i] = cur;
    }

    static lcache_base lcb;
    static lcache_mru lcm;
    // Verify bit-for-bit identical Vulkan command emission across all 5,000 draws
    uint64_t hb = run_baseline_frame(stream, &lcb);
    uint64_t hc = run_chantier14_frame(stream, &lcm);
    assert(hb != 0 && hb == hc);

    // Warmup
    for (int f = 0; f < 10; f++) { run_baseline_frame(stream, &lcb); run_chantier14_frame(stream, &lcm); }

    uint64_t t0 = ns_now(), acc_b = 0;
    for (int f = 0; f < FRAMES; f++) acc_b ^= run_baseline_frame(stream, &lcb);
    uint64_t tb = ns_now() - t0;

    t0 = ns_now(); uint64_t acc_c = 0;
    for (int f = 0; f < FRAMES; f++) acc_c ^= run_chantier14_frame(stream, &lcm);
    uint64_t tc = ns_now() - t0;

    double base_ms = (double)tb / (FRAMES * 1e6);
    double fast_ms = (double)tc / (FRAMES * 1e6);
    double base_ns = (double)tb / ((double)FRAMES * DRAWS);
    double fast_ns = (double)tc / ((double)FRAMES * DRAWS);
    double speedup = (double)tb / (double)tc;
    printf("BENCH_5K_BOTW base_ms=%.4f fast_ms=%.4f base_ns=%.2f fast_ns=%.2f speedup=%.2fx sink=%llu\n",
           base_ms, fast_ms, base_ns, fast_ns, speedup, (unsigned long long)((acc_b ^ acc_c) & 1u));
    // Must achieve a substantial measurable speedup on the 5,000-draw BotW stream
    assert(speedup > 2.5);

    // Also isolate vka_addr 2-pool 2048-block lookup benchmark
    enum { NADDR = 1000000 };
    uint64_t *addrs = malloc(NADDR * sizeof *addrs);
    assert(addrs != NULL);
    for (int i = 0; i < NADDR; i++) {
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        int p = (i % 5 < 3) ? 0 : 1;
        addrs[i] = g_segs[p].lo + ((rng >> 32) % 2048u) * 65536ull + (rng & 0xff00ull);
    }
    memset(&lcb, 0, sizeof lcb); memset(&lcm, 0, sizeof lcm);
    uint64_t b = 0, o = 0, s0 = 0, s1 = 0;
    for (int i = 0; i < NADDR; i++) { addr_base(&lcb, addrs[i], 256, &b, &o); s0 += o; }
    t0 = ns_now();
    for (int i = 0; i < NADDR; i++) { addr_base(&lcb, addrs[i], 256, &b, &o); s0 += o; }
    uint64_t tab = ns_now() - t0;

    for (int i = 0; i < NADDR; i++) { addr_mru(&lcm, addrs[i], 256, &b, &o); s1 += o; }
    t0 = ns_now();
    for (int i = 0; i < NADDR; i++) { addr_mru(&lcm, addrs[i], 256, &b, &o); s1 += o; }
    uint64_t tam = ns_now() - t0;
    assert(s0 == s1);
    printf("BENCH_VKA_ADDR base_ns=%.2f mru_ns=%.2f speedup=%.2fx\n",
           (double)tab / NADDR, (double)tam / NADDR, (double)tab / (double)tam);
    assert((double)tab / (double)tam > 1.5);

    free(addrs);
    free(stream);
    return 0;
}
"""


@unittest.skipUnless(shutil.which("clang"), "needs clang")
class Chantier14(unittest.TestCase):
    def _compile_and_run(self, tmp, name, source, flags):
        cpath = Path(tmp) / f"{name}.c"
        exe = Path(tmp) / name
        cpath.write_text(source)
        subprocess.run(
            ["clang", "-std=gnu11", "-Wall", "-Wextra", "-Werror", *flags,
             "-I", str(VK), "-I", str(GFX / "nvn"), "-I", str(GFX / "nvn/include"),
             str(cpath), "-o", str(exe)],
            check=True,
        )
        return subprocess.check_output([str(exe)], text=True)

    def test_dirty_bits_for_every_state_op(self):
        with tempfile.TemporaryDirectory() as tmp:
            self._compile_and_run(
                tmp, "state_ops", draw_state_ops_source() + STATE_OPS_MAIN,
                ["-O2", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                 "-Wno-missing-field-initializers"],
            )

    def test_sync_vb_ib_pso_and_bind_elision(self):
        with tempfile.TemporaryDirectory() as tmp:
            self._compile_and_run(
                tmp, "sync_bind", SYNC_AND_BIND_TEST,
                ["-O2", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
            )

    def test_o3_microbenchmarks(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = self._compile_and_run(tmp, "bench", O3_BENCHMARK, ["-O3"])
            self.assertIn("BENCH_5K_BOTW", out)
            self.assertIn("BENCH_VKA_ADDR", out)
            print("\n" + out.strip())


if __name__ == "__main__":
    unittest.main()
