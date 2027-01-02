// Pipelines, one part: the work list for pipelines made ahead
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
// The large ordinary lists and jobs keep their sizes. Only the parts pass needs the extra stages.
enum { PT_STAGE_LIMIT = 4096 };   // (and PT_GEO_LIMIT for the programs vka_psogeo.c finds)
#include "vka_partid.h"
// The parts pass's queue (vka_psoparts.c). One visit per pair or recipe, one request per distinct stored name.
// A job keeps a pointer into the immutable recipe list or the masks of one inferred form, never a whole graphics key.
static uint32_t pt_first_start = 1;   // smallest usable pad_start_of in the library

// The pixel shaders of the console's 2D layouts: layout-shaders.tsv beside the library (shader_split.py layout_shader), a key a line. The parts pass reads it once, on its own thread
static uint64_t *g_layout;
static uint32_t g_layout_n;
void pt_layouts(void) {
    const char *lib = vka_shader_lib_path(), *slash = strrchr(lib, '/'); char path[1100], line[32]; uint32_t cap = 0; unsigned long long k;
    snprintf(path, sizeof path, "%.*s/layout-shaders.tsv", slash ? (int)(slash - lib) : 1, slash ? lib : ".");
    FILE *f = fopen(path, "r"); g_layout_n = 0;
    while (f && fgets(line, sizeof line, f)) {
        if (sscanf(line, "%16llx", &k) != 1) continue;
        if (g_layout_n == cap) { uint64_t *q = realloc(g_layout, (cap = cap ? 2 * cap : 256) * sizeof *q); if (!q) break; g_layout = q; }
        uint64_t x = k; vka_shader_same(&x, NULL); g_layout[g_layout_n++] = x;
    }
    if (f) fclose(f);
}
int pt_layout_key(uint64_t k) { for (uint32_t i = 0; i < g_layout_n; i++) if (g_layout[i] == k) return 1; return 0; }   // ponytail: a walk, 750 keys in the largest of 149 games; sort them if a game has thousands
// One supported multisample count selects the full module. Some devices offer four samples but not two.
static uint8_t pt_samples(void) {
    uint32_t counts = V.props.limits.framebufferColorSampleCounts | V.props.limits.framebufferDepthSampleCounts;
    return counts & 2 ? 2 : counts & 4 ? 4 : 1;
}
// The first two distinct pixel forms can share the plain part's compile (pt_twins). Keep the earlier mask as well
// when a texel with an integer use can also reach float arithmetic through a reassigned variable.
void pt_masks(vka_shader *s, uint64_t m[PT_MASKS]) {
    vka_shader_int_uses(s, &m[PT_ALL], &m[PT_BUFFERS]);
    m[PT_UNMIXED] = s->int_unmixed;
    m[PT_OPTIONAL] = m[PT_ALL];
    if (s->int_optional) {
        uint64_t full = m[PT_ALL] | (1ull << (s->int_optional - 1));
        if (full != m[PT_UNMIXED]) m[PT_OPTIONAL] = full;
    }
}
ptform pt_twin_form(vka_shader *fs, int i) {
    uint64_t m[PT_MASKS]; pt_masks(fs, m);
    return (ptform){.kind = PT_TEXTURE, .depth = 1, .texture = (uint8_t)i, .tex = {0, m[i]}};
}
// The key for both planning and making a job. A recipe contributes only the state of the shader parts on this device.
void pt_state(const ptform *f, vka_shader *const sh[VKA_NSTAGE], vka_gkey *k) {
    memset(k, 0, sizeof *k); k->samples = 1; k->gl_depth = f->depth;
    switch (f->kind) {
    case PT_RECIPE:
        memcpy(k, f->recipe, offsetof(vka_gkey, att));   // vka_pw_rec_ok checked at least this much
        if (f->texture) for (int r = 0; r < 5; r++) { k->tex_u[r] |= k->tex_s[r]; k->tex_s[r] = 0; }
        if (V.vin_raw) k->vin_u = k->vin_s = k->vin_u & k->vin_s;
        if (V.tex_raw) for (int i = 0; i < 5; i++) if (sh[i]) {
            int r = vka_shader_tex_range(sh[i]);
            uint64_t writes = vka_shader_writes(sh[i]); k->tex_u[r] &= writes; k->tex_s[r] &= writes;
        }
        if (k->samples > 1) k->samples = pt_samples();
        if (!V.sample_shading || k->samples == 1) k->a2c &= 1;
        if (!sh[1] || !(sh[1]->e->flags & DMSH_VK_F_ALPHA_TEST) || k->alpha_func == 8) k->alpha_func = 0;
        if (sh[1] && k->fs_variant && k->fs_variant <= DMSH_VK_MOD_DUAL) {
            int v = k->fs_variant;
            if (v == DMSH_VK_MOD_DUAL ? !V.dual_src || !vka_shader_dual(sh[1]) : !vka_shlib_module(sh[1]->lib, sh[1]->e, v)) k->fs_variant = 0;
        }
        k->raster_flags = 0; k->disabled_samples = 0;
        break;
    case PT_TEXTURE:
        k->tex_u[0] = f->tex[0]; k->tex_u[4] = f->tex[1];
        for (int i = 2; i <= 4; i++) if (sh[i]) {
            uint64_t m[PT_MASKS]; pt_masks(sh[i], m);
            if (m[PT_ALL]) k->tex_u[vka_shader_tex_range(sh[i])] = m[f->texture];
        }
        break;
    case PT_UINT: case PT_MIXED: case PT_DUAL: k->fs_variant = DMSH_VK_MOD_UINT + f->kind - PT_UINT; break;
    case PT_CENTROID: case PT_LATE: case PT_BOTH: k->samples = f->kind == PT_LATE ? 1 : pt_samples(); k->a2c = f->kind != PT_CENTROID; break;
    case PT_VIN: k->vin_u = f->vin.u; k->vin_s = f->vin.s; break;
    case PT_ALPHA: k->alpha_func = f->alpha; break;
    }
    if (sh[4] && f->kind != PT_RECIPE) { k->topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; k->patch_cp = f->cp ? f->cp : 3; }
    k->vin_static = (uint32_t)!V.vin_dyn; k->poly_mode = VK_POLYGON_MODE_FILL;
}
// Grow only for distinct parts. A large list can name one shader thousands of times.
static int pt_grow(void) {
    if (g_pt_cap >= 1u << 31) return 0;
    uint32_t *slots = calloc(2 * g_pt_cap, sizeof *slots); if (!slots) return 0;
    ptrec *r = realloc(g_pt, (size_t)g_pt_cap * sizeof *r); if (!r) { free(slots); return 0; }
    g_pt = r; free(g_pt_slot); g_pt_slot = slots; g_pt_cap *= 2;
    for (uint32_t i = 0; i < g_pt_n; i++) *pt_find(g_pt[i].id) = i + 1;
    return 1;
}
// pt_pick, but a pixel shader's form with whole-number colours or textures is the same module at every start of its descriptors: made once to name it
static int pt_form_id(const ptform *f, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int fs, uint8_t *picked, uint64_t *code) {
    int form = f->kind == PT_TEXTURE ? f->texture : f->kind == PT_UINT || f->kind == PT_MIXED ? PT_MASKS + f->kind - PT_UINT : -1;
    uint64_t *known = NULL;
    if (fs && form >= 0 && !sh[7] && !sh[0]->memu) {
        if (!sh[1]->part_code) sh[1]->part_code = calloc(PT_MASKS + 2, sizeof *known);
        if (sh[1]->part_code) known = sh[1]->part_code + form;
    }
    if (known && *known) { *code = *known; return 1; }
    int ok = pt_pick(sh, lay, k, fs, picked, code);
    if (known && ok > 0 && !*picked) *known = *code;
    return ok;
}
// Return a bit per stage whose plain form was met for the first time, even if already on disk. Only that visit looks for other forms.
static int pt_queue(ptplan *a, ptpair p, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const uint64_t layout[2], int stages, ptform f) {
    ptjob j = {.p = p, .form = f}; vka_gkey k; int first = 0;
    pt_state(&f, sh, &k);
    for (int i = 0; i < 2; i++) if (stages >> i & 1) {
        if (a->limit && a->total >= a->limit) break;
        int more = !i && (sh[2] || sh[3] || sh[4]);
        if (!more && f.kind == PT_RECIPE) {   // omit duplicate requests before even unpacking a module. Assume all requested twins exist until we ask.
            uint8_t possible = i ? vkpt_twins(k.samples > 1, 1, k.a2c & 1, 0) : !!k.vp_swz;
            uint64_t request = pt_id(sh, layout[i], &k, i, possible);
            size_t at = request & a->mask;
            while (a->asked[at] && a->asked[at] != request) at = (at + 1) & a->mask;
            if (a->asked[at]) continue;
            a->asked[at] = request;
        }
        uint8_t picked = 0; uint64_t code = 0;
        if (more || f.kind != PT_PLAIN) {
            int ok = pt_form_id(&f, sh, lay, &k, i, &picked, &code);
            if (ok < 0) return -1;
            if (!ok) { if (more) break; continue; }
        }
        uint64_t id = more ? code : pt_id(sh, layout[i], &k, i, picked); uint32_t *s = pt_find(id);
        if (*s && (*s > a->had || (a->seen[*s - 1] & 1))) continue;
        // The old pass could have put this pixel module under the ordinary ID. Only these old names need a
        // cache-only check. Keep a copy of the old offset before a worker can replace its record.
        int need = 1; uint32_t old = 0;
        if (a->renew && i && (picked || (k.a2c & 2))) {
            vka_gkey was = k; was.a2c &= 1;
            old = *pt_find(pt_id(sh, layout[i], &was, i, 0));
            if (old > a->had) old = 0;
            if (old) a->seen[old - 1] |= 2;
        }
        // Try an existing fragment under its other lookup mode without compiling.
        // Keep that name available to play until the new settings are committed.
        if (i && !*s && !old && a->retry) {
            old = *pt_find(pt_module_id(sh, layout[i], &k, i, picked, !V.raw_pages));
            if (old > a->had) old = 0;
        }
        if (*s) {
            a->seen[*s - 1] |= 1; a->used += g_pt[*s - 1].len;
            need = (a->retry || (a->renew && i && !picked && !(k.a2c & 2))) && !(g_pt_tried && g_pt_tried[*s - 1]);
        } else {
            if (g_pt_n == g_pt_cap / 2) { if (!pt_grow()) return -1; s = pt_find(id); }
            ptrec r = old ? g_pt[old - 1] : (ptrec){0}; r.id = id; r.check = 0;
            g_pt[g_pt_n] = r; *s = ++g_pt_n;
        }
        if (!a->total || !(a->total & (a->total - 1))) {
            size_t n = a->total ? 2 * a->total : 1;
            ptname *q = realloc(a->names, n * sizeof *q); if (!q) return -1; a->names = q;
        }
        // With the module fixed, only the depth and alpha constants and forced sample shading remain per shader and layout.
        vka_gkey plain = {.gl_depth = k.gl_depth, .alpha_func = k.alpha_func, .a2c = k.a2c & 2};
        uint64_t key = more ? id : pt_id(sh, layout[i], &plain, i, 0);
        if (!more && code) key = vka_pw_fnv(&code, sizeof code, key);
        int start = i && vka_free_parts && (p.extra ? vs_units(sh) / VKA_PAD_UNITS : pad_start_of(sh[0])) > pt_first_start;
        a->names[a->total++] = (ptname){.code = key, .slot = *s, .job = need ? a->n + 1 : 0, .stage = i, .kind = f.kind, .start = start};
        first |= 1 << i; a->count[f.kind]++; a->starts += start;
        if (!need) continue;
        j.need[i] = *s; a->left++;
        const dmsh_vk_module *m = vka_shlib_module(sh[i]->lib, sh[i]->e, DMSH_VK_MOD_BASE);
        if (m) j.bytes += m->size;
    }
    if (j.need[0] || j.need[1]) {
        if (a->n == a->cap) {
            uint32_t n = a->cap ? 2 * a->cap : 256;
            ptjob *q = realloc(a->job, n * sizeof *q); if (!q) return -1;
            a->job = q; a->cap = n;
        }
        a->job[a->n++] = j;
    }
    return first;
}
// A recipe learned before signed words were read as unsigned ones (vka_tbuf_words): the draws ask for its unsigned form now
static int pt_signed(const uint8_t *recipe) {
    vka_gkey k; memcpy(&k, recipe, offsetof(vka_gkey, att));
    return (k.tex_s[0] | k.tex_s[1] | k.tex_s[2] | k.tex_s[3] | k.tex_s[4]) != 0;
}
static int pt_textures(ptplan *a, ptpair p, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const uint64_t layout[2], int first, int depth) {
    ptform f[PT_MASKS] = {0};
    int any[PT_MASKS] = {0}, differs[PT_MASKS] = {0};
    for (int i = 0; i < (p.extra ? 5 : 2); i++) {
        int stage = i == 1 ? 2 : 1;
        if (!(first & stage) || !sh[i]) continue;
        uint64_t m[PT_MASKS]; pt_masks(sh[i], m);
        for (int j = 0; j < PT_MASKS; j++) {
            if (i < 2) f[j].tex[i] = m[j];   // extra stages take their cached masks in pt_state
            if (m[j]) any[j] |= stage;
            if (m[j] != m[PT_ALL]) differs[j] |= stage;
        }
    }
    for (int d = 1; d >= !depth; d--) for (int j = 0; j < PT_MASKS; j++) {
        int stages = any[j] & (d ? 3 : 1);
        if (j != PT_ALL) stages &= differs[j];
        if (!stages) continue;
        f[j].kind = PT_TEXTURE; f[j].depth = d; f[j].texture = j;
        if (pt_queue(a, p, sh, lay, layout, stages, f[j]) < 0) return 0;
    }
    return 1;
}
static int pt_forms(ptplan *a, ptpair p, const uint8_t *recipe) {
    vka_shader *sh[VKA_NSTAGE] = {0}; vka_layout lay;
    if (vka_pso_prep_skip(p.vs) || (p.fs && vka_pso_prep_skip(p.fs)) || !pt_pair(&p, sh, &lay)) return 1;
    uint64_t layout[2] = {part_layout_of(sh, &lay, 0).id, sh[1] ? part_layout_of(sh, &lay, 1).id : 0};
    int stages = p.vertex || !sh[1] ? 1 : 3;
    #define REQUEST(mask, form) do { if (pt_queue(a, p, sh, &lay, layout, mask, form) < 0) goto done; } while (0)
    uint32_t at = a->total; int ok = 0;
    if (p.extra) vka_shader_pin(sh, 5);   // even the plain name needs the selected modules
    int first = p.first;
    if (!p.extra || (!first && !recipe)) first = pt_queue(a, p, sh, &lay, layout, stages, (ptform){.depth = 1});
    if (first < 0) goto done;
    if (p.extra && !p.first && !recipe) {   // come back for inferred forms after every plain name
        p.first = (uint8_t)first;
        if (first && sh[2] && !sh[4] && !p.vertices) p.minimum = vka_shader_gs_min(sh[2]);
        g_pt_stage[p.extra].p = p;
        ok = 1; goto done;
    }
    if (first && !p.extra) vka_shader_pin(sh, 2);   // keep the module and its twins across the checks of this shader's forms
    const vka_shader *last = sh[2] ? sh[2] : sh[4] ? sh[4] : sh[0];
    int depth = (first & 1) && !V.clip_ctl && (last->e->flags & DMSH_VK_F_GL_DEPTH);
    if (depth) REQUEST(1, (ptform){0});
    if ((first & 1) && sh[4]) REQUEST(1, ((ptform){.depth = 1, .cp = 4}));   // quads, beside the default triangles
    if (a->typed && first && !pt_textures(a, p, sh, &lay, layout, first, depth)) goto done;
    if (first & 2) {
        for (int v = DMSH_VK_MOD_UINT; v <= DMSH_VK_MOD_DUAL; v++) {
            if (!vka_shlib_module(sh[1]->lib, sh[1]->e, v)) continue;
            if (v == DMSH_VK_MOD_DUAL ? V.dual_src : vka_shader_whole_form(sh[1], v)) REQUEST(2, (ptform){.kind = PT_UINT + v - DMSH_VK_MOD_UINT});
        }
        int t = vka_shader_part_twins(sh[1]);
        // A borrowed sample mode also reached the old texture and output forms. Check their bytes once too.
        if (t && a->renew) for (uint32_t i = at; i < a->total; i++) {
            const ptname *l = &a->names[i];
            if (l->stage && l->slot <= a->had && g_pt[l->slot - 1].len) a->seen[l->slot - 1] |= 2;
        }
        if (t & VKPT_CENTROID) REQUEST(2, (ptform){.kind = PT_CENTROID});
        if (t & VKPT_LATE) REQUEST(2, (ptform){.kind = PT_LATE});
        if (t == (VKPT_CENTROID | VKPT_LATE)) REQUEST(2, (ptform){.kind = PT_BOTH});
        // A 2D layout's material names its alpha comparison, and no table of the shaders does: every one that depends on the picture (1 never, 8 always)
        if ((sh[1]->e->flags & DMSH_VK_F_ALPHA_TEST) && pt_layout_key(p.fs))
            for (ptform f = {.kind = PT_ALPHA, .alpha = 2}; f.alpha <= 7; f.alpha++) REQUEST(2, f);
    }
    if ((first & 1) && !V.vin_raw) {
        ptform f = {.kind = PT_VIN, .depth = 1};
        if (vka_shader_vin_uses(sh[0], &f.vin.u, &f.vin.s)) { REQUEST(1, f); if (depth) { f.depth = 0; REQUEST(1, f); } }
    }
    if (recipe) {
        ptform f = {.kind = PT_RECIPE, .recipe = recipe};
        a->recipes++; REQUEST(stages, f); if (pt_signed(recipe)) { f.texture = 1; REQUEST(stages, f); }
    }
    #undef REQUEST
    ok = 1;
done:
    if (p.extra || first > 0) vka_shader_unpin(sh, p.extra ? 5 : 2);
    return ok;
}
// Keep a name already stored in preference to a new one. Each other name gets just an index record, before play.
static int pt_compare(const void *x, const void *y) {
    const ptname *a = x, *b = y;
    if (a->code != b->code) return a->code < b->code ? -1 : 1;
    // A refusal has no bytes to share. Prefer the surviving copy, then a job that can make one.
    int xlen = !!g_pt[a->slot - 1].len, ylen = !!g_pt[b->slot - 1].len;
    if (xlen != ylen) return ylen - xlen;
    if (!xlen && (!a->job != !b->job)) return a->job ? -1 : 1;
    if ((a->job == 0) != (b->job == 0)) return a->job ? 1 : -1;
    return (a->slot > b->slot) - (a->slot < b->slot);
}
static void pt_share(ptplan *a, const vkla_last *last, const vkla_tally *modes) {
    uint32_t n = a->total, kept = 0;
    if (a->renew && !a->retry) for (uint32_t i = 0; i < n; i++) {
        ptname *t = a->names + i;
        if (t->job && t->slot <= a->had && !(a->seen[t->slot - 1] & 2)) {
            // A shader with no recipe borrowed only the most frequent mode, not every exception.
            const uint8_t *mode = vkla_last_get(last, a->job[t->job - 1].p.fs);
            if (!mode && modes) mode = vkla_tally_best(modes);
            if (mode && (mode[offsetof(vkla_fs, a2c)] & 2) && g_pt[t->slot - 1].len) continue;
            a->job[t->job - 1].need[t->stage] = 0; a->left--; t->job = 0;
        }
    }
    if (n > 1) qsort(a->names, n, sizeof *a->names, pt_compare);
    for (uint32_t i = 0; i < n;) {
        ptname first = a->names[i++];
        while (i < n && a->names[i].code == first.code) {
            ptname l = a->names[i++]; a->count[l.kind]--; a->starts -= l.start; a->total--;
            if (l.job) { a->job[l.job - 1].need[l.stage] = 0; a->left--; }
            l.owner = first.slot; a->names[a->links++] = l;
        }
    }
    pt_twins(a);
    for (uint32_t i = 0; i < a->n; i++) if (a->job[i].need[0] || a->job[i].need[1]) a->job[kept++] = a->job[i];
    a->n = kept;
}
// Count names already on disk too, so resuming always stops at the same place.
int pt_program(ptplan *a, uint64_t vs, uint64_t fs, const uint64_t stages[3], uint8_t vertices, const uint8_t *recipe) {
    if (!g_pt_stage && !(g_pt_stage = calloc(PT_STAGE_LIMIT + PT_GEO_LIMIT + 1, sizeof *g_pt_stage))) return 0;
    uint16_t row = a->programs + 1;   // each retained row owns at least one distinct name
    uint32_t before = a->total;
    memcpy(g_pt_stage[row].key, stages, sizeof g_pt_stage[row].key);
    if (!pt_forms(a, (ptpair){.vs = vs, .fs = fs, .extra = row, .vertices = vertices}, recipe)) return 0;
    if (a->total != before) a->programs = row;
    return 1;
}
int pt_stage_list(ptplan *a) {
    const char *lib = vka_shader_lib_path(), *slash = strrchr(lib, '/'); char path[1100], line[112];
    snprintf(path, sizeof path, "%.*s/stage-programs.tsv", slash ? (int)(slash - lib) : 1, slash ? lib : ".");
    FILE *f = fopen(path, "r");
    if (!a) { int any = f && fgetc(f) != EOF; if (f) fclose(f); return any; }
    size_t used = 0;
    for (int c; f && a->total < a->limit && (c = fgetc(f)) != EOF;) {
        if (c != '\n') { if (used < sizeof line) line[used++] = (char)c; continue; }
        size_t len = used; used = 0;
        if (len == sizeof line || memchr(line, 0, len)) { a->listed = 0; continue; }
        line[len] = 0;
        uint64_t key[5]; char *s = line; int i;
        for (i = 0; i < 5; i++) {
            size_t n = strspn(s, "0123456789abcdefABCDEF");
            if (!n || n > 16 || s[n] != '\t') break;
            key[i] = strtoull(s, NULL, 16); s += n + 1;
            if (key[i]) vka_shader_same(&key[i], NULL);
        }
        size_t n = strspn(s, "0123456789");
        uint64_t count = strtoull(s, NULL, 10);
        if (i != 5 || !n || n > 10 || s[n] || !count || count > UINT32_MAX ||
            !key[0] || !(key[1] || key[3]) || (key[2] && !key[3])) { a->listed = 0; continue; }
        if (!pt_program(a, key[0], key[4], key + 1, 0, NULL)) { fclose(f); return 0; }
    }
    if (f) { if (used || ferror(f)) a->listed = 0; fclose(f); }
    return 1;
}
static int pt_ordinary(ptplan *a, const ptpair *all, uint32_t n) {
    int ok = 1;
    for (uint32_t i = 0; i < n && ok; i++) { if (!(i % PT_WARM)) { pt_alive(); pt_warm(all + i, n - i < PT_WARM ? n - i : PT_WARM, a->typed); } ok = pt_forms(a, all[i], NULL); }
    pt_warm_end();
    return ok;
}
static int pt_primitives(ptplan *a, int begin) {
    for (int i = begin, end = a->programs; i <= end && a->total < a->limit; i++) {
        const ptstage *s = g_pt_stage + i;
        for (int v = s->p.minimum; v && a->total < a->limit; v = v == 1 ? 2 : 0)
            if (!pt_program(a, s->p.vs, s->p.fs, s->key, v, NULL)) return 0;
    }
    return 1;
}
static int pt_stages(ptplan *a, int more) {
    // Preserve the order and budget of named and recorded programs, including their inferred forms.
    int plain = 0, ok; pwrec r; const uint8_t *kb;
    a->limit = a->total + PT_STAGE_LIMIT;
    if (!pt_stage_list(a)) return 0;
    for (int pass = 0; pass < 2 && a->total < a->limit; pass++) {
        size_t o = 0;
        while (more && a->total < a->limit && vka_pw_next(g_pw_load, g_pw_load_len, &o, &r, &kb, &ok)) {
            if (!ok || r.kind != VKA_PW_GFX || r.inst[0] || r.inst[1] || !(r.key[2] || r.key[3] || r.key[4]) || kb[offsetof(vka_gkey, gs_fx)]) continue;
            uint8_t topo = kb[offsetof(vka_gkey, topo)];
            if (r.key[4] && topo != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) continue;
            for (int i = 0; i < 5; i++) if (r.key[i]) vka_shader_same(&r.key[i], NULL);
            static const uint8_t nv[] = {1, 2, 2, 3, 3, 3, 4, 4, 6, 6};   // as in vka_draw.c
            int vertices = pass && r.key[2] && !r.key[4] && topo < sizeof nv ? nv[topo] : 0;
            if (!pt_program(a, r.key[0], r.key[1], r.key + 2, vertices, pass ? kb : NULL)) return 0;
        }
        if (pass) break;
        if (!pt_primitives(a, 1)) return 0;
        plain = a->programs;
    }
    for (int i = 1; i <= plain && a->total < a->limit; i++) if (!pt_forms(a, g_pt_stage[i].p, NULL)) return 0;
    int begin = a->programs + 1;
    if (!pt_geo_programs(a) || !pt_primitives(a, begin)) return 0;
    for (int i = begin; i <= a->programs && a->total < a->limit; i++) if (!pt_forms(a, g_pt_stage[i].p, NULL)) return 0;
    return 1;
}
int pt_jobs(ptplan *a, const ptpair *all, uint32_t n, int retry, int renew, uint8_t *seen) {
    *a = (ptplan){.had = g_pt_n, .retry = retry, .renew = renew, .seen = seen, .typed = vka_pass_typed(TYPED_ASK)};
    if (!pt_ordinary(a, all, n)) return 0;
    a->listed = a->total != 0;   // at least one usable pair from the list or library, before adding recipes
    size_t o = 0; int ok, more = 0; pwrec r; const uint8_t *kb;
    if (g_pw_load_len) {
        size_t cap = 16; while (cap < 4 * (size_t)g_pw_load_n) cap *= 2;
        a->asked = calloc(cap, sizeof *a->asked); if (!a->asked) return 0;
        a->mask = cap - 1;
    }
    vkla_last last = {.vsize = sizeof(vkla_fs)};
    vkla_tally *modes = NULL;
    if (renew && !retry && g_pw_load_len) {
        modes = calloc(1, sizeof *modes); if (!modes) goto fail;
        modes->vsize = sizeof(vkla_fs);
    }
    while (g_pw_load && vka_pw_next(g_pw_load, g_pw_load_len, &o, &r, &kb, &ok)) {
        if (!ok || r.kind != VKA_PW_GFX) continue;
        for (int i = 0; i < 2; i++) if (r.key[i]) vka_shader_same(&r.key[i], NULL);
        if (modes) {   // Match the former vkla_guess, including recipes for other stages.
            vka_gkey k = {0}; vkla_fs f; memcpy(&k, kb, offsetof(vka_gkey, att));
            if (V.tex_raw) k.tex_u[4] = k.tex_s[4] = 0;
            vkla_fs_of(&k, &f); vkla_tally_add(modes, &f);
            if (!vkla_last_put(&last, r.key[1], &f)) goto fail;
        }
        if (r.inst[0] || r.inst[1]) continue;
        if (r.key[2] || r.key[3] || r.key[4]) { more = 1; continue; }
        if (!pt_forms(a, (ptpair){.vs = r.key[0], .fs = r.key[1]}, kb)) goto fail;
    }
    if (!pt_stages(a, more)) goto fail;
    if (a->programs) {
        for (uint32_t i = 0; i < a->total; i++) a->staged = vka_pw_fnv(&g_pt[a->names[i].slot - 1].id, sizeof(uint64_t), a->staged);
        a->staged |= UINT64_C(1) << 63;
    }
    pt_share(a, &last, modes);
    free(a->asked); free(last.e); free(modes);
    return 1;
fail:
    free(a->asked); free(last.e); free(modes);
    return 0;
}
// Finish trying the old blobs under their new names first. Otherwise a stop after replacing a plain record could
// leave the next process with no way to find the matching bytes. No worker group crosses this boundary.
uint32_t pt_copies(ptplan *a) {
    uint32_t end = 0;
    for (uint32_t i = 0; i < a->n; i++) {
        uint32_t s = a->job[i].need[1];
        if (s > a->had && g_pt[s - 1].len) {
            ptjob j = a->job[i]; a->job[i] = a->job[end]; a->job[end++] = j;
        }
    }
    return end;
}
// The pairs the game's own files name, beside its shader library
uint32_t pt_named(ptpair **out) {
    const char *lib = vka_shader_lib_path(), *slash = strrchr(lib, '/'); char path[1100], line[96]; uint32_t n = 0, cap = 0; ptpair *p = NULL;
    snprintf(path, sizeof path, "%.*s/source-programs.tsv", slash ? (int)(slash - lib) : 1, slash ? lib : ".");
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f)) {
        unsigned long long vs, fs; unsigned files;
        if (sscanf(line, "%16llx %16llx %u", &vs, &fs, &files) != 3 || !vs || !fs) continue;
        if (n == cap) { ptpair *q = realloc(p, (cap = cap ? 2 * cap : 1024) * sizeof *p); if (!q) { free(p); fclose(f); return UINT32_MAX; } p = q; }
        uint64_t v = vs, x = fs; vka_shader_same(&v, NULL); vka_shader_same(&x, NULL);
        p[n++] = (ptpair){.vs = v, .fs = x};
    }
    if (f) fclose(f);
    *out = p;
    return n;
}
// Do the game's files name fewer pairs than it has pixel shaders? Only then do most of those need a part for each start, which the large vertex shaders' place behind them saves
// (vka_psopad.c binds_last): 31 to 61 % of the code to compile in games without a list. With a full one it saved 0 to 7 % of it
int pt_unnamed(void) {
    ptpair *p = NULL; uint64_t *vs, *fs; uint32_t nvs, nfs = vka_shader_lib_graphics(&vs, &nvs, &fs), n = pt_named(&p);   // (the library first: the list lies beside it)
    free(p); free(vs); free(fs);
    return n != UINT32_MAX && nfs != UINT32_MAX && (n == PT_GUESSED || n < nfs);
}
// The smallest available descriptor start for every pixel shader, plus its listed and recorded
// partners. Keep all starts for shaders with no list, as before. The 20,000 guesses are not a list.
static int pt_u64(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return (x > y) - (x < y); }
uint32_t pt_any(ptpair **list, uint32_t n) {
    uint64_t *vs, *fs, at[PT_STARTS] = {0}, end[PT_STARTS] = {0}, first = 0, few = 0;
    uint32_t nvs, nfs = vka_shader_lib_graphics(&vs, &nvs, &fs), start = 0, starts = 0, small = 0, large = 0, plain = 0, ends = 0, m = n == PT_GUESSED ? 0 : n;
    if (nfs == UINT32_MAX) return UINT32_MAX;
    if (!nvs) { free(vs); free(fs); return n; }
    uint64_t t0 = now_ns(); pt_load(vs, nvs); pt_load(fs, nfs);
    for (uint32_t i = 0; i < nvs; i++) {
        const vka_shader *s = vka_shader_by_key(vs[i]);
        uint32_t c = pad_start_of(s);
        const int last = c && binds_last(s);
        large += last;
        if (c && (!first || c < start || (c == start && plain < !last))) { first = vs[i]; start = c; plain = !last; }   // (a large one would get a part beside every size of pixel shader)
        if (c && c < PT_STARTS && !at[c]) { at[c] = vs[i]; starts++; }
    }
    for (uint32_t i = 0; i < nfs; i++) { vka_shader *s = vka_shader_by_key(fs[i]); if (s && s->chash && !vka_pso_prep_skip(fs[i])) {
        if (!few || s->e->bind_count < small) { few = fs[i]; small = s->e->bind_count; }
        uint32_t c = fs_end(s) / VKA_PAD_UNITS; if (large && c < PT_STARTS && !end[c]) { end[c] = fs[i]; ends++; }
    } }
    ptpair *p = realloc(*list, ((size_t)m + nvs + (size_t)large * ends + (size_t)nfs * (starts ? starts : 1)) * sizeof *p);
    if (!p) { free(vs); free(fs); return UINT32_MAX; }
    uint64_t *listed = m && starts > 1 ? malloc(m * sizeof *listed) : NULL;
    if (listed) { for (uint32_t i = 0; i < m; i++) listed[i] = p[i].fs; qsort(listed, m, sizeof *listed, pt_u64); }
    pt_first_start = start;
    uint32_t o = m;
    for (uint32_t i = 0; i < nvs; i++) {
        p[o++] = (ptpair){.vs = vs[i], .fs = few, .vertex = 1};
        const vka_shader *s = large ? vka_shader_by_key(vs[i]) : NULL;   // (one that binds last: beside every size of pixel shader, listed or not)
        if (pad_start_of(s) && binds_last(s)) for (uint32_t c = 1; c < PT_STARTS; c++) if (end[c] && end[c] != few) p[o++] = (ptpair){.vs = vs[i], .fs = end[c], .vertex = 1};
    }
    if (first) for (uint32_t i = 0; i < nfs; i++) {
        p[o++] = (ptpair){.vs = first, .fs = fs[i]};
        if (starts > 1 && (!listed || !bsearch(&fs[i], listed, m, sizeof *listed, pt_u64)))
            for (uint32_t c = start + 1; c < PT_STARTS; c++) if (at[c]) p[o++] = (ptpair){.vs = at[c], .fs = fs[i]};
    }
    VLOG("shader parts before play: parts that fit every partner: %u vertex and %u pixel shaders, first descriptor start %u, %u pairs named (%.1f s to read them)", nvs, nfs, start * VKA_PAD_UNITS, m, (now_ns() - t0) / 1e9);
    free(vs); free(fs); free(listed); *list = p;
    return o;
}
// The pairs the game's files name, or where they name none every pair that fits; UINT32_MAX = out of memory
uint32_t pt_pairs(ptpair **out) {
    if (!pt_geo_begin()) return UINT32_MAX;
    uint32_t n = pt_named(out);
    return vka_free_parts && n != UINT32_MAX ? pt_any(out, n) : n;
}
#endif
