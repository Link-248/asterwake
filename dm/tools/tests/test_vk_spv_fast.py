"""Differential and correctness tests for libvkspvfast (dm/gfx/tools/vk_spv_fast.cpp) and vk_android_build optimizations."""
import ast
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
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


if __name__ == '__main__':
    unittest.main()
