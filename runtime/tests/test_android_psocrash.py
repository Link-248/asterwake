"""Crash attribution while a different pipeline worker reuses its slot."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools.parts import take

ROOT = Path(__file__).resolve().parents[2]
SOURCE = 'runtime/vulkan/vka_pso.c'
HEAD = r'''
#include "vulkan/vka_pwbusy.h"
#include "vulkan/vka_pso_saver.h"
#include <assert.h>
#include <fcntl.h>
#include <unistd.h>
static int g_sv_up;
static vka_save_queue g_save_queue = VKA_SAVE_QUEUE_INIT;
static uint64_t now_ns(void) { return 20000000000ull; }
#define gettid() 42
#define VRED(...) ((void)0)
#define plat_maps_count test_maps_count
'''
WORKER = r'''
static int maps, reuse;
static void start(uint64_t k) {
    g_build[0].tid = -1;
    g_build[0].vs = k;
    g_build[0].id[0] = k + 1;
    g_build[0].id[1] = k + 2;
    g_build[0].t0 = k == 10 ? 1 : now_ns();
    g_build[0].tid = 12;
}
static int plat_maps_count(int *max) {
    if (reuse) {
        g_build[0].tid = 0;   // the old build ends while the handler reads maps
        start(20);
    }
    *max = 65530;
    return maps;
}
'''
CHECK = r'''
int main(void) {
    strcpy(g_crash_path, "cache.crashed");
    start(10);
    build_crashed();
    assert(access(g_crash_path, F_OK) != 0);
    maps = 65530;
    reuse = 1;
    for (int i = 0; i < 2; i++) {
        start(10);
        build_crashed();
    }
    char lines[2 * VKPC_LINE];
    int fd = open(g_crash_path, O_RDONLY);
    assert(fd >= 0 && read(fd, lines, sizeof lines) == sizeof lines);
    close(fd);
    vkpc_log l = {0};
    vkpc_parse(&l, lines, sizeof lines);
    assert(!vkpc_unsafe(&l, 21, 22));
    assert(vkpc_unsafe(&l, 11, 12) && g_crash_key == 10);
    g_build[0].tid = 42;
    maps = 1;
    reuse = 0;
    build_crashed();
    assert(g_crash_key == 20);
    // the driver calls exit() on the thread that compiles: noted. A normal end beside another thread's compile: not
    g_crash_key = 0;
    assert(build_exited() && g_crash_key == 20);
    g_crash_key = 0;
    g_build[0].tid = 12;
    assert(!build_exited() && !g_crash_key);
}
'''


class PipelineCrash(unittest.TestCase):
    def test_slot_reused_during_map_count(self):
        src = (HEAD + take(SOURCE, 'NBUILD build_state g_build g_crash_path g_crash_key') +
               WORKER + take(SOURCE, 'build_blamed build_crashed build_exited') + CHECK)
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-pthread', '-I', ROOT / 'runtime',
                            '-x', 'c', '-', '-o', 'crash'], input=src, text=True, check=True, cwd=d)
            subprocess.run(['./crash'], check=True, cwd=d, timeout=5)
