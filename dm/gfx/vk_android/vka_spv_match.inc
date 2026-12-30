// vka_spv_match (part of vka_spvpatch.c): Ampere MATCH.ANY / MATCH.ALL lowered from 32-64 shuffles/broadcasts to native subgroup ballot/vote ops.
//
// The translator emits Ampere's MATCH as 32 shuffles (64 for .U64), one per warp lane k = 0..31:
// - 64/128-lane libraries: OpGroupNonUniformShuffle(val, (SubgroupLocalInvocationId & ~31) | k)
// - 32-lane libraries:     OpGroupNonUniformShuffle(val, k)
// - after vka_spv_half_bcast: OpSelect((lane & ~31) != 0, Broadcast(val, 32 + k), Broadcast(val, k)).
// On Adreno/Turnip (no arbitrary-index shuffle), each shuffle becomes a loop (32-64 loops per MATCH), or 64-128 broadcasts under HALF_BCAST.
//
// Here:
// - MATCH.ALL (detected when the chain is masked with active = Ballot(true) and tested for same == active):
//   * Wave32 + Vote (VKA_MATCH_VOTE | VKA_MATCH_WAVE32): single OpGroupNonUniformAllEqual (two for 64-bit) — zero loops!
//   * Wave64/128: optional 1-instruction OpGroupNonUniformAllEqual fast path, else an O(1) warp-peeling loop that resolves each entire 32-lane warp
//     in 1 iteration (at most 2 iterations on wave64, 4 on wave128, independent per 32-lane warp!).
// - MATCH.ANY:
//   * Computes active_warp = OpGroupNonUniformBallot(true)[half] once, takes a 1-instruction OpGroupNonUniformAllEqual fast path when all lanes agree
//     (if VKA_MATCH_VOTE), else runs a bounded peeled OpGroupNonUniformBroadcastFirst + OpGroupNonUniformBallot waterfall loop (at most 1 round per
//     distinct value, capped at 128 so it can never hang), explicitly masked by active_warp with divergent VGPR selection.
// - Injects GroupNonUniform / GroupNonUniformBallot / GroupNonUniformVote capabilities and missing types cleanly, handles signed SubgroupLocalInvocationId,
//   and dead-code-eliminates all replaced shuffles/broadcasts/chain instructions so spirv-val passes cleanly and module size shrinks.
enum {
    MT_OpCapability = 17,
    MT_OpTypeFunction = 33,
    MT_OpVectorExtractDynamic = 77,
    MT_OpCompositeExtract = 81,
    MT_OpINotEqual = 171,
    MT_OpShiftRightLogical = 194,
    MT_OpBitwiseOr = 197,
    MT_OpGNUAllEqual = 336,
    MT_OpGNUBroadcast = 337,
    MT_OpGNUBroadcastFirst = 338,
    MT_OpGNUBallot = 339,
    MT_OpGNUShuffle = 345,
    MT_CapGNU = 61,
    MT_CapVote = 62,
    MT_CapBallot = 64,
};

typedef struct {
    uint32_t v[2], scope, type;
    int two, wide;   // two: 64-bit pair; wide: 1 if (lane & ~31) | k or half_bcast, 0 if bare 0..31
} mt_t;

static uint32_t mt_bits(const rl_mod *m, uint32_t id) {
    for (int k = 0; k < 8 && (rl_op(m, id) == OpBitcast || rl_op(m, id) == OpCopyObject); k++) id = rl_w(m, id, 3);
    return id;
}
static int mt_const(const rl_mod *m, uint32_t id, uint32_t *v) {
    id = mt_bits(m, id);
    if (rl_op(m, id) == OpConstant && rl_i32(m, rl_w(m, id, 1))) { *v = rl_w(m, id, 3); return 1; }
    if (rl_op(m, id) == OpConstantNull && rl_i32(m, rl_w(m, id, 1))) { *v = 0; return 1; }
    return 0;
}
static int mt_bin(const rl_mod *m, uint32_t id, uint32_t op, uint32_t c, uint32_t *other) {
    uint32_t v; id = mt_bits(m, id);
    if (rl_op(m, id) != op) return 0;
    for (int k = 3; k < 5; k++) if (mt_const(m, rl_w(m, id, k), &v) && v == c) { *other = mt_bits(m, rl_w(m, id, 7 - k)); return 1; }
    return 0;
}
static int mt_is_lane_load(const rl_mod *m, uint32_t id, uint32_t lane) {
    id = mt_bits(m, id);
    return lane && rl_op(m, id) == OpLoad && rl_w(m, id, 3) == lane;
}
// Check cond == ((lane & ~31) != 0) or ((lane & 32) != 0) (for half_bcast & 64-lane EmitBallot)
static int mt_is_hi_half(const rl_mod *m, uint32_t cond, uint32_t lane, int *inverted) {
    uint32_t op = rl_op(m, cond), other = 0;
    if (op != MT_OpINotEqual && op != OpIEqual) return 0;
    if (!mt_bin(m, cond, op, 0, &other)) return 0;
    uint32_t inner = 0;
    if (!mt_bin(m, other, RL_BitwiseAnd, ~31u, &inner) && !mt_bin(m, other, RL_BitwiseAnd, 32u, &inner)) return 0;
    if (!mt_is_lane_load(m, inner, lane)) return 0;
    *inverted = (op == OpIEqual);
    return 1;
}

// Check if c is (shuffled_value_of_lane_k == my_value_h), supporting wide shuffle, bare 32-lane shuffle, and half_bcast broadcasts
static int mt_same(const rl_mod *m, uint32_t c, uint32_t k, uint32_t lane, mt_t *t, int h, int *wide_io) {
    if (rl_op(m, c) != OpIEqual) return 0;
    uint32_t ops[2] = {mt_bits(m, rl_w(m, c, 3)), mt_bits(m, rl_w(m, c, 4))};
    for (int side = 0; side < 2; side++) {
        uint32_t s = ops[side], val = ops[1 - side];
        if (!rl_i32(m, rl_w(m, val, 1))) continue;
        if (t->v[h] && t->v[h] != val) continue;
        uint32_t sop = rl_op(m, s);
        if (sop == MT_OpGNUShuffle && (rl_w(m, s, 0) >> 16) == 6) {
            uint32_t sc = rl_w(m, s, 3);
            if (mt_bits(m, rl_w(m, s, 4)) != val || (t->scope && t->scope != sc)) continue;
            uint32_t idx = mt_bits(m, rl_w(m, s, 5)), cv = 0, inner = 0;
            int wmode = -1;
            if (mt_const(m, idx, &cv) && cv == k) wmode = 0;
            else {
                uint32_t base = idx;
                if (k) { if (!mt_bin(m, idx, MT_OpBitwiseOr, k, &base)) base = 0; }
                else if (mt_bin(m, idx, MT_OpBitwiseOr, 0, &inner)) base = inner;
                if (base && mt_bin(m, base, RL_BitwiseAnd, ~31u, &inner) && mt_is_lane_load(m, inner, lane)) wmode = 1;
            }
            if (wmode < 0 || (*wide_io >= 0 && *wide_io != wmode)) continue;
            t->v[h] = val; t->scope = sc; *wide_io = wmode; return 1;
        }
        if (sop == OpSelect && (rl_w(m, s, 0) >> 16) == 6 && lane) {
            int inv = 0;
            if (!mt_is_hi_half(m, rl_w(m, s, 3), lane, &inv)) continue;
            uint32_t b1 = mt_bits(m, rl_w(m, s, inv ? 5 : 4)), b0 = mt_bits(m, rl_w(m, s, inv ? 4 : 5));
            uint32_t k0 = 0, k1 = 0;
            if (rl_op(m, b0) != MT_OpGNUBroadcast || rl_op(m, b1) != MT_OpGNUBroadcast) continue;
            uint32_t sc = rl_w(m, b0, 3);
            if (rl_w(m, b1, 3) != sc || (t->scope && t->scope != sc)) continue;
            if (mt_bits(m, rl_w(m, b0, 4)) != val || mt_bits(m, rl_w(m, b1, 4)) != val) continue;
            if (!mt_const(m, rl_w(m, b0, 5), &k0) || k0 != k || !mt_const(m, rl_w(m, b1, 5), &k1) || k1 != k + 32u) continue;
            if (*wide_io >= 0 && *wide_io != 1) continue;
            t->v[h] = val; t->scope = sc; *wide_io = 1; return 1;
        }
    }
    return 0;
}

static int mt_lane(const rl_mod *m, uint32_t sel, uint32_t lane, mt_t *t, uint32_t *k_out, int *two_io, int *wide_io) {
    uint32_t a = 0, b = 1;
    if (rl_op(m, sel) != OpSelect || !mt_const(m, rl_w(m, sel, 4), &a) || !mt_const(m, rl_w(m, sel, 5), &b) || b || !a || (a & (a - 1u))) return 0;
    uint32_t k = (uint32_t)__builtin_ctz(a);
    uint32_t cond = rl_w(m, sel, 3);
    if (rl_op(m, cond) != RL_LogicalAnd) {
        if (*two_io == 1) return 0;
        if (!mt_same(m, cond, k, lane, t, 0, wide_io)) return 0;
        *two_io = 0; *k_out = k; return 1;
    }
    if (*two_io == 0) return 0;
    uint32_t c0 = rl_w(m, cond, 3), c1 = rl_w(m, cond, 4);
    // Allow either order for the two 32-bit halves on first lane, then lock v[0]/v[1]
    if (!mt_same(m, c0, k, lane, t, 0, wide_io) || !mt_same(m, c1, k, lane, t, 1, wide_io)) {
        if (!t->v[0] && !t->v[1]) return 0;
        if (!mt_same(m, c1, k, lane, t, 0, wide_io) || !mt_same(m, c0, k, lane, t, 1, wide_io)) return 0;
    }
    *two_io = 1; *k_out = k; return 1;
}

// Recognize an OpBitwiseOr tree of all 32 lanes (any tree shape, optional trailing | 0), verifying every k in 0..31 appears once with matching bit 1<<k
static int mt_chain(const rl_mod *m, uint32_t root, uint32_t lane, mt_t *t) {
    memset(t, 0, sizeof *t); t->type = rl_w(m, root, 1);
    if (!rl_i32(m, t->type) || rl_op(m, root) != MT_OpBitwiseOr) return 0;
    uint32_t stack[64], top = 0, seen = 0;
    int two = -1, wide = -1, count = 0;
    stack[top++] = root;
    while (top) {
        uint32_t id = mt_bits(m, stack[--top]);
        if (rl_op(m, id) == MT_OpBitwiseOr) {
            uint32_t a = rl_w(m, id, 3), b = rl_w(m, id, 4), cv = 0;
            if (mt_const(m, a, &cv) && !cv) { if (top >= 64) return 0; stack[top++] = b; continue; }
            if (mt_const(m, b, &cv) && !cv) { if (top >= 64) return 0; stack[top++] = a; continue; }
            if (top + 2 > 64) return 0;
            stack[top++] = a; stack[top++] = b;
            continue;
        }
        uint32_t k = 0;
        if (++count > 32 || !mt_lane(m, id, lane, t, &k, &two, &wide)) return 0;
        if (seen & (1u << k)) return 0;
        seen |= 1u << k;
    }
    if (seen != 0xffffffffu || count != 32 || !t->v[0] || !t->scope || wide < 0) return 0;
    t->two = two == 1; t->wide = wide;
    return 1;
}

// Check if id is a word extract of OpGroupNonUniformBallot(scope, true) at constant index comp
static int mt_is_ballot_comp(const rl_mod *m, uint32_t id, uint32_t scope, uint32_t comp) {
    id = mt_bits(m, id);
    if (rl_op(m, id) != MT_OpCompositeExtract || (rl_w(m, id, 0) >> 16) != 5 || rl_w(m, id, 4) != comp) return 0;
    uint32_t bal = mt_bits(m, rl_w(m, id, 3));
    return rl_op(m, bal) == MT_OpGNUBallot && rl_w(m, bal, 3) == scope && rl_op(m, rl_w(m, bal, 4)) == OpConstantTrue;
}
// Check if id is EmitBallot(true) for this lane's 32-lane warp (32-, 64-, or 128-lane forms)
static int mt_is_ballot_true(const rl_mod *m, uint32_t id, uint32_t scope, uint32_t lane, int wide) {
    id = mt_bits(m, id);
    if (!wide) return mt_is_ballot_comp(m, id, scope, 0);
    if (!lane) return 0;
    // Dynamic extract: OpVectorExtractDynamic(Ballot(true), lane >> 5)
    if (rl_op(m, id) == MT_OpVectorExtractDynamic && (rl_w(m, id, 0) >> 16) == 5) {
        uint32_t bal = mt_bits(m, rl_w(m, id, 3)), idx = mt_bits(m, rl_w(m, id, 4)), c5 = 0;
        if (rl_op(m, bal) == MT_OpGNUBallot && rl_w(m, bal, 3) == scope && rl_op(m, rl_w(m, bal, 4)) == OpConstantTrue &&
            rl_op(m, idx) == MT_OpShiftRightLogical && mt_const(m, rl_w(m, idx, 4), &c5) && c5 == 5 && mt_is_lane_load(m, rl_w(m, idx, 3), lane))
            return 1;
    }
    // 64-lane form: OpSelect((lane & 32) != 0, Ballot(true).y, Ballot(true).x)
    if (rl_op(m, id) == OpSelect && (rl_w(m, id, 0) >> 16) == 6) {
        int inv = 0;
        if (mt_is_hi_half(m, rl_w(m, id, 3), lane, &inv)) {
            uint32_t hi = rl_w(m, id, inv ? 5 : 4), lo = rl_w(m, id, inv ? 4 : 5);
            if (mt_is_ballot_comp(m, lo, scope, 0) && mt_is_ballot_comp(m, hi, scope, 1)) return 1;
        }
        // 128-lane chained form: Select(el==3, b3, Select(el==2, b2, Select(el==1, b1, b0)))
        uint32_t cur = id;
        for (uint32_t comp = 3; comp >= 1; comp--) {
            if (rl_op(m, cur) != OpSelect) return 0;
            uint32_t cmp = rl_w(m, cur, 3), el = 0, c5 = 0;
            if (rl_op(m, cmp) != OpIEqual || !mt_bin(m, cmp, OpIEqual, comp, &el)) return 0;
            if (rl_op(m, el) != MT_OpShiftRightLogical || !mt_const(m, rl_w(m, el, 4), &c5) || c5 != 5 || !mt_is_lane_load(m, rl_w(m, el, 3), lane)) return 0;
            if (!mt_is_ballot_comp(m, rl_w(m, cur, 4), scope, comp)) return 0;
            cur = mt_bits(m, rl_w(m, cur, 5));
        }
        return mt_is_ballot_comp(m, cur, scope, 0);
    }
    return 0;
}

// Helper for DCE: is instruction op safe to remove when its result has 0 remaining uses?
static int mt_dce_safe(const uint32_t *x, uint32_t lane) {
    uint32_t op = x[0] & 0xffff;
    if (op == OpLoad) return lane && (x[0] >> 16) >= 4 && x[3] == lane;
    return op == MT_OpBitwiseOr || op == RL_BitwiseAnd || op == OpSelect || op == RL_LogicalAnd || op == OpIEqual || op == MT_OpINotEqual ||
           op == OpBitcast || op == OpCopyObject || op == MT_OpGNUShuffle || op == MT_OpGNUBroadcast;
}

static uint32_t mt_find_or_add_ftype(const uint32_t *w, size_t first_fn, vec_t *d, uint32_t *nb, uint32_t ret, uint32_t u32, int two, int *bad) {
    uint32_t hdr = (uint32_t)(4 + two) << 16 | MT_OpTypeFunction;
    for (size_t j = 5; j < first_fn; j += w[j] >> 16)
        if (w[j] == hdr && w[j + 2] == ret && w[j + 3] == u32 && (!two || w[j + 4] == u32)) return w[j + 1];
    for (size_t j = 0; j < d->n; j += d->w[j] >> 16)
        if (d->w[j] == hdr && d->w[j + 2] == ret && d->w[j + 3] == u32 && (!two || d->w[j + 4] == u32)) return d->w[j + 1];
    uint32_t ft = (*nb)++;
    if (two) { const uint32_t ins[5] = {hdr, ft, ret, u32, u32}; *bad |= !put_n(d, ins, 5); }
    else { const uint32_t ins[4] = {hdr, ft, ret, u32}; *bad |= !put_n(d, ins, 4); }
    return ft;
}

typedef struct {
    uint32_t chain_id, same_id, all_id;   // chain_id: OpBitwiseOr root; all_id != 0 => MATCH.ALL!
    mt_t t;
} mt_site;

uint32_t *vka_spv_match(const uint32_t *w, size_t nw, unsigned flags, size_t *out_nw, int *masks) {
    rl_mod M = {w, nw, nw, 0, NULL}, *m = &M;
    vec_t o = {0}, d = {0}, f = {0};
    int bad = 0, cap_gnu = 0, cap_ballot = 0, cap_vote = 0, need_ballot = 0, need_vote = 0;
    uint32_t nshuf = 0, nbcast = 0, nb, lane = 0, lane_ty = 0, tbool = 0, u32 = 0, v4 = 0, ctrue = 0;
    size_t cap_end = 5;
    uint32_t *uses = NULL, *only_user = NULL, *q = NULL;
    uint8_t *dead = NULL, *dead_id = NULL;
    mt_site *sites = NULL; size_t nsites = 0, scap = 0;
    *out_nw = 0; *masks = 0;
    if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return NULL;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || i + len > nw) return NULL;
        nshuf += op == MT_OpGNUShuffle;
        nbcast += op == MT_OpGNUBroadcast;
    }
    if (nshuf < 32 && nbcast < 64) return NULL;
    m->bound = w[3]; nb = w[3];
    if (!(m->at = calloc(m->bound + 1, 4)) || !(uses = calloc(m->bound + 1, 4)) || !(only_user = calloc(m->bound + 1, 4)) ||
        !(dead = calloc(nw, 1)) || !(dead_id = calloc(m->bound + 1, 1))) goto out;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, r = 0;
        if (op == OpFunction && m->first_fn == nw) m->first_fn = i;
        if (op == MT_OpCapability && len >= 2) {
            cap_end = i + len;
            if (w[i + 1] == MT_CapGNU) cap_gnu = 1;
            else if (w[i + 1] == MT_CapBallot) cap_ballot = 1;
            else if (w[i + 1] == MT_CapVote) cap_vote = 1;
        }
        if (op == OpDecorate && len == 4 && w[i + 2] == 11 && w[i + 3] == 41) lane = w[i + 1];   // BuiltIn SubgroupLocalInvocationId
        if (i < m->first_fn) {
            if (op >= OpTypeVoid && op <= OpTypeForwardPointer && len >= 2) r = w[i + 1];
            else if (((op >= OpConstantTrue && op <= OpSpecConstantOp) || op == OpVariable) && len >= 3) r = w[i + 2];
        } else if (op == OpLabel) r = w[i + 1];
        else if (!no_result(op) && len >= 3) r = w[i + 2];
        if (r && r < m->bound) m->at[r] = (uint32_t)i;
        if (i < m->first_fn) {
            if (op == OpTypeBool) tbool = r;
            if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && !w[i + 3]) u32 = r;
            if (op == OpTypeVector && len >= 4 && u32 && w[i + 2] == u32 && w[i + 3] == 4) v4 = r;
            if (op == OpConstantTrue && tbool && w[i + 1] == tbool) ctrue = r;
        }
    }
    if (lane) {
        lane_ty = rl_pointee(m, rl_w(m, lane, 1), SCInput);
        if (!rl_i32(m, lane_ty)) lane = 0;
    }
    // Count uses of every SSA id inside function bodies (for MATCH.ALL detection & DCE)
    for (size_t i = m->first_fn; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        uint32_t from = op == OpVariable ? 4 : no_result(op) ? 1 : 3;
        for (uint32_t k = from; k < len; k++) {
            uint32_t id = x[k];
            if (id < m->bound && !pf_lit(op, k)) {
                uses[id]++;
                only_user[id] = (!no_result(op) && len >= 3) ? x[2] : 0;
            }
        }
    }
    // Pass 1: find every complete 32-lane MATCH chain and classify MATCH.ANY vs MATCH.ALL
    for (size_t i = m->first_fn; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; mt_t t;
        if ((x[0] & 0xffff) != MT_OpBitwiseOr || !mt_chain(m, x[2], lane, &t)) continue;
        if (t.wide && !lane) continue;
        uint32_t chain_id = x[2], same_id = 0, all_id = 0;
        // Detect MATCH.ALL: chain_id used only by same = chain & active, same used only by all = (same == active), active = EmitBallot(true)
        if (uses[chain_id] == 1 && only_user[chain_id]) {
            uint32_t u1 = only_user[chain_id];
            // Unwrap optional single-use Bitcast/CopyObject between chain and BitwiseAnd
            while (uses[u1] == 1 && only_user[u1] && (rl_op(m, u1) == OpBitcast || rl_op(m, u1) == OpCopyObject)) u1 = only_user[u1];
            if (rl_op(m, u1) == RL_BitwiseAnd && uses[u1] == 1 && only_user[u1]) {
                uint32_t a0 = rl_w(m, u1, 3), a1 = rl_w(m, u1, 4);
                uint32_t act = (mt_bits(m, a0) == chain_id) ? a1 : (mt_bits(m, a1) == chain_id) ? a0 : 0;
                uint32_t u2 = only_user[u1];
                while (uses[u2] == 1 && only_user[u2] && (rl_op(m, u2) == OpBitcast || rl_op(m, u2) == OpCopyObject)) u2 = only_user[u2];
                if (act && rl_op(m, u2) == OpIEqual && rl_w(m, u2, 1) == tbool) {
                    uint32_t e0 = mt_bits(m, rl_w(m, u2, 3)), e1 = mt_bits(m, rl_w(m, u2, 4));
                    uint32_t other = (e0 == u1) ? e1 : (e1 == u1) ? e0 : 0;
                    if (other == mt_bits(m, act) && mt_is_ballot_true(m, act, t.scope, lane, t.wide)) {
                        // On wave64/128, narrow (wide==0) MATCH.ALL stays on MATCH.ANY waterfall for exact upper-warp semantics
                        if (t.wide || (flags & VKA_MATCH_WAVE32)) { same_id = u1; all_id = u2; }
                    }
                }
            }
        }
        if (nsites == scap) {
            size_t nc = scap ? 2 * scap : 16; mt_site *ns = realloc(sites, nc * sizeof *ns);
            if (!ns) goto out;
            sites = ns; scap = nc;
        }
        sites[nsites++] = (mt_site){chain_id, same_id, all_id, t};
    }
    if (!nsites) goto out;
    // Map replaced instruction ID -> site index + 1
    uint32_t *rep_site = calloc(m->bound + 1, 4);
    if (!rep_site) goto out;
    for (size_t k = 0; k < nsites; k++) {
        uint32_t target = sites[k].all_id ? sites[k].all_id : sites[k].chain_id;
        rep_site[target] = (uint32_t)(k + 1);
    }
    // Declare any missing core types/constants
    #define ME(v, ...) do { const uint32_t x_[] = {__VA_ARGS__}; bad |= !put_n(v, x_, sizeof x_ / 4); } while (0)
    #define MI(n, op) ((uint32_t)(n) << 16 | (uint32_t)(op))
    if (!tbool) { tbool = nb++; ME(&d, MI(2, OpTypeBool), tbool); }
    if (!u32) { u32 = nb++; ME(&d, MI(4, OpTypeInt), u32, 32, 0); }
    if (!v4) { v4 = nb++; ME(&d, MI(4, OpTypeVector), v4, u32, 4); }
    if (!ctrue) { ctrue = nb++; ME(&d, MI(3, OpConstantTrue), tbool, ctrue); }
    uint32_t c_zero = 0, c_one = 0, c_five = 0, c_most = 0;
    // Helper function cache: key = (is_all, two, wide, scope) -> fn_id (at most 16 variants)
    struct { int is_all, two, wide; uint32_t scope, fn; } htab[16]; int nh = 0;
    uint32_t *site_fn = calloc(nsites, 4);
    if (!site_fn) { free(rep_site); goto out; }
    int use_vote = (flags & VKA_MATCH_VOTE) != 0, wave32 = (flags & VKA_MATCH_WAVE32) != 0;
    for (size_t k = 0; k < nsites && !bad; k++) {
        const mt_site *st = sites + k;
        int is_all = st->all_id != 0;
        // Inline 1-instruction OpGroupNonUniformAllEqual for MATCH.ALL on wave32 with Vote!
        if (is_all && use_vote && wave32) { need_vote = 1; site_fn[k] = 0; continue; }
        need_ballot = 1;
        if (use_vote) need_vote = 1;
        int hi = 0;
        while (hi < nh && (htab[hi].is_all != is_all || htab[hi].two != st->t.two || htab[hi].wide != st->t.wide || htab[hi].scope != st->t.scope)) hi++;
        if (hi == nh) {
            if (nh == 16) { rep_site[st->all_id ? st->all_id : st->chain_id] = 0; continue; }
            if (!c_zero) {
                c_zero = nb++; c_one = nb++; c_five = nb++; c_most = nb++;
                ME(&d, MI(4, OpConstant), u32, c_zero, 0, MI(4, OpConstant), u32, c_one, 1,
                   MI(4, OpConstant), u32, c_five, 5, MI(4, OpConstant), u32, c_most, 128);
            }
            uint32_t ret_ty = is_all ? tbool : u32;
            uint32_t ft = mt_find_or_add_ftype(w, m->first_fn, &d, &nb, ret_ty, u32, st->t.two, &bad);
            uint32_t fid = nb++;
            htab[nh].is_all = is_all; htab[nh].two = st->t.two; htab[nh].wide = st->t.wide; htab[nh].scope = st->t.scope; htab[nh].fn = fid;
            nh++;
            uint32_t p = nb++, p2 = st->t.two ? nb++ : 0;
            uint32_t E = nb++, Lpre = use_vote ? nb++ : 0, L = nb++, B = nb++, C = nb++, R = nb++, Mlbl = use_vote ? nb++ : 0;
            ME(&f, MI(5, OpFunction), ret_ty, fid, 0, ft, MI(3, OpFunctionParameter), u32, p);
            if (st->t.two) ME(&f, MI(3, OpFunctionParameter), u32, p2);
            ME(&f, MI(2, OpLabel), E);
            uint32_t half = 0;
            if (st->t.wide) {
                uint32_t ln = nb++;
                ME(&f, MI(4, OpLoad), lane_ty, ln, lane);
                if (lane_ty != u32) { uint32_t b = nb++; ME(&f, MI(4, OpBitcast), u32, b, ln); ln = b; }
                half = nb++; ME(&f, MI(5, MT_OpShiftRightLogical), u32, half, ln, c_five);
            }
            uint32_t act_vec = nb++, act_h = nb++;
            ME(&f, MI(5, MT_OpGNUBallot), v4, act_vec, st->t.scope, ctrue);
            if (st->t.wide) ME(&f, MI(5, MT_OpVectorExtractDynamic), u32, act_h, act_vec, half);
            else ME(&f, MI(5, MT_OpCompositeExtract), u32, act_h, act_vec, 0);
            uint32_t loop_pred = E;
            if (use_vote) {
                uint32_t ae = nb++;
                ME(&f, MI(5, MT_OpGNUAllEqual), tbool, ae, st->t.scope, p);
                if (st->t.two) {
                    uint32_t ae2 = nb++, ae_both = nb++;
                    ME(&f, MI(5, MT_OpGNUAllEqual), tbool, ae2, st->t.scope, p2, MI(5, RL_LogicalAnd), tbool, ae_both, ae, ae2);
                    ae = ae_both;
                }
                ME(&f, MI(3, OpSelectionMerge), Mlbl, 0, MI(4, OpBranchConditional), ae, Mlbl, Lpre, MI(2, OpLabel), Lpre);
                loop_pred = Lpre;
            }
            uint32_t c = nb++, c2 = nb++, first = nb++, eq = nb++, bal = nb++, bal_h = nb++, masked = nb++, over = nb++, end = nb++, res = nb++;
            ME(&f, MI(2, OpBranch), L, MI(2, OpLabel), L, MI(7, OpPhi), u32, c, c_zero, loop_pred, c2, C,
               MI(4, OpLoopMerge), R, C, 2, MI(2, OpBranch), B, MI(2, OpLabel), B,
               MI(5, MT_OpGNUBroadcastFirst), u32, first, st->t.scope, p, MI(5, OpIEqual), tbool, eq, first, p);
            if (st->t.two) {
                uint32_t first2 = nb++, eq2 = nb++, eq_both = nb++;
                ME(&f, MI(5, MT_OpGNUBroadcastFirst), u32, first2, st->t.scope, p2, MI(5, OpIEqual), tbool, eq2, first2, p2,
                   MI(5, RL_LogicalAnd), tbool, eq_both, eq, eq2);
                eq = eq_both;
            }
            ME(&f, MI(5, MT_OpGNUBallot), v4, bal, st->t.scope, eq);
            if (st->t.wide) ME(&f, MI(5, MT_OpVectorExtractDynamic), u32, bal_h, bal, half);
            else ME(&f, MI(5, MT_OpCompositeExtract), u32, bal_h, bal, 0);
            ME(&f, MI(5, RL_BitwiseAnd), u32, masked, bal_h, act_h);
            ME(&f, MI(5, OpIAdd), u32, c2, c, c_one, MI(5, RL_UGreaterThanEqual), tbool, over, c2, c_most);
            if (is_all) {
                uint32_t touched = nb++, w_all = nb++;
                ME(&f, MI(5, MT_OpINotEqual), tbool, touched, masked, c_zero, MI(5, OpIEqual), tbool, w_all, masked, act_h,
                   MI(5, RL_LogicalAnd), tbool, res, touched, w_all, MI(5, RL_LogicalOr), tbool, end, touched, over);
            } else {
                ME(&f, MI(6, OpSelect), u32, res, eq, masked, c_zero, MI(5, RL_LogicalOr), tbool, end, eq, over);
            }
            ME(&f, MI(4, OpBranchConditional), end, R, C, MI(2, OpLabel), C, MI(2, OpBranch), L, MI(2, OpLabel), R);
            if (use_vote) {
                uint32_t ret = nb++;
                ME(&f, MI(2, OpBranch), Mlbl, MI(2, OpLabel), Mlbl,
                   MI(7, OpPhi), ret_ty, ret, is_all ? ctrue : act_h, E, res, R, MI(2, OpReturnValue), ret, MI(1, OpFunctionEnd));
            } else {
                ME(&f, MI(2, OpReturnValue), res, MI(1, OpFunctionEnd));
            }
        }
        site_fn[k] = htab[hi].fn;
    }
    // Worklist DCE: drop dead shuffles, broadcasts, selects, compares, and ORs whose uses fall to 0 after replacement
    if (!(q = malloc((m->bound + 1) * 4))) { free(rep_site); free(site_fn); goto out; }
    size_t qh = 0, qt = 0;
    for (size_t k = 0; k < nsites; k++) {
        uint32_t target = sites[k].all_id ? sites[k].all_id : sites[k].chain_id;
        if (!rep_site[target]) continue;
        // Decrement uses of the replaced instruction's operands, and increment uses of the kept inputs (v[0], v[1])
        size_t ti = m->at[target]; const uint32_t *tx = w + ti; uint32_t tlen = tx[0] >> 16, top = tx[0] & 0xffff;
        uses[sites[k].t.v[0]]++;
        if (sites[k].t.two) uses[sites[k].t.v[1]]++;
        for (uint32_t j = 3; j < tlen; j++) {
            uint32_t id = tx[j];
            if (id < m->bound && !pf_lit(top, j) && uses[id] && !--uses[id]) q[qt++] = id;
        }
    }
    while (qh < qt) {
        uint32_t id = q[qh++];
        if (id >= m->bound || !m->at[id] || m->at[id] < m->first_fn || rep_site[id] || dead_id[id]) continue;
        size_t idx = m->at[id]; const uint32_t *x = w + idx; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (!mt_dce_safe(x, lane)) continue;
        dead[idx] = 1; dead_id[id] = 1;
        for (uint32_t j = 3; j < len; j++) {
            uint32_t opnd = x[j];
            if (opnd < m->bound && !pf_lit(op, j) && uses[opnd] && !--uses[opnd]) q[qt++] = opnd;
        }
    }
    // Emit rewritten function bodies
    for (size_t i = m->first_fn; i < nw && !bad; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (dead[i]) continue;
        uint32_t sid = (!no_result(op) && len >= 3 && x[2] < m->bound) ? rep_site[x[2]] : 0;
        if (!sid) { bad |= !put_n(&o, x, len); continue; }
        const mt_site *st = sites + sid - 1u;
        uint32_t fn_id = site_fn[sid - 1u];
        if (st->all_id && !fn_id) {
            // Inline 1-instruction OpGroupNonUniformAllEqual (wave32 + Vote)
            if (st->t.two) {
                uint32_t a0 = nb++, a1 = nb++;
                ME(&o, MI(5, MT_OpGNUAllEqual), tbool, a0, st->t.scope, st->t.v[0],
                   MI(5, MT_OpGNUAllEqual), tbool, a1, st->t.scope, st->t.v[1],
                   MI(5, RL_LogicalAnd), tbool, x[2], a0, a1);
            } else {
                ME(&o, MI(5, MT_OpGNUAllEqual), tbool, x[2], st->t.scope, st->t.v[0]);
            }
        } else {
            uint32_t v0 = st->t.v[0], v1 = st->t.v[1];
            if (rl_w(m, v0, 1) != u32) { uint32_t b = nb++; ME(&o, MI(4, OpBitcast), u32, b, v0); v0 = b; }
            if (st->t.two && rl_w(m, v1, 1) != u32) { uint32_t b = nb++; ME(&o, MI(4, OpBitcast), u32, b, v1); v1 = b; }
            if (st->all_id) {
                if (st->t.two) ME(&o, MI(6, OpFunctionCall), tbool, x[2], fn_id, v0, v1);
                else ME(&o, MI(5, OpFunctionCall), tbool, x[2], fn_id, v0);
            } else {
                uint32_t r = x[1] == u32 ? x[2] : nb++;
                if (st->t.two) ME(&o, MI(6, OpFunctionCall), u32, r, fn_id, v0, v1);
                else ME(&o, MI(5, OpFunctionCall), u32, r, fn_id, v0);
                if (r != x[2]) ME(&o, MI(4, OpBitcast), x[1], x[2], r);
            }
        }
        ++*masks;
    }
    free(rep_site); free(site_fn);
    if (bad || !*masks) goto out;
    // Assemble final module: header, existing capabilities + injected capabilities, filtered pre-function section (dropping OpName/OpDecorate of DCE'd ids), new decls, rewritten bodies, new helpers
    {
        vec_t z = {0};
        bad |= !put_n(&z, w, cap_end);
        if (!cap_gnu && (need_ballot || need_vote)) ME(&z, MI(2, MT_OpCapability), MT_CapGNU);
        if (!cap_ballot && need_ballot) ME(&z, MI(2, MT_OpCapability), MT_CapBallot);
        if (!cap_vote && need_vote) ME(&z, MI(2, MT_OpCapability), MT_CapVote);
        for (size_t i = cap_end; i < m->first_fn && !bad; i += w[i] >> 16) {
            uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
            if ((op == OpName || op == OpDecorate || op == OpDecorateId || op == OpDecorateString) && len >= 2 && w[i + 1] < m->bound && dead_id[w[i + 1]]) continue;
            bad |= !put_n(&z, w + i, len);
        }
        bad |= !put_n(&z, d.w, d.n) || !put_n(&z, o.w, o.n) || !put_n(&z, f.w, f.n);
        free(o.w); o = z;
        if (!bad) { o.w[3] = nb; *out_nw = o.n; }
    }
#undef ME
#undef MI
    free(d.w); free(f.w); free(m->at); free(uses); free(only_user); free(dead); free(dead_id); free(q); free(sites);
    if (bad) { free(o.w); *masks = 0; return NULL; }
    return o.w;
out:
    free(o.w); free(d.w); free(f.w); free(m->at); free(uses); free(only_user); free(dead); free(dead_id); free(q); free(sites);
    *masks = 0; return NULL;
}
