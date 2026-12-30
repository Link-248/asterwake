"""Buffer loads, exact stored bytes and attribute conversions in the Vulkan rewrites."""
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from tools.parts import take, whole

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Fragment, bits, fixture, output, run
from test_dmsh_maxwell_rules import signed
from test_dmsh_value_memory import INITIAL, read
from test_dmsh_value_vulkan import available, validated
from test_vk_spv_module import assemble
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VKA = Path(__file__).resolve().parents[2] / 'runtime/vulkan'

# Compile just the reachable rewrite and helpers with both sanitizers. The
# other entry points in this translation unit can take longer than the suite.
PATCH = '''#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#pragma clang attribute push (__attribute__((internal_linkage)), apply_to = function)
#include "vulkan/vka_spv_types.c"
#pragma clang attribute pop
'''


class Bytes(run.Lane):
    """One byte array per descriptor. The module supplies each view's actual stride."""
    def field(self, p):
        def decoration(var, name):
            value, = [int(d[1]) for d in self.mod.deco[var] if d[0] == name]
            return value

        member, index = p.path
        block = self.mod.types[self.mod.gvars[p.key][0]][1][1]
        array = self.mod.types[block][1][member]
        element, = self.mod.types[array][1]
        size = int(self.mod.types[element][1][0]) // 8
        start = index * decoration(array, 'ArrayStride')
        buffer = self.env.buffers[decoration(p.key, 'Binding')]
        if member or ['0', 'Offset', '0'] not in self.mod.deco[block] or start + size > len(buffer):
            raise AssertionError((p.key, p.path))
        return buffer, start, size

    def load(self, p, tid):
        if p.mem in ('cb', 'sb'):
            data, start, n = self.field(p)
            return int.from_bytes(data[start:start+n], 'little')
        return super().load(p, tid)

    def store(self, p, v):
        if p.mem in ('cb', 'sb'):
            data, start, n = self.field(p)
            data[start:start+n] = v.to_bytes(n, 'little')
        else:
            super().store(p, v)

    def exec(self, op, a):
        if op == 'OpUConvert':
            width = int(self.mod.types[a[0]][1][0])
            return self.v(a[1]) % (1 << width)
        return super().exec(op, a)


native = unittest.skipUnless(shutil.which('clang') and shutil.which('spirv-as') and fixture.DIS and fixture.VAL,
                             'requires clang and SPIR-V Tools')


def compile_tool(work, text):
    (work / 'test.c').write_text(text)
    subprocess.run(['clang', '-O0', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    *INCLUDES, f'-I{VKA}', '-o', work / 'check', work / 'test.c'], check=True)
    return work / 'check'


def vertex_tool():
    # Compile the production format selection, mask update and SPIR-V rewrite
    # together. Only symbolic format equality is needed on the host.
    draw = whole(VKA / 'vka_draw.c')
    table = take('runtime/vulkan/vka_draw.c', 'VF VROW VSCALED VIN_CONVERT vin_format')
    names = set(re.findall(r'\bVK_FORMAT_\w+', table))
    names.update('VK_FORMAT_' + n + '_' + s for n, s in re.findall(r'VF\((R\w+), (\w+)\)', table))
    masks, = [s for s in draw.splitlines() if 'if (retype == DMSH_VK_TYPE_UINT)' in s]
    pipeline = whole(VKA / 'vka_pso.c')
    args, = re.findall(r'vka_shader_vin_module\(s, (.*?), swz\)', pipeline)
    formats = ', '.join(['VK_FORMAT_UNDEFINED', *sorted(names - {'VK_FORMAT_UNDEFINED'})])
    return PATCH + f'''
#include "vulkan/vka_gkey.h"
#include "gpu/nvn.h"
#include "gpu/dmsh_abi_vk.h"
typedef enum {{ {formats} }} VkFormat;
{table}
int main(void) {{
    const int fmt[] = {{NVN_FORMAT_RGBA32UI, NVN_FORMAT_RGBA32I, NVN_FORMAT_RGBA32_I2F,
                       NVN_FORMAT_R32_UI2F, NVN_FORMAT_RG32_UI2F, NVN_FORMAT_RGB32_UI2F, NVN_FORMAT_RGBA32_UI2F}};
    const int location[] = {{0, 1, 2, 3, 4, 5, 31}};
    vka_gkey key = {{0}}, *k = &key;
    for (int j = 0; j < 7; ++j) {{
        int changed, retype, loc = location[j];
        VkFormat type = vin_format(fmt[j], DMSH_VK_TYPE_FLOAT, &changed, &retype);
        int row = j < 3 ? 3 : j - 3;
        if (changed || (type != VROW[row][10] && type != VROW[row][11])) return 2;
        fputc(type == VROW[row][11], stdout);
        {masks}
    }}
    uint32_t w[4096];
    int order[] = {{0}}, i = 0;
    size_t nw = fread(w, 4, 4096, stdin), n = 0;
    char err[256] = "";
    uint32_t *out = vka_spv_vin_retype(w, nw, {args}, &n, err, sizeof err);
    if (!out) {{ fputs(err, stderr); return 3; }}
    int ok = fwrite(out, 4, n, stdout) == n;
    free(out);
    return !ok;
}}
'''


def vertex_input():
    # Load a vector and an individual component. The final location also
    # exercises the high bit of the per-attribute mask.
    labels, declarations, body, variables = [], [], [], []
    for i, loc in enumerate((0, 1, 2, 3, 4, 5, 31)):
        variables.extend([f'%a{i}', f'%v{i}', f'%s{i}'])
        labels += [f'OpDecorate %a{i} Location {loc}', f'OpDecorate %v{i} Location {2*i}',
                   f'OpDecorate %s{i} Location {2*i+1}']
        declarations += [f'%a{i} = OpVariable %vin Input', f'%v{i} = OpVariable %vout Output',
                         f'%s{i} = OpVariable %sout Output']
        body += [f'%w{i} = OpLoad %vec %a{i}', f'OpStore %v{i} %w{i}',
                 f'%p{i} = OpAccessChain %sin %a{i} %zero', f'%x{i} = OpLoad %float %p{i}', f'OpStore %s{i} %x{i}']
    return assemble(f'''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" {' '.join(variables)}
{chr(10).join(labels)}
%void = OpTypeVoid
%fn = OpTypeFunction %void
%float = OpTypeFloat 32
%vec = OpTypeVector %float 4
%uint = OpTypeInt 32 0
%zero = OpConstant %uint 0
%vin = OpTypePointer Input %vec
%sin = OpTypePointer Input %float
%vout = OpTypePointer Output %vec
%sout = OpTypePointer Output %float
{chr(10).join(declarations)}
%main = OpFunction %void None %fn
%block = OpLabel
{chr(10).join(body)}
OpReturn
OpFunctionEnd''')


@native
class VertexInputs(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        data = vertex_input()
        validated(run.vk_android_spv.Module(data))
        with tempfile.TemporaryDirectory() as d:
            check = compile_tool(Path(d), vertex_tool())
            rewritten = subprocess.check_output([check], input=data)
        cls.signed = tuple(rewritten[:7])
        cls.mod = validated(run.vk_android_spv.Module(rewritten[7:]))
        cls.high = cls.read((0x80000000, 0xffff0000, 0x80000100, 0xffffff00))

    @classmethod
    def read(cls, values):
        # The vertex buffer is read as raw words. A short attribute is
        # completed by Vulkan with zeros and a final integer one.
        inputs = {}
        for i, loc in enumerate((0, 1, 2, 3, 4, 5, 31)):
            n = 4 if i < 3 else i - 2
            inputs[loc] = values[:n] + (0, 0, 0, 1)[n:]
        lane = Fragment(cls.mod, inputs)
        for event in lane.run():
            raise AssertionError(event)
        actual, expected = [], []
        for i in range(7):
            x = inputs[31 if i == 6 else i]
            if i == 2:
                x = tuple(bits(signed(v)) for v in x)
            elif i >= 3:
                x = tuple(bits(v) for v in x)
            whole, first = output(lane.env, 2*i), output(lane.env, 2*i+1)
            actual.append((tuple(whole[j] for j in range(4)), first[0]))
            expected.append((x, x[0]))
        return actual, expected

    def test_raw_and_signed(self):
        self.assertEqual(self.signed[:3], (0, 1, 1))
        for actual, expected in (self.high, self.read((0x80000000, 0xffff0000, 0, 0x7fff0000))):
            self.assertEqual(actual[:3], expected[:3])

    def test_unsigned_below_sign(self):
        actual, expected = self.read((1, 0, 0x1000000, 0x7fff0000))
        self.assertEqual(actual, expected)

    @unittest.expectedFailure
    def test_unsigned_high_bit(self):
        """ALD from *32_UI2F. vin_format loses unsignedness before OpConvertSToF."""
        actual, expected = self.high
        self.assertEqual(actual[3:], expected[3:])
        self.assertEqual(self.signed[3:], (0, 0, 0, 0))


@available
class Loads(unittest.TestCase):
    def test_buffer_block(self):
        # Start with the translator's SPIR-V 1.3 BufferBlock layout. The
        # storage-class rewrite must follow both buffers and their pointers.
        write = '''
%offset{i} = OpIAdd %u %slot %c{i}
%dest{i} = OpAccessChain %word %dst %c0 %offset{i}
OpStore %dest{i} %{value}
'''
        source = '''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %invocation
OpExecutionMode %main LocalSize 16 1 1
OpDecorate %invocation BuiltIn LocalInvocationIndex
OpDecorate %src DescriptorSet 0
OpDecorate %src Binding 1
OpDecorate %dst DescriptorSet 0
OpDecorate %dst Binding 2
OpDecorate %array ArrayStride 4
OpDecorate %block BufferBlock
OpMemberDecorate %block 0 Offset 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%u = OpTypeInt 32 0
%array = OpTypeRuntimeArray %u
%block = OpTypeStruct %array
%buffer = OpTypePointer Uniform %block
%word = OpTypePointer Uniform %u
%input = OpTypePointer Input %u
%src = OpVariable %buffer Uniform
%dst = OpVariable %buffer Uniform
%invocation = OpVariable %input Input
%c0 = OpConstant %u 0
%c1 = OpConstant %u 1
%c2 = OpConstant %u 2
%c3 = OpConstant %u 3
%c4 = OpConstant %u 4
%five = OpConstant %u 5
%byte = OpConstant %u 8
%half = OpConstant %u 16
%main = OpFunction %void None %fn
%entry = OpLabel
%id = OpLoad %u %invocation
%slot = OpIMul %u %id %five
%index = OpShiftRightLogical %u %id %c2
%p = OpInBoundsAccessChain %word %src %c0 %index
%x = OpLoad %u %p
%b = OpBitwiseAnd %u %id %c3
%h = OpBitwiseAnd %u %id %c2
%bo = OpIMul %u %b %byte
%ho = OpIMul %u %h %byte
%u8 = OpBitFieldUExtract %u %x %bo %byte
%s8 = OpBitFieldSExtract %u %x %bo %byte
%u16 = OpBitFieldUExtract %u %x %ho %half
%s16 = OpBitFieldSExtract %u %x %ho %half
''' + ''.join(write.format(i=i, value=v) for i, v in enumerate(('u8', 's8', 'u16', 's16', 'x'))) + '''
OpReturn
OpFunctionEnd'''
        data = subprocess.check_output(['spirv-as', '--target-env', 'vulkan1.1', '-o', '-', '-'], input=source.encode())
        m = run.vk_android_spv.Module(data)
        original = validated(m, 'vulkan1.1')
        self.assertEqual(run.vk_android_spv.buffer_block_to_storage(m), 1)
        for stage, mod in enumerate((original, validated(m))):
            for data in (INITIAL[:16], bytes(x ^ 255 for x in INITIAL[:16])):
                with self.subTest(stage=stage, data=data.hex()):
                    env = run.Env(mod, {})
                    env.buffers = {1: data, 2: bytearray([0xaa] * 16 * 20)}
                    for i in range(16):
                        self.assertEqual(list(Bytes(env, i).run()), [])
                        want = tuple(read(data, size, i // n * n)[0] for size, n in enumerate((1, 1, 2, 2, 4)))
                        self.assertEqual(struct.unpack_from('<5I', env.buffers[2], i * 20), want)


if __name__ == '__main__':
    unittest.main()
