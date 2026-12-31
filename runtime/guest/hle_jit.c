// nn::jit (code a game generates while it runs). On Horizon the jit service loads the game's plugin, an NRO from the game's own files, into a process of its own and maps the code
// memory twice: writable there, executable in the game. The game then asks the plugin for code (GenerateCode) and passes it commands (Control).
// The host has no service process, so it takes over the whole API. The plugin was rewritten offline like every NRO the game registers (prepare/formats/nro_collect.py); it is loaded alone
// (loader.c nro_load_alone) and runs on the calling thread. Its state lives in the transfer memory the game gives it, as on Horizon.
// Android lets an app map memory it may both write and run, so plugin and game share one mapping.
// Generated code is not rewritten. It must not use what the rewriter replaces in the game's own code (supervisor calls, tpidrro_el0; x18 is not looked for): jit_check reports it.
// Super Mario 64 (3D All-Stars) has neither, nor x18, in the 14 MB it generates at its start (nxnative's notes, docs/reference/services.md).
// The layouts and the order of the plugin's calls come from nxnative's runtime/guest/hle_jit.c, Copyright (c) 2026 seedds, MIT License (LICENSE-MIT).
#include "hle.h"
#include <pthread.h>
#include <sys/mman.h>
#ifndef MAP_JIT
#define MAP_JIT 0   // Apple's flag for memory that is written and run
#endif
#if PLAT_APPLE
static void jit_writable(int on) { pthread_jit_write_protect_np(!on); }
#else
static void jit_writable(int on) { (void)on; }
#endif

#define JIT_ALIGN_MASK 0x1fffffull   // the SDK takes 2 MB multiples only
enum { JIT_DATA_MAX = 32 };          // GenerateCode's request bytes, zero-padded for the plugin
typedef struct { uint64_t offset, size; } jit_range;   // nn::jit::CodeRange: a part of the code or the data memory
typedef struct { jit_range user_rx, user_ro, tmem, sys_rx, sys_ro; } jit_config;   // what the plugin sees; sys_* is the service's own mapping, here the same one
// The SDK's environment: +8 to +0x28 are what GetJitEnvironmentInfo returns. The host's own fields follow
typedef struct { uint64_t rx, rx_size, ro, ro_size; } jit_info;
typedef struct jit_env {
    void *service; jit_info info; jit_config cfg; module_t *plugin;
    uint64_t (*generate)(int *ret, jit_range *code, jit_range *data, jit_config *cfg, uint64_t cmd, const void *in, size_t in_size, const jit_range *code_in, const jit_range *data_in,
                         const void *req, size_t req_size, void *out, size_t out_size);
    uint64_t (*control)(int *ret, jit_config *cfg, uint64_t cmd, const void *in, size_t in_size, void *out, size_t out_size);
    struct jit_env *next;   // g_jit_live
} jit_env;
static jit_env *g_jit_live; static pthread_mutex_t g_jit_mu = PTHREAD_MUTEX_INITIALIZER;   // the environments there are, and the lock every call into a plugin holds: two environments share its data (jit_start)
static bool jit_in_use(const module_t *m) { for (const jit_env *e = g_jit_live; e; e = e->next) if (e->plugin == m) return true; return false; }

// The functions the plugin looks up by name; on Horizon the service's own
static void jit_panic(const char *msg) { die("JIT plugin panic: %s", msg ? msg : "(null)"); }
static void jit_abort(const char *cond, const char *fn, const char *file, int line) { die("JIT plugin abort: %s in %s (%s:%d)", cond ? cond : "", fn ? fn : "", file ? file : "", line); }
static void jit_unexpected(const char *fn, const char *file, int line) { die("JIT plugin unexpected default: %s (%s:%d)", fn ? fn : "", file ? file : "", line); }
static void *jit_resolve(const char *name) {
    static const struct { const char *name; void *fn; } known[] = {
        {"memcpy", (void *)memmove /* the console's copies overlapping ranges right (vka_mem.c guest_copy) */}, {"memmove", (void *)memmove}, {"memset", (void *)memset}, {"PanicForPlugin", (void *)jit_panic},
        {"_ZN2nn4diag6detail9AbortImplEPKcS3_S3_i", (void *)jit_abort}, {"_ZN2nn6detail21UnexpectedDefaultImplEPKcS2_i", (void *)jit_unexpected},
    };
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) if (name && !strcmp(name, known[i].name)) return known[i].fn;
    LOG("[RED] JIT plugin asks for %s, which the host does not provide", name ? name : "(null)");
    return NULL;
}

static bool jit_inside(const jit_range *r, uint64_t size) { return r->offset <= size && r->size <= size - r->offset; }

// 1 when generated code holds an instruction the host cannot serve in code it did not rewrite
static int jit_check(const uint32_t *code, size_t n) {
    for (size_t i = 0; i < n; i++)
        if ((code[i] & 0xffe0001f) == 0xd4000001 || (code[i] & 0xffffffe0) == 0xd53bd060) {   // svc #n; mrs xN, tpidrro_el0
            static int red; if (!red++) LOG("[RED] jit: the generated code holds %08x at +%#zx, which needs the rewriter", code[i], i * 4);
            return 1;
        }
    return 0;
}

HLE_FORCE("_ZN2nn3jit10InitializeEv", "connects to the jit service; the host runs the plugin itself", Result, h_jit_Initialize, void) { dm_thread_service_connect(); return 0; }
HLE_FORCE("_ZN2nn3jit8FinalizeEv", "Initialize opened no session", void, h_jit_Finalize, void) { }

static module_t *jit_plugin(const uint64_t *info) {   // {NRR or NRO, its size} twice, in either order
    for (int k = 0; k < 2; k++) {
        const uint8_t *b = (const uint8_t *)info[2 * k]; uint64_t size = info[2 * k + 1];
        if (!b || size < 0x80 || memcmp(b + 0x10, "NRO0", 4)) continue;
        uint32_t n = *(const uint32_t *)(b + 0x18); if (n > size) n = (uint32_t)size;
        uint8_t sha[32]; plat_sha256(b, n, sha);
        module_t *m = nro_find(sha);
        if (!m) die("jit: the plugin (SHA-256 %02x%02x%02x%02x…, %u bytes) is not among the prepared modules", sha[0], sha[1], sha[2], sha[3], n);
        return m;
    }
    die("jit::CreateJitEnvironment: no NRO among the plugin buffers");
}

static void *jit_memory(uint64_t size, int exec) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE | (exec ? PROT_EXEC : 0), MAP_PRIVATE | MAP_ANON | (exec ? MAP_JIT : 0), -1, 0);
    if (p == MAP_FAILED) die("jit: no %s memory of %#llx bytes (%s)", exec ? "code" : "data", (unsigned long long)size, strerror(errno));
    return p;
}

static void *jit_entry(module_t *m, const char *name) {
    void *p = module_sym(m, name);
    if (!p) die("jit: %s has no %s", m->name, name);
    return p;
}

// The order in which the service brings a plugin up
static void jit_start(jit_env *e) {
    // The service loads a copy for each environment. The host has one image: loading it again would reset the data an environment in use works with, so a second one shares it. What
    // belongs to one environment lies in its own transfer memory
    module_t *m = e->plugin; bool shared = jit_in_use(m); if (!shared) nro_load_alone(m);
    e->generate = jit_entry(m, "nnjitpluginGenerateCode"); e->control = module_sym(m, "nnjitpluginControl");
    uint64_t (*version)(void) = jit_entry(m, "nnjitpluginGetVersion"); void (*configure)(uint32_t *) = jit_entry(m, "nnjitpluginConfigure");
    void (*prepared)(jit_config *) = jit_entry(m, "nnjitpluginOnPrepared"); void (*basic)(void *) = module_sym(m, "nnjitpluginResolveBasicSymbols");
    void (*diagnostics)(uint32_t, void **) = module_sym(m, "nnjitpluginSetupDiagnostics");
    if (m->init && !shared) ((void (*)(void))((uintptr_t)m->base + m->init))();
    uint64_t v = version(); if (v != 1) die("jit: %s is plugin version %llu, the service takes 1", m->name, (unsigned long long)v);
    void *resolve = (void *)jit_resolve; uint32_t flags = 0;
    if (basic && !shared) basic(resolve);   // (these three set up the image, not the environment)
    if (diagnostics && !shared) diagnostics(0, &resolve);
    if (!shared) configure(&flags);
    prepared(&e->cfg);
}

// config = {code size, data size}; plugin = {NRR, NRO, transfer memory size}; work = code | data | transfer memory. The game checks no failure here: the SDK stops, and so does the host
HLE_FORCE("_ZN2nn3jit20CreateJitEnvironmentEPNS0_9JitHandleERKNS0_27JitEnvironmentConfigurationERKNS0_13JitPluginInfoEPvm",
          "the jit service: load the plugin and give it code memory the game can run", Result, h_jit_Create, void **out, const uint64_t *config, const uint64_t *plugin, uint8_t *work, uint64_t work_size) {
    uint64_t rx = config[0], ro = config[1], tmem = plugin[4], left = work_size;
    int fits = rx && ro && rx <= left && ro <= (left -= rx) && tmem <= left - ro;
    if (!fits || (((uintptr_t)work | rx | ro | tmem) & JIT_ALIGN_MASK)) die("jit::CreateJitEnvironment: sizes %#llx / %#llx / %#llx, work %p + %#llx", (unsigned long long)rx, (unsigned long long)ro,
        (unsigned long long)tmem, work, (unsigned long long)work_size);
    jit_env *e = calloc(1, sizeof *e); if (!e) die("jit: out of memory");
    e->plugin = jit_plugin(plugin);
    e->info = (jit_info){(uint64_t)jit_memory(rx, 1), rx, (uint64_t)jit_memory(ro, 0), ro};
    jit_range code = {e->info.rx, rx}, data = {e->info.ro, ro};
    e->cfg = (jit_config){code, data, {(uint64_t)(work + rx + ro), tmem}, code, data};
    pthread_mutex_lock(&g_jit_mu); jit_writable(1); jit_start(e); jit_writable(0);
    e->next = g_jit_live; g_jit_live = e; pthread_mutex_unlock(&g_jit_mu);
    *out = e;
    LOG("jit::CreateJitEnvironment: plugin %s, code memory %#llx + %#llx, data memory %#llx + %#llx", e->plugin->name, (unsigned long long)code.offset, (unsigned long long)rx,
        (unsigned long long)data.offset, (unsigned long long)ro);
    return 0;
}

HLE_FORCE("_ZN2nn3jit21DestroyJitEnvironmentENS0_9JitHandleE", "end the plugin and free its memory", void, h_jit_Destroy, jit_env *e) {
    if (!e) return;
    pthread_mutex_lock(&g_jit_mu);
    for (jit_env **p = &g_jit_live; *p; p = &(*p)->next) if (*p == e) { *p = e->next; break; }
    if (e->plugin->fini && !jit_in_use(e->plugin)) ((void (*)(void))((uintptr_t)e->plugin->base + e->plugin->fini))();
    pthread_mutex_unlock(&g_jit_mu);
    munmap((void *)e->info.rx, e->info.rx_size); munmap((void *)e->info.ro, e->info.ro_size);
    free(e);
}

HLE_FORCE("_ZN2nn3jit21GetJitEnvironmentInfoENS0_9JitHandleE", "where the code and data memory are mapped in the game", jit_info, h_jit_Info, jit_env *e) { return e->info; }

HLE_FORCE("_ZN2nn3jit7ControlENS0_9JitHandleEmPKvmPvm", "the plugin's nnjitpluginControl", int, h_jit_Control, jit_env *e, uint64_t cmd, const void *in, size_t in_size, void *out, size_t out_size) {
    if (!e->control) die("jit::Control: the plugin has no nnjitpluginControl");
    int ret = -1;
    pthread_mutex_lock(&g_jit_mu); jit_writable(1);
    uint64_t failed = e->control(&ret, &e->cfg, cmd, in, in_size, out, out_size);
    jit_writable(0); pthread_mutex_unlock(&g_jit_mu);
    if (failed) die("jit::Control: command %llu failed in the plugin", (unsigned long long)cmd);
    return ret;
}

HLE_FORCE("_ZN2nn3jit12GenerateCodeEPNS0_9CodeRangeES2_NS0_9JitHandleEmPKvmRKS1_S7_S5_mPvm", "the plugin's nnjitpluginGenerateCode, writing into the memory the game runs", int, h_jit_Generate,
          jit_range *code_out, jit_range *data_out, jit_env *e, uint64_t cmd, const void *in, size_t in_size, const jit_range *code_in, const jit_range *data_in, const void *req, size_t req_size,
          void *out, size_t out_size) {
    if (req_size > JIT_DATA_MAX) die("jit::GenerateCode: %zu request bytes, the service takes %d", req_size, JIT_DATA_MAX);
    uint8_t padded[JIT_DATA_MAX] = {0}; if (req_size) memcpy(padded, req, req_size);
    jit_range code = {0}, data = {0}; int ret = -1;
    pthread_mutex_lock(&g_jit_mu); jit_writable(1);
    uint64_t failed = e->generate(&ret, &code, &data, &e->cfg, cmd, in, in_size, code_in, data_in, padded, req_size, out, out_size);
    jit_writable(0);
    if (failed) die("jit::GenerateCode: command %llu failed in the plugin", (unsigned long long)cmd);
    if (!ret && code.size) {
        if (!jit_inside(&code, e->info.rx_size)) die("jit::GenerateCode: code at %#llx + %#llx lies outside the code memory", (unsigned long long)code.offset, (unsigned long long)code.size);
        plat_icache_invalidate((void *)(e->info.rx + code.offset), code.size);
        jit_check((const uint32_t *)(e->info.rx + (code.offset & ~3ull)), code.size / 4);
    }
    pthread_mutex_unlock(&g_jit_mu);
    if (ret) { static int red; if (red++ < 8) LOG("[RED] jit::GenerateCode: command %llu, the plugin returned %d", (unsigned long long)cmd, ret); }
    if (code_out) *code_out = code;
    if (data_out) *data_out = data;
    return ret;
}
