// What the thread and waiting system calls answer to odd arguments, against Horizon's kernel (Atmosphère libmesosphere: svc/kern_svc_thread.cpp, kern_svc_activity.cpp,
// kern_svc_synchronization.cpp, kern_k_synchronization_object.cpp, kern_k_thread.cpp). The process: priorities 28 to 59, cores 0 to 2 of eight, main thread priority 45 on core 1.
#include "base/dm.h"
static int ounce;
int dm_sdk_ounce(void) { return ounce; }
static int64_t fixed_us;
static int64_t cpu_us(plat_thread_t t) { return fixed_us ? fixed_us : plat_thread_cpu_us(t); }
#define plat_thread_cpu_us cpu_us
#include "guest/hle_thread.c"
#undef plat_thread_cpu_us
#include <assert.h>
#include <sys/wait.h>
pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;
_Alignas(4096) uint64_t dm_gate_top[1024];
const uint8_t dm_gate_stubs[16 * 1024];
void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) { (void)sp; ((void (*)(uint64_t))entry)(arg); uint64_t r[31] = {0}; svc_thread(0x0A, r); abort(); }

static int g_fails, g_checks;
static uint64_t R[31];
static uint32_t svc(int num, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4, uint64_t x5) {
    memset(R, 0, sizeof R); R[0] = x0; R[1] = x1; R[2] = x2; R[3] = x3; R[4] = x4; R[5] = x5;
    assert(svc_thread(num, R)); return (uint32_t)R[0];
}
static void want(const char *what, uint64_t got, uint64_t expected) {
    g_checks++; if (got == expected) return;
    g_fails++; printf("✗ %s: %#llx, a console %#llx\n", what, (unsigned long long)got, (unsigned long long)expected);
}
static _Atomic int g_stop;
static void spin(uint64_t a) { (void)a; while (!atomic_load(&g_stop)) { uint64_t r[100] = {1000000}; thr_svc_enter(r, 0); svc_thread(0x0B, r); thr_svc_leave(); } }   // through the gate, so that it can be paused
static uint32_t make(int prio, int core) { static uint8_t st[8][4096] __attribute__((aligned(16))); static int n; return svc(0x08, 0, (uint64_t)spin, 0, (uint64_t)(st[n++ & 7] + 4096), (uint64_t)(int64_t)prio, (uint64_t)(int64_t)core); }
#define SELF 0xFFFF8000u
#define FOREVER UINT64_MAX

static void tick_rate(int core, uint64_t rate) {
    uint32_t res = 0;
    fixed_us = 1000000;
    want("one CPU second on all cores", dm_thread_ticks(SELF, UINT64_MAX, &res), rate);
    want("one CPU second on its core", dm_thread_ticks(SELF, core, &res), rate);
    fixed_us = 0;
}
static void closed_handles(void) {
    uint32_t old_write, old = hle_new_event(&old_write);
    want("close read end", svc(0x16, old, 0, 0, 0, 0, 0), 0);
    want("close write end", svc(0x16, old_write, 0, 0, 0, 0, 0), 0);
    uint32_t write_end, fresh = hle_new_event(&write_end);
    want("replacement read end has a new number", fresh != old, 1);
    want("replacement write end has a new number", write_end != old_write, 1);
    want("stale signal", svc(0x11, old_write, 0, 0, 0, 0, 0), R_BAD_HANDLE);
    want("replacement is still clear", svc(0x18, 0, (uintptr_t)&fresh, 1, 0, 0, 0), R_TIMEOUT);
    want("stale wait", svc(0x18, 0, (uintptr_t)&old, 1, 0, 0, 0), R_BAD_HANDLE);
    want("stale copy", hle_try_dup_readable_handle(old), 0);
    want("stale close", svc(0x16, old, 0, 0, 0, 0, 0), 0);
    want("pseudo handle close", svc(0x16, SELF, 0, 0, 0, 0, 0), 0);
    want("waiter bit is not a handle bit", svc(0x16, fresh | WAITERS_BIT, 0, 0, 0, 0, 0), 0);
    want("the replacement is still open", svc(0x18, 0, (uintptr_t)&fresh, 1, 0, 0, 0), R_TIMEOUT);
    want("close new read end", svc(0x16, fresh, 0, 0, 0, 0, 0), 0);
    want("close new write end", svc(0x16, write_end, 0, 0, 0, 0, 0), 0);

    // Exercise all generations. Even on the last reuse the mutex bit stays
    // free and a saved copy of the very first number cannot alias the slot.
    for (unsigned i = 0; i < 32768; i++) {
        uint32_t h = hle_new_event(NULL);
        assert(h && h != old && !(h >> 30));
        assert(!svc(0x16, h, 0, 0, 0, 0, 0));
    }
}
static void dump_caller(void) {
    thr_t *self = cur(), retired = {.mport = self->mport, .exited = 1, .handle = self->handle + 1};
    int fds[2], err = dup(2);
    assert(err >= 0 && !pipe(fds) && dup2(fds[1], 2) == 2);
    close(fds[1]);
    thr_bt(&retired);
    thr_bt(self);
    fflush(stderr);
    assert(dup2(err, 2) == 2);
    close(err);
    char actual[128], expected[128];
    int n = snprintf(expected, sizeof expected, "[dm] thread dump on guest handle %#x\n", self->handle);
    assert(read(fds[0], actual, sizeof actual) == n && !memcmp(actual, expected, n));
    close(fds[0]);
}

static void masks(uint32_t h, int ideal, uint64_t mask) { want("GetThreadCoreMask", svc(0x0E, 0, 0, h, 0, 0, 0), 0); want("ideal core", (uint32_t)R[1], (uint32_t)ideal); want("core mask", R[2], mask); }
// A Switch 2 game's file names cores 0 to 5: every one of them takes a thread and is told back, and the next one is refused (Red Dead Redemption turned forever on its search for one)
static int six_cores(void) {
    ounce = 1;
    setenv("DM_NPDM_CORES", "0x3f", 1); setenv("DM_NPDM_PRIO", "0xffffffff0000000", 1); setenv("DM_NPDM_MAIN", "44,3", 1);
    plat_slots_init(); guest_thread_init(); svc_thread_main_init(); masks(SELF, 3, 8); want("the main thread's core", svc(0x10, 0, 0, 0, 0, 0, 0), 3);
    tick_rate(3, 31250000);
    for (int c = 0; c < 6; c++) { want("a thread on each core of six", make(44, c), 0); uint32_t h = (uint32_t)R[1]; masks(h, c, 1u << c); want("a mask of all six", svc(0x0F, h, (uint32_t)c, 0x3F, 0, 0, 0), 0); masks(h, c, 0x3F); }
    want("the seventh core", make(44, 6), 0xE201); return g_fails != 0;
}
// An unknown arbiter operation must leave the address alone.
static void address_types(void) {
    uint32_t word = 7;
    uint64_t a = (uint64_t)&word;
    want("unknown address wait", svc(0x34, a, 4, 8, 0, 0, 0), 0xF001);
    want("negative address wait", svc(0x34, a, UINT32_MAX, 6, 0, 0, 0), 0xF001);
    want("unknown address signal", svc(0x35, a, 3, 7, 0, 0, 0), 0xF001);
    want("a refused signal leaves the word", word, 7);
    want("negative address signal", svc(0x35, a, UINT32_MAX, 1, 0, 0, 0), 0xF001);
    word = 7;
    want("decrement and poll", svc(0x34, a, 1, 8, 0, 0, 0), 0xEA01);
    want("decremented word", word, 6);
    want("increment if equal", svc(0x35, a, 1, 6, 1, 0, 0), 0);
    want("incremented word", word, 7);
}

int main(void) {
    alarm(30);
    pid_t six = fork(); int st = -1; if (!six) { int f = six_cores(); fflush(stdout); _exit(f); }
    want("a process with six cores", waitpid(six, &st, 0) == six && WIFEXITED(st) && !WEXITSTATUS(st), 1);
    setenv("DM_NPDM_CORES", "0x7", 1); setenv("DM_NPDM_PRIO", "0xffffffff0000000", 1); setenv("DM_NPDM_MAIN", "45,1", 1);
    plat_slots_init(); guest_thread_init(); svc_thread_main_init();
    tick_rate(1, 19200000);
    address_types();
    dump_caller();

    closed_handles();
    // The main thread is where the file puts it
    want("main thread's priority", (svc(0x0C, 0, SELF, 0, 0, 0, 0), R[1]), 45); masks(SELF, 1, 2);
    want("its core number", svc(0x10, 0, 0, 0, 0, 0, 0), 1);

    // CreateThread
    want("core outside the file's", make(44, 3), 0xE201); want("core -1", make(44, -1), 0xE201); want("core 99", make(44, 99), 0xE201);
    want("priority above the file's", make(27, 0), 0xE001); want("priority below", make(60, 0), 0xE001); want("priority 64", make(64, 0), 0xE001); want("priority -1", make(-1, 0), 0xE001);
    want("a bad core comes before a bad priority", make(99, 9), 0xE201);
    dm_thread_host_spawn(1); want("a thread of the host's", make(20, 0), 0); dm_thread_host_spawn(0);
    want("core -2", make(59, -2), 0); uint32_t h = (uint32_t)R[1]; masks(h, 1, 2);

    // SetThreadPriority
    want("priority 60", svc(0x0D, h, 60, 0, 0, 0, 0), 0xE001); want("a bad handle comes first", svc(0x0D, 0, 60, 0, 0, 0, 0), 0xE401);
    want("a refused priority changes nothing", (svc(0x0C, 0, h, 0, 0, 0, 0), R[1]), 59);
    want("priority 28", svc(0x0D, h, 28, 0, 0, 0, 0), 0);

    // SetThreadCoreMask(handle, ideal core, mask)
    want("a mask outside the file's cores", svc(0x0F, h, 0, 0xF, 0, 0, 0), 0xE201); want("an empty mask", svc(0x0F, h, 0, 0, 0, 0, 0), 0xE801);
    want("an ideal core outside the mask", svc(0x0F, h, 0, 6, 0, 0, 0), 0xE801); want("ideal core -4", svc(0x0F, h, (uint32_t)-4, 6, 0, 0, 0), 0xE201);
    want("-3 with the kept core outside the mask", svc(0x0F, h, (uint32_t)-3, 5, 0, 0, 0), 0xE801); masks(h, 1, 2);
    want("-3 with it inside", svc(0x0F, h, (uint32_t)-3, 6, 0, 0, 0), 0); masks(h, 1, 6);
    want("-1, no ideal core", svc(0x0F, h, (uint32_t)-1, 5, 0, 0, 0), 0); masks(h, -1, 5);
    want("-3 without an ideal core", svc(0x0F, h, (uint32_t)-3, 5, 0, 0, 0), 0xE801);
    want("-2, the process's core", svc(0x0F, h, (uint32_t)-2, 0, 0, 0, 0), 0); masks(h, 1, 2);
    want("a bad handle", svc(0x0F, 0, 0, 1, 0, 0, 0), 0xE401);

    // SetThreadActivity, GetThreadContext3, StartThread
    static uint64_t ctx[100];
    want("pausing a thread not started", svc(0x32, h, 1, 0, 0, 0, 0), 0xFA01); want("start", svc(0x09, h, 0, 0, 0, 0, 0), 0); want("start again", svc(0x09, h, 0, 0, 0, 0, 0), 0xFA01);
    want("resuming one that runs", svc(0x32, h, 0, 0, 0, 0, 0), 0xFA01); want("the context of one that runs", svc(0x33, (uint64_t)ctx, h, 0, 0, 0, 0), 0xFA01);
    want("pause", svc(0x32, h, 1, 0, 0, 0, 0), 0); want("pause twice", svc(0x32, h, 1, 0, 0, 0, 0), 0xFA01); want("resume", svc(0x32, h, 0, 0, 0, 0, 0), 0);
    want("pausing oneself", svc(0x32, SELF, 1, 0, 0, 0, 0), 0xF401); want("one's own context", svc(0x33, (uint64_t)ctx, SELF, 0, 0, 0, 0), 0xF401); want("activity 2", svc(0x32, h, 2, 0, 0, 0, 0), 0xF001);

    // GetInfo(ThreadTickCount)
    { volatile double x = 1; uint64_t t0 = now_ns(); while (now_ns() - t0 < 30000000) x *= 1.0000001;
      uint32_t res = 0; int64_t all = dm_thread_ticks(SELF, UINT64_MAX, &res); want("ticks: 30 ms of work are counted", all > 192000 && all < 19200000ll * 30 && !res, 1);
      want("on its core", dm_thread_ticks(SELF, 1, &res) >= all && !res, 1); want("on another", (uint64_t)dm_thread_ticks(SELF, 0, &res), 0); want("no error", res, 0);
      want("move to core 2", svc(0x0F, SELF, 2, 4, 0, 0, 0), 0);
      int64_t first = dm_thread_ticks(SELF, 1, &res);
      want("the work on core 1 stayed there", first >= all && !res, 1);
      t0 = now_ns(); while (now_ns() - t0 < 10000000) x *= 1.0000001;
      want("core 1 stopped counting", dm_thread_ticks(SELF, 1, &res), first);
      want("move back to core 1", svc(0x0F, SELF, 1, 2, 0, 0, 0), 0);
      int64_t second = dm_thread_ticks(SELF, 2, &res);
      want("the work on core 2 stayed there", second > 0 && !res, 1);
      int64_t before = dm_thread_ticks(SELF, UINT64_MAX, &res), sum = dm_thread_ticks(SELF, 1, &res) + second;
      want("the per-core counts add up", before <= sum && sum <= dm_thread_ticks(SELF, UINT64_MAX, &res), 1);
      dm_thread_ticks(SELF, 8, &res); want("core 8", res, 0xE801); res = 0; dm_thread_ticks(0, UINT64_MAX, &res); want("no thread", res, 0xE401); }

    // WaitSynchronization(→index; handles, count, timeout)
    svc(0x45, 0, 0, 0, 0, 0, 0); uint32_t w1 = (uint32_t)R[1], r1 = (uint32_t)R[2]; svc(0x45, 0, 0, 0, 0, 0, 0); uint32_t r2 = (uint32_t)R[2];
    uint32_t hs[65]; for (int i = 0; i < 65; i++) hs[i] = r2;
    want("count -1", svc(0x18, 0, (uint64_t)hs, (uint32_t)-1, 0, 0, 0), 0xEE01); want("count 65", svc(0x18, 0, (uint64_t)hs, 65, 0, 0, 0), 0xEE01);
    want("64 objects", svc(0x18, 0, (uint64_t)hs, 64, 0, 0, 0), 0xEA01); want("no object, 1 ms", svc(0x18, 0, 0, 0, 1000000, 0, 0), 0xEA01);
    svc(0x11, w1, 0, 0, 0, 0, 0);
    hs[0] = r1; hs[1] = 0x1000 + MAX_H - 1; want("a bad handle behind a signalled one", svc(0x18, 0, (uint64_t)hs, 2, 0, 0, 0), 0xE401);
    hs[0] = r2; hs[1] = r1; hs[2] = r1; want("the first signalled one", svc(0x18, 0, (uint64_t)hs, 3, 0, 0, 0), 0); want("its index", R[1], 1);
    want("cancel before a wait", svc(0x19, SELF, 0, 0, 0, 0, 0), 0);
    want("a signalled object wins", svc(0x18, 0, (uint64_t)hs, 2, FOREVER, 0, 0), 0); want("then a timeout of 0", svc(0x18, 0, (uint64_t)hs, 1, 0, 0, 0), 0xEA01);
    want("then the cancel", svc(0x18, 0, (uint64_t)hs, 1, FOREVER, 0, 0), 0xEC01); want("which is used up", svc(0x18, 0, (uint64_t)hs, 1, 1000000, 0, 0), 0xEA01);

    atomic_store(&g_stop, 1); hs[0] = h; want("a thread that ends is signalled", svc(0x18, 0, (uint64_t)hs, 1, 5000000000, 0, 0), 0);
    want("pausing one that ended", svc(0x32, h, 1, 0, 0, 0, 0), 0xFA01);
    printf("thread answers: %d of %d as on a console\n", g_checks - g_fails, g_checks);
    fflush(stdout); _exit(g_fails != 0);
}
