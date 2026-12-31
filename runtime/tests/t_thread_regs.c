// A guest thread's registers at its first instruction (entry.S dm_thread_enter): the argument in x0, its own stack, all others 0 as Horizon's kernel leaves them
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp);
#ifdef __APPLE__
#define S(x) "_" #x
#else
#define S(x) #x
#endif
void unimpl_c(void) { abort(); } void gate_dispatch(void) { abort(); } void dm_gate_nested(void) { abort(); } void dm_thread_returned(void) { abort(); }
_Alignas(16) uint64_t g_r[96];
#define g_v (g_r + 32)
 static _Alignas(16) uint8_t stack[65536];
__attribute__((used)) void t_done(void) {
    int bad = 0;
    for (int i = 0; i < 32; i++) {
        uint64_t want = i == 0 ? (uint64_t)g_r : i == 31 ? (uint64_t)(stack + sizeof stack) : 0;
        if (i != 16 && i != 18 && i != 30 && g_r[i] != want) { bad++; printf("FAIL x%d %#llx\n", i, (unsigned long long)g_r[i]); }
        if (g_v[2 * i] | g_v[2 * i + 1]) { bad++; printf("FAIL v%d\n", i); }
    }
    printf("thread registers: 61 checks, %d failed\n", bad); exit(bad != 0);
}
void t_entry(void);
__asm__(".text\n.p2align 2\n.globl " S(t_entry) "\n" S(t_entry) ":\n"
#define P(a, b, o) "stp x" #a ", x" #b ", [x0, #" #o "]\n"
        P(0, 1, 0) P(2, 3, 16) P(4, 5, 32) P(6, 7, 48) P(8, 9, 64) P(10, 11, 80) P(12, 13, 96) P(14, 15, 112) P(16, 17, 128) P(18, 19, 144) P(20, 21, 160) P(22, 23, 176) P(24, 25, 192)
        P(26, 27, 208) P(28, 29, 224) "mov x1, sp\nstp x30, x1, [x0, #240]\nadd x1, x0, #256\n"
#define Q(a, b, c, d) "st1 {v" #a ".2d, v" #b ".2d, v" #c ".2d, v" #d ".2d}, [x1], #64\n"
        Q(0, 1, 2, 3) Q(4, 5, 6, 7) Q(8, 9, 10, 11) Q(12, 13, 14, 15) Q(16, 17, 18, 19) Q(20, 21, 22, 23) Q(24, 25, 26, 27) Q(28, 29, 30, 31)
        "b " S(t_done) "\n");
int main(void) {
    __asm__ volatile("mov x20, #7\nmov x9, #9\nfmov d8, #1.0\n" ::: "x20", "x9", "d8");   // something to clear
    dm_thread_enter((uint64_t)t_entry, (uint64_t)g_r, (uint64_t)(stack + sizeof stack)); return 1;
}
