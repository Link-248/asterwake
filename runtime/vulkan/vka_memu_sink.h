// SPDX-License-Identifier: GPL-3.0-or-later
//
// Guest memory loads of a task or mesh module moved down to their first use, before vka_memu_cs makes the module compute (DM_VK_MEMU_SINK, default on). Every guest
// global load whose address the shader read from memory is a call of a lookup helper: the translator's raw load helper (GlobalToStorage TryGenerateRawStorageOp: the
// pool table entry it chose last kept in a Private word, else the chunk's hint or a DontUnroll binary search of the table, then a load through a physical pointer; a
// 128-bit load returns word 0 and leaves words 1 to 3 in the Private array gmem_vec, which the caller reads right after the call) or spv_loads.py's
// cache_raw_loads form (a uvec4 returned, the last entry kept in six Private words). The game's code, scheduled by its own compiler, issues its loads far ahead of their
// uses, and once the driver has inlined a call its load sits behind the helper's branches and loop, where Turnip's scheduler cannot move it: about 50 vec4 loads are
// live at once, and the Adreno 740 compiled mesh module f85bb2e8d78b864c with 337-357 spill stores and 573-609 spill loads an invocation (48 registers, the most).
// Each call moved, with the reads of what it returned, to just before the first instruction that uses them took that module to no spills, ~400 memory instructions
// instead of ~1,340, and 17% less GPU time a 1,000 workgroups (measured on the device through a SPIR-V override).
//
// Only a reordering inside blocks: the same instructions, the same words. A unit (a helper call and the instructions right after it that read its return slot or
// convert what it returned) goes down past instructions that neither use it nor change what it reads. A helper reads its own Private words, the pool table (a storage
// buffer) and guest memory through physical pointers; it reads no workgroup memory, so a unit passes the program's workgroup stores, but stops at a storage buffer or
// physical store, a barrier, an atomic, a call that may write other memory, any instruction it does not know, and the block's end. A module is left as it came when a
// Private word a helper reads or writes is used outside the helpers anywhere but inside a unit: then moving a call could change what another read sees. The words a
// helper leaves stay valid until its next call (the return slot, read right after its own call) or change only how fast a later call finds its entry (the entry
// chosen last: the table's ranges are disjoint, so the search would choose the same one). Plain C, no Vulkan: unit-tested on the Mac (runtime/tests t_android_memu).
// GPL-3.0-or-later: see vka_memu_abi.h.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { int helpers, units, moved; const char *refused; } vka_memu_sink_stats;   // lookup helpers, their calls (units), units moved; why nothing moved

enum { SK_SCPrivate = 6, SK_SCFunction = 7, SK_SCWorkgroup = 4, SK_SCTaskPayload = 5402, SK_H = 1, SK_D = 2, SK_WMAX = 16 };
typedef struct { uint32_t id, nwv, nrv, wv[SK_WMAX], rv[SK_WMAX]; size_t s, body, e; int helper, cross; } sk_fn;
typedef struct {
    const uint32_t *w; size_t nw, first_fn; uint32_t bound, glsl;
    uint32_t *ty, *psc, *vsc, *root, *cval, *fid, *mark;   // per id: result type, a pointer type's storage class + 1, a module variable's + 1, the variable a chain points into, a constant, 1 + its function, unit serial
    uint8_t *isc, *flag; uint16_t *ulen;                   // per id: an OpConstant; SK_H / SK_D; a helper call's unit length
    size_t *def;                                           // per id: the function body instruction that defines it
    sk_fn *fn; int nfn;
    size_t *ord, nord; uint8_t *inunit;                    // the function instructions (word offsets) in their new order; per original place: a unit's read (not its call)
} sk_mod;

// [type, result] instructions that read and write no memory: access chains, composites, image reads, conversions, arithmetic, logic, bits, derivatives, subgroup
// operations, pointer comparisons; GLSL.std.450 but Modf and Frexp, which write through a pointer
static int sk_pure(const sk_mod *S, const uint32_t *x) {
    uint32_t op = x[0] & 0xffff;
    if (op == 12) return (x[0] >> 16) >= 5 && S->glsl && x[3] == S->glsl && x[4] != 35 && x[4] != 51;
    return op == 1 || (op >= 65 && op <= 70) || (op >= 77 && op <= 84) || (op >= 86 && op <= 98) || (op >= 100 && op <= 107) || (op >= 109 && op <= 124)
        || (op >= 126 && op <= 152) || (op >= 154 && op <= 191) || (op >= 194 && op <= 205) || (op >= 207 && op <= 215) || (op >= 333 && op <= 366) || (op >= 400 && op <= 403);
}
static int sk_res(const sk_mod *S, const uint32_t *x) {   // an instruction known to have [type, result] (others leave no type: their results count as unknown)
    uint32_t op = x[0] & 0xffff;
    return op == 1 || op == 12 || op == 55 || op == 57 || op == 59 || op == 61 || op == 245 || op == 227 || (op >= 229 && op <= 242) || sk_pure(S, x);
}
static int sk_flow(uint32_t op) { return op == 245 || (op >= 246 && op <= 251) || op == 253 || op == 254 || op == 255; }   // phi, merges, label, branches, returns
// Word t of an instruction is a literal, not an id (the forms these modules have; elsewhere every word counts as an id, which only stops a unit sooner)
static int sk_lit(uint32_t op, uint32_t t) {
    switch (op) {
    case 8: case 54: case 317: return 1;                       // OpLine, OpFunction's control, OpNoLine
    case 12: case 342: case 99: return t == 4;                 // OpExtInst's instruction, OpGroupNonUniformBallotBitCount's operation, OpImageWrite's operands mask
    case 61: case 81: return t >= 4;                           // OpLoad's memory operands, OpCompositeExtract's indexes
    case 62: case 63: case 247: case 246: return t >= 3 - (op == 247);   // OpStore / OpCopyMemory memory operands, merge controls
    case 79: case 82: return t >= 5;                           // OpVectorShuffle's components, OpCompositeInsert's indexes
    case 250: return t >= 4;                                   // OpBranchConditional's weights
    case 251: return t >= 3 && (t & 1);                        // OpSwitch's case values (a 32-bit selector)
    case 87: case 88: case 91: case 92: case 95: case 98: return t == 5;   // image operands masks
    case 89: case 90: case 93: case 94: case 96: case 97: return t == 6;
    }
    return op >= 349 && op <= 364 && t == 4;                   // OpGroupNonUniform reductions' group operation
}
static uint32_t sk_sc(const sk_mod *S, uint32_t p) { uint32_t t = p < S->bound ? S->ty[p] : 0; return t && t < S->bound && S->psc[t] ? S->psc[t] - 1 : ~0u; }   // a pointer's storage class
static uint32_t sk_var(const sk_mod *S, uint32_t p) { return p >= S->bound ? 0 : S->vsc[p] ? p : S->root[p]; }   // the module variable it points into (0: unknown)

static void sk_free(sk_mod *S) {
    free(S->ty); free(S->psc); free(S->vsc); free(S->root); free(S->cval); free(S->fid); free(S->mark); free(S->isc); free(S->flag); free(S->ulen); free(S->def);
    free(S->fn); free(S->ord); free(S->inunit);
}
static int sk_read(sk_mod *S, const uint32_t *w, size_t nw) {
    memset(S, 0, sizeof *S); S->w = w; S->nw = nw;
    if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return 0;
    uint32_t b = S->bound = w[3];
    S->ty = calloc(b, 4); S->psc = calloc(b, 4); S->vsc = calloc(b, 4); S->root = calloc(b, 4); S->cval = calloc(b, 4); S->fid = calloc(b, 4); S->mark = calloc(b, 4);
    S->isc = calloc(b, 1); S->flag = calloc(b, 1); S->ulen = calloc(b, 2); S->def = calloc(b, sizeof *S->def); S->fn = calloc(nw / 8 + 1, sizeof *S->fn);
    S->ord = malloc(nw * sizeof *S->ord); S->inunit = calloc(nw, 1);
    if (!S->ty || !S->psc || !S->vsc || !S->root || !S->cval || !S->fid || !S->mark || !S->isc || !S->flag || !S->ulen || !S->def || !S->fn || !S->ord || !S->inunit) return 0;
    sk_fn *f = NULL;
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (!len || i + len > nw) return 0;
        if (op == 54) { if (f || len < 5 || x[2] >= b || (size_t)S->nfn > nw / 8) return 0; if (!S->first_fn) S->first_fn = i; f = &S->fn[S->nfn++]; f->id = x[2]; f->s = i; f->cross = -1; S->fid[x[2]] = (uint32_t)S->nfn; }
        if (S->first_fn) { if (!f) return 0; S->ord[S->nord++] = i; }
        if (op == 11 && len >= 3 && x[1] < b && !strncmp((const char *)(x + 2), "GLSL.std.450", 4 * (len - 2))) S->glsl = x[1];
        else if (op == 32 && len >= 4 && x[1] < b) S->psc[x[1]] = x[2] + 1;
        else if (op == 43 && len == 4 && x[2] < b) { S->cval[x[2]] = x[3]; S->isc[x[2]] = 1; }
        else if (op == 59 && !f && len >= 4 && x[2] < b) { S->vsc[x[2]] = x[3] + 1; S->ty[x[2]] = x[1]; }
        else if (op == 56) { if (!f) return 0; f->e = i; if (!f->body) f->body = i; f = NULL; }
        else if (f) {
            if (op != 54 && op != 55 && !f->body) f->body = i;
            if (sk_res(S, x) && len >= 3 && x[2] < b) { S->ty[x[2]] = x[1]; S->def[x[2]] = i; }
            if ((op == 65 || op == 66 || op == 67 || op == 70) && len >= 4 && x[2] < b && x[3] < b) S->root[x[2]] = S->vsc[x[3]] ? x[3] : S->root[x[3]];
        }
        i += len;
    }
    return !f;
}

// A lookup helper: it makes a physical pointer, takes no pointer, calls nothing, reads only Function, Private, storage, uniform, push constant, input and physical
// memory, and writes only its own Function variables and Private words (kept in wv and rv)
static int sk_rd_ok(uint32_t sc) { return sc == SK_SCFunction || sc == SK_SCPrivate || sc == 12 || sc == 5349 || sc == 2 || sc == 0 || sc == 9 || sc == 1; }
static int sk_add(uint32_t *v, uint32_t *n, uint32_t id) { for (uint32_t k = 0; k < *n; k++) if (v[k] == id) return 1; if (*n == SK_WMAX) return 0; v[(*n)++] = id; return 1; }
static int sk_helper(sk_mod *S, sk_fn *f) {
    const uint32_t *w = S->w; int cu = 0;
    for (size_t i = f->s + (w[f->s] >> 16); i < f->body; i += w[i] >> 16) if (sk_sc(S, w[i + 2]) != ~0u) return 0;
    for (size_t i = f->body; i < f->e; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
        if (op == 120) { cu = 1; continue; }
        if (sk_pure(S, x) || sk_flow(op) || op == 59 || op == 0 || op == 8 || op == 317) continue;
        if (op != 61 && op != 62) return 0;   // a call, a barrier, an atomic, an image write, anything else
        uint32_t p = op == 61 ? x[3] : x[1], sc = sk_sc(S, p), v = sk_var(S, p);
        if (op == 61 && sk_rd_ok(sc) && (sc != SK_SCPrivate || (v && sk_add(f->rv, &f->nrv, v)))) continue;
        if (op == 62 && (sc == SK_SCFunction || (sc == SK_SCPrivate && v && sk_add(f->wv, &f->nwv, v)))) continue;
        return 0;
    }
    return cu;
}
// A call a unit may pass: the function (and all it calls) writes only Function, Private and workgroup memory and has no barrier, atomic or invocation end
static int sk_cross(sk_mod *S, const uint32_t *x);
static int sk_cross_fn(sk_mod *S, sk_fn *f) {
    if (f->cross >= 0) return f->cross;
    f->cross = 0;   // (while it is looked at: recursion is no shader's)
    for (size_t i = f->body; i < f->e; i += S->w[i] >> 16) { uint32_t op = S->w[i] & 0xffff; if (!sk_flow(op) && op != 59 && !sk_cross(S, S->w + i)) return 0; }
    return f->cross = 1;
}
static int sk_cross(sk_mod *S, const uint32_t *x) {
    uint32_t op = x[0] & 0xffff, sc = op == 62 ? sk_sc(S, x[1]) : ~0u;
    if (sk_pure(S, x) || op == 61 || op == 0 || op == 8 || op == 317) return 1;
    if (op == 62) return sc == SK_SCFunction || sc == SK_SCPrivate || sc == SK_SCWorkgroup || sc == SK_SCTaskPayload;   // (a task payload is workgroup memory in compute)
    if (op == 57 && (x[0] >> 16) >= 4 && x[3] < S->bound && S->fid[x[3]]) return sk_cross_fn(S, &S->fn[S->fid[x[3]] - 1]);
    return 0;
}

// Element c of Private word v is a return slot of helper f: f writes v, and every block of f that returns stores that element (or all of v), so the read right after
// a call sees what that call left
static int sk_elem(const sk_mod *S, uint32_t p, uint32_t v, uint32_t c) {
    if (p == v) return 1;
    const uint32_t *d = p < S->bound && S->def[p] ? S->w + S->def[p] : NULL;
    return d && ((d[0] & 0xffff) == 65 || (d[0] & 0xffff) == 66) && (d[0] >> 16) == 5 && d[3] == v && d[4] < S->bound && S->isc[d[4]] && S->cval[d[4]] == c;
}
static int sk_slot(const sk_mod *S, const sk_fn *f, uint32_t v, uint32_t idx) {
    int in = 0, got = 0, ret = 0;
    for (uint32_t k = 0; k < f->nwv; k++) in |= f->wv[k] == v;
    if (!in || idx >= S->bound || !S->isc[idx]) return 0;
    for (size_t i = f->body; i < f->e; i += S->w[i] >> 16) {
        const uint32_t *x = S->w + i; uint32_t op = x[0] & 0xffff;
        if (op == 248) got = 0;
        else if (op == 62 && sk_elem(S, x[1], v, S->cval[idx])) got = 1;
        else if (op == 253 || op == 254) { if (!got) return 0; ret = 1; }
    }
    return ret;
}
// The unit of the helper call at ord[k]: the call, then each access chain into one of the helper's return slots, load through such a chain of this unit, and
// OpBitcast / OpCompositeExtract of a value of this unit, up to the first other instruction. Its ids get the mark serial; → its length
static size_t sk_unit(sk_mod *S, size_t k, uint32_t serial) {
    const uint32_t *c = S->w + S->ord[k]; const sk_fn *h = &S->fn[S->fid[c[3]] - 1]; size_t j = k + 1;
    S->mark[c[2]] = serial;
    for (; j < S->nord && j - k < 0xffff; j++) {
        const uint32_t *x = S->w + S->ord[j]; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, a = len >= 4 ? x[3] : 0, da = 0;
        if (len < 4 || x[2] >= S->bound || a >= S->bound) break;
        if (S->def[a]) da = S->w[S->def[a]] & 0xffff;
        int ok = op == 65 || op == 66 ? len == 5 && sk_slot(S, h, a, x[4])
               : op == 61 ? S->mark[a] == serial && (da == 65 || da == 66)
               : (op == 124 && len == 4) || op == 81 ? S->mark[a] == serial : 0;
        if (!ok) break;
        S->mark[x[2]] = serial; S->inunit[j] = 1;
    }
    S->ulen[c[2]] = (uint16_t)(j - k);
    return j - k;
}
static int sk_hcall(const sk_mod *S, const uint32_t *x) { return (x[0] & 0xffff) == 57 && (x[0] >> 16) >= 4 && x[2] < S->bound && x[3] < S->bound && S->fid[x[3]] && S->fn[S->fid[x[3]] - 1].helper; }
static int sk_uses(const sk_mod *S, const uint32_t *x, uint32_t serial) {
    uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
    for (uint32_t t = 1; t < len; t++) if (!sk_lit(op, t) && x[t] < S->bound && S->mark[x[t]] == serial) return 1;
    return 0;
}
// Outside the helpers, every use of a Private word a helper reads or writes (or of a chain into one) is a unit's read; else nothing may move
static int sk_private_ok(sk_mod *S) {
    for (int k = 0; k < S->nfn; k++) if (S->fn[k].helper) {
        for (uint32_t j = 0; j < S->fn[k].nwv; j++) S->flag[S->fn[k].wv[j]] |= SK_H;
        for (uint32_t j = 0; j < S->fn[k].nrv; j++) S->flag[S->fn[k].rv[j]] |= SK_H;
    }
    for (size_t j = 0, k = 0; j < S->nord; j++) {
        const uint32_t *x = S->w + S->ord[j]; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == 54) k = S->fid[x[2]] - 1;
        if (S->fn[k].helper) continue;
        for (uint32_t t = 1; t < len; t++) if (!sk_lit(op, t) && x[t] < S->bound && (S->flag[x[t]] & (SK_H | SK_D)) && !S->inunit[j]) return 0;
        if (S->inunit[j] && (op == 65 || op == 66)) S->flag[x[2]] |= SK_D;
    }
    return 1;
}
// Unit [a, b) of ord moved down to just before the first instruction that uses it or that it may not pass (a unit met there, moved already, passed whole or not at all)
static int sk_move(sk_mod *S, size_t a, size_t b, uint32_t serial) {
    size_t k = b;
    while (k < S->nord) {
        const uint32_t *x = S->w + S->ord[k]; size_t n = sk_hcall(S, x) && S->ulen[x[2]] ? S->ulen[x[2]] : 1, t = 0;
        for (; t < n && k + t < S->nord; t++) { const uint32_t *y = S->w + S->ord[k + t]; if (sk_uses(S, y, serial) || !sk_cross(S, y)) break; }
        if (t < n) break;
        k += n;
    }
    if (k == b) return 0;
    for (size_t i = a, j = k - 1; i < j; i++, j--) { size_t s = S->ord[i]; S->ord[i] = S->ord[j]; S->ord[j] = s; }   // [a, k) reversed, then each part back
    for (size_t i = a, j = a + (k - b) - 1; i < j; i++, j--) { size_t s = S->ord[i]; S->ord[i] = S->ord[j]; S->ord[j] = s; }
    for (size_t i = a + (k - b), j = k - 1; i < j; i++, j--) { size_t s = S->ord[i]; S->ord[i] = S->ord[j]; S->ord[j] = s; }
    return 1;
}

// The module w with its lookup helper calls moved down (malloc'd, nw words, the same instructions); NULL when nothing moved or the module is refused (st->refused says
// why), and the caller keeps its own words. w is not changed
static uint32_t *vka_memu_sink(const uint32_t *w, size_t nw, vka_memu_sink_stats *st) {
    vka_memu_sink_stats z; if (!st) st = &z;
    memset(st, 0, sizeof *st);
    sk_mod S; uint32_t *o = NULL; size_t *at = NULL;
    if (!sk_read(&S, w, nw)) { st->refused = "not a module it can read"; goto out; }
    for (int k = 0; k < S.nfn; k++) st->helpers += S.fn[k].helper = sk_helper(&S, &S.fn[k]);
    if (!st->helpers) goto out;
    at = malloc(S.nord * sizeof *at); if (!at) { st->refused = "out of memory"; goto out; }
    for (size_t j = 0; j < S.nord; j++) if (sk_hcall(&S, S.w + S.ord[j])) { at[st->units] = j; j += sk_unit(&S, j, (uint32_t)++st->units) - 1; }   // (unit u: serial u + 1; helpers call nothing)
    if (!st->units) goto out;
    if (!sk_private_ok(&S)) { st->refused = "a helper's Private word is used outside a unit"; goto out; }
    for (int u = st->units - 1; u >= 0; u--) { const uint32_t *c = S.w + S.ord[at[u]]; st->moved += sk_move(&S, at[u], at[u] + S.ulen[c[2]], (uint32_t)u + 1); }
    if (!st->moved) goto out;
    o = malloc(nw * 4); if (!o) { st->refused = "out of memory"; st->moved = 0; goto out; }
    memcpy(o, w, S.first_fn * 4);
    size_t p = S.first_fn;
    for (size_t j = 0; j < S.nord; j++) { uint32_t len = w[S.ord[j]] >> 16; memcpy(o + p, w + S.ord[j], len * 4); p += len; }
    if (p != nw) { free(o); o = NULL; st->refused = "words lost in the reordering"; st->moved = 0; }   // (cannot happen: sk_read put every word after the header in ord)
out:
    free(at); sk_free(&S);
    return o;
}
