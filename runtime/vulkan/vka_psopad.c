// Pipelines, one part: where the descriptors of each stage lie in a pipeline's set 0, and what fills the places between them
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
uint32_t vka_shader_bind_base(const vka_shader *s) {
    if (s->e->stage != DMSH_VK_STAGE_VS) return (uint32_t)vka_shader_tex_range(s) * DMSH_VK_STAGE_BINDINGS;
    for (unsigned i = 0; s->b && i < s->e->bind_count; i++) if (s->b[i].set == DMSH_VK_SET_DRAW && s->b[i].binding < DMSH_VK_OVERFLOW_BASE) return s->b[i].binding >= VKA_VS_LAST ? VKA_VS_LAST : 0;
    return 0;
}
// DM_VK_FREE_PARTS: shader parts that fit every partner. A compiled part holds its descriptors' offsets, so the stage whose bindings come second had a part for each size of its partner's:
// a pair the preparation did not know (Unreal's files name none: 0 of 677 pipelines of one game were in the 20,000 guessed pairs) was compiled in play. Now the vertex shader's
// bindings come first and the pixel shader's start at a multiple of VKA_PAD_UNITS descriptors: a binding nobody writes or reads fills what is between (VKA_PAD_BINDING). A vertex shader has one
// part then, a pixel shader one for each start its partners need, mostly one or two. Turnip only (part_layout_of): its offsets are the sizes of the bindings before, 64 bytes a unit
static uint32_t binding_units(const vka_shader *s) {
    return vka_bind_units(s->b, s->e->bind_count, V.ssbo_units);
}
// DM_VK_FREE_PARTS=2: where the vertex shaders of a game have different starts, each pixel shader was still compiled once for each of them in a game whose files name
// no pairs. Few vertex shaders have more descriptors than the first start holds (54 of 15,850 in one game, 3,517 of 11,473 in another), so those bind behind the pixel shader
// (vka_shlib_vs_base), which then has one start. Such a vertex shader has a part for each size of a pixel shader's bindings (fs_end), filled up by a second padding (VKA_PAD_LAST)
int binds_last(const vka_shader *vs) { return vka_large_last && !vs->memu && vka_shader_bind_base(vs); }
static uint32_t pad_units(const vka_shader *vs) { return binds_last(vs) ? VKA_PAD_UNITS : vka_pad_start(binding_units(vs)); }   // where the pixel shader's bindings start behind vs alone
uint32_t fs_end(const vka_shader *fs) { return vka_pad_start(fs ? binding_units(fs) : 0); }   // the units between that start and the bindings of a large vertex shader
// Which start (pad_units / VKA_PAD_UNITS) vs can stand for in the pixel shaders' parts: 0 = none, as its pipelines keep the pair's layout (vs_units) or it is left out of the preparation
uint32_t pad_start_of(const vka_shader *vs) { return vs && vs->chash && !stage_overflow(vs) && !vka_tf_shader(vs) && !vka_pso_prep_skip(vs->key) ? pad_units(vs) / VKA_PAD_UNITS : 0; }
uint32_t vs_units(vka_shader *const sh[VKA_NSTAGE]) {   // the start in the layout of these stages, 0 = no padding
    if (!vka_free_parts || !sh[0] || vka_tf_shader(sh[0]) || stage_overflow(sh[0]) || stage_overflow(sh[1])) return 0;
    const int last = binds_last(sh[0]);
    if (!sh[1] && !last) return 0;
    for (unsigned i = 0; last && sh[1] && i < sh[1]->e->bind_count; i++) if (sh[1]->b[i].binding == VKA_PAD_LAST) return 0;   // (taken)
    uint32_t n = last ? 0 : binding_units(sh[0]);
    for (int i = 2; i < VKA_NSTAGE; i++) if (sh[i]) {   // geometry and tessellation: their bindings lie before the pixel shader's too, so its part fits behind them as well
        if (i > 4 || vka_tf_shader(sh[i]) || sh[i]->gs_fx > 0 || stage_overflow(sh[i])) return 0;   // (gs_fx: either the claim or the shader occupies the padding slot)
        for (unsigned j = 0; j < sh[i]->e->bind_count; j++) if (sh[i]->b[j].binding == VKA_PAD_BINDING) return 0;   // (its place is taken)
        n += binding_units(sh[i]);
    }
    return vka_pad_start(n);
}
// The units nobody uses behind the stages before the pixel shader (fill[0]; they use `used`) and before those of a large vertex shader (fill[1]). pad: the start asked for, 0 = that of the stages
void pad_fill(vka_shader *const sh[VKA_NSTAGE], uint32_t pad, uint32_t used, uint32_t fill[2]) {
    uint32_t start = pad ? pad : vs_units(sh); fill[1] = 0;
    if (!pad && start && binds_last(sh[0])) {
        if (sh[1]) fill[1] = fs_end(sh[1]) - binding_units(sh[1]); else start += fs_end(NULL);   // (a draw without a pixel shader: as with one of few bindings)
    }
    fill[0] = start > used ? start - used : 0;
}
#endif
