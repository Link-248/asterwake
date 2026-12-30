// vka_spv_flat: a workgroup's lanes brought together at every subgroup operation, for vka_spv_lanes32 (vka_memu_lanes.c), which passes those
// operations through workgroup memory and barriers. A warp counts only the lanes that are there: ones that returned, or took another branch, are not in the ballot. A barrier
// needs all of them. So here every lane walks past every operation, with a mask that says whether it takes part:
//
//     if (gone) return;  A;  if (c) { B; n = ballot(p); D; }  E
// ->  { if (gone) on = false; else A, cv = c }   m = on && cv;   { if (m) B }   n = ballot(p && m);   { if (m) D }   { if (on) E }
//
// Code without an operation stays as it is, in a segment run under the mask. Only selections and loops that hold an operation are taken apart; such a loop goes on while any lane
// is in it. Values that cross from one segment to another go through variables; pointers and images are made again where they are used. Functions of one block with an operation
// are put in their callers first. Refused: phis, a switch around an operation, a jump out of a loop that stays whole
#include "vka_spvpatch_parts.h"
enum { FL_DEPTH = 64, FL_RETURN = 0 };
typedef struct { size_t at, merge, term; uint32_t label; int x; } fl_blk;   // words: the label, the merge instruction (0: none), the terminator; x: it has an operation
typedef struct {
    const uint32_t *w; rl_mod m; vec_t o, t, v, d; uint32_t nb, tb, u32, v4, pfb, cT, cF, c0, scope;   // v: the function's variables, d: decorations
    fl_blk *b; int nblk; uint32_t *bi, *seg, *def, *var; uint8_t *rem, *jmp;   // by id: a label's block + 1, the segment that defines it, its variable, made again; by segment: jumps out of it
    uint32_t nseg, cur, segm, segc, segh; int dry, open, term, bad, vloop; const char *why;
    struct { uint32_t mask, brk, cont, head; } lv[FL_DEPTH]; int nlv;   // the masks around this place; brk etc.: labels of the loop whose lanes (brk) or whose turn (cont, head) the mask is
    uint32_t *merges; int nmerges, maxm; vka_flat_cs *cs; uint32_t result;
} fl_t;
static int fl_x(uint32_t op) { return (op >= 333 && op <= 366) || (op >= 4421 && op <= 4432); }
static int fl_sync(const fl_t *f, size_t j) {   // checked for uniform reachability before flattening
    uint32_t op = f->w[j] & 0xffff;
    return f->cs && (op == 224 || (op == OpFunctionCall && f->cs->sync[f->w[j + 3]]));
}
static int fl_none(uint32_t op) { return no_result(op) || op == 5294 || op == 5295; }   // (OpEmitMeshTasksEXT, OpSetMeshOutputsEXT)
static int fl_lit(const fl_t *f, uint32_t op, uint32_t k) {
    if (f->cs && ((op == 8 && k >= 2) || (op == 342 && k == 4))) return 1;   // OpLine's line and column, BallotBitCount's group operation
    return pf_lit(op, k) || (k == 4 && op >= 349 && op <= 364);
}
static void fl_no(fl_t *f, const char *why) { if (!f->bad) f->why = why; f->bad = 1; }
static void fl_put(fl_t *f, const uint32_t *x, size_t n) { if (!f->dry && !put_n(&f->o, x, n)) fl_no(f, "out of memory"); }
#define FI(op, ...) do { uint32_t x_[] = {0, __VA_ARGS__}; x_[0] = RLI(sizeof x_ / 4, op); fl_put(f, x_, sizeof x_ / 4); } while (0)
static uint32_t fl_new(fl_t *f) { return f->nb++; }
static uint32_t fl_op1(fl_t *f, uint32_t op, uint32_t t, uint32_t a) { uint32_t r = fl_new(f); FI(op, t, r, a); return r; }
static uint32_t fl_op2(fl_t *f, uint32_t op, uint32_t t, uint32_t a, uint32_t b) { uint32_t r = fl_new(f); FI(op, t, r, a, b); return r; }
static uint32_t fl_var(fl_t *f, uint32_t t) {   // a variable of the function
    uint32_t p = 0; const uint32_t *w = f->w;
    for (size_t i = 5; i < f->m.first_fn && !p; i += w[i] >> 16) if (w[i] == RLI(4, OpTypePointer) && w[i + 2] == 7 && w[i + 3] == t) p = w[i + 1];
    for (size_t i = 0; i < f->t.n && !p; i += f->t.w[i] >> 16) if (f->t.w[i] == RLI(4, OpTypePointer) && f->t.w[i + 2] == 7 && f->t.w[i + 3] == t) p = f->t.w[i + 1];
    uint32_t r;
    if (!p) { p = fl_new(f); uint32_t x[] = {RLI(4, OpTypePointer), p, 7, t}; if (!f->dry && !put_n(&f->t, x, 4)) fl_no(f, "out of memory"); }
    r = fl_new(f); uint32_t x[] = {RLI(4, OpVariable), p, r, 7}; if (!f->dry && !put_n(&f->v, x, 4)) fl_no(f, "out of memory");
    return r;
}
static void fl_open(fl_t *f, uint32_t mask) {
    f->cur = ++f->nseg; f->segm = fl_new(f); f->segc = fl_new(f); f->segh = fl_new(f); uint32_t body = fl_new(f);
    FI(249, f->segh); FI(OpLabel, f->segh); uint32_t c = fl_op1(f, OpLoad, f->tb, mask);
    if (!f->dry && f->jmp[f->cur]) FI(246, f->segm, f->segc, 0); else FI(247, f->segm, 0);
    FI(250, c, body, f->segm); FI(OpLabel, body); f->open = 1; f->term = 0;
}
static void fl_close(fl_t *f) {
    if (!f->open) return;
    if (!f->term) FI(249, f->segm);
    if (!f->dry && f->jmp[f->cur]) { FI(OpLabel, f->segc); FI(249, f->segh); }
    FI(OpLabel, f->segm); f->open = f->term = 0; f->cur = ++f->nseg;
}
static uint32_t fl_type(const fl_t *f, uint32_t id) { return rl_w(&f->m, id, 1); }
static int fl_again(const fl_t *f, uint32_t id) { uint32_t t = rl_op(&f->m, fl_type(f, id)); return t == OpTypePointer || (t >= 25 && t <= 27); }   // no variable can hold it
static uint32_t fl_same(fl_t *f, uint32_t u, uint32_t r) {   // r is u again: NonUniform with it, or a driver takes an index that differs by lane for one that does not
    for (size_t i = 5; i < f->m.first_fn; i += f->w[i] >> 16) if (f->w[i] == RLI(3, 71) && f->w[i + 1] == u && f->w[i + 2] == 5300) { uint32_t x[] = {RLI(3, 71), r, 5300}; if (!put_n(&f->d, x, 3)) fl_no(f, "out of memory"); break; }
    return r;
}
static uint32_t fl_use(fl_t *f, uint32_t u) {   // u as this segment sees it
    if (u >= f->m.bound || !f->def[u] || f->def[u] == f->cur || f->dry) return u;
    if (!f->rem[u]) { if (!f->var[u]) { fl_no(f, "a value without a variable"); return u; } return fl_same(f, u, fl_op1(f, OpLoad, fl_type(f, u), f->var[u])); }
    const uint32_t *x = f->w + f->m.at[u]; uint32_t len = x[0] >> 16, y[64]; if (len > 64) { fl_no(f, "a pointer too deep"); return u; }
    memcpy(y, x, len * 4); for (uint32_t k = 3; k < len; k++) if (!fl_lit(f, x[0] & 0xffff, k)) y[k] = fl_use(f, x[k]);
    y[2] = fl_new(f); fl_put(f, y, len); return fl_same(f, u, y[2]);
}
static void fl_ins(fl_t *f, size_t j) {
    const uint32_t *x = f->w + j; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, r = fl_none(op) || len < 3 ? 0 : x[2]; f->seg[j] = f->cur;
    if (op == OpPhi) { fl_no(f, "a phi"); return; }
    if (op == 224 && !f->cs) { fl_no(f, "a barrier beside it"); return; }
    if (r) f->def[r] = f->cur;
    if (f->dry) return;
    uint32_t *y = malloc(len * 4); if (!y) { fl_no(f, "out of memory"); return; }
    memcpy(y, x, len * 4); for (uint32_t k = r ? 3 : 1; k < len; k++) if (!fl_lit(f, op, k)) y[k] = fl_use(f, x[k]);
    fl_put(f, y, len); free(y);
    if (r && f->var[r]) FI(OpStore, f->var[r], r);
}
static int fl_jump(const fl_t *f, uint32_t t, int *clear) {   // t leaves the loop or its turn: the masks from *clear up go out
    for (int i = f->nlv; i-- > 0;) if ((f->lv[i].brk && t == f->lv[i].brk) || (f->lv[i].cont && t == f->lv[i].cont)) { *clear = i; return 1; }
        else if (f->lv[i].head && t == f->lv[i].head) { *clear = f->nlv; return 1; }   // (the loop's end: its next turn asks each lane)
    return 0;
}
static void fl_leave(fl_t *f, int clear, int inside) {   // inside: not at the segment's own level
    for (int i = clear; i < f->nlv; i++) FI(OpStore, f->lv[i].mask, f->cF);
    if (inside) { if (f->vloop) { fl_no(f, "a jump out of a loop that stays whole"); return; } f->jmp[f->cur] = 1; }
    FI(249, f->segm);
}
// The terminator of block i with the jumps in it taken through blocks of their own. level: it stands at the segment's own level
static void fl_term(fl_t *f, int i, int level) {
    const uint32_t *x = f->w + f->b[i].term, *mg = f->b[i].merge ? f->w + f->b[i].merge : NULL; uint32_t op = x[0] & 0xffff, len = x[0] >> 16; int c; if (mg && (mg[0] & 0xffff) == 246) mg = NULL;   // (the head of a loop taken apart)
    f->seg[f->b[i].term] = f->cur;
    if (op == OpReturn || op == OpReturnValue) {
        if (op == OpReturnValue) FI(OpStore, f->result, fl_use(f, x[1]));
        fl_leave(f, 0, !level); f->term = level; return;
    }
    if (op == 249) { if (fl_jump(f, x[1], &c)) { fl_leave(f, c, !level); f->term = level; } else fl_put(f, x, len); return; }
    if (op == 255) { FI(255); f->term = level; return; }
    if (op == OpSwitch) { for (uint32_t k = 2; k < len; k += 2) if (fl_jump(f, x[k], &c)) fl_no(f, "a switch that leaves the loop"); uint32_t s = fl_use(f, x[1]); if (mg) fl_put(f, mg, mg[0] >> 16); uint32_t h[] = {x[0], s}; fl_put(f, h, 2); fl_put(f, x + 2, len - 2); return; }
    if (op != 250) { fl_no(f, "a terminator not read here"); return; }
    int ca = 0, cb = 0, a = fl_jump(f, x[2], &ca), b = fl_jump(f, x[3], &cb); uint32_t cond = fl_use(f, x[1]);
    if (!a && !b) { if (!mg) { fl_no(f, "a branch without its merge"); return; } fl_put(f, mg, mg[0] >> 16); FI(250, cond, x[2], x[3]); return; }
    uint32_t ja = a ? fl_new(f) : x[2], jb = b ? fl_new(f) : x[3], n = 0;
    if (mg) fl_put(f, mg, mg[0] >> 16); else { n = fl_new(f); FI(247, n, 0); if (!a) ja = n; if (!b) jb = n; }
    FI(250, cond, ja, jb);
    if (a) { FI(OpLabel, ja); fl_leave(f, ca, 1); }
    if (b) { FI(OpLabel, jb); fl_leave(f, cb, 1); }
    if (n) { FI(OpLabel, n); if (a && b) { FI(255); f->term = level; } else FI(249, a ? x[3] : x[2]); }
}
static void fl_whole(fl_t *f, int from, int to) {   // blocks without an operation, as they are; from's label is out already
    int until = 0;
    for (int i = from; i < to && !f->bad; i++) {
        if (i >= until) f->vloop = 0;
        const uint32_t *mg = f->b[i].merge ? f->w + f->b[i].merge : NULL; int e = mg ? (int)f->bi[mg[1]] - 1 : 0;
        if (mg && (mg[0] & 0xffff) == 246 && e > until) { until = e; f->vloop = 1; }
        if (i != from) FI(OpLabel, f->b[i].label);
        for (size_t j = f->b[i].at + 2; j < f->b[i].term; j += f->w[j] >> 16) if (j != f->b[i].merge && (f->w[j] & 0xffff) != OpVariable) fl_ins(f, j);
        if (mg && (mg[0] & 0xffff) == 246 && (f->w[f->b[i].term] & 0xffff) == 249) { f->seg[f->b[i].term] = f->cur; fl_put(f, mg, mg[0] >> 16); fl_put(f, f->w + f->b[i].term, 2); }
        else if (mg && (mg[0] & 0xffff) == 246) { const uint32_t *x = f->w + f->b[i].term; int c; f->seg[f->b[i].term] = f->cur;
            if ((x[0] & 0xffff) != 250 || fl_jump(f, x[2], &c) || fl_jump(f, x[3], &c)) { fl_no(f, "a loop's head of another form"); return; }
            uint32_t cond = fl_use(f, x[1]); fl_put(f, mg, mg[0] >> 16); FI(250, cond, x[2], x[3]); }
        else if (!mg && (f->w[f->b[i].term] & 0xffff) == 250) { const uint32_t *x = f->w + f->b[i].term; int c;   // (a loop's own exit)
            if (f->vloop && !fl_jump(f, x[2], &c) && !fl_jump(f, x[3], &c)) { f->seg[f->b[i].term] = f->cur; uint32_t cond = fl_use(f, x[1]); FI(250, cond, x[2], x[3]); } else fl_term(f, i, 0); }
        else fl_term(f, i, 0);
    }
    f->vloop = 0;
}
static int fl_has(const fl_t *f, int from, int to) { for (int i = from; i < to; i++) if (f->b[i].x) return 1; return 0; }
static void fl_exchange(fl_t *f, size_t j, uint32_t mask) {
    const uint32_t *x = f->w + j; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, y[8]; if (len > 8) { fl_no(f, "a subgroup operation of another form"); return; }
    fl_close(f); f->seg[j] = f->cur; f->def[x[2]] = f->cur;
    memcpy(y, x, len * 4); for (uint32_t k = 4; k < len; k++) if (!fl_lit(f, op, k)) y[k] = fl_use(f, x[k]);
    uint32_t on = fl_op1(f, OpLoad, f->tb, mask), t = x[1];
    if (f->cs) f->cs->active[x[2]] = on;   // the compute pass supplies neutral values as it lowers the operations
    else if (op == 339) y[4] = fl_op2(f, 167, f->tb, y[4], on);   // OpLogicalAnd
    else if (op >= 349 && op <= 361 && len == 6) {
        uint32_t none = op == 353 ? 0x7fffffff : op == 354 || op == 359 ? ~0u : op == 356 ? 0x80000000 : 0, c = fl_new(f), r = fl_new(f);
        if (!rl_i32(&f->m, t) || (op >= 350 && op <= 352) || op == 355 || op == 358) { fl_no(f, "a reduction of another type"); return; }
        if (!f->dry) { uint32_t q[] = {RLI(4, 43), t, c, none}; if (!put_n(&f->t, q, 4)) fl_no(f, "out of memory"); }
        FI(OpSelect, t, r, on, y[5], c); y[5] = r;
    } else if (op != 345) { fl_no(f, "a subgroup operation not known here"); return; }
    fl_put(f, y, len);
    if (f->var[x[2]]) { uint32_t was = fl_op1(f, OpLoad, t, f->var[x[2]]), r = fl_new(f);   // a lane that is not here keeps what it had
        if (rl_op(&f->m, t) == OpTypeVector) { uint32_t bv = fl_new(f), q[] = {RLI(4, OpTypeVector), bv, f->tb, rl_w(&f->m, t, 3)}; uint32_t have = 0;
            for (size_t i = 5; i < f->m.first_fn; i += f->w[i] >> 16) if (f->w[i] == q[0] && f->w[i + 2] == q[2] && f->w[i + 3] == q[3]) have = f->w[i + 1];
            for (size_t i = 0; i < f->t.n; i += f->t.w[i] >> 16) if (f->t.w[i] == q[0] && f->t.w[i + 2] == q[2] && f->t.w[i + 3] == q[3]) have = f->t.w[i + 1];
            if (have) bv = have; else if (!f->dry && !put_n(&f->t, q, 4)) fl_no(f, "out of memory");
            uint32_t s = fl_new(f); if (q[3] == 4) FI(80, bv, s, on, on, on, on); else fl_no(f, "a ballot of another form"); on = s; }
        FI(OpSelect, t, r, on, x[2], was); FI(OpStore, f->var[x[2]], r); }
}
static void fl_push(fl_t *f, uint32_t mask, uint32_t brk, uint32_t cont, uint32_t head) {
    if (f->nlv == FL_DEPTH) { fl_no(f, "constructs too deep"); return; }
    f->lv[f->nlv].mask = mask; f->lv[f->nlv].brk = brk; f->lv[f->nlv].cont = cont; f->lv[f->nlv++].head = head;
}
// Blocks from..to-1 under mask, between segments. head: the loop header among them whose loop is being taken apart (-1: none); end: the label after them, where their last branch goes
static void fl_range(fl_t *f, int from, int to, uint32_t mask, int head, uint32_t end) {
    const uint32_t *w = f->w; int fresh = 1;   // fresh: nothing branched to this block's label yet
    for (int i = from; i < to && !f->bad;) {
        const fl_blk *b = &f->b[i]; const uint32_t *mg = b->merge ? w + b->merge : NULL; int e = mg ? (int)f->bi[mg[1]] - 1 : 0, loop = mg && (mg[0] & 0xffff) == 246;
        if (f->open && f->term) { fl_no(f, "blocks after a jump"); return; }
        if (mg && i != head && (e <= i || e >= to)) { fl_no(f, "blocks out of order"); return; }
        if (loop && i != head && fl_has(f, i, e)) {
            int ct = (int)f->bi[mg[2]] - 1; if (ct <= i || ct >= e) { fl_no(f, "a loop of another form"); return; }
            if (!fresh) { FI(OpLabel, b->label); FI(249, f->segm); f->term = 1; }   // (the branch to it ends here; its head gets a new label)
            fl_close(f);
            uint32_t live = fl_var(f, f->tb), turn = fl_var(f, f->tb), h = fl_new(f), body = fl_new(f), c = fl_new(f), m = fl_new(f);
            FI(OpStore, live, fl_op1(f, OpLoad, f->tb, mask)); FI(249, h); FI(OpLabel, h); FI(246, m, c, 0); FI(249, body); FI(OpLabel, body);
            int loop_index = f->nmerges;
            if (!f->dry) { if (f->nmerges == f->maxm) { fl_no(f, "too many loops"); return; } f->merges[f->nmerges++] = m; }
            fl_push(f, live, mg[1], 0, 0); fl_push(f, turn, 0, mg[2], b->label); if (f->bad) return;
            FI(OpStore, turn, fl_op1(f, OpLoad, f->tb, live)); fl_range(f, i, ct, turn, i, mg[2]); fl_close(f);
            FI(OpStore, turn, fl_op1(f, OpLoad, f->tb, live)); fl_range(f, ct, e, turn, -1, b->label); fl_close(f); f->nlv -= 2;
            if (f->cs) {   // one warp can finish before another. Every invocation must still reach the next turn's barriers.
                uint32_t any = fl_op2(f, 335, f->tb, f->scope, fl_op1(f, OpLoad, f->tb, live));
                if (!f->dry) f->cs->votes[loop_index] = any;
                FI(250, any, c, m);
            } else {
                uint32_t all = fl_op2(f, 339, f->v4, f->scope, fl_op1(f, OpLoad, f->tb, live)), lo = fl_new(f), hi = fl_new(f); FI(81, f->u32, lo, all, 0); FI(81, f->u32, hi, all, 1);
                FI(250, fl_op2(f, 171, f->tb, fl_op2(f, 197, f->u32, lo, hi), f->c0), c, m);
            }
            FI(OpLabel, c); FI(249, h); FI(OpLabel, m);
            i = e; fresh = 1; continue;
        }
        if (!f->open) { fl_open(f, mask); fresh = 1; }
        uint32_t lab = i == head ? fl_new(f) : b->label; if (fresh) FI(249, lab);
        FI(OpLabel, lab);
        if (!b->x && mg && i != head && !fl_has(f, i, e)) {
            fl_whole(f, i, e); i = e; fresh = 0;
            if (i == to) { fl_no(f, "blocks out of order"); return; }
            continue;
        }
        for (size_t j = b->at + 2; j < b->term && !f->bad; j += w[j] >> 16) {
            uint32_t op = w[j] & 0xffff; if (j == b->merge || op == OpVariable) continue;
            if (fl_x(op)) { fl_exchange(f, j, mask); fl_open(f, mask); }
            else if (fl_sync(f, j)) { fl_close(f); fl_ins(f, j); fl_open(f, mask); }
            else fl_ins(f, j);
        }
        const uint32_t *x = w + b->term; uint32_t op = x[0] & 0xffff;
        if (mg && !loop && fl_has(f, i + 1, e)) {   // a selection taken apart
            if (op != 250) { fl_no(f, "a switch around it"); return; }
            f->seg[b->term] = f->cur; uint32_t cv = fl_var(f, f->tb), mk[2]; FI(OpStore, cv, fl_use(f, x[1])); fl_close(f);
            uint32_t on = fl_op1(f, OpLoad, f->tb, mask), c = fl_op1(f, OpLoad, f->tb, cv); mk[0] = fl_var(f, f->tb); mk[1] = fl_var(f, f->tb);
            FI(OpStore, mk[0], fl_op2(f, 167, f->tb, on, c)); FI(OpStore, mk[1], fl_op2(f, 167, f->tb, on, fl_op1(f, 168, f->tb, c)));
            int at[2] = {(int)f->bi[x[2]] - 1, (int)f->bi[x[3]] - 1}, k0 = at[1] < at[0], next = i + 1;
            for (int q = 0; q < 2 && !f->bad; q++) {
                int k = q ^ k0, cl; uint32_t tg = x[2 + k]; fl_push(f, mk[k], 0, 0, 0); if (f->bad) return;
                if (tg == mg[1]) { f->nlv--; continue; }
                if (fl_jump(f, tg, &cl)) { fl_open(f, mk[k]); fl_leave(f, cl, 0); f->term = 1; fl_close(f); f->nlv--; continue; }
                int stop = q ? e : at[k0 ^ 1]; if (stop > e || stop <= at[k]) stop = e;
                if (at[k] != next) { fl_no(f, "blocks out of order"); return; }
                fl_range(f, at[k], stop, mk[k], -1, mg[1]); fl_close(f); f->nlv--; next = stop;
            }
            if (!f->bad && next != e) { fl_no(f, "blocks out of order"); return; }
            i = e; fresh = 1; continue;
        }
        if (op == 249 && x[1] == end && i == to - 1) { f->seg[b->term] = f->cur; int cl; if (fl_jump(f, end, &cl)) fl_leave(f, f->nlv, 0); else FI(249, f->segm); f->term = 1; i++; continue; }
        if (mg && !loop) {
            fl_term(f, i, 1); if (f->bad) return;
            int s = i + 1; if (s < e) { FI(OpLabel, f->b[s].label); fl_whole(f, s, e); }
            i = e; fresh = 0; continue;
        }
        if (op == 249 && !fl_jump(f, x[1], &(int){0}) && (i + 1 >= to || x[1] != f->b[i + 1].label)) { fl_no(f, "a branch to another place"); return; }
        if (op == 250) for (int k = 2; k < 4; k++) if (!fl_jump(f, x[k], &(int){0}) && (i + 1 >= to || x[k] != f->b[i + 1].label)) { fl_no(f, "a branch to another place"); return; }
        fl_term(f, i, 1); i++; fresh = 0;
    }
}
// Functions of one block with an operation, put in their callers; NULL with *on 0: none, or not possible
static uint32_t *fl_inline(const fl_t *f, const uint32_t *w, size_t nw, uint32_t entry, size_t *on) {
    size_t fs = 0, fa = 0, fe = 0; int x = 0, lab = 0, calls = 0; uint32_t g = 0, nb = w[3]; *on = 0;
    for (int pass = 0; pass < 2 && !g; pass++) for (size_t i = 5; i < nw && !g; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == OpFunction) { fs = i; x = lab = calls = 0; }
        else if (op == OpLabel) lab++; else if (fl_x(op)) x = 1; else if (op == OpFunctionCall) calls = 1;
        else if (op == OpFunctionEnd && x && lab == 1 && (!calls || pass) && w[fs + 2] != entry) { g = w[fs + 2]; fa = fs; fe = i; }
    }
    if (!g) return NULL;
    uint32_t *map = calloc(nb, 4), pn = 0, bound = nb, par[32]; vec_t o = {0}, body = {0}; int ok = map != NULL; size_t first = 0;
    for (size_t i = fa; i < fe && ok; i += w[i] >> 16) if ((w[i] & 0xffff) == OpFunctionParameter) { if (pn == 32) ok = 0; else par[pn++] = w[i + 2]; }
    uint8_t *gone = calloc(nb, 1); ok = ok && gone && put_n(&o, w, 5); if (gone) gone[g] = 1;
    for (size_t i = fa; i < fe && ok; i += w[i] >> 16) { uint32_t q = w[i] & 0xffff; if (q == OpLabel) gone[w[i + 1]] = 1; else if (!fl_none(q) && (w[i] >> 16) >= 3) gone[w[i + 2]] = 1; }
    for (size_t i = 5; i < nw && ok; i += w[i] >> 16) {   // each caller: its variables grow at its first block's start, so a function is copied in two parts
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == fa) { i = fe; continue; }
        if ((op == OpName || op == OpDecorate) && gone[w[i + 1]]) continue;
        if (op == OpFunctionCall && w[i + 3] == g) {
            if (len != 4 + pn || !first) { ok = 0; break; }
            memset(map, 0, nb * 4); for (uint32_t k = 0; k < pn; k++) map[par[k]] = w[i + 4 + k];
            uint32_t rv = 0; body.n = 0;
            for (size_t j = fa; j < fe && ok; j += w[j] >> 16) {
                uint32_t q = w[j] & 0xffff, l = w[j] >> 16;
                if (q == OpFunction || q == OpFunctionParameter || q == OpLabel || q == OpReturn) continue;
                if (q == OpReturnValue) { rv = map[w[j + 1]] ? map[w[j + 1]] : w[j + 1]; continue; }
                if (q == OpVariable && l > 4) { ok = 0; break; }
                uint32_t *y = malloc(l * 4); if (!y) { ok = 0; break; }
                memcpy(y, w + j, l * 4); int r = !fl_none(q) && l >= 3;
                for (uint32_t k = r ? 3 : 1; k < l; k++) if (!fl_lit(f, q, k) && w[j + k] < nb && map[w[j + k]] && !(q == OpVariable)) y[k] = map[w[j + k]];
                if (r) y[2] = map[w[j + 2]] = bound++;
                if (q == OpVariable) { size_t n0 = o.n; ok = put_n(&o, y, l); if (ok) { memmove(o.w + first + l, o.w + first, (n0 - first) * 4); memcpy(o.w + first, y, l * 4); } }
                else ok = put_n(&o, y, l);
                if (r) for (size_t d = 5; d < fa && ok && (w[d] & 0xffff) != OpFunction; d += w[d] >> 16) if ((w[d] & 0xffff) == OpDecorate && w[d + 1] == w[j + 2]) { size_t n0 = body.n; ok = put_n(&body, w + d, w[d] >> 16); if (ok) body.w[n0 + 1] = y[2]; }
                free(y);
            }
            if (ok && rv) ok = put_n(&o, (uint32_t[]){RLI(4, 83), w[i + 1], w[i + 2], rv}, 4);
            if (ok && body.n) {   // the copies' decorations, behind the others
                size_t d = 5, last = 0; while (d < o.n && (o.w[d] & 0xffff) != OpFunction) { if ((o.w[d] & 0xffff) == OpDecorate) last = d + (o.w[d] >> 16); d += o.w[d] >> 16; }
                size_t n0 = o.n; ok = last && put_n(&o, body.w, body.n); if (ok) { memmove(o.w + last + body.n, o.w + last, (n0 - last) * 4); memcpy(o.w + last, body.w, body.n * 4); first += body.n; }
            }
            continue;
        }
        if (!put_n(&o, w + i, len)) ok = 0;
        if (op == OpFunction) first = 0; else if (op == OpLabel && !first) first = o.n;
    }
    free(map); free(gone); free(body.w);
    if (!ok) { free(o.w); return NULL; }
    o.w[3] = bound; *on = o.n; return o.w;
}
uint32_t *vka_spv_flat_cs(const uint32_t *w0, size_t nw, uint32_t *merges, int *nmerges, size_t *out_nw, char *err, size_t errn, vka_flat_cs *cs) {
    int maxm = *nmerges; *nmerges = 0; *out_nw = 0; uint32_t entry = 0, *own = NULL, *ret = NULL; const uint32_t *w = w0; fl_t *f = calloc(1, sizeof *f);
    if (!f || nw < 5 || w[0] != 0x07230203) { free(f); snprintf(err, errn, "not SPIR-V"); return NULL; }
    for (size_t i = 5; i < nw; i += w[i] >> 16) { if (!(w[i] >> 16) || i + (w[i] >> 16) > nw) { free(f); snprintf(err, errn, "bad instruction"); return NULL; } if ((w[i] & 0xffff) == OpEntryPoint && !entry) entry = w[i + 2]; }
    f->cs = cs;
    if (!cs || !cs->fn) for (int k = 0; k < 64; k++) { size_t on; uint32_t *n = fl_inline(f, w, nw, entry, &on); if (!n) break; free(own); w = own = n; nw = on; }
    if (cs && !cs->fn) {
        if (!own) snprintf(err, errn, "a call with lane operations some invocations may miss");
        else *out_nw = nw;
        free(f); return own;
    }
    f->w = w; f->m = (rl_mod){w, nw, 0, w[3], NULL}; f->merges = merges; f->maxm = maxm; uint32_t bd = w[3]; size_t fa = 0, fe = 0; int homes = 0;
    f->m.at = calloc(bd, 4); f->bi = calloc(bd, 4); f->def = calloc(bd, 4); f->var = calloc(bd, 4); f->rem = calloc(bd, 1); f->seg = calloc(nw, 4); f->b = calloc(nw / 2 + 1, sizeof *f->b); f->jmp = calloc(nw + 64, 1);
    if (!f->m.at || !f->bi || !f->def || !f->var || !f->rem || !f->seg || !f->b || !f->jmp) { fl_no(f, "out of memory"); goto out; }
    { size_t a = 0; int x = 0;
      for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, id = 0;
        if (op == OpFunction) { if (!f->m.first_fn) f->m.first_fn = i; a = i; x = 0; }
        if (!f->m.first_fn) { if (op >= 19 && op <= 39) id = w[i + 1]; else if (len >= 3 && (op == 1 || op == OpExtInst || op == OpVariable || (op >= 41 && op <= 52))) id = w[i + 2]; }
        else if (op == OpLabel) id = w[i + 1]; else if (!fl_none(op) && len >= 3) id = w[i + 2];
        if (id && id < bd) f->m.at[id] = (uint32_t)i;
        if (fl_x(op)) x = 1;
        if (op == OpFunctionEnd && x && (!cs || w[a + 2] == cs->fn)) { homes++; fa = a; fe = i; }
        if (op == 20) f->tb = w[i + 1];
        if (op == OpTypeInt && len == 4 && w[i + 2] == 32 && !w[i + 3]) f->u32 = w[i + 1];
      } }
    if (homes != 1) { fl_no(f, "subgroup operations in more than one function"); goto out; }
    if (!f->tb || !f->u32) { fl_no(f, "no bool or uint"); goto out; }
    for (size_t i = 5; i < f->m.first_fn; i += w[i] >> 16) {
        if (w[i] == RLI(4, OpTypeVector) && w[i + 2] == f->u32 && w[i + 3] == 4) f->v4 = w[i + 1];
        if (w[i] == RLI(4, 43) && w[i + 1] == f->u32) { if (w[i + 3] == 3) f->scope = w[i + 2]; if (!w[i + 3]) f->c0 = w[i + 2]; }
        if ((w[i] & 0xffff) == 41) f->cT = w[i + 2];
        if ((w[i] & 0xffff) == 42) f->cF = w[i + 2];
    }
    f->nb = bd;
    #define NEED(id, ...) if (!id) { id = f->nb++; if (!put_n(&f->t, (uint32_t[]){__VA_ARGS__}, sizeof((uint32_t[]){__VA_ARGS__}) / 4)) fl_no(f, "out of memory"); }
    NEED(f->cT, RLI(3, 41), f->tb, f->cT) NEED(f->cF, RLI(3, 42), f->tb, f->cF) NEED(f->c0, RLI(4, 43), f->u32, f->c0, 0) NEED(f->scope, RLI(4, 43), f->u32, f->scope, 3) NEED(f->v4, RLI(4, OpTypeVector), f->v4, f->u32, 4)
    #undef NEED
    size_t body = 0;
    for (size_t i = fa; i < fe; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == OpLabel) { if (!body) body = i; f->b[f->nblk].at = i; f->b[f->nblk++].label = w[i + 1]; f->bi[w[i + 1]] = (uint32_t)f->nblk; }
        else if (f->nblk) { fl_blk *b = &f->b[f->nblk - 1];
            if (op == 246 || op == 247) b->merge = i; if (fl_x(op) || fl_sync(f, i)) b->x = 1;
            if ((op >= 249 && op <= 255) || op == OpTerminateInvocation) b->term = i;
            if ((op == OpReturnValue && (!cs || fl_again(f, w[i + 1]))) || op == OpKill) fl_no(f, "a function that returns a value"); }
    }
    uint32_t last = f->nblk ? w[f->b[f->nblk - 1].term] & 0xffff : 0;
    if (f->bad || (last != OpReturn && !(cs && last == OpReturnValue))) { fl_no(f, "a function that does not end with its return"); goto out; }
    for (int i = 0, until = 0; i < f->nblk; i++) {   // a return inside a loop counts as an operation: only a loop taken apart can be left that way
        const uint32_t *mg = f->b[i].merge ? w + f->b[i].merge : NULL; int e = mg && (mg[0] & 0xffff) == 246 ? (int)f->bi[mg[1]] - 1 : 0;
        if (e > until) until = e;
        if (i < until && (w[f->b[i].term] & 0xffff) == last) f->b[i].x = 1;
    }
    uint32_t base = f->nb; size_t types = f->t.n;
    for (int pass = 0; pass < 2 && !f->bad; pass++) {
        f->dry = !pass; f->nb = base; f->nseg = 0; f->open = f->term = f->nlv = 0; f->t.n = types; f->cur = ++f->nseg;
        if (pass) {   // which values cross
            { for (size_t j = body; j < fe; j += w[j] >> 16) {
                    uint32_t op = w[j] & 0xffff, len = w[j] >> 16, s = f->seg[j]; if (!s) continue;
                    uint32_t todo[256], n = 0; for (uint32_t k = fl_none(op) ? 1 : 3; k < len; k++) if (!fl_lit(f, op, k) && w[j + k] < bd && f->def[w[j + k]] && f->def[w[j + k]] != s ) { if (n < 256) todo[n++] = w[j + k]; else fl_no(f, "an instruction with too many operands"); }
                    while (n) { uint32_t u = todo[--n]; if (f->var[u]) continue;
                        if (!fl_again(f, u)) { f->var[u] = 1; continue; }
                        uint32_t q = rl_op(&f->m, u); if (!(q == OpAccessChain || q == OpInBoundsAccessChain || q == 67 || q == OpLoad || q == 83 || q == OpBitcast || q == 120 || q == 86 || q == 100) || (q == OpLoad && rl_op(&f->m, fl_type(f, u)) == OpTypePointer)) { fl_no(f, "a pointer made in another way"); break; }
                        f->rem[u] = 1; const uint32_t *y = w + f->m.at[u];
                        for (uint32_t k = 3; k < y[0] >> 16; k++) if (!fl_lit(f, q, k) && y[k] < bd && f->def[y[k]] && f->def[y[k]] != s ) { if (n < 256) todo[n++] = y[k]; else { fl_no(f, "a pointer too deep"); break; } } }
                } }
            for (uint32_t u = 1; u < bd && !f->bad; u++) if (f->var[u]) f->var[u] = fl_var(f, fl_type(f, u));
            memset(f->def, 0, bd * 4);
            for (size_t j = body; j < fe; j += w[j] >> 16) if (f->seg[j] && !fl_none(w[j] & 0xffff) && (w[j] >> 16) >= 3) f->def[w[j + 2]] = f->seg[j];
        }
        if (last == OpReturnValue) f->result = fl_var(f, w[fa + 1]);
        uint32_t on = fl_var(f, f->tb); FI(OpStore, on, f->cT); fl_push(f, on, 0, 0, 0); fl_range(f, 0, f->nblk, on, -1, 0); fl_close(f);
        if (last == OpReturnValue) FI(OpReturnValue, fl_op1(f, OpLoad, w[fa + 1], f->result)); else FI(OpReturn);
    }
    if (f->bad) goto out;
    { size_t deco = 5; for (size_t i = 5; i < f->m.first_fn; i += w[i] >> 16) if ((w[i] & 0xffff) == 71) deco = i + (w[i] >> 16);   // (f->d is empty without one)
      vec_t o = {0}; int ok = put_n(&o, w, deco) && put_n(&o, f->d.w, f->d.n) && put_n(&o, w + deco, f->m.first_fn - deco) && put_n(&o, f->t.w, f->t.n) && put_n(&o, w + f->m.first_fn, body - f->m.first_fn) && put_n(&o, (uint32_t[]){RLI(2, OpLabel), f->nb++}, 2);
      for (size_t j = body; j < fe && ok; j += w[j] >> 16) if ((w[j] & 0xffff) == OpVariable) ok = put_n(&o, w + j, w[j] >> 16);
      ok = ok && put_n(&o, f->v.w, f->v.n) && put_n(&o, f->o.w, f->o.n) && put_n(&o, w + fe, nw - fe);
      if (!ok) { free(o.w); fl_no(f, "out of memory"); goto out; }
      o.w[3] = f->nb; ret = o.w; *out_nw = o.n; *nmerges = f->nmerges; }
out:
    if (!ret) snprintf(err, errn, "%s", f->why ? f->why : "not possible");
    free(f->m.at); free(f->bi); free(f->def); free(f->var); free(f->rem); free(f->seg); free(f->b); free(f->jmp); free(f->o.w); free(f->t.w); free(f->v.w); free(f->d.w); free(f); free(own);
    return ret;
}
uint32_t *vka_spv_flat(const uint32_t *w, size_t nw, uint32_t *merges, int *nmerges, size_t *out_nw, char *err, size_t errn) {
    return vka_spv_flat_cs(w, nw, merges, nmerges, out_nw, err, errn, NULL);
}
#undef FI
