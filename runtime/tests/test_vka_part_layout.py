"""Which shader part may be made with its own bindings alone (vka_pso.c part_layout_of): only one whose descriptors come first in the joined set."""
import subprocess, tempfile, unittest
from pathlib import Path
from tools.parts import take

PSO = Path(__file__).resolve().parents[2] / 'runtime/vulkan/vka_pso.c'
MODEL = r'''
#include <assert.h>
#include <stdint.h>
enum { VKA_NSTAGE = 8, VKA_PAD_BINDING = 255, DMSH_VK_SET_DRAW = 0, DMSH_VK_KIND_TEX_POOL = 1, DMSH_VK_KIND_SAMP_POOL = 2 };
typedef struct { int set, kind, desc; uint32_t binding, count; } dmsh_vk_bind;
typedef struct { unsigned bind_count; } entry;
typedef struct { int first, memu, gs_fx; const entry *e; const dmsh_vk_bind *b; } vka_shader;
enum { VK_DRIVER_ID_MESA_TURNIP = 18 };
static struct { int ssbo_units, driver_id; } V;
static uint32_t vka_pad_size(int desc, int units) { (void)units; return (uint32_t)desc; }
static uint32_t vka_pad_start(uint32_t n) { return n <= 16 ? 16 : (n + 15) / 16 * 16; }
typedef struct { uint64_t id; } vka_layout;
static uint32_t vka_vs_base; static int vka_free_parts;
static int pre_layout_on(void) { return 1; }
static int vka_tf_shader(const vka_shader *s) { (void)s; return 0; }
static int layout_pad(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *o) {
    (void)compute; o->id = pad;
    for (int i = 0; i < VKA_NSTAGE; i++) if (sh[i]) o->id += 1u << i;
    return 1;
}
'''
MAIN = r'''
static const entry NONE = {0}, ONE = {1};
int main(void) {
    const vka_layout both = {3};
    for (int pixel_first = 0; pixel_first < 2; pixel_first++) for (int mesh = 0; mesh < 2; mesh++) {
        // a mesh draw's generated vertex shader binds at VKA_MEMU_ARENA_BINDING, behind every pixel shader's bindings
        vka_vs_base = pixel_first ? 320 : 0;
        vka_shader vs = {mesh ? 382 : (int)vka_vs_base, mesh ? 2 : 0, 0, &NONE, 0}, fs = {64, 0, 0, &NONE, 0}, *sh[VKA_NSTAGE] = {&vs, &fs};
        assert(part_layout_of(sh, &both, 0).id == (vs.first < fs.first ? 1 : 3));
        uint64_t pixel = part_layout_of(sh, &both, 1).id;
        assert(pixel == 3 || (pixel == 2 && fs.first < vs.first));
    }
    // parts that fit every partner: both alone, the pixel shader's behind the padding of its vertex shader (a mesh draw's too), the generated vertex shader's with the pair
    vka_vs_base = 0; vka_free_parts = 1;
    for (int mesh = 0; mesh < 2; mesh++) {
        vka_shader vs = {mesh ? 382 : 0, mesh ? 2 : 0, 0, &NONE, 0}, fs = {64, 0, 0, &NONE, 0}, *sh[VKA_NSTAGE] = {&vs, &fs};
        assert(part_layout_of(sh, &both, 0).id == (mesh ? 3 : 1));
        assert(part_layout_of(sh, &both, 1).id == 2 + 16);
    }
    // geometry and tessellation bind before the pixel shader: its part starts behind them all, the other part keeps the joined set
    const dmsh_vk_bind ten = {.desc = 10, .count = 1, .binding = 200}, last = {.desc = 10, .count = 1, .binding = VKA_PAD_BINDING};
    for (int stage = 2; stage < VKA_NSTAGE; stage++) for (int how = 0; how < 3; how++) {
        vka_shader vs = {.e = &ONE, .b = &ten}, fs = {.e = &NONE}, more = {.e = &ONE, .b = how == 1 ? &last : &ten, .gs_fx = how == 2}, *sh[VKA_NSTAGE] = {&vs, &fs};
        sh[stage] = &more;
        int fits = stage < 5 && !how;   // (how 1, 2: the padding's place is taken by a binding, by the claim words)
        assert(vs_units(sh) == (fits ? 32 : 0));
        vka_shader control = {.e = &NONE};
        if (stage == 4) {
            // No supplied control stage. Both parts need the generated control stage's push range.
            assert(part_layout_of(sh, &both, 0).id == 3 && part_layout_of(sh, &both, 1).id == 3);
            sh[3] = &control;
        }
        assert(part_layout_of(sh, &both, 0).id == 3 && part_layout_of(sh, &both, 1).id == (fits ? 2 + 32 : 3));
        vka_free_parts = 0; assert(!vs_units(sh) && part_layout_of(sh, &both, 1).id == 3); vka_free_parts = 1;
    }
    dmsh_vk_bind b[5] = {{.desc=2}, {.binding=256, .desc=3}, {.binding=192, .desc=9}, {.binding=64, .desc=2}, {.binding=128, .desc=4}};
    vka_shader s[5], *sh[VKA_NSTAGE] = {0};
    for (int i = 0; i < 5; i++) { s[i] = (vka_shader){.e = &ONE, .b = b + i}; sh[i] = s + i; }
    assert(part_layout_of(sh, &both, 0).id == 3);   // another driver
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP;
    for (int count = 1; count <= 4; count++) {
        b[1].count = count;
        assert(part_layout_of(sh, &both, 0).id == 3);   // keep the full layout on Turnip too
        assert(part_layout_of(sh, &both, 1).id == 2 + 32);
    }
    b[1].binding = 5; assert(part_layout_of(sh, &both, 0).id == 3); b[1].binding = 256;
    b[2].binding = 300; assert(part_layout_of(sh, &both, 0).id == 3); b[2].binding = 192;
    sh[3] = sh[4] = 0; assert(part_layout_of(sh, &both, 0).id == 3 && part_layout_of(sh, &both, 1).id == 2 + 16);
    b[2].binding = VKA_PAD_BINDING; assert(part_layout_of(sh, &both, 0).id == 3); b[2].binding = 192;
    vka_free_parts = 0; assert(part_layout_of(sh, &both, 0).id == 3);
}
'''


class PartLayout(unittest.TestCase):
    def test_the_extension_list_is_not_read_after_it_is_freed(self):
        # the sizes the fixed places need were asked for with it: garbage there turned them off for a start
        text = (Path(__file__).resolve().parents[2] / 'runtime/vulkan/vka_dev.c').read_text()
        self.assertEqual(text.count('\n    free(de);\n'), 1)
        self.assertNotIn('has_ext(de', text[text.index('\n    free(de);\n'):])

    def test_which_parts_have_their_own_layout(self):
        body = take('runtime/vulkan/vka_pso.c', 'binding_units vs_units part_layout_of')
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 't.c'
            src.write_text(MODEL + body + MAIN)
            subprocess.run(['cc', '-Wall', '-Werror', str(src), '-o', f'{tmp}/t'], check=True)
            self.assertEqual(subprocess.run([f'{tmp}/t'], capture_output=True).returncode, 0)


if __name__ == '__main__':
    unittest.main()
