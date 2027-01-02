// The parts pass's real queue. Two vertex shaders (descriptor starts 16 and 32), two pixel shaders and a list of recipes.
// Stand in for the module selector and layouts. No Vulkan headers, driver or game files.
#include <stdio.h>
#include <stdlib.h>
#include "gpu/dmsh_abi_vk.h"
#include "vulkan/vka_partid.h"
#include "vulkan/vka_libsahead.h"
#include "vulkan/vka_shlib.h"
#include "vulkan/vka_selftest_spv.h"
#include "vulkan/vka_spvpatch.h"
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "forms line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
enum { VKA_NSTAGE = 8, TYPED_ASK, VK_POLYGON_MODE_FILL = 0, PT_STARTS = 32 };
typedef struct { uint64_t id; } vka_layout;
typedef struct { uint64_t key, chash, tex, buf, joined, int_unmixed, *part_code; dmsh_vk_entry *e; int lib, twins, colour, int_optional; uint32_t u, s; int gs_fx, tf, gs_in, gs_min, memu; } vka_shader;
static struct { int dev, cache_ctl, ssbo_units, memu, clip_ctl, vin_raw, vin_dyn, tex_raw, sample_shading, dual_src, raw_pages, paired_fs, twin_fs;
                struct { uint8_t pipelineCacheUUID[16]; struct { uint32_t framebufferColorSampleCounts, framebufferDepthSampleCounts; } limits; } props; } V;
enum { FIRST = 100, MANY = 720, OVER = 4097 };
static vka_shader shs[FIRST + OVER]; static dmsh_vk_entry ent[FIRST + OVER];
static int whole_picks, depth_only, typed, vin_reads, equal_modules, probes, change_module; static uint32_t g_pw_load_n;
static vka_shlib discovery;
static vka_shlib *vka_shader_geometry(void) { return discovery.geometry ? &discovery : NULL; }
static uint8_t *g_pw_load; static size_t g_pw_load_len;
static int vka_pass_typed(int who) { (void)who; return typed; }
static int vka_pso_prep_skip(uint64_t k) { return k == 5; }
static void vka_shader_same(uint64_t *k, uint64_t *h) { (void)h; if (*k == 33) *k = 3; }
static vka_shader *vka_shader_by_key(uint64_t k) { return k && k < FIRST + OVER && shs[k].e ? &shs[k] : NULL; }
static int vka_tf_shader(const vka_shader *s) { return s && s->tf; }
static int vka_shader_gs_min(vka_shader *s) { return s->gs_min; }
static vka_shader *vka_shader_gs_input(vka_shader *s, int n) {
    static vka_shader point[6];
    if (n == 3) return s;
    CHECK((n == 1 || n == 2 || n == 4 || n == 6) && s->gs_min && n >= s->gs_min);
    vka_shader *g = point + n - 1; *g = *s; g->gs_in = n; g->key += 1000 * n; return g;
}
static uint32_t vka_shader_lib_graphics(uint64_t **vs, uint32_t *nv, uint64_t **fs) {
    *vs = malloc(2 * sizeof **vs); *fs = malloc(2 * sizeof **fs);
    (*vs)[0] = 2; (*vs)[1] = 1; (*fs)[0] = 3; (*fs)[1] = 4; *nv = 2; return depth_only ? 0 : 2;
}
// Vertex shader 2 binds behind the pixel shader, and 4 is the larger of the pixel shaders.
static int binds_last(const vka_shader *s) { return vka_large_last && s->key == 2; }
static uint32_t fs_end(const vka_shader *s) { return (s && s->key == 4 ? 2 : 1) * VKA_PAD_UNITS; }
static uint32_t pad_start_of(const vka_shader *s) { return !s ? 0 : binds_last(s) ? 1 : discovery.h && s->key >= FIRST ? 1 + s->key % 2 : (uint32_t)s->key; }
static uint32_t vs_units(vka_shader *const *sh) { return (pad_start_of(sh[0]) + !!sh[2] + !!sh[3] + !!sh[4]) * VKA_PAD_UNITS; }
static vka_layout part_layout_of(vka_shader *const *sh, const vka_layout *lay, int fs) { return fs ? *lay : (vka_layout){binds_last(sh[0]) ? 1 + fs_end(sh[1]) : 1}; }
static int held;
static void vka_shader_pin(vka_shader **sh, int n) { CHECK(sh[0] && n == (sh[2] || sh[4] ? 5 : 2) && !held); held = n; }
static void vka_shader_unpin(vka_shader **sh, int n) { CHECK(sh[0] && held && n == held); held = 0; }
static int vka_shader_whole_form(vka_shader *s, int v) { CHECK(held); return !s->colour && !(v == DMSH_VK_MOD_UINT && s->e->uint_mask); }
static int vka_shader_part_twins(vka_shader *s) { CHECK(held); return s->twins; }
static int vka_shader_vin_uses(vka_shader *v, uint32_t *u, uint32_t *s) { vin_reads++; *u = v->u; *s = v->s; return (*u | *s) != 0; }
static int vka_shader_int_uses(vka_shader *s, uint64_t *all, uint64_t *buf) { *all = s->tex; *buf = s->buf; s->int_unmixed = s->tex & ~s->joined; return *all != 0; }
static int vka_shader_tex_range(const vka_shader *s) { return s->e->stage; }
static uint64_t vka_shader_writes(vka_shader *s) { (void)s; return 1; }
static const dmsh_vk_module *mock_module(int lib, const dmsh_vk_entry *e, int v) {
    static const dmsh_vk_module m = {.size = 64}; (void)e; return lib >> v & 1 ? &m : NULL;
}
static int vka_shader_dual(vka_shader *s) { return !!(s->lib & 8); }
static int mock_pick(vka_shader *const *sh, const vka_layout *lay, const vka_gkey *k, int fs, uint8_t *picked, uint64_t *code) {
    (void)lay;
    *picked = fs ? vkpt_twins((sh[1]->twins & VKPT_CENTROID) && k->samples > 1, !!(sh[1]->twins & VKPT_LATE), k->a2c & 1, k->alpha_func) : !!k->vp_swz;
    if (code) {
        unsigned v = fs ? k->fs_variant : 0;
        if (equal_modules) v = v == 2 ? 1 : v == 3 ? 0 : v;
        uint64_t m[] = {v, *picked, fs ? 0 : k->vp_swz, fs ? 0 : k->vin_u, fs ? 0 : k->vin_s, k->tex_u[4 * fs], k->tex_s[4 * fs]};
        *code = 0;
        whole_picks += fs && (k->fs_variant == DMSH_VK_MOD_UINT || k->tex_u[4]);
        for (unsigned i = 0; i < sizeof m / sizeof *m; i++) if (m[i]) { *code = vka_pw_fnv(m, sizeof m, VKA_PW_FNV0); break; }
    }
    return 1;
}
// Exercise the pass with actual files. A stand-in driver stores one word per cache, the shader's
// selected code and specialization. A cache-only try succeeds exactly when the word matches.
#include <pthread.h>
#include <stdatomic.h>
#include "vulkan/vka_partshdr.h"
#include "vulkan/vka_cachefile.h"
_Atomic int vka_cache_full;
#include "vulkan/vka_psogate.h"
enum { VKPB_MAX = 256, TYPED_PASS, TYPED_PLAY, VK_SUCCESS = 0,
       VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, PART_CACHED, PART_STORE, A_COMBINED };
enum { LATE_TIME, LATE_ABSENT, LATE_OTHER, LATE_PROBE, LATE_N };
enum { PART_WAIT_ANY = 1, PART_WAIT_STORED };
typedef uint64_t VkShaderModule, VkPipeline, *VkPipelineCache;
typedef struct { int sType; size_t initialDataSize; const void *pInitialData; } VkPipelineCacheCreateInfo;
typedef struct { vka_shader *sh[VKA_NSTAGE]; vka_layout pre_lay, fs_lay; uint8_t picked[2]; struct { uint64_t module; } ss[5]; unsigned ns, fs; } pstate;
typedef struct { uint64_t mod_id[4]; uint32_t stage[4], pin[4]; uint8_t gl[4]; uint64_t layout, rp; uint8_t patch_cp, clip; } prekey;
typedef struct { uint64_t mod_id, afunc; } fskey;
typedef struct { uint64_t module; } stage_info;
typedef struct { uint64_t word[2]; struct { prekey pre; fskey fs; } key; stage_info *fs, own; int made; } gpl_parts;
typedef struct { uint32_t type; void *next; VkShaderModule module; VkPipelineCache cache; uint64_t textures; uint32_t set, first; uint32_t *made; } vka_part_twin;
enum { VKA_PART_TWIN = 0x41574332 };
typedef int VkStructureType;
typedef struct { VkStructureType sType; const void *pNext; } VkBaseInStructure;
typedef struct { const void *pNext; } VkGraphicsPipelineCreateInfo;
extern _Thread_local vka_part_twin *t_part_twin;
static int twinned, no_twin;   // made with another's compile; the driver makes only the first no_twin - 1 of each
#define vka_shader_bind_base(s) 32
static int t_part_alone, t_part_try, t_part_wait, vka_importing, g_pre_adapt, g_unf_blocked, reads, builds, refuse;
static _Atomic int g_late[LATE_N];
static int page_revision;
static VkPipelineCache t_part_pc[2]; static uint32_t t_part_raw[2];
static const char g_pc_path[] = "cache";
static void quiet(const char *fmt, ...) { (void)fmt; }
#define VK_NULL_HANDLE 0
#define VLOG quiet
#define prep_limit(...) quiet("", __VA_ARGS__)
#define VLOGQ(group, ...) quiet(__VA_ARGS__)
#define VRED quiet
#define VKA_ENV(k, d) (getenv(k) ? atoi(getenv(k)) : (d))
#define vka_memu_fragment_slot(v, f) 0
#define vka_memu_vs_of(v, order) (v)
#define vka_memu_vs_for(v, f) (v)
#define vka_nvn_stage(s) ((int[]){0, 3, 4, 2, 1, 5, 6, 7}[s])
#define VK_PRIMITIVE_TOPOLOGY_PATCH_LIST 10
#define vka_fp_host(name) ((void)0)
#define vka_pso_prep_begin(keys, n) ((void)(keys))
#define vka_pso_prep_end(keys, n) ((void)0)
static uint64_t heavy;
static int isolated;
static int vka_pso_prep_heavy(uint64_t k) { return k && k == heavy ? (k == 1 ? 1 : 2) : 0; }
#define vkpg_slots(mb, n, max, limit) 1
#define vka_compiler_thread(th, fn, arg) 1
#define vka_load_sink_on() 0
#define vka_tbuf_direct_on() 0
static int plat_maps_count(int *max) { (void)max; return 0; }
#define mem_avail_mb() 0
#define vka_mem_total() 0
#define vka_shader_lib_path() "./lib"
#define now_ns() 0ull
#define pre_layout_on() 1
#define pc_open() ((void)0)
#define gpl_on() 1
#define gpl_made(g) ((g)->made)
#define vka_init() 1
#define pstate_free(p) free(p)
#define vka_shader_module_id(m) (m)
#define vka_shader_module(s, v) ((s)->key)
static void pc_name(char *p, size_t n) { snprintf(p, n, "%s", g_pc_path); }
static size_t vka_build_switches(char *b, size_t n, int compute) { (void)compute; return (size_t)snprintf(b, n, "test\n"); }
static int vka_layout_of(vka_shader **sh, int compute, vka_layout *lay) {
    (void)compute; lay->id = vs_units(sh); return 1;
}
static int pass_progress(const char *part, uint32_t done, uint32_t all, uint32_t skip) {
    char s[100]; CHECK(!strcmp(part, "parts"));
    int n = snprintf(s, sizeof s, "1 %016x %u %u %u\n", all, done, all, skip);
    return vka_cache_replace("cursor.parts", s, n);
}
static int module_reads[2];
static int pstate_fill_parts(pstate *p, vka_shader *const *sh, const vka_layout *lay, const vka_gkey *k, unsigned parts) {
    probes++; p->pre_lay = part_layout_of(sh, lay, 0); p->fs_lay = *lay;
    memcpy(p->sh, sh, sizeof p->sh); p->ns = 0;
    p->fs = sh[1] && (parts & 2);
    if ((parts & 1) && sh[4] && (k->topo != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST || !k->patch_cp)) return 0;
    const int order[] = {0, 3, 4, 2, 1};
    for (int j = 0; j < 5; j++) {
        int i = order[j];
        if (!(parts & (i == 1 ? 2u : 1u))) continue;
        if (i == 3 && sh[4] && !sh[3]) p->ss[p->ns++].module = 8000 + k->patch_cp;   // generated control shader
        if (!sh[i]) continue;
        if (i > 1) {
            uint64_t m = sh[i]->key ^ k->tex_u[sh[i]->e->stage] << 16;
            if (i == 2 && change_module && !--change_module) m ^= UINT64_C(1) << 43;
            if (i == 2 && sh[1] == shs + 4) m |= 1ull << 42;   // supply this pixel shader's missing input
            p->ss[p->ns++].module = m; continue;
        }
        uint64_t code;
        module_reads[i]++;
        mock_pick(sh, lay, k, i, &p->picked[i], &code);
        p->ss[p->ns++].module = code ? code : sh[i]->key;
    }
    return 1;
}
static int pstate_fill(pstate *p, vka_shader *const *sh, const vka_layout *lay, const vka_gkey *k) {
    return pstate_fill_parts(p, sh, lay, k, 3);
}
static void gpl_keys(pstate *p, const vka_gkey *k, gpl_parts *g) {
    *g = (gpl_parts){0};
    prekey *pre = &g->key.pre;
    unsigned n = p->ns - p->fs;
    for (unsigned i = 0; i < n; i++) pre->mod_id[i] = p->ss[i].module;
    vka_shader *last = p->sh[2] ? p->sh[2] : p->sh[4] ? p->sh[4] : p->sh[0];
    if (n) pre->gl[n - 1] = k->gl_depth && !V.clip_ctl && (last->e->flags & DMSH_VK_F_GL_DEPTH);
    pre->patch_cp = k->patch_cp;
    g->word[0] = n == 1 ? p->ss[0].module ^ ((uint64_t)k->gl_depth << 48) : vka_pw_fnv(pre, sizeof *pre, p->pre_lay.id);
    pre->layout = probes;   // a different driver handle when the store is opened again
    if (p->fs) g->word[1] = p->ss[p->ns - 1].module ^ ((uint64_t)k->alpha_func << 48) ^ ((uint64_t)(k->a2c & 2) << 56);
    if (p->fs) { g->own.module = p->ss[p->ns - 1].module; g->fs = &g->own; g->key.fs = (fskey){g->own.module, k->alpha_func}; }
    if (V.raw_pages && p->sh[1] == shs + 3) g->word[1] ^= UINT64_C(1) << (40 + page_revision);   // only this fragment uses the new lookup
    if (V.paired_fs && p->sh[0] && p->sh[1] && !p->sh[2] && !p->sh[3] && !p->sh[4]) g->word[1] ^= UINT64_C(1) << 43;
}
// Stand in for the worker and the successful library publication in the driver path.
static int started;
static void la_start(void) { started = 1; }
static void parts_kept(uint64_t raw);
static int gpl_shader_parts(pstate *p, gpl_parts *g, VkPipeline *part, uint32_t *n, int mode) {
    (void)p; (void)n;
    if (mode == PART_CACHED) {
        CHECK(started);
        for (int i = 0; i < 2; i++) if (!p->sh[i]) { CHECK(!t_part_pc[i]); g->made |= 1 << i; }
            else if (!(g->made >> i & 1) && t_part_pc[i] && *t_part_pc[i] == g->word[i]) { g->made |= 1 << i; parts_kept(t_part_raw[i]); }
        return g->made == 3;
    }
    CHECK(mode == PART_STORE);
    for (int i = 0; i < 2; i++) if (t_part_pc[i]) {
        if (p->sh[i]->key == heavy) CHECK(t_part_alone);
        isolated += t_part_alone;
        if (t_part_try) { reads++; part[i] = !refuse && *t_part_pc[i] == g->word[i]; }
        else if (!refuse) {
            builds++; part[i] = 1; *t_part_pc[i] = g->word[i]; int at = 0;
            VkGraphicsPipelineCreateInfo ci = {0}; VkBaseInStructure pair; void part_chain(VkGraphicsPipelineCreateInfo *, VkBaseInStructure *, int);
            if (i) part_chain(&ci, &pair, 0);
            for (const vka_part_twin *t = ci.pNext; t; t = t->next) {   // the plain program with the other module's textures
                CHECK(t->type == VKA_PART_TWIN && t->first == 32 && !t->set && t->textures && *t->cache == 0 && t->module != g->fs->module);
                if (no_twin && ++at >= no_twin) continue;
                *t->cache = g->word[1] ^ g->fs->module ^ t->module; *t->made = 1; twinned++;
            }
        }
    }
    return 1;
}
static int create(int dev, const VkPipelineCacheCreateInfo *ci, void *a, VkPipelineCache *out) {
    (void)dev; (void)a; *out = calloc(1, sizeof **out); CHECK(*out);
    if (ci->initialDataSize) { CHECK(ci->initialDataSize == sizeof **out); memcpy(*out, ci->pInitialData, sizeof **out); }
    return VK_SUCCESS;
}
static void destroy(int dev, VkPipelineCache c, void *a) { (void)dev; (void)a; free(c); }
static int data(int dev, VkPipelineCache c, size_t *n, void *b) {
    (void)dev; *n = sizeof *c; if (b) memcpy(b, c, *n); return VK_SUCCESS;
}
static struct { typeof(create) *vkCreatePipelineCache; typeof(destroy) *vkDestroyPipelineCache; typeof(data) *vkGetPipelineCacheData; } vk = {create, destroy, data};
#include <sys/statvfs.h>
#include <zlib.h>
static int short_disk;
static int space(int fd, struct statvfs *v) {
    CHECK(fd >= 0); v->f_frsize = 1 << 20; v->f_bavail = short_disk ? 1 : 8192; return 0;
}
#define fstatvfs space
#include <setjmp.h>
static jmp_buf stopped;
static const char *stop_before;
static int move_file(const char *from, const char *to) {
    if (stop_before && !strcmp(stop_before, to)) longjmp(stopped, 1);
    return rename(from, to);
}
static int no_state, no_index, fail_grow;
static int space_error, sync_error;
static int store_sync(int fd) {
    if (sync_error) { errno = sync_error; return -1; }
    return fsync(fd);
}
static ssize_t store_write(int fd, const void *p, size_t n, off_t at) {
    if (space_error && at == 0 && n == sizeof(vkpt_hdr)) return pwrite(fd, p, n / 2, at);
    if (space_error) { errno = space_error; return -1; }
    return pwrite(fd, p, n, at);
}
static void *resize(void *p, size_t n) {
    if (fail_grow && !--fail_grow) return NULL;
    return realloc(p, n);
}
static void *allocate(size_t n, size_t size) {
    if (no_index && size == sizeof(uint32_t) && n == 256) return NULL;
    if (no_state && size == sizeof(pstate)) return NULL;
    return calloc(n, size);
}
#define calloc allocate
#define realloc resize
#define rename move_file
#define pwrite store_write
#define fsync store_sync
#define VKA_PSO_PARTS_H
#include "vulkan/vka_psoparts.h"
#define __ANDROID__ 1
int g_pt_workers;   // (vka_partwarm.c only makes modules earlier)
void pt_warm(const ptpair *p, uint32_t n, int all_forms) { (void)all_forms; CHECK(n && n <= PT_WARM && p->vs); }
static uint32_t warmed;
void pt_warm_base(vka_shader *const *sh, uint32_t n) {
    CHECK(n > 1 && n <= 1 + PT_WARM && sh[0]->e->stage == DMSH_VK_STAGE_GS);
    for (uint32_t i = 1; i < n; i++) CHECK(sh[i]->e->stage == DMSH_VK_STAGE_VS);
    warmed += n - 1;
}
void pt_warm_end(void) {}
void pt_alive(void) {}
static uint32_t loaded;
void pt_load(const uint64_t *keys, uint32_t n) { CHECK(!n || keys[0]); loaded += n; }
#include "vulkan/vka_psogeo.c"
#define vka_shlib_module mock_module
#include "vulkan/vka_psopartjobs.c"
#include "vulkan/vka_psotwins.c"
#include "vulkan/vka_psoparts.c"
#undef __ANDROID__
#undef fsync
#undef pwrite
#undef rename
#undef realloc
#undef calloc

static void reset(void) {
    pt_close(); free(g_pw_load); g_pw_load = NULL; g_pw_load_len = g_pt_n = g_pw_load_n = typed = vin_reads = equal_modules = probes = 0;
    g_pt_cap = 4; g_pt = calloc(2, sizeof *g_pt); g_pt_slot = calloc(g_pt_cap, sizeof *g_pt_slot);
    V = (typeof(V)){.cache_ctl = 1, .clip_ctl = 1, .vin_raw = 1, .vin_dyn = 1, .sample_shading = 1, .dual_src = 1, .props.limits.framebufferColorSampleCounts = 7};
    memset(ent, 0, sizeof ent); ent[1].flags = DMSH_VK_F_GL_DEPTH; ent[3].flags = DMSH_VK_F_ALPHA_TEST;
    ent[3].stage = ent[4].stage = DMSH_VK_STAGE_FS;
    ent[6].stage = ent[9].stage = ent[10].stage = ent[11].stage = DMSH_VK_STAGE_GS;
    ent[7].stage = DMSH_VK_STAGE_TCS; ent[8].stage = DMSH_VK_STAGE_TES;
    for (int i = 1; i < 12; i++) shs[i] = (vka_shader){.key = i, .chash = 100 + i, .e = ent + i, .lib = 1};
    shs[10].gs_fx = 1; shs[11].tf = 1;
}
static void add(uint64_t vs, uint64_t fs, vka_gkey k) {
    pwrec r = {.kind = VKA_PW_GFX, .key = {vs, fs}, .klen = offsetof(vka_gkey, va)};
    size_t n = vka_pw_size(&r);
    if (!g_pw_load) g_pw_load = calloc(10010, n);
    CHECK(g_pw_load_len < 10010 * n);
    memcpy(g_pw_load + g_pw_load_len, &r, sizeof r); memcpy(g_pw_load + g_pw_load_len + sizeof r, &k, r.klen); g_pw_load_len += n; g_pw_load_n++;
}
static uint32_t twins;
static ptplan plan(const ptpair *pairs, size_t n, unsigned total, unsigned left) {
    for (int i = 0; i < 12; i++) { free(shs[i].part_code); shs[i].part_code = NULL; }   // each plan is a process of its own
    ptplan a; uint8_t *seen = calloc(g_pt_n + 1, 1);
    CHECK(pt_jobs(&a, pairs, (uint32_t)n, 0, 0, seen));
    CHECK(a.total == total && a.left == left && !held);
    uint8_t *requested = calloc(g_pt_n + 1, 1); uint32_t count = 0;
    for (uint32_t i = 0; i < a.n; i++) {
        const ptjob *j = a.job + i; vka_gkey k; vka_layout lay; vka_shader *sh[VKA_NSTAGE] = {0};
        CHECK(pt_pair(&j->p, sh, &lay)); pt_state(&j->form, sh, &k);
        for (int s = 0; s < 2; s++) if (j->need[s]) {
            uint8_t pick; CHECK(mock_pick(sh, &lay, &k, s, &pick, NULL));
            uint64_t id = pt_id(sh, part_layout_of(sh, &lay, s).id, &k, s, pick);
            CHECK(*pt_find(id) == j->need[s] && !requested[j->need[s]]++);
            CHECK(j->need[s] > a.had); count++;
        }
        for (int t = 0; j->form.kind == PT_PLAIN && t < 2; t++) if (j->form.twin[t]) {   // the same names, taken along by the plain job
            ptform f = pt_twin_form(sh[1], j->form.twin_mask[t]); uint8_t pick;
            CHECK(V.twin_fs && j->need[1] && f.tex[1]);
            pt_state(&f, sh, &k); CHECK(mock_pick(sh, &lay, &k, 1, &pick, NULL));
            CHECK(*pt_find(pt_id(sh, part_layout_of(sh, &lay, 1).id, &k, 1, pick)) == j->form.twin[t] && !requested[j->form.twin[t]]++);
            twins++; count++;
        }
    }
    CHECK(count == left);
    count = 0; for (int i = 0; i < PT_REASONS; i++) count += a.count[i]; CHECK(count == total);
    for (uint32_t i = 0; i < a.links; i++) {
        ptname l = a.names[i]; CHECK(l.owner && l.slot && l.owner != l.slot && l.owner <= g_pt_n && l.slot <= g_pt_n);
        CHECK(!requested[l.slot] && (l.owner <= a.had || requested[l.owner]));
    }
    free(a.names); free(a.job); free(requested); free(seen); return a;
}
static int has(int v, int fs, vka_gkey k) {
    vka_shader *sh[VKA_NSTAGE] = {&shs[v], &shs[fs]}; vka_layout lay = {v * 16}; uint8_t picked;
    CHECK(mock_pick(sh, &lay, &k, !!fs, &picked, NULL));
    return !!*pt_find(pt_id(sh, fs ? lay.id : 1, &k, !!fs, picked));
}
static void borrowed_stages(void) {
    reset();
    vka_shader *sh[VKA_NSTAGE] = {shs + 1, shs + 3};
    vka_layout lay; CHECK(vka_layout_of(sh, 0, &lay));
    vka_gkey k = {.vp_swz = 1, .fs_variant = DMSH_VK_MOD_UINT, .samples = 4};
    pstate draw = {0}; CHECK(pstate_fill(&draw, sh, &lay, &k) && draw.ns == 2);
    for (int fs = 0; fs < 2; fs++) {
        uint8_t picked; uint64_t code;
        module_reads[0] = module_reads[1] = 0;
        CHECK(pt_pick(sh, &lay, &k, fs, &picked, &code) == 1);
        CHECK(module_reads[fs] == 1 && !module_reads[!fs]);
        CHECK(picked == draw.picked[fs] && code == draw.ss[fs].module);
    }
}
static void reassigned_texels(void) {
    const ptpair pair = {.vs = 1, .fs = 3};
    reset(); typed = 1; V.clip_ctl = 0; shs[1].tex = 1; shs[3].tex = 3; shs[3].buf = 1;
    plan(&pair, 1, 7, 7);   // plain, whole numbers, buffer only. The vertex has two depth modes.
    for (int i = 0; i < 7; i++) g_pt[i].len = 17;
    shs[1].tex |= 8; shs[1].joined = 8; shs[3].tex |= 4; shs[3].joined = 4;
    ptplan a = plan(&pair, 1, 10, 3);
    CHECK(a.used == 7 * 17 && a.count[PT_TEXTURE] == 7);
    CHECK(has(1, 3, (vka_gkey){.tex_u = {[4] = 7}}) && has(1, 3, (vka_gkey){.tex_u = {[4] = 3}}));
    CHECK(has(1, 0, (vka_gkey){.tex_u = {9}}) && has(1, 0, (vka_gkey){.gl_depth = 1, .tex_u = {9}}));
    plan(&pair, 1, 10, 0);
    reset(); typed = 1; V.twin_fs = 1; shs[3].tex = 7; shs[3].buf = 1; shs[3].joined = 4;
    plan(&pair, 1, 5, 5); CHECK(twins == 2); twins = 0;   // the third mask has its own job
}
static void optional_texel(void) {
    const ptpair pair = {.vs = 1, .fs = 3};
    reset(); typed = 1; V.twin_fs = 1; shs[3].tex = 1;
    plan(&pair, 1, 3, 3); CHECK(twins == 1); twins = 0;
    shs[3].tex = 5; shs[3].joined = 4; shs[3].int_optional = 64;
    plan(&pair, 1, 5, 2);   // one mask without the optional binding and one with it
    CHECK(has(1, 3, (vka_gkey){.tex_u = {[4] = 5}}));
    CHECK(has(1, 3, (vka_gkey){.tex_u = {[4] = (1ull << 63) | 5}}));
    plan(&pair, 1, 5, 0); CHECK(!twins);
    reset(); typed = 1; V.twin_fs = 1; shs[3].tex = 5; shs[3].joined = 4; shs[3].int_optional = 2;
    plan(&pair, 1, 5, 5);   // all the forms on a fresh store
    CHECK(has(1, 3, (vka_gkey){.tex_u = {[4] = 7}}));
    CHECK(twins == 2); twins = 0;
    reset(); typed = 1; V.twin_fs = 1; shs[3].tex = shs[3].buf = 1; shs[3].int_optional = 64;
    ptplan a = plan(&pair, 1, 4, 4);
    CHECK(twins == 2 && a.n == 1 && has(1, 3, (vka_gkey){.tex_u = {[4] = (1ull << 63) | 1}}));
    twins = 0;
}
static void cases(void) {
    CHECK(sizeof(ptpair) == 24 && sizeof(ptjob) == 64);   // the large ordinary lists and their queue must not grow
    const ptpair pair[] = {{.vs = 1, .fs = 3}, {.vs = 1, .fs = 3}};
    reset(); plan(pair, 2, 2, 2);
    uint64_t old[2] = {g_pt[0].id, g_pt[1].id}; g_pt[0].len = 17; g_pt[1].len = 31;
    for (int i = 0; i < 10000; i++) add(1, 33, (vka_gkey){.samples = i & 1 ? 2 : 4, .a2c = i & 3, .vp_swz = i & 1, .alpha_func = i & 4 ? 5 : 3, .cfmt = {i}, .vin_u = 1});
    add(1, 3, (vka_gkey){.samples = 3});   // invalid
    ptplan a = plan(pair, 2, 7, 5);
    CHECK(a.recipes == 10000 && a.count[PT_RECIPE] == 5 && a.used == 48 && !vin_reads && probes < 32);
    CHECK(g_pt[0].id == old[0] && g_pt[1].id == old[1]);
    CHECK(has(1, 0, (vka_gkey){0}) && has(1, 0, (vka_gkey){.vp_swz = 1}));
    CHECK(has(1, 3, (vka_gkey){0}) && has(1, 3, (vka_gkey){.alpha_func = 5}) && has(1, 3, (vka_gkey){.alpha_func = 3, .a2c = 2}));
    plan(pair, 2, 7, 0);
    // A form learned with signed words keeps its part and brings the one with all of them unsigned, which the draws ask for now (vka_tbuf_words)
    reset(); add(1, 3, (vka_gkey){.samples = 1, .tex_u = {1}, .tex_s = {2}});
    plan(pair, 1, 4, 4); CHECK(has(1, 0, (vka_gkey){.tex_u = {1}, .tex_s = {2}}) && has(1, 0, (vka_gkey){.tex_u = {3}}));
    // Move both the records and the jobs after some are queued. Keep the first 511 distinct swizzles and their plain one.
    reset();
    for (int i = 1; i <= 1024; i++) add(1, 3, (vka_gkey){.samples = 1, .vp_swz = i & 511});
    a = plan(pair, 1, 513, 513); CHECK(a.count[PT_RECIPE] == 511 && a.n == 512);
    for (int i = 0; i < 512; i++) CHECK(has(1, 0, (vka_gkey){.vp_swz = i}));
    plan(pair, 1, 513, 0);
    // A completed old pass may have stored the forced shader first, under the ordinary ID. Recheck it and give the
    // new ID the same bytes to try. Leave both vertex parts and the other pixel shader untouched.
    reset(); const ptpair old_pairs[] = {{.vs = 1, .fs = 3}, {.vs = 2, .fs = 4}}; plan(old_pairs, 2, 4, 4);
    g_pt[1].len = 45; g_pt[1].check = 1; add(1, 3, (vka_gkey){.samples = 4, .a2c = 2});
    uint8_t seen[4] = {0}; CHECK(pt_jobs(&a, old_pairs, 2, 0, 1, seen));
    CHECK(a.total == 5 && a.left == 2 && a.n == 2 && a.job[0].need[1] == 2 && a.job[1].need[1] == 5);
    CHECK(g_pt[4].len == 45 && !g_pt[4].check && g_pt[4].id != g_pt[1].id);
    CHECK(pt_copies(&a) == 1 && a.job[0].need[1] == 5 && a.job[1].need[1] == 2);
    free(a.names); free(a.job);
    // A settings retry that was interrupted keeps the records already tried.
    uint8_t tried[5] = {1, 0, 1, 0, 1}, again[5] = {0}; g_pt_tried = tried;
    CHECK(pt_jobs(&a, old_pairs, 2, 1, 0, again) && a.total == 5 && a.left == 2 && a.n == 2);
    CHECK(a.job[0].need[1] == 2 && a.job[1].need[1] == 4); g_pt_tried = NULL;
    free(a.names); free(a.job);
    // The old predictor could lend a forced state to a pixel shader with no recipe of its own.
    reset(); plan(old_pairs, 2, 4, 4);
    g_pt[3].len = 48; g_pt[3].check = 1; add(1, 3, (vka_gkey){.samples = 4, .a2c = 2});
    memset(seen, 0, sizeof seen); CHECK(pt_jobs(&a, old_pairs, 2, 0, 1, seen));
    CHECK(a.left == 3 && a.n == 3 && a.job[1].need[1] == 4 && g_pt[3].len == 48);
    CHECK(!has(2, 4, (vka_gkey){.samples = 4, .a2c = 2}));   // a cache-only check of plain, no such new form
    free(a.names); free(a.job);
    memset(again, 0, sizeof again); tried[3] = 1; g_pt_tried = tried;
    CHECK(pt_jobs(&a, old_pairs, 2, 0, 1, again) && a.left == 1 && a.n == 1 && a.job[0].need[1] == 2);
    g_pt_tried = NULL; free(a.names); free(a.job);
    // A 2D layout's pixel shader gets every comparison of the alpha test, another shader none, and one whose comparison a recipe names already no second part
    reset(); uint64_t layout = 3; g_layout = &layout; g_layout_n = 1; add(1, 3, (vka_gkey){.samples = 1, .alpha_func = 5});
    a = plan(old_pairs, 2, 10, 10); CHECK(a.count[PT_ALPHA] == 6 && !a.count[PT_RECIPE]);
    for (int i = 2; i <= 7; i++) CHECK(has(1, 3, (vka_gkey){.alpha_func = i}) && !has(2, 4, (vka_gkey){.alpha_func = i}));
    CHECK(!has(1, 3, (vka_gkey){.alpha_func = 1}));
    ent[3].flags = 0; plan(old_pairs, 2, 4, 0); g_layout = NULL; g_layout_n = 0;   // (a shader without the test's constant)
    // A single exception was never lent to unrelated shaders when the usual state was plain.
    reset(); plan(old_pairs, 2, 4, 4);
    g_pt[1].len = 45; g_pt[3].len = 48;
    add(1, 3, (vka_gkey){.samples = 4, .a2c = 2});
    for (int i = 0; i < 2; i++) add(1, 0, (vka_gkey){.samples = 1});
    memset(seen, 0, sizeof seen); CHECK(pt_jobs(&a, old_pairs, 2, 0, 1, seen));
    CHECK(a.left == 2 && a.n == 2 && a.job[0].need[1] == 2 && a.job[1].need[1] == 5);
    free(a.names); free(a.job);
    reset(); V.sample_shading = 0; add(1, 4, (vka_gkey){.samples = 4, .a2c = 3, .alpha_func = 5}); plan(pair, 1, 3, 3);
    CHECK(!has(1, 4, (vka_gkey){.alpha_func = 5}));
    for (int mask = 0; mask < 8; mask++) for (int dual = 0; dual <= 1; dual++) {
        reset(); V.dual_src = dual; shs[3].lib |= mask << 1; ent[3].uint_mask = mask >> 1 & 1;   // a mixed module makes the all-integer form unneeded
        int n = 2 + !!(mask & 3) + (dual && (mask & 4));
        plan(pair, 2, n, n);
        for (int i = 1; i <= 3; i++) CHECK(has(1, 3, (vka_gkey){.fs_variant = i}) == ((mask >> (i - 1) & 1) && (i < 3 || dual) && (i > 1 || !(mask & 2))));
    }
    reset(); shs[3].lib = 7; shs[3].colour = 1; plan(pair, 2, 2, 2); CHECK(!has(1, 3, (vka_gkey){.fs_variant = 1}) && !has(1, 3, (vka_gkey){.fs_variant = 2}));   // an ordinary colour
    // At a second start of its descriptors the form has its own part, and its module is not made again to name it
    reset(); shs[3].lib = 3; whole_picks = 0;
    plan((ptpair[]){{.vs = 1, .fs = 3}, {.vs = 2, .fs = 3}}, 2, 6, 6); CHECK(has(1, 3, (vka_gkey){.fs_variant = 1}) && has(2, 3, (vka_gkey){.fs_variant = 1}) && whole_picks == 1);
    reset(); typed = 1; shs[3].tex = 1; whole_picks = 0;
    plan((ptpair[]){{.vs = 1, .fs = 3}, {.vs = 2, .fs = 3}}, 2, 6, 6); CHECK(whole_picks == 1);   // and so is one with whole-number textures
    reset(); equal_modules = 1; shs[3].lib = 15;
    a = plan(pair, 2, 3, 3); CHECK(a.links == 2 && g_pt_n == 5);   // two stored names for base and two for the same output module
    for (int i = 0; i < 4; i++) CHECK(has(1, 3, (vka_gkey){.fs_variant = i}));
    a = plan(pair, 2, 3, 0); CHECK(a.links == 2);
    for (int t = 0; t < 4; t++) {
        reset(); shs[3].twins = t;
        int n = 2 + !!(t & 1) + !!(t & 2) + (t == 3);
        for (int i = 0; i < 4; i++) add(1, 3, (vka_gkey){.samples = i & 1 ? 4 : 1, .a2c = i >> 1});
        a = plan(pair, 2, n, n); CHECK(!a.count[PT_RECIPE] && a.count[PT_BOTH] == (unsigned)(t == 3));
    }
    reset(); shs[3].twins = 3; V.props.limits.framebufferColorSampleCounts = 1;
    plan(pair, 1, 3, 3); V.props.limits.framebufferDepthSampleCounts = 5;
    CHECK(pt_samples() == 4); plan(pair, 1, 5, 2);
    reset(); shs[1].u = 1; shs[1].s = 2; plan(pair, 2, 2, 2); CHECK(!vin_reads);
    V.vin_raw = V.clip_ctl = 0; typed = 1; shs[3].tex = 3; shs[3].buf = 1;
    a = plan(pair, 2, 7, 5); CHECK(vin_reads == 1 && a.count[PT_VIN] == 2 && a.count[PT_TEXTURE] == 2 && !twins);
    CHECK(has(1, 0, (vka_gkey){.vin_u = 1, .vin_s = 2}) && !has(1, 0, (vka_gkey){.vin_u = 1, .vin_s = 1}));
    // No list for shader 4: it must still work at both starts, as before the extra forms.
    reset(); ptpair *list = malloc(sizeof *list); *list = *pair; uint32_t n = pt_any(&list, 1);
    a = plan(list, n, 5, 5);
    CHECK(a.starts == 1 && !has(2, 3, (vka_gkey){0}) && has(1, 4, (vka_gkey){0}) && has(2, 4, (vka_gkey){0}));
    free(list);
    reset(); loaded = 0; list = calloc(PT_GUESSED, sizeof *list); n = pt_any(&list, PT_GUESSED); CHECK(loaded == 4);   // every shader of the library on the workers
    a = plan(list, n, 6, 6); CHECK(a.starts == 2); free(list);
    // Shader 2 behind the pixel shaders: each of those has one part, and 2 one for both of their sizes, also where the list names one partner only.
    vka_large_last = 1; reset(); list = malloc(sizeof *list); *list = *pair; n = pt_any(&list, 1);
    a = plan(list, n, 5, 5); CHECK(!a.starts && has(1, 3, (vka_gkey){0}) && has(1, 4, (vka_gkey){0}) && !has(2, 3, (vka_gkey){0}) && !has(2, 4, (vka_gkey){0})); free(list);
    reset(); list = malloc(2 * sizeof *list); *list = *pair; list[1] = (ptpair){.vs = 2, .fs = 3}; n = pt_any(&list, 2);
    a = plan(list, n, 5, 5); CHECK(!a.starts); free(list); vka_large_last = 0;
    // A library with only vertex shaders still has depth-only draws.
    reset(); depth_only = 1; list = NULL; n = pt_any(&list, 0);
    a = plan(list, n, 2, 2); CHECK(has(1, 0, (vka_gkey){0}) && has(2, 0, (vka_gkey){0}));
    free(list); depth_only = 0;
    // Both pixel shaders are listed only at 16. A recipe or a listed partner adds 32 to just one.
    reset(); list = malloc(2 * sizeof *list); *list = *pair; list[1] = (ptpair){.vs = 1, .fs = 4}; n = pt_any(&list, 2);
    plan(list, n, 4, 4); CHECK(!has(2, 3, (vka_gkey){0}) && !has(2, 4, (vka_gkey){0}));
    add(2, 3, (vka_gkey){.samples = 1}); a = plan(list, n, 5, 1);
    CHECK(a.starts == 1 && has(2, 3, (vka_gkey){0}) && !has(2, 4, (vka_gkey){0}));
    reset(); list[0].vs = 2; a = plan(list, n, 5, 5);
    CHECK(!a.recipes && a.starts == 1 && has(1, 3, (vka_gkey){0}) && has(2, 3, (vka_gkey){0}) && !has(2, 4, (vka_gkey){0}));
    free(list);
}
// Loads through access chains from three float vec4 inputs. Unsigned arithmetic, signed through a copy, then a location used both ways.
static void inputs(void) {
    uint32_t w[] = {0x07230203, 0x10000, 0, 48, 0, 0x40047, 10, 30, 0, 0x40047, 11, 30, 1, 0x40047, 12, 30, 31,
        0x30016, 1, 32, 0x40015, 2, 32, 0, 0x40015, 3, 32, 1, 0x40017, 4, 1, 4, 0x40020, 5, 1, 4,
        0x4003b, 5, 10, 1, 0x4003b, 5, 11, 1, 0x4003b, 5, 12, 1, 0x50036, 6, 7, 0, 8,
        0x50041, 9, 13, 10, 14, 0x4003d, 1, 15, 13, 0x4007c, 2, 16, 15, 0x500c7, 2, 17, 16, 14,
        0x4003d, 4, 18, 11, 0x50051, 1, 19, 18, 1, 0x40053, 1, 20, 19, 0x4007c, 3, 21, 20, 0x4006f, 1, 22, 21,
        0x4003d, 4, 23, 12, 0x50051, 1, 24, 23, 0, 0x4007c, 2, 25, 24, 0x40070, 1, 26, 25, 0x50081, 1, 27, 24, 26};
    size_t n = sizeof w / 4; uint32_t u, s;
    vka_spv_vin_uses(w, n, &u, &s); CHECK(u == 1 && s == 2);
    vka_spv_vin_uses(w, n - 5, &u, &s); CHECK(u == 0x80000001u && s == 2);
    for (size_t i = 0; i < n; i++) { vka_spv_vin_uses(w, i, &u, &s); CHECK(!(u & s)); }
    w[3] = 0; vka_spv_vin_uses(w, n, &u, &s); CHECK(!u && !s);
}
// Go through the real store again after every interruption. An ordinary pixel name can hold the
// forced shader in an old store. Keep those bytes at their old offset under the new name.
static int passes(void *arg) { int *groups = arg; if (!g_pt_workers && *groups > 0) return 1; return (*groups)-- > 0; }   // (the first call only sizes the plan's workers)
static int prepare(int groups) {
    reads = builds = isolated = twinned = g_pt_workers = 0;
    int rc = nxhost_vk_prepare_parts(passes, &groups);
    pt_close();
    CHECK(pt_open(1) == 1);
    return rc;
}
static ptrec *stored(int v, int f, vka_gkey k) {
    uint32_t slot = *pt_find(vkpt_id(f, 100 + f, 16 * v, &k, 1, 0, 0, 0));
    CHECK(slot); return &g_pt[slot - 1];
}
static void progress(unsigned done, unsigned total, unsigned skip) {
    FILE *f = fopen("cursor.parts", "r"); unsigned d, n, s;
    CHECK(f && fscanf(f, "1 %*16s %u %u %u", &d, &n, &s) == 3 && !fclose(f));
    CHECK(d == done && n == total && s == skip);
}
static void retire_draw(uint64_t bytes) {
    CHECK(!t_part_pc[0] && !t_part_pc[1] && !t_part_raw[0] && !t_part_raw[1]);
    CHECK(parts_bytes() == bytes);
    parts_freed(bytes);
}
static void draw(vka_gkey k) {
    vka_shader *pair[VKA_NSTAGE] = {shs + 1, shs + 3}; vka_layout lay; pstate p = {0}; gpl_parts g;
    CHECK(vka_layout_of(pair, 0, &lay) && pstate_fill(&p, pair, &lay, &k));
    gpl_keys(&p, &k, &g);
    CHECK(parts_load(&p, &k, &g, 1));
    retire_draw(2 * sizeof(uint64_t));
}
static uint8_t *visited;
static void draw_stages(int gs, int tess, int fs, vka_gkey k) {
    vka_shader *sh[VKA_NSTAGE] = {shs + 1, fs ? shs + fs : NULL, gs ? shs + gs : NULL, tess == 1 ? shs + 7 : NULL, tess ? shs + 8 : NULL};
    if (gs && !tess) {
        const uint8_t nv[] = {1, 2, 2, 3, 3, 3, 4, 4, 6, 6};
        sh[2] = vka_shader_gs_input(sh[2], nv[k.topo]);
    }
    vka_layout lay; pstate p = {0}; gpl_parts g;
    CHECK(vka_layout_of(sh, 0, &lay) && pstate_fill(&p, sh, &lay, &k));
    gpl_keys(&p, &k, &g);
    CHECK(parts_load(&p, &k, &g, 1));
    if (visited) for (int i = 0; i <= !!fs; i++) {
        uint32_t slot = *pt_find(pt_name(&p, &k, &g, i));
        CHECK(slot && slot <= g_pt_n); visited[slot - 1] = 1;
    }
    retire_draw((1 + !!fs) * sizeof(uint64_t));
}
static void draw_program(int gs, int tess, vka_gkey k) { draw_stages(gs, tess, 3, k); }
static void original_pairs(vka_gkey plain) {
    const int keys[] = {1, 3, 2, 4, 4}, layouts[] = {1, 16, 1, 32, 16};
    for (int i = 0; i < 5; i++) CHECK(g_pt[i].id == vkpt_id(keys[i], 100 + keys[i], layouts[i], &plain, keys[i] > 2, 0, 0, 0));
}
static int play_pages(void) {
    int before = vka_importing; vka_importing = 0;
    int pages = vka_parts_options().raw_pages;
    vka_importing = before;
    return pages;
}
static void page_lookups(void) {
    reset(); vka_free_parts = 1;
    memset(shs + 6, 0, sizeof shs - 6 * sizeof *shs);
    FILE *f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n2 4 1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && builds == 5 && !play_pages());
    CHECK(!vka_parts_options().paired_fs);   // an older store keeps its unrestricted fragment keys
    vka_gkey plain = {.gl_depth = 1, .samples = 1, .topo = 3};
    // An existing store at its limit must not give up a playable fragment
    // to make room for its own upgrade. Use a sparse gap and a 1 MiB cap.
    g_pt_end = 1u << 20;
    uint64_t word = 3;
    CHECK(pt_store(stored(1, 3, plain), &word, 1) == 1);
    V.raw_pages = vka_parts_options().raw_pages;
    CHECK(V.raw_pages && prepare(0) == 1 && !play_pages());
    CHECK(!setenv("DM_VK_PARTS_MB", "1", 1));
    CHECK(!prepare(5) && !builds && !reads && !play_pages());
    CHECK(!unsetenv("DM_VK_PARTS_MB"));
    short_disk = 1;
    CHECK(!prepare(5) && !builds && !reads && !play_pages());
    short_disk = 0;
    heavy = 3;
    CHECK(prepare(1) == 1 && !play_pages());
    int made = builds, loaded = reads;
    V.raw_pages = play_pages();
    draw(plain);
    V.raw_pages = 1; heavy = 0;
    CHECK(!prepare(5) && builds + made == 1 && reads + loaded == 5 && play_pages());
    draw(plain);
    CHECK(!prepare(0) && !reads && !builds && g_pt_n == 5);
    // Change the code once more, this time within the same lookup mode and ID.
    page_revision = 1;
    char before[2048]; size_t len = pt_set_now(before, sizeof before - 1);
    before[len++] = '!';
    CHECK(vka_cache_replace("cache.parts.set", before, len));
    CHECK(!prepare(5) && builds == 1 && reads == 5 && g_pt_n == 6);
    // A stop can leave the checkpoint on disk but cut off the replacement's index
    // record. Only the four unchanged records are still known to fit.
    CHECK(vka_cache_replace("cache.parts.set", before, len));
    CHECK(!pt_tried_open(0));
    for (uint32_t i = 0; i < g_pt_n; i++) if (*pt_find(g_pt[i].id) == i + 1) pt_tried(&g_pt[i]);
    pt_tried_close(0);
    CHECK(!ftruncate(g_pt_ix, sizeof(vkpt_hdr) + 5 * sizeof(ptrec)));
    CHECK(!prepare(5) && builds == 1 && reads == 1 && play_pages());
    CHECK(!prepare(0) && !reads && !builds && g_pt_n == 6);
    // A setting changes the same part's code: one new part. Switched back, and on again, both are still there.
    for (int i = 0; i < 4; i++) {
        page_revision = 2 + i % 2;
        CHECK(vka_cache_replace("cache.parts.set", before, len));
        CHECK(!prepare(5) && builds == (i < 2) && play_pages());
        draw(plain);
        CHECK(!prepare(0) && !reads && !builds);
        if (i) { page_revision = 3 - i % 2; draw(plain); page_revision = 2 + i % 2; }   // a start before the next pass: the other setting's part is found too
    }
    // A compile option of the driver that changes no part throws none away, and its first pass makes none.
    uint32_t parts = g_pt_n;
    for (int i = 0; i < 2; i++) {
        CHECK(!(i ? unsetenv("TU_DEBUG") : setenv("TU_DEBUG", "fp16,forcecb", 1)));
        CHECK(!prepare(5) && !builds && reads == 5 && g_pt_n == parts);
        CHECK(!prepare(0) && !builds && !reads);
    }
    page_revision = 0;
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("source-programs.tsv") && !unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
static void paired_fragment(void) {
    reset(); vka_free_parts = 0;
    vka_gkey k = {.gl_depth = 1, .samples = 1, .topo = 3};
    vka_shader *sh[VKA_NSTAGE] = {shs + 2, shs + 3};
    uint64_t full = pt_id(sh, 32, &k, 1, 0), vertex = pt_id(sh, 1, &k, 0, 0);
    vka_importing = 1;
    V.paired_fs = vka_parts_options().paired_fs;
    uint64_t pair = pt_id(sh, 32, &k, 1, 0);
    CHECK(pair != full && vertex == pt_id(sh, 1, &k, 0, 0));
    for (int i = 2; i < VKA_NSTAGE; i++) {
        sh[i] = shs + 6;
        CHECK(full == pt_id(sh, 32, &k, 1, 0));
        sh[i] = NULL;
    }
    // Both partners need this fragment, at the same layout. Reopen the store
    // and link each one with its own driver key, with no recompilation.
    FILE *f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n2 3 1\n", f) >= 0 && !fclose(f));
    f = fopen("stage-programs.tsv", "w"); CHECK(f && fputs("1\t6\t0\t0\t3\t1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && *pt_find(pair) && *pt_find(full));
    CHECK(vka_parts_options().paired_fs);
    CHECK(!prepare(0) && !builds && !reads);
    vka_importing = 0;
    CHECK(vka_parts_options().paired_fs);
    vka_importing = 1;
    draw(k); draw_program(6, 0, k);
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("source-programs.tsv") && !unlink("stage-programs.tsv") && !unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
// An update of a complete ordinary store. No named stages or draw history.
static void unnamed_geometry(void) {
    reset(); vka_free_parts = 1; V.paired_fs = 1;
    FILE *f = fopen("stage-programs.tsv", "w"); CHECK(f && !fclose(f));
    CHECK(!prepare(5) && builds == 6 && g_pt_n == 6);
    ptrec old[6]; memcpy(old, g_pt, sizeof old);
    // A real geometry module that passes the selftest vertex shader's colour through to the fragment shader.
    uint32_t copied, nulled; size_t n; char err[128];
    uint32_t *g = vka_spv_gs_link(SPV_PASS_GEOM, sizeof SPV_PASS_GEOM / 4, SPV_TRI_VERT, sizeof SPV_TRI_VERT / 4,
                                  SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, &copied, &nulled, &n, err, sizeof err);
    CHECK(g && copied == 1 && !nulled);
    const dmsh_vk_header header = {.entry_count = 3};
    const dmsh_vk_entry entries[] = {{.key = 1, .mod_count = 1}, {.key = 3, .stage = DMSH_VK_STAGE_FS, .mod_count = 1, .mod = 1},
                                     {.key = 6, .stage = DMSH_VK_STAGE_GS, .mod_count = 1, .mod = 2}};
    const dmsh_vk_module mods[] = {{.size = sizeof SPV_TRI_VERT}, {.off = sizeof SPV_TRI_VERT, .size = sizeof SPV_TRI_FRAG},
                                   {.off = sizeof SPV_TRI_VERT + sizeof SPV_TRI_FRAG, .size = n * 4}};
    uint8_t *blob = malloc(mods[2].off + n * 4); CHECK(blob);
    memcpy(blob, SPV_TRI_VERT, mods[0].size); memcpy(blob + mods[1].off, SPV_TRI_FRAG, mods[1].size); memcpy(blob + mods[2].off, g, n * 4); free(g);
    discovery = (vka_shlib){.h = &header, .ent = entries, .geometry = 1, .mod = mods, .blob = blob};
    CHECK(prepare(0) == 1 && !builds && !reads && g_pt_n == 6 && pt_forms_done(0) >> 63 && !discovery.interfaces);
    CHECK(!prepare(5) && builds == 2 && !reads && g_pt_n == 8);
    uint64_t done = pt_forms_done(0);
    CHECK(!memcmp(old, g_pt, sizeof old) && done >> 63 && !discovery.interfaces);
    vka_gkey plain = {.gl_depth = 1, .samples = 1, .topo = 3};
    draw(plain); draw_program(6, 0, plain);
    CHECK(!prepare(0) && !builds && !reads && g_pt_n == 8 && pt_forms_done(0) == done);
    // No search where a part depends on its whole program. With free parts it keeps the smaller input primitives.
    vka_free_parts = 0; shs[6].gs_min = 1;
    CHECK(pt_geo_begin() && !discovery.interfaces);
    vka_free_parts = 1;
    CHECK(!prepare(5) && builds == 2 && g_pt_n == 10 && !memcmp(old, g_pt, sizeof old));
    f = fopen("stage-programs.tsv", "w"); CHECK(f && fputs("1\t6\t0\t0\t3\t1\n", f) >= 0 && !fclose(f));
    CHECK(pt_geo_begin() && !discovery.interfaces);   // named programs take precedence
    vka_shlib_close(&discovery); free(blob); vka_free_parts = 1;
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("stage-programs.tsv") && !unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
// Every vertex shader that feeds the geometry shader gets its part, and every pixel shader that follows one at each
// descriptor start, without a part for each vertex shader with each pixel shader.
static void crowded_geometry(void) {
    reset();
    enum { VERTICES = PT_WARM + 32, PIXELS = 160, N = 1 + VERTICES + PIXELS + 1 };
    const dmsh_vk_header h = {.entry_count = N};
    vka_stage_io *io = calloc(N, sizeof *io); CHECK(io);
    discovery = (vka_shlib){.h = &h, .ent = ent + FIRST, .geometry = 1, .interfaces = io};
    vka_spv_slots out = {.loc = 1, .lane = {1}};
    io[0] = (vka_stage_io){.in = {.loc = 2, .lane = {2, 2, 2, 2}}, .out = out, .valid = 1, .layer = 1};
    for (int i = 0; i < N; i++) {
        int k = FIRST + i;
        ent[k] = (dmsh_vk_entry){.key = k, .stage = i ? i <= VERTICES ? DMSH_VK_STAGE_VS : DMSH_VK_STAGE_FS : DMSH_VK_STAGE_GS};
        shs[k] = (vka_shader){.key = k, .chash = 100 + k, .e = ent + k, .lib = 1};
        if (i > VERTICES) io[i] = (vka_stage_io){.in = out, .valid = 1, .colour = 1, .layer = i == N - 1};
        // Geometry loads the middle vec4. The vertex writes xyz there and has another output on each side.
        else if (i) io[i] = (vka_stage_io){.out = {.loc = 7, .lane = {7, 2, 2}}, .valid = 1};
    }
    CHECK(!feeds(&(vka_stage_io){.position = 1, .out = io[1].out}, io));
    CHECK(!feeds(&(vka_stage_io){.out = out}, io));
    CHECK(!feeds(&(vka_stage_io){.out = {.loc = 2, .lane = {2, 2}}}, io));   // two missing components
    CHECK(!follows(io, &(vka_stage_io){.in = {.loc = 1, .lane = {0, 1}}}));
    CHECK(!follows(io, &(vka_stage_io){.layer = 1}));
    CHECK(!follows(io, &(vka_stage_io){.depth = 1}));
    vka_stage_io layer = {.layer = 1, .position = 1, .out = out};
    CHECK(follows(&layer, &(vka_stage_io){.colour = 1}));
    CHECK(!follows(&layer, &(vka_stage_io){.colour = 1, .builtin = 1}));
    add(1, 3, (vka_gkey){.gl_depth = 1, .samples = 1, .topo = 3});
    ((pwrec *)g_pw_load)->key[2] = 6;
    ptplan a; warmed = 0; CHECK(pt_jobs(&a, NULL, 0, 0, 0, NULL) && warmed == VERTICES);
    CHECK(a.total == 2 + VERTICES + 2 * (PIXELS + 1) && a.left == a.total && a.job[0].p.vs == 1 && a.job[0].p.extra);
    int layers = 0;
    for (uint32_t i = 0; i < a.n; i++) layers += a.job[i].p.fs == FIRST + N - 1 && a.job[i].need[1];
    CHECK(layers == 2);
    uint64_t stamp = a.staged; free(a.names); free(a.job);
    uint8_t *seen = calloc(g_pt_n, 1); CHECK(seen && pt_jobs(&a, NULL, 0, 0, 0, seen));
    CHECK(!a.left && a.staged == stamp && a.total == 2 + VERTICES + 2 * (PIXELS + 1));
    free(a.names); free(a.job); free(seen);
    // Geometry with no user outputs can draw without a pixel shader. The
    // vertex still writes a trailing varying unused by this pass.
    pt_close(); g_pt_cap = 4; g_pt = calloc(2, sizeof *g_pt); g_pt_slot = calloc(g_pt_cap, sizeof *g_pt_slot);
    g_pw_load_len = g_pw_load_n = 0;
    io[0].out = (vka_spv_slots){0};
    CHECK(pt_jobs(&a, NULL, 0, 0, 0, NULL) && a.total == VERTICES && a.n == VERTICES);
    for (uint32_t i = 0; i < a.n; i++) CHECK(a.job[i].need[0] && !a.job[i].p.fs);
    free(a.names); free(a.job); vka_shlib_close(&discovery); pt_close();
}
static void stages(void) {
    reset(); vka_free_parts = 1;
    memset(shs + 6, 0, sizeof shs - 6 * sizeof *shs);   // a library with no geometry or tessellation
    FILE *f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n2 4 1\n", f) >= 0 && !fclose(f));
    // Old order, including pt_any's unlisted smaller start for pixel 4. No knowledge of other stages.
    vka_gkey plain = {.gl_depth = 1, .samples = 1, .topo = 3};
    CHECK(!prepare(5) && builds == 5 && g_pt_n == 5);
    original_pairs(plain);
    ptrec old[5]; memcpy(old, g_pt, sizeof old);
    f = fopen("stage-programs.tsv", "w");
    CHECK(f && fputs("1\t6\t0\t0\t3\t1\n", f) >= 0 && !fclose(f));   // list from another build
    CHECK(!prepare(0) && !builds && !reads && g_pt_n == 5 && !memcmp(old, g_pt, sizeof old));
    draw(plain);
    reset();
    f = fopen("stage-programs.tsv", "w");
    CHECK(f && fputs("1\t6\t0\t0\t4\t4294967296\n1\t6\t0\t0\t4\t0\n10000000000000001\t6\t0\t0\t4\t1\n", f) >= 0);
    for (int i = 0; i < 200; i++) CHECK(fputc('1', f) != EOF);
    CHECK(fputs("\n1\t4\t1\n1\t6\t0\t0\t4\t1", f) >= 0 && !fputc(0, f) && fputs("junk\n", f) >= 0);
    // The only good row for geometry 6 immediately follows the embedded NUL.
    CHECK(fputs("1\t6\t0\t0\t3\t1\n1\t0\t7\t8\t3\t1\n1\t9\t0\t0\t3\t1\n"
                     "1\t9\t0\t0\t3\t2\n1\ta\t0\t0\t3\t1\n1\tb\t0\t0\t3\t1\n"
                     "1\t7\t0\t0\t3\t1\n1\t6\t7\t0\t3\t1\n1\tff\t0\t0\t3\t1\n"
                     "1\t6\t0\t0\t4\t1junk\n1\t6\t0\t0\t4\t1", f) >= 0 && !fclose(f));
    // Two geometry and two patch libraries, one pixel shader at two more starts. Bad, feedback and writing programs add nothing.
    CHECK(prepare(0) == 1 && !builds && !reads && g_pt_n == 5 && (uint64_t)pt_forms_done(0) >> 63);
    CHECK(!prepare(5) && builds == 6 && !reads && g_pt_n == 11);
    CHECK(!memcmp(old, g_pt, sizeof old) && stored(2, 3, plain)->len && stored(3, 3, plain)->len);
    draw(plain); draw_program(6, 0, plain); draw_program(9, 0, plain);
    vka_gkey patch = plain; patch.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; patch.patch_cp = 3;
    draw_program(0, 1, patch); patch.patch_cp = 4; draw_program(0, 1, patch);
    CHECK(!prepare(0) && !builds && !reads);
    shs[6].gs_min = 1;
    CHECK(!prepare(5) && builds == 2 && !reads && g_pt_n == 13 && !memcmp(old, g_pt, sizeof old));
    vka_gkey point = plain, line = plain; point.topo = 0; line.topo = 1;
    draw_program(6, 0, point); draw_program(6, 0, line); draw_program(6, 0, plain);
    // A recipe can name a program and its state without either list. Do not reclaim by it.
    CHECK(!unlink("stage-programs.tsv") && !unlink("source-programs.tsv"));
    patch.patch_cp = 4; patch.tex_u[2] = 2;
    add(1, 3, patch); pwrec *r = (pwrec *)g_pw_load; r->key[3] = 7; r->key[4] = 8;
    for (int i = 0; i < 3; i++) {   // old records of an instanced program, a writer and tessellation without a patch topology
        size_t at = g_pw_load_len; vka_gkey k = plain; k.gs_fx = i == 1;
        add(1, 4, k); r = (pwrec *)(g_pw_load + at); r->key[2] = 6;
        if (!i) r->inst[1] = 1;
        if (i == 2) r->key[4] = 8;
    }
    CHECK(!prepare(5) && builds == 1 && !reads && g_pt_n == 14);
    draw_program(0, 1, patch); draw_program(6, 0, point);
    CHECK(!prepare(0) && !builds && !reads);
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("cursor.parts") && !unlink("cursor.parts.forms"));
    // A worker selecting different code cannot poison a planned name, nor end the preparation: play makes that part.
    reset(); vka_free_parts = 0; change_module = 2;
    f = fopen("stage-programs.tsv", "w"); CHECK(f && fputs("1\t9\t0\t0\t0\t1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && !builds && g_pt_n == 1 && !g_pt[0].len);
    CHECK(!prepare(0) && !builds);
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set") && !unlink("stage-programs.tsv"));
    CHECK(!unlink("cursor.parts") && !unlink("cursor.parts.forms"));
    // A store which has only seen pairs still drops obsolete parts even if the library also contains geometry.
    reset(); vka_free_parts = 0;
    f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n2 4 1\n1 4 1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && builds == 5 && g_pt_n == 5);
    f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(0) && !builds && !reads && g_pt_n == 2);
    // If only a recipe supplied the geometry stage, losing that recipe must keep its parts too.
    shs[6].gs_min = 1;
    add(1, 3, plain); ((pwrec *)g_pw_load)->key[2] = 6;
    CHECK(!prepare(5) && builds == 4 && !reads && g_pt_n == 6);
    g_pw_load_len = g_pw_load_n = 0;
    CHECK(!prepare(0) && !builds && !reads && g_pt_n == 6);
    draw_program(6, 0, point); draw_program(6, 0, line); draw_program(6, 0, plain);
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set") && !unlink("source-programs.tsv"));
    CHECK(!unlink("cursor.parts") && !unlink("cursor.parts.forms"));
    // The stage list on its own, including the cost of all three primitive sizes and one shared pixel part.
    reset(); shs[6].gs_min = 1; vka_free_parts = 0;
    f = fopen("stage-programs.tsv", "w"); CHECK(f && fputs("1\t6\t0\t0\t3\t1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && builds == 4 && g_pt_n == 4);
    CHECK(sizeof(ptrec) == 40 && g_pt_end == g_pt[0].len + g_pt[1].len + g_pt[2].len + g_pt[3].len);
    printf("one geometry program: %u parts, %zu index bytes, %llu bytes of compressed mock caches\n", g_pt_n, g_pt_n * sizeof(ptrec), (unsigned long long)g_pt_end);
    draw_program(6, 0, point); draw_program(6, 0, line); draw_program(6, 0, plain);
    // The point part's bytes are bad. Defer that draw and keep using the triangle and pixel parts.
    vka_shader *sh[VKA_NSTAGE] = {shs + 1, shs + 3, vka_shader_gs_input(shs + 6, 1)};
    vka_layout lay; pstate p = {0}; gpl_parts g;
    CHECK(vka_layout_of(sh, 0, &lay) && pstate_fill(&p, sh, &lay, &point));
    gpl_keys(&p, &point, &g);
    uint32_t slot = *pt_find(pt_name(&p, &point, &g, 0)); CHECK(slot);
    off_t off = (off_t)g_pt[slot - 1].off; uint8_t byte; uint64_t bad = g_pt_bad;
    CHECK(pread(g_pt_fd, &byte, 1, off) == 1 && pwrite(g_pt_fd, (uint8_t[]){byte ^ 1}, 1, off) == 1);
    CHECK(!parts_load(&p, &point, &g, 1) && g_pt_bad == bad + 1);
    CHECK(!t_part_pc[0] && !t_part_pc[1] && !t_part_raw[0] && !t_part_raw[1] && !parts_bytes());
    draw_program(6, 0, plain);
    CHECK(pwrite(g_pt_fd, &byte, 1, off) == 1);
    CHECK(!prepare(0) && !builds && !reads);
    draw_program(6, 0, point);
    f = fopen("stage-programs.tsv", "a"); CHECK(f && fputs("1\t9\t0\t0\t0\t1\n1\t0\t0\t8\t3\t1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && builds == 3 && g_pt_n == 7);
    draw_stages(9, 0, 0, plain);
    patch.patch_cp = 3; patch.tex_u[2] = 0; draw_stages(0, 2, 3, patch);
    patch.patch_cp = 4; draw_stages(0, 2, 3, patch);
    // A recording can supply another patch size. The generated and supplied controls stay distinct.
    patch.patch_cp = 8; add(1, 3, patch); ((pwrec *)g_pw_load)->key[4] = 8;
    CHECK(!prepare(5) && builds == 1 && !reads && g_pt_n == 8);
    draw_stages(0, 2, 3, patch);
    CHECK(!prepare(0) && !builds && !reads);
    // Geometry inputs large enough for adjacency. Keep the original triangles too.
    shs[9].gs_min = 4;
    CHECK(!prepare(5) && builds == 1 && !reads && g_pt_n == 9);
    draw_stages(9, 0, 0, plain);
    draw_stages(9, 0, 0, (vka_gkey){.samples = 1, .topo = 6});
    shs[9].gs_min = 6;
    CHECK(!prepare(5) && builds == 1 && !reads && g_pt_n == 10);
    draw_stages(9, 0, 0, (vka_gkey){.samples = 1, .topo = 9});
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set") && !unlink("stage-programs.tsv"));
    CHECK(!unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
static void stage_forms(void) {
    reset(); vka_free_parts = V.clip_ctl = 0; typed = 1;
    shs[6].gs_min = 1; ent[6].flags = DMSH_VK_F_GL_DEPTH;
    shs[6].tex = 3; shs[6].buf = 1; shs[8].tex = 4;
    shs[3].lib |= 1 << DMSH_VK_MOD_UINT;
    FILE *f = fopen("stage-programs.tsv", "w");
    CHECK(f && fputs("1\t6\t7\t8\t3\t1\n1\t6\t7\t8\t4\t1\n", f) >= 0 && !fclose(f));
    // Two linked geometry modules, three texture forms, both depth conventions. Tessellation supplies the primitive.
    // Three pixel parts (plain twice, one unsigned). The module for the last stage is at index four.
    CHECK(!prepare(5) && builds == 2 * (3 * 2 + 1) + 3 && g_pt_n == 17);
    for (int fs = 3; fs <= 4; fs++) for (int depth = 0; depth < 2; depth++) {
        vka_gkey k = {.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, .patch_cp = 3, .gl_depth = depth, .samples = 1};
        draw_stages(6, 1, fs, k);
        if (fs == 3) k.fs_variant = DMSH_VK_MOD_UINT;
        k.tex_u[3] = 1; draw_stages(6, 1, fs, k);
        k.tex_u[3] = 3; k.tex_u[2] = 4; draw_stages(6, 1, fs, k);
    }
    CHECK(!prepare(0) && !builds && !reads);
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set") && !unlink("stage-programs.tsv"));
    CHECK(!unlink("cursor.parts") && !unlink("cursor.parts.forms"));
    // All inferred forms at once. Per primitive, two depth conventions for plain, two texture masks
    // and vertex inputs. One pixel start for plain, two masks, three outputs, three twins and six alpha tests.
    reset(); V.clip_ctl = V.vin_raw = 0; typed = 1;
    ent[6].flags = DMSH_VK_F_GL_DEPTH; shs[6].gs_min = 1; shs[1].u = 2;
    shs[3].tex = shs[6].tex = 3; shs[3].buf = shs[6].buf = 1;
    shs[3].lib = 15; shs[3].twins = VKPT_LATE | VKPT_CENTROID;
    f = fopen("stage-programs.tsv", "w"); CHECK(f && fputs("1\t6\t0\t0\t3\t1\n", f) >= 0 && !fclose(f));
    f = fopen("layout-shaders.tsv", "w"); CHECK(f && fputs("3\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && builds == 3 * 8 + 15 && g_pt_n == 39);
    printf("one geometry program with all forms: %u parts, %zu index bytes, %llu bytes of compressed mock caches\n", g_pt_n, g_pt_n * sizeof(ptrec), (unsigned long long)g_pt_end);
    CHECK(!prepare(0) && !builds && !reads);
    // Visit every stored name with draw state, checking both the lookup and the bytes accepted by the driver.
    uint8_t hit[39] = {0}; visited = hit;
    for (int topo = 0; topo <= 3; topo++) for (int gl = 0; gl <= 1; gl++) {
        vka_gkey k = {.topo = topo, .gl_depth = gl, .samples = 1};
        draw_program(6, 0, k);
        k.tex_u[3] = k.tex_u[4] = 1; draw_program(6, 0, k);
        k.tex_u[3] = k.tex_u[4] = 3; draw_program(6, 0, k);
        k.tex_u[3] = k.tex_u[4] = 0; k.vin_u = 2; draw_program(6, 0, k);
    }
    for (int v = DMSH_VK_MOD_UINT; v <= DMSH_VK_MOD_DUAL; v++)
        draw_program(6, 0, (vka_gkey){.topo = 3, .samples = 1, .fs_variant = v});
    for (int i = 1; i <= 3; i++) draw_program(6, 0, (vka_gkey){.topo = 3, .samples = (i & 1) + 1, .a2c = i >> 1});
    for (int a = 2; a <= 7; a++) draw_program(6, 0, (vka_gkey){.topo = 3, .samples = 1, .alpha_func = a});
    for (uint32_t i = 0; i < g_pt_n; i++) CHECK(hit[i]);
    visited = NULL;
    draw_program(6, 0, (vka_gkey){.samples = 1, .vin_u = 2, .alpha_func = 4});
    draw_program(6, 0, (vka_gkey){.samples = 1, .topo = 2, .tex_u = {[3] = 1, [4] = 1}});
    draw_program(6, 0, (vka_gkey){.samples = 1, .topo = 3, .gl_depth = 1, .tex_u = {[3] = 3, [4] = 3}});
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set") && !unlink("stage-programs.tsv"));
    CHECK(!unlink("layout-shaders.tsv") && !unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
// Replacing every name, even with the same number of valid rows, cannot make an older list obsolete.
static void replaced(void) {
    reset(); vka_free_parts = 1;
    FILE *f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n2 4 1\n", f) >= 0 && !fclose(f));
    for (int j = 0; j < 2; j++) {
        f = fopen("stage-programs.tsv", "w"); CHECK(f);
        for (int i = FIRST + j * 40; i < FIRST + j * 40 + 40; i++) {
            ent[i].stage = DMSH_VK_STAGE_GS;
            shs[i] = (vka_shader){.key = i, .chash = 100 + i, .e = ent + i, .lib = 1};
            CHECK(fprintf(f, "1\t%016x\t0\t0\t3\t1\n", i) > 0);
        }
        CHECK(!fclose(f) && !prepare(5) && !reads && builds == (j ? 40 : 46));
    }
    CHECK(g_pt_n == 86);
    for (int i = FIRST; i < FIRST + 80; i++) draw_program(i, 0, (vka_gkey){.samples = 1, .topo = 3, .gl_depth = 1});
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("source-programs.tsv") && !unlink("stage-programs.tsv") && !unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
// Shortening only the pair list must not retire earlier pairs in a mixed store.
static void shorter_pairs(void) {
    reset(); vka_free_parts = 0;
    FILE *f = fopen("source-programs.tsv", "w"); CHECK(f);
    for (int i = FIRST; i < FIRST + 40; i++) {
        shs[i] = (vka_shader){.key = i, .chash = 100 + i, .e = ent + i, .lib = 1};
        CHECK(fprintf(f, "%x 3 1\n", i) > 0);
    }
    CHECK(!fclose(f));
    f = fopen("stage-programs.tsv", "w"); CHECK(f && fputs("1\t6\t0\t0\t3\t1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && builds == 82 && g_pt_n == 82);
    f = fopen("source-programs.tsv", "w"); CHECK(f && fprintf(f, "%x 3 1\n", FIRST) > 0 && !fclose(f));
    for (int i = 0; i < 2; i++) CHECK(!prepare(0) && !builds && !reads && g_pt_n == 82);
    CHECK(stored(FIRST + 39, 3, (vka_gkey){.samples = 1})->len);
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("source-programs.tsv") && !unlink("stage-programs.tsv") && !unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
static void bounded(void) {
    reset(); vka_free_parts = 1;
    FILE *f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n2 4 1\n", f) >= 0 && !fclose(f));
    f = fopen("stage-programs.tsv", "w"); CHECK(f);
    for (int i = FIRST; i < FIRST + MANY; i++) {
        ent[i].stage = DMSH_VK_STAGE_GS;
        shs[i] = (vka_shader){.key = i, .chash = 100 + i, .e = ent + i, .lib = 1};
        CHECK(fprintf(f, "1\t%016x\t0\t0\t3\t1\n", i) > 0);
    }
    CHECK(!fclose(f));
    // Every geometry shader can draw points, lines and triangles and has an extra depth convention.
    V.clip_ctl = 0;
    for (int i = FIRST; i < FIRST + MANY; i++) { ent[i].flags = DMSH_VK_F_GL_DEPTH; shs[i].gs_min = 1; }
    ent[1].flags = 0;
    const int total = 5 + 4096, forms = total - 6 - 3 * MANY;
    CHECK(prepare(1) == 1 && builds == 5 && g_pt_n == 5);
    CHECK(prepare(1) == 1 && builds == MANY + 1 && g_pt_n == 6 + MANY && !reads);
    CHECK(prepare(1) == 1 && builds == 2 * MANY && g_pt_n == 6 + 3 * MANY && !reads);
    CHECK(!prepare(1) && builds == forms && (int)g_pt_n == total && !reads);
    vka_gkey plain = {.gl_depth = 1, .samples = 1, .topo = 3};
    original_pairs(plain);
    uint64_t end = g_pt_end;
    CHECK(!prepare(0) && !builds && !reads && (int)g_pt_n == total && g_pt_end == end);
    for (int i = FIRST; i < FIRST + MANY; i++) {
        draw_program(i, 0, plain);
        draw_program(i, 0, (vka_gkey){.gl_depth = 1, .samples = 1});
        draw_program(i, 0, (vka_gkey){.gl_depth = 1, .samples = 1, .topo = 1});
    }
    vka_gkey rare = plain; rare.gl_depth = 0;
    for (int i = FIRST; i < FIRST + MANY; i++) draw_program(i, 0, rare);   // the triangles come before the points and lines
    rare.topo = 0;
    vka_shader *next[VKA_NSTAGE] = {shs + 1, shs + 3, vka_shader_gs_input(shs + FIRST + MANY - 1, 1)}; vka_layout lay; pstate p = {0}; gpl_parts g;
    CHECK(vka_layout_of(next, 0, &lay) && pstate_fill(&p, next, &lay, &rare));
    gpl_keys(&p, &rare, &g);
    int missed = g_late[LATE_ABSENT];
    CHECK(!parts_load(&p, &rare, &g, 1) && !parts_bytes() && g_late[LATE_ABSENT] == missed + 1);
    // A lost or damaged stage list must not make the previous pass look obsolete.
    CHECK(!unlink("stage-programs.tsv"));
    CHECK(!prepare(0) && !builds && !reads && (int)g_pt_n == total && g_pt_end == end);
    // With the very same programs in the recording instead, the cutoff is at the same part.
    for (int i = FIRST; i < FIRST + MANY; i++) {
        size_t at = g_pw_load_len; add(1, 3, plain);
        ((pwrec *)(g_pw_load + at))->key[2] = i;
    }
    CHECK(!prepare(0) && !builds && !reads && (int)g_pt_n == total && g_pt_end == end);
    g_pw_load_len = g_pw_load_n = 0;
    f = fopen("stage-programs.tsv", "w"); CHECK(f && fprintf(f, "1\t%x\t0\t0\t3\t1\n", FIRST + MANY - 1) > 0 && !fclose(f));
    // The shorter list has room for two previously unrequested depth variants, with every old name intact.
    CHECK(!prepare(5) && builds == 2 && !reads && (int)g_pt_n == total + 2);
    CHECK(!prepare(0) && !builds && !reads && (int)g_pt_n == total + 2);
    draw_program(FIRST + MANY - 1, 0, (vka_gkey){.samples = 1});
    draw_program(FIRST + MANY - 1, 0, (vka_gkey){.samples = 1, .topo = 1});
    f = fopen("stage-programs.tsv", "w"); CHECK(f && fputs("1\t6\t0\t0\t3\t1\nbroken", f) >= 0 && !fclose(f));
    CHECK(!prepare(5) && builds == 1 && !reads && (int)g_pt_n == total + 3);
    draw_program(FIRST, 0, plain);
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("source-programs.tsv") && !unlink("stage-programs.tsv") && !unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
// With even the plain names over budget, newer passes must stop at the very same row.
static void overflow(void) {
    reset(); vka_free_parts = 0; V.clip_ctl = 0;
    FILE *f = fopen("stage-programs.tsv", "w"); CHECK(f);
    for (int i = FIRST; i < FIRST + OVER; i++) {
        ent[i].stage = DMSH_VK_STAGE_GS; ent[i].flags = DMSH_VK_F_GL_DEPTH;
        shs[i] = (vka_shader){.key = i, .chash = 100 + i, .e = ent + i, .lib = 1, .gs_min = 1};
        CHECK(fprintf(f, "1\t%016x\t0\t0\t3\t1\n", i) > 0);
    }
    CHECK(!fclose(f) && !prepare(1) && builds == 4096 && g_pt_n == 4096);
    vka_gkey plain = {.samples = 1, .topo = 3, .gl_depth = 1};
    draw_program(FIRST, 0, plain); draw_program(FIRST + 4094, 0, plain);
    CHECK(!prepare(0) && !builds && !reads && g_pt_n == 4096);
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("stage-programs.tsv") && !unlink("cursor.parts") && !unlink("cursor.parts.forms"));
}
static void compact(const char *stop) {
    uint8_t *used = calloc(g_pt_n, 1); CHECK(used);
    for (uint32_t i = 0; i < g_pt_n; i++) used[i] = *pt_find(g_pt[i].id) == i + 1;
    stop_before = stop;
    if (!setjmp(stopped)) { CHECK(pt_compact(used, 1) == 1); CHECK(!stop); }
    else { stop_before = NULL; CHECK(pt_open(0) == 1 && g_pt_n); }
    free(used);
}
static void cut_short(const char *name) {
    int fd = open(name, O_WRONLY | O_APPEND);
    CHECK(fd >= 0 && write(fd, "cut", 3) == 3 && !close(fd));
}
// An old store that never held the right bytes: they are not left behind in the file either
static int wrong(ptrec *r, VkPipelineCache c) {
    const uint8_t zero[64] = {0}; CHECK(r->len && r->len <= sizeof zero && pwrite(g_pt_fd, zero, r->len, (off_t)r->off) == (ssize_t)r->len);
    return pt_store(r, c, 1) == 1;
}
static void files(void) {
    char dir[1024]; snprintf(dir, sizeof dir, "%s/forms.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : ".");
    int cwd = open(".", O_RDONLY); CHECK(cwd >= 0 && mkdtemp(dir) && !chdir(dir));
    setenv("DM_VK_PARTS", "1", 1); setenv("DM_VK_IMPORT_PROGRESS", "cursor", 1);
    // The header write accepts a prefix, then runs out of space. Never sign off on an empty store.
    reset(); vka_free_parts = 1;
    int tries = 5; space_error = ENOSPC;
    CHECK(nxhost_vk_prepare_parts(passes, &tries) == -ENOSPC && access("cursor.parts", F_OK));
    space_error = vka_cache_full = 0;   // a fresh compiler after the user made room
    // Two vertex-only jobs borrow pixel 3. Four pixel-only jobs borrow vertex 1 or 2.
    // Isolate only the jobs that actually submit the slow vertex or interrupted pixel.
    for (heavy = 1; heavy <= 3; heavy += 2) {
        reset(); vka_free_parts = 1;
        module_reads[0] = module_reads[1] = 0;
        CHECK(!prepare(8) && builds == 6 && !reads);
        CHECK(module_reads[0] == 2 && module_reads[1] == 4);   // borrowed stages supply layout, no module
        CHECK(isolated == (heavy == 1 ? 1 : 2));
        CHECK(!prepare(0) && !builds && !reads);
        pt_close();
        CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
        CHECK(!unlink("cursor.parts") && !unlink("cursor.parts.forms"));
    }
    heavy = 0;
    FILE *f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n2 4 1\n", f) >= 0 && !fclose(f));
    reset(); typed = 1; vka_free_parts = 0;
    // Memory pressure is a pause. Do not record a permanent driver refusal, or drop a request.
    no_state = 1; CHECK(prepare(5) == 1 && !g_pt_n && !builds);
    no_state = 0;
    heavy = 1;
    CHECK(prepare(1) == 1 && builds == 2 && isolated == 2);   // both stages in a real pair
    // The last two parts were accepted but the error surfaced only on sync. Keep the record open.
    sync_error = ENOSPC;
    CHECK(prepare(1) == -ENOSPC && builds == 2 && !isolated && !reads); progress(2, 4, 0);
    sync_error = vka_cache_full = 0;
    // The parts reached disk, but the last progress record cannot replace the earlier partial count.
    CHECK(!mkdir("cursor.parts.tmp", 0700));
    CHECK(prepare(0) == -3 && !builds && !reads); progress(2, 4, 0);
    CHECK(!rmdir("cursor.parts.tmp"));
    CHECK(!prepare(0) && !builds && !reads); progress(4, 4, 0);
    heavy = 0;
    // A temporary failure to read the index says nothing about its contents.
    no_index = 1; pt_open_play(); progress(4, 4, 0);
    int groups = 5; CHECK(nxhost_vk_prepare_parts(passes, &groups) == 1); progress(4, 4, 0);
    no_index = 0;
    // A partial pair list must not replace completed progress or select parts to discard.
    for (int i = 1; i <= 2; i++) {
        vka_free_parts = i == 2; fail_grow = i;   // reading the list, then adding the library
        CHECK(prepare(5) == 1 && !builds && !reads && g_pt_n == 4);
        progress(4, 4, 0);
    }
    vka_free_parts = 0;
    no_state = 1; shs[3].lib = 3;
    CHECK(prepare(5) == 1 && g_pt_n == 4 && !builds && !held); progress(4, 4, 0);
    no_state = 0; shs[3].lib = 1;
    vka_shader *pair[VKA_NSTAGE] = {shs + 1, shs + 3}; int before = probes;
    CHECK(parts_has(pair, 16, &(vka_gkey){.samples = 4, .a2c = 1}));
    CHECK(!parts_has(pair, 32, &(vka_gkey){.samples = 4, .a2c = 1}));
    CHECK(probes == before);   // the look-ahead filter must not create modules
    CHECK(!unlink("cursor.parts.forms")); pt_open_play(); progress(4, 4, 0);
    CHECK(!prepare(0) && !builds && !reads); progress(4, 4, 0);
    vka_gkey plain = {.gl_depth = 1, .samples = 1}, forced = {.gl_depth = 1, .samples = 4, .a2c = 2};
    uint64_t word = 3ull ^ (2ull << 56);
    ptrec *old = stored(1, 3, plain); CHECK(wrong(old, &word));
    uint64_t off = old->off, size = g_pt_end;
    equal_modules = 1; shs[3].lib = 9;   // the dual name can share the plain part once checked
    add(1, 3, forced); CHECK(!unlink("cursor.parts.forms"));
    CHECK(prepare(1) == 1 && !builds && reads == 1);
    CHECK(!access("cache.parts.tried", F_OK) && access("cursor.parts.forms", F_OK));
    CHECK(g_pt_end == size && stored(1, 3, forced)->off == off && stored(1, 3, plain)->off == off);
    progress(3, 5, 0);
    // A disk with no room closes the visible pass, but must keep the migration checkpoint.
    short_disk = 1;
    CHECK(!mkdir("cursor.parts.short.tmp", 0700));
    CHECK(prepare(5) == -3 && !builds && !reads); progress(3, 5, 0);
    CHECK(!rmdir("cursor.parts.short.tmp"));
    CHECK(!prepare(5) && !builds && !reads); progress(5, 5, 2);
    CHECK(!access("cursor.parts.short", F_OK) && !access("cache.parts.tried", F_OK) && access("cursor.parts.forms", F_OK));
    CHECK(!has(1, 3, (vka_gkey){.fs_variant = 3}));   // never alias the old, still ambiguous offset
    short_disk = 0;
    // The replacement was accepted, but its index record did not reach disk. Its ID
    // alone must never let the old sample mode pass the check on resume.
    off_t previous = lseek(g_pt_ix, 0, SEEK_END); CHECK(previous > 0);
    sync_error = ENOSPC;
    CHECK(prepare(5) == -ENOSPC && builds == 1 && access("cursor.parts.forms", F_OK));
    sync_error = vka_cache_full = 0;
    CHECK(!ftruncate(g_pt_ix, previous));
    CHECK(!prepare(5) && builds == 1 && reads == 2); progress(5, 5, 0);
    CHECK(access("cursor.parts.short", F_OK) && access("cache.parts.tried", F_OK) && !access("cursor.parts.forms", F_OK));
    CHECK(stored(1, 3, forced)->off == off && stored(1, 3, plain)->off != off);
    CHECK(stored(1, 3, (vka_gkey){.fs_variant = 3})->off == stored(1, 3, plain)->off);
    CHECK(!prepare(0) && !builds && !reads);
    CHECK(!parts_bytes());   // discarded cache-only probes never consume the play budget
    draw(plain); draw(forced);
    // Recreate the pre-upgrade store. A settings change needs its own checks, but can
    // still take the forced part from its old offset. An interrupted old settings pass
    // verified that offset under the *old* ID, which tells us nothing about plain.
    pt_close(); CHECK(!unlink("cache.parts.idx") && !unlink("cache.parts") && !unlink("cursor.parts.forms"));
    reset(); typed = 1; CHECK(!prepare(5) && builds == 4);
    old = stored(1, 3, plain); CHECK(wrong(old, &word));
    off = old->off; size = g_pt_end;
    CHECK(!pt_tried_open(0)); pt_tried(old); pt_tried_close(0);
    add(1, 3, forced); CHECK(!unlink("cursor.parts.forms"));
    CHECK(vka_cache_replace("cache.parts.set", "changed\n", 8));
    CHECK(prepare(1) == 1 && !builds && reads == 1);
    CHECK(g_pt_end == size && stored(1, 3, forced)->off == off);
    // A stop in the next record leaves earlier IDs and the checkpoint usable.
    cut_short("cache.parts.tried"); cut_short("cache.parts.idx");
    CHECK(!prepare(5) && builds == 1 && reads == 4);
    CHECK(stored(1, 3, forced)->off == off && stored(1, 3, plain)->off != off);
    CHECK(!prepare(0) && !builds && !reads);
    // A refusal must not replace a good entry with a zero-length record.
    CHECK(vka_cache_replace("cache.parts.set", "changed\n", 8));
    old = stored(1, 3, plain); uint64_t sum = old->sum;
    refuse = 1; heavy = 3;   // the interrupted pixel must run alone even for a cache check and retry
    CHECK(!prepare(5) && isolated); CHECK(stored(1, 3, plain)->len && stored(1, 3, plain)->sum == sum);
    refuse = 0; heavy = 0;
    // Identical code under two names stays one blob, also after compaction.
    equal_modules = 1; shs[3].lib = 15;
    heavy = 1;   // the vertex is already stored, the two pixel names share one compile
    CHECK(!prepare(5) && builds == 1 && !isolated);
    heavy = 0;
    vka_gkey u = {.fs_variant = 1}, mixed = {.fs_variant = 2};
    CHECK(stored(1, 3, u)->off == stored(1, 3, mixed)->off);
    // A refused name can still use the blob of a working equivalent.
    CHECK(pt_put(stored(1, 3, u), NULL, 0, 0));
    CHECK(!prepare(0) && !builds && !reads && stored(1, 3, u)->len);
    compact("cache.parts");   // stop on either side of publishing the data
    CHECK(!prepare(0) && !builds && !reads);
    compact("cache.parts.idx");
    CHECK(!prepare(0) && !builds && !reads);
    compact(NULL);
    CHECK(stored(1, 3, u)->off == stored(1, 3, mixed)->off);
    CHECK(!prepare(0) && !builds && !reads);
    // A draw selects the prepared twin, including a viewport swizzle with it.
    shs[3].twins = VKPT_CENTROID | VKPT_LATE;
    add(1, 3, (vka_gkey){.gl_depth = 1, .samples = 1, .vp_swz = 1});
    CHECK(!prepare(5) && builds == 5);   // three twins, forced with centroid and the swizzle
    draw(forced);
    for (int i = 0; i < 8; i++) draw((vka_gkey){.gl_depth = 1, .samples = i & 1 ? 4 : 1, .a2c = i >> 1 & 1, .vp_swz = i >> 2});
    CHECK(!prepare(0) && !reads && !builds && !parts_bytes());
    // A recipe with additional stages is no evidence that a store of the older
    // order is unused. With no usable pairs it must not be compacted away.
    uint32_t prior = g_pt_n; size = g_pt_end;
    CHECK(!unlink("source-programs.tsv") && !unlink("cursor.parts.forms"));
    CHECK(vka_cache_replace("cache.parts.set", pt_free, strlen(pt_free)));
    reset(); typed = 1; add(1, 3, plain); ((pwrec *)g_pw_load)->key[2] = 5;
    CHECK(!prepare(5) && !builds);
    if (g_pt_n != prior) fprintf(stderr, "after an empty list: %u of %u records, %llu of %llu bytes\n", g_pt_n, prior, (unsigned long long)g_pt_end, (unsigned long long)size);
    CHECK(g_pt_n == prior && g_pt_end == size);
    CHECK(vka_cache_equal("cache.parts.set", pt_free, strlen(pt_free)) && !pt_forms_done(0));
    // A recipe on its own can request parts but cannot name all the parts worth keeping.
    ((pwrec *)g_pw_load)->key[2] = 0;
    CHECK(!prepare(5) && !builds && g_pt_n >= prior && stored(2, 4, plain)->len);
    CHECK(pt_forms_done(0) && access("cache.parts.tried", F_OK));
    // One pair the preparation cannot use is still no list to reclaim by.
    f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("5 3 1\n", f) >= 0 && !fclose(f));
    CHECK(!prepare(0) && g_pt_n >= prior && stored(2, 4, plain)->len);
    CHECK(!unlink("source-programs.tsv"));
    pt_close();
    CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set"));
    CHECK(!unlink("cursor.parts") && !unlink("cursor.parts.forms"));
    page_lookups(); paired_fragment(); unnamed_geometry(); crowded_geometry(); stages(); stage_forms(); replaced(); bounded(); overflow(); shorter_pairs();
    CHECK(!fchdir(cwd) && !close(cwd) && !rmdir(dir));
}
// One compile gives the plain pixel part and its two texture forms, each stored as if it had been compiled. What the driver does not make is compiled.
static void twin_forms(void) {
    char dir[1024]; snprintf(dir, sizeof dir, "%s/twins.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : ".");
    int cwd = open(".", O_RDONLY); CHECK(cwd >= 0 && mkdtemp(dir) && !chdir(dir));
    CHECK(!setenv("DM_VK_IMPORT_PROGRESS", "cursor", 1));
    const vka_gkey plain = {.gl_depth = 1, .samples = 1}, all = {.gl_depth = 1, .samples = 1, .tex_u = {[4] = 3}}, buf = {.gl_depth = 1, .samples = 1, .tex_u = {[4] = 1}};
    for (int mask = 0; mask < 3; mask++) for (int mode = 0; mode < 5; mode++) {   // off, both, the first alone, none, and the plain one refused
        reset(); typed = 1; vka_free_parts = 0; shs[3].tex = mask == 2 ? 1 : 3; shs[3].lib = 3; V.twin_fs = mode != 0;
        if (!mask) shs[3].buf = 1;
        else if (mask == 1) shs[3].joined = 2;
        else shs[3].int_optional = 2;   // same two parts in the opposite order
        no_twin = mode == 2 ? 2 : mode == 3 ? 1 : 0; refuse = mode == 4;
        FILE *f = fopen("source-programs.tsv", "w"); CHECK(f && fputs("1 3 1\n", f) >= 0 && !fclose(f));
        const int saved = (int[]){0, 2, 1, 0, 0}[mode];
        CHECK(!prepare(5) && builds == (refuse ? 0 : 5 - saved) && twinned == saved && g_pt_n == 5);
        progress(5, 5, 0); refuse = no_twin = 0;
        if (mode < 4) { draw(plain); draw(all); draw(buf); draw((vka_gkey){.gl_depth = 1, .samples = 1, .fs_variant = 1}); }
        CHECK(!prepare(0) && !builds && !reads && !twinned);
        pt_close();
        CHECK(!unlink("cache.parts") && !unlink("cache.parts.idx") && !unlink("cache.parts.set") && !unlink("source-programs.tsv"));
        CHECK(!unlink("cursor.parts") && !unlink("cursor.parts.forms"));
    }
    vka_free_parts = 1; CHECK(!fchdir(cwd) && !close(cwd) && !rmdir(dir));
}
int main(void) {
    vka_free_parts = 1;
    borrowed_stages(); reassigned_texels(); optional_texel(); cases(); inputs(); files(); twin_forms(); free(g_pt); free(g_pt_slot); free(g_pw_load);
    puts("android part forms: ok");
    return 0;
}
