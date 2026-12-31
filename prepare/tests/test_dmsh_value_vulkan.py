"""Exercise the Vulkan rewrites and the same value readers without a guest compiler."""
from pathlib import Path
import shutil
import subprocess
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Fragment, MASK, bits, fixture, fp, output, run
from test_dmsh_ampere_convert import decode, encode, to_integer
from test_dmsh_value_float import FRACTIONS, NARROW, half
from test_dmsh_value_flow import traces
from test_dmsh_value_integer import PAIRS, SHIFTS
from test_dmsh_maxwell_rules import signed
from test_dmsh_value_pixel import Image, check_wide
from test_dmsh_value_stages import Stage, check_addresses
from test_dmsh_value_lanes import pixels, warp
from test_vk_image_ops import ASM, TXQ
from test_vk_spv_module import assemble

from spv_caps import precise_minmax, wide_image_atomics
from spv_images import lower_image_offsets, txq_extra_components
from spv_io import gl_depth, retype_outputs
from spv_lds import shuffle_lds
from spv_locals import promote_locals
from spv_module import Module, SC_FUNCTION
available = unittest.skipUnless(shutil.which('spirv-as') and fixture.VAL and fixture.DIS, 'requires SPIR-V Tools')


def validated(m, target='vulkan1.3'):
    data = m.data()
    check = subprocess.run([fixture.VAL, '--target-env', target, '-'], input=data, capture_output=True)
    if check.returncode:
        raise AssertionError((check.stdout + check.stderr).decode())
    return run.spirv.Module(subprocess.check_output([fixture.DIS, '--raw-id', '-'], input=data).decode())


def fragment(body, capabilities='', extra='', local=''):
    return Module(assemble(f'''
OpCapability Shader
{capabilities}
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %in %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %in Location 0
OpDecorate %out Location 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%float = OpTypeFloat 32
%v4 = OpTypeVector %float 4
%uint = OpTypeInt 32 0
%inptr = OpTypePointer Input %v4
%outptr = OpTypePointer Output %v4
%in = OpVariable %inptr Input
%out = OpVariable %outptr Output
%zero = OpConstant %float 0
%one = OpConstant %float 1
{extra}
%main = OpFunction %void None %fn
%block = OpLabel
{local}
%row = OpLoad %v4 %in
%a = OpCompositeExtract %float %row 0
%b = OpCompositeExtract %float %row 1
{body}
OpStore %out %result
OpReturn
OpFunctionEnd
'''))


class Sample(Image):
    """Expose the offset-adjusted sample coordinates as the two pairs of colour components."""
    def exec(self, op, a):
        if op == 'OpImageQueryLod':
            return bits(0.25), bits(0.25)
        if op == 'OpImageSampleImplicitLod':
            _, (x, y), _, operands = run.texture_call(self, op, a)
            assert operands == {'Bias': [bits(0.5)]}
            return x, y, 0, 0
        if op == 'OpImageSampleExplicitLod':
            _, (x, y, layer), _, operands = run.texture_call(self, op, a)
            assert layer == bits(2) and operands == {'Lod': [bits(2)]}
            return 0, 0, x, y
        if op == 'OpImageSampleDrefImplicitLod':
            _, uv, ref, operands = run.texture_call(self, op, a)
            assert ref == bits(0.5) and not operands
            self.comparison = uv
            return bits(1)
        if op == 'OpExtInst' and a[2] == 'Round':
            return bits(round(fp(self.v(a[3]))))
        if op == 'OpVectorTimesScalar':
            return tuple(bits(fp(x) * fp(self.v(a[2]))) for x in self.v(a[1]))
        if op == 'OpCompositeConstruct' and len(a) == 3 and isinstance(self.v(a[1]), tuple):
            return (*self.v(a[1]), self.v(a[2]))
        return super().exec(op, a)


@available
class Vulkan(unittest.TestCase):
    def test_word_outputs(self):
        # The sum is saved to a local and read across a conditional. Check
        # both sides of the saturated add and all bits of the colour output
        # after promotion and after retyping for an integer attachment.
        m = fragment('''
%x = OpBitcast %uint %a
%y = OpBitcast %uint %b
%sum = OpIAdd %uint %x %y
OpStore %saved %sum
%wrap = OpULessThan %bool %sum %x
%carry = OpSelect %uint %wrap %u1 %u0
%xa = OpBitwiseXor %uint %x %sum
%ya = OpBitwiseXor %uint %y %sum
%changed = OpBitwiseAnd %uint %xa %ya
%overflow = OpUGreaterThanEqual %bool %changed %sign
OpSelectionMerge %merge None
OpBranchConditional %overflow %clip %keep
%clip = OpLabel
%neg = OpUGreaterThanEqual %bool %x %sign
%end = OpSelect %uint %neg %sign %positive
OpBranch %merge
%keep = OpLabel
%raw = OpLoad %uint %saved
OpBranch %merge
%merge = OpLabel
%sat = OpPhi %uint %end %clip %raw %keep
%low = OpLoad %uint %saved
%msb = OpBitFieldSExtract %uint %low %last %u1
%words = OpCompositeConstruct %v4u %low %carry %sat %msb
%result = OpBitcast %v4 %words''',
                     extra='''%bool = OpTypeBool
%ptr = OpTypePointer Function %uint
%v4u = OpTypeVector %uint 4
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%last = OpConstant %uint 31
%positive = OpConstant %uint 2147483647
%sign = OpConstant %uint 2147483648''', local='%saved = OpVariable %ptr Function')
        original = validated(m)
        self.assertTrue(any(storage == SC_FUNCTION for _, storage in m.vars.values()))
        promote_locals(m)
        self.assertFalse(any(storage == SC_FUNCTION for _, storage in m.vars.values()))
        promoted = validated(m)
        self.assertEqual(retype_outputs(m, {0}), [0])
        high = 1 << 31
        for stage, mod in enumerate((original, promoted, validated(m))):
            for a, b, _, _ in PAIRS:
                with self.subTest(stage=stage, a=hex(a), b=hex(b)):
                    result = Fragment(mod, {0: (a, b, 0, 0)}).result()
                    carry, low = divmod(a + b, 1 << 32)
                    sat = min(high - 1, max(-high, signed(a) + signed(b)))
                    self.assertEqual(result, (low, carry, sat & MASK, MASK if low >= high else 0))

    def test_fields_and_shifts(self):
        # Never feed an oversized shift or a field ending past bit 31
        # to SPIR-V. Check the edge decisions and the value at each edge.
        m = fragment('''
%word = OpBitcast %uint %a
%count = OpBitcast %uint %b
%c = OpCompositeExtract %float %row 2
%offset = OpBitcast %uint %c
%limit = OpISub %uint %width %offset
%n = OpExtInst %uint %glsl UMin %limit %count
OpStore %tmp %n
%length = OpLoad %uint %tmp
%low = OpBitFieldUExtract %uint %word %offset %length
%sign = OpBitFieldSExtract %uint %word %offset %length
%field = OpBitFieldInsert %uint %base %word %offset %length
%amount = OpBitwiseAnd %uint %count %last
%step = OpShiftLeftLogical %uint %word %amount
%outside = OpUGreaterThan %bool %count %last
%shift = OpSelect %uint %outside %u0 %step
%tuple = OpCompositeConstruct %v4u %low %sign %field %shift
%result = OpBitcast %v4 %tuple''', extra='''
%bool = OpTypeBool
%ptr = OpTypePointer Function %uint
%v4u = OpTypeVector %uint 4
%u0 = OpConstant %uint 0
%last = OpConstant %uint 31
%width = OpConstant %uint 32
%base = OpConstant %uint 1520786085''', local='%tmp = OpVariable %ptr Function')
        original = validated(m)
        promote_locals(m)
        self.assertFalse(any(sc == SC_FUNCTION for _, sc in m.vars.values()))
        self.assertEqual(retype_outputs(m, {0}), [0])
        for stage, mod in enumerate((original, validated(m))):
            for x, count, _, _ in SHIFTS:
                for pos in (0, 1, 7, 16, 30, 31):
                    with self.subTest(stage=stage, x=hex(x), count=count, pos=pos):
                        n = min(count, 32 - pos)
                        field = (x >> pos) % (1 << n)
                        mask = ((1 << n) - 1) << pos
                        combined = (0x5aa55aa5 & ~mask) | ((x << pos) & mask)
                        shifted = (x << min(count, 32)) & MASK
                        want = field, signed(field, n) & MASK if n else 0, combined, shifted
                        self.assertEqual(Fragment(mod, {0: (x, count, pos, 0)}).result(), want)

    def test_nested_calls(self):
        # The same base-seven trace as the guest programs. The inner loop
        # breaks before or after digit 2. An independent bit breaks the
        # outer loop. The return from the shared leaf is used by two callers.
        m = fragment('''
%n = OpBitcast %uint %a
%mask = OpBitcast %uint %b
%innerBit = OpBitwiseAnd %uint %mask %u2
%outerBit = OpBitwiseAnd %uint %mask %u4
%early = OpINotEqual %bool %innerBit %u0
%last = OpINotEqual %bool %outerBit %u0
OpBranch %outer
%outer = OpLabel
%i = OpPhi %uint %u0 %block %inc %next
%s = OpPhi %uint %u0 %block %mark3 %next
OpLoopMerge %done %next None
OpBranch %body
%body = OpLabel
%a1 = OpIMul %uint %s %u7
%mark1 = OpIAdd %uint %a1 %u1
%returned = OpFunctionCall %uint %first %mark1
OpBranch %inner
%inner = OpLabel
%partial = OpPhi %uint %returned %body %mark2 %again
%quit = OpPhi %bool %early %body %yes %again
OpLoopMerge %leave %again None
OpBranchConditional %quit %leave %again
%again = OpLabel
%a2 = OpIMul %uint %partial %u7
%mark2 = OpIAdd %uint %a2 %u2
OpBranch %inner
%leave = OpLabel
%a3 = OpIMul %uint %partial %u7
%mark3 = OpIAdd %uint %a3 %u3
%inc = OpIAdd %uint %i %u1
%limit = OpIEqual %bool %n %inc
%stop = OpLogicalOr %bool %last %limit
OpBranchConditional %stop %done %next
%next = OpLabel
OpBranch %outer
%done = OpLabel
%a4 = OpIMul %uint %mark3 %u7
%mark4 = OpIAdd %uint %a4 %u4
%final = OpFunctionCall %uint %leaf %mark4
%trace = OpBitcast %float %final
%iterations = OpBitcast %float %inc
%result = OpCompositeConstruct %v4 %trace %iterations %a %b''',
                     extra='''%bool = OpTypeBool
%yes = OpConstantTrue %bool
%unary = OpTypeFunction %uint %uint
%slot = OpTypePointer Function %uint
''' + ''.join(f'%u{i} = OpConstant %uint {i}\n' for i in range(8)) + '''
%leaf = OpFunction %uint None %unary
%x = OpFunctionParameter %uint
%leafEntry = OpLabel
%ax = OpIMul %uint %x %u7
%leafReturn = OpIAdd %uint %ax %u1
OpReturnValue %leafReturn
OpFunctionEnd
%first = OpFunction %uint None %unary
%y = OpFunctionParameter %uint
%firstEntry = OpLabel
%local = OpVariable %slot Function
%a5 = OpIMul %uint %y %u7
%mark5 = OpIAdd %uint %a5 %u5
OpStore %local %mark5
%arg = OpLoad %uint %local
%r = OpFunctionCall %uint %leaf %arg
%a6 = OpIMul %uint %r %u7
%mark6 = OpIAdd %uint %a6 %u6
OpReturnValue %mark6
OpFunctionEnd''')
        original = validated(m)
        promote_locals(m)
        self.assertFalse(any(storage == SC_FUNCTION for _, storage in m.vars.values()))
        for stage, mod in enumerate((original, validated(m))):
            for count, flags, path in traces():
                with self.subTest(stage=stage, count=count, flags=flags, path=path):
                    values = Fragment(mod, {0: (count, flags, 0, 0)}).result()
                    self.assertEqual(values, (int(path, 7) & MASK, 1 if flags & 4 else count, count, flags))

    def test_rounding(self):
        # All four rounding modes on the same negative and positive ties,
        # with a signed result retyped for an unsigned attachment.
        m = fragment('''
%rn = OpExtInst %float %glsl RoundEven %a
%rm = OpExtInst %float %glsl Floor %a
%rp = OpExtInst %float %glsl Ceil %a
%rz = OpExtInst %float %glsl Trunc %a
%rounded = OpCompositeConstruct %v4 %rn %rm %rp %rz
%ints = OpConvertFToS %v4i %rounded
%result = OpBitcast %v4 %ints''', extra='''%int = OpTypeInt 32 1
%v4i = OpTypeVector %int 4''')
        original = validated(m)
        self.assertEqual(retype_outputs(m, {0}), [0])
        for stage, mod in enumerate((original, validated(m))):
            for _, raw, _, _ in FRACTIONS:
                with self.subTest(stage=stage, raw=hex(raw)):
                    number, _ = decode(raw, 2)
                    want = tuple(to_integer(number, mode) & MASK for mode in range(4))
                    self.assertEqual(Fragment(mod, {0: (raw, 0, 0, 0)}).result(), want)

    def test_half_pairs(self):
        # The high half uses the opposite sign. Probe both the converted
        # word and the two expanded values, including signed zero.
        m = fragment('''
%ab = OpCompositeConstruct %v2 %a %b
%p = OpExtInst %uint %glsl PackHalf2x16 %ab
OpStore %slot %p
%word = OpLoad %uint %slot
%back = OpExtInst %v2 %glsl UnpackHalf2x16 %word
%low = OpCompositeExtract %float %back 0
%high = OpCompositeExtract %float %back 1
%raw = OpBitcast %float %word
%result = OpCompositeConstruct %v4 %low %high %raw %one''',
                     extra='''%v2 = OpTypeVector %float 2
%ptr = OpTypePointer Function %uint''', local='%slot = OpVariable %ptr Function')
        original = validated(m)
        promote_locals(m)
        self.assertFalse(any(storage == SC_FUNCTION for _, storage in m.vars.values()))
        for stage, mod in enumerate((original, validated(m))):
            for _, raw, _, _ in NARROW:
                b = raw ^ (1 << 31)
                with self.subTest(stage=stage, raw=hex(raw)):
                    lo, hi = half(raw, 0), half(b, 0)
                    full = [encode(*decode(v, 1), 2, 0) for v in (lo, hi)]
                    want = (*full, lo | hi << 16, bits(1))
                    self.assertEqual(Fragment(mod, {0: (raw, b, 0, 0)}).result(), want)

    def test_indexed_attributes(self):
        # Inputs and outputs use different byte addresses from the uniform
        # block. Promotion must keep both the array and component indices.
        m = Module(assemble('''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Vertex %main "main" %attrs %out %params
OpName %params "vp_c3"
OpDecorate %attrs Location 0
OpDecorate %out Location 0
OpDecorate %params Binding 3
OpDecorate %params DescriptorSet 0
OpDecorate %block Block
OpMemberDecorate %block 0 Offset 0
OpDecorate %rows ArrayStride 16
%void = OpTypeVoid
%fn = OpTypeFunction %void
%u = OpTypeInt 32 0
%f = OpTypeFloat 32
%vec = OpTypeVector %f 4
%v4u = OpTypeVector %u 4
%zero = OpConstant %u 0
%one = OpConstant %u 1
%two = OpConstant %u 2
%three = OpConstant %u 3
%four = OpConstant %u 4
%count = OpConstant %u 16
%rows = OpTypeArray %v4u %one
%block = OpTypeStruct %rows
%array = OpTypeArray %vec %count
%cb = OpTypePointer Uniform %block
%addr = OpTypePointer Uniform %u
%input = OpTypePointer Input %array
%output = OpTypePointer Output %array
%from = OpTypePointer Input %f
%to = OpTypePointer Output %f
%local = OpTypePointer Function %f
%attrs = OpVariable %input Input
%out = OpVariable %output Output
%params = OpVariable %cb Uniform
%main = OpFunction %void None %fn
%entry = OpLabel
%saved = OpVariable %local Function
%s = OpAccessChain %addr %params %zero %zero %zero
%d = OpAccessChain %addr %params %zero %zero %one
%src = OpLoad %u %s
%dst = OpLoad %u %d
%r = OpShiftRightLogical %u %src %four
%a = OpShiftRightLogical %u %src %two
%c = OpBitwiseAnd %u %a %three
%read = OpAccessChain %from %attrs %r %c
%value = OpLoad %f %read
OpStore %saved %value
%i = OpShiftRightLogical %u %dst %four
%b = OpShiftRightLogical %u %dst %two
%j = OpBitwiseAnd %u %b %three
%write = OpAccessChain %to %out %i %j
%result = OpLoad %f %saved
OpStore %write %result
OpReturn
OpFunctionEnd'''))
        check_addresses(self, validated(m), 'original')
        self.assertTrue(any(storage == SC_FUNCTION for _, storage in m.vars.values()))
        promote_locals(m)
        self.assertFalse(any(storage == SC_FUNCTION for _, storage in m.vars.values()))
        check_addresses(self, validated(m), 'promoted')

    def test_min_max_clamp(self):
        # GLSL.std.450 NMin, NMax and NClamp (spv_caps.precise_minmax).
        m = fragment('''
%lo = OpExtInst %float %glsl FMin %a %b
%hi = OpExtInst %float %glsl FMax %a %b
%ca = OpExtInst %float %glsl FClamp %a %zero %one
%cb = OpExtInst %float %glsl FClamp %b %zero %one
%result = OpCompositeConstruct %v4 %lo %hi %ca %cb''')
        self.assertEqual(precise_minmax(m), 4)
        mod = validated(m)
        nan = 0xffc12345
        for a, b, values in [(nan, bits(-2), (-2, -2, 0, 0)), (bits(2), nan, (2, 2, 1, 0)),
                             (bits(0.75), bits(-1), (-1, 0.75, 0.75, 0)),
                             (bits(0.5), 0x7f800000, (0.5, float('inf'), 0.5, 1))]:
            with self.subTest(a=hex(a), b=hex(b)):
                got = Fragment(mod, {0: (a, b, 0, 0)}).result()
                self.assertEqual(got, tuple(map(bits, values)))

    def test_quad_inputs(self):
        # A derivative of the square will detect using the original input
        # in place of the value reaching the derivative.
        m = fragment('''
%square = OpFMul %float %a %a
%dx = OpDPdxFine %float %square
%dy = OpDPdyFine %float %square
%swap = OpGroupNonUniformQuadSwap %float %scope %a %diagonal
%read = OpGroupNonUniformQuadBroadcast %float %scope %square %lane
%result = OpCompositeConstruct %v4 %dx %dy %swap %read''',
                     capabilities='''OpCapability DerivativeControl
OpCapability GroupNonUniform
OpCapability GroupNonUniformQuad''',
                     extra='''%scope = OpConstant %uint 3
%diagonal = OpConstant %uint 2
%lane = OpConstant %uint 1''')
        got = pixels(validated(m), (1, 3, 4, -2), 4)
        want = [(8, 15, -2, 9), (8, -5, 4, 9), (-12, 15, 3, 9), (-12, -5, 1, 9)]
        self.assertEqual(got, [tuple(map(bits, v)) for v in want])

    def test_shared_exchange(self):
        # Use different payloads in both 32-lane segments and chain two
        # exchanges so reusing an earlier scratch row is observable.
        m = Module(assemble('''
OpCapability Shader
OpCapability GroupNonUniform
OpCapability GroupNonUniformShuffle
OpCapability GroupNonUniformBallot
OpCapability GroupNonUniformVote
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %lane %results
OpExecutionMode %main LocalSize 64 1 1
OpName %results "results"
OpDecorate %lane BuiltIn SubgroupLocalInvocationId
%void = OpTypeVoid
%fn = OpTypeFunction %void
%u = OpTypeInt 32 0
%in = OpTypePointer Input %u
%lane = OpVariable %in Input
%scope = OpConstant %u 3
%mask = OpConstant %u 31
%factor = OpConstant %u 11
%width = OpConstant %u 64
%count = OpConstant %u 256
%bool = OpTypeBool
%v4 = OpTypeVector %u 4
%limit = OpConstant %u 33
%array = OpTypeArray %u %count
%ptr = OpTypePointer Workgroup %array
%word = OpTypePointer Workgroup %u
%results = OpVariable %ptr Workgroup
%main = OpFunction %void None %fn
%block = OpLabel
%i = OpLoad %u %lane
%value = OpIMul %u %i %factor
%opposite = OpBitwiseXor %u %i %mask
%a = OpGroupNonUniformShuffle %u %scope %value %opposite
%other = OpBitwiseXor %u %i %scope
%b = OpGroupNonUniformShuffle %u %scope %a %other
%p = OpAccessChain %word %results %i
%j = OpIAdd %u %i %width
%q = OpAccessChain %word %results %j
OpStore %p %a
OpStore %q %b
%first = OpULessThan %bool %a %limit
%ballot = OpGroupNonUniformBallot %v4 %scope %first
%low = OpCompositeExtract %u %ballot 0
%high = OpCompositeExtract %u %ballot 1
%all = OpGroupNonUniformAll %bool %scope %first
%any = OpGroupNonUniformAny %bool %scope %first
%left = OpSelect %u %all %mask %low
%right = OpSelect %u %any %high %mask
%k = OpIAdd %u %j %width
%l = OpIAdd %u %k %width
%r = OpAccessChain %word %results %k
%s = OpAccessChain %word %results %l
OpStore %r %left
OpStore %s %right
OpReturn
OpFunctionEnd'''))
        original = validated(m)
        self.assertTrue(shuffle_lds(m, 4096))
        for mod in (original, validated(m)):
            data = warp(mod, result='results')
            self.assertEqual([data[i] for i in range(64)], [11 * (i ^ 31) for i in range(64)])
            self.assertEqual([data[64+i] for i in range(64)], [11 * (i ^ 28) for i in range(64)])

            # Values 0, 11 and 22 came from the last three lanes of
            # the lower half. Some lanes matched, but not all of them.
            self.assertEqual([data[i] for i in range(128, 192)], [0xe0000000] * 64)
            self.assertEqual([data[i] for i in range(192, 256)], [0] * 64)

    def test_depth_at_emit(self):
        # The clip interval [-w,w] maps to [0,w]. Each emitted vertex
        # supplies a new position and an unmodified copy as a user attribute.
        emit = '''
%p{n} = OpAccessChain %input %triangle %i{n}
%v{n} = OpLoad %v4 %p{n}
OpStore %position %v{n}
OpStore %copy %v{n}
OpEmitVertex'''
        m = Module(assemble('''
OpCapability Shader
OpCapability Geometry
OpMemoryModel Logical GLSL450
OpEntryPoint Geometry %main "main" %triangle %position %copy
OpExecutionMode %main Triangles
OpExecutionMode %main OutputTriangleStrip
OpExecutionMode %main OutputVertices 3
OpDecorate %position BuiltIn Position
OpDecorate %triangle Location 1
OpDecorate %copy Location 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%float = OpTypeFloat 32
%u = OpTypeInt 32 0
%v4 = OpTypeVector %float 4
%i0 = OpConstant %u 0
%i1 = OpConstant %u 1
%i2 = OpConstant %u 2
%three = OpConstant %u 3
%arr = OpTypeArray %v4 %three
%array = OpTypePointer Input %arr
%input = OpTypePointer Input %v4
%output = OpTypePointer Output %v4
%triangle = OpVariable %array Input
%copy = OpVariable %output Output
%position = OpVariable %output Output
%main = OpFunction %void None %fn
%block = OpLabel''' + ''.join(emit.format(n=i) for i in (2, 0, 1)) + '''
OpEndPrimitive
OpReturn
OpFunctionEnd'''))
        self.assertTrue(gl_depth(m, 17))
        mod = validated(m)
        switch, = (var for var, dec in mod.deco.items() if ['SpecId', '17'] in dec)
        rows = [tuple(map(bits, v)) for v in ((1, 0, -4, 4), (0, 1, 1, 3), (-1, -1, 2, 2))]
        order = [rows[i] for i in (2, 0, 1)]
        for adjust in (False, True):
            mod.cval[switch] = adjust
            lane = Stage(mod, inputs={1: rows})
            self.assertEqual(list(lane.run()), [])
            self.assertEqual(lane.events, [*order, 'cut'])
            remapped = [(x, y, bits(new_z), w) for (x, y, _, w), new_z in zip(order, (2, 0, 2))]
            self.assertEqual(lane.positions, remapped if adjust else order)

    def test_wide_reduction(self):
        # This pair is a marker. Only the folded, single atomic can execute.
        for name in ('UMin', 'UMax'):
            m = Module(assemble(f'''OpCapability Shader
OpCapability StorageImageExtendedFormats
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %image
OpExecutionMode %main LocalSize 1 1 1
OpDecorate %image Binding 0
OpDecorate %image DescriptorSet 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%u = OpTypeInt 32 0
%vec = OpTypeVector %u 2
%zero = OpConstant %u 0
%one = OpConstant %u 1
%ten = OpConstant %u 10
%hi = OpConstant %u 2147483648
%xy = OpConstantComposite %vec %ten %one
%type = OpTypeImage %u 2D 0 0 0 2 Rg32ui
%ptr = OpTypePointer UniformConstant %type
%texel = OpTypePointer Image %u
%image = OpVariable %ptr UniformConstant
%main = OpFunction %void None %fn
%entry = OpLabel
%word = OpImageTexelPointer %texel %image %xy %zero
%a = OpAtomic{name} %u %word %one %zero %one
%b = OpAtomic{name} %u %word %one %zero %hi
OpReturn
OpFunctionEnd'''))
            self.assertEqual(wide_image_atomics(m), 1)
            check_wide(self, validated(m), name == 'UMax', 0x8000000000000001, (10, 1))

    def test_gather(self):
        # Both forms of OpImageGather survive lowering. Read the red,
        # green, blue and alpha samples from the same labelled texture.
        prefix = ASM.split('%a = OpImageSampleImplicitLod')[0]
        counts = '''
%four = OpConstant %int 4
%array = OpTypeArray %v2i %four
%p1 = OpConstant %int 1
%p2 = OpConstant %int 2
%p3 = OpConstant %int 3
%n1 = OpConstant %int -1
%n2 = OpConstant %int -2
%n3 = OpConstant %int -3
%n4 = OpConstant %int -4
%o0 = OpConstantComposite %v2i %p1 %p2
%o1 = OpConstantComposite %v2i %p3 %four
%o2 = OpConstantComposite %v2i %n1 %n2
%o3 = OpConstantComposite %v2i %n3 %n4
%offsets = OpConstantComposite %array %o0 %o1 %o2 %o3
'''
        for channel, operand, taps in [(0, '', (1623, 1624, 1524, 1523)),
                                       (1, 'Offset %off', (1228, 1229, 1129, 1128)),
                                       (2, 'ConstOffset %o0', (1824, 1825, 1725, 1724)),
                                       (3, 'ConstOffsets %offsets', (1724, 1926, 1322, 1120))]:
            with self.subTest(channel=channel):
                constants = counts + f'%color = OpConstant %int {channel}\n'
                code = prefix.replace('%main = OpFunction', constants + '%main = OpFunction') + f'''
%r = OpImageGather %v4f %s %c %color {operand}
OpStore %out %r
OpReturn
OpFunctionEnd'''
                m = Module(assemble(code))
                lower_image_offsets(m)
                image = Image(validated(m), {0: (bits(0.375), bits(0.5)), 1: (5, (-4) & MASK)})
                self.assertEqual(image.result(), tuple(bits(10000 * channel + t) for t in taps))

    def test_dimensions(self):
        m = Module(assemble(TXQ))
        self.assertEqual(txq_extra_components(m), 1)
        self.assertEqual(Image(validated(m), {}).result(3), (64, 32, 1))

    def test_queried_descriptors(self):
        # Four independent resource queries in a single fragment. Swapping
        # the two LODs or treating the buffer as a 1D image changes the result.
        m = Module(assemble('''OpCapability Shader
OpCapability ImageQuery
OpCapability Sampled1D
OpCapability SampledBuffer
OpCapability ImageMSArray
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %buf %line %cube %ms %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %buf DescriptorSet 0
OpDecorate %buf Binding 0
OpDecorate %line DescriptorSet 0
OpDecorate %line Binding 1
OpDecorate %cube DescriptorSet 0
OpDecorate %cube Binding 2
OpDecorate %ms DescriptorSet 0
OpDecorate %ms Binding 3
OpDecorate %out Location 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%int = OpTypeInt 32 1
%v2 = OpTypeVector %int 2
%v4 = OpTypeVector %int 4
%float = OpTypeFloat 32
%rgba = OpTypeVector %float 4
%color = OpTypePointer Output %rgba
%out = OpVariable %color Output
%b = OpTypeImage %float Buffer 0 0 0 1 Unknown
%l = OpTypeImage %float 1D 0 0 0 1 Unknown
%c = OpTypeImage %float Cube 0 0 0 1 Unknown
%m = OpTypeImage %float 2D 0 1 1 1 Unknown
%pb = OpTypePointer UniformConstant %b
%pl = OpTypePointer UniformConstant %l
%pc = OpTypePointer UniformConstant %c
%pm = OpTypePointer UniformConstant %m
%buf = OpVariable %pb UniformConstant
%line = OpVariable %pl UniformConstant
%cube = OpVariable %pc UniformConstant
%ms = OpVariable %pm UniformConstant
%two = OpConstant %int 2
%five = OpConstant %int 5
%main = OpFunction %void None %fn
%entry = OpLabel
%t0 = OpLoad %b %buf
%t1 = OpLoad %l %line
%t2 = OpLoad %c %cube
%t3 = OpLoad %m %ms
%length = OpImageQuerySize %int %t0
%width = OpImageQuerySizeLod %int %t1 %two
%size = OpImageQuerySizeLod %v2 %t2 %five
%height = OpCompositeExtract %int %size 1
%samples = OpImageQuerySamples %int %t3
%data = OpCompositeConstruct %v4 %length %width %height %samples
%raw = OpBitcast %rgba %data
OpStore %out %raw
OpReturn
OpFunctionEnd'''))
        original = validated(m)
        self.assertEqual(retype_outputs(m, {0}), [0])
        for stage, mod in enumerate((original, validated(m))):
            for samples in (2, 4, 8):
                with self.subTest(stage=stage, samples=samples):
                    image = Image(mod, {})
                    image.samples = samples
                    self.assertEqual(image.result(), (257, 16, 2, samples))

    def test_offset_per_level(self):
        # VUID-RuntimeSpirv-Offset-10213. A shift by two texels at levels
        # 0, 1 and 2 covers three different distances in normalised units.
        m = Module(assemble(ASM))
        self.assertTrue(lower_image_offsets(m))
        mod = validated(m)
        for dx, dy in [(2, -1), (-3, 2), (0, 0)]:
            with self.subTest(offset=(dx, dy)):
                pixel = Sample(mod, {0: (bits(0.5), bits(0.5)), 1: (dx & MASK, dy & MASK)})
                expected = (0.5 + dx/32, 0.5 + dy/16, 0.5 + dx/16, 0.5 + dy/8)
                self.assertEqual(pixel.result(), tuple(map(bits, expected)))
                self.assertEqual(pixel.comparison, [bits(0.5 + dx/64), bits(0.5 + dy/32)])

    def test_tessellation(self):
        # Four control points, two barriers. After the first barrier, each
        # invocation reads the opposite output. After the second it reads
        # its neighbour's result. Link the actual last outputs to evaluation.
        common = '''
%void = OpTypeVoid
%fn = OpTypeFunction %void
%float = OpTypeFloat 32
%v4 = OpTypeVector %float 4
%int = OpTypeInt 32 1
%i0 = OpConstant %int 0
%i1 = OpConstant %int 1
%i2 = OpConstant %int 2
%i3 = OpConstant %int 3
%i4 = OpConstant %int 4
%array = OpTypeArray %v4 %i4
%input = OpTypePointer Input %array
%in = OpTypePointer Input %v4
'''
        control = Module(assemble('''OpCapability Tessellation
OpMemoryModel Logical GLSL450
OpEntryPoint TessellationControl %main "main" %points %id %a %b %c
OpExecutionMode %main OutputVertices 4
OpDecorate %id BuiltIn InvocationId
OpDecorate %points Location 3
OpDecorate %a Location 0
OpDecorate %b Location 1
OpDecorate %c Location 2
''' + common + '''
%output = OpTypePointer Output %array
%out = OpTypePointer Output %v4
%local = OpTypePointer Function %int
%index = OpTypePointer Input %int
%id = OpVariable %index Input
%points = OpVariable %input Input
%a = OpVariable %output Output
%b = OpVariable %output Output
%c = OpVariable %output Output
%main = OpFunction %void None %fn
%block = OpLabel
%saved = OpVariable %local Function
%i = OpLoad %int %id
%back = OpISub %int %i3 %i
OpStore %saved %back
%src = OpAccessChain %in %points %i
%v = OpLoad %v4 %src
%p = OpAccessChain %out %a %i
OpStore %p %v
OpControlBarrier %i2 %i4 %i0
%j = OpLoad %int %saved
%opposite = OpAccessChain %out %a %j
%x = OpLoad %v4 %opposite
%q = OpAccessChain %out %b %i
OpStore %q %x
OpControlBarrier %i2 %i4 %i0
%k = OpBitwiseXor %int %i %i1
%other = OpAccessChain %out %b %k
%y = OpLoad %v4 %other
%r = OpAccessChain %out %c %i
OpStore %r %y
OpReturn
OpFunctionEnd'''))
        rows = [tuple(map(bits, point)) for point in ((0, 0, -4, 4), (8, 0, 4, 4), (0, 8, -2, 4), (8, 8, 2, 4))]
        for promoted in (False, True):
            if promoted:
                promote_locals(control)
                self.assertFalse(any(sc == SC_FUNCTION for _, sc in control.vars.values()))
            mod = validated(control)
            shared = run.Env(mod, {})
            invocations = []
            for i in (2, 0, 3, 1):
                lane = Stage(mod, i, inputs={3: rows})
                lane.env.out = shared.out
                invocations.append(lane.run())
            for phase, indices in enumerate(((0, 1, 2, 3), (3, 2, 1, 0), (2, 3, 0, 1))):
                with self.subTest(promoted=promoted, phase=phase):
                    for gen in invocations:
                        event = next(gen, None)
                        self.assertEqual(event[0] if event else None, 'barrier' if phase < 2 else None)
                    patch = [tuple(output(shared, phase, (i,))[c] for c in range(4)) for i in range(4)]
                    self.assertEqual(patch, [rows[i] for i in indices])

        # Bilinear interpolation on a quad. x and y come from TessCoord.
        load = ''.join(f'%p{i} = OpAccessChain %in %points %i{i}\n%v{i}in = OpLoad %v4 %p{i}\n' for i in range(4))
        mix = '''
%left{d} = OpVectorTimesScalar %v4 %{a} %{inv}
%right{d} = OpVectorTimesScalar %v4 %{b} %{coord}
%{d} = OpFAdd %v4 %left{d} %right{d}
'''
        evaluation = Module(assemble('''OpCapability Tessellation
OpMemoryModel Logical GLSL450
OpEntryPoint TessellationEvaluation %main "main" %points %coord %position
OpExecutionMode %main Quads
OpExecutionMode %main SpacingEqual
OpExecutionMode %main VertexOrderCcw
OpDecorate %points Location 2
OpDecorate %coord BuiltIn TessCoord
OpDecorate %position BuiltIn Position
''' + common + '''
%one = OpConstant %float 1
%v3 = OpTypeVector %float 3
%coords = OpTypePointer Input %v3
%out = OpTypePointer Output %v4
%coord = OpVariable %coords Input
%points = OpVariable %input Input
%position = OpVariable %out Output
%main = OpFunction %void None %fn
%block = OpLabel
%uv = OpLoad %v3 %coord
%u = OpCompositeExtract %float %uv 0
%v = OpCompositeExtract %float %uv 1
%iu = OpFSub %float %one %u
%iv = OpFSub %float %one %v
''' + load + mix.format(a='v0in', b='v1in', inv='iu', coord='u', d='lo') +
            mix.format(a='v2in', b='v3in', inv='iu', coord='u', d='hi') +
            mix.format(a='lo', b='hi', inv='iv', coord='v', d='result') + '''
OpStore %position %result
OpReturn
OpFunctionEnd'''))
        self.assertTrue(gl_depth(evaluation, 17))
        mod = validated(evaluation)
        switch, = (var for var, dec in mod.deco.items() if ['SpecId', '17'] in dec)
        for adjust in (False, True):
            mod.cval[switch] = adjust
            for u, v, x, y, z in [(0, 0, 0, 8, -2), (1, 1, 8, 0, 4), (0.25, 0.5, 2, 4, -1.5)]:
                with self.subTest(adjust=adjust, u=u, v=v):
                    uv = tuple(map(bits, (u, v, 0)))
                    lane = Stage(mod, inputs={2: patch}, builtins={'TessCoord': uv})
                    self.assertEqual(list(lane.run()), [])
                    position = lane.load(lane.gv(mod.outputs()[1]), None)
                    self.assertEqual(position, tuple(map(bits, (x, y, (z + 4)/2 if adjust else z, 4))))


if __name__ == '__main__':
    unittest.main()
