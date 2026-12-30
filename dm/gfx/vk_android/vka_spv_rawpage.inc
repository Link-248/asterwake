// vka_spv_rawpage (part of vka_spvpatch.c): raw global memory loads (1-word, 2/3/4-word runs, uvec2/uvec4 wide loads) and 32-bit raw global stores
// through a per-invocation 1-entry 4 KiB page cache + O(1) 2-level page table behind GMEM_MAP (vka_gmem.h), eliminating the 13-step binary search.
//
// Safe fallback to the original GMEM_MAP helper F(...) whenever:
// - the access straddles a 4 KiB page boundary: (lo & 4095) > 4096 - byte_size
// - the guest address is >= 2^40 (hi >= 256)
// - the L2 page entry carries VKA_GMEM_PT_FALLBACK (bit 31: unaligned/partial page, BDA >= 2^50, overlapping pools, or chunk past VKA_GMEM_MAX_NODES).
//
// For stores (STG), the L2 entry carries the exact 13-bit GMEM_MAP entry index (bits 30..18) so the write-log bitmap (vka_gml.h) is updated on every
// mapped page-cache miss (read-before-atomicOr, identical to GlobalToStorage.cs) and preserved on every same-page cache hit; unmapped stores return in O(1)
// without touching glog or guest memory. Works across all shader stages (VS, FS, CS, GS, TS, MS) and both with and without vka_spv_rawload / vka_spv_rawgroup.
enum {
    RP_KIND_RUN = 1,    // scalar u32/i32 load or cache_raw_loads 1..4-word uvec4 run
    RP_KIND_WIDE = 2,   // uvec2/uvec4 vector load storing words 1..N-1 to a Private array
    RP_KIND_STORE = 3,  // 32-bit raw store with bitmap GMEM_LOG
    RP_MAX_CONST = 64,
    RP_OpBitwiseOr = 197,
    RP_OpULessThanEqual = 178,
    RP_OpINotEqual = 171,
    RP_OpAtomicOr = 241,
};

typedef struct {
    uint32_t fn, ftype, ret, pt[3];
    uint32_t tb, tp, c0, tb_el;
    uint32_t lb, ltp, lc0, l_el, l_scope, l_sem;
    uint32_t pptr, vty, mem[4], nmem;
    uint32_t member_pt, member_c0;
    uint32_t addr_v2, addr_u64;
    uint32_t arr, stp[4], stj[4], stc[4];
    uint32_t ret_comp;
    int nst;
    uint32_t nwords, byte_size;
    int kind, ret_vec;
    uint32_t priv[8]; int npriv;
    uint32_t wrapper;
    int retargets;
} rp_fn;

typedef struct {
    rg_t rg;
    uint32_t ctrue, cfalse, v4u, v4u_zero;
    uint32_t cval[RP_MAX_CONST], cid[RP_MAX_CONST];
    int nc;
    uint32_t lk[4], sk[4];   // Private 1-entry 4 KiB caches: {page_lo, hi, dev_lo, dev_hi}
    int has_lk, has_sk;
} rp_ctx;

static uint32_t rp_const(rp_ctx *c, uint32_t v) {
    for (int i = 0; i < c->nc; i++) if (c->cval[i] == v) return c->cid[i];
    uint32_t id = rg_const(&c->rg, v);
    if (c->nc < RP_MAX_CONST) { c->cval[c->nc] = v; c->cid[c->nc++] = id; }
    return id;
}
static uint32_t rp_bits(const rl_mod *m, uint32_t id) {
    for (int k = 0; k < 8 && (rl_op(m, id) == OpBitcast || rl_op(m, id) == OpCopyObject); k++) id = rl_w(m, id, 3);
    return id;
}
static int rp_cval(const rl_mod *m, uint32_t id, uint32_t *out) {
    id = rp_bits(m, id);
    if (rl_op(m, id) == OpConstant && rl_i32(m, rl_w(m, id, 1))) { *out = rl_w(m, id, 3); return 1; }
    if (rl_op(m, id) == OpConstantNull && rl_i32(m, rl_w(m, id, 1))) { *out = 0; return 1; }
    return 0;
}
static int rp_is_zero(const rl_mod *m, uint32_t id) { uint32_t v; return rp_cval(m, id, &v) && v == 0; }
static int rp_vn_u32(const rl_mod *m, uint32_t t, uint32_t *n) {
    if (rl_op(m, t) == OpTypeVector && rl_i32(m, rl_w(m, t, 2)) && (rl_w(m, t, 3) == 2 || rl_w(m, t, 3) == 4)) { *n = rl_w(m, t, 3); return 1; }
    return 0;
}
static uint32_t rp_load_tb(rp_ctx *c, const rp_fn *f, uint32_t idx) {
    rg_t *s = &c->rg; uint32_t p = s->nb++, r = s->nb++;
    RGE(&s->f, RGI(6, OpAccessChain), f->tp, p, f->tb, f->c0, idx, RGI(4, OpLoad), f->tb_el, r, p);
    if (f->tb_el != s->u32) { uint32_t b = s->nb++; RGE(&s->f, RGI(4, OpBitcast), s->u32, b, r); r = b; }
    return r;
}

static int rp_is_pconv(const rl_mod *m, const uint32_t *x) {
    uint32_t op = x[0] & 0xffff;
    if (op == OpConvertUToPtr) return (x[0] >> 16) == 4 && rl_op(m, x[1]) == OpTypePointer && rl_w(m, x[1], 2) == SCPhysicalStorageBuffer;
    if (op == OpBitcast && (x[0] >> 16) == 4 && rl_op(m, x[1]) == OpTypePointer && rl_w(m, x[1], 2) == SCPhysicalStorageBuffer) {
        uint32_t src_t = rl_w(m, x[3], 1);
        return rl_op(m, src_t) == OpTypeVector && rl_w(m, src_t, 3) == 2 && rl_i32(m, rl_w(m, src_t, 2));
    }
    return 0;
}

// Extract (addr_v2, addr_u64) from an OpConvertUToPtr (or direct OpBitcast from uvec2/ivec2 to PhysicalStorageBuffer pointer)
static int rp_ptr_shape(const rl_mod *m, size_t conv, uint32_t *v2_out, uint32_t *u64_out) {
    const uint32_t *x = m->w + conv; uint32_t op = x[0] & 0xffff;
    if ((op != OpConvertUToPtr && op != OpBitcast) || (x[0] >> 16) != 4) return 0;
    uint32_t src = x[3], u64 = 0;
    if (op == OpConvertUToPtr) {
        if (rl_op(m, src) != OpBitcast) return 0;
        u64 = rl_w(m, src, 1);
        if (rl_op(m, u64) != OpTypeInt || rl_w(m, u64, 2) != 64) return 0;
        src = rl_w(m, src, 3);
    }
    while (rl_op(m, src) == OpCopyObject) src = rl_w(m, src, 3);
    if (rl_op(m, src) != OpCompositeConstruct || (rl_w(m, src, 0) >> 16) != 5) return 0;
    uint32_t v2 = rl_w(m, src, 1);
    if (rl_op(m, v2) != OpTypeVector || rl_w(m, v2, 3) != 2 || !rl_i32(m, rl_w(m, v2, 2))) return 0;
    *v2_out = v2; *u64_out = u64; return 1;
}

// Emit a physical pointer to (ah:al) matching f's pointer construction (keeps Int64 / non-Int64 lowering intact)
static uint32_t rp_make_ptr(rp_ctx *c, const rp_fn *f, uint32_t al, uint32_t ah) {
    rg_t *s = &c->rg; uint32_t ev = rl_w(&s->m, f->addr_v2, 2);
    if (ev != s->u32) {
        uint32_t a0 = s->nb++, a1 = s->nb++;
        RGE(&s->f, RGI(4, OpBitcast), ev, a0, al, RGI(4, OpBitcast), ev, a1, ah);
        al = a0; ah = a1;
    }
    uint32_t v = s->nb++; RGE(&s->f, RGI(5, OpCompositeConstruct), f->addr_v2, v, al, ah);
    if (f->addr_u64) {
        uint32_t u = s->nb++, p = s->nb++;
        RGE(&s->f, RGI(4, OpBitcast), f->addr_u64, u, v, RGI(4, OpConvertUToPtr), f->pptr, p, u);
        v = p;
    } else {
        uint32_t p = s->nb++;
        RGE(&s->f, RGI(4, OpBitcast), f->pptr, p, v);
        v = p;
    }
    if (f->member_pt) {
        uint32_t mp = s->nb++;
        RGE(&s->f, RGI(5, OpAccessChain), f->member_pt, mp, v, f->member_c0);
        v = mp;
    }
    return v;
}

// Inspect a GMEM_MAP table read [tb, 0, base + word_k] -> returns base (or 0 if not matching word_k)
static uint32_t rp_tb_word(const rl_mod *m, uint32_t id, uint32_t tb, uint32_t want_k) {
    id = rp_bits(m, id);
    if (rl_op(m, id) != OpLoad) return 0;
    uint32_t ac = rl_w(m, id, 3);
    if (rl_op(m, ac) != OpAccessChain || (rl_w(m, ac, 0) >> 16) != 6 || rl_w(m, ac, 3) != tb) return 0;
    uint32_t idx = rp_bits(m, rl_w(m, ac, 5));
    if (rl_op(m, idx) != OpIAdd) return 0;
    for (int j = 0; j < 2; j++) {
        uint32_t k = 0;
        if (rp_cval(m, rl_w(m, idx, 3 + j), &k) && k == want_k) return rp_bits(m, rl_w(m, idx, 4 - j));
    }
    return 0;
}

static uint32_t rp_unwrap_sink(const rl_mod *m, uint32_t id, uint32_t tb, uint32_t sink_w) {
    id = rp_bits(m, id);
    if (rl_op(m, id) != OpSelect) return id;
    uint32_t fval = rp_bits(m, rl_w(m, id, 5));
    if (rl_op(m, fval) == OpLoad) {
        uint32_t ac = rl_w(m, fval, 3), k = 0;
        if (rl_op(m, ac) == OpAccessChain && (rl_w(m, ac, 0) >> 16) == 6 && rl_w(m, ac, 3) == tb && rp_cval(m, rl_w(m, ac, 5), &k) && k == sink_w)
            return rp_bits(m, rl_w(m, id, 4));
    }
    return id;
}

static int rp_same_val(const rl_mod *m, uint32_t a, uint32_t b) {
    a = rp_bits(m, a); b = rp_bits(m, b);
    if (a == b) return 1;
    uint32_t oa = rl_op(m, a), ob = rl_op(m, b);
    if (oa != ob) return 0;
    if (oa == OpLoad && rl_w(m, a, 3) == rl_w(m, b, 3)) return 1;
    if ((oa == RL_IMul || oa == PF_ShiftLeftLogical) && (rl_w(m, a, 0) >> 16) == 5 && (rl_w(m, b, 0) >> 16) == 5) {
        uint32_t a0 = rp_bits(m, rl_w(m, a, 3)), a1 = rp_bits(m, rl_w(m, a, 4)), b0 = rp_bits(m, rl_w(m, b, 3)), b1 = rp_bits(m, rl_w(m, b, 4));
        uint32_t ca = 0, cb = 0;
        if (rp_same_val(m, a0, b0) && (a1 == b1 || (rp_cval(m, a1, &ca) && rp_cval(m, b1, &cb) && ca == cb))) return 1;
        if (oa == RL_IMul && rp_same_val(m, a0, b1) && (a1 == b0 || (rp_cval(m, a1, &ca) && rp_cval(m, b0, &cb) && ca == cb))) return 1;
    }
    return 0;
}

// Verify conv's address words are (plo + tb[base+4], phi + tb[base+5] + carry(hl < plo)) -> returns base (entry*8), or 0
static uint32_t rp_check_gmem_addr(const rl_mod *m, size_t conv, uint32_t plo, uint32_t phi, uint32_t tb) {
    uint32_t src = m->w[conv + 3];
    if ((m->w[conv] & 0xffff) == OpConvertUToPtr) { if (rl_op(m, src) != OpBitcast) return 0; src = rl_w(m, src, 3); }
    while (rl_op(m, src) == OpCopyObject) src = rl_w(m, src, 3);
    if (rl_op(m, src) != OpCompositeConstruct || (rl_w(m, src, 0) >> 16) != 5) return 0;
    uint32_t hl = rp_unwrap_sink(m, rl_w(m, src, 3), tb, 6), hh = rp_unwrap_sink(m, rl_w(m, src, 4), tb, 7);
    if (rl_op(m, hl) != OpIAdd || rl_op(m, hh) != OpIAdd) return 0;
    uint32_t base = 0;
    for (int j = 0; j < 2 && !base; j++) {
        uint32_t a = rp_bits(m, rl_w(m, hl, 3 + j)), b = rp_bits(m, rl_w(m, hl, 4 - j));
        if (a == plo) base = rp_tb_word(m, b, tb, 4);
    }
    if (!base) return 0;
    // Collect the 3 additive terms of hh (phi, tb[base+5], carry)
    uint32_t terms[3]; int nt = 0;
    uint32_t ha = rp_bits(m, rl_w(m, hh, 3)), hb = rp_bits(m, rl_w(m, hh, 4));
    if (rl_op(m, ha) == OpIAdd) { terms[nt++] = rp_bits(m, rl_w(m, ha, 3)); terms[nt++] = rp_bits(m, rl_w(m, ha, 4)); terms[nt++] = hb; }
    else if (rl_op(m, hb) == OpIAdd) { terms[nt++] = ha; terms[nt++] = rp_bits(m, rl_w(m, hb, 3)); terms[nt++] = rp_bits(m, rl_w(m, hb, 4)); }
    else return 0;
    int got_hi = 0, got_dhi = 0, got_cy = 0;
    for (int j = 0; j < 3; j++) {
        uint32_t t = terms[j];
        if (!got_hi && t == phi) { got_hi = 1; continue; }
        uint32_t b5 = !got_dhi ? rp_tb_word(m, t, tb, 5) : 0;
        if (b5 && rp_same_val(m, b5, base)) { got_dhi = 1; continue; }
        if (!got_cy && rl_op(m, t) == OpSelect) {
            uint32_t c1 = 0, c0 = 1, cond = rl_w(m, t, 3), cop = rl_op(m, cond);
            int is_carry = (cop == RL_ULessThan && rp_bits(m, rl_w(m, cond, 3)) == hl && rp_bits(m, rl_w(m, cond, 4)) == plo) ||
                           (cop == RL_UGreaterThan && rp_bits(m, rl_w(m, cond, 3)) == plo && rp_bits(m, rl_w(m, cond, 4)) == hl);
            if (rp_cval(m, rl_w(m, t, 4), &c1) && c1 == 1 && rp_cval(m, rl_w(m, t, 5), &c0) && c0 == 0 && is_carry) { got_cy = 1; continue; }
        }
    }
    return got_hi && got_dhi && got_cy ? base : 0;
}

// Simulate an rg_shape function's hot block [h0, h1) for 1..4 consecutive word loads (cache_raw_loads) and prove address_j == addr + delta + 4*j
static int rp_verify_run(rg_t *s, const rg_fn *h, uint32_t *nc_out, size_t convs[4], size_t loads[4]) {
    const rl_mod *m = &s->m; const uint32_t *w = m->w;
    uint32_t nc = 0, nl = 0;
    for (size_t i = h->h0; i < h->h1; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == OpConvertUToPtr) { if (nc == 4) return 0; convs[nc++] = i; }
        else if (op == OpLoad) { if (nl == 4 || !rl_i32(m, w[i + 1])) return 0; loads[nl++] = i; }
    }
    if (!nc || nc != nl) return 0;
    static const uint32_t K[2][6] = {{0x1000, 5, 0x9000, 7, 0xfffff000, 0x123}, {0xfffff000, 4, 0x2000, 5, 0x2000, 0x40}};
    static const struct { uint8_t e; uint32_t lo, hi; } T[] = {{0, 0x1000, 5}, {0, 0x8f00, 7}, {1, 0xfffff000, 4}, {1, 0x1000, 5}};
    int ok = 1;
    for (size_t ti = 0; ti < sizeof T / sizeof *T && ok; ti++) {
        const uint32_t *k = K[T[ti].e]; uint32_t *v = s->map, nk = 0, seen_c = 0;
        v[h->plo] = T[ti].lo; v[h->phi] = T[ti].hi;
        for (int part = 0; part < 2 && ok; part++) {
            for (size_t i = part ? h->h0 : h->e0, end = part ? h->h1 : h->e1; i < end && ok; i += w[i] >> 16) {
                const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, a[3] = {0}, r = 0;
                if (op == OpConvertUToPtr) {
                    uint32_t c = x[3]; while (rl_op(m, c) == OpBitcast) c = rl_w(m, c, 3);
                    if (rl_op(m, c) != OpCompositeConstruct || (rl_w(m, c, 0) >> 16) != 5) { ok = 0; break; }
                    uint64_t want = ((uint64_t)T[ti].hi << 32 | T[ti].lo) + ((uint64_t)k[5] << 32 | k[4]) + 4ull * seen_c;
                    if (v[rl_w(m, c, 3)] != (uint32_t)want || v[rl_w(m, c, 4)] != (uint32_t)(want >> 32)) { ok = 0; break; }
                    seen_c++; continue;
                }
                if (op == OpCompositeConstruct || op == OpAccessChain || (part && op == OpLoad)) continue;
                for (uint32_t j = 0; j < 3 && j + 3 < (x[0] >> 16); j++) a[j] = rl_op(m, x[j + 3]) == OpConstant ? rl_w(m, x[j + 3], 3) : v[x[j + 3]];
                switch (op) {
                case OpLoad: if (nk == 6) { ok = 0; break; } r = k[nk++]; break;
                case OpBitcast: case OpCopyObject: r = a[0]; break;
                case OpIAdd: r = a[0] + a[1]; break;
                case OpSelect: r = a[0] ? a[1] : a[2]; break;
                case OpIEqual: r = a[0] == a[1]; break;
                case RL_LogicalOr: r = a[0] | a[1]; break;
                case RL_LogicalAnd: r = a[0] & a[1]; break;
                case RL_UGreaterThan: r = a[0] > a[1]; break;
                case RL_UGreaterThanEqual: r = a[0] >= a[1]; break;
                case RL_ULessThan: r = a[0] < a[1]; break;
                case RP_OpULessThanEqual: r = a[0] <= a[1]; break;
                default: ok = 0; break;
                }
                if (ok) v[x[2]] = r;
            }
        }
        if (seen_c != nc) ok = 0;
    }
    memset(s->map, 0, m->bound * sizeof *s->map);
    if (!ok) return 0;
    // Check that h->val is uvec4(load[0], ..., load[nc-1], 0...) or scalar load[0]
    if (rl_v4u(m, h->ret)) {
        if (rl_op(m, h->val) != OpCompositeConstruct || (rl_w(m, h->val, 0) >> 16) != 7) return 0;
        for (uint32_t j = 0; j < 4; j++) {
            uint32_t elem = rp_bits(m, rl_w(m, h->val, 3 + j));
            if (j < nc) { if (elem != w[loads[j] + 2]) return 0; }
            else if (!rp_is_zero(m, elem)) return 0;
        }
    } else if (nc != 1 || rp_bits(m, h->val) != w[loads[0] + 2]) return 0;
    *nc_out = nc; return 1;
}

// Check if load's physical pointer is either direct or through struct{word} member 0; record pptr, vty, member_pt, member_c0, mem operands
static int rp_phys_target(const rl_mod *m, size_t conv, size_t access_ins, uint32_t ptr_op, rp_fn *f, int is_store) {
    const uint32_t *w = m->w; uint32_t cptr = w[conv + 2], pptr = w[conv + 1];
    if (!rp_ptr_shape(m, conv, &f->addr_v2, &f->addr_u64)) return 0;
    uint32_t pt = rl_pointee(m, pptr, SCPhysicalStorageBuffer);
    if (!pt) return 0;
    f->pptr = pptr; f->member_pt = 0; f->member_c0 = 0;
    if (ptr_op != cptr) {
        if (rl_op(m, pt) != OpTypeStruct || rl_op(m, ptr_op) != OpAccessChain || (rl_w(m, ptr_op, 0) >> 16) != 5 || rl_w(m, ptr_op, 3) != cptr || !rp_is_zero(m, rl_w(m, ptr_op, 4))) return 0;
        f->member_pt = rl_w(m, ptr_op, 1); f->member_c0 = rl_w(m, ptr_op, 4);
        pt = rl_pointee(m, f->member_pt, SCPhysicalStorageBuffer);
        if (!pt) return 0;
    }
    f->vty = pt;
    uint32_t len = w[access_ins] >> 16, base_len = is_store ? 3 : 4;
    if (len < base_len || len - base_len > 4) return 0;
    f->nmem = len - base_len;
    if (f->nmem) memcpy(f->mem, w + access_ins + base_len, f->nmem * 4);
    return 1;
}

// Analyse an rg_shape function (cache_raw_loads 1..4 word run, or vka_spv_rawload wide uvec2/uvec4)
static int rp_from_rg(rg_t *s, size_t a, size_t e, rp_fn *f) {
    rg_fn h; if (!rg_shape(s, a, e, &h) || !h.tb) return 0;
    const rl_mod *m = &s->m; const uint32_t *w = m->w;
    memset(f, 0, sizeof *f);
    f->fn = h.fn; f->ftype = w[a + 4]; f->ret = h.ret; f->pt[0] = h.pt[0]; f->pt[1] = h.pt[1];
    f->tb = h.tb; f->tp = h.tp; f->c0 = h.c0; f->tb_el = rl_pointee(m, h.tp, rl_gvar(m, h.tb));
    if (!rl_i32(m, f->tb_el)) return 0;
    memcpy(f->priv, h.kept, sizeof h.kept); f->npriv = 6;
    if (!h.nst) {
        size_t convs[4], loads[4]; uint32_t nc = 0;
        if (rp_verify_run(s, &h, &nc, convs, loads)) {
            if (!rp_phys_target(m, convs[0], loads[0], w[loads[0] + 3], f, 0) || !rl_i32(m, f->vty)) return 0;
            for (uint32_t j = 1; j < nc; j++) {
                rp_fn tmp = {0};
                if (!rp_phys_target(m, convs[j], loads[j], w[loads[j] + 3], &tmp, 0) || tmp.pptr != f->pptr || tmp.vty != f->vty || tmp.nmem != f->nmem || memcmp(tmp.mem, f->mem, f->nmem * 4)) return 0;
            }
            f->kind = RP_KIND_RUN; f->ret_vec = rl_v4u(m, f->ret); f->nwords = nc; f->byte_size = nc * 4u;
            return 1;
        }
        // Also support a direct uvec2/uvec4-returning rg_shape helper (no Private array stores)
        size_t conv = 0, ld = 0; int ncu = 0, nld = 0; uint32_t vc = 0;
        for (size_t i = h.h0; i < h.h1; i += w[i] >> 16) {
            uint32_t op = w[i] & 0xffff;
            if (op == OpConvertUToPtr) { ncu++; conv = i; }
            else if (op == OpLoad) { nld++; ld = i; }
        }
        if (ncu != 1 || nld != 1 || !rp_phys_target(m, conv, ld, w[ld + 3], f, 0) || !rp_vn_u32(m, f->vty, &vc)) return 0;
        uint32_t rvc = 0;
        if (!rp_vn_u32(m, f->ret, &rvc) || rvc != vc || rp_bits(m, h.val) != w[ld + 2]) return 0;
        f->kind = RP_KIND_WIDE; f->ret_vec = 1; f->byte_size = vc * 4u;
        return 1;
    }
    // Wide vector load (uvec2 or uvec4): 1 OpConvertUToPtr, 1 OpLoad of vector, components stored to h.arr and one returned
    size_t conv = 0, ld = 0; int ncu = 0, nld = 0;
    for (size_t i = h.h0; i < h.h1; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == OpConvertUToPtr) { ncu++; conv = i; }
        else if (op == OpLoad) { nld++; ld = i; }
    }
    uint32_t vc = 0;
    if (ncu != 1 || nld != 1 || !rl_i32(m, f->ret) || !rp_phys_target(m, conv, ld, w[ld + 3], f, 0) || !rp_vn_u32(m, f->vty, &vc)) return 0;
    uint32_t lv = w[ld + 2];
    uint32_t rv = rp_bits(m, h.val);
    if (rl_op(m, rv) != RL_CompositeExtract || (rl_w(m, rv, 0) >> 16) != 5 || rl_w(m, rv, 3) != lv || rl_w(m, rv, 4) >= vc) return 0;
    f->ret_comp = rl_w(m, rv, 4); f->arr = h.arr; f->nst = h.nst;
    for (int q = 0; q < h.nst; q++) {
        uint32_t sv = rp_bits(m, h.stv[q]);
        if (rl_op(m, sv) != RL_CompositeExtract || (rl_w(m, sv, 0) >> 16) != 5 || rl_w(m, sv, 3) != lv || rl_w(m, sv, 4) >= vc) return 0;
        f->stp[q] = h.stp[q]; f->stj[q] = h.stj[q]; f->stc[q] = rl_w(m, sv, 4);
    }
    f->kind = RP_KIND_WIDE; f->byte_size = vc * 4u;
    return 1;
}

// Extract constant vector component index of lv (either OpCompositeExtract(lv, k) or OpLoad(OpAccessChain(qvar, k)))
static int rp_vec_comp(const rl_mod *m, uint32_t id, uint32_t lv, uint32_t qvar, uint32_t vc, uint32_t *comp_out) {
    id = rp_bits(m, id);
    if (rl_op(m, id) == RL_CompositeExtract && (rl_w(m, id, 0) >> 16) == 5 && rl_w(m, id, 3) == lv && rl_w(m, id, 4) < vc) {
        *comp_out = rl_w(m, id, 4); return 1;
    }
    if (qvar && rl_op(m, id) == OpLoad) {
        uint32_t ac = rl_w(m, id, 3), k = 0;
        if (rl_op(m, ac) == OpAccessChain && (rl_w(m, ac, 0) >> 16) == 5 && rl_w(m, ac, 3) == qvar && rp_cval(m, rl_w(m, ac, 4), &k) && k < vc) {
            *comp_out = k; return 1;
        }
    }
    return 0;
}

// Analyse a direct GlobalToStorage raw load helper (u32, uvec2, or uvec4 without cache_raw_loads / vka_spv_rawload)
static int rp_direct_load(rg_t *s, size_t a, size_t e, rp_fn *f) {
    const rl_mod *m = &s->m; const uint32_t *w = m->w; size_t body = 0; uint32_t pt[2], rvc = 0;
    int ret_is_vec = rp_vn_u32(m, w[a + 1], &rvc);
    if ((w[a] >> 16) != 5 || rl_params(m, a, e, pt, &body) != 2 || (!rl_i32(m, w[a + 1]) && !ret_is_vec) || !rl_i32(m, pt[0]) || !rl_i32(m, pt[1])) return 0;
    uint32_t plo = w[a + 7], phi = w[a + 10];
    size_t conv = 0, ld = 0; int ncu = 0, nld = 0, nch = 0; uint32_t tb = 0, tp = 0, c0 = 0;
    for (size_t i = body; i < e; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == OpFunctionCall || op == OpCopyMemory || op == OpCopyMemorySized || op == OpImageWrite || (op >= RL_AtomicLoad && op <= RL_AtomicXor) ||
            op == RL_ControlBarrier || op == RL_MemoryBarrier || op == OpKill || (op >= RL_EmitVertex && op <= RL_EndStreamPrimitive)) return 0;
        if (rp_is_pconv(m, x)) { ncu++; conv = i; }
        else if (op == OpLoad && rg_class(m, x[3]) == SCPhysicalStorageBuffer) { if (!rg_plain(x)) return 0; nld++; ld = i; }
        else if (op == OpStore) {
            uint32_t p = x[1]; if (rl_op(m, p) == OpAccessChain || rl_op(m, p) == OpInBoundsAccessChain) p = rl_w(m, p, 3);
            uint32_t sc = rl_op(m, p) == OpVariable ? rl_w(m, p, 3) : ~0u;
            if (sc != SCPrivate && sc != RL_SCFunction) return 0;
        } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4) {
            uint32_t sc = rl_gvar(m, x[3]);
            if (sc != SCUniform && sc != SCStorageBuffer) continue;
            if (!tb) { tb = x[3]; tp = x[1]; c0 = len >= 5 ? x[4] : 0; }
            if (op != OpAccessChain || len != 6 || x[3] != tb || x[1] != tp || !rp_is_zero(m, x[4])) return 0;
            nch++;
        }
    }
    if (ncu != 1 || nld != 1 || nch < 6 || !tb) return 0;
    uint32_t tb_el = rl_pointee(m, tp, rl_gvar(m, tb)); if (!rl_i32(m, tb_el)) return 0;
    if (!rp_check_gmem_addr(m, conv, plo, phi, tb)) return 0;
    memset(f, 0, sizeof *f);
    if (!rp_phys_target(m, conv, ld, w[ld + 3], f, 0)) return 0;
    f->fn = w[a + 2]; f->ftype = w[a + 4]; f->ret = w[a + 1]; f->pt[0] = pt[0]; f->pt[1] = pt[1];
    f->tb = tb; f->tp = tp; f->c0 = c0; f->tb_el = tb_el;
    uint32_t lv = w[ld + 2], vc = 0; int is_vec = rp_vn_u32(m, f->vty, &vc);
    if (!is_vec && !rl_i32(m, f->vty)) return 0;
    if (ret_is_vec && (!is_vec || rvc != vc)) return 0;
    // Detect optional Function local vector variable storing lv in ld's block (e.g. glslang `uvec4 q = Vec4(...).v`)
    size_t bs = body; for (size_t i = body; i <= ld; i += w[i] >> 16) if ((w[i] & 0xffff) == OpLabel) bs = i;
    uint32_t qvar = 0;
    if (is_vec) {
        for (size_t i = ld + (w[ld] >> 16); i < e && !is_term(w[i] & 0xffff); i += w[i] >> 16) {
            if ((w[i] & 0xffff) == OpStore && rl_op(m, w[i + 1]) == OpVariable && rl_w(m, w[i + 1], 3) == RL_SCFunction && rp_bits(m, w[i + 2]) == lv) {
                qvar = w[i + 1]; break;
            }
        }
    }
    // Check load's block stores (for vector loads) and all returns (loaded word/vector or 0 only)
    int got_load_ret = 0, got_ret = 0;
    for (size_t i = body; i < e; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
        if (op == OpReturnValue) {
            got_ret++;
            uint32_t rv = rp_bits(m, x[1]);
            if (rl_op(m, rv) == OpSelect && (rp_is_zero(m, rl_w(m, rv, 5)) || rl_op(m, rl_w(m, rv, 5)) == OpConstantNull)) rv = rp_bits(m, rl_w(m, rv, 4));
            if (rp_is_zero(m, rv) || rl_op(m, rv) == OpConstantNull) continue;
            if (ret_is_vec && rl_op(m, rv) == OpConstantComposite) {
                int allz = 1; for (uint32_t k = 3; k < (rl_w(m, rv, 0) >> 16); k++) allz &= rp_is_zero(m, rl_w(m, rv, k));
                if (allz) continue;
            }
            if (!is_vec || ret_is_vec) { if (rv != lv) return 0; got_load_ret = 1; }
            else {
                uint32_t rc = 0;
                if (!rp_vec_comp(m, rv, lv, qvar, vc, &rc)) return 0;
                f->ret_comp = rc; got_load_ret = 1;
            }
        }
    }
    if (!got_ret || !got_load_ret) return 0;
    if (is_vec && ret_is_vec) {
        f->kind = RP_KIND_WIDE; f->ret_vec = 1; f->byte_size = vc * 4u;
    } else if (is_vec) {
        for (size_t i = bs; i < e && !is_term(w[i] & 0xffff); i += w[i] >> 16) {
            const uint32_t *x = w + i; if ((x[0] & 0xffff) != OpStore) continue;
            uint32_t p = x[1];
            if (rg_class(m, p) == RL_SCFunction) continue;
            uint32_t base = rl_w(m, p, 3), sc = 0;
            if (rl_op(m, p) != OpAccessChain || (rl_w(m, p, 0) >> 16) != 5 || rl_gvar(m, base) != SCPrivate || rl_op(m, rl_w(m, p, 4)) != OpConstant ||
                !rl_i32(m, rl_pointee(m, rl_w(m, p, 1), SCPrivate)) || (f->arr && f->arr != base) || f->nst == 4) return 0;
            if (!rp_vec_comp(m, x[2], lv, qvar, vc, &sc)) return 0;
            f->arr = base; f->stp[f->nst] = rl_w(m, p, 1); f->stj[f->nst] = rl_w(m, p, 4); f->stc[f->nst++] = sc;
        }
        if ((uint32_t)f->nst != vc - 1u) return 0;
        f->kind = RP_KIND_WIDE; f->byte_size = vc * 4u;
    } else {
        f->kind = RP_KIND_RUN; f->ret_vec = 0; f->nwords = 1; f->byte_size = 4;
    }
    // Record Private cache variables of F (e.g. g_last) so wrappers like vka_spv_rawload keep calling F
    uint32_t pv[16], pl[16], ps[16]; int npv = 0;
    for (size_t i = body; i < e; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
        uint32_t v = op == OpLoad ? x[3] : op == OpStore ? x[1] : 0;
        if (!v || rl_gvar(m, v) != SCPrivate || !rl_i32(m, rl_pointee(m, rl_w(m, v, 1), SCPrivate))) continue;
        int k = 0; while (k < npv && pv[k] != v) k++;
        if (k == npv) { if (npv == 16) break; pv[npv] = v; pl[npv] = ps[npv] = 0; npv++; }
        if (op == OpLoad) pl[k]++; else ps[k]++;
    }
    for (int k = 0; k < npv && f->npriv < 8; k++) if (pl[k] && ps[k]) f->priv[f->npriv++] = pv[k];
    return 1;
}

// Analyse a direct GlobalToStorage 32-bit raw store helper (void gstore(lo, hi, val) with bitmap GMEM_LOG)
static int rp_direct_store(rg_t *s, size_t a, size_t e, rp_fn *f) {
    const rl_mod *m = &s->m; const uint32_t *w = m->w; size_t body = 0;
    if ((w[a] >> 16) != 5 || w[a + 1] != s->tvoid) return 0;
    uint32_t pt[3] = {0}, pid[3] = {0}; int np = 0;
    for (body = a + (w[a] >> 16); body < e && (w[body] & 0xffff) == OpFunctionParameter; body += w[body] >> 16) {
        if (np < 3) { pt[np] = w[body + 1]; pid[np] = w[body + 2]; }
        np++;
    }
    if (np != 3 || !rl_i32(m, pt[0]) || !rl_i32(m, pt[1]) || !rl_i32(m, pt[2])) return 0;
    size_t conv = 0, st = 0, aor = 0; int ncu = 0, nst = 0, naor = 0, nch = 0;
    uint32_t tb = 0, tp = 0, c0 = 0, lb = 0, ltp = 0, lc0 = 0;
    for (size_t i = body; i < e; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == OpFunctionCall || op == OpCopyMemory || op == OpCopyMemorySized || op == OpImageWrite ||
            op == RL_ControlBarrier || op == RL_MemoryBarrier || op == OpKill || (op >= RL_EmitVertex && op <= RL_EndStreamPrimitive)) return 0;
        if (op >= RL_AtomicLoad && op <= RL_AtomicXor) {
            if (op == RP_OpAtomicOr && len == 7) { naor++; aor = i; continue; }
            return 0;   // reject CAS (old page-hash log or small-int store loop) and any other atomic
        }
        if (rp_is_pconv(m, x)) { ncu++; conv = i; }
        else if (op == OpLoad && rg_class(m, x[3]) == SCPhysicalStorageBuffer) return 0;
        else if (op == OpStore) {
            uint32_t sc = rg_class(m, x[1]);
            if (sc == SCPhysicalStorageBuffer) { nst++; st = i; }
            else if (sc != SCPrivate && sc != RL_SCFunction) return 0;
        }
    }
    if (ncu != 1 || nst != 1 || naor != 1) return 0;
    // Identify lb (the buffer OpAtomicOr writes) and tb (the one other Uniform/StorageBuffer read as [tb, 0, word])
    uint32_t ap = w[aor + 3];
    if (rl_op(m, ap) != OpAccessChain || (rl_w(m, ap, 0) >> 16) != 6 || rl_gvar(m, rl_w(m, ap, 3)) != SCStorageBuffer || !rp_is_zero(m, rl_w(m, ap, 4))) return 0;
    lb = rl_w(m, ap, 3); ltp = rl_w(m, ap, 1); lc0 = rl_w(m, ap, 4);
    uint32_t l_el = rl_pointee(m, ltp, SCStorageBuffer); if (!rl_i32(m, l_el)) return 0;
    for (size_t i = body; i < e; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if ((op != OpAccessChain && op != OpInBoundsAccessChain) || len < 4) continue;
        uint32_t sc = rl_gvar(m, x[3]);
        if ((sc != SCUniform && sc != SCStorageBuffer) || x[3] == lb) continue;
        if (!tb) { tb = x[3]; tp = x[1]; c0 = len >= 5 ? x[4] : 0; }
        if (op != OpAccessChain || len != 6 || x[3] != tb || x[1] != tp || !rp_is_zero(m, x[4])) return 0;
        nch++;
    }
    if (!tb || nch < 6) return 0;
    uint32_t tb_el = rl_pointee(m, tp, rl_gvar(m, tb)); if (!rl_i32(m, tb_el)) return 0;
    // Verify the stored value is param 2 (through bitcasts only) and the physical address is (lo, hi) + tb[base].delta
    if (rp_bits(m, w[st + 2]) != pid[2]) return 0;
    if (!rp_check_gmem_addr(m, conv, pid[0], pid[1], tb)) return 0;
    // Verify OpAtomicOr writes a bitmap bit: word = sel >> 5, value = (1 << (sel & 31)) (optionally wrapped in OpSelect(..., bit, 0))
    uint32_t lw = rp_bits(m, rl_w(m, ap, 5)), lval = rp_bits(m, w[aor + 6]), c5 = 0, c1 = 0, c31 = 0;
    if (rl_op(m, lval) == OpSelect && rp_is_zero(m, rl_w(m, lval, 5))) lval = rp_bits(m, rl_w(m, lval, 4));
    if ((rl_op(m, lw) != PF_ShiftRightLogical && rl_op(m, lw) != 195) || !rp_cval(m, rl_w(m, lw, 4), &c5) || c5 != 5) return 0;
    if (rl_op(m, lval) != PF_ShiftLeftLogical || !rp_cval(m, rl_w(m, lval, 3), &c1) || c1 != 1) return 0;
    uint32_t sh = rp_bits(m, rl_w(m, lval, 4));
    if (rl_op(m, sh) != RL_BitwiseAnd) return 0;
    uint32_t sel_b = 0;
    for (int j = 0; j < 2 && !sel_b; j++) if (rp_cval(m, rl_w(m, sh, 3 + j), &c31) && c31 == 31) sel_b = rp_bits(m, rl_w(m, sh, 4 - j));
    if (!sel_b || !rp_same_val(m, sel_b, rl_w(m, lw, 3))) return 0;
    memset(f, 0, sizeof *f);
    if (!rp_phys_target(m, conv, st, w[st + 1], f, 1) || !rl_i32(m, f->vty)) return 0;
    f->fn = w[a + 2]; f->ftype = w[a + 4]; f->ret = s->tvoid;
    f->pt[0] = pt[0]; f->pt[1] = pt[1]; f->pt[2] = pt[2];
    f->tb = tb; f->tp = tp; f->c0 = c0; f->tb_el = tb_el;
    f->lb = lb; f->ltp = ltp; f->lc0 = lc0; f->l_el = l_el;
    f->l_scope = w[aor + 4]; f->l_sem = w[aor + 5];
    f->kind = RP_KIND_STORE; f->byte_size = 4;
    // Record g_last Private variable (if any)
    uint32_t pv[16], pl[16], ps[16]; int npv = 0;
    for (size_t i = body; i < e; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff;
        uint32_t v = op == OpLoad ? x[3] : op == OpStore ? x[1] : 0;
        if (!v || rl_gvar(m, v) != SCPrivate || !rl_i32(m, rl_pointee(m, rl_w(m, v, 1), SCPrivate))) continue;
        int k = 0; while (k < npv && pv[k] != v) k++;
        if (k == npv) { if (npv == 16) break; pv[npv] = v; pl[npv] = ps[npv] = 0; npv++; }
        if (op == OpLoad) pl[k]++; else ps[k]++;
    }
    for (int k = 0; k < npv && f->npriv < 8; k++) if (pl[k] && ps[k]) f->priv[f->npriv++] = pv[k];
    return 1;
}

// Emit O(1) page-table load wrapper P_load(plo, phi) -> f->ret (1 physical load site, 1 fallback call site)
static void rp_emit_load(rp_ctx *c, const rp_fn *f, size_t a) {
    rg_t *s = &c->rg; const uint32_t *w = s->m.w, U = s->u32, B = s->tbool;
    uint32_t plo = s->nb++, phi = s->nb++, lo = plo, hi = phi;
    uint32_t L_ent = s->nb++, L_hit = s->nb++, L_miss = s->nb++, L_pt = s->nb++, L_mend = s->nb++, L_aft = s->nb++, L_ld = s->nb++, L_fb = s->nb++, L_done = s->nb++;
    RGE(&s->f, w[a], f->ret, f->wrapper, w[a + 3], f->ftype, RGI(3, OpFunctionParameter), f->pt[0], plo, RGI(3, OpFunctionParameter), f->pt[1], phi, RGI(2, OpLabel), L_ent);
    if (f->pt[0] != U) { lo = s->nb++; RGE(&s->f, RGI(4, OpBitcast), U, lo, plo); }
    if (f->pt[1] != U) { hi = s->nb++; RGE(&s->f, RGI(4, OpBitcast), U, hi, phi); }
    uint32_t page = rg_op2(s, PF_ShiftRightLogical, U, lo, rp_const(c, 12));
    uint32_t off = rg_op2(s, RL_BitwiseAnd, U, lo, rp_const(c, 4095));
    uint32_t same = rg_op2(s, RP_OpULessThanEqual, B, off, rp_const(c, 4096u - f->byte_size));
    uint32_t k0 = s->nb++, k1 = s->nb++;
    RGE(&s->f, RGI(4, OpLoad), U, k0, c->lk[0], RGI(4, OpLoad), U, k1, c->lk[1]);
    uint32_t hit = rg_op2(s, RL_LogicalAnd, B, same, rg_op2(s, RL_LogicalAnd, B, rg_op2(s, OpIEqual, B, page, k0), rg_op2(s, OpIEqual, B, hi, k1)));
    RGE(&s->f, RGI(3, OpSelectionMerge), L_aft, 0, RGI(4, OpBranchConditional), hit, L_hit, L_miss);
    // L_hit: 1-entry 4 KiB page cache hit -> 0 SSBO loads!
    uint32_t h_dlo = s->nb++, h_dhi = s->nb++;
    RGE(&s->f, RGI(2, OpLabel), L_hit, RGI(4, OpLoad), U, h_dlo, c->lk[2], RGI(4, OpLoad), U, h_dhi, c->lk[3], RGI(2, OpBranch), L_aft);
    // L_miss: check same_page && hi < 256 before indexing L1/L2 page table
    RGE(&s->f, RGI(2, OpLabel), L_miss);
    uint32_t can_pt = rg_op2(s, RL_LogicalAnd, B, same, rg_op2(s, RL_ULessThan, B, hi, rp_const(c, 256)));
    RGE(&s->f, RGI(3, OpSelectionMerge), L_mend, 0, RGI(4, OpBranchConditional), can_pt, L_pt, L_mend);
    // L_pt: 2-level O(1) page table lookup (L1 dir -> L2 {dev_lo, (fb<<31)|(entry<<18)|dev_hi})
    RGE(&s->f, RGI(2, OpLabel), L_pt);
    uint32_t chunk = rg_op2(s, RP_OpBitwiseOr, U, rg_op2(s, PF_ShiftLeftLogical, U, hi, rp_const(c, 32u - VKA_GMEM_CHUNK_BITS)),
                            rg_op2(s, PF_ShiftRightLogical, U, lo, rp_const(c, VKA_GMEM_CHUNK_BITS)));
    uint32_t node = rp_load_tb(c, f, rg_op2(s, OpIAdd, U, chunk, rp_const(c, VKA_GMEM_DIR_AT)));
    uint32_t slot = rg_op2(s, PF_ShiftLeftLogical, U, rg_op2(s, RL_BitwiseAnd, U, page, rp_const(c, VKA_GMEM_NODE_PAGES - 1u)), rp_const(c, 1));
    uint32_t l2 = rg_op2(s, OpIAdd, U, rg_op2(s, OpIAdd, U, node, slot), rp_const(c, VKA_GMEM_PAGES_AT));
    uint32_t w0 = rp_load_tb(c, f, l2), w1 = rp_load_tb(c, f, rg_op2(s, OpIAdd, U, l2, rp_const(c, 1)));
    uint32_t ok_pt = rg_op2(s, OpIEqual, B, rg_op2(s, RL_BitwiseAnd, U, w1, rp_const(c, VKA_GMEM_PT_FALLBACK)), rp_const(c, 0));
    uint32_t dhi_pt = rg_op2(s, RL_BitwiseAnd, U, w1, rp_const(c, VKA_GMEM_PT_HI_MASK));
    uint32_t k2 = s->nb++, k3 = s->nb++;
    RGE(&s->f, RGI(4, OpLoad), U, k2, c->lk[2], RGI(4, OpLoad), U, k3, c->lk[3]);
    RGE(&s->f, RGI(3, OpStore), c->lk[0], rg_sel(s, U, ok_pt, page, k0), RGI(3, OpStore), c->lk[1], rg_sel(s, U, ok_pt, hi, k1),
        RGI(3, OpStore), c->lk[2], rg_sel(s, U, ok_pt, w0, k2), RGI(3, OpStore), c->lk[3], rg_sel(s, U, ok_pt, dhi_pt, k3), RGI(2, OpBranch), L_mend);
    // L_mend & L_aft: merge hit and page-table miss
    uint32_t m_ok = s->nb++, m_dlo = s->nb++, m_dhi = s->nb++, z0 = rp_const(c, 0);
    RGE(&s->f, RGI(2, OpLabel), L_mend, RGI(7, OpPhi), B, m_ok, c->cfalse, L_miss, ok_pt, L_pt,
        RGI(7, OpPhi), U, m_dlo, z0, L_miss, w0, L_pt, RGI(7, OpPhi), U, m_dhi, z0, L_miss, dhi_pt, L_pt, RGI(2, OpBranch), L_aft);
    uint32_t do_pt = s->nb++, dlo = s->nb++, dhi = s->nb++;
    RGE(&s->f, RGI(2, OpLabel), L_aft, RGI(7, OpPhi), B, do_pt, c->ctrue, L_hit, m_ok, L_mend,
        RGI(7, OpPhi), U, dlo, h_dlo, L_hit, m_dlo, L_mend, RGI(7, OpPhi), U, dhi, h_dhi, L_hit, m_dhi, L_mend,
        RGI(3, OpSelectionMerge), L_done, 0, RGI(4, OpBranchConditional), do_pt, L_ld, L_fb);
    // L_ld: direct physical load (all bytes guaranteed inside single 4 KiB page -> dlo | (off + 4*j) never wraps!)
    RGE(&s->f, RGI(2, OpLabel), L_ld);
    uint32_t v_ld = 0;
    if (f->kind == RP_KIND_RUN) {
        uint32_t wv[4] = {z0, z0, z0, z0};
        for (uint32_t j = 0; j < f->nwords; j++) {
            uint32_t oj = j ? rg_op2(s, OpIAdd, U, off, rp_const(c, j * 4u)) : off;
            uint32_t al = rg_op2(s, RP_OpBitwiseOr, U, dlo, oj);
            uint32_t ptr = rp_make_ptr(c, f, al, dhi), r = s->nb++;
            RGE(&s->f, RGI(4u + f->nmem, OpLoad), f->vty, r, ptr);
            s->bad |= !put_n(&s->f, f->mem, f->nmem);
            if (f->ret_vec && f->vty != U) { uint32_t b = s->nb++; RGE(&s->f, RGI(4, OpBitcast), U, b, r); r = b; }
            wv[j] = r;
        }
        if (f->ret_vec) {
            v_ld = s->nb++;
            RGE(&s->f, RGI(7, OpCompositeConstruct), f->ret, v_ld, wv[0], wv[1], wv[2], wv[3]);
        } else {
            v_ld = wv[0];
            if (f->vty != f->ret) { uint32_t b = s->nb++; RGE(&s->f, RGI(4, OpBitcast), f->ret, b, v_ld); v_ld = b; }
        }
    } else {   // RP_KIND_WIDE (uvec2 or uvec4, either direct vector return or Private-array split)
        uint32_t al = rg_op2(s, RP_OpBitwiseOr, U, dlo, off), ptr = rp_make_ptr(c, f, al, dhi), vec = s->nb++;
        uint32_t vel = rl_w(&s->m, f->vty, 2);
        RGE(&s->f, RGI(4u + f->nmem, OpLoad), f->vty, vec, ptr);
        s->bad |= !put_n(&s->f, f->mem, f->nmem);
        if (f->ret_vec) {
            v_ld = vec;
            if (f->vty != f->ret) { uint32_t b = s->nb++; RGE(&s->f, RGI(4, OpBitcast), f->ret, b, v_ld); v_ld = b; }
        } else {
            for (int q = 0; q < f->nst; q++) {
                uint32_t comp = s->nb++, ap = s->nb++, pel = rl_pointee(&s->m, f->stp[q], SCPrivate);
                RGE(&s->f, RGI(5, RL_CompositeExtract), vel, comp, vec, f->stc[q]);
                if (vel != pel) { uint32_t b = s->nb++; RGE(&s->f, RGI(4, OpBitcast), pel, b, comp); comp = b; }
                RGE(&s->f, RGI(5, OpAccessChain), f->stp[q], ap, f->arr, f->stj[q], RGI(3, OpStore), ap, comp);
            }
            v_ld = s->nb++;
            RGE(&s->f, RGI(5, RL_CompositeExtract), vel, v_ld, vec, f->ret_comp);
            if (vel != f->ret) { uint32_t b = s->nb++; RGE(&s->f, RGI(4, OpBitcast), f->ret, b, v_ld); v_ld = b; }
        }
    }
    RGE(&s->f, RGI(2, OpBranch), L_done);
    // L_fb: clean fallback to original GMEM_MAP helper F(plo, phi)
    uint32_t v_fb = s->nb++, v_res = s->nb++;
    RGE(&s->f, RGI(2, OpLabel), L_fb, RGI(6, OpFunctionCall), f->ret, v_fb, f->fn, plo, phi, RGI(2, OpBranch), L_done,
        RGI(2, OpLabel), L_done, RGI(7, OpPhi), f->ret, v_res, v_ld, L_ld, v_fb, L_fb, RGI(2, OpReturnValue), v_res, RGI(1, OpFunctionEnd));
}

// Emit O(1) page-table store wrapper P_store(plo, phi, pval) -> void (preserves bitmap glog cleanly, O(1) unmapped drop, 1 fallback call site)
static void rp_emit_store(rp_ctx *c, const rp_fn *f, size_t a) {
    rg_t *s = &c->rg; const uint32_t *w = s->m.w, U = s->u32, B = s->tbool;
    uint32_t plo = s->nb++, phi = s->nb++, pval = s->nb++, lo = plo, hi = phi;
    uint32_t L_ent = s->nb++, L_hit = s->nb++, L_miss = s->nb++, L_pt = s->nb++, L_log = s->nb++, L_or = s->nb++, L_ldone = s->nb++;
    uint32_t L_ptend = s->nb++, L_mend = s->nb++, L_aft = s->nb++, L_st = s->nb++, L_mfb = s->nb++, L_fb = s->nb++, L_fbdone = s->nb++, L_done = s->nb++;
    RGE(&s->f, w[a], f->ret, f->wrapper, w[a + 3], f->ftype, RGI(3, OpFunctionParameter), f->pt[0], plo,
        RGI(3, OpFunctionParameter), f->pt[1], phi, RGI(3, OpFunctionParameter), f->pt[2], pval, RGI(2, OpLabel), L_ent);
    if (f->pt[0] != U) { lo = s->nb++; RGE(&s->f, RGI(4, OpBitcast), U, lo, plo); }
    if (f->pt[1] != U) { hi = s->nb++; RGE(&s->f, RGI(4, OpBitcast), U, hi, phi); }
    uint32_t page = rg_op2(s, PF_ShiftRightLogical, U, lo, rp_const(c, 12));
    uint32_t off = rg_op2(s, RL_BitwiseAnd, U, lo, rp_const(c, 4095));
    uint32_t same = rg_op2(s, RP_OpULessThanEqual, B, off, rp_const(c, 4096u - f->byte_size));
    uint32_t k0 = s->nb++, k1 = s->nb++;
    RGE(&s->f, RGI(4, OpLoad), U, k0, c->sk[0], RGI(4, OpLoad), U, k1, c->sk[1]);
    uint32_t hit = rg_op2(s, RL_LogicalAnd, B, same, rg_op2(s, RL_LogicalAnd, B, rg_op2(s, OpIEqual, B, page, k0), rg_op2(s, OpIEqual, B, hi, k1)));
    RGE(&s->f, RGI(3, OpSelectionMerge), L_aft, 0, RGI(4, OpBranchConditional), hit, L_hit, L_miss);
    // L_hit: store cache hit -> page is mapped AND glog bit was already set on miss!
    uint32_t h_dlo = s->nb++, h_dhi = s->nb++;
    RGE(&s->f, RGI(2, OpLabel), L_hit, RGI(4, OpLoad), U, h_dlo, c->sk[2], RGI(4, OpLoad), U, h_dhi, c->sk[3], RGI(2, OpBranch), L_aft);
    // L_miss: check same_page && hi < 256
    RGE(&s->f, RGI(2, OpLabel), L_miss);
    uint32_t can_pt = rg_op2(s, RL_LogicalAnd, B, same, rg_op2(s, RL_ULessThan, B, hi, rp_const(c, 256)));
    RGE(&s->f, RGI(3, OpSelectionMerge), L_mend, 0, RGI(4, OpBranchConditional), can_pt, L_pt, L_mend);
    // L_pt: 2-level O(1) page table lookup
    RGE(&s->f, RGI(2, OpLabel), L_pt);
    uint32_t chunk = rg_op2(s, RP_OpBitwiseOr, U, rg_op2(s, PF_ShiftLeftLogical, U, hi, rp_const(c, 32u - VKA_GMEM_CHUNK_BITS)),
                            rg_op2(s, PF_ShiftRightLogical, U, lo, rp_const(c, VKA_GMEM_CHUNK_BITS)));
    uint32_t node = rp_load_tb(c, f, rg_op2(s, OpIAdd, U, chunk, rp_const(c, VKA_GMEM_DIR_AT)));
    uint32_t slot = rg_op2(s, PF_ShiftLeftLogical, U, rg_op2(s, RL_BitwiseAnd, U, page, rp_const(c, VKA_GMEM_NODE_PAGES - 1u)), rp_const(c, 1));
    uint32_t l2 = rg_op2(s, OpIAdd, U, rg_op2(s, OpIAdd, U, node, slot), rp_const(c, VKA_GMEM_PAGES_AT));
    uint32_t w0 = rp_load_tb(c, f, l2), w1 = rp_load_tb(c, f, rg_op2(s, OpIAdd, U, l2, rp_const(c, 1)));
    uint32_t z0 = rp_const(c, 0);
    uint32_t is_fb = rg_op2(s, RP_OpINotEqual, B, rg_op2(s, RL_BitwiseAnd, U, w1, rp_const(c, VKA_GMEM_PT_FALLBACK)), z0);
    uint32_t entry = rg_op2(s, RL_BitwiseAnd, U, rg_op2(s, PF_ShiftRightLogical, U, w1, rp_const(c, VKA_GMEM_PT_ENTRY_SHIFT)), rp_const(c, VKA_GMEM_PT_ENTRY_MASK));
    uint32_t is_map = rg_op2(s, RL_LogicalAnd, B, rg_op2(s, OpIEqual, B, rg_op2(s, RL_BitwiseAnd, U, w1, rp_const(c, VKA_GMEM_PT_FALLBACK)), z0),
                             rg_op2(s, RP_OpINotEqual, B, entry, z0));
    uint32_t dhi_pt = rg_op2(s, RL_BitwiseAnd, U, w1, rp_const(c, VKA_GMEM_PT_HI_MASK));
    RGE(&s->f, RGI(3, OpSelectionMerge), L_ptend, 0, RGI(4, OpBranchConditional), is_map, L_log, L_ptend);
    // L_log: mapped page! Mark GMEM_LOG bitmap (if clear) and populate store cache sk[0..3]
    RGE(&s->f, RGI(2, OpLabel), L_log);
    uint32_t lw = rg_op2(s, PF_ShiftRightLogical, U, entry, rp_const(c, 5));
    uint32_t lbit = rg_op2(s, PF_ShiftLeftLogical, U, rp_const(c, 1), rg_op2(s, RL_BitwiseAnd, U, entry, rp_const(c, 31)));
    uint32_t lp = s->nb++, lcur = s->nb++;
    RGE(&s->f, RGI(6, OpAccessChain), f->ltp, lp, f->lb, f->lc0, lw, RGI(4, OpLoad), f->l_el, lcur, lp);
    uint32_t lcur_u = lcur;
    if (f->l_el != U) { lcur_u = s->nb++; RGE(&s->f, RGI(4, OpBitcast), U, lcur_u, lcur); }
    uint32_t need_or = rg_op2(s, OpIEqual, B, rg_op2(s, RL_BitwiseAnd, U, lcur_u, lbit), z0);
    RGE(&s->f, RGI(3, OpSelectionMerge), L_ldone, 0, RGI(4, OpBranchConditional), need_or, L_or, L_ldone);
    // L_or: atomicOr(glog[lw], lbit)
    RGE(&s->f, RGI(2, OpLabel), L_or);
    uint32_t lbit_e = lbit;
    if (f->l_el != U) { lbit_e = s->nb++; RGE(&s->f, RGI(4, OpBitcast), f->l_el, lbit_e, lbit); }
    uint32_t dummy_or = s->nb++;
    RGE(&s->f, RGI(7, RP_OpAtomicOr), f->l_el, dummy_or, lp, f->l_scope, f->l_sem, lbit_e, RGI(2, OpBranch), L_ldone);
    // L_ldone: update sk[0..3] only after glog bit is guaranteed set
    RGE(&s->f, RGI(2, OpLabel), L_ldone, RGI(3, OpStore), c->sk[0], page, RGI(3, OpStore), c->sk[1], hi,
        RGI(3, OpStore), c->sk[2], w0, RGI(3, OpStore), c->sk[3], dhi_pt, RGI(2, OpBranch), L_ptend,
        RGI(2, OpLabel), L_ptend, RGI(2, OpBranch), L_mend);
    // L_mend & L_aft
    uint32_t m_st = s->nb++, m_fb = s->nb++, m_dlo = s->nb++, m_dhi = s->nb++;
    RGE(&s->f, RGI(2, OpLabel), L_mend, RGI(7, OpPhi), B, m_st, c->cfalse, L_miss, is_map, L_ptend,
        RGI(7, OpPhi), B, m_fb, c->ctrue, L_miss, is_fb, L_ptend,
        RGI(7, OpPhi), U, m_dlo, z0, L_miss, w0, L_ptend, RGI(7, OpPhi), U, m_dhi, z0, L_miss, dhi_pt, L_ptend, RGI(2, OpBranch), L_aft);
    uint32_t do_st = s->nb++, do_fb = s->nb++, dlo = s->nb++, dhi = s->nb++;
    RGE(&s->f, RGI(2, OpLabel), L_aft, RGI(7, OpPhi), B, do_st, c->ctrue, L_hit, m_st, L_mend,
        RGI(7, OpPhi), B, do_fb, c->cfalse, L_hit, m_fb, L_mend,
        RGI(7, OpPhi), U, dlo, h_dlo, L_hit, m_dlo, L_mend, RGI(7, OpPhi), U, dhi, h_dhi, L_hit, m_dhi, L_mend,
        RGI(3, OpSelectionMerge), L_done, 0, RGI(4, OpBranchConditional), do_st, L_st, L_mfb);
    // L_st: physical store at (dhi : dlo | off)
    RGE(&s->f, RGI(2, OpLabel), L_st);
    uint32_t al = rg_op2(s, RP_OpBitwiseOr, U, dlo, off), ptr = rp_make_ptr(c, f, al, dhi), sv = pval;
    if (f->pt[2] != f->vty) { sv = s->nb++; RGE(&s->f, RGI(4, OpBitcast), f->vty, sv, pval); }
    RGE(&s->f, RGI(3u + f->nmem, OpStore), ptr, sv);
    s->bad |= !put_n(&s->f, f->mem, f->nmem);
    RGE(&s->f, RGI(2, OpBranch), L_done);
    // L_mfb: fallback to F(plo, phi, pval) if do_fb, else drop unmapped store in O(1)
    uint32_t vr = s->nb++;
    RGE(&s->f, RGI(2, OpLabel), L_mfb, RGI(3, OpSelectionMerge), L_fbdone, 0, RGI(4, OpBranchConditional), do_fb, L_fb, L_fbdone,
        RGI(2, OpLabel), L_fb, RGI(7, OpFunctionCall), f->ret, vr, f->fn, plo, phi, pval, RGI(2, OpBranch), L_fbdone,
        RGI(2, OpLabel), L_fbdone, RGI(2, OpBranch), L_done, RGI(2, OpLabel), L_done, RGI(1, OpReturn), RGI(1, OpFunctionEnd));
}

uint32_t *vka_spv_rawpage(const uint32_t *w, size_t nw, size_t *out_nw, int *calls) {
    rp_ctx C = {.rg = {.m = {w, nw, nw, 0, NULL}}}, *c = &C; rg_t *s = &c->rg; rl_mod *m = &s->m;
    size_t ep = 0, nf = 0, ncand = 0; uint32_t entry = 0; vec_t o = {0}; rp_fn *fns = NULL; uint32_t *id2fn = NULL; uint8_t *blocked = NULL;
    int any = 0; *out_nw = 0; *calls = 0;
    if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return NULL;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || i + len > nw) return NULL;
        any |= op == OpConvertUToPtr || (op == OpTypePointer && len >= 4 && w[i + 2] == SCPhysicalStorageBuffer);
        nf += op == OpFunction;
    }
    if (!any || nf < 2 || !(m->at = calloc(w[3] + 1, 4))) return NULL;
    m->bound = w[3]; s->nb = m->bound;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, r = 0;
        if (op == OpFunction && m->first_fn == nw) m->first_fn = i;
        if (i < m->first_fn) {
            if (op == OpEntryPoint) { if (ep) goto out; ep = i; entry = w[i + 2]; }   // all stages accepted (VS, FS, CS, GS, TS, MS)
            if (op == 11 && len == 6 && !memcmp(w + i + 2, "GLSL.std.450", 13)) s->glsl = w[i + 1];
            if (op >= OpTypeVoid && op <= OpTypeForwardPointer && len >= 2) r = w[i + 1];
            else if (((op >= OpConstantTrue && op <= OpSpecConstantOp) || op == OpVariable) && len >= 3) r = w[i + 2];
            if (op == OpTypeVoid) s->tvoid = r;
            if (op == OpTypeBool) s->tbool = r;
            if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && !w[i + 3]) s->u32 = r;
            if (op == OpConstantTrue && s->tbool && w[i + 1] == s->tbool) c->ctrue = r;
            if (op == OpConstantFalse && s->tbool && w[i + 1] == s->tbool) c->cfalse = r;
        } else if (op == OpLabel) r = w[i + 1];
        else if (!no_result(op) && len >= 3) r = w[i + 2];
        if (r && r < m->bound) m->at[r] = (uint32_t)i;
    }
    if (!ep || !s->tvoid || !s->tbool || !s->u32) goto out;
    if (!(fns = calloc(nf, sizeof *fns)) || !(id2fn = calloc(m->bound, 4)) || !(s->map = calloc(m->bound, 4))) goto out;
    uint32_t first_tb = 0, first_lb = 0;
    for (size_t i = m->first_fn, a = i; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == OpFunction) a = i;
        else if (op == OpFunctionEnd && w[a + 2] != entry) {
            rp_fn cand;
            if (rp_from_rg(s, a, i, &cand) || rp_direct_load(s, a, i, &cand) || rp_direct_store(s, a, i, &cand)) {
                if (first_tb && cand.tb != first_tb) continue;
                if (cand.kind == RP_KIND_STORE && first_lb && cand.lb != first_lb) continue;
                if (!first_tb) first_tb = cand.tb;
                if (cand.kind == RP_KIND_STORE && !first_lb) first_lb = cand.lb;
                fns[ncand] = cand; id2fn[cand.fn] = (uint32_t)++ncand;
            }
        }
    }
    if (!ncand || !(blocked = calloc(ncand, 1))) goto out;
    // Pass 1 over callers: count which candidate functions actually have retargetable call sites (skipping callers that touch a candidate's Private cache vars)
    int need_load = 0, need_store = 0;
    for (size_t i = m->first_fn, fn_end = m->first_fn; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op != OpFunction) continue;
        uint32_t cur_fn = w[i + 2];
        for (fn_end = i; fn_end < nw && (w[fn_end] & 0xffff) != OpFunctionEnd; fn_end += w[fn_end] >> 16) {}
        memset(blocked, 0, ncand);
        for (size_t k = 0; k < ncand; k++) {
            if (fns[k].fn == cur_fn) { blocked[k] = 1; continue; }
            for (size_t j = i; j < fn_end && !blocked[k]; j += w[j] >> 16) {
                if ((w[j] & 0xffff) != OpLoad || (w[j] >> 16) < 4) continue;
                for (int q = 0; q < fns[k].npriv; q++) if (w[j + 3] == fns[k].priv[q]) { blocked[k] = 1; break; }
            }
        }
        for (size_t j = i; j < fn_end; j += w[j] >> 16) {
            uint32_t jop = w[j] & 0xffff, len = w[j] >> 16;
            if (jop != OpFunctionCall || len < 6 || w[j + 3] >= m->bound) continue;
            uint32_t idx = id2fn[w[j + 3]];
            if (!idx || blocked[idx - 1u]) continue;
            rp_fn *f = fns + idx - 1u;
            uint32_t want_len = f->kind == RP_KIND_STORE ? 7u : 6u;
            if (len != want_len) continue;
            f->retargets++;
            if (f->kind == RP_KIND_STORE) need_store = 1; else need_load = 1;
        }
    }
    if (!need_load && !need_store) goto out;
    // Emit shared declarations: bool constants, Private pointer type, 1-entry 4 KiB caches lk[0..3] and/or sk[0..3]
    if (!c->ctrue) { c->ctrue = s->nb++; RGE(&s->d, RGI(3, OpConstantTrue), s->tbool, c->ctrue); }
    if (!c->cfalse) { c->cfalse = s->nb++; RGE(&s->d, RGI(3, OpConstantFalse), s->tbool, c->cfalse); }
    uint32_t pr = s->nb++, none = rp_const(c, ~0u), zero = rp_const(c, 0), new_vars[8]; size_t nvars = 0;
    RGE(&s->d, RGI(4, OpTypePointer), pr, SCPrivate, s->u32);
    if (need_load) {
        c->has_lk = 1;
        for (int j = 0; j < 4; j++) { c->lk[j] = s->nb++; new_vars[nvars++] = c->lk[j]; RGE(&s->d, RGI(5, OpVariable), pr, c->lk[j], SCPrivate, j < 2 ? none : zero); }
    }
    if (need_store) {
        c->has_sk = 1;
        for (int j = 0; j < 4; j++) { c->sk[j] = s->nb++; new_vars[nvars++] = c->sk[j]; RGE(&s->d, RGI(5, OpVariable), pr, c->sk[j], SCPrivate, j < 2 ? none : zero); }
    }
    for (size_t k = 0; k < ncand; k++) {
        if (!fns[k].retargets) continue;
        fns[k].wrapper = s->nb++;
        if (fns[k].kind == RP_KIND_STORE) rp_emit_store(c, fns + k, m->at[fns[k].fn]);
        else rp_emit_load(c, fns + k, m->at[fns[k].fn]);
    }
    // Pass 2: copy functions and retarget eligible calls
    for (size_t i = m->first_fn, fn_end = m->first_fn; i < nw && !s->bad;) {
        uint32_t op = w[i] & 0xffff;
        if (op != OpFunction) { uint32_t len = w[i] >> 16; s->bad |= !put_n(&s->o, w + i, len); i += len; continue; }
        uint32_t cur_fn = w[i + 2];
        for (fn_end = i; fn_end < nw && (w[fn_end] & 0xffff) != OpFunctionEnd; fn_end += w[fn_end] >> 16) {}
        if (fn_end < nw) fn_end += w[fn_end] >> 16;
        memset(blocked, 0, ncand);
        for (size_t k = 0; k < ncand; k++) {
            if (fns[k].fn == cur_fn) { blocked[k] = 1; continue; }
            for (size_t j = i; j < fn_end && !blocked[k]; j += w[j] >> 16) {
                if ((w[j] & 0xffff) != OpLoad || (w[j] >> 16) < 4) continue;
                for (int q = 0; q < fns[k].npriv; q++) if (w[j + 3] == fns[k].priv[q]) { blocked[k] = 1; break; }
            }
        }
        for (size_t j = i; j < fn_end && !s->bad; j += w[j] >> 16) {
            uint32_t jop = w[j] & 0xffff, len = w[j] >> 16;
            s->bad |= !put_n(&s->o, w + j, len);
            if (jop != OpFunctionCall || len < 6 || w[j + 3] >= m->bound || s->bad) continue;
            uint32_t idx = id2fn[w[j + 3]];
            if (!idx || blocked[idx - 1u]) continue;
            rp_fn *f = fns + idx - 1u;
            if (!f->wrapper || len != (f->kind == RP_KIND_STORE ? 7u : 6u)) continue;
            s->o.w[s->o.n - len + 3] = f->wrapper;
            ++*calls;
        }
        i = fn_end;
    }
    if (s->bad || !*calls) goto out;
    size_t dn = w[1] >= 0x10400 ? nvars : 0, el = w[ep] >> 16;
    if (el + dn > 0xffff) goto out;
    int bad = !put_n(&o, w, ep) || !put(&o, RGI(el + dn, OpEntryPoint)) || !put_n(&o, w + ep + 1, el - 1) || !put_n(&o, new_vars, dn) || !put_n(&o, w + ep + el, m->first_fn - ep - el);
    bad |= !put_n(&o, s->d.w, s->d.n) || !put_n(&o, s->o.w, s->o.n) || !put_n(&o, s->f.w, s->f.n);
    if (bad) { free(o.w); o.w = NULL; } else { o.w[3] = s->nb; *out_nw = o.n; }
out:
    if (!o.w) *calls = 0;
    free(fns); free(id2fn); free(blocked); rg_free(s); return o.w;
}
