#include "fixture.h"
#include "vka_drawmesh.c"
#include "barrier_host.h"
void vka_ind_writer(void) {}
int main(void) {
    V.memu = 1;
    int records[3];
    for (int split = 0; split <= 1; ++split) for (int writes = 0; writes <= 1; ++writes) {
        // The scan already crossed one kept barrier. Two calls share a record.
        memset(&MB, 0, sizeof MB); MB.bar[1] = 1; MB.bar[2] = 2;
        vka_memu_order_add(&MB.o, records);
        vka_memu_order_add(&MB.o, records + 1);
        vka_memu_order_add(&MB.o, records + 1);
        int count = 0, early = count;
        R = (typeof(R)){.on = 1};
        assert(vka_memu_order_take(&MB.o, records) == 0);
        vka_memu_bar_met(vka_rp_game_barrier(0), R.on, 0);
        R = (typeof(R)){.on = 1};
        draw(writes);
        if (writes) count = 3;
        if (split) R = (typeof(R)){.on = 1};  // a first texture upload ends the pass
        draw(0);
        assert(vka_memu_order_take(&MB.o, records + 1) == 1);
        vka_memu_bar_met(vka_rp_game_barrier(0), R.on, 0);
        int hit = vka_memu_order_take(&MB.o, records + 1) >= 0;
        int seen = hit ? early : count;
        fprintf(stderr, "split=%d writes=%d prepared=%d read=%d expected=%d\n", split, writes, hit, seen, count);
        if (seen != count || hit == writes) return 1;
    }
    return 0;
}
