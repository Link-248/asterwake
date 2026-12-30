// vka_spv_rawgroup: a shader's raw global memory loads checked and read in groups.
//
// The raw load functions (the one vka_spv_rawload adds, and those of the library's cache_raw_loads) are F(lo, hi): is the address in the pool table entry kept last? then
// load through it, else look it up. Turnip inlines every call, lookup and all, so a mesh shader with 120 of them is 43,000 instructions, of which the loads are a tenth,
// and it waits for each load before the next check. Most of these calls stand in long straight blocks and need only two or three rounds: a round's addresses do not
// depend on its loads. So calls of one F in a block become one call of a group function: check them all, then load them all, with one branch. When a check fails, a loop
// calls F for the first address still open, which makes F keep that address's entry, and reads every other open address that entry holds. (8 a group: with 16 the
// values of a group no longer fit in Turnip's registers and spill; with 4 it waits a quarter more.)
//
// The first group of an invocation always fails its check, as nothing is kept yet, and F then searches the table in 13 steps, each waiting for the one before, wherever
// the address has no hint: in the 2 MiB chunk a pool starts or ends in. So the loop first tries that chunk's hint and its neighbours', two reads deep, and when the entry one
// of them names holds the address (all bounds checked, the next entry's start too, as the search would stop there) F finds it kept (rg_seed).
//
// Why the words are the same: nothing here knows what F's check means. F is taken only in the form "a block that works out one condition from the parameters and Private
// words; if it holds, a block that loads and writes no Private word the check reads; else anything", and the group function holds copies of those two blocks, so a load
// it makes itself is one F would have made at that moment, and F's result does not depend on what it kept (that is what its cache is). A call moves up only past
// instructions that write no memory a raw load could read, and what its address needs moves with it only when it would give the same value there.
#include "vka_spvpatch_parts.h"
static uint32_t rg_root(const rl_mod *m, uint32_t p) { for (uint32_t op; (op = rl_op(m, p)) == OpAccessChain || op == OpInBoundsAccessChain || op == OpCopyObject;) p = rl_w(m, p, 3); return p; }

// Are F's six words an entry's start, end and delta, low word first? Its check and the address it makes are worked out for addresses around an entry's ends
static int rg_run(rg_t *s, const rg_fn *h, const uint32_t k[6], uint32_t lo, uint32_t hi, uint32_t adr[2]) {   // the check (-1: an instruction not known here); adr: where the first load reads
    const rl_mod *m = &s->m; const uint32_t *w = m->w; uint32_t *v = s->map, nk = 0; v[h->plo] = lo; v[h->phi] = hi; int hit = 0;
    for (int part = 0; part < 2; part++) {
        for (size_t i = part ? h->h0 : h->e0, e = part ? h->h1 : h->e1; i < e; i += w[i] >> 16) {
            const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, a[3] = {0}, r;
            if (op == OpConvertUToPtr) { uint32_t c = x[3]; while (rl_op(m, c) == OpBitcast) c = rl_w(m, c, 3); if (rl_op(m, c) != OpCompositeConstruct || rl_w(m, c, 0) >> 16 != 5) return -1; adr[0] = v[rl_w(m, c, 3)]; adr[1] = v[rl_w(m, c, 4)]; return hit; }
            if (op == OpCompositeConstruct || op == OpAccessChain) continue;
            for (uint32_t j = 0; j < 3 && j + 3 < x[0] >> 16; j++) a[j] = rl_op(m, x[j + 3]) == OpConstant ? rl_w(m, x[j + 3], 3) : v[x[j + 3]];
            switch (op) {
            case OpLoad: if (nk == 6) return -1; r = k[nk++]; break;
            case OpBitcast: case OpCopyObject: r = a[0]; break;
            case OpIAdd: r = a[0] + a[1]; break;
            case OpSelect: r = a[0] ? a[1] : a[2]; break;
            case OpIEqual: r = a[0] == a[1]; break;
            case RL_LogicalOr: r = a[0] | a[1]; break;
            case RL_LogicalAnd: r = a[0] & a[1]; break;
            case RL_UGreaterThan: r = a[0] > a[1]; break;
            case RL_UGreaterThanEqual: r = a[0] >= a[1]; break;
            case RL_ULessThan: r = a[0] < a[1]; break;
            case 178: r = a[0] <= a[1]; break;
            default: return -1;
            }
            v[x[2]] = r;
        }
        hit = (int)v[h->cond];
    }
    return -1;
}
static int rg_entry(rg_t *s, const rg_fn *h) {
    static const uint32_t K[2][6] = {{0x1000, 5, 0x9000, 7, 0xfffff000, 0x123}, {0xfffff000, 4, 0x2000, 5, 0x2000, 0x40}};   // (the second one crosses 4 GiB, and its delta carries)
    static const struct { uint8_t e, in; uint32_t lo, hi; } T[] = {{0, 1, 0x1000, 5}, {0, 0, 0xffc, 5}, {0, 0, 0x5000, 4}, {0, 1, 0, 6}, {0, 1, 0x8f00, 7}, {0, 0, 0x9000, 7}, {0, 0, 0x1000, 8},
        {1, 1, 0xfffff000, 4}, {1, 1, 0x1000, 5}, {1, 0, 0x2000, 5}, {1, 0, 0x1000, 4}, {1, 0, 0, 6}};
    int ok = 1;
    for (size_t i = 0; i < sizeof T / sizeof *T && ok; i++) {
        const uint32_t *k = K[T[i].e]; uint32_t a[2] = {0}; uint64_t to = ((uint64_t)T[i].hi << 32 | T[i].lo) + ((uint64_t)k[5] << 32 | k[4]);
        ok = rg_run(s, h, k, T[i].lo, T[i].hi, a) == T[i].in && a[0] == (uint32_t)to && a[1] == (uint32_t)(to >> 32);
    }
    memset(s->map, 0, s->m.bound * sizeof *s->map); return ok;
}
// F in the form above: 1 and *h, else 0
static int rg_shape(rg_t *s, size_t a, size_t e, rg_fn *h) {
    const rl_mod *m = &s->m; const uint32_t *w = m->w; size_t i; uint32_t kept[8], nk = 0, hot = 0, mrg = 0, nl = 0; memset(h, 0, sizeof *h);
    if ((w[a] >> 16) != 5 || rl_params(m, a, e, h->pt, &i) != 2 || !rl_i32(m, h->pt[0]) || !rl_i32(m, h->pt[1])) return 0;
    h->fn = w[a + 2]; h->ret = w[a + 1]; h->plo = w[a + 7]; h->phi = w[a + 10];
    if (!(rl_i32(m, h->ret) || rl_v4u(m, h->ret)) || (w[i] & 0xffff) != OpLabel) return 0;
    for (h->e0 = i += 2; i < e && (w[i] & 0xffff) != OpSelectionMerge; i += w[i] >> 16) {
        const uint32_t *x = w + i;
        if ((x[0] & 0xffff) == OpLoad) { if (rl_gvar(m, x[3]) != SCPrivate || !rl_u32(m, x[1]) || !rg_plain(x) || nk == 8) return 0; kept[nk++] = x[3]; }
        else if (!sv_pure(x, s->glsl)) return 0;
    }
    if (i >= e || nk != 6 || (w[i + 3] & 0xffff) != OpBranchConditional) return 0;   // (an entry: start, end and delta, two words each)
    h->e1 = i; mrg = w[i + 1]; h->cond = w[i + 4]; hot = w[i + 5];
    size_t b = hot < m->bound ? m->at[hot] : 0; if (b <= i || b >= e || hot == mrg || w[i + 6] == mrg) return 0;
    for (h->h0 = i = b + 2; i < e && (w[i] & 0xffff) != OpBranch; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
        if (op == OpLoad) { if (rg_class(m, x[3]) != SCPhysicalStorageBuffer || !rg_plain(x)) return 0; nl++; }
        else if (op == OpStore) {   // a word of the result, into a Private array
            uint32_t p = x[1], v = rl_w(m, p, 3);
            if (h->nst == RG_MAXST || rl_op(m, p) != OpAccessChain || rl_w(m, p, 0) >> 16 != 5 || rl_gvar(m, v) != SCPrivate || rl_op(m, rl_w(m, p, 4)) != OpConstant || !rl_u32(m, rl_pointee(m, rl_w(m, p, 1), SCPrivate)) || (h->arr && h->arr != v)) return 0;
            for (uint32_t k = 0; k < nk; k++) if (kept[k] == v) return 0;
            h->arr = v; h->stp[h->nst] = rl_w(m, p, 1); h->stj[h->nst] = rl_w(m, p, 4); h->stv[h->nst++] = x[2];
        } else if (op != OpConvertUToPtr && !sv_pure(x, s->glsl)) return 0;
    }
    h->h1 = i; b = mrg < m->bound ? m->at[mrg] : 0;
    if (i >= e || w[i + 1] != mrg || !nl || h->h1 - h->h0 > 4 * RG_MAXHOT * 4 || !b || b >= e) return 0;
    b += 2; const uint32_t *x = w + b;   // the result: this block's value or the lookup's, and nothing else
    if ((x[0] & 0xffff) != OpPhi || (x[0] >> 16) != 7 || (w[b + 7] & 0xffff) != OpReturnValue || w[b + 8] != x[2]) return 0;
    h->val = x[4] == hot ? x[3] : x[6] == hot ? x[5] : 0;
    if (!h->val) return 0;
    memcpy(h->kept, kept, sizeof h->kept);
    for (i = h->e0; i < e; i += w[i] >> 16) {   // the table, read as [table, 0, word]
        x = w + i; if ((x[0] & 0xffff) != OpAccessChain || (rl_gvar(m, x[3]) != SCUniform && rl_gvar(m, x[3]) != SCStorageBuffer)) continue;
        if ((x[0] >> 16) != 6 || (h->tb && (h->tb != x[3] || h->tp != x[1])) || !rl_u32(m, rl_pointee(m, x[1], rl_gvar(m, x[3])))) { h->tb = 0; break; }
        h->tb = x[3]; h->tp = x[1]; h->c0 = x[4];
    }
    if (h->tb && !rg_entry(s, h)) h->tb = 0;
    return 1;
}
static size_t rg_idx(const rg_t *s, uint32_t id) {   // the block's instruction that makes id; n: another block, a constant, a parameter
    size_t p = id < s->m.bound ? s->m.at[id] : 0, a = 0, b = s->n; if (!p || !s->n || p < s->at[0] || p > s->at[s->n - 1]) return s->n;
    while (b - a > 1) { size_t c = (a + b) / 2; if (s->at[c] <= p) a = c; else b = c; }
    return a;
}
// Can id stand before instruction p (go 0: ask; 1: put it there)
static int rg_need(rg_t *s, uint32_t id, size_t p, int go, int depth) {
    size_t i = rg_idx(s, id); if (i == s->n || (s->mv[i] < i ? s->mv[i] <= p : i < p) || s->seen[i] == s->stamp) return 1;
    if (depth > 400) return 0;
    const uint32_t *x = s->m.w + s->at[i]; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, c = s->grp[i] ? (uint32_t)i + 1 : s->from[i];
    if (c) { if (!s->grp[c - 1] || s->g[s->grp[c - 1] - 1].pos >= p) return 0; }   // a call's result: there once its group has run
    else {
        if (op == OpLoad) {
            uint32_t sc = rg_class(&s->m, x[3]); if (!rg_plain(x)) return 0;
            if (sc == SCPrivate || sc == RL_SCFunction) { if (s->last[i] && s->last[i] - 1 >= p) return 0; }   // (last write of its variable before it)
            else if (sc != SCUniform && sc != SCStorageBuffer && sc != SCInput && sc != 9 && sc != SCPhysicalStorageBuffer) return 0;
        } else if (op != OpConvertUToPtr && !sv_pure(x, s->glsl)) return 0;
        for (uint32_t k = 3; k < len; k++) if (!pf_lit(op, k) && !rg_need(s, x[k], p, go, depth + 1)) return 0;
    }
    s->seen[i] = s->stamp; if (go) s->mv[i] = p;
    return 1;
}
static int rg_block(rg_t *s, size_t a, size_t e) {   // the block's groups; how many
    const uint32_t *w = s->m.w; size_t n = 0, open = 0; int calls = 0; s->n = s->ng = 0;
    for (size_t i = a; i < e; i += w[i] >> 16) { n++; calls += rg_called(s, w + i) != NULL; }
    if (calls < 2) return 0;
    if (n > s->cap) {
        free(s->at); free(s->mv); free(s->grp); free(s->slot); free(s->from); free(s->last); free(s->seen); s->cap = n; s->stamp = 0;
        s->at = malloc(n * sizeof *s->at); s->mv = malloc(n * sizeof *s->mv); s->grp = malloc(n * 4); s->slot = malloc(n * 4); s->from = malloc(n * 4); s->last = malloc(n * 4); s->seen = calloc(n, 4);
        if (!s->at || !s->mv || !s->grp || !s->slot || !s->from || !s->last || !s->seen) { s->bad = 1; return 0; }
    }
    if ((size_t)calls > s->gcap) { rg_group *g = realloc(s->g, (size_t)calls * sizeof *g); if (!g) { s->bad = 1; return 0; } s->g = g; s->gcap = (size_t)calls; }
    n = 0; for (size_t i = a; i < e; i += w[i] >> 16) { s->at[n] = i; s->mv[n] = n; s->grp[n] = s->from[n] = s->last[n] = 0; n++; }
    s->n = n;
    for (size_t i = 0; i < n; i++) {
        const uint32_t *x = w + s->at[i]; uint32_t op = x[0] & 0xffff; rg_fn *f = rg_called(s, x);
        if (op == OpLoad) {
            uint32_t v = rg_root(&s->m, x[3]); size_t j = i;
            while (j-- > 0) {   // the last write of its variable in the block
                const uint32_t *y = w + s->at[j]; uint32_t yo = y[0] & 0xffff; rg_fn *q = rg_called(s, y);
                if (q ? q->arr == v : yo == OpStore ? rg_root(&s->m, y[1]) == v : yo == OpFunctionCall || yo == OpCopyMemory || yo == OpCopyMemorySized) {
                    s->last[i] = (uint32_t)j + 1;
                    if (q && rl_op(&s->m, x[3]) == OpAccessChain && rl_w(&s->m, x[3], 0) >> 16 == 5 && rl_w(&s->m, x[3], 3) == v && rl_op(&s->m, rl_w(&s->m, x[3], 4)) == OpConstant)
                        for (int k = 0; k < q->nst; k++) if (rl_w(&s->m, q->stj[k], 3) == rl_w(&s->m, rl_w(&s->m, x[3], 4), 3) && rl_u32(&s->m, x[1])) s->from[i] = (uint32_t)j + 1;
                    break;
                }
                if (q ? 0 : yo == OpLabel) break;
            }
        }
        if (!f) {   // what a raw load may not pass: a write of memory, a barrier, another call, the invocation's end, anything unknown
            uint32_t sc = op == OpStore ? rg_class(&s->m, x[1]) : 0;
            int ok = op == OpLoad || op == OpConvertUToPtr || op == OpLabel || op == OpPhi || op == OpVariable || op == 8 || op == 317 || sv_pure(x, s->glsl) || (op == OpStore && (sc == SCPrivate || sc == RL_SCFunction || sc == 4 || sc == 3));   // (OpLine, OpNoLine; Workgroup, Output)
            if (!ok) open = s->ng;
            continue;
        }
        size_t k = open;
        for (; k < s->ng; k++) {
            if (s->g[k].fn != s->isfn[x[3]] || s->g[k].n == RG_CAP) continue;
            s->stamp++; if (!rg_need(s, x[4], s->g[k].pos, 0, 0) || !rg_need(s, x[5], s->g[k].pos, 0, 0)) continue;
            s->stamp++; rg_need(s, x[4], s->g[k].pos, 1, 0); rg_need(s, x[5], s->g[k].pos, 1, 0); break;
        }
        if (k == s->ng) s->g[s->ng++] = (rg_group){.pos = i, .fn = s->isfn[x[3]]};
        s->grp[i] = (uint32_t)k + 1; s->slot[i] = s->g[k].n; s->g[k].it[s->g[k].n++] = (uint32_t)i;
    }
    int k = 0; for (size_t j = 0; j < s->ng; j++) k += s->g[j].n > 1;
    return k;
}
// ---------- the group function ----------
void rg_copy(rg_t *s, size_t a, size_t e) {   // F's instructions again, with map's operands
    const uint32_t *w = s->m.w;
    for (size_t i = a; i < e; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == OpStore || (op == OpAccessChain && rl_gvar(&s->m, x[3]) == SCPrivate)) continue;   // (the result's words go to the group's own variables)
        uint32_t r = s->nb++; s->bad |= !put(&s->f, x[0]) || !put(&s->f, x[1]) || !put(&s->f, r);
        for (uint32_t k = 3; k < len; k++) s->bad |= !put(&s->f, !pf_lit(op, k) && x[k] < s->m.bound && s->map[x[k]] ? s->map[x[k]] : x[k]);
        s->map[x[2]] = r;
    }
}
static uint32_t rg_check(rg_t *s, const rg_fn *f, uint32_t lo, uint32_t hi) { s->map[f->plo] = lo; s->map[f->phi] = hi; rg_copy(s, f->e0, f->e1); return rg_get(s, f->cond); }
uint32_t rg_sel(rg_t *s, uint32_t t, uint32_t c, uint32_t a, uint32_t b) {
    if (rl_op(&s->m, t) == OpTypeVector) {   // (one condition for a vector needs SPIR-V 1.4)
        uint32_t c4 = s->nb++; RGE(&s->f, RGI(7, OpCompositeConstruct), s->tb4, c4, c, c, c, c); c = c4;
    }
    uint32_t r = s->nb++; RGE(&s->f, RGI(6, OpSelect), t, r, c, a, b); return r;
}
static uint32_t rg_word(rg_t *s, const rg_fn *f, int q, uint32_t v) {   // word q of F's array: read (v 0), or written
    uint32_t c = s->nb++, r = v; RGE(&s->f, RGI(5, OpAccessChain), f->stp[q], c, f->arr, f->stj[q]);
    if (v) RGE(&s->f, RGI(3, OpStore), c, v); else { r = s->nb++; RGE(&s->f, RGI(4, OpLoad), s->u32, r, c); }
    return r;
}
static void rg_seed(rg_t *s, const rg_fn *f, uint32_t plo, uint32_t phi) {   // F's kept entry := the one a hint names, when it holds the address (vka_gmem.h: chunk << 13 | entry in word 6)
    uint32_t lo = s->nb++, hi = s->nb++; const uint32_t U = s->u32;
    if (f->pt[0] == U) lo = plo; else RGE(&s->f, RGI(4, OpBitcast), U, lo, plo);
    if (f->pt[1] == U) hi = phi; else RGE(&s->f, RGI(4, OpBitcast), U, hi, phi);
    uint32_t c13 = rg_const(s, 13), c8191 = rg_const(s, 8191), c8 = rg_const(s, 8), zero = rg_const(s, 0), e = zero, k[6];
    uint32_t chunk = rg_op2(s, 197, U, rg_op2(s, PF_ShiftLeftLogical, U, hi, rg_const(s, 11)), rg_op2(s, PF_ShiftRightLogical, U, lo, rg_const(s, 21)));
    static const uint32_t step[3] = {0xffffffff, 1, 0};   // (the last one that fits wins: its own chunk)
    for (int j = 0; j < 3; j++) {
        uint32_t c = j < 2 ? rg_op2(s, OpIAdd, U, chunk, rg_const(s, step[j])) : chunk, h = rg_at(s, f, rg_op2(s, RL_IMul, U, rg_op2(s, RL_BitwiseAnd, U, c, c8191), c8), 6);
        uint32_t n = rg_op2(s, RL_BitwiseAnd, U, h, c8191), ok = rg_op2(s, RL_LogicalAnd, s->tbool, rg_op2(s, 171, s->tbool, n, zero), rg_op2(s, OpIEqual, s->tbool, rg_op2(s, PF_ShiftRightLogical, U, h, c13), c));
        e = rg_sel(s, U, ok, n, e);
    }
    uint32_t e8 = rg_op2(s, RL_IMul, U, e, c8), last = rg_op2(s, OpIEqual, s->tbool, e, c8191); for (uint32_t j = 0; j < 6; j++) k[j] = rg_at(s, f, e8, j);
    uint32_t n8 = rg_sel(s, U, last, e8, rg_op2(s, OpIAdd, U, e8, c8)), nlo = rg_at(s, f, n8, 0), nhi = rg_at(s, f, n8, 1);   // (after the last entry there is no next one: its end alone)
    uint32_t in = rg_op2(s, RL_LogicalAnd, s->tbool, rg_op2(s, 171, s->tbool, e, zero), rg_op2(s, RL_ULessThan, s->tbool, hi, rg_const(s, 256)));
    in = rg_op2(s, RL_LogicalAnd, s->tbool, in, rg_below(s, 178, k[0], k[1], lo, hi)); in = rg_op2(s, RL_LogicalAnd, s->tbool, in, rg_below(s, RL_ULessThan, lo, hi, k[2], k[3]));
    in = rg_op2(s, RL_LogicalAnd, s->tbool, in, rg_op2(s, RL_LogicalOr, s->tbool, last, rg_below(s, RL_ULessThan, lo, hi, nlo, nhi)));
    for (int j = 0; j < 6; j++) { uint32_t was = s->nb++; RGE(&s->f, RGI(4, OpLoad), U, was, f->kept[j]); RGE(&s->f, RGI(3, OpStore), f->kept[j], rg_sel(s, U, in, k[j], was)); }
}
// One group function for calls of F in groups of n: void G(lo0, hi0, lo1, ...), the results in its own Private variables gv (n of F's type, then n for each word)
static uint32_t rg_emit(rg_t *s, const rg_fn *f, uint32_t n, uint32_t *gv) {
    uint32_t p[2 * RG_CAP], g = s->nb++, pr = s->nb++, L[10], hit[RG_CAP], all = 0, slots = 1 + (uint32_t)f->nst;
    RGE(&s->d, RGI(4, OpTypePointer), pr, SCPrivate, f->ret);
    uint32_t *ty = s->fty[n];   // void(int, int, ...): declared once a size (a second F with other parameter types has no groups of its own)
    if (!ty[0]) { ty[0] = s->nb++; ty[1] = f->pt[0]; ty[2] = f->pt[1]; RGE(&s->d, RGI(3 + 2 * n, 33), ty[0], s->tvoid); for (uint32_t j = 0; j < n; j++) RGE(&s->d, f->pt[0], f->pt[1]); }
    for (uint32_t j = 0; j < n * slots; j++) { gv[j] = s->nb++; RGE(&s->d, RGI(4, OpVariable), j < n ? pr : f->stp[j / n - 1], gv[j], SCPrivate); }
    uint32_t zero = rg_const(s, 0), full = rg_const(s, n == 32 ? ~0u : (1u << n) - 1), bit[RG_CAP]; for (uint32_t j = 0; j < n; j++) bit[j] = rg_const(s, 1u << j);
    for (int k = 0; k < 10; k++) L[k] = s->nb++;   // entry, hot, cold, loop, body, hit, after, continue, end, the loop's end
    RGE(&s->f, RGI(5, OpFunction), s->tvoid, g, 0, ty[0]);
    for (uint32_t j = 0; j < 2 * n; j++) { p[j] = s->nb++; RGE(&s->f, RGI(3, OpFunctionParameter), f->pt[j & 1], p[j]); }
    RGE(&s->f, RGI(2, OpLabel), L[0]);
    // The checks, then the loads: each address with its own copy, the checks' values kept for the loads
    uint32_t (*km)[RG_MAXHOT] = calloc(n, sizeof *km); if (!km) { s->bad = 1; return 0; }
    for (uint32_t j = 0; j < n; j++) {
        hit[j] = rg_check(s, f, p[2 * j], p[2 * j + 1]); all = j ? rg_op2(s, RL_LogicalAnd, s->tbool, all, hit[j]) : hit[j]; uint32_t k = 0;
        for (size_t i = f->e0; i < f->e1; i += s->m.w[i] >> 16) { if (k == RG_MAXHOT) { s->bad = 1; break; } km[j][k++] = s->map[s->m.w[i + 2]]; }
    }
    RGE(&s->f, RGI(3, OpSelectionMerge), L[8], 0, RGI(4, OpBranchConditional), all, L[1], L[2], RGI(2, OpLabel), L[1]);
    for (uint32_t j = 0; j < n; j++) {
        uint32_t k = 0; s->map[f->plo] = p[2 * j]; s->map[f->phi] = p[2 * j + 1];
        for (size_t i = f->e0; i < f->e1 && k < RG_MAXHOT; i += s->m.w[i] >> 16) s->map[s->m.w[i + 2]] = km[j][k++];
        rg_copy(s, f->h0, f->h1); RGE(&s->f, RGI(3, OpStore), gv[j], rg_get(s, f->val));
        for (int q = 0; q < f->nst; q++) RGE(&s->f, RGI(3, OpStore), gv[n * (uint32_t)(q + 1) + j], rg_get(s, f->stv[q]));
    }
    free(km);
    // Else: the first address still open through F, then every open address the entry F kept holds
    uint32_t done = s->nb++, done2 = s->nb++, r = s->nb++, lo = p[2 * n - 2], hi = p[2 * n - 1], old[RG_CAP * (1 + RG_MAXST)], ws[RG_MAXST], dh, dm;
    RGE(&s->f, RGI(2, OpBranch), L[8], RGI(2, OpLabel), L[2]); uint32_t was[RG_MAXST];   // (F's array as it is: a word of an earlier call may still be read from it)
    for (int q = 0; q < f->nst; q++) was[q] = rg_word(s, f, q, 0);
    RGE(&s->f, RGI(2, OpBranch), L[3], RGI(2, OpLabel), L[3], RGI(7, OpPhi), s->u32, done, zero, L[2], done2, L[7],
        RGI(4, OpLoopMerge), L[9], L[7], 2, RGI(2, OpBranch), L[4], RGI(2, OpLabel), L[4]);   // (not unrolled)
    uint32_t nd = s->nb++; RGE(&s->f, RGI(4, 200), s->u32, nd, done);
    uint32_t cur = rg_op2(s, RL_BitwiseAnd, s->u32, nd, rg_op2(s, 130, s->u32, zero, nd)), is[RG_CAP];   // the lowest bit of ~done
    for (uint32_t j = 0; j < n; j++) is[j] = rg_op2(s, OpIEqual, s->tbool, cur, bit[j]);
    for (uint32_t j = n - 1; j-- > 0;) { lo = rg_sel(s, f->pt[0], is[j], p[2 * j], lo); hi = rg_sel(s, f->pt[1], is[j], p[2 * j + 1], hi); }
    if (s->seed && f->tb) rg_seed(s, f, lo, hi);
    RGE(&s->f, RGI(6, OpFunctionCall), f->ret, r, f->fn, lo, hi);
    for (int q = 0; q < f->nst; q++) ws[q] = rg_word(s, f, q, 0);
    for (uint32_t j = 0; j < n * slots; j++) {
        uint32_t t = j < n ? f->ret : s->u32, x = s->nb++; RGE(&s->f, RGI(4, OpLoad), t, x, gv[j]);
        old[j] = rg_sel(s, t, is[j % n], j < n ? r : ws[j / n - 1], x); RGE(&s->f, RGI(3, OpStore), gv[j], old[j]);
    }
    dm = rg_op2(s, 197, s->u32, done, cur); uint32_t in = rg_check(s, f, lo, hi);
    RGE(&s->f, RGI(3, OpSelectionMerge), L[6], 0, RGI(4, OpBranchConditional), in, L[5], L[6], RGI(2, OpLabel), L[5]); dh = dm;
    for (uint32_t j = 0; j < n; j++) {
        uint32_t c = rg_check(s, f, p[2 * j], p[2 * j + 1]), got = rg_op2(s, RL_BitwiseAnd, s->u32, dm, bit[j]), t = rg_op2(s, RL_LogicalAnd, s->tbool, c, rg_op2(s, OpIEqual, s->tbool, got, zero));
        rg_check(s, f, rg_sel(s, f->pt[0], t, p[2 * j], lo), rg_sel(s, f->pt[1], t, p[2 * j + 1], hi)); rg_copy(s, f->h0, f->h1);
        for (uint32_t q = 0; q < slots; q++) RGE(&s->f, RGI(3, OpStore), gv[n * q + j], rg_sel(s, q ? s->u32 : f->ret, t, rg_get(s, q ? f->stv[q - 1] : f->val), old[n * q + j]));
        dh = rg_op2(s, 197, s->u32, dh, rg_sel(s, s->u32, t, bit[j], zero));
    }
    RGE(&s->f, RGI(2, OpBranch), L[6], RGI(2, OpLabel), L[6], RGI(7, OpPhi), s->u32, done2, dm, L[4], dh, L[5]);
    uint32_t more = rg_op2(s, 171, s->tbool, done2, full);
    RGE(&s->f, RGI(2, OpBranch), L[7], RGI(2, OpLabel), L[7], RGI(4, OpBranchConditional), more, L[3], L[9], RGI(2, OpLabel), L[9]);
    for (int q = 0; q < f->nst; q++) rg_word(s, f, q, was[q]);
    RGE(&s->f, RGI(2, OpBranch), L[8], RGI(2, OpLabel), L[8], RGI(1, OpReturn), RGI(1, OpFunctionEnd));
    return g;
}
// ---------- the block again, its calls in groups ----------
static void rg_item(rg_t *s, size_t i, int value, int words) {   // a call in a group: its result, the words F leaves in its array
    const uint32_t *x = s->m.w + s->at[i]; const rg_group *g = s->g + s->grp[i] - 1; const rg_fn *f = s->fn + g->fn - 1; const uint32_t *gv = s->gv.w + g->id;
    if (value) RGE(&s->o, RGI(4, OpLoad), x[1], x[2], gv[s->slot[i]]);
    for (int q = 0; q < f->nst && words; q++) {
        uint32_t v = s->nb++, p = s->nb++;
        RGE(&s->o, RGI(4, OpLoad), s->u32, v, gv[g->n * (uint32_t)(q + 1) + s->slot[i]], RGI(5, OpAccessChain), f->stp[q], p, f->arr, f->stj[q], RGI(3, OpStore), p, v);
    }
}
static void rg_one(rg_t *s, size_t i, int moved) {
    const uint32_t *x = s->m.w + s->at[i];
    if (s->grp[i] && s->g[s->grp[i] - 1].n > 1) { rg_item(s, i, moved || s->mv[i] == i, !moved); return; }
    if (!moved && s->mv[i] != i) return;
    const uint32_t c = s->from[i];
    if (c && s->grp[c - 1] && s->g[s->grp[c - 1] - 1].n > 1) {   // a word of a call: from the group's variable
        const rg_group *g = s->g + s->grp[c - 1] - 1; const rg_fn *f = s->fn + g->fn - 1; uint32_t j = rl_w(&s->m, rl_w(&s->m, x[3], 4), 3); int q = 0;
        while (q < f->nst - 1 && rl_w(&s->m, f->stj[q], 3) != j) q++;
        RGE(&s->o, RGI(4, OpLoad), x[1], x[2], s->gv.w[g->id + g->n * (uint32_t)(q + 1) + s->slot[c - 1]]); return;
    }
    s->bad |= !put_n(&s->o, x, x[0] >> 16);
}
static void rg_write(rg_t *s) {
    const uint32_t *w = s->m.w; size_t *head = calloc(s->n + 1, sizeof *head), *next = calloc(s->n + 1, sizeof *next); if (!head || !next) { s->bad = 1; free(head); free(next); return; }
    for (size_t i = s->n; i-- > 0;) if (s->mv[i] != i) { next[i] = head[s->mv[i]]; head[s->mv[i]] = i + 1; }   // what moved to each place, in the order it had
    for (size_t i = 0, k = 0; i < s->n; i++) {
        for (size_t j = head[i]; j; j = next[j - 1]) rg_one(s, j - 1, 1);
        while (k < s->ng && s->g[k].pos < i) k++;
        if (k < s->ng && s->g[k].pos == i && s->g[k].n > 1) {
            rg_group *g = s->g + k; const rg_fn *f = s->fn + g->fn - 1; uint32_t gv[RG_CAP * (1 + RG_MAXST)], n = g->n, id = rg_emit(s, f, n, gv), r = s->nb++;
            g->id = (uint32_t)s->gv.n; s->bad |= !put_n(&s->gv, gv, n * (1 + (uint32_t)f->nst)); RGE(&s->o, RGI(4 + 2 * n, OpFunctionCall), s->tvoid, r, id);
            for (uint32_t j = 0; j < n; j++) RGE(&s->o, w[s->at[g->it[j]] + 4], w[s->at[g->it[j]] + 5]);
        }
        if (s->bad) break;
        rg_one(s, i, 0);
    }
    free(head); free(next);
}
// The module's types and definitions and its raw load functions: 1, 0 when it has none (or is not read)
int rg_read(rg_t *s, size_t *epp, int any, size_t nf) {
    rl_mod *m = &s->m; const uint32_t *w = m->w; size_t nw = m->nw, ep = 0; uint32_t entry = 0;
    if (!any || !(m->at = calloc(w[3] + 1, 4))) return 0;
    m->bound = w[3]; s->nb = m->bound;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, r = 0;
        if (op == OpFunction && m->first_fn == nw) m->first_fn = i;
        if (i < m->first_fn) {
            if (op == OpEntryPoint) { if (ep) return 0; ep = i; entry = w[i + 2]; }   // (one entry point)
            if (op == 11 && !strcmp((const char *)(w + i + 2), "GLSL.std.450")) s->glsl = w[i + 1];
            if (op >= OpTypeVoid && op <= OpTypeForwardPointer && len >= 2) r = w[i + 1];
            else if (((op >= OpConstantTrue && op <= OpSpecConstantOp) || op == OpVariable) && len >= 3) r = w[i + 2];
            if (op == OpTypeVoid) s->tvoid = r; if (op == OpTypeBool) s->tbool = r; if (op == OpTypeVector && s->tbool && w[i + 2] == s->tbool && w[i + 3] == 4) s->tb4 = r; if (op == OpTypeInt && w[i + 2] == 32 && !w[i + 3]) s->u32 = r;
        } else if (op == OpLabel) r = w[i + 1];
        else if (!no_result(op) && len >= 3) r = w[i + 2];
        if (r && r < m->bound) m->at[r] = (uint32_t)i;
    }
    if (!ep || !w[ep + 1] || !s->tvoid || !s->tbool || !s->u32) return 0;   // (a vertex shader's loads are read direct in a copy of its main: vk_android_spv.py direct_raw_loads)
    if (!(s->fn = calloc(nf, sizeof *s->fn)) || !(s->isfn = calloc(m->bound, 4)) || !(s->map = calloc(m->bound, 4))) return 0;
    for (size_t i = m->first_fn, a = i; i < nw; i += w[i] >> 16) {
        if ((w[i] & 0xffff) == OpFunction) a = i;
        else if ((w[i] & 0xffff) == OpFunctionEnd && w[a + 2] != entry && rg_shape(s, a, i, s->fn + s->nfn) && s->fn[s->nfn].pt[0] == s->fn[0].pt[0] && s->fn[s->nfn].pt[1] == s->fn[0].pt[1]) { s->isfn[w[a + 2]] = (uint32_t)++s->nfn; }
    }
    if (!s->nfn) return 0;
    *epp = ep; return 1;
}
uint32_t *vka_spv_rawgroup(const uint32_t *w, size_t nw, int mode, size_t *out_nw, int *groups, int *calls) {
    rg_t S = {.m = {w, nw, nw, 0, NULL}, .seed = mode == 2}, *s = &S; rl_mod *m = &s->m; size_t ep = 0, nf = 0; vec_t o = {0}; int any = 0; *out_nw = 0; *groups = *calls = 0;
    if (mode < 1 || mode > 2 || nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return NULL;
    for (size_t i = 5; i < nw; i += w[i] >> 16) { if (!(w[i] >> 16) || i + (w[i] >> 16) > nw) return NULL; any |= (w[i] & 0xffff) == OpConvertUToPtr; nf += (w[i] & 0xffff) == OpFunction; }
    if (!rg_read(s, &ep, any, nf)) goto out;
    if (!s->tb4) { s->tb4 = s->nb++; RGE(&s->d, RGI(4, OpTypeVector), s->tb4, s->tbool, 4); }
    int raw = 0;
    for (size_t i = m->first_fn, blk = 0; i < nw && !s->bad;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction) raw = s->isfn[w[i + 2]] != 0;
        if (op != OpLabel || raw) { s->bad |= !put_n(&s->o, w + i, len); i += len; continue; }
        for (blk = i; i < nw && !is_term(w[i] & 0xffff); i += w[i] >> 16) {}
        i += w[i] >> 16; int g = rg_block(s, blk, i); if (s->bad) break;
        if (!g) { s->bad |= !put_n(&s->o, w + blk, i - blk); continue; }
        for (size_t k = 0; k < s->ng; k++) if (s->g[k].n > 1) *calls += (int)s->g[k].n;
        *groups += g; rg_write(s);
    }
    if (s->bad || !*groups) goto out;
    size_t dn = w[1] >= 0x10400 ? s->gv.n : 0;   // the declarations in front, the new variables in the entry point's list (SPIR-V 1.4), the group functions behind
    int bad = !put_n(&o, w, 5) || !put_n(&o, w + 5, ep - 5);
    if (((w[ep] >> 16) + dn) > 0xffff) goto out;
    bad |= !put(&o, RGI((w[ep] >> 16) + dn, OpEntryPoint)) || !put_n(&o, w + ep + 1, (w[ep] >> 16) - 1) || !put_n(&o, s->gv.w, dn);
    size_t e2 = ep + (w[ep] >> 16); bad |= !put_n(&o, w + e2, m->first_fn - e2);
    bad |= !put_n(&o, s->d.w, s->d.n) || !put_n(&o, s->o.w, s->o.n) || !put_n(&o, s->f.w, s->f.n);
    if (bad) { free(o.w); o.w = NULL; } else { o.w[3] = s->nb; *out_nw = o.n; }
out:
    if (!o.w) *groups = *calls = 0;
    rg_free(s); return o.w;
}
