#include "fixture.h"
#include "vka_pso_parts.h"

_Atomic int vka_cache_full;
int vka_importing;
uint32_t vka_vs_base, vka_large_last;
uint32_t vka_shader_bind_base(const vka_shader *s) { return 0; }
#define vka_shlib_find(...) NULL
#define vka_shlib_entry_hash(...) 1
#define vka_mem_type(...) 0
#define vka_cs_pipeline(...) NULL
#define vka_layout_of(...) 1
#define vka_pso_save(...) ((void)0)
#define dm_module_dir() "."
#define vka_shlib_open(...) (abort(), 0)
#define vka_shlib_empty(...) (abort(), 0)
#define vka_shlib_find_same(...) abort()
#define vka_shlib_open_file(...) (abort(), 0)
#define vka_shlib_older_layer(...) (abort(), 0)
#define vka_shlib_str(...) abort()
#define vka_shlib_close(...) abort()
#define g_mu shader_mutex
#define fnv shader_fnv
#define stage_name shader_stage_name
#define g_lib shader_library
#include "vka_shader.c"
static int exchanges, inspected;
const dmsh_vk_module *vka_shlib_module(const vka_shlib *lib, const dmsh_vk_entry *e, int variant) {
    static dmsh_vk_module m;
    m.off = e->key;
    return &m;
}
uint32_t *vka_shlib_spirv(const vka_shlib *lib, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *nb, char *err, size_t n) {
    inspected++;
    uint32_t *words = calloc(11, 4);
    words[5] = 6 << 16 | ((exchanges >> m->off) & 1 ? 345 : 0);
    *nb = 44;
    return words;
}
static void library(void) {
    static dmsh_vk_header header = {.entry_count=6};
    static dmsh_vk_entry entries[6];
    for (int i = 0; i < 6; i++)
        entries[i] = (dmsh_vk_entry){.stage=DMSH_VK_STAGE_CS, .key=i+1, .local={64,1,1}, .flags=DMSH_VK_F_SUBGROUP};
    entries[1] = (dmsh_vk_entry){.stage=DMSH_VK_STAGE_MS, .key=2, .flags=DMSH_VK_F_GL_DEPTH};
    entries[4].stage = DMSH_VK_STAGE_FS;
    g_lib = (vka_shlib){.h=&header, .ent=entries};
    g_lib_state = 1;
}
#undef g_mu
#undef fnv
#undef stage_name
#undef g_lib
static int stop_ms = 300, low_mem, interrupted, floor_stop, reuse, built, stop_save;
static int accepted_now = 1, checkpoint_ok = 1, fail_key, stop_key;
uint64_t vka_compute_cache_id(int *a) { *a = accepted_now; return 0x1234567890abcdefull; }
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static pid_t reniced;
#define setpriority(which, who, prio) (reniced = (pid_t)(who), 0)
#define gettid() ((pid_t)((uintptr_t)pthread_self() & 0x7fffffff))
#define mallopt(...) 0
#define mem_avail_mb() (low_mem ? 512 : 4096)
#define heavy_has(k) 0
#define vka_hold_module_bytes(...) 0
#define vka_shader_cs_short() 0
#define unf_retry_heavy(k) 0
#define unf_retry_claim(k,t) 0
#define unf_retry_finish(...) ((void)0)
#define unf_has(key) (interrupted && (key) == 3)
#define prep_low_memory(mb) (g_prep_low = (mb) < g_prep_floor || (floor_stop && built))
#define vka_shader_refused(k) 0
#define vka_is_ndve_key(k) ((k) == 4)
static int limited;
#undef vka_layout_of
#define vka_layout_of(sh,cs,out) (limited && (sh)[5]->key == 3 ? ((out)->refused = 1, 0) : 1)
#define vka_pso_save(...) ((void)0)
#define pc_open() ((void)0)
static vka_shader shaders[8];
static vka_shader *shader_for(uint64_t k) { shaders[k].key = k; return &shaders[k]; }
#define vka_shader_by_key(k) shader_for(k)
struct build_state g_build[NBUILD];
_Atomic int g_pso_paused, g_prep_low, vka_hang_declared;
int g_prep_guard = 1, g_prep_floor = 1024;
uint32_t g_pw_load_n, g_pw_target;
_Atomic uint32_t g_pw_checked, g_pw_left, g_pw_later;
hc_device g_hc;
int plat_maps_count(int *max) { *max = 65530; return 1000; }
void vka_pso_pause(int on) { g_pso_paused = on; }
#include "vka_psolib.c"
#include "vka_psohold.c"
int vka_pso_checkpoint(void) {
    if (stop_save) prep_end("the player skipped the rest");
    if (checkpoint_ok) accepted_now = 1;
    return checkpoint_ok;
}
static uint64_t active_key;
void spec_begin(uint64_t key) { assert(!active_key); active_key = key; }
void spec_end(uint64_t key) { assert(active_key == key); active_key = 0; }
static int use_private, mergefail, transferred;
int vka_prepare_compute_pipeline(vka_shader *cs, const vka_layout *lay, uint64_t umask) {
    (void)lay; assert(g_gate.busy == 1 && atomic_load(&g_hold_busy) == 1);   // through the gate, as hold work
    built++;
    if (cs->key == (uint64_t)stop_key) prep_end("the player skipped the rest");   // a Skip while it compiles: this one finishes, no other starts
    return cs->key == (uint64_t)fail_key ? -1 : 1;
}

void hc_start(void) { g_hc_private = use_private; }
int hc_present(uint64_t key) { return reuse && key == 3; }
int hc_build(unsigned i) {
    assert(use_private && active_key == g_hc_keys[i]);
    return vka_prepare_compute_pipeline(shader_for(active_key), NULL, 0);
}
int hc_finish(unsigned made) {
    assert(g_hold_busy);
    if (use_private) transferred = made;
    return !mergefail;
}
static int compile_ms;   // how long the build takes
static void *build(void *a) {
    (void)a;
    assert(hold_enter());
    usleep(compile_ms * 1000);
    int late = !atomic_load(&g_prep);
    hold_leave();
    return (void *)(intptr_t)late;
}
static _Atomic int building, checked, admitted, frame_go;
static pid_t late_tid;
static void *late_build(void *a) {   // the gate token, the hold of a shader, then the compile under hold_enter
    (void)a;
    int cached = 1, tok = hw_enter(0, &cached);
    assert(tok == 0 && !cached && hw_hold(tok, 77) && hold_enter());
    late_tid = gettid();
    atomic_store(&g_build[0].vs, 77); atomic_store(&g_build[0].t0, now_ns()); atomic_store(&g_build[0].tid, late_tid);   // (build_begin)
    atomic_store(&building, 1);
    while (!atomic_load(&checked)) usleep(1000);   // compiling until main has looked
    int late = !atomic_load(&g_prep);
    atomic_store(&g_build[0].tid, 0);   // (build_end)
    hold_leave();
    hw_leave(tok);
    return (void *)(intptr_t)late;
}
static void *frame_compile(void *a) {   // an asynchronous thread's compile that a draw waits for (as_main): gate_enter(1) and gate_hold
    (void)a;
    int tok = gate_enter(1, 0, NULL);
    assert(!pw_heavy_hold(77, UINT64_MAX));   // the released build of the same shader does not hold it
    atomic_store(&admitted, 1);
    while (!atomic_load(&frame_go)) usleep(1000);
    gate_leave(tok);
    return NULL;
}
static void status(int *f) { char b[96]; nxhost_pso_prepare_status(b, sizeof b); if (!b[0]) { f[0] = -9; return; } assert(sscanf(b, "%d %d %d %d %d", f, f + 1, f + 2, f + 3, f + 4) == 5); }
static int forced(void) {
    g_pw_target = 10; atomic_store(&g_hc_total, 5);
    g_prep = 1; g_prep_t0 = now_ns();
    pthread_t th, fr; assert(!pthread_create(&th, NULL, late_build, NULL));
    while (!atomic_load(&building)) usleep(1000);
    int st[5]; status(st); assert(st[0] == -9);                               // nothing shown before the hold's whole count is known (hold_plan)
    atomic_store(&g_hold_planned, 1);
    status(st); assert(st[1] == 15 && st[3] == 0 && st[4] == 0);              // one total from the start (10 recorded + 5 compute), the first step, nothing being finished
    nxhost_pso_prepare_skip();                                                // the first Skip: stops new work, waits for the build
    assert(atomic_load(&g_prep) && atomic_load(&g_hold_stop) && !atomic_load(&g_hold_force) && !hold_enter());
    status(st); assert(st[4] == 1);                                          // one build being finished (the screen: Start now)
    assert(pw_heavy_hold(77, UINT64_MAX));                                   // (before the forced end the build holds a frame build of its shader)
    assert(!pthread_create(&fr, NULL, frame_compile, NULL));
    usleep(100000); assert(!atomic_load(&admitted));                         // the hold's build has the only slot
    uint64_t t0 = now_ns();
    nxhost_pso_prepare_skip();                                               // the second Skip, Start now: the game goes on at once
    assert(!atomic_load(&g_prep)); status(st); assert(st[0] == -9);
    while (!atomic_load(&admitted)) { assert(now_ns() - t0 < 100000000ull); usleep(1000); }   // the frame's compile admitted at once
    assert(g_gate.busy == 1 && reniced == late_tid);                         // only the frame's compile counts; the late build at nice 19
    atomic_store(&checked, 1);
    void *late; pthread_join(th, &late); assert(late);
    atomic_store(&frame_go, 1); pthread_join(fr, NULL);
    assert(g_gate.busy == 0 && g_gate.heavy_busy == 0);                      // the late build's own leave gave nothing back twice
    printf("forced end: the frame's compile admitted after %.1f ms\n", (now_ns() - t0) / 1e6);
    return 0;
}
static int skip(const char *arg) {
    if (!strcmp(arg, "forced")) return forced();
    compile_ms = atoi(arg);
    prep_arm();
    pthread_t th; assert(!pthread_create(&th, NULL, build, NULL));
    while (!atomic_load(&g_hold_busy)) usleep(1000);
    uint64_t t0 = now_ns();
    prep_end("the player skipped the rest");          // Skip, from the launcher's thread: never blocks
    assert(now_ns() - t0 < 50000000ull && atomic_load(&g_prep) && atomic_load(&g_hold_stop));
    assert(!hold_enter());                             // no new build after the stop
    vka_pso_prepare_hold();                            // the game's thread
    uint64_t ms = (now_ns() - t0) / 1000000;
    void *late; pthread_join(th, &late);
    if (compile_ms < stop_ms) assert(!late && ms < (uint64_t)compile_ms + 200);   // the compile returned: the hold ended with it
    else assert(late && ms >= (uint64_t)stop_ms && ms < (uint64_t)stop_ms + 200);   // the bound
    assert(!atomic_load(&g_prep));
    printf("compile %d ms: hold ended after %llu ms, late %d\n", compile_ms, (unsigned long long)ms, late != NULL);
    return 0;
}

static const char *rec;
static void record(const char *s) { FILE *f = fopen(rec, "w"); fputs(s, f); fclose(f); }
static int has(const char *want) { char b[128] = {0}; FILE *f = fopen(rec, "r"); if (!f) return !want; size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0; return want && !strcmp(b, want); }
int main(int argc, char **argv) {
    g_pw_threads = 1;
    set_number("DM_VK_HOLD_STOP_MS", stop_ms);
    set_number("DM_VK_PREPARE_SHOW_MS", 0);
    set_number("DM_VK_PSO_SLOTS", 1);
    set_number("DM_VK_PREPARE_SLOTS", 1);
    if (argc == 2) return skip(argv[1]);
    library();
    assert(argc == 3); rec = argv[2];
    const char *mode = argv[1];
    uint64_t *k = NULL; unsigned resume, skipped; vka_compute_update old;
    if (!strcmp(mode, "list")) {
        assert(!vka_compute_pass_list(&k, &resume, &skipped, &old));                            // no record asked for: nothing
        setenv("DM_VK_IMPORT_PROGRESS", rec, 1);
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 4 && k[0] == 1 && k[1] == 3 && k[2] == 4 && k[3] == 6); free(k);   // none yet: the library's compute entries in order
        record("1 1234567890abcdef 4 4 1\n");  assert(!vka_compute_pass_list(&k, &resume, &skipped, &old));          // complete for this driver and cache
        g_cs_lanes = 1;
        assert(!vka_compute_pass_list(&k, &resume, &skipped, &old) && resume == 4 && skipped == 1);   // no exchanges, no work

        assert(inspected == 4 && !vka_compute_pass_list(&k, &resume, &skipped, &old) && inspected == 4);   // no second scan at the next start
        assert(has("1 1234567890abcdef 4 4 1\nlanes32\n"));
        record("1 1234567890abcdef 5 5 1\n");   // the hold cannot mark a different pass complete
        assert(!vka_compute_pass_list(&k, &resume, &skipped, &old) && has("1 1234567890abcdef 5 5 1\n"));
        record("1 1234567890abcdef 3 4 1\n");
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 1 && k[0] == 6 && has("1 1234567890abcdef 3 4 1\n")); free(k);
        record("1 1234567890abcdef 4 4 1\n");
        exchanges = ~0;   // if all four change, all four need replacing
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 4 && !resume && !skipped); free(k);
        exchanges = (1 << 3) | (1 << 6);
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 2 && resume == 2 && skipped == 1 && k[0] == 3 && k[1] == 6); free(k);
        assert(vka_compute_pass_done(3, 1, old) && has("1 1234567890abcdef 3 4 1\nlanes32 4 1\n"));
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 1 && resume == 3 && skipped == 1 && k[0] == 6); free(k);
        assert(vka_compute_pass_done(4, 1, old) && !vka_compute_pass_list(&k, &resume, &skipped, &old));
        record("1 1234567890abcdef 4 4 3\n");   // more old skips than the two items we can keep
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 2 && resume == 2 && skipped == 2); free(k);
        assert(vka_compute_pass_done(resume, skipped, old));
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 2 && resume == 2 && skipped == 2); free(k);
        assert(!vka_compute_repeated_skip(&old, 2));   // the first skip did not fit into the retained count
        assert(vka_compute_pass_done(3, 3, old));
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 1 && resume == 3 && skipped == 3); free(k);
        assert(vka_compute_repeated_skip(&old, 3));
        record("1 1234567890abcdef 3 4 0\n");   // one changed in the old prefix, one never covered
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 2 && resume == 2 && !skipped && k[0] == 3 && k[1] == 6); free(k);
        V.memu = 1; record("1 1234567890abcdef 6 6 1\n");
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 2 && resume == 4 && skipped == 1 && k[0] == 3 && k[1] == 6); free(k);
        assert(vka_compute_pass_done(6, 1, old) && has("1 1234567890abcdef 6 6 1\nlanes32\n"));   // both mesh forms stay complete
        record("1 1234567890abcdef 6 6 2\n");   // only mesh forms, with a different count: none of the old skips carry over
        assert(!compute_cursor_read(rec, 0x1234567890abcdefull, 2, 0, &skipped, &old) && !skipped && !old.end && !old.skipped);
        V.memu = 0;
        g_cs_lanes = 0;
        accepted_now = 0; assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 4); free(k); accepted_now = 1;   // a cache not read as saved (a driver change): again
        record("1 1234567890abcdef 3 4 1\n");  assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 1 && resume == 3 && skipped == 1 && k[0] == 6); free(k);   // the import stopped part way
        V.memu = 1; record("1 1234567890abcdef 4 6 1\n"); assert(!vka_compute_pass_list(&k, &resume, &skipped, &old));   // the compute shaders done, the forms not
        record("1 1234567890abcdef 3 6 1\n"); assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 1 && resume == 3); free(k); assert(vka_compute_pass_done(4, 1, old) && has("1 1234567890abcdef 4 6 1\n")); V.memu = 0;
        record("1 0000000000000001 4 4 1\n");  assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 4); free(k);   // another driver or library
        record("1 1234567890abcdef 3 3 1\n");  assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 4); free(k);   // fewer than the library's compute shaders: no record of this pass
        record("1 1234567890abcdef 5 5 1\n");  assert(!vka_compute_pass_list(&k, &resume, &skipped, &old) && resume == 4);   // an app version with other items behind them: they stay
        return 0;
    }
    setenv("DM_VK_IMPORT_PROGRESS", rec, 1); unlink(rec);
    low_mem = !strcmp(mode, "lowmem"); interrupted = !strcmp(mode, "interrupted");
    mergefail = !strcmp(mode, "mergefail");
    checkpoint_ok = strcmp(mode, "savefail") != 0; stop_save = !strcmp(mode, "stop_save");
    floor_stop = !strcmp(mode, "floor"); reuse = !strcmp(mode, "reuse");
    int resumed = !strcmp(mode, "resume");
    if (resumed) record("1 1234567890abcdef 3 4 1\n");
    int upgrade = !strcmp(mode, "upgrade");
    if (upgrade) {
        record("1 1234567890abcdef 4 4 1\n");
        g_cs_lanes = 1; exchanges = (1 << 3) | (1 << 4);   // 4 was already skipped
    }
    use_private = !checkpoint_ok || stop_save || mergefail || floor_stop || reuse || resumed || !strcmp(mode, "filtered") || !strcmp(mode, "stop");
    if (!strcmp(mode, "fail")) fail_key = 6;
    limited = !strcmp(mode, "limit");
    if (!strcmp(mode, "stop")) stop_key = 3;
    g_prep_t0 = now_ns(); g_prep = g_prep_decided = 1;
    g_pw_load_n = 1; g_pw_target = strcmp(mode, "filtered") != 0;   // RAM saver can defer every recipe
    hold_plan();   // the hold's start: its whole count before anything is built
    unsigned remaining = resumed ? 1 : upgrade ? 2 : 4;
    assert(atomic_load(&g_hold_planned) && atomic_load(&g_hc_total) == remaining && !built);
    hold_compute();
    printf("%s: %d built, %u of %u checked\n", mode, built, atomic_load(&g_hc_checked), atomic_load(&g_hc_total));
    assert(atomic_load(&g_hc_total) == atomic_load(&g_hc_checked) && atomic_load(&g_hc_total) <= remaining && g_gate.busy == 0 && !atomic_load(&g_hold_busy));
    if (!strcmp(mode, "all") || !strcmp(mode, "filtered")) assert(built == 3 && has("1 1234567890abcdef 4 4 1\n") && atomic_load(&g_prep));   // NDVE skipped, the rest made
    else if (limited) assert(built == 2 && has("1 1234567890abcdef 4 4 2\n"));
    else if (upgrade) assert(built == 1 && has("1 1234567890abcdef 4 4 1\nlanes32\n"));
    else if (low_mem) assert(!built && !has("1 1234567890abcdef 4 4 1\n"));
    else if (interrupted) assert(built == 2 && has("1 1234567890abcdef 1 4 0\n"));   // success beyond the hole does not count
    else if (mergefail || !checkpoint_ok) assert(transferred == 3 && has(NULL));
    else if (stop_save) assert(transferred == 3 && has("1 1234567890abcdef 3 4 1\n") && !atomic_load(&g_prep));
    else if (resumed || reuse) assert(built == (resumed ? 1 : 2) && transferred == built && has("1 1234567890abcdef 4 4 1\n"));
    else if (fail_key) assert(built == 3 && has("1 1234567890abcdef 3 4 1\n"));
    else {
        unsigned prefix = floor_stop ? 1 : 2;
        assert(transferred == prefix && atomic_load(&g_hc_checked) == prefix);
        assert(floor_stop ? has("1 1234567890abcdef 1 4 0\n") : has("1 1234567890abcdef 2 4 0\n") && !atomic_load(&g_prep));
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 4 - prefix && resume == prefix && !skipped && k[0] == (floor_stop ? 3 : 4));
        free(k);
    }
    return 0;
}
int vka_wide_locked;
unsigned vka_tex_pfb_flags(void) { return 0; }
int dm_guest_suspended(void) { return 0; }
void guest_clock_freeze_for(int reason, int on) {}
