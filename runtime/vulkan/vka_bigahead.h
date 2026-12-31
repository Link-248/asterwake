// The memory of very large textures got before their first draw (vka_imgmem.c "Memory of very large textures ahead"): the list of what is wanted, being made and ready. No Vulkan,
// no locking (the caller's), so the host tests run it on the Mac (runtime/tests/t_android_bigahead.c)
#pragma once
#include <stdint.h>
#include <string.h>

enum { VKBA_N = 32, VKBA_WANTED = 0, VKBA_MAKING, VKBA_READY };
typedef struct { uint64_t mem, size, serial, t; uint32_t type; uint8_t st, gone; } vkba_ent;   // mem: the VkDeviceMemory; t: when it was ready (ns); gone: nobody wants the one being made any more
typedef struct { vkba_ent e[VKBA_N]; int n; uint64_t bytes; } vkba_tab;   // bytes: of all entries, so also of those still to be made

static inline vkba_ent vkba_pop(vkba_tab *s, int i) {
    vkba_ent r = s->e[i]; s->n--; s->bytes -= r.size;
    memmove(&s->e[i], &s->e[i + 1], (size_t)(s->n - i) * sizeof *s->e);
    return r;
}
static inline int vkba_want(vkba_tab *s, uint64_t serial, uint32_t type, uint64_t size, uint64_t cap) {   // 1 = in the list; 0 = no room under cap bytes
    if (s->n == VKBA_N || size > cap || s->bytes > cap - size) return 0;
    s->e[s->n++] = (vkba_ent){.serial = serial, .type = type, .size = size}; s->bytes += size;
    return 1;
}
static inline vkba_ent *vkba_next(vkba_tab *s) {   // the oldest wanted one, now being made (one at a time); NULL: none
    for (int i = 0; i < s->n; i++) if (s->e[i].st == VKBA_WANTED) { s->e[i].st = VKBA_MAKING; return &s->e[i]; }
    return NULL;
}
// The one being made is there (mem 0: it could not be made): 1 = kept, 0 = out of the list, the caller frees mem
static inline int vkba_made(vkba_tab *s, uint64_t mem, uint64_t now) {
    for (int i = 0; i < s->n; i++) if (s->e[i].st == VKBA_MAKING) {
        if (mem && !s->e[i].gone) { s->e[i].st = VKBA_READY; s->e[i].mem = mem; s->e[i].t = now; return 1; }
        vkba_pop(s, i); return 0;
    }
    return 0;
}
// Memory for the image of texture serial, of exactly this type and size: 1 = *o, taken; 0 = none, the caller allocates (one that was only wanted is struck off: the caller makes it itself while the helper makes
// the next, which is faster than waiting for both); -1 = it is being made: worth waiting for
static inline int vkba_take(vkba_tab *s, uint64_t serial, uint32_t type, uint64_t size, vkba_ent *o) {
    for (int i = 0; i < s->n; i++) {
        const vkba_ent *e = &s->e[i];
        if (e->serial != serial || e->type != type || e->size != size || e->gone) continue;
        if (e->st == VKBA_MAKING) return -1;
        vkba_ent r = vkba_pop(s, i);
        if (r.st == VKBA_READY) { *o = r; return 1; }
        return 0;
    }
    return 0;
}
// What a texture that is gone wanted (serial 0: every texture's), or what has been ready for age ns: the ready ones come back one a call, for the caller to free (mem 0: no more)
static inline vkba_ent vkba_drop(vkba_tab *s, uint64_t serial, uint64_t now, uint64_t age) {
    for (int i = 0; i < s->n; i++) {
        vkba_ent *e = &s->e[i];
        if (serial && e->serial != serial) continue;
        if (e->st == VKBA_READY) { if (now - e->t >= age) return vkba_pop(s, i); }
        else if (!age) { if (e->st == VKBA_MAKING) e->gone = 1; else vkba_pop(s, i--); }
    }
    return (vkba_ent){0};
}
