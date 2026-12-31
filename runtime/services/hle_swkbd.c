// swkbd software keyboard (system applet) → host native input box. MakePreset / SetInitialTextUtf8 / GetRequired*Size are left to run as is in the SDK,
// here we only read the ShowKeyboardArg they write and write back String per the output convention of the real swkbd applet.
// Layout sources (offsets in the sdk image the host was first written against):
//   ShowKeyboard 0x3a6770 moves KeyboardConfig field by field into the applet arguments: +0x24 title u16[65], +0xa6 subtitle u16[129], +0x1a8 hint u16[257],
//     +0x3ac maximum length, +0x3b0 minimum length, +0x3bd isUseUtf8, +0x3c0 offset of the initial text within the work buffer, +0x3c4 UTF-16 length of the initial text;
//     work buffer pointer / size at +0x4d0 / +0x4d8 (handed to the applet together with CreateLargeStorage)
//   SetInitialTextUtf8 0x3a74c0: UTF-8 → UTF-16 written to work buffer+offset (offset 0x14, at most 500 characters + terminating 0)
//   ReadCloseResultAndString 0x3a63f0: output storage = u32 CloseResult + text area; the text area is copied as is into String{+0 pointer, +8 capacity}, at most the capacity, which it only reads (Pikmin 4: sdk+0x39b7d0)
//   ShowKeyboard wrap-up 0x3a6acc: CloseResult == 0 (OK) → Result 0, otherwise (cancel) → 0x29F; GetRequiredStringBufferSize = 0x7D4
// A game that sets isUseUtf8 = 1 after MakePreset reads the result back as a C string; UTF-16 output is supported as well per the original convention.
// No window and DM_KBD unset: return as cancel (no popup, no hang). DM_KBD="text": no popup, return that text directly as OK (windowless testing / lockstep comparison).
#include "guest/hle.h"
#include "guest/arm32_hooks.h"
#include <stddef.h>
#include <unistd.h>
#include "base/front.h"
#include "input/dm_input.h"
#include "input/kbd_us.h"

enum { ARG_TYPE = 0, ARG_LEFT_KEY = 0x16, ARG_RIGHT_KEY = 0x18, ARG_PASSWORD = 0x3b4, ARG_FORM = 0x3b8, ARG_RETURN = 0x3bc, ARG_CHECK = 0x3d0, ARG_CHECK_FN = 0x3d8, ARG_CHECK_FN2 = 0x4c8, ARG_CHECK_USER = 0x4d0,
       ARG_HEADER = 0x24, ARG_SUB = 0xa6, ARG_GUIDE = 0x1a8, ARG_MAXLEN = 0x3ac, ARG_MINLEN = 0x3b0, ARG_UTF8 = 0x3bd,
       ARG_INIT_OFF = 0x3c0, ARG_INIT_LEN = 0x3c4, ARG_WORKBUF_SDK1 = 0x3e0, ARG_WORKBUF_SDK3 = 0x400, ARG_WORKBUF = 0x4d0, ARG_WORKBUF_SDK18 = 0x518,
       HEADER_N = 65, SUB_N = 129, GUIDE_N = 257 };
#define SWKBD_RESULT_CANCELED 0x29Fu   // swkbd module 159 / description 1: the constant the SDK returns when CloseResult != 0

// UTF-16 (at most n units, stops at 0) → UTF-8, written to out (cap includes the terminating 0), returns the number of bytes written
size_t swkbd_u16_to_u8(const uint16_t *s, size_t n, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < n && s[i]; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        char b[4]; int k = c < 0x80 ? (b[0] = (char)c, 1) : c < 0x800 ? (b[0] = (char)(0xC0 | c >> 6), b[1] = (char)(0x80 | (c & 63)), 2)
                 : c < 0x10000 ? (b[0] = (char)(0xE0 | c >> 12), b[1] = (char)(0x80 | (c >> 6 & 63)), b[2] = (char)(0x80 | (c & 63)), 3)
                 : (b[0] = (char)(0xF0 | c >> 18), b[1] = (char)(0x80 | (c >> 12 & 63)), b[2] = (char)(0x80 | (c >> 6 & 63)), b[3] = (char)(0x80 | (c & 63)), 4);
        if (o + k + 1 > cap) break;
        memcpy(out + o, b, k); o += k;
    }
    if (cap) out[o] = 0;
    return o;
}
// UTF-8 → UTF-16, at most max_units units (surrogate pairs are not split), written to out (cap units including the terminating 0), returns the unit count
size_t swkbd_u8_to_u16(const char *s, size_t max_units, uint16_t *out, size_t cap) {
    size_t o = 0; const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        uint32_t c; int k = *p < 0x80 ? 1 : *p < 0xE0 ? 2 : *p < 0xF0 ? 3 : 4;
        c = k == 1 ? *p : k == 2 ? *p & 31 : k == 3 ? *p & 15 : *p & 7;
        for (int j = 1; j < k; j++) { if ((p[j] & 0xC0) != 0x80) { k = j; break; } c = c << 6 | (p[j] & 63); }
        size_t need = c >= 0x10000 ? 2 : 1;
        if (o + need > max_units || o + need + 1 > cap) break;
        if (need == 2) { c -= 0x10000; out[o++] = (uint16_t)(0xD800 | c >> 10); out[o++] = (uint16_t)(0xDC00 | (c & 0x3FF)); }
        else out[o++] = (uint16_t)c;
        p += k;
    }
    if (cap) out[o] = 0;
    return o;
}

// Core (called directly by unit tests): decode the display parameters from arg, get the user text through input (returns 1 OK / 0 cancel / -1 no window), write back out per the arg convention
// The game's offline character name rule (original image, judged byte by byte): 2–15 bytes, first and last must be a "letter", '-' and '_' at most one in total, the rest must be letters. The original game only accepts ASCII letters.
int g_swkbd_name_panel;
int g_swkbd_min_chars = -1;     // ≥0 = this input needs at least that many characters (ShowKeyboardArg's minimum length; the applet keeps OK disabled until the text is long enough, so the front end's box keeps itself up until then)
int g_swkbd_numeric_max = -1;   // ≥0 = this input is a quantity box, value = upper limit (read by the front end input box, set back to -1 after use)
int (*g_swkbd_unfilter)(void);   // optional hook: keyboard requests from the naming panel bypass the game's ASCII typing filter
int g_swkbd_kind;   // what the box takes (SWKBD_* in front.h): the keyboard's type, password and return-key fields, set for one request
static int swkbd_kind(unsigned type, unsigned password, int lines, uint16_t left, uint16_t right) {
    int k = (type == 1 ? SWKBD_DIGITS : 0) | (password ? SWKBD_PASSWORD : 0) | (lines ? SWKBD_LINES : 0);   // type 1: the number pad, with up to two more keys (a point, a minus)
    return type == 1 ? k | (left < 0x80 ? left : 0) << 8 | (right < 0x80 ? right : 0) << 16 : k;
}
static int swkbd_known(int sdk) { return sdk == 1 || (sdk >= 3 && sdk < 13) || sdk >= 18; }   // the SDKs whose place for the text buffers is known (swkbd_work)
// The game's own look at the text before the keyboard accepts it (SetTextCheckCallback: a name already taken, a word it refuses). The callback gets a buffer for its message, the message's
// length to set, and the text in the caller's String with its byte count; it answers 0 accept, 1 refuse with the message, 2 ask with the message, 3 refuse silently. SDK 18 added a form with a
// user pointer. The arg's SDK code: GetInteractiveOutStorageCallback, which hands the String and these fields over in this order
enum { CHECK_OK, CHECK_REFUSE, CHECK_ASK, CHECK_SILENT };
static int swkbd_check(void *out, const uint8_t *arg, int sdk, size_t work_off, const uint16_t *u16, size_t n, char *msg, size_t msg_cap) {
    int (*fn)(void *, uint64_t *, void *) = NULL; int (*fn2)(void *, uint64_t *, const void *, void *) = NULL; void *user = NULL, *mbuf; uint8_t *buf; uint64_t cap, len = 0;
    msg[0] = 0;
    if (!arg[ARG_CHECK]) return CHECK_OK;
    memcpy(&fn, arg + ARG_CHECK_FN, 8); if (sdk >= 18) { memcpy(&fn2, arg + ARG_CHECK_FN2, 8); memcpy(&user, arg + ARG_CHECK_USER, 8); }
    memcpy(&buf, out, 8); memcpy(&cap, (uint8_t *)out + 8, 8);
    if (swkbd_known(sdk)) memcpy(&mbuf, arg + work_off + 0x10, 8); else mbuf = NULL;   // never write through a guess
    if ((!fn && !fn2) || !buf || cap < 2) return CHECK_OK;
    static uint8_t spare[0x7d4]; if (!mbuf) mbuf = spare;
    memset(mbuf, 0, sizeof spare); memset(buf, 0, cap);   // 0x7d4: GetRequiredTextCheckWorkBufferSize
    uint64_t bytes = arg[ARG_UTF8] ? swkbd_u16_to_u8(u16, n, (char *)buf, cap) : (n + 1) * 2 <= cap ? n * 2 : (cap / 2 - 1) * 2;
    if (!arg[ARG_UTF8]) memcpy(buf, u16, bytes);
    memcpy((uint8_t *)out + 8, &bytes, 8);
    int r = fn2 ? fn2(mbuf, &len, out, user) : fn(mbuf, &len, out);   // guest code on the guest thread that called ShowKeyboard, as in the SDK
    memcpy((uint8_t *)out + 8, &cap, 8);
    if (arg[ARG_UTF8]) snprintf(msg, msg_cap, "%.*s", (int)sizeof spare, (char *)mbuf); else swkbd_u16_to_u8(mbuf, sizeof spare / 2, msg, msg_cap);
    LOGQ(hle, "swkbd: the game's text check answers %d '%s'", r, msg);
    return r;
}
// Where the config keeps the initial text's buffer moved: +0x3e0 in SDK 1 (Rayman Legends, nxnative's note), +0x400 in SDK 3 to 5 (Cuphead), +0x4d0 after, +0x518 from SDK 18 (the config grew). When between 12 and 18 it moved is not known, so for
// SDK 13 to 17, SDK 2 and an unknown one the argument itself tells: the buffer is handed to the keyboard as transfer memory, so it starts on a page (SwitchBrew, Software Keyboard, WorkBuffer). NULL when neither place holds one:
// the box then opens empty. A guess read a zeroed field (a rename lost the current name) or could have read through some other value
static const uint8_t *swkbd_work(const uint8_t *arg, int sdk, size_t work_off, int64_t text, size_t bytes) {
    const uint8_t *work;
    if (swkbd_known(sdk)) { memcpy(&work, arg + work_off, 8); return work; }
    static uint16_t probe[501];
    for (int i = 0; i < 2; i++) {
        if (dm_guest_read_checked((uint64_t)(uintptr_t)arg + (i ? ARG_WORKBUF_SDK18 : ARG_WORKBUF), &work, 8)) break;   // (an older SDK's argument may end before)
        if (work && !((uintptr_t)work & 0xFFF) && bytes <= sizeof probe && !dm_guest_read_checked((uint64_t)(uintptr_t)work + (uint64_t)text, probe, bytes)) return work;
    }
    return NULL;
}
typedef int (*swkbd_input_fn)(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap);
Result swkbd_show(void *out, const void *arg_, swkbd_input_fn input) {
    const uint8_t *arg = arg_;
    char title[HEADER_N * 3 + 1], sub[SUB_N * 3 + 1], guide[GUIDE_N * 3 + 1], init[501 * 3 + 1] = "";
    static char text[1002 * 3 + 1];   // keep the modal applet's returned text off the guest stack
    swkbd_u16_to_u8((const uint16_t *)(arg + ARG_HEADER), HEADER_N, title, sizeof title);
    swkbd_u16_to_u8((const uint16_t *)(arg + ARG_SUB), SUB_N, sub, sizeof sub);
    swkbd_u16_to_u8((const uint16_t *)(arg + ARG_GUIDE), GUIDE_N, guide, sizeof guide);
    int32_t maxlen, minlen, ilen, ioff; memcpy(&maxlen, arg + ARG_MAXLEN, 4); memcpy(&minlen, arg + ARG_MINLEN, 4); memcpy(&ilen, arg + ARG_INIT_LEN, 4); memcpy(&ioff, arg + ARG_INIT_OFF, 4);
    int sdk = g_is_arm32 ? 3 : dm_sdk_major();   // a 32-bit game's argument is a copy that keeps its text buffer in SDK 3's place (custom_show_keyboard)
    size_t work_off = sdk >= 18 ? ARG_WORKBUF_SDK18 : sdk >= 3 && sdk <= 5 ? ARG_WORKBUF_SDK3 : sdk == 1 ? ARG_WORKBUF_SDK1 : ARG_WORKBUF;
    const uint8_t *work = ilen > 0 ? swkbd_work(arg, sdk, work_off, ioff, (size_t)(ilen < 500 ? ilen : 500) * 2) : NULL;
    if (work) swkbd_u16_to_u8((const uint16_t *)(work + ioff), (size_t)(ilen < 500 ? ilen : 500), init, sizeof init);

    const char *script = getenv("DM_KBD");
    // The guest clock keeps running while the keyboard is up, as on the Switch: the applet blocks the calling thread and the game's other threads go on in real time. d2r-mobile froze it here
    // (monsters should not attack while the player typed), which left the threads that wait on the clock spinning: Octopath Traveler 0's sound stuttered and the input box lagged
    // (5,035 wakeups a second while the box was up, about 1,800 otherwise).
    // The inline keyboard below still freezes it: there the host's input box blocks a game that on hardware keeps running and steps by real time (Monster Hunter Rise)
    // Test switch DM_TEST_SWKBD_HOLD_MS=<ms> (with DM_KBD): the keyboard stays up that long before DM_KBD's text is returned, the way a player types into the input box (for reproducing what the game's other threads do meanwhile)
    static int hold = -1; if (hold < 0) { const char *h = getenv("DM_TEST_SWKBD_HOLD_MS"); hold = h ? atoi(h) : 0; }
    if (script && hold > 0) usleep((useconds_t)hold * 1000);
    uint32_t type, password, form; uint16_t left, right; memcpy(&type, arg + ARG_TYPE, 4); memcpy(&password, arg + ARG_PASSWORD, 4); memcpy(&form, arg + ARG_FORM, 4); memcpy(&left, arg + ARG_LEFT_KEY, 2); memcpy(&right, arg + ARG_RIGHT_KEY, 2);
    // ponytail: the default preset allows line breaks even for names; a box of 32 characters or fewer stays one line, so Enter confirms it
    int kind = swkbd_kind(type, password, arg[ARG_RETURN] && form == 1 && (maxlen <= 0 || maxlen > 32), left, right), r;
    static uint16_t u16[1003]; static char msg[0x7d4 * 3 + 1], retry[sizeof text]; size_t n = 0; const char *from = init, *note = sub;   // off the guest stack, as text
    bool confirming = false;   // The game can ask for confirmation even when the player cleared the field.
    for (;;) {
        g_swkbd_kind = kind;
        r = script ? (snprintf(text, sizeof text, "%s", script), 1) : (g_swkbd_min_chars = minlen > 0 ? minlen : -1, input(title, note, guide, from, maxlen > 0 ? maxlen : 0, text, sizeof text));
        if (r <= 0) break;
        n = swkbd_u8_to_u16(text, maxlen > 0 ? (size_t)maxlen : 1002, u16, 1003);   // truncate to the character limit (counted in UTF-16 units)
        int c = swkbd_check(out, arg, sdk, work_off, u16, n, msg, sizeof msg);
        if (c == CHECK_OK || (c == CHECK_ASK && confirming && !strcmp(from, text))) break;
        if (script) { r = 0; break; }   // the same text would be refused for ever
        // Refused: the box comes back with the text and the game's message. A question is answered the same way: OK on the same text again is a yes, changing it or Cancel a no
        snprintf(retry, sizeof retry, "%s", text); from = retry; note = msg[0] ? msg : sub;
        confirming = c == CHECK_ASK;
    }
    g_swkbd_kind = 0;
    g_swkbd_numeric_max = -1;   // the numeric box mark applies to this one time only
    g_swkbd_min_chars = -1;     // the minimum length applies to this one time only
    LOGQ(hle, "swkbd: title '%s' initial '%s' limit %d min %d → %s%s%s", title, init, maxlen, minlen,
        r > 0 ? "OK '" : r == 0 ? "cancel" : "no window, treated as cancel", r > 0 ? text : "", r > 0 ? "'" : "");
    if (r <= 0) return SWKBD_RESULT_CANCELED;
    if (g_swkbd_name_panel && g_swkbd_unfilter && g_swkbd_unfilter()) LOGQ(hle, "swkbd: naming panel -- turned off the game's ASCII input filter on the returned string (Chinese names allowed, see hle_charname.c)");

    uint8_t *buf; uint64_t cap; memcpy(&buf, (uint8_t *)out, 8); memcpy(&cap, (uint8_t *)out + 8, 8);
    if (!buf || !cap) return RES_OK;                         // same as the SDK: if String has no buffer, the text is not read
    memset(buf, 0, cap);
    if (arg[ARG_UTF8]) swkbd_u16_to_u8(u16, n, (char *)buf, cap);   // String's +8 stays the game's capacity: ReadCloseResultAndString only reads it (Pikmin 4's sdk+0x39b81c)
    else memcpy(buf, u16, (n + 1) * 2 <= cap ? n * 2 : (cap / 2 - 1) * 2);
    { const char *lag = getenv("DM_TEST_SWKBD_LAG_MS"); if (lag) usleep((useconds_t)atoi(lag) * 1000); }   // test: slow down "keyboard handed back → the game's thread gets the result" to verify that auto-accept does not jump the gun
    return RES_OK;
}

HLE_FORCE("_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE", "software keyboard applet → host native input box (DM_KBD gives the text directly)",
          Result, h_swkbd_Show, void *out, const void *arg) {
    DM_APPLET("software keyboard");
    return swkbd_show(out, arg, front_text_input);
}
HLE_FORCE("_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgENS0_7TriggerE", "the same with what opened it (a button or a touch), which only places the applet's cursor",
          Result, h_swkbd_ShowTrig, void *out, const void *arg, int trigger) { (void)trigger; return h_swkbd_Show(out, arg); }

// ---------- InlineKeyboard (Super Mario 3D World + Bowser's Fury) ----------
// On hardware Initialize starts a resident keyboard applet (swkbd::detail::InlineKeyboardImpl::Launch -> applet::CreateLibraryApplet); after that Calc collects its results every frame and calls the callbacks the game registered,
// Appear / Disappear / SetInputText / SetCursorPos send requests through applet storage, and GetImage takes the keyboard picture from shared memory. The host has no applet proxy: entering the save select after the character select, Initialize crashed on a null pointer in CreateLibraryApplet.
// Every entry that touches the applet is taken over here. Appear arms one request; the next Calc only shows the keyboard (state 3: GRID Autosport closes its prompt on a hidden state that follows a shown
// one, and waited for good without it), and the one after (on hardware the callbacks are called from Calc too) asks for the text the way ShowKeyboard does
// (DM_KBD, else the front end's input box) and hands it to the game's changed-string and enter callbacks, or calls its cancel callback (no callbacks, no input box, or the player cancelled).
// No picture (GetImage reports none). Monster Hunter Rise names the hunter, the Palico and the Palamute through it; with every Appear counted as a cancel the name box stayed empty for good
// The constructor, GetRequiredWorkBufferSize / GetImageMemoryRequirement / GetRequiredStringBufferSize and InputText::Set are pure computations and keep running in the SDK
typedef void (*ikb_cb0)(void);
// fin_init / released: callbacks the applet makes from Calc once Initialize / UnsetUserWordInfo have finished (Monster Hunter Rise, SDK 11); the host makes them on the next Calc
// The arguments of the changed-string and enter callbacks, as the game reads them (Monster Hunter Rise's callbacks main+0x6fb3910 / main+0x6fb3afc): the text inline, then its length;
// the changed-string one adds three cursor positions. AppearArg: textMaxLength at +0x20 (as libnx's SwkbdAppearArg)
typedef struct { uint16_t str[502]; int32_t length, dic_start, dic_end, cursor; } ikb_str_arg;
_Static_assert(offsetof(ikb_str_arg, length) == 0x3ec && offsetof(ikb_str_arg, cursor) == 0x3f8, "swkbd ChangedStringArg / DecidedEnterArg");
typedef void (*ikb_cb1)(const ikb_str_arg *);
// state: what Calc returns (nn::swkbd::State as Monster Hunter Rise reads it at main+0x6fb3e6c: it finishes an entered name only when Calc returns 1 after a non-zero value):
// 0 until initialization has finished, 1 ready / hidden, 3 shown. The hook used to return nothing, leaving w0 as whatever the host last held
static struct { const void *kb; ikb_cb0 cancel, fin_init, released, finished; ikb_cb1 enter, changed; int pending, fin_init_due, released_due, finished_due, echo_due, max_len, state, kind; } g_ikb[4];   // finished: called on the Calc after Disappear (the keyboard has closed)
static ikb_str_arg g_ikb_text[4];   // each keyboard's text as SetInputText last set it: what Appear is answered with and the box starts from
static pthread_mutex_t g_ikb_mu = PTHREAD_MUTEX_INITIALIZER;
static int ikb_slot(const void *kb) {   // the caller holds the lock
    for (int i = 0; i < 4; i++) if (g_ikb[i].kb == kb) return i;
    for (int i = 0; i < 4; i++) if (!g_ikb[i].kb) { g_ikb[i].kb = kb; return i; }
    return -1;
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard10InitializeEPv", "inline keyboard: no applet started (the host has no applet proxy), reports success", unsigned, h_ikb_Init, void *kb, void *work) {
    (void)work; pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) { g_ikb[i].fin_init_due = 1; memset(&g_ikb_text[i], 0, sizeof g_ikb_text[i]); } pthread_mutex_unlock(&g_ikb_mu);
    if (i < 0 || LOG_ON(hle)) LOG("swkbd: inline keyboard Initialize %p (the host starts no applet; Appear asks for the text the way ShowKeyboard does)%s", kb, i < 0 ? "[RED] registration table full" : "");
    return 1;
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard8FinalizeEv", "inline keyboard: no applet started, nothing to close", void, h_ikb_Fin, void *kb) {
    pthread_mutex_lock(&g_ikb_mu); for (int i = 0; i < 4; i++) if (g_ikb[i].kb == kb) memset(&g_ikb[i], 0, sizeof g_ikb[i]); pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboardD1Ev", "inline keyboard destructor: no applet started, only clears the registration", void, h_ikb_Dtor, void *kb) { h_ikb_Fin(kb); }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard24SetDecidedCancelCallbackEPFvvE", "inline keyboard: records the cancel callback", void, h_ikb_SetCancel, void *kb, ikb_cb0 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].cancel = fn; pthread_mutex_unlock(&g_ikb_mu);
}
#define IKB_IGNORE_CB(mangled, cname) \
    HLE_FORCE(mangled, "inline keyboard: callbacks are recorded, never called (the keyboard never confirms / edits text / moves the cursor)", void, cname, void *kb, void *fn) { (void)kb; (void)fn; }
IKB_IGNORE_CB("_ZN2nn5swkbd14InlineKeyboard22SetMovedCursorCallbackEPFvPKNS0_14MovedCursorArgEE", h_ikb_SetMoved)
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard23SetDecidedEnterCallbackEPFvPKNS0_15DecidedEnterArgEE", "inline keyboard: records the enter callback", void, h_ikb_SetEnter, void *kb, ikb_cb1 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].enter = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard24SetChangedStringCallbackEPFvPKNS0_16ChangedStringArgEE", "inline keyboard: records the changed-string callback", void, h_ikb_SetChanged, void *kb, ikb_cb1 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].changed = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard27SetFinishedKeyboardCallbackEPFvvE", "inline keyboard: records the finished callback, called on the next Calc after Disappear", void, h_ikb_SetFinished, void *kb, ikb_cb0 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].finished = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard6AppearERKNS0_9AppearArgE", "inline keyboard appears: the next Calc asks for the text (DM_KBD or the front end's input box)", void, h_ikb_Appear, void *kb, const void *arg) {
    int32_t max = 0; uint32_t type = 0; uint16_t key[2] = {0}; if (arg) { memcpy(&max, (const uint8_t *)arg + 0x20, 4); memcpy(&type, arg, 4); memcpy(key, (const uint8_t *)arg + ARG_LEFT_KEY, 4); }   // the type and the two keys lie as in the config above
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) { g_ikb[i].pending = 1; g_ikb[i].echo_due = 1; g_ikb[i].state = 3; g_ikb[i].max_len = max > 0 && max <= 500 ? max : 0; g_ikb[i].kind = swkbd_kind(type, 0, 0, key[0], key[1]); } pthread_mutex_unlock(&g_ikb_mu);
    LOGQ(hle, "swkbd: inline keyboard Appear %p (at most %d characters) → shown on the next tick, text asked for on the one after", kb, max);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard9DisappearEv", "inline keyboard hidden: the finished callback follows on the next Calc", void, h_ikb_Disappear, void *kb) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) { g_ikb[i].pending = 0; g_ikb[i].echo_due = 0; g_ikb[i].finished_due = 1; if (g_ikb[i].state) g_ikb[i].state = 1; } pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard4CalcEv", "inline keyboard per-frame update: a pending Appear gets the text and the game's callbacks; returns the keyboard state", int, h_ikb_Calc, void *kb) {
    ikb_cb0 fn = NULL, init = NULL, rel = NULL, fin = NULL; ikb_cb1 enter = NULL, changed = NULL; int ask = 0, max = 0, kind = 0;
    ikb_cb1 echo = NULL; ikb_str_arg start; memset(&start, 0, sizeof start);
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb);
    if (i >= 0) start = g_ikb_text[i];
    if (i >= 0 && g_ikb[i].fin_init_due) { if (!g_ikb[i].state) g_ikb[i].state = 1; if (g_ikb[i].fin_init) { g_ikb[i].fin_init_due = 0; init = g_ikb[i].fin_init; } }
    if (i >= 0 && g_ikb[i].released_due && g_ikb[i].released) { g_ikb[i].released_due = 0; rel = g_ikb[i].released; }
    if (i >= 0 && g_ikb[i].finished_due) { g_ikb[i].finished_due = 0; fin = g_ikb[i].finished; }
    if (i >= 0 && g_ikb[i].echo_due) { g_ikb[i].echo_due = 0; echo = g_ikb[i].changed; }
    else if (i >= 0 && g_ikb[i].pending) { g_ikb[i].pending = 0; ask = 1; fn = g_ikb[i].cancel; enter = g_ikb[i].enter; changed = g_ikb[i].changed; max = g_ikb[i].max_len; kind = g_ikb[i].kind; }
    pthread_mutex_unlock(&g_ikb_mu);
    if (init) init();   // guest code, called on the guest thread that called Calc (as on hardware)
    if (rel) rel();
    if (fin) fin();
    // The keyboard answers Appear with a changed-string callback holding the text it starts from, before anything is typed. GRID Autosport (SDK 8) drops the first callback after it opens
    // the keyboard as that answer (main+0x23c930); without it the typed name was the one dropped and the name box stayed empty
    if (echo) echo(&start);
    if (!ask) return i >= 0 ? g_ikb[i].state : 0;
    char text[502 * 3 + 1]; int r = 0;
    static char init_text[502 * 3 + 1];   // off the guest stack, as the answer below
    swkbd_u16_to_u8(start.str, 502, init_text, sizeof init_text);
    if (enter) {   // as swkbd_show: DM_KBD answers without a box; the guest clock stands still while the box is up
        const char *script = getenv("DM_KBD");
        if (script) { snprintf(text, sizeof text, "%s", script); r = 1; }
        else { guest_clock_freeze_for(2, 1); g_swkbd_kind = kind; r = front_text_input("", "", "", init_text, max, text, sizeof text); g_swkbd_kind = 0; guest_clock_freeze_for(2, 0); }
    }
    LOGQ(hle, "swkbd: inline keyboard %p → %s%s%s", kb, r > 0 ? "OK '" : enter ? "cancel" : "no enter callback, cancel", r > 0 ? text : "", r > 0 ? "'" : "");
    pthread_mutex_lock(&g_ikb_mu); if (g_ikb[i].kb == kb) g_ikb[i].state = 1; pthread_mutex_unlock(&g_ikb_mu);   // the keyboard closes once the text is decided or cancelled
    if (r <= 0) { if (fn) fn(); return 1; }
    static ikb_str_arg a; memset(&a, 0, sizeof a);   // one keyboard request at a time; static keeps 1 KB off the guest stack
    size_t n = swkbd_u8_to_u16(text, max > 0 ? (size_t)max : 500, a.str, 502);
    a.length = (int32_t)n; a.cursor = (int32_t)n;
    if (changed) changed(&a);
    enter(&a);
    return 1;
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard29SetFinishedInitializeCallbackEPFvvE", "inline keyboard: records the finished-initialize callback, called on the next Calc after Initialize", void, h_ikb_SetFinInit, void *kb, ikb_cb0 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].fin_init = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard31SetReleasedUserWordInfoCallbackEPFvvE", "inline keyboard: records the released-user-words callback, called on the next Calc after UnsetUserWordInfo", void, h_ikb_SetReleased, void *kb, ikb_cb0 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].released = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard15SetUserWordInfoERKNS0_12UserWordInfoE", "inline keyboard user words (sent through applet storage): the host keeps none", Result, h_ikb_SetWords, void *kb, const void *info) { (void)kb; (void)info; return RES_OK; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard17UnsetUserWordInfoEv", "inline keyboard user words released: the released callback follows on the next Calc", Result, h_ikb_UnsetWords, void *kb) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].released_due = 1; pthread_mutex_unlock(&g_ikb_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard25SetCustomizedDictionariesERKNS0_23CustomizedDictionarySetE", "inline keyboard dictionaries (applet storage): the host keeps none", Result, h_ikb_SetDict, void *kb, const void *d) { (void)kb; (void)d; return RES_OK; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard27UnsetCustomizedDictionariesEv", "inline keyboard dictionaries: none kept", Result, h_ikb_UnsetDict, void *kb) { (void)kb; return RES_OK; }
// Appearance setters (sent to the applet with the next request): the host shows no keyboard, so they are ignored
#define IKB_IGNORE(mangled, cname, ...) HLE_FORCE(mangled, "inline keyboard appearance setting (the host does not show the keyboard, ignored)", void, cname, void *kb, __VA_ARGS__) { (void)kb; }
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard13SetWindowModeENS1_10WindowModeE", h_ikb_SetWinMode, int m)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard14SetFooterAlphaEf", h_ikb_SetFooterA, float a)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard14SetKeytopAlphaEf", h_ikb_SetKeyA, float a)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard14SetKeytopScaleEf", h_ikb_SetKeyScale, float a)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard18SetKeytopTranslateEff", h_ikb_SetKeyMove, float x, float y)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard15SetTouchEnabledEb", h_ikb_SetTouch, unsigned on)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard26SetHardwareKeyboardEnabledEb", h_ikb_SetHwKbd, unsigned on)
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard26IsUsedTouchPointByKeyboardEii", "inline keyboard touch hit test: the keyboard is never shown", unsigned, h_ikb_TouchHit, void *kb, int x, int y) { (void)kb; (void)x; (void)y; return 0; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard12GetMaxHeightEv", "inline keyboard height on screen: 400 of the 720 lines (the keyboard is never shown)", int, h_ikb_MaxH, void *kb) { (void)kb; return 400; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard12SetInputTextERKNS0_9InputTextE", "inline keyboard: the text it starts from", void, h_ikb_SetText, void *kb, const void *t) {   // InputText: UTF-16, at most 500 units and a 0
    ikb_str_arg a; memset(&a, 0, sizeof a);
    if (t) while (a.length < 500 && ((const uint16_t *)t)[a.length]) { a.str[a.length] = ((const uint16_t *)t)[a.length]; a.length++; }
    a.cursor = a.length;
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb_text[i] = a; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard12SetCursorPosEi", "inline keyboard: set cursor (the host does not show it, ignored)", void, h_ikb_SetCursor, void *kb, int pos) { (void)kb; (void)pos; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard8GetImageEPvm", "inline keyboard image: none (returns false)", unsigned, h_ikb_GetImage, void *kb, void *buf, size_t n) { (void)kb; (void)buf; (void)n; return 0; }
// The keyboard draws into a 1280 × 720 picture on hardware; Monster Hunter Rise makes three textures of this size for it (a 0 × 0 answer made its texture creation return null, then a null read at main+0x7713044)
HLE_FORCE("_ZNK2nn5swkbd14InlineKeyboard13GetWindowSizeEPiS2_", "inline keyboard window size: 1280 × 720 as on hardware (no picture is ever delivered)", void, h_ikb_WinSize, const void *kb, int *w, int *h) { (void)kb; if (w) *w = 1280; if (h) *h = 720; }

// ---------- ModelessKeyboard (SDK 20 and later) ----------
// A keyboard over the running game that hands over no text: what is typed reaches the game as nn::hid keyboard input, and the callbacks only say that it was confirmed or cancelled. The object
// is a pointer to the game's work buffer, where the SDK keeps the state (+0x10: 0 not started, 1 appearing, 2 shown, 3 going, 4 hidden) and the callbacks with their user pointers; its own setters
// write them there and keep running. Initialize, Appear, Disappear and Calc talk to the applet, which the host does not have
// Appear asks for the text with the host's input box, as the inline keyboard does, and Calc then types it: one key press per call, with a release between, and the confirm after the last.
// Only characters on a US keyboard can be typed, and the box can't delete what the game already holds.
enum { MKB_STATE = 0x10, MKB_ON_INIT = 0x20, MKB_ON_CONFIRM = 0x30, MKB_ON_CANCEL = 0x38, MKB_USERS = 0x28, MKB_MUTEX = 0x1f0, MKB_SIZE = 0x280 };   // MKB_USERS: from a callback to its user pointer
enum { MKB_MAX = 1023 };
static char g_mkb_text[MKB_MAX + 2]; static size_t g_mkb_at; static bool g_mkb_down;   // one extra byte to detect truncation before typing
static int32_t *mkb_state(void **kb) { return !g_is_arm32 && kb && *kb ? (int32_t *)((uint8_t *)*kb + MKB_STATE) : NULL; }
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard10InitializeEPvm", "modeless keyboard: no applet started; ready on the next Calc", unsigned, h_mkb_Init, void **kb, void *work, size_t n) {
    // ponytail: where a 32-bit SDK keeps the callbacks is not known, and the object is 4 bytes. It stays empty, so the other calls do nothing; read the offsets from a 32-bit SDK 20 when a game has one
    if (g_is_arm32) { *(uint32_t *)kb = 0; LOG("[RED] swkbd: modeless keyboard of a 32-bit game: not supported yet"); return 0; }
    if (!work || n < MKB_SIZE || *kb == work) return 0;
    memset(work, 0, MKB_SIZE);
    void *mutex = guest_sym("_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi"); if (mutex) guest_call(mutex, GUEST_P((uint8_t *)work + MKB_MUTEX), 1, 0, 0);   // the setters lock it
    *kb = work; LOGQ(hle, "swkbd: modeless keyboard Initialize (the host starts no applet; Appear asks for the text the way ShowKeyboard does)");
    return 1;
}
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard6AppearERKNS0_19ModelessKeyboardArgE", "modeless keyboard appears: the text is asked for on the next Calc", unsigned, h_mkb_Appear, void **kb, const void *arg) {
    (void)arg; int32_t *st = mkb_state(kb); if (!st || *st != 4) return 0;
    *st = 1; return 1;
}
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard9DisappearEv", "modeless keyboard hidden: the rest of the text is dropped", unsigned, h_mkb_Disappear, void **kb) {
    int32_t *st = mkb_state(kb); if (!st || *st != 2) return 0;
    dm_kbd_press(-1); *st = 4; return 1;
}
static bool mkb_ask(void) {
    const char *script = getenv("DM_KBD"); int r = 1; g_mkb_text[0] = 0; g_mkb_at = 0; g_mkb_down = false;
    if (script) snprintf(g_mkb_text, sizeof g_mkb_text, "%s", script);
    else {
        guest_clock_freeze_for(2, 1); g_swkbd_kind = SWKBD_US_KEYS;
        r = front_text_input("", "", "", "", MKB_MAX, g_mkb_text, sizeof g_mkb_text);
        g_swkbd_kind = 0; guest_clock_freeze_for(2, 0);
    }
    // Once a key reaches the game it cannot be taken back. Check the whole answer, including scripted input.
    if (r > 0) for (size_t i = 0; g_mkb_text[i]; i++) {
        if (i == MKB_MAX || !kbd_us_key((uint8_t)g_mkb_text[i])) {
            LOG("[RED] swkbd: modeless input cancelled before typing. Use up to %d characters from a US keyboard.", MKB_MAX);
            return false;
        }
    }
    LOGQ(hle, "swkbd: modeless keyboard → %s, %zu bytes", r > 0 ? "OK" : r == 0 ? "cancel" : "no window, treated as cancel", r > 0 ? strlen(g_mkb_text) : 0);
    return r > 0;
}
// The next key event of the text; false when all of it is typed
static bool mkb_type(void) {
    if (g_mkb_down) { g_mkb_down = false; dm_kbd_press(0); return true; }
    if (!g_mkb_text[g_mkb_at]) return false;
    dm_kbd_press((uint8_t)g_mkb_text[g_mkb_at++]); g_mkb_down = true; return true;
}
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard4CalcEv", "modeless keyboard per-frame update: the initialized callback; the text asked for, typed and confirmed, or a cancel; returns the state", int, h_mkb_Calc, void **kb) {
    int32_t *st = mkb_state(kb); if (!st) return 0;
    int at;
    if (*st == 0) at = MKB_ON_INIT;
    else if (*st == 1) { if (mkb_ask()) { dm_kbd_press(0); return *st = 2; } at = MKB_ON_CANCEL; }
    else if (*st == 2) { if (mkb_type()) return 2; dm_kbd_press(-1); at = MKB_ON_CONFIRM; }
    else return *st;
    *st = 4;
    void (*fn)(void *const *), *user; memcpy(&fn, (uint8_t *)*kb + at, 8); memcpy(&user, (uint8_t *)*kb + at + MKB_USERS, 8);
    if (fn) fn(&user);   // guest code on the guest thread that called Calc; the argument holds only the user pointer
    return kb && *kb ? *st : 0;
}
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard8FinalizeEv", "modeless keyboard: no applet to close", void, h_mkb_Fin, void **kb) { if (g_is_arm32) return; dm_kbd_press(-1); *kb = NULL; }
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboardD1Ev", "modeless keyboard: no applet to close", void, h_mkb_D1, void **kb) { if (g_is_arm32) return; dm_kbd_press(-1); *kb = NULL; }
