// The kernel calls a 32-bit game's SDK makes, in its register layout (SwitchBrew, SVC, the 32-bit columns): memory, threads, locks, condition variables, events, pausing.
// threads() gives the bits of the failed checks
typedef unsigned long long u64;
typedef long long s64;
typedef unsigned u32;
u32 read_tls(void);

typedef struct { u32 r0, r1, r2, r3; } regs;
#define SVC(n, a0, a1, a2, a3, a4) ({ \
    register u32 r0 __asm__("r0") = (u32)(a0); register u32 r1 __asm__("r1") = (u32)(a1); register u32 r2 __asm__("r2") = (u32)(a2); \
    register u32 r3 __asm__("r3") = (u32)(a3); register u32 r4 __asm__("r4") = (u32)(a4); \
    __asm__ volatile("svc " #n : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4) :: "memory", "cc"); (regs){r0, r1, r2, r3}; })
#define FOREVER 0xFFFFFFFFu, 0xFFFFFFFFu
#define TIMED_OUT 0xEA01u
#define WAITERS 0x40000000u
#define WORKERS 4
#define ROUNDS 20000

static u32 heap;
// Query the audio manager through the current thread's message buffer.
u32 audio_request(u32 handle) {
    volatile u32 *m = (u32 *)read_tls();
    static const u32 query[] = {4, 19, 0, 0, 0x49434653, 0, 1, 0, 48000, 240, 4, 2, 2, 1, 1, 0, 0, 0, 0, 0, 0x32564552};
    for (unsigned i = 0; i < sizeof query / sizeof *query; i++) m[i] = query[i];
    u32 rc = SVC(0x21, handle, 0, 0, 0, 0).r0;
    if (rc) return rc;
    return m[4] == 0x4f434653 && !m[6] && m[8] == 0x12000 && !m[9] ? 0 : 1;
}
static u32 self(void) { return *(u32 *)(read_tls() + 0x110); }
static regs create(void (*f)(u32), u32 arg, u32 slot) { return SVC(0x08, 44, f, arg, heap + 0x10000 * (slot + 1), slot % 3); }
static void leave(void) { SVC(0x0A, 0, 0, 0, 0, 0); }
static u32 wait_one(u32 handle, u32 lo, u32 hi) { return SVC(0x18, lo, &handle, 1, hi, 0).r0; }

typedef struct { u32 tag, key; } lock_t;   // nn::os's InternalCriticalSection and InternalConditionVariable
static void lock(u32 *tag, u32 me) {
    for (;;) {
        u32 old = 0;
        if (__atomic_compare_exchange_n(tag, &old, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        if (!(old & WAITERS) && !__atomic_compare_exchange_n(tag, &old, old | WAITERS, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) continue;
        SVC(0x1A, old & ~WAITERS, tag, me, 0, 0);
        if ((__atomic_load_n(tag, __ATOMIC_ACQUIRE) & ~WAITERS) == me) return;
    }
}
static void unlock(u32 *tag, u32 me) {
    u32 old = me;
    if (!__atomic_compare_exchange_n(tag, &old, 0, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) SVC(0x1B, tag, 0, 0, 0, 0);
}
static lock_t g_lock;
static u32 g_plain, g_atomic, g_turn, g_bad;
static u64 g_wide;
static void worker(u32 id) {
    u32 me = self();
    for (int i = 0; i < ROUNDS; i++) {
        lock(&g_lock.tag, me); g_plain++; unlock(&g_lock.tag, me);
        __atomic_fetch_add(&g_atomic, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_wide, 0x100000001ull, __ATOMIC_RELAXED);
    }
    for (int i = 0; i < 200; i++) {   // the workers take turns
        lock(&g_lock.tag, me);
        while (g_turn % WORKERS != id) if (SVC(0x1C, &g_lock.tag, &g_lock.key, me, 0xFFFFFFFF, 0xFFFFFFFF).r0) g_bad++;
        g_turn++;
        if (g_lock.key) SVC(0x1D, &g_lock.key, -1, 0, 0, 0);
        unlock(&g_lock.tag, me);
    }
    leave();
}
static volatile u32 g_spins, g_stop;
static void spinner(u32 arg) { (void)arg; while (!g_stop) g_spins++; leave(); }
static u32 fpscr(void) { u32 v; __asm__ volatile("vmrs %0, fpscr" : "=r"(v)); return v; }
static void set_fpscr(u32 v) { __asm__ volatile("vmsr fpscr, %0" :: "r"(v)); }
static volatile u32 g_child_fpscr;
static void modes(u32 arg) { (void)arg; g_child_fpscr = fpscr(); leave(); }
static void nothing(u32 arg) { __atomic_fetch_add((u32 *)arg, 1, __ATOMIC_RELAXED); leave(); }

typedef struct { u64 base, size; u32 state, attr, perm, ipc, device, pad; } memory;
static memory query(u32 a) { memory m; SVC(0x06, &m, 0, a, 0, 0); return m; }
static u64 info(u32 id) { regs r = SVC(0x29, 0, id, 0xFFFF8001, 0, 0); return r.r1 | (u64)r.r2 << 32; }

// A direct HID client follows the moved resource and copied shared memory
// handles through the TLR, even after it closes the original sessions.
u32 hid_request(u32 h, u32 addr) {
    volatile u32 *m = (u32 *)read_tls();
    static const u32 create[] = {4, 1u << 31 | 9, 1, 0, 0, 0, 0, 0, 0x49434653, 0, 0, 0, 1, 0};
    for (unsigned i = 0; i < sizeof create / sizeof *create; i++) m[i] = create[i];
    if (SVC(0x21, h, 0, 0, 0, 0).r0 || m[6] || m[2] != 32) return 1;
    u32 child = m[3];
    if (SVC(0x16, h, 0, 0, 0, 0).r0) return 2;
    m[0] = 4; m[1] = 8; m[4] = 0x49434653; m[5] = m[6] = m[7] = 0;
    if (SVC(0x21, child, 0, 0, 0, 0).r0 || m[6] || m[2] != 2) return 3;
    u32 shared = m[3];
    if (SVC(0x16, child, 0, 0, 0, 0).r0) return 4;
    if (SVC(0x13, shared, addr, 0x40000, 1, 0).r0) return 5;
    memory page = query(addr);
    if (page.base != addr || page.size != 0x40000 || page.state != 6 || page.perm != 1) return 6;
    if (*(volatile u32 *)addr || *(volatile u32 *)(addr + 0x3fffc)) return 7;
    if (SVC(0x14, shared, addr, 0x40000, 0, 0).r0 || query(addr).state) return 8;
    return SVC(0x16, shared, 0, 0, 0, 0).r0;
}

u32 hid_loan(u32 h) {
    volatile u32 *m = (u32 *)read_tls();
    volatile u32 *ring = (u32 *)(heap + 0x100000);
    ring[0] = ring[0xfff] = 0x55;
    regs r = SVC(0x15, 0, ring, 0x4000, 1, 0);
    if (r.r0) return r.r0;
    static const u32 init[] = {4, 1u << 31 | 10, 3, 0, 0, 0, 0, 0, 0x49434653, 0, 0xc26, 0, 1, 0, 0x4000, 0};
    for (unsigned i = 0; i < sizeof init / sizeof *init; i++) m[i] = init[i];
    m[5] = r.r1;
    if (SVC(0x21, h, 0, 0, 0, 0).r0 || m[4] != 0x4f434653 || m[6]) return 1;
    if (ring[0] || ring[0xfff] || query((u32)ring).perm != 1) return 2;
    if (SVC(0x16, r.r1, 0, 0, 0, 0).r0 || query((u32)ring).perm != 3) return 3;
    return 0;
}

u32 threads(void) {
    u32 bad = 0, here;
#define CHECK(bit, ok) do { if (!(ok)) bad |= 1u << (bit); } while (0)
    regs r = SVC(0x01, 0, 0x2000000, 0, 0, 0); heap = r.r1;
    CHECK(0, !r.r0 && heap == info(4) && heap >= 0x10000000);
    for (u32 i = 0; i < 0x2000000; i += 0x100000) *(u32 *)(heap + i) = i;
    memory m = query((u32)&here);
    CHECK(1, m.state == 0xB && m.perm == 3 && (u32)&here >= m.base && (u32)&here < m.base + m.size);
    m = query((u32)threads & ~1u); CHECK(2, m.state == 3 && m.perm == 5 && m.base == 0x400000);
    m = query(heap + 0x1000); CHECK(3, m.state == 5 && m.base == heap && m.size == 0x2000000);
    r = SVC(0x15, 0, heap + 0x1000, 0x3000, 1, 0);
    m = query(heap + 0x1000);
    CHECK(16, !r.r0 && r.r1 && r.r1 != heap + 0x1000 && m.attr == 1 && m.perm == 1 && m.size == 0x3000);
    CHECK(17, !SVC(0x16, r.r1, 0, 0, 0, 0).r0 && query(heap + 0x1000).size == 0x2000000);
    u64 at = 0; int n = 0;   // over the whole address space, as the SDK does when it looks for a free place: without a gap, to its end
    for (; at < 0x100000000ull && n < 64; n++) { m = query((u32)at); if (m.base > at || m.base + m.size <= at) break; at = m.base + m.size; }
    CHECK(4, at == 0x100000000ull && info(36) == at);

    u32 h[WORKERS], ok = 1;
    for (u32 i = 0; i < WORKERS; i++) { r = create(worker, i, i); h[i] = r.r1; ok &= !r.r0 && !SVC(0x09, r.r1, 0, 0, 0, 0).r0; }
    for (u32 i = 0; i < WORKERS; i++) { ok &= !wait_one(h[i], FOREVER); ok &= !SVC(0x16, h[i], 0, 0, 0, 0).r0; }
    CHECK(5, ok);
    CHECK(6, g_plain == WORKERS * ROUNDS); CHECK(7, g_atomic == WORKERS * ROUNDS);
    CHECK(8, g_wide == (u64)WORKERS * ROUNDS * 0x100000001ull); CHECK(9, g_turn == WORKERS * 200 && !g_bad && !g_lock.tag);

    r = SVC(0x45, 0, 0, 0, 0, 0); u32 we = r.r1, re = r.r2;
    CHECK(10, !r.r0 && wait_one(re, 1000000, 0) == TIMED_OUT && !SVC(0x11, we, 0, 0, 0, 0).r0 && !wait_one(re, FOREVER) && !SVC(0x17, re, 0, 0, 0, 0).r0 && wait_one(re, 0, 0) == TIMED_OUT);

    r = create(spinner, 0, 0); u32 s = r.r1; SVC(0x09, s, 0, 0, 0, 0);
    while (!g_spins) SVC(0x0B, 100000, 0, 0, 0, 0);
    static u64 ctx[100];
    ok = !SVC(0x32, s, 1, 0, 0, 0).r0; u32 before = g_spins; SVC(0x0B, 3000000, 0, 0, 0, 0); ok &= g_spins == before;
    ok &= !SVC(0x33, ctx, s, 0, 0, 0).r0 && ctx[13] > heap && ctx[13] <= heap + 0x10000;
    ok &= !SVC(0x32, s, 0, 0, 0, 0).r0; for (int i = 0; i < 1000 && g_spins == before; i++) SVC(0x0B, 1000000, 0, 0, 0, 0);
    CHECK(11, ok && g_spins != before); g_stop = 1; CHECK(12, !wait_one(s, FOREVER) && !SVC(0x16, s, 0, 0, 0, 0).r0);

    u32 was = fpscr(); volatile float two = 2, three = 3, near = two / three;
    set_fpscr((was & ~0xF00000u) | 0xC00000);   // towards zero
    volatile float cut = two / three; int whole; __asm__ volatile("vcvtr.s32.f32 s0, %1\n\tvmov %0, s0" : "=r"(whole) : "t"(2.75f) : "s0");
    ok = (fpscr() & 0x7C00000) == ((was & 0x7C00000) | 0xC00000);
    r = create(modes, 0, 0); SVC(0x09, r.r1, 0, 0, 0, 0); wait_one(r.r1, FOREVER); SVC(0x16, r.r1, 0, 0, 0, 0);
    set_fpscr(was);
    CHECK(13, ok && cut < near && whole == 2 && (g_child_fpscr & 0xC00000) == 0xC00000);

    static u32 g_ran; ok = 1;   // more threads, one after the other, than there are thread-local regions
    for (int i = 0; i < 5000 && ok; i++) { r = create(nothing, (u32)&g_ran, 0); ok = !r.r0; SVC(0x09, r.r1, 0, 0, 0, 0); wait_one(r.r1, FOREVER); SVC(0x16, r.r1, 0, 0, 0, 0); }
    CHECK(14, ok && g_ran == 5000);
    r = SVC(0x24, 0, 0xFFFF8001, 0x55, 0, 0); CHECK(15, !r.r0 && r.r1 == 0x51 && !r.r2);   // the process's own number
    return bad;
}

// As much of an SDK as the host asks for when it makes a thread or an event itself (hle_guestthread.c, hle_thread.c), with the names a 32-bit SDK gives these
static u32 g_used;
void *malloc(u32 n) { u32 at = heap + 0x1000000 + g_used; g_used += (n + 15) & ~15u; return (void *)at; }
void free(void *p) { (void)p; }
typedef struct { void (*f)(void *); void *arg; u32 handle; } thread_type;
static void run_thread(u32 at) { thread_type *t = (thread_type *)at; t->f(t->arg); leave(); }
u32 _ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_ji(thread_type *t, void (*f)(void *), void *arg, char *stack, u32 size, int prio) {
    t->f = f; t->arg = arg; regs r = SVC(0x08, 28 + prio, run_thread, t, stack + size, 0); t->handle = r.r1; return r.r0;
}
void _ZN2nn2os11StartThreadEPNS0_10ThreadTypeE(thread_type *t) { SVC(0x09, t->handle, 0, 0, 0, 0); }
void _ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE(thread_type *t) { wait_one(t->handle, FOREVER); }
void _ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE(thread_type *t) { SVC(0x16, t->handle, 0, 0, 0, 0); t->handle = 0; }
u32 _ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb(u32 *ev, int clear, int between) { (void)clear; (void)between; regs r = SVC(0x45, 0, 0, 0, 0, 0); ev[0] = r.r1; ev[1] = r.r2; return r.r0; }
u32 _ZN2nn2os30GetWritableHandleOfSystemEventEPKNS0_15SystemEventTypeE(const u32 *ev) { return ev[0]; }
u32 event_is_set(const u32 *ev) { return !wait_one(ev[1], 0, 0); }
// A game's look at the text typed on the software keyboard (nn::swkbd TextCheckCallback): refuses "ab" with a message
u32 check_text(char *message, u32 *length, u32 *string) {
    const char *text = (const char *)string[0]; int bad = string[1] == 2 && text[0] == 'a' && text[1] == 'b';
    if (bad) { message[0] = 'n'; message[1] = 'o'; *length = 2; }
    return bad;
}
