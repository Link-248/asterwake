// Shaders of the Vulkan replay: the game's library (android/SHADERS.md), its entries as VkShaderModules, and NVN programs resolved to one shader per stage.
// The library is <pack folder>/shaders/v-<DMSH_VK_CHAIN>/dmsh_vk.lib beside its inputs.tsv (the pack folder is the one the modules came from, dm_module_dir), or the file
// DM_VK_SHLIB names. One whose chain, Vulkan chain or game is not this host's is refused with a [RED] line: the game runs on with no draws. While this version's library is
// not in the pack yet (the app's delta update makes it, android/SHADERS.md#delta-updates), another v-<V>/ of the pack whose header carries this host's DMSH_VK_ABI is played
// instead (the newest): what the replay reads of it is the same; the new library is taken from the next start. Modules are made at a program's first draw (the submit
// thread), not at nvnProgramSetShaders
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_memu_spv.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/dmsh_chain.h"
#include "../nvn/dmsh_chain_vk.h"
#include "game_profile.h"
#include "vka_spvpatch.h"
#include "vka_gmem.h"
#include "vka_layerreq.h"
#include "vka_cachefile.h"
#include "vka_modmap.h"
#include "vka_partid.h"
#include "vka_psogate.h"
#include "plat/plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#include "vka_mixed_binding.h"

static vka_shlib g_lib; static int g_lib_state;   // 0 not tried, 1 loaded, -1 none
static int g_lib_empty; static dmsh_vk_header g_lib_empty_h;   // no library in the pack: an empty one played, every shader from the run-time layer (lib_load)
static const char *layer_root(void); static void layer_map(const char *root);
static void layer_drop(void *obj) { vka_shlib_close(obj); free(obj); }
static vka_lylife g_ly = VKA_LYLIFE_INIT(layer_drop);   // the run-time layer's mappings (vka_layerreq.h): the current one, and replaced ones while a lookup still holds them
static _Atomic unsigned g_layer_gen = 1; static time_t g_layer_polled; static unsigned g_layer_n;
static char g_lib_path[1024];                       // the library loaded (vka_shader_lib_path)
static int g_kept;                                  // keep marker or an exact generated scan fallback (lib_load; VKA_KEPT_*): the layer verifies the shaders played (vka_prog_shaders)
static _Atomic int g_check_due;                     // DM_VK_SHLIB_CHECK: the check is to run (lib_ready)
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

// How each stage runs the subgroup operations of a library built for sg lanes (DMSH_VK_F_SUBGROUP shaders). A module built for 64 lanes splits ballots and shuffles into
// 32-lane halves, so it is right on 32 or 64 lanes; one built for n lanes, on n. Per stage, in this order: no subgroup operations in the stage on this device = rewritten
// as one-invocation subgroups (single_lane); a size the library is right for that the device may vary and lets a pipeline pin (subgroupSizeControl, the stage in
// requiredSubgroupSizeStages) = pinned to it (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo, vka_pso.c); the device's fixed size right for the library = as built;
// otherwise (a wrong or varying size that cannot be pinned) = one-invocation subgroups too. Mesa Turnip on the Adreno 840 reports 128 lanes (64-128) with fragment and
// compute pinnable: before this, every stage ran the 64-lane modules at up to 128 lanes (black cave walls in DKB); now fragment and compute are pinned to 64 and the
// vertex, tessellation and geometry stages run one-lane subgroups, as on Qualcomm's driver (which has none in those stages). DM_VK_SUBGROUP_PIN (restart): 0 = no pinning,
// 1 = every stage the device lets pin (default), any other value = a VkShaderStageFlags mask of the stages that may pin (0x30: fragment and compute)
static uint32_t g_sg_pin[8]; static uint8_t g_sg_one[8];   // by DMSH_VK_STAGE_*
static int g_cs_lanes;   // the one-lane plan on a size other than 32 or 64: compute exchanges use whole warps
static const uint32_t g_stage_bit[8] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
                                        VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT, VK_SHADER_STAGE_TASK_BIT_EXT, VK_SHADER_STAGE_MESH_BIT_EXT};
void vka_shader_sg_plan(unsigned sg) {   // (t_vk_nvn calls it too: its library is made in memory)
    static const char *const nm[8] = {"vertex", "tess control", "tess evaluation", "geometry", "fragment", "compute", "task", "mesh"};
#define SG_OK(n) (sg == 64 ? ((n) == 32 || (n) == 64) : (n) == sg)
    unsigned pin = 0; int pm = VKA_ENV("DM_VK_SUBGROUP_PIN", 1); uint32_t pin_stages = pm == 1 ? V.subgroup_req_stages : V.subgroup_req_stages & (uint32_t)pm;
    if (V.subgroup_min != V.subgroup_max && pin_stages)
        for (unsigned c = sg; c >= 32 && !pin; c /= 2) if (SG_OK(c) && c >= V.subgroup_min && c <= V.subgroup_max) pin = c;
    // Turnip's geometry stage computes subgroup operations wrong at a pinned 64 (T30, Mesa 26.3: DKB's terrain culling GS 5d537f7630ec3671 left the cave walls black; one-lane
    // subgroups there drew them right, with every other stage pinned). Eden leaves geometry out of Turnip's subgroup stages too. DM_VK_SUBGROUP_GS (restart): 0 = the geometry
    // stage runs one-lane subgroups, 1 = as the device reports; default 0 on VK_DRIVER_ID_MESA_TURNIP, 1 on other drivers
    uint32_t stages = V.subgroup_stages;
    if (!VKA_ENV("DM_VK_SUBGROUP_GS", V.driver_id != VK_DRIVER_ID_MESA_TURNIP)) stages &= ~(uint32_t)VK_SHADER_STAGE_GEOMETRY_BIT;
    char q[256]; size_t qn = 0; q[0] = 0; int one_new = 0;
    for (int i = 0; i < 8; i++) {
        if (i >= DMSH_VK_STAGE_TS && !V.mesh) continue;
        uint32_t b = g_stage_bit[i]; g_sg_pin[i] = 0; g_sg_one[i] = 0;
        if (!(stages & b)) g_sg_one[i] = 1;
        else if (pin && (pin_stages & b)) g_sg_pin[i] = pin;
        else if (!SG_OK(V.subgroup_size) || V.subgroup_min != V.subgroup_max) g_sg_one[i] = 1, one_new = 1;
        qn += (size_t)snprintf(q + qn, sizeof q - qn, "%s%s %s", i ? ", " : "", nm[i], g_sg_one[i] ? "one lane" : g_sg_pin[i] ? (pin == 64 ? "pinned 64" : "pinned 32") : "as built");
        if (qn >= sizeof q) qn = sizeof q - 1;
    }
#undef SG_OK
    g_cs_lanes = g_sg_one[DMSH_VK_STAGE_CS] && V.subgroup_size != 32 && V.subgroup_size != 64;
    VLOGQ(shader, "subgroup shaders (built for %u lanes; the device's %u, %u-%u, pinnable in %#x, pinned in %#x): %s", sg, V.subgroup_size, V.subgroup_min, V.subgroup_max, V.subgroup_req_stages, pin ? pin_stages : 0, q);
    if (g_cs_lanes) VLOGQ(shader, "compute exchanges and reductions use groups of 32 through workgroup memory where possible");
    else if (one_new) VLOGQ(shader, "subgroup shaders: stages whose subgroup size is wrong for the library or varies unpinned run them as one-invocation subgroups");
}
uint32_t vka_shader_sg_pin(int stage) { return stage >= 0 && stage < 8 ? g_sg_pin[stage] : 0; }

// Compute shaders' subgroup shuffles through workgroup memory (the library's DMSH_VK_MOD_SHUFFLE_LDS modules, vk_android_spv.py shuffle_lds). Turnip has no
// arbitrary-index shuffle instruction: ir3 makes each OpGroupNonUniformShuffle a loop of rotates, one pass per distinct (index - lane) in the subgroup, and the translator's
// LDSM / MOVM gathers take up to 24 (agl's upscaler network in DKB, 14a8aaf3e0a9edbd: 10.7 ms a dispatch on the Adreno 840, 2.0 ms with the module through workgroup
// memory). Qualcomm's driver shuffles natively and runs the base module faster (1.7 ms against 1.9). DM_VK_SHUFFLE_LDS (restart): 1 = those modules, 0 = the base ones;
// 2 = the DMSH_VK_MOD_SHUFFLE_ROWS module where the library has one (a third of the barriers in Ocarina of Time's e855420a39e60874; not timed on a device yet), else as 1;
// default 1 on VK_DRIVER_ID_MESA_TURNIP, 0 on other drivers. Needs DMSH_VK_SHARED_MAX bytes of shared memory (the library keeps the modules within it).
// Those modules index workgroup memory by SubgroupId * SubgroupSize + lane. A shader whose subgroup operations run as one-invocation subgroups (single_lane) takes the
// base module instead (cs_variant): the rewrite makes SubgroupSize 1 and the lane 0 but leaves SubgroupId, so every invocation of a subgroup would share one slot
static int g_shuffle_lds = -1;
static void shuffle_plan(void) {
    const char *ev = getenv("DM_VK_SHUFFLE_LDS");
    int want = ev && *ev ? atoi(ev) : V.driver_id == VK_DRIVER_ID_MESA_TURNIP;
    int fits = V.props.limits.maxComputeSharedMemorySize >= DMSH_VK_SHARED_MAX;
    g_shuffle_lds = !fits ? 0 : want == 2 ? 2 : want != 0;
    VLOGQ(shader, "compute subgroup shuffles: %s", g_shuffle_lds == 2 ? "through workgroup memory, values used often kept in rows of their own where the library has the module (DM_VK_SHUFFLE_LDS=2)"
         : g_shuffle_lds ? "through workgroup memory where the library has the module (DM_VK_SHUFFLE_LDS=0: the instruction)"
         : want ? "the instruction (the device's shared memory is under DMSH_VK_SHARED_MAX)" : "the instruction (DM_VK_SHUFFLE_LDS=1: through workgroup memory)");
}
// Half-subgroup shuffles as broadcasts (vka_spv_half_bcast: ir3 makes each shuffle a loop of rotates, a constant lane is one broadcast). Only where the stage the module runs
// in has exactly 64 lanes (pinned by sg_plan, or the device's fixed size) and the device has ballot there, on a 64-lane library. DM_VK_HALF_BCAST (restart): 0 = off;
// 1 = the modules of task, mesh and pixel shaders (default on VK_DRIVER_ID_MESA_TURNIP, 0 on other drivers: Qualcomm's shuffles natively); any other value = a
// VkShaderStageFlags mask of the library stages whose modules take it (0xf0 adds compute's base modules: no difference in PRAGMATA). Adreno 740, GPU busy a frame: Ocarina of
// Time's grass, mesh draws through compute, about 1.7 ms (6 %) lower; pixel shaders with 33 to 65 such shuffles in PRAGMATA's first corridor 89.7 -> 62.9 ms
static uint32_t g_hb_stages;   // VkShaderStageFlags of library stages (sg_plan)
static void half_bcast_plan(unsigned sg) {
    int v = VKA_ENV("DM_VK_HALF_BCAST", V.driver_id == VK_DRIVER_ID_MESA_TURNIP);
    g_hb_stages = sg != 64 || !(V.subgroup_ops & VK_SUBGROUP_FEATURE_BALLOT_BIT) ? 0 : v == 1 ? VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_FRAGMENT_BIT : (uint32_t)v;
    if (g_hb_stages) VLOGQ(shader, "half-subgroup shuffles as broadcasts: in the modules of library stages %#x that run at 64 lanes (DM_VK_HALF_BCAST=0: off)", g_hb_stages);
    else if (v) VLOGQ(shader, "half-subgroup shuffles as broadcasts: off (%s)", sg != 64 ? "the library is not built for 64 lanes" : "no ballot on this device");
}
static int runs_64(int stage) {   // the stage's subgroups have exactly 64 lanes: pinned to 64, or the device's fixed size
    return stage >= 0 && stage < 8 && !g_sg_one[stage] && (V.subgroup_stages & g_stage_bit[stage]) &&
           (g_sg_pin[stage] == 64 || (!g_sg_pin[stage] && V.subgroup_min == 64 && V.subgroup_max == 64));
}
static unsigned g_lib_sg;   // the lanes the library is built for
int vka_shader_cs_short(void) { return g_sg_one[DMSH_VK_STAGE_CS]; }   // compute has no subgroups of the size the library is built for
int vka_shader_cs_64(void) { return g_lib_sg == 64 && runs_64(DMSH_VK_STAGE_CS); }
static void half_bcast(uint64_t key, int run, int lib_stage, uint32_t **w, size_t *nb) {
    if (lib_stage < 0 || lib_stage >= 8 || !(g_hb_stages & g_stage_bit[lib_stage]) || !runs_64(run)) return;
    size_t on = 0; int n = 0; char e[256] = ""; uint32_t *o = vka_spv_half_bcast(*w, *nb / 4, &on, &n, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int c; if (atomic_fetch_add(&c, 1) < 8) VRED("shader %016llx: half-subgroup shuffles not rewritten: %s", (unsigned long long)key, e); } return; }
    static _Atomic int c; if (atomic_fetch_add(&c, 1) < 8) VLOGQ(shader, "shader %016llx: %d half-subgroup shuffles as broadcasts (DM_VK_HALF_BCAST)", (unsigned long long)key, n);
    free(*w); *w = o; *nb = on * 4;
}
static int match_on(int run, unsigned *flags) {
    int env = VKA_ENV("DM_VK_MATCH", 1);
    if (!env || !(V.subgroup_ops & VK_SUBGROUP_FEATURE_BALLOT_BIT) || V.subgroup_size < 32 || run < 0 || run >= 8 || g_sg_one[run] || !(V.subgroup_stages & g_stage_bit[run])) return 0;
    unsigned fl = 0;
    if (V.subgroup_ops & VK_SUBGROUP_FEATURE_VOTE_BIT) fl |= VKA_MATCH_VOTE;
    if (g_sg_pin[run] == 32 || (!g_sg_pin[run] && V.subgroup_max <= 32)) fl |= VKA_MATCH_WAVE32;
    *flags = fl; return 1;
}
static void match_words(uint64_t key, int run, uint32_t **w, size_t *nb) {
    unsigned fl = 0; if (!match_on(run, &fl)) return;
    size_t on = 0; int masks = 0; uint32_t *o = vka_spv_match(*w, *nb / 4, fl, &on, &masks);
    if (!o) return;
    static _Atomic uint64_t made, total; uint64_t n = atomic_fetch_add(&made, 1) + 1, t = atomic_fetch_add(&total, (uint64_t)masks) + (uint64_t)masks;
    if (!(n & (n - 1))) VLOGQ(shader, "Ampere MATCH: %llu modules lowered %llu match masks natively (%016llx; DM_VK_MATCH=0 off)", (unsigned long long)n, (unsigned long long)t, (unsigned long long)key);
    free(*w); *w = o; *nb = on * 4;
}
// DM_VK_ONE_LANE_BASE (restart; default 1): 1 = a one-lane compute shader takes the base module, and single_lane leaves a module that addresses whole subgroups as built;
// 0 = neither (the shuffle module is rewritten like any other)
static _Atomic int g_one_lane_base = -1;
static int one_lane_base(void) {
    if (g_one_lane_base < 0) { const char *ev = getenv("DM_VK_ONE_LANE_BASE"); g_one_lane_base = !(ev && *ev && !atoi(ev)); }
    return g_one_lane_base;
}
static int one_lane_forced(uint64_t key);
static int runs_one_lane(uint64_t key, int stage) { return stage >= 0 && stage < 8 && (g_sg_one[stage] || one_lane_forced(key)); }   // single_lane rewrites its modules
static int one_lane_pick_base(const vka_shader *s) { return (s->e->flags & DMSH_VK_F_SUBGROUP) && one_lane_base() && runs_one_lane(s->key, s->e->stage); }
// The compute module variant a pipeline of s uses: DMSH_VK_MOD_SHUFFLE_LDS (DM_VK_SHUFFLE_LDS=2: _ROWS) where the device takes it and the shader does not run as one lane, else the base
// A derived shader (own_mod: several jobs in one dispatch, a mesh shader's compute form) has only its maker's module: a variant would be the library's, the shader it was made from, which
// reads every job's buffers from the first (seen in the GPU's hang record of Kirby Air Riders on Dev 800, 2026-12-24)
static int cs_variant(const vka_shader *s) {
    if (s->own_mod) return DMSH_VK_MOD_BASE;
    if (g_shuffle_lds < 0) shuffle_plan();
    if (s->e->stage != DMSH_VK_STAGE_CS || !g_shuffle_lds || !vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_SHUFFLE_LDS)) return DMSH_VK_MOD_BASE;
    if (!one_lane_pick_base(s)) return g_shuffle_lds == 2 && vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_SHUFFLE_ROWS) ? DMSH_VK_MOD_SHUFFLE_ROWS : DMSH_VK_MOD_SHUFFLE_LDS;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t seen[32]; static int nseen; int fresh = 1;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < nseen; i++) if (seen[i] == s->key) fresh = 0;
    if (fresh && nseen < 32) seen[nseen++] = s->key; else fresh = 0;
    pthread_mutex_unlock(&mu);
    if (fresh) VLOGQ(shader, "shader %016llx: the base module (one-invocation subgroups; DM_VK_ONE_LANE_BASE)", (unsigned long long)s->key);
    return DMSH_VK_MOD_BASE;
}
static uint32_t cs_bytes(const vka_shader *s) {   // the SPIR-V its pipeline compiles
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, cs_variant(s));
    return m ? m->size : 0;
}
VkShaderModule vka_shader_cs_module(vka_shader *s) {
    int v = cs_variant(s); VkShaderModule m = v != DMSH_VK_MOD_BASE ? vka_shader_module(s, v) : VK_NULL_HANDLE;
    return m ? m : vka_shader_module(s, DMSH_VK_MOD_BASE);   // (that module not made: logged by vka_shader_module; the base one)
}

const char *vka_shader_lib_path(void) { return g_lib_path; }
unsigned vka_shader_lib_differs(void) { return g_lib_state > 0 ? g_lib.differs : 0; }

// Match ShaderLibs.newer at launch, even when two libraries were installed together.
static int library_newer(const char *p, time_t mtime, const char *best, time_t bt) {
    return !*best || mtime > bt || (mtime == bt && strcmp(p, best) > 0);
}

// The launcher verified a complete generated scan. The fallback may have changed since then.
// Only the library actually opened by ABI may use the sampled verification path. No keep marker is created.
static int verify_scan(const char *dir, const char *path, const char *marker) {
    const char *scan = getenv("DM_VK_VERIFY_SCAN");
    const dmsh_vk_header *h = g_lib.h;
    if (!scan || g_lib.by_abi != 1 || !h->entry_count || h->blob_off < sizeof *h || !layer_root()) return 0;
    static const char pad[4];
    const char *hex = "0123456789abcdef";
    if (memcmp(h->vk_chain + 12, pad, sizeof pad) || memcmp(h->inputs + 12, pad, sizeof pad) ||
        strspn(h->vk_chain, hex) != 12 || strspn(h->inputs, hex) != 12 || !strcmp(h->vk_chain, DMSH_VK_CHAIN)) return 0;
    char expected[40], file[1024];
    snprintf(expected, sizeof expected, "%s:%s:%u", h->vk_chain, h->inputs, h->entry_count);
    if (strcmp(scan, expected)) return 0;
    int n = snprintf(file, sizeof file, "%s/shaders/" DMSH_VK_DIR_PREFIX "%s/" DMSH_VK_LIB_FILE, dir, h->vk_chain);
    struct stat st;
    return n > 0 && (size_t)n < sizeof file && !strcmp(file, path) && lstat(marker, &st) < 0 && errno == ENOENT;
}

static int layer_older(char *out, size_t n) {   // (vka_shlib_older_layer in the layer folder)
    char libs[1100]; snprintf(libs, sizeof libs, "%s/lib", layer_root());
    return vka_shlib_older_layer(libs, DMSH_VK_CHAIN, DMSH_CHAIN, DM_GAME_ID, DMSH_VK_ABI, DMSH_VK_SUBGROUP_SIZE, DMSH_VK_SSBO_ALIGN, out, n);
}
static int lib_load(void) {
    if (g_lib_state) return g_lib_state > 0;
    g_lib_state = -1;
    char path[1024], err[256]; const char *e = getenv("DM_VK_SHLIB"); const char *dir = dm_module_dir(); dir = dir && *dir ? dir : ".";
    if (e && *e) snprintf(path, sizeof path, "%s", e);
    else snprintf(path, sizeof path, "%s/shaders/" DMSH_VK_DIR_PREFIX "%s/" DMSH_VK_LIB_FILE, dir, DMSH_VK_CHAIN);
    int fallback = 0;
    int have = !access(path, R_OK) && vka_shlib_open(&g_lib, path, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err);
    if (!have && !(e && *e)) {   // this version's library not in the pack (yet): the newest other v-<V>/ that this host reads the same (its ABI), else the newest of a compatible older ABI
        char why[256]; snprintf(why, sizeof why, "%s", access(path, R_OK) ? "missing" : err);
        char sd[1024], best[1024] = "", cbest[1024] = "", old[1024] = ""; time_t bt = 0, cbt = 0, ot = 0; snprintf(sd, sizeof sd, "%s/shaders", dir);
        DIR *d = opendir(sd); struct dirent *de;
        while (d && (de = readdir(d))) {
            if (strncmp(de->d_name, DMSH_VK_DIR_PREFIX, strlen(DMSH_VK_DIR_PREFIX))) continue;
            char p[1024]; struct stat st; vka_shlib t; char e2[256];
            if (snprintf(p, sizeof p, "%s/%s/" DMSH_VK_LIB_FILE, sd, de->d_name) >= (int)sizeof p || stat(p, &st) || !strcmp(p, path)) continue;
            if (vka_shlib_open(&t, p, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, e2, sizeof e2)) {
                int compat = t.by_abi == 2; vka_shlib_close(&t);
                if (compat) { if (library_newer(p, st.st_mtime, cbest, cbt)) { snprintf(cbest, sizeof cbest, "%s", p); cbt = st.st_mtime; } }
                else if (library_newer(p, st.st_mtime, best, bt)) { snprintf(best, sizeof best, "%s", p); bt = st.st_mtime; }
                continue;
            }
            // A library made before the abi field (all zero): its ABI is not known, so it is the last resort, played with a warning rather than nothing drawn
            // (the user's choice: never block Play on it; the app suggests one more shader update, after which updates are deltas of the same ABI)
            int legacy = vka_shlib_open(&t, p, NULL, NULL, DM_GAME_ID, NULL, e2, sizeof e2);
            if (legacy) { static const char z[12]; legacy = !memcmp(t.h->abi, z, sizeof z); vka_shlib_close(&t); if (!legacy) snprintf(e2, sizeof e2, "another ABI than this host's %s", DMSH_VK_ABI); }
            if (!legacy) { VLOGQ(shader, "shader library %s not usable here: %s", p, e2); continue; }
            if (library_newer(p, st.st_mtime, old, ot)) { snprintf(old, sizeof old, "%s", p); ot = st.st_mtime; }
        }
        if (d) closedir(d);
        if (!*best && *cbest) snprintf(best, sizeof best, "%s", cbest);   // (an older ABI's library: after every one of the host's own ABI)
        if (*best && vka_shlib_open(&g_lib, best, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err)) {
            char v[17], a[13]; vka_shlib_str(g_lib.h->vk_chain, v); memcpy(a, g_lib.h->abi, 12); a[12] = 0;
            if (g_lib.by_abi == 2) VLOG("shader library %s: this host's version %s is %s (the app's shader update makes it); playing version %s, of the older ABI %s that this host's %s "
                                        "still plays (vka_abi_compat.h: differences %#x)", path, DMSH_VK_CHAIN, why, v, a, DMSH_VK_ABI, g_lib.differs);
            else VLOG("shader library %s: this host's version %s is %s (the app's shader update makes it); playing version %s, the same ABI %s", path, DMSH_VK_CHAIN, why, v, DMSH_VK_ABI);
            snprintf(path, sizeof path, "%s", best); have = 1; fallback = 1;
        } else if (!*best && *old && vka_shlib_open(&g_lib, old, NULL, NULL, DM_GAME_ID, NULL, err, sizeof err)) {
            char v[17]; vka_shlib_str(g_lib.h->vk_chain, v);
            VRED("shader library %s: this host's version %s is %s; playing version %s, made before versioned shader updates (no ABI in its header, this host's is %s): "
                 "it may draw wrong. Update the shaders once in the app; later updates are then partial", path, DMSH_VK_CHAIN, why, v, DMSH_VK_ABI);
            snprintf(path, sizeof path, "%s", old); have = 1;
        } else if (layer_root() && layer_older(best, sizeof best) && vka_shlib_open(&g_lib, best, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err)) {
            // No library, and an update left the run-time layer empty: the earlier version's layer is played like a sampled keep, so the game starts with its whole picture while
            // this version's is made, and each shader the new tools make differently takes its place when it arrives. Until 2026-12-22 every update started such a game black
            VLOG("shader library %s: none in the pack, and this version's shader layer has fewer shaders than an earlier one's: playing %s (%u shaders) while it is made", path, best, g_lib.h->entry_count);
            snprintf(path, sizeof path, "%s", best); have = 1; g_kept = VKA_KEPT_SAMPLED;
        } else if (layer_root()) {
            // No library at all, but the run-time layer may make every shader the game asks for (android/SHADERS.md "Shaders the library lacks"): an empty library of this
            // host's header, so every key is a miss (noted, requested, its draws skipped until the layer has it). Its translator answers are the ones this host's tools build
            // the layer with (DMSH_VK_SUBGROUP_SIZE, DMSH_VK_SSBO_ALIGN), so the subgroup plan below is the layer's
            char e2[256];
            if (!vka_shlib_empty(&g_lib, &g_lib_empty_h, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, DMSH_VK_SUBGROUP_SIZE, DMSH_VK_SSBO_ALIGN, e2, sizeof e2)) {
                VRED("no shader library at %s and no empty one made (%s): nothing is drawn", path, e2); return 0; }
            VRED("no shader library at %s (the pack's shaders/" DMSH_VK_DIR_PREFIX "%s: %s) and none of another version with this host's ABI %s: playing with an empty one; the shader "
                 "layer (%s) makes each shader the game asks for while it runs, and the draws and dispatches that need one are skipped until it has it", path, DMSH_VK_CHAIN, why, DMSH_VK_ABI, layer_root());
            g_lib_empty = 1; have = 1;
        } else { VRED("no shader library at %s (the pack's shaders/" DMSH_VK_DIR_PREFIX "%s: %s) and none of another version with this host's ABI %s: nothing is drawn", path, DMSH_VK_CHAIN, why, DMSH_VK_ABI); return 0; }
    }
    if (!have) { VRED("shader library %s refused: %s; nothing is drawn", path, access(path, R_OK) ? "missing" : err); return 0; }
    if (!g_lib_empty) snprintf(g_lib_path, sizeof g_lib_path, "%s", path);   // (empty: none named, vcap_shlib_path)
    if (!g_lib_empty) vka_shlib_find_same(&g_lib);
    if (!g_lib_empty) {   // check existing keep markers and generated scan eligibility once at load
        char kp[1100]; const char *sl = strrchr(path, '/');
        int len = sl ? snprintf(kp, sizeof kp, "%.*s/sampled-keep.json", (int)(sl - path), path) : -1;
        int valid = len > 0 && (size_t)len < sizeof kp;
        FILE *kf = valid ? fopen(kp, "r") : NULL;
        if (kf) { char kb[1024]; size_t kn = fread(kb, 1, sizeof kb - 1, kf); fclose(kf); kb[kn] = 0; g_kept = vka_kept_kind(kb); }
        if (fallback && valid && !g_kept && errno == ENOENT && verify_scan(dir, path, kp)) {
            g_kept = VKA_KEPT_SAMPLED;
            VLOGQ(shader, "shader layer: verifying played entries of generated scan %s", path);
        } else if (g_kept == VKA_KEPT_KNOWN) VLOGQ(shader, "shader layer: the library was kept through a known transition: played as this version's, its shaders are not asked of the layer");
        else if (g_kept) VLOGQ(shader, "shader layer: the library is a sampled keep: the shaders played are asked of the layer to verify them, and a differing one is the layer's");
    }
    // The translator's answers in the header against this device: modules built for 64-lane subgroups split ballots and shuffles into 32-lane halves, so they are right on
    // 32 or 64 lanes; storage buffers are bound rounded down to ssbo_align, which the device's alignment must divide (android/SHADERS.md "Translator answers")
    unsigned sg = g_lib.h->subgroup_size ? g_lib.h->subgroup_size : 32, sa = g_lib.h->ssbo_align;
    g_lib_sg = sg; vka_shader_sg_plan(sg); shuffle_plan(); half_bcast_plan(sg);
    if (sa && (sa % V.sb_align)) { VRED("shader library %s refused: built for storage buffers at %u-byte boundaries, the device needs %llu; nothing is drawn", path, sa, (unsigned long long)V.sb_align); vka_shlib_close(&g_lib); return 0; }
    char inputs[17]; vka_shlib_str(g_lib.h->inputs, inputs);
    VLOGQ(shader, "shader library %s: %u shaders, %u modules, %.1f MB (chain %s, Vulkan chain %s, inputs %s; %u-lane subgroups, storage buffers at %u)", g_lib_empty ? "(none: empty, the shader layer only)" : path,
         g_lib.h->entry_count, g_lib.h->mod_count, g_lib.size / 1e6, DMSH_CHAIN, DMSH_VK_CHAIN, inputs, sg, sa ? sa : 1);
    g_lib_state = 1;
    // An earlier run's layer at once, not at the first present's poll: the prewarm threads take their shaders from it (vka_shader_by_key). Until 2026-11-24 only for a
    // pack without a library; with one, a prewarm record whose shader the layer holds was resolved before the layer was mapped (about 9 s in), counted "incompatible",
    // marked bad and dropped at the save, and its pipeline compiled on the frame path at its first draw: Ocarina of Time's 39 seed records with a layer vertex shader on
    // every start, among them the 22 pipelines of a first Peahat kill (4.6 s). layer_map returns at once without a layer root or file
    layer_map(layer_root());
    const char *ck = getenv("DM_VK_SHLIB_CHECK");
    if (ck && atoi(ck)) atomic_store(&g_check_due, 1);   // (run by lib_ready without g_mu: the check makes shaders, which take it)
    return 1;
}
// lib_load under g_mu, then DM_VK_SHLIB_CHECK's check once the library is in (on the caller's thread, g_mu released). 1 = a library is played
static int lib_ready(void) {
    pthread_mutex_lock(&g_mu); int ok = lib_load(); pthread_mutex_unlock(&g_mu);
    if (ok && atomic_exchange(&g_check_due, 0)) vka_shlib_check_all(&g_lib);
    return ok;
}
// The library played as one number: FNV-1a of its header (chains, game, profile inputs, table sizes, blob size, ABI), which every rebuild or shader update changes. 0 = none.
// With no library (the empty one, every shader from the run-time layer) the empty header is the same in every run, so the layer's header is hashed after it (its inputs
// digest, entry count and blob size change whenever the packer adds or rebuilds a shader); without a layer yet, the empty header alone, as before. The pipeline cache reads
// the id once, when it opens at the start (vka_pso.c pc_open_once, after lib_load mapped an earlier run's layer), and stamps its file with it: a later start whose layer
// changed compares the shaders the stamp lists (vka_pckeep.h vka_pck_decide, by vka_shader_content) instead of reading the file as the same library's, so the pipelines of
// layer entries rebuilt since are counted stale. A layer mapped while the game runs does not change the run's stamp
static uint64_t fnv(const void *p, size_t n, uint64_t h) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull; return h; }
uint64_t vka_shader_lib_id(void) {
    pthread_mutex_lock(&g_mu);   // (lib_load and layer_map change g_lib and the layer under g_mu)
    uint64_t h = 0;
    if (lib_load()) {
        h = fnv(g_lib.h, sizeof *g_lib.h, 1469598103934665603ull);
        vka_lyh *LH = g_lib_empty ? vka_ly_get(&g_ly) : NULL;
        if (LH) { const vka_shlib *LY = LH->obj; h = fnv("layer", 5, h); h = fnv(LY->h, sizeof *LY->h, h); }
        vka_ly_put(&g_ly, LH);
        if (!h) h = 1;
    }
    pthread_mutex_unlock(&g_mu);
    return h;
}

// ---------- Static memory: buffers that live as long as the process ----------
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; VkDeviceSize size, used; } stblk;
static stblk g_st;
int vka_static(VkDeviceSize n, VkDeviceSize align, vka_span *out) {
    if (!align) align = 16;
    pthread_mutex_lock(&g_mu);
    VkDeviceSize o = (g_st.used + align - 1) / align * align;
    if (!g_st.buf || o + n > g_st.size) {
        stblk b = {0}; b.size = n > (4u << 20) ? (n + 0xFFFF) & ~(VkDeviceSize)0xFFFF : 4u << 20;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = b.size, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
        VkMemoryRequirements mr; void *p = NULL; uint32_t t = UINT32_MAX;
        int created = !vk.vkCreateBuffer(V.dev, &bi, NULL, &b.buf), allocated = 0;
        if (created) {
            vk.vkGetBufferMemoryRequirements(V.dev, b.buf, &mr);
            t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
            allocated = t != UINT32_MAX && !vk.vkAllocateMemory(V.dev, &ai, NULL, &b.mem);
            if (!allocated || vk.vkBindBufferMemory(V.dev, b.buf, b.mem, 0) || vk.vkMapMemory(V.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &p)) p = NULL;
        }
        if (!p) {
            if (created) vk.vkDestroyBuffer(V.dev, b.buf, NULL);
            if (allocated) vk.vkFreeMemory(V.dev, b.mem, NULL);
            pthread_mutex_unlock(&g_mu);
            VRED("static block of %llu bytes not allocated", (unsigned long long)b.size);
            return 0;
        }
        b.ptr = p; g_st = b; o = 0;   // the old block stays (its buffers are still bound by shaders)
    }
    g_st.used = o + n; *out = (vka_span){g_st.buf, g_st.ptr + o, o};
    pthread_mutex_unlock(&g_mu);
    return 1;
}

// ---------- Physical pointers without 64-bit integers (vka_spv_i64_ptr), on a device that reports no shaderInt64 ----------
// The GPL shader parts key on the words sent to the driver. This hook sits under the rewrites, so the early and late pool-read modules and every variant get their own ID.
static vka_modmap g_mod_ids; static pthread_mutex_t g_mod_mu = PTHREAD_MUTEX_INITIALIZER;
static PFN_vkCreateShaderModule g_id_csm; static PFN_vkDestroyShaderModule g_id_dsm;
static VkResult VKAPI_CALL csm_id(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    VkResult r = g_id_csm(d, ci, a, m);
    if (r) return r;
    uint64_t id = vka_mod_id(ci->pCode, ci->codeSize);
    pthread_mutex_lock(&g_mod_mu);
    int ok = vka_modmap_add(&g_mod_ids, (uint64_t)*m, id);
    pthread_mutex_unlock(&g_mod_mu);
    if (ok == 2) VRED("graphics pipeline library: shader module %#llx made again with other words while still listed (a destroy bypassed the hook): its ID replaced", (unsigned long long)(uint64_t)*m);
    if (ok) return VK_SUCCESS;
    g_id_dsm(d, *m, a); *m = VK_NULL_HANDLE;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}
static void VKAPI_CALL dsm_id(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    pthread_mutex_lock(&g_mod_mu);
    vka_modmap_del(&g_mod_ids, (uint64_t)m);
    pthread_mutex_unlock(&g_mod_mu);
    g_id_dsm(d, m, a);
}
void vka_shader_module_id_hook(void) {
    g_id_csm = vk.vkCreateShaderModule; vk.vkCreateShaderModule = csm_id;
    g_id_dsm = vk.vkDestroyShaderModule; vk.vkDestroyShaderModule = dsm_id;
}
uint64_t vka_shader_module_id(VkShaderModule m) {
    pthread_mutex_lock(&g_mod_mu);
    uint64_t id = vka_modmap_get(&g_mod_ids, (uint64_t)m);
    pthread_mutex_unlock(&g_mod_mu);
    if (!id) { VRED("graphics pipeline library: shader module has no content ID"); abort(); }
    return id;
}

// The library's raw global memory accesses declare Int64 only to make their pointers. Qualcomm's 512.676 on the Adreno 740 (AYN Thor, 0x802a4035) reports
// shaderInt64 = 0 and refuses those pipelines with -13 at once, so their draws and dispatches are skipped and the import's GPU preparation returns -2 (GitHub #9,
// Mario Kart World on a Thor Pro). Ocarina of Time's 16 compute modules refused that way all compile once lowered (each alone on the Thor, 2026-12-07); the one
// refusal left in its run, 48d00da84b3484df, declares no Int64 (agl's upscaler: the driver gives up on 186 inlined HMMA helpers). The hook sits under the pool reads' one (vka_dev.c installs it first), so every
// module the host makes is lowered last, after the variants and rewrites above it. DM_VK_I64_PTR (restart; read once): unset = on where the device reports no
// shaderInt64, 0 = off, 1 = on on every device (an A/B on Turnip). A module that uses 64-bit integers for more than pointers is made as it is, with a red line
static PFN_vkCreateShaderModule g_i64_next; static _Atomic uint64_t g_i64_mods, g_i64_sites, g_i64_refused;
static VkResult VKAPI_CALL csm_i64(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    if (!ci || !ci->pCode || ci->codeSize < 20) return g_i64_next(d, ci, a, m);
    size_t on = 0; int sites = 0; char err[160] = "";
    uint32_t *o = vka_spv_i64_ptr(ci->pCode, ci->codeSize / 4, &on, &sites, err, sizeof err);
    if (!o) {
        if (err[0] && atomic_fetch_add(&g_i64_refused, 1) < 8)
            VRED("64-bit integers: a module that declares Int64 is used as it is (%s): this device reports no shaderInt64, so its pipelines may be refused", err);
        return g_i64_next(d, ci, a, m);
    }
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = g_i64_next(d, &c2, a, m);
    free(o);
    if (r) return r;
    uint64_t nm = atomic_fetch_add(&g_i64_mods, 1) + 1, ns = atomic_fetch_add(&g_i64_sites, (uint64_t)sites) + (uint64_t)sites;
    if (nm == 1 || !(nm & (nm - 1)))
        VLOGQ(shader, "64-bit integers: %llu modules made without Int64, %llu physical pointers bitcast from their two 32-bit words (DM_VK_I64_PTR)", (unsigned long long)nm, (unsigned long long)ns);
    return r;
}
void vka_shader_i64_hook(void) {
    const char *e = getenv("DM_VK_I64_PTR");
    int on = e && *e ? strcmp(e, "0") != 0 : !V.int64;
    if (!on || !vk.vkCreateShaderModule || vk.vkCreateShaderModule == csm_i64) return;
    g_i64_next = vk.vkCreateShaderModule; vk.vkCreateShaderModule = csm_i64;
    VLOGQ(shader, "64-bit integers: modules that declare Int64 only for physical pointers are made without it (%s)", e && *e ? "DM_VK_I64_PTR=1" : "the device reports no shaderInt64; DM_VK_I64_PTR=0: off");
}

// ---------- Texture pool reads: every module made reports the pool IDs it reads (vka_spv_pool_fb; vka_tex.c "Texture pool reads") ----------
// The hook sits over vkCreateShaderModule, so every module of the library and every variant made from it at pipeline time (vertex inputs, outputs, textures retyped,
// instanced, geometry claim and link, folded constants) carries the code; the replay's own modules read no pool and pass unchanged. A pixel module given
// EarlyFragmentTests (its stores would otherwise move its depth test after shading) gets a twin without them for the pipelines whose tests must stay late: alpha to
// coverage, or the alpha test on when its discard is the module's only one (vka_shader_pfb_pick, vka_pso.c). A module the rewrite refuses is used as it is: its pool
// reads report nothing (counted, logged)
static PFN_vkCreateShaderModule g_csm_next; static PFN_vkDestroyShaderModule g_dsm_next;
typedef struct { VkShaderModule early, late; int kind; } pfb_twin;
static pfb_twin *g_tw; static size_t g_ntw, g_twcap; static pthread_mutex_t g_twmu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_pfb_mods, g_pfb_sites, g_pfb_early, g_pfb_blind;
static VkResult VKAPI_CALL csm_pfb_(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    unsigned fl = vka_tex_pfb_flags();
    if (!fl || !ci || !ci->pCode || ci->codeSize < 20) return g_csm_next(d, ci, a, m);
    size_t on = 0; int sites = 0, kind = 0; char err[200] = "";
    uint32_t *o = vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING, fl, DMSH_VK_SPEC_ALPHA_FUNC, &on, &sites, &kind, err, sizeof err);
    if (!o) {
        if (err[0]) { uint64_t n = atomic_fetch_add(&g_pfb_blind, 1); if (n < 8) VRED("texture pool reads: a module's pool reads report nothing (%s): a texture it alone reads through the pool is not made", err); }
        return g_csm_next(d, ci, a, m);
    }
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = g_csm_next(d, &c2, a, m);
    free(o);
    if (r) return r;
    uint64_t nm = atomic_fetch_add(&g_pfb_mods, 1) + 1; atomic_fetch_add(&g_pfb_sites, (uint64_t)sites);
    if (kind) {   // the twin without EarlyFragmentTests
        atomic_fetch_add(&g_pfb_early, 1);
        size_t ln = 0; int ls = 0, lk = 0; uint32_t *l = vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING, fl & ~(unsigned)VKA_PFB_EARLY,
                                                            DMSH_VK_SPEC_ALPHA_FUNC, &ln, &ls, &lk, err, sizeof err);
        VkShaderModule lm = VK_NULL_HANDLE;
        if (l) { c2.codeSize = ln * 4; c2.pCode = l; if (g_csm_next(d, &c2, a, &lm)) lm = VK_NULL_HANDLE; free(l); }
        pthread_mutex_lock(&g_twmu);
        if (lm && g_ntw == g_twcap) { size_t nc = g_twcap ? 2 * g_twcap : 256; pfb_twin *n = realloc(g_tw, nc * sizeof *n); if (n) { g_tw = n; g_twcap = nc; } }
        if (lm && g_ntw < g_twcap) { g_tw[g_ntw++] = (pfb_twin){*m, lm, kind}; lm = VK_NULL_HANDLE; }
        pthread_mutex_unlock(&g_twmu);
        if (lm || !l) {   // no twin: the module without the mode serves every pipeline (late tests: correct, slower)
            if (lm) g_dsm_next(d, lm, a);
            g_dsm_next(d, *m, a); *m = VK_NULL_HANDLE;
            uint32_t *w2 = vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING, fl & ~(unsigned)VKA_PFB_EARLY, DMSH_VK_SPEC_ALPHA_FUNC, &ln, &ls, &lk, err, sizeof err);
            if (!w2) return g_csm_next(d, ci, a, m);
            c2.codeSize = ln * 4; c2.pCode = w2; r = g_csm_next(d, &c2, a, m); free(w2);
        }
    }
    if (nm == 1 || !(nm & (nm - 1)))
        VLOGQ(shader, "texture pool reads: %llu modules report the pool IDs they read (%llu reads given the code, %llu pixel modules with early depth tests and a twin without, %llu refused; DM_VK_POOL_FB=0 off)",
             (unsigned long long)nm, (unsigned long long)atomic_load(&g_pfb_sites), (unsigned long long)atomic_load(&g_pfb_early), (unsigned long long)atomic_load(&g_pfb_blind));
    return r;
}
// ---------- Raw global memory loads (DM_VK_RAWLOAD, vka_spv_rawload): the 16-byte raw loads of a module read through the pool table entry kept last ----------
// On by default with Turnip, 0 on other drivers; DM_VK_RAWLOAD=1 rewrites every module that has a wide raw load helper so its calls read through the entry the helper chose last (the same words, the
// helper's own lookup only when the address leaves it: docs/reference/shaders.md, Raw global memory loads one block each on Turnip); 9 is a diagnostic with a wrong
// picture (every raw load reads the table's sink, no lookup: the bound of what a cheaper lookup can give). Restart only: modules are made once. It sits in front of the
// pool reads' rewrite, which then takes the patched module. A patched module is a new pipeline to the driver, so every pipeline of those shaders compiles again
// DM_VK_RAWGROUP (vka_spv_rawgroup, on with Turnip) then checks and reads the loads of a block in groups, those of one word too: 1; 2 also tries a pool's hints before a search
// DM_VK_RAWFLAT (vka_spv_rawflat, off): loads that each stand behind an if of their own ("long enough? load, else 0") are made one block first, so that they can be grouped
static _Atomic int g_rawpage = -1;
int vka_rawpage(void) {
    int v = atomic_load(&g_rawpage);
    if (v >= 0) return v;
    int env = VKA_ENV("DM_VK_RAWPAGE", 1);
    int r = env && V.bda && vka_gmem_max_nodes(V.sb_range) >= 2 && vka_mem_zero();
    int exp = -1;
    if (atomic_compare_exchange_strong(&g_rawpage, &exp, r))
        VLOGQ(shader, "raw global memory page table: %s (DM_VK_RAWPAGE=%d; 0 off)", r ? "on" : "off", env);
    return atomic_load(&g_rawpage);
}
static _Atomic uint64_t g_rl_mods, g_rl_calls, g_rl_refused, g_rg_mods, g_rg_groups, g_rg_calls, g_rp_mods, g_rp_calls;
static VkResult VKAPI_CALL csm_rl(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    int mode = VKA_ENV("DM_VK_RAWLOAD", V.driver_id == VK_DRIVER_ID_MESA_TURNIP), group = mode == 9 ? 0 : VKA_ENV("DM_VK_RAWGROUP", V.driver_id == VK_DRIVER_ID_MESA_TURNIP),
        rawpage = mode == 9 ? 0 : vka_rawpage();
    if ((!mode && !group && !rawpage) || !ci || !ci->pCode || ci->codeSize < 20) return csm_pfb_(d, ci, a, m);
    size_t on = 0; int calls = 0; char err[200] = "";
    uint32_t *o = mode ? vka_spv_rawload(ci->pCode, ci->codeSize / 4, mode, &on, &calls, err, sizeof err) : NULL;
    if (!o && err[0] && atomic_fetch_add(&g_rl_refused, 1) < 8) VRED("raw loads: a module's wide raw load helper not rewritten (%s): used as it is (DM_VK_RAWLOAD=%d)", err, mode);
    size_t fn = 0; int ifs = 0; uint32_t *fl = group && VKA_ENV("DM_VK_RAWFLAT", 0) ? vka_spv_rawflat(o ? o : ci->pCode, o ? on : ci->codeSize / 4, &fn, &ifs) : NULL;   // (for the groups: alone it gains nothing)
    if (fl) {
        free(o); o = fl; on = fn;
        static _Atomic uint64_t made, gone; uint64_t n = atomic_fetch_add(&made, 1) + 1, t = atomic_fetch_add(&gone, (uint64_t)ifs) + (uint64_t)ifs;
        if (!(n & (n - 1))) VLOGQ(shader, "raw loads: %llu modules with %llu loads out of ifs of their own (DM_VK_RAWFLAT=0 leaves them)", (unsigned long long)n, (unsigned long long)t);
    }
    size_t gn = 0; int ng = 0, gc = 0;
    uint32_t *g = group ? vka_spv_rawgroup(o ? o : ci->pCode, o ? on : ci->codeSize / 4, group, &gn, &ng, &gc) : NULL;
    size_t pn = 0; int pc = 0;
    uint32_t *p = rawpage ? vka_spv_rawpage(g ? g : o ? o : ci->pCode, g ? gn : o ? on : ci->codeSize / 4, &pn, &pc) : NULL;
    if (!o && !g && !p) return csm_pfb_(d, ci, a, m);
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = (p ? pn : g ? gn : on) * 4; c2.pCode = p ? p : g ? g : o;
    VkResult r = csm_pfb_(d, &c2, a, m);
    free(p); free(g); free(o);
    if (r) return r;
    if (p) {
        uint64_t n = atomic_fetch_add(&g_rp_mods, 1) + 1, cs = atomic_fetch_add(&g_rp_calls, (uint64_t)pc) + (uint64_t)pc;
        if (!(n & (n - 1))) VLOGQ(shader, "raw global memory: %llu modules use the O(1) page table (%llu call sites; DM_VK_RAWPAGE=0 off)", (unsigned long long)n, (unsigned long long)cs);
    }
    if (g) {
        uint64_t n = atomic_fetch_add(&g_rg_mods, 1) + 1, gs = atomic_fetch_add(&g_rg_groups, (uint64_t)ng) + (uint64_t)ng, cs = atomic_fetch_add(&g_rg_calls, (uint64_t)gc) + (uint64_t)gc;
        if (!(n & (n - 1))) VLOGQ(shader, "raw loads: %llu modules check and read %llu loads in %llu groups (DM_VK_RAWGROUP=%d; 0 off)", (unsigned long long)n, (unsigned long long)cs, (unsigned long long)gs, group);
    }
    if (!calls) return r;
    uint64_t nm = atomic_fetch_add(&g_rl_mods, 1) + 1, nc = atomic_fetch_add(&g_rl_calls, (uint64_t)calls) + (uint64_t)calls;
    if (nm == 1 || !(nm & (nm - 1)))
        VLOG("raw loads: %llu modules' wide helper calls (%llu calls) %s (DM_VK_RAWLOAD=%d)", (unsigned long long)nm, (unsigned long long)nc,
             mode == 9 ? "read the sink (diagnostic, wrong picture)" : "read through the entry kept last", mode);
    return r;
}
// ---------- Words of a constant buffer read through its handle, four at a time (DM_VK_WIDECB, vka_spv_widecb) ----------
// Off until it is timed on the Thor (gpu-cost: neighbours alone did not decide it, DM_VK_WORDIDX). A patched module is a new pipeline to the driver
static VkResult VKAPI_CALL csm_wcb(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    size_t on = 0; int reads = 0, calls = 0; uint32_t *o = VKA_ENV("DM_VK_WIDECB", 0) && ci && ci->pCode ? vka_spv_widecb(ci->pCode, ci->codeSize / 4, &on, &reads, &calls) : NULL;
    if (!o) return csm_rl(d, ci, a, m);
    static _Atomic uint64_t made, words, wide; uint64_t n = atomic_fetch_add(&made, 1) + 1, c = atomic_fetch_add(&words, (uint64_t)calls) + (uint64_t)calls, r4 = atomic_fetch_add(&wide, (uint64_t)reads) + (uint64_t)reads;
    if (!(n & (n - 1))) VLOGQ(shader, "constant buffers through handles: %llu modules read %llu words in %llu reads (DM_VK_WIDECB=0 off)", (unsigned long long)n, (unsigned long long)c, (unsigned long long)r4);
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = csm_rl(d, &c2, a, m);
    free(o); return r;
}
// The outermost hook: every module the host makes is counted (vka_shader_mod_stats), a pixel module's twin with it as one
static _Atomic uint64_t g_mod_made, g_mod_freed;
static int match_spv_stage(const uint32_t *w, size_t nw) {
    for (size_t i = 5; i < nw;) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || i + len > nw || op == 54) break;
        if (op == 15 && len >= 3) {
            switch (w[i + 1]) {
            case 0: return DMSH_VK_STAGE_VS; case 1: return DMSH_VK_STAGE_TCS; case 2: return DMSH_VK_STAGE_TES; case 3: return DMSH_VK_STAGE_GS;
            case 4: return DMSH_VK_STAGE_FS; case 5: return DMSH_VK_STAGE_CS; case 5364: return DMSH_VK_STAGE_TS; case 5365: return DMSH_VK_STAGE_MS;
            default: return -1;
            }
        }
        i += len;
    }
    return -1;
}
static VkResult VKAPI_CALL csm_match(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    unsigned fl = 0; int st = ci && ci->pCode && ci->codeSize >= 20 ? match_spv_stage(ci->pCode, ci->codeSize / 4) : -1;
    size_t on = 0; int masks = 0;
    uint32_t *o = st >= 0 && match_on(st, &fl) ? vka_spv_match(ci->pCode, ci->codeSize / 4, fl, &on, &masks) : NULL;
    if (!o) return csm_wcb(d, ci, a, m);
    static _Atomic uint64_t made, total; uint64_t n = atomic_fetch_add(&made, 1) + 1, t = atomic_fetch_add(&total, (uint64_t)masks) + (uint64_t)masks;
    if (!(n & (n - 1))) VLOGQ(shader, "Ampere MATCH: %llu modules lowered %llu match masks natively (DM_VK_MATCH=0 off)", (unsigned long long)n, (unsigned long long)t);
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = csm_wcb(d, &c2, a, m);
    free(o); return r;
}
// ---------- Compute shaders whose workgroups wait for one another (DM_VK_FAIR, vka_spv_fair) ----------
// On by default for Turnip, the driver that reads the request; DM_VK_FAIR=0 leaves every module as it is. A patched module is a new pipeline to the driver
static VkResult VKAPI_CALL csm_fair_(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    size_t on = 0; uint32_t *o = V.driver_id == VK_DRIVER_ID_MESA_TURNIP && VKA_ENV("DM_VK_FAIR", 1) && ci && ci->pCode ? vka_spv_fair(ci->pCode, ci->codeSize / 4, &on) : NULL;
    if (!o) return csm_match(d, ci, a, m);
    static _Atomic uint64_t made;
    uint64_t n = atomic_fetch_add(&made, 1) + 1;
    if (!(n & (n - 1))) VLOGQ(shader, "fair scheduling: %llu compute modules wait on other workgroups and ask for it (DM_VK_FAIR=0 off)", (unsigned long long)n);
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = csm_match(d, &c2, a, m);
    free(o); return r;
}
// ---------- Half floats rounded as the consoles round them (DM_VK_HALF_EVEN, vka_spv_round_even) ----------
// Bit 0 halves, bit 1 whole numbers made floats: above 2^24 Turnip cuts the last bit off, and its conversion rounds for no further instruction.
// Off by default: it cuts a half off for free as part of the instruction before it, but needs one more instruction to round it (ir3_cf.c is_safe_conv). Its cost in a game is not measured
static VkResult VKAPI_CALL csm_fair(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    size_t on = 0; int which = VKA_ENV("DM_VK_HALF_EVEN", 0) & V.round_even; uint32_t *o = which && ci && ci->pCode ? vka_spv_round_even(ci->pCode, ci->codeSize / 4, which, &on) : NULL;
    if (!o) return csm_fair_(d, ci, a, m);
    static _Atomic uint64_t made; uint64_t n = atomic_fetch_add(&made, 1) + 1;
    if (!(n & (n - 1))) VLOGQ(shader, "rounding: %llu modules ask for rounding to the nearest (DM_VK_HALF_EVEN=0 off)", (unsigned long long)n);
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = csm_fair_(d, &c2, a, m);
    free(o); return r;
}
// ---------- Centroid inputs (DM_VK_CENTROID, vka_spv_centroid) ----------
// With one sample a pixel's centroid is its centre, but Adreno pays for the mark all the same: Ocarina of Time's largest materials took up to 1.8 times as long with it as
// without (the Thor, 2026-12-23). So a module is made without it, and a pipeline with several samples takes the module of the words as they were (vka_shader_pfb_pick)
// ponytail: a coarse shading rate has centroids of its own at a triangle's edge; the pipeline does not know the rate, so those read the centre, as before the mark was translated
typedef struct { VkShaderModule mod, full; uint32_t *w; size_t nb; } cen_twin;
static cen_twin *g_cen; static size_t g_ncen, g_cencap; static pthread_mutex_t g_cenmu = PTHREAD_MUTEX_INITIALIZER;
static int cen_keep(VkShaderModule m, const uint32_t *w, size_t nb) {
    uint32_t *c = malloc(nb); if (!c) return 0;
    memcpy(c, w, nb);
    pthread_mutex_lock(&g_cenmu);
    if (g_ncen == g_cencap) { size_t nc = g_cencap ? 2 * g_cencap : 256; cen_twin *n = realloc(g_cen, nc * sizeof *n); if (n) { g_cen = n; g_cencap = nc; } }
    int ok = g_ncen < g_cencap; if (ok) g_cen[g_ncen++] = (cen_twin){m, VK_NULL_HANDLE, c, nb};
    pthread_mutex_unlock(&g_cenmu);
    if (!ok) free(c);
    return ok;
}
static VkShaderModule cen_full(VkShaderModule m) {
    VkShaderModule r = m;
    pthread_mutex_lock(&g_cenmu);
    for (size_t i = 0; i < g_ncen; i++) if (g_cen[i].mod == m) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = g_cen[i].nb, .pCode = g_cen[i].w};
        if (!g_cen[i].full && csm_fair(V.dev, &ci, NULL, &g_cen[i].full)) { g_cen[i].full = VK_NULL_HANDLE; VRED_ONCE("a pixel module with its centroid inputs was not made: a multisampled draw reads them at the pixel's centre"); }
        if (g_cen[i].full) r = g_cen[i].full;
        break;
    }
    pthread_mutex_unlock(&g_cenmu);
    return r;
}
static void dsm_twins(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a);
static VkResult csm_cen(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    size_t on = 0; uint32_t *o = d == V.dev && !VKA_ENV("DM_VK_CENTROID", 0) && ci && ci->pCode ? vka_spv_centroid(ci->pCode, ci->codeSize / 4, &on) : NULL;
    if (!o) return csm_fair(d, ci, a, m);
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = csm_fair(d, &c2, a, m);
    free(o);
    if (r || cen_keep(*m, ci->pCode, ci->codeSize)) return r;
    dsm_twins(d, *m, a); return csm_fair(d, ci, a, m);   // (out of memory for the words: the module as it was, right for every pipeline)
}
static VkResult VKAPI_CALL csm_pfb(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    VkResult r = csm_cen(d, ci, a, m);
    if (!r && d == V.dev) atomic_fetch_add_explicit(&g_mod_made, 1, memory_order_relaxed);
    return r;
}
void vka_shader_mod_stats(uint64_t *made, uint64_t *freed) { *made = atomic_load(&g_mod_made); *freed = atomic_load(&g_mod_freed); }
static void dsm_twins(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    VkShaderModule late = VK_NULL_HANDLE;
    if (m) { pthread_mutex_lock(&g_twmu);
             for (size_t i = 0; i < g_ntw; i++) if (g_tw[i].early == m) { late = g_tw[i].late; g_tw[i] = g_tw[--g_ntw]; break; }
             pthread_mutex_unlock(&g_twmu); }
    if (late) g_dsm_next(d, late, a);
    g_dsm_next(d, m, a);
}
static void VKAPI_CALL dsm_pfb(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    cen_twin t = {0};
    if (m) atomic_fetch_add_explicit(&g_mod_freed, 1, memory_order_relaxed);
    if (m) { pthread_mutex_lock(&g_cenmu);
             for (size_t i = 0; i < g_ncen; i++) if (g_cen[i].mod == m) { t = g_cen[i]; g_cen[i] = g_cen[--g_ncen]; break; }
             pthread_mutex_unlock(&g_cenmu); }
    free(t.w);
    if (t.full) dsm_twins(d, t.full, a);
    dsm_twins(d, m, a);
}
// The last rewrites of a module's words, after every one that looks for the translator's own forms (and so on each twin those make): DM_VK_LOW_BITS, then DM_VK_LOAD_SINK, then DM_VK_WORDIDX, then DM_VK_NARROW, then DM_VK_SAME_SIZE, then DM_VK_KILL_DEMOTE
static PFN_vkCreateShaderModule g_lb_next;
static VkResult VKAPI_CALL csm_lb(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    if (!ci || !ci->pCode) return g_lb_next(d, ci, a, m);
    VkShaderModuleCreateInfo c2 = *ci; size_t on = 0; int folds = 0;
    uint32_t *lb = VKA_ENV("DM_VK_LOW_BITS", 1) ? vka_spv_lowbits(c2.pCode, c2.codeSize / 4, &on, &folds) : NULL;
    if (lb) {
        c2.codeSize = on * 4; c2.pCode = lb;
        static _Atomic uint64_t made; uint64_t n = atomic_fetch_add(&made, 1) + 1;
        if (!(n & (n - 1))) VLOGQ(shader, "low bits: %llu modules with integer results made constant (%d in this one; DM_VK_LOW_BITS=0 leaves them)", (unsigned long long)n, folds);
    }
    uint32_t *sk = vka_load_sink_on() ? vka_spv_sink(c2.pCode, c2.codeSize / 4, &on) : NULL;
    if (sk) {
        c2.codeSize = on * 4; c2.pCode = sk;
        static _Atomic uint64_t made; uint64_t n = atomic_fetch_add(&made, 1) + 1;
        if (!(n & (n - 1))) VLOGQ(shader, "load sink: %llu vertex modules with their memory reads next to their uses (DM_VK_LOAD_SINK=0 leaves them)", (unsigned long long)n);
    }
    uint32_t *wi = V.driver_id == VK_DRIVER_ID_MESA_TURNIP && VKA_ENV("DM_VK_WORDIDX", 0) ? vka_spv_wordidx(c2.pCode, c2.codeSize / 4, VKA_ENV("DM_VK_WORDIDX", 0), &on, &folds) : NULL;   // (Turnip alone: vka_spv_wordidx.inc)
    if (wi) {
        c2.codeSize = on * 4; c2.pCode = wi;
        static _Atomic uint64_t made, words; uint64_t n = atomic_fetch_add(&made, 1) + 1, t = atomic_fetch_add(&words, (uint64_t)folds) + (uint64_t)folds;
        if (!(n & (n - 1))) VLOGQ(shader, "word indices: %llu modules, %llu storage buffer words with their neighbours in sight (DM_VK_WORDIDX=%d, signed; 0 off)", (unsigned long long)n, (unsigned long long)t, (int)VKA_ENV("DM_VK_WORDIDX", 0));
    }
    uint32_t *na = V.store_sizes && VKA_ENV("DM_VK_NARROW", 0) ? vka_spv_narrow(c2.pCode, c2.codeSize / 4, V.store_sizes, &on, &folds) : NULL;
    if (na) {
        c2.codeSize = on * 4; c2.pCode = na;
        static _Atomic uint64_t made; uint64_t n = atomic_fetch_add(&made, 1) + 1;
        if (!(n & (n - 1))) VLOGQ(shader, "narrow writes: %llu modules write half words and bytes of a buffer directly (DM_VK_NARROW=0: through a compare-exchange loop)", (unsigned long long)n);
    }
    uint32_t *ss = VKA_ENV("DM_VK_SAME_SIZE", 1) ? vka_spv_samesize(c2.pCode, c2.codeSize / 4, &on, &folds) : NULL;
    if (ss) {
        c2.codeSize = on * 4; c2.pCode = ss;
        static _Atomic uint64_t made, reads; uint64_t n = atomic_fetch_add(&made, 1) + 1, t = atomic_fetch_add(&reads, (uint64_t)folds) + (uint64_t)folds;
        if (!(n & (n - 1))) VLOGQ(shader, "same-size reads: %llu pixel modules, %llu reads at the pixel's exact place where the picture is as large as the target (DM_VK_SAME_SIZE=0 leaves them)", (unsigned long long)n, (unsigned long long)t);
    }
    char why[160] = "";
    uint32_t *kd = V.demote && VKA_ENV("DM_VK_KILL_DEMOTE", 0) ? vka_spv_kill_demote(c2.pCode, c2.codeSize / 4, &on, &folds, why, sizeof why) : NULL;
    if (kd) {
        c2.codeSize = on * 4; c2.pCode = kd;
        static _Atomic uint64_t made; uint64_t n = atomic_fetch_add(&made, 1) + 1;
        if (!(n & (n - 1))) VLOGQ(shader, "discards: %llu pixel modules whose discarded pixels go on as helpers (%d in this one; DM_VK_KILL_DEMOTE=0 leaves them)", (unsigned long long)n, folds);
    } else if (why[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("a module's discards could not be read: %s", why); }
    VkResult r = g_lb_next(d, &c2, a, m); free(lb); free(sk); free(wi); free(na); free(ss); free(kd); return r;
}
void vka_shader_pfb_hook(void) {
    if (!vk.vkCreateShaderModule || vk.vkCreateShaderModule == csm_pfb || !vk.vkDestroyShaderModule) return;
    g_lb_next = vk.vkCreateShaderModule; g_csm_next = csm_lb; vk.vkCreateShaderModule = csm_pfb;
    g_dsm_next = vk.vkDestroyShaderModule; vk.vkDestroyShaderModule = dsm_pfb;
}
VkShaderModule vka_shader_pfb_pick(VkShaderModule m, int a2c, int alpha_func, int samples, uint8_t *twins) {
    if (!m) { *twins = 0; return m; }
    VkShaderModule full = samples > 1 ? cen_full(m) : m, late = VK_NULL_HANDLE; int kind = 0;
    pthread_mutex_lock(&g_twmu);
    for (size_t i = 0; i < g_ntw; i++) if (g_tw[i].early == full) { kind = g_tw[i].kind; late = g_tw[i].late; break; }
    pthread_mutex_unlock(&g_twmu);
    *twins = vkpt_twins(full != m, kind, a2c, alpha_func);
    return *twins & VKPT_LATE ? late : full;
}

// ---------- Shaders by key ----------
// By key and library; a shader of the run-time layer by key and entry hash under g_ly_tag instead: it keeps its own copy of the entry (vka_shlib_extract), so a new layer
// whose entry for the key is byte for byte the same finds the same shader (its modules and pipelines are not made again) and the replaced layer's mapping can go
typedef struct { uint64_t key; vka_shader *sh; const vka_shlib *lib; uint64_t ch; } shent;
static shent *g_sh; static size_t g_shcap, g_shn;
static const vka_shlib g_ly_tag;   // (never read: the layer's shaders' lib in the table)
static size_t hslot(uint64_t k, size_t cap) { return (size_t)((k * 0x9E3779B97F4A7C15ull) >> 17) & (cap - 1); }
static shent *sh_find(uint64_t key, const vka_shlib *L, uint64_t ch) {
    if (!g_shcap) return NULL;
    for (size_t i = hslot(key, g_shcap);; i = (i + 1) & (g_shcap - 1)) { if (!g_sh[i].sh) return NULL; if (g_sh[i].key == key && g_sh[i].lib == L && g_sh[i].ch == ch) return &g_sh[i]; }
}
static void sh_put(uint64_t key, const vka_shlib *L, uint64_t ch, vka_shader *s) {
    if (2 * (g_shn + 1) > g_shcap) {
        size_t nc = g_shcap ? 2 * g_shcap : 1024; shent *n = calloc(nc, sizeof *n);
        for (size_t i = 0; i < g_shcap; i++) if (g_sh[i].sh) { size_t j = hslot(g_sh[i].key, nc); while (n[j].sh) j = (j + 1) & (nc - 1); n[j] = g_sh[i]; }
        free(g_sh); g_sh = n; g_shcap = nc;
    }
    size_t j = hslot(key, g_shcap); while (g_sh[j].sh) j = (j + 1) & (g_shcap - 1);
    g_sh[j] = (shent){key, s, L, ch}; g_shn++;
}

static const char *stage_name(int s) { static const char *n[] = {"vertex", "tess control", "tess evaluation", "geometry", "fragment", "compute", "task", "mesh"}; return s >= 0 && s < 8 ? n[s] : "?"; }
// What the replay cannot run yet, decided once per shader: refused shaders keep their entry, so the draws that use them are skipped and counted
static const char *refusal(const vka_shlib *L, const dmsh_vk_entry *e) {
    if (e->flags & (DMSH_VK_F_NV_PASSTHROUGH | DMSH_VK_F_NV_VIEWPORT)) return "NV-only geometry passthrough / viewport mask (a library built before the gs_passthrough answer)";
    if (e->flags & DMSH_VK_F_INTERLOCK) return "fragment shader interlock";
    if (e->stage == DMSH_VK_STAGE_GS && !V.geom) return "a geometry shader on a device without geometryShader";
    if ((e->stage == DMSH_VK_STAGE_TCS || e->stage == DMSH_VK_STAGE_TES) && !V.tess) return "a tessellation shader on a device without tessellationShader";
    // NVN2 task and mesh programs, and the pixel shaders that read their per-primitive outputs (valid only in a mesh pipeline): only with VK_EXT_mesh_shader (vka_dev.c)
    if ((e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS || (e->flags & DMSH_VK_F_MESH_PRIM)) && !V.mesh && !V.memu) return "a task / mesh shader (or a pixel shader of their per-primitive outputs) on a device without VK_EXT_mesh_shader (or DM_VK_MESH=0)";
    if (e->stage == DMSH_VK_STAGE_TS && !V.task && !V.memu) return "a task shader on a device with mesh shaders but without taskShader";
    if (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS) {   // the workgroup (the entry's local) within the device's limit
        uint64_t inv = (uint64_t)e->local[0] * e->local[1] * e->local[2];
        if (!inv || inv > (V.memu ? V.props.limits.maxComputeWorkGroupInvocations : e->stage == DMSH_VK_STAGE_TS ? V.task_inv : V.mesh_inv)) return "a task / mesh workgroup larger than the device's (maxTaskWorkGroupInvocations / maxMeshWorkGroupInvocations)";
    }
    const dmsh_vk_bind *b = vka_shlib_binds(L, e);
    for (unsigned i = 0; i < e->bind_count; i++) if (b[i].kind == DMSH_VK_KIND_UNKNOWN) return "a binding the build could not place";
    return NULL;
}
// A module of a stage sg_plan runs as one lane (no subgroup operations there on this device, or a subgroup size the library is not right for that cannot be pinned) has them
// rewritten as subgroups of one invocation (vka_spv_subgroup_single; Qualcomm's Adreno 840 driver has them in fragment, compute, task and mesh shaders, not in the vertex pipeline's). Logged once per shader key; a module that cannot be rewritten is used as it is, with a red line
// Profile subgroup_one_lane (a workaround for Qualcomm's own driver): these shaders take the rewrite even where the device has the operations at the library's size, by
// default on VK_DRIVER_ID_QUALCOMM_PROPRIETARY only, the driver the failure was seen on. Fire Emblem Fortune's Weave's light grid (compute 35d12d6f98fa05e2, 30x17x16
// workgroups of 256: Maxwell warp OR-reductions as constant-lane shuffles, some in a branch only the reducing lane takes) lost the device at its first dispatch on the
// Adreno 830's stock 512.800.77 driver (vkQueueSubmit -4); as one invocation each lane ORs its share into the shared words atomically, the same union. That holds for its
// base module (native shuffles); its shuffle-through-memory module addresses whole subgroups, so it takes the base one (cs_variant). Other drivers (Turnip) run it as built.
// DM_VK_ONE_LANE (restart; read once): 0 = the profile's keys off; 1 = the profile's keys on any driver; <key>[,<key>...] = those keys too, on any driver (where the profile's keys
// are off, those keys only); 1,<key>[,<key>...] = both
static uint64_t g_one_env[16]; static int g_one_nenv, g_one_mode;   // g_one_mode: 0 = the profile's keys by driver, 1 = on, -1 = off
static void one_lane_env(void) {
    const char *q = getenv("DM_VK_ONE_LANE");
    if (q && !strcmp(q, "0")) g_one_mode = -1;
    else {
        if (q && q[0] == '1' && (!q[1] || q[1] == ',')) g_one_mode = 1, q += q[1] ? 2 : 1;
        for (; q && *q && g_one_nenv < 16;) { char *e; uint64_t v = strtoull(q, &e, 16); if (e == q) break; if (v) g_one_env[g_one_nenv++] = v; q = *e ? e + 1 : e; }
    }
    int on = g_one_mode > 0 || (!g_one_mode && V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY);
    if (DM_GAME_NSUBGROUP_ONE_LANE) VLOGQ(shader, "profile subgroup_one_lane (%d shader key%s): %s%s", DM_GAME_NSUBGROUP_ONE_LANE, DM_GAME_NSUBGROUP_ONE_LANE == 1 ? "" : "s",
                                         g_one_mode < 0 ? "off (DM_VK_ONE_LANE=0)" : g_one_mode > 0 ? "on (DM_VK_ONE_LANE=1)" : on ? "on (Qualcomm's driver; DM_VK_ONE_LANE=0: off)" : "off (this driver; DM_VK_ONE_LANE=1: on)",
                                         g_one_nenv ? ", plus DM_VK_ONE_LANE's keys" : "");
    else if (g_one_nenv) VLOG("subgroup_one_lane: %d shader key%s from DM_VK_ONE_LANE", g_one_nenv, g_one_nenv == 1 ? "" : "s");
}
static int one_lane_forced(uint64_t key) {
    static const uint64_t prof[] = DM_GAME_SUBGROUP_ONE_LANE; static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, one_lane_env);
    for (int i = 0; i < g_one_nenv; i++) if (g_one_env[i] == key) return 1;
    if (g_one_mode > 0 || (!g_one_mode && V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY))
        for (int i = 0; i < DM_GAME_NSUBGROUP_ONE_LANE; i++) if (prof[i] == key) return 1;
    return 0;
}
static void single_lane(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (!runs_one_lane(key, stage)) return;   // sg_plan, or the profile's subgroup_one_lane
    int forced = one_lane_forced(key);
    if (forced) VLOGQ(shader, "shader %016llx: subgroup operations as one-invocation subgroups (profile subgroup_one_lane / DM_VK_ONE_LANE)", (unsigned long long)key);
    // A module that addresses whole subgroups (SubgroupId, NumSubgroups: the shuffle-through-memory modules' rows) is wrong as one-invocation subgroups, which leave those
    // built-ins as the device has them: used as built, with a red line (cs_variant keeps one-lane compute shaders off those modules)
    if (one_lane_base() && vka_spv_subgroup_rows(*w, *nb / 4)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx: subgroup operations not rewritten as one-invocation subgroups: it addresses whole subgroups (SubgroupId / NumSubgroups); used as built", (unsigned long long)key); return; }
    // A task or mesh workgroup uses its subgroup operations across the workgroup (output counts, compaction): one-lane subgroups give it wrong results. The Adreno 840's
    // driver has them in both stages at its fixed 64 (subgroupSupportedStages 0xf0), so this is a device the library was not made for
    if (stage >= DMSH_VK_STAGE_TS) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("%s shader %016llx: its subgroup operations run as one lane (the device's subgroups in this stage do not fit the library): its output is likely wrong", stage == DMSH_VK_STAGE_TS ? "task" : "mesh", (unsigned long long)key); }
    size_t on = 0; int ch = 0; char e[256] = ""; uint32_t *o = vka_spv_subgroup_single(*w, *nb / 4, &on, &ch, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx: subgroup operations in a stage without them not rewritten: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(shader, "shader %016llx: subgroup operations rewritten as one-invocation subgroups (%s)", (unsigned long long)key,
                                                            forced ? "profile subgroup_one_lane / DM_VK_ONE_LANE" : stage == DMSH_VK_STAGE_GS && V.driver_id == VK_DRIVER_ID_MESA_TURNIP ? "Turnip's geometry stage (DM_VK_SUBGROUP_GS)" : V.subgroup_stages & g_stage_bit[stage] ? "the device's subgroup size in this stage is not the library's and cannot be pinned" : "the device has none in this stage");
    free(*w); *w = o; *nb = on * 4;
}
// A subgroup shader's words for a module that runs in stage run (the compute form of a task / mesh shader runs in compute). On the one-lane path, only a
// compute module that passes values between lanes needs whole warps. Keep the profile overrides and the separate task / mesh pass in vka_shader_memu_words.
static void sub_words(uint64_t key, int run, int lib_stage, uint32_t **w, size_t *nb) {
    if (runs_one_lane(key, run)) {
        if (g_cs_lanes && lib_stage == DMSH_VK_STAGE_CS && !one_lane_forced(key) && vka_spv_exchanges(*w, *nb / 4)) {
            size_t on = 0; char e[256] = "";
            uint32_t *o = vka_spv_lanes32(*w, *nb / 4, V.props.limits.maxComputeSharedMemorySize, &on, e, sizeof e);
            if (o) { free(*w); *nb = on * 4; *w = o; return; }
            static _Atomic int n;
            if (atomic_fetch_add(&n, 1) < 8) VRED("compute shader %016llx: cannot use 32 lanes on this device's %u (%s), falling back to the one-lane plan", (unsigned long long)key, V.subgroup_size, e);
        }
        single_lane(key, run, w, nb);
    } else {
        match_words(key, run, w, nb);
        half_bcast(key, run, lib_stage, w, nb);
    }
}
// A geometry shader that may emit nothing for a primitive emits a degenerate one instead (vka_spv_gs_fill: Qualcomm's driver stops the GPU when the binning and rendering
// passes of Adreno's tiled rendering disagree on what such a shader emitted). DM_VK_GS_FILL: 1 on Qualcomm's driver, 0 elsewhere (Turnip untested); 0 / 1 to choose. Logged
// once per shader for the first few
void vka_shader_gs_fill(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (stage != DMSH_VK_STAGE_GS) return;
    if (!VKA_ENV("DM_VK_GS_FILL", V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY)) return;
    size_t on = 0; char e[256] = ""; uint32_t *o = vka_spv_gs_fill(*w, *nb / 4, &on, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("geometry shader %016llx: not made to emit a primitive when it emits none: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(shader, "geometry shader %016llx: emits a degenerate primitive where it would emit none (DM_VK_GS_FILL)", (unsigned long long)key);
    free(*w); *w = o; *nb = on * 4;
}
// ---------- Modules only while a pipeline is built (vka_modhold.h; vka_shader_pin / vka_shader_unpin below) ----------
// DM_VK_MOD_RELEASE=0 (restart only) keeps the shader's slotted modules for the process. The GPL parts' maps key on module content (vka_pso.c prekey / fskey),
// so a module made again can reuse its parts
static int rel_on(void) {
    static _Atomic int v = -1; int r = atomic_load(&v);
    if (r >= 0) return r;
    r = VKA_ENV("DM_VK_MOD_RELEASE", 1) != 0;
    int was = -1;
    if (atomic_compare_exchange_strong(&v, &was, r))
        VLOGQ(shader, "shader modules: %s", r ? "given back to the driver when the last pipeline build of their shader ends, made again from the library when another build asks (DM_VK_MOD_RELEASE=0 keeps them)"
             : "kept for the process (DM_VK_MOD_RELEASE=0)");
    return r;
}
// A handle asked for outside a build's hold can be destroyed by another thread's unpin before it is used. The shader's lock is held while checking
static void held(const vka_shader *s, const char *what) {
    if (!s->pins && !s->own_mod && rel_on()) VRED_ONCE("shader %016llx: its %s module was asked for outside a pipeline build's hold (vka_shader_pin): the handle may not last", (unsigned long long)s->key, what);
}
// The library's words for a module, made ready for this device: subgroups of one lane where the stage has none (single_lane) or half-subgroup shuffles as broadcasts
// (half_bcast; sub_words), a geometry shader's empty runs filled (gs_fill)
static void prep_words(const dmsh_vk_entry *e, uint64_t key, uint32_t **w, size_t *nb) {
    if (e->flags & DMSH_VK_F_SUBGROUP) sub_words(key, e->stage, e->stage, w, nb);
    vka_shader_gs_fill(key, e->stage, w, nb);
}
// Profile fs_nan_zero: pixel shaders whose float colour outputs are written as 0 where they are NaN or infinite (vka_spv_fout_finite), on every driver. For a shader that
// divides by a sum that can be 0 and blends the result with alpha 0: Ocarina of Time's ground mist, whose NaN colour Adreno keeps and the later passes spread into a white
// cloud (docs/reference/shaders.md "A pixel shader that writes NaN with alpha 0 left a white cloud"). DM_VK_FS_NAN_ZERO (restart; read once): 0 = none, the rule below
// for every game included; <key>[,<key>...] = those keys too
// all = every pixel shader. The console's GPU can blend with zero times anything as zero (NV9097_SET_BLEND_FLOAT_OPTION), so a NaN colour under a zero alpha adds nothing there;
// Adreno's blend keeps the NaN. NVN's driver sets it for every game: the command stream it starts with holds 0x80010670
// Unset (or blend) = every pixel shader, but only colours whose alpha is 0 (vka_spv_fout_finite's clear_only): the console's rule and nothing more. In every game.
// Parts made before play know it by their set (vka_parts.inc pt_set_now)
static uint64_t g_fnz_env[16]; static int g_fnz_nenv, g_fnz_off, g_fnz_all;
static void fs_nan_zero_env(void) {
    const char *q = getenv("DM_VK_FS_NAN_ZERO");
    if (q && !strcmp(q, "0")) g_fnz_off = 1;
    else if (q && !strcmp(q, "all")) { g_fnz_all = 1; VLOG("every pixel shader's NaN / infinite colour outputs are written as 0 (DM_VK_FS_NAN_ZERO=all)"); }
    else if (!q || strcmp(q, "blend")) for (; q && *q && g_fnz_nenv < 16;) { char *e; uint64_t v = strtoull(q, &e, 16); if (e == q) break; if (v) g_fnz_env[g_fnz_nenv++] = v; q = *e ? e + 1 : e; }
    if (DM_GAME_NFS_NAN_ZERO || g_fnz_nenv) VLOG("profile fs_nan_zero (%d shader key%s): %s%s", DM_GAME_NFS_NAN_ZERO, DM_GAME_NFS_NAN_ZERO == 1 ? "" : "s",
                                                 g_fnz_off ? "off (DM_VK_FS_NAN_ZERO=0)" : "on (DM_VK_FS_NAN_ZERO=0: off)", g_fnz_nenv ? ", plus DM_VK_FS_NAN_ZERO's keys" : "");
}
static int fs_nan_zero_key(uint64_t key) {
    static const uint64_t prof[] = DM_GAME_FS_NAN_ZERO; static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, fs_nan_zero_env);
    if (g_fnz_all) return 1;
    for (int i = 0; i < g_fnz_nenv; i++) if (g_fnz_env[i] == key) return 1;
    if (!g_fnz_off) for (int i = 0; i < DM_GAME_NFS_NAN_ZERO; i++) if (prof[i] == key) return 1;
    return 0;
}
static void fs_nan_zero(uint64_t key, int clear_only, uint32_t **w, size_t *nb) {
    size_t on = 0; int sites = 0; char e[256] = ""; uint32_t *o = vka_spv_fout_finite(*w, *nb / 4, clear_only, &on, &sites, e, sizeof e);
    if (!o && !e[0] && (g_fnz_all || clear_only)) return;   // no float colour output: nothing to do
    if (!o) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: its NaN / infinite colour outputs are not written as 0 (profile fs_nan_zero): %s", (unsigned long long)key, e[0] ? e : "no store into a float colour output"); return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: NaN / infinite colour outputs written as 0 at %d stores%s (DM_VK_FS_NAN_ZERO=0: off)", (unsigned long long)key, sites, clear_only ? " where alpha is 0" : "");
    free(*w); *w = o; *nb = on * 4;
}
// Buffer textures read directly (vka_spv_rows.inc, DM_VK_TBUF_DIRECT). Which bindings of entry e are read as rows in every module it has: the binding records say what the
// descriptors are for all of them, so one module that reads a slot otherwise keeps it an image. The library is not changed, and no game is prepared again
enum { ROWS_MAX = 32 };
static int rows_on(void) {   // read once: a shader's records and its modules, made later, must agree
    static _Atomic int on = -1; int v = atomic_load(&on), now;
    if (v < 0) { now = VKA_ENV("DM_VK_TBUF_DIRECT", 0) && VKA_ENV("DM_VK_TBUF", 1); if (atomic_compare_exchange_strong(&on, &v, now)) v = now; }
    return v;
}
static int rows_slots(const vka_shlib *L, const dmsh_vk_entry *e, uint16_t out[ROWS_MAX]) {
    const dmsh_vk_bind *b = vka_shlib_binds(L, e); int n = 0, base = e->stage == DMSH_VK_STAGE_VS ? vka_vs_base : 0;
    for (unsigned i = 0; i < e->bind_count; i++)
        if (n < ROWS_MAX && b[i].set == DMSH_VK_SET_DRAW && (b[i].kind == DMSH_VK_KIND_TEX || b[i].kind == DMSH_VK_KIND_TEX_UBO) && b[i].count == 1 && !(b[i].flags & DMSH_VK_BF_NOSLOT) &&
            b[i].dim == 1 && (b[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b[i].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)) out[n++] = (uint16_t)(b[i].binding + base);
    for (unsigned j = 0; n && j < e->mod_count; j++) {
        char err[128]; size_t nb = 0, on; uint16_t got[ROWS_MAX]; int k = 0, left = 0;
        uint32_t *w = vka_shlib_spirv(L, L->mod + e->mod + j, &nb, err, sizeof err);
        if (w) free(vka_spv_rows(w, nb / 4, out, n, got, ROWS_MAX, &k, &on));
        free(w);
        for (int i = 0; i < n; i++) for (int q = 0; q < k; q++) if (out[i] == got[q]) { out[left++] = out[i]; break; }
        n = left;
    }
    return n;
}
void vka_shader_rows(const vka_shlib *L, const dmsh_vk_entry *e, uint32_t **w, size_t *nb) {
    uint16_t only[ROWS_MAX], got[ROWS_MAX]; int k = 0; size_t on = 0;
    if (!*w || !e || !rows_on()) return;
    uint32_t *o = vka_spv_rows(*w, *nb / 4, NULL, 0, got, ROWS_MAX, &k, &on);   // (few modules have such a slot: the others stop here)
    free(o); if (!o) return;
    int n = rows_slots(L, e, only);
    if (n && (o = vka_spv_rows(*w, *nb / 4, only, n, got, ROWS_MAX, &k, &on))) { free(*w); *w = o; *nb = on * 4; }
}
static int spv_rays(const uint32_t *w, size_t n) { for (size_t i = 5; i + 1 < n && w[i] == (2u << 16 | 17); i += 2) if (w[i + 1] == 4472) return 1; return 0; }
// Whether a compute program is refused only because this device traces no rays (lib_words): no failure of a preparation
static int cs_no_rays(const vka_shlib *L, const dmsh_vk_entry *e) {
    const dmsh_vk_module *m = V.ray ? NULL : vka_shlib_module(L, e, 0); char err[256]; size_t nb = 0;
    uint32_t *w = m ? vka_shlib_spirv(L, m, &nb, err, sizeof err) : NULL; int r = w && spv_rays(w, nb / 4);
    free(w); return r;
}
// Only while updating a pass made before the compute rewrite. Most entries do not need their words read at all.
// A read failure must not change the order of a partial pass the next time it opens.
static int cs_lanes_changed(const dmsh_vk_entry *e) {
    if (!(e->flags & DMSH_VK_F_SUBGROUP) || one_lane_forced(e->key) || ((uint32_t)e->local[0] * e->local[1] * e->local[2]) % 32) return 0;
    vka_shader cs = {.lib = &g_lib, .e = e, .key = e->key};
    const dmsh_vk_module *m = vka_shlib_module(&g_lib, e, cs_variant(&cs));
    char err[128]; size_t nb;
    uint32_t *w = m ? vka_shlib_spirv(&g_lib, m, &nb, err, sizeof err) : NULL;
    if (!w) return -1;
    int changed = vka_spv_exchanges(w, nb / 4);
    free(w);
    return changed;
}
// A library module's words. With the mesh draws drawn through compute (V.memu, vka_memu.c), a pixel shader of per-primitive inputs is only ever drawn behind the generated
// vertex shader: every module of it is made from its words with those inputs flat (vka_memu_fs_flat), so the variants and retypes made from them are too. A pixel shader the
// profile names in fs_nan_zero has its colour outputs made finite here for the same reason (fs_nan_zero)
static uint32_t *lib_words(const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *nb, char *err, size_t errn) {
    uint32_t *w = vka_shlib_spirv(L, m, nb, err, errn);
    if (w && e && (e->stage == DMSH_VK_STAGE_FS || e->stage == DMSH_VK_STAGE_VS)) {   // a pixel shader's inputs from the triangle's corners, and the vertex modules' padding for them
        vka_corner c[VKA_CORNERS]; size_t n = *nb / 4; int k = vka_spv_corners(w, &n, c); *nb = n * 4; if (k < 0) VRED_ONCE("pixel shader %016llx reads more of its triangle's corners than there are locations: left as translated", (unsigned long long)e->key);
    }
    // Refuse only modules declaring Int64ImageEXT. Ordinary modules and buffer
    // address lowering remain available on devices without 64-bit image atomics.
    if (w && !V.image_atomic64) {
        for (size_t i = 5; i + 1 < *nb / 4 && w[i] == ((2u << 16) | 17u); i += 2) {
            if (w[i + 1] != 5016) continue;
            snprintf(err, errn, "shader requires VK_EXT_shader_image_atomic_int64 and R64_UINT storage atomics");
            free(w);
            return NULL;
        }
    }
    // A program that traces rays (OpCapability RayQueryKHR) on a device made without them: left out, as before there were any
    if (w && !V.ray && spv_rays(w, *nb / 4)) { snprintf(err, errn, "it traces rays, and ray tracing is off (DM_VK_RAY) or not offered by the driver"); free(w); return NULL; }
    if (w && (m->variant & ~DMSH_VK_MOD_MESH) == DMSH_VK_MOD_DUAL) { size_t n = *nb / 4; vka_spv_dual_source(&w, &n); *nb = n * 4; }   // (made from the base module: fs_module)
    if (w && e && e->stage == DMSH_VK_STAGE_FS) { int named = fs_nan_zero_key(e->key); if (named || !g_fnz_off) fs_nan_zero(e->key, !named, &w, nb); }
    if (w && V.memu && e && e->stage == DMSH_VK_STAGE_FS && (e->flags & DMSH_VK_F_MESH_PRIM)) {
        size_t on = 0; char e2[160]; uint32_t *o = vka_memu_fs_flat(w, *nb / 4, &on, e2, sizeof e2);
        if (o) { free(w); w = o; *nb = on * 4; }
        else if (e2[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: per-primitive inputs not made flat (%s): its pipelines are refused", (unsigned long long)e->key, e2); }
    }
    vka_shader_rows(L, e, &w, nb);
    return w;
}
// Remember the answer while the import is reading the output components. Most modules have no mark and need no second unpack.
static uint8_t part_centroid(const uint32_t *w, size_t nb) {
    size_t on; uint32_t *o = vka_spv_centroid(w, nb / 4, &on);
    if (!o) return 2;
    free(o); return 1;
}
static VkShaderModule spv_module_(VkDevice dev, const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, uint64_t key, const char **why, char *err, size_t errn, uint8_t *fcomp, dmsh_vk_bind *legacy, dmsh_vk_entry *vin, vka_shader *inspect, int deferred) {
    if (deferred && !legacy && !fcomp && !vin) return VK_NULL_HANDLE;
    size_t nb = 0; uint32_t *w = lib_words(L, e, m, &nb, err, errn);
    if (!w) { *why = err; return VK_NULL_HANDLE; }
    if (legacy) {
        int fixed = vka_mixed_bindings(w, nb / sizeof *w, legacy, e->bind_count);
        static _Atomic unsigned reports;
        if (fixed && atomic_fetch_add(&reports, 1) < 32)
            VLOGQ(shader, "shader %016llx: recovered %d uniform-buffer texture bindings with separate samplers", (unsigned long long)key, fixed);
    }
    if (inspect && vka_importing && e->stage == DMSH_VK_STAGE_FS && !VKA_ENV("DM_VK_CENTROID", 0)) inspect->part_centroid = part_centroid(w, nb);
    if (fcomp && vka_spv_fout_comps(w, nb / 4, fcomp, &inspect->varyings)) memset(fcomp, 0xf, 8);   // a pixel shader's output components (the colour write mask: vka_draw.c)
    if (vin) {
        vka_spv_vin_arrays(w, nb / 4, &vin->vin_mask, &vin->vin_types, &inspect->varyings);
        if (vin->vin_mask != e->vin_mask || vin->vin_types != e->vin_types)
            VLOGQ(shader, "shader %016llx: recovered vertex input array locations (%#x -> %#x)", (unsigned long long)key, e->vin_mask, vin->vin_mask);
    }
    if (deferred) { free(w); return VK_NULL_HANDLE; }
    prep_words(e, key, &w, &nb);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nb, .pCode = w};
    VkShaderModule mod = VK_NULL_HANDLE; VkResult r = vk.vkCreateShaderModule(dev, &ci, NULL, &mod);
    free(w);
    if (r) { snprintf(err, errn, "vkCreateShaderModule %d (variant %u of %016llx)", r, m->variant, (unsigned long long)key); *why = err; return VK_NULL_HANDLE; }
    return mod;
}
static VkShaderModule spv_module(const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, uint64_t key, const char **why, char *err, size_t errn) { return spv_module_(V.dev, L, e, m, key, why, err, errn, NULL, NULL, NULL, NULL, 0); }
// An unslotted module on the compiler device. Use the same variant, SPIR-V edits and
// module hooks as the dispatch. A refusal leaves the import record incomplete.
VkShaderModule vka_hold_module(VkDevice dev, vka_shader *cs) {
    const dmsh_vk_module *m = vka_shlib_module(cs->lib, cs->e, cs_variant(cs));
    if (!m) return VK_NULL_HANDLE;
    const char *why = NULL; char err[256];
    VkShaderModule mod = spv_module_(dev, cs->lib, cs->e, m, cs->key, &why, err, sizeof err, NULL, NULL, NULL, NULL, 0);
    if (!mod) VRED_ONCE("hold compute module: %s", why);
    return mod;
}
// An instanced variant (vka_draw.c's instanced runs): the base module with the uniform block at `binding` read at data[i + d] (vka_spv_instance), made from the
// library's SPIR-V; the caller caches it. VK_NULL_HANDLE (the reason logged a few times) when the shader cannot take it
VkShaderModule vka_shader_inst_module(vka_shader *s, uint32_t binding, uint32_t loc) {
    char err[256]; const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (!w) return VK_NULL_HANDLE;
    prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o = vka_spv_instance(w, nb / 4, binding, loc, &on, err, sizeof err);
    free(w);
    if (!o) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOG("instanced runs: shader %016llx (binding %u) takes no variant: %s", (unsigned long long)s->key, binding, err); return VK_NULL_HANDLE; }
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
    VkShaderModule mod = VK_NULL_HANDLE; VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod);
    free(o);
    if (r) { VRED("instanced runs: variant of %016llx (binding %u): vkCreateShaderModule %d", (unsigned long long)s->key, binding, r); return VK_NULL_HANDLE; }
    return mod;
}
// The vertex shader s drawing points of `size` pixels (NVN's SetPointSize), as a shader of its own; s itself when it writes a point size or cannot take one. Made once per
// (shader, size). Submit thread
vka_shader *vka_shader_point_size(vka_shader *s, float size) {
    enum { MAX = 64 }; static struct { vka_shader *s, *v; float size; } c[MAX]; static int n;
    const float *range = V.props.limits.pointSizeRange;
    size = size < range[0] ? range[0] : size > range[1] ? range[1] : size;
    for (int i = 0; i < n; i++) if (c[i].s == s && c[i].size == size) return c[i].v;
    if (n == MAX) { VRED_ONCE("point sizes: more than %d shaders and sizes, the rest drawn at 1 pixel", (int)MAX); return s; }
    char err[256] = ""; const dmsh_vk_module *m = s->own_mod ? NULL : vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0, on = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL, *o = NULL; vka_shader *v = NULL; VkShaderModule mod = VK_NULL_HANDLE;
    if (w) { prep_words(s->e, s->key, &w, &nb); o = vka_spv_point_size(w, nb / 4, size, &on, err, sizeof err); free(w); }
    if (o) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
        if (!vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod) && (v = calloc(1, sizeof *v))) {
            uint32_t bits; memcpy(&bits, &size, 4);
            vka_shader_own_init(v, s, mod); v->varyings = s->varyings; v->key = s->key ^ (0x9e3779b97f4a7c15ull * (bits | 1ull << 32));
        } else if (mod) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        free(o);
    } else if (err[0]) VRED("point size %g: vertex shader %016llx keeps 1 pixel: %s", size, (unsigned long long)s->key, err);
    c[n].s = s; c[n].size = size; c[n].v = v ? v : s; return c[n++].v;
}
// A variant owns its module and its rewrite slots. Copy the source's immutable data, leaving its live modules and pins with the source.
void vka_shader_own_init(vka_shader *v, const vka_shader *s, VkShaderModule mod) {
    *v = (vka_shader){.key = s->key, .e = s->e, .b = s->b, .lib = s->lib, .mods = {[DMSH_VK_MOD_BASE] = mod}, .own_mod = 1,
                      .c1 = s->c1, .c1_len = s->c1_len, .bad = s->bad, .gs_fx = s->gs_fx, .chash = s->chash};
    memcpy(v->fcomp, s->fcomp, sizeof v->fcomp);
}
// A pixel shader drawn behind another mesh module than its own (vka_draw.c mesh_cut's depth draw): its base module with the inputs moved or made constant by map
// (vka_spv_input_remap), as a shader of its own (another key, so neither the pipeline table nor the prewarm list takes it for the library's shader). Made once per
// (shader, map); NULL when the rewrite refuses it (logged)
vka_shader *vka_shader_remap(vka_shader *s, uint64_t map) {
    static struct { vka_shader *s, *v; uint64_t map; } cache[32]; static int ncache; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (!s || s->e->stage != DMSH_VK_STAGE_FS) return NULL;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < ncache; i++) if (cache[i].s == s && cache[i].map == map) { vka_shader *v = cache[i].v; pthread_mutex_unlock(&mu); return v; }
    vka_shader *v = NULL; char err[256] = ""; uint32_t mv = 0, cs = 0;
    const dmsh_vk_module *m = ncache < 32 ? vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE) : NULL;
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w && (s->e->flags & DMSH_VK_F_SUBGROUP)) sub_words(s->key, s->e->stage, s->e->stage, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_input_remap(w, nb / 4, map, &on, &mv, &cs, err, sizeof err) : NULL;
    free(w);
    VkShaderModule mod = VK_NULL_HANDLE;
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o}; VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod);
             if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    if (mod && (v = calloc(1, sizeof *v))) {
        vka_shader_own_init(v, s, mod);
        if (V.memu) {
            uint64_t mask = 0; int pid = 0;
            v->memu_known = vka_memu_fs_inputs(o, on, &mask, &pid) && !(mask >> 32) ? 1 : 2;
            v->memu_locs = (uint32_t)mask;
            v->memu_id = (uint8_t)pid;
        }
        v->key = s->key ^ 0x52454d41505f5053ull ^ map * 0x9E3779B97F4A7C15ull;   // ("REMAP_PS"): no library key
        VLOGQ(shader, "pixel shader %016llx for another mesh module: inputs at locations %#x moved, at %#x made (0, 0, 0, 1) (map %016llx)", (unsigned long long)s->key, mv, cs, (unsigned long long)map);
    } else {
        if (mod) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        VRED("pixel shader %016llx: its inputs not moved for another mesh module (map %016llx): %s", (unsigned long long)s->key, (unsigned long long)map, err[0] ? err : ncache >= 32 ? "too many such shaders" : "nothing to move");
    }
    free(o);
    if (ncache < 32) { cache[ncache].s = s; cache[ncache].map = map; cache[ncache++].v = v; }
    pthread_mutex_unlock(&mu);
    return v;
}
// A pixel shader's library module of a variant. A library has MOD_DUAL only for the shaders its profile lists; for any other that writes exactly float colours 0 and 1 it is
// the base module (in *made), which lib_words rewrites
int vka_shader_dual(const vka_shader *s) {
    return s->e->stage == DMSH_VK_STAGE_FS && !s->own_mod && (vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_DUAL) || (s->e->fout_mask == 3 && !(s->e->fout_types & 15) && !s->e->uint_mask));
}
static const dmsh_vk_module *fs_module(const vka_shader *s, int variant, dmsh_vk_module *made) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, variant);
    if (m || (variant & ~DMSH_VK_MOD_MESH) != DMSH_VK_MOD_DUAL || !vka_shader_dual(s) || !(m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE | (variant & DMSH_VK_MOD_MESH)))) return m;
    *made = *m; made->variant = variant; return made;
}
VkShaderModule vka_shader_module(vka_shader *s, int variant) {
    if (variant < 0 || variant > DMSH_VK_MOD_SHUFFLE_ROWS) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu); held(s, "library"); VkShaderModule have = s->mods[variant]; pthread_mutex_unlock(&g_mu);
    if (have || (variant == DMSH_VK_MOD_BASE && s->own_mod)) return have;   // (own_mod: its maker's module, which the library's words do not give)
    dmsh_vk_module made; const dmsh_vk_module *m = fs_module(s, variant, &made);
    if (!m) return VK_NULL_HANDLE;
    const char *why = NULL; char err[256];
    VkShaderModule mod = spv_module(s->lib, s->e, m, s->key, &why, err, sizeof err);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx variant %d: %s", (unsigned long long)s->key, variant, why); return VK_NULL_HANDLE; }
    pthread_mutex_lock(&g_mu);
    have = s->mods[variant];
    if (!have) s->mods[variant] = mod;
    pthread_mutex_unlock(&g_mu);
    if (have) { vk.vkDestroyShaderModule(V.dev, mod, NULL); return have; }
    return mod;
}
static int gs_in_words(const vka_shader *s, uint32_t **w, size_t *nb, char *err, size_t errn) {   // (a shader made by vka_shader_gs_input: its library words for its primitive)
    if (!s->gs_in || !*w) return *w != NULL;
    size_t on = 0; uint32_t *o = vka_spv_gs_input(*w, *nb / 4, s->gs_in, &on, err, errn);
    free(*w); *w = o; *nb = on * 4; return o != NULL;
}
// A geometry shader that writes memory, with those writes made by one run per primitive (vka_spv_gs_claim: the Adreno 840 runs a geometry shader several times for each
// primitive, each run writing memory). out NULL: only counts them. Made from the base module after the one-invocation subgroup rewrite
static int gs_words(vka_shader *s, uint32_t **out, size_t *on, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, errn) : NULL;
    if (!gs_in_words(s, &w, &nb, err, errn)) return -1;
    prep_words(s->e, s->key, &w, &nb);
    int r = vka_spv_gs_claim(w, nb / 4, VKA_GS_CLAIM_BINDING, out, on, err, errn);
    free(w); return r;
}
VkShaderModule vka_shader_gs_module(vka_shader *s) {
    if (s->gs_fx <= 0) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu); held(s, "geometry claim"); VkShaderModule have = s->gs_claim; pthread_mutex_unlock(&g_mu);
    if (have) return have;
    uint32_t *o = NULL; size_t on = 0; char err[256] = ""; VkShaderModule mod = VK_NULL_HANDLE;
    if (gs_words(s, &o, &on, err, sizeof err) > 0 && o) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
        VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; }
    }
    free(o);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("geometry shader %016llx: module with the claim not made: %s", (unsigned long long)s->key, err); return VK_NULL_HANDLE; }
    pthread_mutex_lock(&g_mu);
    have = s->gs_claim;
    if (!have) s->gs_claim = mod;
    pthread_mutex_unlock(&g_mu);
    if (have) { vk.vkDestroyShaderModule(V.dev, mod, NULL); return have; }
    return mod;
}
// A task or mesh shader's base module with its specialization constants made plain constants, the GL depth one (DMSH_VK_SPEC_GL_DEPTH) set to gl, when it reads a subgroup
// lane built-in (vka_spv_spec_freeze: Qualcomm's driver reads the lane as 0 in a compute or mesh module with any specialization constant, and the translated mesh code takes
// its vertex and primitive slots from the lane). Made once per value; VK_NULL_HANDLE: the module needs none, its pipelines take the base module and VkSpecializationInfo
// On by default (DM_VK_SPEC_FOLD=0 turns it off). Right lanes once made the plane stores of the translator's mesh code (a chain of per-component stores into the output
// arrays at a lane-derived vertex) run Qualcomm's compiler out of memory; the translator now stores them into a workgroup copy written to the outputs once (docs/reference/shaders.md,
// "Mesh plane stores into outputs exhaust Qualcomm's compiler"), which needs a library of that chain
VkShaderModule vka_shader_spec_module(vka_shader *s, int gl) {
    if (!VKA_ENV("DM_VK_SPEC_FOLD", 1)) return VK_NULL_HANDLE;
    gl = gl != 0;
    pthread_mutex_lock(&g_mu); held(s, "folded"); VkShaderModule have = s->frz[gl]; int none = s->frz_none; pthread_mutex_unlock(&g_mu);
    if (have || none) return have;
    char err[256] = ""; VkShaderModule mod = VK_NULL_HANDLE;
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w) prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_spec_freeze(w, nb / 4, DMSH_VK_SPEC_GL_DEPTH, (uint32_t)gl, &on) : NULL;
    free(w);
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); free(o);
             if (r) { mod = VK_NULL_HANDLE; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("%s shader %016llx: module with its specialization constants folded not made (vkCreateShaderModule %d): its subgroup lanes read 0 on Qualcomm's driver", stage_name(s->e->stage), (unsigned long long)s->key, r); }
             else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOGQ(shader, "%s shader %016llx: specialization constants folded into the module (GL depth %d), so its subgroup lanes read right", stage_name(s->e->stage), (unsigned long long)s->key, gl); } }
    pthread_mutex_lock(&g_mu);
    if (!mod) s->frz_none = 1;
    else if (s->frz[gl]) { VkShaderModule had = s->frz[gl]; pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); return had; }
    else s->frz[gl] = mod;
    pthread_mutex_unlock(&g_mu);
    return mod;
}

// A geometry shader's module for one vertex / pixel pair: outputs added for the pixel inputs it does not write (vka_spv_gs_link: the passthrough copies a geometry shader
// translated alone lacks; Qualcomm's driver refuses such a pipeline with -13). Slotted by pair and claim choice. VK_NULL_HANDLE: nothing to add, or
// not made (logged): the caller's module as before
struct vka_gslink { struct vka_gslink *next; uint64_t vs, fs; int claim; vka_mh h; };
static struct vka_gslink *gl_find(struct vka_gslink *l, uint64_t vs, uint64_t fs, int claim) { for (; l; l = l->next) if (l->vs == vs && l->fs == fs && l->claim == claim) break; return l; }
static uint32_t *base_words(vka_shader *s, size_t *nb, char *err, size_t errn) {
    if (s->gen) { uint32_t *g = malloc(s->gen_n * 4); if (g) memcpy(g, s->gen, *nb = s->gen_n * 4); return g; }
    if (s->memu == 2) return vka_memu_vs_words(s, nb, err, errn);
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    uint32_t *w = m ? lib_words(s->lib, s->e, m, nb, err, errn) : NULL;
    return gs_in_words(s, &w, nb, err, errn) ? w : NULL;
}
int vka_shader_gs_min(vka_shader *s) {   // the parts pass's planning thread, before the workers start
    if (!s->gs_min) {
        size_t nb = 0; char err[256] = ""; uint32_t *w = base_words(s, &nb, err, sizeof err);
        int n = w ? vka_spv_gs_min(w, nb / 4) : 0;
        if (w) s->gs_decl = (uint8_t)vka_spv_gs_vertices(w, nb / 4);
        s->gs_min = n && n != s->gs_decl ? (uint8_t)n : 255;
        free(w);
    }
    return s->gs_min == 255 ? 0 : s->gs_min;
}
vka_shader *vka_shader_gs_input(vka_shader *s, int vertices) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    size_t nb = 0; char err[256] = "";
    if (!s->gs_decl) { uint32_t *w = base_words(s, &nb, err, sizeof err); int n = w ? vka_spv_gs_vertices(w, nb / 4) : 0; free(w); s->gs_decl = n ? (uint8_t)n : 255; }
    if (s->gs_decl == vertices || s->gs_decl == 255) return s;
    pthread_mutex_lock(&mu);
    vka_shader *v = s->gs_alt; while (v && v->gs_in != vertices) v = v->gs_alt;
    if (v || s->gs_no >> vertices & 1 || !(v = calloc(1, sizeof *v))) goto out;
    vka_shader_own_init(v, s, VK_NULL_HANDLE); v->gs_in = (uint8_t)vertices; v->gs_decl = (uint8_t)vertices;
    v->key = s->key ^ 0x494e5055545f4753ull ^ (uint64_t)vertices * 0x9E3779B97F4A7C15ull;   // ("INPUT_GS"): no library key
    uint32_t *w = base_words(v, &nb, err, sizeof err); VkResult r = VK_ERROR_UNKNOWN;
    if (w) { prep_words(v->e, s->key, &w, &nb); VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nb, .pCode = w}; r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &v->mods[DMSH_VK_MOD_BASE]); free(w); }
    if (r) { if (!err[0]) snprintf(err, sizeof err, "vkCreateShaderModule %d", r); free(v); v = NULL; s->gs_no |= (uint8_t)(1u << vertices); }
    else { v->gs_alt = s->gs_alt; s->gs_alt = v; }
    if (v) VLOGQ(shader, "geometry shader %016llx: a module for primitives of %d vertices (the library's takes %d)", (unsigned long long)s->key, vertices, s->gs_decl);
    if (!v) VRED("geometry shader %016llx: no module for primitives of %d vertices (the library's takes %d): %s", (unsigned long long)s->key, vertices, s->gs_decl, err);
out:
    pthread_mutex_unlock(&mu); return v;
}
// The geometry shader a pixel shader needs that reads its triangle's corners or the coordinates between them (vka_spv_corners.inc); NULL: it reads none, or it cannot be made (logged). Its key is the pixel
// shader's with VKA_CORNER_KEY_XOR, so a recorded pipeline names it (vka_shader_by_key). Made once per pixel shader; the draws of every other shader cost a look at one byte
// ponytail: the vertex shader's clip distances, layer and viewport are not passed on; add them to vka_spv_corner_gs when a game's vertex shader writes one with such a pixel shader
vka_shader *vka_shader_corner_gs(vka_shader *fs) {
    int8_t have = atomic_load_explicit(&fs->corners, memory_order_acquire); if (have) return have > 0 ? fs->corner_gs : NULL;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; pthread_mutex_lock(&mu);
    if (!atomic_load(&fs->corners)) {
        vka_corner c[VKA_CORNERS]; int n = 0; size_t nb = 0, on = 0; char err[256] = ""; uint32_t *w = NULL, *o = NULL; VkShaderModule mod = VK_NULL_HANDLE;
        const dmsh_vk_module *m = vka_shlib_module(fs->lib, fs->e, DMSH_VK_MOD_BASE);
        if (m && (w = vka_shlib_spirv(fs->lib, m, &nb, err, sizeof err))) { size_t nw = nb / 4; n = vka_spv_corners(w, &nw, c); if (n > 0) o = vka_spv_corner_gs(c, n, vka_spv_builtin(w, nw, 7), &on); }   // 7: PrimitiveId
        free(w);
        if (n > 0) {
            struct { vka_shader s; dmsh_vk_entry e; } *v = V.geom && o ? calloc(1, sizeof *v) : NULL;
            VkResult r = v ? vk.vkCreateShaderModule(V.dev, &(VkShaderModuleCreateInfo){VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o}, NULL, &mod) : VK_ERROR_UNKNOWN;
            if (!r) {
                v->e = (dmsh_vk_entry){.key = fs->e->key ^ VKA_CORNER_KEY_XOR, .stage = DMSH_VK_STAGE_GS}; vka_shader_own_init(&v->s, fs, mod);
                v->s.e = &v->e; v->s.key = v->e.key; v->s.b = NULL; v->s.c1_len = 0; v->s.gs_fx = 0; v->s.chash = 0; v->s.gs_decl = 3; v->s.multi_vp = 2; v->s.gen = o; v->s.gen_n = on; o = NULL; fs->corner_gs = &v->s; for (int i = 0; i < n; i++) fs->corner_locs |= 1u << c[i].loc;
            } else free(v);
            static _Atomic int said; if (r) VRED("pixel shader %016llx reads its triangle's corners and gets no geometry shader (%s): it reads undefined values", (unsigned long long)fs->key, V.geom ? "not made" : "the device has none");
            else if (atomic_fetch_add(&said, 1) < 8) VLOGQ(shader, "pixel shader %016llx reads %d values of its triangle's corners: a geometry shader gives them", (unsigned long long)fs->key, n);
        }
        free(o); atomic_store_explicit(&fs->corners, fs->corner_gs ? 1 : -1, memory_order_release);
    }
    pthread_mutex_unlock(&mu); return fs->corner_gs;
}
uint32_t vka_shader_corner_locs(vka_shader *fs) { return fs->e && fs->e->stage == DMSH_VK_STAGE_FS && VKA_ENV("DM_VK_CORNERS", 1) && vka_shader_corner_gs(fs) ? fs->corner_locs : 0; }
VkShaderModule vka_shader_gs_link_module(vka_shader *gs, vka_shader *vs, vka_shader *fs, int claim) {
    if (!gs || !vs || !fs || !VKA_ENV("DM_VK_GS_LINK", 1)) return VK_NULL_HANDLE;
    VkShaderModule mod = VK_NULL_HANDLE, drop = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu);
    held(gs, "geometry link");
    struct vka_gslink *l = gl_find(gs->gslink, vs->key, fs->key, claim); int again = l != NULL, have = l && vka_mh_get(&l->h, &mod);
    pthread_mutex_unlock(&g_mu);
    if (have) return mod;
    char err[256] = ""; size_t gn = 0, vn = 0, fn = 0, on = 0; uint32_t *g = NULL, *o = NULL, copied = 0, nulled = 0;
    if (claim) { if (gs_words(gs, &g, &gn, err, sizeof err) <= 0) { free(g); g = NULL; } }   // (gn in words)
    else if ((g = base_words(gs, &gn, err, sizeof err))) { prep_words(gs->e, gs->key, &g, &gn); gn /= 4; }
    uint32_t *v = g ? base_words(vs, &vn, err, sizeof err) : NULL, *f = v ? base_words(fs, &fn, err, sizeof err) : NULL;
    if (f) o = vka_spv_gs_link(g, gn, v, vn / 4, f, fn / 4, &copied, &nulled, &on, err, sizeof err);
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    free(g); free(v); free(f); free(o);
    if (mod && !again) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOGQ(shader, "geometry shader %016llx: outputs added for pixel shader %016llx's inputs it does not write: locations %#x copied from vertex shader %016llx, %#x null (vka_spv_gs_link)",
                                                                       (unsigned long long)gs->key, (unsigned long long)fs->key, copied, (unsigned long long)vs->key, nulled); }
    else if (err[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("geometry shader %016llx with pixel shader %016llx: inputs it does not write not added (%s); a driver may refuse the pipeline", (unsigned long long)gs->key, (unsigned long long)fs->key, err); }
    pthread_mutex_lock(&g_mu);   // (two threads may have made it at once: the first one in the list wins, the other's module is destroyed; no pipeline was made from it)
    if (!(l = gl_find(gs->gslink, vs->key, fs->key, claim)) && (l = calloc(1, sizeof *l))) { l->next = gs->gslink; l->vs = vs->key; l->fs = fs->key; l->claim = claim; gs->gslink = l; }
    if (l) mod = vka_mh_put(&l->h, mod, &drop);
    pthread_mutex_unlock(&g_mu);
    if (drop) vk.vkDestroyShaderModule(V.dev, drop, NULL);
    return mod;
}
// The base vertex module with the inputs of umask / smask retyped (vka_spvpatch.c), slotted by pair of masks
struct vka_vinmod { struct vka_vinmod *next; uint32_t u, s, swz; vka_mh h; };
static struct vka_vinmod *vin_find_swz(struct vka_vinmod *l, uint32_t u, uint32_t s, uint32_t swz) { for (; l; l = l->next) if (l->u == u && l->s == s && l->swz == swz) break; return l; }
static struct vka_vinmod *vin_find(struct vka_vinmod *l, uint32_t u, uint32_t s) { return vin_find_swz(l, u, s, 0); }
// A rewritten module (none: the rewrite refused) into its node of *list. Two threads (the frame path and a prewarm or optimizer thread) may have made it at once: the
// first one in the list wins, the other's module is destroyed (no pipeline was made from it: it never left its maker)
static VkShaderModule vin_put(struct vka_vinmod **list, uint32_t u, uint32_t s, uint32_t swz, VkShaderModule mod) {
    VkShaderModule drop = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu);
    struct vka_vinmod *v = vin_find_swz(*list, u, s, swz);
    if (!v && (v = calloc(1, sizeof *v))) { v->next = *list; v->u = u; v->s = s; v->swz = swz; *list = v; }
    if (v) mod = vka_mh_put(&v->h, mod, &drop);
    pthread_mutex_unlock(&g_mu);
    if (drop) vk.vkDestroyShaderModule(V.dev, drop, NULL);
    return mod;
}
VkShaderModule vka_shader_vin_module(vka_shader *s, uint32_t umask, uint32_t smask, uint32_t swz) {
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = "";
    pthread_mutex_lock(&g_mu);
    held(s, "retyped vertex");
    struct vka_vinmod *v = vin_find_swz(s->vin, umask, smask, swz); int have = v && vka_mh_get(&v->h, &mod);
    pthread_mutex_unlock(&g_mu);
    if (!have) {
        const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
        size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
        if (w) prep_words(s->e, s->key, &w, &nb);
        size_t on = 0; uint32_t *o = w && (umask | smask) ? vka_spv_vin_retype(w, nb / 4, umask, smask, &on, err, sizeof err) : NULL;
        if (w && swz) { uint32_t *t = o ? o : w; size_t n = o ? on : nb / 4, tn = 0; if (o || !(umask | smask)) { uint32_t *z = vka_spv_vp_swizzle(t, n, swz, &tn, err, sizeof err); free(o); o = z; on = tn; } }
        if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
                 VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
        free(w); free(o);
        if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("vertex shader %016llx: inputs %#x (uint) / %#x (int) not retyped%s: %s; the base module reads them as floats", (unsigned long long)s->key, umask, smask, swz ? ", viewport swizzle not applied" : "", err); }
        mod = vin_put(&s->vin, umask, smask, swz, mod);
    }
    return mod || swz ? mod : vka_shader_module(s, DMSH_VK_MOD_BASE);   // a refused swizzle takes the base in pstate_fill, so it also gets the base part id
}
// The base pixel module with the float outputs of umask / smask retyped for integer attachments (vka_spvpatch.c vka_spv_fout_retype): made once per pair of masks, as the vertex ones
VkShaderModule vka_shader_fout_module(vka_shader *s, uint32_t umask, uint32_t smask) {
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = "";
    pthread_mutex_lock(&g_mu);
    held(s, "retyped pixel");
    struct vka_vinmod *v = vin_find(s->fout, umask, smask); int again = v != NULL, have = v && vka_mh_get(&v->h, &mod);
    pthread_mutex_unlock(&g_mu);
    if (!have) {
        const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
        size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
        if (w) prep_words(s->e, s->key, &w, &nb);
        size_t on = 0; uint32_t *o = w ? vka_spv_fout_retype(w, nb / 4, umask, smask, &on, err, sizeof err) : NULL;
        if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
                 VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
        free(w); free(o);
        if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: outputs %#x (uint) / %#x (int) not retyped for their integer targets: %s; the base module, whose float outputs those targets do not take", (unsigned long long)s->key, umask, smask, err); }
        else if (!again) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(shader, "pixel shader %016llx: float outputs %#x (uint) / %#x (int) retyped for their integer targets (their bits written as they are)", (unsigned long long)s->key, umask, smask); }
        mod = vin_put(&s->fout, umask, smask, 0, mod);
    }
    return mod ? mod : vka_shader_module(s, DMSH_VK_MOD_BASE);   // (the rewrite refused: the base module)
}
// The yes / no questions of the draw path, which builds no pipeline and so must hold no handle: asked of the node (vka_mh_has). The first question of a kind makes
// the module once, under a hold of its own, to learn the answer
#define MOD_ASK(find, make) \
    for (int pass = 0; ; pass++) { \
        pthread_mutex_lock(&g_mu); __typeof__(find) v_ = (find); int known = v_ != NULL, own = v_ && vka_mh_has(&v_->h); pthread_mutex_unlock(&g_mu); \
        if (known || pass) return own; \
        vka_shader *one_[1] = {s}; vka_shader_pin(one_, 1); (void)(make); vka_shader_unpin(one_, 1); \
    }
int vka_shader_fout_retyped(vka_shader *s, uint32_t umask, uint32_t smask) { MOD_ASK(vin_find(s->fout, umask, smask), vka_shader_fout_module(s, umask, smask)) }
// A compute module with the float storage images at bindings of umask / smask retyped as uint / int images (vka_spvpatch.c vka_spv_img_retype), for integer textures bound
// there: made once per pair of masks from the module the pipeline would use (cs_variant, as vka_shader_cs_module). VK_NULL_HANDLE when it cannot be made (logged): the caller
// keeps the base pipeline, whose bound views read the bits as floats (vka_tex.c class_twin)
struct vka_imgmod { struct vka_imgmod *next; uint64_t u, s; vka_mh h;
};
static struct vka_imgmod *img_find(struct vka_imgmod *l, uint64_t u, uint64_t s) { for (; l; l = l->next) if (l->u == u && l->s == s) break; return l; }
VkShaderModule vka_shader_img_module(vka_shader *s, uint64_t umask, uint64_t smask) {
    VkShaderModule mod = VK_NULL_HANDLE, drop = VK_NULL_HANDLE; char err[256] = "";
    pthread_mutex_lock(&g_mu);
    held(s, "retyped compute");
    struct vka_imgmod *v = img_find(s->img, umask, smask); int again = v != NULL, have = v && vka_mh_get(&v->h, &mod);
    pthread_mutex_unlock(&g_mu);
    if (have) return mod;
    int var = cs_variant(s);
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, var);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w) prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_img_retype(w, nb / 4, 0, umask, smask, &on, err, sizeof err) : NULL;   // (compute: stage 0's binding range)
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    free(w); free(o);
    if (!again || !mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) {
        if (mod) VLOGQ(shader, "compute shader %016llx: images and textures at bindings %#llx (uint) / %#llx (int) retyped for the integer textures bound there (their bits read and written as they are)",
                      (unsigned long long)s->key, (unsigned long long)umask, (unsigned long long)smask);
        else VRED("compute shader %016llx: images and textures at bindings %#llx (uint) / %#llx (int) not retyped for their integer textures: %s; the base module, which reads them as floats",
                  (unsigned long long)s->key, (unsigned long long)umask, (unsigned long long)smask, err); } }
    pthread_mutex_lock(&g_mu);
    if (!(v = img_find(s->img, umask, smask)) && (v = calloc(1, sizeof *v))) { v->next = s->img; v->u = umask; v->s = smask; s->img = v; }
    if (v) mod = vka_mh_put(&v->h, mod, &drop);
    pthread_mutex_unlock(&g_mu);
    if (drop) vk.vkDestroyShaderModule(V.dev, drop, NULL);
    return mod;
}
int vka_shader_multi_vp(vka_shader *s) {
    if (!s->multi_vp) {
        size_t nb = 0; char err[256] = ""; uint32_t *w = s->own_mod && !s->gs_in ? NULL : base_words(s, &nb, err, sizeof err);
        int m = w && vka_spv_builtin(w, nb / 4, 10); free(w);
        if (m && !V.multi_vp) { VRED_ONCE("shader %016llx picks a viewport and the device has one: drawn through viewport 0", (unsigned long long)s->key); m = 0; }
        s->multi_vp = m ? 1 : 2;
    }
    return s->multi_vp == 1;
}
int vka_shader_pixel_cuts(vka_shader *s) {
    if (!s->pixel_cuts) {
        const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
        size_t nb = 0; char err[256] = ""; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
        s->pixel_cuts = (uint16_t)((w ? vka_spv_pixel_cuts(w, nb / 4) : VKA_CUTS_ALL) + 1);
        free(w);
    }
    return s->pixel_cuts - 1;
}
int vka_shader_srgb_opaque(vka_shader *s) {
    if (!s->srgb_opaque) {
        const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
        size_t nb = 0; char err[256] = ""; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
        s->srgb_opaque = w && vka_spv_srgb_opaque(w, nb / 4) ? 1 : 2;
        free(w);
    }
    return s->srgb_opaque == 1;
}
int vka_shader_first_group(vka_shader *s) {
    if (!s->first_group) {   // (two threads at once read the same answer)
        const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
        size_t nb = 0; char err[256] = ""; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
        s->first_group = w && vka_spv_first_group(w, nb / 4) ? 1 : 2;
        free(w);
    }
    return s->first_group == 1;
}
int vka_shader_int_uses(vka_shader *s, uint64_t *all, uint64_t *buf) {
    if (!s->int_known) {   // (two threads at once read the same answer)
        const uint64_t only = V.tex_raw ? vka_shader_writes(s) : ~0ull; uint64_t a = 0, b = 0;
        if (only && s->b && s->e->bind_count && (!s->own_mod || s->gs_in) && !s->gen) {
            size_t nb = 0; char err[256] = ""; uint32_t *w = base_words(s, &nb, err, sizeof err);
            if (w) prep_words(s->e, s->key, &w, &nb);   // (as the module: some textures become buffer textures)
            if (w) vka_spv_int_uses(w, nb / 4, vka_shader_bind_base(s), &a, &b);
            free(w);
        }
        s->int_all = a & only; s->int_buf = b & only; s->int_known = 1;
    }
    *all = s->int_all; *buf = s->int_buf;
    return *all != 0;
}
// For the parts pass. Only the float inputs the draw can retype, and only if the module accepts that rewrite.
int vka_shader_vin_uses(vka_shader *s, uint32_t *u, uint32_t *i) {
    *u = *i = 0;
    if (V.vin_raw || s->own_mod || s->gen || s->memu || s->e->stage != DMSH_VK_STAGE_VS || !s->e->vin_mask) return 0;
    uint32_t mask = s->e->vin_mask;
    for (int l = 0; l < 32; l++) if ((s->e->vin_types >> (2 * l) & 3) != DMSH_VK_TYPE_FLOAT) mask &= ~(1u << l);
    if (!mask) return 0;
    size_t nb = 0, on; char err[256] = ""; uint32_t *w = base_words(s, &nb, err, sizeof err);
    if (w) prep_words(s->e, s->key, &w, &nb);
    if (w) {
        vka_spv_vin_uses(w, nb / 4, u, i); *u &= mask; *i &= mask;
        if (*u | *i) { uint32_t *o = vka_spv_vin_retype(w, nb / 4, *u, *i, &on, err, sizeof err); if (!o) *u = *i = 0; free(o); }
    }
    free(w);
    return (*u | *i) != 0;
}
// Look for a candidate before making modules. The selector knows whether the pool read actually gained early tests,
// whether a centroid was stripped and whether the driver accepted the twins. No pipeline is made here.
int vka_shader_part_twins(vka_shader *s) {
    int pool = 0;
    if (vka_tex_pfb_flags() & VKA_PFB_EARLY) for (unsigned i = 0; i < s->e->bind_count; i++) if (s->b[i].kind == DMSH_VK_KIND_TEX_POOL) pool = 1;
    if (!pool) {
        if (VKA_ENV("DM_VK_CENTROID", 0)) return 0;
        int mark = s->part_centroid;
        if (!mark) {   // made before import, or the components were not read
            size_t nb = 0; char err[256] = ""; uint32_t *w = base_words(s, &nb, err, sizeof err);
            if (w) { mark = part_centroid(w, nb); free(w); }
        }
        if (mark != 1) return 0;
    }
    uint8_t bits;
    vka_shader_pfb_pick(vka_shader_module(s, DMSH_VK_MOD_BASE), 1, 0, 2, &bits);
    return bits;
}
int vka_shader_img_ok(vka_shader *s, uint64_t umask, uint64_t smask) { MOD_ASK(img_find(s->img, umask, smask), vka_shader_img_module(s, umask, smask)) }
// A graphics stage's module with its float textures and images at the bindings of tex_u / tex_s (of its binding range) retyped as uint / int (vka_spv_img_retype), for
// integer texture views bound there (an R16G16_UINT, R32_UINT or RGBA8_UINT view: the hardware hands the shader their integer bits, and a float view of the same size,
// class_twin, converts them). Made on top of what the pipeline would use: the library variant, the vertex input or pixel output retype, the folded specialization constants.
// Made once per key; VK_NULL_HANDLE when it cannot be made (logged once per shader): the caller keeps the module without it
struct vka_texmod { struct vka_texmod *next; vka_texmod_key k; vka_mh h; };
static struct vka_texmod *tex_find(struct vka_texmod *l, const vka_texmod_key *k) { for (; l; l = l->next) if (!memcmp(&l->k, k, sizeof *k)) break; return l; }
static vka_texmod_key tex_key(const vka_texmod_key *key) {   // (every byte set: the keys are compared whole)
    vka_texmod_key k; memset(&k, 0, sizeof k); k.variant = key->variant; k.vin_u = key->vin_u; k.vin_s = key->vin_s; k.fout_u = key->fout_u; k.fout_s = key->fout_s;
    k.frz = key->frz; k.tex_u = key->tex_u; k.tex_s = key->tex_s; k.id_slot = key->id_slot;
    return k;
}
int vka_shader_tex_range(const vka_shader *s) {
    int st = s->e->stage;
    return st == DMSH_VK_STAGE_TS ? DMSH_VK_STAGE_TCS : st == DMSH_VK_STAGE_MS || st == DMSH_VK_STAGE_CS ? DMSH_VK_STAGE_VS : st;
}
uint32_t vka_shader_bind_base(const vka_shader *s) { return s->e->stage == DMSH_VK_STAGE_VS ? vka_vs_base : (uint32_t)vka_shader_tex_range(s) * DMSH_VK_STAGE_BINDINGS; }
uint64_t vka_shader_writes(const vka_shader *s) {
    uint64_t m = 0; uint32_t lo = vka_shader_bind_base(s);
    for (unsigned i = 0; s->b && i < s->e->bind_count; i++)
        if (vka_bind_writes(s->b[i].desc, s->b[i].flags) && s->b[i].set == DMSH_VK_SET_DRAW && s->b[i].binding >= lo && s->b[i].binding < lo + 64) m |= 1ull << (s->b[i].binding - lo);
    return m;
}
VkShaderModule vka_shader_tex_module(vka_shader *s, const vka_texmod_key *key) {
    vka_texmod_key k = tex_key(key);
    VkShaderModule mod = VK_NULL_HANDLE, drop = VK_NULL_HANDLE; char err[256] = "";
    pthread_mutex_lock(&g_mu);
    held(s, "retyped texture");
    struct vka_texmod *v = tex_find(s->tex, &k); int again = v != NULL, have = v && vka_mh_get(&v->h, &mod);
    pthread_mutex_unlock(&g_mu);
    if (have) return mod;
    dmsh_vk_module made; const dmsh_vk_module *m = fs_module(s, k.variant, &made);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (!m) snprintf(err, sizeof err, "no module of variant %d", k.variant);
    if (w && gs_in_words(s, &w, &nb, err, sizeof err)) prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o;
    if (w && (k.vin_u | k.vin_s)) { o = vka_spv_vin_retype(w, nb / 4, k.vin_u, k.vin_s, &on, err, sizeof err); free(w); w = o; nb = on * 4; }
    if (w && (k.fout_u | k.fout_s)) { o = vka_spv_fout_retype(w, nb / 4, k.fout_u, k.fout_s, &on, err, sizeof err); free(w); w = o; nb = on * 4; }
    if (w && k.frz >= 0) { o = vka_spv_spec_freeze(w, nb / 4, DMSH_VK_SPEC_GL_DEPTH, (uint32_t)k.frz, &on); if (o) { free(w); w = o; nb = on * 4; } }
    if (w && k.id_slot && !vka_memu_fs_id(w, nb / 4, k.id_slot)) {
        snprintf(err, sizeof err, "unexpected PrimitiveId input");
        free(w); w = NULL;
    }
    if (w && (k.id_slot || (k.variant & DMSH_VK_MOD_MESH)) && !(k.tex_u | k.tex_s)) { o = w; on = nb / 4; w = NULL; }
    else o = w ? vka_spv_img_retype(w, nb / 4, vka_shader_bind_base(s), k.tex_u, k.tex_s, &on, err, sizeof err) : NULL;
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    free(w); free(o);
    if (!mod || (!again && !k.id_slot && !(k.variant & DMSH_VK_MOD_MESH))) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32) {
        if (k.id_slot) {
            VRED("pixel shader %016llx: mesh PrimitiveId at location %u unavailable: %s", (unsigned long long)s->key, k.id_slot - 1u, err);
        } else if (k.variant & DMSH_VK_MOD_MESH) {
            VRED("pixel shader %016llx: native mesh variant %u unavailable: %s", (unsigned long long)s->key, (unsigned)k.variant, err);
        } else if (mod) VLOGQ(shader, "%s shader %016llx: textures at bindings %#llx (uint) / %#llx (int) of its range retyped for the integer texture views bound there (variant %d; their bits read as they are)",
                      stage_name(s->e->stage), (unsigned long long)s->key, (unsigned long long)k.tex_u, (unsigned long long)k.tex_s, k.variant);
        else VRED("%s shader %016llx: textures at bindings %#llx (uint) / %#llx (int) not retyped for their integer texture views: %s; read through float views of the same size, which convert them",
                  stage_name(s->e->stage), (unsigned long long)s->key, (unsigned long long)k.tex_u, (unsigned long long)k.tex_s, err); } }
    pthread_mutex_lock(&g_mu);
    if (!(v = tex_find(s->tex, &k)) && (v = calloc(1, sizeof *v))) { v->next = s->tex; v->k = k; s->tex = v; }
    if (v) mod = vka_mh_put(&v->h, mod, &drop);
    pthread_mutex_unlock(&g_mu);
    if (drop) vk.vkDestroyShaderModule(V.dev, drop, NULL);
    return mod;
}
int vka_shader_tex_ok(vka_shader *s, const vka_texmod_key *key) { vka_texmod_key k = tex_key(key); MOD_ASK(tex_find(s->tex, &k), vka_shader_tex_module(s, &k)) }

// A build's hold on its shaders. The last unpin destroys every module of the shader, g_mu held: no build has a handle of it then, and one that begins pins first
static void slot_drop(vka_mh *h) { VkShaderModule m = vka_mh_take(h); if (m) vk.vkDestroyShaderModule(V.dev, m, NULL); }
static void mods_drop(vka_shader *s) {
    for (size_t i = 0; i < sizeof s->mods / sizeof *s->mods; i++) if (s->mods[i]) { vk.vkDestroyShaderModule(V.dev, s->mods[i], NULL); s->mods[i] = VK_NULL_HANDLE; }
    if (s->gs_claim) { vk.vkDestroyShaderModule(V.dev, s->gs_claim, NULL); s->gs_claim = VK_NULL_HANDLE; }
    for (int i = 0; i < 2; i++) if (s->frz[i]) { vk.vkDestroyShaderModule(V.dev, s->frz[i], NULL); s->frz[i] = VK_NULL_HANDLE; }
    for (struct vka_vinmod *v = s->vin; v; v = v->next) slot_drop(&v->h);
    for (struct vka_vinmod *v = s->fout; v; v = v->next) slot_drop(&v->h);
    for (struct vka_imgmod *v = s->img; v; v = v->next) slot_drop(&v->h);
    for (struct vka_texmod *v = s->tex; v; v = v->next) slot_drop(&v->h);
    for (struct vka_gslink *v = s->gslink; v; v = v->next) slot_drop(&v->h);
}
void vka_shader_pin(vka_shader *const *sh, int n) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < n; i++) if (sh[i]) vka_mh_pin(&sh[i]->pins);
    pthread_mutex_unlock(&g_mu);
}
// ponytail: a shader several queued builds share is made again for each; a short grace list of given-back shaders if a start's prewarm time shows it
void vka_shader_unpin(vka_shader *const *sh, int n) {
    int rel = rel_on();
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < n; i++) if (sh[i] && vka_mh_unpin(&sh[i]->pins) && rel && !sh[i]->own_mod) mods_drop(sh[i]);
    pthread_mutex_unlock(&g_mu);
}
// A new shader of key from L (not in the table yet)
static vka_shader *make_new(const vka_shlib *L, uint64_t key, int private_parent) {
    const dmsh_vk_entry *e = vka_shlib_find(L, key);
    const dmsh_vk_bind *binds = e ? vka_shlib_binds(L, e) : NULL;
    int mixed = 0;
    for (unsigned i = 0; e && i < e->bind_count; i++)
        if (vka_mixed_candidate(&binds[i])) { mixed = 1; break; }
    const int moved = vka_vs_base && e && e->stage == DMSH_VK_STAGE_VS;
    uint16_t rows[ROWS_MAX]; const int nrows = e && rows_on() ? rows_slots(L, e, rows) : 0;
    size_t copy_bytes = e && (moved || mixed || nrows || vka_texel_bindings(binds, e->bind_count, NULL)) ? e->bind_count * sizeof *binds : 0;
    size_t vin_bytes = e && e->stage == DMSH_VK_STAGE_VS ? sizeof *e : 0;
    vka_shader *s = calloc(1, sizeof *s + vin_bytes + copy_bytes); if (!s) return NULL;
    dmsh_vk_entry *vin = vin_bytes ? memcpy(s + 1, e, vin_bytes) : NULL;
    dmsh_vk_bind *legacy = copy_bytes ? memcpy((uint8_t *)(s + 1) + vin_bytes, binds, copy_bytes) : NULL;
    for (unsigned i = 0; moved && i < e->bind_count; i++) if (legacy[i].set == DMSH_VK_SET_DRAW) legacy[i].binding = (uint16_t)(legacy[i].binding + vka_vs_base);   // as its modules (vka_shlib_spirv)
    s->key = key; s->lib = L;
    const char *why = NULL; char err[256] = "";
    if (!e) why = "not in the shader library";
    else {
        // Draws and capture use the corrected entry. The library hash still identifies the on-disk bytes.
        s->e = vin ? vin : e; s->b = legacy ? legacy : binds; s->chash = private_parent ? 0 : vka_shlib_entry_hash(L, e);
        why = refusal(L, e);
        const dmsh_vk_module *m = why ? NULL : vka_shlib_module(L, e, DMSH_VK_MOD_BASE);
        if (!why && !m) why = "no base module";
        memset(s->fcomp, 0xf, sizeof s->fcomp);
        // No module yet for a task / mesh shader drawn through compute (converted at first draw, with the same binding records), nor, with modules given back after
        // their builds (rel_on), for any shader: its first pipeline build makes it (vka_shader_module), so a shader that is resolved and never built holds none
        int deferred = (private_parent && e->stage == DMSH_VK_STAGE_CS) || (V.memu && (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS)) || rel_on();
        if (m) s->mods[DMSH_VK_MOD_BASE] = spv_module_(V.dev, L, e, m, key, &why, err, sizeof err,
            e->stage == DMSH_VK_STAGE_FS && VKA_ENV("DM_VK_FOUT_COMPS", 1) ? s->fcomp : NULL, mixed ? legacy : NULL, vin, s, deferred);
        if (legacy) vka_texel_bindings(legacy, e->bind_count, legacy);  // after mixed-handle recovery, which uses the sampler metadata
        for (int k = 0; k < nrows; k++) for (unsigned i = 0; i < e->bind_count; i++) if (legacy[i].set == DMSH_VK_SET_DRAW && legacy[i].binding == rows[k]) {
            legacy[i].desc = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; legacy[i].dim = 5; legacy[i].skind = 0;
        }
        if (nrows) {
            static _Atomic uint64_t made; uint64_t n = atomic_fetch_add(&made, 1) + 1;
            if (!(n & (n - 1))) VLOGQ(shader, "buffer textures: %llu shaders read theirs directly (%d in %016llx; DM_VK_TBUF_DIRECT)", (unsigned long long)n, nrows, (unsigned long long)key);
        }
        if (!why && e->stage == DMSH_VK_STAGE_GS && (vka_importing || VKA_ENV("DM_VK_GS_CLAIM", 1))) {   // the parts pass always excludes writers
            char e2[256] = ""; s->gs_fx = gs_words(s, NULL, NULL, e2, sizeof e2);
            if (vka_importing && !VKA_ENV("DM_VK_GS_CLAIM", 1)) s->gs_fx = s->gs_fx ? -1 : 0;   // keep the unclaimed layout
            else if (s->gs_fx < 0) VRED("geometry shader %016llx: memory writes not put under a claim (%s): drawn as it is, its writes repeated by the device's runs of each primitive", (unsigned long long)key, e2);
            else if (s->gs_fx) VLOGQ(shader, "geometry shader %016llx: %d memory writes, made by one run per primitive (a claim word per primitive at set 0 binding %d)", (unsigned long long)key, s->gs_fx, VKA_GS_CLAIM_BINDING);
        }
        if (!why && !private_parent && e->c1_len) {   // the c1 bytes: a uniform buffer of their own, made once
            if (vka_static(e->c1_len, V.ub_align, &s->c1)) { memcpy(s->c1.ptr, vka_shlib_c1(L, e), e->c1_len); s->c1_len = e->c1_len; }
            else why = "no static memory for its c1 bytes";
        }
    }
    if (why) {
        s->bad = 1;
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64) VRED("shader %016llx (%s): %s; its draws are skipped", (unsigned long long)key, e ? stage_name(e->stage) : "?", why);
    }
    return s;
}
vka_shader *vka_shader_loaded(uint64_t key) {
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, &g_lib, 0);
    vka_shader *s = h ? h->sh : NULL;
    pthread_mutex_unlock(&g_mu);
    return s;
}
// Bound the compiler input before taking a slot. The private device uses the immutable
// compute list. The game device may already have selected a replacement from its layer.
// Read only the module table, including any larger alternate variant.
uint32_t vka_hold_module_bytes(uint64_t key, const vka_shader *cs) {
    const vka_shlib *lib = cs ? cs->lib : &g_lib;
    const dmsh_vk_entry *e = cs ? cs->e : vka_shlib_find(lib, key);
    if (!lib || !e || e->stage != DMSH_VK_STAGE_CS) return 0;
    uint32_t bytes = 0;
    for (unsigned j = 0; j < e->mod_count; j++) {
        uint32_t n = lib->mod[e->mod + j].size;
        if (n > bytes) bytes = n;
    }
    return bytes;
}
// The import list names the prepared library itself. Resolve binding corrections
// without a game module, constant buffer or an entry in the game's shader table.
vka_shader *vka_hold_shader(uint64_t key) {
    vka_shader *s = make_new(&g_lib, key, 1);
    if (s && s->bad) { free(s); return NULL; }
    return s;
}
// s into the table under (key, tag, ch), unless another thread put one there meanwhile: then s is undone and that one returned. own: s's own library (a layer shader's), freed with s
static vka_shader *sh_settle(uint64_t key, const vka_shlib *tag, uint64_t ch, vka_shader *s, vka_shlib *own) {
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, tag, ch);
    if (h) {
        if (s->mods[0]) vk.vkDestroyShaderModule(V.dev, s->mods[0], NULL);
        free(s); s = h->sh; if (own) { vka_shlib_close(own); free(own); }
    }
    else sh_put(key, tag, ch, s);
    pthread_mutex_unlock(&g_mu);
    return s->bad ? NULL : s;
}
vka_shader *vka_shader_make(const vka_shlib *L, uint64_t key) {
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, L, 0);
    if (h) { vka_shader *s = h->sh; pthread_mutex_unlock(&g_mu); return s->bad ? NULL : s; }
    pthread_mutex_unlock(&g_mu);
    vka_shader *s = make_new(L, key, 0);
    return s ? sh_settle(key, L, 0, s, NULL) : NULL;
}
// A shader of the run-time layer LY (held by the caller: vka_ly_get): found by key and entry hash, else made from a copy of its entry, so it never points into LY.
// NULL = LY lacks key, the copy failed (logged), or the shader is refused
static vka_shader *layer_make(const vka_shlib *LY, uint64_t key) {
    const dmsh_vk_entry *e = vka_shlib_find(LY, key);
    if (!e) return NULL;
    uint64_t ch = vka_shlib_entry_hash(LY, e);
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, &g_ly_tag, ch);
    if (h) { vka_shader *s = h->sh; pthread_mutex_unlock(&g_mu); return s->bad ? NULL : s; }
    pthread_mutex_unlock(&g_mu);
    char err[256]; vka_shlib *own = calloc(1, sizeof *own);
    if (!own || !vka_shlib_extract(own, LY, e, err, sizeof err)) {
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx of the shader layer not copied (%s): its draws are skipped", (unsigned long long)key, own ? err : "out of memory");
        free(own); return NULL;
    }
    vka_shader *s = make_new(own, key, 0);
    if (!s) { vka_shlib_close(own); free(own); return NULL; }
    return sh_settle(key, &g_ly_tag, ch, s, own);
}

// A shader of the game's library by key, the library loaded if it is not yet (the prewarm threads, vka_pso.c); NULL = no library, not in it, or refused
int vka_shader_variant_key(uint64_t key) {
    int ok = lib_ready();
    return ok && !vka_shlib_find(&g_lib, key) && vka_shlib_find(&g_lib, key ^ VKA_INST_KEY_XOR);
}
#include "vka_pwshader.inc"
// s was made from the run-time layer: its lib is the entry's own copy (layer_make), never the game's library; a variant copies its base whole (vka_shader_remap), lib included
int vka_shader_from_layer(const vka_shader *s) { return s && s->lib && s->lib != &g_lib; }

// A decoded source program names its stages, but contains no attachment or vertex state.
int vka_prepare_source_pair(uint64_t vertex, uint64_t fragment) {
    if (!lib_ready() || g_lib_empty) return 0;
    const dmsh_vk_entry *vs = vka_shlib_find(&g_lib, vertex), *fs = vka_shlib_find(&g_lib, fragment);
    int mesh = vs && vs->stage == DMSH_VK_STAGE_MS;   // (in the vertex shader's place; drawn through compute, it gives the vertex shader of its output)
    if (!vs || !fs || (vs->stage != DMSH_VK_STAGE_VS && !mesh) || fs->stage != DMSH_VK_STAGE_FS) return 0;
    vka_shader *sh[VKA_NSTAGE] = {0}, *s = vka_shader_make(&g_lib, vertex);
    if (s && mesh && V.memu) { s = vka_memu_vs_of(s, 0); mesh = 0; }
    sh[mesh ? 7 : 0] = s;
    sh[1] = vka_shader_make(&g_lib, fragment);
    if (V.memu) s = sh[0] = vka_memu_vs_for(sh[0], sh[1]);
    vka_layout layout;
    return s && sh[1] && vka_layout_of(sh, 0, &layout);
}

// The pipeline cache's stamp (vka_pso.c, vka_pckeep.h): key's entry in the game's library as a hash of its bytes (vka_shlib_entry_hash); with no library (the empty one),
// its entry in the run-time layer mapped now (lib_load maps an earlier run's before the cache opens). 0 = not there, or no library. With a real library the layer's
// shaders are not counted, as before (its layer is mapped only at the first poll, after the cache opened)
void vka_shader_same(uint64_t *key, uint64_t *content) {
    const dmsh_vk_entry *e = lib_ready() && g_lib.same ? vka_shlib_find(&g_lib, *key) : NULL, *o = e ? vka_shlib_same(&g_lib, e) : NULL;
    if (o == e || (content && *content != vka_shlib_entry_hash(&g_lib, e))) return;   // (another shader under this key: a run-time layer's, a generated one)
    *key = o->key; if (content) *content = vka_shlib_entry_hash(&g_lib, o);
}
uint32_t vka_shader_lib_graphics(uint64_t **vs, uint32_t *nvs, uint64_t **fs) {
    uint32_t n = 0; *nvs = 0; *vs = *fs = NULL;
    if (!lib_ready() || g_lib_empty) return 0;
    *vs = malloc(g_lib.h->entry_count * sizeof **vs); *fs = malloc(g_lib.h->entry_count * sizeof **fs);
    if (!*vs || !*fs) { free(*vs); free(*fs); *vs = *fs = NULL; return UINT32_MAX; }
    for (unsigned i = 0; i < g_lib.h->entry_count; i++) {
        const dmsh_vk_entry *e = &g_lib.ent[i]; uint64_t key = e->key;
        if (e->stage != DMSH_VK_STAGE_VS && e->stage != DMSH_VK_STAGE_FS) continue;
        vka_shader_same(&key, NULL); if (key != e->key) continue;
        if (e->stage == DMSH_VK_STAGE_VS) (*vs)[(*nvs)++] = key; else (*fs)[n++] = key;
    }
    if (!n && !*nvs) { free(*vs); free(*fs); *vs = *fs = NULL; }
    return n;
}
uint64_t vka_shader_content(uint64_t key) {
    int ok = lib_ready();
    const dmsh_vk_entry *e = ok ? vka_shlib_find(&g_lib, key) : NULL;
    if (e || !ok || !g_lib_empty) return e ? vka_shlib_entry_hash(&g_lib, e) : 0;
    vka_lyh *LH = vka_ly_get(&g_ly); const vka_shlib *LY = LH ? LH->obj : NULL;
    e = LY ? vka_shlib_find(LY, key) : NULL;
    uint64_t h = e ? vka_shlib_entry_hash(LY, e) : 0;
    vka_ly_put(&g_ly, LH);
    return h;
}
// The shaders of the game's library this run made (refused ones and instanced variants left out), and with no library the run-time layer's (vka_shader_content), with
// their entry hashes: malloc'd, *n of them (NULL, 0 = none). A key the layer rebuilt during the run may be listed twice, once per entry made
vka_pck_ent *vka_shader_made(size_t *n) {
    *n = 0;
    pthread_mutex_lock(&g_mu);
    vka_pck_ent *out = g_lib_state > 0 && g_shn ? malloc(g_shn * sizeof *out) : NULL;
    for (size_t i = 0; out && i < g_shcap; i++) {
        const shent *h = &g_sh[i];
        if (h->sh && (h->lib == &g_lib || (g_lib_empty && h->lib == &g_ly_tag)) && !h->sh->bad && h->sh->e && h->sh->e->key == h->key && h->sh->chash) out[(*n)++] = (vka_pck_ent){h->key, h->sh->chash};
    }
    pthread_mutex_unlock(&g_mu);
    return out;
}

// Every shader of a library through the device's compiler: each module made, each stage's set-0 layout made, each compute shader's pipeline built (graphics pipelines need
// a pair and state, so vertex and pixel shaders stop at the module and layout). DM_VK_SHLIB_CHECK=1 runs it when the game's library loads; the selftest runs it on DM_VK_SHLIB.
// Returns the number of failures; one log line per failure kind and a summary
int vka_shlib_check_all(const vka_shlib *L) {
    unsigned n = L->h->entry_count, made = 0, refused = 0, nolayout = 0, cs = 0, csfail = 0; uint64_t t0 = now_ns();
    for (unsigned i = 0; i < n; i++) {
        const dmsh_vk_entry *e = &L->ent[i];
        vka_shader *s = vka_shader_make(L, e->key);
        if (!s) { refused++; continue; }
        made++;
        vka_shader *one[1] = {s}; vka_shader_pin(one, 1);
        if (rel_on() && !(V.memu && (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS)) && !vka_shader_module(s, DMSH_VK_MOD_BASE)) nolayout++;
        for (int v = 1; v <= DMSH_VK_MOD_SHUFFLE_ROWS; v++)   // the variants through the compiler too (counted as failures); not the shuffle modules of a one-lane shader (cs_variant)
            if (vka_shlib_module(L, e, v) && !(v >= DMSH_VK_MOD_SHUFFLE_LDS && e->stage == DMSH_VK_STAGE_CS && one_lane_pick_base(s)) && !vka_shader_module(s, v)) nolayout++;
        if (V.mesh && !V.memu && e->stage == DMSH_VK_STAGE_FS && (e->flags & DMSH_VK_F_MESH_SHARED)) {
            for (int v = DMSH_VK_MOD_BASE; v <= DMSH_VK_MOD_DUAL; v++) if (vka_shlib_module(L, e, v)) {
                vka_texmod_key tk = {.variant = (uint16_t)(v | DMSH_VK_MOD_MESH), .frz = -1};
                if (!vka_shader_tex_module(s, &tk)) nolayout++;
            }
        }
        vka_shader *sh[VKA_NSTAGE] = {0}; int st = vka_nvn_stage(e->stage); if (st < 0) { nolayout++; vka_shader_unpin(one, 1); continue; } sh[st] = s;
        vka_layout lay;
        if (!vka_layout_of(sh, st == 5, &lay)) { nolayout++; vka_shader_unpin(one, 1); continue; }
        if (st == 5) { uint64_t t = now_ns(); cs++; if (!vka_cs_pipeline(s, &lay)) csfail++;
                       if (cs <= 3 || cs % 25 == 0) VLOG("shader library check: compute pipeline %u (%016llx) %.0f ms; %u / %u shaders", cs, (unsigned long long)e->key, (now_ns() - t) / 1e6, i + 1, n); }
        vka_shader_unpin(one, 1);
        if ((i + 1) % 2000 == 0) VLOG("shader library check: %u / %u shaders, %.1f s", i + 1, n, (now_ns() - t0) / 1e9);
    }
    VLOG("shader library check: %u shaders, %u modules made, %u refused, %u without a layout, %u compute pipelines (%u failed), %.1f s",
         n, made, refused, nolayout, cs, csfail, (now_ns() - t0) / 1e9);
    vka_pso_save(1);
    return (int)(nolayout + csfail);
}

// Import uses a separate process with its per-build cache lease held. No surface, draws,
// guest memory or title-specific recipe is needed for an unspecialized compute pipeline.
// Graphics and binding-mask specializations remain exact-state work learned during play.
// Keep shader and layout creation on the import thread. Only independent driver
// calls overlap. A bounded group drains before another pressure check or cache save.
typedef struct {
    vka_shader *cs;
    vka_layout layout;
    uint64_t mesh;   // instead of cs: a task or mesh shader, its compute form `form`
    uint64_t umask;   // with cs: made with these images and textures as uints (vka_shader_int_uses)
    int form, result, big, started;
} import_job;
// A long Turnip compile holds up to 28,000 memory maps, so one of these runs at a time, beside the small ones. By the SPIR-V it compiles: Kirby Air Riders' 85 shaders of
// 1.1 MB take 5.8 s each on the Adreno 740, those of 0.4 to 0.6 MB 0.3 s, a few up to 3.2 s
enum { IMPORT_BIG_BYTES = 768 << 10, IMPORT_PER_WORKER = 8, IMPORT_JOBS = VKPG_CAP_MAX * IMPORT_PER_WORKER };
typedef struct { pthread_mutex_t mu; import_job *jobs; int count, big; } import_group;

// The pass's work in order: every compute shader (*compute of them), then with mesh draws through compute (V.memu) the forms a draw can ask of each task and mesh shader, which
// are compute pipelines too: as it is, and with GL's depth range where the viewport does not give it. Last, the compute shaders that can need a second version for whole-number
// textures (vka_shader_int_uses says which do): with V.tex_raw those that write images, else those with any texture. out NULL: only counted
enum { FORM_CS = -1, FORM_INT = -2 };
typedef struct { uint32_t entry; int form; } pass_item;   // form: FORM_CS a compute shader, FORM_INT its second version, else vka_memu_tag's
#define INT_KEY_XOR 0x494e545645525331ull   // a second version's name in the records of long compiles and of those a pass died with
static int may_retype(const dmsh_vk_entry *e) {
    const dmsh_vk_bind *b = vka_shlib_binds(&g_lib, e);
    for (unsigned i = 0; i < e->bind_count; i++) {
        int d = b[i].desc, image = d == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || d == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        if (b[i].set != DMSH_VK_SET_DRAW || (b[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT | DMSH_VK_DIM_DEPTH))) continue;
        if (V.tex_raw ? vka_bind_writes(d, b[i].flags) : image || d == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || d == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || d == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) return 1;
    }
    return 0;
}
int vka_pass_typed(int who) {
    const char *base = getenv("DM_VK_IMPORT_PROGRESS"); char path[1100], parts[1100];
    if (!base || !*base || snprintf(path, sizeof path, "%s.typed", base) >= (int)sizeof path) return 1;
    if (!access(path, F_OK)) return 1;
    snprintf(parts, sizeof parts, "%s.parts", base);
    int fresh = who == TYPED_PASS && access(base, F_OK) && access(parts, F_OK);
    if ((fresh || who == TYPED_PLAY) && !vka_cache_replace(path, "1\n", 2)) return 0;
    return fresh;
}
// The first draw can enable second versions while the hold starts. Keep one decision from counting through filling the allocation.
static unsigned pass_items(pass_item *out, unsigned *compute, int typed) {
    unsigned n = 0;
    for (uint32_t i = 0; i < g_lib.h->entry_count; i++)
        if (g_lib.ent[i].stage == DMSH_VK_STAGE_CS) { if (out) out[n] = (pass_item){i, FORM_CS}; n++; }
    *compute = n;
    for (uint32_t i = 0; V.memu && i < g_lib.h->entry_count; i++) {
        const dmsh_vk_entry *e = &g_lib.ent[i];
        if (e->stage != DMSH_VK_STAGE_TS && e->stage != DMSH_VK_STAGE_MS) continue;
        int forms = e->stage == DMSH_VK_STAGE_MS && (e->flags & DMSH_VK_F_GL_DEPTH) && !V.clip_ctl ? 2 : 1;
        for (int f = 0; f < forms * (V.memu_many ? 2 : 1); f++) { if (out) out[n] = (pass_item){i, f < forms ? f : 8 + f - forms}; n++; }   // (8, 9: several draws in one dispatch)
    }
    for (uint32_t i = 0; typed && i < g_lib.h->entry_count; i++)
        if (g_lib.ent[i].stage == DMSH_VK_STAGE_CS && may_retype(&g_lib.ent[i])) { if (out) out[n] = (pass_item){i, FORM_INT}; n++; }
    return n;
}

static void import_compile(import_job *job) {
    if (job->cs) job->result = vka_prepare_compute_pipeline(job->cs, &job->layout, job->umask);
    else if (job->mesh) job->result = vka_prepare_mesh_pipeline(job->mesh, job->form);
}
// The next job for a worker: a big one first when none runs, since it takes longest; NULL: nothing left that may start
static import_job *import_next(import_group *g) {
    import_job *small = NULL;
    for (int i = 0; i < g->count; i++) {
        import_job *job = &g->jobs[i];
        if (job->started) continue;
        if (job->big && !g->big) { g->big = job->started = 1; return job; }
        if (!job->big && !small) small = job;
    }
    if (small) small->started = 1;
    return small;
}
static void *import_worker(void *arg) {
    import_group *g = arg;
    vka_fp_host("vk-import");
    pthread_mutex_lock(&g->mu);
    for (import_job *job; (job = import_next(g)); ) {
        pthread_mutex_unlock(&g->mu);
        import_compile(job);
        pthread_mutex_lock(&g->mu);
        if (job->big) g->big = 0;   // (this worker looks again, so a big one left always has a taker)
    }
    pthread_mutex_unlock(&g->mu);
    return NULL;
}

static void import_run(import_job *jobs, int count, int workers) {
    pthread_t threads[VKPG_CAP_MAX];
    uint64_t keys[IMPORT_JOBS];
    int n = 0, started = 0;
    for (int i = 0; i < count; i++)
        if (jobs[i].cs || jobs[i].mesh) keys[n++] = jobs[i].cs ? jobs[i].cs->key ^ (jobs[i].umask ? INT_KEY_XOR : 0) : jobs[i].mesh ^ vka_memu_tag(jobs[i].form);
    vka_pso_prep_begin(keys, n);
    import_group g = {PTHREAD_MUTEX_INITIALIZER, jobs, count, 0};
    if (workers > count) workers = count;
    while (started < workers && !vka_compiler_thread(&threads[started], import_worker, &g))
        started++;
    if (!started) import_worker(&g);
    for (int i = 0; i < started; i++) pthread_join(threads[i], NULL);
    vka_pso_prep_end(keys, n);
}

// Publish the cursor only after the corresponding driver cache is durable. The play
// lease may end this process between any two shaders, including during a checkpoint.
static int compute_cursor_save(const char *path, uint64_t id, unsigned done, unsigned total, unsigned skipped, vka_compute_update old) {
    char record[120];
    int n = snprintf(record, sizeof record, "1 %016llx %u %u %u\n", (unsigned long long)id, done, total, skipped);
    // ComputeProgress reads the first line. While replacing old pipelines keep the end of the old prefix too, so a restart can reconstruct the same order.
    if (g_cs_lanes) n += old.end > done ? snprintf(record + n, sizeof record - n, "lanes32 %u %u\n", old.end, old.skipped)
                                        : snprintf(record + n, sizeof record - n, "lanes32\n");
    return vka_cache_replace(path, record, (size_t)n) != 0;
}

// A different item count or mesh rule vouches only for the compute shaders, the first items. Repartition just that prefix.
static void compute_limit(unsigned compute, unsigned *done, unsigned *skipped, vka_compute_update *old) {
    if (old->end > compute) { old->end = compute; *done = 0; old->skipped = *skipped; }
    if (*done > compute) *done = compute;
    if (*skipped > compute) *skipped = compute;
    if (old->skipped > compute) old->skipped = compute;
}

// Both the offline importer and the hold count the pass's items in order (pass_items).
static unsigned compute_cursor_read(const char *path, uint64_t identity, unsigned total, unsigned compute, unsigned *skipped, vka_compute_update *old) {
    *skipped = 0; *old = (vka_compute_update){0};
    FILE *mark = path ? fopen(path, "r") : NULL;
    if (!mark) return 0;
    unsigned long long id; unsigned done, count, unused, end = 0, prior = 0;
    int valid = fscanf(mark, "1 %llx %u %u %u", &id, &done, &count, &unused) == 4 &&
                id == identity && count >= compute && done <= count && unused <= done;
    if (valid && g_cs_lanes) {
        char rule[16];
        if (fscanf(mark, "%15s", rule) != 1 || strcmp(rule, "lanes32")) { end = done; prior = unused; done = 0; }
        else if (fscanf(mark, "%u", &end) == 1)
            valid = end > done && end <= count && fscanf(mark, "%u", &prior) == 1 && prior <= end;
    }
    fclose(mark);
    if (!valid) return 0;
    *skipped = unused; *old = (vka_compute_update){.end = end, .skipped = prior, .count = count};
    if (count != total) compute_limit(compute, &done, skipped, old);
    return done;
}

// Move only changed compute items to the end of the old prefix, in their original order. The rest are still in the driver's cache.
// The hold stops before the second versions. An interrupted update repeats the partition and resumes at its durable position in it.
static int compute_revisit(pass_item *items, vka_compute_update *old, unsigned *resume, unsigned *skipped, unsigned *hold_end) {
    unsigned next = old->end, second = 0;
    for (unsigned i = old->end; i--;) {
        pass_item it = items[i];
        if (it.form >= 0) continue;
        int changed = cs_lanes_changed(&g_lib.ent[it.entry]);
        if (changed < 0) return 0;
        if (changed) { items[--next] = it; second += it.form == FORM_INT; }
    }
    if (*resume < next) *resume = next;
    if (*skipped > *resume) *skipped = *resume;
    old->kept = next;
    if (hold_end && old->end > *hold_end) *hold_end = old->end - second;
    return 1;
}

// The compute forms of mesh and task shaders (the pass's last items) change with vka_spv_lanes32 on a device with fewer lanes, while the library and the record's identity stay: raise it with
// every change of what that writes. The pass after an app update then makes those again, so that the first start does not (Pixel 9 Pro, Dev 819: 47 of them, 405 s). 1 returns when
// the forms' rule in `path`.lanes is not this one; set: it is now
enum { MESH_LANES_RULE = 2 };
static int mesh_lanes_old(const char *path, int set) {
    char p[1100], b[16]; int rule = 0;
    if (!V.memu || !vka_shader_cs_short() || (size_t)snprintf(p, sizeof p, "%s.lanes", path) >= sizeof p) return 0;
    if (set) return !vka_cache_replace(p, b, (size_t)snprintf(b, sizeof b, "%d\n", MESH_LANES_RULE));
    FILE *f = fopen(p, "r"); if (f) { if (fscanf(f, "%d", &rule) != 1) rule = 0; fclose(f); }
    return rule != MESH_LANES_RULE;
}

__attribute__((visibility("default"))) int nxhost_vk_prepare_compute(int (*limit)(void *), void *arg) {
    vka_fp_host("vk-import"); vka_importing = 1;
    if (!vka_init() || !lib_ready() || g_lib_empty) return -1;
    int typed = vka_pass_typed(TYPED_PASS);
    unsigned made = 0, failed = 0, skipped = 0, compute, total = pass_items(NULL, &compute, typed); int partial = 0;
    pass_item *items = malloc((total + 1) * sizeof *items);
    if (!items) return 1;
    pass_items(items, &compute, typed);
    const char *progress = getenv("DM_VK_IMPORT_PROGRESS");
    int accepted;
    uint64_t identity = vka_compute_cache_id(&accepted);
    vka_compute_update old;
    unsigned resume = compute_cursor_read(accepted ? progress : NULL, identity, total, compute, &skipped, &old), ordinal;
    int again = progress && mesh_lanes_old(progress, 0);
    if (again) compute_limit(compute, &resume, &skipped, &old);
    if (old.end && !compute_revisit(items, &old, &resume, &skipped, NULL)) { free(items); return -3; }
    ordinal = resume; made = resume - skipped;
    if (progress && !compute_cursor_save(progress, identity, resume, total, skipped, old)) { free(items); return -3; }
    if (again) mesh_lanes_old(progress, 1);   // (after the record: a pass that ends in between begins the forms again)
    vka_pso_logged_open();
    VLOGQ(pso, "import GPU preparation: starting at %u/%u verified compute pipelines", resume, total);
    int last = 0;
    while (made + failed + skipped < total) {
        int slots = vka_pso_prep_slots(limit(arg));
        if (!slots) { partial = 1; break; }
        if (slots != last) {
            VLOGQ(pso, "import GPU preparation: up to %d workers at %u/%u", slots, ordinal, total);
            last = slots;
        }
        import_job jobs[IMPORT_JOBS];
        int two = 0, count = 0, most = slots > 1 ? slots * IMPORT_PER_WORKER : 1;   // several a worker: one long compile no longer keeps the others waiting
        while (count < most && ordinal < total) {
            const pass_item *it = &items[ordinal];
            const dmsh_vk_entry *e = &g_lib.ent[it->entry];
            uint64_t key = it->form == FORM_CS ? e->key : e->key ^ (it->form == FORM_INT ? INT_KEY_XOR : vka_memu_tag(it->form));
            // Even on a cold cache, keep the large matrix kernels alone. On a
            // later run the driver also knows which other compiles took seconds.
            int heavy = vka_pso_prep_heavy(it->form == FORM_INT && !vka_pso_prep_heavy(key) ? e->key : key), alone = heavy > 1 || (e->flags & DMSH_VK_F_HMMA);
            if (alone && count) break;
            two |= heavy;
            ordinal++;
            import_job *job = &jobs[count++];
            *job = (import_job){0};
            if (it->form < 0) {
                vka_shader *sh[VKA_NSTAGE] = {0};
                sh[5] = vka_shader_make(&g_lib, e->key);
                job->cs = sh[5] && vka_layout_of(sh, 1, &job->layout) ? sh[5] : NULL;
                job->result = job->cs || cs_no_rays(&g_lib, e) ? 0 : -1;
                if (job->cs && (vka_pso_prep_skip(key) || vka_pso_prep_skip(e->key) || vka_pso_crash_skip(job->cs))) job->cs = NULL;
                uint64_t buf; if (job->cs && it->form == FORM_INT && !vka_shader_int_uses(job->cs, &job->umask, &buf)) job->cs = NULL;
                if (it->form == FORM_INT && !job->cs) job->result = 0;   // (a shader that cannot be made failed as itself)
                job->big = job->cs && cs_bytes(job->cs) >= IMPORT_BIG_BYTES;
            } else if (!vka_pso_prep_skip(key)) { job->mesh = e->key; job->form = it->form; }
            if (alone || ordinal % 100 == 0) break;
        }
        import_run(jobs, count, two && slots > 1 ? slots / 2 : slots);   // (a long one among them: two slots each)
        for (int j = 0; j < count; j++) {
            if (jobs[j].result > 0) made++;
            else if (jobs[j].result < 0 && !(jobs[j].cs && cs_no_rays(&g_lib, jobs[j].cs->e))) failed++;
            else if (vka_compute_repeated_skip(&old, ordinal - count + j)) made++;   // one more retained item was made
            else skipped++;
        }
        if (ordinal / 25 != (ordinal - count) / 25)
            VLOGQ(pso, "import GPU preparation: %u/%u compute pipelines, %u failed", ordinal, total, failed);
        if (progress && !failed && ordinal % 100 == 0 &&
                (!vka_pso_checkpoint() || !compute_cursor_save(progress, identity, ordinal, total, skipped, old))) { free(items); return -3; }
    }
    free(items);
    int saved = !made || vka_pso_checkpoint();
    if (progress && saved && !failed)
        saved = compute_cursor_save(progress, identity, made + skipped, total, skipped, old);
    VLOG("import GPU preparation: %u/%u compute pipelines made (%u of them for mesh and task shaders or tried again for whole-number textures), %u failed, %u unused by this renderer, resource limit %d, cache saved %d; graphics pipelines need recorded draw state",
         made, total, total - compute, failed, skipped, partial, saved);
    vka_compute_report_log();
    return failed ? -2 : !saved ? -3 : partial ? 1 : 0;
}
// For the boot hold's compute pass: return only the suffix the accepted cache has yet to cover, of the compute shaders alone (the mesh shaders' forms stay with the import).
unsigned vka_compute_pass_list(uint64_t **keys, unsigned *resume, unsigned *skipped, vka_compute_update *old) {
    const char *progress = getenv("DM_VK_IMPORT_PROGRESS");
    if (!progress || !*progress || !lib_ready() || g_lib_empty) return 0;
    int typed = vka_pass_typed(TYPED_ASK);
    unsigned n = 0, compute, total = pass_items(NULL, &compute, typed);
    int accepted; uint64_t identity = vka_compute_cache_id(&accepted);
    *resume = compute_cursor_read(accepted ? progress : NULL, identity, total, compute, skipped, old);
    if (old->end) {
        pass_item *items = malloc((total + 1) * sizeof *items);
        if (!items) return 0;
        pass_items(items, &compute, typed);
        if (compute_revisit(items, old, resume, skipped, &compute)) {
            // If the entire verified pass stays, mark it once so the next start need not read the same modules. No cursor advances.
            if (old->count == total && old->kept == total) compute_cursor_save(progress, identity, total, total, *skipped, *old);
            else if (*resume < compute && (*keys = malloc((compute - *resume) * sizeof **keys)))
                for (unsigned i = *resume; i < compute; i++) (*keys)[n++] = g_lib.ent[items[i].entry].key;
        }
        free(items);
        return n;
    }
    if (*resume >= compute || !(*keys = malloc((compute - *resume) * sizeof **keys))) return 0;
    unsigned ordinal = 0;
    for (unsigned i = 0; i < g_lib.h->entry_count; i++)
        if (g_lib.ent[i].stage == DMSH_VK_STAGE_CS && ++ordinal > *resume) (*keys)[n++] = g_lib.ent[i].key;
    return n;
}
int vka_compute_pass_done(unsigned done, unsigned skipped, vka_compute_update old) {
    const char *progress = getenv("DM_VK_IMPORT_PROGRESS"); int accepted;
    if (!progress) return 0;
    unsigned compute, total = pass_items(NULL, &compute, vka_pass_typed(TYPED_ASK));
    uint64_t identity = vka_compute_cache_id(&accepted);
    return accepted && compute_cursor_save(progress, identity, done, total, skipped, old);
}

// ---------- Programs ----------
// By serial (a new serial at every nvnProgramSetShaders; mtl_prog_release drops it): the program's stage keys resolved to shaders, each at the NVN stage its entry names
#include "vka_progtab.h"
void vka_prog_put(uint64_t serial, const vka_progsh *ps) { pthread_mutex_lock(&g_mu); pr_put(serial, ps); pthread_mutex_unlock(&g_mu); }
// Programs whose shaders the library may lack, from their creation until the next poll (layer_early): the request then goes out while the game loads, not at the first draw,
// which was left out for the seconds the layer takes. p is the game's own object: taken out here before it changes
enum { EARLY = 256 };
static struct { const prog_t *p; uint64_t serial; } g_early[EARLY]; static unsigned g_early_n; static pthread_mutex_t g_early_mu = PTHREAD_MUTEX_INITIALIZER;
void mtl_prog_release(prog_t *p) {
    if (!p || !p->serial) return;
    if (vka_later_lock(p->serial)) { vka_later_gone(p->serial); vka_later_unlock(); }
    pthread_mutex_lock(&g_early_mu);
    for (unsigned i = 0; i < g_early_n; i++) if (g_early[i].p == p) g_early[i--] = g_early[--g_early_n];
    pthread_mutex_unlock(&g_early_mu);
    pthread_mutex_lock(&g_mu); pr_drop(p->serial); pthread_mutex_unlock(&g_mu);
}
// Modules are made at the program's first draw (vka_prog_shaders). With DM_VK_PSO_LIBS_AHEAD the program's stage keys are queued for its two shader libraries
// (vka_pso.c la_main): the game's thread, inside nvnProgramSetShaders, so nothing is resolved here. A stage an NVN2 control section names compute, task or mesh (+0x56,
// as miss_stage reads it) is not queued: those pipelines have no such libraries here
static void early_note(const prog_t *p);
void mtl_prog_prefetch(const prog_t *p) {
    if (!p || !p->serial) return;
    early_note(p);
    if (!vka_pso_libs_ahead_on()) return;
    uint64_t key[6]; int n = 0;
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        uint32_t size; const uint8_t *c = nvn_prog_ctl(p, i, &size); uint8_t md[8];
        if (size == NVN2_CAPTURE_SIZE && c[0x56] >= 5 && c[0x56] <= 7) { vka_pso_libs_ahead(p->serial, NULL, 0); return; }
        if (!nvn_prog_key_ready(p, i, md)) { vka_pso_libs_ahead(p->serial, NULL, -1); return; }   // (its code not in a pool yet: the key comes at the first draw)
        key[n++] = vka_shlib_key(md);
    }
    if (n) vka_pso_libs_ahead(p->serial, key, n);
}

// nvnCommandBufferBindProgram with a compute, task or mesh stage, on the game's thread: the program's first bind queues its shaders (vka_csahead.inc). By its serial, in a
// table that may forget (two serials of one slot): asked again, a shader whose pipeline is there costs its thread a lookup
void mtl_prog_bound(const prog_t *p) {
    enum { SEEN = 1 << 14 }; static _Atomic uint64_t seen[SEEN];
    uint64_t s = p->serial; _Atomic uint64_t *e = &seen[s % SEEN]; uint8_t md[8];
    if (!s || atomic_load_explicit(e, memory_order_relaxed) == s) return;
    atomic_store_explicit(e, s, memory_order_relaxed);
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        uint32_t size; const uint8_t *c = nvn_prog_ctl(p, i, &size);
        if (c && size == NVN2_CAPTURE_SIZE && c[0x56] < 5) continue;   // (a vertex or pixel shader, as mtl_prog_prefetch reads it)
        if (nvn_prog_key_ready(p, i, md)) vka_pso_cs_ahead(vka_shlib_key(md));
    }
}

static int mem_read(uint64_t addr, void *out, size_t n) {
    if (vka_addr(addr, n, NULL, NULL, NULL)) { memcpy(out, (const void *)(uintptr_t)addr, n); return 1; }
    return !plat_mem_read(addr, out, n);
}
// Whether the program's stage with this shader key is a passthrough geometry shader: SPH word 0 type 4 (geometry) with bit 24 set, read as miss_stage reads it (an NVN2
// capture's code as is; Maxwell code after its 0x30-byte prefix and 0x12345678 magic). 1 yes, 0 no, -1 the stage or its header cannot be read (vka_tf_prepare)
int vka_shader_gs_passthrough(const prog_t *p, uint64_t key) {
    for (unsigned i = 0; p && i < p->nstage && i < 6; i++) {
        uint8_t k[8]; uint32_t size, ncode = 0, sw = 0;
        if (!prog_key(p, i, k) || vka_shlib_key(k) != key) continue;
        const uint8_t *c = nvn_prog_ctl(p, i, &size); uint64_t addr = p->sd[i].data;
        if (!c || !addr) return -1;
        if (size != NVN2_CAPTURE_SIZE) {
            if (size < 0x708 || addr > UINT64_MAX - 0x30) return -1;
            memcpy(&ncode, c + 0x704, sizeof ncode);
            if (ncode < 0x34 || !mem_read(addr, &sw, sizeof sw) || sw != 0x12345678u) return -1;
            addr += 0x30;
        }
        if (!mem_read(addr, &sw, sizeof sw)) return -1;
        return (sw >> 10 & 0xf) == 4 ? (int)(sw >> 24 & 1) : -1;
    }
    return -1;
}

// A shader the library lacks, noted once per key: one `[shaders-missing] <key><TAB><stage>` log line (the game's log carries it, so a log attached to an issue carries the list)
// and a row of $DM_TEMP/missing_shaders.tsv (rows key<TAB>stage, as shader_seen.tsv; kept across runs, each key once). The stage is read from the shader as shader_split.py
// does (nvn2_stage, sph_stage; "?" when the code cannot be read): NVN2 control +0x56 says compute / task / mesh, else the code's SPH type; Maxwell graphics has a 0x30-byte prefix, compute may be headerless.
// Nothing leaves the phone: the file is the player's to attach (android/SHADERS.md "Shaders the library lacks")
static const char *miss_stage(const prog_t *p, unsigned i) {
    uint32_t size, sw;
    const uint8_t *c = nvn_prog_ctl(p, i, &size);
    if (!c) return "?";
    if (size == NVN2_CAPTURE_SIZE) {
        static const char *by[8] = {NULL, NULL, NULL, NULL, NULL, "compute", "task", "mesh"};
        uint8_t b = c[0x56];
        if (b < 8 && by[b]) return by[b];
    }
    uint64_t addr = p->sd[i].data;
    uint32_t ncode = 0;
    if (size != NVN2_CAPTURE_SIZE) {
        memcpy(&ncode, c + 0x704, sizeof ncode);
        if (ncode < sizeof sw) return "?";
    }
    if (!addr || !mem_read(addr, &sw, sizeof sw)) return "?";
    if (size != NVN2_CAPTURE_SIZE) {
        if (sw == 0x12345679u) return "compute";
        if (sw != 0x12345678u) {
            uint32_t group[3]; memcpy(group, c + 0x748, sizeof group);
            return group[0] && group[1] && group[2] ? "compute" : "?";
        }
        if (ncode < 0x34 || !mem_read(addr + 0x30, &sw, sizeof sw)) return "?";
    }
    unsigned ty = sw >> 10 & 0xf;
    if (ty == 0 && (sw & 0x1f) == 1) return "vertex";
    static const char *g[6] = {NULL, "vertex", "hull", "domain", "geometry", "pixel"};
    return ty < 6 && g[ty] ? g[ty] : "?";
}
#define MISS_CAP 16384   // keys noted per run (open addressing, power of two, twice the keys)
static uint64_t g_miss[2 * MISS_CAP]; static unsigned g_miss_n; static int g_miss_init; static char g_miss_path[1024];
static unsigned miss_slot(uint64_t k) { return (unsigned)((k * 0x9E3779B97F4A7C15ull) >> 40) & (2 * MISS_CAP - 1); }
static int miss_add(uint64_t k) {   // 1 = new
    unsigned i = miss_slot(k); while (g_miss[i]) { if (g_miss[i] == k) return 0; i = (i + 1) & (2 * MISS_CAP - 1); }
    if (g_miss_n >= MISS_CAP) return 0;
    g_miss[i] = k; g_miss_n++; return 1;
}
static int miss_note(const prog_t *p, unsigned i, uint64_t key) {   // 1 = a key not noted before
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (!key) return 0;   // (0 is the empty slot)
    int isnew;
    pthread_mutex_lock(&mu);
    if (!g_miss_init) {   // the file's rows from earlier runs count as noted (no second row), and are not logged again
        g_miss_init = 1; const char *t = getenv("DM_TEMP");
        if (t && *t) { snprintf(g_miss_path, sizeof g_miss_path, "%s/missing_shaders.tsv", t);
            FILE *f = fopen(g_miss_path, "r"); char ln[128];
            while (f && fgets(ln, sizeof ln, f)) { if (ln[0] == '#' || strlen(ln) < 16) continue; char *e; uint64_t k = strtoull(ln, &e, 16); if (e == ln + 16 && k) miss_add(k); }
            if (f) fclose(f); }
    }
    if ((isnew = miss_add(key))) {
        const char *st = miss_stage(p, i);
        LOG("[shaders-missing] %016llx\t%s", (unsigned long long)key, st);
        if (g_miss_path[0]) {
            int fresh = access(g_miss_path, F_OK); FILE *f = fopen(g_miss_path, "a");
            if (f) { if (fresh) fputs("# Shaders this game asked for that its shader library lacks (rows key<TAB>stage, as shader_seen.tsv). Attach this file to an issue: it is only ever sent by you.\n", f);
                     fprintf(f, "%016llx\t%s\n", (unsigned long long)key, st); fclose(f); }
        }
    }
    pthread_mutex_unlock(&mu);
    return isnew;
}

// ---- The run-time layer (android/SHADERS.md "Shaders the library lacks"): a second, small library of the shaders the game asked for and the prepared one lacks, made while
// the game runs by the app's packer (dm/gfx/tools/shader_layer.py) in $DM_TEMP/shader_layer/. Requests: for a program with a shader the library lacks, each stage's control section
// (nvn_prog_ctl) and code as req/<key>.ctl and .code (.ctl last: it says the pair is whole), and the program's (vertex or mesh, pixel) pairs as req/pairs.tsv. The layer is
// lib/v-<DMSH_VK_CHAIN>/dmsh_vk.lib, polled once a second (vka_layer_poll, from the present path). A new layer is a new mapping; the one it replaces is unmapped as soon as
// no lookup holds it (g_ly, vka_layerreq.h), which frees the disk space of the file the packer replaced: a shader made from a layer keeps a copy of its entry (layer_make,
// vka_shlib_extract) and is found again by key and entry hash, so a rebuilt layer whose entry is unchanged gives the same shader, modules and pipelines. DM_VK_LAYER=0:
// neither requests nor layer; the draws of a missing shader stay skipped. The prepared library is never changed, and an entry it has wins over the layer's.
// DM_VK_LAYER_DROP=<n> (a test): the prepared library is taken to lack the keys whose value mod 1000 is below n, so the layer's whole path runs on a game that lacks nothing
static const dmsh_vk_entry *main_visible(uint64_t key, const dmsh_vk_entry *en) {
    static int drop = -1; if (drop < 0) { const char *e = getenv("DM_VK_LAYER_DROP"); drop = e ? atoi(e) : 0; }
    return en && drop > 0 && (int)(key % 1000) < drop ? NULL : en;
}
static const dmsh_vk_entry *main_find(uint64_t key) {
    return main_visible(key, vka_shlib_find(&g_lib, key));
}

// A split with several structured NVN2 compute layouts for one key has no base entry.
// Only hash on a miss or an incompatible legacy workgroup. Match shader_split.compute_key.
// Bindings, live requests and captures all need the same identity, even without a prepared library.
static int local_match(const dmsh_vk_entry *e, const uint32_t dims[4]) {
    return e && e->stage == DMSH_VK_STAGE_CS && e->local[0] == dims[0] && e->local[1] == dims[1] && e->local[2] == dims[2];
}
static const dmsh_vk_entry *program_entry(const prog_t *p, unsigned i, uint8_t md[8], const vka_shlib *layer) {
    uint64_t base = vka_shlib_key(md);
    const dmsh_vk_entry *en = vka_shlib_find(&g_lib, base);
    if (en && en->stage != DMSH_VK_STAGE_CS) return en;
    uint32_t size;
    const uint8_t *ctl = nvn_prog_ctl(p, i, &size);
    if (!ctl || size != NVN2_CAPTURE_SIZE || ctl[0x56] != 5) return en;
    uint32_t dims[4];
    memcpy(dims, ctl + 0x58, sizeof dims);   // little-endian Android
    if (local_match(en, dims) || !dims[0] || !dims[1] || !dims[2] || dims[3] > UINT32_MAX - 15u) return en;
    dims[3] = (dims[3] + 15u) & ~15u;
    uint8_t buf[41] = "NVN2-CS1", digest[32];
    memcpy(buf + 8, md, 8);
    memcpy(buf + 16, dims, sizeof dims);
    memcpy(buf + 32, ctl + 0xa9, 2);
    memcpy(buf + 34, ctl + 0xb1, 5);
    memcpy(buf + 39, ctl + 0xba, 2);
    plat_sha256(buf, sizeof buf, digest);
    uint64_t key = vka_shlib_key(digest);
    en = g_lib_empty ? NULL : vka_shlib_find(&g_lib, key);
    if (en && !local_match(en, dims)) return NULL;
    if (!en && layer && !vka_shlib_find(layer, key) && local_match(vka_shlib_find(layer, base), dims)) return NULL;
    memcpy(md, digest, 8);
    return en;
}

int vka_capture_shader_key(const prog_t *p, unsigned i, uint8_t md[8]) {
    if (!prog_key(p, i, md)) return 0;
    if (lib_ready()) {
        vka_lyh *h = vka_ly_get(&g_ly);
        program_entry(p, i, md, h ? h->obj : NULL);
        vka_ly_put(&g_ly, h);
    }
    return 1;
}

// DM_VK_LAYER_DIR=<folder> (restart): the layer's folder instead of $DM_TEMP/shader_layer (the launcher may keep it in the pack, past the game's temp files being cleared)
static const char *layer_root(void) {
    static char root[1024]; static int init;
    if (!init) { init = 1; vka_layer_root_of(root, sizeof root, getenv("DM_VK_LAYER_DIR"), getenv("DM_TEMP"), VKA_ENV("DM_VK_LAYER", 1) != 0); }
    return root[0] ? root : NULL;
}
unsigned vka_layer_gen(void) { return atomic_load(&g_layer_gen); }
int vka_layer_on(void) { return layer_root() != NULL; }   // the run-time layer can supply missing shaders (the skipped-work notice counts them only when it cannot: vka_draw.c SKIP_COUNT)
// The requests (vka_layerreq.h): each key once a run (g_req) and each (vertex, pixel) pair once (g_pairs), the stages' control sections and code copied here and written
// by the writer thread, so the program's first draw (the submit thread) does no file work. A key or pair is marked when its request is queued and unmarked when the writer
// could not write it (req_unwritten: the disk full, the folder removed by Storage while the game runs); a request the queue refuses (full: 256 requests or 64 MB waiting)
// leaves its keys and pairs unmarked. Either way the programs that lack a shader are resolved again (req_retry: at the next poll once the queue has room after a refusal;
// after a write failure 1 s later, the wait doubling up to 64 s while writes keep failing), so they ask again. g_req holds VKA_KEYSET_CAP keys: past that a key is not
// marked, and a stage whose request file is there already is not copied again (one stat)
static vka_keyset g_req; static vka_pairset g_pairs; static pthread_mutex_t g_req_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_req_refused, g_req_failed; static time_t g_req_retry_at; static int g_req_wait = 1; static unsigned long long g_req_written;
static void req_unwritten(void *ctx, int pair, uint64_t a, uint64_t b, int err) {
    (void)ctx;
    pthread_mutex_lock(&g_req_mu);
    if (pair) vka_pairset_del(&g_pairs, vka_lreq_edge_id(a, b, pair == 2));
    else vka_keyset_del(&g_req, a);
    pthread_mutex_unlock(&g_req_mu);
    atomic_store(&g_req_failed, 1);
    static _Atomic unsigned n; unsigned k = atomic_fetch_add(&n, 1);
    if (k < 16) {
        if (pair) VRED("shader layer request pair %016llx %016llx not written: %s (asked again later)", (unsigned long long)a, (unsigned long long)b, strerror(err));
        else VRED("shader layer request %016llx not written: %s (asked again later)", (unsigned long long)a, strerror(err));
    } else if (k == 16) VRED("shader layer requests: more not written, not logged");
}
static vka_lrq g_lrq = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER, .max_n = 256, .max_bytes = 64u << 20, .unwritten = req_unwritten};
// g_req_mu held. A stage can belong to either of the programs bound for a draw.
static void layer_stage(vka_lreq *r, const char *root, const vka_shlib *LY, const prog_t *p, unsigned i, uint64_t key, const uint8_t *ctl, uint32_t size) {
    uint32_t nctl, ncode;
    if ((LY && vka_shlib_find(LY, key)) || vka_keyset_has(&g_req, key)) return;
    if (g_req.n >= VKA_KEYSET_CAP) {   // (not marked any more: the request file says it was asked for)
        VRED_ONCE("shader layer: %u shaders asked for this run, more than the key set holds; a request on disk is not copied again (one stat a stage)", g_req.n);
        char f[1200]; snprintf(f, sizeof f, "%s/req/%016llx.ctl", root, (unsigned long long)key);
        if (!access(f, F_OK)) return;
    }
    nvn_ctl_lens(ctl, &nctl, &ncode);
    if (!p->sd[i].data || !ncode || ncode >= (1u << 24)) return;
    void *code = malloc(ncode);
    if (!code || !mem_read(p->sd[i].data, code, ncode) || !vka_lreq_add(r, key, ctl, size, code, ncode))
        atomic_store(&g_req_failed, 1);
    free(code);
}
// Hand a request to the writer and release g_req_mu.
static void layer_submit(const char *root, vka_lreq *r) {
    uint64_t ks[VKA_LREQ_STAGES], ids[VKA_LREQ_STAGES * VKA_LREQ_STAGES];
    unsigned nk = r->ns, np = 0;
    for (unsigned i = 0; i < nk; i++) ks[i] = r->st[i].key;
    // Reserve before transferring ownership. If the index cannot grow, keep the stage requests and retry the pair later.
    for (unsigned i = 0; i < r->np; i++) {
        uint64_t v = r->pr[i].vs, f = r->pr[i].ps;
        if (!r->link && vka_pairset_has(&g_pairs, vka_lreq_edge_id(v, f, 1))) continue;
        ids[np] = vka_lreq_edge_id(v, f, r->link);
        int added = vka_pairset_add(&g_pairs, ids[np]);
        if (added < 0) atomic_store(&g_req_failed, 1);
        if (added > 0) r->pr[np++] = r->pr[i];
    }
    r->bytes -= (r->np - np) * (r->link ? 39u : 34u);
    r->np = np;
    if ((nk || np) && vka_lrq_push(&g_lrq, root, r)) {
        for (unsigned i = 0; i < nk; i++) vka_keyset_add(&g_req, ks[i]);
        r = NULL;
    } else if (nk || np) {
        for (unsigned i = 0; i < np; i++) vka_pairset_del(&g_pairs, ids[i]);
        atomic_store(&g_req_refused, 1);
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("shader layer: the request queue is full; the program's %u shaders and %u pairs are asked for again once it has room", nk, np);
    }
    pthread_mutex_unlock(&g_req_mu);
    vka_lreq_free(r);
}
// A program that lacks a shader or takes one from the layer (LY: held by the caller, or NULL): each of its stages the layer lacks (not asked for this run yet), and its pairs
static void layer_request(const prog_t *p, const vka_shlib *LY, const uint64_t kk[6], unsigned valid) {
    const char *root = layer_root(); if (!root) return;
    vka_lreq *r = calloc(1, sizeof *r); if (!r) { atomic_store(&g_req_failed, 1); return; }
    const char *st[6] = {0};
    pthread_mutex_lock(&g_req_mu);
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        if (!(valid & (1u << i))) continue;
        uint32_t size;
        const uint8_t *ctl = nvn_prog_ctl(p, i, &size);
        if (!ctl) continue;
        st[i] = miss_stage(p, i);
        layer_stage(r, root, LY, p, i, kk[i], ctl, size);
    }
    for (unsigned a = 0; a < 6; a++) for (unsigned b = 0; b < 6; b++)   // (pairs already recorded this run: not again)
        if (kk[a] && kk[b] && vka_lreq_pairs(st[a], st[b])) vka_lreq_pair(r, kk[a], kk[b]);
    layer_submit(root, r);
}
// What the picture lacks now. A program asks once a run, at its first draw, and the builder takes the newest request first: the passes every frame needs asked first and
// were built last (Mario Kart World without a library, 2026-12-22: 441 of the first 580 waiting after 150 s and the picture black; it came when the oldest 200 were moved to
// the front). So every WANT_EVERY_S one frame's missing programs give their requests the time again in the order they are drawn: the frame's last passes, which make the
// whole picture, are then the newest, its objects follow, and what only an earlier scene drew comes after them. Submit thread (vka_draw.c resolve)
#define WANT_EVERY_S 4
static _Atomic int g_want_due;
void vka_layer_want(const prog_t *p) {
    static uint64_t frame = ~0ull; static vka_keyset seen;
    uint64_t f = vka_frame();
    if (f != frame) {   // (a whole frame: the one after this)
        if (atomic_load_explicit(&g_want_due, memory_order_relaxed)) { atomic_store(&g_want_due, 0); frame = f + 1; memset(&seen, 0, sizeof seen); }
        return;
    }
    if (vka_keyset_add(&seen, p->serial) != 1) return;
    vka_lyh *h = vka_ly_get(&g_ly); const vka_shlib *LY = h ? h->obj : NULL;
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        uint8_t md[8]; if (!prog_key(p, i, md)) continue;
        const dmsh_vk_entry *en = program_entry(p, i, md, LY); uint64_t key = vka_shlib_key(md);
        if (!main_visible(key, en) && !(LY && vka_shlib_find(LY, key))) vka_lrq_want(&g_lrq, key);
    }
    vka_ly_put(&g_ly, h);
}
// Binding a vertex and pixel shader from different programs creates a pair neither program declared.
// Use the resolved keys to select just those stages. The control lookup needs the original program.
static void layer_request_pair(const char *root, const vka_shlib *LY, const prog_t *vs, const prog_t *ps, uint64_t v, uint64_t f, int link) {
    const prog_t *prog[2] = {vs, ps};
    uint64_t key[2] = {v, f};
    pthread_mutex_lock(&g_req_mu);
    int pair = !vka_pairset_has(&g_pairs, vka_lreq_edge_id(v, f, 1)) && (link || !vka_pairset_has(&g_pairs, vka_lreq_pair_id(v, f)));
    if (link) LY = NULL;   // a repair needs both stages, even after startup discarded a previously covered request
    vka_lreq *r = NULL;
    for (unsigned st = 0; st < 2; st++) {
        if (vka_keyset_has(&g_req, key[st]) || (LY && vka_shlib_find(LY, key[st]))) continue;
        const prog_t *p = prog[st];
        for (unsigned i = 0; i < p->nstage && i < 6; i++) {
            uint8_t md[8]; uint32_t size;
            if (!prog_key(p, i, md) || vka_shlib_key(md) != key[st]) continue;
            const uint8_t *ctl = nvn_prog_ctl(p, i, &size);
            if (!r) r = calloc(1, sizeof *r);
            if (r && ctl) layer_stage(r, root, LY, p, i, key[st], ctl, size);
            else atomic_store(&g_req_failed, 1);
            break;
        }
    }
    if (pair && !r) r = calloc(1, sizeof *r);
    if (!r) { pthread_mutex_unlock(&g_req_mu); if (pair) atomic_store(&g_req_failed, 1); return; }
    r->link = link;
    if (pair) vka_lreq_pair(r, v, f);
    layer_submit(root, r);
}
// A refresh can narrow a vertex interface, or resolve a mesh-only pixel shader.
// The layer keeps its previous modules by entry hash. Only look for a working
// alternative on an incompatible draw, within the probe chain for the same key.
static int layer_covers(vka_shader *s, unsigned stage, uint32_t inputs) {
    if (stage == DMSH_VK_STAGE_FS) return !(s->e->flags & DMSH_VK_F_MESH_PRIM);
    return s->varyings != ~0u && !(inputs & ~s->varyings);
}
static vka_shader *layer_alternate(uint64_t key, unsigned stage, uint32_t inputs) {
    vka_shader *alt = NULL;
    pthread_mutex_lock(&g_mu);
    if (g_shcap) for (size_t i = hslot(key, g_shcap); g_sh[i].sh; i = (i + 1) & (g_shcap - 1)) {
        if (g_sh[i].key != key || g_sh[i].lib != &g_ly_tag) continue;
        vka_shader *s = g_sh[i].sh;
        if (!s->bad && s->e->stage == stage && layer_covers(s, stage, inputs)) { alt = s; break; }
    }
    pthread_mutex_unlock(&g_mu);
    if (alt) return alt;
    const dmsh_vk_entry *e = main_find(key);
    if (!e || e->stage != stage || (stage == DMSH_VK_STAGE_FS && (e->flags & DMSH_VK_F_MESH_PRIM))) return NULL;
    alt = vka_shader_make(&g_lib, key);
    return alt && layer_covers(alt, stage, inputs) ? alt : NULL;
}
// Submit thread, like the draw program cache. Resolved shaders have their own entries, independent of mapping lifetime.
// A main vertex shader can need padding for a layer pixel shader. A mesh-only pixel shader needs a vertex variant.
void vka_layer_pair(const prog_t *vs, const prog_t *ps, vka_shader **sh) {
    int direct = !sh[2] && !sh[4];   // GS and tessellation evaluation supply their own outputs
    int link = (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) || (direct && (sh[1]->varyings & ~sh[0]->varyings));
    if (!link && sh[0]->lib == &g_lib && sh[1]->lib == &g_lib && g_kept != VKA_KEPT_SAMPLED) return;
    const char *root = layer_root();
    if (!root) return;
    typedef struct { vka_shader *v, *p, *out[2]; unsigned gen; int direct; } binding;
    static binding pairs[256];
    uint64_t v = sh[0]->key, f = sh[1]->key;
    binding *b = &pairs[(v ^ f ^ (v >> 16) ^ (direct << 7)) & 255];
    unsigned gen = vka_layer_gen();
    if (b->v != sh[0] || b->p != sh[1] || b->gen != gen || b->direct != direct) {
        vka_lyh *h = vka_ly_get(&g_ly);
        const vka_shlib *ly = h ? h->obj : NULL;
        layer_request_pair(root, ly, vs, ps, v, f, link);
        *b = (binding){sh[0], sh[1], {sh[0], sh[1]}, gen, direct};
        for (int i = 0; ly && i < 2; i++) {
            const dmsh_vk_entry *e = vka_shlib_find(ly, sh[i]->key);
            if (!e || e->stage != sh[i]->e->stage || (i == 1 && (e->flags & DMSH_VK_F_MESH_PRIM))) continue;
            if (vka_shlib_entry_hash(ly, e) != sh[i]->chash) {
                vka_shader *candidate = layer_make(ly, sh[i]->key);
                if (candidate) b->out[i] = candidate;
            }
        }
        if (b->out[1]->e->flags & DMSH_VK_F_MESH_PRIM) {
            vka_shader *pixel = layer_alternate(f, DMSH_VK_STAGE_FS, 0);
            if (pixel) b->out[1] = pixel;
        }
        // Try the ordinary pixel with an earlier vertex before discarding it.
        // Program resolution itself may already have selected the narrower vertex.
        if (direct && (b->out[1]->varyings & ~b->out[0]->varyings)) {
            vka_shader *vertex = b->out[0], *pixel = b->out[1];
            b->out[0] = sh[0]; b->out[1] = sh[1];
            for (int i = 0; i < 2; i++) {
                vka_shader *p = i ? sh[1] : pixel;
                if ((i && p == pixel) || (p->e->flags & DMSH_VK_F_MESH_PRIM)) continue;
                vka_shader *a = vertex;
                if (p->varyings & ~a->varyings) a = sh[0];
                if (p->varyings & ~a->varyings) a = layer_alternate(v, DMSH_VK_STAGE_VS, p->varyings);
                if (a) { b->out[0] = a; b->out[1] = p; break; }
            }
        }
        vka_ly_put(&g_ly, h);
    }
    sh[0] = b->out[0]; sh[1] = b->out[1];
}
// Both program caches check their generation lazily. The present path never scans programs or reads shader bytes.
// A failed request must be submitted again even if the next mapping has the same entries. g_mu held.
static unsigned g_layer_retry;
static void layer_stale(int retry) {
    unsigned next = atomic_load(&g_layer_gen) + 1;
    if (!next) next = 1;
    if (retry || next == 1) g_layer_retry = next;
    atomic_store(&g_layer_gen, next);
}
// The packer publishes by rename. Even the same number of bytes in the same second may contain different keys.
// Remember the last attempt. A transient error retries after 1, 2, ... 64 polls. A replacement never waits.
static struct stat g_layer_seen;
static unsigned g_layer_wait, g_layer_skip;
static int layer_same(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size && a->st_mtime == b->st_mtime;
}
// A layer file that changed, mapped as a new layer; the programs whose draws were skipped for a missing shader are resolved again. g_mu held (or lib_load's first call).
// A layer built for other translator answers than the main library's (its subgroup size: sg_plan ran for the main one's), or for storage buffers this device cannot bind, is refused
static void layer_map(const char *root) {
    if (!root || g_lib_state <= 0) return;
    char path[1200]; struct stat sb;
    snprintf(path, sizeof path, "%s/lib/" DMSH_VK_DIR_PREFIX "%s/" DMSH_VK_LIB_FILE, root, DMSH_VK_CHAIN);
    if (stat(path, &sb)) return;
    if (layer_same(&sb, &g_layer_seen)) {
        if (!g_layer_wait) return;
        if (g_layer_skip) { g_layer_skip--; return; }
    } else {
        g_layer_seen = sb;
        g_layer_wait = g_layer_skip = 0;
    }
    vka_shlib *n = calloc(1, sizeof *n); char err[256];
    int status = n ? vka_shlib_open_file(n, path, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err, &g_layer_seen) : 0;
    if (status == 1) {
        unsigned lsg = n->h->subgroup_size ? n->h->subgroup_size : 32, msg = g_lib.h->subgroup_size ? g_lib.h->subgroup_size : 32, lsa = n->h->ssbo_align;
        if (lsg != msg || (lsa && (lsa % V.sb_align))) {
            VRED("shader layer %s not used: built for %u-lane subgroups and storage buffers at %u, the shader library for %u-lane subgroups, the device's storage buffers at %llu",
                 path, lsg, lsa ? lsa : 1, msg, (unsigned long long)V.sb_align);
            vka_shlib_close(n); free(n); g_layer_wait = 0; return;
        }
        unsigned cnt = n->h->entry_count;
        if (!vka_ly_set(&g_ly, n)) {
            vka_shlib_close(n); free(n); n = NULL;
        } else {
            g_layer_wait = 0;
            g_layer_n = cnt;
            layer_stale(0);
            pthread_mutex_lock(&g_ly.mu); unsigned live = g_ly.live; unsigned long long dropped = g_ly.dropped; pthread_mutex_unlock(&g_ly.mu);
            VLOGQ(shader, "shader layer %s: %u shaders (the draws and dispatches that lacked a shader are resolved again; %u layer mapping%s, %llu replaced ones unmapped)", path, g_layer_n,
                 live, live == 1 ? "" : "s", dropped);
            return;
        }
    } else if (status < 0) {
        VRED("shader layer %s not used: %s", path, err);
        free(n); g_layer_wait = 0; return;
    }
    if (!g_layer_wait) VRED("shader layer %s not used: %s", path, n ? err : "out of memory");
    free(n);
    if (g_layer_wait < 64) g_layer_wait = g_layer_wait ? 2 * g_layer_wait : 1;
    g_layer_skip = g_layer_wait - 1;
}
// Requests the queue refused or the writer could not write are asked for again (see g_req). g_mu held
static void req_retry(time_t now) {
    unsigned long long w = vka_lrq_written(&g_lrq);
    if (w != g_req_written) { g_req_written = w; g_req_wait = 1; }   // (writes go through again: no more waiting)
    int want = 0;
    if (atomic_load(&g_req_refused) && vka_lrq_room(&g_lrq)) { atomic_store(&g_req_refused, 0); want = 1; }
    if (atomic_load(&g_req_failed)) {
        if (!g_req_retry_at) g_req_retry_at = now + g_req_wait;
        else if (now >= g_req_retry_at) { atomic_store(&g_req_failed, 0); g_req_retry_at = 0; want = 1; if (g_req_wait < 64) g_req_wait *= 2; }
    }
    if (want) layer_stale(1);
}
static void layer_early(void);
// Once a second (the present path)
void vka_layer_poll(void) {
    const char *root = layer_root(); if (!root) return;
    time_t now = time(NULL); if (now == g_layer_polled) return;
    pthread_mutex_lock(&g_mu);
    g_layer_polled = now;
    static time_t want_at; if (now - want_at >= WANT_EVERY_S) { want_at = now; atomic_store(&g_want_due, 1); }
    layer_map(root);
    if (g_lib_state > 0) req_retry(now);
    int ready = g_lib_state > 0;
    pthread_mutex_unlock(&g_mu);
    if (ready) layer_early();
}
// The game's thread, a new program: noted when the library lacks a shader of it, or is not loaded yet
static void early_note(const prog_t *p) {
    if (!layer_root()) return;
    pthread_mutex_lock(&g_mu); int state = g_lib_state; pthread_mutex_unlock(&g_mu);
    if (state < 0 || (state > 0 && g_lib_empty)) return;   // (no library at all: thousands lack; what is drawn is asked for first, as before)
    int lacks = !state;
    for (unsigned i = 0; i < p->nstage && i < 6 && !lacks; i++) { uint8_t md[8]; lacks = nvn_prog_key_ready(p, i, md) && !main_find(vka_shlib_key(md)); }
    if (!lacks) return;
    pthread_mutex_lock(&g_early_mu);
    if (g_early_n < EARLY) { g_early[g_early_n].p = p; g_early[g_early_n++].serial = p->serial; }   // (past that: asked for at the first draw)
    pthread_mutex_unlock(&g_early_mu);
}
// The noted programs' requests, at most EARLY programs a run: a pack made from a chosen set of shaders lacks many that are never drawn
static void layer_early(void) {
    static unsigned asked;
    pthread_mutex_lock(&g_early_mu);   // (held over the reads: mtl_prog_release waits for it before the program changes)
    if (g_early_n && !g_lib_empty) {
        vka_lyh *h = vka_ly_get(&g_ly); const vka_shlib *LY = h ? h->obj : NULL;
        for (unsigned e = 0; e < g_early_n && asked < EARLY; e++) {
            const prog_t *p = g_early[e].p; uint64_t serial = 0, keys[6] = {0}; unsigned valid = 0, lacks = 0;
            if (plat_mem_read((uint64_t)(uintptr_t)&p->serial, &serial, sizeof serial) || serial != g_early[e].serial) continue;   // (its memory reused without a finalize)
            for (unsigned i = 0; i < p->nstage && i < 6; i++) {
                uint8_t md[8]; if (!nvn_prog_key_ready(p, i, md)) continue;
                const dmsh_vk_entry *en = program_entry(p, i, md, LY); keys[i] = vka_shlib_key(md); valid |= 1u << i;
                lacks |= !main_visible(keys[i], en) && !(LY && vka_shlib_find(LY, keys[i]));
            }
            if (lacks) { layer_request(p, LY, keys, valid); asked++; }
        }
        vka_ly_put(&g_ly, h);
    }
    g_early_n = 0;
    pthread_mutex_unlock(&g_early_mu);
}
// A missing compute shader skips its dispatches, whose results later work may read (a wrong picture until the layer has it, never a wait: vka_dispatch returns at once).
// A line for each of the first 32 keys a run, then one at every 1,000th
static void miss_compute(const prog_t *p, unsigned i, uint64_t key) {
    static vka_keyset seen; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static unsigned nkeys;
    pthread_mutex_lock(&mu); int fresh = vka_keyset_add(&seen, key) == 1; pthread_mutex_unlock(&mu);
    if (!fresh || strcmp(miss_stage(p, i), "compute")) return;
    pthread_mutex_lock(&mu); unsigned k = ++nkeys; pthread_mutex_unlock(&mu);
    if (k > 32) { if (k % 1000 == 0) VRED("compute shaders missing: %u this run (their dispatches skipped; the first 32 logged by key)", k); return; }
    if (layer_root()) VRED("compute shader %016llx missing: its dispatch is skipped until the shader layer has it%s", (unsigned long long)key, k == 32 ? " (the last one logged by key)" : "");
    else VRED("compute shader %016llx missing: its dispatch is skipped (no shader layer: DM_VK_LAYER=0, or neither DM_VK_LAYER_DIR nor DM_TEMP)%s", (unsigned long long)key, k == 32 ? " (the last one logged by key)" : "");
}
// A new pairing can change vertex padding or the pixel interface under an existing key. Entry hashes
// are cached once per mapping. Keep unchanged programs and pipelines without reading program memory again.
static int layer_matches(const vka_shlib *ly, const vka_progsh *ps) {
    for (unsigned i = 0; i < VKA_NSTAGE; i++) {
        const vka_shader *sh = ps->sh[i];
        if (!sh) continue;
        const dmsh_vk_entry *e = ly ? vka_shlib_find(ly, sh->key) : NULL;
        if (e ? vka_shlib_entry_hash(ly, e) != sh->chash : sh->lib != &g_lib) return 0;
    }
    return 1;
}
static void program_cache(uint64_t serial, vka_progsh *ps) {
    // A layer replacement can race the lookup. The caller can finish with its owned shaders.
    pthread_mutex_lock(&g_mu);
    if (!ps->layer_gen || ps->layer_gen == vka_layer_gen()) pr_put(serial, ps);
    pthread_mutex_unlock(&g_mu);
}
int vka_prog_shaders(const prog_t *p, vka_progsh *out) {
    if (!p || !p->serial) { memset(out, 0, sizeof *out); return 0; }
    pthread_mutex_lock(&g_mu);
    prent *e = pr_find(p->serial);
    unsigned gen = vka_layer_gen();
    if (e) {
        *out = e->ps;
        if (!out->layer_gen || out->layer_gen == gen) { pthread_mutex_unlock(&g_mu); return 1; }
    }
    int recheck = e && !out->bad && out->layer_gen >= g_layer_retry;
    pthread_mutex_unlock(&g_mu);
    if (recheck) {
        vka_lyh *h = vka_ly_get(&g_ly);
        int same = layer_matches(h ? h->obj : NULL, out);
        vka_ly_put(&g_ly, h);
        if (same) { out->layer_gen = gen; program_cache(p->serial, out); return 1; }
    }
    memset(out, 0, sizeof *out);
    int ok = lib_ready();
    if (!ok) return 0;
    // A program with a shader the prepared library lacks takes its other stages from the layer too, where the layer has them: the layer built the program's vertex shader padded for
    // the program's pixel shader (the requests carry the pairs), which the prepared library's own vertex shader is not. The layer is held (g_ly) while it is looked up in
    // A sampled keep or a verified scan fallback (g_kept): every program asks the layer for its stages and for the ones the layer lacks, so the launcher's verify step translates the shaders played, in the
    // background, and compares them with the kept entries; a differing one is then the layer's. Once for a program (cached below), not per draw
    // The layer's entry is taken only where it is another shader that matters (vka_kept_layer_wins): the same bytes, or a known transition's benign difference, stay
    // the kept library's shader, whose pipelines prewarm has made. Before 2026-11-21 the layer's entry always won, and every pipeline of a played shader was made again
    // on the frame path at the start
    // A library kept through a known transition is played as this version's: no stage is asked of the layer (the launcher does not verify it either, ShaderLibs.keptVerifies)
    vka_lyh *LH = vka_ly_get(&g_ly); const vka_shlib *LY = LH ? LH->obj : NULL; int ly = g_kept == VKA_KEPT_SAMPLED && (LY || layer_root()) ? 1 : 0, missing = 0, lacks = 0;
    uint64_t keys[6] = {0}; const dmsh_vk_entry *prepared[6]; unsigned valid = 0;
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        uint8_t md[8];
        if (!prog_key(p, i, md)) continue;
        const dmsh_vk_entry *entry = program_entry(p, i, md, LY);
        keys[i] = vka_shlib_key(md);
        valid |= 1u << i;
        prepared[i] = main_visible(keys[i], entry);
        if (!prepared[i]) ly = lacks = 1;
    }
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        if (!(valid & (1u << i))) continue;
        uint64_t key = keys[i];
        const dmsh_vk_entry *en = ly && LY ? vka_shlib_find(LY, key) : NULL; const vka_shlib *L = LY;
        if (en && !lacks) {
            const dmsh_vk_entry *mk = prepared[i];
            int same = mk && vka_shlib_entry_hash(LY, en) == vka_shlib_entry_hash(&g_lib, mk);
            if (!vka_kept_layer_wins(g_kept, 0, mk != NULL, same)) en = NULL;
            else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOGQ(shader, "shader %016llx: the layer's entry differs from the kept library's and takes its place (its pipelines are made anew)", (unsigned long long)key); }
        }
        if (!en) { en = prepared[i]; L = &g_lib; }
        if (!en) {
            out->bad |= VKA_BAD_MISSING; missing = 1;
            miss_note(p, i, key);
            miss_compute(p, i, key);
            static _Atomic int n;
            if (atomic_fetch_add(&n, 1) < 32)
                VRED("shader %016llx (program stage %u) is not in the shader library", (unsigned long long)key, i);
            static const char *shd; static int shd_init;
            if (!shd_init) { shd = getenv("DM_NVN_SHDUMP"); shd_init = 1; if (shd && *shd) mkdir(shd, 0777); }
            if (shd && p->sd[i].control) {
                char path[1024]; FILE *f; uint32_t ncode = 0, nctl = 0;
                nvn_ctl_lens(p->sd[i].control, &nctl, &ncode);
                if (nctl == 0x48) nctl = NVN2_CAPTURE_SIZE;
                snprintf(path, sizeof path, "%s/%016llx.ctl", shd, (unsigned long long)key);
                if ((f = fopen(path, "wb"))) { fwrite(p->sd[i].control, 1, nctl, f); fclose(f); }
                snprintf(path, sizeof path, "%s/%016llx.code", shd, (unsigned long long)key);
                if (p->sd[i].data && ncode && ncode < (1u << 24)) {
                    void *code = malloc(ncode);
                    if (code && mem_read(p->sd[i].data, code, ncode)) {
                        if ((f = fopen(path, "wb"))) { fwrite(code, 1, ncode, f); fclose(f); }
                    }
                    free(code);
                }
            }
            continue;
        }
        int st = vka_nvn_stage(en->stage);
        if (st < 0) { out->bad |= VKA_BAD_MISSING; continue; }   // (vka_shlib_open refuses a stage past DMSH_VK_STAGE_MS)
        if (out->sh[st]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("program serial %llu has two %s shaders (%016llx, %016llx): the second is used", (unsigned long long)p->serial, stage_name(en->stage), (unsigned long long)out->sh[st]->key, (unsigned long long)key); }
        out->sh[st] = L == LY ? layer_make(LY, key) : vka_shader_make(L, key);
        if (!out->sh[st]) out->bad |= 1u << st;
    }
    // Once for the program, when it lacks a shader or takes one from the layer: the stages the layer lacks and its pairs (a vertex shader of the layer is padded for the
    // pixel shaders it is paired with, so a new pairing of shaders asked for before is recorded too)
    if (missing || ly) layer_request(p, LY, keys, valid);
    vka_ly_put(&g_ly, LH);
    if ((out->bad & VKA_BAD_MISSING) || (ly && (out->sh[0] || out->sh[1] || (out->bad & 3u)))) out->layer_gen = gen;
    program_cache(p->serial, out);
    return 1;
}
// A compute shader's words as its own pipeline takes them (cs_variant), for vka_join.inc, or a task / mesh shader's base words for its compute form (vka_memu.c): the library's module, with the one-invocation subgroup rewrite where the device's compute stage
// needs it, else the half-subgroup broadcasts where it runs at 64 lanes (sg_plan's compute row, not the mesh stage's; sub_words). malloc'd
uint32_t *vka_shader_memu_words(vka_shader *s, size_t *nb, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, cs_variant(s));
    uint32_t *w = m ? lib_words(s->lib, s->e, m, nb, err, errn) : NULL;
    if (!m) snprintf(err, errn, "no module");
    if (!w || s->e->stage == DMSH_VK_STAGE_FS || !(s->e->flags & DMSH_VK_F_SUBGROUP)) return w;
    if (s->e->stage >= DMSH_VK_STAGE_TS && vka_shader_cs_short()) {   // fewer lanes than a task or mesh workgroup has: they work together through workgroup memory
        size_t on = 0; char e[256] = ""; uint32_t *o = vka_spv_lanes32(w, *nb / 4, V.props.limits.maxComputeSharedMemorySize, &on, e, sizeof e);
        if (o) { free(w); *nb = on * 4; return o; }
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("%s shader %016llx: its 32 lanes do not work together on this device's %u (%s): its output is likely wrong", stage_name(s->e->stage), (unsigned long long)s->key, V.subgroup_size, e);
    }
    sub_words(s->key, DMSH_VK_STAGE_CS, s->e->stage, &w, nb);
    return w;
}
#endif
