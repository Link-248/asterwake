// What a graphics pipeline is made from beyond its shaders and layout (vka_pso.c), free of Vulkan so the prewarm list's unit test (runtime/tests/t_android_pwlist.c)
// can read it: zero-filled, then compared bytewise. Formats and enums are VkFormat / Vk* values. The prewarm list (vka_pwlist.h) stores keys as these bytes, with a
// fingerprint of this layout (vka_pw_layout): a change here makes older lists, the profiles' shipped seed lists among them, unreadable (t_android_pwlist checks them)
#ifndef VKA_GKEY_H
#define VKA_GKEY_H
#include <stdint.h>
enum { VKA_MAX_PATCH_SIZE = 32 };   // NVN_DEVICE_INFO_MAX_PATCH_SIZE
typedef struct {   // what a graphics pipeline is made from beyond its shaders and layout: zero-filled, then compared bytewise
    uint32_t cfmt[8], dfmt, sfmt;     // attachment formats (VK_FORMAT_UNDEFINED = none)
    uint8_t ncolor, samples, topo, poly_mode;
    // Keep depth clamp in bit 0 of the original byte, so shipped prewarm lists still mean first vertex.
    // Bit 3 selects sample positions of the draw's own (never set in shipped lists). Bits 4..6 encode outer coverage (1..4) or inner (5). Bit 7 selects the representative fragment test.
    union { uint8_t raster_flags; struct { uint8_t depth_clamp : 1, provoking_last : 1, exclusive : 1, own_pos : 1, conservative : 3, representative : 1; }; };
    uint8_t a2c, logic_en, logic_op, gl_depth, fs_variant, alpha_func, gs_fx;   // a2c: bit 0 alpha to coverage, bit 1 the pixel shader runs per sample; fs_variant: DMSH_VK_MOD_*; alpha_func: NVN_ALPHA_FUNC_* or 0; gs_fx: 1 = the geometry module with the claim (vka_shader_gs_module)
    uint32_t vin_u, vin_s;            // float vertex inputs fed UINT / SINT formats: retyped in the vertex module (vka_spvpatch.c), by location; in both: SINT formats converted to floats there
    // patch_cp: input control points (at most 32), zero for other topologies. vp_swz: the viewport swizzle put into the last stage before the pixels (3 bits each for x, y, z: vka_spv_vp_swizzle);
    // zero in existing lists, and where the viewport itself does it
    union { uint16_t patch_word; struct { uint16_t patch_cp : 6, vp_swz : 9; }; };
    uint16_t disabled_samples;        // high half of the old little-endian patch word, zero in existing seeds
    uint64_t tex_u[5], tex_s[5];      // float textures and images bound to UINT / SINT texture views: retyped in their stage's module (vka_shader_tex_module), by binding range
                                      // (DMSH_VK_STAGE_BINDINGS each: vertex or mesh, tess control or task, tess evaluation, geometry, fragment) and binding in it
    struct { uint8_t en, src, dst, op, srca, dsta, opa, mask; } att[8];
    uint32_t vin_static;              // no vertex input dynamic state: the attributes and bindings below are part of the pipeline
    struct { uint32_t fmt, offset; uint8_t binding, used, pad[2]; } va[32];   // by location
    struct { uint32_t stride, divisor; uint8_t used, pad[3]; } vb[33];         // by binding (stream; VI.zb = the default buffer of inputs no attribute feeds, vka_vdef.h)
} vka_gkey;
_Static_assert(__builtin_offsetof(vka_gkey, patch_word) == 60 && __builtin_offsetof(vka_gkey, tex_u) == 64, "preserve stored pipeline key offsets");
#endif
