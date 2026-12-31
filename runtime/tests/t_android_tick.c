// Unit test (vka_tick.h): the panel's 60 Hz vsyncs reckoned from shown frames, which panels have none to give, and the line in front of the screen
#include "vulkan/vka_tick.h"
#include <stdio.h>
#include <stdlib.h>
static int g_bad;
#define CHECK(c, ...) do { int ok_ = !!(c); g_bad += !ok_; printf("  %s ", ok_ ? "✓" : "✗"); printf(__VA_ARGS__); printf("\n"); } while (0)
// 60 s on a panel that says it runs at says Hz and runs at hz, a frame shown every hold refreshes, told 80 ms later with 50 us of noise: the frames a game makes that waits for a vsync each
static double paced(double says, double hz, int hold, int *known) {
    vka_tick t = {0}; uint64_t last = 0; int64_t base = 5000000000, now = base; long frames = 0, told = 0;
    for (int64_t end = base + 60000000000; now < end; frames++) {
        for (;; told++) {
            int64_t shown = base + (int64_t)((double)(told * hold) * 1e9 / hz); if (shown + 80000000 > now) break;
            vka_tick_shown(&t, shown + rand() % 100000 - 50000, 1000 / says);
        }
        now = vka_tick_known(&t) ? vka_tick_next(&t, &last, 1, now + 3000000) : now + 16666667;   // the game needs 3 ms; its own clock until the vsyncs are known
    }
    *known = vka_tick_known(&t); return (double)frames / 60;
}
// Frame generation, one generated image a game frame: a 30 fps game on the host's clock, two images a frame for a 59.75 Hz panel whose swapchain takes four; a game
// frame starts when the present thread has taken the one before. The wait of the game's own
// images past the time they are meant for, on average over the last of three minutes; *left: the generated images left out in all
static double generated(int drop, int *left) {
    vka_line l = {0}; double hz = 1000 / 59.752, shown[4] = {0}, late = 0, clock = 8, taken = 0; int n = 0, frames = 0, skip = 0; *left = 0;
    for (int f = 0; f < 5400; f++) {
        double game = fmax(clock, taken), now = game, due = 0; clock = game + 2 * VKT_MS;
        for (int i = skip; i < 2; i++, n++) {
            now = fmax(now, shown[n % 4]);   // the image four back has left the screen's line
            due = i == skip ? now + VKT_MS : due + VKT_MS;
            shown[n % 4] = fmax(ceil((due - VKT_MS / 2) / hz) * hz, shown[(n + 3) % 4] + hz);
        }
        taken = now;
        double over = shown[(n - 1) % 4] - due;
        skip = drop && vka_gen_line_add(&l, over); *left += skip;
        if (f >= 3600) { late += shown[(n - 1) % 4] - game; frames++; }
    }
    return late / frames;
}
int main(void) {
    int on; double f;
    f = paced(60, 59.752, 1, &on); CHECK(on && fabs(f - 59.752) < 0.05, "a panel that says 60 and runs at 59.75 Hz (AYN Thor): %.2f fps", f);
    f = paced(60, 59.752, 2, &on); CHECK(on && fabs(f - 59.752) < 0.05, "the same with a frame every second refresh: %.2f vsyncs a second", f);
    f = paced(60, 60.24, 1, &on); CHECK(on && fabs(f - 60.24) < 0.05, "60.24 Hz: %.2f fps", f);
    f = paced(120, 119.6, 2, &on); CHECK(on && fabs(f - 59.8) < 0.05, "119.6 Hz: every second refresh, %.2f fps", f);
    f = paced(120, 119.6, 3, &on); CHECK(on && fabs(f - 59.8) < 0.05, "119.6 Hz, a frame every third refresh: %.2f vsyncs a second", f);
    const double other[] = {50, 72, 90, 144, 165};
    for (int i = 0; i < 5; i++) { paced(other[i], other[i], 1, &on); CHECK(!on, "%.0f Hz: no 60 Hz vsyncs, the game keeps its clock", other[i]); }
    vka_tick t = {0}; int64_t p = 16736000, ns = p; for (int i = 0; i < 100; i++, ns += p) vka_tick_shown(&t, ns, VKT_MS);
    uint64_t last = vka_tick_count(&t, ns); int64_t at = vka_tick_next(&t, &last, 1, ns + 100000);
    CHECK(llabs(at - ns - p) < 100000, "in time: the next vsync, %.2f ms away", (double)(at - ns) / 1e6);
    at = vka_tick_next(&t, &last, 1, ns + 5 * p / 2); CHECK(at == ns + 5 * p / 2, "a vsync late: goes on at once");
    at = vka_tick_next(&t, &last, 2, ns + 5 * p / 2); CHECK(llabs(at - ns - 4 * p) < 200000, "two vsyncs a frame: %.2f ms after that", (double)(at - ns - 5 * p / 2) / 1e6);
    last += 1000; at = vka_tick_next(&t, &last, 1, ns + 4 * p); CHECK(at - ns - 4 * p <= p + 100000, "a count far ahead never holds the game");
    vka_tick_shown(&t, ns + 600 * 60 * p, VKT_MS); CHECK(vka_tick_known(&t) && fabs(t.ms - 16.736) < 0.01, "ten minutes away: still known, %.3f ms", t.ms);
    // A screen that takes one frame a vsync, a GPU that needs 5 ms a frame but 60 ms for one in the middle: the frames waiting before, after and once the line is short again
    vka_line l = {0}; double most = 0, end = 0; int skips = 0; double ready = 0, taken = 0; int64_t tick = 0;
    for (int f = 0; f < 3000; f++, tick++) {
        double sub = tick * VKT_MS; ready = fmax(sub, ready) + (f == 500 ? 60 : 5); taken = fmax(ceil(ready / VKT_MS) * VKT_MS, taken + VKT_MS); end = taken - ready; most = fmax(most, end);
        if (vka_line_add(&l, end)) { skips++; tick++; }
    }
    CHECK(most > 2 * VKT_MS && end < VKT_MS + 3 && skips >= 1 && skips <= 4, "one slow frame left %.0f ms of waiting, %d vsyncs sat out, %.0f ms at the end", most, skips, end);
    l = (vka_line){0}; skips = 0; for (int f = 0; f < 3000; f++) skips += vka_line_add(&l, f % 200 ? 45 : 2);
    CHECK(!skips, "a stutter every 200 frames uses the line: it stays");
    int none, some; double with0 = generated(0, &none), with1 = generated(1, &some);
    CHECK(with0 - with1 > VKT_MS && some > 0 && some < 90, "frame generation: a game image is on screen %.0f ms after the game's frame, %.0f without the rule; %d of 5400 generated images left out", with1, with0, some);
    l = (vka_line){0}; skips = 0; for (int f = 0; f < 3000; f++) skips += vka_gen_line_add(&l, f % 40 ? 45 : 2);
    CHECK(!skips, "frame generation: images that wait only between stutters all stay");
    printf("== %d failed ==\n", g_bad); return g_bad != 0;
}
