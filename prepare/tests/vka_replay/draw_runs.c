// A join updates the recorded instance count only while the run still matches.
// A kept draw stops naming its targets once one of its textures goes away.
#include "fixture.h"
#include "vulkan/vka_drawrun.c"
#include "vulkan/vka_later.c"

static uint64_t mark;
uint64_t vka_enc_total(void) { return mark; }
int vka_rc_gpu(void) { return 0; }
uint64_t g_draws;
int g_pp_side;
vka_shader *g_fs_sub;

static void join(draw_ctx *x) {
    uint32_t table[2] = {0}, args[5] = {12, 1};
    RUN.open = RUN.fast = RUN.n = 1;
    RUN.base.cnt = 12;
    RUN.table = table; RUN.args = args;
    RUN.win_v = RUN.win_p = 64;
    RUN.uv.addr = 128; RUN.up.addr = 256;
    vka_dstate *d = x->d;
    d->ubo_dirty[0] = d->ubo_dirty[1] = 1;
    d->b.ubo[0][0].addr = 144;
    d->b.ubo[1][0].addr = 288;
    assert(!draw_fast_join(x));   // the two offsets differ
    d->b.ubo[1][0].addr = 272;
    mark++;
    assert(!draw_fast_join(x));   // another command was recorded
    RUN.mark = mark;
    x->has_sc = 1;
    assert(!draw_fast_join(x));
    x->has_sc = 0;
    assert(args[1] == 1 && RUN.n == 1 && !g_draws && d->ubo_dirty[0]);
    assert(draw_fast_join(x));
    assert(args[1] == 2 && RUN.n == 2 && table[1] == 1);
    assert(!d->ubo_dirty[0] && !d->ubo_dirty[1]);
    assert(g_draws == 1 && g_inst_joined == 1 && g_inst_fast == 1);
    vka_draw_run_break();
    assert(!RUN.open && !draw_fast_join(x));
}

int main(void) {
    static vka_dstate d;
    p_draw_idx di = {.count = 12};
    draw_ctx x = {.d = &d, .di = &di};
    join(&x);
    assert(later_can(&d, 1, NULL, &di));
    assert(!later_can(&d, 0, NULL, &di));
    di.ind = 1;
    assert(!later_can(&d, 1, NULL, &di));
    di.ind = 0;
    g_lt_run = 1;
    assert(!later_can(&d, 1, NULL, &di));
    static later kept;
    kept.target[0] = kept.all[0] = 17;
    g_lt = &kept;
    assert(later_into(17) && !later_into(18));
    vka_later_gone(17);
    assert(!later_into(17));
    return 0;
}
