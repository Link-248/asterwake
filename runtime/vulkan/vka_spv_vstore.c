// vka_spv_vstore: a mesh shader's vertices written straight to their outputs, without a copy in workgroup memory.
//
// The translator keeps every vertex in a workgroup array and copies it to the outputs at the end (translator SpirvMeshEntry: mesh_vertex_copy, mesh_plane_store):
//
//     main: copy[own vertices] = defaults; barrier; body; barrier; outputs[own vertices] = f(copy[own vertices])        body: mesh_plane_store(word, value) for each value
//
// That array is most of the workgroup memory (8 KB for 96 vertices of 21 values), and the memory decides how many workgroups an Adreno core runs at once. In the compute
// form an output may be written at any time, by any lane, so here:
//
//     main: seen[own vertices] = 0; barrier; body; barrier; outputs of own vertices not seen = f(defaults)              body: vstore(vertex, values...) at the vertex's last value
//
// vstore is made from main's own f. Everything is matched by shape, nothing by name; a module that differs in anything is left alone. Only for the way to the compute form
#include "vka_spvpatch_parts.h"
enum { VS_PLANES = 64, VS_OUT = 32, VS_BASES = 8, VS_GROUPS = 256, VS_FNS = 16, VS_NEWC = 64 };
#define VSI(n, op) ((uint32_t)(n) << 16 | (op))
typedef struct { uint32_t vert, def, block, entry, n, id[VS_PLANES], bits, fn; size_t last; uint64_t set; } vs_group;   // the values of one vertex in one block (id by plane), the last call; def: the block of the vertex number, entry: the function's first block
typedef struct {
    const uint32_t *w; size_t nw; rl_mod m; uint32_t nb, u32, tb, tv, var, store, pw;   // var: the copy; store: mesh_plane_store; pw: pointer to a workgroup uint
    uint32_t planes, verts, chunk; size_t main, main_end;
    uint32_t base[VS_BASES], nbase, dflt[VS_PLANES]; uint64_t have;   // main's products vertex x planes; the default of each plane
    struct { size_t at; uint64_t set; } out[VS_OUT]; uint32_t nout;   // the first base's stores to the outputs, the planes each needs
    vs_group g[VS_GROUPS]; uint32_t ng;
    struct { uint64_t set; uint32_t bits, id, ft; } fn[VS_FNS]; uint32_t nfn;
    uint32_t *term, *stack, gen;   // where each block ends; for vs_reach
    uint32_t *map, arg[VS_PLANES], v; uint8_t *drop, *taint;   // map: a value's copy in the function being made; arg: its value of each plane; taint: 1 + the base it came from
    struct { uint32_t val, id; } nc[VS_NEWC]; uint32_t nnc; int bad;
    vec_t c, f;   // new module-level instructions; new functions
} vs_t;
static uint32_t vs_const(vs_t *s, uint32_t val) {
    for (uint32_t i = 0; i < s->nnc; i++) if (s->nc[i].val == val) return s->nc[i].id;
    if (s->nnc == VS_NEWC) { s->bad = 1; return 0; }
    uint32_t id = 0;
    for (size_t i = 5; i < s->m.first_fn && !id; i += s->w[i] >> 16) if (s->w[i] == VSI(4, 43) && s->w[i + 1] == s->u32 && s->w[i + 3] == val) id = s->w[i + 2];
    if (!id) { id = s->nb++; s->bad |= !put_n(&s->c, (uint32_t[]){VSI(4, 43), s->u32, id, val}, 4); }
    s->nc[s->nnc].val = val; s->nc[s->nnc++].id = id; return id;
}
static int vs_num(const vs_t *s, uint32_t id, uint32_t *v) { if (rl_op(&s->m, id) != 43 || !rl_i32(&s->m, rl_w(&s->m, id, 1))) return 0; *v = rl_w(&s->m, id, 3); return 1; }
static uint32_t vs_bare(const vs_t *s, uint32_t id) { while (rl_op(&s->m, id) == 124) id = rl_w(&s->m, id, 3); return id; }
static uint32_t vs_with(const vs_t *s, uint32_t id, uint32_t op, uint32_t *k) {   // id = (x op constant k), or (k op x) where that is the same: x, 0 when it is not
    id = vs_bare(s, id); if (rl_op(&s->m, id) != op) return 0;
    uint32_t a = rl_w(&s->m, id, 3), b = rl_w(&s->m, id, 4);
    if (vs_num(s, b, k)) return vs_bare(s, a);
    return (op == 128 || op == 132 || op == 199) && vs_num(s, a, k) ? vs_bare(s, b) : 0;
}
static uint32_t vs_mul(const vs_t *s, uint32_t id, uint32_t *k) {   // id = x * constant k, or a shift that says so
    uint32_t x = vs_with(s, id, 132, k); if (x) return x;
    x = vs_with(s, id, 196, k); if (!x || *k > 31) return 0;
    *k = 1u << *k; return x;
}
static int vs_reload(const vs_t *s, uint32_t a, uint32_t b) {   // two loads of one local variable in one block, and nothing between that may change it
    const uint32_t p = rl_w(&s->m, a, 3); size_t i = s->m.at[a], e = s->m.at[b]; if (p != rl_w(&s->m, b, 3) || rl_op(&s->m, p) != 59 || rl_w(&s->m, p, 3) != 7) return 0;
    if (i > e) { size_t t = i; i = e; e = t; }
    for (; i < e; i += s->w[i] >> 16) {
        uint32_t op = s->w[i] & 0xffff; if (op == OpLabel) return 0;
        for (uint32_t k = 1; op != 61 && k < s->w[i] >> 16; k++) if (s->w[i + k] == p) return 0;
    }
    return 1;
}
static int vs_same(const vs_t *s, uint32_t a, uint32_t b) {   // one value, though worked out twice from the same operands
    a = vs_bare(s, a); b = vs_bare(s, b); if (a == b) return 1;
    uint32_t op = rl_op(&s->m, a); if (op == 61 && rl_op(&s->m, b) == 61) return vs_reload(s, a, b); if (op != rl_op(&s->m, b) || (op != 128 && op != 132 && op != 194 && op != 196 && op != 199)) return 0;
    return vs_bare(s, rl_w(&s->m, a, 3)) == vs_bare(s, rl_w(&s->m, b, 3)) && vs_bare(s, rl_w(&s->m, a, 4)) == vs_bare(s, rl_w(&s->m, b, 4));
}
static size_t vs_end(const vs_t *s, size_t i) { while (i < s->nw && (s->w[i] & 0xffff) != 56) i += s->w[i] >> 16; return i; }
// mesh_plane_store(word, value): if (word < all) { v = word / chunk * 32 + (word % chunk & 31); if (v < verts) copy[v * planes + (word % chunk >> 5)] = value; }
static int vs_plane_store(vs_t *s, size_t a, size_t e, size_t st) {
    const uint32_t *w = s->w, *p = w + a + 5; uint32_t k[8] = {0}, all = 0, lim = 0, ops = 0, ifs = 0;
    if (w[a + 1] != s->tv || p[0] != VSI(3, OpFunctionParameter) || p[3] != VSI(3, OpFunctionParameter) || p[1] != s->u32 || p[4] != s->u32 || w[st + 2] != p[5]) return 0;
    uint32_t word = p[2], ptr = w[st + 1], sum = rl_w(&s->m, ptr, 4), row = rl_w(&s->m, sum, 3), pl = rl_w(&s->m, sum, 4);
    if (rl_w(&s->m, ptr, 0) >> 16 != 5 || rl_op(&s->m, sum) != 128) return 0;
    uint32_t v = vs_with(s, row, 132, &k[0]), r1 = vs_with(s, pl, 194, &k[1]); if (!v || !r1 || rl_op(&s->m, v) != 128) return 0;
    uint32_t q = vs_with(s, rl_w(&s->m, v, 3), 132, &k[2]), r2 = vs_with(s, rl_w(&s->m, v, 4), 199, &k[3]); if (!q || !r2) return 0;
    if (vs_with(s, q, 134, &k[4]) != word || vs_with(s, r1, 137, &k[5]) != word || vs_with(s, r2, 137, &k[6]) != word) return 0;
    for (size_t i = a; i < e; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff; ops++;
        if (op != 250) continue;
        uint32_t c = w[i + 1], x = rl_op(&s->m, c) == 176 ? rl_w(&s->m, c, 3) : 0; ifs++;
        if (!(x == word && vs_num(s, rl_w(&s->m, c, 4), &all)) && !(x == v && vs_num(s, rl_w(&s->m, c, 4), &lim))) return 0;
    }
    s->planes = k[0]; s->chunk = k[4]; s->verts = lim;
    return ifs == 2 && ops <= 28 && k[1] == 5 && k[2] == 32 && k[3] == 31 && k[4] == k[5] && k[4] == k[6] && k[0] && k[0] <= VS_PLANES && k[4] == 32 * k[0] && lim && !(lim & 31) && lim <= 32 * VS_BASES && all == lim * k[0];
}
static int vs_slot(vs_t *s, uint32_t ptr, uint32_t *base, uint32_t *n) {   // main: the base and the plane of an access to the copy
    const uint32_t i = rl_w(&s->m, ptr, 4); uint32_t k, x = vs_with(s, i, 128, &k); *n = x ? k : 0; if (!x) x = i;
    uint32_t p = 0, v = vs_mul(s, x, &p); if (!v || p != s->planes || *n >= p) return 0;
    for (*base = 0; *base < s->nbase; ++*base) if (vs_same(s, vs_mul(s, s->base[*base], &p), v)) return 1;
    if (s->nbase == VS_BASES) return 0;
    s->base[s->nbase++] = x; return 1;
}
static uint32_t vs_vertex(const vs_t *s, uint32_t base) { uint32_t k; return vs_mul(s, s->base[base], &k); }
static int vs_needs(vs_t *s, uint32_t id, uint64_t *set, int depth) {   // the planes a value of main needs; what else it is made of must be arithmetic
    size_t a = id < s->m.bound ? s->m.at[id] : 0; if (!a || depth > 24) return 0;
    if (a < s->main || a > s->main_end) return a < s->m.first_fn;   // (a constant)
    const uint32_t *x = s->w + a; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, b, n;
    if (op == 61) { if (rl_w(&s->m, x[3], 3) != s->var || !vs_slot(s, x[3], &b, &n) || b) return 0; *set |= 1ull << n; return 1; }
    if (op != 124 && op != 80 && op != 12 && op != 81 && op != 127 && op != 129 && op != 131 && op != 133 && op != 136 && op != 169) return 0;
    for (uint32_t k = op == 12 ? 5 : 3; k < (op == 81 ? 4 : len); k++) if (!vs_needs(s, x[k], set, depth + 1)) return 0;
    return 1;
}
static int vs_main(vs_t *s) {   // main's side: the defaults, and what it makes of the copy
    const uint32_t *w = s->w; uint32_t b, n, bar = 0, per[VS_BASES] = {0}, seen[VS_BASES] = {0};
    for (size_t i = s->main; i < s->main_end; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, t = 0;
        if (op == 224) bar++;
        if (op == 65 && x[3] == s->var) { if (len != 5 || x[1] != s->pw || !vs_slot(s, x[2], &b, &n)) return 0; s->drop[i] = 1; continue; }
        uint32_t src = op == 62 || op == 61 ? x[op == 62 ? 1 : 3] : 0;
        if (src && rl_op(&s->m, src) == 65 && rl_w(&s->m, src, 3) == s->var) {
            if (len > (op == 62 ? 3 : 4) || !vs_slot(s, src, &b, &n)) return 0;
            s->drop[i] = 1;
            if (op == 61) { if (bar < 2) return 0; s->taint[x[2]] = (uint8_t)(b + 1); continue; }
            uint32_t c = x[2]; if (bar || rl_op(&s->m, c) != 43 || rl_w(&s->m, c, 1) != s->u32) return 0;
            if (s->have >> n & 1 ? s->dflt[n] != c : b != 0) return 0;
            s->dflt[n] = c; s->have |= 1ull << n; seen[b]++; continue;
        }
        for (uint32_t k = 1; k < len; k++) if (!pf_lit(op, k) && x[k] < s->m.bound && s->taint[x[k]]) { if (t && t != s->taint[x[k]]) return 0; t = s->taint[x[k]]; }
        if (!t) continue;
        s->drop[i] = 1;
        if (op != 62) { if (len < 3 || no_result(op) || op == OpPhi || op == 57) return 0; s->taint[x[2]] = (uint8_t)t; continue; }
        const uint32_t p = x[1], v = rl_w(&s->m, p, 3);
        if (len != 3 || s->taint[p] || rl_op(&s->m, p) != 65 || rl_gvar(&s->m, v) != 3 || !vs_same(s, rl_w(&s->m, p, 4), vs_vertex(s, t - 1))) return 0;
        s->drop[s->m.at[p]] = 1; per[t - 1]++;
        if (t > 1) continue;
        if (s->nout == VS_OUT) return 0;
        uint64_t set = 0; if (!vs_needs(s, x[2], &set, 0) || !set) return 0;
        s->out[s->nout].at = i; s->out[s->nout++].set = set;
    }
    if (bar != 2 || s->nbase * 32 != s->verts || !s->nout || s->have != (s->planes == 64 ? ~0ull : (1ull << s->planes) - 1)) return 0;
    uint32_t own = vs_vertex(s, 0), cover = 0, k = 0;
    for (b = 0; b < s->nbase; b++) {
        uint32_t v = vs_vertex(s, b); k = 0; if (v != own && vs_with(s, v, 128, &k) != own) return 0;
        if (k & 31 || k >= s->verts || per[b] != per[0] || seen[b] != s->planes) return 0;
        cover |= 1u << k / 32;
    }
    return cover == (1u << s->nbase) - 1;
}
static int vs_reach(vs_t *s, uint32_t from, uint32_t to, uint32_t no, uint32_t no2) {   // a way from the end of one block to another (0: out of the function) that leaves out two
    uint32_t n = 0; s->stack[n++] = from; s->gen++;
    while (n) {
        const uint32_t *x = s->w + s->term[s->stack[--n]]; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op != 249 && op != 250 && op != 251) { if (!to) return 1; continue; }
        for (uint32_t k = op == 249 ? 1 : 2; k < (op == 250 ? 4 : len); k += op == 251 ? 2 : 1) {
            uint32_t b = x[k]; if (b >= s->m.bound || b == no || b == no2 || s->map[b] == s->gen) continue;
            if (b == to) return 1;
            s->map[b] = s->gen; s->stack[n++] = b;
        }
    }
    return 0;
}
static int vs_dom(vs_t *s, const vs_group *a, const vs_group *b) { return a->block == a->entry || (b->block != b->entry && !vs_reach(s, a->entry, b->block, a->block, 0)); }
static uint32_t vs_def(const vs_group *a, const vs_group *b) { return a->vert == b->vert ? b->def : 0; }   // past this block the number is another one
// An output that needs values of several blocks: the last of them writes it, with the values of the blocks before it, which must always have run by then. push: a block that
// always runs later writes everything
static int vs_split(vs_t *s, int push) {
    uint64_t own[VS_GROUPS]; vs_group *g = s->g;
    for (uint32_t j = 0; j < s->ng; j++) { own[j] = g[j].set; g[j].bits = 0; for (uint32_t o = 0; o < s->nout; o++) if (own[j] & s->out[o].set) g[j].bits |= 1u << o; }
    for (uint32_t j = 0; j < s->ng; j++) for (uint32_t k = 0; k < s->ng && push && g[j].bits; k++) {
        if (k == j || !vs_same(s, g[j].vert, g[k].vert) || g[j].entry != g[k].entry || !vs_dom(s, &g[j], &g[k])) continue;
        if (vs_reach(s, g[j].block, 0, g[k].block, 0) || (g[j].def && vs_reach(s, g[j].block, g[j].def, g[k].block, 0))) continue;
        g[k].bits |= g[j].bits; g[j].bits = 0;
    }
    uint32_t any = 0;
    for (uint32_t j = 0; j < s->ng; j++) {
        uint64_t need = 0; any |= g[j].bits; for (uint32_t o = 0; o < s->nout; o++) if (g[j].bits >> o & 1) need |= s->out[o].set;
        g[j].set = own[j] & need;
        for (uint32_t n = 0; n < s->planes; n++) {
            uint32_t from = 0, late[VS_GROUPS]; int found = 0; if (!((need & ~own[j]) >> n & 1)) continue;
            for (uint32_t k = 0; k < s->ng; k++) if (k != j && own[k] >> n & 1 && vs_same(s, g[j].vert, g[k].vert)) {
                if (g[k].entry != g[j].entry) return 0;
                if (vs_reach(s, g[k].block, g[j].block, vs_def(&g[k], &g[j]), 0)) late[from++] = k;
            }
            for (uint32_t a = 0; a < from && !found; a++) {   // the one that always ran, and none of the others after it
                const vs_group *k = &g[late[a]]; int last = vs_dom(s, k, &g[j]);
                for (uint32_t b = 0; b < from && last; b++) if (b != a) last = !vs_reach(s, g[late[b]].block, g[j].block, k->block, vs_def(&g[late[b]], &g[j]));
                if (last) { found = 1; g[j].id[n] = k->id[n]; g[j].set |= 1ull << n; }
            }
            if (from && !found) return 0;
        }
    }
    return any != 0;
}
static int vs_calls(vs_t *s) {   // the body's side: the calls of each block, by vertex
    const uint32_t *w = s->w; uint32_t from = 0, entry = 0, label = 0;
    for (size_t i = s->m.first_fn; i < s->nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, k = 0, sh, r, c;
        if (op == OpFunction) entry = 0;
        if (op == OpLabel) { from = s->ng; label = x[1]; if (!entry) entry = label; }
        if (label) s->term[label] = (uint32_t)i;
        if (op == 56) label = 0;
        if (op == 249 || op == 250 || op == 251 || (op >= 252 && op <= 255)) label = 0;
        if (op != 57 || x[3] != s->store) continue;
        if (x[0] >> 16 != 6) return 0;
        uint32_t b = vs_with(s, x[4], 194, &k), off = 0; if (!b || k != 2) return 0;
        for (uint32_t t; (t = vs_with(s, b, 128, &k)); b = t) off += k;
        if (off & 127 || off / 128 >= s->planes || rl_op(&s->m, b) != 128) return 0;
        uint32_t p = rl_w(&s->m, b, 3), q = rl_w(&s->m, b, 4), hi = vs_mul(s, p, &k); if (!hi) { uint32_t t = p; p = q; q = t; hi = vs_mul(s, p, &k); }
        if (!hi || k != 4 * s->chunk) return 0;
        uint32_t lo = vs_with(s, q, 199, &c); if (!lo || c != 124) return 0;
        hi = vs_with(s, hi, 194, &sh); lo = vs_mul(s, lo, &r); if (!hi || !lo || sh != 5 || r != 4 || !vs_same(s, hi, lo)) return 0;
        vs_group *g = NULL; for (uint32_t j = from; j < s->ng && !g; j++) if (vs_same(s, s->g[j].vert, hi)) g = &s->g[j];
        if (!g) {
            if (s->ng == VS_GROUPS) return 0;
            g = &s->g[s->ng++]; memset(g, 0, sizeof *g); g->vert = hi; g->block = label; g->entry = entry;
            for (size_t a = s->m.at[entry]; a < s->m.at[hi]; a += w[a] >> 16) if ((w[a] & 0xffff) == OpLabel) g->def = w[a + 1];
        }
        uint32_t n = off / 128; if (g->set >> n & 1) return 0;
        g->set |= 1ull << n; g->id[n] = x[5]; g->last = i; s->drop[i] = 1;
    }
    return s->ng && (vs_split(s, 1) || vs_split(s, 0));
}
static uint32_t vs_copy(vs_t *s, uint32_t id) {   // a value of main, worked out again in the new function
    size_t a = s->m.at[id]; if (vs_same(s, id, vs_vertex(s, 0))) return s->v;
    if (a < s->main || a > s->main_end) return id;
    if (s->map[id]) return s->map[id];
    const uint32_t *x = s->w + a; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, b, n, y[32];
    if (op == 61) { vs_slot(s, x[3], &b, &n); return s->arg[n]; }
    if (len > 32) { s->bad = 1; return 0; }
    memcpy(y, x, len * 4);
    for (uint32_t k = op == 12 ? 5 : 3; k < (op == 81 ? 4 : len); k++) y[k] = vs_copy(s, x[k]);
    s->map[id] = y[2] = s->nb++; s->bad |= !put_n(&s->f, y, len); return y[2];
}
static void vs_outputs(vs_t *s, uint32_t o) { const uint32_t *x = s->w + s->out[o].at; uint32_t p = vs_copy(s, x[1]), v = vs_copy(s, x[2]); s->bad |= !put_n(&s->f, (uint32_t[]){VSI(3, 62), p, v}, 3); }
static uint32_t vs_begin(vs_t *s, uint32_t args, uint32_t *p) {   // void f(uint, ...): its id, the parameters' in p
    uint32_t ft = 0, id = s->nb++;
    for (size_t i = 5; i < s->m.first_fn && !ft; i += s->w[i] >> 16) {
        const uint32_t *x = s->w + i; if (x[0] != VSI(3 + args, 33) || x[2] != s->tv) continue;
        uint32_t k = 0; while (k < args && x[3 + k] == s->u32) k++;
        if (k == args) ft = x[1];
    }
    for (uint32_t i = 0; i < s->nfn && !ft; i++) if (__builtin_popcountll(s->fn[i].set) + 1 == (int)args) ft = s->fn[i].ft;
    if (!ft) { ft = s->nb++; s->bad |= !put_n(&s->c, (uint32_t[]){VSI(3 + args, 33), ft, s->tv}, 3); for (uint32_t k = 0; k < args; k++) s->bad |= !put_n(&s->c, &s->u32, 1); }
    s->bad |= !put_n(&s->f, (uint32_t[]){VSI(5, OpFunction), s->tv, id, 0, ft}, 5);
    for (uint32_t k = 0; k < args; k++) { p[k] = s->nb++; s->bad |= !put_n(&s->f, (uint32_t[]){VSI(3, OpFunctionParameter), s->u32, p[k]}, 3); }
    s->bad |= !put_n(&s->f, (uint32_t[]){VSI(2, OpLabel), s->nb++}, 2); memset(s->map, 0, s->m.bound * 4);
    s->fn[s->nfn].ft = ft; return id;
}
static uint32_t vs_if(vs_t *s, uint32_t op, uint32_t a, uint32_t b) {   // if (a op b) {: the label that closes it
    uint32_t c = s->nb++, in = s->nb++, end = s->nb++;
    s->bad |= !put_n(&s->f, (uint32_t[]){VSI(5, op), s->tb, c, a, b, VSI(3, 247), end, 0, VSI(4, 250), c, in, end, VSI(2, OpLabel), in}, 14); return end;
}
static void vs_fi(vs_t *s, uint32_t end) { s->bad |= !put_n(&s->f, (uint32_t[]){VSI(2, 249), end, VSI(2, OpLabel), end}, 4); }
static uint32_t vs_seen(vs_t *s) { uint32_t p = s->nb++; s->bad |= !put_n(&s->f, (uint32_t[]){VSI(5, 65), s->pw, p, s->var, s->v}, 5); return p; }
static void vs_functions(vs_t *s, uint32_t *rest) {
    uint32_t p[VS_PLANES + 1], all = s->nout == 32 ? ~0u : (1u << s->nout) - 1; int whole = 1;
    for (uint32_t j = 0; j < s->ng; j++) whole &= !s->g[j].bits || s->g[j].bits == all;
    for (uint32_t j = 0; j < s->ng; j++) {   // vstore, one for each set of planes
        vs_group *g = &s->g[j]; uint32_t k = 0, n = (uint32_t)__builtin_popcountll(g->set); while (k < s->nfn && (s->fn[k].set != g->set || s->fn[k].bits != g->bits)) k++;
        if (!g->bits) continue;
        g->n = n; if (k < s->nfn) { g->fn = s->fn[k].id; continue; }
        if (s->nfn + 1 >= VS_FNS) { s->bad = 1; return; }
        uint32_t f = vs_begin(s, n + 1, p), end = vs_if(s, 176, s->v = p[0], vs_const(s, s->verts)); k = 1;
        for (uint32_t i = 0; i < s->planes; i++) s->arg[i] = g->set >> i & 1 ? p[k++] : s->dflt[i];
        for (uint32_t o = 0; o < s->nout; o++) if (g->bits >> o & 1) vs_outputs(s, o);
        uint32_t q = vs_seen(s), c = vs_const(s, g->bits);
        s->bad |= whole ? !put_n(&s->f, (uint32_t[]){VSI(3, 62), q, c}, 3) : !put_n(&s->f, (uint32_t[]){VSI(7, 241), s->u32, s->nb++, q, vs_const(s, 2), vs_const(s, 0), c}, 7);
        vs_fi(s, end); s->bad |= !put_n(&s->f, (uint32_t[]){VSI(1, 253), VSI(1, 56)}, 2);
        s->fn[s->nfn].set = g->set; s->fn[s->nfn].bits = g->bits; g->fn = s->fn[s->nfn++].id = f;
    }
    *rest = vs_begin(s, 1, p); s->v = p[0]; memcpy(s->arg, s->dflt, sizeof s->arg);   // what no lane wrote of a vertex: the defaults
    uint32_t q = vs_seen(s), m = s->nb++; s->bad |= !put_n(&s->f, (uint32_t[]){VSI(4, 61), s->u32, m, q}, 4);
    uint32_t end = vs_if(s, 171, m, vs_const(s, all));
    for (uint32_t o = 0; o < s->nout; o++) {
        if (whole) { vs_outputs(s, o); continue; }
        uint32_t b = s->nb++; s->bad |= !put_n(&s->f, (uint32_t[]){VSI(5, 199), s->u32, b, m, vs_const(s, 1u << o)}, 5);
        uint32_t e = vs_if(s, 170, b, vs_const(s, 0)); memset(s->map, 0, s->m.bound * 4); vs_outputs(s, o); vs_fi(s, e);
    }
    vs_fi(s, end); s->bad |= !put_n(&s->f, (uint32_t[]){VSI(1, 253), VSI(1, 56)}, 2);
}
static int vs_write(vs_t *s, size_t fa, size_t fe, uint32_t rest, vec_t *o) {
    const uint32_t *w = s->w; uint32_t zero = vs_const(s, 0), arr = s->nb++, pa = s->nb++, b, n, reset = 0, left[VS_BASES] = {0}, j = 0; int ok = !s->bad;
    ok &= put_n(&s->c, (uint32_t[]){VSI(4, 28), arr, s->u32, vs_const(s, s->verts), VSI(4, 32), pa, 4, arr, VSI(4, 59), pa, s->var, 4}, 12);
    for (size_t i = s->main; i < s->main_end; i += w[i] >> 16) if (s->drop[i] && (w[i] & 0xffff) == 62 && s->taint[w[i + 2]]) left[s->taint[w[i + 2]] - 1]++;
    ok &= put_n(o, w, 5);
    for (size_t i = 5; i < s->nw && ok; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (i == s->m.first_fn) ok &= put_n(o, s->c.w, s->c.n);
        if ((i >= fa && i <= fe) || (op == 59 && x[2] == s->var)) continue;
        if (op == 5 || op == 71) { size_t a = x[1] < s->m.bound ? s->m.at[x[1]] : 0; if (a && (s->drop[a] || (a >= fa && a <= fe))) continue; }
        if (!s->drop[i]) { ok &= put_n(o, x, len); continue; }
        if (op == 62 && !s->taint[x[2]] && vs_slot(s, x[1], &b, &n) && !(reset >> b & 1)) {   // the first default of these vertices: not seen yet
            uint32_t p = s->nb++; reset |= 1u << b; ok &= put_n(o, (uint32_t[]){VSI(5, 65), s->pw, p, s->var, vs_vertex(s, b), VSI(3, 62), p, zero}, 8);
        } else if (op == 62 && s->taint[x[2]] && !--left[b = s->taint[x[2]] - 1]) ok &= put_n(o, (uint32_t[]){VSI(5, 57), s->tv, s->nb++, rest, vs_vertex(s, b)}, 5);
        else if (op == 57) for (j = 0; j < s->ng; j++) if (s->g[j].bits && s->g[j].last == i) {
            const vs_group *g = &s->g[j]; uint32_t v = g->vert, t = rl_w(&s->m, v, 1);
            if (t != s->u32) { v = s->nb++; ok &= put_n(o, (uint32_t[]){VSI(4, 124), s->u32, v, g->vert}, 4); }
            ok &= put_n(o, (uint32_t[]){VSI(5 + g->n, 57), s->tv, s->nb++, g->fn, v}, 5); for (n = 0; n < s->planes; n++) if (g->set >> n & 1) ok &= put_n(o, &g->id[n], 1);
        }
    }
    ok &= put_n(o, s->f.w, s->f.n) && !s->bad; if (ok) o->w[3] = s->nb;
    return ok;
}
uint32_t *vka_spv_vstore(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > (1u << 22)) return NULL;
    uint32_t entry = 0, uses = 0, rest = 0; size_t fa = 0, fe = 0, st = 0; int done = 0; vec_t o = {0};
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        if (!(w[i] >> 16) || i + (w[i] >> 16) > nw) return NULL;
        if ((w[i] & 0xffff) == 15) { if (entry || (w[i] >> 16) < 3 || w[i + 1] != 5365) return NULL; entry = w[i + 2]; }
    }
    if (!entry || entry >= w[3]) return NULL;
    vs_t *s = calloc(1, sizeof *s); if (!s) return NULL;
    s->w = w; s->nw = nw; s->nb = w[3]; s->m = (rl_mod){w, nw, 0, w[3], calloc(w[3], 4)}; s->map = calloc(w[3], 4); s->term = calloc(w[3], 4); s->stack = calloc(w[3] + 1, 4); s->drop = calloc(nw, 1); s->taint = calloc(w[3], 1);
    if (!s->m.at || !s->map || !s->term || !s->stack || !s->drop || !s->taint) goto out;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, id = 0;
        if (op == OpFunction && !s->m.first_fn) s->m.first_fn = i;
        if (op == 11 || op == OpLabel || (op >= 19 && op <= 38)) id = len > 1 ? x[1] : 0;
        else if ((op >= 41 && op <= 52) || op == 1 || op == 59 || op == OpFunction || (s->m.first_fn && len >= 3 && !no_result(op) && op != 5295)) id = len > 2 ? x[2] : 0;
        if (id >= w[3]) goto out;
        if (id) s->m.at[id] = (uint32_t)i;
        if (op == 19) s->tv = x[1];
        if (op == 20) s->tb = x[1];
        if (op == OpTypeInt && len == 4 && x[2] == 32 && !x[3]) s->u32 = x[1];
    }
    if (!s->m.first_fn || !s->m.at[entry] || !s->tv || !s->tb || !s->u32) goto out;
    s->main = s->m.at[entry]; s->main_end = vs_end(s, s->main);
    for (size_t i = s->m.first_fn; i < nw && !fa; i += w[i] >> 16) {   // the function that does nothing but store into a workgroup array
        if ((w[i] & 0xffff) != OpFunction || i == s->main || w[i] >> 16 != 5) continue;
        size_t e = vs_end(s, i), one = 0; int n = 0;
        for (size_t k = i; k < e; k += w[k] >> 16) if ((w[k] & 0xffff) == 62) { n++; one = k; }
        uint32_t v = n == 1 && rl_op(&s->m, w[one + 1]) == 65 ? rl_w(&s->m, w[one + 1], 3) : 0;
        if (!v || rl_gvar(&s->m, v) != 4 || w[one] >> 16 != 3 || e - i > 160) continue;
        s->var = v; s->pw = rl_w(&s->m, w[one + 1], 1); s->store = w[i + 2];
        if (vs_plane_store(s, i, e, one)) { fa = i; fe = e; st = one; }
    }
    if (!fa || !st) goto out;
    if (!vs_main(s) || !vs_calls(s)) goto out;
    for (size_t i = s->m.first_fn; i < nw; i += w[i] >> 16) {   // no other use of either
        uint32_t op = w[i] & 0xffff; if (i >= fa && i <= fe) continue;
        for (uint32_t k = 1; k < w[i] >> 16; k++) uses += !pf_lit(op, k) && (w[i + k] == s->var || w[i + k] == s->store) && !s->drop[i];
    }
    if (uses) goto out;
    vs_functions(s, &rest); done = !s->bad && vs_write(s, fa, fe, rest, &o);
out:
    if (!done) { free(o.w); o.w = NULL; } else *out_nw = o.n;
    free(s->m.at); free(s->map); free(s->term); free(s->stack); free(s->drop); free(s->taint); free(s->c.w); free(s->f.w); free(s); return o.w;
}
