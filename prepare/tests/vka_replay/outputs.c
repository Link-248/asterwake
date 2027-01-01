#include "fixture.h"
#include "vulkan/vka_draw_parts.h"
#undef VRED
#define VRED(...) abort()
#include "vulkan/vka_fixed.c"
#include "vulkan/vka_drawstate.c"

struct r_state R = {.ncolor = 4};

static void check(unsigned outputs, unsigned channels, unsigned components, unsigned expected) {
    static vka_dstate state;
    vka_dstate *d = &state;
    dmsh_vk_entry entry = {.fout_mask = outputs};
    vka_shader shader = {.e = &entry}, *fs = &shader;
    draw_ctx x = {.d = d, .fs = fs};
    d->chmask.mask = channels;
    d->color.blend_en = 15;
    for (unsigned i = 0; i < 4; i++) {
        R.cf[i] = VK_FORMAT_R8G8B8A8_UNORM;
        fs->fcomp[i] = (components >> (i * 4)) & 15;
        d->blend[i] = (blend_st){
            .src_rgb = NVN_BLEND_FUNC_ONE, .dst_rgb = NVN_BLEND_FUNC_ZERO,
            .src_a = NVN_BLEND_FUNC_ONE, .dst_a = NVN_BLEND_FUNC_ZERO,
            .eq_rgb = NVN_BLEND_EQUATION_ADD, .eq_a = NVN_BLEND_EQUATION_ADD,
        };
    }
    draw_colours(&x);
    for (unsigned i = 0; i < 4; i++) {
        assert(x.k.cfmt[i] == R.cf[i]);
        assert(x.k.att[i].mask == ((expected >> (4 * i)) & 15));
        assert(x.k.att[i].en == ((outputs >> i) & 1));
    }
}

int main(void) {
    check(5, 0xffff, 0xffff, 0x0f0f);  // targets 1 and 3 must keep every component
    check(5, 0xf7fd, 0xfefb, 0x0609);  // intersect per-target and per-shader masks
    check(10, 0xffff, 0xffff, 0xf0f0);
    check(15, 0xffff, 0xffff, 0xffff);
    check(0, 0xffff, 0xffff, 0);
    return 0;
}
