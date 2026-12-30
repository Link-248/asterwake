// vka_spv_narrow: the game's 16- and 8-bit buffer writes as the chip's own (included by vka_spvpatch.c; DM_VK_NARROW).
// The translator only has 32-bit buffer words, so it writes a half word or byte through a compare-exchange retry loop: read the word with an atomic, insert the bits,
// swap it back with OpAtomicCompareExchange until no other lane raced. Two trips to memory at least, more where lanes write neighbours.
// Handles both:
//   1. StorageBuffer helper functions (void f(address, value)): replaced with a single store through an Aliased 16- or 8-bit view of the same buffer.
//   2. PhysicalStorageBuffer (BDA) raw global store helpers (GlobalToStorage.TryGenerateRawStorageOp): preserves the pool-table lookup and gmem_log writes, and replaces
//      only the 4-block CAS retry loop with a single Aligned 2 / Aligned 1 OpStore to PhysicalStorageBuffer %ushort / %uchar at (hostLow, hostHigh) + (addrLow & 3).
//      Emits the same v2u32 -> Bitcast u64 -> ConvertUToPtr sequence when the source used u64, staying compatible with vka_spv_i64_ptr on devices without shaderInt64.
// Only loops of exactly that form are touched. The game's own unaligned half words cannot occur: its hardware faults on them.
enum { NA_Capability = 17, NA_AtomicIAdd = 234, NA_INotEqual = 171, NA_CapPhysBuf = 5347, NA_NO_BDA = 64 };
typedef struct { const uint32_t *w; uint32_t bound, *at; } na_t;
static uint32_t na_op(const na_t *s, uint32_t id) { return id < s->bound && s->at[id] ? s->w[s->at[id]] & 0xffff : 0; }
static uint32_t na_w(const na_t *s, uint32_t id, int k) { return s->w[s->at[id] + (uint32_t)k]; }
static uint32_t na_bits(const na_t *s, uint32_t id) { while (na_op(s, id) == OpBitcast) id = na_w(s, id, 3); return id; }
static int na_const(const na_t *s, uint32_t id, uint32_t v) { return na_op(s, id) == OpConstant && s->w[s->at[id]] >> 16 == 4 && na_w(s, id, 3) == v; }
static int na_bin(const na_t *s, uint32_t *id, uint32_t op, uint32_t v) {   // *id = x op v: *id becomes x
    uint32_t r = na_bits(s, *id); if (na_op(s, r) != op || !na_const(s, na_bits(s, na_w(s, r, 4)), v)) return 0;
    *id = na_bits(s, na_w(s, r, 3)); return 1;
}
static uint32_t na_chain(const na_t *s, uint32_t id, uint32_t addr) {   // &buffer.words[addr >> 2]: the buffer variable
    if (na_op(s, id) != OpAccessChain && na_op(s, id) != OpInBoundsAccessChain) return 0;
    if (s->w[s->at[id]] >> 16 != 6 || !na_const(s, na_w(s, id, 4), 0) || na_op(s, na_w(s, id, 3)) != OpVariable) return 0;
    uint32_t x = na_w(s, id, 5); return na_bin(s, &x, 194, 2) && x == addr ? na_w(s, id, 3) : 0;
}
// Unwrap PhysicalStorageBuffer %u32 pointer made from CompositeConstruct(%v2u32, lo, hi) via either Bitcast u64 + ConvertUToPtr, or direct Bitcast.
static int na_phys_ptr(const na_t *s, uint32_t id, uint32_t u32, uint32_t *lo, uint32_t *hi, uint32_t *v2ty, uint32_t *u64ty) {
    uint32_t op = na_op(s, id);
    if (op != OpConvertUToPtr && op != OpBitcast) return 0;
    uint32_t pt = na_w(s, id, 1);
    if (na_op(s, pt) != OpTypePointer || na_w(s, pt, 2) != SCPhysicalStorageBuffer || na_w(s, pt, 3) != u32) return 0;
    uint32_t src = na_w(s, id, 3), u64 = 0;
    if (op == OpConvertUToPtr) {
        if (na_op(s, src) != OpBitcast) return 0;
        u64 = na_w(s, src, 1);
        if (na_op(s, u64) != OpTypeInt || na_w(s, u64, 2) != 64) return 0;
        src = na_w(s, src, 3);
    }
    if (na_op(s, src) != OpCompositeConstruct || s->w[s->at[src]] >> 16 != 5) return 0;
    uint32_t vt = na_w(s, src, 1);
    if (na_op(s, vt) != OpTypeVector || na_w(s, vt, 2) != u32 || na_w(s, vt, 3) != 2) return 0;
    *lo = na_w(s, src, 3); *hi = na_w(s, src, 4); *v2ty = vt; *u64ty = u64;
    return 1;
}
static int na_same_src(const na_t *s, uint32_t a, uint32_t b) {
    a = na_bits(s, a); b = na_bits(s, b);
    if (a == b) return 1;
    return na_op(s, a) == OpLoad && na_op(s, b) == OpLoad && na_w(s, a, 3) == na_w(s, b, 3);
}
// Unwrap through bitcasts and single-store temporary Function locals (other than skip_var) written before the load inside [span_s .. span_e]
static uint32_t na_unlocal(const na_t *s, uint32_t id, uint32_t skip_var, size_t span_s, size_t span_e) {
    for (int step = 0; step < 4; step++) {
        id = na_bits(s, id);
        if (na_op(s, id) != OpLoad) break;
        uint32_t v = na_w(s, id, 3);
        if (v == skip_var || na_op(s, v) != OpVariable || na_w(s, v, 3) != 7) break;
        size_t ld_at = s->at[id];
        uint32_t found = 0; int cnt = 0;
        for (size_t j = span_s; j < span_e; j += s->w[j] >> 16) {
            if ((s->w[j] & 0xffff) == OpStore && s->w[j + 1] == v) {
                if (j < ld_at) found = s->w[j + 2];
                cnt++;
            }
        }
        if (cnt != 1 || !found) break;
        id = found;
    }
    return na_bits(s, id);
}
// the SSBO helper that starts at word i: its element size (16, 8) or 0; *var the buffer, *addr / *val its parameters, *end the word after OpFunctionEnd
static int na_helper(const na_t *s, size_t nw, size_t i, uint32_t *var, uint32_t *addr, uint32_t *val, size_t *body, size_t *end) {
    const uint32_t *w = s->w; uint32_t par[2] = {0}, local = 0, rd = 0, xc = 0, ins = 0, ne = 0; int np = 0, loops = 0, stores = 0, ok = 1; size_t j = i;
    *body = 0;
    for (; j < nw; j += w[j] >> 16) {
        const uint32_t *x = w + j;
        switch (x[0] & 0xffff) {
        case OpFunction: break;
        case OpFunctionParameter: if (np < 2) par[np] = x[2]; np++; break;
        case OpLabel: if (!*body) *body = j + 2; break;
        case OpVariable: ok &= !local && x[0] >> 16 == 4; local = x[2]; break;
        case NA_AtomicIAdd: ok &= !rd && na_const(s, na_bits(s, x[6]), 0); rd = x[2]; break;
        case 230: ok &= !xc; xc = x[2]; break;                      // OpAtomicCompareExchange
        case 201: ok &= !ins; ins = x[2]; break;                    // OpBitFieldInsert
        case NA_INotEqual: ok &= !ne; ne = x[2]; break;
        case OpStore: ok &= x[1] == local && (na_bits(s, x[2]) == rd || na_bits(s, x[2]) == xc); stores++; break;
        case OpLoad: ok &= x[3] == local; break;
        case OpLoopMerge: loops++; break;
        case 250: ok &= x[1] == ne; break;                          // OpBranchConditional: again while the word was another one
        case OpAccessChain: case OpInBoundsAccessChain: case OpBitcast: case 194: case 196: case 199: case OpBranch: case OpReturn: case 0: case 8: case 317: break;
        case OpFunctionEnd: j += w[j] >> 16; goto end;
        default: ok = 0;
        }
    }
    return 0;
end:
    *end = j;
    if (!ok || np != 2 || !local || !rd || !xc || !ins || !ne || loops != 1 || stores != 2) return 0;
    uint32_t v = na_chain(s, na_w(s, rd, 3), par[0]), old = na_bits(s, na_w(s, xc, 8)), sh = na_w(s, ins, 5), a = na_bits(s, na_w(s, ne, 3)), b = na_bits(s, na_w(s, ne, 4));
    if (!v || na_chain(s, na_w(s, xc, 3), par[0]) != v || na_bits(s, na_w(s, xc, 7)) != ins || na_op(s, old) != OpLoad || na_bits(s, na_w(s, ins, 3)) != old || na_bits(s, na_w(s, ins, 4)) != par[1]) return 0;
    if (!((a == xc && b == old) || (a == old && b == xc)) || !na_bin(s, &sh, 196, 3) || !na_bin(s, &sh, 199, 3) || sh != par[0]) return 0;
    *var = v; *addr = par[0]; *val = par[1];
    return na_const(s, na_w(s, ins, 6), 16) ? 16 : na_const(s, na_w(s, ins, 6), 8) ? 8 : 0;
}
typedef struct {
    size_t start, end;                                             // span [OpAtomicIAdd .. word after OpBranchConditional]
    uint32_t lo, hi, v2ty, u64ty, boolty, exit_lbl;
    uint32_t addr, val, addr_ptr, val_ptr, addr_ldty, val_ldty;    // direct SSA id (defined before start) OR Function ptr to reload at start
    int bits;
} na_bda;
// Match a BDA narrow-store CAS loop inside function [fn_s .. fn_e). Returns 16, 8, or 0.
static int na_bda_match(const na_t *s, size_t fn_s, size_t fn_e, uint32_t u32, na_bda *out) {
    const uint32_t *w = s->w;
    size_t rd_i = 0, br1_i = 0, hdr_i = 0, lm_i = 0, body_i = 0, xc_i = 0, cont_i = 0, bc_i = 0;
    uint32_t rd = 0, xc = 0, ins = 0, ne = 0, hdr_lbl = 0, exit_lbl = 0, cont_lbl = 0;
    int n_cas = 0;
    for (size_t j = fn_s; j < fn_e; j += w[j] >> 16) {
        if ((w[j] & 0xffff) == 230) { xc_i = j; xc = w[j + 2]; n_cas++; }
    }
    if (n_cas != 1 || !xc) return 0;
    uint32_t lo2 = 0, hi2 = 0, v2ty = 0, u64ty = 0;
    if (!na_phys_ptr(s, w[xc_i + 3], u32, &lo2, &hi2, &v2ty, &u64ty) || !u64ty) return 0;
    // Locate the OpAtomicIAdd seeding this loop (last OpAtomicIAdd before xc_i in the function)
    for (size_t j = fn_s; j < xc_i; j += w[j] >> 16) {
        uint32_t op = w[j] & 0xffff;
        if (op == NA_AtomicIAdd) { rd_i = j; rd = w[j + 2]; }
    }
    if (!rd_i || !na_const(s, na_bits(s, w[rd_i + 6]), 0)) return 0;
    uint32_t lo1 = 0, hi1 = 0, v2ty1 = 0, u64ty1 = 0;
    if (!na_phys_ptr(s, w[rd_i + 3], u32, &lo1, &hi1, &v2ty1, &u64ty1) || !u64ty1) return 0;
    if (v2ty1 != v2ty || !na_same_src(s, lo1, lo2) || !na_same_src(s, hi1, hi2)) return 0;
    // Walk exact 4-block structure from rd_i: seed -> hdr (OpLoopMerge) -> body (xc) -> cont (OpBranchConditional)
    uint32_t local = 0, locals[4] = {0}; int nloc = 0;
    int stage = 0;   // 0: seed after rd_i, 1: hdr, 2: body, 3: cont
    for (size_t j = rd_i; j < fn_e; j += w[j] >> 16) {
        const uint32_t *x = w + j; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == 0 || op == 8 || op == 317) continue;
        if (stage == 0) {
            if (j == rd_i) continue;
            if (op == OpBranch && len == 2) { br1_i = j; hdr_lbl = x[1]; stage = 1; continue; }
            if (op == OpStore && len == 3 && na_op(s, x[1]) == OpVariable && na_w(s, x[1], 3) == 7) {
                int seen = 0; for (int q = 0; q < nloc; q++) seen |= locals[q] == x[1];
                if (!seen) { if (nloc >= 4) return 0; locals[nloc++] = x[1]; }
                local = x[1]; continue;
            }
            if (op == OpLoad && len == 4 && na_op(s, x[3]) == OpVariable && na_w(s, x[3], 3) == 7) continue;
            if (op == OpBitcast) continue;
            return 0;
        } else if (stage == 1) {
            if (!hdr_i) { if (op != OpLabel || x[1] != hdr_lbl) return 0; hdr_i = j; continue; }
            if (!lm_i) { if (op != 246 || len < 4) return 0; lm_i = j; exit_lbl = x[1]; cont_lbl = x[2]; continue; }
            if (op == OpBranch && len == 2) { stage = 2; continue; }
            return 0;
        } else if (stage == 2) {
            if (!body_i) { if (op != OpLabel) return 0; body_i = j; continue; }
            if (op == OpBranch && len == 2 && x[1] == cont_lbl) { stage = 3; continue; }
            if (op == OpStore && len == 3 && na_op(s, x[1]) == OpVariable && na_w(s, x[1], 3) == 7) {
                int seen = 0; for (int q = 0; q < nloc; q++) seen |= locals[q] == x[1];
                if (!seen) { if (nloc >= 4) return 0; locals[nloc++] = x[1]; }
                continue;
            }
            if (op == OpLoad && len == 4 && (na_op(s, x[3]) == OpVariable || na_op(s, x[3]) == OpFunctionParameter)) continue;
            if (op == 201 && !ins) { ins = x[2]; continue; }
            if (op == 230 && j == xc_i) continue;
            if (op == OpBitcast || op == OpCompositeConstruct || op == OpConvertUToPtr || op == 196 || op == 199) continue;
            return 0;
        } else {
            if (!cont_i) { if (op != OpLabel || x[1] != cont_lbl) return 0; cont_i = j; continue; }
            if (op == OpLoad && len == 4 && na_op(s, x[3]) == OpVariable && na_w(s, x[3], 3) == 7) continue;
            if (op == OpBitcast) continue;
            if (op == NA_INotEqual && !ne) { ne = x[2]; continue; }
            if (op == 250 && len >= 4 && x[1] == ne && x[2] == hdr_lbl && x[3] == exit_lbl) { bc_i = j + len; break; }
            return 0;
        }
    }
    if (!br1_i || !lm_i || !body_i || !cont_i || !bc_i || !local || !ins || !ne) return 0;
    // Verify seed stored rd into local, body loaded old from local, inserted (addr & 3) << 3 width 8|16, and compared xc != old
    uint32_t seed_v = 0;
    for (size_t j = rd_i; j < br1_i; j += w[j] >> 16)
        if ((w[j] & 0xffff) == OpStore && w[j + 1] == local) seed_v = w[j + 2];
    if (!seed_v || na_unlocal(s, seed_v, local, rd_i, br1_i) != rd) return 0;
    uint32_t old = na_unlocal(s, w[xc_i + 8], local, body_i, cont_i);
    if (na_op(s, old) != OpLoad || na_w(s, old, 3) != local) return 0;
    if (na_bits(s, w[xc_i + 7]) != ins) return 0;
    if (na_unlocal(s, na_w(s, ins, 3), local, body_i, cont_i) != old) return 0;
    int bits = na_const(s, na_w(s, ins, 6), 16) ? 16 : na_const(s, na_w(s, ins, 6), 8) ? 8 : 0;
    if (!bits) return 0;
    uint32_t sh = na_w(s, ins, 5);
    if (!na_bin(s, &sh, 196, 3) || !na_bin(s, &sh, 199, 3)) return 0;
    uint32_t val = na_bits(s, na_w(s, ins, 4));
    // Verify loop exit condition compares xc != old
    uint32_t ca = na_unlocal(s, na_w(s, ne, 3), local, body_i, bc_i), cb = na_unlocal(s, na_w(s, ne, 4), local, body_i, bc_i);
    if (!((ca == xc && cb == old) || (ca == old && cb == xc))) return 0;
    // Verify body stores xc back to local
    uint32_t back_v = 0;
    for (size_t j = body_i; j < cont_i; j += w[j] >> 16)
        if ((w[j] & 0xffff) == OpStore && w[j + 1] == local) back_v = w[j + 2];
    if (!back_v || na_unlocal(s, back_v, local, body_i, cont_i) != xc) return 0;
    // Ensure addr and val are available at rd_i (either defined before rd_i, or OpLoad of a parameter/local not written in [rd_i..bc_i))
    uint32_t addr_ptr = 0, val_ptr = 0, addr_ldty = 0, val_ldty = 0;
    if (s->at[sh] >= rd_i) {
        if (na_op(s, sh) != OpLoad) return 0;
        addr_ptr = na_w(s, sh, 3); addr_ldty = na_w(s, sh, 1);
        for (int q = 0; q < nloc; q++) if (locals[q] == addr_ptr) return 0;
    }
    if (s->at[val] >= rd_i) {
        if (na_op(s, val) != OpLoad) return 0;
        val_ptr = na_w(s, val, 3); val_ldty = na_w(s, val, 1);
        for (int q = 0; q < nloc; q++) if (locals[q] == val_ptr) return 0;
    }
    // Verify nothing outside [rd_i .. bc_i) references any ID defined inside [rd_i .. bc_i) or any local written inside [rd_i .. bc_i)
    for (size_t j = fn_s; j < fn_e; j += w[j] >> 16) {
        if (j >= rd_i && j < bc_i) continue;
        const uint32_t *x = w + j; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == OpVariable) continue;
        for (uint32_t k = 1; k < len; k++) {
            uint32_t id = x[k];
            if (id >= s->bound) continue;
            if (s->at[id] >= rd_i && s->at[id] < bc_i) return 0;
            for (int q = 0; q < nloc; q++) if (locals[q] == id) return 0;
        }
    }
    *out = (na_bda){
        .start = rd_i, .end = bc_i, .lo = lo1, .hi = hi1, .v2ty = v2ty, .u64ty = u64ty1,
        .boolty = na_w(s, ne, 1), .exit_lbl = exit_lbl,
        .addr = sh, .val = val, .addr_ptr = addr_ptr, .val_ptr = val_ptr,
        .addr_ldty = addr_ldty, .val_ldty = val_ldty, .bits = bits,
    };
    return bits;
}
uint32_t *vka_spv_narrow(const uint32_t *w, size_t nw, int sizes, size_t *out_nw, int *sites) {   // sizes: 16 | 8, what the device can store (optional bit 64 = disable BDA)
    enum { NH = 32, NB = 32 };
    struct { size_t body, end; uint32_t var, addr, val, view, ptr, elem; int bits; } h[NH]; int nh = 0;
    na_bda bda[NB]; int nbda = 0;
    *out_nw = 0; *sites = 0; if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return NULL;
    na_t S = {.w = w, .bound = w[3]}, *s = &S; vec_t o = {0}; uint32_t nb = w[3], u32 = 0, tvoid = 0, elem[2] = {0}, bst[2] = {0}, bpst[2] = {0}, bpel[2] = {0};
    int bad = 0, need[2] = {0}, need_bda[2] = {0}, cap[2] = {0}, cap_bda = 0, ext[2] = {0}, done = 0; size_t first = nw, deco = 0, types = 0, iface = 0;
    int cas = 0; for (size_t i = 5; i < nw; i += w[i] >> 16) { if (!(w[i] >> 16) || i + (w[i] >> 16) > nw) return NULL; cas |= (w[i] & 0xffff) == 230; }
    if (!cas) return NULL;   // (nearly every module)
    if (!(s->at = calloc(s->bound + 1, 4))) return NULL;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, r = 0;
        if (op == OpFunction && first == nw) first = i;
        if (op == OpDecorate && !deco) deco = i;
        if (!types && op >= OpTypeVoid && op <= OpTypeForwardPointer) types = i;
        if (op == OpEntryPoint) iface = i;
        if (op == NA_Capability) { cap[0] |= w[i + 1] == 4433; cap[1] |= w[i + 1] == 4448; cap_bda |= w[i + 1] == NA_CapPhysBuf; }
        if (op == 10) { ext[0] |= !strcmp((const char *)(w + i + 1), "SPV_KHR_16bit_storage"); ext[1] |= !strcmp((const char *)(w + i + 1), "SPV_KHR_8bit_storage"); }
        if (op >= OpTypeVoid && op <= OpTypeForwardPointer && len >= 2) r = w[i + 1];
        else if (op != OpLabel && !no_result(op) && len >= 3) r = w[i + 2];
        if (r && r < s->bound) s->at[r] = (uint32_t)i;
        if (op == OpTypeVoid) tvoid = w[i + 1];
        if (op == OpTypeInt && w[i + 2] == 32 && !w[i + 3]) u32 = w[i + 1];
        if (op == OpTypeInt && !w[i + 3] && (w[i + 2] == 16 || w[i + 2] == 8)) elem[w[i + 2] == 8] = w[i + 1];
    }
    if (!u32 || !types) goto out;
    int allow_bda = cap_bda && !(sizes & NA_NO_BDA);
    for (size_t i = first; i < nw;) {
        if ((w[i] & 0xffff) != OpFunction) { i += w[i] >> 16; continue; }
        size_t e = 0;
        int ssbo_bits = (nh < NH && deco && iface && w[i + 1] == tvoid) ? na_helper(s, nw, i, &h[nh].var, &h[nh].addr, &h[nh].val, &h[nh].body, &e) : 0;
        if (!e) {
            e = i; while (e < nw) { uint32_t op = w[e] & 0xffff, l = w[e] >> 16; e += l; if (op == OpFunctionEnd) break; }
        }
        if (ssbo_bits & sizes) {
            h[nh].bits = ssbo_bits; h[nh].end = e;
            need[ssbo_bits == 8] = 1; nh++;
        } else if (allow_bda && nbda < NB) {
            na_bda cand;
            int bbits = na_bda_match(s, i, e, u32, &cand);
            if (bbits & sizes) {
                bda[nbda++] = cand;
                need[bbits == 8] = 1;
                need_bda[bbits == 8] = 1;
            }
        }
        i = e;
    }
    for (int k = 0; k < nh; k++) {   // the buffer is a struct of one array of words, and has a place of its own
        uint32_t pt = na_w(s, h[k].var, 1), st = na_op(s, pt) == OpTypePointer ? na_w(s, pt, 3) : 0, ar = na_op(s, st) == OpTypeStruct && na_w(s, st, 0) >> 16 == 3 ? na_w(s, st, 2) : 0;
        if (na_op(s, ar) != OpTypeRuntimeArray || na_w(s, ar, 2) != u32 || s->w[s->at[h[k].var]] >> 16 != 4) goto out;
    }
    if (!nh && !nbda) goto out;
#define NE(...) do { const uint32_t x_[] = {__VA_ARGS__}; bad |= !put_n(&o, x_, sizeof x_ / 4); } while (0)
    uint32_t one = 0, three = 0, zero = nb++; int late = (w[1] >> 8) >= 0x104;   // from SPIR-V 1.4 on the entry point names every global
    size_t deco_at = deco ? deco : types;
    for (int k = 0; k < nh; k++) { h[k].view = 0; for (int p = 0; p < k; p++) if (h[p].var == h[k].var && h[p].bits == h[k].bits) h[k].view = h[p].view, h[k].ptr = h[p].ptr; if (!h[k].view) h[k].view = nb++, h[k].ptr = 0; }
    for (int q = 0; q < 2; q++) if (need[q] && !elem[q]) elem[q] = nb++, need[q] = 2;   // 2: the type is new too
    for (int q = 0; q < 2; q++) if (need_bda[q]) { bst[q] = nb++; bpst[q] = nb++; bpel[q] = nb++; }
    if (need[0] || nbda) one = nb++;
    if (nbda) three = nb++;
    bad |= !put_n(&o, w, 5);
    for (size_t i = 5; i < nw && !bad; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (i == 5) { if (need[0] && !cap[0]) NE(2u << 16 | NA_Capability, 4433); if (need[1] && !cap[1]) NE(2u << 16 | NA_Capability, 4448); }   // StorageBuffer16BitAccess, StorageBuffer8BitAccess
        if (op != NA_Capability && !done) {   // the extensions, right behind the capabilities
            done = 1; uint32_t e16[7] = {7u << 16 | 10}, e8[7] = {7u << 16 | 10}; memcpy(e16 + 1, "SPV_KHR_16bit_storage", 22); memcpy(e8 + 1, "SPV_KHR_8bit_storage", 21);
            if (need[0] && !ext[0]) bad |= !put_n(&o, e16, 7);
            if (need[1] && !ext[1]) bad |= !put_n(&o, e8, 7);
        }
        if (nh && i == iface && late) {
            uint32_t extra = 0; for (int k = 0; k < nh; k++) { int again = 0; for (int p = 0; p < k; p++) again |= h[p].view == h[k].view; extra += !again; }
            NE((len + extra) << 16 | OpEntryPoint); bad |= !put_n(&o, x + 1, len - 1);
            for (int k = 0; k < nh; k++) { int again = 0; for (int p = 0; p < k; p++) again |= h[p].view == h[k].view; if (!again) NE(h[k].view); }
            continue;
        }
        if (i == deco_at) {
            for (int q = 0; q < 2; q++) if (need_bda[q]) {   // Block-decorated single-member PhysicalStorageBuffer structs (SPV_KHR_16bit/8bit_storage)
                NE(3u << 16 | OpDecorate, bst[q], 2u);            // Block
                NE(5u << 16 | 72u, bst[q], 0u, 35u, 0u);          // OpMemberDecorate: Offset 0
            }
            if (nh) for (int k = 0; k < nh; k++) {   // the views' decorations: the buffer's own, and Aliased on both
                int seen = 0, again = 0; for (int p = 0; p < k; p++) seen |= h[p].view == h[k].view, again |= h[p].var == h[k].var;
                if (seen) continue;
                for (size_t j = deco; j < first; j += w[j] >> 16) if ((w[j] & 0xffff) == OpDecorate && w[j + 1] == h[k].var && w[j + 2] != 20 && w[j + 2] != 19) { NE(w[j], h[k].view); bad |= !put_n(&o, w + j + 2, (w[j] >> 16) - 2); }
                NE(3u << 16 | OpDecorate, h[k].view, 20); if (!again) NE(3u << 16 | OpDecorate, h[k].var, 20);
                uint32_t arr = nb; nb += 2; h[k].ptr = nb++; h[k].elem = arr;   // the array, its struct, the pointer to an element, the pointer to the struct: arr to arr + 3
                nb++;
                NE(4u << 16 | OpDecorate, arr, 6, (uint32_t)h[k].bits / 8);   // ArrayStride
                uint32_t st = na_w(s, na_w(s, h[k].var, 1), 3);
                for (size_t j = deco; j < first; j += w[j] >> 16) if ((w[j] & 0xffff) == OpDecorate && w[j + 1] == st) { NE(w[j], arr + 1); bad |= !put_n(&o, w + j + 2, (w[j] >> 16) - 2); }
                NE(5u << 16 | 72, arr + 1, 0, 35, 0);   // OpMemberDecorate: Offset 0
                for (int p = k + 1; p < nh; p++) if (h[p].view == h[k].view) h[p].ptr = h[k].ptr, h[p].elem = 0;
            }
        }
        if (nh && op == OpDecorate && len == 3 && (x[2] == 20 || x[2] == 19)) { int k = 0; while (k < nh && h[k].var != x[1]) k++; if (k < nh) continue; }   // Aliased is there already; Restrict would be wrong now
        if (i == first) {
            for (int q = 0; q < 2; q++) if (need[q] == 2) NE(4u << 16 | OpTypeInt, elem[q], q ? 8u : 16u, 0);
            for (int q = 0; q < 2; q++) if (need_bda[q]) {
                NE(3u << 16 | OpTypeStruct, bst[q], elem[q]);
                NE(4u << 16 | OpTypePointer, bpst[q], SCPhysicalStorageBuffer, bst[q]);
                NE(4u << 16 | OpTypePointer, bpel[q], SCPhysicalStorageBuffer, elem[q]);
            }
            NE(4u << 16 | OpConstant, u32, zero, 0);
            if (need[0] || nbda) NE(4u << 16 | OpConstant, u32, one, 1);
            if (nbda) NE(4u << 16 | OpConstant, u32, three, 3);
            for (int k = 0; k < nh; k++) {
                int seen = 0; for (int p = 0; p < k; p++) seen |= h[p].view == h[k].view;
                if (seen) continue;
                uint32_t arr = h[k].elem, sc = na_w(s, na_w(s, h[k].var, 1), 2), el = elem[h[k].bits == 8];
                NE(3u << 16 | OpTypeRuntimeArray, arr, el); NE(3u << 16 | OpTypeStruct, arr + 1, arr); NE(4u << 16 | OpTypePointer, arr + 2, sc, el); NE(4u << 16 | OpTypePointer, arr + 3, sc, arr + 1);
                NE(4u << 16 | OpVariable, arr + 3, h[k].view, sc);
            }
        }
        int k = 0; while (k < nh && h[k].body != i) k++;
        if (k < nh) {   // the SSBO helper's body: one store
            uint32_t a = nb++, c, p, v = nb++, vu = nb++; NE(4u << 16 | OpBitcast, u32, a, h[k].addr);
            if (h[k].bits == 16) { c = nb++; NE(5u << 16 | 194, u32, c, a, one); a = c; }   // OpShiftRightLogical
            p = nb++; NE(4u << 16 | OpBitcast, u32, vu, h[k].val); NE(4u << 16 | 113, elem[h[k].bits == 8], v, vu);   // OpUConvert
            NE(6u << 16 | OpAccessChain, h[k].ptr, p, h[k].view, zero, a); NE(3u << 16 | OpStore, p, v); NE(1u << 16 | OpReturn); NE(1u << 16 | OpFunctionEnd);
            i = h[k].end; if (i >= nw) break;
            x = w + i;
            if (!put_n(&o, x, x[0] >> 16)) bad = 1;   // the next function's OpFunction
            continue;
        }
        int bk = 0; while (bk < nbda && bda[bk].start != i) bk++;
        if (bk < nbda) {   // replace BDA CAS retry loop with direct Aligned 1/2 PhysicalStorageBuffer OpStore at (lo, hi) + (addr & 3)
            const na_bda *b = &bda[bk];
            int q = b->bits == 8;
            uint32_t av = b->addr, vv = b->val;
            if (b->addr_ptr) { av = nb++; NE(4u << 16 | OpLoad, b->addr_ldty, av, b->addr_ptr); }
            if (b->val_ptr) { vv = nb++; NE(4u << 16 | OpLoad, b->val_ldty, vv, b->val_ptr); }
            uint32_t au = nb++, bo = nb++, blo = nb++, cry = nb++, cryu = nb++, bhi = nb++, bv2 = nb++, b64 = nb++, bstp = nb++, bptr = nb++, vu = nb++, vel = nb++;
            NE(4u << 16 | OpBitcast, u32, au, av);
            NE(5u << 16 | 199u, u32, bo, au, three);                   // byteOff = addrLow & 3
            NE(5u << 16 | OpIAdd, u32, blo, b->lo, bo);                // byteLo = hostLow + byteOff
            NE(5u << 16 | 176u, b->boolty, cry, blo, b->lo);           // OpULessThan: carry
            NE(6u << 16 | OpSelect, u32, cryu, cry, one, zero);
            NE(5u << 16 | OpIAdd, u32, bhi, b->hi, cryu);              // byteHi = hostHigh + carry
            NE(5u << 16 | OpCompositeConstruct, b->v2ty, bv2, blo, bhi);
            NE(4u << 16 | OpBitcast, b->u64ty, b64, bv2);
            NE(4u << 16 | OpConvertUToPtr, bpst[q], bstp, b64);
            NE(5u << 16 | OpAccessChain, bpel[q], bptr, bstp, zero);
            NE(4u << 16 | OpBitcast, u32, vu, vv);
            NE(4u << 16 | 113u, elem[q], vel, vu);                     // OpUConvert
            NE(5u << 16 | OpStore, bptr, vel, 2u, (uint32_t)(b->bits / 8));   // Aligned 2 (16-bit) or 1 (8-bit)
            NE(2u << 16 | OpBranch, b->exit_lbl);
            i = b->end; if (i >= nw) break;
            x = w + i;
            if (!put_n(&o, x, x[0] >> 16)) bad = 1;                    // the %L_exit OpLabel
            continue;
        }
        bad |= !put_n(&o, x, len);
    }
#undef NE
    if (!bad) { o.w[3] = nb; *out_nw = o.n; *sites = nh + nbda; }
out:
    free(s->at); if (!*out_nw) { free(o.w); return NULL; } return o.w;
}
