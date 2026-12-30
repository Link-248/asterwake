"""Unit tests for Chantier 11: TBDR pass chunking, cross-target lazy clear folding,
interleaved compute-ahead pass hoisting, and targeted ub_flush transfer barriers."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
DM = REPO / "dm"
VK = DM / "gfx/vk_android"


def extract_function(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for i in range(brace, len(source)):
        c = source[i]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return source[start:i + 1] + "\n"
    raise AssertionError(f"unterminated function {signature}")


def run_c_test(code: str, extra_flags=()):
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "test.c"
        exe = Path(td) / "test"
        src.write_text(code)
        cmd = [
            "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-function", "-Wno-unused-parameter", "-Wno-missing-field-initializers",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-I", str(VK),
            "-I", str(DM / "tools/tests/vka_replay"),
            "-I", str(DM / "gfx/nvn"),
            "-I", str(DM / "gfx/nvn/include"),
            "-I", str(DM / "third_party/vulkan-headers/include"),
            *extra_flags,
            str(src), "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


def find_android_ndk_clang():
    roots = []
    for var in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "NDK_HOME"):
        if os.environ.get(var):
            roots.append(Path(os.environ[var]))
    for base in (
        Path("/opt/homebrew/share/android-commandlinetools/ndk"),
        Path("/usr/local/share/android-commandlinetools/ndk"),
        Path.home() / "Library/Android/sdk/ndk",
        Path.home() / "Android/Sdk/ndk",
    ):
        if base.is_dir():
            roots.extend(sorted(base.iterdir(), reverse=True))
    for root in roots:
        for cc in sorted(root.glob("toolchains/llvm/prebuilt/*/bin/aarch64-linux-android33-clang")):
            if cc.is_file():
                return cc
    return None


class TestChantier11(unittest.TestCase):
    def test_tbdr_footprint_and_chunking(self):
        draw = (VK / "vka_draw.c").read_text()
        footprint_fn = extract_function(draw, "uint64_t vka_rp_footprint_bytes(void)")
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "vka_chunk.h"

typedef struct { struct { uint32_t bpb; } f; } vka_img;
static struct {
    int on;
    VkRect2D area;
    uint32_t layers, samples, ncolor;
    VkFormat cf[8], df, sf;
    vka_img *target[9];
} R;
""" + footprint_fn + r"""
int main(void) {
    // Closed pass: footprint is 0
    assert(vka_rp_footprint_bytes() == 0);

    // 5-MRT 1600x900 G-buffer + D32F: 2x RGBA8 (4B) + 2x RGBA16F (8B) + 1x R11G11B10 (4B) + D32F (4B) = 32 B/px
    vka_img c0 = {{4}}, c1 = {{4}}, c2 = {{8}}, c3 = {{8}}, c4 = {{4}}, d0 = {{4}};
    R = (typeof(R)){
        .on = 1,
        .area = {{0, 0}, {1600, 900}},
        .layers = 1, .samples = 1, .ncolor = 5,
        .cf = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT,
               VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32},
        .df = VK_FORMAT_D32_SFLOAT,
        .target = {&c0, &c1, &c2, &c3, &c4, NULL, NULL, NULL, &d0},
    };
    uint64_t gbuf = vka_rp_footprint_bytes();
    assert(gbuf == 1600ull * 900ull * 32ull); // 46,080,000 bytes (~43.95 MiB)

    // Busy GPU never mid-pass splits even a small pass; idle GPU respects DM_VK_CHUNK_PASS_MB=16
    assert(!vkchunk_pass_ok(600, 600, 0, gbuf, 16));
    assert(!vkchunk_pass_ok(600, 600, 1, gbuf, 16));
    assert(!vkchunk_pass_ok(600, 600, 0, 4ull << 20, 16));
    assert(vkchunk_pass_ok(600, 600, 1, 4ull << 20, 16));
    assert(vkchunk_pass_ok(600, 600, 1, 16ull << 20, 16));
    assert(!vkchunk_pass_ok(600, 600, 1, (16ull << 20) + 1, 16));
    // DM_VK_CHUNK_PASS_MB=0 disables byte cap, still requires idle GPU
    assert(vkchunk_pass_ok(600, 600, 1, gbuf, 0));
    assert(!vkchunk_pass_ok(600, 600, 0, gbuf, 0));

    // Detached color slot (cf[i] == VK_FORMAT_UNDEFINED) is excluded; layers & samples multiply footprint
    R.cf[2] = VK_FORMAT_UNDEFINED;
    R.layers = 6;
    R.samples = 2;
    assert(vka_rp_footprint_bytes() == 1600ull * 900ull * 6ull * 2ull * 24ull);

    // 6400x6400 single RGBA8 ink map (~163.8 MB) is blocked by default 16 MiB cap
    R = (typeof(R)){
        .on = 1, .area = {{0, 0}, {6400, 6400}}, .layers = 1, .samples = 1, .ncolor = 1,
        .cf = {VK_FORMAT_R8G8B8A8_UNORM}, .target = {&c0},
    };
    assert(vka_rp_footprint_bytes() == 6400ull * 6400ull * 4ull);
    assert(!vkchunk_pass_fits(vka_rp_footprint_bytes(), 16));
    printf("tbdr_chunking ok\n");
    return 0;
}
"""
        run_c_test(code)

    def test_cross_target_lazy_clear_folding(self):
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "vka_bind.h"

typedef struct { VkFormat vk, view; uint8_t kind; } vka_fmt;
typedef struct { uint64_t size; } nvn_texlayout;
typedef struct vka_img {
    uint64_t serial;
    const uint8_t *mem;
    nvn_texlayout L;
    VkImage img;
    vka_fmt f;
    VkImageUsageFlags usage;
    uint8_t block_writer;
    int refs, holds;
} vka_img;
typedef struct { uint64_t serial; const uint8_t *mem; nvn_texlayout L; } tex_t;
typedef struct { int n; const tex_t *color[8]; const tex_t *depth; } p_set_rt;
typedef struct {
    int ci; vka_img *im; VkFormat fmt; VkImageAspectFlags asp;
    uint32_t lv, l0, nl; VkRect2D rc; int whole;
    VkClearValue out, in; VkFormat view_fmt;
} vka_pclear;

static int g_env_clear_fold = 1;
static int VKA_ENV(const char *k, int def) { (void)k; return g_env_clear_fold; }

static VkCommandBuffer g_cb = (VkCommandBuffer)(uintptr_t)0x1;
static struct { int n; vka_pclear c[16]; } PC;
static int pc_flushes, outside_clears;
static VkImage outside_imgs[64];
static VkImageAspectFlags outside_asps[64];
static VkClearValue outside_vals[64];

static void vka_clear_outside(const vka_pclear *c) {
    assert(outside_clears < 64);
    outside_imgs[outside_clears] = c->im->img;
    outside_asps[outside_clears] = c->asp;
    outside_vals[outside_clears] = c->out;
    outside_clears++;
}
static void pc_flush(void) {
    pc_flushes++;
    for (int i = 0; i < PC.n; i++) vka_clear_outside(&PC.c[i]);
    PC.n = 0;
}
static vka_img *vka_tex_ref(vka_img *im) { im->refs++; im->holds++; return im; }
static void vka_block_unref(vka_img *im) { assert(im->refs > 0 && im->holds > 0); im->refs--; im->holds--; }

static vka_img *g_live_by_serial[64];
static vka_img *vka_tex_live(uint64_t serial) { return serial < 64 ? g_live_by_serial[serial] : NULL; }

typedef struct { vka_img *im; uint64_t lo, hi; int is_buf; uint32_t elems; } mock_tid;
static mock_tid g_tids[64];
static int vka_tex_id_is_buffer(int id) { return id > 0 && id < 64 && g_tids[id].is_buf; }
static int vka_tex_id_buffer(int id, uint64_t *a, uint32_t *el, int *fm) {
    if (!vka_tex_id_is_buffer(id)) return 0;
    *a = g_tids[id].lo; *el = g_tids[id].elems; *fm = 0;
    return 1;
}
static vka_img *vka_tex_id_live(int id, uint64_t *lo, uint64_t *hi) {
    if (lo) *lo = 0; if (hi) *hi = 0;
    if (id <= 0 || id >= 64) return NULL;
    if (lo) *lo = g_tids[id].lo;
    if (hi) *hi = g_tids[id].hi;
    return g_tids[id].im;
}

#define VKA_CLEAR_FOLD_STANDALONE 1
#include "vka_clear_fold.inc"

static uint8_t mem_pool[32][4096];

static vka_img make_img(uint64_t serial, VkFormat fmt, int is_ds, int mem_idx) {
    return (vka_img){
        .serial = serial,
        .mem = mem_idx >= 0 ? mem_pool[mem_idx] : NULL,
        .L = {mem_idx >= 0 ? 4096 : 0},
        .img = (VkImage)(uintptr_t)(0x1000 + serial),
        .f = {fmt, fmt, (uint8_t)(is_ds ? 3 : 0)},
        .usage = is_ds ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .refs = 1, .holds = 0,
    };
}

static vka_pclear color_clear(vka_img *im, int ci, VkFormat vfmt, float r, uint32_t w, uint32_t h) {
    VkClearValue v = {.color = {.float32 = {r, 0.0f, 0.0f, 1.0f}}};
    return (vka_pclear){
        .ci = ci, .im = im, .fmt = im->f.vk, .asp = VK_IMAGE_ASPECT_COLOR_BIT,
        .lv = 0, .l0 = 0, .nl = 1, .rc = {{0, 0}, {w, h}}, .whole = 1,
        .out = v, .in = v, .view_fmt = vfmt,
    };
}

static vka_pclear ds_clear(vka_img *im, VkImageAspectFlags asp, float d, uint32_t s, uint32_t w, uint32_t h) {
    VkClearValue v = {.depthStencil = {d, s}};
    return (vka_pclear){
        .ci = -1, .im = im, .fmt = im->f.vk, .asp = asp,
        .lv = 0, .l0 = 0, .nl = 1, .rc = {{0, 0}, {w, h}}, .whole = 1,
        .out = v, .in = v, .view_fmt = im->f.vk,
    };
}

int main(void) {
    // 1. 4-color + depth separate clears fold cleanly into 5-MRT LOAD_OP_CLEAR
    vka_img c[4], d;
    for (int i = 0; i < 4; i++) {
        c[i] = make_img((uint64_t)(i + 1), VK_FORMAT_R8G8B8A8_UNORM, 0, i);
        g_live_by_serial[i + 1] = &c[i];
        vka_pclear cl = color_clear(&c[i], 0, VK_FORMAT_R8G8B8A8_UNORM, 0.25f * (float)(i + 1), 1600, 900);
        assert(pcf_add(&cl) == 1);
        assert(c[i].refs == 2 && c[i].holds == 1);
    }
    d = make_img(5, VK_FORMAT_D24_UNORM_S8_UINT, 1, 4);
    g_live_by_serial[5] = &d;
    vka_pclear dcl = ds_clear(&d, VK_IMAGE_ASPECT_DEPTH_BIT, 1.0f, 0, 1600, 900);
    vka_pclear scl = ds_clear(&d, VK_IMAGE_ASPECT_STENCIL_BIT, 0.0f, 0x55, 1600, 900);
    assert(pcf_add(&dcl) == 1);
    assert(pcf_add(&scl) == 1); // merges into same DS slot!
    assert(g_pcf_n == 5 && outside_clears == 0);
    assert(d.refs == 2 && d.holds == 1);

    // Check pcf_touches_rt and pcf_has_depth
    tex_t tc[4], td = {5, mem_pool[4], {4096}};
    for (int i = 0; i < 4; i++) tc[i] = (tex_t){(uint64_t)(i + 1), mem_pool[i], {4096}};
    p_set_rt rt = {.n = 4, .color = {&tc[0], &tc[1], &tc[2], &tc[3]}, .depth = &td};
    assert(pcf_touches_rt(&rt, 1) == 1);
    assert(pcf_has_depth(&d) == 1);

    // Overwrite dedup on c[1]
    vka_pclear c1_new = color_clear(&c[1], 0, VK_FORMAT_R8G8B8A8_UNORM, 0.9f, 1600, 900);
    assert(pcf_add(&c1_new) == 1);
    assert(g_pcf_n == 5 && c[1].refs == 2 && c[1].holds == 1);

    // Consume all 5 into LOAD_OP_CLEAR
    for (int i = 0; i < 4; i++) {
        VkClearValue out = {0};
        assert(pcf_consume_color(&c[i], 0, 0, 1, VK_FORMAT_R8G8B8A8_UNORM, 1600, 900, 1600, 900, 1, &out) == 1);
        float want = i == 1 ? 0.9f : 0.25f * (float)(i + 1);
        assert(out.color.float32[0] == want);
        assert(c[i].refs == 1 && c[i].holds == 0);
    }
    int gd = 0, gs = 0; VkClearDepthStencilValue dv = {0};
    pcf_consume_ds(&d, 0, 0, 1, 1600, 900, 1600, 900, 1, 1, 1, &gd, &gs, &dv);
    assert(gd == 1 && gs == 1 && dv.depth == 1.0f && dv.stencil == 0x55);
    assert(g_pcf_n == 0 && outside_clears == 0 && d.refs == 1 && d.holds == 0);

    // 2. Sampling hazard flushes cleared image before draw
    vka_pclear ca = color_clear(&c[0], 0, VK_FORMAT_R8G8B8A8_UNORM, 0.5f, 1600, 900);
    assert(pcf_add(&ca) == 1);
    g_tids[10] = (mock_tid){.im = &c[0], .lo = (uintptr_t)mem_pool[0], .hi = (uintptr_t)mem_pool[0] + 4096};
    vka_res sample_r = {.what = VKA_R_TEX, .tid = 10};
    assert(pcf_flush_stage_hazards(&sample_r, 1, 0, 0) == 0);
    assert(g_pcf_n == 0 && outside_clears == 1 && outside_imgs[0] == c[0].img);
    assert(c[0].refs == 1 && c[0].holds == 0);

    // 3. Memory-alias texture (different VkImage sharing same guest memory) flushes cleared image
    assert(pcf_add(&ca) == 1);
    g_tids[11] = (mock_tid){.im = NULL, .lo = (uintptr_t)mem_pool[0] + 128, .hi = (uintptr_t)mem_pool[0] + 256};
    vka_res alias_r = {.what = VKA_R_TEX, .tid = 11};
    assert(pcf_flush_stage_hazards(&alias_r, 1, 0, 0) == 0);
    assert(g_pcf_n == 0 && outside_clears == 2);

    // 4. Buffer-texture memory alias flushes cleared image
    assert(pcf_add(&ca) == 1);
    g_tids[12] = (mock_tid){.lo = (uintptr_t)mem_pool[0], .is_buf = 1, .elems = 16};
    vka_res tbuf_r = {.what = VKA_R_TEX, .tid = 12};
    assert(pcf_flush_stage_hazards(&tbuf_r, 1, 0, 0) == 0);
    assert(g_pcf_n == 0 && outside_clears == 3);

    // 5. Bindless pool: when rp_open==1 signals pass end (1); when rp_open==0 defers to rp_begin (0)
    assert(pcf_add(&ca) == 1);
    assert(pcf_flush_stage_hazards(NULL, 0, 1, 0) == 0 && g_pcf_n == 1);
    assert(pcf_flush_stage_hazards(NULL, 0, 1, 1) == 1);
    pcf_flush_all();
    assert(g_pcf_n == 0 && outside_clears == 4);

    // 6. sRGB / view format mismatch refuses consume and flushes remaining before pass begin
    vka_pclear csrgb = color_clear(&c[0], 0, VK_FORMAT_R8G8B8A8_SRGB, 0.5f, 1600, 900);
    assert(pcf_add(&csrgb) == 1);
    VkClearValue dummy = {0};
    assert(pcf_consume_color(&c[0], 0, 0, 1, VK_FORMAT_R8G8B8A8_UNORM, 1600, 900, 1600, 900, 1, &dummy) == 0);
    assert(g_pcf_n == 1);
    vka_img *fb[1] = {&c[0]};
    pcf_flush_pass_remaining(fb, 1);
    assert(g_pcf_n == 0 && outside_clears == 5);

    // 7. Partial DS consume: depth consumed, unattached stencil stays and flushes before pass
    assert(pcf_add(&dcl) == 1 && pcf_add(&scl) == 1);
    pcf_consume_ds(&d, 0, 0, 1, 1600, 900, 1600, 900, 1, 1, 0, &gd, &gs, &dv);
    assert(gd == 1 && gs == 0 && g_pcf_n == 1 && g_pcf[0].c.asp == VK_IMAGE_ASPECT_STENCIL_BIT);
    vka_img *dfb[1] = {&d};
    pcf_flush_pass_remaining(dfb, 1);
    assert(g_pcf_n == 0 && outside_clears == 6 && outside_asps[5] == VK_IMAGE_ASPECT_STENCIL_BIT);

    // 8. Partial clear, block_writer, RGB9E5, and DM_VK_CLEAR_FOLD=0 are rejected
    vka_pclear partial = ca; partial.whole = 0;
    assert(pcf_add(&partial) == 0);
    vka_img bw = make_img(20, VK_FORMAT_R8G8B8A8_UNORM, 0, 10); bw.block_writer = 1;
    vka_pclear bw_cl = color_clear(&bw, 0, VK_FORMAT_R8G8B8A8_UNORM, 0.0f, 64, 64);
    assert(pcf_add(&bw_cl) == 0);
    vka_img e5 = make_img(21, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 0, 11);
    vka_pclear e5_cl = color_clear(&e5, 0, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 0.0f, 64, 64);
    assert(pcf_add(&e5_cl) == 0);
    g_env_clear_fold = 0;
    assert(pcf_add(&ca) == 0);
    g_env_clear_fold = 1;

    // 9. Capacity eviction (17th distinct image flushes oldest in FIFO order, no OOB under ASan)
    vka_img many[PCF_MAX + 2];
    int before_flushes = outside_clears;
    for (int i = 0; i < PCF_MAX + 2; i++) {
        many[i] = make_img((uint64_t)(30 + i), VK_FORMAT_R8G8B8A8_UNORM, 0, -1);
        vka_pclear mcl = color_clear(&many[i], 0, VK_FORMAT_R8G8B8A8_UNORM, 0.1f, 256, 256);
        assert(pcf_add(&mcl) == 1);
    }
    assert(g_pcf_n == PCF_MAX && outside_clears == before_flushes + 2);
    assert(outside_imgs[before_flushes] == many[0].img);
    assert(outside_imgs[before_flushes + 1] == many[1].img);
    assert(many[0].refs == 1 && many[1].refs == 1);

    // 10. Drop all releases all refs cleanly without flushing
    int flushes_before_drop = outside_clears;
    pcf_drop_all();
    assert(g_pcf_n == 0 && outside_clears == flushes_before_drop);
    for (int i = 0; i < PCF_MAX + 2; i++) assert(many[i].refs == 1 && many[i].holds == 0);

    printf("clear_folding ok\n");
    return 0;
}
"""
        run_c_test(code)

    def test_interleaved_compute_ahead_hoisting(self):
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#include "vka_bind.h"

typedef struct vka_img {
    uint64_t serial; const uint8_t *mem; nvn_texlayout L; VkImage img;
} vka_img;
typedef struct {
    vka_bstate b;
    const prog_t *bst[VKA_NSTAGE], *cprog;
    int inited, tf_on, rast_discard;
    NVNbufferRange vbuf[16];
} vka_dstate;

enum { VKA_CSPA_MAX_OPS = 512, VKA_CSPA_MAX_HOIST = 16, VKA_CSPA_MAX_RANGES = 256, VKA_CSPA_MAX_UB = 64, VKA_CSPA_MAX_IMGS = 64 };
typedef struct { uint64_t lo, hi; } vka_cspa_range;
typedef struct {
    VkImage fb_vk[9]; int nfb_vk;
    vka_cspa_range fb_mem[9]; int nfb_mem;
    vka_cspa_range draw_rd[VKA_CSPA_MAX_RANGES]; int ndraw_rd;
    vka_cspa_range ub_wr[VKA_CSPA_MAX_UB]; int nub_wr;
    VkImage draw_vk[VKA_CSPA_MAX_IMGS]; int ndraw_vk;
    vka_cspa_range draw_imem[VKA_CSPA_MAX_IMGS]; int ndraw_imem;
    int draw_img_ovf;
    int (*sparse_alias)(uint64_t lo, uint64_t hi);
} vka_cspa_ctx;

// Mock programs describing read/write behavior of draws and dispatches in our command streams
typedef struct {
    int is_compute;
    int writes_mem;          // draw writes SSBO/image
    uint64_t rd_addr, rd_sz; // buffer read by draw/dispatch
    uint64_t wr_addr, wr_sz; // buffer written by dispatch
    VkImage tex_vk;          // texture read by dispatch
} mock_prog;

static int vka_pass_keep(void) { return 1; }
static int vka_rt_same(const p_set_rt *a, int ha, const p_set_rt *b, int hb) {
    if (!ha || !hb) return !ha && !hb;
    return a->n == b->n && a->color[0] == b->color[0] && a->depth == b->depth;
}
static vka_img g_rt_im[2];
static vka_img *vka_tex_live(uint64_t serial) {
    if (serial == 1) return &g_rt_im[0];
    if (serial == 2) return &g_rt_im[1];
    return NULL;
}
static void vka_draw_words(vka_bstate *b, const p_draw *dw, const p_draw_idx *di) { (void)b; (void)dw; (void)di; }
static int vka_state_op(vka_dstate *d, uint32_t op, const void *a) {
    if (op == OP_BIND_PROGRAM) {
        const p_bind_program *b = a;
        if (b->stages & 0x20) d->cprog = b->prog;
        for (int st = 0; st < VKA_NSTAGE; st++) if (st != 5 && (b->stages >> st & 1)) d->bst[st] = b->prog;
        return 1;
    }
    if (op == OP_BIND_UBO) {
        const p_bind_buf *b = a;
        d->b.ubo[b->stage][b->index] = (vka_range){b->addr, b->size};
        return 1;
    }
    return 1;
}

static int mock_hit(const vka_cspa_range *arr, int n, uint64_t lo, uint64_t hi) {
    for (int i = 0; i < n; i++) if (arr[i].lo < hi && lo < arr[i].hi) return 1;
    return 0;
}
static int mock_add(vka_cspa_range *arr, int *n, int cap, uint64_t a, uint64_t sz) {
    if (!sz) return 1;
    if (*n >= cap) return 0;
    arr[(*n)++] = (vka_cspa_range){a, a + sz};
    return 1;
}

static int vka_cs_ahead_draw(const vka_dstate *d, const p_draw *dw, const p_draw_idx *di, vka_cspa_ctx *ctx) {
    (void)dw; (void)di;
    const mock_prog *mp = (const mock_prog *)d->bst[0];
    if (!mp || mp->writes_mem) return 0;
    if (mp->rd_sz && !mock_add(ctx->draw_rd, &ctx->ndraw_rd, VKA_CSPA_MAX_RANGES, mp->rd_addr, mp->rd_sz)) return 0;
    if (d->b.ubo[0][0].size && !mock_add(ctx->draw_rd, &ctx->ndraw_rd, VKA_CSPA_MAX_RANGES, d->b.ubo[0][0].addr, d->b.ubo[0][0].size)) return 0;
    return 1;
}
static int vka_cs_ahead_dispatch(const vka_dstate *d, const p_dispatch *dp, const vka_cspa_ctx *ctx) {
    if (dp->ind || dp->x <= 0 || dp->y <= 0 || dp->z <= 0) return 0;
    const mock_prog *mp = (const mock_prog *)d->cprog;
    if (!mp || !mp->is_compute) return 0;
    if (mp->tex_vk) {
        for (int k = 0; k < ctx->nfb_vk; k++) if (ctx->fb_vk[k] == mp->tex_vk) return 0;
    }
    uint64_t ubo_lo = d->b.ubo[5][0].addr, ubo_sz = d->b.ubo[5][0].size;
    if (ubo_sz && (mock_hit(ctx->fb_mem, ctx->nfb_mem, ubo_lo, ubo_lo + ubo_sz) ||
                   mock_hit(ctx->ub_wr, ctx->nub_wr, ubo_lo, ubo_lo + ubo_sz)))
        return 0;
    if (mp->rd_sz && (mock_hit(ctx->fb_mem, ctx->nfb_mem, mp->rd_addr, mp->rd_addr + mp->rd_sz) ||
                      mock_hit(ctx->ub_wr, ctx->nub_wr, mp->rd_addr, mp->rd_addr + mp->rd_sz)))
        return 0;
    if (mp->wr_sz) {
        if (mock_hit(ctx->fb_mem, ctx->nfb_mem, mp->wr_addr, mp->wr_addr + mp->wr_sz)) return 0;
        if (mock_hit(ctx->ub_wr, ctx->nub_wr, mp->wr_addr, mp->wr_addr + mp->wr_sz)) return 0;
        if (mock_hit(ctx->draw_rd, ctx->ndraw_rd, mp->wr_addr, mp->wr_addr + mp->wr_sz)) return 0;
        if (ctx->sparse_alias && ctx->sparse_alias(mp->wr_addr, mp->wr_addr + mp->wr_sz)) return 0;
    }
    return 1;
}

static int hoisted_n, bar_c2c, bar_c2g;
static const prog_t *hoisted_progs[16];
static uint64_t hoisted_ubo[16];
static int hoisted_gx[16];
static void vka_dispatch_hoisted(vka_dstate *d, const p_dispatch *dp) {
    assert(hoisted_n < 16);
    hoisted_progs[hoisted_n] = d->cprog;
    hoisted_ubo[hoisted_n] = d->b.ubo[5][0].addr;
    hoisted_gx[hoisted_n] = dp->x;
    hoisted_n++;
}
static void vka_cs_ahead_barrier(int between) {
    if (between) bar_c2c++; else bar_c2g++;
}

#define VKA_CSPA_STANDALONE 1
#include "vka_cs_pass_ahead.inc"

// Tiny command-stream builder (8-byte aligned records, matching hle_nvn.c rec())
typedef struct { _Alignas(8) uint8_t buf[8192]; size_t off; } cmd_builder;
static uint8_t *emit(cmd_builder *b, uint32_t op, const void *payload, size_t plen) {
    uint8_t *at = b->buf + b->off;
    size_t sz = (8 + plen + 7) & ~(size_t)7;
    op_hdr h = {op, (uint32_t)sz};
    memcpy(at, &h, 8);
    if (plen) memcpy(at + 8, payload, plen);
    b->off += sz;
    return at;
}
static void reset_log(void) { hoisted_n = bar_c2c = bar_c2g = 0; cspa_reset(); }

int main(void) {
    static uint8_t rt_mem0[4096], rt_mem1[4096];
    g_rt_im[0] = (vka_img){.serial = 1, .mem = rt_mem0, .L = {4096}, .img = (VkImage)(uintptr_t)0xAA01};
    g_rt_im[1] = (vka_img){.serial = 2, .mem = rt_mem1, .L = {4096}, .img = (VkImage)(uintptr_t)0xAA02};
    tex_t tc0 = {.serial = 1, .mem = rt_mem0, .L = {4096}};
    tex_t td0 = {.serial = 2, .mem = rt_mem1, .L = {4096}};
    tex_t tc_other = {.serial = 99};
    p_set_rt rt_main = {.n = 1, .color = {&tc0}, .depth = &td0};
    p_set_rt rt_other = {.n = 1, .color = {&tc_other}};

    mock_prog gfx_ro    = {.is_compute = 0, .writes_mem = 0, .rd_addr = 0x10000, .rd_sz = 0x1000};
    mock_prog gfx_rd_x  = {.is_compute = 0, .writes_mem = 0, .rd_addr = 0x30000, .rd_sz = 0x1000};
    mock_prog gfx_wr    = {.is_compute = 0, .writes_mem = 1};
    mock_prog cs_ok1    = {.is_compute = 1, .rd_addr = 0x20000, .rd_sz = 0x400, .wr_addr = 0x30000, .wr_sz = 0x1000};
    mock_prog cs_ok2    = {.is_compute = 1, .rd_addr = 0x30000, .rd_sz = 0x400, .wr_addr = 0x40000, .wr_sz = 0x1000};
    mock_prog cs_rd_rt  = {.is_compute = 1, .tex_vk = g_rt_im[0].img, .wr_addr = 0x50000, .wr_sz = 0x1000};
    mock_prog cs_war    = {.is_compute = 1, .wr_addr = 0x10400, .wr_sz = 0x200}; // overlaps gfx_ro.rd_addr
    mock_prog cs_wr_x   = {.is_compute = 1, .wr_addr = 0x30000, .wr_sz = 0x1000};

    vka_dstate d0 = {0};
    d0.bst[0] = (const prog_t *)&gfx_ro;
    p_draw dw = {.prim = 4, .count = 3, .instances = 1};
    int32_t bar_bits = 1;

    // 1. Positive case: 2 independent interleaved VFX dispatches hoisted ahead of pass, skipped inside pass
    {
        reset_log();
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        p_bind_program bp1 = {.prog = (const prog_t *)&cs_ok1, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp1, sizeof bp1);
        p_bind_buf ub1 = {.stage = 5, .index = 0, .addr = 0x80000, .size = 0x100};
        emit(&cb, OP_BIND_UBO, &ub1, sizeof ub1);
        p_dispatch dp1 = {.x = 1, .y = 1, .z = 1};
        uint8_t *p_dp1 = emit(&cb, OP_DISPATCH, &dp1, sizeof dp1);
        emit(&cb, OP_BARRIER, &bar_bits, sizeof bar_bits);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        p_bind_program bp2 = {.prog = (const prog_t *)&cs_ok2, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp2, sizeof bp2);
        p_bind_buf ub2 = {.stage = 5, .index = 0, .addr = 0x90000, .size = 0x100};
        emit(&cb, OP_BIND_UBO, &ub2, sizeof ub2);
        p_dispatch dp2 = {.x = 2, .y = 1, .z = 1};
        uint8_t *p_dp2 = emit(&cb, OP_DISPATCH, &dp2, sizeof dp2);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_SET_RT, &rt_other, sizeof rt_other);
        emit(&cb, OP_END, NULL, 0);

        int n = cspa_try_hoist(cb.buf, &d0, &rt_main, 1, NULL);
        assert(n == 2 && hoisted_n == 2 && bar_c2c == 1 && bar_c2g == 1);
        assert(hoisted_progs[0] == (const prog_t *)&cs_ok1 && hoisted_ubo[0] == 0x80000 && hoisted_gx[0] == 1);
        assert(hoisted_progs[1] == (const prog_t *)&cs_ok2 && hoisted_ubo[1] == 0x90000 && hoisted_gx[1] == 2);
        assert(cspa_take_skip(p_dp1) == 1 && cspa_take_skip(p_dp1) == 0);
        assert(cspa_take_skip(p_dp2) == 1 && cspa_take_skip(p_dp2) == 0);
        assert(g_cspa_nskip == 0);
    }

    // 2. Trailing dispatch with NO draw after it in same pass: NOT hoisted
    {
        reset_log();
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        p_bind_program bp1 = {.prog = (const prog_t *)&cs_ok1, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp1, sizeof bp1);
        p_dispatch dp1 = {.x = 1, .y = 1, .z = 1};
        emit(&cb, OP_DISPATCH, &dp1, sizeof dp1);
        emit(&cb, OP_SET_RT, &rt_other, sizeof rt_other);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_END, NULL, 0);
        assert(cspa_try_hoist(cb.buf, &d0, &rt_main, 1, NULL) == 0 && hoisted_n == 0);
    }

    // 3. Dispatch reading a pass attachment: NOT hoisted
    {
        reset_log();
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        p_bind_program bp = {.prog = (const prog_t *)&cs_rd_rt, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp, sizeof bp);
        p_dispatch dp = {.x = 1, .y = 1, .z = 1};
        emit(&cb, OP_DISPATCH, &dp, sizeof dp);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_END, NULL, 0);
        assert(cspa_try_hoist(cb.buf, &d0, &rt_main, 1, NULL) == 0 && hoisted_n == 0);
    }

    // 4. Dispatch writing buffer read by earlier draw (WAR): NOT hoisted
    {
        reset_log();
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        p_bind_program bp = {.prog = (const prog_t *)&cs_war, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp, sizeof bp);
        p_dispatch dp = {.x = 1, .y = 1, .z = 1};
        emit(&cb, OP_DISPATCH, &dp, sizeof dp);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_END, NULL, 0);
        assert(cspa_try_hoist(cb.buf, &d0, &rt_main, 1, NULL) == 0 && hoisted_n == 0);
    }

    // 5. Dispatch reading UBO modified by mid-pass OP_UPDATE_UB (RAW): NOT hoisted
    {
        reset_log();
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        uint64_t ub_hdr[3] = {0x80000, 16, 0};
        emit(&cb, OP_UPDATE_UB, ub_hdr, sizeof ub_hdr);
        p_bind_program bp = {.prog = (const prog_t *)&cs_ok1, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp, sizeof bp);
        p_bind_buf ub = {.stage = 5, .index = 0, .addr = 0x80000, .size = 0x100};
        emit(&cb, OP_BIND_UBO, &ub, sizeof ub);
        p_dispatch dp = {.x = 1, .y = 1, .z = 1};
        emit(&cb, OP_DISPATCH, &dp, sizeof dp);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_END, NULL, 0);
        assert(cspa_try_hoist(cb.buf, &d0, &rt_main, 1, NULL) == 0 && hoisted_n == 0);
    }

    // 6. Dispatch after a memory-writing draw: NOT hoisted
    {
        reset_log();
        vka_dstate dw_st = d0;
        dw_st.bst[0] = (const prog_t *)&gfx_wr;
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        p_bind_program bp = {.prog = (const prog_t *)&cs_ok1, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp, sizeof bp);
        p_dispatch dp = {.x = 1, .y = 1, .z = 1};
        emit(&cb, OP_DISPATCH, &dp, sizeof dp);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_END, NULL, 0);
        assert(cspa_try_hoist(cb.buf, &dw_st, &rt_main, 1, NULL) == 0 && hoisted_n == 0);
    }

    // 7. Indirect dispatch: NOT hoisted
    {
        reset_log();
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        p_bind_program bp = {.prog = (const prog_t *)&cs_ok1, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp, sizeof bp);
        p_dispatch dp = {.x = 1, .y = 1, .z = 1, .ind = 0x60000};
        emit(&cb, OP_DISPATCH, &dp, sizeof dp);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_END, NULL, 0);
        assert(cspa_try_hoist(cb.buf, &d0, &rt_main, 1, NULL) == 0 && hoisted_n == 0);
    }

    // 8. OP_CALL bails cleanly (dispatch behind OP_CALL NOT hoisted)
    {
        reset_log();
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        uint64_t target = 0xdeadbeef;
        emit(&cb, OP_CALL, &target, sizeof target);
        p_bind_program bp = {.prog = (const prog_t *)&cs_ok1, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp, sizeof bp);
        p_dispatch dp = {.x = 1, .y = 1, .z = 1};
        emit(&cb, OP_DISPATCH, &dp, sizeof dp);
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_END, NULL, 0);
        assert(cspa_try_hoist(cb.buf, &d0, &rt_main, 1, NULL) == 0 && hoisted_n == 0);
    }

    // 9. Dispatch1 writes X -> Draw2 reads X -> Dispatch2 overwrites X: Dispatch1 hoisted, Dispatch2 NOT hoisted!
    {
        reset_log();
        cmd_builder cb = {0};
        emit(&cb, OP_DRAW, &dw, sizeof dw); // Draw1 reads 0x10000
        p_bind_program bp1 = {.prog = (const prog_t *)&cs_ok1, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp1, sizeof bp1);
        p_dispatch dp1 = {.x = 1, .y = 1, .z = 1};
        uint8_t *p_dp1 = emit(&cb, OP_DISPATCH, &dp1, sizeof dp1); // writes X=0x30000
        p_bind_program bpg = {.prog = (const prog_t *)&gfx_rd_x, .stages = 0x01};
        emit(&cb, OP_BIND_PROGRAM, &bpg, sizeof bpg);
        emit(&cb, OP_DRAW, &dw, sizeof dw); // Draw2 reads X=0x30000
        p_bind_program bp2 = {.prog = (const prog_t *)&cs_wr_x, .stages = 0x20};
        emit(&cb, OP_BIND_PROGRAM, &bp2, sizeof bp2);
        p_dispatch dp2 = {.x = 3, .y = 1, .z = 1};
        uint8_t *p_dp2 = emit(&cb, OP_DISPATCH, &dp2, sizeof dp2); // overwrites X=0x30000 -> WAR with Draw2!
        emit(&cb, OP_DRAW, &dw, sizeof dw);
        emit(&cb, OP_END, NULL, 0);

        int n = cspa_try_hoist(cb.buf, &d0, &rt_main, 1, NULL);
        assert(n == 1 && hoisted_n == 1 && hoisted_progs[0] == (const prog_t *)&cs_ok1);
        assert(cspa_take_skip(p_dp1) == 1 && cspa_take_skip(p_dp2) == 0);
    }

    printf("compute_ahead ok\n");
    return 0;
}
"""
        run_c_test(code)

    def test_ub_transfer_barrier_targeted(self):
        draw = (VK / "vka_draw.c").read_text()
        fn = extract_function(draw, "static void ub_transfer_barrier(VkCommandBuffer cb, int transfer_only)")
        code = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

static struct { int geom, tess, mesh, task; } V;
static int vka_gp_active, gp_marks;
static void vka_gp_mark(VkCommandBuffer cb, const char *file, int line) {
    (void)cb; (void)file; (void)line;
    gp_marks++;
}

static int nbar;
static VkPipelineStageFlags last_src, last_dst;
static VkAccessFlags last_sa, last_da;
static void VKAPI_CALL rec_bar(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags d,
                               VkDependencyFlags df, uint32_t nm, const VkMemoryBarrier *mb,
                               uint32_t nb, const VkBufferMemoryBarrier *bb,
                               uint32_t ni, const VkImageMemoryBarrier *ib) {
    (void)cb; (void)df; (void)nb; (void)bb; (void)ni; (void)ib;
    assert(nm == 1 && mb != NULL);
    nbar++; last_src = s; last_dst = d; last_sa = mb->srcAccessMask; last_da = mb->dstAccessMask;
}
static struct { PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier; } vk = {rec_bar};
""" + fn + r"""
int main(void) {
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x1;

    // 1. Minimal device (no geom/tess/mesh/task), profiler off
    ub_transfer_barrier(cb, 0);
    assert(nbar == 1 && gp_marks == 0);
    assert(last_src == VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(last_sa == VK_ACCESS_TRANSFER_WRITE_BIT);
    assert((last_dst & VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT) == 0);
    assert((last_dst & VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT) == 0);
    assert((last_dst & VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT) == 0);
    assert((last_dst & VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) == 0);
    assert((last_dst & VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT) == 0);
    assert((last_dst & VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT) == 0);
    assert((last_dst & VK_PIPELINE_STAGE_VERTEX_SHADER_BIT) != 0);
    assert((last_dst & VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) != 0);
    assert((last_dst & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) != 0);
    assert((last_dst & VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) != 0);
    assert((last_dst & VK_PIPELINE_STAGE_VERTEX_INPUT_BIT) != 0);
    assert((last_da & VK_ACCESS_UNIFORM_READ_BIT) != 0);
    assert((last_da & VK_ACCESS_SHADER_READ_BIT) != 0);
    assert((last_da & VK_ACCESS_INDIRECT_COMMAND_READ_BIT) != 0);

    // 2. Device with geom+tess+mesh+task enabled + profiler active
    V.geom = V.tess = V.mesh = V.task = 1;
    vka_gp_active = 1;
    ub_transfer_barrier(cb, 0);
    assert(nbar == 2 && gp_marks == 1);
    assert((last_dst & VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT) != 0);
    assert((last_dst & VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT) != 0);
    assert((last_dst & VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT) != 0);
#ifdef VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT
    assert((last_dst & VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT) != 0);
#endif
#ifdef VK_PIPELINE_STAGE_TASK_SHADER_BIT_EXT
    assert((last_dst & VK_PIPELINE_STAGE_TASK_SHADER_BIT_EXT) != 0);
#endif

    // 3. Intra-batch overlap barrier: transfer-to-transfer only, no gp_mark
    ub_transfer_barrier(cb, 1);
    assert(nbar == 3 && gp_marks == 1);
    assert(last_src == VK_PIPELINE_STAGE_TRANSFER_BIT && last_dst == VK_PIPELINE_STAGE_TRANSFER_BIT);
    assert(last_sa == VK_ACCESS_TRANSFER_WRITE_BIT && last_da == VK_ACCESS_TRANSFER_WRITE_BIT);

    printf("ub_transfer_barrier ok\n");
    return 0;
}
"""
        run_c_test(code)

    def test_android_ndk_syntax_check(self):
        ndk_cc = find_android_ndk_clang()
        if ndk_cc is None:
            self.skipTest("Android NDK clang not installed")
        with tempfile.TemporaryDirectory() as td:
            prof = Path(td) / "game_profile.h"
            gen_dir = Path(td) / "generic"
            gen_dir.mkdir()
            gen_prof = gen_dir / "game_profile.h"
            subprocess.run(["python3", str(DM / "games/game.py"), "header", "040074A01BF12000", str(prof)], check=True)
            subprocess.run(["python3", str(DM / "games/game.py"), "generic-header", str(REPO / "android/host/generic"), str(gen_prof)], check=True)
            common = [
                str(ndk_cc), "-O2", "-Wall", "-Wextra",
                "-Wno-unused-parameter", "-Wno-unused-function",
                "-Wno-missing-field-initializers", "-Wno-sign-compare", "-Wno-format",
                "-D_GNU_SOURCE", "-DDM_VK_GEOM_TRIAL=1", "-DDM_VK_SPARSE_GEOMETRY=1",
                "-DDM_RELEASE_DIAGNOSTICS_TRIAL=1",
                "-I", str(DM / "gfx/nvn/include"),
                "-I", str(DM / "third_party/vulkan-headers/include"),
                "-I", str(DM / "host"),
                "-fsyntax-only",
            ]
            for name in ("vka_draw.c", "vka_exec.c", "vka_tex.c", "vka_ctl.c"):
                path = str(VK / name)
                subprocess.run(common + ["-I", td, path], check=True)
                subprocess.run(common + ["-DDM_GENERIC_HOST=1", "-I", str(gen_dir), "-I", str(REPO / "android/host/generic"), path], check=True)

    def test_host_clang_android_syntax_check(self):
        """Host clang -D__ANDROID__ -Wall -Wextra -fsyntax-only check using vka_replay's portable overlay."""
        replay = DM / "tools/tests/vka_replay"
        with tempfile.TemporaryDirectory() as td:
            out = Path(td)
            subprocess.run([sys.executable, "-B", str(DM / "games/game.py"), "generic-header",
                            str(REPO / "android/host/generic"), str(out / "game_profile.h")], check=True)
            (out / "platform.json").write_text(json.dumps({
                "version": 0,
                "roots": [
                    {"type": "file", "name": str(DM / "host/plat" / h), "external-contents": str(replay / "platform.h")}
                    for h in ("plat.h", "plat_load.h")
                ],
            }))
            common = [
                "clang", "-std=gnu11", "-Wall", "-Wextra",
                "-Wno-unused-parameter", "-Wno-unused-function",
                "-Wno-missing-field-initializers", "-Wno-sign-compare", "-Wno-format",
                "-Wno-deprecated-declarations",
                "-D__ANDROID__=1", "-D_GNU_SOURCE", "-DDM_GENERIC_HOST=1",
                "-ivfsoverlay", str(out / "platform.json"),
                "-I", str(REPO / "android/host/generic"),
                "-I", str(replay),
                "-I", str(out),
                "-I", str(VK),
                "-I", str(DM / "gfx/nvn"),
                "-I", str(DM / "gfx/nvn/include"),
                "-I", str(DM / "third_party/vulkan-headers/include"),
                "-I", str(DM / "host"),
                "-fsyntax-only",
            ]
            for path in (VK / "vka_draw.c", VK / "vka_ctl.c", replay / "texture.c"):
                subprocess.run(common + [str(path)], check=True)


if __name__ == "__main__":
    unittest.main()
