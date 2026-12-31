"""Test clipping and the early draw decision with a mocked vertex program."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.parts import whole

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


def source():
    s = whole(VK / 'vka_draw.c')
    start = s.index('    VkRect2D scr = R.area;', s.index('// Viewport and scissor (draw_viewport)'))
    stop = s.index('    { int xs = VKA_ENV', start)
    rd = next(line for line in s.splitlines() if 'DY_SET1(rd,' in line)
    cull = s.index('    int culled = ')
    source = s[cull:s.index('    uint64_t ind = ', cull)]
    last = next(line for line in s.splitlines() if 'const vka_shader *last_vp = ' in line)
    a = s.index('static int draw_scissor(')
    return TYPES.replace('DRAW_SCISSOR', s[a:s.index('\n}\n', a) + 3]) + last + '\n' + source + '\n' + s[start:stop] + rd + '\n' + TEST


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class Scissor(unittest.TestCase):
    def test_early_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / 'clip.c'
            f.write_text(source())
            subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Werror', str(f), '-o', 'clip'], cwd=tmp, check=True)
            for mode in ('storage', 'feedback', 'mesh', 'geometry', 'readonly', 'full', 'half', 'discard',
                         'fragment', 'viewports', 'points', 'lines', 'cull_write', 'cull_plain', 'cull_geometry'):
                with self.subTest(mode=mode):
                    subprocess.run(['./clip', mode], cwd=tmp, check=True)


TYPES = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef struct { struct { int32_t x, y; } offset; struct { uint32_t width, height; } extent; } VkRect2D;
typedef struct { int32_t x, y, w, h; } p_scissor;
typedef struct { int rast_discard, tf_on; struct { int cull; } poly; } state;
typedef struct { int plain, multi_vp; } shader;
typedef shader vka_shader;
DRAW_SCISSORstatic struct { VkRect2D area; int half, grid_slots; } R;
static struct { struct { int buffer; } info; } lighting;
static int g_rtl_pass, mesh, memu_e, capture, expand;
static shader *sh[8];
static VkRect2D drawn;
static int submitted, discard;
enum { NVN_FACE_FRONT_AND_BACK=3, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST=2 };
static int topo, xrd;
#define vka_rtlog_skip(...) ((void)0)
#define topo_class(t) (t)
#define DY_SET1(field, value, cmd) discard = (value)
#define grid_draw_note(...) ((void)0)
#define VLOG(...) ((void)0)
#define rtl_room() 0
#define exclusive_read_only(s) ((s) && (s)->plain)
static void issue(const state *d, const p_scissor *sc, int has_sc) {
"""

TEST = r"""
    drawn = scr;
    ++submitted;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *mode = argv[1];
    shader vs = {strcmp(mode, "storage") != 0};
    sh[0] = &vs;
    R.area = (VkRect2D){{0, 0}, {8, 8}};
    state d = {.tf_on = !strcmp(mode, "feedback"), .rast_discard = !strcmp(mode, "discard")};
    mesh = !strcmp(mode, "mesh");
    if (mesh) sh[7] = &vs;
    vs.multi_vp = !strcmp(mode, "viewports");   // it picks its viewport: scissor 0 says nothing about the other fifteen
    if (!strcmp(mode, "geometry")) sh[2] = &vs;
    if (!strcmp(mode, "points") || !strcmp(mode, "lines") || !strncmp(mode, "cull_", 5)) {
        d.poly.cull = NVN_FACE_FRONT_AND_BACK;
        topo = !strcmp(mode, "points") ? 0 : !strcmp(mode, "lines") ? 1 : 2;
        vs.plain = strcmp(mode, "cull_write") != 0;
        if (!strcmp(mode, "cull_geometry")) sh[2] = &vs;
        issue(&d, NULL, 0);
        if (!strcmp(mode, "cull_plain")) assert(!submitted);
        else assert(submitted == 1 && discard == !strcmp(mode, "cull_write"));
        return 0;
    }
    shader fs = {0};
    if (!strcmp(mode, "fragment")) sh[1] = &fs;
    if (!strcmp(mode, "full") || !strcmp(mode, "half")) {
        R.half = !strcmp(mode, "half");
        p_scissor sc = {-1, 3, 6, 20};
        issue(&d, &sc, 1);
        assert(submitted == 1 && !discard && drawn.offset.x == 0 && drawn.offset.y == (3 >> R.half));
        assert(drawn.extent.width == (R.half ? 3 : 5) && drawn.extent.height == 8 - drawn.offset.y);
        return 0;
    }
    for (R.half = 0; R.half <= 1; ++R.half) {
        int edge = 8 << R.half;
        p_scissor empty[] = {{edge, 0, 1, 8}, {0, edge, 8, 1}, {-8, 0, 8, 8}, {0, -8, 8, 8},
                             {3, 0, 0, 8}, {0, 3, 8, 0}, {INT32_MAX, 0, INT32_MAX, 4}};
        for (int i = 0; i < 7; ++i) {
            submitted = 0;
            issue(&d, &empty[i], 1);
            if (d.rast_discard) assert(submitted && discard && !memcmp(&drawn, &R.area, sizeof drawn));
            else if (!strcmp(mode, "readonly") || !strcmp(mode, "fragment")) assert(!submitted);
            else assert(submitted == 1 && discard == !vs.multi_vp && !drawn.extent.width && !drawn.extent.height);
        }
    }
    return lighting.info.buffer || memu_e || capture || expand;
}
"""
