// Which outputs of a pixel shader can hold whole numbers, for the parts pass only. The module is not changed.
#include "vka_spvpatch_parts.h"

enum { ConvertUToF = 112, FConvert = 115, FNegate = 127, FAdd = 129, FSub = 131, FMul = 133, FDiv = 136, FRem = 140, Dot = 148, DPdx = 207, FwidthCoarse = 215, VectorShuffle = 79 };
enum { Varies = 1, Arithmetic = 2, Integer = 4 };
typedef struct { rl_mod m; uint32_t *first, *next, *seen, *todo, pass; } flow;   // first[variable], next[store]: the stores into it, by their word

static uint32_t variable_of(const flow *f, uint32_t p) {
    uint32_t op = rl_op(&f->m, p); return op == OpAccessChain || op == OpInBoundsAccessChain ? rl_w(&f->m, p, 3) : p;
}
static int kind(const flow *f, uint32_t id) {
    uint32_t op = rl_op(&f->m, id), t = rl_w(&f->m, id, 1);
    if (rl_op(&f->m, t) == OpTypeVector) t = rl_w(&f->m, t, 2);
    if (rl_op(&f->m, t) == OpTypeInt) return op == OpLoad ? Varies : Varies | Integer;
    return rl_op(&f->m, t) == OpTypeFloat && (op == OpExtInst || op == OpConvertSToF || op == ConvertUToF || op == FConvert || op == FNegate || op == FAdd || op == FSub
        || op == FMul || op == FDiv || (op >= FRem && op <= Dot) || (op >= DPdx && op <= FwidthCoarse)) ? Varies | Arithmetic : Varies;
}
static uint32_t push(flow *f, uint32_t n, uint32_t id) {
    if (id < f->m.bound && f->seen[id] != f->pass) { f->seen[id] = f->pass; f->todo[n++] = id; }
    return n;
}
// Where a value comes from, through the moves between float and integer registers
static int sources(flow *f, uint32_t id) {
    const rl_mod *m = &f->m; int r = 0; f->pass++;
    for (uint32_t n = push(f, 0, id); n;) {
        id = f->todo[--n];
        uint32_t op = rl_op(m, id), len = rl_w(m, id, 0) >> 16, v;
        if (op == OpConstant || op == OpConstantNull || op == OpConstantComposite || op == OpUndef) continue;
        if (op == OpBitcast || op == OpCopyObject || op == RL_CompositeExtract) n = push(f, n, rl_w(m, id, 3));
        else if (op == OpSelect) { n = push(f, n, rl_w(m, id, 4)); n = push(f, n, rl_w(m, id, 5)); }
        else if (op == VectorShuffle) { n = push(f, n, rl_w(m, id, 3)); n = push(f, n, rl_w(m, id, 4)); }
        else if (op == OpPhi) for (uint32_t k = 3; k < len; k += 2) n = push(f, n, rl_w(m, id, k));
        else if (op == OpCompositeConstruct) for (uint32_t k = 3; k < len; k++) n = push(f, n, rl_w(m, id, k));
        else if (op == OpLoad && rl_op(m, v = variable_of(f, rl_w(m, id, 3))) == OpVariable && (rl_w(m, v, 3) == SCPrivate || rl_w(m, v, 3) == RL_SCFunction))
            for (uint32_t s = f->first[v]; s; s = f->next[s]) n = push(f, n, m->w[s + 2]);
        else r |= kind(f, id);
    }
    return r;
}
uint32_t vka_spv_whole_outputs(const uint32_t *w, size_t nw) {
    if (nw < 5 || w[0] != 0x07230203 || w[3] > 1u << 24 || nw > UINT32_MAX / 2) return 0xff;
    const uint32_t bound = w[3]; uint32_t whole = 0xff, *all = calloc(5 * (size_t)bound + nw, sizeof *all), *loc = all + bound; uint8_t part[4];
    if (!all) return 0xff;
    flow f = {{.w = w, .nw = nw, .bound = bound, .at = all}, .first = all + 2 * (size_t)bound, .seen = all + 3 * (size_t)bound, .todo = all + 4 * (size_t)bound, .next = all + 5 * (size_t)bound};
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = w + i, op = x[0] & 0xffff, len = x[0] >> 16;
        if (!len || i + len > nw) goto out;
        if (op == OpDecorate && len == 4 && x[2] == DecLocation && x[1] < bound) loc[x[1]] = x[3] + 1;
        else if (op == OpTypeInt || op == OpTypeFloat || op == OpTypeVector || op == OpTypePointer) { if (len > 2 && x[1] < bound) all[x[1]] = (uint32_t)i; }
        else if (op == OpStore && len >= 3) { uint32_t v = variable_of(&f, x[1]); if (v < bound) { f.next[i] = f.first[v]; f.first[v] = (uint32_t)i; } }
        else if (len > 2 && !is_annot(op) && !no_result(op) && op > OpTypeForwardPointer) { if (x[2] < bound) all[x[2]] = (uint32_t)i; }
        else if (op == OpUndef && len == 3 && x[2] < bound) all[x[2]] = (uint32_t)i;
        else if (op == OpExtInst && len > 4 && x[2] < bound) all[x[2]] = (uint32_t)i;
        i += len;
    }
    for (uint32_t v = 1; v < bound; v++) {
        if (!loc[v] || loc[v] > 8 || rl_op(&f.m, v) != OpVariable || rl_w(&f.m, v, 3) != SCOutput) continue;
        int how = 0, n = 0; memset(part, 0, sizeof part);
        for (uint32_t s = f.first[v]; s; s = f.next[s]) {
            uint32_t p = w[s + 1], c = rl_w(&f.m, p, 4); int from = sources(&f, w[s + 2]);
            if (p != v && rl_w(&f.m, p, 0) >> 16 == 5 && rl_op(&f.m, c) == OpConstant && rl_w(&f.m, c, 3) < 4) part[rl_w(&f.m, c, 3)] |= (uint8_t)from;
            else if (from) how = Integer;   // not one fixed component, which the translator writes: unknown
        }
        for (int c = 0; c < 4; c++) { n += part[c] & Varies; how |= part[c]; }
        if (n >= 3 && (how & (Arithmetic | Integer)) == Arithmetic) whole &= ~(1u << (loc[v] - 1));
    }
out:
    free(all); return whole;
}
