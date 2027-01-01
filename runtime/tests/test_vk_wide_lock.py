"""The Android renderer's vka_spv_wide_lock (runtime/vulkan/vka_spv_wide.c): 64-bit minimums and maximums on an image, for a device without them, become 32-bit work under a lock."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SHADER = '''#version 460
#extension GL_EXT_shader_image_int64 : require
#extension GL_ARB_gpu_shader_int64 : require
layout(local_size_x = 8) in;
layout(set = 0, binding = 0, r64ui) uniform u64image2D flat_;
layout(set = 0, binding = 1, r64ui) uniform u64image2DArray layers;
layout(set = 0, binding = 2, rg32ui) uniform uimage2D other;
void main() {
    ivec3 at = ivec3(gl_GlobalInvocationID);
    uvec2 v = imageLoad(other, at.xy).xy;
    if (at.x < imageSize(flat_).x) { imageAtomicMax(flat_, at.xy, packUint2x32(v)); imageAtomicMin(flat_, at.yx, packUint2x32(v.yx)); }
    imageAtomicMax(layers, at, packUint2x32(v));
    RESULT
}
'''
TOOL = '''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vulkan/vka_spvpatch.h"
int main(int c, char **v) { static uint32_t w[1 << 16]; FILE *f = fopen(v[1], "rb"); size_t n = fread(w, 4, 1 << 16, f), on; fclose(f);
    if (c < 3 || !vka_spv_wide(w, n)) return 1;
    uint32_t *o = vka_spv_wide_lock(w, n, 2, 0, 32768, &on); if (!o) return 3; if (vka_spv_wide(o, on)) return 2;
    f = fopen(v[2], "wb"); fwrite(o, 4, on, f); fclose(f); free(o);
    for (size_t k = 0; k < n; k++) { uint32_t *cut = malloc(k * 4 + 1); memcpy(cut, w, k * 4); free(vka_spv_wide_lock(cut, k, 2, 0, 32768, &on)); free(cut); }   // cut short anywhere: no read past the end
    return 0; }
'''


@unittest.skipUnless(all(map(shutil.which, ('glslangValidator', 'spirv-val', 'spirv-dis', 'cc'))), 'needs glslang, SPIRV-Tools and a C compiler')
class WideLock(unittest.TestCase):
    def test_atomics_become_locked_work(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            def do(*a): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout
            (d / 't.c').write_text(TOOL)
            do('cc', '-g', '-fsanitize=address,undefined', f'-I{ROOT / "runtime"}', f'-I{ROOT}', '-o', d / 't', d / 't.c', *(ROOT / 'runtime/vulkan').glob('vka_spv*.c'))
            for env in 'vulkan1.1', 'vulkan1.2':   # SPIR-V 1.5 lists every variable at the entry point
                (d / 's.comp').write_text(SHADER.replace('RESULT', ''))
                do('glslangValidator', '-V', '--target-env', env, d / 's.comp', '-o', d / 'a.spv')
                do(d / 't', d / 'a.spv', d / 'b.spv'); do('spirv-val', '--target-env', env, d / 'b.spv')
                code = do('spirv-dis', d / 'b.spv')
                for gone in 'R64ui', 'Int64Atomics', 'Int64ImageEXT', 'OpImageTexelPointer': self.assertNotIn(gone, code)
                self.assertEqual(code.count('OpAtomicCompareExchange '), 3)   # a function for each image and operation
                self.assertEqual(code.count('OpFunctionCall'), 3)
                self.assertEqual(code.count('OpTypeImage %uint 2D 0 0 0 2 Rg32ui'), 1)   # the plain image's type serves both
            # A result that is read is not what the locks give: left alone
            (d / 's.comp').write_text(SHADER.replace('RESULT', 'imageStore(other, at.xy, uvec4(unpackUint2x32(imageAtomicAdd(flat_, at.xy, 1ul)), 0, 0));'))
            do('glslangValidator', '-V', '--target-env', 'vulkan1.1', d / 's.comp', '-o', d / 'a.spv')
            self.assertEqual(subprocess.run([d / 't', d / 'a.spv', d / 'b.spv']).returncode, 3)


if __name__ == '__main__': unittest.main()
