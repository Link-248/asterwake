// A swap holds the tracker over its own pages only (nvn_dirty_hold, DM_DIRTY_HOLD_RANGE; docs/reference/memory.md "A new texture waited for unrelated memory being moved").
// While this thread holds part of pool A: protecting pool B, registering a pool and retiring one elsewhere finish; protecting the held pages waits and lands after the
// unhold; a pool retired while a protection of it waits ends untracked and writable. With the switch at 0 (run again as a child) the unrelated protection waits, as it did.
#include "gpu/nvn_dirty.c"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>

module_t *g_mod;
int g_nmod;
module_t *module_of(const void *p) { (void)p; return NULL; }

enum { PAGES = 8 };
typedef struct { void (*fn)(void *); void *arg; _Atomic int done; pthread_t th; } job_t;
static size_t pg;
static int bad;
static void *job_main(void *a) { job_t *j = a; j->fn(j->arg); atomic_store(&j->done, 1); return NULL; }
static void job_start(job_t *j) { atomic_store(&j->done, 0); if (pthread_create(&j->th, NULL, job_main, j)) exit(2); }
static int job_done_in(job_t *j, int ms) { for (int i = 0; i < ms && !atomic_load(&j->done); i++) usleep(1000); return atomic_load(&j->done); }
static void protect1(void *p) { nvn_dirty_protect(p, pg); }
static void add(void *p) { nvn_dirty_add_range(p, PAGES * pg); }
static void retire(void *p) { nvn_dirty_remove_range(p); }
static void check(int ok, const char *what) { printf("%s: %s\n", ok ? "ok" : "FAIL", what); bad += !ok; }
static uint8_t *pool(void) { uint8_t *p = mmap(NULL, PAGES * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); if (p == MAP_FAILED) exit(2); return p; }
static int writable(void *p) { int fd = open("/dev/zero", O_RDONLY); ssize_t n = read(fd, p, 1); close(fd); return n == 1; }   // (a system call: no fault, so the tracker does not release the page)

int main(int argc, char **argv) {
    pg = (size_t)getpagesize();
    int old = argc > 1;
    if (old) setenv("DM_DIRTY_HOLD_RANGE", "0", 1); else unsetenv("DM_DIRTY_HOLD_RANGE");
    uint8_t *a = pool(), *b = pool(), *c = pool(), *d = pool();
    add(a); add(b); add(d);
    nvn_dirty_protect(a + 2 * pg, pg);
    uint64_t stamp = nvn_dirty_now();
    nvn_dirty_hold(a + 2 * pg, 2 * pg);
    check(writable(a + 2 * pg) && nvn_dirty_since(a + 2 * pg, pg, stamp - 1), "the hold released and stamped the protected page");
    job_t other = { protect1, b }, held = { protect1, a + 3 * pg };
    job_start(&other);
    if (old) {
        check(!job_done_in(&other, 100), "DM_DIRTY_HOLD_RANGE=0: another pool's protection waits");
        nvn_dirty_unhold(); pthread_join(other.th, NULL);
        check(!writable(b), "and lands after the unhold");
        return bad != 0;
    }
    check(job_done_in(&other, 5000) && !writable(b), "another pool's protection finishes during the hold");
    if (!atomic_load(&other.done)) return 1;
    pthread_join(other.th, NULL);
    job_t reg = { add, c }, gone = { retire, d }; job_start(&reg); job_start(&gone);
    check(job_done_in(&reg, 5000) && job_done_in(&gone, 5000), "a registration and a retirement elsewhere finish during the hold");
    uint64_t w0 = nvn_dirty_protect_wait_ns();
    job_start(&held);
    check(!job_done_in(&held, 100) && writable(a + 3 * pg), "a held page's protection waits");
    nvn_dirty_unhold(); pthread_join(held.th, NULL);
    check(!writable(a + 3 * pg), "and lands after the unhold");
    check(nvn_dirty_protect_wait_ns() - w0 > 50000000ull, "its wait is counted");
    nvn_dirty_hold(a, PAGES * pg);
    job_start(&held); job_t ra = { retire, a }; job_start(&ra);
    check(!job_done_in(&held, 50) && !job_done_in(&ra, 50), "a held pool's protection and retirement wait");
    nvn_dirty_unhold(); pthread_join(held.th, NULL); pthread_join(ra.th, NULL);
    check(!nvn_dirty_tracked(a, pg) && writable(a + 3 * pg), "then the pool is untracked and writable");
    pthread_join(reg.th, NULL); pthread_join(gone.th, NULL);
    pid_t pid = fork(); if (!pid) { execl(argv[0], argv[0], "old", (char *)NULL); _exit(127); }
    int st = 0; if (waitpid(pid, &st, 0) != pid || st) bad++;
    return bad != 0;
}
