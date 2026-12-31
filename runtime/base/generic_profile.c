#include "generic_profile.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct generic_profile dm_generic;
int dm_generic_render_cond;

void generic_render_configure(const char *value) {
    // Honoured in every surveyed game: 2 draws what no recorded report decides, so a pair somebody else writes hides nothing.
    if (!value) { dm_generic_render_cond = dm_generic.own ? dm_generic.render_cond : 2; return; }
    dm_generic_render_cond = value && !strcmp(value, "2") ? 2 : value && !strcmp(value, "1");
}

// Match profile_guess.load_order and the module names accepted by the ExeFS survey.
static int read_modules(struct generic_profile *p, char *list) {
    char *save = NULL;
    int previous = -1;
    for (char *name = strtok_r(list, " ", &save); name; name = strtok_r(NULL, " ", &save)) {
        if (p->nmodules == DM_GENERIC_MAX_MODULES || strlen(name) >= sizeof p->modules[0]) return 0;
        if (p->nmodules && !strcmp(p->modules[p->nmodules - 1], "sdk")) return 0;
        if (!p->nmodules) {
            if (strcmp(name, "main")) return 0;
        } else if (strcmp(name, "sdk")) {
            if (strncmp(name, "subsdk", 6) || strlen(name) != 7 || name[6] < '0' || name[6] > '9') return 0;
            int index = name[6] - '0';
            if (index <= previous) return 0;
            previous = index;
        }
        strcpy(p->modules[p->nmodules++], name);
    }
    return p->nmodules > 0;
}

static int read_size(const char *s, uint64_t *out) {
    int hex = !strncmp(s, "0x", 2) || !strncmp(s, "0X", 2);
    const char *digits = hex ? s + 2 : s;
    if (!*digits || digits[strspn(digits, hex ? "0123456789abcdefABCDEF" : "0123456789")]) return 0;
    errno = 0;
    *out = strtoull(digits, NULL, hex ? 16 : 10);
    return !errno;
}

// game.tsv has one surveyed version with the display string and a build ID for each loaded NSO.
// pack.tsv records the same version and NSOs without the display string.
static int read_build(struct generic_profile *p, char *value, const char *expected) {
    char *display = strchr(value, '\t');
    if (!display) return 0;
    *display++ = 0;
    char *modules = strchr(display, '\t');
    if (!modules) return 0;
    *modules++ = 0;
    size_t len = strlen(value);
    if (strncmp(expected, value, len) || expected[len] != '\t' || strcmp(expected + len + 1, modules)) return 0;
    snprintf(p->display, sizeof p->display, "%s", strcmp(display, "?") ? display : "");   // "?": the survey found no control data
    int n = 0;
    char *save = NULL;
    for (char *field = strtok_r(modules, "\t", &save); field; field = strtok_r(NULL, "\t", &save)) {
        char *id = strchr(field, '=');
        if (!id || n >= p->nmodules) return 0;
        *id++ = 0;
        if (strcmp(field, p->modules[n]) || strlen(id) != 32 || strspn(id, "0123456789abcdef") != 32) return 0;
        strcpy(p->builds[n++], id);
    }
    return n == p->nmodules;
}

// The settings only a profile written by hand has (titles/README.md). A key this host doesn't know is the launcher's or the preparation's
static int read_own(struct generic_profile *p, const char *key, const char *value) {
    const struct { const char *key; int *at; } numbers[] = {
        {"fps_target", &p->fps_target}, {"fps_limit", &p->fps_limit}, {"low_ram_app_pool_mb", &p->low_ram_app_pool_mb},
        {"low_ram_place_part_mb", &p->low_ram_place_part_mb}, {"low_ram_img_cache_max_mb", &p->low_ram_img_cache_max_mb}};
    for (size_t i = 0; i < sizeof numbers / sizeof *numbers; i++) if (!strcmp(key, numbers[i].key)) {
        uint64_t n;
        if (!read_size(value, &n) || n > INT32_MAX) return 0;
        *numbers[i].at = (int)n;
    }
    if (!strcmp(key, "render_cond")) p->render_cond = !strcmp(value, "on");
    if (!strcmp(key, "av1_decoder")) p->av1_dav1d = !strcmp(value, "dav1d");
    return 1;
}

static const char *parse(struct generic_profile *p, char *data, const char *title, const char *pack_modules, const char *pack_build) {
    enum { TITLE, PROGRAM, MODULES, RESERVE, ALIAS, STACK, POOL, SYS_RESOURCE, USED, OPMODE, BUILD, PROVISIONAL, GRAPHICS, KEY_SKIP, OWN };
    const char *const keys[] = {"title_id", "program_id", "modules", "mem_reserve", "mem_alias",
                                "mem_stack", "app_pool", "sys_resource", "mem_used", "op_mode", "build", "provisional", "graphics", "shader_key_skip", "own"};
    uint64_t *const sizes[] = {&p->reserve, &p->alias, &p->stack, &p->pool, &p->sys_resource, &p->used};
    unsigned seen = 0;
    char *build = NULL;
    p->used = UINT64_C(64) << 20; // game.py's default when the rewrite fits in 64 MiB
    p->console = 1;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        line[strcspn(line, "\r")] = 0;
        char *value = strchr(line, '\t');
        if (!value) continue;
        *value++ = 0;
        unsigned k = 0;
        while (k < sizeof keys / sizeof *keys && strcmp(line, keys[k])) k++;
        if (k == sizeof keys / sizeof *keys) {
            if (p->own && !read_own(p, line, value)) return "invalid setting in the game's own profile";
            continue;
        }
        if (seen & (1u << k)) return "duplicate runtime setting in game.tsv";
        seen |= 1u << k;
        switch (k) {
        case TITLE:
        case PROGRAM:
            if (strcmp(value, title)) return "the generated profile belongs to a different title";
            break;
        case MODULES:
            if (strcmp(value, pack_modules) || !read_modules(p, value)) return "invalid or mismatched module list";
            break;
        case BUILD:
            build = value;
            break;
        case PROVISIONAL:
            if (strcmp(value, "1") || p->own) return "game.tsv is not a generated profile";
            break;
        case OWN:   // the launcher writes it first
            p->own = 1;
            break;
        case GRAPHICS:
            // The split can discover NVN while the surveyed renderer is still unknown.
            if (strcmp(value, "nvn") && strcmp(value, "vulkan") && strcmp(value, "gl") && !(getenv("DM_OODLE_SERVE") && !strcmp(value, "unknown")))
                return "this generated profile requires another graphics interface";
            break;
        case OPMODE:
            if (strcmp(value, "console") && strcmp(value, "handheld")) return "invalid operation mode in game.tsv";
            p->console = !strcmp(value, "console");
            break;
        case KEY_SKIP:
            // The split wrote its shader keys with this range as zeros. Another range would miss every shader.
            if (strcmp(value, "0x770+0x78")) return "invalid shader key range in game.tsv";
            p->key_skip = 1;
            break;
        default:
            if (!read_size(value, sizes[k - RESERVE])) return "invalid memory size in game.tsv";
        }
    }
    unsigned required = ((1u << USED) - 1) | (1u << BUILD) | (1u << (p->own ? OWN : PROVISIONAL)) | (1u << GRAPHICS);
    if ((seen & required) != required) return "game.tsv is missing a required runtime setting";
    if (!read_build(p, build, pack_build)) return "the profile version or module builds differ from the pack";
    // The survey's largest address layout is 64 GiB of alias memory plus the other regions.
    // Sizes are bounded before adding, and all region boundaries work on 4 KiB and 16 KiB Android.
    const uint64_t gib = UINT64_C(1) << 30;
    if (!p->alias || !p->stack || p->reserve > 128 * gib || p->alias >= p->reserve || p->stack >= p->reserve ||
        ((p->reserve | p->alias | p->stack) & 0x3fff) ||
        p->alias + p->stack + (UINT64_C(256) << 20) >= p->reserve)
        return "invalid guest address-space partition in game.tsv";
    if (!p->used || p->used >= p->pool || p->pool > 16 * gib ||
        p->sys_resource > UINT32_MAX || (p->sys_resource & 0xfff))
        return "invalid application pool or system resource size in game.tsv";
    strcpy(p->title_id, title);
    p->program_id = strtoull(title, NULL, 16);
    return NULL;
}

const char *generic_profile_read(struct generic_profile *out, const char *text,
                                 const char *title, const char *pack_modules, const char *pack_build) {
    if (strlen(title) != 16 || (strncmp(title, "0100", 4) && strncmp(title, "0400", 4)) || strspn(title, "0123456789ABCDEF") != 16)
        return "invalid selected title ID";
    char *data = strdup(text);
    if (!data) return "out of memory reading game.tsv";
    struct generic_profile next;
    memset(&next, 0, sizeof next);
    const char *error = parse(&next, data, title, pack_modules, pack_build);
    free(data);
    if (!error) memcpy(out, &next, sizeof next);
    return error;
}

// Called before readiness and before nxhost_main, by the launcher or by nxoodle.c. Readiness can return to start() a second time. Publish once, and reject a changed pack.
__attribute__((visibility("default")))
const char *nxhost_configure(const char *text, const char *title, const char *modules, const char *build) {
    struct generic_profile p;
    const char *error = generic_profile_read(&p, text, title, modules, build);
    if (error) return error;
    if (!dm_generic.nmodules) memcpy(&dm_generic, &p, sizeof p);
    else if (memcmp(&p, &dm_generic, sizeof p)) return "the pack changed during launch";
    return NULL;
}

#ifdef __ANDROID__
#include <jni.h>

JNIEXPORT jstring JNICALL Java_dev_nxnative_android_Native_configure(
        JNIEnv *env, jclass cls, jstring profile, jstring id, jstring modules, jstring build) {
    jstring from[] = {profile, id, modules, build};
    const char *text[4] = {0}, *error = NULL;
    int n = 0;
    while (n < 4 && (text[n] = (*env)->GetStringUTFChars(env, from[n], NULL))) n++;
    if (n == 4) error = nxhost_configure(text[0], text[1], text[2], text[3]);
    while (n--) (*env)->ReleaseStringUTFChars(env, from[n], text[n]);
    return error ? (*env)->NewStringUTF(env, error) : NULL;
}
#endif
