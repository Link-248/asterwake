#include "fixture.h"
#include <CommonCrypto/CommonDigest.h>
#define vka_shlib_module(...) ((const dmsh_vk_module *)NULL)
#define vka_cs_pipeline(...) (abort(), VK_NULL_HANDLE)
#define vka_layout_of(...) (abort(), 0)
#define vka_pso_save(...) abort()
#define vka_mem_type(...) (abort(), 0)
#define dm_module_dir() "."
#define now_ns() 0
#include "vka_shader.c"

void plat_sha256(const void *p, size_t n, uint8_t out[32]) { CC_SHA256(p, (CC_LONG)n, out); }
static int reads;
static uint8_t control[NVN2_CAPTURE_SIZE], base_key[8];
static uint32_t size;
int prog_key(const prog_t *p, unsigned i, uint8_t md[8]) {
    if (i) return 0;
    memcpy(md, base_key, 8);
    return 1;
}
const uint8_t *nvn_prog_ctl(const prog_t *p, unsigned i, uint32_t *n) {
    assert(!i);
    reads++;
    *n = size;
    return size ? control : NULL;
}
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    g_lib_state = 1;
    uint64_t first = 0;
    dmsh_vk_header header = {.entry_count = 1};
    for (int i = 0; i < 3; i++) {
        prog_t p = {0};
        uint8_t variant[8];
        assert(fread(base_key, 8, 1, f) && fread(variant, 8, 1, f) && fread(control, sizeof control, 1, f));
        size = sizeof control;
        uint32_t dims[4]; memcpy(dims, control + 0x58, sizeof dims);
        uint64_t base = vka_shlib_key(base_key), key = vka_shlib_key(variant);
        if (!i) first = base;
        assert(base == first && base != key);
        dmsh_vk_entry e = {.stage = DMSH_VK_STAGE_CS, .key = key, .local = {dims[0], dims[1], dims[2]}};
        vka_shlib single = {.h = &header, .ent = &e};
        g_lib = single;
        uint8_t md[8]; memcpy(md, base_key, 8);
        const dmsh_vk_entry *hit = program_entry(&p, 0, md, NULL);
        assert(hit && hit->key == key && local_match(hit, dims));
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, variant, 8));
        assert(!vka_capture_shader_key(&p, 1, md));
        prog_t replay = {0}; size = 0;
        assert(program_entry(&replay, 0, md, NULL) == hit);
        size = sizeof control;
        if (dims[3]) {
            control[0x64] = 48;
            assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, variant, 8));
        }
        g_lib = (vka_shlib){0}; g_lib_empty = 1;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, variant, 8));
        vka_lyh layer = {.obj=&single, .refs=1}; g_ly.cur = &layer;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, variant, 8));
        e.key = base;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, base_key, 8));
        e.local[0]++;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, variant, 8));
        g_ly.cur = NULL; g_lib = single; g_lib_empty = 0;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, variant, 8));
        e.local[0]--;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, base_key, 8));
        reads = 0; e.stage = DMSH_VK_STAGE_VS;
        assert(vka_capture_shader_key(&p, 0, md) && !memcmp(md, base_key, 8) && !reads);
        e.key = key;
        for (int j = 0; j < 5; j++) {
            uint8_t saved[sizeof control]; memcpy(saved, control, size);
            if (j == 0) size--;
            if (j == 1) control[0x56] = 7;
            if (j == 2) memset(control + 0x58, 0, 4);
            if (j == 3) memset(control + 0x64, 0xff, 4);
            memcpy(md, base_key, 8);
            assert(!program_entry(&p, 0, md, NULL) && !memcmp(md, base_key, 8));
            size = sizeof control; memcpy(control, saved, size);
        }
    }
    assert(fgetc(f) == EOF && !fclose(f));
}
