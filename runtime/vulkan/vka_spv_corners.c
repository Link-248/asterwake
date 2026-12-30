// The values of a triangle's corners in a pixel shader (vka_spvpatch.h). The translator declares each word group LDTRAM reads as a flat vec4 at location 64 + 3 * attribute + corner, and the coordinates between
// the corners as BaryCoordKHR / BaryCoordNoPerspKHR; the vertex modules' padding (vk_android_spv.py init_outputs) writes a constant at those locations. Neither works on a device: a location past the limit, and
// an extension Turnip does not have for the Adreno 740. So the pixel shader gets inputs at locations it leaves free, the vertex modules lose the padding, and a geometry shader writes the inputs
#include "vka_spvpatch_parts.h"
enum { CN_BASE = 64, CN_LOCS = 96, CN_BARY = 5286, CN_Capability = 17 };
int vka_spv_corners(uint32_t *w, size_t *nw, vka_corner *out) {
    uint32_t id[VKA_CORNERS + 1], loc[VKA_CORNERS + 1], used = 0, model = ~0u; int n = 0, bary = 0; size_t i, end = *nw;
    for (i = 5; i < end && w[i] >> 16; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (op >= OpTypeVoid && op < OpDecorate) break;   // (the annotations end)
        if (op == OpEntryPoint) model = w[i + 1];
        if (op != OpDecorate || len < 4) continue;
        uint32_t v = ~0u; if (w[i + 2] == DecLocation && w[i + 3] >= CN_BASE && w[i + 3] < CN_BASE + CN_LOCS) v = w[i + 3] - CN_BASE; else if (w[i + 2] == DecBuiltIn && (w[i + 3] | 1) == (CN_BARY | 1)) v = CN_LOCS + (w[i + 3] & 1), bary = 1;
        if (v == ~0u) continue;
        if (n == VKA_CORNERS) return -1;
        id[n] = w[i + 1]; loc[n++] = v;
    }
    if (!n || (model != 0 && model != 4)) return 0;
    int fs = model == 4; spvmod_t M; if (fs) {   // the locations its other inputs take
        if (!smod_open(&M, w, *nw)) { smod_close(&M); return -1; }
        for (i = 5; i < end && (w[i] & 0xffff) != OpFunction; i += w[i] >> 16) if ((w[i] & 0xffff) == OpDecorate && w[i] >> 16 >= 4 && w[i + 2] == DecLocation && w[i + 3] < 32 && w[i + 1] < M.bound && M.op[w[i + 1]] == OpVariable && M.a2[w[i + 1]] == SCInput) {
            uint32_t t = M.a1[w[i + 1]], many = 1; t = t < M.bound ? M.a2[t] : 0; if (t < M.bound && M.op[t] == OpTypeArrayL && M.a2[t] < M.bound) many = M.a2[M.a2[t]];
            for (uint32_t k = 0; k < many && w[i + 3] + k < 32; k++) used |= 1u << (w[i + 3] + k); }
        smod_close(&M);
        for (int k = 0, l = 0; k < n; k++, l++) { while (l < 32 && used >> l & 1) l++; if (l >= 31) return -1; out[k] = (vka_corner){(uint8_t)l, (uint8_t)(loc[k] < CN_LOCS ? loc[k] / 3 : 32 + (loc[k] & 1)), (uint8_t)(loc[k] < CN_LOCS ? loc[k] % 3 : 0)}; }
    }
    #define IS(x) ({ int _k = 0; while (_k < n && id[_k] != (x)) _k++; _k; })
    size_t o = 5; static const char E[] = "SPV_KHR_fragment_shader_barycentric";
    for (i = 5; i < end;) {   // in place: what goes away before a decoration that needs three more words is longer
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; int k;
        if (fs) {
            if (bary && ((op == CN_Capability && w[i + 1] == 5284) || (op == 10 && !strcmp((char *)(w + i + 1), E)))) { i += len; continue; }   // 10: OpExtension
            if (op == OpDecorate && len >= 4 && (w[i + 2] == DecLocation || w[i + 2] == DecBuiltIn) && (k = IS(w[i + 1])) < n) {
                uint32_t v = w[i + 1]; int flat = out[k].attr == 33; i += len; w[o++] = 4u << 16 | OpDecorate; w[o++] = v; w[o++] = DecLocation; w[o++] = out[k].loc; if (flat) { w[o++] = 3u << 16 | OpDecorate; w[o++] = v; w[o++] = 13; }   // 13: NoPerspective
                continue; }
        } else {
            if ((op == OpDecorate || op == 5) && IS(w[i + 1]) < n) { i += len; continue; }   // 5: OpName
            if (((op == OpVariable && IS(w[i + 2]) < n) || (op == OpStore && IS(w[i + 1]) < n))) { i += len; continue; }
            if (op == OpEntryPoint) {
                size_t at = o, e = i + len, s = i + 3; while (s < e && !(w[s] >> 24 == 0 || !(w[s] >> 16 & 255) || !(w[s] >> 8 & 255) || !(w[s] & 255))) s++;   // the name's last word
                for (size_t j = i; j < e; j++) if (j <= s || IS(w[j]) == n) w[o++] = w[j];
                w[at] = (uint32_t)(o - at) << 16 | OpEntryPoint; i = e; continue; }
        }
        memmove(w + o, w + i, len * 4); o += len; i += len;
    }
    #undef IS
    *nw = o; return fs ? n : 0;
}
uint32_t *vka_spv_corner_gs(const vka_corner *c, int n, int prim_id, size_t *out_nw) {
    enum { VOID = 1, FN, F32, V4, V3, U32, I32, PV, U3, APV, PAPV, GLIN, PPV, GLOUT, PI4, PO4, PO3, I0, I1, I2, F0, F1, E0, E1, E2, A4, PA4, MAIN, LABEL, PII, PIO, PRIN, PROUT, IN = 40, OUT = 80, TMP = 120 };
    vec_t o = {0}; int ok = 1; uint32_t t = TMP; uint64_t in = 0; for (int i = 0; i < n; i++) if (c[i].attr < 32) in |= 1ull << c[i].attr;
    #define E(op, ...) do { uint32_t x_[] = {0, __VA_ARGS__}; x_[0] = (uint32_t)(sizeof x_ / 4) << 16 | (op); ok = ok && put_n(&o, x_, sizeof x_ / 4); } while (0)
    { uint32_t h[5] = {0x07230203, 0x10300, 0, TMP + 8 * VKA_CORNERS * 3 + 64, 0}; ok = put_n(&o, h, 5); }
    E(CN_Capability, 1); E(CN_Capability, 2); E(14, 0, 1);   // Shader, Geometry; logical addressing, GLSL450
    size_t ep = o.n; E(OpEntryPoint, 3, MAIN, 0x6e69616d, 0, GLIN, GLOUT);
    #define FACE(v) (ok = ok && put(&o, v))
    if (prim_id) { FACE(PRIN); FACE(PROUT); }
    for (int l = 0; l < 32; l++) if (in >> l & 1) FACE(IN + (uint32_t)l);
    for (int i = 0; i < n; i++) FACE(OUT + (uint32_t)i);
    if (ok) o.w[ep] = (uint32_t)(o.n - ep) << 16 | OpEntryPoint;
    E(16, MAIN, 22); E(16, MAIN, 0, 1); E(16, MAIN, 29); E(16, MAIN, 26, 3);   // triangles, one invocation, a strip of three vertices
    E(OpMemberDecorateL, PV, 0, DecBuiltIn, BIPositionL); E(OpDecorate, PV, 2);   // 2: Block
    if (prim_id) { E(OpDecorate, PRIN, DecBuiltIn, 7); E(OpDecorate, PROUT, DecBuiltIn, 7); }
    for (int l = 0; l < 32; l++) if (in >> l & 1) E(OpDecorate, IN + (uint32_t)l, DecLocation, (uint32_t)l);
    for (int i = 0; i < n; i++) E(OpDecorate, OUT + (uint32_t)i, DecLocation, c[i].loc);
    E(OpTypeVoid, VOID); E(33, FN, VOID); E(OpTypeFloat, F32, 32); E(OpTypeVector, V4, F32, 4); E(OpTypeVector, V3, F32, 3); E(OpTypeInt, U32, 32, 0); E(OpTypeInt, I32, 32, 1); E(30, PV, V4);
    E(OpConstant, U32, U3, 3); E(OpTypeArrayL, APV, PV, U3); E(OpTypePointer, PAPV, SCInput, APV); E(OpVariable, PAPV, GLIN, SCInput); E(OpTypePointer, PPV, SCOutput, PV); E(OpVariable, PPV, GLOUT, SCOutput);
    E(OpTypePointer, PI4, SCInput, V4); E(OpTypePointer, PO4, SCOutput, V4); E(OpTypePointer, PO3, SCOutput, V3); E(OpConstant, I32, I0, 0); E(OpConstant, I32, I1, 1); E(OpConstant, I32, I2, 2);
    E(OpConstant, F32, F0, 0); E(OpConstant, F32, F1, 0x3f800000); E(44, V3, E0, F1, F0, F0); E(44, V3, E1, F0, F1, F0); E(44, V3, E2, F0, F0, F1); E(OpTypeArrayL, A4, V4, U3); E(OpTypePointer, PA4, SCInput, A4);
    if (prim_id) { E(OpTypePointer, PII, SCInput, I32); E(OpTypePointer, PIO, SCOutput, I32); E(OpVariable, PII, PRIN, SCInput); E(OpVariable, PIO, PROUT, SCOutput); }
    for (int l = 0; l < 32; l++) if (in >> l & 1) E(OpVariable, PA4, IN + (uint32_t)l, SCInput);
    for (int i = 0; i < n; i++) E(OpVariable, c[i].attr < 32 ? PO4 : PO3, OUT + (uint32_t)i, SCOutput);
    E(OpFunction, VOID, MAIN, 0, FN); E(248, LABEL);
    for (uint32_t v = 0; v < 3; v++) {
        for (int i = 0; i < n; i++) {
            if (c[i].attr >= 32) { E(OpStore, OUT + (uint32_t)i, E0 + v); continue; }
            E(OpAccessChain, PI4, t, IN + (uint32_t)c[i].attr, I0 + c[i].corner); E(OpLoad, V4, t + 1, t); E(OpStore, OUT + (uint32_t)i, t + 1); t += 2;
        }
        if (prim_id) { E(OpLoad, I32, t, PRIN); E(OpStore, PROUT, t); t++; }
        // The position last: vka_spv_gs_link copies the other inputs of the vertex the last gl_in read names
        E(OpAccessChain, PI4, t, GLIN, I0 + v, I0); E(OpLoad, V4, t + 1, t); E(OpAccessChain, PO4, t + 2, GLOUT, I0); E(OpStore, t + 2, t + 1); t += 3; E(218);   // OpEmitVertex
    }
    E(219); E(OpReturn); E(OpFunctionEnd);
    #undef E
    #undef FACE
    if (!ok) { free(o.w); return NULL; }
    *out_nw = o.n; return o.w;
}
