// A task or mesh workgroup on a chip with fewer than 32 lanes (Mali has 16, SwiftShader 4). A Maxwell or Ampere mesh workgroup is one warp of 32: its
// lane number is the vertex it writes, and its ballots and shuffles number the survivors across the workgroup. One-invocation subgroups (single_lane) make every lane lane 0,
// so all 32 write vertex 0 and the rest stay as they were. Here the lane number is LocalInvocationIndex, and what the lanes tell each other goes through workgroup memory:
//   ballot(p)      every lane ors its bit into a word of its own (zeroed at the function's start, a barrier), a barrier, the word
//   shuffle(v, l)  every lane stores v into its slot of an array, a barrier, the slot of lane l & 31. Shuffles of one value share its array
//   reduce(v)      like a ballot, with the reduction's own atomic and its neutral value
// A barrier has to be reached by every invocation, so each operation has to stand outside selections and loops and after no return, in a function that runs once. Where one does
// not, vka_spv_flat (vka_spv_flat.c) first makes every lane walk past all of them; loops[]: the merges of the loops they then go round together. (A construct's merge block is taken to
// come after its other blocks, as the translator writes them and vka_memu_pair_ok takes them too)
#include "vka_memu_spv_parts.h"
enum { LN_MOST = 64, LN_LOOPS = 16 };
uint32_t ln_atomic(uint32_t op, uint32_t *none) {   // a reduction's atomic operation (0: not one of these)
    *none = op == 353 ? 0x7fffffffu : op == 354 || op == 359 ? ~0u : op == 356 ? 0x80000000u : 0;
    switch (op) { case 339: case 360: return 241; case 349: return 234; case 353: return 236; case 354: return 237; case 356: return 238; case 357: return 239; case 359: return 240; case 361: return 242; default: return 0; }
}
static uint32_t *lanes32(const uint32_t *w, size_t n, uint32_t shared_max, const uint32_t *loops, int nloops, size_t *on, char *err, size_t errn) {
    mod_t m; bld_t B; memset(&B, 0, sizeof B); sb_t O = {0}; uint32_t *ret = NULL, *lt = NULL; *on = 0;
    if (!mod_read(&m, w, n, err, errn)) { mod_free(&m); return NULL; }
    B.m = &m; B.next = m.bound; bld_base_types(&B);
    uint32_t lane = 0, mask = 0, lid = 0, shared = 0, vars[LN_MOST], val[LN_MOST], word[LN_MOST], none, nv = 0, nb = 0, ns = 0;
    lt = calloc(m.bound, 4); if (!lt) FAIL("out of memory");   // per id: a pointer into SubgroupLtMask, its component + 1
    if (m.local[0] * m.local[1] * m.local[2] != LN_LANES) FAIL("not 32 invocations");
    for (uint32_t i = 0; i < m.bound; i++) {
        int b = m.bi[i];
        if (b == 41) lane = i; else if (b == 4420) mask = i; else if (b == BILocalInvocationIndex) lid = i;
        else if (b == 36 || (b >= 38 && b <= 40) || (b >= 4416 && b < 4420)) FAIL("built-in %d of the subgroup", b);
        if (m.def[i] && (w[m.def[i]] & 0xffff) == OpVariable && w[m.def[i] + 3] == SCWorkgroup) {
            uint32_t y = pair_bytes(&m, ptr_pointee(&m, m.rtype[i], NULL), 0); if (!y) FAIL("workgroup memory of a form not read here");
            shared += y;
        }
    }
    if (!lid || ptr_pointee(&m, m.rtype[lid], NULL) != B.t_u32) FAIL("no LocalInvocationIndex");
    if (lane && ptr_pointee(&m, m.rtype[lane], NULL) != B.t_u32) FAIL("a signed lane number");
    if (mask) { uint32_t t = ptr_pointee(&m, m.rtype[mask], NULL); if (T_op(&m, t) != OpTypeVector || T_w(&m, t)[2] != B.t_u32) FAIL("a signed lane mask"); }
    for (size_t i = 5; i < m.first_fn; i += w[i] >> 16) if ((w[i] & 0xffff) == OpMemoryModel && w[i + 2] == 3) FAIL("the Vulkan memory model");   // (plain loads and stores are private there)
    // Where the operations stand: one function, the entry point or called once by it
    uint32_t fn = 0, home = 0, stk[64], depth = 0, left = 0, calls = 0, good = 0, turn = 0;
    for (size_t i = m.first_fn; i < n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        int sub = (op >= 333 && op <= 366) || (op >= 4421 && op <= 4432), uses = sub;
        if (op == OpFunction) { fn = x[2]; depth = left = 0; }
        else if (op == OpSelectionMerge || op == OpLoopMerge) { int all = 0; for (int k = 0; k < nloops; k++) all |= loops[k] == x[1]; if (!all) { if (depth == 64) FAIL("constructs too deep"); stk[depth++] = x[1]; } }
        else if (op == OpLabel) { while (depth && stk[depth - 1] == x[1]) depth--; }
        else if (op == OpReturn || op == OpReturnValue || op == OpKill || op == OpTerminateInvocation) left = 1;
        if (sub) {
            if (op != 345 && (!ln_atomic(op, &none) || (op != 339 && (len != 6 || x[4] || (scalar_kind(&m, x[1]) != 'u' && scalar_kind(&m, x[1]) != 'i'))))) FAIL("subgroup operation %u", op);
            if (depth || left) FAIL("a subgroup operation some lanes may miss");
            if (op != 345) { if (nb + ns >= LN_MOST) FAIL("too many subgroup operations"); word[nb++] = none; }
            else {
                int k = scalar_kind(&m, x[1]); if (!k || k == 'b') FAIL("a shuffle of another type than a 32-bit number");
                uint32_t s = 0; while (s < ns && val[s] != x[4]) s++;
                if (s == ns) { if (nb + ns >= LN_MOST) FAIL("too many subgroup operations"); val[ns++] = x[4]; }
            }
        }
        if (mask && (op == OpAccessChain || op == OpInBoundsAccessChain) && x[3] == mask) {
            if (len != 5 || x[4] >= m.bound || !m.isc[x[4]] || m.cval[x[4]] > 3) FAIL("SubgroupLtMask read in another way");
            lt[x[2]] = m.cval[x[4]] + 1; uses = 1;
        } else if (mask && op == OpLoad && x[3] == mask) uses = 1;
        if (uses) { if (home && home != fn) FAIL("subgroup operations in two functions"); home = fn; }
    }
    if (home && home != m.entry) {
        fn = depth = left = 0;
        for (size_t i = m.first_fn; i < n; i += w[i] >> 16) {
            const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
            if (op == OpFunction) { fn = x[2]; depth = left = 0; }
            else if (op == OpSelectionMerge || op == OpLoopMerge) { if (depth == 64) FAIL("constructs too deep"); stk[depth++] = x[1]; }
            else if (op == OpLabel) { while (depth && stk[depth - 1] == x[1]) depth--; }
            else if (op == OpReturn || op == OpKill || op == OpTerminateInvocation) left = 1;
            else if (op == OpFunctionCall && x[3] == home) { calls++; good += fn == m.entry && !depth && !left; }
        }
        if (calls != 1 || good != 1) FAIL("subgroup operations in a function that may not run once");
    }
    if (shared + 4 * nb + 4 * LN_LANES * ns > shared_max) FAIL("too much workgroup memory");
    uint32_t c0 = cu(&B, 0), c1 = cu(&B, 1), c31 = cu(&B, LN_LANES - 1), wg = cu(&B, 2), sem = cu(&B, 0x108), relaxed = c0;   // (Workgroup scope; AcquireRelease | WorkgroupMemory)
    uint32_t p_u = ptr(&B, SCWorkgroup, B.t_u32), arr = 0, v4 = ty(&B, OpTypeVector, B.t_u32, 4, 0, 2);
    if (ns) { arr = B.next++; INS(&B.T, OpTypeArray, arr, B.t_u32, cu(&B, LN_LANES)); arr = ptr(&B, SCWorkgroup, arr); }
    for (nv = 0; nv < nb + ns; nv++) vars[nv] = gvar(&B, nv < nb ? p_u : arr, SCWorkgroup);
    size_t tpos = 0; uint32_t me = 0, ltv = 0, b = 0, s = 0; int started = 0; fn_t f = {&B, &O}; fn = 0;
    #define BARRIER() INS(&O, OpControlBarrier, wg, wg, sem)
    sb_raw(&O, w, 5);
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (i == m.first_fn) tpos = O.n;
        if (i == m.ep && w[1] >= 0x10400) { sb_put(&O, (len + nv) << 16 | op); sb_raw(&O, x + 1, len - 1); sb_raw(&O, vars, nv); continue; }   // (from SPIR-V 1.4 the interface lists every variable)
        if (i < m.first_fn) { sb_raw(&O, x, len); continue; }
        if (op == OpFunction) fn = x[2];
        if (fn == home && !started && op != OpFunction && op != OpFunctionParameter && op != OpLabel && op != OpVariable && op != OpLine && op != OpNoLine) {
            started = 1; me = ld(&f, B.t_u32, lid);
            uint32_t bit = op2(&f, OpShiftLeftLogical, B.t_u32, c1, me), below = op2(&f, OpISub, B.t_u32, bit, c1);
            ltv = B.next++; INS(&O, OpCompositeConstruct, v4, ltv, below, c0, c0, c0);
            for (uint32_t k = 0; k < nb; k++) INS(&O, OpAtomicStore, vars[k], wg, relaxed, cu(&B, word[k]));
            if (nb) BARRIER();
        }
        if (op == OpLoad && lane && x[3] == lane) { INS(&O, OpLoad, x[1], x[2], lid); continue; }
        if (op == OpLoad && mask && x[3] == mask) { INS(&O, 83, x[1], x[2], ltv); continue; }   // OpCopyObject
        if (op == OpLoad && x[3] < m.bound && lt[x[3]]) { INS(&O, OpCompositeExtract, x[1], x[2], ltv, lt[x[3]] - 1); continue; }
        if ((op == OpLoopMerge || op == OpLabel) && nloops) for (int k = 0; k < nloops; k++) if (loops[k] == x[1]) turn += op == OpLoopMerge ? 1 : -1;
        if (op != 345 && !ln_atomic(op, &none)) {
            for (uint32_t k = 1; k < len && (op == OpFunctionCall || op == OpPhi || op == OpSelect || op == OpCopyMemory || op == OpCopyMemorySized || op == OpPtrAccessChain || op == OpReturnValue || op == OpBitcast || op == 83 || op == 70
                                               || ((op == OpAccessChain || op == OpInBoundsAccessChain) && !lt[x[2]])); k++)
                if (x[k] < m.bound && ((lane && x[k] == lane) || (mask && x[k] == mask) || lt[x[k]])) FAIL("a subgroup built-in used by instruction %u", op);
            sb_raw(&O, x, len); continue;
        }
        if (turn) BARRIER();   // in a loop: the last turn's reads come first
        if (op != 345) {
            if (turn) { INS(&O, OpAtomicStore, vars[b], wg, relaxed, cu(&B, none)); BARRIER(); }
            uint32_t mine = op == 339 ? sel(&f, B.t_u32, x[4], op2(&f, OpShiftLeftLogical, B.t_u32, c1, me), c0) : x[1] == B.t_u32 ? x[5] : op1(&f, OpBitcast, B.t_u32, x[5]), old = B.next++;
            INS(&O, ln_atomic(op, &none), B.t_u32, old, vars[b], wg, relaxed, mine); BARRIER();
            uint32_t all = ld(&f, B.t_u32, vars[b++]);
            if (op == 339) INS(&O, OpCompositeConstruct, x[1], x[2], all, c0, c0, c0); else INS(&O, x[1] == B.t_u32 ? 83 : OpBitcast, x[1], x[2], all);
            continue;
        }
        uint32_t at = 0; while (at < s && val[at] != x[4]) at++;
        if (at == s) {
            s++; uint32_t v = x[1] == B.t_u32 ? x[4] : op1(&f, OpBitcast, B.t_u32, x[4]);
            INS(&O, OpStore, chain1(&f, p_u, vars[nb + at], me), v); BARRIER();
        }
        uint32_t from = op2(&f, OpBitwiseAnd, B.t_u32, x[5], c31), q = chain1(&f, p_u, vars[nb + at], from);
        if (x[1] == B.t_u32) INS(&O, OpLoad, x[1], x[2], q); else { uint32_t v = ld(&f, B.t_u32, q); INS(&O, OpBitcast, x[1], x[2], v); }
    }
    #undef BARRIER
    if (B.T.oom || O.oom) FAIL("out of memory");
    ret = malloc((O.n + B.T.n) * 4); if (!ret) FAIL("out of memory");
    memcpy(ret, O.w, tpos * 4); memcpy(ret + tpos, B.T.w, B.T.n * 4); memcpy(ret + tpos + B.T.n, O.w + tpos, (O.n - tpos) * 4);
    ret[3] = B.next; *on = O.n + B.T.n;
fail:
    free(O.w); free(B.T.w); free(lt); mod_free(&m);
    return ret;
}

uint32_t *vka_spv_lanes32(const uint32_t *w, size_t n, uint32_t shared_max, size_t *on, char *err, size_t errn) {
    // Keep the task and mesh modules byte for byte. Their one warp has its own storage layout and loop vote.
    for (size_t i = 5; i < n && w[i] >> 16 && i + (w[i] >> 16) <= n; i += w[i] >> 16) if ((w[i] & 0xffff) == OpEntryPoint) {
        if ((w[i] >> 16) >= 4 && w[i + 1] == EMGLCompute) return compute_lanes(w, n, shared_max, on, err, errn);
        break;
    }
    uint32_t *o = lanes32(w, n, shared_max, NULL, 0, on, err, errn), loops[LN_LOOPS]; int nl = LN_LOOPS; size_t fn; char e[200];
    if (o) return o;
    uint32_t *f = vka_spv_flat(w, n, loops, &nl, &fn, e, sizeof e); if (!f) { size_t k = strlen(err); snprintf(err + k, errn - k, "; %s", e); return NULL; }
    o = lanes32(f, fn, shared_max, loops, nl, on, err, errn); free(f); return o;
}
