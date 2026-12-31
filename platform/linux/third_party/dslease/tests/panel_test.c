/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 cerroverb
 *
 * Leases a panel, shows an upright test picture (a white arrow in the top left corner pointing up, colour bars,
 * a square where the finger is) and logs touches, for a number of seconds.
 *   panel_test [CONNECTOR] [TOUCHSCREEN] [SECONDS]
 * Defaults: DSI-1, bottom_touchscreen, 10. The Wayland display is $GAMESCOPE_WAYLAND_DISPLAY when set. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "dslease.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_seconds(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static const char *gamescope_display(void)
{
	const char *name = getenv("GAMESCOPE_WAYLAND_DISPLAY");
	return name && name[0] ? name : NULL;
}

static void draw(uint32_t *pixels, int width, int height, const struct dsl_touch_point *finger, int frame)
{
	static const uint32_t bars[] = {0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x000000};
	for (int y = 0; y < height; y++)
		for (int x = 0; x < width; x++)
			pixels[y * width + x] = bars[x * 8 / width];
	int size = height / 6;
	for (int y = 0; y < size; y++) /* the arrow: a triangle pointing to the top edge */
		for (int x = size / 2 - y / 2; x <= size / 2 + y / 2; x++)
			pixels[(y + 8) * width + x + 8] = 0xffffff;
	int bar_x = frame % width; /* a moving line shows that flips keep coming */
	for (int y = height - 20; y < height; y++)
		pixels[y * width + bar_x] = 0xff8000;
	if (finger->down) {
		int cx = (int)(finger->x * width), cy = (int)(finger->y * height);
		for (int y = cy - 20; y < cy + 20; y++)
			for (int x = cx - 20; x < cx + 20; x++)
				if (x >= 0 && y >= 0 && x < width && y < height)
					pixels[y * width + x] = 0x808080;
	}
}

int main(int argc, char **argv)
{
	const char *connector = argc > 1 ? argv[1] : "DSI-1";
	const char *touchscreen = argc > 2 ? argv[2] : "bottom_touchscreen";
	double seconds = argc > 3 ? atof(argv[3]) : 10.0;

	struct dsl_lease *lease = dsl_lease_request(gamescope_display(), connector);
	if (!lease)
		return 1;
	struct dsl_kms_target target;
	if (dsl_kms_find_target(dsl_lease_fd(lease), dsl_lease_connector_id(lease), &target) != 0) {
		dsl_lease_release(lease);
		return 1;
	}
	struct dsl_panel *panel = dsl_panel_open(dsl_lease_fd(lease), &target);
	if (!panel) {
		dsl_lease_release(lease);
		return 1;
	}
	struct dsl_touch *touch = dsl_touch_open(touchscreen);
	int width, height;
	dsl_panel_upright_size(panel, &width, &height);
	uint32_t *pixels = malloc((size_t)width * height * 4);
	struct dsl_touch_point point = {0}, upright = {0};
	int shown = 0, busy = 0, frame = 0;
	double start = now_seconds();
	while (pixels && now_seconds() - start < seconds && dsl_lease_alive(lease)) {
		if (touch && dsl_touch_read(touch, &point)) {
			upright.down = point.down;
			dsl_touch_to_upright(&point, target.rotation, &upright.x, &upright.y);
			printf("touch %s device %.3f,%.3f upright %.3f,%.3f\n", point.down ? "down" : "up", point.x, point.y,
			       upright.x, upright.y);
		}
		draw(pixels, width, height, &upright, frame++);
		int ret = dsl_panel_present(panel, pixels, width * 4, DSL_FORMAT_XRGB8888);
		if (ret == 0)
			shown++;
		else if (ret == -EBUSY)
			busy++;
		else
			break;
		struct timespec pause = {0, 4000000};
		nanosleep(&pause, NULL);
	}
	printf("panel_test: %dx%d upright, rotation %d, %d pictures shown, %d skipped while a flip was pending, %.1f s\n",
	       width, height, target.rotation, shown, busy, now_seconds() - start);
	free(pixels);
	dsl_touch_close(touch);
	dsl_panel_close(panel);
	dsl_lease_release(lease);
	return 0;
}
