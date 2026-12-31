"""Publish equal-sized libraries and exercise the present path's real layer loader."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start


VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class LayerRefresh(unittest.TestCase):
    def test_replace_and_retry(self):
        code = (VK / "vka_shader.c").read_text()
        state = code[code.index("static void layer_drop("):code.index("static char g_lib_path")]
        loader = code[code.index("static unsigned g_layer_retry;"):code.index("// Requests the queue refused")]
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "refresh.c"
            src.write_text(PRE + state + loader + RUN)
            dead = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
            subprocess.run(["cc", "-std=gnu11", "-pthread", "-ffunction-sections", dead,
                            *INCLUDES, "-I", VK, src, VK / "vka_shlib.c", "-o", "refresh"], cwd=tmp, check=True)
            for case in ("rename", "allocation", "publish", "reject", "invalid", "race", "backoff"):
                with self.subTest(case=case):
                    subprocess.run(["./refresh", case], cwd=tmp, check=True)


PRE = r"""
#include "vulkan/vka_shlib.h"
#include "vulkan/vka_layerreq.h"
#include "versions.h"
#include <stdatomic.h>
#include <assert.h>
#include <utime.h>
#define DM_GAME_ID "0000000000000001"
#define VKA_BAD_MISSING 1
#define VLOGQ(...)
#define VRED(...) (++errors)
static unsigned errors, attempts, fail_alloc, fail_set, race;
static struct { unsigned sb_align; } V = {16};
static dmsh_vk_header main_header;
static vka_shlib g_lib = {.h=&main_header};
static int g_lib_state = 1;
static void publish(unsigned key, unsigned sg);
static void *try_alloc(size_t n, size_t b) {
    attempts++;
    if (race) { race = 0; publish(3, 32); }
    return fail_alloc ? NULL : calloc(n, b);
}
#define calloc try_alloc
#define vka_ly_set(l,n) (!fail_set && vka_ly_set(l,n))
"""

RUN = r"""
#undef calloc
#define DIR "lib/" DMSH_VK_DIR_PREFIX DM_SHADERS_VERSION
static void publish(unsigned key, unsigned sg) {
    struct { dmsh_vk_header h; dmsh_vk_entry e; dmsh_vk_module m; uint32_t data[5]; } file = {0};
    vka_shlib empty; char err[256];
    assert(vka_shlib_empty(&empty, &file.h, DM_SHADERS_VERSION, DM_GAME_ID, DM_LIBRARY_VERSION, sg, 16, err, sizeof err));
    file.h.entry_count = file.h.mod_count = 1;
    file.h.entry_off = sizeof file.h; file.h.mod_off = file.h.entry_off + sizeof file.e;
    file.h.blob_off = file.h.mod_off + sizeof file.m; file.h.blob_size = sizeof file.data;
    file.e.key = key; file.e.mod_count = 1;
    file.m.codec = DMSH_VK_CODEC_RAW; file.m.size = file.m.stored = sizeof file.data;
    FILE *f = fopen("new", "wb"); assert(f && fwrite(&file, sizeof file, 1, f) == 1 && !fclose(f));
    struct utimbuf t = {123, key == 1 ? 123 : 456};
    assert(!utime("new", &t) && !rename("new", DIR "/" DMSH_VK_LIB_FILE));
}
int main(int argc, char **argv) {
    mkdir("lib", 0700); mkdir(DIR, 0700);
    publish(1, 32);
    layer_map(".");
    vka_lyh *old = vka_ly_get(&g_ly);
    assert(old && vka_shlib_find(old->obj, 1) && g_layer_gen == 2);
    int backoff = !strcmp(argv[1], "backoff"), invalid = !strcmp(argv[1], "invalid");
    fail_alloc = backoff || !strcmp(argv[1], "allocation");
    fail_set = !strcmp(argv[1], "publish");
    race = !strcmp(argv[1], "race");
    int reject = !strcmp(argv[1], "reject"), rename_only = !strcmp(argv[1], "rename");
    int key = race ? 3 : 2;
    publish(2, reject ? 64 : 32);
    if (invalid) {
        const char *path = DIR "/" DMSH_VK_LIB_FILE;
        FILE *f = fopen(path, "r+b"); assert(f && fputc(0, f) == 0 && !fclose(f));
        vka_shlib test; char err[256];
        assert(!vka_shlib_open(&test, path, NULL, NULL, NULL, err, sizeof err));
    }
    if (rename_only) {
        struct utimbuf t = {123,123}; assert(!utime(DIR "/" DMSH_VK_LIB_FILE, &t));
    }
    layer_map(".");
    if (fail_alloc || fail_set || reject || invalid) {
        assert(g_ly.cur == old && g_layer_gen == 2 && !g_layer_retry && errors == 1);
        if (backoff) {
            for (int i=1; i<=128; i++) layer_map(".");
            // Retries at polls 1, 3, 7, 15, 31, 63 and 127. A newer file bypasses the delay.
            assert(attempts == 9 && errors == 1 && g_ly.cur == old && g_layer_gen == 2);
            publish(2, 32);
        }
        if (reject || invalid) {
            for (int i=0; i<100; i++) layer_map(".");
            assert(attempts == 2 && errors == 1);
            publish(2, 32);
        }
        fail_alloc = fail_set = 0;
    }
    layer_map(".");
    assert(g_layer_gen == 3 && vka_shlib_find(g_ly.cur->obj, key));
    assert(g_ly.live == 2 && vka_shlib_find(old->obj, 1));
    vka_ly_put(&g_ly, old);
    assert(g_ly.live == 1 && g_ly.dropped == 1);
    unsigned done = attempts;
    for (int i=0; i<100; i++) layer_map(".");
    assert(g_layer_gen == 3 && attempts == done);
    assert(!g_layer_retry);
    layer_stale(1);
    assert(g_layer_gen == 4 && g_layer_retry == 4);
    vka_ly_put(&g_ly, g_ly.cur);
    return 0;
}
"""
