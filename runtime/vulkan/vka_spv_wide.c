// vka_spv_wide_lock: a 64-bit minimum or maximum on a storage image (two 32-bit words a pixel, prepare/shaders/spv_caps.py wide_image_atomics) for a device without 64-bit image
// atomics (Adreno 6xx, 725, 730). The image is read and written as the two words it has, under a lock of its pixel: one bit of work in a storage buffer, `locks` words from
// `first` on, which are 0 whenever no shader runs. A lock covers every pixel with the same place in a 128x128 tile. Nobody holds two, so no two wait for each other.
// All lanes of a group meet at the end of each try: one that lost must not spin while the winner beside it is parked. A try ends early once the pixel's high word is past the
// new one, which only ever moves that way within the pass. TRIES bounds the wait, so a lock that is never given back costs a pixel and not the graphics chip.
#include "vka_spvpatch_parts.h"
enum { CapInt64Atomics = 12, CapInt64ImageEXT = 5016, CapStorageImageExtendedFormats = 49, CapVulkanMemoryModel = 5345, OpCapability = 17, OpExtension = 10, OpTypeFunction = 33, OpCompositeExtract = 81,
       OpAtomicUMin = 237, OpAtomicUMax = 239, OpLogicalAnd = 167, OpLogicalOr = 166, OpUGreaterThan = 172, OpULessThan = 176, OpBitwiseOr = 197, OpBitwiseAnd = 199,
       OpShiftLeftLogical = 196, OpINotEqual = 171, FmtRg32ui = 35, FmtR64ui = 40, DecCoherent = 23, DecNonWritable = 24, DecNonReadable = 25, DecBlock = 2,
       TRIES = 4096, FNS = 8, SEM = 0x848 /* acquire and release, buffers and images */ };
#define WORDS(n, op) ((uint32_t)(n) << 16 | (uint32_t)(op))
#define OUT(v, ...) do { const uint32_t x_[] = {__VA_ARGS__}; ok = ok && put_n(v, x_, sizeof x_ / 4); } while (0)
typedef struct { uint32_t var, op, coord, fn; } wide_fn;
int vka_spv_wide(const uint32_t *w, size_t nw) {
    for (size_t i = 5; i + 1 < nw && w[i] == WORDS(2, OpCapability); i += 2) if (w[i + 1] == CapInt64ImageEXT) return 1;
    return 0;
}
// The id of a type declared with these words (x[1] is its place), or a new one, declared in o
static uint32_t type_of(const rl_mod *m, vec_t *o, uint32_t *x, int *ok) {
    uint32_t len = x[0] >> 16;
    for (size_t i = 5; i < m->first_fn; i += m->w[i] >> 16)
        if (m->w[i] == x[0] && !memcmp(m->w + i + 2, x + 2, (len - 2) * 4)) return m->w[i + 1];
    x[1] = o->w[3]++; *ok = *ok && put_n(o, x, len);
    return x[1];
}
#define TYPE(...) type_of(m, o, (uint32_t[]){__VA_ARGS__}, &ok)
static uint32_t konst(vec_t *o, uint32_t u32, uint32_t v, int *ok) { uint32_t x[] = {WORDS(4, OpConstant), u32, o->w[3]++, v}; *ok = *ok && put_n(o, x, 4); return x[2]; }
typedef struct { uint32_t u32, v2, v4, tbool, tvoid, image, lock, plock, c0, c1, c7, c127, sem, tries, first; } wide_ids;
static int function(const rl_mod *m, vec_t *o, const wide_fn *f, const wide_ids *t, uint32_t fty) {
    int ok = 1, max = f->op == OpAtomicUMax; uint32_t comp = rl_w(m, f->coord, 2), n = o->w[3];
    enum { ENTRY, HEAD, TRY, PAST, TAKE, MINE, NEWER, SET, GIVE, MET, NEXT, END, AT, VAL, LO, HI, X0, Y0, X1, Y1, XA, YA, YS, XY, IDX, LOCK, I, IMG, CUR, CURHI, ISPAST, OLD, GOT, IN, INLO, INHI, HIEQ, LOLT, EQLT, HILT, WIN, LAST, COUNT };
    o->w[3] += COUNT;
#define N(k) (n + (k))
    OUT(o, WORDS(5, OpFunction), t->tvoid, f->fn, 0, fty, WORDS(3, OpFunctionParameter), f->coord, N(AT), WORDS(3, OpFunctionParameter), t->v2, N(VAL), WORDS(2, OpLabel), N(ENTRY),
        WORDS(5, OpCompositeExtract), t->u32, N(LO), N(VAL), 0, WORDS(5, OpCompositeExtract), t->u32, N(HI), N(VAL), 1,
        WORDS(5, OpCompositeExtract), comp, N(X0), N(AT), 0, WORDS(5, OpCompositeExtract), comp, N(Y0), N(AT), 1,
        WORDS(4, comp == t->u32 ? OpCopyObject : OpBitcast), t->u32, N(X1), N(X0), WORDS(4, comp == t->u32 ? OpCopyObject : OpBitcast), t->u32, N(Y1), N(Y0),
        WORDS(5, OpBitwiseAnd), t->u32, N(XA), N(X1), t->c127, WORDS(5, OpBitwiseAnd), t->u32, N(YA), N(Y1), t->c127, WORDS(5, OpShiftLeftLogical), t->u32, N(YS), N(YA), t->c7,
        WORDS(5, OpBitwiseOr), t->u32, N(XY), N(XA), N(YS), WORDS(5, OpIAdd), t->u32, N(IDX), N(XY), t->first, WORDS(6, OpAccessChain), t->plock, N(LOCK), t->lock, t->c0, N(IDX),
        WORDS(2, OpBranch), N(HEAD));
    uint32_t more = o->w[3]++, lost = o->w[3]++, again = o->w[3]++, texel = o->w[3]++, gave = o->w[3]++;
    OUT(o, WORDS(2, OpLabel), N(HEAD), WORDS(7, OpPhi), t->u32, N(I), t->c0, N(ENTRY), N(LAST), N(NEXT), WORDS(4, OpLoopMerge), N(END), N(NEXT), 0, WORDS(2, OpBranch), N(TRY),
        WORDS(2, OpLabel), N(TRY), WORDS(4, OpLoad), t->image, N(IMG), f->var, WORDS(5, OpImageRead), t->v4, N(CUR), N(IMG), N(AT), WORDS(5, OpCompositeExtract), t->u32, N(CURHI), N(CUR), 1,
        WORDS(5, max ? OpUGreaterThan : OpULessThan), t->tbool, N(ISPAST), N(CURHI), N(HI), WORDS(3, OpSelectionMerge), N(TAKE), 0, WORDS(4, OpBranchConditional), N(ISPAST), N(PAST), N(TAKE),
        WORDS(2, OpLabel), N(PAST), WORDS(2, OpBranch), N(END),
        WORDS(2, OpLabel), N(TAKE), WORDS(9, OpAtomicCompareExchange), t->u32, N(OLD), N(LOCK), t->c1, t->sem, t->c0, t->c1, t->c0, WORDS(5, OpIEqual), t->tbool, N(GOT), N(OLD), t->c0,
        WORDS(3, OpSelectionMerge), N(MET), 0, WORDS(4, OpBranchConditional), N(GOT), N(MINE), N(MET),
        WORDS(2, OpLabel), N(MINE), WORDS(5, OpImageRead), t->v4, N(IN), N(IMG), N(AT), WORDS(5, OpCompositeExtract), t->u32, N(INLO), N(IN), 0, WORDS(5, OpCompositeExtract), t->u32, N(INHI), N(IN), 1,
        WORDS(5, max ? OpULessThan : OpUGreaterThan), t->tbool, N(HILT), N(INHI), N(HI), WORDS(5, OpIEqual), t->tbool, N(HIEQ), N(INHI), N(HI),
        WORDS(5, max ? OpULessThan : OpUGreaterThan), t->tbool, N(LOLT), N(INLO), N(LO), WORDS(5, OpLogicalAnd), t->tbool, N(EQLT), N(HIEQ), N(LOLT),
        WORDS(5, OpLogicalOr), t->tbool, N(WIN), N(HILT), N(EQLT), WORDS(3, OpSelectionMerge), N(GIVE), 0, WORDS(4, OpBranchConditional), N(WIN), N(SET), N(GIVE),
        WORDS(2, OpLabel), N(SET), WORDS(7, OpCompositeConstruct), t->v4, texel, N(LO), N(HI), t->c0, t->c0, WORDS(4, OpImageWrite), N(IMG), N(AT), texel, WORDS(2, OpBranch), N(GIVE),
        WORDS(2, OpLabel), N(GIVE), WORDS(7, OpAtomicExchange), t->u32, gave, N(LOCK), t->c1, t->sem, t->c0, WORDS(2, OpBranch), N(MET),
        WORDS(2, OpLabel), N(MET), WORDS(2, OpBranch), N(NEXT),
        WORDS(2, OpLabel), N(NEXT), WORDS(5, OpIAdd), t->u32, N(LAST), N(I), t->c1, WORDS(5, OpULessThan), t->tbool, more, N(LAST), t->tries, WORDS(5, OpINotEqual), t->tbool, lost, N(OLD), t->c0,
        WORDS(5, OpLogicalAnd), t->tbool, again, more, lost, WORDS(4, OpBranchConditional), again, N(HEAD), N(END),
        WORDS(2, OpLabel), N(END), WORDS(1, OpReturn), WORDS(1, OpFunctionEnd));
#undef N
    return ok;
}
static int wide_image(const rl_mod *m, uint32_t t) { return rl_op(m, t) == OpTypeImage && rl_w(m, t, 8) == FmtR64ui; }
static int wide_var(const rl_mod *m, uint32_t v) { return rl_gvar(m, v) == SCUniformConstant && wide_image(m, rl_pointee(m, rl_w(m, v, 1), SCUniformConstant)); }
static int wide_ptr(const rl_mod *m, uint32_t t) { return rl_op(m, t) == OpTypePointer && ((rl_w(m, t, 2) == SCUniformConstant && wide_image(m, rl_w(m, t, 3))) || (rl_w(m, t, 2) == SCImage && rl_op(m, rl_w(m, t, 3)) == OpTypeInt && rl_w(m, rl_w(m, t, 3), 2) == 64)); }
static uint32_t texel_ptr(const rl_mod *m, uint32_t p) { return rl_op(m, p) == OpImageTexelPointer && wide_var(m, rl_w(m, p, 3)) ? rl_w(m, p, 3) : 0; }
typedef struct { rl_mod m; wide_fn fn[FNS]; int nf; uint32_t v2, lock, array, block; size_t annot; } wide_mod;
// Where each id is declared, and the operations to replace: 1, or 0 for a module that is not read or does something else with such an image
static int read_module(wide_mod *s) {
    rl_mod *m = &s->m; const uint32_t *w = m->w; size_t nw = m->nw; wide_fn *fn = s->fn;
    for (size_t i = 5, len; i < nw; i += len) {
        uint32_t op = w[i] & 0xffff; len = w[i] >> 16; if (!len || len > nw - i) return 0;
        if (op == OpFunction && !m->first_fn) m->first_fn = i;
        if (is_annot(op) && !s->annot) s->annot = i;
        if (op == OpCapability && w[i + 1] == CapVulkanMemoryModel) return 0;
        uint32_t k = op >= OpTypeVoid && op < OpTypeForwardPointer ? 1 : m->first_fn ? 2 * !no_result(op) : (op >= OpConstantTrue && op <= OpSpecConstantOp) || op == OpVariable || op == OpUndef ? 2 : 0;
        if (k && len > k && w[i + k] < m->bound) m->at[w[i + k]] = (uint32_t)i;
    }
    if (!m->first_fn || !s->annot) return 0;
    for (size_t i = m->first_fn, len; i < nw; i += len) {   // every use of such an image is a size query or a minimum or maximum of two words whose result nobody reads
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff; len = x[0] >> 16;
        if (op == OpImageTexelPointer && len == 6 && wide_var(m, x[3])) { const uint32_t *a = x + len; while (a < w + nw && (a[0] & 0xffff) != OpAtomicUMin && (a[0] & 0xffff) != OpAtomicUMax && !is_term(a[0] & 0xffff)) a += a[0] >> 16; if (a >= w + nw || a[0] >> 16 != 7 || a[3] != x[2]) return 0; }
        if (op < 227 || op > 242 || len < 4 || !texel_ptr(m, x[3])) continue;
        if ((op != OpAtomicUMin && op != OpAtomicUMax) || len != 7 || rl_op(m, x[6]) != OpBitcast) return 0;
        uint32_t from = rl_w(m, x[6], 3), t = rl_w(m, from, 1), c = rl_w(m, rl_w(m, x[3], 4), 1);
        if (rl_op(m, t) != OpTypeVector || rl_w(m, t, 3) != 2 || !rl_u32(m, rl_w(m, t, 2)) || rl_op(m, c) != OpTypeVector || !rl_i32(m, rl_w(m, c, 2))) return 0;
        s->v2 = t; int k = 0; while (k < s->nf && (fn[k].var != texel_ptr(m, x[3]) || fn[k].op != op || fn[k].coord != c)) k++;
        if (k == s->nf) { if (s->nf == FNS) return 0; fn[s->nf++] = (wide_fn){texel_ptr(m, x[3]), op, c, 0}; }
    }
    return s->nf > 0;
}
// The program's own functions, each operation a call, and the word the size queries load
static int write_calls(const wide_mod *s, vec_t *o, const wide_ids *t, const uint32_t *image) {
    const rl_mod *m = &s->m; const uint32_t *w = m->w; size_t nw = m->nw; const wide_fn *fn = s->fn; int nf = s->nf, ok = 1;
    for (size_t j = m->first_fn, l; j < nw && ok; j += l) {
        const uint32_t *y = w + j; uint32_t p = y[0] & 0xffff; l = y[0] >> 16;
        if (p == OpImageTexelPointer && l == 6 && wide_var(m, y[3])) continue;
        if (p == OpLoad && l >= 4 && wide_var(m, y[3])) {
            int k = 0; while (k < nf && fn[k].var != y[3]) k++;
            if (k == nf) { ok = 0; break; }
            OUT(o, y[0], image[k]); ok = ok && put_n(o, y + 2, l - 2); continue;
        }
        uint32_t var = p == OpAtomicUMin || p == OpAtomicUMax ? texel_ptr(m, y[3]) : 0;
        if (!var) { ok = put_n(o, y, l); continue; }
        uint32_t at = rl_w(m, y[3], 4), c = rl_w(m, at, 1); int k = 0; while (fn[k].var != var || fn[k].op != p || fn[k].coord != c) k++;
        OUT(o, WORDS(6, OpFunctionCall), t->tvoid, o->w[3]++, fn[k].fn, at, rl_w(m, y[6], 3));
    }
    return ok;
}
// What the locks need declared, the images as two words, and then all functions
static int write_rest(const wide_mod *s, vec_t *o, uint32_t first) {
    const rl_mod *m = &s->m; const uint32_t *w = m->w; const wide_fn *fn = s->fn; int nf = s->nf, ok = 1;
    wide_ids t = {.v2 = s->v2, .u32 = rl_w(m, s->v2, 2), .lock = s->lock}; uint32_t fty[FNS], image[FNS];
    t.v4 = TYPE(WORDS(4, OpTypeVector), 0, t.u32, 4); t.tbool = TYPE(WORDS(2, OpTypeBool), 0); t.tvoid = TYPE(WORDS(2, OpTypeVoid), 0);
    t.plock = TYPE(WORDS(4, OpTypePointer), 0, SCStorageBuffer, t.u32);
    uint32_t pblock = o->w[3]++;
    OUT(o, WORDS(3, OpTypeRuntimeArray), s->array, t.u32, WORDS(3, OpTypeStruct), s->block, s->array, WORDS(4, OpTypePointer), pblock, SCStorageBuffer, s->block, WORDS(4, OpVariable), pblock, s->lock, SCStorageBuffer);
    t.c0 = konst(o, t.u32, 0, &ok); t.c1 = konst(o, t.u32, 1, &ok); t.c7 = konst(o, t.u32, 7, &ok); t.c127 = konst(o, t.u32, 127, &ok);
    t.sem = konst(o, t.u32, SEM, &ok); t.tries = konst(o, t.u32, TRIES, &ok); t.first = konst(o, t.u32, first, &ok);
    vec_t body = {0}; ok = ok && put_n(&body, w, 5);
    for (int k = 0; k < nf && ok; k++) {
        uint32_t old = rl_pointee(m, rl_w(m, fn[k].var, 1), SCUniformConstant); int same = 0, seen = 0;
        while (same < k && rl_pointee(m, rl_w(m, fn[same].var, 1), SCUniformConstant) != old) same++;
        if (same < k) image[k] = image[same];
        else { const uint32_t *q = w + m->at[old]; image[k] = TYPE(WORDS(9, OpTypeImage), 0, t.u32, q[3], q[4], q[5], q[6], q[7], FmtRg32ui); }
        for (int j = 0; j < k; j++) seen |= fn[j].var == fn[k].var;
        if (!seen) { uint32_t p = o->w[3]++; OUT(o, WORDS(4, OpTypePointer), p, SCUniformConstant, image[k], WORDS(4, OpVariable), p, fn[k].var, SCUniformConstant); }
        same = 0; while (same < k && fn[same].coord != fn[k].coord) same++;
        fty[k] = same < k ? fty[same] : TYPE(WORDS(5, OpTypeFunction), 0, t.tvoid, fn[k].coord, s->v2);
    }
    body.w[3] = o->w[3];
    for (int k = 0; k < nf && ok; k++) { t.image = image[k]; ok = function(m, &body, fn + k, &t, fty[k]); }
    o->w[3] = body.w[3];
    ok = ok && write_calls(s, o, &t, image) && put_n(o, body.w + 5, body.n - 5);
    free(body.w); return ok;
}
uint32_t *vka_spv_wide_lock(const uint32_t *w, size_t nw, uint32_t set, uint32_t binding, uint32_t first, size_t *out_nw) {
    if (nw < 5 || w[0] != 0x07230203 || w[1] < 0x10300 || w[3] > 1u << 22) return NULL;
    wide_mod mod = {.m = {.w = w, .nw = nw, .bound = w[3], .at = calloc(w[3] ? w[3] : 1, 4)}}, *s = &mod; rl_mod *m = &s->m; if (!m->at) return NULL;
    int ok = 1; vec_t out = {0}, *o = &out;
    if (!read_module(s) || !put_n(o, w, 5)) goto bad;
    uint32_t lock = s->lock = o->w[3]++, array = s->array = o->w[3]++, block = s->block = o->w[3]++; wide_fn *fn = s->fn; int nf = s->nf;
    for (int k = 0; k < nf; k++) fn[k].fn = o->w[3]++;
    for (size_t i = 5, len; i < nw && ok; i += len) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff; len = x[0] >> 16;
        if (i == s->annot) {
            OUT(o, WORDS(4, OpDecorate), lock, DecDescriptorSet, set, WORDS(4, OpDecorate), lock, DecBinding, binding, WORDS(4, OpDecorate), array, DecArrayStride, 4,
                WORDS(3, OpDecorate), block, DecBlock, WORDS(5, OpMemberDecorate), block, 0, DecOffset, 0);
            for (size_t j = 5; j < m->first_fn; j += w[j] >> 16) if ((w[j] & 0xffff) == OpVariable && wide_var(m, w[j + 2])) OUT(o, WORDS(3, OpDecorate), w[j + 2], DecCoherent);
        }
        if (i == m->first_fn) {
            ok = ok && write_rest(s, o, first);
            break;
        }
        if (op == OpCapability && x[1] == CapInt64ImageEXT) { OUT(o, x[0], CapStorageImageExtendedFormats); continue; }   // (Rg32ui; said twice is fine)
        if (op == OpCapability && x[1] == CapInt64Atomics) continue;
        if (op == OpExtension && len == 8 && !strncmp((const char *)(x + 1), "SPV_EXT_shader_image_int64", 27)) continue;
        if (op == OpEntryPoint && w[1] >= 0x10400) { OUT(o, x[0] + (1u << 16)); ok = ok && put_n(o, x + 1, len - 1) && put(o, lock); continue; }
        if (op == OpDecorate && len == 3 && wide_var(m, x[1]) && (x[2] == DecCoherent || x[2] == DecNonWritable || x[2] == DecNonReadable)) continue;
        if (op == OpName && (wide_image(m, x[1]) || wide_ptr(m, x[1]))) continue;
        if ((op == OpTypeImage && wide_image(m, x[1])) || (op == OpTypePointer && wide_ptr(m, x[1])) || (op == OpVariable && wide_var(m, x[2]))) {
            int k = 0; while (op == OpVariable && k < nf && fn[k].var != x[2]) k++;
            ok = k < nf; continue;
        }
        ok = put_n(o, x, len);
    }
    if (!ok) goto bad;
    free(m->at); *out_nw = o->n; return o->w;
bad:
    free(m->at); free(out.w); return NULL;
}
