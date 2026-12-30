// vka_spv_fs_fp16 (part of vka_spvpatch.c, DM_VK_FS_FP16): conservative fragment-shader RelaxedPrecision (FP16) decorator.
//
// Switch 1/2 shaders translated from Maxwell/Ampere SASS emit 100% FP32 SPIR-V with zero RelaxedPrecision decorations. Modern mobile GPUs (Adreno / Turnip ir3,
// Qualcomm, Mali, Xclipse) run FP16 ALU at 2x throughput and half the register width (hr0..hr47 on Adreno), doubling wave occupancy on register-heavy fragment
// shaders. Decorating provably-safe fragment color/lighting ALU, dataflow glue, and color texture samples with core Vulkan 1.0 OpDecorate %id RelaxedPrecision
// unlocks native FP16 execution and half-precision texture fetches (sam.f16) with zero extra Vulkan extensions and zero shader-library chain bump.
//
// Safety model (O(N + E) taint analysis over the SPIR-V ID bound):
//   - Fragment shaders only (ExecutionModel == 4); every other stage returns 0 immediately with zero heap allocation.
//   - Hard FP32 backward taint (exact worklist): coordinates, Dref, Bias, Lod, Grad, Offset, Sample operands of every image/texture instruction; screen-space
//     derivatives (OpDPdx*, OpDPdy*, OpFwidth*); OpBitcast, float<->int and float-width conversions, GLSL.std.450 pack/unpack/frexp/ldexp/modf/interpolateAt;
//     stores to BuiltIn FragDepth / SampleMask, StorageBuffer (incl. SPIR-V 1.3 Uniform BufferBlock), PhysicalStorageBuffer, Workgroup, CrossWorkgroup, Image
//     (OpImageWrite); atomics; subgroup/group ops; discard (OpKill / OpTerminateInvocation / OpDemoteToHelperInvocation) branch conditions; NoContraction / Invariant.
//   - Forward taint: BuiltIn FragCoord / Position / SamplePosition propagate forward through arithmetic, glue, and Function/Private locals (stopping at OpImageSample*
//     results so color textures sampled at screen-space UVs still get FP16, while single-channel .x depth samples feeding FragCoord/matrix/FDiv stay FP32).
//   - Extreme constant guard: float constants with |v| > 1000.0 or NaN/Inf propagate forward (stopping past bounded outputs); tiny non-zero constants (|v| < 1e-4)
//     keep direct users and 1-hop singular consumers (OpFDiv, Sqrt, InverseSqrt, Log, Log2, Pow) FP32 without poisoning downstream normalized lighting.
//   - Uniform / StorageBuffer / PhysicalStorageBuffer OpLoads always stay FP32 so large world-space constants/matrices never overflow FP16's 65504 max range.
//   - Mode 1 (default, conservative): safe FP ALU, GLSL.std.450 math, vec4 non-Dref color OpImageSample{Implicit,Explicit}Lod, and pure-FP16 glue / local loads.
//   - Mode 2 (aggressive, A/B): also decorates untainted OpLoads of non-Flat, non-BuiltIn, non-NoPerspective Input variables and relaxes single-channel ExplicitLod.
enum {
    FP16_OpUndef = 1, FP16_OpLine = 8, FP16_OpExtension = 10, FP16_OpExtInstImport = 11, FP16_OpExtInst = 12,
    FP16_OpMemoryModel = 14, FP16_OpEntryPoint = 15, FP16_OpExecutionMode = 16, FP16_OpCapability = 17,
    FP16_OpTypeVoid = 19, FP16_OpTypeBool = 20, FP16_OpTypeInt = 21, FP16_OpTypeFloat = 22, FP16_OpTypeVector = 23,
    FP16_OpTypeMatrix = 24, FP16_OpTypeImage = 25, FP16_OpTypeSampledImage = 27, FP16_OpTypeStruct = 30,
    FP16_OpTypePointer = 32, FP16_OpTypeForwardPointer = 39,
    FP16_OpConstantTrue = 41, FP16_OpConstantFalse = 42, FP16_OpConstant = 43, FP16_OpConstantComposite = 44,
    FP16_OpConstantNull = 46, FP16_OpSpecConstantOp = 52,
    FP16_OpFunction = 54, FP16_OpFunctionParameter = 55, FP16_OpFunctionEnd = 56, FP16_OpFunctionCall = 57,
    FP16_OpVariable = 59, FP16_OpImageTexelPointer = 60, FP16_OpLoad = 61, FP16_OpStore = 62,
    FP16_OpCopyMemory = 63, FP16_OpCopyMemorySized = 64,
    FP16_OpAccessChain = 65, FP16_OpInBoundsAccessChain = 66, FP16_OpPtrAccessChain = 67, FP16_OpInBoundsPtrAccessChain = 70,
    FP16_OpDecorate = 71, FP16_OpMemberDecorate = 72, FP16_OpDecorationGroup = 73, FP16_OpGroupDecorate = 74, FP16_OpGroupMemberDecorate = 75,
    FP16_OpVectorShuffle = 79, FP16_OpCompositeConstruct = 80, FP16_OpCompositeExtract = 81, FP16_OpCompositeInsert = 82, FP16_OpCopyObject = 83,
    FP16_OpImageSampleImplicitLod = 87, FP16_OpImageSampleExplicitLod = 88,
    FP16_OpImageSampleDrefImplicitLod = 89, FP16_OpImageSampleDrefExplicitLod = 90,
    FP16_OpImageSampleProjImplicitLod = 91, FP16_OpImageSampleProjExplicitLod = 92,
    FP16_OpImageSampleProjDrefImplicitLod = 93, FP16_OpImageSampleProjDrefExplicitLod = 94,
    FP16_OpImageFetch = 95, FP16_OpImageGather = 96, FP16_OpImageDrefGather = 97, FP16_OpImageRead = 98, FP16_OpImageWrite = 99,
    FP16_OpImageQueryLod = 105,
    FP16_OpConvertFToU = 109, FP16_OpConvertFToS = 110, FP16_OpConvertSToF = 111, FP16_OpConvertUToF = 112,
    FP16_OpFConvert = 115, FP16_OpConvertUToPtr = 120, FP16_OpBitcast = 124,
    FP16_OpFNegate = 127, FP16_OpFAdd = 129, FP16_OpFSub = 131, FP16_OpFMul = 133, FP16_OpFDiv = 136,
    FP16_OpFRem = 139, FP16_OpFMod = 141, FP16_OpVectorTimesScalar = 142, FP16_OpMatrixTimesScalar = 143,
    FP16_OpVectorTimesMatrix = 144, FP16_OpMatrixTimesVector = 145, FP16_OpMatrixTimesMatrix = 146, FP16_OpOuterProduct = 147, FP16_OpDot = 148,
    FP16_OpAny = 154, FP16_OpAll = 155, FP16_OpIsNan = 156, FP16_OpIsInf = 157,
    FP16_OpLogicalEqual = 164, FP16_OpLogicalNotEqual = 165, FP16_OpLogicalOr = 166, FP16_OpLogicalAnd = 167, FP16_OpLogicalNot = 168, FP16_OpSelect = 169,
    FP16_OpFOrdEqual = 180, FP16_OpFUnordGreaterThanEqual = 191,
    FP16_OpDPdx = 207, FP16_OpFwidthCoarse = 215,
    FP16_OpPhi = 245, FP16_OpLoopMerge = 246, FP16_OpSelectionMerge = 247, FP16_OpLabel = 248,
    FP16_OpBranch = 249, FP16_OpBranchConditional = 250, FP16_OpSwitch = 251, FP16_OpKill = 252,
    FP16_OpReturn = 253, FP16_OpReturnValue = 254, FP16_OpUnreachable = 255,
    FP16_OpNoLine = 317, FP16_OpTerminateInvocation = 4416, FP16_OpDemoteToHelperInvocation = 5380,
    FP16_DecRelaxedPrecision = 0, FP16_DecBufferBlock = 3, FP16_DecBuiltIn = 11, FP16_DecNoPerspective = 13,
    FP16_DecFlat = 14, FP16_DecInvariant = 18, FP16_DecNoContraction = 42,
    FP16_BIPosition = 0, FP16_BIFragCoord = 15, FP16_BISamplePosition = 19, FP16_BIFragDepth = 22,
    FP16_SCInput = 1, FP16_SCUniform = 2, FP16_SCOutput = 3, FP16_SCWorkgroup = 4, FP16_SCCrossWorkgroup = 5,
    FP16_SCPrivate = 6, FP16_SCFunction = 7, FP16_SCImage = 11, FP16_SCStorageBuffer = 12, FP16_SCPhysicalStorageBuffer = 5349,
};

enum {
    FP16_TY_NONE = 0, FP16_TY_OTHER = 1, FP16_TY_F32 = 2, FP16_TY_VF32 = 3, FP16_TY_MF32 = 4,
    FP16_TY_PTR = 5, FP16_TY_IMAGE = 6, FP16_TY_SAMPIMG = 7,
};

// Primary per-ID flags
enum {
    FP16_HARD_FP32   = 1u << 0, // Must stay FP32; propagates backward
    FP16_FWD_FP32    = 1u << 1, // Forward-tainted from FragCoord/Position/SamplePosition
    FP16_HUGE_FWD    = 1u << 2, // Forward-tainted from extreme large/NaN/Inf float constant
    FP16_NO_DEC      = 1u << 3, // Must not be decorated (NoContraction, Invariant, tiny-const user, depth sample, etc.)
    FP16_HAS_RELAXED = 1u << 4, // Already decorated with RelaxedPrecision
    FP16_ELIG        = 1u << 5, // Selected as FP16 (primary ALU/sample/mode-2 input or promoted glue)
    FP16_SRC_FP32    = 1u << 6, // Can carry a non-FP16-decorated FP32 source (for glue/local lattice)
    FP16_ACTIVE      = 1u << 7, // Carries an active FP16 value (for glue/local lattice)
};

// Secondary per-ID metadata flags
enum {
    FP16_M_FRAGCOORD = 1u << 0, // BuiltIn FragCoord / Position / SamplePosition
    FP16_M_FRAGDEPTH = 1u << 1, // BuiltIn FragDepth (or BuiltIn Output)
    FP16_M_BUILTIN   = 1u << 2, // Any BuiltIn decoration
    FP16_M_FLAT      = 1u << 3, // Flat decoration
    FP16_M_NOPERSP   = 1u << 4, // NoPerspective decoration
    FP16_M_BUFBLOCK  = 1u << 5, // Struct decorated BufferBlock, or variable of one
    FP16_M_TINY_K    = 1u << 6, // Constant with 0 < |v| < 1e-4 (or composite containing one)
    FP16_M_HUGE_K    = 1u << 7, // Constant with |v| > 1000 or NaN/Inf (or composite containing one)
};

// Extra per-ID flags (third byte)
enum {
    FP16_E_SAFE_K    = 1u << 0, // Non-extreme float constant / constant composite / constant null
    FP16_E_TINY_USER = 1u << 1, // Direct consumer of a tiny constant
    FP16_E_SAMPLE_V4 = 1u << 2, // Candidate vec4 non-Dref color OpImageSample{Implicit,Explicit}Lod
    FP16_E_GLUE      = 1u << 3, // Untainted float dataflow glue or Function/Private local OpLoad
    FP16_E_DISCARD   = 1u << 4, // Label of a block containing OpKill / OpTerminateInvocation / OpDemoteToHelperInvocation
    FP16_E_IMG_F32   = 1u << 5, // OpTypeImage with SampledType == f32, non-Depth, non-Buffer
    FP16_E_PARAM     = 1u << 6, // OpFunctionParameter
    FP16_E_CALL      = 1u << 7, // OpFunctionCall
};

static int fp16_no_result(uint32_t op) {
    return op == 0 || op == FP16_OpLine || op == FP16_OpNoLine || op == FP16_OpFunctionEnd || op == FP16_OpStore
        || op == FP16_OpCopyMemory || op == FP16_OpCopyMemorySized || op == FP16_OpImageWrite
        || (op >= 218 && op <= 221) || op == 224 || op == 225 || op == 228
        || (op >= FP16_OpLoopMerge && op <= 257) || op == 264 || op == FP16_OpTerminateInvocation
        || op == 4445 || op == 4448 || op == 4449 || (op >= 4473 && op <= 4476)
        || op == 5294 || op == 5295 || op == 5364 || op == 5365 || op == FP16_OpDemoteToHelperInvocation || op == 5630;
}

static int fp16_is_f32_ty(uint8_t k) {
    return k == FP16_TY_F32 || k == FP16_TY_VF32 || k == FP16_TY_MF32;
}

static int fp16_is_alu(uint32_t op) {
    switch (op) {
    case FP16_OpFNegate: case FP16_OpFAdd: case FP16_OpFSub: case FP16_OpFMul:
    case FP16_OpFDiv: case FP16_OpFRem: case FP16_OpFMod:
    case FP16_OpVectorTimesScalar: case FP16_OpMatrixTimesScalar:
    case FP16_OpVectorTimesMatrix: case FP16_OpMatrixTimesVector:
    case FP16_OpDot:
        return 1;
    default:
        return 0;
    }
}

static int fp16_is_glsl_alu(uint32_t ext_op) {
    switch (ext_op) {
    case 4:  /* FAbs */       case 6:  /* FSign */      case 8:  /* Floor */      case 9:  /* Ceil */
    case 10: /* Fract */      case 13: /* Sin */        case 14: /* Cos */        case 15: /* Tan */
    case 26: /* Pow */        case 27: /* Exp */        case 28: /* Log */        case 29: /* Exp2 */
    case 30: /* Log2 */       case 31: /* Sqrt */       case 32: /* InverseSqrt */
    case 37: /* FMin */       case 40: /* FMax */       case 43: /* FClamp */     case 46: /* FMix */
    case 48: /* Step */       case 49: /* SmoothStep */ case 50: /* Fma */
    case 66: /* Length */     case 67: /* Distance */   case 68: /* Cross */      case 69: /* Normalize */
    case 70: /* FaceForward */ case 71: /* Reflect */   case 72: /* Refract */
    case 79: /* NMin */       case 80: /* NMax */       case 81: /* NClamp */
        return 1;
    default:
        return 0;
    }
}

static int fp16_is_glsl_hard_fp32(uint32_t ext_op) {
    // Modf/ModfStruct (35,36), Frexp/FrexpStruct/Ldexp (51..53), Pack*/Unpack* (54..65), InterpolateAt* (76..78)
    return ext_op == 35 || ext_op == 36 || (ext_op >= 51 && ext_op <= 65) || (ext_op >= 76 && ext_op <= 78);
}

static int fp16_is_glsl_bounded(uint32_t ext_op) {
    // Bounded-range outputs that stop FP16_HUGE_FWD propagation past themselves (the op itself still stays FP32)
    switch (ext_op) {
    case 10: /* Fract */ case 13: /* Sin */ case 14: /* Cos */ case 43: /* FClamp */
    case 48: /* Step */ case 49: /* SmoothStep */ case 69: /* Normalize */ case 81: /* NClamp */
        return 1;
    default:
        return 0;
    }
}

static int fp16_is_glsl_singular(uint32_t ext_op) {
    // Singular/steep ops where a tiny-constant input must keep 1-hop result FP32
    return ext_op == 26 || ext_op == 28 || ext_op == 30 || ext_op == 31 || ext_op == 32;
}

static int fp16_is_glue_op(uint32_t op) {
    return op == FP16_OpVectorShuffle || op == FP16_OpCompositeConstruct || op == FP16_OpCompositeExtract
        || op == FP16_OpCompositeInsert || op == FP16_OpCopyObject || op == FP16_OpSelect || op == FP16_OpPhi;
}

static int fp16_is_image_sample_any(uint32_t op) {
    return (op >= 87 && op <= 94) || (op >= 305 && op <= 312);
}

static int fp16_is_image_dref_or_gather(uint32_t op) {
    return op == 89 || op == 90 || op == 93 || op == 94 || op == 96 || op == 97
        || op == 307 || op == 308 || op == 311 || op == 312 || op == 314 || op == 315;
}

static int fp16_is_image_op_res(uint32_t op) {
    return (op >= 87 && op <= 98) || op == 105 || (op >= 305 && op <= 316);
}

static int fp16_is_atomic(uint32_t op) {
    return (op >= 227 && op <= 242) || op == 5614 || op == 5615 || op == 6035;
}

static int fp16_is_group_op(uint32_t op) {
    return (op >= 259 && op <= 271) || (op >= 333 && op <= 366) || op == 4421 || op == 4422
        || (op >= 4428 && op <= 4432) || (op >= 6401 && op <= 6408);
}

static int fp16_is_sc_memwrite(uint32_t sc, uint8_t var_meta) {
    if (sc == FP16_SCStorageBuffer || sc == FP16_SCPhysicalStorageBuffer || sc == FP16_SCWorkgroup
        || sc == FP16_SCCrossWorkgroup || sc == FP16_SCImage) return 1;
    return sc == FP16_SCUniform && (var_meta & FP16_M_BUFBLOCK) != 0;
}

static int fp16_is_sc_local(uint32_t sc) {
    return sc == FP16_SCFunction || sc == FP16_SCPrivate;
}

static int fp16_is_fwd_op(uint32_t op) {
    return fp16_is_alu(op) || fp16_is_glue_op(op) || op == FP16_OpExtInst || op == FP16_OpMatrixTimesMatrix
        || op == FP16_OpOuterProduct || (op >= FP16_OpFOrdEqual && op <= FP16_OpFUnordGreaterThanEqual)
        || op == FP16_OpBitcast || (op >= FP16_OpConvertFToU && op <= FP16_OpFConvert);
}

// Iterate value-ID operands of a function-body instruction with result ID at x[2].
// fwd_only == 1 skips OpSelect's boolean condition (x[3]) and skips OpImageSample* operands so forward taint does not cross texture fetches or boolean select predicates.
static uint32_t fp16_next_val_op(const uint32_t *x, uint32_t k, int fwd_only, uint32_t *out_id) {
    uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
    if (op == FP16_OpPhi) {
        uint32_t j = k < 3 ? 3 : k;
        if (j + 1 >= len) return 0;
        *out_id = x[j];
        return j + 2;
    }
    if (op == FP16_OpExtInst) {
        uint32_t j = k < 5 ? 5 : k;
        if (j >= len) return 0;
        *out_id = x[j];
        return j + 1;
    }
    if (op == FP16_OpVectorShuffle || op == FP16_OpCompositeInsert) {
        uint32_t j = k < 3 ? 3 : k;
        if (j >= 5 || j >= len) return 0;
        *out_id = x[j];
        return j + 1;
    }
    if (op == FP16_OpCompositeExtract) {
        if (k > 3 || len < 4) return 0;
        *out_id = x[3];
        return len;
    }
    if (op == FP16_OpSelect) {
        uint32_t start = fwd_only ? 4 : 3;
        uint32_t j = k < start ? start : k;
        if (j >= 6 || j >= len) return 0;
        *out_id = x[j];
        return j + 1;
    }
    if (op == FP16_OpCompositeConstruct || op == FP16_OpCopyObject || fp16_is_alu(op)
        || op == FP16_OpMatrixTimesMatrix || op == FP16_OpOuterProduct
        || op == FP16_OpBitcast || (op >= FP16_OpConvertFToU && op <= FP16_OpFConvert)
        || (op >= FP16_OpAny && op <= FP16_OpIsInf) || (op >= FP16_OpLogicalEqual && op <= FP16_OpLogicalNot)
        || (op >= FP16_OpFOrdEqual && op <= FP16_OpFUnordGreaterThanEqual)
        || (op >= FP16_OpDPdx && op <= FP16_OpFwidthCoarse)) {
        uint32_t j = k < 3 ? 3 : k;
        if (j >= len) return 0;
        *out_id = x[j];
        return j + 1;
    }
    return 0;
}

typedef struct { uint32_t fn, param_id, idx; } fp16_param_t;

int vka_spv_fs_fp16(const uint32_t *in, size_t nw, uint32_t **out, size_t *out_nw, int mode) {
    if (out) *out = NULL;
    if (out_nw) *out_nw = 0;
    if (!in || nw < 5 || in[0] != 0x07230203u || mode <= 0) return 0;
    uint32_t bound = in[3];
    if (!bound || bound > (1u << 22)) return 0;

    // Fast header pre-scan: Fragment shaders (ExecutionModel == 4) only; zero heap allocation for VS/TCS/TES/GS/CS/TS/MS.
    int is_frag = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = in[i] & 0xffffu, len = in[i] >> 16;
        if (!len || len > nw - i) return 0;
        if (op == FP16_OpEntryPoint) {
            if (len < 3 || in[i + 1] != 4u) return 0;
            is_frag = 1;
        } else if (op != FP16_OpCapability && op != FP16_OpExtension && op != FP16_OpExtInstImport && op != FP16_OpMemoryModel) {
            break;
        }
        i += len;
    }
    if (!is_frag) return 0;

    uint32_t *def_off = NULL, *type_of = NULL, *ptr_sc = NULL, *ptr_elem = NULL, *var_root = NULL;
    uint32_t *use_off = NULL, *use_dst = NULL, *bck_off = NULL, *bck_dst = NULL, *work = NULL;
    uint8_t *flags = NULL, *meta = NULL, *extra = NULL, *ty_kind = NULL, *vec_w = NULL, *comp_mask = NULL;
    fp16_param_t *params = NULL; size_t nparams = 0, cap_params = 0;
    int ndec = 0;

    def_off   = calloc(bound, sizeof *def_off);
    type_of   = calloc(bound, sizeof *type_of);
    ptr_sc    = calloc(bound, sizeof *ptr_sc);
    ptr_elem  = calloc(bound, sizeof *ptr_elem);
    var_root  = calloc(bound, sizeof *var_root);
    use_off   = calloc((size_t)bound + 1u, sizeof *use_off);
    bck_off   = calloc((size_t)bound + 1u, sizeof *bck_off);
    work      = malloc((size_t)bound * sizeof *work);
    flags     = calloc(bound, sizeof *flags);
    meta      = calloc(bound, sizeof *meta);
    extra     = calloc(bound, sizeof *extra);
    ty_kind   = calloc(bound, sizeof *ty_kind);
    vec_w     = calloc(bound, sizeof *vec_w);
    comp_mask = calloc(bound, sizeof *comp_mask);
    if (!def_off || !type_of || !ptr_sc || !ptr_elem || !var_root || !use_off || !bck_off || !work
        || !flags || !meta || !extra || !ty_kind || !vec_w || !comp_mask) goto done;

    // Pass 1: validate module, locate annotation insertion point, collect types, constants, decorations, variables,
    // discard blocks, function parameters, and count forward/backward graph edges.
    uint32_t glsl_id = 0, cur_fn = 0, cur_lbl = 0, param_idx = 0;
    size_t last_annot_end = 0, first_sec9 = nw, first_fn = nw;
    int has_calls = 0;
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = in + i;
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        if (!len || len > nw - i) goto done;

        if (is_annot(op)) {
            last_annot_end = i + len;
        } else if (first_sec9 == nw && (op == FP16_OpUndef || op == FP16_OpLine || op == FP16_OpNoLine
                                        || (op >= FP16_OpTypeVoid && op <= FP16_OpTypeForwardPointer)
                                        || (op >= FP16_OpConstantTrue && op <= FP16_OpSpecConstantOp)
                                        || op == FP16_OpVariable || op == FP16_OpFunction)) {
            first_sec9 = i;
        }

        if (op == FP16_OpExtInstImport && len == 6 && x[1] < bound && !memcmp(x + 2, "GLSL.std.450", 13)) {
            glsl_id = x[1];
        } else if (op == FP16_OpDecorate && len >= 3 && x[1] < bound) {
            uint32_t id = x[1], dec = x[2];
            if (dec == FP16_DecRelaxedPrecision) flags[id] |= FP16_HAS_RELAXED;
            else if (dec == FP16_DecNoContraction) flags[id] |= FP16_NO_DEC | FP16_HARD_FP32;
            else if (dec == FP16_DecInvariant) { flags[id] |= FP16_NO_DEC | FP16_HARD_FP32; meta[id] |= FP16_M_FRAGDEPTH; }
            else if (dec == FP16_DecFlat) { flags[id] |= FP16_NO_DEC; meta[id] |= FP16_M_FLAT; }
            else if (dec == FP16_DecNoPerspective) meta[id] |= FP16_M_NOPERSP;
            else if (dec == FP16_DecBufferBlock) meta[id] |= FP16_M_BUFBLOCK;
            else if (dec == FP16_DecBuiltIn && len >= 4) {
                uint32_t bi = x[3];
                flags[id] |= FP16_NO_DEC;
                meta[id] |= FP16_M_BUILTIN;
                if (bi == FP16_BIFragCoord || bi == FP16_BIPosition || bi == FP16_BISamplePosition) meta[id] |= FP16_M_FRAGCOORD;
                if (bi == FP16_BIFragDepth) meta[id] |= FP16_M_FRAGDEPTH;
            }
        } else if (op == FP16_OpMemberDecorate && len >= 4 && x[1] < bound) {
            uint32_t st = x[1], dec = x[3];
            if (dec == FP16_DecBuiltIn && len >= 5) {
                uint32_t bi = x[4];
                meta[st] |= FP16_M_BUILTIN;
                if (bi == FP16_BIFragCoord || bi == FP16_BIPosition || bi == FP16_BISamplePosition) meta[st] |= FP16_M_FRAGCOORD;
                if (bi == FP16_BIFragDepth) meta[st] |= FP16_M_FRAGDEPTH;
            }
        } else if (op == FP16_OpGroupDecorate && len >= 3 && x[1] < bound) {
            uint32_t g = x[1];
            for (uint32_t k = 2; k < len; k++) if (x[k] < bound) { flags[x[k]] |= flags[g]; meta[x[k]] |= meta[g]; }
        } else if (first_fn == nw && op >= FP16_OpTypeVoid && op < FP16_OpTypeForwardPointer && len >= 2 && x[1] < bound) {
            uint32_t t = x[1];
            ty_kind[t] = FP16_TY_OTHER;
            if (op == FP16_OpTypeFloat && len >= 3 && x[2] == 32u) {
                ty_kind[t] = FP16_TY_F32;
            } else if (op == FP16_OpTypeVector && len >= 4 && x[2] < bound && ty_kind[x[2]] == FP16_TY_F32) {
                ty_kind[t] = FP16_TY_VF32; vec_w[t] = (uint8_t)(x[3] <= 16 ? x[3] : 0);
            } else if (op == FP16_OpTypeMatrix && len >= 4 && x[2] < bound && ty_kind[x[2]] == FP16_TY_VF32) {
                ty_kind[t] = FP16_TY_MF32; vec_w[t] = (uint8_t)(x[3] <= 16 ? x[3] : 0);
            } else if (op == FP16_OpTypePointer && len >= 4 && x[3] < bound) {
                ty_kind[t] = FP16_TY_PTR; ptr_sc[t] = x[2] + 1u; ptr_elem[t] = x[3];
            } else if (op == FP16_OpTypeImage && len >= 8 && x[2] < bound) {
                ty_kind[t] = FP16_TY_IMAGE;
                if (ty_kind[x[2]] == FP16_TY_F32 && x[3] != 5u /* !Buffer */ && x[4] != 1u /* !Depth */) extra[t] |= FP16_E_IMG_F32;
            } else if (op == FP16_OpTypeSampledImage && len >= 3 && x[2] < bound) {
                ty_kind[t] = FP16_TY_SAMPIMG; ptr_elem[t] = x[2];
            }
        } else if (op == FP16_OpTypeForwardPointer && len >= 3 && x[1] < bound) {
            ty_kind[x[1]] = FP16_TY_PTR; ptr_sc[x[1]] = x[2] + 1u;
        } else if (first_fn == nw && op == FP16_OpConstant && len == 4 && x[1] < bound && x[2] < bound) {
            uint32_t rt = x[1], id = x[2];
            type_of[id] = rt; def_off[id] = (uint32_t)i;
            if (ty_kind[rt] == FP16_TY_F32) {
                uint32_t bits = x[3], exp = (bits >> 23) & 0xffu;
                float v = 0.0f; memcpy(&v, &bits, 4);
                if (exp == 0xffu) {
                    meta[id] |= FP16_M_HUGE_K;
                } else {
                    float av = v < 0.0f ? -v : v;
                    if (av > 1000.0f) meta[id] |= FP16_M_HUGE_K;
                    else if (av > 0.0f && av < 1e-4f) meta[id] |= FP16_M_TINY_K;
                    else extra[id] |= FP16_E_SAFE_K;
                }
            }
        } else if (first_fn == nw && op == FP16_OpConstantComposite && len >= 4 && x[1] < bound && x[2] < bound) {
            uint32_t rt = x[1], id = x[2];
            type_of[id] = rt; def_off[id] = (uint32_t)i;
            if (fp16_is_f32_ty(ty_kind[rt])) {
                uint8_t cm = 0;
                for (uint32_t k = 3; k < len; k++) if (x[k] < bound) cm |= meta[x[k]] & (FP16_M_HUGE_K | FP16_M_TINY_K);
                if (cm) meta[id] |= cm; else extra[id] |= FP16_E_SAFE_K;
            }
        } else if (first_fn == nw && op == FP16_OpConstantNull && len >= 3 && x[1] < bound && x[2] < bound) {
            type_of[x[2]] = x[1]; def_off[x[2]] = (uint32_t)i;
            if (fp16_is_f32_ty(ty_kind[x[1]])) extra[x[2]] |= FP16_E_SAFE_K;
        } else if (first_fn == nw && ((op >= FP16_OpConstantTrue && op <= FP16_OpSpecConstantOp) || op == FP16_OpUndef) && len >= 3 && x[1] < bound && x[2] < bound) {
            type_of[x[2]] = x[1]; def_off[x[2]] = (uint32_t)i;
        } else if (op == FP16_OpVariable && len >= 4 && x[1] < bound && x[2] < bound) {
            uint32_t pt = x[1], id = x[2], sc = x[3];
            type_of[id] = pt; def_off[id] = (uint32_t)i;
            var_root[id] = id;
            ptr_sc[id] = sc + 1u;
            uint32_t elem = ptr_elem[pt];
            if (elem && elem < bound) {
                if (meta[elem] & FP16_M_BUFBLOCK) meta[id] |= FP16_M_BUFBLOCK;
                if (meta[elem] & FP16_M_BUILTIN) { flags[id] |= FP16_NO_DEC; meta[id] |= FP16_M_BUILTIN; }
                if (meta[elem] & FP16_M_FRAGCOORD) meta[id] |= FP16_M_FRAGCOORD;
                if (meta[elem] & FP16_M_FRAGDEPTH) meta[id] |= FP16_M_FRAGDEPTH;
            }
            if (sc == FP16_SCOutput && (meta[id] & FP16_M_BUILTIN)) meta[id] |= FP16_M_FRAGDEPTH;
        } else if (op == FP16_OpFunction && len >= 5 && x[2] < bound) {
            if (first_fn == nw) first_fn = i;
            cur_fn = x[2]; cur_lbl = 0; param_idx = 0;
            type_of[cur_fn] = x[1]; def_off[cur_fn] = (uint32_t)i;
        } else if (op == FP16_OpFunctionParameter && len >= 3 && x[1] < bound && x[2] < bound) {
            uint32_t pt = x[1], id = x[2];
            type_of[id] = pt; def_off[id] = (uint32_t)i; extra[id] |= FP16_E_PARAM;
            if (ty_kind[pt] == FP16_TY_PTR) ptr_sc[id] = ptr_sc[pt];
            if (nparams == cap_params) {
                size_t nc = cap_params ? 2 * cap_params : 32;
                fp16_param_t *np = realloc(params, nc * sizeof *np);
                if (!np) goto done;
                params = np; cap_params = nc;
            }
            params[nparams++] = (fp16_param_t){cur_fn, id, param_idx++};
        } else if (op == FP16_OpFunctionEnd) {
            cur_fn = 0; cur_lbl = 0;
        } else if (op == FP16_OpLabel && len >= 2 && x[1] < bound) {
            cur_lbl = x[1];
        } else if (first_fn != nw) {
            if (op == FP16_OpKill || op == FP16_OpTerminateInvocation || op == FP16_OpDemoteToHelperInvocation) {
                if (cur_lbl) extra[cur_lbl] |= FP16_E_DISCARD;
            } else if (!fp16_no_result(op) && len >= 3 && x[1] < bound && ty_kind[x[1]] && x[2] < bound) {
                uint32_t rt = x[1], id = x[2];
                type_of[id] = rt; def_off[id] = (uint32_t)i;
                if (ty_kind[rt] == FP16_TY_PTR) {
                    ptr_sc[id] = ptr_sc[rt];
                    if ((op == FP16_OpAccessChain || op == FP16_OpInBoundsAccessChain || op == FP16_OpPtrAccessChain
                         || op == FP16_OpInBoundsPtrAccessChain || op == FP16_OpCopyObject || op == FP16_OpBitcast)
                        && len >= 4 && x[3] < bound) {
                        var_root[id] = var_root[x[3]];
                        meta[id] |= meta[x[3]] & (FP16_M_FRAGCOORD | FP16_M_FRAGDEPTH | FP16_M_BUILTIN | FP16_M_FLAT | FP16_M_NOPERSP | FP16_M_BUFBLOCK);
                    }
                }
                if (op == FP16_OpFunctionCall && len >= 4 && x[3] < bound) {
                    extra[id] |= FP16_E_CALL;
                    has_calls = 1;
                }
            }
        }
        i += len;
    }
    if (first_fn == nw) goto done;

    // Pass 1b: count CSR edges (forward use_off[] and backward bck_off[] for local stores and interprocedural calls).
    cur_fn = 0;
    for (size_t i = first_fn; i < nw;) {
        const uint32_t *x = in + i;
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        if (op == FP16_OpFunction && len >= 3 && x[2] < bound) cur_fn = x[2];
        else if (op == FP16_OpFunctionEnd) cur_fn = 0;
        else if (op == FP16_OpStore && len >= 3 && x[1] < bound && x[2] < bound) {
            uint32_t p = x[1], v = x[2], sc = ptr_sc[p] ? ptr_sc[p] - 1u : ~0u, root = var_root[p];
            uint8_t rm = root ? meta[root] : meta[p];
            if (!(rm & FP16_M_FRAGDEPTH) && !fp16_is_sc_memwrite(sc, rm) && root && fp16_is_sc_local(sc)) {
                use_off[v]++;    // forward: v -> root
                bck_off[root]++; // backward: root -> v
            }
        } else if (op == FP16_OpLoad && len >= 4 && x[2] < bound && x[3] < bound) {
            uint32_t p = x[3], sc = ptr_sc[p] ? ptr_sc[p] - 1u : ~0u, root = var_root[p];
            if (root && fp16_is_sc_local(sc)) use_off[root]++; // forward: root -> load_res
        } else if (op == FP16_OpReturnValue && len >= 2 && x[1] < bound && cur_fn) {
            use_off[x[1]]++;   // forward: rv -> cur_fn
            bck_off[cur_fn]++; // backward: cur_fn -> rv
        } else if (op == FP16_OpFunctionCall && len >= 4 && x[2] < bound && x[3] < bound) {
            uint32_t callee = x[3];
            use_off[callee]++; // forward: callee -> call_res
            for (size_t p = 0; p < nparams; p++) if (params[p].fn == callee && 4u + params[p].idx < len) {
                uint32_t arg = x[4u + params[p].idx];
                if (arg < bound) { use_off[arg]++; bck_off[params[p].param_id]++; }
            }
        } else if (!fp16_no_result(op) && len >= 3 && x[2] < bound && def_off[x[2]] == i) {
            uint32_t k = 0, u = 0;
            while ((k = fp16_next_val_op(x, k, 1, &u)) != 0) {
                if (u < bound) use_off[u]++;
            }
        }
        i += len;
    }

    // Prefix sums for CSR arrays
    uint32_t total_use = 0, total_bck = 0;
    for (uint32_t id = 0; id < bound; id++) {
        uint32_t cu = use_off[id], cb = bck_off[id];
        use_off[id] = total_use; total_use += cu;
        bck_off[id] = total_bck; total_bck += cb;
    }
    use_off[bound] = total_use;
    bck_off[bound] = total_bck;
    use_dst = malloc(((size_t)total_use + 1u) * sizeof *use_dst);
    bck_dst = malloc(((size_t)total_bck + 1u) * sizeof *bck_dst);
    if (!use_dst || !bck_dst) goto done;

    // Pass 2: populate CSR arrays, seed backward-taint roots (worklist 1), and compute texture sample component masks.
    uint32_t wtop = 0;
#define FP16_PUSH_HARD(id_) do { uint32_t _id = (id_); if (_id && _id < bound && !(flags[_id] & FP16_HARD_FP32)) { flags[_id] |= FP16_HARD_FP32; work[wtop++] = _id; } } while (0)

    // Pre-seed IDs already marked HARD_FP32 from annotations (NoContraction / Invariant)
    for (uint32_t id = 1; id < bound; id++) if (flags[id] & FP16_HARD_FP32) work[wtop++] = id;

    cur_fn = 0;
    for (size_t i = first_fn; i < nw;) {
        const uint32_t *x = in + i;
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;

        if (op == FP16_OpFunction && len >= 3 && x[2] < bound) { cur_fn = x[2]; i += len; continue; }
        if (op == FP16_OpFunctionEnd) { cur_fn = 0; i += len; continue; }

        if (op == FP16_OpStore && len >= 3 && x[1] < bound && x[2] < bound) {
            uint32_t p = x[1], v = x[2], sc = ptr_sc[p] ? ptr_sc[p] - 1u : ~0u, root = var_root[p];
            uint8_t rm = root ? meta[root] : meta[p];
            if ((rm & FP16_M_FRAGDEPTH) || fp16_is_sc_memwrite(sc, rm)) {
                FP16_PUSH_HARD(v);
            } else if (root && fp16_is_sc_local(sc)) {
                use_dst[use_off[v]++] = root;
                bck_dst[bck_off[root]++] = v;
            }
            comp_mask[v] = 0xfu;
        } else if ((op == FP16_OpCopyMemory || op == FP16_OpCopyMemorySized) && len >= 3) {
            for (uint32_t k = 1; k <= 2; k++) if (x[k] < bound && var_root[x[k]]) FP16_PUSH_HARD(var_root[x[k]]);
        } else if (op == FP16_OpImageWrite && len >= 4) {
            FP16_PUSH_HARD(x[2]); // coordinate
            FP16_PUSH_HARD(x[3]); // stored texel
            for (uint32_t k = 5; k < len; k++) FP16_PUSH_HARD(x[k]); // image operands (skip mask at x[4])
        } else if (op == FP16_OpImageTexelPointer && len >= 6) {
            FP16_PUSH_HARD(x[4]); FP16_PUSH_HARD(x[5]);
        } else if (op == FP16_OpBranchConditional && len >= 4 && x[2] < bound && x[3] < bound) {
            // Keep discard (OpKill / OpTerminateInvocation / OpDemoteToHelperInvocation) conditions exact FP32
            if ((extra[x[2]] & FP16_E_DISCARD) || (extra[x[3]] & FP16_E_DISCARD)) FP16_PUSH_HARD(x[1]);
        } else if (op == FP16_OpReturnValue && len >= 2 && x[1] < bound && cur_fn) {
            use_dst[use_off[x[1]]++] = cur_fn;
            bck_dst[bck_off[cur_fn]++] = x[1];
            comp_mask[x[1]] = 0xfu;
        } else if (op == FP16_OpLoad && len >= 4 && x[2] < bound && x[3] < bound) {
            uint32_t id = x[2], p = x[3], sc = ptr_sc[p] ? ptr_sc[p] - 1u : ~0u, root = var_root[p];
            if (root && fp16_is_sc_local(sc)) use_dst[use_off[root]++] = id;
            if ((meta[p] & FP16_M_FRAGCOORD) || (root && (meta[root] & FP16_M_FRAGCOORD))) {
                meta[id] |= FP16_M_FRAGCOORD;
                flags[id] |= FP16_NO_DEC;
            }
        } else if (op == FP16_OpFunctionCall && len >= 4 && x[2] < bound && x[3] < bound) {
            uint32_t id = x[2], callee = x[3];
            use_dst[use_off[callee]++] = id;
            for (uint32_t k = 4; k < len; k++) if (x[k] < bound) {
                // Local pointer handed to a callee: conservatively keep local variable FP32
                if (ty_kind[type_of[x[k]]] == FP16_TY_PTR && var_root[x[k]]) FP16_PUSH_HARD(var_root[x[k]]);
                comp_mask[x[k]] = 0xfu;
            }
            for (size_t p = 0; p < nparams; p++) if (params[p].fn == callee && 4u + params[p].idx < len) {
                uint32_t arg = x[4u + params[p].idx];
                if (arg < bound) {
                    use_dst[use_off[arg]++] = params[p].param_id;
                    bck_dst[bck_off[params[p].param_id]++] = arg;
                }
            }
        } else if (fp16_is_atomic(op)) {
            if (!fp16_no_result(op) && len >= 3 && x[2] < bound) FP16_PUSH_HARD(x[2]);
            for (uint32_t k = fp16_no_result(op) ? 1u : 3u; k < len; k++) FP16_PUSH_HARD(x[k]);
        } else if (!fp16_no_result(op) && len >= 3 && x[2] < bound && def_off[x[2]] == i) {
            uint32_t rt = x[1], id = x[2];
            if (fp16_is_image_op_res(op)) {
                if (len >= 5) FP16_PUSH_HARD(x[4]); // coordinate
                if (fp16_is_image_dref_or_gather(op)) {
                    if (len >= 6) FP16_PUSH_HARD(x[5]); // Dref or Gather Component
                    for (uint32_t k = 7; k < len; k++) FP16_PUSH_HARD(x[k]); // image operands (skip mask at x[6])
                } else {
                    for (uint32_t k = 6; k < len; k++) FP16_PUSH_HARD(x[k]); // image operands (skip mask at x[5])
                }
                if ((op == FP16_OpImageSampleImplicitLod || op == FP16_OpImageSampleExplicitLod)
                    && ty_kind[rt] == FP16_TY_VF32 && vec_w[rt] == 4u && len >= 4 && x[3] < bound) {
                    uint32_t sit = type_of[x[3]], imt = sit < bound && ty_kind[sit] == FP16_TY_SAMPIMG ? ptr_elem[sit] : 0;
                    if (imt && imt < bound && (extra[imt] & FP16_E_IMG_F32)) extra[id] |= FP16_E_SAMPLE_V4;
                }
            } else {
                if (op == FP16_OpBitcast || (op >= FP16_OpConvertFToU && op <= FP16_OpConvertUToF) || op == FP16_OpFConvert) {
                    FP16_PUSH_HARD(id);
                    if (len >= 4) FP16_PUSH_HARD(x[3]);
                } else if (op >= FP16_OpDPdx && op <= FP16_OpFwidthCoarse) {
                    FP16_PUSH_HARD(id);
                    if (len >= 4) FP16_PUSH_HARD(x[3]);
                } else if (op == FP16_OpExtInst && glsl_id && len >= 5 && x[3] == glsl_id && fp16_is_glsl_hard_fp32(x[4])) {
                    FP16_PUSH_HARD(id);
                    for (uint32_t k = 5; k < len; k++) FP16_PUSH_HARD(x[k]);
                } else if (fp16_is_group_op(op)) {
                    FP16_PUSH_HARD(id);
                    for (uint32_t k = 3; k < len; k++) if (x[k] < bound && fp16_is_f32_ty(ty_kind[type_of[x[k]]])) FP16_PUSH_HARD(x[k]);
                }
                // Populate forward CSR edges and track component usage of vec4 values
                uint32_t k = 0, u = 0;
                while ((k = fp16_next_val_op(x, k, 1, &u)) != 0) {
                    if (u < bound) use_dst[use_off[u]++] = id;
                }
                if (op == FP16_OpCompositeExtract && len >= 5 && x[3] < bound) {
                    comp_mask[x[3]] |= x[4] < 4u ? (uint8_t)(1u << x[4]) : 0xfu;
                } else if (op == FP16_OpVectorShuffle && len >= 6 && x[3] < bound && x[4] < bound) {
                    uint32_t w1 = vec_w[type_of[x[3]]];
                    if (!w1) w1 = 4u;
                    for (uint32_t j = 5; j < len; j++) {
                        uint32_t c = x[j];
                        if (c < w1) comp_mask[x[3]] |= c < 4u ? (uint8_t)(1u << c) : 0xfu;
                        else if (c != 0xffffffffu) { uint32_t c2 = c - w1; comp_mask[x[4]] |= c2 < 4u ? (uint8_t)(1u << c2) : 0xfu; }
                    }
                } else {
                    k = 0;
                    while ((k = fp16_next_val_op(x, k, 1, &u)) != 0) if (u < bound) comp_mask[u] = 0xfu;
                }
            }
        }
        i += len;
    }

    // Restore CSR start offsets (shift right by 1 after write cursors advanced)
    for (uint32_t id = bound; id > 0; id--) { use_off[id] = use_off[id - 1]; bck_off[id] = bck_off[id - 1]; }
    use_off[0] = 0; bck_off[0] = 0;

    // Worklist 1: Backward propagation of FP16_HARD_FP32 (O(N + E))
    while (wtop) {
        uint32_t id = work[--wtop];
        // Local variable stores, function return values, and call-site arguments
        for (uint32_t e = bck_off[id]; e < bck_off[id + 1]; e++) FP16_PUSH_HARD(bck_dst[e]);
        uint32_t off = def_off[id];
        if (!off) continue;
        const uint32_t *x = in + off;
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        if (op == FP16_OpLoad && len >= 4 && x[3] < bound) {
            uint32_t p = x[3], sc = ptr_sc[p] ? ptr_sc[p] - 1u : ~0u, root = var_root[p];
            if (root && fp16_is_sc_local(sc)) FP16_PUSH_HARD(root);
        } else if (op == FP16_OpFunctionCall && len >= 4 && x[3] < bound) {
            FP16_PUSH_HARD(x[3]); // callee -> its OpReturnValue operands via bck_dst
        } else if (!fp16_is_image_op_res(op)) {
            uint32_t k = 0, u = 0;
            while ((k = fp16_next_val_op(x, k, 0, &u)) != 0) FP16_PUSH_HARD(u);
        }
    }
#undef FP16_PUSH_HARD

    // Worklist 2: Forward propagation of FP16_FWD_FP32 from BuiltIn FragCoord / Position / SamplePosition (stops at OpImageSample* results)
    wtop = 0;
    for (uint32_t id = 1; id < bound; id++) {
        if ((meta[id] & FP16_M_FRAGCOORD) && def_off[id] >= first_fn) {
            flags[id] |= FP16_FWD_FP32;
            work[wtop++] = id;
        }
    }
    while (wtop) {
        uint32_t id = work[--wtop];
        for (uint32_t e = use_off[id]; e < use_off[id + 1]; e++) {
            uint32_t dst = use_dst[e];
            if (!dst || dst >= bound || (flags[dst] & FP16_FWD_FP32)) continue;
            uint32_t off = def_off[dst];
            if (!off) continue;
            uint32_t dop = in[off] & 0xffffu;
            if (fp16_is_image_sample_any(dop)) continue; // color texture sample at screen UV stops FragCoord forward taint
            if (fp16_is_fwd_op(dop) || dop == FP16_OpVariable || dop == FP16_OpLoad || dop == FP16_OpFunction
                || dop == FP16_OpFunctionParameter || dop == FP16_OpFunctionCall) {
                flags[dst] |= FP16_FWD_FP32;
                work[wtop++] = dst;
            }
        }
    }

    // Worklist 3: Extreme float constant guards
    // (a) Huge / NaN / Inf constants (|v| > 1000): propagate FP16_HUGE_FWD forward, stopping past bounded-output ops (while keeping the bounded op itself FP32)
    wtop = 0;
    for (uint32_t id = 1; id < bound; id++) {
        if (meta[id] & FP16_M_HUGE_K) {
            flags[id] |= FP16_HUGE_FWD | FP16_NO_DEC;
            work[wtop++] = id;
        }
        // Also check Function/Private OpVariable initializers
        uint32_t off = def_off[id];
        if (off && (in[off] & 0xffffu) == FP16_OpVariable && (in[off] >> 16) >= 5 && in[off + 4] < bound) {
            if (meta[in[off + 4]] & FP16_M_HUGE_K) {
                if (!(flags[id] & FP16_HUGE_FWD)) { flags[id] |= FP16_HUGE_FWD; work[wtop++] = id; }
            }
        }
    }
    while (wtop) {
        uint32_t id = work[--wtop];
        int from_const = (meta[id] & FP16_M_HUGE_K) != 0;
        for (uint32_t e = use_off[id]; e < use_off[id + 1]; e++) {
            uint32_t dst = use_dst[e];
            if (!dst || dst >= bound) continue;
            uint32_t off = def_off[dst];
            if (!off) continue;
            const uint32_t *dx = in + off;
            uint32_t dop = dx[0] & 0xffffu, dlen = dx[0] >> 16;
            if (fp16_is_image_sample_any(dop)) continue;
            flags[dst] |= FP16_NO_DEC; // direct consumer of huge value always stays FP32
            if (flags[dst] & FP16_HUGE_FWD) continue;
            int bounded = !from_const && dop == FP16_OpExtInst && glsl_id && dlen >= 5 && dx[3] == glsl_id && fp16_is_glsl_bounded(dx[4]);
            if (!bounded && (fp16_is_fwd_op(dop) || dop == FP16_OpVariable || dop == FP16_OpLoad || dop == FP16_OpFunction
                             || dop == FP16_OpFunctionParameter || dop == FP16_OpFunctionCall)) {
                flags[dst] |= FP16_HUGE_FWD;
                work[wtop++] = dst;
            }
        }
    }

    // (b) Tiny non-zero constants (0 < |v| < 1e-4, e.g. 1e-6 epsilon): keep direct users and 1-hop singular consumers FP32
    for (uint32_t id = 1; id < bound; id++) {
        if (!(meta[id] & FP16_M_TINY_K)) continue;
        for (uint32_t e = use_off[id]; e < use_off[id + 1]; e++) {
            uint32_t dst = use_dst[e];
            if (dst && dst < bound) { flags[dst] |= FP16_NO_DEC; extra[dst] |= FP16_E_TINY_USER; }
        }
    }
    // Propagate TINY_USER through unpromoted Function/Private local variables (store -> load)
    for (uint32_t id = 1; id < bound; id++) {
        if (!(extra[id] & FP16_E_TINY_USER)) continue;
        for (uint32_t e = use_off[id]; e < use_off[id + 1]; e++) {
            uint32_t lv = use_dst[e];
            if (!lv || lv >= bound || !def_off[lv] || (in[def_off[lv]] & 0xffffu) != FP16_OpVariable) continue;
            for (uint32_t e2 = use_off[lv]; e2 < use_off[lv + 1]; e2++) {
                uint32_t ld = use_dst[e2];
                if (ld && ld < bound) { flags[ld] |= FP16_NO_DEC; extra[ld] |= FP16_E_TINY_USER; }
            }
        }
    }
    for (uint32_t id = 1; id < bound; id++) {
        if (!(extra[id] & FP16_E_TINY_USER)) continue;
        for (uint32_t e = use_off[id]; e < use_off[id + 1]; e++) {
            uint32_t dst = use_dst[e];
            if (!dst || dst >= bound || !def_off[dst]) continue;
            const uint32_t *dx = in + def_off[dst];
            uint32_t dop = dx[0] & 0xffffu, dlen = dx[0] >> 16;
            if (dop == FP16_OpFDiv || (dop == FP16_OpExtInst && glsl_id && dlen >= 5 && dx[3] == glsl_id && fp16_is_glsl_singular(dx[4]))) {
                flags[dst] |= FP16_NO_DEC;
            }
        }
    }

    // Single-component (.x-only) depth-buffer sample guard (mode 1):
    // Keep a vec4 OpImageSample* whose only extracted channel is .x FP32 if it feeds FragCoord-derived math, matrix math, or (for ExplicitLod) OpFDiv.
    for (uint32_t id = 1; id < bound; id++) {
        if (!(extra[id] & FP16_E_SAMPLE_V4) || comp_mask[id] != 1u) continue;
        int is_expl = def_off[id] && (in[def_off[id]] & 0xffffu) == FP16_OpImageSampleExplicitLod;
        int depth_like = 0;
        for (uint32_t e = use_off[id]; e < use_off[id + 1] && !depth_like; e++) {
            uint32_t u = use_dst[e];
            if (!u || u >= bound) continue;
            if (flags[u] & FP16_FWD_FP32) { depth_like = 1; break; }
            for (uint32_t e2 = use_off[u]; e2 < use_off[u + 1] && !depth_like; e2++) {
                uint32_t v = use_dst[e2];
                if (!v || v >= bound || !def_off[v]) continue;
                uint32_t vop = in[def_off[v]] & 0xffffu;
                if ((flags[v] & FP16_FWD_FP32) || vop == FP16_OpMatrixTimesVector || vop == FP16_OpVectorTimesMatrix
                    || (mode == 1 && is_expl && vop == FP16_OpFDiv)) {
                    depth_like = 1;
                    break;
                }
                // Follow through an unpromoted Function/Private local variable (extract -> store local -> load -> FragCoord/matrix/FDiv)
                if (vop == FP16_OpVariable) {
                    for (uint32_t e3 = use_off[v]; e3 < use_off[v + 1] && !depth_like; e3++) {
                        uint32_t ld = use_dst[e3];
                        if (!ld || ld >= bound) continue;
                        for (uint32_t e4 = use_off[ld]; e4 < use_off[ld + 1]; e4++) {
                            uint32_t w2 = use_dst[e4];
                            if (!w2 || w2 >= bound || !def_off[w2]) continue;
                            uint32_t wop = in[def_off[w2]] & 0xffffu;
                            if ((flags[w2] & FP16_FWD_FP32) || wop == FP16_OpMatrixTimesVector || wop == FP16_OpVectorTimesMatrix
                                || (mode == 1 && is_expl && wop == FP16_OpFDiv)) {
                                depth_like = 1;
                                break;
                            }
                        }
                    }
                }
            }
        }
        if (depth_like) {
            flags[id] |= FP16_NO_DEC;
            for (uint32_t e = use_off[id]; e < use_off[id + 1]; e++) {
                uint32_t u = use_dst[e];
                if (u && u < bound && def_off[u] && (in[def_off[u]] & 0xffffu) == FP16_OpCompositeExtract) flags[u] |= FP16_NO_DEC;
            }
        }
    }

    // Stage A: Primary FP16 candidates (ALU, GLSL.std.450 math, safe vec4 color samples, and mode 2 smooth Input loads)
    const uint8_t taint_mask = FP16_HARD_FP32 | FP16_FWD_FP32 | FP16_HUGE_FWD | FP16_NO_DEC;
    for (size_t i = first_fn; i < nw;) {
        const uint32_t *x = in + i;
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        if (!fp16_no_result(op) && len >= 3 && x[2] < bound && def_off[x[2]] == i) {
            uint32_t rt = x[1], id = x[2];
            if (fp16_is_f32_ty(ty_kind[rt]) && !(flags[id] & taint_mask)) {
                if (fp16_is_alu(op)) {
                    flags[id] |= FP16_ELIG;
                } else if (op == FP16_OpExtInst && glsl_id && len >= 5 && x[3] == glsl_id && fp16_is_glsl_alu(x[4])) {
                    flags[id] |= FP16_ELIG;
                } else if (extra[id] & FP16_E_SAMPLE_V4) {
                    flags[id] |= FP16_ELIG;
                } else if (op == FP16_OpLoad && len >= 4 && x[3] < bound) {
                    uint32_t p = x[3], sc = ptr_sc[p] ? ptr_sc[p] - 1u : ~0u, root = var_root[p];
                    if (mode >= 2 && sc == FP16_SCInput && !(meta[p] & (FP16_M_FLAT | FP16_M_BUILTIN | FP16_M_NOPERSP))
                        && (!root || !(meta[root] & (FP16_M_FLAT | FP16_M_BUILTIN | FP16_M_NOPERSP)))) {
                        flags[id] |= FP16_ELIG;
                    } else if (root && fp16_is_sc_local(sc)) {
                        extra[id] |= FP16_E_GLUE;
                    }
                } else if (fp16_is_glue_op(op)) {
                    extra[id] |= FP16_E_GLUE;
                }
            }
        }
        i += len;
    }

    // Stage B: Glue & Function/Private local-load lattice (exact across loops/OpPhi in O(N + E))
    // 1. Seed FP16_SRC_FP32 on every ID that is NOT (FP16_ELIG | FP16_HAS_RELAXED | safe float constant | glue | local var with stores),
    //    and propagate forward ONLY through glue instructions and Function/Private local variables.
    wtop = 0;
    for (uint32_t id = 1; id < bound; id++) {
        uint32_t off = def_off[id];
        if (!off) continue;
        uint32_t op = in[off] & 0xffffu, len = in[off] >> 16;
        int is_local_var = op == FP16_OpVariable && ptr_sc[id] && fp16_is_sc_local(ptr_sc[id] - 1u);
        if (is_local_var) {
            int bad_local = (flags[id] & taint_mask) != 0 || bck_off[id] == bck_off[id + 1]; // tainted or never stored
            if (!bad_local && len >= 5 && in[off + 4] < bound && !(extra[in[off + 4]] & FP16_E_SAFE_K)) bad_local = 1;
            if (bad_local) { flags[id] |= FP16_SRC_FP32; work[wtop++] = id; }
            continue;
        }
        if ((flags[id] & (FP16_ELIG | FP16_HAS_RELAXED)) || (extra[id] & (FP16_E_SAFE_K | FP16_E_GLUE))) continue;
        if (use_off[id] < use_off[id + 1]) { flags[id] |= FP16_SRC_FP32; work[wtop++] = id; }
    }
    while (wtop) {
        uint32_t id = work[--wtop];
        for (uint32_t e = use_off[id]; e < use_off[id + 1]; e++) {
            uint32_t dst = use_dst[e];
            if (!dst || dst >= bound || (flags[dst] & FP16_SRC_FP32)) continue;
            uint32_t off = def_off[dst];
            int is_local_var = off && (in[off] & 0xffffu) == FP16_OpVariable && ptr_sc[dst] && fp16_is_sc_local(ptr_sc[dst] - 1u);
            if ((extra[dst] & FP16_E_GLUE) || is_local_var) {
                flags[dst] |= FP16_SRC_FP32;
                work[wtop++] = dst;
            }
        }
    }

    // 2. Propagate FP16_ACTIVE from primary FP16 IDs through non-SRC_FP32 glue and local variables.
    wtop = 0;
    for (uint32_t id = 1; id < bound; id++) {
        if (flags[id] & (FP16_ELIG | FP16_HAS_RELAXED)) {
            flags[id] |= FP16_ACTIVE;
            work[wtop++] = id;
        }
    }
    while (wtop) {
        uint32_t id = work[--wtop];
        for (uint32_t e = use_off[id]; e < use_off[id + 1]; e++) {
            uint32_t dst = use_dst[e];
            if (!dst || dst >= bound || (flags[dst] & (FP16_ACTIVE | FP16_SRC_FP32))) continue;
            uint32_t off = def_off[dst];
            int is_local_var = off && (in[off] & 0xffffu) == FP16_OpVariable && ptr_sc[dst] && fp16_is_sc_local(ptr_sc[dst] - 1u);
            if ((extra[dst] & FP16_E_GLUE) || is_local_var) {
                flags[dst] |= FP16_ACTIVE;
                work[wtop++] = dst;
            }
        }
    }

    // Promote pure-FP16 glue / local loads and count final new decorations
    for (uint32_t id = 1; id < bound; id++) {
        if ((extra[id] & FP16_E_GLUE) && !(flags[id] & (taint_mask | FP16_SRC_FP32)) && (flags[id] & FP16_ACTIVE)) {
            flags[id] |= FP16_ELIG;
        }
        if ((flags[id] & FP16_ELIG) && !(flags[id] & (taint_mask | FP16_HAS_RELAXED))) ndec++;
    }
    (void)has_calls;
    if (!ndec) goto done;

    // Emit patched SPIR-V: insert 3-word OpDecorate %id RelaxedPrecision at the end of Section 8 (Annotations)
    size_t ins = last_annot_end ? last_annot_end : first_sec9;
    if (ins > nw) { ndec = 0; goto done; }
    size_t new_nw = nw + (size_t)ndec * 3u;
    if (out) {
        uint32_t *res = malloc(new_nw * 4u);
        if (!res) { ndec = 0; goto done; }
        memcpy(res, in, ins * 4u);
        size_t pos = ins;
        for (uint32_t id = 1; id < bound; id++) {
            if ((flags[id] & FP16_ELIG) && !(flags[id] & (taint_mask | FP16_HAS_RELAXED))) {
                res[pos++] = (3u << 16) | FP16_OpDecorate;
                res[pos++] = id;
                res[pos++] = FP16_DecRelaxedPrecision;
            }
        }
        memcpy(res + pos, in + ins, (nw - ins) * 4u);
        *out = res;
    }
    if (out_nw) *out_nw = new_nw;

done:
    free(def_off); free(type_of); free(ptr_sc); free(ptr_elem); free(var_root);
    free(use_off); free(use_dst); free(bck_off); free(bck_dst); free(work);
    free(flags); free(meta); free(extra); free(ty_kind); free(vec_w); free(comp_mask);
    free(params);
    return ndec;
}
