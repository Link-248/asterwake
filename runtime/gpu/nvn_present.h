#pragma once
#include <stdint.h>

extern _Atomic uint32_t nvn_layer_wh;
extern _Atomic uint64_t nvn_crop;
void dm_vi_layer_size(int *w, int *h);
void dm_vi_layer_crop(int c[4]);   // nvn_present.c: x, y, w, h the game last cropped its layer to (all 0 = none)

extern int nvn_hz, nvn_display_mode;
extern _Atomic uint64_t nvn_itv2_since;
extern _Atomic int nvn_fs_k;
extern int nvn_present_cap, nvn_engine_stub;
int dm_thermal_now(void);
int nvn_thermal_capped(void);
int nvn_fps_step_cap(void);
int nvn_fps_present_cap(void);
static inline int nvn_fstep_on(void) { return nvn_fps_step_cap() != 0; }   // the host decides the steps in whole vsyncs
int nvn_game_fps(void);
