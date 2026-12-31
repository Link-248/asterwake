// The panel's 60 Hz vsyncs, reckoned from the times its frames were shown (vka_tick.c). Free of Android, so the Mac's unit test (runtime/tests/t_android_tick.c) can check it
#ifndef VKA_TICK_H
#define VKA_TICK_H
#include <math.h>
#include <stdint.h>

#define VKT_MS (1000.0 / 60)
typedef struct { int64_t at; uint64_t n; double ms; int seen; } vka_tick;   // a vsync's time (ns) and number, their distance, how many frames told it

// A frame was shown at ns on a panel that says it refreshes every refresh_ms. The shown times lie on the panel's real refreshes: the distance follows them, and the vsync moves on
// by whole ones (every second refresh of a 120 Hz panel is one). A panel without 60 Hz vsyncs (50, 90, 144 Hz) forgets it all: the caller keeps its own clock
static inline void vka_tick_shown(vka_tick *t, int64_t ns, double refresh_ms) {
    long per = refresh_ms > 1 ? lround(VKT_MS / refresh_ms) : 0;
    if (per < 1 || fabs((double)per * refresh_ms - VKT_MS) > 0.5) { t->seen = 0; t->at = 0; return; }
    if (!t->at) { t->at = ns; t->ms = VKT_MS; return; }
    double d = (double)(ns - t->at) / 1e6, r = t->ms / (double)per; long k = d > 0 ? lround(d / r) : 0;
    if (k < 1) return;
    double ms = d / (double)k * (double)per;
    if (k < 30 && fabs(ms - VKT_MS) < 0.5) { t->seen++; t->ms += (ms - t->ms) / (t->seen < 64 ? t->seen : 64); }
    t->n += (uint64_t)(k / per); t->at = ns - (int64_t)((double)(k % per) * r * 1e6);
}
static inline int vka_tick_known(const vka_tick *t) { return t->seen >= 30; }
static inline uint64_t vka_tick_count(const vka_tick *t, int64_t now) { return t->n + (now > t->at ? (uint64_t)((double)(now - t->at) / 1e6 / t->ms) : 0); }   // vsyncs up to now
static inline int64_t vka_tick_time(const vka_tick *t, uint64_t n) { return t->at + (int64_t)(((double)n - (double)t->n) * t->ms * 1e6); }   // when vsync n comes
// The vsync a frame starts on, steps after the one before it (*last); one that has passed already = now
static inline int64_t vka_tick_next(const vka_tick *t, uint64_t *last, int steps, int64_t now) {
    uint64_t c = vka_tick_count(t, now), w = *last + (uint64_t)steps;
    if (w > c + (uint64_t)steps) w = c + (uint64_t)steps;   // (the count was started again)
    *last = w > c ? w : c; return w > c ? vka_tick_time(t, w) : now;
}

// Frames too many in line for the screen. ms: how long a finished frame waited for the compositor. When every one of 300 frames waited more than a whole vsync (and 3 ms to spare),
// one frame can go without the screen ever running dry: 1 = the game may sit out one vsync. A stutter that used the line up within those frames keeps it
#define VKT_LINE 300
typedef struct { double low; int n; } vka_line;
static inline int vka_line_over(vka_line *l, double ms, int frames) {
    if (!l->n || !(ms >= l->low)) l->low = ms;
    if (++l->n < frames) return 0;
    l->n = 0; return l->low > VKT_MS + 3;
}
static inline int vka_line_add(vka_line *l, double ms) { return vka_line_over(l, ms, VKT_LINE); }
// The same with frame generation on, where the game keeps the host's clock: at 60 images a second a 59.75 Hz panel gets one too many every four seconds, so the line is judged
// over 60 game frames (two seconds at 30 fps) and a generated image goes, never one of the game's. ms: how long the image waited beyond the time it was meant for
#define VKT_GEN_LINE 60
static inline int vka_gen_line_add(vka_line *l, double ms) { return vka_line_over(l, ms, VKT_GEN_LINE); }
#endif
