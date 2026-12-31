#!/usr/bin/env python3
"""spv_module.Module's look-ups against a plain walk of the module, and vk_tools.py's checker naming an error's ids though it checks without names first."""
import os, shutil, subprocess, sys, tempfile, unittest

from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2])); import prepare  # noqa: F401 (its folders)
from spv_caps import precise_minmax
from spv_locals import promote_locals
from spv_module import Module, OP_EXT_INST, OP_FUNCTION, OP_FUNCTION_END, OP_LOAD, OP_STORE, OP_SWITCH, OP_VARIABLE

TEXT = '''OpCapability Shader
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
%file = OpString "a.comp"
OpName %value "value"
OpName %helper "helper"
%void = OpTypeVoid
%fn = OpTypeFunction %void
%float = OpTypeFloat 32
%ptr = OpTypePointer Function %float
%fnp = OpTypeFunction %float %float
%one = OpConstant %float 1
%helper = OpFunction %float None %fnp
%arg = OpFunctionParameter %float
%h = OpLabel
OpLine %file 1 1
%a = OpVariable %ptr Function
OpLine %file 2 1
%b = OpVariable %ptr Function
OpStore %a %arg
%x = OpLoad %float %a
OpStore %b %x
%y = OpLoad %float %b
OpReturnValue %y
OpFunctionEnd
OpLine %file 3 1
%main = OpFunction %void None %fn
%m = OpLabel
%value = OpVariable %ptr Function
%r = OpFunctionCall %float %helper %one
OpStore %value %r
%s = OpExtInst %float %glsl FMin %r %one
OpReturn
OpFunctionEnd
'''


def assemble(text):
    with tempfile.TemporaryDirectory() as d:
        src, out = os.path.join(d, 'a.spvasm'), os.path.join(d, 'a.spv')
        with open(src, 'w') as f: f.write(text)
        subprocess.run(['spirv-as', '--target-env', 'vulkan1.3', '--preserve-numeric-ids', '-o', out, src], check=True)
        with open(out, 'rb') as f: return f.read()


@unittest.skipUnless(shutil.which('spirv-as'), 'needs spirv-as')
class ModuleLookups(unittest.TestCase):
    def setUp(self): self.m = Module(assemble(TEXT))

    def test_functions_and_variables_as_a_walk_finds_them(self):
        ins = self.m.ins; op = [x[0] & 0xffff for x in ins]
        starts = [k for k, o in enumerate(op) if o == OP_FUNCTION]
        ends = [k for k, o in enumerate(op) if o == OP_FUNCTION_END]
        self.assertEqual(list(self.m.functions()), list(zip(starts, ends)))
        for a, e in zip(starts, ends): self.assertEqual(self.m.function_range(ins[a][2]), (a, e))
        self.assertEqual(self.m.vars, {x[2]: (x[1], x[3]) for x in ins if x[0] & 0xffff == OP_VARIABLE})
        self.assertEqual(len(self.m.vars), 3)
        with self.assertRaises(StopIteration): self.m.function_range(99999)

    def test_what_a_module_held_stays_known_to_its_copy(self):
        self.assertTrue(self.m.had(OP_EXT_INST)); self.assertFalse(self.m.had(95, 103))
        self.assertTrue(self.m.copy().had(OP_EXT_INST))
        self.assertEqual(precise_minmax(self.m), 1)

    def test_locals_go(self):
        promote_locals(self.m)
        self.assertEqual(self.m.vars, {}); self.assertNotIn(OP_LOAD, [x[0] & 0xffff for x in self.m.ins])

    def checker(self):
        lib = os.environ.get('SPIRV_VAL', '/opt/homebrew/lib/libSPIRV-Tools-shared.dylib')
        if not os.path.exists(lib): self.skipTest('needs the SPIRV-Tools library')
        from vk_tools import SpirvValLib
        return SpirvValLib(lib)

    def test_checker_names_the_ids_of_an_error(self):
        check = self.checker()
        self.assertIsNone(check(self.m.data()))
        store = next(x for x in self.m.ins if x[0] & 0xffff == OP_STORE and self.m.names.get(x[1]) == 'value')
        store[2] = next(x[2] for x in self.m.ins if x[0] & 0xffff == OP_FUNCTION)   # a function is no value
        self.assertIn('%helper', check(self.m.data()))

    def test_block_order_ignores_source_line_numbers(self):
        check = self.checker()
        start = TEXT.split('%r = OpFunctionCall')[0] + 'OpBranch %first\n'
        first = 'OpLine %file 81 1\n%first = OpLabel\nOpBranch %second\n'
        second = 'OpLine %file 2 1\n%second = OpLabel\nOpReturn\n'
        self.assertIsNone(check(assemble(start + first + second + 'OpFunctionEnd\n')))
        error = check(assemble(start + second + first + 'OpFunctionEnd\n'))
        self.assertIn('dominator', error)

    def test_switch_selector_can_have_a_sparse_id(self):
        check = self.checker()
        start = TEXT.split('%r = OpFunctionCall')[0].replace(
            '%helper = OpFunction', '%int = OpTypeInt 32 1\n%300001 = OpConstant %int 0\n%helper = OpFunction')
        dispatch = '''OpSelectionMerge %end None
OpSwitch %300001 %end 0 %choice
%choice = OpLabel
OpBranch %end
%end = OpLabel
OpReturn
OpFunctionEnd
'''
        module = Module(assemble(start + dispatch))
        switch = next(x for x in module.ins if x[0] & 0xffff == OP_SWITCH)
        self.assertEqual(switch[1], 300001)
        self.assertIsNone(check(module.data()))
        switch[1] = 299999  # undefined, but below the bound
        self.assertIn('selector', check(module.data()).lower())


if __name__ == '__main__': unittest.main()
