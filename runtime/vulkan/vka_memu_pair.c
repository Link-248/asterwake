#include "vka_memu_spv_parts.h"
static int pair_mem_sc(uint32_t sc) { return sc == 2 || sc == SCStorageBuffer || sc == 5349; }   // Uniform (the old BufferBlock), StorageBuffer, PhysicalStorageBuffer

// Bytes of a workgroup type, 0 when not known
uint32_t pair_bytes(const mod_t *m, uint32_t t, int depth) {
    uint32_t op = T_op(m, t); if (!op || depth > 8) return 0;
    const uint32_t *d = T_w(m, t); uint32_t n = 0;
    if (op == OpTypeBool) return 4;
    if (op == OpTypeInt || op == OpTypeFloat) return d[2] / 8 < 4 ? 4 : d[2] / 8;
    if (op == OpTypeVector) return pair_bytes(m, d[2], depth + 1) * (d[3] == 3 ? 4 : d[3]);
    if (op == OpTypeArray) return d[3] < m->bound && m->isc[d[3]] ? pair_bytes(m, d[2], depth + 1) * m->cval[d[3]] : 0;
    if (op == OpTypeStruct) { for (uint32_t k = 2; k < d[0] >> 16; k++) { uint32_t b = pair_bytes(m, d[k], depth + 1); if (!b) return 0; n += b; } return n; }
    return 0;
}

// May two workgroups of the module (as the library has it, before any rewrite) share one? 32 invocations; every barrier outside selections and loops and after no early
// return, so both halves reach it; no subgroup operation that joins the halves (a vote, a first-lane broadcast; a 64-lane library itself picks its half of a ballot and of SubgroupLtMask); no store to the game's memory and no atomic whose result
// is read there (the repeated last workgroup); workgroup memory that still fits when doubled. votes: subgroupAny is allowed, for a module whose only votes are those of
// vka_spv_early: they ask "may any lane draw?", and asked of both halves the answer only stops less often
static int pair_ok(const mod_t *m, uint32_t shared_max, int votes, const char **why) {
    #define NO(s) do { *why = (s); ok = 0; goto out; } while (0)
    int ok = 1; uint8_t *bar = calloc(m->bound, 1), *res = calloc(m->bound, 1);   // per function: it has a barrier; per id: a game atomic's result
    uint32_t stk[64], shared = 0;
    if (!bar || !res) NO("out of memory");
    if (m->local[0] * m->local[1] * m->local[2] != PAIR_LANES || m->local[0] != PAIR_LANES) NO("not 32 invocations");
    for (uint32_t i = 0; i < m->bound; i++) {
        if (m->bi[i] == BIWorkgroupSize || m->bi[i] == 27 || m->bi[i] == 28 || m->bi[i] == 36 || (m->bi[i] >= 38 && m->bi[i] <= 40) || (m->bi[i] >= 4416 && m->bi[i] < 4420)) NO("a built-in of the whole workgroup or subgroup");
        if (!m->def[i] || (m->w[m->def[i]] & 0xffff) != OpVariable) continue;
        uint32_t sc = m->w[m->def[i] + 3];
        if (sc != SCWorkgroup && sc != SCTaskPayload) continue;
        uint32_t b = pair_bytes(m, ptr_pointee(m, m->rtype[i], NULL), 0);
        if (!b || (m->w[m->def[i]] >> 16) > 4) NO("workgroup memory of a form not read here");
        shared += b;
    }
    if (shared > shared_max / 2) NO("too much workgroup memory for two");
    for (int again = 1, first = 1; again; first = 0) {   // functions with a barrier, directly or through a call
        uint32_t fn = 0; again = 0;
        for (size_t i = m->first_fn; i < m->n; i += m->w[i] >> 16) {
            const uint32_t *x = m->w + i; uint32_t op = x[0] & 0xffff;
            if (op == OpFunction) fn = x[2];
            else if (((first && (op == OpControlBarrier || op == OpEmitMeshTasksEXT)) || (op == OpFunctionCall && bar[x[3]])) && !bar[fn]) bar[fn] = 1, again = 1;
        }
    }
    int depth = 0, left = 0;
    for (size_t i = m->first_fn; i < m->n; i += m->w[i] >> 16) {
        const uint32_t *x = m->w + i; uint32_t op = x[0] & 0xffff;
        if (op == OpFunction) depth = left = 0;
        else if (op == OpSelectionMerge || op == OpLoopMerge) { if (depth == 64) NO("constructs too deep"); stk[depth++] = x[1]; }
        else if (op == OpLabel) { while (depth && stk[depth - 1] == x[1]) depth--; }
        else if (op == OpReturn || op == OpReturnValue || op == OpKill || op == OpTerminateInvocation) left = 1;
        else if (op == OpControlBarrier || op == OpEmitMeshTasksEXT || (op == OpFunctionCall && bar[x[3]])) {
            if (depth || left) NO("a barrier that one of the two could miss");
        } else if ((op >= 333 && op <= 366) || (op >= 4421 && op <= 4432)) {   // the subgroup operations a 64-lane library keeps inside a half
            if (op != 337 && op != 339 && op != 345 && op != 349 && op != 357 && !(op == 335 && votes)) NO("a subgroup operation over both");
        } else if (op == OpImageWrite) NO("an image write");
        else if ((op == OpStore || op == OpAtomicStore || op == OpCopyMemory || op == OpCopyMemorySized) && pair_mem_sc(pair_sc(m, x[1]))) NO("a store to the game's memory");
        else if (pair_is_atomic(op) && op != 227 && op != OpAtomicStore) {
            uint32_t sc = pair_sc(m, x[3]);
            if (sc == SCWorkgroup) continue;
            if (sc != SCStorageBuffer || !pair_atomic_zero(op) || T_op(m, x[1]) != OpTypeInt || T_w(m, x[1])[2] != 32) NO("an atomic that a repeat would change");
            res[x[2]] = 1;
        }
    }
    for (size_t i = m->first_fn; i < m->n; i += m->w[i] >> 16) {   // (any word that could be the result counts as a use)
        uint32_t op = m->w[i] & 0xffff, len = m->w[i] >> 16;
        for (uint32_t k = 1; k < len; k++) if (m->w[i + k] < m->bound && res[m->w[i + k]] && !(k == 2 && pair_is_atomic(op))) NO("an atomic whose result is read");
    }
out:
    free(bar); free(res);
    return ok;
    #undef NO
}

// The second step, over the finished compute module of the paired entry point: 64 invocations, the built-ins and the workgroup variables per half. malloc'd
uint32_t *pair_lanes(const uint32_t *w, size_t n, size_t *on, char *err, size_t errn) {
    mod_t m; bld_t B; memset(&B, 0, sizeof B); sb_t O = {0}; uint32_t *ret = NULL, *hv = NULL;
    if (!mod_read(&m, w, n, err, errn)) { mod_free(&m); return NULL; }
    B.m = &m; B.next = m.bound; bld_base_types(&B);
    hv = calloc(m.bound, 4); if (!hv) FAIL("out of memory");   // per id: 1 LocalInvocationIndex, 2 WorkgroupId, 3 NumWorkgroups, 4 a workgroup variable
    uint32_t c2 = cu(&B, 2), c5 = cu(&B, 5), c31 = cu(&B, 31), lid = 0;
    for (uint32_t i = 0; i < m.bound; i++) {
        if (!m.def[i] || (w[m.def[i]] & 0xffff) != OpVariable) continue;
        if (m.bi[i] == BILocalInvocationIndex) { hv[i] = 1; lid = i; }
        else if (m.bi[i] == BIWorkgroupId) hv[i] = 2;
        else if (m.bi[i] == BINumWorkgroups) hv[i] = 3;
        else if (w[m.def[i] + 3] == SCWorkgroup) hv[i] = 4;
    }
    if (!lid) FAIL("no LocalInvocationIndex");
    uint32_t t_lid = ptr_pointee(&m, m.rtype[lid], NULL);
    size_t tpos = 0; uint32_t half = 0; fn_t f = {&B, &O};
    sb_raw(&O, w, 5);
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (i == m.first_fn) tpos = O.n;
        if (op == OpExecutionMode && len >= 6 && x[2] == XMLocalSize) { INS(&O, OpExecutionMode, x[1], x[2], 2 * PAIR_LANES, 1, 1); continue; }
        if (i < m.first_fn) {
            if (op == OpVariable && hv[x[2]] == 4) {   // its new type is among the new declarations, so the variable is as well
                uint32_t at = B.next++; INS(&B.T, OpTypeArray, at, ptr_pointee(&m, x[1], NULL), c2);
                INS(&B.T, OpVariable, ptr(&B, SCWorkgroup, at), x[2], SCWorkgroup); continue;
            }
            sb_raw(&O, x, len); continue;
        }
        if (op == OpFunction) half = 0;
        if (!half && op != OpFunction && op != OpFunctionParameter && op != OpLabel && op != OpVariable && op != OpLine && op != OpNoLine && op != OpFunctionEnd) {
            uint32_t v = ld(&f, t_lid, lid);   // (once a function, in its first block)
            if (t_lid != B.t_u32) v = op1(&f, OpBitcast, B.t_u32, v);
            half = op2(&f, OpShiftRightLogical, B.t_u32, v, c5);
        }
        if (op == OpLoad && x[3] < m.bound && hv[x[3]]) {
            uint32_t k = hv[x[3]], v = B.next++;
            if (k == 4) FAIL("a workgroup variable read whole");
            INS(&O, OpLoad, x[1], v, x[3]);
            if (k == 1) { INS(&O, OpBitwiseAnd, x[1], x[2], v, c31); continue; }
            uint32_t two = op2(&f, OpIMul, B.t_u32, ext(&f, B.t_u32, v, 0), c2);
            if (k == 2) two = op2(&f, OpIAdd, B.t_u32, two, half);
            INS(&O, 82, x[1], x[2], two, v, 0); continue;   // OpCompositeInsert
        }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && x[3] < m.bound && hv[x[3]]) {
            if (hv[x[3]] != 4) FAIL("a built-in read through a chain");
            sb_put(&O, (len + 1) << 16 | op); sb_raw(&O, x + 1, 3); sb_put(&O, half); sb_raw(&O, x + 4, len - 4); continue;
        }
        // Any other instruction that can take a pointer
        if (op == OpFunctionCall || op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == OpPtrAccessChain || op == 60 || op == 68 || op == 83 || op == OpBitcast ||
            op == OpSelect || op == OpPhi || op == OpReturnValue || op == OpExtInst || pair_is_atomic(op) || (op >= 401 && op <= 403)) {
            for (uint32_t k = op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == OpAtomicStore || op == OpReturnValue ? 1 : 3; k < len; k++)
                if (x[k] < m.bound && hv[x[k]] && !(op == OpExtInst && k == 4) && !(op == OpStore && k > 2)) FAIL("a built-in or workgroup variable used by instruction %u", op);
        }
        sb_raw(&O, x, len);
    }
    if (B.T.oom || O.oom) FAIL("out of memory");
    ret = malloc((O.n + B.T.n) * 4); if (!ret) FAIL("out of memory");
    memcpy(ret, O.w, tpos * 4); memcpy(ret + tpos, B.T.w, B.T.n * 4); memcpy(ret + tpos + B.T.n, O.w + tpos, (O.n - tpos) * 4);
    ret[3] = B.next; *on = O.n + B.T.n;
fail:
    free(O.w); free(B.T.w); free(hv); mod_free(&m);
    return ret;
}

int vka_memu_pair_ok(const uint32_t *w, size_t nw, uint32_t shared_max, int votes, const char **why) {
    mod_t m; char err[128] = ""; const char *y = ""; int ok = mod_read(&m, w, nw, err, sizeof err) && pair_ok(&m, shared_max, votes, &y);
    if (why) *why = ok ? "" : err[0] ? "not read" : y;
    mod_free(&m);
    return ok;
}
