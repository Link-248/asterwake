"""The wait for free memory before a sparse bind batch (runtime/vulkan/vka_sparse_room.h): none with enough memory, bounded without, and not repeated after it ran out."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'

TEST = r"""
#include <assert.h>
#include "vulkan/vka_sparse_room.h"
static int mem, gain, naps; static double now;
static int free_mb(void) { return mem; }
static double now_ms(void) { return now; }
static void nap(void) { naps++; now += 2; mem += gain; }
static const vksr_sys sys = {free_mb, now_ms, nap};
int main(void) {
    vksr s = {0}; int a, b;
    mem = 200; assert(vksr_wait(&s, &sys, 80, 400, &a, &b) == 0 && !naps && !s.waits && a == 200 && b == 200);   // enough: no wait
    mem = 80; assert(vksr_wait(&s, &sys, 80, 400, &a, &b) == 0 && !naps);
    mem = 20; gain = 20; assert(vksr_wait(&s, &sys, 80, 400, &a, &b) == 6 && naps == 3 && a == 20 && b == 80);   // Android gives pages back: on at once
    assert(s.waits == 1 && s.ms == 6 && s.longest == 6 && !s.ran_out && !s.spent);
    mem = 20; gain = 0; assert(vksr_wait(&s, &sys, 80, 400, &a, &b) == 400 && s.ran_out == 1 && s.waits == 2 && s.longest == 400);   // none given back: bounded
    naps = 0; for (int i = 0; i < 50; i++) assert(vksr_wait(&s, &sys, 80, 400, &a, &b) == 0);   // still none: not waited for again
    assert(!naps && s.waits == 2 && s.ms == 406);
    mem = 100; assert(vksr_wait(&s, &sys, 80, 400, &a, &b) == 0 && !s.spent);   // free once: the next shortage is waited for again
    mem = 78; gain = 1; assert(vksr_wait(&s, &sys, 80, 400, &a, &b) == 4 && s.waits == 3);
    mem = 5; naps = 0; assert(vksr_wait(&s, &sys, 0, 400, &a, &b) == 0 && !naps);    // DM_VK_SPARSE_ROOM_MB=0: off
    mem = -1; assert(vksr_wait(&s, &sys, 80, 400, &a, &b) == 0 && !naps);            // not known: no wait
    return 0;
}
"""


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class SparseRoom(unittest.TestCase):
    def test_wait(self):
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / 't.c'
            f.write_text(TEST)
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', *INCLUDES, '-I', str(VK), str(f), '-o', 't'], cwd=tmp, check=True)
            subprocess.run(['./t'], cwd=tmp, check=True)


if __name__ == '__main__':
    unittest.main()
