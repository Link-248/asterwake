// A program's shader libraries made ahead (runtime/vulkan/vka_libsahead.h; vka_pso.c la_main, DM_VK_PSO_LIBS_AHEAD): the state they are made with comes from the
// pipeline keys met before, the pre-rasterization part last seen with the vertex shader and the fragment part last seen with the fragment shader, else the most
// frequent of each; nothing outside the two parts reaches the key; a program a pipeline already has is known
#include "vulkan/vka_libsahead.h"
#include "vulkan/vka_partshdr.h"
#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { RGBA8 = 37, RGBA16F = 97, D32 = 126 };

// A pipeline key with every field set, so a merge that leaks one shows
static vka_gkey full_key(uint8_t gl, uint32_t cfmt) {
    vka_gkey k; memset(&k, 0, sizeof k);
    k.cfmt[0] = cfmt; k.dfmt = D32; k.ncolor = 1; k.samples = 1; k.topo = 3; k.poly_mode = 0; k.depth_clamp = 1; k.a2c = 0; k.logic_en = 1; k.logic_op = 3;
    k.gl_depth = gl; k.fs_variant = 2; k.alpha_func = 5; k.gs_fx = 0; k.vin_u = 0x10; k.vin_s = 0x20;
    for (int i = 0; i < 5; i++) { k.tex_u[i] = 1ull << i; k.tex_s[i] = 1ull << (i + 8); }
    k.att[0].en = 1; k.att[0].mask = 0xf; k.vin_static = 1; k.va[0].used = 1; k.va[0].fmt = 100; k.vb[0].used = 1; k.vb[0].stride = 16;
    return k;
}

static void test_last_seen_donor(void) {
    vkla_state s; vkla_init(&s);
    uint64_t a[5] = {0xa1, 0xf1}, b[5] = {0xa2, 0xf2};
    vka_gkey ka = full_key(1, RGBA8), kb = full_key(0, RGBA16F);
    vkla_learn(&s, a, &ka, 1); vkla_learn(&s, b, &kb, 1);
    vka_gkey g;
    CHECK(vkla_guess(&s, 0xa1, 0xf2, 0, &g), "a donor for known shaders");
    CHECK(g.gl_depth == 1 && g.cfmt[0] == RGBA16F, "the vertex shader's pre-rasterization part and the fragment shader's fragment part (gl %u, cfmt %u)", g.gl_depth, g.cfmt[0]);
    vka_gkey kc = full_key(0, RGBA8); uint64_t c[5] = {0xa1, 0xf3};
    vkla_learn(&s, c, &kc, 1);
    CHECK(vkla_guess(&s, 0xa1, 0xf2, 0, &g) && g.gl_depth == 0, "the part last seen with the vertex shader wins over an earlier one");
    CHECK(vkla_prog_has(&s.known, a) && vkla_prog_has(&s.known, c), "learned programs are known");
    uint64_t d[5] = {0xa4, 0xf4}; vka_gkey kd = full_key(1, RGBA8);
    vkla_learn(&s, d, &kd, 0);
    CHECK(!vkla_prog_has(&s.known, d) && vkla_guess(&s, 0xa4, 0xf4, 0, &g) && g.gl_depth == 1, "learned without known: a donor, its program not known");
    free(s.pre_by_vs.e); free(s.fs_by_fs.e); free(s.known.k);
}

static void test_most_frequent_fallback(void) {
    vkla_state s; vkla_init(&s);
    vka_gkey g;
    CHECK(!vkla_guess(&s, 1, 2, 0, &g), "no record at all: no donor");
    vka_gkey k1 = full_key(1, RGBA8), k2 = full_key(0, RGBA16F);
    for (uint64_t i = 1; i <= 3; i++) { uint64_t key[5] = {0x100 + i, 0x200 + i}; vkla_learn(&s, key, &k2, 1); }
    uint64_t one[5] = {0x300, 0x400}; vkla_learn(&s, one, &k1, 1);   // seen last, but once
    CHECK(vkla_guess(&s, 0x999, 0x998, 0, &g), "unknown shaders take the most frequent parts");
    CHECK(g.gl_depth == 0 && g.cfmt[0] == RGBA16F, "the most frequent part, not the last one (gl %u, cfmt %u)", g.gl_depth, g.cfmt[0]);
    CHECK(vkla_guess(&s, 0x300, 0x998, 0, &g) && g.gl_depth == 1 && g.cfmt[0] == RGBA16F, "a known vertex shader with an unknown fragment shader mixes the two");
    free(s.pre_by_vs.e); free(s.fs_by_fs.e); free(s.known.k);
}

static void test_raster_flags(void) {
    vka_gkey k = full_key(1, RGBA8), m;
    vkla_pre p; vkla_fs f;
    // Shipped keys store depth clamp alone at byte 44.
    CHECK(k.raster_flags == 1 && !k.provoking_last, "legacy depth clamp selects the first vertex");
    vkla_fs_of(&k, &f);
    for (int depth = 1; depth >= 0; depth--) {
        k.depth_clamp = depth;
        for (int last = 0; last <= 1; last++) {
            unsigned flags = depth + 2 * last;
            k.provoking_last = last;
            CHECK(k.raster_flags == flags && ((const unsigned char *)&k)[44] == flags, "stored raster byte %u", flags);
            vkla_pre_of(&k, &p);
            CHECK(p.raster_flags == flags, "pre-raster flags %u", flags);
            vkla_merge(&p, &f, 1, &m);
            CHECK(m.raster_flags == flags && m.depth_clamp == depth && m.provoking_last == last, "merged raster flags %u", flags);
        }
    }
}

static void test_merge_keeps_only_the_parts(void) {
    vka_gkey k = full_key(1, RGBA8), m, want; vkla_pre p; vkla_fs f;
    vkla_pre_of(&k, &p); vkla_fs_of(&k, &f); vkla_merge(&p, &f, 1, &m);
    memset(&want, 0, sizeof want);
    memcpy(want.cfmt, k.cfmt, sizeof want.cfmt); want.dfmt = k.dfmt; want.sfmt = k.sfmt; want.ncolor = k.ncolor; want.samples = k.samples; want.depth_clamp = k.depth_clamp;
    want.a2c = k.a2c; want.gl_depth = k.gl_depth; want.fs_variant = k.fs_variant; want.alpha_func = k.alpha_func; want.gs_fx = k.gs_fx; want.vin_u = k.vin_u; want.vin_s = k.vin_s;
    want.poly_mode = k.poly_mode; memcpy(want.tex_u, k.tex_u, sizeof want.tex_u); memcpy(want.tex_s, k.tex_s, sizeof want.tex_s); want.vin_static = 1;
    CHECK(!memcmp(&m, &want, sizeof m), "the merged key holds the two parts and vin_static, nothing else");
    CHECK(m.topo == 0 && m.logic_en == 0 && m.att[0].en == 0 && m.va[0].used == 0 && m.vb[0].stride == 0, "topology, logic op, blend and vertex input stay zero");
}

static void test_tally_cap(void) {
    vkla_tally *t = calloc(1, sizeof *t); t->vsize = sizeof(vkla_pre);
    vkla_pre p; memset(&p, 0, sizeof p);
    for (int i = 0; i < VKLA_TALLY_CAP; i++) { p.vin_u = (uint32_t)i; vkla_tally_add(t, &p); }
    p.vin_u = 7; vkla_tally_add(t, &p);
    CHECK(t->n == VKLA_TALLY_CAP && t->over == 0, "the cap's worth of distinct parts kept");
    p.vin_u = 100000; vkla_tally_add(t, &p); vkla_tally_add(t, &p); vkla_tally_add(t, &p);
    CHECK(t->n == VKLA_TALLY_CAP && t->over == 3, "past the cap a new part is not counted (%d kept, %llu over)", t->n, (unsigned long long)t->over);
    vkla_pre b; memcpy(&b, vkla_tally_best(t), sizeof b);
    CHECK(b.vin_u == 7, "the most frequent stays one of those kept (%u)", b.vin_u);
    free(t);
}

static void test_known_programs(void) {
    vkla_progs s; memset(&s, 0, sizeof s);
    uint64_t a[5] = {1, 2, 0, 0, 0}, b[5] = {1, 2, 0, 0, 3}, z[5] = {0};
    CHECK(!vkla_prog_has(&s, a), "an empty set has nothing");
    CHECK(vkla_prog_add(&s, a) && vkla_prog_has(&s, a), "added, then had");
    CHECK(!vkla_prog_has(&s, b), "another geometry shader is another program");
    vkla_prog_add(&s, a);
    CHECK(s.n == 1, "added twice, kept once");
    CHECK(vkla_prog_add(&s, z) && !vkla_prog_has(&s, z) && s.n == 1, "no stage at all is never a program");
    for (uint64_t i = 0; i < 5000; i++) { uint64_t k[5] = {i + 10, i * 3 + 1, 0, 0, i & 7}; vkla_prog_add(&s, k); }
    int all = 1; for (uint64_t i = 0; i < 5000; i++) { uint64_t k[5] = {i + 10, i * 3 + 1, 0, 0, i & 7}; all &= vkla_prog_has(&s, k); }
    CHECK(all && s.n == 5001 && vkla_prog_has(&s, a), "grown past its first table, every program still found (%zu)", s.n);
    free(s.k);
}

// The shader parts store's head: byte for byte what builds up to Dev 776 wrote, so parts made before play stay found
static void test_parts_header(void) {
    uint8_t uuid[16] = {1, 2, 3}, want[40] = {'N', 'X', 'V', 'K', 'P', 'T', '0', '2', 1, 2, 3}; vkpt_hdr h;
    uint32_t size = sizeof(vka_gkey), layout = vka_pw_layout();
    memcpy(want + 32, &size, 4); memcpy(want + 36, &layout, 4);
    vkpt_header(&h, uuid);
    CHECK(sizeof h == sizeof want && !memcmp(&h, want, sizeof want), "magic, driver UUID, key size, key layout");
    vkpt_hdr old = h; old.options = 77; CHECK(vkpt_same(old, &h), "a store made with other compile options is kept and tried");
    old.layout++; CHECK(!vkpt_same(old, &h), "another key layout is another store");
    CHECK(!vkpt_tu_debug(NULL) && !vkpt_tu_debug("forcecb,no_eocb_clean,no_tess_gmem,no_copy_batch,no_pipeline_draw_state") && !vkpt_tu_debug("nocb"),
          "driver flags that act only while commands are recorded leave the stored parts valid");
    CHECK(vkpt_tu_debug("fp16") == vka_pw_fnv("fp16", 4, VKA_PW_FNV0) && vkpt_tu_debug("forcecb,fp16,no_copy_batch") == vkpt_tu_debug("fp16"),
          "fp16 keeps the hash it had, with or without them");
    CHECK(vkpt_tu_debug("nocbx") && vkpt_tu_debug("fp16,nir") != vkpt_tu_debug("fp16"), "any other flag makes other parts");
}

int main(void) {
    test_last_seen_donor();
    test_most_frequent_fallback();
    test_raster_flags();
    test_merge_keeps_only_the_parts();
    test_tally_cap();
    test_known_programs();
    test_parts_header();
    if (g_fail) { printf("t_android_libsahead: %d failures\n", g_fail); return 1; }
    printf("t_android_libsahead: ok\n");
    return 0;
}
