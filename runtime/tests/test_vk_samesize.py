"""The Android renderer's vka_spv_samesize (runtime/vulkan/vka_spv_samesize.c, DM_VK_SAME_SIZE): a plain 2D read at a screen-linear input's own position takes the pixel's
exact place when the picture is as large as the target. Which reads are changed, and what position the added instructions give, worked out from the module itself."""
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VKA = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
READS = {   # a read, and how many of its positions change
    'texture(t, a.xy)': 1, 'texture(t, vec2(a.x, a.y))': 1, 'texture(t, mix(a.xy, vec2(0.0), isnan(a.xy)))': 1, 'textureLod(t, a.zw, 0.0)': 1, 'texture(t, a.xy, 0.5)': 1,
    'texture(t, a.xy + 0.001)': 0, 'texture(t, p.xy)': 0, 'texture(t, c.xy)': 0, 'texture(l, a.xyz)': 0, 'textureOffset(t, a.xy, ivec2(1, 0))': 0, 'texture(t, vec2(a.x, p.y))': 0}
SHADER = '''#version 450
layout(set=0,binding=0) uniform sampler2D t; layout(set=0,binding=1) uniform sampler2DArray l;
layout(location=0) noperspective in vec4 a; layout(location=1) in vec4 p; layout(location=2) noperspective centroid in vec4 c; layout(location=0) out vec4 o;
void main() { o = %s; %s }
'''
TOOL = '''#include <stdio.h>
#include <stdlib.h>
#include "vulkan/vka_spvpatch.h"
int main(int c, char **v) { static uint32_t w[1 << 16]; FILE *f = fopen(v[1], "rb"); size_t n = fread(w, 4, 1 << 16, f), on; fclose(f); int k; uint32_t *o = vka_spv_samesize(w, n, &on, &k);
    if (!o) return puts("0"), 0; f = fopen(v[2], "wb"); fwrite(o, 4, on, f); fclose(f); free(o); printf("%d", k); return 0; }
'''


def position(path, uv, frag, size):
    """the position the module's one read uses, for an input at uv, a pixel at frag and a picture of size"""
    b = path.read_bytes(); w = struct.unpack(f'<{len(b) // 4}I', b); i = 5; val = {}; frags = set(); flt = lambda x: struct.unpack('<f', struct.pack('<I', x))[0]
    two = {131: lambda x, y: x - y, 133: lambda x, y: x * y, 136: lambda x, y: x / y, 184: lambda x, y: x < y}; ftype = None
    while i < len(w):
        n, op, x = w[i] >> 16, w[i] & 0xffff, w[i:i + (w[i] >> 16)]; i += n
        if op == 22: ftype = x[1]
        elif op == 71 and x[2:] == (11, 15): frags.add(x[1])
        elif op == 43: val[x[2]] = flt(x[3]) if x[1] == ftype else x[3]
        elif op == 44: val[x[2]] = [val[k] for k in x[3:]]
        elif op == 61: val[x[2]] = [*frag, 0, 1] if x[3] in frags else [*uv, 0, 0]
        elif op == 79: v = val[x[3]] + val[x[4]]; val[x[2]] = [v[k] for k in x[5:]]
        elif op == 103: val[x[2]] = list(size)
        elif op == 111: val[x[2]] = [float(k) for k in val[x[3]]]
        elif op in two: val[x[2]] = [two[op](p, q) for p, q in zip(val[x[3]], val[x[4]])]
        elif op == 169: val[x[2]] = [p if c else q for c, p, q in zip(*(val[k] for k in x[3:]))]
        elif op == 87: return val[x[4]]


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val') and shutil.which('cc'), 'needs glslang, SPIRV-Tools and a C compiler')
class SameSize(unittest.TestCase):
    def test_which_reads_and_where(self):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            def do(*a):
                r = subprocess.run([str(x) for x in a], capture_output=True, text=True); assert r.returncode == 0, r.stdout + r.stderr; return r.stdout
            (d / 't.c').write_text(TOOL); do('cc', '-g', '-fsanitize=address,undefined', *INCLUDES, f'-I{VKA}', f'-I{Path(__file__).resolve().parents[2] / 'runtime'}', '-o', d / 't', d / 't.c', *VKA.glob('vka_spv*.c'))
            def patch(read, more='', out='b.spv'):
                (d / 's.frag').write_text(SHADER % (read, more)); do('glslangValidator', '-V', '--target-env', 'vulkan1.2', d / 's.frag', '-o', d / 'a.spv')
                n = int(do(d / 't', d / 'a.spv', d / out)); n and do('spirv-val', '--target-env', 'vulkan1.2', d / out); return n
            for read, n in READS.items():
                for more in '', 'o += gl_FragCoord;', 'o.x += float(textureSize(t, 0).x);':   # with the pixel's place and the size query there already, and without
                    self.assertEqual(patch(read, more), n, read + more)
            patch('texture(t, a.xy)'); b = (d / 'a.spv').read_bytes(); w = list(struct.unpack(f'<{len(b) // 4}I', b)); i = 5   # the translator writes the operand word also when it is None
            while w[i] & 0xffff != 87: i += w[i] >> 16
            w[i:i + 5] = [6 << 16 | 87, *w[i + 1:i + 5], 0]; (d / 'n.spv').write_bytes(struct.pack(f'<{len(w)}I', *w)); self.assertEqual(do(d / 't', d / 'n.spv', d / 'b.spv'), '1')
            self.assertEqual(patch('texture(t, a.xy)'), 1); size, frag = (384, 216), (200.5, 88.5); at = lambda x, y: [x / 384, y / 216]
            def near(a, b): self.assertTrue(all(abs(p - q) < 1e-12 for p, q in zip(a, b)), (a, b))
            near(position(d / 'b.spv', at(200.45, 88.55), frag, size), at(200.5, 88.5))    # the hardware's error: gone
            near(position(d / 'b.spv', at(200.5, 88.6), frag, size), at(200.5, 88.6))      # more than that: meant
            near(position(d / 'b.spv', at(100.25, 88.49), frag, size), at(100.25, 88.5))   # another scale across, the same down


if __name__ == '__main__': unittest.main()
