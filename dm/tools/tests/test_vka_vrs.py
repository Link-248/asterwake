"""Universal hardware VRS (VK_KHR_fragment_shading_rate) and adaptive coarse shading tests.
Compiles and runs a standalone C fixture under ASan + UBSan against the production vka_vrs.h,
vka_spvpatch.c (vka_spv_pixel_cuts), and the dynamic state filtering / set_coarse code from vka_draw.c."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
DM = REPO / 'dm'
VK = DM / 'gfx/vk_android'


def compile_and_run(code, extra_sources=()):
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'test_vrs.c'
        exe = Path(tmp) / 'test_vrs'
        src.write_text(code)
        cmd = [
            'cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-function', '-fsanitize=address,undefined',
            '-I', str(VK),
            '-I', str(DM / 'third_party/vulkan-headers/include'),
            str(src), *(str(s) for s in extra_sources), '-o', str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


class UniversalVrsTests(unittest.TestCase):
    def test_vrs_extension_unlocked_for_all_games(self):
        dev = (VK / 'vka_dev.c').read_text()
        m = re.search(r'int\s+coarse_req\s*=.*?int\s+x_rate\s*=.*?;', dev, re.S)
        self.assertIsNotNone(m, 'x_rate declaration not found in vka_dev.c')
        decl = m.group(0)
        self.assertNotIn('vka_nvn2()', decl, 'VK_KHR_fragment_shading_rate must not be gated behind vka_nvn2()')
        self.assertIn('VK_DRIVER_ID_MESA_TURNIP', decl)
        self.assertIn('DM_VK_COARSE_SURFACES', decl)
        self.assertIn('VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME', decl)

        # Pipeline creation still includes the dynamic state in both pre-raster and fragment GPL parts.
        pso = (VK / 'vka_pso.c').read_text()
        self.assertIn('if (V.shading_rate) P->dyn[nd++] = VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;', pso)
        self.assertIn('part == L_PRE && P->dyn[i] == VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR', pso)

    def test_modes_exclusions_clamping_and_spv_cuts(self):
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "vka_vrs.h"
#include "vka_spvpatch.h"

/* ---------- Mock vkGetPhysicalDeviceFragmentShadingRatesKHR ---------- */
static const VkPhysicalDeviceFragmentShadingRateKHR *g_mock_rates;
static uint32_t g_mock_count;
static int g_mock_force_error;
static int g_mock_stype_ok;

static VKAPI_ATTR VkResult VKAPI_CALL mock_get_rates(
    VkPhysicalDevice pd, uint32_t *count, VkPhysicalDeviceFragmentShadingRateKHR *out) {
    (void)pd;
    if (g_mock_force_error) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (!out) {
        *count = g_mock_count;
        return VK_SUCCESS;
    }
    uint32_t cap = *count;
    for (uint32_t i = 0; i < cap; i++) {
        if (out[i].sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_KHR || out[i].pNext != NULL)
            g_mock_stype_ok = 0;
    }
    uint32_t n = g_mock_count < cap ? g_mock_count : cap;
    for (uint32_t i = 0; i < n; i++) {
        out[i].sampleCounts = g_mock_rates[i].sampleCounts;
        out[i].fragmentSize = g_mock_rates[i].fragmentSize;
    }
    *count = n;
    return g_mock_count > cap ? VK_INCOMPLETE : VK_SUCCESS;
}

static vka_vrs_draw base_draw(int mode, uint32_t w, uint32_t h, unsigned colors) {
    return (vka_vrs_draw){
        .mode = mode,
        .game_rate = 0,
        .has_fs = 1,
        .active_colors = colors,
        .width = w,
        .height = h,
        .samples = 1,
        .vp_many = 0,
        .depth_test = 1,
        .special_rast = 0,
        .has_img_write = 0,
        .pixel_cuts = 0,
        .inactive_alpha_test = 0,
        .rate_mask = 0,
    };
}

static void test_modes_and_adaptive(void) {
    int why = -1;

    /* Mode 0: off even on heavy 5-MRT 1600x900 pass */
    vka_vrs_draw d = base_draw(0, 1600, 900, 5);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1);

    /* Mode 1: 2x1 on >= 320x180, skips smaller targets */
    d = base_draw(1, 320, 180, 1);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);
    d = base_draw(1, 1600, 900, 5);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);
    d = base_draw(1, 319, 180, 1);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);
    d = base_draw(1, 320, 179, 1);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);
    d = base_draw(1, 64, 64, 1);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);

    /* Mode 2: 2x2 on >= 320x180, skips smaller targets */
    d = base_draw(2, 320, 180, 1);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X2 && why == VKA_VRS_TAKEN);
    d = base_draw(2, 256, 256, 1);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);

    /* Mode 3 (Smart Adaptive VRS): small targets (< 512x288 or area < 640*360) stay 1x1 */
    d = base_draw(3, 511, 288, 5);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);
    d = base_draw(3, 512, 287, 5);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);
    d = base_draw(3, 512, 288, 5);   /* area 147,456 < 640*360 (230,400) */
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);
    d = base_draw(3, 1024, 256, 5);  /* wide LUT / strip: h < 288 even though area >= 640*360 */
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);
    d = base_draw(3, 256, 1024, 5);  /* tall strip: w < 512 */
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_SMALL);

    /* Mode 3: single/dual-target 3D passes at >= 640x360 get 2x1 */
    d = base_draw(3, 640, 360, 1);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);
    d = base_draw(3, 800, 450, 2);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);
    d = base_draw(3, 1600, 900, 1);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);
    d = base_draw(3, 1920, 1080, 2);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);

    /* Mode 3: heavy MRT G-buffer (>= 3 active colors & area >= 1280*720) gets 2x2 */
    d = base_draw(3, 1280, 720, 3);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X2 && why == VKA_VRS_TAKEN);
    d = base_draw(3, 1600, 900, 5);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X2 && why == VKA_VRS_TAKEN);
    d = base_draw(3, 1920, 1080, 4);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X2 && why == VKA_VRS_TAKEN);
    /* MRT below 720p area falls back to 2x1 (>= 640x360) */
    d = base_draw(3, 800, 450, 5);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);
    d = base_draw(3, 1279, 720, 3);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);
}

static void test_exclusions(void) {
    int why = -1;
    vka_vrs_draw d;

    /* Game-requested shading rate */
    d = base_draw(3, 1600, 900, 5); d.game_rate = 1;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_GAME);

    /* Depth-only / shadow pass (0 active color targets) */
    d = base_draw(3, 2048, 2048, 0);
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_TARGET);

    /* Missing fragment shader */
    d = base_draw(3, 1600, 900, 1); d.has_fs = 0;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_TARGET);

    /* MSAA */
    d = base_draw(3, 1600, 900, 5); d.samples = 4;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_TARGET);

    /* Multi-viewport */
    d = base_draw(3, 1600, 900, 5); d.vp_many = 1;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_TARGET);

    /* UI / HUD / post-processing without depth test */
    d = base_draw(3, 1600, 900, 1); d.depth_test = 0;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_DEPTH);

    /* Special rasterization (conservative, custom sample positions, per-sample program) */
    d = base_draw(3, 1600, 900, 5); d.special_rast = 1;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_OTHER);

    /* Storage image / GMEM log binding */
    d = base_draw(3, 1600, 900, 5); d.has_img_write = 1;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_WRITES);

    /* Alpha-discard foliage vs inactive translator alpha-test */
    d = base_draw(3, 1600, 900, 5); d.pixel_cuts = 1; d.inactive_alpha_test = 0;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_CUTS);
    d = base_draw(3, 1600, 900, 5); d.pixel_cuts = 1; d.inactive_alpha_test = 1;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X2 && why == VKA_VRS_TAKEN);
    d = base_draw(3, 1600, 900, 5); d.pixel_cuts = 2; d.inactive_alpha_test = 1;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_CUTS);

    /* Shader memory writes and per-sample / depth-replacing */
    d = base_draw(3, 1600, 900, 5); d.pixel_cuts = VKA_CUTS_WRITE;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_WRITES);
    d = base_draw(3, 1600, 900, 5); d.pixel_cuts = VKA_CUTS_ALL;
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_OTHER);
}

static void test_hardware_rate_query_and_clamping(void) {
    uint32_t masks[4];
    VkPhysicalDeviceFragmentShadingRatePropertiesKHR props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_PROPERTIES_KHR,
        .maxFragmentSize = {4, 4},
        .maxFragmentSizeAspectRatio = 2,
    };

    /* Adreno-style list: {4x4, 4x2, 2x2, 2x1, 1x2, 1x1} (no 2x4, 4x1, 1x4); 4x MSAA supports 2x1 & 1x1 only */
    static const VkPhysicalDeviceFragmentShadingRateKHR adreno_rates[] = {
        {.sampleCounts = VK_SAMPLE_COUNT_1_BIT, .fragmentSize = {4, 4}},
        {.sampleCounts = VK_SAMPLE_COUNT_1_BIT, .fragmentSize = {4, 2}},
        {.sampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_2_BIT, .fragmentSize = {2, 2}},
        {.sampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT, .fragmentSize = {2, 1}},
        {.sampleCounts = VK_SAMPLE_COUNT_1_BIT, .fragmentSize = {1, 2}},
        {.sampleCounts = ~0u, .fragmentSize = {1, 1}},
    };
    g_mock_rates = adreno_rates;
    g_mock_count = sizeof adreno_rates / sizeof adreno_rates[0];
    g_mock_force_error = 0;
    g_mock_stype_ok = 1;
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &props, masks);
    assert(g_mock_stype_ok == 1);
    assert(vka_vrs_clamp(0x22, masks[0]) == 0x22); /* 4x4 -> 4x4 */
    assert(vka_vrs_clamp(0x12, masks[0]) == 0x12); /* 4x2 -> 4x2 */
    assert(vka_vrs_clamp(0x21, masks[0]) == 0x11); /* 2x4 -> 2x2 (unsupported on Adreno) */
    assert(vka_vrs_clamp(0x02, masks[0]) == 0x01); /* 4x1 -> 2x1 */
    assert(vka_vrs_clamp(0x20, masks[0]) == 0x10); /* 1x4 -> 1x2 */
    /* MSAA sample count lookup */
    assert(vka_vrs_clamp(0x11, vka_vrs_mask_for_samples(masks, 2)) == 0x11); /* 2x MSAA supports 2x2 */
    assert(vka_vrs_clamp(0x11, vka_vrs_mask_for_samples(masks, 4)) == 0x01); /* 4x MSAA clamps 2x2 -> 2x1 */
    assert(vka_vrs_clamp(0x11, vka_vrs_mask_for_samples(masks, 8)) == 0x00); /* 8x MSAA clamps -> 1x1 */
    assert(vka_vrs_clamp(0x11, vka_vrs_mask_for_samples(masks, 16)) == 0x00);

    /* 2x1-only hardware: adaptive MRT 2x2 clamps safely to 2x1, never emits unsupported 2x2 */
    static const VkPhysicalDeviceFragmentShadingRateKHR only_2x1[] = {
        {.sampleCounts = VK_SAMPLE_COUNT_1_BIT, .fragmentSize = {2, 1}},
        {.sampleCounts = ~0u, .fragmentSize = {1, 1}},
    };
    g_mock_rates = only_2x1;
    g_mock_count = 2;
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &props, masks);
    int why = -1;
    vka_vrs_draw d = base_draw(3, 1600, 900, 5);
    d.rate_mask = masks[0];
    assert(vka_vrs_select(&d, &why) == VKA_VRS_2X1 && why == VKA_VRS_TAKEN);
    assert(vka_vrs_clamp(VKA_VRS_1X2, masks[0]) == VKA_VRS_1X1);

    /* 1x2-only hardware: 2x2 clamps to 1x2, 2x1 clamps to 1x1 (never coarsens vertically) */
    static const VkPhysicalDeviceFragmentShadingRateKHR only_1x2[] = {
        {.sampleCounts = VK_SAMPLE_COUNT_1_BIT, .fragmentSize = {1, 2}},
        {.sampleCounts = ~0u, .fragmentSize = {1, 1}},
    };
    g_mock_rates = only_1x2;
    g_mock_count = 2;
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &props, masks);
    assert(vka_vrs_clamp(VKA_VRS_2X2, masks[0]) == VKA_VRS_1X2);
    assert(vka_vrs_clamp(VKA_VRS_2X1, masks[0]) == VKA_VRS_1X1);

    /* 2x2-only hardware (no 2x1): requesting 2x1 stays 1x1 (never coarsens to 2x2!) */
    static const VkPhysicalDeviceFragmentShadingRateKHR only_2x2[] = {
        {.sampleCounts = VK_SAMPLE_COUNT_1_BIT, .fragmentSize = {2, 2}},
        {.sampleCounts = ~0u, .fragmentSize = {1, 1}},
    };
    g_mock_rates = only_2x2;
    g_mock_count = 2;
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &props, masks);
    assert(vka_vrs_clamp(VKA_VRS_2X1, masks[0]) == VKA_VRS_1X1);
    assert(vka_vrs_clamp(VKA_VRS_2X2, masks[0]) == VKA_VRS_2X2);

    /* 1x1-only hardware: selection rejects cleanly with VKA_VRS_OTHER */
    static const VkPhysicalDeviceFragmentShadingRateKHR only_1x1[] = {
        {.sampleCounts = ~0u, .fragmentSize = {1, 1}},
    };
    g_mock_rates = only_1x1;
    g_mock_count = 1;
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &props, masks);
    d = base_draw(3, 1600, 900, 5);
    d.rate_mask = masks[0];
    assert(vka_vrs_select(&d, &why) == VKA_VRS_1X1 && why == VKA_VRS_OTHER);

    /* maxFragmentSize = {2, 1} filters out {2, 2} and {4, 4} even if list reports them */
    VkPhysicalDeviceFragmentShadingRatePropertiesKHR small_max = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_PROPERTIES_KHR,
        .maxFragmentSize = {2, 1},
        .maxFragmentSizeAspectRatio = 2,
    };
    g_mock_rates = adreno_rates;
    g_mock_count = sizeof adreno_rates / sizeof adreno_rates[0];
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &small_max, masks);
    assert(vka_vrs_clamp(VKA_VRS_2X2, masks[0]) == VKA_VRS_2X1);
    assert(vka_vrs_clamp(VKA_VRS_1X2, masks[0]) == VKA_VRS_1X1);

    /* maxFragmentSizeAspectRatio = 1 filters out non-square {2, 1} and {1, 2} */
    VkPhysicalDeviceFragmentShadingRatePropertiesKHR square_only = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_PROPERTIES_KHR,
        .maxFragmentSize = {2, 2},
        .maxFragmentSizeAspectRatio = 1,
    };
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &square_only, masks);
    assert(vka_vrs_clamp(VKA_VRS_2X1, masks[0]) == VKA_VRS_1X1);
    assert(vka_vrs_clamp(VKA_VRS_2X2, masks[0]) == VKA_VRS_2X2);

    /* > 64 entries (VK_INCOMPLETE) handled without buffer overflow */
    VkPhysicalDeviceFragmentShadingRateKHR many[80];
    for (int i = 0; i < 80; i++) {
        many[i] = (VkPhysicalDeviceFragmentShadingRateKHR){
            .sampleCounts = VK_SAMPLE_COUNT_1_BIT,
            .fragmentSize = i == 0 ? (VkExtent2D){2, 2} : (VkExtent2D){1, 1},
        };
    }
    g_mock_rates = many;
    g_mock_count = 80;
    g_mock_stype_ok = 1;
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &props, masks);
    assert(g_mock_stype_ok == 1);
    assert(vka_vrs_clamp(VKA_VRS_2X2, masks[0]) == VKA_VRS_2X2);

    /* Fallback when query function is NULL or returns error */
    vka_vrs_query_rates(NULL, VK_NULL_HANDLE, &props, masks);
    assert(vka_vrs_clamp(VKA_VRS_2X1, masks[0]) == VKA_VRS_2X1);
    assert(vka_vrs_clamp(VKA_VRS_2X2, masks[0]) == VKA_VRS_2X2);
    assert(vka_vrs_clamp(0x22, masks[0]) == VKA_VRS_2X2); /* fallback stops at 2x2 */
    g_mock_force_error = 1;
    vka_vrs_query_rates(mock_get_rates, VK_NULL_HANDLE, &small_max, masks);
    assert(vka_vrs_clamp(VKA_VRS_2X2, masks[0]) == VKA_VRS_2X1);
}

static size_t spv_start(uint32_t *w, uint32_t bound) {
    w[0] = 0x07230203u; w[1] = 0x00010300u; w[2] = 0; w[3] = bound; w[4] = 0;
    return 5;
}

static size_t spv_pad(uint32_t *w, size_t n, uint32_t bound) {
    while (n < bound) w[n++] = (1u << 16); /* OpNop so bound <= nw */
    return n;
}

static void test_spv_pixel_cuts(void) {
    uint32_t w[64];
    size_t n;

    /* Plain PBR fragment shader with Output store, OpCopyObject of output pointer, OpDPdx/OpDPdy/Fine, idempotent atomics -> 0 */
    n = spv_start(w, 16);
    w[n++] = (4u << 16) | 59; w[n++] = 1; w[n++] = 2; w[n++] = 3;         /* OpVariable Output id=2 */
    w[n++] = (4u << 16) | 83; w[n++] = 1; w[n++] = 3; w[n++] = 2;         /* OpCopyObject id=3 from id=2 */
    w[n++] = (4u << 16) | 207; w[n++] = 1; w[n++] = 4; w[n++] = 5;        /* OpDPdx */
    w[n++] = (4u << 16) | 208; w[n++] = 1; w[n++] = 6; w[n++] = 5;        /* OpDPdy */
    w[n++] = (4u << 16) | 210; w[n++] = 1; w[n++] = 7; w[n++] = 5;        /* OpDPdxFine */
    w[n++] = (4u << 16) | 211; w[n++] = 1; w[n++] = 8; w[n++] = 5;        /* OpDPdyFine */
    w[n++] = (3u << 16) | 62; w[n++] = 3; w[n++] = 5;                     /* OpStore to own Output copy */
    w[n++] = (7u << 16) | 241; w[n++] = 1; w[n++] = 9; w[n++] = 10; w[n++] = 1; w[n++] = 0; w[n++] = 5; /* OpAtomicOr */
    n = spv_pad(w, n, 16);
    assert(vka_spv_pixel_cuts(w, n) == 0);

    /* OpKill / OpTerminateInvocation / OpDemoteToHelperInvocation -> 1 */
    static const uint32_t kills[3] = {252, 4416, 5380};
    for (int k = 0; k < 3; k++) {
        n = spv_start(w, 8);
        w[n++] = (1u << 16) | kills[k];
        n = spv_pad(w, n, 8);
        assert(vka_spv_pixel_cuts(w, n) == 1);
    }

    /* StorageBuffer OpStore, OpImageWrite, OpAtomicIAdd, OpAtomicFlagTestAndSet -> VKA_CUTS_WRITE */
    n = spv_start(w, 12);
    w[n++] = (4u << 16) | 59; w[n++] = 1; w[n++] = 2; w[n++] = 12;        /* StorageBuffer */
    w[n++] = (3u << 16) | 62; w[n++] = 2; w[n++] = 3;                     /* OpStore */
    n = spv_pad(w, n, 12);
    assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_WRITE);

    n = spv_start(w, 12);
    w[n++] = (4u << 16) | 99; w[n++] = 2; w[n++] = 3; w[n++] = 4;         /* OpImageWrite */
    n = spv_pad(w, n, 12);
    assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_WRITE);

    n = spv_start(w, 12);
    w[n++] = (6u << 16) | 318; w[n++] = 1; w[n++] = 2; w[n++] = 3; w[n++] = 4; w[n++] = 5; /* OpAtomicFlagTestAndSet */
    n = spv_pad(w, n, 12);
    assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_WRITE);

    /* OpExecutionMode DepthReplacing (12) and StencilRefReplacingEXT (5027) -> VKA_CUTS_ALL */
    static const uint32_t modes[2] = {12, 5027};
    for (int k = 0; k < 2; k++) {
        n = spv_start(w, 8);
        w[n++] = (3u << 16) | 16; w[n++] = 1; w[n++] = modes[k];
        n = spv_pad(w, n, 8);
        assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_ALL);
    }

    /* OpDecorate & OpMemberDecorate BuiltIns: SampleId, SamplePosition, SampleMask, FragDepth, HelperInvocation, FragStencilRefEXT */
    static const uint32_t bis[6] = {18, 19, 20, 22, 23, 5014};
    for (int k = 0; k < 6; k++) {
        n = spv_start(w, 10);
        w[n++] = (4u << 16) | 71; w[n++] = 2; w[n++] = 11; w[n++] = bis[k];
        n = spv_pad(w, n, 10);
        assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_ALL);

        n = spv_start(w, 10);
        w[n++] = (5u << 16) | 72; w[n++] = 2; w[n++] = 0; w[n++] = 11; w[n++] = bis[k];
        n = spv_pad(w, n, 10);
        assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_ALL);
    }

    /* DecorationSample (17) on OpDecorate and OpMemberDecorate -> VKA_CUTS_ALL */
    n = spv_start(w, 10);
    w[n++] = (3u << 16) | 71; w[n++] = 2; w[n++] = 17;
    n = spv_pad(w, n, 10);
    assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_ALL);

    n = spv_start(w, 10);
    w[n++] = (4u << 16) | 72; w[n++] = 2; w[n++] = 0; w[n++] = 17;
    n = spv_pad(w, n, 10);
    assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_ALL);

    /* OpIsHelperInvocationEXT (5381) and OpBeginInvocationInterlockEXT (5364) -> VKA_CUTS_ALL */
    n = spv_start(w, 10);
    w[n++] = (3u << 16) | 5381; w[n++] = 1; w[n++] = 2;
    n = spv_pad(w, n, 10);
    assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_ALL);

    n = spv_start(w, 10);
    w[n++] = (1u << 16) | 5364;
    n = spv_pad(w, n, 10);
    assert(vka_spv_pixel_cuts(w, n) == VKA_CUTS_ALL);

    /* GLSL.std.450 InterpolateAtSample (77) & InterpolateAtOffset (78) -> VKA_CUTS_ALL; InterpolateAtCentroid (76) -> 0 */
    static const struct { uint32_t inst; int expect; } interp[3] = {
        {76, 0}, {77, VKA_CUTS_ALL}, {78, VKA_CUTS_ALL}
    };
    for (int k = 0; k < 3; k++) {
        n = spv_start(w, 16);
        w[n++] = (6u << 16) | 11; w[n++] = 1;
        memcpy(&w[n], "GLSL.std.450\0\0\0", 16); n += 4;
        w[n++] = (6u << 16) | 12; w[n++] = 2; w[n++] = 3; w[n++] = 1; w[n++] = interp[k].inst; w[n++] = 4;
        n = spv_pad(w, n, 16);
        assert(vka_spv_pixel_cuts(w, n) == interp[k].expect);
    }
}

int main(void) {
    test_modes_and_adaptive();
    test_exclusions();
    test_hardware_rate_query_and_clamping();
    test_spv_pixel_cuts();
    return 0;
}
'''
        compile_and_run(code, extra_sources=(VK / 'vka_spvpatch.c',))

    def test_dynamic_state_dedup_and_cb_invalidation(self):
        draw = (VK / 'vka_draw.c').read_text()
        set_coarse = draw[draw.index('static void set_coarse('):draw.index('#define DY_SET(')]
        dy_set1 = next(line for line in draw.splitlines() if line.startswith('#define DY_SET1('))
        invalidate = next(line for line in draw.splitlines() if line.startswith('void vka_dyn_invalidate(void) {'))

        code = f'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "vka_vrs.h"

static int g_dyn_filter = 1;
static VkCommandBuffer g_cb = (VkCommandBuffer)(uintptr_t)0x1000;
static struct {{ int valid; uint32_t coarse; }} DY;
static struct {{ int valid; }} VB, VBC, IB;
static struct {{ int n; }} g_pd[2];
static void inst_reset(void) {{}}

static int g_calls;
static VkCommandBuffer g_last_cb;
static VkExtent2D g_last_ext;
static VkFragmentShadingRateCombinerOpKHR g_last_ops[2];

static VKAPI_ATTR void VKAPI_CALL spy_set_rate(
    VkCommandBuffer cb, const VkExtent2D *e, const VkFragmentShadingRateCombinerOpKHR op[2]) {{
    g_calls++;
    g_last_cb = cb;
    g_last_ext = *e;
    g_last_ops[0] = op[0];
    g_last_ops[1] = op[1];
}}

static struct {{ PFN_vkCmdSetFragmentShadingRateKHR vkCmdSetFragmentShadingRateKHR; }} vk = {{ spy_set_rate }};

{set_coarse}
{dy_set1}
{invalidate}

static void emit_draw(const vka_vrs_draw *in) {{
    unsigned c = vka_vrs_select(in, NULL);
    DY_SET1(coarse, c, set_coarse(c));
    DY.valid = 1;
}}

int main(void) {{
    /* 1. Mode 0 (default): vkCmdSetFragmentShadingRateKHR({{1,1}}, {{KEEP,KEEP}}) emitted AT MOST ONCE per CB */
    vka_dyn_invalidate();
    vka_vrs_draw off = {{ .mode = 0, .has_fs = 1, .active_colors = 5, .width = 1600, .height = 900, .samples = 1, .depth_test = 1 }};
    for (int i = 0; i < 100; i++) emit_draw(&off);
    assert(g_calls == 1);
    assert(g_last_ext.width == 1 && g_last_ext.height == 1);
    assert(g_last_ops[0] == VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR);
    assert(g_last_ops[1] == VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR);

    /* 2. Adaptive mode 3 frame sequence: 10 MRT G-buffer (2x2), 10 forward (2x1), 5 foliage (1x1), 20 UI (1x1) -> 3 calls total */
    g_calls = 0;
    vka_dyn_invalidate();
    vka_vrs_draw gbuf = {{ .mode = 3, .has_fs = 1, .active_colors = 5, .width = 1600, .height = 900, .samples = 1, .depth_test = 1 }};
    vka_vrs_draw fwd  = {{ .mode = 3, .has_fs = 1, .active_colors = 1, .width = 1600, .height = 900, .samples = 1, .depth_test = 1 }};
    vka_vrs_draw leaf = {{ .mode = 3, .has_fs = 1, .active_colors = 5, .width = 1600, .height = 900, .samples = 1, .depth_test = 1, .pixel_cuts = 1 }};
    vka_vrs_draw ui   = {{ .mode = 3, .has_fs = 1, .active_colors = 1, .width = 1600, .height = 900, .samples = 1, .depth_test = 0 }};

    for (int i = 0; i < 10; i++) emit_draw(&gbuf);
    assert(g_calls == 1 && g_last_ext.width == 2 && g_last_ext.height == 2);
    for (int i = 0; i < 10; i++) emit_draw(&fwd);
    assert(g_calls == 2 && g_last_ext.width == 2 && g_last_ext.height == 1);
    for (int i = 0; i < 5; i++) emit_draw(&leaf);
    assert(g_calls == 3 && g_last_ext.width == 1 && g_last_ext.height == 1);
    for (int i = 0; i < 20; i++) emit_draw(&ui);
    assert(g_calls == 3); /* already 1x1 -> zero redundant calls */

    /* 3. CB reset / switch (vka_dyn_invalidate) must re-emit even if rate is unchanged */
    g_cb = (VkCommandBuffer)(uintptr_t)0x2000;
    VB.valid = VBC.valid = IB.valid = 1; g_pd[0].n = g_pd[1].n = 3;
    vka_dyn_invalidate();
    assert(!DY.valid && !VB.valid && !VBC.valid && !IB.valid && !g_pd[0].n && !g_pd[1].n);
    emit_draw(&ui);
    assert(g_calls == 4 && g_last_cb == g_cb && g_last_ext.width == 1 && g_last_ext.height == 1);
    emit_draw(&ui);
    assert(g_calls == 4);

    /* 4. Unfiltered mode (DM_VK_DYN_FILTER=0) emits every draw */
    g_dyn_filter = 0;
    emit_draw(&ui);
    emit_draw(&ui);
    assert(g_calls == 6);
    return 0;
}}
'''
        compile_and_run(code)


if __name__ == '__main__':
    unittest.main()
