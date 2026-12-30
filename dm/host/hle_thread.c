//          0x10 GetCurrentProcessorNumber 0x25 GetThreadId 0x19 CancelSynchronization
// Thread and synchronization SVCs of the Horizon kernel, implemented natively: each guest thread = one host pthread, running on the guest stack given by the SDK.
// The SDK's nn::os runs as is; only the "kernel" underneath it is replaced by the host:
//   Threads    0x08 CreateThread 0x09 StartThread 0x0A ExitThread 0x0B SleepThread 0x0C/0x0D priority 0x0E/0x0F core mask
//              0x10 GetCurrentProcessorNumber 0x25 GetThreadId 0x19 CancelSynchronization
//   Locks      0x1A ArbitrateLock 0x1B ArbitrateUnlock (tag word = owner handle | 0x40000000 has waiters)
//   Condition  0x1C WaitProcessWideKeyAtomic 0x1D SignalProcessWideKey
//   Address    0x34 WaitForAddress 0x35 SignalToAddress
//   Events     0x45 CreateEvent 0x11 SignalEvent 0x12 ClearEvent 0x17 ResetSignal 0x18 WaitSynchronization 0x16 CloseHandle
// Semantics follow the public Horizon kernel behavior (KConditionVariable / KAddressArbiter / KSynchronization of Atmosphère mesosphère).
// All waits hang on one global lock G, with one condition variable per thread; correctness first, performance to be measured later.
#include "dm.h"
#include "arm32_hooks.h"
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdatomic.h>
#if defined(__linux__)
#include <linux/futex.h>
#include <sys/syscall.h>
#endif

#define R_TIMEOUT     0xEA01u   // Kernel module 1, description 117
#define R_CANCELLED   0xEC01u   // 118
#define R_BAD_HANDLE  0xE401u   // 114
#define R_BAD_STATE   0xFA01u   // 125
#define R_OUT_OF_RES  0xCE01u   // 103
#define R_OUT_OF_HANDLES 0xD201u // 105
#define R_OUT_OF_RANGE 0xEE01u  // 119
#define R_BAD_PRIO    0xE001u   // 112
#define R_BAD_CORE    0xE201u   // 113
#define R_BAD_COMBO   0xE801u   // 116
#define R_BAD_ENUM    0xF001u   // 120
#define R_BUSY        0xF401u   // 122
#define WAITERS_BIT   0x40000000u
#define H_CUR_THREAD  0xFFFF8000u

enum { O_FREE, O_THREAD, O_EVENT_R, O_EVENT_W, O_RESERVED };
// Service-layer SystemEvent bindings (see hle_bind_system_event): guest SystemEventType address → the write-end handle of its kernel event.
// An entry lives as long as that handle: CloseHandle on it removes the entry (se_unbind), so a SystemEvent destroyed and created again at the same address gets a new kernel event.
// Entries used to stay forever: the second bind returned early, the new event was never created and signals went to the closed handle (or to whatever event reused its number).
// Lock order: G, then g_se_lock (nothing takes G while holding g_se_lock)
static struct { void *ev; uint32_t wh; uint64_t id; } g_se[512];
static int g_nse;
static uint64_t g_next_se_id = 1;   // g_se_lock: binding identity survives neither address nor handle reuse
static pthread_mutex_t g_se_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t se_find(void *ev) {   // caller holds g_se_lock
    for (int i = 0; i < g_nse; i++) if (g_se[i].ev == ev) return g_se[i].wh;
    return 0;
}
static void se_unbind(uint32_t wh) {   // caller holds G
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; ) if (g_se[i].wh == wh) g_se[i] = g_se[--g_nse]; else i++;
    pthread_mutex_unlock(&g_se_lock);
}
struct sync_node;
struct wait_shard;
typedef struct event { int signaled; int refs; struct sync_node *sync_waiters; } event_t;
typedef struct { _Atomic int type; void *_Atomic obj; _Atomic uint32_t pin; } handle_t;
typedef struct { int type; void *obj; } handle_snap_t;
typedef struct sync_node { struct thr *thr; int idx; struct sync_node *next, **pprev; } sync_node_t;
typedef struct thr {
    uint32_t handle; uint64_t id;
    uint32_t init_fpcr, init_fpsr;   // the creator's floating-point state at CreateThread, which Horizon gives the new thread
    uint64_t entry, arg, stack_top; _Atomic int prio, core; _Atomic uint64_t mask;   // core: where it counts as running, never negative
    int ideal;                 // the ideal core as the game set it, -1 = none (GetThreadCoreMask)
    uint64_t born_ns, exit_ns; uint32_t born_tick, exit_tick;   // Time of creation / exit and the game tick at that time (for the state dump: did the job worker exit before the stall)
    _Atomic int started, entered, exited; int cancel;   // entered: its pthread has been dispatched and goes on to guest code
    pthread_t pt; pthread_cond_t cv;
    // Current wait: kind 0=none 1=lock 2=condition 3=address 4=synchronization object
    _Atomic int wkind, woke; _Atomic uint64_t waddr, wkey; uint32_t wtag; int64_t wres;
    struct wait_shard *_Atomic wshard;   // shard owning this waiter for kinds 1/2/3 (NULL when unlinked or on G for kind 4; WS_MOVING during 0x1D requeue)
    _Atomic int park_state;              // per-thread parker state: 0 armed, 1 woken, 2 parked in kernel, 3 waker inside FUTEX_WAKE
#if !defined(__linux__)
    pthread_mutex_t park_mu; pthread_cond_t park_cv; int park_inited;
#endif
    _Atomic int sleeping;      // inside SleepThread's timed sleep (not runnable; used by dm_yield_to_core_peers)
    int yield_pending;         // this caller woke a higher-priority thread pinned to its core: hand off before returning to guest code
    _Atomic uint64_t hand_epoch;   // this thread's current handoff: threads it makes runnable belong to it until its next thread SVC returns (svc_thread)
    struct thr *start_by; uint64_t start_epoch; _Atomic int start_by_flag;   // the lower-priority thread on this core whose StartThread holds for this thread, and that handoff (dm_thread_service_request)
    struct { struct thr *by; uint64_t epoch; } hand[4]; _Atomic int nhand;   // the handoffs this thread was made runnable for (its waker's, then those the waker belonged to), until it blocks (note_runnable / hand_leave)
    _Atomic int *host_work;    // points at the thread's dm_host_work (registered when the thread starts)
    _Atomic int native_wait;   // nesting depth of a blocking native HLE wait (G held on transitions)
    int host_owned;            // a guest thread the host created itself (dm_guest_thread_spawn): it waits in host code and is not one of the game's threads
    int short_yield;           // use a short timed wait for SDK YieldThread on the title's frame workers
    uint64_t wseq;             // Sequence number of wait registration: at equal priority first come, first woken (same order as the Horizon kernel's KThread wait tree)
    struct thr *next, *prev;   // Intrusive doubly-linked wait chain (O(1) unlink)
    struct thr *all;           // All-threads chain (for the state dump)
    int last_svc; uint64_t last_lr;
    int closed, refs;          // free after exit, CloseHandle and the last outstanding wait (under G)
    uint64_t nsvc;             // SVC count (for the state dump)
    uint64_t nyield, nyield_seen, nbackoff, nbackoff_seen;   // Yields (SleepThread 0/-1/-2) and those the back-off turned into short sleeps, with both counts at the last power report (dm_yield_top)
    uint64_t nspin, nspin_seen, spin_site; const char *spin_mod;   // Spin wait passes (dm_spin_wait; those that yield count in nyield too) and where the last one was
    uint64_t srun_svc, srun_t0, spin_ret;     // Current spin wait: nsvc at its passes, when it began, when the last pass returned
    uint64_t cpu_seen_us;                     // CPU time (µs) at the last power report (dm_thread_cpu)
    uint64_t yrun_svc, yrun_t0, yrun_sig, yrun_sig2, poll_ret;   // Current run of yields: nsvc of the last yield, when the run began, and the caller's x19–x28 at the last two yields (a run lasts while no other SVC comes between two yields and those registers match one of the last two, thr_yield); when the last yield or short timed-out wait returned (poll_wait_begin)
    plat_thread_t mport;       // Host thread (to get CPU time, to stop it for a dump)
    _Atomic int qos_pending;   // SetThreadPriority from another thread changed prio: the thread applies the new class at its next SVC (only a thread can set its own QoS)
    _Atomic uint32_t qos; uint32_t qos_min;     // its class, and the least it may have whatever its priority: what the thread does for the frame or the sound asks for it (dm_host_helper_qos)
    // Pausing (SetThreadActivity, used by IL2CPP's garbage collector to stop the world): pause_req = requested, paused = stopped; when stopped inside an SVC the context comes from the gate frame svc_regs (registered on SVC entry),
    // when stopped in guest code the signal handler saves it into ctx_*; pcv lets the requester wait for "stopped" and the paused thread wait for "resume"
    _Atomic int pause_req; int paused;
    int world;                 // this pause_req was set by dm_guest_stop_all (every game thread stopped for a companion's code writes), not by the game's SetThreadActivity; under G
    uint64_t nat_sp, nat_lr;   // at the entry into the outermost native HLE wait (nat_where): where dm_guest_stopped_in scans the thread's stack from, 0 outside one; under G
    uint64_t *_Atomic svc_regs; uint64_t svc_pc, svc_x18;   // svc_x18: the guest's x18 at SVC entry (its thread slot; the gate frame holds the Apple platform register)
    // SVC exit without G: bit 0 = inside an SVC, bit 1 = a pause was requested. The exit clears bit 0 with one compare-and-swap when bit 1 is clear, and takes G only otherwise;
    // the requester sets bit 1 and treats the thread as stopped only if bit 0 was set, so a thread it counts as stopped in an SVC cannot leave the SVC without G (svc_regs stays valid for GetThreadContext3)
    _Atomic int svc_state;
    const uint32_t *whs; int whn, widx;   // WaitSynchronization's handle array and the index that ended the wait
    const handle_snap_t *objects;         // resolved once under G, retained until the wait returns
    sync_node_t *sync_waiters;            // threads currently blocked in WaitSynchronization on this thread's exit (under G)
    sync_node_t *sync_nodes; int nsync_nodes;   // this thread's active per-object wait registrations (under G)
    int ctx_ok; uint64_t ctx_x[29], ctx_fp, ctx_lr, ctx_sp, ctx_pc; uint32_t ctx_pstate, ctx_fpcr, ctx_fpsr; __uint128_t ctx_v[32];
    pthread_cond_t pcv;
    const arm32_ctx_t *arm32;   // a 32-bit game's thread: its registers there; NULL in every 64-bit game
    _Atomic uint32_t woke_by;   // the guest thread whose wake() ended the current wait (its handle; 0 = a host thread or a timeout)
    uint64_t gw_ns; _Atomic uint64_t gw_max_ns; _Atomic uint32_t gw_max_by; int gw_max_kind;
    // What the thread that ends this one's waits did meanwhile (gw_watch_begin): only for a thread that calls dm_guest_wait_take (gw_takes). gw_by: who ended its last wait
    // of 2 ms or more; the CPU time and blocked time of that thread when the current wait began. blk_ns: all the time this thread was blocked, never reset; blk_t0: since when it is (0 = not), its wake-up included
    int gw_takes; uint32_t gw_by; int64_t gw_by_cpu; uint64_t gw_by_blk; _Atomic uint64_t blk_ns, blk_t0; char gw_did[120];
    uint64_t w_signal_ns, w_signal_lr;   // opt-in timestamp and guest caller of the current address wake
    uint64_t gw_before_signal_ns, gw_signal_lr, gw_signal_addr;   // address-wake detail for the longest wait
    uint64_t gsl_ns, gnat_ns, gnat_t0;   // time in SleepThread's sleeps and in native HLE waits (dm_thread_native_wait) since the last dm_guest_wait_take   // time blocked in guest waits since the last dm_guest_wait_take, and the longest one (who ended it, its kind)
    // For the state dump of a frozen game (svc_thread_dump); nothing here decides anything. w_t0 / w_ns: when the current guest wait began and its timeout (block);
    // w_dur: how long the waits of the current SVC lasted; nmade: threads this one's SVCs woke or moved to a mutex's queue (wake, lock_acquire_for);
    // hist: its last synchronisation SVCs (svc_thread), written by the thread itself
    uint64_t w_t0, w_dur; int64_t w_ns; uint32_t nmade;
    struct { uint64_t t, a0, a1, dur; uint32_t res, by; uint16_t svc, n; } hist[8]; unsigned nhist;
    uint64_t spin_skip_addr, spin_hit_ns;   // an immediate retry on the same word joins the waiter queue
    int64_t core_ticks[8], ticks_at_move;   // CPU time on each guest core through the last move, and the total then (under G)
} thr_t;
static thr_t *g_all;
extern __thread _Atomic int dm_host_work;   // declared in hle.h too; defined in hle_nvn.c
static _Atomic uint64_t g_preempt_n, g_preempt_ns;   // same-core handoffs: count and total wait (svc_thread)
static int g_guest_wait_trace;  // DM_GUEST_WAIT_TRACE
static int g_oot_short_yield;   // DM_OOT_SHORT_YIELD: 1 the named threads, 2 every thread once it waits in a yield loop
static int g_core_preempt;   // also check already-runnable peers after every thread SVC (profile / DM_PREEMPT)

// A guest wait's timeout runs on the monotonic clock on Android. pthread_cond_timedwait takes its deadline on the wall clock unless the condition variable says
// otherwise, and Android's wall clock is set while a game runs (network time, the user): set back by an hour during a 2 ms TimedWait, the wait's timeout came an
// hour late, and a game that polls with timed waits had a thread that never woke. A thread's condition variables (cv, pcv) are made for CLOCK_MONOTONIC and their
// deadlines are taken there. Apple has no pthread_condattr_setclock: the wall clock, as before
#ifdef __ANDROID__
#define WAIT_CLOCK CLOCK_MONOTONIC
static void wait_cv_init(pthread_cond_t *cv) { pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a, WAIT_CLOCK); pthread_cond_init(cv, &a); pthread_condattr_destroy(&a); }
#else
#define WAIT_CLOCK CLOCK_REALTIME
static void wait_cv_init(pthread_cond_t *cv) { pthread_cond_init(cv, NULL); }
#endif
static pthread_mutex_t G = PTHREAD_MUTEX_INITIALIZER;
// Condition variable for same-core handoff / service-request wakeups (replaces 50 us nanosleep polling in dm_thread_service_request).
static pthread_cond_t g_hand_cv = PTHREAD_COND_INITIALIZER;
static pthread_once_t g_hand_cv_once = PTHREAD_ONCE_INIT;
static _Atomic int g_hand_waiters;
static void hand_cv_init_fn(void) { wait_cv_init(&g_hand_cv); }
static inline void hand_cv_ensure(void) { pthread_once(&g_hand_cv_once, hand_cv_init_fn); }
static inline void hand_notify_locked(void) {
    if (atomic_load_explicit(&g_hand_waiters, memory_order_acquire) > 0) {
        hand_cv_ensure();
        pthread_cond_broadcast(&g_hand_cv);
    }
}

// 128-way cache-line-aligned striped wait hash table for address-keyed SVCs (0x1A/0x1B/0x1C/0x1D/0x34/0x35).
// Lock hierarchy (strict DAG, deadlock-free): G -> g_wshard[i].mu (ascending i if two shards) -> thr_t::park_mu / g_se_lock.
// Shard locks are NEVER held across blocking waits, priority-loan syscalls, or G acquisition.
#define WS_BITS 7
#define WS_N    (1u << WS_BITS)
#define WS_MASK (WS_N - 1u)
typedef struct wait_shard {
    _Alignas(64) pthread_mutex_t mu;
    thr_t *wait;
    uint64_t wseq;
} wait_shard_t;
#define WS_INIT1 { PTHREAD_MUTEX_INITIALIZER, NULL, 0 },
#define WS_INIT4 WS_INIT1 WS_INIT1 WS_INIT1 WS_INIT1
#define WS_INIT16 WS_INIT4 WS_INIT4 WS_INIT4 WS_INIT4
#define WS_INIT64 WS_INIT16 WS_INIT16 WS_INIT16 WS_INIT16
static wait_shard_t g_wshard[WS_N] = { WS_INIT64 WS_INIT64 };
#undef WS_INIT64
#undef WS_INIT16
#undef WS_INIT4
#undef WS_INIT1
// Non-NULL sentinel marking a waiter popped from S_key in 0x1D and being transferred to S_lock (timeout no longer applies).
static wait_shard_t g_wshard_moving_sentinel;
#define WS_MOVING (&g_wshard_moving_sentinel)
static inline unsigned ws_idx(uint64_t addr) {
    uint64_t x = addr >> 2;
    x ^= x >> 17;
    x *= 0x9E3779B97F4A7C15ull;
    return (unsigned)(x >> (64 - WS_BITS));
}
static inline wait_shard_t *ws_for(uint64_t addr) { return &g_wshard[ws_idx(addr)]; }

#define MAX_H 4096
static handle_t g_h[MAX_H];
static pthread_key_t g_keythr;
static uint64_t g_next_id = 0x51;
static thr_t *g_wait;          // Synchronization object waiters (wkind == 4, guarded by G)

static uint32_t h_try_new(int type, void *obj) {     // Caller holds G
    for (int i = 1; i < MAX_H; i++) if (!atomic_load_explicit(&g_h[i].type, memory_order_relaxed)) {
        atomic_store_explicit(&g_h[i].pin, 0, memory_order_relaxed);
        atomic_store_explicit(&g_h[i].obj, obj, memory_order_relaxed);
        atomic_store_explicit(&g_h[i].type, type, memory_order_release);
        return 0x1000 + i;
    }
    return 0;
}
static uint32_t h_new(int type, void *obj) {
    uint32_t h = h_try_new(type, obj);
    if (!h) die("handle table full");
    return h;
}
static void *h_peek(uint32_t h, int type) {      // Lookup only, no report (caller holds G)
    if (h == H_CUR_THREAD && type == O_THREAD) return pthread_getspecific(g_keythr);
    unsigned i = h - 0x1000;
    if (i == 0 || i >= MAX_H || atomic_load_explicit(&g_h[i].type, memory_order_acquire) != type) return NULL;
    return atomic_load_explicit(&g_h[i].obj, memory_order_acquire);
}
// Lock-free handle validity check (for 0x1D; does not dereference the object)
static inline int h_is_thread(uint32_t h) {
    unsigned i = h - 0x1000;
    return i > 0 && i < MAX_H && atomic_load_explicit(&g_h[i].type, memory_order_acquire) == O_THREAD;
}
// Lock-free handle pin for 0x1A: prevents CloseHandle from reclaiming slot i / freeing thr_t until h_unpin_thread(h).
static thr_t *h_pin_thread(uint32_t h) {
    unsigned i = h - 0x1000;
    if (i == 0 || i >= MAX_H) return NULL;
    uint32_t p = atomic_load_explicit(&g_h[i].pin, memory_order_relaxed);
    for (;;) {
        if (p & 0x80000000u) return NULL;
        if (atomic_compare_exchange_weak_explicit(&g_h[i].pin, &p, p + 1, memory_order_acquire, memory_order_relaxed)) break;
    }
    if (atomic_load_explicit(&g_h[i].type, memory_order_acquire) != O_THREAD) {
        atomic_fetch_sub_explicit(&g_h[i].pin, 1, memory_order_release);
        return NULL;
    }
    thr_t *o = atomic_load_explicit(&g_h[i].obj, memory_order_acquire);
    if (!o) atomic_fetch_sub_explicit(&g_h[i].pin, 1, memory_order_release);
    return o;
}
static inline void h_unpin_thread(uint32_t h) {
    unsigned i = h - 0x1000;
    atomic_fetch_sub_explicit(&g_h[i].pin, 1, memory_order_release);
}
static void *h_get(uint32_t h, int type) {       // Reports if not found (a wrong handle is a real error)
    void *o = h_peek(h, type);
    if (!o) LOG("invalid handle %#x (wanted type %d)", h, type);
    return o;
}
static thr_t *cur(void) {
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t) die("thread SVC called from a non-guest thread");
    return t;
}
// Horizon's per-core priority ordering: a woken higher-priority thread pinned to
// the caller's core runs until it blocks before the signalling thread continues.
// See docs/reference/threads.md, "Same-core wake handoffs", for the movie lifetime failure this prevents.
// svc_thread calls it after waking such a thread. Wait for guest blocking, not a host dispatch snapshot or a wall-clock deadline: neither establishes that the work has finished.
void dm_thread_mark_host(void) { thr_t *t = pthread_getspecific(g_keythr); if (t) t->host_owned = 1; }
// Holding G. wake() clears wkind before the pthread resumes; it must already count as runnable in that window, even if Mach still reports WAITING / STOPPED.
// Explicit host GPU work and contended native codec locks do not occupy a guest core. Ordinary host dispatch delays and HLE calls do, until a guest wait / sleep / exit or a service request (dm_thread_service_request) says otherwise.
static int thr_runnable(const thr_t *t) {
    // A thread held by a stop of every game thread (world, dm_guest_stop_all) still counts as runnable: it has not blocked, and whatever would wake it is stopped with it
    return !atomic_load_explicit(&t->wkind, memory_order_acquire) &&
           !atomic_load_explicit(&t->sleeping, memory_order_acquire) &&
           !atomic_load_explicit(&t->native_wait, memory_order_acquire) &&
           !(atomic_load_explicit(&t->pause_req, memory_order_acquire) && !t->world) &&
           !(t->host_work && atomic_load_explicit(t->host_work, memory_order_acquire));
}
// Holding G. Whether t was made runnable for self's current handoff (by self, or by a thread that was) and has not blocked since
static int thr_in_handoff(const thr_t *t, const thr_t *self) {
    int nh = atomic_load_explicit(&t->nhand, memory_order_relaxed);
    uint64_t se = atomic_load_explicit(&self->hand_epoch, memory_order_relaxed);
    for (int i = 0; i < nh; i++) if (t->hand[i].by == self && t->hand[i].epoch == se) return 1;
    return 0;
}
// Holding G. t blocked (a guest wait, a timed sleep, YieldToAnyThread): it gave its core back, so it no longer holds the threads whose handoff made it runnable
static void hand_leave(thr_t *t) {
    int had = atomic_load_explicit(&t->nhand, memory_order_relaxed) != 0 || t->start_by != NULL;
    atomic_store_explicit(&t->nhand, 0, memory_order_release);
    t->start_by = NULL;
    atomic_store_explicit(&t->start_by_flag, 0, memory_order_release);
    if (had) hand_notify_locked();
}
// Outside G and outside any shard lock: fast-skip G when t is not part of a handoff and no peer is waiting on g_hand_cv.
static inline void hand_leave_shard(thr_t *t) {
    if (atomic_load_explicit(&t->nhand, memory_order_acquire) != 0 ||
        atomic_load_explicit(&t->start_by_flag, memory_order_acquire) != 0 ||
        atomic_load_explicit(&g_hand_waiters, memory_order_acquire) > 0) {
        pthread_mutex_lock(&G);
        hand_leave(t);
        hand_notify_locked();
        pthread_mutex_unlock(&G);
    }
}
// Connecting to a service takes the caller a few round trips, and threads it started on other cores run meanwhile. Mario Tennis Fever's boot stub builds its last decoder thread's arguments on its stack
// (main+0x97c), starts that thread and calls nn::ro::Initialize, then reuses the same stack slots for a string (main+0xa04): on Horizon the thread has read them long before. The host's Initialize
// returned at once, and the pthread started too late and read null (main+0x1dc0, once in a dozen boots on the Mac; nxnative b6dbb851). So this waits until the threads started so far have been
// dispatched into guest code, then for a round trip. As in dm_thread_service_request, it models a time; the bound is for a thread the host cannot run
#define SERVICE_CONNECT_WAIT_NS 50000000
void dm_thread_service_connect(void) {
    uint64_t end = now_ns() + SERVICE_CONNECT_WAIT_NS;
    for (;;) {
        int waiting = 0;
        pthread_mutex_lock(&G);
        for (thr_t *t = g_all; t; t = t->all) if (t->started && !t->entered && !t->exited && !t->host_owned) waiting = 1;
        pthread_mutex_unlock(&G);
        if (!waiting || now_ns() >= end) break;
        usleep(50);
    }
    usleep(200);
}
// A file system call is a request to fsp-srv on Horizon: svcSendSyncRequest blocks the caller until the service replies, and a lower-priority thread of its core runs meanwhile (ported from nxnative 411223c6).
// The host answers in the caller's own thread, so without this the caller never gives up its core and its waker stays held until it blocks or exits. Digimon Story Cyber Sleuth's
// save manager (main+0x16cdf0 and its neighbours) sets its busy flag after StartThread returns, and its priority-38 worker clears it last thing: on Horizon the worker's first request lets
// the priority-44 main thread set the flag long before the worker ends. Held until the worker exited, main set the flag afterwards, for good, and every later slot read was refused.
// The first request of a started thread also waits until its starter is back in guest code, then for about a service round trip; only that time gives this order on Horizon
// too. The wait is bounded: the starter may itself wait for a peer that needs this thread, and it is no error for this thread to go first
#define SERVICE_START_WAIT_NS 5000000
#define SERVICE_ROUND_TRIP_NS 200000
void dm_thread_service_request(void) {
    thr_t *me = pthread_getspecific(g_keythr);
    if (!me) return;
    if (!atomic_load_explicit(&me->nhand, memory_order_acquire)) return;
    pthread_mutex_lock(&G);
    if (!atomic_load_explicit(&me->nhand, memory_order_relaxed)) { pthread_mutex_unlock(&G); return; }
    thr_t *by = me->start_by; uint64_t epoch = me->start_epoch;
    hand_leave(me);
    me->start_by = by;   // thr_try_free clears it if the starter goes away during the wait
    atomic_store_explicit(&me->start_by_flag, by != NULL, memory_order_release);
    atomic_fetch_add_explicit(&me->native_wait, 1, memory_order_acq_rel);   // not runnable meanwhile: with core_preempt the starter waits for every runnable peer of its core, not only for this handoff
    hand_notify_locked();
    int back = 0;
    if (me->start_by) {
        hand_cv_ensure();
        struct timespec dl;
        clock_gettime(WAIT_CLOCK, &dl);
        uint64_t end_ns = (uint64_t)dl.tv_sec * 1000000000ull + (uint64_t)dl.tv_nsec + SERVICE_START_WAIT_NS;
        dl.tv_sec = (time_t)(end_ns / 1000000000ull);
        dl.tv_nsec = (long)(end_ns % 1000000000ull);
        atomic_fetch_add_explicit(&g_hand_waiters, 1, memory_order_acq_rel);
        while (me->start_by) {
            if (atomic_load_explicit(&me->start_by->hand_epoch, memory_order_acquire) != epoch) { back = 1; break; }
            if (pthread_cond_timedwait(&g_hand_cv, &G, &dl) == ETIMEDOUT) break;
        }
        atomic_fetch_sub_explicit(&g_hand_waiters, 1, memory_order_release);
    }
    me->start_by = NULL;
    atomic_store_explicit(&me->start_by_flag, 0, memory_order_release);
    atomic_fetch_sub_explicit(&me->native_wait, 1, memory_order_acq_rel);
    pthread_mutex_unlock(&G);
    if (back) { struct timespec ts = {0, SERVICE_ROUND_TRIP_NS}; nanosleep(&ts, 0); }
}
// A native HLE condition wait is a guest blocking boundary, like a kernel wait.
// Called with the HLE's condition mutex held: the waiter cannot miss a signal
// between publishing its blocked state and pthread_cond_wait releasing that
// mutex. On return it is runnable before it goes back to guest code.
__attribute__((weak)) int dm_bigstack_guest_sp(uintptr_t cur_sp, uint64_t *sp, uint64_t *lr) { return 0; }   // hle_bigstack.c's; the unit tests that link this file without it run on no big stack
// Holding G, at the entry into the outermost native wait: where the thread's game frames are, for dm_guest_stopped_in. Inside a call that switched to the host's big stack
// they are on the game's own stack, whose sp and return address the switch kept; otherwise they lie above this frame on the stack the thread runs on
static void nat_where(thr_t *t) {
    uintptr_t here = (uintptr_t)__builtin_frame_address(0); uint64_t sp = 0, lr = 0;
    if (dm_bigstack_guest_sp(here, &sp, &lr)) { t->nat_sp = sp; t->nat_lr = lr; }
    else { t->nat_sp = here; t->nat_lr = 0; }
}
void dm_thread_native_wait(int entering) {
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t) return;
    pthread_mutex_lock(&G);
    if (entering) {
        if (!atomic_fetch_add_explicit(&t->native_wait, 1, memory_order_acq_rel)) { t->gnat_t0 = now_ns(); nat_where(t); }
        hand_leave(t);
        hand_notify_locked();
    } else {
        int prev = atomic_fetch_sub_explicit(&t->native_wait, 1, memory_order_acq_rel);
        if (!prev) die("unbalanced native HLE wait");
        if (prev == 1) { t->gnat_ns += now_ns() - t->gnat_t0; t->nat_sp = t->nat_lr = 0; }
    }
    pthread_mutex_unlock(&G);
}

// The peers a handoff waits for are the ones it made runnable, not every runnable higher-priority thread of the core. The host runs a
// lower-priority thread beside busy higher-priority threads of its core all the time (it has no per-core scheduler; core_preempt aside),
// and waiting for those threads at a wake had no bound: Tears of the Kingdom's BootupBackgroundWorkThread (priority 58) waited at each
// wake for its core's busy loaders and workers (issue #247: black screen, no texture loaded), and Donkey Kong Country: Tropical Freeze's
// priority-58 job thread for threads that poll with short sleeps (issue #259). all = 1 (core_preempt): every runnable higher-priority peer
// A caller whose affinity mask allows another core does not wait: Horizon's scheduler moves a preempted thread to another core of its mask that runs nothing of higher
// priority (Mesosphere's KScheduler migrates suggested threads), and the host never counts peers the wake did not make runnable as busy. Batman: Arkham Knight's job workers
// (priority 43, mask 0x5) finish a job and signal the main thread (priority 29, core 0), which then spin-waits for the next two jobs it hands them; waiting for it to block
// left both workers in this loop for good, and the game stopped presenting as New Story loaded
int dm_yield_to_core_peers(int all) {
    thr_t *self = pthread_getspecific(g_keythr); if (!self) return 0;
    uint64_t bit = 1ull << (atomic_load_explicit(&self->core, memory_order_relaxed) & 63); int waited = 0;   // read without G, as GetCurrentProcessorNumber does
    if (atomic_load_explicit(&self->mask, memory_order_relaxed) & ~bit) return 0;
    hand_cv_ensure();
    pthread_mutex_lock(&G);
    for (;;) {
        int busy = 0;
        int self_prio = atomic_load_explicit(&self->prio, memory_order_relaxed);
        for (thr_t *t = g_all; t && !busy; t = t->all)
            if (t != self && atomic_load_explicit(&t->started, memory_order_acquire) &&
                !atomic_load_explicit(&t->exited, memory_order_acquire) && !t->host_owned &&
                atomic_load_explicit(&t->mask, memory_order_relaxed) == bit &&
                atomic_load_explicit(&t->prio, memory_order_relaxed) < self_prio &&
                thr_runnable(t) && (all || thr_in_handoff(t, self))) busy = 1;
        if (!busy) { pthread_mutex_unlock(&G); return waited; }
        waited = 1;
        struct timespec dl;
        clock_gettime(WAIT_CLOCK, &dl);
        dl.tv_nsec += 50000;
        if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
        atomic_fetch_add_explicit(&g_hand_waiters, 1, memory_order_acq_rel);
        pthread_cond_timedwait(&g_hand_cv, &G, &dl);
        atomic_fetch_sub_explicit(&g_hand_waiters, 1, memory_order_release);
    }
}
// Take a host lock that an HLE call holds while it runs guest code. A guest thread waiting for it is in a native HLE wait (dm_thread_native_wait), blocked as it would be
// on the guest-visible lock the SDK's own code uses there, so it does not hold a same-core handoff: Kirby and the Forgotten Land's guide movies froze the game when the movie decoder's decode lock was held across the
// "input available" SignalEvent, the signal woke the priority-44 movie threads of core 0, and the signaller (a priority-46 job worker) waited for its woken input thread,
// which was itself waiting for that lock (hle_movie.c md_pump)
void dm_host_lock(pthread_mutex_t *m) {
    if (!pthread_mutex_trylock(m)) return;
    dm_thread_native_wait(1);
    pthread_mutex_lock(m);
    dm_thread_native_wait(0);
}

// ---------- Wait primitives ----------
// Synchronization object waits (wkind == 4) hang on G with O(1) doubly-linked g_wait + per-object sync_waiters.
// Address-keyed waits (wkind == 1/2/3: 0x1A/0x1B/0x1C/0x1D/0x34/0x35) live in the 128-way striped table g_wshard[WS_N]
// and park per-thread on a direct Linux futex (or per-thread park_mu/park_cv on Apple/POSIX), avoiding global G entirely.
static void wait_link(thr_t *t) {   // caller holds G
    t->prev = NULL; t->next = g_wait;
    if (g_wait) g_wait->prev = t;
    g_wait = t;
}
static void wait_unlink(thr_t *t) {   // caller holds G
    if (t->prev) t->prev->next = t->next;
    else if (g_wait == t) g_wait = t->next;
    if (t->next) t->next->prev = t->prev;
    t->next = t->prev = NULL;
}
static inline void sync_node_add(sync_node_t **head, sync_node_t *nd, thr_t *t, int idx) {   // caller holds G
    nd->thr = t; nd->idx = idx;
    nd->next = *head; nd->pprev = head;
    if (*head) (*head)->pprev = &nd->next;
    *head = nd;
}
static void sync_nodes_unlink(thr_t *t) {   // caller holds G
    for (int i = 0; i < t->nsync_nodes; i++) {
        sync_node_t *nd = &t->sync_nodes[i];
        if (nd->pprev) {
            *nd->pprev = nd->next;
            if (nd->next) nd->next->pprev = nd->pprev;
            nd->pprev = NULL; nd->next = NULL;
        }
    }
    t->sync_nodes = NULL; t->nsync_nodes = 0;
}
static void shard_link(wait_shard_t *S, thr_t *t) {   // caller holds S->mu
    t->wseq = ++S->wseq;
    t->prev = NULL; t->next = S->wait;
    if (S->wait) S->wait->prev = t;
    S->wait = t;
}
static void shard_unlink(wait_shard_t *S, thr_t *t) {   // caller holds S->mu
    if (t->prev) t->prev->next = t->next;
    else if (S->wait == t) S->wait = t->next;
    if (t->next) t->next->prev = t->prev;
    t->next = t->prev = NULL;
}
// Pick a waiter in kernel order: numerically lower priority first, at equal priority the earlier registered first (holding S->mu).
// kind 1 matches by lock address, 2 by condition key, 3 by address
static uint64_t g_wseq;
static thr_t *shard_pick(wait_shard_t *S, int kind, uint64_t a) {
    thr_t *b = NULL;
    for (thr_t *t = S->wait; t; t = t->next) {
        if (atomic_load_explicit(&t->wkind, memory_order_relaxed) != kind) continue;
        uint64_t ta = kind == 2 ? atomic_load_explicit(&t->wkey, memory_order_relaxed)
                                : atomic_load_explicit(&t->waddr, memory_order_relaxed);
        if (ta != a) continue;
        int tp = atomic_load_explicit(&t->prio, memory_order_relaxed);
        int bp = b ? atomic_load_explicit(&b->prio, memory_order_relaxed) : 0;
        if (!b || tp < bp || (tp == bp && t->wseq < b->wseq)) b = t;
    }
    return b;
}
// Diagnostic/test helper (safe with or without G held; respects lock order G -> S->mu)
static thr_t *pick(int kind, uint64_t a) {
    wait_shard_t *S = ws_for(a);
    pthread_mutex_lock(&S->mu);
    thr_t *b = shard_pick(S, kind, a);
    pthread_mutex_unlock(&S->mu);
    return b;
}
// Holding G. Starting a thread makes it runnable just as waking a waiter does;
// neither operation promises that an equal-priority or other-core peer has run.
// t joins the waker's current handoff and those the waker is part of: Metroid Dread's main thread (priority 44) waits for its movie dispatcher (30),
// and for the worker (30) the dispatcher wakes in turn, though the dispatcher's wake of an equal-priority thread is no handoff of its own
static void note_runnable(thr_t *t) {
    thr_t *self = pthread_getspecific(g_keythr);
    atomic_store_explicit(&t->nhand, 0, memory_order_relaxed);
    if (!self || self == t || t->host_owned) return;
    int n = 0;
    t->hand[n].by = self; t->hand[n++].epoch = atomic_load_explicit(&self->hand_epoch, memory_order_relaxed);
    int snh = atomic_load_explicit(&self->nhand, memory_order_relaxed);
    for (int i = 0; i < snh && n < 4; i++)
        if (self->hand[i].by != t && atomic_load_explicit(&self->hand[i].by->hand_epoch, memory_order_relaxed) == self->hand[i].epoch) t->hand[n++] = self->hand[i];   // only handoffs still in progress
    atomic_store_explicit(&t->nhand, n, memory_order_release);
    uint64_t bit = 1ull << (atomic_load_explicit(&self->core, memory_order_relaxed) & 63);
    uint64_t tmask = atomic_load_explicit(&t->mask, memory_order_relaxed);
    uint64_t smask = atomic_load_explicit(&self->mask, memory_order_relaxed);
    if (atomic_load_explicit(&t->prio, memory_order_relaxed) < atomic_load_explicit(&self->prio, memory_order_relaxed) &&
        tmask == bit && !(smask & ~tmask)) self->yield_pending = 1;   // a waker that can run on another core is not held (dm_yield_to_core_peers)
}
// Outside G and outside any shard lock: fast-skip G when no same-core higher-priority handoff is involved.
static void note_runnable_shard(thr_t *t) {
    thr_t *self = pthread_getspecific(g_keythr);
    if (!self || self == t || t->host_owned) {
        if (atomic_load_explicit(&t->nhand, memory_order_acquire) != 0 ||
            atomic_load_explicit(&t->start_by_flag, memory_order_acquire) != 0) {
            pthread_mutex_lock(&G);
            atomic_store_explicit(&t->nhand, 0, memory_order_release);
            t->start_by = NULL;
            atomic_store_explicit(&t->start_by_flag, 0, memory_order_release);
            hand_notify_locked();
            pthread_mutex_unlock(&G);
        }
        return;
    }
    int snh = atomic_load_explicit(&self->nhand, memory_order_acquire);
    uint64_t bit = 1ull << (atomic_load_explicit(&self->core, memory_order_relaxed) & 63);
    uint64_t smask = atomic_load_explicit(&self->mask, memory_order_relaxed);
    uint64_t tmask = atomic_load_explicit(&t->mask, memory_order_relaxed);
    int tprio = atomic_load_explicit(&t->prio, memory_order_relaxed);
    int sprio = atomic_load_explicit(&self->prio, memory_order_relaxed);
    int need = (snh > 0) || self->yield_pending || (tprio < sprio && tmask == bit && !(smask & ~tmask));
    if (!need) {
        if (atomic_load_explicit(&t->nhand, memory_order_acquire) != 0 ||
            atomic_load_explicit(&t->start_by_flag, memory_order_acquire) != 0) {
            pthread_mutex_lock(&G);
            atomic_store_explicit(&t->nhand, 0, memory_order_release);
            t->start_by = NULL;
            atomic_store_explicit(&t->start_by_flag, 0, memory_order_release);
            hand_notify_locked();
            pthread_mutex_unlock(&G);
        }
        return;
    }
    pthread_mutex_lock(&G);
    note_runnable(t);
    pthread_mutex_unlock(&G);
}
static void wake(thr_t *t, int64_t res) {   // caller holds G (for wkind == 4)
    thr_t *self = pthread_getspecific(g_keythr);
    atomic_store_explicit(&t->woke_by, self ? self->handle : 0, memory_order_relaxed);
    if (self) self->nmade++;   // for the waker's SVC history
    sync_nodes_unlink(t);
    wait_unlink(t);
    atomic_store_explicit(&t->wkind, 0, memory_order_release);
    atomic_store_explicit(&t->woke, 1, memory_order_release);
    t->wres = res;
    pthread_cond_signal(&t->cv);
    note_runnable(t);
}
#if !defined(__linux__)
static inline void thr_park_ensure(thr_t *t) {
    if (!t->park_inited) {
        pthread_mutex_init(&t->park_mu, NULL);
        wait_cv_init(&t->park_cv);
        t->park_inited = 1;
    }
}
#else
static inline void thr_park_ensure(thr_t *t) { (void)t; }
#endif
// Prepare to wake a sharded waiter (holding S->mu); caller MUST call finish_wake_shard(t) after unlocking S->mu.
static void prepare_wake_shard(wait_shard_t *S, thr_t *t, int64_t res) {
    thr_t *self = pthread_getspecific(g_keythr);
    atomic_store_explicit(&t->woke_by, self ? self->handle : 0, memory_order_relaxed);
    if (self) self->nmade++;
    if (g_guest_wait_trace && atomic_load_explicit(&t->wkind, memory_order_relaxed) == 3 && self && self->last_svc == 0x35) {
        t->w_signal_ns = now_ns();
        // The gate frame's x30 identifies the gate. The saved guest x30 is above it on the guest stack.
        const uint64_t *regs = atomic_load_explicit(&self->svc_regs, memory_order_relaxed);
        t->w_signal_lr = regs ? ((const uint64_t *)(uintptr_t)regs[99])[1] : 0;
    }
    shard_unlink(S, t);
    atomic_store_explicit(&t->wkind, 0, memory_order_release);
    atomic_store_explicit(&t->wshard, NULL, memory_order_release);
    t->wres = res;
    atomic_store_explicit(&t->woke, 1, memory_order_release);
}
// Unpark a sharded waiter (called OUTSIDE S->mu and OUTSIDE G).
// Linux uses a 4-state lock-free futex protocol (0 armed, 1 woken/done, 2 sleeping, 3 waking):
// state 3 prevents the waiter from returning and freeing thr_t while FUTEX_WAKE_PRIVATE is in flight.
static void park_wake_shard(thr_t *t) {
#if defined(__linux__)
    int st = atomic_load_explicit(&t->park_state, memory_order_acquire);
    for (;;) {
        if (st == 0) {
            if (atomic_compare_exchange_weak_explicit(&t->park_state, &st, 1, memory_order_release, memory_order_acquire))
                return;
        } else if (st == 2) {
            if (atomic_compare_exchange_weak_explicit(&t->park_state, &st, 3, memory_order_acq_rel, memory_order_acquire)) {
                syscall(SYS_futex, (uint32_t *)&t->park_state, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
                atomic_store_explicit(&t->park_state, 1, memory_order_release);
                return;
            }
        } else {
            return;
        }
    }
#else
    pthread_mutex_lock(&t->park_mu);
    atomic_store_explicit(&t->park_state, 1, memory_order_release);
    pthread_cond_signal(&t->park_cv);
    pthread_mutex_unlock(&t->park_mu);
#endif
}
static inline void finish_wake_shard(thr_t *t) {
    note_runnable_shard(t);
    park_wake_shard(t);
}
// The [longframe] line's "ended by" thread: was it computing, blocked itself, or ready without a core during the wait? A thread's waits are nearly always ended by the
// same thread, so the one that ended the last is read when the next begins. Two clock reads a wait, on the presenting thread only
static uint64_t blocked_ns(const thr_t *t, uint64_t now) {
    uint64_t b = atomic_load_explicit(&t->blk_ns, memory_order_acquire);
    uint64_t t0 = atomic_load_explicit(&t->blk_t0, memory_order_acquire);
    return b + (t0 && now > t0 ? now - t0 : 0);
}
static void gw_watch_begin_impl(thr_t *t, uint64_t now, int has_G) {
    if (!t->gw_takes || !t->gw_by) { t->gw_by_cpu = -1; return; }
    thr_t *by = has_G ? h_peek(t->gw_by, O_THREAD) : h_pin_thread(t->gw_by);
    t->gw_by_cpu = by && by->mport && !atomic_load_explicit(&by->exited, memory_order_acquire) ? plat_thread_cpu_us(by->mport) : -1;
    if (t->gw_by_cpu >= 0) {
        t->gw_by_blk = blocked_ns(by, now);
        if (!by->gw_takes) {
            atomic_store_explicit(&by->gw_max_ns, 0, memory_order_relaxed);
            atomic_store_explicit(&by->gw_max_by, 0, memory_order_relaxed);
        }
    }
    if (!has_G && by) h_unpin_thread(t->gw_by);
}
static void gw_watch_end_impl(thr_t *t, uint64_t now, uint64_t d, int has_G) {
    uint32_t by_h = atomic_load_explicit(&t->woke, memory_order_relaxed) ? atomic_load_explicit(&t->woke_by, memory_order_relaxed) : 0;
    if (by_h && by_h == t->gw_by && t->gw_by_cpu >= 0 && d >= 20000000ull && d >= atomic_load_explicit(&t->gw_max_ns, memory_order_relaxed)) {
        thr_t *by = has_G ? h_peek(by_h, O_THREAD) : h_pin_thread(by_h);
        int64_t c = by && by->mport && !atomic_load_explicit(&by->exited, memory_order_acquire) ? plat_thread_cpu_us(by->mport) : -1;
        if (c >= t->gw_by_cpu) {
            double cpu = (c - t->gw_by_cpu) / 1e3, blk = (blocked_ns(by, now) - t->gw_by_blk) / 1e6, rest = d / 1e6 - cpu - blk;
            snprintf(t->gw_did, sizeof t->gw_did, " (meanwhile on a core %.1f, blocked %.1f (longest %.1f, ended by %#x), neither %.1f)",
                     cpu, blk, atomic_load_explicit(&by->gw_max_ns, memory_order_relaxed) / 1e6,
                     atomic_load_explicit(&by->gw_max_by, memory_order_relaxed), rest > 0 ? rest : 0.0);
        }
        if (!has_G && by) h_unpin_thread(by_h);
    }
    if (by_h && d >= 2000000ull) t->gw_by = by_h;
}
static void gw_watch_begin(thr_t *t, uint64_t now) { gw_watch_begin_impl(t, now, 1); }
static void gw_watch_end(thr_t *t, uint64_t now, uint64_t d) { gw_watch_end_impl(t, now, d, 1); }
static void gw_record_done(thr_t *t, int kind, uint64_t t0, int has_G) {
    uint64_t t1 = now_ns(), d = t1 - t0;
    t->gw_ns += d;
    atomic_fetch_add_explicit(&t->blk_ns, d, memory_order_release);
    atomic_store_explicit(&t->blk_t0, 0, memory_order_release);
    uint64_t prev_max = atomic_load_explicit(&t->gw_max_ns, memory_order_relaxed);
    if (d > prev_max) t->gw_did[0] = 0;
    if (t->gw_takes) gw_watch_end_impl(t, t1, d, has_G);
    t->w_dur += d;   // for the thread's SVC history (svc_thread)
    if (d > prev_max) {
        atomic_store_explicit(&t->gw_max_ns, d, memory_order_relaxed);
        atomic_store_explicit(&t->gw_max_by, atomic_load_explicit(&t->woke, memory_order_relaxed) ? atomic_load_explicit(&t->woke_by, memory_order_relaxed) : 0, memory_order_relaxed);
        t->gw_max_kind = kind;
        if (g_guest_wait_trace) {
            t->gw_before_signal_ns = 0;
            if (kind == 3 && atomic_load_explicit(&t->woke, memory_order_relaxed) && t->w_signal_ns >= t0) {
                t->gw_before_signal_ns = t->w_signal_ns - t0;
                t->gw_signal_lr = t->w_signal_lr;
                t->gw_signal_addr = atomic_load_explicit(&t->waddr, memory_order_relaxed);
            }
        }
    }
}
// Suspend until woken or timed out (ns<0 infinite, 0 immediate timeout) under G (for wkind == 4); returns wres or R_TIMEOUT
static int64_t block_wait(thr_t *t, int kind, int64_t ns);
static int64_t block(thr_t *t, int kind, int64_t ns) {
    atomic_store_explicit(&t->wkind, kind, memory_order_release);
    atomic_store_explicit(&t->woke, 0, memory_order_release);
    wait_link(t); t->wseq = ++g_wseq;
    if (ns == 0) { sync_nodes_unlink(t); wait_unlink(t); atomic_store_explicit(&t->wkind, 0, memory_order_release); return R_TIMEOUT; }
    // The time blocked, for the [longframe] line (dm_guest_wait_take): a frame whose presenting thread stood in a guest wait names the kind and the thread that ended it
    uint64_t t0 = now_ns(); atomic_store_explicit(&t->woke_by, 0, memory_order_relaxed);
    t->w_t0 = t0; t->w_ns = ns;   // since when and with what timeout, for the state dump
    if (t->gw_takes) gw_watch_begin(t, t0);
    atomic_store_explicit(&t->blk_t0, t0, memory_order_release);
    int64_t r = block_wait(t, kind, ns);
    gw_record_done(t, kind, t0, 1);
    return r;
}
static int64_t block_wait(thr_t *t, int kind, int64_t ns) {
    (void)kind;
    hand_leave(t);
    struct timespec dl;
    int det_wait = ns > 0 && dm_detclock_enabled();
    uint64_t guest_deadline = det_wait ? guest_ns() + (uint64_t)ns : 0;
    if (ns > 0 && !det_wait) { clock_gettime(WAIT_CLOCK, &dl); dl.tv_sec += ns / 1000000000; dl.tv_nsec += ns % 1000000000;
                  if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; } }
    while (!atomic_load_explicit(&t->woke, memory_order_acquire)) {
        int rc;
        if (det_wait) {
            uint64_t now = guest_ns();
            if (now >= guest_deadline) { sync_nodes_unlink(t); wait_unlink(t); atomic_store_explicit(&t->wkind, 0, memory_order_release); return R_TIMEOUT; }
            (void)(guest_deadline - now);
            rc = pthread_cond_wait(&t->cv, &G);
        } else rc = ns > 0 ? pthread_cond_timedwait(&t->cv, &G, &dl) : pthread_cond_wait(&t->cv, &G);
        if (rc == ETIMEDOUT && !atomic_load_explicit(&t->woke, memory_order_acquire) && (!det_wait || guest_ns() >= guest_deadline)) {
            sync_nodes_unlink(t); wait_unlink(t); atomic_store_explicit(&t->wkind, 0, memory_order_release); return R_TIMEOUT;
        }
    }
    return t->wres;
}
// Enqueue t into shard S while holding S->mu (caller MUST call block_shard_park after dropping S->mu).
static inline void shard_enqueue_begin(wait_shard_t *S, thr_t *t, int kind, int64_t ns, uint64_t t0) {
    atomic_store_explicit(&t->woke_by, 0, memory_order_relaxed);
    if (g_guest_wait_trace && kind == 3) t->w_signal_ns = 0;
    t->w_t0 = t0; t->w_ns = ns;
    atomic_store_explicit(&t->blk_t0, t0, memory_order_release);
    atomic_store_explicit(&t->park_state, 0, memory_order_relaxed);
    atomic_store_explicit(&t->woke, 0, memory_order_relaxed);
    atomic_store_explicit(&t->wshard, S, memory_order_relaxed);
    shard_link(S, t);
    atomic_store_explicit(&t->wkind, kind, memory_order_release);
}
// Try to claim timeout under S_orig->mu. Returns 1 if unlinked (caller returns R_TIMEOUT),
// or 0 if already woken or requeued by 0x1D (caller MUST wait infinitely for park_state == 1).
static int try_claim_shard_timeout(thr_t *t, wait_shard_t *S_orig, int kind) {
    pthread_mutex_lock(&S_orig->mu);
    int claimed = 0;
    if (!atomic_load_explicit(&t->woke, memory_order_acquire) &&
        atomic_load_explicit(&t->wkind, memory_order_acquire) == kind &&
        atomic_load_explicit(&t->wshard, memory_order_acquire) == S_orig) {
        shard_unlink(S_orig, t);
        atomic_store_explicit(&t->wkind, 0, memory_order_release);
        atomic_store_explicit(&t->wshard, NULL, memory_order_release);
        claimed = 1;
    }
    pthread_mutex_unlock(&S_orig->mu);
    return claimed;
}
// Park a sharded waiter outside S->mu and outside G until woken or timed out.
static int64_t block_shard_park(thr_t *t, wait_shard_t *S_orig, int kind, int64_t ns, uint64_t t0) {
    hand_leave_shard(t);
    int det_wait = ns > 0 && dm_detclock_enabled();
    uint64_t guest_deadline = det_wait ? guest_ns() + (uint64_t)ns : 0;
    int timed = ns > 0;
    struct timespec dl;
    if (timed && !det_wait) {
        clock_gettime(WAIT_CLOCK, &dl);
        dl.tv_sec += ns / 1000000000; dl.tv_nsec += ns % 1000000000;
        if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
    }
    int timed_out = 0;
#if defined(__linux__)
    for (;;) {
        int st = atomic_load_explicit(&t->park_state, memory_order_acquire);
        if (st == 1) break;
        if (st == 3) {
            while (atomic_load_explicit(&t->park_state, memory_order_acquire) != 1) __asm__ volatile("yield");
            break;
        }
        if (det_wait && timed && guest_ns() >= guest_deadline) {
            if (try_claim_shard_timeout(t, S_orig, kind)) { timed_out = 1; break; }
            timed = 0; det_wait = 0;
            continue;
        }
        if (st == 0) {
            if (!atomic_compare_exchange_strong_explicit(&t->park_state, &st, 2, memory_order_acq_rel, memory_order_acquire))
                continue;
        }
        long rc;
        if (timed && !det_wait)
            rc = syscall(SYS_futex, (uint32_t *)&t->park_state, FUTEX_WAIT_BITSET_PRIVATE, 2, &dl, NULL, FUTEX_BITSET_MATCH_ANY);
        else
            rc = syscall(SYS_futex, (uint32_t *)&t->park_state, FUTEX_WAIT_PRIVATE, 2, NULL, NULL, 0);
        int err = (rc < 0) ? errno : 0;
        st = atomic_load_explicit(&t->park_state, memory_order_acquire);
        if (st == 1) break;
        if (st == 3) {
            while (atomic_load_explicit(&t->park_state, memory_order_acquire) != 1) __asm__ volatile("yield");
            break;
        }
        if (timed && ((det_wait && guest_ns() >= guest_deadline) || (!det_wait && err == ETIMEDOUT))) {
            if (try_claim_shard_timeout(t, S_orig, kind)) { timed_out = 1; break; }
            timed = 0; det_wait = 0;   // already woken or requeued by 0x1D: wait infinitely for park_state == 1
        }
    }
#else
    for (;;) {
        pthread_mutex_lock(&t->park_mu);
        int rc = 0;
        while (atomic_load_explicit(&t->park_state, memory_order_acquire) == 0) {
            if (det_wait && timed && guest_ns() >= guest_deadline) { rc = ETIMEDOUT; break; }
            rc = (timed && !det_wait) ? pthread_cond_timedwait(&t->park_cv, &t->park_mu, &dl)
                                      : pthread_cond_wait(&t->park_cv, &t->park_mu);
            if (timed && ((det_wait && guest_ns() >= guest_deadline) || (!det_wait && rc == ETIMEDOUT))) {
                rc = ETIMEDOUT; break;
            }
        }
        int woken = atomic_load_explicit(&t->park_state, memory_order_acquire) == 1;
        pthread_mutex_unlock(&t->park_mu);
        if (woken) break;
        if (timed && rc == ETIMEDOUT) {
            if (try_claim_shard_timeout(t, S_orig, kind)) { timed_out = 1; break; }
            timed = 0; det_wait = 0;   // already woken or requeued by 0x1D: re-enter infinite wait until park_state == 1
        }
    }
#endif
    int64_t r = timed_out ? R_TIMEOUT : t->wres;
    gw_record_done(t, kind, t0, 0);
    return r;
}

// ---------- Locks ----------
static uint64_t g_lock_spin_ns;
static int g_lock_spin_stats;
enum { LS_CALLS, LS_SLEPT, LS_SPINS, LS_HITS, LS_STOPPED, LS_TIMEOUTS, LS_NS, LS_N };
static uint64_t g_lock_counts[LS_N];   // protected by G
static void lock_spin_init(void) {
    const char *e = getenv("DM_LOCK_SPIN");
    g_lock_spin_stats = e != NULL;
    long us = e ? strtol(e, NULL, 10) : 0;
    if (us > 200) us = 200;
    g_lock_spin_ns = us > 0 ? (uint64_t)us * 1000 : 0;
    if (g_lock_spin_ns) LOG("ArbitrateLock spin: up to %ld µs while the owner runs (DM_LOCK_SPIN)", us);
}
static void lock_spin_log(uint64_t now) {   // holding G
    static uint64_t since, last[LS_N];
    if (!since) since = now;
    if (now - since < 10000000000ull) return;
    uint64_t d[LS_N];
    for (int i = 0; i < LS_N; i++) d[i] = g_lock_counts[i] - last[i];
    double seconds = (now - since) / 1e9;
    memcpy(last, g_lock_counts, sizeof last);
    since = now;
    pthread_mutex_unlock(&G);   // log I/O must not hold up the owner's unlock
    LOG("[lockspin] %.1f s: %llu ArbitrateLock calls, %llu slept, %llu spins (%llu word changed, %llu owner stopped, %llu timed out), %.1f ms spinning",
        seconds, (unsigned long long)d[LS_CALLS], (unsigned long long)d[LS_SLEPT], (unsigned long long)d[LS_SPINS],
        (unsigned long long)d[LS_HITS], (unsigned long long)d[LS_STOPPED], (unsigned long long)d[LS_TIMEOUTS], d[LS_NS] / 1e6);
    pthread_mutex_lock(&G);
}
static inline uint32_t ld32(uint64_t a) { return __atomic_load_n((uint32_t *)a, __ATOMIC_SEQ_CST); }
static inline uint64_t ld64(uint64_t a) { return __atomic_load_n((uint64_t *)a, __ATOMIC_SEQ_CST); }
static inline void st32(uint64_t a, uint32_t v) { __atomic_store_n((uint32_t *)a, v, __ATOMIC_SEQ_CST); }
static inline int cas32(uint64_t a, uint32_t *exp, uint32_t v) { return __atomic_compare_exchange_n((uint32_t *)a, exp, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }

// Holding G. A mutex is tagged with its owner's handle. An owner executing a host call can still unlock.
static uint64_t running_lock_owner(uint32_t tag, thr_t *self) {
    thr_t *owner = h_peek(tag, O_THREAD);
    if (!owner || owner->exited || owner == self || !owner->entered || owner->wkind || owner->sleeping || owner->native_wait || (owner->pause_req && !owner->world)) return 0;
    return owner->id;
}

// Enter and leave holding G. Drop it while polling so the owner can unlock.
// Only the guest word and the owner's stable ID survive across those intervals.
static int lock_spin(thr_t *self, uint32_t tag, uint64_t addr) {
    if (self->spin_skip_addr == addr) {
        self->spin_skip_addr = 0;
        if (now_ns() - self->spin_hit_ns < 1000000) return 0;
    }
    uint32_t want = tag | WAITERS_BIT;
    if (ld32(addr) != want) return 0;
    uint64_t id = running_lock_owner(tag, self);
    if (!id) return 0;
    g_lock_counts[LS_SPINS]++;
    uint64_t start = now_ns(), now = start;
    int end;
    for (;;) {
        uint64_t checked = now;
        pthread_mutex_unlock(&G);
        int changed = 0;
        for (unsigned i = 1; ; i++) {
            if (__atomic_load_n((uint32_t *)addr, __ATOMIC_ACQUIRE) != want) { changed = 1; break; }
#if defined(__x86_64__)
            __asm__ volatile("pause");
#else
            __asm__ volatile("yield");
#endif
            if (i % 32 == 0) {
                now = now_ns();
                if (now - start >= g_lock_spin_ns || now - checked >= 4000) break;
            }
        }
        pthread_mutex_lock(&G);
        now = now_ns();
        if (changed || ld32(addr) != want) {
            self->spin_skip_addr = addr;
            self->spin_hit_ns = now;
            end = LS_HITS;
            break;
        }
        if (now - start >= g_lock_spin_ns) { end = LS_TIMEOUTS; break; }
        if (running_lock_owner(tag, self) != id) { end = LS_STOPPED; break; }
    }
    g_lock_counts[end]++;
    g_lock_counts[LS_NS] += now - start;
    return end == LS_HITS;
}

static int lock_spin_should_wait(thr_t *t, uint32_t tag, uint64_t addr) {
    g_lock_counts[LS_CALLS]++;
    lock_spin_log(now_ns());
    if (g_lock_spin_ns && lock_spin(t, tag, addr)) return 0;
    int wait = ld32(addr) == (tag | WAITERS_BIT);
    g_lock_counts[LS_SLEPT] += wait;
    return wait;
}

// Release the lock at addr: hand it to the first thread waiting on it, or clear it to zero (holding S->mu).
// Returns the handed-off waiter (if any); caller MUST call finish_wake_shard(w) after unlocking S->mu.
static thr_t *lock_handoff_shard(wait_shard_t *S, uint64_t addr) {
    thr_t *w = shard_pick(S, 1, addr); int more = 0;
    if (!w) { st32(addr, 0); return NULL; }
    for (thr_t *t = S->wait; t; t = t->next)
        if (t != w && atomic_load_explicit(&t->wkind, memory_order_relaxed) == 1 &&
            atomic_load_explicit(&t->waddr, memory_order_relaxed) == addr) { more = 1; break; }
    st32(addr, w->wtag | (more ? WAITERS_BIT : 0));
    prepare_wake_shard(S, w, 0);
    return w;
}
// Make t take the lock at addr: if free, it gets it directly and *wake_out = 1, otherwise set the waiters bit and enqueue into S_lock (holding S_lock->mu; t was already unlinked from S_key with wshard == WS_MOVING).
// A word whose owner handle names no thread: Horizon sets the bit and ends the wait with InvalidState, as nobody would ever hand the lock over. Returns that word, else 0.
static uint32_t lock_acquire_for_shard(wait_shard_t *S_lock, thr_t *t, uint64_t addr, uint32_t tag, int *wake_out) {
    *wake_out = 0;
    uint32_t v = ld32(addr);
    for (;;) {
        if (v == 0) {
            if (cas32(addr, &v, tag)) {
                thr_t *self = pthread_getspecific(g_keythr);
                atomic_store_explicit(&t->woke_by, self ? self->handle : 0, memory_order_relaxed);
                if (self) self->nmade++;
                atomic_store_explicit(&t->wkind, 0, memory_order_release);
                atomic_store_explicit(&t->wshard, NULL, memory_order_release);
                t->wres = 0;
                atomic_store_explicit(&t->woke, 1, memory_order_release);
                *wake_out = 1;
                return 0;
            }
            continue;
        }
        if (cas32(addr, &v, v | WAITERS_BIT)) break;
    }
    if (!h_is_thread(v & ~WAITERS_BIT)) {   // (without that bit it is never the current thread's pseudo handle)
        thr_t *self = pthread_getspecific(g_keythr);
        atomic_store_explicit(&t->woke_by, self ? self->handle : 0, memory_order_relaxed);
        if (self) self->nmade++;
        atomic_store_explicit(&t->wkind, 0, memory_order_release);
        atomic_store_explicit(&t->wshard, NULL, memory_order_release);
        t->wres = R_BAD_STATE;
        atomic_store_explicit(&t->woke, 1, memory_order_release);
        *wake_out = 1;
        return v;
    }
    atomic_store_explicit(&t->waddr, addr, memory_order_relaxed);
    t->wtag = tag;
    atomic_store_explicit(&t->wshard, S_lock, memory_order_relaxed);
    shard_link(S_lock, t);   // The kernel inserts it anew into the lock owner's wait queue: at equal priority it goes after the existing lock waiters
    atomic_store_explicit(&t->wkind, 1, memory_order_release);
    { thr_t *self = pthread_getspecific(g_keythr); if (self) self->nmade++; }   // a waiter moved to the mutex's queue counts in the signaller's SVC history too
    return 0;
}
// A lock word that names no thread, met by an SVC (called without G): the first eight are logged with who met it
static void lock_owner_red(const char *svc, uint64_t addr, uint32_t word, uint32_t waiter, uint64_t lr, const char *answer) {
    static _Atomic int n;
    if (atomic_load_explicit(&n, memory_order_relaxed) >= 8 || atomic_fetch_add_explicit(&n, 1, memory_order_relaxed) >= 8) return;
    module_t *m = module_of((void *)lr);
    LOG("[RED] %s: the lock word %#x at %#llx names no thread: thread %#x gets %s, as on Horizon (called from %s+%#llx)", svc, word, (unsigned long long)addr, waiter, answer,
        m ? m->name : "?", (unsigned long long)(m ? lr - (uint64_t)m->base : lr));
}

// ---------- Threads ----------
extern void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp);   // entry.S
uint32_t (*dm_thread_tick_fn)(void);   // Gets the current game tick; registered when diag.c initializes (unit tests do not register it, the tick number is recorded as 0)
void crash_thread_init(void);
void guest_thread_init(void);   // thread.c: the single place that sets the per-thread TSD slots (x18, TLS, TLR)
void guest_thread_set_handle(uint32_t handle);   // thread.c: the thread's handle in its TLR (SDK 22)
void guest_gate_stack(int own_stack);   // thread.c: the thread's gate slot and the stack its SVCs run on
// Switch priority → QoS class (DM_QOS_MAP=1; on by default on Android, where Ocarina of Time ran with it since 1.3.4; off elsewhere). Otherwise every guest thread runs at user-interactive
// whatever its priority, and the performance controller keeps all of them on fast cores at high clocks. Bands: priority <= e1 (the main thread is 44) user-interactive, <= e2 user-initiated,
// above that utility; DM_QOS_EDGES=e1,e2 moves them (default 44,59; on Android also while the game runs, vka_worker.c). 44,44 puts every thread the game itself ranks behind its main thread
// (loading, decompression) behind the threads that make the frame, as a console does; the ones that present or feed the sound keep user-initiated (dm_host_helper_qos)
enum { QOS_E1 = 44, QOS_E2 = 59 };
static int g_qos_map, g_qos_e1 = QOS_E1, g_qos_e2 = QOS_E2;   // the edges: under G once a second guest thread exists
void dm_qos_edges(const char *e) {   // "e1,e2"; NULL, empty or malformed: the default. Each thread takes its new class at its next SVC
    int e1 = QOS_E1, e2 = QOS_E2, n = 0, behind = 0;
    if (e && *e && (sscanf(e, "%d,%d", &e1, &e2) != 2 || e1 > e2)) { LOG("[RED] DM_QOS_EDGES=%s: not two rising priorities, %d,%d instead", e, QOS_E1, QOS_E2); e1 = QOS_E1; e2 = QOS_E2; }
    pthread_mutex_lock(&G);
    int changed = e1 != g_qos_e1 || e2 != g_qos_e2;
    g_qos_e1 = e1; g_qos_e2 = e2;
    if (changed) for (thr_t *t = g_all; t; t = t->all) if (!t->exited) { n++; behind += t->prio > e2 && !t->qos_min; atomic_store(&t->qos_pending, 1); }
    pthread_mutex_unlock(&G);
    if (changed && g_qos_map) LOG("DM_QOS_EDGES=%d,%d: %d of %d game threads now behind the others", e1, e2, behind, n);
}
static void qos_map_init(void) {
    const char *e = getenv("DM_QOS_MAP"); g_qos_map = e && atoi(e);
#ifdef __ANDROID__
    if (!e || !*e) g_qos_map = 1;
#endif
    dm_qos_edges(getenv("DM_QOS_EDGES"));
    if (g_qos_map) LOG("DM_QOS_MAP=1: guest threads get QoS by priority (≤%d interactive, ≤%d user-initiated, the rest utility)", g_qos_e1, g_qos_e2);
}
int dm_qos_map_on(void) { return g_qos_map; }
static plat_qos_t prio_qos(int prio) {
    if (!g_qos_map) return PLAT_QOS_USER_INTERACTIVE;
    return prio <= g_qos_e1 ? PLAT_QOS_USER_INTERACTIVE : prio <= g_qos_e2 ? PLAT_QOS_USER_INITIATED : PLAT_QOS_UTILITY;
}
static void qos_apply(thr_t *t) {   // on the thread itself, holding G (prio and qos are shared with scheduler readers)
    plat_qos_t q = prio_qos(t->prio); if ((uint32_t)q < t->qos_min) q = (plat_qos_t)t->qos_min;
    if ((uint32_t)q != t->qos && !plat_qos_set_self(q)) t->qos = (uint32_t)q;
}
// A host helper thread (audio notify / silent sink, vsync, movie decode) created from a guest thread inherits that thread's class; under DM_QOS_MAP it sets its own instead.
// On one of the game's own threads: from now on at least this class, whatever the priority the game gave it (the thread that presents is Ocarina of Time's priority 45, a sound thread often 59)
void dm_host_helper_qos(plat_qos_t q) {
    if (!g_qos_map) return;
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t) { plat_qos_set_self(q); return; }
    if (t->qos_min >= (uint32_t)q) return;   // written by the thread itself only
    pthread_mutex_lock(&G); t->qos_min = (uint32_t)q; qos_apply(t); pthread_mutex_unlock(&G);
}
int dm_guest_pinned(int *tid, int *core, int *prio, int cap) {
    int n = 0;
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t && n < cap; t = t->all)
        if (t->entered && !t->exited && !t->host_owned && t->mport && t->mask && !(t->mask & (t->mask - 1))) { tid[n] = (int)t->mport; prio[n] = t->prio; core[n++] = __builtin_ctzll(t->mask); }
    pthread_mutex_unlock(&G);
    return n;
}
// The threads DM_VK_LEAD_NICE puts ahead of the other cores' workers (vka_worker.c lead_nice: Switch core 0 only, this priority or better); -1: none. While one waits for a lock its owner goes ahead too
static _Atomic int g_lead_prio = -1;
void dm_lead_locks(int prio) { atomic_store_explicit(&g_lead_prio, prio, memory_order_release); }
static int leads(const thr_t *t) {
    int lp = atomic_load_explicit(&g_lead_prio, memory_order_acquire);
    return atomic_load_explicit(&t->mask, memory_order_relaxed) == 1 &&
           atomic_load_explicit(&t->prio, memory_order_relaxed) <= lp;
}
static const char *thr_name(thr_t *t, char *buf, size_t n);
static void thr_try_free(thr_t *t);
static void *thread_main(void *p) {
    thr_t *t = p;
    pthread_setspecific(g_keythr, t);
    // CreateThread may already have linked t into g_all: readers and SetThreadPriority hold G.
    pthread_mutex_lock(&G);
    plat_qos_set_self(prio_qos(t->prio));
    t->qos = (uint32_t)plat_qos_of(pthread_self());
    t->mport = plat_thread_of(pthread_self()); t->host_work = &dm_host_work;
    pthread_mutex_unlock(&G);
    crash_thread_init();
    guest_thread_init(); guest_thread_set_handle(t->handle); t->arm32 = arm32_thread_ctx();
    guest_gate_stack(1);   // the guest runs on its own stack from dm_thread_enter on: this pthread's stack below this frame is where its SVCs run
    pthread_mutex_lock(&G);
    while (!t->started && !t->closed) pthread_cond_wait(&t->cv, &G);
    if (!t->started) {
        // Close won. Retire the pthread without running guest code or signalling
        // a guest exit to an outstanding wait. A successful start still runs.
        t->exited = 1;
        pthread_setspecific(g_keythr, NULL);
        thr_try_free(t);
        pthread_mutex_unlock(&G);
        return NULL;
    }
    t->entered = 1; pthread_mutex_unlock(&G);
    // The guest has named the thread before StartThread. Use the full name before the platform truncates it.
    char nb[48], hn[64];
    const char *name = thr_name(t, nb, sizeof nb);
    t->short_yield = g_oot_short_yield == 1 && (!strncmp(name, "BaseProcExecutor", sizeof "BaseProcExecutor" - 1) ||
                                         !strncmp(name, "ModuleSystemWorker", sizeof "ModuleSystemWorker" - 1));
    snprintf(hn, sizeof hn, "%#x %s", t->handle, name);
    plat_thread_set_name(hn);
#ifdef __aarch64__
    __asm__ volatile("msr fpcr, %0\n\tmsr fpsr, %1" :: "r"((uint64_t)t->init_fpcr), "r"((uint64_t)t->init_fpsr));
#endif
    if (g_is_arm32) { arm32_thread_run(t->entry, t->arg, t->stack_top); die("guest thread entry returned"); }
    dm_thread_enter(t->entry, t->arg, t->stack_top);   // Does not return: the guest must exit through ExitThread
    die("guest thread entry returned");
}
static void thr_destroy(thr_t *t) {
#if !defined(__linux__)
    if (t->park_inited) { pthread_cond_destroy(&t->park_cv); pthread_mutex_destroy(&t->park_mu); }
#endif
    pthread_cond_destroy(&t->cv); pthread_cond_destroy(&t->pcv); free(t);
}
static void thr_try_free(thr_t *t) {   // Holding G
    if (!t->closed || !atomic_load_explicit(&t->exited, memory_order_relaxed) || t->refs) return;
    for (thr_t **p = &g_all; *p; p = &(*p)->all) if (*p == t) { *p = t->all; break; }
    int cleared_start = 0;
    for (thr_t *u = g_all; u; u = u->all)   // no handoff entry may point at the freed object (note_runnable reads the waker's epoch)
    {
        int nh = atomic_load_explicit(&u->nhand, memory_order_relaxed);
        for (int i = 0; i < nh; ) if (u->hand[i].by == t) u->hand[i] = u->hand[--nh]; else i++;
        atomic_store_explicit(&u->nhand, nh, memory_order_release);
        if (u->start_by == t) { u->start_by = NULL; atomic_store_explicit(&u->start_by_flag, 0, memory_order_release); cleared_start = 1; }
    }
    if (cleared_start) hand_notify_locked();
    thr_destroy(t);
}
static void wake_sync_waiters(sync_node_t **head);
static void thread_exit(thr_t *t) {
    t->exit_ns = now_ns(); t->exit_tick = dm_thread_tick_fn ? dm_thread_tick_fn() : 0;
    // No logging here: the exit happens on the guest thread's own stack (some are only a dozen or so KiB), and a printf with floating point would blow the stack (real-device smoke test: SIGBUS when LibcurlResolver exits, backtrace fprintf → __dtoa). Only the time is recorded, and it is printed later in the state dump
    pthread_mutex_lock(&G);
    atomic_store_explicit(&t->exited, 1, memory_order_release);
    if (atomic_load_explicit(&t->pause_req, memory_order_relaxed)) pthread_cond_broadcast(&t->pcv);
    wake_sync_waiters(&t->sync_waiters);
    hand_notify_locked();
    pthread_setspecific(g_keythr, NULL);
    thr_try_free(t);
    pthread_mutex_unlock(&G);
    pthread_exit(NULL);
}
void dm_thread_returned(void) { die("guest thread entry function returned (Horizon requires ExitThread)"); }

// IL2CPP's Boehm garbage collector stops the world: SetThreadActivity(handle, paused) on each thread, GetThreadContext3 to read registers for roots, scan the stack, then resume. Both used to be placeholders that reported success:
// threads kept running and the context was empty, so the collector missed pointers held only in registers and freed objects still in use (finalizers releasing native resources with them). They now really stop, as on Horizon:
//   · inside an SVC (the gate frame holds every register): stopped at once, context = the gate frame; if still paused when the SVC returns, the thread waits at the exit for the resume;
//   · running guest code: send SIGUSR2; the handler saves the ucontext and waits there for the resume (guest code holds no host locks, so the handler may take G);
//   · inside host code (HLE functions etc.): the handler does not stop it; the requester resends every 100 µs until the thread is back in guest code or enters an SVC.
module_t *module_of(const void *p);
// Game code outside the modules: a companion's helper code (its load plan, the companion runtime's load_plan_helper.cpp), which a patched call of the game runs on the
// game's own thread, in pages beside main that belong to no module. A thread in it holds no host lock and stops there as in game code; without this the pause signal took it
// for one in host code, and a stop asked for while the helper waited (for one of the game's locks, say) never completed. One range, set once before any thread can be in it
static _Atomic uint64_t g_xcode_lo, g_xcode_hi;
void dm_guest_code_range(uint64_t lo, uint64_t hi) { atomic_store(&g_xcode_hi, hi); atomic_store(&g_xcode_lo, lo); }
static int guest_code_extra(uint64_t pc) { uint64_t lo = atomic_load(&g_xcode_lo); return lo && pc >= lo && pc < atomic_load(&g_xcode_hi); }
#ifndef DM_TEST_SUSPENDED
__attribute__((weak)) int dm_guest_suspended(void) { return 0; }   // hle_os.c's; most unit tests link this file without it
#endif
static _Atomic unsigned g_suspend_round;   // dm_guest_suspend_threads: one per suspend and per resume
static int suspended_here(void) { return dm_guest_suspended() && !atomic_load(&dm_host_work); }   // host work (a submit or present under way) is never stopped by a suspend
static void on_pause_sig(int sig, siginfo_t *si, void *uc_) {
    (void)sig; (void)si;
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t || (!atomic_load(&t->pause_req) && !suspended_here()) || atomic_load(&t->svc_regs)) return;
    ucontext_t *uc = uc_;
    if (!module_of((void *)PLAT_UC_PC(uc)) && !guest_code_extra(PLAT_UC_PC(uc)) && !arm32_in_code(PLAT_UC_PC(uc))) return;   // in host code: do not stop; the requester resends
    pthread_mutex_lock(&G);
    if (t->pause_req || suspended_here()) {
        for (int i = 0; i < 29; i++) t->ctx_x[i] = PLAT_UC_X(uc, i);
        // x18 is the Apple platform register: the rewriter keeps the guest's x18 in its thread slot (patch_nso.py K18), and compiled game code may hold an object pointer there,
        // which a collector scanning this context (IL2CPP's, through GetThreadContext3) would otherwise not see. The rewriter's x18 sequences also park two registers up to 24 bytes
        // below sp for a few instructions, so the reported sp is 32 bytes lower: the collector scans the stack upward from it, and a few extra words cost a conservative scan nothing
        t->ctx_x[18] = (uint64_t)(uintptr_t)dm_slot_get(18);
        t->ctx_fp = PLAT_UC_FP(uc); t->ctx_lr = PLAT_UC_LR(uc);
        t->ctx_sp = PLAT_UC_SP(uc) - 32; t->ctx_pc = PLAT_UC_PC(uc); t->ctx_pstate = (uint32_t)PLAT_UC_CPSR(uc);
        memcpy(t->ctx_v, PLAT_UC_V(uc), sizeof t->ctx_v); t->ctx_fpcr = PLAT_UC_FPCR(uc); t->ctx_fpsr = PLAT_UC_FPSR(uc);
        t->ctx_ok = 1; t->paused = 1; pthread_cond_broadcast(&t->pcv);
        while (t->pause_req || suspended_here()) pthread_cond_wait(&t->pcv, &G);
        t->paused = 0; t->ctx_ok = 0;
    }
    pthread_mutex_unlock(&G);
}
// called by the gate on SVC entry / exit (gate_dispatch in hle.c)
void thr_svc_enter(uint64_t *regs, uint64_t pc) {
    thr_t *t = pthread_getspecific(g_keythr); if (!t) return;
    t->svc_pc = pc; t->svc_x18 = (uint64_t)(uintptr_t)dm_slot_get(18); atomic_store(&t->svc_regs, regs); atomic_fetch_or(&t->svc_state, 1);
    if (atomic_load_explicit(&t->qos_pending, memory_order_relaxed) && atomic_exchange(&t->qos_pending, 0)) {
        pthread_mutex_lock(&G); qos_apply(t); pthread_mutex_unlock(&G);
    }
    if (atomic_load(&t->pause_req)) { pthread_mutex_lock(&G); if (t->pause_req && !t->paused) { t->paused = 1; pthread_cond_broadcast(&t->pcv); } pthread_mutex_unlock(&G); }
}
void thr_svc_leave(void) {
    thr_t *t = pthread_getspecific(g_keythr); if (!t) return;
    int in = 1; if (atomic_compare_exchange_strong(&t->svc_state, &in, 0)) { atomic_store(&t->svc_regs, NULL); return; }   // no pause requested: G is not needed (every other thread's SVC takes it)
    pthread_mutex_lock(&G);
    while (t->pause_req) { t->paused = 1; pthread_cond_broadcast(&t->pcv); pthread_cond_wait(&t->pcv, &G); }
    t->paused = 0; atomic_fetch_and(&t->svc_state, ~1); atomic_store(&t->svc_regs, NULL);
    pthread_mutex_unlock(&G);
}
static void pause_install(void) {
    struct sigaction sa = {.sa_sigaction = on_pause_sig, .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, NULL);
}
// The suspended application (hle_os.c dm_guest_suspend): a thread that computes in a loop never comes to an SVC, spin gate or sleep, where the others stop. EVERSPACE, sent to the
// background while it loaded, kept a core busy for as long as it was away (Pixel 9 Pro). The console stops every thread wherever it is; here what still runs in game code half a
// second later is held in the pause signal's handler until the suspend ends. Asked again with growing pauses, for threads that were in host code
// ponytail: 8 rounds, two minutes; go on for as long as the suspend lasts if a game is found that needs it
static void *suspend_rest(void *arg) {
    unsigned round = (unsigned)(uintptr_t)arg;
    for (int i = 0; i < 8; i++) {
        for (uint64_t end = now_ns() + (500000000ull << i); now_ns() < end; ) {
            struct timespec ts = {0, 100000000}; nanosleep(&ts, 0);
            if (atomic_load(&g_suspend_round) != round) return NULL;
        }
        for (int k = 0, left = 1; left && k < 50; k++) {   // a loop that also calls host functions is in game code only part of the time
            left = 0; pthread_mutex_lock(&G);
            if (atomic_load(&g_suspend_round) == round && dm_guest_suspended())
                for (thr_t *t = g_all; t; t = t->all)
                    if (t->started && !t->exited && !t->host_owned && !t->paused && !t->native_wait && !atomic_load(&t->svc_regs)) { left = 1; pthread_kill(t->pt, SIGUSR2); }
            pthread_mutex_unlock(&G);
            struct timespec ts = {0, 1000000}; nanosleep(&ts, 0);
        }
    }
    return NULL;
}
void dm_guest_suspend_threads(int on) {   // after dm_guest_suspended() has its new value
    unsigned round = atomic_fetch_add(&g_suspend_round, 1) + 1;
    if (on) {
        static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, pause_install);
        pthread_t th; int e = pthread_create(&th, NULL, suspend_rest, (void *)(uintptr_t)round);
        if (e) LOG("[RED] suspend: no thread to hold what still runs (error %d)", e); else pthread_detach(th);
        return;
    }
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t; t = t->all) pthread_cond_broadcast(&t->pcv);
    pthread_mutex_unlock(&G);
}
// Every game thread stopped, for a companion's writes "with the guest stopped" (dm/host/companion.c: a package's write batch, its load plan's code patches, which must not
// run beside the game). Built on the pause above (SetThreadActivity), so a stopped thread is where that leaves it:
//   - in game code (or a companion helper's), between two instructions, held in the pause signal's handler: it holds no host lock;
//   - inside an SVC: it may still finish the SVC's host work, but cannot return to game code (thr_svc_leave needs G, which the caller of dm_guest_stop_all holds);
//   - in a native HLE wait: it cannot come back from it for the same reason (dm_thread_native_wait takes G).
// A thread in other host code is not stopped there: the signal is sent again every 100 us until it is back in game code or enters an SVC, as for SetThreadActivity. An SVC
// that copies into the game's memory without G (a file read into a game buffer) may still do so during the stop.
// Not stopped: the calling thread, threads the host made for itself (host_owned) and every host thread (audio output, GPU workers). A thread the game itself pauses is the
// game's: this waits for that pause to be complete like for its own, and does not resume it. Threads are looked at again on every pass, G being given up between passes.
// 0: all are stopped and G IS HELD until dm_guest_resume_all (the caller must not call anything that takes G); -1: not all stopped within timeout_ns; -2: another stop was
// under way for all of timeout_ns. After -1 and -2 every thread runs again and nothing is held. One stop at a time (g_world_mu)
static pthread_mutex_t g_world_mu = PTHREAD_MUTEX_INITIALIZER;
static void world_release(void) {   // holding G: the threads this stop paused run again
    for (thr_t *t = g_all; t; t = t->all) if (t->world) {
        // (paused of a thread held in the signal handler is the handler's to clear when it leaves)
        t->world = 0; if (!t->ctx_ok) t->paused = 0; atomic_store(&t->pause_req, 0); atomic_fetch_and(&t->svc_state, ~2); pthread_cond_broadcast(&t->pcv);
    }
}
int dm_guest_stop_all(uint64_t timeout_ns) {
    thr_t *me = pthread_getspecific(g_keythr);
    uint64_t t0 = now_ns();
    while (pthread_mutex_trylock(&g_world_mu)) {
        if (now_ns() - t0 >= timeout_ns) return -2;
        struct timespec ts = {0, 100000}; nanosleep(&ts, 0);
    }
    pthread_mutex_lock(&G);
    for (;;) {
        int pending = 0;
        for (thr_t *t = g_all; t; t = t->all) {
            if (t == me || !t->started || t->exited || t->host_owned) continue;
            if (!t->world && !atomic_load(&t->pause_req)) {   // not asked yet (also: started since the last pass)
                t->world = 1; atomic_store(&t->pause_req, 1);
                // Inside an SVC, or still in the handler of the stop before this one: stopped as far as game code goes
                t->paused = (atomic_fetch_or(&t->svc_state, 2) & 1) != 0 || t->ctx_ok;
            }
            // A native wait needs no signal: this stop holds G, so the thread cannot leave the wait for game code meanwhile
            if (!t->paused && !t->native_wait) { pending++; pthread_kill(t->pt, SIGUSR2); }
        }
        if (!pending) return 0;   // G and g_world_mu stay held
        if (now_ns() - t0 >= timeout_ns) break;
        pthread_mutex_unlock(&G);   // the handlers and the SVC gates need G to report
        { struct timespec ts = {0, 100000}; nanosleep(&ts, 0); }
        pthread_mutex_lock(&G);
    }
    world_release();
    pthread_mutex_unlock(&G); pthread_mutex_unlock(&g_world_mu);
    return -1;
}
void dm_guest_resume_all(void) { world_release(); pthread_mutex_unlock(&G); pthread_mutex_unlock(&g_world_mu); }
// Between dm_guest_stop_all and dm_guest_resume_all: how many game threads may be executing in [lo, hi) of code or come back into it, for a writer of several instructions
// there. Conservative: a thread counts when its pc, its link register, any of its general registers or any 8-byte word of its stack from the saved sp up lies in the range.
// A wrong hit costs the writer a retry; a miss would let a thread run half of an old sequence and half of a new one. A thread in a native wait is looked at from where
// nat_where put it (less 1 KiB); one of which nothing is known counts as inside. Threads the host made for itself run on and are not looked at
static int in_range(uint64_t v, uint64_t lo, uint64_t hi) { return v >= lo && v < hi; }
static int stack_in_range(uint64_t sp, uint64_t top, uint64_t lo, uint64_t hi) {
    // Read through the kernel page by page, ended by the first page that cannot be read: the thread may stand on a stack it was not created with (a game's fibers). To the
    // thread's own top when sp lies under it within 8 MB, else 1 MB up from sp
    sp &= ~7ull;
    uint64_t end = top > sp && top - sp <= (8ull << 20) ? top : sp + (1ull << 20), buf[512];
    for (uint64_t p = sp; p < end; ) {
        size_t n = 4096 - (size_t)(p & 4095); if (n > end - p) n = (size_t)(end - p);
        if (plat_mem_read(p, buf, n)) break;
        for (size_t i = 0; i + 8 <= n; i += 8) if (in_range(buf[i / 8], lo, hi)) return 1;
        p += n;
    }
    return 0;
}
int dm_guest_stopped_in(uint64_t lo, uint64_t hi) {
    thr_t *me = pthread_getspecific(g_keythr); int n = 0;
    for (thr_t *t = g_all; t; t = t->all) {
        if (t == me || !t->started || t->exited || t->host_owned) continue;
        const uint64_t *r = atomic_load(&t->svc_regs); int hit = 0; uint64_t sp = 0;
        if (r) { hit = in_range(t->svc_pc, lo, hi); for (int i = 0; i < 31 && !hit; i++) hit = in_range(r[i], lo, hi); sp = r[99]; }
        else if (t->ctx_ok) { hit = in_range(t->ctx_pc, lo, hi) || in_range(t->ctx_lr, lo, hi) || in_range(t->ctx_fp, lo, hi); for (int i = 0; i < 29 && !hit; i++) hit = in_range(t->ctx_x[i], lo, hi); sp = t->ctx_sp; }
        else if (t->native_wait && t->nat_sp) { hit = in_range(t->nat_lr, lo, hi); sp = t->nat_sp - 1024; }
        else hit = 1;
        if (!hit && sp) hit = stack_in_range(sp, t->stack_top, lo, hi);
        n += hit;
    }
    return n;
}
// Horizon svc::ThreadContext (arm64, 0x320 bytes)
typedef struct { uint64_t r[29], fp, lr, sp, pc; uint32_t pstate, pad; __uint128_t v[32]; uint32_t fpcr, fpsr; uint64_t tpidr; } hz_ctx_t;
_Static_assert(sizeof(hz_ctx_t) == 0x320, "ThreadContext");
static void ctx_fill(const thr_t *t, hz_ctx_t *o) {   // holding G, t is stopped
    memset(o, 0, sizeof *o);
    const uint64_t *r = atomic_load(&t->svc_regs);
    if (t->arm32) {   // r0 to r14 in the first fifteen places, as the kernel gives a 32-bit thread's (kern_k_thread_context.cpp). In translated code the guest's own address is not known: the return address
        for (int i = 0; i < 15; i++) o->r[i] = (uint32_t)(r ? t->arm32->r[i] : t->ctx_x[i]);
        o->pc = r ? (uint32_t)t->svc_pc : (uint32_t)o->r[14]; o->pstate = 0x10 | (r ? t->arm32->nzcv : t->ctx_pstate & 0xF0000000u);
        memcpy(o->v, r ? (const void *)t->arm32->v : t->ctx_v, sizeof t->arm32->v);
        o->fpcr = r ? (uint32_t)r[98] : t->ctx_fpcr; o->fpsr = r ? (uint32_t)r[97] : t->ctx_fpsr;
        return;
    }
    if (r) {   // gate frame: x0..x30 at +0, q0..q31 at +256, nzcv / fpsr / fpcr at +768 / +776 / +784, the gate block's sp at +792 (the guest's sp before the gate block's push less 16)
        for (int i = 0; i < 29; i++) o->r[i] = r[i];
        o->r[18] = t->svc_x18;   // the gate frame's x18 is the host's (see on_pause_sig)
        o->fp = r[29]; o->lr = r[30]; o->sp = r[99]; o->pc = t->svc_pc; o->pstate = (uint32_t)r[96];
        memcpy(o->v, r + 32, sizeof o->v); o->fpsr = (uint32_t)r[97]; o->fpcr = (uint32_t)r[98];
    } else if (t->ctx_ok) {
        memcpy(o->r, t->ctx_x, sizeof o->r); o->fp = t->ctx_fp; o->lr = t->ctx_lr; o->sp = t->ctx_sp; o->pc = t->ctx_pc; o->pstate = t->ctx_pstate;
        memcpy(o->v, t->ctx_v, sizeof o->v); o->fpcr = t->ctx_fpcr; o->fpsr = t->ctx_fpsr;
    }
}

// DM_HITCH_DUMP=<ms>[:<s>] (diagnostic): when no frame has been presented for <ms>, from <s> seconds after the start on, log every guest thread once per stall: priority, core and
// mask, what it waits on, its last SVC and call site, and where it is (pc, lr and the frame-pointer chain: up to 8 guest frames, the host frames above them; x0-x2 and x19-x25
// when it runs guest code), read with the thread suspended for a moment. At most 24 stalls per run. It found Breath of the Wild's job queue poll (patch_nso.py "Spin waits")
_Atomic uint64_t dm_present_ns;   // nvn_mtl.m present_enqueue (every graphics API): when the last present was made (host monotonic ns)
typedef struct {   // what one dump line needs, copied under G so that a thread that exits meanwhile is not read
    uint32_t handle, svc; int prio, core, rs, sleeping, host_work, wkind;
    uint64_t mask, waddr, wkey, lr;
    char name[48];
    int have, npc, guest;   // have: the registers were read; guest: pc is in a guest module
    uint64_t x[10], pc[24];   // x0-x2, x19-x25; the pc, the lr and the frame-pointer chain
} hitch_t;
// Holding G (thr_free and the exit flag need it, so no thread in the list is freed or leaves meanwhile). Between the suspend and the resume only mach calls and memory reads
// run: no malloc, no stdio, no dladdr (the suspended thread may hold their locks). The symbols are looked up after every thread runs again
static void hitch_grab(thr_t *t, hitch_t *h) {
    memset(h, 0, sizeof *h);
    h->handle = t->handle; h->svc = t->last_svc; h->prio = t->prio; h->core = t->core; h->mask = t->mask; h->wkind = t->wkind & 7; h->waddr = t->waddr; h->wkey = t->wkey;
    h->lr = t->last_lr; h->sleeping = t->sleeping; h->host_work = t->host_work && *t->host_work; h->rs = -1;
    char nb[48]; snprintf(h->name, sizeof h->name, "%s", thr_name(t, nb, sizeof nb));
    if (!t->mport) return;
    h->rs = plat_thread_run_state(t->mport);
    if (plat_thread_suspend(t->mport)) return;
    plat_regs_t st;
    if (!plat_thread_get_regs(t->mport, &st)) {
        uint64_t pc = st.pc, fp = st.fp;
        h->have = 1; h->guest = module_of((void *)pc) != NULL;
        h->x[0] = st.x[0]; h->x[1] = st.x[1]; h->x[2] = st.x[2]; for (int i = 19; i <= 25; i++) h->x[3 + i - 19] = st.x[i];
        h->pc[h->npc++] = pc; h->pc[h->npc++] = st.lr;
        while (h->npc < 24) {
            uint64_t fr[2]; if (!fp || plat_mem_read(fp, fr, 16)) break;
            h->pc[h->npc++] = fr[1]; fp = fr[0];
        }
    }
    plat_thread_resume(t->mport);
}
static void hitch_log(const hitch_t *h) {
    static const char *kinds[] = {"run", "mutex", "condvar", "address", "sync"};
    char w[900]; size_t q = 0, n = sizeof w; w[0] = 0;
    if (h->have) {
        if (h->guest) { q += (size_t)snprintf(w + q, n - q, " [x0=%#llx x1=%#llx x2=%#llx", (unsigned long long)h->x[0], (unsigned long long)h->x[1], (unsigned long long)h->x[2]);
            for (int i = 0; i < 7; i++) q += (size_t)snprintf(w + q, n - q, " x%d=%#llx", 19 + i, (unsigned long long)h->x[3 + i]);
            q += (size_t)snprintf(w + q, n - q, "]"); }
        for (int k = 0, g = 0; k < h->npc && g < 8 && q < n - 80; k++) {
            uint64_t a = h->pc[k]; module_t *m = module_of((void *)a); Dl_info di;
            if (m) { q += (size_t)snprintf(w + q, n - q, " %s+%#llx", m->name, (unsigned long long)(a - (uint64_t)m->base)); g++; }
            else if (k > 5) continue;
            else if (dladdr((void *)a, &di) && di.dli_sname) q += (size_t)snprintf(w + q, n - q, " %s", di.dli_sname);
            else q += (size_t)snprintf(w + q, n - q, " %#llx", (unsigned long long)a);
        }
    }
    module_t *m = module_of((void *)h->lr);
    LOG("  %#x '%s' prio %d core %d mask %#llx %s %#llx/%#llx%s%s state %d svc %#x lr=%s+%#llx at:%s", h->handle, h->name, h->prio, h->core, (unsigned long long)h->mask,
        kinds[h->wkind], (unsigned long long)h->waddr, (unsigned long long)h->wkey, h->sleeping ? " sleeping" : "", h->host_work ? " host-work" : "", h->rs, h->svc, m ? m->name : "?",
        (unsigned long long)(m ? h->lr - (uint64_t)m->base : h->lr), w);
}
static void *hitch_main(void *arg) {
    plat_thread_set_name("dm hitch dump");
    const char *e = arg; uint64_t lim = (uint64_t)atoi(e) * 1000000ull, seen = 0, skip = 0; int n = 0;
    if (strchr(e, ':')) skip = (uint64_t)atoi(strchr(e, ':') + 1) * 1000000000ull;
    extern uint64_t g_t0_ns;
    static hitch_t hs[256];
    while (n < 24) {
        { struct timespec ts = {0, 2000000}; nanosleep(&ts, 0); }
        uint64_t p = atomic_load(&dm_present_ns), now = now_ns();
        if (!p || p == seen || now - p < lim || now - g_t0_ns < skip) continue;
        seen = p; n++;
        LOG("hitch dump %d: no present for %.1f ms", n, (now - p) / 1e6);
        int nt = 0;
        pthread_mutex_lock(&G); for (thr_t *t = g_all; t && nt < 256; t = t->all) if (t->started && !t->exited) hitch_grab(t, &hs[nt++]); pthread_mutex_unlock(&G);
        for (int k = 0; k < nt; k++) hitch_log(&hs[k]);
        if (n <= 3) { void svc_thread_dump(void); svc_thread_dump(); }   // the guest stacks of the threads in an SVC and their last sync SVCs (who woke whom); the dump itself lengthens the hitch
    }
    return NULL;
}
static void hitch_init(void) {
    const char *e = getenv("DM_HITCH_DUMP"); if (!e || atoi(e) <= 0) return;
    pthread_t th; pthread_create(&th, NULL, hitch_main, (void *)e); pthread_detach(th);
    LOG("DM_HITCH_DUMP=%s: the guest threads are logged when no frame is presented for that many ms", e);
}
// Register the main thread and return its handle (passed to nnosInitialize as the main thread handle)
// The main thread's priority and core are the ones main.npdm gives it (DM_NPDM_MAIN=<priority>,<core>, from the launcher); that core is also the process's own, which a thread made with core -2 gets
static int g_process_core;
static uint64_t g_cores, g_prios;   // what main.npdm allows; 0: not known, then nothing is refused for it
static uint64_t env_mask(const char *name) { const char *e = getenv(name); return e ? strtoull(e, NULL, 0) : 0; }
static _Thread_local int t_host_spawn;   // this thread is making a thread of the host's (hle_guestthread.c)
void dm_thread_host_spawn(int on) { t_host_spawn = on; }
static uint32_t prio_check(int prio) { return prio < 0 || prio > 63 || (g_prios && !t_host_spawn && !(g_prios >> prio & 1)) ? R_BAD_PRIO : 0; }
static uint32_t core_check(int core) { return core < 0 || core > 7 || (g_cores && !(g_cores >> core & 1)) ? R_BAD_CORE : 0; }
static int main_thread_place(void) {   // returns the priority
    const char *off = getenv("DM_GAME_CORES");
    g_cores = off && *off == '0' ? 0 : env_mask("DM_NPDM_CORES"); if (g_cores > 0xff) g_cores = 0;
    g_prios = env_mask("DM_NPDM_PRIO"); if (g_prios & 0xf) g_prios = 0;
    const char *e = getenv("DM_NPDM_MAIN"); int prio, core, end = 0;
    if (!e || sscanf(e, "%d,%d%n", &prio, &core, &end) != 2 || e[end] || prio < 0 || prio > 63 || core < 0 || core > 7) { g_process_core = 0; return 44; }
    g_process_core = core; return prio;
}
uint32_t svc_thread_main_init(void) {
    pthread_key_create(&g_keythr, NULL);
    qos_map_init();
    lock_spin_init();
    const char *wait_trace = getenv("DM_GUEST_WAIT_TRACE");
    g_guest_wait_trace = wait_trace && atoi(wait_trace) != 0;
#ifdef __ANDROID__
    const char *short_yield = getenv("DM_OOT_SHORT_YIELD");
    g_oot_short_yield = short_yield && *short_yield ? atoi(short_yield) : 2;
#endif
    { const char *e = getenv("DM_PREEMPT"); g_core_preempt = e ? atoi(e) != 0 : DM_GAME_CORE_PREEMPT; }
    pause_install();
    hitch_init();
    thr_t *t = calloc(1, sizeof *t);
    t->short_yield = g_oot_short_yield == 1;
    wait_cv_init(&t->cv); wait_cv_init(&t->pcv);
    // Its affinity is its ideal core alone, as Horizon creates every thread (Mesosphere KThread::Initialize); it was 7, which a same-core handoff now takes for a thread that can run elsewhere (dm_yield_to_core_peers)
    t->started = t->entered = 1; t->prio = main_thread_place(); t->core = g_process_core; t->ideal = t->core; t->mask = 1ull << t->core; t->pt = pthread_self(); t->mport = plat_thread_of(t->pt); t->host_work = &dm_host_work;
    // The iOS boot pthread inherits default QoS. Apply the guest policy before
    // publishing the main thread, just as workers do before running guest code.
    qos_apply(t);
    t->qos = (uint32_t)plat_qos_of(pthread_self());
    pthread_mutex_lock(&G); t->handle = h_new(O_THREAD, t); t->id = g_next_id++; t->all = g_all; g_all = t; pthread_mutex_unlock(&G);
    pthread_setspecific(g_keythr, t);
    t->arm32 = arm32_thread_ctx();
    guest_thread_set_handle(t->handle);   // main.c ran guest_thread_init before this, and no guest code has run yet
    plat_thread_set_name("0x1001 main thread");
    LOGQ(boot, "main guest thread QoS %#x (priority %d, core %d)", t->qos, t->prio, t->core);
    return t->handle;
}

static uint64_t g_main_yield_n, g_main_yield_ns;   // Written only by the guest main thread; the diagnostic line reads it on the same thread
void dm_main_yield_stats(uint64_t *n, uint64_t *ns) { *n = g_main_yield_n; *ns = g_main_yield_ns; }
uint32_t dm_guest_work_qos(unsigned *count) {
    uint32_t qos = PLAT_QOS_UNSPECIFIED; unsigned n = 0;
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t; t = t->all) {
        if (t->handle == 0x1001) continue;
        if (!n) qos = t->qos; else if (qos != t->qos) qos = UINT32_MAX;
        n++;
    }
    pthread_mutex_unlock(&G);
    if (count) *count = n;
    return qos;
}

// ---------- Synchronization objects ----------
// A signal ends the wait under G. By the time the pthread runs again the
// event may have been cleared, or another object in the set signalled.
// O(waiters_on_object) per-object intrusive list instead of scanning all waiting threads.
static void wake_sync_waiters(sync_node_t **head) {
    while (*head) {
        sync_node_t *nd = *head;
        thr_t *w = nd->thr;
        w->widx = nd->idx;
        wake(w, 0);   // calls sync_nodes_unlink(w), removing all nodes of w (including nd)
    }
}

static int64_t now_mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000000000ll + ts.tv_nsec; }
// Resolve the entire set before testing for success. CloseHandle can reuse
// a slot as soon as we drop G, and the guest's handle array can change too.
// Keep the 64-entry arrays off the common SVC frame.
static __attribute__((noinline)) int64_t wait_sync(thr_t *t, const uint32_t *hs, int n, int64_t ns, int64_t deadline, int *index) {
    handle_snap_t objects[64];
    sync_node_t nodes[64];
    int idx = -1;
    for (int i = 0; i < n; i++) {
        uint32_t h = hs[i], k = h - 0x1000;
        handle_snap_t o;
        if (h == H_CUR_THREAD) o = (handle_snap_t){O_THREAD, t};
        else if (k && k < MAX_H) o = (handle_snap_t){atomic_load_explicit(&g_h[k].type, memory_order_relaxed), atomic_load_explicit(&g_h[k].obj, memory_order_relaxed)};
        else return R_BAD_HANDLE;
        if (o.type != O_THREAD && o.type != O_EVENT_R) return R_BAD_HANDLE;
        if (idx < 0 && (o.type == O_THREAD ? atomic_load_explicit(&((thr_t *)o.obj)->exited, memory_order_relaxed) : ((event_t *)o.obj)->signaled)) idx = i;
        objects[i] = o;
    }
    if (idx >= 0) { *index = idx; return 0; }
    if (!ns) return R_TIMEOUT;
    if (t->cancel) { t->cancel = 0; return R_CANCELLED; }
    int64_t left = ns < 0 ? -1 : deadline - (dm_detclock_enabled() ? (int64_t)guest_ns() : now_mono_ns());
    if (ns > 0 && left <= 0) return R_TIMEOUT;
    // Register in reverse index order so duplicate handles in hs[] always hit the lowest index first.
    for (int i = n - 1; i >= 0; i--) {
        if (objects[i].type == O_THREAD) {
            thr_t *w = objects[i].obj;
            w->refs++;
            sync_node_add(&w->sync_waiters, &nodes[i], t, i);
        } else {
            event_t *e = objects[i].obj;
            e->refs++;
            sync_node_add(&e->sync_waiters, &nodes[i], t, i);
        }
    }
    t->whs = hs; t->whn = n; t->objects = objects;
    t->sync_nodes = nodes; t->nsync_nodes = n;
    int64_t r = block(t, 4, left);
    sync_nodes_unlink(t);
    if (!r) *index = t->widx;
    t->whs = NULL; t->whn = 0; t->objects = NULL;
    for (int i = 0; i < n; i++) {
        if (objects[i].type == O_THREAD) {
            thr_t *w = objects[i].obj;
            if (!--w->refs) thr_try_free(w);
        } else {
            event_t *e = objects[i].obj;
            if (!--e->refs) free(e);
        }
    }
    return r;
}
void dm_guest_clock_advanced(void) {
    if (!dm_detclock_enabled()) return;
    pthread_mutex_lock(&G);
    for (thr_t *t = g_wait; t; t = t->next) if (atomic_load_explicit(&t->wkind, memory_order_relaxed)) pthread_cond_signal(&t->cv);
    pthread_mutex_unlock(&G);
    for (unsigned i = 0; i < WS_N; i++) {
        wait_shard_t *S = &g_wshard[i];
        pthread_mutex_lock(&S->mu);
        for (thr_t *t = S->wait; t; t = t->next) {
#if defined(__linux__)
            if (atomic_load_explicit(&t->park_state, memory_order_acquire) == 2)
                syscall(SYS_futex, (uint32_t *)&t->park_state, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
#else
            pthread_mutex_lock(&t->park_mu);
            pthread_cond_signal(&t->park_cv);
            pthread_mutex_unlock(&t->park_mu);
#endif
        }
        pthread_mutex_unlock(&S->mu);
    }
}

// Handle thread / synchronization SVCs; returns 1 = handled
static const char *thr_name(thr_t *t, char *nb, size_t n) {   // SDK ThreadType+0x1a0 = name pointer
    if (!t->arg) return t->handle == 0x1001 ? "main thread" : "?";
    uint64_t np = 0;
    if (plat_mem_read(t->arg + 0x1a0, &np, 8) || !np || plat_mem_read(np, nb, n - 1)) return "?";
    nb[n - 1] = 0; return nb;
}
static const char *const g_wkname[] = {"", "mutex", "condvar", "address", "sync"};
// The game keeps running during a frame stall dump. CloseHandle and ExitThread
// can reclaim a thread as soon as G is released. Keep only values for the log.
int svc_thread_stall_dump(void) {
    struct row {
        uint32_t handle;
        uint64_t id, addr, key, nsvc;
        int64_t cpu_us;
        const char *state;
        char name[48];
    };
    if (pthread_mutex_trylock(&G)) return 0;   // the stalled thread may hold G
    size_t n = 0;
    for (thr_t *t = g_all; t; t = t->all) n++;
    struct row *rows = calloc(n, sizeof *rows);
    if (rows) {
        size_t i = 0;
        for (thr_t *t = g_all; t && i < n; t = t->all) {   // (G keeps the list as counted; the bound states it)
            struct row *r = &rows[i++];
            r->id = t->id; r->handle = t->handle;
            r->state = t->exited ? "exited" : !t->entered ? "not entered" : t->wkind ? g_wkname[t->wkind] :
                       t->native_wait ? "native wait" : t->sleeping ? "sleeping" : t->pause_req ? "paused" : "running";
            if (t->wkind == 4) r->addr = (uintptr_t)t->whs;
            else if (t->wkind) r->addr = t->waddr;
            if (t->wkind == 2) r->key = t->wkey;
            char nb[48];
            snprintf(r->name, sizeof r->name, "%s", thr_name(t, nb, sizeof nb));
            r->cpu_us = t->mport && !t->exited ? plat_thread_cpu_us(t->mport) : -1;
            // The guest thread updates its counter outside G. Sample it through the kernel.
            plat_mem_read((uintptr_t)&t->nsvc, &r->nsvc, sizeof r->nsvc);
        }
    }
    pthread_mutex_unlock(&G);
    if (!rows && n) { LOG("stall: could not allocate thread snapshot"); return 1; }
    for (size_t i = 0; i < n; i++) {
        const struct row *r = &rows[i];
        LOG("thread %#x '%s' id %llu %s addr=%#llx key=%#llx CPU %lld us svc %llu", r->handle, r->name,
            (unsigned long long)r->id, r->state, (unsigned long long)r->addr, (unsigned long long)r->key,
            (long long)r->cpu_us, (unsigned long long)r->nsvc);
    }
    free(rows);
    return 1;
}
// The calling thread's time in guest waits since its last call (hle_nvn.c's [longframe] attribution): in all, the longest one, its kind and the name of the thread
// that ended it ("host" for a host thread's signal, "timeout" when none did); SleepThread's sleeps; native HLE waits (a service's blocking call). 0 = not a guest thread
int dm_guest_wait_take(uint64_t *total_ns, uint64_t *max_ns, uint64_t *sleep_ns, uint64_t *native_ns, char *what, size_t n) {
    thr_t *t = pthread_getspecific(g_keythr); if (!t) return 0;
    pthread_mutex_lock(&G);
    *total_ns = t->gw_ns; *max_ns = t->gw_max_ns; *sleep_ns = t->gsl_ns; *native_ns = t->gnat_ns; t->gsl_ns = t->gnat_ns = 0;
    if (n && t->gw_max_ns < 20000000ull) what[0] = 0;   // (only a long wait is named: the presenting thread calls this every frame)
    else if (n) {
        thr_t *by = t->gw_max_by ? h_peek(t->gw_max_by, O_THREAD) : NULL; char nb[48]; int k = t->gw_max_kind >= 0 && t->gw_max_kind <= 4 ? t->gw_max_kind : 0;
        if (!t->gw_max_ns) what[0] = 0;
        else if (by) snprintf(what, n, "%s, ended by %#x '%s'%s", g_wkname[k], by->handle, thr_name(by, nb, sizeof nb), t->gw_did);
        else snprintf(what, n, "%s, ended by %s", g_wkname[k], t->gw_max_by ? "an exited thread" : "a host thread or its timeout");
        if (t->gw_before_signal_ns) {
            size_t used = strlen(what);
            uint64_t lr = t->gw_signal_lr;
            module_t *m = module_of((void *)lr);
            snprintf(what + used, n - used, ", addr %#llx, signal caller %s+%#llx, before/after signal %.3f/%.3f ms",
                     (unsigned long long)t->gw_signal_addr, m ? m->name : "?",
                     (unsigned long long)(m ? lr - (uintptr_t)m->base : lr),
                     t->gw_before_signal_ns / 1e6, (t->gw_max_ns - t->gw_before_signal_ns) / 1e6);
        }
    }
    t->gw_takes = 1; t->gw_did[0] = 0;
    t->gw_ns = t->gw_max_ns = t->gw_before_signal_ns = 0; t->gw_max_by = 0; t->gw_max_kind = 0;
    pthread_mutex_unlock(&G);
    return 1;
}
// All live guest threads (used by the sampler DM_SAMPLE=ms:*): fill the pthreads into out, return the count
int thr_list(pthread_t *out, int max) {
    int n = 0;
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t && n < max; t = t->all) if (!t->exited && t->started) out[n++] = t->pt;
    pthread_mutex_unlock(&G);
    return n;
}
// Soak readings (DM_SOAK): handle table usage, live guest threads, total thread objects (including exited but not yet freed)
void thr_counts(int *handles, int *live, int *objs) {
    int nh = 0, nl = 0, no = 0;
    pthread_mutex_lock(&G);
    for (int i = 1; i < MAX_H; i++) nh += g_h[i].type != O_FREE;
    for (thr_t *t = g_all; t; t = t->all) { no++; nl += t->started && !t->exited; }
    pthread_mutex_unlock(&G);
    *handles = nh; *live = nl; *objs = no;
}
// The game's threads that hold a slot of the process's thread resource limit, as Horizon counts them: created (started or not) and not yet exited (GetInfo FreeThreadCount, hle_svc.c).
// Guest threads the host spawns for itself are not the game's
int thr_limit_used(void) {
    int n = 0;
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t; t = t->all) n += !t->exited && !t->host_owned;
    pthread_mutex_unlock(&G);
    return n;
}
// Get the guest thread name by pthread (used by per-thread CPU sampling DM_THRCPU, memstat.m): returns 0 if not a guest thread
int thr_name_of(pthread_t pt, char *out, size_t n) {
    int ok = 0; char nb[64];
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t; t = t->all) if (t->pt == pt && !t->exited) { snprintf(out, n, "%#x %s", t->handle, thr_name(t, nb, sizeof nb)); ok = 1; break; }
    pthread_mutex_unlock(&G);
    return ok;
}
uint32_t thr_cur_handle(void) { thr_t *t = pthread_getspecific(g_keythr); return t ? t->handle : 0; }   // Only reads TSD, usable in a signal handler
// Find a live guest thread by thread name (used by the sampler); returns 0 if not found
int thr_find_by_name(const char *name, pthread_t *out) {
    char nb[32]; int ok = 0;
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t; t = t->all) if (!t->exited && !strcmp(thr_name(t, nb, sizeof nb), name)) { *out = t->pt; ok = 1; break; }
    pthread_mutex_unlock(&G);
    return ok;
}
// State dump (called from crash.c on watchdog / crash; read-only, takes no lock): what each guest thread is waiting on and where its most recent SVC was issued from
// During a state dump, take the backtrace of other guest threads: suspend → read registers → walk the frame pointer chain (both guest code and gate blocks keep the x29 chain) → resume; only main / sdk frames are printed
static void thr_bt(thr_t *t) {
    if (!t->mport || t->exited || t->mport == plat_thread_self()) return;
    if (plat_thread_suspend(t->mport)) return;
    plat_regs_t st;
    if (!plat_thread_get_regs(t->mport, &st)) {
        // Threads not waiting in a system call (running guest code, possibly spinning on a condition): print the callee-saved registers x19–x28, plus 128 bytes of the memory pointed to by each of x19 / x20.
        // A thread spinning on a condition is told apart by its callee-saved registers (often the object it waits on) and the memory they point to
        if (t->wkind == 0) { char rl[400]; int q = snprintf(rl, sizeof rl, "[dm]   %#x registers pc=", t->handle); uint64_t pc = st.pc; module_t *pm = module_of((void *)pc);
            q += pm ? snprintf(rl + q, sizeof rl - q, "%s+%#llx", pm->name, pc - (uint64_t)pm->base) : snprintf(rl + q, sizeof rl - q, "%#llx", pc);
            for (int i = 19; i <= 28; i++) q += snprintf(rl + q, sizeof rl - q, " x%d=%#llx", i, st.x[i]);
            fprintf(stderr, "%s\n", rl);
            for (int i = 19; i <= 20; i++) { uint8_t raw[128]; uint64_t a = st.x[i];
                if (a < 0x100000000ull || plat_mem_read(a, raw, sizeof raw)) continue;
                char hx[420]; int h = 0; for (int k = 0; k < 128; k += 4) h += snprintf(hx + h, sizeof hx - h, "%08x ", *(uint32_t *)(raw + k));
                uint64_t vt = *(uint64_t *)raw; module_t *vm_ = module_of((void *)vt); char vs[64] = ""; if (vm_) snprintf(vs, sizeof vs, " (first 8 bytes = %s+%#llx)", vm_->name, vt - (uint64_t)vm_->base);
                fprintf(stderr, "[dm]   %#x x%d → 128 bytes from %#llx%s: %s\n", t->handle, i, a, vs, hx); } }
        uint64_t fp = st.fp, lr = st.lr;
        // Threads running guest code: print the 1 KiB above the stack top as is (the registers saved by the outer frames are in there, so the wait object and resource address can be recovered afterwards)
        if (t->wkind == 0 && module_of((void *)st.pc)) { uint64_t sp = st.sp, stk[128];   // Printed only if pc is inside a guest module: a thread in sleep / yield has its pc in a system library, and the stack is not worth looking at
            if (sp > 0x100000000ull && !plat_mem_read(sp, stk, sizeof stk))
                for (int r = 0; r < 128; r += 8) fprintf(stderr, "[dm]   %#x stack sp+%#05x: %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx\n", t->handle, r * 8,
                        stk[r], stk[r + 1], stk[r + 2], stk[r + 3], stk[r + 4], stk[r + 5], stk[r + 6], stk[r + 7]); }
        char line[1024]; int p = snprintf(line, sizeof line, "[dm]   %#x backtrace:", t->handle), nf = 0;
        for (int k = 0; k < 64 && fp && nf < 20 && p < (int)sizeof line - 40; k++) {
            module_t *m = module_of((void *)lr);
            if (m) { p += snprintf(line + p, sizeof line - p, " %s+%#llx", m->name, lr - (uint64_t)m->base); nf++; }
            uint64_t fr[2];
            if (plat_mem_read(fp, fr, 16) || fr[0] <= fp) break;
            fp = fr[0]; lr = fr[1];
        }
        fprintf(stderr, "%s\n", line);
    }
    plat_thread_resume(t->mport);
}
__attribute__((weak)) void dm_audren_dump(void);   // hle_audren.c (a unit that links this file without it has none)
void svc_thread_dump(void) {
    static const char *kinds[] = {"running/not waiting", "mutex", "condvar", "address", "sync object"};
    int nh = 0; for (int i = 1; i < MAX_H; i++) nh += g_h[i].type != O_FREE;
    fprintf(stderr, "[dm] handle table use %d / %d, threads created so far %llu\n", nh, MAX_H, g_next_id - 0x51);
    fprintf(stderr, "[dm] same-core handoffs %llu, total %.1f ms\n", (unsigned long long)g_preempt_n, g_preempt_ns / 1e6);
    if (dm_audren_dump) dm_audren_dump();   // the audio renderer's state; its render thread (host-created, listed below) is what a stalled audio clock hangs on
    for (thr_t *t = g_all; t; t = t->all) {
        module_t *m = module_of((void *)t->last_lr);
        // Thread name: SDK ThreadType+0x1a0 is the name pointer (ThreadManager::SetInitialThreadNameUnsafe 0x34a2a4); x2 of CreateThread = ThreadType*
        char nb[32]; const char *nm = thr_name(t, nb, sizeof nb);
        double cpu = -1;
        if (t->mport && !t->exited) { int64_t us = plat_thread_cpu_us(t->mport); if (us >= 0) cpu = us / 1e6; }
        char own[96] = ""; if (t->wkind == 1 && t->waddr) { uint32_t w = 0;   // 0x40000000 | Lock wait: lock word = owner handle | 0x40000000
            if (!plat_mem_read(t->waddr, &w, 4)) snprintf(own, sizeof own, " owner %#x", w & ~WAITERS_BIT); }
        if (t->wkind == 2 && t->waddr) { uint32_t w = 0, k = 0;              // Condition wait: current values of the associated lock word and the condition key (the deadlock dump lacked this item)
            plat_mem_read(t->waddr, &w, 4); plat_mem_read(t->wkey, &k, 4);
            snprintf(own, sizeof own, " lock word %#x condvar key %#llx=%#x wait #%llu", w, t->wkey, k, (unsigned long long)t->wseq); }   // wait #: the order the waiters arrived in, which SignalProcessWideKey wakes them in at equal priority
        uint8_t raw[64];                                                   // Raw 64 bytes of the object being waited on (the structure holding the read-write lock / condition variable): to see the counts and the owner
        int have_raw = (t->wkind == 1 || t->wkind == 2 || t->wkind == 3) && t->waddr && !plat_mem_read(t->waddr & ~0xfull, raw, 64);
        char life[96]; uint64_t nowns = now_ns();
        if (t->exited) snprintf(life, sizeof life, " created at tick %u, exited at tick %u (%.1f s ago)", t->born_tick, t->exit_tick, (nowns - t->exit_ns) / 1e9); else if (!t->born_ns) snprintf(life, sizeof life, " present since process start"); else snprintf(life, sizeof life, " created at tick %u (%.1f s ago)", t->born_tick, (nowns - t->born_ns) / 1e9);
        fprintf(stderr, "[dm] thread %#x '%s'%s priority %d core %d mask %#llx CPU %.2fs svc %llu %s%s%s waits:%s addr=%#llx%s last svc %#x lr=%s+%#llx\n", t->handle, nm, t->host_owned ? " (host-created)" : "", t->prio, t->core, (unsigned long long)t->mask,
                cpu, t->nsvc, t->exited ? "exited" : "", t->started ? "" : "not started", life, kinds[t->wkind & 7], t->waddr, own, t->last_svc,
                m ? m->name : "?", m ? t->last_lr - (uint64_t)m->base : t->last_lr);
        if (have_raw) { char hx[200]; int q = 0; for (int i = 0; i < 64; i += 4) q += snprintf(hx + q, sizeof hx - q, "%08x ", *(uint32_t *)(raw + i));
                        fprintf(stderr, "[dm]   %#x waited-for object, 64 bytes from %#llx: %s\n", t->handle, t->waddr & ~0xfull, hx); }
        // What a frozen game's dump did not say (a hunt for a lost wake-up had only "waits: condvar" and "sync object addr=0" to go on):
        //   wait:    how long the thread has waited and with what timeout; for WaitSynchronization each handle, its kind and whether it is signalled now (a waiter
        //            parked on a signalled object is a lost wake-up), and a cancel left pending;
        //   history: its last synchronisation SVCs, newest first (svc_thread): age, SVC, x0, x1, result, time blocked, who ended the wait (0 = a host thread or the
        //            timeout), threads it woke or moved to a mutex's queue. "0x1d ... made 0" just before the freeze is a signal that reached nobody
        if (!t->exited && t->started) {
            char ln[1500]; int q = 0;
            if (t->wkind) {
                q = snprintf(ln, sizeof ln, "waiting %.3f s, timeout ", (nowns - t->w_t0) / 1e9);
                q += t->w_ns < 0 ? snprintf(ln + q, sizeof ln - q, "none") : snprintf(ln + q, sizeof ln - q, "%.3f ms", t->w_ns / 1e6);
                if (t->wkind == 4) { const uint32_t *whs = t->whs; int whn = t->whn; uint32_t hv[16];
                    if (whn > 16) whn = 16;
                    if (whs && whn > 0 && !plat_mem_read((uint64_t)(uintptr_t)whs, hv, (size_t)whn * 4)) for (int i = 0; i < whn && q < (int)sizeof ln - 80; i++) {
                        unsigned k = hv[i] - 0x1000; int ty = k > 0 && k < MAX_H ? g_h[k].type : -1; void *o = ty > 0 ? g_h[k].obj : NULL;
                        if (ty == O_EVENT_R && o) q += snprintf(ln + q, sizeof ln - q, "; handle %#x event %p signalled %d", hv[i], o, ((event_t *)o)->signaled);
                        else if (ty == O_THREAD && o) q += snprintf(ln + q, sizeof ln - q, "; handle %#x thread exited %d", hv[i], ((thr_t *)o)->exited);
                        else q += snprintf(ln + q, sizeof ln - q, "; handle %#x of no waitable kind (%d)", hv[i], ty); } }
                fprintf(stderr, "[dm]   %#x wait: %s%s\n", t->handle, ln, t->cancel ? "; a cancel is pending" : "");
            }
            q = 0; ln[0] = 0;
            for (unsigned i = 0; i < 8 && i < t->nhist && q < (int)sizeof ln - 160; i++) { unsigned k = (t->nhist - 1 - i) & 7;
                q += snprintf(ln + q, sizeof ln - q, " | -%.3fs %#x(%#llx, %#llx) = %#x", (nowns - t->hist[k].t) / 1e9, t->hist[k].svc, (unsigned long long)t->hist[k].a0, (unsigned long long)t->hist[k].a1, t->hist[k].res);
                if (t->hist[k].dur) q += snprintf(ln + q, sizeof ln - q, " blocked %.3f ms ended by %#x", t->hist[k].dur / 1e6, t->hist[k].by);
                if (t->hist[k].svc == 0x11 || t->hist[k].svc == 0x1B || t->hist[k].svc == 0x1C || t->hist[k].svc == 0x1D || t->hist[k].svc == 0x35 || t->hist[k].n) q += snprintf(ln + q, sizeof ln - q, " made %u", t->hist[k].n); }
            if (q) fprintf(stderr, "[dm]   %#x history (age, svc(x0, x1) = result; of %u):%s\n", t->handle, t->nhist, ln);
        }
        // A thread in an SVC: the guest code that called it, from its stack. Engines built without frame pointers (Batman: Arkham Knight's Unreal Engine 3) leave the frame-pointer backtrace
        // at the SVC wrapper, so the words of its stack that point into a module are listed, nearest first, with x19-x28. The gate block's sp (regs[99]) holds the x29 / x30 the block
        // pushed (x30 = the return address into the wrapper's caller, which the backtrace skips: the wrappers are leaf functions), the guest stack at the SVC follows at +16.
        // Read page by page up to the first unreadable one: a thread waiting near its stack top (a shallow worker) has PROT_NONE stack region above it, and one read would fail whole
        uint64_t *sr = atomic_load(&t->svc_regs);
        if (sr && t->wkind) { uint64_t stk[160]; size_t got = 0; uint64_t sa = sr[99], pg = plat_page_size();
            while (got < sizeof stk) { size_t n = sizeof stk - got, room = pg - ((sa + got) & (pg - 1)); if (n > room) n = room;
                if (plat_mem_read(sa + got, (uint8_t *)stk + got, n)) break;
                got += n; }
            if (got >= 16 && atomic_load(&t->svc_regs) == sr) {   // still in that SVC: the words are its stack, not a later frame's
                char sl[1100]; int q = snprintf(sl, sizeof sl, "[dm]   %#x guest stack:", t->handle), nfr = 0;
                for (int i = 0; i < (int)(got / 8) && nfr < 16 && q < (int)sizeof sl - 40; i++) { module_t *m2 = module_of((void *)stk[i]);
                    if (m2 && stk[i] - (uint64_t)m2->base < m2->text_end) { q += snprintf(sl + q, sizeof sl - q, " [%d]%s+%#llx", i * 8, m2->name, stk[i] - (uint64_t)m2->base); nfr++; } }
                q += snprintf(sl + q, sizeof sl - q, " | x19=%#llx x20=%#llx x21=%#llx x22=%#llx x23=%#llx x24=%#llx x25=%#llx x26=%#llx x27=%#llx x28=%#llx", sr[19], sr[20], sr[21], sr[22], sr[23], sr[24], sr[25], sr[26], sr[27], sr[28]);
                fprintf(stderr, "%s\n", sl); } }
        thr_bt(t);
    }
    // Threads created by the host itself (graphics present, audio, movie decoding, etc.): not in the guest thread table, enumerated as mach threads, the first 12 frames symbolized with dladdr
    plat_thread_t *ths; unsigned nth = 0;
    if (!plat_threads(&ths, &nth)) {
        for (unsigned i = 0; i < nth; i++) {
            int guest = 0; for (thr_t *t = g_all; t; t = t->all) if (t->mport == ths[i]) { guest = 1; break; }
            char tname[40] = "";
#if defined(__ANDROID__)
            if (!guest) { char cp[64], nm[32] = ""; snprintf(cp, sizeof cp, "/proc/self/task/%u/comm", (unsigned)ths[i]); int cfd = open(cp, O_RDONLY);   // its name (vk-replay, vk-enc ...), read before it is suspended
              if (cfd >= 0) { ssize_t k = read(cfd, nm, sizeof nm - 1); close(cfd); if (k > 0) { nm[k] = 0; nm[strcspn(nm, "\n")] = 0; snprintf(tname, sizeof tname, " '%s'", nm); } } }
#endif
            if (!guest && ths[i] != plat_thread_self() && !plat_thread_suspend(ths[i])) {
                plat_regs_t st;
                if (!plat_thread_get_regs(ths[i], &st)) {
                    char line[1200]; int p = snprintf(line, sizeof line, "[dm] host thread %#x:", (unsigned)ths[i]);
                    p += snprintf(line + p, sizeof line - p, "%s", tname);
                    uint64_t fp = st.fp, pc = st.pc;
                    for (int k = 0; k < 12 && p < (int)sizeof line - 80; k++) {
                        Dl_info di; module_t *m = module_of((void *)pc);
#if defined(__ANDROID__)
                        if (!m && pc >> 39) pc &= (1ull << 39) - 1;   // a return address signed by pointer authentication: its high bits are the code, not the address (39-bit user addresses)
#endif
                        if (m) p += snprintf(line + p, sizeof line - p, " %s+%#llx", m->name, pc - (uint64_t)m->base);
                        else if (dladdr((void *)pc, &di) && di.dli_sname) p += snprintf(line + p, sizeof line - p, " %s+%#lx", di.dli_sname, (unsigned long)(pc - (uint64_t)di.dli_saddr));
                        else if (dladdr((void *)pc, &di) && di.dli_fname && di.dli_fbase) { const char *b = strrchr(di.dli_fname, '/'); p += snprintf(line + p, sizeof line - p, " %s+%#lx", b ? b + 1 : di.dli_fname, (unsigned long)(pc - (uint64_t)di.dli_fbase)); }   // a stripped library: its offset, for addr2line on the unstripped one
                        else p += snprintf(line + p, sizeof line - p, " %#llx", pc);
                        uint64_t fr[2];
                        if (!fp || plat_mem_read(fp, fr, 16) || fr[0] <= fp) break;
                        fp = fr[0]; pc = fr[1];
                    }
                    fprintf(stderr, "%s\n", line);
                }
                plat_thread_resume(ths[i]);
            }
        }
        plat_threads_release(ths, nth);
    }
}

// Same-core wake handoffs apply to every game. core_preempt additionally checks
// already-runnable peers after every thread SVC; DM_PREEMPT overrides that option.
// These are cooperative boundaries, not an asynchronous guest-core scheduler.
static int svc_thread_impl(int num, uint64_t *regs);
// Yield back-off: on the Switch a yield with nothing else runnable costs nothing, but a guest loop that polls the tick and yields (Three Houses' frame limiter main+0x5be430 waited out each 33 ms frame this way:
// 228,105 yields per frame on an iPhone, a P-core at full clock; a per-build cut in its patches.py now makes it sleep) becomes a host busy spin. A run of yields with no other SVC between them (and no progress, thr_yield) is let through as plain sched_yield for its first 2 ms;
// after that each yield sleeps an eighth of the run so far, between 10 and 250 µs (a 23 ms limiter wait: about 90 sleeps instead of 200k yields, ending at most 250 µs late; idle workers polling for jobs the same).
// The back-off used to start after 200 µs: that also caught Tears of the Kingdom's main thread waiting for its ModuleSystem workers (about 350 yields a frame, runs of a few hundred µs on the
// frame's critical path). A sleep that overran the moment the workers finished pushed frames past 33 ms, and the game then drops itself to present interval 3 (20 fps) for a while:
// Mac frame p95 34.5 → 41 ms with 7 drops per 300 frames; on the iPhone the threads also looked idle to the performance controller, which kept them on efficiency cores at 1.5 GHz.
// Waits under 2 ms are handoffs between threads that do work; waits beyond it are limiters and idle polls. Returns the sleep for a yield whose run started `run_ns` ago (0 = plain yield).
// DM_YIELD_BACKOFF=0 turns it off; DM_YIELD_BACKOFF=<cap µs>[:<start µs>] sets the cap and the run length after which it starts (default 250:2000)
static uint64_t yield_backoff_ns(uint64_t run_ns) {
    static int64_t cap = -1, start = 2000000;
    if (cap < 0) { const char *e = getenv("DM_YIELD_BACKOFF"); cap = 250000;
        if (e && *e) { cap = atoll(e) * 1000; const char *c = strchr(e, ':'); if (c) start = atoll(c + 1) * 1000; }
        if (!cap) LOG("DM_YIELD_BACKOFF=0: no back-off on repeated yields (plain sched_yield spin)"); else if (e && *e) LOG("DM_YIELD_BACKOFF: back off after %lld µs of repeated yields, sleeping at most %lld µs at a time", (long long)(start / 1000), (long long)(cap / 1000)); }
    if (!cap || run_ns < (uint64_t)start) return 0;
    uint64_t s = run_ns / 8; if (s < 10000) s = 10000;
    return s < (uint64_t)cap ? s : (uint64_t)cap;
}
// sched_yield, or a short sleep once the wait has lasted run_ns past the back-off's start
static void yield_for(thr_t *me, uint64_t run_ns, uint64_t short_sleep_ns) {
    uint64_t bo = yield_backoff_ns(run_ns);
    if (!bo) bo = short_sleep_ns;
    if (bo) { me->nbackoff++; me->sleeping = 1; struct timespec ts = {0, (long)bo}; nanosleep(&ts, 0); me->sleeping = 0; }
    else sched_yield();
}
// One yield SVC of the calling thread (me may be NULL); regs = the guest registers at the SVC.
// A run of yields is a wait only while the loop makes no progress: it also starts again when the caller's callee-saved registers x19–x28 differ from the last yield's. The SDK's
// YieldThread reaches the SVC through tail branches only (SDK 20: nn::os::YieldThread → ThreadManagerImplByHorizon::YieldThread, mov x0,#-1 → the svc stub), so they are the loop's own:
// a poll keeps its pointers and deadline there (Three Houses' limiter: x19 points at the last frame end, x23 is the target, the time passed is in x8; Galaxy 2's Hagi sleep poll keeps
// its state behind x19), while a loop that yields between steps of work moves its counters, and such a yield returns at once, with no host call, as one with no other thread of its
// priority to run does on the Switch. Animal Crossing: New Horizons' SaveProc builds a new island in grid walks that yield once per cell (main+0x157d020, cell x and y in w21 / w20):
// with the back-off each yield slept 250 µs, about 2,600 cells a second, and the screen stayed black with the loading icon for 77 s after the opening movie (now about 10 s).
// Breath of the Wild's PlacementMgr and RadarMgr yield once per item of their batches too (a list pointer and a count move; RadarMgr's batch is 94,263 items, which the back-off
// stretched to about 30 s): standing outdoors on the Mac, CPU energy 0.35–0.74 → 0.21–0.34 W at 60 fps, CPU 76–83% → 96–106% of a core, frame interval p99 19 → 20–21 ms.
// With sched_yield on each such yield (about 200,000 a second) it was 108–121% of a core and 0.38–0.70 W.
// A loop that waits at two yields comes back to the registers of the yield before last: Hades' NetworkPollThread (main+0x27aaa0) yields between its passes (w23 = 0) and once
// in each pass's wait for the nifm request (w23 = 2,000, its retry count), and spun a host core as one that moved on at every yield
static uint64_t sig_mix(uint64_t sig, uint64_t v) { return (sig ^ v) * 0x100000001b3ull; }
static uint64_t yield_sig(const uint64_t *regs) {
    uint64_t sig = 0xcbf29ce484222325ull;
    for (int i = 19; i <= 28; i++) sig = sig_mix(sig, regs[i]);
    return sig;
}
static void thr_yield(thr_t *me, const uint64_t *regs) {
    if (!me) { sched_yield(); return; }
    uint64_t y0 = now_ns(), sig = yield_sig(regs);
    int moved = me->yrun_svc + 1 == me->nsvc && me->yrun_sig != sig && me->yrun_sig2 != sig;   // the loop moved on since its last two yields
    me->nyield++; if (me->yrun_svc + 1 != me->nsvc || moved) me->yrun_t0 = y0; me->yrun_svc = me->nsvc; me->yrun_sig2 = me->yrun_sig; me->yrun_sig = sig;
    // Linux sched_yield() can leave OoT's frame workers runnable for tens of milliseconds before they resume.
    // Use a 10 us timed wait for the SDK's YieldThread (-1) on the affected threads until the normal back-off starts.
    // DM_OOT_SHORT_YIELD=2: the same for any thread of any game from the second yield of a run without progress (a wait); a single yield still returns at once
    int brief = me->short_yield || (g_oot_short_yield == 2 && me->yrun_t0 != y0);
    if (!moved) yield_for(me, y0 - me->yrun_t0, brief && (int64_t)regs[0] == -1 ? 10000 : 0);
    me->poll_ret = now_ns();
    if (me->handle == 0x1001) { g_main_yield_ns += me->poll_ret - y0; g_main_yield_n++; }
}
// Spin waits (patch_nso.py "Spin waits"): a guest loop that polls memory with no SVC, which the rewriter has made go through a spin gate on every pass after the first. On the Switch
// such a poll costs nothing while another thread of its core has work (a higher-priority one preempts it); here it takes a host core from the threads doing the work: Paper Mario:
// The Thousand-Year Door's three job workers (main+0xa8e680) spun at 94% of a core each in Rogueport on an iPhone, which ran at 24 fps. The gate alone slows the poll down, and on the
// Mac that was the whole gain (the workers' CPU fell about tenfold, see docs/development.md): most waits are short handoffs between workers. A wait (passes with no SVC between them
// and at most SPIN_GAP_NS of guest work between two) therefore polls on for its first DM_SPIN_POLL µs (2000, the yield back-off's start), and then sleeps as a run of yields does
// (yield_backoff_ns, DM_YIELD_BACKOFF), which leaves the core to the threads doing the work. A sched_yield on every pass instead (DM_SPIN_POLL=0) raised the Mac's frame p95 by 2-5 ms,
// as a yield there hands the core to other processes. DM_SPIN=0: no sleeps either. gate = the gate's address, site = the loop head (module offset)
#define SPIN_GAP_NS 20000
static _Thread_local uint32_t t_spin_budget;
uint32_t dm_spin_fast_budget(void) { uint32_t b = t_spin_budget; t_spin_budget = 0; return b; }
void dm_spin_wait(uint64_t gate, uint64_t site) {
    static int on = -1; static uint64_t poll_ns;
    if (on < 0) { const char *e = getenv("DM_SPIN"), *p = getenv("DM_SPIN_POLL"); poll_ns = (p && *p ? strtoull(p, 0, 10) : 2000) * 1000; on = !(e && *e && atoi(e) == 0);
                  if (!on) LOG("DM_SPIN=0: spin waits do not yield or sleep"); else if (p && *p) LOG("DM_SPIN_POLL: spin waits poll for %llu µs, then yield", (unsigned long long)(poll_ns / 1000)); }
    thr_t *me = pthread_getspecific(g_keythr);
    if (!me) { t_spin_budget = 0; return; }
    uint64_t now = now_ns();
    if (me->srun_svc != me->nsvc || now - me->spin_ret > SPIN_GAP_NS) me->srun_t0 = now;   // a new wait
    me->srun_svc = me->nsvc; me->nspin++;
    if (site != me->spin_site || !me->spin_mod) { const module_t *m = module_of((void *)gate); me->spin_mod = m ? m->name : "?"; me->spin_site = site; }
    uint32_t budget = 0;
    if (!on) {
        budget = 256;
    } else if (now - me->srun_t0 >= poll_ns) {
        me->nyield++; yield_for(me, now - me->srun_t0, 0);
        budget = 0;
    } else if (!dm_guest_suspended()) {
        // Inside the poll window (< poll_ns): let the next 64 back-edges run inline in entry.S (~5 ns/pass) before re-checking elapsed time.
        budget = 64;
    }
    t_spin_budget = budget;
    me->spin_ret = now_ns();
}
// Short timed waits as polls. A wait with a timeout under 20 µs (a condition variable, WaitSynchronization or WaitForAddress) that times out is a poll, as a SleepThread that short is
// (case 0x0B): Hyrule Warriors: Definitive Edition (KTGL, SDK 3.5.1) waits out its frames in two such loops, its main thread with TimedWaitEvent(30 ns) and SleepThread(1 µs) in turn
// (main+0x2acdc0; 3,400 passes a frame at 60 fps), its update thread with TimedWaitEvent(500 ns) alone (main+0x2ad224). The waits were SVCs between the yields, so every yield began a new run
// and the back-off never started: 4.6 W of CPU on the Mac in its first battle. Such a wait is now a step of the run of yields: it continues the run when the SVC before it was one of the
// run's steps and under SPIN_GAP_NS of guest work came after it (as for spin waits; a loop that works between its waits starts a new run each time), and once the run has lasted the
// back-off's start its timeout becomes the back-off's sleep (yield_backoff_ns), which, unlike the sleep, ends at once when the wait is signalled. The yields' register test does not
// apply: at the SVC the SDK's own frames hold the time left (SDK 3.5.1 InternalConditionVariableImplByHorizon::TimedWait, x21). → the timeout to wait with
static int64_t poll_wait_begin(int64_t ns) {
    if (ns <= 0 || ns >= 20000 || dm_detclock_enabled()) return ns;
    thr_t *me = pthread_getspecific(g_keythr); if (!me) return ns;
    uint64_t now = now_ns();
    if (me->yrun_svc + 1 != me->nsvc || now - me->poll_ret > SPIN_GAP_NS) me->yrun_t0 = now;   // a new run
    me->yrun_svc = me->nsvc;
    uint64_t bo = yield_backoff_ns(now - me->yrun_t0);
    if (bo <= (uint64_t)ns) return ns;
    me->nyield++; me->nbackoff++;   // counted as a yield that backed off (the power line)
    return (int64_t)bo;
}
// After the wait (ns: the guest's timeout): a signalled wait ends the run, the loop moves on
static void poll_wait_end(int64_t ns, int64_t r) {
    if (ns <= 0 || ns >= 20000 || dm_detclock_enabled()) return;
    thr_t *me = pthread_getspecific(g_keythr); if (!me) return;
    if (r == R_TIMEOUT) me->poll_ret = now_ns(); else me->yrun_svc = 0;
}
// Waits with a timeout of 0. The answer is the kernel's, at once: a poll that finds its object ready never sleeps. A loop of nothing but such polls that keep timing out waits for
// another thread and takes a whole host core (millions of SVCs a second), so once the run has lasted the back-off's start, the thread sleeps the back-off's length after a poll that
// timed out. It sleeps outside the wait, so it is never a waiter that a signal could pick. target: what the poll looked at. The run starts again when another SVC came between, when
// the caller's registers or the target differ from the last two polls' (a loop that moves on), or after more than ZERO_POLL_GAP_NS of guest work: far tighter than the timed waits'
// gap, as a worker may also look at a stop event with a timeout of 0 between two pieces of work, and must not be slowed down
#define ZERO_POLL_GAP_NS 2000
static void zero_poll_end(int64_t ns, int64_t r, const uint64_t *regs, uint64_t target) {
    if (ns || dm_detclock_enabled()) return;
    thr_t *me = pthread_getspecific(g_keythr); if (!me) return;
    if (r != R_TIMEOUT) { me->yrun_svc = 0; return; }
    uint64_t now = now_ns(), sig = sig_mix(sig_mix(yield_sig(regs), target), regs[30]);
    if (me->yrun_svc + 1 != me->nsvc || now - me->poll_ret > ZERO_POLL_GAP_NS || (me->yrun_sig != sig && me->yrun_sig2 != sig)) me->yrun_t0 = now;
    me->yrun_svc = me->nsvc; me->yrun_sig2 = me->yrun_sig; me->yrun_sig = sig;
    if (yield_backoff_ns(now - me->yrun_t0)) { me->nyield++; yield_for(me, now - me->yrun_t0, 0); }
    me->poll_ret = now_ns();
}
// The threads that yielded or passed through spin waits most since the last call (the power line every 300 frames, hle_nvn.c): "handle name N (back-off sleeps M)", at most two,
// N the yields (spin wait passes that yielded among them), with the spin wait passes and the last one's site ("; spin passes K, last at main+0x…")
void dm_yield_top(char *out, size_t n) {
    thr_t *top[2] = {0}; uint64_t d[2] = {0}, b[2] = {0}, s[2] = {0}, r[2] = {0};
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t; t = t->all) {
        uint64_t y = t->nyield - t->nyield_seen, bo = t->nbackoff - t->nbackoff_seen, sp = t->nspin - t->nspin_seen, k = y + sp;
        t->nyield_seen = t->nyield; t->nbackoff_seen = t->nbackoff; t->nspin_seen = t->nspin;
        if (k > r[0]) { top[1] = top[0]; d[1] = d[0]; b[1] = b[0]; s[1] = s[0]; r[1] = r[0]; top[0] = t; d[0] = y; b[0] = bo; s[0] = sp; r[0] = k; }
        else if (k > r[1]) { top[1] = t; d[1] = y; b[1] = bo; s[1] = sp; r[1] = k; }
    }
    size_t o = 0; char nb[32];
    for (int i = 0; i < 2 && top[i] && o < n; i++) {
        o += snprintf(out + o, n - o, "%s%#x '%s' %llu times (back-off sleeps %llu", i ? ", " : "", top[i]->handle, thr_name(top[i], nb, sizeof nb), (unsigned long long)d[i], (unsigned long long)b[i]);
        if (o < n && s[i]) o += snprintf(out + o, n - o, "; spin passes %llu, last at %s+%#llx", (unsigned long long)s[i], top[i]->spin_mod, (unsigned long long)top[i]->spin_site);
        if (o < n) o += snprintf(out + o, n - o, ")");
    }
    pthread_mutex_unlock(&G);
    if (!o && n) snprintf(out, n, "none");
}
// CPU time of the guest threads since the last call, by Switch priority band (<= 44: the main thread's level and above; 45-59; >= 60) and the three busiest threads with their priority.
// For the power line (hle_nvn.c power_line): it shows which threads a priority-to-QoS mapping would move and how much CPU they use. secs = the window length
void dm_thread_cpu(char *out, size_t n, double secs) {
    thr_t *top[3] = {0}; double d[3] = {0}, band[3] = {0};
    pthread_mutex_lock(&G);
    for (thr_t *t = g_all; t; t = t->all) {
        if (!t->mport || t->exited) continue;
        int64_t cus = plat_thread_cpu_us(t->mport); if (cus < 0) continue;
        uint64_t us = (uint64_t)cus;
        double ms = t->cpu_seen_us && us > t->cpu_seen_us ? (us - t->cpu_seen_us) / 1e3 / secs : 0; t->cpu_seen_us = us;   // ms per second; a thread's first report only takes its baseline
        band[t->prio <= 44 ? 0 : t->prio < 60 ? 1 : 2] += ms;
        for (int i = 0; i < 3; i++) if (ms > d[i]) { for (int j = 2; j > i; j--) { top[j] = top[j - 1]; d[j] = d[j - 1]; } top[i] = t; d[i] = ms; break; }
    }
    size_t o = (size_t)snprintf(out, n, "by guest priority ≤44 %.0f / 45–59 %.0f / ≥60 %.0f ms/s; top: ", band[0], band[1], band[2]); char nb[32];
    for (int i = 0; i < 3 && top[i] && o < n; i++)
        o += (size_t)snprintf(out + o, n - o, "%s%#x '%s' priority %d %.0f ms/s%s", i ? ", " : "", top[i]->handle, thr_name(top[i], nb, sizeof nb), top[i]->prio, d[i], top[i]->host_owned ? " (host-created)" : "");
    if (!top[0] && o < n) snprintf(out + o, n - o, "none");
    pthread_mutex_unlock(&G);
}
// Sleep until dl (host monotonic ns) on time: macOS nanosleep / mach_wait_until carry timer slack; measured, 33 ms sleeps take about 36.4 ms, 5 ms take 6.1 ms, 1 ms take 1.26 ms (the same at any QoS).
// Metroid Dread's sound thread sleeps "33 ms minus this round's work" (main+0xf95b0), and on the host its period became 36.9 ms; cutscenes render a frame whenever the audio play position that thread updates moves, so they ran at about 27 fps (30 on the Switch).
// Each step sleeps only 3/4 of the remaining time (the slack is at most about 25%, so it never oversleeps), looping until the time is reached: a 33 ms sleep takes about 5 system calls with an error of tens of microseconds, and nothing spins
static void sleep_precise(uint64_t dl) {
    for (int i = 0; i < 16; i++) {
        uint64_t now = now_ns();
        if (now >= dl) return;   // never early: a sleep on Horizon lasts at least its time (Atmosphere's TestSvc, test_sleep_thread.cpp)
        uint64_t rem = dl - now, s = rem < 100000 ? rem : rem - rem / 4;
        struct timespec ts = {(time_t)(s / 1000000000u), (long)(s % 1000000000u)}; nanosleep(&ts, 0);
    }
}
// A guest thread sleeps ns nanoseconds the way SleepThread does: on the guest clock under the deterministic clock, else on time (sleep_precise). Also for host hooks that stand for a
// call which blocks on hardware (hle_net.c: Poll / Select with nothing to wait on)
int dm_is_guest_thread(void) { return pthread_getspecific(g_keythr) != NULL; }   // a guest thread (a thread record): hle_os.c's suspend gate stops only these
__attribute__((weak)) void dm_guest_suspend_wait(void) {}   // hle_os.c's suspend gate; the unit tests that link this file without it never suspend
void dm_guest_sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    dm_guest_suspend_wait();   // a suspended app does not sleep on host time (hle_os.c dm_guest_suspend); the host hooks that call this are not SVCs
    if (dm_detclock_enabled()) {
        uint64_t deadline = guest_ns() + (uint64_t)ns;
        while (guest_ns() < deadline) { struct timespec ts = {0, 1000000}; nanosleep(&ts, 0); }
        return;
    }
    thr_t *me = pthread_getspecific(g_keythr); if (me) me->sleeping = 1;
    sleep_precise(now_ns() + (uint64_t)ns);
    if (me) me->sleeping = 0;
}
// Each thread's last eight synchronisation SVCs, for the state dump (svc_thread_dump): what it was called with, what it returned, when, how long it blocked, who
// ended the wait, and how many threads it woke or moved to a mutex's queue. A frozen game shows its last steps there: a signal that reached nobody, a wait that ended
// in a timeout, the wait a thread never came back from. Yields and sleeps are left out (a thread that polls would fill the list with them)
static int hist_svc(int num) {
    return num == 0x09 || num == 0x11 || num == 0x12 || num == 0x17 || num == 0x18 || num == 0x19 || num == 0x1A || num == 0x1B || num == 0x1C || num == 0x1D || num == 0x32 || num == 0x34 || num == 0x35;
}
int svc_thread(int num, uint64_t *regs) {
    // The call's arguments, before the result overwrites them (the history above)
    thr_t *hme = hist_svc(num) ? pthread_getspecific(g_keythr) : NULL; uint64_t ha0 = regs[0], ha1 = regs[1]; uint32_t hn0 = 0;
    if (hme) { hn0 = hme->nmade; hme->w_dur = 0; hme->woke_by = 0; }
    int r = svc_thread_impl(num, regs);
    if (hme) {   // written by the thread itself, read by the dump without a lock (a line of it may be half new)
        unsigned k = hme->nhist++ & 7;
        hme->hist[k].t = now_ns(); hme->hist[k].a0 = ha0; hme->hist[k].a1 = ha1; hme->hist[k].dur = hme->w_dur; hme->hist[k].res = (uint32_t)regs[0];
        hme->hist[k].by = hme->woke_by; hme->hist[k].svc = (uint16_t)num; hme->hist[k].n = (uint16_t)(hme->nmade - hn0);
    }
    thr_t *me = pthread_getspecific(g_keythr);
    // The default path hands off only after a wake. The optional broader mode
    // also checks peers that were already runnable, without serializing every
    // game's SVCs behind unrelated busy workers by default.
    if (me && (g_core_preempt || me->yield_pending)) {
        uint64_t t0 = now_ns(); int w = dm_yield_to_core_peers(g_core_preempt);
        if (w) { g_preempt_n++; g_preempt_ns += now_ns() - t0; }
    }
    if (me) {
        me->yield_pending = 0;
        atomic_fetch_add_explicit(&me->hand_epoch, 1, memory_order_release);
        if (atomic_load_explicit(&g_hand_waiters, memory_order_acquire) > 0) {
            pthread_mutex_lock(&G);
            hand_notify_locked();
            pthread_mutex_unlock(&G);
        }
    }   // the handoff is complete: threads this one made runnable no longer hold it
    return r;
}
static int64_t thread_cpu_ticks(thr_t *t) {
    int64_t us = plat_thread_cpu_us(t->mport);
    return us > 0 ? us * 96 / 5 : 0;
}
// GetInfo(ThreadTickCount): CPU ticks on the requested guest core, or on every core for UINT64_MAX.
int64_t dm_thread_ticks(uint32_t h, uint64_t core, uint32_t *res) {
    if (core != UINT64_MAX && core >= 8) { *res = 0xE801; return 0; }   // InvalidCombination
    pthread_mutex_lock(&G);
    thr_t *t = h_get(h, O_THREAD); int64_t ticks = 0;
    if (!t) *res = R_BAD_HANDLE;
    else if (t->mport && !t->exited) {
        if (core == UINT64_MAX) ticks = thread_cpu_ticks(t);
        else {
            ticks = t->core_ticks[core];
            if ((int)core == t->core) {
                int64_t more = thread_cpu_ticks(t) - t->ticks_at_move;
                if (more > 0) ticks += more;
            }
        }
    }
    pthread_mutex_unlock(&G);
    return ticks;
}
static int svc_thread_impl(int num, uint64_t *regs) {
    { thr_t *me = pthread_getspecific(g_keythr); if (me) { me->last_svc = num; me->last_lr = regs[30]; me->nsvc++; } }
    if (g_flag.thr && num != 0x0B) { thr_t *me = pthread_getspecific(g_keythr); LOG("[%#x] svc %#x x0=%#llx x1=%#llx x2=%#llx x3=%#llx", me ? me->handle : 0, num, regs[0], regs[1], regs[2], regs[3]); }
    switch (num) {
    case 0x08: {  // CreateThread(→w1 handle; x1 entry, x2 argument, x3 stack top, w4 priority, w5 core)
        int want = (int)regs[5] == -2 ? g_process_core : (int)regs[5];
        uint32_t refused = core_check(want); if (!refused) refused = prio_check((int)regs[4]);   // in the kernel's order (kern_svc_thread.cpp)
        if (refused) { LOG("CreateThread refused as Horizon does (%#x): priority %d, core %d", refused, (int)regs[4], want); regs[0] = refused; regs[1] = 0; return 1; }
        thr_t *t = calloc(1, sizeof *t);
        if (!t) { regs[0] = R_OUT_OF_RES; regs[1] = 0; return 1; }
        wait_cv_init(&t->cv); wait_cv_init(&t->pcv);
        t->entry = regs[1]; t->arg = regs[2]; t->stack_top = regs[3] & ~0xFull;
        // Core -2 (IdealCoreUseProcessValue) = the process's default ideal core (g_process_core), with an affinity mask of just that core - as in the Horizon kernel. It used to be recorded as -2 and GetCurrentProcessorNumber answered -2;
        //   SMBW's font engine picks its per-core engine slot by the current core number and crashed indexing with -2 (main +0x107dbc0, SequenceBackgroundWorker thread)
        t->prio = (int)regs[4]; t->core = t->ideal = want; t->mask = 1ull << t->core;
        t->born_ns = now_ns(); t->born_tick = dm_thread_tick_fn ? dm_thread_tick_fn() : 0;
        { thr_t *c = pthread_getspecific(g_keythr); if (c && atomic_load(&c->svc_regs) == regs) { t->init_fpsr = (uint32_t)regs[97]; t->init_fpcr = (uint32_t)regs[98]; } }   // the gate frame (entry.S)
        // The child needs its handle at startup. Keep the slot private until
        // we can publish the pthread and registry link together under G.
        pthread_mutex_lock(&G); uint32_t h = t->handle = h_try_new(O_RESERVED, t); t->id = g_next_id++; pthread_mutex_unlock(&G);
        if (!h) { thr_destroy(t); regs[0] = R_OUT_OF_HANDLES; regs[1] = 0; return 1; }
        pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 1 << 20);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);   // Host resources are reclaimed on exit (the guest waits through the handle, no join)
        pthread_t pt; int err = pthread_create(&pt, &a, thread_main, t);
        pthread_attr_destroy(&a);
        if (err) {
            pthread_mutex_lock(&G);
            atomic_store_explicit(&g_h[h - 0x1000].type, O_FREE, memory_order_release);
            atomic_store_explicit(&g_h[h - 0x1000].obj, NULL, memory_order_release);
            atomic_store_explicit(&g_h[h - 0x1000].pin, 0, memory_order_release);
            pthread_mutex_unlock(&G);
            thr_destroy(t); regs[0] = R_OUT_OF_RES; regs[1] = 0; return 1;
        }
        if (g_flag.thr) LOG("CreateThread h=%#x entry=%#llx arg=%#llx sp=%#llx prio=%d core=%d", h, t->entry, t->arg, t->stack_top, t->prio, t->core);
        pthread_mutex_lock(&G); t->pt = pt; t->all = g_all; g_all = t; atomic_store_explicit(&g_h[h - 0x1000].type, O_THREAD, memory_order_release); pthread_mutex_unlock(&G);
        regs[0] = 0; regs[1] = h; return 1;
    }
    case 0x09: {  // StartThread(w0)
        pthread_mutex_lock(&G);
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
        int again = t && atomic_load_explicit(&t->started, memory_order_relaxed);   // InvalidState: a thread starts once
        if (t && !again) {
            atomic_store_explicit(&t->started, 1, memory_order_release); pthread_cond_signal(&t->cv); note_runnable(t);
            thr_t *self = pthread_getspecific(g_keythr);
            if (self && self->yield_pending) {
                t->start_by = self; t->start_epoch = atomic_load_explicit(&self->hand_epoch, memory_order_relaxed);
                atomic_store_explicit(&t->start_by_flag, 1, memory_order_release);
            }   // this start holds its caller: dm_thread_service_request
        }
        pthread_mutex_unlock(&G);
        regs[0] = !t ? R_BAD_HANDLE : again ? R_BAD_STATE : 0; return 1;
    }
    case 0x0A: thread_exit(cur()); return 1;
    case 0x0B: {  // SleepThread(x0 ns); 0/-1/-2 = the various kinds of yield
        int64_t ns = (int64_t)regs[0];
        // A sleep, and YieldToAnyThread (-2), which takes the thread off its core so that lower-priority threads run there, end its part in a handoff;
        // the other yields (0, -1) pass the core only to threads of its own priority or higher
        if (ns > 0 || ns == -2) { thr_t *me = pthread_getspecific(g_keythr); if (me && me->nhand) { pthread_mutex_lock(&G); hand_leave(me); pthread_mutex_unlock(&G); } }
        if ((ns > 0 && dm_detclock_enabled()) || ns >= 20000) { uint64_t t0 = now_ns(); dm_guest_sleep_ns(ns); thr_t *me = pthread_getspecific(g_keythr); if (me) me->gsl_ns += now_ns() - t0; }
        // Yield (0 / -1 / -2), and sleeps shorter than 20 µs, which sleep_precise would return from at once: Super Mario Galaxy's Hagi polls with SleepThread(100 ns) (main+0x517c),
        // which kept a core at 100% (1.4 billion calls in 200 s); as yields they get the back-off below.
        // Count and time of the main thread's yields are recorded: a render task graph's "wait for everything to finish" is often pure polling + yield; measure how much of a frame it takes
        else {
            uint64_t end = ns > 0 ? now_ns() + (uint64_t)ns : 0;
            thr_yield(pthread_getspecific(g_keythr), regs);
            for (int i = 0; i < 4096 && now_ns() < end; i++) __asm__ volatile("yield");   // the rest of a sleep shorter than 20 µs: no system call sleeps that little
        }
        return 1;
    }
    case 0x0C: { pthread_mutex_lock(&G); thr_t *t = h_get((uint32_t)regs[1], O_THREAD);
        regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? (uint64_t)t->prio : 0; pthread_mutex_unlock(&G); return 1; }
    case 0x0D: { pthread_mutex_lock(&G); thr_t *t = h_get((uint32_t)regs[0], O_THREAD);   // SetThreadPriority; under DM_QOS_MAP the class follows (now on the calling thread, else at the target's next SVC)
        uint32_t refused = t ? prio_check((int)regs[1]) : R_BAD_HANDLE;
        if (!refused) { t->prio = (int)regs[1]; if (g_qos_map) { if (t == cur()) qos_apply(t); else atomic_store(&t->qos_pending, 1); } }
        regs[0] = refused; pthread_mutex_unlock(&G); return 1; }
    // The handle queries below hold G across lookup and read, as every other thread SVC does: CloseHandle frees an exited thread under G, and a lookup without it could read a freed object
    case 0x0E: { pthread_mutex_lock(&G); thr_t *t = h_get((uint32_t)regs[2], O_THREAD);
                 regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? (uint64_t)(uint32_t)t->ideal : 0; regs[2] = t ? t->mask : 0; pthread_mutex_unlock(&G); return 1; }
    case 0x0F: {  // SetThreadCoreMask(w0, w1 ideal core, x2 mask): -2 = use the process default (g_process_core, mask of just that core), -1 = don't care, -3 = leave the ideal core unchanged (as in the Horizon kernel); the host only keeps the bookkeeping
        pthread_mutex_lock(&G);
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
        // Refusals in the kernel's order (kern_svc_thread.cpp SetThreadCoreMask, KThread::SetCoreMask): a core outside the process's, an empty mask, an ideal core outside the mask
        int c = (int)regs[1]; uint64_t mask = regs[2], all = g_cores ? g_cores : 0xff; uint32_t refused = 0;
        if (c == -2) { c = g_process_core; mask = 1ull << c; }
        else if (mask & ~all) refused = R_BAD_CORE;
        else if (!mask) refused = R_BAD_COMBO;
        else if (c >= 0 && c < 8) refused = mask >> c & 1 ? 0 : R_BAD_COMBO;
        else if (c != -1 && c != -3) refused = R_BAD_CORE;
        if (!t) refused = R_BAD_HANDLE;
        else if (!refused && c == -3) { c = t->ideal; if (c < 0 || !(mask >> c & 1)) refused = R_BAD_COMBO; }
        if (refused && t) LOG("SetThreadCoreMask refused as Horizon does (%#x): thread %#x, ideal core %d, mask %#llx", refused, t->handle, (int)regs[1], (unsigned long long)regs[2]);
        if (!refused) { int core = c >= 0 ? c : t->core;
            // No ideal core (-1) and the thread's core is not in the new mask: as in Horizon it moves to the highest core in the mask.
            // Otherwise GetCurrentProcessorNumber reports core 0 even for threads pinned to cores 1 / 2, and a job system with per-core queues (SMBW's BaseProcExecutor) takes core 0's work while nobody drains the queues of cores 1 / 2
            if (!(mask >> core & 1)) core = 63 - __builtin_clzll(mask);
            if (core != t->core && t->mport && !t->exited) {
                int64_t now = thread_cpu_ticks(t);
                if (now > t->ticks_at_move) { t->core_ticks[t->core] += now - t->ticks_at_move; t->ticks_at_move = now; }
            }
            t->ideal = c;
            // The final values only, each in one store: GetCurrentProcessorNumber on the target reads them without G
            atomic_store_explicit(&t->mask, mask, memory_order_relaxed);
            atomic_store_explicit(&t->core, core, memory_order_relaxed); }
        pthread_mutex_unlock(&G);
        regs[0] = refused; return 1;
    }
    case 0x10: { thr_t *t = cur(); int c = atomic_load_explicit(&t->core, memory_order_relaxed); uint64_t m = atomic_load_explicit(&t->mask, memory_order_relaxed);   // The current core number is always 0..2 (never negative); a thread with no ideal core reports the lowest core its mask allows, not core 0 outside it
                 // Without G: games ask often (Pokémon Scarlet ~7,400 times a second), and SetThreadCoreMask from another thread stores each field once (relaxed atomics, no torn or intermediate value)
                 regs[0] = (uint64_t)(uint32_t)(c >= 0 ? c : m ? __builtin_ctzll(m) : 0); return 1; }
    case 0x32: {  // SetThreadActivity(w0 thread, w1 0 runnable / 1 paused): see "Pausing threads" above
        thr_t *me = cur(); int act = (int)regs[1];
        pthread_mutex_lock(&G);
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD); int64_t r = 0;
        if (act != 0 && act != 1) r = R_BAD_ENUM;
        else if (!t) r = R_BAD_HANDLE;
        else if (t == me) r = R_BUSY;
        else if (!t->started || t->exited || (act == 1) == (atomic_load(&t->pause_req) && !t->world)) r = R_BAD_STATE;   // not running yet or any more, paused twice, resumed without a pause (KThread::SetActivity)
        else if (act == 1) {
            atomic_store(&t->pause_req, 1);
            t->world = 0;   // the game's own pause takes the thread over from a stop of every thread under way (dm_guest_stop_all), whose end then leaves it paused
            int st = atomic_fetch_or(&t->svc_state, 2);
            // Set from what holds now, not left as an earlier pause had it: an SVC's exit clears it only on its slow path (thr_svc_leave), so after "paused inside an SVC,
            // resumed before the SVC ended" it stayed 1 and the next pause took a running thread for a stopped one. ctx_ok: still held in the pause signal's handler
            t->paused = !t->started || t->exited || (st & 1) || t->ctx_ok;
            uint64_t t0 = now_ns(); int warned = 0;
            // Send under G while the pthread is still alive. The condition
            // wait drops G, so retain the thread and its pcv across exit.
            t->refs++;
            // Another thread can resume it before the signal reaches guest
            // code. Once the request is gone there will be no acknowledgement.
            while (t->pause_req && !t->paused && !t->exited) {
                pthread_kill(t->pt, SIGUSR2);
                struct timespec dl; clock_gettime(WAIT_CLOCK, &dl); dl.tv_nsec += 100000; if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
                pthread_cond_timedwait(&t->pcv, &G, &dl);
                if (!warned && now_ns() - t0 > 1000000000ull) { warned = 1; LOG("[RED] thread %#x still not suspended after more than 1 second (stuck in host code?)", t->handle); }
            }
            t->refs--; thr_try_free(t);
        } else { atomic_store(&t->pause_req, 0); atomic_fetch_and(&t->svc_state, ~2); if (!t->ctx_ok) t->paused = 0; pthread_cond_broadcast(&t->pcv); }   // (a thread held in the handler clears its own)
        pthread_mutex_unlock(&G);
        { static int n; if (n++ < 4) LOGQ(hle, "SetThreadActivity %#x → %s (%s)", (uint32_t)regs[0], act ? "pause" : "resume", r ? "failed" : "ok"); }
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x33: {  // GetThreadContext3(x0 out ThreadContext*, w1 thread): only for stopped threads
        pthread_mutex_lock(&G);
        thr_t *t = h_get((uint32_t)regs[1], O_THREAD); int64_t r = 0;
        if (!t) r = R_BAD_HANDLE;
        else if (t == pthread_getspecific(g_keythr)) r = R_BUSY;
        else if (!t->paused) r = R_BAD_STATE;
        else ctx_fill(t, (hz_ctx_t *)regs[0]);
        pthread_mutex_unlock(&G);
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x25: { pthread_mutex_lock(&G); thr_t *t = h_get((uint32_t)regs[1], O_THREAD); regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? t->id : 0; pthread_mutex_unlock(&G); return 1; }   // under G: see 0x0E

    case 0x1A: {  // ArbitrateLock(w0 owner handle, x1 address, w2 this thread's tag)
        thr_t *t = cur(); uint64_t addr = regs[1]; uint32_t owner = (uint32_t)regs[0];
        wait_shard_t *S = ws_for(addr);
        thr_park_ensure(t);
        int64_t r = 0; int no_owner = 0, enqueued = 0, need_loan = 0, ahead = 0;
        uint32_t tq = 0; plat_thread_t otid = 0;
        uint64_t t0 = 0;
        if (g_lock_spin_stats) {
            // Optional DM_LOCK_SPIN diagnostic/spin path: preserves exact LS_* accounting under G (lock order G -> S->mu).
            pthread_mutex_lock(&G);
            g_lock_counts[LS_CALLS]++;
            lock_spin_log(now_ns());
            int spun_hit = g_lock_spin_ns && lock_spin(t, owner, addr);
            if (!spun_hit) {
                pthread_mutex_lock(&S->mu);
                int wait = ld32(addr) == (owner | WAITERS_BIT);
                g_lock_counts[LS_SLEPT] += wait;
                thr_t *o = wait && owner != H_CUR_THREAD ? h_peek(owner, O_THREAD) : NULL;
                no_owner = wait && !o;
                if (no_owner) {
                    r = R_BAD_HANDLE;
                } else if (wait) {
                    t0 = now_ns();
                    if (g_qos_map && !atomic_load_explicit(&o->exited, memory_order_acquire)) {
                        ahead = leads(t) && !leads(o);
                        tq = atomic_load_explicit(&t->qos, memory_order_relaxed);
                        uint32_t oq = atomic_load_explicit(&o->qos, memory_order_relaxed);
                        if (ahead || tq > oq) { need_loan = 1; otid = o->mport; }
                    }
                    atomic_store_explicit(&t->waddr, addr, memory_order_relaxed);
                    t->wtag = (uint32_t)regs[2];
                    shard_enqueue_begin(S, t, 1, -1, t0);
                    enqueued = 1;
                }
                pthread_mutex_unlock(&S->mu);
            }
            pthread_mutex_unlock(&G);
        } else {
            // Fast sharded path: zero global G acquisition on the common case!
            pthread_mutex_lock(&S->mu);
            int wait = ld32(addr) == (owner | WAITERS_BIT);
            if (wait) {
                thr_t *o = owner != H_CUR_THREAD ? h_pin_thread(owner) : NULL;
                if (!o) {
                    no_owner = 1;
                    r = R_BAD_HANDLE;
                } else {
                    if (g_qos_map && !atomic_load_explicit(&o->exited, memory_order_acquire)) {
                        ahead = leads(t) && !leads(o);
                        tq = atomic_load_explicit(&t->qos, memory_order_relaxed);
                        uint32_t oq = atomic_load_explicit(&o->qos, memory_order_relaxed);
                        if (ahead || tq > oq) { need_loan = 1; otid = o->mport; }
                    }
                    h_unpin_thread(owner);
                    t0 = now_ns();
                    atomic_store_explicit(&t->waddr, addr, memory_order_relaxed);
                    t->wtag = (uint32_t)regs[2];
                    shard_enqueue_begin(S, t, 1, -1, t0);
                    enqueued = 1;
                }
            }
            pthread_mutex_unlock(&S->mu);
        }
        if (enqueued) {
            if (t->gw_takes) gw_watch_begin_impl(t, t0, 0);
            void *ov = NULL;
            if (need_loan) {
                // Priority lending runs OUTSIDE both S->mu and (on Android) G.
#if PLAT_ANDROID && !defined(plat_qos_override_start)
                extern void *plat_qos_override_start_tid(plat_thread_t tid, plat_qos_t q, int ahead) __attribute__((weak));
                if (plat_qos_override_start_tid && otid) {
                    ov = plat_qos_override_start_tid(otid, (plat_qos_t)tq, ahead);
                } else
#endif
                {
                    (void)otid;
                    pthread_mutex_lock(&G);
                    thr_t *o2 = h_peek(owner, O_THREAD);
                    if (o2 && o2->pt && !atomic_load_explicit(&o2->exited, memory_order_acquire))
                        ov = plat_qos_override_start(o2->pt, (plat_qos_t)tq, ahead);
                    pthread_mutex_unlock(&G);
                }
            }
            r = block_shard_park(t, S, 1, -1, t0);
            if (ov) plat_qos_override_end(ov);
        }
        if (no_owner) lock_owner_red("ArbitrateLock", addr, owner | WAITERS_BIT, t->handle, regs[30], "InvalidHandle");
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x1B: {
        uint64_t addr = regs[0];
        wait_shard_t *S = ws_for(addr);
        pthread_mutex_lock(&S->mu);
        thr_t *w = lock_handoff_shard(S, addr);
        pthread_mutex_unlock(&S->mu);
        if (w) finish_wake_shard(w);
        regs[0] = 0; return 1;
    }
    case 0x1C: {  // WaitProcessWideKeyAtomic(x0 lock address, x1 condition key, w2 tag, x3 timeout)
        thr_t *t = cur(); uint64_t addr = regs[0], key = regs[1];
        int64_t orig_ns = (int64_t)regs[3], wait_ns = poll_wait_begin(orig_ns);
        uint32_t tag = (uint32_t)regs[2];
        wait_shard_t *S_lock = ws_for(addr), *S_key = ws_for(key);
        thr_park_ensure(t);
        uint64_t t0 = 0;
        if (wait_ns != 0) {
            t0 = now_ns();
            if (t->gw_takes) gw_watch_begin_impl(t, t0, 0);
        }
        // Acquire both shards in ascending pointer order (strict lock DAG, deadlock-free)
        if (S_lock == S_key) {
            pthread_mutex_lock(&S_lock->mu);
        } else if (S_lock < S_key) {
            pthread_mutex_lock(&S_lock->mu);
            pthread_mutex_lock(&S_key->mu);
        } else {
            pthread_mutex_lock(&S_key->mu);
            pthread_mutex_lock(&S_lock->mu);
        }
        // The order matters: first set the condition key = 1, then release the mutex. The SDK's InternalConditionVariable::Signal first reads the condition key in user mode, and does not issue svc 0x1D if it is 0;
        // grabbing the mutex in user mode does not go through S_key either. It used to do lock_handoff first and set the key after: after the release and before the key was set, another thread could grab the lock in user mode, change the condition, read key 0 and not wake anyone,
        // and this thread would then link itself in and wait forever.
        // Linking into S_key->wait happens while still holding S_key->mu: svc 0x1D takes S_key->mu, so it cannot land before this.
        thr_t *handed = NULL;
#ifdef DM_TEST_HOOKS
#define CV_TEST_HOOK() { extern void (*dm_test_cv_after_release)(void); if (dm_test_cv_after_release) dm_test_cv_after_release(); }   // Unit test: right after releasing the lock, before linking into the wait chain
#else
#define CV_TEST_HOOK()
#endif
#ifndef DM_TEST_CV_OLD_ORDER
        st32(key, 1);
        atomic_store_explicit(&t->wkey, key, memory_order_relaxed);
        atomic_store_explicit(&t->waddr, addr, memory_order_relaxed);
        t->wtag = tag;
        handed = lock_handoff_shard(S_lock, addr); CV_TEST_HOOK();
#else   // Negative control for the unit test t_condvar only: restores the pre-fix order "release the lock first, set the key after"
        handed = lock_handoff_shard(S_lock, addr); CV_TEST_HOOK();
        st32(key, 1);
        atomic_store_explicit(&t->wkey, key, memory_order_relaxed);
        atomic_store_explicit(&t->waddr, addr, memory_order_relaxed);
        t->wtag = tag;
#endif
        int64_t r = R_TIMEOUT;
        if (wait_ns != 0) shard_enqueue_begin(S_key, t, 2, wait_ns, t0);
        if (S_lock != S_key) pthread_mutex_unlock(&S_key->mu);
        pthread_mutex_unlock(&S_lock->mu);
        if (handed) finish_wake_shard(handed);
        if (wait_ns != 0) r = block_shard_park(t, S_key, 2, wait_ns, t0);   // Timeout: the lock is not re-acquired (user mode takes it itself)
        poll_wait_end(orig_ns, r); zero_poll_end(orig_ns, r, regs, key);
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x1D: {  // SignalProcessWideKey(x0 condition key, w1 count, <=0 all)
        uint64_t key = regs[0], bad_addr = 0; int cnt = (int)regs[1], n = 0; uint32_t bad = 0, bad_thr = 0;
        wait_shard_t *S_key = ws_for(key);
        thr_t *pop_head = NULL, *pop_tail = NULL;
        pthread_mutex_lock(&S_key->mu);
        for (thr_t *w; (cnt <= 0 || n < cnt) && (w = shard_pick(S_key, 2, key)); n++) {
            shard_unlink(S_key, w);
            // Mark WS_MOVING + wkind=1 before releasing S_key->mu so a racing timeout in block_shard_park
            // knows this waiter was already signalled and must wait for lock re-acquisition instead of timing out.
            atomic_store_explicit(&w->wshard, WS_MOVING, memory_order_release);
            atomic_store_explicit(&w->wkind, 1, memory_order_release);
            w->next = NULL;
            if (pop_tail) pop_tail->next = w; else pop_head = w;
            pop_tail = w;
        }
        int left = 0;
        for (thr_t *w = S_key->wait; w; w = w->next)
            if (atomic_load_explicit(&w->wkind, memory_order_relaxed) == 2 &&
                atomic_load_explicit(&w->wkey, memory_order_relaxed) == key) { left = 1; break; }
        if (!left) st32(key, 0);
        pthread_mutex_unlock(&S_key->mu);
        for (thr_t *w = pop_head; w; ) {
            thr_t *nxt = w->next; w->next = NULL; w->prev = NULL;
            uint64_t a = atomic_load_explicit(&w->waddr, memory_order_relaxed);
            uint32_t h = w->handle;
            wait_shard_t *S_lock = ws_for(a);
            int wake_now = 0;
            pthread_mutex_lock(&S_lock->mu);
            uint32_t v = lock_acquire_for_shard(S_lock, w, a, w->wtag, &wake_now);
            pthread_mutex_unlock(&S_lock->mu);
            if (v && !bad) { bad = v; bad_addr = a; bad_thr = h; }
            if (wake_now) finish_wake_shard(w);
            w = nxt;
        }
        if (bad) lock_owner_red("SignalProcessWideKey", bad_addr, bad, bad_thr, regs[30], "InvalidState");
        regs[0] = 0; return 1;
    }

    case 0x34: {  // WaitForAddress(x0 address, w1 type, x2 value, x3 timeout): 0 wait if less than, 1 decrement if less than then wait, 2 wait if equal, 3 wait if the 64-bit value is equal
        // (Horizon 18; SDK 19's nn::os::WaitForAddress(const long*, long) uses it, which before fell into the 32-bit less-than test)
        thr_t *t = cur(); uint64_t addr = regs[0]; int type = (int)regs[1]; int32_t val = (int32_t)regs[2];
        int64_t orig_ns = (int64_t)regs[3], wait_ns = poll_wait_begin(orig_ns);
        wait_shard_t *S = ws_for(addr);
        thr_park_ensure(t);
        uint64_t t0 = 0;
        if (wait_ns != 0) {
            t0 = now_ns();
            if (t->gw_takes) gw_watch_begin_impl(t, t0, 0);
        }
        pthread_mutex_lock(&S->mu);
        int64_t r = R_TIMEOUT; int enqueued = 0; uint32_t v = ld32(addr);
        int ok = type == 3 ? ld64(addr) == regs[2] : type == 2 ? (int32_t)v == val : (int32_t)v < val;
        if (ok && type == 1) { while (!cas32(addr, &v, v - 1)) if (!((int32_t)v < val)) { ok = 0; break; } }
        if (!ok) r = R_BAD_STATE;
        else if (wait_ns != 0) {
            atomic_store_explicit(&t->waddr, addr, memory_order_relaxed);
            shard_enqueue_begin(S, t, 3, wait_ns, t0);
            enqueued = 1;
        }
        pthread_mutex_unlock(&S->mu);
        if (enqueued) r = block_shard_park(t, S, 3, wait_ns, t0);
        if (ok) poll_wait_end(orig_ns, r);
        zero_poll_end(orig_ns, r, regs, addr);
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x35: {  // SignalToAddress(x0 address, w1 type, w2 value, w3 count): 0 wake, 1 increment if equal and wake, 2 if equal modify the value by waiter count and wake
        uint64_t addr = regs[0]; int type = (int)regs[1]; int32_t val = (int32_t)regs[2]; int cnt = (int)regs[3];
        wait_shard_t *S = ws_for(addr);
        thr_t *woken_head = NULL, *woken_tail = NULL;
        pthread_mutex_lock(&S->mu);
        int nw = 0;
        for (thr_t *w = S->wait; w; w = w->next)
            if (atomic_load_explicit(&w->wkind, memory_order_relaxed) == 3 &&
                atomic_load_explicit(&w->waddr, memory_order_relaxed) == addr) nw++;
        int64_t r = 0;
        if (type != 0) {
            int32_t nv = val + 1;
            if (type == 2) {
                // Waking all (count <= 0) with waiters subtracts 2, not 1 (mesosphere KAddressArbiter::SignalAndModifyByWaitingCountIfEqual; Ryujinx and yuzu agree).
                // It used to subtract 1: Unity's (Engage) job fences decide from this value whether jobs are done, waiters were let through early, and the particle geometry job disagreed with the main thread's counts and wrote out of bounds (indices into texture objects, writes to a null pointer).
                if (cnt <= 0) nv = nw > 0 ? val - 2 : val + 1;
                else nv = nw == 0 ? val + 1 : nw <= cnt ? val - 1 : val;
            }
            uint32_t e = (uint32_t)val;
            if (!cas32(addr, &e, (uint32_t)nv)) r = R_BAD_STATE;
        }
        if (!r) {
            int n = 0;
            for (thr_t *w; (cnt <= 0 || n < cnt) && (w = shard_pick(S, 3, addr)); n++) {
                prepare_wake_shard(S, w, 0);
                w->next = NULL;
                if (woken_tail) woken_tail->next = w; else woken_head = w;
                woken_tail = w;
            }
        }
        pthread_mutex_unlock(&S->mu);
        for (thr_t *w = woken_head; w; ) {
            thr_t *nxt = w->next; w->next = NULL;
            finish_wake_shard(w);
            w = nxt;
        }
        regs[0] = (uint64_t)r; return 1;
    }

    case 0x45: {  // CreateEvent(→w1 write end, w2 read end)
        event_t *e = calloc(1, sizeof *e); e->refs = 2;
        pthread_mutex_lock(&G); uint32_t hw = h_new(O_EVENT_W, e), hr = h_new(O_EVENT_R, e); pthread_mutex_unlock(&G);
        regs[0] = 0; regs[1] = hw; regs[2] = hr; return 1;
    }
    case 0x11: case 0x12: case 0x17: {  // SignalEvent(write end) / ClearEvent(either end) / ResetSignal(read end, error if not signaled)
        pthread_mutex_lock(&G);
        // SignalEvent accepts only the write end; ClearEvent accepts both ends; ResetSignal accepts only the read end
        uint32_t h = (uint32_t)regs[0];
        event_t *e = num == 0x11 ? h_peek(h, O_EVENT_W) : num == 0x17 ? h_peek(h, O_EVENT_R)
                   : (h_peek(h, O_EVENT_W) ? h_peek(h, O_EVENT_W) : h_peek(h, O_EVENT_R));
        int64_t r = 0;
        if (!e) { r = (num == 0x17 && h_peek(h, O_THREAD)) ? R_BAD_STATE : R_BAD_HANDLE;
                  if (r == R_BAD_HANDLE) LOG("event SVC %#x invalid handle %#x", num, h); }
        else if (num == 0x11) { e->signaled = 1; wake_sync_waiters(&e->sync_waiters); }
        else if (num == 0x17 && !e->signaled) r = R_BAD_STATE;
        else e->signaled = 0;
        pthread_mutex_unlock(&G);
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x18: {  // WaitSynchronization(→w1 index; x1 handle array, w2 count, x3 timeout)
        thr_t *t = cur(); const uint32_t *hs = (const uint32_t *)regs[1]; int n = (int)regs[2]; int64_t ns = poll_wait_begin((int64_t)regs[3]);
        int64_t deadline = ns > 0 ? (dm_detclock_enabled() ? (int64_t)guest_ns() : now_mono_ns()) + ns : 0;
        if (n < 0 || n > 64) { regs[0] = R_OUT_OF_RANGE; regs[1] = 0; return 1; }
        pthread_mutex_lock(&G);
        // Horizon's order (kern_svc_synchronization.cpp, KSynchronizationObject::Wait): every handle must be good, then a signalled object wins, then a timeout of 0, and only then a cancel that came
        // before the wait. The cancel used to win over a signalled object, which the caller then took for not signalled
        int idx = -1;
        int64_t r = wait_sync(t, hs, n, ns, deadline, &idx);
        pthread_mutex_unlock(&G);
        poll_wait_end((int64_t)regs[3], r);
        if (!regs[3]) { uint64_t target = (uint64_t)n; for (int i = 0; r == R_TIMEOUT && i < n; i++) target = sig_mix(target, hs[i]); zero_poll_end(0, r, regs, target); }
        regs[0] = (uint64_t)r; regs[1] = idx >= 0 ? (uint64_t)idx : 0; return 1;
    }
    case 0x19: {  // CancelSynchronization(w0 thread)
        pthread_mutex_lock(&G);
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
        if (t) { if (t->wkind == 4) wake(t, R_CANCELLED); else t->cancel = 1; }   // a wait under way ends; without one the next wait does (KThread::WaitCancel)
        pthread_mutex_unlock(&G);
        regs[0] = t ? 0 : R_BAD_HANDLE; return 1;
    }
    case 0x16: {  // CloseHandle(w0): an event is freed only when both ends are closed; after a thread handle is closed the slot is recycled, and the object is freed once the thread has also exited
        pthread_mutex_lock(&G);
        unsigned i = (uint32_t)regs[0] - 0x1000;
        int ty = (i > 0 && i < MAX_H) ? atomic_load_explicit(&g_h[i].type, memory_order_relaxed) : O_FREE;
        if (ty == O_EVENT_R || ty == O_EVENT_W) {
            if (ty == O_EVENT_W) se_unbind((uint32_t)regs[0]);
            event_t *e = atomic_load_explicit(&g_h[i].obj, memory_order_relaxed); if (--e->refs == 0) free(e);
            atomic_store_explicit(&g_h[i].type, O_FREE, memory_order_release);
            atomic_store_explicit(&g_h[i].obj, NULL, memory_order_release);
        } else if (ty == O_THREAD) {
            thr_t *t = atomic_load_explicit(&g_h[i].obj, memory_order_relaxed);
            // Set bit 31 to block new lock-free h_pin_thread readers, then wait for any in-flight reader to unpin.
            atomic_fetch_or_explicit(&g_h[i].pin, 0x80000000u, memory_order_acq_rel);
            while ((atomic_load_explicit(&g_h[i].pin, memory_order_acquire) & 0x7fffffffu) != 0)
                sched_yield();
            atomic_store_explicit(&g_h[i].type, O_FREE, memory_order_release);
            atomic_store_explicit(&g_h[i].obj, NULL, memory_order_release);
            atomic_store_explicit(&g_h[i].pin, 0, memory_order_release);
            t->closed = 1;
            if (!atomic_load_explicit(&t->started, memory_order_relaxed)) pthread_cond_signal(&t->cv);
            else thr_try_free(t);
        }
        pthread_mutex_unlock(&G);
        regs[0] = 0; return 1;
    }
    }
    return 0;
}

// ---------- SystemEvent of the service layer ----------
// Real device: the service hands the read end of a kernel event to the client, and the guest waits on it through SDK nn::os. Host: on a guest thread, call the SDK's own
// CreateSystemEvent(inter-process=true), and the SDK creates the kernel event through SVC 0x45; the write-end handle is recorded, after which any thread (including the host audio thread) can signal it.
// The binding table (g_se) sits with the handle table at the top: CloseHandle unbinds through it
void hle_bind_system_event(void *ev, int autoclear) {      // Must be called on a guest thread (it has to execute SDK code)
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    if (wh) return;
    if (!pthread_getspecific(g_keythr)) die("hle_bind_system_event must be called on a guest thread");
    static void *create, *getw;
    if (g_is_arm32) arm32_mirror(ev, 0x40);   // an event in the host's memory: the game gets one of its own in its place
    if (!create) { create = guest_sym("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb");
                   getw = guest_sym("_ZN2nn2os30GetWritableHandleOfSystemEventEPKNS0_15SystemEventTypeE"); }
    uint32_t r = (uint32_t)guest_call(create, GUEST_P(ev), autoclear, 1, 0);
    if (r) die("CreateSystemEvent failed %#x", r);
    wh = (uint32_t)guest_call(getw, GUEST_P(ev), 0, 0, 0);
    pthread_mutex_lock(&g_se_lock);
    if (g_nse >= (int)(sizeof g_se / sizeof g_se[0])) die("SystemEvent binding table full");
    g_se[g_nse].ev = ev; g_se[g_nse].wh = wh; g_se[g_nse++].id = g_next_se_id++;
    pthread_mutex_unlock(&g_se_lock);
}
static uint32_t dup_readable_handle(uint32_t h, int required) {
    pthread_mutex_lock(&G);
    event_t *e = h_get(h, O_EVENT_R); uint32_t r = 0;
    if (e) {
        r = required ? h_new(O_EVENT_R, e) : h_try_new(O_EVENT_R, e);
        if (r) e->refs++;
    }
    pthread_mutex_unlock(&G);
    return r;
}
uint32_t hle_dup_readable_handle(uint32_t h) {   // A second read end of the same kernel event, as a service's handle copied to its client: each end closes on its own (refs); 0 if h is no read end
    return dup_readable_handle(h, 1);
}
uint32_t hle_try_dup_readable_handle(uint32_t h) { return dup_readable_handle(h, 0); }
uint32_t hle_new_event(uint32_t *write_end) {   // A new kernel event, as svcCreateEvent makes it, for a host service to copy to its client: its read end; its write end in *write_end, or none when NULL
    uint32_t h = hle_try_new_event(write_end);
    if (!h) die("cannot allocate event");
    return h;
}
uint32_t hle_try_new_event(uint32_t *write_end) {
    if (write_end) *write_end = 0;
    event_t *e = calloc(1, sizeof *e);
    if (!e) return 0;
    e->refs = write_end ? 2 : 1;
    pthread_mutex_lock(&G);
    uint32_t r = h_try_new(O_EVENT_R, e);
    if (r && write_end) {
        *write_end = h_try_new(O_EVENT_W, e);
        if (!*write_end) {
            atomic_store_explicit(&g_h[r - 0x1000].type, O_FREE, memory_order_release);
            atomic_store_explicit(&g_h[r - 0x1000].obj, NULL, memory_order_release);
            r = 0;
        }
    }
    pthread_mutex_unlock(&G);
    if (!r) free(e);
    return r;
}
uint64_t hle_system_event_binding(void *ev) {
    uint64_t id = 0;
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; i++) if (g_se[i].ev == ev) { id = g_se[i].id; break; }
    pthread_mutex_unlock(&g_se_lock);
    return id;
}
int hle_signal_system_event_binding(uint64_t binding) {
    // Match the lifetime and signal under G, just as CloseHandle removes it under
    // G: a stale producer cannot signal a new event that reuses either number.
    pthread_mutex_lock(&G);
    uint32_t wh = 0;
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; i++) if (g_se[i].id == binding) { wh = g_se[i].wh; break; }
    pthread_mutex_unlock(&g_se_lock);
    event_t *e = wh ? h_get(wh, O_EVENT_W) : NULL;
    if (e) { e->signaled = 1; wake_sync_waiters(&e->sync_waiters); }
    pthread_mutex_unlock(&G);
    return e != NULL;
}
void hle_signal_system_event(void *ev) {   // An unbound one is bound on the spot as manual-clear (only on a guest thread: off one it is skipped)
    // Lookup and signal under one hold of G: CloseHandle (which unbinds) also runs under G, so the handle cannot be closed and its number reused in between
    for (int bound = 0; ; bound = 1) {
        pthread_mutex_lock(&G);
        pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
        if (wh) {
            event_t *e = h_get(wh, O_EVENT_W);
            if (!e) die("SystemEvent write-end handle invalid %#x", wh);
            e->signaled = 1; wake_sync_waiters(&e->sync_waiters);
            pthread_mutex_unlock(&G);
            return;
        }
        pthread_mutex_unlock(&G);
        if (bound) die("SystemEvent %p still not found after binding", ev);
        // A host thread (audio, vsync) signalling an event the game has destroyed: binding needs SDK code, which only a guest thread can run, and the event is gone anyway
        // (MacNativeGames dab728a: skipped, not fatal)
        if (!pthread_getspecific(g_keythr)) { static _Atomic int once; if (!atomic_exchange(&once, 1)) LOG("[RED] SystemEvent %p signalled off a guest thread after the game destroyed it: skipped", ev); return; }
        hle_bind_system_event(ev, 0);   // guest code (SVCs take G): outside the lock
    }
}
// Signal only a bound one, from any thread; 0 when it is not bound (never bound, or the game destroyed it). For state changes the front end reports (hle_hid.c: a controller
// connected or removed), where binding on the spot is impossible off a guest thread and a destroyed event must not be bound again
int hle_signal_bound_system_event(void *ev) {
    pthread_mutex_lock(&G);
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    event_t *e = wh ? h_get(wh, O_EVENT_W) : NULL;
    if (e) { e->signaled = 1; wake_sync_waiters(&e->sync_waiters); }
    pthread_mutex_unlock(&G);
    return e != NULL;
}
void hle_clear_system_event(void *ev) {   // Clear a bound service-layer SystemEvent (any thread), as the service does when its condition ends; an unbound one has nothing to clear
    pthread_mutex_lock(&G);
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    if (wh) {
        event_t *e = h_get(wh, O_EVENT_W);
        if (!e) die("SystemEvent write-end handle invalid %#x", wh);
        e->signaled = 0;
    }
    pthread_mutex_unlock(&G);
}
