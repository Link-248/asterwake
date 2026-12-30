// Import resolution (implemented ones go to the host, the rest go to named stubs) and host gate dispatch.
#include "hle.h"
#include <dlfcn.h>
#include <time.h>

// ---------- Unimplemented imports: named stubs (the statically assembled stub table in entry.S, the k-th = movz x9,#k; b unimpl_entry) ----------
#define MAX_STUB 4096                 // Matches the .rept count in entry.S
static unsigned g_nstub;
static const char *g_stub_name[MAX_STUB];
static uint8_t g_stub_seen[MAX_STUB];
extern uint64_t unimpl_stubs[MAX_STUB];   // 8 bytes per stub

uint64_t unimpl_c(unsigned idx, uint64_t *regs) {
    if (!g_stub_seen[idx]) {   // once per stub (a counter in the byte wrapped every 256 calls: Ace Attorney Investigations Collection calls nnProfilerRecordHeartbeat every frame)
        g_stub_seen[idx] = 1;
        LOG("UNIMPL %s (x0=%#llx x1=%#llx x2=%#llx)", g_stub_name[idx], regs[0], regs[1], regs[2]);
    }
    return 0;
}

// Name hash over the swhle section, built at the first lookup. Startup resolution is single-threaded;
// runtime NRO relocation holds the loader's module write lock, so later lookups and stub insertions are serialized too.
// resolve_import used to strcmp its way through the whole section for every import no module defines, and
// hle_implements for every weak one: 270 entries (the HLE hooks and the libc / Vulkan / GL passthrough tables of
// hle_table.c / hle_vk.m / hle_gl.m) per lookup. These were the last by-name linear scans of the loading phase
// whose module symbol tables module_sym's hash already fixed (loader.c build_symhash, whose comment measured
// that phase at 77-86 ms of the ① load before it)
static uint32_t name_h(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }
static unsigned *g_hle_idx, g_hle_mask; static const hle_ent *g_hle_sec;
static const hle_ent *hle_find(const char *name) {
    if (!g_hle_mask) {
        unsigned long secsz;
        g_hle_sec = (const hle_ent *)plat_table("swhle", &secsz);
        unsigned n = g_hle_sec ? (unsigned)(secsz / sizeof *g_hle_sec) : 0;
        unsigned cap = 16; while (cap < n * 2) cap <<= 1;
        g_hle_idx = calloc(cap, sizeof *g_hle_idx); g_hle_mask = cap - 1;
        for (unsigned i = 0; i < n; i++)   // the first entry of a duplicated name wins, as the linear scan did
            for (unsigned j = name_h(g_hle_sec[i].name) & g_hle_mask;; j = (j + 1) & g_hle_mask) {
                if (!g_hle_idx[j]) { g_hle_idx[j] = i + 1; break; }
                if (!strcmp(g_hle_sec[g_hle_idx[j] - 1].name, g_hle_sec[i].name)) break;
            }
    }
    if (!g_hle_sec) return NULL;
    for (unsigned j = name_h(name) & g_hle_mask; g_hle_idx[j]; j = (j + 1) & g_hle_mask)
        if (!strcmp(g_hle_sec[g_hle_idx[j] - 1].name, name)) return &g_hle_sec[g_hle_idx[j] - 1];
    return NULL;
}

__attribute__((weak)) void *vka_guest_fn(const char *name) { (void)name; return NULL; }   // dm/gfx/vk_android/vka_guestvk.c
uint64_t resolve_import(module_t *m, const char *name) {
    const hle_ent *e = hle_find(name);
    if (e) {
        if (g_flag.imports) { Dl_info di; dladdr(e->fn, &di); LOG("import %s -> %s", name, di.dli_sname); }
        void *hlecount_wrap(const char *, const char *, void *); return (uint64_t)hlecount_wrap("HLE", name, e->fn);   // With DM_HLECOUNT it is a counting stub (including the libc passthrough table)
    }
    void *gvk = vka_guest_fn(name); if (gvk) return (uint64_t)gvk;   // a game that draws with Vulkan or OpenGL itself, on Android
    // Reuse the stub if one was already allocated for the same name (its own hash: the reuse scan over every stub was quadratic in the stub count)
    void *hlecount_wrap(const char *, const char *, void *);
    static unsigned *stub_idx, stub_mask;
    if (stub_idx)
        for (unsigned j = name_h(name) & stub_mask; stub_idx[j]; j = (j + 1) & stub_mask)
            if (!strcmp(g_stub_name[stub_idx[j] - 1], name)) return (uint64_t)hlecount_wrap("STUB", name, (void *)&unimpl_stubs[stub_idx[j] - 1]);
    if (g_nstub >= MAX_STUB) die("stub overflow");
    unsigned k = g_nstub++;
    g_stub_name[k] = name;
    if (!stub_idx || (unsigned)g_nstub * 2 > stub_mask + 1) {   // the first stub, or past half full: (re)build at twice the size
        unsigned cap = stub_idx ? (stub_mask + 1) * 2 : 512;
        free(stub_idx); stub_idx = calloc(cap, sizeof *stub_idx); stub_mask = cap - 1;
        for (unsigned i = 0; i < (unsigned)g_nstub; i++)
            for (unsigned j = name_h(g_stub_name[i]) & stub_mask;; j = (j + 1) & stub_mask) {
                if (!stub_idx[j]) { stub_idx[j] = i + 1; break; }
                if (!strcmp(g_stub_name[stub_idx[j] - 1], g_stub_name[i])) break;   // a duplicated name: keep the lower index
            }
    } else
        for (unsigned j = name_h(name) & stub_mask;; j = (j + 1) & stub_mask)
            if (!stub_idx[j]) { stub_idx[j] = k + 1; break; }
    (void)m;
    return (uint64_t)hlecount_wrap("STUB", name, (void *)&unimpl_stubs[k]);
}

// The host implements this import (the swhle table), without allocating a stub for it
int hle_implements(const char *name) { return hle_find(name) != NULL; }

void stubs_report(void) { LOG("stubs=%u", g_nstub); }

// ---------- Host gate dispatch ----------
// The rewriter replaces every svc #n / mrs cntpct with a call to dm_gate; here we remember, by gate block return point (absolute address), what it originally was.
// Lookup: open-addressing hash, one hit (it used to do module_of + a linear compare over 110 entries on every gate call, keyed by in-module offset, which would collide across modules).
// Order MUST match entry.S Lgate_hit comparisons!
enum { G_SVC = 0, G_CNTPCT = 1, G_CNTVCT = 2, G_OBS = 3, G_SPIN = 4, G_CNT_SAVED = 5 };
// Observation gates (inserted offline from the rewriter's OBS table): number → read-only callback; with no callback attached entry.S fast-returns without saving Q0-Q31/fpcr/fpsr
_Static_assert(OBS_MAX <= 64, "entry.S _dm_obs_fn holds 64 entries");
// Weak definitions here let unit tests that include hle.c without entry.S (t_symbols) link; when entry.S is linked its strong .bss definitions win.
__attribute__((weak, visibility("hidden"))) void (*dm_obs_fn[64])(uint64_t *regs, int param);
static int g_obs_have[OBS_MAX];
void gate_obs_set(int id, void (*fn)(uint64_t *regs, int param)) { if (id <= 0 || id >= OBS_MAX) die("observation gate number out of range %d", id); dm_obs_fn[id] = fn; }
int gate_obs_present(int id) { return id > 0 && id < OBS_MAX && g_obs_have[id]; }
// Compact 16-byte hash entry shared directly with entry.S (4 entries per cache line; orig sits in a parallel cold array for slow-path SVC/spin handlers).
typedef struct { uint64_t ret; uint32_t kind, arg; } gate_fast_t;
_Static_assert(sizeof(gate_fast_t) == 16, "entry.S indexes _dm_gate_tab with lsl #4");
#define GATE_BITS 15                     // 32768 slots, gate count ≤ 8192, load factor ≤ 1/4 (spin wait gates: Tears of the Kingdom's main has 843)
__attribute__((weak, visibility("hidden"))) gate_fast_t dm_gate_tab[1u << GATE_BITS];
static uint64_t g_gate_orig[1u << GATE_BITS];
static int g_ngate;
static inline unsigned gate_h(uint64_t a) { return (unsigned)(((a >> 2) * 0x9E3779B97F4A7C15ull) >> (64 - GATE_BITS)); }

// Seqlock-protected hardware counter calibration shared with entry.S (_dm_cnt_fast) and spin control (_dm_spin_fast).
typedef struct {
    _Atomic uint64_t seq;        // +0: 0 disabled, odd updating, even non-zero active
    uint64_t base_vct;           // +8
    uint64_t base_ticks;         // +16
    uint64_t mult;               // +24
    uint64_t lshift;             // +32
    uint64_t rshift;             // +40
} dm_cnt_fast_t;
_Static_assert(offsetof(dm_cnt_fast_t, rshift) == 40, "entry.S _dm_cnt_fast field offsets");
__attribute__((weak, visibility("hidden"))) dm_cnt_fast_t dm_cnt_fast;
__attribute__((weak, visibility("hidden"))) _Atomic uint64_t dm_spin_fast[8];
static pthread_mutex_t g_cnt_fast_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_cnt_fast_gen = 2;   // always even, non-zero

static int dm_fast_gate_enabled(void) {
    static _Atomic int v = -1;
    int r = atomic_load_explicit(&v, memory_order_relaxed);
    if (r < 0) {
        const char *e = getenv("DM_FAST_GATE");
        r = !(e && *e && atoi(e) == 0);
        atomic_store_explicit(&v, r, memory_order_relaxed);
    }
    return r;
}

// Compute exact 128-bit fixed-point (mult, lshift, rshift) for floor(delta * f_guest / f_host) via:
//   ticks = base_ticks + (umulh(delta << lshift, mult) >> rshift)
void dm_cnt_fast_scale(uint64_t f_guest, uint64_t f_host, uint64_t *mult, uint64_t *lshift, uint64_t *rshift) {
    uint64_t ls = 0, rs = 0;
    if (f_guest >= f_host) {
        while (ls < 32 && f_guest >= (f_host << ls)) ls++;
        __uint128_t q = (((__uint128_t)f_guest << (64 - ls)) + (f_host >> 1)) / f_host;
        *mult = q >= ((__uint128_t)1 << 64) ? UINT64_MAX : (uint64_t)q;
    } else {
        while (rs < 32 && (f_guest << (rs + 1)) < f_host) rs++;
        __uint128_t q = (((__uint128_t)f_guest << (64 + rs)) + (f_host >> 1)) / f_host;
        *mult = q >= ((__uint128_t)1 << 64) ? UINT64_MAX : (uint64_t)q;
    }
    *lshift = ls;
    *rshift = rs;
}

// Update or disable the inline cntvct_el0 fast path (called by hle_os.c on calibration, freeze, unfreeze, DM_DETCLOCK).
void dm_gate_clock_sync(int fast_ok, uint64_t base_vct, uint64_t base_ticks, int ounce) {
    pthread_mutex_lock(&g_cnt_fast_mu);
    if (!fast_ok || !dm_fast_gate_enabled()) {
        atomic_store_explicit(&dm_cnt_fast.seq, 0, memory_order_release);
        pthread_mutex_unlock(&g_cnt_fast_mu);
        return;
    }
#ifdef __aarch64__
    uint64_t frq = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    if (!frq) {
        atomic_store_explicit(&dm_cnt_fast.seq, 0, memory_order_release);
        pthread_mutex_unlock(&g_cnt_fast_mu);
        return;
    }
    uint64_t f_guest = ounce ? 31250000ull : 19200000ull;
    uint64_t mult = 0, ls = 0, rs = 0;
    dm_cnt_fast_scale(f_guest, frq, &mult, &ls, &rs);
    uint64_t gen = g_cnt_fast_gen;
    g_cnt_fast_gen += 2;
    if (!g_cnt_fast_gen) g_cnt_fast_gen = 2;
    // Publish odd sequence (forces concurrent readers onto slow path), fence, write fields, publish even sequence
    atomic_store_explicit(&dm_cnt_fast.seq, gen - 1, memory_order_release);
    atomic_thread_fence(memory_order_seq_cst);
    dm_cnt_fast.base_vct = base_vct;
    dm_cnt_fast.base_ticks = base_ticks;
    dm_cnt_fast.mult = mult;
    dm_cnt_fast.lshift = ls;
    dm_cnt_fast.rshift = rs;
    atomic_store_explicit(&dm_cnt_fast.seq, gen, memory_order_release);
#else
    (void)base_vct; (void)base_ticks; (void)ounce;
    atomic_store_explicit(&dm_cnt_fast.seq, 0, memory_order_release);
#endif
    pthread_mutex_unlock(&g_cnt_fast_mu);
}

void dm_gate_spin_suspend(int on) {
    atomic_store_explicit(&dm_spin_fast[0], (uint64_t)(on || !dm_fast_gate_enabled()), memory_order_release);
}

// Weak hooks: hle_os.c provides dm_os_clock_refresh; hle_thread.c provides dm_spin_fast_budget.
// Unit tests linked without them (t_counter_gate) keep the slow path cleanly.
__attribute__((weak)) void dm_os_clock_refresh(void) {}
__attribute__((weak)) uint32_t dm_spin_fast_budget(void) { return 0; }

void gate_register(uint64_t ret_abs, const char *kind, int arg, uint64_t orig) {
    int k = !strcmp(kind, "svc") ? G_SVC : !strcmp(kind, "cntpct") ? G_CNTPCT : !strcmp(kind, "cntvct") ? G_CNTVCT : !strcmp(kind, "obs") ? G_OBS : !strcmp(kind, "spin") ? G_SPIN : -1;
    if (k < 0) die("unknown gate kind %s", kind);
    if ((k == G_CNTPCT || k == G_CNTVCT) && (arg == 18 || arg == 29 || arg == 30)) k = G_CNT_SAVED;
    if (k == G_OBS) { if ((arg & 0xff) <= 0 || (arg & 0xff) >= OBS_MAX) die("observation gate number out of range %d", arg & 0xff); g_obs_have[arg & 0xff] = 1; }
    if (++g_ngate > (1 << GATE_BITS) / 4) die("gate overflow");
    unsigned i = gate_h(ret_abs);
    while (dm_gate_tab[i].ret) { if (dm_gate_tab[i].ret == ret_abs) die("gate registered twice %#llx", ret_abs); i = (i + 1) & ((1u << GATE_BITS) - 1); }
    dm_gate_tab[i] = (gate_fast_t){ret_abs, (uint32_t)k, (uint32_t)arg};
    g_gate_orig[i] = orig;
}

uint64_t svc_dispatch(int num, uint64_t *regs, uint64_t orig_addr);   // hle_svc.c

// The suspend gate is hle_os.c's (dm_guest_suspend); units linked without it (host unit tests) take this one, which never suspends
__attribute__((weak)) void dm_guest_suspend_wait(void) {}

uint64_t gate_dispatch(uint64_t ret_addr, uint64_t *regs) {
    for (unsigned i = gate_h(ret_addr);; i = (i + 1) & ((1u << GATE_BITS) - 1)) {
        const gate_fast_t *g = &dm_gate_tab[i];
        if (g->ret == ret_addr) switch (g->kind) {
            case G_CNTPCT: case G_CNTVCT: {
                guest_clock_read_wait();
                if (!atomic_load_explicit(&dm_cnt_fast.seq, memory_order_relaxed)) dm_os_clock_refresh();
                uint64_t t = guest_ticks();    // the system counter (19.2 / 31.25 MHz); original instruction mrs xN, cntpct_el0, arg = N
                regs[g->arg] = t;
                return t;
            }
            case G_CNT_SAVED: {   // entry.S skips x18 and returns through regs[30]. The gate block pops the guest's x29/x30 from its own stack.
                guest_clock_read_wait();
                if (!atomic_load_explicit(&dm_cnt_fast.seq, memory_order_relaxed)) dm_os_clock_refresh();
                uint64_t t = guest_ticks();
                if (g->arg == 18) dm_slot_set(18, (void *)(uintptr_t)t);
                else ((uint64_t *)(uintptr_t)regs[99])[g->arg - 29] = t;
                return t;
            }
            case G_OBS: if (dm_obs_fn[g->arg & 0xff]) dm_obs_fn[g->arg & 0xff](regs, (int)g->arg >> 8); return 0;   // dm_gate writes x0–x29 back: the original values, unless the callback changed one (OBS_STDALLOC_INIT)
            case G_SPIN: {   // a pass of a spin wait loop (patch_nso.py "Spin waits"), where the thread may sleep (hle_thread.c dm_spin_wait): inside an SVC frame, so that a thread paused there has its context
                void thr_svc_enter(uint64_t *, uint64_t), thr_svc_leave(void), dm_spin_wait(uint64_t, uint64_t);
                uint64_t orig = g_gate_orig[i];
                thr_svc_enter(regs, orig); dm_guest_suspend_wait(); dm_spin_wait(ret_addr, orig); thr_svc_leave();
                if (dm_fast_gate_enabled()) {
                    uint32_t budget = dm_spin_fast_budget();
                    if (budget) regs[31] = (0x5350494eull << 32) | budget;
                }
                return 0; }
            default: {   // register the gate frame on SVC entry / exit: it is the context of a paused thread (hle_thread.c)
                void thr_svc_enter(uint64_t *, uint64_t), thr_svc_leave(void);
                uint64_t orig = g_gate_orig[i];
                thr_svc_enter(regs, orig); dm_guest_suspend_wait(); uint64_t r = svc_dispatch((int)g->arg, regs, orig); thr_svc_leave(); return r; }   // a suspended app stops here (hle_os.c dm_guest_suspend)
        }
        if (!g->ret) die("unknown gate at %#llx", ret_addr);
    }
}
