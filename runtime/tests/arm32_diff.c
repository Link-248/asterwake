// Runs translated ARM32 code for runtime/tests/arm32_diff.py: one instruction per case, each followed by "bx lr". A case that faults is reported, not fatal.
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <libkern/OSCacheControl.h>
#define DM_ARM32_IMPL
#include "guest/arm32.h"

uint8_t *g_guest32_base;
arm32_mod_desc_t *g_arm32_mod_dir[65536];
static arm32_mod_desc_t g_desc;
static uint32_t g_fallback;
static sigjmp_buf g_back;

void *arm32_resolve_slow(arm32_ctx_t *ctx) { void *to = arm32_thumb_target(g_arm32_mod_dir[ctx->r[15] >> 16], ctx->r[15]); if (to) return to; siglongjmp(g_back, 1000); }
void arm32_hle_dispatch(uint32_t slot, arm32_ctx_t *ctx) { (void)slot; (void)ctx; }
void arm32_svc_dispatch(uint32_t imm, arm32_ctx_t *ctx) { (void)imm; ctx->r[0] = (uint32_t)-38; }
uint32_t arm32_fallback_insn(uint32_t pc, uint32_t word, arm32_ctx_t *ctx) { (void)pc; (void)word; (void)ctx; g_fallback = 1; return 0; }
uint64_t arm32_read_cntpct(void) { return 0; }
static uint32_t g_word; static volatile sig_atomic_t g_nsig, g_running;
uint64_t diff_fault;   // the address of the last fault, as the 32-bit code sees it
static void on_signal(int sig, siginfo_t *info, void *context) {
    (void)context; diff_fault = (uint64_t)((uint8_t *)info->si_addr - g_guest32_base);
    if (!g_running) _exit(sig);   // not our code: the model crashed
    if (g_nsig++) { fprintf(stderr, "arm32_diff: %08x broke the test program itself\n", g_word); _exit(3); }   // it wrote over the host's stack
    siglongjmp(g_back, sig);
}

uint8_t *diff_init(uint32_t text, uint32_t data, uint32_t size) {
    g_guest32_base = mmap(NULL, 0x100010000ull, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (g_guest32_base == MAP_FAILED || mprotect(g_guest32_base + text, size, PROT_READ | PROT_WRITE) || mprotect(g_guest32_base + data, size, PROT_READ | PROT_WRITE)) return NULL;
    struct sigaction sa = {.sa_sigaction = on_signal, .sa_flags = SA_NODEFER | SA_SIGINFO};
    sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGILL, &sa, 0); sigaction(SIGTRAP, &sa, 0); sigaction(SIGALRM, &sa, 0);
    return g_guest32_base;
}
int diff_load(uint32_t text, uint32_t size, const uint8_t *code, size_t len, const uint32_t *off, uint32_t thumbs) {
    static uint8_t *map; static size_t mapped;
    if (map) munmap(map, mapped);
    mapped = len + 0x4000;
    map = mmap(NULL, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (map == MAP_FAILED) { map = NULL; return -1; }
    *(uint32_t *)map = text;
    memcpy(map + 0x4000, code, len);
    if (mprotect(map, mapped, PROT_READ | PROT_EXEC)) return -1;
    sys_icache_invalidate(map + 0x4000, len);
    g_desc = (arm32_mod_desc_t){.guest_base = text, .text_size = size, .tr_base = map + 0x4000, .tr_off = off, .name = "diff", .image_size = size, .thumb_count = thumbs};
    for (uint32_t p = text >> 16; p <= (text + size - 1) >> 16; p++) g_arm32_mod_dir[p] = &g_desc;
    return 0;
}
// 0 = ran, -1 = the translator has no rule for the word, 1000 = left the test code, else the signal
int diff_keep_lr;   // for a run that begins inside a function
int diff_run(arm32_ctx_t *ctx, uint32_t pc) {
    ctx->svc_tramp = (void *)arm32_svc_trampoline; ctx->fallback_tramp = (void *)arm32_fallback_trampoline;
    ctx->cntpct_tramp = (void *)arm32_cntpct_trampoline; ctx->hle_tramp = (void *)arm32_hle_trampoline;
    ctx->mod_dir = g_arm32_mod_dir; ctx->guest_base = g_guest32_base; ctx->host_sp_save = 0;
    if (!diff_keep_lr) ctx->r[14] = ARM32_RETURN_SENTINEL;
    g_fallback = 0; g_nsig = 0; g_word = *(uint32_t *)(g_guest32_base + (pc & ~1u));
    __asm__ volatile("msr fpsr, xzr");
    int rc = sigsetjmp(g_back, 1);
    if (rc) { g_running = 0; __asm__ volatile("msr fpcr, xzr"); return rc; }
    g_running = 1;
    uint64_t before; __asm__ volatile("mrs %0, fpcr" : "=r"(before));
    __asm__ volatile("msr fpcr, %0" :: "r"((uint64_t)(ctx->fpscr & 0x07C00000u)));
    arm32_enter(ctx, pc);
    __asm__ volatile("msr fpcr, %0" :: "r"(before));
    g_running = 0;
    return g_fallback ? -1 : 0;
}
