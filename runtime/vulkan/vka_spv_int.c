// SPIR-V uses of texels and vertex inputs. Predict the integer forms to prepare beside the ordinary float modules.
#include "vka_spvpatch_parts.h"

enum { IU_INT = 1, IU_FLOAT = 2, IU_UINT = 4, IU_SINT = 8 };
static int iu_op(uint32_t op) {   // what an operation says about its operands
    switch (op) {
    case 111: case 112: case 126: case 128: case 130: case 132: case 134: case 135: case 137: case 138: case 139: case 149: case 150: case 151: case 152:
    case 194: case 195: case 196: case 197: case 198: case 199: case 200: case 201: case 202: case 203: case 204: case 205: return IU_INT;
    case 109: case 110: case 115: case 116: case 127: case 129: case 131: case 133: case 136: case 140: case 141: case 142: case 143: case 145: case 148: case 156: case 157: return IU_FLOAT;
    default: return (op >= 170 && op <= 179) ? IU_INT : (op >= 180 && op <= 191) || (op >= 207 && op <= 215) ? IU_FLOAT : 0;
    }
}
static int iu_ext(uint32_t n, int result) {   // a GLSL.std.450 instruction, the same; result: about what it makes (54 to 59 pack floats into a word, 60 to 65 unpack one)
    return n == 5 || n == 7 || n == 38 || n == 39 || n == 41 || n == 42 || n == 44 || n == 45 || (n >= 54 && n < 60 && result) || (n >= 60 && n < 66 && !result) || (n >= 73 && n <= 75) ? IU_INT : IU_FLOAT;
}
// A float register can be reused for something else. Keep the evidence that reaches the texel without crossing a
// second assignment to a scalar float separate from the evidence that could belong to another value.
enum { IU_LOCAL_INT = 16, IU_LOCAL_FLOAT = 32, IU_MATH = 64, IU_CONVERT = 128 };
enum { IU_OWN = 1, IU_SCALAR, IU_STORED, IU_SHARED };
typedef struct {
    uint32_t root;
    uint8_t use, made, type, own, exp, set, slot, lanes;   // slot: relative binding or input location plus one
} iu_id;
typedef struct { uint32_t src, dst; } iu_copy;
#define IU_MERGE (1u << 31)   // on dst, outside the id bound
#define ID(x) ((x) < bound ? (x) : 0)
static size_t iu_declarations(const uint32_t *w, size_t nw, uint32_t base, int vin, iu_id *v, uint64_t cand[2], size_t *slots, int *pixel) {
    uint32_t bound = w[3], t_f32 = 0;
    size_t fn = nw;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        if (!len || len > nw - i) return nw;
        if (op == OpEntryPoint && len >= 4 && a[0] == PF_Fragment) *pixel = 1;
        if (op == OpFunction && fn == nw) fn = i;
        if (i >= fn && op != OpVariable) {
            // At most one copy per instruction except shuffles, inserts, selects and variable-length lists.
            *slots += op == OpPhi || op == OpCompositeConstruct ? len : op == 79 || op == 82 || op == OpSelect ? 2 : 1;
            continue;
        }
        if (len < 3 || a[0] >= bound) continue;
        iu_id *d = v + a[0];
        if (op == OpDecorate && len >= 4) {
            if (a[1] == (vin ? DecLocation : DecBinding)) d->slot = a[2] >= base && a[2] - base < (vin ? 32u : 64u) ? a[2] - base + 1 : 0;
            else if (a[1] == DecDescriptorSet) d->set = !!a[2];
        }
        else if (op == OpTypeFloat && a[1] == 32) t_f32 = a[0];
        else if (vin && op == OpTypeInt && len >= 4 && a[1] == 32) d->type = a[2] ? IU_SINT : IU_UINT;
        else if (vin && op == OpTypeVector && len >= 4 && a[1] < bound) d->type = a[1] == t_f32 && a[2] == 4 ? 1 : v[a[1]].type;
        else if (!vin && op == OpTypeImage && len >= 9) d->type = a[1] == t_f32 && a[3] != 1 ? a[2] == 5 ? 2 : 1 : 0;
        else if (!vin && (op == OpTypeSampledImage || op == OpTypeArray) && a[1] < bound) {
            if (op == OpTypeSampledImage || v[a[1]].type == 2) d->type = v[a[1]].type;   // only arrays of buffer images can be retyped
        }
        else if (op == OpTypePointer && len >= 4 && a[2] < bound) {
            if (a[1] == (vin ? SCInput : SCUniformConstant)) d->type = v[a[2]].type;
            if (a[1] == 7 || a[1] == SCPrivate) d->own = !vin && a[2] == t_f32 ? IU_SCALAR : IU_OWN;
        }
        else if (op == OpConstant && len >= 4 && a[1] < bound) v[a[1]].exp = a[2] == 0x7f800000u;
        else if (op == OpVariable && len >= 4 && a[1] < bound) {
            iu_id *x = v + a[1]; x->root = a[1]; x->own = d->own;
            int t = vin ? a[2] == SCInput && d->type == 1 : a[2] == SCUniformConstant ? d->type : 0;
            x->type = t && !x->set && x->slot ? t : 0;
            if (x->type) cand[t - 1] |= 1ull << (x->slot - 1);
        }
    }
    return fn;
}
// Collect the copies in instruction order once. Propagation through loops then visits just those edges.
static size_t iu_edges(const uint32_t *w, size_t nw, size_t fn, int vin, iu_id *v, iu_copy *copy) {
    const uint32_t bound = w[3]; size_t n = 0;
    for (size_t i = fn; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        if (op == OpStore && len >= 3) {
            uint32_t r = v[ID(a[0])].root;
            if (v[r].own == IU_SCALAR || v[r].own == IU_STORED) v[r].own++;
            if (v[r].own) copy[n++] = (iu_copy){ID(a[1]), r | (v[r].own == IU_SHARED ? IU_MERGE : 0)};
            continue;
        }
        if (len < 4) continue;
        uint32_t dst = ID(a[1]), src = ID(a[2]), from = 2, to = 0, step = 1;
        if (op == OpLoad || op == OpAccessChain || op == OpInBoundsAccessChain || op == OpSampledImage || op == OpImage || op == OpCopyObject) v[dst].root = v[src].root;
        switch (op) {
        case OpLoad: {
            uint32_t r = v[src].root;
            if (v[r].own) copy[n++] = (iu_copy){r, dst | (v[r].own == IU_SHARED ? IU_MERGE : 0)};
            continue;
        }
        case OpBitcast:
            if (vin) v[dst].type = v[ID(a[0])].type & (IU_UINT | IU_SINT);
            to = 3; break;
        case 81:   // which components are converted from integers?
            if (len >= 5 && a[3] < 4) v[dst].lanes = 1u << a[3];
            to = 3; break;
        case OpCopyObject: to = 3; break;
        case 79: case 82: to = 4; break;                   // vector shuffle, composite insert
        case OpCompositeConstruct: to = len - 1; break;
        case OpSelect: from = 3; to = 5; break;
        case OpPhi: to = len - 1; step = 2; break;
        case OpExtInst:
            if (len < 6) continue;
            v[dst].made |= iu_ext(a[3], 1); from = 4; break;
        case OpAccessChain: case OpInBoundsAccessChain:
            if (vin) for (uint32_t j = 3; j < len - 1; j++) v[ID(a[j])].use |= IU_INT;
            continue;
        }
        if (to) {
            for (uint32_t j = from; j < to && j < len - 1; j += step) copy[n++] = (iu_copy){ID(a[j]), dst};
            continue;
        }
        int k = op == OpExtInst ? iu_ext(a[3], 0) : iu_op(op);
        if (!k) continue;
        if (op != OpExtInst) v[dst].made |= op == 111 || op == 112 ? IU_FLOAT : op == 109 || op == 110 ? IU_INT : k;
        if (op == 199 && len >= 5 && (v[src].exp || v[ID(a[3])].exp)) continue;   // exponent mask: a test for NaN
        int use = k | (k << 4);
        if (k == IU_INT && op != OpIEqual && op != 171) use |= op == 111 || op == 112 ? IU_CONVERT : IU_MATH;
        for (uint32_t j = from; j < len - 1 && (op < 201 || op > 203 || j < 6); j++) v[ID(a[j])].use |= use;
    }
    v[0].use = v[0].made = 0;
    return n;
}
static void iu_follow(iu_id *v, const iu_copy *copy, size_t n, int vin) {
    for (int again = 1, pass = 0; again && pass < 64; pass++) {
        again = 0;
        for (size_t i = 0; i < n; i++) {
            iu_id *src = v + copy[i].src, *dst = v + (copy[i].dst & ~IU_MERGE);
            uint8_t use = dst->use;
            if (vin && (use & IU_INT) && (dst->type & (IU_UINT | IU_SINT) & ~use)) {
                use = dst->use |= dst->type & (IU_UINT | IU_SINT);
                again = 1;
            }
            if (copy[i].dst & IU_MERGE) use &= ~(IU_LOCAL_INT | IU_LOCAL_FLOAT);
            if ((use & IU_CONVERT) && (dst->lanes & ~src->lanes)) { src->lanes |= dst->lanes; again = 1; }
            if (use & ~src->use) { src->use |= use; again = 1; }
            if (src->made & ~dst->made) { dst->made |= src->made; again = 1; }
        }
    }
}
// Equality can test a bit pattern. A single converted component is weaker evidence than several
// converted together. Only split a pixel mask with one such fetch beside a stronger one.
typedef struct { uint64_t math, equal, scalar, several, other; } iu_pixel;
static void iu_fetch(iu_pixel *p, uint64_t bit, const iu_id *x) {
    if (x->use & IU_MATH) p->math |= bit;
    else if (!(x->use & IU_CONVERT)) p->equal |= bit;
    else if (x->lanes & (x->lanes - 1)) p->several |= bit;
    else if (!x->lanes || (p->scalar & bit)) p->other |= bit;   // unknown component or another conversion
    else p->scalar |= bit;
}
static uint64_t iu_optional(iu_pixel p, uint64_t mask) {
    mask &= ~p.other;
    uint64_t weak = (mask & p.math ? p.equal & ~p.scalar : 0) | (mask & p.several ? p.scalar & ~p.equal : 0);
    weak &= mask & ~(p.math | p.several);
    return weak && !(weak & (weak - 1)) ? weak : 0;
}
// For vertex inputs follow loads of an Input vec4. The bitcast to an integer gives its sign. A numerical
// conversion from float is not evidence of an integer fetch. Two signs for the same location are ambiguous.
static vka_int_masks iu_result(const uint32_t *w, size_t nw, size_t fn, int vin, iu_id *v, const uint64_t cand[2], int pixel) {
    const uint32_t bound = w[3];
    iu_pixel votes = {0};
    uint64_t seen = 0, integer = 0, fp = 0, direct = 0, veto = 0;
    for (size_t i = fn; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        if (len < 4) continue;
        if (vin) {
            if (op != OpLoad) continue;
            const iu_id *p = v + v[ID(a[2])].root;
            if (p->type != 1 || !p->slot) continue;
            uint64_t bit = 1ull << (p->slot - 1); int k = v[ID(a[1])].use;
            if (k & IU_FLOAT) seen |= bit;
            if (k & IU_UINT) integer |= bit;
            if (k & IU_SINT) fp |= bit;
            continue;
        }
        int store = op == OpImageWrite;
        if (!store && !(texel_read_op(op) && len >= 5)) continue;
        const iu_id *p = v + v[ID(a[store ? 0 : 2])].root;
        if (!p->type || !p->slot) continue;
        uint64_t bit = 1ull << (p->slot - 1); seen |= bit;
        int k = store ? v[ID(a[2])].made : v[ID(a[1])].use;
        if (k & IU_INT) integer |= bit;
        if (k & IU_FLOAT) fp |= bit;
        // Filtered samples can test float bits. Only unfiltered reads with independent integer evidence
        // can outweigh a float use after reassignment. A separate float read or write still rules it out.
        if (k & IU_LOCAL_INT) direct |= bit;
        if (pixel) {
            if (op == OpImageFetch && (k & IU_LOCAL_INT)) iu_fetch(&votes, bit, v + ID(a[1]));
            else votes.other |= bit;
        }
        if ((k & IU_LOCAL_FLOAT) || ((k & IU_FLOAT) && !(k & IU_INT)) || (op != OpImageFetch && op != OpImageRead && op != OpImageGather)) veto |= bit;
    }
    if (vin) return (vka_int_masks){.all = integer & ~(seen | fp), .buf = fp & ~(seen | integer)};
    uint64_t buf = cand[1] & ~cand[0] & seen & ~fp;   // a mere copy of a buffer texel also moves whole words
    uint64_t unmixed = buf | (integer & ~fp & ~cand[1]);
    uint64_t all = unmixed | (direct & ~veto & ~cand[1]);
    uint64_t optional = pixel ? iu_optional(votes, all & ~(veto | buf)) : 0;
    return (vka_int_masks){.all = all & ~optional, .buf = buf, .unmixed = unmixed, .optional = optional};
}
#undef ID
static vka_int_masks iu_uses(const uint32_t *w, size_t nw, uint32_t base, int vin) {
    vka_int_masks masks = {0}; uint64_t cand[2] = {0};
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 1u << 22 || nw > SIZE_MAX / sizeof(iu_copy)) return masks;
    iu_id *v = calloc(w[3], sizeof *v);
    if (!v) return masks;
    int pixel = 0; size_t slots = 0, fn = iu_declarations(w, nw, base, vin, v, cand, &slots, &pixel);
    if (fn < nw && (cand[0] | cand[1])) {
        iu_copy *copy = malloc(slots * sizeof *copy);
        if (copy) {
            size_t n = iu_edges(w, nw, fn, vin, v, copy);
            iu_follow(v, copy, n, vin);
            masks = iu_result(w, nw, fn, vin, v, cand, pixel);
            free(copy);
        }
    }
    free(v);
    return masks;
}
vka_int_masks vka_spv_int_forms(const uint32_t *w, size_t nw, uint32_t base) {
    return iu_uses(w, nw, base, 0);
}
void vka_spv_int_uses(const uint32_t *w, size_t nw, uint32_t base, uint64_t *all, uint64_t *buf) {
    vka_int_masks m = vka_spv_int_forms(w, nw, base); *all = m.all; *buf = m.buf;
}
void vka_spv_vin_uses(const uint32_t *w, size_t nw, uint32_t *u, uint32_t *s) {
    vka_int_masks m = iu_uses(w, nw, 0, 1); *u = (uint32_t)m.all; *s = (uint32_t)m.buf;
}
