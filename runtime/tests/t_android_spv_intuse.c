// Which float textures a module treats as whole numbers (vka_spv_int_uses), from GLSL through glslangValidator (skipped without it), and every cut of each module
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "vulkan/vka_spvpatch.h"
#define HEAD "#version 450\n#extension GL_EXT_shader_image_load_formatted : require\nlayout(local_size_x=4) in; layout(binding=0) uniform sampler2D t; layout(binding=1) uniform samplerBuffer b; layout(binding=2) uniform image2D m; layout(binding=3) uniform samplerBuffer c; layout(binding=9) buffer O { uint u[16]; float f[16]; };\n"
static const struct { const char *name, *body; uint64_t all, buf; } C[] = {
    {"integer arithmetic", "u[0] = floatBitsToUint(texelFetch(t, ivec2(0), 0).x) + 3u;", 1, 0},
    {"float arithmetic", "f[0] = texelFetch(t, ivec2(0), 0).x * 2.0;", 0, 0},
    {"both", "vec4 v = texelFetch(t, ivec2(0), 0); u[0] = floatBitsToUint(v.x) >> 3; f[0] = v.y + 1.0;", 0, 0},
    {"a buffer only copied", "u[0] = floatBitsToUint(texelFetch(b, 1).x);", 2, 2},
    {"a texture only copied", "u[0] = floatBitsToUint(texelFetch(t, ivec2(0), 0).x);", 0, 0},
    {"through a variable, a branch and a loop", "uint s = 0u; float v = texelFetch(t, ivec2(1), 0).y; for (int i = 0; i < 4; i++) { float n = v; if (u[1] == 2u) n = texelFetch(b, i).x; v = n; } s = floatBitsToUint(v) & 7u; u[0] = s;", 3, 2},
    {"written, made of integers", "imageStore(m, ivec2(0), uintBitsToFloat(uvec4(u[0] * 3u, 0u, 0u, 1u)));", 4, 0},
    {"written, made of floats", "imageStore(m, ivec2(0), vec4(f[0] * 3.0));", 0, 0},
    {"an index into another texture, converted", "f[0] = texelFetch(b, floatBitsToInt(texelFetch(c, 0).x) * 2).x + 1.0;", 8, 8},
    {"a conversion makes a float", "float v = float(floatBitsToUint(texelFetch(t, ivec2(0), 0).x)); imageStore(m, ivec2(0), vec4(v));", 1, 0},
    {"floats packed into a word", "u[0] = packHalf2x16(texelFetch(t, ivec2(0), 0).xy);", 0, 0},
    {"a word unpacked into floats", "f[0] = unpackHalf2x16(floatBitsToUint(texelFetch(t, ivec2(0), 0).x)).x; imageStore(m, ivec2(0), unpackUnorm4x8(u[1]));", 1, 0},
};
int main(void) {
    if (system("glslangValidator --version >/dev/null 2>&1")) { puts("no glslangValidator: skipped"); return 0; }
    int fails = 0; char dir[] = "/tmp/intuseXXXXXX", src[64], out[64], cmd[256]; if (!mkdtemp(dir)) return 1;
    snprintf(src, sizeof src, "%s/a.comp", dir); snprintf(out, sizeof out, "%s/a.spv", dir); snprintf(cmd, sizeof cmd, "glslangValidator -V --target-env vulkan1.1 -o %s %s >/dev/null", out, src);
    for (size_t i = 0; i < sizeof C / sizeof *C; i++) {
        FILE *f = fopen(src, "w"); fprintf(f, HEAD "void main() { %s }\n", C[i].body); fclose(f);
        if (system(cmd)) { printf("FAIL %s: does not compile\n", C[i].name); fails++; continue; }
        f = fopen(out, "rb"); fseek(f, 0, SEEK_END); size_t nw = (size_t)ftell(f) / 4; rewind(f); uint32_t *w = malloc(nw * 4); if (fread(w, 4, nw, f) != nw) return 1; fclose(f);
        uint64_t a, b; vka_spv_int_uses(w, nw, 0, &a, &b);
        if (a != C[i].all || b != C[i].buf) { printf("FAIL %s: %#llx / %#llx, expected %#llx / %#llx\n", C[i].name, (unsigned long long)a, (unsigned long long)b, (unsigned long long)C[i].all, (unsigned long long)C[i].buf); fails++; }
        for (size_t cut = 0; cut < nw; cut++) { uint32_t *c = malloc(cut * 4 + 1); memcpy(c, w, cut * 4); vka_spv_int_uses(c, cut, 0, &a, &b); free(c); }
        srand(1); for (int k = 0; k < 3000; k++) { uint32_t *c = malloc(nw * 4); memcpy(c, w, nw * 4); for (int j = 0; j < 3; j++) c[5 + (size_t)rand() % (nw - 5)] ^= 1u << rand() % 32; vka_spv_int_uses(c, nw, 0, &a, &b); free(c); }   // damaged words
        free(w);
    }
    remove(src); remove(out); remove(dir);
    printf("spv_intuse: %zu cases, %d failed\n", sizeof C / sizeof *C, fails); return fails != 0;
}
