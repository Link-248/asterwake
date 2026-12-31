// The launcher's dialogs over the game (launcher.h): the keyboard's input box, the user selector, the game's web pages and its messages. The calling guest thread waits for each
#include "guest/hle.h"
#include "base/front.h"
#include "launcher.h"
#include <stdatomic.h>
#include <pthread.h>

// ---- Text input: the launcher's input box for the keyboard applet (front_text_input) ----
// The box takes the window's focus, so the game screen never gets the key-up of the pad button or the touch-up of the tap that opened it: everything the game saw held
// is let go when the box comes up, and pad and touch events are dropped until it goes, so nothing
// stays pressed and nothing typed or pressed in the box reaches the game. The guest clock keeps running, as on the Switch (hle_swkbd.c)
static nxhost_text_input_fn _Atomic g_ti_fn; static void *_Atomic g_ti_ctx;
void nxhost_text_input_callback(nxhost_text_input_fn fn, void *ctx) {
    atomic_store(&g_ti_ctx, ctx); atomic_store(&g_ti_fn, fn);
    LOGQ(input, "input: the keyboard applet goes to the launcher's input box%s", fn ? "" : " (none: cancel)");
}
int nxhost_text_input_kind(void) { return g_swkbd_kind; }
int android_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, int min_chars, char *out, int out_cap) {
    nxhost_text_input_fn fn = atomic_load(&g_ti_fn);
    if (!fn) return -1;
    nxin_hold(1);
    int r = fn(atomic_load(&g_ti_ctx), title ? title : "", sub ? sub : "", guide ? guide : "", initial ? initial : "", max_chars, min_chars, out, out_cap);
    nxin_hold(0);
    if (r > 0 && out_cap > 0) out[out_cap - 1] = 0;
    return r > 0 ? 1 : 0;
}
// ---- User selector: the launcher's picker (front_user_select), the input held around it as for the input box ----
static nxhost_user_select_fn _Atomic g_us_fn; static void *_Atomic g_us_ctx;
void nxhost_user_select_callback(nxhost_user_select_fn fn, void *ctx) {
    atomic_store(&g_us_ctx, ctx); atomic_store(&g_us_fn, fn);
    LOGQ(input, "input: the user selector goes to the launcher's picker%s", fn ? "" : " (none: the preselected user)");
}
int android_user_select(const char *const *names, const int *offered, int n, int def) {
    nxhost_user_select_fn fn = atomic_load(&g_us_fn);
    if (!fn) return -2;
    nxin_hold(1);
    int native = nxin_native_wait();
    if (native) dm_thread_native_wait(1);
    int r = fn(atomic_load(&g_us_ctx), names, offered, n, def);
    if (native) dm_thread_native_wait(0);
    nxin_hold(0);
    return r;
}

// ---- The game's own web pages: the launcher's viewer (front_web_page), the input held around it as for the user selector ----
static nxhost_web_page_fn _Atomic g_wp_fn; static void *_Atomic g_wp_ctx;
void nxhost_web_page_callback(nxhost_web_page_fn fn, void *ctx) { atomic_store(&g_wp_ctx, ctx); atomic_store(&g_wp_fn, fn); }
int android_web_page(int kind, const char *path, int link_ends, char *url, int url_cap) {
    nxhost_web_page_fn fn = atomic_load(&g_wp_fn);
    if (!fn) return -1;
    nxin_hold(1);
    int native = nxin_native_wait();
    if (native) dm_thread_native_wait(1);
    int r = fn(atomic_load(&g_wp_ctx), kind, path, link_ends, url, url_cap);
    if (native) dm_thread_native_wait(0);
    nxin_hold(0);
    return r;
}

// ---- Messages over the game (front_message, front_save_failed) ----
static nxhost_message_fn _Atomic g_msg_fn; static void *_Atomic g_msg_ctx;
void nxhost_message_callback(nxhost_message_fn fn, void *ctx) { atomic_store(&g_msg_ctx, ctx); atomic_store(&g_msg_fn, fn); }
int android_message(int kind, const char *title, const char *text) {
    nxhost_message_fn fn = atomic_load(&g_msg_fn);
    if (!fn) return -1;
    if (kind == NXHOST_MESSAGE_ERROR) nxin_hold(1);
    fn(atomic_load(&g_msg_ctx), kind, title, text);
    if (kind == NXHOST_MESSAGE_ERROR) nxin_hold(0);
    return 1;
}
