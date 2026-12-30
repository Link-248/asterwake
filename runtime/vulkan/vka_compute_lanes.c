// Compute workgroups of whole warps (vka_memu_lanes.c does this for task and mesh shaders). A 64-lane library also runs on 32: lane & 32 selects the low ballot word and lane & 96 adds
// zero to a shuffle index. Expose exactly those 32 lanes, in LocalInvocationIndex order, and keep their memory separate from the next warp's and the program's.
// Only on the path that would otherwise run each invocation as a subgroup of its own.
#include "vka_memu_spv_parts.h"

int vka_spv_exchanges(const uint32_t *w, size_t n) {
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (!(w[i] >> 16) || i + (w[i] >> 16) > n) return 0;
        if (op == 337 || op == 338 || (op >= 345 && op <= 366)) return 1;   // broadcast, shuffle, arithmetic or quad. KHR reads alone cannot be rewritten.
    }
    return 0;
}

enum { LC_LANES = 1, LC_BARRIER = 2, LC_LOOPS = 256, LC_ROWS = 8, LC_CONSTANTS = 32 };
enum { LC_LOW = 1, LC_LANE };   // low five bits agree with the lane, or the whole number does
typedef struct {
    uint32_t at, value;
    union { uint32_t component, loop, folded; };   // a mask pointer, a header label, or an already computed reduction
    uint8_t known, self, copy;   // constant, lane or operation that only needs its own input
    uint8_t together, local;     // function with uniform control, function using the lane or group
    uint8_t cont;                // a loop's continue target
} lc_id;
typedef struct {
    mod_t m; lc_id *id; uint8_t *sync;
    uint32_t *active, bound, merges[LC_LOOPS], votes[LC_LOOPS]; int loops;
    uint32_t count, lid, input, room, peak;   // invocations, local index, added input if any, scratch words available and used
    fn_t f; uint32_t u, b, zero, one, wg, sem, mem, ptr, index, lane, base;
    uint32_t start, used, rows[LC_ROWS], nrows;   // words read since the last barrier, and values still available to shuffle
    uint32_t constants[LC_CONSTANTS], ids[LC_CONSTANTS], nc;
    uint32_t ballot, predicate, mask;   // the translator can ask for both halves of the same ballot
} lc_t;
static int lc_sub(uint32_t op) { return (op >= 333 && op <= 366) || (op >= 4421 && op <= 4432); }
static int lc_bi(int b) { return b == 36 || b == 38 || b == 40 || b == 41 || (b >= 4416 && b <= 4420); }
static int lc_shuffle(uint32_t op) { return op == 337 || (op >= 345 && op <= 348) || op == 365 || op == 366; }
static int lc_reduce(uint32_t op) { return op >= 349 && op <= 364; }
static int lc_sync(const lc_t *s, const uint32_t *x) {
    uint32_t op = x[0] & 0xffff;
    return lc_sub(op) && (op < 340 || op > 344) && !s->id[x[2]].copy;   // a query on an existing ballot needs no new barrier
}
static int lc_in(const uint32_t *v, int n, uint32_t id) { for (int i = 0; i < n; i++) if (v[i] == id) return 1; return 0; }

// Track just enough of the translator's lane arithmetic to avoid exchanging a value with itself and reducing the unused half of a split reduction.
static void lc_value(lc_t *s, size_t i) {
    const uint32_t *x = s->m.w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
    if (memu_no_result(op) || len < 3 || x[2] >= s->m.bound) return;
    lc_id *r = s->id + x[2]; r->at = (uint32_t)i;
    if (r->copy) return;   // recognized before flattening split the index or neutral operand across segments
    if (op == OpLoad && s->m.bi[x[3]] == BISubgroupLocalInvocationId) r->self = LC_LANE;
    else if (op == OpLoad && s->m.bi[x[3]] == BILocalInvocationIndex) r->self = LC_LOW;
    else if (op == OpBitcast || op == 83 || op == OpSelect) {
        uint32_t a = x[3];
        if (op == OpSelect) { if (!s->id[a].known) return; a = x[s->id[a].value ? 4 : 5]; }
        r->self = s->id[a].self; r->known = s->id[a].known; r->value = s->id[a].value;
    } else if (op == OpBitwiseAnd || op == 197 || op == 198 || op == OpIEqual || op == OpINotEqual) {
        lc_id a = s->id[x[3]], b = s->id[x[4]];
        if (!b.known) { lc_id tmp = a; a = b; b = tmp; }
        if (!b.known) return;
        if (a.known) {
            r->known = 1; r->value = op == OpBitwiseAnd ? a.value & b.value : op == 197 ? a.value | b.value : op == 198 ? a.value ^ b.value :
                                    op == OpIEqual ? a.value == b.value : a.value != b.value;
        } else if (a.self && op == OpBitwiseAnd) {
            if (a.self == LC_LANE && !(b.value & 31)) r->known = 1;
            if ((b.value & 31) == 31) r->self = b.value == 31 ? LC_LANE : a.self;
        } else if (a.self && (op == 197 || op == 198) && !(b.value & 31)) r->self = b.value ? LC_LOW : a.self;
    } else if (op == 338 && len == 5) r->copy = s->id[x[4]].known;
    else if (lc_shuffle(op) && len == 6) {
        lc_id from = s->id[x[5]];
        r->copy = s->id[x[4]].known || ((op == 345 || op == 337) ? from.self != 0 : (op >= 346 && op <= 348 && from.known && !from.value));
    } else if (lc_reduce(op) && len >= 6) {
        uint32_t none; lc_id a = s->id[x[5]];
        r->copy = (x[4] == 3 && len == 7 && s->m.isc[x[6]] && s->m.cval[x[6]] == 1) ||
                  (!x[4] && a.known && ln_atomic(op, &none) && a.value == none);
    }
}

// A barrier in a counted loop can stay there. Prove that the entire function takes the same branches: compare a private counter with a constant,
// initialized in the first block, incremented by constants, never passed by address. A lane-dependent exit anywhere rules this out.
static int lc_counter(const lc_t *s, size_t start, uint32_t cond) {
    const uint32_t *w = s->m.w, *cmp = w + s->id[cond].at;
    if ((cmp[0] & 0xffff) < 170 || (cmp[0] & 0xffff) > 179 || !s->m.isc[cmp[4]]) return 0;
    const uint32_t *load = w + s->id[cmp[3]].at;
    if ((load[0] & 0xffff) != OpLoad) return 0;
    uint32_t var = load[3]; const uint32_t *decl = w + s->id[var].at;
    if ((decl[0] & 0xffff) != OpVariable || decl[3] != SCFunction) return 0;
    int init = 0, entry = 1;
    for (size_t i = start; i < s->m.n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
        if (op == OpFunctionEnd) break;
        if (op == OpBranch || op == OpBranchConditional || op == OpSwitch) entry = 0;
        if (x == decl) continue;
        if (op == OpLoad && x[3] == var) { if (!init) return 0; continue; }
        if (op == OpStore && x[1] == var) {
            if (s->m.isc[x[2]]) { init |= entry; continue; }
            const uint32_t *add = w + s->id[x[2]].at;
            if (((add[0] & 0xffff) != OpIAdd && (add[0] & 0xffff) != OpISub) || !s->m.isc[add[4]]) return 0;
            const uint32_t *old = w + s->id[add[3]].at;
            if ((old[0] & 0xffff) != OpLoad || old[3] != var) return 0;
        } else for (uint32_t k = 1; k < x[0] >> 16; k++) if (x[k] == var) return 0;
    }
    return init;
}
static int lc_together(const lc_t *s, uint32_t fn) {
    size_t start = s->id[fn].at; const uint32_t *w = s->m.w;
    for (size_t i = start; i < s->m.n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == OpFunctionEnd) break;
        if (op == OpSwitch || op == OpTerminateInvocation || op == OpKill) return 0;
        if (op == OpBranchConditional && !s->id[w[i + 1]].known && !lc_counter(s, start, w[i + 1])) return 0;
    }
    return 1;
}

// A program barrier, including one behind a call, has to be reached by all invocations before we may split the surrounding code. In contrast a subgroup
// operation inside a branch is legal: flatten that function, keeping its active lanes. Check the rewritten control flow again before adding barriers.
static int lc_plan(lc_t *s, uint32_t *flatten, int *inlines, char *err, size_t errn) {
    mod_t *m = &s->m; const uint32_t *w = m->w; uint32_t fn = 0, label = 0, stack[64], depth = 0; int left = 0;
    *flatten = 0; *inlines = 0;
    for (uint32_t i = 1; i < m->bound; i++) {
        if (m->isc[i] && scalar_kind(m, m->rtype[i])) { s->id[i].known = 1; s->id[i].value = m->cval[i]; }
        if (T_op(m, i) == OpConstantTrue || T_op(m, i) == OpConstantFalse) { s->id[i].known = 1; s->id[i].value = T_op(m, i) == OpConstantTrue; }
    }
    for (size_t i = m->first_fn; i < m->n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
        if (op == OpFunction) fn = x[2];
        if (op == OpLabel) { label = x[1]; s->id[label].at = (uint32_t)i; }
        if (op == OpLoopMerge) {
            s->id[x[2]].cont = 1;
            if (!lc_in(s->merges, s->loops, x[1])) s->id[label].loop = x[1];   // include the header itself in the loop
        }
        lc_value(s, i);
        if (op == OpControlBarrier) s->sync[fn] |= LC_BARRIER;
        if (lc_sync(s, x)) s->sync[fn] |= LC_LANES;
        if (lc_sub(op) || ((op == OpLoad || op == OpAccessChain || op == OpInBoundsAccessChain) && lc_bi(m->bi[x[3]]))) s->id[fn].local = 1;
    }
    for (int again = 1; again;) {
        again = 0;
        for (size_t i = m->first_fn; i < m->n; i += w[i] >> 16) {
            uint32_t op = w[i] & 0xffff;
            if (op == OpFunction) fn = w[i + 2];
            else if (op == OpFunctionCall && (s->sync[w[i + 3]] & ~s->sync[fn])) { s->sync[fn] |= s->sync[w[i + 3]]; again = 1; }
        }
    }
    int split = 0, calls = 0;
    for (size_t i = m->first_fn; i < m->n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
        if (op == OpFunction) { fn = x[2]; depth = left = split = calls = 0; }
        else if (op == OpFunctionEnd) {
            if (!s->id[fn].together) {
                if (split) *flatten = fn;
                if (calls) *inlines = 1;
            }
        } else if (op == OpSelectionMerge || op == OpLabel) {
            if (op == OpLabel) {
                while (depth && stack[depth - 1] == x[1]) depth--;
                if (!s->id[x[1]].loop) continue;
            }
            if (depth == 64) FAIL("constructs too deep");
            stack[depth++] = op == OpLabel ? s->id[x[1]].loop : x[1];
        } else if (depth && (op == OpBranch || op == OpBranchConditional || op == OpSwitch)) {
            // Like the flattener, the reachability check expects a merge after both arms. An early return in an arm laid out after the merge
            // would otherwise be invisible at the barrier. Breaks and continues can jump directly to an enclosing loop's labels.
            uint32_t end = op == OpBranch ? 2 : op == OpBranchConditional ? 4 : x[0] >> 16, step = 1;
            if (op == OpSwitch) {
                uint32_t t = m->rtype[x[1]];
                step = T_op(m, t) == OpTypeInt && T_w(m, t)[2] == 64 ? 3 : 2;
            }
            for (uint32_t k = op == OpBranch ? 1 : 2; k < end; k += step) {
                uint32_t to = x[k];
                if (s->id[to].at > s->id[stack[depth - 1]].at && !s->id[to].cont && !lc_in(stack, depth, to))
                    FAIL("blocks out of order before a barrier in function %u", fn);
            }
        } else if (op == OpReturn || op == OpReturnValue || op == OpKill || op == OpTerminateInvocation) left = 1;
        else if ((depth || left) && !s->id[fn].together) {
            int call = op == OpFunctionCall ? s->sync[x[3]] : 0;
            if (op == OpControlBarrier || (call & LC_BARRIER)) {
                if (!lc_together(s, fn)) FAIL("a workgroup barrier some invocations may miss in function %u", fn);
                s->id[fn].together = 1;
                continue;
            }
            if (call & LC_LANES) calls = 1;
            if (lc_sync(s, x)) split = 1;
        }
    }
    return 1;
fail:
    return 0;
}

// cu searches all the declarations in the input module. A long series of shuffles uses the same few offsets and lane masks.
static uint32_t lc_const(lc_t *s, uint32_t v) {
    for (unsigned i = 0; i < s->nc; i++) if (s->constants[i] == v) return s->ids[i];
    uint32_t id = cu(s->f.B, v);
    if (s->nc < LC_CONSTANTS) { s->constants[s->nc] = v; s->ids[s->nc++] = id; }
    return id;
}

// One scratch array. Two successive transfers can use different words: the second transfer's barrier then also retires the first one's reads. If only one fits,
// wait before reusing it. Functions and loops can come back with reads still outstanding.
static void lc_barrier(lc_t *s) {
    INS(s->f.F, OpControlBarrier, s->wg, s->wg, s->sem);
    s->used = s->nrows = 0;
}
static int lc_space(lc_t *s, uint32_t need) {
    if (need > s->room) return 0;
    if (s->used && need > s->start) {
        if (need > s->room - s->used - s->start) lc_barrier(s);
        else { s->start += s->used; goto fits; }
    }
    s->start = 0;
fits:
    s->used = need; s->nrows = 0;
    if (s->start + need > s->peak) s->peak = s->start + need;
    return 1;
}
static uint32_t lc_ptr(lc_t *s, uint32_t off, uint32_t i) {
    if (off) i = op2(&s->f, OpIAdd, s->u, i, lc_const(s, off));
    return chain1(&s->f, s->ptr, s->mem, i);
}
static uint32_t lc_bits(lc_t *s, uint32_t t, uint32_t v) {
    return t == s->u ? v : t == s->b ? sel(&s->f, s->u, v, s->one, s->zero) : op1(&s->f, OpBitcast, s->u, v);
}
// An integer index can be wider or narrower than the value being shuffled. Only its low bits address a lane.
static uint32_t lc_index(lc_t *s, uint32_t k) {
    uint32_t t = s->m.rtype[k];
    return scalar_kind(&s->m, t) ? lc_bits(s, t, k) : op1(&s->f, 113, s->u, k);   // OpUConvert
}
static uint32_t lc_as(lc_t *s, uint32_t t, uint32_t v) {
    return t == s->u ? v : t == s->b ? op2(&s->f, OpINotEqual, s->b, v, s->zero) : op1(&s->f, OpBitcast, t, v);
}
static uint32_t lc_read(lc_t *s, uint32_t t, uint32_t row, uint32_t index) {
    return lc_as(s, t, ld(&s->f, s->u, lc_ptr(s, s->start + row * s->count, index)));
}
static void lc_write(lc_t *s, uint32_t row, uint32_t t, uint32_t v) {
    uint32_t p = lc_ptr(s, s->start + row * s->count, s->index);
    INS(s->f.F, OpStore, p, lc_bits(s, t, v));
}
static void lc_publish(lc_t *s) { INS(s->f.F, OpControlBarrier, s->wg, s->wg, s->sem); }
// Independent integer reductions can clear and update their words together (for example both ends of a range).
typedef struct { uint32_t op, neutral, mine, p, result; } lc_word;
static int lc_words(lc_t *s, uint32_t cluster, lc_word *a, uint32_t n) {
    fn_t *f = &s->f; uint32_t words = s->count / cluster;
    if (words > s->room / n || !lc_space(s, words * n)) return 0;
    uint32_t group = words == 1 ? s->zero : op2(f, OpUDiv, s->u, s->index, lc_const(s, cluster));
    for (uint32_t j = 0; j < n; j++) {
        a[j].p = lc_ptr(s, s->start + j * words, group);
        INS(f->F, OpAtomicStore, a[j].p, s->wg, s->zero, lc_const(s, a[j].neutral));
    }
    lc_publish(s);
    for (uint32_t j = 0; j < n; j++) {
        uint32_t old = f->B->next++;
        INS(f->F, a[j].op, s->u, old, a[j].p, s->wg, s->zero, a[j].mine);
    }
    lc_publish(s);
    for (uint32_t j = 0; j < n; j++) a[j].result = ld(f, s->u, a[j].p);
    return 1;
}
static uint32_t lc_atomic(lc_t *s, uint32_t op, uint32_t neutral, uint32_t cluster, uint32_t mine) {
    lc_word word = {.op = op, .neutral = neutral, .mine = mine};
    return lc_words(s, cluster, &word, 1) ? word.result : 0;
}

// Shuffles of the same value can read the same row. Publish adjacent independent values together, up to the space available. A later index need not be ready yet.
static uint32_t lc_shuffle_value(lc_t *s, size_t i, uint32_t from) {
    const uint32_t *x = s->m.w + i; fn_t *f = &s->f;
    uint32_t row = 0;
    while (row < s->nrows && s->rows[row] != x[4]) row++;
    if (row == s->nrows) {
        uint32_t rows[LC_ROWS], nr = 0;
        for (size_t j = i; j < s->m.n && j - i < 256; j += s->m.w[j] >> 16) {
            const uint32_t *y = s->m.w + j; uint32_t op = y[0] & 0xffff;
            if ((op >= 109 && op <= 205) || op == 83) continue;   // casts and arithmetic between the reads
            if ((!lc_shuffle(op) && op != 338) || s->id[y[4]].at >= i || !scalar_kind(&s->m, y[1])) break;
            if (s->id[y[2]].copy || lc_in(rows, nr, y[4])) continue;
            if (nr == LC_ROWS || nr >= s->room / s->count) break;
            rows[nr++] = y[4];
        }
        if (!nr || !lc_space(s, s->count * nr)) return 0;
        for (uint32_t j = 0; j < nr; j++) { s->rows[j] = rows[j]; lc_write(s, j, s->m.rtype[rows[j]], rows[j]); }
        lc_publish(s); row = 0; s->nrows = nr;
    }
    uint32_t lane = op2(f, OpBitwiseAnd, s->u, from, lc_const(s, 31));
    return lc_read(s, x[1], row, op2(f, 197, s->u, s->base, lane));
}

// A binary tree for operations without a workgroup atomic (and for scans). Each step reads just one other lane. For a prefix, the lanes before the step
// keep their old value. Cluster sizes are powers of two, so xor never addresses the next cluster.
static uint32_t lc_combine(lc_t *s, uint32_t op, uint32_t a, uint32_t b) {
    fn_t *f = &s->f;
    static const uint32_t step[] = {OpIAdd, 129, OpIMul, 133, 177, OpULessThan, 184, 173, OpUGreaterThan, 186, OpBitwiseAnd, 197, 198, OpBitwiseAnd, 197, 198};
    uint32_t q = step[op - 349];
    int fp = op == 350 || op == 352 || op == 355 || op == 358;
    uint32_t left = a, right = b;
    if (fp) { a = op1(f, OpBitcast, f->B->t_f32, a); b = op1(f, OpBitcast, f->B->t_f32, b); }
    uint32_t t = fp ? f->B->t_f32 : s->u, v;
    if (op >= 353 && op <= 358) {
        uint32_t take = op2(f, q, s->b, a, b);
        if (!fp) return sel(f, t, take, a, b);
        take = op2(f, OpLogicalOr, s->b, take, op1(f, 156, s->b, b));   // keep the number if just one is NaN
        // The two sides of an xor step see the pair in opposite orders. For equal numbers keep -0 for min and +0 for max.
        uint32_t same = op2(f, 180, s->b, a, b);   // OpFOrdEqual
        uint32_t tie = op2(f, op == 355 ? 197 : OpBitwiseAnd, s->u, left, right);
        return sel(f, s->u, same, tie, sel(f, s->u, take, left, right));
    } else v = op2(f, q, t, a, b);
    return lc_bits(s, t, v);
}
static uint32_t lc_tree(lc_t *s, uint32_t op, uint32_t kind, uint32_t cluster, uint32_t v, uint32_t zero) {
    fn_t *f = &s->f; int scan = kind == 1 || kind == 2;
    for (uint32_t k = kind == 2 ? 0 : 1; k < cluster; k = k ? k * 2 : 1) {
        if (!lc_space(s, s->count)) return 0;
        lc_write(s, 0, s->u, v); lc_publish(s);
        uint32_t d = lc_const(s, k ? k : 1), other = op2(f, scan ? OpISub : 198, s->u, s->index, d), before = 0;
        if (scan) { before = op2(f, OpULessThan, s->b, s->lane, d); other = sel(f, s->u, before, s->index, other); }
        uint32_t got = lc_read(s, s->u, 0, other);
        uint32_t next = k ? lc_combine(s, op, got, v) : got;
        v = scan ? sel(f, s->u, before, k ? v : zero, next) : next;
    }
    return v;
}
static uint32_t lc_reduction(lc_t *s, const uint32_t *x, uint32_t on, uint32_t cluster) {
    uint32_t op = x[0] & 0xffff, neutral, atom = ln_atomic(op, &neutral);
    if (s->id[x[2]].folded) return lc_as(s, x[1], s->id[x[2]].folded);
    switch (op) {
    case 351: neutral = 1; break;   // IMul
    case 352: neutral = 0x3f800000; break;   // FMul
    case 355: neutral = 0x7f800000; break;   // FMin
    case 358: neutral = 0xff800000; break;   // FMax
    case 362: case 363: case 364: atom = 240 + op - 362; neutral = op == 362; break;   // logical And, Or, Xor
    }
    uint32_t v = lc_bits(s, x[1], x[5]), none = lc_const(s, neutral);
    if (on) v = sel(&s->f, s->u, on, v, none);
    if (atom && (x[4] == 0 || x[4] == 3)) {
        lc_word a[LC_ROWS] = {{.op = atom, .neutral = neutral, .mine = v}}; uint32_t n = 1;
        if (!on && !x[4]) {
            for (; n < LC_ROWS && n < s->room / (s->count / cluster); n++) {
                const uint32_t *y = x + 6 * n;   // each simple Reduce is six words
                if (y >= s->m.w + s->m.n || y[0] >> 16 != 6 || !lc_reduce(y[0] & 0xffff) || y[4] || y[3] != x[3] ||
                    s->id[y[2]].copy || !scalar_kind(&s->m, y[1]) || s->id[y[5]].at >= s->id[x[2]].at ||
                    (y[2] < s->bound && s->active[y[2]])) break;
                a[n].op = ln_atomic(y[0] & 0xffff, &a[n].neutral);
                if (!a[n].op) break;
                a[n].mine = lc_bits(s, y[1], y[5]);
            }
        }
        if (!lc_words(s, cluster, a, n)) return 0;
        for (uint32_t j = 1; j < n; j++) s->id[x[6 * j + 2]].folded = a[j].result;
        v = a[0].result;
    } else v = lc_tree(s, op, x[4], cluster, v, none);
    return v ? lc_as(s, x[1], v) : 0;
}
static uint32_t lc_mask(lc_t *s, int bi) {
    fn_t *f = &s->f; uint32_t bit = op2(f, OpShiftLeftLogical, s->u, s->one, s->lane);
    if (bi == 4416) return bit;
    uint32_t below = op2(f, OpISub, s->u, bit, s->one);
    if (bi == 4418 || bi == 4419) below = op2(f, 197, s->u, below, bit);
    return bi == 4417 || bi == 4418 ? op1(f, 200, s->u, below) : below;
}
static uint32_t lc_vote(lc_t *s, const uint32_t *x, uint32_t on) {
    fn_t *f = &s->f; uint32_t op = x[0] & 0xffff, c0 = s->zero, p = x[4], mine;
    if (op == 339) {
        if (on) p = op2(f, OpLogicalAnd, s->b, on, p);
        mine = sel(f, s->u, p, lc_mask(s, 4416), c0);
    } else {
        mine = sel(f, s->u, p, s->one, lc_const(s, 2));   // true and false each have a bit
        if (on) mine = sel(f, s->u, on, mine, c0);
    }
    uint32_t cluster = lc_in(s->votes, s->loops, x[2]) ? s->count : LN_LANES;
    uint32_t word = lc_atomic(s, 241, 0, cluster, mine);
    if (!word) return 0;
    if (op == 339) { uint32_t v = f->B->next++; INS(f->F, OpCompositeConstruct, x[1], v, word, c0, c0, c0); return v; }
    if (op == 336) return op2(f, OpINotEqual, s->b, word, lc_const(s, 3));
    return op2(f, op == 334 ? OpIEqual : OpINotEqual, s->b, op2(f, OpBitwiseAnd, s->u, word, op == 334 ? lc_const(s, 2) : s->one), c0);
}

// The low ballot word already contains every lane. Queries on a ballot need no further communication.
static uint32_t lc_query(lc_t *s, const uint32_t *x) {
    fn_t *f = &s->f; uint32_t op = x[0] & 0xffff;
    uint32_t word = ext(f, s->u, x[op == 342 ? 5 : 4], 0);
    if (op == 340 || op == 341) {
        uint32_t lane = op == 340 ? s->lane : lc_index(s, x[5]);
        return op2(f, OpINotEqual, s->b, op2(f, OpBitwiseAnd, s->u, word, op2(f, OpShiftLeftLogical, s->u, s->one, lane)), s->zero);
    }
    if (op == 342 && x[4]) word = op2(f, OpBitwiseAnd, s->u, word, lc_mask(s, x[4] == 1 ? 4419 : 4420));
    if (op == 343 || op == 344) {
        if (op == 344) word = op1(f, 204, s->u, word);
        word = op2(f, OpISub, s->u, op2(f, OpBitwiseAnd, s->u, word, op2(f, OpISub, s->u, s->zero, word)), s->one);
    }
    uint32_t count = op1(f, 205, s->u, word);
    if (op == 344) count = op2(f, OpISub, s->u, lc_const(s, 31), count);
    if (!scalar_kind(&s->m, x[1])) return op1(f, T_w(&s->m, x[1])[3] ? 114 : 113, x[1], count);   // OpSConvert / OpUConvert
    return lc_as(s, x[1], count);
}
static int lc_op(lc_t *s, size_t i, char *err, size_t errn) {
    fn_t *f = &s->f; const uint32_t *x = s->m.w + i;
    uint32_t op = x[0] & 0xffff, len = x[0] >> 16, r = x[2], v = 0, on = r < s->bound ? s->active[r] : 0;
    if (op > 366 || len < 4 || x[3] >= s->m.bound || !s->m.isc[x[3]] || s->m.cval[x[3]] != 3) FAIL("subgroup operation %u or its scope", op);
    if (op >= 339 && op <= 344) {
        uint32_t t = op == 339 ? x[1] : s->m.rtype[x[op == 342 ? 5 : 4]];
        if (T_op(&s->m, t) != OpTypeVector || T_w(&s->m, t)[2] != s->u || T_w(&s->m, t)[3] != 4) FAIL("a ballot of another type");
    }
    if (s->id[r].copy) v = x[lc_reduce(op) ? 5 : 4];
    else if (op == 339 || (op >= 334 && op <= 336)) {
        if (len != 5 || s->m.rtype[x[4]] != s->b) FAIL("subgroup vote %u of another type", op);
        if (op == 339 && s->ballot && s->predicate == x[4] && s->mask == on) v = s->ballot;
        else {
            v = lc_vote(s, x, on);
            if (op == 339) { s->ballot = r; s->predicate = x[4]; s->mask = on; }
        }
    } else if (op >= 340 && op <= 344) v = lc_query(s, x);
    else if (lc_reduce(op)) {
        if (!scalar_kind(&s->m, x[1])) FAIL("reduction %u of another type than a 32-bit number or bool", op);
        uint32_t cluster = LN_LANES;
        if (len == 7 && x[4] == 3 && s->m.isc[x[6]]) cluster = s->m.cval[x[6]];
        else if (len != 6 || x[4] > 2) FAIL("reduction %u with an unknown group operation or cluster", op);
        if (!cluster || cluster > 32 || (cluster & (cluster - 1))) FAIL("reduction %u with a cluster of %u lanes", op, cluster);
        v = lc_reduction(s, x, on, cluster);
    } else if (op == 333 || op == 338 || lc_shuffle(op)) {
        if (!scalar_kind(&s->m, x[1])) FAIL("shuffle %u of another type than a 32-bit number or bool", op);
        uint32_t from = s->zero;
        if (op == 333 || op == 338) {
            if (on) from = lc_atomic(s, 237, ~0u, LN_LANES, sel(f, s->u, on, s->lane, lc_const(s, ~0u)));
            if (!from) FAIL("too much workgroup memory for the first active lane");
        } else {
            if (len != 6) FAIL("shuffle %u of another form", op);
            from = lc_index(s, x[5]);
            if (op == 346 || op == 347 || op == 348) from = op2(f, op == 346 ? 198 : op == 347 ? OpISub : OpIAdd, s->u, s->lane, from);
            if (op == 365) from = op2(f, 197, s->u, op2(f, OpBitwiseAnd, s->u, s->lane, lc_const(s, 28)), from);
            if (op == 366) from = op2(f, 198, s->u, s->lane, op2(f, OpIAdd, s->u, from, s->one));
        }
        v = op == 333 ? op2(f, OpIEqual, s->b, s->lane, from) : lc_shuffle_value(s, i, from);
    } else FAIL("subgroup operation %u", op);
    if (!v) FAIL("too much workgroup memory for operation %u (%u bytes free)", op, s->room * 4);
    INS(f->F, 83, x[1], r, v);   // OpCopyObject, keeping the program's result id and its decorations
    return 1;
fail:
    return 0;
}

static void lc_input(lc_t *s, const uint32_t *x, int bi) {
    fn_t *f = &s->f; uint32_t v = s->lane, c0 = s->zero;
    if (bi == 36) v = lc_const(s, 32);
    if (bi == 38) v = lc_const(s, s->count / 32);
    if (bi == 40) v = op2(f, OpShiftRightLogical, s->u, s->index, lc_const(s, 5));
    if (bi >= 4416) {
        v = lc_mask(s, bi);
        uint32_t k = s->id[x[3]].component;
        if (!k) { INS(f->F, OpCompositeConstruct, x[1], x[2], v, c0, c0, c0); return; }
        if (s->m.isc[k]) v = s->m.cval[k] ? c0 : v;
        else v = sel(f, s->u, op2(f, OpIEqual, s->b, lc_index(s, k), c0), v, c0);
    }
    INS(f->F, x[1] == s->u ? 83 : OpBitcast, x[1], x[2], v);
}
static int lc_body(lc_t *s, char *err, size_t errn) {
    mod_t *m = &s->m; const uint32_t *w = m->w; fn_t *f = &s->f;
    int start = 0, together = 0;
    for (size_t i = m->first_fn; i < m->n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == OpFunction) { start = s->id[x[2]].local; together = s->id[x[2]].together; s->start = s->used = 0; }
        if (together && op == OpLabel && !start) { s->start = 0; s->used = s->room; }
        if (start && op != OpFunction && op != OpFunctionParameter && op != OpLabel && op != OpVariable && op != OpLine && op != OpNoLine) {
            start = 0;
            uint32_t t = s->input ? s->u : ptr_pointee(m, m->rtype[s->lid], NULL);
            s->index = lc_bits(s, t, ld(f, t, s->lid));
            s->lane = op2(f, OpBitwiseAnd, s->u, s->index, lc_const(s, 31));
            s->base = op2(f, OpBitwiseAnd, s->u, s->index, lc_const(s, ~31u));
        }
        if (op == OpLabel || op == OpFunctionCall) s->nrows = s->ballot = 0;
        if (op == OpLoopMerge && lc_in(s->merges, s->loops, x[1])) { s->start = 0; s->used = s->room; }
        if (op == OpFunctionCall && (s->sync[x[3]] & LC_LANES)) {
            if (s->used) lc_barrier(s);   // the callee starts with all words available
            s->start = 0; s->used = s->room;
        }
        if (op == OpControlBarrier || op == OpMemoryBarrier) {
            // One warp can span several hardware subgroups. Widen both scopes, keeping the original memory semantics.
            uint32_t mem = x[op == OpControlBarrier ? 2 : 1];
            if (!m->isc[mem] || !m->isc[x[1]]) FAIL("a barrier with an unknown scope");
            if (m->cval[mem] == 3) mem = s->wg;
            if (op == OpMemoryBarrier) { INS(f->F, op, mem, x[2]); continue; }
            if (m->cval[x[1]] != 2 && m->cval[x[1]] != 3) FAIL("a barrier with execution scope %u", m->cval[x[1]]);
            if ((mem == s->wg || m->cval[mem] == 2) && m->isc[x[3]] && (m->cval[x[3]] & 0x108) == 0x108) s->used = s->nrows = 0;
            INS(f->F, op, s->wg, mem, x[3]); continue;
        }
        if (lc_sub(op)) { if (!lc_op(s, i, err, errn)) return 0; continue; }
        if (op == OpLoad && lc_bi(m->bi[x[3]])) { lc_input(s, x, m->bi[x[3]]); continue; }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && lc_bi(m->bi[x[3]])) {
            if (len != 5 || m->bi[x[3]] < 4416 || s->id[x[3]].component) FAIL("a subgroup input indexed in another way");
            s->id[x[2]].component = x[4]; m->bi[x[2]] = m->bi[x[3]]; continue;
        }
        if (op == OpFunctionCall || op == OpPhi || op == OpSelect || op == OpCopyMemory || op == OpCopyMemorySized || op == OpPtrAccessChain ||
            op == OpReturnValue || op == OpBitcast || op == 83 || op == 70)
            for (uint32_t k = 1; k < len; k++) if (x[k] < m->bound && lc_bi(m->bi[x[k]])) FAIL("a subgroup built-in used by instruction %u", op);
        sb_raw(f->F, x, len);
    }
    return 1;
fail:
    return 0;
}

// Only the new Input goes into pre-1.4 interfaces. From 1.4 the scratch array must be listed too. Drop the subgroup inputs and capabilities: there is no
// requirement for hardware shuffle, arithmetic or clustered operations left on this device.
static int lc_module(lc_t *s, sb_t *o, char *err, size_t errn) {
    mod_t *m = &s->m; const uint32_t *w = m->w; bld_t *B = s->f.B;
    int decorate = s->input != 0;
    sb_raw(o, w, 5);
    for (size_t i = 5; i < m->first_fn; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == OpCapability && x[1] >= 61 && x[1] <= 68) continue;
        if ((op == OpName || op == OpDecorate) && lc_bi(m->bi[x[1]])) continue;
        if (op == OpVariable && lc_bi(m->bi[x[2]])) continue;
        if (op == OpEntryPoint) {
            if (i != m->ep) FAIL("multiple entry points");
            uint32_t k = 3; while (k < len && !memchr(x + k++, 0, 4)) {}
            size_t at = o->n; sb_raw(o, x, k);
            int have = 0;
            for (; k < len; k++) if (!lc_bi(m->bi[x[k]])) { sb_put(o, x[k]); have |= x[k] == s->lid; }
            if (!have) sb_put(o, s->lid);
            if (s->peak && w[1] >= 0x10400) sb_put(o, s->mem);
            if (o->oom || o->n - at > 65535) FAIL("entry point interface too large");
            o->w[at] = (uint32_t)(o->n - at) << 16 | op;
            continue;
        }
        if (decorate && (type_decl(op) || op == OpDecorate || op == OpMemberDecorate)) {
            INS(o, OpDecorate, s->lid, DecBuiltIn, BILocalInvocationIndex); decorate = 0;
        }
        sb_raw(o, x, len);
    }
    if (s->peak) {
        uint32_t array = B->next++;
        INS(&B->T, OpTypeArray, array, s->u, lc_const(s, s->peak));
        INS(&B->T, OpVariable, ptr(B, SCWorkgroup, array), s->mem, SCWorkgroup);
    }
    sb_raw(o, B->T.w, B->T.n);
    if (B->T.oom || s->f.F->oom || o->oom) FAIL("out of memory");
    o->w[3] = B->next;
    return 1;
fail:
    return 0;
}
// Count the program's storage first. The library uses arrays of words. Round vector and structure members up to their alignment and check array
// products before they become 32-bit sizes. Explicitly laid out blocks cannot be mixed with the plain scratch array.
static uint32_t lc_bytes(const mod_t *m, uint32_t t, unsigned depth, uint32_t *align) {
    uint32_t op = T_op(m, t);
    if (!op || depth > 8 || m->block[t]) return 0;
    const uint32_t *x = T_w(m, t); uint64_t bytes = 0;
    if (op == OpTypeBool || op == OpTypeInt || op == OpTypeFloat || op == OpTypeVector) return *align = pair_bytes(m, t, 0);
    if (op == OpTypeArray || op == 24) {   // array or matrix
        uint32_t len = op == OpTypeArray ? array_len(m, t, NULL) : x[3];
        uint32_t stride = lc_bytes(m, x[2], depth + 1, align);
        if (!stride || !len) return 0;
        for (size_t i = 5; i < m->first_fn; i += m->w[i] >> 16)
            if ((m->w[i] & 0xffff) == OpDecorate && m->w[i + 1] == t && m->w[i + 2] == DecArrayStride && m->w[i + 3] > stride) stride = m->w[i + 3];
        bytes = (uint64_t)stride * len;
    } else if (op == OpTypeStruct) {
        *align = 1;
        for (uint32_t k = 2; k < x[0] >> 16; k++) {
            uint32_t a, size = lc_bytes(m, x[k], depth + 1, &a);
            if (!size) return 0;
            bytes = (bytes + a - 1) / a * a + size;
            if (a > *align) *align = a;
        }
        bytes = (bytes + *align - 1) / *align * *align;
    }
    return bytes <= UINT32_MAX ? (uint32_t)bytes : 0;
}
static int lc_local(mod_t *m) {
    const uint32_t *ids = NULL;
    for (size_t i = 5; i < m->first_fn; i += m->w[i] >> 16) {
        const uint32_t *x = m->w + i;
        if ((x[0] & 0xffff) == OpExecutionModeId && x[2] == 38) ids = x + 3;   // LocalSizeId
        if ((x[0] & 0xffff) == OpDecorate && x[2] == DecBuiltIn && x[3] == BIWorkgroupSize) {
            if (T_op(m, x[1]) != 44) return 0;   // only a fixed OpConstantComposite
            ids = T_w(m, x[1]) + 3;
        }
    }
    if (ids) for (int k = 0; k < 3; k++) {
        if (!m->isc[ids[k]]) return 0;
        m->local[k] = m->cval[ids[k]];
    }
    return m->local[0] && m->local[1] && m->local[2];
}
uint32_t *compute_lanes(const uint32_t *w, size_t n, uint32_t shared_max, size_t *on, char *err, size_t errn) {
    lc_t s = {0}; mod_t *m = &s.m; bld_t B = {0}; sb_t body = {0}, out = {0}; uint32_t *own = NULL, *ret = NULL;
    *on = 0;
    for (int pass = 0;; pass++) {
        if (!mod_read(m, w, n, err, errn)) goto fail;
        if (!lc_local(m)) FAIL("no fixed workgroup size");
        uint64_t xy = (uint64_t)m->local[0] * m->local[1];
        if (xy > UINT32_MAX / m->local[2]) FAIL("workgroup size overflow");
        s.count = (uint32_t)xy * m->local[2];
        if (s.count % 32) FAIL("%u invocations, not a multiple of 32", s.count);
        lc_id *id = realloc(s.id, (size_t)m->bound * sizeof *id); if (!id) FAIL("out of memory");
        s.id = id;
        for (uint32_t i = 0; i < m->bound; i++) id[i] = (lc_id){.copy = i < s.bound && id[i].copy};
        s.sync = calloc(m->bound, 1); if (!s.sync) FAIL("out of memory");
        uint32_t fn; int inlines;
        if (!lc_plan(&s, &fn, &inlines, err, errn)) goto fail;
        if (!fn && !inlines) break;
        if (pass == 64 || (inlines && pass)) FAIL("a call with lane operations some invocations may miss");
        if (!inlines) {
            uint32_t *p = realloc(s.active, (size_t)m->bound * 4); if (!p) FAIL("out of memory");
            s.active = p; memset(p + s.bound, 0, (m->bound - s.bound) * 4); s.bound = m->bound;
        }
        int nl = LC_LOOPS - s.loops; size_t nw;
        vka_flat_cs cs = {inlines ? 0 : fn, s.active, s.votes + s.loops, s.sync};
        mod_free(m); *m = (mod_t){0};   // the flattener indexes the module itself
        uint32_t *p = vka_spv_flat_cs(w, n, s.merges + s.loops, &nl, &nw, err, errn, &cs);
        if (!p) goto fail;
        s.loops += nl;
        free(s.sync); s.sync = NULL;
        free(own); w = own = p; n = nw;
    }
    B.m = m; B.next = m->bound; bld_base_types(&B); s.f = (fn_t){&B, &body};
    s.u = B.t_u32; s.b = B.t_bool; s.zero = lc_const(&s, 0); s.one = lc_const(&s, 1); s.wg = lc_const(&s, 2); s.sem = lc_const(&s, 0x108);
    s.mem = B.next++; s.ptr = ptr(&B, SCWorkgroup, s.u);
    uint64_t shared = 0;
    for (uint32_t i = 1; i < m->bound; i++) {
        if (m->bi[i] == BILocalInvocationIndex) {
            uint32_t t = ptr_pointee(m, m->rtype[i], NULL);
            if (s.lid || (t != s.u && scalar_kind(m, t) != 'i')) FAIL("unexpected LocalInvocationIndex type or count");
            s.lid = i;
        }
        if (m->bi[i] >= 4416 && m->bi[i] <= 4420) {
            uint32_t t = ptr_pointee(m, m->rtype[i], NULL);
            if (T_op(m, t) != OpTypeVector || T_w(m, t)[2] != s.u || T_w(m, t)[3] != 4) FAIL("a lane mask of another type");
        }
        if (T_op(m, i) != OpVariable || T_w(m, i)[3] != SCWorkgroup) continue;
        uint32_t align, bytes = lc_bytes(m, ptr_pointee(m, m->rtype[i], NULL), 0, &align);
        if (!bytes) FAIL("unknown or oversized workgroup storage at variable %u", i);
        shared = (shared + align - 1) / align * align + bytes;
    }
    if (shared > shared_max) FAIL("the program's workgroup memory exceeds %u bytes", shared_max);
    s.room = (shared_max - (uint32_t)shared) / 4;
    for (size_t i = 5; i < m->first_fn; i += w[i] >> 16) {
        if ((w[i] & 0xffff) == OpMemoryModel && w[i + 2] == 3) FAIL("the Vulkan memory model");
        if ((w[i] & 0xffff) == OpMemberDecorate && w[i + 3] == DecBuiltIn && lc_bi(w[i + 4])) FAIL("a subgroup built-in in a block");
    }
    if (!s.lid) s.lid = s.input = gvar(&B, ptr(&B, SCInput, s.u), SCInput);
    if (!lc_body(&s, err, errn) || !lc_module(&s, &out, err, errn)) goto fail;
    // Only now do we know the scratch array size. Prepend the declarations to the body without building a second copy of it.
    ret = realloc(body.w, (out.n + body.n) * 4);
    if (!ret) FAIL("out of memory");
    body.w = NULL;
    memmove(ret + out.n, ret, body.n * 4);
    memcpy(ret, out.w, out.n * 4);
    *on = out.n + body.n;
fail:
    free(s.id); free(s.sync); free(s.active); free(body.w); free(out.w); free(B.T.w); mod_free(m); free(own);
    return ret;
}
