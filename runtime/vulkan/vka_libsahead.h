// A program's two shader libraries made ahead (DM_VK_PSO_LIBS_AHEAD, vka_pso.c la_main): when the game creates a program, its pre-rasterization and fragment-shader
// libraries are made in the background, so that its first draw only links (Turnip on the Adreno 740: 50-877 ms a pre-rasterization library, 55-306 ms a fragment one, on
// the frame path). Both library keys hold the state of the draw (vka_pso.c prekey, fskey, through pstate_fill), which a program alone does not give: it is guessed here
// from the keys of pipelines made before, the prewarm list's and this run's. The pre-rasterization part last seen with the program's vertex shader, else the most
// frequent one; the fragment part last seen with its fragment shader, else the most frequent one. A program whose five stage keys a pipeline already has (in the list
// as loaded or made this run) is left alone: its whole pipelines are in the driver's cache or the map. Plain C, no Vulkan and no locks (the caller's), so the unit test
// (runtime/tests/t_android_libsahead.c) feeds it keys
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "vka_gkey.h"

// The parts of a vka_gkey that reach the pre-rasterization library's key: the GL depth constant, depth clamp, polygon mode, the geometry claim, the vertex inputs' and
// the first four stages' texture retypes (their modules). Zero-filled before it is set, so it compares bytewise
typedef struct { uint64_t tex_u[4], tex_s[4]; uint32_t vin_u, vin_s; uint8_t gl_depth, raster_flags, poly_mode, gs_fx; } vkla_pre;
// The fragment shader library's: its module variant, alpha test, alpha to coverage, samples, its texture retypes, and the targets (the outputs retyped for integer
// formats, VKA_FS_RETYPE; the render pass with DM_VK_CLASSIC_RP, which the pre-rasterization library takes too)
typedef struct { uint64_t tex_u, tex_s; uint32_t cfmt[8], dfmt, sfmt; uint8_t fs_variant, alpha_func, a2c, samples, ncolor; uint16_t disabled_samples; } vkla_fs;

static inline void vkla_pre_of(const vka_gkey *k, vkla_pre *p) {
    memset(p, 0, sizeof *p);
    memcpy(p->tex_u, k->tex_u, sizeof p->tex_u); memcpy(p->tex_s, k->tex_s, sizeof p->tex_s);
    p->vin_u = k->vin_u; p->vin_s = k->vin_s; p->gl_depth = k->gl_depth; p->raster_flags = k->raster_flags; p->poly_mode = k->poly_mode; p->gs_fx = k->gs_fx;
}
static inline void vkla_fs_of(const vka_gkey *k, vkla_fs *f) {
    memset(f, 0, sizeof *f);
    f->tex_u = k->tex_u[4]; f->tex_s = k->tex_s[4]; memcpy(f->cfmt, k->cfmt, sizeof f->cfmt); f->dfmt = k->dfmt; f->sfmt = k->sfmt;
    f->fs_variant = k->fs_variant; f->alpha_func = k->alpha_func; f->a2c = k->a2c; f->samples = k->samples; f->ncolor = k->ncolor; f->disabled_samples = k->disabled_samples;
}
// The two parts as a key, every other field zero (topology, blending, logic op, the static vertex input: none of them reaches the two libraries); vin_static is the
// device's, the same in every key
static inline void vkla_merge(const vkla_pre *p, const vkla_fs *f, uint32_t vin_static, vka_gkey *k) {
    memset(k, 0, sizeof *k);
    memcpy(k->tex_u, p->tex_u, sizeof p->tex_u); memcpy(k->tex_s, p->tex_s, sizeof p->tex_s);
    k->vin_u = p->vin_u; k->vin_s = p->vin_s; k->gl_depth = p->gl_depth; k->raster_flags = p->raster_flags; k->poly_mode = p->poly_mode; k->gs_fx = p->gs_fx;
    k->tex_u[4] = f->tex_u; k->tex_s[4] = f->tex_s; memcpy(k->cfmt, f->cfmt, sizeof k->cfmt); k->dfmt = f->dfmt; k->sfmt = f->sfmt;
    k->fs_variant = f->fs_variant; k->alpha_func = f->alpha_func; k->a2c = f->a2c; k->samples = f->samples; k->ncolor = f->ncolor; k->disabled_samples = f->disabled_samples;
    k->vin_static = vin_static;
}

// The part last seen with a shader (key 0 is the empty slot: a stage without a shader is not noted). Open addressing, grown at half full; one shader one entry
#define VKLA_PART_MAX (sizeof(vkla_pre) > sizeof(vkla_fs) ? sizeof(vkla_pre) : sizeof(vkla_fs))
typedef struct { uint64_t key; uint8_t v[VKLA_PART_MAX]; } vkla_ent;
typedef struct { vkla_ent *e; size_t cap, n, vsize; } vkla_last;
static inline size_t vkla_slot(uint64_t key, size_t cap) { return (size_t)((key * 0x9E3779B97F4A7C15ull) >> 17) & (cap - 1); }
static inline const void *vkla_last_get(const vkla_last *m, uint64_t key) {
    if (!key || !m->cap) return NULL;
    for (size_t i = vkla_slot(key, m->cap);; i = (i + 1) & (m->cap - 1)) { if (!m->e[i].key) return NULL; if (m->e[i].key == key) return m->e[i].v; }
}
static inline int vkla_last_put(vkla_last *m, uint64_t key, const void *v) {   // 0 = out of memory (the entry not kept)
    if (!key) return 1;
    if (2 * (m->n + 1) > m->cap) {
        size_t nc = m->cap ? 2 * m->cap : 256; vkla_ent *ne = (vkla_ent *)calloc(nc, sizeof *ne);
        if (!ne) return 0;
        for (size_t i = 0; i < m->cap; i++) if (m->e[i].key) { size_t j = vkla_slot(m->e[i].key, nc); while (ne[j].key) j = (j + 1) & (nc - 1); ne[j] = m->e[i]; }
        free(m->e); m->e = ne; m->cap = nc;
    }
    size_t i = vkla_slot(key, m->cap);
    while (m->e[i].key && m->e[i].key != key) i = (i + 1) & (m->cap - 1);
    if (!m->e[i].key) { m->e[i].key = key; m->n++; }
    memcpy(m->e[i].v, v, m->vsize);
    return 1;
}

// How often each distinct part was seen, and the most frequent (the first to reach the highest count). At most VKLA_TALLY_CAP distinct parts: past them a new one is
// not counted (those already in go on counting), so the most frequent is that of the first 256 distinct parts met; a game's draws use far fewer states than that
enum { VKLA_TALLY_CAP = 256 };
typedef struct { uint8_t v[VKLA_TALLY_CAP][VKLA_PART_MAX]; uint32_t count[VKLA_TALLY_CAP]; int n, best; size_t vsize; uint64_t over; } vkla_tally;
static inline void vkla_tally_add(vkla_tally *t, const void *v) {
    int i = 0;
    while (i < t->n && memcmp(t->v[i], v, t->vsize)) i++;
    if (i == t->n) { if (t->n >= VKLA_TALLY_CAP) { t->over++; return; } memcpy(t->v[t->n++], v, t->vsize); }
    t->count[i]++;
    if (t->n == 1 || t->count[i] > t->count[t->best]) t->best = i;
}
static inline const void *vkla_tally_best(const vkla_tally *t) { return t->n ? t->v[t->best] : NULL; }

// Programs by their five stage keys (vertex, fragment, tess control, tess evaluation, geometry: vka_pwlist.h pwrec.key), all zero the empty slot
typedef struct { uint64_t (*k)[5]; size_t cap, n; } vkla_progs;
static inline uint64_t vkla_prog_hash(const uint64_t key[5]) { uint64_t h = 0; for (int i = 0; i < 5; i++) h = (h ^ key[i]) * 0x100000001B3ull + 0x9E3779B97F4A7C15ull; return h; }
static inline int vkla_prog_empty(const uint64_t key[5]) { return !(key[0] | key[1] | key[2] | key[3] | key[4]); }
static inline int vkla_prog_has(const vkla_progs *s, const uint64_t key[5]) {
    if (!s->cap || vkla_prog_empty(key)) return 0;
    for (size_t i = vkla_slot(vkla_prog_hash(key), s->cap);; i = (i + 1) & (s->cap - 1)) {
        if (vkla_prog_empty(s->k[i])) return 0;
        if (!memcmp(s->k[i], key, sizeof s->k[i])) return 1;
    }
}
static inline int vkla_prog_add(vkla_progs *s, const uint64_t key[5]) {   // 0 = out of memory
    if (vkla_prog_empty(key) || vkla_prog_has(s, key)) return 1;
    if (2 * (s->n + 1) > s->cap) {
        size_t nc = s->cap ? 2 * s->cap : 256; uint64_t (*nk)[5] = (uint64_t (*)[5])calloc(nc, sizeof *nk);
        if (!nk) return 0;
        for (size_t i = 0; i < s->cap; i++) if (!vkla_prog_empty(s->k[i])) { size_t j = vkla_slot(vkla_prog_hash(s->k[i]), nc); while (!vkla_prog_empty(nk[j])) j = (j + 1) & (nc - 1); memcpy(nk[j], s->k[i], sizeof nk[j]); }
        free(s->k); s->k = nk; s->cap = nc;
    }
    size_t i = vkla_slot(vkla_prog_hash(key), s->cap);
    while (!vkla_prog_empty(s->k[i])) i = (i + 1) & (s->cap - 1);
    memcpy(s->k[i], key, sizeof s->k[i]); s->n++;
    return 1;
}

// Everything learned: the donors and the known programs
typedef struct { vkla_last pre_by_vs, fs_by_fs; vkla_tally pre, fs; vkla_progs known; } vkla_state;
static inline void vkla_init(vkla_state *s) {
    memset(s, 0, sizeof *s);
    s->pre_by_vs.vsize = s->pre.vsize = sizeof(vkla_pre); s->fs_by_fs.vsize = s->fs.vsize = sizeof(vkla_fs);
}
// A pipeline key met (a prewarm record, a pipeline made this run) with its program's stage keys; known: its program counts as known (its pipeline is or will be made)
static inline void vkla_learn(vkla_state *s, const uint64_t key[5], const vka_gkey *k, int known) {
    vkla_pre p; vkla_fs f; vkla_pre_of(k, &p); vkla_fs_of(k, &f);
    vkla_last_put(&s->pre_by_vs, key[0], &p); vkla_last_put(&s->fs_by_fs, key[1], &f);
    vkla_tally_add(&s->pre, &p); vkla_tally_add(&s->fs, &f);
    if (known) vkla_prog_add(&s->known, key);
}
// The key to make a program's libraries with: 1 = *out set, 0 = no donor yet (nothing learned)
static inline int vkla_guess(const vkla_state *s, uint64_t vs, uint64_t fs, uint32_t vin_static, vka_gkey *out) {
    const void *p = vkla_last_get(&s->pre_by_vs, vs), *f = vkla_last_get(&s->fs_by_fs, fs);
    if (!p) p = vkla_tally_best(&s->pre);
    if (!f) f = vkla_tally_best(&s->fs);
    if (!p || !f) return 0;
    vkla_pre pp; vkla_fs ff; memcpy(&pp, p, sizeof pp); memcpy(&ff, f, sizeof ff);
    vkla_merge(&pp, &ff, vin_static, out);
    return 1;
}
