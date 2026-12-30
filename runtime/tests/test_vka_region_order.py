"""Copies of texture boxes over the same texels keep the game's order, and hundreds of thousands of boxes between two frames take no minutes."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import whole

ROOT = Path(__file__).resolve().parents[2]
SRC = whole(ROOT / 'runtime/vulkan/vka_tex.c')

STUB = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
typedef struct { uint64_t serial; uint32_t level, first, count, w, h; int32_t x, y; int copied; } tex_region_write_t;
@CODE@
static tex_region_write_t w[400000]; static int bar[400000];
static void run(int n) {
    for (int i = 0, from = 0; i < n; i++) { bar[i] = (i ? bar[i - 1] : 0) + reg_needs_barrier(w, &from, i); w[i].copied = 1; }
}
int main(void) {
    srand(1);
    for (int i = 0; i < 4000; i++) w[i] = (tex_region_write_t){.serial = 1 + rand() % 2, .level = rand() % 2, .count = 1, .w = 1 + rand() % 9, .h = 1 + rand() % 9, .x = rand() % 500, .y = rand() % 500};
    run(4000);
    for (int i = 0; i < 4000; i++) for (int j = 0; j < i; j++) { w[j].copied = 1; if (reg_write_overlap(&w[j], &w[i])) assert(bar[j] < bar[i]); }
    for (int i = 0; i < 400000; i++) w[i] = (tex_region_write_t){.serial = 1, .count = 1, .w = 1, .h = 1, .x = i % 1000, .y = i / 1000};
    run(200); assert(!bar[199]);   // boxes beside each other: none, as before
    clock_t t = clock(); for (int i = 0; i < 400000; i++) w[i].copied = 0;
    run(400000); assert(clock() - t < 10 * CLOCKS_PER_SEC);   // comparing each with all before it: 80 billion steps
    return 0;
}
'''


class RegionOrder(unittest.TestCase):
    def test_order_and_time(self):
        a = SRC.index('static int reg_write_overlap(')
        b = SRC.index('tex_region_write_t *g_reg_writes;', a)
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d, 't.c'), Path(d, 't')
            c.write_text(STUB.replace('@CODE@', SRC[a:b]), encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Werror', '-o', exe, c], check=True)
            subprocess.run([exe], check=True, timeout=60)


if __name__ == '__main__':
    unittest.main()
