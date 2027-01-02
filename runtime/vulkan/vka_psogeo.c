// Pipelines, one part: geometry programs a library provides as separate stages.
#if defined(__ANDROID__)
#include "vka_pso_parts.h"
#include "vka_spvpatch.h"
#include <errno.h>

// Collect during pt_any, before the base modules it reads are given back. A library
// that names its stage programs already gives better information than the interfaces.
// Without free parts a part depends on its whole program, and the search would make thousands nobody asks for.
int pt_geo_begin(void) {
    vka_shlib *L = vka_shader_geometry();
    if (!L || !vka_free_parts || !gpl_on() || g_pre_adapt || pt_stage_list(NULL)) return 1;
    if (!L->interfaces) L->interfaces = calloc(L->h->entry_count, sizeof *L->interfaces);
    return L->interfaces != NULL;
}
void pt_geo_end(void) {
    vka_shlib *L = vka_shader_geometry();
    if (L) { free(L->interfaces); L->interfaces = NULL; }
}

// Geometry modules, or a stage the ordinary pass did not inspect (e.g. without
// padded layouts). The raw base module has the same interface on every device.
static int geo_inspect(const vka_shlib *L, uint32_t i) {
    vka_stage_io *io = L->interfaces + i;
    if (io->valid) return 1;
    const dmsh_vk_entry *e = L->ent + i;
    const dmsh_vk_module *m = vka_shlib_module(L, e, DMSH_VK_MOD_BASE);
    size_t nb; char err[128];
    errno = 0;
    uint32_t *w = m ? vka_shlib_spirv(L, e, m, &nb, err, sizeof err) : NULL;
    if (!w && errno == ENOMEM) return 0;
    if (!w) { io->valid = -1; return 1; }
    vka_spv_stage(w, nb / 4, e->stage, io);
    free(w);
    return io->valid != 0;
}

static int feeds(const vka_stage_io *v, const vka_stage_io *g) {
    if (v->position != g->position) return 0;
    if (g->position) return !memcmp(&v->out, &g->in, sizeof g->in);
    // Geometry constructs clip position from varyings. Another pass can use
    // the same vertex shader with one more trailing output and one more
    // intermediate varying. The geometry shader need not read either.
    uint32_t in = g->in.loc, out = v->out.loc;
    if (!in || (in & ~out)) return 0;
    int tail = __builtin_clz(in) - __builtin_clz(out);
    if (tail > 1 || __builtin_popcount(out & ~in) > 1 + tail) return 0;
    // Match component accesses. A whole-vector load can include one default
    // component of a three-component output, for example w of an xyz position.
    uint32_t whole = in, changed = 0, twice = 0;
    for (int j = 0; j < 4; j++) {
        uint32_t diff = (g->in.lane[j] ^ v->out.lane[j]) & in;
        whole &= g->in.lane[j];
        twice |= changed & diff;
        changed |= diff;
    }
    return !twice && !(changed & ~whole);
}
static int follows(const vka_stage_io *g, const vka_stage_io *f) {
    // A screen-space effect reading just FragCoord gives no clue to its partner.
    if (!f->in.loc && !f->layer && !f->depth && f->builtin) return 0;
    // A shader computing just coverage (for example an alpha cutout) may
    // use a subset of the material's varyings. A clear may use none.
    if (!f->colour && !f->depth && !f->layer) {
        for (int j = 0; j < 4; j++) if (f->in.lane[j] & ~g->out.lane[j]) return 0;
        return 1;
    }
    if (!f->layer && !f->depth && !f->in.loc && g->layer && g->position) return 1;
    return !memcmp(&f->in, &g->out, sizeof f->in) && (!f->layer || g->layer);
}

// A geometry part has the same descriptors with every pixel shader, and a pixel part serves every partner with the
// same start (part_layout_of). So each vertex and geometry pair needs one program and each pixel shader one a start,
// never their product. Only behind a large vertex shader (binds_last) does the size of the pixel shader count.
typedef struct { uint32_t gs, nv, nf, *v, *f, *made; } geo_group;   // made: per entry of the library a bit for each start its pixel part is planned at
static int geo_partners(const vka_shlib *L, geo_group *b) {
    const vka_stage_io *g = L->interfaces + b->gs;
    b->nv = b->nf = 0;
    for (uint32_t i = 0; i < L->h->entry_count; i++) {
        const dmsh_vk_entry *e = L->ent + i;
        int vs = e->stage == DMSH_VK_STAGE_VS;
        if ((!vs && e->stage != DMSH_VK_STAGE_FS) || (e->flags & (DMSH_VK_F_TF | DMSH_VK_F_MESH_PRIM)) || vka_shlib_same(L, e) != e) continue;
        if (!geo_inspect(L, i)) return 0;
        const vka_stage_io *io = L->interfaces + i;
        if (io->valid < 0 || !(vs ? feeds(io, g) : follows(g, io)) || vka_pso_prep_skip(e->key) || !vka_shader_by_key(e->key)) continue;
        if (vs) b->v[b->nv++] = i; else b->f[b->nf++] = i;
    }
    return 1;
}
static int geo_program(ptplan *a, const vka_shlib *L, uint32_t g, uint32_t v, uint32_t f) {
    const uint64_t stages[3] = {L->ent[g].key};
    return pt_program(a, L->ent[v].key, f == UINT32_MAX ? 0 : L->ent[f].key, stages, 0, NULL);
}
static int try_group(ptplan *a, const vka_shlib *L, geo_group *b) {
    uint32_t first[PT_STARTS];   // the first vertex shader at each start of the pixel shader's descriptors
    memset(first, 0xff, sizeof first);
    vka_shader *sh[VKA_NSTAGE] = {NULL, b->nf ? vka_shader_by_key(L->ent[b->f[0]].key) : NULL, vka_shader_by_key(L->ent[b->gs].key)};
    for (uint32_t i = 0; i < b->nv; i++) {
        uint32_t v = b->v[i], ends = 0;
        if (!(i % PT_WARM)) {   // the workers make these names' modules. The last ones stay for the pixel parts below
            vka_shader *next[1 + PT_WARM] = {sh[2]}; uint32_t n = 0;
            while (n < PT_WARM && i + n < b->nv) { next[n + 1] = vka_shader_by_key(L->ent[b->v[i + n]].key); n++; }
            pt_warm_base(next, n + 1);
        }
        sh[0] = vka_shader_by_key(L->ent[v].key);
        uint32_t start = b->nf ? vs_units(sh) / VKA_PAD_UNITS : 0;
        if (start < PT_STARTS && first[start] == UINT32_MAX) first[start] = v;
        if (!geo_program(a, L, b->gs, v, UINT32_MAX)) return 0;
        for (uint32_t j = 0; binds_last(sh[0]) && j < b->nf; j++) {
            uint32_t end = fs_end(vka_shader_by_key(L->ent[b->f[j]].key)) / VKA_PAD_UNITS;
            if (end >= 32 || ends >> end & 1) continue;
            ends |= 1u << end;
            if (!geo_program(a, L, b->gs, v, b->f[j])) return 0;
        }
    }
    for (uint32_t j = 0; j < b->nf; j++) for (uint32_t s = 0; s < PT_STARTS; s++) {
        if (first[s] == UINT32_MAX || b->made[b->f[j]] >> s & 1) continue;
        b->made[b->f[j]] |= 1u << s;
        if (!geo_program(a, L, b->gs, first[s], b->f[j])) return 0;
    }
    return 1;
}
int pt_geo_programs(ptplan *a) {
    const vka_shlib *L = vka_shader_geometry();
    if (!L || !L->interfaces) return 1;
    a->limit = a->total + PT_GEO_LIMIT;
    uint32_t before = a->total, n = L->h->entry_count, *room = calloc(n, 3 * sizeof *room), found = 0;
    geo_group b = {.v = room, .f = room + n, .made = room + 2 * (size_t)n};
    int ok = room != NULL;
    for (uint32_t i = 0; ok && i < n && a->total < a->limit; i++) {
        pt_alive();
        const dmsh_vk_entry *e = L->ent + i;
        if (e->stage != DMSH_VK_STAGE_GS || (e->flags & DMSH_VK_F_TF) || vka_pso_prep_skip(e->key) || !vka_shader_by_key(e->key)) continue;
        if (!geo_inspect(L, i)) ok = 0;
        else if (L->interfaces[i].valid > 0) { b.gs = i; found++; ok = geo_partners(L, &b) && try_group(a, L, &b); }
    }
    pt_warm_end(); free(room);
    if (ok) VLOG("shader parts before play: %u geometry shaders, %u additional plain parts%s", found, a->total - before, a->total < a->limit ? "" : " (the limit)");
    return ok;
}
#endif
