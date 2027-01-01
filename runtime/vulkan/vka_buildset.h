// The switches that change what the driver compiles for a game's shaders. Pipelines made before play (the import's compute pass and the shader parts, vka_psoparts.c) are found in
// play only if both processes had the same ones: Ocarina of Time's DM_VK_RAWLOAD=1, set at the game's start alone, rewrote over 2,000 modules, and a quarter of its stored parts were
// never found (the Thor, 2026-12-22: the game stood still for up to 38 s). So the set in force is written beside what was made with it and compared at the game's start.
// One switch too many costs a pass that finds everything in the driver's cache; one missing costs the player those freezes
#ifndef VKA_BUILDSET_H
#define VKA_BUILDSET_H
#include <string.h>
// kind and group: vka_switches.h's columns
// (DM_VK_INSTANCE is not one: its variants are made when a run of draws first asks for them, and everything made before play stays as it is)
static inline int vkbs_counts(const char *name, const char *kind, const char *group) {
    static const char *const more[] = {"DM_VK_CLASSIC_RP", "DM_VK_CLIP_CONTROL", "DM_VK_CS_STORAGE_ROBUST", "DM_VK_FOUT_COMPS", "DM_VK_FREE_PARTS", "DM_VK_GPL", "DM_VK_GS_LINK", "DM_VK_MEMU_MANY", "DM_VK_MESH_EMU_SOA", "DM_VK_PIXEL_FIRST", "DM_VK_TBUF_DIRECT", "DM_VK_PRE_LAYOUT", "DM_VK_VIN_RAW"};
    static const char *const no[] = {"DM_VK_IMPORT_PROGRESS", "DM_VK_LAYER", "DM_VK_LAYER_DIR", "DM_VK_LAYER_DROP", "DM_VK_MEMU_BENCH", "DM_VK_MESH_EMU_RESET", "DM_VK_MESH_SKIP", "DM_VK_MOD_RELEASE",
                                     "DM_VK_SHLIB", "DM_VK_SHLIB_CHECK", "DM_VK_VERIFY_SCAN"};   // where files are, tests, and what happens to a module later
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) if (!strcmp(name, more[i])) return 1;
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) if (!strcmp(name, no[i])) return 0;
    return !strcmp(group, "shader") && strcmp(kind, "live") != 0;
}
// One that no compute pipeline depends on. Others are not named here although they are like it (DM_VK_CLIP_CONTROL, DM_VK_VIN_RAW): the app sets them for nearly every game, and
// without them each finished compute record would be another one's
static inline int vkbs_draws_only(const char *name) { return !strcmp(name, "DM_VK_CLASSIC_RP"); }
#endif
