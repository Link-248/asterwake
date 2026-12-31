"""Every geometry shader gets its module for the draw's primitive, however many the game has, and a refused one is asked once."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = (ROOT / 'runtime/vulkan/vka_shader.c').read_text(encoding='utf-8')

STUB = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef struct vka_shader { uint64_t key; int *e; struct vka_shader *gs_alt; uint8_t gs_in, gs_decl, gs_no, gs_min; void *mods[1]; } vka_shader;
typedef int VkResult; typedef struct { int sType; size_t codeSize; const uint32_t *pCode; } VkShaderModuleCreateInfo;
enum { VK_NULL_HANDLE, VK_ERROR_UNKNOWN = -13, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO = 0, DMSH_VK_MOD_BASE = 0 };
static int made, refused, asked;
static int make(int dev, const void *ci, void *a, void **m) { (void)dev; (void)ci; (void)a; *m = &made; made++; return 0; }
static struct { int (*vkCreateShaderModule)(int, const void *, void *, void **); } vk = {make}; static struct { int dev; } V;
#define VLOGQ(...) ((void)0)
#define VRED(...) (refused++)
static int vka_spv_gs_vertices(const uint32_t *w, size_t n) { (void)w; (void)n; return 3; }
static int least;
static int vka_spv_gs_min(const uint32_t *w, size_t n) { assert(w && n == 1); return least; }
static uint32_t *base_words(vka_shader *s, size_t *nb, char *err, size_t n) {
    asked++; if (s->gs_in == 2) { snprintf(err, n, "no"); return NULL; }
    *nb = 4; return calloc(1, 4);
}
static void prep_words(int *e, uint64_t k, uint32_t **w, size_t *n) { (void)e; (void)k; (void)w; (void)n; }
static void vka_shader_own_init(vka_shader *v, const vka_shader *s, int m) { (void)m; *v = (vka_shader){.key = s->key, .e = s->e}; }
@CODE@
int main(void) {
    enum { N = 300 };
    static vka_shader s[N]; static vka_shader *v[N];
    for (int i = 0; i < N; i++) { s[i].key = i + 1; assert(vka_shader_gs_input(&s[i], 3) == &s[i]); v[i] = vka_shader_gs_input(&s[i], 1); assert(v[i] && v[i] != &s[i] && v[i]->gs_in == 1); }
    for (int i = 0; i < N; i++) { vka_shader *six = vka_shader_gs_input(&s[i], 6); assert(six && six->gs_in == 6 && vka_shader_gs_input(&s[i], 1) == v[i] && vka_shader_gs_input(&s[i], 6) == six); }
    assert(made == 2 * N && !refused);
    assert(!vka_shader_gs_input(&s[0], 2) && refused == 1); int had = asked;
    assert(!vka_shader_gs_input(&s[0], 2) && refused == 1 && asked == had);
    for (least = 0; least <= 3; least++) {
        vka_shader t = {.key = 1000};
        int start = asked, extra = least == 3 ? 0 : least;
        assert(vka_shader_gs_min(&t) == extra && vka_shader_gs_min(&t) == extra);
        assert(vka_shader_gs_input(&t, 3) == &t && asked == start + 1);
    }
    return 0;
}
'''


class GsInput(unittest.TestCase):
    def test_no_limit_and_one_refusal(self):
        a = SRC.index('int vka_shader_gs_min(')
        code = SRC[a:SRC.index('\n}\n', SRC.index('vka_shader *vka_shader_gs_input(', a)) + 3]
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d, 't.c'), Path(d, 't')
            c.write_text(STUB.replace('@CODE@', code), encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-o', exe, c], check=True)
            subprocess.run([exe], check=True)


if __name__ == '__main__':
    unittest.main()
