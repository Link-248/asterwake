// What the Android launcher calls in libnxhost.so: its dialogs over the game, the Activity's lifecycle, audio and the frame rate cap; input is in input/input_android.h
// (platform/android/PORTING.md, "Launcher interface"). Every function may be called from any thread, before or after nxhost_main has started
#pragma once
#include "input/input_android.h"

// ---- Text input (the keyboard applet) ----
// Optional. The host calls fn from the guest thread that opened the keyboard (not attached to the VM) and that thread waits until fn returns: the launcher shows its input box
// over the game and returns 1 with the confirmed text in out (UTF-8, at most out_cap bytes with the terminating 0), or 0 for cancel. title / sub / guide / initial are UTF-8
// (any of them may be empty); max_chars 0 = no limit (the host cuts the text to the limit in UTF-16 units either way), min_chars 0 = an empty text is accepted.
// Without a callback the applet takes its no-window path (cancel). While fn runs the pads and touches the game saw are let go and no input reaches it
typedef int (*nxhost_text_input_fn)(void *ctx, const char *title, const char *sub, const char *guide, const char *initial, int max_chars, int min_chars, char *out, int out_cap);
NXHOST_API void nxhost_text_input_callback(nxhost_text_input_fn fn, void *ctx);
// What the box takes, asked from fn: 1 digits only (and up to two more ASCII keys, in bits 8-15 and 16-23), 2 a password (hidden), 4 line breaks, 8 US keys only
NXHOST_API int nxhost_text_input_kind(void);
// Host-internal (front_android.c): asks the callback (-1 without one), with the input held around it
int android_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, int min_chars, char *out, int out_cap);
// The user selector (nn::account::ShowUserSelector): fn shows the launcher's picker over the game with the n users' names (UTF-8), offered[i] = whether user i may be
// picked, def = the preselected user, and returns the picked index or -1 for a cancel. Without a callback the host takes the preselected user. The input is held as for text
typedef int (*nxhost_user_select_fn)(void *ctx, const char *const *names, const int *offered, int n, int def);
NXHOST_API void nxhost_user_select_callback(nxhost_user_select_fn fn, void *ctx);
int android_user_select(const char *const *names, const int *offered, int n, int def);   // host-internal (front_android.c): -2 without a callback
// The game's own web pages (nn::web::ShowOfflineHtmlPage): fn shows the page over the game and returns once it is closed, as front_web_page says (front.h); -1 when it cannot
typedef int (*nxhost_web_page_fn)(void *ctx, int kind, const char *path, int link_ends, char *url, int url_cap);
NXHOST_API void nxhost_web_page_callback(nxhost_web_page_fn fn, void *ctx);
int android_web_page(int kind, const char *path, int link_ends, char *url, int url_cap);   // host-internal (front_android.c)
// Messages over the game, called from a guest thread. NXHOST_MESSAGE_ERROR: the game's error applet, title its code and text its own message (UTF-8, either may be empty); fn returns
// once the player has closed it, and the input is held as for text. The two save kinds: a save was not written, the storage full or another reason; title and text are empty, and fn
// returns at once. Without a callback nothing is shown
enum { NXHOST_MESSAGE_ERROR = 0, NXHOST_MESSAGE_SAVE_FULL = 1, NXHOST_MESSAGE_SAVE_FAILED = 2, NXHOST_MESSAGE_TOUCH_ON = 3, NXHOST_MESSAGE_TOUCH_SMALLER = 4 };   // TOUCH_*: front_touch_mode (front.h)
typedef void (*nxhost_message_fn)(void *ctx, int kind, const char *title, const char *text);
NXHOST_API void nxhost_message_callback(nxhost_message_fn fn, void *ctx);
int android_message(int kind, const char *title, const char *text);   // host-internal (front_android.c): 1, or -1 without a callback

// ---- Lifecycle ----
// event: 0 onPause, 1 onStop, 2 onStart (after onStop), 3 onResume, 4 pause, 5 continue, 6 process stopping, 7 the player's Stop
// (before the end, off the UI thread: returns once the game may be ended, at once unless it is inside an exit request section, dm_exit_request). The app is suspended while it is stopped (1 until 2) or paused (4 until 5):
// audio suspended, the guest clock frozen, the graphics drained and gated, the guest threads stopped at their next SVC (dm_guest_suspend), the game told Background; it
// comes back OutOfFocus and InFocus once resumed (3). Each change of suspension logs a "[lifecycle] …" line with the threads' CPU since the last one. Audio focus loss (AUDIOFOCUS_LOSS / LOSS_TRANSIENT) is an interruption: nxhost_audio_interrupt(true), and false when focus comes back;
// with Play with other apps' sound on the game holds no focus, and a phone call's audio mode is the interruption instead (AudioFocus.interrupts)
// The UI posts 0 through 5 in order. A caller off the UI thread waits for its change, including the final cache save.
NXHOST_API void nxhost_lifecycle(int event);
// Whether the game is paused (4 until 5), whatever the screen: a game screen created again while the game runs (the activity recreated) shows the pause it finds
NXHOST_API int nxhost_paused(void);
NXHOST_API void nxhost_audio_interrupt(bool on);
// The audio device changed (AudioDeviceCallback: headphones in or out); the streams are opened again on the new route. The host also notices a disconnected stream by itself
NXHOST_API void nxhost_audio_route_changed(void);
// The app's volume (0 muted to 1 full) on every output, live from the in-game panel's slider (hle_audio.c dm_audio_set_volume); DM_AUDIO_VOLUME sets it at start
NXHOST_API void nxhost_audio_volume(float gain);
// ---- Frame rate cap (the in-game panel) ----
// fps: 0 = the game's own frame rate, else 15, 20, 30, 40, 45 or 60, applied while the game runs (hle_fpslock.c dm_fps_target_set); DM_FPS_TARGET sets it at start.
// The status fills buf with "<cap> <rates> <the game's frame rate now>": the cap in effect, the caps this game's limiters hold (a bit each for 15, 20, 30, 40, 45, 60;
// 0 = none, the game keeps its own frame rate) and the rate the game presents at; returns the cap
NXHOST_API void nxhost_fps_cap_set(int fps);
NXHOST_API int nxhost_fps_cap_status(char *buf, int n);
// Logs which decoders the phone has for H.264, HEVC, VP8, VP9, AV1 and AAC (AMediaCodec_createDecoderByType), for a bring-up log
NXHOST_API void nxhost_codecs_log(void);
