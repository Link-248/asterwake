// Pipelines, one part: a pixel shader's whole-number texture forms from the compile of its plain part, with a driver that offers [tu-twin-v1]
// (platform/android/tools/thor-turnip/universal/patches/twins.patch). Each is stored under its own name, as if it had been compiled.
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
#include "vka_partid.h"
#include "vka_psoparts.h"
_Thread_local vka_part_twin *t_part_twin;
// The private structures of a fragment library's create info. [tu-pair-v1]: the driver may omit only an alternate program that cannot be selected when the sole other
// stage is a vertex shader. pair is the caller's, as ci is.
void part_chain(VkGraphicsPipelineCreateInfo *ci, VkBaseInStructure *pair, int paired) {
    if (paired) { *pair = (VkBaseInStructure){(VkStructureType)0x41574331, ci->pNext}; ci->pNext = pair; }
    vka_part_twin *t = t_part_twin; if (!t) return;
    while (t->next) t = t->next;
    t->next = (void *)ci->pNext; ci->pNext = t_part_twin;
}
// The plain job takes the records of these forms along: twin[0] with all of its textures as uints, twin[1] with its buffers. They were queued right after it. One with
// bytes to try first (len) stays a job of its own.
void pt_twins(ptplan *a) {
    ptjob *host = NULL;
    if (!V.twin_fs || !VKA_ENV("DM_VK_PART_TWINS", 1)) return;
    for (ptjob *j = a->job; j < a->job + a->n; j++) {
        if (!j->need[1] || g_pt[j->need[1] - 1].len) continue;
        if (j->form.kind == PT_PLAIN) { host = j; host->form.twin[0] = host->form.twin[1] = 0; }
        else if (j->form.kind == PT_TEXTURE && j->form.texture < 2 && host && !memcmp(&host->p, &j->p, sizeof j->p)) { host->form.twin[j->form.texture] = j->need[1]; j->need[1] = 0; }
    }
}
ptform pt_twin_form(vka_shader *fs, int i) {
    ptform f = {.kind = PT_TEXTURE, .depth = 1, .texture = (uint8_t)i}; uint64_t all = 0, buf = 0;
    vka_shader_int_uses(fs, &all, &buf); f.tex[1] = i ? buf : all;
    return f;
}
// Hand the next fragment library of this thread (G's) its twins. The driver takes everything but the module from the plain part, so one that differs in more, or whose
// module is not the planned one, is left out here and compiled.
void pt_twins_begin(pt_twin tw[2], const uint32_t twin[2], vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const gpl_parts *G) {
    for (int i = 0; i < 2; i++) if (twin[i]) {
        pt_twin *w = &tw[i]; const ptform f = pt_twin_form(sh[1], i); vka_gkey k; gpl_parts H; VkPipelineCacheCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        pt_state(&f, sh, &k);
        if (!(w->P = calloc(1, sizeof *w->P)) || !pstate_fill_parts(w->P, sh, lay, &k, 2)) continue;
        gpl_keys(w->P, &k, &H);
        if (!H.fs || !G->fs || H.key.fs.mod_id == G->key.fs.mod_id || g_pt[twin[i] - 1].id != pt_name(w->P, &k, &H, 1)) continue;
        fskey same = H.key.fs; same.mod_id = G->key.fs.mod_id;
        if (memcmp(&same, &G->key.fs, sizeof same)) continue;
        if (vk.vkCreatePipelineCache(V.dev, &ci, NULL, &w->t.cache) != VK_SUCCESS) { w->t.cache = VK_NULL_HANDLE; continue; }
        w->t.type = VKA_PART_TWIN; w->t.module = H.fs->module; w->t.textures = f.tex[1]; w->t.first = vka_shader_bind_base(sh[1]); w->t.made = &w->made;
        w->t.next = t_part_twin; t_part_twin = &w->t;
    }
}
#endif
