// vka_spv_kill_demote: a pixel shader's early discard ahead of implicit derivatives, made a demotion to a helper invocation. The translator emits an early discard
// (`@P0 KILL`, `@P0 BRA` to one) as a selection whose kill block ends in OpKill and whose other branch is the rest of the shader: the discarded lanes skip the body, so
// implicit derivatives in B run while the quad's lanes are on different branches (undefined in SPIR-V). Both Turnip and Qualcomm's driver read stale or wrong values from the
// discarded lane: mips 5-11 on alpha-tested material permutations (foliage among them) in some games, their BC1 alpha cut-outs lost, and on Turnip a different picture from
// run to run. Demoting to a helper invocation and continuing through the body keeps the discarded lane in its quad so the survivors' implicit LOD is right.
// Taken: a header H (OpSelectionMerge M, OpBranchConditional) to two blocks K and B, K reached only from H and holding nothing but stores to Function
// variables and OpKill (or OpTerminateInvocation), B reached only from H with no OpPhi, M being K or B, neither the merge or continue target of another header (B of none
// when M is K), and some implicit-derivative instruction reachable from B while no block reachable from B has a group or subgroup operation (quad operations included), a
// writing atomic, an invocation interlock or a function call (a helper's part in those is not a live lane's; a callee is not followed), in a fragment entry point's own
// function (not one that is called: its caller would run on). K's OpKill becomes OpDemoteToHelperInvocation and OpBranch B, so the demoted lane runs the body as a helper
// (its stores to memory and its outputs have no effect; its Function variables still update); when M is K, H's merge moves to B; and whenever K appears after B in the
// function, K is moved to just before B (its only dominator is H). The module gets the DemoteToHelperInvocation capability, and below SPIR-V 1.6 the
// SPV_EXT_demote_to_helper_invocation extension. Left alone: a module with a non-fragment entry point, OpIsHelperInvocationEXT or the HelperInvocation built-in (each would
// see the demotion).
#include "vka_spvpatch_parts.h"
enum { KD_Extension = 10, KD_Capability = 17, KD_CapDemote = 5379, KD_Demote = 5380, KD_IsHelper = 5381, KD_ModelFragment = 4, KD_SCFunction = 7, KD_DecBuiltIn = 11,
       KD_BIHelper = 23 };
static int kd_deriv(uint32_t op) {   // takes implicit derivatives across the quad: OpImageSample*ImplicitLod, OpImageQueryLod, OpDPdx … OpFwidthCoarse, the sparse samples
    return op == 87 || op == 89 || op == 91 || op == 93 || op == 105 || (op >= 207 && op <= 215) || op == 305 || op == 307 || op == 309 || op == 311;
}
static int kd_unsafe(uint32_t op) {   // group and subgroup operations, atomics that write, fragment invocation interlocks
    return (op >= 259 && op <= 271) || (op >= 333 && op <= 366) || op == 4421 || op == 4422 || (op >= 4428 && op <= 4432) || (op >= 5000 && op <= 5007) || op == 5110 || op == 5111
        || op == 5296 || op == 5364 || op == 5365 || (op >= 6401 && op <= 6408) || (op >= 228 && op <= 242) || op == 318 || op == 319 || op == 5614 || op == 5615 || op == 6035;
}
// A block: its words [start, end), its terminator's and OpSelectionMerge / OpLoopMerge's words (0: none), its function's id, how many times it is a merge or continue
// target (tgt_hdr: the header, when once), an OpSwitch case literal's words; kill: only stores to Function variables, then OpKill; entry: in an entry point's function
// that is not called
typedef struct {
    uint32_t start, end, term, merge, label, fn, npred, ntgt, tgt_hdr, lit;
    uint8_t deriv, unsafe, phi, kill, entry;
} kd_blk;
static int kd_succ(const uint32_t *w, const kd_blk *b, uint32_t k, uint32_t *out) {   // 1 with b's successor k (its label) in *out, 0 past the last
    uint32_t t = b->term, op = w[t] & 0xffff, len = w[t] >> 16;
    if (op == OpBranch) { if (k || len < 2) return 0; *out = w[t + 1]; return 1; }
    if (op == OpBranchConditional) { if (k >= 2 || len < 4) return 0; *out = w[t + 2 + k]; return 1; }
    if (op != OpSwitch || len < 3) return 0;
    if (!k) { *out = w[t + 2]; return 1; }
    size_t at = 3 + (size_t)(k - 1) * (b->lit + 1) + b->lit;
    if (at >= len) return 0;
    *out = w[t + at]; return 1;
}
uint32_t *vka_spv_kill_demote(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    static const char ext_name[36] = "SPV_EXT_demote_to_helper_invocation";
    uint8_t *idf = NULL; uint32_t *vt = NULL, *iw = NULL, *bof = NULL, *seen = NULL, *stack = NULL, *role = NULL, *before = NULL, *hmerge = NULL; kd_blk *b = NULL; vec_t o = {0};
    size_t nb = 0, cap = 0; int sites = 0; uint32_t stamp = 0;
    *changed = 0; *out_nw = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) FAIL("not SPIR-V");
    if (nw > UINT32_MAX) FAIL("module too large");
    uint32_t bound = w[3];
    if (!bound || bound > 0x400000) FAIL("invalid ID bound %u", bound);
    if (!(idf = calloc(bound, 1)) || !(vt = calloc(bound, 4)) || !(iw = calloc(bound, 4)) || !(bof = calloc(bound, 4))) FAIL("out of memory");
    // Pass 1: the module's facts, and its blocks (idf per id: 1 a Function variable, 2 an entry point, 4 a function called)
    size_t after_caps = 0, after_exts = 0; int frag = 0, other = 0, has_cap = 0, has_ext = 0, refuse = 0, in_fn = 0; uint32_t fn = 0, cur = UINT32_MAX, tail = UINT32_MAX;
    for (size_t i = 5; i < nw;) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || len > nw - i) FAIL("bad instruction at word %zu", i);
        if (op == KD_Capability && len >= 2) { after_caps = i + len; has_cap |= w[i + 1] == KD_CapDemote; }
        else if (op == KD_Extension) { after_exts = i + len; has_ext |= len == 10 && !memcmp(w + i + 1, ext_name, sizeof ext_name); }
        else if (op == OpEntryPoint && len >= 3) { if (w[i + 1] == KD_ModelFragment) frag = 1; else other = 1; if (w[i + 2] < bound) idf[w[i + 2]] |= 2; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == KD_DecBuiltIn && w[i + 3] == KD_BIHelper) refuse = 1;
        else if (op == KD_IsHelper) refuse = 1;
        else if (op == OpFunctionCall && len >= 4 && w[i + 3] < bound) idf[w[i + 3]] |= 4;
        else if (op == OpTypeInt && len >= 3 && w[i + 1] < bound) iw[w[i + 1]] = w[i + 2];
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound && w[i + 3] == KD_SCFunction) idf[w[i + 2]] |= 1;
        if ((op == OpUndef || (op >= OpConstantTrue && op <= OpSpecConstantOp) || (in_fn && !no_result(op))) && len >= 3 && w[i + 2] < bound) vt[w[i + 2]] = w[i + 1];
        if (op == OpFunction) { if (in_fn || len < 3 || !w[i + 2] || w[i + 2] >= bound) FAIL("bad OpFunction at word %zu", i); in_fn = 1; fn = w[i + 2]; }
        else if (op == OpLabel) {
            if (!in_fn || len < 2 || !w[i + 1] || w[i + 1] >= bound || bof[w[i + 1]]) FAIL("bad OpLabel at word %zu", i);
            if (cur != UINT32_MAX) FAIL("block %u without a terminator", b[cur].label);
            if (tail != UINT32_MAX) b[tail].end = (uint32_t)i;
            if (nb == cap) { size_t c = cap ? 2 * cap : 256; kd_blk *p = realloc(b, c * sizeof *b); if (!p) FAIL("out of memory"); b = p; cap = c; }
            memset(&b[nb], 0, sizeof *b);
            b[nb].start = (uint32_t)i; b[nb].label = w[i + 1]; b[nb].fn = fn; b[nb].kill = 1; b[nb].lit = 1;
            bof[w[i + 1]] = (uint32_t)nb + 1; cur = tail = (uint32_t)nb++;
        } else if (op == OpFunctionEnd) {
            if (!in_fn || cur != UINT32_MAX) FAIL("bad OpFunctionEnd at word %zu", i);
            if (tail != UINT32_MAX) b[tail].end = (uint32_t)i;
            in_fn = 0; tail = UINT32_MAX;
        } else if (cur != UINT32_MAX) {   // inside a block, before its terminator
            kd_blk *k = &b[cur];
            k->phi |= op == OpPhi; k->deriv |= kd_deriv(op); k->unsafe |= kd_unsafe(op) || op == OpFunctionCall;
            if (op == OpSelectionMerge || op == OpLoopMerge) k->merge = (uint32_t)i;
            if (!(op == OpStore && len >= 3 && w[i + 1] < bound && (idf[w[i + 1]] & 1)) && !((op == OpKill || op == OpTerminateInvocation) && len == 1)) k->kill = 0;
            if (is_term(op)) {
                if ((op == OpBranch && len < 2) || (op == OpBranchConditional && len < 4) || (op == OpSwitch && len < 3)) FAIL("bad terminator at word %zu", i);
                k->term = (uint32_t)i; cur = UINT32_MAX;
                if (op == OpSwitch && len >= 3) {   // a case's literal: one word for a selector of up to 32 bits, two for 64
                    uint32_t t = w[i + 1] < bound ? vt[w[i + 1]] : 0, bits = t < bound ? iw[t] : 0;
                    if (!bits || bits > 64) FAIL("OpSwitch at word %zu: selector of unknown width", i);
                    k->lit = bits > 32 ? 2 : 1;
                    if ((len - 3) % (k->lit + 1)) FAIL("bad OpSwitch at word %zu", i);
                }
            }
        }
        i += len;
    }
    if (in_fn) FAIL("function without OpFunctionEnd");
    for (uint32_t j = 0; j < nb; j++) b[j].entry = (idf[b[j].fn] & 6) == 2;
    if (!frag || other || refuse || !nb) goto none;
    if (!after_caps) FAIL("no OpCapability");
    // Pass 2: predecessors, and the merge and continue targets
    for (uint32_t j = 0; j < nb; j++) {
        uint32_t s;
        for (uint32_t k = 0; kd_succ(w, &b[j], k, &s); k++) {
            if (!s || s >= bound || !bof[s] || b[bof[s] - 1].fn != b[j].fn) FAIL("block %u branches to %u, not a block of its function", b[j].label, s);
            b[bof[s] - 1].npred++;
        }
        if (!b[j].merge) continue;
        uint32_t m = b[j].merge, n = (w[m] & 0xffff) == OpLoopMerge ? 2 : 1;
        for (uint32_t x = 0; x < n; x++) {
            uint32_t t = (w[m] >> 16) > 1 + x ? w[m + 1 + x] : 0;
            if (!t || t >= bound || !bof[t] || b[bof[t] - 1].fn != b[j].fn) FAIL("block %u merges to %u, not a block of its function", b[j].label, t);
            kd_blk *k = &b[bof[t] - 1]; k->ntgt++; k->tgt_hdr = j;
        }
    }
    // Pass 3: the sites (role[K] = B's index + 1; role[H] = the merge's new label when it moves; before[B] = K's index + 1 when K moves before B)
    if (!(seen = calloc(nb, 4)) || !(stack = malloc(nb * 4)) || !(role = calloc(nb, 4)) || !(before = calloc(nb, 4)) || !(hmerge = calloc(nb, 4))) FAIL("out of memory");
    for (uint32_t h = 0; h < nb; h++) {
        uint32_t t = b[h].term, m = b[h].merge;
        if (!b[h].entry || (w[t] & 0xffff) != OpBranchConditional || (w[t] >> 16) < 4 || !m || (w[m] & 0xffff) != OpSelectionMerge || (w[m] >> 16) < 3 || m + (w[m] >> 16) != t) continue;
        uint32_t M = w[m + 1];
        for (int side = 0; side < 2; side++) {
            uint32_t kl = w[t + 2 + side], bl = w[t + 3 - side], ki = bof[kl] - 1, bi = bof[bl] - 1;
            if (kl == bl || ki == h || bi == h || (M != kl && M != bl)) continue;
            const kd_blk *K = &b[ki], *B = &b[bi];
            if (!K->kill || K->npred != 1 || (K->ntgt && !(M == kl && K->ntgt == 1 && K->tgt_hdr == h))) continue;
            if (B->npred != 1 || B->phi || (M == bl ? !(B->ntgt == 1 && B->tgt_hdr == h) : B->ntgt != 0)) continue;
            int deriv = 0, unsafe = 0; size_t sp = 0;   // everything the demoted lane runs from B on
            stack[sp++] = bi; seen[bi] = ++stamp;
            while (sp && !unsafe) {
                const kd_blk *x = &b[stack[--sp]]; uint32_t s;
                deriv |= x->deriv; unsafe |= x->unsafe;
                for (uint32_t k = 0; kd_succ(w, x, k, &s); k++) if (seen[bof[s] - 1] != stamp) { seen[bof[s] - 1] = stamp; stack[sp++] = bof[s] - 1; }
            }
            if (!deriv || unsafe) continue;
            role[ki] = bi + 1;
            if (M == kl) hmerge[h] = bl;
            if (K->start > B->start) before[bi] = ki + 1;
            sites++;
            break;
        }
    }
    if (!sites) goto none;
    // Pass 4: the module with each site rewritten, and the capability (and extension) declared
    int need_ext = w[1] < 0x00010600u && !has_ext;
    uint32_t xcap[2] = {2u << 16 | KD_Capability, KD_CapDemote}, xext[10] = {10u << 16 | KD_Extension};
    memcpy(xext + 1, ext_name, sizeof ext_name);
    int ok = put_n(&o, w, 5);
    for (size_t i = 5, j = 0; ok && i < nw;) {
        if (i == after_caps) {
            if (!has_cap) ok = put_n(&o, xcap, 2);
            if (ok && need_ext && !after_exts) ok = put_n(&o, xext, 10);
        }
        if (ok && i == after_exts && need_ext) ok = put_n(&o, xext, 10);
        if (j < nb && i == b[j].start) {
            for (int pass = 0; pass < 2 && ok; pass++) {   // a moved K before its B, then the block itself (unless it is a moved K)
                uint32_t x = pass ? (uint32_t)j : before[j] ? before[j] - 1 : UINT32_MAX;
                if (x == UINT32_MAX || (pass && role[x] && before[role[x] - 1] == x + 1)) continue;
                const kd_blk *k = &b[x]; size_t at = o.n;
                if (role[x]) {
                    uint32_t y[3] = {1u << 16 | KD_Demote, 2u << 16 | OpBranch, b[role[x] - 1].label};
                    ok = put_n(&o, w + k->start, k->term - k->start) && put_n(&o, y, 3) && put_n(&o, w + k->term + 1, k->end - k->term - 1);
                } else {
                    ok = put_n(&o, w + k->start, k->end - k->start);
                    if (ok && hmerge[x]) o.w[at + (k->merge - k->start) + 1] = hmerge[x];
                }
            }
            i = b[j].end; j++; continue;
        }
        uint32_t len = w[i] >> 16;
        ok = ok && put_n(&o, w + i, len); i += len;
    }
    if (!ok) FAIL("out of memory");
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b);
    *changed = sites; *out_nw = o.n; return o.w;
none:
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b);
    return NULL;
fail:
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b); free(o.w);
    return NULL;
#undef FAIL
}
