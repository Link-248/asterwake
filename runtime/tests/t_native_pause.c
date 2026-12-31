// Pause a guest inside a blocking service call. Only the thread asking for
// the pause can supply the message, add to the counter or drain it.
#include "guest/hle.h"
#include "guest/hle_thread.c"
#include <assert.h>

void front_touch_mode(int in_hand) { (void)in_hand; }
unsigned dm_touch_hand_reads(void) { return 0; }
void dm_audio_suspend(int on) { (void)on; }
void guest_clock_freeze_for(int reason, int on) { (void)reason; (void)on; }
void dm_gfx_suspend(int on) { (void)on; }
int dm_guest_as_contains(uintptr_t a) { (void)a; return 0; }
static void *hook(const char *name) {
    unsigned long n;
    const hle_force_ent *e = plat_table("swforce", &n);
    for (size_t i = 0; i < n / sizeof *e; i++) if (!strcmp(name, e[i].name)) return e[i].fn;
    abort();
}

// Put a root only in x20, and record the guest's exact sp and return PC.
// Enter through the real registered function, with up to two arguments.
static uint64_t site[2], value;
static _Atomic int returned;
static int fd;
static void *pop;
static int (*read_fd)(int, uint64_t *), (*write_fd)(int, uint64_t);
int guest_call_wait(void *, int, uintptr_t, uint64_t *);
__asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(guest_call_wait) "\n"
        PLAT_ASM_SYM(guest_call_wait) ":\n"
        "stp x29, x30, [sp, #-48]!\nmov x29, sp\nstp x19, x20, [sp, #16]\nstr d8, [sp, #32]\n"
        "mov x16, x0\nmov x0, x1\nmov x1, x2\nmov x20, #0x1234\nfmov d8, #1.0\n"
        "mov x19, sp\nstr x19, [x3]\nadr x19, 1f\nstr x19, [x3, #8]\nblr x16\n"
        "1: ldr d8, [sp, #32]\nldp x19, x20, [sp, #16]\nldp x29, x30, [sp], #48\nret\n");

enum { POP, READ, WRITE };
void dm_thread_enter(uint64_t entry, uint64_t op, uint64_t sp) {
    (void)entry; (void)sp;
    dm_slot_set(18, (void *)0x4321);
    void *fn = op == POP ? pop : op == READ ? (void *)read_fd : (void *)write_fd;
    int result = guest_call_wait(fn, fd, op == READ ? (uintptr_t)&value : 1, site);
    atomic_store(&returned, 1);
    assert(result == (op == POP ? 15 : 0));
    uint64_t r[31] = {0}; svc_thread(0x0a, r);
    abort();
}
static void context(uint32_t h) {
    hz_ctx_t c;
    uint64_t r[31] = {(uintptr_t)&c, h};
    assert(svc_thread(0x33, r) && !r[0]);
    assert(c.sp && c.sp == site[0] && c.fp == c.sp && c.lr == site[1] && c.pc == site[1]);
    assert(c.r[18] == 0x4321 && c.r[20] == 0x1234 && (uint64_t)c.v[8] == 0x3ff0000000000000ull);
}
static void wait_state(thr_t *t, int blocked) {
    for (;;) {
        pthread_mutex_lock(&G);
        int ok = t->native_wait == blocked;
        pthread_mutex_unlock(&G);
        assert(!atomic_load(&returned));
        if (ok) return;
        sched_yield();
    }
}
static void run(int op) {
    alarm(5);
    atomic_store(&returned, 0);
    int (*create)(uint64_t, int) = hook("_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE");
    int (*close_fd)(int) = hook("_ZN2nn6socket5CloseEi");
    if (op != POP) fd = create(op == READ ? 0 : UINT64_MAX - 1, 0);
    uint64_t r[31] = {0, 0, op, 0, 44, 0};
    assert(svc_thread(0x08, r) && !r[0]);
    uint32_t h = r[1];
    pthread_mutex_lock(&G); thr_t *t = h_get(h, O_THREAD); pthread_mutex_unlock(&G);
    r[0] = h; assert(svc_thread(0x09, r) && !r[0]);
    wait_state(t, 1);
    fprintf(stderr, "pausing a blocked %s\n", op == POP ? "notification pop" : op == READ ? "eventfd read" : "eventfd write");
    r[0] = h; r[1] = 1; assert(svc_thread(0x32, r) && !r[0]);
    context(h);
    if (op == POP) dm_focus_set(2);
    else if (op == READ) assert(!write_fd(fd, 7));
    else assert(!read_fd(fd, &value) && value == UINT64_MAX - 1);
    wait_state(t, 0);
    // Service locks must be usable while the guest is paused after its wake.
    if (op == POP) dm_focus_set(1);
    else { int other = create(0, 0); assert(other >= 0 && !close_fd(other)); }
    context(h);
    assert(!atomic_load(&returned));
    r[0] = h; r[1] = 0; assert(svc_thread(0x32, r) && !r[0]);
    r[1] = (uintptr_t)&h; r[2] = 1; r[3] = UINT64_MAX;
    assert(svc_thread(0x18, r) && !r[0] && atomic_load(&returned));
    if (op == READ) assert(value == 7);
    if (op == WRITE) assert(!read_fd(fd, &value) && value == 1);
    if (op != POP) assert(!close_fd(fd));
    r[0] = h; assert(svc_thread(0x16, r) && !r[0]);
    alarm(0);
}
int main(int argc, char **argv) {
    unsetenv("DM_OE_SCRIPT");
    unsetenv("DM_NET_NATIVE_WAIT");
    pthread_key_create(&g_key18, NULL);
    svc_thread_main_init();
    pop = hook("_ZN2nn2oe22PopNotificationMessageEv");
    read_fd = hook("_ZN2nn6socket11EventFdReadEiPm");
    write_fd = hook("_ZN2nn6socket12EventFdWriteEim");
    if (argc == 2) run(atoi(argv[1]));
    else { run(POP); run(READ); run(WRITE); }
    puts("native pause: saved guest registers and return only after resume passed");
}
