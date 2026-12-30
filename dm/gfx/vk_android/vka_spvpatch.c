// SPIR-V rewrites the replay makes at pipeline time (plain C, no Vulkan: unit-tested on the Mac by dm/host/tests/t_android_spvpatch.c).
//
// vka_spv_vin_retype: vertex inputs fed integer formats. The translator declares every vertex input a vec4 of floats (the library's vin_types say float for all of
// Donkey Kong Bananza's 65,846 inputs) and a shader that uses one as integer bits bit-casts it. On Maxwell an attribute of an integer format (UINT8 … SINT32) puts the
// integer, widened by its own sign, into the 32-bit register the shader reads, so those bits are what the bit-cast must see (bone indices, packed data). Vulkan gives a float
// input only a float, normalized or scaled format, and a USCALED stand-in hands the shader the bits of 5.0 instead of 5. So for a pipeline whose integer attributes feed float
// inputs, the vertex module is rewritten: those inputs become uvec4 / ivec4 (Input variables of the integer vector type), and each load of one, or of a component through an
// access chain, is followed by an OpBitcast back to the float type the body expects. The bits are then Maxwell's, and the attribute keeps its own integer format.
// A location in both masks is an integer the state asks to convert (NVN's *32_UI2F and *32_I2F, which have no Vulkan format): an ivec4 whose loads go through OpConvertSToF.
// nvn_mtl.m reaches the same bits by converting such attributes on the CPU into float32 bits (vconv_int); the Apple chain's dmsh_vin is the reverse case (integer inputs fed float formats).
#include "vka_spvpatch.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

enum { OpExtInst = 12, OpName = 5, OpMemberName = 6, OpEntryPoint = 15, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32, OpFunction = 54,
       OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpBitcast = 124, OpConvertSToF = 111,
       OpDecorateId = 332, OpDecorateString = 5632, OpMemberDecorateString = 5633 };
enum { DecLocation = 30, SCInput = 1 };
enum { OpConstantFalse = 42, OpSpecConstantTrue = 48, OpSpecConstantFalse = 49, OpSpecConstant = 50, OpSpecConstantComposite = 51, OpSpecConstantOp = 52, DecSpecId = 1 };

typedef struct { uint32_t *w; size_t n, cap; } vec_t;
static int put(vec_t *v, uint32_t x) {
    if (v->n == v->cap) { size_t c = v->cap ? 2 * v->cap : 4096; uint32_t *p = realloc(v->w, c * 4); if (!p) return 0; v->w = p; v->cap = c; }
    v->w[v->n++] = x; return 1;
}
static int put_n(vec_t *v, const uint32_t *x, size_t n) { for (size_t i = 0; i < n; i++) if (!put(v, x[i])) return 0; return 1; }

uint32_t *vka_spv_vin_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL; vec_t o = {0};   // cls[id]: 0 untouched, 1 a retyped input or a chain into one, as uint, 2 as int (bit 4: the id is a pointer to a vec4; bit 5: loads convert)
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(cls = calloc(bound, 4))) { snprintf(err, errn, "out of memory"); return NULL; }
    if ((umask | smask) == 0) FAIL("no input");
    uint32_t conv = umask & smask; umask &= ~conv;
    // Pass 1: locations, the types, the Input variables
    uint32_t *loc = calloc(bound, 4); if (!loc) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_u32 = 0, t_i32 = 0, t_v4f = 0, t_v4u = 0, t_v4i = 0, p_in_v4f = 0;
    uint32_t p_in[2][2] = {{0}};   // [uint/int][scalar/vec4] Input pointers that exist
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(loc); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32) t_f32 = w[i + 1];
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3]) t_i32 = w[i + 1]; else t_u32 = w[i + 1]; }
        else if (op == OpTypeVector && len >= 4 && w[i + 3] == 4) {
            if (w[i + 2] == t_f32 && t_f32) t_v4f = w[i + 1]; else if (w[i + 2] == t_u32 && t_u32) t_v4u = w[i + 1]; else if (w[i + 2] == t_i32 && t_i32) t_v4i = w[i + 1]; }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCInput) {
            uint32_t t = w[i + 3];
            if (t == t_v4f && t) p_in_v4f = w[i + 1];
            for (int c = 0; c < 2; c++) { if (t == (c ? t_i32 : t_u32) && t) p_in[c][0] = w[i + 1]; if (t == (c ? t_v4i : t_v4u) && t) p_in[c][1] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    if (!t_f32 || !t_v4f || !p_in_v4f) { free(loc); FAIL("no vec4 float input type"); }
    // New ids for the types the module lacks
    uint32_t nb = bound;
    int need_c[2] = {(umask != 0), (smask != 0)};
    uint32_t t_s[2] = {t_u32, t_i32}, t_v[2] = {t_v4u, t_v4i};
    uint32_t mk_s[2] = {0}, mk_v[2] = {0}, mk_p[2][2] = {{0}};
    for (int c = 0; c < 2; c++) if (need_c[c]) {
        if (!t_s[c]) t_s[c] = mk_s[c] = nb++;
        if (!t_v[c]) t_v[c] = mk_v[c] = nb++;
        if (!p_in[c][0]) p_in[c][0] = mk_p[c][0] = nb++;
        if (!p_in[c][1]) p_in[c][1] = mk_p[c][1] = nb++;
    }
    // The input variables to retype: Location in a mask, type pointer-to-vec4-float
    uint32_t moved[32]; int nmoved = 0, found = 0;
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCInput && w[i + 2] < bound && w[i + 1] == p_in_v4f) {
            uint32_t id = w[i + 2], l = loc[id];
            if (l < 32 && ((umask | smask) >> l & 1)) { cls[id] = (umask >> l & 1 ? 1 : 2) | 16 | (conv >> l & 1 ? 32 : 0); if (nmoved < 32) moved[nmoved++] = id; found |= 1u << l; }
        }
        i += len;
    }
    free(loc);
    if ((uint32_t)found != (umask | smask)) FAIL("inputs %#x are not vec4 float Input variables", (umask | smask) & ~(uint32_t)found);
    // Pass 2: copy, retyping. The globals up to the first function, minus the moved variables; then the new types and the variables; then the functions
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) if (need_c[c]) {
                if (mk_s[c]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_s[c], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_v[c]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_v[c], t_s[c], 4}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_p[c][0]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][0], SCInput, t_s[c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_p[c][1]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][1], SCInput, t_v[c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_in[(cls[moved[k]] & 3) - 1][1], moved[k], SCInput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t rt = w[i + 1], r = w[i + 2];
            // The chain's result: a component (pointer to float) or the vector itself (no index)
            if (r >= bound) FAIL("bad id");
            int vec = len == 4;
            if (!vec && len != 5) FAIL("an access chain of %u indexes into a retyped input", len - 4);
            (void)rt;
            cls[r] = (uint32_t)(c + 1) | (vec ? 16 : 0) | (cls[w[i + 3]] & 32);
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_in[c][vec];
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1, vec = (cls[w[i + 3]] & 16) != 0;
            uint32_t ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = vec ? t_v[c] : t_s[c]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | (cls[w[i + 3]] & 32 ? OpConvertSToF : OpBitcast), ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        // Any other use of a retyped variable or chain (a call argument, a copy): not understood, refused. Debug names, decorations and the entry point's interface are fine
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]] && op != OpVariable) FAIL("opcode %u uses a retyped input (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(o.w);
    return NULL;
#undef FAIL
}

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
// With least, inspect only: the smallest primitive every read fits, none where an index is computed or an array's length unknown. A draw is rewritten in both cases: its game picked the primitive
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
            if ((op != OpAccessChain && op != OpInBoundsAccessChain) || len < 5 || x[4] >= bound || !(f[x[4]] & Literal)) {
                if (least) FAIL("unknown geometry input index");
                continue;
            }
            uint32_t v = cv[x[4]];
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
int vka_spv_builtin(const uint32_t *w, size_t nw, uint32_t builtin) {
    enum { DecBuiltIn = 11 };
    for (size_t i = 5; i < nw && w[i] >> 16 && i + (w[i] >> 16) <= nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, at = op == OpDecorate ? 2 : 3;
        if (op == OpFunction) break;
        if ((op == OpDecorate || op == OpMemberDecorate) && w[i] >> 16 == at + 2 && w[i + at] == DecBuiltIn && w[i + at + 1] == builtin) return 1;
    }
    return 0;
}

// vka_spv_dual_source: NVN's SRC1 blend factors read colour output 1 as target 0's second source, Vulkan only one at Location 0, Index 1. *w (malloc'd, *nw words) with that
// output moved there (one OpDecorate more). 0: no output at Location 1 (a module already made so among them), nothing changed
int vka_spv_dual_source(uint32_t **w, size_t *nw) {
    enum { DecIndex = 32, SCOutput_ = 3 };
    const uint32_t *in = *w; size_t n = *nw; if (n < 5 || in[0] != 0x07230203) return 0;
    for (size_t v = 5; v < n && in[v] >> 16; v += in[v] >> 16) {
        if ((in[v] & 0xffff) != OpVariable || in[v] >> 16 < 4 || v + 4 > n || in[v + 3] != SCOutput_) continue;
        for (size_t i = 5; i < v && in[i] >> 16; i += in[i] >> 16) {
            if (in[i] != (4u << 16 | OpDecorate) || in[i + 1] != in[v + 2] || in[i + 2] != DecLocation || in[i + 3] != 1) continue;
            uint32_t *o = malloc((n + 4) * 4); if (!o) return 0;
            const uint32_t x[4] = {4u << 16 | OpDecorate, in[v + 2], DecIndex, 1};
            memcpy(o, in, (i + 4) * 4); o[i + 3] = 0; memcpy(o + i + 4, x, sizeof x); memcpy(o + i + 8, in + i + 4, (n - i - 4) * 4);
            free(*w); *w = o; *nw = n + 4; return 1;
        }
    }
    return 0;
}

// vka_spv_subgroup_single: subgroup operations in a stage the device has none for. The Adreno 840 lists subgroup operations for the fragment and compute stages only
// (VkPhysicalDeviceSubgroupProperties::supportedStages 0xf0), and the translator emits them wherever the Maxwell code votes or shuffles: in Donkey Kong Bananza four geometry
// shaders (the terrain's culling shader 5d537f7630ec3671 among them) count each warp's surviving triangles with a ballot, let one lane add them to the chunk's indirect draw
// record and hand the base to the others with a shuffle. The driver takes the module and gives no meaningful lanes, so triangles were dropped or written over each other:
// black holes in the cave walls. Rewritten as subgroups of one invocation, which every warp-level algorithm must already handle (a warp with one active lane): the
// invocation's id is 0, the subgroup size 1, a ballot is its predicate in bit 0, the equal / less-or-equal / greater-or-equal masks are bit 0, the less / greater masks 0,
// a shuffle or broadcast returns its own value, all / any return the predicate, all-equal and elect true. Ballot counts, finds and inverse ballots are refused (none met)
enum { OpTypeBool = 20, OpConstantTrue = 41, OpConstant = 43, OpConstantComposite = 44, OpCompositeConstruct = 80, OpCopyObject = 83, OpSelect = 169,
       OpGNUElect = 333, OpGNUAll = 334, OpGNUAny = 335, OpGNUAllEqual = 336, OpGNUBroadcast = 337, OpGNUBroadcastFirst = 338, OpGNUBallot = 339,
       OpGNUShuffle = 345, OpGNUShuffleXor = 346, OpGNUShuffleUp = 347, OpGNUShuffleDown = 348 };
enum { DecBuiltIn = 11, BISubgroupSize = 36, BISubgroupLocalInvocationId = 41, BIEq = 4416, BIGe = 4417, BIGt = 4418, BILe = 4419, BILt = 4420 };
static int bi_kind(uint32_t b) {   // 1 = value 0 (id, lt, gt), 2 = value 1 (size, eq, le, ge), 0 = not a subgroup built-in
    switch (b) { case BISubgroupLocalInvocationId: case BILt: case BIGt: return 1; case BISubgroupSize: case BIEq: case BILe: case BIGe: return 2; default: return 0; }
}
int vka_spv_subgroup_rows(const uint32_t *w, size_t nw) {
    enum { BINumSubgroups = 38, BISubgroupId = 40 };
    if (nw < 5 || w[0] != 0x07230203) return 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return 0;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && (w[i + 3] == BINumSubgroups || w[i + 3] == BISubgroupId)) return 1;
        if (op == OpFunction) return 0;   // decorations come before the functions
        i += len;
    }
    return 0;
}
static int pixel_cut_builtin(uint32_t bi) {
    // SampleId (18), SamplePosition (19), SampleMask (20), FragDepth (22), HelperInvocation (23), FragStencilRefEXT (5014)
    return (bi >= 18 && bi <= 20) || bi == 22 || bi == 23 || bi == 5014;
}
int vka_spv_pixel_cuts(const uint32_t *w, size_t nw) {
    enum { DepthReplacing = 12, StencilRefReplacingEXT = 5027, DecSample = 17, ScOutput = 3, ScPrivate = 6, ScFunction = 7,
           GLSL_InterpSample = 77, GLSL_InterpOffset = 78 };
    int cuts = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > nw) return VKA_CUTS_ALL;
    uint8_t *own = calloc(w[3], 1);   // pointers to the invocation's own variables: a store through any other reaches memory
    if (!own) return VKA_CUTS_ALL;
    uint32_t glsl_ext = 0;
    for (size_t i = 5; i < nw && cuts < VKA_CUTS_ALL;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { cuts = VKA_CUTS_ALL; break; }
        if (op == 11 && len == 6 && !memcmp(&w[i + 2], "GLSL.std.450", 13)) glsl_ext = w[i + 1];   // OpExtInstImport
        else if (op == OpExtInst && len >= 5 && glsl_ext && w[i + 3] == glsl_ext && (w[i + 4] == GLSL_InterpSample || w[i + 4] == GLSL_InterpOffset)) cuts = VKA_CUTS_ALL;
        else if (op == 252 || op == 4416 || op == 5380) cuts += cuts < VKA_CUTS_WRITE - 1;   // OpKill, OpTerminateInvocation, OpDemoteToHelperInvocation
        else if (op == 5381 || op == 5364) cuts = VKA_CUTS_ALL;   // OpIsHelperInvocationEXT, OpBeginInvocationInterlockEXT
        else if (op == 16 && len >= 3 && (w[i + 2] == DepthReplacing || w[i + 2] == StencilRefReplacingEXT)) cuts = VKA_CUTS_ALL;   // OpExecutionMode
        else if (op == OpDecorate && len >= 3 && (w[i + 2] == DecSample || (len >= 4 && w[i + 2] == DecBuiltIn && pixel_cut_builtin(w[i + 3])))) cuts = VKA_CUTS_ALL;
        else if (op == OpMemberDecorate && len >= 4 && (w[i + 3] == DecSample || (len >= 5 && w[i + 3] == DecBuiltIn && pixel_cut_builtin(w[i + 4])))) cuts = VKA_CUTS_ALL;
        else if (op == 59 && len >= 4 && w[i + 2] < w[3]) own[w[i + 2]] = w[i + 3] == ScOutput || w[i + 3] == ScPrivate || w[i + 3] == ScFunction;   // OpVariable
        else if ((op == 65 || op == 66 || op == OpCopyObject) && len >= 4 && w[i + 2] < w[3] && w[i + 3] < w[3]) own[w[i + 2]] = own[w[i + 3]];   // OpAccessChain, OpInBoundsAccessChain, OpCopyObject
        else if ((op == 62 && (len < 3 || w[i + 1] >= w[3] || !own[w[i + 1]])) || op == 99 || op == 63 || op == 64   // OpStore, OpImageWrite, OpCopyMemory(Sized)
                 || (op >= 228 && op <= 235) || op == 242 || op == 318 || op == 319 || op == 6035) cuts = VKA_CUTS_WRITE;   // atomics except load and idempotent min/max/and/or (236..241)
        i += len;
    }
    free(own);
    return cuts;
}
int vka_spv_srgb_opaque(const uint32_t *w, size_t nw) {
    enum { OpImageWrite = 99 };
    static const float want[] = {0.04045f, 1 / 12.92f, 1 / 1.055f, 2.4f}, encode = 0.0031308f, one = 1;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > nw) return 0;   // (an id is made by an instruction of its own, so the bound is below the words)
    uint32_t *last = calloc(w[3], sizeof *last);   // the fourth component's id of each vector of four built here
    if (!last) return 0;
    uint32_t f32 = 0, ones = 0; unsigned seen = 0; int writes = 0, ok = 1;
    for (size_t i = 5; ok && i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { ok = 0; break; }
        if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32) f32 = w[i + 1];
        else if (op == OpConstant && len == 4 && w[i + 1] == f32) {   // (an integer can have the bits of 1.0)
            for (int k = 0; k < 4; k++) if (!memcmp(&w[i + 3], &want[k], 4)) seen |= 1u << k;
            if (!memcmp(&w[i + 3], &encode, 4)) ok = 0;
            if (!memcmp(&w[i + 3], &one, 4)) ones = w[i + 2];
        } else if (op == OpCompositeConstruct && len == 7 && w[i + 2] < w[3]) last[w[i + 2]] = w[i + 6];
        else if (op == OpImageWrite && len >= 4) { writes++; if (!ones || w[i + 3] >= w[3] || last[w[i + 3]] != ones) ok = 0; }
        i += len;
    }
    free(last);
    return ok && writes && seen == 15;
}
uint32_t *vka_spv_subgroup_single(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint8_t *bi = NULL, *chain = NULL; int32_t *cval = NULL; vec_t o = {0}; *changed = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], nb = bound;
    bi = calloc(bound, 1); chain = calloc(bound, 1); cval = malloc((size_t)bound * 4);
    if (!bi || !chain || !cval) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) cval[i] = -1;
    uint32_t t_u32 = 0, t_v4u = 0, t_bool = 0; size_t first_fn = nw; int any = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 1] < bound && bi_kind(w[i + 3])) bi[w[i + 1]] = (uint8_t)bi_kind(w[i + 3]) | (w[i + 3] >= BIEq ? 4 : 0);   // bit 2: a vec4 mask
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && !w[i + 3]) t_u32 = w[i + 1];
        else if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] == 4 && w[i + 2] == t_u32 && t_u32) t_v4u = w[i + 1];
        else if (op == OpConstant && len >= 4 && w[i + 2] < bound) cval[w[i + 2]] = (int32_t)w[i + 3];
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        else if (op >= OpGNUElect && op <= OpGNUShuffleDown) any = 1;
        i += len;
    }
    for (uint32_t i = 0; i < bound && !any; i++) any = bi[i] != 0;
    if (!any) { free(bi); free(chain); free(cval); return NULL; }   // nothing to do
    if (!t_u32) FAIL("no 32-bit unsigned type");
    uint32_t mk_v4 = t_v4u ? 0 : nb++, mk_bool = t_bool ? 0 : nb++; if (!t_v4u) t_v4u = mk_v4; if (!t_bool) t_bool = mk_bool;
    uint32_t c0 = nb++, c1 = nb++, cv0 = nb++, cv1 = nb++, ctrue = nb++;   // uint 0, uint 1, uvec4(0), uvec4(1, 0, 0, 0), true
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            if (mk_v4) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_v4, t_u32, 4}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1, 7u << 16 | OpConstantComposite, t_v4u, cv0, c0, c0, c0, c0,
                            7u << 16 | OpConstantComposite, t_v4u, cv1, c1, c0, c0, c0, 3u << 16 | OpConstantTrue, t_bool, ctrue};
            if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (i >= first_fn) {
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && bi[w[i + 3]]) {   // a component of a mask
                if (len != 5 || w[i + 4] >= bound || cval[w[i + 4]] < 0) FAIL("an access chain into a subgroup mask with a non-constant index");
                int k = bi[w[i + 3]] & 3; chain[w[i + 2]] = (uint8_t)(k == 2 && cval[w[i + 4]] == 0 ? 2 : 1);   // bit 0 only for eq / le / ge
                i += len; continue;   // dropped: its loads become constants
            }
            if (op == OpLoad && len >= 4 && w[i + 3] < bound && (bi[w[i + 3]] || chain[w[i + 3]])) {
                uint32_t v = chain[w[i + 3]] ? (chain[w[i + 3]] == 2 ? c1 : c0) : (bi[w[i + 3]] & 4) ? ((bi[w[i + 3]] & 3) == 2 ? cv1 : cv0) : ((bi[w[i + 3]] & 3) == 2 ? c1 : c0);
                uint32_t x[4] = {4u << 16 | OpCopyObject, w[i + 1], w[i + 2], v}; if (!put_n(&o, x, 4)) FAIL("out of memory");
                i += len; *changed = 1; continue;
            }
            if (op >= OpGNUElect && op <= OpGNUShuffleDown) {
                uint32_t rt = w[i + 1], r = w[i + 2], v;
                switch (op) {
                case OpGNUElect: case OpGNUAllEqual: v = ctrue; break;
                case OpGNUAll: case OpGNUAny: case OpGNUBroadcast: case OpGNUBroadcastFirst: case OpGNUShuffle: case OpGNUShuffleXor: case OpGNUShuffleUp: case OpGNUShuffleDown:
                    if (len < 5) FAIL("short subgroup instruction %u", op);
                    v = w[i + 4]; break;
                case OpGNUBallot: {
                    if (len < 5 || rt != t_v4u) FAIL("a ballot of an unexpected type");
                    uint32_t tmp = nb++;
                    uint32_t x[] = {6u << 16 | OpSelect, t_u32, tmp, w[i + 4], c1, c0, 7u << 16 | OpCompositeConstruct, t_v4u, r, tmp, c0, c0, c0};
                    if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
                    i += len; *changed = 1; continue; }
                default: FAIL("subgroup instruction %u not rewritten", op);
                }
                uint32_t x[4] = {4u << 16 | OpCopyObject, rt, r, v}; if (!put_n(&o, x, 4)) FAIL("out of memory");
                i += len; *changed = 1; continue;
            }
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(bi); free(chain); free(cval);
    *out_nw = o.n; return o.w;
fail:
    free(bi); free(chain); free(cval); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_gs_claim: a geometry shader that writes memory, made to write it once per primitive. The Adreno 840 runs a geometry shader several times for each primitive (three
// times for a triangle in and three vertices out, counted with an atomic add per gl_PrimitiveIDIn), each run executing the whole body: whatever the shader writes to memory
// is written that many times. Donkey Kong Bananza's terrain culling shader 5d537f7630ec3671 added each surviving triangle 3 times to its chunk's indirect draw record and wrote
// its indices 3 times, past the chunk's index buffer into the next chunk's: black holes in the cave walls. Vulkan says nothing of how many times a geometry shader runs, so the
// module claims its primitive first: one word per primitive in a storage buffer the replay binds at set 0 binding `binding` (VKA_GS_CLAIM_BINDING, zeroed for each draw), set by an atomic exchange
// at gl_PrimitiveIDIn; only the run that finds it 0 writes memory. Every store and copy into Uniform / StorageBuffer / PhysicalStorageBuffer / Image memory, image write and
// atomic is put under that condition (its block split around it); the other runs see an atomic's result as the memory's value (a compare-exchange its comparator, so a
// compare-exchange loop ends). What the shader emits is left alone: every run emits as before. Returns the count of memory writes (0: nothing to do, *out NULL), -1 with err
// on failure; with out and a count above 0, the rewritten module (malloc'd, *out_nw words)
enum { OpUndef = 1, OpExecutionMode = 16, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypeForwardPointer = 39,
       OpFunctionEnd = 56, OpFunctionParameter = 55, OpImageTexelPointer = 60, OpStore = 62, OpCopyMemory = 63, OpCopyMemorySized = 64, OpPtrAccessChain = 67,
       OpInBoundsPtrAccessChain = 70, OpImageWrite = 99, OpConvertUToPtr = 120, OpIEqual = 170, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248,
       OpBranch = 249, OpBranchConditional = 250, OpSwitch = 251, OpKill = 252, OpReturn = 253, OpReturnValue = 254, OpUnreachable = 255, OpTerminateInvocation = 4416,
       OpAtomicStore = 228, OpAtomicExchange = 229, OpAtomicCompareExchange = 230, OpAtomicCompareExchangeWeak = 231, OpAtomicXor = 242,
       OpAtomicFMinEXT = 5614, OpAtomicFMaxEXT = 5615, OpAtomicFAddEXT = 6035, OpDecorationGroup = 73, OpGroupDecorate = 74, OpGroupMemberDecorate = 75 };
enum { SCUniform = 2, SCPrivate = 6, SCImage = 11, SCStorageBuffer = 12, SCPhysicalStorageBuffer = 5349, DecBufferBlock = 3, DecArrayStride = 6, DecOffset = 35,
       DecBinding = 33, DecDescriptorSet = 34, BIPrimitiveId = 7 };
static int sc_mem(uint32_t sc) { return sc == SCUniform || sc == SCImage || sc == SCStorageBuffer || sc == SCPhysicalStorageBuffer; }
static int is_term(uint32_t op) { return op == OpBranch || op == OpBranchConditional || op == OpSwitch || op == OpKill || op == OpReturn || op == OpReturnValue || op == OpUnreachable || op == OpTerminateInvocation; }
static int is_annot(uint32_t op) { return op == OpDecorate || op == OpMemberDecorate || op == OpDecorationGroup || op == OpGroupDecorate || op == OpGroupMemberDecorate || op == OpDecorateId || op == OpDecorateString || op == OpMemberDecorateString; }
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

// vka_spv_fout_retype: float colour outputs drawn into integer targets. On Maxwell / Ampere a colour output is a 32-bit register per component and the target's format decides
// how its bits are read: a pixel shader the translator types as float (its outputs computed with float instructions, or moved through float registers) still writes the bits
// it holds into a UINT / SINT target. Vulkan leaves a float output to an integer attachment undefined, and the library's MOD_UINT / MOD_UINT_MIXED variants exist only for
// shaders whose outputs come from integer bits or constants (vk_android_build.py ps_variants). So for a pipeline where a float output meets an integer attachment, the module's
// Output variables at those locations (a float or a float vector) become the unsigned / signed integer type of as many components, each store into one (whole, or a component
// through an access chain) stores the OpBitcast of its value, and each load of one is bit-cast back. The bits reach the target unchanged, as on the Switch.
// Mario Kart World's fragment dcb0504c844f1ecc (DrivePassShaderDefault, paired with task-less mesh programs: by their shape ShadingRateWrite) writes its UINT target 0 this way
enum { SCOutput = 3 };
uint32_t *vka_spv_fout_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *loc = NULL, *ty = NULL; vec_t o = {0};   // cls[id]: 1 uint / 2 int, bit 4 the whole variable (else a component chain); ty: for each float type id its components (1..4), 0 none
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no output, or an output both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(loc = calloc(bound, 4)) || !(ty = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}}, p_out_int[2][5] = {{0}};   // [uint/int][components]; the existing types
    uint32_t *ptee = calloc(bound, 4); if (!ptee) FAIL("out of memory");                // Output pointer type → its pointee
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(ptee); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) {
            ptee[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) { if (w[i + 3] == t_int[c] && t_int[c]) p_out_int[c][1] = w[i + 1]; for (int n = 2; n <= 4; n++) if (w[i + 3] == t_ivec[c][n] && t_ivec[c][n]) p_out_int[c][n] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The output variables to retype: Location in a mask, a pointer to a float or float vector
    uint32_t moved[32], mcomp[32]; int nmoved = 0; uint32_t found = 0, need[2] = {0};   // need[c]: bit n = the integer type of n components (and its pointers) is used
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 32 && ((umask | smask) >> l & 1)) {
                if (!n) { free(ptee); FAIL("output %u is not a float or float vector", l); }
                if (len > 4) { free(ptee); FAIL("output %u has an initializer", l); }   // (the translator emits none; re-emitted without it, unwritten components would change)
                if (nmoved == 32) { free(ptee); FAIL("too many outputs"); }
                int c = umask >> l & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16; mcomp[nmoved] = n; moved[nmoved++] = id;
                found |= 1u << l; need[c] |= 1u << n | 2u;   // (the scalar for component chains)
            }
        }
        i += len;
    }
    free(ptee);
    if (found != (umask | smask)) FAIL("outputs %#x are not float Output variables", (umask | smask) & ~found);
    // New ids for the types the module lacks
    uint32_t nb = bound, mk_t[2][5] = {{0}}, mk_p[2][5] = {{0}};
    for (int c = 0; c < 2; c++) for (int n = 1; n <= 4; n++) if (need[c] >> n & 1) {
        if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
        if (!p_out_int[c][n]) p_out_int[c][n] = mk_p[c][n] = nb++;
    }
    if ((need[0] && !t_ivec[0][1]) || (need[1] && !t_ivec[1][1])) FAIL("no scalar type");
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function, as in vka_spv_vin_retype)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 1; n <= 4; n++) if (mk_p[c][n]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][n], SCOutput, t_ivec[c][n]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_out_int[(cls[moved[k]] & 3) - 1][mcomp[k]], moved[k], SCOutput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t r = w[i + 2];
            if (r >= bound) FAIL("bad id");
            if (len != 5 || !(cls[w[i + 3]] & 16)) FAIL("an access chain of %u indexes into a retyped output", len - 4);
            cls[r] = (uint32_t)(c + 1);   // a component: pointer to the integer scalar
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_out_int[c][1];
            i += len; continue;
        }
        if (op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t p = w[i + 1], c = (cls[p] & 3) - 1, n = 1;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            uint32_t tmp = nb++;
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, w[i + 2]}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 2] = tmp;
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t p = w[i + 3], c = (cls[p] & 3) - 1, n = 1, ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped output (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(loc); free(ty);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(loc); free(ty); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_spec_freeze: Qualcomm's Adreno 840 driver (Vulkan 1.4, driver 2150932524) reads SubgroupLocalInvocationId as 0 in every invocation of a compute or mesh shader
// whose module has a specialization constant (any SpecId, used or not, with or without VkSpecializationInfo), and the subgroup masks derived from it (Eq/Ge/Gt/Le/Lt) as
// those of lane 0; the subgroup operations themselves (shuffle, ballot, scans) still use the real lanes, and pixel shaders are not affected. Such a module with its
// specialization constants made plain constants reads its lanes right: SpecId spec_id takes value (a bool one: nonzero is true), the others keep their defaults, and the SpecId
// decorations are dropped. A malloc'd copy (*out_nw words); NULL when the module reads no lane built-in or has no SpecId (nothing to do), or has a specialization constant
// composite or operation (not folded here)
static uint32_t *spec_fold(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, int any, size_t *out_nw) {
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    enum { MAXSPEC = 16 }; uint32_t sid[MAXSPEC], sval[MAXSPEC]; int ns = 0, lane = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return NULL;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecSpecId) { if (ns == MAXSPEC) return NULL; sid[ns] = w[i + 1]; sval[ns++] = w[i + 3]; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && (w[i + 3] == BISubgroupLocalInvocationId || (w[i + 3] >= BIEq && w[i + 3] <= BILt))) lane = 1;
        else if (op == OpSpecConstantComposite || op == OpSpecConstantOp) return NULL;
        i += len;
    }
    if ((!lane && !any) || !ns) return NULL;
    uint32_t *o = malloc(nw * 4); if (!o) return NULL;
    size_t n = 0; memcpy(o, w, 5 * 4); n = 5;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecSpecId) { i += len; continue; }
        memcpy(o + n, w + i, len * 4);
        if ((op == OpSpecConstantTrue || op == OpSpecConstantFalse || op == OpSpecConstant) && len >= 3) {
            int k = 0; while (k < ns && sid[k] != w[i + 2]) k++;
            int mine = k < ns && sval[k] == spec_id;
            if (op == OpSpecConstant) { o[n] = len << 16 | OpConstant; if (mine && len == 4) o[n + 3] = value; }
            else o[n] = len << 16 | (mine ? (value ? OpConstantTrue : OpConstantFalse) : op == OpSpecConstantTrue ? OpConstantTrue : OpConstantFalse);
        }
        n += len; i += len;
    }
    *out_nw = n; return o;
}
uint32_t *vka_spv_spec_freeze(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, size_t *out_nw) { return spec_fold(w, nw, spec_id, value, 0, out_nw); }
uint32_t *vka_spv_spec_fold(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, size_t *out_nw) { return spec_fold(w, nw, spec_id, value, 1, out_nw); }

// vka_spv_img_retype: shader images and textures the translator types as float, bound to textures of an integer format. On Maxwell / Ampere a formatted surface access
// (SULD.P / SUST.P) and a texture fetch move 32-bit registers, and the bound texture's format decides how their bits are read and written: a float typed shader that packs RGB9E5
// or R11G11B10 texels into integer bits and stores them through an R32_UINT texture view writes those bits (Ocarina of Time's agl_ndsr_vr_light compute shader a335c1db6270c355),
// and one that samples an R16G16_UINT, R32_UINT or RGBA8_UINT view gets the integers in its registers. The translator knows an image's format and a texture's class only from
// the shader facts, and without them (no PC pairing) it declares every formatted image a float image of unknown format and every texture a float texture. Vulkan leaves another
// class than the view's undefined, and a float view of the same size in its place (vka_tex.c class_twin) converts: an R16G16 or R8G8B8A8 one as floats or normalized values,
// and even an R32 float view may flush the bits that make a denormal or NaN. So for a pipeline that binds integer textures there, the module's UniformConstant image and
// sampled image variables at set 0 bindings base + n (n in umask / smask) become images of uint / int sampled type, each read, fetch, sample or gather is bit-cast back to
// the float vector the body expects and each texel written is the bit-cast of its float vector: the bits pass unchanged, as on the Switch. Taken: non-arrayed bindings of an
// unknown-format float storage image, a float sampled image or a combined float image and sampler (not a depth image), and fixed descriptor arrays of buffer textures of one numeric class; any other use of them (a depth comparison, a sparse
// read, an atomic through a texel pointer, a copy, a call argument) refuses the module
enum { OpConstantNull = 46, OpTypeImage = 25, OpTypeSampledImage = 27, OpTypeArray = 28, OpSampledImage = 86, OpImageSampleImplicitLod = 87, OpImageSampleExplicitLod = 88,
       OpImageSampleProjImplicitLod = 91, OpImageSampleProjExplicitLod = 92, OpImageFetch = 95, OpImageGather = 96, OpImageRead = 98, OpImage = 100,
       OpImageQuerySizeLod = 103, OpImageQuerySize = 104, OpImageQueryLod = 105, OpImageQueryLevels = 106, OpImageQuerySamples = 107, SCUniformConstant = 0 };
static int texel_read_op(uint32_t op) {   // a read whose result is the texel vector (operand 3 the image or sampled image)
    return op == OpImageSampleImplicitLod || op == OpImageSampleExplicitLod || op == OpImageSampleProjImplicitLod || op == OpImageSampleProjExplicitLod
        || op == OpImageFetch || op == OpImageGather || op == OpImageRead;
}
uint32_t *vka_spv_img_retype(const uint32_t *w, size_t nw, uint32_t base, uint64_t umask, uint64_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *bind = NULL, *set = NULL, *ty = NULL, *rt = NULL, *ptee = NULL, *si_of = NULL, *limg = NULL; vec_t o = {0};
    // cls[id]: 1 uint / 2 int (bit 4: a retyped variable, else a loaded image; bit 5: a sampled image, bit 6: a descriptor array variable); ty[id]: components of a float scalar / vector type; rt[id]: an id's
    // result type; si_of[id]: the image type of sampled image type id
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no image, or an image both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(bind = calloc(bound, 4)) || !(set = calloc(bound, 4)) || !(ty = calloc(bound, 4)) || !(rt = calloc(bound, 4)) || !(ptee = calloc(bound, 4))
        || !(si_of = calloc(bound, 4)) || !(limg = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) bind[i] = set[i] = ~0u;
    enum { MAXIMG = 16 };
    struct { uint32_t f[8]; } img[MAXIMG]; uint32_t img_id[MAXIMG]; int nimg = 0;   // every OpTypeImage: its 8 operand words after the result (sampled type .. format)
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}};
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecBinding) bind[w[i + 1]] = w[i + 3]; else if (w[i + 2] == DecDescriptorSet) set[w[i + 1]] = w[i + 3]; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypeImage && len >= 9 && w[i + 1] < bound) { if (nimg == MAXIMG) FAIL("more than %d image types", MAXIMG); img_id[nimg] = w[i + 1]; memset(img[nimg].f, 0, 32); memcpy(img[nimg].f, w + i + 2, 7 * 4); nimg++; }
        else if (op == OpTypeSampledImage && len >= 3 && w[i + 1] < bound) si_of[w[i + 1]] = w[i + 2];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCUniformConstant && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        if ((i >= first_fn || op == OpConstant || op == OpConstantComposite || op == OpConstantNull || op == OpUndef) && len >= 3 && w[i + 1] < bound && w[i + 2] < bound
            && op != OpStore && op != OpImageWrite && op != OpDecorate && op != OpName && op != OpFunction) rt[w[i + 2]] = w[i + 1];
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The variables to retype: set 0, binding base + n of a mask, a pointer to a float, non-arrayed, unknown-format storage image (Sampled 2), a float sampled image (Sampled 1)
    // or a sampled image type of one (a combined image and sampler)
    enum { MAXV = 64 };
    uint32_t vid[MAXV], vimg[MAXV], length[MAXV]; int nv = 0; uint64_t found = 0;
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCUniformConstant && w[i + 2] < bound && w[i + 1] < bound) {
            uint32_t id = w[i + 2], b = bind[id];
            if (set[id] == 0 && b >= base && b - base < 64 && ((umask | smask) >> (b - base) & 1)) {
                uint32_t pt = ptee[w[i + 1]], count = 0;
                int k, comb;
                for (;;) {
                    comb = pt < bound && si_of[pt];
                    if (comb) pt = si_of[pt];
                    for (k = 0; k < nimg && img_id[k] != pt; k++) {}
                    if (k < nimg) break;
                    if (count) FAIL("binding %u is not an array of images", b);
                    for (size_t j = 5; j < first_fn; j += w[j] >> 16) {
                        if (w[j] == ((4u << 16) | OpTypeArray) && w[j + 1] == pt) {
                            pt = w[j + 2]; count = w[j + 3]; break;
                        }
                    }
                    if (!count) FAIL("binding %u is not an image or a fixed descriptor array", b);
                }
                const uint32_t *f = img[k].f;   // sampled type, dim, depth, arrayed, ms, sampled, format
                int storage = f[5] == 2 && f[6] == 0 && !comb, sampled = f[5] == 1 && f[2] != 1;
                if (f[0] != t_f32 || !(storage || sampled)) FAIL("binding %u is not a float storage image of unknown format or a float texture", b);
                if (count && f[1] != 5) FAIL("binding %u is an array of non-buffer images", b);
                if (nv == MAXV) FAIL("too many images");
                int c = umask >> (b - base) & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16 | (comb ? 32 : 0) | (count ? 64 : 0);
                limg[id] = (uint32_t)k + 1; length[nv] = count; vid[nv] = id; vimg[nv++] = (uint32_t)k;
                found |= 1ull << (b - base);
            }
        }
        i += len;
    }
    if (found != (umask | smask)) FAIL("bindings %#llx are not image or texture variables", (unsigned long long)((umask | smask) & ~found));
    // New ids: the integer scalar / vector types the module lacks, an integer twin of each image type taken (or the existing one), its sampled image type (for a texture),
    // and pointers to them
    uint32_t nb = bound, mk_t[2][5] = {{0}}, need[2] = {0};
    for (int k = 0; k < nv; k++) need[(cls[vid[k]] & 3) - 1] = 1;
    for (int c = 0; c < 2; c++) if (need[c]) for (int n = 1; n <= 4; n++) if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
    uint32_t twin[MAXIMG][2] = {{0}}, mk_twin[MAXIMG][2] = {{0}}, ptwin[MAXIMG][2] = {{0}}, mk_ptwin[MAXIMG][2] = {{0}};
    uint32_t stwin[MAXIMG][2] = {{0}}, mk_stwin[MAXIMG][2] = {{0}}, pstwin[MAXIMG][2] = {{0}}, mk_pstwin[MAXIMG][2] = {{0}};
    for (int k = 0; k < nv; k++) {
        int c = (cls[vid[k]] & 3) - 1, m = (int)vimg[k], comb = (cls[vid[k]] & 32) != 0;
        if (!twin[m][c]) {
            for (int j = 0; j < nimg; j++) if (img[j].f[0] == t_int[c] && t_int[c] && !memcmp(img[j].f + 1, img[m].f + 1, 6 * 4)) twin[m][c] = img_id[j];
            if (!twin[m][c]) twin[m][c] = mk_twin[m][c] = nb++;
            if (img[m].f[5] == 1) {   // a texture: its sampled image type (OpSampledImage of a separate one makes it too)
                for (uint32_t x = 0; x < bound && !mk_twin[m][c] && !stwin[m][c]; x++) if (si_of[x] == twin[m][c]) stwin[m][c] = x;
                if (!stwin[m][c]) stwin[m][c] = mk_stwin[m][c] = nb++;
            }
        }
        uint32_t (*pt)[2] = comb ? pstwin : ptwin, (*mk)[2] = comb ? mk_pstwin : mk_ptwin, pointee = comb ? stwin[m][c] : twin[m][c];
        if (pt[m][c]) continue;
        for (uint32_t p = 0; p < bound && !pt[m][c]; p++) if (ptee[p] == pointee && pointee < bound) pt[m][c] = p;
        if (!pt[m][c]) pt[m][c] = mk[m][c] = nb++;
    }
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int m = 0; m < nimg; m++) for (int c = 0; c < 2; c++) {
                if (mk_twin[m][c]) { uint32_t x[9] = {9u << 16 | OpTypeImage, mk_twin[m][c], t_ivec[c][1]}; memcpy(x + 3, img[m].f + 1, 6 * 4); if (!put_n(&o, x, 9)) FAIL("out of memory"); }
                if (mk_stwin[m][c]) { uint32_t x[3] = {3u << 16 | OpTypeSampledImage, mk_stwin[m][c], twin[m][c]}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
                if (mk_ptwin[m][c]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_ptwin[m][c], SCUniformConstant, twin[m][c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_pstwin[m][c]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_pstwin[m][c], SCUniformConstant, stwin[m][c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nv; k++) {
                uint32_t v = vid[k], m = vimg[k], c = (cls[v] & 3) - 1;
                uint32_t ptr = cls[v] & 32 ? pstwin[m][c] : ptwin[m][c];
                if (length[k]) {
                    uint32_t arr = nb++; ptr = nb++;
                    uint32_t types[] = {4u << 16 | OpTypeArray, arr, cls[v] & 32 ? stwin[m][c] : twin[m][c], length[k],
                                        4u << 16 | OpTypePointer, ptr, SCUniformConstant, arr};
                    if (!put_n(&o, types, 8)) FAIL("out of memory");
                }
                uint32_t x[] = {4u << 16 | OpVariable, ptr, v, SCUniformConstant};
                if (!put_n(&o, x, 4)) FAIL("out of memory");
            }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && w[i + 3] < bound && (cls[w[i + 3]] & 64) && w[i + 2] < bound) {
            uint32_t v = w[i + 3], dst = w[i + 2], c = (cls[v] & 3) - 1, m = limg[v] - 1;
            limg[dst] = limg[v]; cls[dst] = cls[v] & ~64u;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = cls[v] & 32 ? pstwin[m][c] : ptwin[m][c];
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && (cls[w[i + 3]] & 16) && w[i + 2] < bound) {
            uint32_t v = w[i + 3], c = (cls[v] & 3) - 1, m = limg[v] - 1;
            if (cls[v] & 64) FAIL("load of a whole descriptor array");
            cls[w[i + 2]] = (c + 1) | (cls[v] & 32); limg[w[i + 2]] = limg[v];
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = cls[v] & 32 ? stwin[m][c] : twin[m][c];
            i += len; continue;
        }
        if ((op == OpSampledImage || op == OpImage) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]] && w[i + 2] < bound) {   // a texture and a sampler combined, or the image of a combined one
            uint32_t x3 = w[i + 3], c = (cls[x3] & 3) - 1, m = limg[x3] - 1;
            if (!limg[x3] || (op == OpSampledImage) == ((cls[x3] & 32) != 0)) FAIL("opcode %u on a retyped image of the other kind (id %u)", op, x3);
            if (op == OpSampledImage && !stwin[m][c]) FAIL("a storage image combined with a sampler (id %u)", x3);
            cls[w[i + 2]] = (c + 1) | (op == OpSampledImage ? 32 : 0); limg[w[i + 2]] = m + 1;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = op == OpSampledImage ? stwin[m][c] : twin[m][c];
            i += len; continue;
        }
        if (texel_read_op(op) && len >= 5 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t c = (cls[w[i + 3]] & 3) - 1, ft = w[i + 1], r = w[i + 2], n = ft < bound ? ty[ft] : 0, tmp = nb++;
            if (!n) FAIL("a read of a retyped image into a non-float type %u", ft);
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op == OpImageWrite && len >= 4 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t c = (cls[w[i + 1]] & 3) - 1, tx = w[i + 3], ft = tx < bound ? rt[tx] : 0, n = ft && ft < bound ? ty[ft] : 0, tmp = nb++;
            if (!n) FAIL("a write of a non-float texel (id %u) into a retyped image", tx);
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, tx}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 3] = tmp;
            i += len; continue;
        }
        int query = op == OpImageQuerySize || op == OpImageQuerySizeLod || op == OpImageQueryLevels || op == OpImageQuerySamples || op == OpImageQueryLod;   // (the image operand only: their results are integers, or the LOD)
        if (!query && op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString
            && op != OpMemberDecorateString && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped image (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(bind); free(set); free(ty); free(rt); free(ptee); free(si_of); free(limg);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(bind); free(set); free(ty); free(rt); free(ptee); free(si_of); free(limg); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_instance: an instanced variant of a vertex or pixel shader (vka_draw.c's instanced runs, DM_VK_INSTANCE). Draws that repeat one mesh with only one uniform
// block's offset changed become one instanced draw: every read of the block at `binding` (the translator's vec4 data[4096] constant buffer) goes to data[i + d],
// d (vec4 units) a uint vertex input at location `loc`, fed per instance by the replay, and passed on as a flat uint output at the same location; in the pixel shader a
// flat uint input at `loc`. Checked against a Python reference built on SPIRV-Tools (for Donkey Kong Bananza's 14 most used
// pairs both give the same module byte for byte once reassembled, and spirv-val accepts it), made at pipeline time. Where a read of the block could not be moved (a chain with one index, a load of the whole
// block, the block handed to a function) this refuses the shader instead
enum { OpTypeVoid = 19, OpTypeForwardPointerX = 39, OpFunctionCall = 57, OpIAdd = 128, DecFlat = 14, BIInstanceIndex = 43 };
static int no_result(uint32_t op) {   // function-body instructions without a result type (the rest carry [type, result] in words 1-2)
    return op == OpStore || op == OpBranch || op == OpBranchConditional || op == OpSwitch || op == OpReturn || op == OpReturnValue || op == OpKill || op == OpUnreachable
        || op == OpSelectionMerge || op == OpLoopMerge || op == OpLabel || op == OpCopyMemory || op == OpCopyMemorySized || op == OpImageWrite || op == OpAtomicStore
        || op == OpTerminateInvocation || op == OpFunctionEnd || op == 224 || op == 225 || op == 8 || op == 317 || op == 5380 || op == 218 || op == 219;
}
uint32_t *vka_spv_instance(const uint32_t *w, size_t nw, uint32_t binding, uint32_t loc, size_t *out_nw, char *err, size_t errn) {
#undef FAIL
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *type_of = NULL; vec_t o = {0};
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(type_of = calloc(bound, 4))) { snprintf(err, errn, "out of memory"); return NULL; }
    // Pass 1: the stage and entry point, the block's variable, the int types, the places the additions go, the result type of every value an index can be
    int model = -1; uint32_t entry = 0, var = 0, t_u = 0, t_s = 0;
    size_t first_type = 0, first_dec = 0, first_fn = 0, last_gvar = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpEntryPoint && model < 0 && len >= 3) { model = (int)w[i + 1]; entry = w[i + 2]; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBinding && w[i + 3] == binding) var = w[i + 1];
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 3] == loc) FAIL("location %u is taken", loc);
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIInstanceIndex) FAIL("the shader reads its instance index");
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3] && !t_s) t_s = w[i + 1]; else if (!w[i + 3] && !t_u) t_u = w[i + 1]; }
        if (op == OpDecorate && !first_dec) first_dec = i;
        if (op >= OpTypeVoid && op < OpTypeForwardPointerX && !first_type) first_type = i;
        if (op == OpFunction && !first_fn) first_fn = i;
        if (op == OpVariable && !first_fn) last_gvar = i;
        if ((op == OpConstant || op == OpSpecConstant) && len >= 3 && w[i + 2] < bound) type_of[w[i + 2]] = w[i + 1];
        else if (first_fn && op != OpFunction && !no_result(op) && len >= 3 && w[i + 2] < bound) type_of[w[i + 2]] = w[i + 1];
        i += len;
    }
    if (model != 0 && model != 4) FAIL("only vertex and pixel shaders (execution model %d)", model);
    if (!var) FAIL("no variable at binding %u", binding);
    if (!first_type || !first_dec || !first_fn || !last_gvar) FAIL("no types, decorations, functions or global variables");
    // New ids in the tool's order: uint (when missing), the Input pointer, the input; for a vertex shader the Output pointer and the output
    uint32_t nid = bound, u_new = 0;
    if (!t_u) t_u = u_new = nid++;
    uint32_t p_in = nid++, v_in = nid++, p_out = 0, v_out = 0;
    if (model == 0) { p_out = nid++; v_out = nid++; }
    // Pass 2: the module with the additions; per function the input loaded once (after the entry block's variables) and every chain into the block moved by it
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int in_fn = 0, need_load = 0; uint32_t fn = 0, ld = 0, ldi = 0, moved = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == first_dec) {
            uint32_t d[] = {4u << 16 | OpDecorate, v_in, DecLocation, loc, 3u << 16 | OpDecorate, v_in, DecFlat};
            if (model == 0) { uint32_t dv[] = {4u << 16 | OpDecorate, v_in, DecLocation, loc, 4u << 16 | OpDecorate, v_out, DecLocation, loc, 3u << 16 | OpDecorate, v_out, DecFlat};
                              if (!put_n(&o, dv, 11)) FAIL("out of memory"); }
            else if (!put_n(&o, d, 7)) FAIL("out of memory");
        }
        if (op == OpFunction) { in_fn = 1; fn = w[i + 2]; need_load = 0; if (!put_n(&o, w + i, len)) FAIL("out of memory"); i += len; continue; }
        if (op == OpLabel && in_fn && !need_load && !ld) { need_load = 1; if (!put_n(&o, w + i, len)) FAIL("out of memory"); i += len; continue; }
        if (in_fn && need_load == 1 && op != OpVariable) {   // the entry block's loads, after its variables
            ld = nid++; ldi = t_s ? nid++ : 0;
            uint32_t l[] = {4u << 16 | OpLoad, t_u, ld, v_in}; if (!put_n(&o, l, 4)) FAIL("out of memory");
            if (ldi) { uint32_t b[] = {4u << 16 | OpBitcast, t_s, ldi, ld}; if (!put_n(&o, b, 4)) FAIL("out of memory"); }
            if (v_out && fn == entry) { uint32_t s[] = {3u << 16 | OpStore, v_out, ld}; if (!put_n(&o, s, 3)) FAIL("out of memory"); }
            need_load = 2;
        }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] == var) {
            if (len < 6) FAIL("a chain into the block with one index");
            uint32_t idx = w[i + 5], it = idx < bound ? type_of[idx] : 0, add = nid++;
            if (it != t_u && !(it == t_s && t_s)) FAIL("an index of a type other than a 32-bit int");
            uint32_t a[] = {5u << 16 | OpIAdd, it, add, idx, it == t_u ? ld : ldi}; if (!put_n(&o, a, 5)) FAIL("out of memory");
            size_t at = o.n; if (!put_n(&o, w + i, len)) FAIL("out of memory");
            o.w[at + 5] = add; moved++; i += len; continue;
        }
        if ((op == OpLoad && len >= 4 && w[i + 3] == var) || (op == OpStore && len >= 3 && w[i + 1] == var) || (op == OpCopyObject && len >= 4 && w[i + 3] == var)
            || ((op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain) && len >= 4 && w[i + 3] == var)) FAIL("the block used other than through chains");
        if (op == OpFunctionCall) for (uint32_t k = 4; k < len; k++) if (w[i + k] == var) FAIL("the block handed to a function");
        if (op == OpFunctionEnd) { in_fn = 0; ld = ldi = 0; }
        if (op == OpEntryPoint) {   // the interface gets the new variables
            size_t at = o.n; if (!put_n(&o, w + i, len) || !put(&o, v_in) || (v_out && !put(&o, v_out))) FAIL("out of memory");
            o.w[at] = (len + 1 + (v_out != 0)) << 16 | OpEntryPoint; i += len; continue;
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        if (i == first_type) {
            if (u_new) { uint32_t t[] = {4u << 16 | OpTypeInt, u_new, 32, 0}; if (!put_n(&o, t, 4)) FAIL("out of memory"); }
            uint32_t p[] = {4u << 16 | OpTypePointer, p_in, SCInput, t_u}; if (!put_n(&o, p, 4)) FAIL("out of memory");
            if (p_out) { uint32_t q[] = {4u << 16 | OpTypePointer, p_out, SCOutput, t_u}; if (!put_n(&o, q, 4)) FAIL("out of memory"); }
        }
        if (i == last_gvar) {
            uint32_t v[] = {4u << 16 | OpVariable, p_in, v_in, SCInput}; if (!put_n(&o, v, 4)) FAIL("out of memory");
            if (v_out) { uint32_t x[] = {4u << 16 | OpVariable, p_out, v_out, SCOutput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        i += len;
    }
    if (!moved) FAIL("no reads of the block");
    o.w[3] = nid;
    free(type_of); *out_nw = o.n; return o.w;
fail:
    free(type_of); free(o.w); return NULL;
#undef FAIL
}

uint32_t *vka_spv_point_size(const uint32_t *w, size_t nw, float size, size_t *out_nw, char *err, size_t errn) {
    enum { BIPointSize = 1 };
    vec_t o = {0}; const char *why = "out of memory"; err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    if (vka_spv_builtin(w, nw, BIPointSize)) return NULL;
    uint32_t t_f = 0, entry = 0, ptr = w[3], val = ptr + 1, var = ptr + 2, bits; memcpy(&bits, &size, 4);
    int state = 0, decorated = 0, declared = 0;   // state: 1 in the entry function, 2 past its first label, 3 stored
    if (!put_n(&o, w, 5)) goto fail;
    o.w[3] += 3;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { why = "bad instruction"; goto fail; }
        if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32) t_f = w[i + 1];
        if (op == OpDecorate && !decorated) { decorated = 1; if (!put_n(&o, (uint32_t[]){4u << 16 | OpDecorate, var, DecBuiltIn, BIPointSize}, 4)) goto fail; }
        if (op == OpFunction) {
            if (!declared) {
                declared = 1; if (!t_f || !entry || !decorated) { why = "no float type, entry point or decorations"; goto fail; }
                if (!put_n(&o, (uint32_t[]){4u << 16 | OpTypePointer, ptr, SCOutput, t_f, 4u << 16 | OpConstant, t_f, val, bits, 4u << 16 | OpVariable, ptr, var, SCOutput}, 12)) goto fail;
            }
            if (len >= 3 && w[i + 2] == entry) state = 1;
        } else if (state == 1 && op == OpLabel) state = 2;
        else if (state == 2 && op != OpVariable) { state = 3; if (!put_n(&o, (uint32_t[]){3u << 16 | OpStore, var, val}, 3)) goto fail; }
        size_t at = o.n; if (!put_n(&o, w + i, len)) goto fail;
        if (op == OpEntryPoint && !entry) {
            if (w[i + 1] != 0) { why = "not a vertex shader"; goto fail; }
            entry = w[i + 2]; if (!put(&o, var)) goto fail;
            o.w[at] = (len + 1) << 16 | OpEntryPoint;
        }
        i += len;
    }
    if (state != 3) { why = "no entry function"; goto fail; }
    *out_nw = o.n; return o.w;
fail:
    snprintf(err, errn, "%s", why); free(o.w); return NULL;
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
enum { OpTypeArrayL = 28, OpConstantNullL = 46, OpEmitVertexL = 218, OpEmitStreamVertexL = 220, OpMemberDecorateL = 72, BIPositionL = 0, DecComponentL = 2 };
typedef struct { const uint32_t *w; size_t n; uint32_t bound, *op, *a1, *a2, *a3; } spvmod_t;   // per id declared before the first function: its opcode and operands (smod_open)
static int smod_open(spvmod_t *m, const uint32_t *w, size_t n) {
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
static void smod_close(spvmod_t *m) { free(m->op); free(m->a1); free(m->a2); free(m->a3); }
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

// A pixel shader's colour outputs by location: the components it can write (bit c of comp[loc], loc < 8), for the colour write mask (vka_draw.c). A whole-variable store
// writes all of the variable's components, a chain with a constant index its component, any other use of the variable (a chain with a variable index, a copy, a call) all
// of them; a component the variable does not have (a vec3 output at an RGBA target) is never written. 0 = done; -1 when the module is not read (outputs split by Component
// decorations, not SPIR-V): the caller then masks nothing more than before
int vka_spv_fout_comps(const uint32_t *w, size_t nw, uint8_t comp[8], uint32_t *inputs) {
    enum { DecComponent = 2 };
    uint32_t in = 0;
    *inputs = 0;
    memset(comp, 0, 8);
    if (nw < 5 || w[0] != 0x07230203) return -1;
    uint32_t bound = w[3];
    uint32_t *loc = calloc(bound, 4), *ty = calloc(bound, 4), *ptee = calloc(bound, 4), *cval = calloc(bound, 4); uint8_t *isc = calloc(bound, 1), *var = calloc(bound, 1);
    int rc = -1;
    if (!loc || !ty || !ptee || !cval || !isc || !var) goto out;
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, ncomp_of[8] = {0}, var_of[8] = {0};
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) goto out;
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecLocation) loc[w[i + 1]] = w[i + 3]; else if (w[i + 2] == DecComponent) goto out; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && w[i + 1] < bound) ty[w[i + 1]] = 1;   // (an integer output: its components count the same)
        else if (op == OpTypeVector && len >= 4 && w[i + 2] < bound && ty[w[i + 2]] && w[i + 1] < bound) ty[w[i + 1]] = w[i + 3];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpConstant && len >= 4 && w[i + 2] < bound) { isc[w[i + 2]] = 1; cval[w[i + 2]] = w[i + 3]; }
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCInput && w[i + 2] < bound) {
            uint32_t l = loc[w[i + 2]];
            if (l < 32) in |= 1u << l;
        }
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 8 && n >= 1 && n <= 4) { var[id] = 1; var_of[l] = id; ncomp_of[l] = n; if (len > 4) comp[l] = (uint8_t)((1u << n) - 1); }   // (an initializer writes them all)
        }
        i += len;
    }
    (void)t_f32;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op != OpVariable && op != OpDecorate && op != OpMemberDecorate && op != OpName && op != OpEntryPoint && op != OpLoad && op != OpConstant && op > 17) {   // (not the literals of debug, mode and constant instructions)
            int chain = (op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5;
            for (uint32_t k = 1; k < len; k++) {
                uint32_t id = w[i + k]; if (id >= bound || !var[id]) continue;
                uint32_t l = loc[id], all = (1u << ncomp_of[l]) - 1;
                if (chain && k == 3) { uint32_t x = w[i + 4]; comp[l] |= (uint8_t)(x < bound && isc[x] && cval[x] < ncomp_of[l] ? 1u << cval[x] : all); }
                else comp[l] |= (uint8_t)all;
            }
        }
        i += len;
    }
    (void)var_of;
    *inputs = in;
    rc = 0;
out:
    free(loc); free(ty); free(ptee); free(cval); free(isc); free(var);
    return rc;
}

// vka_spv_pool_fb: texture-use feedback for the texture pool. A shader whose texture handle the translator could not trace to a slot reads the NVN texture pool, the
// update-after-bind sampled-image array at set 1 binding 0 (dmsh_abi_vk.h DMSH_VK_POOL_TEX_BINDING), at the handle's texture ID: agl / gsys lit materials read their
// lightmaps that way, from a handle in a material record in a storage buffer. The host cannot see those IDs (no draw binds them), so it could only make an image for every
// registered texture (DM_VK_EAGER_TEX=1: Ocarina of Time's 6,000 images, issue #97) or for none (the lightmaps read 0: black walls). With this rewrite the GPU says which:
// before each access chain into the pool it loads word id >> 5 of a storage buffer (set `fb_set` binding `fb_binding`, a Block of uint words) and, when bit id & 31 is
// clear, sets it with an atomic OR; vka_tex.c reads the bits back after each submission and makes the images of the IDs read. The same index read again in the same block
// gets no second test. In a loop header block (whose first instructions must stay the header's) the atomic OR is done without the test. The idea and the bitmap's layout
// follow Anka Native's texture-use feedback (MIT, copyright 2026 seedds and 2026 EddizEge: vk_android_spv.py tex_feedback), which rewrites the library's modules at build time; here
// the replay rewrites them at pipeline time, so no library changes. A pixel shader with a store loses its early depth test (its stores must not happen for fragments the
// test would kill): VKA_PFB_EARLY adds EarlyFragmentTests where that gives the same result, which the module decides here (no discard, demote or terminate, no depth, sample
// mask or stencil export, no other memory write; or one discard, the alpha test's under the alpha_spec constant, which the pipeline turns off) except for alpha to coverage
// and the alpha test, which the pipeline decides (vka_tex.c vka_tex_pfb_module gives a pipeline that needs late tests the module without the mode)
enum { PF_BitwiseAnd = 199, PF_ShiftRightLogical = 194, PF_ShiftLeftLogical = 196, PF_AtomicOr = 241, PF_Demote = 5380, PF_EarlyFragmentTests = 9, PF_DepthReplacing = 12,
       PF_BISampleMask = 20, PF_BIFragDepth = 22, PF_BIStencilRef = 5014, PF_Fragment = 4, PF_GLCompute = 5 };
// Word k of an instruction of opcode op (length len) is a literal, not an id, in the instructions a function body has that carry literals among ids (others: none)
static int pf_lit(uint32_t op, uint32_t k) {
    switch (op) {
    case OpExtInst: return k == 4;
    case OpLoad: return k >= 4;
    case OpStore: case 63: return k >= 3;           // (63, 64: OpCopyMemory, OpCopyMemorySized)
    case 64: return k >= 4;
    case 99: return k == 4;                         // OpImageWrite: its operands' mask
    case 79: return k >= 5;                         // OpVectorShuffle: its components
    case 81: return k >= 4;                         // OpCompositeExtract: its indices
    case 82: return k >= 5;                         // OpCompositeInsert
    case OpSelectionMerge: return k == 2;
    case OpLoopMerge: return k >= 3;
    case OpBranchConditional: return k >= 4;        // branch weights
    case OpSwitch: return k >= 3 && !((k - 3) & 1);
    case 87: case 88: case 91: case 92: case 95: case 98: return k == 5;   // image operands' mask (the operands after it are ids)
    case 89: case 90: case 93: case 94: case 96: case 97: return k == 6;
    default: return 0;
    }
}
static int pf_mem_write(uint32_t op) { return op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || (op >= 228 && op <= 242) || op == 5614 || op == 5615 || op == 6035; }
// Reads whose ID is known in an earlier block than theirs: the bitmap is asked right behind the ID, so the answer is there when the read's block ends. root: the value the ID
// comes from by single steps (a cast, a mask, a clamp with constants); step: those, done again there. Only the answer, one bool, lives on to the read. The load stays an
// ordinary one: through a read-only view the texture cache would answer "clear" for the rest of the pass and every pixel would write
enum { PH_MAX = 32, PH_STEPS = 6 };
typedef struct { size_t site, step[PH_STEPS]; uint32_t root, clr; int n, same; } pf_early;   // same: the entry whose answer it shares, else its own
static uint32_t pf_step(const uint32_t *x, const uint8_t *cst, uint32_t bound) {   // the one value x makes its result from, 0: not a single step
    uint32_t op = x[0] & 0xffff, len = x[0] >> 16, a = 0, b = 0;
    if ((op == OpBitcast || op == OpCopyObject) && len == 4) return x[3];
    if ((op == PF_BitwiseAnd || op == PF_ShiftRightLogical) && len == 5) a = x[3], b = x[4];
    else if (op == 12 && len == 7 && x[4] == 38) a = x[5], b = x[6];   // (GLSL.std.450 UMin)
    return b < bound && cst[b] ? a : 0;
}
static int pf_ahead(const uint32_t *w, size_t nw, size_t first_fn, const uint8_t *pool, pf_early *h) {
    uint32_t bound = w[3], blk = 0; int n = 0; size_t *at = calloc(bound, sizeof *at); uint32_t *in = calloc(bound, 4); uint8_t *cst = calloc(bound, 1);
    if (at && in && cst) for (size_t i = 5; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (i < first_fn) { if (op == OpConstant && len == 4 && x[2] < bound) cst[x[2]] = 1; continue; }
        if (op == OpLabel) { blk = x[1]; continue; }
        if (op == OpFunction || op == 55 || no_result(op) || len < 3 || x[2] >= bound) continue;   // (55: a parameter)
        at[x[2]] = i; in[x[2]] = blk;
        if ((op != OpAccessChain && op != OpInBoundsAccessChain) || len != 5 || x[3] >= bound || !pool[x[3]] || n == PH_MAX) continue;
        pf_early *e = h + n; *e = (pf_early){.site = i, .same = n}; uint32_t v = x[4];
        for (uint32_t p; v < bound && at[v] && in[v] == blk && e->n < PH_STEPS && (p = pf_step(w + at[v], cst, bound)); v = p) e->step[e->n++] = at[v];
        if (v >= bound || !at[v] || in[v] == blk || (w[at[v]] & 0xffff) == OpPhi) continue;
        e->root = v;
        for (int k = 0; k < n && e->same == n; k++) {
            int eq = h[k].root == v && h[k].n == e->n;
            for (int j = 0; eq && j < e->n; j++) { const uint32_t *a = w + h[k].step[j], *b = w + e->step[j]; uint32_t l = a[0] >> 16; eq = a[0] == b[0] && a[1] == b[1] && (l == 4 || (l == 7 ? a[3] == b[3] && a[4] == b[4] && a[6] == b[6] : a[4] == b[4])); }
            if (eq) e->same = h[k].same;
        }
        n++;
    }
    free(at); free(in); free(cst); return n;
}
static int pf_pass(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, const uint32_t *last, uint32_t *rec, vec_t *o,
                   int *sites, int *early, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t bound = w[3], nb = bound;
    uint32_t *psc = calloc(bound, 4), *rt = calloc(bound, 4), *dset = malloc(bound * 4), *dbind = malloc(bound * 4), *ity = calloc(bound, 4), *bi = calloc(bound, 4), *vsc = calloc(bound, 4);
    uint8_t *pool = calloc(bound, 1);
    if (!psc || !rt || !dset || !dbind || !ity || !bi || !vsc || !pool) FAIL("out of memory");
    memset(dset, 0xff, bound * 4); memset(dbind, 0xff, bound * 4);
    uint32_t t_u32 = 0, t_bool = 0, p_uni_u32 = 0, model = UINT32_MAX;
    const uint32_t scb = w[1] >= 0x10300 ? SCStorageBuffer : SCUniform, blk = w[1] >= 0x10300 ? 2u : DecBufferBlock;   // (1.3 on: StorageBuffer and Block; before: Uniform and BufferBlock)
    int vtx = 0, kill = 0, mem_writes = 0, has_early = 0, depth_mode = 0, nsites = 0, aspec = 0;
    size_t first_fn = nw, first_annot = nw, last_ep = nw;
    for (size_t i = 5; i < nw;) {   // what the rewrite needs: types, the pool's variables, the sites, and whether a pixel shader's tests can run early
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpEntryPoint && len >= 3) { last_ep = i; if (model == UINT32_MAX) model = w[i + 1]; else if (model != w[i + 1]) FAIL("entry points of two execution models"); if (w[i + 1] >= 1 && w[i + 1] <= 3) vtx = 1; if (w[i + 1] == 0) vtx = 1; }
        else if (op == OpExecutionMode && len >= 3) { if (w[i + 2] == PF_EarlyFragmentTests) has_early = 1; if (w[i + 2] == PF_DepthReplacing || (w[i + 2] >= 14 && w[i + 2] <= 16)) depth_mode = 1; }
        else if (op == OpDecorate && len >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == DecDescriptorSet) dset[w[i + 1]] = w[i + 3];
            else if (w[i + 2] == DecBinding) dbind[w[i + 1]] = w[i + 3];
            else if (w[i + 2] == DecBuiltIn) bi[w[i + 1]] = w[i + 3] + 1;
            else if (w[i + 2] == DecSpecId && w[i + 3] == alpha_spec) aspec = 1;
        }
        else if (op == OpTypeInt && len >= 4 && w[i + 1] < bound) { ity[w[i + 1]] = w[i + 2] | (w[i + 3] ? 0x100u : 0); if (w[i + 2] == 32 && !w[i + 3] && !t_u32) t_u32 = w[i + 1]; }
        else if (op == OpTypeBool && len >= 2 && !t_bool) t_bool = w[i + 1];
        else if ((op == OpTypePointer || op == OpTypeForwardPointer) && len >= 3 && w[i + 1] < bound) {
            psc[w[i + 1]] = w[i + 2] + 1;
            if (op == OpTypePointer && len >= 4 && w[i + 2] == scb && w[i + 3] && w[i + 3] == t_u32 && !p_uni_u32) p_uni_u32 = w[i + 1];
        }
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound) { rt[w[i + 2]] = w[i + 1]; vsc[w[i + 2]] = w[i + 3] + 1; if (dset[w[i + 2]] == set && dbind[w[i + 2]] == tex_binding) pool[w[i + 2]] = 1; }
        else if ((op == OpConstant || op == OpSpecConstant || op == OpConstantNull || op == OpUndef) && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
        if (is_annot(op) && first_annot == nw) first_annot = i;
        if (op == OpFunction && first_fn == nw) first_fn = i;
        if (first_fn < nw) {   // a function's body
            if (op == OpKill || op == OpTerminateInvocation || op == PF_Demote) kill++;
            if (op == OpImageWrite) mem_writes = 1;
            else if (pf_mem_write(op) && len >= 2) { uint32_t p = op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == 228 ? w[i + 1] : len >= 4 ? w[i + 3] : 0;
                uint32_t sc = p < bound && rt[p] < bound && psc[rt[p]] ? psc[rt[p]] - 1 : SCUniform;   // (a pointer of unknown class: counted as memory)
                if (sc_mem(sc)) mem_writes = 1; }
            if (!no_result(op) && op != OpLabel && op != OpFunction && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
            else if (op == OpFunction && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
            int site = (op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && pool[w[i + 3]];
            if (site) {
                if (len != 5) FAIL("a texture pool access chain with %u indices", len - 4);
                uint32_t x = w[i + 4], t = x < bound ? rt[x] : 0;
                if (!t || t >= bound || (ity[t] & 0xff) != 32) FAIL("a texture pool index that is not a 32-bit integer");
                nsites++;
            }
            for (uint32_t k = 1; k < len; k++) if (w[i + k] < bound && pool[w[i + k]] && !(site && k == 3) && !pf_lit(op, k)) FAIL("the texture pool used by opcode %u, not a one-index access chain", op);
        }
        i += len;
    }
    if (!nsites) { free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool); return 0; }
    if (model == UINT32_MAX || first_fn == nw) FAIL("no entry point or function");
    if (vtx && !(flags & VKA_PFB_VTX_STORES)) FAIL("a vertex-pipeline stage on a device without vertexPipelineStoresAndAtomics");
    int exports = depth_mode;
    for (uint32_t id = 1; id < bound; id++) if (bi[id] && vsc[id] == SCOutput + 1 && (bi[id] - 1 == PF_BIFragDepth || bi[id] - 1 == PF_BISampleMask || bi[id] - 1 == PF_BIStencilRef)) exports = 1;
    // Early tests give the result late ones do: kind 1 always, kind 2 when the alpha test is off (its one discard, under the alpha_spec constant, the only one), 0 never
    int kind = model != PF_Fragment || has_early || exports || mem_writes ? 0 : !kill || (flags & VKA_PFB_KILL) ? 1 : kill == 1 && aspec ? 2 : 0;
    int add_early = (flags & VKA_PFB_EARLY) && kind;
    if (first_annot > first_fn) first_annot = first_fn;
    // New ids, in the same order in both passes: missing types, the buffer's types and variable, the constants; then each site's
    uint32_t mk_u32 = t_u32 ? 0 : nb++, mk_bool = t_bool ? 0 : nb++; if (!t_u32) t_u32 = mk_u32; if (!t_bool) t_bool = mk_bool;
    uint32_t mk_pu = p_uni_u32 && !mk_u32 ? 0 : nb++; if (mk_pu) p_uni_u32 = mk_pu;
    uint32_t rta = nb++, st = nb++, pst = nb++, fbv = nb++, c0 = nb++, c1 = nb++, c5 = nb++, c31 = nb++, cmask = nb++;
    if (!put_n(o, w, 5)) FAIL("out of memory");
    uint32_t cur_orig = 0, done[16]; int ndone = 0, in_fn = 0;
    pf_early ah[PH_MAX]; int nah = flags & VKA_PFB_AHEAD ? pf_ahead(w, nw, first_fn, pool, ah) : 0;
    // The bitmap's word (a pointer) and bit for the ID v of type ty
#define PF_WORD(v, ty, p_, bit_) do { uint32_t iu = (v); \
        if ((ty) != t_u32) { iu = nb++; uint32_t c_[] = {4u << 16 | OpBitcast, t_u32, iu, (v)}; if (!put_n(o, c_, 4)) FAIL("out of memory"); } \
        uint32_t m = nb++, wi = nb++, bt = nb++; bit_ = nb++; p_ = nb++; \
        uint32_t y_[] = {5u << 16 | PF_BitwiseAnd, t_u32, m, iu, cmask, 5u << 16 | PF_ShiftRightLogical, t_u32, wi, m, c5, 5u << 16 | PF_BitwiseAnd, t_u32, bt, m, c31, \
                         5u << 16 | PF_ShiftLeftLogical, t_u32, bit_, c1, bt, 6u << 16 | OpAccessChain, p_uni_u32, p_, fbv, c0, wi}; \
        if (!put_n(o, y_, sizeof y_ / 4)) FAIL("out of memory"); } while (0)
    enum { PF_LogicalOr = 166, PF_PEND = 32 }; struct { uint32_t p, bit, clr, x; } pend[PF_PEND]; int npend = 0;   // the block's reads whose bit is still to be set
    // Sets the bits of the waiting reads that are still clear, behind one branch
#define PF_FLUSH() do { \
    uint32_t any = pend[0].clr, a = nb++, l = nb++; \
    for (int k = 1; k < npend; k++) { uint32_t y[] = {5u << 16 | PF_LogicalOr, t_bool, nb, any, pend[k].clr}; any = nb++; if (!put_n(o, y, 5)) FAIL("out of memory"); } \
    uint32_t z[] = {3u << 16 | OpSelectionMerge, l, 0, 4u << 16 | OpBranchConditional, any, a, l, 2u << 16 | OpLabel, a}; if (!put_n(o, z, sizeof z / 4)) FAIL("out of memory"); \
    for (int k = 0; k < npend; k++) { \
        if (pend[k].x) PF_WORD(pend[k].x, rt[pend[k].x], pend[k].p, pend[k].bit); \
        uint32_t bit = pend[k].bit; \
        if (npend > 1) { uint32_t y[] = {6u << 16 | OpSelect, t_u32, nb, pend[k].clr, bit, c0}; bit = nb++; if (!put_n(o, y, 6)) FAIL("out of memory"); } \
        uint32_t y[] = {7u << 16 | PF_AtomicOr, t_u32, nb++, pend[k].p, c1, c0, bit}; if (!put_n(o, y, 7)) FAIL("out of memory"); \
    } \
    uint32_t e[] = {2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l}; if (!put_n(o, e, 4)) FAIL("out of memory"); \
    npend = 0; if (rec && cur_orig < bound) rec[cur_orig] = l; \
    } while (0)
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (op == OpEntryPoint && w[1] >= 0x10400) {   // SPIR-V 1.4 on: every global variable the entry point uses is in its interface
            if (!put(o, (len + 1) << 16 | OpEntryPoint) || !put_n(o, in + 1, len - 1) || !put(o, fbv)) FAIL("out of memory");
            if (i == last_ep && add_early) { uint32_t x[] = {3u << 16 | OpExecutionMode, in[2], PF_EarlyFragmentTests}; if (!put_n(o, x, 3)) FAIL("out of memory"); }
            i += len; continue;
        }
        if (i == first_annot) {
            uint32_t x[] = {4u << 16 | OpDecorate, rta, DecArrayStride, 4, 3u << 16 | OpDecorate, st, blk, 5u << 16 | OpMemberDecorate, st, 0, DecOffset, 0,
                            4u << 16 | OpDecorate, fbv, DecDescriptorSet, fb_set, 4u << 16 | OpDecorate, fbv, DecBinding, fb_binding};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (i == first_fn) {
            if (mk_u32) { uint32_t x[] = {4u << 16 | OpTypeInt, mk_u32, 32, 0}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_bool) { uint32_t x[] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(o, x, 2)) FAIL("out of memory"); }
            if (mk_pu) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pu, scb, t_u32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {3u << 16 | OpTypeRuntimeArray, rta, t_u32, 3u << 16 | OpTypeStruct, st, rta, 4u << 16 | OpTypePointer, pst, scb, st,
                            4u << 16 | OpVariable, pst, fbv, scb, 4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1,
                            4u << 16 | OpConstant, t_u32, c5, 5, 4u << 16 | OpConstant, t_u32, c31, 31, 4u << 16 | OpConstant, t_u32, cmask, 0xFFFFFu};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (op == OpFunction) in_fn = 1;
        else if (op == OpFunctionEnd) in_fn = 0;
        if (op == OpEntryPoint && i == last_ep && add_early) {   // (before 1.4: the mode after the last entry point)
            if (!put_n(o, in, len)) FAIL("out of memory");
            uint32_t x[] = {3u << 16 | OpExecutionMode, in[2], PF_EarlyFragmentTests}; if (!put_n(o, x, 3)) FAIL("out of memory");
            i += len; continue;
        }
        // With VKA_PFB_AHEAD the block's bits are tested together at its end (or before a demote, which would make the invocation a helper, whose stores do not happen): a branch behind each load made the
        // driver wait for that load before the next texture read. Pixel shaders of Ocarina of Time waited 2.9 times as long with a branch a read (ir3's estimate), Kirby Air Riders' 2.0
        if (npend && (op == OpSelectionMerge || is_term(op) || op == PF_Demote || op == 57 /* OpFunctionCall: may discard */ || npend == PF_PEND)) {
            PF_FLUSH();
        }
        if (op == OpLabel) { cur_orig = in[1]; ndone = 0; if (!put_n(o, in, len)) FAIL("out of memory"); i += len; continue; }
        if (op == OpPhi && last) {   // a parent block that was split ends in its last piece
            if (!put_n(o, in, 3)) FAIL("out of memory");
            for (uint32_t k = 3; k + 1 < len; k += 2) { uint32_t par = in[k + 1]; if (!put(o, in[k]) || !put(o, par < bound && last[par] ? last[par] : par)) FAIL("out of memory"); }
            i += len; continue;
        }
        if (in_fn && (op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && in[3] < bound && pool[in[3]]) {
            uint32_t x = in[4]; int seen = 0;
            for (int k = 0; k < ndone; k++) if (done[k] == x) seen = 1;
            if (!seen) {
                if (ndone < 16) done[ndone++] = x;
                (*sites)++;
                int header = 0;
                for (size_t j = i; j < nw;) { uint32_t oj = w[j] & 0xffff; if (oj == OpLoopMerge) header = 1; if (is_term(oj)) break; j += w[j] >> 16; }
                const pf_early *q = NULL; for (int k = 0; k < nah && !header; k++) if (ah[k].site == i) q = ah + ah[k].same;
                uint32_t p = 0, bit = 0; if (!q) PF_WORD(x, rt[x], p, bit);
                if (q) { pend[npend].x = x; pend[npend++].clr = q->clr; }
                else if (header) { uint32_t r = nb++, z[] = {7u << 16 | PF_AtomicOr, t_u32, r, p, c1, c0, bit}; if (!put_n(o, z, 7)) FAIL("out of memory"); }   // (scope Device, semantics None)
                else {
                    uint32_t old = nb++, has = nb++, clr = nb++;
                    uint32_t z[] = {4u << 16 | OpLoad, t_u32, old, p, 5u << 16 | PF_BitwiseAnd, t_u32, has, old, bit, 5u << 16 | OpIEqual, t_bool, clr, has, c0};
                    if (!put_n(o, z, sizeof z / 4)) FAIL("out of memory");
                    pend[npend].x = 0; pend[npend].p = p; pend[npend].bit = bit; pend[npend++].clr = clr;
                    if (!(flags & VKA_PFB_AHEAD)) PF_FLUSH();   // a branch a read, as ever: other code would make every game's pipelines new
                }
            }
        }
        if (!put_n(o, in, len)) FAIL("out of memory");
        i += len;
        if (nah && in_fn && !no_result(op) && len >= 3 && op != OpFunction) for (int k = 0; k < nah; k++) {
            pf_early *q = ah + k; if (q->same != k || q->root != in[2]) continue;
            uint32_t v = q->root, t = in[1], p, bit, old, has;
            for (int j = q->n; j-- > 0;) {
                const uint32_t *y = w + q->step[j]; uint32_t l = y[0] >> 16, id = nb++, a = l == 7 ? 5 : 3;
                for (uint32_t c = 0; c < l; c++) if (!put(o, c == 2 ? id : c == a ? v : y[c])) FAIL("out of memory");
                t = y[1]; v = id;
            }
            PF_WORD(v, t, p, bit); old = nb++; has = nb++; q->clr = nb++;
            uint32_t z[] = {4u << 16 | OpLoad, t_u32, old, p, 5u << 16 | PF_BitwiseAnd, t_u32, has, old, bit, 5u << 16 | OpIEqual, t_bool, q->clr, has, c0};
            if (!put_n(o, z, sizeof z / 4)) FAIL("out of memory");
        }
    }
    o->w[3] = nb;
    if (early) *early = add_early ? kind : 0;
    free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool);
    return 1;
fail:
    free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool);
    return -1;
#undef PF_WORD
#undef PF_FLUSH
#undef FAIL
}
uint32_t *vka_spv_pool_fb(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, size_t *out_nw, int *sites, int *early, char *err, size_t errn) {
    int s0 = 0, e0 = 0; if (!sites) sites = &s0; if (!early) early = &e0;
    *sites = 0; *early = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t *rec = calloc(w[3], 4); vec_t o = {0};
    if (!rec) { snprintf(err, errn, "out of memory"); return NULL; }
    int r = pf_pass(w, nw, set, tex_binding, fb_set, fb_binding, flags, alpha_spec, NULL, rec, &o, sites, early, err, errn);
    if (r <= 0) { free(rec); free(o.w); *sites = 0; return NULL; }   // (0: no pool read, err empty)
    free(o.w); o = (vec_t){0}; *sites = 0;
    r = pf_pass(w, nw, set, tex_binding, fb_set, fb_binding, flags, alpha_spec, rec, NULL, &o, sites, early, err, errn);
    free(rec);
    if (r <= 0) { free(o.w); *sites = 0; return NULL; }
    *out_nw = o.n;
    return o.w;
}

// vka_spv_input_remap: a pixel shader drawn behind another stage than the one it was made for. A depth-only prepass whose own mesh modules Qualcomm's driver draws wrong
// is drawn with its colour pass's mesh module instead (vka_draw.c mesh_cut, profile mesh_prepass_cut): that module writes the values the prepass's pixel shader reads at
// other locations, and some not at all. So each user Input variable at location L (L < 16) moves to location (map >> 4L) & 0xf, or, where that nibble is 0xf, becomes a
// Private vec4 holding (0, 0, 0, 1): what Maxwell reads for a generic attribute no earlier stage writes, and what a vertex shader's padded outputs give (vk_android_spv.py
// init_outputs). Its decorations go, and before SPIR-V 1.4 it leaves the entry point's interface; access chains into it are retyped as Private pointers
uint32_t *vka_spv_input_remap(const uint32_t *w, size_t nw, uint64_t map, size_t *out_nw, uint32_t *moved, uint32_t *consts, char *err, size_t errn) {
    *moved = *consts = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], ver = w[1];
    uint32_t *loc = calloc(bound, 4), *ptr_sc = calloc(bound, 4), *ptr_to = calloc(bound, 4), *var_ty = calloc(bound, 4);
    uint8_t *kind = calloc(bound, 1);   // 1 an Input variable with a location, 2 a built-in, 4 a constant input (or a pointer into one), 8 a moved input
    vec_t o = {0}; char *e = err;
    if (!loc || !ptr_sc || !ptr_to || !var_ty || !kind) { snprintf(e, errn, "out of memory"); goto fail; }
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_v4f = 0;
    for (size_t i = 5; i < nw;) {   // pass 1: types, Input variables, their locations
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { snprintf(e, errn, "bad instruction at word %zu", i); goto fail; }
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecLocation) loc[w[i + 1]] = w[i + 3]; else if (w[i + 2] == 11) kind[w[i + 1]] |= 2; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && !t_f32) t_f32 = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 2] == t_f32 && t_f32 && w[i + 3] == 4 && !t_v4f) t_v4f = w[i + 1];
        else if (op == OpTypePointer && len >= 4 && w[i + 1] < bound) { ptr_sc[w[i + 1]] = w[i + 2]; ptr_to[w[i + 1]] = w[i + 3]; }
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound && w[i + 3] == SCInput) var_ty[w[i + 2]] = w[i + 1];
        i += len;
    }
    uint16_t taken = 0;
    for (uint32_t v = 0; v < bound; v++) {
        if (!var_ty[v] || (kind[v] & 2)) continue;
        if (loc[v] >= 16) { snprintf(e, errn, "input %u at location %u (%s)", v, loc[v], loc[v] == ~0u ? "none" : "past 15"); goto fail; }
        uint32_t to = (uint32_t)(map >> (4 * loc[v])) & 0xf;
        if (to == 0xf) {
            if (ptr_to[var_ty[v]] != t_v4f || !t_v4f) { snprintf(e, errn, "input at location %u is not a float vec4", loc[v]); goto fail; }
            kind[v] |= 4; (*consts) |= 1u << loc[v];
        } else {
            if (taken >> to & 1) { snprintf(e, errn, "two inputs moved to location %u", to); goto fail; }
            taken |= (uint16_t)(1u << to);
            if (to != loc[v]) { kind[v] |= 8; (*moved) |= 1u << loc[v]; loc[v] = to; }
        }
    }
    if (!*consts && !*moved) { e[0] = 0; goto fail; }
    // Pass 2: pointers derived from a constant input (access chains into it), and refusals: a pointer to it stored, copied, passed or selected
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && (kind[w[i + 3]] & 4)) {
            if (ptr_sc[w[i + 1]] != SCInput) { snprintf(e, errn, "access chain %u into a constant input with a pointer of another storage class", w[i + 2]); goto fail; }
            kind[w[i + 2]] |= 4;
            continue;
        }
        uint32_t from = op == 62 /*OpStore*/ || op == 63 /*OpCopyMemory*/ ? 1 : op == 57 /*OpFunctionCall*/ ? 4 : op == 83 /*OpCopyObject*/ || op == 67 /*OpPtrAccessChain*/ ? 3
                      : op == 245 /*OpPhi*/ || op == 169 /*OpSelect*/ ? 3 : 0;
        for (uint32_t k = from; from && k < len; k++) if (w[i + k] < bound && (kind[w[i + k]] & 4)) { snprintf(e, errn, "a constant input's pointer used by opcode %u", op); goto fail; }
    }
    // New ids: a Private pointer per pointee a constant input or a chain into one has, the constants 0.0, 1.0 and (0, 0, 0, 1)
    uint32_t nb = bound, priv_of[8][2], npriv = 0;   // [pointee, Private pointer]
    for (uint32_t v = 0; v < bound; v++) {
        if (!(kind[v] & 4)) continue;
        if (!var_ty[v] || (kind[v] & 2)) continue;
        uint32_t pt = ptr_to[var_ty[v]]; int f = 0; for (uint32_t k = 0; k < npriv; k++) f |= priv_of[k][0] == pt;
        if (!f) { if (npriv == 8) { snprintf(e, errn, "too many pointee types"); goto fail; } priv_of[npriv][0] = pt; priv_of[npriv++][1] = nb++; }
    }
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && w[i + 2] < bound && (kind[w[i + 2]] & 4)) {
            uint32_t pt = ptr_to[w[i + 1]]; int f = 0;
            for (uint32_t k = 0; k < npriv; k++) f |= priv_of[k][0] == pt;
            if (!f) { if (npriv == 8) { snprintf(e, errn, "too many pointee types"); goto fail; } priv_of[npriv][0] = pt; priv_of[npriv++][1] = nb++; }
        }
    }
    uint32_t c0 = 0, c1 = 0, cc = 0;
    if (*consts) { c0 = nb++; c1 = nb++; cc = nb++; }
    // Pass 3: the module
    put_n(&o, w, 5); o.w[3] = nb;
    int decl_done = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpEntryPoint && ver < 0x00010400) {
            size_t at = o.n; if (!put(&o, 0)) goto oom;
            uint32_t k = 3; while (k < len && (w[i + k] & 0xff000000u) && (w[i + k] & 0xff) && (w[i + k] >> 8 & 0xff) && (w[i + k] >> 16 & 0xff)) k++;   // the name's words (a word with a zero byte ends it)
            k++; if (k > len) k = len;
            for (uint32_t j = 1; j < k; j++) if (!put(&o, w[i + j])) goto oom;
            for (uint32_t j = k; j < len; j++) if (!(w[i + j] < bound && (kind[w[i + j]] & 4) && var_ty[w[i + j]])) { if (!put(&o, w[i + j])) goto oom; }
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint;
        } else if ((op == OpDecorate || op == OpDecorateId || op == OpDecorateString) && len >= 3 && w[i + 1] < bound && (kind[w[i + 1]] & 4) && var_ty[w[i + 1]]) {
            /* dropped: a Private variable takes no interface decoration */
        } else if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound && (kind[w[i + 1]] & 8)) {
            if (!put_n(&o, w + i, 3) || !put(&o, loc[w[i + 1]])) goto oom;
        } else if (op == OpVariable && len >= 4 && w[i + 2] < bound && (kind[w[i + 2]] & 4) && var_ty[w[i + 2]]) {
            if (!decl_done) {   // the new types and constants, before the first constant input (its pointee types are declared before it)
                for (uint32_t k = 0; k < npriv; k++) { uint32_t x[] = {4u << 16 | OpTypePointer, priv_of[k][1], SCPrivate, priv_of[k][0]}; if (!put_n(&o, x, 4)) goto oom; }
                uint32_t x[] = {4u << 16 | OpConstant, t_f32, c0, 0, 4u << 16 | OpConstant, t_f32, c1, 0x3f800000u, 7u << 16 | OpConstantComposite, t_v4f, cc, c0, c0, c0, c1};
                if (!put_n(&o, x, sizeof x / 4)) goto oom;
                decl_done = 1;
            }
            uint32_t pp = 0; for (uint32_t k = 0; k < npriv; k++) if (priv_of[k][0] == ptr_to[w[i + 1]]) pp = priv_of[k][1];
            uint32_t x[] = {5u << 16 | OpVariable, pp, w[i + 2], SCPrivate, cc};
            if (!put_n(&o, x, 5)) goto oom;
        } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 2] < bound && (kind[w[i + 2]] & 4)) {
            uint32_t pp = 0; for (uint32_t k = 0; k < npriv; k++) if (priv_of[k][0] == ptr_to[w[i + 1]]) pp = priv_of[k][1];
            if (!put(&o, w[i]) || !put(&o, pp) || !put_n(&o, w + i + 2, len - 2)) goto oom;
        } else if (!put_n(&o, w + i, len)) goto oom;
        i += len;
    }
    free(loc); free(ptr_sc); free(ptr_to); free(var_ty); free(kind);
    *out_nw = o.n;
    return o.w;
oom:
    snprintf(e, errn, "out of memory");
fail:
    free(loc); free(ptr_sc); free(ptr_to); free(var_ty); free(kind); free(o.w);
    return NULL;
}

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
enum { RL_SCFunction = 7, RL_CompositeExtract = 81, RL_IMul = 132, RL_LogicalOr = 166, RL_LogicalAnd = 167, RL_UGreaterThan = 172, RL_UGreaterThanEqual = 174,
       RL_ULessThan = 176, RL_BitwiseAnd = 199, RL_EmitVertex = 218, RL_EndStreamPrimitive = 221, RL_ControlBarrier = 224, RL_MemoryBarrier = 225, RL_AtomicLoad = 227,
       RL_AtomicXor = 242, RL_MAXST = 4, RL_MAXMEM = 4, RL_MAXPRIV = 32, RL_MAXEXT = 16, RL_MAXCAST = 8 };
enum { RLC_FF0 = 9, RLC_ONES = 10, RLC_N = 11 };   // the uint constants G uses: 0..8 at their value, 0xff0, 0xffffffff
#define RLI(n, op) ((uint32_t)(n) << 16 | (uint32_t)(op))
#define RE(...) do { uint32_t x_[] = {__VA_ARGS__}; if (!put_n(o, x_, sizeof x_ / 4)) return 0; } while (0)
typedef struct { const uint32_t *w; size_t nw, first_fn; uint32_t bound, *at; } rl_mod;   // at[id]: the word where id is defined (0: nowhere)
typedef struct {   // the wide helper's facts: its function, types, physical pointer type and load, table, index variable, Private words and returned component
    uint32_t fn, ftype, ret, pt[2], pptr, vty, mem[RL_MAXMEM], nmem, tb, tp, c0, l, lptr, a, nst, st_t[RL_MAXST], st_j[RL_MAXST], st_k[RL_MAXST], r;
} rl_helper;
typedef struct { uint32_t t_bool, u32, v2, u64, c[RLC_N], k[6]; } rl_ids;
static uint32_t rl_w(const rl_mod *m, uint32_t id, uint32_t k) {   // word k of the instruction that defines id; 0 when there is none, or it is shorter
    if (id >= m->bound || !m->at[id]) return 0;
    const uint32_t *in = m->w + m->at[id]; return k < (in[0] >> 16) ? in[k] : 0;
}
static uint32_t rl_op(const rl_mod *m, uint32_t id) { return rl_w(m, id, 0) & 0xffff; }
static int rl_i32(const rl_mod *m, uint32_t t) { return rl_op(m, t) == OpTypeInt && rl_w(m, t, 2) == 32; }
static int rl_u32(const rl_mod *m, uint32_t t) { return rl_i32(m, t) && rl_w(m, t, 3) == 0; }
static int rl_v4u(const rl_mod *m, uint32_t t) { return rl_op(m, t) == OpTypeVector && rl_w(m, t, 3) == 4 && rl_u32(m, rl_w(m, t, 2)); }
static uint32_t rl_gvar(const rl_mod *m, uint32_t v) { return rl_op(m, v) == OpVariable && m->at[v] < m->first_fn ? rl_w(m, v, 3) : ~0u; }   // a module-level variable's storage class
static uint32_t rl_pointee(const rl_mod *m, uint32_t pt, uint32_t sc) { return rl_op(m, pt) == OpTypePointer && rl_w(m, pt, 2) == sc ? rl_w(m, pt, 3) : 0; }
static int rl_uses(const uint32_t *in, uint32_t id) {   // how many of a function body instruction's id operands are id
    uint32_t op = in[0] & 0xffff, len = in[0] >> 16, n = 0;
    for (uint32_t k = op == OpVariable ? 4 : no_result(op) ? 1 : 3; k < len; k++) n += in[k] == id && !pf_lit(op, k);
    return (int)n;
}
static uint32_t rl_params(const rl_mod *m, size_t a, size_t e, uint32_t pt[2], size_t *body) {   // a function's parameter count, the first two's types, where its body starts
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
#undef RLI

// vka_spv_fout_finite: a pixel shader's float colour outputs written as 0 where the value is NaN or infinite. Each store into an Output variable with a Location that is a
// float or a float vector (the whole variable, or one component through a one-index access chain) stores OpSelect(OpIsNan | OpIsInf, 0, value) instead, component-wise for
// a vector. For a shader named by the profile's fs_nan_zero: Ocarina of Time's ground mist (5ad65c0eefd09c7f) divides by a sum that is 0 where the mist's density is 0 and
// writes a NaN colour with alpha 0, which Adreno keeps in the scene colour and the later passes spread into a white cloud (docs/reference/shaders.md "A pixel shader that
// writes NaN with alpha 0 left a white cloud"). A malloc'd copy (*out_nw words, *sites the stores rewritten); NULL with err empty when the module has no such store,
// NULL with the reason in err when an output is used in a way this does not rewrite (an access chain of more than one index, a pointer handed on)
// clear_only: only where the same output's alpha is 0, which is all the console's rule needs: its driver sets SET_BLEND_FLOAT_OPTION_ZERO_TIMES_ANYTHING_IS_ZERO at start
// (the stream it sends first holds 0x80010670), so such a colour adds nothing under an alpha blend there. Any other NaN or infinity stays as the shader wrote it. Red, green
// and blue stores move behind the alpha store of their block, whose value they test; the translator writes every output that way, so a whole-vector store is left alone
enum { OpIsNan = 156, OpIsInf = 157, OpLogicalOr = 166, OpLogicalAnd = 167, OpFOrdEqual = 180 };
uint32_t *vka_spv_fout_finite(const uint32_t *w, size_t nw, int clear_only, size_t *out_nw, int *sites, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *loc = NULL, *ty = NULL, *ptee = NULL, *cst = NULL, *var = NULL; vec_t o = {0};   // cls[id]: the components (1..4) a store through this pointer writes; ty[type id]: a float type's components
    if (err && errn) err[0] = 0;
    if (sites) *sites = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(cls = calloc(bound, 4)) || !(loc = calloc(bound, 4)) || !(ty = calloc(bound, 4)) || !(ptee = calloc(bound, 4)) ||
        !(cst = calloc(bound, 4)) || !(var = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_bool = 0, t_fvec[5] = {0}, t_bvec[5] = {0};
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; t_fvec[1] = t_f32; }
        else if (op == OpConstant && len == 4 && w[i + 2] < bound) cst[w[i + 2]] = w[i + 3];
        else if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) { ty[w[i + 1]] = w[i + 3]; t_fvec[w[i + 3]] = w[i + 1]; }
            if (w[i + 2] == t_bool && t_bool) t_bvec[w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound && first_fn == nw) {
            uint32_t pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (n && loc[w[i + 2]] != ~0u) cls[w[i + 2]] = n | 16;   // (a built-in output such as FragDepth has no Location: left as it is)
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    // The stores to rewrite, and the uses this does not follow
    uint32_t need = 0; int nsites = 0;   // need: bit n = a store of n components
    for (size_t i = first_fn; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            if (len != 5 || !(cls[w[i + 3]] & 16) || (cls[w[i + 3]] & 7) < 2 || w[i + 2] >= bound) FAIL("an access chain of %u indexes into a colour output", len - 4);
            cls[w[i + 2]] = 1;   // one component: a pointer to the float
            var[w[i + 2]] = w[i + 3]; cst[w[i + 2]] = w[i + 4] < bound ? cst[w[i + 4]] : ~0u;   // and which one, of which output
        }
        else if (op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            if (clear_only && !var[w[i + 1]]) { i += len; continue; }   // a whole vector
            need |= 1u << (cls[w[i + 1]] & 7); nsites++;
        }
        else if (op == OpFunctionCall || op == OpImageTexelPointer || op == OpCopyMemory || op == OpCopyMemorySized || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain ||
                 op == OpCopyObject || op == OpSelect || op == OpPhi || op == OpReturnValue || (op >= 227 && op <= 242))
            for (uint32_t k = 1; k < len; k++) if (w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u hands on a colour output's pointer (id %u)", op, w[i + k]);
        i += len;
    }
    if (!nsites) { free(cls); free(loc); free(ty); free(ptee); free(cst); free(var); return NULL; }   // (err empty: nothing to do)
    // New ids: the bool types the module lacks, and a null constant per float type stored
    uint32_t nb = bound, mk_bool = 0, mk_bvec[5] = {0}, zero[5] = {0}; size_t pend[32]; int npend = 0, done = 0;
    if (!t_bool) t_bool = mk_bool = nb++;
    for (int n = 2; n <= 4; n++) if ((need >> n & 1) && !t_bvec[n]) t_bvec[n] = mk_bvec[n] = nb++;
    t_bvec[1] = t_bool;
    for (int n = 1; n <= 4; n++) if (need >> n & 1) { if (!t_fvec[n]) FAIL("no float type of %d components", n); zero[n] = nb++; }
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {   // the new types and constants go right before the first function
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            for (int n = 2; n <= 4; n++) if (mk_bvec[n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_bvec[n], t_bool, (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            for (int n = 1; n <= 4; n++) if (zero[n]) { uint32_t x[3] = {3u << 16 | OpConstantNull, t_fvec[n], zero[n]}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
        }
        if (clear_only && i >= first_fn) {
            int st = op == OpStore && len >= 3 && w[i + 1] < bound && var[w[i + 1]], alpha = st && cst[w[i + 1]] == 3, end = (op >= 246 && op <= 255 && op != OpLabel) || op == OpFunctionCall || (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]);
            if (st && !alpha && npend < 32) { pend[npend++] = i; i += len; continue; }
            uint32_t clear = 0; int left = 0;
            for (int k = 0; k < npend && (alpha || end); k++) {   // the waiting colour stores: behind their alpha's value, or unchanged at the block's end or before a read
                const uint32_t *q = w + pend[k]; uint32_t v = q[2], ql = q[0] >> 16;
                if (alpha && var[q[1]] != var[w[i + 1]]) { pend[left++] = pend[k]; continue; }
                if (alpha) {
                    if (!clear) { clear = nb++; uint32_t x[5] = {5u << 16 | OpFOrdEqual, t_bool, clear, w[i + 2], zero[1]}; if (!put_n(&o, x, 5)) FAIL("out of memory"); }
                    uint32_t a = nb++, b = nb++, c = nb++, d = nb++; v = nb++; done++;
                    uint32_t x[24] = {4u << 16 | OpIsNan, t_bool, a, q[2], 4u << 16 | OpIsInf, t_bool, b, q[2], 5u << 16 | OpLogicalOr, t_bool, c, a, b,
                                      5u << 16 | OpLogicalAnd, t_bool, d, c, clear, 6u << 16 | OpSelect, t_f32, v, d, zero[1], q[2]};
                    if (!put_n(&o, x, 24)) FAIL("out of memory");
                }
                if (!put_n(&o, q, ql)) FAIL("out of memory");
                o.w[o.n - ql + 2] = v;
            }
            if (alpha || end) npend = left;
        }
        else if (i >= first_fn && op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t n = cls[w[i + 1]] & 7, a = nb++, b = nb++, c = nb++, d = nb++;
            uint32_t x[19] = {4u << 16 | OpIsNan, t_bvec[n], a, w[i + 2], 4u << 16 | OpIsInf, t_bvec[n], b, w[i + 2], 5u << 16 | OpLogicalOr, t_bvec[n], c, a, b,
                              6u << 16 | OpSelect, t_fvec[n], d, c, zero[n], w[i + 2]};
            if (!put_n(&o, x, 19) || !put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 2] = d;
            i += len; continue;
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    if (clear_only) nsites = done;
    o.w[3] = nb;
    free(cls); free(loc); free(ty); free(ptee); free(cst); free(var);
    if (!nsites) { free(o.w); return NULL; }
    if (sites) *sites = nsites;
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(loc); free(ty); free(ptee); free(cst); free(var); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_i64_ptr: physical storage buffer pointers made without 64-bit integers. The translator makes a raw global memory access's pointer from the address's two
// 32-bit words: OpCompositeConstruct uvec2 (lo, hi), OpBitcast to a 64-bit integer, OpConvertUToPtr. That is the only 64-bit integer such a module has, yet it
// declares Int64 for it, which a device that reports shaderInt64 = 0 does not take (Qualcomm's 512.676 on the Adreno 740 refuses most such pipelines with -13).
// SPV_KHR_physical_storage_buffer lets OpBitcast make the pointer from the uvec2 itself, component 0 the low word as the 64-bit bitcast read it, so Int64, the
// 64-bit integer types and those bitcasts go and each OpConvertUToPtr of one becomes an OpBitcast of its uvec2. A module that uses a 64-bit integer for anything
// else (arithmetic, a constant, a load, a phi, atomics) is refused and used as it is; so is one where the scan cannot tell an id from a literal (the safe side)
enum { I64_Capability = 17, I64_CapInt64 = 11, I64_CapInt64Atomics = 12, I64_CapInt64ImageEXT = 5016, I64_TypeInt = 21, I64_TypeVector = 23,
       I64_CompositeConstruct = 80, I64_ConvertUToPtr = 120, I64_Bitcast = 124, I64_Name = 5, I64_Decorate = 71, I64_DecorateId = 332, I64_DecorateString = 5632 };
static int i64_lit(uint32_t op, uint32_t k) {   // word k of an instruction of opcode op is a literal (a string, number or enumerant), for this scan
    switch (op) {
    case 3: case 4: case 7: case 10: case 11: case 14: case 15: case 16: case 17: case 330: return 1;   // source, strings, extensions, memory model, entry point, modes, capabilities
    case 5: case 6: case 8: return k >= 2;   // OpName, OpMemberName, OpLine
    case 21: case 22: return k >= 2;         // OpTypeInt, OpTypeFloat
    case 23: case 24: return k == 3;         // OpTypeVector, OpTypeMatrix: the count
    case 25: return k >= 3;                  // OpTypeImage
    case 32: case 39: return k == 2;         // OpTypePointer, OpTypeForwardPointer: the storage class
    case 52: case 54: return k == 3;         // OpSpecConstantOp: the opcode; OpFunction: the control
    case 43: case 50: return k >= 3;         // OpConstant, OpSpecConstant
    case 59: return k == 3;                  // OpVariable: the storage class
    case 63: return k >= 3;                  // OpCopyMemory: memory operands
    case 64: return k >= 4;                  // OpCopyMemorySized
    case 71: case 72: case 5632: case 5633: return k >= 2;   // the decorations and their literals
    case 342: return k == 4;                 // OpGroupNonUniformBallotBitCount: the group operation
    default: return (op >= 349 && op <= 364 && k == 4) || pf_lit(op, k);   // the group operation of a subgroup reduction
    }
}
uint32_t *vka_spv_i64_ptr(const uint32_t *w, size_t nw, size_t *out_nw, int *sites, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint8_t *t64 = NULL, *u32 = NULL, *v2 = NULL, *cast = NULL; uint32_t *src = NULL, *ty = NULL; vec_t o = {0};
    *sites = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    int cap = 0;
    for (size_t i = 5; i < nw;) {   // the capabilities lead the module
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { snprintf(err, errn, "bad instruction at word %zu", i); return NULL; }
        if (op != I64_Capability) break;
        if (len >= 2 && (w[i + 1] == I64_CapInt64Atomics || w[i + 1] == I64_CapInt64ImageEXT)) { snprintf(err, errn, "64-bit atomics or images"); return NULL; }
        cap |= len >= 2 && w[i + 1] == I64_CapInt64;
        i += len;
    }
    if (!cap) return NULL;   // nothing to do
    uint32_t bound = w[3];
    t64 = calloc(bound, 1); u32 = calloc(bound, 1); v2 = calloc(bound, 1); cast = calloc(bound, 1); src = calloc(bound, 4); ty = calloc(bound, 4);
    if (!t64 || !u32 || !v2 || !cast || !src || !ty) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {   // the integer types, the two-word vectors, the type of each constructed composite
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == I64_TypeInt && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == 64) t64[w[i + 1]] = 1; else if (w[i + 2] == 32) u32[w[i + 1]] = 1; }
        else if (op == I64_TypeVector && len >= 4 && w[i + 1] < bound && w[i + 2] < bound && u32[w[i + 2]] && w[i + 3] == 2) v2[w[i + 1]] = 1;
        else if (op == I64_CompositeConstruct && len >= 3 && w[i + 2] < bound) ty[w[i + 2]] = w[i + 1];
        i += len;
    }
    for (size_t i = 5; i < nw; i += w[i] >> 16) {   // the 64-bit bitcasts, each of a constructed pair of 32-bit words
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op != I64_Bitcast || len != 4 || w[i + 1] >= bound || !t64[w[i + 1]]) continue;
        uint32_t a = w[i + 2], v = w[i + 3];
        if (a >= bound || v >= bound || ty[v] >= bound || !v2[ty[v]]) FAIL("a 64-bit bitcast of something other than a constructed pair of 32-bit words");
        cast[a] = 1; src[a] = v;
    }
#define I64_DROPPED(op, len, i) ((((op) == I64_TypeInt || (op) == I64_Bitcast) && (len) >= 2 && w[(i) + 1] < bound && t64[w[(i) + 1]]) \
        || (((op) == I64_Name || (op) == I64_Decorate || (op) == I64_DecorateId || (op) == I64_DecorateString) && (len) >= 2 && w[(i) + 1] < bound && (t64[w[(i) + 1]] || cast[w[(i) + 1]])))
    for (size_t i = 5; i < nw; i += w[i] >> 16) {   // any other use of a 64-bit integer type or of such a bitcast refuses
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (I64_DROPPED(op, len, i)) continue;
        if (op == I64_ConvertUToPtr && len == 4 && w[i + 3] < bound && cast[w[i + 3]]) { (*sites)++; continue; }
        for (uint32_t k = 1; k < len; k++) if (w[i + k] < bound && (t64[w[i + k]] || cast[w[i + k]]) && !i64_lit(op, k)) FAIL("a 64-bit integer used by opcode %u", op);
    }
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if ((op == I64_Capability && len == 2 && w[i + 1] == I64_CapInt64) || I64_DROPPED(op, len, i)) continue;
        if (op == I64_ConvertUToPtr && len == 4 && w[i + 3] < bound && cast[w[i + 3]]) {
            uint32_t x[4] = {4u << 16 | I64_Bitcast, w[i + 1], w[i + 2], src[w[i + 3]]};
            if (!put_n(&o, x, 4)) FAIL("out of memory");
            continue;
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
    }
#undef I64_DROPPED
    free(t64); free(u32); free(v2); free(cast); free(src); free(ty);
    *out_nw = o.n; return o.w;
fail:
    free(t64); free(u32); free(v2); free(cast); free(src); free(ty); free(o.w); *sites = 0;
    return NULL;
#undef FAIL
}

// vka_spv_fair: Adreno's default wave scheduling does not promise every resident wave a turn, and a shader whose workgroups wait for one another needs that promise: a group
// polling memory for work another group is still to publish (Unreal's Nanite culling) can keep the publisher from ever running, and the dispatch never ends. The Switch's
// GPUs schedule fairly, so games rely on it. Turnip turns its round-robin mode on for a compute module that carries dxil-spirv's NonSemantic quirk 15 (SIGNAL_CONCURRENT_WORKGROUP),
// which other drivers may ignore. A module gets it when a loop holds an atomic that only reads (a load, or an add, subtract, or, xor of 0: a poll) or a compare-exchange
// against a constant (taking a lock or an empty slot). A compare-exchange against a value just read is lock-free and needs no promise. Round-robin mode limits the waves
// resident at once, so modules without such a loop stay as they are. A malloc'd copy (*out_nw words), or NULL when there is nothing to do.
// The Adreno 7xx parts that need the 8-wave limit make Turnip end the process when a workgroup with a barrier has more waves than that, so a barrier across more than
// 8 waves of 64 (the narrowest) leaves the module as it is. ponytail: loops are read in block order within one function, so an atomic in a function called from the loop is not seen. The translator inlines its atomics
static int fair_waits(const uint32_t *w, size_t nw, uint32_t *voidty) {
    enum { MAXLOOP = 64, FAIR_GROUP_MAX = 8 * 64 };
    uint32_t bound = w[3], merge[MAXLOOP]; int depth = 0, compute = 0, waits = 0, barrier = 0; uint64_t group = 1;
    if (!bound || bound > (1u << 22)) return 0;
    uint8_t *k = calloc(bound, 1); if (!k) return 0;   // 1 a constant, 2 the constant 0
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i;
        if (!len || i + len > nw) { waits = 0; break; }
        if (op == OpEntryPoint && len >= 3 && a[1] == 5) compute = 1;
        else if (op == 16 && len == 6 && a[2] == 17) group = (uint64_t)a[3] * a[4] * a[5];              // OpExecutionMode LocalSize
        else if (op == 331 && len == 6 && a[2] == 38) group = UINT64_MAX;                         // OpExecutionModeId LocalSizeId: not known here
        else if (op == 224) barrier = 1;                                                           // OpControlBarrier
        else if (op == 19 && len == 2) *voidty = a[1];                                             // OpTypeVoid
        else if (op == 43 && len == 4 && a[2] < bound) k[a[2]] = a[3] ? 1 : 2;                     // OpConstant
        else if (op == 46 && len == 3 && a[2] < bound) k[a[2]] = 2;                                // OpConstantNull
        else if (op == OpFunction) { if (!compute) break; depth = 0; }
        else if (op == 246 && len >= 4) { if (depth < MAXLOOP) merge[depth++] = a[1]; }            // OpLoopMerge
        else if (op == 248 && len == 2) { for (int d = depth; d-- > 0;) if (merge[d] == a[1]) { depth = d; break; } }   // OpLabel
        else if (depth && op == 227) waits = 1;                                                    // OpAtomicLoad
        else if (depth && len == 7 && (op == 234 || op == 235 || op == 241 || op == 242) && a[6] < bound && k[a[6]] == 2) waits = 1;
        else if (depth && op == 230 && len == 9 && a[8] < bound && k[a[8]]) waits = 1;              // OpAtomicCompareExchange
        i += len;
    }
    free(k); return waits && !(barrier && group > FAIR_GROUP_MAX);
}
uint32_t *vka_spv_round_even(const uint32_t *w, size_t nw, int which, size_t *out_nw) {
    static const char ext[] = "SPV_KHR_float_controls"; enum { EXTW = sizeof ext / 4 + 1, OpExtension = 10, OpMemoryModel = 14, OpExecutionMode = 16, OpCapability = 17, OpConvertSToF = 111, OpConvertUToF = 112, OpFConvert = 115, PackHalf2x16 = 58, CapRTE = 4467, ModeRTE = 4462 };
    *out_nw = 0; if (nw < 5 || w[0] != 0x07230203) return NULL;
    uint32_t std450 = 0, half = 0, full = 0; int has = 0;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, n = w[i] >> 16; if (!n || i + n > nw) return NULL;
        if (op == OpExecutionMode && n >= 3 && (w[i + 2] == ModeRTE || w[i + 2] == ModeRTE + 1)) return NULL;   // it says how already
        if (op == 11 && n == 6 && !memcmp(w + i + 2, "GLSL.std.450", 13)) std450 = w[i + 1];
        if (op == OpTypeFloat && w[i + 2] == 16) half = w[i + 1];
        if (op == OpTypeFloat && w[i + 2] == 32) full = w[i + 1];
        if ((op == OpExtInst && n > 4 && std450 && w[i + 3] == std450 && w[i + 4] == PackHalf2x16) || (op == OpFConvert && half && w[i + 1] == half)) has |= 1;
        if ((op == OpConvertSToF || op == OpConvertUToF) && full && w[i + 1] == full) has |= 2;
    }
    if (!(has &= which)) return NULL;
    const uint32_t cap[2] = {2 << 16 | OpCapability, CapRTE}; uint32_t extension[1 + EXTW] = {(1 + EXTW) << 16 | OpExtension}; memcpy(extension + 1, ext, sizeof ext);
    vec_t o = {0}; int ok = put_n(&o, w, 5) && put_n(&o, cap, 2), extended = 0, entries = 0, moded = 0;
    for (size_t i = 5; ok && i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (!extended && op != OpCapability) { ok = put_n(&o, extension, 1 + EXTW); extended = 1; }
        if (entries && !moded && op != OpEntryPoint) {   // behind the last entry point: the mode for each
            for (size_t j = 5; ok && j < i; j += w[j] >> 16) if ((w[j] & 0xffff) == OpEntryPoint) for (int b = 0; ok && b < 2; b++) if (has >> b & 1) { const uint32_t mode[4] = {4 << 16 | OpExecutionMode, w[j + 2], ModeRTE, 16u << b}; ok = put_n(&o, mode, 4); }
            moded = 1; }
        entries |= op == OpEntryPoint; ok = ok && put_n(&o, w + i, w[i] >> 16);
    }
    if (!ok || !moded) { free(o.w); return NULL; }
    *out_nw = o.n; return o.w;
}
uint32_t *vka_spv_fair(const uint32_t *w, size_t nw, size_t *out_nw) {
    static const char ext[] = "SPV_KHR_non_semantic_info", set[] = "NonSemantic.dxil-spirv.quirks";
    enum { EXTW = sizeof ext / 4 + 1, SETW = sizeof set / 4 + 1, SIGNAL_CONCURRENT_WORKGROUP = 15 };
    uint32_t voidty = 0; *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203 || !fair_waits(w, nw, &voidty) || !voidty) return NULL;
    uint32_t head[1 + EXTW + 2 + SETW] = {(1 + EXTW) << 16 | 10}, sig[5] = {5 << 16 | OpExtInst, voidty, w[3] + 1, w[3], SIGNAL_CONCURRENT_WORKGROUP};
    memcpy(head + 1, ext, sizeof ext); head[1 + EXTW] = (2 + SETW) << 16 | 11; head[2 + EXTW] = w[3]; memcpy(head + 3 + EXTW, set, sizeof set);
    vec_t o = {0}; int imported = 0, signalled = 0, ok = put_n(&o, w, 5);
    for (size_t i = 5; ok && i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (!imported && (op == 11 || op == 14)) { ok = put_n(&o, head, sizeof head / 4); imported = 1; }   // before the first OpExtInstImport or OpMemoryModel
        if (!signalled && op == OpFunction) { ok = ok && put_n(&o, sig, 5); signalled = 1; }
        ok = ok && put_n(&o, w + i, w[i] >> 16);
    }
    if (!ok || !imported || !signalled) { free(o.w); return NULL; }
    o.w[3] += 2; *out_nw = o.n; return o.w;
}
uint32_t *vka_spv_centroid(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    uint32_t *o = NULL; size_t n = 5;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(o); return NULL; }
        int mark = op == 71 && len == 3 && w[i + 2] == 16;   // OpDecorate, Centroid
        if (mark && !o) { if (!(o = malloc(nw * 4))) return NULL; memcpy(o, w, i * 4); }
        if (o && !mark) memcpy(o + n, w + i, len * 4);
        if (!mark) n += len;
        if (op == OpFunction) { if (!o) return NULL; memcpy(o + n, w + i + len, (nw - i - len) * 4); n += nw - i - len; break; }   // (no decorations after the first function)
        i += len;
    }
    if (o) *out_nw = n;
    return o;
}
// A word of a constant buffer is read as buffer[w >> 2][w & 3]. For an array of records (bone * 48 + 40) >> 2 the component w & 3 is the same for every record, but a
// compiler that does not see it reads the whole vec4 and picks the component with a chain of compares and selects (Turnip's ir3: up to a hundred such reads in a skinned
// vertex shader, and spills). Here the low bits of every 32-bit scalar integer are followed through adds, multiplies, shifts and masks, all exact modulo 2^32, and a
// result with all 32 known becomes a copy of its constant. Specialization constants, phis, selects and loads count as unknown; nothing else of the module changes
static uint32_t lb_zeros(uint32_t n, uint32_t v) { return v ? (uint32_t)__builtin_ctz(v) : n; }   // the known trailing zeros of a value whose low n bits are v
static int lb_op(uint32_t op, uint32_t len) { return (op == 124 && len == 4) || (len == 5 && (op == 128 || op == 130 || op == 132 || op == 194 || op == 196 || op == 199)); }
uint32_t *vka_spv_lowbits(const uint32_t *w, size_t nw, size_t *out_nw, int *folds) {
    *out_nw = 0; *folds = 0;
    if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return NULL;
    uint32_t bound = w[3], *val = calloc(bound, 4); uint8_t *bits = calloc(bound, 1), *is32 = calloc(bound, 1);
    vec_t c = {0}, b = {0}, o = {0}; size_t fn = 0;
    if (!val || !bits || !is32) goto fail;
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (!len || i + len > nw) goto fail;
        i += len;
        if (op == OpFunction && !fn) fn = i - len;
        if (op == OpTypeInt && len == 4 && x[1] < bound) is32[x[1]] = x[2] == 32;
        if (len < 3 || x[1] >= bound || x[2] >= bound || !is32[x[1]]) continue;
        if (op == OpConstant && len == 4) { bits[x[2]] = 32; val[x[2]] = x[3]; }
        else if (op == OpConstantNull) bits[x[2]] = 32;
        if (!fn || !lb_op(op, len) || x[3] >= bound || (len == 5 && x[4] >= bound)) continue;
        uint32_t n = bits[x[3]], v = val[x[3]], k = len == 5 ? bits[x[4]] : 0, u = len == 5 ? val[x[4]] : 0;
        if (op == 128 || op == 130) { n = n < k ? n : k; v = op == 128 ? v + u : v - u; }
        else if (op == 132) { uint32_t p = n + lb_zeros(k, u), q = k + lb_zeros(n, v); n = p < q ? p : q; v *= u; }
        else if (op == 194 || op == 196) {
            if (k < 32 || u > 31) continue;
            if (op == 196) { n += u; v <<= u; } else { n = n == 32 ? 32 : n > u ? n - u : 0; v >>= u; }
        } else if (op == 199) {   // a bit is known where both are, or where one is known to be 0
            if (n < k) { uint32_t t = n; n = k; k = t; t = v; v = u; u = t; }
            while (k < n && !(v >> k & 1)) k++;
            n = k; v &= u;
        }
        if (n > 32) n = 32;
        bits[x[2]] = (uint8_t)n; val[x[2]] = n == 32 ? v : v & ((1u << n) - 1);
        if (n == 32 && (bits[x[3]] < 32 || (len == 5 && bits[x[4]] < 32))) (*folds)++;   // the driver's compiler does constants alone itself
    }
    if (!*folds) goto fail;
    for (size_t i = fn; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t len = x[0] >> 16;
        if (!lb_op(x[0] & 0xffff, len) || x[1] >= bound || x[2] >= bound || !is32[x[1]] || bits[x[2]] != 32) { if (!put_n(&b, x, len)) goto fail; continue; }
        size_t k = 0; while (k < c.n && (c.w[k + 1] != x[1] || c.w[k + 3] != val[x[2]])) k += 4;
        uint32_t id = bound + (uint32_t)(k / 4);
        if ((k == c.n && !put_n(&c, (uint32_t[]){4 << 16 | OpConstant, x[1], id, val[x[2]]}, 4)) || !put_n(&b, (uint32_t[]){4 << 16 | OpCopyObject, x[1], x[2], id}, 4)) goto fail;
    }
    if (!put_n(&o, w, fn) || !put_n(&o, c.w, c.n) || !put_n(&o, b.w, b.n)) { free(o.w); o.w = NULL; goto fail; }
    o.w[3] = bound + (uint32_t)(c.n / 4); *out_nw = o.n;
fail:
    if (!o.w) *folds = 0;
    free(val); free(bits); free(is32); free(c.w); free(b.w); return o.w;
}
// A vertex module that reads game memory through pointers does it for every attribute at its top, as the game's own compiler scheduled it, and holds up to 80 vec4s at
// once: more than Turnip has registers, and its scheduler does not move a load across what lies between. Here each value goes right before its first user of the same
// block, starting from the stores, calls and branches, which keep their order. That is safe because such a module writes nothing but its own variables (anything else
// and it is left alone) and loads of those keep their order too. Other modules gained nothing from it (1,900 vertex shaders of three games: as often a little worse)
static int sv_pure(const uint32_t *x, uint32_t glsl) {
    uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
    if (op == 12) return len >= 5 && glsl && x[3] == glsl && x[4] != 35 && x[4] != 51;   // (Modf and Frexp write through a pointer)
    return len >= 4 && (op == 65 || op == 66 || (op >= 79 && op <= 84) || (op >= 109 && op <= 124) || (op >= 126 && op <= 152) || (op >= 154 && op <= 191) || (op >= 194 && op <= 205));
}
uint32_t *vka_spv_sink(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return NULL;
    uint32_t bound = w[3], glsl = 0, *sc = calloc(bound, 4), *ptr = calloc(bound, 4), *at = calloc(bound, 4), *stack = malloc(nw * 8); uint8_t *done = calloc(nw, 1);   // sc: a pointer type's class + 1; ptr: a pointer's; at: where a value that may move is made
    vec_t o = {0}; size_t blk = 0, fn = 0; int vertex = 0, phys = 0, ok = 0;
    if (!sc || !ptr || !at || !stack || !done) goto out;
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (!len || i + len > nw) goto out;
        if (op == 15) { if (vertex || len < 3 || x[1] != 0) goto out; vertex = 1; }
        else if (op == 11 && len == 6 && !memcmp(x + 2, "GLSL.std.450", 13)) glsl = x[1];
        else if (op == 32 && len == 4 && x[1] < bound) sc[x[1]] = x[2] + 1;
        else if (op == OpFunction) fn = 1;
        if (len >= 3 && x[1] < bound && x[2] < bound && sc[x[1]] && op != OpFunction) ptr[x[2]] = sc[x[1]];   // (an instruction with a pointer type first makes a pointer)
        if (op == 63 || op == 64 || op == 99 || (op >= 224 && op <= 242) || (op >= 318 && op <= 319)) goto out;   // copies, image writes, barriers, atomics
        if (op == 62) { uint32_t c = len >= 3 && x[1] < bound ? ptr[x[1]] : 0; if (c != 3 + 1 && c != 6 + 1 && c != 7 + 1) goto out; }
        if (op == 61 && len >= 4 && x[2] < bound && x[3] < bound) {
            uint32_t c = ptr[x[3]] - 1; phys |= c == 5349;
            if ((c == 0 || c == 1 || c == 2 || c == 9 || c == 12 || c == 5349) && !(len > 4 && x[4] & 1)) at[x[2]] = (uint32_t)i;   // (not a volatile one)
        } else if (fn && sv_pure(x, glsl) && x[2] < bound) at[x[2]] = (uint32_t)i;
        i += len;
    }
    if (!vertex || !phys || !put_n(&o, w, 5)) goto out;
    for (size_t i = 5, end; i < nw; i = end) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16; end = i + len;
        if (op == 248) blk = i;
        if (!blk) { if (!put_n(&o, x, len)) goto out; continue; }
        if (len >= 3 && x[2] < bound && at[x[2]] == i) continue;   // a value: placed by its first user
        size_t n = 0; stack[n++] = (uint32_t)i; stack[n++] = 1;
        if (op == 246 || op == 247) { if (end >= nw) goto out; end += w[end] >> 16; }   // a merge and its branch stay together: both go last
        for (size_t u = i; u < end && op != 245; u += w[u] >> 16) {   // (a phi's values come from the blocks before)
            if (u != i) { stack[0] = (uint32_t)u; stack[1] = 1; n = 2; }
            while (n) {
                const uint32_t *y = w + stack[n - 2]; uint32_t k = stack[n - 1], yl = y[0] >> 16;
                while (k < yl && (y[k] >= bound || at[y[k]] < blk || at[y[k]] >= stack[n - 2] || done[at[y[k]]])) k++;   // made in this block, before its user, not placed yet
                stack[n - 1] = k + 1;
                if (k < yl) { stack[n++] = at[y[k]]; stack[n++] = 1; done[at[y[k]]] = 1; continue; }
                if (n > 2 && !put_n(&o, y, yl)) goto out;
                n -= 2;
            }
        }
        if ((op >= 249 && op <= 255) || op == 246 || op == 247) {   // the block's end: values only later blocks use, then the end itself
            for (size_t v = blk; v < i; v += w[v] >> 16) {
                if ((w[v] >> 16) < 3 || w[v + 2] >= bound || at[w[v + 2]] != v || done[v]) continue;
                n = 0; stack[n++] = (uint32_t)v; stack[n++] = 1; done[v] = 1;
                while (n) {
                    const uint32_t *y = w + stack[n - 2]; uint32_t k = stack[n - 1], yl = y[0] >> 16;
                    while (k < yl && (y[k] >= bound || at[y[k]] < blk || at[y[k]] >= stack[n - 2] || done[at[y[k]]])) k++;
                    stack[n - 1] = k + 1;
                    if (k < yl) { stack[n++] = at[y[k]]; stack[n++] = 1; done[at[y[k]]] = 1; continue; }
                    if (!put_n(&o, y, yl)) goto out;
                    n -= 2;
                }
            }
            blk = 0;
        }
        if (!put_n(&o, x, (uint32_t)(end - i))) goto out;
    }
    ok = o.n == nw && memcmp(o.w, w, nw * 4);
out:
    if (!ok) { free(o.w); o.w = NULL; } else *out_nw = o.n;
    free(sc); free(ptr); free(at); free(stack); free(done); return o.w;
}
#include "vka_spv_early.inc"
#include "vka_spv_vstore.inc"
#include "vka_spv_rawgroup.inc"
#include "vka_spv_wordidx.inc"
#include "vka_spv_widecb.inc"
#include "vka_spv_demote.inc"
#include "vka_spv_first.inc"
#include "vka_spv_intuse.inc"
#include "vka_spv_rows.inc"
#include "vka_spv_samesize.inc"
#include "vka_spv_narrow.inc"
#include "vka_spv_corners.inc"
#include "vka_spv_vpswizzle.inc"
#include "vka_spv_flat.inc"
