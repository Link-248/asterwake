"""Shared pixel shaders keep their vertex variants and gain matching native mesh variants."""
import contextlib
import io
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: E702 (its folders)
import shader_library as delta
from spv_io import CAP_MESH_SHADING, per_primitive_inputs
from spv_module import DEC_LOCATION, Module, SC_INPUT

import vk_finish, vk_results, vk_tools
from vk_finish import finish, shared_mesh_inputs
from vk_state import mesh_inputs
from vk_tools import spirv_validator
from vk_writer import entry_parts

KEY = '0000000000000001'
FS = '''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %i0 %i1 %unused %o0 %o1
OpExecutionMode %main OriginUpperLeft
OpDecorate %i0 Location 0
OpDecorate %i0 Flat
OpDecorate %i1 Location 1
OpDecorate %unused Location 2
OpDecorate %unused Flat
OpDecorate %o0 Location 0
OpDecorate %o1 Location 1
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f32 = OpTypeFloat 32
%u32 = OpTypeInt 32 0
%v4 = OpTypeVector %f32 4
%in = OpTypePointer Input %v4
%scalar = OpTypePointer Input %f32
%out = OpTypePointer Output %v4
%component = OpTypePointer Output %f32
%i0 = OpVariable %in Input
%i1 = OpVariable %in Input
%unused = OpVariable %in Input
%o0 = OpVariable %out Output
%o1 = OpVariable %out Output
%zero = OpConstant %u32 0
%main = OpFunction %void None %fn
%label = OpLabel
%p = OpAccessChain %scalar %i0 %zero
%x = OpLoad %f32 %p
%y = OpLoad %v4 %i1
%z = OpVectorTimesScalar %v4 %y %x
OpStore %o0 %z
%u = OpBitcast %u32 %x
%a = OpBitcast %f32 %u
%dest = OpAccessChain %component %o1 %zero
OpStore %dest %a
OpReturn
OpFunctionEnd
'''


def builder(case, *partners, vertex=True, pixels=(KEY,)):
    facts = {i: {'pair': [KEY], 'mesh': [3, 1, 0, -1, *codes, -2, 1]} for i, codes in enumerate(partners)}
    pairs = {'vs': pixels} if vertex else {}
    prim, shared = mesh_inputs(facts, pairs)
    case.enterContext(patch.multiple(vk_finish, create=True, PAIRS=pairs, PS_INPUTS={}, MESH_PRIM=prim, MESH_SHARED=shared,
                                     loc={KEY: ('ps.bin', 7)}, pc_of={KEY: 'pc'}, DUAL_WANT={KEY}))
    case.enterContext(patch.object(vk_results, 'zstd', None))
    case.enterContext(patch.object(vk_tools, 'VALIDATE', spirv_validator('spirv-val'), create=True))


class MeshPairs(unittest.TestCase):
    def test_without_mesh_programs_no_reverse_lookup_is_needed(self):
        pixels = iter([KEY])
        mesh_inputs({}, {'vs': pixels})
        self.assertEqual(list(pixels), [KEY])


@unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'needs SPIRV-Tools')
class SharedMesh(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.root = Path(d.name)
        (self.root / (KEY + '.res.json')).write_text('{"sbufs":[],"notes":["fixture"]}')
        subprocess.run(['spirv-as', '--target-env', 'spv1.3', '-o', self.root / (KEY + '.spv'), '-'], input=FS, text=True, check=True)

    def build(self, *partners, vertex=True):
        builder(self, *partners, vertex=vertex)
        status, error, result = finish(KEY, self.root, {'stage': 'ps'}, b'abc')
        self.assertEqual((status, error), ('ok', ''))
        refl, mods = result
        return refl, {v: data for v, _, data, _, _ in mods}

    def test_shared(self):
        ordinary, base = self.build()
        refl, mods = self.build([4, 12], [4])
        self.assertEqual(refl['variants'], [0, 1, 2, 3, 8, 9, 10, 11])
        self.assertEqual((refl['ps_prim'], refl['ps_mesh_prim']), ([], [0]))
        self.assertEqual(refl['flags'], ordinary['flags'] | 16384)
        self.assertFalse(refl['flags'] & delta.VK['F_MESH_PRIM'])
        self.assertEqual((refl['source'], refl['pc_paired'], refl['notes']), ('ps.bin#7', 'pc', ['fixture']))
        self.assertEqual(vk_finish.PS_INPUTS[KEY], {0, 1, 2})
        entry, _, c1 = entry_parts(KEY, refl, len(mods))
        self.assertEqual((len(entry), delta.MOD.size, c1), (64, 16, b'abc'))
        self.assertEqual(delta.ENTRY.unpack(entry)[3:5], (8, refl['flags']))
        for v, data in base.items():
            self.assertEqual(mods[v], data)
            expected = Module(data)
            self.assertNotIn(CAP_MESH_SHADING, expected.caps)
            per_primitive_inputs(expected, [0])
            self.assertEqual(mods[v | 8], expected.data())

    def test_split_location(self):
        builder(self, [4])
        m = Module((self.root / (KEY + '.spv')).read_bytes())
        # Component-packed inputs are ambiguous for the single-variable decoration helper.
        v = m.io(SC_INPUT)[2][0]
        m.decos[v][DEC_LOCATION] = [0]
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(shared_mesh_inputs(KEY, m), [])

    def test_no_shared_copy(self):
        ordinary = self.build()
        for partners in (([4], []), ([4], [8]), ([4, 8],), ([12],)):
            with self.subTest(partners=partners), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(self.build(*partners), ordinary)

    def test_mesh_only(self):
        refl, mods = self.build([4], vertex=False)
        self.assertTrue(refl['flags'] & delta.VK['F_MESH_PRIM'])
        self.assertFalse(refl['flags'] & delta.VK['F_MESH_SHARED'])
        self.assertEqual(refl['ps_prim'], [0])
        self.assertEqual(list(mods), [0, 1, 2, 3])

    def test_validate_alternates(self):
        builder(self, [4])
        vk_tools.VALIDATE = lambda data: 'invalid mesh' if CAP_MESH_SHADING in Module(data).caps else None
        self.assertEqual(finish(KEY, self.root, {'stage': 'ps'}, b''), ('spirv-val failed', 'invalid mesh', {'vk_module': 8}))


if __name__ == '__main__':
    unittest.main()
