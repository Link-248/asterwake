// Unit test & microbenchmark for fast _dm_gate paths in entry.S + hle.c + hle_os.c:
//  1. 128-bit umulh fixed-point scaling exactness across common ARM64 SoC frequencies x Switch 1/2 tick rates.
//  2. Live _dm_gate execution checking full register preservation (x0..x30, xzr, x18, q0..q31, NZCV, FPCR, FPSR,
//     and untouched stack below guest sp) across cntpct, cntvct, spin, obs, and svc gates.
//  3. Guest clock freeze/unfreeze transition (fast path disabled while frozen, seamlessly restored on unfreeze).
//  4. Microbenchmark comparing slow path vs fast path ns/call for cntpct and spin gates.
#include "../dm.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;
struct dm_flags g_flag;
uint64_t g_t0_ns;
module_t *g_mod;
int g_nmod;
__thread _Atomic int dm_host_work;

void guest_thread_init(void);
void guest_gate_stack(int own_stack);
void gate_register(uint64_t ret, const char *kind, int arg, uint64_t orig);
void dm_cnt_fast_scale(uint64_t f_guest, uint64_t f_host, uint64_t *mult_out, uint64_t *lshift_out, uint64_t *rshift_out);
void dm_gate_clock_sync(int fast_ok, uint64_t base_vct, uint64_t base_ticks, int ounce);
void dm_gate_spin_suspend(int on);
void dm_os_clock_refresh(void);
uint64_t guest_ticks(void);
void guest_clock_freeze_for(int reason, int on);

void *module_sym(module_t *m, const char *name) { (void)m; (void)name; return NULL; }
void *guest_sym(const char *name) { (void)name; return NULL; }
int dm_sdk_ounce(void) { return 0; }
void dm_guest_clock_advanced(void) {}
void crash_watch_frame(void) {}
int dm_is_guest_thread(void) { return 1; }
void dm_thread_returned(void) { abort(); }
void thr_svc_enter(uint64_t *r, uint64_t pc) { (void)r; (void)pc; }
void thr_svc_leave(void) {}

static int g_spin_calls;
static uint32_t g_spin_next_budget;
void dm_spin_wait(uint64_t a, uint64_t b) { (void)a; (void)b; g_spin_calls++; }
uint32_t dm_spin_fast_budget(void) { uint32_t b = g_spin_next_budget; g_spin_next_budget = 0; return b; }

static int g_svc_calls;
static uint32_t g_svc_set_fpcr;
uint64_t svc_dispatch(int n, uint64_t *r, uint64_t pc) {
    (void)pc;
    g_svc_calls++;
    if (n == 0x22) r[98] = g_svc_set_fpcr;   // test FPCR restore when modified by SVC
    r[0] = (uint64_t)n + 0x1000;
    return 0;
}

typedef struct {
    uint64_t x[31];       // +0..+247  (x0..x30; x[18] unused by host, checked via dm_slot_get(18))
    uint64_t nzcv;        // +248
    uint64_t fpcr;        // +256
    uint64_t fpsr;        // +264
    uint64_t canary_ok;   // +272
    __uint128_t q[32];    // +288..+799 (16-byte aligned)
} __attribute__((aligned(16))) probe_state_t;
_Static_assert(offsetof(probe_state_t, nzcv) == 248, "nzcv off");
_Static_assert(offsetof(probe_state_t, q) == 288, "q off");

// Executes a single real rewritten gate block (`stp x29,x30,[sp,#-16]!; blr x30; ldp x29,x30,[sp],#16`)
// with every GPR x0..x30 (except x18), q0..q31, NZCV, FPCR, FPSR loaded from `in` and captured into `out`,
// plus verifies 64 bytes below guest sp are never touched.
void gate_probe(void *gate, const uint32_t *site, const probe_state_t *in, probe_state_t *out);
void gate_bench(void *gate, const uint32_t *site, uint64_t iters);
extern const uint32_t probe_sites[];

__asm__(
    ".text\n.p2align 2\n"
    ".globl _gate_probe\n_gate_probe:\n"
    // Save host callee-saved registers + args on host stack
    "stp x29, x30, [sp, #-16]!\n"
    "stp x19, x20, [sp, #-16]!\n"
    "stp x21, x22, [sp, #-16]!\n"
    "stp x23, x24, [sp, #-16]!\n"
    "stp x25, x26, [sp, #-16]!\n"
    "stp x27, x28, [sp, #-16]!\n"
    "stp d8,  d9,  [sp, #-16]!\n"
    "stp d10, d11, [sp, #-16]!\n"
    "stp d12, d13, [sp, #-16]!\n"
    "stp d14, d15, [sp, #-16]!\n"
    "stp x0,  x1,  [sp, #-16]!\n"   // [sp+16]: gate, site
    "stp x2,  x3,  [sp, #-16]!\n"   // [sp+0]:  in, out
    // Save host FPCR/FPSR and allocate 64B below-sp canary zone
    "mrs x10, fpcr\nmrs x11, fpsr\n"
    "stp x10, x11, [sp, #-16]!\n"   // now: [sp]=host fpcr/fpsr, [sp+16]=in/out, [sp+32]=gate/site
    // Stash pointers in callee-saved space above canary: allocate 96 bytes (64B canary below guest sp + 32B scratch)
    "sub sp, sp, #96\n"
    // Fill 64-byte canary at [sp, #0..#63] (which will sit below guest sp = sp + 64!)
    "movz x12, #0xBEEF\nmovk x12, #0xCAFE, lsl #16\nmovk x12, #0xDEAD, lsl #32\nmovk x12, #0xF00D, lsl #48\n"
    "stp x12, x12, [sp, #0]\n"
    "stp x12, x12, [sp, #16]\n"
    "stp x12, x12, [sp, #32]\n"
    "stp x12, x12, [sp, #48]\n"
    // Save gate/site/out at [sp, #64..#87] -> guest sp will be sp + 64, so push gate/site/out BEFORE canary instead!
    "add sp, sp, #96\n"             // undo
    // Correct layout: [sp+160..]: saved host regs; [sp+144]: gate,site; [sp+128]: in,out; [sp+112]: host fpcr/fpsr;
    // guest sp = sp + 64 -> canary lives at [guest_sp - 80 .. guest_sp - 16]? Wait: gate block does `stp x29,x30,[sp,#-16]!`
    // so guest_sp - 16 IS legitimately used by the gate block! The zone BELOW the gate block's push is [guest_sp - 80 .. guest_sp - 17]!
    "sub sp, sp, #80\n"             // [sp+0..+63] = 64B canary below gate block's push; guest_sp = sp + 80
    "movz x12, #0xBEEF\nmovk x12, #0xCAFE, lsl #16\nmovk x12, #0xDEAD, lsl #32\nmovk x12, #0xF00D, lsl #48\n"
    "stp x12, x12, [sp, #0]\n"
    "stp x12, x12, [sp, #16]\n"
    "stp x12, x12, [sp, #32]\n"
    "stp x12, x12, [sp, #48]\n"
    "add sp, sp, #80\n"             // sp = guest_sp (canary sits at [sp-80 .. sp-17], untouched by gate block's [sp-16]!)
    // Load in (x2), gate (x0), site (x1) from [sp+16] and [sp+32]
    "ldr x9, [sp, #16]\n"           // x9 = in
    // Load q0..q31 from in->q
    "add x10, x9, #288\n"
    "ldp q0,  q1,  [x10, #0]\n"   "ldp q2,  q3,  [x10, #32]\n"
    "ldp q4,  q5,  [x10, #64]\n"  "ldp q6,  q7,  [x10, #96]\n"
    "ldp q8,  q9,  [x10, #128]\n" "ldp q10, q11, [x10, #160]\n"
    "ldp q12, q13, [x10, #192]\n" "ldp q14, q15, [x10, #224]\n"
    "ldp q16, q17, [x10, #256]\n" "ldp q18, q19, [x10, #288]\n"
    "ldp q20, q21, [x10, #320]\n" "ldp q22, q23, [x10, #352]\n"
    "ldp q24, q25, [x10, #384]\n" "ldp q26, q27, [x10, #416]\n"
    "ldp q28, q29, [x10, #448]\n" "ldp q30, q31, [x10, #480]\n"
    // Load FPCR, FPSR, NZCV from in
    "ldr x10, [x9, #256]\nmsr fpcr, x10\n"
    "ldr x10, [x9, #264]\nmsr fpsr, x10\n"
    "ldr x10, [x9, #248]\nmsr nzcv, x10\n"
    // Load guest x29, x30 and push gate block frame [sp, #-16]!
    "ldp x29, x30, [x9, #232]\n"
    "stp x29, x30, [sp, #-16]!\n"
    // Note: sp is now guest_sp - 16, so saved [sp+16]=host fpcr/fpsr, [sp+32]=in/out, [sp+48]=gate/site!
    // Load remaining GPRs from x9 (in); keep x9 last, put gate in x30 and site in x29 before jumping?
    // Wait: gate block expects x30 = gate and jumps to site (`blr x30; ldp x29,x30,[sp],#16; b Lprobe_done`)!
    // So load x0..x28 (skipping x18 and x9), load gate->x30, site->x29 (Wait: site doesn't need x29, it can be jumped to via x29! And x29 was already pushed on [sp]!).
    "ldp x0,  x1,  [x9, #0]\n"    "ldp x2,  x3,  [x9, #16]\n"
    "ldp x4,  x5,  [x9, #32]\n"   "ldp x6,  x7,  [x9, #48]\n"
    "ldr x8,  [x9, #64]\n"
    "ldp x10, x11, [x9, #80]\n"   "ldp x12, x13, [x9, #96]\n"
    "ldp x14, x15, [x9, #112]\n"  "ldp x16, x17, [x9, #128]\n"
    "ldr x19, [x9, #152]\n"
    "ldp x20, x21, [x9, #160]\n"  "ldp x22, x23, [x9, #176]\n"
    "ldp x24, x25, [x9, #192]\n"  "ldp x26, x27, [x9, #208]\n"
    "ldr x28, [x9, #224]\n"
    "ldp x30, x29, [sp, #48]\n"   // x30 = gate, x29 = site (original guest x29/x30 live at [sp, #0/#8]!)
    "ldr x9,  [x9, #72]\n"        // load guest x9 last
    "br  x29\n"                   // jump to site: `blr x30; ldp x29, x30, [sp], #16; b Lprobe_done`

    ".globl _probe_sites\n_probe_sites:\n"
    ".rept 80\n"
    "blr x30\n"
    "ldp x29, x30, [sp], #16\n"
    "b Lprobe_done\n"
    ".endr\n"

    "Lprobe_done:\n"
    // sp is back at guest_sp; [sp+0]=host fpcr/fpsr, [sp+16]=in, [sp+24]=out.
    // Spill x9, x10 temporarily above nothing? No: use [sp, #-16] (the gate block slot, above the canary at [sp-80..sp-17]!).
    "stp x9, x10, [sp, #-16]\n"
    "ldr x9, [sp, #24]\n"         // x9 = out
    // Save NZCV immediately before any flag-modifying instruction
    "mrs x10, nzcv\nstr x10, [x9, #248]\n"
    "mrs x10, fpcr\nstr x10, [x9, #256]\n"
    "mrs x10, fpsr\nstr x10, [x9, #264]\n"
    // Save all GPRs x0..x30 into out->x
    "stp x0,  x1,  [x9, #0]\n"    "stp x2,  x3,  [x9, #16]\n"
    "stp x4,  x5,  [x9, #32]\n"   "stp x6,  x7,  [x9, #48]\n"
    "str x8,  [x9, #64]\n"
    "ldp x0,  x1,  [sp, #-16]\n"  // recover post-gate x9, x10
    "stp x0,  x1,  [x9, #72]\n"
    "str x11, [x9, #88]\n"
    "stp x12, x13, [x9, #96]\n"   "stp x14, x15, [x9, #112]\n"
    "stp x16, x17, [x9, #128]\n"  "str x19, [x9, #152]\n"
    "stp x20, x21, [x9, #160]\n"  "stp x22, x23, [x9, #176]\n"
    "stp x24, x25, [x9, #192]\n"  "stp x26, x27, [x9, #208]\n"
    "str x28, [x9, #224]\n"       "stp x29, x30, [x9, #232]\n"
    // Save q0..q31 into out->q
    "add x10, x9, #288\n"
    "stp q0,  q1,  [x10, #0]\n"   "stp q2,  q3,  [x10, #32]\n"
    "stp q4,  q5,  [x10, #64]\n"  "stp q6,  q7,  [x10, #96]\n"
    "stp q8,  q9,  [x10, #128]\n" "stp q10, q11, [x10, #160]\n"
    "stp q12, q13, [x10, #192]\n" "stp q14, q15, [x10, #224]\n"
    "stp q16, q17, [x10, #256]\n" "stp q18, q19, [x10, #288]\n"
    "stp q20, q21, [x10, #320]\n" "stp q22, q23, [x10, #352]\n"
    "stp q24, q25, [x10, #384]\n" "stp q26, q27, [x10, #416]\n"
    "stp q28, q29, [x10, #448]\n" "stp q30, q31, [x10, #480]\n"
    // Verify 64-byte canary at [sp-80 .. sp-17]
    "movz x12, #0xBEEF\nmovk x12, #0xCAFE, lsl #16\nmovk x12, #0xDEAD, lsl #32\nmovk x12, #0xF00D, lsl #48\n"
    "mov x13, #1\n"
    "sub x14, sp, #80\n"
    "mov x15, #8\n"
    "1:\n"
    "ldr x16, [x14], #8\n"
    "cmp x16, x12\n"
    "csel x13, x13, xzr, eq\n"
    "subs x15, x15, #1\n"
    "b.ne 1b\n"
    "str x13, [x9, #272]\n"
    // Restore host FPCR/FPSR and callee-saved regs
    "ldp x10, x11, [sp], #16\n"
    "msr fpcr, x10\nmsr fpsr, x11\n"
    "add sp, sp, #32\n"           // pop in/out and gate/site
    "ldp d14, d15, [sp], #16\n"
    "ldp d12, d13, [sp], #16\n"
    "ldp d10, d11, [sp], #16\n"
    "ldp d8,  d9,  [sp], #16\n"
    "ldp x27, x28, [sp], #16\n"
    "ldp x25, x26, [sp], #16\n"
    "ldp x23, x24, [sp], #16\n"
    "ldp x21, x22, [sp], #16\n"
    "ldp x19, x20, [sp], #16\n"
    "ldp x29, x30, [sp], #16\n"
    "ret\n"

    // Tight benchmark loop: calls site `iters` times with real gate block prologue/epilogue
    ".globl _gate_bench\n_gate_bench:\n"
    "stp x29, x30, [sp, #-16]!\n"
    "stp x19, x20, [sp, #-16]!\n"
    "stp x21, x22, [sp, #-16]!\n"
    "mov x19, x0\n"               // gate
    "mov x20, x1\n"               // site (points to `blr x30; ldp x29,x30,[sp],#16; b Lbench_cont`)
    "mov x21, x2\n"               // iters
    "Lbench_loop:\n"
    "cbz x21, Lbench_end\n"
    "sub x21, x21, #1\n"
    "stp x29, x30, [sp, #-16]!\n"
    "mov x30, x19\n"
    "br  x20\n"
    ".globl _bench_site_cnt\n_bench_site_cnt:\n"
    "blr x30\n"
    "ldp x29, x30, [sp], #16\n"
    "b Lbench_loop\n"
    ".globl _bench_site_cnt_slow\n_bench_site_cnt_slow:\n"
    "blr x30\n"
    "ldp x29, x30, [sp], #16\n"
    "b Lbench_loop\n"
    ".globl _bench_site_spin\n_bench_site_spin:\n"
    "blr x30\n"
    "ldp x29, x30, [sp], #16\n"
    "b Lbench_loop\n"
    "Lbench_end:\n"
    "ldp x21, x22, [sp], #16\n"
    "ldp x19, x20, [sp], #16\n"
    "ldp x29, x30, [sp], #16\n"
    "ret\n"
);

extern const uint32_t bench_site_cnt[], bench_site_cnt_slow[], bench_site_spin[];

static void fill_pattern(probe_state_t *s, uint64_t seed, uint64_t nzcv) {
    memset(s, 0, sizeof *s);
    for (int i = 0; i < 31; i++) s->x[i] = 0x1111000000000000ull + ((uint64_t)i << 40) + seed * 0x9E3779B97F4A7C15ull + (uint64_t)i;
    s->nzcv = nzcv;
    s->fpcr = 0;
    s->fpsr = 0;
    for (int i = 0; i < 32; i++) {
        uint64_t lo = 0xAA00000000000000ull | ((uint64_t)i << 32) | (seed & 0xffffffffu);
        uint64_t hi = 0xBB00000000000000ull | ((uint64_t)i << 32) | (~seed & 0xffffffffu);
        s->q[i] = ((__uint128_t)hi << 64) | lo;
    }
}

static void check_preserved(const probe_state_t *in, const probe_state_t *out, int modified_reg, uint64_t expected_fpcr, const char *label) {
    if (!out->canary_ok) { fprintf(stderr, "FAIL %s: stack canary below guest sp was corrupted!\n", label); abort(); }
    for (int r = 0; r < 31; r++) {
        if (r == 18 || r == modified_reg) continue;
        if (out->x[r] != in->x[r]) {
            fprintf(stderr, "FAIL %s: x%d clobbered: got %#" PRIx64 ", expected %#" PRIx64 "\n", label, r, out->x[r], in->x[r]);
            abort();
        }
    }
    if (out->nzcv != in->nzcv) {
        fprintf(stderr, "FAIL %s: NZCV clobbered: got %#" PRIx64 ", expected %#" PRIx64 "\n", label, out->nzcv, in->nzcv);
        abort();
    }
    if (out->fpcr != expected_fpcr) {
        fprintf(stderr, "FAIL %s: FPCR mismatch: got %#" PRIx64 ", expected %#" PRIx64 "\n", label, out->fpcr, expected_fpcr);
        abort();
    }
    if (out->fpsr != in->fpsr) {
        fprintf(stderr, "FAIL %s: FPSR clobbered: got %#" PRIx64 ", expected %#" PRIx64 "\n", label, out->fpsr, in->fpsr);
        abort();
    }
    for (int v = 0; v < 32; v++) {
        if (out->q[v] != in->q[v]) {
            fprintf(stderr, "FAIL %s: q%d clobbered!\n", label, v);
            abort();
        }
    }
}

static void test_umulh_math(void) {
    const uint64_t host_freqs[] = {13000000ull, 19200000ull, 24000000ull, 26000000ull, 38400000ull, 100000000ull, 1000000000ull};
    const uint64_t guest_freqs[] = {19200000ull, 31250000ull};
    const uint64_t test_deltas[] = {0, 1, 2, 7, 13, 100, 999, 1000000ull, 19200000ull, 1000000000ull, 3600000000000ull, 86400000000000ull};
    for (size_t gi = 0; gi < sizeof guest_freqs / sizeof guest_freqs[0]; gi++) {
        for (size_t hi = 0; hi < sizeof host_freqs / sizeof host_freqs[0]; hi++) {
            uint64_t fg = guest_freqs[gi], fh = host_freqs[hi];
            uint64_t mult = 0, ls = 0, rs = 0;
            dm_cnt_fast_scale(fg, fh, &mult, &ls, &rs);
            assert(mult != 0);
            for (size_t di = 0; di < sizeof test_deltas / sizeof test_deltas[0]; di++) {
                uint64_t d = test_deltas[di];
                // Skip deltas that would overflow (d << ls) after ~100 days at 1 GHz
                if (ls && d >= (1ull << (64 - ls))) continue;
                uint64_t exact = (uint64_t)(((__uint128_t)d * fg) / fh);
                uint64_t shifted = d << ls;
                uint64_t hi64 = (uint64_t)(((__uint128_t)shifted * mult) >> 64);
                uint64_t approx = hi64 >> rs;
                uint64_t diff = approx > exact ? approx - exact : exact - approx;
                if (diff > 1) {
                    fprintf(stderr, "FAIL umulh fg=%" PRIu64 " fh=%" PRIu64 " d=%" PRIu64 ": approx=%" PRIu64 " exact=%" PRIu64 "\n",
                            fg, fh, d, approx, exact);
                    abort();
                }
            }
        }
    }
    puts("PASS: 128-bit umulh cntvct->guest ticks exact (<=1 tick) across all ARM64 SoC frequencies x Switch 1/2");
}

static void *unfreeze_after(void *arg) {
    (void)arg;
    usleep(15000);
    guest_clock_freeze_for(1, 0);
    return NULL;
}

int main(void) {
    alarm(20);
    test_umulh_math();

    plat_slots_init();
    guest_thread_init();
    guest_gate_stack(0);
    // Warm up and verify cntvct_el0 against host monotonic clock so fast path activates BEFORE Test 1!
    dm_os_clock_refresh();   // sample #1 (records ns0, v0)
    usleep(2500);
    dm_os_clock_refresh();   // sample #2 (>= 1 ms elapsed -> verifies cntfrq_el0 and publishes dm_cnt_fast.seq!)
    uint64_t t_now = guest_ticks();
    assert(t_now > 0);

    void *gate = dm_slot_get(gate);
    const uint64_t nzcvs[4] = {0x00000000ull, 0x50000000ull, 0xA0000000ull, 0xF0000000ull};

    // 1. Test ALL 32 target registers (x0..x30, xzr) on cntpct AND cntvct through live _dm_gate
    for (int reg = 0; reg < 32; reg++) {
        const uint32_t *site_p = probe_sites + 3 * reg;
        const uint32_t *site_v = probe_sites + 3 * (32 + reg);
        gate_register((uintptr_t)(site_p + 1), "cntpct", reg, 0);
        gate_register((uintptr_t)(site_v + 1), "cntvct", reg, 0);
        for (int which = 0; which < 2; which++) {
            const uint32_t *site = which ? site_v : site_p;
            probe_state_t in, out;
            fill_pattern(&in, (uint64_t)(reg * 7 + which + 1), nzcvs[(reg + which) & 3]);
            void *x18_init = (void *)(uintptr_t)(0x181818180000ull + (uint64_t)reg);
            dm_slot_set(18, x18_init);
            uint64_t before = guest_ticks();
            gate_probe(gate, site, &in, &out);
            uint64_t after = guest_ticks();
            check_preserved(&in, &out, reg == 31 ? -1 : reg, in.fpcr, which ? "cntvct" : "cntpct");
            uint64_t got = (reg == 18) ? (uintptr_t)dm_slot_get(18) : (reg == 31 ? before : out.x[reg]);
            if (reg != 18) assert(dm_slot_get(18) == x18_init);
            // Allow +-200 ticks (~10 us) slack for clock read jitter around fast path
            if (got + 200 < before || got > after + 200) {
                fprintf(stderr, "FAIL %s x%d: got=%" PRIu64 " outside [%" PRIu64 ", %" PRIu64 "]\n",
                        which ? "cntvct" : "cntpct", reg, got, before, after);
                abort();
            }
        }
    }
    puts("PASS: _dm_gate cntpct/cntvct fast path preserves all x0..x30, x18, q0..q31, NZCV, FPCR, FPSR & below-sp canary for all 32 target regs");

    // 2. Test clock freeze/unfreeze (fast path MUST disable while frozen so guest_clock_read_wait blocks,
    //    and elapsed frozen time is excluded once unfrozen)
    {
        const uint32_t *site = probe_sites + 3 * 0;   // cntpct -> x0
        probe_state_t in, out1, out2;
        fill_pattern(&in, 1234, 0xA0000000ull);
        gate_probe(gate, site, &in, &out1);
        guest_clock_freeze_for(1, 1);
        pthread_t uf;
        assert(!pthread_create(&uf, NULL, unfreeze_after, NULL));
        uint64_t t_wall0 = now_ns();
        gate_probe(gate, site, &in, &out2);
        uint64_t t_wall_ms = (now_ns() - t_wall0) / 1000000ull;
        pthread_join(uf, NULL);
        // Must have blocked for ~15 ms while frozen (fast path disabled!), yet guest ticks advanced << 15 ms
        assert(t_wall_ms >= 10);
        assert(out2.x[0] >= out1.x[0] && out2.x[0] - out1.x[0] < 192000ull);   // < 10 ms of guest ticks despite >= 15 ms wall time
        usleep(3000);
        probe_state_t out3;
        gate_probe(gate, site, &in, &out3);
        if (!(out3.x[0] > out2.x[0] && out3.x[0] - out2.x[0] < 1920000ull)) {
            fprintf(stderr, "FAIL freeze: wall_ms=%" PRIu64 " out1=%" PRIu64 " out2=%" PRIu64 " out3=%" PRIu64 " diff=%" PRIu64 "\n",
                    t_wall_ms, out1.x[0], out2.x[0], out3.x[0], out3.x[0] - out2.x[0]);
            abort();
        }
        puts("PASS: guest_clock_freeze_for disables fast cntvct path while frozen and resumes smoothly");
    }

    // 3. Test G_SPIN inline budget fast path & suspend override
    {
        const uint32_t *site = probe_sites + 3 * 64;
        gate_register((uintptr_t)(site + 1), "spin", 0x1234, 0);
        probe_state_t in, out;
        fill_pattern(&in, 5678, 0x50000000ull);
        g_spin_calls = 0;
        g_spin_next_budget = 64;
        gate_probe(gate, site, &in, &out);   // slow path #1: arms budget=64 in regs[31]
        assert(g_spin_calls == 1);
        check_preserved(&in, &out, -1, in.fpcr, "spin-slow");
        for (int i = 0; i < 64; i++) {
            fill_pattern(&in, (uint64_t)(7000 + i), nzcvs[i & 3]);
            gate_probe(gate, site, &in, &out);
            check_preserved(&in, &out, -1, in.fpcr, "spin-fast");
        }
        assert(g_spin_calls == 1);   // all 64 iterations stayed inline in entry.S!
        gate_probe(gate, site, &in, &out);   // budget exhausted -> hits C again
        assert(g_spin_calls == 2);
        // Now arm budget=64 again and set suspend: very next pass must hit C immediately
        g_spin_next_budget = 64;
        gate_probe(gate, site, &in, &out);
        assert(g_spin_calls == 3);
        dm_gate_spin_suspend(1);
        gate_probe(gate, site, &in, &out);
        assert(g_spin_calls == 4);
        dm_gate_spin_suspend(0);
        puts("PASS: _dm_gate G_SPIN inline budget (64 fast passes, zero clobber, instant suspend fallback)");
    }

    // 4. Test G_OBS disabled fast-skip
    {
        const uint32_t *site = probe_sites + 3 * 65;
        gate_register((uintptr_t)(site + 1), "obs", 7, 0);
        probe_state_t in, out;
        fill_pattern(&in, 9999, 0xF0000000ull);
        gate_probe(gate, site, &in, &out);
        check_preserved(&in, &out, -1, in.fpcr, "obs-fast-skip");
        puts("PASS: _dm_gate G_OBS disabled fast-skip preserves full register file");
    }

    // 5. Test G_SVC slow path (including conditional FPCR restore when unchanged vs modified)
    {
        const uint32_t *site1 = probe_sites + 3 * 66;
        const uint32_t *site2 = probe_sites + 3 * 67;
        gate_register((uintptr_t)(site1 + 1), "svc", 0x21, 0);
        gate_register((uintptr_t)(site2 + 1), "svc", 0x22, 0);
        probe_state_t in, out;
        fill_pattern(&in, 4321, 0x50000000ull);
        g_svc_calls = 0;
        gate_probe(gate, site1, &in, &out);
        assert(g_svc_calls == 1 && out.x[0] == 0x1021);
        check_preserved(&in, &out, 0, in.fpcr, "svc-fpcr-unchanged");
        // Modify FPCR inside SVC (set FZ bit 24) and confirm slow path restores the new value
        g_svc_set_fpcr = 1u << 24;
        gate_probe(gate, site2, &in, &out);
        assert(g_svc_calls == 2 && out.x[0] == 0x1022);
        check_preserved(&in, &out, 0, 1u << 24, "svc-fpcr-changed");
        puts("PASS: _dm_gate G_SVC slow path preserves q0..q31/GPRs and conditionally restores FPCR");
    }

    // 6. Microbenchmark: cntpct slow path (800 B frame + gate_dispatch + guest_ticks/now_ns) vs inline cntvct_el0 fast path, and G_SPIN slow vs fast
    {
        gate_register((uintptr_t)(bench_site_cnt + 1), "cntpct", 0, 0);
        gate_register((uintptr_t)(bench_site_cnt_slow + 1), "cntpct", 18, 0);   // G_CNT_SAVED x18 always takes full 800 B slow path + guest_ticks()
        gate_register((uintptr_t)(bench_site_spin + 1), "spin", 0x5678, 0);
        const uint64_t N = 500000;

        // Slow path (full 800 B save/restore + gate_dispatch + guest_ticks())
        gate_bench(gate, bench_site_cnt_slow, 10000);   // warm
        uint64_t t0 = now_ns();
        gate_bench(gate, bench_site_cnt_slow, N);
        uint64_t t1 = now_ns();
        double slow_ns = (double)(t1 - t0) / (double)N;

        // Fast path (inline cntvct_el0 + 128-bit umulh in entry.S)
        dm_os_clock_refresh();
        gate_bench(gate, bench_site_cnt, 10000);   // warm
        t0 = now_ns();
        gate_bench(gate, bench_site_cnt, N);
        t1 = now_ns();
        double fast_ns = (double)(t1 - t0) / (double)N;

        // G_SPIN slow vs fast
        g_spin_next_budget = 0;
        dm_gate_spin_suspend(1);
        t0 = now_ns();
        gate_bench(gate, bench_site_spin, N);
        t1 = now_ns();
        double spin_slow_ns = (double)(t1 - t0) / (double)N;

        dm_gate_spin_suspend(0);
        g_spin_calls = 0;
        g_spin_next_budget = (uint32_t)N;
        t0 = now_ns();
        gate_bench(gate, bench_site_spin, N);
        t1 = now_ns();
        double spin_fast_ns = (double)(t1 - t0) / (double)N;

        printf("BENCH _dm_gate cntpct_el0: slow=%.1f ns/call, fast=%.1f ns/call (%.1fx speedup)\n",
               slow_ns, fast_ns, slow_ns / (fast_ns > 0.1 ? fast_ns : 0.1));
        printf("BENCH _dm_gate G_SPIN:     slow=%.1f ns/call, fast=%.1f ns/call (%.1fx speedup)\n",
               spin_slow_ns, spin_fast_ns, spin_slow_ns / (spin_fast_ns > 0.1 ? spin_fast_ns : 0.1));
        assert(fast_ns < slow_ns);
        assert(spin_fast_ns < spin_slow_ns);
    }
    return 0;
}
