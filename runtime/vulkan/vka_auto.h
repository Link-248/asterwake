// Automatic defaults by driver: the DM_VK_* switches whose unset value depends on what the driver reports (driverID, its version, features), never on its name.
// Each call site keeps its own default expression (VKA_ENV(..., V.driver_id == ...)); this table restates those that differ from the general default, so that
// vka_dev.c can print one line per switch that Auto set at device creation:
//   [auto] KEY=value because driver_id=<n> (<driver name as reported>)[, <what else it keys on>]
// The switch is left out when it is set (env.txt, the launcher's Advanced page, Extra environment). A digest or an issue log then shows which defaults this driver took.
// runtime/tests/test_auto_defaults.py checks that every VKA_ENV / getenv default in runtime/vulkan that reads driver_id or qcom_old has a rule here and that its
// docs/advanced_settings.tsv row says so in its `default` text. platform/android/README.md "Custom GPU drivers" (Per-driver defaults) lists them.
// Header only, no Vulkan headers: runtime/tests/t_android_auto.c tests it.
#ifndef VKA_AUTO_H
#define VKA_AUTO_H
#include <stdio.h>
#include <string.h>
#include "vka_psogate.h"

enum { VKA_DRV_RADV = 3, VKA_DRV_QCOM = 8, VKA_DRV_TURNIP = 18 };   // VK_DRIVER_ID_MESA_RADV, _QUALCOMM_PROPRIETARY, _MESA_TURNIP (vka_dev.c checks them against the Vulkan header)
static inline int vka_auto_mesh_off(int driver_id) { return driver_id == VKA_DRV_QCOM || driver_id == VKA_DRV_RADV; }   // mesh draws through compute although the driver has mesh shaders
static inline int vka_auto_a740(unsigned device_id) { return device_id >> 12 == 0x43050; }   // an Adreno 740 (0x43050a01 the Snapdragon 8 Gen 2's, 0x43050b00 the XR2 Gen 2's), as Turnip names it
static inline int vka_auto_a8xx(unsigned device_id) { return device_id >> 24 == 0x44 || device_id >> 24 == 8; }        // an Adreno 8xx, by VkPhysicalDeviceProperties.deviceID
// Turnip hangs the GPU of an Adreno 8xx now and then in games that bind sparse memory: tiles of large textures (vka_sparse.c; suspected on the Adreno 740 too) and one block of
// zeros behind a whole image (vka_tex.c img_zero_bound). There such textures leave out levels past DM_VK_SPARSE_DENSE_MB, and zeros take memory
static inline int vka_auto_sparse_tiles(int driver_id, unsigned device_id) { return !(driver_id == VKA_DRV_TURNIP && (device_id == 0x43050a01 || vka_auto_a8xx(device_id))); }
static inline int vka_auto_zero_bind_mb(int driver_id, unsigned device_id) { return driver_id == VKA_DRV_TURNIP && !vka_auto_a8xx(device_id) ? 32 : 0; }
// The model an Adreno's device name gives ("Adreno (TM) 830v1": 830), 0 for another GPU or a name without a number
static inline int vka_auto_adreno(const char *device) { int m = 0; return device && (device = strstr(device, "Adreno (TM) ")) && sscanf(device + 12, "%d", &m) == 1 ? m : 0; }
// Turnip on an Adreno 845 or 850 hangs in the first scene whose render conditions the GPU decides (Ocarina of Time; games without such conditions run)
enum { VKA_ADRENO_NO_PREDICATE = 845 };
static inline int vka_auto_rc_gpu(int adreno) { return adreno < VKA_ADRENO_NO_PREDICATE; }
// Mesh draws through compute on an Adreno 850 read impossible workgroup counts and lose their geometry (Ocarina of Time, Qualcomm's driver). Until it is known which of the
// faster forms does it, that generation runs a task or mesh workgroup alone, to its end, one dispatch a draw: DM_VK_MEMU_PAIR, DM_VK_EARLY_OUT and DM_VK_MEMU_MANY
enum { VKA_ADRENO_PLAIN_MESH = 845 };
static inline int vka_auto_mesh_forms(int adreno) { return adreno < VKA_ADRENO_PLAIN_MESH; }

typedef struct {
    int driver_id;          // VkPhysicalDeviceDriverProperties.driverID
    int qcom_old;           // Qualcomm's own driver before 512.800 (V.qcom_old)
    int mesh_ext;           // the device lists VK_EXT_mesh_shader
    int memu;               // NVN2 mesh draws through compute (V.memu)
    int vin_dyn_ext;        // the device has vertex input dynamic state (before DM_VK_VIN_DYN)
    int prof_one_lane;      // the profile's subgroup_one_lane keys (DM_GAME_NSUBGROUP_ONE_LANE)
    int prof_prepass_cut;   // the profile's mesh_prepass_cut rows (DM_GAME_NMESH_PREPASS_CUT)
    int prof_oq_split;      // the profile's occlusion_split_pass (DM_GAME_OCCLUSION_SPLIT_PASS)
    int a8xx;               // an Adreno 8xx (vka_auto_a8xx)
    int a740;               // an Adreno 740 (vka_auto_a740)
    int adreno;             // the Adreno's model number (vka_auto_adreno)
} vka_auto_in;

typedef struct { const char *key, *why; char val[8]; } vka_auto_rule;   // why: NULL or what else the rule keys on, besides the driver ID

// The rules that hold for in, in a fixed order; returns how many (at most max)
static inline int vka_auto_rules(const vka_auto_in *in, vka_auto_rule *o, int max) {
    int n = 0, q = in->driver_id == VKA_DRV_QCOM, t = in->driver_id == VKA_DRV_TURNIP;
#define VKA_AUTO_ADD(c, k, v, w) do { if ((c) && n < max) { o[n].key = (k); o[n].why = (w); snprintf(o[n].val, sizeof o[n].val, "%d", (int)(v)); n++; } } while (0)
    VKA_AUTO_ADD((q || in->driver_id == VKA_DRV_RADV) && in->mesh_ext, "DM_VK_MESH", 0, "mesh draws through compute");   // vka_dev.c mesh_off
    VKA_AUTO_ADD(in->qcom_old && in->vin_dyn_ext, "DM_VK_VIN_DYN", 0, "driver version before 512.800");     // vka_dev.c
    VKA_AUTO_ADD(in->qcom_old, "DM_VK_PREWARM", 0, "driver version before 512.800");                         // vka_pso.c prewarm
    VKA_AUTO_ADD(t, "DM_VK_PSO_SLOTS", vkpg_cap_default(1), NULL);                                           // vka_pso.c gate_cap
    VKA_AUTO_ADD(t, "DM_VK_CS_PARALLEL", 1, NULL);                                                           // vka_pso.c vka_pso_prep_slots
    VKA_AUTO_ADD(t, "DM_VK_PRE_LAYOUT", 1, NULL);                                                            // vka_pso.c
    VKA_AUTO_ADD(t, "DM_VK_PRESENT_GATE_WAIT", 150, NULL);                                                   // vka_present.c (ponytail: 30 there with DM_VK_RC_GPU=0, which this line does not show)
    VKA_AUTO_ADD(t, "DM_VK_RC_GPU", vka_auto_rc_gpu(in->adreno), vka_auto_rc_gpu(in->adreno) ? NULL : "Adreno 845 and later"); // vka_query.c vka_rcg_enabled
    VKA_AUTO_ADD(t, "DM_VK_RAWGROUP", 1, NULL);                                                              // vka_shader.c csm_rl
    VKA_AUTO_ADD(t, "DM_VK_RAWLOAD", 1, NULL);                                                               // vka_shader.c csm_rl
    VKA_AUTO_ADD(t, "DM_VK_ZSHARE_MAX_MB", 0, NULL);                                                         // vka_tex.c, vka_zshare.h vkz_max
    VKA_AUTO_ADD(t, "DM_VK_ZSHARE_BIND_MB", in->a8xx ? 0 : 32, in->a8xx ? "Adreno 8xx" : NULL);                                                       // vka_tex.c img_zero_bound
    VKA_AUTO_ADD(t, "DM_VK_SHADING_RATE", 1, "Switch 2 games");                                              // vka_dev.c x_rate
    VKA_AUTO_ADD(t, "DM_VK_FSR3_WAVE", 1, NULL);                                                             // vka_fsr3.c
    VKA_AUTO_ADD(t, "DM_VK_SUBGROUP_GS", 0, NULL);                                                           // vka_shader.c sg_plan
    VKA_AUTO_ADD(t, "DM_VK_SHUFFLE_LDS", 1, NULL);                                                           // vka_shader.c shuffle_plan
    VKA_AUTO_ADD(t, "DM_VK_HALF_BCAST", 1, NULL);                                                            // vka_shader.c half_bcast_plan
    VKA_AUTO_ADD(t, "DM_VK_MAPS_SUBBLOCK", 1, NULL);                                                         // vka_mem.c snap_read
    VKA_AUTO_ADD(t, "DM_VK_ZCLEAR_DRAW", 1, NULL);                                                           // vka_draw.c zmode
    VKA_AUTO_ADD(t, "DM_VK_PUSH_DELTA", 1, NULL);                                                            // vka_draw.c
    VKA_AUTO_ADD(t, "DM_VK_UNPLACE_ASYNC", 1, NULL);                                                         // vka_dev.c, vka_mem.c
    VKA_AUTO_ADD(t && in->a8xx, "DM_VK_KGSL_PRIO", 1, "Adreno 8xx");                                        // vka_dev.c vka_kgsl_before
    VKA_AUTO_ADD(q && in->prof_one_lane, "DM_VK_ONE_LANE", 1, "the profile's subgroup_one_lane");            // vka_shader.c one_lane_env
    const int plain = in->memu && !vka_auto_mesh_forms(in->adreno);
    VKA_AUTO_ADD((q || t) && plain, "DM_VK_MEMU_PAIR", 0, "Adreno 845 and later");                           // vka_memu.c memu_make_cs
    VKA_AUTO_ADD((q || t) && plain, "DM_VK_EARLY_OUT", 0, "Adreno 845 and later");                           // vka_memu.c memu_make_cs
    VKA_AUTO_ADD((q || t) && plain, "DM_VK_MEMU_MANY", 0, "Adreno 845 and later");                           // vka_memu.c vka_memu_many_now
    VKA_AUTO_ADD(q, "DM_VK_GS_FILL", 1, NULL);                                                               // vka_shader.c gs_fill
    VKA_AUTO_ADD(q && !in->memu && in->prof_prepass_cut, "DM_VK_MESH_PREPASS_SKIP", 1, "the profile's mesh_prepass_cut, mesh shaders on");   // vka_drawstages.c mesh_cut
    VKA_AUTO_ADD(q && in->prof_oq_split, "DM_VK_OQ_SPLIT_PASS", 1, "the profile's occlusion_split_pass");   // vka_exec.c oq_report
#undef VKA_AUTO_ADD
    return n;
}

// The log line for one rule (no prefix, no newline); name is the driver's name as reported, printed only
static inline void vka_auto_line(char *b, size_t n, const vka_auto_rule *r, int driver_id, const char *name) {
    snprintf(b, n, "[auto] %s=%s because driver_id=%d (%s)%s%s", r->key, r->val, driver_id, name && *name ? name : "?", r->why ? ", " : "", r->why ? r->why : "");
}
#endif
