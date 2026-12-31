// The disk ids used both to prepare and to load a shader part (vka_psoparts.c). No Vulkan device.
#include <stdio.h>
#include <stdlib.h>
#include "vulkan/vka_partid.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "parts line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

// The original 64 bytes, including the three unused ones. Compare across the old fields, with and without a depth constant.
static uint64_t original(const vka_gkey *k, int fs, int slot, int depth) {
    struct { uint64_t key, content, layout, tex_u, tex_s, out; uint32_t vin_u, vin_s; uint8_t fs, gl_depth, variant, alpha, id_slot, pad[3]; } u = {11, 22, 33, .fs = (uint8_t)fs};
    u.tex_u = k->tex_u[fs ? 4 : 0]; u.tex_s = k->tex_s[fs ? 4 : 0];
    if (fs) { u.id_slot = (uint8_t)slot; u.variant = k->fs_variant; u.alpha = k->alpha_func; if (u.variant == 4) u.out = vka_pw_fnv(k->cfmt, sizeof k->cfmt, VKA_PW_FNV0); }
    else { u.vin_u = k->vin_u; u.vin_s = k->vin_s; u.gl_depth = k->gl_depth && depth; }
    return vka_pw_fnv(&u, sizeof u, VKA_PW_FNV0);
}
static void ids(void) {
    vka_gkey k = {.samples = 1};
    CHECK(vkpt_id(11, 22, 33, &k, 0, 0, 1, 0) == 0x6cef6426a1f2bc90ull);
    CHECK(vkpt_id(11, 22, 33, &k, 1, 0, 1, 0) == 0xceb7ea6a9014c48dull);
    k = (vka_gkey){.tex_u = {13, 0, 0, 0, 9}, .tex_s = {2, 0, 0, 0, 6}, .gl_depth = 1, .vin_u = 16, .vin_s = 32, .cfmt = {98, 100}, .fs_variant = 4, .alpha_func = 5};
    CHECK(vkpt_id(11, 22, 33, &k, 0, 7, 1, 0) == 0x941e0bd8666a098dull);
    CHECK(vkpt_id(11, 22, 33, &k, 1, 7, 1, 0) == 0x68453c7f5dd1c70bull);
    for (int i = 0; i < 4096; i++) {
        k.samples = 1u << (i % 4); k.disabled_samples = (i >> 2) & (k.samples - 1); k.a2c = i >> 3 & 1;
        k.gl_depth = i >> 4 & 1; k.alpha_func = i >> 5 & 7; k.fs_variant = (i >> 8) % 5;
        k.tex_u[4] += 0x123456789abcdefull; k.tex_s[0] ^= k.tex_u[4]; k.vin_u += 17; k.vin_s += 23;
        for (int fs = 0; fs <= 1; fs++) CHECK(vkpt_id(11, 22, 33, &k, fs, i % 32, i & 1, 0) == original(&k, fs, i % 32, i & 1));
    }
    CHECK(!vkpt_twins(0, 0, 1, 5) && !vkpt_twins(0, 1, 0, 5));
    CHECK(vkpt_twins(1, 0, 1, 0) == VKPT_CENTROID);
    CHECK(vkpt_twins(0, 1, 1, 0) == VKPT_LATE && vkpt_twins(0, 2, 0, 5) == VKPT_LATE);
    CHECK(vkpt_twins(1, 2, 1, 0) == (VKPT_CENTROID | VKPT_LATE));
    uint64_t pixel[8], vertex[512];
    k = (vka_gkey){.samples = 2};
    for (int i = 0; i < 8; i++) {
        k.a2c = (i & VKPT_SAMPLE ? 2 : 0) | !!(i & VKPT_LATE); k.samples = 2;
        pixel[i] = vkpt_id(11, 22, 33, &k, 1, 0, 1, i & 3);
        k.samples = 4; k.disabled_samples = 5;
        CHECK(vkpt_id(11, 22, 33, &k, 1, 0, 1, i & 3) == pixel[i]);
        for (int j = 0; j < i; j++) CHECK(pixel[i] != pixel[j]);
    }
    for (int i = 0; i < 512; i++) {
        k.vp_swz = i;
        vertex[i] = vkpt_id(11, 22, 33, &k, 0, 0, 1, !!i);
        CHECK(vkpt_id(11, 22, 33, &k, 0, 0, 1, 0) == vertex[0]);   // swizzle refused or replaced
        CHECK(vkpt_id(11, 22, 33, &k, 1, 0, 1, 3) == pixel[7]);
        for (int j = 0; j < i; j++) CHECK(vertex[i] != vertex[j]);
    }
}
int main(void) {
    ids();
    puts("android parts: ok");
    return 0;
}
