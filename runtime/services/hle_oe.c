// nn::oe (application operating environment): on the real device the console state is queried through the am/oe services; the host gives fixed state directly.
// oe::Initialize is in hle_sdkinit.c, not here.
// Environment switches: DM_OPMODE=0 handheld / 1 console (default: the profile's op_mode, console unless set; console corresponds to the console-mode render profile); DM_LANG=language code (default en-US; a BCP-47 style tag such as fr-FR is mapped to the console's code, dm_lang_code).
#include "guest/hle.h"
#include "guest/hle_wait.h"
#include <ctype.h>

// The operation mode is runtime state (the front end can change it): the single source is here, taken once from DM_OPMODE at startup, the environment variable is not read again afterwards
#include <signal.h>
#include <stdatomic.h>
#include <unistd.h>
static _Atomic int g_opmode = -1;
#include "oe_auto.h"
#include "oe_touch.h"
#include "base/front.h"
// The picture's size (DM_AUTO_MODE, from the launcher for a game without a profile written by hand): fast is handheld at graphics scale 2, sharp is docked, the player's picks; 1 is the
// game's own of the two (oe_auto.h). A mode or scale from the environment wins
// Hold full resolution (DM_SCENE_HOLD, the game's own setting): a game with a dynamic resolution reads the GPU time, and on a phone its scene sinks to the smallest level and stays
// there, though its pixels are not what costs the time (Ocarina of Time: 683x384 instead of 1536x864 docked, 569x320 instead of 960x540 handheld, for about 10 % of the GPU time).
// Held, the game is told a small GPU time (vka_exec.c), so the scene keeps its largest level. 1 always, 0 never, auto (also the default of the automatic console mode) from the first
// frame on, in games whose upscaler shows the scene's size (vka_scene_plain), and given back to the game once if it is only a little too slow, which a smaller scene can make up for.
// What was learned is kept in DM_AUTO_FILE as "7 <hold> <next start Fast> <had room for Sharp> <scene pixels Sharp> <Fast> <windows of play at Fast> <without room> <settled: 1 Sharp, 2 Fast> <Fast at the handheld scale: 1, 2 no larger there>" (the launcher's, one a
// game, over game updates; Prefs.pictureNote reads the first four), else $DM_TEMP/auto-mode. Of a note with another first number, an earlier build's, only the hold counts
static int auto_on(void) {   // 0 off, 1 the game's own, 2 Fast, 3 Sharp
    const char *e = getenv("DM_AUTO_MODE"); if (!e || getenv("DM_OPMODE") || getenv("DM_GRAPHICS_SCALE")) return 0;
    return !strcmp(e, "1") ? 1 : !strcmp(e, "fast") ? 2 : !strcmp(e, "sharp") ? 3 : 0;
}
static int hold_auto(void) { const char *e = getenv("DM_SCENE_HOLD"); return e && *e ? !strcmp(e, "auto") : auto_on(); }
static FILE *auto_open(const char *mode) {
    const char *f = getenv("DM_AUTO_FILE"), *t = getenv("DM_TEMP"); FILE *o = f && *f ? fopen(f, mode) : NULL; char p[1100];
    return o ? o : t && *t && snprintf(p, sizeof p, "%s/auto-mode", t) < (int)sizeof p ? fopen(p, mode) : NULL;   // (read there too: the note of a build before DM_AUTO_FILE)
}
static void auto_sizes(oa_size *k) {   // a version whose sizes are known (DM_AUTO_SIZES=<Sharp>/<Fast> scene pixels, the launcher's VersionExtras): as if both had been seen
    const char *e = getenv("DM_AUTO_SIZES"); long a, b; char x;
    if (!e || k->set || sscanf(e, "%ld/%ld%c", &a, &b, &x) != 2 || a <= 0 || b <= 0) return;
    k->px[0] = a; k->px[1] = b; k->set = 1 + oa_next(k, 1);   // (settled: nothing is compared while the game runs)
}
static int auto_read(oa_size *k) {   // what earlier starts learned: the sizes; the hold (held without a note)
    *k = (oa_size){0}; FILE *f = auto_open("re"); if (!f) return 1;
    int s = 0, h = 1; oa_size v = {0};
    int n = fscanf(f, "%d %d %*d %*d %ld %ld %d %d %d %d", &s, &h, &v.px[0], &v.px[1], &v.n, &v.tight, &v.set, &v.hand); fclose(f);
    if (n < 1 || s < 0 || s > 7 || h < 0 || h > 2) return 1;
    if (s == 7 && n >= 6 && v.px[0] >= 0 && v.px[1] >= 0 && v.n >= 0 && v.tight >= 0 && v.set >= 0 && v.set <= 2 && v.hand >= 0 && v.hand <= 2) *k = v;   // (six: a build before the seventh)
    return h;
}
#ifndef OE_SWITCH2
#define OE_SWITCH2 (!strncmp(DM_GAME_ID, "04", 2))   // a Switch 2 title ID
#endif
static int auto_note(oa_size *k) { int h = auto_read(k); auto_sizes(k); return h; }
static int auto_keep(int hold, const oa_size *k) {
    FILE *f = auto_open("we"); if (!f) return 0;
    fprintf(f, "7 %d %d %d %ld %ld %d %d %d %d\n", hold > 2 ? 1 : hold, oa_next(k, OE_SWITCH2), oa_room(k), k->px[0], k->px[1], k->n, k->tight, k->set, k->hand); return !fclose(f);
}
static int auto_judges(void) { return DM_GAME_OPMODE == 1 ? auto_on() : 0; }
static _Atomic int g_auto_small = -1;
static int auto_scale(void) { oa_size k; return auto_judges() == 1 && (auto_note(&k), k.hand == 1) ? 0 : 2; }   // Fast's graphics scale
static int auto_small(void) {   // this start's picture, 1 Fast
    if (g_auto_small < 0) { oa_size k; int m = auto_judges(); g_auto_small = m == 2 || (m == 1 && (auto_note(&k), oa_next(&k, OE_SWITCH2))); }
    return g_auto_small;
}
int dm_opmode(void) {
    int m = g_opmode;
    if (m < 0) { const char *e = getenv("DM_OPMODE"); int v = e ? atoi(e) : auto_small() ? 0 : DM_GAME_OPMODE; int exp = -1; atomic_compare_exchange_strong(&g_opmode, &exp, v); m = g_opmode; }
    return m;
}
// Handheld mode with the docked sizes: a game that needs the console in hand (it takes touch, or it would calibrate a TV that a phone does not have) keeps the performance mode, display
// resolution and graphics scale it had docked, so the change by itself does not make its picture smaller
static _Atomic int g_in_hand;
static int size_mode_of(int mode, int in_hand) { return in_hand ? 1 : mode; }
int dm_sizemode(void) { int m = dm_opmode(); return size_mode_of(m, g_in_hand); }   // the mode the answers about sizes follow
static int undock_ok(void) { return !getenv("DM_OPMODE") && auto_on() != 3; }   // the player's own Docked or Sharp stays
// The modules are linked, no game code has run (loader.c). A game that asks which panel the TV has does so to keep a sound delay for each TV, and docked it stops at a calibration by ear
// until one is saved for that panel (Rhythm Heaven Groove). No call hands a game a finished delay, and the phone is its own screen: such a game starts in hand, as on a console without a TV
#ifndef OE_STICK   // (t_oe has its own)
__attribute__((weak)) int dm_game_imports(const char *prefix) { (void)prefix; return 0; }   // loader.c
#endif
static int touch_start(void);
void dm_oe_linked(void) {
    if (!undock_ok() || dm_opmode() != 1) return;
    if (touch_start()) {
        g_in_hand = 1; g_opmode = 0;
        LOG("oe: the game was played by touch at the docked picture size before: it starts in handheld mode"); return;
    }
    const char *e = getenv("DM_START_IN_HAND");   // a version known to need the touch screen (the launcher's VersionExtras)
    if (e && *e == '1') {
        g_in_hand = 1; g_opmode = 0;
        LOG("oe: this version of the game is played by touch: it starts in handheld mode at the docked picture size (DM_START_IN_HAND)"); return;
    }
    if (!dm_game_imports("_ZN2nn2vi32GetDefaultDisplayPanelIdentifier")) return;
    g_in_hand = 1; g_opmode = 0;
    LOG("oe: the game keeps settings for each TV (GetDefaultDisplayPanelIdentifier): it starts in handheld mode at the docked picture size, without a TV calibration");
}
// ---------- System notification queue (AppletMessage): front end state changes → fetched by the game every frame with TryPopNotificationMessage ----------
// Message numbers the host sends: 4 exit request (dm_exit_request), 15 focus change, 16 execution resumed after a suspension (dm_focus_set), 30 operation mode change, 31 performance mode change, 95 startup logo disappeared, 300 graphics scale change (Switch 2
// SDKs: the games' notification handlers take 300 to oe::GetCurrentGraphicsScale, as 30 to GetOperationMode and 31 to GetPerformanceMode: Mario Kart World 1.8.0 main+0x29957b8,
// Ocarina of Time main+0x3bc038c, Splatoon Raiders main+0x3e91528)
enum { MSG_EXIT = 4, MSG_FOCUS = 15, MSG_RESUME = 16, MSG_OPMODE = 30, MSG_PERFMODE = 31, MSG_STARTUP_LOGO = 95, MSG_GFXSCALE = 300 };
#define MQ 32
static pthread_mutex_t g_mq_lock = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_mq_cond = PTHREAD_COND_INITIALIZER;   // cond: wakes the blocking PopNotificationMessage
static uint32_t g_mq[MQ]; static int g_mqh, g_mqn;
static _Atomic int g_ntf_opmode, g_ntf_perfmode, g_ntf_gfxscale, g_ntf_resume;          // only pushed after the game turns it on with Set*NotificationEnabled
// Notification event (Hades main+0x3ed18c polls it every frame and pops one message each time it fires): the SDK's version returns the event oe::Initialize would have
// created, and the host's oe::Initialize is a no-op, so TryWaitSystemEvent asserted on it. A host-owned auto-clear SystemEvent instead, which follows the queue as the am service's
// does: signalled while a notification is queued, cleared when the last one is popped. Monster Hunter Rise's MessageSuperviseThread (main+0x6bc8fc4) waits on it with WaitAny,
// which does not clear it, then pops until the queue is empty; when the event was only ever signalled, the first focus change left it set and the thread spun on a core
// (995 ms/s, 5-6 W on an iPhone). The count is read and the event set or cleared under g_mq_lock, so a push racing a pop cannot leave it cleared over a queued notification
// (lock order g_mq_lock → G → g_se_lock; nothing takes g_mq_lock while holding G)
static uint8_t g_mq_ev[0x80] __attribute__((aligned(16)));
static _Atomic int g_mq_ev_on;
static void mq_ev_sync(void) {
    if (!atomic_load(&g_mq_ev_on)) return;
    pthread_mutex_lock(&g_mq_lock);
    if (g_mqn) hle_signal_system_event(g_mq_ev); else hle_clear_system_event(g_mq_ev);
    pthread_mutex_unlock(&g_mq_lock);
}
static void mq_push_(uint32_t m);
static void mq_push(uint32_t m) { mq_push_(m); mq_ev_sync(); }
static void mq_push_(uint32_t m) {
    pthread_mutex_lock(&g_mq_lock);
    // 15/30/31/300 are invalidation notifications meaning "query the current state", not events carrying historical values.
    // While one of the same type has not been taken yet, the first queue position is kept: a consumer loop only reads the latest state, repeated notifications write back the same thing, and with the same size there is no further resize.
    // Exit request and resume (4, 16) merge too: each says "there is one", and a game that pops nothing while it is suspended again and again must not fill the queue.
    // Any number of focus losses/restores no longer hits the 32-slot limit; after a pop, new changes are enqueued as usual.
    // Per-occurrence messages (95, startup logo disappeared) keep a position each.
    if (m != MSG_STARTUP_LOGO)
        for (int i = 0; i < g_mqn; i++)
            if (g_mq[(g_mqh + i) % MQ] == m) { pthread_mutex_unlock(&g_mq_lock); return; }
    if (g_mqn == MQ) die("oe notification queue overflow (is the game not popping?)");
    g_mq[(g_mqh + g_mqn++) % MQ] = m;
    pthread_cond_broadcast(&g_mq_cond);
    pthread_mutex_unlock(&g_mq_lock);
}
static void oe_state_set(int m, int scale, int64_t size, int in_hand);   // with the graphics scale and size, below
// Called by the front end (overheat downgrade etc.): change the state and push 30 / 31 (and 300 when the scale follows the mode) according to the switches the game has turned on
void dm_set_opmode(int m) { oe_state_set(m, -2, -1, 0); }
// FocusState: 1 InFocus, 2 OutOfFocus, 3 Background. The front end calls dm_focus_set
static _Atomic int g_focus = 1; static _Atomic uint64_t g_focus_in_ns;   // the front end's state; time of its most recent entry into InFocus
// Focus handling mode the game set (-1: none). The SDK's oe::SetFocusHandlingMode (SDK 18 sdk+0x3c5770) turns it into am's SetFocusHandlingMode(notify, ?, suspend) and
// SetOutOfFocusSuspendingEnabled: 0 → (0, 0, 1), 1 → (1, 1, 0), 2 → (1, 0, 1), 3 → (0, 0, 1) + out-of-focus suspending. Only 1 and 2 ask for focus notifications; under 0 and 3
// the system suspends the game out of focus and it never sees message 15 (the host's suspend is the guest clock freeze and the graphics gate). Super Mario Galaxy 2 sets 3, and
// its Wii layer's pause on focus 2 (main+0x663ba0) never finished: the main loop waits for the GX thread to pause (main+0x5ce870), which waits for work the paused CPU never sends
static _Atomic int g_focus_mode = -1;
static int focus_notifies(void) { int m = atomic_load(&g_focus_mode); return m != 0 && m != 3; }   // no mode set: notify, as before
// Library applets the game has open (dm_applet_enter / dm_applet_leave, DM_APPLET in hle.h). On Horizon an applet the application starts takes its focus: am sends message 15
// with OutOfFocus when it opens (libnx: AppletFocusState_OutOfFocus, "LibraryApplet open") and 15 with InFocus when it closes, and the application's Show call returns once it
// has closed. The host's stand-ins answer on the caller's thread, so the game sees that pair around the call. Mario Kart 8 Deluxe applies the controller applet's answer only
// after the InFocus notification (its notification thread main+0x8ea560 sets the flag main+0x87b5d0 takes each frame); with none its 2P character select never took input
// (GitHub issue #550). The game sees the front end's state, or 2 while an applet is open over an application in focus; a change of what it sees is one notification 15
static int g_applets; static _Atomic int g_seen = 1; static pthread_mutex_t g_seen_lock = PTHREAD_MUTEX_INITIALIZER;
static void focus_sync(int applets) {   // applets: +1 an applet opens, -1 one closes, 0 the front end's state changed
    pthread_mutex_lock(&g_seen_lock);
    g_applets += applets;
    if (g_applets < 0) die("dm_applet_leave without dm_applet_enter");
    int w = atomic_load(&g_focus), s = w == 1 && g_applets ? 2 : w, changed = atomic_exchange(&g_seen, s) != s;
    pthread_mutex_unlock(&g_seen_lock);
    if (!changed) return;   // pushed outside the lock: 15 only says "query the state again", so pushes from two threads need no order
    LOGQ(hle, "oe focus state → %d%s", s, applets > 0 ? " (library applet open)" : applets < 0 ? " (library applet closed)" : "");
    if (focus_notifies()) mq_push(MSG_FOCUS);
}
void dm_applet_enter(const char *name) { LOGQ(hle, "oe library applet: %s", name); focus_sync(1); }
void dm_applet_leave(void) { focus_sync(-1); }
int dm_focus_now(void) { return atomic_load(&g_focus); }   // the front end's state, not an applet's: the display link follows the window
uint64_t dm_focus_in_since(void) { return atomic_load(&g_focus_in_ns); }
void dm_focus_set(int st) {
    if (st < 1 || st > 3) die("dm_focus_set: invalid state %d", st);
    if (st == 1) atomic_store(&g_focus_in_ns, now_ns());
    int was = atomic_exchange(&g_focus, st); if (was == st) return;
    // Every front end sets Background when it suspends the game and leaves it when the game runs again (HOME, sleep, pause): the console then sends 16 to a game that asked for
    // it with SetResumeNotificationEnabled, whatever its focus mode, and before the focus change. Games use it to drop what went stale: timers, connections, the clock they show
    if (was == 3 && g_ntf_resume) mq_push(MSG_RESUME);
    focus_sync(0);
}
// The exit request section (Enter / LeaveExitRequestHandlingSection; am LockExit / UnlockExit, a flag and not a count): a game inside one is not ended at once when the player closes it.
// It gets message 4, finishes (a save, usually) and leaves the section or calls ExitApplication; the console waits up to 15 s for that. Outside a section the console ends it at once,
// and so does this. dm_exit_request: 1 = the game may be ended now, 0 = it did not answer within max_ms. The caller keeps the game running and ends the process afterwards
static _Atomic int g_exit_section, g_exit_asked;
HLE_FORCE("_ZN2nn2oe31EnterExitRequestHandlingSectionEv", "exit request section: a Stop waits until the game leaves it (dm_exit_request)", void, h_oe_EnterExit, void) { g_exit_section = 1; }
HLE_FORCE("_ZN2nn2oe31LeaveExitRequestHandlingSectionEv", "exit request section: left, a Stop may end the game", void, h_oe_LeaveExit, void) { g_exit_section = 0; }
int dm_exit_section(void) { return g_exit_section; }
int dm_exit_request(int max_ms) {
    if (!g_exit_section) return 1;
    uint64_t t0 = now_ns(); g_exit_asked = 1; mq_push(MSG_EXIT);
    for (int ms = 0; g_exit_section && ms < max_ms; ms += 10) usleep(10000);
    int done = !g_exit_section;
    LOG("%soe: exit request (message 4): the game %s after %.2f s", done ? "" : "[RED] ", done ? "finished" : "did not leave its exit section", (now_ns() - t0) / 1e9);
    return done;
}
// The game ends itself (ExitApplication, nnMain returned) in answer to the exit request: the front end that asked ends the process, with its own screen handling; never returns then
void dm_exit_answered(void) {
    if (!g_exit_asked) return;
    g_exit_section = 0;
    for (;;) pause();
}
static int opmode(void) { return dm_opmode(); }

// The SDK's backlight calls dereference am's absent CommonStateGetter.
// The host does not control a Switch LCD; leave the host display on.
HLE_FORCE("_ZN2nn2oe20SwitchLcdBacklightOnEv", "turn the handheld screen on (through am); the host has no Switch LCD", void, h_oe_LcdOn, void) {}
HLE_FORCE("_ZN2nn2oe21SwitchLcdBacklightOffEv", "turn the handheld screen off (through am); the host has no Switch LCD", void, h_oe_LcdOff, void) {}
// Screenshot / video recording switches: the host has no system screenshot service, no-op
// Star Fox (SDK 21): the game marks the sections where it shows the player's own photographs (GameChat's camera pictures on screen); the system keeps those out of captures. No captures here
HLE_FORCE("_ZN2nn2oe32BeginPresentPhotographedContentsEv", "photographed contents on screen: noted nowhere (no capture service)", void, h_oe_PhotoBegin, void) {}
HLE_FORCE("_ZN2nn2oe30EndPresentPhotographedContentsEv", "photographed contents off screen", void, h_oe_PhotoEnd, void) {}
HLE_FORCE("_ZN2nn2oe41ExitApplicationAndGoBackToInStoreDemoMenuEv", "the in-store demo's exit: the host runs no demo menu, the call is logged and ignored", void, h_oe_DemoExit, void) {
    static int once; if (!once++) LOG("[RED] oe: ExitApplicationAndGoBackToInStoreDemoMenu called: ignored (no in-store demo menu)");
}
HLE_FORCE("_ZN2nn2oe17FinishStartupLogoEv", "dismiss the system boot screen (through the am application proxy); the host has no boot screen", void, h_oe_FinishLogo, void) {}   // Metroid Dread calls it at main+0xadfed0
HLE_FORCE("_ZN2nn2oe35EnableStartupLogoDisappearedMessageEv", "startup logo is already absent: deliver its notification through the host's queue, without an am proxy",
          void, h_oe_EnableStartupLogoMessage, void) { mq_push(MSG_STARTUP_LOGO); }
// am retains the requested inactivity extension even when auto-sleep is disabled.
// SDK 12.3.9 maps the normal setter to mode 1, Unsafe to mode 2, and false to 0.
// Xenoblade Chronicles 3 reads it after the opening movie (sdk+0x3391f0).
static _Atomic int g_inactivity_mode;
HLE_FORCE("_ZN2nn2oe44SetUserInactivityDetectionTimeExtendedUnsafeEb", "inactivity extension mode 2 or 0; the host never turns the screen off", void, h_oe_InactivityExt, unsigned on) { g_inactivity_mode = (on & 1) ? 2 : 0; }
HLE_FORCE("_ZN2nn2oe38SetUserInactivityDetectionTimeExtendedEb", "inactivity extension mode 1 or 0; the host never turns the screen off", void, h_oe_InactivityExtSafe, unsigned on) { g_inactivity_mode = on & 1; }
HLE_FORCE("_ZN2nn2oe43GetUserInactivityDetectionTimeExtensionModeEv", "inactivity extension mode requested by the application", int, h_oe_InactivityMode, void) { return g_inactivity_mode; }
HLE_FORCE("_ZN2nn2oe15EnableRecordingEv", "video recording switch; the host has no system recording", void, h_oe_EnableRec, void) {}
// Applet resource user ID (ARUID, the number am assigns to this process): the host has no am, and the SDK's own getter returns 0. SDK 20's OpenAudioRenderer (the CPU rendering + manual execution path, sdk+0x221730)
//   aborts when it gets 0 (The Legend of Zelda: Breath of the Wild 1.9.0); SDK 16 did not check. Report a fixed non-zero ID, used only as an identifier
HLE_FORCE("_ZN2nn6applet23GetAppletResourceUserIdEv", "applet resource user ID; the host returns a fixed non-zero value", uint64_t, h_applet_Aruid, void) { return 0x80; }
// ---------- Programs of a multi-program application ----------
// The host starts once per process, so another program is another process. The front end that can start one registers nxhost_program_callback: asked with the program's index, the
// parameter and the open users, it answers 1 once it has taken the request and ends this process as its Stop does; the thread that asked never runs on. The new process gets them back in its environment: DM_LAUNCH_PARAM (hex), DM_PREV_PROGRAM and DM_OPEN_USERS (hle_account.c). 0, or no callback: the host ends
enum { PROGRAM_RESTART = -1, PROGRAM_ENDED = -2, LAUNCH_PARAM_MAX = 4096 };   // 4096: the largest parameter am takes
typedef int (*program_fn)(void *ctx, int index, const void *param, size_t n, const char *users);
static program_fn g_program_fn; static void *g_program_ctx;
__attribute__((visibility("default"))) void nxhost_program_callback(program_fn fn, void *ctx) { g_program_ctx = ctx; g_program_fn = fn; }   // before the host starts
__attribute__((weak)) const char *dm_account_pushed_users(void) { return ""; }   // hle_account.c PushOpenUsers; "" in the unit test, which builds this file alone
static void end_process(void) { kill(getpid(), SIGTERM); for (;;) pause(); }   // another thread ends the host
static void program_switch(int index, const void *param, size_t n) {   // returns only when nothing took the request
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
    if (!g_program_fn) return;
    pthread_mutex_lock(&one);   // kept once taken: a second caller waits for the end of the process
    if (g_program_fn(g_program_ctx, index, param, n, dm_account_pushed_users())) for (;;) pause();
    pthread_mutex_unlock(&one);
}
// ExitProcess (hle_svc.c): the front end starts program 0 again when this is another program of a collection (a game chosen from its menu); else returns
void dm_program_ended(void) { program_switch(PROGRAM_ENDED, NULL, 0); }

HLE_FORCE_BIG("_ZN2nn2oe21TryPopLaunchParameterEPmPvm", "launch parameter: what the program that started this one passed (DM_LAUNCH_PARAM), once", unsigned, h_oe_PopLaunchParam, size_t *out, uint8_t *buf, size_t cap) {
    static _Atomic int popped;
    if (out) *out = 0;
    const char *e = getenv("DM_LAUNCH_PARAM");
    if (!e || !*e || !buf || atomic_exchange(&popped, 1)) return 0;
    size_t n = 0; unsigned v; int used;
    for (; n < cap && sscanf(e, "%2x%n", &v, &used) == 1 && used == 2; e += 2) buf[n++] = (uint8_t)v;
    if (*e) LOG("[RED] oe::TryPopLaunchParameter: the parameter does not fit the game's %zu bytes, or is not hex: %zu given", cap, n);
    if (out) *out = n;
    return n != 0;
}
// Tears of the Kingdom (SDK 20.5.22): the index of the program that launched this one in a multi-program application. The SDK asks the applet proxy, which the host never opens
// (null read in applet::GetPreviousProgramIndex right after the window setup); -1 = launched from the home menu
HLE_FORCE("_ZN2nn2oe23GetPreviousProgramIndexEv", "previous program index: DM_PREV_PROGRAM, else -1 (launched from HOME)", int, h_oe_PrevProgram, void) {
    const char *e = getenv("DM_PREV_PROGRAM"); return e && *e ? atoi(e) : -1;
}
// Launch another program of a multi-program application (a collection's games, a Switch 2 Edition's original game); on hardware it does not return
HLE_FORCE_BIG("_ZN2nn2oe14ExecuteProgramEiPKvm", "launch another program of the application: the front end starts it in a new process", void, h_oe_ExecProgram, int index, const void *param, size_t n) {
    LOG("oe::ExecuteProgram(%d, %zu bytes of parameters)", index, n);
    if (!param) n = 0;
    if (n > LAUNCH_PARAM_MAX) { LOG("[RED] oe::ExecuteProgram: parameter cut to %d bytes", LAUNCH_PARAM_MAX); n = LAUNCH_PARAM_MAX; }
    if (index >= 0 && index <= 0xff) program_switch(index, param, n);
    LOG("[RED] oe::ExecuteProgram(%d): nothing starts it; it ends here, start the game again", index);   // what follows the call in the game is a trap or the next function: it never returns
    end_process();
}
// Restart the application (Super Smash Bros. Ultimate after a language change, once the choice is saved); on hardware it does not return. The SDK reads the null applet proxy.
// Without a front end that starts it again the host only ends, and the player opens the game
static void restart(const char *call, const void *param, size_t n) {
    LOG("oe::%s(%zu bytes of parameters): the game asks to restart", call, n);
    if (n > LAUNCH_PARAM_MAX) { LOG("[RED] oe::%s: parameter cut to %d bytes", call, LAUNCH_PARAM_MAX); n = LAUNCH_PARAM_MAX; }
    program_switch(PROGRAM_RESTART, param, n);
    LOG("[RED] oe::%s: nothing starts it again; it ends here, start it again", call);
    end_process();
}
HLE_FORCE_BIG("_ZN2nn2oe28RequestToRelaunchApplicationEv", "restart the application: the front end starts it again in a new process; never returns", void, h_oe_Relaunch, void) { restart("RequestToRelaunchApplication", NULL, 0); }
HLE_FORCE_BIG("_ZN2nn2oe14RestartProgramEPKvm", "restart this program; the next start pops the parameters; never returns", void, h_oe_RestartProgram, const void *param, size_t n) { restart("RestartProgram", param, param ? n : 0); }
// Super Mario Party Jamboree's Switch 2 program asks at boot; the SDK's version asks the applet proxy, which the host never opens
HLE_FORCE("_ZN2nn2oe19IsTensorRtSupportedEv", "Tensor RT cores: the host has none", unsigned, h_oe_TensorRt, void) { return 0; }
HLE_FORCE("_ZN2nn2oe16DisableRecordingEv", "video recording switch; the host has no system recording", void, h_oe_DisableRec, void) {}
// Silence the game's sound in system video captures (through am; FINAL FANTASY RESONANCE imports both): the host records nothing
HLE_FORCE("_ZN2nn2oe13MuteRecordingEv", "mute the sound of system video recording; the host has no system recording", void, h_oe_MuteRec, void) {}
HLE_FORCE("_ZN2nn2oe15UnmuteRecordingEv", "unmute the sound of system video recording; the host has no system recording", void, h_oe_UnmuteRec, void) {}
HLE_FORCE("_ZN2nn2oe23EnableGamePlayRecordingEPvm", "start system video recording; the host has no system recording", void, h_oe_EnableGameRec, void *work, size_t n) { (void)work; (void)n; }
HLE_FORCE("_ZN2nn2oe17EnableCrashReportEv", "system crash report switch; the host has none", void, h_oe_EnableCrash, void) {}
HLE_FORCE("_ZN2nn2oe18DisableCrashReportEv", "system crash report switch; the host has none", void, h_oe_DisableCrash, void) {}
HLE_FORCE("_ZN2nn2oe16EnableScreenShotEv", "screenshot switch; the host has no system screenshot", void, h_oe_EnableShot, void) {}
HLE_FORCE("_ZN2nn2oe17DisableScreenShotEv", "screenshot switch; the host has no system screenshot", void, h_oe_DisableShot, void) {}
// Super Mario Odyssey: HOME button blocking around its own menus, screenshot orientation, and the auto-sleep query (all through am)
HLE_FORCE("_ZN2nn2oe23BeginBlockingHomeButtonEv", "temporarily block the HOME button (through am); the host has no HOME button", void, h_oe_BlockHome, void) {}
HLE_FORCE("_ZN2nn2oe21EndBlockingHomeButtonEv", "restore the HOME button (through am)", void, h_oe_UnblockHome, void) {}
HLE_FORCE("_ZN2nn2oe29SetScreenShotImageOrientationENS_5album16ImageOrientationE", "screenshot orientation (through am); the host has no system screenshot", void, h_oe_ShotOrient, int o) { (void)o; }
// DRAGON QUEST XI S: auto-sleep disabled sections (through am). The host never sleeps the device; the query reports whether a section is open, as the applet does
static _Atomic int g_nosleep;
HLE_FORCE("_ZN2nn2oe29BeginAutoSleepDisabledSectionEv", "open an auto-sleep disabled section (through am); the host never auto-sleeps, counted for the query", void, h_oe_NoSleepBegin, void) { g_nosleep++; }
HLE_FORCE("_ZN2nn2oe27EndAutoSleepDisabledSectionEv", "close an auto-sleep disabled section (through am)", void, h_oe_NoSleepEnd, void) { if (g_nosleep > 0) g_nosleep--; }
HLE_FORCE("_ZN2nn2oe19IsAutoSleepDisabledEv", "whether an auto-sleep disabled section is open", unsigned, h_oe_NoSleepQ, void) { return g_nosleep > 0; }
HLE_FORCE("_ZN2nn2oe37IsUserInactivityDetectionTimeExtendedEv", "whether the application requested an inactivity extension", unsigned, h_oe_InactivityExtQ, void) { return g_inactivity_mode != 0; }
// Hyrule Warriors: Age of Calamity (SDK 9.6.0, main+0x8d1238): the copyright frame buffer, an overlay the system draws only into screenshots and recordings. The SDK hands the buffer to am as transfer memory
// (svcCreateTransferMemory, then a null applet proxy). The host has no system capture, so it keeps nothing
HLE_FORCE("_ZN2nn2oe30InitializeCopyrightFrameBufferEPvm", "copyright overlay buffer (for screenshots / recording, through am); the host has no system screenshot", void, h_oe_CopyrightInit, void *buf, size_t n) { (void)buf; (void)n; }
HLE_FORCE("_ZN2nn2oe17SetCopyrightImageEPKvmiiiiNS0_16WindowOriginModeE", "copyright overlay image; the host has no system screenshot", void, h_oe_CopyrightImage, const void *p, size_t n, int x, int y, int w, int h, int origin) { (void)p; (void)n; (void)x; (void)y; (void)w; (void)h; (void)origin; }
HLE_FORCE("_ZN2nn2oe22SetCopyrightVisibilityEb", "copyright overlay visibility; the host has no system screenshot", void, h_oe_CopyrightVisible, int on) { (void)on; }

// OperationMode: 0 Handheld, 1 Console; PerformanceMode: 0 Normal, 1 Boost (one-to-one with the operation mode)
HLE_FORCE("_ZN2nn2oe16GetOperationModeEv", "operation mode query; a fixed value from DM_OPMODE", int, h_oe_GetOpMode, void) { return opmode(); }
// Profile perf_mode boost: Boost whatever the operation mode, a combination a Switch 1 never reports, so a profile choice and not a default. Rhythm Heaven Groove keeps one flag per mode
//   (main+0xa764 / main+0xa784): console means a TV, which gets a latency calibration (main+0x20d0, scene script main+0x4c0820), and Boost alone picks its 1920x1080 draw size
//   (table main+0xada6d0, else 1280x720). Handheld with Boost: no TV calibration on a phone, full-size drawing
// A game with a render_cfg row (hle_render.c): the player's graphics quality gives the performance mode, and this call writes the render configurations the game reads next.
// Weak defaults for builds without hle_render.c (the unit tests that include this file)
__attribute__((weak)) int dm_render_perf_mode(void) { return -1; }
__attribute__((weak)) int dm_render_active(void) { return 0; }
__attribute__((weak)) int dm_render_script(const char *key, int v) { (void)key; (void)v; return 0; }
HLE_FORCE("_ZN2nn2oe18GetPerformanceModeEv", "performance mode query; same as the operation mode (profile perf_mode boost: Boost; render_cfg: the graphics quality's)", int, h_oe_GetPerfMode, void) {
    int r = dm_render_perf_mode(); return r >= 0 ? r : DM_GAME_PERF_BOOST ? 1 : dm_sizemode();
}
// SDK 11 calls of Monster Hunter Rise: the CPU overclock query reads an apm session the host never opened (null read in sdk+0x35258 at the start of nnMain, main+0x6bc8650);
// the default display resolution is the TV's (1080p docked) or the panel's (720p handheld) and only changes with the operation mode
// Taiko Risshiden V DX (SDK 12.3.3) turns it on in nnMain (main+0x2e1e4c): the setter goes through the same apm session (null read at sdk+0x362b8). The host does not scale clocks;
// the query reports what was set, as apm does
static unsigned char g_cpu_oc;
HLE_FORCE("_ZN2nn2oe21IsCpuOverclockEnabledEv", "CPU overclock state (through apm): what SetCpuOverclockEnabled set, off at start", unsigned, h_oe_CpuOc, void) { return g_cpu_oc; }
HLE_FORCE("_ZN2nn2oe22SetCpuOverclockEnabledEb", "CPU overclock switch (through apm); the host does not scale clocks", void, h_oe_SetCpuOc, unsigned on) { g_cpu_oc = on & 0xff; }
// Switch 2 SDKs: the graphics scale, which the SDK takes from am's IGraphicsScalingParametersFunctions (a session the host never opened: null read in
// oe::GetGraphicsScalingParameters). The SDK maps the parameter's first word 10 / 20 / 30 to scale 0 / 1 / 2. Donkey Kong Bananza keeps it as a quality tier: a byte of its graphics
// settings (+0x1c7, main+0x549348, next to the handheld flag it takes from the operation mode at +0x1c4), and an index into {3, 12, 16} (main+0x1d1a604) whose value less 3 (0, 9, 13)
// goes to a renderer parameter (main+0x549614). Which tier the console reports in which mode is not measured: the host answers 0 handheld and 1 console, following the operation mode.
// Mario Kart World sizes its 3D scenes by it (its display state takes it at main+0x8728f4 in 1.8.0): handheld scale 0 draws 1920x1080, console scale 1 2048x1152 of its 3840x2160
// window, scale 2 smaller still, and its final composite stretches the scene to the window. DM_GRAPHICS_SCALE=0, 1 or 2 answers that scale in every mode (the launcher's lower
// resolution on a phone GPU); GetGraphicsScalingParameters answers the matching 10 / 20 / 30, so the SDK's two queries agree
// The setting is runtime state like the operation mode: the launcher's in-game panel changes it while the game runs (nxhost_graphics_mode_set, below)
static _Atomic int g_gfx_scale = -1;   // -1 not read yet, 0-2 DM_GRAPHICS_SCALE (or the panel's), 3 following the operation mode
static int gfx_setting(void) {
    int v = g_gfx_scale;
    if (v < 0) {
        const char *e = getenv("DM_GRAPHICS_SCALE");
        if (e && *e >= '0' && *e <= '2' && !e[1]) { v = *e - '0'; LOGQ(hle, "oe: graphics scale %d in every operation mode (DM_GRAPHICS_SCALE)", v); }
        else { if (e && *e) LOG("[RED] DM_GRAPHICS_SCALE=%s: must be 0, 1 or 2; the scale follows the operation mode", e); v = auto_small() ? auto_scale() : 3; }
        int exp = -1; atomic_compare_exchange_strong(&g_gfx_scale, &exp, v); v = g_gfx_scale;
    }
    return v;
}
static int gfx_scale_of(int setting, int mode) { return setting < 3 ? setting : mode == 1; }
static int gfx_scale(void) { return dm_render_active() ? 0 : gfx_scale_of(gfx_setting(), dm_sizemode()); }   // render_cfg: 0, the configurations carry the sizes
HLE_FORCE("_ZN2nn2oe23GetCurrentGraphicsScaleEv", "graphics scale (Switch 2, through am): 0 handheld, 1 console (DM_GRAPHICS_SCALE or the in-game panel: 0-2 in every mode)", int, h_oe_GfxScale, void) { return gfx_scale(); }
HLE_FORCE("_ZN2nn2oe28GetGraphicsScalingParametersEv", "graphics scaling parameters (Switch 2, through am): 10 / 20 / 30 for graphics scale 0 / 1 / 2", unsigned, h_oe_GfxScaleParams, void) { return 10u * (gfx_scale() + 1); }
HLE_FORCE("_ZN2nn2oe42SetGraphicsScaleChangedNotificationEnabledEb", "graphics scale change notification switch (Switch 2, through am): message 300",
          void, h_oe_GfxScaleNotify, unsigned on) { g_ntf_gfxscale = on & 0xff; }
// Default display resolution change events the game asked for (GetDefaultDisplayResolutionChangeEvent): signalled when an operation mode change changes the resolution
#define DEFRES_EV 4
// An event is known by its binding as well as its address: the game may destroy one, and use its memory for something else, without telling the host
static struct { void *ev; uint64_t binding; } g_defres[DEFRES_EV];
static pthread_mutex_t g_defres_lock = PTHREAD_MUTEX_INITIALIZER;
// Operation mode and graphics scale changes, as the console makes them (docking, the system's graphics settings): the whole new state first, then one notification per query
// whose answer changed (30 and 31 for the mode, 300 for the scale), each only when the game turned it on, so a game that re-queries on the first one already sees all of it.
// m -1 keeps the mode; scale -2 keeps the setting, 3 follows the mode, 0-2 holds that scale in every mode; size -1 keeps the graphics size, else w << 16 | h (0: the game's own).
// A size change posts 300 like a scale change, once with it: the panel's switch from 540p to 1080p changes both, and two notifications made the game draw 720p in between
static int gfx_size_store(int64_t v);   // below: 1 when the size changed
__attribute__((weak)) void dm_audio_opmode_changed(void) {}   // hle_audren.c
__attribute__((weak)) void dm_hid_opmode_changed(void) {}   // hle_hid.c; the weak default is for builds without it (the unit tests that include this file)
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;   // two producers (the panel, an overheat downgrade) do not interleave their read and store
static void oe_state_set(int m, int scale, int64_t size, int in_hand) {   // in_hand: g_in_hand from now on
    pthread_mutex_lock(&g_state_lock);
    int om = opmode(), os = gfx_setting(), nm = m < 0 ? om : m, ns = scale == -2 ? os : scale < 0 || scale > 2 ? 3 : scale;
    int osz = size_mode_of(om, g_in_hand), nsz = size_mode_of(nm, in_hand), scale_changed = gfx_scale_of(ns, nsz) != gfx_scale_of(os, osz);
    int size_changed = size >= 0 && gfx_size_store(size);
    g_opmode = nm; g_gfx_scale = ns; g_in_hand = in_hand;
    pthread_mutex_unlock(&g_state_lock);
    if (nm != om) LOGQ(hle, "oe operation mode %d → %d", om, nm);
    if (ns != os) LOGQ(hle, "oe: graphics scale setting %d → %d (3: following the operation mode), the game's scale %d", os, ns, gfx_scale_of(ns, nsz));
    if (nm != om && g_ntf_opmode) mq_push(MSG_OPMODE);
    if (nsz != osz) {
        if (g_ntf_perfmode && !DM_GAME_PERF_BOOST) mq_push(MSG_PERFMODE);   // the performance mode follows the operation mode (profile perf_mode boost: always Boost, it does not change)
        pthread_mutex_lock(&g_defres_lock);
        for (int i = 0; i < DEFRES_EV; i++) if (g_defres[i].binding) hle_signal_system_event_binding(g_defres[i].binding);   // a destroyed event's binding is skipped
        pthread_mutex_unlock(&g_defres_lock);
    }
    if (nm != om) {
        dm_audio_opmode_changed();
        dm_hid_opmode_changed();   // player 1's controller moves between No1 and Handheld with the mode: the style events fire, as on the console
    }
    if ((scale_changed || size_changed) && g_ntf_gfxscale) mq_push(MSG_GFXSCALE);
}
static _Atomic int g_auto_hold = -1;
int dm_auto_hold(void) {   // the game's own dynamic resolution: 0 left alone, 1 held (automatic), 2 held for good (automatic: a smaller scene did not or cannot help), 3 always (the player's)
    int v = g_auto_hold;
    if (v < 0) {
        const char *e = getenv("DM_SCENE_HOLD"); v = 0;
        if (e && !strcmp(e, "1")) v = 3; else if (hold_auto()) { v = auto_note(&(oa_size){0}); if (!v && auto_judges()) v = 1; }   // (an earlier build gave the scene back)
        int exp = -1; atomic_compare_exchange_strong(&g_auto_hold, &exp, v); v = g_auto_hold;
    }
    return v;
}
// The GPU does not keep up with a scene: clear 1 by more than 30 % (vka_pace.h vkpace_heavy), scene_low 1 when the game's upscaler starts from a small scene, -1 when it has none.
// A little too slow gives the scene back to the game's dynamic resolution once; if that does not do, or the gap is clear, the scene is held for good. 1 = changed
int dm_auto_hold_judge(int clear, int scene_low) {
    int hold = dm_auto_hold(); if (!hold_auto()) return 0;
    if (auto_judges()) return 0;   // (Fast and Sharp look the same at any speed: given back, Ocarina of Time sank to 569x320 at Fast too)
    int nh = hold == 1 && !clear && scene_low >= 0 ? 0 : clear || scene_low > 0 ? 2 : hold;
    if (nh == hold) return 0;
    oa_size k; auto_note(&k); int ok = auto_keep(nh, &k); g_auto_hold = nh;
    LOG("oe: the graphics chip does not keep up: %s; kept for the next starts (DM_SCENE_HOLD)%s", nh ? "the 3D scene held at its full size" : "the 3D scene's size left to the game", ok ? "" : ", could not be kept");
    return 1;
}
// Each shown frame and each window of scenes (vka_present.c, vka_perf.c: one thread): the sizes the game draws, and the change to the better one in the first start itself (oe_auto.h)
void dm_oe_perfmode_notify(void);
static oe_auto g_auto; static oa_size g_auto_kept; static _Atomic int g_auto_open = -1;   // 1 while the picture is the game's own (DM_AUTO_MODE=1); 0 once the player sets one in the panel
unsigned dm_touch_hand_reads(void);   // hle_hid.c: reads of the touch screen in handheld mode
#if !defined(OE_STICK) && !defined(__ANDROID__)   // t_oe and Android supply both hooks
__attribute__((weak)) void front_touch_mode(int in_hand) { (void)in_hand; }   // front.h
__attribute__((weak)) unsigned dm_touch_hand_reads(void) { return 0; }
#endif
#ifndef OE_STICK   // (t_oe has its own)
__attribute__((weak)) int dm_pad_stick_held(void) { return 0; }   // hle_hid.c
#define OE_STICK dm_pad_stick_held()
#endif
static int auto_open_now(void) {
    if (g_auto_open < 0) { int on = auto_judges() == 1, exp = -1; if (on) { g_auto = (oe_auto){.fast = auto_small()}; auto_note(&g_auto.k); g_auto_kept = g_auto.k; } atomic_compare_exchange_strong(&g_auto_open, &exp, on); }
    return g_auto_open;
}
// Taps on the picture take the console out of its dock (hle_hid.c dm_touch_tapped), for as long as oe_touch.h finds that right. What was found is kept beside DM_AUTO_FILE as
// <file>.touch: 1 the player has seen the message, 2 taps do nothing in this game. After the 1 stands the docked picture's size in pixels: with it the game's next starts are in handheld mode
// from the first frame, so its menus take touch at once. Such a start whose picture stays smaller than that goes back to the dock, and the size leaves the note (taps are tried as before)
static _Atomic int g_touch_asked, g_touch_known = -1;
static long g_touch_size;   // in a session that started in handheld mode for its touch: the docked picture it must reach
static int touch_note(int put, long *size) {   // put 0: read
    const char *f = getenv("DM_AUTO_FILE"); char p[1100]; int v = 0;
    if (!f || !*f || snprintf(p, sizeof p, "%s.touch", f) >= (int)sizeof p) return 0;
    FILE *o = fopen(p, put ? "we" : "re"); if (!o) return 0;
    if (put) fprintf(o, "%d %ld\n", v = put, *size); else if (fscanf(o, "%d %ld", &v, size) < 1) v = 0;
    fclose(o); return v;
}
static int touch_known(void) { if (g_touch_known < 0) g_touch_known = touch_note(0, &(long){0}); return g_touch_known; }
static int touch_start(void) { long s = 0; if (touch_note(0, &s) != 1 || s <= 0) return 0; g_touch_size = s; return 1; }
int dm_touch_undock(void) {   // 1: asked for, with the next frame
    if (!undock_ok() || dm_opmode() != 1 || touch_known() == 2) return 0;
    g_touch_asked = 1; return 1;
}
void dm_touch_frame(double now_ms, long picture, long scene) {   // each frame the game hands over (vka_present.c), one at a time
    static oe_touch t; static unsigned reads; static double small;
    if (g_touch_size) {
        enum { START_SMALL_MS = 10000 };   // (the logos may come in another size)
        if (dm_opmode()) { g_touch_size = 0; touch_note(1, &(long){0}); }   // the player docked it in the panel
        else if (picture <= 0) return;
        else if ((double)picture * 100 >= (double)g_touch_size * OT_PCT) small = 0;
        else if (!small) small = now_ms;
        else if (now_ms - small >= START_SMALL_MS) {
            g_touch_size = 0; small = 0; oe_state_set(1, -2, -1, 0); touch_note(1, &(long){0});
            LOG("oe: started in handheld mode for its touch, the game draws smaller than docked: docked again, as its next starts");
        }
        return;
    }
    int asked = atomic_exchange(&g_touch_asked, 0) && dm_opmode() == 1;
    if (t.st == OT_KEPT && dm_opmode()) { t.st = OT_NEVER; touch_note(1, &(long){0}); }   // docked in the panel: the next start is docked too
    if (t.st == OT_TRIAL && dm_opmode()) t.st = OT_DOCKED;   // the player chose a mode in the panel meanwhile
    switch (ot_frame(&t, now_ms, picture, scene, asked, dm_touch_hand_reads() != reads)) {
    case OT_GO: reads = dm_touch_hand_reads(); g_auto_open = 0; oe_state_set(0, -2, -1, 1); break;
    case OT_KEEP:
        LOG("oe: taps on the picture: the game takes touch in handheld mode and draws as large as before: it stays there (DM_TOUCH_DOCKED)");
        touch_note(1, &t.was[0][0]);
        if (!touch_known()) { g_touch_known = 1; front_touch_mode(1); }
        break;
    case OT_SMALLER:
        oe_state_set(1, -2, -1, 0); g_touch_known = 2; touch_note(2, &(long){0}); front_touch_mode(0);
        LOG("oe: taps on the picture: the game draws smaller in handheld mode: docked again, and taps change nothing from now on"); break;
    case OT_UNUSED:
        oe_state_set(1, -2, -1, 0); g_touch_known = 2; touch_note(2, &(long){0});
        LOG("oe: taps on the picture: the game does not read the touch screen in handheld mode either: docked again, and taps change nothing from now on"); break;
    }
}
static void auto_save(void) {
    const oa_size *k = &g_auto.k; int ok = auto_keep(dm_auto_hold(), k), news = k->px[0] != g_auto_kept.px[0] || k->px[1] != g_auto_kept.px[1] || k->set != g_auto_kept.set; g_auto_kept = *k;
    if (news || !ok) LOG("oe: picture %s, %s (3D scene pixels: Sharp %ld, Fast %ld, 0 not seen; DM_AUTO_MODE)%s", g_auto.fast ? "Fast" : "Sharp",
                         k->set ? "settled for every start" : oa_next(k, OE_SWITCH2) ? "the next start Fast" : "the next start Sharp", k->px[0], k->px[1], ok ? "" : ", could not be kept");
}
void dm_auto_frame(double now_ms, long scene) {
    if (!auto_open_now()) return;
    const oa_size *k = &g_auto.k; int go = oa_frame(&g_auto, now_ms, scene, OE_STICK, OE_SWITCH2 ? !!g_ntf_opmode | (g_ntf_gfxscale || g_ntf_perfmode) << 1 : 0);
    if (k->px[0] != g_auto_kept.px[0] || k->px[1] != g_auto_kept.px[1] || k->set != g_auto_kept.set) auto_save();
    if (go < 0) return;
    int hand = go && k->hand == 1; LOG("oe: picture %s from here on: its 3D scene is compared with the other size's", hand ? "Fast at the handheld scale" : go ? "Fast" : "Sharp");
    oe_state_set(!go, hand ? 0 : go ? 2 : 3, -1, 0);   // (the scales these start with: gfx_setting)
    if (hand) dm_oe_perfmode_notify();   // some games choose their sizes anew only at this one (Fortune's Weave)
}
void dm_auto_window(double gpu_ms, double asked_ms) {
    if (!auto_open_now()) return;
    oa_window(&g_auto, gpu_ms, asked_ms); if (g_auto.k.n >= g_auto_kept.n + 6) auto_save();   // (every half minute)
}
// The launcher's in-game panel (Game resolution while the game runs, Native.graphicsSet): the graphics scale, operation mode and graphics size of the choice's graphics_scale row
// (Profile.resolutionLive), set together with one round of notifications. scale -1 follows the mode and m -1 is the profile's op_mode: both -1 is what a start without the lines
// gives (Original without a row); a size of 0x0 is the game's own. nxhost_graphics_mode_set keeps the size (a launcher built before the size)
// hle_render.c: a render setting changed while the game runs; the game reads it in GetPerformanceMode, which notification 31 asks for
void dm_oe_perfmode_notify(void) { if (g_ntf_perfmode) mq_push(MSG_PERFMODE); }
__attribute__((visibility("default"))) void nxhost_graphics_mode_set(int scale, int m) {
    LOGQ(hle, "main: Game resolution from the launcher's in-game panel: graphics scale %d, operation mode %d (-1: the game's own)", scale, m);
    g_auto_open = 0; oe_state_set(m < 0 ? DM_GAME_OPMODE : m, scale < 0 ? 3 : scale, -1, 0);
}
__attribute__((visibility("default"))) void nxhost_graphics_set(int scale, int m, int w, int h) {
    LOGQ(hle, "main: Game resolution from the launcher's in-game panel: graphics scale %d, operation mode %d (-1: the game's own), graphics size %dx%d", scale, m, w, h);
    g_auto_open = 0; oe_state_set(m < 0 ? DM_GAME_OPMODE : m, scale < 0 ? 3 : scale, w > 0 && h > 0 ? (int64_t)w << 16 | h : 0, 0);
}
// The size the player chose for a game that draws below what its graphics scales give (DM_GRAPHICS_SIZE=<w>x<h>: the launcher passes its graphics_scale row's size; the in-game
// panel sets it live with the scale, nxhost_graphics_set). No Horizon query answers it: only a game's own size gate reads it (runtime/extras/mtf_size.c), and the gate never goes above the size the
// game picked itself. 0x0: the game's own. A change while the game runs posts 300 (the scale changed), which the game answers by sizing its scenes again
static _Atomic uint32_t g_gfx_size = UINT32_MAX;   // w << 16 | h; UINT32_MAX not read yet
static uint32_t gfx_size_parse(const char *e) {
    unsigned w, h; char end;
    if (!e || !*e) return 0;
    if (sscanf(e, "%ux%u%c", &w, &h, &end) != 2 || w < 64 || h < 64 || w > 7680 || h > 4320) { LOG("[RED] DM_GRAPHICS_SIZE=%s: must be <w>x<h> (64x64 to 7680x4320); the game's own size", e); return 0; }
    return w << 16 | h;
}
void dm_graphics_size(int *w, int *h) {
    uint32_t v = g_gfx_size;
    if (v == UINT32_MAX) {
        uint32_t want = gfx_size_parse(getenv("DM_GRAPHICS_SIZE")), exp = UINT32_MAX;
        if (want) LOGQ(hle, "oe: graphics size %ux%u for a game's size gate (DM_GRAPHICS_SIZE)", want >> 16, want & 0xffff);
        atomic_compare_exchange_strong(&g_gfx_size, &exp, want); v = g_gfx_size;
    }
    *w = (int)(v >> 16); *h = (int)(v & 0xffff);
}
static int gfx_size_store(int64_t v) {   // under g_state_lock (oe_state_set)
    int ow, oh; dm_graphics_size(&ow, &oh);
    if ((uint32_t)v == ((uint32_t)ow << 16 | (uint32_t)oh)) return 0;
    g_gfx_size = (uint32_t)v;
    LOGQ(hle, "oe: graphics size %dx%d → %ux%u (0x0: the game's own)", ow, oh, (unsigned)(v >> 16), (unsigned)(v & 0xffff));
    return 1;
}
// The frame length the game aims at (Switch 2 SDKs): oe::SetGraphicsTargetFrameRate maps up to 59 fps to mode 1, up to 119 to mode 2 and above to mode 3, SetGraphicsTargetFrameRateAuto
// to mode 0, and both call this, which locks the gs graphics server's context and sends it the mode. The host has no graphics server (nv::InitializeGraphics), so the context is null and
// the lock crashed: Hyrule Warriors: Age of Imprisonment sets 60 / its present interval at boot (main+0x1e5d244). The host paces by the window's present interval, so the mode is only noted
HLE_FORCE("_ZN2nn2gs3sdk26SetGraphicsFrameLengthModeENS1_23GraphicsFrameLengthModeE", "target frame length (Switch 2, gs): noted; the host paces by the present interval",
          void, h_gs_FrameLength, int mode) {
    static int last = -1; if (mode != last) { LOGQ(hle, "gs: graphics frame length mode %d (0 auto, 1 30 fps, 2 60 fps, 3 120 fps)", mode); last = mode; }
}
HLE_FORCE("_ZN2nn2oe27GetDefaultDisplayResolutionEPiS1_", "default display resolution: 1920x1080 docked, 1280x720 handheld", void, h_oe_DefRes, int *w, int *h) {
    int con = dm_sizemode() == 1; if (w) *w = con ? 1920 : 1280; if (h) *h = con ? 1080 : 720;
}
HLE_FORCE("_ZN2nn2oe38GetDefaultDisplayResolutionChangeEventEPNS_2os11SystemEventE", "default display resolution change event: signalled when the operation mode changes",
          void, h_oe_DefResEv, void *ev) {
    hle_bind_system_event(ev, 0);
    uint64_t binding = hle_system_event_binding(ev); int slot = -1;
    pthread_mutex_lock(&g_defres_lock);
    for (int i = 0; i < DEFRES_EV; i++) {
        if (g_defres[i].ev == ev) { slot = i; break; }
        if (slot < 0 && (!g_defres[i].ev || hle_system_event_binding(g_defres[i].ev) != g_defres[i].binding)) slot = i;   // free, or its event is gone
    }
    if (slot >= 0) { g_defres[slot].ev = ev; g_defres[slot].binding = binding; }
    else LOG("[RED] oe: more than %d default display resolution change events; the later ones are not signalled", DEFRES_EV);
    pthread_mutex_unlock(&g_defres_lock);
}
HLE_FORCE("_ZN2nn2oe40SendServerMaintenanceOverlayNotificationENS_4time9PosixTimeES2_", "server maintenance overlay (through am); the host has no system overlay", void, h_oe_MaintOverlay, int64_t a, int64_t b) { (void)a; (void)b; }
// apm performance configurations: Normal 0x00010000 (CPU 1020 / GPU 384 / EMC 1600 MHz, the handheld default), Boost 0x00010001 (GPU 768 MHz, the docked default)
HLE_FORCE("_ZN2nn2oe27GetPerformanceConfigurationENS0_15PerformanceModeE", "query the CPU/GPU clock config (through apm); reports the default for the mode", int, h_oe_GetPerfCfg, int mode) { return mode == 1 ? 0x00010001 : 0x00010000; }
HLE_FORCE("_ZN2nn2oe24SetAlbumImageOrientationENS_5album16ImageOrientationE", "screenshot orientation (through am); the host has no system screenshot", void, h_oe_AlbumOrient, int o) { (void)o; }
// The Great Ace Attorney Chronicles (SDK 10), first thing in nnMain (main+0x6b188c): the SDK's version asks am through the applet proxy the host never made (null read at sdk+0x338070)
HLE_FORCE("_ZN2nn2oe34DisableAlbumImageTakenNotificationEv", "screenshot-taken notifications (through am); the host takes no system screenshots", void, h_oe_AlbumNotifyOff, void) {}
// Enable uses the same am application proxy (SDK 13.3.5 sdk+0x36ec50); the host produces no system-album notifications.
// Xenoblade Chronicles 3 (SDK 12.3.9) enables this at main+0x127fac4;
// the SDK otherwise dereferences the absent am SelfController at sdk+0x33b0f0.
// As with Disable, there is no producer: the host has no Horizon album captures.
HLE_FORCE("_ZN2nn2oe33EnableAlbumImageTakenNotificationEv", "screenshot-taken notifications (through am); the host takes no system screenshots", void, h_oe_AlbumNotifyOn, void) {}
HLE_FORCE("_ZN2nn2oe24IsInStoreDemoModeEnabledEv", "retail store demo mode (through am); never", unsigned, h_oe_StoreDemo, void) { return 0; }
HLE_FORCE("_ZN2nn2oe27SetPerformanceConfigurationENS0_15PerformanceModeEi", "set the CPU/GPU clock config; the host does not scale clocks", void, h_oe_SetPerfCfg, int mode, int cfg) {
    LOGQ(hle, "oe::SetPerformanceConfiguration mode=%d cfg=%#x (ignored)", mode, cfg);
}
HLE_FORCE("_ZN2nn2oe27SetPerformanceConfigurationEi", "set the CPU/GPU clock config of the current mode; the host does not scale clocks", void, h_oe_SetPerfCfgCur, int cfg) {
    LOGQ(hle, "oe::SetPerformanceConfiguration cfg=%#x (ignored)", cfg);
}

// Scripted state changes (verify lifecycle / overheat downgrade / a graphics scale change without a window): DM_OE_SCRIPT="focus=3@10,focus=1@20,opmode=0@30,gscale=2@40" (second N;
// gscale=-1 follows the operation mode again); bg=1 / bg=0 run the whole background round trip (see script_bg); outh= / rscale= / quality= a render_cfg game's setting (hle_render.c)
// Time counts from the game's first notification fetch. Coexists with front end calls.
#include <unistd.h>
// bg=1 / bg=0: the whole "to background / back to foreground" sequence (resign active -> enter background; enter foreground -> become active).
// Used to reproduce "after going to the background and back" problems (audio take-over and resume, guest clock freeze, graphics suspend); to imitate the process being suspended as well, send dmhost SIGSTOP / SIGCONT between the two items
static void script_bg(int on) {
    if (on) { dm_focus_set(2); dm_focus_set(3); dm_audio_suspend(1); guest_clock_freeze_for(1, 1); dm_gfx_suspend(1); }
    else { dm_gfx_suspend(0); guest_clock_freeze_for(1, 0); dm_audio_suspend(0); dm_focus_set(2); dm_focus_set(1); }
}
static void *oe_script(void *arg) {
    char *buf = arg; uint64_t t0 = now_ns();
    for (char *save, *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char key[16]; int v; double at;
        if (sscanf(tok, "%15[a-z]=%d@%lf", key, &v, &at) != 3) die("DM_OE_SCRIPT entry '%s' should be key=value@seconds", tok);
        uint64_t due = t0 + (uint64_t)(at * 1e9), now = now_ns();
        if (due > now) usleep((useconds_t)((due - now) / 1000));
        if (!strcmp(key, "focus")) dm_focus_set(v);
        else if (!strcmp(key, "opmode")) dm_set_opmode(v);
        else if (!strcmp(key, "gscale")) oe_state_set(-1, v < 0 ? 3 : v, -1, g_in_hand);   // 0-2, or -1: follow the operation mode again
        else if (!strcmp(key, "gsize")) oe_state_set(-1, -2, v > 0 ? (int64_t)(v * 16 / 9) << 16 | v : 0, g_in_hand);   // a 16:9 graphics size by its height, 0: the game's own
        else if (!strcmp(key, "bg")) script_bg(v);
        else if (dm_render_script(key, v)) {}   // outh / rscale / quality: a render_cfg game's output height, render scale and graphics quality (hle_render.c)
        else die("DM_OE_SCRIPT unknown key '%s' (focus / opmode / gscale / gsize / bg / outh / rscale / quality)", key);
    }
    return NULL;
}
static void oe_script_start(void) {
    const char *e = getenv("DM_OE_SCRIPT"); if (!e) return;
    pthread_t th; if (pthread_create(&th, NULL, oe_script, strdup(e))) die("DM_OE_SCRIPT thread");
    pthread_detach(th);
}
static pthread_once_t g_oe_once = PTHREAD_ONCE_INIT;

HLE_FORCE("_ZN2nn2oe20GetCurrentFocusStateEv", "foreground / background state; the front end's dm_focus_set, out of focus while a library applet is open", int, h_oe_GetFocus, void) { return atomic_load(&g_seen); }
HLE_FORCE("_ZN2nn2oe20SetFocusHandlingModeENS0_17FocusHandlingModeE", "focus handling mode; 1 and 2 get focus notifications, 0 and 3 none (see g_focus_mode)", void, h_oe_SetFocusMode, int m) {
    atomic_store(&g_focus_mode, m); LOGQ(hle, "oe::SetFocusHandlingMode %d (%s)", m, focus_notifies() ? "focus notifications" : "suspended out of focus, no focus notifications");
}

// Notification: returns bool (w0), the host has no system notifications
HLE_FORCE("_ZN2nn2oe25TryPopNotificationMessageEPj", "system notification queue; front end state changes are queued", unsigned, h_oe_TryPopMsg, uint32_t *msg) {
    pthread_once(&g_oe_once, oe_script_start);
    pthread_mutex_lock(&g_mq_lock);
    int ok = g_mqn > 0;
    if (ok) { *msg = g_mq[g_mqh]; g_mqh = (g_mqh + 1) % MQ; g_mqn--; }
    pthread_mutex_unlock(&g_mq_lock);
    if (ok) LOGQ(hle, "oe notification popped by the game: %u", *msg);   // state changes are rare, printing each one does not flood the log
    mq_ev_sync();   // signalled again while notifications remain, cleared when the queue is empty (also a signal left behind by a pop that found it empty)
    return ok;
}
// The blocking form (Link's Awakening pops on a thread of its own, main+0xfa1ff8): the SDK's version waits on the system event oe::Initialize would have created,
// and the host's oe::Initialize is a no-op, so it aborted on an uninitialized event. Wait for the host queue instead, then take the message the Try path's way
HLE_WAIT(mq_wait, uint32_t, void) {
    regs[0] = regs[1] = 0;
    uint32_t m;
    for (;;) {
        hle_wait_enter(regs);
        while (!g_mqn) {
            dm_thread_native_wait(1);
            pthread_cond_wait(&g_mq_cond, &g_mq_lock);
            dm_thread_native_wait(0);
        }
        pthread_mutex_unlock(&g_mq_lock);
        thr_svc_leave();
        if (h_oe_TryPopMsg(&m)) return m;
        pthread_mutex_lock(&g_mq_lock);
    }
}
HLE_FORCE("_ZN2nn2oe22PopNotificationMessageEv", "system notification queue (blocking); waits on the host queue", uint32_t, h_oe_PopMsg, void) {
    pthread_once(&g_oe_once, oe_script_start);   // DM_OE_SCRIPT also for games that only pop this way (Mario Kart 8 Deluxe): the wait below reaches the Try path only once a notification is queued
    uint32_t m;
    for (;;) {
        pthread_mutex_lock(&g_mq_lock);
        if (!g_mqn) { __attribute__((musttail)) return mq_wait(); }
        pthread_mutex_unlock(&g_mq_lock);
        if (h_oe_TryPopMsg(&m)) return m;
    }
}
HLE_FORCE("_ZN2nn2oe27GetNotificationMessageEventEv", "notification event: the host's auto-clear SystemEvent, signalled while the queue holds notifications", void *, h_oe_GetMsgEv, void) {
    pthread_once(&g_oe_once, oe_script_start);   // DM_OE_SCRIPT also for games that wait on the event and pop only once it fires (Monster Hunter Rise)
    if (!atomic_load(&g_mq_ev_on)) { hle_bind_system_event(g_mq_ev, 1); atomic_store(&g_mq_ev_on, 1); mq_ev_sync(); }   // bound on the game's thread (it runs SDK code)
    return g_mq_ev;
}
// bool arguments: Switch callers do not extend them, declared as unsigned and only the low 8 bits are looked at
HLE_FORCE("_ZN2nn2oe28SetResumeNotificationEnabledEb", "resume notification switch: message 16 when the game runs again after a suspension (dm_focus_set)", void, h_oe_SetResumeNtf, unsigned on) { g_ntf_resume = on & 0xff; }
HLE_FORCE("_ZN2nn2oe42SetOperationModeChangedNotificationEnabledEb", "operation mode change notification switch", void, h_oe_SetOpModeNtf, unsigned on) { g_ntf_opmode = on & 0xff; }
HLE_FORCE("_ZN2nn2oe44SetPerformanceModeChangedNotificationEnabledEb", "performance mode change notification switch", void, h_oe_SetPerfModeNtf, unsigned on) { g_ntf_perfmode = on & 0xff; }

// The Horizon language code (nn::settings::LanguageCode, the 18 of nn::settings::Language, Polish and Thai) for a language tag: one of those codes in any letter case, or a BCP-47 style
// tag as a phone or a player writes it (fr-FR, de_DE, es-MX, pt-PT, zh-TW, zh-Hant-HK). A tag the console has no language for gets en-US, and 0 is returned (1 for a
// code it knows). Before, DM_LANG went to the game as typed, and fr-FR, which no game knows, fell back to the game's own first language (Japanese in Mario Kart World)
static int dm_lang_code(const char *tag, char out[8]) {
    char t[32] = {0}; size_t n = 0;
    for (; tag && tag[n] && n < sizeof t - 1; n++) t[n] = tag[n] == '_' ? '-' : (char)tolower((unsigned char)tag[n]);
    char lang[4] = {0}, script[5] = {0}, region[4] = {0};
    const char *p = t; int part = 0;
    while (*p) {   // the subtags: language, then a script (4 letters) and a region (2 letters or 3 digits), each optional
        const char *q = strchr(p, '-'); size_t len = q ? (size_t)(q - p) : strlen(p);
        if (part == 0) { if (len < 2 || len > 3) break; memcpy(lang, p, len); }
        else if (len == 4 && !script[0] && !region[0]) memcpy(script, p, 4);
        else if ((len == 2 || len == 3) && !region[0]) memcpy(region, p, len);
        part++; p += len; if (*p) p++;
    }
    const char *c = NULL;
    int r = !strcmp(region, "");
    if (!strcmp(lang, "ja")) c = "ja";
    else if (!strcmp(lang, "en")) c = r || !strcmp(region, "us") || !strcmp(region, "ca") || !strcmp(region, "ph") ? "en-US" : "en-GB";   // Horizon's two: American and British
    else if (!strcmp(lang, "fr")) c = !strcmp(region, "ca") ? "fr-CA" : "fr";
    else if (!strcmp(lang, "de")) c = "de";
    else if (!strcmp(lang, "it")) c = "it";
    else if (!strcmp(lang, "es")) c = r || !strcmp(region, "es") ? "es" : "es-419";   // Spain's, else Latin America's (es-MX, es-AR, es-US, es-419 ...)
    else if (!strcmp(lang, "nl")) c = "nl";
    else if (!strcmp(lang, "pt")) c = !strcmp(region, "br") ? "pt-BR" : "pt";
    else if (!strcmp(lang, "ru")) c = "ru";
    else if (!strcmp(lang, "ko")) c = "ko";
    else if (!strcmp(lang, "pl")) c = "pl";
    else if (!strcmp(lang, "th")) c = "th";   // Thai: after pl in the same SDK 21 table; Donkey Kong Bananza (1.1) carries THth messages   // Polish: SDK 21's settings table lists it after pt-BR; Ocarina of Time and Donkey Kong Bananza (1.1) carry EUpl messages
    else if (!strcmp(lang, "zh"))   // the script decides, else the region: Traditional for Taiwan, Hong Kong and Macao
        c = !strcmp(script, "hant") || (!script[0] && (!strcmp(region, "tw") || !strcmp(region, "hk") || !strcmp(region, "mo"))) ? "zh-Hant" : "zh-Hans";
    memset(out, 0, 8);
    strncpy(out, c ? c : "en-US", 7);
    return c != NULL;
}

// Whether the space separated list has the code
static int lang_listed(const char *list, const char *code) {
    size_t n = strlen(code);
    for (const char *p = list; *p; ) {
        while (*p == ' ') p++;   // NOLINT(clang-analyzer-security.ArrayBound): both loops stop at the zero byte
        const char *q = p; while (*q && *q != ' ') q++;   // NOLINT(clang-analyzer-security.ArrayBound): stops at the zero byte
        if ((size_t)(q - p) == n && !strncmp(p, code, n)) return 1;
        p = q;
    }
    return 0;
}

// The language a console gives a game: oe::GetDesiredLanguage returns one of the languages in the game's control data (its NACP), never the system's own when the game does not list it. A game
// handed a language it has no data for is on its own: Ocarina of Time, given Thai (the table of its message archives has THth, its romfs has no Mals/THth), crashed in its opening reading a resource
// that was not there (null object, main+0xa7ec18; issue #290; phone check of the link open). DM_LANGS, which the launcher reads from the game's control data, names what the game ships; a profile's `languages` wins (a .nup from elsewhere has no control data). The nearest
// listed one in the console's order for that language wins, else the first of the list.
// No list: no limit.
// The profile's list is `list`; the language in `code` is replaced when the list does not have it. Returns 1 when it was replaced
static int dm_lang_limit(const char *list, char code[8]) {
    if (!*list || lang_listed(list, code)) return 0;
    // The order for each language, the player's own first (ns' lists as yuzu worked them out, src/core/hle/service/ns/language.cpp, GPL-3.0-or-later; not checked on a console). A European gets British English
    // before American; every other language comes before the first of the game's list. Brazilian Portuguese is only in its own list: elsewhere it is that first one
    static const char *const order[] = {
        "en-US en-GB es-419 fr-CA fr de es it nl pt ru ja zh-Hans zh-Hant ko pl th", "en-GB en-US fr de es it nl pt ru es-419 fr-CA ja zh-Hans zh-Hant ko pl th",
        "ja en-US en-GB es-419 fr-CA fr de es it nl pt ru zh-Hans zh-Hant ko pl th", "fr fr-CA en-GB en-US de es it nl pt ru es-419 ja zh-Hans zh-Hant ko pl th",
        "de en-GB en-US fr es it nl pt ru es-419 fr-CA ja zh-Hans zh-Hant ko pl th", "es-419 es en-US en-GB pt fr-CA fr it de nl ru ja zh-Hans zh-Hant ko pl th",
        "es es-419 en-GB en-US fr de it nl pt ru fr-CA ja zh-Hans zh-Hant ko pl th", "it en-GB en-US fr de es nl pt ru es-419 fr-CA ja zh-Hans zh-Hant ko pl th",
        "nl en-GB en-US fr de es it pt ru es-419 fr-CA ja zh-Hans zh-Hant ko pl th", "fr-CA fr en-US en-GB es-419 es de it nl pt ru ja zh-Hans zh-Hant ko pl th",
        "pt pt-BR en-GB en-US fr de es it nl ru es-419 fr-CA ja zh-Hans zh-Hant ko pl th", "ru en-GB en-US fr de es it nl pt es-419 fr-CA ja zh-Hans zh-Hant ko pl th",
        "ko en-US en-GB es-419 fr-CA fr de es it nl pt ru ja zh-Hans zh-Hant pl th", "zh-Hant zh-Hans en-US en-GB ja es-419 fr-CA fr de es it nl pt ru ko pl th",
        "zh-Hans zh-Hant en-US en-GB ja es-419 fr-CA fr de es it nl pt ru ko pl th", "pt-BR pt es-419 en-US en-GB ja fr de es it nl fr-CA ru ko zh-Hans zh-Hant pl th",
        "th en-US en-GB ja fr de es it nl fr-CA ru ko zh-Hans zh-Hant pl", "pl en-US en-GB ja fr de es it nl fr-CA ru ko zh-Hans zh-Hant th"};
    char pick[8] = {0}; size_t own = strlen(code);
    for (unsigned i = 0; i < sizeof order / sizeof *order && !*pick; i++) {
        if (strncmp(order[i], code, own) || order[i][own] != ' ') continue;
        for (const char *p = order[i]; *p && !*pick; p += strspn(p, " ")) {
            size_t n = strcspn(p, " "); char c[8] = {0}; memcpy(c, p, n < 7 ? n : 7);
            if (lang_listed(list, c)) memcpy(pick, c, 8);
            p += n; }
    }
    if (!*pick) { const char *f = list + strspn(list, " "); size_t n = strcspn(f, " "); memcpy(pick, f, n < 7 ? n : 7); }
    memset(code, 0, 8); strncpy(code, pick, 7);
    return 1;
}

// The language the game is given: DM_LANG through dm_lang_code (en-US when unset), limited to the game's own languages (profile `languages`), logged once with what it was mapped from
static void dm_lang(char out[8]) {
    const char *e = getenv("DM_LANG");
    char asked[8];
    int ok = 1;
    if (!e || !*e) { memset(out, 0, 8); strcpy(out, "en-US"); }
    else ok = dm_lang_code(e, out);
    memcpy(asked, out, 8);
    const char *has = DM_GAME_LANGUAGES[0] ? DM_GAME_LANGUAGES : getenv("DM_LANGS");
    if (!has) has = "";
    int limited = dm_lang_limit(has + strspn(has, " "), out);
    static int once;
    if (!once++) {
        if (e && *e && !ok) LOG("[RED] DM_LANG=%s: no console language for it: en-US (the codes: ja, en-US, en-GB, fr, fr-CA, de, it, es, es-419, nl, pt, pt-BR, ru, ko, zh-Hans, zh-Hant, pl, th)", e);
        else if (e && *e && strcmp(e, asked)) LOGQ(hle, "language: DM_LANG=%s is %s", e, asked);
        if (limited) LOGQ(hle, "language: the game has no %s (its languages: %s): %s, as a console gives a game only a language it lists", asked, has, out);
    }
}

// nn::settings::LanguageCode = struct { char string[8]; }, 8 bytes returned by value in x0
HLE_FORCE("_ZN2nn2oe18GetDesiredLanguageEv", "system language query; value from DM_LANG", uint64_t, h_oe_GetLang, void) {
    char code[8];
    dm_lang(code);
    uint64_t v; memcpy(&v, code, 8);
    return v;
}

// The console's region (Animal Crossing: New Horizons 3.0.3): the SDK asks settings::system::GetRegionCode, which reaches set:sys. A region that fits the language the game is given:
// 0 Japan, 1 the Americas, 2 Europe, 4 Hong Kong / Taiwan / Korea (nn::settings::system::RegionCode; 3 Australia and 5 China are left out, no language points at them alone)
HLE_FORCE("_ZN2nn2oe13GetRegionCodeEv", "console region (set:sys); from DM_LANG", int, h_oe_GetRegion, void) {
    char e[8]; dm_lang(e);
    int r = !strncmp(e, "ja", 2) ? 0 : !strncmp(e, "ko", 2) || !strncmp(e, "zh", 2) ? 4 : !strcmp(e, "en-US") || !strcmp(e, "fr-CA") || !strcmp(e, "es-419") || !strcmp(e, "pt-BR") ? 1 : 2;
    static int once; if (!once++) LOGQ(hle, "oe::GetRegionCode: %d for language %s", r, e);
    return r;
}

// Whether the console limits the game's own language choice: the SDK asks the am session at vtable +0x238, which the host does not open (oe::Initialize). Hyrule Warriors:
// Age of Imprisonment asks at boot (main+0x1af4504), after picking its language from GetDesiredLanguage. The host's language is DM_LANG alone and limits nothing
HLE_FORCE("_ZN2nn2oe26IsLanguageSelectionLimitedEv", "language selection limit (through am): none", unsigned, h_oe_LangLimited, void) { return 0; }

// nn::util::Uuid 16 bytes: a fixed local value (only used to tell devices apart locally, networking is cut)
HLE_FORCE("_ZN2nn2oe17GetPseudoDeviceIdEPNS_4util4UuidE", "pseudo device ID; a fixed host value", void, h_oe_GetDevId, uint8_t *uuid) {
    static const uint8_t k[16] = {0x78, 0x62, 0x6c, 0x00, 0x53, 0x57, 0x4e, 0x41, 0x54, 0x49, 0x56, 0x45, 0x31, 0x30, 0x30, 0x31};
    memcpy(uuid, k, 16);
}

HLE_FORCE("_ZN2nn2oe40SendServerMaintenanceOverlayNotificationENS_4time9PosixTimeE", "server maintenance overlay without an end time; the host has no system overlay", void, h_oe_MaintOverlay1, int64_t a) { (void)a; }

// ---- Calls that reach the am services through the SDK's own code: the host opens none, so each of these read a null object ----
// Sections and switches of system features the host does not have (the recording of the last 30 seconds, HOME and capture button handling, auto-dimming, the TV's power, wireless priority): nothing to do
#define OE_NOTHING(mangled, cname) HLE_FORCE(mangled, "a system feature the host does not have (through am): nothing to do", void, cname, void) {}
OE_NOTHING("_ZN2nn2oe25BeginMediaPlaybackSectionEv", h_oe_No_BeginMediaPlaybackSection)
OE_NOTHING("_ZN2nn2oe23EndMediaPlaybackSectionEv", h_oe_No_EndMediaPlaybackSection)
OE_NOTHING("_ZN2nn2oe22PauseGamePlayRecordingEv", h_oe_No_PauseGamePlayRecording)
OE_NOTHING("_ZN2nn2oe24RestartGamePlayRecordingEv", h_oe_No_RestartGamePlayRecording)
OE_NOTHING("_ZN2nn2oe35BeginBlockingHomeButtonShortPressedEv", h_oe_No_BeginBlockingHomeButtonShortPressed)
OE_NOTHING("_ZN2nn2oe35BeginBlockingHomeButtonShortPressedENS_8TimeSpanE", h_oe_No_BeginBlockingHomeButtonShortPressedFor)
OE_NOTHING("_ZN2nn2oe33EndBlockingHomeButtonShortPressedEv", h_oe_No_EndBlockingHomeButtonShortPressed)
OE_NOTHING("_ZN2nn2oe38BeginHandlingCaptureButtonShortPressedEv", h_oe_No_BeginHandlingCaptureButtonShortPressed)
OE_NOTHING("_ZN2nn2oe36EndHandlingCaptureButtonShortPressedEv", h_oe_No_EndHandlingCaptureButtonShortPressed)
OE_NOTHING("_ZN2nn2oe18ReportUserIsActiveEv", h_oe_No_ReportUserIsActive)
OE_NOTHING("_ZN2nn2oe26ReportUserIsActiveInternalEv", h_oe_No_ReportUserIsActiveInternal)
OE_NOTHING("_ZN2nn2oe20SetAudioOutputPolicyENS0_17AudioOutputPolicyE", h_oe_No_SetAudioOutputPolicy)
OE_NOTHING("_ZN2nn2oe21SetExpectedThemeColorENS0_14ThemeColorTypeE", h_oe_No_SetExpectedThemeColor)
OE_NOTHING("_ZN2nn2oe23SetWirelessPriorityModeENS0_20WirelessPriorityModeE", h_oe_No_SetWirelessPriorityMode)
OE_NOTHING("_ZN2nn2oe27SetTvPowerStateMatchingModeENS0_24TvPowerStateMatchingModeE", h_oe_No_SetTvPowerStateMatchingMode)
OE_NOTHING("_ZN2nn2oe31SetRtcModeChangedMessageEnabledEb", h_oe_No_SetRtcModeChangedMessageEnabled)
OE_NOTHING("_ZN2nn2oe20SetupGpuErrorHandlerEv", h_oe_No_SetupGpuErrorHandler)
OE_NOTHING("_ZN2nn2oe29SetDelayTimeToAbortOnGpuErrorENS_8TimeSpanE", h_oe_No_SetDelayTimeToAbortOnGpuError)
OE_NOTHING("_ZN2nn2oe33SuppressDisablingSleepTemporarilyENS_8TimeSpanE", h_oe_No_SuppressDisablingSleepTemporarily)
OE_NOTHING("_ZN2nn2oe20NotifyRunningForTestEv", h_oe_No_NotifyRunningForTest)
HLE_FORCE("_ZN2nn2oe38SetHidInputMagnificationForApplicationERKNS0_10LayoutRectE", "input magnification: the front end maps touches to the whole picture", void, h_oe_HidMagnify, const void *rect) { (void)rect; }
#define OE_ANSWER(mangled, cname, why, v) HLE_FORCE(mangled, why, unsigned, cname, void) { return v; }
OE_ANSWER("_ZN2nn2oe28IsGamePlayRecordingSupportedEv", h_oe_RecSupported, "recording of the last 30 seconds: not supported", 0)
OE_ANSWER("_ZN2nn2oe27IsApplicationLicenseLimitedEv", h_oe_LicLimited, "trial license: never, the game is the full one", 0)
OE_ANSWER("_ZN2nn2oe32GetLimitedApplicationLicenseTypeEv", h_oe_LicType, "trial license: none", 0)
OE_ANSWER("_ZN2nn2oe14IsSleepEnabledEv", h_oe_SleepOn, "console sleep: enabled, as a console's default", 1)
OE_ANSWER("_ZN2nn2oe26IsDisablingSleepSuppressedEv", h_oe_SleepSupp, "sleep suppression: none", 0)
HLE_FORCE("_ZN2nn2oe15ExitApplicationEv", "the game's own exit: the host ends cleanly; never returns", void, h_oe_Exit, void) {
    LOG("oe::ExitApplication: the game ends itself");
    dm_exit_answered();
    kill(getpid(), SIGTERM);
    for (;;) pause();   // as RequestToRelaunchApplication
}
HLE_FORCE("_ZN2nn2oe17GetDeviceNickNameEPNS0_14DeviceNickNameE", "the console's name (set:sys), 128 bytes of UTF-8", void, h_oe_NickName, char *name) { memset(name, 0, 128); strcpy(name, "Nintendo Switch"); }
