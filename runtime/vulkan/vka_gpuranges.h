// The images the GPU draws, by storage range (vka_tex.c "GPU content over storage"): whether any of them lies over a texture's storage, wherever it starts, and when it was last
// drawn. A texture that follows its storage with no profile key must not replace what the GPU drew there through another texture. The idea, a set of GPU-written ranges asked for
// its newest write, is 3decker-NX's (3decker, GPL-3.0-or-later: vka_texfollow.h).
// The includer defines VKA_GPR_T as a struct type with `const uint8_t *mem` (never changes while in the set), `L.size` and `int gpr_in`. Not thread-safe: the includer's lock
// (g_tmu). Tested by prepare/tests/test_vka_cpu_textures.py
#ifndef VKA_GPURANGES_H
#define VKA_GPURANGES_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { VKA_GPR_T **v; int n, cap; uint64_t longest; } vka_gpr;   // sorted by start; longest: no entry was ever longer, which bounds a query's walk back

static int gpr_at(const vka_gpr *s, uint64_t a) {   // the first entry that starts at or after a
    int lo = 0, hi = s->n;
    while (lo < hi) { int m = (lo + hi) / 2; if ((uint64_t)(uintptr_t)s->v[m]->mem < a) lo = m + 1; else hi = m; }
    return lo;
}
static void gpr_add(vka_gpr *s, VKA_GPR_T *im) {
    if (im->gpr_in || !im->mem || !im->L.size) return;
    if (s->n == s->cap) {
        int nc = s->cap ? 2 * s->cap : 256; VKA_GPR_T **nv = realloc(s->v, (size_t)nc * sizeof *nv);
        if (!nv) return;   // (asked again at its next write)
        s->v = nv; s->cap = nc;
    }
    int i = gpr_at(s, (uint64_t)(uintptr_t)im->mem);
    memmove(s->v + i + 1, s->v + i, (size_t)(s->n++ - i) * sizeof *s->v);
    s->v[i] = im; im->gpr_in = 1;
    if (im->L.size > s->longest) s->longest = im->L.size;
}
static void gpr_del(vka_gpr *s, VKA_GPR_T *im) {
    if (!im->gpr_in) return;
    im->gpr_in = 0;
    for (int i = gpr_at(s, (uint64_t)(uintptr_t)im->mem); i < s->n; i++) if (s->v[i] == im) { memmove(s->v + i, s->v + i + 1, (size_t)(--s->n - i) * sizeof *s->v); return; }
}
// The newest draw (drawn(im); 0: it does not count) of the images over [mem, mem + n), self left out
static uint64_t gpr_newest(const vka_gpr *s, const uint8_t *mem, uint64_t n, const VKA_GPR_T *self, uint64_t (*drawn)(VKA_GPR_T *)) {
    uint64_t a = (uint64_t)(uintptr_t)mem, best = 0;
    for (int i = gpr_at(s, a + n) - 1; i >= 0; i--) {
        VKA_GPR_T *im = s->v[i]; uint64_t b = (uint64_t)(uintptr_t)im->mem;
        if (b + s->longest <= a) break;
        if (im == self || b + im->L.size <= a) continue;
        uint64_t d = drawn(im); if (d > best) best = d;
    }
    return best;
}
#endif
