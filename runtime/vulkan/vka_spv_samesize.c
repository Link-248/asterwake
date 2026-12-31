// vka_spv_samesize: a pixel shader that reads a picture as large as its render target at the pixel's own place reads that texel alone.
//
// Games work through chains of pictures of one size: a pass reads what the passes before it wrote, at a screen position its vertices carry without perspective (NVN's
// screen-linear inputs). Every pixel then means the texel under it, and with that position exact a linear filter gives that texel alone. An interpolated position is not
// exact: on an Adreno 740 it is up to 0.05 of a texel off on thin triangles. Then the filter mixes a trace of the neighbour in, and where that is an empty texel's
// clear value or the other side of an edge, the value read is one nobody wrote (Ocarina of Time: a red flash at the edge of the castle's water).
// So where such a position, in texels, lies within SS_NEAR of gl_FragCoord, the read uses gl_FragCoord. That is told from the numbers at run time, x and y each on
// their own: a read at another scale or with an offset keeps its position. Only positions that come straight from a NoPerspective input; nothing about a game is known here
#include "vka_spvpatch_parts.h"
enum { SS_DEPTH = 16, SS_FRAGCOORD = 15, SS_NC = 12 };
#define SS_NEAR 0.0625f   // texels; more than the hardware's error, less than any offset a game means
typedef struct { const uint32_t *w; uint32_t bound, *at; uint8_t *f; } ss_t;   // f: 1 NoPerspective, 2 centroid or per sample, 4 NonUniform
static uint32_t ss_w(const ss_t *s, uint32_t id, uint32_t k) { return id < s->bound && s->at[id] && k < s->w[s->at[id]] >> 16 ? s->w[s->at[id] + k] : 0; }
static uint32_t ss_op(const ss_t *s, uint32_t id) { return ss_w(s, id, 0) & 0xffff; }
static int ss_zero(const ss_t *s, uint32_t id) {
    uint32_t op = ss_op(s, id), n = ss_w(s, id, 0) >> 16;
    if (op == 46) return 1;                                   // OpConstantNull
    if (op == OpConstant) return n == 4 && !ss_w(s, id, 3);
    if (op != 44) return 0;                                   // OpConstantComposite
    for (uint32_t k = 3; k < n; k++) if (!ss_zero(s, ss_w(s, id, k))) return 0;
    return 1;
}
static int ss_input(const ss_t *s, uint32_t v) { return ss_op(s, v) == OpVariable && ss_w(s, v, 3) == SCInput && (s->f[v] & 3) == 1; }
static uint32_t ss_width(const ss_t *s, uint32_t id) { uint32_t t = ss_w(s, id, 1); return ss_op(s, t) == OpTypeVector ? ss_w(s, t, 3) : 1; }
static int ss_from_input(const ss_t *s, uint32_t id, uint32_t c, int depth) {   // component c of id is a NoPerspective input's own value (or 0 for a NaN)
    if (depth > SS_DEPTH) return 0;
    uint32_t p = ss_w(s, id, 3), q;
    switch (ss_op(s, id)) {
    case OpLoad: return ss_input(s, p) || ((ss_op(s, p) == OpAccessChain || ss_op(s, p) == OpInBoundsAccessChain) && ss_input(s, ss_w(s, p, 3)));
    case 83: return ss_from_input(s, p, c, depth + 1);        // OpCopyObject
    case 79:                                                  // OpVectorShuffle
        q = ss_w(s, id, 5 + c); return q < ss_width(s, p) ? ss_from_input(s, p, q, depth + 1) : ss_from_input(s, ss_w(s, id, 4), q - ss_width(s, p), depth + 1);
    case 80:                                                  // OpCompositeConstruct, of scalars
        return ss_w(s, id, 0) >> 16 == 3 + ss_width(s, id) && ss_from_input(s, ss_w(s, id, 3 + c), 0, depth + 1);
    case 81: return ss_w(s, id, 0) >> 16 == 5 && ss_from_input(s, p, ss_w(s, id, 4), depth + 1);   // OpCompositeExtract
    case 169:                                                 // OpSelect: the translator's 0 for a NaN
        return ss_zero(s, ss_w(s, id, 4)) ? ss_from_input(s, ss_w(s, id, 5), c, depth + 1) : ss_zero(s, ss_w(s, id, 5)) && ss_from_input(s, ss_w(s, id, 4), c, depth + 1);
    }
    return 0;
}
uint32_t *vka_spv_samesize(const uint32_t *w, size_t nw, size_t *out_nw, int *sites) {
    *out_nw = 0; *sites = 0; if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 22)) return NULL;
    ss_t S = {.w = w, .bound = w[3]}, *s = &S; vec_t b = {0}, d = {0}, o = {0}; size_t first = nw, types = nw, entry = 0; int bad = 0, nop = 0, cap = 0;
    uint32_t nb = w[3], f32 = 0, i32 = 0, tbool = 0, v2f = 0, v4f = 0, v2i = 0, v2b = 0, pin = 0, fc = 0, zero, near2, vnear;
    for (size_t i = 5; i < nw; i += w[i] >> 16) if (!(w[i] >> 16) || i + (w[i] >> 16) > nw) return NULL;
    if (!(s->at = calloc(s->bound + 1, 4)) || !(s->f = calloc(s->bound + 1, 1))) goto out;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16, r = 0;
        if (op == OpFunction && first == nw) { first = i; if (!nop) goto out; }
        if (op == 17 && x[1] == 50) cap = 1;                  // OpCapability ImageQuery
        if (op == OpEntryPoint) { if (x[1] != 4 || entry) goto out; entry = i; }
        if (op == OpDecorate && len >= 3 && x[1] < s->bound) {
            s->f[x[1]] |= x[2] == 13 ? 1 : x[2] == 16 || x[2] == 17 ? 2 : x[2] == 5300 ? 4 : 0; nop |= x[2] == 13;
            if (len == 4 && x[2] == 11 && x[3] == SS_FRAGCOORD) fc = x[1];
        }
        if (i < first) {
            if (op >= OpTypeVoid && op <= OpTypeForwardPointer && len >= 2) { r = x[1]; if (types == nw) types = i; }
            else if (((op >= OpConstantTrue && op <= OpSpecConstantOp) || op == OpVariable) && len >= 3) r = x[2];
        } else if (op != OpLabel && !no_result(op) && len >= 3) r = x[2];
        if (!r || r >= s->bound) continue;
        s->at[r] = (uint32_t)i;
        if (op == OpTypeFloat && x[2] == 32) f32 = r; else if (op == OpTypeInt && x[2] == 32 && x[3]) i32 = r; else if (op == 20) tbool = r;
        else if (op == OpTypeVector && x[3] == 2) { if (x[2] == f32) v2f = r; else if (x[2] == i32) v2i = r; else if (x[2] == tbool) v2b = r; }
        else if (op == OpTypeVector && x[3] == 4 && x[2] == f32) v4f = r;
        else if (op == OpTypePointer && x[2] == SCInput && x[3] == v4f && v4f) pin = r;
    }
    if (!entry || !f32 || !v2f || !v4f || types > first) goto out;
    if (fc && (ss_op(s, fc) != OpVariable || ss_w(s, ss_w(s, fc, 1), 3) != v4f)) goto out;
#define SE(v, ...) do { const uint32_t x_[] = {__VA_ARGS__}; bad |= !put_n(v, x_, sizeof x_ / 4); } while (0)
#define ST(id, ...) do { if (!id) { id = nb++; SE(&d, __VA_ARGS__); } } while (0)
    int newfc = !fc;
    ST(i32, RLI(4, OpTypeInt), i32, 32, 1); ST(tbool, RLI(2, 20), tbool); ST(v2i, RLI(4, OpTypeVector), v2i, i32, 2); ST(v2b, RLI(4, OpTypeVector), v2b, tbool, 2);
    if (newfc) { ST(pin, RLI(4, OpTypePointer), pin, SCInput, v4f); ST(fc, RLI(4, OpVariable), pin, fc, SCInput); }
    { float n2 = SS_NEAR * SS_NEAR; uint32_t bits; memcpy(&bits, &n2, 4); zero = nb++; near2 = nb++; vnear = nb++;
      SE(&d, RLI(4, OpConstant), i32, zero, 0); SE(&d, RLI(4, OpConstant), f32, near2, bits); SE(&d, RLI(5, 44), v2f, vnear, near2, near2); }
    for (size_t i = first; i < nw && !bad; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 0xffff, len = x[0] >> 16;
        if (!(op == 87 && (len == 5 || x[5] <= 1)) && !(op == 88 && x[5] == 2)) goto copy;   // OpImageSampleImplicitLod, plain (with an operand word of 0 or without one) or with a bias; OpImageSampleExplicitLod with a level
        uint32_t si = ss_w(s, x[3], 1), im = ss_op(s, si) == 27 ? ss_w(s, si, 2) : 0;
        if (ss_op(s, im) != 25 || ss_w(s, im, 3) != 1 || ss_w(s, im, 5) || ss_w(s, im, 6) || (s->f[x[3]] & 4) || ss_w(s, x[4], 1) != v2f) goto copy;   // a 2D picture, no layers or samples
        if (!ss_from_input(s, x[4], 0, 0) || !ss_from_input(s, x[4], 1, 0)) goto copy;
        uint32_t t = nb; nb += 11;
        SE(&b, RLI(4, 100), im, t, x[3]); SE(&b, RLI(5, 103), v2i, t + 1, t, zero); SE(&b, RLI(4, OpConvertSToF), v2f, t + 2, t + 1);       // its size
        SE(&b, RLI(4, OpLoad), v4f, t + 3, fc); SE(&b, RLI(7, 79), v2f, t + 4, t + 3, t + 3, 0, 1);                                         // the pixel
        SE(&b, RLI(5, 133), v2f, t + 5, x[4], t + 2); SE(&b, RLI(5, 131), v2f, t + 6, t + 5, t + 4); SE(&b, RLI(5, 133), v2f, t + 7, t + 6, t + 6);   // (position in texels - pixel) squared
        SE(&b, RLI(5, 184), v2b, t + 8, t + 7, vnear); SE(&b, RLI(5, 136), v2f, t + 9, t + 4, t + 2); SE(&b, RLI(6, 169), v2f, t + 10, t + 8, t + 9, x[4]);
        size_t at = b.n; bad |= !put_n(&b, x, len); if (!bad) b.w[at + 4] = t + 10;
        ++*sites; continue;
copy:   bad |= !put_n(&b, x, len);
    }
    if (bad || !*sites) goto out;
    bad = !put_n(&o, w, 5); if (!cap) SE(&o, RLI(2, 17), 50);
    bad |= !put_n(&o, w + 5, entry - 5);
    { size_t at = o.n; uint32_t len = w[entry] >> 16; bad |= !put_n(&o, w + entry, len); if (newfc && !bad) { SE(&o, fc); if (!bad) o.w[at] = RLI(len + 1, OpEntryPoint); } bad |= !put_n(&o, w + entry + len, types - entry - len); }
    if (newfc) SE(&o, RLI(4, OpDecorate), fc, 11, SS_FRAGCOORD);
    bad |= !put_n(&o, w + types, first - types) || !put_n(&o, d.w, d.n) || !put_n(&o, b.w, b.n);
    if (bad) { free(o.w); o.w = NULL; } else { o.w[3] = nb; *out_nw = o.n; }
out:
#undef SE
#undef ST
    if (!o.w) *sites = 0;
    free(s->at); free(s->f); free(b.w); free(d.w); return o.w;
}
