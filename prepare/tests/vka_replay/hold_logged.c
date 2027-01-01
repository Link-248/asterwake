#include "fixture.h"
#include "vka_pso_parts.h"

_Atomic int vka_cache_full, g_prep_low, g_prepare_state;
_Atomic uint32_t g_pw_checked;
_Atomic size_t g_pc_size;
int vka_importing, g_prep_guard, g_prep_floor;
uint32_t g_pw_load_n = 10, g_pw_target = 10;
size_t *g_pw_order;
static int saved, closed, full, checks, fail_save;
static size_t checkpoint;
static int finish_last;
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

#define vka_shader_lib_path(...) NULL
#define vka_prepare_source_pair(...) (abort(), 0)
#define mem_avail_mb() 4096
_Atomic int g_pso_paused;
#define pc_open() ((void)0)
#define vka_fp_host(...) 0
#define vka_init() 1
#define vka_pck_drop_other(path) closed++
#define pw_pick_on() 0
#define pw_order(s) 1
#define heavy_load() ((void)0)
#define vka_compiler_thread(...) 0
#define pthread_detach(t) 0
#define gettid() 0
#define mallopt(...) 0
#define now_ns() 1
#define usleep(n) ((g_prep_low || g_pw_checked >= g_pw_target) ? (void)(g_pw_done = g_pw_threads) : (void)0)
int vka_pso_checkpoint(void) { saved++; if (fail_save == ENOSPC) { errno = ENOSPC; vka_cache_io(-1); } return !fail_save; }
#include "vka_psohold.c"
static int limit(void *p) {
    assert(checks < 3);
    if (checks == 2) {
        if (checkpoint) g_pc_size = checkpoint;   // progress saved by the periodic checkpoint
        if (finish_last) g_pw_checked = g_pw_target;   // last worker finishes as the gate closes
    }
    return ((int *)p)[checks++];
}
static int run(int first, int last) {
    int limits[] = {first, 1, last};
    g_pw_done = g_pw_threads = g_prep_low = saved = full = closed = checks = 0;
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
   // the game and the boot hold keep their own limits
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
    g_pw_load_n = g_pw_target = 1;
    assert(run(2, 2) == 0 && closed && full && saved);   // one rejected key with no cache to save
    fail_save = 0;
    assert(run(2, -1) == 0 && closed && full && saved);
    g_pw_load_n = 0;
    assert(run(-1, -1) == 0 && closed && full && !g_pw_threads);
}
