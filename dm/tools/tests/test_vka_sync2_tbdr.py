"""Host unit tests for Chantier 4: Vulkan synchronization2 barriers, transfer barrier
coalescing, TBDR load/store op elision, classic render pass stability/defaults, and
present HUD overlay pass merging."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
GFX = REPO / 'dm/gfx'
VK = GFX / 'vk_android'
VK_INC = REPO / 'dm/third_party/vulkan-headers/include'


def compile_run(body, *extra_sources):
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'fixture.c'
        exe = src.with_suffix('')
        src.write_text(body)
        subprocess.run([
            'cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-function', '-Wno-missing-field-initializers',
            '-fsanitize=address,undefined',
            '-I', VK_INC, '-I', VK, '-I', GFX / 'nvn', '-I', GFX / 'nvn/include',
            src, *extra_sources, '-o', exe,
        ], check=True)
        return subprocess.check_output([exe], text=True)


class Sync2AndTbdrTests(unittest.TestCase):
    def test_sync2_barrier_narrowing_and_spec_invariants(self):
        code = r"""
#include <assert.h>
#include <stdio.h>
#include <vulkan/vulkan_core.h>
#define VKA_SYNC2_CORE_ONLY
#include "vka_sync2.inc"

static const VkAccessFlags2 ANY_READ_MASK =
    VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT |
    VK_ACCESS_2_INDEX_READ_BIT |
    VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
    VK_ACCESS_2_UNIFORM_READ_BIT |
    VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT |
    VK_ACCESS_2_SHADER_READ_BIT |
    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT |
    VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
    VK_ACCESS_2_TRANSFER_READ_BIT |
    VK_ACCESS_2_HOST_READ_BIT |
    VK_ACCESS_2_MEMORY_READ_BIT |
    VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT;

static void check_typed(vka_bar2_desc d, int allow_all_to_all) {
    assert(d.emit == 1);
    assert((d.src_ac & ANY_READ_MASK) == 0);   // Vulkan 1.3: never put READ bits in srcAccessMask
    if (!allow_all_to_all) {
        assert(!(d.src_st == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT &&
                 d.dst_st == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT));
    }
}

int main(void) {
    // Transfer -> Graphics (with/without conditional rendering and WAR-only)
    vka_bar2_desc d = vka_bar2_transfer_to_gfx(0, 0);
    check_typed(d, 0);
    assert(d.src_st == VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
    assert(d.src_ac == VK_ACCESS_2_TRANSFER_WRITE_BIT);
    assert((d.dst_st & VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT) != 0);
    assert((d.dst_st & VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT) == 0);
    assert((d.dst_ac & VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT) != 0);

    d = vka_bar2_transfer_to_gfx(1, 0);
    check_typed(d, 0);
    assert((d.dst_st & VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT) != 0);
    assert((d.dst_ac & VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT) != 0);

    d = vka_bar2_transfer_to_gfx(1, 1);
    check_typed(d, 0);
    assert(d.src_ac == 0 && d.dst_ac == 0);

    // Other typed helpers
    check_typed(vka_bar2_transfer_to_compute(0), 0);
    check_typed(vka_bar2_transfer_to_compute(1), 0);
    check_typed(vka_bar2_transfer_to_transfer(0), 0);
    d = vka_bar2_transfer_to_transfer(1);
    check_typed(d, 0);
    assert(d.src_ac == 0 && d.dst_ac == 0);
    check_typed(vka_bar2_transfer_to_all(0), 0);
    check_typed(vka_bar2_gfx_to_transfer(), 0);
    check_typed(vka_bar2_compute_to_gfx(0), 0);
    check_typed(vka_bar2_compute_to_gfx(1), 0);
    check_typed(vka_bar2_compute_to_transfer(), 0);
    check_typed(vka_bar2_compute_to_all(), 0);
    check_typed(vka_bar2_gfx_to_compute(), 0);

    d = vka_bar2_compute_to_compute(0);
    check_typed(d, 0);
    assert((d.dst_st & VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT) == 0);
    d = vka_bar2_compute_to_compute(1);
    check_typed(d, 0);
    assert((d.dst_st & VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT) != 0);
    assert((d.dst_ac & VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT) != 0);

    d = vka_bar2_color_to_sample();
    check_typed(d, 0);
    assert(d.src_st == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
    assert(d.src_ac == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    assert(d.dst_ac == VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    d = vka_bar2_depth_to_sample();
    check_typed(d, 0);
    assert(d.src_st == (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT));
    assert(d.src_ac == VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    assert(d.dst_ac == VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    // Pass-end barrier scoping
    d = vka_bar2_pass_end(0, 0, 0, 0, 0, 0, 0);
    assert(d.emit == 0);   // empty pass: completely elided

    d = vka_bar2_pass_end(0, 0, 0, 0, 1, 1, 1);
    check_typed(d, 0);
    assert(d.src_st == VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT);
    assert(d.src_ac == 0 && d.dst_ac == 0);   // read-only pass: WAR execution dependency only
    assert((d.dst_st & VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT) != 0);
    assert((d.dst_st & VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR) != 0);

    d = vka_bar2_pass_end(1, 0, 0, 0, 1, 0, 0);
    check_typed(d, 0);
    assert(d.src_st == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
    assert(d.src_ac == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    d = vka_bar2_pass_end(0, 1, 0, 0, 1, 0, 0);
    check_typed(d, 0);
    assert(d.src_st == (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT));
    assert(d.src_ac == VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

    d = vka_bar2_pass_end(1, 1, 1, 1, 1, 1, 0);
    check_typed(d, 0);
    assert((d.src_st & VK_PIPELINE_STAGE_2_COPY_BIT) != 0);
    assert((d.src_ac & (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT)) ==
           (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT));

    // Full barrier
    d = vka_bar2_full();
    check_typed(d, 1);
    assert(d.src_st == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT && d.dst_st == VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    assert(d.src_ac == VK_ACCESS_2_MEMORY_WRITE_BIT);

    // Vulkan 1.0 legacy downgrade helpers
    assert(vka_s2_to_st1(VK_PIPELINE_STAGE_2_NONE, 0) == VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
    assert(vka_s2_to_st1(VK_PIPELINE_STAGE_2_NONE, 1) == VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    assert(vka_s2_to_st1(VK_PIPELINE_STAGE_2_COPY_BIT, 0) == VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(vka_s2_to_st1(VK_PIPELINE_STAGE_2_BLIT_BIT, 1) == VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(vka_s2_to_st1(VK_PIPELINE_STAGE_2_CLEAR_BIT, 0) == VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(vka_s2_to_ac1(VK_ACCESS_2_SHADER_SAMPLED_READ_BIT) == VK_ACCESS_SHADER_READ_BIT);
    assert(vka_s2_to_ac1(VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT) == VK_ACCESS_SHADER_WRITE_BIT);
    puts("ok");
}
"""
        self.assertEqual(compile_run(code).strip(), 'ok')

    def test_transfer_coalescing_and_hazard_flushing(self):
        code = r"""
#include <assert.h>
#include <stdio.h>
#include <vulkan/vulkan_core.h>
#define VKA_SYNC2_CORE_ONLY
#include "vka_sync2.inc"

int main(void) {
    vka_xfer_state s = {0};

    // 1. Disjoint buffer copies/fills coalesce with zero barriers
    for (uint64_t i = 0; i < 10; i++) {
        uint64_t lo = i * 64, hi = lo + 64;
        assert(!vka_xfer_conflict_buf_read(&s, 1, lo, hi));
        vka_xfer_add_buf_read(&s, 1, lo, hi);
        assert(!vka_xfer_conflict_buf_write(&s, 2, lo, hi));
        vka_xfer_add_buf_write(&s, 2, lo, hi);
    }
    assert(s.nr == 10 && s.nw == 10 && s.t2t_flushes == 0);

    // 2. RAW hazard on buffer 2 triggers transfer_to_transfer with TRANSFER_WRITE
    assert(vka_xfer_conflict_buf_read(&s, 2, 100, 140));
    vka_bar2_desc b = vka_xfer_take_t2t(&s);
    assert(b.emit == 1 && b.src_st == VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT && b.dst_st == VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
    assert(b.src_ac == VK_ACCESS_2_TRANSFER_WRITE_BIT && b.dst_ac == (VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT));
    assert(s.nw == 0 && s.nr == 0 && s.t2t_flushes == 1);
    assert((s.owed_w & (VKA_DOM_GFX | VKA_DOM_COMPUTE)) == (VKA_DOM_GFX | VKA_DOM_COMPUTE));
    assert((s.owed_w & VKA_DOM_TRANSFER) == 0);

    // 3. Pure WAR hazard on buffer 3 (read then overlapping write) emits zero-access execution barrier
    vka_xfer_reset(&s);
    vka_xfer_add_buf_read(&s, 3, 0, 128);
    assert(!vka_xfer_conflict_buf_read(&s, 3, 0, 128));    // RAR is NOT a hazard
    assert(!vka_xfer_conflict_buf_write(&s, 3, 128, 256)); // adjacent non-overlapping is NOT a hazard
    assert(vka_xfer_conflict_buf_write(&s, 3, 64, 192));   // overlapping write IS WAR
    b = vka_xfer_take_t2t(&s);
    assert(b.emit == 1 && b.src_ac == 0 && b.dst_ac == 0);

    // 4. Image coalescing and RAW/WAW/WAR hazards
    vka_xfer_reset(&s);
    vka_xfer_add_img_read(&s, 100);
    vka_xfer_add_img_write(&s, 200);
    assert(!vka_xfer_conflict_img_read(&s, 100));   // RAR ok
    assert(!vka_xfer_conflict_img_write(&s, 300));  // disjoint ok
    assert(vka_xfer_conflict_img_read(&s, 200));    // RAW
    assert(vka_xfer_conflict_img_write(&s, 200));   // WAW
    assert(vka_xfer_conflict_img_write(&s, 100));   // WAR

    // 5. Cross-domain owed visibility tracking: GFX flush leaves COMPUTE & TRANSFER owed
    vka_xfer_reset(&s);
    vka_xfer_add_buf_write(&s, 5, 0, 256);
    b = vka_xfer_take_consume(&s, VKA_DOM_GFX, 1);
    assert(b.emit == 1 && b.src_ac == VK_ACCESS_2_TRANSFER_WRITE_BIT);
    assert((b.dst_st & VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT) != 0);
    assert((b.dst_st & VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT) != 0);
    // Second GFX consumer emits NOTHING
    b = vka_xfer_take_consume(&s, VKA_DOM_GFX, 1);
    assert(b.emit == 0);
    // Subsequent COMPUTE consumer STILL gets transfer_to_compute!
    b = vka_xfer_take_consume(&s, VKA_DOM_COMPUTE, 1);
    assert(b.emit == 1 && (b.dst_st & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) != 0);
    assert(b.src_ac == VK_ACCESS_2_TRANSFER_WRITE_BIT);
    // Second COMPUTE consumer emits NOTHING
    b = vka_xfer_take_consume(&s, VKA_DOM_COMPUTE, 1);
    assert(b.emit == 0);
    // Subsequent transfer sees owed_w & VKA_DOM_TRANSFER and flushes once
    assert(vka_xfer_conflict_buf_read(&s, 99, 0, 16));
    b = vka_xfer_take_t2t(&s);
    assert(b.emit == 1 && s.owed_w == 0);

    // 6. Capacity overflow forces conservative flush
    vka_xfer_reset(&s);
    for (uint64_t i = 0; i < VKA_XFER_BUF_CAP; i++) {
        assert(!vka_xfer_conflict_buf_write(&s, 10 + i, 0, 16));
        vka_xfer_add_buf_write(&s, 10 + i, 0, 16);
    }
    assert(vka_xfer_conflict_buf_write(&s, 999, 0, 16));

    // 7. Full barrier resets everything including owed masks
    vka_xfer_reset(&s);
    assert(vka_xfer_take_consume(&s, VKA_DOM_ALL, 1).emit == 0);
    puts("ok");
}
"""
        self.assertEqual(compile_run(code).strip(), 'ok')

    def test_tbdr_ds_scan_and_classic_rp_key(self):
        draw = (VK / 'vka_draw.c').read_text()
        exec_src = (VK / 'vka_exec.c').read_text()
        vka_h = (VK / 'vka.h').read_text()

        # Extract production rpkey, fbatt, fb_att, and rp_ds_scan verbatim
        rpkey_line = next(l for l in draw.splitlines() if l.startswith('typedef struct { VkFormat cf[8];'))
        fbatt_line = next(l for l in draw.splitlines() if l.startswith('typedef struct { VkImageCreateFlags fl;'))
        fb_att_start = draw.index('static fbatt fb_att(')
        fb_att_end = draw.index('static void bcrt_flush(', fb_att_start)
        fb_att_fn = draw[fb_att_start:fb_att_end]

        dsh_enum = next(l for l in vka_h.splitlines() if 'VKA_DSH_VALID' in l)
        scan_start = exec_src.index('static unsigned rp_ds_scan(')
        scan_end = exec_src.index('#include "vka_accel.inc"', scan_start)
        rp_ds_scan_fn = exec_src[scan_start:scan_end]

        code = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#include "vka_fmtlist.h"
#include "vka_lateblend.h"
#include "vka_rplist.h"
#include "vka_bind.h"
""" + dsh_enum + "\n" + rpkey_line + r"""
_Static_assert(sizeof(rpkey) <= VKRL_KEYMAX, "rpkey must fit VKRL_KEYMAX");

static struct { int store_op_none, load_op_none, depth_bounds; } V = {1, 1, 1};
typedef struct { struct { VkFormat vk; } f; VkImageCreateFlags cflags; VkImageUsageFlags usage; uint32_t w, h, nvf; VkFormat vf[6]; } vka_img;
static VkFormatFeatureFlags mock_feats;
static VkFormatFeatureFlags rp_fmt_feats(VkFormat f) { (void)f; return mock_feats; }
""" + fbatt_line + "\n" + fb_att_fn + r"""
typedef struct {
    ds_st ds;
    uint32_t st_wmask[2];
    p_depth_bounds dbnd;
    int rast_discard;
} vka_dstate;
static int vka_rt_same(const p_set_rt *a, int ha, const p_set_rt *b, int hb) {
    return ha == hb && a->depth == b->depth && a->n == b->n;
}
""" + rp_ds_scan_fn + r"""
typedef struct { op_hdr h; uint8_t body[128]; } pkt;
static uint8_t *emit(uint8_t *p, uint32_t op, const void *body, uint32_t bsz) {
    op_hdr h = {op, 8 + bsz};
    memcpy(p, &h, 8);
    if (bsz) memcpy(p + 8, body, bsz);
    return p + 8 + bsz;
}

int main(void) {
    // 1. fb_att: strips STORAGE_BIT when format lacks STORAGE_IMAGE_BIT (even if view == im->f.vk)
    vka_img im = {.f = {VK_FORMAT_R8G8B8A8_SRGB}, .cflags = VK_IMAGE_CREATE_EXTENDED_USAGE_BIT,
                  .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
                  .w = 1280, .h = 720, .nvf = 1, .vf = {VK_FORMAT_R8G8B8A8_UNORM}};
    mock_feats = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    fbatt a = fb_att(&im, 0, 1, VK_FORMAT_R8G8B8A8_SRGB);
    assert((a.u & VK_IMAGE_USAGE_STORAGE_BIT) == 0);
    assert(a.nvf == 2 && a.vf[0] == VK_FORMAT_R8G8B8A8_UNORM && a.vf[1] == VK_FORMAT_R8G8B8A8_SRGB);

    // Keeps STORAGE_BIT when view format supports STORAGE_IMAGE_BIT (even if view != im->f.vk)
    mock_feats |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    a = fb_att(&im, 1, 2, VK_FORMAT_R8G8B8A8_UNORM);
    assert((a.u & VK_IMAGE_USAGE_STORAGE_BIT) != 0);
    assert(a.w == 640 && a.h == 360 && a.nl == 2 && a.nvf == 1 && a.vf[0] == VK_FORMAT_R8G8B8A8_UNORM);

    // 2. rp_ds_scan lookahead tests
    tex_t dtex = {0}, dtex2 = {0};
    p_set_rt rt = {.n = 1, .depth = &dtex}, rt_other = {.n = 1, .depth = &dtex2};
    vka_dstate d = {0};
    uint8_t buf[2048];
    uint8_t *p;

    // 2a. Read-only depth (dt=1, dw=0, st=0) -> VALID | D_READ, no D_WRITE (STORE_OP_NONE)
    d.ds = (ds_st){.dt = 1, .dw = 0, .st = 0};
    p = buf;
    p = emit(p, OP_DRAW, &(uint64_t){0}, 8);
    p = emit(p, OP_DRAW_IDX, &(uint64_t){0}, 8);
    p = emit(p, OP_END, NULL, 0);
    unsigned f = rp_ds_scan(buf, &d, &rt, 1);
    assert(f == (VKA_DSH_VALID | VKA_DSH_D_READ));

    // 2b. Unused depth/stencil (dt=0, st=0) -> VALID only (LOAD_OP_NONE + STORE_OP_NONE)
    d.ds = (ds_st){0};
    f = rp_ds_scan(buf, &d, &rt, 1);
    assert(f == VKA_DSH_VALID);

    // 2c. State change mid-pass enabling depth write -> D_READ | D_WRITE
    d.ds = (ds_st){.dt = 1, .dw = 0};
    p_bind_state bs = {.kind = 5};
    ds_st dw_st = {.dt = 1, .dw = 1};
    memcpy(bs.bytes, &dw_st, sizeof dw_st);
    p = buf;
    p = emit(p, OP_DRAW, &(uint64_t){0}, 8);
    p = emit(p, OP_BIND_STATE, &bs, sizeof bs);
    p = emit(p, OP_DRAW, &(uint64_t){0}, 8);
    p = emit(p, OP_END, NULL, 0);
    f = rp_ds_scan(buf, &d, &rt, 1);
    assert(f == (VKA_DSH_VALID | VKA_DSH_D_READ | VKA_DSH_D_WRITE));

    // 2d. Stencil test with wmask=0 (read-only stencil -> S_READ, no S_WRITE)
    d.ds = (ds_st){.st = 1, .zpass_f = 3};   // REPLACE, but wmask == 0
    d.st_wmask[0] = d.st_wmask[1] = 0;
    p = buf;
    p = emit(p, OP_DRAW, &(uint64_t){0}, 8);
    p = emit(p, OP_SET_RT, &rt_other, sizeof rt_other);
    f = rp_ds_scan(buf, &d, &rt, 1);
    assert(f == (VKA_DSH_VALID | VKA_DSH_S_READ));

    // 2e. Stencil wmask raised via OP_STENCIL mid-pass -> S_READ | S_WRITE
    p_stencil st_op = {.which = 1, .face = 3, .mask = 0xff};
    p = buf;
    p = emit(p, OP_DRAW, &(uint64_t){0}, 8);
    p = emit(p, OP_STENCIL, &st_op, sizeof st_op);
    p = emit(p, OP_DRAW, &(uint64_t){0}, 8);
    p = emit(p, OP_DISPATCH, &(uint64_t){0}, 8);
    f = rp_ds_scan(buf, &d, &rt, 1);
    assert(f == (VKA_DSH_VALID | VKA_DSH_S_READ | VKA_DSH_S_WRITE));

    // 2f. OP_CALL aborts lookahead conservatively -> returns 0
    d.ds = (ds_st){.dt = 1, .dw = 0};
    p = buf;
    p = emit(p, OP_DRAW, &(uint64_t){0}, 8);
    p = emit(p, OP_CALL, &(uint64_t){0}, 8);
    f = rp_ds_scan(buf, &d, &rt, 1);
    assert(f == 0);

    // 2g. OP_CLEAR_DS inside pass marks depth/stencil written
    d.ds = (ds_st){0};
    p_clear_ds cds = {.depth_mask = 1, .stencil_mask = 0};
    p = buf;
    p = emit(p, OP_DRAW, &(uint64_t){0}, 8);
    p = emit(p, OP_CLEAR_DS, &cds, sizeof cds);
    p = emit(p, OP_END, NULL, 0);
    f = rp_ds_scan(buf, &d, &rt, 1);
    assert(f == (VKA_DSH_VALID | VKA_DSH_D_WRITE));

    // 3. Per-attachment clear folding & shadowed partial-clear compaction (exact logic from rp_begin)
    {
        typedef struct { int ci; uint32_t asp; VkRect2D rc; } sim_c;
        VkRect2D area = {{0, 0}, {1280, 720}};
        // Partial clear on color 0, then full-area clear on color 0 (shadows partial!), plus partial clear on color 1 (kept!)
        sim_c pc[3] = {
            {0, VK_IMAGE_ASPECT_COLOR_BIT, {{10, 10}, {100, 100}}},
            {0, VK_IMAGE_ASPECT_COLOR_BIT, {{0, 0}, {1280, 720}}},
            {1, VK_IMAGE_ASPECT_COLOR_BIT, {{20, 20}, {50, 50}}},
        };
        sim_c *late[8]; uint32_t late_asp[8]; int nlate = 0;
        VkAttachmentLoadOp ca_op[2] = {VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD};
        for (int k = 0; k < 3; k++) {
            int covers = pc[k].rc.offset.x == area.offset.x && pc[k].rc.offset.y == area.offset.y &&
                         pc[k].rc.extent.width == area.extent.width && pc[k].rc.extent.height == area.extent.height;
            if (covers) {
                for (int j = 0; j < nlate; j++) if (late[j]->ci == pc[k].ci) late_asp[j] = 0;
                ca_op[pc[k].ci] = VK_ATTACHMENT_LOAD_OP_CLEAR;
            } else {
                late[nlate] = &pc[k]; late_asp[nlate++] = pc[k].asp;
            }
        }
        int wj = 0; for (int j = 0; j < nlate; j++) if (late_asp[j]) { late[wj] = late[j]; late_asp[wj++] = late_asp[j]; }
        nlate = wj;
        assert(ca_op[0] == VK_ATTACHMENT_LOAD_OP_CLEAR && ca_op[1] == VK_ATTACHMENT_LOAD_OP_LOAD);
        assert(nlate == 1 && late[0]->ci == 1);
    }

    puts("ok");
}
"""
        self.assertEqual(compile_run(code).strip(), 'ok')

    def test_classic_rp_auto_defaults_and_driver_id_gating(self):
        code = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "vka_auto.h"

static int has_classic(const vka_auto_in *in) {
    vka_auto_rule r[32];
    int n = vka_auto_rules(in, r, 32);
    for (int i = 0; i < n; i++)
        if (!strcmp(r[i].key, "DM_VK_CLASSIC_RP")) {
            assert(!strcmp(r[i].val, "1"));
            return 1;
        }
    return 0;
}

int main(void) {
    vka_auto_in q_yes  = {.driver_id = VKA_DRV_QCOM, .imageless = 1};
    vka_auto_in q_no   = {.driver_id = VKA_DRV_QCOM, .imageless = 0};
    vka_auto_in turnip = {.driver_id = VKA_DRV_TURNIP, .imageless = 1};
    vka_auto_in radv   = {.driver_id = VKA_DRV_RADV, .imageless = 1};
    vka_auto_in other  = {.driver_id = 0, .imageless = 1};
    assert(has_classic(&q_yes) == 1);
    assert(has_classic(&q_no) == 0);
    assert(has_classic(&turnip) == 0);
    assert(has_classic(&radv) == 0);
    assert(has_classic(&other) == 0);
    puts("ok");
}
"""
        self.assertEqual(compile_run(code).strip(), 'ok')
        draw = (VK / 'vka_draw.c').read_text()
        crp = draw[draw.index('int vka_classic_rp('):draw.index('typedef struct { VkFormat cf[8];')]
        self.assertIn('VK_DRIVER_ID_QUALCOMM_PROPRIETARY', crp)
        self.assertNotIn('deviceName', crp)
        self.assertNotIn('driverName', crp)
        # Verify classic RP failure skips draw cleanly instead of falling back to vkCmdBeginRendering
        rp_block = draw[draw.index('VkFramebuffer fb = rp ? fb_obtain(&fk)'):draw.index('vk.vkCmdBeginRenderPass(g_cb')]
        self.assertIn('if (!fb)', rp_block)
        self.assertIn('return 0;', rp_block)

    def test_present_overlay_merge_and_barrier_elimination(self):
        pres = (VK / 'vka_present.c').read_text()
        # No PRESENT_SRC_KHR -> COLOR_ATTACHMENT_OPTIMAL round-trip anywhere in vka_present.c
        self.assertNotRegex(pres, r'VK_IMAGE_LAYOUT_PRESENT_SRC_KHR\s*,\s*VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL')
        # Overlay is emitted directly inside all 4 present render passes before vkCmdEndRendering
        for fn in ('static int rot_copy(', 'static int fsr_copy(', 'static int scale_copy('):
            a = pres.index(fn)
            b = pres.index('\n}\n', a)
            body = pres[a:b]
            self.assertIn('ovl_emit(cb, ovl);', body, f'{fn} must merge ovl_emit inside render pass')
            self.assertNotIn('vka_barrier(', body, f'{fn} must not emit blanket ALL_COMMANDS barrier')
            self.assertNotIn('vka_img_barrier(', body, f'{fn} must use narrow vka_img_bar2')
        # fsr_copy merges into BOTH EASU-direct and RCAS passes
        fsr_body = pres[pres.index('static int fsr_copy('):pres.index('\n}\n', pres.index('static int fsr_copy('))]
        self.assertEqual(fsr_body.count('ovl_emit(cb, ovl);'), 2)
        # Blit fallback transitions directly TRANSFER_DST_OPTIMAL -> COLOR_ATTACHMENT_OPTIMAL (no PRESENT_SRC detour)
        aft = pres[pres.index('static void ovl_draw_after_transfer('):pres.index('\n}\n', pres.index('static void ovl_draw_after_transfer('))]
        self.assertIn('VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL', aft)
        self.assertIn('VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR', aft)
        # present_one uses targeted sync2 barriers, never blanket vka_barrier / vka_img_barrier
        p_one = pres[pres.index('static int present_one('):pres.index('\n}\n', pres.index('static int present_one('))]
        self.assertNotIn('vka_barrier(', p_one)
        self.assertNotIn('vka_img_barrier(', p_one)
        self.assertIn('ovl_prepare(cb, k, idx, &ovl);', p_one)
        self.assertIn('ovl_draw_after_transfer(cb, idx, &ovl);', p_one)

    def test_extensions_and_sub_begin_dedup(self):
        dev = (VK / 'vka_dev.c').read_text()
        for ext in (
            'VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME',
            'VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME',
            'VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME',
            'VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME',
            'VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME',
            'VK_QCOM_TILE_PROPERTIES_EXTENSION_NAME',
        ):
            self.assertIn(ext, dev)
        for field in ('V.sync2', 'V.store_op_none', 'V.load_op_none', 'V.feedback_loop',
                      'V.unused_att', 'V.unified_layout', 'V.tile_props'):
            self.assertIn(field, dev)

        exec_src = (VK / 'vka_exec.c').read_text()
        sub = exec_src[exec_src.index('void vka_rp_sub_begin('):exec_src.index('vka_draw_sub_begin(')]
        self.assertIn('vka_gbar_work_seq()', sub)
        self.assertIn('vka_gbar_tail_full()', sub)
        self.assertNotIn('vka_barrier(', sub)


if __name__ == '__main__':
    unittest.main()
