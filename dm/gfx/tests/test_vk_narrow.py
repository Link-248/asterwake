"""The Android renderer's vka_spv_narrow (dm/gfx/vk_android/vka_spv_narrow.inc, DM_VK_NARROW): the translator's compare-exchange helpers for 16- and 8-bit buffer writes become
single stores of that size. Which helpers are changed, and that the result is valid; what the programs write was compared on two software drivers (not here)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

VKA = Path(__file__).resolve().parents[1] / 'vk_android'
ROOT = Path(__file__).resolve().parents[3]
XLATE = ROOT / 'dm' / 'gfx' / 'tools' / 'dmsh_xlate_bin' / 'dmsh_xlate'
TOOL = '''#include <stdio.h>
#include <stdlib.h>
#include "vka_spvpatch.h"
int main(int c, char **v) { static uint32_t w[1 << 18]; FILE *f = fopen(v[1], "rb"); size_t n = fread(w, 4, 1 << 18, f), on; fclose(f); int k = 0, mode = atoi(v[3]);
    uint32_t *o = vka_spv_narrow(w, n, mode & 0xff, &on, &k);
    if (!o) return puts("0"), 0;
    if (mode & 256) { size_t on2 = 0; uint32_t *o2 = vka_spv_opt(o, on, &on2); if (o2) { free(o); o = o2; on = on2; } }
    if (mode & 512) { size_t on3 = 0; int sites = 0; char err[160] = ""; uint32_t *o3 = vka_spv_i64_ptr(o, on, &on3, &sites, err, sizeof err); if (!o3) { fprintf(stderr, "i64_ptr: %s\\n", err); free(o); return 5; } free(o); o = o3; on = on3; }
    f = fopen(v[2], "wb"); fwrite(o, 4, on, f); fclose(f); free(o); printf("%d", k); return 0; }
'''
HELPER = '''
%N = OpFunction %void None %fh
%Na = OpFunctionParameter %int
%Nv = OpFunctionParameter %int
%N0 = OpLabel
%Nl = OpVariable %pf Function
%Nw = OpShiftRightLogical %int %Na %i2
%Nwu = OpBitcast %uint %Nw
%Nr = OpBitwiseAnd %int %Na %i3
%Ns = OpShiftLeftLogical %int %Nr %i3
%Nwi = OpBitcast %int %Nwu
%Np = OpAccessChain %ps %s %i0 %Nwi
%No = OpAtomicIAdd %uint %Np %u1 %u0 %u0
%Noi = OpBitcast %int %No
OpStore %Nl %Noi
OpBranch %N1
%N1 = OpLabel
OpLoopMerge %N9 %N8 None
OpBranch %N2
%N2 = OpLabel
%Nq = OpLoad %int %Nl
%Nqu = OpBitcast %uint %Nq
%Nvu = OpBitcast %uint %Nv
%Nsu = OpBitcast %uint %Ns
%Nn = OpBitFieldInsert %uint %Nqu %Nvu %Nsu %uBITS
%Np2 = OpAccessChain %ps %s %i0 %Nwi
%Nx = OpAtomicCompareExchange %uint %Np2 %u1 %u0 %u0 %Nn %Nqu
%Nxi = OpBitcast %int %Nx
%Nne = OpINotEqual %bool %Nxi %Nq
OpStore %Nl %Nxi
OpBranch %N8
%N8 = OpLabel
OpBranchConditional %Nne %N1 %N9
%N9 = OpLabel
OpReturn
OpFunctionEnd'''


def helper(name, bits):
    return HELPER.replace('BITS', str(bits)).replace('%N', '%' + name)


def module(*bits, late=False):
    """a compute program whose 16 lanes write neighbouring parts of the same words through one helper for each size, twice, and read a word back"""
    calls = ''.join(f'''%ad{b} = OpIMul %uint %i %m{b}
%ai{b} = OpBitcast %int %ad{b}
%q{b} = OpIAdd %int %ai{b} %o{b}
%r{b} = OpFunctionCall %void %h{b} %q{b} %ci
%sh{b} = OpShiftRightLogical %int %ci %i7
%t{b} = OpIAdd %int %q{b} %i20000
%rr{b} = OpFunctionCall %void %h{b} %t{b} %sh{b}
''' for b in bits)
    return f'''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %gid{" %s %c" if late else ""}
OpExecutionMode %main LocalSize 16 1 1
OpDecorate %gid BuiltIn GlobalInvocationId
OpDecorate %ra ArrayStride 4
OpDecorate %st Block
OpMemberDecorate %st 0 Offset 0
OpDecorate %s DescriptorSet 0
OpDecorate %s Binding 6
OpDecorate %c DescriptorSet 0
OpDecorate %c Binding 5
%void = OpTypeVoid
%bool = OpTypeBool
%int = OpTypeInt 32 1
%uint = OpTypeInt 32 0
%v3 = OpTypeVector %uint 3
%pi = OpTypePointer Input %v3
%gid = OpVariable %pi Input
%ra = OpTypeRuntimeArray %uint
%st = OpTypeStruct %ra
%pb = OpTypePointer StorageBuffer %st
%ps = OpTypePointer StorageBuffer %uint
%pf = OpTypePointer Function %int
%s = OpVariable %pb StorageBuffer
%c = OpVariable %pb StorageBuffer
%fh = OpTypeFunction %void %int %int
%fm = OpTypeFunction %void
{"".join(f"%i{k} = OpConstant %int {k}{chr(10)}" for k in (0, 2, 3, 4, 7, 20000))}{"".join(f"%u{k} = OpConstant %uint {k}{chr(10)}" for k in (0, 1, 8, 16, 32768, 1023))}%m16 = OpConstant %uint 2
%m8 = OpConstant %uint 1
%o16 = OpConstant %int 0
%o8 = OpConstant %int 60001
%main = OpFunction %void None %fm
%e = OpLabel
%g = OpLoad %v3 %gid
%i = OpCompositeExtract %uint %g 0
%k = OpBitwiseAnd %uint %i %u1023
%cp = OpAccessChain %ps %c %i0 %k
%cv = OpLoad %uint %cp
%ci = OpBitcast %int %cv
{calls}%lp = OpAccessChain %ps %s %i0 %k
OpReturn
OpFunctionEnd''' + ''.join(helper(f'h{b}', b) for b in bits)


@unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val') and shutil.which('cc'), 'needs SPIRV-Tools and a C compiler')
class Narrow(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(); d = Path(cls.dir.name); (d / 't.c').write_text(TOOL)
        subprocess.run(['cc', '-O1', '-fsanitize=address,undefined', '-w', f'-I{VKA}', '-o', d / 't', d / 't.c', VKA / 'vka_spvpatch.c', VKA / 'vka_spv_bcast.c'], check=True)

    @classmethod
    def tearDownClass(cls): cls.dir.cleanup()

    def run_on(self, text, sizes=24, env='vulkan1.1'):
        d = Path(self.dir.name); (d / 'a.s').write_text(text); (d / 'b').unlink(missing_ok=True)
        subprocess.run(['spirv-as', '--target-env', env, d / 'a.s', '-o', d / 'a'], check=True); subprocess.run(['spirv-val', '--target-env', env, d / 'a'], check=True)
        n = int(subprocess.run([d / 't', d / 'a', d / 'b', str(sizes)], capture_output=True, text=True, check=True).stdout)
        if not n: return 0, ''
        subprocess.run(['spirv-val', '--target-env', env, d / 'b'], check=True)
        return n, subprocess.run(['spirv-dis', '--no-color', d / 'b'], capture_output=True, text=True, check=True).stdout

    def test_both_sizes_become_stores(self):
        for late, env in ((False, 'vulkan1.1'), (True, 'vulkan1.2')):   # SPIR-V 1.3, and 1.5 with every global on the entry point
            for bits, types in (((16,), ['ushort']), ((8,), ['uchar']), ((16, 8), ['ushort', 'uchar'])):
                n, t = self.run_on(module(*bits, late=late), env=env)
                self.assertEqual((n, t.count('OpAtomic'), t.count('OpLoopMerge')), (len(bits), 0, 0))
                self.assertEqual([t.count(f'OpUConvert %{x}') for x in types], [1] * len(types))
                self.assertEqual((t.count(' Aliased'), t.count(' Binding 6')), (len(bits) + 1, len(bits) + 1))

    def test_only_the_sizes_the_device_stores(self):
        n, t = self.run_on(module(16, 8), sizes=16); self.assertEqual((n, t.count('OpAtomicCompareExchange'), 'Int8' in t), (1, 1, False))
        self.assertEqual(self.run_on(module(8), sizes=16)[0], 0)

    def test_other_helpers_stay(self):
        good = module(16)
        for old, new in (('%h16r %i3', '%h16r %i2'), ('%h16a %i2', '%h16a %i3'), ('%h16a %i3', '%h16a %i2'), ('%h16su %u16', '%h16su %u1'), ('%h16p %u1 %u0 %u0', '%h16p %u1 %u0 %u1'), ('OpStore %h16l %h16xi', 'OpStore %h16l %h16q'),
                         ('OpINotEqual %bool %h16xi', 'OpIEqual %bool %h16xi'), ('%h16vu %h16su', '%h16qu %h16su'), ('%h16p2 = OpAccessChain %ps %s', '%h16p2 = OpAccessChain %ps %c')):
            self.assertEqual(good.count(old), 1, old); self.assertEqual(self.run_on(good.replace(old, new))[0], 0, new)

    def test_bda_narrow_stores_synthetic(self):
        """PhysicalStorageBuffer 8- and 16-bit CAS loops lower to direct Aligned 1/2 OpStore and stay compatible with vka_spv_opt + vka_spv_i64_ptr."""
        for bits, ety, align in ((16, 'ushort', 'Aligned 2'), (8, 'uchar', 'Aligned 1')):
            asm = f'''
OpCapability Shader
OpCapability PhysicalStorageBufferAddresses
OpCapability Int64
OpExtension "SPV_KHR_physical_storage_buffer"
OpMemoryModel PhysicalStorageBuffer64 GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 16 1 1
%void = OpTypeVoid
%bool = OpTypeBool
%int = OpTypeInt 32 1
%uint = OpTypeInt 32 0
%u64 = OpTypeInt 64 0
%v2u = OpTypeVector %uint 2
%pphys = OpTypePointer PhysicalStorageBuffer %uint
%pf = OpTypePointer Function %int
%fh = OpTypeFunction %void %int %int %int
%fm = OpTypeFunction %void
%i0 = OpConstant %int 0
%i3 = OpConstant %int 3
%im4 = OpConstant %int -4
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%uw = OpConstant %uint {bits}
%c_lo = OpConstant %int 4096
%c_hi = OpConstant %int 1
%c_val = OpConstant %int 12345
%main = OpFunction %void None %fm
%me = OpLabel
%r = OpFunctionCall %void %bda_store %c_lo %c_hi %c_val
OpReturn
OpFunctionEnd
%bda_store = OpFunction %void None %fh
%alo = OpFunctionParameter %int
%ahi = OpFunctionParameter %int
%val = OpFunctionParameter %int
%e = OpLabel
%loc = OpVariable %pf Function
%wlo = OpBitwiseAnd %int %alo %im4
%lo_u = OpBitcast %uint %wlo
%hi_u = OpBitcast %uint %ahi
%v2_1 = OpCompositeConstruct %v2u %lo_u %hi_u
%a64_1 = OpBitcast %u64 %v2_1
%p1 = OpConvertUToPtr %pphys %a64_1
%rd = OpAtomicIAdd %uint %p1 %u1 %u0 %u0
%rdi = OpBitcast %int %rd
OpStore %loc %rdi
OpBranch %hdr
%hdr = OpLabel
OpLoopMerge %exit %cont None
OpBranch %body
%body = OpLabel
%cur = OpLoad %int %loc
%lo2 = OpBitcast %uint %wlo
%hi2 = OpBitcast %uint %ahi
%v2_2 = OpCompositeConstruct %v2u %lo2 %hi2
%a64_2 = OpBitcast %u64 %v2_2
%p2 = OpConvertUToPtr %pphys %a64_2
%curu = OpBitcast %uint %cur
%valu = OpBitcast %uint %val
%bo = OpBitwiseAnd %int %alo %i3
%sh = OpShiftLeftLogical %int %bo %i3
%shu = OpBitcast %uint %sh
%ins = OpBitFieldInsert %uint %curu %valu %shu %uw
%xc = OpAtomicCompareExchange %uint %p2 %u1 %u0 %u0 %ins %curu
%xci = OpBitcast %int %xc
OpStore %loc %xci
OpBranch %cont
%cont = OpLabel
%ne = OpINotEqual %bool %xci %cur
OpBranchConditional %ne %hdr %exit
%exit = OpLabel
OpReturn
OpFunctionEnd
'''
            for env in ('vulkan1.2', 'vulkan1.3'):
                # Narrow alone
                n, t = self.run_on(asm, sizes=24, env=env)
                self.assertEqual((n, t.count('OpAtomic'), t.count('OpLoopMerge')), (1, 0, 0))
                self.assertIn(f'OpUConvert %{ety}', t)
                self.assertIn(align, t)
                # Narrow + vka_spv_opt (Int64 + BDA path)
                n2, t2 = self.run_on(asm, sizes=24 | 256, env=env)
                self.assertEqual((n2, t2.count('OpAtomic'), t2.count('OpLoopMerge')), (1, 0, 0))
                self.assertIn(align, t2)
            # Disabled when VKA_NARROW_NO_BDA (bit 64, used on !V.int64 / !V.bda devices) is set
            self.assertEqual(self.run_on(asm, sizes=24 | 64, env='vulkan1.2')[0], 0)
            # Skipped when device lacks that bit size
            self.assertEqual(self.run_on(asm, sizes=8 if bits == 16 else 16, env='vulkan1.2')[0], 0)

    @unittest.skipUnless(XLATE.is_file(), 'needs dmsh_xlate_bin/dmsh_xlate')
    def test_bda_narrow_stores_real_dmsh_xlate(self):
        """Real Maxwell and Ampere raw 8/16-bit global stores from dmsh_xlate (both raw and post-vk_android_spv) lower cleanly and pass spirv-val."""
        import json, sys
        tools_dir = str(ROOT / 'dm' / 'gfx' / 'tools')
        tests_dir = str(ROOT / 'dm' / 'gfx' / 'tests')
        for p in (tools_dir, tests_dir):
            if p not in sys.path:
                sys.path.insert(0, p)
        from test_dmsh_global_store import code as gs_code
        from test_dmsh_shared_store import store_job
        import vk_android_spv as spv

        d = Path(self.dir.name)
        for idx, (form, sz, align) in enumerate((('maxwell', 0, 'Aligned 1'), ('maxwell', 2, 'Aligned 2'), ('sm86', 1, 'Aligned 1'), ('sm86', 2, 'Aligned 2'))):
            bin_p = d / f'bda_{idx}.bin'
            bin_p.write_bytes(gs_code(form, 'raw', sz))
            job = store_job(form, f'bda_{idx}', bin_p)
            job['ssbo_align'] = 64
            jp = d / f'bda_{idx}.json'
            jp.write_text(json.dumps([job]))
            subprocess.run([str(XLATE), str(jp), str(d)], check=True, capture_output=True)
            raw_bytes = bin_p.with_suffix('.spv').read_bytes()
            m = spv.Module(raw_bytes)
            spv.simplify_helpers(m)
            spv.promote_locals(m)
            for tag, blob in (('raw', raw_bytes), ('lib', m.data())):
                in_p = d / f'bda_{idx}_{tag}.in.spv'
                out_p = d / f'bda_{idx}_{tag}.out.spv'
                in_p.write_bytes(blob)
                # Run narrow + opt (Int64 + BDA device path)!
                n = int(subprocess.run([d / 't', in_p, out_p, str(24 | 256)], capture_output=True, text=True, check=True).stdout)
                self.assertEqual(n, 1, f'{form} sz={sz} ({tag}) did not lower BDA narrow store')
                subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(out_p)], check=True)
                dis = subprocess.run(['spirv-dis', '--no-color', str(out_p)], capture_output=True, text=True, check=True).stdout
                self.assertEqual(dis.count('OpAtomicCompareExchange'), 0)
                self.assertIn(align, dis)
                # gmem_log OpAtomicOr must remain intact!
                self.assertGreaterEqual(dis.count('OpAtomicOr'), 1)


if __name__ == '__main__': unittest.main()
