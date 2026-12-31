// The process runs one game. Java hands over its settings (GameHost.java) before the first GPU check or guest thread: those of the pack's survey, or of a profile written by hand.
#pragma once
#include <stdint.h>

#define DM_GENERIC_MAX_MODULES 12  // main, subsdk0 through subsdk9, sdk
struct generic_profile {
    char title_id[17];
    uint64_t program_id, reserve, alias, stack, pool, used, sys_resource;
    int nmodules, console, key_skip;   // key_skip: shader keys leave out GLSLC's compile information (game.tsv shader_key_skip)
    char modules[DM_GENERIC_MAX_MODULES][16];
    char builds[DM_GENERIC_MAX_MODULES][33];
    char display[16];
    int own;   // a profile written by hand: these settings besides, and a table's row for its build holds without the player's pick
    int render_cond, fps_target, fps_limit, av1_dav1d, low_ram_app_pool_mb, low_ram_place_part_mb, low_ram_img_cache_max_mb;
};

extern struct generic_profile dm_generic;
// Process-wide diagnostic set once before the guest starts, outside the validated pack metadata.
extern int dm_generic_render_cond;
void generic_render_configure(const char *value);
// text: game.tsv rows. The pack's title, modules and build must be the ones it names
const char *generic_profile_read(struct generic_profile *out, const char *text,
                                 const char *title, const char *pack_modules, const char *pack_build);

// game.py's shared header leaves out every name defined here

#define DM_GAME_ID           dm_generic.title_id
#define DM_GAME_PROGRAM_ID   dm_generic.program_id
#define DM_GAME_MEM_RESERVE  dm_generic.reserve
#define DM_GAME_MEM_ALIAS    dm_generic.alias
#define DM_GAME_MEM_STACK    dm_generic.stack
#define DM_GAME_APP_POOL     dm_generic.pool
#define DM_GAME_MEM_USED     dm_generic.used
#define DM_GAME_SYS_RESOURCE dm_generic.sys_resource
#define DM_GAME_OPMODE       dm_generic.console
#define DM_GAME_RENDER_COND  dm_generic_render_cond
#define DM_GAME_FPS_TARGET   dm_generic.fps_target
#define DM_GAME_FPS_LIMIT    dm_generic.fps_limit
#define DM_GAME_AV1_DAV1D    dm_generic.av1_dav1d
#define DM_GAME_EXTRAS       (!dm_generic.own)
#define DM_GAME_LOW_RAM_APP_POOL_MB       dm_generic.low_ram_app_pool_mb
#define DM_GAME_LOW_RAM_PLACE_PART_MB     dm_generic.low_ram_place_part_mb
#define DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB  dm_generic.low_ram_img_cache_max_mb
#define DM_GAME_SHADER_KEY_SKIP_OFF 0x770
#define DM_GAME_SHADER_KEY_SKIP_LEN (dm_generic.key_skip ? 0x78 : 0)
