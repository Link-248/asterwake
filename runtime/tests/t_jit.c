// nn::jit with a made-up plugin: it is loaded alone, writes real code, and the test runs that code. No game files.
#include "guest/loader.c"
#include "guest/hle_jit.c"
#include <assert.h>
#include <stddef.h>
#include <setjmp.h>

struct dm_flags g_flag;
uint64_t now_ns(void) { return 0; }
void gate_register(uint64_t a, const char *k, int n, uint64_t o) { (void)a; (void)k; (void)n; (void)o; }
void hlecount_seal(void) {}
void *hlecount_wrap(const char *kind, const char *name, void *fn) { (void)kind; (void)name; return fn; }
static uint64_t missing;
uint64_t resolve_import(module_t *m, const char *name) { (void)m; (void)name; return (uint64_t)&missing; }
int hle_implements(const char *name) { (void)name; return 0; }
int svc_nro_deactivate(module_t *m) { m->loaded = 0; return 1; }
void dm_thread_service_connect(void) {}

enum { MB2 = 2 << 20, WORK = 6 << 20, RET = 0xd65f03c0 };
static int order[8], steps, finis; static jit_config seen;
static uint64_t p_version(void) { order[steps++] = 2; return 1; }
static void p_init(void) { order[steps++] = 1; }
static void p_fini(void) { finis++; }
static void p_basic(void *(*find)(const char *)) { order[steps++] = 3; assert(find("memcpy") == (void *)memcpy && !find("unknown")); }
static void p_configure(uint32_t *flags) { order[steps++] = 4; assert(*flags == 0); }
static void p_prepared(jit_config *c) { order[steps++] = 5; seen = *c; *(uint32_t *)c->tmem.offset = 77; }
static uint64_t p_control(int *ret, jit_config *c, uint64_t cmd, const void *in, size_t in_size, void *out, size_t out_size) {
    assert(c->tmem.size == MB2 && in_size == 4 && out_size == 4); *(uint32_t *)out = *(const uint32_t *)in + *(uint32_t *)c->tmem.offset; *ret = (int)cmd; return 0;
}
// Writes "mov w0, #<request's first halfword>; ret" where the game asks
static uint64_t p_generate(int *ret, jit_range *code, jit_range *data, jit_config *c, uint64_t cmd, const void *in, size_t in_size, const jit_range *code_in, const jit_range *data_in,
                           const void *req, size_t req_size, void *out, size_t out_size) {
    (void)in; (void)in_size; (void)out; (void)out_size; const uint8_t *r = req;
    for (size_t i = req_size; i < 32; i++) assert(!r[i]);   // padded with zeros
    uint32_t *at = (uint32_t *)(c->sys_rx.offset + code_in->offset);
    if (cmd == 9) { *ret = 5; return 0; }
    static int inside; assert(!inside++);   // plugins keep data of their own: never two calls at once, whatever the environment
    if (cmd == 3) {   // a game's start: far more code than one block, calling into the game (Super Mario 64 asks for 14 MB)
        size_t n = code_in->size / 4; uint64_t f = *(const uint64_t *)in;
        for (size_t i = 0; i < n; i++) at[i] = 0xd503201f;
        const uint32_t tail[] = {0xa9bf7bfd, 0xd2800010 | (uint32_t)(f & 0xffff) << 5, 0xf2a00010 | (uint32_t)(f >> 16 & 0xffff) << 5, 0xf2c00010 | (uint32_t)(f >> 32 & 0xffff) << 5,
                                 0xf2e00010 | (uint32_t)(f >> 48) << 5, 0xd63f0200, 0xa8c17bfd, RET};   // stp x29, x30; mov x16, f; blr x16; ldp x29, x30; ret
        memcpy(at + n - 8, tail, sizeof tail); *code = *code_in; *ret = 0; inside--; return 0;
    }
    at[0] = 0x52800000 | (uint32_t)*(const uint16_t *)req << 5; at[1] = RET;
    *(uint32_t *)(c->sys_ro.offset + data_in->offset) = 42;
    *code = (jit_range){code_in->offset, 8}; *data = (jit_range){data_in->offset, 4}; *ret = 0; inside--; return 0;
}

static int game_function(int a) { return a + 1; }
typedef struct { void *h; jit_info where; uint16_t base; } worker;
static void *work_thread(void *a) {   // two threads of the game ask for blocks at the same time, each at its own place
    worker *w = a; jit_range code, data, at = {4096ull * w->base, 64}, none = {8ull * w->base, 4};
    for (uint16_t i = 0; i < 2000; i++) {
        uint16_t v = (uint16_t)(w->base * 4000 + i);
        assert(h_jit_Generate(&code, &data, w->h, 4, NULL, 0, &at, &none, &v, 2, NULL, 0) == 0 && ((int (*)(void))(w->where.rx + code.offset))() == v);
    }
    return NULL;
}

static const struct { const char *name; void *fn; } EXPORT[] = {
    {"nnjitpluginGetVersion", (void *)p_version}, {"nnjitpluginResolveBasicSymbols", (void *)p_basic}, {"nnjitpluginConfigure", (void *)p_configure},
    {"nnjitpluginOnPrepared", (void *)p_prepared}, {"nnjitpluginControl", (void *)p_control}, {"nnjitpluginGenerateCode", (void *)p_generate},
};
enum { N = sizeof EXPORT / sizeof *EXPORT, SHARED = N + 1 };
typedef struct { Elf64_Sym sym[N + 2]; char names[256]; Elf64_Dyn dyn[3]; Elf64_Rela rel; uint64_t slot, value; } image;
static image game, plugin; static uint8_t raw[256], nrr[256] = "NRR0";

static void fixture(module_t *m, image *im, const char *name) {
    m->base = (uint8_t *)im; m->size = sizeof *im; snprintf(m->name, sizeof m->name, "%s", name);
    m->symtab = im->sym; m->strtab = im->names; m->dyn = im->dyn; m->nsym = N + 2;
    size_t at = 1;
    for (int i = 1; i <= SHARED; i++) {
        const char *s = i == SHARED ? "shared" : EXPORT[i - 1].name;
        int here = i == SHARED || im == &plugin;
        im->sym[i] = (Elf64_Sym){.st_name = (uint32_t)at, .st_info = 1 << 4, .st_shndx = here ? 1 : 0,
                                 .st_value = i == SHARED ? offsetof(image, value) : (uintptr_t)EXPORT[i - 1].fn - (uintptr_t)im};
        at += (size_t)sprintf(im->names + at, "%s", s) + 1;
    }
    im->rel = (Elf64_Rela){.r_offset = offsetof(image, slot), .r_info = (uint64_t)SHARED << 32 | R_AARCH64_ABS64};
    im->dyn[0] = (Elf64_Dyn){.d_tag = DT_RELA, .d_un.d_ptr = offsetof(image, rel)};
    im->dyn[1] = (Elf64_Dyn){.d_tag = DT_RELASZ, .d_un.d_val = sizeof im->rel};
    build_symhash(m);
}

int main(void) {
    g_nmod = 2; g_mod_capacity = 2; g_mod = calloc(2, sizeof *g_mod); g_loaded = calloc(2, sizeof *g_loaded); assert(g_mod && g_loaded);
    fixture(&g_mod[0], &game, "main"); g_mod[0].loaded = 1; g_loaded[g_nloaded++] = &g_mod[0];
    module_t *m = &g_mod[1]; fixture(m, &plugin, "nro0");
    m->nro = 1; m->data_off = offsetof(image, slot); m->pristine_len = 16; m->key_page_off = sizeof plugin;
    m->init = (uintptr_t)p_init - (uintptr_t)m->base; m->fini = (uintptr_t)p_fini - (uintptr_t)m->base;
    memcpy(raw + 0x10, "NRO0", 4); *(uint32_t *)(raw + 0x18) = sizeof raw; plat_sha256(raw, sizeof raw, m->sha256);

    uint8_t *work; assert(!posix_memalign((void **)&work, MB2, WORK));
    uint64_t config[2] = {MB2, MB2}, info[5] = {(uint64_t)nrr, sizeof nrr, (uint64_t)raw, sizeof raw, MB2};
    for (int round = 0; round < 2; round++) {   // a second environment starts from the plugin's own data again
        void *h = NULL; steps = 0; plugin.value = 1 + (uint64_t)round;
        h_jit_Destroy(NULL);
        assert(h_jit_Initialize() == 0 && h_jit_Create(&h, config, info, work, WORK) == 0 && h);
        assert(steps == 5); for (int i = 0; i < 5; i++) assert(order[i] == i + 1);
        assert(plugin.value == 1 && plugin.slot == (uint64_t)&plugin.value);   // its own symbol, not the game's of the same name
        assert(!guest_sym("nnjitpluginControl") && guest_sym("shared") == &game.value);   // and the game sees none of the plugin's
        jit_info where = h_jit_Info(h);
        assert(where.rx == seen.user_rx.offset && where.rx_size == MB2 && where.ro == seen.user_ro.offset && where.ro_size == MB2 && seen.tmem.offset == (uint64_t)work + 2 * MB2);

        uint32_t in = 5, out = 0; assert(h_jit_Control(h, 3, &in, 4, &out, 4) == 3 && out == 82);
        jit_range code, data, code_in = {64, 256}, data_in = {128, 64};
        for (uint16_t v = 1000; v < 1003; v++) {   // rewritten at the same place each time: stale instructions would return the first number
            assert(h_jit_Generate(&code, &data, h, 4, NULL, 0, &code_in, &data_in, &v, 2, NULL, 0) == 0);
            assert(code.offset == 64 && code.size == 8 && data.offset == 128 && *(uint32_t *)(where.ro + 128) == 42);
            assert(((int (*)(void))(where.rx + code.offset))() == v);
        }
        assert(h_jit_Generate(&code, &data, h, 9, NULL, 0, &code_in, &data_in, NULL, 0, NULL, 0) == 5 && !code.size);
        uint64_t f = (uint64_t)game_function; jit_range big = {0, MB2};
        assert(h_jit_Generate(&code, &data, h, 3, &f, 8, &big, &data_in, NULL, 0, NULL, 0) == 0 && code.size == MB2 && ((int (*)(int))(where.rx))(41) == 42);
        assert(h_jit_Generate(NULL, NULL, h, 3, &f, 8, &big, &data_in, NULL, 0, NULL, 0) == 0);

        // A second environment while the first is in use: the plugin's data stays as it is, and each has its own memory
        uint8_t *work2; assert(!posix_memalign((void **)&work2, MB2, WORK));
        void *h2 = NULL; plugin.value = 9; steps = 0;
        assert(h_jit_Create(&h2, config, info, work2, WORK) == 0 && h2 != h && plugin.value == 9 && steps == 2 && order[0] == 2 && order[1] == 5);   // its version and its own memory; what sets up the image ran already
        jit_info where2 = h_jit_Info(h2); assert(where2.rx != where.rx && where2.ro != where.ro);
        worker w[2] = {{h, where, 1}, {h, where, 2}}; pthread_t t[2];
        for (int i = 0; i < 2; i++) assert(!pthread_create(&t[i], NULL, work_thread, &w[i]));
        work_thread(&(worker){h2, where2, 3});
        for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
        h_jit_Destroy(h2); assert(finis == round); free(work2);
        assert(h_jit_Control(h, 3, &in, 4, &out, 4) == 3 && out == 82);
        h_jit_Destroy(h); assert(finis == round + 1);
    }
    jit_range end = {MB2 - 8, 8}, past = {MB2 - 4, 8}, wrap = {~0ull, 8};
    assert(jit_inside(&end, MB2) && !jit_inside(&past, MB2) && !jit_inside(&wrap, MB2));
    assert(!jit_check((uint32_t[]){0x52800000, RET}, 2) && jit_check((uint32_t[]){RET, 0xd4000101}, 2) && jit_check((uint32_t[]){0xd53bd061}, 1) && !jit_check((uint32_t[]){0xd53bd041}, 1));
    puts("nn::jit: plugin loaded alone, code generated and run: OK");
    return 0;
}
