// The shared host with every game's build-keyed rows (game.py with_extras): the loader leaves each of those builds as it is until the player's pick arrives, then writes it, and
// leaves any other build alone. No game files: a main holds the words the rows expect
#include "guest/loader.c"
#include <assert.h>
struct dm_flags g_flag;
uint64_t now_ns(void) { return 0; }
void gate_register(uint64_t a, const char *k, int n, uint64_t o) { (void)a; (void)k; (void)n; (void)o; }
void hlecount_seal(void) {}
void *hlecount_wrap(const char *kind, const char *name, void *fn) { (void)kind; (void)name; return fn; }
uint64_t resolve_import(module_t *m, const char *name) { (void)m; (void)name; return 0; }
int hle_implements(const char *name) { (void)name; return 0; }
void *dm_bigstack_caller(void *ra) { (void)ra; return NULL; }
int svc_nro_deactivate(module_t *mod) { (void)mod; return 1; }
int vka_low_ram(void) { return 1; }

#define SIZE 0x3000000
static uint8_t *mem, *was;
static module_t m;
static void put(uint64_t off, uint32_t w) { memcpy(mem + off, &w, 4); }
static uint32_t at(uint64_t off) { uint32_t w; memcpy(&w, mem + off, 4); return w; }
static void apply(void) { window_apply(&m); variant_apply(&m); shape_apply(&m); rt_pool_apply(&m); }
static void start(const char *build) {   // a fresh main of that build
    static const struct { uint32_t off, was, now; } w[] = DM_GAME_VARIANT_WORDS;
    unsetenv("DM_WINDOW_SIZE"); unsetenv("DM_PATCH_VARIANT"); unsetenv("DM_VK_PICTURE_ASPECT"); unsetenv("DM_RENDER_PCT"); unsetenv("DM_RT_POOL_MB");
    memset(mem, 0, SIZE);
    m = (module_t){.base = mem, .size = SIZE, .text_end = !strcmp(build, "76a489f3bd3642fa5e18bd83d32c98ba") ? 0x2749480 : SIZE - 0x100000, .ro_off = !strcmp(build, "76a489f3bd3642fa5e18bd83d32c98ba") ? 0x274a000 : SIZE - 0x100000}; strcpy(m.name, "main"); snprintf(m.build_id, sizeof m.build_id, "%s", build);
    int r = variant_row(build, "43");
    if (r >= 0) for (unsigned i = k_vcut[r].first; i < k_vcut[r].first + k_vcut[r].n; i++) put(w[i].off, w[i].was);
    put(0x5bf770, 0x52800000u | 2880 << 5); put(0x5bf774, 0xD65F03C0u); put(0x5bf780, 0x52800000u | 1620 << 5); put(0x5bf784, 0xD65F03C0u);
    if (!strcmp(build, "db93b0125f4850601d61c3edde012f8e")) put(0x646f88, 0x52a7e009u);
    if (!strcmp(build, "76a489f3bd3642fa5e18bd83d32c98ba")) {
        for (uint32_t i = 0; i < 34; i++) { put(0x2849658 + 4 * i, 640 + 40 * i); put(0x2849658 + 4 * (34 + i), 360 + 22 * i); }
        for (int i = 0; i < 8; i++) mem[0x2804ff0 + i] = (uint8_t)(33 - i);
    }
    memcpy(was, mem, SIZE);
}
static int same(void) { return !memcmp(was, mem, SIZE); }

int main(void) {
    mem = malloc(SIZE); was = malloc(SIZE); assert(mem && was && DM_GAME_EXTRAS);
    const char *dkb = "e25c90c1c136638885659fd55bf8a03b", *few = "db93b0125f4850601d61c3edde012f8e", *pkp = "76a489f3bd3642fa5e18bd83d32c98ba", *other = "0123456789abcdef0123456789abcdef";
    const char *all[] = {dkb, few, pkp, other};
    for (int i = 0; i < 4; i++) { start(all[i]); apply(); assert(same()); setenv("DM_VK_PICTURE_ASPECT", "4:3", 1); apply(); assert(same()); }   // nothing picked: not one byte
    start(other); setenv("DM_WINDOW_SIZE", "1280x720", 1); setenv("DM_PATCH_VARIANT", "43", 1); apply(); assert(same());   // another game with the picks
    start(dkb); setenv("DM_WINDOW_SIZE", "1920x1080", 1); apply(); assert(at(0x5bf770) == (0x52800000u | 1920 << 5) && at(0x5bf780) == (0x52800000u | 1080 << 5));
    start(pkp); setenv("DM_WINDOW_SIZE", "1280x720", 1); apply(); assert(!same() && mem[0x2804ff0] == 16 && mem[0x2804ff1] == 15);
    start(few); setenv("DM_WINDOW_SIZE", "2560x1440", 1); setenv("DM_RENDER_PCT", "100", 1); apply(); assert(at(0x646f88) != 0x52a7e009u);
    static const struct { uint32_t off, was, now; } w[] = DM_GAME_VARIANT_WORDS;
    for (int i = 1; i < 3; i++) {
        int r = variant_row(all[i], "43"); assert(r >= 0); unsigned a = k_vcut[r].first, n = k_vcut[r].n;
        start(all[i]); setenv("DM_PATCH_VARIANT", "43", 1); apply(); for (unsigned k = a; k < a + n; k++) assert(at(w[k].off) == w[k].now);
        memcpy(was, mem, SIZE); apply(); assert(same());   // a main that already is the variant
        start(all[i]); setenv("DM_PATCH_VARIANT", "43", 1); put(w[a + n - 1].off, 0x12345678); memcpy(was, mem, SIZE); apply(); assert(same());   // one word is something else: none written
        start(all[i]); setenv("DM_PATCH_VARIANT", "169", 1); apply(); assert(same());
    }
    start(few); setenv("DM_PATCH_VARIANT", "43", 1); setenv("DM_VK_PICTURE_ASPECT", "1:1", 1); apply(); float cam; memcpy(&cam, mem + 0xb52094, 4); assert(cam == 1.0f);   // the layout's shape on top
    puts("t_version_extras: OK");
}
