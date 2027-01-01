// Drawing, one part: the textures of a draw as its shaders see them: kept within a frame, and read as integers where their format has them
#if defined(__ANDROID__)
#include "vka_draw_parts.h"
// The stages whose textures were bound before in this frame (vka_texkeep.c): asked after the walk, and again after anything that can make or let go of an image
void tex_keep_check(vka_shader *const sh[VKA_NSTAGE]) {
    vka_texkeep_on = VKA_ENV("DM_VK_TEX_KEEP", 1) && !vka_atlas_on() && !vka_grid_enabled && !tex_peek_on(0);   // (those follow each binding)
    static texkeep none;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (st == 5 || !sh[st]) continue;
        if (vka_texkeep_on) vka_texkeep_check(st, sh[st], g_wk.r[st], g_wk.n[st], g_wk.pool[st]); else g_texkeep[st] = (texkeep_now){&none, 0, 0};
    }
}
// A graphics stage's float textures and images bound to texture views of an integer format (an R16G16_UINT, R32_UINT or RGBA8_UINT view): on the Switch the shader gets the
// integers' bits in its registers; the translator types them float (no shader facts), and a float view of the same size in their place (vka_tex.c class_twin) converts
// them (as half floats, as normalized bytes; an R32 float view may flush denormal or NaN patterns). So the draw's pipeline takes the stage's module with those bindings
// retyped (vka_shader_tex_module, vka_pso.c pstate_fill) and their records ask for views of the integer class. From the walk (walk_all, just before); a stage whose module
// the rewrite refuses keeps the class twins. DM_VK_TEX_RETYPE=0 (live): never, as before
// With V.tex_raw (DM_VK_TEX_RAW, off: PRAGMATA is drawn wrong with it on an Adreno 740) no module changes: the chip hands a shader the view's own words whatever type its instruction names, so only the records ask for integer views (raw_classes).
// The one exception is an image the shader writes in 16-bit integers: a store of floats converts them to halves on the way (seen on the Thor's Adreno 740, 2026-12-25; every read, and stores of 8, 10 and 32 bits, give the same words), so it keeps the retype
static int res_view_class(int st, int i) {   // binding i of stage st's walk as raw_classes binds it: 1 uint, 2 sint, 0 the shader's own type
    const vka_res *r = &g_wk.r[st][i];
    if (!r->tid || (r->dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT | DMSH_VK_DIM_DEPTH))) return 0;
    switch (r->desc) {
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: if (!vka_tex_id_is_buffer(r->tid)) return 0; break;
    default: return 0;
    }
    int c = vka_tex_id_class_rec(r->tid);
    if (!c || !vka_bind_writes(r->desc, r->flags)) return c;
    for (int j = 0; j < g_wk.n[st]; j++) if (g_wk.r[st][j].binding == r->binding && g_wk.r[st][j].elem) return 0;   // (an array the shader writes: one type for all its elements, the retype's to judge)
    return vka_tex_id_bits16(r->tid) ? 0 : c;
}
int raw_classes(int st) {   // 1 = a binding got one
    int any = 0;
    for (int i = 0; i < g_wk.n[st]; i++) {
        int c = res_view_class(st, i);
        if (c) { g_wk.r[st][i].dim |= c == 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT; any = 1; }
    }
    return any;
}
void tex_masks(vka_shader *const sh[VKA_NSTAGE], uint64_t tu[5], uint64_t ts[5]) {
    if (!VKA_ENV("DM_VK_TEX_RETYPE", 1)) return;
    static const int st_of[] = {0, 1, 2, 3, 4, 6, 7};
    for (size_t j = 0; j < sizeof st_of / sizeof *st_of; j++) {
        int st = st_of[j]; vka_shader *s = sh[st]; if (!s) continue;
        texkeep *kp = g_texkeep[st].k; int same = g_texkeep[st].same;
        if (!same) { if (V.tex_raw) raw_classes(st); kp->tex_u = kp->tex_s = 0; }   // (those it marks are passed over below)
        else if (V.tex_raw || (kp->tex_u | kp->tex_s)) for (int i = 0; i < kp->nt; i++) g_wk.r[st][kp->t[i].at].dim = kp->t[i].dim;
        int rg = vka_shader_tex_range(s); if (rg < 0 || rg >= 5) continue;
        if (same) { tu[rg] |= kp->tex_u; ts[rg] |= kp->tex_s; continue; }
        vka_res *r = g_wk.r[st]; uint64_t um = 0, sm = 0, fm = 0, lo = vka_shader_bind_base(s);
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (!r[i].tid || (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) continue;
            if (r[i].binding < lo || r[i].binding >= lo + 64) continue;
            uint64_t bit = 1ull << (r[i].binding - lo);
            switch (r[i].desc) {
            case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
            case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
                if (r[i].elem) fm |= bit;
                break;
            case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
                if (!vka_tex_id_is_buffer(r[i].tid)) continue;   // an unbound array element has no numeric class
                break;
            default: continue;
            }
            int c = vka_tex_id_class_rec(r[i].tid);
            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
        }
        uint64_t mixed = (um & sm) | ((um | sm) & fm); um &= ~mixed; sm &= ~mixed;
        if (!(um | sm)) continue;
        vka_texmod_key tk = {.variant = DMSH_VK_MOD_BASE, .frz = -1, .tex_u = um, .tex_s = sm};   // (the rewrite's check on the base module; the pipeline's own module is made in pstate_fill)
        if (!vka_shader_tex_ok(s, &tk)) continue;
        tu[rg] |= kp->tex_u = um; ts[rg] |= kp->tex_s = sm;
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].binding >= lo && r[i].binding < lo + 64 && ((um | sm) >> (r[i].binding - lo) & 1))
            r[i].dim |= um >> (r[i].binding - lo) & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
    }
}
#endif
