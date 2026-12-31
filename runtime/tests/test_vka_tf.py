"""Validate the Android vertex and geometry capture modules."""
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VKA = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
VERTEX = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" %vertex %xyz %normal %tangent
OpDecorate %vertex BuiltIn VertexIndex
OpDecorate %xyz Location 0
OpDecorate %normal Location 1
OpDecorate %tangent Location 2
%void = OpTypeVoid
%fn = OpTypeFunction %void
%bool = OpTypeBool
%int = OpTypeInt 32 1
%float = OpTypeFloat 32
%vec = OpTypeVector %float 4
%input = OpTypePointer Input %int
%out = OpTypePointer Output %vec
%vertex = OpVariable %input Input
%xyz = OpVariable %out Output
%normal = OpVariable %out Output
%tangent = OpVariable %out Output
%zero = OpConstant %int 0
%value = OpConstantNull %vec
%main = OpFunction %void None %fn
%start = OpLabel
OpStore %xyz %value
OpStore %normal %value
OpStore %tangent %value
%i = OpLoad %int %vertex
%first = OpIEqual %bool %i %zero
OpSelectionMerge %end None
OpBranchConditional %first %early %end
%early = OpLabel
OpReturn
%end = OpLabel
OpReturn
OpFunctionEnd
'''
GEOMETRY = """
OpCapability Geometry
OpCapability GeometryStreams
OpMemoryModel Logical GLSL450
OpEntryPoint Geometry %main "main" %value %pid
OpExecutionMode %main Triangles
OpExecutionMode %main Invocations 1
OpExecutionMode %main OutputTriangleStrip
OpExecutionMode %main OutputVertices 4
OpDecorate %value Location 0
OpDecorate %value Stream 0
OpDecorate %pid BuiltIn PrimitiveId
%void = OpTypeVoid
%fn = OpTypeFunction %void
%int = OpTypeInt 32 1
%uint = OpTypeInt 32 0
%bool = OpTypeBool
%zero = OpConstant %int 0
%one = OpConstant %int 1
%out = OpTypePointer Output %int
%in = OpTypePointer Input %int
%value = OpVariable %out Output
%pid = OpVariable %in Input
%emit = OpFunction %void None %fn
%block = OpLabel
OpStore %value %one
OpEmitStreamVertex %zero
OpReturn
OpFunctionEnd
%main = OpFunction %void None %fn
%start = OpLabel
%p = OpLoad %int %pid
%cull = OpIEqual %bool %p %zero
OpSelectionMerge %end None
OpBranchConditional %cull %early %end
%early = OpLabel
OpReturn
%end = OpLabel
%x = OpFunctionCall %void %emit
OpEndStreamPrimitive %zero
OpStore %value %one
OpEmitVertex
OpEndPrimitive
OpReturn
OpFunctionEnd
"""
DRIVER = '''
#include "vulkan/vka_tf.h"
#include "gpu/nvn_capture.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    uint8_t ctl[0x760];
    uint32_t words[1024];
    uint8_t key[8] = {1, 3, 5, 7, 2, 4, 6, 8};
    vka_tf_record record;
    vka_tf_layout layout;
    int gs = argc == 3 && !strcmp(argv[2], "geometry");
    int switch2 = argc == 3 && !strncmp(argv[2], "switch2", 7);
    if (switch2) {
        uint8_t table[600]; uint32_t size;
        gs = !strcmp(argv[2], "switch2-geometry");
        if (fread(ctl, 1, 0xd8, stdin) != 0xd8 || fread(&size, 4, 1, stdin) != 1 || size > sizeof table || fread(table, 1, size, stdin) != size) return 1;
        if (!vka_tf_stage_layout(key, ctl, 0xd8, table, size, &layout)) return 2;
        memcpy(record.key, key, sizeof key);
        record.layout = layout;
        if (!vka_tf_restore_layout(&record, sizeof record)) return 5;
    } else if (argc == 2 || gs) {
        if (fread(ctl, 1, sizeof ctl, stdin) != sizeof ctl) return 1;
        if (!vka_tf_stage_layout(key, ctl, sizeof ctl, NULL, 0, &layout)) return 2;
        memcpy(record.key, key, sizeof key);
        record.layout = layout;
        if (fwrite(&record, sizeof record, 1, stdout) != 1) return 1;
    } else if (argc == 3) {
        cap_reader reader;
        cap_chunk chunk;
        uint8_t *data;
        if (cap_load(&reader, argv[2]) != 1) return 1;
        int rc, have_key = 0;
        while ((rc = cap_next(&reader, &chunk, &data)) == 1) {
            if (chunk.tag == CAP_TFL1 && !vka_tf_restore_layout(data, chunk.raw)) return 5;
            if (chunk.tag == CAP_PROG && chunk.raw == sizeof(cap_prog)) {
                cap_prog *p = (cap_prog *)data;
                memcpy(key, p->key[1], sizeof key);
                have_key = p->ok & 2;
            }
        }
        if (rc < 0 || !have_key) return 1;
        if (!vka_tf_stage_layout(key, NULL, 0, NULL, 0, &layout)) return 2;
    } else return 1;
    size_t n = fread(words, sizeof *words, 1024, stdin), out_n;
    char err[160];
    vka_tf_geometry g;
    uint32_t *out = gs ? vka_tf_gs_spv(words, n, &layout, &g, &out_n, err, sizeof err)
                       : vka_tf_spv(words, n, &layout, &out_n, err, sizeof err);
    if (gs && !switch2 && out && (g.input != 3 || g.primitive != 3 || g.max_vertices != 4)) return 6;
    if (!out) { fprintf(stderr, "%s", err); return 3; }
    FILE *f = fopen(argv[1], "wb");
    if (!f) return 4;
    int ok = fwrite(out, sizeof *out, out_n, f) == out_n;
    fclose(f); free(out);
    return !ok;
}
'''


def capture(key, *layouts):
    def chunk(tag, payload):
        return struct.pack('<4sIQQII', tag, 0, len(payload), len(payload), 1, 0) + payload

    # Existing CAP_PROG record with the vertex key in guest stage slot 1.
    program = struct.pack('<IIQ8x8s32xB7x48x', 0, 2, 1, key, 2)
    return (struct.pack('<8sII', b'NVNCAP', 1, 0) + chunk(b'PROG', program)
            + b''.join(chunk(b'TFL1', layout) for layout in layouts) + chunk(b'END ', b''))


@unittest.skipUnless(all(shutil.which(t) for t in ('cc', 'spirv-as', 'spirv-val', 'spirv-dis')),
                     'needs a C compiler and SPIRV-Tools')
class TransformFeedback(unittest.TestCase):
    @staticmethod
    def build_driver(d):
        (d / 'driver.c').write_text(DRIVER)
        gpu = Path(__file__).resolve().parents[2] / 'runtime/gpu'
        subprocess.run(['cc', '-std=gnu11', *INCLUDES, '-I', VKA, '-I', gpu, gpu / 'nvn_capture.c',
                        VKA / 'vka_tf_spv.c', VKA / 'vka_tf.c', d / 'driver.c',
                        '-o', d / 'rewrite'], check=True)

    def test_geometry(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self.build_driver(d)
            ctl = bytearray(0x760)
            struct.pack_into('<II', ctl, 0, 0x98761234, 1)
            struct.pack_into('<H', ctl, 0x6dc, 4)
            ctl[0x6e8], ctl[0xdc], ctl[0x4dc] = 1, 0x20, 1
            out = d / 'capture.spv'

            def rewrite(source, env):
                module = subprocess.check_output(['spirv-as', '--target-env', env, '-o', '-', '-'], input=source.encode())
                return subprocess.run([d / 'rewrite', out, 'geometry'], input=ctl + module, capture_output=True)

            for env in ('vulkan1.0', 'vulkan1.1', 'vulkan1.3'):
                self.assertEqual(rewrite(GEOMETRY, env).returncode, 0)
                subprocess.run(['spirv-val', '--target-env', env, out], check=True)
                asm = subprocess.check_output(['spirv-dis', out], text=True)
                self.assertEqual(asm.count('OpAtomicCompareExchange'), 1)
                self.assertEqual(asm.count('OpAtomicStore'), 1)
                self.assertNotIn('GeometryStreams', asm)
                self.assertRegex(asm, r'OpFunctionCall[^\n]*\n\s+OpEmitVertex')
                self.assertEqual(asm.count('OpEmitVertex'), 2)
                self.assertEqual(asm.count('OpEndPrimitive'), 2)
                self.assertEqual(asm.count('OpFunctionCall'), 6)  # claim, two emits, two entry returns, original helper

            store = ('%arr = OpTypeRuntimeArray %uint\n%blocktype = OpTypeStruct %arr\n'
                     '%ssbo = OpTypePointer StorageBuffer %blocktype\n%ptr = OpTypePointer StorageBuffer %uint\n'
                     '%buf = OpVariable %ssbo StorageBuffer\n%u0 = OpConstant %uint 0\n')
            memory = GEOMETRY.replace('%emit = OpFunction', store + '%emit = OpFunction').replace(
                'OpEmitVertex', '%dst = OpAccessChain %ptr %buf %u0 %u0\nOpStore %dst %u0\nOpEmitVertex')
            for source, why in ((GEOMETRY.replace('Invocations 1', 'Invocations 2'), 'invocations'),
                                (GEOMETRY.replace('OpEmitStreamVertex %zero', 'OpEmitStreamVertex %one'), 'stream'),
                                (GEOMETRY.replace('Stream 0', 'Stream 1'), 'stream'),
                                (GEOMETRY.replace('Location 0', 'BuiltIn Layer'), 'routing'),
                                (GEOMETRY.replace('Location 0', 'Location 1'), 'unreadable feedback output'),
                                (memory, 'writes memory')):
                result = rewrite(source, 'vulkan1.1')
                self.assertEqual(result.returncode, 3)
                self.assertIn(why, result.stderr.decode())

    def test_switch2_table(self):
        """NVN2 keeps the layout in a table behind the control section: locations, first components and counts for each buffer"""
        def table(buffers, streams=None, raw=0, version=1):
            ctl = bytearray(0xd8)
            struct.pack_into('<II', ctl, 0, 0x98761234, 0xc9)
            ctl[0x54], ctl[0xa7] = len(buffers), raw
            t = struct.pack('<I', version) + b''.join(struct.pack('<H', stride) for stride, _ in buffers)
            t += bytes(streams or [0] * len(buffers)) + bytes(len(outs) for _, outs in buffers)
            for _, outs in buffers: t += b''.join(bytes(o[i] for o in outs) for i in range(3))
            return bytes(ctl) + struct.pack('<I', len(t)) + t

        def lanes(asm, location):
            """the components stored from an output, in order"""
            output = re.search(rf'OpDecorate (%\d+) Location {location}\b', asm)[1]
            loads = re.findall(rf'(%\d+) = OpLoad %\d+ {output}\b', asm)
            return [int(lane) for value, lane in re.findall(r'OpCompositeExtract %\d+ (%\d+) (\d)', asm) if value in loads]

        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp); self.build_driver(d); out = d / 'capture.spv'
            vertex, geometry = (subprocess.check_output(['spirv-as', '--target-env', 'vulkan1.1', '-o', '-', '-'], input=x.encode()) for x in (VERTEX, GEOMETRY))

            def rewrite(head, module=vertex, mode='switch2'):
                code = subprocess.run([d / 'rewrite', out, mode], input=head + module, capture_output=True).returncode
                if code: return code
                subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', out], check=True)
                return subprocess.check_output(['spirv-dis', '--raw-id', out], text=True)

            gap2 = 0xfc   # -4 leaves out two components
            asm = rewrite(table([(12, [(0x22, 0, 3)]), (28, [(0x20, 1, 2), (gap2, 0, 2), (0x21, 3, 1)])]))
            self.assertEqual([lanes(asm, i) for i in range(3)], [[1, 2], [3], [0, 1, 2]])
            uint = re.search(r'(%\d+) = OpTypeInt 32 0\b', asm)[1]
            constants = {k: int(v) for k, v in re.findall(rf'(%\d+) = OpConstant {uint} (\d+)\b', asm)}
            second = re.search(r'OpDecorate (%\d+) Binding 386\b', asm)[1]
            words = [constants[re.search(rf'{i} = OpIAdd {uint} %\d+ (%\d+)', asm)[1]] for i in re.findall(rf'OpAccessChain %\d+ {second} %\d+ (%\d+)', asm)]
            self.assertEqual(words, [0, 1, 4])   # the gap keeps its place
            asm = rewrite(table([(12, [(0x20 + 4 * 1 + 2, 0, 1), (0xff, 0, 1), (0x20, 0, 1)])], raw=1))
            self.assertEqual([lanes(asm, i) for i in (0, 1)], [[0], [2]])
            positioned = subprocess.check_output(['spirv-as', '--target-env', 'vulkan1.1', '-o', '-', '-'], input=VERTEX.replace('%normal Location 1', '%normal BuiltIn Position').encode())
            # the hardware's own locations name the position by its address, 0x70: its y and w
            asm = rewrite(table([(8, [(0x1d, 0, 1), (0x1f, 0, 1)])], raw=1), positioned)
            place = re.search(r'OpDecorate (%\d+) BuiltIn Position\b', asm)[1]
            loads = re.findall(rf'(%\d+) = OpLoad %\d+ {place}\b', asm)
            self.assertEqual([int(c) for v, c in re.findall(r'OpCompositeExtract %\d+ (%\d+) (\d)', asm) if v in loads], [1, 3])
            self.assertIn('OpEmitVertex', rewrite(table([(4, [(0x20, 0, 1)])]), geometry, 'switch2-geometry'))
            for why, head in (('position', table([(16, [(0, 0, 4)])])), ('stream', table([(4, [(0x20, 0, 1)])], [1])), ('fifth component', table([(8, [(0x20, 3, 2)])])),
                              ('stride', table([(4, [(0x20, 0, 2)])])), ('no buffer', table([]))):
                with self.subTest(why=why): self.assertEqual(rewrite(head), 2)
            cut = table([(4, [(0x20, 0, 1)])]); size = struct.unpack_from('<I', cut, 0xd8)[0]
            self.assertEqual(rewrite(cut[:0xd8] + struct.pack('<I', size - 1) + cut[0xdc:-1]), 2)

    def test_capture_streams(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self.build_driver(d)
            for env, scope in (('vulkan1.0', 1), ('vulkan1.2', 1), ('vulkan1.3', 1), ('vulkan1.3', 5)):
                source = VERTEX
                if scope == 5:
                    source = source.replace('OpMemoryModel Logical GLSL450',
                                            'OpCapability VulkanMemoryModel\nOpMemoryModel Logical Vulkan')
                else:  # Both an input and an output are declared but unused by the original entry point.
                    source = source.replace('%xyz %normal %tangent', '%xyz %tangent').replace('OpStore %normal %value\n', '')
                    source = source.replace('OpDecorate %xyz', 'OpDecorate %instance BuiltIn InstanceIndex\nOpDecorate %xyz')
                    source = source.replace('%xyz = OpVariable', '%instance = OpVariable %input Input\n%xyz = OpVariable')
                shader = subprocess.check_output(['spirv-as', '--target-env', env, '-o', '-', '-'],
                                                 input=source.encode())
                subprocess.run(['spirv-val', '--target-env', env, '-'], input=shader, check=True)
                for widths in ((3, 1, 1), (3, 3, 3), (3, 1), (3,)):
                    with self.subTest(env=env, scope=scope, widths=widths):
                        ctl = bytearray(0x760)
                        struct.pack_into('<II', ctl, 0, 0x98761234, 1)
                        for i, width in enumerate(widths):
                            struct.pack_into('<H', ctl, 0x6dc + 2*i, width*4)
                            ctl[0x6e8+i] = 1
                            ctl[0xdc+128*i] = 0x20+i
                            ctl[0x4dc+128*i] = width
                        out = d / 'capture.spv'
                        record = subprocess.check_output([d / 'rewrite', out], input=ctl + shader)
                        live = out.read_bytes()
                        saved = d / 'replay.nvncap'
                        saved.write_bytes(capture(record[:8], record))
                        subprocess.run([d / 'rewrite', out, saved], input=shader, check=True)
                        self.assertEqual(out.read_bytes(), live)
                        subprocess.run(['spirv-val', '--target-env', env, out], check=True)
                        asm = subprocess.check_output(['spirv-dis', '--raw-id', out], text=True)
                        self.assertEqual(asm.count('OpFunctionCall'), 2)  # both vertex returns
                        interface = re.search(r'OpEntryPoint Vertex %\d+ "main"(.*)', asm)[1].split()
                        self.assertEqual(len(interface), len(set(interface)))
                        for name in ('VertexIndex', 'InstanceIndex'):
                            self.assertIn(re.search(rf'OpDecorate (%\d+) BuiltIn {name}', asm)[1], interface)
                        uint = re.search(r'(%\d+) = OpTypeInt 32 0\b', asm)[1]
                        constants = dict(re.findall(rf'(%\d+) = OpConstant {uint} (\d+)\b', asm))
                        atomics = re.findall(r'OpAtomicStore (%\d+) (%\d+) (%\d+) (%\d+)', asm)
                        self.assertEqual(len(atomics), sum(widths) + len(widths) + 4)
                        stores = {}
                        for ptr, memory_scope, semantics, value in atomics:
                            self.assertEqual((constants[memory_scope], constants[semantics]), (str(scope), '0'))
                            self.assertNotRegex(asm, rf'OpStore {ptr}\b')
                            stores[ptr] = value
                        job = re.search(r'OpDecorate (%\d+) Binding 384\b', asm)[1]
                        job_writes = {int(constants[index]): stores[ptr] for ptr, index in
                                      re.findall(rf'(%\d+) = OpAccessChain %\d+ {job} %\d+ (%\d+)', asm) if ptr in stores}
                        self.assertEqual(set(job_writes), {*range(8, 8 + len(widths)), 12, 13, 14, 15})
                        self.assertEqual([constants[job_writes[i]] for i in (13, 14, 15)], ['1', '0', '0'])
                        for i, width in enumerate(widths):
                            stream = re.search(rf'OpDecorate (%\d+) Binding {385+i}\b', asm)[1]
                            pointers = re.findall(rf'(%\d+) = OpAccessChain %\d+ {stream} ', asm)
                            self.assertEqual(len(pointers), width)
                            output = re.search(rf'OpDecorate (%\d+) Location {i}\b', asm)[1]
                            self.assertIn(output, interface)
                            vector = re.search(rf'(%\d+) = OpLoad %\d+ {output}\b', asm)[1]
                            for lane, ptr in enumerate(pointers):
                                component = re.search(rf'(%\d+) = OpCompositeExtract %\d+ {vector} {lane}\b', asm)[1]
                                bits = re.search(rf'(%\d+) = OpBitcast %\d+ {component}\b', asm)[1]
                                self.assertEqual(stores[ptr], bits)
                        ctl[0x6dc] += 4  # stride no longer matches the captured components
                        self.assertEqual(subprocess.run([d / 'rewrite', out], input=ctl + shader).returncode, 2)

            bad_count = bytearray(record)
            bad_count[16] = 129  # first stream, after the key and four strides
            for layouts, result in (((), 2), ((b'X' + record[1:],), 2), ((record[:-1],), 5), ((bad_count,), 5)):
                saved.write_bytes(capture(record[:8], *layouts))
                self.assertEqual(subprocess.run([d / 'rewrite', out, saved], input=shader).returncode, result)


if __name__ == '__main__':
    unittest.main()
