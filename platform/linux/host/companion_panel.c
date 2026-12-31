// The companion page on a second panel, on Linux: what the Android launcher's Companion (the session's worker) and CompanionPage (the lower screen's view) do,
// for a panel the compositor leases out. On the AYN Thor in Armada's Game Mode, gamescope shows the game on the top panel and leases the bottom one (DSI-1).
// This thread leases that panel (drmlease.c), opens the package once the game has drawn a frame, ticks the runtime at 60 Hz, puts the page on the panel fitted
// and centred as the Android page's FIT_CENTER does, and sends the panel's touches to the runtime in the page's pixels. Every runtime call is made on this
// thread, as Companion's worker makes them. A game started without a package, or a system that leases nothing, keeps one window.
//   NX_COMPANION             the package's folder (it holds dualscreen/manifest.json); unset: no companion
//   NX_COMPANION_DATA        the folder for the package's own state (default: companion-data beside DM_SAVE)
//   NX_COMPANION_PANEL       the connector to ask for (DSI-1), "auto" (the default: the first one offered) or 0 (off)
//   NX_COMPANION_TOUCH       the touchscreen: an evdev device name (the default: bottom_touchscreen, the AYN Thor's)
//   NX_COMPANION_PANEL_TEST  WxH,ROTATION[,PNG]: a panel in memory, no compositor (drmlease.h), and no touchscreen
#include "companion_panel.h"
#include "drmlease.h"
#include "extras/companion.h"
#include "game_profile.h"

#include <SDL3/SDL_power.h>
#include <dslease.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define LOG(...) fprintf(stderr, "[companion] " __VA_ARGS__)

enum { OPEN_POLL_MS = 100, TICK_HZ = 60, PAGE_EVERY = 2, BATTERY_EVERY = 5 * TICK_HZ };   // as Companion.java (100 ms, 60 Hz) and CompanionPage.java (33 ms, 5 s)

static int g_up_w, g_up_h, g_rotation;   // the panel's upright picture and orientation (set before the touch thread starts)

static void sleep_ms(int ms) { struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&ts, NULL); }

// The touchscreen's thread hands each change of the finger over; the worker gives them to the runtime before its ticks. Presses and releases are kept, each
// one; a held finger's positions between them are not, only the newest: a drag made while a tick takes long is hundreds of positions. A touch then waits
// as at most three changes (its press, its newest position, its release), and a press that finds no room for three is left out with the rest of its touch
enum { TOUCH_QUEUE = 192, TOUCH_CHANGES = 3 };
struct touch_change { struct dsl_touch_point point; bool press; };
static struct { pthread_mutex_t mu; struct touch_change q[TOUCH_QUEUE]; int n; bool down, left_out; } g_touch = {PTHREAD_MUTEX_INITIALIZER};
void companion_panel_on_touch(const struct dsl_touch_point *point, void *data) {
    (void)data;
    pthread_mutex_lock(&g_touch.mu);
    // a release of a finger that is up changes nothing: the touchscreen's thread lifts the finger when the device goes away, whether it was down or not,
    // and no room was kept for such a change
    if (!point->down && !g_touch.down) { pthread_mutex_unlock(&g_touch.mu); return; }
    bool press = point->down && !g_touch.down, move = point->down && !press;
    g_touch.down = point->down;
    if (press) g_touch.left_out = g_touch.n > TOUCH_QUEUE - TOUCH_CHANGES;
    if (g_touch.left_out) {
        static bool said;
        if (press && !said) { said = true; LOG("[RED] %d touch changes wait for the runtime: touches are left out until there is room (said once)\n", g_touch.n); }
    }
    else if (move && g_touch.n && g_touch.q[g_touch.n - 1].point.down && !g_touch.q[g_touch.n - 1].press) g_touch.q[g_touch.n - 1].point = *point;
    else g_touch.q[g_touch.n++] = (struct touch_change){*point, press};
    pthread_mutex_unlock(&g_touch.mu);
}
// Before a tick the runtime is given either the finger's waiting positions (a press and its newest position) or one release, never a release with what
// came before or after it. The runtime reads the finger once a tick (AuxRouting::GetTouch) and takes a tap from two readings, the finger down and then gone:
// a press given with its release, or a release with the next press, is one reading, and that tap is not counted. Changes wait here while a tick takes long
// (a package's scan of the game's memory inside the tick: 8.8 s every 20 s with Metroid Dread's before gameplay), so several taps can be waiting
static void touches_to_runtime(void) {
    struct dsl_touch_point q[TOUCH_CHANGES]; int n = 0;
    pthread_mutex_lock(&g_touch.mu);
    if (g_touch.n && !g_touch.q[0].point.down) q[n++] = g_touch.q[0].point;
    else while (n < g_touch.n && n < TOUCH_CHANGES && g_touch.q[n].point.down) { q[n] = g_touch.q[n].point; n++; }
    g_touch.n -= n; memmove(g_touch.q, g_touch.q + n, (size_t)g_touch.n * sizeof g_touch.q[0]);
    pthread_mutex_unlock(&g_touch.mu);
    for (int i = 0; i < n; i++) {
        float u, v;
        dsl_touch_to_upright(&q[i], g_rotation, &u, &v);
        int x = (int)(u * g_up_w), y = (int)(v * g_up_h);   // (the device's last unit is 1.0: the page's last pixel, not one past it)
        nxhost_companion_touch(0, x < g_up_w ? x : g_up_w - 1, y < g_up_h ? y : g_up_h - 1, q[i].down);
    }
}

// The page (R, G, B, A bytes, w x h) into the upright picture (XRGB8888, pw x ph), scaled to fit and centred, black around it
void companion_panel_fit(const uint8_t *page, int w, int h, uint32_t *pic, int pw, int ph) {
    int dw = pw, dh = (int)((long)h * pw / w);
    if (dh > ph) { dh = ph; dw = (int)((long)w * ph / h); }
    int ox = (pw - dw) / 2, oy = (ph - dh) / 2;
    memset(pic, 0, (size_t)pw * ph * 4);
    for (int y = 0; y < dh; y++) {
        const uint8_t *row = page + (size_t)((long)y * h / dh) * w * 4;
        uint32_t *d = pic + (size_t)(oy + y) * pw + ox;
        for (int x = 0; x < dw; x++) {
            const uint8_t *s = row + (size_t)((long)x * w / dw) * 4;
            d[x] = 0xff000000u | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
        }
    }
}

// 1 the package is loaded, 0 the runtime refused it or the panel was lost while waiting. The host answers 0 until the game has drawn its first frame (nxhost_companion_arm)
static int open_package(const char *package) {
    char data[1100]; const char *d = getenv("NX_COMPANION_DATA"), *save = getenv("DM_SAVE");
    if (!d || !*d) { snprintf(data, sizeof data, "%s/../companion-data", save && *save ? save : "."); d = data; }
    // main's build ID as the pack has it (its first 16 bytes): the host passes its own when given none
    for (;;) {
        if (!drmlease_alive()) return 0;   // the panel went before the game drew a frame
        int state = nxhost_companion_open(package, d, strtoull(DM_GAME_ID, NULL, 16), "", g_up_w, g_up_h);
        if (state) return state > 0;
        sleep_ms(OPEN_POLL_MS);
    }
}

static void battery_to_runtime(void) {
    int percent = -1;
    SDL_PowerState state = SDL_GetPowerInfo(NULL, &percent);
    if (percent >= 0) nxhost_companion_battery(percent, state == SDL_POWERSTATE_CHARGING || state == SDL_POWERSTATE_CHARGED);
}

// The newest page onto the panel, when there is a new one, and black when the runtime has cleared its page. page, pw, ph: the buffer the page is copied into, made again when the page's size changes
static int show_page(uint8_t **page, int *pw, int *ph, uint32_t *pic) {
    uint64_t size = nxhost_companion_frame_size();
    int w = (int)(size >> 32), h = (int)(uint32_t)size, refresh = 0, changed = 0;
    if ((w <= 0 || h <= 0) && *page) {   // the runtime cleared its page (clear_ui): the panel goes black, as CompanionPage drops its bitmap
        free(*page); *page = NULL; *pw = *ph = 0;
        memset(pic, 0, (size_t)g_up_w * g_up_h * 4);
        changed = 1;
    }
    if (w > 0 && h > 0 && (w != *pw || h != *ph)) {
        uint8_t *p = realloc(*page, (size_t)w * h * 4);
        if (p) { *page = p; *pw = w; *ph = h; refresh = 1; }   // a new buffer holds nothing yet: the frame there is, again
    }
    if (*page && w == *pw && h == *ph && nxhost_companion_frame(*page, (size_t)w * h * 4, w, h, refresh)) { companion_panel_fit(*page, w, h, pic, g_up_w, g_up_h); changed = 1; }
    drmlease_present(pic, g_up_w, changed);
    return changed;
}

int companion_panel_run(const char *package, int max_ticks) {
    const char *want = getenv("NX_COMPANION_PANEL");
    if (!drmlease_open(want && *want ? want : "auto", &g_up_w, &g_up_h)) return -1;   // the lower screen first, as Companion.start: none, no session
    g_rotation = drmlease_rotation();
    uint32_t *pic = calloc((size_t)g_up_w * g_up_h, 4);
    if (!pic || !open_package(package)) {
        LOG("%s: the second panel is given back\n", !pic ? "no memory for the panel's picture" : drmlease_alive() ? "the companion package was refused" : "the panel is gone");
        drmlease_close(); free(pic);
        return -1;
    }
    const char *touch = getenv("NX_COMPANION_TOUCH");
    struct dsl_touch_thread *touches = getenv("NX_COMPANION_PANEL_TEST") ? NULL : dsl_touch_thread_start(touch && *touch ? touch : "bottom_touchscreen", companion_panel_on_touch, NULL);
    LOG("the page is on the leased panel, %dx%d upright\n", g_up_w, g_up_h);
    uint8_t *page = NULL; int pw = 0, ph = 0, shown = 0;
    struct timespec next; clock_gettime(CLOCK_MONOTONIC, &next);
    for (int tick = 0; drmlease_alive() && (max_ticks <= 0 || tick < max_ticks); tick++) {
        touches_to_runtime();
        nxhost_companion_tick();
        if (tick % BATTERY_EVERY == 0) battery_to_runtime();
        if (tick % PAGE_EVERY == 0) shown += show_page(&page, &pw, &ph, pic);
        // the next tick 1/60 s after this one was due, and no sooner than 2 ms from now: after a tick that took long the ticks it missed are not made up
        // for (as Companion.java's deadline)
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t due = (int64_t)next.tv_sec * 1000000000 + next.tv_nsec + 1000000000 / TICK_HZ, soonest = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec + 2000000;
        if (due < soonest) due = soonest;
        next.tv_sec = due / 1000000000; next.tv_nsec = due % 1000000000;
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    nxhost_companion_present(0);
    dsl_touch_thread_stop(touches);
    drmlease_close();
    free(page); free(pic);
    return shown;
}

static void *panel_thread(void *package) {
    pthread_setname_np(pthread_self(), "companion");
    if (companion_panel_run(package, 0) < 0) return NULL;
    // the panel is gone (the lease ended): the loaded package is still ticked, as Companion.java ticks one whose page is hidden
    for (;;) { nxhost_companion_tick(); sleep_ms(1000 / TICK_HZ); }
    return NULL;
}

void companion_panel_start(void) {
    const char *package = getenv("NX_COMPANION"), *want = getenv("NX_COMPANION_PANEL");
    if (!package || !*package || (want && !strcmp(want, "0"))) return;
    char manifest[1100]; snprintf(manifest, sizeof manifest, "%s/dualscreen/manifest.json", package);
    if (access(manifest, R_OK)) { LOG("[RED] NX_COMPANION=%s: no dualscreen/manifest.json there, no companion\n", package); return; }
    nxhost_companion_arm();   // before the game starts: the package is opened once a frame was drawn
    pthread_t t;
    if (pthread_create(&t, NULL, panel_thread, (void *)package)) { LOG("[RED] no thread for the second panel\n"); return; }
    pthread_detach(t);
}
