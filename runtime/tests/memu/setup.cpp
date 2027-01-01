// Run the setup pass on one batch with invalid counts between two good draws.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include "vka_memu_abi.h"
using std::min; using std::max; typedef unsigned uint;
static uint r[8 * VKA_MEMU_REC_WORDS + 256], ctl[16]; static struct { uint first, n, cap, most; } pc;
static uint atomicAdd(uint &w, uint v) { uint o = w; w += v; return o; }
static void atomicMax(uint &w, uint v) { w = max(w, v); }
static void umulExtended(uint a, uint b, uint &hi, uint &lo) { uint64_t p = (uint64_t)a * b; hi = (uint)(p >> 32); lo = (uint)p; }
#define MEMU_HOST_LAYOUT
#include "memu/memu_common.glsl"
static struct { uint x; } gl_GlobalInvocationID;
#define main setup
#include "memu/memu_setup.glsl"
#undef main
static uint *rec(int i, uint count, uint flags) {   // 64 vertices of 4 words, 126 triangles
    uint *R = r + i * VKA_MEMU_REC_WORDS; R[VKA_MEMU_R_COUNT] = count; R[VKA_MEMU_R_FLAGS] = flags; R[VKA_MEMU_R_WT] = 1500; R[VKA_MEMU_R_MAXG] = 65535;
    R[VKA_MEMU_R_VSTRIDE] = 256; R[VKA_MEMU_R_PSTRIDE] = 378; R[VKA_MEMU_R_VW] = 4; R[VKA_MEMU_R_DRAWV] = 378; R[VKA_MEMU_R_MAXV] = 64; return R; }
int main() {
    pc = {0, 5, 4u << 20, 64u << 20};   // 16 MiB, at most 256
    uint *good = rec(0, 100, 0), *wild = rec(1, 0x3f800000u, 0), *large = rec(2, 200000, 0), *tasks = rec(3, 0x3f800000u, VKA_MEMU_F_TASK), *last = rec(4, 200, 0);
    for (uint i = 0; i < 5; i++) { gl_GlobalInvocationID.x = i; setup(); }
    printf("%u %u %u %u %u wild %u single %u asked %u\n", good[VKA_MEMU_R_TOTAL], wild[VKA_MEMU_R_TOTAL], large[VKA_MEMU_R_TOTAL], tasks[VKA_MEMU_R_NTASK],
           last[VKA_MEMU_R_TOTAL], ctl[VKA_MEMU_CTL_WILD], ctl[VKA_MEMU_CTL_SINGLE], ctl[VKA_MEMU_CTL_ASKED]);
}
