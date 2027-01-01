// Which switches the pipelines made before play are compared by (runtime/vulkan/vka_buildset.h), over the real switch table: those that rewrite a module or change a pipeline's
// state count, and paths, logs and what only this start does not
#include "vulkan/vka_buildset.h"
#include "vulkan/vka_switches.h"
#include <stdio.h>
#define ROW(n, d, k, g, on, tmp, s) {#n, #k, #g},
static const struct { const char *name, *kind, *group; } T[] = {VKS_TABLE(ROW)};
static int counts(const char *name) {
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) if (!strcmp(T[i].name, name)) return vkbs_counts(T[i].name, T[i].kind, T[i].group);
    return -1;   // (not in the table: a name this test or the header has wrong)
}
int main(void) {
    static const char *const yes[] = {"DM_VK_RAWLOAD", "DM_VK_RAWGROUP", "DM_VK_PROFILE_EDITS", "DM_VK_PROFILE_EDITS_OPTIONAL", "DM_VK_MESH_PAYLOAD_DIRECT", "DM_VK_MEMU_SHARE", "DM_VK_SAME_SIZE", "DM_VK_MEMU_MANY", "DM_VK_MESH_EMU", "DM_VK_FAIR", "DM_VK_HALF_EVEN", "DM_VK_LOW_BITS", "DM_VK_LOAD_SINK", "DM_VK_EARLY_OUT", "DM_VK_MEMU_VSTORE", "DM_VK_CENTROID", "DM_VK_I64_PTR", "DM_VK_SPEC_FOLD", "DM_VK_SUBGROUP_PIN",
        "DM_VK_FS_NAN_ZERO", "DM_VK_SPV_OVERRIDE", "DM_VK_CLASSIC_RP", "DM_VK_CLIP_CONTROL", "DM_VK_CS_STORAGE_ROBUST", "DM_VK_FOUT_COMPS", "DM_VK_GPL", "DM_VK_GS_LINK", "DM_VK_MESH_EMU_SOA", "DM_VK_PRE_LAYOUT", "DM_VK_VIN_RAW"};
    static const char *const no[] = {"DM_VK_IMPORT_PROGRESS", "DM_VK_LAYER", "DM_VK_LAYER_DIR", "DM_VK_LAYER_DROP", "DM_VK_MEMU_BENCH", "DM_VK_MESH_EMU_RESET", "DM_VK_MESH_SKIP", "DM_VK_MOD_RELEASE", "DM_VK_SHLIB",
        "DM_VK_SHLIB_CHECK", "DM_VK_VERIFY_SCAN", "DM_VK_INSTANCE", "DM_VK_SHADER_STATS", "DM_VK_PSO_ASYNC", "DM_VK_PREWARM", "DM_LOG", "DM_VK_PARTS",
        "DM_VK_PSO_OPT_MEM_MB", "DM_VK_IMG_LOAD_PACK", "DM_VK_SCRATCH_QUIET_MB", "DM_VK_MALLOC_PURGE_MB",
        "DM_VK_RAM_SAVER_ROOM_KEEP", "DM_VK_RAM_SAVER_DIAG"};
    int bad = 0;
    for (size_t i = 0; i < sizeof yes / sizeof *yes; i++) if (counts(yes[i]) != 1) { bad++; printf("FAIL %s should count (%d)\n", yes[i], counts(yes[i])); }
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) if (counts(no[i]) != 0) { bad++; printf("FAIL %s should not count (%d)\n", no[i], counts(no[i])); }
    if (!vkbs_draws_only("DM_VK_CLASSIC_RP") || vkbs_draws_only("DM_VK_RAWLOAD")) { bad++; puts("FAIL the older drawing method alone leaves the compute pipelines as they are"); }
    if (!bad) printf("ok: %zu switches checked\n", sizeof yes / sizeof *yes + sizeof no / sizeof *no);
    return bad != 0;
}
