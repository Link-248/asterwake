// Server environment queries offline (hle_offline.c, from PR #1199): the takeovers are looked up by their mangled names in the real swforce registrations, so a missing or misspelled
// one fails, as it would fall through to the SDK's nsd client and abort on a host that serves no nsd service
#include <stdint.h>
#define ALBUM_TEST
int vka_png_rgb(const char *path, const uint8_t *rgb, int w, int h);
#include "services/hle_offline.c"
#include <mach-o/getsect.h>

static int unexpected, checks, failed;
void hle_bind_system_event(void *ev, int autoclear) { (void)ev; (void)autoclear; unexpected++; }
void dm_applet_enter(const char *name) { (void)name; unexpected++; }
void dm_applet_leave(void) { unexpected++; }
// hle_offline.c's socket overloads go to the host's sockets (hle_net.c): none may run here
int dm_sk_socket(int f, int t, int p) { (void)f; (void)t; (void)p; unexpected++; return -1; }
int dm_sk_bind(int fd, const void *a, unsigned n) { (void)fd; (void)a; (void)n; unexpected++; return -1; }
int dm_sk_connect(int fd, const void *a, unsigned n) { (void)fd; (void)a; (void)n; unexpected++; return -1; }
int dm_sk_shutdown(int fd, int how) { (void)fd; (void)how; unexpected++; return -1; }
int dm_sk_name(int fd, void *a, unsigned *n, int peer) { (void)fd; (void)a; (void)n; (void)peer; unexpected++; return -1; }
int dm_sk_getopt(int fd, int l, int o, void *v, unsigned *n) { (void)fd; (void)l; (void)o; (void)v; (void)n; unexpected++; return -1; }
int dm_sk_setopt(int fd, int l, int o, const void *v, unsigned n) { (void)fd; (void)l; (void)o; (void)v; (void)n; unexpected++; return -1; }
int dm_sk_fcntl(int fd, int c, int v) { (void)fd; (void)c; (void)v; unexpected++; return -1; }
long dm_sk_recvfrom(int fd, void *d, unsigned long n, int f, void *a, unsigned *an) { (void)fd; (void)d; (void)n; (void)f; (void)a; (void)an; unexpected++; return -1; }
long dm_sk_sendto(int fd, const void *d, unsigned long n, int f, const void *a, unsigned an) { (void)fd; (void)d; (void)n; (void)f; (void)a; (void)an; unexpected++; return -1; }
int dm_sk_poll(void *fds, uint64_t n, int ms) { (void)fds; (void)n; (void)ms; unexpected++; return -1; }
int dm_sk_select(int n, const uint64_t *r, const uint64_t *w, const uint64_t *e, const int64_t *tv) { (void)n; (void)r; (void)w; (void)e; (void)tv; unexpected++; return -1; }
int dm_sk_errno(void) { unexpected++; return 0; }
extern const struct mach_header_64 _mh_execute_header;
#define CHECK(c, msg) do { checks++; if (!(c)) { failed++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)
static void *hook(const char *name) {
    unsigned long bytes = 0;
    const hle_force_ent *entries = (const hle_force_ent *)getsectiondata(&_mh_execute_header, "__DATA", "swforce", &bytes);
    void *fn = NULL;
    unsigned count = 0;
    for (size_t i = 0; entries && i < bytes / sizeof *entries; i++) {
        if (strcmp(entries[i].name, name)) continue;
        count++; fn = entries[i].fn;
        CHECK(entries[i].why && entries[i].why[0], "takeover has a reason");
    }
    CHECK(count == 1 && fn, name);
    return count == 1 ? fn : NULL;
}
static int png_w, png_h, shots; static uint8_t png_px[6]; static char png_path[1100];
int vka_png_rgb(const char *path, const uint8_t *rgb, int w, int h) { snprintf(png_path, sizeof png_path, "%s", path); png_w = w; png_h = h; memcpy(png_px, rgb, 6); return 1; }
void dm_gfx_shot_at(long k, const char *path) { (void)k; (void)path; shots++; }
static int page_kind, page_ends, page_reason; static char page_path[0xC01];
int front_web_page(int kind, const char *path, int link_ends, char *url, int cap) { page_kind = kind; page_ends = link_ends; strcpy(page_path, path); if (page_reason == 3) snprintf(url, (size_t)cap, "http://localhost/x"); return page_reason; }
static unsigned tlv(uint8_t *a, unsigned at, int type, const void *d, int n) {
    uint16_t count, t = (uint16_t)type, z = (uint16_t)n; memcpy(&count, a, 2); count++; memcpy(a, &count, 2);
    memcpy(a + at, &t, 2); memcpy(a + at + 2, &z, 2); memcpy(a + at + 8, d, (size_t)n); return at + 8 + (unsigned)n;
}
static void own_pages(void) {   // the argument as the library writes it: the path is a field of 0xC00 bytes
    static uint8_t arg[0x2000], rv[0x1018]; char path[0xC00] = "a.htdocs/index.html?p=1"; uint32_t kind = 2; int before = unexpected; uint64_t len;
    unsigned at = tlv(arg, tlv(arg, 8, 7, &kind, 4), 6, path, sizeof path);
    page_reason = 0; rv[0x1010] = 0xa5;
    CHECK(h_web_Offline(rv, arg) == RES_OK && !rv[0] && page_kind == 2 && page_ends && !strcmp(page_path, path) && rv[0x1010] == 0xa5, "the page the game names is shown, X closes it");
    page_reason = 3; h_web_Offline(rv, arg); memcpy(&len, rv + 0x1008, 8);
    CHECK(rv[0] == 3 && !strcmp((char *)rv + 8, "http://localhost/x") && len == 19, "a link to localhost: its address, counted with its end");
    tlv(arg, at, 4, path, 0x400); page_reason = 1; h_web_Offline(rv, arg); CHECK(!page_ends && rv[0] == 1 && !rv[8], "a callbackable address keeps the page open");
    page_reason = -1; CHECK(h_web_Offline(rv, arg) == RES_OK && rv[0] == 1, "no page here: closed as with B");
    page_kind = 9; arg[14] = arg[15] = 0; memset(arg + 10, 0xff, 2); CHECK(h_web_Offline(rv, arg) == RES_OK && rv[0] == 1 && page_kind == 9, "a broken argument is not followed");
    unexpected = before;
}
static void album_and_pages(void) {
    char d[] = "/tmp/t_album_XXXXXX", a[64], first[1100]; CHECK(mkdtemp(d), "a folder"); snprintf(a, sizeof a, "%s/save/", d); setenv("DM_SAVE", a, 1); mkdir(a, 0755);
    size_t n = 1920 * 1080 * 4; uint8_t *px = malloc(n); for (size_t i = 0; i < n; i++) px[i] = (uint8_t)(i % 251);
    CHECK(h_album_Save(px, 1280 * 720 * 4, 0, 0, 1) == RES_OK && png_w == 1280 && png_h == 720 && !memcmp(png_px, "\0\1\2\4\5\6", 6), "a 1280x720 picture, without its alpha");
    CHECK(strstr(png_path, "/save_album/"), "beside the save, not in it"); strcpy(first, png_path);
    CHECK(h_album_Save7(px, n, 1, 0) == RES_OK && png_w == 1920 && png_h == 1080 && strcmp(first, png_path), "a 1920x1080 picture under a name of its own");
    png_w = 0; CHECK(h_album_Save(px, n - 1, 1, 0, 0) != RES_OK && h_album_Save(px, n, 2, 0, 0) != RES_OK && !png_w, "a short buffer or an unknown size saves nothing");
    CHECK(h_album_SaveCur(0) == RES_OK && shots == 1, "the current picture");
    free(px); snprintf(a, sizeof a, "%s/save_album", d); rmdir(a); snprintf(a, sizeof a, "%s/save", d); rmdir(a); rmdir(d);
    uint8_t rv[0x1018]; memset(rv, 0xa5, sizeof rv); int before = unexpected;
    CHECK(h_web_Offline(rv, NULL) == RES_OK && *(uint32_t *)rv == 1 && !rv[8] && !*(uint64_t *)(rv + 0x1008) && rv[0x1010] == 0xa5, "the game's own page: closed with B, no last URL");
    CHECK(unexpected == before + 2, "it opens and closes its applet"); unexpected = before;
    CHECK(h_web_Page(rv, NULL) == 0x2d2, "a page of the internet: no result");
}
int main(void) {
    own_pages(); page_reason = -1;
    album_and_pages();
    {   // Local wireless is off. A game distinguishes an unavailable service from a call made before initialization.
        int n = 7;
        CHECK(h_ldn_Init() == (203 | 22 << 9), "local wireless unavailable: 2203-0022");
        CHECK(h_ldn_OpenSta() == (203 | 37 << 9), "no station after initialization failed: 2203-0037");
        CHECK(h_ldn_Scan(NULL, &n, 0, NULL, 0) == (203 | 37 << 9) && !n, "no scan results: 2203-0037");
    }
    int (*type)(void) = hook("_ZN2nn3nsd35GetApplicationServerEnvironmentTypeEv");
    void (*identifier)(char *) = hook("_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE");
    if (type && identifier) {
        struct { char value[8]; uint8_t guard[8]; } env;
        memset(&env, 0xa5, sizeof env);
        identifier(env.value);
        CHECK(!memcmp(env.value, "lp1\0\0\0\0\0", 8), "the environment identifier is retail lp1");
        for (size_t i = 0; i < sizeof env.guard; i++) CHECK(env.guard[i] == 0xa5, "identifier writes only its eight-byte output");
        // oe::ServerEnvironmentType 1 is lp1 (the game's enum-to-name table): the type agrees with the identifier. oe::GetServerEnvironmentType reaches it through the sdk's PLT
        CHECK(type() == 1, "the server environment type is retail lp1 (1)");
    }
    // Address to name: a caller that ignores the error still reads terminated strings, and a buffer of size 0 is not written
    typedef int name_info32(const void *, unsigned, char *, unsigned, char *, unsigned, int);
    typedef int name_info64(const void *, unsigned, char *, size_t, char *, size_t, int);
    name_info32 *n32[2] = {hook("_ZN2nn6socket11GetNameInfoEPK8sockaddrjPcjS4_ji"), hook("_ZN2nn6socket11GetNameInfoEPK8sockaddrjPcjS4_jiPKNS0_14ResolverOptionEm")};
    name_info64 *n64[2] = {hook("_ZN2nn6socket11GetNameInfoEPKNS0_8SockAddrEjPcmS4_mNS0_12NameInfoFlagE"), hook("_ZN2nn6socket11GetNameInfoEPKNS0_8SockAddrEjPcmS4_mNS0_12NameInfoFlagEPKNS0_14ResolverOptionEm")};
    for (int i = 0; i < 4; i++) {
        char h[2] = "h", v[2] = "v"; int first, second;
        if (i < 2 ? !n32[i] : !n64[i - 2]) continue;
        if (i < 2) { first = n32[i]("", 16, h, 0, v, 2, 0); CHECK(*h == 'h' && !*v, "only the service name is cleared"); second = n32[i]("", 16, h, 2, NULL, 2, 0); }
        else { first = n64[i - 2]("", 16, h, 0, v, 2, 0); CHECK(*h == 'h' && !*v, "only the service name is cleared"); second = n64[i - 2]("", 16, h, 2, NULL, 2, 0); }
        CHECK(first == SK_EAI_FAIL && second == SK_EAI_FAIL && !*h, "no name, and an error");
    }
    static const char *const texts[] = {"_ZN2nn6socket11GAIStrErrorEi", "_ZN2nn6socket11GAIStrErrorENS0_7AiErrnoE", "_ZN2nn6socket9HStrErrorEi", "_ZN2nn6socket9HStrErrorENS0_6HErrnoE"};
    for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) { const char *(*text)(int) = hook(texts[i]); CHECK(text && text(1) && *text(1), "a resolver error has a text"); }
    CHECK(unexpected == 0, "environment queries need no event, applet or network operation");
    printf("server environment: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}

void *guest_sym(const char *name) { (void)name; return NULL; }   // hle_offline.c looks up the SDK's prepo AsyncContext constructor; a unit test has no guest
