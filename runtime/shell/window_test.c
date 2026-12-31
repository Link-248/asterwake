// DM_TEST_WINDOW (Android, DM_DEVTOOLS=1, through the live control): opens a system window over whatever game runs, through the same take-over a game's own call reaches, and logs the
// answer. Few games open these windows, and none early, so without it each phone check needs a game that gets there. The arguments are made here from the documented layouts
// (hle_swkbd.c, hle_err.c, pad_join.h), so what it cannot show is a game whose SDK lays them out differently
#include "guest/hle.h"
#include "input/dm_input.h"

enum { KBD_ARG = 0x600, KBD_WORK = 0x400, ERR_ARG = 0x1014, CTRL_ARG = 0x430, CTRL_CODE = 3 };

static void *takeover(const char *name) {
    unsigned long sz; const hle_force_ent *t = plat_table("swforce", &sz);
    for (size_t i = 0; t && i < sz / sizeof *t; i++) if (!strcmp(t[i].name, name)) return t[i].fn;
    LOG("[RED] window test: no take-over %s", name); return NULL;
}
static void put16(uint8_t *at, const char *s) { for (uint16_t c; (c = (uint8_t)*s); s++, at += 2) memcpy(at, &c, 2); }
static void put32(uint8_t *at, uint32_t v) { memcpy(at, &v, 4); }

// The game's look at the text (SetTextCheckCallback): refuses "bad" with a message, asks about "ask", accepts the rest
static int text_check(uint16_t *msg, uint64_t *len, void *string) {
    char *text; memcpy(&text, string, 8);
    const char *m = !strcmp(text, "bad") ? "The word bad is refused." : !strcmp(text, "ask") ? "Really ask? OK again means yes." : "";
    // the message is read in the same encoding as the text: UTF-8 here
    strcpy((char *)msg, m); *len = strlen(m);
    return !strcmp(text, "bad") ? 1 : !strcmp(text, "ask") ? 2 : 0;
}
static void keyboard(const char *what) {
    Result (*show)(void *, const void *) = (Result (*)(void *, const void *))takeover("_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE"); if (!show) return;
    static _Alignas(8) uint8_t arg[KBD_ARG], work[KBD_WORK]; static char text[0x7d4]; memset(arg, 0, sizeof arg); memset(work, 0, sizeof work);
    int number = !strcmp(what, "number"), password = !strcmp(what, "password"), lines = !strcmp(what, "lines");
    put16(arg + 0x24, "Window test"); put16(arg + 0xa6, number ? "2 to 6 digits" : "3 to 12 characters; bad is refused, ask is asked about"); put16(arg + 0x1a8, "type here");
    if (number) { put32(arg, 1); arg[0x16] = '-'; arg[0x18] = '.'; }
    put32(arg + 0x3ac, number ? 6 : lines ? 200 : 12); put32(arg + 0x3b0, number ? 2 : 3);
    put32(arg + 0x3b4, (uint32_t)password); put32(arg + 0x3b8, (uint32_t)lines); arg[0x3bc] = (uint8_t)lines; arg[0x3bd] = 1;   // password, several lines, line breaks, UTF-8
    const char *start = number ? "12" : password ? "" : "Link";
    put16(work + 0x14, start); put32(arg + 0x3c0, 0x14); put32(arg + 0x3c4, (uint32_t)strlen(start));
    int sdk = dm_sdk_major(); uint8_t *w = work; memcpy(arg + (sdk >= 18 ? 0x518 : sdk >= 3 && sdk <= 5 ? 0x400 : 0x4d0), &w, 8);
    if (!number && !password && !lines) { int (*fn)(uint16_t *, uint64_t *, void *) = text_check; arg[0x3d0] = 1; memcpy(arg + 0x3d8, &fn, 8); }
    struct { char *p; uint64_t cap; } out = {text, sizeof text}; memset(text, 0, sizeof text);
    Result r = show(&out, arg);
    LOG("window test: %s answers %#x, text '%s'", what, r, text);
}
static void error_window(void) {
    void (*show)(const uint8_t *) = (void (*)(const uint8_t *))takeover("_ZN2nn3err20ShowApplicationErrorERKNS0_19ApplicationErrorArgE"); if (!show) return;
    static _Alignas(8) uint8_t arg[ERR_ARG]; memset(arg, 0, sizeof arg);
    arg[0] = 2; put32(arg + 8, 1234); strcpy((char *)arg + 0x14, "The game's own message."); strcpy((char *)arg + 0x814, "Its details:\nline two.");
    uint64_t t = now_ns(); show(arg); LOG("window test: error closed after %.1f s", (now_ns() - t) / 1e9);
}
static void code_window(void) {
    void (*show)(uint64_t) = (void (*)(uint64_t))takeover("_ZN2nn3err9ShowErrorENS0_9ErrorCodeE"); if (!show) return;
    uint64_t t = now_ns(); show(2002u | (uint64_t)1 << 32); LOG("window test: 2002-0001 closed after %.1f s", (now_ns() - t) / 1e9);
}
static void controllers(void) {
    Result (*show)(int32_t *, const uint8_t *) = (Result (*)(int32_t *, const uint8_t *))takeover("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE"); if (!show) return;
    static _Alignas(8) uint8_t arg[CTRL_ARG]; memset(arg, 0, sizeof arg);
    arg[0] = 1; arg[1] = 4; arg[2] = arg[3] = arg[4] = 1; arg[0x27] = 1; strcpy((char *)arg + 0x28, "Player one's text"); strcpy((char *)arg + 0x28 + 0x81, "Player two's text");
    int32_t info[CTRL_CODE] = {0}; Result r = show(info, arg); LOG("window test: controllers answers %#x, %d players, id %#x", r, info[0], (unsigned)info[1]);
}
static void program(int index) {
    static const char param[] = "window test";
    if (index < 0) { void (*f)(const void *, size_t) = (void (*)(const void *, size_t))takeover("_ZN2nn2oe14RestartProgramEPKvm"); if (f) f(param, sizeof param); return; }
    void (*f)(int, const void *, size_t) = (void (*)(int, const void *, size_t))takeover("_ZN2nn2oe14ExecuteProgramEiPKvm"); if (f) f(index, param, sizeof param);
    LOG("window test: program %d did not start, the game goes on", index);
}
static void *window_run(void *p) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;   // the arguments are static
    char *what = p; pthread_mutex_lock(&one); LOG("window test: %s", what);
    if (!strcmp(what, "keyboard") || !strcmp(what, "number") || !strcmp(what, "password") || !strcmp(what, "lines")) keyboard(what);
    else if (!strcmp(what, "error")) error_window();
    else if (!strcmp(what, "code")) code_window();
    else if (!strcmp(what, "controllers")) controllers();
    else if (!strcmp(what, "restart")) program(-1);
    else if (!strncmp(what, "program", 7) && what[7] >= '0' && what[7] <= '9') program(atoi(what + 7));
    else LOG("[RED] window test: DM_TEST_WINDOW=keyboard, number, password, lines, error, code, controllers, restart or program<n>");
    pthread_mutex_unlock(&one); free(what); return NULL;
}
// =<window>[#<anything>]: a changed value opens it, so the part after # repeats one. One at a time, on a thread of its own: the dev tools thread goes on
void dm_window_test_live(void);
void dm_window_test_live(void) {
    static char last[64];
    const char *e = getenv("DM_TEST_WINDOW"); if (!e || !*e || !strcmp(e, last)) return;
    strlcpy(last, e, sizeof last);
    char *what = strndup(e, strcspn(e, "#")); pthread_t t;
    if (!what || pthread_create(&t, NULL, window_run, what)) { LOG("[RED] window test: no thread"); free(what); return; }
    pthread_detach(t);
}
