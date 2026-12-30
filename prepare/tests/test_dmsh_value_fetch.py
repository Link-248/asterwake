"""Dynamic TLD and TEX offsets in the shared Vulkan rewrites."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'prepare/tests'))
from dmsh_values import Fragment, Program, Translated, amp, bits, fp, pixel, run, shader
from test_dmsh_value_vulkan import Sample, available, validated
from spv_images import lower_image_offsets
from spv_module import Module
from test_dmsh_ampere_image_rules import NO_FAULT, TEXTURE
from test_dmsh_maxwell_rules import signed, word
from test_vk_image_ops import ASM
from test_vk_spv_module import assemble


def fetch(dim, array):
    # SPIR-V OpImageFetch. The final coordinate of an array is a layer,
    # outside the spatial offset (VUID-RuntimeSpirv-Offset-10213).
    def shape(n):
        return '%int' if n == 1 else f'%v{n}'

    return Module(assemble(f'''OpCapability Shader
OpCapability Sampled1D
OpCapability ImageGatherExtended
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %addr %delta %tex %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %addr Location 0
OpDecorate %delta Location 1
OpDecorate %addr Flat
OpDecorate %delta Flat
OpDecorate %tex Binding 0
OpDecorate %tex DescriptorSet 0
OpDecorate %out Location 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%int = OpTypeInt 32 1
%v2 = OpTypeVector %int 2
%v3 = OpTypeVector %int 3
%float = OpTypeFloat 32
%v4f = OpTypeVector %float 4
%one = OpConstant %int 1
%type = OpTypeImage %float {dim}D 0 {int(array)} 0 1 Unknown
%ptr = OpTypePointer UniformConstant %type
%coord = OpTypePointer Input {shape(dim+array)}
%offset = OpTypePointer Input {shape(dim)}
%target = OpTypePointer Output %v4f
%tex = OpVariable %ptr UniformConstant
%addr = OpVariable %coord Input
%delta = OpVariable %offset Input
%out = OpVariable %target Output
%main = OpFunction %void None %fn
%block = OpLabel
%image = OpLoad %type %tex
%c = OpLoad {shape(dim+array)} %addr
%d = OpLoad {shape(dim)} %delta
%r = OpImageFetch %v4f %image %c Lod|Offset %one %d
OpStore %out %r
OpReturn
OpFunctionEnd'''))


class Fetch(Fragment):
    def exec(self, op, a):
        if op == 'OpImage':
            return self.v(a[1])
        if op == 'OpImageFetch':
            _, coord, _, operands = run.texture_call(self, op, a)
            level, = operands.pop('Lod')
            for i, d in enumerate(operands.pop('Offset', ())):
                coord[i] += signed(d)
            if operands:
                raise AssertionError(operands)
            # The texel is labelled with position, layer (if any) and mip.
            return tuple(map(bits, (*coord, *([0] * (3 - len(coord))), level)))
        if op == 'OpCompositeConstruct' and self.mod.types[a[0]][0] == 'OpTypeVector':
            return tuple(v for k in a[1:] for v in run.flat(self.v(k)))
        return super().exec(op, a)


def read(mod, dim, array):
    coord = (23, 15, 7)[:dim] + ((7,) if array else ())
    delta = (5, 0xfffffffc, 0xfffffffe)[:dim]
    return Fetch(mod, {0: coord, 1: delta}).result()


@available
class Offsets(unittest.TestCase):
    # Array layer 7 stays fixed. The signed offset moves only spatial
    # coordinates. The last word labels mip 1.
    CASES = {(1, False): (28, 0, 0, 1), (2, False): (28, 11, 0, 1), (3, False): (28, 11, 5, 1),
             (1, True): (28, 7, 0, 1), (2, True): (28, 11, 7, 1)}

    @classmethod
    def setUpClass(cls):
        # Only the known dimension error belongs in an expected failure.
        # Assembly, lowering, other validation errors and execution must work.
        cls.results = {}
        for dim, array in cls.CASES:
            m = fetch(dim, array)
            if not lower_image_offsets(m):
                raise AssertionError((dim, array))
            try:
                mod = validated(m)
            except AssertionError as e:
                if not array or 'dimension' not in str(e) or 'OpIAdd' not in str(e):
                    raise
                cls.results[dim, array] = str(e)
            else:
                cls.results[dim, array] = read(mod, dim, array)

    def test_inputs(self):
        # Dynamic Offset is valid in generic SPIR-V. Vulkan needs the rewrite.
        for (dim, array), want in self.CASES.items():
            with self.subTest(dim=dim, array=array):
                mod = validated(fetch(dim, array), 'spv1.6')
                self.assertEqual(read(mod, dim, array), tuple(map(bits, want)))

    def check(self, dim, array):
        self.assertEqual(self.results[dim, array], tuple(map(bits, self.CASES[dim, array])))

    def test_non_array(self):
        for dim in (1, 2, 3):
            with self.subTest(dim=dim):
                self.check(dim, False)

    def test_array_1d(self):
        """TLD offset. lower_image_offsets adds a scalar to (x, layer), invalid OpIAdd."""
        self.check(1, True)

    def test_array_2d(self):
        """TLD offset. lower_image_offsets adds a pair to (x, y, layer), invalid OpIAdd."""
        self.check(2, True)


def minimum_mip(bias):
    # An implicit fragment sample with a minimum LOD of 2. Both SM50 TEX.LC
    # and SM86 TEX modes 4 and 5 can emit this pair of image operands.
    header = ASM.split('%a = OpImageSampleImplicitLod')[0]
    header = header.replace('OpCapability Shader', 'OpCapability Shader\nOpCapability MinLod')
    header = header.replace('%main = OpFunction', f'%bias = OpConstant %float {bias}\n%main = OpFunction')
    operands = 'Bias|Offset|MinLod %bias' if bias else 'Offset|MinLod'
    return Module(assemble(header + f'''
%r = OpImageSampleImplicitLod %v4f %s %c {operands} %off %f2
OpStore %out %r
OpReturn
OpFunctionEnd'''))


class Nearest(Sample):
    """A 64 by 32 labelled texture. Unbiased implicit level zero, integer bias, nearest filtering."""
    def exec(self, op, a):
        if op == 'OpImageQueryLod':
            return bits(0), bits(0)
        if op == 'OpImageSampleImplicitLod':
            _, uv, _, operands = run.texture_call(self, op, a)
            # SPIR-V MinLod is a lower bound on the level including the bias.
            # At an integer level each offset step is one texel of that level.
            level = int(max(fp(operands.pop('Bias', [0])[0]), fp(operands.pop('MinLod')[0])))
            dx, dy = map(signed, operands.pop('Offset', (0, 0)))
            if operands:
                raise AssertionError(operands)
            u, v = map(fp, uv)
            return tuple(map(bits, (int(u * (64 >> level)) + dx, int(v * (32 >> level)) + dy, level, 1)))
        return super().exec(op, a)


@available
class MinimumLevel(unittest.TestCase):
    @staticmethod
    def sample(bias, lower):
        m = minimum_mip(bias)
        if lower and not lower_image_offsets(m):
            raise AssertionError(bias)
        mod = validated(m, 'vulkan1.3' if lower else 'spv1.6')
        image = Nearest(mod, {0: (bits(35/64), bits(19/32)), 1: (3, 0xfffffffe)})
        return tuple(map(fp, image.result()))

    @classmethod
    def setUpClass(cls):
        cls.lowered = [cls.sample(bias, True) for bias in range(4)]

    def test_input_levels(self):
        # At level 2, (8.75, 4.75) moves to (11.75, 2.75).
        # At level 3, (4.375, 2.375) moves to (7.375, 0.375).
        for bias in (0, 1, 2, 3):
            with self.subTest(bias=bias):
                self.assertEqual(self.sample(bias, False), (11, 2, 2, 1) if bias <= 2 else (7, 0, 3, 1))
                self.assertEqual(self.lowered[bias][2:], (max(2, bias), 1))

    def test_bias_reaches_minimum(self):
        self.assertEqual(self.lowered[2], (11, 2, 2, 1))
        self.assertEqual(self.lowered[3], (7, 0, 3, 1))

    def test_clamped(self):
        """TEX.LC offset uses the dimensions of level 0 while sampling level 2."""
        self.assertEqual(self.lowered[0], (11, 2, 2, 1))

    def test_biased_clamped(self):
        """TEX with bias and clamp uses the dimensions of level 1 while sampling level 2."""
        self.assertEqual(self.lowered[1], (11, 2, 2, 1))


def texture(sm86, fetch, bias=False):
    # R4..7 hold layer or minimum level and coordinates. R8..9 hold
    # the level or bias, if present, and a register offset.
    if sm86:
        level = 3 if fetch else 5 if bias else 4
        op = amp.inst(0xb66 if fetch else 0xb60, 0, 4, [
            (32, 8, 8), (64, 8, 2), *TEXTURE, NO_FAULT, (61, 3, 5 if fetch else 1),
            (72, 4, 15), (76, 1, 1), (87, 3, level)])
    else:
        common = [(20, 8, 8), (28, 3, 3 if fetch else 2), (31, 4, 15), (36, 13, 8)]
        if fetch:
            op = word(0xdc38, 0, 4, *common, (35, 1, 1), (55, 1, 1))
        else:
            op = word(0xc038, 0, 4, *common, (54, 1, 1), (55, 2, 2 if bias else 0), (58, 1, 1))
    n = 6 if fetch or bias else 5
    code = amp.load(n) if sm86 else run.load_c3(n)
    return Program(sm86, pixel(sm86, code + [op]), bias, stage='ps',
                   tex={'0': '2darray' if fetch else '2d'}, fout={'0': 'uint'})


class GuestOffsets(Translated):
    # Check the generic SPIR-V immediately before the Vulkan Offset pass.
    # The target permits Offset here. The rewritten fixtures above must
    # independently pass Vulkan validation and return the same texel.
    target = 'spv1.6'

    @shader(lambda: (texture(sm86, True) for sm86 in (False, True)))
    def test_array(self, mod, sm86, bias):
        for packed, xy in [(0xc5, (28, 11)), (0x78, (15, 22)), (0, (23, 15))]:
            with self.subTest(sm86=sm86, packed=hex(packed)):
                image = Fetch(mod, {}, run.c3([7, 23, 15, 0, 1, packed]))
                self.assertEqual(tuple(map(fp, image.result())), (*xy, 7, 1))

    @shader(lambda: (texture(sm86, False, bias) for sm86 in (False, True) for bias in (False, True)))
    def test_minimum(self, mod, sm86, bias):
        for level in ((1, 2, 3) if bias else (0,)):
            with self.subTest(sm86=sm86, bias=level):
                args = [0x02000000, bits(35/64), bits(19/32), 0]
                args += [bits(level), 0xe3] if bias else [0xe3]
                image = Nearest(mod, {}, run.c3(args))
                self.assertEqual(tuple(map(fp, image.result())), (11, 2, 2, 1) if level <= 2 else (7, 0, 3, 1))


if __name__ == '__main__':
    unittest.main()
