// Automatic defaults by driver (runtime/vulkan/vka_auto.h): which switches Auto sets on Qualcomm's driver, an old Qualcomm driver and Turnip, that the profile- and
// feature-dependent ones need their condition, and the "[auto]" log line's form
#include <stdio.h>
#include <string.h>
#include "vulkan/vka_auto.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const char *val(const vka_auto_rule *r, int n, const char *key) {
    for (int i = 0; i < n; i++) if (!strcmp(r[i].key, key)) return r[i].val;
    return NULL;
}

int main(void) {
    vka_auto_rule r[24]; int n;
    const char *v;

    // Turnip: the Turnip rules only
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP, .mesh_ext = 1, .vin_dyn_ext = 1, .prof_one_lane = 1, .prof_prepass_cut = 1, .prof_oq_split = 1}, r, 24);
    CHECK((v = val(r, n, "DM_VK_PSO_SLOTS")) && !strcmp(v, "1"), "Turnip: one compile slot");
    CHECK((v = val(r, n, "DM_VK_PRESENT_GATE_WAIT")) && !strcmp(v, "150"), "Turnip: 150 ms present gate wait");
    CHECK((v = val(r, n, "DM_VK_RC_GPU")) && !strcmp(v, "1"), "Turnip: render conditions on the GPU");
    CHECK((v = val(r, n, "DM_VK_ZSHARE_MAX_MB")) && !strcmp(v, "0"), "Turnip: no color zero-share limit");
    CHECK((v = val(r, n, "DM_VK_FSR3_WAVE")) && !strcmp(v, "1"), "Turnip: FSR 3.1 quad shuffles");
    CHECK((v = val(r, n, "DM_VK_SUBGROUP_GS")) && !strcmp(v, "0"), "Turnip: one-lane geometry subgroups");
    CHECK((v = val(r, n, "DM_VK_SHUFFLE_LDS")) && !strcmp(v, "1"), "Turnip: shuffles through workgroup memory");
    CHECK(!val(r, n, "DM_VK_MESH") && !val(r, n, "DM_VK_GS_FILL") && !val(r, n, "DM_VK_ONE_LANE") && !val(r, n, "DM_VK_OQ_SPLIT_PASS") && !val(r, n, "DM_VK_PREWARM"),
          "Turnip: no Qualcomm rule");
    CHECK((v = val(r, n, "DM_VK_ZCLEAR_DRAW")) && !strcmp(v, "1"), "Turnip: large light depth passes cleared by a draw");
    CHECK((v = val(r, n, "DM_VK_HALF_BCAST")) && !strcmp(v, "1"), "Turnip: half-subgroup shuffles as broadcasts");
    CHECK((v = val(r, n, "DM_VK_MAPS_SUBBLOCK")) && !strcmp(v, "1"), "Turnip: map snapshot sub-blocks in every game");
    CHECK((v = val(r, n, "DM_VK_SHADING_RATE")) && !strcmp(v, "1"), "Turnip: coarse shading of Switch 2 games");
    CHECK((v = val(r, n, "DM_VK_RAWGROUP")) && !strcmp(v, "1"), "Turnip: raw loads in groups");
    CHECK((v = val(r, n, "DM_VK_RAWLOAD")) && !strcmp(v, "1"), "Turnip: raw loads through the entry kept last");
    CHECK((v = val(r, n, "DM_VK_ZSHARE_BIND_MB")) && !strcmp(v, "32"), "Turnip: large images of zeros take no memory");
    CHECK((v = val(r, n, "DM_VK_PRE_LAYOUT")) && !strcmp(v, "1"), "Turnip: one vertex part for every pixel shader");
    CHECK((v = val(r, n, "DM_VK_PUSH_DELTA")) && !strcmp(v, "1"), "Turnip: only changed descriptors pushed");
    CHECK((v = val(r, n, "DM_VK_UNPLACE_ASYNC")) && !strcmp(v, "1"), "Turnip: pool memory given back by a worker");
    CHECK((v = val(r, n, "DM_VK_CS_PARALLEL")) && !strcmp(v, "1"), "Turnip: several compute pipelines at once");
    CHECK(n == 18, "Turnip: 18 rules, got %d", n);

    // Qualcomm's driver (512.800 or later), mesh draws through compute, profile with every key
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_QCOM, .mesh_ext = 1, .memu = 1, .vin_dyn_ext = 1, .prof_one_lane = 2, .prof_prepass_cut = 3, .prof_oq_split = 1}, r, 24);
    CHECK((v = val(r, n, "DM_VK_MESH")) && !strcmp(v, "0"), "Qualcomm: mesh extension off");
    CHECK((v = val(r, n, "DM_VK_GS_FILL")) && !strcmp(v, "1"), "Qualcomm: GS fill");
    CHECK((v = val(r, n, "DM_VK_ONE_LANE")) && !strcmp(v, "1"), "Qualcomm: profile's one-lane shaders");
    CHECK((v = val(r, n, "DM_VK_OQ_SPLIT_PASS")) && !strcmp(v, "1"), "Qualcomm: profile's occlusion split pass");
    CHECK(!val(r, n, "DM_VK_MESH_PREPASS_SKIP"), "Qualcomm through compute: the prepass cut does not apply");
    CHECK(!val(r, n, "DM_VK_PREWARM") && !val(r, n, "DM_VK_VIN_DYN") && !val(r, n, "DM_VK_PSO_SLOTS"), "Qualcomm 512.800+: no old-driver or Turnip rule");
    // ... with its mesh shaders (DM_VK_MESH=1): the prepass cut is on
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_QCOM, .mesh_ext = 1, .prof_prepass_cut = 3}, r, 24);
    CHECK((v = val(r, n, "DM_VK_MESH_PREPASS_SKIP")) && !strcmp(v, "1"), "Qualcomm with mesh shaders: prepass cut");
    // ... a profile without those keys and a device without the mesh extension: only GS fill
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_QCOM, .memu = 1}, r, 24);
    CHECK(n == 1 && !strcmp(r[0].key, "DM_VK_GS_FILL"), "Qualcomm, no mesh extension, empty profile: GS fill only (%d)", n);

    // Qualcomm before 512.800: prewarm off, vertex input in the pipeline (only where the device has the dynamic state)
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_QCOM, .qcom_old = 1, .vin_dyn_ext = 1, .memu = 1}, r, 24);
    CHECK((v = val(r, n, "DM_VK_PREWARM")) && !strcmp(v, "0"), "old Qualcomm: no prewarm");
    CHECK((v = val(r, n, "DM_VK_VIN_DYN")) && !strcmp(v, "0"), "old Qualcomm: vertex input dynamic state off");
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_QCOM, .qcom_old = 1, .memu = 1}, r, 24);
    CHECK(!val(r, n, "DM_VK_VIN_DYN"), "old Qualcomm without the extension: nothing to turn off");

    // RADV (Samsung Xclipse): mesh draws through compute, nothing else; without the extension nothing
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_RADV, .mesh_ext = 1, .memu = 1, .a8xx = 1}, r, 24);
    CHECK(n == 1 && (v = val(r, n, "DM_VK_MESH")) && !strcmp(v, "0"), "RADV: mesh extension off, %d rules", n);
    CHECK(vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_RADV}, r, 24) == 0, "RADV without mesh shaders: no rule");

    // The kernel context's priority: Turnip on an Adreno 8xx only (740, 750: 0x43...; 825, 830, 840: 0x44...)
    CHECK(vka_auto_a8xx(0x44050001u) && vka_auto_a8xx(0x44030000u) && !vka_auto_a8xx(0x43050a01u) && !vka_auto_a8xx(0x43051401u) && !vka_auto_a8xx(0x07030001u), "Adreno 8xx by device ID");
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP, .a8xx = 1}, r, 24);
    CHECK((v = val(r, n, "DM_VK_KGSL_PRIO")) && !strcmp(v, "1"), "Turnip on Adreno 8xx: context priority 1");
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP}, r, 24);
    CHECK(!val(r, n, "DM_VK_KGSL_PRIO"), "Turnip elsewhere: the kernel's priority");
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_QCOM, .a8xx = 1}, r, 24);
    CHECK(!val(r, n, "DM_VK_KGSL_PRIO"), "Qualcomm's driver names its own priority");

    // Sparse memory hangs Turnip on an Adreno 8xx, its tiles on a 740 too
    CHECK(!vka_auto_sparse_tiles(VKA_DRV_TURNIP, 0x43050a01u) && !vka_auto_sparse_tiles(VKA_DRV_TURNIP, 0x44050001u) && vka_auto_sparse_tiles(VKA_DRV_TURNIP, 0x43051401u) &&
          vka_auto_sparse_tiles(VKA_DRV_QCOM, 0x44050001u), "sparse tiles by driver and chip");
    CHECK(vka_auto_zero_bind_mb(VKA_DRV_TURNIP, 0x43050a01u) == 32 && !vka_auto_zero_bind_mb(VKA_DRV_TURNIP, 0x44050001u) && !vka_auto_zero_bind_mb(VKA_DRV_QCOM, 0x43050a01u), "one block of zeros by driver and chip");
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP, .a8xx = 1}, r, 24);
    CHECK((v = val(r, n, "DM_VK_ZSHARE_BIND_MB")) && !strcmp(v, "0"), "Turnip on Adreno 8xx: zeros take memory");

    // Render conditions on the GPU hang Turnip's Adreno 845 and 850
    CHECK(vka_auto_adreno("Adreno (TM) 830v1") == 830 && vka_auto_adreno("Turnip Adreno (TM) 740") == 740 && !vka_auto_adreno("Mali-G720 MC7") && !vka_auto_adreno(""), "the model in a device name");
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP, .a8xx = 1, .adreno = 850}, r, 24);
    CHECK((v = val(r, n, "DM_VK_RC_GPU")) && !strcmp(v, "0"), "Turnip on an Adreno 850: render conditions on the CPU");
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP, .a8xx = 1, .adreno = 840}, r, 24);
    CHECK((v = val(r, n, "DM_VK_RC_GPU")) && !strcmp(v, "1"), "Turnip on an Adreno 840: render conditions on the GPU");

    // Mesh draws through compute lose geometry on the Adreno 850: the faster forms are off there with both drivers
    static const char *const forms[] = {"DM_VK_MEMU_PAIR", "DM_VK_EARLY_OUT", "DM_VK_MEMU_MANY"};
    CHECK(vka_auto_mesh_forms(740) && vka_auto_mesh_forms(840) && vka_auto_mesh_forms(0) && !vka_auto_mesh_forms(845) && !vka_auto_mesh_forms(850), "the faster mesh forms by chip");
    for (int i = 0; i < 3; i++) for (int q = 0; q < 2; q++) {
        int drv = q ? VKA_DRV_QCOM : VKA_DRV_TURNIP;
        n = vka_auto_rules(&(vka_auto_in){.driver_id = drv, .a8xx = 1, .memu = 1, .adreno = 850}, r, 24);
        CHECK((v = val(r, n, forms[i])) && !strcmp(v, "0"), "%s off on an Adreno 850, driver %d", forms[i], drv);
        n = vka_auto_rules(&(vka_auto_in){.driver_id = drv, .a8xx = 1, .memu = 1, .adreno = 830}, r, 24);
        CHECK(!val(r, n, forms[i]), "%s as elsewhere on an Adreno 830, driver %d", forms[i], drv);
    }

    // Whole-number textures through one shader version drew dark noise in PRAGMATA: on nowhere
    CHECK(vka_auto_a740(0x43050a01u) && vka_auto_a740(0x43050b00u) && !vka_auto_a740(0x43051401u) && !vka_auto_a740(0x44050001u), "Adreno 740 by device ID");
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP, .a740 = 1}, r, 24);
    CHECK(!val(r, n, "DM_VK_TEX_RAW"), "Turnip on an Adreno 740: a second shader version for whole-number textures");

    // Another driver (Mali, 9): nothing; the cap on the output is kept
    CHECK(vka_auto_rules(&(vka_auto_in){.driver_id = 9, .mesh_ext = 1, .vin_dyn_ext = 1, .prof_one_lane = 1, .prof_prepass_cut = 1, .prof_oq_split = 1}, r, 24) == 0, "other driver: no rule");
    CHECK(vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP}, r, 2) == 2, "at most max rules");

    // The line
    char b[256];
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_TURNIP}, r, 24);
    vka_auto_line(b, sizeof b, &r[0], VKA_DRV_TURNIP, "turnip Mesa driver");
    CHECK(!strcmp(b, "[auto] DM_VK_PSO_SLOTS=1 because driver_id=18 (turnip Mesa driver)"), "line: %s", b);
    n = vka_auto_rules(&(vka_auto_in){.driver_id = VKA_DRV_QCOM, .qcom_old = 1, .memu = 1}, r, 24);
    vka_auto_line(b, sizeof b, &r[0], VKA_DRV_QCOM, "");
    CHECK(!strcmp(b, "[auto] DM_VK_PREWARM=0 because driver_id=8 (?), driver version before 512.800"), "line with a reason, no name: %s", b);

    printf("t_android_auto: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
