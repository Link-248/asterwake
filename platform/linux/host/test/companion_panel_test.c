// companion_panel.c against a panel in memory (NX_COMPANION_PANEL_TEST) and stand-ins of the host's companion functions (runtime/extras/companion.h): the package is
// opened with the panel's upright size once the host stops answering "not yet", the runtime is ticked and told at the end that the page is not shown, the page
// goes on the panel turned by its orientation, a page the runtime clears leaves the panel black and a later page is drawn, and a page of another shape is
// fitted and centred with black around it. Touches that wait reach the runtime one press or release a tick, at the page's pixels;
// a long drag keeps its press, its last position and its release, and the tap after it arrives whole; of more taps than can wait, whole taps arrive; a lifted finger
// that was up already (the touchscreen going away) is not kept, with every slot taken or not.
// companion_panel_test <png path>
#include "platform/linux/host/companion_panel.h"
#include "extras/companion.h"

#include <dslease.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#include "stb/stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION   // drmlease.c writes the panel in memory with it (in the host, the companion runtime compiles it)
#include "stb/stb_image_write.h"

enum { PAGE_W = 1240, PAGE_H = 1080, PANEL_W = 1080, PANEL_H = 1240, TICKS = 8 };   // the Thor's bottom panel scans out 1080x1240, Right Side Up (270)

static int g_open_asks, g_open_w, g_open_h, g_ticks, g_present_off, g_frames_given;
static uint64_t g_open_title;
static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

// the host's side, as runtime/extras/companion.c answers: not yet for the first asks (no game frame drawn), then loaded
int nxhost_companion_open(const char *path, const char *data, uint64_t title, const char *build, int w, int h) {
    (void)path; (void)data; (void)build;
    if (++g_open_asks < 3) return 0;
    g_open_title = title; g_open_w = w; g_open_h = h;
    return 1;
}
void nxhost_companion_arm(void) {}
void nxhost_companion_tick(void) { CHECK(g_open_asks >= 3, "the runtime was ticked before the package was loaded"); g_ticks++; }
void nxhost_companion_present(int shown) { if (!shown) g_present_off++; }
// the touches the runtime was given, each with the number of ticks made before it
enum { MAX_TOUCHES = 512 };
static struct { int x, y, down, ticks_before; } g_touches[MAX_TOUCHES];
static int g_touch_count;
void nxhost_companion_touch(int finger, int x, int y, int down) {
    (void)finger;
    if (g_touch_count < MAX_TOUCHES) g_touches[g_touch_count++] = (typeof(g_touches[0])){x, y, down, g_ticks};
}
void nxhost_companion_battery(int percent, int charging) { (void)percent; (void)charging; }
// What the runtime publishes, by the number of the page poll: one page that stays (PAGE_STAYS), a page that is cleared after its first poll (PAGE_CLEARED),
// or a page, a clear, then a second page that is blue all over (PAGE_CLEARED_THEN_NEW)
enum { PAGE_STAYS, PAGE_CLEARED, PAGE_CLEARED_THEN_NEW };
static int g_script, g_polls, g_published;   // g_published: the page there is (0 none, 1 the first, 2 the second), g_fresh: not copied yet
static int g_fresh;
uint64_t nxhost_companion_frame_size(void) {
    int poll = g_polls++, page = 1;
    if (g_script != PAGE_STAYS && poll >= 1) page = 0;
    if (g_script == PAGE_CLEARED_THEN_NEW && poll >= 3) page = 2;
    if (page != g_published) { g_published = page; g_fresh = page != 0; }
    return page ? (uint64_t)PAGE_W << 32 | PAGE_H : 0;
}
// the first page: a red left half, a green right half, a blue 10x10 square at its top left corner (R, G, B, A bytes)
int nxhost_companion_frame(void *out, size_t bytes, int w, int h, int refresh) {
    if (bytes < (size_t)w * h * 4 || !g_published || !(g_fresh || refresh)) return 0;
    g_fresh = 0; g_frames_given++;
    uint8_t *p = out;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        uint8_t *q = p + ((size_t)y * w + x) * 4;
        int blue = g_published == 2 || (x < 10 && y < 10), left = x < w / 2;
        q[0] = blue ? 0 : left ? 255 : 0; q[1] = blue ? 0 : left ? 0 : 255; q[2] = blue ? 255 : 0; q[3] = 255;
    }
    return 1;
}

static unsigned rgb(const uint8_t *png, int w, int x, int y) { const uint8_t *q = png + ((size_t)y * w + x) * 4; return (unsigned)q[0] << 16 | q[1] << 8 | q[2]; }

// The panel after a run of the script, as its PNG (the caller frees it)
static uint8_t *run_script(int script, const char *png_path, int *shown) {
    char spec[300]; snprintf(spec, sizeof spec, "%dx%d,270,%s", PANEL_W, PANEL_H, png_path);
    setenv("NX_COMPANION_PANEL_TEST", spec, 1);
    g_script = script; g_open_asks = g_ticks = g_present_off = g_frames_given = g_polls = g_published = g_fresh = 0;
    *shown = companion_panel_run("package", TICKS);
    int w, h, n;
    uint8_t *png = stbi_load(png_path, &w, &h, &n, 4);
    CHECK(png && w == PANEL_W && h == PANEL_H, "the panel's PNG: %dx%d", png ? w : 0, png ? h : 0);
    return png;
}

// The lease, the page and the panel: the upright page's point (u, v) is on the panel at (PANEL_W - 1 - v, u) for Right Side Up
static void test_run(const char *png_path) {
    int shown;
    uint8_t *png = run_script(PAGE_STAYS, png_path, &shown);
    CHECK(shown == 1, "frames shown: %d, wanted 1", shown);
    CHECK(g_open_w == PAGE_W && g_open_h == PAGE_H, "the package was opened for a %dx%d panel, wanted the upright %dx%d", g_open_w, g_open_h, PAGE_W, PAGE_H);
    CHECK(g_open_title == strtoull(DM_GAME_ID, NULL, 16), "the package was opened for title %016llx, wanted " DM_GAME_ID, (unsigned long long)g_open_title);
    CHECK(g_ticks == TICKS, "ticks: %d, wanted %d", g_ticks, TICKS);
    CHECK(g_present_off == 1, "the runtime was told %d times that the page is not shown, wanted 1", g_present_off);
    if (!png) return;
    int w = PANEL_W;
    CHECK(rgb(png, w, PANEL_W - 1 - 5, 5) == 0x0000ff, "the page's top left corner (blue) at panel %d,5: %06x", PANEL_W - 1 - 5, rgb(png, w, PANEL_W - 1 - 5, 5));
    CHECK(rgb(png, w, PANEL_W - 1 - 500, 300) == 0xff0000, "the page's left half (red) at panel %d,300: %06x", PANEL_W - 1 - 500, rgb(png, w, PANEL_W - 1 - 500, 300));
    CHECK(rgb(png, w, PANEL_W - 1 - 500, 900) == 0x00ff00, "the page's right half (green) at panel %d,900: %06x", PANEL_W - 1 - 500, rgb(png, w, PANEL_W - 1 - 500, 900));
    stbi_image_free(png);
}

// A page the runtime clears leaves the panel black, not the old page; a page published after the clear is drawn
static void test_clear(const char *png_path) {
    int shown;
    uint8_t *png = run_script(PAGE_CLEARED, png_path, &shown);
    CHECK(shown == 2, "a page and its clear: %d changes of the panel, wanted 2", shown);
    if (png) {
        CHECK(rgb(png, PANEL_W, PANEL_W - 1 - 500, 300) == 0 && rgb(png, PANEL_W, PANEL_W - 1 - 500, 900) == 0 && rgb(png, PANEL_W, PANEL_W - 1 - 5, 5) == 0,
              "the cleared page is still on the panel: %06x, %06x", rgb(png, PANEL_W, PANEL_W - 1 - 500, 300), rgb(png, PANEL_W, PANEL_W - 1 - 500, 900));
        stbi_image_free(png);
    }
    png = run_script(PAGE_CLEARED_THEN_NEW, png_path, &shown);
    CHECK(shown == 3, "a page, its clear and a new page: %d changes of the panel, wanted 3", shown);
    if (png) {
        CHECK(rgb(png, PANEL_W, PANEL_W - 1 - 500, 300) == 0x0000ff && rgb(png, PANEL_W, PANEL_W - 1 - 500, 900) == 0x0000ff,
              "the page published after the clear (blue) is not on the panel: %06x, %06x", rgb(png, PANEL_W, PANEL_W - 1 - 500, 300), rgb(png, PANEL_W, PANEL_W - 1 - 500, 900));
        stbi_image_free(png);
    }
}

// Two taps and a press that wait when the worker comes to them (its last tick took long): each press and each release reaches the runtime before a tick of
// its own (the runtime reads the finger once a tick and takes a tap from two readings), in order,
// at the page's pixel the panel shows where the finger was (Right Side Up: the panel's top left corner is the page's bottom left)
static void test_touch(const char *png_path) {
    const struct dsl_touch_point changes[] = {{true, 0.0f, 0.0f}, {false, 0.0f, 0.0f}, {true, 0.5f, 0.25f}, {false, 0.5f, 0.25f}, {true, 1.0f, 1.0f}};
    for (int i = 0; i < 5; i++) companion_panel_on_touch(&changes[i], NULL);
    g_touch_count = 0;
    int shown;
    stbi_image_free(run_script(PAGE_STAYS, png_path, &shown));
    const struct { int x, y, down, ticks_before; } want[] = {{0, PAGE_H - 1, 1, 0}, {0, PAGE_H - 1, 0, 1}, {PAGE_W / 4, PAGE_H / 2, 1, 2}, {PAGE_W / 4, PAGE_H / 2, 0, 3}, {PAGE_W - 1, 0, 1, 4}};
    CHECK(g_touch_count == 5, "touches given to the runtime: %d, wanted 5", g_touch_count);
    for (int i = 0; i < 5 && i < g_touch_count; i++)
        CHECK(g_touches[i].x == want[i].x && g_touches[i].y == want[i].y && g_touches[i].down == want[i].down && g_touches[i].ticks_before == want[i].ticks_before,
              "touch %d: %s at %d,%d after %d ticks, wanted %s at %d,%d after %d", i, g_touches[i].down ? "down" : "up", g_touches[i].x, g_touches[i].y,
              g_touches[i].ticks_before, want[i].down ? "down" : "up", want[i].x, want[i].y, want[i].ticks_before);
}

// A drag of 62 positions, its lift and a tap, all waiting when the worker comes to them: the drag's press and its last position reach the runtime, then
// its release, then the tap's press and the tap's release, each before a tick of its own. (All 65 changes once waited in a queue of 64, where the tap's
// release took the place of its press.)
static void test_drag_then_tap(const char *png_path) {
    enum { DRAG = 62 };
    for (int i = 0; i < DRAG; i++) companion_panel_on_touch(&(struct dsl_touch_point){true, 0.25f, i / (float)(DRAG - 1)}, NULL);
    companion_panel_on_touch(&(struct dsl_touch_point){false, 0.25f, 1.0f}, NULL);
    companion_panel_on_touch(&(struct dsl_touch_point){true, 0.5f, 0.5f}, NULL);
    companion_panel_on_touch(&(struct dsl_touch_point){false, 0.5f, 0.5f}, NULL);
    g_touch_count = 0;
    int shown;
    stbi_image_free(run_script(PAGE_STAYS, png_path, &shown));
    const int drag_y = PAGE_H - PAGE_H / 4;   // the device's x 0.25 is the page's y 0.75 on a Right Side Up panel
    const struct { int x, y, down, ticks_before; } want[] = {{0, drag_y, 1, 0}, {PAGE_W - 1, drag_y, 1, 0}, {PAGE_W - 1, drag_y, 0, 1},
                                                              {PAGE_W / 2, PAGE_H / 2, 1, 2}, {PAGE_W / 2, PAGE_H / 2, 0, 3}};
    CHECK(g_touch_count == 5, "a drag and a tap: %d touches given to the runtime, wanted 5", g_touch_count);
    for (int i = 0; i < 5 && i < g_touch_count; i++)
        CHECK(g_touches[i].x == want[i].x && g_touches[i].y == want[i].y && g_touches[i].down == want[i].down && g_touches[i].ticks_before == want[i].ticks_before,
              "a drag and a tap, touch %d: %s at %d,%d after %d ticks, wanted %s at %d,%d after %d", i, g_touches[i].down ? "down" : "up", g_touches[i].x,
              g_touches[i].y, g_touches[i].ticks_before, want[i].down ? "down" : "up", want[i].x, want[i].y, want[i].ticks_before);
}

// More taps than can wait: the runtime gets whole taps only, a press and then its release, never a release without its press or two presses in a row
static void test_too_many_taps(const char *png_path) {
    enum { TAPS = 200, RUN_TICKS = 2 * TAPS };
    for (int i = 0; i < TAPS; i++) {
        companion_panel_on_touch(&(struct dsl_touch_point){true, 0.5f, 0.5f}, NULL);
        companion_panel_on_touch(&(struct dsl_touch_point){false, 0.5f, 0.5f}, NULL);
    }
    g_touch_count = 0;
    char spec[300]; snprintf(spec, sizeof spec, "%dx%d,270,%s", PANEL_W, PANEL_H, png_path);
    setenv("NX_COMPANION_PANEL_TEST", spec, 1);
    g_script = PAGE_STAYS; g_open_asks = g_ticks = g_present_off = g_frames_given = g_polls = g_published = g_fresh = 0;
    companion_panel_run("package", RUN_TICKS);
    CHECK(g_touch_count >= 100 && g_touch_count < 2 * TAPS && g_touch_count % 2 == 0, "200 taps waiting: %d touches given to the runtime, wanted an even number from 100 to 398", g_touch_count);
    for (int i = 0; i < g_touch_count; i++)
        CHECK(g_touches[i].down == (i % 2 == 0), "200 taps waiting, touch %d is %s", i, g_touches[i].down ? "a press after a press" : "a release after a release");
}

// The touchscreen going away with every slot taken: its thread lifts the finger although it is up already, and that release must not be kept (there is
// no slot for it). 63 taps and 22 drags of a press, a position and a release are 192 changes, every slot; the runtime gets them all and nothing more
static void test_disconnect_full(const char *png_path) {
    enum { TAPS = 63, DRAGS = 22, CHANGES = 2 * TAPS + 3 * DRAGS, GIVEN = 2 * TAPS + 3 * DRAGS, RUN_TICKS = 2 * (TAPS + DRAGS) };
    const struct dsl_touch_point down = {true, 0.5f, 0.5f}, moved = {true, 0.5f, 0.75f}, up = {false, 0.5f, 0.75f};
    for (int i = 0; i < TAPS; i++) { companion_panel_on_touch(&down, NULL); companion_panel_on_touch(&up, NULL); }
    for (int i = 0; i < DRAGS; i++) { companion_panel_on_touch(&down, NULL); companion_panel_on_touch(&moved, NULL); companion_panel_on_touch(&up, NULL); }
    for (int i = 0; i < 3; i++) companion_panel_on_touch(&(struct dsl_touch_point){0}, NULL);   // the device is gone: a lifted finger, again and again
    g_touch_count = 0;
    char spec[300]; snprintf(spec, sizeof spec, "%dx%d,270,%s", PANEL_W, PANEL_H, png_path);
    setenv("NX_COMPANION_PANEL_TEST", spec, 1);
    g_script = PAGE_STAYS; g_open_asks = g_ticks = g_present_off = g_frames_given = g_polls = g_published = g_fresh = 0;
    companion_panel_run("package", RUN_TICKS + 4);
    CHECK(CHANGES == 192, "the test's changes are %d, not the queue's 192 slots", CHANGES);
    CHECK(g_touch_count == GIVEN, "a full queue and a disconnect: %d touches given to the runtime, wanted %d", g_touch_count, GIVEN);
    int ups = 0, bad = 0;
    for (int i = 0, was_down = 0; i < g_touch_count; was_down = g_touches[i++].down)
        if (!g_touches[i].down) { ups++; if (!was_down) bad++; }
    CHECK(ups == TAPS + DRAGS && bad == 0, "a full queue and a disconnect: %d releases (%d of a finger that was up), wanted %d and 0", ups, bad, TAPS + DRAGS);
}

// The touchscreen going away while the finger is down: the thread's lifted finger is the touch's one release, and a second one changes nothing
static void test_disconnect_held(const char *png_path) {
    companion_panel_on_touch(&(struct dsl_touch_point){true, 0.5f, 0.5f}, NULL);
    companion_panel_on_touch(&(struct dsl_touch_point){0}, NULL);
    companion_panel_on_touch(&(struct dsl_touch_point){0}, NULL);
    g_touch_count = 0;
    int shown;
    stbi_image_free(run_script(PAGE_STAYS, png_path, &shown));
    CHECK(g_touch_count == 2 && g_touches[0].down && !g_touches[1].down, "a disconnect with the finger down: %d touches given to the runtime, wanted a press and one release", g_touch_count);
}

// A page of another shape: fitted to the picture's width or height, centred, black around it
static void test_fit(void) {
    int w = 100, h = 100, pw = 300, ph = 200;
    uint8_t *page = malloc((size_t)w * h * 4); uint32_t *pic = malloc((size_t)pw * ph * 4);
    for (int i = 0; i < w * h; i++) { page[i * 4] = 10; page[i * 4 + 1] = 20; page[i * 4 + 2] = 30; page[i * 4 + 3] = 255; }
    companion_panel_fit(page, w, h, pic, pw, ph);
    CHECK(pic[0] == 0 && pic[pw - 1] == 0 && pic[49] == 0 && pic[250] == 0, "the bars beside a square page are not black");
    CHECK(pic[100 * pw + 150] == 0xff0a141eu, "the page's middle: %08x, wanted ff0a141e (XRGB of 10, 20, 30)", pic[100 * pw + 150]);
    CHECK(pic[50] == 0xff0a141eu && pic[(ph - 1) * pw + 249] == 0xff0a141eu, "the page does not fill the picture's height from x 50 to 249");
    free(page); free(pic);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: companion_panel_test <png path>\n"); return 2; }
    test_fit();
    test_run(argv[1]);
    test_clear(argv[1]);
    test_drag_then_tap(argv[1]);
    test_disconnect_full(argv[1]);
    test_disconnect_held(argv[1]);
    test_too_many_taps(argv[1]);
    test_touch(argv[1]);   // (last: it leaves the finger down)
    if (failures) { fprintf(stderr, "%d failed\n", failures); return 1; }
    printf("companion_panel: ok\n");
    return 0;
}
