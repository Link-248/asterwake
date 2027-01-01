// Synthetic modules exercise real relocation and nn::ro calls; no game files or executable guest code required.
#include "guest/loader.c"
#include "guest/arm32_hooks.h"
static void synthetic_call(void *addr);
#define guest_call(fn, ...) synthetic_call(fn)
#include "guest/hle_ro.c"
#undef guest_call
void dm_thread_service_connect(void) {}   // threads started so far have nothing to wait for here
#include <assert.h>
#include <stddef.h>
#include <unistd.h>

struct dm_flags g_flag;
uint64_t now_ns(void) { return 0; }
void gate_register(uint64_t a, const char *k, int n, uint64_t o) { (void)a; (void)k; (void)n; (void)o; }
void hlecount_seal(void) {}
void *hlecount_wrap(const char *kind, const char *name, void *fn) { (void)kind; (void)name; return fn; }
static uint64_t missing;
uint64_t resolve_import(module_t *m, const char *name) { (void)m; (void)name; return (uint64_t)&missing; }
int hle_implements(const char *name) { return !strcmp(name, "vkGetInstanceProcAddr"); }
int svc_nro_deactivate(module_t *m) { m->loaded = 0; return 1; }   // no memory mappings in this fixture

typedef struct {
    uint64_t header;
    uint8_t init, fini;
    Elf64_Sym sym[4];
    char names[32];
    Elf64_Dyn dyn[3];
    Elf64_Rela rel[5];
    uint64_t slots[3], value, bss;
} image;
static image images[3];
static uint8_t raw[2][128];
static ro_module handles[2];
static int inits, finis;
// Keep entry points inside each synthetic image. A host function can be
// below the image, so its distance from the base need not fit an RVA.
static void synthetic_call(void *addr) {
    assert(guest_sym("shared"));
    for (int i = 1; i <= 2; i++) {
        if (addr == &images[i].init) { inits++; return; }
        if (addr == &images[i].fini) { finis++; return; }
    }
    assert(0);
}

static void fixture(int i) {
    image *im = &images[i]; module_t *m = &g_mod[i];
    m->base = (uint8_t *)im; m->size = sizeof *im;
    snprintf(m->name, sizeof m->name, "test%d", i);
    memcpy(im->names, "\0shared\0late\0absent\0", 20);
    m->symtab = im->sym; m->strtab = im->names; m->nsym = 4; m->dyn = im->dyn;
    im->sym[1] = (Elf64_Sym){.st_name = 1, .st_info = 1 << 4, .st_shndx = i ? 1 : 0, .st_value = offsetof(image, value)};
    im->sym[2] = (Elf64_Sym){.st_name = 8, .st_info = STB_WEAK << 4, .st_shndx = i == 1 ? 1 : 0, .st_value = offsetof(image, value)};
    im->sym[3] = (Elf64_Sym){.st_name = 13, .st_info = STB_WEAK << 4};
    im->dyn[0] = (Elf64_Dyn){.d_tag = DT_RELA, .d_un.d_ptr = offsetof(image, rel)};
    im->dyn[1] = (Elf64_Dyn){.d_tag = DT_RELASZ, .d_un.d_val = sizeof im->rel};
    // NONE has no slot, both as an all-zero entry and when it names a symbol that will bind later.
    im->header = 42;
    im->rel[1] = (Elf64_Rela){.r_offset = offsetof(image, value), .r_info = (uint64_t)1 << 32};
    for (int k = 0; k < 3; k++) im->rel[k + 2] = (Elf64_Rela){.r_offset = offsetof(image, slots) + 8 * k, .r_info = (uint64_t)(k + 1) << 32 | R_AARCH64_ABS64, .r_addend = k == 0 ? 8 : 0};
    build_symhash(m);
    if (!i) { m->loaded = 1; g_loaded[g_nloaded++] = m; return; }
    m->nro = 1; m->data_off = offsetof(image, slots); m->pristine_len = offsetof(image, bss) - m->data_off; m->key_page_off = sizeof *im;
    im->value = 123;
    uint8_t *h = raw[i - 1]; memcpy(h + 0x10, "NRO0", 4); *(uint32_t *)(h + 0x18) = sizeof raw[0]; h[0x40] = (uint8_t)i;
    *(uint32_t *)(h + 0x38) = 32; m->nro_size = sizeof raw[0]; CC_SHA256(h, sizeof raw[0], m->sha256);
    m->init = offsetof(image, init); m->fini = offsetof(image, fini);
}
static void load(int i) { assert(h_ro_LoadModule(&handles[i - 1], raw[i - 1], NULL, 32, 1) == 0); }
static void unload(int i) { h_ro_UnloadModule(&handles[i - 1]); assert(!g_mod[i].loaded); }

static void failed_calls(void) {
    uint8_t other[sizeof raw[0]]; memcpy(other, raw[0], sizeof other); other[sizeof other - 1] ^= 1;   // in no manifest
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    uint32_t mask = dm_log_mask; dm_log_mask = 0;
    Result a = h_ro_RegisterModuleInfoKind(NULL, raw[0], 7);
    Result b = h_ro_LoadModule2(&handles[0], other, NULL, 32, 1, 1);
    Result c = h_ro_RegisterModuleInfo(NULL, raw[0]);
    fflush(stderr);
    long first = ftell(log);
    assert(first > 0);
    assert(h_ro_RegisterModuleInfoKind(NULL, raw[0], 11) == a);
    assert(h_ro_LookupSymbol(NULL, "other_miss") == RO_SYMBOL_NOT_FOUND);
    fflush(stderr);
    assert(ftell(log) == first);
    dm_log_recent_services(a);
    fflush(stderr);
    dm_log_mask = mask;
    assert(dup2(saved, STDERR_FILENO) >= 0); close(saved);
    char msg[2048] = {0};
    rewind(log); fread(msg, 1, sizeof msg - 1, log); fclose(log);
    assert(a == 0x216 && b == a && c == a);
    assert(strstr(msg, "ro::RegisterModuleInfo(") && strstr(msg, "kind=7"));
    assert(strstr(msg, "ro::LoadModule(") && strstr(msg, "size=0x20") && strstr(msg, "flag=1"));
    assert(strstr(msg, "bad magic") && strstr(msg, "result=0x216"));
    assert((size_t)first < sizeof msg && strstr(msg + first, "kind=11") && !strstr(msg, "other_miss"));
}

static int caller;
void *dm_bigstack_caller(void *ra) { (void)ra; return images[caller].slots; }
static void manual_lookup_slot(void) {
    static struct { Elf64_Sym sym[2]; char names[80]; void **slot; } im;
    strcpy(im.names + 1, "_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE");
    im.sym[1] = (Elf64_Sym){.st_name = 1, .st_shndx = 1, .st_value = (uintptr_t)&im.slot - (uintptr_t)&im};
    module_t m = {.base = (uint8_t *)&im, .size = sizeof im, .data_off = im.sym[1].st_value, .symtab = im.sym, .strtab = im.names, .nsym = 2};
    build_symhash(&m); init_manual_lookup(&m);
    assert(im.slot && !*im.slot); *im.slot = &im; void **was = im.slot; init_manual_lookup(&m); assert(im.slot == was && *was == &im);   // one slot for every module
    im.slot = NULL; m.data_off = sizeof im; init_manual_lookup(&m); assert(!im.slot);   // not in the module's data: left alone
}
int main(void) {
    manual_lookup_slot();
    FILE *manifest = tmpfile(); assert(manifest);
    fputs("# NRO manifest\n\nrefused 00 128\n", manifest);
    for (int i = 0; i < 1432; i++) fprintf(manifest, "nro%d 00 128\n", i);
    rewind(manifest); allocate_modules(3, manifest);
    assert(g_mod_capacity == 1435 && ftell(manifest) == 0); fclose(manifest);
    g_nmod = 3; for (int i = 0; i < 3; i++) fixture(i);
    // An NRO's imports count, loaded or not (Mario Tennis Fever: main is a boot stub, and the game's code is one NRO): test2 imports "late", no module is named main
    assert(dm_game_imports("lat") && !dm_game_imports("nothing"));
    relocate(&g_mod[0]);
    assert(images[0].header == 42 && images[0].value == 0);
    assert(images[0].slots[0] == (uint64_t)&missing + 8);
    assert(images[0].slots[1] == 0 && images[0].slots[2] == 0);
    assert(!guest_sym("shared"));
    size_t size = 0; assert(h_ro_GetBufferSize(&size, raw[0]) == 0 && size == 32);

    assert(!g_mod[1].pristine && !g_mod[2].pristine);
    load(2); load(1);   // deliberately opposite to manifest/hash order
    assert(images[0].value == 0 && images[1].value == 123 && images[2].value == 123);
    assert(g_mod[1].pristine && g_mod[2].pristine);
    uint64_t second = (uint64_t)&images[2].value, first = (uint64_t)&images[1].value;
    assert((uint64_t)guest_sym("shared") == second);
    assert(images[0].slots[0] == second + 8 && images[1].slots[0] == second + 8);
    assert(images[0].slots[1] == first && images[2].slots[1] == first);
    assert(images[0].slots[2] == 0);
    uintptr_t p; assert(h_ro_LookupModuleSymbol(&p, &handles[0], "shared") == 0 && p == first);
    assert(h_ro_LoadModule(&handles[0], raw[0], NULL, 32, 1) != 0);

    // A lookup by name at run time gives what an import is bound to: the host's replacement where it has one
    assert(h_ro_LookupSymbol(&p, "shared") == 0 && p == second);
    // The activation list is main, test2, test1. Neither lookup should depend on the order of the hashes in the manifest.
    assert(h_ro_LookupNext(&p, "shared") == 0 && p == second);
    caller = 2; assert(h_ro_LookupNext(&p, "shared") == 0 && p == first);
    caller = 1; assert(h_ro_LookupNext(&p, "shared") == RO_SYMBOL_NOT_FOUND && p == first);
    caller = 0;
    { static int ours; static const hle_force_ent ent = {.name = "shared", .fn = &ours}; static unsigned hits, idx[2] = {1, 1};
      g_force = &ent; g_nforce = 1; g_force_hits = &hits; g_fidx = idx; g_fmask = 1; idx[(sym_hash("shared") + 1) & 1] = 0;
      assert(h_ro_LookupSymbol(&p, "shared") == 0 && p == (uintptr_t)&ours && hits == 1);
      g_force = NULL; g_nforce = 0; g_fmask = 0; g_fidx = NULL; }
    assert(h_ro_LookupSymbol(&p, "vkGetInstanceProcAddr") == 0 && p == (uintptr_t)&missing);
    // Looking up the same absent definition through any entry point must
    // report SymbolNotFound and leave the destination alone.
    uintptr_t sentinel = p;
    assert(h_ro_LookupAtBase(&p, (uintptr_t)g_mod[1].base, "absent") == 0xa16 && p == sentinel);
    assert(h_ro_LookupNext(&p, "absent") == 0xa16 && p == sentinel);
    Result global = h_ro_LookupSymbol(&p, "absent");
    Result local = h_ro_LookupModuleSymbol(&p, &handles[0], "absent");
    assert(global == 0xa16 && local == 0xa16 && p == sentinel);

    unload(2);
    assert((uint64_t)guest_sym("shared") == first && images[0].slots[0] == first + 8);
    assert(h_ro_LookupModuleSymbol(&p, &handles[1], "shared") != 0);
    caller = 2; assert(h_ro_LookupNext(&p, "shared") == RO_SYMBOL_NOT_FOUND);
    images[2].value = 999; images[2].bss = 456; load(2);
    assert(images[2].value == 123 && images[2].bss == 0 && images[2].slots[0] == first + 8);
    assert((uint64_t)guest_sym("shared") == first);
    assert(h_ro_LookupNext(&p, "shared") == RO_SYMBOL_NOT_FOUND);   // reloaded at the end
    caller = 1; assert(h_ro_LookupNext(&p, "shared") == 0 && p == second);
    caller = 0; assert(h_ro_LookupNext(&p, "shared") == 0 && p == first);
    unload(1);
    assert(images[0].slots[0] == second + 8 && images[0].slots[1] == 0 && images[2].slots[1] == 0);
    unload(2);
    assert(!guest_sym("shared") && images[0].slots[0] == (uint64_t)&missing + 8);
    assert(inits == 3 && finis == 3);

    // The last manifest slot must support the same lookup, relocation and unload lifecycle as the first ones.
    module_t *first_slot = &g_mod[1];
    int last = g_mod_capacity - 1;
    g_mod[last] = g_mod[2]; memset(&g_mod[2], 0, sizeof g_mod[2]); g_nmod = g_mod_capacity;
    load(2);
    assert(handles[1].module == &g_mod[last] && &g_mod[1] == first_slot);
    assert(nro_find(g_mod[last].sha256) == &g_mod[last]);
    assert((uint64_t)guest_sym("shared") == second && images[0].slots[0] == second + 8);
    uintptr_t at = 0, base = 0; size_t span = 0;
    assert(h_ro_LookupNext(&at, "shared") == 0 && at == second && h_ro_LookupNext(&at, "none") == RO_SYMBOL_NOT_FOUND);
    assert(h_ro_LookupAtBase(&at, (uintptr_t)g_mod[last].base, "shared") == 0 && at == second && h_ro_LookupAtBase(&at, (uintptr_t)g_mod[last].base + 8, "shared") == RO_SYMBOL_NOT_FOUND);
    assert(h_ro_ModuleRange(&base, &span, second) && base == (uintptr_t)g_mod[last].base && span == g_mod[last].size && !h_ro_ModuleRange(&base, &span, 16));
    h_ro_UnloadModule(&handles[1]); assert(!g_mod[last].loaded && !guest_sym("shared"));
    assert(!h_ro_ModuleRange(&base, &span, second) && h_ro_LookupNext(&at, "shared") == RO_SYMBOL_NOT_FOUND);

    failed_calls();
    // An online library is not loaded, and the game is told it was: registering and loading succeed, its functions are there and offline, and another name is not
    memcpy(g_refused[0], g_mod[1].sha256, 32); g_nrefused = 1;
    uint8_t nrr[0x500] = {0}; memcpy(nrr, "NRR0", 4); *(uint32_t *)(nrr + 0x340) = 0x350; *(uint32_t *)(nrr + 0x344) = 1;
    memcpy(nrr + 0x350, g_mod[1].sha256, 32);
    assert(h_ro_RegisterModuleInfo(NULL, nrr) == 0);
    nrr[5] = 1; assert(h_ro_RegisterModuleInfo(NULL, nrr) == 0);   // the Switch 2's longer header
    assert(h_ro_LoadModule(&handles[0], raw[0], NULL, 32, 1) == 0 && handles[0].state == 1 && !g_mod[1].loaded);
    assert(h_ro_LookupModuleSymbol(&p, &handles[0], "EOS_Initialize") == 0 && ((int32_t (*)(const void *))p)(NULL) == EOS_NOT_IMPLEMENTED);
    assert(h_ro_LookupModuleSymbol(&p, &handles[0], "EOS_Platform_Create") == 0 && ((int64_t (*)(void))p)() == 0);
    assert(h_ro_LookupModuleSymbol(&p, &handles[0], "shared") == RO_SYMBOL_NOT_FOUND);
    h_ro_UnloadModule(&handles[0]); assert(!handles[0].state && h_ro_LookupModuleSymbol(&p, &handles[0], "EOS_Initialize") == RO_FAIL);
    for (int i = 0; i < g_nmod; i++) { free(g_mod[i].symh); free(g_mod[i].pristine); }
    free(g_mod); free(g_loaded);
    puts("NRO relocation, load order, lifecycle, weak symbols and refusal: OK");
    return 0;
}
