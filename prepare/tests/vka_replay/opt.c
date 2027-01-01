#include "fixture.h"
#include "vka_pso_parts.h"
#include <sys/resource.h>
#include <setjmp.h>
pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
uint64_t g_opt_waiting, g_nopt;
_Atomic int g_prep, vka_hang_declared;
static int busy, reads, logs, compiling;
static int built = 42, original = 13, no_mem, destroyed[16];
static uint64_t t = 5000000000ull, stop;
uint64_t now_ns(void) { return t; }
static void delay(int us);
#define usleep delay
#define vka_fp_host(...) ((void)0)
#define setpriority(...) ((void)0)
#define vka_off_top_cores(...) 0
#undef VLOGQ
#define VLOGQ(...) logs++
static jmp_buf idle;
static void next_job(void);
#define pause_point() next_job()
#define unf_has(k) 0
#define gate_heavy(...) 1
#define pstate_fill(...) 1
#define full_pipeline(...) ((VkPipeline)(uintptr_t)built)
#define spec_begin(k) (++compiling)
#define spec_end(k) (--compiling)
#define pstate_free free
#include "vka_psoopt.c"
static void next_job(void) { if (!g_opt_head) longjmp(idle, 1); }
static uint64_t fraction, avail, after;
void vka_ram_now(uint64_t *total, uint64_t *available) {
    reads++; *total = 8ull << 30; *available = (avail << 20) + fraction;
}
int gate_enter(int frame, int heavy, int *cached) { assert(!frame && !busy && !cached); busy++; return heavy; }
uint64_t gate_hold(int tok, uint64_t key) { assert(tok == 1 && key == 7); avail = after; return 0; }
void gate_leave(int tok) { assert(tok == 1 && busy == 1); busy--; }
static void (*finish)(void *);
static opt_job *pending;
uint64_t vka_fence_last(void) { return 17; }   // earlier work on another queue may have a higher fence
int vka_after_copy(uint64_t fence, void (*fn)(void *), const void *arg, size_t n) {
    assert(fence == 17 && n == sizeof pending && !finish);
    if (no_mem) return 0;
    finish = fn; memcpy(&pending, arg, n); return 1;
}
static void destroy(VkDevice device, VkPipeline pipe, const VkAllocationCallbacks *unused) {
    uintptr_t p = (uintptr_t)pipe;
    assert(device == V.dev && !unused && p >= 13 && p < 16 && !destroyed[p]++);
}
static void delay(int us) { t += us * 1000ull; if (t < stop) atomic_store(&g_opt_burst, t); }   // until stop the recording thread makes one all the time
static uint64_t waited(uint64_t last, uint64_t busy) { uint64_t t0 = t; atomic_store(&g_opt_burst, last ? t0 - last : 0); stop = t0 + busy; opt_calm(); return (t - t0) / 1000000; }
static int calm(void) {
    assert(waited(0, 0) == 0);                 // none made yet
    assert(waited(200000000, 0) == 0);         // the last one long ago
    assert(waited(1, 0) == 100);               // just now
    assert(waited(1, 300000000) == 390);       // a burst of 0.3 s, then calm
    assert(waited(1, 9000000000ull) == 1000);  // all the time: a second a job
    set_number("DM_VK_PSO_OPT_CALM", 0); assert(waited(1, 300000000) == 0);
    return 0;
}
static void worker(uint64_t before, uint64_t at_build, int replace) {
    vka_shader sh = {.key=7};
    gval g = {.p=(VkPipeline)(uintptr_t)original, .linked=1};
    opt_job *j = calloc(1, sizeof *j);
    j->g = &g; j->sh[0] = &sh;
    avail = before; after = at_build; g_opt_waiting = 1; g_nopt = 0;
    g_opt_head = j;
    g_opt_tail = &j->next;
    if (!setjmp(idle)) opt_main(NULL);
    assert(!busy && !compiling && !g_opt_waiting);
    assert((uintptr_t)g.p == (replace ? 42 : original) && g.linked == !replace && g_nopt == replace);
}
static int attempt(uint64_t before, uint64_t at_build) {
    avail = before; after = at_build;
    int tok, ok = opt_enter(7, 1, &tok);
    if (ok) gate_leave(tok);
    assert(!busy);
    return ok;
}
int main(int argc, char **argv) {
    if (argc > 1) return calm();
    vk.vkDestroyPipeline = destroy;
    set_number("DM_VK_PSO_OPT_MEM_MB", 2048);
    assert(attempt(702, 400));
    set_number("DM_VK_RAM_SAVER", 1); assert(attempt(702, 400));
    set_number("DM_VK_RAM_SAVER", 2); g_prep = 1; assert(attempt(702, 400));
    g_prep = 0; set_number("DM_VK_PSO_OPT_MEM_MB", 0); assert(attempt(702, 400));
    assert(!reads && !logs);
    set_number("DM_VK_PSO_OPT_MEM_MB", 2048);
    assert(!attempt(702, 2500) && reads == 1 && logs == 1);
    assert(!attempt(2500, 967) && logs == 2);   // lost the room while waiting, returned the slot
    assert(attempt(2048, 2048) && attempt(0, 0));
    worker(702, 2500, 0); worker(2500, 967, 0);
    built = 0; worker(2500, 2500, 0); built = 42;
    vka_pso_retire(); assert(!finish);       // skipped or failed, the linked pipeline stays live
    worker(2500, 2500, 1);
    original = 14; set_number("DM_VK_RAM_SAVER", 1); worker(702, 400, 1); set_number("DM_VK_RAM_SAVER", 2);
    assert(!finish && !destroyed[13] && !destroyed[14]);   // inline replay has no fence yet
    no_mem = 1; vka_pso_retire(); assert(!finish); no_mem = 0;
    vka_pso_retire(); assert(finish && !destroyed[13] && !destroyed[14]);
    vka_pso_retire();   // no double queue
    finish(&pending); finish = NULL;
    assert(destroyed[13] == 1 && destroyed[14] == 1 && g_opt_freed == 2);
    original = 15; set_number("DM_VK_RAM_SAVER", 0); worker(702, 400, 1); set_number("DM_VK_RAM_SAVER", 2);
    vka_pso_retire(); assert(finish); vka_hang_declared = 1; finish(&pending); assert(!destroyed[15]);
    set_number("DM_VK_PSO_OPT_MEM_MB", 512); assert(attempt(702, 512) && !attempt(702, 511));
    fraction = 512 * 1024;   // 512 KiB must still stop work before and after the wait
    assert(!attempt(0, 702) && !attempt(702, 0));
    assert(attempt(512, 512) && !attempt(511, 512));
    return 0;
}
