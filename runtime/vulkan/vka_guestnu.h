// vka_guestnu.h: descriptors picked per vertex or per pixel in a Vulkan game's shader (vka_guestvk.c includes this once; runtime/vulkan/tests/t_guest_nonuniform.c checks it without a GPU)
//
// Vulkan wants NonUniform on what comes from an array of descriptors when the index can differ within one draw; without it a driver may take one invocation's index for the whole group. The console's
// GPU looks at every invocation's own, so its games leave the word out: Super Mario Galaxy keeps the Wii's position matrices in an array of four uniform buffers and picks one per vertex, and on
// Adreno every mesh with more than one matrix, Mario included, came out torn. Every index that is not a constant gets the decoration here; the drivers handle an index that is the same everywhere too
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
enum { NU_UBO = 1, NU_SAMPLED = 2, NU_SSBO = 4, NU_IMAGE = 8 };   // the kinds of array a device can index so (vka_nonuniform), in the order of SPIR-V's capabilities from 5306
static int nu_kind(const uint32_t *w, const uint32_t *def, const uint8_t *old, uint32_t bound, uint32_t var) {   // the kind of descriptor array a variable is, or 0
#define NU_DEF(id) ((id) < bound ? def[id] : 0)
#define NU_IS(at, op) ((at) && (w[at] & 0xffff) == (op))
    uint32_t v = NU_DEF(var), p = NU_IS(v, 59) ? NU_DEF(w[v + 1]) : 0, a = NU_IS(p, 32) ? NU_DEF(w[p + 3]) : 0; if (!NU_IS(a, 28) && !NU_IS(a, 29)) return 0;
    uint32_t sc = w[v + 3], id = w[a + 2], e = NU_DEF(id); if (!e) return 0;
    if (sc == 12) return NU_SSBO;                                      // StorageBuffer
    if (sc == 2) return NU_IS(e, 30) ? old[id] ? NU_SSBO : NU_UBO : 0;   // Uniform: a BufferBlock is a storage buffer of before SPIR-V 1.3
    if (sc != 0) return 0;
    if (NU_IS(e, 26)) return NU_SAMPLED;
    if (NU_IS(e, 27)) e = NU_DEF(w[e + 2]);
    return !NU_IS(e, 25) || w[e + 3] >= 5 ? 0 : w[e + 7] == 2 ? NU_IMAGE : NU_SAMPLED;   // (texel buffers and input attachments stay)
}
// A new module (free it), or NULL: nothing to do. can: the kinds the device has the feature for
uint32_t *vka_gvk_nonuniform(const uint32_t *w, size_t n, int can, size_t *out) {
    static const uint32_t EXT[8] = {8u << 16 | 10, 0x5f565053, 0x5f545845, 0x63736564, 0x74706972, 0x695f726f, 0x7865646e, 0x00676e69};   // OpExtension "SPV_EXT_descriptor_indexing"
    uint32_t bound = n > 5 ? w[3] : 0; if (!can || !bound || bound > 1u << 22) return NULL;
    uint32_t *def = calloc(bound, sizeof *def), *o = NULL; uint8_t *old = calloc(bound, 1), *nu = calloc(bound, 1); size_t caps = 5, deco = 0, k = 0; int kinds = 0;
    if (!def || !old || !nu) goto done;
#define NU_EACH(i) for (size_t i = 5; i < n && w[i] >> 16 && i + (w[i] >> 16) <= n; i += w[i] >> 16)
    NU_EACH(i) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == 17) { caps = i + len; continue; }
        if (op >= 71 && op <= 75 && !deco) deco = i;
        if (op == 71 && len >= 3) { if (w[i + 2] == 5300) goto done; if (w[i + 2] == 3 && w[i + 1] < bound) old[w[i + 1]] = 1; continue; }   // 5300: the shader says it itself
        if (op >= 19 && op <= 32 && len > 1 && w[i + 1] < bound) { def[w[i + 1]] = (uint32_t)i; continue; }
        if (len < 3 || w[i + 2] >= bound) continue;
        if ((op >= 41 && op <= 52) || op == 59) { def[w[i + 2]] = (uint32_t)i; continue; }   // constants and variables
        int got = 0;
        if ((op == 65 || op == 66) && len > 4 && w[i + 3] < bound) {   // access chains
            uint32_t c = NU_DEF(w[i + 4]); got = nu[w[i + 3]];
            if (!got && !(c && (w[c] & 0xffff) != 59)) got = nu_kind(w, def, old, bound, w[i + 3]) & can;
        } else if ((op == 61 || op == 83 || op == 86 || op == 100 || op == 60) && len > 3) {   // a load, copy, sampled image, image or texel pointer of such an image
            if (w[i + 3] < bound) got = nu[w[i + 3]];
            if (op == 86 && len > 4 && w[i + 4] < bound) got |= nu[w[i + 4]];
            if (op == 61) got &= NU_SAMPLED | NU_IMAGE;   // (what a buffer holds is a plain value)
        }
        if (got) { nu[w[i + 2]] = (uint8_t)got; kinds |= got; k++; }
    }
    if (!k || !deco || deco < caps || !(o = malloc((n + 2 * 5 + 8 + 3 * k) * 4))) goto done;
    size_t p = caps; memcpy(o, w, caps * 4);
    o[p++] = 2u << 16 | 17; o[p++] = 5301;
    for (int b = 0; b < 4; b++) if (kinds >> b & 1) { o[p++] = 2u << 16 | 17; o[p++] = 5306u + (uint32_t)b; }
    if (w[1] < 0x10500) { memcpy(o + p, EXT, sizeof EXT); p += 8; }
    memcpy(o + p, w + caps, (deco - caps) * 4); p += deco - caps;
    for (uint32_t id = 0; id < bound; id++) if (nu[id]) { o[p++] = 3u << 16 | 71; o[p++] = id; o[p++] = 5300; }
    memcpy(o + p, w + deco, (n - deco) * 4); *out = p + n - deco;
done:
    free(def); free(old); free(nu); return o;
}
