// Lock-free single-producer / single-consumer (SPSC) command encoder ring (vka_enc.c).
//
// Synchronization design:
// - Producer hot path (rec_alloc / rec_done / publish) and consumer hot path (tail publish) NEVER execute memory_order_seq_cst or `dmb ish`.
// - Producer-owned, shared-head, shared-tail, and cold futex state sit on separate 64-byte cache lines to eliminate false sharing across big.LITTLE cores.
// - Every record size is a multiple of 8 bytes, so bit 0 of the monotonic 64-bit byte cursors `head` and `tail` is always 0 and carries the sleep/wait arm bit
//   (VKA_ENC_SLEEP_BIT).
//   * Producer publish: `prev = atomic_exchange_explicit(&r->head, r->ph, memory_order_release)` (single ARMv8.1 LSE `swpl`, zero fences, touches only head's cache line).
//     If `prev & VKA_ENC_SLEEP_BIT`, producer bumps `cseq` (release) and calls `futex(FUTEX_WAKE_PRIVATE)`.
//   * Consumer sleep: reads `s = load_acquire(&r->cseq)`, then CAS `r->head: t -> t | VKA_ENC_SLEEP_BIT` (acq_rel). Single-object modification order on `r->head` guarantees
//     that any concurrent/later publish either prevents the CAS or observes `prev & VKA_ENC_SLEEP_BIT` and wakes `cseq` — mathematically zero lost wakeups without Dekker fences.
//   * Symmetric protocol on `r->tail` for producer `wait_tail`: consumer publishes via `atomic_exchange_explicit(&r->tail, t, memory_order_release)`. If `prev & VKA_ENC_SLEEP_BIT`,
//     consumer reads `pwant` (acquire): wakes `pseq` if `t >= pwant`, else re-arms bit 0 via `atomic_fetch_or_explicit(&r->tail, VKA_ENC_SLEEP_BIT, memory_order_release)`.
// - Adaptive wait before futex: raw hardware `cntvct_el0` deadline (ZERO `clock_gettime()` syscalls) with runtime-detected ARMv8.7 `FEAT_WFxT` (`wfet`, exact deadline with low
//   power and zero 100 us event-stream overshoot) or `isb`/`pause` backoff on older CPUs, defaulting to 8-12 us before parking cleanly in `FUTEX_WAIT_PRIVATE`.
#pragma once

#include <errno.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#if defined(__linux__) || defined(__ANDROID__)
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#if defined(__aarch64__)
#include <sys/auxv.h>
#ifndef AT_HWCAP2
#define AT_HWCAP2 26
#endif
#ifndef HWCAP2_WFXT
#define HWCAP2_WFXT (1UL << 31)
#endif
#endif
#elif defined(__APPLE__)
#include <pthread.h>
#include <sched.h>
#if defined(__has_include)
#if __has_include(<os/os_sync_wait_on_address.h>)
#include <os/os_sync_wait_on_address.h>
#define VKA_ENC_APPLE_ULOCK 1
#endif
#endif
#else
#include <pthread.h>
#include <sched.h>
#endif

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define VKA_ENC_TSAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__) && !defined(VKA_ENC_TSAN)
#define VKA_ENC_TSAN 1
#endif

enum {
    VKA_ENC_RING_BYTES   = 8u << 20,   // 8 MiB ring (power of 2; a heavy frame's ~8,000 draws take ~1-2 MiB)
    VKA_ENC_WRAP         = 0,
    VKA_ENC_CALL         = 1,
    VKA_ENC_SPIN_DEF_US  = 12,         // producer wait_tail spin window (us) before futex
    VKA_ENC_IDLE_DEF_US  = 8,          // consumer idle spin window (us) before futex
    VKA_ENC_BATCH_DEF    = 4096,       // bytes accumulated before publishing head
    VKA_ENC_TAIL_DEF     = 16384,      // bytes consumed before publishing tail
};

#define VKA_ENC_SLEEP_BIT UINT64_C(1)
#define VKA_ENC_A8(n) (((size_t)(n) + 7u) & ~(size_t)7u)

typedef struct { uint32_t id, size; } vka_enc_hdr;

// Compact inline payload for single-descriptor push writes (32 bytes vs 88 bytes for VkWriteDescriptorSet + info).
typedef struct {
    uint16_t binding;
    uint16_t array_elem;
    uint32_t desc_type;
    uint64_t a, b, c;
} vka_enc_push1;

// ---------- Raw hardware counter (zero syscalls on ARM64) ----------
static inline uint64_t vka_enc_cnt(void) {
#if defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}

static inline uint64_t vka_enc_cntfrq(void) {
#if defined(__aarch64__)
    static _Atomic uint64_t freq;
    uint64_t f = atomic_load_explicit(&freq, memory_order_relaxed);
    if (__builtin_expect(!f, 0)) {
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
        if (!f) f = 1000000000ull;
        atomic_store_explicit(&freq, f, memory_order_relaxed);
    }
    return f;
#else
    return 1000000000ull;
#endif
}

static inline uint64_t vka_enc_ns_to_ticks(uint64_t ns) {
    if (!ns) return 0;
#if defined(__aarch64__)
    uint64_t f = vka_enc_cntfrq();
    uint64_t t = (uint64_t)(((__uint128_t)ns * f + 999999999ull) / 1000000000ull);
    return t ? t : 1;
#else
    return ns;
#endif
}

static inline uint64_t vka_enc_ticks_to_ns(uint64_t ticks) {
    if (!ticks) return 0;
#if defined(__aarch64__)
    uint64_t f = vka_enc_cntfrq();
    return (uint64_t)(((__uint128_t)ticks * 1000000000ull) / f);
#else
    return ticks;
#endif
}

// ---------- ARMv8.7 FEAT_WFxT runtime probe & adaptive spin ----------
#if defined(__aarch64__) && (defined(__linux__) || defined(__ANDROID__)) && !defined(VKA_ENC_TSAN)
static inline int vka_enc_has_wfxt(void) {
    static _Atomic int has = -1;
    int v = atomic_load_explicit(&has, memory_order_relaxed);
    if (__builtin_expect(v < 0, 0)) {
        v = (getauxval(AT_HWCAP2) & HWCAP2_WFXT) != 0;
        atomic_store_explicit(&has, v, memory_order_relaxed);
    }
    return v;
}

// Armed exclusive wait with exact cntvct_el0 deadline: wakes immediately on a store to *a or at deadline (no 100 us event-stream overshoot).
static inline uint64_t vka_enc_wfet_word(_Atomic uint64_t *a, uint64_t old, uint64_t deadline) {
    register uint64_t x0 __asm__("x0") = deadline;
    uint64_t v;
    __asm__ volatile(
        "ldaxr %0, [%1]\n"
        "cmp %0, %2\n"
        "b.ne 1f\n"
        ".inst 0xd5031000\n"
        "b 2f\n"
        "1: clrex\n"
        "2:\n"
        : "=&r"(v)
        : "r"(a), "r"(old), "r"(x0)
        : "cc", "memory");
    return v;
}
#endif

static inline void vka_enc_cpu_pause(unsigned iters) {
    for (unsigned i = 0; i < iters; i++) {
#if defined(__aarch64__)
        __asm__ volatile("isb" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
        __asm__ volatile("pause" ::: "memory");
#else
        sched_yield();
#endif
    }
}

// Wait briefly on *a until it differs from old or cntvct reaches deadline. Zero syscalls.
static inline uint64_t vka_enc_spin_until(_Atomic uint64_t *a, uint64_t old, uint64_t deadline, unsigned *backoff) {
#if defined(__aarch64__) && (defined(__linux__) || defined(__ANDROID__)) && !defined(VKA_ENC_TSAN)
    if (vka_enc_has_wfxt()) return vka_enc_wfet_word(a, old, deadline);
#else
    (void)old;
    (void)deadline;
#endif
    vka_enc_cpu_pause(*backoff);
    if (*backoff < 4u) *backoff <<= 1;
    return atomic_load_explicit(a, memory_order_acquire);
}

// ---------- Futex / OS wait backend ----------
#if defined(__linux__) || defined(__ANDROID__)
static inline int vka_enc_fwait(_Atomic uint32_t *a, uint32_t expected, uint32_t timeout_ms) {
    struct timespec t = { (time_t)(timeout_ms / 1000u), (long)((timeout_ms % 1000u) * 1000000u) };
    long r = syscall(SYS_futex, (uint32_t *)a, FUTEX_WAIT_PRIVATE, expected, &t, NULL, 0);
    return r == 0 ? 0 : -errno;
}
static inline void vka_enc_fwake(_Atomic uint32_t *a) {
    syscall(SYS_futex, (uint32_t *)a, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}
#elif defined(VKA_ENC_APPLE_ULOCK) && !defined(VKA_ENC_TSAN)
static inline int vka_enc_fwait(_Atomic uint32_t *a, uint32_t expected, uint32_t timeout_ms) {
    int r = os_sync_wait_on_address_with_timeout((void *)a, expected, sizeof(uint32_t),
                                                 OS_SYNC_WAIT_ON_ADDRESS_NONE,
                                                 OS_CLOCK_MACH_ABSOLUTE_TIME,
                                                 (uint64_t)timeout_ms * 1000000ull);
    return r >= 0 ? 0 : -errno;
}
static inline void vka_enc_fwake(_Atomic uint32_t *a) {
    os_sync_wake_by_address_any((void *)a, sizeof(uint32_t), OS_SYNC_WAKE_BY_ADDRESS_NONE);
}
#else
// Portable fallback (macOS under TSan / non-Linux): striped mutex+condvar table keyed by address.
enum { VKA_ENC_FW_BUCKETS = 16 };
typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
} vka_enc_fw_slot;
static inline vka_enc_fw_slot *vka_enc_fw_of(const void *a) {
    static vka_enc_fw_slot slots[VKA_ENC_FW_BUCKETS] = {
        [0 ... VKA_ENC_FW_BUCKETS - 1] = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER }
    };
    uintptr_t h = (uintptr_t)a;
    return &slots[((h >> 2) ^ (h >> 7)) & (VKA_ENC_FW_BUCKETS - 1)];
}
static inline int vka_enc_fwait(_Atomic uint32_t *a, uint32_t expected, uint32_t timeout_ms) {
    vka_enc_fw_slot *s = vka_enc_fw_of(a);
    pthread_mutex_lock(&s->mu);
    int rc = 0;
    if (atomic_load_explicit(a, memory_order_acquire) == expected) {
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        uint64_t ns = (uint64_t)dl.tv_nsec + (uint64_t)timeout_ms * 1000000ull;
        dl.tv_sec += (time_t)(ns / 1000000000ull);
        dl.tv_nsec = (long)(ns % 1000000000ull);
        int pr = pthread_cond_timedwait(&s->cv, &s->mu, &dl);
        rc = pr == ETIMEDOUT ? -ETIMEDOUT : 0;
    }
    pthread_mutex_unlock(&s->mu);
    return rc;
}
static inline void vka_enc_fwake(_Atomic uint32_t *a) {
    vka_enc_fw_slot *s = vka_enc_fw_of(a);
    pthread_mutex_lock(&s->mu);
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
}
#endif

// ---------- SPSC Ring State (cache-line partitioned) ----------
typedef struct {
    // Producer-owned hot cache line
    _Alignas(64) uint8_t *ring;
    size_t mask;               // ring_size - 1 (ring_size must be a power of 2)
    size_t ring_size;
    uint64_t ph;               // producer local write cursor
    uint64_t pub;              // last published head
    uint64_t tail_cached;      // cached consumer tail (eliminates cross-core acquire loads in rec_alloc)
    uint32_t batch;            // bytes buffered before publish
    uint64_t n_calls;
    uint64_t n_total;
    uint64_t n_waits;
    uint64_t wait_ticks;

    // Shared head cursor (written by producer via exchange-release, read by consumer via load-acquire; bit 0 = consumer sleep arm)
    _Alignas(64) _Atomic uint64_t head;

    // Shared tail cursor (written by consumer via exchange-release, read by producer via load-acquire; bit 0 = producer wait arm)
    _Alignas(64) _Atomic uint64_t tail;

    // Cold synchronization / futex / tuning state
    _Alignas(64) _Atomic uint32_t cseq;
    _Atomic uint32_t pseq;
    _Atomic uint64_t pwant;
    _Atomic int csleep;        // 1 while consumer is parked on cseq (observability / diagnostics)
    _Atomic int pwait;         // 1 while producer is parked on pseq (observability / diagnostics)
    _Atomic uint64_t spin_ticks;
    _Atomic uint64_t idle_ticks;   // UINT64_MAX = follow spin_ticks
    _Atomic uint32_t tail_every;
    _Atomic uint64_t busy_ticks;
    _Atomic uint64_t wait_all_ns;
} vka_enc_ring;

static inline void vka_enc_ring_init(vka_enc_ring *r, uint8_t *buf, size_t size) {
    memset(r, 0, sizeof *r);
    r->ring = buf;
    r->ring_size = size;
    r->mask = size - 1u;
    r->batch = VKA_ENC_BATCH_DEF;
    atomic_store_explicit(&r->spin_ticks, vka_enc_ns_to_ticks((uint64_t)VKA_ENC_SPIN_DEF_US * 1000ull), memory_order_relaxed);
    atomic_store_explicit(&r->idle_ticks, vka_enc_ns_to_ticks((uint64_t)VKA_ENC_IDLE_DEF_US * 1000ull), memory_order_relaxed);
    atomic_store_explicit(&r->tail_every, VKA_ENC_TAIL_DEF, memory_order_relaxed);
}

static inline uint64_t vka_enc_head_pos(const vka_enc_ring *r) {
    return atomic_load_explicit(&r->head, memory_order_acquire) & ~VKA_ENC_SLEEP_BIT;
}

static inline uint64_t vka_enc_tail_pos(const vka_enc_ring *r) {
    return atomic_load_explicit(&r->tail, memory_order_acquire) & ~VKA_ENC_SLEEP_BIT;
}

// Producer: publish r->ph to consumer. Single release exchange; zero seq_cst / dmb ish on the fast path.
static inline void vka_enc_publish(vka_enc_ring *r) {
    uint64_t prev = atomic_exchange_explicit(&r->head, r->ph, memory_order_release);
    if (__builtin_expect((prev & VKA_ENC_SLEEP_BIT) != 0, 0)) {
        atomic_fetch_add_explicit(&r->cseq, 1u, memory_order_release);
        vka_enc_fwake(&r->cseq);
    }
}

static inline void vka_enc_flush(vka_enc_ring *r) {
    if (r->pub != r->ph) {
        r->pub = r->ph;
        vka_enc_publish(r);
    }
}

// Producer: wait until consumer tail >= want. Optional on_stall(ctx, want, elapsed_ns) callback invoked if wait > 500 ms.
static inline void vka_enc_wait_tail(vka_enc_ring *r, uint64_t want,
                                     void (*on_stall)(void *ctx, uint64_t want, uint64_t el_ns), void *stall_ctx) {
    vka_enc_flush(r);
    uint64_t raw = atomic_load_explicit(&r->tail, memory_order_acquire);
    uint64_t t = raw & ~VKA_ENC_SLEEP_BIT;
    if (t >= want) { r->tail_cached = t; return; }

    // Phase 1: short cntvct_el0-bounded adaptive spin (no syscalls).
    uint64_t lim = atomic_load_explicit(&r->spin_ticks, memory_order_relaxed);
    if (lim) {
        uint64_t dl = vka_enc_cnt() + lim;
        unsigned backoff = 1;
        for (;;) {
            raw = vka_enc_spin_until(&r->tail, raw, dl, &backoff);
            t = raw & ~VKA_ENC_SLEEP_BIT;
            if (t >= want) { r->tail_cached = t; return; }
            if ((int64_t)(vka_enc_cnt() - dl) >= 0) break;
        }
    }

    // Phase 2: futex sleep armed via bit 0 of r->tail (single-word coherence guarantees zero lost wakes).
    r->n_waits++;
    uint64_t t0 = vka_enc_cnt();
    atomic_store_explicit(&r->pwant, want, memory_order_release);
    atomic_store_explicit(&r->pwait, 1, memory_order_relaxed);
    for (;;) {
        uint32_t s = atomic_load_explicit(&r->pseq, memory_order_acquire);
        uint64_t cur = atomic_load_explicit(&r->tail, memory_order_acquire);
        t = cur & ~VKA_ENC_SLEEP_BIT;
        if (t >= want) break;
        if (!(cur & VKA_ENC_SLEEP_BIT)) {
            if (!atomic_compare_exchange_strong_explicit(&r->tail, &cur, cur | VKA_ENC_SLEEP_BIT,
                                                         memory_order_acq_rel, memory_order_acquire))
                continue;   // consumer advanced tail; re-check before sleeping
        }
        vka_enc_fwait(&r->pseq, s, 1000u);
        if (on_stall) {
            uint64_t el_ns = vka_enc_ticks_to_ns(vka_enc_cnt() - t0);
            if (el_ns > 500000000ull) on_stall(stall_ctx, want, el_ns);
        }
    }
    atomic_store_explicit(&r->pwait, 0, memory_order_relaxed);
    r->tail_cached = t;
    uint64_t wt = vka_enc_cnt() - t0;
    r->wait_ticks += wt;
    atomic_fetch_add_explicit(&r->wait_all_ns, vka_enc_ticks_to_ns(wt), memory_order_relaxed);
}

// Producer: reserve contiguous n bytes (8-byte multiple) in the ring.
static inline void *vka_enc_alloc(vka_enc_ring *r, uint32_t id, size_t n,
                                  void (*on_stall)(void *ctx, uint64_t want, uint64_t el_ns), void *stall_ctx) {
    uint64_t pos = r->ph & r->mask;
    if (__builtin_expect(pos + n > r->ring_size, 0)) {
        uint64_t rest = r->ring_size - pos;
        if (r->ph + rest - r->tail_cached > r->ring_size) {
            r->tail_cached = vka_enc_tail_pos(r);
            if (r->ph + rest - r->tail_cached > r->ring_size)
                vka_enc_wait_tail(r, r->ph + rest - r->ring_size, on_stall, stall_ctx);
        }
        vka_enc_hdr *w = (vka_enc_hdr *)(r->ring + pos);
        w->id = VKA_ENC_WRAP;
        w->size = (uint32_t)rest;
        r->ph += rest;
        pos = 0;
    }
    if (__builtin_expect(r->ph + n - r->tail_cached > r->ring_size, 0)) {
        r->tail_cached = vka_enc_tail_pos(r);
        if (r->ph + n - r->tail_cached > r->ring_size)
            vka_enc_wait_tail(r, r->ph + n - r->ring_size, on_stall, stall_ctx);
    }
    vka_enc_hdr *h = (vka_enc_hdr *)(r->ring + pos);
    h->id = id;
    h->size = (uint32_t)n;
    return h;
}

static inline void vka_enc_commit(vka_enc_ring *r, size_t n) {
    r->ph += n;
    r->n_calls++;
    r->n_total++;
    if (__builtin_expect(r->ph - r->pub >= r->batch, 0)) {
        r->pub = r->ph;
        vka_enc_publish(r);
    }
}

// Consumer: wait until head > t (adaptive cntvct_el0 spin, then clean futex park on cseq).
// Returns new head byte position (> t), or t if stopped (*stop becomes non-zero).
static inline uint64_t vka_enc_wait_head(vka_enc_ring *r, uint64_t t, const _Atomic int *stop,
                                         void (*on_timeout)(void *ctx, uint64_t h, uint64_t t), void *ctx) {
    uint64_t raw = atomic_load_explicit(&r->head, memory_order_acquire);
    uint64_t h = raw & ~VKA_ENC_SLEEP_BIT;
    if (h != t) return h;

    // Phase 1: short cntvct_el0-bounded adaptive spin (default 8 us; 0 skips straight to futex).
    uint64_t lim = atomic_load_explicit(&r->idle_ticks, memory_order_relaxed);
    if (lim == UINT64_MAX) lim = atomic_load_explicit(&r->spin_ticks, memory_order_relaxed);
    if (lim) {
        uint64_t dl = vka_enc_cnt() + lim;
        unsigned backoff = 1;
        for (;;) {
            if (stop && atomic_load_explicit(stop, memory_order_acquire)) return t;
            raw = vka_enc_spin_until(&r->head, raw, dl, &backoff);
            h = raw & ~VKA_ENC_SLEEP_BIT;
            if (h != t) return h;
            if ((int64_t)(vka_enc_cnt() - dl) >= 0) break;
        }
    }

    // Phase 2: arm VKA_ENC_SLEEP_BIT on r->head via CAS, then park in futex.
    for (;;) {
        if (stop && atomic_load_explicit(stop, memory_order_acquire)) return t;
        uint32_t s = atomic_load_explicit(&r->cseq, memory_order_acquire);
        uint64_t exp = t;
        if (!atomic_compare_exchange_strong_explicit(&r->head, &exp, t | VKA_ENC_SLEEP_BIT,
                                                     memory_order_acq_rel, memory_order_acquire)) {
            if (exp != (t | VKA_ENC_SLEEP_BIT)) return exp & ~VKA_ENC_SLEEP_BIT;
        }
        atomic_store_explicit(&r->csleep, 1, memory_order_release);
        for (;;) {
            if (stop && atomic_load_explicit(stop, memory_order_acquire)) {
                atomic_store_explicit(&r->csleep, 0, memory_order_relaxed);
                return t;
            }
            uint64_t cur = atomic_load_explicit(&r->head, memory_order_acquire);
            if (cur != (t | VKA_ENC_SLEEP_BIT)) {
                atomic_store_explicit(&r->csleep, 0, memory_order_relaxed);
                return cur & ~VKA_ENC_SLEEP_BIT;
            }
            int wr = vka_enc_fwait(&r->cseq, s, 1000u);
            if (wr == -ETIMEDOUT && on_timeout) {
                uint64_t now_h = vka_enc_head_pos(r);
                if (now_h != t) on_timeout(ctx, now_h, t);
            }
            s = atomic_load_explicit(&r->cseq, memory_order_acquire);
        }
    }
}

// Consumer: publish new tail `t`. Single release exchange on fast path; wakes producer only if bit 0 was armed.
static inline void vka_enc_publish_tail(vka_enc_ring *r, uint64_t t) {
    uint64_t prev = atomic_exchange_explicit(&r->tail, t, memory_order_release);
    if (__builtin_expect((prev & VKA_ENC_SLEEP_BIT) != 0, 0)) {
        atomic_thread_fence(memory_order_acquire);   // pairs with producer's acq_rel CAS before reading pwant
        uint64_t want = atomic_load_explicit(&r->pwant, memory_order_acquire);
        if (t >= want) {
            atomic_fetch_add_explicit(&r->pseq, 1u, memory_order_release);
            vka_enc_fwake(&r->pseq);
        } else {
            atomic_fetch_or_explicit(&r->tail, VKA_ENC_SLEEP_BIT, memory_order_release);
        }
    }
}

// Wake a parked consumer unconditionally (e.g. for clean worker shutdown in tests).
static inline void vka_enc_wake_consumer(vka_enc_ring *r) {
    atomic_fetch_add_explicit(&r->cseq, 1u, memory_order_release);
    vka_enc_fwake(&r->cseq);
}
