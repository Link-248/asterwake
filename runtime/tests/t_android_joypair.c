// Two separate Joy-Con as one player in the Android host (runtime/input/input_android.c), on the Mac: what the launcher's calls (GameActivity, JoyCons.java) become for the host.
// The NDK headers are stand-ins (android_stub), the host's side is recorded here; how the game sees a pair is t_hid.c's t_joy_pair
#define CLOCK_BOOTTIME CLOCK_MONOTONIC
#include "input/input_android.c"
#include "shell/launcher.c"
#include "shell/dialogs.c"
#include "input/input_map.c"

static int checks, fails;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

static uint64_t pad_b[DM_PLAYERS]; static uint32_t players, pairs; static int left_n[DM_PLAYERS], right_n[DM_PLAYERS], cleared[DM_PLAYERS]; static _Atomic uint64_t t_now = 1000000000ull;
static float left_rate[DM_PLAYERS], right_rate[DM_PLAYERS];
uint64_t now_ns(void) { return t_now += 5000000; }
void dm_pad_set_player(int p, uint64_t b, int32_t lx, int32_t ly, int32_t rx, int32_t ry) { (void)lx; (void)ly; (void)rx; (void)ry; pad_b[p] = b; }
void dm_pad_players(uint32_t m) { players = m; }
void dm_pad_pairs(uint32_t m) { pairs = m; }
uint32_t dm_pad_usable(void) { return 0xff; }
void dm_pad_usable_callback(void (*f)(void)) { (void)f; }
void dm_pad_assign_callback(void (*f)(int, int, int)) { (void)f; }
void dm_motion_clear(int p) { cleared[p]++; }
void dm_motion_set(int p, const float a[3], const float w[3]) { (void)a; left_rate[p] = w[0]; left_n[p]++; }
void dm_motion_set_right(int p, const float a[3], const float w[3]) { (void)a; right_rate[p] = w[0]; right_n[p]++; }

static void resting_pads(int pair, int pad) {
    const float flat[] = {0, 0, 9.80665f};
    nxhost_input_motion_side(pair, 0, flat, (float[]){0.04f, 0, 0});
    nxhost_input_motion_side(pair, 1, flat, (float[]){0.02f, 0, 0});
    nxhost_input_motion(pad, flat, (float[]){-0.03f, 0, 0});
}

static _Atomic float shown[2 * DM_PLAYERS];
static void vibrate(void *ctx, int player, float intensity, float sharpness) { (void)ctx; (void)sharpness; atomic_store(&shown[player], intensity); }
static int settles(int i, int on) { for (int k = 0; k < 400; k++) { if ((atomic_load(&shown[i]) > 0) == on) return 1; usleep(5000); } return 0; }
static void motors(int p, float left, float right) {
    dm_haptic_state s = {.player = p, .motor = {{left, 160, left, 320}, {right, 160, right, 320}}}; rumble_sink(s);
}

// The host's side of nxhost_lifecycle: what is suspended, and a game that answers the exit request
static _Atomic int guest_susp, audio_susp, routes, slow_audio;   // set on the host's own thread
static int exit_section, exit_asked, ran_in_exit, silent_in_exit;
void dm_guest_suspend(int on) { guest_susp = on; }
void dm_audio_suspend(int on) {
    if (atomic_load(&slow_audio)) usleep(500000);
    audio_susp = on;
}
void dm_audio_reset(void) {
    if (atomic_load(&slow_audio)) usleep(500000);
    routes++;
}
static _Atomic int gpu_ms;   // how long the graphics take to drain
void dm_gfx_suspend(int on) { if (on) usleep(1000 * atomic_load(&gpu_ms)); }
void crash_watch_hold(int on) { (void)on; }
static int focus[64], nfocus;
void dm_focus_set(int f) { if (nfocus < 64) focus[nfocus++] = f; }
void guest_clock_freeze_for(int why, int on) { (void)why; (void)on; }
void vka_pso_clean_exit(void) {} void vka_sup_report(void) {} void vka_atlas_report(void) {}
void dm_input_set(uint64_t b, int32_t lx, int32_t ly, int32_t rx, int32_t ry) { (void)b; (void)lx; (void)ly; (void)rx; (void)ry; }
void dm_touch_set(const dm_touch *t, int n) { (void)t; (void)n; } void dm_touch_tapped(void) {}
int dm_exit_section(void) { return exit_section; }
int dm_exit_request(int ms) { (void)ms; exit_asked++; ran_in_exit = !guest_susp; silent_in_exit = audio_susp; exit_section = 0; return 1; }

static void wait_lifecycle(void) {
    pthread_mutex_lock(&g_lc_mu);
    while (g_lc_done != g_lc_sent) pthread_cond_wait(&g_lc_cv, &g_lc_mu);
    pthread_mutex_unlock(&g_lc_mu);
}

// Model a sensor service that has not finished disconnecting when Android resumes the activity.
static _Atomic int sessions, disables, gone, polls;
static const ASensor *fake_acc(void) { return (const ASensor *)1; }
ALooper *ALooper_prepare(int mode) { return (ALooper *)1; }
int ALooper_pollOnce(int ms, int *f, int *events, void **data) { polls++; usleep(1000); return 0; }
void ALooper_wake(ALooper *lp) {}
ASensorManager *ASensorManager_getInstanceForPackage(const char *package) { return (ASensorManager *)1; }
const ASensor *ASensorManager_getDefaultSensor(ASensorManager *m, int type) { return type == ASENSOR_TYPE_ACCELEROMETER ? fake_acc() : NULL; }
ASensorEventQueue *ASensorManager_createEventQueue(ASensorManager *m, ALooper *lp, int id, void *fn, void *ctx) {
    if (sessions != gone) abort();   // old listener must have gone before a new one starts
    sessions++;
    return (ASensorEventQueue *)1;
}
int ASensorEventQueue_registerSensor(ASensorEventQueue *q, const ASensor *s, int p, long long lag) { return 0; }
int ASensorEventQueue_disableSensor(ASensorEventQueue *q, const ASensor *s) { if (!disables++) usleep(600000); return 0; }
int ASensorManager_destroyEventQueue(ASensorManager *m, ASensorEventQueue *q) { gone++; return 0; }
ssize_t ASensorEventQueue_getEvents(ASensorEventQueue *q, ASensorEvent *e, size_t n) { return 0; }
void dm_motion_set_switch_at(int player, const float a[3], const float r[3], uint64_t t) {}
static int reached(_Atomic int *p, int want) {
    for (int i = 0; i < 400; i++) { if (atomic_load(p) >= want) return 1; usleep(5000); }
    return 0;
}
static void slow_sensor(void) {
    CHECK(nxhost_motion_start() && reached(&polls, 1), "sensor starts");
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    nxhost_motion_stop();
    CHECK(reached(&disables, 1), "sensor shutdown started");
    CHECK(nxhost_motion_start(), "resume accepted during shutdown");
    clock_gettime(CLOCK_MONOTONIC, &b);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    CHECK(ms < 400, "pause and resume do not join the sensor thread");
    CHECK(reached(&sessions, 2), "motion resumed after teardown");
    nxhost_motion_stop(); nxhost_motion_stop();
    CHECK(reached(&gone, 2) && disables == 2, "no extra teardown or live listener");
}

#include <assert.h>

static void join_start_case(void) {
    ctrl_arg arg = {.min=1, .max=2};
    pad_join_start(&g_join, &arg, g_slots.owner, 3);
    g_joining = 1;
}
static void join(int d) {
    assert(nxhost_input_key(d, AK_BUTTON_L1, true));
    assert(nxhost_input_key(d, AK_BUTTON_R1, true));
}
static void join_and_play(void) {
    g_slots = (pad_slots){0};
    memset(g_pad, 0, sizeof g_pad);
    memset(g_known, 0, sizeof g_known);
    g_held = 0;
    g_map_on = 1;
    char buf[2048]; int shown = 1;
    for (int i=0; i<2; i++) { g_slots.owner[i] = owner(i); known_set(i, "pad", i); g_pad[i].map = &g_map; }
    g_labelled[1] = 1;
    for (int mode=0; mode<4; mode++) {
        g_labelled[0] = mode == 3 ? 0 : mode;
        nxin_map_parse(&g_map, mode == 3 ? "BUTTON_A=NONE,BUTTON_B=NONE,BUTTON_X=A,BUTTON_Y=B" : "", NULL, 0);
        int ok = mode == 3 ? AK_BUTTON_X : mode ? AK_BUTTON_A : AK_BUTTON_B;
        int cancel = mode == 3 ? AK_BUTTON_Y : mode ? AK_BUTTON_B : AK_BUTTON_A;
        join_start_case(); join(0); join(1);
        nxhost_ctrl_state(buf, sizeof buf);
        shown &= !!(strstr(buf, mode == 3 ? "\tX\tY\n" : mode ? "\tA\tB\n" : "\tB\tA\n"));
        shown &= !!(strstr(buf, mode == 3 ? "2\t1\tpad\t-\t\tX\t\n" : "2\t1\tpad\t-\t\tA\t\n"));
        assert(nxhost_input_key(1, mode == 3 ? AK_BUTTON_Y : AK_BUTTON_B, true) && !g_join.done);
        assert(nxhost_input_key(0, ok, true) && g_join.done == 1 && !g_pad[0].keys);
        join_start_case(); join(0);
        assert(nxhost_input_key(0, cancel, true) && g_join.done == -1);
        g_joining = 0;
        assert(nxhost_input_key(0, ok, true) && g_pad[0].keys == DM_BTN_A);
        nxhost_input_key(0, ok, false);
        assert(nxhost_input_key(0, cancel, true) && g_pad[0].keys == DM_BTN_B);
        nxhost_input_key(0, cancel, false);
    }
    nxin_map_parse(&g_map, "", NULL, 0);
    join_start_case(); join(1); join(0);
    nxhost_ctrl_state(buf, sizeof buf);
    shown &= !!strstr(buf, "1\t1\tpad\t-\t\tA\tB\n2\t0\tpad\t-\t\tB\t\n");
    nxin_map_parse(&g_map, "BUTTON_A=NONE,BUTTON_B=NONE", NULL, 0);
    join_start_case(); join(0);
    nxhost_ctrl_state(buf, sizeof buf);
    shown &= !!strstr(buf, "1\t0\tpad\t-\t\t\t\n");
    join_start_case(); nxhost_ctrl_button(1); assert(!g_join.done);
    nxhost_ctrl_button(2); assert(g_join.player[0] == HANDHELD);
    nxhost_ctrl_button(1); assert(g_join.done == 1);
    join_start_case(); nxhost_ctrl_button(0); assert(g_join.done == -1);
    g_joining = 0;
    assert(shown);
}

int main(void) {
    slow_sensor();
    enum { LEAD = 7, OTHER = 9 };
    // The first Joy-Con is player 1, another controller player 2; the second Joy-Con joins the first
    CHECK(nxhost_input_device_added(LEAD, "Joy-Con (L/R)", 0) == 0 && nxhost_input_device_added(OTHER, "Pad", 0) == 1, "two players");
    CHECK(players == 3 && pairs == 0, "no pair yet");
    nxhost_input_key(LEAD, AK_BUTTON_L1, true); CHECK(pad_b[0] == DM_BTN_L, "one Joy-Con's button");
    nxhost_input_device_pair(LEAD, true);
    CHECK(players == 3 && pairs == 1, "player 1 is a pair, player 2 stays one controller"); CHECK(pad_b[0] == 0, "held buttons are let go when the second half joins");
    // Buttons of both halves arrive under one id
    nxhost_input_key(LEAD, AK_DPAD_LEFT, true); nxhost_input_key(LEAD, AK_BUTTON_R2, true); CHECK(pad_b[0] == (DM_BTN_LEFT | DM_BTN_ZR), "both halves' buttons together");
    CHECK(pad_b[1] == 0, "and none for player 2");
    // Motion: each half's sensor to its own hand
    const float acc[3] = {0, 0, 1}, gyro[3] = {0.5f, 0, 0};
    nxhost_input_motion_side(LEAD, 0, acc, gyro); CHECK(left_n[0] == 1 && right_n[0] == 0, "left half's motion");
    nxhost_input_motion_side(LEAD, 1, acc, gyro); CHECK(left_n[0] == 1 && right_n[0] == 1, "right half's motion");
    nxhost_input_motion(OTHER, acc, gyro); CHECK(left_n[1] == 1 && right_n[1] == 0, "another controller's motion is unchanged");
    // Each gyro has a different bias. Swapping players must not turn a stationary controller into a moving one.
    for (int i = 0; i < 50; i++) resting_pads(LEAD, OTHER);
    CHECK(left_rate[0] == 0 && right_rate[0] == 0 && left_rate[1] == 0, "all three gyros calibrated at rest");
    int c0 = cleared[0], c1 = cleared[1];
    nxhost_input_key(OTHER, AK_BUTTON_L1, true);
    CHECK(nxhost_input_device_first(LEAD, "Joy-Con (L/R)") == 0 && cleared[0] == c0 && pad_b[0] && pad_b[1], "selecting the current player changes nothing");
    CHECK(nxhost_input_device_first(OTHER, "Pad") == 0 && pairs == 2, "the pair moves to player 2 with its device");
    CHECK(!pad_b[0] && !pad_b[1], "the launcher's player change releases held buttons");
    CHECK(cleared[0] > c0 && cleared[1] > c1, "both players discard the previous device's motion");
    resting_pads(LEAD, OTHER);
    CHECK(left_rate[0] == 0 && left_rate[1] == 0 && right_n[1] == 1 && right_rate[1] == 0, "calibration follows both devices immediately");
    for (int i = 0; i < 50; i++) resting_pads(LEAD, OTHER);
    CHECK(left_rate[0] == 0 && left_rate[1] == 0, "no persistent drift between opposite rest offsets");
    CHECK(nxhost_input_device_first(LEAD, "Joy-Con (L/R)") == 0 && pairs == 1, "and back");
    // A mapping of player 2's own, which player 1 does not get; it goes with the controller, and a new device under a used entry has none
    nxhost_input_device_map(OTHER, "BUTTON_L1=ZR,nonsense");
    nxhost_input_key(OTHER, AK_BUTTON_L1, true); nxhost_input_key(LEAD, AK_BUTTON_L1, true); CHECK(pad_b[1] == DM_BTN_ZR && pad_b[0] == DM_BTN_L, "one controller's own mapping");
    nxhost_input_key(OTHER, AK_BUTTON_L1, false); nxhost_input_key(LEAD, AK_BUTTON_L1, false); CHECK(pad_b[1] == 0, "its release too");
    nxhost_input_device_first(OTHER, "Pad"); nxhost_input_key(OTHER, AK_BUTTON_L1, true); nxhost_input_key(LEAD, AK_BUTTON_L1, true); CHECK(pad_b[0] == DM_BTN_ZR && pad_b[1] == DM_BTN_L, "it follows the controller to player 1");
    nxhost_input_key(OTHER, AK_BUTTON_L1, false); nxhost_input_key(LEAD, AK_BUTTON_L1, false); nxhost_input_device_first(LEAD, "Joy-Con (L/R)");
    nxhost_input_device_map(OTHER, ""); nxhost_input_key(OTHER, AK_BUTTON_L1, true); CHECK(pad_b[1] == DM_BTN_L, "taken back"); nxhost_input_key(OTHER, AK_BUTTON_L1, false);
    // The launcher lays the on-screen controls out before the game's settings are set: DM_TOUCH_ROLL still counts
    nxhost_touch_control c[32]; int n = nxhost_touch_controls(c, 32), y = -1, bb = -1; uint64_t on[32];
    for (int i = 0; i < n; i++) { if (c[i].buttons == DM_BTN_Y) y = i; if (c[i].buttons == DM_BTN_B) bb = i; }
    nxhost_touch_controls_enable(true); setenv("DM_TOUCH_ROLL", "1", 1);
    nxhost_input_touch(AM_DOWN, 1, c[y].x, c[y].y); nxhost_input_touch(AM_MOVE, 1, c[bb].x, c[bb].y); nxhost_touch_controls_state(on, 32, NULL);
    CHECK(on[y] && on[bb], "one finger holds two buttons, set after the layout"); nxhost_input_touch(AM_UP, 1, c[bb].x, c[bb].y); unsetenv("DM_TOUCH_ROLL");
    // Rumble: one vibrator plays both motors, two play one each
    nxhost_rumble_callback(vibrate, NULL);
    motors(0, 0, 1); CHECK(settles(0, 1), "one vibrator: the right motor is felt on it"); CHECK(!settles(DM_PLAYERS, 1), "and nothing goes to the right half");
    nxhost_rumble_route(DM_PLAYERS, true);
    motors(0, 0, 1); CHECK(settles(DM_PLAYERS, 1) && settles(0, 0), "two vibrators: the right motor on the right one alone");
    motors(0, 1, 0); CHECK(settles(0, 1) && settles(DM_PLAYERS, 0), "the left motor on the left one alone");
    motors(1, 0, 1); CHECK(settles(1, 1) && !settles(DM_PLAYERS + 1, 1), "player 2's controller plays both motors as before");
    // One half leaves, then the other
    int before = cleared[0];
    nxhost_input_device_pair(LEAD, false); CHECK(players == 3 && pairs == 0 && pad_b[0] == 0 && cleared[0] > before, "one half left: still player 1, nothing held, motion starts again");
    nxhost_input_device_removed(LEAD); CHECK(players == 2 && pairs == 0, "the last half left");
    // Android lists the same controller again before the old id disappears. The player choice moves the fresh id to player 2.
    t_now += 4000000000ull;
    CHECK(nxhost_input_device_added(10, "Pad", 0) == 0, "new id on the vacant first player");
    CHECK(nxhost_input_device_first(OTHER, "Pad") == 0 && nxhost_input_device_player(10) == 1, "old id selected first");
    nxhost_input_device_removed(OTHER);
    CHECK(nxhost_input_device_player(10) == 0, "recent reconnect takes its player back after a swap");
    // Swiped out of Recents: a game in an exit request section runs until it has finished, without sound, and is then suspended again; any other stays suspended
    nxhost_lifecycle(1); wait_lifecycle(); CHECK(guest_susp && audio_susp, "in the background");
    exit_asked = 0; exit_section = 0; nxhost_lifecycle(7); CHECK(!exit_asked && guest_susp, "outside a section: not run again");
    exit_section = 1; nxhost_lifecycle(7); CHECK(exit_asked == 1 && ran_in_exit && silent_in_exit, "inside: the game runs, silent, while it is asked");
    CHECK(guest_susp && audio_susp, "and is suspended afterwards");
    nxhost_lifecycle(2); wait_lifecycle(); exit_section = 1; nxhost_lifecycle(7); CHECK(exit_asked == 2 && ran_in_exit && !silent_in_exit && !guest_susp, "Stop with the screen there: with sound, as before");
    // Block graphics and audio in turn. The main thread must be able to submit a new event, check the requested
    // pause and release input while the previous one is in either driver.
    struct timespec a, b;
    atomic_store(&slow_audio, 1); clock_gettime(CLOCK_MONOTONIC, &a);
    nxhost_audio_route_changed();
    nxhost_audio_interrupt(true);
    nxhost_lifecycle(4);
    int paused = nxhost_paused();
    nxhost_lifecycle(5);
    nxhost_audio_interrupt(false);
    clock_gettime(CLOCK_MONOTONIC, &b);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    CHECK(ms < 400 && paused && !nxhost_paused(), "the UI posts audio and pause without a driver wait");
    atomic_store(&slow_audio, 0);
    wait_lifecycle();
    CHECK(routes == 1 && !guest_susp && !audio_susp, "the route change and both focus changes ran in order");
    nfocus = 0; atomic_store(&gpu_ms, 600);
    clock_gettime(CLOCK_MONOTONIC, &a);
    nxhost_lifecycle(0); nxhost_lifecycle(1); int asleep = guest_susp;
    nxhost_audio_interrupt(true); nxhost_audio_interrupt(false); nxhost_lifecycle(2); nxhost_lifecycle(3);
    clock_gettime(CLOCK_MONOTONIC, &b); ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    CHECK(ms < 400 && !asleep, "the UI thread goes on while the graphics drain");
    wait_lifecycle();
    CHECK(!guest_susp && !audio_susp, "back before the drain was through: the game runs");
    CHECK(nfocus == 5 && !memcmp(focus, (int[]){2, 2, 3, 2, 1}, 5 * sizeof(int)), "Home and a fast return still publish background and resume in order");
    atomic_store(&gpu_ms, 0);
    nxhost_lifecycle(1); wait_lifecycle(); CHECK(guest_susp && audio_susp, "the next time in the background it is suspended");
    nxhost_lifecycle(2); wait_lifecycle(); CHECK(!guest_susp, "and runs on the return");
    join_and_play();
    printf("t_android_joypair: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
