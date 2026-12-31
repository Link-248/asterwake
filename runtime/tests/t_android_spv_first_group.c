// Compute shaders whose first workgroup resets what the others add to (vka_spv_first_group), from GLSL through glslangValidator or glslc when one is there, each also cut short
// at every word (lane is written out: the translator keeps such a number as a value, not in a local variable); and the boxes that cover the other workgroups of a dispatch once (vka_after_first_group). No game data.
#include "vulkan/vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
static const struct { const char *name; int want, x, y; const char *body; } C[] = {
    {"reset by the first lane", 1, 32, 1, "if (lane == 0) list.count = 0u;"},
    {"the lane negated and the test inverted", 1, 32, 1, "if (!(~int(gl_LocalInvocationID.x) + 1 != int(gl_WorkGroupID.x) << 5)) list.count = 0u;"},
    {"from the global number", 1, 64, 1, "if (gl_GlobalInvocationID.x == 0u) list.count = 0u;"},
    {"two grid axes", 1, 8, 8, "if (gl_WorkGroupID.x + gl_WorkGroupID.y + gl_LocalInvocationIndex == 0u) list.count = 0u;"},
    {"after another selection", 1, 32, 1, "uint k = 1u; if (u.n > 3u) k = 2u; if (lane == 0) list.count = k - k;"},
    {"after an early return", 1, 32, 1, "if (u.n == 0u) return; if (lane == 0) list.count = 0u;"},
    {"no reset", 0, 32, 1, ""},
    {"every workgroup's first lane", 0, 32, 1, "if (gl_LocalInvocationID.x == 0u) src.v[gl_WorkGroupID.x] = 0u;"},
    {"all but the first lane", 0, 32, 1, "if (lane != 0) src.v[lane] = 1u;"},
    {"a test on a uniform", 0, 32, 1, "if (lane == int(u.n)) list.count = 0u;"},
    {"a reset of workgroup memory", 0, 32, 1, "if (lane == 0) sh = 0u;"},
    {"a reset after a barrier", 0, 32, 1, "sh = 1u; barrier(); if (lane == 0) list.count = 0u;"},
    {"the built-in number of workgroups", 0, 32, 1, "if (lane == 0) list.count = 0u; src.v[lane] = gl_NumWorkGroups.x;"},
};
static void boxes(uint32_t x, uint32_t y, uint32_t z) {
    int seen[5][5][5] = {{{0}}}, bad = 0; uint32_t b[3][6]; int n = vka_after_first_group(x, y, z, b);
    seen[0][0][0] = 1;
    for (int k = 0; k < n; k++)
        for (uint32_t i = 0; i < b[k][3]; i++) for (uint32_t j = 0; j < b[k][4]; j++) for (uint32_t l = 0; l < b[k][5]; l++) seen[b[k][0] + i][b[k][1] + j][b[k][2] + l]++;
    for (uint32_t i = 0; i < 5; i++) for (uint32_t j = 0; j < 5; j++) for (uint32_t l = 0; l < 5; l++) bad |= seen[i][j][l] != (i < x && j < y && l < z);
    if (bad) { fails++; printf("FAIL %u,%u,%u: the parts do not cover the dispatch once\n", x, y, z); }
}
int main(void) {
    static const uint32_t S[] = {1, 2, 5};
    for (int i = 0; i < 27; i++) boxes(S[i % 3], S[i / 3 % 3], S[i / 9]);
    const char *tool = !system("command -v glslangValidator >/dev/null 2>&1") ? "glslangValidator -V" : !system("command -v glslc >/dev/null 2>&1") ? "glslc" : NULL;
    char dir[] = "/tmp/first_group.XXXXXX", src[64], spv[64], cmd[256]; size_t n = sizeof C / sizeof *C;
    if (!tool) { printf("no GLSL compiler: the shader cases were not run\n"); n = 0; }
    else if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    snprintf(src, sizeof src, "%s/a.comp", dir); snprintf(spv, sizeof spv, "%s/a.spv", dir);
    for (size_t i = 0; i < n; i++) {
        FILE *f = fopen(src, "w"); if (!f) { perror(src); return 1; }
        fprintf(f, "#version 450\nlayout(local_size_x = %d, local_size_y = %d) in;\nlayout(binding = 0, std430) buffer L { uint count; uint item[]; } list;\n"
                   "layout(binding = 1, std430) buffer B { uint v[]; } src;\nlayout(binding = 2) uniform U { uint n; } u;\nshared uint sh;\n"
                   "#define lane (int(gl_WorkGroupID.x) * %d + int(gl_LocalInvocationID.x))\nvoid main() { %s list.item[atomicAdd(list.count, 1u)] = src.v[lane]; }\n", C[i].x, C[i].y, C[i].x, C[i].body);
        fclose(f);
        snprintf(cmd, sizeof cmd, "%s %s -o %s >/dev/null 2>&1", tool, src, spv);
        static uint32_t w[16384]; size_t nw = 0;
        if (system(cmd) || !(f = fopen(spv, "rb"))) { fails++; printf("FAIL %s: does not compile\n", C[i].name); continue; }
        nw = fread(w, 4, sizeof w / 4, f); fclose(f);
        if (vka_spv_first_group(w, nw) != C[i].want) { fails++; printf("FAIL %s: expected %d\n", C[i].name, C[i].want); }
        for (size_t cut = 1; cut < nw; cut++) {   // (its own block, so that a read past its end is seen)
            uint32_t *c = malloc(cut * 4); if (!c) return 1;
            memcpy(c, w, cut * 4); (void)vka_spv_first_group(c, cut); free(c);
        }
    }
    if (tool) { unlink(src); unlink(spv); rmdir(dir); }
    printf("first workgroup: %s (%zu shaders)\n", fails ? "FAILED" : "ok", n);
    return fails != 0;
}
