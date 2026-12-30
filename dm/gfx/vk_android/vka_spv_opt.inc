// vka_spv_opt (included by vka_spvpatch.c; DM_VK_SPV_OPT): fast linear/near-linear C SPIR-V optimizer.
// Runs at shader module creation time, after the pattern-matching rewrites (narrow, wordidx, rawload, lowbits, etc.) and before load-sink / i64-ptr lowering.
// Even pre-existing libraries built with XLATE_DEBUG=1 (skipping Ryujinx's AstOptimizer) carry heavy debug metadata and Function OpVariable temp chains; this pass:
//   1. Strips debug bloat (OpName, OpMemberName, OpString, OpLine, OpNoLine, OpSource*, OpModuleProcessed, OpNop).
//   2. Promotes Function OpVariable locals via intra-block load forwarding + dead-store elimination + cross-block single-store mem2reg (Cooper-Harvey-Kennedy dominator tree
//      with O(1) Euler-tour dominance checks). 100% conservative on pointer escapes, AccessChain, FunctionCall pointer args, Volatile, decorations, and unreachable blocks.
//   3. Folds OpCopyObject, same-type OpBitcast, Bitcast(Bitcast(x)), OpCompositeExtract(OpCompositeConstruct / OpConstantComposite / OpCompositeInsert / OpVectorShuffle),
//      and identity OpVectorShuffle (zero new IDs or instructions allocated).
//   4. Backward worklist dead-code elimination (whitelist of provably pure ops + conditional liveness for unescaped Function variable stores) + dead annotation cleanup.
// Also provides vka_spv_scan: a single-pass opcode/feature bitmask pre-scan used by vka_shader.c to skip inapplicable SPIR-V passes without re-walking the module.

uint32_t vka_spv_scan(const uint32_t *w, size_t nw) {
    if (!w || nw < 5 || w[0] != 0x07230203u) return 0;
    uint32_t m = 0, glsl = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t h = w[i], op = h & 0xffffu, len = h >> 16;
        if (!len || i + len > nw) return 0;
        switch (op) {
        case 0: case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 317: case 330:
            m |= VKA_SPV_OPT_WORTH; break;
        case 11:   // OpExtInstImport
            if (len == 6 && !memcmp(w + i + 2, "GLSL.std.450", 13)) glsl = w[i + 1];
            break;
        case 12:   // OpExtInst
            if (len >= 5 && glsl && w[i + 3] == glsl && w[i + 4] == 58) m |= VKA_SPV_ROUND;   // PackHalf2x16
            break;
        case 15:   // OpEntryPoint
            if (len >= 2) {
                if (w[i + 1] == 0) m |= VKA_SPV_STAGE_VS;
                else if (w[i + 1] == 4) m |= VKA_SPV_STAGE_FS;
                else if (w[i + 1] == 5) m |= VKA_SPV_STAGE_CS;
            }
            break;
        case 29: m |= VKA_SPV_RTA; break;   // OpTypeRuntimeArray
        case 32:   // OpTypePointer
            if (len >= 3 && w[i + 2] == 5349u) m |= VKA_SPV_PHYS_PTR;
            break;
        case 59:   // OpVariable
            if (len >= 4 && w[i + 3] == 7u) m |= VKA_SPV_OPT_WORTH;
            break;
        case 71:   // OpDecorate
            if (len >= 3 && w[i + 2] == 13u) m |= VKA_SPV_NOPERSP;
            else if (len >= 4 && w[i + 2] == 34u && w[i + 3] != 0u) m |= VKA_SPV_POOL_SET;
            break;
        case 79: case 81: case 83: case 124:
            m |= VKA_SPV_OPT_WORTH; break;
        case 111: case 112: case 115: m |= VKA_SPV_ROUND; break;   // OpConvertSToF, OpConvertUToF, OpFConvert
        case 120: m |= VKA_SPV_CONV_PTR; break;                    // OpConvertUToPtr
        case 230: m |= VKA_SPV_ATOM_CAS; break;                    // OpAtomicCompareExchange
        case 246: m |= VKA_SPV_LOOP; break;                        // OpLoopMerge
        case 252: case 4416: m |= VKA_SPV_KILL; break;             // OpKill, OpTerminateInvocation
        default: break;
        }
        i += len;
    }
    return m;
}

enum {
    SO_Nop = 0, SO_Undef = 1, SO_SourceContinued = 2, SO_Source = 3, SO_SourceExtension = 4,
    SO_Name = 5, SO_MemberName = 6, SO_String = 7, SO_Line = 8, SO_ExtInstImport = 11, SO_ExtInst = 12,
    SO_TypeVoid = 19, SO_TypeBool = 20, SO_TypeInt = 21, SO_TypeFloat = 22, SO_TypeVector = 23,
    SO_TypeArray = 28, SO_TypeRuntimeArray = 29, SO_TypeStruct = 30, SO_TypePointer = 32,
    SO_TypeForwardPointer = 39, SO_ConstantTrue = 41, SO_ConstantComposite = 44, SO_SpecConstantOp = 52,
    SO_Function = 54, SO_FunctionParameter = 55, SO_FunctionEnd = 56, SO_FunctionCall = 57,
    SO_Variable = 59, SO_ImageTexelPointer = 60, SO_Load = 61, SO_Store = 62, SO_CopyMemory = 63,
    SO_CopyMemorySized = 64, SO_AccessChain = 65, SO_InBoundsAccessChain = 66, SO_PtrAccessChain = 67,
    SO_ArrayLength = 68, SO_InBoundsPtrAccessChain = 70, SO_Decorate = 71, SO_MemberDecorate = 72,
    SO_DecorationGroup = 73, SO_GroupDecorate = 74, SO_GroupMemberDecorate = 75,
    SO_VectorExtractDynamic = 77, SO_VectorInsertDynamic = 78, SO_VectorShuffle = 79,
    SO_CompositeConstruct = 80, SO_CompositeExtract = 81, SO_CompositeInsert = 82, SO_CopyObject = 83,
    SO_Transpose = 84, SO_ImageWrite = 99, SO_Bitcast = 124,
    SO_EmitVertex = 218, SO_EndPrimitive = 219, SO_EmitStreamVertex = 220, SO_EndStreamPrimitive = 221,
    SO_ControlBarrier = 224, SO_MemoryBarrier = 225, SO_AtomicLoad = 227, SO_AtomicStore = 228,
    SO_Phi = 245, SO_LoopMerge = 246, SO_SelectionMerge = 247, SO_Label = 248,
    SO_Branch = 249, SO_BranchConditional = 250, SO_Switch = 251, SO_Kill = 252,
    SO_Return = 253, SO_ReturnValue = 254, SO_Unreachable = 255, SO_LifetimeStart = 256, SO_LifetimeStop = 257,
    SO_NoLine = 317, SO_ModuleProcessed = 330, SO_DecorateId = 332,
    SO_TerminateInvocation = 4416, SO_DemoteToHelper = 5380,
    SO_DecorateString = 5632, SO_MemberDecorateString = 5633,
    SO_SCFunction = 7,
    SO_DecRestrict = 19, SO_DecAliased = 20, SO_DecVolatile = 21, SO_DecCoherent = 23,
    SO_DecNonWritable = 24, SO_DecNonReadable = 25, SO_DecNoContraction = 31, SO_DecInvariant = 15,
    SO_DecNonUniform = 5300,
    SO_DECO_ANY = 1, SO_DECO_SEM = 2,
    SO_CLS_UNKNOWN = 0, SO_CLS_PURE = 1, SO_CLS_EFFECT = 2, SO_CLS_NORESULT = 3
};

static int so_is_debug_op(uint32_t op, int keep_string) {
    switch (op) {
    case SO_Nop: case SO_SourceContinued: case SO_Source: case SO_SourceExtension:
    case SO_Name: case SO_MemberName: case SO_Line: case SO_NoLine: case SO_ModuleProcessed:
        return 1;
    case SO_String:
        return !keep_string;
    default: return 0;
    }
}

// Classify an instruction inside a function body (exact operand layout is known for PURE, EFFECT, NORESULT; UNKNOWN pins all operands).
static int so_classify(const uint32_t *x, uint32_t glsl_ext) {
    uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
    switch (op) {
    case SO_Nop: case SO_Line: case SO_NoLine:
    case SO_FunctionEnd:
    case SO_Store: case SO_CopyMemory: case SO_CopyMemorySized:
    case SO_ImageWrite:
    case SO_EmitVertex: case SO_EndPrimitive: case SO_EmitStreamVertex: case SO_EndStreamPrimitive:
    case SO_ControlBarrier: case SO_MemoryBarrier:
    case SO_AtomicStore:
    case SO_LoopMerge: case SO_SelectionMerge: case SO_Label:
    case SO_Branch: case SO_BranchConditional: case SO_Switch:
    case SO_Kill: case SO_Return: case SO_ReturnValue: case SO_Unreachable:
    case SO_LifetimeStart: case SO_LifetimeStop:
    case SO_TerminateInvocation: case SO_DemoteToHelper:
    case 4445: case 4446: case 4448: case 4449:   // TraceRayKHR, ExecuteCallableKHR, IgnoreIntersectionKHR, TerminateRayKHR
    case 4473: case 4474: case 4475: case 4476:   // RayQueryInitialize/Terminate/GenerateIntersection/ConfirmIntersectionKHR
    case 5294: case 5295: case 5299:              // EmitMeshTasksEXT, SetMeshOutputsEXT, WritePackedPrimitiveIndices4x8NV
    case 5364: case 5365:                         // Begin/EndInvocationInterlockEXT
        return SO_CLS_NORESULT;
    case SO_Function: case SO_FunctionParameter: case SO_FunctionCall:
    case 4477:                                    // OpRayQueryProceedKHR (mutates ray query)
    case 5614: case 5615: case 6035:              // OpAtomicFMin/FMax/FAddEXT
        return SO_CLS_EFFECT;
    case SO_Undef: case SO_Variable: case SO_ImageTexelPointer:
    case SO_AccessChain: case SO_InBoundsAccessChain: case SO_PtrAccessChain: case SO_InBoundsPtrAccessChain:
    case SO_ArrayLength:
    case SO_VectorExtractDynamic: case SO_VectorInsertDynamic: case SO_VectorShuffle:
    case SO_CompositeConstruct: case SO_CompositeExtract: case SO_CompositeInsert: case SO_CopyObject: case SO_Transpose:
    case 86: case 87: case 88: case 89: case 90: case 91: case 92: case 93: case 94:
    case 95: case 96: case 97: case 98: case 100: case 101: case 102: case 103: case 104: case 105: case 106: case 107:
    case 305: case 306: case 307: case 308: case 309: case 313: case 314: case 315: case 320:
    case SO_Phi:
    case 4428: case 4431:                         // OpGroupNonUniformQuadAll/Any, RotateKHR
    case 6016:                                    // OpRayQueryGetIntersectionTriangleVertexPositionsKHR
        return SO_CLS_PURE;
    case SO_Load:
        return (len <= 4 || !(x[4] & 1u)) ? SO_CLS_PURE : SO_CLS_EFFECT;   // Volatile load is an effect
    case SO_ExtInst:
        return (len >= 5 && glsl_ext && x[3] == glsl_ext && x[4] != 35u && x[4] != 51u) ? SO_CLS_PURE : SO_CLS_EFFECT;   // Modf/Frexp write through pointer
    default:
        if ((op >= 109u && op <= 124u) || (op >= 126u && op <= 205u) || (op >= 207u && op <= 216u)) return SO_CLS_PURE;
        if (op >= 227u && op <= 242u) return SO_CLS_EFFECT;   // OpAtomic*
        if ((op >= 333u && op <= 366u) || (op >= 4481u && op <= 4496u)) return SO_CLS_PURE;
        return SO_CLS_UNKNOWN;
    }
}

// Parse SPIR-V Memory Operands starting at word index `m` (mask word at x[m]), collecting any Scope ID operand indices (bits 3 and 4).
static int so_mem_op_ids(const uint32_t *x, uint32_t len, uint32_t m, uint32_t *out, int n, int max) {
    if (m >= len) return n;
    uint32_t mask = x[m], k = m + 1;
    if (mask & 0x02u) k++;   // Aligned (literal)
    if (mask & 0x08u) { if (k < len && n < max) out[n++] = k; k++; }   // MakePointerAvailable (scope ID)
    if (mask & 0x10u) { if (k < len && n < max) out[n++] = k; k++; }   // MakePointerVisible (scope ID)
    return n;
}

// Fill `pos[0..ret-1]` with the word indices of every ID operand (NOT result type, NOT result ID, NOT literals, NOT block labels) of a known function-body instruction.
// For instructions with many operands (e.g. huge OpPhi / OpCompositeConstruct / OpFunctionCall), returns -1 and caller uses so_id_op_at(x, k).
static int so_is_value_id_word(const uint32_t *x, uint32_t k) {
    uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
    if (k == 0 || k >= len) return 0;
    switch (op) {
    case SO_Nop: case SO_Line: case SO_NoLine: case SO_Label: case SO_FunctionEnd:
    case SO_EmitVertex: case SO_EndPrimitive: case SO_Kill: case SO_Return: case SO_Unreachable:
    case SO_TerminateInvocation: case SO_DemoteToHelper: case SO_LoopMerge: case SO_SelectionMerge: case SO_Branch:
    case SO_Function: case SO_FunctionParameter: case SO_Undef:
    case 4448: case 4449: case 5364: case 5365:
        return 0;
    case SO_BranchConditional: case SO_Switch: case SO_ReturnValue:
    case SO_EmitStreamVertex: case SO_EndStreamPrimitive:
    case SO_LifetimeStart: case SO_LifetimeStop:
    case 4474: case 4476:
        return k == 1;
    case SO_Store: case SO_CopyMemory:
        if (k == 1 || k == 2) return 1;
        if (len > 3) { uint32_t m[4]; int nm = so_mem_op_ids(x, len, 3, m, 0, 4); for (int i = 0; i < nm; i++) if (m[i] == k) return 1; }
        return 0;
    case SO_CopyMemorySized:
        if (k >= 1 && k <= 3) return 1;
        if (len > 4) { uint32_t m[4]; int nm = so_mem_op_ids(x, len, 4, m, 0, 4); for (int i = 0; i < nm; i++) if (m[i] == k) return 1; }
        return 0;
    case SO_ImageWrite:
        return k == 1 || k == 2 || k == 3 || k >= 5;   // k == 4 is Image Operands literal mask
    case SO_ControlBarrier: case SO_MemoryBarrier: case SO_AtomicStore:
    case 4445: case 4446: case 4473: case 4475: case 5294: case 5295: case 5299:
        return 1;
    case SO_Variable:
        return k == 4;   // optional initializer
    case SO_Load:
        if (k == 3) return 1;
        if (len > 4) { uint32_t m[4]; int nm = so_mem_op_ids(x, len, 4, m, 0, 4); for (int i = 0; i < nm; i++) if (m[i] == k) return 1; }
        return 0;
    case SO_ExtInst:
        return k == 3 || k >= 5;   // k == 4 is ext inst literal
    case SO_ArrayLength: case SO_CompositeExtract:
        return k == 3;
    case SO_VectorShuffle: case SO_CompositeInsert:
        return k == 3 || k == 4;
    case 87: case 88: case 91: case 92: case 95: case 98: case 305: case 306: case 313: case 320:
        return k == 3 || k == 4 || k >= 6;   // k == 5 is Image Operands literal mask
    case 89: case 90: case 93: case 94: case 96: case 97: case 307: case 308: case 314: case 315:
        return k == 3 || k == 4 || k == 5 || k >= 7;   // k == 6 is Image Operands literal mask
    case SO_Phi:
        return k >= 3 && ((k - 3u) & 1u) == 0u;   // odd indices >= 3 are value IDs; even indices >= 4 are block labels
    case 342: case 349: case 350: case 351: case 352: case 353: case 354: case 355: case 356:
    case 357: case 358: case 359: case 360: case 361:
        return k == 3 || k >= 5;   // k == 4 is GroupOperation literal
    default:
        return k >= 3;
    }
}

static uint32_t so_resolve(uint32_t *remap, uint32_t bound, uint32_t id) {
    if (id >= bound || !remap[id]) return id;
    uint32_t cur = id;
    for (int step = 0; step < 64 && cur < bound && remap[cur] && remap[cur] != cur; step++) cur = remap[cur];
    if (cur != id) remap[id] = cur;
    return cur;
}

typedef struct {
    uint32_t *buf, *off, *def_ins, *type_of, *type_op, *type_a1, *type_a2, *remap;
    uint8_t *alive, *deco, *pinned;
    uint32_t bound, glsl_ext;
    size_t nins, first_fn;
} so_ctx;

// Cooper-Harvey-Kennedy iterative dominators + Euler-tour intervals (tin, tout) for O(1) dominance queries.
typedef struct {
    uint32_t *tin, *tout;
    int32_t *rpo_num;
    uint32_t nblk;
} so_dom;

static void so_dom_free(so_dom *d) { free(d->tin); free(d->tout); free(d->rpo_num); memset(d, 0, sizeof *d); }

static int so_dom_build(so_dom *d, uint32_t nblk, const uint32_t *succ_off, const uint32_t *succ_dst,
                        const uint32_t *pred_off, const uint32_t *pred_src) {
    memset(d, 0, sizeof *d); d->nblk = nblk;
    if (!nblk) return 1;
    int32_t *rpo_num = malloc((size_t)nblk * sizeof *rpo_num);
    uint32_t *rpo = malloc((size_t)nblk * sizeof *rpo);
    uint32_t *stk_b = malloc((size_t)nblk * sizeof *stk_b);
    uint32_t *stk_e = malloc((size_t)nblk * sizeof *stk_e);
    int32_t *idom = malloc((size_t)nblk * sizeof *idom);
    uint8_t *vis = calloc(nblk, 1);
    uint32_t *tin = calloc(nblk, sizeof *tin), *tout = calloc(nblk, sizeof *tout);
    uint32_t *ch_head = malloc((size_t)nblk * sizeof *ch_head), *ch_next = malloc((size_t)nblk * sizeof *ch_next);
    if (!rpo_num || !rpo || !stk_b || !stk_e || !idom || !vis || !tin || !tout || !ch_head || !ch_next) {
        free(rpo_num); free(rpo); free(stk_b); free(stk_e); free(idom); free(vis); free(tin); free(tout); free(ch_head); free(ch_next);
        return 0;
    }
    for (uint32_t i = 0; i < nblk; i++) { rpo_num[i] = -1; idom[i] = -1; ch_head[i] = UINT32_MAX; ch_next[i] = UINT32_MAX; }
    // Iterative DFS post-order from entry block 0
    uint32_t sp = 0, npost = 0;
    vis[0] = 1; stk_b[sp] = 0; stk_e[sp] = succ_off[0]; sp++;
    while (sp) {
        uint32_t u = stk_b[sp - 1], e = stk_e[sp - 1], end = succ_off[u + 1];
        if (e < end) {
            stk_e[sp - 1] = e + 1;
            uint32_t v = succ_dst[e];
            if (v < nblk && !vis[v]) { vis[v] = 1; stk_b[sp] = v; stk_e[sp] = succ_off[v]; sp++; }
        } else {
            sp--;
            rpo[npost++] = u;   // post-order; reversed below
        }
    }
    for (uint32_t i = 0; i < npost / 2; i++) { uint32_t t = rpo[i]; rpo[i] = rpo[npost - 1 - i]; rpo[npost - 1 - i] = t; }
    for (uint32_t i = 0; i < npost; i++) rpo_num[rpo[i]] = (int32_t)i;
    idom[0] = 0;
    int changed = 1;
    for (uint32_t iter = 0; changed && iter < npost + 4u; iter++) {
        changed = 0;
        for (uint32_t ri = 1; ri < npost; ri++) {
            uint32_t b = rpo[ri];
            int32_t new_id = -1;
            for (uint32_t pe = pred_off[b]; pe < pred_off[b + 1]; pe++) {
                uint32_t p = pred_src[pe];
                if (p >= nblk || idom[p] < 0) continue;
                if (new_id < 0) new_id = (int32_t)p;
                else {
                    int32_t f1 = (int32_t)p, f2 = new_id;
                    while (f1 != f2) {
                        while (rpo_num[f1] > rpo_num[f2]) f1 = idom[f1];
                        while (rpo_num[f2] > rpo_num[f1]) f2 = idom[f2];
                    }
                    new_id = f1;
                }
            }
            if (new_id >= 0 && idom[b] != new_id) { idom[b] = new_id; changed = 1; }
        }
    }
    // Build dominator tree children lists and run iterative Euler tour for O(1) dominance queries
    for (uint32_t ri = 1; ri < npost; ri++) {
        uint32_t b = rpo[ri];
        if (idom[b] >= 0) { uint32_t p = (uint32_t)idom[b]; ch_next[b] = ch_head[p]; ch_head[p] = b; }
    }
    uint32_t timer = 0;
    sp = 0; stk_b[sp] = 0; stk_e[sp] = ch_head[0]; tin[0] = ++timer; sp++;
    while (sp) {
        uint32_t u = stk_b[sp - 1], c = stk_e[sp - 1];
        if (c != UINT32_MAX) {
            stk_e[sp - 1] = ch_next[c];
            tin[c] = ++timer;
            stk_b[sp] = c; stk_e[sp] = ch_head[c]; sp++;
        } else {
            tout[u] = timer;
            sp--;
        }
    }
    free(rpo); free(stk_b); free(stk_e); free(idom); free(vis); free(ch_head); free(ch_next);
    d->tin = tin; d->tout = tout; d->rpo_num = rpo_num;
    return 1;
}

static int so_dominates(const so_dom *d, uint32_t a, uint32_t b) {
    return a < d->nblk && b < d->nblk && d->rpo_num[a] >= 0 && d->rpo_num[b] >= 0 && d->tin[a] <= d->tin[b] && d->tout[b] <= d->tout[a];
}

// Mem2Reg (intra-block load forwarding + intra-block dead-store elimination + cross-block single-store promotion) + Copy/Bitcast/Composite folding for one function [fn_s..fn_e].
static int so_opt_func(so_ctx *c, size_t fn_s, size_t fn_e,
                       uint8_t *is_cand, uint8_t *escaped, uint32_t *blk_stamp, uint32_t *cur_val, uint32_t *cur_st,
                       uint32_t *scnt, uint32_t *lcnt, uint32_t *sblk, uint32_t *sidx, uint32_t *sval, uint32_t *lbl_to_blk) {
    uint32_t bound = c->bound;
    int any_change = 0;
    size_t fn_len = fn_e - fn_s + 1;
    // 1. Identify basic blocks and candidate scalar/vector Function variables (only in entry block before non-variable ops).
    uint32_t nblk = 0, ncand = 0, max_edges = 0;
    for (size_t idx = fn_s; idx <= fn_e; idx++) {
        if (!c->alive[idx]) continue;
        uint32_t *x = c->buf + c->off[idx];
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        if (op == SO_Label) nblk++;
        else if (op == SO_Branch) max_edges += 1;
        else if (op == SO_BranchConditional) max_edges += 2;
        else if (op == SO_Switch && len >= 3) max_edges += 1 + (len - 3) / 2;
    }
    if (!nblk) return 0;
    uint32_t *blk_s = malloc((size_t)nblk * sizeof *blk_s);
    uint32_t *blk_e = malloc((size_t)nblk * sizeof *blk_e);
    uint32_t *cand_ids = NULL, cand_cap = 0;
    uint32_t *lbl_ids = malloc((size_t)nblk * sizeof *lbl_ids);
    if (!blk_s || !blk_e || !lbl_ids) { free(blk_s); free(blk_e); free(lbl_ids); return -1; }
    uint32_t cur_b = UINT32_MAX;
    int in_entry_vars = 0;
    for (size_t idx = fn_s; idx <= fn_e; idx++) {
        if (!c->alive[idx]) continue;
        uint32_t *x = c->buf + c->off[idx];
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        if (op == SO_Label) {
            if (cur_b != UINT32_MAX) blk_e[cur_b] = (uint32_t)(idx - 1);
            cur_b = (cur_b == UINT32_MAX) ? 0u : cur_b + 1u;
            blk_s[cur_b] = (uint32_t)idx;
            blk_e[cur_b] = (uint32_t)idx;
            uint32_t lid = x[1];
            lbl_ids[cur_b] = lid;
            if (lid < bound) lbl_to_blk[lid] = cur_b + 1u;
            in_entry_vars = (cur_b == 0u);
            continue;
        }
        if (cur_b != UINT32_MAX) blk_e[cur_b] = (uint32_t)idx;
        if (in_entry_vars) {
            if (op == SO_Variable) {
                if (len == 4 && x[3] == SO_SCFunction && x[2] < bound && x[1] < bound &&
                    !(c->deco[x[2]] & SO_DECO_ANY) && !c->pinned[x[2]] && c->type_op[x[1]] == SO_TypePointer) {
                    uint32_t pt = c->type_a2[x[1]];
                    uint32_t top = pt < bound ? c->type_op[pt] : 0;
                    if (top == SO_TypeBool || top == SO_TypeInt || top == SO_TypeFloat || top == SO_TypeVector) {
                        uint32_t vid = x[2];
                        if (ncand == cand_cap) {
                            uint32_t nc = cand_cap ? cand_cap * 2u : 64u;
                            uint32_t *p = realloc(cand_ids, (size_t)nc * sizeof *p);
                            if (!p) goto fail;
                            cand_ids = p; cand_cap = nc;
                        }
                        is_cand[vid] = 1; escaped[vid] = 0; scnt[vid] = 0; lcnt[vid] = 0;
                        cand_ids[ncand++] = vid;
                    }
                }
            } else in_entry_vars = 0;
        }
    }
    if (cur_b != UINT32_MAX) blk_e[cur_b] = (uint32_t)fn_e;

    // 2. Escape analysis for candidate Function variables across the entire function.
    if (ncand) {
        for (size_t idx = fn_s; idx <= fn_e; idx++) {
            if (!c->alive[idx]) continue;
            uint32_t *x = c->buf + c->off[idx];
            uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
            if (op == SO_Variable) continue;
            if (op == SO_Store && len == 3 && x[1] < bound && is_cand[x[1]]) {
                if (x[2] < bound && is_cand[x[2]]) escaped[x[2]] = 1;
                continue;
            }
            if (op == SO_Load && len == 4 && x[3] < bound && is_cand[x[3]]) {
                if (x[2] < bound && ((c->deco[x[2]] & SO_DECO_SEM) || c->pinned[x[2]])) escaped[x[3]] = 1;
                continue;
            }
            int cls = so_classify(x, c->glsl_ext);
            for (uint32_t k = 1; k < len; k++) {
                if (cls != SO_CLS_UNKNOWN && !so_is_value_id_word(x, k)) continue;
                uint32_t id = x[k];
                if (id < bound && is_cand[id]) escaped[id] = 1;
            }
        }

        // 3. Step 2A: Intra-block load forwarding + intra-block dead-store elimination (O(1) per-block reset via stamp).
        uint32_t stamp_base = 1;
        // Ensure stamps don't collide with previous functions: clear only cand_ids entries (O(ncand)).
        for (uint32_t ci = 0; ci < ncand; ci++) blk_stamp[cand_ids[ci]] = 0;
        for (uint32_t b = 0; b < nblk; b++) {
            uint32_t st = stamp_base + b;
            for (uint32_t idx = blk_s[b]; idx <= blk_e[b]; idx++) {
                if (!c->alive[idx]) continue;
                uint32_t *x = c->buf + c->off[idx];
                uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
                if (op == SO_Store && len == 3 && x[1] < bound && is_cand[x[1]] && !escaped[x[1]]) {
                    uint32_t v = x[1], val = so_resolve(c->remap, bound, x[2]);
                    if (blk_stamp[v] == st) {
                        // Earlier store in the SAME block had all intervening loads forwarded and is now overwritten -> dead!
                        c->alive[cur_st[v]] = 0;
                        any_change = 1;
                    }
                    blk_stamp[v] = st; cur_val[v] = val; cur_st[v] = idx;
                } else if (op == SO_Load && len == 4 && x[3] < bound && is_cand[x[3]] && !escaped[x[3]]) {
                    uint32_t v = x[3], res = x[2];
                    if (blk_stamp[v] == st && res < bound) {
                        uint32_t rv = so_resolve(c->remap, bound, cur_val[v]);
                        if (rv != res) {
                            c->remap[res] = rv;
                            c->alive[idx] = 0;
                            any_change = 1;
                        }
                    }
                }
            }
        }

        // 4. Step 2B: Count surviving stores/loads per unescaped candidate; drop 0-load locals; promote single-store dominated locals.
        int need_dom = 0;
        for (uint32_t b = 0; b < nblk; b++) {
            for (uint32_t idx = blk_s[b]; idx <= blk_e[b]; idx++) {
                if (!c->alive[idx]) continue;
                uint32_t *x = c->buf + c->off[idx];
                uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
                if (op == SO_Store && len == 3 && x[1] < bound && is_cand[x[1]] && !escaped[x[1]]) {
                    uint32_t v = x[1];
                    scnt[v]++; sblk[v] = b; sidx[v] = idx; sval[v] = x[2];
                } else if (op == SO_Load && len == 4 && x[3] < bound && is_cand[x[3]] && !escaped[x[3]]) {
                    lcnt[x[3]]++;
                }
            }
        }
        for (uint32_t ci = 0; ci < ncand; ci++) {
            uint32_t v = cand_ids[ci];
            if (!escaped[v] && scnt[v] == 1 && lcnt[v] > 0) { need_dom = 1; break; }
        }

        // Build CFG + dominator tree ONLY if cross-block single-store promotion has candidates (and nblk > 1).
        so_dom dom = {0};
        int dom_ready = 0;
        if (need_dom && nblk > 1) {
            uint32_t *sc = calloc(nblk + 1u, sizeof *sc), *pc = calloc(nblk + 1u, sizeof *pc);
            uint32_t *sd = malloc((size_t)(max_edges + 1u) * sizeof *sd), *ps = malloc((size_t)(max_edges + 1u) * sizeof *ps);
            if (!sc || !pc || !sd || !ps) { free(sc); free(pc); free(sd); free(ps); goto fail; }
            for (uint32_t b = 0; b < nblk; b++) {
                uint32_t ti = blk_e[b];
                while (ti > blk_s[b] && !c->alive[ti]) ti--;
                const uint32_t *x = c->buf + c->off[ti];
                uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
                if (op == SO_Branch && len >= 2 && x[1] < bound && lbl_to_blk[x[1]]) {
                    uint32_t t = lbl_to_blk[x[1]] - 1u; sc[b + 1]++; pc[t + 1]++;
                } else if (op == SO_BranchConditional && len >= 4) {
                    if (x[2] < bound && lbl_to_blk[x[2]]) { uint32_t t = lbl_to_blk[x[2]] - 1u; sc[b + 1]++; pc[t + 1]++; }
                    if (x[3] < bound && lbl_to_blk[x[3]]) { uint32_t t = lbl_to_blk[x[3]] - 1u; sc[b + 1]++; pc[t + 1]++; }
                } else if (op == SO_Switch && len >= 3) {
                    if (x[2] < bound && lbl_to_blk[x[2]]) { uint32_t t = lbl_to_blk[x[2]] - 1u; sc[b + 1]++; pc[t + 1]++; }
                    // Note: OpSwitch selector can be 32-bit (1 word literal) or 64-bit (2 word literal). Check selector bit width!
                    uint32_t sel_t = x[1] < bound ? c->type_of[x[1]] : 0;
                    uint32_t lit_w = (sel_t < bound && c->type_op[sel_t] == SO_TypeInt && c->type_a1[sel_t] == 64u) ? 2u : 1u;
                    for (uint32_t k = 3u + lit_w; k < len; k += lit_w + 1u)
                        if (x[k] < bound && lbl_to_blk[x[k]]) { uint32_t t = lbl_to_blk[x[k]] - 1u; sc[b + 1]++; pc[t + 1]++; }
                }
            }
            for (uint32_t b = 1; b <= nblk; b++) { sc[b] += sc[b - 1]; pc[b] += pc[b - 1]; }
            uint32_t *sw = malloc((size_t)nblk * sizeof *sw), *pw = malloc((size_t)nblk * sizeof *pw);
            if (!sw || !pw) { free(sc); free(pc); free(sd); free(ps); free(sw); free(pw); goto fail; }
            memcpy(sw, sc, (size_t)nblk * sizeof *sw); memcpy(pw, pc, (size_t)nblk * sizeof *pw);
            for (uint32_t b = 0; b < nblk; b++) {
                uint32_t ti = blk_e[b];
                while (ti > blk_s[b] && !c->alive[ti]) ti--;
                const uint32_t *x = c->buf + c->off[ti];
                uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
                if (op == SO_Branch && len >= 2 && x[1] < bound && lbl_to_blk[x[1]]) {
                    uint32_t t = lbl_to_blk[x[1]] - 1u; sd[sw[b]++] = t; ps[pw[t]++] = b;
                } else if (op == SO_BranchConditional && len >= 4) {
                    if (x[2] < bound && lbl_to_blk[x[2]]) { uint32_t t = lbl_to_blk[x[2]] - 1u; sd[sw[b]++] = t; ps[pw[t]++] = b; }
                    if (x[3] < bound && lbl_to_blk[x[3]]) { uint32_t t = lbl_to_blk[x[3]] - 1u; sd[sw[b]++] = t; ps[pw[t]++] = b; }
                } else if (op == SO_Switch && len >= 3) {
                    if (x[2] < bound && lbl_to_blk[x[2]]) { uint32_t t = lbl_to_blk[x[2]] - 1u; sd[sw[b]++] = t; ps[pw[t]++] = b; }
                    uint32_t sel_t = x[1] < bound ? c->type_of[x[1]] : 0;
                    uint32_t lit_w = (sel_t < bound && c->type_op[sel_t] == SO_TypeInt && c->type_a1[sel_t] == 64u) ? 2u : 1u;
                    for (uint32_t k = 3u + lit_w; k < len; k += lit_w + 1u)
                        if (x[k] < bound && lbl_to_blk[x[k]]) { uint32_t t = lbl_to_blk[x[k]] - 1u; sd[sw[b]++] = t; ps[pw[t]++] = b; }
                }
            }
            dom_ready = so_dom_build(&dom, nblk, sc, sd, pc, ps);
            free(sc); free(pc); free(sd); free(ps); free(sw); free(pw);
            if (!dom_ready) goto fail;
        }

        // Reuse `escaped[v]` bit 1 (0x02) to mark candidates whose single store dominates all loads; bit 2 (0x04) for dead 0-load candidates.
        for (uint32_t ci = 0; ci < ncand; ci++) {
            uint32_t v = cand_ids[ci];
            if (escaped[v]) continue;
            if (lcnt[v] == 0) escaped[v] = 4u;
            else if (scnt[v] == 1) {
                if (nblk == 1 || (dom_ready && dom.rpo_num[sblk[v]] >= 0)) escaped[v] = 2u;   // tentative: checked against every load below
            }
        }
        // Verify dominance for every surviving load of every tentative single-store candidate
        if (need_dom) {
            for (uint32_t b = 0; b < nblk; b++) {
                for (uint32_t idx = blk_s[b]; idx <= blk_e[b]; idx++) {
                    if (!c->alive[idx]) continue;
                    const uint32_t *x = c->buf + c->off[idx];
                    if ((x[0] & 0xffffu) == SO_Load && (x[0] >> 16) == 4 && x[3] < bound && escaped[x[3]] == 2u) {
                        uint32_t v = x[3], sb = sblk[v];
                        int ok = (nblk == 1) ? (idx > sidx[v]) : (so_dominates(&dom, sb, b) && (b != sb || idx > sidx[v]));
                        if (!ok) escaped[v] = 0;
                    }
                }
            }
        }
        so_dom_free(&dom);

        // Apply 0-load dead local removal and single-store promotion
        int promoted = 0;
        for (uint32_t ci = 0; ci < ncand; ci++) {
            uint32_t v = cand_ids[ci];
            if (escaped[v] == 2u || escaped[v] == 4u) {
                if (c->def_ins[v]) c->alive[c->def_ins[v] - 1u] = 0;   // delete OpVariable
                promoted = 1; any_change = 1;
            }
        }
        if (promoted) {
            for (size_t idx = fn_s; idx <= fn_e; idx++) {
                if (!c->alive[idx]) continue;
                const uint32_t *x = c->buf + c->off[idx];
                uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
                if (op == SO_Store && len == 3 && x[1] < bound && (escaped[x[1]] == 2u || escaped[x[1]] == 4u)) {
                    c->alive[idx] = 0;
                } else if (op == SO_Load && len == 4 && x[3] < bound && escaped[x[3]] == 2u && x[2] < bound) {
                    uint32_t rv = so_resolve(c->remap, bound, sval[x[3]]);
                    if (rv != x[2]) { c->remap[x[2]] = rv; c->alive[idx] = 0; }
                }
            }
        }

        // Clear candidate flags for this function (O(ncand))
        for (uint32_t ci = 0; ci < ncand; ci++) { uint32_t v = cand_ids[ci]; is_cand[v] = 0; escaped[v] = 0; }
    }

    // 5. Pass 3: Forward operand remapping + Copy / Bitcast / CompositeExtract / VectorShuffle folding.
    // Run in instruction order; if any folding occurs (or Mem2Reg remapped anything), sweep once after to catch OpPhi back-edges.
    int folded = 0;
    for (size_t idx = fn_s; idx <= fn_e; idx++) {
        if (!c->alive[idx]) continue;
        uint32_t *x = c->buf + c->off[idx];
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        int cls = so_classify(x, c->glsl_ext);
        if (cls != SO_CLS_UNKNOWN) {
            for (uint32_t k = 1; k < len; k++) {
                if (!so_is_value_id_word(x, k)) continue;
                uint32_t orig = x[k], r = so_resolve(c->remap, bound, orig);
                if (r != orig) { x[k] = r; any_change = 1; }
            }
        }
        if (cls != SO_CLS_PURE || len < 4) continue;
        uint32_t rt = x[1], res = x[2];
        if (res >= bound || rt >= bound || c->pinned[res] || (c->deco[res] & SO_DECO_SEM)) continue;

        if (op == SO_CopyObject && len == 4) {
            uint32_t src = so_resolve(c->remap, bound, x[3]);
            if (src != res) { c->remap[res] = src; c->alive[idx] = 0; folded = 1; any_change = 1; }
        } else if (op == SO_Bitcast && len == 4) {
            uint32_t src = so_resolve(c->remap, bound, x[3]);
            uint32_t st = src < bound ? c->type_of[src] : 0;
            if (st == rt && src != res) {
                c->remap[res] = src; c->alive[idx] = 0; folded = 1; any_change = 1;
            } else if (src < bound && c->def_ins[src] && c->def_ins[src] - 1u >= c->first_fn) {
                const uint32_t *dx = c->buf + c->off[c->def_ins[src] - 1u];
                if ((dx[0] & 0xffffu) == SO_Bitcast && (dx[0] >> 16) == 4) {
                    uint32_t y = so_resolve(c->remap, bound, dx[3]);
                    uint32_t yt = y < bound ? c->type_of[y] : 0;
                    if (yt == rt && y != res) {
                        c->remap[res] = y; c->alive[idx] = 0; folded = 1; any_change = 1;
                    } else if (yt && yt < bound && c->type_op[rt] != SO_TypePointer && c->type_op[yt] != SO_TypePointer && y != src) {
                        x[3] = y; any_change = 1;
                    }
                }
            }
        } else if (op == SO_CompositeExtract && len == 5) {
            for (int step = 0; step < 8; step++) {
                uint32_t comp = so_resolve(c->remap, bound, x[3]), k = x[4];
                if (comp >= bound || !c->def_ins[comp]) break;
                const uint32_t *dx = c->buf + c->off[c->def_ins[comp] - 1u];
                uint32_t dop = dx[0] & 0xffffu, dlen = dx[0] >> 16;
                if (dop == SO_CompositeConstruct || dop == SO_ConstantComposite) {
                    uint32_t ct = dx[1], m = dlen - 3u;
                    if (ct >= bound) break;
                    uint32_t ctop = c->type_op[ct];
                    if (ctop == SO_TypeVector && dop == SO_CompositeConstruct) {
                        uint32_t pos = 0; int hit = 0;
                        for (uint32_t j = 0; j < m; j++) {
                            uint32_t ej = so_resolve(c->remap, bound, dx[3 + j]);
                            uint32_t et = ej < bound ? c->type_of[ej] : 0;
                            if (!et || et >= bound) { hit = -1; break; }
                            uint32_t cw = (c->type_op[et] == SO_TypeVector) ? c->type_a2[et] : 1u;
                            if (k >= pos && k < pos + cw) {
                                if (cw == 1u && et == rt && ej != res) {
                                    c->remap[res] = ej; c->alive[idx] = 0; folded = 1; any_change = 1; hit = 2;
                                } else if (cw > 1u && c->type_op[et] == SO_TypeVector) {
                                    x[3] = ej; x[4] = k - pos; any_change = 1; hit = 1;
                                }
                                break;
                            }
                            pos += cw;
                        }
                        if (hit != 1) break;
                    } else if ((ctop == SO_TypeStruct || ctop == SO_TypeArray || (ctop == SO_TypeVector && dop == SO_ConstantComposite)) && k < m) {
                        uint32_t ek = so_resolve(c->remap, bound, dx[3 + k]);
                        if (ek < bound && c->type_of[ek] == rt && ek != res) {
                            c->remap[res] = ek; c->alive[idx] = 0; folded = 1; any_change = 1;
                        }
                        break;
                    } else break;
                } else if (dop == SO_CompositeInsert && dlen == 6) {
                    if (dx[5] == k) {
                        uint32_t obj = so_resolve(c->remap, bound, dx[3]);
                        if (obj < bound && c->type_of[obj] == rt && obj != res) {
                            c->remap[res] = obj; c->alive[idx] = 0; folded = 1; any_change = 1;
                        }
                        break;
                    } else {
                        uint32_t prev = so_resolve(c->remap, bound, dx[4]);
                        if (prev == comp) break;
                        x[3] = prev; any_change = 1;
                    }
                } else if (dop == SO_VectorShuffle && dlen > 5u + k) {
                    uint32_t sel = dx[5 + k];
                    uint32_t v1 = so_resolve(c->remap, bound, dx[3]), v2 = so_resolve(c->remap, bound, dx[4]);
                    uint32_t t1 = v1 < bound ? c->type_of[v1] : 0, t2 = v2 < bound ? c->type_of[v2] : 0;
                    uint32_t n1 = (t1 < bound && c->type_op[t1] == SO_TypeVector) ? c->type_a2[t1] : 0;
                    uint32_t n2 = (t2 < bound && c->type_op[t2] == SO_TypeVector) ? c->type_a2[t2] : 0;
                    if (sel < n1) { x[3] = v1; x[4] = sel; any_change = 1; }
                    else if (sel != 0xffffffffu && sel - n1 < n2) { x[3] = v2; x[4] = sel - n1; any_change = 1; }
                    else break;
                } else break;
            }
        } else if (op == SO_VectorShuffle && len >= 7) {
            uint32_t kcnt = len - 5u;
            uint32_t v1 = so_resolve(c->remap, bound, x[3]), v2 = so_resolve(c->remap, bound, x[4]);
            uint32_t t1 = v1 < bound ? c->type_of[v1] : 0, t2 = v2 < bound ? c->type_of[v2] : 0;
            uint32_t n1 = (t1 < bound && c->type_op[t1] == SO_TypeVector) ? c->type_a2[t1] : 0;
            int id1 = (t1 == rt && v1 != res), id2 = (t2 == rt && v2 != res && n1 > 0);
            for (uint32_t j = 0; j < kcnt && (id1 || id2); j++) {
                if (x[5 + j] != j) id1 = 0;
                if (x[5 + j] != n1 + j) id2 = 0;
            }
            if (id1) { c->remap[res] = v1; c->alive[idx] = 0; folded = 1; any_change = 1; }
            else if (id2) { c->remap[res] = v2; c->alive[idx] = 0; folded = 1; any_change = 1; }
        }
    }

    // Re-apply remap to catch OpPhi back-edges (values defined later in loop bodies and folded above).
    if (folded) {
        for (size_t idx = fn_s; idx <= fn_e; idx++) {
            if (!c->alive[idx]) continue;
            uint32_t *x = c->buf + c->off[idx];
            uint32_t len = x[0] >> 16;
            int cls = so_classify(x, c->glsl_ext);
            if (cls == SO_CLS_UNKNOWN) continue;
            for (uint32_t k = 1; k < len; k++) {
                if (!so_is_value_id_word(x, k)) continue;
                uint32_t orig = x[k], r = so_resolve(c->remap, bound, orig);
                if (r != orig) { x[k] = r; any_change = 1; }
            }
        }
    }

    for (uint32_t b = 0; b < nblk; b++) if (lbl_ids[b] < bound) lbl_to_blk[lbl_ids[b]] = 0;
    free(blk_s); free(blk_e); free(cand_ids); free(lbl_ids);
    (void)fn_len;
    return any_change;
fail:
    for (uint32_t ci = 0; ci < ncand; ci++) { uint32_t v = cand_ids[ci]; is_cand[v] = 0; escaped[v] = 0; }
    for (uint32_t b = 0; b < nblk; b++) if (lbl_ids[b] < bound) lbl_to_blk[lbl_ids[b]] = 0;
    free(blk_s); free(blk_e); free(cand_ids); free(lbl_ids);
    return -1;
}

uint32_t *vka_spv_opt(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (!w || nw < 5 || w[0] != 0x07230203u || !w[3] || w[3] > (1u << 22)) return NULL;
    uint32_t bound = w[3];
    size_t nins = 0, first_fn = SIZE_MAX;
    int has_nonsem = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffffu, len = w[i] >> 16;
        if (!len || i + len > nw) return NULL;
        if (op == SO_Function && first_fn == SIZE_MAX) first_fn = nins;
        if (op == SO_ExtInstImport && len >= 5 && !memcmp(w + i + 2, "NonSemantic.", 12)) has_nonsem = 1;
        nins++; i += len;
    }
    if (first_fn == SIZE_MAX) first_fn = nins;
    if (!nins) return NULL;

    so_ctx C = {.bound = bound, .nins = nins, .first_fn = first_fn}, *c = &C;
    uint8_t *is_cand = NULL, *escaped = NULL, *live = NULL, *id_alive = NULL, *dce_local = NULL;
    uint32_t *blk_stamp = NULL, *cur_val = NULL, *cur_st = NULL, *scnt = NULL, *lcnt = NULL, *sblk = NULL, *sidx = NULL, *sval = NULL, *lbl_to_blk = NULL;
    uint32_t *wl = NULL, *st_head = NULL, *st_next = NULL;
    uint32_t *out = NULL;
    c->buf = malloc(nw * 4);
    c->off = malloc(nins * sizeof *c->off);
    c->alive = malloc(nins);
    c->def_ins = calloc(bound, sizeof *c->def_ins);
    c->type_of = calloc(bound, sizeof *c->type_of);
    c->type_op = calloc(bound, sizeof *c->type_op);
    c->type_a1 = calloc(bound, sizeof *c->type_a1);
    c->type_a2 = calloc(bound, sizeof *c->type_a2);
    c->remap = calloc(bound, sizeof *c->remap);
    c->deco = calloc(bound, 1);
    c->pinned = calloc(bound, 1);
    if (!c->buf || !c->off || !c->alive || !c->def_ins || !c->type_of || !c->type_op || !c->type_a1 || !c->type_a2 || !c->remap || !c->deco || !c->pinned) goto fail;
    memcpy(c->buf, w, nw * 4);
    memset(c->alive, 1, nins);

    // Index instructions, strip debug ops, collect types/constants/decorations, and pin operands of unknown opcodes.
    int changed = 0;
    size_t idx = 0;
    for (size_t i = 5; i < nw; idx++) {
        uint32_t *x = c->buf + i;
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        c->off[idx] = (uint32_t)i;
        i += len;
        if (so_is_debug_op(op, has_nonsem)) { c->alive[idx] = 0; changed = 1; continue; }
        if (idx < first_fn) {
            if (op == SO_ExtInstImport && len == 6 && !memcmp(x + 2, "GLSL.std.450", 13)) c->glsl_ext = x[1];
            else if (op == SO_Decorate && len >= 3 && x[1] < bound) {
                uint32_t dec = x[2];
                c->deco[x[1]] |= SO_DECO_ANY;
                if (dec == SO_DecNonUniform || dec == SO_DecNoContraction || dec == SO_DecInvariant ||
                    dec == SO_DecRestrict || dec == SO_DecAliased || dec == SO_DecVolatile ||
                    dec == SO_DecCoherent || dec == SO_DecNonWritable || dec == SO_DecNonReadable)
                    c->deco[x[1]] |= SO_DECO_SEM;
            } else if ((op == SO_DecorateId || op == SO_DecorateString) && len >= 3 && x[1] < bound) {
                c->deco[x[1]] |= SO_DECO_ANY | SO_DECO_SEM;
            } else if (op == SO_GroupDecorate && len >= 2) {
                for (uint32_t k = 2; k < len; k++) if (x[k] < bound) c->deco[x[k]] |= SO_DECO_ANY | SO_DECO_SEM;
            } else if (op >= SO_TypeVoid && op <= SO_TypeForwardPointer && len >= 2 && x[1] < bound) {
                uint32_t tid = x[1];
                c->def_ins[tid] = (uint32_t)(idx + 1u);
                c->type_op[tid] = op;
                if (len >= 3) c->type_a1[tid] = x[2];
                if (len >= 4) c->type_a2[tid] = x[3];
            } else if (((op >= SO_ConstantTrue && op <= SO_SpecConstantOp) || op == SO_Undef || op == SO_Variable) && len >= 3 && x[2] < bound) {
                c->def_ins[x[2]] = (uint32_t)(idx + 1u);
                c->type_of[x[2]] = x[1];
            }
        } else {
            int cls = so_classify(x, c->glsl_ext);
            if (cls == SO_CLS_UNKNOWN) {
                for (uint32_t k = 1; k < len; k++) if (x[k] < bound) c->pinned[x[k]] = 1;
            } else if (cls != SO_CLS_NORESULT && len >= 3 && x[2] < bound) {
                c->def_ins[x[2]] = (uint32_t)(idx + 1u);
                c->type_of[x[2]] = x[1];
            } else if (op == SO_Label && len >= 2 && x[1] < bound) {
                c->def_ins[x[1]] = (uint32_t)(idx + 1u);
            }
        }
    }

    // Passes 2 & 3: Mem2Reg + Copy/Bitcast/Composite folding per function.
    if (first_fn < nins) {
        is_cand = calloc(bound, 1); escaped = calloc(bound, 1);
        blk_stamp = calloc(bound, 4); cur_val = calloc(bound, 4); cur_st = calloc(bound, 4);
        scnt = calloc(bound, 4); lcnt = calloc(bound, 4); sblk = calloc(bound, 4);
        sidx = calloc(bound, 4); sval = calloc(bound, 4); lbl_to_blk = calloc(bound, 4);
        if (!is_cand || !escaped || !blk_stamp || !cur_val || !cur_st || !scnt || !lcnt || !sblk || !sidx || !sval || !lbl_to_blk) goto fail;
        for (size_t s = first_fn; s < nins;) {
            if (!c->alive[s] || (c->buf[c->off[s]] & 0xffffu) != SO_Function) { s++; continue; }
            size_t e = s + 1;
            while (e < nins && (!c->alive[e] || (c->buf[c->off[e]] & 0xffffu) != SO_FunctionEnd)) e++;
            if (e >= nins) break;
            int rc = so_opt_func(c, s, e, is_cand, escaped, blk_stamp, cur_val, cur_st, scnt, lcnt, sblk, sidx, sval, lbl_to_blk);
            if (rc < 0) goto fail;
            if (rc > 0) changed = 1;
            s = e + 1;
        }
    }

    // Pass 4: Backward worklist DCE with conditional liveness for stores to unescaped Function variables.
    if (first_fn < nins) {
        live = calloc(nins, 1);
        wl = malloc(nins * sizeof *wl);
        dce_local = calloc(bound, 1);   // 1: unescaped Function OpVariable candidate for conditional store liveness
        st_head = malloc((size_t)bound * sizeof *st_head);
        st_next = malloc(nins * sizeof *st_next);
        if (!live || !wl || !dce_local || !st_head || !st_next) goto fail;
        for (uint32_t i = 0; i < bound; i++) st_head[i] = UINT32_MAX;

        // Mark unescaped Function variables inside functions (so stores to dead-loaded locals don't force dead chains alive).
        for (size_t k = first_fn; k < nins; k++) {
            if (!c->alive[k]) continue;
            const uint32_t *x = c->buf + c->off[k];
            uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
            if (op == SO_Variable && len == 4 && x[3] == SO_SCFunction && x[2] < bound && !(c->deco[x[2]] & SO_DECO_ANY) && !c->pinned[x[2]])
                dce_local[x[2]] = 1;
        }
        for (size_t k = first_fn; k < nins; k++) {
            if (!c->alive[k]) continue;
            const uint32_t *x = c->buf + c->off[k];
            uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
            if (op == SO_Variable) continue;
            if (op == SO_Store && len == 3 && x[1] < bound && dce_local[x[1]]) {
                if (x[2] < bound && dce_local[x[2]]) dce_local[x[2]] = 0;
                continue;
            }
            if (op == SO_Load && len == 4 && x[3] < bound && dce_local[x[3]]) continue;
            int cls = so_classify(x, c->glsl_ext);
            for (uint32_t j = 1; j < len; j++) {
                if (cls != SO_CLS_UNKNOWN && !so_is_value_id_word(x, j)) continue;
                if (x[j] < bound) dce_local[x[j]] = 0;
            }
        }

        size_t wln = 0;
        for (size_t k = first_fn; k < nins; k++) {
            if (!c->alive[k]) continue;
            const uint32_t *x = c->buf + c->off[k];
            uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
            if (op == SO_Store && len == 3 && x[1] < bound && dce_local[x[1]]) {
                st_next[k] = st_head[x[1]]; st_head[x[1]] = (uint32_t)k;
                continue;   // activated only if a live load makes x[1] live
            }
            int cls = so_classify(x, c->glsl_ext);
            if (cls != SO_CLS_PURE || (len >= 3 && x[2] < bound && c->pinned[x[2]])) {
                live[k] = 1; wl[wln++] = (uint32_t)k;
            }
        }
        while (wln) {
            uint32_t k = wl[--wln];
            const uint32_t *x = c->buf + c->off[k];
            uint32_t len = x[0] >> 16;
            int cls = so_classify(x, c->glsl_ext);
            for (uint32_t j = 1; j < len; j++) {
                if (cls != SO_CLS_UNKNOWN && !so_is_value_id_word(x, j)) continue;
                uint32_t id = x[j];
                if (id >= bound || !c->def_ins[id]) continue;
                uint32_t d = c->def_ins[id] - 1u;
                if (d >= first_fn && c->alive[d] && !live[d]) {
                    live[d] = 1; wl[wln++] = d;
                    if (dce_local[id]) {
                        for (uint32_t sk = st_head[id]; sk != UINT32_MAX; sk = st_next[sk]) {
                            if (!live[sk]) { live[sk] = 1; wl[wln++] = sk; }
                        }
                    }
                }
            }
        }
        for (size_t k = first_fn; k < nins; k++) {
            if (c->alive[k] && !live[k]) { c->alive[k] = 0; changed = 1; }
        }
    }

    if (!changed) goto fail;

    // Pass 5: Clean up OpDecorate / OpDecorateId / OpDecorateString / OpGroupDecorate targeting deleted IDs.
    id_alive = calloc(bound, 1);
    if (!id_alive) goto fail;
    for (size_t k = 0; k < nins; k++) {
        if (!c->alive[k]) continue;
        const uint32_t *x = c->buf + c->off[k];
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        if (k < first_fn) {
            if (op == SO_Decorate || op == SO_MemberDecorate || op == SO_GroupDecorate || op == SO_GroupMemberDecorate ||
                op == SO_DecorateId || op == SO_DecorateString || op == SO_MemberDecorateString) continue;
            if ((op == SO_ExtInstImport || op == SO_String || op == SO_DecorationGroup ||
                 (op >= SO_TypeVoid && op <= SO_TypeForwardPointer) || op == 4456u || op == 4472u || op == 5341u || op == 5358u) && len >= 2 && x[1] < bound)
                id_alive[x[1]] = 1;
            else if (len >= 3 && x[2] < bound && op != 10u && op != 14u && op != 15u && op != 16u && op != 17u && op != 331u)
                id_alive[x[2]] = 1;
        } else {
            int cls = so_classify(x, c->glsl_ext);
            if (op == SO_Label && len >= 2 && x[1] < bound) id_alive[x[1]] = 1;
            else if (cls != SO_CLS_NORESULT && len >= 3 && x[2] < bound) id_alive[x[2]] = 1;
            else if (cls == SO_CLS_UNKNOWN && len >= 3 && x[2] < bound) id_alive[x[2]] = 1;
        }
    }
    size_t out_n = 5;
    for (size_t k = 0; k < first_fn; k++) {
        if (!c->alive[k]) continue;
        uint32_t *x = c->buf + c->off[k];
        uint32_t op = x[0] & 0xffffu, len = x[0] >> 16;
        if ((op == SO_Decorate || op == SO_DecorateId || op == SO_DecorateString) && len >= 2 && x[1] < bound && !id_alive[x[1]]) {
            c->alive[k] = 0; continue;
        }
        if (op == SO_GroupDecorate && len >= 2) {
            uint32_t dst = 2;
            for (uint32_t j = 2; j < len; j++) if (x[j] < bound && id_alive[x[j]]) x[dst++] = x[j];
            if (dst == 2) { c->alive[k] = 0; continue; }
            x[0] = (dst << 16) | op; len = dst;
        }
        out_n += len;
    }
    for (size_t k = first_fn; k < nins; k++) if (c->alive[k]) out_n += c->buf[c->off[k]] >> 16;

    out = malloc(out_n * 4);
    if (!out) goto fail;
    memcpy(out, c->buf, 5 * 4);
    size_t pos = 5;
    for (size_t k = 0; k < nins; k++) {
        if (!c->alive[k]) continue;
        const uint32_t *x = c->buf + c->off[k];
        uint32_t len = x[0] >> 16;
        memcpy(out + pos, x, (size_t)len * 4);
        pos += len;
    }
    if (pos == nw && !memcmp(out, w, nw * 4)) { free(out); out = NULL; goto fail; }
    *out_nw = pos;
fail:
    free(c->buf); free(c->off); free(c->alive); free(c->def_ins); free(c->type_of);
    free(c->type_op); free(c->type_a1); free(c->type_a2); free(c->remap); free(c->deco); free(c->pinned);
    free(is_cand); free(escaped); free(blk_stamp); free(cur_val); free(cur_st);
    free(scnt); free(lcnt); free(sblk); free(sidx); free(sval); free(lbl_to_blk);
    free(live); free(wl); free(dce_local); free(st_head); free(st_next); free(id_alive);
    return out;
}
