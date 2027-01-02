// SPIR-V rewrites the replay makes at pipeline time (plain C, no Vulkan: unit-tested on the Mac by runtime/tests/t_android_spvpatch.c).
//
// vka_spv_vin_retype: vertex inputs fed integer formats. The translator declares every vertex input a vec4 of floats (the library's vin_types say float for all of
// Donkey Kong Bananza's 65,846 inputs) and a shader that uses one as integer bits bit-casts it. On Maxwell an attribute of an integer format (UINT8 … SINT32) puts the
// integer, widened by its own sign, into the 32-bit register the shader reads, so those bits are what the bit-cast must see (bone indices, packed data). Vulkan gives a float
// input only a float, normalized or scaled format, and a USCALED stand-in hands the shader the bits of 5.0 instead of 5. So for a pipeline whose integer attributes feed float
// inputs, the vertex module is rewritten: those inputs become uvec4 / ivec4 (Input variables of the integer vector type), and each load of one, or of a component through an
// access chain, is followed by an OpBitcast back to the float type the body expects. The bits are then Maxwell's, and the attribute keeps its own integer format.
// A location in both masks is an integer the state asks to convert (NVN's *32_UI2F and *32_I2F, which have no Vulkan format): an ivec4 whose loads go through OpConvertSToF.
#include "vka_spvpatch_parts.h"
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
int vka_spv_pixel_cuts(const uint32_t *w, size_t nw) {
    enum { DepthReplacing = 12, ScInput = 1, ScOutput = 3, ScPrivate = 6, ScFunction = 7 }; int cuts = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > nw) return VKA_CUTS_ALL;
    uint8_t *own = calloc(w[3], 1);   // pointers to the invocation's own variables: a store through any other reaches memory
    if (!own) return VKA_CUTS_ALL;
    for (size_t i = 5; i < nw && cuts < VKA_CUTS_ALL;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { cuts = VKA_CUTS_ALL; break; }
        if (op == 252 || op == 4416 || op == 5380) cuts += cuts < VKA_CUTS_WRITE - 1;   // OpKill, OpTerminateInvocation, OpDemoteToHelperInvocation
        else if (op == 16 && len >= 3 && w[i + 2] == DepthReplacing) cuts = VKA_CUTS_ALL;   // OpExecutionMode
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] >= 18 && w[i + 3] <= 20) cuts = VKA_CUTS_ALL;   // SampleId, SamplePosition, SampleMask
        else if (op == 59 && len >= 4 && w[i + 2] < w[3]) own[w[i + 2]] = w[i + 3] == ScOutput || w[i + 3] == ScPrivate || w[i + 3] == ScFunction;   // OpVariable
        else if ((op == 65 || op == 66) && len >= 4 && w[i + 2] < w[3] && w[i + 3] < w[3]) own[w[i + 2]] = own[w[i + 3]];   // OpAccessChain, OpInBoundsAccessChain
        else if ((op == 62 && (len < 3 || w[i + 1] >= w[3] || !own[w[i + 1]])) || op == 99 || op == 63 || op == 64   // OpStore, OpImageWrite, OpCopyMemory(Sized)
                 || (op >= 228 && op <= 235) || op == 242 || op == 6035) cuts = VKA_CUTS_WRITE;   // atomics but the load and those a repeat changes nothing in: minimum, maximum, and, or (236 to 241)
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
// vka_spv_subgroup_single: subgroup operations in a stage the device has none for. The Adreno 840 lists subgroup operations for the fragment and compute stages only
// (VkPhysicalDeviceSubgroupProperties::supportedStages 0xf0), and the translator emits them wherever the Maxwell code votes or shuffles: in Donkey Kong Bananza four geometry
// shaders (the terrain's culling shader 5d537f7630ec3671 among them) count each warp's surviving triangles with a ballot, let one lane add them to the chunk's indirect draw
// record and hand the base to the others with a shuffle. The driver takes the module and gives no meaningful lanes, so triangles were dropped or written over each other:
// black holes in the cave walls. Rewritten as subgroups of one invocation, which every warp-level algorithm must already handle (a warp with one active lane): the
// invocation's id is 0, the subgroup size 1, a ballot is its predicate in bit 0, the equal / less-or-equal / greater-or-equal masks are bit 0, the less / greater masks 0,
// a shuffle or broadcast returns its own value, all / any return the predicate, all-equal and elect true. Ballot counts, finds and inverse ballots are refused (none met)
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
// vka_spv_instance: an instanced variant of a vertex or pixel shader (vka_drawrun.c's instanced runs, DM_VK_INSTANCE). Draws that repeat one mesh with only one uniform
// block's offset changed become one instanced draw: every read of the block at `binding` (the translator's vec4 data[4096] constant buffer) goes to data[i + d],
// d (vec4 units) a uint vertex input at location `loc`, fed per instance by the replay, and passed on as a flat uint output at the same location; in the pixel shader a
// flat uint input at `loc`. Checked against a Python reference built on SPIRV-Tools (for Donkey Kong Bananza's 14 most used
// pairs both give the same module byte for byte once reassembled, and spirv-val accepts it), made at pipeline time. Where a read of the block could not be moved (a chain with one index, a load of the whole
// block, the block handed to a function) this refuses the shader instead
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

// vka_spv_input_remap: a pixel shader drawn behind another stage than the one it was made for. A depth-only prepass whose own mesh modules Qualcomm's driver draws wrong
// is drawn with its colour pass's mesh module instead (vka_drawstages.c mesh_cut, profile mesh_prepass_cut): that module writes the values the prepass's pixel shader reads at
// other locations, and some not at all. So each user Input variable at location L (L < 16) moves to location (map >> 4L) & 0xf, or, where that nibble is 0xf, becomes a
// Private vec4 holding (0, 0, 0, 1): what Maxwell reads for a generic attribute no earlier stage writes, and what a vertex shader's padded outputs give (spv_io.py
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
int vka_spv_twins(const uint32_t *w, size_t nw, uint32_t alpha_spec) {
    int centroid = 0, late = 1, kill = 0, alpha = 0;
    for (size_t i = 5, len; i < nw; i += len) {
        uint32_t op = w[i] & 0xffff;
        if (!(len = w[i] >> 16) || i + len > nw) return 0;
        if (op == OpDecorate && len == 3 && w[i + 2] == 16) centroid = 1;   // Centroid
        else if (op == OpDecorate && len == 4 && w[i + 2] == DecSpecId && w[i + 3] == alpha_spec) alpha = 1;
        else if (op == OpExecutionMode && len >= 3 && (w[i + 2] == PF_EarlyFragmentTests || w[i + 2] == PF_DepthReplacing || (w[i + 2] >= 14 && w[i + 2] <= 16))) late = 0;
        else if (op == OpKill || op == OpTerminateInvocation || op == PF_Demote) kill++;
        else if (op == OpImageWrite) late = 0;
        if (!late && op == OpFunction) break;
    }
    return centroid | (late && kill <= alpha ? 2 : 0);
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
int sv_pure(const uint32_t *x, uint32_t glsl) {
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
