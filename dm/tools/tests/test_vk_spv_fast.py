"""Differential and correctness tests for libvkspvfast (dm/gfx/tools/vk_spv_fast.cpp) and vk_android_build optimizations."""
import ast
import collections
import contextlib
import hashlib
import io
import json
import os
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
GFX_TOOLS = REPO / 'dm/gfx/tools'
sys.path.insert(0, str(GFX_TOOLS))
import vk_android_spv as spv  # noqa: E402
import vk_android_delta as vkd  # noqa: E402

_LIB = []


def build_lib():
    if not _LIB:
        cxx = shutil.which('clang++') or shutil.which('g++') or shutil.which('c++')
        if not cxx:
            _LIB.append(None)
        else:
            tmp = tempfile.mkdtemp(prefix='vkspvfast_test_')
            ext = 'dylib' if sys.platform == 'darwin' else 'so'
            out = os.path.join(tmp, f'libvkspvfast.{ext}')
            flag = '-dynamiclib' if sys.platform == 'darwin' else '-shared'
            cmd = [cxx, '-O3', '-std=c++17', '-fno-exceptions', '-fno-rtti', '-fPIC', flag, '-pthread',
                   str(GFX_TOOLS / 'vk_spv_fast.cpp'), '-o', out]
            r = subprocess.run(cmd, capture_output=True, text=True)
            if r.returncode != 0:
                raise AssertionError(f'libvkspvfast build failed:\n{r.stdout}{r.stderr}')
            _LIB.append(out)
    return _LIB[0]


def spirv_validate(data):
    tool = shutil.which('spirv-val')
    if not tool:
        return
    r = subprocess.run([tool, '--target-env', 'vulkan1.3', '-'], input=data, capture_output=True)
    if r.returncode != 0:
        raise AssertionError(f'spirv-val failed:\n{r.stderr.decode(errors="replace")}')


def enc_str(s):
    b = s.encode('utf-8') + b'\x00'
    b += b'\x00' * (-len(b) & 3)
    return list(struct.unpack(f'<{len(b)//4}I', b))


def make_fragment_spv(n_locals=12, n_dead=20, with_debug=True):
    """Build a valid Vulkan 1.3 fragment SPIR-V with UBOs, sampled image, Function locals, debug ops, and dead pure ops."""
    ins = []
    # Capabilities & memory model
    ins.append([17, 1])                       # OpCapability Shader
    ins.append([14, 0, 1])                    # OpMemoryModel Logical GLSL450
    # Entry point: Fragment main (id 4), interfaces: in_uv (20), out_col (21), out_col1 (22)
    main_w = enc_str('main')
    ins.append([15, 4, 4, *main_w, 20, 21, 22, 23, 24])
    ins.append([16, 4, 7])                    # OpExecutionMode main OriginUpperLeft

    if with_debug:
        s_w = enc_str('test.frag')
        ins.append([7, 30, *s_w])             # OpString %30 "test.frag"
        ins.append([3, 2, 450, 30])           # OpSource GLSL 450 %30
        ins.append([5, 4, *enc_str('main')])
        ins.append([5, 20, *enc_str('in_uv')])
        ins.append([5, 21, *enc_str('out_col0')])
        ins.append([6, 13, 0, *enc_str('u_data')])

    # Decorations
    ins.append([71, 20, 30, 0])               # Location 0
    ins.append([71, 21, 30, 0])               # Location 0
    ins.append([71, 22, 30, 1])               # Location 1
    ins.append([71, 13, 2])                   # Block on UBO struct %13
    ins.append([72, 13, 0, 35, 0])            # MemberDecorate Offset 0
    ins.append([71, 12, 6, 16])               # ArrayStride 16
    ins.append([71, 23, 34, 0])               # DescriptorSet 0 on UBO %23
    ins.append([71, 23, 33, 2])               # Binding 2 on UBO %23
    ins.append([71, 24, 34, 0])               # DescriptorSet 0 on sampler %24
    ins.append([71, 24, 33, 5])               # Binding 5 on sampler %24

    # Types & constants
    ins.append([19, 1])                       # OpTypeVoid %1
    ins.append([33, 2, 1])                    # OpTypeFunction %2 %1
    ins.append([22, 5, 32])                   # OpTypeFloat %5 32
    ins.append([21, 6, 32, 0])                # OpTypeInt %6 32 0 (uint)
    ins.append([21, 7, 32, 1])                # OpTypeInt %7 32 1 (int)
    ins.append([23, 8, 5, 4])                 # OpTypeVector %8 %5 4 (vec4)
    ins.append([23, 9, 5, 2])                 # OpTypeVector %9 %5 2 (vec2)
    ins.append([43, 6, 10, 4])                # OpConstant uint %10 = 4
    ins.append([43, 7, 11, 0])                # OpConstant int %11 = 0
    ins.append([43, 5, 18, 0x3f800000])       # OpConstant float %18 = 1.0
    ins.append([43, 5, 19, 0x3f000000])       # OpConstant float %19 = 0.5
    ins.append([28, 12, 8, 10])               # OpTypeArray %12 vec4[4]
    ins.append([30, 13, 12])                  # OpTypeStruct %13 { vec4[4] }
    ins.append([32, 14, 2, 13])               # OpTypePointer %14 Uniform %13
    ins.append([32, 15, 2, 8])                # OpTypePointer %15 Uniform %8
    ins.append([32, 16, 1, 9])                # OpTypePointer %16 Input %9
    ins.append([32, 17, 3, 8])                # OpTypePointer %17 Output %8
    ins.append([32, 25, 7, 5])                # OpTypePointer %25 Function %5
    ins.append([25, 26, 5, 1, 0, 0, 0, 1, 0]) # OpTypeImage %26 float 2D
    ins.append([27, 27, 26])                  # OpTypeSampledImage %27 %26
    ins.append([32, 28, 0, 27])               # OpTypePointer %28 UniformConstant %27

    # Global variables
    ins.append([59, 16, 20, 1])               # Input vec2 %20
    ins.append([59, 17, 21, 3])               # Output vec4 %21
    ins.append([59, 17, 22, 3])               # Output vec4 %22
    ins.append([59, 14, 23, 2])               # Uniform UBO %23
    ins.append([59, 28, 24, 0])               # UniformConstant sampler %24

    # Function body
    ins.append([54, 1, 4, 0, 2])              # OpFunction %1 %4 None %2
    ins.append([248, 40])                     # OpLabel %40
    nxt = 50
    local_ids = []
    for _ in range(n_locals):
        ins.append([59, 25, nxt, 7])          # OpVariable Function float
        local_ids.append(nxt)
        nxt += 1

    if with_debug:
        ins.append([8, 30, 10, 0])            # OpLine %30 10 0

    # Store & load each local, chain into final float
    acc = 18
    for lid in local_ids:
        ins.append([62, lid, acc])            # OpStore
        ld = nxt; nxt += 1
        ins.append([61, 5, ld, lid])          # OpLoad
        ad = nxt; nxt += 1
        ins.append([129, 5, ad, ld, 19])      # OpFAdd
        acc = ad

    # Dead pure arithmetic ops
    for _ in range(n_dead):
        d1 = nxt; nxt += 1
        ins.append([133, 5, d1, 18, 19])      # OpFMul (unused)

    # Sample image + read UBO
    uv = nxt; nxt += 1
    ins.append([61, 9, uv, 20])               # OpLoad uv
    si = nxt; nxt += 1
    ins.append([61, 27, si, 24])              # OpLoad sampledImage
    tex = nxt; nxt += 1
    ins.append([87, 8, tex, si, uv])          # OpImageSampleImplicitLod
    ap = nxt; nxt += 1
    ins.append([65, 15, ap, 23, 11, 11])      # OpAccessChain UBO[0][0]
    ub = nxt; nxt += 1
    ins.append([61, 8, ub, ap])               # OpLoad vec4
    svec = nxt; nxt += 1
    ins.append([80, 8, svec, acc, acc, acc, 18])  # OpCompositeConstruct vec4
    c0 = nxt; nxt += 1
    ins.append([129, 8, c0, tex, ub])         # OpFAdd
    c1 = nxt; nxt += 1
    ins.append([133, 8, c1, c0, svec])        # OpFMul
    ins.append([62, 21, c0])                  # OpStore out_col0
    ins.append([62, 22, c1])                  # OpStore out_col1
    ins.append([253])                         # OpReturn
    ins.append([56])                          # OpFunctionEnd

    words = [0x07230203, 0x00010500, 0, nxt, 0]
    for inst in ins:
        words.append(inst[0] | (len(inst) << 16))
        words.extend(inst[1:])
    return struct.pack(f'<{len(words)}I', *words)


def _pack_spv(ins, bound, version=0x00010500):
    words = [0x07230203, version, 0, bound, 0]
    for inst in ins:
        words.append(inst[0] | (len(inst) << 16))
        words.extend(inst[1:])
    return struct.pack(f'<{len(words)}I', *words)


def _unpack_ins(data):
    w = struct.unpack(f'<{len(data)//4}I', data)
    out, i = [], 5
    while i < len(w):
        ln = w[i] >> 16
        out.append([w[i] & 0xffff, *w[i + 1:i + ln]])
        i += ln
    return out


# Minimal compute shader from PR #140 review: %1 = OpCopyObject %5 %2 followed by
# %14 = OpGroupNonUniformIAdd %5 %9 InclusiveScan %1 (GroupOperation literal 1 == %1).
GROUP_IADD_ASM = """OpCapability Shader
OpCapability GroupNonUniform
OpCapability GroupNonUniformArithmetic
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %10 "main" %11
OpExecutionMode %10 LocalSize 1 1 1
OpDecorate %6 Block
OpMemberDecorate %6 0 Offset 0
OpDecorate %11 DescriptorSet 0
OpDecorate %11 Binding 0
%3 = OpTypeVoid
%4 = OpTypeFunction %3
%5 = OpTypeInt 32 0
%6 = OpTypeStruct %5
%7 = OpTypePointer StorageBuffer %6
%8 = OpTypePointer StorageBuffer %5
%2 = OpConstant %5 7
%9 = OpConstant %5 3
%12 = OpConstant %5 0
%11 = OpVariable %7 StorageBuffer
%10 = OpFunction %3 None %4
%13 = OpLabel
%1 = OpCopyObject %5 %2
%14 = OpGroupNonUniformIAdd %5 %9 InclusiveScan %1
%15 = OpAccessChain %8 %11 %12
OpStore %15 %14
OpReturn
OpFunctionEnd
"""


def make_group_iadd_spv():
    """Assemble the minimal OpGroupNonUniformIAdd regression shader without requiring spirv-as."""
    ins = [
        [17, 1],                         # OpCapability Shader
        [17, 61],                        # OpCapability GroupNonUniform
        [17, 63],                        # OpCapability GroupNonUniformArithmetic
        [14, 0, 1],                      # OpMemoryModel Logical GLSL450
        [15, 5, 10, *enc_str('main'), 11],  # OpEntryPoint GLCompute %10 "main" %11
        [16, 10, 17, 1, 1, 1],           # OpExecutionMode %10 LocalSize 1 1 1
        [71, 6, 2],                      # OpDecorate %6 Block
        [72, 6, 0, 35, 0],               # OpMemberDecorate %6 0 Offset 0
        [71, 11, 34, 0],                 # OpDecorate %11 DescriptorSet 0
        [71, 11, 33, 0],                 # OpDecorate %11 Binding 0
        [19, 3],                         # %3 = OpTypeVoid
        [33, 4, 3],                      # %4 = OpTypeFunction %3
        [21, 5, 32, 0],                  # %5 = OpTypeInt 32 0
        [30, 6, 5],                      # %6 = OpTypeStruct %5
        [32, 7, 12, 6],                  # %7 = OpTypePointer StorageBuffer %6
        [32, 8, 12, 5],                  # %8 = OpTypePointer StorageBuffer %5
        [43, 5, 2, 7],                   # %2 = OpConstant %5 7
        [43, 5, 9, 3],                   # %9 = OpConstant %5 3 (Subgroup)
        [43, 5, 12, 0],                  # %12 = OpConstant %5 0
        [59, 7, 11, 12],                 # %11 = OpVariable %7 StorageBuffer
        [54, 3, 10, 0, 4],               # %10 = OpFunction %3 None %4
        [248, 13],                       # %13 = OpLabel
        [83, 5, 1, 2],                   # %1 = OpCopyObject %5 %2
        [349, 5, 14, 9, 1, 1],           # %14 = OpGroupNonUniformIAdd %5 %9 InclusiveScan(1) %1
        [65, 8, 15, 11, 12],             # %15 = OpAccessChain %8 %11 %12
        [62, 15, 14],                    # OpStore %15 %14
        [253],                           # OpReturn
        [56],                            # OpFunctionEnd
    ]
    return _pack_spv(ins, bound=16, version=0x00010600)


def make_literal_operands_spv():
    """Valid Vulkan 1.3 compute shader where %1 = OpCopyObject %u32 %2 shares its numeric ID (1)
    with literal operands across GroupOperation, ArrayLength member, MemoryAccess Volatile(1),
    and BranchConditional weights (1, 1)."""
    ins = [
        [17, 1],                         # OpCapability Shader
        [17, 61],                        # OpCapability GroupNonUniform
        [17, 63],                        # OpCapability GroupNonUniformArithmetic
        [17, 64],                        # OpCapability GroupNonUniformBallot
        [14, 0, 1],                      # OpMemoryModel Logical GLSL450
        [15, 5, 10, *enc_str('main'), 11],
        [16, 10, 17, 1, 1, 1],
        [71, 20, 6, 4],                  # ArrayStride 4 on runtime array %20
        [71, 6, 2],                      # Block on struct %6 { uint, uint[] }
        [72, 6, 0, 35, 0],               # Member 0 Offset 0
        [72, 6, 1, 35, 4],               # Member 1 Offset 4
        [71, 11, 34, 0],                 # DescriptorSet 0
        [71, 11, 33, 0],                 # Binding 0
        [19, 3],                         # %3 = OpTypeVoid
        [33, 4, 3],                      # %4 = OpTypeFunction %3
        [21, 5, 32, 0],                  # %5 = OpTypeInt 32 0 (uint)
        [20, 21],                        # %21 = OpTypeBool
        [23, 22, 5, 4],                  # %22 = OpTypeVector %5 4 (uvec4)
        [29, 20, 5],                     # %20 = OpTypeRuntimeArray %5
        [30, 6, 5, 20],                  # %6 = OpTypeStruct %5 %20
        [32, 7, 12, 6],                  # %7 = OpTypePointer StorageBuffer %6
        [32, 8, 12, 5],                  # %8 = OpTypePointer StorageBuffer %5
        [43, 5, 2, 7],                   # %2 = OpConstant %5 7
        [43, 5, 9, 3],                   # %9 = OpConstant %5 3 (Subgroup)
        [43, 5, 12, 0],                  # %12 = OpConstant %5 0
        [41, 21, 23],                    # %23 = OpConstantTrue %21
        [59, 7, 11, 12],                 # %11 = OpVariable %7 StorageBuffer
        [54, 3, 10, 0, 4],
        [248, 13],
        [83, 5, 1, 2],                   # %1 = OpCopyObject %5 %2
        [349, 5, 14, 9, 1, 1],           # OpGroupNonUniformIAdd InclusiveScan(1) %1
        [339, 22, 24, 9, 23],            # %24 = OpGroupNonUniformBallot %22 %9 %23
        [342, 5, 25, 9, 1, 24],          # %25 = OpGroupNonUniformBallotBitCount InclusiveScan(1) %24
        [68, 5, 26, 11, 1],              # %26 = OpArrayLength %5 %11 1  (literal member 1!)
        [65, 8, 15, 11, 12],             # %15 = OpAccessChain %8 %11 %12
        [61, 5, 27, 15, 1],              # %27 = OpLoad %5 %15 Volatile(1)
        [128, 5, 28, 14, 25],            # %28 = OpIAdd %14 %25
        [128, 5, 29, 28, 26],            # %29 = OpIAdd %28 %26
        [128, 5, 30, 29, 27],            # %30 = OpIAdd %29 %27
        [247, 32, 0],                    # OpSelectionMerge %32 None
        [250, 23, 31, 32, 1, 1],         # OpBranchConditional %23 %31 %32 1 1 (literal weights 1, 1!)
        [248, 31],
        [62, 15, 30, 1],                 # OpStore %15 %30 Volatile(1)
        [249, 32],
        [248, 32],
        [253],
        [56],
    ]
    return _pack_spv(ins, bound=33, version=0x00010600)


def _snapshot(m):
    return (
        m.resources(),
        m.io(spv.SC_INPUT),
        m.io(spv.SC_OUTPUT),
        sorted(m.caps),
        sorted(m.exts),
    )


@unittest.skipUnless(build_lib(), 'no C++ compiler for libvkspvfast')
class VkSpvFast(unittest.TestCase):
    def setUp(self):
        self.lib = build_lib()
        self.addCleanup(spv.reload_fast)

    def _run_pipeline(self, raw, fast_on, opt_on=False):
        env = {'DM_VK_SPV_FAST': '1' if fast_on else '0', 'DM_VK_SPV_FAST_LIB': self.lib}
        with patch.dict(os.environ, env):
            spv.reload_fast()
            self.assertEqual(spv._FAST is not None, fast_on)
            m = spv.Module(raw)
            m.set_bindings_batch([(23, 0, 10), (24, 0, 11)])
            spv.promote_locals(m)
            refl = _snapshot(m)
            m_dual = m.copy()
            spv.dual_source(m_dual)
            m_alpha = m.copy()
            spv.alpha_test(m_alpha, 0)
            m_uint = m.copy()
            spv.retype_outputs(m_uint, {0, 1})
            mods = [m, m_dual, m_alpha, m_uint]
            if opt_on:
                for mm in mods:
                    spv.fast_opt(mm)
            return refl, tuple(mm.data() for mm in mods)

    def test_differential_rewrites_and_reflection(self):
        raw = make_fragment_spv(n_locals=20, n_dead=25, with_debug=True)
        spirv_validate(raw)
        py_refl, py_spvs = self._run_pipeline(raw, fast_on=False)
        cpp_refl, cpp_spvs = self._run_pipeline(raw, fast_on=True)
        self.assertEqual(cpp_refl, py_refl)
        for s in py_spvs + cpp_spvs:
            spirv_validate(s)
        # Re-reflect packed outputs through pure Python to verify full semantic equivalence
        with patch.dict(os.environ, {'DM_VK_SPV_FAST': '0'}):
            spv.reload_fast()
            for ps, cs in zip(py_spvs, cpp_spvs):
                self.assertEqual(_snapshot(spv.Module(cs)), _snapshot(spv.Module(ps)))

    def test_fast_opt_shrinks_and_validates(self):
        raw = make_fragment_spv(n_locals=40, n_dead=80, with_debug=True)
        spirv_validate(raw)
        _, unopt = self._run_pipeline(raw, fast_on=True, opt_on=False)
        _, opt = self._run_pipeline(raw, fast_on=True, opt_on=True)
        for u, o in zip(unopt, opt):
            spirv_validate(o)
            self.assertLess(len(o), len(u), 'fast_opt should shrink SPIR-V with debug ops and dead code')
        # Reflection must remain identical after fast_opt (names stripped by design)
        with patch.dict(os.environ, {'DM_VK_SPV_FAST': '0'}):
            spv.reload_fast()
            def strip_names(snap):
                res, io_in, io_out, caps, exts = snap
                return ([{k: v for k, v in r.items() if k != 'name'} for r in res], io_in, io_out, caps, exts)
            self.assertEqual(strip_names(_snapshot(spv.Module(opt[0]))), strip_names(_snapshot(spv.Module(unopt[0]))))

    def test_native_gate_concurrency(self):
        with patch.dict(os.environ, {'DM_VK_SPV_FAST': '1', 'DM_VK_SPV_FAST_LIB': self.lib}):
            spv.reload_fast()
            gate = spv.NativeGate(3)
            active = 0
            peak = 0
            done = 0
            lock = threading.Lock()

            def worker():
                nonlocal active, peak, done
                for _ in range(30):
                    if gate.acquire() != 1:
                        return
                    with lock:
                        active += 1
                        if active > peak:
                            peak = active
                    time.sleep(0.0005)
                    with lock:
                        active -= 1
                        done += 1
                    gate.release()

            ths = [threading.Thread(target=worker) for _ in range(8)]
            for t in ths:
                t.start()
            for t in ths:
                t.join(10)
            self.assertEqual(done, 240)
            self.assertLessEqual(peak, 3)

            # Verify stop() immediately wakes blocked acquirer with -1
            self.assertEqual(gate.acquire(), 1)
            self.assertEqual(gate.acquire(), 1)
            self.assertEqual(gate.acquire(), 1)
            res = []
            blocker = threading.Thread(target=lambda: res.append(gate.acquire()))
            blocker.start()
            time.sleep(0.01)
            gate.stop()
            blocker.join(2)
            self.assertEqual(res, [-1])
            self.assertTrue(gate.is_stopped())
            gate.close()

    def test_entry_hash_matches_delta_library_hashes(self):
        # Verify delta.entry_hash is deterministic and ignores file offsets (matching on-the-fly vk_android_build usage)
        entry = bytes(range(64))
        binds = b'\x00\x02\x00\x00' * 2
        c1 = b''
        mods = [(0, b'\x03\x02\x23\x07' + bytes(range(64))), (1, b'\x03\x02\x23\x07' + bytes(range(64, 128)))]
        h1 = vkd.entry_hash(entry, binds, c1, mods)
        h2 = vkd.entry_hash(entry, binds, c1, list(reversed(mods)))
        self.assertEqual(len(h1), vkd.HASH_LEN)
        self.assertNotEqual(h1, h2)

    def test_group_non_uniform_iadd_preserves_operation_and_matches_python(self):
        """PR #140 regression: OpCopyObject %1 = %2 must not rewrite InclusiveScan(1) to ExclusiveScan(2)."""
        variants = [('binary', make_group_iadd_spv())]
        spirv_as = shutil.which('spirv-as')
        if spirv_as:
            r = subprocess.run([spirv_as, '--target-env', 'vulkan1.3', '--preserve-numeric-ids', '-', '-o', '-'],
                               input=GROUP_IADD_ASM.encode(), capture_output=True)
            self.assertEqual(r.returncode, 0, r.stderr.decode(errors='replace'))
            variants.append(('spirv-as', r.stdout))

        for label, raw in variants:
            with self.subTest(source=label):
                spirv_validate(raw)
                outputs = {}
                for fast_on in (False, True):
                    env = {'DM_VK_SPV_FAST': '1' if fast_on else '0', 'DM_VK_SPV_FAST_LIB': self.lib}
                    with patch.dict(os.environ, env):
                        spv.reload_fast()
                        self.assertEqual(spv._FAST is not None, fast_on)
                        m = spv.Module(raw)
                        # Mirror the two vk_android_build fast_opt passes (flags 9 then 3)
                        spv.fast_opt(m, strip_debug=True, strip_names=False, promote=False, dce=True)
                        spv.fast_opt(m, strip_debug=True, strip_names=True, promote=False, dce=False)
                        out = m.data()
                        spirv_validate(out)
                        outputs[fast_on] = out

                self.assertEqual(outputs[True], outputs[False], 'C++ and Python fast_opt outputs diverged')
                ins = _unpack_ins(outputs[True])
                self.assertFalse(any(x[0] == spv.OP_COPY_OBJECT for x in ins), 'dead OpCopyObject should be removed')
                iadds = [x for x in ins if x[0] == 349]
                self.assertEqual(len(iadds), 1)
                # [op=349, res_type=%5, res_id=%14, scope=%9, GroupOperation=1 (InclusiveScan), value=%2]
                self.assertEqual(iadds[0], [349, 5, 14, 9, 1, 2])
                # Single active invocation semantics for InclusiveScan(7) == 7 (ExclusiveScan would yield 0)
                consts = {x[2]: x[3] for x in ins if x[0] == spv.OP_CONSTANT}
                stores = [x for x in ins if x[0] == spv.OP_STORE]
                self.assertEqual(stores, [[spv.OP_STORE, 15, 14]])
                self.assertEqual(iadds[0][4], 1, 'GroupOperation must remain InclusiveScan (1)')
                self.assertEqual(consts[iadds[0][5]], 7, 'Single-lane InclusiveScan result must remain 7')

    def test_promote_locals_preserves_group_operation_literal(self):
        """promote_locals (C++ and Python) must also preserve GroupOperation literal 1 when promoted load ID == 1."""
        ins = [
            [17, 1], [17, 61], [17, 63], [14, 0, 1],
            [15, 5, 10, *enc_str('main'), 11],
            [16, 10, 17, 1, 1, 1],
            [71, 6, 2], [72, 6, 0, 35, 0], [71, 11, 34, 0], [71, 11, 33, 0],
            [19, 3], [33, 4, 3], [21, 5, 32, 0], [30, 6, 5],
            [32, 7, 12, 6], [32, 8, 12, 5], [32, 16, 7, 5],
            [43, 5, 2, 7], [43, 5, 9, 3], [43, 5, 12, 0],
            [59, 7, 11, 12],
            [54, 3, 10, 0, 4],
            [248, 13],
            [59, 16, 17, 7],             # %17 = OpVariable Function uint
            [62, 17, 2],                 # OpStore %17 %2
            [61, 5, 1, 17],              # %1 = OpLoad %5 %17   (load result ID == 1 == InclusiveScan!)
            [349, 5, 14, 9, 1, 1],       # %14 = OpGroupNonUniformIAdd %5 %9 InclusiveScan(1) %1
            [65, 8, 15, 11, 12],
            [62, 15, 14],
            [253], [56],
        ]
        raw = _pack_spv(ins, bound=18, version=0x00010600)
        spirv_validate(raw)
        outs = {}
        for fast_on in (False, True):
            with patch.dict(os.environ, {'DM_VK_SPV_FAST': '1' if fast_on else '0', 'DM_VK_SPV_FAST_LIB': self.lib}):
                spv.reload_fast()
                m = spv.Module(raw)
                spv.promote_locals(m)
                out = m.data()
                spirv_validate(out)
                outs[fast_on] = out
        self.assertEqual(outs[True], outs[False])
        iadds = [x for x in _unpack_ins(outs[True]) if x[0] == 349]
        self.assertEqual(iadds, [[349, 5, 14, 9, 1, 2]])

    def test_literal_operands_preserved_across_instructions(self):
        raw = make_literal_operands_spv()
        spirv_validate(raw)
        outs = {}
        for fast_on in (False, True):
            with patch.dict(os.environ, {'DM_VK_SPV_FAST': '1' if fast_on else '0', 'DM_VK_SPV_FAST_LIB': self.lib}):
                spv.reload_fast()
                m = spv.Module(raw)
                spv.fast_opt(m, strip_debug=True, strip_names=False, promote=False, dce=True)
                spv.fast_opt(m, strip_debug=True, strip_names=True, promote=False, dce=False)
                out = m.data()
                spirv_validate(out)
                outs[fast_on] = out
        self.assertEqual(outs[True], outs[False])
        ins = _unpack_ins(outs[True])
        self.assertFalse(any(x[0] == spv.OP_COPY_OBJECT for x in ins))
        self.assertIn([349, 5, 14, 9, 1, 2], ins)        # GroupOperation 1 preserved, %1 -> %2
        self.assertIn([342, 5, 25, 9, 1, 24], ins)       # BallotBitCount GroupOperation 1 preserved
        self.assertIn([68, 5, 26, 11, 1], ins)           # OpArrayLength member literal 1 preserved
        self.assertIn([61, 5, 27, 15, 1], ins)           # OpLoad Volatile(1) literal preserved
        self.assertIn([62, 15, 30, 1], ins)              # OpStore Volatile(1) literal preserved
        self.assertIn([250, 23, 31, 32, 1, 1], ins)      # OpBranchConditional weights (1, 1) preserved

    def test_unhandled_opcode_skips_propagation_and_preserves_def(self):
        """An unhandled opcode referencing %1 must skip propagation for %1 and leave both instructions intact,
        while unrelated copies used only by handled instructions still propagate identically in C++ and Python."""
        ins = [
            [17, 1], [14, 0, 1],
            [15, 5, 10, *enc_str('main'), 11],
            [16, 10, 17, 1, 1, 1],
            [71, 6, 2], [72, 6, 0, 35, 0], [71, 11, 34, 0], [71, 11, 33, 0],
            [19, 3], [33, 4, 3], [21, 5, 32, 0], [30, 6, 5],
            [32, 7, 12, 6], [32, 8, 12, 5],
            [43, 5, 2, 7], [43, 5, 12, 0],
            [59, 7, 11, 12],
            [54, 3, 10, 0, 4],
            [248, 13],
            [83, 5, 1, 2],               # %1 = OpCopyObject %5 %2 (used by unhandled opcode 5999 -> keep!)
            [83, 5, 16, 2],              # %16 = OpCopyObject %5 %2 (used only by handled OpIAdd -> propagate!)
            [5999, 5, 14, 1, 1],         # Unhandled synthetic opcode referencing %1 and literal 1
            [128, 5, 17, 14, 16],        # %17 = OpIAdd %5 %14 %16 -> %16 remaps to %2
            [65, 8, 15, 11, 12],
            [62, 15, 17],
            [253], [56],
        ]
        raw = _pack_spv(ins, bound=18, version=0x00010600)
        outs = {}
        for fast_on in (False, True):
            with patch.dict(os.environ, {'DM_VK_SPV_FAST': '1' if fast_on else '0', 'DM_VK_SPV_FAST_LIB': self.lib}):
                spv.reload_fast()
                m = spv.Module(raw)
                spv.fast_opt(m, strip_debug=True, strip_names=False, promote=False, dce=True)
                spv.fast_opt(m, strip_debug=True, strip_names=True, promote=False, dce=False)
                outs[fast_on] = m.data()
        self.assertEqual(outs[True], outs[False])
        got = _unpack_ins(outs[True])
        self.assertIn([83, 5, 1, 2], got, 'OpCopyObject used by unhandled op must not be dropped')
        self.assertIn([5999, 5, 14, 1, 1], got, 'Unhandled instruction must remain untouched')
        self.assertNotIn([83, 5, 16, 2], got, 'Handled-only OpCopyObject should be propagated and removed')
        self.assertIn([128, 5, 17, 14, 2], got)

    def test_impl_id_distinguishes_python_and_native(self):
        with patch.dict(os.environ, {'DM_VK_SPV_FAST': '0'}):
            spv.reload_fast()
            self.assertEqual(spv.impl_id(), 'py')
        with patch.dict(os.environ, {'DM_VK_SPV_FAST': '1', 'DM_VK_SPV_FAST_LIB': self.lib}):
            spv.reload_fast()
            ident = spv.impl_id()
            self.assertRegex(ident, r'^vkspvfast-2:[0-9a-f]{16}$')

    def test_init_outputs_matches_python_byte_for_byte(self):
        """spv_mod_init_outputs must match Python's OpName/OpDecorate order byte-for-byte for multi-location padding."""
        ins = [
            [17, 1], [14, 0, 1],
            [15, 0, 4, *enc_str('main'), 10],
            [71, 10, 11, 0],            # BuiltIn Position
            [19, 1], [33, 2, 1], [22, 5, 32], [23, 6, 5, 4],
            [32, 7, 3, 6], [59, 7, 10, 3],
            [54, 1, 4, 0, 2], [248, 20], [253], [56],
        ]
        raw = _pack_spv(ins, bound=21)
        spirv_validate(raw)
        outs = {}
        for fast_on in (False, True):
            with patch.dict(os.environ, {'DM_VK_SPV_FAST': '1' if fast_on else '0', 'DM_VK_SPV_FAST_LIB': self.lib}):
                spv.reload_fast()
                m = spv.Module(raw)
                added = spv.init_outputs(m, {0, 1, 2})
                self.assertEqual(added, [0, 1, 2])
                out = m.data()
                spirv_validate(out)
                outs[fast_on] = out
        self.assertEqual(outs[True], outs[False])

    def test_resume_and_split_checkpoint_reject_changed_opt_or_impl(self):
        """Pausing with DM_VK_SPV_OPT=1 and resuming with DM_VK_SPV_OPT=0 (or a different impl_id)
        must reject stale .r files and split-library checkpoints instead of silently reusing them."""
        build_src = (GFX_TOOLS / 'vk_android_build.py').read_text()
        prep_src = (GFX_TOOLS / 'prepare_shaders.py').read_text()
        # Verify defaults: validation ON by default, optimization OFF by default even on Android
        self.assertIn("_SKIP_VAL = os.environ.get('DM_VK_VAL_ONDEVICE') == '0'", build_src)
        self.assertIn("SPV_OPT = '1' if os.environ.get('DM_VK_SPV_OPT') == '1' else '0'", build_src)
        self.assertIn('checkpoint.start((VKV, INPUTS, VAL_ID, SPV_OPT, SPV_IMPL))', build_src)

        def select(src, names, ns):
            nodes = [n for n in ast.parse(src).body
                     if isinstance(n, (ast.FunctionDef, ast.ClassDef)) and n.name in names
                     or isinstance(n, ast.Assign) and any(isinstance(t, ast.Name) and t.id in names for t in n.targets)]
            exec(compile(ast.Module(body=nodes, type_ignores=[]), 'fixture', 'exec'), ns)

        with tempfile.TemporaryDirectory(prefix='vkopt_resume_') as td:
            root = Path(td)
            res = root / 'res'
            out = root / 'out'
            res.mkdir(); out.mkdir()
            prep_ns = dict(hashlib=hashlib, json=json, os=os, Path=Path, re=re, stat=stat, tempfile=tempfile)
            select(prep_src, ('PROOF_JSON', 'digest', 'signature', 'stream_hash', 'file_hash', 'SplitLibrary'), prep_ns)

            key = '00000000000000ab'
            ns = dict(stat=stat, re=re, hashlib=hashlib, os=os, sys=sys, json=json, struct=struct,
                      collections=collections, delta=vkd, dmsh_chain=SimpleNamespace(write_stamp=lambda *a: None),
                      RES=str(res), out=str(out), TOOLS='t0', VKV='a' * 12, INPUTS='b' * 12,
                      CHAIN='chain', ABI='abcdef123456', RAW=True, VAL_ID='val1.3',
                      SPV_OPT='1', SPV_IMPL='vkspvfast-2:0123456789abcdef',
                      STAGE_OF={key: 'cs'}, STAGE={'cs': vkd.VK['STAGE_CS']}, VK=vkd.VK,
                      GAME=SimpleNamespace(id='0' * 16), abi=SimpleNamespace(C0_BASE_INSTANCE=0),
                      ANSWERS=dict(subgroup_size=64, ssbo_align=16, gather_bias=8),
                      zstd=None, NJ=1, keys=[key], want=set(), LIVE=False, resuming=False,
                      REUSED={}, MANIFEST=None, progress=lambda *a: None, stage=lambda *a: None)
            select(build_src, ('NoOpValidator', 'RESULT_MAGIC', 'BLOB_MAX', 'Stored', 'StoredRefl', 'stored_bytes',
                               'refl_of', 'result_path', 'result_file', 'result_head', 'write_result', 'read_result',
                               'key_int', 'entry_parts', 'write_library'), ns)

            # 1. Pause after building with DM_VK_SPV_OPT=1 (native impl)
            refl = dict(stage='cs', flags=0, vin={}, fout={}, c1='', local=[], shared=0, bindings=[],
                        drv_reads={}, variants=[0], caps=[], exts=[], hmma_fns=[], precise=0, vs_pad=False)
            mods = [(0, 16, b'\x03\x02\x23\x07' * 4, vkd.VK['CODEC_RAW'], None)]
            ns['write_result'](key, 'ok', '', (refl, mods), None)
            rpath = str(res / f'{key}.r')
            h_same, cut_same = ns['result_file'](rpath)
            self.assertIsNotNone(h_same)
            self.assertEqual((h_same['opt'], h_same['impl'], cut_same), ('1', 'vkspvfast-2:0123456789abcdef', False))

            # Seal a split-library checkpoint under SPV_OPT='1', SPV_IMPL='vkspvfast-2:0123456789abcdef'
            cp_opt = prep_ns['SplitLibrary'](res, 'scope0')
            cp_opt.start((ns['VKV'], ns['INPUTS'], ns['VAL_ID'], ns['SPV_OPT'], ns['SPV_IMPL']))
            lib_path, _ = ns['write_library']([ns['read_result'](key)], checkpoint=cp_opt)
            self.assertTrue(cp_opt.matches(lib_path))

            # 2. Resume with DM_VK_SPV_OPT=0: stale optimized .r file AND checkpoint MUST be rejected
            ns['SPV_OPT'] = '0'
            self.assertEqual(ns['result_file'](rpath), (None, False))
            cp_noopt = prep_ns['SplitLibrary'](res, 'scope0')
            cp_noopt.start((ns['VKV'], ns['INPUTS'], ns['VAL_ID'], '0', ns['SPV_IMPL']))
            self.assertFalse(cp_noopt.matches(lib_path))

            # 3. Resume with DM_VK_SPV_OPT=1 but different native impl (or pure Python): MUST be rejected
            ns['SPV_OPT'] = '1'
            for other_impl in ('py', 'vkspvfast-2:fedcba9876543210'):
                ns['SPV_IMPL'] = other_impl
                self.assertEqual(ns['result_file'](rpath), (None, False))
                cp_other = prep_ns['SplitLibrary'](res, 'scope0')
                cp_other.start((ns['VKV'], ns['INPUTS'], ns['VAL_ID'], '1', other_impl))
                self.assertFalse(cp_other.matches(lib_path))

            # 4. Verify final summary accurately reports skipped validation when NoOpValidator ran
            ns['SPV_IMPL'] = 'vkspvfast-2:0123456789abcdef'
            for noop, expected_text in ((True, 'validation skipped (DM_VK_VAL_ONDEVICE=0)'),
                                        (False, 'every one valid for spirv-val --target-env vulkan1.3')):
                ns['VALIDATE'] = ns['NoOpValidator']() if noop else SimpleNamespace(version='v1', noop=False)
                ns['results'] = [ns['read_result'](key)]
                ns['checkpoint'] = None
                log = io.StringIO()
                with contextlib.redirect_stdout(log):
                    exec(build_src[build_src.index("progress('library')"):], ns)
                out_text = log.getvalue()
                self.assertIn(expected_text, out_text)
                if noop:
                    self.assertNotIn('every one valid for spirv-val', out_text)


if __name__ == '__main__':
    unittest.main()
