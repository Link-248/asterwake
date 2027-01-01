#include "fixture.h"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "vka_drawbind.c"
#undef DM_GAME_MESH_PREPASS_CUT
#define DM_GAME_MESH_PREPASS_CUT {{0, 0, 0, 1}}
#include "vka_drawstages.c"
uint64_t vka_frame(void) { return 4; }
vka_shader *vka_shader_remap(vka_shader *s, uint64_t map) { return s; }
void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc,
                      const p_draw *dw, const p_draw_idx *di) {
    assert(d->line_width == 3.0f && d->raster.flags == 2 && d->sample_mask == 5 && d->shading.image == 7);
    assert(d->exclusive_on && d->exclusive[0].x == 0x70001 && d->exclusive[0].y == 0x50002);
    for (int st = 1; st <= 7; st += 6) {
        const vka_bstate *s = &stage_bindings(d, st)->b;
        dmsh_vk_entry e = {.bind_count=1};
        dmsh_vk_bind b = {.kind=DMSH_VK_KIND_TEX, .skind=DMSH_VK_KIND_SAMP_TEX};
        vka_res r;
        assert(vka_walk(s, st, &e, &b, 0, 0, NULL, NULL, &r, 1, NULL, NULL, 0) == 1);
        assert(r.tid == (st == 1 ? 257 : 1027) && r.sid == (st == 1 ? 514 : 2052));
    }
    g_sub_drawn = 1;
}
int main(void) {
    vka_dstate d = {0}; vka_shader fs = {.key=1}; p_draw draw = {.ind=8};
    d.b.tex_base = 256; d.b.samp_base = 512;
    d.b.tex[1][0] = vka_direct_handle(1 | (2u << 20), 0);
    d.line_width = 3.0f; d.raster.flags = 2;
    d.exclusive_on = 1; d.exclusive[0] = (p_exclusive){0, 0x70001, 0x50002};
    d.sample_mask = 5; d.shading.image = 7;
    prepass_note(&d, 0, 8, &fs); d.shading.image = 0;
    d.sample_mask = 10;
    d.exclusive_on = 0; d.exclusive[0] = (p_exclusive){0};
    d.line_width = 1.0f; d.raster.flags = 0;
    d.b.tex_base = 1024; d.b.samp_base = 2048;
    d.b.tex[1][0] = d.b.tex[7][0] = vka_direct_handle(3 | (4u << 20), 0);
    assert(prepass_draw(&d, NULL, 0, NULL, 0, &draw, 0));
    assert(d.line_width == 1.0f && !d.raster.flags && !d.exclusive_on && !d.exclusive[0].x);
    assert(d.sample_mask == 10);
    assert(!prepass_colour && d.b.tex_base == 1024 && d.b.samp_base == 2048);
}
