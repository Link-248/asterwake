// SPIR-V rewrites, one part: geometry shaders (the primitive they take, writes made once, passthrough, empty output) and the clip position's swizzle
#include "vka_spvpatch_parts.h"
// vka_spv_gs_input: a Maxwell geometry shader's header does not say what primitive it takes (the draw does), so every library module declares triangles, and a pipeline that
// feeds one points or lines is invalid: nothing or garbage is drawn. The module for primitives of n vertices has that input mode and per-vertex input arrays of n. Refused: a
// module that reads a vertex the primitive does not have (the translator's passthrough of three vertices among them), an array type also used for something else
static const uint32_t GS_IN[5][2] = {{19, 1}, {20, 2}, {21, 4}, {22, 3}, {23, 6}};   // ExecutionMode, vertices
int vka_spv_gs_vertices(const uint32_t *w, size_t nw) {
    enum { OpExecutionMode = 16 };
    for (size_t i = 5; i + 2 < nw && w[i] >> 16; i += w[i] >> 16) {
        if ((w[i] & 0xffff) == OpFunction) break;
        if ((w[i] & 0xffff) == OpExecutionMode) for (int k = 0; k < 5; k++) if (w[i + 2] == GS_IN[k][0]) return (int)GS_IN[k][1];
    }
    return 0;
}
// Whether word j of an instruction in a function can name a pointer (logical addressing, SPIR-V 2.16.1). Any other word may equal the input's id by chance: a switch's case, a storage class
static int may_point(uint32_t op, uint32_t j) {
    enum { OpCall = 57, OpLoad = 61, OpStore = 62, OpCopyMemory = 63, OpCopyObject = 83, OpSelect = 169, OpPhi = 245 };
    return op == OpAccessChain || op == OpInBoundsAccessChain || op == OpLoad || op == OpCopyObject ? j == 3 : op == OpStore || op == OpCopyMemory ? j <= 2 :
           op == OpCall ? j >= 4 : op == OpExtInst || op == OpSelect ? j >= 5 : op == OpPhi && j >= 3;
}
// A translated register is a variable. Its largest stored constant that names a vertex, UINT32_MAX when anything else is stored: a predicated move the game never takes
// leaves a constant no primitive has. Just a prediction, as a draw names its own primitive
static uint32_t stored_index(const uint32_t *w, size_t nw, uint32_t id, const uint32_t *cv, const uint8_t *literal, uint8_t mark) {
    uint32_t bound = w[3], var = 0, top = UINT32_MAX; int known = 0;
    for (int pass = 0; pass < 3; pass++) for (size_t i = 5; i + 3 < nw && w[i] >> 16; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff; const uint32_t *x = w + i;
        if (!pass && op == OpLoad && x[2] == id) var = x[3];
        if (pass == 1 && op == OpVariable && x[2] == var) known = x[0] >> 16 == 4;
        if (pass != 2 || op != OpStore || x[1] != var) continue;
        if (!known || x[2] >= bound || !(literal[x[2]] & mark)) return UINT32_MAX;
        if (cv[x[2]] < 6 && (top == UINT32_MAX || cv[x[2]] > top)) top = cv[x[2]];
    }
    return top;
}
// With least, inspect only: the smallest primitive every read fits, none where an index is computed (stored_index) or an array's length unknown. A draw is rewritten in both cases: its game picked the primitive
static uint32_t *gs_input(int *least, const uint32_t *w, size_t nw, uint32_t n, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    enum { OpExecutionMode = 16, OpTypeArray = 28, OpConst = 43, OpConstNull = 46, IsArray = 1, IsInput = 2, IsOther = 4, IsVar = 8, Literal = 16, Unknown = 32 };
    int body = 0; uint32_t minimum = 1;
    vec_t o = {0}; uint32_t *cv = NULL, *ty = NULL; uint8_t *f = NULL; uint32_t have = (uint32_t)vka_spv_gs_vertices(w, nw), mode = 0, u32 = 0, len_id = 0;
    for (int k = 0; k < 5; k++) if (GS_IN[k][1] == n) mode = GS_IN[k][0];
    if (nw < 6 || w[0] != 0x07230203 || w[nw - 1] != (1u << 16 | 56) || !w[3] || w[3] > 1u << 22) FAIL("bad geometry module");
    if (!have || (!least && !mode)) FAIL("no input primitive of %u vertices", n);
    uint32_t bound = w[3]; cv = calloc(bound, 4); ty = calloc(bound, 4); f = calloc(bound, 1); if (!cv || !ty || !f) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {   // the arrays behind Input pointers, and what else uses them; ty: an array's length id, a pointer's pointee, a variable's array
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *x = w + i;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if ((op == OpTypeInt || op == OpVariable) && len < 4) FAIL("short instruction");
        if (op == OpExecutionMode && len < 3) FAIL("short execution mode");
        int ids = op == OpTypeInt ? 1 : op == OpConst || op == OpConstNull || op == OpVariable ? 2 : op == OpTypeArray ? 3 : 0;   // (leading operands that are ids indexed below)
        for (int k = 1; k <= ids; k++) if ((uint32_t)k >= len || x[k] >= bound) FAIL("bad id");
        if (op == OpTypePointer && (len < 4 || x[1] >= bound)) FAIL("bad id");
        if (op == OpTypeInt && x[2] == 32 && !x[3]) u32 = x[1];
        else if (op == OpConst && len == 4) { cv[x[2]] = x[3]; f[x[2]] = Literal; }
        else if (op == OpConstNull) f[x[2]] = Literal;
        else if (op == OpTypeArray) f[x[1]] = cv[x[3]] == have ? IsArray : Unknown;
        else if (op == OpTypePointer && x[3] < bound) { ty[x[1]] = x[3]; f[x[3]] |= x[2] == SCInput ? IsInput : IsOther; }
        else if (op == OpVariable && x[3] == SCInput) {
            if (least && f[ty[x[1]]] & Unknown) FAIL("unknown input array length");
            if (f[ty[x[1]]] & IsArray) f[x[2]] |= IsVar;
        } else if (op == OpFunction) body = 1;
        // Any other use of the array pointer (copy, call, whole load) or a nonliteral first index
        // could select any vertex. Later indices address members within that vertex.
        if (body) for (uint32_t j = 1; j < len; j++) if (may_point(op, j) && x[j] < bound && (f[x[j]] & IsVar)) {
            int chain = (op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5 && x[4] < bound, literal = chain && f[x[4]] & Literal;
            if (!literal && !least) continue;
            uint32_t v = literal ? cv[x[4]] : chain ? stored_index(w, nw, x[4], cv, f, Literal) : UINT32_MAX;
            if (v == UINT32_MAX && !literal) FAIL("unknown geometry input index");
            if (v >= (least ? 6 : n)) FAIL("it reads vertex %u of a primitive of %u", v, n);
            if (minimum <= v) minimum = v + 1;
        }
        i += len;
    }
    for (uint32_t v = 0; v < bound; v++) if (f[v] & IsArray && f[v] & IsInput && f[v] & IsOther) FAIL("an input array type with other uses");
    if (!body || !u32) FAIL("missing function or uint type");
    if (least) { *least = (int)(minimum == 5 ? 6 : minimum); goto fail; }
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, at = 0, to = 0;
        if (op == OpExecutionMode) for (int k = 0; k < 5; k++) if (w[i + 2] == GS_IN[k][0]) { at = 2; to = mode; }
        if (op == OpTypeArray && (f[w[i + 1]] & (IsArray | IsInput)) == (IsArray | IsInput)) {
            if (!len_id) { len_id = bound; uint32_t x[4] = {4u << 16 | OpConst, u32, len_id, n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            at = 3; to = len_id;
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        if (at) o.w[o.n - len + at] = to;
    }
    o.w[3] = bound + 1; free(cv); free(ty); free(f); *out_nw = o.n; return o.w;
fail:
    free(cv); free(ty); free(f); free(o.w); return NULL;
#undef FAIL
}
int vka_spv_gs_min(const uint32_t *w, size_t nw) {
    int least = 0;
    gs_input(&least, w, nw, 0, NULL, NULL, 0);
    return least;
}
uint32_t *vka_spv_gs_input(const uint32_t *w, size_t nw, uint32_t n, size_t *out_nw, char *err, size_t errn) {
    return gs_input(NULL, w, nw, n, out_nw, err, errn);
}
// One pass of the rewrite, run twice: the first records in rec where each split block of the input ends, the second gives that to the phis (last) that name such a block
// as their parent (the new ids are the same in both passes)
static int claim_pass(const uint32_t *w, size_t nw, uint32_t binding, const uint32_t *last, uint32_t *rec, vec_t *o, int *found, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t bound = w[3], nb = bound;
    uint32_t *psc = calloc(bound, 4), *ty = calloc(bound, 4);   // psc[pointer type]: storage class + 1; ty[id]: the type of a pointer-valued id
    if (!psc || !ty) FAIL("out of memory");
    uint32_t t_bool = 0, t_u32 = 0, t_i32 = 0, p_in_i32 = 0, p_priv_bool = 0, p_uni_u32 = 0, main_fn = 0, prim_var = 0;
    size_t first_fn = nw, first_annot = nw, ep_at = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if ((op == OpTypePointer || op == OpTypeForwardPointer) && len >= 3 && w[i + 1] < bound) psc[w[i + 1]] = w[i + 2] + 1;
        if (op == OpTypePointer && len >= 4) {
            if (w[i + 2] == SCInput && w[i + 3] && w[i + 3] == t_i32) p_in_i32 = w[i + 1];
            if (w[i + 2] == SCPrivate && w[i + 3] && w[i + 3] == t_bool) p_priv_bool = w[i + 1];
            if (w[i + 2] == SCUniform && w[i + 3] && w[i + 3] == t_u32) p_uni_u32 = w[i + 1];
        }
        else if ((op == OpVariable || op == OpAccessChain || op == OpInBoundsAccessChain || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain || op == OpConvertUToPtr ||
                  op == OpBitcast || op == OpCopyObject || op == OpImageTexelPointer || op == OpFunctionParameter) && len >= 3 && w[i + 2] < bound) ty[w[i + 2]] = w[i + 1];
        if (op == OpTypeBool) t_bool = w[i + 1];
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3]) t_i32 = w[i + 1]; else t_u32 = w[i + 1]; }
        else if (op == OpEntryPoint && len >= 3) { if (main_fn) FAIL("more than one entry point"); main_fn = w[i + 2]; ep_at = i; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIPrimitiveId) prim_var = w[i + 1];
        else if (op == OpExecutionMode && len >= 4 && w[i + 2] == 0 && w[i + 3] > 1) FAIL("%u invocations a primitive: they would share its claim", w[i + 3]);   // Invocations
        if (is_annot(op) && first_annot == nw) first_annot = i;
        if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    if (!main_fn || first_fn == nw || !t_u32) FAIL("no entry point, function or 32-bit unsigned type");
    if (first_annot > first_fn) first_annot = first_fn;
    if (prim_var && (!p_in_i32 || ty[prim_var] != p_in_i32)) FAIL("a PrimitiveId input that is not a 32-bit int");
    // New ids: types missing, the claim buffer's types and variable, the constants, the guard variable
    uint32_t mk_bool = t_bool ? 0 : nb++, mk_i32 = t_i32 ? 0 : nb++; if (!t_bool) t_bool = mk_bool; if (!t_i32) t_i32 = mk_i32;
    uint32_t mk_pin = p_in_i32 && !mk_i32 ? 0 : nb++, mk_ppb = p_priv_bool && !mk_bool ? 0 : nb++, mk_pu = p_uni_u32 ? 0 : nb++;
    if (mk_pin) p_in_i32 = mk_pin; if (mk_ppb) p_priv_bool = mk_ppb; if (mk_pu) p_uni_u32 = mk_pu;
    uint32_t mk_prim = prim_var ? 0 : nb++; if (!prim_var) prim_var = mk_prim;
    uint32_t rta = nb++, st = nb++, pst = nb++, cvar = nb++, c0 = nb++, c1 = nb++, gvar = nb++;
    if (!put_n(o, w, 5)) FAIL("out of memory");
    uint32_t cur = 0, cur_orig = 0; int in_fn = 0, in_main_entry = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == ep_at && !mk_prim) { if (!put_n(o, in, len)) FAIL("out of memory"); i += len; continue; }
        if (i == ep_at) {   // the PrimitiveId input joins the interface
            if (!put(o, (len + 1) << 16 | OpEntryPoint) || !put_n(o, in + 1, len - 1) || !put(o, prim_var)) FAIL("out of memory");
            i += len; continue;
        }
        if (i == first_annot) {
            uint32_t x[] = {4u << 16 | OpDecorate, rta, DecArrayStride, 4, 3u << 16 | OpDecorate, st, DecBufferBlock, 5u << 16 | OpMemberDecorate, st, 0, DecOffset, 0,
                            4u << 16 | OpDecorate, cvar, DecDescriptorSet, 0, 4u << 16 | OpDecorate, cvar, DecBinding, binding};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            if (mk_prim) { uint32_t y[] = {4u << 16 | OpDecorate, mk_prim, DecBuiltIn, BIPrimitiveId}; if (!put_n(o, y, 4)) FAIL("out of memory"); }
        }
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(o, x, 2)) FAIL("out of memory"); }
            if (mk_i32) { uint32_t x[] = {4u << 16 | OpTypeInt, mk_i32, 32, 1}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_pin) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pin, SCInput, t_i32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_ppb) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_ppb, SCPrivate, t_bool}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_pu) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pu, SCUniform, t_u32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_prim) { uint32_t x[] = {4u << 16 | OpVariable, p_in_i32, mk_prim, SCInput}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {3u << 16 | OpTypeRuntimeArray, rta, t_u32, 3u << 16 | OpTypeStruct, st, rta, 4u << 16 | OpTypePointer, pst, SCUniform, st,
                            4u << 16 | OpVariable, pst, cvar, SCUniform, 4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1,
                            4u << 16 | OpVariable, p_priv_bool, gvar, SCPrivate};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (op == OpFunction) { in_fn = 1; in_main_entry = w[i + 2] == main_fn ? 1 : 0; }
        else if (op == OpFunctionEnd) in_fn = 0;
        if (op == OpLabel) { cur = cur_orig = w[i + 1]; if (!put_n(o, in, len)) FAIL("out of memory"); i += len; continue; }
        if (in_main_entry == 1 && op != OpVariable && cur) {   // the claim, after the entry block's variables
            uint32_t pid = nb++, ptr = nb++, old = nb++, first = nb++;
            uint32_t x[] = {4u << 16 | OpLoad, t_i32, pid, prim_var, 6u << 16 | OpAccessChain, p_uni_u32, ptr, cvar, c0, pid,
                            7u << 16 | OpAtomicExchange, t_u32, old, ptr, c1, c0, c1, 5u << 16 | OpIEqual, t_bool, first, old, c0, 3u << 16 | OpStore, gvar, first};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            in_main_entry = 2;
        }
        if (op == OpPhi && last) {   // a parent block that was split ends in its last piece
            if (!put_n(o, in, 3)) FAIL("out of memory");
            for (uint32_t k = 3; k + 1 < len; k += 2) { uint32_t par = in[k + 1]; if (!put(o, in[k]) || !put(o, par < bound && last[par] ? last[par] : par)) FAIL("out of memory"); }
            i += len; continue;
        }
        #define SC(id) ((id) < bound && ty[id] < bound && psc[ty[id]] ? psc[ty[id]] - 1 : 0u)
        int drop = 0, atomic = 0;
        if (in_fn && (op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == OpAtomicStore) && len >= 2 && sc_mem(SC(in[1]))) drop = 1;
        else if (in_fn && op == OpImageWrite) drop = 1;
        else if (in_fn && ((op >= OpAtomicExchange && op <= OpAtomicXor) || op == OpAtomicFMinEXT || op == OpAtomicFMaxEXT || op == OpAtomicFAddEXT) && len >= 4 && sc_mem(SC(in[3]))) atomic = 1;
        if (drop || atomic) {
            (*found)++;
            for (size_t j = i; j < nw;) { uint32_t oj = w[j] & 0xffff; if (oj == OpLoopMerge) FAIL("a memory write in a loop header block"); if (is_term(oj)) break; j += w[j] >> 16; }
            uint32_t g = nb++, a = nb++, l = nb++, fb = 0;
            if (atomic) {
                uint32_t sc = SC(in[3]);
                if ((op == OpAtomicCompareExchange || op == OpAtomicCompareExchangeWeak) && len >= 9) fb = in[8];
                else { fb = nb++;
                    if (sc == SCImage) { uint32_t x[] = {3u << 16 | OpUndef, in[1], fb}; if (!put_n(o, x, 3)) FAIL("out of memory"); }
                    else if (sc == SCPhysicalStorageBuffer) { uint32_t x[] = {6u << 16 | OpLoad, in[1], fb, in[3], 2, 4}; if (!put_n(o, x, 6)) FAIL("out of memory"); }   // Aligned 4
                    else { uint32_t x[] = {4u << 16 | OpLoad, in[1], fb, in[3]}; if (!put_n(o, x, 4)) FAIL("out of memory"); } }
            }
            uint32_t x[] = {4u << 16 | OpLoad, t_bool, g, gvar, 3u << 16 | OpSelectionMerge, l, 0, 4u << 16 | OpBranchConditional, g, a, l, 2u << 16 | OpLabel, a};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            if (atomic) { uint32_t r = in[2]; if (!put(o, in[0]) || !put(o, in[1]) || !put(o, nb) || !put_n(o, in + 3, len - 3)) FAIL("out of memory");
                uint32_t ra = nb++, y[] = {2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l, 7u << 16 | OpPhi, in[1], r, ra, a, fb, cur};
                if (!put_n(o, y, sizeof y / 4)) FAIL("out of memory"); }
            else { if (!put_n(o, in, len)) FAIL("out of memory"); uint32_t y[] = {2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l}; if (!put_n(o, y, 4)) FAIL("out of memory"); }
            cur = l; if (rec && cur_orig < bound) rec[cur_orig] = l;
            i += len; continue;
        }
        #undef SC
        if (!put_n(o, in, len)) FAIL("out of memory");
        i += len;
    }
    o->w[3] = nb;
    free(psc); free(ty);
    return 0;
fail:
    free(psc); free(ty);
    return -1;
#undef FAIL
}
// vka_spv_gs_claim: a geometry shader that writes memory, made to write it once per primitive. The Adreno 840 runs a geometry shader several times for each primitive (three
// times for a triangle in and three vertices out, counted with an atomic add per gl_PrimitiveIDIn), each run executing the whole body: whatever the shader writes to memory
// is written that many times. Donkey Kong Bananza's terrain culling shader 5d537f7630ec3671 added each surviving triangle 3 times to its chunk's indirect draw record and wrote
// its indices 3 times, past the chunk's index buffer into the next chunk's: black holes in the cave walls. Vulkan says nothing of how many times a geometry shader runs, so the
// module claims its primitive first: one word per primitive in a storage buffer the replay binds at set 0 binding `binding` (gs_binding, zeroed for each draw), set by an atomic exchange
// at gl_PrimitiveIDIn; only the run that finds it 0 writes memory. Every store and copy into Uniform / StorageBuffer / PhysicalStorageBuffer / Image memory, image write and
// atomic is put under that condition (its block split around it); the other runs see an atomic's result as the memory's value (a compare-exchange its comparator, so a
// compare-exchange loop ends). What the shader emits is left alone: every run emits as before. Returns the count of memory writes (0: nothing to do, *out NULL), -1 with err
// on failure; with out and a count above 0, the rewritten module (malloc'd, *out_nw words)
int vka_spv_gs_claim(const uint32_t *w, size_t nw, uint32_t binding, uint32_t **out, size_t *out_nw, char *err, size_t errn) {
    if (out) *out = NULL;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return -1; }
    uint32_t *rec = calloc(w[3], 4); vec_t o = {0}; int found = 0;
    if (!rec) { snprintf(err, errn, "out of memory"); return -1; }
    if (claim_pass(w, nw, binding, NULL, rec, &o, &found, err, errn)) { free(rec); free(o.w); return -1; }
    if (found && out) {
        free(o.w); o = (vec_t){0}; int f2 = 0;
        if (claim_pass(w, nw, binding, rec, NULL, &o, &f2, err, errn)) { free(rec); free(o.w); return -1; }
        *out = o.w; *out_nw = o.n; o.w = NULL;
    }
    free(rec); free(o.w);
    return found;
}
int smod_open(spvmod_t *m, const uint32_t *w, size_t n) {
    memset(m, 0, sizeof *m); m->w = w; m->n = n;
    if (n < 5 || w[0] != 0x07230203) return 0;
    m->bound = w[3];
    if (!(m->op = calloc(m->bound, 4)) || !(m->a1 = calloc(m->bound, 4)) || !(m->a2 = calloc(m->bound, 4)) || !(m->a3 = calloc(m->bound, 4))) return 0;
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) return 0;
        if (op == OpFunction) break;
        // a type: its operands after the result; a variable or constant: its type, then the operands after the result (storage class; value)
        uint32_t r = 0, a[3] = {0};
        if (len >= 2 && (op == OpTypeFloat || op == OpTypeInt || op == OpTypeVector || op == OpTypePointer || op == OpTypeArrayL || op == OpTypeStruct)) {
            r = w[i + 1]; for (int k = 0; k < 3; k++) a[k] = 2u + k < len ? w[i + 2 + k] : 0; }
        else if ((op == OpVariable || op == OpConstant) && len >= 4) { r = w[i + 2]; a[0] = w[i + 1]; a[1] = w[i + 3]; a[2] = len > 4 ? w[i + 4] : 0; }
        if (r && r < m->bound) { m->op[r] = op; m->a1[r] = a[0]; m->a2[r] = a[1]; m->a3[r] = a[2]; }
        i += len;
    }
    return 1;
}
// A type's signature: kind (1 float, 2 int, 3 uint, all 32-bit) << 4 | components; 0 = not a 32-bit scalar or vector
static uint32_t smod_sig(const spvmod_t *m, uint32_t t) {
    if (t >= m->bound) return 0;
    uint32_t n = 1;
    if (m->op[t] == OpTypeVector) { n = m->a2[t]; t = m->a1[t]; if (t >= m->bound || n < 2 || n > 4) return 0; }
    if (m->op[t] == OpTypeFloat && m->a1[t] == 32) return 1u << 4 | n;
    if (m->op[t] == OpTypeInt && m->a1[t] == 32) return (m->a2[t] ? 2u : 3u) << 4 | n;
    return 0;
}
void vka_spv_vin_arrays(const uint32_t *w, size_t nw, uint32_t *mask, uint64_t *types, uint32_t *outputs) {
    spvmod_t m;
    uint32_t out = 0;
    *outputs = ~0u;
    if (nw < 5 || w[3] > 0x3fffff) return;   // SPIR-V ID bound limit
    if (!smod_open(&m, w, nw)) { smod_close(&m); return; }
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction) break;
        if (op != OpDecorate || len != 4 || w[i + 2] != DecLocation) continue;
        uint32_t var = w[i + 1], loc = w[i + 3];
        if (var >= m.bound || loc >= 32 || m.op[var] != OpVariable) continue;
        int output = m.a2[var] == SCOutput;
        if (!output && m.a2[var] != SCInput) continue;
        uint32_t ptr = m.a1[var];
        if (ptr >= m.bound || m.op[ptr] != OpTypePointer) { if (output) out = ~0u; continue; }
        uint32_t type = m.a2[ptr];
        if (!output && (type >= m.bound || m.op[type] != OpTypeArrayL)) continue;

        uint32_t count = 1;
        for (unsigned depth = 0; type < m.bound && m.op[type] == OpTypeArrayL; depth++) {
            uint32_t length = m.a2[type];
            if (depth == 32 || length >= m.bound || m.op[length] != OpConstant) break;
            uint32_t n = m.a2[length];
            if (!n || n > (32 - loc) / count) break;
            count *= n;
            type = m.a1[type];
        }
        uint32_t sig = smod_sig(&m, type);
        if (output) {
            if (!sig) out = ~0u;
            else for (uint32_t l = loc; l < loc + count; l++) out |= 1u << l;
            continue;
        }
        if (!sig) continue;
        uint64_t kind = (sig >> 4) - 1;   // packed classes are float = 0, sint = 1, uint = 2
        for (uint32_t l = loc; l < loc + count; l++) {
            *mask |= 1u << l;
            *types = (*types & ~(3ull << (2 * l))) | (kind << (2 * l));
        }
    }
    *outputs = out;
    smod_close(&m);
}
// The user Input or Output variables (sc) by Location: sig[loc] their type's signature (0 none, 0xff a location whose variable has another type or a Component)
static void smod_io(const spvmod_t *m, uint32_t sc, uint8_t sig[32]) {
    memset(sig, 0, 32);
    uint8_t *comp = calloc(m->bound, 1); uint32_t *loc = malloc(m->bound * 4); if (!comp || !loc) { free(comp); free(loc); return; }
    for (uint32_t i = 0; i < m->bound; i++) loc[i] = ~0u;
    for (size_t i = 5; i < m->n;) {
        uint32_t op = m->w[i] & 0xffff, len = m->w[i] >> 16;
        if (op == OpFunction) break;
        if (op == OpDecorate && len >= 4 && m->w[i + 1] < m->bound) { if (m->w[i + 2] == DecLocation) loc[m->w[i + 1]] = m->w[i + 3]; else if (m->w[i + 2] == DecComponentL) comp[m->w[i + 1]] = 1; }
        i += len;
    }
    for (uint32_t v = 0; v < m->bound; v++) {
        if (m->op[v] != OpVariable || m->a2[v] != sc || loc[v] >= 32) continue;
        uint32_t pt = m->a1[v], s = pt < m->bound && m->op[pt] == OpTypePointer ? smod_sig(m, m->a2[pt]) : 0;
        sig[loc[v]] = comp[v] || !s ? 0xff : (uint8_t)s;
    }
    free(comp); free(loc);
}
// vka_spv_gs_link: the pixel shader's inputs a geometry shader does not write. A passthrough geometry shader (SPH word 0 bit 24) hands the rasterizer its input primitive
// with every vertex attribute as the vertex shader wrote it; the device has no SPV_NV_geometry_shader_passthrough, so the translator emits the vertices itself
// (EmitterContext gs_passthrough false) and copies the attributes the next stage reads, which it learns only from a linked pixel shader (AttributeUsage.PassthroughAttributes,
// set by TranslatorContext.SetNextStage). The library translates each shader alone, so those copies are missing: DKB's terrain culling geometry shader 5d537f7630ec3671
// writes only gl_Position while the ground's pixel shader 7f7781d3621f0ce6 reads location 19. Turnip links that (the input reads undefined values); Qualcomm's Adreno
// driver (build 718a07726a) refuses the whole pipeline with VK_ERROR_UNKNOWN (-13), so the breakable ground was never drawn. Here, at pipeline time, where the three modules
// are known: each scalar or vector pixel input (32-bit float, int or uint) at a location the geometry shader has no output for gets an output, written before every
// OpEmitVertex from the vertex shader's output at that location for the vertex being emitted (the gl_in index of that vertex's position read, as the translator writes it
// right before; else vertex 0), or a null value when the vertex shader does not write that location either (undefined on the hardware too). *copied / *nulled: the locations.
// NULL with err empty: nothing to add
uint32_t *vka_spv_gs_link(const uint32_t *gw, size_t gn, const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t *copied, uint32_t *nulled, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    spvmod_t G, Vm, F; vec_t o = {0}, decl = {0}, annot = {0}; uint8_t *isconst = NULL;   // isconst: 2 a Position block, then 1 an integer constant
    *copied = *nulled = 0; err[0] = 0;
    int okg = smod_open(&G, gw, gn), okv = smod_open(&Vm, vw, vn), okf = smod_open(&F, fw, fn);
    if (!okg || !okv || !okf) FAIL("not SPIR-V (%s)", !okg ? "geometry" : !okv ? "vertex" : "pixel");
    uint8_t fin[32], vout[32], gout[32]; smod_io(&F, SCInput, fin); smod_io(&Vm, SCOutput, vout); smod_io(&G, SCOutput, gout);
    uint32_t need = 0;
    for (int l = 0; l < 32; l++) if (fin[l] && fin[l] != 0xff && !gout[l]) need |= 1u << l;
    if (!need) goto none;
    // gl_in: the Input array of a block whose member 0 is BuiltIn Position; its length; constant ids (indexes taken from its access chains)
    uint32_t glin = 0, nvert = 0, ep_at = 0, first_fn = 0, first_annot = 0;
    if (!(isconst = calloc(G.bound, 1))) FAIL("out of memory");   // first: the blocks with a Position member 0 (gl_PerVertex in and out), then the integer constants
    for (size_t i = 5; i < gn;) {
        uint32_t op = gw[i] & 0xffff, len = gw[i] >> 16;
        if (op == OpFunction) { first_fn = (uint32_t)i; break; }
        if (op == OpEntryPoint) ep_at = (uint32_t)i;
        if (is_annot(op) && !first_annot) first_annot = (uint32_t)i;
        if (op == OpMemberDecorateL && len >= 5 && gw[i + 2] == 0 && gw[i + 3] == DecBuiltIn && gw[i + 4] == BIPositionL && gw[i + 1] < G.bound) isconst[gw[i + 1]] = 2;
        i += len;
    }
    if (!first_fn || !ep_at || !first_annot) FAIL("no function, entry point or decoration");
    for (uint32_t v = 0; v < G.bound; v++) {
        if (G.op[v] != OpVariable || G.a2[v] != SCInput) continue;
        uint32_t pt = G.a1[v], at = pt < G.bound ? G.a2[pt] : 0;
        if (at < G.bound && G.op[at] == OpTypeArrayL && G.a1[at] < G.bound && isconst[G.a1[at]] == 2 && G.a2[at] < G.bound && G.op[G.a2[at]] == OpConstant) { glin = v; nvert = G.a2[G.a2[at]]; }
    }
    if (!glin || !nvert || nvert > 6) FAIL("no gl_in array");
    for (uint32_t v = 0; v < G.bound; v++) isconst[v] = G.op[v] == OpConstant && G.a1[v] < G.bound && G.op[G.a1[v]] == OpTypeInt;
    // Types: reused when the module has them (a second declaration of a scalar, vector or pointer type is invalid), else declared before the first function
    uint32_t nb = G.bound;
    #define FIND(cond) ({ uint32_t _r = 0; for (uint32_t _t = 1; _t < G.bound && !_r; _t++) if (cond) _r = _t; _r; })
    uint32_t sc_t[4] = {0}, vec_t_[4][5] = {{0}};
    uint32_t mkp_sc[64], mkp_pt[64], mkp_id[64]; int nmkp = 0;   // pointer types made here
    uint32_t outv[32] = {0}, inv[32] = {0}, pin[32] = {0}, nul[32] = {0}, ty[32] = {0};
    for (int l = 0; l < 32; l++) if (need >> l & 1) {
        uint32_t s = fin[l], k = s >> 4, n = s & 15;
        if (!sc_t[k]) {
            sc_t[k] = k == 1 ? FIND(G.op[_t] == OpTypeFloat && G.a1[_t] == 32) : FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == (k == 2));
            if (!sc_t[k]) { sc_t[k] = nb++; uint32_t x[4] = {(k == 1 ? 3u : 4u) << 16 | (k == 1 ? OpTypeFloat : OpTypeInt), sc_t[k], 32, k == 2}; if (!put_n(&decl, x, k == 1 ? 3 : 4)) FAIL("out of memory"); }
        }
        uint32_t t = sc_t[k];
        if (n > 1) {
            if (!vec_t_[k][n]) { vec_t_[k][n] = FIND(G.op[_t] == OpTypeVector && G.a1[_t] == sc_t[k] && G.a2[_t] == n);
                                 if (!vec_t_[k][n]) { vec_t_[k][n] = nb++; uint32_t x[4] = {4u << 16 | OpTypeVector, vec_t_[k][n], sc_t[k], n}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } }
            t = vec_t_[k][n];
        }
        ty[l] = t;
        for (int pass = 0; pass < 2; pass++) {   // the Output pointer, then (a copy) the Input pointer to the same type
            uint32_t sc = pass ? SCInput : SCOutput;
            if (pass && vout[l] != s) break;
            uint32_t p = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == sc && G.a2[_t] == t);
            for (int q = 0; q < nmkp && !p; q++) if (mkp_sc[q] == sc && mkp_pt[q] == t) p = mkp_id[q];
            if (!p) { if (nmkp == 64) FAIL("too many types"); p = nb++; mkp_sc[nmkp] = sc; mkp_pt[nmkp] = t; mkp_id[nmkp++] = p; uint32_t x[4] = {4u << 16 | OpTypePointer, p, sc, t}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
            if (!pass) { outv[l] = nb++; uint32_t x[4] = {4u << 16 | OpVariable, p, outv[l], SCOutput}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
            else pin[l] = p;
        }
        uint32_t d[4] = {4u << 16 | OpDecorate, outv[l], DecLocation, (uint32_t)l}; if (!put_n(&annot, d, 4)) FAIL("out of memory");
        if (pin[l]) {   // uint length, the array type, its Input pointer, the variable
            uint32_t u = FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == 0);
            if (!u) { if (!sc_t[3]) { sc_t[3] = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, sc_t[3], 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } u = sc_t[3]; }
            uint32_t len_c = nb++, arr = nb++, parr = nb++; inv[l] = nb++;
            uint32_t x[] = {4u << 16 | OpConstant, u, len_c, nvert, 4u << 16 | OpTypeArrayL, arr, t, len_c, 4u << 16 | OpTypePointer, parr, SCInput, arr, 4u << 16 | OpVariable, parr, inv[l], SCInput};
            if (!put_n(&decl, x, sizeof x / 4)) FAIL("out of memory");
            uint32_t y[4] = {4u << 16 | OpDecorate, inv[l], DecLocation, (uint32_t)l}; if (!put_n(&annot, y, 4)) FAIL("out of memory");
            *copied |= 1u << l;
        } else { nul[l] = nb++; uint32_t x[3] = {3u << 16 | OpConstantNullL, t, nul[l]}; if (!put_n(&decl, x, 3)) FAIL("out of memory"); *nulled |= 1u << l; }
    }
    #undef FIND
    uint32_t zero = 0;   // vertex 0 when no gl_in read names the vertex: a uint constant
    { uint32_t u = sc_t[3]; if (!u) for (uint32_t t = 1; t < G.bound && !u; t++) if (G.op[t] == OpTypeInt && G.a1[t] == 32 && G.a2[t] == 0) u = t;
      if (!u) { u = sc_t[3] = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, u, 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
      zero = nb++; uint32_t x[4] = {4u << 16 | OpConstant, u, zero, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    // Copy: annotations before the first one, declarations before the first function, the entry point's interface grown, the copies before each vertex emitted
    if (!put_n(&o, gw, 5)) FAIL("out of memory");
    uint32_t vtx = zero;
    for (size_t i = 5; i < gn;) {
        uint32_t op = gw[i] & 0xffff, len = gw[i] >> 16; const uint32_t *in = gw + i;
        if (i == first_annot && !put_n(&o, annot.w, annot.n)) FAIL("out of memory");
        if (i == first_fn && !put_n(&o, decl.w, decl.n)) FAIL("out of memory");
        if (i == ep_at) {
            size_t at = o.n; if (!put_n(&o, in, len)) FAIL("out of memory");
            for (int l = 0; l < 32; l++) { if (outv[l] && !put(&o, outv[l])) FAIL("out of memory"); if (inv[l] && !put(&o, inv[l])) FAIL("out of memory"); }
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint; i += len; continue;
        }
        if (op == OpFunction) vtx = zero;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5 && gw[i + 3] == glin && gw[i + 4] < G.bound && isconst[gw[i + 4]]) vtx = gw[i + 4];
        if (op == OpEmitVertexL || op == OpEmitStreamVertexL)
            for (int l = 0; l < 32; l++) {
                if (!outv[l]) continue;
                uint32_t val = nul[l];
                if (inv[l]) { uint32_t p = nb++; val = nb++; uint32_t x[] = {5u << 16 | OpAccessChain, pin[l], p, inv[l], vtx, 4u << 16 | OpLoad, ty[l], val, p}; if (!put_n(&o, x, 9)) FAIL("out of memory"); }
                uint32_t s[3] = {3u << 16 | OpStore, outv[l], val}; if (!put_n(&o, s, 3)) FAIL("out of memory");
            }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    smod_close(&G); smod_close(&Vm); smod_close(&F); free(decl.w); free(annot.w); free(isconst);
    *out_nw = o.n; return o.w;
none:
fail:
    smod_close(&G); smod_close(&Vm); smod_close(&F); free(decl.w); free(annot.w); free(isconst); free(o.w);
    *copied = *nulled = 0;
    return NULL;
#undef FAIL
}

// vka_spv_gs_fill: a geometry shader that may end without emitting anything is made to emit one degenerate primitive instead (its vertices all at (0, 0, 0, -1), outside
// the clip volume), so every input primitive has the same output count. Adreno renders in tiles: a binning pass runs the vertex and geometry stages to sort the primitives
// into screen tiles, and the rendering pass runs them again. A geometry shader that decides by a float test whether to emit (Donkey Kong Bananza's terrain culling
// shader 5d537f7630ec3671 emits only front-facing, on-screen triangles that cover a pixel) can decide differently in the two passes for a triangle on the edge; with the
// camera inside the ground there are many, and Qualcomm's driver then draws stray triangles and stops the GPU for good (kgsl "possible gpu syncpoint deadlock", a fence never
// reached). The same shader emitting every triangle, or deciding by an exact test, does not; with a degenerate primitive in place of none it does not either (2026-11-08,
// Odin 2 Portal, Adreno 740). Taken: one Geometry entry point, a strip or point output whose OutputVertices holds one primitive, every OpEmitVertex / OpEndPrimitive in the
// entry function (no streams), gl_Position as member 0 of an Output block or a BuiltIn Position Output variable, a vec4 of 32-bit floats. A Private flag cleared at the
// start of the entry function and set after each OpEmitVertex; before each OpReturn of the entry function, when it is still clear, the degenerate primitive is emitted
// (the other outputs as they are: the primitive covers nothing). NULL with err empty: nothing to do (not such a shader); with err: not rewritten
uint32_t *vka_spv_gs_fill(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    enum { ModeOutputVertices = 26, ModeOutputPoints = 27, ModeOutputLineStrip = 28, ModeOutputTriangleStrip = 29, ExecGeometry = 3,
           OpEndPrimitiveF = 219, OpEndStreamPrimitiveF = 221, OpLineF = 8, OpNoLineF = 317 };
    spvmod_t G; vec_t o = {0}, decl = {0}; uint8_t *posblk = NULL;
    err[0] = 0;
    if (!smod_open(&G, w, nw)) FAIL("not SPIR-V");
    uint32_t ep = 0, ep_at = 0, neps = 0, nv = 0, maxv = 0, first_fn = 0, t_bool = 0, posvar_direct = 0;
    if (!(posblk = calloc(G.bound, 1))) FAIL("out of memory");   // 1: a struct whose member 0 is BuiltIn Position; 2: a variable decorated BuiltIn Position
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction) { first_fn = (uint32_t)i; break; }
        if (op == OpEntryPoint && len >= 3) { neps++; if (w[i + 1] == ExecGeometry) { ep = w[i + 2]; ep_at = (uint32_t)i; } }
        if (op == OpExecutionMode && len >= 3 && w[i + 1] == ep) {
            uint32_t m = w[i + 2];
            if (m == ModeOutputVertices && len >= 4) maxv = w[i + 3];
            else if (m == ModeOutputPoints) nv = 1; else if (m == ModeOutputLineStrip) nv = 2; else if (m == ModeOutputTriangleStrip) nv = 3;
        }
        if (op == OpMemberDecorateL && len >= 5 && w[i + 2] == 0 && w[i + 3] == DecBuiltIn && w[i + 4] == BIPositionL && w[i + 1] < G.bound) posblk[w[i + 1]] = 1;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIPositionL && w[i + 1] < G.bound) posblk[w[i + 1]] = 2;
        if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        i += len;
    }
    if (!ep || neps != 1 || !nv || maxv < nv || !first_fn) goto none;
    // The emits: all in the entry function, none to a stream
    uint32_t fn = 0, nemit = 0;
    for (size_t i = first_fn; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction length");
        if (op == OpFunction && len >= 3) fn = w[i + 2];
        if (op == OpEmitStreamVertexL || op == OpEndStreamPrimitiveF) goto none;
        if (op == OpEmitVertexL || op == OpEndPrimitiveF) { if (fn != ep) goto none; nemit += op == OpEmitVertexL; }
        i += len;
    }
    if (!nemit) goto none;
    // gl_Position: an Output variable of a block with member 0 Position (a chain to member 0), or one decorated Position itself
    uint32_t posvar = 0, v4 = 0;
    for (uint32_t v = 1; v < G.bound && !posvar; v++) {
        if (G.op[v] != OpVariable || G.a2[v] != SCOutput || G.a1[v] >= G.bound) continue;
        uint32_t t = G.a2[G.a1[v]];
        if (t < G.bound && G.op[t] == OpTypeStruct && posblk[t] == 1) { posvar = v; v4 = G.a1[t]; }
        else if (posblk[v] == 2) { posvar = v; posvar_direct = 1; v4 = t; }
    }
    if (!posvar || v4 >= G.bound || G.op[v4] != OpTypeVector || G.a2[v4] != 4) goto none;
    uint32_t t_f = G.a1[v4];
    if (t_f >= G.bound || G.op[t_f] != OpTypeFloat || G.a1[t_f] != 32) goto none;
    // Declarations (types reused when the module has them: a second scalar, vector or pointer type of the same kind is invalid), before the first function
    uint32_t nb = G.bound;
    #define FIND(cond) ({ uint32_t _r = 0; for (uint32_t _t = 1; _t < G.bound && !_r; _t++) if (cond) _r = _t; _r; })
    uint32_t t_u = FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == 0);
    if (!t_u) { t_u = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, t_u, 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    if (!t_bool) { t_bool = nb++; uint32_t x[2] = {2u << 16 | OpTypeBool, t_bool}; if (!put_n(&decl, x, 2)) FAIL("out of memory"); }
    uint32_t p_priv = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == SCPrivate && G.a2[_t] == t_u);
    if (!p_priv) { p_priv = nb++; uint32_t x[4] = {4u << 16 | OpTypePointer, p_priv, SCPrivate, t_u}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    uint32_t p_out = 0;
    if (!posvar_direct) { p_out = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == SCOutput && G.a2[_t] == v4);
                          if (!p_out) { p_out = nb++; uint32_t x[4] = {4u << 16 | OpTypePointer, p_out, SCOutput, v4}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } }
    #undef FIND
    uint32_t u0 = nb++, u1 = nb++, f0 = nb++, fm1 = nb++, dead = nb++, flag = nb++;
    { uint32_t x[] = {4u << 16 | OpConstant, t_u, u0, 0, 4u << 16 | OpConstant, t_u, u1, 1, 4u << 16 | OpConstant, t_f, f0, 0, 4u << 16 | OpConstant, t_f, fm1, 0xbf800000u,
                      7u << 16 | OpConstantComposite, v4, dead, f0, f0, f0, fm1, 4u << 16 | OpVariable, p_priv, flag, SCPrivate};
      if (!put_n(&decl, x, sizeof x / 4)) FAIL("out of memory"); }
    // Copy: the flag in the entry point's interface from SPIR-V 1.4 (every global there), the declarations before the first function, the entry function rewritten
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int in_ep = 0, cleared = 0, nret = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn && !put_n(&o, decl.w, decl.n)) FAIL("out of memory");
        if (i == ep_at && w[1] >= 0x10400) {
            size_t at = o.n; if (!put_n(&o, in, len) || !put(&o, flag)) FAIL("out of memory");
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint; i += len; continue;
        }
        if (op == OpFunction && len >= 3) { in_ep = w[i + 2] == ep; cleared = 0; }
        if (in_ep && !cleared && op != OpFunction && op != OpFunctionParameter && op != OpLabel && op != OpVariable && op != OpLineF && op != OpNoLineF) {
            uint32_t x[3] = {3u << 16 | OpStore, flag, u0}; if (!put_n(&o, x, 3)) FAIL("out of memory"); cleared = 1;
        }
        if (in_ep && op == OpReturn) {
            uint32_t ld = nb++, z = nb++, fill = nb++, merge = nb++;
            uint32_t x[] = {4u << 16 | OpLoad, t_u, ld, flag, 5u << 16 | OpIEqual, t_bool, z, ld, u0, 3u << 16 | OpSelectionMerge, merge, 0,
                            4u << 16 | OpBranchConditional, z, fill, merge, 2u << 16 | OpLabel, fill};
            if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
            for (uint32_t k = 0; k < nv; k++) {
                uint32_t dst = posvar;
                if (!posvar_direct) { dst = nb++; uint32_t c[5] = {5u << 16 | OpAccessChain, p_out, dst, posvar, u0}; if (!put_n(&o, c, 5)) FAIL("out of memory"); }
                uint32_t st[4] = {3u << 16 | OpStore, dst, dead, 1u << 16 | OpEmitVertexL}; if (!put_n(&o, st, 4)) FAIL("out of memory");
            }
            uint32_t y[] = {1u << 16 | OpEndPrimitiveF, 2u << 16 | OpBranch, merge, 2u << 16 | OpLabel, merge};
            if (!put_n(&o, y, sizeof y / 4)) FAIL("out of memory");
            nret++;
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        if (in_ep && op == OpEmitVertexL) { uint32_t x[3] = {3u << 16 | OpStore, flag, u1}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
        i += len;
    }
    if (!nret) FAIL("no OpReturn in the entry function");
    o.w[3] = nb;
    smod_close(&G); free(decl.w); free(posblk);
    *out_nw = o.n; return o.w;
none:
fail:
    smod_close(&G); free(decl.w); free(posblk); free(o.w);
    return NULL;
#undef FAIL
}
// vka_spv_vp_swizzle: the module's clip position goes out through NVN's viewport swizzle (nvnCommandBufferSetViewportSwizzles), which Vulkan has no state for: each component becomes any of the four,
// negated or not. swz: 3 bits per component x, y, z, w, NVNviewportSwizzle ^ 2 * component (0: as it is). Applied where the position is final: before each return of a vertex or evaluation shader's entry
// function, before each vertex a geometry shader emits. gl_Position as member 0 of an Output block or a variable of its own, a vec4 of 32-bit floats. malloc'd; NULL: not rewritten, err says why
uint32_t *vka_spv_vp_swizzle(const uint32_t *w, size_t nw, uint32_t swz, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    enum { ModelVertex = 0, ModelTessEval = 2, ModelGeometry = 3 };
    spvmod_t G; vec_t o = {0}, decl = {0}; uint8_t *pos = NULL; uint32_t ep = 0, model = 0, neps = 0, first_fn = 0; *out_nw = 0; err[0] = 0;
    if (!smod_open(&G, w, nw)) FAIL("not SPIR-V");
    if (!(pos = calloc(G.bound, 1))) FAIL("out of memory");   // 1: a struct whose member 0 is BuiltIn Position; 2: a variable that is
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) FAIL("bad instruction length");
        if (op == OpFunction) { first_fn = (uint32_t)i; break; }
        if (op == OpEntryPoint && len >= 3) { neps++; model = w[i + 1]; ep = w[i + 2]; }
        if (op == OpMemberDecorateL && len >= 5 && w[i + 2] == 0 && w[i + 3] == DecBuiltIn && w[i + 4] == BIPositionL && w[i + 1] < G.bound) pos[w[i + 1]] = 1;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIPositionL && w[i + 1] < G.bound) pos[w[i + 1]] = 2;
    }
    if (neps != 1 || !first_fn || (model != ModelVertex && model != ModelTessEval && model != ModelGeometry)) FAIL("not one vertex, evaluation or geometry entry point");
    uint32_t var = 0, v4 = 0, direct = 0;
    for (uint32_t v = 1; v < G.bound && !var; v++) {
        if (G.op[v] != OpVariable || G.a2[v] != SCOutput || G.a1[v] >= G.bound) continue;
        uint32_t t = G.a2[G.a1[v]];
        if (t < G.bound && G.op[t] == OpTypeStruct && pos[t] == 1) { var = v; v4 = G.a1[t]; }
        else if (pos[v] == 2) { var = v; v4 = t; direct = 1; }
    }
    if (!var) FAIL("no position is written");
    if (v4 >= G.bound || G.op[v4] != OpTypeVector || G.a2[v4] != 4 || G.op[G.a1[v4]] != OpTypeFloat || G.a1[G.a1[v4]] != 32) FAIL("the position is no vec4 of floats");
    uint32_t nb = G.bound, t_i = 0, ptr = 0, zero = 0, one = nb++, minus = nb++, sign = nb++, c[4];
    for (int k = 0; k < 4; k++) c[k] = (swz >> 3 * k & 7) ^ 2u * k;   // NVNviewportSwizzle: component << 1 | negative
    if (!direct) {
        for (uint32_t t = 1; t < G.bound; t++) {
            if (G.op[t] == OpTypeInt && G.a1[t] == 32 && !t_i) t_i = t;
            if (G.op[t] == OpTypePointer && G.a1[t] == SCOutput && G.a2[t] == v4) ptr = t; }
        if (!t_i) { t_i = nb++; if (!put_n(&decl, (uint32_t[]){4u << 16 | OpTypeInt, t_i, 32, 0}, 4)) FAIL("out of memory"); }
        if (!ptr) { ptr = nb++; if (!put_n(&decl, (uint32_t[]){4u << 16 | OpTypePointer, ptr, SCOutput, v4}, 4)) FAIL("out of memory"); }
        zero = nb++; if (!put_n(&decl, (uint32_t[]){4u << 16 | OpConstant, t_i, zero, 0}, 4)) FAIL("out of memory");
    }
    { uint32_t f = G.a1[v4], x[] = {4u << 16 | OpConstant, f, one, 0x3f800000u, 4u << 16 | OpConstant, f, minus, 0xbf800000u,
        7u << 16 | OpConstantComposite, v4, sign, c[0] & 1 ? minus : one, c[1] & 1 ? minus : one, c[2] & 1 ? minus : one, c[3] & 1 ? minus : one};
      if (!put_n(&decl, x, sizeof x / 4)) FAIL("out of memory"); }
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int in_ep = 0, sites = 0;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) FAIL("bad instruction length");
        if (i == first_fn && !put_n(&o, decl.w, decl.n)) FAIL("out of memory");
        if (op == OpFunction && len >= 3) in_ep = w[i + 2] == ep;
        if (model == ModelGeometry ? op == OpEmitVertexL || op == OpEmitStreamVertexL : in_ep && op == OpReturn) {
            uint32_t at = var, v = nb++, s = nb++, m = nb++;
            if (!direct) { at = nb++; if (!put_n(&o, (uint32_t[]){5u << 16 | OpAccessChain, ptr, at, var, zero}, 5)) FAIL("out of memory"); }
            uint32_t x[] = {4u << 16 | OpLoad, v4, v, at, 9u << 16 | 79 /* OpVectorShuffle */, v4, s, v, v, c[0] >> 1, c[1] >> 1, c[2] >> 1, c[3] >> 1,
                            5u << 16 | 133 /* OpFMul */, v4, m, s, sign, 3u << 16 | OpStore, at, m};
            if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory"); sites++;
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
    }
    if (!sites) FAIL("nowhere is the position final");
    o.w[3] = nb; smod_close(&G); free(decl.w); free(pos); *out_nw = o.n; return o.w;
fail:
    smod_close(&G); free(decl.w); free(pos); free(o.w); return NULL;
#undef FAIL
}
