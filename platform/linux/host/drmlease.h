/* A panel leased from the compositor (DRM lease), for systems whose compositor drives only one of the two panels: Armada's Game Mode on the AYN Thor,
 * where gamescope shows the top panel and leases the bottom one (DSI-1) to a program that asks. The companion page (companion_panel.c) goes on it as a
 * CPU picture. drmlease.c does it with dslease (platform/linux/third_party/dslease, MIT). */
#ifndef NX_DRMLEASE_H
#define NX_DRMLEASE_H

#include <stdbool.h>
#include <stdint.h>

/* Leases the panel named want (a connector such as DSI-1, or "auto": the first one offered) from the compositor at
 * GAMESCOPE_WAYLAND_DISPLAY (else WAYLAND_DISPLAY) and lights it, black. False (logged) when no lease is granted. *w, *h: the picture's size,
 * upright (the panel's mode, turned by its orientation). NX_COMPANION_PANEL_TEST=WxH,ROTATION[,PNG] (tests): no compositor and no panel, a WxH
 * panel in memory instead, written to PNG at every 600th drmlease_present and at drmlease_close. */
bool drmlease_open(const char *want, int *w, int *h);
/* the panel's orientation, counter-clockwise degrees as DRM counts them (Right Side Up: 270), for the touchscreen's turn */
int drmlease_rotation(void);
/* The compositor's and the panel's events, then the upright picture (XRGB8888, stride in pixels) onto the panel if it changed since it was last put
 * there (changed: drawn since the last call). Waits for nothing: while the panel still has a flip to show, the picture waits for the next call. */
void drmlease_present(const uint32_t *pixels, int stride, bool changed);
/* The compositor's events, then false once the lease ended or the compositor's connection failed */
bool drmlease_alive(void);
void drmlease_close(void);

#endif
