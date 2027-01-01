#include "fixture.h"
#include "vka_draw.c"
#include "vka_drawstate.c"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
void host_trace(int, uint64_t, uint64_t, uint64_t);
#define late_host host_trace
#include "vka_drawbind.c"
#undef late_host
#include "state_host.inc"

static int lower, counting;
int vka_origin_ll(void) { return lower; }
int vka_oq_counting(void) { return counting; }
static vka_shader *const *sh;
static int no_targets(const vka_dstate *d, unsigned width, unsigned height) {
    return draw_empty_extent(d->vp[0][2]) == width && draw_empty_extent(d->vp[0][3]) == height;
}
static int failures;
static void check(const vka_dstate *d, const char *label, int explicit_zero) {
    VkViewport v = draw_viewport(d, 640, 480);
    int x = explicit_zero ? 12 : 0, w = explicit_zero ? 80 : 640;
    int y = explicit_zero ? 16 : 0, h = explicit_zero ? 40 : 480;
    int ll = explicit_zero ? !lower : lower;   // slot zero recorded with the opposite origin
    if ((int)(d->vp_mask & 1u) != explicit_zero || v.x != x || v.y != (ll ? y : y+h) ||
        v.width != w || v.height != (ll ? h : -h) || v.minDepth != 0 || v.maxDepth != 1) {
        fprintf(stderr, "%s lower=%d mask=%u xywh=%g,%g,%g,%g\n",
                label, lower, d->vp_mask, v.x, v.y, v.width, v.height);
        failures++;
    }
}
// A draw without a target is left out only when nothing at all can observe it
static void idle_draws(void) {
    static vka_shader vs, fs; vka_shader *const both[VKA_NSTAGE] = {&vs, &fs}; sh = both;
    vka_dstate d; vka_dstate_reset(&d); d.vp_mask = 1; d.vp[0][2] = d.vp[0][3] = 6144;
    g_wk.n[1] = 1; g_wk.r[1][0].what = VKA_R_TEX;
    assert(no_targets(&d, 6144, 6144));
    assert(draw_idle(sh, &d));
    counting = 1; assert(!draw_idle(sh, &d)); counting = 0;
    d.tf_on = 1; assert(!draw_idle(sh, &d)); d.tf_on = 0;
    g_wk.pool[0] = 1; assert(!draw_idle(sh, &d)); g_wk.pool[0] = 0;
    g_wk.n[0] = -1; assert(!draw_idle(sh, &d)); g_wk.n[0] = 0;
    g_wk.r[1][0].what = VKA_R_IMG; assert(!draw_idle(sh, &d)); g_wk.r[1][0].what = VKA_R_TEX;
    g_wk.r[1][0].flags = DMSH_VK_BF_RW; assert(!draw_idle(sh, &d)); g_wk.r[1][0].flags = 0;
    assert(draw_idle(sh, &d));
    sh = NULL;
}
int main(void) {
    idle_draws();
    for (lower = 0; lower <= 1; lower++) {
        vka_dstate d;
        p_viewports other = {.first=1, .n=1, .v={{2,3,4,5}}}, zero = {.n=1, .v={{12,16,80,40}}};
        other.origin = 1 + (lower ? NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT : NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT);
        zero.origin = 1 + (lower ? NVN_WINDOW_ORIGIN_MODE_UPPER_LEFT : NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT);
        vka_dstate_reset(&d);
        check(&d, "reset", 0);
        vka_state_op(&d, OP_VIEWPORTS, &other);
        check(&d, "slot one only", 0);
        d.rast_discard = 1;
        assert(no_targets(&d, 1, 1));
        d.rast_discard = 0;
        assert(d.vp_origin[1] == other.origin && !memcmp(d.vp[1], other.v[0], sizeof d.vp[1]));
        vka_state_op(&d, OP_VIEWPORTS, &zero);
        check(&d, "explicit zero", 1);
        vka_state_op(&d, OP_VIEWPORTS, &other);
        check(&d, "explicit zero then one", 1);
        assert(no_targets(&d, 80, 40));
        vka_dstate_reset(&d);
        zero.n = 0;   // accepted by the command recorder
        vka_state_op(&d, OP_VIEWPORTS, &zero);
        check(&d, "empty range", 0);
        assert(!d.vp_mask);
        other.first = 15;
        vka_state_op(&d, OP_VIEWPORTS, &other);
        assert(d.vp_origin[15] == other.origin && !memcmp(d.vp[15], other.v[0], sizeof d.vp[15]));
        check(&d, "last slot", 0);
        assert(d.vp_mask == 0x8000);
        zero.n = 2;
        memcpy(zero.v[1], other.v[0], sizeof d.vp[1]);
        vka_state_op(&d, OP_VIEWPORTS, &zero);
        assert(d.vp_origin[1] == zero.origin && !memcmp(d.vp[1], other.v[0], sizeof d.vp[1]));
        check(&d, "two slots", 1);
        assert(d.vp_mask == 0x8003);
    }
    return failures != 0;
}
