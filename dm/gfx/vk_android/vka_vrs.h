// Universal hardware variable-rate shading (VK_KHR_fragment_shading_rate) and adaptive coarse shading
// (DM_VK_COARSE_SURFACES modes 0..3). Shared by device capability probing (vka_dev.c) and draw-time
// rate selection (vka_draw.c). Header-only so unit tests exercise the exact production logic.
#ifndef VKA_VRS_H
#define VKA_VRS_H
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

// Rate code c: log2(width) | (log2(height) << 4), matching nvn_coarse_rate:
//   0x00=1x1, 0x01=2x1, 0x02=4x1, 0x10=1x2, 0x11=2x2, 0x12=4x2, 0x20=1x4, 0x21=2x4, 0x22=4x4.
// Supported rate bitmask: bit (lh * 3 + lw) for fragment size (1 << lw) x (1 << lh), lw,lh in 0..2.
enum {
    VKA_VRS_1X1 = 0x00,
    VKA_VRS_2X1 = 0x01,
    VKA_VRS_1X2 = 0x10,
    VKA_VRS_2X2 = 0x11,
};

enum {
    VKA_VRS_TAKEN = 0,
    VKA_VRS_GAME,       // draw has game-requested NVN2 shading rate
    VKA_VRS_TARGET,     // no colour target, MSAA, or multi-viewport
    VKA_VRS_SMALL,      // render target below mode's minimum size
    VKA_VRS_DEPTH,      // no depth test (UI / HUD / post / 2D)
    VKA_VRS_WRITES,     // shader writes memory or storage images
    VKA_VRS_CUTS,       // shader discards (alpha-test foliage, hair, cutouts)
    VKA_VRS_OTHER,      // depth/stencil replace, per-sample, special raster, or unsupported rate
    VKA_VRS_REASONS
};

enum {
    VKA_VRS_MIN_W = 320,
    VKA_VRS_MIN_H = 180,
    VKA_VRS_ADAPT_MIN_W = 512,
    VKA_VRS_ADAPT_MIN_H = 288,
    VKA_VRS_ADAPT_2X1_AREA = 640u * 360u,
    VKA_VRS_ADAPT_2X2_AREA = 1280u * 720u,
};

static inline uint32_t vka_vrs_bit(unsigned lw, unsigned lh) {
    return (lw <= 2u && lh <= 2u) ? (1u << (lh * 3u + lw)) : 0u;
}

static inline int vka_vrs_log2_dim(uint32_t d) {
    return d == 1u ? 0 : d == 2u ? 1 : d == 4u ? 2 : -1;
}

static inline uint32_t vka_vrs_mask_for_samples(const uint32_t rates[4], uint32_t samples) {
    if (!rates) return 0u;
    if (samples <= 1u) return rates[0];
    if (samples == 2u) return rates[1];
    if (samples == 4u) return rates[2];
    if (samples == 8u) return rates[3];
    return vka_vrs_bit(0, 0);
}

// Build supported rate bitmask for one sample count bit from vkGetPhysicalDeviceFragmentShadingRatesKHR.
// Respects maxFragmentSize and maxFragmentSizeAspectRatio when non-zero; 1x1 is always included.
static inline uint32_t vka_vrs_mask_from_rates(const VkPhysicalDeviceFragmentShadingRateKHR *rates, uint32_t count,
                                               VkSampleCountFlagBits sample_bit, VkExtent2D max_size, uint32_t max_aspect) {
    uint32_t mask = vka_vrs_bit(0, 0);
    for (uint32_t i = 0; i < count; i++) {
        if (!(rates[i].sampleCounts & sample_bit)) continue;
        uint32_t w = rates[i].fragmentSize.width, h = rates[i].fragmentSize.height;
        int lw = vka_vrs_log2_dim(w), lh = vka_vrs_log2_dim(h);
        if (lw < 0 || lh < 0) continue;
        if (max_size.width && w > max_size.width) continue;
        if (max_size.height && h > max_size.height) continue;
        if (max_aspect && (w > h * max_aspect || h > w * max_aspect)) continue;
        mask |= vka_vrs_bit((unsigned)lw, (unsigned)lh);
    }
    return mask;
}

// Fallback bitmask when vkGetPhysicalDeviceFragmentShadingRatesKHR is unavailable or returns 0 entries:
// standard {1x1, 2x1, 1x2, 2x2} filtered by maxFragmentSize / maxFragmentSizeAspectRatio when reported.
static inline uint32_t vka_vrs_fallback_mask(VkExtent2D max_size, uint32_t max_aspect) {
    static const VkExtent2D std_rates[4] = {{1, 1}, {2, 1}, {1, 2}, {2, 2}};
    uint32_t mask = vka_vrs_bit(0, 0);
    for (unsigned i = 1; i < 4; i++) {
        uint32_t w = std_rates[i].width, h = std_rates[i].height;
        if (max_size.width && w > max_size.width) continue;
        if (max_size.height && h > max_size.height) continue;
        if (max_aspect && (w > h * max_aspect || h > w * max_aspect)) continue;
        mask |= vka_vrs_bit((unsigned)vka_vrs_log2_dim(w), (unsigned)vka_vrs_log2_dim(h));
    }
    return mask;
}

// Query hardware fragment shading rates via vkGetPhysicalDeviceFragmentShadingRatesKHR into out[0..3]
// (for 1, 2, 4, 8 samples), falling back to standard {2x1, 1x2, 2x2} checks when the query is absent.
static inline void vka_vrs_query_rates(PFN_vkGetPhysicalDeviceFragmentShadingRatesKHR query_fn, VkPhysicalDevice pd,
                                       const VkPhysicalDeviceFragmentShadingRatePropertiesKHR *props, uint32_t out[4]) {
    VkExtent2D max_size = props ? props->maxFragmentSize : (VkExtent2D){0, 0};
    uint32_t max_aspect = props ? props->maxFragmentSizeAspectRatio : 0u;
    VkPhysicalDeviceFragmentShadingRateKHR buf[64];
    uint32_t nr = 0;
    int got = 0;
    if (query_fn && !query_fn(pd, &nr, NULL) && nr > 0) {
        if (nr > 64u) nr = 64u;
        memset(buf, 0, nr * sizeof buf[0]);
        for (uint32_t i = 0; i < nr; i++) buf[i].sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_KHR;
        VkResult r = query_fn(pd, &nr, buf);
        got = (r == VK_SUCCESS || r == VK_INCOMPLETE) && nr > 0;
    }
    static const VkSampleCountFlagBits sb[4] = {
        VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_2_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_8_BIT
    };
    for (int i = 0; i < 4; i++) {
        out[i] = got ? vka_vrs_mask_from_rates(buf, nr, sb[i], max_size, max_aspect)
                     : (i == 0 ? vka_vrs_fallback_mask(max_size, max_aspect) : vka_vrs_bit(0, 0));
    }
}

// Clamp requested rate code c (lw | lh<<4) to a hardware-supported rate in mask that is never coarser
// in either axis (w <= lw && h <= lh), maximizing fragment area (w + h) and preferring the larger
// requested axis (or horizontal on a square tie). mask == 0 means unqueried (validates lw,lh <= 2 only).
static inline unsigned vka_vrs_clamp(unsigned c, uint32_t mask) {
    unsigned lw = c & 15u, lh = (c >> 4) & 15u;
    if (lw > 2u) lw = 2u;
    if (lh > 2u) lh = 2u;
    if (!mask) return lw | (lh << 4);
    if (mask & vka_vrs_bit(lw, lh)) return lw | (lh << 4);
    unsigned best_w = 0, best_h = 0, best_sum = 0;
    for (unsigned w = 0; w <= lw; w++) {
        for (unsigned h = 0; h <= lh; h++) {
            if (!(mask & vka_vrs_bit(w, h))) continue;
            unsigned sum = w + h;
            int better = sum > best_sum;
            if (!better && sum == best_sum && (w != best_w || h != best_h)) {
                if (lh > lw) better = h > best_h;
                else better = w > best_w;
            }
            if (better) { best_w = w; best_h = h; best_sum = sum; }
        }
    }
    return best_w | (best_h << 4);
}

static inline VkExtent2D vka_vrs_extent(unsigned c) {
    unsigned lw = c & 15u, lh = (c >> 4) & 15u;
    if (lw > 2u) lw = 2u;
    if (lh > 2u) lh = 2u;
    return (VkExtent2D){1u << lw, 1u << lh};
}

typedef struct {
    int mode;                   // DM_VK_COARSE_SURFACES (0=off, 1=2x1, 2=2x2, 3=adaptive)
    int game_rate;              // draw has non-1x1 game-requested shading rate palette
    int has_fs;                 // fragment shader bound and valid
    unsigned active_colors;     // count of bound colour attachments (R.cf[i] != VK_FORMAT_UNDEFINED)
    uint32_t width, height;     // R.full_w, R.full_h
    uint32_t samples;           // R.samples
    int vp_many;                // multi-viewport draw
    int depth_test;             // effective depth test enabled with depth attachment (DY.dt)
    int special_rast;           // custom sample positions, conservative raster, representative test, or per-sample shading
    int has_img_write;          // fragment shader binds storage image / image UBO / GMEM log
    int pixel_cuts;             // vka_shader_pixel_cuts(fs)
    int inactive_alpha_test;    // translator's F_ALPHA_TEST discard when alpha_func is disabled/ALWAYS
    uint32_t rate_mask;         // supported shading rate bitmask for this sample count (0 = unqueried)
} vka_vrs_draw;

// Phase 1 (cheap state & target filter before inspecting shader bindings / SPIR-V cuts):
// returns the clamped candidate rate with *why_out == VKA_VRS_TAKEN, or VKA_VRS_1X1 with the rejection reason.
static inline unsigned vka_vrs_prefilter(const vka_vrs_draw *in, int *why_out) {
    int why = VKA_VRS_OTHER;
    if (in->mode <= 0) { if (why_out) *why_out = VKA_VRS_OTHER; return VKA_VRS_1X1; }
    if (in->game_rate) { why = VKA_VRS_GAME; goto reject; }
    if (!in->has_fs || !in->active_colors || in->samples > 1u || in->vp_many) { why = VKA_VRS_TARGET; goto reject; }
    if (!in->depth_test) { why = VKA_VRS_DEPTH; goto reject; }
    if (in->special_rast) { why = VKA_VRS_OTHER; goto reject; }

    uint64_t area = (uint64_t)in->width * (uint64_t)in->height;
    unsigned want = VKA_VRS_1X1;
    if (in->mode == 1) {
        if (in->width < VKA_VRS_MIN_W || in->height < VKA_VRS_MIN_H) { why = VKA_VRS_SMALL; goto reject; }
        want = VKA_VRS_2X1;
    } else if (in->mode == 2) {
        if (in->width < VKA_VRS_MIN_W || in->height < VKA_VRS_MIN_H) { why = VKA_VRS_SMALL; goto reject; }
        want = VKA_VRS_2X2;
    } else {
        if (in->width < VKA_VRS_ADAPT_MIN_W || in->height < VKA_VRS_ADAPT_MIN_H || area < VKA_VRS_ADAPT_2X1_AREA) {
            why = VKA_VRS_SMALL;
            goto reject;
        }
        want = (in->active_colors >= 3u && area >= VKA_VRS_ADAPT_2X2_AREA) ? VKA_VRS_2X2 : VKA_VRS_2X1;
    }
    unsigned clamped = vka_vrs_clamp(want, in->rate_mask);
    if (!clamped) { why = VKA_VRS_OTHER; goto reject; }
    if (why_out) *why_out = VKA_VRS_TAKEN;
    return clamped;
reject:
    if (why_out) *why_out = why;
    return VKA_VRS_1X1;
}

// Phase 2 (shader-level filter after reading bindings and vka_shader_pixel_cuts):
// candidate is the non-zero clamped rate returned by vka_vrs_prefilter.
static inline unsigned vka_vrs_finish(const vka_vrs_draw *in, unsigned candidate, int *why_out) {
    int why = VKA_VRS_TAKEN;
    if (in->has_img_write) why = VKA_VRS_WRITES;
    else if (in->pixel_cuts == 255) why = VKA_VRS_OTHER;    // VKA_CUTS_ALL
    else if (in->pixel_cuts == 254) why = VKA_VRS_WRITES;   // VKA_CUTS_WRITE
    else if (in->pixel_cuts > in->inactive_alpha_test) why = VKA_VRS_CUTS;
    if (why_out) *why_out = why;
    return why == VKA_VRS_TAKEN ? candidate : VKA_VRS_1X1;
}

// Full single-call selector (convenience for callers / tests that already populated all fields).
static inline unsigned vka_vrs_select(const vka_vrs_draw *in, int *why_out) {
    int why = VKA_VRS_OTHER;
    unsigned c = vka_vrs_prefilter(in, &why);
    if (why == VKA_VRS_TAKEN) c = vka_vrs_finish(in, c, &why);
    if (why_out) *why_out = why;
    return c;
}
#endif
