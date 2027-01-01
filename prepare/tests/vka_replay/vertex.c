#include "fixture.h"
#include "vka_spvpatch.h"
#include "vka_fixed.c"
#include "vka_drawrun.c"
#include "pipeline_modules.h"
#define vka_shlib_module(...) NULL
#define vka_shlib_spirv(...) NULL
#include "vka_tess_default.h"
#define vka_default_control(...) NULL
#define vka_bindless_layout() VK_NULL_HANDLE
#define vka_pfb_layout() VK_NULL_HANDLE
#define vka_classic_rp() 0
#define vka_rp_compat(...) VK_NULL_HANDLE
#define gettid() 1
#include "vka_pso.c"
#include "vka_psopad.c"

int vka_free_parts;
uint32_t vka_vs_base, vka_large_last;
static int rewrites;
VkShaderModule vka_shader_vin_module(vka_shader *s, uint32_t u, uint32_t i, uint32_t swz) {
    uint32_t w[4096];
    size_t nw = fread(w, 4, 4096, stdin), n = 0;
    char err[256] = "";
    uint32_t *out = vka_spv_vin_retype(w, nw, u, i, &n, err, sizeof err);
    assert(out && fwrite(out, 4, n, stdout) == n);
    free(out);
    rewrites++;
    return (VkShaderModule)s;
}
static void supported(VkPhysicalDevice pd, VkFormat fmt, VkFormatProperties *p) {
    p->bufferFeatures = VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT;
}
int main(void) {
    const int fmt[] = {NVN_FORMAT_RGBA32UI, NVN_FORMAT_RGBA32I, NVN_FORMAT_RGBA32_I2F,
                       NVN_FORMAT_R32_UI2F, NVN_FORMAT_RG32_UI2F, NVN_FORMAT_RGB32_UI2F, NVN_FORMAT_RGBA32_UI2F};
    const int location[] = {0, 1, 2, 3, 4, 5, 31};
    vk.vkGetPhysicalDeviceFormatProperties = supported;
    dmsh_vk_entry e = {.stage=DMSH_VK_STAGE_VS};
    vka_shader vs = {.key=1, .e=&e}, *sh[VKA_NSTAGE] = {&vs};
    vka_dstate d = {.nattr=32};
    for (int j = 0; j < 7; j++) {
        e.vin_mask |= 1u << location[j];
        d.attr[location[j]].fmt = fmt[j];
    }
    vka_gkey key = {0};
    vin_build(&d, &vs, &key);
    // Locations 0 and 1 are raw unsigned and signed words. The others convert to float.
    assert(key.vin_u == 0x8000003du && key.vin_s == 0x8000003eu);
    for (int j = 0; j < 7; j++) {
        VkFormat type = key.va[location[j]].fmt;
        int row = j < 3 ? 3 : j - 3;
        assert(type == VROW[row][10] || type == VROW[row][11]);
        fputc(type == VROW[row][11], stdout);
    }
    vka_layout layout = {0};
    pstate state;
    assert(pstate_fill(&state, sh, &layout, &key) && rewrites == 1);
}
