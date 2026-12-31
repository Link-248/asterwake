"""The driver segment of a stage's handles, brought up to date row by row, holds the bytes a full fill makes."""
from pathlib import Path
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

DM = Path(__file__).resolve().parents[2]
CODE = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "vulkan/vka_bind.h"
void vka_drv_fill_stage(const vka_bstate *, int, int, int, uint8_t *, int);
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
int main(int argc, char **argv) {
    static vka_bstate s; static vka_c2_src from[2]; static uint8_t kept[2][DMSH_DRV_SIZE], want[DMSH_DRV_SIZE], old[DMSH_DRV_SIZE];
    int st[2] = {1, 7}, same = 0, changes = 0; srand(789);
    for (int i = 0; i < 100000; i++) {
        int k = rand() & 1, x = st[k], pool = rand() % 50 ? 1 : 0, local = rand() % 50 != 0;
        for (int n = rand() % 6; n > 0; n--) {
            uint64_t h = rand() % 4 ? (uint64_t)(rand() & 0xffff) << 32 | (uint32_t)rand() : 0;
            switch (rand() % 4) {
            case 0: s.tex[x][rand() % VKA_NTEX] = h; break;
            case 1: s.tex[x][28 + rand() % 16] = h; break;   // the slots that share an image's row
            case 2: s.img[x][rand() % 32] = h; break;
            case 3: s.samp[x][rand() % 128] = h; break;
            }
        }
        if (rand() % 100 == 0) { s.tex_base = (rand() % 3) << 20; s.samp_base = (rand() % 3) << 12; }
        if (rand() % 200 == 0) { s.accel_bound[x] ^= 5; s.accel[x][2] = (uint64_t)rand(); }
        if (rand() % 1000 == 0) vka_direct_pools ^= 1;
        memcpy(old, kept[k], sizeof old);
        int changed = vka_drv_c2(&s, x, pool, local, &from[k], kept[k]);
        vka_drv_fill_stage(&s, x, 2, pool, want, local);
        assert(!memcmp(kept[k], want, sizeof want));
        assert(changed || !memcmp(old, want, sizeof want));
        changes += changed; same += !changed;
    }
    assert(changes > 10000 && same > 10000);
    if (argc > 1) {   // ns a draw that changed 4 handles
        s.accel_bound[1] = 0; double t[2] = {0};
        for (int m = 0; m < 2; m++) { double a = now(); for (int i = 0; i < 200000; i++) {
            for (int j = 0; j < 4; j++) s.tex[1][128 + j] = (uint64_t)(i + j) << 32 | 1;
            if (m) vka_drv_c2(&s, 1, 0, 1, &from[0], kept[0]); else { vka_drv_fill_stage(&s, 1, 2, 0, want, 1); if (memcmp(want, kept[0], sizeof want)) memcpy(kept[0], want, sizeof want); }
        } t[m] = (now() - a) / 200000; }
        printf("all of it %.0f ns, the changed rows %.0f ns\n", t[0], t[1]);
    }
}
"""


class DriverRows(unittest.TestCase):
    def test_same_bytes_as_a_full_fill(self):
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp) / "rows.c", Path(tmp) / "rows"
            c.write_text(CODE)
            subprocess.run(["cc", "-O2", "-std=gnu11", *INCLUDES, "-I", str(DM / 'runtime/vulkan'), "-I", str(DM / 'runtime/nvn'), "-I", str(DM / 'runtime/gpu'),
                            str(c), str(DM / 'runtime/vulkan/vka_bind.c'), "-o", str(exe)], check=True)
            print(subprocess.run([str(exe), "time"], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == "__main__":
    unittest.main()
