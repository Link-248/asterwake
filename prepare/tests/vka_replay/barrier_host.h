#include "fixture.h"
#include "vka_mesh_rules.h"
#include "vka_pass.c"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "vka_drawbind.c"
#define rp_begin(...) 1
#define tex_keep_check(...) ((void)0)
#define depth_sampled(...) 0
#define vka_shader_multi_vp(...) 0
#include "vka_drawpass.c"
static void draw(int writes) {
    static vka_shader vs;
    static vka_dstate state;
    draw_ctx x = {.d=&state, .sh={&vs}};
    g_wk.n[0] = writes;
    g_wk.r[0][0].flags = DMSH_VK_BF_RW;
    assert(draw_open_pass(&x));
}
int g_lt_run, vka_later_n;
uint64_t vka_later_gen, vka_n_rp;
