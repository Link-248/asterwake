// Settings language comparisons through the host hooks. All codes are synthetic;
// no game module, control data, graphics device or font file is needed.
#include "services/hle_sdk16.c"
#include <limits.h>

module_t *g_mod;
int g_nmod;
uint64_t g_t0_ns;
uint64_t now_ns(void) { return 0; }
uint64_t guest_ns(void) { return 0; }
void guest_clock_read_wait(void) {}
static int sdk = 20;
int dm_sdk_major(void) { return sdk; }
int dm_sdk_ounce(void) { return 0; }
int dm_game_imports(const char *prefix) { (void)prefix; return 1; }
module_t *module_of(const void *p) { (void)p; return NULL; }
void *guest_sym(const char *name) { (void)name; return NULL; }
void dm_backtrace(uint64_t fp) { (void)fp; }
void hle_bind_system_event(void *ev, int autoclear) { (void)ev; (void)autoclear; }
void dm_applet_enter(const char *name) { (void)name; }   // hle_oe.c: the shop stand-ins in hle_sdk16.c hold the game out of focus
void dm_applet_leave(void) {}
void hle_signal_system_event(void *ev) { (void)ev; }
uint64_t hle_system_event_binding(void *ev) { (void)ev; return 1; }
int hle_signal_system_event_binding(uint64_t binding) { (void)binding; return 1; }
uint32_t hle_hid_connected_npad(void) { return 0; }
void dm_host_helper_qos(qos_class_t q) { (void)q; }

static int checks, fails;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)
static const char *const codes[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR", "pl", "th"};

static void version(const char *file, const char *want, const char *msg) {
    char v[16]; memset(v, 0xa5, sizeof v);
    if (file) setenv("DM_DISPLAY_VERSION", file, 1); else unsetenv("DM_DISPLAY_VERSION");
    h_oe_DispVer(v);
    CHECK(!strcmp(v, want), msg);
}

int main(void) {
    // No module is loaded, so no profile row matches: the player's file says the version, else the default
    version(NULL, "1.0.0", "a version nothing says is 1.0.0");
    version("1.0.2 b723", "1.0.2 b723", "the whole field, as the console hands it over");
    CHECK(version_from_file("1.0.2", "1.0.2 b723") && version_from_file("?", "1.2.0"), "the file says more than the row");
    CHECK(!version_from_file("1.0.2", "1.0.2") && !version_from_file("1.0.2", "1.0.25") && !version_from_file("1.0", "1.0.2") && !version_from_file("1.0.2", "1.1.0 b7") && !version_from_file("1.0.2", NULL), "else the row stands");
    version("1.3.3", "1.3.3", "the version of the player's file");
    version("?", "1.0.0", "no version in the file's place");
    version("1.2.3.4.5.6.7.8.9", "1.0.0", "a version longer than the field");
    // Check the full matrix: both Chinese spellings match their own script;
    // different scripts, region variants and every unrelated language stay distinct.
    for (int32_t lang = 0; lang < 20; lang++) for (int i = 0; i < 20; i++) {
        char code[8] = {0}; memcpy(code, codes[i], strlen(codes[i]));
        unsigned want = lang == i || (lang == 6 && i == 15) || (lang == 15 && i == 6)
                                 || (lang == 11 && i == 16) || (lang == 16 && i == 11);
        CHECK(h_set_LangEq(&lang, code) == want, "Language == LanguageCode matrix");
        CHECK(h_set_LangEq2(code, &lang) == want, "LanguageCode == Language matrix");
    }
    const int32_t invalid[] = {-1, INT_MIN, 20, INT_MAX};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        CHECK(!h_set_LangEq(&invalid[i], "zh-Hans"), "invalid Language is not equal");
        CHECK(!h_set_LangEq2("zh-Hans", &invalid[i]), "invalid Language is not equal (reversed)");
        CHECK(h_set_LangMake(invalid[i]) == 0, "invalid Make still returns an empty code");
    }
    // A LanguageCode is exactly eight bytes; a missing terminator must not
    // accept an alias prefix or read past the supplied object.
    const char malformed[][8] = {"", "zh", "zh-hans", "zh-HansX", "zh-HantX", "zh-CNxyz", "zh-TWxyz"};
    const int32_t chinese[] = {6, 11, 15, 16};
    for (unsigned i = 0; i < sizeof malformed / sizeof *malformed; i++)
        for (unsigned j = 0; j < sizeof chinese / sizeof *chinese; j++) {
            CHECK(!h_set_LangEq(&chinese[j], malformed[i]), "malformed code is not an alias");
            CHECK(!h_set_LangEq2(malformed[i], &chinese[j]), "malformed code is not an alias (reversed)");
        }
    // Make keeps every exact spelling
    for (int i = 0; i < 20; i++) {
        char expected[8] = {0}; memcpy(expected, codes[i], strlen(codes[i]));
        uint64_t code = h_set_LangMake(i); CHECK(!memcmp(&code, expected, 8), "Make preserves each exact spelling");
    }
    // The list by SDK: how many, and which code stands where a game looks for its own
    static const struct { int sdk, n; const char *at6, *last; } list[] = {{3, 15, "zh-CN", "es-419"}, {4, 18, "zh-CN", "pt-BR"}, {15, 18, "zh-CN", "pt-BR"}, {19, 16, "ko", "pt-BR"}, {20, 16, "ko", "pt-BR"}, {21, 18, "ko", "th"}, {0, 18, "ko", "th"}};
    for (unsigned k = 0; k < sizeof list / sizeof *list; k++) {
        char got[21 * 8]; memset(got, 0xa5, sizeof got); sdk = list[k].sdk;
        CHECK(h_set_AvailLangN() == list[k].n && h_set_AvailLang(got, 21) == list[k].n, "number of languages of this SDK");
        CHECK(!strcmp(got + 6 * 8, list[k].at6) && !strcmp(got + (list[k].n - 1) * 8, list[k].last), "their places");
        CHECK((uint8_t)got[list[k].n * 8] == 0xa5 && h_set_AvailLang(got, 2) == 2, "nothing past the list, no more than asked for");
    }
    printf("language: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
