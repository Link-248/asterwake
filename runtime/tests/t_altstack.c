// A thread that faults after the game's main function returned does not end the process (crash_main_returned), one that faults before does.
// Unit test (crash.c alternate stack is freed with the thread): start 2000 short-lived threads each calling crash_thread_init, and expect the heap not to grow with the thread count (2 calls per thread, 64 KiB each; before the fix a 250 MiB leak was measured)
#include <pthread.h>
#include <stdio.h>
#include <malloc/malloc.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
void crash_thread_init(void);
void crash_install(void);
void crash_main_returned(void);
static void *body(void *a) { crash_thread_init(); crash_thread_init(); return a; }
#if defined(__has_feature) && __has_feature(address_sanitizer)
#include <sanitizer/allocator_interface.h>
// ASan's malloc zone statistics do not go down on free (make asan): its allocator counts the live bytes instead
static size_t inuse(void) { return __sanitizer_get_current_allocated_bytes(); }
#else
static size_t inuse(void) { malloc_statistics_t st; malloc_zone_statistics(NULL, &st); return st.size_in_use; }
#endif
static void *late_fault(void *a) { crash_thread_init(); *(volatile int *)(uintptr_t)8 = 1; return a; }
// A child process whose second thread faults: its exit status, 0 when the main thread got to its own end 0.3 s later (nxlaunch.c host_thread)
static int fault_status(int returned) {
    fflush(NULL); pid_t p = fork();
    if (!p) { fclose(stderr); crash_install(); if (returned) crash_main_returned(); pthread_t t; pthread_create(&t, 0, late_fault, 0); usleep(returned ? 300000 : 20000000); _exit(0); }
    int st = 0; waitpid(p, &st, 0); return st;
}
int main(void) {
    int before = fault_status(0), after = fault_status(1);
    printf("a thread's fault before the game's end: status %#x (expected not 0), after it: %#x (expected 0) %s\n", before, after, before && !after ? "✓" : "✗");
    if (!before || after) return 1;
    size_t held = inuse();
    for (int i = 0; i < 2000; i++) { pthread_t t; pthread_create(&t, 0, body, 0); pthread_join(t, 0); }
    double grew = (inuse() - (double)held) / 1048576.0;
    printf("heap growth after 2000 short-lived threads %.2f MiB (expected < 1; measured 250 before the fix) %s\n", grew, grew < 1 ? "✓" : "✗");
    return !(grew < 1);
}
