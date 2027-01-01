// A single writable run unless the protection read fails.
#pragma once
static int reject_prot, held;
int prot_runs(uintptr_t a, uintptr_t b, prun *pr, int n) {
    pr[0] = (prun){a,b,PROT_READ|PROT_WRITE}; return !reject_prot;
}
void prot_warm(uintptr_t a, uintptr_t b) {}
void nvn_dirty_hold(const void *p, size_t n) { assert(!held); held = 1; }
void nvn_dirty_unhold(void) { assert(held); held = 0; }
void swap_begin(uintptr_t a, uintptr_t b) {}
void swap_end_ok(int ok) {}
void swap_end(void) {}
