// Host front end.
#pragma once
#include <stdlib.h>
static inline void front_hud_env(void) {
    const char *e = getenv("DM_METAL_HUD");
    if (!e || !atoi(e)) return;
    setenv("MTL_HUD_ENABLED", "1", 0);
    setenv("MTL_HUD_HIDE_METALFX_METRICS", "1", 0);
}
// Run the guest: with a window the guest runs on its own thread and the main thread belongs to the system UI; without a window it runs directly on the current thread.
void front_run(void (*guest)(void));
void *front_metal_layer(void);
// The highest refresh rate of the window's screen in Hz, 0 = not known. Any thread
int front_screen_max_fps(void);
// Whether the window's current screen mode supports variable refresh. Any thread
int front_screen_variable_refresh(void);
void front_screen_match(int fps);
void front_progress(const char *title, long done, long total);
#include <stdint.h>
// Text input box (for the software keyboard swkbd): the main thread shows a native input box and the calling thread blocks until the user confirms / cancels.
// All text is UTF-8; max_chars is the maximum character count (0 = unlimited, only a hint for the front end; truncation is done uniformly by the caller hle_swkbd.c in UTF-16 units).
// Confirm returns 1 and writes the result into out (including the terminating 0); cancel returns 0;
// with no window nothing is shown and -1 is returned.
// A web page of the game's own (hle_offline.c): kind 1 of its HtmlDocument content, 2 of its LegalInformation, path as the game gave it. Returns once it is closed, with the console's
// exit reason (nn::web: 0 X, 1 B, 3 a link to localhost, whose address is in url); link_ends 0 = such a link does not close it. -1: this host shows no pages, or the game has none here
int front_web_page(int kind, const char *path, int link_ends, char *url, int url_cap);
int front_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap);
enum { SWKBD_DIGITS = 1, SWKBD_PASSWORD = 2, SWKBD_LINES = 4, SWKBD_US_KEYS = 8 };   // g_swkbd_kind (hle_swkbd.c): digits (extra keys in bits 8-15 and 16-23), hidden text, line breaks, US keys only
extern int g_swkbd_kind;
// User selector (nn::account::ShowUserSelector, hle_account.c): the front end shows the n users' names (UTF-8), offered[i] = whether user i may be picked (the game leaves
// some out), def = the preselected user; the calling thread blocks until one is picked. The picked index, -1 for a cancel, -2 when the front end has no picker (the host
// then takes the preselected user). Android: the launcher's picker (front_android.c); elsewhere a weak default returns -2
int front_user_select(const char *const *names, const int *offered, int n, int def);
// Controller applet (nn::hid::ShowControllerSupport, hle_hid.c): the front end shows the join screen for the game's argument (pad_join.h: ctrl_arg) and the calling thread
// blocks until it ends; the joined controllers are then the game's players (dm_pad_players). 1 OK with *count players, 0 canceled, -2 when the front end has no join screen
// (the host then answers at once with the controllers already connected). Android: the launcher's screen (front_android.c); elsewhere a weak default returns -2
int front_controller_support(const void *arg, int *count);   // arg: a const ctrl_arg *

// Early start of host loading (main.c): reading the NSO / relocation / forced takeover / prefetch start are moved to a background thread, in parallel with the front end;
// the dm_main / main called afterwards waits for it to finish. For call timing and preconditions see the comments in main.c (set DM_ROMFS and the other environment variables and the cwd first; arguments identical item by item to those of the later main).
void dm_host_preload_start(int argc, char **argv);

// Touchscreen (implemented by the host's hle_touch.c): whenever the set of touch points changes (down / move / up / cancel) the whole set is pushed once; n = 0 = all lifted.
// id = finger slot number 0–15 (the lowest free slot on down, unchanged until up; used directly as finger_id); x / y = normalized coordinates [0,1) on the output frame, origin at top left.
// The host converts to the panel coordinates the game reads, 1280x720 (x·1280, y·720), and latches short taps (a down and up between two reads is reported at least once). May be called from any thread.
typedef struct { uint32_t id; float x, y; } dm_touch;
void dm_touch_set(const dm_touch *t, int n);
void dm_touch_tapped(void);   // two taps in a row on the picture, away from every control: can take a docked game to handheld mode (hle_hid.c)
void dm_touch_frame(double now_ms, long picture, long scene);   // each frame the game hands over: whether that was right (hle_oe.c)
void front_touch_mode(int in_hand);   // tell the player, once a game: 1 the game is in handheld mode now for its touch controls, 0 it takes touch there only and draws smaller, so it stays docked
void dm_touch_script(const dm_touch *t, int n);   // scripted touches (DM_KEYS, DM_CTL; hle_hid.c): as dm_touch_set, but never recorded by DM_REC

// Save not written (called by the host's hle_fs.c; the default weak implementation only logs).
// Timing: when a save write fails (disk full etc.) within one of the game's save transactions (between two Commits), so that this Commit is refused and the previously committed save is unchanged, it is called once per refused transaction;
// the next transaction that succeeds commits as usual, and the front end need not do any recovery. err = the first failing errno (ENOSPC = 28 means out of space). Called on the game thread; the front end switches to the main thread itself and must not block
void front_save_failed(int err);
// The error applet (nn::err, hle_err.c): the error's code as the title ("" none) and the game's own text (UTF-8, "" none); the calling thread waits until the player closes it.
// 1 closed, -1 nothing shown (no window, or a front end without it: the weak default)
int front_message(const char *title, const char *text);
