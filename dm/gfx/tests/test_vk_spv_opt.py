"""Unit tests and size-reduction benchmarks for vka_spv_opt (dm/gfx/vk_android/vka_spv_opt.inc, DM_VK_SPV_OPT).
Compiles vka_spvpatch.c with ASAN/UBSAN and validates 100% of optimized outputs with spirv-val."""
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
VKA = ROOT / 'dm' / 'gfx' / 'vk_android'
XLATE = ROOT / 'dm' / 'gfx' / 'tools' / 'dmsh_xlate_bin' / 'dmsh_xlate'

HARNESS = r'''#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "vka_spvpatch.h"

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    if (argv[1][0] == 'S') {
        FILE *f = fopen(argv[2], "rb");
        if (!f) return 3;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint32_t *w = malloc((size_t)sz + 4);
        size_t n = fread(w, 4, (size_t)sz / 4, f);
        fclose(f);
        printf("0x%08x\n", vka_spv_scan(w, n));
        free(w);
        return 0;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 3;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint32_t *w = malloc((size_t)sz + 4);
    size_t n = fread(w, 4, (size_t)sz / 4, f), on = 0;
    fclose(f);
    uint32_t *o = vka_spv_opt(w, n, &on);
    free(w);
    if (!o) { puts("0 0"); return 0; }
    f = fopen(argv[2], "wb");
    if (!f) { free(o); return 4; }
    fwrite(o, 4, on, f);
    fclose(f);
    free(o);
    printf("%zu %zu\n", n, on);
    return 0;
}
'''


def count_insns(spv_bytes: bytes) -> int:
    words = struct.unpack(f'<{len(spv_bytes) // 4}I', spv_bytes)
    i, n = 5, 0
    while i < len(words):
        ln = words[i] >> 16
        assert ln > 0 and i + ln <= len(words)
        i += ln
        n += 1
    return n


def has_opcode(spv_bytes: bytes, target_op: int) -> bool:
    words = struct.unpack(f'<{len(spv_bytes) // 4}I', spv_bytes)
    i = 5
    while i < len(words):
        op = words[i] & 0xffff
        ln = words[i] >> 16
        if op == target_op:
            return True
        i += ln
    return False


def count_opcode(spv_bytes: bytes, target_op: int) -> int:
    words = struct.unpack(f'<{len(spv_bytes) // 4}I', spv_bytes)
    i, c = 5, 0
    while i < len(words):
        op = words[i] & 0xffff
        ln = words[i] >> 16
        if op == target_op:
            c += 1
        i += ln
    return c


@unittest.skipUnless(
    shutil.which('spirv-as') and shutil.which('spirv-val') and shutil.which('cc'),
    'needs SPIRV-Tools (spirv-as, spirv-val) and a C compiler',
)
class SpvOptTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        d = Path(cls.dir.name)
        (d / 'h.c').write_text(HARNESS)
        subprocess.run(
            [
                'cc', '-O1', '-g', '-Wall', '-Werror', '-Wno-unused-function',
                '-fsanitize=address,undefined',
                f'-I{VKA}', '-o', str(d / 'opt_tool'),
                str(d / 'h.c'), str(VKA / 'vka_spvpatch.c'), str(VKA / 'vka_spv_bcast.c'),
            ],
            check=True,
        )
        cls.tool = d / 'opt_tool'

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def _assemble(self, asm: str, name: str, env: str = 'vulkan1.1') -> Path:
        d = Path(self.dir.name)
        src = d / f'{name}.spvasm'
        spv = d / f'{name}.spv'
        src.write_text(asm)
        subprocess.run(['spirv-as', '--target-env', env, str(src), '-o', str(spv)], check=True)
        subprocess.run(['spirv-val', '--target-env', env, str(spv)], check=True)
        return spv

    def _run_opt(self, spv_in: Path, name: str, env: str = 'vulkan1.1'):
        d = Path(self.dir.name)
        spv_out = d / f'{name}.opt.spv'
        res = subprocess.run([str(self.tool), str(spv_in), str(spv_out)], check=True, text=True, capture_output=True)
        in_w, out_w = map(int, res.stdout.strip().split())
        if out_w == 0:
            return None, 0, 0
        subprocess.run(['spirv-val', '--target-env', env, str(spv_out)], check=True)
        return spv_out, in_w, out_w

    def _scan(self, spv_in: Path) -> int:
        res = subprocess.run([str(self.tool), 'S', str(spv_in)], check=True, text=True, capture_output=True)
        return int(res.stdout.strip(), 16)

    def _dis(self, spv: Path) -> str:
        if not shutil.which('spirv-dis'):
            return ''
        return subprocess.run(['spirv-dis', str(spv)], check=True, text=True, capture_output=True).stdout

    def test_debug_strip(self):
        asm = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
%str = OpString "shader.glsl"
OpSource GLSL 450 %str "// header"
OpSourceContinued "// continued"
OpSourceExtension "GL_ARB_shader_bit_encoding"
OpName %main "main"
OpName %buf "Buf"
OpName %var "buf"
OpMemberName %buf 0 "data"
OpModuleProcessed "test-pass"
OpDecorate %arr ArrayStride 4
OpDecorate %buf Block
OpMemberDecorate %buf 0 Offset 0
OpDecorate %var DescriptorSet 0
OpDecorate %var Binding 0
%void = OpTypeVoid
%uint = OpTypeInt 32 0
%arr = OpTypeRuntimeArray %uint
%buf = OpTypeStruct %arr
%pbuf = OpTypePointer StorageBuffer %buf
%puint = OpTypePointer StorageBuffer %uint
%var = OpVariable %pbuf StorageBuffer
%u0 = OpConstant %uint 0
%u42 = OpConstant %uint 42
%fn = OpTypeFunction %void
%main = OpFunction %void None %fn
%e = OpLabel
OpLine %str 10 1
%p = OpAccessChain %puint %var %u0 %u0
OpNoLine
OpStore %p %u42
OpReturn
OpFunctionEnd
'''
        spv = self._assemble(asm, 'debug_strip')
        out, in_w, out_w = self._run_opt(spv, 'debug_strip')
        self.assertIsNotNone(out)
        self.assertLess(out_w, in_w)
        data = out.read_bytes()
        for op in (0, 2, 3, 4, 5, 6, 7, 8, 317, 330):
            self.assertFalse(has_opcode(data, op), f'debug opcode {op} survived')
        # Second pass is a no-op
        out2, _, _ = self._run_opt(out, 'debug_strip_2')
        self.assertIsNone(out2)

    def test_intrablock_mem2reg_and_dead_stores(self):
        asm = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpDecorate %arr ArrayStride 4
OpDecorate %buf Block
OpMemberDecorate %buf 0 Offset 0
OpDecorate %var DescriptorSet 0
OpDecorate %var Binding 0
%void = OpTypeVoid
%uint = OpTypeInt 32 0
%arr = OpTypeRuntimeArray %uint
%buf = OpTypeStruct %arr
%pbuf = OpTypePointer StorageBuffer %buf
%puint = OpTypePointer StorageBuffer %uint
%pf = OpTypePointer Function %uint
%var = OpVariable %pbuf StorageBuffer
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%u7 = OpConstant %uint 7
%fn = OpTypeFunction %void
%main = OpFunction %void None %fn
%e = OpLabel
%loc = OpVariable %pf Function
%dead_loc = OpVariable %pf Function
%p0 = OpAccessChain %puint %var %u0 %u0
%v0 = OpLoad %uint %p0
OpStore %dead_loc %v0
OpStore %loc %v0
%r1 = OpLoad %uint %loc
%s1 = OpIAdd %uint %r1 %u1
OpStore %loc %s1
%r2 = OpLoad %uint %loc
%s2 = OpIAdd %uint %r2 %u7
OpStore %loc %s2
%r3 = OpLoad %uint %loc
%p1 = OpAccessChain %puint %var %u0 %u1
OpStore %p1 %r3
OpReturn
OpFunctionEnd
'''
        spv = self._assemble(asm, 'intrablock_m2r')
        out, in_w, out_w = self._run_opt(spv, 'intrablock_m2r')
        self.assertIsNotNone(out)
        self.assertLess(out_w, in_w)
        data = out.read_bytes()
        # Only the global StorageBuffer OpVariable remains (Function locals gone!)
        self.assertEqual(count_opcode(data, 59), 1)
        # Only 1 OpLoad (from SSBO) and 1 OpStore (to SSBO)
        self.assertEqual(count_opcode(data, 61), 1)
        self.assertEqual(count_opcode(data, 62), 1)

    def test_crossblock_single_store_mem2reg_diamond_and_loop(self):
        asm = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpDecorate %arr ArrayStride 4
OpDecorate %buf Block
OpMemberDecorate %buf 0 Offset 0
OpDecorate %var DescriptorSet 0
OpDecorate %var Binding 0
%void = OpTypeVoid
%bool = OpTypeBool
%uint = OpTypeInt 32 0
%arr = OpTypeRuntimeArray %uint
%buf = OpTypeStruct %arr
%pbuf = OpTypePointer StorageBuffer %buf
%puint = OpTypePointer StorageBuffer %uint
%pf = OpTypePointer Function %uint
%var = OpVariable %pbuf StorageBuffer
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%u4 = OpConstant %uint 4
%fn = OpTypeFunction %void
%main = OpFunction %void None %fn
%entry = OpLabel
%loc_dom = OpVariable %pf Function
%loc_loop = OpVariable %pf Function
%p0 = OpAccessChain %puint %var %u0 %u0
%v0 = OpLoad %uint %p0
OpStore %loc_dom %v0
OpStore %loc_loop %u0
%cond = OpUGreaterThan %bool %v0 %u4
OpSelectionMerge %merge None
OpBranchConditional %cond %then %else
%then = OpLabel
%lt = OpLoad %uint %loc_dom
%at = OpIAdd %uint %lt %u1
OpBranch %merge
%else = OpLabel
%le = OpLoad %uint %loc_dom
%ae = OpIAdd %uint %le %u4
OpBranch %merge
%merge = OpLabel
%phi_val = OpPhi %uint %at %then %ae %else
OpBranch %lh
%lh = OpLabel
OpLoopMerge %lexit %lcont None
OpBranch %lbody
%lbody = OpLabel
%iv = OpLoad %uint %loc_loop
%ld = OpLoad %uint %loc_dom
%sum = OpIAdd %uint %iv %ld
OpStore %loc_loop %sum
%c2 = OpULessThan %bool %sum %phi_val
OpBranch %lcont
%lcont = OpLabel
OpBranchConditional %c2 %lh %lexit
%lexit = OpLabel
%final = OpLoad %uint %loc_loop
%p1 = OpAccessChain %puint %var %u0 %u1
OpStore %p1 %final
OpReturn
OpFunctionEnd
'''
        spv = self._assemble(asm, 'crossblock_m2r')
        out, in_w, out_w = self._run_opt(spv, 'crossblock_m2r')
        self.assertIsNotNone(out)
        data = out.read_bytes()
        # loc_dom promoted and deleted; loc_loop MUST survive (2 stores, loop-carried!)
        # Total OpVariable = 1 (SSBO) + 1 (loc_loop) = 2
        self.assertEqual(count_opcode(data, 59), 2)

    def test_no_promote_non_dominating_single_store(self):
        # Single store inside %then does NOT dominate %merge -> must NOT promote %merge load!
        asm = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpDecorate %arr ArrayStride 4
OpDecorate %buf Block
OpMemberDecorate %buf 0 Offset 0
OpDecorate %var DescriptorSet 0
OpDecorate %var Binding 0
%void = OpTypeVoid
%bool = OpTypeBool
%uint = OpTypeInt 32 0
%arr = OpTypeRuntimeArray %uint
%buf = OpTypeStruct %arr
%pbuf = OpTypePointer StorageBuffer %buf
%puint = OpTypePointer StorageBuffer %uint
%pf = OpTypePointer Function %uint
%var = OpVariable %pbuf StorageBuffer
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%fn = OpTypeFunction %void
%main = OpFunction %void None %fn
%entry = OpLabel
%loc = OpVariable %pf Function
%p0 = OpAccessChain %puint %var %u0 %u0
%v0 = OpLoad %uint %p0
%cond = OpIEqual %bool %v0 %u0
OpSelectionMerge %merge None
OpBranchConditional %cond %then %merge
%then = OpLabel
%v1 = OpIAdd %uint %v0 %u1
OpStore %loc %v1
OpBranch %merge
%merge = OpLabel
%r = OpLoad %uint %loc
%p1 = OpAccessChain %puint %var %u0 %u1
OpStore %p1 %r
OpReturn
OpFunctionEnd
'''
        spv = self._assemble(asm, 'nondom_store')
        out, _, _ = self._run_opt(spv, 'nondom_store')
        # Must either be unchanged (None) or still validate cleanly with %loc kept
        if out is not None:
            self.assertEqual(count_opcode(out.read_bytes(), 59), 2)

    def test_pointer_escape_access_chain_and_volatile_preserved(self):
        asm = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpDecorate %arr ArrayStride 4
OpDecorate %buf Block
OpMemberDecorate %buf 0 Offset 0
OpDecorate %var DescriptorSet 0
OpDecorate %var Binding 0
%void = OpTypeVoid
%uint = OpTypeInt 32 0
%arr = OpTypeRuntimeArray %uint
%buf = OpTypeStruct %arr
%pair = OpTypeStruct %uint %uint
%pbuf = OpTypePointer StorageBuffer %buf
%puint = OpTypePointer StorageBuffer %uint
%pf_u = OpTypePointer Function %uint
%pf_pair = OpTypePointer Function %pair
%var = OpVariable %pbuf StorageBuffer
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%u9 = OpConstant %uint 9
%fn_helper = OpTypeFunction %void %pf_u
%fn_main = OpTypeFunction %void
%helper = OpFunction %void None %fn_helper
%hp = OpFunctionParameter %pf_u
%he = OpLabel
OpStore %hp %u9
OpReturn
OpFunctionEnd
%main = OpFunction %void None %fn_main
%e = OpLabel
%s_loc = OpVariable %pf_pair Function
%esc_loc = OpVariable %pf_u Function
%vol_loc = OpVariable %pf_u Function
%ac0 = OpAccessChain %pf_u %s_loc %u0
OpStore %ac0 %u1
%sv = OpLoad %uint %ac0
OpStore %esc_loc %sv
%call = OpFunctionCall %void %helper %esc_loc
%ev = OpLoad %uint %esc_loc
OpStore %vol_loc %ev Volatile
%vv = OpLoad %uint %vol_loc Volatile
%sum = OpIAdd %uint %ev %vv
%p0 = OpAccessChain %puint %var %u0 %u0
OpStore %p0 %sum
OpReturn
OpFunctionEnd
'''
        spv = self._assemble(asm, 'escapes')
        out, _, _ = self._run_opt(spv, 'escapes')
        # None of s_loc, esc_loc, vol_loc may be eliminated!
        target = out if out is not None else spv
        self.assertEqual(count_opcode(target.read_bytes(), 59), 4)

    def test_copy_bitcast_composite_shuffle_and_phi_remap(self):
        asm = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpDecorate %arr ArrayStride 4
OpDecorate %buf Block
OpMemberDecorate %buf 0 Offset 0
OpDecorate %var DescriptorSet 0
OpDecorate %var Binding 0
%void = OpTypeVoid
%bool = OpTypeBool
%uint = OpTypeInt 32 0
%float = OpTypeFloat 32
%v2u = OpTypeVector %uint 2
%v4u = OpTypeVector %uint 4
%arr = OpTypeRuntimeArray %uint
%buf = OpTypeStruct %arr
%pbuf = OpTypePointer StorageBuffer %buf
%puint = OpTypePointer StorageBuffer %uint
%var = OpVariable %pbuf StorageBuffer
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%u2 = OpConstant %uint 2
%u3 = OpConstant %uint 3
%cc4 = OpConstantComposite %v4u %u0 %u1 %u2 %u3
%fn = OpTypeFunction %void
%main = OpFunction %void None %fn
%e = OpLabel
%p0 = OpAccessChain %puint %var %u0 %u0
%x = OpLoad %uint %p0
%cp = OpCopyObject %uint %x
%bc_same = OpBitcast %uint %cp
%bc_f = OpBitcast %float %bc_same
%bc_rt = OpBitcast %uint %bc_f
%vec4 = OpCompositeConstruct %v4u %bc_rt %u1 %u2 %u3
%shuf_id = OpVectorShuffle %v4u %vec4 %vec4 0 1 2 3
%ex0 = OpCompositeExtract %uint %shuf_id 0
%ex_c = OpCompositeExtract %uint %cc4 2
%ins = OpCompositeInsert %v4u %ex_c %vec4 1
%ex_ins_hit = OpCompositeExtract %uint %ins 1
%ex_ins_miss = OpCompositeExtract %uint %ins 0
%v2a = OpCompositeConstruct %v2u %x %u1
%v2b = OpCompositeConstruct %v2u %u2 %u3
%v4sub = OpCompositeConstruct %v4u %v2a %v2b
%ex_sub = OpCompositeExtract %uint %v4sub 3
%cond = OpIEqual %bool %x %u0
OpSelectionMerge %m None
OpBranchConditional %cond %t %f
%t = OpLabel
%cp_t = OpCopyObject %uint %ex_ins_hit
OpBranch %m
%f = OpLabel
%cp_f = OpCopyObject %uint %ex_ins_miss
OpBranch %m
%m = OpLabel
%ph = OpPhi %uint %cp_t %t %cp_f %f
%s1 = OpIAdd %uint %ex0 %ph
%s2 = OpIAdd %uint %s1 %ex_sub
%p1 = OpAccessChain %puint %var %u0 %u1
OpStore %p1 %s2
OpReturn
OpFunctionEnd
'''
        spv = self._assemble(asm, 'folds')
        out, in_w, out_w = self._run_opt(spv, 'folds')
        self.assertIsNotNone(out)
        self.assertLess(out_w, in_w)
        data = out.read_bytes()
        # All OpCopyObject (83), OpBitcast (124), OpVectorShuffle (79), OpCompositeInsert (82), OpCompositeConstruct (80), OpCompositeExtract (81) folded away!
        for op in (79, 80, 81, 82, 83, 124):
            self.assertFalse(has_opcode(data, op), f'expected opcode {op} to fold away')
        # Verify %ex_sub folded to %u3 (constant 3) in the disassembly!
        dis = self._dis(out)
        if dis:
            self.assertIn('%uint_3', dis)

    def test_dce_cleans_dead_decorations_and_groups(self):
        asm = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 1 1 1
OpDecorate %arr ArrayStride 4
OpDecorate %buf Block
OpMemberDecorate %buf 0 Offset 0
OpDecorate %var DescriptorSet 0
OpDecorate %var Binding 0
OpDecorate %dead_mul NoContraction
OpDecorate %grp NoContraction
%grp = OpDecorationGroup
OpGroupDecorate %grp %dead_add %live_add
%void = OpTypeVoid
%uint = OpTypeInt 32 0
%float = OpTypeFloat 32
%arr = OpTypeRuntimeArray %uint
%buf = OpTypeStruct %arr
%pbuf = OpTypePointer StorageBuffer %buf
%puint = OpTypePointer StorageBuffer %uint
%var = OpVariable %pbuf StorageBuffer
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%f2 = OpConstant %float 2.0
%fn = OpTypeFunction %void
%main = OpFunction %void None %fn
%e = OpLabel
%p0 = OpAccessChain %puint %var %u0 %u0
%x = OpLoad %uint %p0
%xf = OpBitcast %float %x
%dead_mul = OpFMul %float %xf %f2
%dead_add = OpIAdd %uint %x %u1
%live_add = OpIAdd %uint %x %u1
%p1 = OpAccessChain %puint %var %u0 %u1
OpStore %p1 %live_add
OpReturn
OpFunctionEnd
'''
        spv = self._assemble(asm, 'dce_decos')
        out, in_w, out_w = self._run_opt(spv, 'dce_decos')
        self.assertIsNotNone(out)
        self.assertLess(out_w, in_w)
        # OpFMul (133) must be dead & deleted, along with its NoContraction OpDecorate
        self.assertFalse(has_opcode(out.read_bytes(), 133))
        # Only 1 OpIAdd (128) remains
        self.assertEqual(count_opcode(out.read_bytes(), 128), 1)

    def test_realistic_xlate_debug_bloat_benchmark(self):
        """Simulates Ryujinx XLATE_DEBUG=1 output: debug ops + 32 Function local temp chains + bitcasts + diamond + loop."""
        n_temps = 32
        names = [f'OpName %t{i} "temp_{i}"' for i in range(n_temps)]
        names += [f'OpName %ld{i} "ld_{i}"' for i in range(n_temps)]
        names += [f'OpName %bc{i} "bc_{i}"' for i in range(n_temps)]
        decls = [f'%t{i} = OpVariable %pf Function' for i in range(n_temps)]
        body = ['OpLine %str 1 0', '%p0 = OpAccessChain %puint %var %u0 %u0', '%acc0 = OpLoad %uint %p0', 'OpStore %t0 %acc0']
        for i in range(1, n_temps):
            body += [
                f'OpLine %str {i + 10} 0',
                f'%ld{i - 1} = OpLoad %uint %t{i - 1}',
                f'%bc{i - 1} = OpBitcast %float %ld{i - 1}',
                f'%bcr{i - 1} = OpBitcast %uint %bc{i - 1}',
                f'%cp{i - 1} = OpCopyObject %uint %bcr{i - 1}',
                f'%v4_{i} = OpCompositeConstruct %v4u %cp{i - 1} %u1 %u2 %u3',
                f'%ex_{i} = OpCompositeExtract %uint %v4_{i} 0',
                f'%step_{i} = OpIAdd %uint %ex_{i} %u1',
                f'%dead_{i} = OpIMul %uint %ex_{i} %u3',
                f'OpStore %t{i} %step_{i}',
            ]
        body += [
            f'%ld{n_temps - 1} = OpLoad %uint %t{n_temps - 1}',
            f'%bc{n_temps - 1} = OpBitcast %uint %ld{n_temps - 1}',
            '%p1 = OpAccessChain %puint %var %u0 %u1',
            f'OpStore %p1 %bc{n_temps - 1}',
        ]
        asm = f'''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %var
OpExecutionMode %main LocalSize 32 1 1
%str = OpString "ryujinx_debug_shader.glsl"
OpSource GLSL 450 %str
OpName %main "main"
OpName %var "ssbo_0"
{chr(10).join(names)}
OpDecorate %arr ArrayStride 4
OpDecorate %buf Block
OpMemberDecorate %buf 0 Offset 0
OpDecorate %var DescriptorSet 0
OpDecorate %var Binding 0
%void = OpTypeVoid
%uint = OpTypeInt 32 0
%float = OpTypeFloat 32
%v4u = OpTypeVector %uint 4
%arr = OpTypeRuntimeArray %uint
%buf = OpTypeStruct %arr
%pbuf = OpTypePointer StorageBuffer %buf
%puint = OpTypePointer StorageBuffer %uint
%pf = OpTypePointer Function %uint
%var = OpVariable %pbuf StorageBuffer
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%u2 = OpConstant %uint 2
%u3 = OpConstant %uint 3
%fn = OpTypeFunction %void
%main = OpFunction %void None %fn
%e = OpLabel
{chr(10).join(decls)}
{chr(10).join(body)}
OpReturn
OpFunctionEnd
'''
        spv = self._assemble(asm, 'xlate_debug_sim', env='vulkan1.3')
        in_insns = count_insns(spv.read_bytes())
        out, in_w, out_w = self._run_opt(spv, 'xlate_debug_sim', env='vulkan1.3')
        self.assertIsNotNone(out)
        out_insns = count_insns(out.read_bytes())
        word_red = 100.0 * (in_w - out_w) / in_w
        insn_red = 100.0 * (in_insns - out_insns) / in_insns
        print(f'\n  [synthetic XLATE_DEBUG=1] words: {in_w} -> {out_w} (-{word_red:.1f}%), insns: {in_insns} -> {out_insns} (-{insn_red:.1f}%)')
        self.assertGreater(word_red, 60.0)
        self.assertGreater(insn_red, 60.0)
        # All 32 Function locals eliminated!
        self.assertEqual(count_opcode(out.read_bytes(), 59), 1)
        # Idempotent
        out2, _, _ = self._run_opt(out, 'xlate_debug_sim_2', env='vulkan1.3')
        self.assertIsNone(out2)

    @unittest.skipUnless(XLATE.is_file(), 'needs dmsh_xlate_bin/dmsh_xlate')
    def test_real_dmsh_xlate_debug_shaders(self):
        """Translate real Maxwell & Ampere shaders with debug=True via dmsh_xlate and optimize with vka_spv_opt."""
        from test_dmsh_global_store import code as gs_code
        from test_dmsh_shared_store import store_job

        tot_in_w = tot_out_w = tot_in_i = tot_out_i = 0
        d = Path(self.dir.name)
        cases = [
            ('maxwell', 'direct', 1),
            ('maxwell', 'raw', 0),
            ('sm86', 'direct', 1),
            ('sm86', 'raw', 0),
            ('sm86_ur', 'raw', 1),
        ]
        for idx, (form, mode, sz) in enumerate(cases):
            bin_p = d / f'real_{idx}.bin'
            bin_p.write_bytes(gs_code(form, mode, sz))
            job = store_job(form, f'real_{idx}', bin_p)
            job['debug'] = True
            jobs_p = d / f'real_{idx}.json'
            jobs_p.write_text(json.dumps([job]))
            subprocess.run([str(XLATE), str(jobs_p), str(d)], check=True, capture_output=True)
            spv = bin_p.with_suffix('.spv')
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.2', str(spv)], check=True)
            in_i = count_insns(spv.read_bytes())
            out, in_w, out_w = self._run_opt(spv, f'real_{idx}', env='vulkan1.2')
            self.assertIsNotNone(out, f'expected optimization on {form}/{mode}/{sz}')
            out_i = count_insns(out.read_bytes())
            tot_in_w += in_w
            tot_out_w += out_w
            tot_in_i += in_i
            tot_out_i += out_i
            # Must be idempotent
            out2, _, _ = self._run_opt(out, f'real_{idx}_2', env='vulkan1.2')
            self.assertIsNone(out2)

        word_red = 100.0 * (tot_in_w - tot_out_w) / tot_in_w
        insn_red = 100.0 * (tot_in_i - tot_out_i) / tot_in_i
        print(f'\n  [real dmsh_xlate debug=True x{len(cases)}] words: {tot_in_w} -> {tot_out_w} (-{word_red:.1f}%), insns: {tot_in_i} -> {tot_out_i} (-{insn_red:.1f}%)')
        self.assertGreater(word_red, 20.0)

    def test_vka_spv_scan_bits(self):
        asm = '''
OpCapability Shader
OpCapability RuntimeDescriptorArray
OpExtension "SPV_EXT_descriptor_indexing"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %in0
OpExecutionMode %main OriginUpperLeft
OpDecorate %in0 Location 0
OpDecorate %in0 NoPerspective
OpDecorate %pool DescriptorSet 1
OpDecorate %pool Binding 0
%void = OpTypeVoid
%float = OpTypeFloat 32
%v4f = OpTypeVector %float 4
%pin = OpTypePointer Input %v4f
%in0 = OpVariable %pin Input
%img = OpTypeImage %float 2D 0 0 0 1 Unknown
%si = OpTypeSampledImage %img
%arr = OpTypeRuntimeArray %si
%pp = OpTypePointer UniformConstant %arr
%pool = OpVariable %pp UniformConstant
%fn = OpTypeFunction %void
%main = OpFunction %void None %fn
%e = OpLabel
OpKill
OpFunctionEnd
'''
        spv = self._assemble(asm, 'scan_fs', env='vulkan1.2')
        bits = self._scan(spv)
        # VKA_SPV_STAGE_FS=1<<1, VKA_SPV_KILL=1<<6, VKA_SPV_NOPERSP=1<<7, VKA_SPV_RTA=1<<8, VKA_SPV_POOL_SET=1<<11
        for bit in (1 << 1, 1 << 6, 1 << 7, 1 << 8, 1 << 11):
            self.assertTrue(bits & bit, f'expected bit {bit:#x} in {bits:#x}')
        self.assertFalse(bits & (1 << 0))   # not VS
        self.assertFalse(bits & (1 << 2))   # not CS

    def test_malformed_returns_null(self):
        d = Path(self.dir.name)
        bad = d / 'bad.spv'
        bad.write_bytes(b'\x00\x00\x00\x00' * 10)
        out, _, _ = self._run_opt(bad, 'bad')
        self.assertIsNone(out)


if __name__ == '__main__':
    unittest.main()
