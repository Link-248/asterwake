"""The Android renderer's vka_spv_pool_lists (runtime/vulkan/vka_spv_poollist.c): reads of a list through the texture pool take its start and length from the host's table."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
# seen: the bitmap of the pool reads, whose binding the table shares
SHADER = '''#version 460
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, std430) buffer B { uvec4 v[]; } b;
layout(set = 0, binding = 1, std430) buffer C { uvec4 v[]; } c;   // never written
layout(set = 1, binding = 0) uniform utexture2D pool[1 << 20];
layout(set = 2, binding = 0, std430) buffer Seen { uint bits[]; } seen;
void main() {
    uint id = b.v[0].x, x = c.v[0].y; atomicOr(seen.bits[id >> 5], 1u << (id & 31u));
    b.v[1] = READS; b.v[2] = texelFetch(pool[id], ivec2(x & 0xFFFu, x >> 12), 0);
}
'''
LIST = 'texelFetch(pool[id], ivec2(x & 0x3FFFu, x >> 14), 0) + uvec4(textureSize(pool[id], 0), 0, 0) + texelFetch(pool[id], ivec2(3, 0), 0)'
TOOL = '''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vulkan/vka_spvpatch.h"
int main(int c, char **v) { static uint32_t w[1 << 16]; FILE *f = fopen(v[1], "rb"); size_t n = fread(w, 4, 1 << 16, f), on; fclose(f); int sites = 0;
    uint32_t *o = vka_spv_pool_lists(w, n, 1, 0, 2, 0, VKA_LIST_AT, &on, &sites); if (!o) return 3; if (c < 3 || sites != 3) return 1;
    f = fopen(v[2], "wb"); fwrite(o, 4, on, f); fclose(f); free(o);
    for (size_t k = 0; k < n; k++) { uint32_t *cut = malloc(k * 4 + 1); memcpy(cut, w, k * 4); free(vka_spv_pool_lists(cut, k, 1, 0, 2, 0, VKA_LIST_AT, &on, &sites)); free(cut); }   // cut short anywhere: no read past the end
    return 0; }
'''


@unittest.skipUnless(all(map(shutil.which, ('glslangValidator', 'spirv-val', 'spirv-dis', 'cc'))), 'needs glslang, SPIRV-Tools and a C compiler')
class PoolLists(unittest.TestCase):
    def test_reads_take_the_start_and_length(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            def do(*a): return subprocess.run([str(x) for x in a], check=True, capture_output=True, text=True).stdout
            def compiled(env, reads):
                (d / 's.comp').write_text(SHADER.replace('READS', reads)); do('glslangValidator', '-V', '--target-env', env, d / 's.comp', '-o', d / 'a.spv')
            (d / 't.c').write_text(TOOL)
            do('cc', '-g', '-fsanitize=address,undefined', f'-I{ROOT / "runtime"}', f'-I{ROOT}', '-o', d / 't', d / 't.c', *(ROOT / 'runtime/vulkan').glob('vka_spv*.c'))
            for env in 'vulkan1.1', 'vulkan1.2':   # SPIR-V 1.5 lists every variable at the entry point
                compiled(env, LIST)
                do(d / 't', d / 'a.spv', d / 'b.spv'); do('spirv-val', '--target-env', env, d / 'b.spv')
                code = do('spirv-dis', d / 'b.spv')
                self.assertIn('Offset 196608', code)   # behind the bitmap and the locks
                self.assertEqual(code.count('OpSelect'), 3)   # the read, the size and the read at a fixed place, not the other fetch
                self.assertIn('OpDecorate %c NonWritable', code)   # without it Mesa takes every buffer for written, as two variables share a binding
                for written in '%b', '%seen': self.assertNotIn(f'OpDecorate {written} NonWritable', code)
                self.assertEqual(code.count('DescriptorSet 2'), 2)   # no binding of its own, so no other pipeline layout
            for reads in 'uvec4(0)', 'uvec4(textureSize(pool[id], 0), 0, 0)':   # no list read, and a texture's size: left alone
                compiled('vulkan1.1', reads); self.assertEqual(subprocess.run([d / 't', d / 'a.spv', d / 'b.spv']).returncode, 3)


if __name__ == '__main__': unittest.main()
