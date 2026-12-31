"""Concurrent shader creators and the observer in the joins and parts tests."""
from pathlib import Path
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


GFX_TESTS = Path(__file__).resolve().parents[2] / 'runtime/vulkan/tests'
PROBE = r"""
#include <assert.h>
#include <stdatomic.h>
#include <sched.h>
#include "vulkan/tests/t_vk_nvn_modules.h"

static _Atomic int ready, start;
static void *create(void *arg) {
#ifdef __APPLE__
    assert(!pthread_setname_np(arg));
#else
    assert(!pthread_setname_np(pthread_self(), arg));
#endif
    ready++;
    while (!start) sched_yield();
    for (int i = 0; i < 1024; i++) count_mod();
    return NULL;
}

int main(void) {
    pthread_t a, b, opt;
    assert(!pthread_create(&a, NULL, create, "compiler-a"));
    assert(!pthread_create(&b, NULL, create, "compiler-b"));
    assert(!pthread_create(&opt, NULL, create, "vk-psopt"));
    while (ready < 3) sched_yield();
    mod_snapshot_t before = mod_snapshot();
    assert(!before.count && !before.by[0]);
    start = 1;
    for (int i = 0; i < 1024; i++) {
        mod_snapshot_t s = mod_snapshot();
        assert(s.count >= before.count);
        if (s.count) assert(!strcmp(s.by, "compiler-a") || !strcmp(s.by, "compiler-b"));
        else assert(!s.by[0]);
        before = s;
    }
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL) && !pthread_join(opt, NULL));
    mod_snapshot_t end = mod_snapshot();
    assert(end.count == 2048);
    assert(!strcmp(end.by, "compiler-a") || !strcmp(end.by, "compiler-b"));
}
"""


class ModuleDiagnostic(unittest.TestCase):
    def test_concurrent_module_creators(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "modules"
            subprocess.run(["clang", "-std=gnu11", "-O1", "-Werror", "-pthread", "-D_GNU_SOURCE",
                            "-fsanitize=thread", *INCLUDES, "-I", GFX_TESTS, "-x", "c", "-", "-o", binary],
                           input=PROBE, text=True, check=True)
            subprocess.run([binary], check=True, timeout=30)
