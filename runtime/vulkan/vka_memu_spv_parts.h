// What the parts share that turn task and mesh shaders into compute ones: vka_memu_spv.c (the conversion), vka_memu_pair.c, vka_memu_lanes.c, vka_memu_many.c, vka_compute_lanes.c. Only these include it
#pragma once
#include "vka_memu_spv.h"
#include "vka_spvpatch.h"
#include "vka_memu_abi.h"
#include "vka_memu_sink.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma GCC visibility push(hidden)
enum {
    OpNop = 0, OpUndef = 1, OpSource = 3, OpName = 5, OpMemberName = 6, OpString = 7, OpLine = 8, OpExtension = 10, OpExtInstImport = 11, OpExtInst = 12, OpMemoryModel = 14,
    OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeArray = 28,
    OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32, OpTypeFunction = 33, OpConstantTrue = 41, OpConstantFalse = 42, OpConstant = 43,
    OpFunction = 54, OpFunctionParameter = 55, OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62, OpCopyMemory = 63, OpCopyMemorySized = 64,
    OpAccessChain = 65, OpInBoundsAccessChain = 66, OpPtrAccessChain = 67, OpDecorate = 71, OpMemberDecorate = 72, OpCompositeConstruct = 80, OpCompositeExtract = 81,
    OpImageWrite = 99, OpBitcast = 124, OpIAdd = 128, OpISub = 130, OpIMul = 132, OpUDiv = 134, OpUMod = 137, OpLogicalOr = 166, OpLogicalAnd = 167, OpSelect = 169, OpIEqual = 170,
    OpINotEqual = 171, OpUGreaterThan = 172, OpULessThan = 176, OpULessThanEqual = 178, OpShiftRightLogical = 194, OpShiftLeftLogical = 196, OpBitwiseAnd = 199, OpControlBarrier = 224, OpMemoryBarrier = 225,
    OpAtomicStore = 228, OpAtomicIAdd = 234, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250, OpSwitch = 251, OpKill = 252, OpReturn = 253,
    OpReturnValue = 254, OpUnreachable = 255, OpNoLine = 317, OpModuleProcessed = 330, OpExecutionModeId = 331, OpDecorateId = 332, OpTerminateInvocation = 4416,
    OpEmitMeshTasksEXT = 5294, OpSetMeshOutputsEXT = 5295, OpDemoteToHelperInvocation = 5380, OpDecorateString = 5632, OpMemberDecorateString = 5633,
};
enum { SCUniformConstant = 0, SCInput = 1, SCOutput = 3, SCWorkgroup = 4, SCPrivate = 6, SCFunction = 7, SCPushConstant = 9, SCStorageBuffer = 12, SCTaskPayload = 5402 };
enum { DecBlock = 2, DecArrayStride = 6, DecBuiltIn = 11, DecFlat = 14, DecInvariant = 18, DecNonWritable = 24, DecLocation = 30, DecBinding = 33, DecDescriptorSet = 34,
       DecOffset = 35, DecNoContraction = 42, DecPerPrimitive = 5271 };
enum { BIPosition = 0, BIPointSize = 1, BIClipDistance = 3, BICullDistance = 4, BIPrimitiveId = 7, BINumWorkgroups = 24, BIWorkgroupId = 26, BILocalInvocationIndex = 29, BIVertexIndex = 42,
       BIPrimitivePointIndices = 5294, BIPrimitiveLineIndices = 5295, BIPrimitiveTriangleIndices = 5296, BICullPrimitive = 5299 };
enum { EMVertex = 0, EMFragment = 4, EMGLCompute = 5, EMTask = 5364, EMMesh = 5365 };
enum { XMOutputVertices = 26, XMOutputPoints = 27, XMLocalSize = 17, XMOutputLines = 5269, XMOutputPrimitives = 5270, XMOutputTriangles = 5298 };
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
// ---------- Words out ----------
typedef struct { uint32_t *w; size_t n, cap; int oom; } sb_t;
void sb_put(sb_t *b, uint32_t x);
static inline void sb_raw(sb_t *b, const uint32_t *x, size_t n) { for (size_t i = 0; i < n; i++) sb_put(b, x[i]); }
static inline void sb_ins(sb_t *b, uint32_t op, const uint32_t *a, uint32_t na) { sb_put(b, (na + 1) << 16 | op); sb_raw(b, a, na); }
#define INS(b, op, ...) do { const uint32_t a_[] = {__VA_ARGS__}; sb_ins((b), (op), a_, (uint32_t)(sizeof a_ / sizeof a_[0])); } while (0)
// ---------- The module read ----------
typedef struct {
    const uint32_t *w; size_t n; uint32_t bound;
    size_t *def;              // per id: the word index of the instruction that declares it before the first function (0: none there)
    uint32_t *rtype;          // per id: its result type (every instruction with one, functions included)
    uint32_t *cval; uint8_t *isc;   // per id: an OpConstant's 32-bit value
    int32_t *bi, *loc; uint8_t *perprim, *block;   // per id: BuiltIn (-1 none), Location (-1 none), PerPrimitiveEXT, Block
    size_t first_fn;          // word index of the first OpFunction
    size_t ep;                // the OpEntryPoint
    uint32_t model, entry;
    int primitive_id;
    uint32_t local[3];
} mod_t;
int memu_no_result(uint32_t op);
static inline int type_decl(uint32_t op) { return op >= OpTypeVoid && op <= 39; }   // OpType* (result in word 1)
static inline void mod_free(mod_t *m) { free(m->def); free(m->rtype); free(m->cval); free(m->isc); free(m->bi); free(m->loc); free(m->perprim); free(m->block); }
int mod_read(mod_t *m, const uint32_t *w, size_t n, char *err, size_t errn);
static inline uint32_t T_op(const mod_t *m, uint32_t t) { return t < m->bound && m->def[t] ? m->w[m->def[t]] & 0xffff : 0; }
static const uint32_t *T_w(const mod_t *m, uint32_t t) { return m->w + m->def[t]; }   // (after T_op said it is declared)
static inline uint32_t ptr_pointee(const mod_t *m, uint32_t pt, uint32_t *sc) { if (T_op(m, pt) != OpTypePointer) return 0; if (sc) *sc = T_w(m, pt)[2]; return T_w(m, pt)[3]; }
int scalar_kind(const mod_t *m, uint32_t t);
uint32_t array_len(const mod_t *m, uint32_t t, uint32_t *elem);
// ---------- Building ----------
// New types, constants and variables (appended to the module's declarations), each made once
typedef struct {
    const mod_t *m; sb_t T; uint32_t next;
    struct { uint32_t op, a, b, c, id; } cache[96]; int nc;
    uint32_t t_void, t_bool, t_u32, t_f32, t_v3u, t_v4f;
} bld_t;
uint32_t ty(bld_t *B, uint32_t op, uint32_t a, uint32_t b, uint32_t c, int na);
static inline uint32_t ptr(bld_t *B, uint32_t sc, uint32_t t) { return ty(B, OpTypePointer, sc, t, 0, 2); }
uint32_t cu(bld_t *B, uint32_t v);
static inline uint32_t gvar(bld_t *B, uint32_t ptype, uint32_t sc) { uint32_t id = B->next++; INS(&B->T, OpVariable, ptype, id, sc); return id; }
void bld_base_types(bld_t *B);
// Function code: ids from B->next; F the function's words
typedef struct { bld_t *B; sb_t *F; } fn_t;
static inline uint32_t op2(fn_t *f, uint32_t op, uint32_t t, uint32_t a, uint32_t b) { uint32_t id = f->B->next++; INS(f->F, op, t, id, a, b); return id; }
static inline uint32_t op1(fn_t *f, uint32_t op, uint32_t t, uint32_t a) { uint32_t id = f->B->next++; INS(f->F, op, t, id, a); return id; }
static inline uint32_t sel(fn_t *f, uint32_t t, uint32_t c, uint32_t a, uint32_t b) { uint32_t id = f->B->next++; INS(f->F, OpSelect, t, id, c, a, b); return id; }
static inline uint32_t ld(fn_t *f, uint32_t t, uint32_t p) { return op1(f, OpLoad, t, p); }
static inline uint32_t ext(fn_t *f, uint32_t t, uint32_t v, uint32_t k) { return op2(f, OpCompositeExtract, t, v, k); }
static inline uint32_t chain2(fn_t *f, uint32_t pt, uint32_t base, uint32_t i0, uint32_t i1) { uint32_t id = f->B->next++; INS(f->F, OpAccessChain, pt, id, base, i0, i1); return id; }
static inline uint32_t chain1(fn_t *f, uint32_t pt, uint32_t base, uint32_t i0) { uint32_t id = f->B->next++; INS(f->F, OpAccessChain, pt, id, base, i0); return id; }
static inline uint32_t label(fn_t *f) { uint32_t id = f->B->next++; INS(f->F, OpLabel, id); return id; }
// <<vka_memu_pair.c
// Two workgroups of a mesh or task shader in one workgroup of its compute form (included by vka_memu_spv.c; DM_VK_MEMU_PAIR). A Maxwell or Ampere mesh workgroup has 32
// invocations; a library built for 64 lanes runs the compute form in 64-lane waves, so half of every wave is empty and costs what a full one does. The paired form has 64
// invocations: lanes 0-31 are one of the game's workgroups, lanes 32-63 the next. The game's code runs as it is: a 64-lane library's shuffles, ballots and
// reductions stay inside the invocation's own 32 lanes already (fragment shaders run that way). What is per workgroup becomes per half here: LocalInvocationIndex is the
// index within the half, WorkgroupId.x and NumWorkgroups.x count halves, and each workgroup variable is an array of two. A barrier waits for both halves, so every barrier
// has to be reached by all of them (vka_memu_pair_ok). The draw's last pair with an odd count has one workgroup too many: that half runs the last workgroup again (the
// arena gets the same words twice, the game's own atomics add nothing: pv_live in vka_memu_cs)
enum { PAIR_LANES = 32, BISubgroupLocalInvocationId = 41, BIWorkgroupSize = 25 };
static inline int pair_is_atomic(uint32_t op) { return op >= 227 && op <= 242; }   // OpAtomicLoad .. OpAtomicXor
static inline int pair_atomic_zero(uint32_t op) { return op == OpAtomicIAdd || op == 235 || op == 241 || op == 242; }   // IAdd, ISub, Or, Xor: a zero operand changes nothing
static inline uint32_t pair_sc(const mod_t *m, uint32_t id) { uint32_t sc = ~0u; if (id < m->bound) ptr_pointee(m, m->rtype[id], &sc); return sc; }
uint32_t pair_bytes(const mod_t *m, uint32_t t, int depth);
uint32_t *pair_lanes(const uint32_t *w, size_t n, size_t *on, char *err, size_t errn);
uint32_t *compute_lanes(const uint32_t *w, size_t n, uint32_t shared_max, size_t *on, char *err, size_t errn);   // vka_compute_lanes.c
enum { LN_LANES = 32 };
uint32_t ln_atomic(uint32_t op, uint32_t *none);
#pragma GCC visibility pop
