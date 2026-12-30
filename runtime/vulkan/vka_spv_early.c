// vka_spv_early: a task or mesh shader that throws its workgroup away late, stopped early.
//
// Culling shaders work out the whole lane first and test "does this lane draw?" near the end: `if (!alive) return;` after thousands of instructions, though what decides it (a
// distance, a flag in a constant buffer) is known near the top. Here the decision is asked at the top of the longest stretch without an outside effect before that test (R):
//
//     any = subgroupAny(may)            may: true wherever alive can be true
//     if (!any) { TAIL; return; }       TAIL: what follows R up to the test, for lanes that are not alive
//     R ... TAIL ... if (!alive) return; ...      as before
//
// may is alive's own logic. An input of it that is plain arithmetic on constant data moves up with what it needs (the same instruction, not a copy, so both see the same
// bits); any other is tried with both values, and the results are or-ed. TAIL is a copy with alive replaced by its dead value; when anything in it still needs a value of R that cannot
// move, the module is left alone. So lanes that skip do exactly the writes they would have done, and nothing about a game or a shader is known here
#include "vka_spvpatch_parts.h"
enum { ES_MIN_WORDS = 1500, ES_SLICE = 128, ES_MOVES = 256, ES_UNKNOWN = 3, ES_CHAIN = 8192, ES_DEPTH = 1500, ES_NEWC = 32, ES_LATER = 64 };   // R's least size; most instructions one input, all inputs move; most inputs tried both ways; ...; most places tried in one stretch
enum { ES_READY = 1, ES_LOGIC, ES_BOOL, ES_BITS };   // a value of alive's logic: there at P, worked out again, tried as false and true, tried as 0 and ~0
typedef struct { size_t start, j, end; int up; uint8_t live, esc, never; } es_con;   // a selection (start == j: its merge instruction) or loop (start: its label) of the tail, up to its merge label; up: the one around it
typedef struct {
    const uint32_t *w; rl_mod m; uint32_t nb, glsl, u32, tb;
    uint32_t *cl, *fv, *em; uint8_t *fk, *mv, *flat, *fc, *tch, *st, *lr, *wr, *rd;   // by id: the copy's id; a value known when dead, and whether; may's id this round; moves to P; made in a depth 0 block; a function without outside effect (1 yes, 2 no, 3 being looked at); a local R writes; ES_*; Private variables (and functions looked through for them) read after this function, written by what may go, read by the copy
    size_t p, t0, x0; uint32_t nmv, unk[ES_UNKNOWN], nunk, round;
    struct { uint32_t id, type, val; } nc[ES_NEWC]; uint32_t nnc;
    es_con *con; int ncon; uint8_t *lv;   // the tail's constructs; by word: an instruction of the tail without a value that the copy keeps
    size_t hm, from, to, late; int more, bad;   // from: P not before this, in the stretch that ends at to; late: where the copy could have had what it lacked (0: nowhere)
    vec_t c, e;
} es_t;
static int es_lit(uint32_t op, uint32_t k) { return pf_lit(op, k) || (k == 4 && (op == 342 || (op >= 349 && op <= 364))); }   // (a group operation)
static int es_int(const es_t *s, uint32_t t) { return t && (t == s->tb || rl_i32(&s->m, t)); }
static uint32_t es_type(const es_t *s, uint32_t id) { return rl_op(&s->m, id) == OpLabel ? 0 : rl_w(&s->m, id, 1); }
static uint32_t es_class(const es_t *s, uint32_t ptr) { uint32_t t = es_type(s, ptr); return rl_op(&s->m, t) == OpTypePointer ? rl_w(&s->m, t, 2) : ~0u; }
static uint32_t es_root(const es_t *s, uint32_t ptr) { for (uint32_t o; (o = rl_op(&s->m, ptr)) == 65 || o == 66 || o == 83;) ptr = rl_w(&s->m, ptr, 3); return ptr; }
static int es_known(const es_t *s, uint32_t id, uint32_t *v) {
    if (id >= s->m.bound) { for (uint32_t i = 0; i < s->nnc; i++) if (s->nc[i].id == id) { *v = s->nc[i].val; return 1; } return 0; }
    if (s->fk[id]) { *v = s->fv[id]; return 1; }
    uint32_t op = rl_op(&s->m, id);
    if (op == 41 || op == 42) { *v = op == 41; return 1; }
    if ((op == 43 || op == 46) && es_int(s, rl_w(&s->m, id, 1))) { *v = op == 43 ? rl_w(&s->m, id, 3) : 0; return 1; }
    return 0;
}
static uint32_t es_const(es_t *s, uint32_t type, uint32_t val) {
    for (uint32_t i = 0; i < s->nnc; i++) if (s->nc[i].type == type && s->nc[i].val == val) return s->nc[i].id;
    for (size_t i = 5; i < s->m.first_fn; i += s->w[i] >> 16) {
        const uint32_t *x = s->w + i; uint32_t op = x[0] & 0xffff;
        if ((op == 41 || op == 42 || op == 43) && x[1] == type && (op == 43 ? x[3] == val : (op == 41) == val)) return x[2];
    }
    if (s->nnc == ES_NEWC) return 0;
    uint32_t id = s->nb++; s->nc[s->nnc].id = id; s->nc[s->nnc].type = type; s->nc[s->nnc++].val = val;
    if (!(type == s->tb ? put_n(&s->c, (uint32_t[]){RLI(3, val ? 41 : 42), type, id}, 3) : put_n(&s->c, (uint32_t[]){RLI(4, 43), type, id, val}, 4))) return 0;
    return id;
}
static int es_fold(const es_t *s, const uint32_t *x, const uint32_t *arg, uint32_t *r) {   // the result, when what is known of the operands (ids arg[3..]) gives it
    uint32_t op = x[0] & 0xffff, len = x[0] >> 16, v[3] = {0}; int k[3] = {0};
    if (len < 4 || len > 6 || !es_int(s, x[1])) return 0;
    if (op == 349) { if (len == 6 && x[4] == 0 && es_known(s, arg[5], v) && !v[0]) { *r = 0; return 1; } return 0; }   // the sum over the lanes of 0
    for (uint32_t i = 3; i < len; i++) k[i - 3] = es_known(s, arg[i], &v[i - 3]);
    int both = k[0] && k[1];
    switch (op) {
    case 83: case 124: *r = v[0]; return k[0] && es_int(s, es_type(s, x[3]));
    case 128: *r = v[0] + v[1]; return both;
    case 132: *r = v[0] * v[1]; if ((k[0] && !v[0]) || (k[1] && !v[1])) { *r = 0; return 1; } return both;
    case 164: case 170: *r = v[0] == v[1]; return both;
    case 165: case 171: *r = v[0] != v[1]; return both;
    case 166: case 197: *r = v[0] | v[1]; { uint32_t all = op == 166 ? 1 : ~0u; if ((k[0] && v[0] == all) || (k[1] && v[1] == all)) { *r = all; return 1; } } return both;
    case 167: case 199: *r = v[0] & v[1]; if ((k[0] && !v[0]) || (k[1] && !v[1])) { *r = 0; return 1; } return both;
    case 168: *r = !v[0]; return k[0];
    case 169: if (k[0]) { *r = v[0] ? v[1] : v[2]; return v[0] ? k[1] : k[2]; } *r = v[1]; return k[1] && k[2] && v[1] == v[2];
    case 198: *r = v[0] ^ v[1]; return both;
    case 200: *r = ~v[0]; return k[0];
    default: return 0;
    }
}
static int es_quiet(const es_t *s, const uint32_t *x) {   // makes a value and does nothing else, whatever it reads
    uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
    return sv_pure(x, s->glsl) || op == 1 || op == 68 || (op == 61 && !(len > 4 && x[4] & 1)) || (op >= 86 && op <= 98) || (op >= 103 && op <= 107) || (op >= 333 && op <= 366);
}
static int es_moves(const es_t *s, size_t j) {   // ... and gives the same earlier: R writes nothing outside its own variables, and what comes after R's first effect may read only what no shader writes
    const uint32_t *x = s->w + j; uint32_t c = (x[0] & 0xffff) == 61 ? es_class(s, x[3]) : 0;
    if (!es_quiet(s, x) || (x[0] & 0xffff) == 1) return 0;
    if ((x[0] & 0xffff) != 61) return j < s->t0 || sv_pure(x, s->glsl);
    return c == 0 || c == 1 || c == 2 || c == 9 || (j < s->t0 && (c == 12 || c == 5349 || c == 5402));   // UniformConstant, Input, Uniform, PushConstant; StorageBuffer, PhysicalStorageBuffer, TaskPayloadWorkgroupEXT
}
static int es_clean(es_t *s, const uint32_t *x, int callee) {   // no effect outside the function's own variables and Private ones nothing reads after it, and it goes on
    uint32_t op = x[0] & 0xffff;
    if (es_quiet(s, x) || op == 8 || op == 317 || op == 59 || op == OpPhi || (op >= 246 && op <= 251)) return 1;
    if (op == 62) {
        if ((x[0] >> 16) > 3 && x[3] & 1) return 0;
        uint32_t c = es_class(s, x[1]), v = es_root(s, x[1]);
        if (c != 6 || rl_op(&s->m, v) != 59) return c == RL_SCFunction;
        return s->lr[v] ? 0 : (s->wr[v] = 1);
    }
    if (op == OpReturn || op == OpReturnValue) return callee;
    if (op != OpFunctionCall || rl_op(&s->m, x[3]) != OpFunction) return 0;
    uint8_t *c = &s->fc[x[3]];
    if (*c) return *c == 1;
    *c = 3; int ok = 1; size_t i = s->m.at[x[3]];
    for (i += s->w[i] >> 16; ok && i < s->m.nw && (s->w[i] & 0xffff) != OpFunctionEnd; i += s->w[i] >> 16) ok = (s->w[i] & 0xffff) == 55 || es_clean(s, s->w + i, 1);
    *c = ok ? 1 : 2; return ok;
}
static size_t es_end(const es_t *s, size_t i) {   // a block's merge instruction, or its last one without a merge
    for (;; i += s->w[i] >> 16) { uint32_t op = s->w[i] & 0xffff; if (op == 246 || op == 247 || (op >= 249 && op <= 255) || op == OpFunctionEnd || op == 4416 || op == 5294) return i; }
}
static void es_reads(es_t *s, uint8_t *rd, const uint32_t *x) {   // marks the Private variables x reads, a call: all its function does
    uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
    for (uint32_t k = 1; k < len; k++) {
        uint32_t id = x[k]; if (es_lit(op, k) || id >= s->m.bound || !s->m.at[id]) continue;
        if (op == OpFunctionCall && k == 3) {
            if (rd[id] || rl_op(&s->m, id) != OpFunction) continue;
            rd[id] = 1;
            for (size_t i = s->m.at[id]; i < s->m.nw && (s->w[i] & 0xffff) != OpFunctionEnd; i += s->w[i] >> 16) es_reads(s, rd, s->w + i);
        } else if (es_class(s, id) == 6 && !(op == 62 && k == 1) && !((op == 65 || op == 66 || op == 83) && k < 4)) rd[es_root(s, id)] = 1;
    }
}
static void es_last(es_t *s, uint32_t f, uint32_t entry) {   // lr: what main reads after its one call of f, in no loop; else all that is read anywhere
    const uint32_t *w = s->w; size_t c = 0, n = 0, i = s->m.at[entry], loop = 0; uint32_t bd = s->m.bound;
    memset(s->fc, 0, bd); memset(s->lr, 0, bd); memset(s->wr, 0, bd);
    if (f == entry) return;
    for (size_t j = s->m.first_fn; j < s->m.nw; j += w[j] >> 16) if ((w[j] & 0xffff) == OpFunctionCall && w[j + 3] == f) { c = j; n++; }
    for (size_t j = i; j < c && (w[j] & 0xffff) != OpFunctionEnd; j += w[j] >> 16) {
        if ((w[j] & 0xffff) == 246 && w[j + 1] < bd && s->m.at[w[j + 1]] > loop) loop = s->m.at[w[j + 1]];
        if (n == 1 && j + (w[j] >> 16) == c && loop < c) i = c + (w[c] >> 16);
    }
    for (; i < s->m.nw && (w[i] & 0xffff) != OpFunctionEnd; i += w[i] >> 16) es_reads(s, s->lr, w + i);
}
static int es_there(const es_t *s, uint32_t id) { return !s->m.at[id] || s->m.at[id] < s->p || s->mv[id]; }
// id and what it needs go to P (up to `most` instructions of depth 0 before `end`); 0, and nothing moves: it cannot
static int es_move(es_t *s, uint32_t id, size_t end) {
    uint32_t list[ES_SLICE], n = 0, done = 0;
    if (es_there(s, id)) return 1;
    list[n++] = id; s->mv[id] = 1;
    while (done < n) {
        size_t j = s->m.at[list[done++]]; const uint32_t *x = s->w + j; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (j >= end || !s->flat[x[2]] || !es_moves(s, j)) goto no;
        for (uint32_t k = 3; k < len; k++) {
            if (es_lit(op, k)) continue;
            if (x[k] >= s->m.bound) goto no;
            if (es_there(s, x[k])) continue;
            if (n == ES_SLICE) goto no;
            s->mv[x[k]] = 1; list[n++] = x[k];
        }
    }
    if (s->nmv + n > ES_MOVES) goto no;
    s->nmv += n; return 1;
no:
    while (n) s->mv[list[--n]] = 0;
    return 0;
}
static int es_logic(uint32_t op) { return op == 83 || op == 124 || (op >= 164 && op <= 171) || (op >= 197 && op <= 200); }
// What alive's logic is made of; sets st. Returns 2 when the value has bits of an ES_BITS input (which only bit by bit logic may use), 1 otherwise, 0: not a value this can work with
static int es_find(es_t *s, uint32_t id, int depth) {
    if (id >= s->m.bound || !s->m.at[id] || !es_int(s, es_type(s, id))) return 0;
    if (s->st[id]) return s->st[id] == ES_BITS || s->em[id] == 2 ? 2 : 1;
    if (es_move(s, id, ~(size_t)0)) { s->st[id] = ES_READY; return 1; }
    const uint32_t *x = s->w + s->m.at[id]; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, was = s->nunk; int r = es_logic(op) && depth < ES_DEPTH;
    for (uint32_t k = 3; k < len && r; k++) { int q = es_find(s, x[k], depth + 1); r = !q ? 0 : q > r ? q : r; }
    if (r == 2 && x[1] == s->tb) r = 0;   // a test of a number not known: itself the input
    if (r) { s->st[id] = ES_LOGIC; s->em[id] = (uint32_t)r; return r; }
    while (s->nunk > was) s->st[s->unk[--s->nunk]] = 0;
    // (values worked out from those stay marked ES_LOGIC; es_may finds an input without a value then and gives up)
    if (s->nunk == ES_UNKNOWN) return 0;
    s->unk[s->nunk++] = id; s->st[id] = x[1] == s->tb ? ES_BOOL : ES_BITS; return s->st[id] == ES_BITS ? 2 : 1;
}
static uint32_t es_may(es_t *s, uint32_t id) {   // the value this round (em, cleared for each); 0: gave up
    if (s->st[id] == ES_READY) return id;
    if (s->em[id]) return s->em[id];
    const uint32_t *x = s->w + s->m.at[id]; uint32_t len = x[0] >> 16, a[8], v;
    if (s->st[id] == ES_BOOL || s->st[id] == ES_BITS) {
        for (uint32_t i = 0; i < s->nunk; i++) if (s->unk[i] == id) return s->em[id] = es_const(s, x[1], s->round >> i & 1 ? (s->st[id] == ES_BOOL ? 1 : ~0u) : 0);
        return 0;
    }
    if (s->st[id] != ES_LOGIC || len > 8) return 0;
    a[0] = x[0]; a[1] = x[1];
    for (uint32_t k = 3; k < len; k++) if (!(a[k] = es_may(s, x[k]))) return 0;
    if (es_fold(s, x, a, &v)) return s->em[id] = es_const(s, x[1], v);
    a[2] = s->nb++;
    return put_n(&s->e, a, len) ? s->em[id] = a[2] : 0;
}
static uint32_t es_op2(es_t *s, uint32_t op, uint32_t a, uint32_t b) {   // a new bool of e
    uint32_t id = s->nb++; return put_n(&s->e, (uint32_t[]){RLI(b ? 5 : 4, op), s->tb, id, a, b}, b ? 5 : 4) ? id : 0;
}
// What the copy of the tail keeps: outside effects, and what those need: values, the constructs around them, and what is stored in the function's own variables they read
static int es_need(es_t *s, uint32_t id, int depth);
static void es_live(es_t *s, int c, int depth) {   // construct c runs in the copy, so those around it do
    for (; c >= 0 && !s->con[c].live; c = s->con[c].up) {
        s->con[c].live = 1; s->con[c].never = 0; s->more = 1;
        size_t b = s->con[c].j + (s->w[s->con[c].j] >> 16); uint32_t op = s->w[b] & 0xffff;
        if ((op == 250 || op == 251) && !es_need(s, s->w[b + 1], depth + 1)) s->bad = 1;
    }
}
static int es_around(const es_t *s, size_t i) {   // the innermost construct with i
    int r = -1; for (int c = 0; c < s->ncon && s->con[c].start <= i; c++) if (i < s->con[c].end) r = c;
    return r;
}
static void es_wrote(es_t *s, uint32_t r) {   // late: after R's last write of the local r
    for (size_t j = s->p; j < s->t0; j += s->w[j] >> 16) {
        uint32_t op = s->w[j] & 0xffff, l = s->w[j] >> 16;
        for (uint32_t k = op == 62 ? 1 : 4; k < (op == 62 ? 2 : op == OpFunctionCall ? l : 0); k++) if (es_class(s, s->w[j + k]) == RL_SCFunction && es_root(s, s->w[j + k]) == r) s->late = j + l;
    }
}
static int es_need(es_t *s, uint32_t id, int depth) {   // it is there, known, moves up, or is copied too
    if (id >= s->m.bound || depth > ES_DEPTH || s->bad) return 0;
    if (es_there(s, id) || s->fk[id] || s->cl[id]) return 1;
    size_t j = s->m.at[id]; const uint32_t *x = s->w + j; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
    if (j < s->x0 && j < s->t0) { if (es_move(s, id, s->t0)) return 1; s->late = j + len; return 0; }
    if (op == OpLabel || j >= s->hm || (j < s->t0 && (op == OpPhi || !s->flat[id] || !es_quiet(s, x)))) return 0;
    if (!es_quiet(s, x) && op != OpPhi) return s->lv[j] || es_clean(s, x, 0) ? (s->lv[j] = 1, s->more = 1, s->cl[id] = s->nb++, 1) : 0;   // (a call: es_tail does its operands)
    s->cl[id] = s->nb++; s->more = 1; es_reads(s, s->rd, x);
    if (op == 61 && es_class(s, x[3]) == RL_SCFunction) {
        uint32_t r = es_root(s, x[3]);
        if (s->tch[r] & 1) { es_wrote(s, r); return 0; }   // R wrote it
        s->tch[r] |= 2;
    }
    if (j >= s->t0) es_live(s, es_around(s, j), depth);
    if (op == OpPhi) {
        size_t l = j; for (int c = 0; c < s->ncon; c++) if (s->con[c].end < j && (l == j || s->con[c].end > l)) l = s->con[c].end;
        for (int c = 0; c < s->ncon; c++) if (s->con[c].end == l) es_live(s, c, depth);
    }
    for (uint32_t k = 3; k < len; k++) if (!es_lit(op, k) && !(op == OpPhi && !(k & 1)) && !es_need(s, x[k], depth + 1)) return 0;
    return !s->bad;
}
static int es_skip(const es_t *s, size_t i) { for (int c = es_around(s, i); c >= 0; c = s->con[c].up) if (s->con[c].never) return 1; return 0; }
static int es_tail(es_t *s) {
    const uint32_t *w = s->w; int n = 0;
    for (size_t j = s->t0; j < s->hm; j += w[j] >> 16) n += (w[j] & 0xffff) == 246 || (w[j] & 0xffff) == 247;
    if (n > 2000 || !(s->con = calloc((size_t)n + 1, sizeof *s->con))) return 0;
    size_t lab = 0;
    for (size_t j = s->t0; j < s->hm; j += w[j] >> 16) {
        uint32_t op = w[j] & 0xffff; if (op == OpLabel) lab = j;
        if (op != 246 && op != 247) continue;
        es_con *c = &s->con[s->ncon]; c->start = op == 246 ? lab : j; c->j = j; c->end = w[j + 1] < s->m.bound ? s->m.at[w[j + 1]] : 0; c->up = es_around(s, c->start);
        if (!c->start || c->end <= j || c->end > s->hm || (c->up >= 0 && c->end >= s->con[c->up].end)) return 0;
        size_t b = j + 3; uint32_t v;
        if (op == 247 && (w[b] & 0xffff) == 250 && es_known(s, w[b + 1], &v)) c->never = w[b + (v ? 2 : 3)] == w[j + 1];
        s->ncon++;
    }
    for (size_t j = s->t0; j < s->hm; j += w[j] >> 16) {   // a branch out of a construct other than to its end
        uint32_t op = w[j] & 0xffff, l = w[j] >> 16;
        if (op < 249 || op > 251) continue;
        for (uint32_t k = op == 249 ? 1 : 2; k < l; k++) {
            size_t t = pf_lit(op, k) ? 0 : w[j + k] < s->m.bound ? s->m.at[w[j + k]] : 0; if (!t) continue;
            for (int c = es_around(s, j); c >= 0; c = s->con[c].up) if (t < s->con[c].start || t > s->con[c].end) s->con[c].esc = 1;
        }
    }
    do {
        s->more = 0;
        for (size_t j = s->t0; j < s->hm && !s->bad; j += w[j] >> 16) {
            uint32_t op = w[j] & 0xffff, l = w[j] >> 16; int none = no_result(op) || op == 5295, c;
            if (s->lv[j] == 2 || op == OpLabel || op == OpPhi || op == 8 || op == 317 || op == 246 || op == 247 || op == 249 || es_quiet(s, w + j)) continue;
            if (!(op == OpFunctionCall || op == 62 || op == 99 || op == 225 || (op >= 227 && op <= 242) || op == 250 || op == 251 || op == OpReturn || op == 5295)) return 0;
            if (es_skip(s, j)) continue;
            c = es_around(s, j);
            if (op == 250 || op == 251) { if (c < 0 || !s->con[c].live || j == s->con[c].j + (w[s->con[c].j] >> 16)) continue; }   // (a construct's own: es_live)
            else if (!s->lv[j] && es_clean(s, w + j, 0)) {   // it only writes own variables: when one of them is read
                int read = 0; for (uint32_t k = op == 62 ? 1 : 4; k < (op == 62 ? 2 : l); k++) read |= es_class(s, w[j + k]) == RL_SCFunction && s->tch[es_root(s, w[j + k])] & 2;
                if (!read) continue;
            }
            s->lv[j] = 2; s->more = 1; es_live(s, c, 0); es_reads(s, s->rd, w + j);
            if (!none && !s->cl[w[j + 2]]) s->cl[w[j + 2]] = s->nb++;
            for (uint32_t k = op == 250 || op == 251 || none ? 1 : 3; k < l; k++) {
                if (es_lit(op, k) || ((op == 250 || op == 251) && k > 1) || (op == OpFunctionCall && k == 3)) continue;
                if (op == OpFunctionCall && k > 3 && es_class(s, w[j + k]) == RL_SCFunction) { uint32_t r = es_root(s, w[j + k]); if (s->tch[r] & 1) { es_wrote(s, r); return 0; } s->tch[r] |= 2; }
                if (!es_need(s, w[j + k], 0)) return 0;
            }
        }
        for (int c = 0; c < s->ncon; c++) if (s->con[c].esc && (s->con[c].up < 0 || s->con[s->con[c].up].live) && !es_skip(s, s->con[c].j)) es_live(s, c, 0);
    } while (s->more && !s->bad);
    for (uint32_t i = 0; i < s->m.bound; i++) if (s->rd[i] && s->wr[i]) return 0;
    return !s->bad;
}
static uint32_t es_map(es_t *s, uint32_t id) { return es_there(s, id) ? id : s->fk[id] ? es_const(s, es_type(s, id), s->fv[id]) : s->cl[id] ? s->cl[id] : id; }
// The test's value x and what it is when the lane leaves (*dead): c is `leave` there
static uint32_t es_alive(const es_t *s, uint32_t c, uint32_t leave, uint32_t *dead) {
    for (;;) {
        uint32_t op = rl_op(&s->m, c), a = rl_w(&s->m, c, 3), b = rl_w(&s->m, c, 4), v;
        if (op == 168) { c = a; leave = !leave; continue; }
        if ((op == 171 && !leave) || (op == 170 && leave)) {
            if (es_known(s, a, &v) && !v) { uint32_t t = a; a = b; b = t; }
            if (es_known(s, b, &v) && !v && es_int(s, es_type(s, a)) && es_type(s, a) != s->tb) { c = a; leave = 0; continue; }
        }
        *dead = leave; return c;
    }
}
// 1: o is the module with this function's test asked before its longest stretch of fewer than *most words (whose length *most becomes)
static int es_function(es_t *s, size_t f, size_t *most, vec_t *o) {
    const uint32_t *w = s->w; size_t *ch = malloc((ES_CHAIN + 1) * sizeof *ch), n = 0, fe = f, under = *most; int ok = 0;
    *most = s->late = 0;
    if (!ch) return 0;
    for (; fe < s->m.nw && (w[fe] & 0xffff) != OpFunctionEnd; fe += w[fe] >> 16) if ((w[fe] & 0xffff) == 55) goto out;   // (the bodies looked for take nothing)
    // The blocks every lane that gets there passes: from the entry, each branch or each selection's and loop's merge, as long as all between stays between
    size_t c = f; while (c < fe && (w[c] & 0xffff) != OpLabel) c += w[c] >> 16;
    while (c < fe && n < ES_CHAIN) {
        ch[n++] = c;
        size_t e = es_end(s, c); uint32_t op = w[e] & 0xffff, to = op == 246 || op == 247 || op == 249 ? w[e + 1] : 0; size_t nx = to && to < s->m.bound ? s->m.at[to] : 0; int in = nx > c;
        for (size_t i = e; in && i < nx; i += w[i] >> 16) {
            uint32_t bo = w[i] & 0xffff, l = w[i] >> 16;
            if (bo < 249 || bo > 251) continue;
            for (uint32_t k = bo == 249 ? 1 : 2; k < l; k++) { if (pf_lit(bo, k)) continue; size_t t = w[i + k] < s->m.bound ? s->m.at[w[i + k]] : 0; in &= t > c - (op == 246) && t <= nx; }
        }
        if (!in) break;
        c = nx;
    }
    // The longest stretch without an outside effect that has such a test after it
    size_t p = 0, t0 = 0, hm = 0, start = 0; uint32_t plab = 0, tlab = 0, slab = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        size_t e = es_end(s, ch[i]), stop = 0; int loop = (w[e] & 0xffff) == 246;
        for (size_t j = ch[i] + 2; j < ch[i + 1]; j += w[j] >> 16) {
            uint32_t op = w[j] & 0xffff;
            if (!loop && j < e && op != OpPhi && op != OpVariable && !start && j >= s->from) { start = j; slab = w[ch[i] + 1]; }
            if (!loop && j == e && !start && j >= s->from) { start = j; slab = w[ch[i] + 1]; }
            if (es_clean(s, w + j, 0)) continue;
            stop = j < e ? j : e;
            if (start && !loop && stop - start > t0 - p && stop - start < under && (!s->from || stop == s->to)) {
                for (size_t h = i; h + 1 < n; h++) {   // the first test after it whose other side only returns
                    size_t m = es_end(s, ch[h]), b = m + (w[m] >> 16); if ((w[m] & 0xffff) != 247 || (w[b] & 0xffff) != 250) continue;
                    uint32_t side = w[b + 2] == w[m + 1] ? w[b + 3] : w[b + 2]; size_t q = side < s->m.bound ? s->m.at[side] : 0;
                    if (side == w[m + 1] || !q || (w[q + 2] & 0xffff) != OpReturn || m < stop) continue;
                    p = start; plab = slab; t0 = stop; tlab = w[ch[i] + 1]; hm = m; break;
                }
            }
            start = 0; if (j >= e) break;   // (what lies deeper starts none)
        }
    }
    *most = t0 - p;
    if (!p || t0 - p < ES_MIN_WORDS) goto out;
    size_t b = hm + (w[hm] >> 16); uint32_t dead, x = es_alive(s, w[b + 1], w[b + 2] != w[hm + 1], &dead);
    if (x >= s->m.bound || !s->m.at[x] || es_known(s, x, &(uint32_t){0}) || !es_int(s, es_type(s, x))) goto out;
    s->p = p; s->t0 = t0; s->x0 = s->m.at[x];
    for (size_t i = 0; i + 1 < n; i++) {
        size_t e = es_end(s, ch[i]); if ((w[e] & 0xffff) == 246) continue;
        for (size_t j = ch[i] + 2; j < e; j += w[j] >> 16) if ((w[j] >> 16) >= 3 && !no_result(w[j] & 0xffff)) s->flat[w[j + 2]] = 1;
    }
    for (size_t j = p; j < t0; j += w[j] >> 16) {
        uint32_t op = w[j] & 0xffff, l = w[j] >> 16;
        for (uint32_t k = op == 62 ? 1 : 4; k < (op == 62 ? 2 : op == OpFunctionCall ? l : 0); k++) if (es_class(s, w[j + k]) == RL_SCFunction) s->tch[es_root(s, w[j + k])] = 1;
    }
    // may
    if (!es_find(s, x, 0)) goto out;
    uint32_t may = 0, zero = 0;
    for (s->round = 0; s->round < 1u << s->nunk; s->round++) {
        memset(s->em, 0, s->m.bound * 4);
        uint32_t r = es_may(s, x), v; if (!r) goto out;
        if (es_known(s, r, &v)) { if (v != dead) goto out; continue; }   // (alive whatever the rest is: nothing to ask)
        if (es_type(s, x) != s->tb) { if (!(zero = es_const(s, es_type(s, x), 0)) || !(r = es_op2(s, 171, r, zero))) goto out; }
        else if (dead && !(r = es_op2(s, 168, r, 0))) goto out;
        if (!(may = may ? es_op2(s, 166, may, r) : r)) goto out;
    }
    uint32_t scope = may ? es_const(s, s->u32, 3) : 0, any = s->nb++, lgo = s->nb++, lstop = s->nb++;
    if (!scope) goto out;
    // What is known when the lane is not alive, then the tail's copy
    s->fk[x] = 1; s->fv[x] = dead;
    for (size_t j = s->x0 + (w[s->x0] >> 16); j < hm; j += w[j] >> 16) {
        uint32_t v; if ((w[j] >> 16) < 4 || no_result(w[j] & 0xffff) || !es_fold(s, w + j, w + j, &v)) continue;
        s->fk[w[j + 2]] = 1; s->fv[w[j + 2]] = v;
    }
    s->hm = hm; s->cl[tlab] = lstop;
    for (size_t j = t0; j < hm; j += w[j] >> 16) if ((w[j] & 0xffff) == OpLabel) s->cl[w[j + 1]] = s->nb++;
    if (!es_tail(s)) goto out;
    size_t left = t0 - p;   // what a lane that leaves is spared: not what moves up or is copied
    for (size_t j = p; j < t0; j += w[j] >> 16) if ((w[j] >> 16) >= 3 && !no_result(w[j] & 0xffff) && (s->cl[w[j + 2]] || s->mv[w[j + 2]])) left -= w[j] >> 16;
    if (left < ES_MIN_WORDS) goto out;
    // The module again: the copies' decorations, the constants, and at P what moves, the question and the copy
    int vote = 0; for (size_t i = 5; i < s->m.first_fn; i += w[i] >> 16) vote |= (w[i] & 0xffff) == 17 && w[i + 1] == 62;
    vec_t t = {0}; size_t from = s->x0 < t0 ? s->x0 : t0; if (from < p) from = t0;
    int good = put_n(&t, (uint32_t[]){RLI(2, OpLabel), lstop}, 2);
    for (size_t j = from; j < hm; j += w[j] >> 16) {
        uint32_t op = w[j] & 0xffff, l = w[j] >> 16; int none = no_result(op) || op == 5295, end = op >= 246 && op <= 251;
        if (op == 246 || op == 247) {   // a construct that does nothing here: past it
            int c = 0; while (c < s->ncon && s->con[c].j != j) c++;
            if (c < s->ncon && !s->con[c].live) {
                good &= put_n(&t, (uint32_t[]){RLI(2, 249), s->cl[w[j + 1]]}, 2);
                j = s->con[c].end; op = OpLabel; l = 2; end = 0;
            }
        }
        if (j < t0 ? none || !s->cl[w[j + 2]] : op == OpLabel || end ? 0 : none ? s->lv[j] != 2 : !s->cl[w[j + 2]]) continue;
        none |= op == OpLabel; good &= put(&t, w[j]);
        for (uint32_t k = 1; k < l; k++) good &= put(&t, op == OpLabel ? s->cl[w[j + 1]] : es_lit(op, k) || (!none && k == 1) ? w[j + k] : !none && k == 2 ? s->cl[w[j + 2]] : es_map(s, w[j + k]));
    }
    good &= put(&t, RLI(1, OpReturn)) && put_n(o, w, 5);
    for (size_t i = 5; i < s->m.nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, l = w[i] >> 16;
        if (i == s->m.first_fn) good &= put_n(o, s->c.w, s->c.n);
        if (i == p) {
            for (size_t j = p; j < hm; j += w[j] >> 16) if ((w[j] >> 16) >= 3 && !no_result(w[j] & 0xffff) && s->mv[w[j + 2]]) good &= put_n(o, w + j, w[j] >> 16);
            good &= put_n(o, s->e.w, s->e.n) && put_n(o, (uint32_t[]){RLI(5, 335), s->tb, any, scope, may, RLI(3, 247), lgo, 0, RLI(4, 250), any, lgo, lstop}, 12) && put_n(o, t.w, t.n) && put_n(o, (uint32_t[]){RLI(2, OpLabel), lgo}, 2);
        }
        if (i >= p && i < hm && l >= 3 && !no_result(op) && s->mv[w[i + 2]]) continue;
        good &= put_n(o, w + i, l);
        if (op == OpPhi && i > p && i < fe) for (uint32_t k = 4; k < l; k += 2) if (w[i + k] == plab) o->w[o->n - l + k] = lgo;
        if (op == OpDecorate && w[i + 1] < s->m.bound && s->cl[w[i + 1]] && good && (good &= put_n(o, w + i, l))) o->w[o->n - l + 1] = s->cl[w[i + 1]];
        if (op == 17 && !vote) { vote = 1; good &= put_n(o, (uint32_t[]){RLI(2, 17), 62}, 2); }
    }
    free(t.w); ok = good; if (ok) o->w[3] = s->nb;
out:
    free(ch); return ok;
}
uint32_t *vka_spv_early(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > (1u << 22)) return NULL;
    es_t s = {.w = w, .m = {w, nw, 0, w[3], NULL}, .nb = w[3]}; uint32_t bd = w[3]; int kind = 0, groups = 0; uint32_t entry = 0; vec_t o = {0}; size_t done = 0;
    for (size_t i = 5; i < nw && !kind; i += w[i] >> 16) {   // (most modules are neither: they leave here)
        if (!(w[i] >> 16) || i + (w[i] >> 16) > nw) return NULL;
        if ((w[i] & 0xffff) == 15) { if ((w[i] >> 16) < 3 || (w[i + 1] != 5364 && w[i + 1] != 5365)) return NULL; kind = 1; entry = w[i + 2]; }
    }
    if (!kind || entry >= bd) return NULL;
    uint32_t *at = s.m.at = calloc(bd, 4); s.cl = calloc(bd, 4); s.fv = calloc(bd, 4); s.em = calloc(bd, 4);
    s.fk = calloc(bd, 1); s.mv = calloc(bd, 1); s.flat = calloc(bd, 1); s.fc = calloc(bd, 1); s.tch = calloc(bd, 1); s.st = calloc(bd, 1); s.lr = calloc(bd, 1); s.wr = calloc(bd, 1); s.rd = calloc(bd, 1); s.lv = calloc(nw, 1);
    if (!at || !s.cl || !s.fv || !s.em || !s.lr || !s.wr || !s.rd || !s.fk || !s.mv || !s.flat || !s.fc || !s.tch || !s.st || !s.lv) goto out;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, id = 0;
        if (!len || i + len > nw) goto out;
        if (op == OpFunction && !s.m.first_fn) s.m.first_fn = i;
        if (op == 17) groups |= x[1] >= 61 && x[1] <= 68;
        else if (op == 11 && len == 6 && !memcmp(x + 2, "GLSL.std.450", 13)) s.glsl = x[1];
        if (op == 11 || op == OpLabel || (op >= 19 && op <= 39 && op != 39)) id = len > 1 ? x[1] : 0;
        else if ((op >= 41 && op <= 52) || op == 1 || op == 59 || op == OpFunction || (s.m.first_fn && len >= 3 && !no_result(op) && op != 5295)) id = len > 2 ? x[2] : 0;
        if (id >= bd) goto out;
        if (id) at[id] = (uint32_t)i;
        if (op == 20) s.tb = x[1];
        if (op == OpTypeInt && len == 4 && x[2] == 32 && !x[3]) s.u32 = x[1];
    }
    if (!s.m.first_fn || !at[entry] || !groups || !s.tb || !s.u32) goto out;
    for (size_t i = s.m.first_fn; i < nw && !done; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != OpFunction) continue;
        es_last(&s, w[i + 2], entry);
        size_t under = ~(size_t)0;
        while (!done && under >= ES_MIN_WORDS) {   // each stretch, the longest first ...
            size_t len = 0;
            for (int k = 0; k < ES_LATER; k++) {   // ... and then its rest, from where it has what the copy lacked
                size_t most = under; done = es_function(&s, i, &most, &o);
                if (!k) len = most;
                if (done) break;   // (else the next one starts clean; fc stays true)
                memset(s.cl, 0, bd * 4); memset(s.fv, 0, bd * 4); memset(s.em, 0, bd * 4); memset(s.fk, 0, bd); memset(s.mv, 0, bd); memset(s.flat, 0, bd); memset(s.tch, 0, bd); memset(s.st, 0, bd); memset(s.rd, 0, bd); memset(s.lv, 0, nw);
                free(s.con); s.con = NULL; s.ncon = s.bad = 0;
                s.nb = bd; s.nmv = s.nunk = s.nnc = 0; s.c.n = s.e.n = 0; o.n = 0;
                if (s.late <= s.from) break;
                s.from = s.late; s.to = s.t0;
            }
            s.from = 0; under = len;
        }
    }
out:
    if (!done) { free(o.w); o.w = NULL; } else *out_nw = o.n;
    free(at); free(s.cl); free(s.fv); free(s.em); free(s.lr); free(s.wr); free(s.rd); free(s.fk); free(s.mv); free(s.flat); free(s.fc); free(s.tch); free(s.st); free(s.lv); free(s.con); free(s.c.w); free(s.e.w); return o.w;
}
