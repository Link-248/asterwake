"""What every game gets without a profile key: 64 KB aligned large allocations and GPU timestamps of their place in the submission."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path
import launcher_src
from tools.parts import whole

ROOT = Path(__file__).resolve().parents[2]
ALLOC = (ROOT / 'runtime/guest/hle_os.c').read_text()
EXEC = whole(ROOT / 'runtime/vulkan/vka_exec.c')


def section(text, first, end):
    start = text.index(first)
    return text[start:text.index(end, start)]


def run(code, *flags):
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.c"
        src.write_text(code)
        exe = Path(tmp) / "t"
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined", *flags, src, "-o", exe], check=True)
        subprocess.run([exe], check=True)


ALLOC_FIXTURE = r"""
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef struct { char name[8]; } module_t;
static module_t mods[1] = {{"sdk"}}, *g_mod = mods; static int g_nmod = 1;
static int plain, aligned, refuse; static size_t last_align;
static void *sdk_plain(void *h, size_t n) { (void)h; (void)n; plain++; return (void *)0x1000; }
static void *sdk_aligned(void *h, size_t n, size_t a) { (void)h; (void)n; aligned++; last_align = a; return refuse ? NULL : (void *)0x10000; }
static void *module_sym(module_t *m, const char *n) { (void)m; return strstr(n, "Emm") ? (void *)sdk_aligned : (void *)sdk_plain; }
static void *guest_sym(const char *n) { return strstr(n, "Emm") ? NULL : (void *)sdk_plain; }
#define die(...) abort()
#define LOGQ(...) ((void)0)
#define HLE_FORCE(sym, note, ret, name, ...) static ret name(__VA_ARGS__)
""" + ALLOC[ALLOC.index("static void *(*g_sa_alloc)(void *, size_t)"):ALLOC.index("\n}\n", ALLOC.index("h_mem_SAAllocate, void *self")) + 3]

TIME_FIXTURE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
""" + section(EXEC, "static uint64_t seg_time(", "\n}\n") + "\n}\n" + section(EXEC, "static int seg_mode(", "\n") + r"""
int main(void) {
    const uint64_t ms = 1000000;
    assert(seg_time(100 * ms, 4 * ms, 0) == 96 * ms);            // 4 ms of GPU work before the submission's last report
    assert(seg_time(100 * ms, 0, 100 * ms) == 100 * ms);
    // Two submissions whose completions are handled late, one right after the other: the second one's first report never reads earlier than the first one's last
    assert(seg_time(101 * ms, 5 * ms, 100 * ms) == 100 * ms);
    assert(seg_time(3, 5, 0) == 0);
    assert(seg_mode(NULL, 0) && seg_mode("", 0));                 // no key: as the console
    assert(!seg_mode(NULL, 1) && !seg_mode("submission", 0));     // the profile or the switch asks for one time a submission
    assert(seg_mode("segment", 1));
}
"""


class ConsoleDefaults(unittest.TestCase):
    def test_large_blocks_are_aligned_and_a_refusal_falls_back(self):
        main = r"""
int main(void) {
    setenv("DM_ALLOC_BIG_ALIGN", SWITCH, 1);
    assert(h_mem_SAAllocate(NULL, 0xffff) == (void *)0x1000 && !aligned);
    void *p = h_mem_SAAllocate(NULL, 0x10000);
    if (!ON) { assert(p == (void *)0x1000 && !aligned && plain == 2); return 0; }
    assert(p == (void *)0x10000 && aligned == 1 && last_align == 0x10000 && plain == 1);
    refuse = 1;   // no room for the block and its alignment: what the console's heap would have been asked
    assert(h_mem_SAAllocate(NULL, 0x20000) == (void *)0x1000 && aligned == 2 && plain == 2);
}
"""
        # (__ANDROID__, profile key, switch) -> aligned
        for android, key, switch, on in ((1, 0, "", 1), (0, 0, "", 0), (0, 1, "", 1), (1, 1, "0", 0), (0, 0, "1", 1)):
            with self.subTest(android=android, key=key, switch=switch):
                run(ALLOC_FIXTURE + main, f"-DDM_GAME_ALLOC_BIG_ALIGN={key}", f'-DSWITCH="{switch}"', f"-DON={on}", *(["-D__ANDROID__"] if android else []))

    def test_only_the_plain_allocator_is_exported(self):
        run(ALLOC_FIXTURE + r"""
int main(void) {
    strcpy(mods[0].name, "main");
    setenv("DM_ALLOC_BIG_ALIGN", "1", 1);
    assert(h_mem_SAAllocate(NULL, 32) == (void *)0x1000);
    assert(h_mem_SAAllocate(NULL, 0x20000) == (void *)0x1000);
    assert(plain == 2 && !aligned);
}
""", "-D__ANDROID__")

    def test_report_times_bracket_gpu_work_and_never_go_back(self):
        run(TIME_FIXTURE)

    def test_launcher_names_the_same_default(self):
        gradle = (ROOT / 'app/build.gradle').read_text()
        self.assertRegex(gradle, r"gpuTsOf = .*\? 'segment' :")
        java = launcher_src.APP / "main/java/dev/nxnative/android"
        self.assertIn('String gpuTs = "segment";', (java / "Profile.java").read_text())
        self.assertFalse(re.search(r'p == null \? "submission"', (java / "GameSettings.java").read_text()))


if __name__ == "__main__":
    unittest.main()
