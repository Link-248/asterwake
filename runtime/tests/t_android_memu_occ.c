// The occlusion test's depth pyramid levels and header (runtime/vulkan/vka_memu_occ.h): the level sizes (ceil halves down to the first of at most 8 x 8, at most 12),
// their offsets one after another, and a draw's header as the converted task module reads it (vka_memu_abi.h VKA_MEMU_OCC_*), offsets counted from that header
#include "vulkan/vka_memu_occ.h"
#include <stdio.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    uint32_t t[VKA_MEMU_OCC_MAX_LEVELS][4], words = 0;
    // Ocarina of Time's scene depth (960x540): 480x270 down to 8x5, 7 levels
    static const uint32_t want[7][2] = {{480, 270}, {240, 135}, {120, 68}, {60, 34}, {30, 17}, {15, 9}, {8, 5}};
    int n = vka_occ_levels(960, 540, t, &words);
    CHECK(n == 7, "960x540: 7 levels (%d)", n);
    uint32_t off = 0;
    for (int l = 0; l < n && l < 7; l++) {
        CHECK(t[l][0] == want[l][0] && t[l][1] == want[l][1], "960x540 level %d: %ux%u (%ux%u)", l, want[l][0], want[l][1], t[l][0], t[l][1]);
        CHECK(t[l][2] == off && t[l][3] == 0, "960x540 level %d at word %u (%u)", l, off, t[l][2]);
        off += t[l][0] * t[l][1];
    }
    CHECK(words == off && words == 172885, "960x540: 172885 words (%u)", words);
    // each level is the ceil half of the one before (an odd size keeps its edge texel), and only the last is at most 8 x 8
    n = vka_occ_levels(1441, 811, t, &words);
    CHECK(t[0][0] == 721 && t[0][1] == 406, "1441x811: level 0 721x406 (%ux%u)", t[0][0], t[0][1]);
    for (int l = 1; l < n; l++) CHECK(t[l][0] == (t[l - 1][0] + 1) / 2 && t[l][1] == (t[l - 1][1] + 1) / 2 && (t[l - 1][0] > 8 || t[l - 1][1] > 8), "1441x811 level %d", l);
    CHECK(n && t[n - 1][0] <= 8 && t[n - 1][1] <= 8, "1441x811: the last level at most 8x8 (%ux%u)", t[n - 1][0], t[n - 1][1]);
    // a level stops only when both sides are at most 8; small images; the cap of 12
    n = vka_occ_levels(4096, 16, t, &words);
    CHECK(n == 9 && t[8][0] == 8 && t[8][1] == 1, "4096x16: 9 levels down to 8x1 (%d, %ux%u)", n, t[n - 1][0], t[n - 1][1]);
    n = vka_occ_levels(1, 1, t, &words);
    CHECK(n == 1 && t[0][0] == 1 && t[0][1] == 1 && words == 1, "1x1: one level of 1x1 (%d)", n);
    n = vka_occ_levels(16, 9, t, &words);
    CHECK(n == 1 && t[0][0] == 8 && t[0][1] == 5, "16x9: one level, 8x5 (%d)", n);
    n = vka_occ_levels(17, 9, t, &words);
    CHECK(n == 2 && t[0][0] == 9 && t[0][1] == 5 && t[1][0] == 5 && t[1][1] == 3 && t[1][2] == 45 && words == 60, "17x9: 9x5 is wider than 8, so 5x3 follows (%d)", n);
    n = vka_occ_levels(0, 540, t, &words);
    CHECK(n == 0 && words == 0, "an empty image: no level (%d)", n);
    n = vka_occ_levels(65536, 65536, t, &words);
    CHECK(n == VKA_MEMU_OCC_MAX_LEVELS && t[11][0] == 16, "65536x65536: capped at 12 levels, the last 16x16 (%d, %u)", n, t[n - 1][0]);

    // The header of the second of two draws sharing one pyramid: level 0 starts 80 words after it (one header of 80 words follows it)
    n = vka_occ_levels(960, 540, t, &words);
    uint32_t h[VKA_MEMU_OCC_DATA + 4]; for (int i = 0; i < VKA_MEMU_OCC_DATA + 4; i++) h[i] = 0xdeadbeef;
    const float vp[6] = {0, 540, 960, -540, 0, 1};
    vka_occ_header(h, 1, vp, 960, 540, n, t, VKA_MEMU_OCC_DATA);
    float f[6]; memcpy(f, h + VKA_MEMU_OCC_VIEWPORT, sizeof f);
    CHECK(h[VKA_MEMU_OCC_VALID] == 1 && h[VKA_MEMU_OCC_FLAGS] == 1 && h[VKA_MEMU_OCC_LEVELS] == 7 && h[3] == 0, "valid, flags, levels, word 3 zero");
    CHECK(f[0] == 0 && f[1] == 540 && f[2] == 960 && f[3] == -540 && f[4] == 0 && f[5] == 1, "the viewport and depth range in words 4-9");
    CHECK(VKA_MEMU_OCC_DEPTH_RANGE == VKA_MEMU_OCC_VIEWPORT + 4, "the depth range follows the viewport");
    CHECK(h[VKA_MEMU_OCC_SIZE] == 960 && h[VKA_MEMU_OCC_SIZE + 1] == 540, "the depth image's size in words 10-11");
    int rows0 = 1; for (int i = VKA_MEMU_OCC_ROWS; i < VKA_MEMU_OCC_ROWS + 20; i++) rows0 &= h[i] == 0;
    CHECK(rows0 && VKA_MEMU_OCC_ROWS + 20 == VKA_MEMU_OCC_TABLE, "the matrix rows (words 12-31) left zero for the GPU's copy");
    for (int l = 0; l < VKA_MEMU_OCC_MAX_LEVELS; l++) {
        const uint32_t *e = h + VKA_MEMU_OCC_TABLE + 4 * l;
        if (l < n) CHECK(e[0] == t[l][0] && e[1] == t[l][1] && e[2] == VKA_MEMU_OCC_DATA + t[l][2] && e[3] == 0, "table level %d: its size, its offset from this header", l);
        else CHECK(!e[0] && !e[1] && !e[2] && !e[3], "table level %d past the levels: zero", l);
    }
    CHECK(VKA_MEMU_OCC_TABLE + 4 * VKA_MEMU_OCC_MAX_LEVELS == VKA_MEMU_OCC_DATA, "the table ends where the header does");
    CHECK(h[VKA_MEMU_OCC_DATA] == 0xdeadbeef, "nothing written past the header");

    printf("t_android_memu_occ: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
