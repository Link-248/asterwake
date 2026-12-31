// Which draws may come late while their pipeline is made in the background (runtime/vulkan/vka_lateblend.h; vka_pso.c late_draw, DM_VK_PSO_ASYNC_BLEND): a draw
// blended into every target it writes, with no depth, stencil or memory write and no mesh pipeline, goes to the background; any one of those otherwise sends it to the
// frame path, as does a set of targets of which one is not blended
#include "vulkan/vka_lateblend.h"
#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Vulkan's values the tests use (VkFormat, VkBlendFactor, VkBlendOp, VkStencilOp)
enum { RGBA8 = 37, RGBA16F = 97, D32 = 126, ONE = 1, SRC_ALPHA = 6, ONE_MINUS_SRC_ALPHA = 7, ADD = 0, INCR_CLAMP = 3 };

// One colour target, alpha blended (SRC_ALPHA, ONE_MINUS_SRC_ALPHA) on every channel: a particle effect's pipeline
static vka_gkey effect_key(void) {
    vka_gkey k; memset(&k, 0, sizeof k);
    k.ncolor = 1; k.cfmt[0] = RGBA16F; k.dfmt = D32;
    k.att[0].en = 1; k.att[0].src = SRC_ALPHA; k.att[0].dst = ONE_MINUS_SRC_ALPHA; k.att[0].op = ADD;
    k.att[0].srca = ONE; k.att[0].dsta = ONE_MINUS_SRC_ALPHA; k.att[0].opa = ADD; k.att[0].mask = 0xf;
    return k;
}
static const vklb_draw g_quiet = {0};   // no depth write, no stencil write, no discard, no memory write, no mesh

static void test_blended_goes_late(void) {
    vka_gkey k = effect_key();
    CHECK(vklb_late_ok(&k, &g_quiet), "an alpha-blended draw with no depth or stencil write goes to the background");
    k.att[0].src = ONE; k.att[0].dst = ONE; k.att[0].srca = ONE; k.att[0].dsta = ONE;
    CHECK(vklb_late_ok(&k, &g_quiet), "an additive draw (ONE, ONE) goes to the background");
    k.att[0].src = VKLB_F_DST_COLOR; k.att[0].dst = VKLB_F_ZERO; k.att[0].srca = VKLB_F_DST_ALPHA; k.att[0].dsta = VKLB_F_ZERO;
    CHECK(vklb_late_ok(&k, &g_quiet), "a multiplying draw (DST_COLOR, ZERO) reads the target: background");
    k = effect_key(); k.att[0].mask = 0x7;   // alpha not written: only the colour equation counts
    k.att[0].dsta = VKLB_F_ZERO;
    CHECK(vklb_late_ok(&k, &g_quiet), "an alpha overwrite on a target whose alpha is not written does not count");
}

static void test_each_condition_sends_to_frame_path(void) {
    vka_gkey k = effect_key();
    vklb_draw d = g_quiet; d.depth_write = 1;
    CHECK(!vklb_late_ok(&k, &d), "a depth write waits");
    d = g_quiet; d.stencil_write = 1;
    CHECK(!vklb_late_ok(&k, &d), "a stencil write waits");
    d = g_quiet; d.raster_discard = 1;
    CHECK(!vklb_late_ok(&k, &d), "rasterizer discard waits");
    d = g_quiet; d.mem_writes = 1;
    CHECK(!vklb_late_ok(&k, &d), "a memory write waits");
    d = g_quiet; d.mesh = 1;
    CHECK(!vklb_late_ok(&k, &d), "a mesh pipeline waits");
    k.att[0].en = 0;
    CHECK(!vklb_late_ok(&k, &g_quiet), "blending off: opaque, waits");
    k = effect_key(); k.att[0].src = ONE; k.att[0].dst = VKLB_F_ZERO; k.att[0].srca = ONE; k.att[0].dsta = VKLB_F_ZERO;
    CHECK(!vklb_late_ok(&k, &g_quiet), "blending on as a plain overwrite (ONE, ZERO): opaque, waits");
    k = effect_key(); k.att[0].dsta = VKLB_F_ZERO; k.att[0].srca = ONE;
    CHECK(!vklb_late_ok(&k, &g_quiet), "the alpha written as an overwrite: waits");
    k = effect_key(); k.logic_en = 1;
    CHECK(!vklb_late_ok(&k, &g_quiet), "a logic op: waits");
    k = effect_key(); k.att[0].mask = 0;
    CHECK(!vklb_late_ok(&k, &g_quiet), "a draw that writes no colour at all waits (its query or its side effects)");
    k.ncolor = 0; k.cfmt[0] = 0;
    CHECK(!vklb_late_ok(&k, &g_quiet), "no colour target at all waits");
}

static void test_mixed_targets(void) {
    vka_gkey k = effect_key();
    k.ncolor = 2; k.cfmt[1] = RGBA8; k.att[1] = k.att[0];
    CHECK(vklb_late_ok(&k, &g_quiet), "two targets, both blended: background");
    k.att[1].en = 0;
    CHECK(!vklb_late_ok(&k, &g_quiet), "two targets, the second not blended: waits");
    k.att[1].mask = 0;
    CHECK(vklb_late_ok(&k, &g_quiet), "the unblended second target not written: background");
    k.att[1].mask = 0xf; k.cfmt[1] = 0;
    CHECK(vklb_late_ok(&k, &g_quiet), "a slot with no target does not count");
    k = effect_key(); k.ncolor = 2; k.cfmt[1] = RGBA8; k.att[1].mask = 0xf;   // the second written, blending off
    CHECK(!vklb_late_ok(&k, &g_quiet), "target 0 blended, target 1 overwritten: waits");
}

static void test_stencil_writes(void) {
    uint8_t keep[6] = {0}, incr[6] = {0, INCR_CLAMP, 0, 0, 0, 0}, back[6] = {0, 0, 0, 0, INCR_CLAMP, 0};
    CHECK(!vklb_stencil_writes(0, 0xff, 0xff, incr), "stencil test off: no write");
    CHECK(!vklb_stencil_writes(1, 0xff, 0xff, keep), "every op KEEP: no write");
    CHECK(!vklb_stencil_writes(1, 0, 0, incr), "write masks zero: no write");
    CHECK(vklb_stencil_writes(1, 0xff, 0, incr), "front face increments: a write");
    CHECK(!vklb_stencil_writes(1, 0, 0xff, incr), "front op with the front mask zero, back KEEP: no write");
    CHECK(vklb_stencil_writes(1, 0, 0xff, back), "back face increments with its mask: a write");
}

int main(void) {
    test_blended_goes_late();
    test_each_condition_sends_to_frame_path();
    test_mixed_targets();
    test_stencil_writes();
    if (g_fail) { printf("t_android_lateblend: %d failures\n", g_fail); return 1; }
    printf("t_android_lateblend: ok\n");
    return 0;
}
