#include "fixture.h"
#include "hle_nvnstate.c"
#include "hle_nvntex.c"
#include "hle_nvnpool.c"
#include "gpu/nvn_pools.c"
static int ounce;
int dm_sdk_ounce(void) { return ounce; }
uint64_t dm_guest_unmapped(uintptr_t a, size_t n) { return 0; }

static void texture_classes(void) {
    NVNdevice d = {0};
    NVNtextureBuilder b = {0};
    tex_t t = {0};
    const struct { NVNformat fmt; int normal, compressed, extended, ext_compressed; } cases[] = {
        {NVN_FORMAT_NONE,              0x100, 0x100, 0x300, 0x300},
        {NVN_FORMAT_RGBA8,             0x100, 0x108, 0x306, 0x308},
        {NVN_FORMAT_DEPTH32F,          0x100, 0x109, 0x306, 0x309},
        {NVN_FORMAT_STENCIL8,          0x102, 0x10a, 0x302, 0x30a},
        {NVN_FORMAT_DEPTH16,           0x101, 0x10b, 0x301, 0x30b},
        {NVN_FORMAT_DEPTH24_STENCIL8,  0x103, 0x10c, 0x303, 0x30c},
        {NVN_FORMAT_DEPTH32F_STENCIL8, 0x104, 0x10d, 0x304, 0x30d},
        {NVN_FORMAT_RGB_DXT1,          0x100, 0x100, 0x306, 0x306},
        {NVN_FORMAT_RGBA_ASTC_4x4,     0x100, 0x100, 0x306, 0x306},
    };
    for (int mode = 0; mode < 3; mode++) {
        ounce = mode != 0;
        int extended = mode == 1;
        ((dev_t_ *)&d)->flags = extended ? 0x10000 : 0x20000;
        h_nvnTextureBuilderSetDevice(&b, &d);
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            h_nvnTextureBuilderSetDefaults(&b);
            TB(&b)->d.format = cases[i].fmt;
            assert(h_nvnTextureBuilderGetStorageClass(&b) ==
                   (!ounce ? 0 : extended ? cases[i].extended : cases[i].normal));
            TB(&b)->d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE;
            int want = !ounce ? 0 : extended ? cases[i].ext_compressed : cases[i].compressed;
            assert(h_nvnTextureBuilderGetStorageClass(&b) == want);
            t.storage_extended = TB(&b)->storage_extended;
            t.d = TB(&b)->d;
            TB(&b)->d.target = NVN_TEXTURE_TARGET_BUFFER;
            assert(h_nvnTextureBuilderGetStorageClass(&b) == (ounce ? 0x100 : 0));
            assert(h_nvnTextureGetStorageClass((const NVNtexture *)&t) == want);
            t.d.flags |= NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET;
            assert(h_nvnTextureGetStorageClass((const NVNtexture *)&t) == (ounce ? 0x100 : 0));
        }
    }
}
static struct { const void *p; uint64_t n; } placed[16]; static int nplaced;
void mtl_pool_need(const void *p, uint64_t n, const char *why) { (void)why; placed[nplaced].p = p; placed[nplaced++].n = n; }

int main(int argc, char **argv) {
    if (argc == 1) { texture_classes(); return 0; }
    static uint8_t m[203][4096]; pool_t p[203];
    int live = atoi(argv[1]), named = atoi(argv[2]);
    g_shp_place = 0;
    for (int i = 0; i <= live; i++) p[i] = (pool_t){.mem = m[i], .size = sizeof m[i], .flags = NVN_MEMORY_POOL_FLAGS_SHADER_CODE};
    for (int i = 0; i < live; i++) shp_add(&p[i], i + 1);
    uint64_t a = (uintptr_t)m[0], b = (uintptr_t)m[1];
    // Neither program addresses nor textures count, even a texture in every pool.
    assert(shp_skip(SHK_ADDR, a, sizeof m[0]) && shp_skip(SHK_BUFOBJ, b + 256, 256));
    for (int i = 0; i < live; i++) assert(!shp_skip(SHK_TEX, (uintptr_t)m[i], sizeof m[i]));
    assert(!g_shp_data && shp_skip(SHK_ADDR, a, sizeof m[0]) && !nplaced);
    shp_bind_slow(SHK_SSBO, (uintptr_t)m[live], 16); assert(!nplaced && !g_shp_data);
    if (live == 8) {
        // Only the command's range goes in. The uniform bind in this pool still counts it just once.
        shp_bind_slow(SHK_REPORT, b + 512, 16);
        assert(nplaced == 1 && placed[0].p == m[1] + 512 && placed[0].n == 16);
    }
    for (int i = 0; i < named; i++) shp_bind_slow(SHK_UBO, (uintptr_t)m[i], 256);
    if (live == 7) { assert(g_shp_data && !shp_skip(SHK_ADDR, a, sizeof m[0])); return 0; }   // four of seven
    assert(!g_shp_data && shp_skip(SHK_ADDR, a, sizeof m[0]));
    if (live != 8) return 0;
    assert(nplaced == 5 && shp_skip(SHK_ADDR, (uintptr_t)m[6], sizeof m[6]));
    // Finalize takes one named pool out. Its replacement starts unnamed, so still four of eight.
    shp_del(&p[3]); shp_add(&p[8], 9);
    shp_bind_slow(SHK_COPY, (uintptr_t)m[4], 64);
    assert(!g_shp_data && nplaced == 6);
    // Four of seven after Finalize, but another command in a named pool does not recount.
    shp_del(&p[7]); shp_bind_slow(SHK_SSBO, b, 64); assert(!g_shp_data && nplaced == 7);
    shp_add(&p[7], 10);
    // Five of eight: every address taken, whole (including the buffer object), then the command's range.
    shp_bind_slow(SHK_MAP, (uintptr_t)m[8] + 128, 64);
    assert(g_shp_data && nplaced == 11 && placed[10].p == m[8] + 128 && placed[10].n == 64);
    assert(placed[7].p == m[0] && placed[8].p == m[1] && placed[9].p == m[6]);
    for (int i = 7; i < 10; i++) assert(placed[i].n == sizeof m[0]);
    // From now on every such pool goes in for its address, a new one too. The others are not placed again.
    shp_add(&p[3], 11); assert(!shp_skip(SHK_ADDR, (uintptr_t)m[3], sizeof m[3]) && !shp_skip(SHK_BUFOBJ, (uintptr_t)m[2], 64));
    shp_bind_slow(SHK_UBO, a, 256); assert(nplaced == 12 && placed[11].n == 256);
    return 0;
}
