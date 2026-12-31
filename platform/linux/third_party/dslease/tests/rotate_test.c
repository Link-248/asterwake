/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 cerroverb
 *
 * dsl_rotate_32 and dsl_touch_to_upright on a small picture, no hardware: each pixel holds its own upright
 * position, so every scanout pixel says where it came from. */
#include "dslease.h"

#include <stdio.h>
#include <string.h>

enum { W = 3, H = 2 };

/* The expected scanouts of the picture a b c / d e f, written out by hand. */
static const struct {
	int rotation, width, height;
	char pixels[W * H + 1];
} expected[] = {
	{0, 3, 2, "abcdef"},
	{90, 2, 3, "cfbead"},
	{180, 3, 2, "fedcba"},
	{270, 2, 3, "daebfc"},
};

static int check(int rotation, int width, int height, const char *want)
{
	uint32_t src[H][W + 1], dst[W * H + 8];
	for (int y = 0; y < H; y++)
		for (int x = 0; x <= W; x++)
			src[y][x] = x < W ? (uint32_t)('a' + y * W + x) : 0xdeadbeef;
	memset(dst, 0, sizeof(dst));
	dsl_rotate_32(src, W, H, (int)sizeof(src[0]), dst, width * 4, rotation);
	int failures = 0;
	for (int i = 0; i < width * height; i++) {
		if (dst[i] != (uint32_t)want[i]) {
			printf("rotation %d: pixel %d is %c, want %c\n", rotation, i, (char)dst[i], want[i]);
			failures++;
		}
		/* The touch at the centre of this scanout pixel must land on the upright pixel it shows. */
		struct dsl_touch_point point = {true, (i % width + 0.5f) / width, (i / width + 0.5f) / height};
		float ux, uy;
		dsl_touch_to_upright(&point, rotation, &ux, &uy);
		uint32_t upright = (uint32_t)('a' + (int)(uy * H) * W + (int)(ux * W));
		if (upright != dst[i]) {
			printf("rotation %d: touch on pixel %d maps to %c, the pixel shows %c\n", rotation, i, (char)upright,
			       (char)dst[i]);
			failures++;
		}
	}
	return failures;
}

int main(void)
{
	int failures = 0;
	for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++)
		failures += check(expected[i].rotation, expected[i].width, expected[i].height, expected[i].pixels);
	printf("%s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
