"""Run the native source-program preparation worker with deterministic memory and GPU responses."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from tools.parts import whole

REPO = Path(__file__).resolve().parents[2]


class SourceProgress(unittest.TestCase):
    def test_checked_usable_memory_and_completion(self):
        source = whole(REPO / 'runtime/vulkan/vka_pso.c')
        worker = source[source.index('static _Atomic int g_source_progress'):source.index('static void pw_source_start(void)')]
        harness = r'''#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define pthread_setname_np(...) ((void)0)
#define vka_fp_host(...) ((void)0)
#define pc_open() ((void)0)
#define setpriority(...) ((void)0)
#define pause_point() ((void)0)
#define VKA_ENV(name, def) (strcmp(name, "DM_VK_PREWARM_MAX") ? (def) : limit)
#define VLOG(...) snprintf(message, sizeof message, __VA_ARGS__)
#define VLOGQ(g, ...) VLOG(__VA_ARGS__)
#define LOG_ON(g) 1
static int limit = 8192, remaining, calls, at[128];
static char message[256];
int nxhost_source_progress(void);
static uint64_t mem_avail_mb(void) { return remaining-- > 0 ? 4096 : 1024; }
static int vka_prepare_source_pair(uint64_t v, uint64_t f) {
    at[calls++] = nxhost_source_progress();
    return v == 1 && f == 2;
}
''' + worker + r'''
static void check(const char *plan, int room, int status, const char *summary) {
    FILE *f = tmpfile(); assert(f);
    fputs(plan, f); rewind(f);
    remaining = room; calls = 0;
    pw_source_main(f);
    assert(nxhost_source_progress() == status);
    assert(strstr(message, summary));
}
int main(void) {
    assert(nxhost_source_progress() == -2);
    check("", 9, -1, "0/0 archive stage pairs checked, 0 usable");
    check("1 2 1\n1 2 1\n1 2 1\n", 3, 100, "3/3 archive stage pairs checked, 3 usable");
    assert(calls == 3 && at[0] == 0 && at[1] == 33 && at[2] == 66);
    check("1 2 1\n2 1 1\nmalformed\n", 3, -3, "3/3 archive stage pairs checked, 1 usable");
    assert(calls == 2);
    check("1 2 1\n1 2 1\n", 1, -3, "1/2 archive stage pairs checked, 1 usable");
    assert(calls == 1 && strstr(message, "memory cutoff 1"));
    check("1 2 1\n", 0, -3, "0/1 archive stage pairs checked, 0 usable");
    limit = 1;
    check("1 2 1\n2 1 1\n", 1, 100, "1/1 archive stage pairs checked, 1 usable");
}
'''
        with tempfile.TemporaryDirectory() as d:
            src, binary = Path(d) / 'worker.c', Path(d) / 'worker'
            src.write_text(harness)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', str(src), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
