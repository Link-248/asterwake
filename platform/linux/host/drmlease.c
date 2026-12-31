/* A leased panel (drmlease.h), on dslease (platform/linux/third_party/dslease, MIT): the lease, the mode, CRTC and plane, the panel's orientation and the
 * double-buffered atomic flips are its. Here: the connector named by NX_COMPANION_PANEL ("auto": the first one offered), a picture put on the panel
 * only when it changed, and the panel in memory for tests (NX_COMPANION_PANEL_TEST). */
#include "drmlease.h"

#include <dslease.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LOG(...) fprintf(stderr, "[companion] panel: " __VA_ARGS__)

static struct {
	struct dsl_lease *lease;
	struct dsl_panel *panel;
	int rotation, up_w, up_h;
	bool dirty, lost;
	int frames, copies;
	double copy_ms;
	/* tests (NX_COMPANION_PANEL_TEST): the panel's scanout in memory */
	uint32_t *test_panel;
	int test_w, test_h;
	char test_png[512];
} L;

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void set_upright(int scan_w, int scan_h) {
	bool turned = L.rotation == 90 || L.rotation == 270;
	L.up_w = turned ? scan_h : scan_w;
	L.up_h = turned ? scan_w : scan_h;
}

static bool open_test(const char *spec, int *w, int *h) {
	int pw = 0, ph = 0, rot = 0, at = 0;
	if (sscanf(spec, "%dx%d,%d%n", &pw, &ph, &rot, &at) < 3 || pw <= 0 || ph <= 0) {
		LOG("NX_COMPANION_PANEL_TEST=%s: wanted WxH,ROTATION[,PNG]\n", spec);
		return false;
	}
	if (spec[at] == ',') snprintf(L.test_png, sizeof(L.test_png), "%s", spec + at + 1);
	L.test_w = pw, L.test_h = ph, L.rotation = rot;
	L.test_panel = calloc((size_t)pw * ph, 4);
	if (!L.test_panel) return false;
	set_upright(pw, ph);
	*w = L.up_w, *h = L.up_h;
	LOG("test panel %dx%d in memory, rotation %d: picture %dx%d\n", pw, ph, rot, *w, *h);
	return true;
}

static const char *gamescope_display(void) {
	const char *name = getenv("GAMESCOPE_WAYLAND_DISPLAY");
	return name && *name ? name : NULL;
}

bool drmlease_open(const char *want, int *w, int *h) {
	const char *test = getenv("NX_COMPANION_PANEL_TEST");
	if (test) return open_test(test, w, h);
	memset(&L, 0, sizeof(L));
	L.lease = dsl_lease_request(gamescope_display(), strcmp(want, "auto") ? want : NULL);
	struct dsl_kms_target target;
	if (L.lease && dsl_kms_find_target(dsl_lease_fd(L.lease), dsl_lease_connector_id(L.lease), &target) == 0)
		L.panel = dsl_panel_open(dsl_lease_fd(L.lease), &target);
	if (!L.panel) {
		drmlease_close();
		LOG("not leased: the companion page is not shown\n");
		return false;
	}
	L.rotation = target.rotation;
	dsl_panel_upright_size(L.panel, &L.up_w, &L.up_h);
	*w = L.up_w, *h = L.up_h;
	return true;
}

int drmlease_rotation(void) {
	return L.rotation;
}

static void lost(const char *why) {
	if (!L.lost) LOG("the panel is gone (%s): the companion page is no longer shown\n", why);
	L.lost = true;
}

/* stb_image_write is compiled in the companion runtime (third_party/eden-duo-mods/shim/stb_impl.cpp) */
int stbi_write_png(char const *filename, int w, int h, int comp, const void *data, int stride_in_bytes);

/* The panel in memory as a PNG: XRGB8888 (B, G, R, X in memory) as RGBA */
static void write_test_png(void) {
	size_t n = (size_t)L.test_w * L.test_h;
	uint32_t *rgba = malloc(n * 4);
	if (!rgba) return;
	for (size_t i = 0; i < n; ++i) {
		uint32_t p = L.test_panel[i];
		rgba[i] = 0xff000000u | (p & 0xff00u) | (p >> 16 & 0xffu) | (p & 0xffu) << 16;
	}
	bool ok = stbi_write_png(L.test_png, L.test_w, L.test_h, 4, rgba, L.test_w * 4);
	free(rgba);
	LOG("test panel -> %s: %s\n", L.test_png, ok ? "ok" : "failed");
}

void drmlease_present(const uint32_t *pixels, int stride, bool changed) {
	L.dirty |= changed;
	++L.frames;
	if (L.test_panel) {
		if (L.dirty) {
			double t0 = now_ms();
			dsl_rotate_32(pixels, L.up_w, L.up_h, stride * 4, L.test_panel, L.test_w * 4, L.rotation);
			L.copy_ms += now_ms() - t0, ++L.copies, L.dirty = false;
		}
	} else if (drmlease_alive()) {
		if (L.dirty) {
			double t0 = now_ms();
			int ret = dsl_panel_present(L.panel, pixels, stride * 4, DSL_FORMAT_XRGB8888);
			if (ret == 0) {
				L.copy_ms += now_ms() - t0, ++L.copies, L.dirty = false;
			} else if (ret != -EBUSY) {   /* EBUSY: a flip still to be shown, the picture waits for the next call */
				char why[64];
				snprintf(why, sizeof(why), "flip: %s", strerror(-ret));
				lost(why);
			}
		}
	}
	if (L.frames == 600) {
		LOG("%d of %d frames put on the panel, %.2f ms per copy\n", L.copies, L.frames, L.copies ? L.copy_ms / L.copies : 0.0);
		if (L.test_panel && L.test_png[0]) write_test_png();   /* a run that is ended by a signal never closes the panel */
		L.frames = L.copies = 0, L.copy_ms = 0;
	}
}

bool drmlease_alive(void) {
	if (L.test_panel) return true;
	if (!L.lost && !dsl_lease_alive(L.lease)) lost("lease ended");
	return !L.lost;
}

static void close_test(void) {
	if (L.test_png[0]) write_test_png();
	free(L.test_panel);
	L.test_panel = NULL;
}

void drmlease_close(void) {
	if (L.test_panel) {
		close_test();
		return;
	}
	/* releasing the lease gives the panel back (gamescope blanks it and its bottom-screen session takes it again) */
	dsl_panel_close(L.panel);
	dsl_lease_release(L.lease);
	L.panel = NULL, L.lease = NULL;
}
