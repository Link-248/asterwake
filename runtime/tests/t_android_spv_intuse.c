// Which float textures a module treats as whole numbers (vka_spv_int_uses) and which outputs can hold them (vka_spv_whole_outputs), from GLSL through glslangValidator (skipped without it), and every cut of each module
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "vulkan/vka_spvpatch.h"
#define HEAD "#version 450\n#extension GL_EXT_shader_image_load_formatted : require\nlayout(binding=0) uniform sampler2D t; layout(binding=1) uniform samplerBuffer b; layout(binding=2) uniform image2D m; layout(binding=3) uniform samplerBuffer c; layout(binding=4) uniform sampler2D r; layout(binding=5) uniform sampler2D q; layout(binding=9) buffer O { uint u[16]; float f[16]; };\n"
typedef struct { const char *name, *body; uint64_t all, buf, unmixed; } use_case;
static const use_case C[] = {
    {"integer arithmetic", "u[0] = floatBitsToUint(texelFetch(t, ivec2(0), 0).x) + 3u;", 1, 0, 1},
    {"float arithmetic", "f[0] = texelFetch(t, ivec2(0), 0).x * 2.0;", 0, 0, 0},
    {"both", "vec4 v = texelFetch(t, ivec2(0), 0); u[0] = floatBitsToUint(v.x) >> 3; f[0] = v.y + 1.0;", 0, 0, 0},
    {"float overwritten before the addition", "bool p = u[1] != 0u; float v = texelFetch(t, ivec2(0), 0).x; u[0] = floatBitsToUint(v) << 3; if (p) v = f[1]; if (p) f[0] = v + 1.0;", 1, 0, 0},
    {"integer selected before a float copy", "bool p = u[1] != 0u; uint x = 0u; if (p) x = floatBitsToUint(texelFetch(t, ivec2(1), 0).x); u[0] = x + 1u; float v = uintBitsToFloat(x); if (!p) v = f[1]; if (!p) f[0] = v * 2.0;", 1, 0, 0},
    {"image load with a later float assignment", "bool p = u[1] != 0u; float v = imageLoad(m, ivec2(0)).x; f[0] = float(floatBitsToUint(v)); if (p) v = f[1]; if (p) f[2] = v * v;", 4, 0, 0},
    {"keep the other whole-number form", "bool p = u[1] != 0u; float v = texelFetch(t, ivec2(0), 0).x; u[0] = floatBitsToUint(v) + floatBitsToUint(imageLoad(m, ivec2(1)).x); if (p) v = f[1]; if (p) f[0] = v * 2.0;", 5, 0, 4},
    {"both uses after the merge", "float v = texelFetch(t, ivec2(0), 0).x; if (u[1] != 0u) v = f[1]; u[0] = floatBitsToUint(v) << 3; f[0] = v + 1.0;", 0, 0, 0},
    {"another read used as float", "float v = texelFetch(t, ivec2(0), 0).x; u[0] = floatBitsToUint(v) << 3; if (u[1] != 0u) v = f[1]; f[0] = v + texelFetch(t, ivec2(1), 0).x;", 0, 0, 0},
    {"filtered sample with an exponent test", "float v = textureLod(t, vec2(0.5), 0.0).x; u[0] = floatBitsToUint(v) - 8388608u; if (u[1] != 0u) v = f[1]; f[0] = v + 1.0;", 0, 0, 0},
    {"a buffer only copied", "u[0] = floatBitsToUint(texelFetch(b, 1).x);", 2, 2, 2},
    {"a texture only copied", "u[0] = floatBitsToUint(texelFetch(t, ivec2(0), 0).x);", 0, 0, 0},
    {"through a variable, a branch and a loop", "uint s = 0u; float v = texelFetch(t, ivec2(1), 0).y; for (int i = 0; i < 4; i++) { float n = v; if (u[1] == 2u) n = texelFetch(b, i).x; v = n; } s = floatBitsToUint(v) & 7u; u[0] = s;", 3, 2, 3},
    {"written, made of integers", "imageStore(m, ivec2(0), uintBitsToFloat(uvec4(u[0] * 3u, 0u, 0u, 1u)));", 4, 0, 4},
    {"written, made of floats", "imageStore(m, ivec2(0), vec4(f[0] * 3.0));", 0, 0, 0},
    {"an index into another texture, converted", "f[0] = texelFetch(b, floatBitsToInt(texelFetch(c, 0).x) * 2).x + 1.0;", 8, 8, 8},
    {"a conversion makes a float", "float v = float(floatBitsToUint(texelFetch(t, ivec2(0), 0).x)); imageStore(m, ivec2(0), vec4(v));", 1, 0, 1},
    {"floats packed into a word", "u[0] = packHalf2x16(texelFetch(t, ivec2(0), 0).xy);", 0, 0, 0},
    {"a word unpacked into floats", "f[0] = unpackHalf2x16(floatBitsToUint(texelFetch(t, ivec2(0), 0).x)).x; imageStore(m, ivec2(0), unpackUnorm4x8(u[1]));", 1, 0, 1},
};
// A pixel shader can see either class at a binding. Keep the larger mask with a smaller one
// only if the other fetches give stronger evidence.
#define TERMS "uint a = floatBitsToUint(texelFetch(t, ivec2(0), 0).x); uint b0 = floatBitsToUint(texelFetch(r, ivec2(1), 0).y); "
#define PAIR "vec4 t0 = texelFetch(t, ivec2(0), 0); f[0] = float(floatBitsToUint(t0.x)) + float(floatBitsToUint(t0.z)); "
static const struct { use_case test; uint64_t optional; int optimize; } F[] = {
    {{"test one word for equality", TERMS "u[0] = b0 == 7u ? a + 1u : 0u;", 1, 0, 17}, 16, 0},
    {{"convert only one component", PAIR "f[1] = float(floatBitsToUint(texelFetch(r, ivec2(1), 0).x));", 1, 0, 17}, 16, 1},
    {{"separate conversions of the second texture", PAIR "f[1] = float(floatBitsToUint(texelFetch(r, ivec2(1), 0).x)) + float(floatBitsToUint(texelFetch(r, ivec2(0), 0).z));", 17, 0, 17}, 0, 1},
    {{"two equality tests", TERMS "u[0] = a != b0 ? 1u : 0u;", 17, 0, 17}, 0, 0},
    {{"two isolated components", TERMS "f[0] = float(a) + float(b0);", 17, 0, 17}, 0, 0},
    {{"also used in arithmetic", TERMS "u[0] = b0 == 1u ? a + b0 : 0u;", 17, 0, 17}, 0, 0},
    {{"two uncertain bindings", TERMS "u[0] = b0 == 0u || floatBitsToUint(texelFetch(q, ivec2(0), 0).x) != 1u ? a << 2 : 0u;", 49, 0, 49}, 0, 0},
    {{"equality through a reused variable", "float x = texelFetch(r, ivec2(0), 0).x; uint y = floatBitsToUint(texelFetch(t, ivec2(0), 0).x); u[0] = floatBitsToUint(x) != 2u ? y << 1 : 0u; if (u[1] != 0u) x = f[1]; if (u[1] != 0u) f[2] = x + 1.0;", 1, 0, 1}, 16, 0},
};
// Outputs 0 and 1 of a pixel shader, written component by component as the translator does
static const struct { const char *name, *body; uint32_t whole; } O[] = {
    {"a lit colour beside an identifier", "vec4 c = texelFetch(t, ivec2(0), 0); o.x = c.x * f[0]; o.y = c.y * f[0]; o.z = c.z * f[0]; o.w = 1.0; n.x = uintBitsToFloat(u[1] >> 3); n.y = 0.0; n.z = 0.0; n.w = 0.0;", 0xfe},
    {"a colour through a branch and a variable", "vec3 c = texelFetch(t, ivec2(0), 0).xyz; if (u[1] != 0u) c = c * 2.0; uint r = floatBitsToUint(c.y); o.x = c.x; o.y = uintBitsToFloat(r); o.z = c.z;", 0xfe},
    {"copies of a texture", "vec4 c = texelFetch(t, ivec2(0), 0); o.x = c.x; o.y = c.y; o.z = c.z; o.w = c.w;", 0xff},
    {"two floats packed into words", "o.x = uintBitsToFloat(packHalf2x16(vec2(f[0] * 2.0))); o.y = f[1] * 3.0; o.z = f[2] * 3.0; o.w = f[3] * 3.0;", 0xff},
    {"one integer component", "o.x = f[0] * 2.0; o.y = f[1] * 2.0; o.z = f[2] * 2.0; o.w = uintBitsToFloat(u[1] & 7u);", 0xff},
    {"a component chosen while drawing", "o.x = f[0] * 2.0; o.y = f[1] * 2.0; o.z = f[2] * 2.0; o[u[1] & 3u] = 1.0 + f[3];", 0xff},
    {"a depth and a mask", "o.x = f[0] * 2.0; o.y = f[1] * 2.0; o.z = 0.0; o.w = 0.0;", 0xff},
};
int main(void) {
    if (system("glslangValidator --version >/dev/null 2>&1")) { puts("no glslangValidator: skipped"); return 0; }
    int fails = 0; char dir[] = "/tmp/intuseXXXXXX", src[64], out[64], cmd[256]; if (!mkdtemp(dir)) return 1;
    snprintf(src, sizeof src, "%s/a.comp", dir); snprintf(out, sizeof out, "%s/a.spv", dir);
    const size_t nc = sizeof C / sizeof *C, n = nc + sizeof F / sizeof *F;
    for (size_t i = 0; i < n; i++) {
        const use_case *cse = i < nc ? C + i : &F[i - nc].test;
        snprintf(cmd, sizeof cmd, "glslangValidator -V --target-env vulkan1.1 -S %s -o %s %s >/dev/null", i < nc ? "comp" : F[i - nc].optimize ? "frag -Os" : "frag", out, src);
        FILE *f = fopen(src, "w"); fprintf(f, HEAD "%s void main() { %s }\n", i < nc ? "layout(local_size_x=4) in;" : "", cse->body); fclose(f);
        if (system(cmd)) { printf("FAIL %s: does not compile\n", cse->name); fails++; continue; }
        f = fopen(out, "rb"); fseek(f, 0, SEEK_END); size_t nw = (size_t)ftell(f) / 4; rewind(f); uint32_t *w = malloc(nw * 4); if (fread(w, 4, nw, f) != nw) return 1; fclose(f);
        uint64_t a, b; vka_spv_int_uses(w, nw, 0, &a, &b);
        vka_int_masks m = vka_spv_int_forms(w, nw, 0);
        if (a != cse->all || b != cse->buf || m.all != a || m.buf != b || m.unmixed != cse->unmixed || m.optional != (i < nc ? 0 : F[i - nc].optional)) {
            printf("FAIL %s: all %#llx, buffers %#llx, unmixed %#llx, optional %#llx\n", cse->name, (unsigned long long)a, (unsigned long long)b, (unsigned long long)m.unmixed, (unsigned long long)m.optional);
            fails++;
        }
        for (size_t cut = 0; cut < nw; cut++) { uint32_t *c = malloc(cut * 4 + 1); memcpy(c, w, cut * 4); vka_spv_int_uses(c, cut, 0, &a, &b); free(c); }
        srand(1); for (int k = 0; k < 3000; k++) { uint32_t *c = malloc(nw * 4); memcpy(c, w, nw * 4); for (int j = 0; j < 3; j++) c[5 + (size_t)rand() % (nw - 5)] ^= 1u << rand() % 32; vka_spv_int_uses(c, nw, 0, &a, &b); free(c); }   // damaged words
        free(w);
    }
    for (size_t i = 0; i < sizeof O / sizeof *O; i++) {
        FILE *f = fopen(src, "w"); fprintf(f, HEAD "layout(location=0) out vec4 o; layout(location=1) out vec4 n; void main() { %s }\n", O[i].body); fclose(f);
        snprintf(cmd, sizeof cmd, "glslangValidator -V --target-env vulkan1.1 -S frag -o %s %s >/dev/null", out, src);
        if (system(cmd)) { printf("FAIL %s: does not compile\n", O[i].name); fails++; continue; }
        f = fopen(out, "rb"); fseek(f, 0, SEEK_END); size_t nw = (size_t)ftell(f) / 4; rewind(f); uint32_t *w = malloc(nw * 4); if (fread(w, 4, nw, f) != nw) return 1; fclose(f);
        uint32_t m = vka_spv_whole_outputs(w, nw); if (m != O[i].whole) { printf("FAIL %s: outputs %#x\n", O[i].name, m); fails++; }
        for (size_t cut = 0; cut < nw; cut++) { uint32_t *c = malloc(cut * 4 + 1); memcpy(c, w, cut * 4); vka_spv_whole_outputs(c, cut); free(c); }
        srand(1); for (int k = 0; k < 3000; k++) { uint32_t *c = malloc(nw * 4); memcpy(c, w, nw * 4); for (int j = 0; j < 3; j++) c[5 + (size_t)rand() % (nw - 5)] ^= 1u << rand() % 32; vka_spv_whole_outputs(c, nw); free(c); }
        free(w);
    }
    remove(src); remove(out); remove(dir);
    printf("spv_intuse: %zu cases, %d failed\n", n + sizeof O / sizeof *O, fails); return fails != 0;
}
