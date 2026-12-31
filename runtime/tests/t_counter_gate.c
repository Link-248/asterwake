// Run the gate block's push, call and pop through entry.S. Use a real label as the tick value so a jump to it is observable.
#include "base/dm.h"
#include <assert.h>

pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;
void guest_thread_init(void);
void guest_gate_stack(int own_stack);
void gate_register(uint64_t ret, const char *kind, int arg, uint64_t orig);
void read_gate(void *gate, uint64_t *out, const uint32_t *site);
extern const uint32_t sites[], wrong_return[];
__asm__(".text\n.p2align 2\n.globl _read_gate\n_read_gate:\n"
        "stp x29, x30, [sp, #-16]!\n"
        "mov x16, #0\nmov x17, #17\nmov x29, #29\nmov x30, #30\n"
        "stp x29, x30, [sp, #-16]!\nmov x30, x0\nbr x2\n"
        ".globl _sites\n_sites:\n.rept 10\n"
        "blr x30\nldp x29, x30, [sp], #16\nb Lrecord\n.endr\n"
        ".globl _wrong_return\n_wrong_return:\n"
        "ldp x29, x30, [sp], #16\nmov x16, #1\n"
        "Lrecord:\nstp x16, x17, [x1]\nstp x29, x30, [x1, #16]\n"
        "ldp x29, x30, [sp], #16\nret\n");

uint64_t guest_ticks(void) { return (uintptr_t)wrong_return; }
static int reads;
void guest_clock_read_wait(void) { reads++; }
void dm_thread_returned(void) { abort(); }
void thr_svc_enter(uint64_t *r, uint64_t pc) { abort(); }
void thr_svc_leave(void) { abort(); }
void dm_spin_wait(uint64_t a, uint64_t b) { abort(); }
uint64_t svc_dispatch(int n, uint64_t *r, uint64_t pc) { abort(); }

int main(void) {
    plat_slots_init(); guest_thread_init(); guest_gate_stack(0);
    const int reg[] = {17, 18, 29, 30, 31};
    int failed = 0;
    for (int i = 0; i < 10; i++) {
        const char *kind = i < 5 ? "cntpct" : "cntvct";
        int n = reg[i % 5];
        const uint32_t *site = sites + 3 * i;
        gate_register((uintptr_t)(site + 1), kind, n, 0);
        uint64_t out[4] = {0}, t = guest_ticks();
        dm_slot_set(18, (void *)18);
        read_gate(dm_slot_get(gate), out, site);
        uint64_t x18 = (uintptr_t)dm_slot_get(18);
        int ok = !out[0] && out[1] == (n == 17 ? t : 17) && x18 == (n == 18 ? t : 18) &&
                 out[2] == (n == 29 ? t : 29) && out[3] == (n == 30 ? t : 30);
        if (!ok) printf("FAIL %s x%d: jump to ticks=%llu, x18=%#llx x29=%#llx x30=%#llx\n", kind, n, out[0], x18, out[2], out[3]);
        failed += !ok;
    }
    assert(reads == 10);
    printf("counter gates: %d reads, %d failed\n", reads, failed);
    return failed != 0;
}
