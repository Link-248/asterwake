#include "fixture.h"
#define gettid() 42
#include "vka_psocrash.c"

char g_pc_path[1024] = "cache";
_Atomic int vka_cache_full;
int vka_importing = 1;
struct build_state g_build[NBUILD];
int g_sv_up;
vka_save_queue g_save_queue = VKA_SAVE_QUEUE_INIT;
void plat_sem_signal(plat_sem_t *s) { abort(); }
void vka_pso_clean_exit(void) {}
uint64_t now_ns(void) { return 20000000000ull; }
static int maps, reuse;
static void start(uint64_t k) {
    g_build[0].tid = -1;
    g_build[0].vs = k;
    g_build[0].id[0] = k + 1;
    g_build[0].id[1] = k + 2;
    g_build[0].t0 = k == 10 ? 1 : now_ns();
    g_build[0].tid = 12;
}
int plat_maps_count(int *max) {
    if (reuse) {
        g_build[0].tid = 0;   // the old build ends while the handler reads maps
        start(20);
    }
    *max = 65530;
    return maps;
}
static void reuse_slot(void) {
    strcpy(g_crash_path, "cache.crashed");
    start(10);
    build_crashed();
    assert(access(g_crash_path, F_OK) != 0);
    maps = 65530;
    reuse = 1;
    for (int i = 0; i < 2; i++) {
        start(10);
        build_crashed();
    }
    char lines[2 * VKPC_LINE];
    int fd = open(g_crash_path, O_RDONLY);
    assert(fd >= 0 && read(fd, lines, sizeof lines) == sizeof lines);
    close(fd);
    vkpc_log l = {0};
    vkpc_parse(&l, lines, sizeof lines);
    assert(!vkpc_unsafe(&l, 21, 22));
    assert(vkpc_unsafe(&l, 11, 12) && g_crash_key == 10);
    g_build[0].tid = 42;
    maps = 1;
    reuse = 0;
    build_crashed();
    assert(g_crash_key == 20);
    // the driver calls exit() on the thread that compiles: noted. A normal end beside another thread's compile: not
    g_crash_key = 0;
    assert(build_exited() && g_crash_key == 20);
    g_crash_key = 0;
    g_build[0].tid = 12;
    assert(!build_exited() && !g_crash_key);
}
int main(int argc, char **argv) {
    if (argc == 1) { reuse_slot(); return 0; }
    const uint64_t keys[] = {1, 2, 3};
    int pass = atoi(argv[1]);
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP;
    unf_load();
    for (int i = 0; i < 3; i++) {
        assert(vka_pso_prep_heavy(keys[i]) == (pass ? 2 : 0));
        assert(vka_pso_prep_skip(keys[i]) == (pass == 2 && i == 1));
    }
    assert(g_retry.n == (pass == 1 ? 3 : 0));
    assert(g_import_busy == (pass == 2) && g_unf_n == (pass == 2));
    if (!pass) vka_pso_prep_begin(keys, 3);
    else for (int i = 0; i < 3; i++) if (!vka_pso_prep_skip(keys[i])) {
        vka_pso_prep_begin(keys + i, 1);
        if (pass == 1 && i == 1) _exit(0);
        vka_pso_prep_end(keys + i, 1);
    }
    _exit(0);
}
