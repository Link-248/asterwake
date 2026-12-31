"""Compare the join screen's prompts, pad and touch callbacks with gameplay."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

HOST = Path(__file__).resolve().parents[1]


def function(src, signature):
    start = src.index(signature)
    return src[start:src.index('\n}', start) + 2]


class Join(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'no C compiler')
    def test_join_and_play(self):
        src = (HOST / 'input/input_android.c').read_text()
        callbacks = '\n'.join(function(src, sig) for sig in (
            'bool nxhost_input_key(', 'static void tabless(', 'int nxhost_ctrl_state(', 'void nxhost_ctrl_button('))
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'join'
            subprocess.run(['cc', '-std=c11', *INCLUDES, '-I', HOST, '-x', 'c', '-', '-lm', '-pthread', '-o', exe],
                           input=STUBS + callbacks + CHECK, text=True, check=True)
            subprocess.run([exe], check=True)


STUBS = r"""
#include "input/input_map.c"
#include "input/pad_join.h"
#include "input/pad_slots.h"
#include <stdio.h>
#include <stdlib.h>
#define assert(c) do { if (!(c)) { fprintf(stderr, "failed %s\n", #c); exit(1); } } while (0)
#include <stdbool.h>
#include <pthread.h>
#define LOGQ(...)
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_join_cv = PTHREAD_COND_INITIALIZER;
static pad_slots g_slots;
static pad_join g_join;
static nxin_pad g_pad[DM_PLAYERS];
static nxin_map map;
static int g_labelled[DM_PLAYERS], g_joining, g_held;
static char touch;
#define HANDHELD (&touch)
enum { NXHOST_CTRL_CANCEL, NXHOST_CTRL_OK, NXHOST_CTRL_JOIN_TOUCH };
static const nxin_map *pad_map(void) { return &map; }
static const void *owner(int d) { return &g_pad[d]; }
static int device_of(const void *o) { return o == HANDHELD ? -2 : !o ? -1 : (const nxin_pad *)o - g_pad; }
static int take(int d, const char *name, int lab) { return d; }
static int known_of(int d) { return -1; }
static const char *name_of(const void *o) { return "pad"; }
static uint64_t now_ns(void) { return 1; }
uint32_t dm_pad_usable(void) { return 3; }
static void fill(const void *o) { assert(0); }
static void publish_pad(int p) {}
"""

CHECK = r"""
static void start(void) {
    ctrl_arg arg = {.min=1, .max=2};
    pad_join_start(&g_join, &arg, g_slots.owner, 3);
    g_joining = 1;
}
static void join(int d) {
    assert(nxhost_input_key(d, AK_BUTTON_L1, true));
    assert(nxhost_input_key(d, AK_BUTTON_R1, true));
}
int main(void) {
    char buf[2048]; int shown = 1;
    for (int i=0; i<2; i++) { g_slots.owner[i] = owner(i); g_pad[i].map = &map; }
    g_labelled[1] = 1;
    for (int mode=0; mode<4; mode++) {
        g_labelled[0] = mode == 3 ? 0 : mode;
        nxin_map_parse(&map, mode == 3 ? "BUTTON_A=NONE,BUTTON_B=NONE,BUTTON_X=A,BUTTON_Y=B" : "", NULL, 0);
        int ok = mode == 3 ? AK_BUTTON_X : mode ? AK_BUTTON_A : AK_BUTTON_B;
        int cancel = mode == 3 ? AK_BUTTON_Y : mode ? AK_BUTTON_B : AK_BUTTON_A;
        start(); join(0); join(1);
        nxhost_ctrl_state(buf, sizeof buf);
        printf("%s", buf); fflush(stdout);
        shown &= !!(strstr(buf, mode == 3 ? "\tX\tY\n" : mode ? "\tA\tB\n" : "\tB\tA\n"));
        shown &= !!(strstr(buf, mode == 3 ? "2\t1\tpad\t-\t\tX\t\n" : "2\t1\tpad\t-\t\tA\t\n"));
        assert(nxhost_input_key(1, mode == 3 ? AK_BUTTON_Y : AK_BUTTON_B, true) && !g_join.done);
        assert(nxhost_input_key(0, ok, true) && g_join.done == 1 && !g_pad[0].keys);
        start(); join(0);
        assert(nxhost_input_key(0, cancel, true) && g_join.done == -1);
        g_joining = 0;
        assert(nxhost_input_key(0, ok, true) && g_pad[0].keys == DM_BTN_A);
        nxhost_input_key(0, ok, false);
        assert(nxhost_input_key(0, cancel, true) && g_pad[0].keys == DM_BTN_B);
        nxhost_input_key(0, cancel, false);
    }
    nxin_map_parse(&map, "", NULL, 0);
    start(); join(1); join(0);
    nxhost_ctrl_state(buf, sizeof buf);
    shown &= !!strstr(buf, "1\t1\tpad\t-\t\tA\tB\n2\t0\tpad\t-\t\tB\t\n");
    nxin_map_parse(&map, "BUTTON_A=NONE,BUTTON_B=NONE", NULL, 0);
    start(); join(0);
    nxhost_ctrl_state(buf, sizeof buf);
    shown &= !!strstr(buf, "1\t0\tpad\t-\t\t\t\n");
    start(); nxhost_ctrl_button(1); assert(!g_join.done);
    nxhost_ctrl_button(2); assert(g_join.player[0] == HANDHELD);
    nxhost_ctrl_button(1); assert(g_join.done == 1);
    start(); nxhost_ctrl_button(0); assert(g_join.done == -1);
    assert(shown);
}
"""
