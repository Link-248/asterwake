// The Android Vulkan replay's shader library reader and binding walker (runtime/vulkan/vka_shlib.c, vka_bind.c), on the Mac: a library built here by hand (header checks,
// lookups, a raw and a zstd module, refusals), the walker against hand-made NVN state, and, when it is on this machine, the real Donkey Kong Bananza library: every entry's
// records walked, modules decompressed. The real library is game-derived and private: DM_VK_SHLIB=<path to dmsh_vk.lib> names it (the work folder's
// android-shaders/lib/v-<DM_SHADERS_VERSION>/dmsh_vk.lib); without it that part is skipped. DM_VK_SHLIB_ALL=1 decompresses every module (about 1.7 GB of SPIR-V) instead of a sample
#include "vulkan/vka_shlib.h"
#include "vulkan/vka_bind.h"
#include "vulkan/vka_gml.h"
#include "vulkan/vka_mixed_binding.h"
#include "versions.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---------- A library made here ----------
static const uint8_t ZMOD[] = {   // zstd -19 of 64 words: the SPIR-V header (0x07230203, 0x00010300, 0, 1, 0), then 3 i for i < 59
    0x28,0xb5,0x2f,0xfd,0x64,0x00,0x00,0xad,0x03,0x00,0x22,0x0f,0x1b,0x1c,0x50,0xdb,0x66,0x50,0xd7,0x75,0x5d,0xd7,0x75,0x5d,0xd7,0x75,0x5d,0xd7,0x75,0x5d,0xd7,0x75,0x5d,0xd7,
    0xeb,0xbe,0xef,0xfb,0x09,0x52,0xcb,0x14,0xdf,0x5d,0xf7,0xdc,0x71,0xbf,0xdd,0xf6,0xda,0x69,0x9f,0x5d,0xf6,0xd8,0x61,0x7f,0xdd,0xf5,0xd6,0x59,0x5f,0x5d,0xf5,0xd4,0x51,0x3f,
    0xdd,0xf4,0xd2,0x49,0x1f,0x5d,0xf4,0xd0,0x41,0xff,0xdc,0xf3,0xce,0x39,0xdf,0x5c,0xf3,0xcc,0x31,0xbf,0xdc,0xf2,0xca,0x29,0x9f,0x5c,0xf2,0xc8,0x21,0x7f,0xdc,0xf1,0xc6,0x17,
    0x57,0x3c,0x71,0xc4,0x0f,0x37,0xbc,0x70,0xc2,0x07,0x0f,0xfc,0xeb,0xf5,0xbe,0x02,0x06,0xe0,0x0b,0x02,0x00,0x60,0xb1,0x05,0xb8,0x26,0xcc,0x02,0x7b};

typedef struct { uint8_t *p; size_t n; } img_t;
static void put_str(char f[16], const char *s) { memset(f, 0, 16); memcpy(f, s, strlen(s) < 16 ? strlen(s) : 16); }
static img_t make_lib(void) {
    enum { NE = 2, NB = 3, NM = 2 };
    size_t eo = 128, bo = eo + NE * 64, mo = bo + NB * 24, blo = (mo + NM * 16 + 15) & ~(size_t)15;
    size_t raw = 20, zo = 32, c1o = (zo + sizeof ZMOD + 15) & ~(size_t)15, blob = c1o + 16;
    img_t L = {calloc(1, blo + blob), blo + blob};
    dmsh_vk_header *h = (dmsh_vk_header *)L.p;
    h->magic = DMSH_VK_LIB_MAGIC; h->version = DMSH_VK_LIB_VERSION;
    put_str(h->shaders, DM_SHADERS_VERSION); put_str(h->game, "0100000000001000"); put_str(h->inputs, "test");
    h->entry_count = NE; h->entry_off = (uint32_t)eo; h->bind_count = NB; h->bind_off = (uint32_t)bo; h->mod_count = NM; h->mod_off = (uint32_t)mo; h->blob_off = blo; h->blob_size = blob;
    dmsh_vk_entry *e = (dmsh_vk_entry *)(L.p + eo);
    e[0] = (dmsh_vk_entry){.key = 0x0011223344556677ull, .stage = DMSH_VK_STAGE_VS, .mod_count = 1, .mod = 0, .bind = 0, .bind_count = 1, .vin_mask = 3, .flags = DMSH_VK_F_GL_DEPTH};
    e[1] = (dmsh_vk_entry){.key = 0xa011223344556677ull, .stage = DMSH_VK_STAGE_FS, .mod_count = 1, .mod = 1, .bind = 1, .bind_count = 2, .c1_off = (uint32_t)c1o, .c1_len = 16, .fout_mask = 1};
    dmsh_vk_bind *b = (dmsh_vk_bind *)(L.p + bo);
    b[0] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_CBUF, .desc = 6, .binding = 0, .count = 1, .reg = 0, .soff = 0xFFFF};
    b[1] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 4 * 64, .count = 1, .reg = 1, .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 1, .dim = 1, .soff = 0};
    b[2] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_C1, .desc = 6, .binding = 4 * 64 + 1, .count = 1, .reg = -1, .soff = 0xFFFF};
    dmsh_vk_module *m = (dmsh_vk_module *)(L.p + mo);
    m[0] = (dmsh_vk_module){.off = 0, .size = (uint32_t)raw, .stored = (uint32_t)raw, .codec = DMSH_VK_CODEC_RAW};
    m[1] = (dmsh_vk_module){.off = (uint32_t)zo, .size = 256, .stored = sizeof ZMOD, .codec = DMSH_VK_CODEC_ZSTD};
    uint32_t hdr[5] = {0x07230203u, 0x00010300u, 0, 1, 0}; memcpy(L.p + blo, hdr, sizeof hdr);
    memcpy(L.p + blo + zo, ZMOD, sizeof ZMOD);
    for (int i = 0; i < 16; i++) L.p[blo + c1o + i] = (uint8_t)(0x40 + i);
    return L;
}

static void test_made(void) {
    img_t I = make_lib(); vka_shlib L; char err[256];
    CHECK(vka_shlib_check(&L, I.p, I.n, DM_SHADERS_VERSION, "0100000000001000", NULL, err, sizeof err), "made library refused: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n, "000000000000", NULL, NULL, err, sizeof err) && strstr(err, "shaders version"), "version mismatch: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n, DM_SHADERS_VERSION, "040074A01BF12000", NULL, err, sizeof err) && strstr(err, "game"), "game mismatch: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n - 1, NULL, NULL, NULL, err, sizeof err), "a cut file passed");
    // Another version is taken by the ABI its header records (an older library while the delta update runs), only with that exact ABI; one without the field never
    dmsh_vk_header *H = (dmsh_vk_header *)I.p;
    CHECK(!vka_shlib_check(&L, I.p, I.n, "000000000000", NULL, DM_LIBRARY_VERSION, err, sizeof err) && strstr(err, "library version none"), "a library without abi taken by ABI: %s", err);
    memcpy(H->abi, DM_LIBRARY_VERSION, sizeof H->abi);
    CHECK(vka_shlib_check(&L, I.p, I.n, "000000000000", "0100000000001000", DM_LIBRARY_VERSION, err, sizeof err) && L.by_abi, "same ABI refused: %s", err);
    CHECK(vka_shlib_check(&L, I.p, I.n, DM_SHADERS_VERSION, NULL, DM_LIBRARY_VERSION, err, sizeof err) && !L.by_abi, "own version marked by_abi");
    CHECK(!vka_shlib_check(&L, I.p, I.n, "000000000000", NULL, NULL, err, sizeof err), "another version taken without an ABI asked");
    CHECK(!vka_shlib_check(&L, I.p, I.n, "000000000000", NULL, "0123456789ab", err, sizeof err) && strstr(err, "shaders version"), "another ABI taken: %s", err);
    CHECK(!vka_shlib_check(&L, I.p, I.n, "000000000000", "040074A01BF12000", DM_LIBRARY_VERSION, err, sizeof err) && strstr(err, "game"), "same ABI, other game taken: %s", err);
    memset(H->abi, 0, sizeof H->abi);
    vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err);
    uint8_t md[8] = {0xa0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    const dmsh_vk_entry *fs = vka_shlib_find(&L, vka_shlib_key(md)), *vs = vka_shlib_find(&L, 0x0011223344556677ull);
    CHECK(fs && fs->stage == DMSH_VK_STAGE_FS && vs && vs->stage == DMSH_VK_STAGE_VS, "lookup");
    CHECK(!vka_shlib_find(&L, 0x0011223344556676ull) && !vka_shlib_find(&L, 0xffffffffffffffffull) && !vka_shlib_find(&L, 0), "lookup of absent keys");
    size_t nb = 0; uint32_t *w = vka_shlib_spirv(&L, vs, vka_shlib_module(&L, vs, DMSH_VK_MOD_BASE), &nb, err, sizeof err);
    CHECK(w && nb == 20 && w[0] == 0x07230203u, "raw module: %s", err); free(w);
    w = vka_shlib_spirv(&L, fs, vka_shlib_module(&L, fs, DMSH_VK_MOD_BASE), &nb, err, sizeof err);
    CHECK(w && nb == 256 && w[0] == 0x07230203u && w[5] == 0 && w[63] == 3 * 58, "zstd module: %s", err); free(w);
    CHECK(!vka_shlib_module(&L, fs, 1), "variant 1 does not exist");
    const uint8_t *c1 = vka_shlib_c1(&L, fs); CHECK(c1 && c1[0] == 0x40 && c1[15] == 0x4f, "c1 bytes");
    // A zstd module whose recorded size is wrong is refused, not overrun
    dmsh_vk_module bad = *vka_shlib_module(&L, fs, 0); bad.size = 128;
    w = vka_shlib_spirv(&L, fs, &bad, &nb, err, sizeof err); CHECK(!w, "a short destination was accepted"); free(w);
    // Out-of-order entries are refused
    dmsh_vk_entry *e = (dmsh_vk_entry *)(I.p + 128); uint64_t k = e[0].key; e[0].key = e[1].key + 1;
    CHECK(!vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err) && strstr(err, "order"), "order: %s", err);
    e[0].key = k;
    e[0].stage = DMSH_VK_STAGE_GS;
    CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err) && L.geometry == 1 && !L.interfaces, "geometry entry");
    // NVN2 task and mesh entries (stages 6 and 7) are accepted; a stage past them is refused
    e[0].stage = DMSH_VK_STAGE_TS; CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err) && !L.geometry, "task entry refused: %s", err);
    e[0].stage = DMSH_VK_STAGE_MS; CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err), "mesh entry refused: %s", err);
    e[0].stage = DMSH_VK_STAGE_MS + 1; CHECK(!vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err) && strstr(err, "stage"), "stage 8 accepted: %s", err);
    e[0].stage = DMSH_VK_STAGE_VS;
    // Offsets past 4 GiB (Pokemon Pokopia's 9.8 GB blob) take their high bits from c1_off_hi / off_hi; in this small file they point past the blob and are refused
    dmsh_vk_module *mm = (dmsh_vk_module *)(I.p + 128 + 2 * 64 + 3 * 24);
    mm[1].off_hi = 1;
    CHECK(!vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err) && strstr(err, "past the blob"), "module high offset bits ignored: %s", err);
    CHECK(vka_shlib_mod_off(&mm[1]) == (1ull << 32 | mm[1].off), "module offset %llx", (unsigned long long)vka_shlib_mod_off(&mm[1]));
    mm[1].off_hi = 0;
    e[1].c1_off_hi = 2;
    CHECK(!vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err) && strstr(err, "c1 bytes past the blob"), "c1 high offset bits ignored: %s", err);
    CHECK(vka_shlib_c1_off(&e[1]) == (2ull << 32 | e[1].c1_off), "c1 offset %llx", (unsigned long long)vka_shlib_c1_off(&e[1]));
    e[1].c1_off_hi = 0;
    CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err), "library refused after the high bits were cleared: %s", err);
    free(I.p);
}

// The entry hash of the pipeline cache's stamp (vka_pso.c, vka_pckeep.h): the same for an entry whose bytes are the same in another library, wherever they lie and
// whatever its header says (a restamped library, a delta update's reused entry); another for a changed module or c1 byte
static void test_entry_hash(void) {
    img_t I = make_lib(); vka_shlib L; char err[256];
    CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err), "made library refused: %s", err);
    uint64_t h0 = vka_shlib_entry_hash(&L, &L.ent[0]), h1 = vka_shlib_entry_hash(&L, &L.ent[1]);
    CHECK(h0 && h1 && h0 != h1, "entry hashes %llx %llx", (unsigned long long)h0, (unsigned long long)h1);
    // Restamped: another header (inputs, ABI), the same entries
    img_t R = {malloc(I.n), I.n}; memcpy(R.p, I.p, I.n); dmsh_vk_header *rh = (dmsh_vk_header *)R.p; put_str(rh->inputs, "restamped"); memset(rh->abi, '7', sizeof rh->abi);
    vka_shlib LR; CHECK(vka_shlib_check(&LR, R.p, R.n, NULL, NULL, NULL, err, sizeof err), "restamped library refused: %s", err);
    CHECK(vka_shlib_entry_hash(&LR, &LR.ent[0]) == h0 && vka_shlib_entry_hash(&LR, &LR.ent[1]) == h1, "a restamped library changed the entry hashes");
    // Moved: the blob's bytes 16 further on (module and c1 offsets with them)
    const dmsh_vk_header *h = (const dmsh_vk_header *)I.p; size_t blo = (size_t)h->blob_off, blob = (size_t)h->blob_size;
    img_t M = {calloc(1, I.n + 16), I.n + 16}; memcpy(M.p, I.p, blo); memcpy(M.p + blo + 16, I.p + blo, blob);
    dmsh_vk_header *mh = (dmsh_vk_header *)M.p; mh->blob_size += 16;
    dmsh_vk_module *mm = (dmsh_vk_module *)(M.p + mh->mod_off); for (uint32_t i = 0; i < mh->mod_count; i++) mm[i].off += 16;
    dmsh_vk_entry *me = (dmsh_vk_entry *)(M.p + mh->entry_off); me[1].c1_off += 16;
    vka_shlib LM; CHECK(vka_shlib_check(&LM, M.p, M.n, NULL, NULL, NULL, err, sizeof err), "moved library refused: %s", err);
    CHECK(vka_shlib_entry_hash(&LM, &LM.ent[0]) == h0 && vka_shlib_entry_hash(&LM, &LM.ent[1]) == h1, "moving the blob changed the entry hashes");
    // Changed: one byte of the pixel shader's stored module, then one of its c1 bytes; the vertex shader stays
    size_t zo = (size_t)((const dmsh_vk_module *)(I.p + h->mod_off))[1].off;
    R.p[blo + zo + 20] ^= 1;
    CHECK(vka_shlib_entry_hash(&LR, &LR.ent[1]) != h1 && vka_shlib_entry_hash(&LR, &LR.ent[0]) == h0, "a changed module byte");
    R.p[blo + zo + 20] ^= 1; R.p[blo + ((const dmsh_vk_entry *)(I.p + h->entry_off))[1].c1_off] ^= 1;
    CHECK(vka_shlib_entry_hash(&LR, &LR.ent[1]) != h1, "a changed c1 byte");
    free(I.p); free(R.p); free(M.p);
}

// The same program under several keys, its module stored once: found in a library opened from its file. An entry with another flag, or with equal bytes in another place, stays its own
static void test_same(void) {
    enum { NE = 8 };
    img_t I = make_lib(); const dmsh_vk_header *h = (const dmsh_vk_header *)I.p; const dmsh_vk_entry *vs = (const dmsh_vk_entry *)(I.p + h->entry_off), *fs = vs + 1;
    const dmsh_vk_bind *b = (const dmsh_vk_bind *)(I.p + h->bind_off); const dmsh_vk_module *m = (const dmsh_vk_module *)(I.p + h->mod_off);
    size_t eo = 128, bo = eo + NE * 64, mo = bo + 2 * NE * 24, blo = (mo + NE * 16 + 15) & ~(size_t)15, blob = (size_t)h->blob_size, zo = m[1].off, n2 = (blob + 15) & ~(size_t)15;
    img_t T = {calloc(1, blo + n2 + blob), blo + n2 + blob}; dmsh_vk_header *th = (dmsh_vk_header *)T.p; *th = *h;
    th->entry_count = NE; th->bind_count = 2 * NE; th->mod_count = NE; th->bind_off = (uint32_t)bo; th->mod_off = (uint32_t)mo; th->blob_off = blo; th->blob_size = n2 + blob;
    memcpy(T.p + blo, I.p + h->blob_off, blob); memcpy(T.p + blo + n2, I.p + h->blob_off, blob);
    dmsh_vk_entry *e = (dmsh_vk_entry *)(T.p + eo); dmsh_vk_bind *tb = (dmsh_vk_bind *)(T.p + bo); dmsh_vk_module *tm = (dmsh_vk_module *)(T.p + mo);
    for (int i = 0; i < NE; i++) {   // 0 the vertex shader; 1, 2 the pixel shader twice; 3 another flag; 4 the module in another place; 5 as 1, its c1 bytes in another place; 6, 7 a compute shader twice
        const dmsh_vk_entry *f = i ? fs : vs; e[i] = *f; e[i].key = 0x100 + i; e[i].mod = i; e[i].bind = 2 * i; tm[i] = m[!!i];
        memcpy(tb + 2 * i, b + f->bind, f->bind_count * sizeof *b);
    }
    e[3].flags ^= 1; e[6].stage = e[7].stage = DMSH_VK_STAGE_CS; tm[4].off = (uint32_t)(n2 + zo); e[5].c1_off += (uint32_t)n2;
    char path[] = "/tmp/t_shlib_XXXXXX", err[256]; int fd = mkstemp(path); CHECK(fd >= 0 && write(fd, T.p, T.n) == (ssize_t)T.n, "temporary file"); close(fd);
    vka_shlib L; CHECK(vka_shlib_open(&L, path, NULL, NULL, NULL, err, sizeof err), "twins' library refused: %s", err);
    CHECK(vka_shlib_same(&L, L.ent + 2) == L.ent + 2, "not looked yet"); vka_shlib_find_same(&L);
    static const int want[NE] = {0, 1, 1, 3, 4, 5, 6, 7};
    for (int i = 0; L.h && i < NE; i++) CHECK(vka_shlib_same(&L, L.ent + i) == L.ent + want[i], "entry %d is the same as %d, expected %d", i, (int)(vka_shlib_same(&L, L.ent + i) - L.ent), want[i]);
    vka_shlib_close(&L);
    CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err) && vka_shlib_same(&L, L.ent + 1) == L.ent + 1, "a library in memory");
    unlink(path); free(I.p); free(T.p);
}

// The vertex shaders' set-0 bindings behind the other stages' (vka_vs_base): only a vertex module's, only of set 0, whichever decoration comes first
static void test_move_vertex(void) {
    dmsh_vk_bind b[2] = {{.kind = DMSH_VK_KIND_CBUF, .desc = 6, .count = 16}, {.kind = DMSH_VK_KIND_SBUF, .desc = 7, .count = 1, .binding = 1}};
    dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_VS, .bind_count = 1}; const vka_shlib L = {.bind = b}; vka_large_last = 2;
    CHECK(!vka_shlib_vs_base(&L, &e), "16 units fit the first start"); e.bind_count = 2; CHECK(vka_shlib_vs_base(&L, &e) == VKA_VS_LAST, "18 units stay first");
    e.stage = DMSH_VK_STAGE_FS; CHECK(!vka_shlib_vs_base(&L, &e), "a pixel shader moved"); e.stage = DMSH_VK_STAGE_VS; vka_large_last = 0; CHECK(!vka_shlib_vs_base(&L, &e), "moved without the order");
    enum { DECOR = 4u << 16 | 71, ENTRY = 4u << 16 | 15 };
    uint32_t w[] = {0x07230203u, 0x10600, 0, 9, 0, ENTRY, 0, 1, 0, DECOR, 2, 34, 0, DECOR, 2, 33, 5, DECOR, 3, 33, 6, DECOR, 3, 34, 0, DECOR, 4, 34, 1, DECOR, 4, 33, 7, DECOR, 5, 30, 8, 1u << 16 | 54, DECOR, 2, 33, 9};
    const size_t n = sizeof w / sizeof *w; uint32_t was[sizeof w / sizeof *w]; memcpy(was, w, sizeof w);
    CHECK(vka_shlib_move_vertex(w, n, VKA_VS_LAST) == 2 && w[16] == 5 + VKA_VS_LAST && w[20] == 6 + VKA_VS_LAST, "set-0 bindings of a vertex module: %u %u", w[16], w[20]);
    w[16] = 5; w[20] = 6; CHECK(!memcmp(w, was, sizeof w), "another word of the module changed");
    w[20] = DMSH_VK_OVERFLOW_BASE;
    CHECK(vka_shlib_move_vertex(w, n, VKA_VS_LAST) == 2 && w[20] == 710 && w[32] == 7, "vertex overflow or pool binding moved incorrectly");
    memcpy(w, was, sizeof w);
    w[6] = 4; CHECK(!vka_shlib_move_vertex(w, n, VKA_VS_LAST) && w[16] == 5, "a pixel module's bindings moved");
}

// One entry as a library of its own (vka_shlib_extract: what a shader of the run-time layer keeps, so no shader points into a layer file a newer one replaces): the same entry
// hash, bindings, c1 bytes and modules, the header's translator answers, and a copy that outlives the library it came from
static void test_extract(void) {
    img_t I = make_lib(); vka_shlib L; char err[256];
    dmsh_vk_header *H = (dmsh_vk_header *)I.p; H->subgroup_size = 64; H->ssbo_align = 16;
    CHECK(vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err), "made library refused: %s", err);
    for (uint32_t i = 0; i < L.h->entry_count; i++) {
        const dmsh_vk_entry *e = &L.ent[i]; uint64_t h = vka_shlib_entry_hash(&L, e);
        vka_shlib X; CHECK(vka_shlib_extract(&X, &L, e, err, sizeof err), "entry %u not extracted: %s", i, err);
        if (!X.h) continue;
        CHECK(X.mapped == 2 && X.h->entry_count == 1 && X.h->subgroup_size == 64 && X.h->ssbo_align == 16, "extracted header");
        const dmsh_vk_entry *xe = vka_shlib_find(&X, e->key);
        CHECK(xe == &X.ent[0] && xe->stage == e->stage && xe->bind_count == e->bind_count && xe->mod_count == e->mod_count, "extracted entry");
        CHECK(vka_shlib_entry_hash(&X, xe) == h, "entry hash %llx, extracted %llx", (unsigned long long)h, (unsigned long long)vka_shlib_entry_hash(&X, xe));
        CHECK(!memcmp(vka_shlib_binds(&X, xe), vka_shlib_binds(&L, e), e->bind_count * sizeof(dmsh_vk_bind)), "bindings");
        CHECK(e->c1_len == xe->c1_len && (!e->c1_len || !memcmp(vka_shlib_c1(&X, xe), vka_shlib_c1(&L, e), e->c1_len)), "c1 bytes");
        size_t na = 0, nb = 0; uint32_t *wa = vka_shlib_spirv(&L, e, vka_shlib_module(&L, e, DMSH_VK_MOD_BASE), &na, err, sizeof err);
        memset(I.p + H->blob_off, 0xee, (size_t)H->blob_size);   // the library's bytes gone (a replaced layer unmapped): the copy stands alone
        uint32_t *wb = vka_shlib_spirv(&X, xe, vka_shlib_module(&X, xe, DMSH_VK_MOD_BASE), &nb, err, sizeof err);
        CHECK(wa && wb && na == nb && !memcmp(wa, wb, na), "module words: %s", err);
        free(wa); free(wb);
        vka_shlib_close(&X); CHECK(!X.h, "closed");
        free(I.p); I = make_lib(); H = (dmsh_vk_header *)I.p; H->subgroup_size = 64; H->ssbo_align = 16; vka_shlib_check(&L, I.p, I.n, NULL, NULL, NULL, err, sizeof err);
    }
    free(I.p);
}

// ---------- The walker ----------
static uint8_t g_mem[4096];   // "guest memory" at address 0x10000 for the read callback
static int rd(void *ctx, uint64_t a, void *out, size_t n) { (void)ctx; if (a < 0x10000 || a + n > 0x10000 + sizeof g_mem) return 0; memcpy(out, g_mem + (a - 0x10000), n); return 1; }

// A real mixed-handle fragment descriptor: binding 267 queries dimensions of c[7]'s
// handles; 268 samples those textures with the fixed separate sampler in c2 slot 3.
static void test_mixed_bindings(void) {
    const char name[] = "fp_t2ds_cb196615_10580000";
    unsigned wc = 2 + (sizeof name + 3) / 4;
    uint32_t module[40] = {0x07230203u, 0x10300, 0, 64, 0, wc << 16 | 5, 41};
    memcpy(module + 7, name, sizeof name);
    uint32_t tail[] = {4u << 16 | 71, 41, 34, 0, 4u << 16 | 71, 41, 33, 268, 4u << 16 | 59, 17, 41, 0};
    memcpy(module + 5 + wc, tail, sizeof tail);
    size_t end = 5 + wc + sizeof tail / sizeof *tail;
    dmsh_vk_bind b[] = {
        {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 267, .count = 32, .reg = 4, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 4, .dim = 1},
        {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 268, .flags = DMSH_VK_BF_NOSLOT, .count = 32, .reg = -1, .skind = DMSH_VK_KIND_SAMP, .dim = 33, .sreg = 3},
    };
    dmsh_vk_bind sizes = b[0];
    CHECK(!vka_mixed_bindings(module, end - 1, b, 2), "truncated SPIR-V");
    module[end - 1] = 2;
    CHECK(!vka_mixed_bindings(module, end, b, 2), "not UniformConstant");
    module[end - 1] = 0;
    module[5 + wc + 3] = 1;
    CHECK(!vka_mixed_bindings(module, end, b, 2), "wrong descriptor set");
    module[5 + wc + 3] = 0;
    b[1].sreg = 2;
    CHECK(!vka_mixed_bindings(module, end, b, 2), "wrong separate sampler slot");
    b[1].sreg = 3;
    CHECK(vka_mixed_bindings(module, end, b, 2) == 1 && !memcmp(&b[0], &sizes, sizeof sizes), "repair only 268");
    CHECK(b[1].reg == 4 && b[1].off == 0 && b[1].count == 32 && b[1].dim == 33 && !b[1].flags && b[1].skind == DMSH_VK_KIND_SAMP && b[1].sreg == 3, "keep shadow type and separate sampler");
    CHECK(!vka_mixed_bindings(module, end, b, 2), "already repaired");
    int bank, offset, sampler;
    CHECK(vka_mixed_source("cp_t2da_cb196612_10570004", &bank, &offset, &sampler) && bank == 1 && offset == 16 && sampler == 1, "nonzero handle offset");
    CHECK(vka_buffer_source("vp_tb_cb7_2A", &bank, &offset) && bank == 4 && offset == 0xa8 && vka_buffer_source("vp_tb_cb196612_10570004", &bank, &offset) && bank == 1 && offset == 16, "buffer textures");
    CHECK(!vka_buffer_source("vp_tb_cb2_8", &bank, &offset) && !vka_buffer_source("vp_tb_tcb_8", &bank, &offset) && !vka_buffer_source("vp_i_cb7_0", &bank, &offset), "no buffer texture of the game's bank");
    const char buffer[] = "vp_tb_cb7_2A";
    memset(module + 7, 0, (wc - 2) * 4); memcpy(module + 7, buffer, sizeof buffer);
    dmsh_vk_bind t[] = {{.kind = DMSH_VK_KIND_UNKNOWN, .desc = 4, .binding = 268, .flags = DMSH_VK_BF_NOSLOT, .reg = -1, .dim = 5}, {.kind = DMSH_VK_KIND_UNKNOWN, .desc = 3, .binding = 269, .reg = -1}};
    CHECK(vka_needs_names(t, 2) && vka_mixed_bindings(module, end, t, 2) == 1 && t[0].kind == DMSH_VK_KIND_TEX_UBO && t[0].reg == 4 && t[0].off == 0xa8 && !(t[0].flags & DMSH_VK_BF_NOSLOT), "a buffer texture whose handle is in c[7]");
    CHECK(vka_unplaced(t, 2) == &t[1] && !vka_unplaced(t, 1), "what stays without a place");
    dmsh_vk_entry cs = {.stage = DMSH_VK_STAGE_CS, .bind_count = 2}, ps = {.stage = DMSH_VK_STAGE_FS, .bind_count = 2};
    dmsh_vk_bind im[] = {{.kind = DMSH_VK_KIND_IMG_UBO, .reg = 1}, {.kind = DMSH_VK_KIND_IMG, .flags = DMSH_VK_BF_NOSLOT, .reg = -1, .count = 32}};
    CHECK(vka_shlib_unplaced_image(&cs, im) && !vka_shlib_unplaced_image(&ps, im), "a compute shader whose image has no slot is translated again");
    cs.bind_count = 1; CHECK(!vka_shlib_unplaced_image(&cs, im), "an image named in a uniform buffer has its place");
    CHECK(!vka_mixed_source("fp_t2d_cb7_0", &bank, &offset, &sampler), "direct UBO");
    CHECK(!vka_mixed_source("fp_t_cb196610_1056805A", &bank, &offset, &sampler), "both handles in c2");
    vka_bstate state = {0};
    state.tex_base = 100; state.samp_base = 200;
    state.ubo[1][4] = (vka_range){0x10000, 256};
    state.samp[1][3] = 211u << 20;   // already includes the active sampler-pool base
    for (int i = 0; i < 32; i++) {
        uint32_t pair[2] = {(uint32_t)(40 + i) | ((i & 1) ? 0u : 5u << 20), 999};
        memcpy(g_mem + 8 * i, pair, sizeof pair);
    }
    dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_FS, .bind_count = 2};
    vka_res r[64]; char why[64] = "";
    int n = vka_walk(&state, 1, &e, b, 0, 64, rd, NULL, r, 64, NULL, why, sizeof why);
    CHECK(n == 64, "32 size and 32 shadow descriptors: %d", n);
    for (int i = 0; i < 32 && n == 64; i++)
        CHECK(r[i].tid == 140+i && r[i].sid == ((i & 1) ? 0 : 205) && r[32+i].tid == 140+i && r[32+i].sid == ((i & 1) ? 211 : 215) && r[32+i].elem == i, "both texture IDs and distinct sampler IDs at element %d", i);
    memset(g_mem, 0, sizeof g_mem);
}

// A library can describe OpTypeSampledImage around DimBuffer as combined. The layout
// and the walker must use a uniform texel buffer while keeping the NVN handle source.
static void test_sampled_buffers(void) {
    dmsh_vk_bind b[] = {
        {.kind=DMSH_VK_KIND_TEX, .desc=1, .dim=5, .binding=269, .reg=3, .skind=DMSH_VK_KIND_SAMP_TEX, .sreg=3},
        {.kind=DMSH_VK_KIND_TEX_UBO, .desc=1, .dim=5 | DMSH_VK_DIM_UINT, .binding=270, .count=2, .reg=0, .off=16, .skind=DMSH_VK_KIND_SAMP_UBO},
        {.kind=DMSH_VK_KIND_TEX, .desc=1, .dim=1, .binding=271, .reg=3, .skind=DMSH_VK_KIND_SAMP_TEX, .sreg=3},
        {.kind=DMSH_VK_KIND_TBUF, .desc=4, .dim=5, .binding=272, .reg=3},
    };
    dmsh_vk_bind image = b[2];
    vka_bstate state = {.tex_base=100}; vka_res r[5];
    dmsh_vk_entry e = {.bind_count=4};
    uint32_t handles[] = {21, 0, 22, 0};
    memcpy(g_mem + 16, handles, sizeof handles);
    CHECK(vka_texel_bindings(b, 4, NULL) && !vka_texel_bindings(&image, 1, NULL), "copy only a shader with wrapped buffer bindings");
    CHECK(vka_texel_bindings(b, 4, b) == 2 && !vka_texel_bindings(b, 4, NULL), "fix both buffer records once");
    CHECK(b[0].desc == 4 && b[1].desc == 4 && !memcmp(&image, &b[2], sizeof image), "layout of wrapped buffer and ordinary image");
    for (int st = 0; st < VKA_NSTAGE; st++) {
        e.stage = vka_vk_stage(st);
        state.tex[st][3] = (30 + st) | (7u << 20);
        state.ubo[st][0] = (vka_range){0x10000, 32};
        int pool = 0;
        int n = vka_walk(&state, st, &e, b, 0, 0, rd, NULL, r, 5, &pool, NULL, 0);
        CHECK(n == 5 && !pool && r[0].desc == 4 && r[0].tid == 30 + st && !r[0].sid &&
              r[1].desc == 4 && r[1].tid == 121 && r[2].desc == 4 && r[2].tid == 122 &&
              r[3].desc == 1 && r[3].sid == 7 && r[4].what == VKA_R_TEX && r[4].desc == 4 && r[4].tid == r[0].tid, "texel buffer descriptors in stage %d", st);
    }
    memset(g_mem, 0, sizeof g_mem);
}

static void test_walk(void) {
    static vka_bstate s; memset(&s, 0, sizeof s);
    s.ubo[1][0] = (vka_range){0x10000, 256}; s.ubo[1][2] = (vka_range){0x10100, 64};
    s.ssbo[1][3] = (vka_range){0x20040, 128}; s.ssbo[1][4] = (vka_range){0x20010, 16};
    s.tex[1][1] = 7 | 3u << 20; s.tex[1][DMSH_SEPTEX_SLOT0 + 2] = 9; s.samp[1][5] = 11u << 20; s.img[1][2] = 13;
    s.tex_base = 100; s.samp_base = 200; s.base_instance = 61; s.samples = 4;
    uint32_t h = 5 | 6u << 20; memcpy(g_mem + 0x10, &h, 4);   // a handle in uniform slot 0 at byte 0x10
    uint64_t sa = 0x30000; memcpy(g_mem + 0x20, &sa, 8);
    dmsh_vk_bind b[] = {
        {.kind = DMSH_VK_KIND_CBUF, .desc = 6, .binding = 256, .count = 1, .reg = 2, .soff = 0xFFFF},
        {.kind = DMSH_VK_KIND_CBUF, .desc = 6, .binding = 257, .count = 1, .reg = 9, .soff = 0xFFFF},   // not bound
        {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 258, .count = 1, .reg = 1, .skind = DMSH_VK_KIND_SAMP_TEX, .sreg = 1, .dim = 1},
        {.kind = DMSH_VK_KIND_TEX, .desc = 1, .binding = 259, .count = 1, .reg = DMSH_SEPTEX_SLOT0 + 2, .skind = DMSH_VK_KIND_SAMP, .sreg = 5, .dim = 1},
        {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 260, .count = 1, .reg = 0, .off = 0x10, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 0, .soff = 0x10, .dim = 1},
        {.kind = DMSH_VK_KIND_SBUF, .desc = 7, .binding = 261, .count = 1, .reg = 3, .flags = DMSH_VK_BF_RW},
        {.kind = DMSH_VK_KIND_SBUF_UBO, .desc = 7, .binding = 262, .count = 1, .reg = 0, .off = 0x20},
        {.kind = DMSH_VK_KIND_IMG, .desc = 3, .binding = 263, .count = 1, .reg = 2, .flags = DMSH_VK_BF_RW},
        {.kind = DMSH_VK_KIND_DRVCB, .desc = 6, .binding = 264, .count = 1, .reg = 0},
        {.kind = DMSH_VK_KIND_TEX_C2A, .desc = 1, .binding = 265, .count = 3, .off = DMSH_C2_TEX, .skind = DMSH_VK_KIND_SAMP_C2A, .soff = DMSH_C2_SAMP + 8 * 5, .dim = 1},
        {.kind = DMSH_VK_KIND_TEX_POOL, .desc = 2, .binding = 0, .set = 1},
        {.kind = DMSH_VK_KIND_SUPPORT, .desc = 6, .binding = 266, .count = 1, .reg = -1},
    };
    dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_FS, .bind_count = sizeof b / sizeof *b};
    vka_res r[32]; char why[200] = ""; int pool = 0;
    int n = vka_walk(&s, 1, &e, b, 0, 64, rd, NULL, r, 32, &pool, why, sizeof why);
    CHECK(n == 13, "walk: %d results (%s)", n, why);
    if (n == 13) {
        CHECK(r[0].what == VKA_R_BUF && r[0].addr == 0x10100 && r[0].size == 64 && r[0].binding == 256, "cbuf 2");
        CHECK(r[1].what == VKA_R_NULL, "unbound cbuf reads null");
        CHECK(r[2].what == VKA_R_TEX && r[2].tid == 7 && r[2].sid == 3, "combined slot 1: %d/%d", r[2].tid, r[2].sid);
        CHECK(r[3].what == VKA_R_TEX && r[3].tid == 9 && r[3].sid == 11, "separate texture 2 + sampler 5: %d/%d", r[3].tid, r[3].sid);
        CHECK(r[4].what == VKA_R_TEX && r[4].tid == 105 && r[4].sid == 206, "handle in a uniform buffer takes the pool bases: %d/%d", r[4].tid, r[4].sid);
        CHECK(r[5].what == VKA_R_BUF && r[5].addr == 0x20040 && r[5].size == 128, "storage buffer");
        CHECK(r[6].what == VKA_R_BUF && r[6].addr == 0x30000 && r[6].size == 0, "storage buffer address from a uniform buffer");
        CHECK(r[7].what == VKA_R_IMG && r[7].tid == 13, "image slot 2");
        CHECK(r[8].what == VKA_R_DRV && r[8].bank == 0, "c0");
        CHECK(r[9].what == VKA_R_NULL && r[10].what == VKA_R_TEX && r[10].tid == 7 && r[10].sid == (3 | 11) && r[10].elem == 1 && r[11].what == VKA_R_NULL,
              "c2 array: %d %d/%d %d", r[9].what, r[10].tid, r[10].sid, r[11].what);
        CHECK(r[12].what == VKA_R_SUPPORT, "support");
        CHECK(pool, "a pool record marks the draw as using set 1");
    }
    // An array of handles in a uniform buffer (BindlessToArray, Fire Emblem Fortune's Weave's c[14][8 i + 0x340] cube maps): element k is the handle at the base + 8k, its sampler from the same word
    {
        uint32_t hs[3] = {21 | 31u << 20, 22 | 32u << 20, 23 | 33u << 20};
        for (int k = 0; k < 3; k++) memcpy(g_mem + 0x40 + 8 * k, &hs[k], 4);
        dmsh_vk_bind ab = {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 256, .count = 3, .reg = 0, .off = 0x40, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 0, .soff = 0x40, .dim = 2};
        dmsh_vk_entry ea = {.stage = DMSH_VK_STAGE_FS, .bind_count = 1};
        int na = vka_walk(&s, 1, &ea, &ab, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why);
        CHECK(na == 3 && r[0].tid == 121 && r[0].sid == 231 && r[1].tid == 122 && r[1].sid == 232 && r[2].tid == 123 && r[2].sid == 233 && r[2].elem == 2,
              "uniform buffer handle array: %d, %d/%d %d/%d %d/%d", na, r[0].tid, r[0].sid, r[1].tid, r[1].sid, r[2].tid, r[2].sid);
        vka_texu_elem = 0;   // DM_VK_TEXU_ELEM=0: every element from the base, as before
        na = vka_walk(&s, 1, &ea, &ab, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why);
        CHECK(na == 3 && r[1].tid == 121 && r[2].sid == 231, "DM_VK_TEXU_ELEM=0: %d/%d", r[1].tid, r[2].sid);
        vka_texu_elem = 1;
    }
    // An image whose handle the game keeps in its uniform buffer (DMSH_VK_KIND_IMG_UBO; Unreal Engine 5.6 on the Switch 2, Orbitals' compute shaders: c[3] word 2): a storage
    // image of the handle's texture ID with the pool base, as tex_ubo's and upstream's IMGU; a zero handle binds nothing
    {
        uint32_t ih = 17 | 4u << 20; memcpy(g_mem + 0x88, &ih, 4);
        static vka_bstate cs; memcpy(&cs, &s, sizeof cs); cs.ubo[5][0] = (vka_range){0x10000, 256};
        dmsh_vk_bind ib[] = {{.kind = DMSH_VK_KIND_IMG_UBO, .desc = 3, .binding = 8, .count = 1, .reg = 0, .off = 0x88, .flags = DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC, .dim = 2},
                             {.kind = DMSH_VK_KIND_IMG_UBO, .desc = 3, .binding = 9, .count = 1, .reg = 0, .off = 0x8c, .flags = DMSH_VK_BF_RW, .dim = 2}};
        dmsh_vk_entry ei = {.stage = DMSH_VK_STAGE_CS, .bind_count = 2};
        int ni = vka_walk(&cs, 5, &ei, ib, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why);
        CHECK(ni == 2 && r[0].what == VKA_R_IMG && r[0].tid == 117 && (r[0].flags & DMSH_VK_BF_ATOMIC) && r[1].what == VKA_R_NULL,
              "image handle in a uniform buffer: %d, what %d tid %d, then %d (%s)", ni, ni > 0 ? r[0].what : -1, ni > 0 ? r[0].tid : -1, ni > 1 ? r[1].what : -1, why);
        for (int k = 0; k < 4; k++) {   // 64-bit image atomics under locks: that pipeline needs the set the locks are in, and no other does
            int pool = 0; vka_wide_locked = k & 1; ib[0].dim = k & 2 ? 1 | DMSH_VK_DIM_UINT | DMSH_VK_DIM_SINT : 1 | DMSH_VK_DIM_UINT;
            vka_walk(&cs, 5, &ei, ib, 0, 64, rd, NULL, r, 32, &pool, why, sizeof why);
            CHECK(pool == (k == 3), "locks %d, 64-bit image %d: pool %d", k & 1, k >> 1, pool);
        }
        vka_wide_locked = 0;
    }
    // A handle in two words of a uniform buffer: either may hold the texture ID and the other the sampler's; two whole handles (the shader masks them) give one each
    {
        uint32_t tw = 23, sw = 6u << 20; memcpy(g_mem + 0x90, &tw, 4); memcpy(g_mem + 0x98, &sw, 4);
        static vka_bstate fs; memcpy(&fs, &s, sizeof fs); fs.ubo[1][0] = (vka_range){0x10000, 256};
        dmsh_vk_bind hb[] = {{.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 256, .count = 1, .reg = 0, .off = 0x90, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 0, .soff = 0x98, .dim = 1},
                             {.kind = DMSH_VK_KIND_TEX_UBO, .desc = 1, .binding = 257, .count = 1, .reg = 0, .off = 0x98, .skind = DMSH_VK_KIND_SAMP_UBO, .sreg = 0, .soff = 0x90, .dim = 2}};
        dmsh_vk_entry eh = {.stage = DMSH_VK_STAGE_FS, .bind_count = 2};
        int nh = vka_walk(&fs, 1, &eh, hb, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why);
        CHECK(nh == 2 && r[0].what == VKA_R_TEX && r[0].tid == 23 + fs.tex_base && r[0].sid == 6 + fs.samp_base, "texture word first: what %d tid %d sid %d", r[0].what, r[0].tid, r[0].sid);
        CHECK(nh == 2 && r[1].what == VKA_R_TEX && r[1].tid == r[0].tid && r[1].sid == r[0].sid, "sampler word first: what %d tid %d sid %d", r[1].what, r[1].tid, r[1].sid);
        tw = 0x10100101u, sw = 0x10200102u; memcpy(g_mem + 0x90, &tw, 4); memcpy(g_mem + 0x98, &sw, 4);
        vka_walk(&fs, 1, &eh, hb, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why);
        CHECK(r[0].what == VKA_R_TEX && r[0].tid == 0x101 + fs.tex_base && r[0].sid == 0x102 + fs.samp_base, "two whole handles: what %d tid %d sid %d", r[0].what, r[0].tid, r[0].sid);
    }
    // A storage buffer off the device's alignment is refused (SHADERS.md open problem 2)
    dmsh_vk_bind un = {.kind = DMSH_VK_KIND_SBUF, .desc = 7, .binding = 256, .count = 1, .reg = 4};
    dmsh_vk_entry e1 = {.stage = DMSH_VK_STAGE_FS, .bind_count = 1};
    n = vka_walk(&s, 1, &e1, &un, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == VKA_WALK_REFUSE && strstr(why, "aligned"), "unaligned storage buffer, library without ssbo_align: %d %s", n, why);
    n = vka_walk(&s, 1, &e1, &un, 0, 16, rd, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == 1 && r[0].addr == 0x20010, "the same buffer on a 16-byte device");
    n = vka_walk(&s, 1, &e1, &un, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why);   // a library built with ssbo_align: bound rounded down, the range grown
    CHECK(n == 1 && r[0].addr == 0x20000 && r[0].size == 32, "storage buffer rounded down to ssbo_align: %#llx +%llu", (unsigned long long)r[0].addr, (unsigned long long)r[0].size);
    // Shared memory past the device's limit (DMSH_VK_KIND_SHARED_SPILL): the record's slice bytes come back as the size; a record without them is refused
    dmsh_vk_bind sp = {.kind = DMSH_VK_KIND_SHARED_SPILL, .desc = 7, .binding = 3, .count = 1, .flags = DMSH_VK_BF_RW, .reg = -1, .bytes = 49152};
    dmsh_vk_entry ec = {.stage = DMSH_VK_STAGE_CS, .bind_count = 1, .shared = 0};
    n = vka_walk(&s, 5, &ec, &sp, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == 1 && r[0].what == VKA_R_SHARED_SPILL && r[0].size == 49152 && r[0].binding == 3, "shared memory spill: %d what %d size %llu (%s)", n, n > 0 ? r[0].what : -1, n > 0 ? (unsigned long long)r[0].size : 0ull, why);
    sp.bytes = 0;
    CHECK(vka_walk(&s, 5, &ec, &sp, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why) == VKA_WALK_REFUSE, "shared memory spill without slice bytes refused");
    dmsh_vk_bind unk = {.kind = DMSH_VK_KIND_UNKNOWN, .binding = 256};
    CHECK(vka_walk(&s, 1, &e1, &unk, 0, 64, rd, NULL, r, 32, NULL, why, sizeof why) == VKA_WALK_REFUSE, "unknown kind refused");

    // Driver segments
    static uint8_t d[DMSH_DRV_SIZE];
    vka_drv_fill(&s, 1, 0, 0, d);
    uint64_t a; uint32_t sz, bi; float ps;
    memcpy(&a, d + DMSH_C0_SSBO_PS + 16 * 3, 8); memcpy(&sz, d + DMSH_C0_SSBO_PS + 16 * 3 + 8, 4); CHECK(a == 0x20040 && sz == 128, "c0 pixel storage table");
    memcpy(&bi, d + DMSH_C0_BASE_INSTANCE, 4); memcpy(&ps, d + DMSH_C0_POINT_SIZE, 4); CHECK(bi == 61 && ps == 2047.0f, "c0 base instance / point size");
    CHECK(d[DMSH_C0_SAMPLE_TABLE] == 0x26 && d[DMSH_C0_SAMPLE_TABLE + 3] == 0xEA, "4-sample table");
    s.ubo[5][7] = (vka_range){0xabc00, 144}; s.dispatch[0] = 3; s.dispatch[1] = 4; s.dispatch[2] = 5;
    vka_drv_fill(&s, 5, 0, 0, d);
    memcpy(&a, d + DMSH_C0_CS_UBO + 16 * 7, 8); uint32_t dz; memcpy(&dz, d + DMSH_C0_DISPATCH + 8, 4); CHECK(a == 0xabc00 && dz == 5, "c0 compute tables");
    static const uint8_t zero12[12]; CHECK(!memcmp(d + DMSH_C0_DISPATCH_NVN2, zero12, 12), "NVN1 compute: c0 + 4..0xF stay 0");
    s.nvn2 = 1; vka_drv_fill(&s, 5, 0, 0, d);
    uint32_t g[3], g200[3], c00; memcpy(g, d + DMSH_C0_DISPATCH_NVN2, 12); memcpy(g200, d + DMSH_C0_DISPATCH, 12); memcpy(&c00, d, 4);
    CHECK(g[0] == 3 && g[1] == 4 && g[2] == 5 && g200[0] == 3 && g200[2] == 5 && c00 == 0, "NVN2 compute: counts at c0 + 4 and 0x200, c0 + 0 stays 0: %u,%u,%u", g[0], g[1], g[2]);
    vka_drv_fill(&s, 1, 0, 0, d); memcpy(g, d + DMSH_C0_DISPATCH_NVN2, 12); CHECK(!memcmp(g, zero12, 12), "NVN2 pixel stage: no counts at c0 + 4");
    s.nvn2 = 0;
    vka_drv_fill(&s, 1, 2, 0, d);
    uint32_t w; memcpy(&w, d + DMSH_C2_TEX + 8, 4); CHECK(w == (7 | 3u << 20), "c2 combined slot 1");
    memcpy(&w, d + DMSH_C2_IMG + 16, 4); CHECK(w == 13, "c2 image slot 2");
    memcpy(&w, d + DMSH_C2_SAMP + 40, 4); CHECK(w == 11u << 20, "c2 sampler slot 5");
    s.tex[1][1] = 107 | 203u << 20;
    vka_drv_fill(&s, 1, 2, 1, d); memcpy(&w, d + DMSH_C2_TEX + 8, 4); CHECK(w == (7 | 3u << 20), "c2 of a pool reader holds the game's own IDs: %#x", w);
    s.push.graphics[4] = 0x5a; vka_drv_fill(&s, 0, DMSH_PUSH_BANK, 0, d); CHECK(d[4] == 0x5a && vka_drv_size(0, DMSH_PUSH_BANK) == 8 * DMSH_PUSH_SIZE && !d[5 * DMSH_PUSH_SIZE], "push block");
    uint32_t handle = 17;
    CHECK(nvn_push_write(&s.push, 0, 5 * DMSH_PUSH_SIZE, &handle, 4) && nvn_push_write(&s.push, 1, DMSH_PUSH_SIZE, &handle, 4), "push tables");
    CHECK(nvn_push_range(0, 7, 0, 8) && nvn_push_range(1, 7, 0, 8) && !nvn_push_range(0, 8, 0, 4) && !nvn_push_range(1, 8, 0, 4) && !nvn_push_range(1, 1, UINT64_MAX, 4) &&
          !nvn_push_write(&s.push, 0, DMSH_PUSH_SIZE - 1, &handle, 4), "invalid push ranges");
    vka_drv_fill(&s, 1, DMSH_PUSH_BANK, 0, d);
    CHECK(vka_drv_size(1, DMSH_PUSH_BANK) == 8 * DMSH_PUSH_SIZE && d[4] == 0x5a && !d[DMSH_PUSH_SIZE] && d[5 * DMSH_PUSH_SIZE] == 17, "pixel table");
    vka_drv_fill(&s, 5, DMSH_PUSH_BANK, 0, d);
    CHECK(vka_drv_size(5, DMSH_PUSH_BANK) == 8 * DMSH_PUSH_SIZE && !d[4] && d[DMSH_PUSH_SIZE] == 17, "compute table");
    dmsh_vk_bind pushed = {.kind = DMSH_VK_KIND_IMG_UBO, .desc = 3, .count = 1, .reg = DMSH_PUSH_BANK - 3, .off = DMSH_PUSH_SIZE};
    n = vka_walk(&s, 5, &ec, &pushed, 0, 16, NULL, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == 1 && r[0].tid == 17 + s.tex_base, "compute image in second push block");
    dmsh_vk_bind addr = {.kind = DMSH_VK_KIND_SBUF_UBO, .desc = 7, .count = 1, .reg = DMSH_PUSH_BANK - 3, .off = sizeof s.push.graphics - 8};
    n = vka_walk(&s, 7, &e1, &addr, 0, 16, NULL, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == 1 && r[0].what == VKA_R_NULL, "zero push pointer stays unbound");
    uint64_t pointer = 0xa0000000;
    memcpy(s.push.graphics + addr.off, &pointer, sizeof pointer);
    n = vka_walk(&s, 7, &e1, &addr, 0, 16, NULL, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == 1 && r[0].what == VKA_R_BUF && r[0].addr == pointer && !r[0].size, "mesh storage pointer at end of graphics push table");
    n = vka_walk(&s, 5, &ec, &addr, 0, 16, NULL, NULL, r, 32, NULL, why, sizeof why);
    CHECK(n == 1 && r[0].what == VKA_R_NULL, "graphics pointer outside compute push table");
    static uint8_t sup[65536]; vka_support_fill(sup, sizeof sup); float one; memcpy(&one, sup + 192 + 16 * 72, 4); CHECK(one == 1.0f && sup[0] == 0, "support buffer");
    CHECK(vka_vk_stage(1) == DMSH_VK_STAGE_FS && vka_vk_stage(2) == DMSH_VK_STAGE_GS && vka_nvn_stage(DMSH_VK_STAGE_TCS) == 3 && vka_nvn_stage(vka_vk_stage(4)) == 4, "stage maps");
    CHECK(vka_vk_stage(6) == DMSH_VK_STAGE_TS && vka_vk_stage(7) == DMSH_VK_STAGE_MS && vka_nvn_stage(DMSH_VK_STAGE_TS) == 6 && vka_nvn_stage(DMSH_VK_STAGE_MS) == 7
          && vka_vk_stage(8) == -1 && vka_nvn_stage(8) == -1 && VKA_NSTAGE == 8, "task / mesh stage maps");
    for (int st = 0; st < VKA_NSTAGE; st++) CHECK(vka_nvn_stage(vka_vk_stage(st)) == st, "stage map round trip %d", st);
    // NVN2 task and mesh stages: their storage buffer tables at c0 0x670 and 0x770 (the task table's last row ends where the mesh table starts), the graphics words beside them
    for (int r = 0; r < 16; r++) { s.ssbo[6][r] = (vka_range){0x60000 + 0x100 * (uint64_t)r, 0x40 + (uint64_t)r}; s.ssbo[7][r] = (vka_range){0x70000 + 0x100 * (uint64_t)r, 0x80 + (uint64_t)r}; }
    vka_drv_fill(&s, 6, 0, 0, d);
    memcpy(&a, d + DMSH_C0_SSBO_TS + 16 * 15, 8); memcpy(&sz, d + DMSH_C0_SSBO_TS + 16 * 15 + 8, 4); CHECK(a == 0x60f00 && sz == 0x4f, "c0 task storage table: %#llx %u", (unsigned long long)a, sz);
    memcpy(&a, d + DMSH_C0_SSBO_MS, 8); memcpy(&bi, d + DMSH_C0_BASE_INSTANCE, 4); CHECK(a == 0 && bi == 61, "task stage: no mesh table, base instance");
    vka_drv_fill(&s, 7, 0, 0, d);
    memcpy(&a, d + DMSH_C0_SSBO_MS + 16 * 2, 8); memcpy(&sz, d + DMSH_C0_SSBO_MS + 16 * 2 + 8, 4); CHECK(a == 0x70200 && sz == 0x82, "c0 mesh storage table");
    memcpy(&a, d + DMSH_C0_SSBO_TS, 8); CHECK(a == 0, "mesh stage: no task table");
    CHECK(DMSH_C0_SSBO_TS + 16 * DMSH_C0_SSBO_SLOTS <= DMSH_C0_SSBO_MS && DMSH_C0_SSBO_MS + 16 * DMSH_C0_SSBO_SLOTS <= DMSH_DRV_SIZE, "task / mesh tables inside the segment");
    CHECK(vka_walk(&s, 7, &e1, &un, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why) == 1, "walk of a mesh-stage shader");
    CHECK(vka_walk(&s, 8, &e1, &un, DMSH_VK_SSBO_ALIGN, 64, rd, NULL, r, 32, NULL, why, sizeof why) == VKA_WALK_REFUSE, "NVN stage 8 refused");
}

// ---------- The real library ----------
// A bound uniform buffer holds a handle (texture or image 1, sampler 1) or a storage address.
static int rd_bound(void *ctx, uint64_t a, void *out, size_t n) {
    (void)ctx; (void)a;
    uint64_t word = n == 8 ? 0xa0000000u : (1u << 20) | 1u;
    if (n != 4 && n != 8) return 0;
    memcpy(out, &word, n);
    return 1;
}
static void test_real(void) {
    const char *p = getenv("DM_VK_SHLIB");
    if (!p || access(p, R_OK)) { printf("t_android_shlib: no real library (DM_VK_SHLIB=%s): skipped\n", p ? p : "unset"); return; }
    vka_shlib L; char err[256];
    if (!vka_shlib_open(&L, p, DM_SHADERS_VERSION, NULL, NULL, err, sizeof err)) { CHECK(0, "real library refused: %s", err); return; }
    char game[17]; vka_shlib_str(L.h->game, game);
    int all = getenv("DM_VK_SHLIB_ALL") != NULL;
    static vka_bstate s; memset(&s, 0, sizeof s);   // every slot bound, at 256-byte aligned addresses
    for (int st = 0; st < VKA_NSTAGE; st++) {
        for (int r = 0; r < 16; r++) { s.ubo[st][r] = (vka_range){0x80000000ull + (uint64_t)(st * 16 + r) * 0x10000, 0x10000}; s.ssbo[st][r] = (vka_range){0x90000000ull + (uint64_t)(st * 16 + r) * 0x10000, 0x1000}; }
        for (int r = 0; r < VKA_NTEX; r++) s.tex[st][r] = (uint64_t)(1 + r) | (uint64_t)(1 + r % 64) << 20;
        for (int r = 0; r < 128; r++) s.samp[st][r] = (uint64_t)(1 + r % 64) << 20;
        for (int r = 0; r < 32; r++) s.img[st][r] = 300 + r;
    }
    // Include the NVN2 push tables in the fully bound fixture. Storage bindings can read an address from any block.
    for (unsigned i = 0; i + 8 <= sizeof s.push.graphics; i += 8) {
        uint64_t pointer = 0xa0000000ull + i * 32u;
        memcpy(s.push.graphics + i, &pointer, 8);
        if (i + 8 <= sizeof s.push.compute) memcpy(s.push.compute + i, &pointer, 8);
    }
    s.samples = 1;
    unsigned n = L.h->entry_count, refused = 0, nvpass = 0, decoded = 0, maxd[8] = {0}, nts = 0, nms = 0, nprim = 0, nmsg = 0; uint64_t spv = 0;
    static vka_res res[4096];
    for (unsigned i = 0; i < n; i++) {
        const dmsh_vk_entry *e = &L.ent[i];
        CHECK(vka_shlib_find(&L, e->key) == e, "lookup of entry %u", i);
        int nvn = vka_nvn_stage(e->stage);
        char why[200] = ""; int pool = 0;
        int k = vka_walk(&s, nvn, e, vka_shlib_binds(&L, e), L.h->ssbo_align, 64, rd_bound, NULL, res, 4096, &pool, why, sizeof why);
        if (k < 0) { refused++; if (refused < 4) printf("  %016llx refused: %s\n", (unsigned long long)e->key, why); continue; }
        CHECK(nvn >= 0, "%016llx: stage %u", (unsigned long long)e->key, e->stage);
        if (nvn < 0) continue;
        if ((unsigned)k > maxd[e->stage]) maxd[e->stage] = (unsigned)k;
        nts += e->stage == DMSH_VK_STAGE_TS; nms += e->stage == DMSH_VK_STAGE_MS; nprim += (e->flags & DMSH_VK_F_MESH_PRIM) != 0;
        nmsg += e->stage >= DMSH_VK_STAGE_TS && (e->flags & DMSH_VK_F_SUBGROUP);
        // (the build sets it on a pixel shader that reads per-primitive inputs and on a mesh shader that writes per-primitive outputs: vk_android_build.py)
        if (e->flags & DMSH_VK_F_MESH_PRIM) CHECK(e->stage == DMSH_VK_STAGE_FS || e->stage == DMSH_VK_STAGE_MS, "%016llx: per-primitive values on stage %u", (unsigned long long)e->key, e->stage);
        if (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS) CHECK(e->local[0] && e->local[0] * e->local[1] * e->local[2] <= 256, "%016llx: workgroup %ux%ux%u", (unsigned long long)e->key, e->local[0], e->local[1], e->local[2]);
        // set-0 ranges: compute the vertex range, task the tess control range, mesh the vertex range (dmsh_abi_vk.h)
        int lo = e->stage == DMSH_VK_STAGE_CS || e->stage == DMSH_VK_STAGE_MS ? 0 : e->stage == DMSH_VK_STAGE_TS ? DMSH_VK_STAGE_TCS * DMSH_VK_STAGE_BINDINGS : e->stage * DMSH_VK_STAGE_BINDINGS;
        for (int j = 0; j < k; j++) {
            unsigned at = res[j].binding;
            CHECK((at >= lo && at < lo + DMSH_VK_STAGE_BINDINGS) ||
                  (at >= DMSH_VK_OVERFLOW_BASE && (at - DMSH_VK_OVERFLOW_BASE) % DMSH_VK_OVERFLOW_STEP == lo / DMSH_VK_STAGE_BINDINGS),
                  "%016llx: binding %u outside stage %u's range", (unsigned long long)e->key, at, e->stage);
            CHECK(res[j].what != VKA_R_NULL || res[j].desc == 6 /* a uniform slot past what the state binds */, "%016llx binding %u reads nothing with every slot bound (desc %u)",
                  (unsigned long long)e->key, res[j].binding, res[j].desc);
            if (res[j].what == VKA_R_TEX) CHECK(res[j].desc == 1 || res[j].desc == 2 || res[j].desc == 0 || res[j].desc == 4, "texture result in descriptor type %u", res[j].desc);
            if (res[j].what == VKA_R_BUF) CHECK(res[j].desc == 6 || res[j].desc == 7, "buffer result in descriptor type %u", res[j].desc);
        }
        if (e->flags & DMSH_VK_F_NV_PASSTHROUGH) nvpass++;
        if (all || i % 97 == 0 || e->stage == DMSH_VK_STAGE_GS || e->stage == DMSH_VK_STAGE_CS || e->stage >= DMSH_VK_STAGE_TS || (e->flags & DMSH_VK_F_MESH_PRIM)) {
            const dmsh_vk_module *m = vka_shlib_module(&L, e, DMSH_VK_MOD_BASE);
            CHECK(m != NULL, "%016llx has no base module", (unsigned long long)e->key);
            size_t nb = 0; uint32_t *w = m ? vka_shlib_spirv(&L, e, m, &nb, err, sizeof err) : NULL;
            CHECK(w != NULL, "%016llx: %s", (unsigned long long)e->key, err);
            if (w) { decoded++; spv += nb; }
            free(w);
        }
    }
    unsigned nvar[4] = {0}, nalpha = 0; for (unsigned i = 0; i < L.h->mod_count; i++) if (L.mod[i].variant < 4) nvar[L.mod[i].variant]++;
    for (unsigned i = 0; i < n; i++) nalpha += (L.ent[i].flags & DMSH_VK_F_ALPHA_TEST) != 0;
    printf("t_android_shlib: subgroup_size %u, ssbo_align %u; modules base %u uint %u uint_mixed %u dual %u; %u alpha-test shaders\n", L.h->subgroup_size, L.h->ssbo_align, nvar[0], nvar[1], nvar[2], nvar[3], nalpha);
    printf("t_android_shlib: real library %s (game %s): %u entries, %u walked (%u refused), %u NV passthrough, most descriptors per stage vs %u gs %u fs %u cs %u ts %u ms %u; %u task, %u mesh (%u with subgroup operations), %u with per-primitive values; %u modules decompressed (%.1f MB of SPIR-V)\n",
           p, game, n, n - refused, refused, nvpass, maxd[0], maxd[3], maxd[4], maxd[5], maxd[6], maxd[7], nts, nms, nmsg, nprim, decoded, spv / 1e6);
    CHECK(refused == 0, "%u entries refused with every slot bound and aligned", refused);
    CHECK(nmsg == nts + nms, "%u of %u task / mesh shaders with subgroup operations (the phone has them in both stages: a change here is worth a look)", nmsg, nts + nms);
    for (unsigned i = 0; i < n; i++) {   // every variant module decompresses, and a mixed module comes with its targets
        const dmsh_vk_entry *e = &L.ent[i];
        if (e->flags & DMSH_VK_F_MESH_SHARED) {
            CHECK(e->stage == DMSH_VK_STAGE_FS && !(e->flags & DMSH_VK_F_MESH_PRIM), "%016llx invalid shared stage or flags", (unsigned long long)e->key);
            for (int v = DMSH_VK_MOD_BASE; v <= DMSH_VK_MOD_DUAL; v++) {
                int ordinary = vka_shlib_module(&L, e, v) != NULL;
                int mesh = vka_shlib_module(&L, e, v | DMSH_VK_MOD_MESH) != NULL;
                CHECK(ordinary == mesh, "%016llx unpaired native mesh variant %d", (unsigned long long)e->key, v);
            }
        }
        if (e->uint_mask) CHECK(vka_shlib_module(&L, e, DMSH_VK_MOD_UINT_MIXED) != NULL, "%016llx has uint_mask %#x and no mixed module", (unsigned long long)e->key, e->uint_mask);
        for (unsigned m = 1; m < e->mod_count; m++) { size_t nb; uint32_t *w = vka_shlib_spirv(&L, e, &L.mod[e->mod + m], &nb, err, sizeof err); CHECK(w != NULL, "%016llx variant: %s", (unsigned long long)e->key, err); free(w); }
    }
    // Entries as libraries of their own (the run-time layer's shaders: vka_shlib_extract): every 50th (all with DM_VK_SHLIB_ALL), the same entry hash and base module
    unsigned nx = 0;
    for (unsigned i = 0; i < n; i += all ? 1 : 50) {
        const dmsh_vk_entry *e = &L.ent[i]; vka_shlib X;
        if (!vka_shlib_extract(&X, &L, e, err, sizeof err)) { CHECK(0, "%016llx not extracted: %s", (unsigned long long)e->key, err); continue; }
        CHECK(vka_shlib_entry_hash(&X, &X.ent[0]) == vka_shlib_entry_hash(&L, e), "%016llx: extracted entry hash", (unsigned long long)e->key);
        const dmsh_vk_module *ma = vka_shlib_module(&L, e, DMSH_VK_MOD_BASE), *mb = vka_shlib_module(&X, &X.ent[0], DMSH_VK_MOD_BASE);
        size_t na = 0, nb = 0; uint32_t *wa = ma ? vka_shlib_spirv(&L, e, ma, &na, err, sizeof err) : NULL, *wb = mb ? vka_shlib_spirv(&X, &X.ent[0], mb, &nb, err, sizeof err) : NULL;
        CHECK(!ma == !mb && na == nb && (!wa || !memcmp(wa, wb, na)), "%016llx: extracted base module", (unsigned long long)e->key);
        free(wa); free(wb); vka_shlib_close(&X); nx++;
    }
    printf("t_android_shlib: %u entries extracted as libraries of their own\n", nx);
    vka_shlib_close(&L);
}

// ---------- After an update: the earlier version's run-time layer that is played while this version's is made (vka_shlib_older_layer) ----------
static void put_layer(const char *root, const char *v, unsigned entries, const char *abi, long mtime) {
    char p[600]; snprintf(p, sizeof p, "%s/v-%s", root, v); mkdir(p, 0777); snprintf(p, sizeof p, "%s/v-%s/dmsh_vk.lib", root, v);
    img_t I = make_lib(); dmsh_vk_header *H = (dmsh_vk_header *)I.p; memset(H->shaders, 0, sizeof H->shaders); memcpy(H->shaders, v, strlen(v)); memcpy(H->abi, abi, 12); H->entry_count = entries; H->subgroup_size = 64; H->ssbo_align = 64;
    FILE *f = fopen(p, "wb"); if (f) { fwrite(I.p, 1, I.n, f); fclose(f); } free(I.p);
    struct timeval t[2] = {{mtime, 0}, {mtime, 0}}; utimes(p, t);
}
static void test_older_layer(void) {
    char root[] = "/tmp/shlayerXXXXXX", got[600], cmd[64]; if (!mkdtemp(root)) { CHECK(0, "no folder"); return; }
#define OLDER(sg) vka_shlib_older_layer(root, DM_SHADERS_VERSION, "0100000000001000", DM_LIBRARY_VERSION, sg, 64, got, sizeof got)
    CHECK(!OLDER(64), "an empty folder gave %s", got);
    put_layer(root, "aaaaaaaaaaaa", 2, DM_LIBRARY_VERSION, 1000); put_layer(root, "bbbbbbbbbbbb", 2, "0123456789ab", 3000);
    CHECK(OLDER(64) && strstr(got, "v-aaaaaaaaaaaa/"), "the one of this ABI, got %s", got);
    CHECK(!OLDER(32), "other translator answers taken: %s", got);
    put_layer(root, "cccccccccccc", 1, DM_LIBRARY_VERSION, 2000);
    CHECK(OLDER(64) && strstr(got, "v-cccccccccccc/"), "the newest with at least half, got %s", got);
    put_layer(root, "cccccccccccc", 0, DM_LIBRARY_VERSION, 2000);
    CHECK(OLDER(64) && strstr(got, "v-aaaaaaaaaaaa/"), "a newer one that hardly ran is passed over, got %s", got);
    put_layer(root, DM_SHADERS_VERSION, 1, DM_LIBRARY_VERSION, 4000);
    CHECK(OLDER(64) && strstr(got, "v-aaaaaaaaaaaa/"), "this version's still has fewer, got %s", got);
    put_layer(root, DM_SHADERS_VERSION, 2, DM_LIBRARY_VERSION, 4000);
    CHECK(!OLDER(64), "this version's has them all, got %s", got);
    snprintf(cmd, sizeof cmd, "rm -r %s", root); if (system(cmd)) printf("%s stays\n", root);
}

// ---------- The write log (vka_gml.h), written as the modules write it ----------
static void gml_store(uint32_t *w, int entry) { w[entry >> 5] |= 1u << (entry & 31); }
typedef struct { int entries[64], ne; } gml_seen;
static void seen_entry(void *a, int k) { gml_seen *s = a; if (s->ne < 64) s->entries[s->ne] = k; s->ne++; }
static void test_gml(void) {   // every entry's bit but entry 0's, in order
    static uint32_t w[VKA_GML_BYTES / 4]; gml_seen s = {0};
    int want[] = {1, 31, 32, 159, 4095, 4096, DMSH_GMEM_MAP_ENTRIES - 1};
    for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) { gml_store(w, want[i]); gml_store(w, want[i]); }
    gml_store(w, 0);
    vka_gml_walk(w, seen_entry, &s);
    CHECK(s.ne == (int)(sizeof want / sizeof want[0]), "%d entries", s.ne);
    for (unsigned i = 0; i < sizeof want / sizeof want[0] && (int)i < s.ne; i++) CHECK(s.entries[i] == want[i], "entry %u: %d, want %d", i, s.entries[i], want[i]);
}

int main(void) {
    test_mixed_bindings();
    test_sampled_buffers();
    test_made();
    test_entry_hash(); test_same(); test_move_vertex(); test_extract();
    test_older_layer();
    test_gml();
    test_walk();
    test_real();
    if (g_fail) { printf("t_android_shlib: %d failures\n", g_fail); return 1; }
    printf("t_android_shlib: ok\n");
    return 0;
}
