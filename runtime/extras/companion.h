#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>

#pragma GCC visibility push(default)
void nxhost_companion_arm(void);
int nxhost_companion_open(const char *path, const char *data, uint64_t title, const char *build, int w, int h);
void nxhost_companion_close(void);
void nxhost_companion_tick(void);
void nxhost_companion_present(int visible);
void nxhost_companion_panel(int w, int h);
void nxhost_companion_touch(int finger, int x, int y, int down);
int nxhost_companion_haptic(void);
void nxhost_companion_battery(int percent, int charging);
uint64_t nxhost_companion_frame_size(void);
int nxhost_companion_frame(void *rgba, size_t bytes, int w, int h, int refresh);
#pragma GCC visibility pop
