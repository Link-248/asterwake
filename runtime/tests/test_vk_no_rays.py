"""The Android renderer's vka_spv_no_rays (runtime/vulkan/vka_spv_norays.c): a compute shader with ray queries on a device made without them keeps its other work, and its rays
hit nothing."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SHADER = '''#version 460
#extension GL_EXT_ray_query : require
#extension GL_EXT_buffer_reference_uvec2 : require
layout(local_size_x = 1) in;
layout(set = 0, binding = 0) buffer Out { uvec2 structure; uint hits; float t; vec2 corner; uint after; } o;
rayQueryEXT q;
void main() {
    rayQueryInitializeEXT(q, accelerationStructureEXT(o.structure), 0u, 0xffu, vec3(0), 0.0, vec3(0, 0, 1), 9.0);
    while (rayQueryProceedEXT(q)) if (rayQueryGetIntersectionTypeEXT(q, false) == 0u) rayQueryConfirmIntersectionEXT(q);
    if (rayQueryGetIntersectionTypeEXT(q, true) == 1u) { o.hits++; o.t = rayQueryGetIntersectionTEXT(q, true); o.corner = rayQueryGetIntersectionBarycentricsEXT(q, true); }
    o.after = 7u;
}
'''
TOOL = '''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vulkan/vka_spvpatch.h"
int main(int c, char **v) { static uint32_t w[1 << 16]; FILE *f = fopen(v[1], "rb"); size_t n = fread(w, 4, 1 << 16, f), on; fclose(f);
    if (c < 3 || !vka_spv_rays(w, n)) return 1;
    uint32_t *o = vka_spv_no_rays(w, n, &on); if (!o || vka_spv_rays(o, on)) return 2;
    f = fopen(v[2], "wb"); fwrite(o, 4, on, f); fclose(f); free(o);
    for (size_t k = 0; k < n; k++) { uint32_t *cut = malloc(k * 4 + 1); memcpy(cut, w, k * 4); free(vka_spv_no_rays(cut, k, &on)); free(cut); }   // cut short anywhere: no read past the end
    return 0; }
'''


@unittest.skipUnless(all(map(shutil.which, ('glslangValidator', 'spirv-val', 'spirv-opt', 'spirv-dis', 'cc'))), 'needs glslang, SPIRV-Tools and a C compiler')
class NoRays(unittest.TestCase):
    def test_the_rest_of_the_program_stays(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            def do(*a): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout
            (d / 't.c').write_text(TOOL); (d / 's.comp').write_text(SHADER)
            do('cc', '-g', '-fsanitize=address,undefined', f'-I{ROOT / "runtime"}', f'-I{ROOT}', '-o', d / 't', d / 't.c', ROOT / 'runtime/vulkan/vka_spv_norays.c')
            do('glslangValidator', '-V', '--target-env', 'vulkan1.2', d / 's.comp', '-o', d / 'a.spv')
            do(d / 't', d / 'a.spv', d / 'b.spv'); do('spirv-val', '--target-env', 'vulkan1.2', d / 'b.spv')
            code = do('spirv-dis', d / 'b.spv')
            for word in 'RayQuery', 'ray_query', 'AccelerationStructure': self.assertNotIn(f'Op{word}', code); self.assertNotIn(f'{word}KHR', code)
            do('spirv-opt', '-O', d / 'b.spv', '-o', d / 'c.spv'); left = do('spirv-dis', d / 'c.spv')   # the optimizer sees that nothing is hit: only the last store is left
            self.assertEqual(left.count('OpStore'), 1, left); self.assertIn('%uint_7', left.split('OpStore')[1])


if __name__ == '__main__': unittest.main()
