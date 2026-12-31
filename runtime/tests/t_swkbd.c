// swkbd unit test (takes seconds): lay out a ShowKeyboardArg by hand following the SDK layout, have swkbd_show write back the String, and all expected bytes are computed by hand.
#include "guest/hle.h"
#include <stdio.h>

Result swkbd_show(void *out, const void *arg, int (*input)(const char *, const char *, const char *, const char *, int, char *, int));
static const char *g_dialog;
static int g_dialog_kind; extern int g_swkbd_kind;
int front_text_input(const char *t, const char *s, const char *g, const char *i, int m, char *o, int c) {
    if (!g_dialog) return -1;
    g_dialog_kind = g_swkbd_kind; snprintf(o, c, "%s", g_dialog); return 1;
}
static char g_keys[2052]; static int g_nkeys;   // the key presses the modeless keyboard makes: a character, '_' for none, '!' for the keyboard taken away
int dm_kbd_press(int ch) { if (ch > 0x7e) return 0; if (g_nkeys < (int)sizeof g_keys - 1) g_keys[g_nkeys++] = ch < 0 ? '!' : ch ? (char)ch : '_'; g_keys[g_nkeys] = 0; return 1; }

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  ✗ "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char g_sub[256]; static int g_kind;
static const char *g_second; // the reply from the second box on (NULL: the first again)
// Input stub: record the arguments received and return as configured
static const char *g_reply; static int g_ret, g_called; static char g_title[256], g_init[256]; static int g_max;
static int stub(const char *t, const char *s, const char *g, const char *i, int m, char *o, int c) {
    (void)g; if (g_called++ && g_second) g_reply = g_second; snprintf(g_sub, sizeof g_sub, "%s", s); g_kind = g_swkbd_kind; snprintf(g_title, sizeof g_title, "%s", t); snprintf(g_init, sizeof g_init, "%s", i); g_max = m;
    if (g_called > 3) return 0;   // cancel a repeating question so the test can report it
    if (g_ret > 0) snprintf(o, c, "%s", g_reply);
    return g_ret;
}

static int g_sdk = 12;
int dm_sdk_major(void) { return g_sdk; }
static uint8_t arg[0x540], sbuf[0x7d4]; static _Alignas(0x1000) uint8_t work[0x1000];
__thread dm_guest_local_memory dm_guest_local;
static size_t g_arg_len = sizeof arg;   // how much of arg the guest has mapped
static int within(uint64_t a, size_t n, const void *p, size_t len) { return a >= (uintptr_t)p && a + n <= (uintptr_t)p + len; }
int dm_guest_copy_checked(uint64_t a, void *l, size_t n, int w, const dm_guest_local_memory *t) { (void)t; if (w || (!within(a, n, work, sizeof work) && !within(a, n, arg, g_arg_len))) return -1; memcpy(l, (void *)(uintptr_t)a, n); return 0; }
#define REQ(field, v) do { __typeof__(v) x = (v); memcpy(arg + (field), &x, sizeof x); } while (0)
static struct { uint8_t *p; uint64_t n; } str = {sbuf, sizeof sbuf};
static void mkarg(int utf8, int maxlen, const uint16_t *init, int ilen) {
    memset(arg, 0, sizeof arg); memset(work, 0, sizeof work); memset(sbuf, 0xAA, sizeof sbuf);
    str.n = sizeof sbuf;   // a fresh String per call, its capacity at +8 (the SDK only reads it)
    static const uint16_t title[] = {0x8D77, 0x540D, 0};                 // U+8D77 U+540D, the game's "Name your character" title
    memcpy(arg + 0x24, title, sizeof title);
    memcpy(arg + 0x3ac, &maxlen, 4); arg[0x3bd] = (uint8_t)utf8;
    int off = 0x14; memcpy(arg + 0x3c0, &off, 4); memcpy(arg + 0x3c4, &ilen, 4);   // the way SetInitialTextUtf8 writes it
    memcpy(work + off, init, (size_t)ilen * 2);
    uint8_t *w = work; memcpy(arg + (g_sdk >= 18 ? 0x518 : g_sdk == 1 ? 0x3e0 : g_sdk <= 5 ? 0x400 : 0x4d0), &w, 8);
    g_called = 0;
}
static int bytes_eq(const uint8_t *want, size_t n) {   // the first n bytes equal the expectation, and everything after to the end of the buffer is 0
    if (memcmp(sbuf, want, n)) return 0;
    for (size_t i = n; i < sizeof sbuf; i++) if (sbuf[i]) return 0;
    return 1;
}

// The game's text check refuses "bad" with a message, asks about "odd" or clearing the field and refuses "shh" silently.
static int g_checked;
static int check(void *msg, uint64_t *n, void *s_) {
    struct { char *p; uint64_t n; } *s = s_; g_checked++;
    CHECK(s->n == strlen(s->p), "the check got %llu bytes for '%s'", (unsigned long long)s->n, s->p);
    if (!strcmp(s->p, "bad")) { strcpy(msg, "taken"); *n = 5; return 1; }
    if (!s->n || !strcmp(s->p, "odd")) { strcpy(msg, "sure?"); *n = 5; return 2; }
    return !strcmp(s->p, "shh") ? 3 : 0;
}
static int check_user(void *msg, uint64_t *n, void *s, void *user) { CHECK(user == work, "user pointer differs"); return check(msg, n, s); }
void *guest_sym(const char *name) { (void)name; return NULL; }
static int g_minit, g_mcancel;
static void on_minit(void *const *user) { g_minit += *user == work; }
static void on_mcancel(void *const *user) { g_mcancel += *user == work; }
static int g_mconfirm; static void on_mconfirm(void *const *user) { g_mconfirm += *user == work && !strcmp(g_keys + g_nkeys - 1, "!"); }
void dm_applet_enter(const char *name) { (void)name; }   // hle_oe.c: ShowKeyboard holds the game out of focus; swkbd_show, tested here, does not
void dm_applet_leave(void) {}
void guest_clock_freeze_for(int reason, int on) { (void)reason; (void)on; }   // the real implementation is in hle_os.c; the unit test does not care about the clock
// ---------- inline keyboard ----------
static void *hook(const char *name) {
    unsigned long bytes = 0; const hle_force_ent *e = (const hle_force_ent *)plat_table("swforce", &bytes);
    for (size_t i = 0; e && i < bytes / sizeof *e; i++) if (!strcmp(e[i].name, name)) return e[i].fn;
    fails++; printf("  ✗ no hook %s\n", name); exit(1);
}
typedef struct { uint16_t str[502]; int32_t length, dic_start, dic_end, cursor; } changed;   // the callback's argument, as the SDK hands it over
static changed g_seen[4]; static int g_nseen;
static void on_changed(const void *a) { if (g_nseen < 4) memcpy(&g_seen[g_nseen], a, sizeof g_seen[0]); g_nseen++; }
static void on_enter(const void *a) { (void)a; }
static int seen(int i, const char *want) {
    int n = (int)strlen(want); if (i >= g_nseen || g_seen[i].length != n || g_seen[i].cursor != n) return 0;
    for (int k = 0; k <= n; k++) if (g_seen[i].str[k] != (uint8_t)want[k]) return 0;
    return 1;
}
static char g_ilog[256];   // the inline keyboard's callbacks in order, texts as Latin-1
static void ilog(const char *w, const uint16_t *s) {
    int32_t n = 0; if (s) memcpy(&n, (const uint8_t *)s + 0x3ec, 4);
    size_t o = strlen(g_ilog); o += (size_t)snprintf(g_ilog + o, sizeof g_ilog - o, s ? "%s%d:" : "%s", w, n);
    for (int i = 0; s && i < n && o + 1 < sizeof g_ilog; i++) g_ilog[o++] = (char)s[i];
    g_ilog[o] = 0;
}
static void on_iready(void) { ilog("R", NULL); } static void on_icancel(void) { ilog(" X", NULL); } static void on_ihidden(void) { ilog(" H", NULL); }
static void on_ienter(const uint16_t *a) { ilog(" E", a); } static void on_ichanged(const uint16_t *a) { ilog(" c", a); }
int main(void) {
    unsetenv("DM_KBD");
    static const uint16_t hero[] = {'H', 'e', 'r', 'o'};

    printf("1 OK, UTF-8 output (what the game actually uses)\n");
    mkarg(1, 16, hero, 4); g_ret = 1; g_reply = "Ünï\xE5\x90\x8D";   // reply with a CJK character (U+540D, UTF-8 escaped)
    Result r = swkbd_show(&str, arg, stub);
    static const uint8_t w1[] = {0xC3, 0x9C, 0x6E, 0xC3, 0xAF, 0xE5, 0x90, 0x8D, 0x00};   // U+00DC n U+00EF U+540D + terminating 0
    CHECK(r == 0, "Result %#x expected 0", r);
    CHECK(bytes_eq(w1, sizeof w1), "UTF-8 write-back bytes differ");
    CHECK(str.n == sizeof sbuf, "String byte count %llu changed, the SDK leaves the capacity", (unsigned long long)str.n);
    CHECK(!strcmp(g_title, "\xE8\xB5\xB7\xE5\x90\x8D"), "title decoded as '%s', expected U+8D77 U+540D", g_title);
    CHECK(!strcmp(g_init, "Hero"), "initial text decoded as '%s', expected Hero", g_init);
    CHECK(g_max == 16, "limit %d expected 16", g_max);

    printf("2 cancel → 0x29F, buffer untouched\n");
    mkarg(1, 16, hero, 4); g_ret = 0;
    r = swkbd_show(&str, arg, stub);
    CHECK(r == 0x29F, "Result %#x expected 0x29F", r);
    CHECK(sbuf[0] == 0xAA && sbuf[sizeof sbuf - 1] == 0xAA, "cancel changed the buffer");
    CHECK(str.n == sizeof sbuf, "cancel changed the String byte count");

    printf("3 no window (input returns -1) → treated as cancel 0x29F\n");
    mkarg(1, 16, hero, 4); g_ret = -1;
    CHECK(swkbd_show(&str, arg, stub) == 0x29F, "no window did not return cancel");

    printf("4 UTF-16 output (isUseUtf8 = 0)\n");
    mkarg(0, 16, hero, 0); g_ret = 1; g_reply = "A\xE5\x90\x8D";   // 'A' + U+540D (UTF-8 escaped)
    r = swkbd_show(&str, arg, stub);
    static const uint8_t w4[] = {0x41, 0x00, 0x0D, 0x54, 0x00, 0x00};   // 'A' U+540D terminating 0 (little endian)
    CHECK(r == 0 && bytes_eq(w4, sizeof w4), "UTF-16 write-back bytes differ");
    CHECK(str.n == sizeof sbuf, "String byte count %llu changed, the SDK leaves the capacity", (unsigned long long)str.n);
    CHECK(g_init[0] == 0, "initial length 0 should give no initial text");

    printf("5 maximum length truncation (3 characters)\n");
    mkarg(1, 3, hero, 4); g_ret = 1; g_reply = "ABCDE";
    swkbd_show(&str, arg, stub);
    static const uint8_t w5[] = {'A', 'B', 'C', 0};
    CHECK(bytes_eq(w5, sizeof w5), "truncation result differs");
    CHECK(str.n == sizeof sbuf, "String byte count %llu changed, the SDK leaves the capacity", (unsigned long long)str.n);

    printf("6 truncation does not split a surrogate pair (limit 2 units, a + U+1F600 needs 3 units)\n");
    mkarg(1, 2, hero, 4); g_ret = 1; g_reply = "a\xF0\x9F\x98\x80";
    swkbd_show(&str, arg, stub);
    static const uint8_t w6[] = {'a', 0};
    CHECK(bytes_eq(w6, sizeof w6), "surrogate pair split or not truncated");

    printf("7 DM_KBD gives the text directly: input box not called\n");
    setenv("DM_KBD", "Kbd", 1);
    mkarg(1, 16, hero, 4); g_ret = 0;
    r = swkbd_show(&str, arg, stub);
    static const uint8_t w7[] = {'K', 'b', 'd', 0};
    CHECK(r == 0 && bytes_eq(w7, sizeof w7) && g_called == 0, "DM_KBD path differs (input box called %d times)", g_called);
    unsetenv("DM_KBD");

    printf("8 the initial text's buffer in SDK 3 to 5 and from SDK 18\n");
    static const int sdks[] = {1, 3, 5, 18, 20};
    for (int i = 0; i < 5; i++) {
        g_sdk = sdks[i]; mkarg(1, 16, hero, 4); g_ret = 1; g_reply = "x"; g_init[0] = 0;
        swkbd_show(&str, arg, stub);
        CHECK(!strcmp(g_init, "Hero"), "SDK %d: initial text '%s', expected Hero", g_sdk, g_init);
    }
    for (g_sdk = 13; g_sdk < 18; g_sdk++) for (int at = 0; at < 4; at++) {   // SDK 13 to 17: in either place, or in none
        void *w = work, *wild = (void *)0x7000; mkarg(1, 16, hero, 4); memset(arg + 0x4d0, 0, 8);
        if (at < 2) memcpy(arg + (at ? 0x518 : 0x4d0), &w, 8);
        if (at) memcpy(arg + 0x4d0, &wild, 8);   // something else stands in the older place
        g_ret = 1; g_reply = "x"; g_init[0] = 0; swkbd_show(&str, arg, stub);
        CHECK(!strcmp(g_init, at < 2 ? "Hero" : ""), "SDK %d, place %d: initial text '%s'", g_sdk, at, g_init);
    }

    g_sdk = 2; mkarg(1, 16, hero, 4); g_arg_len = 0x4d0; g_ret = 1; g_reply = "x"; g_init[0] = '?'; swkbd_show(&str, arg, stub); g_arg_len = sizeof arg;
    CHECK(!g_init[0], "SDK 2, whose argument ends before the places looked at: '%s'", g_init);
    g_sdk = 7;
    printf("9 inline keyboard: Appear is answered with the text it starts from, then comes the typed one\n");
    void (*set_text)(void *, const void *) = hook("_ZN2nn5swkbd14InlineKeyboard12SetInputTextERKNS0_9InputTextE"), (*appear)(void *, const void *) = hook("_ZN2nn5swkbd14InlineKeyboard6AppearERKNS0_9AppearArgE");
    void (*set_changed)(void *, void (*)(const void *)) = hook("_ZN2nn5swkbd14InlineKeyboard24SetChangedStringCallbackEPFvPKNS0_16ChangedStringArgEE");
    void (*set_enter)(void *, void (*)(const void *)) = hook("_ZN2nn5swkbd14InlineKeyboard23SetDecidedEnterCallbackEPFvPKNS0_15DecidedEnterArgEE");
    unsigned (*init)(void *, void *) = hook("_ZN2nn5swkbd14InlineKeyboard10InitializeEPv"); int (*calc)(void *) = hook("_ZN2nn5swkbd14InlineKeyboard4CalcEv");
    static uint8_t kb[0x100], appear_arg[0x400]; static const uint16_t hi[] = {'H', 'i', 0};
    setenv("DM_KBD", "Kbd", 1);
    init(kb, NULL); set_changed(kb, on_changed); set_enter(kb, on_enter); set_text(kb, hi); calc(kb);
    CHECK(g_nseen == 0, "%d callbacks before Appear", g_nseen);
    appear(kb, appear_arg); CHECK(calc(kb) == 3 && g_nseen == 1, "shown first, with its text alone"); CHECK(calc(kb) == 1, "then hidden, with the typed text");
    CHECK(g_nseen == 2 && seen(0, "Hi") && seen(1, "Kbd"), "%d callbacks, expected Hi then Kbd", g_nseen);
    calc(kb); CHECK(g_nseen == 2, "a later Calc called back again");
    g_nseen = 0; init(kb, NULL); appear(kb, appear_arg); calc(kb); calc(kb);
    CHECK(g_nseen == 2 && seen(0, "") && seen(1, "Kbd"), "after Initialize it starts empty (%d callbacks)", g_nseen);
    unsetenv("DM_KBD");
    printf("10 the box's kind: number pad with its extra key, password, several lines only for long texts\n");
    g_sdk = 12; g_ret = 1; g_reply = "1"; g_second = NULL;
    mkarg(1, 16, hero, 0); REQ(0, 1); REQ(0x16, (uint16_t)'.'); swkbd_show(&str, arg, stub); CHECK(g_kind == (1 | '.' << 8), "number pad: %#x", g_kind);
    mkarg(1, 16, hero, 0); REQ(0, 2); REQ(0x3b4, 1); swkbd_show(&str, arg, stub); CHECK(g_kind == 2, "password: %#x", g_kind);
    mkarg(1, 16, hero, 0); REQ(0x3b8, 1); arg[0x3bc] = 1; swkbd_show(&str, arg, stub); CHECK(g_kind == 0, "a short text is one line: %#x", g_kind);
    mkarg(1, 200, hero, 0); REQ(0x3b8, 1); arg[0x3bc] = 1; swkbd_show(&str, arg, stub); CHECK(g_kind == 4 && !g_swkbd_kind, "a long text has lines: %#x", g_kind);

    printf("11 the game's text check\n");
    for (int form = 0; form < 2; form++) {   // the callback, and SDK 18's with a user pointer
        g_sdk = form ? 20 : 12;
#define CHECKED(first, then) do { mkarg(1, 16, hero, 4); arg[0x3d0] = 1; if (form) { REQ(0x4c8, (void *)check_user); REQ(0x4d0, (void *)work); } else REQ(0x3d8, (void *)check); g_reply = first; g_second = then; g_checked = 0; r = swkbd_show(&str, arg, stub); } while (0)
        CHECKED("good", NULL); CHECK(!r && g_called == 1 && g_checked == 1 && !strcmp((char *)sbuf, "good") && str.n == sizeof sbuf, "accepted text: %#x, %d boxes", r, g_called);
        CHECKED("bad", "good"); CHECK(!r && g_called == 2 && !strcmp(g_sub, "taken") && !strcmp(g_init, "bad") && !strcmp((char *)sbuf, "good"), "refused: %d boxes, '%s', from '%s'", g_called, g_sub, g_init);
        CHECKED("odd", NULL); CHECK(!r && g_called == 2 && !strcmp(g_sub, "sure?") && !strcmp((char *)sbuf, "odd"), "asked, then confirmed: %d boxes, '%s'", g_called, g_sub);
        CHECKED("", NULL); CHECK(!r && g_called == 2 && g_checked == 2 && !strcmp(g_sub, "sure?") && !g_init[0] && !sbuf[0], "confirm clearing the text: %#x, %d boxes", r, g_called);
        CHECKED("odd", ""); CHECK(!r && g_called == 3 && !sbuf[0], "ask again after clearing the text: %#x, %d boxes", r, g_called);
        CHECKED("bad", ""); CHECK(!r && g_called == 3 && !sbuf[0], "confirm clearing a refused answer: %#x, %d boxes", r, g_called);
        CHECKED("shh", "good"); CHECK(!r && g_called == 2 && !g_sub[0], "refused silently: %d boxes, '%s'", g_called, g_sub);
        setenv("DM_KBD", "bad", 1); CHECKED("", NULL); CHECK(r == 0x29F, "DM_KBD's refused text: %#x", r); unsetenv("DM_KBD");
    }
    g_sdk = 15; mkarg(1, 16, hero, 4); arg[0x3d0] = 1; REQ(0x3d8, (void *)check); REQ(0x4e0, (void *)8); g_reply = "bad"; g_second = "good"; g_checked = 0;   // a wild pointer where the message's buffer would be
    r = swkbd_show(&str, arg, stub); CHECK(!r && g_checked == 2 && !strcmp(g_sub, "taken") && !strcmp((char *)sbuf, "good"), "SDK 15: the message goes to the host's own buffer: %#x, '%s'", r, g_sub);
    printf("12 modeless keyboard: ready on the first Calc, and an Appear without a window is cancelled\n");
    unsigned (*minit)(void **, void *, size_t) = hook("_ZN2nn5swkbd16ModelessKeyboard10InitializeEPvm"), (*mappear)(void **, void *) = hook("_ZN2nn5swkbd16ModelessKeyboard6AppearERKNS0_19ModelessKeyboardArgE"); int (*mcalc)(void **) = hook("_ZN2nn5swkbd16ModelessKeyboard4CalcEv");
    static uint64_t mwork[0x280 / 8]; void *mk = NULL; CHECK(!mcalc(&mk) && !mappear(&mk, arg), "used before Initialize");
    CHECK(minit(&mk, mwork, sizeof mwork) == 1 && mk == mwork, "Initialize");
    mwork[0x20 / 8] = (uint64_t)on_minit; mwork[0x48 / 8] = (uint64_t)work; mwork[0x38 / 8] = (uint64_t)on_mcancel; mwork[0x60 / 8] = (uint64_t)work;   // as the SDK's setters store them
    CHECK(!mappear(&mk, arg) && mcalc(&mk) == 4 && g_minit == 1 && !g_mcancel, "the first Calc");
    CHECK(mappear(&mk, arg) == 1 && mcalc(&mk) == 4 && g_mcancel == 1 && mcalc(&mk) == 4 && g_mcancel == 1 && g_minit == 1, "Appear, then a cancel once");
    printf("13 modeless keyboard: the text arrives as key presses, one per Calc with a release between, then the confirm\n");
    unsigned (*mdis)(void **) = hook("_ZN2nn5swkbd16ModelessKeyboard9DisappearEv");
    mwork[0x30 / 8] = (uint64_t)on_mconfirm; mwork[0x58 / 8] = (uint64_t)work; setenv("DM_KBD", "aAa", 1); g_nkeys = 0;
    CHECK(mappear(&mk, arg) == 1 && mcalc(&mk) == 2 && !g_mconfirm, "shown, nothing confirmed yet");
    int calcs = 0; while (calcs < 50 && mcalc(&mk) == 2) calcs++;
    CHECK(!strcmp(g_keys, "_a_A_a_!") && g_mconfirm == 1 && g_mcancel == 1 && mcalc(&mk) == 4 && g_mconfirm == 1, "keys '%s', %d confirms, %d cancels", g_keys, g_mconfirm, g_mcancel);
    g_nkeys = 0; CHECK(mappear(&mk, arg) == 1 && mcalc(&mk) == 2 && mcalc(&mk) == 2 && mdis(&mk) == 1 && !mdis(&mk) && mcalc(&mk) == 4, "hidden by the game while typing");
    CHECK(!strcmp(g_keys, "_a!") && g_mconfirm == 1 && g_mcancel == 1, "hidden: keys '%s', no callback", g_keys);
    // The whole name must fit on the keyboard before the game sees even its first key.
    char long_name[1025]; memset(long_name, 'a', 1024); long_name[1024] = 0;
    const char *bad[] = {"\xe7\x8c\xab", "aA\xc3\xa9" "a", "a\x01" "b", "x\xf0\x9f\x98\x80", long_name};
    for (int script = 0; script < 2; script++) for (int i = 0; i < 5; i++) {
        if (script) setenv("DM_KBD", bad[i], 1); else { unsetenv("DM_KBD"); g_dialog = bad[i]; }
        int before = g_mcancel, confirms = g_mconfirm; g_nkeys = 0; g_keys[0] = 0;
        int state = mappear(&mk, arg) ? mcalc(&mk) : 0;
        for (int j = 0; j < 2100 && state == 2; j++) state = mcalc(&mk);
        CHECK(state == 4 && mcalc(&mk) == 4 && !g_nkeys && g_mconfirm == confirms && g_mcancel == before + 1,
              "untypable input %d (script %d): %d key events, %d confirms, %d cancels", i, script, g_nkeys, g_mconfirm - confirms, g_mcancel - before);
    }
    unsetenv("DM_KBD"); g_dialog = "A?b"; g_nkeys = 0;
    CHECK(mappear(&mk, arg) && mcalc(&mk) == 2 && g_dialog_kind == 8 && !g_swkbd_kind, "only the modeless box asks for US keys");
    for (int i = 0; i < 10 && mcalc(&mk) == 2; i++) {}
    CHECK(!strcmp(g_keys, "_A_?_b_!") && g_mconfirm == 2 && g_mcancel == 11, "valid retry: keys '%s', %d confirms, %d cancels", g_keys, g_mconfirm, g_mcancel);
    g_dialog = NULL;
    printf("14 inline keyboard: ready, shown with its text, the typed text, then hidden\n");
    #define IKB(ret, args, name) ((ret (*) args)hook("_ZN2nn5swkbd14InlineKeyboard" name))
    int (*icalc)(void *) = IKB(int, (void *), "4CalcEv"); void (*iappear)(void *, void *) = IKB(void, (void *, void *), "6AppearERKNS0_9AppearArgE"); static int ik; uint16_t old[4] = {'A', 'b', 0};
    IKB(unsigned, (void *, void *), "10InitializeEPv")(&ik, work);
    IKB(void, (void *, void *), "29SetFinishedInitializeCallbackEPFvvE")(&ik, (void *)on_iready); IKB(void, (void *, void *), "24SetDecidedCancelCallbackEPFvvE")(&ik, (void *)on_icancel);
    IKB(void, (void *, void *), "23SetDecidedEnterCallbackEPFvPKNS0_15DecidedEnterArgEE")(&ik, (void *)on_ienter); IKB(void, (void *, void *), "24SetChangedStringCallbackEPFvPKNS0_16ChangedStringArgEE")(&ik, (void *)on_ichanged);
    IKB(void, (void *, void *), "27SetFinishedKeyboardCallbackEPFvvE")(&ik, (void *)on_ihidden); IKB(void, (void *, void *), "12SetInputTextERKNS0_9InputTextE")(&ik, old);
    CHECK(icalc(&ik) == 1 && !strcmp(g_ilog, "R"), "ready once: '%s'", g_ilog);
    setenv("DM_KBD", "L\xc3\xafnkle", 1); memset(arg, 0, sizeof arg); REQ(0x20, 4); iappear(&ik, arg);   // at most 4 characters
    CHECK(icalc(&ik) == 3 && !strcmp(g_ilog, "R c2:Ab"), "shown with the old text: '%s'", g_ilog);
    CHECK(icalc(&ik) == 1 && !strcmp(g_ilog, "R c2:Ab c4:L\xefnk E4:L\xefnk"), "the old text, the new one cut to the limit, enter: '%s'", g_ilog);
    IKB(void, (void *), "9DisappearEv")(&ik); g_ilog[0] = 0; CHECK(icalc(&ik) == 1 && icalc(&ik) == 1 && !strcmp(g_ilog, " H"), "hidden, told once: '%s'", g_ilog);
    unsetenv("DM_KBD"); g_ilog[0] = 0; iappear(&ik, arg); CHECK(icalc(&ik) == 3 && icalc(&ik) == 1 && !strcmp(g_ilog, " c2:Ab X"), "no text: cancel, no enter: '%s'", g_ilog);
    unsetenv("DM_KBD");
    printf("%s: %d/%d\n", fails ? "FAILED" : "all passed", checks - fails, checks);
    return fails != 0;
}
