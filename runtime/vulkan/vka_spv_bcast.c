// vka_spv_half_bcast: half-subgroup shuffles as two broadcasts (plain C, no Vulkan: unit-tested on the Mac by runtime/tests/test_vka_half_bcast.py).
//
// For a guest warp shuffle the translator, on a library built for 64-lane subgroups, reads lane (SubgroupLocalInvocationId & ~31) | k, k a constant under 32: lane k
// of the invocation's own 32-lane half. Turnip has no arbitrary-index shuffle (ir3 makes each OpGroupNonUniformShuffle a loop of rotates, vka_shader.c shuffle_plan), but
// a constant index is a broadcast. So each such shuffle becomes OpGroupNonUniformBroadcast of lane k and of lane 32 + k and an OpSelect on (lane & ~31) != 0: the
// same lane's value wherever the subgroup has exactly 64 lanes (on 128 lanes the upper halves would need two more broadcasts; vka_shader.c applies it only at 64). A source
// lane that is inactive gives an undefined value in both forms. Taken: the index (under OpBitcast) an OpBitwiseOr of such an AND and a constant under 32 in either order,
// or the AND alone (k 0), the AND of an OpLoad of a BuiltIn SubgroupLocalInvocationId variable and the constant 0xffffffe0 in either order, a scalar result (an OpSelect
// with a vector result needs a vector condition before SPIR-V 1.4: those sites are left). Ocarina of Time's grass task / mesh shaders: 1,344 shuffles in 42 modules,
// GPU busy about 1.7 ms (6 %) lower a frame on the Adreno 740 (2026-12-08)
#include "vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpConstant = 43, OpFunction = 54, OpLoad = 61, OpDecorate = 71, OpBitcast = 124, OpINotEqual = 171,
       OpSelect = 169, OpBitwiseOr = 197, OpBitwiseAnd = 199, OpCapability = 17, OpGroupNonUniformBroadcast = 337, OpGroupNonUniformShuffle = 345 };
enum { DecBuiltIn = 11, BILane = 41, CapBallot = 64, HALF_MASK = 0xffffffe0u, MAXK = 32, MAXT = 8 };

typedef struct { const uint32_t *w; size_t nw; uint32_t bound; uint32_t *def; uint8_t *lane; } hb_mod;   // def[id]: word offset of the instruction that defines it (0 none)

static const uint32_t *hb_ins(const hb_mod *m, uint32_t id) { return id && id < m->bound && m->def[id] ? m->w + m->def[id] : NULL; }
static uint32_t hb_strip(const hb_mod *m, uint32_t id) {   // through OpBitcast
    for (int n = 0; n < 16; n++) { const uint32_t *x = hb_ins(m, id); if (!x || (x[0] & 0xffff) != OpBitcast) break; id = x[3]; }
    return id;
}
static int hb_const(const hb_mod *m, uint32_t id, uint32_t *v) {
    const uint32_t *x = hb_ins(m, hb_strip(m, id));
    if (!x || (x[0] & 0xffff) != OpConstant || (x[0] >> 16) != 4) return 0;
    *v = x[3]; return 1;
}
static uint32_t hb_lane_and(const hb_mod *m, uint32_t id) {   // the id of (lane & 0xffffffe0) under casts, 0 if id is not one
    const uint32_t *x = hb_ins(m, hb_strip(m, id));
    if (!x || (x[0] & 0xffff) != OpBitwiseAnd || (x[0] >> 16) != 5) return 0;
    for (int s = 0; s < 2; s++) {
        uint32_t c; const uint32_t *l = hb_ins(m, hb_strip(m, x[3 + s]));
        if (hb_const(m, x[4 - s], &c) && c == HALF_MASK && l && (l[0] & 0xffff) == OpLoad && l[3] < m->bound && m->lane[l[3]]) return x[2];
    }
    return 0;
}
static int hb_match(const hb_mod *m, uint32_t idx, uint32_t *and_id, uint32_t *k) {
    if ((*and_id = hb_lane_and(m, idx))) { *k = 0; return 1; }
    const uint32_t *x = hb_ins(m, hb_strip(m, idx));
    if (!x || (x[0] & 0xffff) != OpBitwiseOr || (x[0] >> 16) != 5) return 0;
    for (int s = 0; s < 2; s++) if ((*and_id = hb_lane_and(m, x[3 + s])) && hb_const(m, x[4 - s], k) && *k < MAXK) return 1;
    return 0;
}
static int hb_scalar(const hb_mod *m, uint32_t type) {
    const uint32_t *t = hb_ins(m, type); uint32_t op = t ? t[0] & 0xffff : 0;
    return op == OpTypeInt || op == OpTypeFloat || op == OpTypeBool;
}

typedef struct { uint32_t *w; size_t n, cap; } hb_vec;
static int hb_put(hb_vec *v, const uint32_t *x, size_t n) {
    if (v->n + n > v->cap) { size_t c = v->cap ? v->cap : 4096; while (c < v->n + n) c *= 2; uint32_t *p = realloc(v->w, c * 4); if (!p) return 0; v->w = p; v->cap = c; }
    memcpy(v->w + v->n, x, n * 4); v->n += n; return 1;
}

uint32_t *vka_spv_half_bcast(const uint32_t *w, size_t nw, size_t *out_nw, int *sites, char *err, size_t errn) {
    *sites = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not a SPIR-V module"); return NULL; }
    hb_mod m = {w, nw, w[3], calloc(w[3] ? w[3] : 1, sizeof(uint32_t)), calloc(w[3] ? w[3] : 1, 1)};
    uint32_t *o = NULL; hb_vec v = {0};
    if (!m.def || !m.lane) { snprintf(err, errn, "out of memory"); goto done; }
    uint32_t u32 = 0, boolean = 0; int ballot = 0, lanes = 0; size_t cap_end = 0, fn_at = 0;
    for (size_t i = 5; i < nw;) {   // index: definitions, lane variables, the types it reuses, where the capabilities and the declarations end
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { snprintf(err, errn, "a malformed instruction at word %zu", i); goto done; }
        uint32_t res = op == OpTypeBool || op == OpTypeInt || op == OpTypeFloat ? (len >= 2 ? w[i + 1] : 0)
                     : op == OpConstant || op == OpLoad || op == OpBitcast || op == OpBitwiseAnd || op == OpBitwiseOr ? (len >= 4 ? w[i + 2] : 0) : 0;   // (operand 3 read)
        if (res && res < m.bound) m.def[res] = (uint32_t)i;
        if (op == OpCapability && len == 2 && !fn_at) { cap_end = i + len; if (w[i + 1] == CapBallot) ballot = 1; }
        else if (op == OpDecorate && len == 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BILane && w[i + 1] < m.bound) m.lane[w[i + 1]] = 1, lanes = 1;
        else if (op == OpTypeInt && len == 4 && w[i + 2] == 32 && !w[i + 3] && !u32) u32 = w[i + 1];
        else if (op == OpTypeBool && len == 2 && !boolean) boolean = w[i + 1];
        else if (op == OpFunction && !fn_at) fn_at = i;
        i += len;
    }
    if (!lanes || !fn_at || !cap_end) goto done;
    // the sites, and the constants they need: lane k and 32 + k as uint, and a zero of each AND's type
    uint32_t kid[2 * MAXK] = {0}, ztype[MAXT] = {0}, zid[MAXT] = {0}; int nz = 0, n = 0;
    uint32_t next = m.bound;
    for (size_t i = fn_at; i < nw; i += w[i] >> 16) {
        uint32_t a, k; if ((w[i] & 0xffff) != OpGroupNonUniformShuffle || (w[i] >> 16) != 6 || !hb_scalar(&m, w[i + 1]) || !hb_match(&m, w[i + 5], &a, &k)) continue;
        if (!kid[k]) kid[k] = next++;
        if (!kid[MAXK + k]) kid[MAXK + k] = next++;
        uint32_t t = hb_ins(&m, a)[1]; int z = 0; while (z < nz && ztype[z] != t) z++;
        if (z == nz) { if (nz == MAXT) continue; ztype[nz] = t; zid[nz++] = next++; }
        n++;
    }
    if (!n) goto done;
    int add_u32 = !u32, add_bool = !boolean;
    if (add_u32) u32 = next++;
    if (add_bool) boolean = next++;
    // the module again: Ballot after the capabilities, the types and constants before the first function, each site as two broadcasts and a select
    uint32_t hdr[5] = {w[0], w[1], w[2], 0, w[4]};
    if (!hb_put(&v, hdr, 5) || !hb_put(&v, w + 5, cap_end - 5)) goto oom;
    if (!ballot) { uint32_t c[2] = {2u << 16 | OpCapability, CapBallot}; if (!hb_put(&v, c, 2)) goto oom; }
    if (!hb_put(&v, w + cap_end, fn_at - cap_end)) goto oom;
    if (add_u32) { uint32_t t[4] = {4u << 16 | OpTypeInt, u32, 32, 0}; if (!hb_put(&v, t, 4)) goto oom; }
    if (add_bool) { uint32_t t[2] = {2u << 16 | OpTypeBool, boolean}; if (!hb_put(&v, t, 2)) goto oom; }
    for (uint32_t k = 0; k < 2 * MAXK; k++) if (kid[k]) { uint32_t c[4] = {4u << 16 | OpConstant, u32, kid[k], k < MAXK ? k : 32 + (k - MAXK)}; if (!hb_put(&v, c, 4)) goto oom; }
    for (int z = 0; z < nz; z++) { uint32_t c[4] = {4u << 16 | OpConstant, ztype[z], zid[z], 0}; if (!hb_put(&v, c, 4)) goto oom; }
    for (size_t i = fn_at; i < nw; i += w[i] >> 16) {
        uint32_t a, k, len = w[i] >> 16; int z = 0;
        if ((w[i] & 0xffff) != OpGroupNonUniformShuffle || len != 6 || !hb_scalar(&m, w[i + 1]) || !hb_match(&m, w[i + 5], &a, &k)) { if (!hb_put(&v, w + i, len)) goto oom; continue; }
        uint32_t t = hb_ins(&m, a)[1]; while (z < nz && ztype[z] != t) z++;
        if (z == nz) { if (!hb_put(&v, w + i, len)) goto oom; continue; }   // (more AND types than MAXT: left as a shuffle)
        uint32_t T = w[i + 1], R = w[i + 2], scope = w[i + 3], val = w[i + 4], b0 = next++, b1 = next++, c = next++;
        uint32_t s[23] = {6u << 16 | OpGroupNonUniformBroadcast, T, b0, scope, val, kid[k],
                          6u << 16 | OpGroupNonUniformBroadcast, T, b1, scope, val, kid[MAXK + k],
                          5u << 16 | OpINotEqual, boolean, c, a, zid[z],
                          6u << 16 | OpSelect, T, R, c, b1, b0};
        if (!hb_put(&v, s, 23)) goto oom;
        (*sites)++;
    }
    v.w[3] = next; o = v.w; *out_nw = v.n; v.w = NULL;
    goto done;
oom:
    snprintf(err, errn, "out of memory"); *sites = 0;
done:
    free(v.w); free(m.def); free(m.lane);
    return o;
}
