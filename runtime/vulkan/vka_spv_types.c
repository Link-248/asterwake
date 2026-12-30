// SPIR-V rewrites, one part: vertex inputs, colour outputs, textures and images whose format is an integer one, which the translator types as float; colour outputs that must be finite
#include "vka_spvpatch_parts.h"

uint32_t *vka_spv_vin_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL; vec_t o = {0};   // cls[id]: 0 untouched, 1 a retyped input or a chain into one, as uint, 2 as int (bit 4: the id is a pointer to a vec4; bit 5: loads convert)
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(cls = calloc(bound, 4))) { snprintf(err, errn, "out of memory"); return NULL; }
    if ((umask | smask) == 0) FAIL("no input");
    uint32_t conv = umask & smask; umask &= ~conv;
    // Pass 1: locations, the types, the Input variables
    uint32_t *loc = calloc(bound, 4); if (!loc) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_u32 = 0, t_i32 = 0, t_v4f = 0, t_v4u = 0, t_v4i = 0, p_in_v4f = 0;
    uint32_t p_in[2][2] = {{0}};   // [uint/int][scalar/vec4] Input pointers that exist
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(loc); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32) t_f32 = w[i + 1];
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3]) t_i32 = w[i + 1]; else t_u32 = w[i + 1]; }
        else if (op == OpTypeVector && len >= 4 && w[i + 3] == 4) {
            if (w[i + 2] == t_f32 && t_f32) t_v4f = w[i + 1]; else if (w[i + 2] == t_u32 && t_u32) t_v4u = w[i + 1]; else if (w[i + 2] == t_i32 && t_i32) t_v4i = w[i + 1]; }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCInput) {
            uint32_t t = w[i + 3];
            if (t == t_v4f && t) p_in_v4f = w[i + 1];
            for (int c = 0; c < 2; c++) { if (t == (c ? t_i32 : t_u32) && t) p_in[c][0] = w[i + 1]; if (t == (c ? t_v4i : t_v4u) && t) p_in[c][1] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    if (!t_f32 || !t_v4f || !p_in_v4f) { free(loc); FAIL("no vec4 float input type"); }
    // New ids for the types the module lacks
    uint32_t nb = bound;
    int need_c[2] = {(umask != 0), (smask != 0)};
    uint32_t t_s[2] = {t_u32, t_i32}, t_v[2] = {t_v4u, t_v4i};
    uint32_t mk_s[2] = {0}, mk_v[2] = {0}, mk_p[2][2] = {{0}};
    for (int c = 0; c < 2; c++) if (need_c[c]) {
        if (!t_s[c]) t_s[c] = mk_s[c] = nb++;
        if (!t_v[c]) t_v[c] = mk_v[c] = nb++;
        if (!p_in[c][0]) p_in[c][0] = mk_p[c][0] = nb++;
        if (!p_in[c][1]) p_in[c][1] = mk_p[c][1] = nb++;
    }
    // The input variables to retype: Location in a mask, type pointer-to-vec4-float
    uint32_t moved[32]; int nmoved = 0, found = 0;
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCInput && w[i + 2] < bound && w[i + 1] == p_in_v4f) {
            uint32_t id = w[i + 2], l = loc[id];
            if (l < 32 && ((umask | smask) >> l & 1)) { cls[id] = (umask >> l & 1 ? 1 : 2) | 16 | (conv >> l & 1 ? 32 : 0); if (nmoved < 32) moved[nmoved++] = id; found |= 1u << l; }
        }
        i += len;
    }
    free(loc);
    if ((uint32_t)found != (umask | smask)) FAIL("inputs %#x are not vec4 float Input variables", (umask | smask) & ~(uint32_t)found);
    // Pass 2: copy, retyping. The globals up to the first function, minus the moved variables; then the new types and the variables; then the functions
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) if (need_c[c]) {
                if (mk_s[c]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_s[c], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_v[c]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_v[c], t_s[c], 4}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_p[c][0]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][0], SCInput, t_s[c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_p[c][1]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][1], SCInput, t_v[c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_in[(cls[moved[k]] & 3) - 1][1], moved[k], SCInput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t rt = w[i + 1], r = w[i + 2];
            // The chain's result: a component (pointer to float) or the vector itself (no index)
            if (r >= bound) FAIL("bad id");
            int vec = len == 4;
            if (!vec && len != 5) FAIL("an access chain of %u indexes into a retyped input", len - 4);
            (void)rt;
            cls[r] = (uint32_t)(c + 1) | (vec ? 16 : 0) | (cls[w[i + 3]] & 32);
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_in[c][vec];
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1, vec = (cls[w[i + 3]] & 16) != 0;
            uint32_t ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = vec ? t_v[c] : t_s[c]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | (cls[w[i + 3]] & 32 ? OpConvertSToF : OpBitcast), ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        // Any other use of a retyped variable or chain (a call argument, a copy): not understood, refused. Debug names, decorations and the entry point's interface are fine
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]] && op != OpVariable) FAIL("opcode %u uses a retyped input (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_fout_retype: float colour outputs drawn into integer targets. On Maxwell / Ampere a colour output is a 32-bit register per component and the target's format decides
// how its bits are read: a pixel shader the translator types as float (its outputs computed with float instructions, or moved through float registers) still writes the bits
// it holds into a UINT / SINT target. Vulkan leaves a float output to an integer attachment undefined, and the library's MOD_UINT / MOD_UINT_MIXED variants exist only for
// shaders whose outputs come from integer bits or constants (vk_android_build.py ps_variants). So for a pipeline where a float output meets an integer attachment, the module's
// Output variables at those locations (a float or a float vector) become the unsigned / signed integer type of as many components, each store into one (whole, or a component
// through an access chain) stores the OpBitcast of its value, and each load of one is bit-cast back. The bits reach the target unchanged, as on the Switch.
// Mario Kart World's fragment dcb0504c844f1ecc (DrivePassShaderDefault, paired with task-less mesh programs: by their shape ShadingRateWrite) writes its UINT target 0 this way
uint32_t *vka_spv_fout_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *loc = NULL, *ty = NULL; vec_t o = {0};   // cls[id]: 1 uint / 2 int, bit 4 the whole variable (else a component chain); ty: for each float type id its components (1..4), 0 none
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no output, or an output both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(loc = calloc(bound, 4)) || !(ty = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}}, p_out_int[2][5] = {{0}};   // [uint/int][components]; the existing types
    uint32_t *ptee = calloc(bound, 4); if (!ptee) FAIL("out of memory");                // Output pointer type → its pointee
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(ptee); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) {
            ptee[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) { if (w[i + 3] == t_int[c] && t_int[c]) p_out_int[c][1] = w[i + 1]; for (int n = 2; n <= 4; n++) if (w[i + 3] == t_ivec[c][n] && t_ivec[c][n]) p_out_int[c][n] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The output variables to retype: Location in a mask, a pointer to a float or float vector
    uint32_t moved[32], mcomp[32]; int nmoved = 0; uint32_t found = 0, need[2] = {0};   // need[c]: bit n = the integer type of n components (and its pointers) is used
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 32 && ((umask | smask) >> l & 1)) {
                if (!n) { free(ptee); FAIL("output %u is not a float or float vector", l); }
                if (len > 4) { free(ptee); FAIL("output %u has an initializer", l); }   // (the translator emits none; re-emitted without it, unwritten components would change)
                if (nmoved == 32) { free(ptee); FAIL("too many outputs"); }
                int c = umask >> l & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16; mcomp[nmoved] = n; moved[nmoved++] = id;
                found |= 1u << l; need[c] |= 1u << n | 2u;   // (the scalar for component chains)
            }
        }
        i += len;
    }
    free(ptee);
    if (found != (umask | smask)) FAIL("outputs %#x are not float Output variables", (umask | smask) & ~found);
    // New ids for the types the module lacks
    uint32_t nb = bound, mk_t[2][5] = {{0}}, mk_p[2][5] = {{0}};
    for (int c = 0; c < 2; c++) for (int n = 1; n <= 4; n++) if (need[c] >> n & 1) {
        if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
        if (!p_out_int[c][n]) p_out_int[c][n] = mk_p[c][n] = nb++;
    }
    if ((need[0] && !t_ivec[0][1]) || (need[1] && !t_ivec[1][1])) FAIL("no scalar type");
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function, as in vka_spv_vin_retype)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 1; n <= 4; n++) if (mk_p[c][n]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][n], SCOutput, t_ivec[c][n]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_out_int[(cls[moved[k]] & 3) - 1][mcomp[k]], moved[k], SCOutput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t r = w[i + 2];
            if (r >= bound) FAIL("bad id");
            if (len != 5 || !(cls[w[i + 3]] & 16)) FAIL("an access chain of %u indexes into a retyped output", len - 4);
            cls[r] = (uint32_t)(c + 1);   // a component: pointer to the integer scalar
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_out_int[c][1];
            i += len; continue;
        }
        if (op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t p = w[i + 1], c = (cls[p] & 3) - 1, n = 1;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            uint32_t tmp = nb++;
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, w[i + 2]}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 2] = tmp;
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t p = w[i + 3], c = (cls[p] & 3) - 1, n = 1, ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped output (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(loc); free(ty);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(loc); free(ty); free(o.w);
    return NULL;
#undef FAIL
}
static int texel_read_op(uint32_t op) {   // a read whose result is the texel vector (operand 3 the image or sampled image)
    return op == OpImageSampleImplicitLod || op == OpImageSampleExplicitLod || op == OpImageSampleProjImplicitLod || op == OpImageSampleProjExplicitLod
        || op == OpImageFetch || op == OpImageGather || op == OpImageRead;
}
// vka_spv_img_retype: shader images and textures the translator types as float, bound to textures of an integer format. On Maxwell / Ampere a formatted surface access
// (SULD.P / SUST.P) and a texture fetch move 32-bit registers, and the bound texture's format decides how their bits are read and written: a float typed shader that packs RGB9E5
// or R11G11B10 texels into integer bits and stores them through an R32_UINT texture view writes those bits (Ocarina of Time's agl_ndsr_vr_light compute shader a335c1db6270c355),
// and one that samples an R16G16_UINT, R32_UINT or RGBA8_UINT view gets the integers in its registers. The translator knows an image's format and a texture's class only from
// the shader facts, and without them (no PC pairing) it declares every formatted image a float image of unknown format and every texture a float texture. Vulkan leaves another
// class than the view's undefined, and a float view of the same size in its place (vka_tex.c class_twin) converts: an R16G16 or R8G8B8A8 one as floats or normalized values,
// and even an R32 float view may flush the bits that make a denormal or NaN. So for a pipeline that binds integer textures there, the module's UniformConstant image and
// sampled image variables at set 0 bindings base + n (n in umask / smask) become images of uint / int sampled type, each read, fetch, sample or gather is bit-cast back to
// the float vector the body expects and each texel written is the bit-cast of its float vector: the bits pass unchanged, as on the Switch. Taken: non-arrayed bindings of an
// unknown-format float storage image, a float sampled image or a combined float image and sampler (not a depth image), and fixed descriptor arrays of buffer textures of one numeric class; any other use of them (a depth comparison, a sparse
// read, an atomic through a texel pointer, a copy, a call argument) refuses the module
uint32_t *vka_spv_img_retype(const uint32_t *w, size_t nw, uint32_t base, uint64_t umask, uint64_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *bind = NULL, *set = NULL, *ty = NULL, *rt = NULL, *ptee = NULL, *si_of = NULL, *limg = NULL; vec_t o = {0};
    // cls[id]: 1 uint / 2 int (bit 4: a retyped variable, else a loaded image; bit 5: a sampled image, bit 6: a descriptor array variable); ty[id]: components of a float scalar / vector type; rt[id]: an id's
    // result type; si_of[id]: the image type of sampled image type id
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no image, or an image both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(bind = calloc(bound, 4)) || !(set = calloc(bound, 4)) || !(ty = calloc(bound, 4)) || !(rt = calloc(bound, 4)) || !(ptee = calloc(bound, 4))
        || !(si_of = calloc(bound, 4)) || !(limg = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) bind[i] = set[i] = ~0u;
    enum { MAXIMG = 16 };
    struct { uint32_t f[8]; } img[MAXIMG]; uint32_t img_id[MAXIMG]; int nimg = 0;   // every OpTypeImage: its 8 operand words after the result (sampled type .. format)
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}};
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecBinding) bind[w[i + 1]] = w[i + 3]; else if (w[i + 2] == DecDescriptorSet) set[w[i + 1]] = w[i + 3]; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypeImage && len >= 9 && w[i + 1] < bound) { if (nimg == MAXIMG) FAIL("more than %d image types", MAXIMG); img_id[nimg] = w[i + 1]; memset(img[nimg].f, 0, 32); memcpy(img[nimg].f, w + i + 2, 7 * 4); nimg++; }
        else if (op == OpTypeSampledImage && len >= 3 && w[i + 1] < bound) si_of[w[i + 1]] = w[i + 2];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCUniformConstant && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        if ((i >= first_fn || op == OpConstant || op == OpConstantComposite || op == OpConstantNull || op == OpUndef) && len >= 3 && w[i + 1] < bound && w[i + 2] < bound
            && op != OpStore && op != OpImageWrite && op != OpDecorate && op != OpName && op != OpFunction) rt[w[i + 2]] = w[i + 1];
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The variables to retype: set 0, binding base + n of a mask, a pointer to a float, non-arrayed, unknown-format storage image (Sampled 2), a float sampled image (Sampled 1)
    // or a sampled image type of one (a combined image and sampler)
    enum { MAXV = 64 };
    uint32_t vid[MAXV], vimg[MAXV], length[MAXV]; int nv = 0; uint64_t found = 0;
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCUniformConstant && w[i + 2] < bound && w[i + 1] < bound) {
            uint32_t id = w[i + 2], b = bind[id];
            if (set[id] == 0 && b >= base && b - base < 64 && ((umask | smask) >> (b - base) & 1)) {
                uint32_t pt = ptee[w[i + 1]], count = 0;
                int k, comb;
                for (;;) {
                    comb = pt < bound && si_of[pt];
                    if (comb) pt = si_of[pt];
                    for (k = 0; k < nimg && img_id[k] != pt; k++) {}
                    if (k < nimg) break;
                    if (count) FAIL("binding %u is not an array of images", b);
                    for (size_t j = 5; j < first_fn; j += w[j] >> 16) {
                        if (w[j] == ((4u << 16) | OpTypeArray) && w[j + 1] == pt) {
                            pt = w[j + 2]; count = w[j + 3]; break;
                        }
                    }
                    if (!count) FAIL("binding %u is not an image or a fixed descriptor array", b);
                }
                const uint32_t *f = img[k].f;   // sampled type, dim, depth, arrayed, ms, sampled, format
                int storage = f[5] == 2 && f[6] == 0 && !comb, sampled = f[5] == 1 && f[2] != 1;
                if (f[0] != t_f32 || !(storage || sampled)) FAIL("binding %u is not a float storage image of unknown format or a float texture", b);
                if (count && f[1] != 5) FAIL("binding %u is an array of non-buffer images", b);
                if (nv == MAXV) FAIL("too many images");
                int c = umask >> (b - base) & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16 | (comb ? 32 : 0) | (count ? 64 : 0);
                limg[id] = (uint32_t)k + 1; length[nv] = count; vid[nv] = id; vimg[nv++] = (uint32_t)k;
                found |= 1ull << (b - base);
            }
        }
        i += len;
    }
    if (found != (umask | smask)) FAIL("bindings %#llx are not image or texture variables", (unsigned long long)((umask | smask) & ~found));
    // New ids: the integer scalar / vector types the module lacks, an integer twin of each image type taken (or the existing one), its sampled image type (for a texture),
    // and pointers to them
    uint32_t nb = bound, mk_t[2][5] = {{0}}, need[2] = {0};
    for (int k = 0; k < nv; k++) need[(cls[vid[k]] & 3) - 1] = 1;
    for (int c = 0; c < 2; c++) if (need[c]) for (int n = 1; n <= 4; n++) if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
    uint32_t twin[MAXIMG][2] = {{0}}, mk_twin[MAXIMG][2] = {{0}}, ptwin[MAXIMG][2] = {{0}}, mk_ptwin[MAXIMG][2] = {{0}};
    uint32_t stwin[MAXIMG][2] = {{0}}, mk_stwin[MAXIMG][2] = {{0}}, pstwin[MAXIMG][2] = {{0}}, mk_pstwin[MAXIMG][2] = {{0}};
    for (int k = 0; k < nv; k++) {
        int c = (cls[vid[k]] & 3) - 1, m = (int)vimg[k], comb = (cls[vid[k]] & 32) != 0;
        if (!twin[m][c]) {
            for (int j = 0; j < nimg; j++) if (img[j].f[0] == t_int[c] && t_int[c] && !memcmp(img[j].f + 1, img[m].f + 1, 6 * 4)) twin[m][c] = img_id[j];
            if (!twin[m][c]) twin[m][c] = mk_twin[m][c] = nb++;
            if (img[m].f[5] == 1) {   // a texture: its sampled image type (OpSampledImage of a separate one makes it too)
                for (uint32_t x = 0; x < bound && !mk_twin[m][c] && !stwin[m][c]; x++) if (si_of[x] == twin[m][c]) stwin[m][c] = x;
                if (!stwin[m][c]) stwin[m][c] = mk_stwin[m][c] = nb++;
            }
        }
        uint32_t (*pt)[2] = comb ? pstwin : ptwin, (*mk)[2] = comb ? mk_pstwin : mk_ptwin, pointee = comb ? stwin[m][c] : twin[m][c];
        if (pt[m][c]) continue;
        for (uint32_t p = 0; p < bound && !pt[m][c]; p++) if (ptee[p] == pointee && pointee < bound) pt[m][c] = p;
        if (!pt[m][c]) pt[m][c] = mk[m][c] = nb++;
    }
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int m = 0; m < nimg; m++) for (int c = 0; c < 2; c++) {
                if (mk_twin[m][c]) { uint32_t x[9] = {9u << 16 | OpTypeImage, mk_twin[m][c], t_ivec[c][1]}; memcpy(x + 3, img[m].f + 1, 6 * 4); if (!put_n(&o, x, 9)) FAIL("out of memory"); }
                if (mk_stwin[m][c]) { uint32_t x[3] = {3u << 16 | OpTypeSampledImage, mk_stwin[m][c], twin[m][c]}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
                if (mk_ptwin[m][c]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_ptwin[m][c], SCUniformConstant, twin[m][c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_pstwin[m][c]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_pstwin[m][c], SCUniformConstant, stwin[m][c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nv; k++) {
                uint32_t v = vid[k], m = vimg[k], c = (cls[v] & 3) - 1;
                uint32_t ptr = cls[v] & 32 ? pstwin[m][c] : ptwin[m][c];
                if (length[k]) {
                    uint32_t arr = nb++; ptr = nb++;
                    uint32_t types[] = {4u << 16 | OpTypeArray, arr, cls[v] & 32 ? stwin[m][c] : twin[m][c], length[k],
                                        4u << 16 | OpTypePointer, ptr, SCUniformConstant, arr};
                    if (!put_n(&o, types, 8)) FAIL("out of memory");
                }
                uint32_t x[] = {4u << 16 | OpVariable, ptr, v, SCUniformConstant};
                if (!put_n(&o, x, 4)) FAIL("out of memory");
            }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && w[i + 3] < bound && (cls[w[i + 3]] & 64) && w[i + 2] < bound) {
            uint32_t v = w[i + 3], dst = w[i + 2], c = (cls[v] & 3) - 1, m = limg[v] - 1;
            limg[dst] = limg[v]; cls[dst] = cls[v] & ~64u;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = cls[v] & 32 ? pstwin[m][c] : ptwin[m][c];
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && (cls[w[i + 3]] & 16) && w[i + 2] < bound) {
            uint32_t v = w[i + 3], c = (cls[v] & 3) - 1, m = limg[v] - 1;
            if (cls[v] & 64) FAIL("load of a whole descriptor array");
            cls[w[i + 2]] = (c + 1) | (cls[v] & 32); limg[w[i + 2]] = limg[v];
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = cls[v] & 32 ? stwin[m][c] : twin[m][c];
            i += len; continue;
        }
        if ((op == OpSampledImage || op == OpImage) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]] && w[i + 2] < bound) {   // a texture and a sampler combined, or the image of a combined one
            uint32_t x3 = w[i + 3], c = (cls[x3] & 3) - 1, m = limg[x3] - 1;
            if (!limg[x3] || (op == OpSampledImage) == ((cls[x3] & 32) != 0)) FAIL("opcode %u on a retyped image of the other kind (id %u)", op, x3);
            if (op == OpSampledImage && !stwin[m][c]) FAIL("a storage image combined with a sampler (id %u)", x3);
            cls[w[i + 2]] = (c + 1) | (op == OpSampledImage ? 32 : 0); limg[w[i + 2]] = m + 1;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = op == OpSampledImage ? stwin[m][c] : twin[m][c];
            i += len; continue;
        }
        if (texel_read_op(op) && len >= 5 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t c = (cls[w[i + 3]] & 3) - 1, ft = w[i + 1], r = w[i + 2], n = ft < bound ? ty[ft] : 0, tmp = nb++;
            if (!n) FAIL("a read of a retyped image into a non-float type %u", ft);
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op == OpImageWrite && len >= 4 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t c = (cls[w[i + 1]] & 3) - 1, tx = w[i + 3], ft = tx < bound ? rt[tx] : 0, n = ft && ft < bound ? ty[ft] : 0, tmp = nb++;
            if (!n) FAIL("a write of a non-float texel (id %u) into a retyped image", tx);
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, tx}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 3] = tmp;
            i += len; continue;
        }
        int query = op == OpImageQuerySize || op == OpImageQuerySizeLod || op == OpImageQueryLevels || op == OpImageQuerySamples || op == OpImageQueryLod;   // (the image operand only: their results are integers, or the LOD)
        if (!query && op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString
            && op != OpMemberDecorateString && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped image (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(bind); free(set); free(ty); free(rt); free(ptee); free(si_of); free(limg);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(bind); free(set); free(ty); free(rt); free(ptee); free(si_of); free(limg); free(o.w);
    return NULL;
#undef FAIL
}
int no_result(uint32_t op) {   // function-body instructions without a result type (the rest carry [type, result] in words 1-2)
    return op == OpStore || op == OpBranch || op == OpBranchConditional || op == OpSwitch || op == OpReturn || op == OpReturnValue || op == OpKill || op == OpUnreachable
        || op == OpSelectionMerge || op == OpLoopMerge || op == OpLabel || op == OpCopyMemory || op == OpCopyMemorySized || op == OpImageWrite || op == OpAtomicStore
        || op == OpTerminateInvocation || op == OpFunctionEnd || op == 224 || op == 225 || op == 8 || op == 317 || op == 5380 || op == 218 || op == 219;
}

// A pixel shader's colour outputs by location: the components it can write (bit c of comp[loc], loc < 8), for the colour write mask (vka_draw.c). A whole-variable store
// writes all of the variable's components, a chain with a constant index its component, any other use of the variable (a chain with a variable index, a copy, a call) all
// of them; a component the variable does not have (a vec3 output at an RGBA target) is never written. 0 = done; -1 when the module is not read (outputs split by Component
// decorations, not SPIR-V): the caller then masks nothing more than before
int vka_spv_fout_comps(const uint32_t *w, size_t nw, uint8_t comp[8], uint32_t *inputs) {
    enum { DecComponent = 2 };
    uint32_t in = 0;
    *inputs = 0;
    memset(comp, 0, 8);
    if (nw < 5 || w[0] != 0x07230203) return -1;
    uint32_t bound = w[3];
    uint32_t *loc = calloc(bound, 4), *ty = calloc(bound, 4), *ptee = calloc(bound, 4), *cval = calloc(bound, 4); uint8_t *isc = calloc(bound, 1), *var = calloc(bound, 1);
    int rc = -1;
    if (!loc || !ty || !ptee || !cval || !isc || !var) goto out;
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, ncomp_of[8] = {0}, var_of[8] = {0};
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) goto out;
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecLocation) loc[w[i + 1]] = w[i + 3]; else if (w[i + 2] == DecComponent) goto out; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && w[i + 1] < bound) ty[w[i + 1]] = 1;   // (an integer output: its components count the same)
        else if (op == OpTypeVector && len >= 4 && w[i + 2] < bound && ty[w[i + 2]] && w[i + 1] < bound) ty[w[i + 1]] = w[i + 3];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpConstant && len >= 4 && w[i + 2] < bound) { isc[w[i + 2]] = 1; cval[w[i + 2]] = w[i + 3]; }
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCInput && w[i + 2] < bound) {
            uint32_t l = loc[w[i + 2]];
            if (l < 32) in |= 1u << l;
        }
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 8 && n >= 1 && n <= 4) { var[id] = 1; var_of[l] = id; ncomp_of[l] = n; if (len > 4) comp[l] = (uint8_t)((1u << n) - 1); }   // (an initializer writes them all)
        }
        i += len;
    }
    (void)t_f32;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op != OpVariable && op != OpDecorate && op != OpMemberDecorate && op != OpName && op != OpEntryPoint && op != OpLoad && op != OpConstant && op > 17) {   // (not the literals of debug, mode and constant instructions)
            int chain = (op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5;
            for (uint32_t k = 1; k < len; k++) {
                uint32_t id = w[i + k]; if (id >= bound || !var[id]) continue;
                uint32_t l = loc[id], all = (1u << ncomp_of[l]) - 1;
                if (chain && k == 3) { uint32_t x = w[i + 4]; comp[l] |= (uint8_t)(x < bound && isc[x] && cval[x] < ncomp_of[l] ? 1u << cval[x] : all); }
                else comp[l] |= (uint8_t)all;
            }
        }
        i += len;
    }
    (void)var_of;
    *inputs = in;
    rc = 0;
out:
    free(loc); free(ty); free(ptee); free(cval); free(isc); free(var);
    return rc;
}

// vka_spv_fout_finite: a pixel shader's float colour outputs written as 0 where the value is NaN or infinite. Each store into an Output variable with a Location that is a
// float or a float vector (the whole variable, or one component through a one-index access chain) stores OpSelect(OpIsNan | OpIsInf, 0, value) instead, component-wise for
// a vector. For a shader named by the profile's fs_nan_zero: Ocarina of Time's ground mist (5ad65c0eefd09c7f) divides by a sum that is 0 where the mist's density is 0 and
// writes a NaN colour with alpha 0, which Adreno keeps in the scene colour and the later passes spread into a white cloud (docs/reference/shaders.md "A pixel shader that
// writes NaN with alpha 0 left a white cloud"). A malloc'd copy (*out_nw words, *sites the stores rewritten); NULL with err empty when the module has no such store,
// NULL with the reason in err when an output is used in a way this does not rewrite (an access chain of more than one index, a pointer handed on)
// clear_only: only where the same output's alpha is 0, which is all the console's rule needs: its driver sets SET_BLEND_FLOAT_OPTION_ZERO_TIMES_ANYTHING_IS_ZERO at start
// (the stream it sends first holds 0x80010670), so such a colour adds nothing under an alpha blend there. Any other NaN or infinity stays as the shader wrote it. Red, green
// and blue stores move behind the alpha store of their block, whose value they test; the translator writes every output that way, so a whole-vector store is left alone
enum { OpIsNan = 156, OpIsInf = 157, OpLogicalOr = 166, OpLogicalAnd = 167, OpFOrdEqual = 180 };
uint32_t *vka_spv_fout_finite(const uint32_t *w, size_t nw, int clear_only, size_t *out_nw, int *sites, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *loc = NULL, *ty = NULL, *ptee = NULL, *cst = NULL, *var = NULL; vec_t o = {0};   // cls[id]: the components (1..4) a store through this pointer writes; ty[type id]: a float type's components
    if (err && errn) err[0] = 0;
    if (sites) *sites = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(cls = calloc(bound, 4)) || !(loc = calloc(bound, 4)) || !(ty = calloc(bound, 4)) || !(ptee = calloc(bound, 4)) ||
        !(cst = calloc(bound, 4)) || !(var = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_bool = 0, t_fvec[5] = {0}, t_bvec[5] = {0};
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; t_fvec[1] = t_f32; }
        else if (op == OpConstant && len == 4 && w[i + 2] < bound) cst[w[i + 2]] = w[i + 3];
        else if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) { ty[w[i + 1]] = w[i + 3]; t_fvec[w[i + 3]] = w[i + 1]; }
            if (w[i + 2] == t_bool && t_bool) t_bvec[w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound && first_fn == nw) {
            uint32_t pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (n && loc[w[i + 2]] != ~0u) cls[w[i + 2]] = n | 16;   // (a built-in output such as FragDepth has no Location: left as it is)
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    // The stores to rewrite, and the uses this does not follow
    uint32_t need = 0; int nsites = 0;   // need: bit n = a store of n components
    for (size_t i = first_fn; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            if (len != 5 || !(cls[w[i + 3]] & 16) || (cls[w[i + 3]] & 7) < 2 || w[i + 2] >= bound) FAIL("an access chain of %u indexes into a colour output", len - 4);
            cls[w[i + 2]] = 1;   // one component: a pointer to the float
            var[w[i + 2]] = w[i + 3]; cst[w[i + 2]] = w[i + 4] < bound ? cst[w[i + 4]] : ~0u;   // and which one, of which output
        }
        else if (op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            if (clear_only && !var[w[i + 1]]) { i += len; continue; }   // a whole vector
            need |= 1u << (cls[w[i + 1]] & 7); nsites++;
        }
        else if (op == OpFunctionCall || op == OpImageTexelPointer || op == OpCopyMemory || op == OpCopyMemorySized || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain ||
                 op == OpCopyObject || op == OpSelect || op == OpPhi || op == OpReturnValue || (op >= 227 && op <= 242))
            for (uint32_t k = 1; k < len; k++) if (w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u hands on a colour output's pointer (id %u)", op, w[i + k]);
        i += len;
    }
    if (!nsites) { free(cls); free(loc); free(ty); free(ptee); free(cst); free(var); return NULL; }   // (err empty: nothing to do)
    // New ids: the bool types the module lacks, and a null constant per float type stored
    uint32_t nb = bound, mk_bool = 0, mk_bvec[5] = {0}, zero[5] = {0}; size_t pend[32]; int npend = 0, done = 0;
    if (!t_bool) t_bool = mk_bool = nb++;
    for (int n = 2; n <= 4; n++) if ((need >> n & 1) && !t_bvec[n]) t_bvec[n] = mk_bvec[n] = nb++;
    t_bvec[1] = t_bool;
    for (int n = 1; n <= 4; n++) if (need >> n & 1) { if (!t_fvec[n]) FAIL("no float type of %d components", n); zero[n] = nb++; }
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {   // the new types and constants go right before the first function
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            for (int n = 2; n <= 4; n++) if (mk_bvec[n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_bvec[n], t_bool, (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            for (int n = 1; n <= 4; n++) if (zero[n]) { uint32_t x[3] = {3u << 16 | OpConstantNull, t_fvec[n], zero[n]}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
        }
        if (clear_only && i >= first_fn) {
            int st = op == OpStore && len >= 3 && w[i + 1] < bound && var[w[i + 1]], alpha = st && cst[w[i + 1]] == 3, end = (op >= 246 && op <= 255 && op != OpLabel) || op == OpFunctionCall || (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]);
            if (st && !alpha && npend < 32) { pend[npend++] = i; i += len; continue; }
            uint32_t clear = 0; int left = 0;
            for (int k = 0; k < npend && (alpha || end); k++) {   // the waiting colour stores: behind their alpha's value, or unchanged at the block's end or before a read
                const uint32_t *q = w + pend[k]; uint32_t v = q[2], ql = q[0] >> 16;
                if (alpha && var[q[1]] != var[w[i + 1]]) { pend[left++] = pend[k]; continue; }
                if (alpha) {
                    if (!clear) { clear = nb++; uint32_t x[5] = {5u << 16 | OpFOrdEqual, t_bool, clear, w[i + 2], zero[1]}; if (!put_n(&o, x, 5)) FAIL("out of memory"); }
                    uint32_t a = nb++, b = nb++, c = nb++, d = nb++; v = nb++; done++;
                    uint32_t x[24] = {4u << 16 | OpIsNan, t_bool, a, q[2], 4u << 16 | OpIsInf, t_bool, b, q[2], 5u << 16 | OpLogicalOr, t_bool, c, a, b,
                                      5u << 16 | OpLogicalAnd, t_bool, d, c, clear, 6u << 16 | OpSelect, t_f32, v, d, zero[1], q[2]};
                    if (!put_n(&o, x, 24)) FAIL("out of memory");
                }
                if (!put_n(&o, q, ql)) FAIL("out of memory");
                o.w[o.n - ql + 2] = v;
            }
            if (alpha || end) npend = left;
        }
        else if (i >= first_fn && op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t n = cls[w[i + 1]] & 7, a = nb++, b = nb++, c = nb++, d = nb++;
            uint32_t x[19] = {4u << 16 | OpIsNan, t_bvec[n], a, w[i + 2], 4u << 16 | OpIsInf, t_bvec[n], b, w[i + 2], 5u << 16 | OpLogicalOr, t_bvec[n], c, a, b,
                              6u << 16 | OpSelect, t_fvec[n], d, c, zero[n], w[i + 2]};
            if (!put_n(&o, x, 19) || !put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 2] = d;
            i += len; continue;
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    if (clear_only) nsites = done;
    o.w[3] = nb;
    free(cls); free(loc); free(ty); free(ptee); free(cst); free(var);
    if (!nsites) { free(o.w); return NULL; }
    if (sites) *sites = nsites;
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(loc); free(ty); free(ptee); free(cst); free(var); free(o.w);
    return NULL;
#undef FAIL
}
// vka_spv_int_uses: which float textures and images of a module hold whole numbers, by what its code does with their texels, so that the module's integer form
// (vka_spv_img_retype) can be made before the game binds a texture to them. A texel is followed through copies, selections and the shader's own variables: integer arithmetic, compares, shifts,
// bit fields and conversions from an integer say whole number, any float operation on it says float, and for a texel that is written what made it says the same. *all: the bindings (base + n) that say whole
// number; for a buffer texture also those that say nothing (it is only copied on: 32-bit texels are the same words in either form). *buf: the buffer textures among them.
// A guess: the caller keeps the float form beside it. Against the textures bound in recorded play (issues-823/inttex, 2026-12-25): right for 123 of 123 of Sparking! Zero, 302 of 308 of Prime 4,
// 54 of 56 of EVERSPACE, 28 of 35 of Z-A; about 1 in 30 of the other textures is called whole number too
enum { IU_INT = 1, IU_FLOAT = 2, IU_UINT = 4, IU_SINT = 8 };
static int iu_op(uint32_t op) {   // what an operation says about its operands
    switch (op) {
    case 111: case 112: case 126: case 128: case 130: case 132: case 134: case 135: case 137: case 138: case 139: case 149: case 150: case 151: case 152:
    case 194: case 195: case 196: case 197: case 198: case 199: case 200: case 201: case 202: case 203: case 204: case 205: return IU_INT;
    case 109: case 110: case 115: case 116: case 127: case 129: case 131: case 133: case 136: case 140: case 141: case 142: case 143: case 145: case 148: case 156: case 157: return IU_FLOAT;
    default: return (op >= 170 && op <= 179) ? IU_INT : (op >= 180 && op <= 191) || (op >= 207 && op <= 215) ? IU_FLOAT : 0;
    }
}
static int iu_ext(uint32_t n, int result) {   // a GLSL.std.450 instruction, the same; result: about what it makes (54 to 59 pack floats into a word, 60 to 65 unpack one)
    return n == 5 || n == 7 || n == 38 || n == 39 || n == 41 || n == 42 || n == 44 || n == 45 || (n >= 54 && n < 60 && result) || (n >= 60 && n < 66 && !result) || (n >= 73 && n <= 75) ? IU_INT : IU_FLOAT;
}
// For vertex inputs follow the same uses from a load of an Input vec4 instead of a texel. The bitcast to an integer gives the sign.
// Neither a bitcast alone nor a numerical conversion from float is evidence for an integer fetch.
static void iu_uses(const uint32_t *w, size_t nw, uint32_t base, int vin, uint64_t *all, uint64_t *buf) {
    *all = *buf = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 1u << 22) return;
    const uint32_t bound = w[3];
    uint8_t *use = calloc(bound, 1), *made = calloc(bound, 1), *type = calloc(bound, 1), *own = calloc(bound, 1), *exp = calloc(bound, 1);   // type: 1 a float image, 2 a float buffer image (1 and 2: of the variable too); own: 1 the shader's own variable; exp: the constant of an exponent mask
    uint32_t *bind = malloc(bound * sizeof *bind), *set = calloc(bound, sizeof *set), *root = calloc(bound, sizeof *root), t_f32 = 0; uint64_t cand[2] = {0}, seen = 0, rw[2][2] = {{0}};
    if (!use || !made || !type || !own || !exp || !bind || !set || !root) goto out;
    memset(bind, 0xff, bound * sizeof *bind);
    size_t fn = nw;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {   // every operand read below is checked here
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        if (!len || i + len > nw) goto out;
        if (op == OpFunction && fn == nw) fn = i;
        if (len < 3 || a[0] >= bound) continue;
        if (op == OpDecorate && len >= 4) { if (a[1] == (vin ? DecLocation : DecBinding)) bind[a[0]] = a[2]; else if (a[1] == DecDescriptorSet) set[a[0]] = a[2]; }
        else if (op == OpTypeFloat && a[1] == 32) t_f32 = a[0];
        else if (vin && op == OpTypeInt && len >= 4 && a[1] == 32) type[a[0]] = a[2] ? IU_SINT : IU_UINT;
        else if (vin && op == OpTypeVector && len >= 4 && a[1] < bound) type[a[0]] = a[1] == t_f32 && a[2] == 4 ? 1 : type[a[1]];
        else if (!vin && op == OpTypeImage && len >= 9) type[a[0]] = a[1] == t_f32 && a[3] != 1 ? a[2] == 5 ? 2 : 1 : 0;
        else if (!vin && (op == OpTypeSampledImage || op == OpTypeArray) && a[1] < bound) { if (op == OpTypeSampledImage || type[a[1]] == 2) type[a[0]] = type[a[1]]; }   // (an array of images that are no buffers is not retyped)
        else if (op == OpTypePointer && len >= 4 && a[2] < bound) { if (a[1] == (vin ? SCInput : SCUniformConstant)) type[a[0]] = type[a[2]]; }
        else if (op == OpConstant && len >= 4 && a[1] < bound) exp[a[1]] = a[2] == 0x7f800000u;
        else if (op == OpVariable && len >= 4 && a[1] < bound) {
            root[a[1]] = a[1]; own[a[1]] = a[2] == 7 || a[2] == 6;   // Function, Private
            uint32_t b = bind[a[1]]; int t = vin ? a[2] == SCInput && type[a[0]] == 1 && b < 32 : a[2] == SCUniformConstant ? type[a[0]] : 0;
            if (t && !set[a[1]] && b >= base && b - base < 64) { cand[t - 1] |= 1ull << (b - base); type[a[1]] = (uint8_t)t; } else type[a[1]] = 0;
        }
    }
    if (!(cand[0] | cand[1])) goto out;
    #define ID(x) ((x) < bound ? (x) : 0)
    #define JOIN(to, from) do { uint8_t v_ = (to) | (from); if (v_ != (to)) { (to) = v_; again = 1; } } while (0)
    for (size_t i = fn; i < nw; i += w[i] >> 16) {   // what each value is used for and made by, itself; and the image behind each loaded one
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1; int k = iu_op(op);
        if (len < 4) continue;
        if (op == OpLoad || op == OpAccessChain || op == OpInBoundsAccessChain || op == OpSampledImage || op == OpImage || op == 83) root[ID(a[1])] = root[ID(a[2])];
        if (op == 12 && len >= 6) { for (uint32_t j = 4; j < len - 1; j++) use[ID(a[j])] |= iu_ext(a[3], 0); made[ID(a[1])] |= iu_ext(a[3], 1); }   // (iu_op has none for it)
        if (vin && (op == OpAccessChain || op == OpInBoundsAccessChain)) for (uint32_t j = 3; j < len - 1; j++) use[ID(a[j])] |= IU_INT;
        if (!k) continue;
        made[ID(a[1])] |= op == 111 || op == 112 ? IU_FLOAT : op == 109 || op == 110 ? IU_INT : k;   // (a conversion makes the other kind)
        if (op == 199 && len >= 5 && (exp[ID(a[2])] || exp[ID(a[3])])) continue;   // (a test for NaN: a float's words)
        for (uint32_t j = 2; j < len - 1 && (op < 201 || op > 203 || j < 6); j++) use[ID(a[j])] |= k;
    }
    use[0] = made[0] = 0;
    for (int again = 1, n = 0; again && n < 64; n++) {   // along the copies until nothing changes: a loop's values come round again
        again = 0;
        for (size_t i = fn; i < nw; i += w[i] >> 16) {
            uint32_t op = w[i] & 0xffff, len = w[i] >> 16, from = 0, to = 0, step = 1; const uint32_t *a = w + i + 1;
            if (op == OpStore && len >= 3) { uint32_t v = root[ID(a[0])], x = ID(a[1]); if (own[v]) { JOIN(use[x], use[v]); JOIN(made[v], made[x]); } continue; }
            if (len < 4) continue;
            if (op == OpLoad) { uint32_t v = root[ID(a[2])], x = ID(a[1]); if (own[v]) { JOIN(use[v], use[x]); JOIN(made[x], made[v]); } continue; }
            if (vin && op == OpBitcast && (use[ID(a[1])] & IU_INT)) JOIN(use[ID(a[1])], type[ID(a[0])] & (IU_UINT | IU_SINT));
            switch (op) {
            case OpBitcast: case 81: case 83: from = 2; to = 3; break;   // composite extract, copy
            case 79: case 82: from = 2; to = 4; break;                   // vector shuffle, composite insert
            case 80: from = 2; to = len - 1; break;                      // composite construct
            case 169: from = 3; to = 5; break;                           // select
            case 245: from = 2; to = len - 1; step = 2; break;           // phi
            default: continue;
            }
            for (uint32_t j = from; j < to && j < len - 1; j += step) { JOIN(use[ID(a[j])], use[ID(a[1])]); JOIN(made[ID(a[1])], made[ID(a[j])]); }
        }
    }
    for (size_t i = fn; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16, v; const uint32_t *a = w + i + 1; int k;
        if (vin) {
            if (op != OpLoad || len < 4) continue;
            v = root[ID(a[2])]; k = use[ID(a[1])];
            if (type[v] != 1 || bind[v] >= 32) continue;
            uint64_t bit = 1ull << bind[v];
            if (k & IU_FLOAT) seen |= bit;
            if (k & IU_UINT) rw[0][0] |= bit;
            if (k & IU_SINT) rw[1][0] |= bit;
            continue;
        }
        if (texel_read_op(op) && len >= 5) { v = root[ID(a[2])]; k = use[ID(a[1])]; }
        else if (op == OpImageWrite && len >= 4) { v = root[ID(a[0])]; k = made[ID(a[2])]; }
        else continue;
        if (!type[v] || bind[v] < base || bind[v] - base > 63) continue;
        uint64_t bit = 1ull << (bind[v] - base); seen |= bit;
        if (k & IU_INT) rw[0][type[v] - 1] |= bit;
        if (k & IU_FLOAT) rw[1][type[v] - 1] |= bit;
    }
    #undef ID
    #undef JOIN
    if (vin) {   // evidence for both signs at a location is ambiguous; both bits set would request a numerical conversion
        *all = rw[0][0] & ~(seen | rw[1][0]); *buf = rw[1][0] & ~(seen | rw[0][0]);
        goto out;
    }
    *buf = cand[1] & ~cand[0] & seen & ~rw[1][1]; *all = *buf | (rw[0][0] & ~rw[1][0] & ~cand[1]);
out:
    free(use); free(made); free(type); free(own); free(exp); free(bind); free(set); free(root);
}
void vka_spv_int_uses(const uint32_t *w, size_t nw, uint32_t base, uint64_t *all, uint64_t *buf) {
    iu_uses(w, nw, base, 0, all, buf);
}
void vka_spv_vin_uses(const uint32_t *w, size_t nw, uint32_t *u, uint32_t *s) {
    uint64_t a, b; iu_uses(w, nw, 0, 1, &a, &b); *u = (uint32_t)a; *s = (uint32_t)b;
}
