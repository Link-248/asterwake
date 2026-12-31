// Textures, one part: the console's formats as Vulkan has them, and the view formats learned while playing
#if defined(__ANDROID__)
#include "vka_tex_parts.h"

// ---------- Formats ----------
typedef struct { VkFormat vk; uint8_t kind, srgb; } fmt_ent;
static fmt_ent fmt_ent_of(int f) {
#define C(v) (fmt_ent){VK_FORMAT_##v, 0, 0}
#define U(v) (fmt_ent){VK_FORMAT_##v, 1, 0}
#define S(v) (fmt_ent){VK_FORMAT_##v, 2, 0}
#define SRGB(v) (fmt_ent){VK_FORMAT_##v, 0, 1}
    if (f >= 0x79 && f <= 0x86) return (fmt_ent){(VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * (f - 0x79)), 0, 0};   // the 14 ASTC block sizes are in the same order in both enums
    if (f >= 0x87 && f <= 0x94) return (fmt_ent){(VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * (f - 0x87)), 0, 1};
    switch (f) {
    case 0x01: case 0x51: case 0x52: return f == 0x01 ? C(R8_UNORM) : f == 0x51 ? U(R8_UINT) : S(R8_SINT);
    case 0x02: return C(R8_SNORM); case 0x03: return U(R8_UINT); case 0x04: return S(R8_SINT);
    case 0x05: return C(R16_SFLOAT); case 0x06: return C(R16_UNORM); case 0x07: return C(R16_SNORM); case 0x08: case 0x53: return U(R16_UINT); case 0x09: case 0x54: return S(R16_SINT);
    case 0x0A: return C(R32_SFLOAT); case 0x0B: case 0x55: return U(R32_UINT); case 0x0C: case 0x56: return S(R32_SINT);
    case 0x0D: return C(R8G8_UNORM); case 0x0E: return C(R8G8_SNORM); case 0x0F: case 0x57: return U(R8G8_UINT); case 0x10: case 0x58: return S(R8G8_SINT);
    case 0x11: return C(R16G16_SFLOAT); case 0x12: return C(R16G16_UNORM); case 0x13: return C(R16G16_SNORM); case 0x14: case 0x59: return U(R16G16_UINT); case 0x15: case 0x5A: return S(R16G16_SINT);
    case 0x16: return C(R32G32_SFLOAT); case 0x17: case 0x5B: return U(R32G32_UINT); case 0x18: case 0x5C: return S(R32G32_SINT);
    case 0x22: return C(R32G32B32_SFLOAT); case 0x23: case 0x61: return U(R32G32B32_UINT); case 0x24: case 0x62: return S(R32G32B32_SINT);
    case 0x25: case 0x6D: return C(R8G8B8A8_UNORM); case 0x26: case 0x6E: return C(R8G8B8A8_SNORM); case 0x27: case 0x6F: case 0x63: return U(R8G8B8A8_UINT); case 0x28: case 0x70: case 0x64: return S(R8G8B8A8_SINT);
    case 0x29: case 0x71: return C(R16G16B16A16_SFLOAT); case 0x2A: case 0x72: return C(R16G16B16A16_UNORM); case 0x2B: case 0x73: return C(R16G16B16A16_SNORM);
    case 0x2C: case 0x74: case 0x65: return U(R16G16B16A16_UINT); case 0x2D: case 0x75: case 0x66: return S(R16G16B16A16_SINT);
    case 0x2E: case 0x76: return C(R32G32B32A32_SFLOAT); case 0x2F: case 0x77: case 0x67: return U(R32G32B32A32_UINT); case 0x30: case 0x78: case 0x68: return S(R32G32B32A32_SINT);
    case 0x31: return (fmt_ent){VK_FORMAT_S8_UINT, 4, 0};
    case 0x32: return (fmt_ent){VK_FORMAT_D16_UNORM, 3, 0};
    case 0x33: return (fmt_ent){VK_FORMAT_X8_D24_UNORM_PACK32, 3, 0};
    case 0x34: return (fmt_ent){VK_FORMAT_D32_SFLOAT, 3, 0};
    case 0x35: return (fmt_ent){VK_FORMAT_D24_UNORM_S8_UINT, 5, 0};
    case 0x36: return (fmt_ent){VK_FORMAT_D32_SFLOAT_S8_UINT, 5, 0};
    case 0x37: case 0x38: return SRGB(R8G8B8A8_UNORM);
    case 0x39: return C(A4B4G4R4_UNORM_PACK16);   // Maxwell's packed formats start with R in the low bits
    case 0x3A: case 0x3B: return feats(VK_FORMAT_A1B5G5R5_UNORM_PACK16) ? C(A1B5G5R5_UNORM_PACK16) : C(A1R5G5B5_UNORM_PACK16);   // (a driver without it: red and blue exchanged by the sampled view, view_of)
    case 0x96: case 0x97: return C(A1R5G5B5_UNORM_PACK16); case 0x98: return C(R5G5B5A1_UNORM_PACK16);
    case 0x3C: return C(B5G6R5_UNORM_PACK16); case 0x95: return C(R5G6B5_UNORM_PACK16);
    case 0x3D: return C(A2B10G10R10_UNORM_PACK32); case 0x3E: case 0x6B: return U(A2B10G10R10_UINT_PACK32); case 0x69: return C(A2B10G10R10_SNORM_PACK32); case 0x6A: case 0x6C: return S(A2B10G10R10_SINT_PACK32);
    case 0x3F: return C(B10G11R11_UFLOAT_PACK32); case 0x40: return C(E5B9G9R9_UFLOAT_PACK32);
    case 0x41: return C(BC1_RGB_UNORM_BLOCK); case 0x42: return C(BC1_RGBA_UNORM_BLOCK); case 0x43: return C(BC2_UNORM_BLOCK); case 0x44: return C(BC3_UNORM_BLOCK);
    case 0x45: return SRGB(BC1_RGB_UNORM_BLOCK); case 0x46: return SRGB(BC1_RGBA_UNORM_BLOCK); case 0x47: return SRGB(BC2_UNORM_BLOCK); case 0x48: return SRGB(BC3_UNORM_BLOCK);
    case 0x49: return C(BC4_UNORM_BLOCK); case 0x4A: return C(BC4_SNORM_BLOCK); case 0x4B: return C(BC5_UNORM_BLOCK); case 0x4C: return C(BC5_SNORM_BLOCK);
    case 0x4D: return C(BC7_UNORM_BLOCK); case 0x4E: return SRGB(BC7_UNORM_BLOCK); case 0x4F: return C(BC6H_SFLOAT_BLOCK); case 0x50: return C(BC6H_UFLOAT_BLOCK);
    case 0x99: case 0x9A: return C(B8G8R8A8_UNORM); case 0x9B: case 0x9C: return SRGB(B8G8R8A8_UNORM);
    case 0x9D: return C(BC1_RGB_UNORM_BLOCK); case 0x9E: return C(BC2_UNORM_BLOCK); case 0x9F: return SRGB(BC1_RGB_UNORM_BLOCK); case 0xA0: return SRGB(BC2_UNORM_BLOCK);
    case 0xA1: return S(R32G32_SINT); case 0xA2: return U(R32G32_UINT);   // R64I, R64UI: the console's texture unit reads them as two 32-bit words too; an atomic view is R64_UINT (id_view_ex)
    }
#undef C
#undef U
#undef S
#undef SRGB
    return (fmt_ent){VK_FORMAT_UNDEFINED, 0, 0};
}
VkFormat srgb_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB; case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK: return VK_FORMAT_BC1_RGB_SRGB_BLOCK; case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case VK_FORMAT_BC2_UNORM_BLOCK: return VK_FORMAT_BC2_SRGB_BLOCK; case VK_FORMAT_BC3_UNORM_BLOCK: return VK_FORMAT_BC3_SRGB_BLOCK; case VK_FORMAT_BC7_UNORM_BLOCK: return VK_FORMAT_BC7_SRGB_BLOCK;
    default: return f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK ? (VkFormat)(f + 1) : f;
    }
}
VkFormat raw_unorm_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return f;
    }
}
VkFormatFeatureFlags feats(VkFormat f) {
    static struct { VkFormat f; VkFormatFeatureFlags ff; } cache[128]; static int n; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n; i++) if (cache[i].f == f) { VkFormatFeatureFlags ff = cache[i].ff; pthread_mutex_unlock(&mu); return ff; }
    VkFormatProperties p; vk.vkGetPhysicalDeviceFormatProperties(V.pd, f, &p);
    if (n < 128) cache[n++].f = f, cache[n - 1].ff = p.optimalTilingFeatures;
    pthread_mutex_unlock(&mu);
    return p.optimalTilingFeatures;
}
// A direct buffer view needs the raw texel format and bufferFeatures.
// Its format may have no optimal image features at all. Keep the result
// per NVN format so repeated bindings do not query the driver.
VkFormatFeatureFlags vka_texel_format(int nf, vka_fmt *o) {
    typedef struct { vka_fmt fmt; VkFormatFeatureFlags features; } entry;
    static entry memo[512];
    static _Atomic uint8_t state[512];
    *o = (vka_fmt){0};
    if ((unsigned)nf >= 512) return 0;
    if (atomic_load_explicit(&state[nf], memory_order_acquire) == 2) {
        *o = memo[nf].fmt;
        return memo[nf].features;
    }
    fmt_ent e = fmt_ent_of(nf);
    int bw, bh, bpb = nvn_fmt_bpb(nf, &bw, &bh);
    VkFormatProperties p = {0};
    if (e.vk && bpb && bw == 1 && bh == 1 && e.kind < 3) {
        *o = (vka_fmt){e.vk, e.vk, e.kind, 0, (uint8_t)bpb, 1, 1};
        vk.vkGetPhysicalDeviceFormatProperties(V.pd, e.vk, &p);
        // seg_buffer carries both texel usages and the view inherits them.
        // Admit a buffer-only format only when both are advertised.
        VkFormatFeatureFlags both = VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT | VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
        if (!(p.optimalTilingFeatures & (VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) &&
            (p.bufferFeatures & both) != both) p.bufferFeatures = 0;
    }
    uint8_t empty = 0;
    if (atomic_compare_exchange_strong(&state[nf], &empty, 1)) {
        memo[nf] = (entry){*o, p.bufferFeatures};
        atomic_store_explicit(&state[nf], 2, memory_order_release);
    }
    return p.bufferFeatures;
}

static int fmt_of_slow(int nf, vka_fmt *o);
// By NVN format, answered once (the draws ask for every target and texture view: ~3% of the replay thread in format lookups and the feature cache's lock)
int vka_fmt_of(int nf, vka_fmt *o) {
    static _Atomic uint8_t st[512]; static vka_fmt memo[512];   // st: 0 unknown, 1 has a format (memo), 2 none
    if (nf >= 0 && nf < 512) {
        int k = atomic_load_explicit(&st[nf], memory_order_acquire);
        if (k == 1) { *o = memo[nf]; return 1; }
        if (k == 2) return 0;
        vka_fmt f; int ok = fmt_of_slow(nf, &f);
        if (ok) { memo[nf] = f; *o = f; }
        atomic_store_explicit(&st[nf], ok ? 1 : 2, memory_order_release);
        return ok;
    }
    return fmt_of_slow(nf, o);
}
static int fmt_of_slow(int nf, vka_fmt *o) {
    fmt_ent e = fmt_ent_of(nf); int bw, bh, bpb = nvn_fmt_bpb(nf, &bw, &bh);
    if (e.vk == VK_FORMAT_D24_UNORM_S8_UINT && !(feats(e.vk) & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) e.vk = VK_FORMAT_D32_SFLOAT_S8_UINT;
    if (e.vk == VK_FORMAT_X8_D24_UNORM_PACK32 && !(feats(e.vk) & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) e.vk = VK_FORMAT_D32_SFLOAT;
    if (e.vk == VK_FORMAT_UNDEFINED || !bpb || !(feats(e.vk) & (VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))) {
        static uint64_t logged[4]; unsigned b = (unsigned)nf & 255;
        if (!(__atomic_fetch_or(&logged[b >> 6], 1ull << (b & 63), __ATOMIC_RELAXED) >> (b & 63) & 1)) VRED("NVN format %#x has no Vulkan format on this device (VkFormat %d)", nf, e.vk);
        return 0;
    }
    *o = (vka_fmt){e.vk, e.srgb ? srgb_twin(e.vk) : e.vk, e.kind, e.srgb, (uint8_t)bpb, (uint8_t)bw, (uint8_t)bh};
    return 1;
}

uint64_t vka_n_bar;   // full barriers recorded (vka_exec.c replay statistics)
// DM_VK_XP_TS=mask (experiment, live): a bottom-of-pipe timestamp (Turnip: a wait for idle) at chosen sites, to find which one the Turnip LRZ hang needs
// (docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"): 1 after a pass end's barrier, 2 at an upload batch's end, 4 before a depth pass begins,
// 8 after every other full barrier
void vka_xp_ts(VkCommandBuffer cb, int site) {
    static PFN_vkCmdWriteTimestamp wr; static PFN_vkCmdResetQueryPool rs; static VkQueryPool qp; static int ok = -1; static _Atomic uint32_t qi;
    if (!(VKA_ENV("DM_VK_XP_TS", 0) & site) || !cb) return;
    if (ok < 0) {
        ok = 0; wr = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp"); rs = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
        PFN_vkCreateQueryPool cr = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
        VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 4096};
        if (wr && rs && cr && !cr(V.dev, &ci, NULL, &qp)) ok = 1; else VRED("DM_VK_XP_TS: no timestamp query pool");
    }
    if (!ok) return;
    uint32_t q = atomic_fetch_add(&qi, 1) % 4096;
    if (cb == vka_rp_cb()) vka_enc_sync();
    rs(cb, qp, q, 1); wr(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, q);
}
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) {
    vka_n_bar++;
    { extern uint64_t vka_disp_cleared; VkCommandBuffer p = cb; if (cb && atomic_compare_exchange_strong(&vka_disp_pend, &p, VK_NULL_HANDLE)) vka_disp_cleared++; }   // this barrier also orders the dispatches before it (vka_disp_settle)
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    if (vka_gp_active) vka_gp_mark(cb, file, line);
    vka_xp_ts(cb, 8);
}
void vka_img_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
        .subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// ---------- Learned view formats ----------
// Textures of one memory and shape share one image (same_shape) when the image's format list takes their formats: content passes between them through it, whatever the
// operation (draws, copies, clears, presents, write-back). Images keep Adreno's compression with a short format list (own format, sRGB twin) instead of a bare
// MUTABLE_FORMAT, and an image cannot take a new format once made, so the formats are learned: a texture of another format over the memory (same_shape), or a view asked
// in a format outside the list (vka_view: a texture view's own format), records the pair (image format, other format, size), and every image made from then on with that
// format and size takes the other format in its list (MUTABLE_FORMAT; that image loses UBWC). The pairs are kept in $DM_TEMP/vk_view_formats.txt, so the next run makes
// the image right from its first use. Meanwhile the texture gets its own image (same_shape), and a view keeps the fallback to the image's own format ([RED]) for the life
// of an image made before the pair was learned (its views are in use; replacing it would mean rebinding every view and descriptor); so it stays in a run without DM_TEMP,
// once the table is full (256 pairs) or with 4 formats learned for that image format and size (VL_PER_IMAGE).
// A pair is taken (learned, or read from the file) only when both formats are uncompressed colour formats (kind 0) of one texel size: a format list may hold only formats
// compatible with the image's, and a bad pair in the file (an older build's, a hand edit) would break that rule on every image of its format in every run. The file is
// written whole (a temporary file renamed over it), so a run that ends while writing leaves the old one. DM_VK_VIEW_LEARN=0: nothing learned or read (views in the image's
// own format, as before)
typedef struct { VkFormat a, b; uint32_t w, h; } vlearn;
enum { NVL = 256 };
static vlearn g_vl[NVL];
static int g_nvl, g_vl_loaded;
static char g_vl_path[1024];
pthread_mutex_t g_vlmu = PTHREAD_MUTEX_INITIALIZER;
static int vl_bytes(VkFormat v) {   // bytes per texel of an uncompressed colour (kind 0..2) format of the textures (an image's own format or its sRGB view format), else 0
    for (int nf = 1; nf < 0x100; nf++) {
        fmt_ent e = fmt_ent_of(nf); int bw = 0, bh = 0, bpb;
        if (e.vk == VK_FORMAT_UNDEFINED || !(e.vk == v || (e.srgb && srgb_twin(e.vk) == v) || raw_unorm_twin(e.vk) == v)) continue;
        return e.kind <= 2 && (bpb = nvn_fmt_bpb(nf, &bw, &bh)) && bw == 1 && bh == 1 ? bpb : 0;
    }
    return 0;
}
int vl_pair_ok(VkFormat a, VkFormat b) {
    int n = vl_bytes(a);
    // A wide reduction views two 32-bit words as a single atomic texel. R64_UINT is a Vulkan-only view format,
    // so it has no NVN texture entry. Check the current device when loading a pair saved on another driver too.
    if (b == VK_FORMAT_R64_UINT) return V.image_atomic64 && n == 8;
    return n && a != b && n == vl_bytes(b);
}
static void vl_save(void) {   // caller holds g_vlmu
    if (!g_vl_path[0]) return;
    char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.%d.tmp", g_vl_path, (int)getpid());
    FILE *f = fopen(tmp, "we"); if (!f) { VRED("learned view formats: cannot write %s (errno %d): the pairs learned now are not kept", tmp, errno); return; }
    for (int i = 0; i < g_nvl; i++) fprintf(f, "%u %u %u %u\n", (unsigned)g_vl[i].a, (unsigned)g_vl[i].b, g_vl[i].w, g_vl[i].h);
    int bad = fflush(f) != 0 || ferror(f); bad |= fclose(f) != 0;
    if (bad || rename(tmp, g_vl_path)) { VRED("learned view formats: cannot write %s (errno %d): the pairs learned now are not kept", g_vl_path, errno); unlink(tmp); }
}
static void vl_load(void) {   // caller holds g_vlmu
    if (g_vl_loaded) return; g_vl_loaded = 1;
    const char *t = getenv("DM_TEMP"); if (!t || !*t) return;
    snprintf(g_vl_path, sizeof g_vl_path, "%s/vk_view_formats.txt", t);
    FILE *f = fopen(g_vl_path, "re"); if (!f) return;
    char ln[128]; int dropped = 0;
    while (g_nvl < NVL && fgets(ln, sizeof ln, f)) {
        unsigned a, b, w, h; char more;
        if (sscanf(ln, "%u %u %u %u %c", &a, &b, &w, &h, &more) != 4 || (!w) != (!h) || !vl_pair_ok((VkFormat)a, (VkFormat)b)) { dropped++; continue; }
        int dup = 0, same = 0;
        for (int i = 0; i < g_nvl; i++) { dup |= g_vl[i].a == (VkFormat)a && g_vl[i].b == (VkFormat)b && g_vl[i].w == w && g_vl[i].h == h; same += g_vl[i].a == (VkFormat)a && g_vl[i].w == w && g_vl[i].h == h; }
        if (dup || same >= VL_PER_IMAGE) { dropped++; continue; }
        g_vl[g_nvl++] = (vlearn){(VkFormat)a, (VkFormat)b, w, h};
    }
    fclose(f);
    if (g_nvl || dropped) VLOGQ(tex, "learned view formats %s: %d pairs (images of those formats and sizes take the second format in their format list)%s", g_vl_path, g_nvl,
                               dropped ? "; dropped lines that are not a pair of uncompressed colour formats of one texel size, duplicates and those past 4 for one format and size (the file is written again without them)" : "");
    if (dropped) vl_save();
}
// img: the texture has image intent (NVN_TEXTURE_FLAGS_IMAGE, or bound to an image slot): it also takes the pairs learned from shader-image views, which are kept for every
// size (w = h = 0 in the table). Those come from a texture view in another format of the same texel size that a compute pass binds as a storage image (Ocarina of Time binds
// its RGBA8, R11G11B10 and RGB9E5 targets as r32ui images for atomics and packed writes), and dynamic resolution gives the target a new size every few frames: a pair keyed
// by the size missed at each one, and the pass read and wrote through the target's own format (or nothing)
int vl_formats(VkFormat a, uint32_t w, uint32_t h, int img, VkFormat *out, int max) {   // caller holds g_vlmu
    int lm = VKA_ENV("DM_VK_VIEW_LEARN", 1);   // (2: the shader-image pairs alone)
    if (!lm) return 0;
    vl_load(); int n = 0;
    for (int i = 0; i < g_nvl && n < max; i++) if (g_vl[i].a == a && ((lm != 2 && g_vl[i].w == w && g_vl[i].h == h) || (img && !g_vl[i].w && !g_vl[i].h))) { int dup = 0; for (int k = 0; k < n; k++) dup |= out[k] == g_vl[i].b; if (!dup) out[n++] = g_vl[i].b; }   // (vl_learn and vl_load keep at most VL_PER_IMAGE a format and size)
    return n;
}
int vl_learn(VkFormat a, VkFormat b, uint32_t w, uint32_t h) {   // caller holds g_vlmu; 1 = new
    int lm = VKA_ENV("DM_VK_VIEW_LEARN", 1);
    if (!lm || (lm == 2 && (w || h)) || !vl_pair_ok(a, b)) return 0;
    vl_load();
    int same = 0;
    for (int i = 0; i < g_nvl; i++) { if (g_vl[i].a == a && g_vl[i].b == b && g_vl[i].w == w && g_vl[i].h == h) return 0; same += g_vl[i].a == a && g_vl[i].w == w && g_vl[i].h == h; }
    if (g_nvl == NVL || same >= VL_PER_IMAGE) {
        static int nr; if (nr++ < 4) VRED("learned view formats: VkFormat %d as a view of VkFormat %d (%ux%u) not learned: %s", b, a, w, h, same >= VL_PER_IMAGE ? "that image format and size has 4 already" : "the table is full (256 pairs)");
        return 0;
    }
    g_vl[g_nvl++] = (vlearn){a, b, w, h};
    vl_save();
    return 1;
}
#endif
