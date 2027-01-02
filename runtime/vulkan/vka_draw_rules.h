// Pure draw decisions. The caller supplies the device and shader facts as they become available.
#pragma once

// The mixed module serves every draw whose integer targets are its own, whether or not the shader's float
// targets are bound. So the preparation makes the all-integer module only for shaders without a mixed one.
static inline int draw_variant(unsigned written, unsigned integer, unsigned bound, unsigned typed,
                               int have_uint, int have_mixed, int dual) {
    unsigned targets = integer & written;
    if (targets && targets == (typed & bound) && have_mixed) return DMSH_VK_MOD_UINT_MIXED;
    if (targets && targets == (bound & written) && have_uint) return DMSH_VK_MOD_UINT;
    return dual ? DMSH_VK_MOD_DUAL : DMSH_VK_MOD_BASE;
}

typedef struct { int out_cls, att_cls, mismatch, blend; uint8_t mask; } draw_output;

static inline draw_output draw_target(const vka_shader *fs, int variant, unsigned i, int kind, uint32_t channels, unsigned blend) {
    int written = fs && (fs->e->fout_mask >> i & 1);
    int out_cls = !fs ? 0 : variant == DMSH_VK_MOD_UINT || (variant == DMSH_VK_MOD_UINT_MIXED && (fs->e->uint_mask >> i & 1)) ? DMSH_VK_TYPE_UINT : (int)(fs->e->fout_types >> (2 * i) & 3);
    int att_cls = kind == 1 ? DMSH_VK_TYPE_UINT : kind == 2 ? DMSH_VK_TYPE_SINT : DMSH_VK_TYPE_FLOAT;
    if (variant == VKA_FS_RETYPE && out_cls == DMSH_VK_TYPE_FLOAT && att_cls != DMSH_VK_TYPE_FLOAT) out_cls = att_cls;   // retyped in the module (vka_pso.c fout_masks)
    // Vulkan leaves a class mismatch undefined. Maxwell leaves unwritten outputs and components alone.
    int mismatch = written && out_cls != att_cls;
    written &= !mismatch;
    return (draw_output){out_cls, att_cls, mismatch, written && (blend >> i & 1) && att_cls == DMSH_VK_TYPE_FLOAT,
                         written ? (channels >> (4 * i) & 15 & fs->fcomp[i]) : 0};
}

static inline int draw_zero_src1(int variant, blend_st *b) {
    if (variant == DMSH_VK_MOD_DUAL || !uses_src1(b)) return 0;
    b->src_rgb = zero_src1(b->src_rgb); b->dst_rgb = zero_src1(b->dst_rgb);
    b->src_a = zero_src1(b->src_a); b->dst_a = zero_src1(b->dst_a);
    return 1;
}

enum draw_depth_action { DRAW_CONTINUE, DRAW_SAMPLE, DRAW_WRITE, DRAW_KEPT };
static inline enum draw_depth_action draw_depth(int sample, int write, int read, int again, int barrier, int mode) {
    int keep = mode && !barrier && (!again || mode > 1);
    if (sample && again && !(keep && read)) return DRAW_SAMPLE;
    if (write && read) return keep ? DRAW_KEPT : DRAW_WRITE;
    return DRAW_CONTINUE;
}

// A pass without attachments still needs an area for shader side effects.
static inline uint32_t draw_empty_extent(float size) {
    uint32_t n = (uint32_t)__builtin_fabsf(size);
    return n ? n : 1;
}
