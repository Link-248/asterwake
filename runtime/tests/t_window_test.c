// The window test (window_test.c) through the real keyboard and error take-overs, with a player's answers from here: what it asks for reaches the front end, and the game's text check runs.
// The controller screen and the program calls are stand-ins, which only check the arguments
#include "shell/window_test.c"
#include "base/front.h"
#include <assert.h>
static const char *g_answers[8]; static int g_at, g_boxes, g_errors; static char g_title[64], g_note[256], g_start[64], g_text[256];
int dm_sdk_major(void) { return 20; }
__thread dm_guest_local_memory dm_guest_local;
int dm_guest_copy_checked(uint64_t a, void *l, size_t n, int w, const dm_guest_local_memory *t) { (void)a; (void)l; (void)n; (void)w; (void)t; return -1; }
int dm_kbd_press(int c) { (void)c; return 1; }
void dm_applet_enter(const char *n) { (void)n; }
void dm_applet_leave(void) {}
uint64_t now_ns(void) { return 0; }
void *guest_sym(const char *n) { (void)n; return NULL; }
void guest_clock_freeze_for(int why, int on) { (void)why; (void)on; }
void dm_thread_native_wait(int e) { (void)e; }
int front_message(const char *t, const char *x) { g_errors++; snprintf(g_title, sizeof g_title, "%s", t); snprintf(g_text, sizeof g_text, "%s", x); return 1; }
int front_text_input(const char *t, const char *s, const char *g, const char *i, int m, char *o, int c) {
    (void)g; (void)m; g_boxes++; snprintf(g_title, sizeof g_title, "%s", t); snprintf(g_note, sizeof g_note, "%s", s); snprintf(g_start, sizeof g_start, "%s", i);
    const char *a = g_answers[g_at++]; if (!a) return 0; snprintf(o, (size_t)c, "%s", a); return 1;
}
static int g_ctrl, g_exec = -9; static size_t g_param;
HLE_FORCE("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", "test", Result, t_ctrl, int32_t *info, const uint8_t *a) {
    assert(a[0] == 1 && a[1] == 4 && a[0x27] == 1 && !strcmp((const char *)a + 0x28 + 0x81, "Player two's text")); info[0] = 2; g_ctrl++; return RES_OK; }
HLE_FORCE("_ZN2nn2oe14ExecuteProgramEiPKvm", "test", void, t_exec, int i, const void *p, size_t n) { (void)p; g_exec = i; g_param = n; }
HLE_FORCE("_ZN2nn2oe14RestartProgramEPKvm", "test", void, t_restart, const void *p, size_t n) { (void)p; g_exec = -1; g_param = n; }
static void open_(const char *w) { g_at = g_boxes = 0; window_run(strdup(w)); }
int main(void) {
    unsetenv("DM_KBD"); unsetenv("DM_KEYS"); unsetenv("DM_CTL"); unsetenv("DM_UNATTENDED");
    g_answers[0] = "bad"; g_answers[1] = "ask"; g_answers[2] = "ask"; open_("keyboard");
    assert(g_boxes == 3 && !strcmp(g_title, "Window test") && !strcmp(g_note, "Really ask? OK again means yes.") && !strcmp(g_start, "ask"));
    g_answers[0] = NULL; open_("lines"); assert(g_boxes == 1 && !strcmp(g_start, "Link"));
    g_answers[0] = "1234"; open_("number"); assert(g_boxes == 1 && !strcmp(g_start, "12"));
    open_("error"); assert(g_errors == 1 && !strcmp(g_title, "1234") && strstr(g_text, "The game's own message.\n\nIts details:\nline two."));
    open_("code"); assert(g_errors == 2 && !strcmp(g_title, "2002-0001"));
    open_("controllers"); assert(g_ctrl == 1);
    open_("restart"); assert(g_exec == -1 && g_param == 12);
    open_("program3"); assert(g_exec == 3);
    open_("nonsense"); puts("window test: ok"); return 0;
}
