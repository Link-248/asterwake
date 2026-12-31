// Touchscreen: the front end pushes the whole set of touch points (dm_touch_set, front.h), and the game reads them every frame through nn::hid::GetTouchScreenState(s) (hle_hid.c → touch_states).
// How the game reads (main 0x1b65260): it clears 16 states, asks for 16, and looks only at state 0 -- the touch count and each touch point's finger_id / x / y; the panel coordinate system is 1280x720 on a Switch 1
// (it writes the constant 0x2d0_00000500 = 720 << 32 | 1280 in the same function). Therefore:
//   · front-end normalized coordinates [0,1) (origin at the top left of the output picture) → x = nx·1280, y = ny·720, clamped to [0,1279] / [0,719] (or the game's own range, touch_range);
//   · short-press latch: the game only looks at the newest state, so a finger pressed and lifted between two reads would be lost entirely without a latch -- in this table every finger is first reported once as Start,
//     and is released only after being reported once more as End after lifting (pressed and lifted between two reads = Start in this report, End in the next).
// TouchState (0x28 bytes, = libnx HidTouchState): +0 delta_time (ns, i64), +8 attributes (bit0 Start / bit1 End), +0xc finger_id,
// +0x10 x, +0x14 y, +0x18 diameter x, +0x1c diameter y, +0x20 rotation angle, +0x24 reserved. TouchScreenState<16>: +0 sample number, +8 touch count, 16 TouchState from +0x10.
#include "base/dm.h"
#include "base/front.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#define TOUCH_HISTORY 16
// One position per press. Only the newest can still be down. Release the head after both its Start and End have been sampled.
typedef struct { float x, y; } touch_pos;
static struct { int head, n, reported; } g_f[16];
static touch_pos g_presses[16][TOUCH_HISTORY];
static unsigned g_down;
// Gestures have their own reader. Keep fingers that overlap in one group until all lift.
// A new group must wait for the previous release, even if the same slot is already down again.
typedef struct { unsigned pending; touch_pos pos[16]; } gesture_group;
static gesture_group g_groups[TOUCH_HISTORY];
static int g_group_head, g_group_count;
static pthread_mutex_t g_tl = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_tsamp; static uint64_t g_tlast_ns;
// The ranges the game gets its coordinates in: what it asked for as it started the touch screen or the gestures (hle_hid.c), else its console's own size
static int g_tw = 1280, g_tht = 720, g_gestw = 1280, g_gesth = 720;
void touch_range(int gestures, int w, int h) {
    if (w <= 0 || h <= 0) return;
    pthread_mutex_lock(&g_tl);
    if (gestures) { g_gestw = w; g_gesth = h; } else { g_tw = w; g_tht = h; }
    pthread_mutex_unlock(&g_tl);
}

static void touch_apply(const dm_touch *t, int n) {
    pthread_mutex_lock(&g_tl);
    unsigned seen = 0;
    gesture_group *group = NULL;
    for (int i = 0; i < n; i++) {
        uint32_t id = t[i].id; if (id >= 16) continue;
        if (!group) {
            if (!g_down && g_group_count < TOUCH_HISTORY) g_group_count++;
            group = &g_groups[(g_group_head + g_group_count - 1) % TOUCH_HISTORY];
            if (!g_down) group->pending = 0;
        }
        unsigned bit = 1u << id;
        group->pos[id] = (touch_pos){t[i].x, t[i].y};
        if (!((g_down | seen) & bit)) {
            group->pending |= bit;
            // If the game stops reading, coalesce overflow into the last unseen press, never the one it has seen start.
            if (g_f[id].n < TOUCH_HISTORY) g_f[id].n++;
        }
        seen |= bit;
        int tail = (g_f[id].head + g_f[id].n - 1) % TOUCH_HISTORY;
        g_presses[id][tail] = (touch_pos){t[i].x, t[i].y};
    }
    g_down = seen;
    pthread_mutex_unlock(&g_tl);
}
// The front ends' touches go through dm_touch_set, which DM_REC sees (hle_hid.c sets the observer); DM_KEYS and DM_CTL touch through
// dm_touch_script, which it does not, so a recording never holds scripted input
void (*_Atomic dm_touch_observer)(const dm_touch *t, int n);
void dm_touch_set(const dm_touch *t, int n) {
    touch_apply(t, n);
    void (*o)(const dm_touch *, int) = atomic_load_explicit(&dm_touch_observer, memory_order_relaxed); if (o) o(t, n);
}
void dm_touch_script(const dm_touch *t, int n) { touch_apply(t, n); }

static int32_t clampi(float v, int hi) { int32_t r = (int32_t)(v * (float)(hi + 1)); return r < 0 ? 0 : r > hi ? hi : r; }
// The touch screen's history, as Horizon's: a sample every 4 ms, the last 16 kept, one sampling sequence for every reader and both operation modes. A read makes a sample only when the newest is 4 ms
// old or the mode changed, and otherwise copies the newest. So two readers in one frame see the same Start and End (one that consumed them left the second with a held finger only: a game's
// on-screen keyboard lit the key and typed nothing), a thread that polls faster than the frame still finds new samples (Unity ends a touch that brings none), and a game started docked takes
// touches after leaving the dock (Unity drops a sampling number at or below the last one it took).
// ponytail: samples are made by reads, not by a timer; a game that reads every 16 ms gets a history 16 ms apart
#define TOUCH_PERIOD_NS 4000000ull
#define TOUCH_POINTS 16
typedef struct { int64_t dt; uint32_t attr; int32_t id, x, y, dx, dy, rot, pad; } touch_point;
_Static_assert(sizeof(touch_point) == 0x28, "TouchState is 0x28 bytes");
typedef struct { int64_t samp; int32_t n, pad; touch_point p[TOUCH_POINTS]; } touch_sample;
static touch_sample g_th[TOUCH_HISTORY];   // g_th[g_tsamp % 16] is the newest
static int g_ton = -1;                     // the newest sample's mode: 1 with the screen in reach

static void touch_take(uint64_t now_ns, int on) {   // one complete sample; the caller holds g_tl
    int64_t dt = g_tlast_ns ? (int64_t)(now_ns - g_tlast_ns) : 0;
    touch_sample *s = &g_th[++g_tsamp % TOUCH_HISTORY]; memset(s, 0, sizeof *s);
    g_tlast_ns = now_ns; g_ton = on; s->samp = g_tsamp;
    for (int id = 0; on && id < TOUCH_POINTS; id++) {
        if (!g_f[id].n) continue;
        touch_pos pos = g_presses[id][g_f[id].head];
        uint32_t attr = 0;
        if (!g_f[id].reported) { attr = 1; g_f[id].reported = 1; }
        else if (g_f[id].n > 1 || !(g_down & (1u << id))) {
            attr = 2; g_f[id].reported = 0; g_f[id].n--;
            g_f[id].head = (g_f[id].head + 1) % TOUCH_HISTORY;
        }
        s->p[s->n++] = (touch_point){dt, attr, id, clampi(pos.x, g_tw - 1), clampi(pos.y, g_tht - 1), 30, 30, 0, 0};
    }
}
// The newest n TouchScreenState<max> (each 0x10 + 0x28 * max bytes, max 1-16), newest first; on: the screen is in reach (handheld), else the samples are empty. Returns how many were written.
int touch_states(void *out, int max, int n, uint64_t now_ns, int on) {
    if (n <= 0) return 0;
    if (max < 1) max = 1; else if (max > TOUCH_POINTS) max = TOUCH_POINTS;
    pthread_mutex_lock(&g_tl);
    int fresh = g_ton != on || now_ns - g_tlast_ns >= TOUCH_PERIOD_NS;
    if (fresh) touch_take(now_ns, on);
    if (n > TOUCH_HISTORY) n = TOUCH_HISTORY;
    // Every entry asked for is cleared, also those no sample fills yet: the console samples from InitializeTouchScreen on, so its history is full by a game's first read. Brotato walks all 16
    // entries whatever count comes back, and an unwritten one sent it through a huge number of fingers: no more frames (nxnative's note)
    size_t stride = 0x10 + 0x28 * (size_t)max; memset(out, 0, stride * (size_t)n);
    if (n > g_tsamp) n = (int)g_tsamp;
    for (int i = 0; i < n; i++) {
        const touch_sample *s = &g_th[(g_tsamp - i) % TOUCH_HISTORY]; uint8_t *o = (uint8_t *)out + stride * (size_t)i;
        int32_t k = s->n < max ? s->n : max;
        memcpy(o, &s->samp, 8); memcpy(o + 8, &k, 4); memcpy(o + 0x10, s->p, sizeof *s->p * (size_t)k);
    }
    touch_sample l = g_th[g_tsamp % TOUCH_HISTORY];
    pthread_mutex_unlock(&g_tl);
    // DM_TOUCH_LOG=1 (acceptance diagnostics): each sample with touch points logs one line -- sample number, touch count, and for each point finger_id / panel x,y / attributes (1 Start, 2 End); capped at 500 lines
    static int lg = -1, nl; if (lg < 0) lg = getenv("DM_TOUCH_LOG") != NULL;
    if (lg && fresh && l.n && nl < 500) {
        char b[256]; int m = snprintf(b, sizeof b, "touch sample %lld points %d", (long long)l.samp, l.n);
        for (int i = 0; i < l.n && m < (int)sizeof b - 40; i++) m += snprintf(b + m, sizeof b - (size_t)m, " | #%d (%d,%d) attribute %u", l.p[i].id, l.p[i].x, l.p[i].y, l.p[i].attr);
        LOG("%s", b); if (++nl == 500) LOG("DM_TOUCH_LOG reached 500 lines, logging stopped");
    }
    return n;
}

// Gestures: nn::hid::GetGestureStates hands the game the newest entries of a gesture recognizer's history (newest first, 16 kept), which Horizon's hid builds from the touch screen.
// Taiko Risshiden V DX reads its taps, pans and swipes only there (main+0x42f1ac acts on types 5–9; its GetTouchScreenState read only tracks the finger), so its menus took no touch while
// this answered 0 entries. The rules are yuzu's (hid_core gesture_handler.cpp): a new touch is Touch (IsNewTouch, unless the entry before is Cancel), one held still for 0.5 s
// becomes Press, a moving one Pan (delta from the last entry's position, velocity over the time since it), two or more fingers whose spread changes by more than 0.5 px Pinch
// (scale = new / old spread) or whose angle turns more than 0.015 rad Rotate (degrees), and a change in the finger count Cancel. On release Touch becomes Tap (IsDoubleTap within
// 0.35 s of the last tap; Press does not tap), Pan becomes Swipe above 400 px/s (direction by the larger delta) or Complete, the others Complete; an Idle entry follows a Complete
// or a Cancel. An entry is written only when the fingers moved, after a forced step (Tap → Complete → Idle) or when a Touch is due to become Press. Unlike yuzu, a gesture stays
// put until a finger has moved GESTURE_SLOP pixels from where it went down: a fingertip on a phone wobbles a pixel or two, and every tap would have come out a Pan.
// Sampled at each read (the games read once or twice a frame). GestureState (0x60 bytes, = libnx HidGestureState): +0 sampling number, +8 context number (gestures detected),
// +0x10 type, +0x14 direction, +0x18 x, +0x1c y (the fingers' mid point), +0x20 delta x, +0x24 delta y, +0x28 velocity x, +0x2c velocity y (px/s), +0x30 attributes (bit 4 IsNewTouch,
// bit 8 IsDoubleTap), +0x34 scale, +0x38 rotation angle, +0x3c point count, +0x40 four points (x, y); coordinates on the 1280x720 panel as the touch states
enum { GT_IDLE, GT_COMPLETE, GT_CANCEL, GT_TOUCH, GT_PRESS, GT_TAP, GT_PAN, GT_SWIPE, GT_PINCH, GT_ROTATE };
enum { GD_NONE, GD_LEFT, GD_UP, GD_RIGHT, GD_DOWN };
#define GESTURE_SLOP 8
typedef struct { int64_t samp, ctx; int32_t type, dir, x, y, dx, dy; float vx, vy; uint32_t attr; float scale, rot; int32_t npt, pt[4][2]; } gesture_state;
_Static_assert(sizeof(gesture_state) == 0x60, "GestureState is 0x60 bytes");
typedef struct { int n; int32_t pt[4][2], mx, my; float dist, angle; } gesture_props;
static gesture_state g_gr[16]; static uint64_t g_gw;   // history: g_gr[(g_gw - 1) % 16] is the newest of g_gw written
static gesture_props g_glast, g_gdown;                  // the fingers of the last entry; where the gesture's fingers went down
static int64_t g_gctx; static int g_gforce, g_gtap_ok, g_gslop;
static uint64_t g_gupd_ns, g_gtap_ns; static float g_gpan_dt;

static void gesture_read(gesture_props *g) {   // the fingers down now (or pressed since the last sample), in finger id order, at most 4
    if (!g_group_count) return;
    gesture_group *group = &g_groups[g_group_head];
    unsigned points = group->pending | (g_group_count == 1 ? g_down : 0);
    if (!points) {
        g_group_head = (g_group_head + 1) % TOUCH_HISTORY;
        g_group_count--;
        return;
    }
    group->pending = 0;
    for (int id = 0; id < 16 && g->n < 4; id++) if (points & (1u << id)) {
        g->pt[g->n][0] = clampi(group->pos[id].x, 1279);
        g->pt[g->n][1] = clampi(group->pos[id].y, 719);
        g->n++;
    }
    for (int i = 0; i < g->n; i++) { g->mx += g->pt[i][0] / g->n; g->my += g->pt[i][1] / g->n; }
    for (int i = 0; i < g->n; i++) g->dist += hypotf((float)(g->mx - g->pt[i][0]), (float)(g->my - g->pt[i][1])) / (float)g->n;
    if (g->n) g->angle = atan2f((float)(g->my - g->pt[0][1]), (float)(g->mx - g->pt[0][0]));
}
static void gesture_sample(uint64_t now) {
    const gesture_state *le = g_gw ? &g_gr[(g_gw - 1) % 16] : NULL;
    int ltype = le ? le->type : GT_IDLE;
    // Tap and Swipe retain the old points until Complete. Don't consume a new press as a move.
    gesture_props g = {0};
    if (ltype != GT_TAP && ltype != GT_SWIPE) gesture_read(&g);
    float dt = g_gupd_ns ? (float)(now - g_gupd_ns) / 1e9f : 0;
    if (g.n && g.n == g_glast.n && !g_gslop) {   // within the slop the fingers stay where they went down
        int out = 0;
        for (int i = 0; i < g.n; i++) out |= abs(g.pt[i][0] - g_gdown.pt[i][0]) > GESTURE_SLOP || abs(g.pt[i][1] - g_gdown.pt[i][1]) > GESTURE_SLOP;
        if (out) g_gslop = 1; else g = g_glast;
    }
    int upd = g_gforce || g.n != g_glast.n || memcmp(g.pt, g_glast.pt, sizeof g.pt);
    if (!upd && ltype == GT_TOUCH && le->npt == 1 && dt > 0.5f) upd = g_gtap_ok;   // due to become Press
    if (!upd) return;
    g_gforce = 0;
    gesture_state s; memset(&s, 0, sizeof s); s.samp = le ? le->samp + 1 : 1;
    int type = GT_IDLE; uint32_t attr = 0;
    if (g.n) {
        if (!g_glast.n) {   // a new gesture
            g_gctx++; type = GT_TOUCH; g_gdown = g; g_gslop = 0;
            if (ltype != GT_CANCEL) { attr |= 1u << 4; g_gtap_ok = 1; }
        } else if (g.n != g_glast.n) {   // the finger count changed: cancel and start over at the next sample
            type = GT_CANCEL; g_gtap_ok = 0; memset(&g, 0, sizeof g);
        } else if (memcmp(g.pt, g_glast.pt, sizeof g.pt)) {
            type = GT_PAN; s.dx = g.mx - (le ? le->x : g.mx); s.dy = g.my - (le ? le->y : g.my);
            if (dt > 0) { s.vx = (float)s.dx / dt; s.vy = (float)s.dy / dt; }
            g_gpan_dt = dt;
            if (fabsf(g.dist - g_glast.dist) > 0.5f) { type = GT_PINCH; s.scale = g_glast.dist > 0 ? g.dist / g_glast.dist : 1; }
            float turn = atanf((g.angle - g_glast.angle) / (1 + g.angle * g_glast.angle));
            if (fabsf(turn) > 0.015f) { type = GT_ROTATE; s.scale = 0; s.rot = turn * 180.0f / (float)M_PI; }
        } else if (ltype == GT_TOUCH) type = GT_PRESS;
    } else if (g_glast.n) {   // released
        switch (ltype) {
        case GT_TOUCH:
            g_gforce = 1;
            if (!g_gtap_ok) { type = GT_CANCEL; break; }
            type = GT_TAP; g = g_glast;
            if (g_gtap_ns && now - g_gtap_ns < 350000000ull) attr |= 1u << 8;
            g_gtap_ns = now; break;
        case GT_PRESS: case GT_TAP: case GT_SWIPE: case GT_PINCH: case GT_ROTATE: type = GT_COMPLETE; g_gforce = 1; break;
        case GT_PAN: {
            float t = g_gpan_dt + dt, vx = t > 0 ? (float)le->dx / t : 0, vy = t > 0 ? (float)le->dy / t : 0;
            g_gforce = 1;
            if (hypotf(vx, vy) <= 400.0f) { type = GT_COMPLETE; break; }
            type = GT_SWIPE; g = g_glast; s.vx = vx; s.vy = vy; s.dx = le->dx; s.dy = le->dy;
            s.dir = abs(s.dx) > abs(s.dy) ? (s.dx > 0 ? GD_RIGHT : GD_LEFT) : (s.dy > 0 ? GD_DOWN : GD_UP);
            break;
        }
        default: break;
        }
    } else if (ltype == GT_COMPLETE || ltype == GT_CANCEL) g_gctx++;
    s.ctx = g_gctx; s.type = type; s.attr = attr; s.x = g.mx; s.y = g.my; s.npt = g.n; memcpy(s.pt, g.pt, sizeof s.pt);
    g_glast = g; g_gupd_ns = now; g_gr[g_gw++ % 16] = s;
    static int lg = -1, nl; if (lg < 0) lg = getenv("DM_TOUCH_LOG") != NULL;   // DM_TOUCH_LOG=1 also logs each gesture entry (up to 500 lines)
    if (lg && nl < 500) { LOG("gesture #%lld context %lld type %d (%d,%d) delta (%d,%d) points %d attributes %#x direction %d", (long long)s.samp, (long long)s.ctx, s.type, s.x, s.y, s.dx, s.dy, s.npt, s.attr, s.dir); nl++; }
}
// Fill up to n GestureStates, newest first; returns how many
int gesture_fill(void *out, int n, uint64_t now_ns) {
    if (n <= 0) return 0;
    pthread_mutex_lock(&g_tl);
    gesture_sample(now_ns);
    int k = g_gw < 16 ? (int)g_gw : 16; if (k > n) k = n;
    for (int i = 0; i < k; i++) {   // recognized on 1280x720, whose distances the rules above are in; handed out in the game's range
        gesture_state s = g_gr[(g_gw - 1 - (uint64_t)i) % 16];
        s.x = s.x * g_gestw / 1280; s.y = s.y * g_gesth / 720; s.dx = s.dx * g_gestw / 1280; s.dy = s.dy * g_gesth / 720;
        s.vx *= (float)g_gestw / 1280; s.vy *= (float)g_gesth / 720;
        for (int p = 0; p < s.npt; p++) { s.pt[p][0] = s.pt[p][0] * g_gestw / 1280; s.pt[p][1] = s.pt[p][1] * g_gesth / 720; }
        memcpy((uint8_t *)out + 0x60 * (size_t)i, &s, sizeof s);
    }
    pthread_mutex_unlock(&g_tl);
    return k;
}
