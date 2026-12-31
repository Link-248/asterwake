#include "gpu/nvn_present.h"
#include "base/dm.h"
#include <stdatomic.h>

_Atomic uint32_t nvn_layer_wh;   // w | h << 16 of the last sized CreateLayer, 0 = none
void dm_vi_layer_size(int *w, int *h) { uint32_t v = nvn_layer_wh; *w = (int)(v & 0xffff); *h = (int)(v >> 16); }
_Atomic uint64_t nvn_crop;   // x | y << 16 | w << 32 | h << 48, 0 = none
void dm_vi_layer_crop(int c[4]) { uint64_t v = nvn_crop; c[0] = (int)(v & 0xffff); c[1] = (int)(v >> 16 & 0xffff); c[2] = (int)(v >> 32 & 0xffff); c[3] = (int)(v >> 48); }

int nvn_hz = -1, nvn_display_mode;
_Atomic uint64_t nvn_itv2_since;   // start of the game's current run of intervals >= 2 (now_ns; 0 = it is 1 now)
__attribute__((weak)) int dm_thermal_now(void) { return -1; }
__attribute__((weak)) uint8_t *dm_fps_state;   // loader.c; graphics unit tests have no loader
int nvn_engine_stub = 1;   // the weak dm_fps_lock_engine's answer, for graphics unit tests (t_nvn sets it)
__attribute__((weak)) int dm_fps_lock_engine(void) { return nvn_engine_stub; }   // hle_fpslock.c: the host writes fps_target into an engine limiter of this main
__attribute__((weak)) int dm_movie_playing(void) { return 0; }   // hle_movie.c: a movie's pictures are being handed out; graphics unit tests have no movie decoder
// Thermal cap: while the device is thermally serious or worse (thermalState >= 2) the frame step holds 30 fps, and it goes back to the cap after the device
// has been fair or better for THERMAL_CALM_NS, so it does not flap.
// DM_THERMAL_CAP=0 turns it off.
#define THERMAL_CALM_NS 30000000000ull
int nvn_thermal_capped(void) {
    // Acquire, present and the display-link configuration can ask on different
    // threads. Serialize the sample and its recovery timer as one transition;
    // take the clock inside the lock so samples cannot arrive out of order.
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static int on = -1, capped; static uint64_t last, calm_since;
    pthread_mutex_lock(&mu);
    if (on < 0) { const char *e = getenv("DM_THERMAL_CAP"); on = !(e && !strcmp(e, "0")); }
    if (on) {
        uint64_t now = now_ns();
        if (now - last >= 1000000000ull) {   // the thermal state is read once a second
            last = now;
            int th = dm_thermal_now();
            if (th >= 2) { calm_since = 0; if (!capped) { capped = 1; LOGQ(perf, "[nvn] thermal state %d: the frame step holds 30 fps until the device is fair again for %llu s (DM_THERMAL_CAP=0 turns this off)", th, THERMAL_CALM_NS / 1000000000ull); } }
            else if (capped) { if (!calm_since) calm_since = now; else if (now - calm_since >= THERMAL_CALM_NS) { capped = 0; LOGQ(perf, "[nvn] thermal state %d for %llu s: back to the frame rate cap", th, THERMAL_CALM_NS / 1000000000ull); } }
        }
    }
    int result = capped;
    pthread_mutex_unlock(&mu);
    return result;
}
__attribute__((weak)) int dm_fps_limit_step(void) { return 0; }   // hle_fpslock.c; graphics unit tests have no host
int nvn_fps_step_cap(void) {
    if (!dm_fps_state) return 0;
    uint32_t b = __atomic_load_n((uint32_t *)dm_fps_state, __ATOMIC_RELAXED); float t; memcpy(&t, &b, sizeof t);
    if (t <= 0) return 0;
    // Movies and a 30 fps target still need thermal samples: heat must reset the
    // calm interval, and cooling during those caps counts towards recovery.
    int thermal = nvn_thermal_capped();
    if (dm_movie_playing()) return 30;   // a movie: its player takes a picture per game frame, paced for the Switch's 30 (hle_movie.c)
    // The frame limit held by the frame step (hle_fpslock.c dm_fps_limit_step: 60, 30 or 20; the state page says 30 for 20, the rate the stubs know)
    int c = t <= 30 || thermal ? 30 : 60, l = dm_fps_limit_step();
    return l && l < c ? l : c;
}
// Engine-native frame limiters have no frame-step state page. Their requested
// cap still governs presentation, even when the profile uses display pacing.
// Without a limiter the host writes (dm_fps_lock_engine) nothing makes the game
// follow the cap, so the game's own present interval stays: a fixed-step game
// presented at a cap it does not step by runs fast or slow.
// The cap can change while the game runs (hle_fpslock.c dm_fps_target_set: the Android launcher's in-game panel, DM_CTL "fps <n>"): it is read again when its generation moves.
// Presentation holds whole vsyncs only (60, 30, 20, 15); 40 and 45 are left to an engine limiter that paces itself, and the game's interval stays.
// An engine floor (sead's dynamic interval controller, hle_fpslock.c MIN_VSYNCS_I32) is not a fixed rate: dm_fps_lock_engine leaves it out and the game's own interval, at or above the floor, stays; so does a framework step count (STEPS_I32, a profile's fps_steps), whose interval the game sets to its steps a frame
__attribute__((weak)) int dm_fps_target(void) { const char *e = getenv("DM_FPS_TARGET"); return e ? atoi(e) : DM_GAME_FPS_TARGET; }   // hle_fpslock.c; graphics unit tests have no host
__attribute__((weak)) int dm_fps_target_gen(void) { return 0; }
__attribute__((weak)) int dm_fps_lock_floor(void) { return 0; }
int nvn_present_cap = -1; static int g_present_gen;
int nvn_fps_present_cap(void) {
    if (dm_fps_state) return nvn_fps_step_cap();
    int gen = dm_fps_target_gen();
    if (nvn_present_cap < 0 || gen != g_present_gen) {
        int t = dm_fps_target(), first = nvn_present_cap < 0; g_present_gen = gen;
        nvn_present_cap = t > 0 && t <= 60 && 60 % t == 0 ? t : 0;
        if (nvn_present_cap && !dm_fps_lock_engine()) {
            if (dm_fps_lock_floor()) LOGQ(perf, "[nvn] present cap %d fps: the game's frame-rate controller holds it (a floor or a step count the host writes, hle_fpslock.c), so presentation follows the interval the game sets", nvn_present_cap);
            else LOGQ(perf, "[nvn] present cap %d fps not applied: this main has neither a frame step nor an engine frame limit the host writes that fixes the rate, so the game's own present interval stays", nvn_present_cap);
            nvn_present_cap = 0;
        } else if (!first) LOGQ(perf, "[nvn] present cap now %d%s", nvn_present_cap, nvn_present_cap ? " fps" : " (the game's own interval)");
    }
    return nvn_present_cap;
}
_Atomic int nvn_fs_k;   // the hold presentation follows (0 = not decided yet)
// The frame rate the game itself asks for: 30 in game mode when the present interval has been >= 2 for a full second (the display link follows at 30 Hz, mtl_fps_target), otherwise 60; back to 60 at once when the interval returns to 1. Intervals of 3 or more (20 fps or less) have no matching display-link mode and run at 30.
// The one-second hold: Mario 1.2.1 picks the interval from the previous frame's time (main+0xcfd24), setting 2 for the frame after a slow one and then 1 again (123 times in two minutes).
// The display link runs at 30 Hz at a 30 cap, except while the game fixes its own step at 1 (BotW's VFR override)
int nvn_game_fps(void) { int c = nvn_fps_present_cap(); if (c) return c == 30 && atomic_load(&nvn_fs_k) == 1 && nvn_fstep_on() ? 60 : c; uint64_t s = atomic_load(&nvn_itv2_since); return nvn_hz > 0 && !nvn_display_mode && s && now_ns() - s >= 1000000000ull ? 30 : 60; }
