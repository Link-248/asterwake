"""The Vulkan library's compute modules with their subgroup shuffles through workgroup memory (spv_lds.py shuffle_lds, DMSH_VK_MOD_SHUFFLE_LDS): the rewrite of a
compute shader with the translator's shuffle patterns (LDSM's four reads of one address in the lane's 32-lane segment, MOVM's two, shuffles in a branch, in a loop and
around a function call), its structure (one store a value per block, the barriers), spirv-val of the result, what it leaves alone, and on this Mac's GPU (spirv-cross to
MSL, 32-lane SIMD-groups) the rewritten module's output against the original's, bit for bit."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from spv_lds import shuffle_lds, workgroup_bytes
from spv_module import (BUILTIN_SUBGROUP_ID, BUILTIN_SUBGROUP_SIZE, Module, OP_ACCESS_CHAIN, OP_CONTROL_BARRIER,
                        OP_GROUP_NON_UNIFORM_SHUFFLE, OP_LOAD, OP_STORE, SC_INPUT)

SPIRV_CROSS = shutil.which('spirv-cross')

SHADER = '''#version 450
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_shuffle : require
layout(local_size_x = 128) in;
layout(set = 0, binding = 0, std430) readonly buffer In { uint w[]; } src;
layout(set = 0, binding = 1, std430) writeonly buffer Out { uint w[]; } dst;
shared uint other[256];

uint seg() { return gl_SubgroupInvocationID & ~31u; }

uint movm(uint v)   // MOVM.16.MT88: two reads of one value
{
    uint l = gl_SubgroupInvocationID & 31u, r = l >> 2, t = l & 3u, h0, h1;
    h0 = bitfieldExtract(subgroupShuffle(v, seg() | ((t * 2u) * 4u + (r >> 1))), int((r & 1u) * 16u), 16);
    h1 = bitfieldExtract(subgroupShuffle(v, seg() | ((t * 2u + 1u) * 4u + (r >> 1))), int((r & 1u) * 16u), 16);
    return h0 | (h1 << 16);
}

void main()
{
    uint gid = gl_GlobalInvocationID.x, l = gl_SubgroupInvocationID & 31u, g = l >> 2;
    uint a = src.w[gid * 4u], b = src.w[gid * 4u + 1u], c = src.w[gid * 4u + 2u];
    float f = uintBitsToFloat(src.w[gid * 4u + 3u]);
    other[gl_LocalInvocationIndex] = a ^ c;
    barrier();
    uint acc = 0u;
    for (uint m = 0u; m < 4u; m++) acc += subgroupShuffle(a, seg() | (g + 8u * m)) * (m + 1u);   // LDSM.x4: one address, four rows
    uint ld0 = subgroupShuffle(a, seg() | g), ld1 = subgroupShuffle(a, seg() | (g + 8u)), ld2 = subgroupShuffle(a, seg() | (g + 16u)), ld3 = subgroupShuffle(a, seg() | (g + 24u));
    uint x = subgroupShuffle(b, seg() | (31u - l)) ^ subgroupShuffle(c, seg() | ((l + 5u) & 31u)) ^ subgroupShuffle(b, seg() | (l ^ 3u));
    float y = subgroupShuffle(f, seg() | ((l * 7u) & 31u));
    uint z = movm(b) + movm(c);
    if ((a & 1u) == 0u) x += subgroupShuffle(c, seg() | l);
    uint w = ld0 ^ subgroupShuffle(a, seg() | ((l + 1u) & 31u));
    for (uint i = 0u; i < (gl_WorkGroupID.x & 3u) + 1u; i++) w += subgroupShuffle(w, seg() | ((l + i) & 31u));   // (a uniform trip count: a lane that left reads as undefined)
    dst.w[gid * 4u] = acc ^ ld1 ^ ld2 ^ ld3; dst.w[gid * 4u + 1u] = x + other[(gl_LocalInvocationIndex + 1u) & 127u];
    dst.w[gid * 4u + 2u] = floatBitsToUint(y) ^ z; dst.w[gid * 4u + 3u] = w;
}
'''

# One value gathered lane by lane through a helper, in several blocks, a loop and beside direct shuffles of it, and a loop's changing value: what
# DMSH_VK_MOD_SHUFFLE_ROWS keeps in rows of their own.
KEPT = SHADER[:SHADER.index('shared uint other')] + '''float pick(const in float v, const in uint i, out bool ok)
{
    uint at = (gl_SubgroupInvocationID & ~31u) | i;
    float r = uintBitsToFloat(subgroupShuffle(floatBitsToUint(v), at));
    ok = at < gl_SubgroupSize;
    return ok ? r : v;
}
void main()
{
    uint gid = gl_GlobalInvocationID.x, l = gl_SubgroupInvocationID & 31u, s = gl_SubgroupInvocationID & ~31u;
    float f = uintBitsToFloat((src.w[gid * 4u] & 0x3fffffffu) | 0x20000000u);
    uint c = src.w[gid * 4u + 1u], acc = 0u, w = c; bool ok;
    acc += floatBitsToUint(pick(f, 3u, ok)); if (ok) acc ^= 5u;
    acc += floatBitsToUint(pick(f, l ^ 9u, ok));
    if ((gl_WorkGroupID.x & 1u) == 0u) acc += floatBitsToUint(pick(f, 31u - l, ok)) ^ subgroupShuffle(c, s | (l ^ 1u));
    else acc ^= subgroupShuffle(floatBitsToUint(f), s | 7u);
    for (uint i = 0u; i < (gl_WorkGroupID.x & 3u) + 2u; i++)
    {
        uint t = w * 3u + i;
        w += subgroupShuffle(t, s | ((l + i) & 31u)) + floatBitsToUint(pick(f, i, ok));
        if ((i & 1u) == 0u) w ^= subgroupShuffle(t, s | (31u - l));
        w += subgroupShuffle(t, s | (l ^ 2u));
    }
    dst.w[gid * 4u] = acc; dst.w[gid * 4u + 1u] = w; dst.w[gid * 4u + 2u] = floatBitsToUint(pick(f, 30u, ok)); dst.w[gid * 4u + 3u] = subgroupShuffle(c, s | (l ^ 4u));
}
'''

RUNNER = r'''#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice(); NSError *e = nil;
        if (!dev) { printf("no Metal device\n"); return 2; }
        MTLCompileOptions *o = [MTLCompileOptions new]; o.languageVersion = MTLLanguageVersion2_3;   // (compiled here: Xcode's offline Metal compiler is a separate download)
        id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithContentsOfFile:@(argv[1]) encoding:NSUTF8StringEncoding error:&e] options:o error:&e];
        if (!lib) { printf("library: %s\n", e.localizedDescription.UTF8String); return 1; }
        id<MTLComputePipelineState> ps = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"check"] error:&e];
        if (!ps) { printf("pipeline: %s\n", e.localizedDescription.UTF8String); return 1; }
        const int groups = 64, tg = 128, n = groups * tg;
        id<MTLBuffer> in = [dev newBufferWithLength:n * 16 options:MTLResourceStorageModeShared], out = [dev newBufferWithLength:n * 16 options:MTLResourceStorageModeShared];
        uint32_t *w = in.contents; srand(7);
        for (int i = 0; i < n * 4; i++) w[i] = (uint32_t)rand() * 2654435761u ^ (uint32_t)rand();
        id<MTLCommandQueue> q = [dev newCommandQueue]; id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
        [ce setComputePipelineState:ps]; [ce setBuffer:in offset:0 atIndex:0]; [ce setBuffer:out offset:0 atIndex:1];
        [ce dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)]; [ce endEncoding]; [cb commit]; [cb waitUntilCompleted];
        fwrite(out.contents, 16, n, stdout);
        return 0;
    }
}
'''


def compile_module(d, src=SHADER):
    (d / 's.comp').write_text(src)
    subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', str(d / 's.comp'), '-o', str(d / 's.spv')], check=True, capture_output=True)
    return Module((d / 's.spv').read_bytes())


def compile_ssa(d, src):   # (values instead of variables, as the translator's modules are when the library builder sees them)
    compile_module(d, src)
    subprocess.run(['spirv-opt', '--target-env=vulkan1.1', '--eliminate-local-single-block', '--eliminate-local-single-store', '--ssa-rewrite', '--eliminate-dead-code-aggressive',
                    str(d / 's.spv'), '-o', str(d / 'o.spv')], check=True)
    return (d / 'o.spv').read_bytes()


def ops(m, op): return [x for x in m.ins if x[0] & 0xffff == op]


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs glslang and SPIRV-Tools')
class ShuffleLdsRewrite(unittest.TestCase):
    def test_rewritten_and_valid(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); m = compile_module(d)
            n = len(ops(m, OP_GROUP_NON_UNIFORM_SHUFFLE)); before = workgroup_bytes(m)
            self.assertEqual(shuffle_lds(m, 32768), 8 * 128)   # two rows of a 128-invocation workgroup
            self.assertEqual(ops(m, OP_GROUP_NON_UNIFORM_SHUFFLE), [])
            self.assertEqual(workgroup_bytes(m), before + 8 * 128)
            xs = next(v for v, nm in m.names.items() if nm == 'dm_shuffle_rows')
            stores = [x for x in ops(m, OP_STORE) if any(y[2] == x[1] and y[3] == xs for y in ops(m, OP_ACCESS_CHAIN))]
            loads = [x for x in ops(m, OP_LOAD) if any(y[2] == x[3] and y[3] == xs for y in ops(m, OP_ACCESS_CHAIN))]
            self.assertEqual(len(loads), n)                  # every shuffle reads once
            self.assertEqual((n, len(stores)), (14, 9))     # LDSM's four reads of a share one store, MOVM's two of v one, the second read of b its first's
            (d / 'r.spv').write_bytes(m.data())
            r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(d / 'r.spv')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            for b in (BUILTIN_SUBGROUP_ID, BUILTIN_SUBGROUP_SIZE):
                self.assertIn(m.builtin_var(SC_INPUT, b)[0], m.interface())

    def test_one_store_for_ldsm(self):
        src = SHADER[:SHADER.index('shared uint other')] + '''void main()
{
    uint l = gl_SubgroupInvocationID & 31u, g = l >> 2, a = src.w[gl_GlobalInvocationID.x], s = gl_SubgroupInvocationID & ~31u;
    dst.w[gl_GlobalInvocationID.x] = subgroupShuffle(a, s | g) ^ subgroupShuffle(a, s | (g + 8u)) ^ subgroupShuffle(a, s | (g + 16u)) ^ subgroupShuffle(a, s | (g + 24u));
}
'''
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); m = compile_module(d, src)
            self.assertTrue(shuffle_lds(m, 32768))
            barriers = ops(m, OP_CONTROL_BARRIER)
            self.assertEqual(len(barriers), 2)   # the store's, and the trailing one at the block's end
            xs = next(v for v, nm in m.names.items() if nm == 'dm_shuffle_rows')
            self.assertEqual(sum(1 for x in ops(m, OP_STORE) if any(y[2] == x[1] and y[3] == xs for y in ops(m, OP_ACCESS_CHAIN))), 1)

    @unittest.skipUnless(shutil.which('spirv-opt'), 'needs spirv-opt')
    def test_kept_rows(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); data = compile_ssa(d, KEPT); plain, kept = Module(data), Module(data)
            self.assertEqual(shuffle_lds(plain, 32768), 2 * 4 * 128)
            self.assertEqual(shuffle_lds(kept, 32768, keep=True), 4 * 4 * 128)   # f and the loop's t (c is exchanged in two blocks only)
            self.assertEqual(ops(kept, OP_GROUP_NON_UNIFORM_SHUFFLE), [])
            # around the store of each, two for each exchange of c, two in the original helper that nothing calls any more
            self.assertEqual(len(ops(kept, OP_CONTROL_BARRIER)), 2 * 2 + 2 * 2 + 2)
            self.assertGreater(len(ops(plain, OP_CONTROL_BARRIER)), 10)
            (d / 'r.spv').write_bytes(kept.data())
            r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(d / 'r.spv')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            m = Module(data)
            self.assertEqual(shuffle_lds(m, 3 * 4 * 128, keep=True), 3 * 4 * 128)   # room for one row: the most used
            m = Module(data)
            self.assertEqual(shuffle_lds(m, 3 * 4 * 128 - 4, keep=True), 0)
            self.assertEqual(m.data(), data)

    def test_left_alone(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); m = compile_module(d)
            before = m.data()
            self.assertEqual(shuffle_lds(m, workgroup_bytes(m) + 8 * 128 - 4), 0)   # past the shared memory limit with the rows
            self.assertEqual(m.data(), before)
            m = compile_module(d, SHADER.replace('subgroupShuffle(', 'subgroupBroadcastFirst(').replace(', seg() |', ' + 0u *').replace('#extension GL_KHR_shader_subgroup_shuffle : require',
                                                                                                                                         '#extension GL_KHR_shader_subgroup_ballot : require'))
            before = m.data()
            self.assertEqual(shuffle_lds(m, 32768), 0)   # no shuffle
            self.assertEqual(shuffle_lds(m, 32768, keep=True), 0)
            self.assertEqual(m.data(), before)


@unittest.skipUnless(shutil.which('glslangValidator') and sys.platform == 'darwin' and shutil.which('clang') and SPIRV_CROSS, 'needs glslang, Xcode and spirv-cross')
class ShuffleLdsOnGpu(unittest.TestCase):
    def run_module(self, d, name, data):
        (d / f'{name}.spv').write_bytes(data)
        subprocess.run([SPIRV_CROSS, str(d / f'{name}.spv'), '--msl', '--msl-version', '20300', '--msl-decoration-binding', '--rename-entry-point', 'main', 'check', 'comp',
                        '--output', str(d / f'{name}.metal')], check=True)
        if not (d / 'run').exists():
            (d / 'run.m').write_text(RUNNER)
            subprocess.run(['clang', '-fobjc-arc', '-O1', str(d / 'run.m'), '-framework', 'Metal', '-framework', 'Foundation', '-o', str(d / 'run')], check=True)
        r = subprocess.run([str(d / 'run'), str(d / f'{name}.metal')], capture_output=True)
        if r.returncode == 2: self.skipTest(r.stdout.decode().strip())
        self.assertEqual(r.returncode, 0, r.stdout[:200])
        return r.stdout

    def same_output(self, src, keep):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); m = Module(compile_ssa(d, src)) if keep else compile_module(d, src)
            ref = self.run_module(d, 'native', m.data())
            self.assertTrue(shuffle_lds(m, 32768, keep))
            out = self.run_module(d, 'lds', m.data())
            self.assertEqual(len(out), len(ref))
            diff = sum(1 for i in range(0, len(ref), 4) if ref[i:i + 4] != out[i:i + 4])
            self.assertEqual(diff, 0, f'{diff} of {len(ref) // 4} words differ')
            self.assertGreater(len(set(struct.unpack(f'<{len(ref) // 4}I', ref))), 1000)   # (the outputs carry data)

    def test_same_output_as_the_instruction(self): self.same_output(SHADER, False)

    @unittest.skipUnless(shutil.which('spirv-opt'), 'needs spirv-opt')
    def test_same_output_with_kept_rows(self): self.same_output(KEPT, True)


if __name__ == '__main__':
    unittest.main()
