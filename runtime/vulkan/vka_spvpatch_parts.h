// What the SPIR-V rewrites share: words of a module read and written, opcodes. The rewrites: vka_spvpatch.c (small ones), vka_spv_types.c, vka_spv_int.c, vka_spv_geometry.c, vka_spv_poolfb.c, vka_spv_poollist.c, vka_spv_rawload.c, vka_spv_rawgroup.c, vka_spv_rawpages.c, vka_spv_early.c, vka_spv_flat.c, vka_spv_vstore.c, vka_spv_demote.c, vka_spv_first.c, vka_spv_samesize.c, vka_spv_corners.c. Only these include it; everyone else takes vka_spvpatch.h
#pragma once
#include "vka_spvpatch.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#pragma GCC visibility push(hidden)
enum { OpExtInst = 12, OpName = 5, OpMemberName = 6, OpEntryPoint = 15, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32, OpFunction = 54,
       OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpBitcast = 124, OpConvertSToF = 111,
       OpDecorateId = 332, OpDecorateString = 5632, OpMemberDecorateString = 5633 };
enum { DecLocation = 30, SCInput = 1 };
enum { OpConstantFalse = 42, OpSpecConstantTrue = 48, OpSpecConstantFalse = 49, OpSpecConstant = 50, OpSpecConstantComposite = 51, OpSpecConstantOp = 52, DecSpecId = 1 };
typedef struct { uint32_t *w; size_t n, cap; } vec_t;
static inline int put(vec_t *v, uint32_t x) {
    if (v->n == v->cap) { size_t c = v->cap ? 2 * v->cap : 4096; uint32_t *p = realloc(v->w, c * 4); if (!p) return 0; v->w = p; v->cap = c; }
    v->w[v->n++] = x; return 1;
}
static inline int put_n(vec_t *v, const uint32_t *x, size_t n) { for (size_t i = 0; i < n; i++) if (!put(v, x[i])) return 0; return 1; }
enum { OpTypeBool = 20, OpConstantTrue = 41, OpConstant = 43, OpConstantComposite = 44, OpCompositeConstruct = 80, OpCopyObject = 83, OpSelect = 169,
       OpGNUElect = 333, OpGNUAll = 334, OpGNUAny = 335, OpGNUAllEqual = 336, OpGNUBroadcast = 337, OpGNUBroadcastFirst = 338, OpGNUBallot = 339,
       OpGNUShuffle = 345, OpGNUShuffleXor = 346, OpGNUShuffleUp = 347, OpGNUShuffleDown = 348 };
enum { DecBuiltIn = 11, BISubgroupSize = 36, BISubgroupLocalInvocationId = 41, BIEq = 4416, BIGe = 4417, BIGt = 4418, BILe = 4419, BILt = 4420 };
enum { OpUndef = 1, OpExecutionMode = 16, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypeForwardPointer = 39,
       OpFunctionEnd = 56, OpFunctionParameter = 55, OpImageTexelPointer = 60, OpStore = 62, OpCopyMemory = 63, OpCopyMemorySized = 64, OpPtrAccessChain = 67,
       OpInBoundsPtrAccessChain = 70, OpImageWrite = 99, OpConvertUToPtr = 120, OpIEqual = 170, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248,
       OpBranch = 249, OpBranchConditional = 250, OpSwitch = 251, OpKill = 252, OpReturn = 253, OpReturnValue = 254, OpUnreachable = 255, OpTerminateInvocation = 4416,
       OpAtomicStore = 228, OpAtomicExchange = 229, OpAtomicCompareExchange = 230, OpAtomicCompareExchangeWeak = 231, OpAtomicXor = 242,
       OpAtomicFMinEXT = 5614, OpAtomicFMaxEXT = 5615, OpAtomicFAddEXT = 6035, OpDecorationGroup = 73, OpGroupDecorate = 74, OpGroupMemberDecorate = 75 };
enum { SCUniform = 2, SCPrivate = 6, SCImage = 11, SCStorageBuffer = 12, SCPhysicalStorageBuffer = 5349, DecBufferBlock = 3, DecArrayStride = 6, DecOffset = 35,
       DecBinding = 33, DecDescriptorSet = 34, BIPrimitiveId = 7 };
static inline int sc_mem(uint32_t sc) { return sc == SCUniform || sc == SCImage || sc == SCStorageBuffer || sc == SCPhysicalStorageBuffer; }
static inline int is_term(uint32_t op) { return op == OpBranch || op == OpBranchConditional || op == OpSwitch || op == OpKill || op == OpReturn || op == OpReturnValue || op == OpUnreachable || op == OpTerminateInvocation; }
static inline int is_annot(uint32_t op) { return op == OpDecorate || op == OpMemberDecorate || op == OpDecorationGroup || op == OpGroupDecorate || op == OpGroupMemberDecorate || op == OpDecorateId || op == OpDecorateString || op == OpMemberDecorateString; }
enum { SCOutput = 3 };
enum { OpConstantNull = 46, OpTypeImage = 25, OpTypeSampledImage = 27, OpTypeArray = 28, OpSampledImage = 86, OpImageSampleImplicitLod = 87, OpImageSampleExplicitLod = 88,
       OpImageSampleProjImplicitLod = 91, OpImageSampleProjExplicitLod = 92, OpImageFetch = 95, OpImageGather = 96, OpImageRead = 98, OpImage = 100,
       OpImageQuerySizeLod = 103, OpImageQuerySize = 104, OpImageQueryLod = 105, OpImageQueryLevels = 106, OpImageQuerySamples = 107, SCUniformConstant = 0 };
static inline int texel_read_op(uint32_t op) {   // a read whose result is the texel vector (operand 3 the image or sampled image)
    return op == OpImageSampleImplicitLod || op == OpImageSampleExplicitLod || op == OpImageSampleProjImplicitLod || op == OpImageSampleProjExplicitLod
        || op == OpImageFetch || op == OpImageGather || op == OpImageRead;
}
enum { OpTypeVoid = 19, OpTypeForwardPointerX = 39, OpFunctionCall = 57, OpIAdd = 128, DecFlat = 14, BIInstanceIndex = 43 };
int no_result(uint32_t op);
enum { OpTypeArrayL = 28, OpConstantNullL = 46, OpEmitVertexL = 218, OpEmitStreamVertexL = 220, OpMemberDecorateL = 72, BIPositionL = 0, DecComponentL = 2 };
typedef struct { const uint32_t *w; size_t n; uint32_t bound, *op, *a1, *a2, *a3; } spvmod_t;   // per id declared before the first function: its opcode and operands (smod_open)
int smod_open(spvmod_t *m, const uint32_t *w, size_t n);
static inline void smod_close(spvmod_t *m) { free(m->op); free(m->a1); free(m->a2); free(m->a3); }
enum { PF_BitwiseAnd = 199, PF_ShiftRightLogical = 194, PF_ShiftLeftLogical = 196, PF_AtomicOr = 241, PF_Demote = 5380, PF_EarlyFragmentTests = 9, PF_DepthReplacing = 12,
       PF_BISampleMask = 20, PF_BIFragDepth = 22, PF_BIStencilRef = 5014, PF_Fragment = 4, PF_GLCompute = 5 };
int pf_lit(uint32_t op, uint32_t k);
enum { RL_SCFunction = 7, RL_CompositeExtract = 81, RL_IMul = 132, RL_LogicalOr = 166, RL_LogicalAnd = 167, RL_UGreaterThan = 172, RL_UGreaterThanEqual = 174,
       RL_ULessThan = 176, RL_BitwiseAnd = 199, RL_EmitVertex = 218, RL_EndStreamPrimitive = 221, RL_ControlBarrier = 224, RL_MemoryBarrier = 225, RL_AtomicLoad = 227,
       RL_AtomicXor = 242, RL_MAXST = 4, RL_MAXMEM = 4, RL_MAXPRIV = 32, RL_MAXEXT = 16, RL_MAXCAST = 8 };
#define RLI(n, op) ((uint32_t)(n) << 16 | (uint32_t)(op))
typedef struct { const uint32_t *w; size_t nw, first_fn; uint32_t bound, *at; } rl_mod;   // at[id]: the word where id is defined (0: nowhere)
static inline uint32_t rl_w(const rl_mod *m, uint32_t id, uint32_t k) {   // word k of the instruction that defines id; 0 when there is none, or it is shorter
    if (id >= m->bound || !m->at[id]) return 0;
    const uint32_t *in = m->w + m->at[id]; return k < (in[0] >> 16) ? in[k] : 0;
}
static inline uint32_t rl_op(const rl_mod *m, uint32_t id) { return rl_w(m, id, 0) & 0xffff; }
static inline int rl_i32(const rl_mod *m, uint32_t t) { return rl_op(m, t) == OpTypeInt && rl_w(m, t, 2) == 32; }
static inline int rl_u32(const rl_mod *m, uint32_t t) { return rl_i32(m, t) && rl_w(m, t, 3) == 0; }
static inline int rl_v4u(const rl_mod *m, uint32_t t) { return rl_op(m, t) == OpTypeVector && rl_w(m, t, 3) == 4 && rl_u32(m, rl_w(m, t, 2)); }
static inline uint32_t rl_gvar(const rl_mod *m, uint32_t v) { return rl_op(m, v) == OpVariable && m->at[v] < m->first_fn ? rl_w(m, v, 3) : ~0u; }   // a module-level variable's storage class
static inline uint32_t rl_pointee(const rl_mod *m, uint32_t pt, uint32_t sc) { return rl_op(m, pt) == OpTypePointer && rl_w(m, pt, 2) == sc ? rl_w(m, pt, 3) : 0; }
uint32_t rl_params(const rl_mod *m, size_t a, size_t e, uint32_t pt[2], size_t *body);
int sv_pure(const uint32_t *x, uint32_t glsl);
enum { RG_CAP = 8, RG_MAXST = 4, RG_MAXHOT = 96 };
typedef struct { uint32_t fn, ret, pt[2], plo, phi, cond, val, arr, stp[RG_MAXST], stj[RG_MAXST], stv[RG_MAXST]; int nst; size_t e0, e1, h0, h1; uint32_t kept[6], tb, tp, c0; } rg_fn;   // e0..e1: the check's instructions; h0..h1: the loads'; kept: the entry's words; tb: the table (0: rg_seed cannot be used)
typedef struct { size_t pos; uint32_t fn, n, id, it[RG_CAP]; } rg_group;   // pos: the block's instruction it stands before; it: the calls (instructions of the block)
typedef struct {
    rl_mod m; uint32_t glsl, nb, tvoid, tbool, tb4, u32, fty[RG_CAP + 1][3]; vec_t o, d, f; rg_fn *fn; size_t nfn; uint32_t *map, *isfn; int bad;
    size_t *at, *mv; uint32_t *grp, *slot, *from, *last, *seen, stamp; size_t n, cap; rg_group *g; size_t ng, gcap; vec_t gv;   // the block: at (word), mv (stands before), grp/slot (its call's group + 1, place), from (a load of a wide call's word: that call + 1)
    int seed;
} rg_t;
#define RGE(v, ...) do { uint32_t x_[] = {__VA_ARGS__}; s->bad |= !put_n(v, x_, sizeof x_ / 4); } while (0)
#define RGI(n, op) ((uint32_t)(n) << 16 | (uint32_t)(op))
static inline uint32_t rg_class(const rl_mod *m, uint32_t p) { uint32_t t = rl_w(m, p, 1); return rl_op(m, t) == OpTypePointer ? rl_w(m, t, 2) : ~0u; }
static inline int rg_plain(const uint32_t *x) { return (x[0] >> 16) < 5 || !(x[4] & 1); }   // a load that is not volatile
// ---------- one block: which calls stand together ----------
static inline rg_fn *rg_called(const rg_t *s, const uint32_t *x) { return (x[0] & 0xffff) == OpFunctionCall && (x[0] >> 16) == 6 && x[3] < s->m.bound && s->isfn[x[3]] ? s->fn + s->isfn[x[3]] - 1 : NULL; }
void rg_copy(rg_t *s, size_t a, size_t e);
static inline uint32_t rg_get(const rg_t *s, uint32_t id) { return s->map[id] ? s->map[id] : id; }
static inline uint32_t rg_op2(rg_t *s, uint32_t op, uint32_t t, uint32_t a, uint32_t b) { uint32_t r = s->nb++; RGE(&s->f, RGI(5, op), t, r, a, b); return r; }
uint32_t rg_sel(rg_t *s, uint32_t t, uint32_t c, uint32_t a, uint32_t b);
static inline uint32_t rg_const(rg_t *s, uint32_t v) { uint32_t r = s->nb++; RGE(&s->d, RGI(4, OpConstant), s->u32, r, v); return r; }
static inline uint32_t rg_at(rg_t *s, const rg_fn *f, uint32_t entry8, uint32_t k) {   // a word of the table: entry8 + k
    uint32_t i = rg_op2(s, OpIAdd, s->u32, entry8, rg_const(s, k)), p = s->nb++, r = s->nb++; RGE(&s->f, RGI(6, OpAccessChain), f->tp, p, f->tb, f->c0, i, RGI(4, OpLoad), s->u32, r, p); return r;
}
static inline uint32_t rg_below(rg_t *s, uint32_t op, uint32_t alo, uint32_t ahi, uint32_t blo, uint32_t bhi) {   // (ahi:alo) op (bhi:blo), op < or <= of the low words
    uint32_t lt = rg_op2(s, RL_ULessThan, s->tbool, ahi, bhi), eq = rg_op2(s, OpIEqual, s->tbool, ahi, bhi); return rg_op2(s, RL_LogicalOr, s->tbool, lt, rg_op2(s, RL_LogicalAnd, s->tbool, eq, rg_op2(s, op, s->tbool, alo, blo)));
}
int rg_read(rg_t *s, size_t *epp, int any, size_t nf);
static inline void rg_free(rg_t *s) {
    free(s->m.at); free(s->fn); free(s->isfn); free(s->map); free(s->o.w); free(s->d.w); free(s->f.w); free(s->gv.w); free(s->g);
    free(s->at); free(s->mv); free(s->grp); free(s->slot); free(s->from); free(s->last); free(s->seen);
}
#pragma GCC visibility pop
