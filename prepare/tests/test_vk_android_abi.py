"""The Android Vulkan shader library ABI (runtime/gpu/dmsh_abi_vk.h): the C structs have the sizes the build packs, every binding kind the build may write has a number,
the library version header is current, and the SPIR-V rewrites keep a module valid. No game files needed; the spirv-val check is skipped without SPIRV-Tools."""
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO)); import prepare  # noqa: F401 (its folders)
import dmsh_abi as abi   # noqa: E402
import spv_locals
from vk_layout import classify, place
from vk_writer import entry_parts
from shader_library import HEAD, ENTRY, MOD
from spv_bindless import pool_ubo_textures
from spv_caps import precise_minmax, strip_unused_caps
from spv_io import (CAP_MESH_SHADING, alpha_test, const_written_outputs, dual_source, gl_depth, init_outputs, int_outputs,
                    per_primitive_inputs, private_viewport_mask, retype_outputs)
from spv_lds import shuffle_lds
from spv_locals import promote_locals, scale_identity
from spv_module import (MAGIC, Module, OP_ACCESS_CHAIN, OP_BITCAST, OP_BITWISE_AND, OP_BITWISE_OR, OP_BRANCH, OP_BRANCH_CONDITIONAL,
                        OP_FUNCTION, OP_FUNCTION_CALL, OP_GROUP_NON_UNIFORM_SHUFFLE, OP_LABEL, OP_LOAD, OP_SHR_LOGICAL, OP_STORE,
                        VK_SAMPLED_IMAGE, VK_SAMPLER, VK_UNIFORM_BUFFER, _dominance)

HEADER = REPO / 'runtime/gpu/dmsh_abi_vk.h'
METAL_ONLY = {abi.KIND_GEOMETRY, abi.KIND_BORDER}   # the geometry lowering's helpers and the border colour block: no Vulkan binding


def vk_values():
    out = {}
    for m in re.finditer(r'^#define DMSH_VK_(\w+)\s+(0x[0-9A-Fa-f]+|\d+|"[^"]*")', HEADER.read_text(), re.M):
        out[m.group(1)] = m.group(2)[1:-1] if m.group(2).startswith('"') else int(m.group(2), 0)
    return out


class Abi(unittest.TestCase):
    def test_struct_sizes(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('no C compiler')
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 't.c'; src.write_text(f'#include "{HEADER}"\nint main(void) {{ return 0; }}\n')
            r = subprocess.run([cc, '-std=c11', '-c', str(src), '-o', str(Path(d) / 't.o')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_pack_formats(self):
        v = vk_values()
        self.assertEqual(struct.calcsize('<II16s16s16s16sIIIIIIQQHH12s'), v['HEADER_SIZE'])
        self.assertEqual(struct.calcsize('<QQBBHIIHH3HBBIIII8x'), v['ENTRY_SIZE'])
        self.assertEqual(struct.calcsize('<BBHBBHhHBBhHHI'), v['BIND_SIZE'])
        self.assertEqual(struct.calcsize('<IIIBBH'), v['MOD_SIZE'])
        self.assertEqual((HEAD.format, ENTRY.format, MOD.format), ('<II16s16s16s16sIIIIIIQQHH12s', '<QQBBHIIHH3HBBIIII8x', '<IIIBBH'))
        binding = dict(kind=abi.KIND_CBUF, desc=VK_UNIFORM_BUFFER, binding=12, set=0, flags=1, count=2, reg=3, off=16)
        refl = dict(bindings=[binding], c1='', vin={}, fout={}, local=[], stage='cs', flags=0, shared=0)
        _, data, _ = entry_parts('1', refl, 1)
        self.assertEqual(data, struct.pack('<BBHBBHhHBBhHHI', v['KIND_CBUF'], VK_UNIFORM_BUFFER, 12, 0, 1, 2, 3, 16, 0, 0, -1, 65535, 0, 0))

    def test_every_kind_numbered(self):
        v = vk_values()
        names = {k[len('KIND_'):] for k in v if k.startswith('KIND_')}
        for k, s in abi.VALUES.items():
            if k.startswith('KIND_') and s not in METAL_ONLY:
                self.assertIn(k[len('KIND_'):], names, f'DMSH_{k} has no DMSH_VK_{k}')
        nums = [n for k, n in v.items() if k.startswith('KIND_')]
        self.assertEqual(len(nums), len(set(nums)), 'two kinds share a number')

    def test_stage_ranges(self):
        v = vk_values()
        self.assertLessEqual(max(v['STAGE_VS'], v['STAGE_TCS'], v['STAGE_TES'], v['STAGE_GS'], v['STAGE_FS']) * v['STAGE_BINDINGS'] + v['STAGE_BINDINGS'], 0x10000)

    def test_large_stages(self):
        class Module:
            ins = ()
            def set_binding(self, i, set_, binding): self.decorated[i] = (set_, binding)

        def layout(st, kinds):
            m = Module()
            m.decorated = {}
            records = [dict(id=i, kind=kind, tbind=i, desc=d, dim=dim, reg=0, flags=0) for i, (kind, d, dim) in enumerate(kinds)]
            place(st, records[::-1], m)
            self.assertEqual(m.decorated, {e['id']: (e['set'], e['binding']) for e in records})
            return [e['binding'] for e in records if not e['set']]

        buf = (abi.KIND_CBUF, VK_UNIFORM_BUFFER, None)
        pool = (abi.KIND_TEX_POOL, VK_SAMPLED_IMAGE, None)
        tex = (abi.KIND_TEX, VK_SAMPLED_IMAGE, {'type': None})
        typed = (abi.KIND_TEX, VK_SAMPLED_IMAGE, {'type': (32, 0)})
        samp = (abi.KIND_SAMP, VK_SAMPLER, None)
        # A pool beside 64 variables does not change any of their old binding numbers.
        self.assertEqual(layout('ps', [buf, pool, samp, typed] + [tex] * 61), list(range(256, 320)))
        wide = layout('ps', [buf, pool, samp, typed] + [tex] * 67)
        self.assertEqual(wide[3:67], list(range(256, 320)))
        self.assertEqual(set(wide[:3] + wide[67:]), set(range(394, 424, 5)))
        self.assertEqual(layout('cs', [buf] * 100), list(range(64)) + list(range(390, 570, 5)))
        all_stages = {st: layout(st, [buf] * 512) for st in ('vs', 'hs', 'ds', 'gs', 'ps', 'cs', 'ts', 'ms')}
        self.assertEqual(all_stages['cs'], all_stages['vs'])
        self.assertEqual(all_stages['ms'], all_stages['vs'])
        self.assertEqual(all_stages['ts'], all_stages['hs'])
        for move in (0, 320):
            slots = [x + (move if st == 'vs' else 0) for st in ('vs', 'hs', 'ds', 'gs', 'ps') for x in all_stages[st]]
            self.assertEqual(len(set(slots)), len(slots))
            self.assertTrue(all(b < 384 or 390 <= b <= 65535 for b in slots))
        with self.assertRaisesRegex(ValueError, '512'): layout('ps', [buf] * 513)


# A vertex shader as the translator writes one: a position in gl_PerVertex, one vec4 output at location 1, FMax of two floats, no GLSL import, an unused Float64 capability
VS = '''OpCapability Shader
OpCapability Float64
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" %pv %o1 %i0
OpDecorate %blk Block
OpMemberDecorate %blk 0 BuiltIn Position
OpDecorate %o1 Location 1
OpDecorate %i0 Location 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f32 = OpTypeFloat 32
%v4 = OpTypeVector %f32 4
%blk = OpTypeStruct %v4
%pblk = OpTypePointer Output %blk
%pv = OpVariable %pblk Output
%pv4 = OpTypePointer Output %v4
%o1 = OpVariable %pv4 Output
%pi4 = OpTypePointer Input %v4
%i0 = OpVariable %pi4 Input
%int = OpTypeInt 32 1
%c0 = OpConstant %int 0
%main = OpFunction %void None %fn
%l = OpLabel
%x = OpLoad %v4 %i0
%p = OpAccessChain %pv4 %pv %c0
OpStore %p %x
OpReturn
OpFunctionEnd
'''


# A pixel shader as the translator writes one: Ryujinx's support buffer (a uint first), colour 0 written from a float, colour 1 component 0 from integer bits, read back once
FS = '''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %o0 %o1
OpExecutionMode %main OriginUpperLeft
OpName %sb "support_buffer"
OpDecorate %sbt Block
OpMemberDecorate %sbt 0 Offset 0
OpMemberDecorate %sbt 1 Offset 16
OpDecorate %sb DescriptorSet 0
OpDecorate %sb Binding 0
OpDecorate %o0 Location 0
OpDecorate %o1 Location 1
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f32 = OpTypeFloat 32
%u32 = OpTypeInt 32 0
%int = OpTypeInt 32 1
%v4 = OpTypeVector %f32 4
%sbt = OpTypeStruct %u32 %v4
%psb = OpTypePointer Uniform %sbt
%sb = OpVariable %psb Uniform
%pv4 = OpTypePointer Output %v4
%pf = OpTypePointer Output %f32
%o0 = OpVariable %pv4 Output
%o1 = OpVariable %pv4 Output
%c0 = OpConstant %int 0
%u7 = OpConstant %u32 7
%f1 = OpConstant %f32 1
%one = OpConstantComposite %v4 %f1 %f1 %f1 %f1
%main = OpFunction %void None %fn
%l = OpLabel
OpStore %o0 %one
%bits = OpBitcast %f32 %u7
%p = OpAccessChain %pf %o1 %c0
OpStore %p %bits
%back = OpLoad %f32 %p
OpStore %p %back
OpReturn
OpFunctionEnd
'''

# A pixel shader drawn with a mesh program: flat input 0 (written per primitive), input 1 per vertex, a storage buffer read
MESH_FS = '''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %i0 %i1 %o0
OpExecutionMode %main OriginUpperLeft
OpDecorate %i0 Location 0
OpDecorate %i0 Flat
OpDecorate %i1 Location 1
OpDecorate %o0 Location 0
OpDecorate %ra ArrayStride 4
OpDecorate %sbt BufferBlock
OpMemberDecorate %sbt 0 Offset 0
OpDecorate %sb DescriptorSet 0
OpDecorate %sb Binding 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f32 = OpTypeFloat 32
%int = OpTypeInt 32 1
%v4 = OpTypeVector %f32 4
%ra = OpTypeRuntimeArray %f32
%sbt = OpTypeStruct %ra
%psb = OpTypePointer Uniform %sbt
%pf = OpTypePointer Uniform %f32
%sb = OpVariable %psb Uniform
%pin = OpTypePointer Input %v4
%pout = OpTypePointer Output %v4
%i0 = OpVariable %pin Input
%i1 = OpVariable %pin Input
%o0 = OpVariable %pout Output
%c0 = OpConstant %int 0
%main = OpFunction %void None %fn
%l = OpLabel
%a = OpLoad %v4 %i0
%b = OpLoad %v4 %i1
%p = OpAccessChain %pf %sb %c0 %c0
%s = OpLoad %f32 %p
%ab = OpFAdd %v4 %a %b
%v = OpVectorTimesScalar %v4 %ab %s
OpStore %o0 %v
OpReturn
OpFunctionEnd
'''

# A passthrough geometry shader as Ryujinx emulates it: the viewport mask output set to all, then a primitive emitted only when it is not 0
SCALE_CS = '''OpCapability Shader
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpName %sup "support_buffer"
OpDecorate %arr ArrayStride 16
OpMemberDecorate %SB 0 Offset 0
OpMemberDecorate %SB 1 Offset 16
OpMemberDecorate %SB 2 Offset 32
OpMemberDecorate %SB 3 Offset 48
OpMemberDecorate %SB 4 Offset 64
OpMemberDecorate %SB 5 Offset 80
OpDecorate %SB Block
OpDecorate %sup DescriptorSet 0
OpDecorate %sup Binding 0
%void = OpTypeVoid
%fv = OpTypeFunction %void
%int = OpTypeInt 32 1
%float = OpTypeFloat 32
%bool = OpTypeBool
%v4f = OpTypeVector %float 4
%int_73 = OpConstant %int 73
%arr = OpTypeArray %v4f %int_73
%SB = OpTypeStruct %v4f %v4f %v4f %v4f %v4f %arr
%ptr_SB = OpTypePointer Uniform %SB
%sup = OpVariable %ptr_SB Uniform
%ptr_f = OpTypePointer Uniform %float
%fi2 = OpTypeFunction %int %int %int
%int_0 = OpConstant %int 0
%int_1 = OpConstant %int 1
%int_4 = OpConstant %int 4
%int_5 = OpConstant %int 5
%int_7 = OpConstant %int 7
%float_1 = OpConstant %float 1
%main = OpFunction %void None %fv
%m0 = OpLabel
%a = OpFunctionCall %int %fetch %int_7 %int_0
%b = OpFunctionCall %int %fetch %a %int_1
%c = OpFunctionCall %int %unscale %b %int_0
%d = OpFunctionCall %int %other %c %int_0
OpReturn
OpFunctionEnd
%fetch = OpFunction %int None %fi2
%fx = OpFunctionParameter %int
%fs = OpFunctionParameter %int
%f0 = OpLabel
%fidx = OpIAdd %int %int_1 %fs
%fp = OpAccessChain %ptr_f %sup %int_5 %fidx %int_0
%fsc = OpLoad %float %fp
%fone = OpFOrdEqual %bool %fsc %float_1
OpSelectionMerge %f2 None
OpBranchConditional %fone %f1 %f2
%f1 = OpLabel
OpReturnValue %fx
%f2 = OpLabel
%fcv = OpConvertSToF %float %fx
%fmul = OpFMul %float %fcv %fsc
%fr = OpConvertFToS %int %fmul
OpReturnValue %fr
OpFunctionEnd
%unscale = OpFunction %int None %fi2
%ux = OpFunctionParameter %int
%us = OpFunctionParameter %int
%u0 = OpLabel
%uidx = OpIAdd %int %int_1 %us
%up = OpAccessChain %ptr_f %sup %int_5 %uidx %int_0
%ul = OpLoad %float %up
%usc = OpExtInst %float %glsl FAbs %ul
%uone = OpFOrdEqual %bool %usc %float_1
OpSelectionMerge %u2 None
OpBranchConditional %uone %u1 %u2
%u1 = OpLabel
OpReturnValue %ux
%u2 = OpLabel
%ucv = OpConvertSToF %float %ux
%udiv = OpFDiv %float %ucv %usc
%ur = OpConvertFToS %int %udiv
OpReturnValue %ur
OpFunctionEnd
%other = OpFunction %int None %fi2
%ox = OpFunctionParameter %int
%os = OpFunctionParameter %int
%o0 = OpLabel
%op = OpAccessChain %ptr_f %sup %int_4 %int_0
%osc = OpLoad %float %op
%oone = OpFOrdEqual %bool %osc %float_1
OpSelectionMerge %o2 None
OpBranchConditional %oone %o1 %o2
%o1 = OpLabel
OpReturnValue %ox
%o2 = OpLabel
OpReturnValue %os
OpFunctionEnd
'''

GS = '''OpCapability Geometry
OpCapability ShaderViewportMaskNV
OpExtension "SPV_NV_viewport_array2"
OpMemoryModel Logical GLSL450
OpEntryPoint Geometry %main "main" %vm
OpExecutionMode %main Triangles
OpExecutionMode %main Invocations 1
OpExecutionMode %main OutputTriangleStrip
OpExecutionMode %main OutputVertices 3
OpDecorate %vm BuiltIn ViewportMaskNV
%void = OpTypeVoid
%fn = OpTypeFunction %void
%int = OpTypeInt 32 1
%u32 = OpTypeInt 32 0
%bool = OpTypeBool
%u1 = OpConstant %u32 1
%arr = OpTypeArray %int %u1
%parr = OpTypePointer Output %arr
%pi = OpTypePointer Output %int
%vm = OpVariable %parr Output
%c0 = OpConstant %int 0
%m1 = OpConstant %int -1
%main = OpFunction %void None %fn
%l = OpLabel
%p = OpAccessChain %pi %vm %c0
OpStore %p %m1
%v = OpLoad %int %p
%z = OpIEqual %bool %v %c0
OpSelectionMerge %end None
OpBranchConditional %z %end %emit
%emit = OpLabel
OpEmitVertex
OpBranch %end
%end = OpLabel
OpReturn
OpFunctionEnd
'''


# A guest handle in the fourth word of row 19. The legacy table drops its low address bit
# and clamps element 39 to 31. These descriptor names are produced by BindlessToArray.
DYNAMIC_UBO = """OpCapability Shader
OpCapability SampledImageArrayDynamicIndexing
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpName %tex "cp_t2da_cb4_0"
OpName %mix "cp_t2da_cb196612_10568000"
OpDecorate %tex DescriptorSet 0
OpDecorate %tex Binding 11
OpDecorate %mix DescriptorSet 0
OpDecorate %mix Binding 12
%void = OpTypeVoid
%fn = OpTypeFunction %void
%u = OpTypeInt 32 0
%f = OpTypeFloat 32
%one = OpConstant %u 1
%row = OpConstant %u 19
%lane = OpConstant %u 3
%limit = OpConstant %u 31
%n = OpConstant %u 32
%image = OpTypeImage %f 2D 0 1 0 1 Unknown
%sampled = OpTypeSampledImage %image
%table = OpTypeArray %sampled %n
%pt = OpTypePointer UniformConstant %table
%pe = OpTypePointer UniformConstant %sampled
%tex = OpVariable %pt UniformConstant
%mix = OpVariable %pt UniformConstant
%main = OpFunction %void None %fn
%label = OpLabel
%a = OpShiftLeftLogical %u %row %one
%b = OpShiftRightLogical %u %lane %one
%elt = OpIAdd %u %a %b
%i = OpExtInst %u %glsl UMin %elt %limit
%p = OpAccessChain %pe %tex %i
%t = OpLoad %sampled %p
%q = OpAccessChain %pe %mix %i
%t2 = OpLoad %sampled %q
OpReturn
OpFunctionEnd
"""


@unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'SPIRV-Tools not installed')
class Rewrites(unittest.TestCase):
    def module(self, text):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'a.spvasm').write_text(text)
            subprocess.run(['spirv-as', '--target-env', 'spv1.3', str(Path(d) / 'a.spvasm'), '-o', str(Path(d) / 'a.spv')], check=True)
            return Module((Path(d) / "a.spv").read_bytes())   # SPIR-V 1.3, as the translator writes

    def valid(self, m):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'b.spv'; p.write_bytes(m.data())
            r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(p)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return subprocess.run(['spirv-dis', str(p)], capture_output=True, text=True).stdout if shutil.which('spirv-dis') else ''

    def test_shuffle_subgroup_input_types(self):
        source = """OpCapability Shader
OpCapability GroupNonUniform
OpCapability GroupNonUniformShuffle
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %lane %size %group
OpExecutionMode %main LocalSize 32 1 1
OpDecorate %lane BuiltIn SubgroupLocalInvocationId
OpDecorate %size BuiltIn SubgroupSize
OpDecorate %group BuiltIn SubgroupId
%void = OpTypeVoid
%fn = OpTypeFunction %void
%uint = OpTypeInt 32 0
%int = OpTypeInt 32 1
%pi = OpTypePointer Input %int
%pu = OpTypePointer Input %uint
%lane = OpVariable %pi Input
%size = OpVariable %pi Input
%group = OpVariable %pi Input
%scope = OpConstant %uint 3
%zero = OpConstant %uint 0
%main = OpFunction %void None %fn
%label = OpLabel
%v = OpGroupNonUniformShuffle %uint %scope %zero %zero
OpReturn
OpFunctionEnd
"""
        for version in (0x10300, 0x10400):
            for kind in ('signed', 'unsigned', 'absent'):
                with self.subTest(version=version, kind=kind):
                    text = source
                    if kind == 'unsigned': text = text.replace('%pi Input', '%pu Input')
                    if kind == 'absent':
                        text = '\n'.join(line for line in source.replace(' %lane %size %group', '').splitlines()
                                         if not line.startswith(('OpDecorate', '%lane ', '%size ', '%group ')))
                    m = self.module(text)
                    m.header[1] = version
                    self.valid(m)
                    before = m.data()
                    self.assertEqual(shuffle_lds(m, 1023), 0)
                    self.assertEqual(m.data(), before)
                    self.assertEqual(shuffle_lds(m, 1024), 1024)
                    self.valid(m)
                    self.assertFalse(any(x[0] & 0xffff == OP_GROUP_NON_UNIFORM_SHUFFLE for x in m.ins))

    def test_pushed_table_reads_rebased_handle(self):
        m = self.module(DYNAMIC_UBO.replace('cb4_0', 'cb24_0').replace('cb196612_', 'cb196632_'))
        self.assertEqual(pool_ubo_textures(m, abi.PUSH_BANK), 2)
        self.valid(m)
        bank = next(r['id'] for r in m.resources() if r['name'] == 'cp_c24')
        words = [tuple(m.consts[i][1][0] for i in x[4:]) for x in m.ins
                 if x[0] & 0xffff == OP_ACCESS_CHAIN and x[3] == bank]
        self.assertEqual(words, [(0, 19, 3), (0, 19, 3)])   # byte 316 in the second compute block

    def test_dynamic_ubo_reads_original_words(self):
        m = self.module(DYNAMIC_UBO)
        self.valid(m)
        self.assertEqual(pool_ubo_textures(m), 2)
        self.valid(m)
        resources = m.resources()
        banks = {r['id']: r['name'] for r in resources if r['desc'] == VK_UNIFORM_BUFFER}
        words = [(banks[x[3]], tuple(m.consts[i][1][0] for i in x[4:])) for x in m.ins
                 if x[0] & 0xffff == OP_ACCESS_CHAIN and x[3] in banks]
        self.assertEqual(words, [('cp_c4', (0, 19, 3)), ('cp_c4', (0, 19, 3)), ('cp_c2', (0, 86, 2))])
        self.assertEqual(sum(x[0] & 0xffff == OP_BITWISE_OR for x in m.ins), 1)
        self.assertEqual(sorted((r['desc'], r['count']) for r in resources if r['id'] not in banks),
                         [(VK_SAMPLER, 0), (VK_SAMPLED_IMAGE, 0)])
        # Run the production reflection and binding placement. A runtime array reports count zero
        # in SPIR-V, but the ABI describes its whole pool on set 1. The two UBOs stay on set 0.
        records = [classify('cs', r, {}, m) for r in resources]
        place('cs', records, m)
        kinds = {r['kind']: (r['set'],r['binding'],r['count']) for r in records}
        self.assertEqual(kinds[abi.KIND_TEX_POOL], (1, 0, 1 << 20))
        self.assertEqual(kinds[abi.KIND_SAMP_POOL], (1, 1, 1 << 12))
        self.assertTrue(all(r['set'] == 0 for r in records if r['id'] in banks))
        self.valid(m)
        result = m.data()
        self.assertEqual(pool_ubo_textures(m), 0)
        self.assertEqual(m.data(), result)

    def test_compute_handle_index_from_shared_memory(self):
        # Row 201, lane 3: word 807 (descriptor 403 before the old clamp).
        # The live workgroup load must reach both table reads, including the
        # handle ORed with an independent sampler word.
        source = (DYNAMIC_UBO.replace('%row = OpConstant %u 19', '%initial = OpConstant %u 201')
                  .replace('%main = OpFunction', '%ptr = OpTypePointer Workgroup %u\n'
                           '%shared = OpVariable %ptr Workgroup\n%main = OpFunction')
                  .replace('%label = OpLabel', '%label = OpLabel\nOpStore %shared %initial\n%row = OpLoad %u %shared'))
        m = self.module(source)
        self.valid(m)
        store, = (x for x in m.ins if x[0] & 0xffff == OP_STORE)
        row, = (x[2] for x in m.ins if x[0] & 0xffff == OP_LOAD and x[3] == store[1])
        self.assertEqual(m.consts[store[2]][1], [201])
        self.assertEqual(pool_ubo_textures(m), 2)
        self.valid(m)
        banks = {r['name']: r['id'] for r in m.resources() if r['desc'] == VK_UNIFORM_BUFFER}
        reads = [x for x in m.ins if x[0] & 0xffff == OP_ACCESS_CHAIN and x[3] == banks['cp_c4']]
        self.assertEqual([(x[5], m.consts[x[6]][1]) for x in reads], [(row, [3]), (row, [3])])
        # Trace the handle back through the bitcasts and loads, so using just
        # the sampler word or the clamped descriptor index cannot pass.
        defs = {x[2]: x for x in m.ins if x[0] & 0xffff in
                (OP_BITCAST, OP_LOAD, OP_ACCESS_CHAIN, OP_BITWISE_OR)}
        handle, = (x for x in defs.values() if x[0] & 0xffff == OP_BITWISE_OR)
        def source_bank(v):
            for op in (OP_BITCAST, OP_LOAD, OP_ACCESS_CHAIN):
                self.assertEqual(defs[v][0] & 0xffff, op)
                v = defs[v][3]
            return v
        self.assertEqual([source_bank(v) for v in handle[3:]], [banks['cp_c4'], banks['cp_c2']])
        indices = {x[2]: (x[0] & 0xffff, m.consts[x[4]][1][0]) for x in m.ins
                   if x[0] & 0xffff in (OP_BITWISE_AND, OP_SHR_LOGICAL) and x[3] == handle[2]}
        pools = {r['id']: r['desc'] for r in m.resources() if r['count'] == 0}
        self.assertEqual({pools[x[3]]: indices[x[4]] for x in m.ins
                          if x[0] & 0xffff == OP_ACCESS_CHAIN and x[4] in indices},
                         {VK_SAMPLED_IMAGE: (OP_BITWISE_AND, 0xfffff), VK_SAMPLER: (OP_SHR_LOGICAL, 20)})

    def test_ubo_pool_scope(self):
        storage = DYNAMIC_UBO.replace('0 1 Unknown', '0 2 Rgba32f').replace('%sampled = OpTypeSampledImage %image\n', '').replace('%sampled', '%image')
        for description, source in {
                'storage image': storage,
                'driver c2': DYNAMIC_UBO.replace('cb4_0', 'cb2_0').replace('cb196612_', 'cb196610_'),
                'scalar descriptors': DYNAMIC_UBO.replace('%n = OpConstant %u 32', '%n = OpConstant %u 1'),
                'buffer textures': DYNAMIC_UBO.replace('OpCapability Shader', 'OpCapability Shader\nOpCapability SampledBuffer')
                                               .replace('2D 0 1 0 1', 'Buffer 0 0 0 1'),
                'unknown index': DYNAMIC_UBO.replace('%elt = OpIAdd', '%elt = OpISub'),
                'other pointer uses': DYNAMIC_UBO.replace('OpReturn', '%r = OpCopyObject %pe %p\n%s = OpCopyObject %pe %q\nOpReturn'),
                'unrelated bindings': DYNAMIC_UBO.replace('cp_t2da_cb4_0', 'cp_something').replace('cp_t2da_cb196612_10568000', 'cp_other')
        }.items():
            with self.subTest(description):
                m = self.module(source)
                self.valid(m)
                original = m.data()
                self.assertEqual(pool_ubo_textures(m), 0)
                self.assertEqual(m.data(), original)

    def test_vertex_rewrites(self):
        m = self.module(VS)
        self.assertEqual(strip_unused_caps(m), ['Float64'])
        self.assertEqual(init_outputs(m, {1, 3}), [3])   # location 1 exists, 3 is added
        self.assertTrue(gl_depth(m, 0))
        text = self.valid(m)
        if text:
            self.assertIn('Fma', text)
            self.assertIn('SpecId 0', text)
            self.assertIn('Location 3', text)
            self.assertNotIn('Float64', text)

    def test_precise(self):
        text = VS.replace('OpMemoryModel', '%glsl = OpExtInstImport "GLSL.std.450"\nOpMemoryModel').replace('OpStore %p %x', '%y = OpExtInst %v4 %glsl FMax %x %x\nOpStore %p %y')
        m = self.module(text)
        self.assertEqual(precise_minmax(m), 1)
        out = self.valid(m)
        if out: self.assertIn('NMax', out)

    def test_fragment_variants(self):
        m = self.module(FS)
        self.assertEqual(int_outputs(m), {1})
        self.assertEqual(const_written_outputs(m), set())
        self.assertTrue(alpha_test(m, 1))
        text = self.valid(m)
        if text: self.assertIn('SpecId 1', text); self.assertIn('OpKill', text)
        u = Module(m.data()); self.assertEqual(retype_outputs(u, {0, 1}), [0, 1])
        text = self.valid(u)
        if text: self.assertNotIn('OpVariable %_ptr_Output_v4float', text)
        mx = Module(m.data()); self.assertEqual(retype_outputs(mx, {1}), [1])
        text = self.valid(mx)
        if text: self.assertIn('OpVariable %_ptr_Output_v4uint', text); self.assertIn('OpVariable %_ptr_Output_v4float', text)
        d = Module(m.data()); self.assertTrue(dual_source(d))
        text = self.valid(d)
        if text: self.assertIn('Index 1', text)
        self.assertEqual(const_written_outputs(self.module(FS.replace('OpStore %p %bits', 'OpStore %p %f1').replace('OpStore %p %back', ''))), {0, 1})

    def test_per_primitive_inputs(self):
        # a pixel shader of a mesh program: input 0 per primitive; its storage buffer (Uniform + BufferBlock in SPIR-V 1.3) becomes StorageBuffer + Block in 1.4
        m = self.module(MESH_FS)
        self.assertEqual(per_primitive_inputs(m, {0, 5}), [0])
        self.assertEqual(m.header[1], 0x10400)
        self.assertIn(CAP_MESH_SHADING, m.caps)
        self.assertEqual(m.exts, ['SPV_EXT_mesh_shader'])
        text = self.valid(m)
        if text:
            self.assertIn('PerPrimitiveEXT', text); self.assertIn('StorageBuffer', text); self.assertNotIn('BufferBlock', text)
        self.assertEqual(per_primitive_inputs(self.module(MESH_FS), {3}), [])   # no such input: unchanged

    def test_scale_identity(self):
        # the translator's TexelFetchScale (compute form) and TextureSizeUnscale (|scale|) called from main, and a look-alike that compares another support member
        m = self.module(SCALE_CS)
        self.assertEqual(scale_identity(m), 3)   # two fetch-scale calls and one unscale call; the look-alike's call stays
        text = self.valid(m)
        calls = [x for x in m.ins if x[0] & 0xffff == OP_FUNCTION_CALL]
        self.assertEqual(len(calls), 1)
        self.assertEqual(sum(1 for x in m.ins if x[0] & 0xffff == OP_FUNCTION), 2)   # main and the look-alike: the helpers without callers removed
        if text: self.assertEqual(text.count('OpCopyObject'), 3)
        self.assertEqual(scale_identity(m), 0)   # nothing left to replace
        self.assertEqual(scale_identity(self.module(SCALE_CS.replace('OpName %sup "support_buffer"', ''))), 0)   # no support buffer: untouched

    def test_viewport_mask_private(self):
        m = self.module(GS)
        self.assertTrue(private_viewport_mask(m))
        text = self.valid(m)
        self.assertNotIn(5255, m.caps)
        self.assertEqual(m.exts, [])
        if text: self.assertIn('Private', text); self.assertNotIn('ViewportMaskNV', text)


class PromoteLocals(unittest.TestCase):
    """promote_locals on one function: single-store locals, one fed by another, go; one stored twice, one loaded before its store stay"""
    def module(self):
        op = lambda code, *w: [(1 + len(w)) << 16 | code, *w]
        void, fnty, f32, ptr, one, two, fn, block = range(1, 9)
        a, b, twice, early, unused = range(20, 25); la, lb, lt, le, use = range(30, 35)
        ins = [op(17, 1), op(15, 5, fn, 0x6e69616d, 0), *[op(5, v, 0x78) for v in (a, twice)], op(19, void), op(33, fnty, void), op(22, f32, 32), op(32, ptr, 7, f32), op(43, f32, one, 1), op(43, f32, two, 2),
               op(54, void, fn, 0, fnty), op(248, block), *[op(59, ptr, v, 7) for v in (a, b, twice, early, unused)],
               op(61, f32, le, early), op(62, early, one), op(62, a, one), op(61, f32, la, a), op(62, b, la), op(61, f32, lb, b), op(62, twice, one), op(62, twice, two), op(61, f32, lt, twice),
               op(129, f32, use, lb, lt), op(253), op(56)]
        return Module(struct.pack('<5I', MAGIC, 0x10500, 0, 40, 0) + b''.join(struct.pack('<%dI' % len(x), *x) for x in ins))

    def test_which_locals_go(self):
        from unittest.mock import patch
        m = self.module()
        with patch.object(spv_locals, '_dominance', side_effect=AssertionError('all loads are local to their store block')):
            promote_locals(m)
        self.assertEqual(sorted(m.vars), [22, 23])
        self.assertEqual([x[3:] for x in m.ins if x[0] & 0xffff == 129], [[5, 32]])   # the constant, through both locals
        self.assertEqual([x[1] for x in m.ins if x[0] & 0xffff == 5], [22])   # the name of a local that went goes too
        before = m.data(); promote_locals(m); self.assertEqual(m.data(), before)

    def test_store_must_dominate_a_load_in_another_block(self):
        for bypass in (False, True):
            with self.subTest(bypass=bypass):
                m = self.module()
                op = lambda code, *w: [(1 + len(w)) << 16 | code, *w]
                at = m.first_function()
                m.ins[at:at] = [op(20, 9), op(41, 9, 10)]   # bool, true
                at = m.ins.index(op(OP_STORE, 20, 5))
                # Put only a's store in block 11. With a second path to 12, the load in 12 must stay.
                edge = [op(247, 12, 0), op(OP_BRANCH_CONDITIONAL, 10, 11, 12)] if bypass else [op(OP_BRANCH, 11)]
                m.ins[at:at + 1] = [*edge, op(OP_LABEL, 11), m.ins[at], op(OP_BRANCH, 12), op(OP_LABEL, 12)]
                m.index()
                promote_locals(m)
                self.assertEqual(sorted(m.vars), [20, 22, 23] if bypass else [22, 23])
                self.assertEqual([x[3:] for x in m.ins if x[0] & 0xffff == 129], [[30 if bypass else 5, 32]])

    def test_copy_is_its_own(self):
        m = self.module(); before = m.data(); c = m.copy()
        self.assertEqual(c.data(), before); self.assertEqual((c.vars, c.types, c.names), (m.vars, m.types, m.names))
        promote_locals(c); c.new_id(); self.assertEqual(m.data(), before)


class Dominance(unittest.TestCase):
    def test_same_as_set_fixed_point(self):
        """promote_locals' dominance test (linear memory) answers as the set fixed point it replaced, on random graphs with unreachable cycles, self loops and
        branches back to the entry"""
        import random
        def sets(blks, preds):
            dom = {b: set(blks) for b in blks}; dom[blks[0]] = {blks[0]}
            chg = True
            while chg:
                chg = False
                for b in blks[1:]:
                    d = ({b} | set.intersection(*(dom[p] for p in preds[b]))) if preds[b] else {b}
                    if d != dom[b]: dom[b] = d; chg = True
            return dom
        rnd = random.Random(1)
        for _ in range(3000):
            n = rnd.randint(1, 10); blks = rnd.sample(range(100, 200), n)
            preds = {b: set() for b in blks}
            for _ in range(rnd.randint(0, 3 * n)): preds[rnd.choice(blks)].add(rnd.choice(blks))
            d, f = sets(blks, preds), _dominance(blks, preds)
            for a in blks:
                for b in blks: self.assertEqual(a in d[b], f(a, b), (blks, preds, a, b))


if __name__ == '__main__':
    unittest.main()
