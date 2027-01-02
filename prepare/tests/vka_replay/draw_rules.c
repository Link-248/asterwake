#include "fixture.h"
#include "vulkan/vka_draw_parts.h"
#include "vulkan/vka_draw_rules.h"

static void variants(void) {
    enum { BASE = DMSH_VK_MOD_BASE, UINT = DMSH_VK_MOD_UINT, MIX = DMSH_VK_MOD_UINT_MIXED, DUAL = DMSH_VK_MOD_DUAL };
    const struct { unsigned written, integer, bound, typed, have_uint, have_mix, dual, expected; } cases[] = {
        {3, 3, 3, 3, 1, 0, 1, UINT}, {3, 3, 3, 3, 0, 1, 1, MIX},
        {3, 1, 3, 1, 1, 1, 1, MIX}, {3, 1, 3, 2, 1, 1, 1, DUAL},
        {3, 1, 1, 1, 1, 1, 0, MIX}, {7, 1, 5, 3, 1, 1, 0, MIX},     // a float target, or an integer one, is not bound
        {3, 3, 3, 1, 1, 1, 0, UINT}, {7, 1, 7, 3, 1, 1, 0, BASE},   // a float output in an integer target, and the reverse
        {3, 1, 3, 1, 1, 0, 0, BASE}, {3, 4, 7, 4, 1, 1, 0, BASE},
        {3, 1, 1, 0, 1, 0, 0, UINT}, {0, 0, 0, 0, 1, 1, 1, DUAL}
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        typeof(*cases) c = cases[i];
        assert(draw_variant(c.written, c.integer, c.bound, c.typed, c.have_uint, c.have_mix, c.dual) == c.expected);
    }
}

static void targets(void) {
    enum { BASE = DMSH_VK_MOD_BASE, MIX = DMSH_VK_MOD_UINT_MIXED, RETYPE = VKA_FS_RETYPE };
    const struct { unsigned variant, kind, type, mask, mismatch, blend; } cases[] = {
        {BASE, 0, DMSH_VK_TYPE_FLOAT, 5, 0, 1}, {BASE, 1, DMSH_VK_TYPE_FLOAT, 0, 1, 0},
        {BASE, 2, DMSH_VK_TYPE_SINT, 5, 0, 0}, {BASE, 1, DMSH_VK_TYPE_SINT, 0, 1, 0},
        {MIX, 1, DMSH_VK_TYPE_FLOAT, 5, 0, 0}, {MIX, 0, DMSH_VK_TYPE_FLOAT, 0, 1, 0},
        {RETYPE, 2, DMSH_VK_TYPE_FLOAT, 5, 0, 0}, {RETYPE, 1, DMSH_VK_TYPE_SINT, 0, 1, 0}
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        typeof(*cases) c = cases[i];
        dmsh_vk_entry e = {.fout_mask = 4, .uint_mask = 4, .fout_types = c.type << 4};
        vka_shader fs = {.e = &e, .fcomp = {[2] = 7}};
        draw_output out = draw_target(&fs, c.variant, 2, c.kind, 0xd00, 4);
        assert(out.mask == c.mask && out.mismatch == c.mismatch && out.blend == c.blend);
    }
    assert(!draw_target(NULL, BASE, 0, 0, 15, 1).mask);
    blend_st b = {.src_rgb = NVN_BLEND_FUNC_SRC1_COLOR, .dst_a = NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA};
    assert(!draw_zero_src1(DMSH_VK_MOD_DUAL, &b) && b.src_rgb == NVN_BLEND_FUNC_SRC1_COLOR);
    assert(draw_zero_src1(BASE, &b) && b.src_rgb == NVN_BLEND_FUNC_ZERO && b.dst_a == NVN_BLEND_FUNC_ONE);
    assert(!draw_zero_src1(BASE, &b));
}

static void hazards(void) {
    const struct { int sample, write, read, again, barrier, keep, expected; } cases[] = {
        {1, 1, 1, 1, 0, 1, DRAW_SAMPLE}, {1, 1, 1, 1, 0, 2, DRAW_KEPT},
        {1, 0, 0, 1, 0, 2, DRAW_SAMPLE}, {1, 0, 0, 0, 1, 1, DRAW_CONTINUE},
        {0, 1, 1, 0, 0, 1, DRAW_KEPT}, {0, 1, 1, 0, 1, 2, DRAW_WRITE},
        {0, 1, 1, 1, 0, 1, DRAW_WRITE}, {0, 1, 1, 0, 0, 0, DRAW_WRITE},
        {0, 1, 0, 1, 1, 0, DRAW_CONTINUE}
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        typeof(*cases) c = cases[i];
        assert(draw_depth(c.sample, c.write, c.read, c.again, c.barrier, c.keep) == c.expected);
    }
}

int main(void) {
    variants();
    targets();
    hazards();
}
