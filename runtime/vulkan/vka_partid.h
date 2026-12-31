// On-disk shader part names. Only changes to the shader or its compiler key distinguish sample modes.
#pragma once
#include "vka_pwlist.h"

enum { VKPT_CENTROID = 1, VKPT_LATE = 2, VKPT_SAMPLE = 4, VKPT_PAGES = 8, VKPT_PAIRED = 16 };
// kind from vka_spv_pool_fb: 1 has a late twin for coverage, 2 also needs it for an alpha test.
static inline uint8_t vkpt_twins(int restored, int kind, int coverage, int alpha) {
    return (restored ? VKPT_CENTROID : 0) | (kind && (coverage || (kind == 2 && alpha)) ? VKPT_LATE : 0);
}
// picked is the pixel twins, address lookup and partner modes or, for a vertex shader, whether its viewport swizzle was applied.
static inline uint64_t vkpt_id(uint64_t key, uint64_t content, uint64_t layout, const vka_gkey *k, int fs, int slot, int depth, uint8_t picked) {
    // Last three bytes were zero: keep every old name unless the shader or sample shading changed.
    struct part { uint64_t key, content, layout, tex_u, tex_s, out; uint32_t vin_u, vin_s; uint8_t fs, gl_depth, variant, alpha, id_slot, mode; uint16_t swz; } u = {key, content, layout, .fs = (uint8_t)fs};
    _Static_assert(sizeof u == 64 && offsetof(struct part, mode) == 61, "stored part id");
    u.tex_u = k->tex_u[fs ? 4 : 0]; u.tex_s = k->tex_s[fs ? 4 : 0];
    if (fs) {
        u.id_slot = (uint8_t)slot; u.variant = k->fs_variant; u.alpha = k->alpha_func;
        if (u.variant == VKA_PW_FS_VARIANT_MAX) u.out = vka_pw_fnv(k->cfmt, sizeof k->cfmt, VKA_PW_FNV0);   // VKA_FS_RETYPE
        u.mode = picked | (k->a2c & 2 ? VKPT_SAMPLE : 0);
    } else {
        u.vin_u = k->vin_u; u.vin_s = k->vin_s; u.gl_depth = k->gl_depth && depth; u.swz = picked ? k->vp_swz : 0;
    }
    return vka_pw_fnv(&u, sizeof u, VKA_PW_FNV0);
}
