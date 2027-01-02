// The store of shader parts made before play, vka_psoparts.c, and the work list that fills it, vka_psopartjobs.c (part of vka_pso_parts.h)
#pragma once
typedef struct { uint64_t id, off, sum, check; uint32_t len, raw; } ptrec;   // len 0: the driver made none (not tried again); check 0: to be made by this pass
typedef struct { uint64_t vs, fs; uint8_t vertex, vertices, first, minimum; uint16_t extra; } ptpair;   // vertex: only the vertex part. vertices: GS input size, 0 as in the library
typedef struct { uint64_t key[3]; ptpair p; } ptstage;
extern ptstage *g_pt_stage;
extern ptrec *g_pt;
extern uint32_t g_pt_n, *g_pt_slot, g_pt_cap;
uint64_t pt_module_id(vka_shader *const pair[VKA_NSTAGE], uint64_t layout, const vka_gkey *k, int fs, uint8_t picked, int pages);
static inline uint64_t pt_id(vka_shader *const pair[VKA_NSTAGE], uint64_t layout, const vka_gkey *k, int fs, uint8_t picked) {
    return pt_module_id(pair, layout, k, fs, picked, V.raw_pages);
}
int pt_pick(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int fs, uint8_t *picked, uint64_t *code);
enum { PT_ALL, PT_BUFFERS, PT_UNMIXED, PT_OPTIONAL, PT_MASKS };
void pt_masks(vka_shader *s, uint64_t m[PT_MASKS]);
uint32_t *pt_find(uint64_t id);
vka_part_options vka_parts_options(void);
extern uint8_t *g_pt_tried;
int pt_pair(const ptpair *p, vka_shader *sh[VKA_NSTAGE], vka_layout *lay);
void pt_layouts(void);
int pt_layout_key(uint64_t k);
enum { PT_PLAIN, PT_TEXTURE, PT_RECIPE, PT_UINT, PT_MIXED, PT_DUAL, PT_CENTROID, PT_LATE, PT_BOTH, PT_VIN, PT_ALPHA, PT_REASONS };
typedef struct {
    uint8_t kind, depth, texture, cp;   // texture: which mask to take from each shader (of a recipe: 1 its signed masks as unsigned)
    uint8_t twin_mask[2];   // plain job: the texture form for each occupied driver slot
    union { const uint8_t *recipe; uint64_t tex[2]; struct { uint32_t u, s; } vin; uint8_t alpha; uint32_t twin[2]; };   // twin: of a plain job, see pt_twins
} ptform;
typedef struct { ptpair p; ptform form; uint32_t need[2], bytes; } ptjob;   // need: record number + 1, stable when the index grows
typedef struct { uint64_t code; uint32_t slot; union { uint32_t job, owner; }; uint8_t stage, kind, start; } ptname;
typedef struct {
    ptname *names; uint32_t links; uint64_t *asked; size_t mask;
    ptjob *job; uint32_t n, cap, had, total, left, count[PT_REASONS], starts, recipes, limit; uint64_t used, staged;
    uint8_t *seen; int retry, renew, typed, listed; uint16_t programs;   // seen: 1 met, 2 an older store may have this name on another sample mode
} ptplan;
enum { PT_WARM = 128 };   // pairs whose shaders are read ahead of the plan at once (vka_partwarm.c)
extern int g_pt_workers;
void pt_warm(const ptpair *p, uint32_t n, int typed);   // typed: the forms with whole-number textures too
void pt_warm_base(vka_shader *const *sh, uint32_t n);
void pt_warm_end(void);
void pt_load(const uint64_t *keys, uint32_t n);   // these shaders of the library made on all workers
void pt_alive(void);
typedef struct { pstate *P; vka_part_twin t; uint32_t made; } pt_twin;   // a form the plain part's compile gives too (vka_psotwins.c)
uint64_t pt_name(const pstate *P, const vka_gkey *k, const gpl_parts *G, int fs);
void pt_twins(ptplan *a);
ptform pt_twin_form(vka_shader *fs, int i);
void pt_twins_begin(pt_twin tw[2], const ptform *plain, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const gpl_parts *G);
void pt_state(const ptform *f, vka_shader *const sh[VKA_NSTAGE], vka_gkey *k);
static inline int pt_order(const ptjob *j) {
    return !j->p.extra ? 0 : j->p.first || j->form.kind == PT_RECIPE ? 3 : j->p.vertices ? 2 : 1;
}
int pt_stage_list(ptplan *a);
int pt_program(ptplan *a, uint64_t vs, uint64_t fs, const uint64_t stages[3], uint8_t vertices, const uint8_t *recipe);
int pt_geo_begin(void);
void pt_geo_end(void);
enum { PT_GEO_LIMIT = 24576 };   // names, with their variants. The largest search so far needs 13,815 (docs/reference/rendering.md)
int pt_geo_programs(ptplan *a);
int pt_jobs(ptplan *a, const ptpair *all, uint32_t n, int retry, int renew, uint8_t *seen);
uint32_t pt_copies(ptplan *a);
enum { PT_GUESSED = 20000 };   // as many pairs are guesses, not the files' own (shader_program.py)
uint32_t pt_named(ptpair **out);
int pt_unnamed(void);
uint32_t pt_any(ptpair **list, uint32_t n);
uint32_t pt_pairs(ptpair **out);
