// The small draws of one mesh or task shader in one dispatch (DM_VK_MEMU_MANY). A GPU may run the workgroups of one dispatch side by side but
// dispatches one after another, whatever their size: Ocarina of Time draws 29 creatures with one shader, a workgroup each, and the Adreno 740 took 0.1 ms for every one of them.
// The converted module (vka_memu_cs, paired or not) reads its draw's record and bindings; here WorkgroupId.z says which draw it is: each buffer of the draw becomes an array
// of VKA_MEMU_MANY_MAX of them, and the record's index comes from the batch's member list (VKA_MEMU_MEMBERS), which starts for this dispatch at the push constant.
// x and y are the draws' largest counts (memu_common.glsl many): a workgroup past its own draw's count returns at once, as it always did.
// WorkgroupId is the same in the whole workgroup, so the index is dynamically uniform. A shader with a texture of its own is left out: its samplers would need arrays too
#include "vka_memu_spv_parts.h"
uint32_t *vka_memu_many(const uint32_t *w, size_t n, size_t *on, char *err, size_t errn) {
    mod_t m; bld_t B; memset(&B, 0, sizeof B); sb_t O = {0}; uint32_t *ret = NULL, *set = NULL, *bind = NULL; uint8_t *k = NULL;   // k: per id 1 a buffer of the draw, 2 the push constant, 3 a chain into it
    err[0] = 0;
    if (!mod_read(&m, w, n, err, errn)) { mod_free(&m); return NULL; }
    set = calloc(m.bound, 4); bind = calloc(m.bound, 4); k = calloc(m.bound, 1); if (!set || !bind || !k) FAIL("out of memory");
    B.m = &m; B.next = m.bound; bld_base_types(&B);
    uint32_t wg = 0, recs = 0, pc = 0;
    for (size_t i = 5; i < m.first_fn; i += w[i] >> 16) {
        const uint32_t *x = w + i; if ((x[0] & 0xffff) != OpDecorate || x[0] >> 16 < 4) continue;
        if (x[2] == DecDescriptorSet) set[x[1]] = x[3] + 1; else if (x[2] == DecBinding) bind[x[1]] = x[3];
    }
    for (uint32_t i = 0; i < m.bound; i++) {
        if (!m.def[i] || (w[m.def[i]] & 0xffff) != OpVariable) continue;
        uint32_t sc = w[m.def[i] + 3];
        if (sc == SCInput && m.bi[i] == BIWorkgroupId) wg = i;
        else if (sc == SCPushConstant) { k[i] = 2; pc = i; }
        else if (set[i] == 1 && bind[i] == VKA_MEMU_REC_BINDING) recs = i;
        else if (set[i] == 1 && bind[i] < VKA_MEMU_CTL_BINDING) {
            if (sc != 2 && sc != SCStorageBuffer) FAIL("a texture of its own");
            if (T_op(&m, ptr_pointee(&m, m.rtype[i], NULL)) != OpTypeStruct) FAIL("an array of buffers already");
            k[i] = 1;
        }
    }
    if (!wg || !recs || !pc) FAIL("not a converted module");
    uint32_t c0 = cu(&B, 0), many = cu(&B, VKA_MEMU_MANY_MAX), members = cu(&B, VKA_MEMU_MEMBERS), p_sb = ptr(&B, SCStorageBuffer, B.t_u32), z = 0;
    size_t tpos = 0; fn_t f = {&B, &O};
    sb_raw(&O, w, 5); INS(&O, OpCapability, 28); INS(&O, OpCapability, 30);   // UniformBufferArrayDynamicIndexing, StorageBufferArrayDynamicIndexing
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (i == m.first_fn) tpos = O.n;
        if (i < m.first_fn) {
            if (op == OpVariable && k[x[2]] == 1) {   // (its new type is among the new declarations, so the variable is as well)
                uint32_t at = B.next++; INS(&B.T, OpTypeArray, at, ptr_pointee(&m, x[1], NULL), many);
                INS(&B.T, OpVariable, ptr(&B, x[3], at), x[2], x[3]); continue;
            }
            sb_raw(&O, x, len); continue;
        }
        if (op == OpFunction) z = 0;
        if (!z && op != OpFunction && op != OpFunctionParameter && op != OpLabel && op != OpVariable && op != OpLine && op != OpNoLine && op != OpFunctionEnd)
            z = ext(&f, B.t_u32, ld(&f, B.t_v3u, wg), 2);   // (once a function, in its first block)
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && x[3] < m.bound && k[x[3]]) {
            if (k[x[3]] == 1) { sb_put(&O, (len + 1) << 16 | op); sb_raw(&O, x + 1, 3); sb_put(&O, z); sb_raw(&O, x + 4, len - 4); continue; }
            if (k[x[3]] >= 3) FAIL("a chain into the push constant's chain");
            k[x[2]] = 3; sb_raw(&O, x, len); continue;
        }
        if (op == OpLoad && x[3] < m.bound && k[x[3]] == 3) {
            uint32_t at = B.next++; INS(&O, OpLoad, x[1], at, x[3]);
            at = op2(&f, OpIAdd, B.t_u32, op2(&f, OpIAdd, B.t_u32, at, z), members);
            INS(&O, OpLoad, x[1], x[2], chain2(&f, p_sb, recs, c0, at)); continue;
        }
        if (op == OpLoad || op == OpFunctionCall || op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == OpPtrAccessChain || op == 60 || op == 68 || op == 83 || op == OpBitcast ||
            op == OpSelect || op == OpPhi || op == OpReturnValue || pair_is_atomic(op) || (op >= 401 && op <= 403))   // any other instruction that can take a pointer
            for (uint32_t j = memu_no_result(op) ? 1 : 3; j < len; j++) if (x[j] < m.bound && k[x[j]] && !(op == OpLoad && j > 3) && !(op == OpStore && j > 2)) FAIL("a buffer used whole by instruction %u", op);
        sb_raw(&O, x, len);
    }
    if (B.T.oom || O.oom) FAIL("out of memory");
    ret = malloc((O.n + B.T.n) * 4); if (!ret) FAIL("out of memory");
    memcpy(ret, O.w, tpos * 4); memcpy(ret + tpos, B.T.w, B.T.n * 4); memcpy(ret + tpos + B.T.n, O.w + tpos, (O.n - tpos) * 4);
    ret[3] = B.next; *on = O.n + B.T.n;
fail:
    free(O.w); free(B.T.w); free(set); free(bind); free(k); mod_free(&m);
    return ret;
}
