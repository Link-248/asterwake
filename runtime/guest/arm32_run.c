// 32-bit games: the running side of the translated code (window, thread state, calls into the game, diagnostics).
// From seedds/nxnative runtime/hle_arm32.c (MIT, third_party/nxnative/LICENSE).
// Guest 32-bit memory lives inside a 4 GiB reserved window (g_guest32_base, held in x28 during translated execution).
// Every host HLE / GL / libc symbol gets a synthetic 32-bit trampoline address ARM32_HLE_BASE + slot*4;
// indirect jumps to that range enter arm32_hle_dispatch(), which marshals AAPCS-VFP args to the 64-bit host C function.
#include "hle.h"
#include "arm32.h"
#include <stdatomic.h>
#include <sys/mman.h>

int g_is_arm32;
uint8_t *g_guest32_base;
uint32_t g_arm32_main_stack = ARM32_MAIN_STACK;
arm32_mod_desc_t *g_arm32_mod_dir[65536];

static _Atomic uint32_t g_aux32_next = ARM32_AUX_START;
static __thread arm32_ctx_t g_arm32_ctx;
static __thread int g_arm32_ctx_init;

uint64_t guest_ticks(void);

void arm32_runtime_init(void) {
    if (g_guest32_base) return;
    // Reserve 4 GiB + 64 KiB guard so any uxtw + small offset cannot wrap into unrelated host memory
    g_guest32_base = plat_mem_reserve(0x100010000ULL);   // on Android where graphics memory can be placed
    if (!g_guest32_base) die("arm32: cannot reserve 4 GiB guest address space (errno %d)", errno);
    if (mprotect(g_guest32_base + ARM32_TLS_START, ARM32_TLS_SIZE, PROT_READ | PROT_WRITE))
        die("arm32: mprotect TLS pool failed (errno %d)", errno);
    if (mprotect(g_guest32_base + ARM32_AUX_START, ARM32_AUX_SIZE, PROT_READ | PROT_WRITE))
        die("arm32: mprotect aux pool failed (errno %d)", errno);
    // The translated SP moves in the guest window. A larger host pthread stack cannot extend it.
    const char *env = getenv("DM_NPDM_STACK");
    uint64_t requested = env ? strtoull(env, NULL, 0) : 0;
    if (requested > ARM32_MAIN_STACK && requested <= ARM32_STACK_SIZE) g_arm32_main_stack = ((uint32_t)requested + 0xfff) & ~0xfffu;
    if (mprotect(g_guest32_base + ARM32_STACK_START, g_arm32_main_stack, PROT_READ | PROT_WRITE))
        die("arm32: mprotect main stack failed (errno %d)", errno);
    LOG("arm32: reserved 4 GiB guest window at %p", g_guest32_base);
}

void arm32_register_module(arm32_mod_desc_t *desc) {
    if (!desc || !desc->text_size) return;
    uint32_t first = desc->guest_base >> 16;
    uint64_t end = (uint64_t)desc->guest_base + desc->text_size - 1u;
    uint32_t last = end > 0xFFFFFFFFu ? 0xFFFFu : (uint32_t)(end >> 16);
    for (uint32_t p = first; p <= last; p++) g_arm32_mod_dir[p] = desc;
}

uint32_t arm32_alloc_aux(size_t size, size_t align) {
    if (align < 4) align = 4;
    uint32_t cur = atomic_load(&g_aux32_next), next;
    do {
        uint32_t aligned = (cur + (uint32_t)align - 1u) & ~((uint32_t)align - 1u);
        next = aligned + (uint32_t)size;
        if (next > ARM32_AUX_START + ARM32_AUX_SIZE) die("arm32: aux pool exhausted");
    } while (!atomic_compare_exchange_weak(&g_aux32_next, &cur, next));
    return next - (uint32_t)size;
}

// Text the host returns (host constants, settings, names): one copy for each different text, for good
// ponytail: a list to search; a hash table if a game ever holds hundreds
uint32_t arm32_dup_str(const char *s) {
    if (!s) return 0;
    if ((uint64_t)((const uint8_t *)s - g_guest32_base) < 0x100000000ull) return arm32_addr(s);
    static struct text { struct text *next; uint32_t at; } *first;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    struct text *t = first;
    while (t && strcmp(arm32_ptr(t->at), s)) t = t->next;
    if (!t) {
        size_t n = strlen(s) + 1;
        if (!(t = malloc(sizeof *t))) die("arm32: text");
        t->at = arm32_alloc_aux(n, 4); memcpy(arm32_ptr(t->at), s, n);
        t->next = first; first = t;
    }
    uint32_t at = t->at;
    pthread_mutex_unlock(&mu);
    return at;
}

arm32_ctx_t *arm32_thread_ctx(void) { return g_is_arm32 ? &g_arm32_ctx : NULL; }   // none in a 64-bit game: hle_thread.c tells the two apart by it

// The thread-local regions, one page each. A thread's page goes back when it ends: a game that starts short-lived threads all the time would run out of them
static uint32_t g_tls_free[ARM32_TLS_SIZE >> 12], g_tls_nfree, g_tls_used;   // under g_tls_mu
static pthread_mutex_t g_tls_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_tls_key;
static void tls_give(void *p) { pthread_mutex_lock(&g_tls_mu); g_tls_free[g_tls_nfree++] = (uint32_t)(uintptr_t)p; pthread_mutex_unlock(&g_tls_mu); }
static void tls_key_init(void) { if (pthread_key_create(&g_tls_key, tls_give)) die("arm32: no key for the thread-local regions"); }
static uint32_t tls_take(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, tls_key_init);
    void *had = pthread_getspecific(g_tls_key); if (had) return (uint32_t)(uintptr_t)had;   // started again on the same host thread
    pthread_mutex_lock(&g_tls_mu);
    uint32_t a = g_tls_nfree ? g_tls_free[--g_tls_nfree] : g_tls_used < ARM32_TLS_SIZE >> 12 ? ARM32_TLS_START + (g_tls_used++ << 12) : 0;
    pthread_mutex_unlock(&g_tls_mu);
    if (!a) die("arm32: more than %u threads at once", ARM32_TLS_SIZE >> 12);
    pthread_setspecific(g_tls_key, (void *)(uintptr_t)a);
    return a;
}
void arm32_thread_run(uint64_t entry, uint64_t arg, uint64_t stack_top) {
    arm32_thread_init(arm32_addr((void *)(uintptr_t)stack_top));
    arm32_call_ctx(&g_arm32_ctx, (g_arm32_ctx.r[0] = (uint32_t)arg, arm32_addr((void *)(uintptr_t)entry)));
}

void arm32_thread_init(uint32_t stack_top32) {
    arm32_ctx_t *c = &g_arm32_ctx;
    memset(c, 0, sizeof *c);
    uint32_t tlr32 = tls_take();
    uint8_t *tlr = g_guest32_base + tlr32;
    memset(tlr, 0, 0x1000u);
    // Horizon 32-bit TLR: current thread object pointer at +0x1FC (verified in RF4S sdk.bin)
    *(uint32_t *)(tlr + 0x1FC) = tlr32 + 0x200u;
    *(uint32_t *)(tlr + 0x1F8) = tlr32 + 0x200u; // harmless backup
    // Copy current thread handle if already initialized in host TLR, and point g_keytlr to 32-bit TLR
    uint8_t *host_tlr = (uint8_t *)dm_slot_get(tlr);
    if (host_tlr && *(uint32_t *)(host_tlr + 0x110)) {
        *(uint32_t *)(tlr + 0x110) = *(uint32_t *)(host_tlr + 0x110);
    } else {
        // Host-spawned helper threads (e.g. dm_guest_thread_spawn) have no Horizon thread handle;
        // assign a unique non-zero tag so SDK mutexes (SignalEvent, etc.) see a valid owner.
        static _Atomic uint32_t g_aux_tid = 0x1F000u;
        *(uint32_t *)(tlr + 0x110) = atomic_fetch_add(&g_aux_tid, 1u);
    }
    // Host-created helpers keep the inline ThreadType instead of entering the SDK thread startup.
    // ARM32 SDK mutexes read its handle at +0xf0 (SDK 9.3.1 and 16.2.4). A zero owner lets
    // another thread enter while a movie callback is signalling a MultiWait holder.
    *(uint32_t *)(tlr + 0x200 + 0xf0) = *(uint32_t *)(tlr + 0x110);
    dm_slot_set(tlr, tlr);
    // Checked service copies must follow this thread's message buffer into the 32-bit window.
    dm_guest_local.tlr = (dm_guest_span){(uintptr_t)tlr, 0x200};

    c->r[13] = stack_top32;
    c->tls32 = tlr32;
    c->svc_tramp = (void *)arm32_svc_trampoline;
    c->fallback_tramp = (void *)arm32_fallback_trampoline;
    c->cntpct_tramp = (void *)arm32_cntpct_trampoline;
    c->hle_tramp = (void *)arm32_hle_trampoline;
    c->mod_dir = g_arm32_mod_dir;
    c->guest_base = g_guest32_base;
    g_arm32_ctx_init = 1;
}

uint32_t arm32_call_ctx(arm32_ctx_t *ctx, uint32_t fn_addr32) {
    uint32_t saved_lr = ctx->r[14];
    ctx->r[14] = ARM32_RETURN_SENTINEL;
    arm32_enter(ctx, fn_addr32);
    ctx->r[14] = saved_lr;
    return ctx->r[0];
}

uint32_t arm32_call6(uint32_t fn_addr32, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3, uint32_t s0, uint32_t s1) {
    arm32_ctx_t *ctx = &g_arm32_ctx;
    if (!g_arm32_ctx_init) die("arm32_call before arm32_thread_init");
    // Save outer guest registers so re-entrant calls from inside HLE handlers preserve caller state.
    uint32_t saved_r[16];
    uint32_t saved_nzcv = ctx->nzcv, saved_qge = ctx->q_ge, saved_fnzcv = ctx->fpscr_nzcv;
    uint8_t saved_v[16 * 16];
    memcpy(saved_r, ctx->r, sizeof saved_r);
    memcpy(saved_v, ctx->v, sizeof saved_v);
    uint32_t sp = (ctx->r[13] - 16u) & ~7u;
    *(uint32_t *)(g_guest32_base + sp + 0) = s0;
    *(uint32_t *)(g_guest32_base + sp + 4) = s1;
    ctx->r[0] = r0; ctx->r[1] = r1; ctx->r[2] = r2; ctx->r[3] = r3;
    ctx->r[13] = sp;
    ctx->r[14] = ARM32_RETURN_SENTINEL;
    arm32_enter(ctx, fn_addr32);
    uint32_t ret = ctx->r[0];
    memcpy(ctx->r, saved_r, sizeof saved_r);
    memcpy(ctx->v, saved_v, sizeof saved_v);
    ctx->nzcv = saved_nzcv; ctx->q_ge = saved_qge; ctx->fpscr_nzcv = saved_fnzcv;
    return ret;
}

uint32_t arm32_call(uint32_t fn_addr32, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    return arm32_call6(fn_addr32, r0, r1, r2, r3, 0, 0);
}

uint64_t arm32_read_cntpct(void) { guest_clock_read_wait(); return guest_ticks(); }

const char *arm32_pc_desc(uint32_t pc, uint32_t *out_off) {
    arm32_mod_desc_t *d = g_arm32_mod_dir[pc >> 16];
    if (d && pc >= d->guest_base && pc < d->guest_base + d->image_size) {
        if (out_off) *out_off = pc - d->guest_base;
        return d->name;
    }
    if (out_off) *out_off = pc;
    return "?";
}

void *arm32_resolve_slow(arm32_ctx_t *ctx) {
    uint32_t pc = ctx->r[15];
    void *target = arm32_thumb_target(g_arm32_mod_dir[pc >> 16], pc);
    if (target) return target;
    uint32_t off = 0, lroff = 0;
    const char *m = arm32_pc_desc(ctx->r[15], &off);
    const char *lm = arm32_pc_desc(ctx->r[14], &lroff);
    die("arm32: bad branch target %#x (%s+%#x) lr=%#x (%s+%#x) sp=%#x r0=%#x r1=%#x r2=%#x r3=%#x",
        ctx->r[15], m, off, ctx->r[14], lm, lroff, ctx->r[13], ctx->r[0], ctx->r[1], ctx->r[2], ctx->r[3]);
}

uint32_t arm32_fallback_insn(uint32_t pc, uint32_t raw_word, arm32_ctx_t *ctx) {
    uint32_t off = 0, lroff = 0;
    const char *m = arm32_pc_desc(pc, &off);
    const char *lm = arm32_pc_desc(ctx->r[14], &lroff);
    if (raw_word == 0xE7FFDEFEu || raw_word == 0xE7F000F0u) {
        die("arm32: guest TRAP (%#010x) at %s+%#x (pc=%#x lr=%s+%#x sp=%#x r0=%#x r1=%#x)",
            raw_word, m, off, pc, lm, lroff, ctx->r[13], ctx->r[0], ctx->r[1]);
    }
    die("[RED] arm32: unimplemented ARM32 instruction %#010x at %s+%#x (pc=%#x lr=%s+%#x r0=%#x r1=%#x)",
        raw_word, m, off, pc, lm, lroff, ctx->r[0], ctx->r[1]);
    return 0;
}
