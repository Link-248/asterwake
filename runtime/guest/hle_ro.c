// nn::ro (loading NRO modules at run time): on the real device it connects to the ldr:ro service. The host has no such service; running the SDK's Initialize as is reads a null session in InitializeWithPortName and crashes (Engage).
// Engage (Unity) imports 8 ro interfaces but its RomFS has no .nro / .nrr: at startup it only calls Initialize, and symbol lookups go through LookupSymbol.
// Super Smash Bros. Ultimate loads its fighters' code as NROs (98 in data.arc, registered by .nrr/cross2_*.nrr). The service's only part in the SDK's LoadModule is mapping the image
// (SDK 8.2.1 LoadModuleInternal, sdk+0x347460: ldr:ro LoadNro; then the SDK zeroes bss, relocates through rtld's module lists, calls the module's init and binds the earlier modules'
// variables). The host replaces rtld, so it takes over the whole call: the NROs were rewritten offline and mapped at start (loader.c "NRO modules"); LoadModule finds the one whose
// SHA-256 is the image's (what the NRR registers), relocates it against the modules loaded now and calls its DT_INIT, as the SDK does. The image and buffer the game passes stay unused
// (on Horizon they become the module's memory; the game keeps them until UnloadModule).
#include "hle.h"
#include "base/service_log.h"
#include "arm32_hooks.h"

#define RO_FAIL ((Result)(22 | (1 << 9)))   // fallback for failures without a more specific result here
#define RO_NOT_NRO ((Result)0x816)           // the SDK's result for an image without NRO0 (sdk+0x3471e8)
#define RO_SYMBOL_NOT_FOUND ((Result)0xa16)  // the SDK's result for an absent definition
static Result ro_symbol(uintptr_t *out, void *p) {
    if (!p) return RO_SYMBOL_NOT_FOUND;
    if (out) *out = (uintptr_t)p;
    return 0;
}
static pthread_mutex_t g_ro_mu = PTHREAD_MUTEX_INITIALIZER;   // the SDK holds g_RoLock over a load as well

HLE_FORCE("_ZN2nn2ro10InitializeEv", "connect to the ldr:ro service; the host has none, symbol lookups search the loaded modules directly", Result, h_ro_Initialize, void) { LOGQ(hle, "init takeover: ro::Initialize (no-op)"); dm_thread_service_connect(); return 0; }

HLE_FORCE("_ZN2nn2ro12LookupSymbolEPmPKc", "look up a definition by name in the loaded modules", Result, h_ro_LookupSymbol, uintptr_t *out, const char *name) {
    // As an import of that name is bound: the host's replacement, else the module's own (err::ShowApplicationError looked up this way ran the SDK's, which needs the applet service and crashed).
    // Then the graphics driver, which on the console is a module of its own (RenderDragon asks here for vkGetInstanceProcAddr); both from nxnative's notes
    void *guest_lookup_symbol(const char *name); int hle_implements(const char *name); uint64_t resolve_import(module_t *m, const char *name);
    void *p = !name ? NULL : g_is_arm32 ? arm32_lookup(name) : guest_lookup_symbol(name);
    if (!p && name && !g_is_arm32 && !strncmp(name, "vk", 2) && hle_implements(name)) p = (void *)resolve_import(NULL, name);
    static int n; if (n++ < 40) LOGQ(hle, "ro::LookupSymbol %s → %p", name ? name : "(null)", p);
    if (!p) DM_SERVICE_NOTE(1, RO_SYMBOL_NOT_FOUND, "ro::LookupSymbol(name=%.144s) missing definition", name ? name : "(null)");
    return ro_symbol(out, p);
}

// The SDK walks rtld's module lists for these three, which are empty under the host's loader: they answer from the module table
HLE_FORCE("_ZN2nn2ro21GetModuleAddressRangeEPmS1_m", "the loaded module holding an address", bool, h_ro_ModuleRange, uintptr_t *base, size_t *size, uintptr_t addr) {
    module_t *m = module_of((const void *)addr);
    if (!m || !m->loaded) return false;
    *base = (uintptr_t)m->base; *size = m->size; return true;
}
HLE_FORCE("_ZN2nn2ro18LookupModuleSymbolEPmmPKc", "look up a definition in the module at this base", Result, h_ro_LookupAtBase, uintptr_t *out, uintptr_t base, const char *name) {
    module_t *m = module_of((const void *)base);
    void *p = name && m && m->loaded && (uintptr_t)m->base == base ? module_sym(m, name) : NULL;
    if (!p) DM_SERVICE_NOTE(0, RO_SYMBOL_NOT_FOUND, "ro::LookupModuleSymbol(base=%p name=%.128s)", (void *)base, name ? name : "(null)");
    return ro_symbol(out, p);
}
HLE_FORCE("_ZN2nn2ro16LookupNextSymbolEPmPKc", "look up a definition in the modules after the caller's", Result, h_ro_LookupNext, uintptr_t *out, const char *name) {
    module_t *m = module_of(dm_bigstack_caller(__builtin_return_address(0)));
    void *p = guest_sym_after(m, name);
    if (!p) DM_SERVICE_NOTE(0, RO_SYMBOL_NOT_FOUND, "ro::LookupNextSymbol(after=%s name=%.128s)", m ? m->name : "?", name ? name : "(null)");
    return ro_symbol(out, p);
}
// Epic Online Services is never loaded (h_ro_LoadModule). An import nothing defines returns 0, which here means success, and the game goes on to use a null platform (Teenage Mutant
// Ninja Turtles: Shredder's Revenge). HLE, not HLE_FORCE: a module that does define it wins
#define EOS_NOT_IMPLEMENTED 16
HLE("EOS_Initialize", int32_t, h_eos_Initialize, const void *options) { (void)options; LOGQ(hle, "EOS_Initialize: offline, not available"); return EOS_NOT_IMPLEMENTED; }

// nn::ro::Module as the SDK fills it (LoadModuleInternal): +0 the module object (RoModule, inside the NRO on Horizon; the host's module_t here), +8 state (1 = loaded), +0x10 image, +0x18 buffer
typedef struct { void *module; uint32_t state, pad; const void *image; void *buffer; } ro_module;
typedef struct { uint32_t module, state, image, buffer; } ro_module32;   // a 32-bit game's; module: its address there
static module_t *module_from(const void *mod) {
    const ro_module *rm = mod; const ro_module32 *r32 = mod;
    if (g_is_arm32) {
        for (int i = 0; mod && r32->state == 1 && i < g_nmod; i++) if (g_mod[i].nro && g_mod[i].loaded && g_mod[i].guest_base32 == r32->module) return &g_mod[i];
        return NULL;
    }
    if (!rm || rm->state != 1) return NULL;
    for (int i = 0; i < g_nmod; i++) if (rm->module == (void *)&g_mod[i] && g_mod[i].nro && g_mod[i].loaded) return &g_mod[i];
    return NULL;
}

// An online SDK (Epic Online Services: nro_refused, or its export EOS_Platform_Create) is never loaded, whatever the game: the host cannot serve it, and the real one would at best fail
// its login and at worst wait on time-outs or contact Epic's servers. The game is told that the load worked: some take the load for granted and stop themselves on any error (Result 0x216
// at the start of five games in players' reports). What they find is a library that is offline: EOS_Initialize answers not implemented, every other function 0, a null platform
static module_t g_offline = {.name = "offline"};
static int64_t eos_nothing(void) { return 0; }
static int offline_is(const void *mod) {
    if (!mod) return 0;
    return g_is_arm32 ? ((const ro_module32 *)mod)->state == 1 && ((const ro_module32 *)mod)->module == 1 : ((const ro_module *)mod)->state == 1 && ((const ro_module *)mod)->module == &g_offline;
}
static Result offline_load(void *mod, const void *image, void *buf) {
    if (mod && g_is_arm32) *(ro_module32 *)mod = (ro_module32){1, 1, arm32_out(GUEST_P(image)), arm32_out(GUEST_P(buf))};
    else if (mod) *(ro_module *)mod = (ro_module){.module = &g_offline, .state = 1, .image = image, .buffer = buf};
    LOG("ro::LoadModule: an online library (Epic Online Services) is not loaded, the game plays offline");
    return 0;
}
static void *offline_sym(const char *name) {
    if (!name || strncmp(name, "EOS_", 4)) return NULL;
    return strcmp(name, "EOS_Initialize") ? (void *)eos_nothing : (void *)h_eos_Initialize;
}

HLE_FORCE("_ZN2nn2ro18LookupModuleSymbolEPmPKNS0_6ModuleEPKc", "look up a definition by name in one loaded NRO", Result, h_ro_LookupModuleSymbol, uintptr_t *out, const void *mod, const char *name) {
    module_t *m = offline_is(mod) ? &g_offline : module_from(mod); void *p = m == &g_offline ? offline_sym(name) : m && name ? module_sym(m, name) : NULL;
    // A name the loaded module does not define fails on Horizon too (ldr:ro's not-found result), and games probe for one: Portal's Source engine asks each module for BuiltDebug, which
    // only its debug builds define. Only a module the host does not know is wrong
    if (!m) {
        DM_SERVICE_NOTE(1, RO_FAIL, "ro::LookupModuleSymbol(module=%p name=%.116s) unloaded module", mod, name ? name : "(null)");
        return RO_FAIL;
    }
    if (!p) DM_SERVICE_NOTE(0, RO_SYMBOL_NOT_FOUND, "ro::LookupModuleSymbol(module=%s name=%.128s)", m->name, name ? name : "(null)");
    return ro_symbol(out, p);
}

// As the SDK computes it (sdk+0x3471c0, no service): the bss size from the NRO header
HLE_FORCE("_ZN2nn2ro13GetBufferSizeEPmPKv", "the bss size from the NRO header, as the SDK computes it", Result, h_ro_GetBufferSize, size_t *out, const void *image) {
    const uint8_t *h = image;
    if (!h || memcmp(h + 0x10, "NRO0", 4)) {
        DM_SERVICE_NOTE(0, RO_NOT_NRO, "ro::GetBufferSize(image=%p) bad magic", image);
        return RO_NOT_NRO;
    }
    if (out) *out = *(const uint32_t *)(h + 0x38);
    return 0;
}

static Result ro_load_module(void *mod, const void *image, void *buf, size_t size, int flag, int extra) {
    uint32_t n = 0;
    char hx[17] = "?";
#define REJECT_LOAD(red, code, reason) do { \
    DM_SERVICE_NOTE(red, code, "ro::LoadModule(image=%p buf=%p size=%#zx flag=%d extra=%d) %s, %s… (%u bytes)", image, buf, size, flag, extra, reason, hx, n); \
    return code; \
} while (0)
    const uint8_t *h = image;
    if (!h || memcmp(h + 0x10, "NRO0", 4)) REJECT_LOAD(0, RO_NOT_NRO, "bad magic");
    n = *(const uint32_t *)(h + 0x18);
    uint8_t sha[32]; plat_sha256(h, n, sha);
    for (int k = 0; k < 8; k++) snprintf(hx + 2 * k, 3, "%02x", sha[k]);
    if (nro_refused(sha)) return offline_load(mod, image, buf);   // prepare/formats/nro_collect.py ONLINE_SDKS left it out of the pack
    pthread_mutex_lock(&g_ro_mu);
    module_t *m = nro_find(sha);
    if (!m) { pthread_mutex_unlock(&g_ro_mu); REJECT_LOAD(1, RO_FAIL, "no rewritten NRO in nro.tsv"); }
    if (module_sym(m, "EOS_Platform_Create")) { pthread_mutex_unlock(&g_ro_mu); return offline_load(mod, image, buf); }   // an older nro.tsv has it
    if (m->loaded) { pthread_mutex_unlock(&g_ro_mu); REJECT_LOAD(1, RO_FAIL, "already loaded"); }
#undef REJECT_LOAD
    if (m->nro_size != n) LOG("[RED] ro::LoadModule: %s is %u bytes, nro.tsv says %u", m->name, n, m->nro_size);
    nro_load(m);
    ro_module *rm = mod;
    if (rm && g_is_arm32) *(ro_module32 *)mod = (ro_module32){m->guest_base32, 1, arm32_out(GUEST_P(image)), arm32_out(GUEST_P(buf))};
    else if (rm) { rm->module = m; rm->state = 1; rm->image = image; rm->buffer = buf; }
    pthread_mutex_unlock(&g_ro_mu);
    LOGQ(hle, "ro::LoadModule %s (SHA-256 %s…, %u bytes, buffer %#zx, bind %s): init %s", m->name, hx, n, size, flag & 1 ? "now" : "lazy", m->init ? "called" : "none");
    if (m->init) guest_call(m->base + m->init, 0, 0, 0, 0);   // as RoModule::CallInit: the module's _init (registers it and runs its init_array)
    return 0;
}

HLE_FORCE("_ZN2nn2ro10LoadModuleEPNS0_6ModuleEPKvPvmi", "load an NRO rewritten offline (loader.c): found by the image's SHA-256, relocated against the loaded modules, its init called",
          Result, h_ro_LoadModule, void *mod, const void *image, void *buf, size_t size, int flag) {
    return ro_load_module(mod, image, buf, size, flag, -1);
}

// SDK 19 adds a bool after the bind flag (Hades II imports only this form, for its Epic Online Services NRO)
HLE_FORCE("_ZN2nn2ro10LoadModuleEPNS0_6ModuleEPKvPvmib", "load an NRO rewritten offline (as the form without the bool)", Result, h_ro_LoadModule2, void *m, const void *image, void *buf, size_t size, int flag, int b) {
    return ro_load_module(m, image, buf, size, flag, b);
}

HLE_FORCE("_ZN2nn2ro8FinalizeEv", "Initialize opened no ldr:ro session", void, h_ro_Finalize, void) { }

HLE_FORCE("_ZN2nn2ro12UnloadModuleEPNS0_6ModuleE", "unload an NRO: its fini, then out of the symbol lookups", void, h_ro_UnloadModule, void *mod) {
    if (offline_is(mod)) { memset(mod, 0, g_is_arm32 ? 8 : 16); return; }
    module_t *m = module_from(mod);
    if (!m || !m->loaded) { LOG("[RED] ro::UnloadModule: not a loaded module (%p)", mod); return; }
    if (m->fini) guest_call(m->base + m->fini, 0, 0, 0, 0);   // as RoModule::CallFini
    pthread_mutex_lock(&g_ro_mu);
    nro_unload(m);
    if (g_is_arm32) ((ro_module32 *)mod)->state = ((ro_module32 *)mod)->module = 0;
    else { ((ro_module *)mod)->state = 0; ((ro_module *)mod)->module = NULL; }
    pthread_mutex_unlock(&g_ro_mu);
}

// The NRRs only register hashes with the service, which checks a module's hash against them at load. The host's modules are the ones the NSP script found by those hashes
// (prepare/formats/nro_collect.py), so there is nothing to check: success
static Result ro_register(const void *nrr, uint32_t kind) {
    const uint8_t *r = nrr;
    if (!r || memcmp(r, "NRR0", 4)) {
        DM_SERVICE_NOTE(0, RO_FAIL, "ro::RegisterModuleInfo(nrr=%p kind=%u) bad magic", nrr, kind);
        return RO_FAIL;
    }
    // Version 1 (the byte at +5; the Switch 2's: Mario Tennis Fever) has a header 0x180 bytes longer, the same fields after it: program ID +0x4b0, size +0x4b8, hash table +0x4c0, count +0x4c4
    uint32_t cnt = *(const uint32_t *)(r + (r[5] == 1 ? 0x4c4 : 0x344));
    static int n; if (n++ < 20) LOGQ(hle, "ro::RegisterModuleInfo: NRR with %u hashes", cnt);
    return 0;
}

HLE_FORCE("_ZN2nn2ro18RegisterModuleInfoEPNS0_16RegistrationInfoEPKv", "register an NRR: nothing to check, the host's NROs were collected by its hashes", Result, h_ro_RegisterModuleInfo, void *info, const void *nrr) {
    (void)info;
    return ro_register(nrr, 0);
}

HLE_FORCE("_ZN2nn2ro20UnregisterModuleInfoEPNS0_16RegistrationInfoE", "NRRs are not registered", void, h_ro_UnregisterModuleInfo, void *info) { (void)info; }

HLE_FORCE("_ZN2nn2ro18RegisterModuleInfoEPNS0_16RegistrationInfoEPKvj", "register an NRR of a given kind: as without it", Result, h_ro_RegisterModuleInfoKind, void *info, const void *nrr, uint32_t kind) { (void)info; return ro_register(nrr, kind); }
