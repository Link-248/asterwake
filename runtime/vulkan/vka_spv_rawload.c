// vka_spv_rawload: the 16-byte raw global memory loads of a shader read through the pool table entry kept last (docs/reference/shaders.md, Raw global memory loads one
// block each on Turnip). The translator reads guest memory at an address the shader loaded from memory through a helper H(lo, hi): it finds the pool that holds the 64-bit
// address in the pool table (a uniform or storage buffer of 8-word entries: start, end and delta as lo / hi pairs, a 2 MiB chunk hint, a spare word; entry 0's words 6
// and 7 the sink's address), adds that entry's delta and loads through a physical pointer. vk_android_spv.py cache_raw_loads rewrites the helpers of one word at build
// time; those of 16 bytes (a uvec4 load: words 1..3 stored to a Private array, word 0 returned) were left, and Mesa Turnip inlines each of their calls (61 in Ocarina of
// Time's vertex shader b1f06157308e3b22) with its branches and its 13-step search loop, and its register allocator spills around every block.
// Mode 1 adds G(lo, hi), which every call of H now calls: six Private words K0..K5 hold the start, end and delta of the entry H chose last (at first an empty entry:
// start ~0, end 0); when the address lies in it G loads through its delta at once (no table read, one likely-taken branch), else it calls H and copies the entry H chose
// (H's index variable L: table words 8L .. 8L+5) into K. Why this gives H's words exactly: H's own first decision is "the entry chosen last holds the address" (start <= a <
// end on entry L), and then it stores L unchanged, loads through that entry's delta and writes the same Private words. K0..K5 are exactly that entry's six words, refreshed
// after every call of H, which is the only place L changes (a module where anything else touches L, or writes the table, is refused), and H is now called only from G's
// cold path; any other address goes through H itself. Mode 9 is a diagnostic with a wrong picture: every raw load (the wide helper's, and the one-word functions
// cache_raw_loads made) reads the table's sink with no lookup, the bound of what a cheaper lookup can give. NULL with err empty: no wide helper, no call of it, or another
// mode; NULL with err: a function that looks like a wide helper is refused (the module is then used as it is)
#include "vka_spvpatch_parts.h"
enum { RLC_FF0 = 9, RLC_ONES = 10, RLC_N = 11 };   // the uint constants G uses: 0..8 at their value, 0xff0, 0xffffffff
#define RE(...) do { uint32_t x_[] = {__VA_ARGS__}; if (!put_n(o, x_, sizeof x_ / 4)) return 0; } while (0)
typedef struct {   // the wide helper's facts: its function, types, physical pointer type and load, table, index variable, Private words and returned component
    uint32_t fn, ftype, ret, pt[2], pptr, vty, mem[RL_MAXMEM], nmem, tb, tp, c0, l, lptr, a, nst, st_t[RL_MAXST], st_j[RL_MAXST], st_k[RL_MAXST], r;
} rl_helper;
typedef struct { uint32_t t_bool, u32, v2, u64, c[RLC_N], k[6]; } rl_ids;
static int rl_uses(const uint32_t *in, uint32_t id) {   // how many of a function body instruction's id operands are id
    uint32_t op = in[0] & 0xffff, len = in[0] >> 16, n = 0;
    for (uint32_t k = op == OpVariable ? 4 : no_result(op) ? 1 : 3; k < len; k++) n += in[k] == id && !pf_lit(op, k);
    return (int)n;
}
uint32_t rl_params(const rl_mod *m, size_t a, size_t e, uint32_t pt[2], size_t *body) {   // a function's parameter count, the first two's types, where its body starts
    const uint32_t *w = m->w; size_t b = a + (w[a] >> 16); uint32_t np = 0;
    for (; b < e && (w[b] & 0xffff) == OpFunctionParameter; b += w[b] >> 16) { if (np < 2) pt[np] = (w[b] >> 16) >= 3 ? w[b + 1] : 0; np++; }
    *body = b; return np;
}
#define RFAIL(...) do { int k_ = snprintf(err, errn, "wide raw load helper %u: ", h->fn); if (k_ > 0 && (size_t)k_ < errn) snprintf(err + k_, errn - (size_t)k_, __VA_ARGS__); return -1; } while (0)
// The function [a, e) as the wide helper: 0 not one (no physical uvec4 pointer, or not int (int, int)), 1 it is (h filled), -1 it looks like one and is refused (err)
static int rl_analyse(const rl_mod *m, size_t a, size_t e, rl_helper *h, char *err, size_t errn) {
    const uint32_t *w = m->w; int cand = 0, ncu = 0, nuse = 0, nch = 0, nret = 0; size_t body, cu = 0, ld = 0;
    for (size_t i = a; i < e; i += w[i] >> 16)
        if ((w[i] & 0xffff) == OpConvertUToPtr && (w[i] >> 16) >= 4 && rl_v4u(m, rl_pointee(m, w[i + 1], SCPhysicalStorageBuffer))) cand = 1;
    if (!cand || (w[a] >> 16) < 5) return 0;
    memset(h, 0, sizeof *h); h->fn = w[a + 2]; h->ret = w[a + 1]; h->ftype = w[a + 4];
    // 1: int H(int lo, int hi), 32-bit, either signedness
    if (rl_params(m, a, e, h->pt, &body) != 2 || !rl_i32(m, h->ret) || !rl_i32(m, h->pt[0]) || !rl_i32(m, h->pt[1])) return 0;
    // 2: one physical pointer, to a uvec4, read by one load (its memory operands kept for G's loads)
    for (size_t i = a; i < e; i += w[i] >> 16) if ((w[i] & 0xffff) == OpConvertUToPtr) { ncu++; cu = i; }
    if (ncu != 1 || (w[cu] >> 16) < 4) RFAIL("%d physical pointers", ncu);
    h->pptr = w[cu + 1]; uint32_t ptr = w[cu + 2];
    for (size_t i = body; i < e; i += w[i] >> 16) { int u = rl_uses(w + i, ptr); if (u) { nuse += u; ld = i; } }
    if (nuse != 1 || (w[ld] & 0xffff) != OpLoad || (w[ld] >> 16) < 4 || w[ld + 3] != ptr) RFAIL("its physical pointer is not read by one load");
    h->vty = w[ld + 1]; uint32_t v = w[ld + 2]; h->nmem = (w[ld] >> 16) - 4;
    if (h->nmem > RL_MAXMEM) RFAIL("%u words of memory operands", h->nmem);
    memcpy(h->mem, w + ld + 4, h->nmem * 4);
    // 3: nothing called, nothing written but Private / Function variables (directly or through one access chain), no barrier, emit or end of the invocation
    for (size_t i = body; i < e; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunctionCall || op == OpCopyMemory || op == OpCopyMemorySized || op == OpImageWrite || (op >= RL_AtomicLoad && op <= RL_AtomicXor) || op == RL_ControlBarrier
            || op == RL_MemoryBarrier || op == OpKill || (op >= RL_EmitVertex && op <= RL_EndStreamPrimitive)) RFAIL("opcode %u", op);
        if (op != OpStore) continue;
        uint32_t p = len >= 3 ? w[i + 1] : 0;
        if (rl_op(m, p) == OpAccessChain || rl_op(m, p) == OpInBoundsAccessChain) p = rl_w(m, p, 3);
        uint32_t sc = rl_op(m, p) == OpVariable ? rl_w(m, p, 3) : ~0u;
        if (sc != SCPrivate && sc != RL_SCFunction) RFAIL("a store to storage class %d", (int)sc);
    }
    // 4: the pool table read as [Tb, 0, word] with one uint pointer type, Tb the only Uniform / StorageBuffer variable it reads
    for (size_t i = body; i < e; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if ((op != OpAccessChain && op != OpInBoundsAccessChain) || len < 4) continue;
        uint32_t sc = rl_gvar(m, w[i + 3]);
        if (sc != SCUniform && sc != SCStorageBuffer) continue;
        if (!h->tb) { h->tb = w[i + 3]; h->tp = w[i + 1]; h->c0 = len >= 5 ? w[i + 4] : 0; }
        if (op != OpAccessChain || len != 6 || w[i + 3] != h->tb || w[i + 1] != h->tp || rl_op(m, w[i + 4]) != OpConstant || rl_w(m, w[i + 4], 3) != 0)
            RFAIL("a buffer read that is not [table, 0, word] of one table");
        nch++;
    }
    if (nch < 6 || !rl_u32(m, rl_pointee(m, h->tp, rl_gvar(m, h->tb)))) RFAIL("%d table reads, or not of a uint", nch);
    // 5: the index of the entry chosen last: the one module-level Private uint H both loads and stores, stored once
    uint32_t pv[RL_MAXPRIV], pl[RL_MAXPRIV], ps[RL_MAXPRIV], npv = 0;
    for (size_t i = body; i < e; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, x = op == OpLoad && len >= 4 ? w[i + 3] : op == OpStore && len >= 3 ? w[i + 1] : 0, k = 0;
        if (!x || rl_gvar(m, x) != SCPrivate || !rl_u32(m, rl_pointee(m, rl_w(m, x, 1), SCPrivate))) continue;
        while (k < npv && pv[k] != x) k++;
        if (k == npv) { if (npv == RL_MAXPRIV) RFAIL("too many Private words"); pv[k] = x; pl[k] = ps[k] = 0; npv++; }
        if (op == OpLoad) pl[k]++; else ps[k]++;
    }
    for (uint32_t k = 0; k < npv; k++) if (pl[k] && ps[k]) {
        if (h->l) RFAIL("two Private words both loaded and stored");
        if (ps[k] != 1) RFAIL("its index stored %u times", ps[k]);
        h->l = pv[k]; h->lptr = rl_w(m, pv[k], 1);
    }
    if (!h->l) RFAIL("no index of the entry chosen last");
    // 6: the load's block: words of the load stored to a Private array A at constant indexes, one returned (through bit-casts)
    size_t bs = body, be = 0; uint32_t ex[RL_MAXEXT], ek[RL_MAXEXT], nex = 0;
    for (size_t i = body; i < e && i <= ld; i += w[i] >> 16) if ((w[i] & 0xffff) == OpLabel) bs = i;
    for (size_t i = bs; i < e && !be; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == RL_CompositeExtract && len == 5 && w[i + 3] == v) {
            if (nex == RL_MAXEXT || w[i + 4] > 3) RFAIL("a word of its load not understood");
            ex[nex] = w[i + 2]; ek[nex++] = w[i + 4];
        } else if (op == OpStore) {
            uint32_t p = w[i + 1], val = len >= 3 ? w[i + 2] : 0, k = 0, base = rl_w(m, p, 3);
            while (k < nex && ex[k] != val) k++;
            if (k == nex || rl_op(m, p) != OpAccessChain || rl_w(m, p, 0) >> 16 != 5 || rl_gvar(m, base) != SCPrivate || rl_op(m, rl_w(m, p, 4)) != OpConstant
                || (h->a && base != h->a) || h->nst == RL_MAXST) RFAIL("a store in its load's block that is not a word of the load into one Private array");
            h->a = base; h->st_t[h->nst] = rl_w(m, p, 1); h->st_j[h->nst] = rl_w(m, p, 4); h->st_k[h->nst++] = ek[k];
        } else if (op == OpReturnValue && len >= 2) {
            uint32_t x = w[i + 1], k = 0;
            for (int c = 0; c < RL_MAXCAST && (rl_op(m, x) == OpBitcast || rl_op(m, x) == OpCopyObject); c++) x = rl_w(m, x, 3);
            while (k < nex && ex[k] != x) k++;
            if (k == nex) RFAIL("its load's block returns another value than a word of the load");
            h->r = ek[k]; nret++;
        }
        if (is_term(op)) be = i;
    }
    if (nret != 1) RFAIL("%d returns in its load's block", nret);
    return 1;
}
#undef RFAIL
// mode 9: a function of the one-word loads cache_raw_loads made: uvec4 F(int lo, int hi) with a physical pointer and no call (pt: its parameters' types)
static int rl_rawv4(const rl_mod *m, size_t a, size_t e, uint32_t vty, uint32_t pt[2]) {
    const uint32_t *w = m->w; size_t body; int cu = 0;
    if ((w[a] >> 16) < 5 || w[a + 1] != vty || rl_params(m, a, e, pt, &body) != 2 || !rl_i32(m, pt[0]) || !rl_i32(m, pt[1])) return 0;
    for (size_t i = body; i < e; i += w[i] >> 16) { uint32_t op = w[i] & 0xffff; if (op == OpFunctionCall) return 0; cu |= op == OpConvertUToPtr; }
    return cu;
}
// Emitters for G: each returns 0 when out of memory (ids from *nb)
static uint32_t rl_as_u32(vec_t *o, uint32_t *nb, const rl_ids *t, uint32_t ty, uint32_t p) {   // p, a 32-bit int of type ty, as the uint type
    if (ty == t->u32) return p;
    uint32_t r = (*nb)++; RE(RLI(4, OpBitcast), t->u32, r, p); return r;
}
static int rl_add(vec_t *o, uint32_t *nb, const rl_ids *t, uint32_t lo, uint32_t hi, uint32_t dlo, uint32_t dhi, uint32_t *al, uint32_t *ah) {   // (ah:al) = (hi:lo) + (dhi:dlo), dhi 0: none
    uint32_t c = (*nb)++, cy = (*nb)++, s = dhi ? (*nb)++ : hi; *al = (*nb)++; *ah = (*nb)++;
    RE(RLI(5, OpIAdd), t->u32, *al, lo, dlo, RLI(5, RL_ULessThan), t->t_bool, c, *al, lo, RLI(6, OpSelect), t->u32, cy, c, t->c[1], t->c[0]);
    if (dhi) RE(RLI(5, OpIAdd), t->u32, s, hi, dhi);
    RE(RLI(5, OpIAdd), t->u32, *ah, s, cy);
    return 1;
}
static uint32_t rl_load(vec_t *o, uint32_t *nb, const rl_helper *h, const rl_ids *t, uint32_t al, uint32_t ah) {   // the uvec4 at (ah:al), loaded as H loads it
    uint32_t cc = (*nb)++, a64 = (*nb)++, p = (*nb)++, v = (*nb)++;
    RE(RLI(5, OpCompositeConstruct), t->v2, cc, al, ah, RLI(4, OpBitcast), t->u64, a64, cc, RLI(4, OpConvertUToPtr), h->pptr, p, a64, RLI(4 + h->nmem, OpLoad), h->vty, v, p);
    return put_n(o, h->mem, h->nmem) ? v : 0;
}
static uint32_t rl_words(vec_t *o, uint32_t *nb, const rl_helper *h, const rl_ids *t, uint32_t v) {   // H's Private words from v; the value H returns
    for (uint32_t s = 0; s < h->nst; s++) {
        uint32_t x = (*nb)++, p = (*nb)++;
        RE(RLI(5, RL_CompositeExtract), t->u32, x, v, h->st_k[s], RLI(5, OpAccessChain), h->st_t[s], p, h->a, h->st_j[s], RLI(3, OpStore), p, x);
    }
    uint32_t x = (*nb)++; RE(RLI(5, RL_CompositeExtract), t->u32, x, v, h->r);
    if (h->ret == t->u32) return x;
    uint32_t r = (*nb)++; RE(RLI(4, OpBitcast), h->ret, r, x); return r;
}
static int rl_begin(vec_t *o, uint32_t ret, uint32_t id, uint32_t ft, const uint32_t pt[2], uint32_t plo, uint32_t phi, uint32_t lbl) {
    RE(RLI(5, OpFunction), ret, id, 0, ft, RLI(3, OpFunctionParameter), pt[0], plo, RLI(3, OpFunctionParameter), pt[1], phi, RLI(2, OpLabel), lbl); return 1;
}
static int rl_emit_g1(vec_t *o, uint32_t *nb, const rl_helper *h, const rl_ids *t, uint32_t g) {   // mode 1: the kept entry, else H and the entry it chose
    uint32_t plo = (*nb)++, phi = (*nb)++, l0 = (*nb)++, lf = (*nb)++, lc = (*nb)++, lm = (*nb)++, k[6], b[11], al, ah;
    if (!rl_begin(o, h->ret, g, h->ftype, h->pt, plo, phi, l0)) return 0;
    uint32_t lo = rl_as_u32(o, nb, t, h->pt[0], plo), hi = lo ? rl_as_u32(o, nb, t, h->pt[1], phi) : 0;
    if (!hi) return 0;
    for (int n = 0; n < 6; n++) { k[n] = (*nb)++; RE(RLI(4, OpLoad), t->u32, k[n], t->k[n]); }
    for (int n = 0; n < 11; n++) b[n] = (*nb)++;
    // start <= a: hi > k1 || (hi == k1 && lo >= k0); a < end: hi < k3 || (hi == k3 && lo < k2)
    RE(RLI(5, RL_UGreaterThan), t->t_bool, b[0], hi, k[1], RLI(5, OpIEqual), t->t_bool, b[1], hi, k[1], RLI(5, RL_UGreaterThanEqual), t->t_bool, b[2], lo, k[0],
       RLI(5, RL_LogicalAnd), t->t_bool, b[3], b[1], b[2], RLI(5, RL_LogicalOr), t->t_bool, b[4], b[0], b[3],
       RLI(5, RL_ULessThan), t->t_bool, b[5], hi, k[3], RLI(5, OpIEqual), t->t_bool, b[6], hi, k[3], RLI(5, RL_ULessThan), t->t_bool, b[7], lo, k[2],
       RLI(5, RL_LogicalAnd), t->t_bool, b[8], b[6], b[7], RLI(5, RL_LogicalOr), t->t_bool, b[9], b[5], b[8], RLI(5, RL_LogicalAnd), t->t_bool, b[10], b[4], b[9],
       RLI(3, OpSelectionMerge), lm, 0, RLI(4, OpBranchConditional), b[10], lf, lc, RLI(2, OpLabel), lf);
    if (!rl_add(o, nb, t, lo, hi, k[4], k[5], &al, &ah)) return 0;
    uint32_t v = rl_load(o, nb, h, t, al, ah), r0 = v ? rl_words(o, nb, h, t, v) : 0;
    if (!r0) return 0;
    uint32_t r1 = (*nb)++, i = (*nb)++, i8 = (*nb)++, r = (*nb)++;
    RE(RLI(2, OpBranch), lm, RLI(2, OpLabel), lc, RLI(6, OpFunctionCall), h->ret, r1, h->fn, plo, phi, RLI(4, OpLoad), t->u32, i, h->l, RLI(5, RL_IMul), t->u32, i8, i, t->c[8]);
    for (uint32_t n = 0; n < 6; n++) {   // the entry H chose: table words 8L + n
        uint32_t x = (*nb)++, p = (*nb)++, y = (*nb)++;
        RE(RLI(5, OpIAdd), t->u32, x, i8, t->c[n], RLI(6, OpAccessChain), h->tp, p, h->tb, h->c0, x, RLI(4, OpLoad), t->u32, y, p, RLI(3, OpStore), t->k[n], y);
    }
    RE(RLI(2, OpBranch), lm, RLI(2, OpLabel), lm, RLI(7, OpPhi), h->ret, r, r0, lf, r1, lc, RLI(2, OpReturnValue), r, RLI(1, OpFunctionEnd));
    return 1;
}
// mode 9: straight line, the sink's address (table words 6, 7) + (lo & 0xff0); wide: H's Private words and return value, else the uvec4 itself
static int rl_emit_g9(vec_t *o, uint32_t *nb, const rl_helper *h, const rl_ids *t, uint32_t g, uint32_t ret, uint32_t ft, const uint32_t pt[2], int wide) {
    uint32_t plo = (*nb)++, phi = (*nb)++, l0 = (*nb)++, p6 = (*nb)++, p7 = (*nb)++, sl = (*nb)++, sh = (*nb)++, off = (*nb)++, al, ah;
    if (!rl_begin(o, ret, g, ft, pt, plo, phi, l0)) return 0;
    uint32_t lo = rl_as_u32(o, nb, t, pt[0], plo);
    if (!lo) return 0;
    RE(RLI(6, OpAccessChain), h->tp, p6, h->tb, h->c0, t->c[6], RLI(4, OpLoad), t->u32, sl, p6, RLI(6, OpAccessChain), h->tp, p7, h->tb, h->c0, t->c[7], RLI(4, OpLoad), t->u32, sh, p7,
       RLI(5, RL_BitwiseAnd), t->u32, off, lo, t->c[RLC_FF0]);
    if (!rl_add(o, nb, t, sl, sh, off, 0, &al, &ah)) return 0;
    uint32_t v = rl_load(o, nb, h, t, al, ah), r = v && wide ? rl_words(o, nb, h, t, v) : v;
    if (!r) return 0;
    RE(RLI(2, OpReturnValue), r, RLI(1, OpFunctionEnd));
    return 1;
}
uint32_t *vka_spv_rawload(const uint32_t *w, size_t nw, int mode, size_t *out_nw, int *calls, char *err, size_t errn) {
#undef FAIL
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
#define E(...) do { uint32_t x_[] = {__VA_ARGS__}; if (!put_n(&o, x_, sizeof x_ / 4)) FAIL("out of memory"); } while (0)
    rl_mod m = {w, nw, nw, 0, NULL}; vec_t o = {0}; size_t *fa = NULL, *fe = NULL; uint32_t *redir = NULL, *gv = NULL; rl_helper h = {0}; rl_ids t = {0}; int nh = 0, any = 0;
    *calls = 0; if (errn) err[0] = 0;
    if (mode != 1 && mode != 9) return NULL;
    if (nw < 5 || w[0] != 0x07230203 || nw > UINT32_MAX) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    for (size_t i = 5; i < nw;) {   // the common case first: no physical pointer, so no raw load
        uint32_t len = w[i] >> 16;
        if (!len || i + len > nw) { snprintf(err, errn, "bad instruction at word %zu", i); return NULL; }
        any |= (w[i] & 0xffff) == OpConvertUToPtr; i += len;
    }
    if (!any) return NULL;
    m.bound = w[3];
    if (!(m.at = calloc(m.bound ? m.bound : 1, 4))) FAIL("out of memory");
    // Pass 1: definitions, the types G needs, the entry point, the functions
    uint32_t entry = 0; size_t ep_at = 0, nfn = 0, nf = 0;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, r = 0;
        if (op == OpFunction) { if (m.first_fn == nw) m.first_fn = i; nfn++; }
        if (i < m.first_fn) {
            if (op >= OpTypeVoid && op <= OpTypeForwardPointer && len >= 2) r = w[i + 1];
            else if ((op == OpConstant || op == OpConstantNull || op == OpVariable || op == OpConstantTrue || op == OpConstantFalse || op == OpConstantComposite) && len >= 3) r = w[i + 2];
            if (op == OpTypeBool && len >= 2) t.t_bool = w[i + 1];
            else if (op == OpTypeInt && len >= 4 && !w[i + 3] && w[i + 2] == 32) t.u32 = w[i + 1];
            else if (op == OpTypeInt && len >= 4 && !w[i + 3] && w[i + 2] == 64) t.u64 = w[i + 1];
            else if (op == OpTypeVector && len >= 4 && t.u32 && w[i + 2] == t.u32 && w[i + 3] == 2) t.v2 = w[i + 1];
            else if (op == OpEntryPoint && len >= 3 && !ep_at) { ep_at = i; entry = w[i + 2]; }
        } else if (op == OpLabel && len >= 2) r = w[i + 1];
        else if (!no_result(op) && len >= 3) r = w[i + 2];
        if (r && r < m.bound) m.at[r] = (uint32_t)i;
    }
    if (!nfn || !ep_at) goto none;
    if (!(fa = malloc(nfn * sizeof *fa)) || !(fe = malloc(nfn * sizeof *fe))) FAIL("out of memory");
    for (size_t i = m.first_fn, open = 0; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == OpFunction) { if (open || (w[i] >> 16) < 5 || nf == nfn) FAIL("bad function at word %zu", i); fa[nf] = i; open = 1; }
        else if (op == OpFunctionEnd) { if (!open) FAIL("bad function end at word %zu", i); fe[nf++] = i; open = 0; }
        else if (!open) FAIL("an instruction outside a function at word %zu", i);
    }
    if (nf != nfn) FAIL("a function without its end");
    for (size_t f = 0; f < nf; f++) {
        if (w[fa[f] + 2] == entry) continue;
        rl_helper x; int r = rl_analyse(&m, fa[f], fe[f], &x, err, errn);
        if (r < 0) goto fail;
        if (r && nh++) FAIL("more than one wide raw load helper (%u and %u)", h.fn, x.fn);
        if (r) h = x;
    }
    if (!nh) goto none;
    // Nothing else may change the kept entry's truth: L touched or the table written outside H would make K stale
    int nc = 0;
    for (size_t f = 0; f < nf; f++) {
        if (w[fa[f] + 2] == h.fn) continue;
        for (size_t i = fa[f] + (w[fa[f]] >> 16); i < fe[f]; i += w[i] >> 16) {
            uint32_t op = w[i] & 0xffff, len = w[i] >> 16, p = 0;
            if (rl_uses(w + i, h.l)) FAIL("wide raw load helper %u: its index of the entry chosen last is used outside it", h.fn);
            if (op == OpFunctionCall && len >= 4 && w[i + 3] == h.fn) nc++;
            if ((op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == OpAtomicStore) && len >= 2) p = w[i + 1];
            else if (op > RL_AtomicLoad && op <= RL_AtomicXor && len >= 4) p = w[i + 3];
            for (int c = 0; c < RL_MAXCAST && (rl_op(&m, p) == OpAccessChain || rl_op(&m, p) == OpInBoundsAccessChain || rl_op(&m, p) == OpPtrAccessChain || rl_op(&m, p) == OpCopyObject); c++)
                p = rl_w(&m, p, 3);
            if (p && p == h.tb) FAIL("wide raw load helper %u: the shader writes its pool table", h.fn);
        }
    }
    if (!nc) goto none;
    if (!t.u32) FAIL("no 32-bit unsigned type");
    // New ids: the missing types, the constants, K0..K5 (mode 1), G, and in mode 9 one G9v per function type of the one-word functions
    uint32_t nb = m.bound, mk_bool = t.t_bool ? 0 : nb++, mk_v2 = t.v2 ? 0 : nb++, mk_u64 = t.u64 ? 0 : nb++, g;
    if (mk_bool) t.t_bool = mk_bool; if (mk_v2) t.v2 = mk_v2; if (mk_u64) t.u64 = mk_u64;
    for (int k = 0; k < RLC_N; k++) t.c[k] = nb++;
    if (mode == 1) for (int k = 0; k < 6; k++) t.k[k] = nb++;
    g = nb++;
    if (!(redir = calloc(m.bound, 4)) || !(gv = calloc(nf * 5, 4))) FAIL("out of memory");   // gv: per G9v its id, function type, return type, parameter types
    redir[h.fn] = g; size_t ngv = 0;
    for (size_t f = 0; f < nf && mode == 9; f++) {
        uint32_t fid = w[fa[f] + 2], pt[2], k = 0;
        if (fid == entry || fid == h.fn || fid >= m.bound || !rl_rawv4(&m, fa[f], fe[f], h.vty, pt)) continue;
        while (k < ngv && gv[5 * k + 1] != w[fa[f] + 4]) k++;
        if (k == ngv) { gv[5 * k] = nb++; gv[5 * k + 1] = w[fa[f] + 4]; gv[5 * k + 2] = h.vty; gv[5 * k + 3] = pt[0]; gv[5 * k + 4] = pt[1]; ngv++; }
        redir[fid] = gv[5 * k];
    }
    // Pass 2: copy; the declarations before the first function; K0..K5 in the 1.4 interface; the calls retargeted; then G (and the G9v)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == m.first_fn) {
            static const uint32_t cv[RLC_N] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 0xff0, 0xffffffff};
            if (mk_bool) E(RLI(2, OpTypeBool), mk_bool);
            if (mk_v2) E(RLI(4, OpTypeVector), mk_v2, t.u32, 2);
            if (mk_u64) E(RLI(4, OpTypeInt), mk_u64, 64, 0);
            for (int k = 0; k < RLC_N; k++) E(RLI(4, OpConstant), t.u32, t.c[k], cv[k]);
            for (int k = 0; k < 6 && mode == 1; k++) E(RLI(5, OpVariable), h.lptr, t.k[k], SCPrivate, t.c[k < 2 ? RLC_ONES : 0]);   // an empty entry: start ~0, end 0
        }
        if (i == ep_at && mode == 1 && w[1] >= 0x10400) {   // SPIR-V 1.4: the entry point lists every global variable it uses
            if (!put(&o, RLI(len + 6, OpEntryPoint)) || !put_n(&o, w + i + 1, len - 1) || !put_n(&o, t.k, 6)) FAIL("out of memory");
        } else if (op == OpFunctionCall && len >= 4 && w[i + 3] < m.bound && redir[w[i + 3]]) {
            if (!put_n(&o, w + i, len)) FAIL("out of memory");
            o.w[o.n - len + 3] = redir[w[i + 3]]; (*calls)++;
        } else if (!put_n(&o, w + i, len)) FAIL("out of memory");
        i += len;
    }
    if (mode == 1 ? !rl_emit_g1(&o, &nb, &h, &t, g) : !rl_emit_g9(&o, &nb, &h, &t, g, h.ret, h.ftype, h.pt, 1)) FAIL("out of memory");
    for (size_t k = 0; k < ngv; k++) if (!rl_emit_g9(&o, &nb, &h, &t, gv[5 * k], gv[5 * k + 2], gv[5 * k + 1], gv + 5 * k + 3, 0)) FAIL("out of memory");
    o.w[3] = nb;
    free(m.at); free(fa); free(fe); free(redir); free(gv);
    *out_nw = o.n; return o.w;
none:
    free(m.at); free(fa); free(fe);
    return NULL;
fail:
    free(m.at); free(fa); free(fe); free(redir); free(gv); free(o.w); *calls = 0;
    return NULL;
#undef E
#undef FAIL
}
#undef RE
