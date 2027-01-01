// Loads the 32-bit test program (arm32_program/, translated by arm32_xlate) through the real loader and runs it: t_arm32_load <folder>
#include "guest/hle.h"
#include "guest/arm32.h"
#include <assert.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#define plat_table no_table
static const void *no_table(const char *sect, unsigned long *size) { (void)sect; *size = 0; return NULL; }
#include "guest/hle.c"
#include "guest/loader.c"
#include "guest/hle_ro.c"
#undef plat_table
#include "kinds_host.h"   // made by arm32_program/kinds.py

// The real kernel calls and threads (hle_svc.c, hle_thread.c, thread.c, entry.S); these are what those ask of the rest of the host
struct dm_flags g_flag;
uint64_t g_t0_ns;
uint64_t unimpl_stubs[MAX_STUB];
uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
uint64_t guest_ns(void) { return now_ns(); }
static uint64_t g_ticks = 0x123456789;
uint64_t guest_ticks(void) { return g_ticks++; }
uint64_t dm_entropy64(void) { return 0; }
int dm_detclock_enabled(void) { return 0; }
void guest_clock_read_wait(void) {}
void hlecount_seal(void) {}
void hlecount_svc(int n) { (void)n; }
void *hlecount_wrap(const char *kind, const char *name, void *fn) { (void)kind; (void)name; return fn; }
void dm_audren_dump(void) {}
__thread _Atomic int dm_host_work;
#ifndef ARM32_DRAW   // crash.c and hle_bigstack.c, which the graphics layer brings, have these
void crash_thread_init(void) {}
void *dm_bigstack_caller(void *ra) { return ra; }
void dm_backtrace(uint64_t fp) { (void)fp; }
void dm_guest_write_prepare(void *p, size_t n) { (void)p; (void)n; }
void dm_fault_explain_register(void (*fn)(void *)) { (void)fn; }
#endif
// Use the real service transport and its checked copies. Only the renderer is a stand-in.
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#undef HLE_FORCE_BIG
#define HLE_FORCE_BIG HLE_FORCE
#include "services/hle_sf.c"
Result aud_service_command(aud_object obj, unsigned cmd, const aud_request *req, aud_reply *reply) {
    assert(obj.kind == AUD_MANAGER && cmd == 1 && req->size == 0x34);
    reply->value = 0x12000; reply->value_size = 8;
    return RES_OK;
}
void aud_service_close(aud_object obj) { assert(!obj.kind || obj.kind == AUD_MANAGER); }
void aud_service_close_event(uint32_t h) { abort(); }

void guest_thread_init(void); uint32_t svc_thread_main_init(void);
static uint32_t address(const char *name) { uint8_t *p = guest_sym(name); assert(p); return (uint32_t)(p - g_guest32_base); }
static int signal_of(const char *function) {   // how a call that must not come back ends
    pid_t pid = fork(); assert(pid >= 0);
    if (!pid) { signal(SIGSEGV, SIG_DFL); signal(SIGBUS, SIG_DFL); freopen("/dev/null", "w", stderr); alarm(5); arm32_call(address(function), 0, 0, 0, 0); _exit(0); }
    int status; assert(waitpid(pid, &status, 0) == pid);
    return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

void arm32_svc_dispatch(uint32_t num, arm32_ctx_t *ctx);
static int break_report(int notify) {
    int fd[2]; assert(!pipe(fd));
    pid_t pid = fork(); assert(pid >= 0);
    if (!pid) {
        alarm(5); close(fd[0]); assert(dup2(fd[1], STDERR_FILENO) >= 0); close(fd[1]);
        // A worker stack ending between 64 KiB boundaries, with 600 bytes left to the guard.
        uint32_t top = ARM32_STACK_START + 0x804000;
        assert(!mprotect(arm32_ptr(top - 0x4000), 0x4000, PROT_READ | PROT_WRITE));
        *(uint32_t *)arm32_ptr(top - 380) = 0xe401;
        *(uint32_t *)arm32_ptr(top - 4) = address("run");
        arm32_ctx_t ctx = *arm32_thread_ctx();
        ctx.r[0] = notify ? 0x80000000u : 0;
        ctx.r[1] = notify ? top : top - 380;
        ctx.r[2] = 4; ctx.r[13] = top - 600;
        arm32_svc_dispatch(0x26, &ctx);
        _exit(0);
    }
    close(fd[1]);
    char log[4096] = {0}; FILE *f = fdopen(fd[0], "r"); assert(f);
    fread(log, 1, sizeof log - 1, f); fclose(f);
    int status; assert(waitpid(pid, &status, 0) == pid);
    if (WIFSIGNALED(status)) {
        fprintf(stderr, "arm32 Break (notify=%d) died with signal %d\n%s", notify, WTERMSIG(status), log);
        return 1;
    }
    assert(WIFEXITED(status) && WEXITSTATUS(status) == (notify ? 0 : 42));
    assert(strstr(log, "arm32 stack: [+0x254]main+"));
    assert(strstr(log, notify ? "reason=0x80000000" : "reason=0 Result=0xe401"));
    return 0;
}

static void tokens(void) {   // what the game holds for host pointers and 64-bit handles
    static char block[8]; uint64_t handle = 0x1234567800000001ull;
    uint32_t a = arm32_out((uint64_t)(uintptr_t)block), b = arm32_out(handle);
    assert(a != b && a == arm32_out((uint64_t)(uintptr_t)block) && arm32_in(a) == block && arm32_handle(b) == handle);
    assert(arm32_out((uint64_t)(uintptr_t)arm32_ptr(ARM32_STACK_START)) == ARM32_STACK_START && !arm32_out(0) && !arm32_handle(0) && !arm32_in(0));
    arm32_handle_free(b); assert(arm32_out(handle + 1) == b && arm32_handle(b) == handle + 1);   // the slot is used again
    for (uint64_t i = 1; i < 200000; i++) { uint32_t t = arm32_out(handle + i); assert(arm32_handle(t) == handle + i); arm32_handle_free(t); }   // opened and closed for hours
    assert(arm32_in(a) == block);
    uint32_t f = address("both"); void *cb = arm32_callback(f); assert(cb == arm32_callback(f) && arm32_out((uint64_t)(uintptr_t)cb) == f && !arm32_callback(0));
    uint32_t text = arm32_dup_str("some text"); char same[] = "some text"; assert(text == arm32_dup_str(same) && !strcmp(arm32_ptr(text), same));
}

// The same sessions from a 64-bit client that issues SVC directly. Test on
// the host thread's original Horizon TLR before switching to 32-bit addresses.
static void service_requests(void) {
    uint32_t h, *tlr = dm_slot_get(tlr);
    assert(!h_sf_Connect(&h, "fsp-srv"));
    _Alignas(4096) uint32_t page[1024] = {4, 8, 0, 0, 0x49434653, 0, 1};
    memcpy(tlr, page, 0x100);
    tlr[64] = 0x12345678;
    uint64_t r[31] = {h};
    svc_dispatch(0x21, r, 0);
    assert(!r[0] && tlr[4] == 0x4f434653 && !tlr[6] && tlr[64] == 0x12345678);
    tlr[64] = 0;
    page[6] = 51;   // no file system at that path: service error in the reply
    r[0] = (uintptr_t)page; r[1] = sizeof page; r[2] = h;
    svc_dispatch(0x22, r, 0);
    assert(!r[0] && page[4] == 0x4f434653 && page[6] == 0x202 && !tlr[6]);
    h_sf_Close(h);
    r[0] = h;
    svc_dispatch(0x21, r, 0);
    assert(r[0] == 0xe401);   // kernel error in w0
}

static void audio_request(void) {
    uint32_t handle;
    assert(!h_sf_Connect(&handle, "audren:u"));
    uint32_t rc = arm32_call(address("audio_request"), handle, 0, 0, 0);
    if (rc) fprintf(stderr, "arm32 audio request failed: %#x\n", rc);
    assert(!rc);
    h_sf_Close(handle);
    uint32_t word;
    assert(dm_guest_read_checked((uintptr_t)arm32_ptr(arm32_thread_ctx()->tls32 + 0x1000), &word, sizeof word));
}

// The host's own thread in the game, and its own event for the game
void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t stack_size); void dm_guest_thread_join(void *tt); uint32_t thr_cur_handle(void);
static uint32_t g_answer, g_handle;
static void host_body(void *arg) {
    g_handle = thr_cur_handle(); g_answer = arm32_call(address("sdk_calls_both"), 0, 0, 0, 0) + *(uint32_t *)arg;
    audio_request();
}
static void host_side(void) {
    static uint32_t given = 41; static uint8_t event[0x80];
    for (int i = 0; i < 20; i++) { g_answer = 0; dm_guest_thread_join(dm_guest_thread_spawn(host_body, &given, 16, 0x4000)); assert(g_answer == 42 && g_handle && g_handle != thr_cur_handle()); }
    hle_bind_system_event(event, 1);
    uint32_t at = arm32_out((uint64_t)(uintptr_t)event); assert(at >= ARM32_AUX_START && at < ARM32_AUX_START + ARM32_AUX_SIZE);
    assert(!arm32_call(address("event_is_set"), at, 0, 0, 0));
    hle_signal_system_event(event); assert(arm32_call(address("event_is_set"), at, 0, 0, 0));
}

// The software keyboard with a 32-bit argument: the first text, the game's refusal with its message, the second text
#include "guest/arm32_custom.h"
Result swkbd_show(void *out, const void *arg, int (*input)(const char *, const char *, const char *, const char *, int, char *, int));
void dm_applet_enter(const char *name) { (void)name; }
void dm_applet_leave(void) {}
int dm_kbd_press(int ch) { (void)ch; return 0; }
void guest_clock_freeze_for(int reason, int on) { (void)reason; (void)on; }
int front_text_input(const char *t, const char *s, const char *g, const char *i, int m, char *o, int c) { (void)t; (void)s; (void)g; (void)i; (void)m; (void)o; (void)c; return -1; }
static void lookups(void) {   // what the loader and nn::ro give a 32-bit game are addresses in its own memory
    const uint32_t *at = guest_sym("_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE");
    assert(at && at[0] && !*(uint32_t *)arm32_ptr(at[0]) && at[1] == 0x5a5a5a5a);
    Result (*find)(uintptr_t *, const char *) = arm32_host_function("_ZN2nn2ro12LookupSymbolEPmPKc", NULL); uintptr_t p = 0; assert(find);
    assert(!find(&p, "sdk_add") && p == (uintptr_t)guest_sym("sdk_add"));
    assert(!find(&p, "_ZN2nn2ro10InitializeEv") && p == (uintptr_t)arm32_ptr(arm32_hle_register("_ZN2nn2ro10InitializeEv")));   // the host's, as an import of it is bound
}
static int g_typed;
static int type_text(const char *title, const char *sub, const char *guide, const char *initial, int max, char *out, int cap) {
    (void)guide; assert(!strcmp(title, "T") && max == 9 && !strcmp(sub, g_typed ? "no" : "") && !strcmp(initial, g_typed ? "ab" : "hi"));
    return snprintf(out, (size_t)cap, "%s", g_typed++ ? "good" : "ab") > 0;
}
static Result show(void *out, const void *arg, int trigger) { assert(trigger == 7); return swkbd_show(out, arg, type_text); }
static void keyboard(void) {
    for (int grown = 0; grown < 2; grown++) {   // the work buffer right after the grouping, and behind the dictionaries
        uint32_t arg = arm32_alloc_aux(0x540, 8), string = arm32_alloc_aux(16, 8), text = arm32_alloc_aux(32, 8), work = (arm32_alloc_aux(0x3000, 16) + 0xfff) & ~0xfffu;
        uint8_t *a = arm32_ptr(arg); uint32_t *s = arm32_ptr(string);
        memset(a, 0, 0x540); a[0x24] = 'T'; a[0x3ac] = 9; a[0x3bd] = 1; a[0x3c0] = 0x14; a[0x3c4] = 2; a[0x3d0] = 1;
        uint32_t check = address("check_text"), at[2] = {work, 0x1000}; memcpy(a + 0x3d4, &check, 4); memcpy(a + (grown ? 0x4c8 : 0x3f8), at, 8);
        memcpy(arm32_ptr(work + 0x14), "h\0i\0", 4); s[0] = text; s[1] = 32; s[2] = 0x5a5a5a5a; g_typed = 0;
        arm32_ctx_t c = *arm32_thread_ctx(); c.r[0] = string; c.r[1] = arg; c.r[2] = 7;
        custom_show_keyboard(&c, (void *)show);
        assert(!c.r[0] && g_typed == 2 && !strcmp(arm32_ptr(text), "good") && s[0] == text && s[1] == 32 && s[2] == 0x5a5a5a5a);
    }
}

#ifdef ARM32_DRAW
#include "arm32_program/draw.h"
#include "gpu/nvn_obj.h"
#include <dlfcn.h>
#include "guest/arm32_bridge.h"
// draw.c as the game's 32-bit code and as the host's own, on the same memory (no graphics device): the same answers and the same recorded commands
static void drawing(void) {
    uint32_t at = arm32_alloc_aux(sizeof(scene), 4096), boot = arm32_hle_register("nvnBootstrapLoader"); assert(at && boot);
    scene *s = arm32_ptr(at), *first = malloc(sizeof *first); assert(first);
    memset(s, 0, sizeof *s); int bad = (int)arm32_call(address("draw"), at, boot, 0, 0); memcpy(first, s, sizeof *s);
    memset(s, 0, sizeof *s); assert(!draw(s, (PFNNVNBOOTSTRAPLOADERPROC)arm32_host_function("nvnBootstrapLoader", NULL)) && !bad);
    assert(s->count > 50 && s->used > 0x400 && first->count == s->count && first->used == s->used && first->controls == s->controls);
    int wrong = 0;
    for (uint32_t i = 0; i < s->count; i++) if (first->answers[i] != s->answers[i]) { wrong++; fprintf(stderr, "draw: answer %u is %#llx, for the host's own code %#llx\n", i, (unsigned long long)first->answers[i], (unsigned long long)s->answers[i]); }
    const uint8_t *a = first->memory, *b = s->memory; size_t recorded = 0;
    enum { MADE = 6, SHADERS = 8 + 2 * 16 };   // textures and programs of a run, which the graphics layer numbers on and on; the start of its copy of a program: two shaders' code and control
    int programs = 0;
    for (size_t i = 0; i < sizeof s->memory; i += 8) { recorded += i < s->used && memcmp(b + i, "\0\0\0\0\0\0\0", 8); 
        uint64_t x, y; Dl_info info; memcpy(&x, a + i, 8); memcpy(&y, b + i, 8);
        if (x == y || (x - 1 < MADE && y == x + MADE)) continue;
        uint32_t op; memcpy(&op, b + i - 8, 4);
        if (op == OP_BIND_PROGRAM && !memcmp((void *)(uintptr_t)(x + 8), (void *)(uintptr_t)(y + 8), SHADERS - 8)) { programs++; continue; }
        if (dladdr((void *)(uintptr_t)x, &info) && dladdr((void *)(uintptr_t)y, &info)) continue;   // where a dispatch was called from, for the log: a thunk, or draw.c
        if (wrong++ < 40) fprintf(stderr, "draw: memory +%#zx is %016llx, for the host's own code %016llx\n", i, *(unsigned long long *)(a + i), *(unsigned long long *)(b + i)); }
    if (memcmp(first->control, s->control, sizeof s->control)) { wrong++; fprintf(stderr, "draw: other control memory\n"); }
    printf("draw: %u answers, %zu bytes of commands with content, %d differences\n", s->count, recorded * 8, wrong); assert(!wrong && recorded > 300 && programs == 1); free(first);
}
#endif

// A module loaded while the game runs: what main had bound to nothing is bound to it, undone by the unload, and its data starts again with the next load
static void later_module(const char *dir) {
    char path[1200]; snprintf(path, sizeof path, "%s/plugin.nro", dir);
    FILE *f = fopen(path, "rb"); assert(f); fseek(f, 0, SEEK_END); size_t n = (size_t)ftell(f); rewind(f);
    uint8_t *image = arm32_ptr(arm32_alloc_aux(n, 0x1000)); assert(fread(image, 1, n, f) == n); fclose(f);
    uint32_t *module = arm32_ptr(arm32_alloc_aux(20, 8)), use = address("use_plugin"); module[4] = 0xABCD;   // 16 bytes, then somebody else's
    size_t buffer = 0; uintptr_t at = 0;
    assert(!h_ro_GetBufferSize(&buffer, image) && buffer >= 0x6000);
    for (int round = 0; round < 3; round++) {
        assert(!arm32_call(use, 0, 0, 0, 0));
        assert(!h_ro_LoadModule(module, image, image, buffer, 1) && module[1] == 1 && module[2] == arm32_out(GUEST_P(image)) && module[4] == 0xABCD);
        assert(h_ro_LoadModule(module, image, image, buffer, 1));   // twice is a failure
        assert(arm32_call(use, 1, 0, 0, 0) == 1102630 && arm32_call(use, 1, 0, 0, 0) == 1103130);
        assert(!h_ro_LookupModuleSymbol(&at, module, "plugin_add") && at == (uintptr_t)guest_sym("plugin_add"));
        assert(h_ro_LookupModuleSymbol(&at, module, "sdk_add") == 0xa16 && at == (uintptr_t)guest_sym("plugin_add"));
        int before; memcpy(&before, guest_sym("sdk_counter"), 4);
        h_ro_UnloadModule(module);
        int after; memcpy(&after, guest_sym("sdk_counter"), 4);
        assert(after == before + 100 && !module[0] && !module[1] && !guest_sym("plugin_add"));
    }
}

static void main_stack(uint32_t expected) {
    uint32_t top = ARM32_STACK_START + expected;
    assert(arm32_thread_ctx()->r[13] == top);
    arm32_ctx_t ctx = *arm32_thread_ctx();
    uint32_t mi = arm32_alloc_aux(0x28, 8);
    ctx.r[0] = mi; ctx.r[2] = top - 4;
    arm32_svc_dispatch(0x06, &ctx);
    uint64_t *info = arm32_ptr(mi);
    assert(!ctx.r[0] && info[0] == ARM32_STACK_START && info[1] == expected);
    *(volatile uint32_t *)arm32_ptr(top - 4) = 1;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    assert(!arm32_thread_ctx());   // as in every 64-bit game: with a state there, hle_thread.c takes a paused thread's registers for 32-bit ones
    const char *names[] = {"main", "sdk"};
    const char *stack = getenv("DM_NPDM_STACK");
    uint32_t expected = stack ? (uint32_t)strtoul(stack, NULL, 0) : ARM32_MAIN_STACK;
    load_modules(argv[1], names, 2);
    assert(g_is_arm32 && g_nmod == 3 && !g_mod[2].loaded && g_mod[0].is_arm32 && g_mod[0].guest_base32 == ARM32_MOD_START && !(g_mod[1].guest_base32 & 0xFFFF));
    assert(module_of(g_mod[1].base + 4) == &g_mod[1] && dm_game_imports("sdk_") && !dm_game_imports("nothing_"));
    guest_thread_init(); svc_thread_main_init();
    service_requests();
    arm32_thread_init(ARM32_STACK_START + g_arm32_main_stack);
    main_stack(expected);
    run_module_inits();
    int failed = break_report(0);
    failed |= break_report(1);
    audio_request();
    uint32_t hid;
    assert(!h_sf_Connect(&hid, "hid"));
    uint32_t result = arm32_call(address("hid_request"), hid, ARM32_STACK_START + ARM32_STACK_SIZE - 0x40000, 0, 0);
    if (result) fprintf(stderr, "arm32 HID request failed at step %#x\n", result);
    assert(!result && !failed);
    uint32_t bad = arm32_call(address("run"), arm32_thread_ctx()->tls32, 0, 0, 0);
    if (bad) { fprintf(stderr, "t_arm32_load: failed checks, one bit each (main.c): %#x\n", bad); return 1; }
    alarm(60);
    bad = arm32_call(address("threads"), 0, 0, 0, 0);
    if (bad) { fprintf(stderr, "t_arm32_load: failed kernel checks, one bit each (threads.c): %#x\n", bad); return 1; }
    assert(!h_sf_Connect(&hid, "hid"));
    result = arm32_call(address("hid_loan"), hid, 0, 0, 0);
    if (result) fprintf(stderr, "arm32 HID loan failed at step %#x\n", result);
    assert(!result);
    h_sf_Close(hid);
    assert(arm32_thread_ctx()->r[13] == ARM32_STACK_START + expected);
    int kind = (int)arm32_call(address("kinds"), 0, 0, 0, 0);
    if (kind || g_kind_wrong || g_kind_calls != KINDS) { fprintf(stderr, "t_arm32_load: calls into the host: %d of %d made, %d wrong arguments, wrong result of %s\n", g_kind_calls, KINDS, g_kind_wrong, kind ? g_kind_name[kind - 1] : "none"); return 1; }
    tokens(); host_side(); lookups(); keyboard(); later_module(argv[1]);
#ifndef ARM32_DRAW
    void film(void); film();
#endif
#ifdef ARM32_DRAW
    drawing();
#endif
    assert(!signal_of("call_missing"));      // a function nobody has: said in the log, answers 0
    int s = signal_of("write_code"); assert(s == SIGSEGV || s == SIGBUS);
    puts("32-bit program: two modules loaded, bound to each other, initialized and run, with kernel calls and threads: OK");
    return 0;
}
