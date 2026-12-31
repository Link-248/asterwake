// The program table (runtime/vulkan/vka_progtab.h): levels loaded and left again and again must not make it grow. A game makes a serial at every nvnProgramSetShaders and
// releases it at the program's end; the table doubled at each rehash whatever was still live, about 20 MB an hour at 100 level loads of 2,000 programs (estimated)
#include <stdio.h>
typedef struct { void *sh[6]; unsigned bad; } vka_progsh;
#include "vulkan/vka_progtab.h"
int main(void) {
    enum { PER = 2000, LEVELS = 200, KEPT = 500 }; uint64_t s = 1; int fails = 0; size_t cap = 0;
    for (; s <= KEPT; s++) pr_put(s, &(vka_progsh){.bad = (unsigned)s});
    for (int l = 0; l < LEVELS; l++) {
        uint64_t first = s;
        for (int i = 0; i < PER; i++, s++) pr_put(s, &(vka_progsh){.bad = (unsigned)s});
        for (uint64_t k = first; k < s; k++) { prent *e = pr_find(k); fails += !e || e->ps.bad != (unsigned)k; pr_drop(k); fails += pr_find(k) != NULL; }
        if (l == 3) cap = g_prcap;
    }
    for (uint64_t k = 1; k <= KEPT; k++) { prent *e = pr_find(k); fails += !e || e->ps.bad != (unsigned)k; }
    if (g_prcap != cap || cap > 16384) { fails++; printf("FAIL: %zu slots after 4 levels, %zu after %d\n", cap, g_prcap, LEVELS); }
    printf("%s: %s\n", __FILE__, fails ? "FAILED" : "ok");
    return fails != 0;
}
