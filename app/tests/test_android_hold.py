"""The boot hold (Compiling pipelines; runtime/vulkan/vka_pso.c), checked on the real source with small stubs: its end while a build is still compiling, the library's
compute pass and its record, and the files of the old pipeline guesses deleted"""
from pathlib import Path
import subprocess
import tempfile
import unittest
import launcher_src
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')] + ['-include', 'base/cond_wait.h']   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
REPO = Path(__file__).resolve().parents[2]


def section(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def hold_fixture():
    """The boot hold and the gate of vka_pso.c with small stubs"""
    pso = whole(VK / 'vka_pso.c')
    fixture = r'''
#include "vulkan/vka_psogate.h"
#include "vulkan/vka_pwbusy.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
static int stop_ms = 300;
#define VKA_ENV(key, value) (!strcmp(key, "DM_VK_HOLD_STOP_MS") ? stop_ms : !strcmp(key, "DM_VK_PREPARE_SHOW_MS") ? 0 : (value))
#define VLOG(...) ((void)0)
#define VLOGQ(...) ((void)0)
#define VRED(...) ((void)0)
static pid_t reniced;
#define setpriority(which, who, prio) (reniced = (pid_t)(who), 0)
static pid_t gettid(void) { uint64_t t; pthread_threadid_np(NULL, &t); return (pid_t)(t & 0x7fffffff) + 1; }
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static int vka_hung(void) { return 0; }
static pthread_mutex_t g_prep_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_prep_cv = PTHREAD_COND_INITIALIZER;
static _Atomic int g_prep, g_gate_t, g_pso_paused; static uint64_t g_prep_t0;
static _Atomic unsigned g_pw_checked, g_pw_made, g_pw_had, g_pw_bad, g_pw_left, g_pw_done; static unsigned g_pw_target; static int g_pw_threads = 1;
static void prep_clock(int on) { (void)on; }
static void prep_arm(void) { static int armed; if (armed++) return; atomic_store(&g_prep, 1); g_prep_t0 = now_ns(); }   // (main arms it; the hold's own pthread_once call finds it armed)
static int prep_state(int on) { (void)on; return VKPG_HOLD_ON; }   // (the prewarm thread is still at work)
static void vka_pso_pause(int on) { (void)on; }
static pthread_mutex_t g_unf_mu = PTHREAD_MUTEX_INITIALIZER; 
static int g_spec_exiting;
static vkpb_set g_busy;
static char g_busy_path[] = "c.busy";
static void unf_write(const char *path, const vkpb_set *s) {
    FILE *f = fopen(path, "w"); assert(f); for (int i = 0; i < s->n; ++i) fprintf(f, "%016llx\n", (unsigned long long)s->k[i]); fclose(f);
}
static void pause_point(void) {}
static int build_exited(void) { return 0; }   // (no compile was running)
static uint64_t pso_heavy_ns(void) { return 1000000000ull; }
static int heavy_has(uint64_t k) { (void)k; return 0; }
static int slots = 1;   // (one compile at a time: Turnip's default in play)
static int gate_slots(void) { return slots; }
static _Atomic int g_gate_slots_cs = 1; static _Thread_local int g_gate_cs;   // (the slots of compute compiles)
#define M_PURGE 0
static int mallopt(int what, int v) { (void)what; (void)v; return 1; }   // (bionic's, not on the Mac)
static int pso_overlap(void) { return 0; }
static int long_alone(void) { return 1; }   // (Adreno: the hold for a long compile below; t_android_psogate.c has the other rule)
enum { VK_DRIVER_ID_MESA_TURNIP = 18 };
static struct { int cache_ctl, driver_id, memu; } V;
static int vka_shader_cs_short(void) { return 0; }
struct vka_shader; static uint32_t vka_hold_module_bytes(uint64_t k, const struct vka_shader *s) { (void)k; (void)s; return 0; }
static int unf_retry_heavy(uint64_t k) { (void)k; return 0; }
static int unf_retry_claim(uint64_t k, int tok) { (void)k; (void)tok; return 0; }
static void unf_retry_finish(uint64_t k, int ok) { (void)k; (void)ok; }
#define DM_VK_HC_CHUNK_SEC 0
enum { HC_MAP_MAX = 32 };
static pthread_mutex_t g_gate_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_gate_cv = PTHREAD_COND_INITIALIZER;
static vkpg_state g_gate; static _Atomic int g_gate_maps = -1, g_gate_mx; static _Atomic uint64_t g_gate_spec_held, g_gate_spec_since, g_gate_spec_cached, g_gate_frame_wait_ns, g_gate_spec_wait_ns;
'''
    fixture += 'int hold_live(void);\nint dm_guest_suspended(void);\n' + take('runtime/vulkan/vka_pso.c', 'NBUILD build_state g_build')
    fixture += take('runtime/vulkan/vka_pso.c', 'HW_MAX g_hw hw_released pw_heavy_hold')
    fixture += take('runtime/vulkan/vka_pso.c', 'spec_since gate_wait gate_enter gate_leave g_hw_n g_hw_i hw_enter hw_leave hw_release hw_hold')
    fixture += take('runtime/vulkan/vka_pso.c', 'g_hold_busy g_hold_why g_prep_decided g_hold_stop_ns prep_end')
    fixture += take('runtime/vulkan/vka_pso.c', 'PREP_WHY') + ';\n'
    fixture += take('runtime/vulkan/vka_pso.c', 'vka_pso_prepare_hold')
    fixture += take('runtime/vulkan/vka_pso.c', 'g_hc_total g_hold_planned g_hc_t0 hc_seconds_left g_eta_mu g_prep_eta g_prep_work nxhost_pso_prepare_status nxhost_pso_prepare_skip')
    fixture += section(pso, 'void vka_pso_clean_exit(void) {', '\n}\n') + '\n}\n'
    return fixture


class Hold(unittest.TestCase):
    def test_prepare_limit_records_the_stopping_sample_only(self):
        fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "vulkan/vka_psogate.h"
static char log_line[256];
#define VLOG(...) snprintf(log_line, sizeof log_line, __VA_ARGS__)
#define VKA_ENV(k, d) (d)
enum { VK_DRIVER_ID_MESA_TURNIP = 18, VK_DRIVER_ID_QUALCOMM_PROPRIETARY = 8 };
static struct { int driver_id; } V;
static int mappings = 30000;
static int plat_maps_count(int *max) { *max = 65530; return mappings; }
static uint64_t available = 4096;
static uint64_t mem_avail_mb(void) { return available; }
static uint64_t vka_mem_total(void) { return 12ull << 30; }
''' + take('runtime/vulkan/vka_pso.c', 'prep_limit vka_pso_prep_slots') + take('runtime/vulkan/vka_pso.c', 'pt_slots') + r'''
int main(void) {
    assert(vka_pso_prep_slots(4) && pt_slots(4, 1) && !*log_line);
    mappings = 32765;
    assert(!pt_slots(4, 0) && !*log_line);   // a worker adjustment is not a final stop
    assert(!pt_slots(4, 1) && strstr(log_line, "phase=parts reason=maps-limit"));
    assert(!vka_pso_prep_slots(4) && strstr(log_line, "phase=compute reason=maps-limit"));
    assert(strstr(log_line, "workerLimit=4 availableMiB=4096 reserveMiB=2048"));
    assert(strstr(log_line, "maps=32765 stopMaps=32765 maxMaps=65530"));
    mappings = -1;
    assert(pt_slots(4, 1));   // only compute requires known counters
    assert(!vka_pso_prep_slots(4) && strstr(log_line, "reason=maps-unknown"));
    available = 0;
    assert(!pt_slots(0, 1) && strstr(log_line, "reason=worker-limit workerLimit=0 availableMiB=?"));
    assert(!vka_pso_prep_slots(4) && strstr(log_line, "reason=memory-unknown workerLimit=4 availableMiB=?"));
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'prepare-limit'
            subprocess.run(['clang', '-Werror', *INCLUDES, '-I', VK, '-x', 'c', '-', '-o', exe], input=fixture, text=True, check=True)
            subprocess.run([exe], cwd=td, check=True, timeout=5)

    def test_parts_allocation_stop_keeps_the_last_partial_count(self):
        parts = whole(VK / 'vka_pso.c')
        fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
static char log_line[256];
#define VLOG(...) snprintf(log_line, sizeof log_line, __VA_ARGS__)
static unsigned progress;
static void pt_progress(uint32_t done, uint32_t total, uint32_t skipped) {
    assert(total == 100 && !skipped);
    progress = done;
}
static int finish(int failed, int oom, unsigned left) {
    struct { int failed, oom; } g = {failed, oom};
    int rc = 0;
    unsigned total = 100;
''' + section(parts, '        if (g.failed) rc = -3;', '\n    }\n    if (!rc) for') + r'''
    return rc;
}
int main(void) {
    assert(finish(0, 0, 4) == 0 && progress == 96 && !*log_line);
    assert(finish(1, 1, 3) == -3 && progress == 96 && !*log_line);
    assert(finish(0, 1, 2) == 1 && progress == 98);
    assert(strstr(log_line, "prepare limit: phase=parts reason=allocation"));
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'parts-allocation'
            subprocess.run(['clang', '-Werror', '-x', 'c', '-', '-o', exe], input=fixture, text=True, check=True)
            subprocess.run([exe], cwd=td, check=True, timeout=5)

    def test_import_logged_yields_without_closing_the_record(self):
        fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "vulkan/vka_cachefile.h"
_Atomic int vka_cache_full;
#include "vulkan/vka_psogate.h"
#define usleep(n) ((void)0)
#define VKA_ENV(k, d) (d)
enum { VK_DRIVER_ID_MESA_TURNIP = 18 };
static struct { int driver_id, qcom_old; } V;
static _Atomic int g_prep_low, g_pw_checked, g_pw_made, g_pw_compiled, g_pw_restored;
static pthread_mutex_t g_prep_mu = PTHREAD_MUTEX_INITIALIZER;
static int vka_importing, g_pw_load_n = 10, g_pw_target = 10, g_pw_threads, g_prep_decided, g_pc_path;
static int saved, closed, full, checks, fail_save;
static _Atomic size_t g_pc_size;
static size_t checkpoint;
static int finish_last;
static void vka_fp_host(const char *s) {} static int vka_init(void) { return 1; } static void pc_open(void) {}
static void vka_pck_drop_other(int path) { closed++; }
static unsigned made_on_disk;
static int fail_progress;
static int save_record(const char *name, const char *record, size_t length) {
    unsigned done, total, skipped;
    assert(!strcmp(name, "cursor.logged") && length == strlen(record));
    assert(sscanf(record, "1 %*16s %u %u %u", &done, &total, &skipped) == 3);
    assert(skipped <= done && done <= total);
    if (fail_progress) return 0;
    made_on_disk = done - skipped;
    if (done == total) full++;
    return 1;
}
#define vka_cache_replace save_record
#define VRED(...) ((void)0)
''' + take('runtime/vulkan/vka_pso.c', 'pass_progress') + r'''
static int vka_pso_checkpoint(void) { saved++; if (fail_save == ENOSPC) { errno = ENOSPC; vka_cache_io(-1); } return !fail_save; }
static uint64_t now_ns(void) { return 1; }
''' + take('runtime/vulkan/vka_pso.c', 'g_prep gate_cap') + r'''
static void pw_start(int n, int hold) { g_pw_threads = n; }
static int pw_running(void) { return !g_prep_low && g_pw_checked < g_pw_target; }
static int limit(void *p) {
    assert(checks < 3);
    if (checks == 2) {
        if (checkpoint) g_pc_size = checkpoint;   // progress saved by the periodic checkpoint
        if (finish_last) g_pw_checked = g_pw_target;   // last worker finishes as the gate closes
    }
    return ((int *)p)[checks++];
}
''' + take('runtime/vulkan/vka_pso.c', 'nxhost_vk_prepare_logged') + r'''
static int run(int first, int last) {
    int limits[] = {first, 1, last};
    g_pw_threads = g_prep_low = saved = full = closed = checks = 0;
    made_on_disk = 0;
    return nxhost_vk_prepare_logged(limit, limits);
}
int main(void) {
    setenv("DM_VK_IMPORT_PROGRESS", "cursor", 1);
    assert(!vkpg_import_slots(-1, 8192, 2048, 1, 65530, 0).slots);   // the compute loop drains on the same signal
    assert(run(0, 0) == 0 && closed && full && !g_pw_threads);   // no memory, as in g_logged
    fail_progress = 1;
    assert(run(0, 0) == -3 && !closed && !full);
    assert(run(2, 0) == -3 && !closed && !full && saved);
    fail_progress = 0;
    assert(run(-1, -1) == 1 && !closed && !full && !g_pw_threads);
    assert(run(3, -1) == 1 && !closed && !full && saved && checks == 3 && g_pw_threads == 3);
    assert(run(2, 0) == 0 && closed && full && saved);   // no memory and nothing made
    assert(run(1, -1) == 1 && g_pw_threads == 1 && !full && saved);
    assert(gate_cap() == vkpg_cap_default(0));   // the game and the boot hold keep their own limits
    g_pw_compiled = g_pw_made = g_pw_checked = 2;
    assert(run(2, 0) == 1 && !closed && !full && saved);
    assert(made_on_disk == 2);   // below the first one-second UI sample
    g_pw_made = g_pw_checked = 4;   // two more attempts, both rejected
    assert(run(2, -1) == 1 && !closed && !full && saved);
    assert(made_on_disk == 2);   // checking two more keys without building does not advance the saved count
    g_pw_restored = 2;   // next process restores the previous pair and builds two new ones
    assert(run(2, 0) == 1 && !closed && !full && saved && made_on_disk == 4);
    g_pw_checked = g_pw_made = 6;
    g_pw_restored = 4;
    assert(run(2, -1) == 1 && !closed && !full && saved && made_on_disk == 6);
    g_pc_size = 128;
    assert(run(2, -1) == 1 && !closed && !full && saved && !made_on_disk);   // driver hit, no growth
    assert(run(2, 0) == 0 && closed && full && saved);
    checkpoint = 256;
    assert(run(2, 0) == 1 && !closed && !full && saved && made_on_disk == 6);
    finish_last = 1;
    checkpoint = 384;
    assert(run(2, 0) == 0 && closed && full && saved);
    finish_last = 0;
    g_pw_checked = 6;
    fail_save = 1;
    assert(run(2, -1) == -3 && !closed && !full && saved);
    assert(run(2, 0) == -3 && !closed && !full && saved);
    fail_save = ENOSPC;
    assert(run(2, -1) == -ENOSPC && !closed && !full && saved);
    vka_cache_full = 0;
    assert(run(2, 0) == -ENOSPC && !closed && !full && saved);
    vka_cache_full = 0;
    g_pw_checked = g_pw_target;
    fail_save = 1;
    assert(run(2, 2) == -3 && !closed && !full && saved);
    g_pw_compiled = 0;
    g_pw_restored = g_pw_made = g_pw_checked = 1;
    assert(run(2, -1) == 1 && !closed && !full && saved && !made_on_disk);   // heat, cache hit only
    assert(run(2, 0) == 0 && closed && full && saved);   // no new work to resume from on low memory
    g_pw_target = 1;
    assert(run(2, 2) == 0 && closed && full && saved);   // one rejected key with no cache to save
    fail_save = 0;
    assert(run(2, -1) == 0 && closed && full && saved);
    g_pw_load_n = 0;
    assert(run(-1, -1) == 0 && closed && full && !g_pw_threads);
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'logged'
            subprocess.run(['clang', '-Werror', *INCLUDES, '-I', VK, '-x', 'c', '-', '-o', exe], input=fixture, text=True, check=True)
            subprocess.run([exe], cwd=td, check=True, timeout=5)

    def test_hold_end_with_a_build_in_flight(self):
        # a first Skip (or the hold's end) waits for the builds compiling: the hold ends when they return, or DM_VK_HOLD_STOP_MS later (300 ms here);
        # "forced": a second Skip (Start now) ends it at once and hands the late build's gate slot back, so a frame's compile is admitted and not held by it
        fixture = hold_fixture() + take('runtime/vulkan/vka_pso.c', 'hold_live hold_enter hold_leave') + r'''
int dm_guest_suspended(void) { return 0; }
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
    prep_arm();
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
int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "clean")) {
        assert(vkpb_add(&g_busy, 3)); unf_write(g_busy_path, &g_busy);
        assert(!access(g_busy_path, F_OK));
        vka_pso_clean_exit();
        assert(access(g_busy_path, F_OK) && !g_busy.n && g_spec_exiting);
        return 0;
    }
    if (!strcmp(argv[1], "forced")) return forced();
    compile_ms = atoi(argv[1]);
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
'''
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'hold'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', *INCLUDES, '-I', VK, '-x', 'c', '-', '-pthread', '-o', exe],
                           input=fixture, text=True, check=True)
            for compile_ms in ('50', '900', 'forced', 'clean'):   # returns inside the bound (300 ms here), after it, or a second Skip
                subprocess.run([exe, compile_ms], cwd=td, check=True)


    def test_hold_compute_record(self):
        # the library's compute pass in the boot hold (vka_pso.c hold_compute, vka_shader.c vka_compute_pass_list / vka_compute_pass_done): it runs while the import's
        # record is not complete for this driver and cache, and writes it complete only when every entry was made or skipped, none failed, nothing stopped, the cache saved
        pso, shc = (whole(VK / n) for n in ('vka_pso.c', 'vka_shader.c'))
        game = (launcher_src.APP / 'main/java/dev/nxnative/android/GameEnv.java').read_text()
        self.assertIn('env.add("DM_VK_IMPORT_PROGRESS=" + ComputeProgress.file(act, temp, id));', game)   # the record the import service writes (GpuPrepareService)
        self.assertIn('hold_compute();   // (the library', pso)
        fixture = hold_fixture() + r"""
int dm_guest_suspended(void) { return 0; }
#undef VLOGQ
#define VLOGQ(tag, ...) printf(__VA_ARGS__), printf("\n")
#include <stdlib.h>
typedef struct vka_shader { uint64_t key; } vka_shader;
enum { VKA_NSTAGE = 8, DMSH_VK_STAGE_CS = 5 };
typedef struct { int set; } vka_layout;
typedef struct { unsigned entry_count; } dmsh_vk_header;
typedef struct { int stage; uint64_t key; } dmsh_vk_entry;
static const dmsh_vk_header H = {6};
static const dmsh_vk_entry E[6] = {{5, 1}, {0, 2}, {5, 3}, {5, 4}, {4, 5}, {5, 6}};   // compute entries 1, 3, 4 and 6
static struct { const dmsh_vk_header *h; const dmsh_vk_entry *ent; } g_lib = {&H, E};
static unsigned forms;   // the mesh shaders' compute forms, which the hold leaves to the import
enum { FORM_CS = -1, FORM_INT = -2 };
typedef struct { uint32_t entry; int form; } pass_item;
enum { TYPED_ASK };
static int enable_typed, typed_now;
static int vka_pass_typed(int who) { return typed_now; }
static unsigned pass_items(pass_item *out, unsigned *compute, int typed) {
    if (out && enable_typed) assert(typed_now && !typed);   // first draw between count and fill: no extra items in this allocation
    unsigned n = 0;
    for (unsigned i = 0; i < H.entry_count; i++) if (E[i].stage == DMSH_VK_STAGE_CS) { if (out) out[n] = (pass_item){i, FORM_CS}; n++; }
    *compute = n;
    for (unsigned i = 0; i < forms; i++) { if (out) out[n] = (pass_item){1, (int)i}; n++; }
    return n;
}
static int exchanges, inspected;
static int cs_lanes_changed(const dmsh_vk_entry *e) { inspected++; return (exchanges >> e->key) & 1; }
static int g_cs_lanes, g_lib_empty, accepted_now = 1, checkpoint_ok = 1, fail_key, stop_key, built;
static int lib_ready(void) { return 1; }
static uint64_t vka_compute_cache_id(int *a) { typed_now = enable_typed; *a = accepted_now; return 0x1234567890abcdefull; }
static int stop_save;
static int vka_pso_checkpoint(void) {
    if (stop_save) prep_end("the player skipped the rest");
    if (checkpoint_ok) accepted_now = 1;
    return checkpoint_ok;
}
static int vka_cache_replace(const char *path, const void *b, size_t n) { FILE *f = fopen(path, "w"); if (!f) return 0; fwrite(b, 1, n, f); fclose(f); return 1; }
static vka_shader shaders[8];
static vka_shader *vka_shader_by_key(uint64_t k) { shaders[k].key = k; return &shaders[k]; }
static int vka_shader_refused(uint64_t k) { (void)k; return 0; }
static int vka_layout_of(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out) { (void)sh; (void)compute; out->set = 1; return 1; }
static int vka_is_ndve_key(uint64_t k) { return k == 4; }   // one this renderer never makes
static void vka_pso_save(int force) { (void)force; }
static unsigned g_pw_load_n;
static int g_prep_guard = 1, g_prep_floor = 1024;
static int low_mem, interrupted, floor_stop, reuse;
static _Atomic int g_prep_low;
static uint64_t mem_avail_mb(void) { return low_mem ? 512 : 4096; }
static int prep_low_memory(uint64_t mb) { return g_prep_low = mb < (unsigned)g_prep_floor || (floor_stop && built); }
static int unf_has(uint64_t key) { return interrupted && key == 3; }
static uint64_t active_key;
static void spec_begin(uint64_t key) { assert(!active_key); active_key = key; }
static void spec_end(uint64_t key) { assert(active_key == key); active_key = 0; }
static int use_private, mergefail, finished;
static int vka_prepare_compute_pipeline(vka_shader *cs, const vka_layout *lay, uint64_t umask) {
    (void)lay; assert(g_gate.busy == 1 && atomic_load(&g_hold_busy) == 1);   // through the gate, as hold work
    built++;
    if (cs->key == (uint64_t)stop_key) prep_end("the player skipped the rest");   // a Skip while it compiles: this one finishes, no other starts
    return cs->key == (uint64_t)fail_key ? -1 : 1;
}
"""
        fixture += 'typedef struct { void *stamp; } hc_device;\nstatic hc_device g_hc;\n'
        fixture += section((VK / 'vka.h').read_text(), 'typedef struct { unsigned end, skipped, kept, count; } vka_compute_update;', 'unsigned vka_compute_pass_list(')
        fixture += section(shc, 'static int compute_cursor_save(', '\n__attribute__')
        fixture += section(shc, "// For the boot hold's compute pass", '\n// ---------- Programs')
        fixture += 'static int hc_present(uint64_t key); static void hc_start(void); static int hc_build(unsigned i); int hc_finish(unsigned made);\n'
        fixture += take('runtime/vulkan/vka_pso.c', 'hold_decided g_hc_once g_hc_keys g_hc_n g_hc_resume g_hc_old HC_SKIPPED g_hc_result g_hc_in g_hc_start g_hc_private hold_live hold_enter hold_leave '
                       'hc_list hc_one g_hc_mu g_hc_cv g_hc_next g_hc_epoch g_hc_lost g_hc_first hc_order hc_index hc_publish hc_claim hc_return hold_compute hold_plan')
        fixture += r"""
static void hc_start(void) { g_hc_private = use_private; }
static int hc_present(uint64_t key) { return reuse && key == 3; }
static int hc_build(unsigned i) {
    assert(use_private && active_key == g_hc_keys[i]);
    return vka_prepare_compute_pipeline(vka_shader_by_key(active_key), NULL, 0);
}
typedef struct { int fd; } vka_cache_snapshot;
static double hc_unmapped(void) { return 0; }
static int hc_export(hc_device *h, vka_cache_snapshot *s) { assert(use_private && !finished); return 1; }
static void hc_destroy(hc_device *h) { assert(!finished++ && atomic_load(&g_hold_busy)); }
static int transferred;
static int hc_merge(vka_cache_snapshot *s, unsigned made) { assert(finished && made); transferred = made; return !mergefail; }
static void vka_cache_snapshot_close(vka_cache_snapshot *s) {}
"""
        fixture += take('runtime/vulkan/vka_pso.c', 'hc_finish')
        fixture += r"""
static const char *rec;
static void record(const char *s) { FILE *f = fopen(rec, "w"); fputs(s, f); fclose(f); }
static int has(const char *want) { char b[128] = {0}; FILE *f = fopen(rec, "r"); if (!f) return !want; size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0; return want && !strcmp(b, want); }
int main(int argc, char **argv) {
    assert(argc == 3); rec = argv[2];
    const char *mode = argv[1];
    uint64_t *k = NULL; unsigned resume, skipped; vka_compute_update old;
    if (!strcmp(mode, "list")) {
        assert(!vka_compute_pass_list(&k, &resume, &skipped, &old));                            // no record asked for: nothing
        setenv("DM_VK_IMPORT_PROGRESS", rec, 1);
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 4 && k[0] == 1 && k[1] == 3 && k[2] == 4 && k[3] == 6); free(k);   // none yet: the library's compute entries in order
        record("1 1234567890abcdef 4 4 1\n");  assert(!vka_compute_pass_list(&k, &resume, &skipped, &old));          // complete for this driver and cache
        g_cs_lanes = enable_typed = 1;
        assert(!vka_compute_pass_list(&k, &resume, &skipped, &old) && resume == 4 && skipped == 1);   // no exchanges, no work
        enable_typed = typed_now = 0;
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
        forms = 2; record("1 1234567890abcdef 6 6 1\n");
        assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 2 && resume == 4 && skipped == 1 && k[0] == 3 && k[1] == 6); free(k);
        assert(vka_compute_pass_done(6, 1, old) && has("1 1234567890abcdef 6 6 1\nlanes32\n"));   // both mesh forms stay complete
        record("1 1234567890abcdef 6 6 2\n");   // only mesh forms, with a different count: none of the old skips carry over
        assert(!compute_cursor_read(rec, 0x1234567890abcdefull, 2, 0, &skipped, &old) && !skipped && !old.end && !old.skipped);
        forms = 0;
        g_cs_lanes = 0;
        accepted_now = 0; assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 4); free(k); accepted_now = 1;   // a cache not read as saved (a driver change): again
        record("1 1234567890abcdef 3 4 1\n");  assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 1 && resume == 3 && skipped == 1 && k[0] == 6); free(k);   // the import stopped part way
        forms = 2; record("1 1234567890abcdef 4 6 1\n"); assert(!vka_compute_pass_list(&k, &resume, &skipped, &old));   // the compute shaders done, the forms not
        record("1 1234567890abcdef 3 6 1\n"); assert(vka_compute_pass_list(&k, &resume, &skipped, &old) == 1 && resume == 3); free(k); assert(vka_compute_pass_done(4, 1, old) && has("1 1234567890abcdef 4 6 1\n")); forms = 0;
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
    if (!strcmp(mode, "stop")) stop_key = 3;
    prep_arm(); g_prep_decided = 1;
    g_pw_load_n = 1; g_pw_target = strcmp(mode, "filtered") != 0;   // RAM saver can defer every recipe
    hold_plan();   // the hold's start: its whole count before anything is built
    unsigned remaining = resumed ? 1 : upgrade ? 2 : 4;
    assert(atomic_load(&g_hold_planned) && atomic_load(&g_hc_total) == remaining && !built);
    hold_compute();
    printf("%s: %d built, %u of %u checked\n", mode, built, atomic_load(&g_hc_checked), atomic_load(&g_hc_total));
    assert(atomic_load(&g_hc_total) == atomic_load(&g_hc_checked) && atomic_load(&g_hc_total) <= remaining && g_gate.busy == 0 && !atomic_load(&g_hold_busy));
    if (!strcmp(mode, "all") || !strcmp(mode, "filtered")) assert(built == 3 && has("1 1234567890abcdef 4 4 1\n") && atomic_load(&g_prep));   // NDVE skipped, the rest made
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
"""
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'compute'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', *INCLUDES, '-I', VK, '-x', 'c', '-', '-pthread', '-o', exe],
                           input=fixture, text=True, check=True)
            for mode in ('list', 'all', 'filtered', 'fail', 'mergefail', 'savefail', 'stop_save', 'stop', 'floor', 'resume', 'reuse', 'lowmem', 'interrupted', 'upgrade'):
                subprocess.run([exe, mode, Path(td) / (mode + '.progress')], check=True)

    def test_old_guesses_are_deleted(self):
        # the files Predict unseen pipelines left (up to 1 GiB), of this driver and the others'; the caches, the recorded lists, the shader parts and another program's files stay
        pso = whole(VK / 'vka_pso.c')
        self.assertIn('    guesses_drop();\n', section(pso, 'static void *saver_main(void *a) {', '\n}\n'))
        fixture = r"""
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define VLOG(...) (printf(__VA_ARGS__), printf("\n"))
static char g_pc_path[1024], g_pw_shared[8] = "x";
"""
        fixture += section(pso, 'static int game_list_next(', '\n}\n') + '\n}\n' + section(pso, 'void guesses_drop(void) {', '\n}\n') + '\n}\n'
        fixture += 'int main(int argc, char **argv) { (void)argc; snprintf(g_pc_path, sizeof g_pc_path, "%s", argv[1]); guesses_drop(); guesses_drop(); return 0; }\n'
        with tempfile.TemporaryDirectory() as td:
            d = Path(td) / 'files'; d.mkdir(); exe = Path(td) / 'drop'
            own, other = 'vk_pipelines_turnip.bin', 'vk_pipelines_qcom.bin'
            gone = [c + e for c in (own, other) for e in ('.pstore', '.progs', '.pred.busy', '.pred.unfinished')]
            kept = [c + e for c in (own, other) for e in ('', '.keys', '.parts', '.parts.idx', '.heavy', '.busy', '.unfinished')] + ['save.progs']
            for n in gone + kept: (d / n).write_bytes(b'x' * 10)
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-fsanitize=address,undefined', '-x', 'c', '-', '-o', exe], input=fixture, text=True, check=True)
            out = subprocess.run([exe, d / own], check=True, capture_output=True, text=True, env={'DM_TEMP': str(d)}).stdout
            self.assertEqual(sorted(p.name for p in d.iterdir()), sorted(kept))
            self.assertEqual(out.count('8 files'), 1)   # (said once: the second look finds none)


    def test_hold_compute_asks_the_saved_cache(self):
        # a program the game's saved cache file holds is not compiled again when the import's record began at 0 (vka_pso.c hc_saved, hc_build); a driver that would copy the
        # file's entries gets no second cache
        pso = whole(VK / 'vka_pso.c')
        fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <vulkan/vulkan_core.h>
#define VLOGQ(...) ((void)0)
#define VRED_ONCE(...) ((void)0)
#undef MADV_PAGEOUT
#define MADV_PAGEOUT 0
#define madvise(p, n, how) ((void)0)
#define H(type, n) ((type)(uintptr_t)(n))
enum { VKA_NSTAGE = 8, CS_PREP };
typedef struct { uint64_t key; } vka_shader;
typedef struct { VkPipelineLayout layout; VkDescriptorSetLayout set0; } vka_layout;
typedef struct { uint64_t key, hash; } vka_pck_ent;
typedef struct { PFN_vkCreatePipelineCache vkCreatePipelineCache; PFN_vkDestroyPipelineCache vkDestroyPipelineCache; PFN_vkCreateComputePipelines vkCreateComputePipelines;
                 PFN_vkDestroyPipeline vkDestroyPipeline; PFN_vkDestroyShaderModule vkDestroyShaderModule; PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout;
                 PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout; } vka_fns;
static struct { int cache_ctl; } V = {1};
static char file[4096]; static const void *g_pc_map = file; static size_t g_pc_map_len = sizeof file;
static uint64_t g_hc_keys[2] = {7, 8};   // 7 is in the file, 8 is not
static uint64_t now_ns(void) { return 0; }
static int cs_shared_over(const vka_shader *cs) { (void)cs; return 0; }
static vka_shader *vka_hold_shader(uint64_t key) { vka_shader *s = malloc(sizeof *s); s->key = key; return s; }
static uint64_t vka_shader_content(uint64_t key) { return key * 2; }
static VkShaderModule vka_hold_module(VkDevice dev, vka_shader *cs) { (void)dev; (void)cs; return H(VkShaderModule, 1); }
'''
        fixture += take('runtime/vulkan/vka_pso.c', 'cs_result')
        fixture += take('runtime/vulkan/vka_pso.c', 'VKA_PC_REF_STYPE vka_pc_ref')
        fixture += take('runtime/vulkan/vka_pso.c', 'hc_device g_hc')
        fixture += section(pso, 'enum { HC_SKIPPED', '\n')
        fixture += r'''
static int honours, compiled, dropped;
static VkResult VKAPI_CALL new_cache(VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *c) {
    (void)d; (void)a; assert(ci->pInitialData == file && ci->initialDataSize == sizeof file);
    ((vka_pc_ref *)ci->pNext)->honoured = honours; *c = H(VkPipelineCache, 2); return VK_SUCCESS;
}
static void VKAPI_CALL end_cache(VkDevice d, VkPipelineCache c, const VkAllocationCallbacks *a) { (void)d; (void)a; assert(c == H(VkPipelineCache, 2)); dropped++; }
static void VKAPI_CALL end_pipe(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) { (void)d; (void)p; (void)a; }
static void VKAPI_CALL end_mod(VkDevice d, VkShaderModule p, const VkAllocationCallbacks *a) { (void)d; (void)p; (void)a; }
static void VKAPI_CALL end_layout(VkDevice d, VkPipelineLayout p, const VkAllocationCallbacks *a) { (void)d; (void)p; (void)a; }
static int layout_make(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *out, int keep, const hc_device *h) { (void)sh; (void)compute; (void)pad; (void)out; (void)keep; (void)h; return 1; }
static void cs_measure(int kind, VkPipelineCreationFeedback fb, VkResult r, uint64_t ns, int typed) { (void)kind; (void)fb; (void)r; (void)ns; (void)typed; }
static cs_result cs_compile(VkDevice dev, PFN_vkCreateComputePipelines create, VkPipelineCache cache, VkPipelineCreateFlags flags, vka_shader *cs, const vka_layout *lay, VkShaderModule mod, int track) {
    (void)dev; (void)create; (void)lay; (void)mod; (void)track;
    cs_result r = {.p = H(VkPipeline, 3)};
    if (cache == H(VkPipelineCache, 2)) {   // the saved file: asked only, never compiled into
        assert(flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
        if (cs->key != 7) r = (cs_result){.result = VK_PIPELINE_COMPILE_REQUIRED};
    } else { assert(cache == H(VkPipelineCache, 1) && !flags); compiled++; }
    return r;
}
'''
        fixture += take('runtime/vulkan/vka_pso.c', 'hc_saved')
        fixture += take('runtime/vulkan/vka_pso.c', 'hc_build')
        fixture += r'''
int main(void) {
    vka_pck_ent st[2] = {{0}};
    g_hc = (hc_device){.cache = H(VkPipelineCache, 1), .stamp = st, .fn = {new_cache, end_cache, NULL, end_pipe, end_mod, end_layout, NULL}};
    honours = 0; hc_saved(&g_hc); assert(!g_hc.saved && dropped == 1);
    assert(hc_build(0) == HC_MADE && compiled == 1 && st[0].key == 7);   // nothing to ask: compiled, as before
    st[0] = (vka_pck_ent){0}; compiled = 0;
    honours = 1; hc_saved(&g_hc); assert(g_hc.saved && dropped == 1);
    assert(hc_build(0) == HC_PRESENT && !compiled && !st[0].hash);
    assert(hc_build(1) == HC_MADE && compiled == 1 && st[1].key == 8);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'saved'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', *INCLUDES, '-I', REPO / 'third_party/vulkan-headers/include', '-x', 'c', '-', '-o', exe],
                           input=fixture, text=True, check=True)
            subprocess.run([exe], check=True)


if __name__ == '__main__':
    unittest.main()
