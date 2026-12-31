// Exercise the shared host's real parser with synthetic pack metadata, without JNI or game assets.
#include "base/generic_profile.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define TITLE "0400ABCD12340000"
#define MAIN "11111111111111111111111111111111"
#define SUB  "22222222222222222222222222222222"
#define SDK  "33333333333333333333333333333333"
#define MODS "main subsdk8 sdk"
#define IDS "main=" MAIN "\tsubsdk8=" SUB "\tsdk=" SDK
#define BUILD "v65536\t" IDS

static const char *title = TITLE, *graphics = "nvn";
static char text[4096];
static struct generic_profile p;

static void fixture(const char *mods, const char *reserve, const char *pool, const char *sys, const char *extra) {
    int n = snprintf(text, sizeof text, "provisional\t1\ngraphics\t%s\ntitle_id\t%s\nprogram_id\t%s\n"
               "build\tv65536\t1.2.0\t" IDS "\r\nmodules\t%s\n"
               "mem_reserve\t%s\nmem_alias\t0x1000000000\nmem_stack\t0x10000000\n"
               "app_pool\t%s\nsys_resource\t%s\n%s", graphics, title, title, mods, reserve, pool, sys, extra);
    assert(n > 0 && n < (int)sizeof text);
}

static void replace(const char *from, const char *to) {
    char data[sizeof text]; strcpy(data, text);
    char *at = strstr(data, from); assert(at);
    snprintf(text, sizeof text, "%.*s%s%s", (int)(at - data), data, to, at + strlen(from));
}

static const char *read_profile(void) { return generic_profile_read(&p, text, title, MODS, BUILD); }

int main(void) {
    assert(!dm_generic_render_cond);
    generic_render_configure("1");
    assert(dm_generic_render_cond == 1);
    generic_render_configure("2");
    assert(dm_generic_render_cond == 2);
    generic_render_configure("20");
    assert(!dm_generic_render_cond);
    generic_render_configure("3");
    assert(!dm_generic_render_cond);
    generic_render_configure(NULL);
    assert(dm_generic_render_cond == 2);   // a game without a profile honours its render conditions
    generic_render_configure("10");
    assert(!dm_generic_render_cond);
    generic_render_configure("0");
    assert(!dm_generic_render_cond);

    const char *reserve = "0x1028000000", *pool = "0x240000000";

    fixture(MODS, reserve, pool, "0", "");
    assert(!read_profile());
    assert(p.nmodules == 3 && !strcmp(p.modules[1], "subsdk8") && !strcmp(p.builds[1], SUB));
    assert(!strcmp(p.display, "1.2.0") && !strcmp(p.title_id, TITLE));
    replace("\t1.2.0\t", "\t?\t");   // a dump without control data: unknown, so GetDisplayVersion gives its default
    assert(!read_profile() && !*p.display);
    fixture(MODS, reserve, pool, "0", "");
    assert(!read_profile());
    assert(p.program_id == UINT64_C(0x0400ABCD12340000) && p.used == (UINT64_C(64) << 20));
    assert(p.reserve == UINT64_C(0x1028000000) && p.pool == UINT64_C(0x240000000));
    assert(!p.sys_resource && p.console == 1);
    assert(generic_profile_read(&p, text, "0400EEEE00000000", MODS, BUILD));
    assert(generic_profile_read(&p, text, TITLE, "main sdk", BUILD));
    assert(generic_profile_read(&p, text, TITLE, MODS, "v0\t" IDS));
    assert(generic_profile_read(&p, text, TITLE, MODS, "v65536\tmain=" SUB));
    fixture(MODS, reserve, pool, "0x2000000", "op_mode\thandheld\nmem_used\t83886080\n");
    assert(!read_profile() && p.used == 83886080 && !p.console && p.sys_resource == 0x2000000);
    assert(!DM_GAME_SHADER_KEY_SKIP_LEN); // a pack surveyed before the row keeps its shader keys
    fixture(MODS, reserve, pool, "0x2000000", "op_mode\thandheld\nmem_used\t83886080\nshader_key_skip\t0x7d0+0x18\n");
    assert(read_profile());
    fixture(MODS, reserve, pool, "0x2000000", "op_mode\thandheld\nmem_used\t83886080\nshader_key_skip\t0x770+0x78\n");
    assert(!read_profile() && p.key_skip == 1);
    dm_generic = p;
    assert(DM_GAME_SHADER_KEY_SKIP_OFF == 0x770 && DM_GAME_SHADER_KEY_SKIP_LEN == 0x78);
    fixture(MODS, reserve, pool, "0", "program_id\t" TITLE "\n");
    assert(read_profile());
    fixture(MODS, "184467440737095516160", pool, "0", "");
    assert(read_profile());
    fixture(MODS, "0x1000000000", pool, "0", ""); // no room after the alias region
    assert(read_profile());
    fixture(MODS, reserve, pool, "0x100000000", "");
    assert(read_profile());
    fixture(MODS, reserve, "-1", "0", "");
    assert(read_profile());
    fixture(MODS, reserve, pool, "0", "mem_used\t0x240000000\n");
    assert(read_profile());
    fixture(MODS, "0x1028000001", pool, "0", "");
    assert(read_profile());
    const char *bad[] = {"main ../sdk", "main sdk sdk", "main subsdk8 subsdk1 sdk", "main main", "rtld main"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        fixture(bad[i], reserve, pool, "0", "");
        assert(generic_profile_read(&p, text, TITLE, bad[i], BUILD));
    }
    assert(p.used == 83886080 && !p.console); // failed loads preserve the prior configuration
    title = "0100ABCD12340000";
    fixture(MODS, reserve, "0xCD500000", "0", "");
    assert(!read_profile() && p.program_id == UINT64_C(0x0100ABCD12340000) && p.pool == UINT64_C(0xCD500000));
    title = "0200ABCD12340000";
    fixture(MODS, reserve, pool, "0", "");
    assert(read_profile());
    title = TITLE;
    graphics = "vulkan";   // the game draws with Vulkan itself (vka_guestvk.c)
    fixture(MODS, reserve, pool, "0", "");
    assert(!read_profile());
    graphics = "gl";   // with OpenGL (vka_guestgl.c)
    fixture(MODS, reserve, pool, "0", "");
    assert(!read_profile());
    graphics = "ambiguous";
    fixture(MODS, reserve, pool, "0", "");
    assert(read_profile());
    graphics = "nvn";

    const char *own = "render_cond\ton\nfps_limit\t60\nfps_target\t30\nav1_decoder\tdav1d\nlow_ram_app_pool_mb\t5632\nlow_ram_place_part_mb\t256\nlow_ram_img_cache_max_mb\t1024\npad_layout\tx\n";
    fixture(MODS, reserve, pool, "0", own);
    assert(!read_profile() && !p.own && !p.render_cond && !p.fps_limit && !p.low_ram_app_pool_mb);   // a survey decides none of these
    replace("provisional\t1\n", "own\t1\n");
    assert(!read_profile() && p.own);
    dm_generic = p;
    assert(DM_GAME_FPS_LIMIT == 60 && DM_GAME_FPS_TARGET == 30 && DM_GAME_AV1_DAV1D && !DM_GAME_EXTRAS);
    assert(DM_GAME_LOW_RAM_APP_POOL_MB == 5632 && DM_GAME_LOW_RAM_PLACE_PART_MB == 256 && DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB == 1024);
    generic_render_configure(NULL);
    assert(DM_GAME_RENDER_COND == 1);
    replace("render_cond\ton\n", "");
    assert(!read_profile() && !p.render_cond);
    replace("own\t1\n", "own\t1\nprovisional\t1\n");
    assert(read_profile());
    replace("provisional\t1\n", "");
    replace("fps_limit\t60", "fps_limit\tsixty");
    assert(read_profile());
    puts("t_generic_profile: ok");
}
