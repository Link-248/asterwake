// SPDX-License-Identifier: GPL-3.0-or-later
// The sampler table's length, kept for a game that registers IDs past it (vka_samptable.h)
#include <assert.h>
#include "vulkan/vka_samptable.h"
int main(void) {
    char dir[] = "/tmp/samptable.XXXXXX", p[1024]; assert(mkdtemp(dir));
    unsetenv("DM_TEMP"); assert(vka_samp_slots() == 4096 && !vka_samp_keep(4352, 4096));
    setenv("DM_TEMP", dir, 1); assert(vka_samp_slots() == 4096);
    assert(vka_samp_keep(4352, 4096) && vka_samp_slots() == 8192);
    assert(vka_samp_keep(7168, 4096) && vka_samp_slots() == 8192);
    assert(vka_samp_keep(8192, 8192) && vka_samp_slots() == 16384);
    assert(vka_samp_keep(4352, 4096) && vka_samp_slots() == 16384);   // never shorter again
    assert(!vka_samp_keep(16384, 16384));
    assert(vka_samp_path(p, sizeof p)); FILE *f = fopen(p, "w"); fputs("999999999", f); fclose(f); assert(vka_samp_slots() == 4096);
    unlink(p); rmdir(dir); puts("ok"); return 0;
}
